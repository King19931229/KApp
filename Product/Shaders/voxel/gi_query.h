#ifndef VOXEL_GI_QUERY_H
#define VOXEL_GI_QUERY_H

#define GI_BACKEND_NONE    0
#define GI_BACKEND_CLIPMAP 1
#define GI_BACKEND_SVO     2

#ifndef GI_BACKEND
#define GI_BACKEND GI_BACKEND_NONE
#endif

#ifndef PI
#define PI 3.14159265359
#endif

// 6-cone hemisphere layout with elevation=36.9 deg (y=0.60) and aperture=0.45 so mip footprint
// (0.45 * dst) never dips below cone center height (2*voxel + 0.60 * dst) -> eliminates surface self-intersection.
const float GI_DIFFUSE_APERTURE = 0.45;
const float GI_BOUNCE_STRENGTH  = 1.0;
const float GI_AO_FALLOFF       = 725.0;
const float GI_AO_ALPHA         = 0.01;
// Oversampled step eliminates thin-wall skip-through light leaks and SVO geometric banding while staying fast.
const float GI_SAMPLING_FACTOR  = 0.60;

const vec3 GI_DIFFUSE_CONE_DIRECTIONS[6] = vec3[6](
	vec3( 0.0,       1.0,  0.0),
	vec3( 0.0,       0.6,  0.8),
	vec3( 0.760845,  0.6,  0.247214),
	vec3( 0.470228,  0.6, -0.647214),
	vec3(-0.470228,  0.6, -0.647214),
	vec3(-0.760845,  0.6,  0.247214)
);

// Exact cosine-weighted solid angles (sum = PI): top cone [0..26.6 deg] = 0.20*PI, 5 side cones = 0.16*PI each.
const float GI_DIFFUSE_CONE_WEIGHTS[6] = float[6](
	0.20 * PI,
	0.16 * PI,
	0.16 * PI,
	0.16 * PI,
	0.16 * PI,
	0.16 * PI
);

bool GI_IsFiniteVec3(vec3 v)
{
	return !any(isnan(v)) && !any(isinf(v));
}

vec3 GI_SanitizeVec3(vec3 v)
{
	return GI_IsFiniteVec3(v) ? max(v, vec3(0.0)) : vec3(0.0);
}

#if GI_BACKEND == GI_BACKEND_CLIPMAP

#ifdef GI_USE_EXTERNAL_RESOURCES
	#define GI_CLIPMAP_CB       voxel_clipmap
	#define GI_CLIPMAP_RADIANCE voxelRadiance
#else
	layout(binding = GI_BINDING_RADIANCE) uniform sampler3D GI_VoxelRadiance;
	layout(std140, binding = GI_BINDING_UBO) uniform GI_VoxelClipmapInfo
	{
		mat4 viewproj[27];
		mat4 viewproj_inv[27];
		vec4 update_region_min[27];
		vec4 update_region_max[27];
		vec4 region_min_and_voxelsize[9];
		vec4 region_max_and_extent[9];
		uvec4 miscs;
		uvec4 miscs2;
		vec4 miscs3;
		vec4 miscs4;
	} GI_ClipmapCB;
	#define GI_CLIPMAP_CB       GI_ClipmapCB
	#define GI_CLIPMAP_RADIANCE GI_VoxelRadiance
#endif

vec3 GI_ClipmapWorldPosToSampleCoord(vec3 posW, float regionExtent, uint level, uint levelCount, uint face)
{
	uint volDim = GI_CLIPMAP_CB.miscs[0];
	uint border = GI_CLIPMAP_CB.miscs[1];
	float stride = float(volDim + 2u * border);
	vec3 coord = fract(posW / regionExtent) * vec3(volDim) + vec3(border);
	coord.x = (coord.x + stride * float(face)) / (6.0 * stride);
	coord.y = (coord.y + stride * float(level)) / (float(levelCount) * stride);
	coord.z = coord.z / stride;
	return coord;
}

