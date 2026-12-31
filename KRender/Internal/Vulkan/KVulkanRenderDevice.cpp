#include "KVulkanRenderDevice.h"
#include "KVulkanPipelineCache.h"
#include "Internal/KRenderOptimizations.h"

#include "KVulkanShader.h"
#include "KVulkanBuffer.h"
#include "KVulkanAccelerationStructure.h"
#include "KVulkanRayTracePipeline.h"
#include "KVulkanTexture.h"
#include "KVulkanSampler.h"
#include "KVulkanRenderTarget.h"
#include "KVulkanPipeline.h"
#include "KVulkanPipelineLayout.h"
#include "KVulkanCommandBuffer.h"
#include "KVulkanQuery.h"
#include "KVulkanRenderPass.h"
#include "KVulkanComputePipeline.h"
#include "KVulkanQueue.h"
#include "KVulkanDebug.h"

#include "KVulkanUIOverlay.h"
#include "KVulkanGlobal.h"
#include "KVulkanHeapAllocator.h"
#include "Internal/Window/KHeadlessSwapChain.h"

#include "KBase/Interface/IKLog.h"
#include <cstdlib>
#include <cstring>

#if defined(_WIN32) && defined(_DEBUG)
#define USE_VALIDAION_LAYER 0
#else
#define USE_VALIDAION_LAYER 0
#endif

// Enables the Nsight Aftermath code instrumentation for GPU crash dump creation.
#ifdef _WIN64
#define USE_NSIGHT_AFTERMATH 0
#else
#define USE_NSIGHT_AFTERMATH 0
#endif

#if defined(USE_NSIGHT_AFTERMATH)
#if VK_HEADER_VERSION < 135
#error Minimum requirement for the Aftermath application integration is the Vulkan 1.2.135 SDK
#endif
#include "NsightAftermathGpuCrashTracker.h"
#endif

#include <algorithm>
#include <set>
#include <functional>

//-------------------- Extensions --------------------//
const char* DEVICE_DEFAULT_EXTENSIONS[] =
{
	VK_KHR_SWAPCHAIN_EXTENSION_NAME,
#ifndef VK_API_VERSION_1_2
	VK_EXT_SHADER_SUBGROUP_BALLOT_EXTENSION_NAME,
	VK_EXT_SHADER_SUBGROUP_VOTE_EXTENSION_NAME
#endif
};

const char* DEVICE_ADDRESS_EXTENSIONS[] =
{
	VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME
};

const char* DEVICE_NV_AFTERMATCH_EXTENSIONS[] =
{
	// Required by Nvidia Aftermatch
	VK_NV_DEVICE_DIAGNOSTICS_CONFIG_EXTENSION_NAME,
	VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME
};

#ifndef VK_USE_DEBUG_UTILS_AS_DEBUG_MARKER
const char* DEBUG_MARKER_EXTENSIONS[] =
{
	VK_EXT_DEBUG_MARKER_EXTENSION_NAME
};
#endif

const char* DEVICE_RAYTRACE_EXTENSIONS[] =
{
	// Required by VK_KHR_acceleration_structure
	VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
	// Required by Ray Tracing
	VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
	VK_KHR_RAY_QUERY_EXTENSION_NAME,
	VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
};

// Vulkan 1.1 dependencies shared by KHR ray tracing and EXT mesh shaders.
const char* DEVICE_SPIRV_14_EXTENSIONS[] =
{
	VK_KHR_SPIRV_1_4_EXTENSION_NAME,
	VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME
};

const char* SHADER_DEBUG_MESHSHADER_EXTENSIONS[] =
{
	VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME
};

//-------------------- Validation Layer --------------------//
const char* KHRONOS_VALIDATION_LAYERS[] =
{
	"VK_LAYER_KHRONOS_validation",
};

const char* LUNARG_GOOGLE_VALIDATION_LAYERS[] =
{
	"VK_LAYER_LUNARG_core_validation",
	"VK_LAYER_LUNARG_object_tracker",
	"VK_LAYER_LUNARG_parameter_validation",
	"VK_LAYER_GOOGLE_threading",
	"VK_LAYER_GOOGLE_unique_objects"
};

struct ValidationLayerCandidate
{
	const char** layers;
	uint32_t arraySize;
};

ValidationLayerCandidate VALIDATION_LAYER_CANDIDATE[] =
{
	{KHRONOS_VALIDATION_LAYERS, ARRAY_SIZE(KHRONOS_VALIDATION_LAYERS)},
	{LUNARG_GOOGLE_VALIDATION_LAYERS, ARRAY_SIZE(LUNARG_GOOGLE_VALIDATION_LAYERS)},
};

static void PopulateDebugUtilsMessengerCreateInfo(VkDebugUtilsMessengerCreateInfoEXT& createInfo, PFN_vkDebugUtilsMessengerCallbackEXT pCallBack)
{
	createInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
	createInfo.pNext = nullptr;
	createInfo.flags = 0;
	createInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
		VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
	createInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
		VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
	createInfo.pfnUserCallback = pCallBack;
	createInfo.pUserData = nullptr;
}

static VkResult CreateDebugUtilsMessengerEXT(
	VkInstance instance,
	const VkDebugUtilsMessengerCreateInfoEXT* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkDebugUtilsMessengerEXT* pDebugMessenger)
{
	PFN_vkCreateDebugUtilsMessengerEXT func = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
	if (func != nullptr)
	{
		return KVulkanCheckOOM(func(instance, pCreateInfo, pAllocator, pDebugMessenger), "vkCreateDebugUtilsMessengerEXT", __FILE__, __LINE__);
	}
	else
	{
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	}
}

static void DestroyDebugUtilsMessengerEXT(
	VkInstance instance,
	VkDebugUtilsMessengerEXT debugMessenger,
	const VkAllocationCallbacks* pAllocator)
{
	PFN_vkDestroyDebugUtilsMessengerEXT func = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT");
	if (func != nullptr)
	{
		func(instance, debugMessenger, pAllocator);
	}
}

static void PopulateDebugReportCallbackCreateInfo(VkDebugReportCallbackCreateInfoEXT& createInfo, PFN_vkDebugReportCallbackEXT pCallBack)
{
	createInfo.sType = VK_STRUCTURE_TYPE_DEBUG_REPORT_CREATE_INFO_EXT;
	createInfo.flags = VK_DEBUG_REPORT_INFORMATION_BIT_EXT | VK_DEBUG_REPORT_WARNING_BIT_EXT |
		VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT | VK_DEBUG_REPORT_ERROR_BIT_EXT | VK_DEBUG_REPORT_DEBUG_BIT_EXT;
	createInfo.pfnCallback = pCallBack;
}

static VkResult CreateDebugReportCallbackEXT(
	VkInstance instance,
	const VkDebugReportCallbackCreateInfoEXT* pCreateInfo,
	const VkAllocationCallbacks* pAllocator,
	VkDebugReportCallbackEXT* debugReport)
{
	PFN_vkCreateDebugReportCallbackEXT func = (PFN_vkCreateDebugReportCallbackEXT)vkGetInstanceProcAddr(instance, "vkCreateDebugReportCallbackEXT");
	if (func != nullptr)
	{
		return KVulkanCheckOOM(func(instance, pCreateInfo, pAllocator, debugReport), "vkCreateDebugReportCallbackEXT", __FILE__, __LINE__);
	}
	else
	{
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	}
}

static void DestroyDebugReportCallbackEXT(
	VkInstance instance,
	VkDebugReportCallbackEXT debugReport,
	const VkAllocationCallbacks* pAllocator)
{
	PFN_vkDestroyDebugReportCallbackEXT func = (PFN_vkDestroyDebugReportCallbackEXT)vkGetInstanceProcAddr(instance, "vkDestroyDebugReportCallbackEXT");
	if (func != nullptr)
	{
		func(instance, debugReport, pAllocator);
	}
}

static bool EnvironmentFlagEnabled(const char* name, bool defaultValue = false)
{
#ifdef _WIN32
	char* value = nullptr;
	size_t length = 0;
	_dupenv_s(&value, &length, name);
#else
	const char* value = std::getenv(name);
#endif
	const bool enabled = value ? std::strcmp(value, "1") == 0 : defaultValue;
#ifdef _WIN32
	std::free(value);
#endif
	return enabled;
}

//-------------------- KVulkanRenderDevice --------------------//
KVulkanRenderDevice::KVulkanRenderDevice()
	: m_pWindow(nullptr)
	, m_Instance(VK_NULL_HANDLE)
	, m_Device(VK_NULL_HANDLE)
	, m_PipelineCache(VK_NULL_HANDLE)
	, m_GraphicCommandPool(VK_NULL_HANDLE)
	, m_EnableValidationLayer((bool)USE_VALIDAION_LAYER)
	, m_Initialized(false)
	, m_ValidationLayerIdx(-1)
	, m_DebugUtilsMessenger(VK_NULL_HANDLE)
	, m_DebugReportCallback(VK_NULL_HANDLE)
	, m_GpuCrashTracker(nullptr)
{
	m_EnableValidationLayer = m_EnableValidationLayer || EnvironmentFlagEnabled("KAPP_VULKAN_VALIDATION");
}

KVulkanRenderDevice::~KVulkanRenderDevice()
{
}

bool KVulkanRenderDevice::CheckValidationLayerAvailable(int32_t& candidateIdx)
{
	uint32_t layerCount;
	VK_CHECK_OOM(vkEnumerateInstanceLayerProperties(&layerCount, nullptr));

	std::vector<VkLayerProperties> availableLayers(layerCount);
	VK_CHECK_OOM(vkEnumerateInstanceLayerProperties(&layerCount, availableLayers.data()));

	candidateIdx = -1;

	for (uint32_t i = 0; i < ARRAY_SIZE(VALIDATION_LAYER_CANDIDATE); ++i)
	{
		const ValidationLayerCandidate& candidate = VALIDATION_LAYER_CANDIDATE[i];
		uint32_t j = 0;
		for (; j < candidate.arraySize; ++j)
		{
			const char* layerName = candidate.layers[j];

			if (std::find_if(
				availableLayers.begin(),
				availableLayers.end(),
				[layerName](const VkLayerProperties& prop) { return strcmp(layerName, prop.layerName) == 0; }) == availableLayers.end())
			{
				break;
			}
		}

		if (j == candidate.arraySize)
		{
			candidateIdx = i;
			return true;
		}
	}
	return false;
}

