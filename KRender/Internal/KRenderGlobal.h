#pragma once

#include "Internal/Manager/KFrameResourceManager.h"
#include "Internal/Manager/KShaderManager.h"
#include "Internal/Manager/KMeshManager.h"
#include "Internal/Manager/KTextureManager.h"
#include "Internal/Manager/KSamplerManager.h"
#include "Internal/Manager/KMaterialManager.h"
#include "Internal/Manager/KDynamicConstantBufferManager.h"
#include "Internal/Manager/KInstanceBufferManager.h"
#include "Internal/Manager/KPipelineManager.h"

#include "Internal/PostProcess/KPostProcessManager.h"
#include "Internal/PostProcess/KPostProcessPass.h"

#include "Internal/Object/KSkyBox.h"
#include "Internal/Object/KSkyAtmosphere.h"
#include "Internal/Object/KVolumetricCloud.h"
#include "Internal/Object/KOcclusionBox.h"
#include "Internal/Object/KPrefiterCubeMap.h"
#include "Internal/Object/KWhiteFurnace.h"
#include "Internal/Object/KGBuffer.h"
#include "Internal/Object/KDepthPeeling.h"
#include "Internal/Object/KABufferDepthPeeling.h"
#include "Internal/Object/KHiZBuffer.h"
#include "Internal/Object/KHiZOcclusion.h"
#include "Internal/Shadow/KShadowMap.h"
#include "Internal/Shadow/KCascadedShadowMap.h"
#include "Internal/Light/KLightManager.h"
#include "Internal/Object/KVolumetricFog.h"

#include "Internal/VirtualGeometry/KVirtualGeometryManager.h"
#include "Internal/VirtualTexture/KVirtualTextureManager.h"

#include "Internal/Scene/KRenderScene.h"
#include "Internal/Render/KRenderer.h"

#include "Internal/KStatistics.h"
#include "Internal/FrameGraph/KFrameGraph.h"

#include "Internal/RayTrace/KRayTraceManager.h"
#include "Internal/Object/KRTAO.h"

#include "Internal/Voxilzer/KVoxilzer.h"
#include "Internal/Voxilzer/KClipmapVoxilzer.h"
#include "Internal/SDF/KMeshSDFManager.h"
#include "Internal/SDF/KGlobalSDFClipmap.h"
#include "Internal/SDF/KSDFGI.h"

#include "Internal/Object/KScreenSpaceReflection.h"
#include "Internal/Object/KWorldDiffuseGICache.h"
#include "Internal/Object/KDepthOfField.h"
#include "Internal/Object/KHDRPostProcess.h"
#include "Internal/Object/KTemporalAntiAliasing.h"

#include "Internal/Object/KQuadDataProvider.h"

#include "Internal/RayTrace/KRayTraceScene.h"
#include "Internal/GPUScene/KGPUScene.h"

#include "Internal/Render/KDeferredRenderer.h"

#include "KBase/Publish/KTaskExecutor.h"

namespace KRenderGlobal
{
	enum EGIMethod
	{
		NONE_GI = 0,
		SDF_GI = 1,
		CLIPMAP_GI = 2,
		SVO_GI = 3,
		GI_METHOD_COUNT
	};
	extern EGIMethod GIMethod;

	enum EDepthPeelingMethod
	{
		NORMAL_DEPTH_PEELING,
		ABUFFER_DEPTH_PEELING
	};
	extern EDepthPeelingMethod DepthPeelingMethod;

	extern KFrameResourceManager FrameResourceManager;
	extern KShaderManager ShaderManager;
	extern KMeshManager MeshManager;
	extern KTextureManager TextureManager;
	extern KSamplerManager SamplerManager;
	extern KMaterialManager MaterialManager;
	void NotifyMaterialChanged();
	uint64_t GetMaterialRevision();
	extern KDynamicConstantBufferManager DynamicConstantBufferManager;
	extern KInstanceBufferManager InstanceBufferManager;
	extern KPipelineManager PipelineManager;

	extern KPostProcessManager PostProcessManager;
	extern KRayTraceManager RayTraceManager;

	extern KVirtualGeometryManager VirtualGeometryManager;
	extern KVirtualTextureManager VirtualTextureManager;

	extern KGPUScene GPUScene;

	extern KDeferredRenderer DeferredRenderer;

	extern KSkyBox SkyBox;
	extern KSkyAtmosphere SkyAtmosphere;
	extern KVolumetricCloud VolumetricCloud;
	extern KPrefilerCubeMap CubeMap;
	extern KWhiteFurnace WhiteFurnace;
	extern KGBuffer GBuffer;
	extern KDepthPeeling DepthPeeling;
	extern KABufferDepthPeeling ABufferDepthPeeling;
	extern KHiZBuffer HiZBuffer;
	extern KHiZOcclusion HiZOcclusion;
	extern KOcclusionBox OcclusionBox;
	extern KShadowMap ShadowMap;
	extern KCascadedShadowMap CascadedShadowMap;
	extern KLightManager LightManager;
	extern KRTAO RTAO;
	extern KVoxilzer Voxilzer;
	extern KClipmapVoxilzer ClipmapVoxilzer;
	extern KMeshSDFManager MeshSDFManager;
	extern KGlobalSDFClipmap GlobalSDFClipmap;
	extern KSDFGI SDFGI;
	extern KVolumetricFog VolumetricFog;
	extern KScreenSpaceReflection ScreenSpaceReflection;
	extern KWorldDiffuseGICache WorldDiffuseGICache;
	extern KDepthOfField DepthOfField;
	extern KHDRPostProcess HDRPostProcess;
	extern KTemporalAntiAliasing TemporalAntiAliasing;

	extern KQuadDataProvider QuadDataProvider;

	extern KFrameGraph FrameGraph;

	extern KRenderScene Scene;

	extern KRenderer Renderer;

	extern KRHIImmediateCommandList ImmediateCommandList;

	extern KStatistics Statistics;

	extern bool EnableRayTrace;
	extern bool SupportAnisotropySample;
	extern bool SupportCustomBorderColor;
	extern bool EnableMultithreadRender;
	extern bool EnableRHIImmediate;
	extern bool SupportDescriptorBuffer;
	// Render-thread setting, sampled when building graphics commands.
	extern bool EnableDescriptorBuffer;
	void RequestDescriptorSetFallback(const char* reason);
	void ApplyDescriptorSetFallback();
	extern bool EnableAsyncLoad;
	extern bool EnableAsyncShaderCompile;
	extern bool EnableGPUScene;
	extern bool AutoGPUDrivenRaster;
	extern int StaticMeshLODOverride;
	extern bool EnableAsyncCompute;
	extern bool EnablePeeling;
	extern bool InEditor;
	extern bool ShaderDevelopmentMode;

	extern uint64_t CurrentFrameNum;

	extern uint32_t MinExtraGraphicsQueueNum;
	extern uint32_t MinComputeQueueNum;
	extern uint32_t MinTransferQueueNum;

	extern uint32_t NumExtraGraphicsQueue;
	extern uint32_t NumComputeQueue;
	extern uint32_t NumTransferQueue;

	extern IKRenderWindow* MainWindow;
	extern IKRenderDevice* RenderDevice;
};

#define FLUSH_PENDING_RENDER_JOB()\
{\
	KRenderGlobal::Renderer.GetRHICommandList().Flush(RHICommandFlush::FlushRHIThread);\
	KRenderGlobal::RenderDevice->Wait();\
}