bool GI_ClipmapContainsSample(vec3 posW, uint level)
{
	float margin = GI_CLIPMAP_CB.region_min_and_voxelsize[level].w * 1.5;
	vec3 regionMin = GI_CLIPMAP_CB.region_min_and_voxelsize[level].xyz + margin;
	vec3 regionMax = GI_CLIPMAP_CB.region_max_and_extent[level].xyz - margin;
	return all(greaterThanEqual(posW, regionMin)) && all(lessThan(posW, regionMax));
}

float GI_ClipmapBoxBlend(vec3 posW, uint level)
{
	vec3 rMin = GI_CLIPMAP_CB.region_min_and_voxelsize[level].xyz;
	vec3 rMax = GI_CLIPMAP_CB.region_max_and_extent[level].xyz;
	float vox = GI_CLIPMAP_CB.region_min_and_voxelsize[level].w;
	vec3 lvlCenter = (rMin + rMax) * 0.5;
	vec3 halfExt = max((rMax - rMin) * 0.5 - vec3(1.5 * vox), vec3(vox));
	vec3 normDist = abs(posW - lvlCenter) / halfExt;
	float boxFrac = max(normDist.x, max(normDist.y, normDist.z));
	// Reach 1.0 strictly inside the 4-voxel scroll snap margin so camera movement never causes cascade popping.
	return smoothstep(0.55, 0.88, boxFrac);
}

float GI_ClipmapMinLevel(vec3 center, vec3 posW)
{
	uint levelCount = GI_CLIPMAP_CB.miscs2[0];
	for (uint level = 0u; level < levelCount; ++level)
	{
		if (!GI_ClipmapContainsSample(posW, level))
		{
			continue;
		}
		if (level + 1u == levelCount || !GI_ClipmapContainsSample(posW, level + 1u))
		{
			return float(level);
		}
		float blend = GI_ClipmapBoxBlend(posW, level);
		if (blend < 0.999)
		{
			return float(level) + blend;
		}
	}
	return float(max(levelCount, 1u) - 1u);
}

float GI_ClipmapAvailableLevel(vec3 posW, float desiredLevel)
{
	uint levelCount = GI_CLIPMAP_CB.miscs2[0];
	if (levelCount == 0u || !GI_IsFiniteVec3(posW) || isnan(desiredLevel) || isinf(desiredLevel))
	{
		return -1.0;
	}
	desiredLevel = clamp(desiredLevel, 0.0, float(levelCount - 1u));
	uint lower = uint(floor(desiredLevel));
	for (uint level = lower; level < levelCount; ++level)
	{
		if (!GI_ClipmapContainsSample(posW, level))
		{
			continue;
		}
		if (level + 1u == levelCount || !GI_ClipmapContainsSample(posW, level + 1u))
		{
			return float(level);
		}
		float boxLevel = float(level) + GI_ClipmapBoxBlend(posW, level);
		float result = max((level == lower) ? desiredLevel : float(level), boxLevel);
		if (result < float(level + 1u))
		{
			return result;
		}
	}
	return -1.0;
}

vec4 GI_SampleClipmap(vec3 posW, uint clipmapLevel, uvec3 visibleFace, vec3 weight)
{
	uint levelCount = GI_CLIPMAP_CB.miscs2[0];
	float extent = GI_CLIPMAP_CB.region_max_and_extent[clipmapLevel].w;
	vec3 samplePosX = GI_ClipmapWorldPosToSampleCoord(posW, extent, clipmapLevel, levelCount, visibleFace.x);
	vec3 samplePosY = GI_ClipmapWorldPosToSampleCoord(posW, extent, clipmapLevel, levelCount, visibleFace.y);
	vec3 samplePosZ = GI_ClipmapWorldPosToSampleCoord(posW, extent, clipmapLevel, levelCount, visibleFace.z);
	vec4 value = textureLod(GI_CLIPMAP_RADIANCE, samplePosX, 0.0) * weight.x +
				 textureLod(GI_CLIPMAP_RADIANCE, samplePosY, 0.0) * weight.y +
				 textureLod(GI_CLIPMAP_RADIANCE, samplePosZ, 0.0) * weight.z;
	return vec4(max(value.rgb, vec3(0.0)), clamp(value.a, 0.0, 1.0));
}

