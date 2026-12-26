#ifndef LIGHT_BUFFER_H
#define LIGHT_BUFFER_H

#include "shading/light_types.h"

const float LIGHT_PI = 3.14159265;

#ifndef BINDING_LIGHT_DATA_SLOT
#define BINDING_LIGHT_DATA_SLOT BINDING_LIGHT_DATA
#endif

layout(std430, binding = BINDING_LIGHT_DATA_SLOT) readonly buffer LightDataBuffer
{
	GPULightHeader lightHeader;
	GPULight gpuLights[];
};

#ifdef LIGHT_ENABLE_SHADOW_ATLAS
#ifndef BINDING_SHADOW_ATLAS_DATA_SLOT
#define BINDING_SHADOW_ATLAS_DATA_SLOT BINDING_SHADOW_ATLAS_DATA
#endif
layout(std430, binding = BINDING_SHADOW_ATLAS_DATA_SLOT) readonly buffer ShadowAtlasDataBuffer
{
	GPUShadowTile shadowTiles[];
};
layout(binding = BINDING_SHADOW_ATLAS_TEX) uniform sampler2D localShadowAtlas;
#endif

#ifdef LIGHT_ENABLE_CLUSTERED
#ifndef BINDING_CLUSTER_GRID_SLOT
#define BINDING_CLUSTER_GRID_SLOT BINDING_CLUSTER_LIGHT_GRID
#endif
#ifndef BINDING_CLUSTER_INDICES_SLOT
#define BINDING_CLUSTER_INDICES_SLOT BINDING_CLUSTER_LIGHT_INDICES
#endif
layout(std430, binding = BINDING_CLUSTER_GRID_SLOT) readonly buffer ClusterLightGridBuffer
{
	uvec2 clusterLightGrid[]; // x = offset, y = count
};
layout(std430, binding = BINDING_CLUSTER_INDICES_SLOT) readonly buffer ClusterLightIndicesBuffer
{
	uint clusterLightIndices[];
};
#endif

#ifdef LIGHT_ENABLE_LTC
layout(binding = BINDING_LTC1_TEX) uniform sampler2D ltc1LUT;
layout(binding = BINDING_LTC2_TEX) uniform sampler2D ltc2LUT;
#endif

float ComputeRangeWindowAttenuation(float distSq, float invRangeSq)
{
	float factor = distSq * invRangeSq;
	float smoothFactor = clamp(1.0 - factor * factor, 0.0, 1.0);
	return smoothFactor * smoothFactor;
}

float ComputeSmoothDistanceAttenuation(float distSq, float invRangeSq)
{
	return ComputeRangeWindowAttenuation(distSq, invRangeSq) / max(distSq, 1e-4);
}

// Division-free distance attenuation reusing invDist already computed for L normalization.
float ComputeSmoothDistanceAttenFast(float distSq, float invDist, float invRangeSq)
{
	return ComputeRangeWindowAttenuation(distSq, invRangeSq) * min(invDist * invDist, 10000.0);
}

float ComputeSpotAttenuation(vec3 toLightDir, vec3 lightForward, float cosInner, float cosOuter)
{
	float cd = dot(-toLightDir, lightForward);
	float t = clamp((cd - cosOuter) / max(cosInner - cosOuter, 1e-4), 0.0, 1.0);
	return t * t;
}

uint ComputeClusterIndex(vec2 screenUV, float viewDepth)
{
	uvec3 dim = max(lightHeader.clusterDim.xyz, uvec3(1u));
	uint cx = min(uint(clamp(screenUV.x, 0.0, 0.999999) * float(dim.x)), dim.x - 1u);
	uint cy = min(uint(clamp(screenUV.y, 0.0, 0.999999) * float(dim.y)), dim.y - 1u);
	float zClamped = max(viewDepth, max(lightHeader.clusterZParams.z, 1e-4));
	float sliceF = log(zClamped) * lightHeader.clusterZParams.x + lightHeader.clusterZParams.y;
	uint cz = uint(clamp(int(floor(sliceF)), 0, int(dim.z) - 1));
	return (cz * dim.y + cy) * dim.x + cx;
}

#ifdef LIGHT_ENABLE_SHADOW_ATLAS
float LinearizeLocalShadowDepth(float ndcZ, float nearZ, float farZ)
{
	return (nearZ * farZ) / max(farZ - ndcZ * (farZ - nearZ), 1e-5);
}

