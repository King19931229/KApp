#ifdef VIRTUAL_GEOMETRY
#include "public.h"
#else
#include "public.h"
mat4 prevWorldToClip = camera.prevViewProj;
mat4 worldToClip = camera.viewProj;
#endif

#ifdef GPU_SCENE

#include "gpuscene/gpuscene_define.h"

layout(std430, binding = BINDING_MATERIAL_PARAMETER) readonly buffer MaterialParameterPackBuffer { float MaterialParameterData[]; };
layout(std430, binding = BINDING_MATERIAL_TEXTURE_BINDING) readonly buffer MaterialTextureBindingPackBuffer { MaterialTextureBindingStruct MaterialTextureBinding[]; };
layout(std430, binding = BINDING_MATERIAL_INDEX) readonly buffer MaterialIndexPackBuffer { uint MaterialIndex[]; };

#extension GL_EXT_nonuniform_qualifier : require
layout(binding = BINDING_TEXTURE0) uniform sampler2D materialTextures[];

uint materialIndex = MaterialIndex[darwIndex];

vec4 SampleMaterialTexture(in vec2 texCoord, in uint slot)
{
	uint index = MaterialTextureBinding[materialIndex].binding[slot];
	return index == 0xFFFFFFFFu ? vec4(0) : texture(materialTextures[nonuniformEXT(index)], texCoord);
}

vec4 SampleDiffuse(in vec2 texCoord)
{
	return SampleMaterialTexture(texCoord, 0);
}
vec4 SampleDiffuseLod(in vec2 texCoord, float mip)
{
	uint index = MaterialTextureBinding[materialIndex].binding[0];
	return index == 0xFFFFFFFFu ? vec4(0) : textureLod(materialTextures[nonuniformEXT(index)], texCoord, mip);
}

vec4 SampleNormal(in vec2 texCoord)
{
	return SampleMaterialTexture(texCoord, 1);
}

#if PBR_MATERIAL_SPECULAR_GLOSINESS
vec4 SampleSpecularGlosiness(in vec2 texCoord)
{
	return SampleMaterialTexture(texCoord, 2);
}
#else
vec4 SampleMetalRoughness(in vec2 texCoord)
{
	return SampleMaterialTexture(texCoord, 2);
}
#endif

vec4 SampleEmissive(in vec2 texCoord)
{
	return SampleMaterialTexture(texCoord, 3);
}

vec4 SampleAO(in vec2 texCoord)
{
	return SampleMaterialTexture(texCoord, 4);
}

struct ShadingStruct
{
	vec4 baseColorFactor;
#if PBR_MATERIAL_SPECULAR_GLOSINESS
	vec4 diffuseFactor;
	vec4 specularFactor;
#endif
	vec4 emissiveFactor;
	float metallicFactor;
	float roughnessFactor;
	float alphaMask;
	float alphaMaskCutoff;
} shading;

#else // ifndef GPU_SCENE

#ifdef VIRTUAL_GEOMETRY
#define MATERIAL_TEXTURE_BINDING0 BINDING_VIRTUAL_GEOMETRY_TEXTURE0
#define MATERIAL_TEXTURE_BINDING1 BINDING_VIRTUAL_GEOMETRY_TEXTURE1
#define MATERIAL_TEXTURE_BINDING2 BINDING_VIRTUAL_GEOMETRY_TEXTURE2
#define MATERIAL_TEXTURE_BINDING3 BINDING_VIRTUAL_GEOMETRY_TEXTURE3
#define MATERIAL_TEXTURE_BINDING4 BINDING_VIRTUAL_GEOMETRY_TEXTURE4
#else
#define MATERIAL_TEXTURE_BINDING0 BINDING_TEXTURE0
#define MATERIAL_TEXTURE_BINDING1 BINDING_TEXTURE1
#define MATERIAL_TEXTURE_BINDING2 BINDING_TEXTURE2
#define MATERIAL_TEXTURE_BINDING3 BINDING_TEXTURE3
#define MATERIAL_TEXTURE_BINDING4 BINDING_TEXTURE4
#endif

