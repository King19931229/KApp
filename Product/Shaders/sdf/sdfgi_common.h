#ifndef KAPP_SDFGI_COMMON_H
#define KAPP_SDFGI_COMMON_H

#define SDFGI_MAX_CLIPMAP_LEVELS    8
#define SDFGI_ACCUM_SCALE           1024.0
#define SDFGI_MAX_SAMPLES_PER_VOXEL 16384u
#define SDFGI_PI                    3.14159265359
#define SDFGI_RADIANCE_FACES        6u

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
	ivec4 logicalMinAndDim[SDFGI_MAX_CLIPMAP_LEVELS]; /* xyz = SDF logicalMin, w = SDF dim */ \
	uvec4 gridAndFrame;       /* x = radDim, y = levelCount, z = frameIndex, w = maxTraceSteps */ \
	uvec4 screenAndHalfSize;  /* x = fullW, y = fullH, z = halfW, w = halfH */ \
	vec4 traceConfig;         /* x = raysPerPixel, y = normalBiasVoxels, z = giIntensity, w = skyIntensity */ \
	vec4 denoiseConfig;       /* x = temporalAlpha, y = historyMaxFrames, z = atrousNormalSigma, w = atrousDepthSigma */ \
	vec4 sunDirAndRadAlpha;   /* xyz = sunDirToLight, w = radianceTemporalAlpha */ \
	uvec4 debugAndSlice;      /* x = debugView, y = sliceLevel, z = sliceAxis, w = historyValid */ \
	vec4 slicePosAndMaxDist;  /* x = slicePos, y = maxTraceDist, z = multiBounceWeight, w = specMaxLod */ \
	vec4 floodCenter;         /* xyz = unsnapped grid anchor, w = sdfDim */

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
	if ((dim & (dim - 1)) == 0)
	{
		return logicalCoord & ivec3(dim - 1);
	}
	return ivec3(
		SDFGI_PositiveModScalar(logicalCoord.x, dim),
		SDFGI_PositiveModScalar(logicalCoord.y, dim),
		SDFGI_PositiveModScalar(logicalCoord.z, dim));
}

int SDFGI_RadShift(int sdfDim, int radDim)
{
	return max(findMSB(max(sdfDim, 1)) - findMSB(max(radDim, 1)), 0);
}

bool SDFGI_IsFinite3(vec3 v)
{
	return !any(isnan(v)) && !any(isinf(v));
}

bool SDFGI_IsFinite1(float v)
{
	return !isnan(v) && !isinf(v);
}

bool SDFGI_ResolvePreviousTracePixel(
	vec3 worldPos,
	mat4 prevViewProj,
	mat4 prevView,
	vec2 prevNearFar,
	ivec2 fullSize,
	ivec2 halfSize,
	out ivec2 prevHalfPx,
	out float expectedPrevDepth)
{
	prevHalfPx = ivec2(0);
	expectedPrevDepth = 0.0;
	if (any(lessThanEqual(fullSize, ivec2(0))) || any(lessThanEqual(halfSize, ivec2(0))) ||
		!SDFGI_IsFinite3(worldPos))
	{
		return false;
	}

	vec4 prevClip = prevViewProj * vec4(worldPos, 1.0);
	if (!(prevClip.w > 1e-4) || !SDFGI_IsFinite3(prevClip.xyz))
	{
		return false;
	}

	vec2 prevUV = (prevClip.xy / prevClip.w) * 0.5 + 0.5;
	if (any(lessThan(prevUV, vec2(0.0))) || any(greaterThanEqual(prevUV, vec2(1.0))))
	{
		return false;
	}

	ivec2 traceScale = max((fullSize + halfSize - ivec2(1)) / halfSize, ivec2(1));
	ivec2 centerOff = traceScale >> 1;
	vec2 prevTracePos = (prevUV * vec2(fullSize) - vec2(0.5) - vec2(centerOff)) / vec2(traceScale);
	prevHalfPx = clamp(ivec2(floor(prevTracePos + vec2(0.5))), ivec2(0), halfSize - ivec2(1));

	float prevViewZ = -(prevView * vec4(worldPos, 1.0)).z;
	float depthRange = prevNearFar.y - prevNearFar.x;
	if (!SDFGI_IsFinite1(prevViewZ) || !SDFGI_IsFinite1(depthRange) || depthRange <= 1e-6)
	{
		return false;
	}
	expectedPrevDepth = (prevViewZ - prevNearFar.x) / depthRange;
	return SDFGI_IsFinite1(expectedPrevDepth) && expectedPrevDepth >= 0.0 && expectedPrevDepth <= 1.0;
}

