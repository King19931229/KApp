#ifndef CLOUD_COMMON_H
#define CLOUD_COMMON_H

#include "sky/atmosphere_common.h"
#include "cloud/cloud_shadow_common.h"

struct VolumetricCloudParams
{
	vec4 layerParams;        // x=bottomAltKm, y=topAltKm, z=invThicknessKm, w=planetBottomRadiusKm
	vec4 shapeParams;        // x=coverage, y=cloudType, z=densityScale, w=erosionStrength
	vec4 scaleParams;        // x=weatherScale, y=shapeScale, z=detailScale, w=curlStrength
	vec4 windAndTime;        // xyz=baseWindOffsetKm (x,0,z) + manualOffset, w=elapsedTimeSec
	vec4 windDeltaAndMisc;   // xyz=baseFrameWindDeltaKm, w=anvilFactor
	vec4 morphParams;        // x=heightVariation(0..1), y=billowCrispness(0..1), z=windShearLean(0..2), w=midLayerCoverage(0..1)
	vec4 motionEvolution;    // x=updraftOffsetKm, y=detailMorphOffsetKm, z=curlEvolPhase, w=weatherEvolPhase
	vec4 layerWindOffset;    // xy=midLayerWindUVPhase, zw=cirrusWindUVPhase (exact period-wrapped!)
	vec4 layerWindDelta;     // xy=midFrameWindDeltaKm.xz, zw=cirrusFrameWindDeltaKm.xz
	vec4 motionParams;       // x=windShearSpeedMul, y=updraftStrengthNorm, z=motionTimeScale, w=traceEpochMod32
	vec4 lightingParams;     // x=silverLiningG, y=backScatterG, z=multiScatterAtten, w=multiScatterExt
	vec4 ambientParams;      // x=ambientIntensity, y=powderStrength, z=groundBounceScale, w=wetnessDarkening
	vec4 cirrusParams;       // x=cirrusCoverage, y=cirrusAltKm, z=cirrusScale, w=cirrusDensity
	vec4 marchParams;        // x=maxViewSteps, y=lightSteps, z=maxRayDistKm, w=detailFadeDistKm
	vec4 screenParams;       // x=histW, y=histH, z=traceW, w=traceH
	vec4 fullScreenAndMip;   // x=fullW, y=fullH, z=hiZTraceMip, w=hiZEdgeMip
	vec4 temporalParams;     // x=subpixelIdx(0..3), y=temporalBlend, z=historyValid, w=evolAndParamActivity
	vec4 debugAndMisc;       // x=debugView, y=worldUnitsPerKm, z=cameraAltKm, w=enableFlags
	vec4 prevCamPosAndDt;    // xyz=prevCameraWorldPos, w=frameDtSec
	mat4 unjitteredProjInv;  // CPU-precomputed inverse(unjitteredProj)
	mat4 prevUnjitteredProj; // CPU-precomputed previous frame unjitteredProj
};

struct VolumetricCloudFrameData
{
	AtmosphereParams atmo;
	VolumetricCloudParams cloud;
	VolumetricCloudShadowParams shadow;
};

float CloudRemap(float v, float lo, float hi, float newLo, float newHi)
{
	return newLo + ((v - lo) / max(hi - lo, 1e-5)) * (newHi - newLo);
}

float CloudRemapClamped(float v, float lo, float hi, float newLo, float newHi)
{
	float t = clamp((v - lo) / max(hi - lo, 1e-5), 0.0, 1.0);
	return mix(newLo, newHi, t);
}