vec4 GI_SampleClipmapLinearly(vec3 posW, float curLevel, uvec3 visibleFace, vec3 weight)
{
	uint lowerLevel = uint(floor(curLevel));
	uint upperLevel = uint(ceil(curLevel));
	vec4 lowSample = GI_SampleClipmap(posW, lowerLevel, visibleFace, weight);
	if (lowerLevel == upperLevel)
	{
		return lowSample;
	}
	vec4 highSample = GI_SampleClipmap(posW, upperLevel, visibleFace, weight);
	return mix(lowSample, highSample, fract(curLevel));
}

vec4 GI_TraceCone(vec3 position, vec3 normal, vec3 direction, float aperture, vec3 cameraPos, bool traceOcclusion)
{
	uint volDim = GI_CLIPMAP_CB.miscs[0];
	uint levelCount = GI_CLIPMAP_CB.miscs2[0];
	if (volDim == 0u || levelCount == 0u)
	{
		return vec4(0.0);
	}

	uvec3 visibleFace;
	visibleFace.x = (direction.x < 0.0) ? 0u : 1u;
	visibleFace.y = (direction.y < 0.0) ? 2u : 3u;
	visibleFace.z = (direction.z < 0.0) ? 4u : 5u;
	traceOcclusion = traceOcclusion && GI_AO_ALPHA < 1.0;

	float baseVoxelSize = max(GI_CLIPMAP_CB.region_min_and_voxelsize[0].w, 1e-4);
	float lastExtent = max(GI_CLIPMAP_CB.region_max_and_extent[levelCount - 1u].w, 1e-4);
	float maxDistance = lastExtent * GI_CLIPMAP_CB.miscs3[1];
	float falloff = 0.5 * GI_AO_FALLOFF / lastExtent;

	float startLevel = GI_ClipmapAvailableLevel(position, 0.0);
	if (startLevel < 0.0)
	{
		return vec4(0.0);
	}

	vec3 weight = direction * direction;
	float startVoxel = baseVoxelSize * exp2(startLevel);
	float dst = 0.75 * startVoxel;
	vec3 startPosition = position + normal * (1.25 * startVoxel);
	vec4 coneSample = vec4(0.0);
	float occlusion = 0.0;
	float curSegmentLength = dst;

	for (int stepIdx = 0; stepIdx < 48 && coneSample.a < 0.99 && dst <= maxDistance; ++stepIdx)
	{
		vec3 conePosition = startPosition + direction * dst;
		float diameter = 2.0 * aperture * dst;
		float desired = max(startLevel, log2(max(diameter / baseVoxelSize, 1.0)));
		float mipLevel = GI_ClipmapAvailableLevel(conePosition, desired);
		if (mipLevel < 0.0)
		{
			break;
		}

		float voxelAtMip = baseVoxelSize * exp2(mipLevel);
		float correctionQuotient = curSegmentLength / max(voxelAtMip, 1e-4);

		vec4 anisoSample = GI_SampleClipmapLinearly(conePosition, mipLevel, visibleFace, weight);
		float opacity = clamp(1.0 - pow(max(1.0 - anisoSample.a, 0.0), correctionQuotient), 0.0, 1.0);
		anisoSample.rgb *= (anisoSample.a > 1e-5) ? (opacity / anisoSample.a) : 0.0;
		anisoSample.a = opacity;

		coneSample += (1.0 - coneSample.a) * anisoSample;
		if (traceOcclusion && occlusion < 1.0)
		{
			occlusion += ((1.0 - occlusion) * opacity) / (1.0 + falloff * diameter);
		}

		float dstLast = dst;
		dst += max(diameter, voxelAtMip) * GI_SAMPLING_FACTOR;
		curSegmentLength = dst - dstLast;
	}

	return vec4(GI_SanitizeVec3(coneSample.rgb), traceOcclusion ? clamp(occlusion, 0.0, 1.0) : clamp(coneSample.a, 0.0, 1.0));
}

