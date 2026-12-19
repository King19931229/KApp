#ifndef KAPP_SDFGI_COMMON_H
#define KAPP_SDFGI_COMMON_H

#define SDFGI_MAX_CLIPMAP_LEVELS    8
#define SDFGI_ACCUM_SCALE           1024.0
#define SDFGI_MAX_SAMPLES_PER_VOXEL 32768u
#define SDFGI_PI                    3.14159265359

#define SDFGI_DEBUG_OFF                 0u
#define SDFGI_DEBUG_INDIRECT_DIFFUSE    1u
#define SDFGI_DEBUG_DENOISED_IRRADIANCE 2u
#define SDFGI_DEBUG_RAW_TRACE           3u
#define SDFGI_DEBUG_CACHE_MISS          4u
#define SDFGI_DEBUG_RADIANCE_SLICE      5u
#define SDFGI_DEBUG_VALID_SLICE         6u

#ifndef SDFGI_CLIPMAP_LEVEL_COUNT
#define SDFGI_CLIPMAP_LEVEL_COUNT 4
#endif

#define SDFGI_UNIFORM_FIELDS \
	vec4 levelMinAndVoxelSize[SDFGI_MAX_CLIPMAP_LEVELS]; \
	vec4 levelMaxAndExtent[SDFGI_MAX_CLIPMAP_LEVELS]; \
	ivec4 logicalMinAndDim[SDFGI_MAX_CLIPMAP_LEVELS]; \
	uvec4 gridAndFrame;       /* x = dim, y = levelCount, z = frameIndex, w = maxTraceSteps */ \
	uvec4 screenAndHalfSize;  /* x = fullW, y = fullH, z = halfW, w = halfH */ \
	vec4 traceConfig;         /* x = raysPerPixel, y = normalBiasVoxels, z = giIntensity, w = skyIntensity */ \
	vec4 denoiseConfig;       /* x = temporalAlpha, y = historyMaxFrames, z = atrousNormalSigma, w = atrousDepthSigma */ \
	vec4 sunDirAndRadAlpha;   /* xyz = sunDirToLight, w = radianceTemporalAlpha */ \
	uvec4 debugAndSlice;      /* x = debugView, y = sliceLevel, z = sliceAxis, w = historyValid */ \
	vec4 slicePosAndMaxDist;  /* x = slicePos, y = maxTraceDist, z = diffuse IBL bounce, w = reserved */ \
	vec4 floodCenter;         /* xyz = unsnapped grid anchor */

int SDFGI_PositiveModScalar(int x, int dim)
{
	uint udim = uint(dim);
	if (x >= 0)
	{
		return int(uint(x) % udim);
	}
	uint rem = uint(-x) % udim;
	return (rem == 0u) ? 0 : int(udim - rem);
}

ivec3 SDFGI_PositiveMod(ivec3 logicalCoord, int dim)
{
	// Clipmap dimensions are normally powers of two. Masking also wraps negative coordinates.
	if ((dim & (dim - 1)) == 0)
	{
		return logicalCoord & ivec3(dim - 1);
	}
	return ivec3(
		SDFGI_PositiveModScalar(logicalCoord.x, dim),
		SDFGI_PositiveModScalar(logicalCoord.y, dim),
		SDFGI_PositiveModScalar(logicalCoord.z, dim));
}

bool SDFGI_IsFinite3(vec3 v)
{
	return !any(isnan(v)) && !any(isinf(v));
}

float SDFGI_Luminance(vec3 c)
{
	return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

void SDFGI_BuildONB(vec3 n, out vec3 tangent, out vec3 bitangent)
{
	float s = (n.z >= 0.0) ? 1.0 : -1.0;
	float a = -1.0 / (s + n.z);
	float b = n.x * n.y * a;
	tangent = vec3(1.0 + s * n.x * n.x * a, s * b, -s * n.x);
	bitangent = vec3(b, s + n.y * n.y * a, -n.y);
}

vec3 SDFGI_SampleCosineHemisphere(vec2 u, vec3 N)
{
	float r = sqrt(clamp(u.x, 0.0, 1.0));
	float phi = 2.0 * SDFGI_PI * u.y;
	float x = r * cos(phi);
	float y = r * sin(phi);
	float z = sqrt(max(0.0, 1.0 - u.x));
	vec3 T, B;
	SDFGI_BuildONB(N, T, B);
	return normalize(T * x + B * y + N * z);
}

uint SDFGI_WangHash(uint x)
{
	x = (x ^ 61u) ^ (x >> 16u);
	x *= 9u;
	x = x ^ (x >> 4u);
	x *= 0x27d4eb2du;
	x = x ^ (x >> 15u);
	return x;
}

vec2 SDFGI_BlueNoiseish2D(uvec2 pixel, uint frameIndex, uint sampleIdx)
{
	// Cranley-Patterson rotation with R2 low-discrepancy sequence per frame + per ray.
	uint h0 = SDFGI_WangHash(pixel.x * 1973u + pixel.y * 9277u + 26699u);
	uint h1 = SDFGI_WangHash(h0 ^ 0x9e3779b9u);
	vec2 base = vec2(float(h0 & 0x00FFFFFFu), float(h1 & 0x00FFFFFFu)) * (1.0 / 16777216.0);
	float n = float((frameIndex & 0x3FFu) * 13u + sampleIdx + 1u);
	const vec2 r2 = vec2(0.7548776662, 0.5698402910);
	return fract(base + fract(r2 * n));
}

vec3 SDFGI_ToneMapDebug(vec3 hdr)
{
	vec3 c = max(hdr, vec3(0.0));
	c = c / (vec3(1.0) + c);
	return pow(c, vec3(1.0 / 2.2));
}

#endif