// Pure spatial Interleaved Gradient Noise (zero frame jumping)
float CloudIGNBase(vec2 pixel)
{
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

// Per-pixel golden-ratio low-discrepancy temporal sequence (increments +1 only when THIS subpixel is retraced!)
float CloudTemporalJitter(vec2 pixel, float traceEpochMod32)
{
	return fract(CloudIGNBase(pixel) + traceEpochMod32 * 0.61803398875);
}

ivec2 CloudBayerOffset(uint idx)
{
	uint i = idx & 3u;
	if (i == 0u) return ivec2(0, 0);
	if (i == 1u) return ivec2(1, 1);
	if (i == 2u) return ivec2(1, 0);
	return ivec2(0, 1);
}

// Reconstruct world-space ray direction from unjittered screen UV using CPU-precomputed unjitteredProjInv
vec3 ReconstructUnjitteredWorldRay(vec2 uv, mat4 unjitteredProjInv, mat4 viewInv)
{
	vec2 ndc = uv * 2.0 - 1.0;
	vec4 viewH = unjitteredProjInv * vec4(ndc, 1.0, 1.0);
	vec3 viewDir = viewH.xyz / max(abs(viewH.w), 1e-8);
	if (viewH.w < 0.0)
	{
		viewDir = -viewDir;
	}
	return normalize((viewInv * vec4(viewDir, 0.0)).xyz);
}

// C1-smooth 5-tap clamped Catmull-Rom filter (shared by temporal reprojection and composite upsample)
vec4 SampleCloudCatmullRom(sampler2D tex, vec2 uv, vec2 texSize)
{
	vec2 invSize = 1.0 / texSize;
	vec2 samplePos = uv * texSize;
	vec2 texPos1 = floor(samplePos - 0.5) + 0.5;
	vec2 f = samplePos - texPos1;

	vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
	vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
	vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
	vec2 w3 = f * f * (-0.5 + 0.5 * f);

	vec2 w12 = w1 + w2;
	vec2 offset12 = w2 / max(w12, vec2(1e-5));

	vec2 texPos0 = clamp((texPos1 - 1.0) * invSize, 0.5 * invSize, 1.0 - 0.5 * invSize);
	vec2 texPos3 = clamp((texPos1 + 2.0) * invSize, 0.5 * invSize, 1.0 - 0.5 * invSize);
	vec2 texPos12 = clamp((texPos1 + offset12) * invSize, 0.5 * invSize, 1.0 - 0.5 * invSize);

	vec4 s0 = textureLod(tex, vec2(texPos12.x, texPos0.y), 0.0);
	vec4 s1 = textureLod(tex, vec2(texPos0.x, texPos12.y), 0.0);
	vec4 s2 = textureLod(tex, vec2(texPos12.x, texPos12.y), 0.0);
	vec4 s3 = textureLod(tex, vec2(texPos3.x, texPos12.y), 0.0);
	vec4 s4 = textureLod(tex, vec2(texPos12.x, texPos3.y), 0.0);

	float cw0 = w12.x * w0.y;
	float cw1 = w0.x * w12.y;
	float cw2 = w12.x * w12.y;
	float cw3 = w3.x * w12.y;
	float cw4 = w12.x * w3.y;

	vec4 result = (s0 * cw0 + s1 * cw1 + s2 * cw2 + s3 * cw3 + s4 * cw4) / max(cw0 + cw1 + cw2 + cw3 + cw4, 1e-5);
	vec4 hullMin = min(s2, min(min(s0, s1), min(s3, s4)));
	vec4 hullMax = max(s2, max(max(s0, s1), max(s3, s4)));
	return clamp(result, max(hullMin, vec4(0.0)), vec4(hullMax.rgb, clamp(hullMax.a, 0.0, 1.0)));
}

// Exact two-root ray-sphere intersection (sphere centered at origin)
bool CloudRaySphereTwo(vec3 ro, vec3 rd, float r, out float t0, out float t1)
{
	float b = dot(ro, rd);
	float c = dot(ro, ro) - r * r;
	float disc = b * b - c;
	if (disc < 0.0)
	{
		t0 = -1.0;
		t1 = -1.0;
		return false;
	}
	float s = sqrt(disc);
	t0 = -b - s;
	t1 = -b + s;
	return t1 >= 0.0;
}

// Computes active raymarch interval [tStart, tEnd] through planetary cloud shell [rBottom, rTop].
// Works seamlessly below clouds, inside clouds, and overlooking a cloud sea from high altitude (e.g. 14 km).
bool ComputeCloudShellInterval(vec3 ro, vec3 rd, float rGround, float rBottom, float rTop, float maxDist,
	out float tStart, out float tEnd)
{
	float camR = length(ro);
	float tBot0, tBot1, tTop0, tTop1;
	bool hitTop = CloudRaySphereTwo(ro, rd, rTop, tTop0, tTop1);
	if (!hitTop)
	{
		tStart = 0.0;
		tEnd = 0.0;
		return false;
	}

	float tGround = RaySphereIntersectNearest(ro, rd, rGround);
	bool hitBot = CloudRaySphereTwo(ro, rd, rBottom, tBot0, tBot1);

	if (camR < rBottom)
	{
		// Below cloud layer: blocked if ray hits planet before reaching cloud bottom
		if (tGround > 0.0 && (!hitBot || tGround < tBot1))
		{
			tStart = 0.0;
			tEnd = 0.0;
			return false;
		}
		tStart = max(0.0, tBot1);
		tEnd = max(0.0, tTop1);
	}
	else if (camR > rTop)
	{
		// High-altitude camera above clouds looking down at cloud sea
		if (tTop0 < 0.0)
		{
			tStart = 0.0;
			tEnd = 0.0;
			return false;
		}
		tStart = max(0.0, tTop0);
		tEnd = (hitBot && tBot0 > 0.0) ? min(tBot0, tTop1) : tTop1;
	}
	else
	{
		// Inside cloud shell
		tStart = 0.0;
		if (hitBot && tBot0 > 0.0)
		{
			tEnd = min(tBot0, tTop1);
		}
		else
		{
			tEnd = tTop1;
		}
	}

	if (tGround > 0.0)
	{
		tEnd = min(tEnd, tGround);
	}
	tEnd = min(tEnd, maxDist);
	return tEnd > tStart + 0.01;
}

// Authentic meteorological height gradient:
//   - Crisp Lifting Condensation Level (LCL) flat base with soft feathering
//   - Wild per-cloud ceiling height driven by localType (0.05..1.0 -> NO flat uniform horizon shelf!)
//   - Convective vertical taper into rising cauliflower turrets + optional cumulonimbus spreading anvil
float CloudHeightGradient(float h, float cloudType, float anvilFactor)
{
	float t = clamp(cloudType, 0.0, 1.0);
	// Realistic condensation base: low clouds have crisp flat bases, towering cores rise smoothly
	float botFade = smoothstep(0.0, mix(0.08, 0.14, t), h);

	// Per-cloud ceiling varies widely from 22% to 96% of shell thickness so clouds NEVER look uniform
	float ceiling = mix(0.22, 0.96, (t > 0.0) ? pow(t, 1.15) : 0.0);
	float topFade = smoothstep(ceiling, ceiling * mix(0.46, 0.66, t), h);

	// Natural convective taper: pyramidal rising cauliflower turrets (prevents blocky rectangular walls)
	float taper = mix(1.0, mix(0.62, 1.0, smoothstep(0.0, 0.55, 1.0 - h)), t * (1.0 - anvilFactor * 0.55));
	float prof = botFade * topFade * taper;

	// Feathered cumulonimbus tropopause anvil flare ONLY on peak storm spires (t > 0.65)
	float anvilMask = smoothstep(0.68, 0.86, h) * smoothstep(0.99, 0.87, h);
	float anvil = anvilMask * clamp(anvilFactor, 0.0, 1.0) * smoothstep(0.65, 0.96, t);
	return clamp(prof + anvil * 0.48, 0.0, 1.0);
}

// Henyey-Greenstein phase function
float CloudHG(float cosTheta, float g)
{
	float g2 = g * g;
	float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4);
	return (1.0 - g2) / (4.0 * SKY_PI * denom * sqrt(denom));
}