float SampleLocalShadowTile(int tileIdx, vec3 worldPos, vec3 worldNormal, float lightRange)
{
	if (tileIdx < 0 || uint(tileIdx) >= lightHeader.counts.z)
	{
		return 1.0;
	}
	GPUShadowTile tile = shadowTiles[tileIdx];
	vec3 biasedPos = worldPos + worldNormal * tile.params.y;
	vec4 clipPos = tile.lightViewProj * vec4(biasedPos, 1.0);
	if (clipPos.w <= 1e-5)
	{
		return 1.0;
	}
	vec3 ndc = clipPos.xyz / clipPos.w;
	vec2 tileUV = ndc.xy * 0.5 + 0.5;
	if (any(lessThan(tileUV, vec2(0.0))) || any(greaterThan(tileUV, vec2(1.0))) || ndc.z <= 0.0 || ndc.z >= 1.0)
	{
		return 1.0;
	}

	float texelSize = tile.params.z;
	vec2 baseMin = tile.atlasRect.xy + vec2(texelSize * 1.5);
	vec2 baseMax = tile.atlasRect.xy + tile.atlasRect.zw - vec2(texelSize * 1.5);
	vec2 baseUV = clamp(tile.atlasRect.xy + tileUV * tile.atlasRect.zw, baseMin, baseMax);
	vec2 sampleMin = tile.atlasRect.xy + vec2(texelSize * 0.5);
	vec2 sampleMax = tile.atlasRect.xy + tile.atlasRect.zw - vec2(texelSize * 0.5);

	float nearZ = max(tile.params.w, 1e-3);
	float farZ = max(lightRange, nearZ + 0.1);
	float fragLinear = LinearizeLocalShadowDepth(ndc.z, nearZ, farZ);
	// Constant world-space bias (meters) prevents distance-dependent peter-panning.
	// Convert biased compare depth back to NDC once before the 3x3 PCF loop (saves 9 divs/pixel).
	float worldBias = clamp(tile.params.x * farZ * 0.5, 0.005, 0.08);
	float compareLinear = fragLinear - worldBias;
	if (compareLinear <= nearZ)
	{
		return 1.0;
	}
	float compareNDC = (farZ - (nearZ * farZ) / compareLinear) / (farZ - nearZ);

	float vis = 0.0;
	for (int dy = -1; dy <= 1; ++dy)
	{
		for (int dx = -1; dx <= 1; ++dx)
		{
			vec2 sampleUV = clamp(baseUV + vec2(float(dx), float(dy)) * texelSize, sampleMin, sampleMax);
			float shadowDepth = textureLod(localShadowAtlas, sampleUV, 0.0).r;
			vis += (compareNDC <= shadowDepth) ? 1.0 : 0.0;
		}
	}
	return vis * (1.0 / 9.0);
}

// Fast 1-tap shadow atlas lookup for secondary GI bounce (hemisphere integration naturally filters visibility).
float SampleLocalShadowTileFast(int tileIdx, vec3 worldPos, vec3 worldNormal, float lightRange)
{
	if (tileIdx < 0 || uint(tileIdx) >= lightHeader.counts.z)
	{
		return 1.0;
	}
	GPUShadowTile tile = shadowTiles[tileIdx];
	vec3 biasedPos = worldPos + worldNormal * tile.params.y;
	vec4 clipPos = tile.lightViewProj * vec4(biasedPos, 1.0);
	if (clipPos.w <= 1e-5)
	{
		return 1.0;
	}
	vec3 ndc = clipPos.xyz / clipPos.w;
	vec2 tileUV = ndc.xy * 0.5 + 0.5;
	if (any(lessThan(tileUV, vec2(0.0))) || any(greaterThan(tileUV, vec2(1.0))) || ndc.z <= 0.0 || ndc.z >= 1.0)
	{
		return 1.0;
	}

	float texelSize = tile.params.z;
	vec2 sampleMin = tile.atlasRect.xy + vec2(texelSize * 0.5);
	vec2 sampleMax = tile.atlasRect.xy + tile.atlasRect.zw - vec2(texelSize * 0.5);
	vec2 sampleUV = clamp(tile.atlasRect.xy + tileUV * tile.atlasRect.zw, sampleMin, sampleMax);

	float nearZ = max(tile.params.w, 1e-3);
	float farZ = max(lightRange, nearZ + 0.1);
	float fragLinear = LinearizeLocalShadowDepth(ndc.z, nearZ, farZ);
	float worldBias = clamp(tile.params.x * farZ * 0.5, 0.005, 0.08);
	float compareLinear = fragLinear - worldBias;
	if (compareLinear <= nearZ)
	{
		return 1.0;
	}
	float compareNDC = (farZ - (nearZ * farZ) / compareLinear) / (farZ - nearZ);
	float shadowDepth = textureLod(localShadowAtlas, sampleUV, 0.0).r;
	return (compareNDC <= shadowDepth) ? 1.0 : 0.0;
}

int SelectPointShadowFace(vec3 dir)
{
	vec3 a = abs(dir);
	if (a.x >= a.y && a.x >= a.z) return (dir.x >= 0.0) ? 0 : 1;
	if (a.y >= a.x && a.y >= a.z) return (dir.y >= 0.0) ? 2 : 3;
	return (dir.z >= 0.0) ? 4 : 5;
}

float EvaluateLocalLightShadow(GPULight l, vec3 worldPos, vec3 worldNormal)
{
	if ((lightHeader.counts.w & LIGHT_HEADER_SHADOW_ATLAS) == 0u)
	{
		return 1.0;
	}
	int baseIdx = GetLightShadowBaseIndex(l);
	if (baseIdx < 0)
	{
		return 1.0;
	}
	float lightRange = l.positionAndRange.w;
	uint type = GetLightType(l);
	if (type == LIGHT_TYPE_SPOT)
	{
		return SampleLocalShadowTile(baseIdx, worldPos, worldNormal, lightRange);
	}
	else if (type == LIGHT_TYPE_POINT)
	{
		vec3 lightToFrag = worldPos - l.positionAndRange.xyz;
		int face = SelectPointShadowFace(lightToFrag);
		return SampleLocalShadowTile(baseIdx + face, worldPos, worldNormal, lightRange);
	}
	return 1.0;
}

