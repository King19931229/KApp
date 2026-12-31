#include "KVulkanDescriptorBuffer.h"

#ifdef VK_EXT_descriptor_buffer
#include "KVulkanHelper.h"
#include <algorithm>

namespace
{
	constexpr VkDeviceSize PageBytes = 2 * 1024 * 1024;
	constexpr VkDeviceSize ChunkBytes = 16 * 1024;
	constexpr VkBufferUsageFlags DescriptorUsage =
		VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT;
}

VkDeviceSize KVulkanDescriptorBuffer::Align(VkDeviceSize size) const
{
	const VkDeviceSize alignment = m_Properties.descriptorBufferOffsetAlignment;
	return (size + alignment - 1) & ~(alignment - 1);
}

void KVulkanDescriptorBuffer::DestroyPage(const Page& page)
{
	if (page.range.mapped) vkUnmapMemory(m_Device, page.memory);
	if (page.buffer) vkDestroyBuffer(m_Device, page.buffer, nullptr);
	if (page.memory) vkFreeMemory(m_Device, page.memory, nullptr);
}

bool KVulkanDescriptorBuffer::AddPage()
{
	if (m_Pages.size() >= m_MaxPages) return false;
	m_Pages.emplace_back();
	if (CreatePage(m_Pages.back())) return true;
	DestroyPage(m_Pages.back());
	m_Pages.pop_back();
	return false;
}

