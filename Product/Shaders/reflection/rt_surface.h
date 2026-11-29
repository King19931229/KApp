#ifndef RT_SURFACE_H
#define RT_SURFACE_H

#include "reflection/reflection_common.h"
#include "gpuscene/gpuscene_define.h"
#include "material/material_types.h"

// Callers must define these binding macros before including reflection/rt_surface.h:
//   BINDING_RT_INSTANCE_MAPPING
//   BINDING_RT_INSTANCE_DATA
//   BINDING_RT_MESH_STATE
//   BINDING_RT_INDEX_DATA
//   BINDING_RT_POINT_NORMAL_UV
//   BINDING_RT_TANGENT_BINORMAL

#define RT_VF_BIT_POINT_NORMAL_UV        (1u << 0u)
#define RT_VF_BIT_TANGENT_BINORMAL       (1u << 1u)
#define RT_VF_BIT_BLEND_WEIGHTS_INDICES  (1u << 2u)

layout(std430, binding = BINDING_RT_INSTANCE_MAPPING) readonly buffer RTInstanceMappingPackBuffer
{
	RTInstanceMapping RTInstanceMappings[];
};

layout(std430, binding = BINDING_RT_INSTANCE_DATA) readonly buffer RTInstanceDataPackBuffer
{
	InstanceStruct RTInstanceData[];
};

layout(std430, binding = BINDING_RT_MESH_STATE) readonly buffer RTMeshStatePackBuffer
{
	MeshStateStruct RTMeshState[];
};

layout(std430, binding = BINDING_RT_INDEX_DATA) readonly buffer RTIndexDataPackBuffer
{
	uint RTIndexData[];
};

layout(std430, binding = BINDING_RT_POINT_NORMAL_UV) readonly buffer RTPointNormalUVPackBuffer
{
	float RTPointNormalUVData[];
};

layout(std430, binding = BINDING_RT_TANGENT_BINORMAL) readonly buffer RTTangentBinormalPackBuffer
{
	float RTTangentBinormalData[];
};

struct ReconstructedRTSurface
{
	MaterialEvalInput materialInput;
	float triangleLODConstant; // 0.5 * log2(T_a / P_a) for Ray Cone LOD
	float positionError;       // |reconstructedPos - (ray.origin + ray.direction * hitT)|
	uint gpuSceneInstanceIndex;
	uint meshStateIndex;
	uint vertexFormatMask;
	bool valid;
};

