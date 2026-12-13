#ifndef HDR_COMMON_H
#define HDR_COMMON_H

#define HDR_HALF_MAX 65504.0

bool HdrFinite(float v) { return !isnan(v) && !isinf(v); }
bool HdrFinite(vec2 v) { return !any(isnan(v)) && !any(isinf(v)); }
bool HdrFinite(vec3 v) { return !any(isnan(v)) && !any(isinf(v)); }
bool HdrFinite(vec4 v) { return !any(isnan(v)) && !any(isinf(v)); }

vec3 HdrSafeColor(vec3 v)
{
	return vec3(
		HdrFinite(v.r) ? clamp(v.r, 0.0, HDR_HALF_MAX) : 0.0,
		HdrFinite(v.g) ? clamp(v.g, 0.0, HDR_HALF_MAX) : 0.0,
		HdrFinite(v.b) ? clamp(v.b, 0.0, HDR_HALF_MAX) : 0.0
	);
}

float HdrLuminance(vec3 c)
{
	return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// Exact IEC 61966-2-1 linear -> sRGB OETF.
vec3 HdrLinearToSRGB(vec3 c)
{
	vec3 clamped = clamp(c, vec3(0.0), vec3(1.0));
	vec3 low = 12.92 * clamped;
	vec3 high = 1.055 * pow(clamped, vec3(1.0 / 2.4)) - 0.055;
	return mix(high, low, lessThanEqual(clamped, vec3(0.0031308)));
}

// Jorge Jimenez Interleaved Gradient Noise for 8-bit display dithering.
float HdrInterleavedGradientNoise(vec2 pixel)
{
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

vec3 HdrApplyDither(vec3 color, vec2 pixel, float framePhase)
{
	float n = HdrInterleavedGradientNoise(pixel + vec2(framePhase * 5.588238, framePhase * 7.123456));
	return clamp(color + (n - 0.5) / 255.0, vec3(0.0), vec3(1.0));
}

// Stephen Hill's ACES RRT + ODT fit (linear sRGB in -> linear sRGB [0, 1] out).
vec3 HdrToneMapACESFitted(vec3 color)
{
	// Column-major representation of the row-major ACESInputMat / ACESOutputMat.
	const mat3 ACES_INPUT_MAT = mat3(
		vec3(0.59719, 0.07600, 0.02840),
		vec3(0.35458, 0.90834, 0.13383),
		vec3(0.04823, 0.01566, 0.83777)
	);
	const mat3 ACES_OUTPUT_MAT = mat3(
		vec3( 1.60475, -0.10208, -0.00327),
		vec3(-0.53108,  1.10813, -0.07276),
		vec3(-0.07367, -0.00605,  1.07602)
	);

	vec3 v = ACES_INPUT_MAT * max(color, vec3(0.0));
	vec3 a = v * (v + 0.0245786) - 0.000090537;
	vec3 b = v * (0.983729 * v + 0.4329510) + 0.238081;
	v = a / b;
	return clamp(ACES_OUTPUT_MAT * v, vec3(0.0), vec3(1.0));
}

// Minimal AgX (Troy Sobotka / Benjamin Wrensch polynomial fit), returning linear [0, 1].
vec3 HdrAgXDefaultContrastApprox(vec3 x)
{
	vec3 x2 = x * x;
	vec3 x4 = x2 * x2;
	return 15.5 * x4 * x2
		- 40.14 * x4 * x
		+ 31.96 * x4
		- 6.868 * x2 * x
		+ 0.4298 * x2
		+ 0.1191 * x
		- 0.00232;
}

vec3 HdrToneMapAgX(vec3 color)
{
	const mat3 AGX_INSET_MAT = mat3(
		vec3(0.842479062253094,  0.0423282422610123, 0.0423756549057051),
		vec3(0.0784335999999992, 0.878468636469772,  0.0784336),
		vec3(0.0792237451477643, 0.0791661274605434, 0.879142973793104)
	);
	const mat3 AGX_OUTSET_MAT = mat3(
		vec3( 1.19687900512017,   -0.0528968517574562, -0.0529716355144438),
		vec3(-0.0980208811401368,  1.15190312990417,   -0.0980434501171241),
		vec3(-0.0990297440797205, -0.0989611768448433,  1.15107367264116)
	);
	const float MIN_EV = -12.47393;
	const float MAX_EV = 4.026069;

	vec3 v = AGX_INSET_MAT * max(color, vec3(0.0));
	v = clamp(log2(max(v, vec3(1e-10))), vec3(MIN_EV), vec3(MAX_EV));
	v = (v - MIN_EV) / (MAX_EV - MIN_EV);
	v = HdrAgXDefaultContrastApprox(v);
	// Canonical Minimal AgX Punchy look in AgX inset space (before outset matrix).
	v = max(v, vec3(0.0));
	v = pow(v, vec3(1.35));
	float luma = HdrLuminance(v);
	v = vec3(luma) + 1.4 * (v - vec3(luma));
	v = clamp(AGX_OUTSET_MAT * v, vec3(0.0), vec3(1.0));
	// Convert AgX display encoding back to linear so shared sRGB OETF applies uniformly.
	return pow(v, vec3(2.2));
}

// Official Khronos PBR Neutral tone mapper (linear sRGB in -> linear sRGB [0, 1] out).
vec3 HdrToneMapPBRNeutral(vec3 color)
{
	color = max(color, vec3(0.0));
	const float startCompression = 0.8 - 0.04;
	const float desaturation = 0.15;

	float x = min(color.r, min(color.g, color.b));
	float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
	color -= offset;

	float peak = max(color.r, max(color.g, color.b));
	if (peak < startCompression)
	{
		return clamp(color, vec3(0.0), vec3(1.0));
	}

	const float d = 1.0 - startCompression;
	float newPeak = 1.0 - d * d / (peak + d - startCompression);
	color *= newPeak / peak;

	float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
	return clamp(mix(color, vec3(newPeak), g), vec3(0.0), vec3(1.0));
}

vec3 HdrToneMapReinhard(vec3 color)
{
	vec3 pos = max(color, vec3(0.0));
	return pos / (vec3(1.0) + pos);
}

#endif
