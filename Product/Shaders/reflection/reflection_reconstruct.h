#ifndef REFLECTION_RECONSTRUCT_H
#define REFLECTION_RECONSTRUCT_H

#include "shading/gbuffer.h"

// Spatiotemporal 4x4 Bayer-stratified blue-noise QMC with 256-frame golden-ratio R2 progression.
// Eliminates diagonal phase striping of raw IGN while concentrating spatial error into high frequencies.
vec2 SpatiotemporalLowDiscrepancy(ivec2 pixel, uint frameNum)
{
	const float kBayer16[16] = float[16](
		 0.0 / 16.0,  8.0 / 16.0,  2.0 / 16.0, 10.0 / 16.0,
		12.0 / 16.0,  4.0 / 16.0, 14.0 / 16.0,  6.0 / 16.0,
		 3.0 / 16.0, 11.0 / 16.0,  1.0 / 16.0,  9.0 / 16.0,
		15.0 / 16.0,  7.0 / 16.0, 13.0 / 16.0,  5.0 / 16.0
	);
	int bx = pixel.x & 3;
	int by = pixel.y & 3;
	float b0 = kBayer16[(by << 2) | bx];
	float b1 = kBayer16[(((by ^ 2) & 3) << 2) | ((bx ^ 1) & 3)];

	// Hash-decorrelated [0,1) per-tile Cranley-Patterson shift preserves exact 4x4 Bayer stratification
	// inside each 4x4 tile while eliminating both 4x4 grid repetition and diagonal phase ripples.
	uvec2 tile = uvec2(pixel >> 2);
	uint h = tile.x * 1664525u + tile.y * 1013904223u;
	h ^= h >> 16u;
	h *= 2246822519u;
	h ^= h >> 13u;
	uint h2 = h * 3266489917u;
	h2 ^= h2 >> 16u;
	vec2 tileShift = vec2(float(h & 0xFFFFu), float(h2 & 0xFFFFu)) * (1.0 / 65536.0);

	float f = float(frameNum & 255u);
	const vec2 r2Alpha = vec2(0.7548776662, 0.5698402910);
	return fract(vec2(b0, b1) + tileShift + r2Alpha * f);
}

vec3 DecodeWorldPosFromDepth(ivec2 px, ivec2 depthSize, out float rawDepth)
{
	ivec2 clamped = clamp(px, ivec2(0), depthSize - ivec2(1));
	rawDepth = texelFetch(HiZMin, clamped, 0).r;
	vec2 uv = (vec2(clamped) + vec2(0.5)) / vec2(depthSize);
	vec3 ndc = vec3(2.0 * uv - vec2(1.0), rawDepth);
	vec4 worldPosH = camera.viewInv * camera.projInv * vec4(ndc, 1.0);
	return worldPosH.xyz / worldPosH.w;
}

