#ifndef ATMOSPHERE_COMMON_H
#define ATMOSPHERE_COMMON_H

#include "sky/sky_common.h"

struct AtmosphereParams
{
	vec4 rayleighScatteringAndHeight; // xyz = rayleighScattering (1/km), w = rayleighScaleHeightKm
	vec4 mieScatteringAndHeight;      // xyz = mieScattering (1/km),      w = mieScaleHeightKm
	vec4 mieExtinctionAndG;           // xyz = mieExtinction (1/km),      w = miePhaseG
	vec4 ozoneAbsorptionAndCenter;    // xyz = ozoneAbsorption (1/km),    w = ozoneCenterKm
	vec4 groundAlbedoAndOzoneWidth;   // xyz = groundAlbedo,              w = ozoneHalfWidthKm
	vec4 planetRadiiAndAlt;           // x = bottomRadiusKm, y = topRadiusKm, z = cameraAltitudeKm, w = worldUnitsPerKm
	vec4 sunDirAndIlluminance;        // xyz = dir TO sun (unit Y-up),    w = skyLuminanceScale
	vec4 sunColorAndDisk;             // xyz = linear sun tint,           w = cos(sunDiskAngularRadius)
	vec4 sunDiskAndAerial;            // x = sunDiskIntensity, y = aerialMaxDistKm, z = aerialScale, w = aerialEnable
	vec4 nightParams;                 // xyz = nightSkyColor * intensity, w = starIntensity
	vec4 moonDirAndIntensity;         // xyz = dir TO moon (unit Y-up),   w = moonIntensity
	vec4 cameraPosAndFlags;           // xyz = camera world pos,          w = multiScatterFactor
};

struct AtmospherePrecomp
{
	float bottomR;
	float topR;
	float bottomR2;
	float topR2;
	float H;
	float invH;
	float invAtmoThickness;
	float invRayleighH;
	float invMieH;
	float invOzoneW;
};

AtmospherePrecomp BuildAtmospherePrecomp(AtmosphereParams atmo)
{
	AtmospherePrecomp pre;
	pre.bottomR = atmo.planetRadiiAndAlt.x;
	pre.topR = atmo.planetRadiiAndAlt.y;
	pre.bottomR2 = pre.bottomR * pre.bottomR;
	pre.topR2 = pre.topR * pre.topR;
	pre.H = sqrt(max(0.0, pre.topR2 - pre.bottomR2));
	pre.invH = 1.0 / max(pre.H, 1e-6);
	pre.invAtmoThickness = 1.0 / max(pre.topR - pre.bottomR, 1e-4);
	pre.invRayleighH = 1.0 / max(atmo.rayleighScatteringAndHeight.w, 1e-3);
	pre.invMieH = 1.0 / max(atmo.mieScatteringAndHeight.w, 1e-3);
	pre.invOzoneW = 1.0 / max(atmo.groundAlbedoAndOzoneWidth.w, 1e-3);
	return pre;
}

struct MediumSampleRGB
{
	vec3 scatteringRayleigh;
	vec3 scatteringMie;
	vec3 scattering;
	vec3 extinction;
};

MediumSampleRGB SampleAtmosphereMediumFast(float altitudeKm, AtmosphereParams atmo, AtmospherePrecomp pre)
{
	float h = max(altitudeKm, 0.0);
	float densityR = exp(-h * pre.invRayleighH);
	float densityM = exp(-h * pre.invMieH);
	float densityO = max(0.0, 1.0 - abs(h - atmo.ozoneAbsorptionAndCenter.w) * pre.invOzoneW);

	MediumSampleRGB s;
	s.scatteringRayleigh = atmo.rayleighScatteringAndHeight.xyz * densityR;
	s.scatteringMie = atmo.mieScatteringAndHeight.xyz * densityM;
	s.scattering = s.scatteringRayleigh + s.scatteringMie;
	vec3 extinctionM = atmo.mieExtinctionAndG.xyz * densityM;
	vec3 extinctionO = atmo.ozoneAbsorptionAndCenter.xyz * densityO;
	s.extinction = s.scatteringRayleigh + extinctionM + extinctionO;
	return s;
}

MediumSampleRGB SampleAtmosphereMedium(float altitudeKm, AtmosphereParams atmo)
{
	return SampleAtmosphereMediumFast(altitudeKm, atmo, BuildAtmospherePrecomp(atmo));
}

float RayleighPhase(float cosTheta)
{
	return (3.0 / (16.0 * SKY_PI)) * (1.0 + cosTheta * cosTheta);
}

