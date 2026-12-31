#pragma once
#include "Internal/KPipelineBase.h"
#include "Internal/KRenderGlobal.h"
#include "KVulkanConfig.h"
#include "KVulkanDescriptorManager.h"
#include <unordered_map>
#ifdef VK_EXT_descriptor_buffer
#include <atomic>
#include <mutex>
#endif

class KVulkanPipelineLayout;
class KVulkanUniformBuffer;
class KVulkanRenderTarget;
class KVulkanPipeline;

class KVulkanPipelineHandle : public IKPipelineHandle
{
protected:
	VkPipeline m_GraphicsPipeline;
	VkPipelineLayout m_LayoutHandle = VK_NULL_HANDLE;
	VkDeviceSize m_DescriptorStride = 0;

	// 顶点装配信息
	std::vector<VkVertexInputBindingDescription> m_BindingDescriptions;
	std::vector<VkVertexInputAttributeDescription> m_AttributeDescriptions;
	PrimitiveTopology m_PrimitiveTopology;

	// Alpha混合信息
	VkColorComponentFlags m_ColorWriteMask;

	VkBlendFactor m_ColorSrcBlendFactor;
	VkBlendFactor m_ColorDstBlendFactor;
	VkBlendOp m_ColorBlendOp;

	VkBlendFactor m_AlphaSrcBlendFactor;
	VkBlendFactor m_AlphaDstBlendFactor;
	VkBlendOp m_AlphaBlendOp;

	VkBool32 m_BlendEnable;

	// 光栅化信息
	VkPolygonMode m_PolygonMode;
	VkCullModeFlagBits m_CullMode;
	VkFrontFace m_FrontFace;

	// 深度信息
	VkBool32 m_DepthWrite;
	VkBool32 m_DepthTest;
	VkCompareOp m_DepthCompareOp;

	VkBool32 m_DepthBiasEnable;

	// 模板信息
	VkStencilOp m_StencilFailOp;
	VkStencilOp m_StencilDepthFailOp;
	VkStencilOp m_StencilPassOp;
	VkCompareOp m_StencilCompareOp;
	uint32_t m_StencilRef;
	VkBool32 m_StencilEnable;

	std::string m_Name;

	bool InitializeVulkanTerminology(const KPipelineState& state, const KPipelineBinding& binding);
public:
	KVulkanPipelineHandle();
	virtual~KVulkanPipelineHandle();

	virtual bool Init(IKPipelineLayout* layout, IKRenderPass* renderPass, const KPipelineState& state, const KPipelineBinding& binding);
	virtual bool UnInit(bool resourcesComplete = false);
	virtual bool SetDebugName(const char* name);

	VkPipelineLayout GetLayoutHandle() const { return m_LayoutHandle; }
	VkDeviceSize GetDescriptorBufferStride() const { return m_DescriptorStride; }
	inline VkPipeline GetVkPipeline() { return m_GraphicsPipeline; }
	inline PrimitiveTopology GetPrimitiveTopology() const { return m_PrimitiveTopology; }
};

class KVulkanPipeline : public KPipelineBase
{
	friend class KVulkanPipelineHandle;
	friend class KVulkanGraphicsDescriptorWriter;
protected:
#ifdef VK_EXT_descriptor_buffer
	struct DescriptorTemplate
	{
		struct CachedImage
		{
			VkDescriptorImageInfo descriptor{};
			uint32_t imageId = 0;
			uint32_t samplerRevision = 0;
		};

		struct Sampler
		{
			uint32_t binding;
			uint32_t count;
			VkDeviceSize offset;
			std::vector<CachedImage> images;
		};

		struct Uniform
		{
			KVulkanUniformBuffer* buffer;
			VkDeviceSize offset;
		};

		std::vector<uint8_t> bytes;
		std::vector<Uniform> uniforms;
		std::vector<Sampler> samplers;
	};

	DescriptorTemplate m_DescriptorTemplate;
	std::atomic<uint64_t> m_DescriptorTemplateFrame{ UINT64_MAX };
	std::mutex m_DescriptorTemplateLock;

	const DescriptorTemplate* GetDescriptorTemplate(uint64_t frame);
	void InvalidateDescriptorBindings() override;
#endif

	static constexpr uint32_t MAX_THREAD_SUPPORT = 512;
	KVulkanDescriptorTicket* m_DescriptorTicket;

	bool DestroyDevice() override;
	bool CreateLayout(KPipelineBindingMode mode, KPipelineLayoutRef& layout) override;
public:
	explicit KVulkanPipeline(bool allowDescriptorBuffer = false);
	virtual ~KVulkanPipeline();

	virtual bool Init();
	virtual bool UnInit(bool resourcesComplete = false);
	virtual bool Reload(bool reloadShader);

	virtual bool SetDebugName(const char* name);

#ifdef VK_EXT_descriptor_buffer
	bool WriteDescriptorBuffer(const KRenderCommand& command, uint64_t frame, uint8_t* destination);
#endif

	VkDescriptorSet AllocDescriptorSet(uint32_t threadIndex, VkCommandPool commandPool,
		const KDynamicConstantBufferUsage** ppConstantUsage, uint32_t dynamicBufferUsageCount,
		const KStorageBufferUsage** ppStorageUsage, uint32_t storageBufferUsageCount);
};