#elif GI_BACKEND == GI_BACKEND_SVO

#ifdef GI_USE_EXTERNAL_RESOURCES
	#define GI_SVO_CB       voxel
	#define GI_SVO_MIPMAPS  voxelTexMipmap
#else
	layout(binding = GI_BINDING_RADIANCE) uniform sampler3D GI_VoxelTexMipmap[6];
	layout(std140, binding = GI_BINDING_UBO) uniform GI_VoxelSVOInfo
	{
		mat4 viewproj[3];
		mat4 viewproj_inv[3];
		vec4 minpoint_scale;
		vec4 maxpoint_scale;
		uvec4 miscs;
		vec4 miscs2;
		vec4 miscs3;
	} GI_SVOCB;
	#define GI_SVO_CB       GI_SVOCB
	#define GI_SVO_MIPMAPS  GI_VoxelTexMipmap
#endif

vec3 GI_SVOWorldToVoxel(vec3 position)
{
	return (position - GI_SVO_CB.minpoint_scale.xyz) * GI_SVO_CB.minpoint_scale.w;
}

vec4 GI_SVOAnisoSample(vec3 coord, vec3 weight, uvec3 face, float lod)
{
	// voxelTexMipmap mip 0 already has dimension (volDim / 2) whose texel size equals anisoVoxelWorldSize.
	float anisoLevel = max(lod, 0.0);
	return weight.x * textureLod(GI_SVO_MIPMAPS[face.x], coord, anisoLevel)
		 + weight.y * textureLod(GI_SVO_MIPMAPS[face.y], coord, anisoLevel)
		 + weight.z * textureLod(GI_SVO_MIPMAPS[face.z], coord, anisoLevel);
}

bool GI_SVOIntersectWorldAABB(vec3 ro, vec3 rd, out float enter, out float leave)
{
	vec3 invDir = vec3(
		abs(rd.x) > 1e-8 ? (1.0 / rd.x) : 1e8,
		abs(rd.y) > 1e-8 ? (1.0 / rd.y) : 1e8,
		abs(rd.z) > 1e-8 ? (1.0 / rd.z) : 1e8);
	vec3 tempMin = (GI_SVO_CB.minpoint_scale.xyz - ro) * invDir;
	vec3 tempMax = (GI_SVO_CB.maxpoint_scale.xyz - ro) * invDir;
	vec3 v3Max = max(tempMax, tempMin);
	vec3 v3Min = min(tempMax, tempMin);
	leave = min(v3Max.x, min(v3Max.y, v3Max.z));
	enter = max(max(v3Min.x, 0.0), max(v3Min.y, v3Min.z));
	return leave > enter;
}

