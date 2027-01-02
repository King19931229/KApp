#include "public.h"

#include "shading_public.h"

layout(location = 0) in vec2 screenCoord;

layout(binding = BINDING_TEXTURE0) uniform sampler2D gbuffer0;
layout(binding = BINDING_TEXTURE1) uniform sampler2D gbuffer1;
layout(binding = BINDING_TEXTURE2) uniform sampler2D gbuffer2;
layout(binding = BINDING_TEXTURE3) uniform sampler2D gbuffer3;
layout(binding = BINDING_TEXTURE4) uniform sampler2D gbuffer4;

layout(binding = BINDING_TEXTURE5) uniform sampler2D shadowMask;
layout(binding = BINDING_TEXTURE6) uniform sampler2D giMask;
layout(binding = BINDING_TEXTURE7) uniform sampler2D aoMask;
layout(binding = BINDING_TEXTURE8) uniform sampler2D scatteringMask;
layout(binding = BINDING_TEXTURE9) uniform sampler2D ssrMask;

layout(binding = BINDING_TEXTURE10) uniform samplerCube diffuseIrradiance;
layout(binding = BINDING_TEXTURE11) uniform samplerCube specularIrradiance;
layout(binding = BINDING_TEXTURE12) uniform sampler2D integrateBRDF;

layout(location = 0) out vec4 outColor;
#ifdef DEFERRED_WRITE_REFLECTION_HISTORY
layout(location = 1) out vec4 outSurfaceColor;
#endif

#include "gbuffer.h"
#include "lighting_evaluate.h"
#include "shading/deferred_material.h"

#define LIGHT_ENABLE_SHADOW_ATLAS 1
#define LIGHT_ENABLE_CLUSTERED    1
#define LIGHT_ENABLE_LTC          1
#define BINDING_SHADOW_ATLAS_TEX  BINDING_TEXTURE13
#define BINDING_LTC1_TEX          BINDING_TEXTURE14
#define BINDING_LTC2_TEX          BINDING_TEXTURE15
#include "shading/light_buffer.h"

void DecodeGBuffer(in vec2 uv, out vec3 worldPos, out vec3 worldNormal, out vec2 motion, out vec3 baseColor, out vec3 emissive, out float metal, out float roughness, out float ao, out float linearDepth, out vec2 modelData)
{
	GBufferEncodeData encode;
	encode.gbuffer0 = texture(gbuffer0, uv);
	encode.gbuffer1 = texture(gbuffer1, uv);
	encode.gbuffer2 = texture(gbuffer2, uv);
	encode.gbuffer3 = texture(gbuffer3, uv);
	encode.gbuffer4 = texture(gbuffer4, uv);
	encode.uv = uv;

	GBufferDecodeData decode = DecodeGBufferData(encode);

	worldPos = decode.worldPos;
	worldNormal = decode.worldNormal;
	motion = decode.motion;
	baseColor = decode.baseColor;
	emissive = decode.emissive;
	metal = decode.metal;
	roughness = decode.roughness;
	ao = decode.ao;
	linearDepth = DecodeDepth(encode.gbuffer0);
	modelData = encode.gbuffer3.zw;
}

layout(binding = BINDING_DEBUG)
uniform Debug_DYN_UNIFORM
{
	uint debugOption;
} debug;

