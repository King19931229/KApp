#include "KVulkanPipelineLayout.h"
#include "KVulkanGlobal.h"
#include "KVulkanRenderDevice.h"
#include "KBase/Interface/IKLog.h"

KVulkanPipelineLayout::KVulkanPipelineLayout()
	: m_DescriptorSetLayout(VK_NULL_HANDEL)
	, m_PipelineLayout(VK_NULL_HANDEL)
{
}

KVulkanPipelineLayout::~KVulkanPipelineLayout()
{
	ASSERT_RESULT(m_DescriptorSetLayout == VK_NULL_HANDEL);
	ASSERT_RESULT(m_PipelineLayout == VK_NULL_HANDEL);
}

bool KVulkanPipelineLayout::Init(const KPipelineBinding& binding, KPipelineBindingMode mode)
{
	UnInit();

	static VkShaderStageFlagBits SHADER_STAGE_FLAGS[] =
	{
		VK_SHADER_STAGE_VERTEX_BIT,
		VK_SHADER_STAGE_FRAGMENT_BIT,
		VK_SHADER_STAGE_GEOMETRY_BIT,
		VK_SHADER_STAGE_TASK_BIT_NV,
		VK_SHADER_STAGE_MESH_BIT_NV
	};

	static_assert(ARRAY_SIZE(SHADER_STAGE_FLAGS) == LAYOUT_SHADER_COUNT, "must match");

	std::vector<VkPushConstantRange> pushConstantRanges;
	for (uint32_t i = 0; i < LAYOUT_SHADER_COUNT; ++i)
	{
		if (binding.shaders[i])
		{
			const KShaderInformation& info = binding.shaders[i]->GetInformation();
			AddLayoutBinding(info, SHADER_STAGE_FLAGS[i], binding);
			AddPushConstantRange(pushConstantRanges, info, SHADER_STAGE_FLAGS[i]);
		}
	}

	const VkPhysicalDeviceLimits& limits = KVulkanGlobal::deviceProperties.limits;
	const bool useDescriptorBuffer = mode == KPipelineBindingMode::DescriptorBuffer;
	uint64_t samplerCount = 0;
	uint64_t uniformCount = 0;
	for (const VkDescriptorSetLayoutBinding& layoutBinding : m_DescriptorSetLayoutBinding)
	{
		if (layoutBinding.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
		{
			samplerCount += layoutBinding.descriptorCount;
		}
		else if (layoutBinding.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
			layoutBinding.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)
		{
			uniformCount += layoutBinding.descriptorCount;
		}
	}
	// Buffer layouts count dynamic uniforms against the ordinary UBO limit.
	if (useDescriptorBuffer && uniformCount > limits.maxDescriptorSetUniformBuffers) return false;
	bool supported = samplerCount <= limits.maxDescriptorSetSamplers && samplerCount <= limits.maxDescriptorSetSampledImages;
	for (VkShaderStageFlagBits stage : SHADER_STAGE_FLAGS)
	{
		uint64_t stageSamplers = 0;
		uint64_t stageResources = 0;
		uint64_t stageUniforms = 0;
		for (const VkDescriptorSetLayoutBinding& layoutBinding : m_DescriptorSetLayoutBinding)
		{
			if (!(layoutBinding.stageFlags & stage))
			{
				continue;
			}
			stageResources += layoutBinding.descriptorCount;
			if (layoutBinding.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
			{
				stageSamplers += layoutBinding.descriptorCount;
			}
			else if (layoutBinding.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER ||
				layoutBinding.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)
			{
				stageUniforms += layoutBinding.descriptorCount;
			}
		}
		if (useDescriptorBuffer && stageUniforms > limits.maxPerStageDescriptorUniformBuffers) return false;
		supported &= stageSamplers <= limits.maxPerStageDescriptorSamplers &&
			stageSamplers <= limits.maxPerStageDescriptorSampledImages &&
			stageResources <= limits.maxPerStageResources;
	}
	if (!supported)
	{
		KG_LOGE(LM_RENDER, "Pipeline texture descriptor count %llu exceeds device limits", (unsigned long long)samplerCount);
		return false;
	}

	VkDescriptorSetLayoutCreateInfo layoutInfo = {};
	layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layoutInfo.bindingCount = static_cast<uint32_t>(m_DescriptorSetLayoutBinding.size());
	layoutInfo.pBindings = m_DescriptorSetLayoutBinding.data();

#ifdef VK_EXT_descriptor_buffer
	auto& descriptors = static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorBuffer();
	// Keep the reflected dynamic bindings for per-draw address updates.
	std::vector<VkDescriptorSetLayoutBinding> bufferBindings;
	if (useDescriptorBuffer)
	{
		if (!descriptors.Supported() || m_DescriptorSetLayoutBinding.empty()) return false;
		bufferBindings = m_DescriptorSetLayoutBinding;
		for (auto& entry : bufferBindings)
		{
			switch (entry.descriptorType)
			{
			case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
				entry.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
				break;
			case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
				break;
			case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
				if (entry.descriptorCount > 1 && !descriptors.SupportsSamplerArray()) return false;
				break;
			default:
				return false;
			}
		}
		layoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
		layoutInfo.pBindings = bufferBindings.data();
	}
#else
	if (useDescriptorBuffer) return false;
#endif
	const VkResult setResult = vkCreateDescriptorSetLayout(KVulkanGlobal::device, &layoutInfo, nullptr, &m_DescriptorSetLayout);
	if (setResult != VK_SUCCESS)
	{
		m_DescriptorSetLayout = VK_NULL_HANDLE;
		if (!useDescriptorBuffer) KVulkanCheckOOM(setResult, "vkCreateDescriptorSetLayout", __FILE__, __LINE__);
		return false;
	}

#ifdef VK_EXT_descriptor_buffer
	if (useDescriptorBuffer)
	{
		m_DescriptorBufferStride = descriptors.GetLayoutStride(m_DescriptorSetLayout);
		if (!m_DescriptorBufferStride) return false;
		for (const auto& entry : m_DescriptorSetLayoutBinding)
		{
			const auto offset = descriptors.GetBindingOffset(m_DescriptorSetLayout, entry.binding);
			m_DescriptorBufferOffsets.push_back(offset);
			if (entry.descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)
			{
				if (m_DynamicUniformOffsets.size() <= entry.binding)
				{
					m_DynamicUniformOffsets.resize(entry.binding + 1, VK_WHOLE_SIZE);
				}
				m_DynamicUniformOffsets[entry.binding] = offset;
			}
		}
	}
#endif

	// 创建管线布局
	VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
	pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipelineLayoutInfo.setLayoutCount = 1;
	// 指定该管线的描述布局
	pipelineLayoutInfo.pSetLayouts = &m_DescriptorSetLayout;
	// 指定PushConstant
	pipelineLayoutInfo.pushConstantRangeCount = static_cast<uint32_t>(pushConstantRanges.size());
	pipelineLayoutInfo.pPushConstantRanges = pushConstantRanges.size() > 0 ? pushConstantRanges.data() : nullptr;

	const VkResult layoutResult = vkCreatePipelineLayout(KVulkanGlobal::device, &pipelineLayoutInfo, nullptr, &m_PipelineLayout);
	if (layoutResult != VK_SUCCESS)
	{
		m_PipelineLayout = VK_NULL_HANDLE;
		if (!useDescriptorBuffer) KVulkanCheckOOM(layoutResult, "vkCreatePipelineLayout", __FILE__, __LINE__);
		return false;
	}
	return true;
}

bool KVulkanPipelineLayout::UnInit()
{
	m_DescriptorSetLayoutBinding.clear();
#ifdef VK_EXT_descriptor_buffer
	m_DescriptorBufferStride = 0;
	m_DescriptorBufferOffsets.clear();
	m_DynamicUniformOffsets.clear();
#endif

	if (m_DescriptorSetLayout)
	{
		vkDestroyDescriptorSetLayout(KVulkanGlobal::device, m_DescriptorSetLayout, nullptr);
		m_DescriptorSetLayout = VK_NULL_HANDLE;
	}

	if (m_PipelineLayout)
	{
		vkDestroyPipelineLayout(KVulkanGlobal::device, m_PipelineLayout, nullptr);
		m_PipelineLayout = VK_NULL_HANDLE;
	}

	return true;
}

void KVulkanPipelineLayout::MergeLayoutBinding(std::vector<VkDescriptorSetLayoutBinding>& bindings, const VkDescriptorSetLayoutBinding& newBinding)
{
	auto it = std::find_if(bindings.begin(), bindings.end(),
		[&newBinding](const VkDescriptorSetLayoutBinding& reference)->bool
		{
			if (newBinding.binding != reference.binding)
				return false;
			if (newBinding.descriptorType != reference.descriptorType)
				return false;
			if (newBinding.descriptorCount != reference.descriptorCount)
				return false;
			if (newBinding.pImmutableSamplers != reference.pImmutableSamplers)
				return false;
			return true;
		});

	if (it == bindings.end())
	{
		bindings.push_back(newBinding);
	}
	else
	{
		(*it).stageFlags |= newBinding.stageFlags;
	}
}

void KVulkanPipelineLayout::AddLayoutBinding(const KShaderInformation& information, VkShaderStageFlags stageFlag, const KPipelineBinding& binding)
{
	for (const KShaderInformation::Storage& storage : information.storageBuffers)
	{
		VkDescriptorSetLayoutBinding sboLayoutBinding = {};
		// 与Shader中绑定位置对应
		sboLayoutBinding.binding = storage.bindingIndex;
		sboLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		sboLayoutBinding.descriptorCount = storage.arraysize > 1 ? storage.arraysize : 1;
		// 声明哪个阶段Shader能够使用上此UBO
		sboLayoutBinding.stageFlags = stageFlag;
		sboLayoutBinding.pImmutableSamplers = nullptr; // Optional

		MergeLayoutBinding(m_DescriptorSetLayoutBinding, sboLayoutBinding);
	}

	for (const KShaderInformation::Storage& storage : information.storageImages)
	{
		VkDescriptorSetLayoutBinding sboLayoutBinding = {};
		// 与Shader中绑定位置对应
		sboLayoutBinding.binding = storage.bindingIndex;
		sboLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		sboLayoutBinding.descriptorCount = storage.arraysize > 1 ? storage.arraysize : 1;
		// 声明哪个阶段Shader能够使用上此UBO
		sboLayoutBinding.stageFlags = stageFlag;
		sboLayoutBinding.pImmutableSamplers = nullptr; // Optional

		MergeLayoutBinding(m_DescriptorSetLayoutBinding, sboLayoutBinding);
	}

	for (const KShaderInformation::Constant& constant : information.constants)
	{
		VkDescriptorSetLayoutBinding uboLayoutBinding = {};
		// 与Shader中绑定位置对应
		uboLayoutBinding.binding = constant.bindingIndex;
		uboLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
		uboLayoutBinding.descriptorCount = 1;
		// 声明哪个阶段Shader能够使用上此UBO
		uboLayoutBinding.stageFlags = stageFlag;
		uboLayoutBinding.pImmutableSamplers = nullptr; // Optional

		MergeLayoutBinding(m_DescriptorSetLayoutBinding, uboLayoutBinding);
	}

	for (const KShaderInformation::Constant& constant : information.dynamicConstants)
	{
		VkDescriptorSetLayoutBinding uboLayoutBinding = {};
		// 与Shader中绑定位置对应
		uboLayoutBinding.binding = constant.bindingIndex;
		uboLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
		uboLayoutBinding.descriptorCount = 1;
		// 声明哪个阶段Shader能够使用上此UBO
		uboLayoutBinding.stageFlags = stageFlag;
		uboLayoutBinding.pImmutableSamplers = nullptr; // Optional

		MergeLayoutBinding(m_DescriptorSetLayoutBinding, uboLayoutBinding);
	}

	for (const KShaderInformation::Texture& texture : information.textures)
	{
		VkDescriptorSetLayoutBinding samplerLayoutBinding = {};
		// 与Shader中绑定位置对应
		samplerLayoutBinding.binding = texture.bindingIndex;
		samplerLayoutBinding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		samplerLayoutBinding.descriptorCount = texture.arraysize > 1 ? texture.arraysize : 1;
		if (texture.runtimeArray)
		{
			samplerLayoutBinding.descriptorCount = binding.runtimeSamplerCounts.at(texture.bindingIndex);
		}
		// 声明哪个阶段Shader能够使用上此Sampler
		samplerLayoutBinding.stageFlags = stageFlag;
		samplerLayoutBinding.pImmutableSamplers = nullptr; // Optional

		MergeLayoutBinding(m_DescriptorSetLayoutBinding, samplerLayoutBinding);
	}
}

void KVulkanPipelineLayout::AddPushConstantRange(std::vector<VkPushConstantRange>& ranges, const KShaderInformation& information, VkShaderStageFlags stageFlag)
{
	for (const KShaderInformation::Constant& constant : information.pushConstants)
	{
		VkPushConstantRange range = {};
		range.stageFlags = stageFlag;
		range.offset = 0;
		range.size = constant.size;

		auto it = std::find_if(ranges.begin(), ranges.end(),
			[&range](const VkPushConstantRange& reference)->bool
			{
				if (range.offset != reference.offset)
					return false;
				if (range.size != reference.size)
					return false;
				return true;
			});

		if (it == ranges.end())
		{
			ranges.push_back(range);
		}
		else
		{
			(*it).stageFlags |= range.stageFlags;
		}
	}
}