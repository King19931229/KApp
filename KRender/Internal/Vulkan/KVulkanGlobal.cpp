#include "KVulkanGlobal.h"
#include "KBase/Publish/KWaitTrace.h"
#include <mutex>

namespace KVulkanGlobal
{
	// Different wrappers can refer to the same VkQueue.
	static std::mutex queueMutex;
	std::atomic<uint64_t> descriptorGeneration{ 1 };

	VkResult QueueSubmit(VkQueue queue, uint32_t submitCount, const VkSubmitInfo* submits, VkFence fence,
		uint64_t* submissionId)
	{
		std::lock_guard<std::mutex> lock(queueMutex);
		const VkResult result = vkQueueSubmit(queue, submitCount, submits, fence);
		const auto kind = KWaitTrace::Kind::GpuSubmission;
		const uint64_t id = KWaitTrace::QueueOperation(kind, (uint64_t)queue, (uint64_t)fence, result);
		if (submissionId)
		{
			*submissionId = result == VK_SUCCESS ? id : 0;
		}
		if (id && result == VK_SUCCESS)
		{
			for (uint32_t index = 0; index < submitCount; ++index)
			{
				const VkSubmitInfo& submit = submits[index];
				for (uint32_t i = 0; i < submit.waitSemaphoreCount; ++i)
				{
					KWaitTrace::Semaphore(kind, id, (uint64_t)submit.pWaitSemaphores[i], index, false);
				}
				for (uint32_t i = 0; i < submit.signalSemaphoreCount; ++i)
				{
					KWaitTrace::Semaphore(kind, id, (uint64_t)submit.pSignalSemaphores[i], index, true);
				}
			}
		}
		return KVulkanCheckOOM(result, "vkQueueSubmit", __FILE__, __LINE__);
	}

	VkResult QueuePresent(VkQueue queue, const VkPresentInfoKHR* presentInfo)
	{
		std::lock_guard<std::mutex> lock(queueMutex);
		const VkResult result = vkQueuePresentKHR(queue, presentInfo);
		const auto kind = KWaitTrace::Kind::GpuPresent;
		const uint64_t id = KWaitTrace::QueueOperation(kind, (uint64_t)queue, 0, result);
		if (id)
		{
			for (uint32_t i = 0; i < presentInfo->waitSemaphoreCount; ++i)
			{
				KWaitTrace::Semaphore(kind, id, (uint64_t)presentInfo->pWaitSemaphores[i], 0, false);
			}
		}
		return KVulkanCheckOOM(result, "vkQueuePresentKHR", __FILE__, __LINE__);
	}

	VkResult WaitForFence(VkFence fence, uint64_t timeout, uint64_t submissionId)
	{
		KWaitTrace::WaitScope trace;
		trace.Begin({KWaitTrace::Kind::GpuFence, (uint64_t)fence, "Vulkan fence", "GPU"}, submissionId);
		const VkResult result = vkWaitForFences(device, 1, &fence, VK_TRUE, timeout);
		trace.End(result);
		return KVulkanCheckOOM(result, "vkWaitForFences", __FILE__, __LINE__);
	}

	VkResult AcquireNextImage(VkSwapchainKHR swapchain, VkSemaphore semaphore, uint32_t* imageIndex)
	{
		KWaitTrace::WaitScope trace;
		const auto kind = KWaitTrace::Kind::Swapchain;
		const uint64_t id = trace.Begin({kind, (uint64_t)swapchain, "Acquire swapchain image", "WSI"});
		const VkResult result = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, semaphore, VK_NULL_HANDLE, imageIndex);
		trace.End(result);
		if (id && semaphore != VK_NULL_HANDLE && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR))
		{
			KWaitTrace::Semaphore(kind, id, (uint64_t)semaphore, 0, true);
		}
		return KVulkanCheckOOM(result, "vkAcquireNextImageKHR", __FILE__, __LINE__);
	}

	VkResult DeviceWaitIdle(VkDevice device)
	{
		std::lock_guard<std::mutex> lock(queueMutex);
		KWaitTrace::WaitScope trace;
		trace.Begin({KWaitTrace::Kind::GpuDevice, (uint64_t)device, "Device idle", "GPU"});
		const VkResult result = vkDeviceWaitIdle(device);
		trace.End(result);
		return KVulkanCheckOOM(result, "vkDeviceWaitIdle", __FILE__, __LINE__);
	}

	std::vector<uint32_t> resourceSharingFamilyIndices;
	bool deviceReady = false;
	bool supportMirrorClamp = false;
	bool supportRaytrace = false;
	bool supportNVMeshShader = false;
	bool supportKHRMeshShader = false;
	bool supportDebugMarker = false;

	bool hashDescriptorUpdate = false;

	VkInstance instance = VK_NULL_HANDLE;
	VkDevice device = VK_NULL_HANDLE;
	VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
	VkCommandPool graphicsCommandPool = VK_NULL_HANDLE;