float CornetteShanksMiePhase(float g, float cosTheta)
{
	float g2 = g * g;
	float num = 3.0 * (1.0 - g2) * (1.0 + cosTheta * cosTheta);
	float denom = (8.0 * SKY_PI) * (2.0 + g2) * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4), 1.5);
	return num / denom;
}

// Nearest non-negative intersection distance with sphere centered at origin, or -1.0 if none.
float RaySphereIntersectNearest(vec3 ro, vec3 rd, float rad)
{
	float b = dot(ro, rd);
	float c = dot(ro, ro) - rad * rad;
	float disc = b * b - c;
	if (disc < 0.0)
	{
		return -1.0;
	}
	float s = sqrt(disc);
	float t0 = -b - s;
	float t1 = -b + s;
	if (t1 < 0.0)
	{
		return -1.0;
	}
	return (t0 >= 0.0) ? t0 : t1;
}

// Fast analytical planet limb visibility with soft solar angular penumbra (avoids per-step sphere raycast).
float PlanetShadowSoft(float pHeight, float bottomR, float sunZenithCos)
{
	float ratio = min(bottomR / max(pHeight, bottomR), 1.0);
	float cosHoriz = -sqrt(max(0.0, 1.0 - ratio * ratio));
	// ~0.45 deg soft penumbra prevents harsh step popping at sunrise/sunset terminator
	return smoothstep(cosHoriz - 0.008, cosHoriz + 0.008, sunZenithCos);
}

// Bruneton / Hillaire 2020 Transmittance LUT UV parameterization.
vec2 TransmittanceParamsToUVFast(AtmospherePrecomp pre, float viewHeight, float viewZenithCosAngle)
{
	float r2 = viewHeight * viewHeight;
	float rho = sqrt(max(0.0, r2 - pre.bottomR2));
	float discriminant = r2 * (viewZenithCosAngle * viewZenithCosAngle - 1.0) + pre.topR2;
	float d = max(0.0, (-viewHeight * viewZenithCosAngle + sqrt(max(discriminant, 0.0))));

	float dMin = pre.topR - viewHeight;
	float dMax = rho + pre.H;
	float xMu = (d - dMin) / max(dMax - dMin, 1e-6);
	float xR = rho * pre.invH;
	return clamp(vec2(xMu, xR), vec2(0.0), vec2(1.0));
}

void UVToTransmittanceParams(float bottomR, float topR, vec2 uv, out float viewHeight, out float viewZenithCosAngle)
{
	float xMu = clamp(uv.x, 0.0, 1.0);
	float xR = clamp(uv.y, 0.0, 1.0);

	float H = sqrt(max(0.0, topR * topR - bottomR * bottomR));
	float rho = H * xR;
	viewHeight = sqrt(rho * rho + bottomR * bottomR);

	float dMin = topR - viewHeight;
	float dMax = rho + H;
	float d = dMin + xMu * (dMax - dMin);
	viewZenithCosAngle = (d == 0.0) ? 1.0 : ((H * H - rho * rho - d * d) / (2.0 * viewHeight * d));
	viewZenithCosAngle = clamp(viewZenithCosAngle, -1.0, 1.0);
}

vec3 SampleTransmittanceLUTFast(sampler2D transmittanceLUT, AtmospherePrecomp pre, float viewHeight, float viewZenithCosAngle)
{
	vec2 uv = TransmittanceParamsToUVFast(pre, viewHeight, viewZenithCosAngle);
	return textureLod(transmittanceLUT, uv, 0.0).rgb;
}

vec3 SampleTransmittanceLUT(sampler2D transmittanceLUT, AtmosphereParams atmo, float viewHeight, float viewZenithCosAngle)
{
	return SampleTransmittanceLUTFast(transmittanceLUT, BuildAtmospherePrecomp(atmo), viewHeight, viewZenithCosAngle);
}

vec3 SampleMultiScatterLUTFast(sampler2D multiScatterLUT, AtmosphereParams atmo, AtmospherePrecomp pre, float viewHeight, float sunZenithCosAngle)
{
	vec2 uv = vec2(sunZenithCosAngle * 0.5 + 0.5, (viewHeight - pre.bottomR) * pre.invAtmoThickness);
	uv = clamp(uv, vec2(0.0), vec2(1.0));
	return textureLod(multiScatterLUT, uv, 0.0).rgb * atmo.cameraPosAndFlags.w;
}