bool KVulkanDescriptorBuffer::CreatePage(Page& page)
{
	VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	bufferInfo.size = PageBytes;
	bufferInfo.usage = DescriptorUsage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
	VkBuffer buffer = VK_NULL_HANDLE;
	if (vkCreateBuffer(m_Device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS) return false;
	page.buffer = buffer;

	VkMemoryRequirements requirements{};
	vkGetBufferMemoryRequirements(m_Device, page.buffer, &requirements);
	uint32_t memoryType = 0;
	const auto required = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	if (!KVulkanHelper::FindMemoryType(m_PhysicalDevice, requirements.memoryTypeBits, required,
		VK_MEMORY_PROPERTY_HOST_CACHED_BIT, memoryType, 0))
	{
		return false;
	}

	VkMemoryDedicatedAllocateInfo dedicated{ VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO };
	dedicated.buffer = page.buffer;
	VkMemoryAllocateFlagsInfo flags{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, &dedicated };
	flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
	VkMemoryAllocateInfo allocation{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags };
	allocation.memoryTypeIndex = memoryType;
	allocation.allocationSize = requirements.size;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	if (vkAllocateMemory(m_Device, &allocation, nullptr, &memory) != VK_SUCCESS) return false;
	page.memory = memory;
	if (vkBindBufferMemory(m_Device, page.buffer, page.memory, 0) != VK_SUCCESS) return false;

	void* mapped = nullptr;
	if (vkMapMemory(m_Device, page.memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) return false;
	page.range.mapped = static_cast<uint8_t*>(mapped);
	VkBufferDeviceAddressInfo addressInfo{ VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
	addressInfo.buffer = page.buffer;
	page.range.address = vkGetBufferDeviceAddress(m_Device, &addressInfo);
	page.range.end = PageBytes;
	return page.range.address && page.range.address % m_Properties.descriptorBufferOffsetAlignment == 0;
}

bool KVulkanDescriptorBuffer::Init(VkPhysicalDevice newPhysicalDevice, VkDevice newDevice, bool robustBufferAccess)
{
	m_Properties = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT };
	VkPhysicalDeviceProperties2 deviceProperties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &m_Properties };
	vkGetPhysicalDeviceProperties2(newPhysicalDevice, &deviceProperties);
	if (!m_Properties.descriptorBufferOffsetAlignment || Align(PageBytes) != PageBytes ||
		PageBytes > m_Properties.maxSamplerDescriptorBufferRange || PageBytes > m_Properties.maxResourceDescriptorBufferRange ||
		m_Properties.maxDescriptorBufferBindings == 0 || m_Properties.maxSamplerDescriptorBufferBindings == 0 ||
		m_Properties.maxResourceDescriptorBufferBindings == 0)
	{
		return false;
	}

	m_MaxPages = std::min({ m_Properties.samplerDescriptorBufferAddressSpaceSize,
		m_Properties.resourceDescriptorBufferAddressSpaceSize, m_Properties.descriptorBufferAddressSpaceSize }) / PageBytes;
	m_UniformSize = robustBufferAccess ? m_Properties.robustUniformBufferDescriptorSize : m_Properties.uniformBufferDescriptorSize;
	m_GetLayoutSize = reinterpret_cast<PFN_vkGetDescriptorSetLayoutSizeEXT>(vkGetDeviceProcAddr(newDevice, "vkGetDescriptorSetLayoutSizeEXT"));
	m_GetBindingOffset = reinterpret_cast<PFN_vkGetDescriptorSetLayoutBindingOffsetEXT>(vkGetDeviceProcAddr(newDevice, "vkGetDescriptorSetLayoutBindingOffsetEXT"));
	m_GetDescriptor = reinterpret_cast<PFN_vkGetDescriptorEXT>(vkGetDeviceProcAddr(newDevice, "vkGetDescriptorEXT"));
	m_BindBuffers = reinterpret_cast<PFN_vkCmdBindDescriptorBuffersEXT>(vkGetDeviceProcAddr(newDevice, "vkCmdBindDescriptorBuffersEXT"));
	m_SetOffsets = reinterpret_cast<PFN_vkCmdSetDescriptorBufferOffsetsEXT>(vkGetDeviceProcAddr(newDevice, "vkCmdSetDescriptorBufferOffsetsEXT"));
	if (!m_UniformSize || !m_Properties.combinedImageSamplerDescriptorSize ||
		!m_GetLayoutSize || !m_GetBindingOffset || !m_GetDescriptor || !m_BindBuffers || !m_SetOffsets)
	{
		return false;
	}

	m_PhysicalDevice = newPhysicalDevice;
	m_Device = newDevice;
	if (AddPage()) return true;
	UnInit();
	return false;
}

void KVulkanDescriptorBuffer::UnInit()
{
	for (const Page& page : m_Pages) DestroyPage(page);
	m_Pages.clear();
	m_Device = VK_NULL_HANDLE;
	m_PhysicalDevice = VK_NULL_HANDLE;
}

void KVulkanDescriptorBuffer::Recycle(uint64_t completedFrame)
{
	if (!Supported()) return;
	std::lock_guard<std::mutex> lock(m_PagesLock);
	for (Page& page : m_Pages)
	{
		if (page.frame <= completedFrame)
		{
			page.frame = UINT64_MAX;
			page.range.next = 0;
		}
	}
}

bool KVulkanDescriptorBuffer::SupportsSamplerArray()
{
	return m_Properties.combinedImageSamplerDescriptorSingleArray == VK_TRUE;
}

VkDeviceSize KVulkanDescriptorBuffer::GetLayoutStride(VkDescriptorSetLayout layout)
{
	VkDeviceSize size = 0;
	m_GetLayoutSize(m_Device, layout, &size);
	return size <= PageBytes ? Align(size) : 0;
}

VkDeviceSize KVulkanDescriptorBuffer::GetBindingOffset(VkDescriptorSetLayout layout, uint32_t binding)
{
	VkDeviceSize offset = 0;
	m_GetBindingOffset(m_Device, layout, binding, &offset);
	return offset;
}

KVulkanDescriptorBuffer::Range KVulkanDescriptorBuffer::Reserve(uint64_t frame, VkDeviceSize size)
{
	const VkDeviceSize chunkSize = std::max(Align(ChunkBytes), size);
	assert(chunkSize <= PageBytes);
	std::lock_guard<std::mutex> lock(m_PagesLock);
	Page* available = nullptr;
	for (Page& page : m_Pages)
	{
		if (page.frame == frame && chunkSize <= page.range.end - page.range.next)
		{
			available = &page;
			break;
		}
		if (!available && page.frame == UINT64_MAX) available = &page;
	}
	if (!available)
	{
		if (!AddPage()) return {};
		available = &m_Pages.back();
	}
	available->frame = frame;
	Range range = available->range;
	range.end = range.next + chunkSize;
	available->range.next = range.end;
	return range;
}

void KVulkanDescriptorBuffer::Bind(VkCommandBuffer commandBuffer, VkDeviceAddress address)
{
	VkDescriptorBufferBindingInfoEXT info{ VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT };
	info.address = address;
	info.usage = DescriptorUsage;
	m_BindBuffers(commandBuffer, 1, &info);
}

void KVulkanDescriptorBuffer::SetOffset(VkCommandBuffer commandBuffer, VkPipelineLayout layout, VkDeviceSize offset)
{
	const uint32_t index = 0;
	m_SetOffsets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &index, &offset);
}

void KVulkanDescriptorBuffer::WriteUniform(uint8_t* destination, VkDeviceAddress address, VkDeviceSize range)
{
	VkDescriptorAddressInfoEXT uniform{ VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT };
	uniform.address = address;
	uniform.range = range;
	VkDescriptorGetInfoEXT info{ VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT };
	info.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	info.data.pUniformBuffer = &uniform;
	m_GetDescriptor(m_Device, &info, m_UniformSize, destination);
}

void KVulkanDescriptorBuffer::WriteSampler(uint8_t* destination, uint32_t index, const VkDescriptorImageInfo& image)
{
	VkDescriptorGetInfoEXT info{ VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT };
	info.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	info.data.pCombinedImageSampler = &image;
	const size_t size = m_Properties.combinedImageSamplerDescriptorSize;
	m_GetDescriptor(m_Device, &info, size, destination + index * size);
}
#endif
