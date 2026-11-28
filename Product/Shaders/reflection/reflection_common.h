#ifndef REFLECTION_COMMON_H
#define REFLECTION_COMMON_H

#define REFLECTION_INVALID_ID 0xFFFFFFFFu

// ReflectionSampleState (low 8 bits of ReflectionSample::state)
#define REFLECTION_STATE_INVALID_RAY        0u
#define REFLECTION_STATE_SKIPPED_ROUGHNESS  1u
#define REFLECTION_STATE_UNRESOLVED         2u
#define REFLECTION_STATE_SURFACE_HIT        3u
#define REFLECTION_STATE_ENVIRONMENT_HIT    4u

// Backend source (bits 8..15 of ReflectionSample::state)
#define REFLECTION_BACKEND_NONE             0u
#define REFLECTION_BACKEND_SSR              1u
#define REFLECTION_BACKEND_RT               2u

// RTIntersection::flags bits
#define RT_INTERSECTION_FLAG_HIT            (1u << 0u)
#define RT_INTERSECTION_FLAG_FRONT_FACE     (1u << 1u)

uint PackReflectionState(uint sampleState, uint backend)
{
	return (sampleState & 0xFFu) | ((backend & 0xFFu) << 8u);
}

uint UnpackReflectionSampleState(uint packedState)
{
	return packedState & 0xFFu;
}

uint UnpackReflectionBackend(uint packedState)
{
	return (packedState >> 8u) & 0xFFu;
}

// World-space reflection ray shared by SSR and Compute Ray Query backends.
// std430 size: 48 bytes
struct ReflectionRay
{
	vec3 origin;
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
// std430 size: 48 bytes
struct ReflectionSample
{
	vec3 Li;
	float confidence;
	vec3 hitPosition;
	float hitT;             // World-space distance; valid when surface hit
	vec3 hitNormal;         // World-space geometric normal at hit point
	uint state;             // PackReflectionState(sampleState, backend)
};

// Compact RT traversal record written by rt_trace.comp and consumed by rt_shade.comp.
// std430 size: 32 bytes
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

#endif
