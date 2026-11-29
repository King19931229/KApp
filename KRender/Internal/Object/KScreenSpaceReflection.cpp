#include "KScreenSpaceReflection.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/RayTrace/KRayTraceScene.h"
#include <algorithm>
#include <cstring>

namespace
{
	constexpr uint32_t REFLECTION_RAY_SIZE = 48;
	constexpr uint32_t REFLECTION_SAMPLE_SIZE = 48;
	constexpr uint32_t RT_INTERSECTION_SIZE = 32;

	constexpr uint32_t REFLECTION_RAYGEN_FLAG_USE_VNDF = (1u << 0u);
	constexpr uint32_t REFLECTION_RAYGEN_FLAG_ENABLE_JITTER = (1u << 1u);
	constexpr uint32_t REFLECTION_SSR_FLAG_FORCE_MISS = (1u << 0u);
	constexpr uint32_t REFLECTION_SSR_FLAG_HYBRID_FAST = (1u << 1u);
	constexpr uint32_t RT_SHADE_FLAG_UNSHADOWED = (1u << 0u);
	constexpr uint32_t RT_SHADE_DEBUG_NONE = 0u;
	constexpr uint32_t RT_SHADE_DEBUG_SUN_VISIBILITY = 7u;

	struct RayGenParamsGPU
	{
		glm::uvec4 sizeFrameFlags;
		glm::vec4 roughnessParams;
	};
	static_assert(sizeof(RayGenParamsGPU) == 32, "RayGenParamsGPU mismatch");

	struct SSRParamsGPU
	{
		glm::uvec4 sizeMipFlags;
		glm::vec4 traceParams;
	};
	static_assert(sizeof(SSRParamsGPU) == 32, "SSRParamsGPU mismatch");

	struct CompactParamsGPU
	{
		uint32_t rayWidth;
		uint32_t rayHeight;
		uint32_t phase;
		uint32_t enableDiag;
	};
	static_assert(sizeof(CompactParamsGPU) == 16, "CompactParamsGPU mismatch");

	struct RTTraceParamsGPU
	{
		uint32_t rayCount;
		uint32_t useRayIndexList;
		uint32_t extraRayFlags;
		uint32_t cullMask;
	};
	static_assert(sizeof(RTTraceParamsGPU) == 16, "RTTraceParamsGPU mismatch");

	struct RTShadeParamsGPU
	{
		glm::vec4 sunLightDirAndMaxPBRLod;
		glm::vec4 sunRadianceAndShadowMaxT;
		glm::uvec4 countsAndFlags;
		glm::vec4 lodAndIBLParams;
	};
	static_assert(sizeof(RTShadeParamsGPU) == 64, "RTShadeParamsGPU mismatch");

	struct ReuseParamsGPU
	{
		glm::uvec4 sizes;
		glm::uvec4 frameReuseFlags;
		glm::vec4 roughnessParams;
	};
	static_assert(sizeof(ReuseParamsGPU) == 48, "ReuseParamsGPU mismatch");

	struct TemporalParamsGPU
	{
		glm::mat4 prevProj;
		glm::vec4 prevCameraPos;
		glm::uvec4 sizeAndFlags;
	};
	static_assert(sizeof(TemporalParamsGPU) == 96, "TemporalParamsGPU mismatch");

	struct BlitParamsGPU
	{
		glm::uvec4 sizeAndFlags;
	};
	static_assert(sizeof(BlitParamsGPU) == 16, "BlitParamsGPU mismatch");

	struct AtrousParamsGPU
	{
		glm::uvec4 sizeAndLevel;
	};
	static_assert(sizeof(AtrousParamsGPU) == 16, "AtrousParamsGPU mismatch");

	inline uint32_t DivRoundUp(uint32_t value, uint32_t divisor)
	{
		return (value + divisor - 1u) / divisor;
	}
}

KScreenSpaceReflection::KScreenSpaceReflection()
	: m_FullWidth(0)
	, m_FullHeight(0)
	, m_Width(0)
	, m_Height(0)
	, m_RayReuseCount(1)
	, m_AtrousLevel(0)
	, m_Mode(REFLECTION_MODE_HYBRID)
	, m_DebugView(REFLECTION_DEBUG_NONE)
	, m_CurrentIdx(0)
	, m_Ratio(1.0f)
	, m_DepthThickness(5.0f)
	, m_SSRAcceptThreshold(0.15f)
	, m_Enable(true)
	, m_ResolveInFullResolution(true)
	, m_UseVNDF(true)
	, m_EnableJitter(true)
	, m_ForceSSRMiss(false)
	, m_RTUnshadowed(false)
	, m_CollectDiagnostics(false)
	, m_FirstFrame(false)
	, m_ComposeCleared(true)
	, m_HistoryCamera(nullptr)
	, m_PrevProj(1.0f)
	, m_PrevCameraPos(0.0f)
	, m_HistoryMode(REFLECTION_MODE_DISABLED)
	, m_HistoryForceSSRMiss(false)
	, m_HistoryGPUSceneRevision(0)
	, m_HistoryRTMappingRevision(0)
	, m_BoundGPUSceneRevision(0)
	, m_BoundRTMappingRevision(0)
	, m_BoundRayCount(0)
	, m_RTPipelinesInitialized(false)
{
}

KScreenSpaceReflection::~KScreenSpaceReflection()
{
}

