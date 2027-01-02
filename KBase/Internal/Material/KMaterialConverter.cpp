#include "KMaterialParser.h"
#include <cstring>

namespace KMaterialLang
{
	bool ConvertFromMeshRawMaterial(const KMeshRawData::Material& mesh, const Sources& sources,
		KMaterialInstanceDesc& result, Diagnostics& diagnostics, KMaterialInstanceDesc* prototype)
	{
		const bool mr = mesh.metalWorkFlow;
		const std::string path = mr ? "Materials/Templates/PBRMetalRough.kmat" : "Materials/Templates/PBRSpecGloss.kmat";
		Context ctx{ path, diagnostics };
		if (prototype && prototype->sourcePath == path) result = *prototype;
		else
		{
			std::string text;
			if (!sources.resource || !sources.resource(path, text))
			{
				ctx.Error({}, "E_PARENT", "Cannot read built-in PBR template");
				return false;
			}
			if (!Parse(path, text, sources, result, diagnostics)) return false;
			if (prototype) *prototype = result;
		}
		auto& desc = result.resolvedTemplate;
		if (!result.parentTemplatePath.empty() || desc.textures.size() != MTS_COUNT)
		{
			ctx.Error({}, "E_PBR_SCHEMA", "Expected a five-slot PBR template");
			return false;
		}
		result.parentTemplatePath = path;
		result.sourcePath.clear();
		result.isShadowCacheable = true;
		desc.blend = mesh.alphaMode == MAM_MASK ? KMaterialBlendMode::Masked :
			mesh.alphaMode == MAM_BLEND ? KMaterialBlendMode::Translucent : KMaterialBlendMode::Opaque;
		desc.twoSided = mesh.doubleSided;
		ApplyPipelineHash(desc);

		const char* names[] = { mr ? "base_color" : "diffuse", "normal", mr ? "metal_roughness" : "spec_gloss", "emissive", "ao" };
		for (int i = 0; i < MTS_COUNT; ++i)
		{
			if (desc.textures[i].name != names[i])
			{
				ctx.Error({}, "E_PBR_SCHEMA", std::string("Expected PBR slot ") + names[i]);
				return false;
			}
			const auto* codec = mesh.codecs[i].pData ? &mesh.codecs[i] : nullptr;
			if (!codec && mesh.urls[i].empty()) continue;
			result.textureOverrides.push_back({ names[i], mesh.urls[i], mesh.samplers[i], mesh.virtualTileNums[i], codec });
		}
		UpdateTextureFlags(result);
		size_t before = diagnostics.size();
		auto set = [&](const std::string& name, const auto& value)
		{
			for (const auto& field : desc.params)
			{
				if (field.name == name && field.size == sizeof(value) &&
					field.type == (sizeof(value) == 4 ? KMaterialParamType::Float : KMaterialParamType::Vec4))
				{
					std::memcpy(result.initialParamBytes.data() + field.offset, &value, field.size);
					return;
				}
			}
			ctx.Error({}, "E_PBR_SCHEMA", "Missing or incompatible PBR field " + name);
		};
		set("baseColorFactor", mesh.baseColorFactor);
		set("emissiveFactor", mesh.emissiveFactor);
		set("metallicFactor", mesh.metallicFactor);
		set("roughnessFactor", mesh.roughnessFactor);
		set("alphaMask", mesh.alphaMask);
		set("alphaMaskCutoff", mesh.alphaMaskCutoff);
		if (!mr)
		{
			set("diffuseFactor", mesh.extension.diffuseFactor);
			set("specularFactor", mesh.extension.specularFactor);
		}
		return diagnostics.size() == before;
	}
}