// Dual-lobe HG: crisp forward silver lining + soft back-scatter halo
float CloudDualPhase(float cosTheta, float gFwd, float gBack)
{
	return mix(CloudHG(cosTheta, gBack), CloudHG(cosTheta, gFwd), 0.72);
}

// Precomputed per-ray lighting & phase constants (0 LUT / phase cost inside the march loop!)
struct CloudRayLighting
{
	vec3 lightDir;
	vec3 lightRadiantBottom;
	vec3 lightRadiantMid;
	vec3 lightRadiantTop;
	vec3 skyAmbientTop;
	vec3 skyAmbientHorizon;
	vec3 groundBounce;
	vec3 phaseOctaves; // 3-octave multi-scattering phase values
	float isMoon;
};

CloudRayLighting BuildCloudRayLighting(vec3 rd, AtmosphereParams atmo, VolumetricCloudParams cloud,
	sampler2D transmittanceLUT, sampler2D skyViewLUT)
{
	CloudRayLighting L;
	AtmospherePrecomp pre = BuildAtmospherePrecomp(atmo);

	vec3 sunDir = normalize(atmo.sunDirAndIlluminance.xyz);
	vec3 moonDir = normalize(atmo.moonDirAndIntensity.xyz);
	float sunHorizonVis = smoothstep(-0.08, 0.04, sunDir.y);
	float moonInt = atmo.moonDirAndIntensity.w;
	bool useMoon = (sunHorizonVis < 0.05 && moonInt > 1e-4 && moonDir.y > 0.02);

	L.isMoon = useMoon ? 1.0 : 0.0;
	L.lightDir = useMoon ? moonDir : sunDir;

	float rBot = cloud.layerParams.w + cloud.layerParams.x;
	float rTop = cloud.layerParams.w + cloud.layerParams.y;
	float rMid = 0.5 * (rBot + rTop);

	if (useMoon)
	{
		float moonElev = smoothstep(0.02, 0.22, moonDir.y);
		vec3 moonRad = vec3(0.50, 0.64, 0.96) * (moonInt * 1.15 * moonElev);
		L.lightRadiantBottom = moonRad * 0.72;
		L.lightRadiantMid = moonRad * 0.88;
		L.lightRadiantTop = moonRad * 1.05;
	}
	else
	{
		vec3 sunIrrad = atmo.sunColorAndDisk.rgb * atmo.sunDirAndIlluminance.w;
		float sunVisBot = PlanetShadowSoft(rBot, pre.bottomR, sunDir.y);
		float sunVisMid = PlanetShadowSoft(rMid, pre.bottomR, sunDir.y);
		float sunVisTop = PlanetShadowSoft(rTop, pre.bottomR, sunDir.y);

		// At low sunset angles, elevated cloud crowns catch richer golden-orange light above surface haze
		vec3 tBot = SampleTransmittanceLUTFast(transmittanceLUT, pre, rBot, sunDir.y) * sunVisBot;
		vec3 tMid = SampleTransmittanceLUTFast(transmittanceLUT, pre, rMid, sunDir.y + 0.006) * sunVisMid;
		vec3 tTop = SampleTransmittanceLUTFast(transmittanceLUT, pre, rTop, sunDir.y + 0.014) * sunVisTop;

		// Enhance warm sunset multi-bounce illumination as sun approaches horizon
		float sunsetWarmth = smoothstep(0.22, -0.02, sunDir.y) * sunVisTop;
		vec3 fireBoost = mix(vec3(1.0), vec3(1.85, 1.35, 1.05), sunsetWarmth);

		L.lightRadiantBottom = sunIrrad * tBot * mix(vec3(1.0), fireBoost, 0.5);
		L.lightRadiantMid = sunIrrad * tMid * mix(vec3(1.0), fireBoost, 0.8);
		L.lightRadiantTop = sunIrrad * tTop * fireBoost;
	}

	// Sample SkyViewLUT twice (zenith + horizon along view azimuth) once per ray
	float viewHeight = GetCameraPlanetHeightKm(atmo);
	float skyViewH = float(textureSize(skyViewLUT, 0).y);

	vec2 uvZenith = WorldDirToSkyViewUV(vec3(0.0, 0.98, 0.199), sunDir, skyViewH, viewHeight, pre.bottomR);
	vec3 horizDir = normalize(vec3(rd.x, 0.06, rd.z));
	vec2 uvHoriz = WorldDirToSkyViewUV(horizDir, sunDir, skyViewH, viewHeight, pre.bottomR);

	vec3 zenithSky = textureLod(skyViewLUT, uvZenith, 0.0).rgb;
	vec3 horizSky = textureLod(skyViewLUT, uvHoriz, 0.0).rgb;
	vec3 nightAmb = atmo.nightParams.rgb * smoothstep(0.08, -0.14, sunDir.y);

	L.skyAmbientTop = (zenithSky * 0.65 + horizSky * 0.35 + nightAmb * 1.45) * (cloud.ambientParams.x * 1.25);
	L.skyAmbientHorizon = (horizSky + nightAmb * 0.85);

	// Warm sunlit/moonlit ground bounce + twilight horizon bounce illuminates cloud undersides naturally
	float lightUp = max(L.lightDir.y, 0.0);
	vec3 groundSun = L.lightRadiantBottom * (atmo.groundAlbedoAndOzoneWidth.rgb * (lightUp * 0.45 + 0.12));
	L.groundBounce = (groundSun + horizSky * 0.62 + zenithSky * 0.25 + nightAmb * 0.75) * (cloud.ambientParams.z * cloud.ambientParams.x);

	// Precompute 3-octave Dual-Lobe HG phase values once per ray (4*PI normalized to spherical albedo)
	float cosTheta = dot(rd, L.lightDir);
	float gFwd = cloud.lightingParams.x;
	float gBack = cloud.lightingParams.y;
	L.phaseOctaves = vec3(
		CloudDualPhase(cosTheta, gFwd, gBack),
		CloudDualPhase(cosTheta, gFwd * 0.45, gBack * 0.45),
		mix(1.0 / (4.0 * SKY_PI), CloudDualPhase(cosTheta, gFwd * 0.18, gBack * 0.18), 0.5)
	) * (4.0 * SKY_PI);
	return L;
}

