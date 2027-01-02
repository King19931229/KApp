#ifndef MATERIAL_EVALUATE_H
#define MATERIAL_EVALUATE_H

#include "material/material_types.h"

// Stage-agnostic PBR opacity evaluation (used by raster discard and future RT masked alpha test).
float EvaluatePBRMaterialOpacityCore(MaterialPBRParameters params, MaterialTextureSamples samples)
{
	if (samples.hasDiffuse)
	{
		return samples.diffuseSample.a * params.baseColorFactor.a;
	}
	return params.baseColorFactor.a;
}

// Stage-agnostic PBR surface evaluation shared by Raster Base Pass and Compute RT Hit Shading.
// Does not use fragment-only instructions (dFdx/dFdy, discard, gl_FrontFacing).
MaterialSurface EvaluatePBRMaterialCore(
	MaterialEvalInput inputData,
	MaterialPBRParameters params,
	MaterialTextureSamples samples,
	bool forceMirror)
{
	MaterialSurface surface;

	if (samples.hasDiffuse)
	{
		vec4 diffuse = MaterialSRGBToLinear(samples.diffuseSample, samples.diffuseAlreadyLinear);
		surface.baseColor = diffuse.rgb * params.baseColorFactor.rgb;
		surface.opacity = diffuse.a * params.baseColorFactor.a;
	}
	else
	{
		surface.baseColor = params.baseColorFactor.rgb;
		surface.opacity = params.baseColorFactor.a;
	}

	float normalLength = 1.0;
	if (inputData.hasTangentBasis && samples.hasNormal)
	{
		vec3 normalmap = 2.0 * samples.normalSample.rgb - vec3(1.0);
		normalLength = clamp(length(normalmap), 0.0, 1.0);
		vec3 mapped = inputData.tangent * normalmap.r +
			inputData.bitangent * normalmap.g +
			inputData.shadingNormal * normalmap.b;
		float mappedLenSq = dot(mapped, mapped);
		surface.normal = mappedLenSq > 1e-12 ? mapped * inversesqrt(mappedLenSq) : inputData.shadingNormal;
	}
	else
	{
		surface.normal = inputData.shadingNormal;
	}
	surface.normal *= inputData.frontFacing ? 1.0 : -1.0;

	if (params.isSpecularGlossiness)
	{
		vec3 specular = vec3(1.0);
		if (samples.hasMetalRoughnessOrSpecGloss)
		{
			surface.roughness = 1.0 - samples.metalRoughnessOrSpecGlossSample.a * (1.0 - params.roughnessFactor);
			specular = MaterialSRGBToLinear(samples.metalRoughnessOrSpecGlossSample, samples.specGlossAlreadyLinear).rgb;
		}
		else
		{
			surface.roughness = params.roughnessFactor;
		}

		specular *= params.specularFactor.rgb;
		float maxSpecular = max(max(specular.r, specular.g), specular.b);

		float metallic = MaterialConvertMetallic(surface.baseColor, specular, maxSpecular);
		vec3 baseColorDiffusePart = surface.baseColor * ((1.0 - maxSpecular) / (1.0 - MATERIAL_MIN_REFLECTANCE) / max(1.0 - metallic, MATERIAL_EPSILON));
		vec3 baseColorSpecularPart = (specular - vec3(MATERIAL_MIN_REFLECTANCE) * (1.0 - metallic)) / max(metallic, MATERIAL_EPSILON);

		surface.baseColor = mix(baseColorDiffusePart, baseColorSpecularPart, metallic * metallic);
		surface.metallic = metallic;
	}
	else
	{
		surface.roughness = params.roughnessFactor;
		surface.metallic = params.metallicFactor;
		if (samples.hasMetalRoughnessOrSpecGloss)
		{
			// Roughness is stored in the 'g' channel, metallic is stored in the 'b' channel.
			surface.metallic *= samples.metalRoughnessOrSpecGlossSample.b;
			surface.roughness *= samples.metalRoughnessOrSpecGlossSample.g;
		}
		else
		{
			surface.metallic = clamp(surface.metallic, 0.0, 1.0);
		}
	}

	surface.roughness = clamp(surface.roughness, MATERIAL_MIN_ROUGHNESS, 1.0);

	// Online Toksvig specular AA from mip-filtered normal map shortening (0.01 deadzone avoids 8-bit UNORM quantization).
	if (normalLength < 0.99)
	{
		float normalLoss = 0.99 - normalLength;
		float toksvigAlpha2 = min(normalLoss / max(normalLength, 1e-4), 0.18);
		float alpha = surface.roughness * surface.roughness;
		float filteredAlpha2 = clamp(alpha * alpha + toksvigAlpha2, 0.0, 1.0);
		surface.roughness = clamp(sqrt(sqrt(filteredAlpha2)), MATERIAL_MIN_ROUGHNESS, 1.0);
	}

	if (samples.hasEmissive)
	{
		surface.emissive = MaterialSRGBToLinear(samples.emissiveSample, samples.emissiveAlreadyLinear).rgb * params.emissiveFactor.rgb;
	}
	else
	{
		surface.emissive = params.emissiveFactor.rgb;
	}

	surface.ao = samples.hasAO ? samples.aoSample.r : 1.0;

	if (forceMirror)
	{
		surface.baseColor = vec3(1.0);
		surface.metallic = 1.0;
		surface.roughness = 0.0;
	}

	return surface;
}

MaterialSurface EvaluatePBRMaterialCore(
	MaterialEvalInput inputData,
	MaterialPBRParameters params,
	MaterialTextureSamples samples)
{
	return EvaluatePBRMaterialCore(inputData, params, samples, false);
}

#ifdef MATERIAL_GLOBAL_ACCESS_ENABLED

MaterialSurface EvaluateMaterial(MaterialEvalInput inputData, MaterialSampleContext sampleContext, bool forceMirror)
{
	MaterialPBRParameters params;
	MaterialTextureSamples samples;
	MaterialAccessFetchAll(inputData.materialID, inputData.uv, sampleContext, params, samples);
	return EvaluatePBRMaterialCore(inputData, params, samples, forceMirror);
}

MaterialSurface EvaluateMaterial(MaterialEvalInput inputData, MaterialSampleContext sampleContext)
{
	return EvaluateMaterial(inputData, sampleContext, false);
}

float EvaluateMaterialOpacity(uint materialID, vec2 uv, MaterialSampleContext sampleContext, out bool alphaMasked, out float alphaCutoff)
{
	MaterialPBRParameters params;
	MaterialTextureSamples samples;
	MaterialAccessFetchOpacity(materialID, uv, sampleContext, params, samples);
	alphaMasked = params.alphaMask > 0.0;
	alphaCutoff = params.alphaMaskCutoff;
	return EvaluatePBRMaterialOpacityCore(params, samples);
}

#endif

#endif
