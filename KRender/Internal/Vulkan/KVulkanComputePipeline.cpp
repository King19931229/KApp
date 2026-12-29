#include "KVulkanComputePipeline.h"
#include "KVulkanRenderDevice.h"
#include "KBase/Interface/IKLog.h"
#include "KVulkanRenderTarget.h"
#include "KVulkanFrameBuffer.h"
#include "KVulkanAccelerationStructure.h"
#include "KVulkanBuffer.h"
#include "KVulkanShader.h"
#include "KVulkanSampler.h"
#include "KVulkanCommandBuffer.h"
#include "KVulkanInitializer.h"
#include "KVulkanGlobal.h"
#include "KVulkanHelper.h"
#include "KVulkanDebug.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/KRenderOptimizations.h"
#include "Internal/KFrameProfile.h"

namespace
{
	struct ComputeProfile
	{
		std::atomic<uint64_t> updates{0}, reused{0}, inputs{0}, covered{0};
	};
	ComputeProfile profile;
}

void ReportComputeProfile()
{
	if (!KFrameProfile::Enabled()) return;
	KG_LOG(LM_RENDER, "Compute profile: descriptor updates skipped %llu/%llu, input barriers skipped %llu/%llu",
		(unsigned long long)profile.reused.exchange(0), (unsigned long long)profile.updates.exchange(0),
		(unsigned long long)profile.covered.exchange(0), (unsigned long long)profile.inputs.exchange(0));
}

namespace
{
	VkImageLayout ResolveComputeImageLayout(bool isStorageImage, VkImageLayout currentLayout)
	{
		if (isStorageImage)
		{
			return VK_IMAGE_LAYOUT_GENERAL;
		}
		if (currentLayout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL ||
			currentLayout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL ||
			currentLayout == VK_IMAGE_LAYOUT_UNDEFINED)
		{
			return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		}
		return currentLayout;
	}
}

KVulkanComputePipeline::KVulkanComputePipeline()
	: m_DescriptorLayout(VK_NULL_HANDEL)
	, m_DescriptorTicket(nullptr)
	, m_PipelineLayout(VK_NULL_HANDEL)
	, m_Pipeline(VK_NULL_HANDEL)
	, m_LayoutDirty(false)
{
}

KVulkanComputePipeline::~KVulkanComputePipeline()
{
}

void KVulkanComputePipeline::MarkLayoutDirtyIfChanged(uint32_t location, uint32_t descriptorCount, bool dynamicWrite)
{
	if (m_DescriptorLayout == VK_NULL_HANDEL)
	{
		return;
	}
	auto it = m_LayoutDescriptorCounts.find(location);
	if (it == m_LayoutDescriptorCounts.end() || it->second != descriptorCount || !dynamicWrite)
	{
		m_LayoutDirty = true;
	}
}

void KVulkanComputePipeline::BindSampler(uint32_t location, IKFrameBufferPtr target, IKSamplerPtr sampler, bool dynamicWrite)
{
	BindingInfo newBinding;
	newBinding.image.images = { target };
	newBinding.image.samplers = { sampler };
	newBinding.image.imageDescriptors = { {} };
	newBinding.image.format = PF_UNKNOWN;
	newBinding.flags = COMPUTE_RESOURCE_IN;
	newBinding.dynamicWrite = dynamicWrite;
	newBinding.type = BindingInfo::SAMPLER;
	m_Bindings[location] = newBinding;
	MarkLayoutDirtyIfChanged(location, 1, dynamicWrite);
}

void KVulkanComputePipeline::BindSamplers(uint32_t location, const std::vector<IKFrameBufferPtr>& targets, const std::vector<IKSamplerPtr>& samplers, bool dynamicWrite)
{
	ASSERT_RESULT(targets.size() == samplers.size());
	BindingInfo newBinding;
	newBinding.image.images = targets;
	newBinding.image.samplers = samplers;
	newBinding.image.imageDescriptors.resize(targets.size());
	newBinding.image.format = PF_UNKNOWN;
	newBinding.flags = COMPUTE_RESOURCE_IN;
	newBinding.dynamicWrite = dynamicWrite;
	newBinding.type = BindingInfo::SAMPLER;
	m_Bindings[location] = newBinding;
	MarkLayoutDirtyIfChanged(location, static_cast<uint32_t>(targets.size()), dynamicWrite);
}

void KVulkanComputePipeline::BindStorageImage(uint32_t location, IKFrameBufferPtr target, PixelFormat format, ComputeResourceFlags flags, uint32_t mipmap, bool dynamicWrite)
{
	BindingInfo newBinding;
	newBinding.image.images = { target };
	newBinding.image.samplers = {};
	newBinding.image.imageDescriptors = { {} };
	newBinding.image.format = PF_UNKNOWN;
	newBinding.image.mipmap = mipmap;
	newBinding.image.format = format;
	newBinding.flags = flags;
	newBinding.dynamicWrite = dynamicWrite;
	newBinding.type = BindingInfo::IMAGE;
	m_Bindings[location] = newBinding;
	MarkLayoutDirtyIfChanged(location, 1, dynamicWrite);
}