// Fast 3-octave energy-conserving multi-scattering (calibrated to KSkyAtmosphere scene radiance)
float EvaluateCloudMultiScatter(float lightOD, vec3 phaseOctaves, VolumetricCloudParams cloud, float cosTheta)
{
	float a = cloud.lightingParams.z; // luminance attenuation per octave (~0.62)
	float b = cloud.lightingParams.w; // extinction attenuation per octave (~0.45)

	float s0 = exp(-lightOD) * phaseOctaves.x;
	float s1 = a * exp(-lightOD * b) * phaseOctaves.y;
	float s2 = (a * a) * exp(-lightOD * (b * b)) * phaseOctaves.z;
	// Soft isotropic deep-cloud floor mimics 4th+ order internal diffusion so thick billows glow cream-soft
	float s3 = (a * a * a) * exp(-lightOD * (b * b * b * 0.65));

	// Subtle powder effect (restrained on backlit cores to prevent dark-ring artifact)
	float powder = 1.0 - cloud.ambientParams.y * exp(-lightOD * 1.8) * (1.0 - clamp(cosTheta * 0.5 + 0.5, 0.0, 1.0));
	return (s0 + s1 + s2 + s3) * powder * 0.34;
}

// Interpolate altitude-dependent sun/moon transmittance with 0 texture fetches inside march loop
vec3 EvalAltitudeDirectLight(CloudRayLighting L, float h)
{
	if (h < 0.5)
	{
		return mix(L.lightRadiantBottom, L.lightRadiantMid, h * 2.0);
	}
	return mix(L.lightRadiantMid, L.lightRadiantTop, (h - 0.5) * 2.0);
}