bool SDFGI_MatchesPreviousSurface(vec3 currNormal, vec4 prevNormalDepth, float expectedPrevDepth)
{
	float currLenSq = dot(currNormal, currNormal);
	float prevLenSq = dot(prevNormalDepth.xyz, prevNormalDepth.xyz);
	if (currLenSq < 1e-8 || prevLenSq < 1e-8 || !SDFGI_IsFinite1(prevNormalDepth.w))
	{
		return false;
	}
	if (prevNormalDepth.w < 0.0 || prevNormalDepth.w >= 0.9999)
	{
		return false;
	}
	float normalDot = dot(currNormal * inversesqrt(currLenSq), prevNormalDepth.xyz * inversesqrt(prevLenSq));
	if (normalDot < 0.85)
	{
		return false;
	}
	float depthRel = abs(prevNormalDepth.w - expectedPrevDepth) / max(expectedPrevDepth, 1e-4);
	return depthRel <= 0.06;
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
	float ux = clamp(u.x, 0.0, 1.0 - 1e-6);
	float r = sqrt(ux);
	float phi = 2.0 * SDFGI_PI * u.y;
	float x = r * cos(phi);
	float y = r * sin(phi);
	float z = sqrt(max(1e-6, 1.0 - ux));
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

// Laine-Karras / Burley 2020 JCGT hash-based Owen scrambling: exact O(1) radix-2 nested uniform scrambling.
uint SDFGI_LaineKarrasPermutation(uint x, uint seed)
{
	x += seed;
	x ^= x * 0x6c50b47cu;
	x ^= x * 0xb82f1e52u;
	x ^= x * 0xc7afe638u;
	x ^= x * 0x8d22f6e6u;
	return x;
}

uint SDFGI_OwenScramble(uint x, uint seed)
{
	return bitfieldReverse(SDFGI_LaineKarrasPermutation(bitfieldReverse(x), seed));
}

// Spatially-interleaved blue-noise-like scalar (Jimenez 2014 IGN + continuous golden-ratio phase, zero 256f wrap).
float SDFGI_IGN(vec2 pixel, uint frameIndex)
{
	float phase = fract(float(frameIndex & 65535u) * 0.61803398875) * 256.0;
	vec2 p = pixel + vec2(phase * 5.588238);
	return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

// Burley 2020 Owen-scrambled 2D Sobol (0,2)-net sequence:
// - Period = 2^32 samples (zero periodic beating / waves at any frequency!).
// - Exact dyadic 2D stratification across multi-ray samples & temporal windows (every 2, 4, 8, 16... samples).
// - Independent per-pixel Owen permutation decorrelates spatial neighbors cleanly without Bayer lattice resonance.
vec2 SDFGI_BlueNoiseish2D(uvec2 pixel, uint frameIndex, uint sampleIdx)
{
	uint pixelSeed = SDFGI_WangHash(pixel.x * 73856093u ^ pixel.y * 19349663u ^ 0x2c1b3c6du);
	// Combine frame & multi-ray sample via linear index (caller passes sampleIdx in [0, rayCount) or packed index).
	uint idx = SDFGI_OwenScramble(frameIndex + sampleIdx, pixelSeed ^ 0x9e3779b9u);
	// Exact Sobol dimension 0 (Van der Corput) and dimension 1 (primitive polynomial x + 1).
	uint sx = bitfieldReverse(idx);
	uint sy = 0u;
	uint v = 0x80000000u;
	for (uint i = idx; i != 0u; i >>= 1u)
	{
		if ((i & 1u) != 0u)
		{
			sy ^= v;
		}
		v ^= v >> 1u;
	}
	sx = SDFGI_OwenScramble(sx, pixelSeed ^ 0x68bc21ebu);
	sy = SDFGI_OwenScramble(sy, pixelSeed ^ 0x02e5be93u);
	return vec2(float(sx >> 8u), float(sy >> 8u)) * (1.0 / 16777216.0);
}

vec3 SDFGI_ToneMapDebug(vec3 hdr)
{
	vec3 c = max(hdr, vec3(0.0));
	c = c / (vec3(1.0) + c);
	return pow(c, vec3(1.0 / 2.2));
}

#endif
