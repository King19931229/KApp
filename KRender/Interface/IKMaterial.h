#pragma once
#include "KRender/Interface/IKShader.h"
#include "KRender/Interface/IKTexture.h"
#include "KRender/Interface/IKSampler.h"
#include "KRender/Interface/IKPipeline.h"
#include "KBase/Interface/IKAssetLoader.h"
#include "KBase/Publish/Material/KMaterialDesc.h"
#include <cstdint>
#include <functional>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

enum class MaterialValueType
{
	BOOL,
	INT,
	FLOAT,
	UNKNOWN
};

constexpr uint32_t MAX_MATERIAL_TEXTURE_BINDING = 16;
constexpr uint32_t MAX_VIRTUAL_PHYSICAL_TEXTURE_BINDING = 4;
constexpr uint32_t MAX_USER_TEXTURE_BINDING = MAX_MATERIAL_TEXTURE_BINDING + MAX_VIRTUAL_PHYSICAL_TEXTURE_BINDING;

struct IKMaterialValue;
typedef std::shared_ptr<IKMaterialValue> IKMaterialValuePtr;

struct IKMaterialValue
{
protected:
	std::function<void(const IKMaterialValue&)> m_OnWrite;
public:
	void OnWrite(std::function<void(const IKMaterialValue&)> callback) { m_OnWrite = std::move(callback); }
	virtual ~IKMaterialValue() {}
	virtual const std::string& GetName() const = 0;
	virtual MaterialValueType GetType() const = 0;
	virtual uint8_t GetVecSize() const = 0;
	virtual const void* GetData() const = 0;
	virtual void SetData(const void* data) = 0;

	// Keep native bool for editor/XML callers. Uniform and storage blocks use 32-bit lanes.
	bool WriteShaderData(void* destination, size_t size) const
	{
		if (!destination || !GetData() || size != sizeof(uint32_t) * GetVecSize()) return false;
		if (GetType() == MaterialValueType::BOOL)
		{
			if (GetVecSize() != 1) return false;
			const uint32_t bits = *static_cast<const bool*>(GetData()) ? 1u : 0u;
			std::memcpy(destination, &bits, sizeof(bits));
			return true;
		}
		if (GetType() != MaterialValueType::FLOAT && GetType() != MaterialValueType::INT) return false;
		std::memcpy(destination, GetData(), size);
		return true;
	}
};

struct IKMaterialParameter;
typedef std::shared_ptr<IKMaterialParameter> IKMaterialParameterPtr;

struct IKMaterialParameter
{
	virtual ~IKMaterialParameter() {}
	virtual bool HasValue(const std::string& name) const = 0;
	virtual IKMaterialValuePtr GetValue(const std::string& name) const = 0;
	virtual const std::vector<IKMaterialValuePtr>& GetAllValues() const = 0;
	virtual bool CreateValue(const std::string& name, MaterialValueType type, uint8_t vecSize, const void* initData = nullptr) = 0;
	virtual bool SetValue(const std::string& name, MaterialValueType type, uint8_t vecSize, const void* data) = 0;
	virtual bool RemoveValue(const std::string& name) = 0;
	virtual bool RemoveAllValues() = 0;

	virtual bool Duplicate(IKMaterialParameterPtr& parameter) = 0;
	virtual bool Paste(const IKMaterialParameterPtr& parameter) = 0;
};

struct IKMaterialTextureBinding;
typedef std::shared_ptr<IKMaterialTextureBinding> IKMaterialTextureBindingPtr;

struct IKMaterialTextureBinding
{
	virtual ~IKMaterialTextureBinding() {}
	virtual uint64_t GetRevision() const = 0;
	virtual uint64_t GetVirtualRevision() const = 0;
	virtual uint8_t GetVirtualTextureMask() const = 0;

	static uint8_t GetNumSlot() { return MAX_MATERIAL_TEXTURE_BINDING;	}

	virtual bool SetTextureVirtual(uint8_t slot, const std::string& path, uint32_t tileNum, const KMeshTextureSampler& sampler) = 0;
	virtual bool SetTexture(uint8_t slot, const std::string& path, const KMeshTextureSampler& sampler) = 0;
	virtual bool SetTexture(uint8_t slot, const std::string& name, const KCodecResult& result, const KMeshTextureSampler& sampler) = 0;
	virtual bool SetErrorTexture(uint8_t slot) = 0;
	virtual bool UnsetTextrue(uint8_t slot) = 0;

	virtual IKTexturePtr GetTexture(uint8_t slot) const = 0;
	virtual IKSamplerPtr GetSampler(uint8_t slot) const = 0;
	virtual bool GetTextureForBinding(uint8_t slot, IKTexturePtr& texture, IKSamplerPtr& sampler) const = 0;
	virtual bool GetIsVirtualTexture(uint8_t slot) const = 0;
	virtual void* GetVirtualTextureSoul(uint8_t slot) const = 0;

	virtual bool Duplicate(IKMaterialTextureBindingPtr& parameter) = 0;
	virtual bool Paste(const IKMaterialTextureBindingPtr& parameter) = 0;

	// 失败的普通纹理可以使用错误纹理，仍在加载的纹理需要推迟绑定。
	virtual bool IsResourceReady() const = 0;

	virtual bool Clear() = 0;
};

enum MaterialShadingMode
{
	MSM_OPAQUE,
	MSM_TRANSRPANT
};

struct KMaterialTextureSlots
{
	uint8_t diffuse = MTS_DIFFUSE;
	uint8_t normal = MTS_NORMAL;
	uint8_t metalRoughnessOrSpecGloss = MTS_METAL_ROUGHNESS;
	uint8_t emissive = MTS_EMISSIVE;
	uint8_t ao = MTS_AMBIENT_OCCLUSION;
};