// Sample Weather2D at world horizontal position (km) with wind drift + smooth synoptic evolution wave
vec4 SampleCloudWeather(vec3 pKm, VolumetricCloudParams cloud, sampler2D weather2D)
{
	vec2 weatherUV = (pKm.xz + cloud.windAndTime.xz) * cloud.scaleParams.x;
	vec4 w = textureLod(weather2D, weatherUV, 0.0);
	// Smooth synoptic birth/dissipation pressure wave driven by WeatherEvolutionSpeed (integer harmonics for exact 2*PI wrap!)
	float evol = cloud.motionEvolution.w;
	if (abs(evol) > 1e-4)
	{
		vec2 wavePos = weatherUV * 6.2831853;
		float synopticWave = 0.5 * sin(wavePos.x * 2.0 + evol) * cos(wavePos.y * 2.0 - evol)
		                   + 0.5 * sin(wavePos.x * 3.0 - wavePos.y * 2.0 + evol * 2.0);
		w.r = clamp(w.r + synopticWave * 0.09, 0.0, 1.0);
		w.g = clamp(w.g + synopticWave * 0.06, 0.02, 1.0);
	}
	return w;
}

// Base macro cloud density (1 Weather2D + 1 Shape3D fetch; used for coarse skip & L2-hot light/shadow march)
float SampleCloudBaseDensity(vec3 pKm, float h, vec4 weather, VolumetricCloudParams cloud,
	sampler3D shape3D, float shapeMip)
{
	float globalCov = cloud.shapeParams.x;
	if (globalCov <= 0.001) return 0.0;

	// Remap local weather coverage by global artistic coverage control
	float localCov = clamp(CloudRemap(weather.r, 1.0 - globalCov, 1.0, 0.0, 1.0), 0.0, 1.0);
	if (localCov <= 0.001) return 0.0;

	// Respect high-dynamic-range per-cloud height variation (morphParams.x) to destroy uniform flat horizon shelves!
	float heightVar = clamp(cloud.morphParams.x, 0.0, 1.0);
	float localType = clamp(mix(cloud.shapeParams.y, weather.g, heightVar), 0.02, 1.0);
	// Slight bias toward artist cloudType without flattening weather.g's natural dynamic range
	localType = clamp(localType + (cloud.shapeParams.y - 0.5) * (0.45 * (1.0 - 0.35 * heightVar)), 0.02, 1.0);

	float heightGrad = CloudHeightGradient(h, localType, cloud.windDeltaAndMisc.w);
	if (heightGrad <= 0.001) return 0.0;

	// Wind-shear vertical lean + altitude differential wind + convective upward boil (driven by UpdraftSpeedMps!)
	float shear = cloud.morphParams.z;
	float shearMul = mix(1.0, cloud.motionParams.x, h * 0.35);
	float updraftKm = cloud.motionEvolution.x * (0.30 + 0.70 * localType);
	vec3 shapePos = pKm + vec3(
		cloud.windAndTime.x * shearMul + h * (0.80 * shear),
		-updraftKm,
		cloud.windAndTime.z * shearMul + h * (0.48 * shear));
	// Stretched vertical noise frequency gives crisp multi-tiered cauliflower domes instead of smooth extruded pills
	vec3 sampleUVW = vec3(shapePos.x, shapePos.y * 1.45, shapePos.z) * cloud.scaleParams.y;
	vec4 shapeSample = textureLod(shape3D, sampleUVW, shapeMip);

	float lowFreqFbm = dot(shapeSample.gba, vec3(0.625, 0.25, 0.125));
	float crisp = clamp(cloud.morphParams.y, 0.0, 1.0);
	// POSITIVE (1 - lowFreqFbm) carves deep 3D cauliflower crevices between billows (fixes extruded-loaf look!)
	float baseShape = CloudRemapClamped(shapeSample.r, (1.0 - lowFreqFbm) * mix(0.30, 0.56, crisp), 1.0, 0.0, 1.0);

	// Modulate coverage with height profile BEFORE density remap so bases stay crisp & towers break into irregular domes
	float anvilBoost = smoothstep(0.70, 0.88, h) * cloud.windDeltaAndMisc.w * smoothstep(0.62, 0.95, localType) * 0.36;
	float covAtH = clamp(localCov * mix(0.65, 1.24, heightGrad) + anvilBoost * localCov, 0.0, 1.0);
	float sculpted = baseShape * heightGrad;

	float baseDensity = CloudRemapClamped(sculpted, 1.0 - clamp(covAtH * 1.12, 0.0, 0.98), 1.0, 0.0, 1.0) * covAtH;
	// Crisp volumetric core ramp: airy feathered condensation base -> solid billowing cumulus body
	baseDensity *= smoothstep(0.0, 0.14, h) * mix(0.76, 1.40, (h > 0.0) ? pow(h, 0.72) : 0.0);
	return baseDensity;
}

