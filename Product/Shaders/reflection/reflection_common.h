#ifndef REFLECTION_COMMON_H
#define REFLECTION_COMMON_H

#include "reflection/reflection_config.h"

#define REFLECTION_INVALID_ID 0xFFFFFFFFu

// ReflectionSampleState (low 8 bits of ReflectionSample::state)
#define REFLECTION_STATE_INVALID_RAY        0u
#define REFLECTION_STATE_UNRESOLVED         2u
#define REFLECTION_STATE_SURFACE_HIT        3u
#define REFLECTION_STATE_ENVIRONMENT_HIT    4u

// Backend source (bits 8..11 of ReflectionSample::state)
#define REFLECTION_BACKEND_NONE             0u
#define REFLECTION_BACKEND_SSR              1u
#define REFLECTION_BACKEND_RT               2u

// Extra sample flags (bits 12..15 of ReflectionSample::state)
#define REFLECTION_SAMPLE_FLAG_TRANSLUCENT  (1u << 12u)

// ReflectionMode (must match KScreenSpaceReflection::ReflectionMode)
#define REFLECTION_MODE_DISABLED            REFLECTION_MODE_ID_DISABLED
#define REFLECTION_MODE_SSR                 REFLECTION_MODE_ID_SSR
#define REFLECTION_MODE_RTR                 REFLECTION_MODE_ID_RTR
#define REFLECTION_MODE_HYBRID              REFLECTION_MODE_ID_HYBRID

// Reflection Debug Views (output in Compose/Reuse)
#define REFLECTION_DEBUG_NONE               REFLECTION_DEBUG_ID_NONE
#define REFLECTION_DEBUG_BACKEND            REFLECTION_DEBUG_ID_BACKEND
#define REFLECTION_DEBUG_CONFIDENCE         REFLECTION_DEBUG_ID_CONFIDENCE
#define REFLECTION_DEBUG_HIT_T              REFLECTION_DEBUG_ID_HIT_T
#define REFLECTION_DEBUG_RAY_PDF            REFLECTION_DEBUG_ID_RAY_PDF
#define REFLECTION_DEBUG_RAW_LI             REFLECTION_DEBUG_ID_RAW_LI
#define REFLECTION_DEBUG_RT_SUN_VIS         REFLECTION_DEBUG_ID_RT_SUN_VIS

// ReflectionRay::flags bits
#define REFLECTION_RAY_FLAG_VALID           (1u << 0u)
#define REFLECTION_RAY_FLAG_MIRROR          (1u << 1u)

// RayGen flags
#define REFLECTION_RAYGEN_FLAG_USE_VNDF         (1u << 0u)
#define REFLECTION_RAYGEN_FLAG_ENABLE_JITTER    (1u << 1u)

// SSR flags
#define REFLECTION_SSR_FLAG_FORCE_MISS          (1u << 0u)
#define REFLECTION_SSR_FLAG_HISTORY_COLOR_VALID (1u << 1u)
#define REFLECTION_SSR_FLAG_HYBRID              (1u << 2u)

// RTIntersection::flags bits
#define RT_INTERSECTION_FLAG_HIT            (1u << 0u)
#define RT_INTERSECTION_FLAG_FRONT_FACE     (1u << 1u)
#define RT_INTERSECTION_FLAG_MISS           (1u << 2u)

// RTShadeParams flags
#define RT_SHADE_FLAG_UNSHADOWED            (1u << 0u)
#define RT_SHADE_FLAG_FORCE_MIRROR          (1u << 1u)
#define RT_SHADE_FLAG_ENABLE_GI             (1u << 2u)
#define RT_SHADE_FLAG_HISTORY_COLOR_VALID   (1u << 3u)

// RTShadeParams quality tiers (countsAndFlags.y)
#define RT_SHADE_QUALITY_1BOUNCE_NO_GI      RT_SHADE_QUALITY_ID_1BOUNCE_NO_GI
#define RT_SHADE_QUALITY_1BOUNCE_GI         RT_SHADE_QUALITY_ID_1BOUNCE_GI
#define RT_SHADE_QUALITY_2BOUNCE_1GI        RT_SHADE_QUALITY_ID_2BOUNCE_1GI

// RTShadeParams debug modes
#define RT_SHADE_DEBUG_NONE                 0u
#define RT_SHADE_DEBUG_SUN_VISIBILITY       1u

uint PackReflectionState(uint sampleState, uint backend)
{
	return (sampleState & 0xFFu) | ((backend & 0x0Fu) << 8u);
}

uint UnpackReflectionSampleState(uint packedState)
{
	return packedState & 0xFFu;
}

uint UnpackReflectionBackend(uint packedState)
{
	return (packedState >> 8u) & 0x0Fu;
}

bool HasReflectionTranslucentFlag(uint packedState)
{
	return (packedState & REFLECTION_SAMPLE_FLAG_TRANSLUCENT) != 0u;
}