#if HAS_MATERIAL_TEXTURE0
layout(binding = MATERIAL_TEXTURE_BINDING0) uniform sampler2D diffuseSampler;
vec4 SampleDiffuse(in vec2 texCoord)
{
	return texture(diffuseSampler, texCoord);
}
vec4 SampleDiffuseLod(in vec2 texCoord, float mip)
{
	return textureLod(diffuseSampler, texCoord, mip);
}
#endif

#if HAS_MATERIAL_TEXTURE1
layout(binding = MATERIAL_TEXTURE_BINDING1) uniform sampler2D normalSampler;
vec4 SampleNormal(in vec2 texCoord)
{
	return texture(normalSampler, texCoord);
}
#endif

#if HAS_MATERIAL_TEXTURE2
#if PBR_MATERIAL_SPECULAR_GLOSINESS
layout(binding = MATERIAL_TEXTURE_BINDING2) uniform sampler2D specularGlosinessSampler;
vec4 SampleSpecularGlosiness(in vec2 texCoord)
{
	return texture(specularGlosinessSampler, texCoord);
}
#else
layout(binding = MATERIAL_TEXTURE_BINDING2) uniform sampler2D metalRoughnessSampler;
vec4 SampleMetalRoughness(in vec2 texCoord)
{
	return texture(metalRoughnessSampler, texCoord);
}
#endif
#endif

#if HAS_MATERIAL_TEXTURE3
layout(binding = MATERIAL_TEXTURE_BINDING3) uniform sampler2D emissiveSampler;
vec4 SampleEmissive(in vec2 texCoord)
{
	return texture(emissiveSampler, texCoord);
}
#endif

#if HAS_MATERIAL_TEXTURE4
layout(binding = MATERIAL_TEXTURE_BINDING4) uniform sampler2D aoSampler;
vec4 SampleAO(in vec2 texCoord)
{
	return texture(aoSampler, texCoord);
}
#endif

layout(binding = BINDING_SHADING)
uniform Shading_DYN_UNIFORM
{
	vec4 baseColorFactor;
#if PBR_MATERIAL_SPECULAR_GLOSINESS
	vec4 diffuseFactor;
	vec4 specularFactor;
#endif
	vec4 emissiveFactor;
	float metallicFactor;
	float roughnessFactor;
	float alphaMask;
	float alphaMaskCutoff;
} shading;

#endif // GPU_SCENE

#if VIRTUAL_TEXTURE_INPUT

layout(binding = BINDING_TEXTURE16) uniform sampler2D physicalSampler0;
layout(binding = BINDING_TEXTURE17) uniform sampler2D physicalSampler1;
layout(binding = BINDING_TEXTURE18) uniform sampler2D physicalSampler2;
layout(binding = BINDING_TEXTURE19) uniform sampler2D physicalSampler3;

layout(std430, binding = BINDING_VIRTUAL_TEXTURE_DESCRIPTION) buffer VirtualTextureDescriptionBuffer { uvec4 VirtualTextureDescription[]; };
layout(std430, binding = BINDING_VIRTUAL_TEXTURE_FEEDBACK_RESULT) buffer VirtualTextureFeedbackResultBuffer { vec4 VirtualTextureFeedbackResult[]; };

layout(binding = BINDING_VIRTUAL_TEXTURE_BINDING)
uniform VirtualTextureBinding_DYN_UNIFORM
{
	uvec4 binding[4]; 
} virtual_binding;

