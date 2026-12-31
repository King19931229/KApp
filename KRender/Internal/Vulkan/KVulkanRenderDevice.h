#pragma once
#include "Interface/IKRenderDevice.h"
#include "Interface/IKCommandBuffer.h"
#include "Interface/IKRenderWindow.h"
#include "Internal/KRenderThreadPool.h"

#include "KVulkanHeapAllocator.h"
#include "KVulkanBufferManager.h"
#include "KVulkanDescriptorManager.h"
#include "KVulkanDescriptorBuffer.h"
#include "KVulkanHelper.h"
#include "KVulkanSwapChain.h"

#include "Internal/Object/KSkyBox.h"
#include "Internal/Shadow/KShadowMap.h"

#include "KBase/Publish/KThreadPool.h"
#include "KBase/Publish/KTimer.h"

#include "Internal/KRenderGlobal.h"

#include "Publish/KCamera.h"
#include "Interface/IKGizmo.h"

#include <algorithm>
#include <vector>

#ifndef __ANDROID__
#include "GLFW/glfw3.h"
#else

#endif

class KVulkanCommandPool;

class KVulkanRenderDevice : public IKRenderDevice
{
	struct SupportedFeatures
	{
		VkPhysicalDeviceTimelineSemaphoreFeatures timelineSemaphore = {};
		VkPhysicalDevice8BitStorageFeatures storage8Bit = {};
		VkPhysicalDeviceBufferDeviceAddressFeatures bufferDeviceAddress = {};
#ifdef VK_EXT_descriptor_buffer
		VkPhysicalDeviceDescriptorBufferFeaturesEXT descriptorBuffer = {};
#endif
		VkPhysicalDeviceDescriptorIndexingFeatures descriptorIndexing = {};
		VkPhysicalDeviceRayTracingPipelineFeaturesKHR rayTracingPipeline = {};
		VkPhysicalDeviceAccelerationStructureFeaturesKHR accelerationStructure = {};
		VkPhysicalDeviceRayQueryFeaturesKHR rayQuery = {};
		VkPhysicalDeviceMeshShaderFeaturesNV nvMeshShader = {};
		VkPhysicalDeviceMeshShaderFeaturesEXT extMeshShader = {};
		VkPhysicalDeviceShaderFloat16Int8Features shaderFloat16Int8 = {};
		VkPhysicalDeviceDiagnosticsConfigFeaturesNV diagnosticsConfig = {};
		VkPhysicalDeviceCustomBorderColorFeaturesEXT customBorderColor = {};
	};

	struct SupportedProperties
	{
		VkPhysicalDeviceAccelerationStructurePropertiesKHR accelerationStructure = {};
		VkPhysicalDeviceRayTracingPipelinePropertiesKHR rayTracingPipeline = {};
		VkPhysicalDeviceMeshShaderPropertiesNV nvMeshShader = {};
		VkPhysicalDeviceMeshShaderPropertiesEXT extMeshShader = {};
	};

	struct PhysicalDevice
	{
		VkPhysicalDevice device;
		VkPhysicalDeviceProperties deviceProperties;
		VkPhysicalDeviceFeatures deviceFeatures;
		SupportedFeatures supportedFeatures;
		SupportedProperties supportedProperties;

		std::vector<VkQueueFamilyProperties> allFamilyProperties;
		std::vector<std::tuple<uint32_t, VkQueueFamilyProperties>> graphicsFamilyProperties;
		std::vector<std::tuple<uint32_t, VkQueueFamilyProperties>> computeFamilyProperties;
		std::vector<std::tuple<uint32_t, VkQueueFamilyProperties>> transferFamilyProperties;

		std::vector<std::string> supportedExtensions;

		bool queueComplete;
		bool suitable;
		bool supportRaytraceExtension;
		bool supportNVAftermatchExtension;
		bool supportNVMeshShaderExtension;
		bool supportKHRMeshShaderExtension;
		bool supportDebugMarker;
		int score;

		PhysicalDevice()
		{
			device = VK_NULL_HANDEL;
			deviceProperties = {};
			deviceFeatures = {};
			supportedFeatures = {};
			supportedProperties = {};
			allFamilyProperties = {};
			graphicsFamilyProperties = {};
			computeFamilyProperties = {};
			transferFamilyProperties = {};
			supportedExtensions = {};
			queueComplete = false;
			suitable = false;
			supportRaytraceExtension = false;
			supportNVAftermatchExtension = false;
			supportNVMeshShaderExtension = false;
			supportKHRMeshShaderExtension = false;
			supportDebugMarker = false;
			score = 0;
		}
	};
protected:
	KVulkanBufferManager m_BufferManager;
	KVulkanDescriptorManager m_DescriptorManager;
#ifdef VK_EXT_descriptor_buffer
	KVulkanDescriptorBuffer m_DescriptorBuffer;
#endif
	std::unordered_set<KVulkanCommandPool*> m_CommandPools;
	KRenderDeviceProperties m_Properties;
	IKRenderWindow* m_pWindow;	
	VkInstance m_Instance;
	VkDevice m_Device;

	VkPipelineCache m_PipelineCache;
	VkCommandPool m_GraphicCommandPool;
	int32_t m_ValidationLayerIdx;
	bool m_EnableValidationLayer;
	bool m_Initialized;

	VkDebugUtilsMessengerEXT m_DebugUtilsMessenger;
	VkDebugReportCallbackEXT m_DebugReportCallback;
	PhysicalDevice m_PhysicalDevice;