vec4 GI_TraceCone(vec3 position, vec3 normal, vec3 direction, float aperture, vec3 cameraPos, bool traceOcclusion)
{
	uint volDim = GI_SVO_CB.miscs[0];
	float invExtent = GI_SVO_CB.minpoint_scale.w;
	if (volDim == 0u || invExtent <= 0.0)
	{
		return vec4(0.0);
	}

	uvec3 visibleFace;
	visibleFace.x = (direction.x < 0.0) ? 0u : 1u;
	visibleFace.y = (direction.y < 0.0) ? 2u : 3u;
	visibleFace.z = (direction.z < 0.0) ? 4u : 5u;
	traceOcclusion = traceOcclusion && GI_AO_ALPHA < 1.0;

	float voxelWorldSize = 2.0 / (invExtent * float(volDim));
	vec3 weight = direction * direction;
	float dst = 0.75 * voxelWorldSize;
	vec3 startPosition = position + normal * (1.25 * voxelWorldSize);
	vec4 coneSample = vec4(0.0);
	float occlusion = 0.0;
	float maxDistance = GI_SVO_CB.miscs3[2] / invExtent;
	float falloff = 0.5 * GI_AO_FALLOFF * invExtent;

	float enter = 0.0;
	float leave = 0.0;
	if (!GI_SVOIntersectWorldAABB(startPosition, direction, enter, leave))
	{
		return vec4(0.0);
	}

	// Clamp final cone step continuously onto the AABB boundary wall so discrete step counts never cause wall/sphere stripes.
	float traceEnd = min(maxDistance, max(leave - 0.15 * voxelWorldSize, dst));
	float halfTexel = 0.5 / float(max(volDim / 2u, 1u));
	float curSegmentLength = dst;
	for (int stepIdx = 0; stepIdx < 48 && coneSample.a < 0.99 && dst <= traceEnd + 1e-4; ++stepIdx)
	{
		float sampleDst = min(dst, traceEnd);
		vec3 conePosition = startPosition + direction * sampleDst;
		float diameter = 2.0 * aperture * sampleDst;
		float mipLevel = log2(max(diameter / voxelWorldSize, 1.0));
		vec3 coord = clamp(GI_SVOWorldToVoxel(conePosition), vec3(halfTexel), vec3(1.0 - halfTexel));

		float voxelAtMip = voxelWorldSize * exp2(mipLevel);
		float correctionQuotient = curSegmentLength / max(voxelAtMip, 1e-4);

		vec4 anisoSample = GI_SVOAnisoSample(coord, weight, visibleFace, mipLevel);
		anisoSample.rgb = max(anisoSample.rgb, vec3(0.0));
		anisoSample.a = clamp(anisoSample.a, 0.0, 1.0);
		float opacity = clamp(1.0 - pow(max(1.0 - anisoSample.a, 0.0), correctionQuotient), 0.0, 1.0);
		anisoSample.rgb *= (anisoSample.a > 1e-5) ? (opacity / anisoSample.a) : 0.0;
		anisoSample.a = opacity;
		coneSample += (1.0 - coneSample.a) * anisoSample;

		if (traceOcclusion && occlusion < 1.0)
		{
			occlusion += ((1.0 - occlusion) * opacity) / (1.0 + falloff * diameter);
		}
		if (dst >= traceEnd - 1e-5)
		{
			break;
		}
		float dstLast = dst;
		float nextDst = dst + max(diameter, voxelAtMip) * GI_SAMPLING_FACTOR;
		if (nextDst > traceEnd)
		{
			dst = traceEnd;
			curSegmentLength = max(traceEnd - dstLast, 1e-4);
		}
		else
		{
			dst = nextDst;
			curSegmentLength = dst - dstLast;
		}
	}

	return vec4(GI_SanitizeVec3(coneSample.rgb), traceOcclusion ? clamp(occlusion, 0.0, 1.0) : clamp(coneSample.a, 0.0, 1.0));
}

#else

vec4 GI_TraceCone(vec3 position, vec3 normal, vec3 direction, float aperture, vec3 cameraPos, bool traceOcclusion)
{
	return vec4(0.0);
}

#endif