vec4 SampleFromVirtualTexture(uint binding, vec2 texCoord, vec4 pageInfo)
{
#ifndef VIRTUAL_TEXTURE_FEEDBACK_PASS
	if (pageInfo.w != 1.0)
	{
		float pageX = floor(pageInfo.x * 255.0 + 0.5);
		float pageY = floor(pageInfo.y * 255.0 + 0.5);
		float pageMip = floor(pageInfo.z * 255.0 + 0.5);
		float virutalMip = floor(pageInfo.w * 255.0 + 0.5);

		uint virtualID = virtual_binding.binding[binding / 4][binding & 3];
		float maxVirtualMip = VirtualTextureDescription[virtualID].y;

		float tileSize = float(virtual_texture_constant.description.x);
		float paddingSize = float(virtual_texture_constant.description.y);

		vec2 texCoordInTile = fract(texCoord * exp2(maxVirtualMip - virutalMip));

		vec2 texelPos = paddingSize + (tileSize + paddingSize * 2) * vec2(pageX, pageY) + tileSize * texCoordInTile;
		vec2 texCoordInPhysical = texelPos / textureSize(physicalSampler0, int(pageMip));

		return textureLod(physicalSampler0, texCoordInPhysical, pageMip);
	}
	else
	{
		return vec4(0);
	}
#else
	return vec4(0);
#endif
}

float ComputeVirtualMipLevel(vec2 texCoord, uint binding, float mipBias)
{
	uint virtualID = virtual_binding.binding[binding / 4][binding & 3];

	float maxMipLevel = float(VirtualTextureDescription[virtualID].y);
	vec2 textureSize = vec2(float(VirtualTextureDescription[virtualID].w));

	vec2 uv = texCoord * textureSize;
	vec2 dx = dFdx(uv);
	vec2 dy = dFdy(uv);

	return clamp((0.5 * log2(max(dot(dx, dx), dot(dy, dy))) + 0.5 + mipBias), 0, maxMipLevel);
}

#else

vec4 SampleFromVirtualTexture(vec2 texCoord, vec4 pageInfo)
{
	return vec4(0);
}

#endif

#if VIRTUAL_TEXTURE_INPUT

#if defined(VIRTUAL_TEXTURE_FEEDBACK_PASS)

layout(binding = BINDING_VIRTUAL_TEXTURE_FEEDBACK_TARGET)
uniform VirtualTextureFeedback_DYN_UNIFORM
{
	uvec4 miscs;
	uvec4 miscs2;
} virtual_feedback;

void WriteVirtualFeedback(vec2 texCoord, uint binding)
{
	uint virtualTargetBinding = virtual_feedback.miscs.x;
	float feedbackRatio = float(virtual_texture_constant.description2.x);
	if (virtualTargetBinding == binding)
	{
		uint virtualID = virtual_feedback.miscs.y;
		vec2 tableSize = vec2(virtual_feedback.miscs.zw);

		uint mipBias = virtual_feedback.miscs2.x;
		uint maxMip = virtual_feedback.miscs2.y;
		vec2 textureSize = vec2(virtual_feedback.miscs2.zw);

		vec2 page = floor(texCoord * tableSize);

		vec2 uv = texCoord * textureSize;
		vec2 dx = dFdx(uv) / feedbackRatio;
		vec2 dy = dFdy(uv) / feedbackRatio;
		uint mip = clamp(uint(0.5 * log2(max(dot(dx, dx), dot(dy, dy))) + 0.5 + mipBias), 0, maxMip);

		FeedbackRT = vec4(page / 255.0, mip / 255.0, virtualID / 255.0);
	}
}

#elif defined(BASE_PASS)

layout(binding = BINDING_VIRTUAL_TEXTURE_FEEDBACK_TARGET)
uniform VirtualTextureFeedback_DYN_UNIFORM
{
	uvec4 miscs;
	uvec4 miscs2;
} virtual_feedback;

