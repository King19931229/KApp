#pragma once

#include "KVulkanConfig.h"
#include <vector>
#include <atomic>

namespace KVulkanGlobal
{
	extern bool deviceReady;
	extern bool supportMirrorClamp;
	extern bool supportRaytrace;
	extern bool supportNVMeshShader;
	extern bool supportKHRMeshShader;
	extern bool supportDebugMarker;

	extern bool hashDescriptorUpdate;

	// Handle values can be recycled after destroying a descriptor resource.
	extern std::atomic<uint64_t> descriptorGeneration;
	inline void InvalidateComputeDescriptors()
	{
		descriptorGeneration.fetch_add(1, std::memory_order_relaxed);
	}

	extern VkInstance instance;
	extern VkDevice device;
	extern VkPhysicalDevice physicalDevice;
	extern VkCommandPool graphicsCommandPool;
#ifdef VK_KHR_dynamic_rendering
	extern PFN_vkCmdBeginRenderingKHR beginRendering;
	extern PFN_vkCmdEndRenderingKHR endRendering;
#endif
	extern VkPipelineCache pipelineCache;

	extern std::vector<uint32_t> graphicsFamilyIndices;
	extern std::vector<uint32_t> computeFamilyIndices;
	extern std::vector<uint32_t> transferFamilyIndices;
	extern std::vector<uint32_t> resourceSharingFamilyIndices;

	extern std::vector<VkQueue> graphicsQueues;
	extern std::vector<VkQueue> computeQueues;
	extern std::vector<VkQueue> transferQueues;

	extern VkQueue presentQueue;

	VkResult QueueSubmit(VkQueue queue, uint32_t submitCount, const VkSubmitInfo* submits, VkFence fence,
		uint64_t* submissionId = nullptr);
	VkResult QueuePresent(VkQueue queue, const VkPresentInfoKHR* presentInfo);
	VkResult WaitForFence(VkFence fence, uint64_t timeout, uint64_t submissionId);
	VkResult AcquireNextImage(VkSwapchainKHR swapchain, VkSemaphore semaphore, uint32_t* imageIndex);
	VkResult DeviceWaitIdle(VkDevice device);

	extern VkPhysicalDeviceProperties deviceProperties;
	extern VkPhysicalDeviceFeatures deviceFeatures;

	extern VkDeviceSize scratchAddressAlignment;
	extern VkPhysicalDeviceRayTracingPipelinePropertiesKHR  rayTracingPipelineProperties;
	extern VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructureFeatures;
	extern VkPhysicalDeviceMeshShaderPropertiesNV nvMeshShaderProperties;
	extern VkPhysicalDeviceMeshShaderPropertiesEXT extMeshShaderProperties;

	// Function pointers for ray tracing
	extern PFN_vkGetBufferDeviceAddressKHR vkGetBufferDeviceAddressKHR;
	extern PFN_vkCreateAccelerationStructureKHR vkCreateAccelerationStructureKHR;
	extern PFN_vkDestroyAccelerationStructureKHR vkDestroyAccelerationStructureKHR;
	extern PFN_vkGetAccelerationStructureBuildSizesKHR vkGetAccelerationStructureBuildSizesKHR;
	extern PFN_vkGetAccelerationStructureDeviceAddressKHR vkGetAccelerationStructureDeviceAddressKHR;
	extern PFN_vkBuildAccelerationStructuresKHR vkBuildAccelerationStructuresKHR;
	extern PFN_vkCmdBuildAccelerationStructuresKHR vkCmdBuildAccelerationStructuresKHR;
	extern PFN_vkCmdTraceRaysKHR vkCmdTraceRaysKHR;
	extern PFN_vkGetRayTracingShaderGroupHandlesKHR vkGetRayTracingShaderGroupHandlesKHR;
	extern PFN_vkCreateRayTracingPipelinesKHR vkCreateRayTracingPipelinesKHR;

	// Function pointers for mesh shader
	extern PFN_vkCmdDrawMeshTasksNV vkCmdDrawMeshTasksNV;
	extern PFN_vkCmdDrawMeshTasksIndirectNV vkCmdDrawMeshTasksIndirectNV;

	extern PFN_vkCmdDrawMeshTasksEXT vkCmdDrawMeshTasksEXT;
	extern PFN_vkCmdDrawMeshTasksIndirectEXT vkCmdDrawMeshTasksIndirectEXT;

	// Function pointers for nsight
	extern PFN_vkCmdSetCheckpointNV vkCmdSetCheckpointNV;
	extern PFN_vkGetQueueCheckpointDataNV vkGetQueueCheckpointDataNV;

	// Function pointers for debug marker
	extern PFN_vkDebugMarkerSetObjectTagEXT vkDebugMarkerSetObjectTag;
	extern PFN_vkDebugMarkerSetObjectNameEXT vkDebugMarkerSetObjectName;
	extern PFN_vkCmdDebugMarkerBeginEXT vkCmdDebugMarkerBegin;
	extern PFN_vkCmdDebugMarkerEndEXT vkCmdDebugMarkerEnd;
	extern PFN_vkCmdDebugMarkerInsertEXT vkCmdDebugMarkerInsert;

	// https://www.khronos.org/registry/vulkan/specs/1.3-extensions/man/html/VK_EXT_debug_utils.html
	extern PFN_vkSetDebugUtilsObjectTagEXT vkSetDebugUtilsObjectTag;
	extern PFN_vkSetDebugUtilsObjectNameEXT vkSetDebugUtilsObjectName;
	extern PFN_vkCmdBeginDebugUtilsLabelEXT vkCmdBeginDebugUtilsLabel;
	extern PFN_vkCmdEndDebugUtilsLabelEXT vkCmdEndDebugUtilsLabel;
	extern PFN_vkCmdInsertDebugUtilsLabelEXT vkCmdInsertDebugUtilsLabel;
}
