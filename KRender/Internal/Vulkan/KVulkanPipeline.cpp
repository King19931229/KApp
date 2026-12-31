#include "KVulkanPipeline.h"
#include "KVulkanRenderDevice.h"
#include "KBase/Publish/KInteger.h"
#include "KVulkanPipelineLayout.h"
#include "KVulkanHeapAllocator.h"
#include "KVulkanTexture.h"
#include "KVulkanSampler.h"
#include "KVulkanHelper.h"
#include "KVulkanShader.h"
#include "KVulkanRenderTarget.h"
#include "KVulkanRenderPass.h"
#include "KVulkanFrameBuffer.h"
#include "KVulkanGlobal.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Publish/KSectionEnterAssertGuard.h"
#include "KBase/Interface/IKLog.h"
#include <cstring>

KVulkanPipeline::KVulkanPipeline(bool allowDescriptorBuffer)
	: m_DescriptorTicket(nullptr)
{
	m_AllowDescriptorBuffer = allowDescriptorBuffer;
}

KVulkanPipeline::~KVulkanPipeline()
{
}

bool KVulkanPipeline::DestroyDevice()
{
#ifdef VK_EXT_descriptor_buffer
	m_DescriptorTemplate = {};
	m_DescriptorTemplateFrame.store(UINT64_MAX, std::memory_order_relaxed);
#endif
	KPipelineBase::DestroyDevice();

	if (m_DescriptorTicket)
	{
		static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorManager().Destroy(m_DescriptorTicket);
		m_DescriptorTicket = nullptr;
	}

	return true;
}

bool KVulkanPipeline::CreateLayout(KPipelineBindingMode mode, KPipelineLayoutRef& layout)
{
	if (!KPipelineBase::CreateLayout(mode, layout)) return false;
	if (mode == KPipelineBindingMode::DescriptorBuffer) return true;

	const auto* vkLayout = static_cast<const KVulkanPipelineLayout*>(layout.Get().get());
	auto& manager = static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorManager();
	m_DescriptorTicket = manager.Create(vkLayout->GetDescriptorSetLayout(),
		vkLayout->GetDescriptorSetLayoutBinding(), MAX_THREAD_SUPPORT, 512, true);
	if (!m_DescriptorTicket)
	{
		layout.Release();
		return false;
	}
	if (!m_Name.empty()) manager.SetDebugName(m_DescriptorTicket, m_Name.c_str());
	return true;
}

#ifdef VK_EXT_descriptor_buffer
void KVulkanPipeline::InvalidateDescriptorBindings()
{
	m_DescriptorTemplateFrame.store(UINT64_MAX, std::memory_order_relaxed);
	m_DescriptorTemplate.bytes.clear();
}