// Edge-aware 4-neighbor full-precision depth reconstruction of geometric normal Ng.
// Reads R32_FLOAT HiZMin mip 0 (avoiding FP16 GBuffer0.w staircase collapse at 4K / large far plane)
// with central differencing across smooth surfaces and one-sided fallback at depth silhouettes.
vec3 ReconstructGeometricNormal(ivec2 depthPixel, ivec2 depthSize, vec3 centerPos, float centerRawDepth, vec3 viewDir, vec3 shadingNormal)
{
	vec3 fallbackNormal = (dot(shadingNormal, viewDir) >= 0.0) ? shadingNormal : -shadingNormal;

	float zL, zR, zU, zD;
	vec3 pL = DecodeWorldPosFromDepth(depthPixel + ivec2(-1, 0), depthSize, zL);
	vec3 pR = DecodeWorldPosFromDepth(depthPixel + ivec2( 1, 0), depthSize, zR);
	vec3 pU = DecodeWorldPosFromDepth(depthPixel + ivec2(0, -1), depthSize, zU);
	vec3 pD = DecodeWorldPosFromDepth(depthPixel + ivec2(0,  1), depthSize, zD);

	bool validL = (depthPixel.x > 0) && (zL > 0.0 && zL < 0.999999);
	bool validR = (depthPixel.x + 1 < depthSize.x) && (zR > 0.0 && zR < 0.999999);
	bool validU = (depthPixel.y > 0) && (zU > 0.0 && zU < 0.999999);
	bool validD = (depthPixel.y + 1 < depthSize.y) && (zD > 0.0 && zD < 0.999999);

	float dzL = centerRawDepth - zL;
	float dzR = zR - centerRawDepth;
	float dzU = centerRawDepth - zU;
	float dzD = zD - centerRawDepth;
	if (abs(dzL) <= 1e-12 && abs(dzR) <= 1e-12 && abs(dzU) <= 1e-12 && abs(dzD) <= 1e-12)
	{
		return fallbackNormal;
	}

	float depthUlp = max(FloatPrecisionR32(centerRawDepth), 1.0 / 16777216.0);

	vec3 dPdx;
	if (validR && validL)
	{
		float maxDzX = max(abs(dzR), abs(dzL));
		if (abs(dzR - dzL) <= max(2.5 * depthUlp, 0.25 * maxDzX))
		{
			dPdx = 0.5 * (pR - pL);
		}
		else
		{
			dPdx = (abs(dzR) < abs(dzL)) ? (pR - centerPos) : (centerPos - pL);
		}
	}
	else if (validR)
		dPdx = pR - centerPos;
	else if (validL)
		dPdx = centerPos - pL;
	else
		return fallbackNormal;

	vec3 dPdy;
	if (validD && validU)
	{
		float maxDzY = max(abs(dzD), abs(dzU));
		if (abs(dzD - dzU) <= max(2.5 * depthUlp, 0.25 * maxDzY))
		{
			dPdy = 0.5 * (pD - pU);
		}
		else
		{
			dPdy = (abs(dzD) < abs(dzU)) ? (pD - centerPos) : (centerPos - pU);
		}
	}
	else if (validD)
		dPdy = pD - centerPos;
	else if (validU)
		dPdy = centerPos - pU;
	else
		return fallbackNormal;

	vec3 n = cross(dPdx, dPdy);
	float lenSq = dot(n, n);
	if (lenSq <= 1e-12 || isnan(lenSq) || isinf(lenSq))
	{
		return fallbackNormal;
	}
	n *= inversesqrt(lenSq);
	if (dot(n, viewDir) < 0.0)
	{
		n = -n;
	}
	if (dot(shadingNormal, viewDir) > 0.05 && dot(n, shadingNormal) < 0.35)
	{
		return shadingNormal;
	}
	return n;
}

vec2 ReflectionSourceUV(ivec2 rayCoord, uvec4 sizeFrameFlags, ivec2 gbSize)
{
	vec2 Xi = SpatiotemporalLowDiscrepancy(rayCoord, sizeFrameFlags.z);
	vec2 rayUV = (vec2(rayCoord) + vec2(0.5)) / vec2(sizeFrameFlags.xy);
	if ((sizeFrameFlags.w & REFLECTION_RAYGEN_FLAG_ENABLE_JITTER) != 0u)
	{
		// Low-discrepancy sub-pixel jitter within the ray texel.
		vec2 jitter = (Xi * 2.0 - vec2(1.0)) * 0.45;
		rayUV += jitter / vec2(sizeFrameFlags.xy);
	}
	rayUV = clamp(rayUV, vec2(0.5) / vec2(gbSize), vec2(1.0) - vec2(0.5) / vec2(gbSize));

	return rayUV;
}

