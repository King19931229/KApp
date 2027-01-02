#ifndef MATERIAL_ACCESS_H
#define MATERIAL_ACCESS_H

#extension GL_EXT_nonuniform_qualifier : require

#include "gpuscene/gpuscene_define.h"
#include "material/material_types.h"

// Callers must define these binding macros before including material/material_access.h:
//   BINDING_GLOBAL_MATERIAL_RECORD
//   BINDING_GLOBAL_MATERIAL_PARAMS
//   BINDING_GLOBAL_MATERIAL_TEXTURE_BINDING
//   BINDING_GLOBAL_MATERIAL_TEXTURES

layout(std430, binding = BINDING_GLOBAL_MATERIAL_RECORD) readonly buffer GlobalMaterialRecordPackBuffer
{
	MaterialRecordStruct GlobalMaterialRecords[];
};

layout(std430, binding = BINDING_GLOBAL_MATERIAL_PARAMS) readonly buffer GlobalPBRMaterialParamPackBuffer
{
	PBRMaterialParamsStruct GlobalPBRMaterialParams[];
};

layout(std430, binding = BINDING_GLOBAL_MATERIAL_TEXTURE_BINDING) readonly buffer GlobalMaterialTextureBindingPackBuffer
{
	MaterialTextureBindingStruct GlobalMaterialTextureBindings[];
};

layout(binding = BINDING_GLOBAL_MATERIAL_TEXTURES) uniform sampler2D GlobalMaterialTextures[];

#define MATERIAL_GLOBAL_ACCESS_ENABLED 1

uint MaterialAccessSlot(MaterialRecordStruct record, uint semantic)
{
	return record.reserved0 == 0u ? semantic : (record.reserved0 >> (4u * semantic)) & 15u;
}

bool MaterialAccessSampleSlot(MaterialRecordStruct record, uint semantic, vec2 uv, MaterialSampleContext sampleContext, out vec4 outValue)
{
	outValue = vec4(0.0);
	uint textureBindingIndex = record.textureBindingIndex;
	uint slot = MaterialAccessSlot(record, semantic);
	if (textureBindingIndex == GPUSCENE_INVALID_ID || slot >= 8u)
	{
		return false;
	}
	uint texIndex = GlobalMaterialTextureBindings[textureBindingIndex].binding[slot];
	if (texIndex == GPUSCENE_INVALID_ID)
	{
		return false;
	}
	if (sampleContext.samplingMode == MATERIAL_SAMPLE_MODE_GRADIENT)
	{
		outValue = textureGrad(GlobalMaterialTextures[nonuniformEXT(texIndex)], uv, sampleContext.uvDx, sampleContext.uvDy);
	}
	else
	{
		outValue = textureLod(GlobalMaterialTextures[nonuniformEXT(texIndex)], uv, sampleContext.explicitLod);
	}
	return true;
}

ivec2 MaterialAccessGetTextureSize(uint materialID, uint slot, int mipLevel)
{
	if (materialID == GPUSCENE_INVALID_ID || slot >= 8u)
	{
		return ivec2(1);
	}
	MaterialRecordStruct record = GlobalMaterialRecords[materialID];
	if (record.textureBindingIndex == GPUSCENE_INVALID_ID)
	{
		return ivec2(1);
	}
	slot = MaterialAccessSlot(record, slot);
	if (slot >= 8u) return ivec2(1);
	uint texIndex = GlobalMaterialTextureBindings[record.textureBindingIndex].binding[slot];
	if (texIndex == GPUSCENE_INVALID_ID)
	{
		return ivec2(1);
	}
	return textureSize(GlobalMaterialTextures[nonuniformEXT(texIndex)], mipLevel);
}

void MaterialAccessLoadParams(MaterialRecordStruct record, out MaterialPBRParameters params)
{
	PBRMaterialParamsStruct raw = GlobalPBRMaterialParams[record.parameterIndex];
	params.baseColorFactor = raw.baseColorFactor;
	params.emissiveFactor = raw.emissiveFactor;
	params.specularFactor = raw.specularFactor;
	params.metallicFactor = raw.metallicFactor;
	params.roughnessFactor = raw.roughnessFactor;
	params.alphaMask = raw.alphaMask;
	params.alphaMaskCutoff = raw.alphaMaskCutoff;
	params.isSpecularGlossiness = (record.materialType == GPUSCENE_MATERIAL_PBR_SPECULAR_GLOSSINESS) ||
		((record.featureFlags & GPUSCENE_MAT_FLAG_SPECULAR_GLOSSINESS) != 0u);
}