void WriteVirtualFeedback(vec2 uv, uint binding)
{
	uint virtualTargetBinding = virtual_feedback.miscs.x;
	uint feedbackRatio = virtual_texture_constant.description2.x;
	uint targetX = virtual_texture_constant.description2.z;
	uint targetY = virtual_texture_constant.description2.w;
	targetX = targetY = (feedbackRatio - 1) / 2;
	uvec2 texelPos = uvec2(gl_FragCoord.xy);
	if (virtualTargetBinding == binding)
	{
		uint virtualID = virtual_feedback.miscs.y;
		vec2 tableSize = vec2(virtual_feedback.miscs.zw);

		uint mipBias = virtual_feedback.miscs2.x;
		uint maxMip = virtual_feedback.miscs2.y;
		vec2 textureSize = vec2(virtual_feedback.miscs2.zw);

		vec2 page = floor(texCoord * tableSize);

		vec2 uv = texCoord * textureSize;
		vec2 dx = dFdx(uv);
		vec2 dy = dFdy(uv);
		uint mip = clamp(uint(0.5 * log2(max(dot(dx, dx), dot(dy, dy))) + 0.5 + mipBias), 0, maxMip);

		uint feedbackWidth = virtual_texture_constant.description.z;
		if (texelPos.x % feedbackRatio == targetX && texelPos.y % feedbackRatio == targetY)
		{
			uint writePos = texelPos.x / feedbackRatio + (texelPos.y / feedbackRatio) * feedbackWidth;
			VirtualTextureFeedbackResult[writePos] = vec4(page / 255.0, mip / 255.0, virtualID / 255.0);
		}
	}
}

#else

void WriteVirtualFeedback(vec2 uv, uint binding)
{
}

#endif // VIRTUAL_TEXTURE_FEEDBACK_PASS
#endif // VIRTUAL_TEXTURE_INPUT

#include "material/material_types.h"
#include "material/material_evaluate.h"

#define MANUAL_SRGB MATERIAL_MANUAL_SRGB
#define SRGB_FAST_APPROXIMATION MATERIAL_SRGB_FAST_APPROXIMATION

const float MIN_ROUGHNESS = MATERIAL_MIN_ROUGHNESS;
const float MIN_REFLECTANCE = MATERIAL_MIN_REFLECTANCE;
const float EPSILON = MATERIAL_EPSILON;

float ConvertMetallic(vec3 diffuse, vec3 specular, float maxSpecular)
{
	return MaterialConvertMetallic(diffuse, specular, maxSpecular);
}

vec4 SRGBtoLINEAR(vec4 srgbIn, bool decoded)
{
	return MaterialSRGBToLinear(srgbIn, decoded);
}

MaterialPixelParameters ComputeMaterialPixelParameters(
	  vec3 worldPos
	, vec3 prevWorldPos
	, vec3 worldNormal
	, vec2 texCoord
#if TANGENT_BINORMAL_INPUT
	, vec3 worldTangent
	, vec3 worldBinormal
#endif
	)
{
	float worldNormalLenSq = dot(worldNormal, worldNormal);
	vec3 geomN = worldNormalLenSq > 1e-12 ? (worldNormal * inversesqrt(worldNormalLenSq)) : vec3(0.0, 1.0, 0.0);
	vec3 geomDndx = dFdx(geomN);
	vec3 geomDndy = dFdy(geomN);
	float geomNormalVariance = dot(geomDndx, geomDndx) + dot(geomDndy, geomDndy);

#ifdef DEPTH_PEELING_TRANSRPANT_PASS
	ivec2 screenCoord = ivec2(gl_FragCoord.xy);
	if (gl_FragCoord.z <= texelFetch(prevPeelingDepth, screenCoord, 0).r)
	{
		discard;
	}
#endif

#ifdef GPU_SCENE
	uint materialParameterReadOffset = 0;
#if PBR_MATERIAL_SPECULAR_GLOSINESS
	uint materialParameterSize = 20;
#else
	uint materialParameterSize = 12;
#endif
	shading.baseColorFactor = vec4
	(
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 1],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 2],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 3]
	);
	materialParameterReadOffset += 4;