const KVulkanPipeline::DescriptorTemplate* KVulkanPipeline::GetDescriptorTemplate(uint64_t frame)
{
	// The render loop drains RHI recording jobs before advancing to the next frame.
	if (m_DescriptorTemplateFrame.load(std::memory_order_acquire) == frame)
	{
		return &m_DescriptorTemplate;
	}

	std::lock_guard<std::mutex> lock(m_DescriptorTemplateLock);
	if (m_DescriptorTemplateFrame.load(std::memory_order_relaxed) == frame)
	{
		return &m_DescriptorTemplate;
	}

	const auto* layout = static_cast<const KVulkanPipelineLayout*>(m_BufferLayout.Get().get());
	const auto& bindings = layout->GetDescriptorSetLayoutBinding();
	const auto& offsets = layout->GetDescriptorBufferOffsets();
	if (m_DescriptorTemplate.bytes.empty())
	{
		m_DescriptorTemplate.bytes.resize(static_cast<size_t>(layout->GetDescriptorBufferStride()));
		m_DescriptorTemplate.uniforms.clear();
		m_DescriptorTemplate.samplers.clear();
		for (size_t i = 0; i < bindings.size(); ++i)
		{
			const auto& binding = bindings[i];
			if (binding.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
			{
				auto uniform = m_Uniforms.find(binding.binding);
				// Reflection includes unused public.h declarations from unoptimized SPIR-V.
				if (uniform == m_Uniforms.end()) continue;
				m_DescriptorTemplate.uniforms.push_back({
					static_cast<KVulkanUniformBuffer*>(uniform->second.buffer.get()), offsets[i]
				});
			}
			else if (binding.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
			{
				if (!m_Samplers.count(binding.binding)) continue;
				m_DescriptorTemplate.samplers.push_back({
					binding.binding, binding.descriptorCount, offsets[i], std::vector<DescriptorTemplate::CachedImage>(binding.descriptorCount)
				});
			}
		}
	}

	auto& descriptorBuffer = static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorBuffer();
	// Texture streaming can change the Vulkan handles behind a material binding.
	for (auto& binding : m_DescriptorTemplate.samplers)
	{
		const auto sampler = m_Samplers.find(binding.binding);
		if (sampler == m_Samplers.end() || sampler->second.images.size() != binding.count) return nullptr;
		const auto& info = sampler->second;
		for (uint32_t index = 0; index < binding.count; ++index)
		{
			auto* image = static_cast<KVulkanFrameBuffer*>(info.images[index].get());
			auto* samplerState = static_cast<KVulkanSampler*>(info.samplers[index].get());
			if (!image || !samplerState) return nullptr;
			const auto& mip = info.mipmaps[index];
			VkDescriptorImageInfo descriptor{};
			descriptor.imageView = std::get<0>(mip) || std::get<1>(mip)
				? image->GetMipmapImageView(std::get<0>(mip), std::get<1>(mip)) : image->GetImageView();
			descriptor.sampler = samplerState->GetVkSampler();
			descriptor.imageLayout = image->IsStorageImage() ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			if (!descriptor.imageView || !descriptor.sampler) return nullptr;
			auto& cached = binding.images[index];
			if (cached.imageId != image->GetUniqueID() || cached.samplerRevision != samplerState->GetRevision() ||
				cached.descriptor.imageView != descriptor.imageView || cached.descriptor.sampler != descriptor.sampler ||
				cached.descriptor.imageLayout != descriptor.imageLayout)
			{
				descriptorBuffer.WriteSampler(m_DescriptorTemplate.bytes.data() + binding.offset, index, descriptor);
				cached = { descriptor, image->GetUniqueID(), samplerState->GetRevision() };
			}
		}
	}

	m_DescriptorTemplateFrame.store(frame, std::memory_order_release);
	return &m_DescriptorTemplate;
}

bool KVulkanPipeline::WriteDescriptorBuffer(const KRenderCommand& command, uint64_t frame, uint8_t* destination)
{
	const auto* descriptors = GetDescriptorTemplate(frame);
	if (!descriptors) return false;

	auto& descriptorBuffer = static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorBuffer();
	std::memcpy(destination, descriptors->bytes.data(), descriptors->bytes.size());
	const auto maxRange = KVulkanGlobal::deviceProperties.limits.maxUniformBufferRange;
	for (const auto& uniform : descriptors->uniforms)
	{
		auto* buffer = uniform.buffer->GetVulkanBuffer();
		const auto range = uniform.buffer->GetBufferSize();
		if (!buffer || !buffer->GetUniformDescriptorAddress() || !range || range > maxRange || range > buffer->GetBufferSize()) return false;
		descriptorBuffer.WriteUniform(destination + uniform.offset, buffer->GetUniformDescriptorAddress(), range);
	}

	const auto* layout = static_cast<const KVulkanPipelineLayout*>(m_BufferLayout.Get().get());
	const auto& dynamicOffsets = layout->GetDynamicUniformOffsets();
	for (const auto& usage : command.dynamicConstantUsages)
	{
		const auto binding = static_cast<uint32_t>(usage.binding);
		if (binding >= dynamicOffsets.size() || dynamicOffsets[binding] == VK_WHOLE_SIZE) continue;
		if (!usage.buffer || !usage.range || usage.range > maxRange ||
			(usage.offset & (KVulkanGlobal::deviceProperties.limits.minUniformBufferOffsetAlignment - 1))) return false;
		auto* buffer = static_cast<KVulkanUniformBuffer*>(usage.buffer.get())->GetVulkanBuffer();
		if (!buffer || !buffer->GetUniformDescriptorAddress() ||
			usage.offset > buffer->GetBufferSize() || usage.range > buffer->GetBufferSize() - usage.offset)
		{
			return false;
		}
		descriptorBuffer.WriteUniform(destination + dynamicOffsets[binding],
			buffer->GetUniformDescriptorAddress() + usage.offset, usage.range);
	}
	return true;
}
#endif

VkDescriptorSet KVulkanPipeline::AllocDescriptorSet(uint32_t threadIndex, VkCommandPool commandPool,
	const KDynamicConstantBufferUsage** ppConstantUsage, uint32_t dynamicBufferUsageCount,
	const KStorageBufferUsage** ppStorageUsage, uint32_t storageBufferUsageCount)
{
	if (threadIndex >= MAX_THREAD_SUPPORT || commandPool == VK_NULL_HANDLE) return VK_NULL_HANDLE;
	KVulkanDescriptorManager& manager = static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorManager();
	bool newSet = false;
	KVulkanDescriptorPoolAllocatedSetPtr allocation = manager.Alloc(m_DescriptorTicket, threadIndex, newSet, commandPool);
	if (!allocation || allocation->commandPool != commandPool) return VK_NULL_HANDLE;
	return manager.GetGraphicsWriter(m_DescriptorTicket, threadIndex).UpdateDescriptorSet(this, allocation, newSet,
		ppConstantUsage, dynamicBufferUsageCount, ppStorageUsage, storageBufferUsageCount);
}

bool KVulkanPipeline::Init()
{
	KPipelineBase::Init();
	return true;
}

bool KVulkanPipeline::UnInit(bool resourcesComplete)
{
	KPipelineBase::UnInit(resourcesComplete);
	return true;
}

bool KVulkanPipeline::Reload(bool reloadShader)
{
	KPipelineBase::Reload(reloadShader);
	return true;
}

bool KVulkanPipeline::SetDebugName(const char* name)
{
	KPipelineBase::SetDebugName(name);
	if (m_DescriptorTicket)
	{
		static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorManager().SetDebugName(m_DescriptorTicket, name);
	}
	return true;
}

KVulkanPipelineHandle::KVulkanPipelineHandle()
	: m_GraphicsPipeline(VK_NULL_HANDLE)
	, m_PrimitiveTopology(PT_TRIANGLE_LIST)
	, m_ColorWriteMask(VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT)
	, m_ColorSrcBlendFactor(VK_BLEND_FACTOR_SRC_ALPHA)
	, m_ColorDstBlendFactor(VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA)
	, m_ColorBlendOp(VK_BLEND_OP_ADD)
	, m_BlendEnable(VK_FALSE)
	, m_PolygonMode(VK_POLYGON_MODE_FILL)
	, m_CullMode(VK_CULL_MODE_BACK_BIT)
	, m_FrontFace(VK_FRONT_FACE_COUNTER_CLOCKWISE)
	, m_DepthWrite(VK_TRUE)
	, m_DepthTest(VK_TRUE)
	, m_DepthCompareOp(VK_COMPARE_OP_LESS_OR_EQUAL)
	, m_DepthBiasEnable(VK_FALSE)
	, m_StencilFailOp(VK_STENCIL_OP_KEEP)
	, m_StencilDepthFailOp(VK_STENCIL_OP_KEEP)
	, m_StencilPassOp(VK_STENCIL_OP_KEEP)
	, m_StencilCompareOp(VK_COMPARE_OP_ALWAYS)
	, m_StencilRef(0)
	, m_StencilEnable(VK_FALSE)
{
}

KVulkanPipelineHandle::~KVulkanPipelineHandle()
{
	ASSERT_RESULT(m_GraphicsPipeline == VK_NULL_HANDLE);
}

bool KVulkanPipelineHandle::InitializeVulkanTerminology(const KPipelineState& state, const KPipelineBinding& binding)
{
	m_PrimitiveTopology = state.topology;

	KVulkanHelper::VulkanBindingDetailList bindingDetails;
	if (!KInteger::FitsUInt32(binding.formats.size())) return false;
	ASSERT_RESULT(KVulkanHelper::PopulateInputBindingDescription(binding.formats.data(), static_cast<uint32_t>(binding.formats.size()), bindingDetails));

	m_BindingDescriptions.clear();
	m_AttributeDescriptions.clear();

	const auto* vertex = static_cast<KVulkanShader*>(binding.shaders[LAYOUT_SHADER_VERTEX].get());
	const uint64_t locations = vertex ? vertex->GetVertexLocations() : UINT64_MAX;
	for (const auto& detail : bindingDetails)
	{
		const size_t before = m_AttributeDescriptions.size();
		for (const auto& attribute : detail.attributeDescriptions)
		{
			if (attribute.location >= 64 || (locations & (uint64_t(1) << attribute.location)))
				m_AttributeDescriptions.push_back(attribute);
		}
		if (m_AttributeDescriptions.size() != before) m_BindingDescriptions.push_back(detail.bindingDescription);
	}

	m_ColorWriteMask = 0;
	m_ColorWriteMask |= (state.colorWrites[state.R] * VK_COLOR_COMPONENT_R_BIT);
	m_ColorWriteMask |= (state.colorWrites[state.G] * VK_COLOR_COMPONENT_G_BIT);
	m_ColorWriteMask |= (state.colorWrites[state.B] * VK_COLOR_COMPONENT_B_BIT);
	m_ColorWriteMask |= (state.colorWrites[state.A] * VK_COLOR_COMPONENT_A_BIT);

	ASSERT_RESULT(KVulkanHelper::BlendFactorToVkBlendFactor(state.blendColorSrcFactor, m_ColorSrcBlendFactor));
	ASSERT_RESULT(KVulkanHelper::BlendFactorToVkBlendFactor(state.blendColorDstFactor, m_ColorDstBlendFactor));
	ASSERT_RESULT(KVulkanHelper::BlendOperatorToVkBlendOp(state.blendColorOp, m_ColorBlendOp));

	ASSERT_RESULT(KVulkanHelper::BlendFactorToVkBlendFactor(state.blendAlphaSrcFactor, m_AlphaSrcBlendFactor));
	ASSERT_RESULT(KVulkanHelper::BlendFactorToVkBlendFactor(state.blendAlphaDstFactor, m_AlphaDstBlendFactor));
	ASSERT_RESULT(KVulkanHelper::BlendOperatorToVkBlendOp(state.blendAlphaOp, m_AlphaBlendOp));

	m_BlendEnable = state.blend;

	ASSERT_RESULT(KVulkanHelper::CullModeToVkCullMode(state.cullMode, m_CullMode));
	ASSERT_RESULT(KVulkanHelper::FrontFaceToVkFrontFace(state.frontFace, m_FrontFace));
	ASSERT_RESULT(KVulkanHelper::PolygonModeToVkPolygonMode(state.polygonMode, m_PolygonMode));
	ASSERT_RESULT(KVulkanHelper::CompareFuncToVkCompareOp(state.depthComp, m_DepthCompareOp));

	m_DepthWrite = (VkBool32)state.depthWrite;
	m_DepthTest = (VkBool32)state.depthTest;

	m_DepthBiasEnable = (VkBool32)state.depthBias;

	ASSERT_RESULT(KVulkanHelper::CompareFuncToVkCompareOp(state.stencilComp, m_StencilCompareOp));
	ASSERT_RESULT(KVulkanHelper::StencilOperatorToVkStencilOp(state.stencilFailOp, m_StencilFailOp));
	ASSERT_RESULT(KVulkanHelper::StencilOperatorToVkStencilOp(state.stencilDepthFailOp, m_StencilDepthFailOp));
	ASSERT_RESULT(KVulkanHelper::StencilOperatorToVkStencilOp(state.stencilPassOp, m_StencilPassOp));

	m_StencilRef = state.stencilRef;
	m_StencilEnable = (VkBool32)state.stencil;
	return true;
}

bool KVulkanPipelineHandle::Init(IKPipelineLayout* layout, IKRenderPass* renderPass, const KPipelineState& state, const KPipelineBinding& binding)
{
	UnInit();

	ASSERT_RESULT(layout);
	ASSERT_RESULT(renderPass);

	ASSERT_RESULT(m_GraphicsPipeline == VK_NULL_HANDLE);

	KVulkanPipelineLayout* vulkanPipelineLayout = static_cast<KVulkanPipelineLayout*>(layout);
	KVulkanRenderPass* vulkanRenderPass = static_cast<KVulkanRenderPass*>(renderPass);

	VkSampleCountFlagBits msaaFlag = vulkanRenderPass->GetMSAAFlag();
	const KViewPortArea& area = vulkanRenderPass->GetViewPort();

	InitializeVulkanTerminology(state, binding);

	// 配置顶点输入信息
	VkPipelineVertexInputStateCreateInfo vertexInputInfo = {};
	vertexInputInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

	vertexInputInfo.vertexBindingDescriptionCount = (uint32_t)m_BindingDescriptions.size();
	vertexInputInfo.pVertexBindingDescriptions = m_BindingDescriptions.data();
	vertexInputInfo.vertexAttributeDescriptionCount = (uint32_t)m_AttributeDescriptions.size();
	vertexInputInfo.pVertexAttributeDescriptions = m_AttributeDescriptions.data();

	// 配置顶点组装信息
	VkPipelineInputAssemblyStateCreateInfo inputAssembly = {};
	inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	ASSERT_RESULT(KVulkanHelper::TopologyToVkPrimitiveTopology(m_PrimitiveTopology, inputAssembly.topology));
	inputAssembly.primitiveRestartEnable = VK_FALSE;

	// 配置视口裁剪
	VkViewport viewport = {};
	viewport.x = (float)area.x;
	viewport.y = (float)area.y;
	viewport.width = (float)area.width;
	viewport.height = (float)area.height;
	viewport.minDepth = 0.0f;
	viewport.maxDepth = 1.0f;

	VkRect2D scissor =
	{
		{ (int32_t)area.x, (int32_t)area.y },
		{ (uint32_t)area.width, (uint32_t)area.height }
	};

	VkPipelineViewportStateCreateInfo viewportState = {};
	viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewportState.viewportCount = 1;
	viewportState.pViewports = &viewport;
	viewportState.scissorCount = 1;
	viewportState.pScissors = &scissor;

	// 配置光栅化信息
	VkPipelineRasterizationStateCreateInfo rasterizer = {};
	rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	rasterizer.depthClampEnable = VK_FALSE;
	rasterizer.rasterizerDiscardEnable = VK_FALSE;
	rasterizer.polygonMode = m_PolygonMode;
	rasterizer.lineWidth = 1.0f;
	rasterizer.cullMode = m_CullMode;
	rasterizer.frontFace = m_FrontFace;

	rasterizer.depthBiasEnable = m_DepthBiasEnable;
	rasterizer.depthBiasConstantFactor = 0.0f; // Optional
	rasterizer.depthBiasClamp = 0.0f; // Optional
	rasterizer.depthBiasSlopeFactor = 0.0f; // Optional

	// 配置深度缓冲信息
	VkPipelineDepthStencilStateCreateInfo depthStencil = {};
	depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	depthStencil.depthTestEnable = m_DepthTest;
	depthStencil.depthWriteEnable = m_DepthWrite;
	depthStencil.depthCompareOp = m_DepthCompareOp;

	depthStencil.depthBoundsTestEnable = VK_FALSE; // Optional
	depthStencil.minDepthBounds = 0.0f; // Optional
	depthStencil.maxDepthBounds = 1.0f; // Optional

	depthStencil.stencilTestEnable = m_StencilEnable;

	VkStencilOpState stencilState = {};
	if (m_StencilEnable)
	{
		stencilState.compareMask = 0xFF;
		stencilState.writeMask = 0xFF;

		stencilState.compareOp = m_StencilCompareOp;
		stencilState.failOp = m_StencilFailOp;
		stencilState.depthFailOp = m_StencilDepthFailOp;
		stencilState.passOp = m_StencilPassOp;
		stencilState.reference = m_StencilRef;
	}
	depthStencil.front = stencilState;
	depthStencil.back = stencilState;

	// 配置多重采样信息
	VkPipelineMultisampleStateCreateInfo multisampling = {};
	multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisampling.sampleShadingEnable = VK_FALSE;
	multisampling.rasterizationSamples = msaaFlag;
	multisampling.minSampleShading = 1.0f; // Optional
	multisampling.pSampleMask = nullptr; // Optional
	multisampling.alphaToCoverageEnable = VK_FALSE; // Optional
	multisampling.alphaToOneEnable = VK_FALSE; // Optional

	// 配置Alpha混合信息
	VkPipelineColorBlendAttachmentState colorBlendAttachment = {};
	colorBlendAttachment.colorWriteMask = m_ColorWriteMask;
	colorBlendAttachment.blendEnable = m_BlendEnable;

	colorBlendAttachment.srcColorBlendFactor = m_ColorSrcBlendFactor;
	colorBlendAttachment.dstColorBlendFactor = m_ColorDstBlendFactor;
	colorBlendAttachment.colorBlendOp = m_ColorBlendOp;

	colorBlendAttachment.srcAlphaBlendFactor = m_AlphaSrcBlendFactor;
	colorBlendAttachment.dstAlphaBlendFactor = m_AlphaDstBlendFactor;
	colorBlendAttachment.alphaBlendOp = m_AlphaBlendOp;

	std::vector<VkPipelineColorBlendAttachmentState> colorBlendAttachments;
	colorBlendAttachments.resize(vulkanRenderPass->GetColorAttachmentCount());
	for (size_t i = 0; i < colorBlendAttachments.size(); ++i)
	{
		colorBlendAttachments[i] = colorBlendAttachment;
	}

	VkPipelineColorBlendStateCreateInfo colorBlending = {};
	colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	colorBlending.logicOpEnable = VK_FALSE;
	colorBlending.logicOp = VK_LOGIC_OP_COPY; // Optional

	colorBlending.attachmentCount = vulkanRenderPass->GetColorAttachmentCount();
	colorBlending.pAttachments = colorBlendAttachments.data();

	colorBlending.blendConstants[0] = 0.0f; // Optional
	colorBlending.blendConstants[1] = 0.0f; // Optional
	colorBlending.blendConstants[2] = 0.0f; // Optional
	colorBlending.blendConstants[3] = 0.0f; // Optional

	// 设置动态状态
	std::vector<VkDynamicState> dynamicStates;

	dynamicStates.push_back(VK_DYNAMIC_STATE_VIEWPORT);
	dynamicStates.push_back(VK_DYNAMIC_STATE_SCISSOR);	
	dynamicStates.push_back(VK_DYNAMIC_STATE_DEPTH_BIAS);

	VkPipelineDynamicStateCreateInfo dynamicState = {};
	dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamicState.dynamicStateCount = (uint32_t)dynamicStates.size();
	dynamicState.pDynamicStates = dynamicStates.data();

	std::vector<VkPipelineShaderStageCreateInfo> shaderStageInfo;
	KVulkanShader* vulkanShader = nullptr;

	static VkShaderStageFlagBits SHADER_STAGE_FLAGS[] =
	{
		VK_SHADER_STAGE_VERTEX_BIT,
		VK_SHADER_STAGE_FRAGMENT_BIT,
		VK_SHADER_STAGE_GEOMETRY_BIT,
		VK_SHADER_STAGE_TASK_BIT_NV,
		VK_SHADER_STAGE_MESH_BIT_NV
	};

	static_assert(ARRAY_SIZE(SHADER_STAGE_FLAGS) == LAYOUT_SHADER_COUNT, "must match");

	for (uint32_t i = 0; i < LAYOUT_SHADER_COUNT; ++i)
	{
		if (binding.shaders[i])
		{
			VkPipelineShaderStageCreateInfo shaderCreateInfo = {};
			vulkanShader = (KVulkanShader*)binding.shaders[i].get();
			shaderCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
			shaderCreateInfo.stage = SHADER_STAGE_FLAGS[i];
			shaderCreateInfo.module = vulkanShader->GetShaderModule();
			shaderCreateInfo.pSpecializationInfo = vulkanShader->GetSpecializationInfo();
			shaderCreateInfo.pName = "main";

			shaderStageInfo.push_back(shaderCreateInfo);
		}
	}

	// 创建管线
	VkGraphicsPipelineCreateInfo pipelineInfo = {};
	pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	// 指定管线所使用的Shader
	pipelineInfo.stageCount = (uint32_t)shaderStageInfo.size();
	pipelineInfo.pStages = shaderStageInfo.data();
	// 指定管线顶点输入信息
	pipelineInfo.pVertexInputState = &vertexInputInfo;
	pipelineInfo.pInputAssemblyState = &inputAssembly;
	// 指定管线视口
	pipelineInfo.pViewportState = &viewportState;
	// 指定光栅化
	pipelineInfo.pRasterizationState = &rasterizer;
	// 指定深度缓冲
	pipelineInfo.pDepthStencilState = &depthStencil;
	// 指定多重采样方式
	pipelineInfo.pMultisampleState = &multisampling;
	// 指定混合模式
	pipelineInfo.pColorBlendState = &colorBlending;
	// 指定动态状态
	pipelineInfo.pDynamicState = &dynamicState;
	// 指定管线布局
	m_LayoutHandle = vulkanPipelineLayout->GetPipelineLayout();
	pipelineInfo.layout = m_LayoutHandle;
#ifdef VK_EXT_descriptor_buffer
	if (vulkanPipelineLayout->UsesDescriptorBuffer())
	{
		m_DescriptorStride = vulkanPipelineLayout->GetDescriptorBufferStride();
		pipelineInfo.flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
	}
#endif
	// 指定渲染通道
	pipelineInfo.renderPass = vulkanRenderPass->GetVkRenderPass();
#ifdef VK_KHR_dynamic_rendering
	const VkFormat colorFormat = VK_FORMAT_R32_SFLOAT;
	VkPipelineRenderingCreateInfoKHR rendering = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR };
	if (vulkanRenderPass->UsesDynamicRendering())
	{
		rendering.colorAttachmentCount = 1;
		rendering.pColorAttachmentFormats = &colorFormat;
		rendering.pNext = pipelineInfo.pNext;
		pipelineInfo.pNext = &rendering;
		pipelineInfo.pDepthStencilState = nullptr;
	}
#endif
	pipelineInfo.subpass = 0;

	pipelineInfo.basePipelineHandle = VK_NULL_HANDLE; // Optional
	pipelineInfo.basePipelineIndex = -1; // Optional

	VkResult result = vkCreateGraphicsPipelines(KVulkanGlobal::device, KVulkanGlobal::pipelineCache, 1, &pipelineInfo, nullptr, &m_GraphicsPipeline);
	if (KVulkanIsOOM(result) && KVulkanHeapAllocator::ReleaseUnusedPages())
	{
		if (m_GraphicsPipeline) vkDestroyPipeline(KVulkanGlobal::device, m_GraphicsPipeline, nullptr);
		m_GraphicsPipeline = VK_NULL_HANDLE;
		result = vkCreateGraphicsPipelines(KVulkanGlobal::device, KVulkanGlobal::pipelineCache, 1, &pipelineInfo, nullptr, &m_GraphicsPipeline);
	}
	if (result != VK_SUCCESS)
	{
		if (m_GraphicsPipeline) vkDestroyPipeline(KVulkanGlobal::device, m_GraphicsPipeline, nullptr);
		m_GraphicsPipeline = VK_NULL_HANDLE;
		if (m_DescriptorStride)
		{
			KG_LOGW(LM_RENDER, "Descriptor buffer pipeline creation failed (%d). Falling back to descriptor sets.", (int)result);
			return false;
		}
		VK_ASSERT_RESULT_WITH_CALL(result, "vkCreateGraphicsPipelines");
		return false;
	}
	return true;
}

bool KVulkanPipelineHandle::UnInit(bool resourcesComplete)
{
	m_DescriptorStride = 0;
	m_LayoutHandle = VK_NULL_HANDLE;
	if (m_GraphicsPipeline != VK_NULL_HANDLE)
	{
		// Cannot call vkDestroyPipeline on VkPipeline  that is currently in use by a command buffer
		if (!resourcesComplete) KVulkanGlobal::DeviceWaitIdle(KVulkanGlobal::device);
		vkDestroyPipeline(KVulkanGlobal::device, m_GraphicsPipeline, nullptr);
		m_GraphicsPipeline = VK_NULL_HANDLE;
	}
	return true;
}

bool KVulkanPipelineHandle::SetDebugName(const char* name)
{
	if (name)
	{
		m_Name = name;
		KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)m_GraphicsPipeline, VK_OBJECT_TYPE_PIPELINE, name);
		return true;
	}
	return false;
}
