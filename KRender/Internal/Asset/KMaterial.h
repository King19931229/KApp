#pragma once
#include "Interface/IKMaterial.h"
#include "Material/KMaterialTemplate.h"

class KMaterial : public IKMaterial
{
protected:
	std::string m_Path;
	std::function<std::string()> m_MaterialGeneratedCodeReader;
	MaterialShadingMode m_ShadingMode;
	IKMaterialTextureBindingPtr m_TextureBinding;
	KShaderInformation::Constant m_ConstantInfo;
	bool m_DoubleSide;
	bool m_ImportedPBR = false;
	bool m_SpecGloss = false;

	std::shared_ptr<KMaterialTemplate> m_Template;
	std::shared_ptr<KMaterialParameterBlock> m_Block;
	uint64_t m_PipelineRevision = 1, m_TextureRevision = 1, m_ParamRevision = 1;
	std::vector<KMaterialTextureOverride> m_Overrides;

	bool ApplyInstance(const KMaterialInstanceDesc& instance, bool reload, bool async);
	bool LoadMaterial(const std::string& path, bool reload, bool async);

	static KTextureBinding ConvertToTextureBinding(const IKMaterialTextureBinding* mtlTextureBinding);

	enum DepthPeelingMode
	{
		NONE,
		ABUFFER,
		DEFAULT
	};

	struct PipelineCreateContext
	{
		KPipelineBindingMode bindingMode = KPipelineBindingMode::DescriptorSets;
		bool depthBiasEnable = false;
		DepthPeelingMode depthPeeling = DepthPeelingMode::NONE;
		FrontFace frontFace = FF_COUNTER_CLOCKWISE;
	};

	IKPipelinePtr CreatePipelineInternal(const PipelineCreateContext& context, const VertexFormat* formats, uint32_t count, IKShaderPtr vertexShader, IKShaderPtr fragmentShader);

	IKPipelinePtr CreatePipelineImpl(KShaderMap& shaderMap, const PipelineCreateContext& context, const VertexFormat* formats, uint32_t count);
	IKPipelinePtr CreateInstancePipelineImpl(KShaderMap& shaderMap, const PipelineCreateContext& context, const VertexFormat* formats, uint32_t count);
public:
	KMaterial();
	~KMaterial();

	virtual IKShaderPtr GetVSShader(const VertexFormat* formats, uint32_t count);
	virtual IKShaderPtr GetVSInstanceShader(const VertexFormat* formats, uint32_t count);
	virtual IKShaderPtr GetVSGPUSceneShader(const VertexFormat* formats, uint32_t count);
	IKShaderPtr GetVSGPUSceneCSMShader(const VertexFormat* formats, uint32_t count, bool staticCSM) override;
	IKShaderPtr GetFSGPUSceneCSMShader(const VertexFormat* formats, uint32_t count, bool staticCSM) override;
	virtual IKShaderPtr GetVSVirtualFeedbackShader(const VertexFormat* formats, uint32_t count);
	virtual IKShaderPtr GetVSInstanceVirtualFeedbackShader(const VertexFormat* formats, uint32_t count);

	virtual IKShaderPtr GetFSShader(const VertexFormat* formats, uint32_t count);
	virtual IKShaderPtr GetFSGPUSceneShader(const VertexFormat* formats, uint32_t count);	
	virtual IKShaderPtr GetFSVirtualFeedbackShader(const VertexFormat* formats, uint32_t count);

	virtual bool IsShaderLoaded(const VertexFormat* formats, uint32_t count);

	virtual const IKMaterialParameterPtr GetParameter();

	virtual const IKMaterialTextureBindingPtr GetTextureBinding();

	virtual const KShaderInformation::Constant* GetShadingInfo();

	virtual const KShaderInformation* GetVSInformation();
	virtual const KShaderInformation* GetFSInformation();

	virtual MaterialShadingMode GetShadingMode() const { return m_ShadingMode; }
	void SetShadingMode(MaterialShadingMode mode) override;

	virtual IKPipelinePtr CreatePipeline(const VertexFormat* formats, uint32_t count);
	virtual IKPipelinePtr CreateInstancePipeline(const VertexFormat* formats, uint32_t count);

	virtual IKPipelinePtr CreateCSMPipeline(const VertexFormat* formats, uint32_t count, bool staticCSM);
	virtual IKPipelinePtr CreateCSMInstancePipeline(const VertexFormat* formats, uint32_t count, bool staticCSM);

	virtual IKPipelinePtr CreatePrePassPipeline(const VertexFormat* formats, uint32_t count);
	virtual IKPipelinePtr CreatePrePassInstancePipeline(const VertexFormat* formats, uint32_t count);

	virtual IKPipelinePtr CreateDepthPeelingPipeline(const VertexFormat* formats, uint32_t count);
	virtual IKPipelinePtr CreateDepthPeelingInstancePipeline(const VertexFormat* formats, uint32_t count);

	virtual IKPipelinePtr CreateABufferDepthPeelingPipeline(const VertexFormat* formats, uint32_t count);
	virtual IKPipelinePtr CreateABufferDepthPeelingInstancePipeline(const VertexFormat* formats, uint32_t count);

	virtual bool InitFromFile(const std::string& path, bool async);
	virtual bool InitFromImportAssetMaterial(const KMeshRawData::Material& input, bool async);
	virtual bool UnInit();

	const std::string& GetVertexCode() const override { return m_Template->artifact.vertexCode; }
	virtual std::function<std::string()> GetMaterialGeneratedCodeReader() const { return m_MaterialGeneratedCodeReader; }
	virtual const std::string& GetPath() const { return m_Path; }

	virtual bool SaveAsFile(const std::string& path);

	virtual bool IsDoubleSide() const { return m_DoubleSide; }
	void SetDoubleSide(bool doubleSide) override;

	const KMaterialDesc* GetDesc() const override { return m_Block ? &m_Template->desc : nullptr; }
	uint64_t GetParamRevision() const override { return m_ParamRevision + (m_Block ? m_Block->Revision() : 0); }
	uint64_t GetTextureRevision() const override { return m_TextureRevision + m_TextureBinding->GetRevision(); }
	uint64_t GetPipelineRevision() const override { return m_PipelineRevision + m_TextureBinding->GetVirtualRevision(); }
	bool CopyParameterBlock(void* dst, size_t capacity) const override;

	virtual bool Reload();
	void FillStandardPBRView(KMaterialStandardPBRView& view) override;
	bool IsShadowCacheable() const override { return m_ImportedPBR; }
};