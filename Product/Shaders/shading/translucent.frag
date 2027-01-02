#include "public.h"

layout(early_fragment_tests) in;

layout(location = 0) in vec2 texCoord;
layout(location = 1) in vec3 worldPos;
layout(location = 2) in vec3 prevWorldPos;
layout(location = 3) in vec3 worldNormal;
#if TANGENT_BINORMAL_INPUT
layout(location = 4) in vec3 worldTangent;
layout(location = 5) in vec3 worldBinormal;
#endif

#ifdef GPU_SCENE
#include "gpuscene/gpuscene_define.h"
layout(location = GPUSCENE_DRAW_INDEX_LOCATION) in flat uint darwIndex;
#endif

#define BINDING_STATIC_CSM0 BINDING_TEXTURE16
#define BINDING_STATIC_CSM1 BINDING_TEXTURE17
#define BINDING_STATIC_CSM2 BINDING_TEXTURE18
#define BINDING_STATIC_CSM3 BINDING_TEXTURE19

#include "shadow/cascaded/static_mask.h"

#define BINDING_DYNAMIC_CSM0 BINDING_TEXTURE20
#define BINDING_DYNAMIC_CSM1 BINDING_TEXTURE21
#define BINDING_DYNAMIC_CSM2 BINDING_TEXTURE22
#define BINDING_DYNAMIC_CSM3 BINDING_TEXTURE23

#include "shadow/cascaded/dynamic_mask.h"

layout(binding = BINDING_TEXTURE24) uniform samplerCube diffuseIrradiance;
layout(binding = BINDING_TEXTURE25) uniform samplerCube specularIrradiance;
layout(binding = BINDING_TEXTURE26) uniform sampler2D integrateBRDF;

#ifdef DEPTH_PEELING_TRANSRPANT_PASS
layout(binding = BINDING_TEXTURE12) uniform sampler2D prevPeelingDepth;
#endif

#ifdef DEPTH_PEELING_OUTPUT_TO_ABUFFER
layout(binding = BINDING_TEXTURE12, r32ui) uniform uimage2D LinkHeader;
layout(std430, binding = BINDING_TEXTURE13) buffer LinkNextBuffer { uint LinkNext[]; };
layout(std430, binding = BINDING_TEXTURE14) buffer LinkResultBuffer { vec4 LinkResult[]; };
layout(std430, binding = BINDING_TEXTURE15) buffer LinkDepthBuffer { float LinkDepth[]; };
#define maxABufferSize global.miscs[0]
#endif

layout(location = 0) out vec4 outColor;
#if !defined(DEPTH_PEELING_TRANSRPANT_PASS) && !defined(DEPTH_PEELING_OUTPUT_TO_ABUFFER)
layout(location = 1) out vec4 outReactive;
#endif

/* Shader compiler will replace this into the texcode of the material */
#include "material_generate_code.h"

#include "lighting_evaluate.h"

#define LIGHT_ENABLE_SHADOW_ATLAS 1
#define LIGHT_ENABLE_CLUSTERED    1
#define LIGHT_ENABLE_LTC          1
#define BINDING_SHADOW_ATLAS_TEX  BINDING_TEXTURE27
#define BINDING_LTC1_TEX          BINDING_TEXTURE28
#define BINDING_LTC2_TEX          BINDING_TEXTURE29
#include "shading/light_buffer.h"

layout(binding = BINDING_DEBUG)
uniform Debug_DYN_UNIFORM
{
	uint debugOption;
} debug;