#if PBR_MATERIAL_SPECULAR_GLOSINESS
	shading.diffuseFactor = vec4
	(
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 1],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 2],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 3]
	);
	materialParameterReadOffset += 4;
	shading.specularFactor = vec4
	(
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 1],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 2],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 3]
	);
	materialParameterReadOffset += 4;
#endif
	shading.emissiveFactor = vec4
	(
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 1],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 2],
		MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset + 3]
	);
	materialParameterReadOffset += 4;

	shading.metallicFactor = MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset];
	materialParameterReadOffset += 1;
	shading.roughnessFactor = MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset];
	materialParameterReadOffset += 1;
	shading.alphaMask = MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset];
	materialParameterReadOffset += 1;
	shading.alphaMaskCutoff = MaterialParameterData[darwIndex * materialParameterSize + materialParameterReadOffset];
	materialParameterReadOffset += 1;
#endif // GPU_SCENE

	MaterialPBRParameters pbrParams;
#if PBR_MATERIAL_SPECULAR_GLOSINESS
	pbrParams.baseColorFactor = shading.diffuseFactor;
	pbrParams.specularFactor = shading.specularFactor;
	pbrParams.isSpecularGlossiness = true;
#else
	pbrParams.baseColorFactor = shading.baseColorFactor;
	pbrParams.specularFactor = vec4(1.0);
	pbrParams.isSpecularGlossiness = false;
#endif
	pbrParams.emissiveFactor = shading.emissiveFactor;
	pbrParams.metallicFactor = shading.metallicFactor;
	pbrParams.roughnessFactor = shading.roughnessFactor;
	pbrParams.alphaMask = shading.alphaMask;
	pbrParams.alphaMaskCutoff = shading.alphaMaskCutoff;

	MaterialTextureSamples texSamples;
	texSamples.diffuseSample = vec4(0.0);
	texSamples.normalSample = vec4(0.5, 0.5, 1.0, 1.0);
	texSamples.metalRoughnessOrSpecGlossSample = vec4(1.0);
	texSamples.emissiveSample = vec4(0.0);
	texSamples.aoSample = vec4(1.0);
	texSamples.hasDiffuse = false;
	texSamples.diffuseAlreadyLinear = false;
	texSamples.hasNormal = false;
	texSamples.hasMetalRoughnessOrSpecGloss = false;
	texSamples.specGlossAlreadyLinear = false;
	texSamples.hasEmissive = false;
	texSamples.emissiveAlreadyLinear = false;
	texSamples.hasAO = false;

#if HAS_MATERIAL_TEXTURE0
	texSamples.hasDiffuse = true;
#if HAS_VIRTUAL_MATERIAL_TEXTURE0
	WriteVirtualFeedback(texCoord, 0);
	float minVirtualMip = round(255.0 * SampleDiffuseLod(texCoord, 0).w);
	float virtualMip = max(ComputeVirtualMipLevel(texCoord, 0, 0), minVirtualMip);
	vec4 virtualPageInfo0 = SampleDiffuseLod(texCoord, floor(virtualMip));
	vec4 d0 = SRGBtoLINEAR(SampleFromVirtualTexture(0, texCoord, virtualPageInfo0), false);
	vec4 virtualPageInfo1 = SampleDiffuseLod(texCoord, ceil(virtualMip));
	vec4 d1 = SRGBtoLINEAR(SampleFromVirtualTexture(0, texCoord, virtualPageInfo1), false);
	texSamples.diffuseSample = mix(d0, d1, fract(virtualMip));
	texSamples.diffuseAlreadyLinear = true;
#else
	texSamples.diffuseSample = SampleDiffuse(texCoord);
	texSamples.diffuseAlreadyLinear = (MATERIAL_TEXTURE0_SRGB != 0);