// Compute camera height in km above planet center.
float GetCameraPlanetHeightKm(AtmosphereParams atmo)
{
	float bottomR = atmo.planetRadiiAndAlt.x;
	float topR = atmo.planetRadiiAndAlt.y;
	float worldYKm = atmo.cameraPosAndFlags.y / max(atmo.planetRadiiAndAlt.w, 1e-3);
	float altitudeKm = max(0.001, atmo.planetRadiiAndAlt.z + max(worldYKm, 0.0));
	return clamp(bottomR + altitudeKm, bottomR + 0.001, topR - 0.01);
}

// Build horizontal basis aligned with sun azimuth for Sky-View LUT.
void BuildSunHorizontalBasis(vec3 sunDir, out vec3 sunForward, out vec3 sunRight)
{
	vec2 horiz = vec2(sunDir.x, sunDir.z);
	float lenH = length(horiz);
	if (lenH > 1e-4)
	{
		sunForward = vec3(horiz.x / lenH, 0.0, horiz.y / lenH);
	}
	else
	{
		sunForward = vec3(0.0, 0.0, 1.0);
	}
	sunRight = normalize(cross(vec3(0.0, 1.0, 0.0), sunForward));
}

// True planet limb latitude below local horizontal (radians, <= 0) for Hillaire 2020 Sec. 5.3.
float ComputeSkyHorizonLat(float viewHeight, float bottomR)
{
	return -acos(clamp(bottomR / max(viewHeight, bottomR), 0.0, 1.0));
}

// Non-linear horizon-concentrated Sky-View LUT UV mapping with dynamic half-texel split aligned
// to the true planet limb latitude (eliminates sky/ground bilinear bleeding at every altitude).
vec2 WorldDirToSkyViewUV(vec3 worldDir, vec3 sunDir, float lutHeight, float viewHeight, float bottomR)
{
	vec3 d = normalize(worldDir);
	vec3 sunForward, sunRight;
	BuildSunHorizontalBasis(sunDir, sunForward, sunRight);

	float x = dot(d, sunForward);
	float z = dot(d, sunRight);
	float lon = (abs(x) + abs(z) > 1e-6) ? atan(z, x) : 0.0; // Guard pole atan(0, 0) UB
	float u = fract(lon * SKY_INV_TWO_PI + 0.5);

	float halfTexelV = 0.5 / max(lutHeight, 4.0);
	float vSpan = max(0.5 - 2.0 * halfTexelV, 1e-4);

	float lat = asin(clamp(d.y, -1.0, 1.0)); // [-PI/2, PI/2]
	float horizonLat = ComputeSkyHorizonLat(viewHeight, bottomR);
	float v;
	if (lat >= horizonLat)
	{
		float skyRange = max(0.5 * SKY_PI - horizonLat, 1e-4);
		float s = sqrt(clamp((lat - horizonLat) / skyRange, 0.0, 1.0));
		v = (0.5 + halfTexelV) + s * vSpan;
	}
	else
	{
		float groundRange = max(0.5 * SKY_PI + horizonLat, 1e-4);
		float s = sqrt(clamp((horizonLat - lat) / groundRange, 0.0, 1.0));
		v = (0.5 - halfTexelV) - s * vSpan;
	}
	return vec2(u, v);
}

vec3 SkyViewUVToWorldDir(vec2 uv, vec3 sunDir, float lutHeight, float viewHeight, float bottomR)
{
	vec3 sunForward, sunRight;
	BuildSunHorizontalBasis(sunDir, sunForward, sunRight);

	float halfTexelV = 0.5 / max(lutHeight, 4.0);
	float vSpan = max(0.5 - 2.0 * halfTexelV, 1e-4);

	float lon = (uv.x - 0.5) * SKY_TWO_PI;
	float horizonLat = ComputeSkyHorizonLat(viewHeight, bottomR);
	float lat;
	if (uv.y >= 0.5)
	{
		float skyRange = max(0.5 * SKY_PI - horizonLat, 1e-4);
		float s = clamp((uv.y - (0.5 + halfTexelV)) / vSpan, 0.0, 1.0);
		// Slight +1e-4 rad guard ensures horizon sky row never intersects the planet sphere
		lat = min(horizonLat + 1e-4 + (s * s) * skyRange, 0.5 * SKY_PI);
	}
	else
	{
		float groundRange = max(0.5 * SKY_PI + horizonLat, 1e-4);
		float s = clamp(((0.5 - halfTexelV) - uv.y) / vSpan, 0.0, 1.0);
		// Slight -1e-4 rad guard ensures horizon ground row always hits the planet sphere
		lat = max(horizonLat - 1e-4 - (s * s) * groundRange, -0.5 * SKY_PI);
	}
	float cosLat = cos(lat);
	float sinLat = sin(lat);

	return normalize(sunForward * (cosLat * cos(lon)) + sunRight * (cosLat * sin(lon)) + vec3(0.0, sinLat, 0.0));
}