float EvaluateLocalLightShadowFast(GPULight l, vec3 worldPos, vec3 worldNormal)
{
	if ((lightHeader.counts.w & LIGHT_HEADER_SHADOW_ATLAS) == 0u)
	{
		return 1.0;
	}
	int baseIdx = GetLightShadowBaseIndex(l);
	if (baseIdx < 0)
	{
		return 1.0;
	}
	float lightRange = l.positionAndRange.w;
	uint type = GetLightType(l);
	if (type == LIGHT_TYPE_SPOT)
	{
		return SampleLocalShadowTileFast(baseIdx, worldPos, worldNormal, lightRange);
	}
	else if (type == LIGHT_TYPE_POINT)
	{
		vec3 lightToFrag = worldPos - l.positionAndRange.xyz;
		int face = SelectPointShadowFace(lightToFrag);
		return SampleLocalShadowTileFast(baseIdx + face, worldPos, worldNormal, lightRange);
	}
	return 1.0;
}
#endif

// Area light LTC helpers (Heitz 2016 exact horizon clipping + Z-only edge integration)
float LTC_IntegrateEdgeZ(vec3 v1, vec3 v2)
{
	float x = dot(v1, v2);
	float y = abs(x);
	float a = 0.8543985 + (0.4965155 + 0.0145206 * y) * y;
	float b = 3.4175940 + (4.1616724 + y) * y;
	float v = a / b;
	float theta_sintheta = (x > 0.0) ? v : (0.5 * inversesqrt(max(1.0 - x * x, 1e-7)) - v);
	return (v1.x * v2.y - v1.y * v2.x) * theta_sintheta;
}

void LTC_ClipQuadToHorizon(inout vec3 L[5], out int n)
{
	int config = 0;
	if (L[0].z > 0.0) config += 1;
	if (L[1].z > 0.0) config += 2;
	if (L[2].z > 0.0) config += 4;
	if (L[3].z > 0.0) config += 8;

	n = 0;
	if (config == 0)
	{
		// clipped away completely
	}
	else if (config == 1)
	{
		n = 3;
		L[1] = -L[1].z * L[0] + L[0].z * L[1];
		L[2] = -L[3].z * L[0] + L[0].z * L[3];
	}
	else if (config == 2)
	{
		n = 3;
		L[0] = -L[0].z * L[1] + L[1].z * L[0];
		L[2] = -L[2].z * L[1] + L[1].z * L[2];
	}
	else if (config == 3)
	{
		n = 4;
		L[2] = -L[2].z * L[1] + L[1].z * L[2];
		L[3] = -L[3].z * L[0] + L[0].z * L[3];
	}
	else if (config == 4)
	{
		n = 3;
		L[0] = -L[3].z * L[2] + L[2].z * L[3];
		L[1] = -L[1].z * L[2] + L[2].z * L[1];
	}
	else if (config == 5)
	{
		n = 0;
	}
	else if (config == 6)
	{
		n = 4;
		L[0] = -L[0].z * L[1] + L[1].z * L[0];
		L[3] = -L[3].z * L[2] + L[2].z * L[3];
	}
	else if (config == 7)
	{
		n = 5;
		L[4] = -L[3].z * L[0] + L[0].z * L[3];
		L[3] = -L[3].z * L[2] + L[2].z * L[3];
	}
	else if (config == 8)
	{
		n = 3;
		L[0] = -L[0].z * L[3] + L[3].z * L[0];
		L[1] = -L[2].z * L[3] + L[3].z * L[2];
		L[2] = L[3];
	}
	else if (config == 9)
	{
		n = 4;
		L[1] = -L[1].z * L[0] + L[0].z * L[1];
		L[2] = -L[2].z * L[3] + L[3].z * L[2];
	}
	else if (config == 10)
	{
		n = 0;
	}
	else if (config == 11)
	{
		n = 5;
		L[4] = L[3];
		L[3] = -L[2].z * L[3] + L[3].z * L[2];
		L[2] = -L[2].z * L[1] + L[1].z * L[2];
	}
	else if (config == 12)
	{
		n = 4;
		L[1] = -L[1].z * L[2] + L[2].z * L[1];
		L[0] = -L[0].z * L[3] + L[3].z * L[0];
	}
	else if (config == 13)
	{
		n = 5;
		L[4] = L[3];
		L[3] = L[2];
		L[2] = -L[1].z * L[2] + L[2].z * L[1];
		L[1] = -L[1].z * L[0] + L[0].z * L[1];
	}
	else if (config == 14)
	{
		n = 5;
		L[4] = -L[0].z * L[3] + L[3].z * L[0];
		L[0] = -L[0].z * L[1] + L[1].z * L[0];
	}
	else if (config == 15)
	{
		n = 4;
	}

	if (n == 3) L[3] = L[0];
	if (n == 4) L[4] = L[0];
}