void KVulkanComputePipeline::BindStorageImages(uint32_t location, const std::vector<IKFrameBufferPtr>& targets, PixelFormat format, ComputeResourceFlags flags, uint32_t mipmap, bool dynamicWrite)
{
	BindingInfo newBinding;
	newBinding.image.images = targets;
	newBinding.image.samplers = {};
	newBinding.image.imageDescriptors.resize(targets.size());
	newBinding.image.format = PF_UNKNOWN;
	newBinding.image.mipmap = mipmap;
	newBinding.image.format = format;
	newBinding.flags = flags;
	newBinding.dynamicWrite = dynamicWrite;
	newBinding.type = BindingInfo::IMAGE;
	m_Bindings[location] = newBinding;
	MarkLayoutDirtyIfChanged(location, static_cast<uint32_t>(targets.size()), dynamicWrite);
}

void KVulkanComputePipeline::BindStorageBuffer(uint32_t location, IKStorageBufferPtr buffer, ComputeResourceFlags flags, bool dynamicWrite)
{
	BindingInfo newBinding;
	newBinding.storage.buffer = buffer;
	newBinding.flags = flags;
	newBinding.dynamicWrite = dynamicWrite;
	newBinding.type = BindingInfo::STORAGE_BUFFER;
	m_Bindings[location] = newBinding;
	MarkLayoutDirtyIfChanged(location, 1, dynamicWrite);
}

void KVulkanComputePipeline::BindAccelerationStructure(uint32_t location, IKAccelerationStructurePtr as, bool dynamicWrite)
{
	BindingInfo newBinding;
	newBinding.as.handle = as;
	newBinding.dynamicWrite = dynamicWrite;
	newBinding.type = BindingInfo::AS;
	m_Bindings[location] = newBinding;
	MarkLayoutDirtyIfChanged(location, 1, dynamicWrite);
}

void KVulkanComputePipeline::BindUniformBuffer(uint32_t location, IKUniformBufferPtr buffer)
{
	BindingInfo newBinding;
	newBinding.uniform.buffer = buffer;
	newBinding.type = BindingInfo::UNIFROM_BUFFER;
	newBinding.dynamicWrite = true;
	m_Bindings[location] = newBinding;
	MarkLayoutDirtyIfChanged(location, 1, true);
}

void KVulkanComputePipeline::BindDynamicUniformBuffer(uint32_t location)
{
	BindingInfo newBinding;
	newBinding.type = BindingInfo::DYNAMIC_UNIFROM_BUFFER;
	newBinding.dynamicWrite = true;
	m_Bindings[location] = newBinding;
	MarkLayoutDirtyIfChanged(location, 1, true);
}