// Unified diffuse indirect lighting evaluation shared by Clipmap light_pass, SVO light_pass, and RTR.
// singleConeIndex < 0: trace all 6 hemisphere cones; 0..5: trace a single interleaved cone and output its weight.
vec4 GI_EvaluateDiffuse(
	vec3 position,
	vec3 normal,
	vec3 albedo,
	vec3 cameraPos,
	bool traceOcclusion,
	int singleConeIndex,
	out float outConeWeight)
{
	outConeWeight = 1.0;
#if GI_BACKEND == GI_BACKEND_NONE
	return vec4(0.0, 0.0, 0.0, 1.0);
#else
	if (!GI_IsFiniteVec3(position) || !GI_IsFiniteVec3(normal) || !GI_IsFiniteVec3(albedo) ||
		dot(normal, normal) < 1e-8 || max(albedo.r, max(albedo.g, albedo.b)) <= 1e-5)
	{
		return vec4(0.0, 0.0, 0.0, 1.0);
	}

	vec3 N = normalize(normal);
	vec3 guide = (abs(abs(dot(N, vec3(0.0, 1.0, 0.0))) - 1.0) < 1e-2)
		? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
	vec3 right = normalize(guide - dot(N, guide) * N);
	vec3 up = cross(right, N);

	vec4 diffuseTrace = vec4(0.0);
	if (singleConeIndex >= 0 && singleConeIndex < 6)
	{
		vec3 coneDir = normalize(
			GI_DIFFUSE_CONE_DIRECTIONS[singleConeIndex].y * N +
			GI_DIFFUSE_CONE_DIRECTIONS[singleConeIndex].x * right +
			GI_DIFFUSE_CONE_DIRECTIONS[singleConeIndex].z * up);
		diffuseTrace = GI_TraceCone(position, N, coneDir, GI_DIFFUSE_APERTURE, cameraPos, traceOcclusion);
		outConeWeight = GI_DIFFUSE_CONE_WEIGHTS[singleConeIndex];
	}
	else
	{
		for (int i = 0; i < 6; ++i)
		{
			vec3 coneDir = normalize(
				GI_DIFFUSE_CONE_DIRECTIONS[i].y * N +
				GI_DIFFUSE_CONE_DIRECTIONS[i].x * right +
				GI_DIFFUSE_CONE_DIRECTIONS[i].z * up);
#if GI_BACKEND == GI_BACKEND_CLIPMAP
			float w = GI_DIFFUSE_CONE_WEIGHTS[i] / PI;
#elif GI_BACKEND == GI_BACKEND_SVO
			// SVO stores (PI * L) in unorm4x8 to preserve 8-bit precision; divide by PI for cone normalization and PI for radiance L.
			float w = GI_DIFFUSE_CONE_WEIGHTS[i] / (PI * PI);
#else
			float w = GI_DIFFUSE_CONE_WEIGHTS[i] / PI;
#endif
			diffuseTrace += GI_TraceCone(position, N, coneDir, GI_DIFFUSE_APERTURE, cameraPos, traceOcclusion) * w;
		}
		outConeWeight = 1.0;
	}

	vec3 radiance = GI_SanitizeVec3(GI_BOUNCE_STRENGTH * diffuseTrace.rgb * albedo);
	float ao = traceOcclusion ? clamp(1.0 - diffuseTrace.a + GI_AO_ALPHA, 0.0, 1.0) : 1.0;
	return vec4(radiance, ao);
#endif
}

// High-level world-space diffuse GI query matching the active deferred giMask scale.
vec3 GI_QueryDiffuseIndirect(vec3 position, vec3 normal, vec3 albedo, float metallic, vec3 cameraPos)
{
#if GI_BACKEND == GI_BACKEND_NONE
	return vec3(0.0);
#else
	if (metallic >= 0.99)
	{
		return vec3(0.0);
	}
	float unusedWeight = 1.0;
	vec3 gi = GI_EvaluateDiffuse(position, normal, albedo, cameraPos, false, -1, unusedWeight).rgb;
	return GI_SanitizeVec3(gi);
#endif
}

// High-level world-space single-cone specular indirect fallback (no hardcoded skybox factor).
vec3 GI_QuerySpecularIndirect(vec3 position, vec3 normal, vec3 reflectDir, float roughness, vec3 cameraPos)
{
#if GI_BACKEND == GI_BACKEND_NONE
	return vec3(0.0);
#else
	if (dot(normal, reflectDir) <= 0.0)
	{
		return vec3(0.0);
	}
	float aperture = clamp(tan(0.5 * PI * max(roughness, 0.08)), 0.08, 1.0);
	vec3 spec = GI_TraceCone(position, normal, reflectDir, aperture, cameraPos, false).rgb;
#if GI_BACKEND == GI_BACKEND_SVO
	spec *= (1.0 / PI);
#endif
	return GI_SanitizeVec3(spec);
#endif
}

#endif