vec3 ReflectionPrimaryOrigin(vec3 worldPos, vec3 N_g, vec3 V, float viewDist)
{
	// Adaptive origin bias along geometric normal Ng + slight pull toward camera V.
	float coordScale = max(max(abs(worldPos.x), abs(worldPos.y)), max(abs(worldPos.z), 1.0));
	float cosNgV = max(dot(N_g, V), 0.15);
	float normalBias = clamp((1e-3 + 2e-4 * coordScale + 5e-4 * viewDist) / cosNgV, 1e-3, 0.25);
	float viewBias = clamp(2e-4 * viewDist, 1e-4, 0.05);
	return worldPos + N_g * normalBias + V * viewBias;
}

float ReflectionConeSpread(uint rayHeight, float roughness)
{
	float fovY = (camera.parameters.z > 0.01 && camera.parameters.z < 3.1) ? camera.parameters.z : (3.14159265 * 0.25);
	float pixelSpread = atan(2.0 * tan(0.5 * fovY) / max(float(rayHeight), 1.0));
	return ComputeReflectionConeSpreadAngle(pixelSpread, roughness);
}

ivec2 ReflectionSourcePixel(uint pixelIndex)
{
	ivec2 size = textureSize(GBuffer0, 0);
	return clamp(ivec2(pixelIndex % uint(size.x), pixelIndex / uint(size.x)), ivec2(0), size - ivec2(1));
}

ReflectionRay DecodeSourceReflectionRay(PackedReflectionRay encoded, uint rayIndex, ReflectionFrameParams frame)
{
	ReflectionRay ray = DecodeReflectionRay(encoded, frame.rayRange.xy);
	ivec2 gbSize = textureSize(GBuffer0, 0);
	ivec2 coord = ivec2(rayIndex % frame.sizeFrameFlags.x, rayIndex / frame.sizeFrameFlags.x);
	vec2 uv = (ray.flags & REFLECTION_RAY_FLAG_MIRROR) != 0u
		? (vec2(coord) + 0.5) / vec2(frame.sizeFrameFlags.xy)
		: ReflectionSourceUV(coord, frame.sizeFrameFlags, gbSize);
	ivec2 pixel = clamp(ivec2(uv * vec2(gbSize)), ivec2(0), gbSize - ivec2(1));
	ray.pixelIndex = uint(pixel.y) * uint(gbSize.x) + uint(pixel.x);
	return ray;
}

vec3 ReflectionDepthPosition(ivec2 gbPixel, ivec2 depthPixel, vec4 g0, out float rawDepth, out bool hasPreciseDepth)
{
	ivec2 gbSize = textureSize(GBuffer0, 0);
	vec3 worldPos = DecodeWorldPosFromDepth(depthPixel, textureSize(HiZMin, 0), rawDepth);
	hasPreciseDepth = rawDepth > 0.0 && rawDepth < 0.999999 && !any(isnan(worldPos)) && !any(isinf(worldPos));
	if (!hasPreciseDepth)
	{
		vec2 uv = (vec2(gbPixel) + vec2(0.5)) / vec2(gbSize);
		worldPos = DecodePosition(g0, uv);
	}
	return worldPos;
}

// Replay coordinates only. Direction sampling and four-neighbor Ng stay in RayGen.
vec3 ReflectionSourcePosition(uint rayIndex, uint pixelIndex, ReflectionFrameParams frame)
{
	ivec2 gbSize = textureSize(GBuffer0, 0);
	ivec2 depthSize = textureSize(HiZMin, 0);
	ivec2 gbPixel = ReflectionSourcePixel(pixelIndex);
	ivec2 depthPixel = gbPixel;
	if (depthSize != gbSize)
	{
		ivec2 rayCoord = ivec2(rayIndex % frame.sizeFrameFlags.x, rayIndex / frame.sizeFrameFlags.x);
		vec2 uv = ReflectionSourceUV(rayCoord, frame.sizeFrameFlags, gbSize);
		depthPixel = clamp(ivec2(uv * vec2(depthSize)), ivec2(0), depthSize - ivec2(1));
	}
	float rawDepth;
	bool hasPreciseDepth;
	return ReflectionDepthPosition(gbPixel, depthPixel, texelFetch(GBuffer0, gbPixel, 0), rawDepth, hasPreciseDepth);
}