VkWriteDescriptorSet KVulkanComputePipeline::PopulateImageWrite(BindingInfo& binding, VkDescriptorSet dstSet, uint32_t dstBinding)
{
	auto& image = binding.image;
	VkDescriptorType type = VK_DESCRIPTOR_TYPE_MAX_ENUM;

	if (binding.type == BindingInfo::SAMPLER)
	{
		type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		ASSERT_RESULT(image.images.size() == image.samplers.size());
	}
	else
	{
		type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	}

	for (size_t i = 0; i < image.images.size(); ++i)
	{
		IKFrameBufferPtr frameBuffer = image.images[i];
		KVulkanFrameBuffer* vulkanFrameBuffer = static_cast<KVulkanFrameBuffer*>(frameBuffer.get());
		ASSERT_RESULT(vulkanFrameBuffer != nullptr);
		if (!vulkanFrameBuffer)
		{
			continue;
		}

		if (type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
		{
			KVulkanSampler* vulkanSampler = static_cast<KVulkanSampler*>(image.samplers[i].get());
			ASSERT_RESULT(vulkanSampler != nullptr);
			if (!vulkanSampler)
			{
				continue;
			}
			const VkImageLayout sampledLayout = ResolveComputeImageLayout(false, vulkanFrameBuffer->GetImageLayout());
			image.imageDescriptors[i] =
			{
				vulkanSampler->GetVkSampler(),
				(image.format == PF_UNKNOWN) ? vulkanFrameBuffer->GetImageView() : vulkanFrameBuffer->GetReinterpretImageView(image.format),
				sampledLayout
			};
		}
		else
		{
			image.imageDescriptors[i] =
			{
				VK_NULL_HANDLE,
				image.format == PF_UNKNOWN ? vulkanFrameBuffer->GetMipmapImageView(image.mipmap, 1) : vulkanFrameBuffer->GetMipmapReinterpretImageView(image.format, image.mipmap, 1),
				ResolveComputeImageLayout(true, vulkanFrameBuffer->GetImageLayout())
			};
		}
	}

	return KVulkanInitializer::CreateDescriptorImageWrite(binding.image.imageDescriptors.data(), type, dstSet, dstBinding, (uint32_t)binding.image.images.size());
}

VkWriteDescriptorSet KVulkanComputePipeline::PopulateTopdownASWrite(BindingInfo & binding, VkDescriptorSet dstSet, uint32_t dstBinding)
{
	KVulkanAccelerationStructure* vulkanAccelerationStructure = static_cast<KVulkanAccelerationStructure*>(binding.as.handle.get());
	binding.as.accelerationStructureDescriptor = {};
	binding.as.accelerationStructureDescriptor.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	binding.as.accelerationStructureDescriptor.accelerationStructureCount = 1;
	binding.as.accelerationStructureDescriptor.pAccelerationStructures = &vulkanAccelerationStructure->GetTopDown().handle;
	return KVulkanInitializer::CreateDescriptorAccelerationStructureWrite(&binding.as.accelerationStructureDescriptor, dstSet, dstBinding, 1);
}

VkWriteDescriptorSet KVulkanComputePipeline::PopulateUniformBufferWrite(BindingInfo& binding, VkDescriptorSet dstSet, uint32_t dstBinding)
{
	KVulkanUniformBuffer* vulkanUniformBuffer = static_cast<KVulkanUniformBuffer*>(binding.uniform.buffer.get());
	binding.uniform.bufferDescriptor = KVulkanInitializer::CreateDescriptorBufferIntfo(vulkanUniformBuffer->GetVulkanHandle(), 0, vulkanUniformBuffer->GetBufferSize());
	return KVulkanInitializer::CreateDescriptorBufferWrite(&binding.uniform.bufferDescriptor, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, dstSet, dstBinding, 1);
}

VkWriteDescriptorSet KVulkanComputePipeline::PopulateStorageBufferWrite(BindingInfo& binding, VkDescriptorSet dstSet, uint32_t dstBinding)
{
	KVulkanStorageBuffer* vulkanStorageBuffer = static_cast<KVulkanStorageBuffer*>(binding.storage.buffer.get());
	binding.storage.bufferDescriptor = KVulkanInitializer::CreateDescriptorBufferIntfo(vulkanStorageBuffer->GetVulkanHandle(), 0, vulkanStorageBuffer->GetBufferSize());
	return KVulkanInitializer::CreateDescriptorBufferWrite(&binding.storage.bufferDescriptor, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, dstSet, dstBinding, 1);
}

VkWriteDescriptorSet KVulkanComputePipeline::PopulateDynamicUniformBufferWrite(BindingInfo& binding, const KDynamicConstantBufferUsage& usage, VkDescriptorSet dstSet)
{
	KVulkanUniformBuffer* vulkanUniformBuffer = static_cast<KVulkanUniformBuffer*>(usage.buffer.get());
	uint32_t dstBinding = (uint32_t)usage.binding;
	binding.uniform.bufferDescriptor = KVulkanInitializer::CreateDescriptorBufferIntfo(vulkanUniformBuffer->GetVulkanHandle(), 0, usage.range);
	return KVulkanInitializer::CreateDescriptorBufferWrite(&binding.uniform.bufferDescriptor, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, dstSet, dstBinding, 1);
}

KVulkanDescriptorPoolAllocatedSetPtr KVulkanComputePipeline::Alloc()
{
	bool newSet = false;
	KVulkanDescriptorPoolAllocatedSetPtr allocation = static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorManager().Alloc(m_DescriptorTicket, 0, newSet);
	if (!allocation) return nullptr;
	VkDescriptorSet set = allocation->set;
	if (newSet)
	{
		std::vector<VkWriteDescriptorSet> staticWrites = m_StaticWrites;
		for (VkWriteDescriptorSet& write : staticWrites)
		{
			write.dstSet = set;
		}
		vkUpdateDescriptorSets(KVulkanGlobal::device, static_cast<uint32_t>(staticWrites.size()), staticWrites.data(), 0, nullptr);
	}
	return allocation;
}

bool KVulkanComputePipeline::ValidateDescriptorLimits() const
{
	const VkPhysicalDeviceLimits& limits = KVulkanGlobal::deviceProperties.limits;
	uint64_t samplerCount = 0;
	uint64_t storageImageCount = 0;
	uint64_t stageResources = 0;
	for (const VkDescriptorSetLayoutBinding& layoutBinding : m_LayoutBindings)
	{
		stageResources += layoutBinding.descriptorCount;
		if (layoutBinding.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
		{
			storageImageCount += layoutBinding.descriptorCount;
		}
		if (layoutBinding.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
		{
			samplerCount += layoutBinding.descriptorCount;
		}
	}
	if (storageImageCount > limits.maxPerStageDescriptorStorageImages ||
		storageImageCount > limits.maxDescriptorSetStorageImages)
	{
		KG_LOGW(LM_RENDER, "Compute layout needs %llu storage images, device supports %u per stage and %u per set",
			(unsigned long long)storageImageCount, limits.maxPerStageDescriptorStorageImages, limits.maxDescriptorSetStorageImages);
		return false;
	}
	bool supported = samplerCount <= limits.maxDescriptorSetSamplers &&
		samplerCount <= limits.maxDescriptorSetSampledImages &&
		samplerCount <= limits.maxPerStageDescriptorSamplers &&
		samplerCount <= limits.maxPerStageDescriptorSampledImages &&
		stageResources <= limits.maxPerStageResources;
	if (!supported)
	{
		KG_LOGE(LM_RENDER, "Compute pipeline texture descriptor count %llu (total %llu) exceeds device limits",
			(unsigned long long)samplerCount, (unsigned long long)stageResources);
	}
	return supported;
}

bool KVulkanComputePipeline::CheckRuntimeSamplerBindingsReady() const
{
	if (!m_ComputeShader || m_ComputeShader->GetResourceState() != RS_DEVICE_LOADED)
	{
		return true;
	}
	for (const KShaderInformation::Texture& texture : m_ComputeShader->GetInformation().textures)
	{
		if (!texture.runtimeArray)
		{
			continue;
		}
		auto it = m_Bindings.find(texture.bindingIndex);
		if (it == m_Bindings.end() || it->second.type != BindingInfo::SAMPLER || it->second.image.images.empty())
		{
			return false;
		}
	}
	return true;
}

bool KVulkanComputePipeline::CreateLayout()
{
	uint32_t stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	m_LayoutBindings.clear();
	m_StaticWrites.clear();
	m_LayoutDescriptorCounts.clear();

	m_LayoutBindings.reserve(m_Bindings.size());

	for (auto& pair : m_Bindings)
	{
		uint32_t location = pair.first;
		BindingInfo& binding = pair.second;

		VkDescriptorType type = VK_DESCRIPTOR_TYPE_MAX_ENUM;
		VkWriteDescriptorSet newWrite = {};

		if (binding.type == BindingInfo::SAMPLER)
		{
			if (binding.image.images.empty())
			{
				return false;
			}
			type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
			newWrite = PopulateImageWrite(binding, VK_NULL_HANDLE, location);
		}
		else if (binding.type == BindingInfo::IMAGE)
		{
			if (binding.image.images.empty())
			{
				return false;
			}
			type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			newWrite = PopulateImageWrite(binding, VK_NULL_HANDLE, location);
		}
		else if (binding.type == BindingInfo::AS)
		{
			type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
			newWrite = PopulateTopdownASWrite(binding, VK_NULL_HANDLE, location);
		}
		else if (binding.type == BindingInfo::UNIFROM_BUFFER)
		{
			type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
			newWrite.descriptorCount = 1;
		}
		else if(binding.type == BindingInfo::STORAGE_BUFFER)
		{
			type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
			newWrite.descriptorCount = 1;
			if (!binding.dynamicWrite)
			{
				newWrite = PopulateStorageBufferWrite(binding, VK_NULL_HANDLE, location);
				if (newWrite.pBufferInfo->buffer == VK_NULL_HANDLE) return false;
			}
		}
		else if (binding.type == BindingInfo::DYNAMIC_UNIFROM_BUFFER)
		{
			type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
			// hack
			newWrite.descriptorCount = 1;
		}
		else
		{
			continue;
		}

		VkDescriptorSetLayoutBinding newBinding = KVulkanInitializer::CreateDescriptorSetLayoutBinding(type, stageFlags, location, newWrite.descriptorCount);

		m_LayoutBindings.push_back(newBinding);
		m_LayoutDescriptorCounts[location] = newWrite.descriptorCount;

		if (!binding.dynamicWrite)
		{
			m_StaticWrites.push_back(newWrite);
		}
	}

	if (!ValidateDescriptorLimits())
	{
		m_LayoutBindings.clear();
		m_StaticWrites.clear();
		m_LayoutDescriptorCounts.clear();
		return false;
	}

	VkDescriptorSetLayoutCreateInfo descriptorSetLayoutCI = {};
	descriptorSetLayoutCI.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	descriptorSetLayoutCI.pBindings = m_LayoutBindings.data();
	descriptorSetLayoutCI.bindingCount = (uint32_t)m_LayoutBindings.size();

	if (VK_CHECK_OOM(vkCreateDescriptorSetLayout(KVulkanGlobal::device, &descriptorSetLayoutCI, nullptr, &m_DescriptorLayout)) != VK_SUCCESS)
	{
		return false;
	}

	VkPipelineLayoutCreateInfo pipelineLayoutCI = {};
	pipelineLayoutCI.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipelineLayoutCI.setLayoutCount = 1;
	pipelineLayoutCI.pSetLayouts = &m_DescriptorLayout;

	if (VK_CHECK_OOM(vkCreatePipelineLayout(KVulkanGlobal::device, &pipelineLayoutCI, nullptr, &m_PipelineLayout)) != VK_SUCCESS) return false;
	m_DescriptorTicket = static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorManager().Create(m_DescriptorLayout, m_LayoutBindings, 1, 8, false);
	if (m_DescriptorTicket != nullptr)
	{
		m_LayoutDirty = false;
		return true;
	}
	return false;
}

bool KVulkanComputePipeline::CreatePipeline()
{
	KVulkanShader* vulkanShader = (KVulkanShader*)(*m_ComputeShader).get();
	VkPipelineShaderStageCreateInfo shaderCreateInfo = {};
	shaderCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	shaderCreateInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	shaderCreateInfo.module = vulkanShader->GetShaderModule();
	shaderCreateInfo.pSpecializationInfo = vulkanShader->GetSpecializationInfo();
	shaderCreateInfo.pName = "main";

	VkComputePipelineCreateInfo createInfo = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
	createInfo.layout = m_PipelineLayout;
	createInfo.stage = shaderCreateInfo;

	VkPipeline pipeline = VK_NULL_HANDLE;
	if (VK_CHECK_OOM(vkCreateComputePipelines(KVulkanGlobal::device, KVulkanGlobal::pipelineCache, 1, &createInfo, nullptr, &pipeline)) != VK_SUCCESS)
	{
		if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(KVulkanGlobal::device, pipeline, nullptr);
		KG_LOGE(LM_RENDER, "Compute pipeline creation failed <%s>", m_ComputeShader->GetPath());
		return false;
	}
	DestroyPipeline();
	m_Pipeline = pipeline;
	if (!m_Name.empty())
	{
		KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)m_Pipeline, VK_OBJECT_TYPE_PIPELINE, m_Name.c_str());
	}
	return true;
}

void KVulkanComputePipeline::DestroyDescriptorSet()
{
	if (m_DescriptorTicket)
	{
		static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorManager().Destroy(m_DescriptorTicket);
		m_DescriptorTicket = nullptr;
	}

	if (m_DescriptorLayout != VK_NULL_HANDEL)
	{
		vkDestroyDescriptorSetLayout(KVulkanGlobal::device, m_DescriptorLayout, nullptr);
		m_DescriptorLayout = VK_NULL_HANDEL;
	}

	if (m_PipelineLayout != VK_NULL_HANDEL)
	{
		vkDestroyPipelineLayout(KVulkanGlobal::device, m_PipelineLayout, nullptr);
		m_PipelineLayout = VK_NULL_HANDEL;
	}

	m_LayoutBindings.clear();
	m_StaticWrites.clear();
	m_LayoutDescriptorCounts.clear();
}

void KVulkanComputePipeline::DestroyPipeline()
{
	if (m_Pipeline != VK_NULL_HANDEL)
	{
		vkDestroyPipeline(KVulkanGlobal::device, m_Pipeline, nullptr);
		m_Pipeline = VK_NULL_HANDEL;
	}
}

bool KVulkanComputePipeline::Init(const char* szShader, const KShaderCompileEnvironment& env, bool async)
{
	UnInit();
	if (KRenderGlobal::ShaderManager.Acquire(ST_COMPUTE, szShader, env, m_ComputeShader, async))
	{
		bool hasDeferredSamplerArray = false;
		for (const auto& pair : m_Bindings)
		{
			if ((pair.second.type == BindingInfo::SAMPLER || pair.second.type == BindingInfo::IMAGE) &&
				pair.second.image.images.empty())
			{
				hasDeferredSamplerArray = true;
				break;
			}
		}
		if (hasDeferredSamplerArray)
		{
			m_LayoutDirty = true;
			SetDebugName(m_ComputeShader->GetPath());
			KRenderGlobal::PipelineManager.AddComputePipeline(this);
			return true;
		}
		if (CreateLayout())
		{
			SetDebugName(m_ComputeShader->GetPath());
			KRenderGlobal::PipelineManager.AddComputePipeline(this);
			if (async || EnsurePipeline())
			{
				return true;
			}
		}
	}
	UnInit();
	return false;
}

bool KVulkanComputePipeline::EnsurePipeline()
{
	if (!m_ComputeShader)
	{
		return false;
	}
	if (!m_LayoutDirty && m_Pipeline != VK_NULL_HANDLE && m_DescriptorLayout != VK_NULL_HANDEL && m_DescriptorTicket)
	{
		return true;
	}
	if (!m_ComputeShader->WaitForShaderModule())
	{
		return false;
	}
	if (!CheckRuntimeSamplerBindingsReady())
	{
		return false;
	}
	if (m_LayoutDirty || m_DescriptorLayout == VK_NULL_HANDEL || m_PipelineLayout == VK_NULL_HANDEL || !m_DescriptorTicket)
	{
		if (m_Pipeline != VK_NULL_HANDLE || m_DescriptorLayout != VK_NULL_HANDEL || m_PipelineLayout != VK_NULL_HANDEL)
		{
			KVulkanGlobal::DeviceWaitIdle(KVulkanGlobal::device);
		}
		DestroyPipeline();
		DestroyDescriptorSet();
		if (!CreateLayout())
		{
			return false;
		}
	}
	if (m_Pipeline == VK_NULL_HANDLE)
	{
		return CreatePipeline();
	}
	return true;
}

bool KVulkanComputePipeline::UnInit()
{
	KRenderGlobal::PipelineManager.RemoveComputePipeline(this);
	DestroyPipeline();
	DestroyDescriptorSet();
	m_LayoutDirty = false;
	m_ComputeShader.Release();
	return true;
}

namespace
{
	// Layout and descriptor types are fixed for the life of the descriptor ticket.
	// Compare actual values, never host pointers, padding or dynamic offsets.
	bool SameComputeDescriptors(KVulkanDescriptorPoolAllocatedSet& allocation,
		const std::vector<VkWriteDescriptorSet>& writes)
	{
		thread_local std::vector<uint64_t> values;
		values.clear();
		for (const auto& write : writes)
		{
			if (write.pNext || write.pTexelBufferView || (!write.pBufferInfo && !write.pImageInfo))
			{
				allocation.computeDescriptors.clear();
				return false;
			}
			values.push_back(write.dstBinding);
			values.push_back(write.dstArrayElement);
			values.push_back(write.descriptorCount);
			for (uint32_t i = 0; i < write.descriptorCount; ++i)
			{
				if (write.pBufferInfo)
				{
					const auto& info = write.pBufferInfo[i];
					values.push_back((uint64_t)info.buffer);
					values.push_back(info.offset);
					values.push_back(info.range);
				}
				else
				{
					const auto& info = write.pImageInfo[i];
					values.push_back((uint64_t)info.imageView);
					values.push_back((uint64_t)info.sampler);
					values.push_back(info.imageLayout);
				}
			}
		}
		const uint64_t generation = KVulkanGlobal::descriptorGeneration.load(std::memory_order_relaxed);
		if (allocation.computeGeneration == generation && allocation.computeDescriptors == values) return true;
		allocation.computeDescriptors = values;
		allocation.computeGeneration = generation;
		return false;
	}
}

bool KVulkanComputePipeline::UpdateDynamicWrite(KVulkanDescriptorPoolAllocatedSet& allocation, const KDynamicConstantBufferUsage* usage)
{
	VkDescriptorSet dstSet = allocation.set;
	std::vector<VkWriteDescriptorSet> dynamicWrites;
	dynamicWrites.reserve(m_Bindings.size());

	for (auto& pair : m_Bindings)
	{
		uint32_t location = pair.first;
		BindingInfo& binding = pair.second;

		if (!binding.dynamicWrite)
		{
			continue;
		}

		VkWriteDescriptorSet newWrite = {};

		if (binding.type == BindingInfo::SAMPLER)
		{
			newWrite = PopulateImageWrite(binding, dstSet, location);
		}
		else if (binding.type == BindingInfo::IMAGE)
		{
			newWrite = PopulateImageWrite(binding, dstSet, location);
		}
		else if (binding.type == BindingInfo::AS)
		{
			newWrite = PopulateTopdownASWrite(binding, dstSet, location);
		}
		else if (binding.type == BindingInfo::UNIFROM_BUFFER)
		{
			newWrite = PopulateUniformBufferWrite(binding, dstSet, location);
		}
		else if (binding.type == BindingInfo::STORAGE_BUFFER)
		{
			newWrite = PopulateStorageBufferWrite(binding, dstSet, location);
			if (newWrite.pBufferInfo->buffer == VK_NULL_HANDLE)
			{
				return false;
			}
		}
		else if (binding.type == BindingInfo::DYNAMIC_UNIFROM_BUFFER)
		{
			ASSERT_RESULT(usage && usage->binding == location);
			newWrite = PopulateDynamicUniformBufferWrite(binding, *usage, dstSet);
		}
		else
		{
			continue;
		}

		dynamicWrites.push_back(newWrite);
	}

	if (!dynamicWrites.empty())
	{
		const bool reuse = KRenderOptimizations::Get().descriptorCache && SameComputeDescriptors(allocation, dynamicWrites);
		if (KFrameProfile::Enabled())
		{
			++profile.updates;
			if (reuse) ++profile.reused;
		}
		if (reuse) return true;
		vkUpdateDescriptorSets(KVulkanGlobal::device, static_cast<uint32_t>(dynamicWrites.size()), dynamicWrites.data(), 0, nullptr);
	}

	return true;
}

// https://gpuopen.com/learn/vulkan-barriers-explained/
bool KVulkanComputePipeline::SetupBarrier(IKCommandBufferPtr buffer, bool input)
{
	KVulkanCommandBuffer* commandBuffer = static_cast<KVulkanCommandBuffer*>(buffer.get());
	VkCommandBuffer cmdBuf = commandBuffer->m_CommandBuffer;

	const bool prune = KRenderOptimizations::Get().pruneBarriers;
	bool covered = false;
	bool sampledDependency = false;
	std::vector<VkImageMemoryBarrier> imageBarriers;
	std::vector<VkBufferMemoryBarrier> buffBarriers;

	for (auto& pair : m_Bindings)
	{
		BindingInfo& binding = pair.second;

		if (input && !(binding.flags & COMPUTE_RESOURCE_IN))
		{
			continue;
		}
		if (!input && !(binding.flags & COMPUTE_RESOURCE_OUT))
		{
			continue;
		}

		for (size_t i = 0; i < binding.image.images.size(); ++i)
		{
			KVulkanFrameBuffer* vulkanFrameBuffer = static_cast<KVulkanFrameBuffer*>(binding.image.images[i].get());
			if (!vulkanFrameBuffer)
			{
				continue;
			}

			VkFormat format = vulkanFrameBuffer->GetForamt();
			VkImageAspectFlags flags = VK_IMAGE_ASPECT_COLOR_BIT;

			if (KVulkanHelper::HasDepthComponent(format))
			{
				flags = VK_IMAGE_ASPECT_DEPTH_BIT;
				if (KVulkanHelper::HasStencilComponent(format))
				{
					flags |= VK_IMAGE_ASPECT_STENCIL_BIT;
				}
			}

			VkImageSubresourceRange range = { flags, 0, vulkanFrameBuffer->GetMipmaps(), 0, VK_REMAINING_ARRAY_LAYERS };
			if (binding.type == BindingInfo::IMAGE)
			{
				range.baseMipLevel = binding.image.mipmap;
				range.levelCount = 1;
				range.layerCount = VK_REMAINING_ARRAY_LAYERS;
			}

			VkImageMemoryBarrier imgMemBarrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };

			if (binding.type == BindingInfo::IMAGE)
			{
				if (input)
				{
					imgMemBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
					imgMemBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
				}
				else
				{
					imgMemBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
					imgMemBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
				}
			}
			else if(binding.type == BindingInfo::SAMPLER)
			{
				imgMemBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
				imgMemBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			}

			imgMemBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			imgMemBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;

			const VkImageLayout barrierLayout = ResolveComputeImageLayout(binding.type == BindingInfo::IMAGE, vulkanFrameBuffer->GetImageLayout());

			// Read-only layouts cannot be storage outputs. Preserve the dependency on earlier
			// compute writes across layout transitions without re-declaring each sampled image writable.
			if (input && binding.type == BindingInfo::SAMPLER && barrierLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
			{
				sampledDependency = true;
				break;
			}
			imgMemBarrier.image = vulkanFrameBuffer->GetImage();
			imgMemBarrier.oldLayout = barrierLayout;
			imgMemBarrier.newLayout = barrierLayout;
			imgMemBarrier.subresourceRange = range;

			if (input && prune && commandBuffer->ComputeReadVisible(imgMemBarrier))
			{
				covered = true;
			}
			else
			{
				imageBarriers.push_back(imgMemBarrier);
			}
		}

		// All other input barriers here have the same shader-write -> shader-read scope,
		// unchanged layouts and no ownership transfer. A single memory barrier covers them.
		if (sampledDependency)
		{
			imageBarriers.clear();
			buffBarriers.clear();
			break;
		}

		if (binding.storage.buffer)
		{
			KVulkanStorageBuffer* vulkanStorageBuffer = static_cast<KVulkanStorageBuffer*>(binding.storage.buffer.get());

			VkBufferMemoryBarrier bufMemBarrier = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
			bufMemBarrier.size = vulkanStorageBuffer->GetBufferSize();
			bufMemBarrier.buffer = vulkanStorageBuffer->GetVulkanHandle();
			bufMemBarrier.offset = 0;

			if (input)
			{
				bufMemBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
				bufMemBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
			}
			else
			{
				bufMemBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
				bufMemBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
			}

			bufMemBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			bufMemBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;

			if (input && prune && commandBuffer->ComputeReadVisible(bufMemBarrier))
			{
				covered = true;
			}
			else
			{
				buffBarriers.push_back(bufMemBarrier);
			}
		}
	}

	// Keep execution-only barriers. Only elide an input dependency covered in full.
	const bool skip = covered && !sampledDependency && imageBarriers.empty() && buffBarriers.empty();
	if (input && KFrameProfile::Enabled())
	{
		++profile.inputs;
		if (skip) ++profile.covered;
	}
	if (skip) return true;
	VkPipelineStageFlags stageFlags = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
	VkMemoryBarrier sampled = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	sampled.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
	sampled.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cmdBuf, stageFlags, stageFlags, 0, sampledDependency ? 1u : 0u, sampledDependency ? &sampled : nullptr,
		(uint32_t)buffBarriers.size(), buffBarriers.data(), (uint32_t)imageBarriers.size(), imageBarriers.data());
	if (!input && prune)
	{
		commandBuffer->m_VisibleImages.swap(imageBarriers);
		commandBuffer->m_VisibleBuffers.swap(buffBarriers);
	}

	return true;
}