void MaterialAccessFetchAll(uint materialID, vec2 uv, MaterialSampleContext sampleContext,
	out MaterialPBRParameters params, out MaterialTextureSamples samples)
{
	MaterialRecordStruct record = GlobalMaterialRecords[materialID];
	MaterialAccessLoadParams(record, params);

	uint flags = record.featureFlags;

	samples.diffuseSample = vec4(0.0);
	samples.normalSample = vec4(0.5, 0.5, 1.0, 1.0);
	samples.metalRoughnessOrSpecGlossSample = vec4(1.0);
	samples.emissiveSample = vec4(0.0);
	samples.aoSample = vec4(1.0);

	samples.hasDiffuse = ((flags & GPUSCENE_MAT_FLAG_HAS_TEX0) != 0u) &&
		MaterialAccessSampleSlot(record, 0u, uv, sampleContext, samples.diffuseSample);
	samples.diffuseAlreadyLinear = (flags & GPUSCENE_MAT_FLAG_TEX0_SRGB) != 0u;

	samples.hasNormal = ((flags & GPUSCENE_MAT_FLAG_HAS_TEX1) != 0u) &&
		MaterialAccessSampleSlot(record, 1u, uv, sampleContext, samples.normalSample);
	if (samples.hasNormal)
		samples.normalSample = MaterialDecodeNormalTexture(samples.normalSample,
			(flags >> GPUSCENE_MAT_NORMAL_ENCODING_SHIFT) & 3u);

	samples.hasMetalRoughnessOrSpecGloss = ((flags & GPUSCENE_MAT_FLAG_HAS_TEX2) != 0u) &&
		MaterialAccessSampleSlot(record, 2u, uv, sampleContext, samples.metalRoughnessOrSpecGlossSample);
	samples.specGlossAlreadyLinear = (flags & GPUSCENE_MAT_FLAG_TEX2_SRGB) != 0u;

	samples.hasEmissive = ((flags & GPUSCENE_MAT_FLAG_HAS_TEX3) != 0u) &&
		MaterialAccessSampleSlot(record, 3u, uv, sampleContext, samples.emissiveSample);
	samples.emissiveAlreadyLinear = (flags & GPUSCENE_MAT_FLAG_TEX3_SRGB) != 0u;

	samples.hasAO = ((flags & GPUSCENE_MAT_FLAG_HAS_TEX4) != 0u) &&
		MaterialAccessSampleSlot(record, 4u, uv, sampleContext, samples.aoSample);
}

void MaterialAccessFetchOpacity(uint materialID, vec2 uv, MaterialSampleContext sampleContext,
	out MaterialPBRParameters params, out MaterialTextureSamples samples)
{
	MaterialRecordStruct record = GlobalMaterialRecords[materialID];
	MaterialAccessLoadParams(record, params);

	uint flags = record.featureFlags;

	samples.diffuseSample = vec4(0.0);
	samples.normalSample = vec4(0.5, 0.5, 1.0, 1.0);
	samples.metalRoughnessOrSpecGlossSample = vec4(1.0);
	samples.emissiveSample = vec4(0.0);
	samples.aoSample = vec4(1.0);

	samples.hasDiffuse = ((flags & GPUSCENE_MAT_FLAG_HAS_TEX0) != 0u) &&
		MaterialAccessSampleSlot(record, 0u, uv, sampleContext, samples.diffuseSample);
	samples.diffuseAlreadyLinear = (flags & GPUSCENE_MAT_FLAG_TEX0_SRGB) != 0u;
	samples.hasNormal = false;
	samples.hasMetalRoughnessOrSpecGloss = false;
	samples.specGlossAlreadyLinear = false;
	samples.hasEmissive = false;
	samples.emissiveAlreadyLinear = false;
	samples.hasAO = false;
}

#endif