// Fast 3D hash and value noise for procedural starfield, Milky Way, and lunar maria.
float SkyHash31(vec3 p)
{
	p = fract(p * vec3(443.8975, 397.2973, 491.1871));
	p += dot(p, p.yzx + 19.19);
	return fract((p.x + p.y) * p.z);
}

float SkyValueNoise3(vec3 p)
{
	vec3 i = floor(p);
	vec3 f = fract(p);
	// Quintic C2 smoothstep eliminates axis-aligned lattice artifacts on dark night gradients
	f = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);

	float n000 = SkyHash31(i + vec3(0.0, 0.0, 0.0));
	float n100 = SkyHash31(i + vec3(1.0, 0.0, 0.0));
	float n010 = SkyHash31(i + vec3(0.0, 1.0, 0.0));
	float n110 = SkyHash31(i + vec3(1.0, 1.0, 0.0));
	float n001 = SkyHash31(i + vec3(0.0, 0.0, 1.0));
	float n101 = SkyHash31(i + vec3(1.0, 0.0, 1.0));
	float n011 = SkyHash31(i + vec3(0.0, 1.0, 1.0));
	float n111 = SkyHash31(i + vec3(1.0, 1.0, 1.0));

	float nx00 = mix(n000, n100, f.x);
	float nx10 = mix(n010, n110, f.x);
	float nx01 = mix(n001, n101, f.x);
	float nx11 = mix(n011, n111, f.x);
	float nxy0 = mix(nx00, nx10, f.y);
	float nxy1 = mix(nx01, nx11, f.y);
	return mix(nxy0, nxy1, f.z);
}

float SkyFbm3(vec3 p)
{
	// Orthonormal rotation matrix per octave breaks grid alignment completely
	const mat3 rot = mat3(
		 0.00,  0.80,  0.60,
		-0.80,  0.36, -0.48,
		-0.60, -0.48,  0.64
	);
	float sum = 0.0;
	float amp = 0.5;
	for (int i = 0; i < 4; ++i)
	{
		sum += SkyValueNoise3(p) * amp;
		p = rot * p * 2.04 + vec3(13.1, 7.3, 19.7);
		amp *= 0.5;
	}
	return sum;
}

vec3 EvaluateStarLayer(vec3 dir, float scale, float threshold, float sizeScale)
{
	vec3 p = dir * scale;
	vec3 cell = floor(p);
	vec3 f = fract(p) - 0.5;
	float rnd = SkyHash31(cell);
	if (rnd < threshold)
	{
		return vec3(0.0);
	}
	vec3 jitter = vec3(
		SkyHash31(cell + vec3(13.7, 0.0, 0.0)),
		SkyHash31(cell + vec3(0.0, 29.3, 0.0)),
		SkyHash31(cell + vec3(0.0, 0.0, 47.1))
	) - 0.5;
	float dist = length(f - jitter * 0.52);
	float star = smoothstep(0.18 * sizeScale, 0.015 * sizeScale, dist);
	float mag = (rnd - threshold) / max(1.0 - threshold, 1e-4);
	float brightness = mag * mag * mag;

	// Blackbody-inspired star tint (O/B blue-white -> A/F white -> G/K warm gold)
	float temp = SkyHash31(cell + vec3(71.3, 19.1, 3.7));
	vec3 coolStar = vec3(0.70, 0.84, 1.0);
	vec3 midStar = vec3(1.0, 0.98, 0.96);
	vec3 warmStar = vec3(1.0, 0.84, 0.65);
	vec3 tint = (temp < 0.5) ? mix(coolStar, midStar, temp * 2.0) : mix(midStar, warmStar, (temp - 0.5) * 2.0);
	return tint * (star * brightness);
}