void main()
{
#ifdef DEPTH_PEELING_TRANSRPANT_PASS
	if (gl_FragCoord.z <= texelFetch(prevPeelingDepth, ivec2(gl_FragCoord.xy), 0).r) discard;
#endif
	MaterialPixelParameters parameters = ComputeMaterialPixelParameters(
		  worldPos
		, prevWorldPos
		, worldNormal
		, texCoord
#if TANGENT_BINORMAL_INPUT
		, worldTangent
		, worldBinormal
#endif
		);

	vec2 motion = parameters.motion;
	vec3 albedo = parameters.baseColor;
	vec3 normal = parameters.normal;
	vec3 emissive = parameters.emissive;
	float metallic = parameters.metal;
	float roughness = parameters.roughness;
	float ao = parameters.ao;
	float opacity = parameters.opacity;

	vec4 cameraPos = camera.viewInv * vec4(0.0, 0.0, 0.0, 1.0);

	vec3 N = normalize(parameters.normal.xyz);
	vec3 V = normalize(cameraPos.xyz - worldPos.xyz);
	vec3 R = reflect(-V, N);
	vec3 L = normalize(-global.sunLightDirAndMaxPBRLod.xyz);

	float NdotV = max(dot(N, V), 0.0);
	float MAX_REFLECTION_LOD = global.sunLightDirAndMaxPBRLod.w;

	MaterialSurface surface;
	surface.baseColor = albedo;
	surface.normal = N;
	surface.emissive = emissive;
	surface.metallic = metallic;
	surface.roughness = roughness;
	surface.ao = ao;
	surface.opacity = opacity;

	LightingInputs lighting;
	lighting.sunDirection = L;
	lighting.sunRadiance = vec3(0.0);
	lighting.sunVisibility = 1.0;
	uint dirCount = lightHeader.counts.x;
	uint primarySunIndex = 0xFFFFFFFFu;
	for (uint di = 0u; di < dirCount; ++di)
	{
		if ((GetLightFlags(gpuLights[di]) & LIGHT_FLAG_PRIMARY_SUN) != 0u)
		{
			primarySunIndex = di;
			lighting.sunDirection = normalize(-gpuLights[di].directionAndType.xyz);
			lighting.sunRadiance = gpuLights[di].colorAndVolumetric.rgb;
			if ((GetLightFlags(gpuLights[di]) & LIGHT_FLAG_CAST_SHADOW) != 0u)
			{
				lighting.sunVisibility = min(CalcStaticCSM(worldPos.xyz), CalcDynamicCSM(worldPos.xyz)).r;
			}
			break;
		}
	}
	lighting.diffuseIrradiance = TextureCubeFixedLod(diffuseIrradiance, CUBEMAP_UVW(N), 0.0).rgb;
	lighting.prefilteredRadiance = textureLod(specularIrradiance, CUBEMAP_UVW(R), roughness * MAX_REFLECTION_LOD).rgb;
	lighting.integratedBRDF = texture(integrateBRDF, vec2(NdotV, roughness)).rg;
	lighting.indirectGI = vec3(0.0);
	lighting.ao = ao;
	lighting.iblDiffuseFactor = IBL_FACTOR;

	SurfaceLightingResult lightingResult = EvaluateSurfaceLightingDetailed(surface, V, lighting);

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
	if (localCount > 0u)
	{
		bool useClustered = (lightHeader.counts.w & LIGHT_HEADER_CLUSTERED) != 0u;
		if (useClustered)
		{
			vec2 screenUV = gl_FragCoord.xy * camera.renderSize.zw;
			float viewDepth = max(-(camera.view * vec4(worldPos, 1.0)).z, lightHeader.clusterZParams.z);
			uint clusterIdx = ComputeClusterIndex(screenUV, viewDepth);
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

	vec4 finalColor = vec4(lightingResult.totalRadiance, opacity);

	uint debugOption = debug.debugOption;
	switch(debugOption)
	{
		case DRD_NONE:
			break;
		case DRD_ALBEDO:
			finalColor = vec4(albedo, 1.0);
			break;
		case DRD_NORMAL:
			finalColor = vec4(normal, 1.0);
			break;
		case DRD_METAL:
			finalColor = vec4(vec3(metallic), 1.0);
			break;
		case DRD_ROUGHNESS:
			finalColor = vec4(vec3(roughness), 1.0);
			break;
		case DRD_AO:
			finalColor = vec4(vec3(ao), 1.0);
			break;
		case DRD_EMISSIVE:
			finalColor = vec4(emissive, 1.0);
			break;
		case DRD_IBL_DIFFUSE:
			finalColor = vec4(lightingResult.ibl.diffuseIBL, 1.0);
			break;
		case DRD_IBL_SPECULAR:
			finalColor = vec4(lightingResult.ibl.specularIBL, 1.0);
			break;
		case DRD_IBL:
			finalColor = vec4(lightingResult.ambientAO, 1.0);
			break;
		case DRD_DIRECTLIGHT_DIFFUSE:
			finalColor = vec4(lightingResult.direct.diffuse, 1.0);
			break;
		case DRD_DIRECTLIGHT_SPECULAR:
			finalColor = vec4(lightingResult.direct.specular, 1.0);
			break;
		case DRD_DIRECTLIGHT:
			finalColor = vec4(lightingResult.direct.unshadowedLo, 1.0);
			break;
		case DRD_NOV:
			finalColor = vec4(vec3(NdotV), 1.0);
			break;
		case DRD_NOL:
			finalColor = vec4(vec3(lightingResult.direct.NdotL), 1.0);
			break;
		case DRD_VOH:
			finalColor = vec4(vec3(lightingResult.direct.VdotH), 1.0);
			break;
		case DRD_NDF:
			finalColor = vec4(vec3(lightingResult.direct.NDF), 1.0);
			break;
		case DRD_G:
			finalColor = vec4(vec3(lightingResult.direct.G), 1.0);
			break;
		case DRD_F:
			finalColor = vec4(lightingResult.direct.F, 1.0);
			break;
		case DRD_KS:
			finalColor = vec4(lightingResult.ibl.kS, 1.0);
			break;
		case DRD_KD:
			finalColor = vec4(lightingResult.ibl.kD, 1.0);
			break;
		case DRD_DIRECT:
			finalColor = vec4(lightingResult.direct.shadowedLo, 1.0);
			break;
		case DRD_INDIRECT:
			finalColor = vec4(vec3(0), 1.0);
			break;
		case DRD_SCATTERING:
			finalColor = vec4(vec3(0), 1.0);
			break;
		case DRD_MOTION:
			finalColor = vec4(motion * 100.0, 0, 0);
			break;
		case DRD_LIGHT_HEATMAP:
			finalColor = vec4(EvaluateLightHeatmapColor(activeLightCount), opacity);
			break;
	}

#ifdef DEPTH_PEELING_OUTPUT_TO_ABUFFER
	ivec2 pixelCoord = ivec2(gl_FragCoord.xy);
	uint newHeaderIndex = 1 + atomicAdd(LinkNext[0], 1);
	if (newHeaderIndex >= maxABufferSize)
	{
		discard;
	}
	uint oldHeaderIndex = imageAtomicExchange(LinkHeader, pixelCoord, newHeaderIndex);
	LinkNext[newHeaderIndex] = oldHeaderIndex;
	LinkResult[newHeaderIndex] = finalColor;
	LinkDepth[newHeaderIndex] = gl_FragCoord.z;
	discard;
#else
	outColor = finalColor;
#ifndef DEPTH_PEELING_TRANSRPANT_PASS
	outReactive = finalColor.a > 0.0 ? vec4(1.0, 1.0, 1.0, sqrt(clamp(finalColor.a, 0.0, 1.0))) : vec4(0.0);
#endif
#endif
}