void main()
{
	vec3 worldPos;
	vec3 worldNormal;
	vec2 motion;
	vec3 albedo;
	vec3 emissive;
	float metallic;
	float roughness;
	float ao;
	float linearDepth;
	vec2 modelData;

	DecodeGBuffer(screenCoord, worldPos, worldNormal, motion, albedo, emissive, metallic, roughness, ao, linearDepth, modelData);

	bool hasSurface = (linearDepth >= 0.0 && linearDepth < 0.9999 && dot(worldNormal, worldNormal) > 1e-6);
	if (!hasSurface && debug.debugOption == DRD_NONE)
	{
		vec4 skyScattering = texture(scatteringMask, screenCoord);
		outColor = vec4(skyScattering.rgb, 1.0);
#ifdef DEFERRED_WRITE_REFLECTION_HISTORY
		outSurfaceColor = vec4(0.0);
#endif
		return;
	}

	bool sdfgiOwnsSky = (global.miscs[2] != 0u);
	// Ray-traced SDFGI already computes full hemisphere geometric occlusion (Stage A HiZ + Stage B GlobalSDF):
	// avoid physically invalid RTAO double-occlusion & RTAO grain on SDFGI (preserve artist materialAO only).
	if (!sdfgiOwnsSky)
	{
		ao *= texture(aoMask, screenCoord).r;
	}

	vec4 cameraPos = camera.viewInv * vec4(0.0, 0.0, 0.0, 1.0);

	vec3 N = hasSurface ? normalize(worldNormal.xyz) : vec3(0.0, 1.0, 0.0);
	vec3 V = normalize(cameraPos.xyz - worldPos.xyz);
	vec3 R = reflect(-V, N);
	vec3 L = normalize(-global.sunLightDirAndMaxPBRLod.xyz);

	float NdotV = max(dot(N, V), 0.0);

	// shadow combine
	float shadow = texture(shadowMask, screenCoord).r;

	// IBL
	float MAX_REFLECTION_LOD = global.sunLightDirAndMaxPBRLod.w;
	vec3 irradiance = TextureCubeFixedLod(diffuseIrradiance, CUBEMAP_UVW(N), 0.0).rgb;

	vec3 prefilteredColor = textureLod(specularIrradiance, CUBEMAP_UVW(R), roughness * MAX_REFLECTION_LOD).rgb;   
	vec4 ssr = texture(ssrMask, screenCoord);
	vec4 giSample = texture(giMask, screenCoord);
	float skyVis = sdfgiOwnsSky ? clamp(giSample.a, 0.0, 1.0) : 1.0;
	// Physically consistent specular environment: sky cubemap weighted by ray-traced skyVis,
	// plus local scene diffuse-bounce radiance for occluded rough surfaces (luma-safe on saturated dielectrics).
	float albedoLum = max(dot(albedo, vec3(0.2126, 0.7152, 0.0722)), 0.08);
	vec3 scalarIrr = vec3(dot(giSample.rgb, vec3(0.2126, 0.7152, 0.0722)) / albedoLum);
	vec3 chanIrr = giSample.rgb / max(albedo, vec3(0.08));
	float minAlb = min(albedo.r, min(albedo.g, albedo.b));
	vec3 localSpecEnv = mix(scalarIrr, chanIrr, smoothstep(0.04, 0.16, minAlb));
	float localSpecWeight = max(roughness * roughness, 0.85 * metallic);
	vec3 specEnv = prefilteredColor * skyVis + localSpecEnv * ((1.0 - skyVis) * localSpecWeight);
	prefilteredColor = mix(specEnv, ssr.rgb, ssr.a);

	vec2 envBRDF = texture(integrateBRDF, vec2(NdotV, roughness)).rg;

	MaterialSurface surface;
	surface.baseColor = albedo;
	surface.normal = N;
	surface.emissive = emissive;
	surface.metallic = metallic;
	surface.roughness = roughness;
	surface.ao = ao;
	surface.opacity = 1.0;

	LightingInputs lighting;
	lighting.sunDirection = L;
	lighting.sunRadiance = vec3(1.0);
	lighting.sunVisibility = shadow;
	uint dirCount = lightHeader.counts.x;
	uint primarySunIndex = 0xFFFFFFFFu;
	for (uint di = 0u; di < dirCount; ++di)
	{
		if ((GetLightFlags(gpuLights[di]) & LIGHT_FLAG_PRIMARY_SUN) != 0u)
		{
			primarySunIndex = di;
			lighting.sunDirection = normalize(-gpuLights[di].directionAndType.xyz);
			lighting.sunRadiance = gpuLights[di].colorAndVolumetric.rgb;
			if ((GetLightFlags(gpuLights[di]) & LIGHT_FLAG_CAST_SHADOW) == 0u)
			{
				lighting.sunVisibility = 1.0;
			}
			break;
		}
	}
	if (primarySunIndex == 0xFFFFFFFFu)
	{
		lighting.sunRadiance = vec3(0.0);
	}
	lighting.diffuseIrradiance = irradiance;
	lighting.prefilteredRadiance = prefilteredColor;
	lighting.integratedBRDF = envBRDF;
	lighting.indirectGI = giSample.rgb;
	lighting.ao = ao;
	lighting.iblDiffuseFactor = sdfgiOwnsSky ? 0.0 : IBL_FACTOR;

	SurfaceLightingResult lightingResult = EvaluateSurfaceLightingDetailed(surface, V, lighting);

	// Accumulate additional directional lights and all local lights (Point / Spot / Rect Area)
	vec3 extraDirectLo = vec3(0.0);
	vec3 extraDirectUnshadowed = vec3(0.0);
	vec3 extraDiffuse = vec3(0.0);
	vec3 extraSpecular = vec3(0.0);

	for (uint di = 0u; di < dirCount; ++di)
	{
		if (di == primarySunIndex) continue;
		vec3 uLo, diff, spec;
		extraDirectLo += EvaluateGPULight(surface, worldPos, N, V, gpuLights[di], 1.0, uLo, diff, spec);
		extraDirectUnshadowed += uLo;
		extraDiffuse += diff;
		extraSpecular += spec;
	}

	uint localCount = lightHeader.counts.y;
	uint activeLightCount = 0u;
	if (hasSurface && localCount > 0u)
	{
		bool useClustered = (lightHeader.counts.w & LIGHT_HEADER_CLUSTERED) != 0u;
		if (useClustered)
		{
			float viewDepth = max(-(camera.view * vec4(worldPos, 1.0)).z, lightHeader.clusterZParams.z);
			uint clusterIdx = ComputeClusterIndex(screenCoord, viewDepth);
			uvec2 gridEntry = clusterLightGrid[clusterIdx];
			activeLightCount = gridEntry.y;
			for (uint ci = 0u; ci < gridEntry.y; ++ci)
			{
				uint lightIdx = clusterLightIndices[gridEntry.x + ci];
				GPULight l = gpuLights[lightIdx];
				vec3 uLo, diff, spec;
				extraDirectLo += EvaluateGPULightWithLocalShadow(surface, worldPos, N, V, l, uLo, diff, spec);
				extraDirectUnshadowed += uLo;
				extraDiffuse += diff;
				extraSpecular += spec;
			}
		}
		else
		{
			activeLightCount = localCount;
			for (uint li = 0u; li < localCount; ++li)
			{
				GPULight l = gpuLights[dirCount + li];
				vec3 uLo, diff, spec;
				extraDirectLo += EvaluateGPULightWithLocalShadow(surface, worldPos, N, V, l, uLo, diff, spec);
				extraDirectUnshadowed += uLo;
				extraDiffuse += diff;
				extraSpecular += spec;
			}
		}
	}

	lightingResult.direct.diffuse += extraDiffuse;
	lightingResult.direct.specular += extraSpecular;
	lightingResult.direct.unshadowedLo += extraDirectUnshadowed;
	lightingResult.direct.shadowedLo += extraDirectLo;
	lightingResult.totalRadiance += extraDirectLo;

	float NdotL = lightingResult.direct.NdotL;
	float VdotH = lightingResult.direct.VdotH;
	float NDF = lightingResult.direct.NDF;
	float G = lightingResult.direct.G;
	vec3 F = lightingResult.direct.F;
	vec3 kS = lightingResult.ibl.kS;
	vec3 kD = lightingResult.ibl.kD;
	vec3 diffuseIBL = lightingResult.ibl.diffuseIBL;
	vec3 specularIBL = lightingResult.ibl.specularIBL;
	vec3 diffuseLight = lightingResult.direct.diffuse;
	vec3 specularLight = lightingResult.direct.specular;
	vec3 Lo = lightingResult.direct.unshadowedLo;
	vec3 direct = lightingResult.direct.shadowedLo;
	vec3 ambient = lightingResult.ambientAO;
	vec3 indirect = lightingResult.indirectAO;

	vec3 final = lightingResult.totalRadiance;
	if (hasSurface && modelData.x > 0.0)
		final = ApplyDeferredMaterial(final, modelData, albedo, emissive, metallic, roughness, N, V,
			lighting.sunDirection, lighting.sunRadiance * lighting.sunVisibility, specularIBL);

#ifdef DEFERRED_WRITE_REFLECTION_HISTORY
	outSurfaceColor = hasSurface ? vec4(final, 1.0) : vec4(0.0);
#endif

	vec4 scattering = texture(scatteringMask, screenCoord);
	final = final * scattering.a + scattering.rgb;

	outColor = vec4(final, 1.0);

	uint debugOption = debug.debugOption;
	switch(debugOption)
	{
		case DRD_NONE:
			break;
		case DRD_ALBEDO:
			outColor = vec4(albedo, 1.0);
			break;
		case DRD_NORMAL:
			outColor = vec4(worldNormal, 1.0);
			break;
		case DRD_METAL:
			outColor = vec4(metallic);
			break;
		case DRD_ROUGHNESS:
			outColor = vec4(roughness);
			break;
		case DRD_AO:
			outColor = vec4(ao);
			break;
		case DRD_EMISSIVE:
			outColor = vec4(emissive, 1.0);
			break;
		case DRD_IBL_DIFFUSE:
			outColor = vec4(diffuseIBL, 1.0);
			break;
		case DRD_IBL_SPECULAR:
			outColor = vec4(specularIBL, 1.0);
			break;
		case DRD_IBL:
			outColor = vec4(ambient, 1.0);
			break;
		case DRD_DIRECTLIGHT_DIFFUSE:
			outColor = vec4(diffuseLight, 1.0);
			break;
		case DRD_DIRECTLIGHT_SPECULAR:
			outColor = vec4(specularLight, 1.0);
			break;
		case DRD_DIRECTLIGHT:
			outColor = vec4(Lo, 1.0);
			break;
		case DRD_NOV:
			outColor = vec4(NdotV);
			break;
		case DRD_NOL:
			outColor = vec4(NdotL);
			break;
		case DRD_VOH:
			outColor = vec4(VdotH);
			break;
		case DRD_NDF:
			outColor = vec4(NDF);
			break;
		case DRD_G:
			outColor = vec4(G);
			break;
		case DRD_F:
			outColor = vec4(F, 1.0);
			break;
		case DRD_KS:
			outColor = vec4(kS, 1.0);
			break;
		case DRD_KD:
			outColor = vec4(kD, 1.0);
			break;
		case DRD_DIRECT:
			outColor = vec4(direct, 1.0);
			break;
		case DRD_INDIRECT:
			outColor = vec4(indirect, 1.0);
			break;
		case DRD_SCATTERING:
			outColor = scattering;
			break;
		case DRD_MOTION:
			outColor = vec4(motion * 100.0, 0, 0);
			break;
		case DRD_LIGHT_HEATMAP:
		{
			outColor = hasSurface
				? vec4(EvaluateLightHeatmapColor(activeLightCount), 1.0)
				: vec4(0.02, 0.02, 0.04, 1.0);
			break;
		}
	}
}