vec3 EvaluateNightSky(vec3 worldDir, AtmosphereParams atmo, bool includeStarsAndMoon, float skyRadianceLum)
{
	vec3 d = normalize(worldDir);
	vec3 sunDir = normalize(atmo.sunDirAndIlluminance.xyz);

	// Smoothly crossfade in as the sun nears and drops below the horizon
	float nightFade = smoothstep(0.06, -0.15, sunDir.y);
	if (nightFade <= 1e-4)
	{
		return vec3(0.0);
	}

	// C-infinity / C1-smooth night sky gradient across d.y = 0 (eliminates sharp equatorial horizon crease under night auto-exposure)
	float zenithBlend = smoothstep(-0.15, 0.85, d.y);
	vec3 zenithTint = atmo.nightParams.rgb * mix(0.60, 1.15, zenithBlend);
	float horizonGlow = exp(-d.y * d.y * 42.0);
	vec3 nightCol = zenithTint + atmo.nightParams.rgb * (0.38 * horizonGlow);
	nightCol *= mix(1.0, 0.28, smoothstep(0.06, -0.28, d.y));

	if (includeStarsAndMoon && d.y > 0.0)
	{
		float horizonExtinction = smoothstep(0.0, 0.14, d.y);
		// Natural sky-brightness washout (twilight glow & moon halo dim faint stars)
		float skyWashout = exp(-skyRadianceLum * 3.5);
		float moonIntensity = atmo.moonDirAndIntensity.w;
		vec3 moonDir = normalize(atmo.moonDirAndIntensity.xyz);
		float cosMoon = dot(d, moonDir);
		float moonWashout = 1.0;
		if (moonIntensity > 1e-4 && moonDir.y > -0.05)
		{
			moonWashout = 1.0 - clamp(pow(max(cosMoon, 0.0), 16.0) * 0.75 * min(moonIntensity, 1.5), 0.0, 0.85);
		}

		if (atmo.nightParams.w > 1e-4)
		{
			// 3-scale starfield (bright nav stars + medium stars + faint deep field)
			vec3 stars = EvaluateStarLayer(d, 130.0, 0.990, 1.15) * 2.8
			           + EvaluateStarLayer(d, 230.0, 0.985, 0.95) * 1.6
			           + EvaluateStarLayer(d, 380.0, 0.990, 0.80) * 0.9;

			// Subtle tilted Milky Way galactic band with dust-lane modulation
			vec3 galacticNormal = normalize(vec3(0.42, 0.56, -0.71));
			float galLat = abs(dot(d, galacticNormal));
			float band = exp(-galLat * galLat * 26.0);
			float dust = SkyFbm3(d * 6.5);
			float rift = smoothstep(0.32, 0.68, SkyFbm3(d * 11.0 + vec3(4.2, -1.7, 2.9)));
			vec3 milkyWay = vec3(0.022, 0.028, 0.048) * (band * (0.45 + 0.9 * dust) * (1.0 - 0.55 * rift));

			nightCol += (stars + milkyWay) * (atmo.nightParams.w * horizonExtinction * skyWashout * moonWashout);
		}

		if (moonIntensity > 1e-4 && moonDir.y > -0.05)
		{
			const float cosMoonRadius = 0.99942; // ~1.95 deg aesthetic moon angular radius
			float moonEdge = smoothstep(cosMoonRadius - 0.00012, cosMoonRadius + 0.00008, cosMoon);

			vec3 moonContrib = vec3(0.0);
			if (moonEdge > 1e-4)
			{
				// Build tangent frame on moon disk for procedural lunar maria & limb darkening
				vec3 refUp = abs(moonDir.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
				vec3 moonRight = normalize(cross(refUp, moonDir));
				vec3 moonUp = cross(moonDir, moonRight);

				float sinR = sqrt(max(1.0 - cosMoonRadius * cosMoonRadius, 1e-6));
				vec2 diskCoord = vec2(dot(d, moonRight), dot(d, moonUp)) / sinR;
				float r2 = clamp(dot(diskCoord, diskCoord), 0.0, 1.0);
				float mu = sqrt(max(1.0 - r2, 0.0)); // spherical limb cosine

				// Subtle lunar maria albedo variation + gentle limb darkening
				vec3 sphereP = vec3(diskCoord, mu);
				float maria = SkyFbm3(sphereP * 2.8 + vec3(1.4, -0.7, 2.1));
				float albedo = mix(0.62, 1.08, smoothstep(0.30, 0.72, maria));
				float limb = 0.55 + 0.45 * pow(mu, 0.45);
				vec3 moonDiskColor = vec3(0.86, 0.90, 0.98) * (albedo * limb * 3.4);
				moonContrib += moonDiskColor * moonEdge;
			}

			// Soft atmospheric Mie halo around the moon
			float moonHalo = pow(max(cosMoon, 0.0), 64.0) * 0.22 + pow(max(cosMoon, 0.0), 8.0) * 0.025;
			moonContrib += vec3(0.68, 0.78, 0.98) * moonHalo;
			nightCol += moonContrib * (moonIntensity * horizonExtinction);
		}
	}

	return nightCol * nightFade;
}

#endif