// Full Nubis density with animated 3D Curl turbulence + rising convective Detail3D morphing
float SampleCloudFullDensity(vec3 pKm, float h, float distKm, vec4 weather, VolumetricCloudParams cloud,
	sampler3D shape3D, sampler3D detail3D, sampler2D curl2D)
{
	float baseDensity = SampleCloudBaseDensity(pKm, h, weather, cloud, shape3D, 0.0);
	if (baseDensity <= 0.001) return 0.0;

	float erosion = cloud.shapeParams.w;
	float detailFadeDist = cloud.marchParams.w;
	// Keep cauliflower detail alive at medium distance, smoothly fade out far away (saves 3D texture BW)
	float detailWeight = 1.0 - smoothstep(detailFadeDist * 0.50, detailFadeDist * 1.35, distKm);

	// Skip expensive 3D detail fetch inside deep opaque cores (baseDensity > 0.72) or beyond detail fade distance
	if (erosion > 0.001 && detailWeight > 0.02 && baseDensity < 0.72)
	{
		float morphKm = cloud.motionEvolution.y;
		float updraftDetailKm = cloud.motionEvolution.x * 1.35;
		vec3 detailCoord = (pKm + vec3(
			cloud.windAndTime.x + morphKm,
			-h * 0.35 - updraftDetailKm,
			cloud.windAndTime.z + morphKm * 0.65)) * cloud.scaleParams.z;

		// 2D Curl turbulence evolves over time via curlEvolPhase (integer multipliers for seamless [0,1) wrap!)
		float curlAmt = cloud.scaleParams.w * detailWeight;
		if (curlAmt > 0.001)
		{
			float curlPhase = cloud.motionEvolution.z;
			vec2 curlUV = (pKm.xz + cloud.windAndTime.xz) * (cloud.scaleParams.y * 1.65) + vec2(curlPhase, -curlPhase);
			vec2 curl = textureLod(curl2D, curlUV, 0.0).rg;
			detailCoord.xz += curl * (curlAmt * (1.1 - h * 0.55));
			detailCoord.y += (curl.x - curl.y) * (curlAmt * 0.35);
		}

		vec3 detailSample = textureLod(detail3D, detailCoord, 0.0).rgb;
		float detailFbm = dot(detailSample, vec3(0.625, 0.25, 0.125));

		// Nubis height-inverted erosion: silky wispy bases, crisp billowing cauliflower tops
		float detailMod = mix(detailFbm, 1.0 - detailFbm, clamp(h * 4.5, 0.0, 1.0));
		float crispMul = mix(0.38, 0.64, clamp(cloud.morphParams.y, 0.0, 1.0));
		baseDensity = CloudRemapClamped(baseDensity, detailMod * erosion * detailWeight * crispMul, 1.0, 0.0, 1.0);
	}

	float moistureBoost = mix(0.85, 1.40, weather.b);
	return baseDensity * cloud.shapeParams.z * moistureBoost;
}

