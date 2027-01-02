#pragma once
#include "KMaterialTypes.h"
#include "KBase/Interface/IKAssetLoader.h"

struct KMaterialTextureSlotDesc
{
	std::string name;
	uint8_t slotIndex = 0;
	bool srgb = false;
	KMaterialDefaultTex defaultTex = KMaterialDefaultTex::White;
	KMaterialNormalEncoding normalEncoding = KMaterialNormalEncoding::Auto;

	KMaterialNormalEncoding ResolveNormalEncoding(PixelFormat format, bool normalXYInRA) const
	{
		if (normalEncoding != KMaterialNormalEncoding::Auto) return normalEncoding;
		if (normalXYInRA) return KMaterialNormalEncoding::RA;
		if (format == PF_BC5_SNORM) return KMaterialNormalEncoding::RGSigned;
		if (format == PF_BC5_UNORM || format == PF_R8G8_UNORM) return KMaterialNormalEncoding::RG;
		return KMaterialNormalEncoding::XYZ;
	}
};

struct KMaterialParamFieldDesc
{
	std::string name;
	KMaterialParamType type = KMaterialParamType::Float;
	uint32_t offset = 0;
	uint32_t size = 0;
	uint32_t defaultData[4] = {};
	bool hasRange = false;
	double rangeMin = 0.0f;
	double rangeMax = 1.0f;
};

struct KMaterialShaderStageDesc
{
	KMaterialShaderSrcKind kind = KMaterialShaderSrcKind::None;
	std::string content, fileText;
	uint32_t startLine = 1, startColumn = 1;
};

struct KMaterialDesc
{
	std::string name;
	std::string sourcePath;
	KMaterialDomain domain = KMaterialDomain::Surface;
	KMaterialShadingModel shadingModel = KMaterialShadingModel::Lit;
	KMaterialBlendMode blend = KMaterialBlendMode::Opaque;
	bool twoSided = false;
	bool castShadow = true;

	std::vector<std::string> imports;
	std::vector<KMaterialTextureSlotDesc> textures;
	std::vector<KMaterialParamFieldDesc> params;
	uint32_t flagsOffset = 0, paramBlockSize = 0;

	KMaterialShaderStageDesc vertexStage;
	KMaterialShaderStageDesc mainStage;
	KMaterialShaderStageDesc customVS;
	KMaterialShaderStageDesc customFS;

	uint64_t sourceHash = 0, templateContentHash = 0;
};

struct KMaterialTextureOverride
{
	std::string slotName;
	std::string path;
	KMeshTextureSampler sampler;
	uint32_t virtualTileNum = 0;
	const KCodecResult* embeddedCodec = nullptr;
};

struct KMaterialInstanceDesc
{
	std::string name;
	std::string sourcePath;
	std::string parentTemplatePath;
	KMaterialDesc resolvedTemplate;
	std::vector<KMaterialTextureOverride> textureOverrides;
	std::vector<uint8_t> initialParamBytes;
	bool isShadowCacheable = false;
};

struct KMaterialCompileArtifact
{
	std::string code, vertexCode;
	std::vector<std::pair<std::string, std::string>> includeSources;
	std::vector<std::string> dependencies;
	uint64_t contentHash = 0;
};