void RTBuildOrthonormalBasis(vec3 n, out vec3 t, out vec3 b)
{
	vec3 up = abs(n.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
	t = normalize(cross(up, n));
	b = cross(n, t);
}

void RTLoadPointNormalUV(uint vertexIndex, out vec3 pos, out vec3 normal, out vec2 uv)
{
	uint base = vertexIndex * 8u;
	pos = vec3(RTPointNormalUVData[base + 0u], RTPointNormalUVData[base + 1u], RTPointNormalUVData[base + 2u]);
	normal = vec3(RTPointNormalUVData[base + 3u], RTPointNormalUVData[base + 4u], RTPointNormalUVData[base + 5u]);
	uv = vec2(RTPointNormalUVData[base + 6u], RTPointNormalUVData[base + 7u]);
}

void RTLoadTangentBinormal(uint vertexIndex, out vec3 tangent, out vec3 binormal)
{
	uint base = vertexIndex * 6u;
	tangent = vec3(RTTangentBinormalData[base + 0u], RTTangentBinormalData[base + 1u], RTTangentBinormalData[base + 2u]);
	binormal = vec3(RTTangentBinormalData[base + 3u], RTTangentBinormalData[base + 4u], RTTangentBinormalData[base + 5u]);
}

vec3 RTSafeNormalize(vec3 v, vec3 fallback)
{
	float lenSq = dot(v, v);
	if (lenSq > 1e-12 && !isnan(lenSq) && !isinf(lenSq))
	{
		return v * inversesqrt(lenSq);
	}
	return fallback;
}

// Compute Ray Cone texture LOD (Akenine-Moller et al., RT Gems II Eq. 34).
float ComputeRayConeTextureLOD(
	vec3 rayDir,
	vec3 geometricNormal,
	float coneSpreadAngle,
	float hitT,
	float triangleLODConstant,
	ivec2 texSize)
{
	float coneWidth = max(abs(coneSpreadAngle) * max(hitT, 0.0), 1e-5);
	float ndotv = max(abs(dot(rayDir, geometricNormal)), 0.05);
	float wh = max(float(texSize.x) * float(texSize.y), 1.0);
	float lambda = triangleLODConstant + log2(coneWidth) - log2(ndotv) + 0.5 * log2(wh);
	if (isnan(lambda) || isinf(lambda))
	{
		return 0.0;
	}
	return clamp(lambda, 0.0, 12.0);
}

ReconstructedRTSurface ReconstructRTSurface(
	ReflectionRay ray,
	RTIntersection hit,
	uint instanceMappingCount)
{
	ReconstructedRTSurface outSurf;
	outSurf.valid = false;
	outSurf.triangleLODConstant = 0.0;
	outSurf.positionError = 0.0;
	outSurf.gpuSceneInstanceIndex = REFLECTION_INVALID_ID;
	outSurf.meshStateIndex = REFLECTION_INVALID_ID;
	outSurf.vertexFormatMask = 0u;

	if ((hit.flags & RT_INTERSECTION_FLAG_HIT) == 0u)
	{
		return outSurf;
	}
	if (hit.instanceCustomIndex == REFLECTION_INVALID_ID || hit.instanceCustomIndex >= instanceMappingCount)
	{
		return outSurf;
	}

	RTInstanceMapping mapping = RTInstanceMappings[hit.instanceCustomIndex];
	if (mapping.gpuSceneInstanceIndex == REFLECTION_INVALID_ID ||
		mapping.meshStateIndex == REFLECTION_INVALID_ID ||
		mapping.materialID == REFLECTION_INVALID_ID)
	{
		return outSurf;
	}

	MeshStateStruct meshState = RTMeshState[mapping.meshStateIndex];
	uint indexCount = meshState.miscs[0u];
	uint indexOffset = meshState.miscs[2u];
	uint vfMask = meshState.miscs[GPUSCENE_MESH_STATE_VERTEX_FORMAT_MASK_INDEX];

	// MVP requires VF_POINT_NORMAL_UV and skips skinned meshes whose runtime vertices differ from static MegaBuffer.
	if ((vfMask & RT_VF_BIT_POINT_NORMAL_UV) == 0u || (vfMask & RT_VF_BIT_BLEND_WEIGHTS_INDICES) != 0u)
	{
		return outSurf;
	}

	uint triBase = hit.primitiveID * 3u;
	if (triBase + 2u >= indexCount)
	{
		return outSurf;
	}

	uint i0 = RTIndexData[indexOffset + triBase + 0u];
	uint i1 = RTIndexData[indexOffset + triBase + 1u];
	uint i2 = RTIndexData[indexOffset + triBase + 2u];

	uint vOffset0 = meshState.miscs[3u + 0u];
	vec3 p0, n0, p1, n1, p2, n2;
	vec2 uv0, uv1, uv2;
	RTLoadPointNormalUV(vOffset0 + i0, p0, n0, uv0);
	RTLoadPointNormalUV(vOffset0 + i1, p1, n1, uv1);
	RTLoadPointNormalUV(vOffset0 + i2, p2, n2, uv2);

	vec3 bary = vec3(1.0 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics.x, hit.barycentrics.y);

	mat4 worldMatrix = RTInstanceData[mapping.gpuSceneInstanceIndex].transform;
	mat3 linear3 = mat3(worldMatrix);
	float det = determinant(linear3);
	if (abs(det) < 1e-12 || isnan(det) || isinf(det))
	{
		return outSurf;
	}
	mat3 normalMatrix = transpose(inverse(linear3));

	vec3 wp0 = (worldMatrix * vec4(p0, 1.0)).xyz;
	vec3 wp1 = (worldMatrix * vec4(p1, 1.0)).xyz;
	vec3 wp2 = (worldMatrix * vec4(p2, 1.0)).xyz;
	vec3 worldPos = wp0 * bary.x + wp1 * bary.y + wp2 * bary.z;

	vec3 rayDir = RTSafeNormalize(ray.direction, vec3(0.0, 0.0, -1.0));
	vec3 rayHitPos = ray.origin + rayDir * hit.hitT;
	outSurf.positionError = length(worldPos - rayHitPos);

	vec3 e1 = wp1 - wp0;
	vec3 e2 = wp2 - wp0;
	vec3 geoCross = cross(e1, e2);
	float P_a = length(geoCross);
	vec3 rawGeoN = (P_a > 1e-12) ? (geoCross / P_a) : vec3(0.0, 1.0, 0.0);

	// Under a negative-determinant (mirrored) transform, cross(M*e1, M*e2) = det(M) * M^{-T} * cross(e1, e2),
	// so flip rawGeoN when det < 0 to obtain the true outward geometric normal consistent with normalMatrix.
	vec3 outwardGeoN = (det < 0.0) ? -rawGeoN : rawGeoN;

	vec3 localN = n0 * bary.x + n1 * bary.y + n2 * bary.z;
	vec3 shadingNormal = RTSafeNormalize(normalMatrix * localN, outwardGeoN);

	// Determine facing relative to the reflection ray using the outward geometric normal.
	bool frontFacing = (dot(outwardGeoN, -rayDir) >= 0.0);
	// Orient geometricNormal toward the incoming reflection ray hemisphere so shadow ray offsets stay outside the surface.
	vec3 geometricNormal = frontFacing ? outwardGeoN : -outwardGeoN;

	vec2 uv = uv0 * bary.x + uv1 * bary.y + uv2 * bary.z;

	vec3 worldT = vec3(1.0, 0.0, 0.0);
	vec3 worldB = vec3(0.0, 1.0, 0.0);
	bool hasTangentBasis = false;

	if ((vfMask & RT_VF_BIT_TANGENT_BINORMAL) != 0u)
	{
		uint vOffset1 = meshState.miscs[3u + 1u];
		vec3 t0, b0, t1, b1, t2, b2;
		RTLoadTangentBinormal(vOffset1 + i0, t0, b0);
		RTLoadTangentBinormal(vOffset1 + i1, t1, b1);
		RTLoadTangentBinormal(vOffset1 + i2, t2, b2);

		vec3 localT = t0 * bary.x + t1 * bary.y + t2 * bary.z;
		vec3 localB = b0 * bary.x + b1 * bary.y + b2 * bary.z;

		vec3 rawWorldT = linear3 * localT;
		vec3 rawWorldB = linear3 * localB;
		vec3 orthoT = rawWorldT - shadingNormal * dot(shadingNormal, rawWorldT);
		float tLenSq = dot(orthoT, orthoT);
		if (tLenSq > 1e-12)
		{
			worldT = orthoT * inversesqrt(tLenSq);
			float handedness = (dot(cross(shadingNormal, worldT), rawWorldB) < 0.0) ? -1.0 : 1.0;
			worldB = cross(shadingNormal, worldT) * handedness;
			hasTangentBasis = true;
		}
	}

	if (!hasTangentBasis)
	{
		vec2 duv1 = uv1 - uv0;
		vec2 duv2 = uv2 - uv0;
		float detUV = duv1.x * duv2.y - duv2.x * duv1.y;
		if (abs(detUV) > 1e-8)
		{
			float invDet = 1.0 / detUV;
			vec3 edgeT = (e1 * duv2.y - e2 * duv1.y) * invDet;
			vec3 edgeB = (e2 * duv1.x - e1 * duv2.x) * invDet;
			vec3 orthoT = edgeT - shadingNormal * dot(shadingNormal, edgeT);
			float tLenSq = dot(orthoT, orthoT);
			if (tLenSq > 1e-12)
			{
				worldT = orthoT * inversesqrt(tLenSq);
				float handedness = (dot(cross(shadingNormal, worldT), edgeB) < 0.0) ? -1.0 : 1.0;
				worldB = cross(shadingNormal, worldT) * handedness;
				hasTangentBasis = true;
			}
		}
		if (!hasTangentBasis)
		{
			RTBuildOrthonormalBasis(shadingNormal, worldT, worldB);
			hasTangentBasis = true;
		}
	}

	float T_a = abs((uv1.x - uv0.x) * (uv2.y - uv0.y) - (uv2.x - uv0.x) * (uv1.y - uv0.y));
	outSurf.triangleLODConstant = 0.5 * log2(max(T_a, 1e-12) / max(P_a, 1e-12));

	outSurf.materialInput.worldPos = worldPos;
	outSurf.materialInput.geometricNormal = geometricNormal;
	outSurf.materialInput.shadingNormal = shadingNormal;
	outSurf.materialInput.tangent = worldT;
	outSurf.materialInput.bitangent = worldB;
	outSurf.materialInput.uv = uv;
	outSurf.materialInput.frontFacing = frontFacing;
	outSurf.materialInput.hasTangentBasis = hasTangentBasis;
	outSurf.materialInput.materialID = mapping.materialID;

	outSurf.gpuSceneInstanceIndex = mapping.gpuSceneInstanceIndex;
	outSurf.meshStateIndex = mapping.meshStateIndex;
	outSurf.vertexFormatMask = vfMask;
	outSurf.valid = true;
	return outSurf;
}

#endif