void KScreenSpaceReflection::InitializeComputePipelines()
{
	IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
	IKSamplerPtr gbSampler = KRenderGlobal::GBuffer.GetSampler();
	IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();
	const bool asyncCompile = KRenderGlobal::EnableAsyncShaderCompile;

	// 1. Ray Generation (VNDF + IGN/R2 low-discrepancy + Depth-reconstructed Ng Adaptive Bias)
	{
		m_RayGenPipeline->UnInit();
		m_RayGenPipeline->BindUniformBuffer(0, cameraBuffer);
		m_RayGenPipeline->BindSampler(1, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		m_RayGenPipeline->BindSampler(2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), gbSampler, true);
		m_RayGenPipeline->BindStorageBuffer(3, m_RayBuffer, COMPUTE_RESOURCE_OUT, true);
		m_RayGenPipeline->BindStorageBuffer(4, m_SampleBuffer, COMPUTE_RESOURCE_OUT, true);
		m_RayGenPipeline->BindDynamicUniformBuffer(5);
		m_RayGenPipeline->BindSampler(6, KRenderGlobal::HiZBuffer.GetMinBuffer()->GetFrameBuffer(), hiZSampler, true);
		ASSERT_RESULT(m_RayGenPipeline->Init("reflection/reflection_raygen.comp", KShaderCompileEnvironment(), asyncCompile));
		m_RayGenPipeline->SetDebugName("Reflection_RayGen");
	}

	// 2. Compute SSR Trace + Shade
	{
		m_SSRTracePipeline->UnInit();
		m_SSRTracePipeline->BindUniformBuffer(0, cameraBuffer);
		m_SSRTracePipeline->BindSampler(1, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		m_SSRTracePipeline->BindSampler(2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1)->GetFrameBuffer(), gbSampler, true);
		m_SSRTracePipeline->BindSampler(3, KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer(), gbSampler, true);
		m_SSRTracePipeline->BindSampler(4, KRenderGlobal::HiZBuffer.GetMinBuffer()->GetFrameBuffer(), hiZSampler, true);
		m_SSRTracePipeline->BindStorageBuffer(5, m_RayBuffer, COMPUTE_RESOURCE_IN, true);
		m_SSRTracePipeline->BindStorageBuffer(6, m_SampleBuffer, COMPUTE_RESOURCE_OUT, true);
		m_SSRTracePipeline->BindDynamicUniformBuffer(7);
		ASSERT_RESULT(m_SSRTracePipeline->Init("reflection/reflection_ssr.comp", KShaderCompileEnvironment(), asyncCompile));
		m_SSRTracePipeline->SetDebugName("Reflection_SSRTrace");
	}

	// 3. 2D 8x8 Tile-Ordered Shared-Memory Compact + DispatchIndirect Args
	{
		m_RTCompactPipeline->UnInit();
		m_RTCompactPipeline->BindStorageBuffer(0, m_SampleBuffer, COMPUTE_RESOURCE_IN, true);
		m_RTCompactPipeline->BindStorageBuffer(1, m_RTListBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
		m_RTCompactPipeline->BindStorageBuffer(2, m_IndirectArgsBuffer, COMPUTE_RESOURCE_OUT, true);
		m_RTCompactPipeline->BindStorageBuffer(3, m_DiagnosticsBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
		m_RTCompactPipeline->BindDynamicUniformBuffer(4);
		ASSERT_RESULT(m_RTCompactPipeline->Init("reflection/rt_compact_args.comp", KShaderCompileEnvironment(), asyncCompile));
		m_RTCompactPipeline->SetDebugName("Reflection_RTCompactArgs");
	}

	// 4. Shared Ray Reuse
	{
		m_ReusePipeline->UnInit();
		m_ReusePipeline->BindUniformBuffer(0, cameraBuffer);
		m_ReusePipeline->BindSampler(1, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		m_ReusePipeline->BindSampler(2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), gbSampler, true);
		m_ReusePipeline->BindStorageBuffer(3, m_RayBuffer, COMPUTE_RESOURCE_IN, true);
		m_ReusePipeline->BindStorageBuffer(4, m_SampleBuffer, COMPUTE_RESOURCE_IN, true);
		m_ReusePipeline->BindStorageImage(5, m_ResolvedColorTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		m_ReusePipeline->BindStorageImage(6, m_ResolvedHitInfoTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		m_ReusePipeline->BindDynamicUniformBuffer(7);
		m_ReusePipeline->BindSampler(8, KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetSpecularIrradianceSampler(), true);
		ASSERT_RESULT(m_ReusePipeline->Init("reflection/reflection_reuse.comp", KShaderCompileEnvironment(), asyncCompile));
		m_ReusePipeline->SetDebugName("Reflection_RayReuse");
	}

	// 5. Shared SVGF Temporal Accumulation (exact ssr_temporal logic + static virtual-point reprojection)
	for (uint32_t i = 0; i < 2; ++i)
	{
		const uint32_t prevIdx = (i + 1u) & 1u;
		IKComputePipelinePtr& pipe = m_TemporalPipeline[i];
		pipe->UnInit();
		pipe->BindUniformBuffer(0, cameraBuffer);
		pipe->BindSampler(1, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		pipe->BindSampler(2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1)->GetFrameBuffer(), gbSampler, true);
		pipe->BindSampler(3, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), gbSampler, true);
		pipe->BindStorageImage(4, m_ResolvedColorTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(5, m_ResolvedHitInfoTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(6, m_HistoryColorTarget[prevIdx]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(7, m_HistoryMomentsTarget[prevIdx]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(8, m_HistoryNormalDepthTarget[prevIdx]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(9, m_TempFinalColorTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindStorageImage(10, m_TempFinalMomentsTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindStorageImage(11, m_VarianceTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindDynamicUniformBuffer(12);
		ASSERT_RESULT(pipe->Init("reflection/reflection_temporal.comp", KShaderCompileEnvironment(), asyncCompile));
		pipe->SetDebugName(("Reflection_Temporal_" + std::to_string(i)).c_str());
	}

	// 6. Blit + Shared-Memory 7x7 Outlier Firefly Removal (reusing ssr_blit.frag algorithm)
	auto initBlitPipe = [&](IKComputePipelinePtr& pipe, uint32_t histIdx, IKRenderTargetPtr outSeedTarget, const std::string& name)
	{
		pipe->UnInit();
		pipe->BindSampler(0, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		pipe->BindStorageImage(1, m_TempFinalColorTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(2, m_TempFinalMomentsTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(3, m_HistoryColorTarget[histIdx]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindStorageImage(4, m_HistoryMomentsTarget[histIdx]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindStorageImage(5, m_HistoryNormalDepthTarget[histIdx]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindStorageImage(6, outSeedTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindDynamicUniformBuffer(7);
		ASSERT_RESULT(pipe->Init("reflection/reflection_blit.comp", KShaderCompileEnvironment(), asyncCompile));
		pipe->SetDebugName(name.c_str());
	};

	for (uint32_t i = 0; i < 2; ++i)
	{
		initBlitPipe(m_BlitToComposePipeline[i], i, m_ComposeTarget, "Reflection_BlitCompose_" + std::to_string(i));
		initBlitPipe(m_BlitToBlur0Pipeline[i], i, m_BlurTarget[0], "Reflection_BlitBlur0_" + std::to_string(i));
	}

	// 7. 5x5 Gaussian SVGF A-trous Denoiser & Final Compose (reusing ssr_atrous.frag + kernal.h)
	auto initAtrousPipe = [&](IKComputePipelinePtr& pipe, IKRenderTargetPtr inputTarget, IKRenderTargetPtr outputTarget, const std::string& name)
	{
		pipe->UnInit();
		pipe->BindUniformBuffer(0, cameraBuffer);
		pipe->BindSampler(1, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		pipe->BindStorageImage(2, inputTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(3, m_VarianceTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(4, m_ResolvedHitInfoTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(5, outputTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindDynamicUniformBuffer(6);
		ASSERT_RESULT(pipe->Init("reflection/reflection_atrous.comp", KShaderCompileEnvironment(), asyncCompile));
		pipe->SetDebugName(name.c_str());
	};

	for (uint32_t i = 0; i < 2; ++i)
	{
		initAtrousPipe(m_AtrousPingPongPipeline[i], m_BlurTarget[(i + 1u) & 1u], m_BlurTarget[i],
			"Reflection_AtrousPingPong_" + std::to_string(i));
		initAtrousPipe(m_AtrousComposeFromBlurPipeline[i], m_BlurTarget[i], m_ComposeTarget,
			"Reflection_AtrousComposeBlur_" + std::to_string(i));
	}

	m_BoundRayCount = 0;
}

bool KScreenSpaceReflection::CanUseRayQuery(KGPUSceneComputeView& outView, std::shared_ptr<KRayTraceScene>& outRTScene) const
{
	outView = {};
	outRTScene = nullptr;

	KRenderDeviceProperties* prop = nullptr;
	if (!KRenderGlobal::RenderDevice || !KRenderGlobal::RenderDevice->QueryProperty(&prop) || !prop || !prop->raytraceSupport)
	{
		return false;
	}
	if (!KRenderGlobal::EnableRayTrace || !KRenderGlobal::EnableGPUScene)
	{
		return false;
	}
	outView = KRenderGlobal::GPUScene.GetComputeResourceView();
	if (!outView.valid || !outView.materialTextureImages || !outView.materialTextureSamplers ||
		outView.materialTextureImages->empty() ||
		outView.materialTextureImages->size() != outView.materialTextureSamplers->size())
	{
		return false;
	}
	outRTScene = std::dynamic_pointer_cast<KRayTraceScene>(KRenderGlobal::Scene.GetRayTraceScene());
	if (!outRTScene || !outRTScene->GetTopDownAS() || !outRTScene->GetInstanceMappingBuffer() ||
		outRTScene->GetInstanceMappingCount() == 0)
	{
		return false;
	}
	if (!KRenderGlobal::CubeMap.GetDiffuseIrradiance() ||
		!KRenderGlobal::CubeMap.GetSpecularIrradiance() ||
		!KRenderGlobal::CubeMap.GetIntegrateBRDF() ||
		!KRenderGlobal::SkyBox.GetCubeTexture())
	{
		return false;
	}
	return true;
}

void KScreenSpaceReflection::BindRTResources(const KGPUSceneComputeView& view, const std::shared_ptr<KRayTraceScene>& rtScene)
{
	m_RTTracePipeline->BindAccelerationStructure(0, rtScene->GetTopDownAS(), true);
	m_RTTracePipeline->BindStorageBuffer(1, m_RayBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTTracePipeline->BindStorageBuffer(2, m_RTListBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTTracePipeline->BindStorageBuffer(3, m_RTIntersectionBuffer, COMPUTE_RESOURCE_OUT, true);
	m_RTTracePipeline->BindDynamicUniformBuffer(4);

	m_RTShadePipeline->BindAccelerationStructure(0, rtScene->GetTopDownAS(), true);
	m_RTShadePipeline->BindStorageBuffer(1, m_RayBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(2, m_RTListBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(3, m_RTIntersectionBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(4, rtScene->GetInstanceMappingBuffer(), COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(5, view.instanceDataBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(6, view.meshStateBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(7, view.indexBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(8, view.vertexBuffers[VF_POINT_NORMAL_UV], COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(9, view.vertexBuffers[VF_TANGENT_BINORMAL], COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(10, view.materialRecordBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(11, view.materialParamBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindStorageBuffer(12, view.materialTextureBindingBuffer, COMPUTE_RESOURCE_IN, true);
	m_RTShadePipeline->BindSamplers(13, *view.materialTextureImages, *view.materialTextureSamplers, true);
	m_RTShadePipeline->BindSampler(14, KRenderGlobal::CubeMap.GetDiffuseIrradiance()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetDiffuseIrradianceSampler(), true);
	m_RTShadePipeline->BindSampler(15, KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetSpecularIrradianceSampler(), true);
	m_RTShadePipeline->BindSampler(16, KRenderGlobal::CubeMap.GetIntegrateBRDF()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetIntegrateBRDFSampler(), true);
	m_RTShadePipeline->BindSampler(17, KRenderGlobal::SkyBox.GetCubeTexture()->GetFrameBuffer(), KRenderGlobal::SkyBox.GetSampler(), true);
	m_RTShadePipeline->BindStorageBuffer(18, m_SampleBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	m_RTShadePipeline->BindDynamicUniformBuffer(19);

	m_BoundGPUSceneRevision = view.snapshotRevision;
	m_BoundRTMappingRevision = rtScene->GetMappingRevision();
	m_BoundRayCount = m_Width * m_Height;
}

bool KScreenSpaceReflection::EnsureRTPipelines(const KGPUSceneComputeView& view, const std::shared_ptr<KRayTraceScene>& rtScene)
{
	const uint32_t rayCount = m_Width * m_Height;
	if (!m_RTPipelinesInitialized)
	{
		BindRTResources(view, rtScene);

		KShaderCompileEnvironment rtEnv;
		rtEnv.enableSourceDebug = false;
		if (!m_RTTracePipeline->Init("reflection/rt_trace.comp", rtEnv, false))
		{
			return false;
		}
		m_RTTracePipeline->SetDebugName("Reflection_RTTrace");

		if (!m_RTShadePipeline->Init("reflection/rt_shade.comp", rtEnv, false))
		{
			return false;
		}
		m_RTShadePipeline->SetDebugName("Reflection_RTShade");

		m_RTPipelinesInitialized = true;
		return true;
	}

	if (m_BoundGPUSceneRevision != view.snapshotRevision ||
		m_BoundRTMappingRevision != rtScene->GetMappingRevision() ||
		m_BoundRayCount != rayCount)
	{
		BindRTResources(view, rtScene);
	}
	return true;
}

void KScreenSpaceReflection::DispatchClearCompose(KRHICommandList& commandList)
{
	if (m_ComposeCleared)
	{
		return;
	}
	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);

	AtrousParamsGPU params;
	params.sizeAndLevel = glm::uvec4(m_FullWidth, m_FullHeight, 0u, 1u);
	KDynamicConstantBufferUsage usage;
	usage.binding = 6;
	usage.range = sizeof(params);
	KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);

	commandList.Execute(m_AtrousComposeFromBlurPipeline[0], DivRoundUp(m_FullWidth, 8u), DivRoundUp(m_FullHeight, 8u), 1u, &usage);

	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER);
	m_ComposeCleared = true;
}

bool KScreenSpaceReflection::Init(uint32_t width, uint32_t height, float ratio, bool resolveInFullResolution)
{
	UnInit();

	m_Ratio = ratio;
	m_ResolveInFullResolution = resolveInFullResolution;

	IKRenderDevice* device = KRenderGlobal::RenderDevice;

	device->CreateStorageBuffer(m_RayBuffer);
	device->CreateStorageBuffer(m_SampleBuffer);
	device->CreateStorageBuffer(m_RTIntersectionBuffer);
	device->CreateStorageBuffer(m_RTListBuffer);
	device->CreateStorageBuffer(m_IndirectArgsBuffer);
	device->CreateStorageBuffer(m_DiagnosticsBuffer);

	device->CreateRenderTarget(m_ResolvedColorTarget);
	device->CreateRenderTarget(m_ResolvedHitInfoTarget);
	device->CreateRenderTarget(m_TempFinalColorTarget);
	device->CreateRenderTarget(m_TempFinalMomentsTarget);
	device->CreateRenderTarget(m_VarianceTarget);
	device->CreateRenderTarget(m_ComposeTarget);

	device->CreateComputePipeline(m_RayGenPipeline);
	device->CreateComputePipeline(m_SSRTracePipeline);
	device->CreateComputePipeline(m_RTCompactPipeline);
	device->CreateComputePipeline(m_RTTracePipeline);
	device->CreateComputePipeline(m_RTShadePipeline);
	device->CreateComputePipeline(m_ReusePipeline);

	for (uint32_t i = 0; i < 2; ++i)
	{
		device->CreateRenderTarget(m_HistoryColorTarget[i]);
		device->CreateRenderTarget(m_HistoryMomentsTarget[i]);
		device->CreateRenderTarget(m_HistoryNormalDepthTarget[i]);
		device->CreateRenderTarget(m_BlurTarget[i]);

		device->CreateComputePipeline(m_TemporalPipeline[i]);
		device->CreateComputePipeline(m_BlitToComposePipeline[i]);
		device->CreateComputePipeline(m_BlitToBlur0Pipeline[i]);
		device->CreateComputePipeline(m_AtrousPingPongPipeline[i]);
		device->CreateComputePipeline(m_AtrousComposeFromBlurPipeline[i]);
	}

	Resize(width, height);

	m_DebugDrawer.Init(m_ComposeTarget->GetFrameBuffer(), 0, 0, 1, 1);

	return true;
}

bool KScreenSpaceReflection::UnInit()
{
	m_DebugDrawer.UnInit();

	SAFE_UNINIT(m_RayGenPipeline);
	SAFE_UNINIT(m_SSRTracePipeline);
	SAFE_UNINIT(m_RTCompactPipeline);
	SAFE_UNINIT(m_RTTracePipeline);
	SAFE_UNINIT(m_RTShadePipeline);
	SAFE_UNINIT(m_ReusePipeline);

	for (uint32_t i = 0; i < 2; ++i)
	{
		SAFE_UNINIT(m_TemporalPipeline[i]);
		SAFE_UNINIT(m_BlitToComposePipeline[i]);
		SAFE_UNINIT(m_BlitToBlur0Pipeline[i]);
		SAFE_UNINIT(m_AtrousPingPongPipeline[i]);
		SAFE_UNINIT(m_AtrousComposeFromBlurPipeline[i]);

		SAFE_UNINIT(m_HistoryColorTarget[i]);
		SAFE_UNINIT(m_HistoryMomentsTarget[i]);
		SAFE_UNINIT(m_HistoryNormalDepthTarget[i]);
		SAFE_UNINIT(m_BlurTarget[i]);
	}

	SAFE_UNINIT(m_ResolvedColorTarget);
	SAFE_UNINIT(m_ResolvedHitInfoTarget);
	SAFE_UNINIT(m_TempFinalColorTarget);
	SAFE_UNINIT(m_TempFinalMomentsTarget);
	SAFE_UNINIT(m_VarianceTarget);
	SAFE_UNINIT(m_ComposeTarget);

	SAFE_UNINIT(m_RayBuffer);
	SAFE_UNINIT(m_SampleBuffer);
	SAFE_UNINIT(m_RTIntersectionBuffer);
	SAFE_UNINIT(m_RTListBuffer);
	SAFE_UNINIT(m_IndirectArgsBuffer);
	SAFE_UNINIT(m_DiagnosticsBuffer);

	m_HistoryCamera = nullptr;
	m_HistoryMode = REFLECTION_MODE_DISABLED;
	m_HistoryGPUSceneRevision = 0;
	m_HistoryRTMappingRevision = 0;
	m_BoundGPUSceneRevision = 0;
	m_BoundRTMappingRevision = 0;
	m_BoundRayCount = 0;
	m_RTPipelinesInitialized = false;
	m_ComposeCleared = true;

	return true;
}

bool KScreenSpaceReflection::Reload()
{
	if (m_RayGenPipeline) m_RayGenPipeline->Reload(true);
	if (m_SSRTracePipeline) m_SSRTracePipeline->Reload(true);
	if (m_RTCompactPipeline) m_RTCompactPipeline->Reload(true);
	if (m_RTPipelinesInitialized)
	{
		if (m_RTTracePipeline) m_RTTracePipeline->Reload(true);
		if (m_RTShadePipeline) m_RTShadePipeline->Reload(true);
	}
	if (m_ReusePipeline) m_ReusePipeline->Reload(true);
	for (uint32_t i = 0; i < 2; ++i)
	{
		if (m_TemporalPipeline[i]) m_TemporalPipeline[i]->Reload(true);
		if (m_BlitToComposePipeline[i]) m_BlitToComposePipeline[i]->Reload(true);
		if (m_BlitToBlur0Pipeline[i]) m_BlitToBlur0Pipeline[i]->Reload(true);
		if (m_AtrousPingPongPipeline[i]) m_AtrousPingPongPipeline[i]->Reload(true);
		if (m_AtrousComposeFromBlurPipeline[i]) m_AtrousComposeFromBlurPipeline[i]->Reload(true);
	}
	m_HistoryCamera = nullptr;
	return true;
}

bool KScreenSpaceReflection::Resize(uint32_t width, uint32_t height)
{
	m_CurrentIdx = 0;
	m_FirstFrame = true;
	m_ComposeCleared = true;
	m_HistoryCamera = nullptr;
	m_HistoryMode = REFLECTION_MODE_DISABLED;

	m_Width = std::max((uint32_t)(width * m_Ratio), 1U);
	m_Height = std::max((uint32_t)(height * m_Ratio), 1U);

	if (m_ResolveInFullResolution)
	{
		m_FullWidth = width;
		m_FullHeight = height;
	}
	else
	{
		m_FullWidth = m_Width;
		m_FullHeight = m_Height;
	}

	const uint32_t rayCount = std::max(m_Width * m_Height, 1u);

	m_RayBuffer->UnInit();
	m_RayBuffer->InitMemory(uint64_t(rayCount) * REFLECTION_RAY_SIZE, nullptr);
	m_RayBuffer->InitDevice(false, false);
	m_RayBuffer->SetDebugName("Reflection_RayBuffer");

	m_SampleBuffer->UnInit();
	m_SampleBuffer->InitMemory(uint64_t(rayCount) * REFLECTION_SAMPLE_SIZE, nullptr);
	m_SampleBuffer->InitDevice(false, false);
	m_SampleBuffer->SetDebugName("Reflection_SampleBuffer");

	m_RTIntersectionBuffer->UnInit();
	m_RTIntersectionBuffer->InitMemory(uint64_t(rayCount) * RT_INTERSECTION_SIZE, nullptr);
	m_RTIntersectionBuffer->InitDevice(false, false);
	m_RTIntersectionBuffer->SetDebugName("Reflection_RTIntersectionBuffer");

	m_RTListBuffer->UnInit();
	m_RTListBuffer->InitMemory(uint64_t(1u + rayCount) * sizeof(uint32_t), nullptr);
	m_RTListBuffer->InitDevice(false, false);
	m_RTListBuffer->SetDebugName("Reflection_RTListBuffer");

	const uint32_t initArgs[4] = { 0u, 1u, 1u, 0u };
	m_IndirectArgsBuffer->UnInit();
	m_IndirectArgsBuffer->InitMemory(sizeof(initArgs), initArgs);
	m_IndirectArgsBuffer->InitDevice(true, false);
	m_IndirectArgsBuffer->SetDebugName("Reflection_RTIndirectArgs");

	Diagnostics zeroDiag{};
	m_DiagnosticsBuffer->UnInit();
	m_DiagnosticsBuffer->InitMemory(sizeof(Diagnostics), &zeroDiag);
	m_DiagnosticsBuffer->InitDevice(false, true);
	m_DiagnosticsBuffer->SetDebugName("Reflection_Diagnostics");

	m_ResolvedColorTarget->UnInit();
	m_ResolvedColorTarget->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT);
	m_ResolvedColorTarget->GetFrameBuffer()->SetDebugName("Reflection_ResolvedColor");

	m_ResolvedHitInfoTarget->UnInit();
	m_ResolvedHitInfoTarget->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT);
	m_ResolvedHitInfoTarget->GetFrameBuffer()->SetDebugName("Reflection_ResolvedHitInfo");

	m_TempFinalColorTarget->UnInit();
	m_TempFinalColorTarget->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT);
	m_TempFinalColorTarget->GetFrameBuffer()->SetDebugName("Reflection_TempFinalColor");

	m_TempFinalMomentsTarget->UnInit();
	m_TempFinalMomentsTarget->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT);
	m_TempFinalMomentsTarget->GetFrameBuffer()->SetDebugName("Reflection_TempFinalMoments");

	m_VarianceTarget->UnInit();
	m_VarianceTarget->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT);
	m_VarianceTarget->GetFrameBuffer()->SetDebugName("Reflection_Variance");

	m_ComposeTarget->UnInit();
	m_ComposeTarget->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT);
	m_ComposeTarget->GetFrameBuffer()->SetDebugName("Reflection_ComposeTarget");

	for (uint32_t i = 0; i < 2; ++i)
	{
		m_HistoryColorTarget[i]->UnInit();
		m_HistoryColorTarget[i]->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT);
		m_HistoryColorTarget[i]->GetFrameBuffer()->SetDebugName(("Reflection_HistoryColor_" + std::to_string(i)).c_str());

		m_HistoryMomentsTarget[i]->UnInit();
		m_HistoryMomentsTarget[i]->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT);
		m_HistoryMomentsTarget[i]->GetFrameBuffer()->SetDebugName(("Reflection_HistoryMoments_" + std::to_string(i)).c_str());

		m_HistoryNormalDepthTarget[i]->UnInit();
		m_HistoryNormalDepthTarget[i]->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT);
		m_HistoryNormalDepthTarget[i]->GetFrameBuffer()->SetDebugName(("Reflection_HistoryNormalDepth_" + std::to_string(i)).c_str());

		m_BlurTarget[i]->UnInit();
		m_BlurTarget[i]->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT);
		m_BlurTarget[i]->GetFrameBuffer()->SetDebugName(("Reflection_BlurTarget_" + std::to_string(i)).c_str());
	}

	InitializeComputePipelines();

	return true;
}

bool KScreenSpaceReflection::ReadDiagnostics(Diagnostics& outDiagnostics) const
{
	outDiagnostics = {};
	if (!m_DiagnosticsBuffer)
	{
		return false;
	}
	return m_DiagnosticsBuffer->Read(&outDiagnostics);
}

bool KScreenSpaceReflection::DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	return m_DebugDrawer.Render(renderPass, commandList);
}

bool KScreenSpaceReflection::Execute(KRHICommandList& commandList)
{
	const int32_t requestedMode = m_Enable ? m_Mode : REFLECTION_MODE_DISABLED;
	if (requestedMode == REFLECTION_MODE_DISABLED)
	{
		m_HistoryCamera = nullptr;
		m_HistoryMode = REFLECTION_MODE_DISABLED;
		commandList.BeginDebugMarker("HybridReflection_Disabled", glm::vec4(0.5f, 0.5f, 0.5f, 1.0f));
		DispatchClearCompose(commandList);
		commandList.EndDebugMarker();
		return true;
	}

	if (m_FirstFrame)
	{
		m_FirstFrame = false;
		if (requestedMode != REFLECTION_MODE_RTR)
		{
			return true;
		}
	}

	KGPUSceneComputeView gpuSceneView;
	std::shared_ptr<KRayTraceScene> rtScene;
	bool rtAvailable = false;
	if (requestedMode == REFLECTION_MODE_RTR || requestedMode == REFLECTION_MODE_HYBRID)
	{
		if (CanUseRayQuery(gpuSceneView, rtScene))
		{
			rtAvailable = EnsureRTPipelines(gpuSceneView, rtScene);
		}
	}

	int32_t effectiveMode = requestedMode;
	if (requestedMode == REFLECTION_MODE_HYBRID && !rtAvailable)
	{
		effectiveMode = REFLECTION_MODE_SSR;
	}
	else if (requestedMode == REFLECTION_MODE_RTR && !rtAvailable)
	{
		m_HistoryCamera = nullptr;
		m_HistoryMode = REFLECTION_MODE_DISABLED;
		commandList.BeginDebugMarker("HybridReflection_RTUnavailable", glm::vec4(1.0f, 0.5f, 0.0f, 1.0f));
		DispatchClearCompose(commandList);
		commandList.EndDebugMarker();
		return true;
	}

	const bool runSSR = (effectiveMode == REFLECTION_MODE_SSR || effectiveMode == REFLECTION_MODE_HYBRID);
	const bool runRT = (effectiveMode == REFLECTION_MODE_RTR || effectiveMode == REFLECTION_MODE_HYBRID) && rtAvailable;

	const uint32_t rayCount = m_Width * m_Height;
	const uint32_t rayGroupsX = DivRoundUp(m_Width, 8u);
	const uint32_t rayGroupsY = DivRoundUp(m_Height, 8u);
	const uint32_t fullGroupsX = DivRoundUp(m_FullWidth, 8u);
	const uint32_t fullGroupsY = DivRoundUp(m_FullHeight, 8u);

	const KCamera* camera = KRenderGlobal::Renderer.GetCamera();
	if (!camera)
	{
		return true;
	}

	commandList.BeginDebugMarker("HybridReflection", glm::vec4(0.2f, 0.8f, 1.0f, 1.0f));

	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_ALL_COMMANDS, PIPELINE_STAGE_COMPUTE_SHADER);
	if (runSSR)
	{
		commandList.Transition(KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer(),
			PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
	}

	// =========================================================================
	// 1. Ray Generation
	// =========================================================================
	{
		commandList.BeginDebugMarker("Reflection_RayGen", glm::vec4(0.4f, 0.9f, 0.4f, 1.0f));

		RayGenParamsGPU params;
		uint32_t raygenFlags = 0u;
		if (m_UseVNDF) raygenFlags |= REFLECTION_RAYGEN_FLAG_USE_VNDF;
		if (m_EnableJitter) raygenFlags |= REFLECTION_RAYGEN_FLAG_ENABLE_JITTER;

		params.sizeFrameFlags = glm::uvec4(m_Width, m_Height, KRenderGlobal::CurrentFrameNum, raygenFlags);
		params.roughnessParams = glm::vec4(0.0f, 1.0f, std::max(camera->GetFar(), 100.0f), 0.03f);

		KDynamicConstantBufferUsage usage;
		usage.binding = 5;
		usage.range = sizeof(params);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);

		commandList.Execute(m_RayGenPipeline, rayGroupsX, rayGroupsY, 1u, &usage);
		commandList.EndDebugMarker();
	}

	// =========================================================================
	// 2. Compute SSR Trace + Shade
	// =========================================================================
	if (runSSR)
	{
		commandList.BeginDebugMarker("Reflection_SSRTrace", glm::vec4(0.3f, 0.7f, 1.0f, 1.0f));

		SSRParamsGPU params;
		uint32_t ssrFlags = 0u;
		if (m_ForceSSRMiss) ssrFlags |= REFLECTION_SSR_FLAG_FORCE_MISS;
		if (runRT) ssrFlags |= REFLECTION_SSR_FLAG_HYBRID_FAST;

		const uint32_t maxHiZMip = (KRenderGlobal::HiZBuffer.GetNumMips() > 0) ? (KRenderGlobal::HiZBuffer.GetNumMips() - 1u) : 0u;
		const float mostDetailMip = 0.0f;
		const float maxSteps = 48.0f;

		params.sizeMipFlags = glm::uvec4(m_Width, m_Height, maxHiZMip, ssrFlags);
		params.traceParams = glm::vec4(m_DepthThickness, m_SSRAcceptThreshold, maxSteps, mostDetailMip);

		KDynamicConstantBufferUsage usage;
		usage.binding = 7;
		usage.range = sizeof(params);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);

		commandList.Execute(m_SSRTracePipeline, rayGroupsX, rayGroupsY, 1u, &usage);
		commandList.EndDebugMarker();
	}

	// =========================================================================
	// 3. 2D 8x8 Tile-Ordered Shared-Memory Compact + DispatchIndirect Args
	//    (Skipped completely in SSR-only mode unless diagnostics collection is enabled!)
	// =========================================================================
	const uint32_t diagFlag = m_CollectDiagnostics ? 1u : 0u;
	if (runRT || m_CollectDiagnostics)
	{
		commandList.BeginDebugMarker("Reflection_RTCompactArgs", glm::vec4(1.0f, 0.8f, 0.2f, 1.0f));

		auto dispatchCompactPhase = [&](uint32_t phase, uint32_t gx, uint32_t gy)
		{
			CompactParamsGPU params{ m_Width, m_Height, phase, diagFlag };
			KDynamicConstantBufferUsage usage;
			usage.binding = 4;
			usage.range = sizeof(params);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);
			commandList.Execute(m_RTCompactPipeline, gx, gy, 1u, &usage);
		};

		dispatchCompactPhase(0u, 1u, 1u);
		dispatchCompactPhase(1u, rayGroupsX, rayGroupsY);
		dispatchCompactPhase(2u, 1u, 1u);

		commandList.EndDebugMarker();
	}

	// =========================================================================
	// 4 & 5. Indirect Compute Ray Query Trace + Deferred Hit Shading
	// =========================================================================
	if (runRT)
	{
		commandList.BeginDebugMarker("Reflection_RTTraceIndirect", glm::vec4(0.2f, 0.9f, 0.9f, 1.0f));
		{
			RTTraceParamsGPU params{ rayCount, 1u, 0u, 0x01u };
			KDynamicConstantBufferUsage usage;
			usage.binding = 4;
			usage.range = sizeof(params);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);
			commandList.ExecuteIndirect(m_RTTracePipeline, m_IndirectArgsBuffer, &usage);
		}
		commandList.EndDebugMarker();

		commandList.BeginDebugMarker("Reflection_RTShadeIndirect", glm::vec4(0.2f, 0.6f, 0.95f, 1.0f));
		{
			const float maxPBRLod = float(KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer()->GetMipmaps() - 1);
			const glm::vec3 sunTravelDir = KRenderGlobal::CascadedShadowMap.GetCamera().GetForward();
			const uint32_t rtShadeFlags = m_RTUnshadowed ? RT_SHADE_FLAG_UNSHADOWED : 0u;
			const uint32_t rtDebugMode = (m_DebugView == REFLECTION_DEBUG_RT_SUN_VIS) ? RT_SHADE_DEBUG_SUN_VISIBILITY : RT_SHADE_DEBUG_NONE;

			RTShadeParamsGPU params;
			params.sunLightDirAndMaxPBRLod = glm::vec4(sunTravelDir, maxPBRLod);
			params.sunRadianceAndShadowMaxT = glm::vec4(1.0f, 1.0f, 1.0f, std::max(camera->GetFar(), 100.0f));
			params.countsAndFlags = glm::uvec4(rayCount, 1u, rtShadeFlags, rtDebugMode);
			params.lodAndIBLParams = glm::vec4(-1.0f, 0.1f, 1.0f, float(rtScene->GetInstanceMappingCount()));

			KDynamicConstantBufferUsage usage;
			usage.binding = 19;
			usage.range = sizeof(params);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);
			commandList.ExecuteIndirect(m_RTShadePipeline, m_IndirectArgsBuffer, &usage);
		}
		commandList.EndDebugMarker();

		if (m_CollectDiagnostics)
		{
			CompactParamsGPU params{ m_Width, m_Height, 3u, 1u };
			KDynamicConstantBufferUsage usage;
			usage.binding = 4;
			usage.range = sizeof(params);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);
			commandList.Execute(m_RTCompactPipeline, rayGroupsX, rayGroupsY, 1u, &usage);
		}
	}

	// =========================================================================
	// 6. Shared Ray Reuse
	// =========================================================================
	{
		commandList.BeginDebugMarker("Reflection_RayReuse", glm::vec4(0.8f, 0.5f, 1.0f, 1.0f));

		ReuseParamsGPU params;
		params.sizes = glm::uvec4(m_FullWidth, m_FullHeight, m_Width, m_Height);
		params.frameReuseFlags = glm::uvec4(
			KRenderGlobal::CurrentFrameNum,
			static_cast<uint32_t>(std::max(1, std::min(9, m_RayReuseCount))),
			0u,
			static_cast<uint32_t>(m_DebugView));
		const float reuseMaxPBRLod = (KRenderGlobal::CubeMap.GetSpecularIrradiance() && KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer())
			? float(std::max<int32_t>(int32_t(KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer()->GetMipmaps()) - 1, 0))
			: 0.0f;
		params.roughnessParams = glm::vec4(reuseMaxPBRLod, 1.0f, 0.03f, 1.5f);

		KDynamicConstantBufferUsage usage;
		usage.binding = 7;
		usage.range = sizeof(params);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);

		commandList.Execute(m_ReusePipeline, fullGroupsX, fullGroupsY, 1u, &usage);
		commandList.EndDebugMarker();
	}

	// =========================================================================
	// 7. Shared SVGF Temporal Accumulation (reusing ssr_temporal + Static Virtual-Point Reprojection)
	// =========================================================================
	{
		commandList.BeginDebugMarker("Reflection_Temporal", glm::vec4(1.0f, 0.6f, 0.3f, 1.0f));

		const uint64_t curGPUSceneRev = runRT ? gpuSceneView.snapshotRevision : m_HistoryGPUSceneRevision;
		const uint64_t curRTMapRev = runRT ? rtScene->GetMappingRevision() : m_HistoryRTMappingRevision;

		const bool historyValid =
			(m_HistoryCamera == camera) &&
			(m_HistoryMode == effectiveMode) &&
			(m_HistoryForceSSRMiss == m_ForceSSRMiss) &&
			(!runRT || (m_HistoryGPUSceneRevision == curGPUSceneRev && m_HistoryRTMappingRevision == curRTMapRev)) &&
			(m_DebugView == REFLECTION_DEBUG_NONE);

		TemporalParamsGPU params;
		params.prevProj = (m_HistoryCamera == camera) ? m_PrevProj : camera->GetProjectiveMatrix();
		params.prevCameraPos = glm::vec4((m_HistoryCamera == camera) ? m_PrevCameraPos : camera->GetPosition(), 0.0f);
		params.sizeAndFlags = glm::uvec4(
			m_FullWidth,
			m_FullHeight,
			historyValid ? 1u : 0u,
			(m_DebugView != REFLECTION_DEBUG_NONE) ? 1u : 0u);

		KDynamicConstantBufferUsage usage;
		usage.binding = 12;
		usage.range = sizeof(params);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);

		commandList.Execute(m_TemporalPipeline[m_CurrentIdx], fullGroupsX, fullGroupsY, 1u, &usage);

		m_HistoryCamera = camera;
		m_PrevProj = camera->GetProjectiveMatrix();
		m_PrevCameraPos = camera->GetPosition();
		m_HistoryMode = effectiveMode;
		m_HistoryForceSSRMiss = m_ForceSSRMiss;
		m_HistoryGPUSceneRevision = curGPUSceneRev;
		m_HistoryRTMappingRevision = curRTMapRev;

		commandList.EndDebugMarker();
	}

	// =========================================================================
	// 8. Shared-Memory 7x7 Outlier Removal Blit (reusing ssr_blit.frag) + 5x5 SVGF A-trous
	// =========================================================================
	const int32_t effectiveAtrous = (m_DebugView != REFLECTION_DEBUG_NONE) ? 0 : std::max(0, std::min(5, m_AtrousLevel));
	{
		commandList.BeginDebugMarker("Reflection_BlitOutlier", glm::vec4(1.0f, 0.85f, 0.4f, 1.0f));

		BlitParamsGPU params;
		params.sizeAndFlags = glm::uvec4(
			m_FullWidth,
			m_FullHeight,
			(m_DebugView == REFLECTION_DEBUG_NONE) ? 1u : 0u,
			0u);

		KDynamicConstantBufferUsage usage;
		usage.binding = 7;
		usage.range = sizeof(params);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);

		IKComputePipelinePtr& blitPipe = (effectiveAtrous == 0)
			? m_BlitToComposePipeline[m_CurrentIdx]
			: m_BlitToBlur0Pipeline[m_CurrentIdx];
		commandList.Execute(blitPipe, fullGroupsX, fullGroupsY, 1u, &usage);
		commandList.EndDebugMarker();
	}

	if (effectiveAtrous >= 1)
	{
		commandList.BeginDebugMarker("Reflection_Atrous5x5", glm::vec4(0.9f, 0.9f, 0.3f, 1.0f));

		auto dispatchAtrous = [&](IKComputePipelinePtr& pipe, uint32_t level)
		{
			AtrousParamsGPU params;
			params.sizeAndLevel = glm::uvec4(m_FullWidth, m_FullHeight, level, 0u);
			KDynamicConstantBufferUsage usage;
			usage.binding = 6;
			usage.range = sizeof(params);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);
			commandList.Execute(pipe, fullGroupsX, fullGroupsY, 1u, &usage);
		};

		uint32_t curBlurIdx = 0u;
		for (int32_t level = 1; level < effectiveAtrous; ++level)
		{
			const uint32_t nextBlurIdx = curBlurIdx ^ 1u;
			dispatchAtrous(m_AtrousPingPongPipeline[nextBlurIdx], static_cast<uint32_t>(level));
			curBlurIdx = nextBlurIdx;
		}
		dispatchAtrous(m_AtrousComposeFromBlurPipeline[curBlurIdx], static_cast<uint32_t>(effectiveAtrous));

		commandList.EndDebugMarker();
	}

	// m_ComposeTarget stays in VK_IMAGE_LAYOUT_GENERAL (matching InitFromStorage descriptor layout).
	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER);
	m_ComposeCleared = false;

	if (runSSR)
	{
		commandList.Transition(KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer(),
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT,
			IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_COLOR_ATTACHMENT);
	}

	commandList.EndDebugMarker();

	m_CurrentIdx ^= 1u;

	return true;
}