bool KVulkanComputePipeline::PreDispatch(IKCommandBufferPtr primaryBuffer, KVulkanDescriptorPoolAllocatedSet& allocation, const KDynamicConstantBufferUsage* usage)
{
	KVulkanCommandBuffer* commandBuffer = static_cast<KVulkanCommandBuffer*>(primaryBuffer.get());
	VkCommandBuffer cmdBuf = commandBuffer->m_CommandBuffer;

	uint32_t dynamicOffsets = 0;
	uint32_t dynamicBufferCount = 0;

	if (usage)
	{
		dynamicOffsets = (uint32_t)usage->offset;
		dynamicBufferCount = 1;
	}

	// Update the descriptor
	if (!UpdateDynamicWrite(allocation, usage)) return false;

	// Synchronize resources read or written by this dispatch.
	SetupBarrier(primaryBuffer, true);

	// Preparing for the compute shader
	vkCmdBindPipeline(cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, m_Pipeline);
	vkCmdBindDescriptorSets(cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, m_PipelineLayout, 0, 1, &allocation.set, dynamicBufferCount, &dynamicOffsets);
	return true;
}

void KVulkanComputePipeline::PostDispatch(IKCommandBufferPtr primaryBuffer)
{
	// Make compute writes visible to subsequent compute reads and writes.
	SetupBarrier(primaryBuffer, false);
}