// Compute ray cone spread angle incorporating origin roughness (for RT texture LOD).
float ComputeReflectionConeSpreadAngle(float pixelSpreadAngle, float roughness)
{
	float r2 = clamp(roughness, 0.0, 1.0);
	r2 *= r2;
	return max(pixelSpreadAngle, 1e-4) + r2 * 0.5;
}

// Adaptive geometric-normal origin offset preventing both near contact leaks and far FP32 self-intersection.
vec3 ComputeAdaptiveOriginOffset(vec3 worldPos, vec3 geometricNormal, vec3 rayDir)
{
	float coordScale = max(max(abs(worldPos.x), abs(worldPos.y)), max(abs(worldPos.z), 1.0));
	float cosTheta = max(abs(dot(geometricNormal, rayDir)), 0.15);
	float normalBias = clamp((1e-3 + 2e-4 * coordScale) / cosTheta, 1e-3, 0.25);
	return worldPos + geometricNormal * normalBias;
}

// One Execute snapshot shared by source-pixel and primary-ray reconstruction.
struct ReflectionFrameParams
{
	uvec4 sizeFrameFlags;
	vec4 roughnessParams; // w = minimum roughness
	vec4 rayRange;        // xy = tMin/tMax, z = packing diagnostics
};

float ReflectionRoughness(float roughness, float minimum)
{
	float rmin = max(minimum, 0.03);
	return clamp(roughness, rmin, 1.0);
}

// Logical world-space ray shared by SSR and Compute Ray Query backends.
// SSBOs always use PackedReflectionRay (12 bytes).
struct ReflectionRay
{
	vec3 origin;
	vec3 geometricNormal; // Cached Ng, decoded before primary origin reconstruction
	float tMin;
	vec3 direction;
	float tMax;
	float pdf;              // Solid-angle PDF with respect to outgoing direction L
	float coneSpreadAngle;  // Ray cone spread angle derived from origin roughness
	uint pixelIndex;
	uint flags;
};

// Backend-neutral reflection sample consumed by Reuse / Temporal / Denoise / Composite.
// Li is raw incident radiance without multiplying origin P's BRDF or EnvBRDF.
// Logical sample; SSBOs always use PackedReflectionSample (16 bytes).
struct ReflectionSample
{
	vec3 Li;
	float confidence;
	vec2 hitUV;            // SSR payload, before pixel-center snapping
	vec3 hitPosition;
	float hitT;             // World-space distance; valid when surface hit
	vec3 hitNormal;         // World-space geometric normal at hit point
	uint state;             // PackReflectionState(sampleState, backend)
};

// Logical traversal record; SSBOs always use PackedRTIntersection (24 bytes).
struct RTIntersection
{
	uint instanceCustomIndex;
	uint geometryIndex;
	uint primitiveID;
	uint flags;
	vec2 barycentrics;
	float hitT;
	uint padding;
};

// Must match KRTInstanceMapping in KRayTraceScene.h
// std430 size: 16 bytes
struct RTInstanceMapping
{
	uint gpuSceneInstanceIndex;
	uint meshStateIndex;
	uint materialID;
	uint geometryBase;
};

// GPU diagnostics counters for Hybrid Reflection (std430 size: 32 bytes)
struct ReflectionDiagnostics
{
	uint totalRays;
	uint skippedRoughness;
	uint invalidRays;
	uint ssrAccepted;
	uint rtDispatched;
	uint rtSurfaceHits;
	uint rtEnvHits;
	uint unresolvedAfterAll;
};

// A hit visible now may have been covered by another object in the color history.
// Use the same jittered raster UV as the history lookup. On mismatch SSR hands the
// ray to RT and secondary RT falls back to actual surface shading.
bool ReflectionHistoryMatchesHit(vec4 prevND, vec3 hitNormal, vec4 motionDepth)
{
	return motionDepth.w > 1.5 && motionDepth.z >= 0.0 && prevND.w >= 0.0 && prevND.w < 0.9999 &&
		dot(prevND.xyz, hitNormal) > 0.8 &&
		abs(prevND.w - motionDepth.z) <= 0.04 * max(motionDepth.z, 1e-4);
}

bool TrySampleReflectionHistoryColor(sampler2D history, vec2 uv, float minAlpha, out vec3 radiance)
{
	vec4 sampleColor = textureLod(history, uv, 0.0);
	if (sampleColor.a < minAlpha || any(isnan(sampleColor)) || any(isinf(sampleColor)))
	{
		radiance = vec3(0.0);
		return false;
	}
	// deferred.frag writes premultiplied surface=(final, 1) and sky=(0, 0), so rgb/a recovers exact valid surface radiance.
	radiance = max(sampleColor.rgb / sampleColor.a, vec3(0.0));
	return true;
}

#include "reflection/reflection_packing.h"

#endif