// 3-vec linear-algebra LTC transform: transforms (toCenter, ex, ey) instead of 4 corners (-25% mat3 muls),
// Z-only edge integration (-66% cross ALU), and exact n-vertex normalization (zero uninitialized L[4] UB).
float LTC_IntegrateAreaBasisZ(vec3 toCenter, vec3 ex, vec3 ey, mat3 xform, bool behind)
{
	vec3 tc = xform * toCenter;
	vec3 tx = xform * ex;
	vec3 ty = xform * ey;

	vec3 L[5];
	L[0] = tc - tx - ty;
	L[1] = tc + tx - ty;
	L[2] = tc + tx + ty;
	L[3] = tc - tx + ty;

	int n = 0;
	LTC_ClipQuadToHorizon(L, n);
	if (n == 0)
	{
		return 0.0;
	}

	L[0] = normalize(L[0]);
	L[1] = normalize(L[1]);
	L[2] = normalize(L[2]);
	float sumZ = LTC_IntegrateEdgeZ(L[0], L[1]) + LTC_IntegrateEdgeZ(L[1], L[2]);
	if (n == 3)
	{
		sumZ += LTC_IntegrateEdgeZ(L[2], L[0]);
	}
	else
	{
		L[3] = normalize(L[3]);
		sumZ += LTC_IntegrateEdgeZ(L[2], L[3]);
		if (n == 4)
		{
			sumZ += LTC_IntegrateEdgeZ(L[3], L[0]);
		}
		else
		{
			L[4] = normalize(L[4]);
			sumZ += LTC_IntegrateEdgeZ(L[3], L[4]) + LTC_IntegrateEdgeZ(L[4], L[0]);
		}
	}

	return max(behind ? -sumZ : sumZ, 0.0);
}