bool KVulkanRenderDevice::FindQueue(PhysicalDevice& device, VkQueueFlags bits, const std::vector<uint32_t>& forbidQueueFamilies, uint32_t& queueFamilyIndex, VkQueueFamilyProperties& queueFamilyProperties)
{
	for (uint32_t idx = 0; idx < (uint32_t)device.allFamilyProperties.size(); ++idx)
	{
		VkQueueFamilyProperties vkFamilyProperties = device.allFamilyProperties[idx];
		VkQueueFlags supportedFlags = vkFamilyProperties.queueFlags;
		if (supportedFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
		{
			supportedFlags |= VK_QUEUE_TRANSFER_BIT;
		}
		if ((supportedFlags & bits) == bits && vkFamilyProperties.queueCount > 0)
		{
			if (std::find(forbidQueueFamilies.begin(), forbidQueueFamilies.end(), idx) == forbidQueueFamilies.end())
			{
				queueFamilyIndex = idx;
				queueFamilyProperties = vkFamilyProperties;
				return true;
			}
		}
	}
	return false;
}

bool KVulkanRenderDevice::CheckDeviceSuitable(PhysicalDevice& device)
{
	const auto& features = device.supportedFeatures;
	const auto& indexing = features.descriptorIndexing;
	if (device.deviceProperties.apiVersion < VK_API_VERSION_1_1 || !device.queueComplete || !features.bufferDeviceAddress.bufferDeviceAddress ||
		!indexing.shaderSampledImageArrayNonUniformIndexing || !indexing.runtimeDescriptorArray ||
		!indexing.descriptorBindingVariableDescriptorCount)
		return false;

	if (!CheckExtentionsSupported(device))
		return false;

	return true;
}

KVulkanRenderDevice::PhysicalDevice KVulkanRenderDevice::GetPhysicalDeviceProperty(VkPhysicalDevice vkDevice)
{
	PhysicalDevice device;

	device.device = vkDevice;

	uint32_t queueFamilyCount = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(vkDevice, &queueFamilyCount, nullptr);

	device.allFamilyProperties.resize(queueFamilyCount);
	vkGetPhysicalDeviceQueueFamilyProperties(vkDevice, &queueFamilyCount, device.allFamilyProperties.data());

	std::vector<uint32_t> currentQueueFamilies;

	uint32_t queueFamilyIndex = 0;
	VkQueueFamilyProperties queueFamilyProperties = {};

	if (FindQueue(device, VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT, currentQueueFamilies, queueFamilyIndex, queueFamilyProperties))
	{
		device.graphicsFamilyProperties.push_back(std::make_tuple(queueFamilyIndex, queueFamilyProperties));
		currentQueueFamilies.push_back(queueFamilyIndex);
	}

	for (uint32_t i = 0; i < KRenderGlobal::MinComputeQueueNum; ++i)
	{
		if (FindQueue(device, VK_QUEUE_COMPUTE_BIT, currentQueueFamilies, queueFamilyIndex, queueFamilyProperties))
		{
			device.computeFamilyProperties.push_back(std::make_tuple(queueFamilyIndex, queueFamilyProperties));
			currentQueueFamilies.push_back(queueFamilyIndex);
		}
	}

	for (uint32_t i = 0; i < KRenderGlobal::MinTransferQueueNum; ++i)
	{
		if (FindQueue(device, VK_QUEUE_TRANSFER_BIT, currentQueueFamilies, queueFamilyIndex, queueFamilyProperties))
		{
			device.transferFamilyProperties.push_back(std::make_tuple(queueFamilyIndex, queueFamilyProperties));
			currentQueueFamilies.push_back(queueFamilyIndex);
		}
	}

	for (uint32_t i = 0; i < KRenderGlobal::MinExtraGraphicsQueueNum; ++i)
	{
		if (FindQueue(device, VK_QUEUE_GRAPHICS_BIT, currentQueueFamilies, queueFamilyIndex, queueFamilyProperties))
		{
			device.graphicsFamilyProperties.push_back(std::make_tuple(queueFamilyIndex, queueFamilyProperties));
			currentQueueFamilies.push_back(queueFamilyIndex);
		}
	}

	device.queueComplete = device.graphicsFamilyProperties.size() > 0;

	// Get list of supported extensions
	uint32_t extCount = 0;
	VK_CHECK_OOM(vkEnumerateDeviceExtensionProperties(vkDevice, nullptr, &extCount, nullptr));
	if (extCount > 0)
	{
		std::vector<VkExtensionProperties> extensions(extCount);
		if (VK_CHECK_OOM(vkEnumerateDeviceExtensionProperties(vkDevice, nullptr, &extCount, &extensions.front())) == VK_SUCCESS)
		{
			for (const auto& ext : extensions)
			{
				device.supportedExtensions.push_back(ext.extensionName);
			}
		}
	}

	QuerySupportedProperties(device);
	QuerySupportedFeatures(device);
	device.suitable = CheckDeviceSuitable(device);

	if (device.suitable)
	{
		device.score = 0;

		// Discrete GPUs have a significant performance advantage
		if (device.deviceProperties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
		{
			device.score += 50000;
		}

		// Support raytracing
		if (device.supportRaytraceExtension)
		{
			device.score += 1000;
		}

		// Support meshshader
		if (device.supportKHRMeshShaderExtension)
		{
			device.score += 500;
		}
		if (device.supportNVMeshShaderExtension)
		{
			device.score += 50;
		}

		KG_LOG(LM_RENDER, "Find physical device %s (%s) for vulkan", device.deviceProperties.deviceName,
			(device.deviceProperties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? "Discrete" : "Integrated");
	}
	else
	{
		device.score = -100;
	}

	return device;
}

bool KVulkanRenderDevice::PickPhysicsDevice()
{
	VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
	uint32_t deviceCount = 0;
	VK_CHECK_OOM(vkEnumeratePhysicalDevices(m_Instance, &deviceCount, nullptr));
	if (deviceCount > 0)
	{
		std::vector<VkPhysicalDevice> vkDevices(deviceCount);
		VK_CHECK_OOM(vkEnumeratePhysicalDevices(m_Instance, &deviceCount, vkDevices.data()));

		std::vector<PhysicalDevice> devices;

		std::for_each(vkDevices.begin(), vkDevices.end(), [&](VkPhysicalDevice& device)
		{
			PhysicalDevice prop = GetPhysicalDeviceProperty(device);
			devices.push_back(prop);
		});

		for (auto it = devices.begin(); it != devices.end();)
		{
			if (it->suitable)
			{
				++it;
			}
			else
			{
				it = devices.erase(it);
			}
		}

		if (devices.size() > 0)
		{
			std::sort(devices.begin(), devices.end(), [&](PhysicalDevice& lhs, PhysicalDevice rhs)->bool
			{
				return lhs.score > rhs.score;
			});

			m_PhysicalDevice = devices[0];
			KG_LOG(LM_RENDER, "Pick physical device %s for vulkan", m_PhysicalDevice.deviceProperties.deviceName);

			return true;
		}
	}

	KG_LOGE(LM_RENDER, "Could not find available physics device for vulkan");
	return false;
}

void KVulkanRenderDevice::QuerySupportedProperties(PhysicalDevice& device)
{
	device.supportedProperties = {};
	SupportedProperties& properties = device.supportedProperties;

	VkPhysicalDeviceProperties2 properties2 = {};
	properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;

	auto supportsExtension = [&device](const char* extensionName)
	{
		return std::find(device.supportedExtensions.begin(), device.supportedExtensions.end(), extensionName) != device.supportedExtensions.end();
	};

	auto appendProperty = [&properties2](auto& property, VkStructureType type, bool available)
	{
		property.sType = type;
		if (available)
		{
			property.pNext = properties2.pNext;
			properties2.pNext = &property;
		}
	};

	appendProperty(properties.accelerationStructure, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR, supportsExtension(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME));
	appendProperty(properties.rayTracingPipeline, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR, supportsExtension(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME));
	appendProperty(properties.nvMeshShader, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_NV, supportsExtension(VK_NV_MESH_SHADER_EXTENSION_NAME));
	appendProperty(properties.extMeshShader, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT, supportsExtension(VK_EXT_MESH_SHADER_EXTENSION_NAME));

	vkGetPhysicalDeviceProperties2(device.device, &properties2);
	device.deviceProperties = properties2.properties;

	// Unlink the query chain after retrieving the property values.
	properties.accelerationStructure.pNext = nullptr;
	properties.rayTracingPipeline.pNext = nullptr;
	properties.nvMeshShader.pNext = nullptr;
	properties.extMeshShader.pNext = nullptr;
}

void KVulkanRenderDevice::QuerySupportedFeatures(PhysicalDevice& device)
{
	device.supportedFeatures = {};
	SupportedFeatures& features = device.supportedFeatures;

	VkPhysicalDeviceFeatures2 features2 = {};
	features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;

	const bool supportsVulkan12 = device.deviceProperties.apiVersion >= VK_API_VERSION_1_2;

	auto supportsExtension = [&device](const char* extensionName)
	{
		return std::find(device.supportedExtensions.begin(), device.supportedExtensions.end(), extensionName) != device.supportedExtensions.end();
	};

	auto appendFeature = [&features2](auto& feature, VkStructureType type, bool available)
	{
		feature.sType = type;
		if (available)
		{
			feature.pNext = features2.pNext;
			features2.pNext = &feature;
		}
	};

	appendFeature(features.timelineSemaphore, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, supportsVulkan12 || supportsExtension(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME));
	appendFeature(features.storage8Bit, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES, supportsVulkan12 || supportsExtension(VK_KHR_8BIT_STORAGE_EXTENSION_NAME));
	appendFeature(features.bufferDeviceAddress, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES, supportsVulkan12 || supportsExtension(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME));
#ifdef VK_EXT_descriptor_buffer
	appendFeature(features.descriptorBuffer, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT,
		supportsVulkan12 && supportsExtension(VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME) && supportsExtension(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME));
#endif
	appendFeature(features.descriptorIndexing, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES, supportsVulkan12 || supportsExtension(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME));
	appendFeature(features.rayTracingPipeline, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR, supportsExtension(VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME));
	appendFeature(features.accelerationStructure, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, supportsExtension(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME));
	appendFeature(features.rayQuery, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, supportsExtension(VK_KHR_RAY_QUERY_EXTENSION_NAME));
	appendFeature(features.nvMeshShader, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_NV, supportsExtension(VK_NV_MESH_SHADER_EXTENSION_NAME));
	appendFeature(features.extMeshShader, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT, supportsExtension(VK_EXT_MESH_SHADER_EXTENSION_NAME));
	appendFeature(features.shaderFloat16Int8, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES, supportsVulkan12 || supportsExtension(VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME));
	appendFeature(features.diagnosticsConfig, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DIAGNOSTICS_CONFIG_FEATURES_NV, supportsExtension(VK_NV_DEVICE_DIAGNOSTICS_CONFIG_EXTENSION_NAME));
	// Only applications requesting non-standard border colors need the extension.
	if (KRenderOptimizations::Get().customBorderColor)
		appendFeature(features.customBorderColor, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT, supportsExtension(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME));

	vkGetPhysicalDeviceFeatures2(device.device, &features2);
	device.deviceFeatures = features2.features;

	// Unlink the query chain after retrieving the feature values.
	features.timelineSemaphore.pNext = nullptr;
	features.storage8Bit.pNext = nullptr;
	features.bufferDeviceAddress.pNext = nullptr;
#ifdef VK_EXT_descriptor_buffer
	features.descriptorBuffer.pNext = nullptr;
#endif
	features.descriptorIndexing.pNext = nullptr;
	features.rayTracingPipeline.pNext = nullptr;
	features.accelerationStructure.pNext = nullptr;
	features.rayQuery.pNext = nullptr;
	features.nvMeshShader.pNext = nullptr;
	features.extMeshShader.pNext = nullptr;
	features.shaderFloat16Int8.pNext = nullptr;
	features.diagnosticsConfig.pNext = nullptr;
	features.customBorderColor.pNext = nullptr;
}

void* KVulkanRenderDevice::GetEnabledFeatures()
{
	const SupportedFeatures& supportedFeatures = m_PhysicalDevice.supportedFeatures;
	void* pNext = nullptr;

	// Vulkan 1.2 aggregates these features and forbids duplicate feature structures.
	if (m_PhysicalDevice.deviceProperties.apiVersion < VK_API_VERSION_1_2)
	{
		if (supportedFeatures.timelineSemaphore.timelineSemaphore)
		{
			static VkPhysicalDeviceTimelineSemaphoreFeatures enabledTimelineSemaphoreFeatures = {};
			enabledTimelineSemaphoreFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
			enabledTimelineSemaphoreFeatures.timelineSemaphore = VK_TRUE;
			enabledTimelineSemaphoreFeatures.pNext = pNext;
			pNext = &enabledTimelineSemaphoreFeatures;
		}
		else
		{
			KG_LOGW(LM_RENDER, "Physical device does not support timeline semaphore");
		}

		if (supportedFeatures.storage8Bit.uniformAndStorageBuffer8BitAccess)
		{
			static VkPhysicalDevice8BitStorageFeatures enabled8BitStorageFeatures = {};
			enabled8BitStorageFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES;
			enabled8BitStorageFeatures.uniformAndStorageBuffer8BitAccess = VK_TRUE;
			enabled8BitStorageFeatures.pNext = pNext;
			pNext = &enabled8BitStorageFeatures;
		}
		else
		{
			KG_LOGW(LM_RENDER, "Physical device does not support uniform and storage buffer 8-bit access");
		}

		// Enable features required for ray tracing using feature chaining via pNext
		static VkPhysicalDeviceBufferDeviceAddressFeatures enabledBufferDeviceAddresFeatures = {};
		enabledBufferDeviceAddresFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES;
		enabledBufferDeviceAddresFeatures.bufferDeviceAddress = VK_TRUE;
		enabledBufferDeviceAddresFeatures.pNext = pNext;
		pNext = &enabledBufferDeviceAddresFeatures;

		static VkPhysicalDeviceDescriptorIndexingFeaturesEXT physicalDeviceDescriptorIndexingFeatures{};
		physicalDeviceDescriptorIndexingFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES_EXT;
		physicalDeviceDescriptorIndexingFeatures.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
		physicalDeviceDescriptorIndexingFeatures.runtimeDescriptorArray = VK_TRUE;
		physicalDeviceDescriptorIndexingFeatures.descriptorBindingVariableDescriptorCount = VK_TRUE;
		physicalDeviceDescriptorIndexingFeatures.pNext = pNext;
		pNext = &physicalDeviceDescriptorIndexingFeatures;

	}

	if (m_PhysicalDevice.supportRaytraceExtension)
	{
		static VkPhysicalDeviceRayTracingPipelineFeaturesKHR enabledRayTracingPipelineFeatures = {};
		enabledRayTracingPipelineFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
		enabledRayTracingPipelineFeatures.rayTracingPipeline = VK_TRUE;
		enabledRayTracingPipelineFeatures.pNext = pNext;
		pNext = &enabledRayTracingPipelineFeatures;

		static VkPhysicalDeviceAccelerationStructureFeaturesKHR enabledAccelerationStructureFeatures = {};
		enabledAccelerationStructureFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
		enabledAccelerationStructureFeatures.accelerationStructure = VK_TRUE;
		enabledAccelerationStructureFeatures.pNext = pNext;
		pNext = &enabledAccelerationStructureFeatures;

		static VkPhysicalDeviceRayQueryFeaturesKHR enabledRayqueryFeatures = {};
		enabledRayqueryFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
		enabledRayqueryFeatures.rayQuery = VK_TRUE;
		enabledRayqueryFeatures.pNext = pNext;
		pNext = &enabledRayqueryFeatures;
	}

	if (m_PhysicalDevice.supportNVMeshShaderExtension)
	{
		static VkPhysicalDeviceMeshShaderFeaturesNV meshFeatures = {};
		meshFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_NV;
		meshFeatures.taskShader = VK_TRUE;
		meshFeatures.meshShader = VK_TRUE;
		meshFeatures.pNext = pNext;
		pNext = &meshFeatures;
	}

	if (m_PhysicalDevice.supportKHRMeshShaderExtension)
	{
		static VkPhysicalDeviceMeshShaderFeaturesEXT meshFeatures = {};
		meshFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT;
		meshFeatures.taskShader = VK_TRUE;
		meshFeatures.meshShader = VK_TRUE;
		meshFeatures.pNext = pNext;
		pNext = &meshFeatures;
	}

	if (m_PhysicalDevice.deviceProperties.apiVersion < VK_API_VERSION_1_2 &&
		(m_PhysicalDevice.supportNVMeshShaderExtension || m_PhysicalDevice.supportKHRMeshShaderExtension))
	{
		static VkPhysicalDeviceFloat16Int8FeaturesKHR float16int8Features = {};
		float16int8Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FLOAT16_INT8_FEATURES_KHR;
		float16int8Features.shaderFloat16 = VK_TRUE;
		float16int8Features.shaderInt8 = VK_TRUE;
		float16int8Features.pNext = pNext;
		pNext = &float16int8Features;
	}

	if (m_PhysicalDevice.supportNVAftermatchExtension)
	{
#if USE_NSIGHT_AFTERMATH
		static VkDeviceDiagnosticsConfigCreateInfoNV diagnosticsConfigCreateInfo = {};
		diagnosticsConfigCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_DIAGNOSTICS_CONFIG_CREATE_INFO_NV;
		diagnosticsConfigCreateInfo.flags = VK_DEVICE_DIAGNOSTICS_CONFIG_ENABLE_SHADER_DEBUG_INFO_BIT_NV
			| VK_DEVICE_DIAGNOSTICS_CONFIG_ENABLE_RESOURCE_TRACKING_BIT_NV
			| VK_DEVICE_DIAGNOSTICS_CONFIG_ENABLE_AUTOMATIC_CHECKPOINTS_BIT_NV;

		diagnosticsConfigCreateInfo.pNext = pNext;
		pNext = &diagnosticsConfigCreateInfo;
#endif
	}

	if (m_PhysicalDevice.supportedFeatures.customBorderColor.customBorderColors
		&& m_PhysicalDevice.supportedFeatures.customBorderColor.customBorderColorWithoutFormat)
	{
		static VkPhysicalDeviceCustomBorderColorFeaturesEXT customBorderColorFeatures = {};
		customBorderColorFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT;
		customBorderColorFeatures.customBorderColors = VK_TRUE;
		customBorderColorFeatures.customBorderColorWithoutFormat = VK_TRUE;
		customBorderColorFeatures.pNext = pNext;
		pNext = &customBorderColorFeatures;
	}

	return pNext;
}

bool KVulkanRenderDevice::CreateLogicalDevice()
{
	if (m_PhysicalDevice.queueComplete)
	{
		std::vector<VkDeviceQueueCreateInfo> deviceQueueCreateInfos;
		std::vector<std::vector<float>> queuePriorities;

		for (auto& tuple : m_PhysicalDevice.graphicsFamilyProperties)
		{
			uint32_t familyIndex = std::get<0>(tuple);
			VkQueueFamilyProperties familyProperty = std::get<1>(tuple);
			VkDeviceQueueCreateInfo queueCreateInfo = {};
			queueCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
			queueCreateInfo.queueFamilyIndex = familyIndex;
			if (familyProperty.queueCount > 1)
			{
				queueCreateInfo.queueCount = 2;
				queuePriorities.push_back({ 1.0f, 0.5f });
			}
			else
			{
				queueCreateInfo.queueCount = 1;
				queuePriorities.push_back({ 1.0f });
			}
			// Placeholder
			queueCreateInfo.pQueuePriorities = nullptr;
			deviceQueueCreateInfos.push_back(queueCreateInfo);
		}

		for (auto& tuple : m_PhysicalDevice.computeFamilyProperties)
		{
			uint32_t familyIndex = std::get<0>(tuple);
			VkQueueFamilyProperties familyProperty = std::get<1>(tuple);
			VkDeviceQueueCreateInfo queueCreateInfo = {};
			queueCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
			queueCreateInfo.queueFamilyIndex = familyIndex;
			queueCreateInfo.queueCount = 1;
			queuePriorities.push_back({ 1.0f });
			// Placeholder
			queueCreateInfo.pQueuePriorities = nullptr;
			deviceQueueCreateInfos.push_back(queueCreateInfo);
		}

		for (auto& tuple : m_PhysicalDevice.transferFamilyProperties)
		{
			uint32_t familyIndex = std::get<0>(tuple);
			VkQueueFamilyProperties familyProperty = std::get<1>(tuple);
			VkDeviceQueueCreateInfo queueCreateInfo = {};
			queueCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
			queueCreateInfo.queueFamilyIndex = familyIndex;
			queueCreateInfo.queueCount = 1;
			queuePriorities.push_back({ 1.0f });
			// Placeholder
			queueCreateInfo.pQueuePriorities = nullptr;
			deviceQueueCreateInfos.push_back(queueCreateInfo);
		}

		for (size_t i = 0; i < deviceQueueCreateInfos.size(); ++i)
		{
			deviceQueueCreateInfos[i].pQueuePriorities = queuePriorities[i].data();
		}

		VkResult RES = VK_TIMEOUT;

		VkPhysicalDeviceFeatures deviceFeatures = {};

		// 查询有哪些Features可以被打开
		// https://www.khronos.org/registry/vulkan/specs/1.2-extensions/man/html/VkPhysicalDeviceFeatures.html

		// Voxel Shader
		deviceFeatures.geometryShader = VK_TRUE;
		deviceFeatures.fragmentStoresAndAtomics = VK_TRUE;
		// RayTrace Shader引用DeviceAddress需要Int64
		deviceFeatures.shaderInt64 = VK_TRUE;
		// 即使没有使用MSAA的StorageImage 验证层还是会报错
		deviceFeatures.shaderStorageImageMultisample = VK_TRUE;
		// r16f/r16ui 等扩展 StorageImage 格式需要显式开启该特性（GlobalSDF/MeshSDF 等依赖）
		if (m_PhysicalDevice.deviceFeatures.shaderStorageImageExtendedFormats)
		{
			deviceFeatures.shaderStorageImageExtendedFormats = VK_TRUE;
		}
		// 查询各项异性支持
		if (m_PhysicalDevice.deviceProperties.limits.maxSamplerAnisotropy > 0.0f)
		{
			m_Properties.anisotropySupport = true;
			deviceFeatures.samplerAnisotropy = VK_TRUE;
		}
		else
		{
			m_Properties.anisotropySupport = false;
			deviceFeatures.samplerAnisotropy = VK_FALSE;
		}
		// MultiDrawIndirect支持
		deviceFeatures.multiDrawIndirect = VK_TRUE;

		auto QueryVkFormatSupport = [this](VkFormat* formats, size_t arraySize)
		{
			for (size_t i = 0; i < arraySize; ++i)
			{
				VkFormat format = formats[i];
				if (!KVulkanHelper::IsFormatSupported(m_PhysicalDevice.device, format, VK_IMAGE_TILING_OPTIMAL,
					VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
				{
					return false;
				}
			}
			return true;
		};

		// 查询DDS支持
		{
			VkFormat bcFormats[] =
			{
				VK_FORMAT_BC1_RGB_UNORM_BLOCK,
				VK_FORMAT_BC1_RGB_SRGB_BLOCK,
				VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
				VK_FORMAT_BC1_RGBA_SRGB_BLOCK,
				VK_FORMAT_BC2_UNORM_BLOCK,
				VK_FORMAT_BC2_SRGB_BLOCK,
				VK_FORMAT_BC3_UNORM_BLOCK,
				VK_FORMAT_BC3_SRGB_BLOCK,
				VK_FORMAT_BC4_UNORM_BLOCK,
				VK_FORMAT_BC4_SNORM_BLOCK,
				VK_FORMAT_BC5_UNORM_BLOCK,
				VK_FORMAT_BC5_SNORM_BLOCK,
				VK_FORMAT_BC6H_UFLOAT_BLOCK,
				VK_FORMAT_BC6H_SFLOAT_BLOCK,
				VK_FORMAT_BC7_UNORM_BLOCK,
				VK_FORMAT_BC7_SRGB_BLOCK
			};

			bool ddsSupport = QueryVkFormatSupport(bcFormats, ARRAY_SIZE(bcFormats));

			if (ddsSupport)
			{
				m_Properties.bcSupport = true;
				deviceFeatures.textureCompressionBC = VK_TRUE;
			}
			else
			{
				m_Properties.bcSupport = false;
			}
		}

		// Query 查询ETC支持
		{
			VkFormat etcFormats[] =
			{
				VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK
			};

			bool etcSupport = QueryVkFormatSupport(etcFormats, ARRAY_SIZE(etcFormats));

			if (etcSupport)
			{
				m_Properties.etc1Support = true;
			}
			else
			{
				m_Properties.etc1Support = false;
			}
		}

		// Query 查询ETC2支持
		{
			VkFormat etc2Formats[] =
			{
				VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,
				VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK,
				VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK,
				VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK,
				VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
				VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK,
				VK_FORMAT_EAC_R11_UNORM_BLOCK,
				VK_FORMAT_EAC_R11_SNORM_BLOCK,
				VK_FORMAT_EAC_R11G11_UNORM_BLOCK,
				VK_FORMAT_EAC_R11G11_SNORM_BLOCK
			};

			bool etc2Support = QueryVkFormatSupport(etc2Formats, ARRAY_SIZE(etc2Formats));

			if (etc2Support)
			{
				m_Properties.etc2Support = true;
				deviceFeatures.textureCompressionETC2 = VK_TRUE;
			}
			else
			{
				m_Properties.etc2Support = false;
			}
		}

		// 查询ASTC支持
		{
			VkFormat astcFormats[] =
			{
				VK_FORMAT_ASTC_4x4_UNORM_BLOCK,
				VK_FORMAT_ASTC_4x4_SRGB_BLOCK,
				VK_FORMAT_ASTC_5x4_UNORM_BLOCK,
				VK_FORMAT_ASTC_5x4_SRGB_BLOCK,
				VK_FORMAT_ASTC_5x5_UNORM_BLOCK,
				VK_FORMAT_ASTC_5x5_SRGB_BLOCK,
				VK_FORMAT_ASTC_6x5_UNORM_BLOCK,
				VK_FORMAT_ASTC_6x5_SRGB_BLOCK,
				VK_FORMAT_ASTC_6x6_UNORM_BLOCK,
				VK_FORMAT_ASTC_6x6_SRGB_BLOCK,
				VK_FORMAT_ASTC_8x5_UNORM_BLOCK,
				VK_FORMAT_ASTC_8x5_SRGB_BLOCK,
				VK_FORMAT_ASTC_8x6_UNORM_BLOCK,
				VK_FORMAT_ASTC_8x6_SRGB_BLOCK,
				VK_FORMAT_ASTC_8x8_UNORM_BLOCK,
				VK_FORMAT_ASTC_8x8_SRGB_BLOCK,
				VK_FORMAT_ASTC_10x5_UNORM_BLOCK,
				VK_FORMAT_ASTC_10x5_SRGB_BLOCK,
				VK_FORMAT_ASTC_10x6_UNORM_BLOCK,
				VK_FORMAT_ASTC_10x6_SRGB_BLOCK,
				VK_FORMAT_ASTC_10x8_UNORM_BLOCK,
				VK_FORMAT_ASTC_10x8_SRGB_BLOCK,
				VK_FORMAT_ASTC_10x10_UNORM_BLOCK,
				VK_FORMAT_ASTC_10x10_SRGB_BLOCK,
				VK_FORMAT_ASTC_12x10_UNORM_BLOCK,
				VK_FORMAT_ASTC_12x10_SRGB_BLOCK,
				VK_FORMAT_ASTC_12x12_UNORM_BLOCK,
				VK_FORMAT_ASTC_12x12_SRGB_BLOCK
			};

			bool astcSupport = QueryVkFormatSupport(astcFormats, ARRAY_SIZE(astcFormats));

			if (astcSupport)
			{
				m_Properties.astcSupport = true;
				deviceFeatures.textureCompressionASTC_LDR = VK_TRUE;
			}
			else
			{
				m_Properties.astcSupport = false;
			}
		}

		{
			KCodec::ETC1HardwareCodec = m_Properties.etc1Support;
			KCodec::ETC2HardwareCodec = m_Properties.etc2Support;
			KCodec::ASTCHardwareCodec = m_Properties.astcSupport;
			KCodec::BCHardwareCodec = m_Properties.bcSupport;
		}

		// 不用查询的东西
		{
			deviceFeatures.fillModeNonSolid = VK_TRUE;
			deviceFeatures.inheritedQueries = VK_TRUE;
		}

		// 记录其它设备属性
		{
			VkPhysicalDeviceSubgroupProperties subgroup{};
			subgroup.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
			VkPhysicalDeviceProperties2 properties{};
			properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
			properties.pNext = &subgroup;
			vkGetPhysicalDeviceProperties2(m_PhysicalDevice.device, &properties);
			const auto required = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT;
			m_Properties.computeSubgroupReduction = (subgroup.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) &&
				(subgroup.supportedOperations & required) == required;
			m_Properties.maxComputeWorkGroupCountX = m_PhysicalDevice.deviceProperties.limits.maxComputeWorkGroupCount[0];
			m_Properties.storageBufferMaxRange = m_PhysicalDevice.deviceProperties.limits.maxStorageBufferRange;
			m_Properties.uniformBufferMaxRange = (uint32_t)m_PhysicalDevice.deviceProperties.limits.maxUniformBufferRange;
			m_Properties.uniformBufferOffsetAlignment = (uint64_t)m_PhysicalDevice.deviceProperties.limits.minUniformBufferOffsetAlignment;
			m_Properties.storageBufferOffsetAlignment = (uint64_t)m_PhysicalDevice.deviceProperties.limits.minStorageBufferOffsetAlignment;
		}

		// 组装支持扩展
		std::vector<const char*> extensionNames(DEVICE_DEFAULT_EXTENSIONS, DEVICE_DEFAULT_EXTENSIONS + ARRAY_SIZE(DEVICE_DEFAULT_EXTENSIONS));
		if (m_pWindow->GetType() == RENDER_WINDOW_HEADLESS)
		{
			extensionNames.erase(std::remove_if(extensionNames.begin(), extensionNames.end(), [](const char* extension)
			{
				return strcmp(extension, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0;
			}), extensionNames.end());
		}

		if (m_PhysicalDevice.supportedFeatures.customBorderColor.customBorderColors &&
			m_PhysicalDevice.supportedFeatures.customBorderColor.customBorderColorWithoutFormat)
		{
			extensionNames.push_back(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
		}

		const bool legacyMirrorClamp = m_PhysicalDevice.deviceProperties.apiVersion < VK_API_VERSION_1_2 &&
			std::find(m_PhysicalDevice.supportedExtensions.begin(), m_PhysicalDevice.supportedExtensions.end(),
				VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME) != m_PhysicalDevice.supportedExtensions.end();
		if (legacyMirrorClamp)
		{
			extensionNames.push_back(VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME);
		}

		if (m_PhysicalDevice.deviceProperties.apiVersion < VK_API_VERSION_1_2)
		{
			const auto& features = m_PhysicalDevice.supportedFeatures;
			extensionNames.push_back(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
			extensionNames.push_back(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);
			if (m_PhysicalDevice.supportRaytraceExtension || m_PhysicalDevice.supportKHRMeshShaderExtension)
				extensionNames.insert(extensionNames.end(), std::begin(DEVICE_SPIRV_14_EXTENSIONS), std::end(DEVICE_SPIRV_14_EXTENSIONS));
			if (m_PhysicalDevice.supportNVMeshShaderExtension || m_PhysicalDevice.supportKHRMeshShaderExtension)
				extensionNames.push_back(VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME);
			if (features.timelineSemaphore.timelineSemaphore) extensionNames.push_back(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
			if (features.storage8Bit.uniformAndStorageBuffer8BitAccess) extensionNames.push_back(VK_KHR_8BIT_STORAGE_EXTENSION_NAME);
		}

		if (m_PhysicalDevice.supportNVAftermatchExtension)
		{
			extensionNames.insert(extensionNames.end(), DEVICE_NV_AFTERMATCH_EXTENSIONS, DEVICE_NV_AFTERMATCH_EXTENSIONS + ARRAY_SIZE(DEVICE_NV_AFTERMATCH_EXTENSIONS));
		}

		if (m_PhysicalDevice.supportRaytraceExtension)
		{
			extensionNames.insert(extensionNames.end(), DEVICE_RAYTRACE_EXTENSIONS, DEVICE_RAYTRACE_EXTENSIONS + ARRAY_SIZE(DEVICE_RAYTRACE_EXTENSIONS));
			m_Properties.raytraceSupport = true;
		}
		else
		{
			m_Properties.raytraceSupport = false;
		}

		if (m_PhysicalDevice.supportNVMeshShaderExtension)
		{
			extensionNames.push_back(VK_NV_MESH_SHADER_EXTENSION_NAME);
		}

		if (m_PhysicalDevice.supportKHRMeshShaderExtension)
		{
			extensionNames.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
			m_Properties.meshShaderSupport = true;
		}
		else
		{
			m_Properties.meshShaderSupport = false;
		}

		if (m_PhysicalDevice.supportDebugMarker)
		{
#ifndef VK_USE_DEBUG_UTILS_AS_DEBUG_MARKER
			extensionNames.insert(extensionNames.end(), DEBUG_MARKER_EXTENSIONS, DEBUG_MARKER_EXTENSIONS + ARRAY_SIZE(DEBUG_MARKER_EXTENSIONS));
#endif
			m_Properties.debugMarkerSupport = true;
		}
		else
		{
			m_Properties.debugMarkerSupport = false;
		}

		extensionNames.insert(extensionNames.end(), SHADER_DEBUG_MESHSHADER_EXTENSIONS, SHADER_DEBUG_MESHSHADER_EXTENSIONS + ARRAY_SIZE(SHADER_DEBUG_MESHSHADER_EXTENSIONS));

#ifdef VK_EXT_descriptor_buffer
		const auto baseExtensionCount = static_cast<uint32_t>(extensionNames.size());
		VkPhysicalDeviceDescriptorBufferFeaturesEXT descriptorBufferFeatures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT };
		const auto& supported = m_PhysicalDevice.supportedFeatures;
		if (supported.descriptorBuffer.descriptorBuffer && supported.bufferDeviceAddress.bufferDeviceAddress)
		{
			descriptorBufferFeatures.descriptorBuffer = VK_TRUE;
			extensionNames.push_back(VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME);
			extensionNames.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
		}
#endif

		// 填充VkDeviceCreateInfo
		VkPhysicalDeviceFeatures2 optional = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
		VkPhysicalDeviceVulkan12Features supported12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
		if (m_PhysicalDevice.deviceProperties.apiVersion >= VK_API_VERSION_1_2)
		{
			// PhysicalStorageBuffer references in rt_opacity.h use layout(scalar).
			optional.pNext = &supported12;
		}
#ifdef VK_KHR_dynamic_rendering
		VkPhysicalDeviceDynamicRenderingFeaturesKHR dynamic = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR };
		const auto& extensions = m_PhysicalDevice.supportedExtensions;
		if (optional.pNext && KRenderOptimizations::Get().dynamicHiZ &&
			std::find(extensions.begin(), extensions.end(), VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) != extensions.end())
		{
			dynamic.pNext = optional.pNext;
			optional.pNext = &dynamic;
		}
#endif
		vkGetPhysicalDeviceFeatures2(m_PhysicalDevice.device, &optional);
#ifdef VK_KHR_dynamic_rendering
		if (dynamic.dynamicRendering) extensionNames.push_back(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);
#endif
		VkDeviceCreateInfo createInfo = {};

		createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;

		createInfo.pQueueCreateInfos = deviceQueueCreateInfos.data();
		createInfo.queueCreateInfoCount = (uint32_t)deviceQueueCreateInfos.size();

		createInfo.enabledExtensionCount = (uint32_t)extensionNames.size();
		createInfo.ppEnabledExtensionNames = extensionNames.data();
		createInfo.pEnabledFeatures = &deviceFeatures;

		VkPhysicalDeviceFeatures2 physicalDeviceFeatures2 = {};

		void* pNextChain = GetEnabledFeatures();
		VkPhysicalDeviceVulkan12Features enabled12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
		if (m_PhysicalDevice.deviceProperties.apiVersion >= VK_API_VERSION_1_2)
		{
			enabled12.samplerMirrorClampToEdge = supported12.samplerMirrorClampToEdge;
			enabled12.scalarBlockLayout = supported12.scalarBlockLayout;
			enabled12.timelineSemaphore = supported12.timelineSemaphore;
			enabled12.uniformAndStorageBuffer8BitAccess = supported12.uniformAndStorageBuffer8BitAccess;
			enabled12.bufferDeviceAddress = supported12.bufferDeviceAddress;
			enabled12.descriptorIndexing = supported12.descriptorIndexing;
			enabled12.shaderSampledImageArrayNonUniformIndexing = supported12.shaderSampledImageArrayNonUniformIndexing;
			enabled12.runtimeDescriptorArray = supported12.runtimeDescriptorArray;
			enabled12.descriptorBindingVariableDescriptorCount = supported12.descriptorBindingVariableDescriptorCount;
			if (m_PhysicalDevice.supportNVMeshShaderExtension || m_PhysicalDevice.supportKHRMeshShaderExtension)
			{
				enabled12.shaderFloat16 = supported12.shaderFloat16;
				enabled12.shaderInt8 = supported12.shaderInt8;
			}
			enabled12.pNext = pNextChain;
			pNextChain = &enabled12;
		}
#ifdef VK_KHR_dynamic_rendering
		if (dynamic.dynamicRendering)
		{
			dynamic.pNext = pNextChain;
			pNextChain = &dynamic;
		}
#endif
#ifdef VK_EXT_descriptor_buffer
		if (descriptorBufferFeatures.descriptorBuffer)
		{
			descriptorBufferFeatures.pNext = pNextChain;
			pNextChain = &descriptorBufferFeatures;
		}
#endif
		// If a pNext(Chain) has been passed, we need to add it to the device creation info
		if (pNextChain)
		{
			physicalDeviceFeatures2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
			physicalDeviceFeatures2.features = deviceFeatures;
			physicalDeviceFeatures2.pNext = pNextChain;
			createInfo.pEnabledFeatures = nullptr;
			createInfo.pNext = &physicalDeviceFeatures2;
		}

		// 尽管最新Vulkan实例验证层与设备验证层已经统一
		// 但是最好保留代码兼容性
		if (m_EnableValidationLayer && m_ValidationLayerIdx >= 0)
		{
			createInfo.enabledLayerCount = VALIDATION_LAYER_CANDIDATE[m_ValidationLayerIdx].arraySize;
			createInfo.ppEnabledLayerNames = VALIDATION_LAYER_CANDIDATE[m_ValidationLayerIdx].layers;
		}
		else
		{
			createInfo.enabledLayerCount = 0;
		}

		VkResult result = vkCreateDevice(m_PhysicalDevice.device, &createInfo, nullptr, &m_Device);
#ifdef VK_EXT_descriptor_buffer
		if (result != VK_SUCCESS && descriptorBufferFeatures.descriptorBuffer)
		{
			KG_LOGW(LM_RENDER, "Retrying device creation without descriptor buffers");
			physicalDeviceFeatures2.pNext = descriptorBufferFeatures.pNext;
			descriptorBufferFeatures.descriptorBuffer = VK_FALSE;
			createInfo.enabledExtensionCount = baseExtensionCount;
			result = vkCreateDevice(m_PhysicalDevice.device, &createInfo, nullptr, &m_Device);
		}
#endif
		if (result == VK_SUCCESS)
		{
#ifdef VK_EXT_descriptor_buffer
			if (descriptorBufferFeatures.descriptorBuffer)
			{
				if (m_DescriptorBuffer.Init(m_PhysicalDevice.device, m_Device, deviceFeatures.robustBufferAccess == VK_TRUE))
				{
					KRenderGlobal::SupportDescriptorBuffer = true;
					KRenderGlobal::EnableDescriptorBuffer = EnvironmentFlagEnabled("KAPP_BONZA_DB", true);
					KG_LOG(LM_RENDER, "Vulkan descriptor buffer available for CPU GBuffer and cascaded shadow pipelines, enabled=%d",
						int(KRenderGlobal::EnableDescriptorBuffer));
				}
				else
				{
					KG_LOGW(LM_RENDER, "Could not initialize Vulkan descriptor buffer. Using descriptor sets.");
				}
			}
#endif
			KVulkanGlobal::supportMirrorClamp = legacyMirrorClamp || enabled12.samplerMirrorClampToEdge;
#ifdef VK_KHR_dynamic_rendering
			if (dynamic.dynamicRendering)
			{
				KVulkanGlobal::beginRendering = reinterpret_cast<PFN_vkCmdBeginRenderingKHR>(vkGetDeviceProcAddr(m_Device, "vkCmdBeginRenderingKHR"));
				KVulkanGlobal::endRendering = reinterpret_cast<PFN_vkCmdEndRenderingKHR>(vkGetDeviceProcAddr(m_Device, "vkCmdEndRenderingKHR"));
			}
#endif
			KVulkanHelper::DebugUtilsSetObjectName(m_Device, (uint64_t)m_Device, VK_OBJECT_TYPE_DEVICE, "VulkanDevice");
			return true;
		}
		m_Device = VK_NULL_HANDLE;
		KVulkanCheckOOM(result, "vkCreateDevice", __FILE__, __LINE__);
	}

	KG_LOGE(LM_RENDER, "Could not create logic device for vulkan");
	return false;
}

bool KVulkanRenderDevice::CreatePipelineCache()
{
#ifdef _WIN32
	if (!KRenderOptimizations::Get().pipelineCache) return true;

	const auto bytes = KVulkanPipelineCache::Load(m_PhysicalDevice.deviceProperties);
	VkPipelineCacheCreateInfo info = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
	info.initialDataSize = bytes.size();
	info.pInitialData = bytes.empty() ? nullptr : bytes.data();
	VkResult result = vkCreatePipelineCache(m_Device, &info, nullptr, &m_PipelineCache);
	if (result != VK_SUCCESS && !bytes.empty())
	{
		info.initialDataSize = 0;
		info.pInitialData = nullptr;
		result = vkCreatePipelineCache(m_Device, &info, nullptr, &m_PipelineCache);
	}
	if (result != VK_SUCCESS)
	{
		m_PipelineCache = VK_NULL_HANDLE;
		KG_LOGW(LM_RENDER, "Pipeline cache unavailable (%d), using driver defaults", int(result));
	}
	else
	{
		KG_LOG(LM_RENDER, "Vulkan pipeline cache initial bytes: %zu", info.initialDataSize);
	}
#endif
	return true;
}

bool KVulkanRenderDevice::CreateCommandPool()
{
	assert(m_PhysicalDevice.queueComplete);

	VkCommandPoolCreateInfo poolInfo = {};
	poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	// 指定该命令池所属的队列家族
	poolInfo.queueFamilyIndex = std::get<0>(m_PhysicalDevice.graphicsFamilyProperties[0]);
	// 为Transient所用
	poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;

	if (VK_CHECK_OOM(vkCreateCommandPool(m_Device, &poolInfo, nullptr, &m_GraphicCommandPool)) == VK_SUCCESS)
	{
		return true;
	}
	return false;
}

VkBool32 KVulkanRenderDevice::DebugUtilsMessengerCallback(
	VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
	VkDebugUtilsMessageTypeFlagsEXT messageType,
	const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
	void* pUserData
)
{
	static const char* const MESSAGE_TYPE_NAMES[] =
	{
		"Unknown",
		"General",
		"Validation",
		"General|Validation",
		"Performance",
		"General|Performance",
		"Validation|Performance",
		"General|Validation|Performance"
	};
	const uint32_t messageTypeIndex =
		((messageType & VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT) ? 1u : 0u) |
		((messageType & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) ? 2u : 0u) |
		((messageType & VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT) ? 4u : 0u);
	const char* messageTypeName = MESSAGE_TYPE_NAMES[messageTypeIndex];

	const char* messageIdName = pCallbackData && pCallbackData->pMessageIdName && pCallbackData->pMessageIdName[0] ? pCallbackData->pMessageIdName : "Unknown";
	const char* message = pCallbackData && pCallbackData->pMessage ? pCallbackData->pMessage : "Unknown";

	if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
	{
		KG_LOGE(LM_RENDER, "[Vulkan][%s][Error][%s] %s\n", messageTypeName, messageIdName, message);
		if (messageType & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT)
		{
			KVulkanDebug::Context.DebugDump();
		}
	}
	else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
	{
		KG_LOGW(LM_RENDER, "[Vulkan][%s][Warning][%s] %s\n", messageTypeName, messageIdName, message);
	}
	else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT)
	{
		KG_LOG(LM_RENDER, "[Vulkan][%s][Info][%s] %s\n", messageTypeName, messageIdName, message);
	}
	else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT)
	{
		KG_LOGD(LM_RENDER, "[Vulkan][%s][Verbose][%s] %s\n", messageTypeName, messageIdName, message);
	}
	else
	{
		KG_LOGD(LM_RENDER, "[Vulkan][%s][Unknown][%s] %s\n", messageTypeName, messageIdName, message);
	}

	return VK_FALSE;
}

VkBool32 KVulkanRenderDevice::DebugReportCallback(
	VkDebugReportFlagsEXT flags,
	VkDebugReportObjectTypeEXT objectType,
	uint64_t object,
	size_t location,
	int32_t messageCode,
	const char* pLayerPrefix,
	const char* pMessage,
	void* pUserData
)
{
	const char* messageType = (flags & VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT) ? "Performance" : "Validation";
	const char* messageIdName = pLayerPrefix && pLayerPrefix[0] ? pLayerPrefix : "Unknown";
	const char* message = pMessage ? pMessage : "Unknown";

	if (flags & VK_DEBUG_REPORT_ERROR_BIT_EXT)
	{
		KG_LOGE(LM_RENDER, "[Vulkan][%s][Error][%s] %s\n", messageType, messageIdName, message);
	}
	else if (flags & (VK_DEBUG_REPORT_WARNING_BIT_EXT | VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT))
	{
		KG_LOGW(LM_RENDER, "[Vulkan][%s][Warning][%s] %s\n", messageType, messageIdName, message);
	}
	else if (flags & VK_DEBUG_REPORT_INFORMATION_BIT_EXT)
	{
		KG_LOG(LM_RENDER, "[Vulkan][%s][Info][%s] %s\n", messageType, messageIdName, message);
	}
	else if (flags & VK_DEBUG_REPORT_DEBUG_BIT_EXT)
	{
		KG_LOGD(LM_RENDER, "[Vulkan][%s][Verbose][%s] %s\n", messageType, messageIdName, message);
	}
	else
	{
		KG_LOGD(LM_RENDER, "[Vulkan][%s][Unknown][%s] %s\n", messageType, messageIdName, message);
	}

	return VK_FALSE;
}

bool KVulkanRenderDevice::SetupDebugMessenger()
{
	if (m_EnableValidationLayer)
	{
#ifndef __ANDROID__
		VkDebugUtilsMessengerCreateInfoEXT createInfo = {};
		PopulateDebugUtilsMessengerCreateInfo(createInfo, DebugUtilsMessengerCallback);

		if (CreateDebugUtilsMessengerEXT(m_Instance, &createInfo, nullptr, &m_DebugUtilsMessenger) == VK_SUCCESS)
		{
			return true;
		}
#else
		VkDebugReportCallbackCreateInfoEXT createInfo = {};
		PopulateDebugReportCallbackCreateInfo(createInfo, DebugReportCallback);

		if (CreateDebugReportCallbackEXT(m_Instance, &createInfo, nullptr, &m_DebugReportCallback) == VK_SUCCESS)
		{
			return true;
		}
#endif

		KG_LOGE(LM_RENDER, "Could not setup debug messenger for vulkan");
		return false;
	}
	return true;
}

bool KVulkanRenderDevice::UnsetDebugMessenger()
{
#ifndef __ANDROID__
	if (m_Instance != VK_NULL_HANDLE && m_DebugUtilsMessenger != VK_NULL_HANDLE)
	{
		DestroyDebugUtilsMessengerEXT(m_Instance, m_DebugUtilsMessenger, nullptr);
		m_DebugUtilsMessenger = VK_NULL_HANDLE;
	}
#else
	if (m_Instance != VK_NULL_HANDLE && m_DebugReportCallback != VK_NULL_HANDLE)
	{
		DestroyDebugReportCallbackEXT(m_Instance, m_DebugReportCallback, nullptr);
		m_DebugReportCallback = VK_NULL_HANDLE;
	}
#endif
	return true;
}

bool KVulkanRenderDevice::InitHeapAllocator()
{
	KVulkanHeapAllocator::Init();
	return true;
}

bool KVulkanRenderDevice::UnInitHeapAllocator()
{
	KVulkanHeapAllocator::UnInit();
	return true;
}

bool KVulkanRenderDevice::Init(IKRenderWindow* window)
{
	if (window == nullptr
#if defined(_WIN32)
		|| (window->GetType() != RENDER_WINDOW_HEADLESS && window->GetHWND() == nullptr)
#elif defined(__ANDROID__)
		|| (window->GetType() != RENDER_WINDOW_HEADLESS && window->GetAndroidApp() == nullptr)
#endif
		)
	{
		return false;
	}

	m_pWindow = window;

	// 描述实例
	VkApplicationInfo appInfo = {};
	appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	appInfo.pApplicationName = "KVulkan";
	appInfo.applicationVersion = VK_MAKE_VERSION(1, 2, 0);
	appInfo.pEngineName = "KVulkanEngine";
	appInfo.engineVersion = VK_MAKE_VERSION(1, 2, 0);
	appInfo.apiVersion = VK_API_VERSION_1_2;

	VkValidationFeaturesEXT validationFeatures = {};
	validationFeatures.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
	
	const VkValidationFeatureDisableEXT disables[] =
	{
		VK_VALIDATION_FEATURE_DISABLE_SHADER_VALIDATION_CACHE_EXT
	};
	validationFeatures.disabledValidationFeatureCount = ARRAY_SIZE(disables);
	validationFeatures.pDisabledValidationFeatures = disables;

	//const VkValidationFeatureEnableEXT* enables = nullptr;
	const VkValidationFeatureEnableEXT enables[] =
	{
		// VK_VALIDATION_FEATURE_ENABLE_GPU_ASSISTED_EXT,
		// VK_VALIDATION_FEATURE_ENABLE_GPU_ASSISTED_RESERVE_BINDING_SLOT_EXT,
		VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT,
		// VK_VALIDATION_FEATURE_ENABLE_BEST_PRACTICES_EXT,
		// VK_VALIDATION_FEATURE_ENABLE_DEBUG_PRINTF_EXT,
	};

	validationFeatures.enabledValidationFeatureCount = (enables != nullptr) ? ARRAY_SIZE(enables) : 0;
	validationFeatures.pEnabledValidationFeatures = (validationFeatures.enabledValidationFeatureCount > 0) ? enables : nullptr;

	VkInstanceCreateInfo createInfo = {};
	createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	createInfo.pApplicationInfo = &appInfo;

	VkDebugUtilsMessengerCreateInfoEXT debugCreateInfo = {};
	m_ValidationLayerIdx = -1;
	// 挂接验证层
	if (m_EnableValidationLayer)
	{
		bool bCheckResult = CheckValidationLayerAvailable(m_ValidationLayerIdx);
		if (m_ValidationLayerIdx >= 0)
		{
			createInfo.enabledLayerCount = VALIDATION_LAYER_CANDIDATE[m_ValidationLayerIdx].arraySize;
			createInfo.ppEnabledLayerNames = VALIDATION_LAYER_CANDIDATE[m_ValidationLayerIdx].layers;

			// 输出验证层版本
			std::vector<VkLayerProperties> availableLayers;
			uint32_t layerCount = 0;
			VK_CHECK_OOM(vkEnumerateInstanceLayerProperties(&layerCount, nullptr));
			availableLayers.resize(layerCount);
			VK_CHECK_OOM(vkEnumerateInstanceLayerProperties(&layerCount, availableLayers.data()));

			for (uint32_t i = 0; i < createInfo.enabledLayerCount; ++i)
			{
				KG_LOG(LM_RENDER, "Vulkan validation layer picked [%s]\n", createInfo.ppEnabledLayerNames[i]);

				for (const auto& layer : availableLayers)
				{
					if (strcmp(layer.layerName, createInfo.ppEnabledLayerNames[i]) == 0)
					{
						KG_LOG(LM_RENDER, "		-> Validation layer version: %d.%d.%d (spec: %d, impl: %d)\n",
							VK_VERSION_MAJOR(layer.specVersion),
							VK_VERSION_MINOR(layer.specVersion),
							VK_VERSION_PATCH(layer.specVersion),
							layer.specVersion,
							layer.implementationVersion);
						break;
					}
				}
			}

			createInfo.pNext = &validationFeatures;
		}
		else
		{
			KG_LOGE(LM_RENDER, "Try to find validation layer but fail");
			m_EnableValidationLayer = false;
			KG_LOGE(LM_RENDER, "Set back EnableValidationLayer to false");
			createInfo.enabledLayerCount = 0;
			createInfo.pNext = nullptr;
		}
	}
	else
	{
		createInfo.enabledLayerCount = 0;
		createInfo.pNext = nullptr;
	}

	// 挂接扩展
	std::vector<const char*> extensions;
	ASSERT_RESULT(PopulateInstanceExtensions(extensions));
	createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
	createInfo.ppEnabledExtensionNames = extensions.data();

	if (VK_CHECK_OOM(vkCreateInstance(&createInfo, nullptr, &m_Instance)) == VK_SUCCESS)
	{
		if (!SetupDebugMessenger())
			return false;
		if (!PickPhysicsDevice())
			return false;
		if (!CreateLogicalDevice())
			return false;
		if (!CreatePipelineCache())
			return false;
		if (!CreateCommandPool())
			return false;

		// 实际完成了设备初始化
		if (!InitDeviceGlobal())
			return false;
		if (!InitHeapAllocator())
			return false;

		for (KDeviceInitCallback* callback : m_InitCallback)
		{
			(*callback)();
		}

		m_Initialized = true;
		m_pWindow->SetRenderDevice(this);

#if defined(USE_NSIGHT_AFTERMATH)
		m_GpuCrashTracker = KNEW GpuCrashTracker(KVulkanGlobal::vkCmdSetCheckpointNV, KVulkanGlobal::vkGetQueueCheckpointDataNV);
		((GpuCrashTracker*)m_GpuCrashTracker)->Initialize();
#endif

		return true;
	}
	else
	{
		memset(&m_Instance, 0, sizeof(m_Instance));
	}
	return false;
}

bool KVulkanRenderDevice::UnInit()
{
	Wait();

#if defined(USE_NSIGHT_AFTERMATH)
	if (m_GpuCrashTracker)
	{
		((GpuCrashTracker*)m_GpuCrashTracker)->Deinitialize();
		delete ((GpuCrashTracker*)m_GpuCrashTracker);
		m_GpuCrashTracker = nullptr;
	}
#endif

	if (m_Initialized)
	{
		for (KDeviceUnInitCallback* callback : m_UnInitCallback)
		{
			(*callback)();
		}
		m_Initialized = false;
	}

	if (m_PipelineCache != VK_NULL_HANDLE)
	{
		KVulkanGlobal::pipelineCache = VK_NULL_HANDLE;
#ifdef _WIN32
		if (!KVulkanPipelineCache::Save(m_Device, m_PipelineCache, m_PhysicalDevice.deviceProperties))
		{
			KG_LOGW(LM_RENDER, "Could not persist Vulkan pipeline cache");
		}
#endif
		vkDestroyPipelineCache(m_Device, m_PipelineCache, nullptr);
		m_PipelineCache = VK_NULL_HANDLE;
	}

	if (m_GraphicCommandPool != VK_NULL_HANDLE)
	{
		vkDestroyCommandPool(m_Device, m_GraphicCommandPool, nullptr);
		m_GraphicCommandPool = VK_NULL_HANDLE;
	}

	ReportComputeProfile();
	m_DescriptorManager.UnInit();
	m_BufferManager.UnInit();
	UnInitHeapAllocator();

	UnsetDebugMessenger();

	m_pWindow = nullptr;

	if (m_Device != VK_NULL_HANDLE)
	{
#ifdef VK_EXT_descriptor_buffer
		KRenderGlobal::ApplyDescriptorSetFallback();
		KRenderGlobal::SupportDescriptorBuffer = false;
		KRenderGlobal::EnableDescriptorBuffer = false;
		m_DescriptorBuffer.UnInit();
#endif
		vkDestroyDevice(m_Device, nullptr);
		m_Device = VK_NULL_HANDLE;
	}

	if (m_Instance != VK_NULL_HANDLE)
	{
		vkDestroyInstance(m_Instance, nullptr);
		m_Instance = VK_NULL_HANDLE;
	}

	UnInitDeviceGlobal();
	return true;
}

bool KVulkanRenderDevice::CheckExtentionsSupported(PhysicalDevice& device)
{
	// 确保Vulkan具有我们需要的必要扩展
	device.suitable = true;
	for (const char* requiredExt : DEVICE_DEFAULT_EXTENSIONS)
	{
		if (m_pWindow->GetType() == RENDER_WINDOW_HEADLESS && strcmp(requiredExt, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0)
		{
			continue;
		}
		if (std::find(device.supportedExtensions.begin(), device.supportedExtensions.end(), requiredExt) == device.supportedExtensions.end())
		{
			device.suitable = false;
			break;
		}
	}

	device.supportNVAftermatchExtension = true;
	for (const char* requiredExt : DEVICE_NV_AFTERMATCH_EXTENSIONS)
	{
		if (std::find(device.supportedExtensions.begin(), device.supportedExtensions.end(), requiredExt) == device.supportedExtensions.end())
		{
			device.supportNVAftermatchExtension = false;
			break;
		}
	}

	const auto& features = device.supportedFeatures;
	const auto supports = [&device](const char* name)
	{
		return std::find(device.supportedExtensions.begin(), device.supportedExtensions.end(), name) != device.supportedExtensions.end();
	};
	const bool core12 = device.deviceProperties.apiVersion >= VK_API_VERSION_1_2;
	const bool spirv14 = core12 || std::all_of(std::begin(DEVICE_SPIRV_14_EXTENSIONS), std::end(DEVICE_SPIRV_14_EXTENSIONS), supports);
	device.supportRaytraceExtension = KRenderGlobal::EnableRayTrace && spirv14 && features.rayTracingPipeline.rayTracingPipeline &&
		features.accelerationStructure.accelerationStructure && features.rayQuery.rayQuery &&
		std::all_of(std::begin(DEVICE_RAYTRACE_EXTENSIONS), std::end(DEVICE_RAYTRACE_EXTENSIONS), supports);
	const bool meshTypes = features.shaderFloat16Int8.shaderFloat16 && features.shaderFloat16Int8.shaderInt8 &&
		(core12 || supports(VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME));
	device.supportNVMeshShaderExtension = meshTypes && features.nvMeshShader.meshShader && features.nvMeshShader.taskShader &&
		supports(VK_NV_MESH_SHADER_EXTENSION_NAME);
	device.supportKHRMeshShaderExtension = meshTypes && spirv14 && features.extMeshShader.meshShader && features.extMeshShader.taskShader &&
		supports(VK_EXT_MESH_SHADER_EXTENSION_NAME);

	device.supportDebugMarker = true;
#ifndef VK_USE_DEBUG_UTILS_AS_DEBUG_MARKER
	for (const char* requiredExt : DEBUG_MARKER_EXTENSIONS)
	{
		if (std::find(device.supportedExtensions.begin(), device.supportedExtensions.end(), requiredExt) == device.supportedExtensions.end())
		{
			device.supportDebugMarker = false;
			break;
		}
	}
#endif

	return device.suitable;
}

bool KVulkanRenderDevice::InitDeviceGlobal()
{
	KVulkanGlobal::device = m_Device;
	KVulkanGlobal::pipelineCache = m_PipelineCache;
	KVulkanGlobal::supportRaytrace = m_PhysicalDevice.supportRaytraceExtension;
	KVulkanGlobal::supportNVMeshShader = m_PhysicalDevice.supportNVMeshShaderExtension;
	KVulkanGlobal::supportKHRMeshShader = m_PhysicalDevice.supportKHRMeshShaderExtension;
	KVulkanGlobal::supportDebugMarker = m_PhysicalDevice.supportDebugMarker;
	KVulkanGlobal::instance = m_Instance;
	KVulkanGlobal::physicalDevice = m_PhysicalDevice.device;
	KVulkanGlobal::deviceProperties = m_PhysicalDevice.deviceProperties;
	KVulkanGlobal::deviceFeatures = m_PhysicalDevice.deviceFeatures;

	KVulkanGlobal::graphicsCommandPool = m_GraphicCommandPool;

	assert(m_PhysicalDevice.queueComplete);

	KVulkanGlobal::graphicsFamilyIndices.clear();
	KVulkanGlobal::computeFamilyIndices.clear();
	KVulkanGlobal::transferFamilyIndices.clear();

	bool hasPresentQueue = false;

	for (auto& tuple : m_PhysicalDevice.graphicsFamilyProperties)
	{
		uint32_t familyIndex = std::get<0>(tuple);
		KVulkanGlobal::graphicsFamilyIndices.push_back(familyIndex);

		VkQueueFamilyProperties familyProperty = std::get<1>(tuple);
		if (KVulkanGlobal::graphicsFamilyIndices.size() == 1 && familyProperty.queueCount > 1)
		{
			hasPresentQueue = true;
		}
	}

	for (auto& tuple : m_PhysicalDevice.computeFamilyProperties)
	{
		uint32_t familyIndex = std::get<0>(tuple);
		KVulkanGlobal::computeFamilyIndices.push_back(familyIndex);
	}

	for (auto& tuple : m_PhysicalDevice.transferFamilyProperties)
	{
		uint32_t familyIndex = std::get<0>(tuple);
		KVulkanGlobal::transferFamilyIndices.push_back(familyIndex);
	}

	std::vector<uint32_t>& sharingFamilies = KVulkanGlobal::resourceSharingFamilyIndices;
	sharingFamilies = KVulkanGlobal::graphicsFamilyIndices;
	sharingFamilies.insert(sharingFamilies.end(), KVulkanGlobal::computeFamilyIndices.begin(), KVulkanGlobal::computeFamilyIndices.end());
	sharingFamilies.insert(sharingFamilies.end(), KVulkanGlobal::transferFamilyIndices.begin(), KVulkanGlobal::transferFamilyIndices.end());
	std::sort(sharingFamilies.begin(), sharingFamilies.end());
	sharingFamilies.erase(std::unique(sharingFamilies.begin(), sharingFamilies.end()), sharingFamilies.end());

	KVulkanGlobal::graphicsQueues.resize(KVulkanGlobal::graphicsFamilyIndices.size());
	KVulkanGlobal::computeQueues.resize(KVulkanGlobal::computeFamilyIndices.size());
	KVulkanGlobal::transferQueues.resize(KVulkanGlobal::transferFamilyIndices.size());

	KRenderGlobal::NumExtraGraphicsQueue = (uint32_t)(KVulkanGlobal::graphicsFamilyIndices.size() > 0 ? (KVulkanGlobal::graphicsFamilyIndices.size() - 1) : 0);
	KRenderGlobal::NumComputeQueue = (uint32_t)KVulkanGlobal::computeFamilyIndices.size();
	KRenderGlobal::NumTransferQueue = (uint32_t)KVulkanGlobal::transferFamilyIndices.size();

	KRenderGlobal::SupportAnisotropySample = m_Properties.anisotropySupport;
	KRenderGlobal::SupportCustomBorderColor = m_PhysicalDevice.supportedFeatures.customBorderColor.customBorderColors
		&& m_PhysicalDevice.supportedFeatures.customBorderColor.customBorderColorWithoutFormat;

	KVulkanGlobal::scratchAddressAlignment = std::max<uint32_t>(1u, m_PhysicalDevice.supportedProperties.accelerationStructure.minAccelerationStructureScratchOffsetAlignment);
	KVulkanGlobal::rayTracingPipelineProperties = m_PhysicalDevice.supportedProperties.rayTracingPipeline;
	KVulkanGlobal::accelerationStructureFeatures = m_PhysicalDevice.supportedFeatures.accelerationStructure;
	KVulkanGlobal::nvMeshShaderProperties = m_PhysicalDevice.supportedProperties.nvMeshShader;
	KVulkanGlobal::extMeshShaderProperties = m_PhysicalDevice.supportedProperties.extMeshShader;

	// Function pointers for ray tracing
	KVulkanGlobal::vkGetBufferDeviceAddressKHR = reinterpret_cast<PFN_vkGetBufferDeviceAddressKHR>(vkGetDeviceProcAddr(m_Device,
		m_PhysicalDevice.deviceProperties.apiVersion >= VK_API_VERSION_1_2 ? "vkGetBufferDeviceAddress" : "vkGetBufferDeviceAddressKHR"));
	KVulkanGlobal::vkCmdBuildAccelerationStructuresKHR = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(vkGetDeviceProcAddr(m_Device, "vkCmdBuildAccelerationStructuresKHR"));
	KVulkanGlobal::vkBuildAccelerationStructuresKHR = reinterpret_cast<PFN_vkBuildAccelerationStructuresKHR>(vkGetDeviceProcAddr(m_Device, "vkBuildAccelerationStructuresKHR"));
	KVulkanGlobal::vkCreateAccelerationStructureKHR = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(vkGetDeviceProcAddr(m_Device, "vkCreateAccelerationStructureKHR"));
	KVulkanGlobal::vkDestroyAccelerationStructureKHR = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(vkGetDeviceProcAddr(m_Device, "vkDestroyAccelerationStructureKHR"));
	KVulkanGlobal::vkGetAccelerationStructureBuildSizesKHR = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(vkGetDeviceProcAddr(m_Device, "vkGetAccelerationStructureBuildSizesKHR"));
	KVulkanGlobal::vkGetAccelerationStructureDeviceAddressKHR = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(vkGetDeviceProcAddr(m_Device, "vkGetAccelerationStructureDeviceAddressKHR"));
	KVulkanGlobal::vkCmdTraceRaysKHR = reinterpret_cast<PFN_vkCmdTraceRaysKHR>(vkGetDeviceProcAddr(m_Device, "vkCmdTraceRaysKHR"));
	KVulkanGlobal::vkGetRayTracingShaderGroupHandlesKHR = reinterpret_cast<PFN_vkGetRayTracingShaderGroupHandlesKHR>(vkGetDeviceProcAddr(m_Device, "vkGetRayTracingShaderGroupHandlesKHR"));
	KVulkanGlobal::vkCreateRayTracingPipelinesKHR = reinterpret_cast<PFN_vkCreateRayTracingPipelinesKHR>(vkGetDeviceProcAddr(m_Device, "vkCreateRayTracingPipelinesKHR"));

	// Function pointers for mesh shader
	KVulkanGlobal::vkCmdDrawMeshTasksNV = reinterpret_cast<PFN_vkCmdDrawMeshTasksNV>(vkGetDeviceProcAddr(m_Device, "vkCmdDrawMeshTasksNV"));
	KVulkanGlobal::vkCmdDrawMeshTasksIndirectNV = reinterpret_cast<PFN_vkCmdDrawMeshTasksIndirectNV>(vkGetDeviceProcAddr(m_Device, "vkCmdDrawMeshTasksIndirectNV"));

	KVulkanGlobal::vkCmdDrawMeshTasksEXT = reinterpret_cast<PFN_vkCmdDrawMeshTasksEXT>(vkGetDeviceProcAddr(m_Device, "vkCmdDrawMeshTasksEXT"));
	KVulkanGlobal::vkCmdDrawMeshTasksIndirectEXT = reinterpret_cast<PFN_vkCmdDrawMeshTasksIndirectEXT>(vkGetDeviceProcAddr(m_Device, "vkCmdDrawMeshTasksIndirectEXT"));

	// Function pointers for nsight
	KVulkanGlobal::vkCmdSetCheckpointNV = reinterpret_cast<PFN_vkCmdSetCheckpointNV>(vkGetDeviceProcAddr(m_Device, "vkCmdSetCheckpointNV"));
	KVulkanGlobal::vkGetQueueCheckpointDataNV = reinterpret_cast<PFN_vkGetQueueCheckpointDataNV>(vkGetDeviceProcAddr(m_Device, "vkCmdDrawMeshTasksNV"));

	// Function pointers for debug marker
	KVulkanGlobal::vkDebugMarkerSetObjectTag = reinterpret_cast<PFN_vkDebugMarkerSetObjectTagEXT>(vkGetDeviceProcAddr(m_Device, "vkDebugMarkerSetObjectTagEXT"));
	KVulkanGlobal::vkDebugMarkerSetObjectName = reinterpret_cast<PFN_vkDebugMarkerSetObjectNameEXT>(vkGetDeviceProcAddr(m_Device, "vkDebugMarkerSetObjectNameEXT"));
	KVulkanGlobal::vkCmdDebugMarkerBegin = reinterpret_cast<PFN_vkCmdDebugMarkerBeginEXT>(vkGetDeviceProcAddr(m_Device, "vkCmdDebugMarkerBeginEXT"));
	KVulkanGlobal::vkCmdDebugMarkerEnd = reinterpret_cast<PFN_vkCmdDebugMarkerEndEXT>(vkGetDeviceProcAddr(m_Device, "vkCmdDebugMarkerEndEXT"));
	KVulkanGlobal::vkCmdDebugMarkerInsert = reinterpret_cast<PFN_vkCmdDebugMarkerInsertEXT>(vkGetDeviceProcAddr(m_Device, "vkCmdDebugMarkerInsertEXT"));

	// Function pointers for debug util
	KVulkanGlobal::vkSetDebugUtilsObjectTag = reinterpret_cast<PFN_vkSetDebugUtilsObjectTagEXT>(vkGetDeviceProcAddr(m_Device, "vkSetDebugUtilsObjectTagEXT"));
	KVulkanGlobal::vkSetDebugUtilsObjectName = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(vkGetDeviceProcAddr(m_Device, "vkSetDebugUtilsObjectNameEXT"));
	KVulkanGlobal::vkCmdBeginDebugUtilsLabel = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(vkGetDeviceProcAddr(m_Device, "vkCmdBeginDebugUtilsLabelEXT"));
	KVulkanGlobal::vkCmdEndDebugUtilsLabel = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(vkGetDeviceProcAddr(m_Device, "vkCmdEndDebugUtilsLabelEXT"));
	KVulkanGlobal::vkCmdInsertDebugUtilsLabel = reinterpret_cast<PFN_vkCmdInsertDebugUtilsLabelEXT>(vkGetDeviceProcAddr(m_Device, "vkCmdInsertDebugUtilsLabelEXT"));

	KVulkanGlobal::deviceReady = true;

	// Setup queues
	for (size_t i = 0; i < KVulkanGlobal::graphicsFamilyIndices.size(); ++i)
	{
		if (i == 0 && hasPresentQueue)
		{
			vkGetDeviceQueue(m_Device, KVulkanGlobal::graphicsFamilyIndices[i], 1, &KVulkanGlobal::graphicsQueues[i]);
		}
		else
		{
			vkGetDeviceQueue(m_Device, KVulkanGlobal::graphicsFamilyIndices[i], 0, &KVulkanGlobal::graphicsQueues[i]);
		}
		KVulkanHelper::DebugUtilsSetObjectName(m_Device, (uint64_t)KVulkanGlobal::graphicsQueues[i], VK_OBJECT_TYPE_QUEUE, ("GraphicsQueues_" + std::to_string(i)).c_str());
	}
	for (size_t i = 0; i < KVulkanGlobal::computeFamilyIndices.size(); ++i)
	{
		vkGetDeviceQueue(m_Device, KVulkanGlobal::computeFamilyIndices[i], 0, &KVulkanGlobal::computeQueues[i]);
		KVulkanHelper::DebugUtilsSetObjectName(m_Device, (uint64_t)KVulkanGlobal::computeQueues[i], VK_OBJECT_TYPE_QUEUE, ("ComputeQueues_" + std::to_string(i)).c_str());
	}
	for (size_t i = 0; i < KVulkanGlobal::transferQueues.size(); ++i)
	{
		vkGetDeviceQueue(m_Device, KVulkanGlobal::transferFamilyIndices[i], 0, &KVulkanGlobal::transferQueues[i]);
		KVulkanHelper::DebugUtilsSetObjectName(m_Device, (uint64_t)KVulkanGlobal::transferQueues[i], VK_OBJECT_TYPE_QUEUE, ("TransferQueues_" + std::to_string(i)).c_str());
	}

	vkGetDeviceQueue(m_Device, KVulkanGlobal::graphicsFamilyIndices[0], 0, &KVulkanGlobal::presentQueue);

	KVulkanHelper::DebugUtilsSetObjectName(m_Device, (uint64_t)KVulkanGlobal::presentQueue, VK_OBJECT_TYPE_QUEUE, "PresentQueue");

	return true;
}

bool KVulkanRenderDevice::UnInitDeviceGlobal()
{
	KVulkanGlobal::deviceReady = false;
	KVulkanGlobal::supportRaytrace = false;
	KVulkanGlobal::supportNVMeshShader = false;
	KVulkanGlobal::supportKHRMeshShader = false;
	KVulkanGlobal::supportDebugMarker = false;
	KVulkanGlobal::instance = VK_NULL_HANDLE;
	KVulkanGlobal::device = VK_NULL_HANDLE;
#ifdef VK_KHR_dynamic_rendering
	KVulkanGlobal::beginRendering = nullptr;
	KVulkanGlobal::endRendering = nullptr;
#endif
	KVulkanGlobal::physicalDevice = VK_NULL_HANDLE;
	KVulkanGlobal::graphicsCommandPool = VK_NULL_HANDLE;

	KVulkanGlobal::vkGetBufferDeviceAddressKHR = VK_NULL_HANDLE;
	KVulkanGlobal::vkCreateAccelerationStructureKHR = VK_NULL_HANDLE;
	KVulkanGlobal::vkDestroyAccelerationStructureKHR = VK_NULL_HANDLE;
	KVulkanGlobal::vkGetAccelerationStructureBuildSizesKHR = VK_NULL_HANDLE;
	KVulkanGlobal::vkGetAccelerationStructureDeviceAddressKHR = VK_NULL_HANDLE;
	KVulkanGlobal::vkBuildAccelerationStructuresKHR = VK_NULL_HANDLE;
	KVulkanGlobal::vkCmdBuildAccelerationStructuresKHR = VK_NULL_HANDLE;
	KVulkanGlobal::vkCmdTraceRaysKHR = VK_NULL_HANDLE;
	KVulkanGlobal::vkGetRayTracingShaderGroupHandlesKHR = VK_NULL_HANDLE;
	KVulkanGlobal::vkCreateRayTracingPipelinesKHR = VK_NULL_HANDLE;

	KVulkanGlobal::graphicsFamilyIndices = {};
	KVulkanGlobal::computeFamilyIndices = {};
	KVulkanGlobal::transferFamilyIndices = {};
	KVulkanGlobal::resourceSharingFamilyIndices.clear();

	KVulkanGlobal::graphicsQueues = {};
	KVulkanGlobal::computeQueues = {};
	KVulkanGlobal::transferQueues = {};
	KVulkanGlobal::presentQueue = VK_NULL_HANDEL;

	return true;
}

bool KVulkanRenderDevice::CreateSemaphore(IKSemaphorePtr& semaphore)
{
	semaphore = IKSemaphorePtr(KNEW KVulkanSemaphore());
	return true;
}

bool KVulkanRenderDevice::CreateFence(IKFencePtr& fence)
{
	fence = IKFencePtr(KNEW KVulkanFence());
	return true;
}

bool KVulkanRenderDevice::CreateQueue(IKQueuePtr& queue)
{
	queue = IKQueuePtr(KNEW KVulkanQueue());
	return true;
}

bool KVulkanRenderDevice::CreateShader(IKShaderPtr& shader)
{
	shader = IKShaderPtr(KNEW KVulkanShader());
	return true;
}

bool KVulkanRenderDevice::CreateVertexBuffer(IKVertexBufferPtr& buffer)
{
	buffer = IKVertexBufferPtr(static_cast<IKVertexBuffer*>(KNEW KVulkanVertexBuffer()));
	return true;
}

bool KVulkanRenderDevice::CreateIndexBuffer(IKIndexBufferPtr& buffer)
{
	buffer = IKIndexBufferPtr(static_cast<IKIndexBuffer*>(KNEW KVulkanIndexBuffer()));
	return true;
}

bool KVulkanRenderDevice::CreateStorageBuffer(IKStorageBufferPtr& buffer)
{
	buffer = IKStorageBufferPtr(static_cast<IKStorageBuffer*>(KNEW KVulkanStorageBuffer()));
	return true;
}

bool KVulkanRenderDevice::CreateUniformBuffer(IKUniformBufferPtr& buffer)
{
	buffer = IKUniformBufferPtr(static_cast<IKUniformBuffer*>(KNEW KVulkanUniformBuffer()));
	return true;
}

bool KVulkanRenderDevice::CreateAccelerationStructure(IKAccelerationStructurePtr& as)
{
	as = IKAccelerationStructurePtr(static_cast<IKAccelerationStructure*>(KNEW KVulkanAccelerationStructure()));
	return true;
}

bool KVulkanRenderDevice::CreateTexture(IKTexturePtr& texture)
{
	texture = IKTexturePtr(static_cast<IKTexture*>(KNEW KVulkanTexture()));
	return true;
}

bool KVulkanRenderDevice::CreateSampler(IKSamplerPtr& sampler)
{
	sampler = IKSamplerPtr(static_cast<IKSampler*>(KNEW KVulkanSampler()));
	return true;
}

bool KVulkanRenderDevice::CreateSwapChain(IKSwapChainPtr& swapChain)
{
	swapChain = IKSwapChainPtr(static_cast<IKSwapChain*>(KNEW KVulkanSwapChain()));
	return true;
}

bool KVulkanRenderDevice::CreateUIOverlay(IKUIOverlayPtr& ui)
{
	ui = IKUIOverlayPtr(static_cast<IKUIOverlay*>(KNEW KVulkanUIOverlay()));
	return true;
}

bool KVulkanRenderDevice::CreateRenderPass(IKRenderPassPtr& renderPass)
{
	renderPass = IKRenderPassPtr(static_cast<IKRenderPass*>(KNEW KVulkanRenderPass()));
	return true;
}

bool KVulkanRenderDevice::CreateRenderTarget(IKRenderTargetPtr& target)
{
	target = IKRenderTargetPtr(KNEW KVulkanRenderTarget());
	return true;
}

bool KVulkanRenderDevice::CreatePipeline(IKPipelinePtr& pipeline, KPipelineBindingMode preferred)
{
	pipeline = IKPipelinePtr(KNEW KVulkanPipeline(preferred == KPipelineBindingMode::DescriptorBuffer && KRenderGlobal::SupportDescriptorBuffer));
	return true;
}

bool KVulkanRenderDevice::CreatePipelineLayout(IKPipelineLayoutPtr& pipelineLayout)
{
	pipelineLayout = IKPipelineLayoutPtr(KNEW KVulkanPipelineLayout());
	return true;
}

bool KVulkanRenderDevice::CreatePipelineHandle(IKPipelineHandlePtr& pipelineHandle)
{
	pipelineHandle = IKPipelineHandlePtr(KNEW KVulkanPipelineHandle());
	return true;
}

bool KVulkanRenderDevice::CreateRayTracePipeline(IKRayTracePipelinePtr& raytrace)
{
	raytrace = IKRayTracePipelinePtr(KNEW KVulkanRayTracePipeline());
	return true;
}

bool KVulkanRenderDevice::CreateComputePipeline(IKComputePipelinePtr& compute)
{
	compute = IKComputePipelinePtr(KNEW KVulkanComputePipeline());
	return true;
}

bool KVulkanRenderDevice::SetCheckPointMarker(IKCommandBuffer* commandBuffer, uint32_t frameNum, const char* marker)
{
#if USE_NSIGHT_AFTERMATH
	VkCommandBuffer vkCommandBuffer = ((KVulkanCommandBuffer*)commandBuffer)->GetVkHandle();
	((GpuCrashTracker*)m_GpuCrashTracker)->SetCheckpointMarker(vkCommandBuffer, frameNum, marker);
#endif
	return true;
}

bool KVulkanRenderDevice::QueryProperty(KRenderDeviceProperties** ppProperty)
{
	if (ppProperty)
	{
		// 保留初始化前查询默认能力的接口语义，避免使用尚未有效的物理设备句柄。
		m_Properties.r16fStorageImageSupport = false;
		m_Properties.rgba16fStorageImageSupport = false;
		m_Properties.r32uiStorageImageSupport = false;
		m_Properties.r32uiStorageImageAtomic3DSupport = false;
		m_Properties.r32fStorageImageSupport = false;
		m_Properties.rgba8UnormColorAttachmentSupport = false;
		m_Properties.maxColorAttachments = 0;
		m_Properties.maxFragmentOutputAttachments = 0;
		if (KVulkanGlobal::deviceReady && KVulkanGlobal::physicalDevice != VK_NULL_HANDLE)
		{
			const VkFormatFeatureFlags requiredR16F = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
			const VkFormatFeatureFlags requiredColorStorage =
				VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;

			m_Properties.r16fStorageImageSupport = KVulkanGlobal::deviceFeatures.shaderStorageImageExtendedFormats &&
				KVulkanHelper::IsFormatSupported(KVulkanGlobal::physicalDevice, VK_FORMAT_R16_SFLOAT, VK_IMAGE_TILING_OPTIMAL, requiredR16F);
			m_Properties.rgba16fStorageImageSupport =
				KVulkanHelper::IsFormatSupported(KVulkanGlobal::physicalDevice, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_TILING_OPTIMAL, requiredColorStorage);
			// InitStorage uses sampled/storage and transfer source/destination, without linear filtering.
			m_Properties.r32uiStorageImageSupport = KVulkanHelper::IsFormatSupported(KVulkanGlobal::physicalDevice,
				VK_FORMAT_R32_UINT, VK_IMAGE_TILING_OPTIMAL, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
				VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT);
			if (m_Properties.r32uiStorageImageSupport &&
				KVulkanHelper::IsFormatSupported(KVulkanGlobal::physicalDevice,
					VK_FORMAT_R32_UINT, VK_IMAGE_TILING_OPTIMAL, VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT))
			{
				VkImageFormatProperties imgProps = {};
				const VkImageUsageFlags storage3DUsage =
					VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
					VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
				m_Properties.r32uiStorageImageAtomic3DSupport =
					(vkGetPhysicalDeviceImageFormatProperties(
						KVulkanGlobal::physicalDevice,
						VK_FORMAT_R32_UINT,
						VK_IMAGE_TYPE_3D,
						VK_IMAGE_TILING_OPTIMAL,
						storage3DUsage,
						VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
						&imgProps) == VK_SUCCESS);
			}
			m_Properties.r32fStorageImageSupport = KVulkanHelper::IsFormatSupported(KVulkanGlobal::physicalDevice,
				VK_FORMAT_R32_SFLOAT, VK_IMAGE_TILING_OPTIMAL, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
				VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT);
			m_Properties.rgba8UnormColorAttachmentSupport =
				KVulkanHelper::IsFormatSupported(KVulkanGlobal::physicalDevice, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TILING_OPTIMAL, requiredColorStorage);

			m_Properties.maxColorAttachments = KVulkanGlobal::deviceProperties.limits.maxColorAttachments;
			m_Properties.maxFragmentOutputAttachments = KVulkanGlobal::deviceProperties.limits.maxFragmentOutputAttachments;
		}
		*ppProperty = &m_Properties;
		return true;
	}
	return false;
}

bool KVulkanRenderDevice::CreateCommandPool(IKCommandPoolPtr& pool)
{
	pool = IKCommandPoolPtr(KNEW KVulkanCommandPool());
	return true;
}

bool KVulkanRenderDevice::CreateQuery(IKQueryPtr& query)
{
	query = IKQueryPtr(KNEW KVulkanQuery());
	return true;
}

void KVulkanRenderDevice::RegisterCommandPool(KVulkanCommandPool* pool)
{
	m_CommandPools.insert(pool);
}

void KVulkanRenderDevice::UnRegisterCommandPool(KVulkanCommandPool* pool)
{
	m_CommandPools.erase(pool);
}

void KVulkanRenderDevice::RecycleCompletedFrameResources(uint64_t completedFrame)
{
#ifdef VK_EXT_descriptor_buffer
	m_DescriptorBuffer.Recycle(completedFrame);
#endif
	m_BufferManager.RecycleFrameAllocations(completedFrame);
	for (KVulkanCommandPool* pool : m_CommandPools) pool->RecycleFrameAllocations(completedFrame);
	m_DescriptorManager.RecycleFrameAllocations(completedFrame);
}

void KVulkanRenderDevice::ReleaseUnusedMemory()
{
	KVulkanHeapAllocator::ReleaseUnusedPages();
}

bool KVulkanRenderDevice::Wait()
{
	if (m_Device != VK_NULL_HANDLE)
	{
		return KVulkanGlobal::DeviceWaitIdle(m_Device) == VK_SUCCESS;
	}
	return false;
}

bool KVulkanRenderDevice::Tick()
{
	KVulkanHeapAllocator::Tick();
	return true;
}

bool KVulkanRenderDevice::RegisterDeviceInitCallback(KDeviceInitCallback* callback)
{
	if (callback)
	{
		m_InitCallback.insert(callback);
		return true;
	}
	return false;
}

bool KVulkanRenderDevice::UnRegisterDeviceInitCallback(KDeviceInitCallback* callback)
{
	if (callback)
	{
		auto it = m_InitCallback.find(callback);
		if (it != m_InitCallback.end())
		{
			m_InitCallback.erase(it);
			return true;
		}
	}
	return false;
}

bool KVulkanRenderDevice::RegisterDeviceUnInitCallback(KDeviceUnInitCallback* callback)
{
	if (callback)
	{
		m_UnInitCallback.insert(callback);
		return true;
	}
	return false;
}

bool KVulkanRenderDevice::UnRegisterDeviceUnInitCallback(KDeviceUnInitCallback* callback)
{
	if (callback)
	{
		auto it = m_UnInitCallback.find(callback);
		if (it != m_UnInitCallback.end())
		{
			m_UnInitCallback.erase(it);
			return true;
		}
	}
	return false;
}

IKRenderWindow* KVulkanRenderDevice::GetMainWindow()
{
	return m_pWindow;
}

/*
总共有三个入口可以侦查并促发到交换链重建
1.glfw窗口大小改变
2.vkAcquireNextImageKHR
3.vkQueuePresentKHR
技术上只有要一个入口成功合理的创建了交换链之后
vkAcquireNextImageKHR或者vkQueuePresentKHR不会侦查到交换链需要重新创建
*/
bool KVulkanRenderDevice::RecreateSwapChain(IKSwapChain* swapChain)
{
	if (swapChain)
	{
		IKRenderWindow* window = swapChain->GetWindow();

		if (window->IsMinimized())
		{
			return false;
		}

		const VkResult result = KVulkanGlobal::DeviceWaitIdle(m_Device);
		VK_ASSERT_RESULT(result);
		if (result != VK_SUCCESS)
		{
			return false;
		}
		if (window->GetType() == RENDER_WINDOW_HEADLESS)
		{
			return static_cast<KHeadlessSwapChain*>(swapChain)->Recreate();
		}
		return static_cast<KVulkanSwapChain*>(swapChain)->Recreate();
	}
	return false;
}

// 平台相关的脏东西放到最下面
#if defined(_WIN32)
#	pragma warning (disable : 4005)
#	include <Windows.h>
#	include "vulkan/vulkan_win32.h"
#elif defined(__ANDROID__)
#	include "vulkan/vulkan_android.h"
#	include "android_native_app_glue.h"
#endif

bool KVulkanRenderDevice::PopulateInstanceExtensions(std::vector<const char*>& extensions)
{
	extensions.clear();
#if defined(_WIN32)
	if (m_pWindow->GetType() != RENDER_WINDOW_HEADLESS)
	{
		extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
		extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
	}
#ifndef VK_USE_DEBUG_UTILS_AS_DEBUG_MARKER
	if (m_EnableValidationLayer)
#endif
	{
		extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
		extensions.push_back(VK_EXT_DEBUG_REPORT_EXTENSION_NAME);
	}
	extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
	return true;
#elif defined(__ANDROID__)
	if (m_pWindow->GetType() != RENDER_WINDOW_HEADLESS)
	{
		extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
		extensions.push_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);
	}
#ifdef VK_USE_DEBUG_UTILS_AS_DEBUG_MARKER
	extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
#endif
	if (m_EnableValidationLayer)
	{
		extensions.push_back(VK_EXT_DEBUG_REPORT_EXTENSION_NAME);
	}
	return true;
#else
	return false;
#endif
}