struct KMaterialStandardPBRView
{
	glm::vec4 baseColorFactor = glm::vec4(1.0f);
	glm::vec4 diffuseFactor = glm::vec4(1.0f);
	glm::vec4 specularFactor = glm::vec4(1.0f);
	glm::vec4 emissiveFactor = glm::vec4(0.0f);
	float metallicFactor = 0.0f;
	float roughnessFactor = 1.0f;
	float alphaMask = 0.0f;
	float alphaMaskCutoff = 0.5f;
	bool isSpecGloss = false;
	bool isDoubleSided = false;
	bool isAlphaBlend = false;
	KMaterialTextureSlots textureSlots;
	KMaterialNormalEncoding normalEncoding = KMaterialNormalEncoding::XYZ;

	const glm::vec4& ColorFactor() const { return isSpecGloss ? diffuseFactor : baseColorFactor; }
	bool IsAlphaMasked() const { return !isAlphaBlend && alphaMask > 0.0f; }
};

struct IKMaterial;
typedef std::shared_ptr<IKMaterial> IKMaterialPtr;

struct IKMaterial
{
	virtual ~IKMaterial() {}

	virtual IKShaderPtr GetVSShader(const VertexFormat* formats, uint32_t count) = 0;
	virtual IKShaderPtr GetVSInstanceShader(const VertexFormat* formats, uint32_t count) = 0;
	virtual IKShaderPtr GetVSGPUSceneShader(const VertexFormat* formats, uint32_t count) = 0;
	virtual IKShaderPtr GetFSShader(const VertexFormat* formats, uint32_t count) = 0;
	virtual IKShaderPtr GetFSGPUSceneShader(const VertexFormat* formats, uint32_t count) = 0;
	virtual IKShaderPtr GetVSGPUSceneCSMShader(const VertexFormat* formats, uint32_t count, bool staticCSM) = 0;
	virtual IKShaderPtr GetFSGPUSceneCSMShader(const VertexFormat* formats, uint32_t count, bool staticCSM) = 0;

	virtual IKShaderPtr GetVSVirtualFeedbackShader(const VertexFormat* formats, uint32_t count) = 0;
	virtual IKShaderPtr GetVSInstanceVirtualFeedbackShader(const VertexFormat* formats, uint32_t count) = 0;
	virtual IKShaderPtr GetFSVirtualFeedbackShader(const VertexFormat* formats, uint32_t count) = 0;

	virtual bool IsShaderLoaded(const VertexFormat* formats, uint32_t count) = 0;

	virtual const IKMaterialParameterPtr GetParameter() = 0;
	virtual const IKMaterialTextureBindingPtr GetTextureBinding() = 0;
	virtual const KShaderInformation::Constant* GetShadingInfo() = 0;

	// The generated sources are immutable and can be shared by GPUScene grouping keys.
	virtual std::shared_ptr<const KMaterialCompileArtifact> GetShaderArtifact() const = 0;
	virtual bool PrewarmMeshShaders(const VertexFormat* formats, uint32_t count) = 0;

	virtual MaterialShadingMode GetShadingMode() const = 0;
	virtual void SetShadingMode(MaterialShadingMode mode) = 0;

	virtual IKPipelinePtr CreatePipeline(const VertexFormat* formats, uint32_t count) = 0;
	virtual IKPipelinePtr CreateInstancePipeline(const VertexFormat* formats, uint32_t coun) = 0;

	virtual IKPipelinePtr CreateCSMPipeline(const VertexFormat* formats, uint32_t count, bool staticCSM) = 0;
	virtual IKPipelinePtr CreateCSMInstancePipeline(const VertexFormat* formats, uint32_t count, bool staticCSM) = 0;

	virtual IKPipelinePtr CreateDepthPeelingPipeline(const VertexFormat* formats, uint32_t count) = 0;
	virtual IKPipelinePtr CreateDepthPeelingInstancePipeline(const VertexFormat* formats, uint32_t count) = 0;

	virtual IKPipelinePtr CreateABufferDepthPeelingPipeline(const VertexFormat* formats, uint32_t count) = 0;
	virtual IKPipelinePtr CreateABufferDepthPeelingInstancePipeline(const VertexFormat* formats, uint32_t count) = 0;

	virtual bool InitFromFile(const std::string& path, bool async) = 0;
	virtual bool InitFromImportAssetMaterial(const KMeshRawData::Material& input, bool async) = 0;
	virtual bool UnInit() = 0;

	virtual const std::string& GetVertexCode() const = 0;
	virtual std::function<std::string()> GetMaterialGeneratedCodeReader() const = 0;

	virtual const std::string& GetPath() const = 0;
	virtual bool SaveAsFile(const std::string& path) = 0;

	virtual bool IsDoubleSide() const = 0;
	virtual void SetDoubleSide(bool doubleSide) = 0;

	virtual const KMaterialDesc* GetDesc() const = 0;
	virtual uint64_t GetParamRevision() const = 0;
	virtual uint64_t GetTextureRevision() const = 0;
	virtual uint64_t GetPipelineRevision() const = 0;
	virtual bool CopyParameterBlock(void* dst, size_t capacity) const = 0;
	virtual bool Reload() = 0;
	virtual void FillStandardPBRView(KMaterialStandardPBRView& view) = 0;
	virtual bool IsShadowCacheable() const = 0;
};

typedef KReferenceHolder<IKMaterialPtr> KMaterialRef;