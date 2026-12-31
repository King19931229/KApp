#pragma once
#include "KVulkanConfig.h"
#include <cstdint>

#ifdef VK_EXT_descriptor_buffer
#include <mutex>
#include <vector>

class KVulkanDescriptorBuffer
{
public:
	struct Range
	{
		VkDeviceAddress address = 0;
		uint8_t* mapped = nullptr;
		VkDeviceSize next = 0;
		VkDeviceSize end = 0;
	};

	bool Supported() const { return m_Device != VK_NULL_HANDLE; }
	bool Init(VkPhysicalDevice physicalDevice, VkDevice device, bool robustBufferAccess);
	void UnInit();
	void Recycle(uint64_t completedFrame);
	bool SupportsSamplerArray();
	VkDeviceSize GetLayoutStride(VkDescriptorSetLayout layout);
	VkDeviceSize GetBindingOffset(VkDescriptorSetLayout layout, uint32_t binding);
	Range Reserve(uint64_t frame, VkDeviceSize size);
	void Bind(VkCommandBuffer commandBuffer, VkDeviceAddress address);
	void SetOffset(VkCommandBuffer commandBuffer, VkPipelineLayout layout, VkDeviceSize offset);
	void WriteUniform(uint8_t* destination, VkDeviceAddress address, VkDeviceSize range);
	void WriteSampler(uint8_t* destination, uint32_t index, const VkDescriptorImageInfo& image);
private:
	struct Page
	{
		VkBuffer buffer = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		Range range;
		uint64_t frame = UINT64_MAX;
	};

	VkPhysicalDevice m_PhysicalDevice = VK_NULL_HANDLE;
	VkDevice m_Device = VK_NULL_HANDLE;
	VkPhysicalDeviceDescriptorBufferPropertiesEXT m_Properties{};
	size_t m_UniformSize = 0;
	std::vector<Page> m_Pages;
	std::mutex m_PagesLock;
	PFN_vkGetDescriptorSetLayoutSizeEXT m_GetLayoutSize = nullptr;
	PFN_vkGetDescriptorSetLayoutBindingOffsetEXT m_GetBindingOffset = nullptr;
	PFN_vkGetDescriptorEXT m_GetDescriptor = nullptr;
	PFN_vkCmdBindDescriptorBuffersEXT m_BindBuffers = nullptr;
	PFN_vkCmdSetDescriptorBufferOffsetsEXT m_SetOffsets = nullptr;

	VkDeviceSize m_MaxPages = 0;

	VkDeviceSize Align(VkDeviceSize size) const;
	void DestroyPage(const Page& page);
	bool AddPage();
	bool CreatePage(Page& page);
};
#endif