	void* m_GpuCrashTracker;

	typedef std::unordered_set<KDeviceInitCallback*> DeviceInitCallbackSet;
	DeviceInitCallbackSet m_InitCallback;

	typedef std::unordered_set<KDeviceUnInitCallback*> DeviceUnInitCallbackSet;
	DeviceUnInitCallbackSet m_UnInitCallback;

	bool PopulateInstanceExtensions(std::vector<const char*>& extensions);
	bool CheckValidationLayerAvailable(int32_t& candidateIdx);
	bool SetupDebugMessenger();
	bool UnsetDebugMessenger();

	bool InitHeapAllocator();
	bool UnInitHeapAllocator();

	bool CheckDeviceSuitable(PhysicalDevice& device);

	bool FindQueue(PhysicalDevice& device, VkQueueFlags bits, const std::vector<uint32_t>& forbidQueueFamilies, uint32_t& queueFamilyIndex, VkQueueFamilyProperties& queueFamilyProperties);
	bool CheckExtentionsSupported(PhysicalDevice& device);
	PhysicalDevice GetPhysicalDeviceProperty(VkPhysicalDevice device);

	void QuerySupportedProperties(PhysicalDevice& device);
	void QuerySupportedFeatures(PhysicalDevice& device);
	void* GetEnabledFeatures();

	bool PickPhysicsDevice();
	bool CreateLogicalDevice();
	bool CreatePipelineCache();
	bool CreateCommandPool();

	bool InitDeviceGlobal();
	bool UnInitDeviceGlobal();

	static VKAPI_ATTR VkBool32 VKAPI_CALL DebugUtilsMessengerCallback(
		VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
		VkDebugUtilsMessageTypeFlagsEXT messageType,
		const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
		void* pUserData
	);

	static VKAPI_ATTR VkBool32 VKAPI_CALL DebugReportCallback(
		VkDebugReportFlagsEXT flags,
		VkDebugReportObjectTypeEXT objectType,
		uint64_t object,
		size_t location,
		int32_t messageCode,
		const char *pLayerPrefix,
		const char *pMessage,
		void *pUserData
	);

public:
	KVulkanRenderDevice();
	virtual ~KVulkanRenderDevice();

	virtual bool Init(IKRenderWindow* window);
	virtual bool UnInit();

	virtual bool CreateSemaphore(IKSemaphorePtr& semaphore);
	virtual bool CreateFence(IKFencePtr& fence);
	virtual bool CreateQueue(IKQueuePtr& queue);

	virtual bool CreateShader(IKShaderPtr& shader);

	virtual bool CreateVertexBuffer(IKVertexBufferPtr& buffer);
	virtual bool CreateIndexBuffer(IKIndexBufferPtr& buffer);
	virtual bool CreateStorageBuffer(IKStorageBufferPtr& buffer);
	virtual bool CreateUniformBuffer(IKUniformBufferPtr& buffer);

	virtual bool CreateAccelerationStructure(IKAccelerationStructurePtr& as);

	virtual bool CreateTexture(IKTexturePtr& texture);
	virtual bool CreateSampler(IKSamplerPtr& sampler);

	virtual bool CreateRenderTarget(IKRenderTargetPtr& target);
	bool CreatePipeline(IKPipelinePtr& pipeline, KPipelineBindingMode preferred = KPipelineBindingMode::DescriptorSets) override;
	virtual bool CreatePipelineLayout(IKPipelineLayoutPtr& pipelineLayout);
	virtual bool CreatePipelineHandle(IKPipelineHandlePtr& pipelineHandle);
	virtual bool CreateRayTracePipeline(IKRayTracePipelinePtr& raytrace);

	virtual bool CreateComputePipeline(IKComputePipelinePtr& compute);

	virtual bool CreateCommandPool(IKCommandPoolPtr& pool);

	virtual bool CreateQuery(IKQueryPtr& query);
	virtual bool CreateSwapChain(IKSwapChainPtr& swapChain);

	virtual bool CreateUIOverlay(IKUIOverlayPtr& ui);

	virtual bool CreateRenderPass(IKRenderPassPtr& renderPass);

	KVulkanBufferManager& GetBufferManager() { return m_BufferManager; }
#ifdef VK_EXT_descriptor_buffer
	KVulkanDescriptorBuffer& GetDescriptorBuffer() { return m_DescriptorBuffer; }
#endif
	KVulkanDescriptorManager& GetDescriptorManager() { return m_DescriptorManager; }
	void RegisterCommandPool(KVulkanCommandPool* pool);
	void UnRegisterCommandPool(KVulkanCommandPool* pool);
	void RecycleCompletedFrameResources(uint64_t completedFrame) override;
	void ReleaseUnusedMemory() override;

	virtual bool Wait();
	virtual bool Tick();

	virtual bool RecreateSwapChain(IKSwapChain* swapChain);

	virtual bool RegisterDeviceInitCallback(KDeviceInitCallback* callback);
	virtual bool UnRegisterDeviceInitCallback(KDeviceInitCallback* callback);

	virtual bool RegisterDeviceUnInitCallback(KDeviceUnInitCallback* callback);
	virtual bool UnRegisterDeviceUnInitCallback(KDeviceUnInitCallback* callback);

	virtual bool QueryProperty(KRenderDeviceProperties** ppProperty);

	virtual IKRenderWindow* GetMainWindow();

	virtual bool SetCheckPointMarker(IKCommandBuffer* commandBuffer, uint32_t frameNum, const char* marker);
};