bool KVulkanComputePipeline::Execute(IKCommandBufferPtr primaryBuffer, uint32_t groupX, uint32_t groupY, uint32_t groupZ, const KDynamicConstantBufferUsage* usage)
{
	if (primaryBuffer && EnsurePipeline())
	{
		auto allocation = Alloc();
		if (!allocation || !PreDispatch(primaryBuffer, *allocation, usage)) return false;

		// Dispatching the shader
		KVulkanCommandBuffer* commandBuffer = static_cast<KVulkanCommandBuffer*>(primaryBuffer.get());
		VkCommandBuffer cmdBuf = commandBuffer->m_CommandBuffer;
		{
			KVULKAN_COMPUTE_SCOPE(this);
			vkCmdDispatch(cmdBuf, groupX, groupY, groupZ);
		}

		PostDispatch(primaryBuffer);

		return true;
	}
	return false;
}

bool KVulkanComputePipeline::ExecuteIndirect(IKCommandBufferPtr primaryBuffer, IKStorageBufferPtr indirectBuffer, const KDynamicConstantBufferUsage* usage, uint64_t offset)
{
	if (!indirectBuffer || !indirectBuffer->IsIndirect() || (offset & 3u) != 0u ||
		offset > indirectBuffer->GetBufferSize() || indirectBuffer->GetBufferSize() - offset < sizeof(VkDispatchIndirectCommand))
	{
		return false;
	}
	if (primaryBuffer && EnsurePipeline())
	{
		auto allocation = Alloc();
		if (!allocation || !PreDispatch(primaryBuffer, *allocation, usage)) return false;

		// Dispatching the shader
		KVulkanCommandBuffer* commandBuffer = static_cast<KVulkanCommandBuffer*>(primaryBuffer.get());
		VkCommandBuffer cmdBuf = commandBuffer->m_CommandBuffer;

		KVulkanStorageBuffer* storageBuffer = static_cast<KVulkanStorageBuffer*>(indirectBuffer.get());
		VkBuffer indirectBuf = storageBuffer->GetVulkanHandle();
		VkDeviceSize indirectSize = storageBuffer->GetBufferSize();

		// Setup the indirect buffer barrier
		KVulkanInitializer::TransitionBufferCmdBuffer(indirectBuf, indirectSize,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
			VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT, cmdBuf);

		{
			KVULKAN_COMPUTE_SCOPE(this);
			vkCmdDispatchIndirect(cmdBuf, indirectBuf, offset);
		}

		PostDispatch(primaryBuffer);

		return true;
	}
	return false;
}

bool KVulkanComputePipeline::Reload(bool reloadShader)
{
	if (m_ComputeShader)
	{
		if (reloadShader)
		{
			KRenderGlobal::ShaderManager.ClearSourceCache();
			if (!m_ComputeShader->Reload()) return false;
		}
		if (!m_ComputeShader->WaitForShaderModule()) return false;
		if (!CheckRuntimeSamplerBindingsReady()) return true;
		DestroyPipeline();
		return EnsurePipeline();
	}
	return false;
}

bool KVulkanComputePipeline::DebugDump()
{
	if (m_ComputeShader)
	{
		return m_ComputeShader->DebugDump();
	}
	return false;
}

bool KVulkanComputePipeline::SetDebugName(const char* name)
{
	if (name)
	{
		m_Name = name;
		if (m_Pipeline != VK_NULL_HANDLE)
		{
			KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)m_Pipeline, VK_OBJECT_TYPE_PIPELINE, name);
		}
		return true;
	}
	return false;
}