mat3 LTC_BuildTangentBasisT(vec3 N, vec3 V)
{
	vec3 T1 = V - N * dot(V, N);
	float t1LenSq = dot(T1, T1);
	if (t1LenSq < 1e-6)
	{
		vec3 up = abs(N.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
		T1 = normalize(cross(up, N));
	}
	else
	{
		T1 *= inversesqrt(t1LenSq);
	}
	vec3 T2 = cross(N, T1);
	return transpose(mat3(T1, T2, N));
}

#ifdef LIGHTING_EVALUATE_H
#ifdef LIGHT_ENABLE_LTC
vec3 EvaluateRectAreaLightLTC(
	MaterialSurface material,
	vec3 worldPos,
	vec3 N,
	vec3 V,
	GPULight l,
	float visibility,
	out vec3 outDiffuse,
	out vec3 outSpecular)
{
	outDiffuse = vec3(0.0);
	outSpecular = vec3(0.0);

	vec3 toCenter = l.positionAndRange.xyz - worldPos;
	float range = l.positionAndRange.w;
	float distSq = dot(toCenter, toCenter);
	if (range > 0.0 && distSq >= range * range)
	{
		return vec3(0.0);
	}

	bool behind = (dot(toCenter, l.directionAndType.xyz) > 0.0);
	bool twoSided = (GetLightFlags(l) & LIGHT_FLAG_TWO_SIDED) != 0u;
	if (behind && !twoSided)
	{
		return vec3(0.0);
	}

	mat3 basisT = LTC_BuildTangentBasisT(N, V);
	vec3 ex = l.areaRightAndShadowIdx.xyz * l.shapeParams.x;
	vec3 ey = l.areaUpAndShadowBias.xyz * l.shapeParams.y;

	float diffForm = LTC_IntegrateAreaBasisZ(toCenter, ex, ey, basisT, behind);
	if (diffForm <= 0.0)
	{
		return vec3(0.0);
	}

	float NdotV = clamp(dot(N, V), 0.0, 1.0);
	vec2 uv = vec2(clamp(material.roughness, 0.02, 1.0), sqrt(max(1.0 - NdotV, 0.0)));
	uv = uv * (63.0 / 64.0) + (0.5 / 64.0);

	vec4 t1 = textureLod(ltc1LUT, uv, 0.0);
	vec4 t2 = textureLod(ltc2LUT, uv, 0.0);

	mat3 Minv = mat3(
		vec3(t1.x, 0.0, t1.z),
		vec3(0.0, t1.w, 0.0),
		vec3(t1.y, 0.0, 1.0)
	);
	float specForm = LTC_IntegrateAreaBasisZ(toCenter, ex, ey, Minv * basisT, behind);

	vec3 F0 = mix(vec3(0.04), material.baseColor, material.metallic);
	vec3 specBRDF = F0 * t2.x + (vec3(1.0) - F0) * t2.y;
	vec3 diffBRDF = (vec3(1.0) - F0) * (1.0 - material.metallic) * material.baseColor;

	float windowAtten = (range > 0.0) ? ComputeRangeWindowAttenuation(distSq, l.shapeParams.z) : 1.0;

	vec3 radiance = l.colorAndVolumetric.rgb * windowAtten;
	outDiffuse = diffBRDF * diffForm * radiance;
	outSpecular = specBRDF * specForm * radiance;
	return (outDiffuse + outSpecular) * visibility;
}
#else
vec3 EvaluateRectAreaLightDiffuseOnly(
	MaterialSurface material,
	vec3 worldPos,
	vec3 N,
	vec3 V,
	GPULight l,
	float visibility,
	out vec3 outDiffuse,
	out vec3 outSpecular)
{
	outDiffuse = vec3(0.0);
	outSpecular = vec3(0.0);

	vec3 toCenter = l.positionAndRange.xyz - worldPos;
	float range = l.positionAndRange.w;
	float distSq = dot(toCenter, toCenter);
	if (range > 0.0 && distSq >= range * range)
	{
		return vec3(0.0);
	}

	bool behind = (dot(toCenter, l.directionAndType.xyz) > 0.0);
	bool twoSided = (GetLightFlags(l) & LIGHT_FLAG_TWO_SIDED) != 0u;
	if (behind && !twoSided)
	{
		return vec3(0.0);
	}

	mat3 basisT = LTC_BuildTangentBasisT(N, V);
	vec3 ex = l.areaRightAndShadowIdx.xyz * l.shapeParams.x;
	vec3 ey = l.areaUpAndShadowBias.xyz * l.shapeParams.y;

	float diffForm = LTC_IntegrateAreaBasisZ(toCenter, ex, ey, basisT, behind);
	if (diffForm <= 0.0)
	{
		return vec3(0.0);
	}

	float windowAtten = (range > 0.0) ? ComputeRangeWindowAttenuation(distSq, l.shapeParams.z) : 1.0;

	vec3 F0 = mix(vec3(0.04), material.baseColor, material.metallic);
	vec3 radiance = l.colorAndVolumetric.rgb * windowAtten;
	outDiffuse = (vec3(1.0) - F0) * (1.0 - material.metallic) * material.baseColor * diffForm * radiance;
	return outDiffuse * visibility;
}
#endif

// Evaluate any single punctual or area light (directional / point / spot / rect area)
vec3 EvaluateGPULight(
	MaterialSurface material,
	vec3 worldPos,
	vec3 N,
	vec3 V,
	GPULight l,
	float visibility,
	out vec3 outUnshadowedLo,
	out vec3 outDiffuse,
	out vec3 outSpecular)
{
	outUnshadowedLo = vec3(0.0);
	outDiffuse = vec3(0.0);
	outSpecular = vec3(0.0);

	uint type = GetLightType(l);
	if (type == LIGHT_TYPE_DIRECTIONAL)
	{
		vec3 L = normalize(-l.directionAndType.xyz);
		DirectLightEval d = EvaluateDirectLightDetailed(material, N, V, L, l.colorAndVolumetric.rgb, visibility);
		outUnshadowedLo = d.unshadowedLo;
		outDiffuse = d.diffuse * l.colorAndVolumetric.rgb * d.NdotL;
		outSpecular = d.specular * l.colorAndVolumetric.rgb * d.NdotL;
		return d.shadowedLo;
	}
	else if (type == LIGHT_TYPE_POINT)
	{
		vec3 toLight = l.positionAndRange.xyz - worldPos;
		float distSq = dot(toLight, toLight);
		float range = l.positionAndRange.w;
		if (distSq >= range * range || distSq < 1e-8)
		{
			return vec3(0.0);
		}
		float invDist = inversesqrt(distSq);
		vec3 L = toLight * invDist;
		float atten = ComputeSmoothDistanceAttenuation(distSq, l.shapeParams.y);
		DirectLightEval d = EvaluateDirectLightDetailed(material, N, V, L, l.colorAndVolumetric.rgb * atten, visibility);
		outUnshadowedLo = d.unshadowedLo;
		outDiffuse = d.diffuse * l.colorAndVolumetric.rgb * atten * d.NdotL;
		outSpecular = d.specular * l.colorAndVolumetric.rgb * atten * d.NdotL;
		return d.shadowedLo;
	}
	else if (type == LIGHT_TYPE_SPOT)
	{
		vec3 toLight = l.positionAndRange.xyz - worldPos;
		float distSq = dot(toLight, toLight);
		float range = l.positionAndRange.w;
		if (distSq >= range * range || distSq < 1e-8)
		{
			return vec3(0.0);
		}
		float invDist = inversesqrt(distSq);
		vec3 L = toLight * invDist;
		float spotAtten = ComputeSpotAttenuation(L, normalize(l.directionAndType.xyz), l.shapeParams.x, l.shapeParams.y);
		if (spotAtten <= 0.0)
		{
			return vec3(0.0);
		}
		float atten = ComputeSmoothDistanceAttenuation(distSq, l.shapeParams.z) * spotAtten;
		DirectLightEval d = EvaluateDirectLightDetailed(material, N, V, L, l.colorAndVolumetric.rgb * atten, visibility);
		outUnshadowedLo = d.unshadowedLo;
		outDiffuse = d.diffuse * l.colorAndVolumetric.rgb * atten * d.NdotL;
		outSpecular = d.specular * l.colorAndVolumetric.rgb * atten * d.NdotL;
		return d.shadowedLo;
	}
	else if (type == LIGHT_TYPE_RECT_AREA)
	{
#ifdef LIGHT_ENABLE_LTC
		vec3 shadowed = EvaluateRectAreaLightLTC(material, worldPos, N, V, l, visibility, outDiffuse, outSpecular);
#else
		// Exact polygon diffuse fallback for RT / non-LTC shaders
		vec3 shadowed = EvaluateRectAreaLightDiffuseOnly(material, worldPos, N, V, l, visibility, outDiffuse, outSpecular);
#endif
		outUnshadowedLo = outDiffuse + outSpecular;
		return shadowed;
	}
	return vec3(0.0);
}
#ifdef LIGHT_ENABLE_SHADOW_ATLAS
float EvaluatePointLightShadow(GPULight l, vec3 worldPos, vec3 worldNormal)
{
	if ((lightHeader.counts.w & LIGHT_HEADER_SHADOW_ATLAS) == 0u)
	{
		return 1.0;
	}
	int baseIdx = GetLightShadowBaseIndex(l);
	if (baseIdx < 0)
	{
		return 1.0;
	}
	vec3 lightToFrag = worldPos - l.positionAndRange.xyz;
	int face = SelectPointShadowFace(lightToFrag);
	return SampleLocalShadowTile(baseIdx + face, worldPos, worldNormal, l.positionAndRange.w);
}

float EvaluateSpotLightShadow(GPULight l, vec3 worldPos, vec3 worldNormal)
{
	if ((lightHeader.counts.w & LIGHT_HEADER_SHADOW_ATLAS) == 0u)
	{
		return 1.0;
	}
	int baseIdx = GetLightShadowBaseIndex(l);
	if (baseIdx < 0)
	{
		return 1.0;
	}
	return SampleLocalShadowTile(baseIdx, worldPos, worldNormal, l.positionAndRange.w);
}
#endif

// Specialized, zero-branch per-type evaluators that reject by range, backface (NdotL <= 0),
// and spot cone BEFORE sampling the 9-tap PCF local shadow atlas.
vec3 EvaluatePointLight(
	MaterialSurface material,
	vec3 worldPos,
	vec3 N,
	vec3 V,
	GPULight l,
	bool sampleShadow,
	out vec3 outUnshadowedLo,
	out vec3 outDiffuse,
	out vec3 outSpecular)
{
	outUnshadowedLo = vec3(0.0);
	outDiffuse = vec3(0.0);
	outSpecular = vec3(0.0);

	vec3 toLight = l.positionAndRange.xyz - worldPos;
	float distSq = dot(toLight, toLight);
	float range = l.positionAndRange.w;
	if (distSq >= range * range || distSq < 1e-8)
	{
		return vec3(0.0);
	}
	float invDist = inversesqrt(distSq);
	vec3 L = toLight * invDist;
	if (dot(N, L) <= 0.0)
	{
		return vec3(0.0);
	}
	float visibility = 1.0;
#ifdef LIGHT_ENABLE_SHADOW_ATLAS
	if (sampleShadow)
	{
		visibility = EvaluatePointLightShadow(l, worldPos, N);
	}
#endif
	float atten = ComputeSmoothDistanceAttenuation(distSq, l.shapeParams.y);
	DirectLightEval d = EvaluateDirectLightDetailed(material, N, V, L, l.colorAndVolumetric.rgb * atten, visibility);
	outUnshadowedLo = d.unshadowedLo;
	outDiffuse = d.diffuse * l.colorAndVolumetric.rgb * atten * d.NdotL;
	outSpecular = d.specular * l.colorAndVolumetric.rgb * atten * d.NdotL;
	return d.shadowedLo;
}

vec3 EvaluateSpotLight(
	MaterialSurface material,
	vec3 worldPos,
	vec3 N,
	vec3 V,
	GPULight l,
	bool sampleShadow,
	out vec3 outUnshadowedLo,
	out vec3 outDiffuse,
	out vec3 outSpecular)
{
	outUnshadowedLo = vec3(0.0);
	outDiffuse = vec3(0.0);
	outSpecular = vec3(0.0);

	vec3 toLight = l.positionAndRange.xyz - worldPos;
	float distSq = dot(toLight, toLight);
	float range = l.positionAndRange.w;
	if (distSq >= range * range || distSq < 1e-8)
	{
		return vec3(0.0);
	}
	float invDist = inversesqrt(distSq);
	vec3 L = toLight * invDist;
	if (dot(N, L) <= 0.0)
	{
		return vec3(0.0);
	}
	float spotAtten = ComputeSpotAttenuation(L, normalize(l.directionAndType.xyz), l.shapeParams.x, l.shapeParams.y);
	if (spotAtten <= 0.0)
	{
		return vec3(0.0);
	}
	float visibility = 1.0;
#ifdef LIGHT_ENABLE_SHADOW_ATLAS
	if (sampleShadow)
	{
		visibility = EvaluateSpotLightShadow(l, worldPos, N);
	}
#endif
	float atten = ComputeSmoothDistanceAttenuation(distSq, l.shapeParams.z) * spotAtten;
	DirectLightEval d = EvaluateDirectLightDetailed(material, N, V, L, l.colorAndVolumetric.rgb * atten, visibility);
	outUnshadowedLo = d.unshadowedLo;
	outDiffuse = d.diffuse * l.colorAndVolumetric.rgb * atten * d.NdotL;
	outSpecular = d.specular * l.colorAndVolumetric.rgb * atten * d.NdotL;
	return d.shadowedLo;
}

vec3 EvaluateRectAreaLight(
	MaterialSurface material,
	vec3 worldPos,
	vec3 N,
	vec3 V,
	GPULight l,
	float visibility,
	out vec3 outUnshadowedLo,
	out vec3 outDiffuse,
	out vec3 outSpecular)
{
	outUnshadowedLo = vec3(0.0);
	outDiffuse = vec3(0.0);
	outSpecular = vec3(0.0);
#ifdef LIGHT_ENABLE_LTC
	vec3 shadowed = EvaluateRectAreaLightLTC(material, worldPos, N, V, l, visibility, outDiffuse, outSpecular);
#else
	vec3 shadowed = EvaluateRectAreaLightDiffuseOnly(material, worldPos, N, V, l, visibility, outDiffuse, outSpecular);
#endif
	outUnshadowedLo = outDiffuse + outSpecular;
	return shadowed;
}

vec3 EvaluateGPULightWithLocalShadow(
	MaterialSurface material,
	vec3 worldPos,
	vec3 N,
	vec3 V,
	GPULight l,
	out vec3 outUnshadowedLo,
	out vec3 outDiffuse,
	out vec3 outSpecular)
{
	uint type = GetLightType(l);
	if (type == LIGHT_TYPE_POINT)
	{
		return EvaluatePointLight(material, worldPos, N, V, l, true, outUnshadowedLo, outDiffuse, outSpecular);
	}
	else if (type == LIGHT_TYPE_SPOT)
	{
		return EvaluateSpotLight(material, worldPos, N, V, l, true, outUnshadowedLo, outDiffuse, outSpecular);
	}
	else if (type == LIGHT_TYPE_RECT_AREA)
	{
		return EvaluateRectAreaLight(material, worldPos, N, V, l, 1.0, outUnshadowedLo, outDiffuse, outSpecular);
	}
	return EvaluateGPULight(material, worldPos, N, V, l, 1.0, outUnshadowedLo, outDiffuse, outSpecular);
}
#endif

// Energy-consistent diffuse-only evaluation for GI radiance injection (SDFGI / Voxel GI)
vec3 EvaluateGPULightDiffuse(vec3 albedo, float metallic, vec3 worldPos, vec3 N, GPULight l, float visibility)
{
	vec3 F0 = mix(vec3(0.04), albedo, metallic);
	vec3 diffuseBRDF = (vec3(1.0) - F0) * (1.0 - metallic) * albedo / LIGHT_PI;

	uint type = GetLightType(l);
	if (type == LIGHT_TYPE_DIRECTIONAL)
	{
		vec3 L = normalize(-l.directionAndType.xyz);
		float NdotL = max(dot(N, L), 0.0);
		return diffuseBRDF * l.colorAndVolumetric.rgb * NdotL * visibility;
	}
	else if (type == LIGHT_TYPE_POINT)
	{
		vec3 toLight = l.positionAndRange.xyz - worldPos;
		float distSq = dot(toLight, toLight);
		float range = l.positionAndRange.w;
		if (distSq >= range * range || distSq < 1e-8) return vec3(0.0);
		vec3 L = toLight * inversesqrt(distSq);
		float NdotL = max(dot(N, L), 0.0);
		float atten = ComputeSmoothDistanceAttenuation(distSq, l.shapeParams.y);
		return diffuseBRDF * l.colorAndVolumetric.rgb * (atten * NdotL * visibility);
	}
	else if (type == LIGHT_TYPE_SPOT)
	{
		vec3 toLight = l.positionAndRange.xyz - worldPos;
		float distSq = dot(toLight, toLight);
		float range = l.positionAndRange.w;
		if (distSq >= range * range || distSq < 1e-8) return vec3(0.0);
		vec3 L = toLight * inversesqrt(distSq);
		float spotAtten = ComputeSpotAttenuation(L, normalize(l.directionAndType.xyz), l.shapeParams.x, l.shapeParams.y);
		if (spotAtten <= 0.0) return vec3(0.0);
		float NdotL = max(dot(N, L), 0.0);
		float atten = ComputeSmoothDistanceAttenuation(distSq, l.shapeParams.z) * spotAtten;
		return diffuseBRDF * l.colorAndVolumetric.rgb * (atten * NdotL * visibility);
	}
	else if (type == LIGHT_TYPE_RECT_AREA)
	{
		vec3 toCenter = l.positionAndRange.xyz - worldPos;
		float distSq = dot(toCenter, toCenter);
		float range = l.positionAndRange.w;
		if (range > 0.0 && distSq >= range * range) return vec3(0.0);
		bool behind = (dot(toCenter, l.directionAndType.xyz) > 0.0);
		bool twoSided = (GetLightFlags(l) & LIGHT_FLAG_TWO_SIDED) != 0u;
		if (behind && !twoSided) return vec3(0.0);
		mat3 basisT = LTC_BuildTangentBasisT(N, N);
		vec3 ex = l.areaRightAndShadowIdx.xyz * l.shapeParams.x;
		vec3 ey = l.areaUpAndShadowBias.xyz * l.shapeParams.y;
		float diffForm = LTC_IntegrateAreaBasisZ(toCenter, ex, ey, basisT, behind);
		if (diffForm <= 0.0) return vec3(0.0);
		float windowAtten = (range > 0.0) ? ComputeRangeWindowAttenuation(distSq, l.shapeParams.z) : 1.0;
		// diffForm = (1/PI)*integral(cos theta d_omega), matching EvaluateRectAreaLightLTC diffuse exactly.
		return (vec3(1.0) - F0) * (1.0 - metallic) * albedo * (diffForm * windowAtten * visibility) * l.colorAndVolumetric.rgb;
	}
	return vec3(0.0);
}

// Fast local-light diffuse bounce evaluator for GI: rejects range, backface, and spot cone BEFORE 1-tap shadow fetch.
vec3 EvaluateGPULightDiffuseShadowedFast(vec3 albedo, float metallic, vec3 worldPos, vec3 N, GPULight l)
{
	vec3 F0 = mix(vec3(0.04), albedo, metallic);
	vec3 diffScale = (vec3(1.0) - F0) * (1.0 - metallic) * albedo;

	uint type = GetLightType(l);
	if (type == LIGHT_TYPE_POINT)
	{
		vec3 toLight = l.positionAndRange.xyz - worldPos;
		float distSq = dot(toLight, toLight);
		float range = l.positionAndRange.w;
		if (distSq >= range * range || distSq < 1e-8) return vec3(0.0);
		float invDist = inversesqrt(distSq);
		vec3 L = toLight * invDist;
		float NdotL = dot(N, L);
		if (NdotL <= 0.0) return vec3(0.0);
		float vis = 1.0;
#ifdef LIGHT_ENABLE_SHADOW_ATLAS
		vis = EvaluateLocalLightShadowFast(l, worldPos, N);
		if (vis <= 0.0) return vec3(0.0);
#endif
		float atten = ComputeSmoothDistanceAttenFast(distSq, invDist, l.shapeParams.y);
		return diffScale * l.colorAndVolumetric.rgb * (atten * NdotL * vis / LIGHT_PI);
	}
	else if (type == LIGHT_TYPE_SPOT)
	{
		vec3 toLight = l.positionAndRange.xyz - worldPos;
		float distSq = dot(toLight, toLight);
		float range = l.positionAndRange.w;
		if (distSq >= range * range || distSq < 1e-8) return vec3(0.0);
		float invDist = inversesqrt(distSq);
		vec3 L = toLight * invDist;
		float NdotL = dot(N, L);
		if (NdotL <= 0.0) return vec3(0.0);
		float spotAtten = ComputeSpotAttenuation(L, normalize(l.directionAndType.xyz), l.shapeParams.x, l.shapeParams.y);
		if (spotAtten <= 0.0) return vec3(0.0);
		float vis = 1.0;
#ifdef LIGHT_ENABLE_SHADOW_ATLAS
		vis = EvaluateLocalLightShadowFast(l, worldPos, N);
		if (vis <= 0.0) return vec3(0.0);
#endif
		float atten = ComputeSmoothDistanceAttenFast(distSq, invDist, l.shapeParams.z) * spotAtten;
		return diffScale * l.colorAndVolumetric.rgb * (atten * NdotL * vis / LIGHT_PI);
	}
	else if (type == LIGHT_TYPE_RECT_AREA)
	{
		vec3 toCenter = l.positionAndRange.xyz - worldPos;
		float distSq = dot(toCenter, toCenter);
		float range = l.positionAndRange.w;
		if (range > 0.0 && distSq >= range * range) return vec3(0.0);
		bool behind = (dot(toCenter, l.directionAndType.xyz) > 0.0);
		bool twoSided = (GetLightFlags(l) & LIGHT_FLAG_TWO_SIDED) != 0u;
		if (behind && !twoSided) return vec3(0.0);
		mat3 basisT = LTC_BuildTangentBasisT(N, N);
		vec3 ex = l.areaRightAndShadowIdx.xyz * l.shapeParams.x;
		vec3 ey = l.areaUpAndShadowBias.xyz * l.shapeParams.y;
		float diffForm = LTC_IntegrateAreaBasisZ(toCenter, ex, ey, basisT, behind);
		if (diffForm <= 0.0) return vec3(0.0);
		float windowAtten = (range > 0.0) ? ComputeRangeWindowAttenuation(distSq, l.shapeParams.z) : 1.0;
		return diffScale * (diffForm * windowAtten) * l.colorAndVolumetric.rgb;
	}
	return vec3(0.0);
}

#endif