// Fast analytical mid-altitude Altocumulus / Mackerel layer (~5.5 km, 1 sphere hit, ~0.02 ms)
// Exact integer-periodic UVs guarantee 100% seamless wrap; returns exact spherical tHit (-1 on miss).
float EvaluateMidAltocumulusLayer(vec3 ro, vec3 rd, float maxDistKm, AtmosphereParams atmo, VolumetricCloudParams cloud,
	CloudRayLighting L, sampler2D weather2D, sampler2D curl2D, inout vec3 radiance, inout float transmittance)
{
	float midCov = cloud.morphParams.w;
	if (midCov <= 0.01 || transmittance < 0.02)
	{
		return -1.0;
	}

	float midAltKm = clamp(cloud.layerParams.y + 0.85, 4.6, 7.2);
	float rMid = cloud.layerParams.w + midAltKm;
	float t0, t1;
	if (!CloudRaySphereTwo(ro, rd, rMid, t0, t1))
	{
		return -1.0;
	}

	float camR = length(ro);
	float tHit = (camR < rMid) ? t1 : t0;
	if (tHit <= 0.05 || tHit > min(maxDistKm, 145.0))
	{
		return -1.0;
	}

	float tGround = RaySphereIntersectNearest(ro, rd, cloud.layerParams.w);
	if (tGround > 0.0 && tGround < tHit)
	{
		return -1.0;
	}

	vec3 pHit = ro + rd * tHit;
	// Exact period-wrapped mid-layer UV phase + integer-periodic curl phase -> zero wrap teleport!
	vec2 baseUV = pHit.xz * (cloud.scaleParams.x * 1.05) + cloud.layerWindOffset.xy;
	vec2 curl = textureLod(curl2D, baseUV * 3.0 + vec2(cloud.motionEvolution.z, 0.0), 0.0).rg * 0.035;

	vec4 wMacro = textureLod(weather2D, baseUV + curl, 0.0);
	vec2 tuftUV = vec2(baseUV.x * 3.0 + baseUV.y * 1.0, baseUV.y * 4.0 - baseUV.x * 1.0) + curl * 1.6;
	vec4 wTuft = textureLod(weather2D, tuftUV + vec2(0.31, 0.19), 0.0);
	vec4 wFine = textureLod(weather2D, tuftUV * 2.0 + curl * 2.0 + vec2(0.73, 0.41), 0.0);

	float patchMask = smoothstep(0.08, 0.68, wMacro.b * 0.70 + wMacro.g * 0.30);
	float rippleCore = wTuft.b * 0.68 + wFine.b * 0.32;
	float wispyBreak = mix(0.62, 1.0, wFine.a * 0.55 + wFine.g * 0.45);
	float signal = rippleCore * wispyBreak * mix(0.35, 1.08, patchMask);
	float threshold = mix(0.86, 0.20, clamp(midCov, 0.0, 1.0));
	float tufts = CloudRemapClamped(signal, threshold, 0.95, 0.0, 1.0);
	tufts = (tufts > 0.0) ? pow(tufts, 1.35) : 0.0;
	float horizonFade = smoothstep(0.015, 0.14, abs(rd.y));
	float density = tufts * horizonFade * mix(0.38, 0.78, clamp(midCov, 0.0, 1.0));
	if (density <= 0.002)
	{
		return -1.0;
	}

	float pathFactor = clamp(1.0 / max(abs(rd.y), 0.16), 1.0, 3.2);
	float od = density * 0.44 * pathFactor;
	float midTrans = exp(-od);

	vec2 sunShiftUV = tuftUV + L.lightDir.xz * (0.65 * cloud.scaleParams.x * 1.05);
	float sunOcc = textureLod(weather2D, sunShiftUV + vec2(0.31, 0.19), 0.0).b;
	float lightOD = (sunOcc * density) * 2.35;

	float cosTheta = dot(rd, L.lightDir);
	float ms = EvaluateCloudMultiScatter(lightOD, L.phaseOctaves, cloud, cosTheta);
	vec3 directLit = L.lightRadiantTop * (ms * 0.98);
	vec3 ambientLit = mix(L.groundBounce * 0.65, L.skyAmbientTop * 0.72, 0.55);
	vec3 midRad = (directLit + ambientLit) * (1.0 - midTrans);

	float aerialFade = exp(-tHit * 0.011);
	vec3 fadedRad = mix(L.skyAmbientHorizon * (1.0 - midTrans), midRad, aerialFade);

	radiance += transmittance * fadedRad;
	transmittance *= midTrans;
	return tHit;
}