vec3 MirrorPixelPosition(vec2 centerUV, vec3 point, vec3 normal, vec3 eye)
{
	vec2 ndc = (centerUV + camera.jitterUV.xy) * 2.0 - 1.0;
	vec3 direction = mat3(camera.viewInv) * (camera.projInv * vec4(ndc, 0.0, 1.0)).xyz;
	float denom = dot(normal, direction);
	if (abs(denom) < 0.02 * length(direction)) return point;
	float distanceAlongRay = dot(normal, point - eye) / denom;
	return distanceAlongRay > 0.0 ? eye + direction * distanceAlongRay : point;
}

vec3 ReconstructReflectionOrigin(ReflectionRay ray, uint rayIndex, ReflectionFrameParams frame)
{
	if ((ray.flags & REFLECTION_RAY_FLAG_MIRROR) != 0u)
		frame.sizeFrameFlags.w &= ~REFLECTION_RAYGEN_FLAG_ENABLE_JITTER;
	vec3 worldPos = ReflectionSourcePosition(rayIndex, ray.pixelIndex, frame);
	vec3 cameraPos = (camera.viewInv * vec4(0.0, 0.0, 0.0, 1.0)).xyz;
	if ((ray.flags & REFLECTION_RAY_FLAG_MIRROR) != 0u)
	{
		uvec2 coord = uvec2(rayIndex % frame.sizeFrameFlags.x, rayIndex / frame.sizeFrameFlags.x);
		worldPos = MirrorPixelPosition((vec2(coord) + 0.5) / vec2(frame.sizeFrameFlags.xy), worldPos, ray.geometricNormal, cameraPos);
	}
	vec3 toCam = cameraPos - worldPos;
	float viewDist = length(toCam);
	return ReflectionPrimaryOrigin(worldPos, ray.geometricNormal, toCam / viewDist, viewDist);
}

vec3 ReflectionTraceDirection(ReflectionRay ray)
{
	return ray.direction * inversesqrt(dot(ray.direction, ray.direction));
}

vec3 ReconstructReflectionSamplePosition(ReflectionSample s, ReflectionRay ray, uint rayIndex, ReflectionFrameParams frame)
{
	if (UnpackReflectionBackend(s.state) == REFLECTION_BACKEND_SSR)
	{
		ivec2 size = textureSize(HiZMin, 0);
		ivec2 pixel = clamp(ivec2(s.hitUV * vec2(size)), ivec2(0), size - ivec2(1));
		float depth = texelFetch(HiZMin, pixel, 0).r;
		vec4 world = camera.viewInv * camera.projInv * vec4(s.hitUV * 2.0 - vec2(1.0), depth, 1.0);
		return world.xyz / world.w;
	}
	return ReconstructReflectionOrigin(ray, rayIndex, frame) + ReflectionTraceDirection(ray) * s.hitT;
}

vec3 ReconstructReflectionSampleNormal(PackedReflectionSample encoded, ReflectionSample s)
{
	if (UnpackReflectionBackend(s.state) == REFLECTION_BACKEND_SSR)
	{
		ivec2 size = textureSize(GBuffer0, 0);
		ivec2 pixel = clamp(ivec2(s.hitUV * vec2(size)), ivec2(0), size - ivec2(1));
		return normalize(DecodeNormal(texelFetch(GBuffer0, pixel, 0)));
	}
	return UnpackReflectionUnitVector(encoded.payload1);
}

float ReconstructReflectionSSRHitT(vec3 position, ReflectionRay ray, uint rayIndex, ReflectionFrameParams frame)
{
	return length(position - ReconstructReflectionOrigin(ray, rayIndex, frame));
}

#endif
