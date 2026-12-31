#include "KRenderGlobal.h"
#include "KBase/Interface/IKLog.h"
#include <atomic>

namespace KRenderGlobal
{
	EGIMethod GIMethod = SDF_GI;
	EDepthPeelingMethod DepthPeelingMethod = ABUFFER_DEPTH_PEELING;

	KFrameResourceManager FrameResourceManager;
	KShaderManager ShaderManager;
	KMeshManager MeshManager;
	KTextureManager TextureManager;
	KSamplerManager SamplerManager;
	KMaterialManager MaterialManager;

	static std::atomic<uint64_t> MaterialRevision{0};

	void NotifyMaterialChanged()
	{
		MaterialRevision.fetch_add(1, std::memory_order_release);
	}

	uint64_t GetMaterialRevision()
	{
		return MaterialRevision.load(std::memory_order_acquire);
	}

	KDynamicConstantBufferManager DynamicConstantBufferManager;
	KInstanceBufferManager InstanceBufferManager;
	KPipelineManager PipelineManager;

	KPostProcessManager PostProcessManager;
	KRayTraceManager RayTraceManager;

	KVirtualGeometryManager VirtualGeometryManager;
	KVirtualTextureManager VirtualTextureManager;

	KGPUScene GPUScene;

	KDeferredRenderer DeferredRenderer;

	KSkyBox SkyBox;
	KSkyAtmosphere SkyAtmosphere;
	KVolumetricCloud VolumetricCloud;
	KPrefilerCubeMap CubeMap;
	KWhiteFurnace WhiteFurnace;
	KGBuffer GBuffer;
	KDepthPeeling DepthPeeling;
	KABufferDepthPeeling ABufferDepthPeeling;
	KHiZBuffer HiZBuffer;
	KHiZOcclusion HiZOcclusion;
	KOcclusionBox OcclusionBox;
	KShadowMap ShadowMap;
	KCascadedShadowMap CascadedShadowMap;
	KLightManager LightManager;
	KRTAO RTAO;
	KVoxilzer Voxilzer;
	KClipmapVoxilzer ClipmapVoxilzer;
	KMeshSDFManager MeshSDFManager;
	KGlobalSDFClipmap GlobalSDFClipmap;
	KSDFGI SDFGI;
	KVolumetricFog VolumetricFog;
	KScreenSpaceReflection ScreenSpaceReflection;
	KWorldDiffuseGICache WorldDiffuseGICache;
	KDepthOfField DepthOfField;
	KHDRPostProcess HDRPostProcess;
	KTemporalAntiAliasing TemporalAntiAliasing;

	KQuadDataProvider QuadDataProvider;

	KFrameGraph FrameGraph;

	KRenderScene Scene;

	KRenderer Renderer;

	KRHIImmediateCommandList ImmediateCommandList;

	KStatistics Statistics;

	bool EnableRayTrace = true;
	bool SupportAnisotropySample = true;
	bool SupportCustomBorderColor = false;
	bool EnableMultithreadRender = true;
	bool EnableRHIImmediate = false;
	bool SupportDescriptorBuffer = false;
	bool EnableDescriptorBuffer = false;
	static std::atomic<bool> descriptorSetFallbackRequested{ false };

	void RequestDescriptorSetFallback(const char* reason)
	{
		if (!descriptorSetFallbackRequested.exchange(true))
		{
			KG_LOGE(LM_RENDER, "%s. Switching to descriptor sets next frame.", reason);
		}
	}

	void ApplyDescriptorSetFallback()
	{
		if (descriptorSetFallbackRequested.exchange(false)) EnableDescriptorBuffer = false;
	}

	bool EnableAsyncLoad = true;
	bool EnableAsyncShaderCompile = true;
	bool EnableGPUScene = false;
	bool AutoGPUDrivenRaster = false;
	int StaticMeshLODOverride = -1;
	bool EnableAsyncCompute = false;
	bool EnablePeeling = false;
	bool InEditor = false;
	bool ShaderDevelopmentMode = true;

	uint64_t CurrentFrameNum = 0;

	uint32_t MinExtraGraphicsQueueNum = 1;
	uint32_t MinComputeQueueNum = 1;
	uint32_t MinTransferQueueNum = 1;

	uint32_t NumExtraGraphicsQueue = 0;
	uint32_t NumComputeQueue = 0;
	uint32_t NumTransferQueue = 0;

	IKRenderWindow* MainWindow = nullptr;
	IKRenderDevice* RenderDevice = nullptr;
}