// Analytical high-altitude Cirrus layer (single sphere hit, ~0.02 ms, exact integer-periodic wrap!)
float EvaluateCirrusLayer(vec3 ro, vec3 rd, float maxDistKm, AtmosphereParams atmo, VolumetricCloudParams cloud,
	CloudRayLighting L, sampler2D weather2D, inout vec3 radiance, inout float transmittance)
{
	float cirrusCov = cloud.cirrusParams.x;
	float cirrusDens = cloud.cirrusParams.w;
	if (cirrusCov <= 0.005 || cirrusDens <= 0.005 || transmittance < 0.02)
	{
		return -1.0;
	}

	float rCirrus = cloud.layerParams.w + cloud.cirrusParams.y;
	float tC0, tC1;
	if (!CloudRaySphereTwo(ro, rd, rCirrus, tC0, tC1))
	{
		return -1.0;
	}

	float camR = length(ro);
	float tHit = (camR < rCirrus) ? tC1 : tC0;
	if (tHit <= 0.05 || tHit > min(maxDistKm, 180.0))
	{
		return -1.0;
	}

	float tGround = RaySphereIntersectNearest(ro, rd, cloud.layerParams.w);
	if (tGround > 0.0 && tGround < tHit)
	{
		return -1.0;
	}

	vec3 pHit = ro + rd * tHit;
	// Exact period-wrapped jet-stream cirrus UV phase + integer-periodic multi-octave matrices -> zero wrap teleport!
	vec2 uv0 = pHit.xz * cloud.cirrusParams.z + cloud.layerWindOffset.zw;
	float c0 = textureLod(weather2D, uv0, 0.0).a;
	vec2 uv1 = vec2(uv0.x * 2.0 + uv0.y * 1.0, uv0.y * 2.0 - uv0.x * 1.0) + vec2(0.37, 0.71);
	float c1 = textureLod(weather2D, uv1, 0.0).a;
	vec2 uv2 = vec2(uv0.x * 4.0 - uv0.y * 1.0, uv0.y * 3.0 + uv0.x * 1.0) + vec2(0.19, 0.63);
	float c2 = textureLod(weather2D, uv2, 0.0).a;

	float streak = c0 * 0.58 + c1 * 0.28 + c2 * 0.14;
	float density = clamp(CloudRemapClamped(streak, 1.0 - cirrusCov * 0.96, 1.0, 0.0, 1.0) * cirrusDens, 0.0, 1.0);
	density = (density > 0.0) ? pow(density, 0.92) : 0.0;
	float horizonFade = smoothstep(0.012, 0.14, abs(rd.y));
	density *= horizonFade;
	if (density <= 0.002)
	{
		return -1.0;
	}

	float pathFactor = clamp(1.0 / max(abs(rd.y), 0.13), 1.0, 4.2);
	float od = density * 0.62 * pathFactor;
	float cirrusTrans = exp(-od);

	float cosTheta = dot(rd, L.lightDir);
	float cirrusPhase = mix(CloudHG(cosTheta, 0.62), CloudHG(cosTheta, -0.15), 0.25) * (4.0 * SKY_PI);
	vec3 directLit = L.lightRadiantTop * (cirrusPhase * exp(-od * 0.30) * 0.38);
	vec3 ambientLit = L.skyAmbientTop * 0.62;
	vec3 cirrusRad = (directLit + ambientLit) * (1.0 - cirrusTrans);

	float aerialFade = exp(-tHit * 0.0075);
	vec3 fadedRad = mix(L.skyAmbientHorizon * (1.0 - cirrusTrans), cirrusRad, aerialFade);

	radiance += transmittance * fadedRad;
	transmittance *= cirrusTrans;
	return tHit;
}

#endif