#endif
#endif

	float opacity = EvaluatePBRMaterialOpacityCore(pbrParams, texSamples);
	if (shading.alphaMask > 0 && opacity < shading.alphaMaskCutoff)
	{
		discard;
	}

#if (TANGENT_BINORMAL_INPUT && HAS_MATERIAL_TEXTURE1)
	texSamples.hasNormal = true;
	texSamples.normalSample = SampleNormal(texCoord);
#endif

#if PBR_MATERIAL_METAL_ROUGHNESS
	#if HAS_MATERIAL_TEXTURE2
	texSamples.hasMetalRoughnessOrSpecGloss = true;
	texSamples.metalRoughnessOrSpecGlossSample = SampleMetalRoughness(texCoord);
	#endif
#endif

#if PBR_MATERIAL_SPECULAR_GLOSINESS
	#if HAS_MATERIAL_TEXTURE2
	texSamples.hasMetalRoughnessOrSpecGloss = true;
	texSamples.metalRoughnessOrSpecGlossSample = SampleSpecularGlosiness(texCoord);
	texSamples.specGlossAlreadyLinear = (MATERIAL_TEXTURE2_SRGB != 0);
	#endif
#endif

#if HAS_MATERIAL_TEXTURE3
	texSamples.hasEmissive = true;
	texSamples.emissiveSample = SampleEmissive(texCoord);
	texSamples.emissiveAlreadyLinear = (MATERIAL_TEXTURE3_SRGB != 0);
#endif

#if HAS_MATERIAL_TEXTURE4
	texSamples.hasAO = true;
	texSamples.aoSample = SampleAO(texCoord);
#endif

	MaterialEvalInput evalInput;
	evalInput.worldPos = worldPos;
	evalInput.geometricNormal = worldNormal;
	evalInput.shadingNormal = worldNormal;
#if TANGENT_BINORMAL_INPUT
	evalInput.tangent = worldTangent;
	evalInput.bitangent = worldBinormal;
	evalInput.hasTangentBasis = true;
#else
	evalInput.tangent = vec3(0.0);
	evalInput.bitangent = vec3(0.0);
	evalInput.hasTangentBasis = false;
#endif
	evalInput.uv = texCoord;
	evalInput.frontFacing = gl_FrontFacing;
#ifdef GPU_SCENE
	evalInput.materialID = materialIndex;
#else
	evalInput.materialID = 0u;
#endif

	MaterialSurface surface = EvaluatePBRMaterialCore(evalInput, pbrParams, texSamples, global.miscs[1] != 0u);

	if (global.miscs[1] == 0u)
	{
		float kernelRoughness2 = min(0.5 * geomNormalVariance, 0.18);
		float alpha = surface.roughness * surface.roughness;
		float minAlpha2 = MATERIAL_MIN_ROUGHNESS * MATERIAL_MIN_ROUGHNESS * MATERIAL_MIN_ROUGHNESS * MATERIAL_MIN_ROUGHNESS;
		float filteredAlpha2 = clamp(alpha * alpha + kernelRoughness2, minAlpha2, 1.0);
		surface.roughness = sqrt(sqrt(filteredAlpha2));
	}

	MaterialPixelParameters parameters;
	parameters.position = worldPos;
	parameters.normal = surface.normal;
	parameters.baseColor = surface.baseColor;
	parameters.opacity = surface.opacity;
	parameters.metal = surface.metallic;
	parameters.roughness = surface.roughness;
	parameters.emissive = surface.emissive;
	parameters.ao = surface.ao;

	vec4 prev = prevWorldToClip * vec4(prevWorldPos, 1.0);
	vec4 curr = worldToClip * vec4(worldPos, 1.0);
	vec2 prevUV = 0.5 * (prev.xy / prev.w + vec2(1.0));
	vec2 currUV = 0.5 * (curr.xy / curr.w + vec2(1.0));
	parameters.motion = prevUV - currUV;

	return parameters;
}