#ifdef VK_KHR_dynamic_rendering
	PFN_vkCmdBeginRenderingKHR beginRendering = nullptr;
	PFN_vkCmdEndRenderingKHR endRendering = nullptr;
#endif
	VkPipelineCache pipelineCache = VK_NULL_HANDLE;
 
	VkPhysicalDeviceProperties deviceProperties = {};
	VkPhysicalDeviceFeatures deviceFeatures = {};

	VkDeviceSize scratchAddressAlignment = 1;
	VkPhysicalDeviceRayTracingPipelinePropertiesKHR  rayTracingPipelineProperties = {};
	VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructureFeatures = {};
	VkPhysicalDeviceMeshShaderPropertiesNV nvMeshShaderProperties = {};
	VkPhysicalDeviceMeshShaderPropertiesEXT extMeshShaderProperties = {};

	PFN_vkGetBufferDeviceAddressKHR vkGetBufferDeviceAddressKHR = VK_NULL_HANDLE;
	PFN_vkCreateAccelerationStructureKHR vkCreateAccelerationStructureKHR = VK_NULL_HANDLE;
	PFN_vkDestroyAccelerationStructureKHR vkDestroyAccelerationStructureKHR = VK_NULL_HANDLE;
	PFN_vkGetAccelerationStructureBuildSizesKHR vkGetAccelerationStructureBuildSizesKHR = VK_NULL_HANDLE;
	PFN_vkGetAccelerationStructureDeviceAddressKHR vkGetAccelerationStructureDeviceAddressKHR = VK_NULL_HANDLE;
	PFN_vkBuildAccelerationStructuresKHR vkBuildAccelerationStructuresKHR = VK_NULL_HANDLE;
	PFN_vkCmdBuildAccelerationStructuresKHR vkCmdBuildAccelerationStructuresKHR = VK_NULL_HANDLE;
	PFN_vkCmdTraceRaysKHR vkCmdTraceRaysKHR = VK_NULL_HANDLE;
	PFN_vkGetRayTracingShaderGroupHandlesKHR vkGetRayTracingShaderGroupHandlesKHR = VK_NULL_HANDLE;
	PFN_vkCreateRayTracingPipelinesKHR vkCreateRayTracingPipelinesKHR = VK_NULL_HANDLE;

	PFN_vkCmdDrawMeshTasksNV vkCmdDrawMeshTasksNV = VK_NULL_HANDEL;
	PFN_vkCmdDrawMeshTasksIndirectNV vkCmdDrawMeshTasksIndirectNV = VK_NULL_HANDEL;

	PFN_vkCmdDrawMeshTasksEXT vkCmdDrawMeshTasksEXT = VK_NULL_HANDEL;
	PFN_vkCmdDrawMeshTasksIndirectEXT vkCmdDrawMeshTasksIndirectEXT = VK_NULL_HANDEL;

	PFN_vkCmdSetCheckpointNV vkCmdSetCheckpointNV = VK_NULL_HANDEL;
	PFN_vkGetQueueCheckpointDataNV vkGetQueueCheckpointDataNV = VK_NULL_HANDEL;

	PFN_vkDebugMarkerSetObjectTagEXT vkDebugMarkerSetObjectTag = VK_NULL_HANDLE;
	PFN_vkDebugMarkerSetObjectNameEXT vkDebugMarkerSetObjectName = VK_NULL_HANDLE;
	PFN_vkCmdDebugMarkerBeginEXT vkCmdDebugMarkerBegin = VK_NULL_HANDLE;
	PFN_vkCmdDebugMarkerEndEXT vkCmdDebugMarkerEnd = VK_NULL_HANDLE;
	PFN_vkCmdDebugMarkerInsertEXT vkCmdDebugMarkerInsert = VK_NULL_HANDLE;

	PFN_vkSetDebugUtilsObjectTagEXT vkSetDebugUtilsObjectTag = VK_NULL_HANDLE;
	PFN_vkSetDebugUtilsObjectNameEXT vkSetDebugUtilsObjectName = VK_NULL_HANDLE;
	PFN_vkCmdBeginDebugUtilsLabelEXT vkCmdBeginDebugUtilsLabel = VK_NULL_HANDLE;
	PFN_vkCmdEndDebugUtilsLabelEXT vkCmdEndDebugUtilsLabel = VK_NULL_HANDLE;
	PFN_vkCmdInsertDebugUtilsLabelEXT vkCmdInsertDebugUtilsLabel = VK_NULL_HANDLE;

	std::vector<uint32_t> graphicsFamilyIndices = {};
	std::vector<uint32_t> computeFamilyIndices = {};
	std::vector<uint32_t> transferFamilyIndices = {};

	std::vector<VkQueue> graphicsQueues = {};
	std::vector<VkQueue> computeQueues = {};
	std::vector<VkQueue> transferQueues = {};
	VkQueue presentQueue = VK_NULL_HANDLE;
}
