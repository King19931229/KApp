#include "Internal/KRenderOptimizations.h"
#include "KScreenSpaceReflection.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/RayTrace/KRayTraceScene.h"
#include "KBase/Interface/IKLog.h"
#include "Product/Shaders/reflection/reflection_layout.h"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>

namespace
{
	constexpr uint32_t REFLECTION_RAY_SIZE = sizeof(PackedReflectionRay);
	static_assert(REFLECTION_RAY_SIZE == 12, "Reflection packed stride mismatch");
	constexpr uint32_t REFLECTION_SAMPLE_SIZE = sizeof(PackedReflectionSample);
	static_assert(REFLECTION_SAMPLE_SIZE == 16, "Reflection packed stride mismatch");
	constexpr uint32_t RT_INTERSECTION_SIZE = sizeof(PackedRTIntersection);
	static_assert(RT_INTERSECTION_SIZE == 24, "Reflection packed stride mismatch");
	constexpr uint32_t RT_BATCH_CAPACITY = 1048576;

	constexpr uint32_t REFLECTION_RAYGEN_FLAG_USE_VNDF = (1u << 0u);
	constexpr uint32_t REFLECTION_RAYGEN_FLAG_ENABLE_JITTER = (1u << 1u);
	constexpr uint32_t REFLECTION_SSR_FLAG_FORCE_MISS = (1u << 0u);
	constexpr uint32_t REFLECTION_SSR_FLAG_HISTORY_COLOR_VALID = (1u << 1u);
	constexpr uint32_t REFLECTION_SSR_FLAG_HYBRID = (1u << 2u);
	constexpr uint32_t RT_SHADE_FLAG_UNSHADOWED = (1u << 0u);
	constexpr uint32_t RT_SHADE_FLAG_FORCE_MIRROR = (1u << 1u);
	constexpr uint32_t RT_SHADE_FLAG_ENABLE_GI = (1u << 2u);
	constexpr uint32_t RT_SHADE_FLAG_HISTORY_COLOR_VALID = (1u << 3u);
	constexpr uint32_t RT_SHADE_DEBUG_NONE = 0u;
	constexpr uint32_t RT_SHADE_DEBUG_SUN_VISIBILITY = 1u;

	constexpr uint32_t WORLD_GI_ENABLED = 1u << 0u;
	constexpr uint32_t WORLD_GI_REINHARD = 1u << 1u;
	constexpr uint32_t WORLD_GI_SCREEN_ENABLED = 1u << 2u;

	constexpr uint32_t HybridSteps = 28;
	constexpr uint32_t ScreenSteps = 48;
	struct SSRParamsGPU
	{
		glm::uvec4 sizeMipFlags;
		glm::vec4 traceParams;
		KReflectionFrameParams frame;
	};
	static_assert(sizeof(SSRParamsGPU) == 80 && offsetof(SSRParamsGPU, frame) == 32, "SSRParamsGPU mismatch");

	struct CompactParamsGPU
	{
		uint32_t rayWidth;
		uint32_t rayHeight;
		uint32_t phase;
		uint32_t enableDiag;
		glm::uvec4 batchInfo; // capacity, maximum batch count, reserved
	};
	static_assert(sizeof(CompactParamsGPU) == 32 && offsetof(CompactParamsGPU, batchInfo) == 16, "CompactParamsGPU mismatch");

	struct RTTraceParamsGPU
	{
		uint32_t rayCount;
		uint32_t reserved;
		uint32_t extraRayFlags;
		uint32_t cullMask;
		KReflectionFrameParams frame;
		glm::uvec4 batchInfo; // list base, intersection capacity, reserved
	};
	static_assert(sizeof(RTTraceParamsGPU) == 80 && offsetof(RTTraceParamsGPU, batchInfo) == 64 && offsetof(RTTraceParamsGPU, frame) == 16, "RTTraceParamsGPU mismatch");

	struct RTShadeParamsGPU
	{
		glm::vec4 sunLightDirAndMaxPBRLod;
		glm::vec4 sunRadianceAndShadowMaxT;
		glm::uvec4 countsAndFlags;
		glm::vec4 lodAndIBLParams;
		KReflectionFrameParams frame;
		glm::uvec4 batchInfo;
		glm::vec4 worldGIOriginAndCellSize;
		glm::vec4 worldGIInvExtentAndFlags;
		glm::vec4 worldGIOptions;
	};
	static_assert(sizeof(RTShadeParamsGPU) == 176 && offsetof(RTShadeParamsGPU, batchInfo) == 112 &&
		offsetof(RTShadeParamsGPU, frame) == 64 && offsetof(RTShadeParamsGPU, worldGIOriginAndCellSize) == 128, "RTShadeParamsGPU mismatch");

	struct RTTranslucentParamsGPU
	{
		glm::vec4 sunLightDirAndMaxPBRLod;
		glm::vec4 sunRadianceAndShadowMaxT;
		glm::vec4 boundsMinAndHasBounds;
		glm::vec4 boundsMaxAndIBLFactor;
		glm::uvec4 countsAndFlags;
		KReflectionFrameParams frame;
	};
	static_assert(sizeof(RTTranslucentParamsGPU) == 128 && offsetof(RTTranslucentParamsGPU, frame) == 80, "RTTranslucentParamsGPU mismatch");

	struct ReuseParamsGPU
	{
		glm::uvec4 sizes;
		glm::uvec4 frameReuseFlags;
		glm::vec4 roughnessParams;
		KReflectionFrameParams frame;
	};
	static_assert(sizeof(ReuseParamsGPU) == 96 && offsetof(ReuseParamsGPU, frame) == 48, "ReuseParamsGPU mismatch");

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
	, m_RayReuseCount(5)
	, m_AtrousLevel(3)
	, m_Mode(REFLECTION_MODE_HYBRID)
	, m_DebugView(REFLECTION_DEBUG_NONE)
	, m_RTShadeQuality(RT_SHADE_QUALITY_1BOUNCE_GI)
	, m_Ratio(1.0f)
	, m_DepthThickness(0.20f)
	, m_Enable(true)
	, m_ResolveInFullResolution(true)
	, m_UseVNDF(true)
	, m_EnableJitter(true)
	, m_ForceSSRMiss(false)
	, m_ForceMirror(false)
	, m_RTUnshadowed(false)
	, m_CollectDiagnostics(false)
	, m_ComposeCleared(true)
	, m_HistoryCamera(nullptr)
	, m_PrevProj(1.0f)
	, m_PrevCameraPos(0.0f)
	, m_HistoryMode(REFLECTION_MODE_DISABLED)
	, m_HistoryForceSSRMiss(false)
	, m_HistoryForceMirror(false)
	, m_HistoryRTShadeQuality(RT_SHADE_QUALITY_1BOUNCE_GI)
	, m_HistoryGPUSceneRevision(0)
	, m_HistoryRTMappingRevision(0)
	, m_HistoryRTOpacityRevision(0)
	, m_BoundGPUSceneRevision(0)
	, m_BoundRTMappingRevision(0)
	, m_BoundRTOpacityRevision(0)
	, m_BoundRayCount(0)
	, m_IntersectionCapacity(0)
	, m_MaxRTBatches(0)
	, m_RTPipelinesInitialized(false)
	, m_RTInitializationFailed(false)
	, m_LastRequestedMode(REFLECTION_MODE_DISABLED)
	, m_FailedRTTextureCount(0)
	, m_FailedRTOpacityTextureCount(0)
	, m_ResolvedHitInfoFormat(PF_R32_UINT)
	, m_RTUnavailableFrames(0)
	, m_BoundRTTextureCount(0)
	, m_BoundRTOpacityTextureCount(0)
	, m_WriteVariance(false)
	, m_DiagnosticsReadable(false)
	, m_HistoryDebug(false)
	, m_HistoryTAAActive(false)
	, m_DynamicLightReactionFrames(0)
{
}

KScreenSpaceReflection::~KScreenSpaceReflection()
{
}

KShaderCompileEnvironment KScreenSpaceReflection::CreateHitInfoEnvironment() const
{
	KShaderCompileEnvironment env;
	if (m_ResolvedHitInfoFormat == PF_R32_UINT)
	{
		env.macros.push_back({ "REFLECTION_HIT_INFO_R32UI", "1" });
	}
	else if (m_ResolvedHitInfoFormat == PF_R16G16B16A16_FLOAT)
	{
		env.macros.push_back({ "REFLECTION_HIT_INFO_RGBA16F", "1" });
	}
	return env;
}

bool KScreenSpaceReflection::InitializeComputePipelines(bool runSSR)
{
	if (m_RayGenPipeline && (!runSSR || m_SSRTracePipeline) && m_ReusePipeline && m_TemporalPipeline && m_BlitToComposePipeline &&
		(!m_RTListBuffer || m_RTCompactPipeline) && (!runSSR || !m_CollectDiagnostics || m_SSRDiagnosticsPipeline) &&
		(!m_WriteVariance || (m_BlitToBlur0Pipeline && m_AtrousPingPongPipeline[0] && m_AtrousPingPongPipeline[1] &&
			m_AtrousComposeFromBlurPipeline[0] && m_AtrousComposeFromBlurPipeline[1]))) return true;

	IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
	IKSamplerPtr gbSampler = KRenderGlobal::GBuffer.GetSampler();
	IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();
	const bool asyncCompile = false;
	const KShaderCompileEnvironment hitInfoEnv = CreateHitInfoEnvironment();

	// 1. Ray Generation (VNDF + IGN/R2 low-discrepancy + Depth-reconstructed Ng Adaptive Bias)
	if (!m_RayGenPipeline)
	{
		KRenderGlobal::RenderDevice->CreateComputePipeline(m_RayGenPipeline);
		m_RayGenPipeline->BindUniformBuffer(0, cameraBuffer);
		m_RayGenPipeline->BindSampler(1, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		m_RayGenPipeline->BindSampler(2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), gbSampler, true);
		m_RayGenPipeline->BindStorageBuffer(3, m_RayBuffer, COMPUTE_RESOURCE_OUT, true);
		m_RayGenPipeline->BindStorageBuffer(4, m_SampleBuffer, COMPUTE_RESOURCE_OUT, true);
		m_RayGenPipeline->BindDynamicUniformBuffer(5);
		m_RayGenPipeline->BindSampler(6, KRenderGlobal::HiZBuffer.GetMinBuffer()->GetFrameBuffer(), hiZSampler, true);
		m_RayGenPipeline->BindStorageBuffer(7, m_PackingDiagnosticsBuffer, COMPUTE_RESOURCE_OUT, true);
		if (!m_RayGenPipeline->Init("reflection/reflection_raygen.comp", KShaderCompileEnvironment(), asyncCompile)) return false;
		m_RayGenPipeline->SetDebugName("Reflection_RayGen");
	}

	// 2. Compute SSR Trace + Shade
	if (runSSR && !m_SSRTracePipeline)
	{
		KRenderGlobal::RenderDevice->CreateComputePipeline(m_SSRTracePipeline);
		m_SSRTracePipeline->BindUniformBuffer(0, cameraBuffer);
		m_SSRTracePipeline->BindSampler(1, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		m_SSRTracePipeline->BindSampler(2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1)->GetFrameBuffer(), gbSampler, true);
		m_SSRTracePipeline->BindSampler(3, m_BoundHistoryColor, gbSampler, true);
		m_SSRTracePipeline->BindSampler(4, KRenderGlobal::HiZBuffer.GetMinBuffer()->GetFrameBuffer(), hiZSampler, true);
		m_SSRTracePipeline->BindStorageBuffer(5, m_RayBuffer, COMPUTE_RESOURCE_IN, true);
		m_SSRTracePipeline->BindStorageBuffer(6, m_SampleBuffer, COMPUTE_RESOURCE_OUT, true);
		m_SSRTracePipeline->BindDynamicUniformBuffer(7);
		m_SSRTracePipeline->BindStorageBuffer(8, m_PackingDiagnosticsBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
		m_SSRTracePipeline->BindStorageImage(9, m_HistoryNormalDepthTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		KShaderCompileEnvironment env;
		if (KRenderOptimizations::Get().specializeSSR)
		{
			env.macros.push_back({ "SSR_THICKNESS", std::to_string(m_DepthThickness) });
			env.macros.push_back({ "SSR_HYBRID_STEPS", std::to_string(HybridSteps) });
			env.macros.push_back({ "SSR_SCREEN_STEPS", std::to_string(ScreenSteps) });
		}
		const char* shader = "reflection/reflection_ssr.comp";
		const bool specialized = !env.macros.empty() && m_SSRTracePipeline->Init(shader, env, false);
		if (!specialized && !m_SSRTracePipeline->Init(shader, KShaderCompileEnvironment(), asyncCompile))
		{
			SAFE_UNINIT(m_SSRTracePipeline);
			return false;
		}
		m_SSRTracePipeline->SetDebugName("Reflection_SSRTrace");
	}

	// 3. 2D 8x8 Tile-Ordered Shared-Memory Compact + DispatchIndirect Args
	if (m_RTListBuffer && !m_RTCompactPipeline)
	{
		KRenderGlobal::RenderDevice->CreateComputePipeline(m_RTCompactPipeline);
		m_RTCompactPipeline->BindStorageBuffer(0, m_SampleBuffer, COMPUTE_RESOURCE_IN, true);
		m_RTCompactPipeline->BindStorageBuffer(1, m_RTListBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
		m_RTCompactPipeline->BindStorageBuffer(2, m_IndirectArgsBuffer, COMPUTE_RESOURCE_OUT, true);
		m_RTCompactPipeline->BindStorageBuffer(3, m_DiagnosticsBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
		m_RTCompactPipeline->BindDynamicUniformBuffer(4);
		if (!m_RTCompactPipeline->Init("reflection/rt_compact_args.comp", KShaderCompileEnvironment(), asyncCompile)) return false;
		m_RTCompactPipeline->SetDebugName("Reflection_RTCompactArgs");
	}

	// 4. Shared Ray Reuse
	if (!m_ReusePipeline)
	{
		KRenderGlobal::RenderDevice->CreateComputePipeline(m_ReusePipeline);
		m_ReusePipeline->BindUniformBuffer(0, cameraBuffer);
		m_ReusePipeline->BindSampler(1, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		m_ReusePipeline->BindSampler(2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), gbSampler, true);
		m_ReusePipeline->BindStorageBuffer(3, m_RayBuffer, COMPUTE_RESOURCE_IN, true);
		m_ReusePipeline->BindStorageBuffer(4, m_SampleBuffer, COMPUTE_RESOURCE_IN, true);
		m_ReusePipeline->BindStorageImage(5, m_ResolvedColorTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		m_ReusePipeline->BindStorageImage(6, m_ResolvedHitInfoTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		m_ReusePipeline->BindDynamicUniformBuffer(7);
		m_ReusePipeline->BindSampler(9, KRenderGlobal::HiZBuffer.GetMinBuffer()->GetFrameBuffer(), hiZSampler, true);
		m_ReusePipeline->BindSampler(8, KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetSpecularIrradianceSampler(), true);
		if (!m_ReusePipeline->Init("reflection/reflection_reuse.comp", hitInfoEnv, asyncCompile)) return false;
		m_ReusePipeline->SetDebugName("Reflection_RayReuse");
	}

	// 5. Shared SVGF Temporal Accumulation (exact ssr_temporal logic + static virtual-point reprojection)
	{
		IKComputePipelinePtr& pipe = m_TemporalPipeline;
		if (!pipe)
		{
		KRenderGlobal::RenderDevice->CreateComputePipeline(pipe);
		pipe->BindUniformBuffer(0, cameraBuffer);
		pipe->BindSampler(1, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		pipe->BindSampler(2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1)->GetFrameBuffer(), gbSampler, true);
		pipe->BindSampler(3, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), gbSampler, true);
		pipe->BindStorageImage(4, m_ResolvedColorTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(5, m_ResolvedHitInfoTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindSampler(6, m_HistoryColorTarget->GetFrameBuffer(), gbSampler, true);
		pipe->BindStorageImage(7, m_HistoryMomentsTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(8, m_HistoryNormalDepthTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(9, m_TempFinalColorTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindStorageImage(10, m_TempFinalMomentsTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		if (m_WriteVariance) pipe->BindStorageImage(11, m_VarianceTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindDynamicUniformBuffer(12);
		pipe->BindSampler(13, KRenderGlobal::HiZBuffer.GetMinBuffer()->GetFrameBuffer(), hiZSampler, true);
		KShaderCompileEnvironment temporalEnv = hitInfoEnv;
		temporalEnv.macros.push_back({ "WRITE_VARIANCE", m_WriteVariance ? "1" : "0" });
		if (!pipe->Init("reflection/reflection_temporal.comp", temporalEnv, asyncCompile)) return false;
		pipe->SetDebugName("Reflection_Temporal");
		}
	}

	// 6. Blit + Shared-Memory 7x7 Outlier Firefly Removal (reusing ssr_blit.frag algorithm)
	auto initBlitPipe = [&](IKComputePipelinePtr& pipe, IKRenderTargetPtr outSeedTarget, const std::string& name)
	{
		if (pipe) return true;
		KRenderGlobal::RenderDevice->CreateComputePipeline(pipe);
		pipe->BindSampler(0, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		pipe->BindStorageImage(1, m_TempFinalColorTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(2, m_TempFinalMomentsTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(3, m_HistoryColorTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindStorageImage(4, m_HistoryMomentsTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindStorageImage(5, m_HistoryNormalDepthTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindStorageImage(6, outSeedTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindDynamicUniformBuffer(7);
		pipe->BindSampler(8, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), gbSampler, true);
		if (!pipe->Init("reflection/reflection_blit.comp", KShaderCompileEnvironment(), asyncCompile)) return false;
		pipe->SetDebugName(name.c_str());
		return true;
	};

	if (!initBlitPipe(m_BlitToComposePipeline, m_ComposeTarget, "Reflection_BlitCompose")) return false;
	if (m_WriteVariance && !initBlitPipe(m_BlitToBlur0Pipeline, GetBlurTarget(0), "Reflection_BlitBlur0")) return false;

	// 7. 3x3 Contact-Hardened SVGF A-Trous Denoiser & Final Compose (reads 1:1 half-res HistoryNormalDepth & Variance.ra)
	auto initAtrousPipe = [&](IKComputePipelinePtr& pipe, IKRenderTargetPtr inputTarget, IKRenderTargetPtr outputTarget, const std::string& name)
	{
		if (pipe) return true;
		KRenderGlobal::RenderDevice->CreateComputePipeline(pipe);
		pipe->BindUniformBuffer(0, cameraBuffer);
		pipe->BindStorageImage(1, m_HistoryNormalDepthTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(2, inputTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(3, m_VarianceTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(4, m_ResolvedHitInfoTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
		pipe->BindStorageImage(5, outputTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		pipe->BindDynamicUniformBuffer(6);
		if (!pipe->Init("reflection/reflection_atrous.comp", hitInfoEnv, asyncCompile)) return false;
		pipe->SetDebugName(name.c_str());
		return true;
	};

	for (uint32_t i = 0; m_WriteVariance && i < 2; ++i)
	{
		if (!initAtrousPipe(m_AtrousPingPongPipeline[i], GetBlurTarget((i + 1u) & 1u), GetBlurTarget(i),
			"Reflection_AtrousPingPong_" + std::to_string(i))) return false;
		if (!initAtrousPipe(m_AtrousComposeFromBlurPipeline[i], GetBlurTarget(i), m_ComposeTarget,
			"Reflection_AtrousComposeBlur_" + std::to_string(i))) return false;
	}

	if (runSSR && m_CollectDiagnostics && !m_SSRDiagnosticsPipeline)
	{
		KRenderGlobal::RenderDevice->CreateComputePipeline(m_SSRDiagnosticsPipeline);
		m_SSRDiagnosticsPipeline->BindStorageBuffer(0, m_SampleBuffer, COMPUTE_RESOURCE_IN, true);
		m_SSRDiagnosticsPipeline->BindStorageBuffer(3, m_DiagnosticsBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
		m_SSRDiagnosticsPipeline->BindDynamicUniformBuffer(4);
		KShaderCompileEnvironment env;
		env.macros.push_back({ "REFLECTION_DIAGNOSTICS_ONLY", "1" });
		if (!m_SSRDiagnosticsPipeline->Init("reflection/rt_compact_args.comp", env, asyncCompile)) return false;
		m_SSRDiagnosticsPipeline->SetDebugName("Reflection_SSRDiagnostics");
	}
	return true;
}

bool KScreenSpaceReflection::CanUseRayQuery(KGPUSceneComputeView& outView, std::shared_ptr<KRayTraceScene>& outRTScene, bool& supported) const
{
	supported = false;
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
	supported = true;
	if (!KRenderGlobal::GPUScene.IsActiveForScene(KRenderGlobal::Renderer.GetScene()) ||
		!KRenderGlobal::GPUScene.IsInstanceDataReadyForCurrentFrame())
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
		outRTScene->GetInstanceMappingCount() == 0 ||
		!outRTScene->GetOpacityInstanceBuffer() ||
		outRTScene->GetOpacityTextureImages().empty() ||
		outRTScene->GetOpacityTextureImages().size() != outRTScene->GetOpacityTextureSamplers().size())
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
	IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
	IKSamplerPtr gbSampler = KRenderGlobal::GBuffer.GetSampler();
	IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();
	m_RTTracePipeline->BindUniformBuffer(5, cameraBuffer);
	m_RTTracePipeline->BindSampler(6, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
	m_RTTracePipeline->BindSampler(7, KRenderGlobal::HiZBuffer.GetMinBuffer()->GetFrameBuffer(), hiZSampler, true);
	m_RTTracePipeline->BindStorageBuffer(8, rtScene->GetOpacityInstanceBuffer(), COMPUTE_RESOURCE_IN, true);
	m_RTTracePipeline->BindSamplers(9, rtScene->GetOpacityTextureImages(), rtScene->GetOpacityTextureSamplers(), true);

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
	m_RTShadePipeline->BindStorageBuffer(20, m_PackingDiagnosticsBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);

	m_RTShadePipeline->BindSampler(21, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), gbSampler, true);
	m_RTShadePipeline->BindSampler(22, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
	m_RTShadePipeline->BindSampler(23, KRenderGlobal::HiZBuffer.GetMinBuffer()->GetFrameBuffer(), hiZSampler, true);
	m_RTShadePipeline->BindUniformBuffer(24, cameraBuffer);
	m_RTShadePipeline->BindSampler(25, m_BoundHistoryColor, gbSampler, true);
	m_RTShadePipeline->BindStorageImage(30, m_HistoryNormalDepthTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
	m_RTShadePipeline->BindSampler(26, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1)->GetFrameBuffer(), gbSampler, true);

	auto& cache = KRenderGlobal::WorldDiffuseGICache;
	const auto screen = cache.GetScreenInput();
	const auto volume = cache.GetVolume();
	if (!m_RTPipelinesInitialized || m_BoundDiffuseGI != screen.image)
	{
		m_RTShadePipeline->BindSampler(RT_SHADE_SCREEN_GI_BINDING,
			screen.image ? screen.image : KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2)->GetFrameBuffer(), gbSampler, true);
		m_BoundDiffuseGI = screen.image;
	}
	if (volume.IsValid() && m_BoundWorldDiffuseGI != volume.images)
	{
		m_BoundWorldDiffuseGI = volume.images;
		std::vector<IKFrameBufferPtr> volumeImages(volume.images.begin(), volume.images.end());
		std::vector<IKSamplerPtr> volumeSamplers(volumeImages.size(), cache.GetVolumeSampler());
		m_RTShadePipeline->BindSamplers(RT_SHADE_WORLD_GI_BINDING, volumeImages, volumeSamplers, false);
	}
	if (KRenderGlobal::LightManager.IsInitialized())
	{
		m_RTShadePipeline->BindStorageBuffer(29, KRenderGlobal::LightManager.GetLightDataBuffer(), COMPUTE_RESOURCE_IN, true);
	}

	if (m_RTTranslucentPipeline)
	{
		m_RTTranslucentPipeline->BindAccelerationStructure(0, rtScene->GetTopDownAS(), true);
		m_RTTranslucentPipeline->BindStorageBuffer(1, m_RayBuffer, COMPUTE_RESOURCE_IN, true);
		m_RTTranslucentPipeline->BindStorageBuffer(2, m_SampleBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
		m_RTTranslucentPipeline->BindUniformBuffer(3, cameraBuffer);
		m_RTTranslucentPipeline->BindStorageBuffer(4, rtScene->GetInstanceMappingBuffer(), COMPUTE_RESOURCE_IN, true);
		m_RTTranslucentPipeline->BindStorageBuffer(5, view.instanceDataBuffer, COMPUTE_RESOURCE_IN, true);
		m_RTTranslucentPipeline->BindStorageBuffer(6, view.meshStateBuffer, COMPUTE_RESOURCE_IN, true);
		m_RTTranslucentPipeline->BindStorageBuffer(7, view.indexBuffer, COMPUTE_RESOURCE_IN, true);
		m_RTTranslucentPipeline->BindStorageBuffer(8, view.vertexBuffers[VF_POINT_NORMAL_UV], COMPUTE_RESOURCE_IN, true);
		m_RTTranslucentPipeline->BindStorageBuffer(9, view.vertexBuffers[VF_TANGENT_BINORMAL], COMPUTE_RESOURCE_IN, true);
		m_RTTranslucentPipeline->BindStorageBuffer(10, view.materialRecordBuffer, COMPUTE_RESOURCE_IN, true);
		m_RTTranslucentPipeline->BindStorageBuffer(11, view.materialParamBuffer, COMPUTE_RESOURCE_IN, true);
		m_RTTranslucentPipeline->BindStorageBuffer(12, view.materialTextureBindingBuffer, COMPUTE_RESOURCE_IN, true);
		m_RTTranslucentPipeline->BindSamplers(13, *view.materialTextureImages, *view.materialTextureSamplers, true);
		m_RTTranslucentPipeline->BindSampler(14, KRenderGlobal::CubeMap.GetDiffuseIrradiance()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetDiffuseIrradianceSampler(), true);
		m_RTTranslucentPipeline->BindSampler(15, KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetSpecularIrradianceSampler(), true);
		m_RTTranslucentPipeline->BindSampler(16, KRenderGlobal::CubeMap.GetIntegrateBRDF()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetIntegrateBRDFSampler(), true);
		m_RTTranslucentPipeline->BindSampler(17, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbSampler, true);
		m_RTTranslucentPipeline->BindSampler(18, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), gbSampler, true);
		m_RTTranslucentPipeline->BindSampler(19, KRenderGlobal::HiZBuffer.GetMinBuffer()->GetFrameBuffer(), hiZSampler, true);
		m_RTTranslucentPipeline->BindDynamicUniformBuffer(20);
		m_RTTranslucentPipeline->BindStorageBuffer(21, m_PackingDiagnosticsBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
		if (KRenderGlobal::LightManager.IsInitialized())
		{
			m_RTTranslucentPipeline->BindStorageBuffer(22, KRenderGlobal::LightManager.GetLightDataBuffer(), COMPUTE_RESOURCE_IN, true);
		}
	}

	m_BoundGPUSceneRevision = view.snapshotRevision;
	m_BoundRTMappingRevision = rtScene->GetMappingRevision();
	m_BoundRTOpacityRevision = rtScene->GetOpacityRevision();
	m_BoundRayCount = m_Width * m_Height;
	m_BoundRTTextureCount = view.materialTextureImages->size();
	m_BoundRTOpacityTextureCount = rtScene->GetOpacityTextureImages().size();
}

bool KScreenSpaceReflection::EnsureRTPipelines(const KGPUSceneComputeView& view, const std::shared_ptr<KRayTraceScene>& rtScene)
{
	const uint32_t rayCount = m_Width * m_Height;
	const auto volume = KRenderGlobal::WorldDiffuseGICache.GetVolume();
	const bool hasWorldGI = volume.IsValid();
	const bool worldVolumeChanged = m_BoundWorldDiffuseGI != volume.images;
	if (m_RTPipelinesInitialized &&
		(m_BoundRTTextureCount != view.materialTextureImages->size() ||
			m_BoundRTOpacityTextureCount != rtScene->GetOpacityTextureImages().size() ||
			worldVolumeChanged))
	{
		if (worldVolumeChanged) m_HistoryCamera = nullptr;
		RetireRTResources(false);
	}

	const bool initBase = !m_RTPipelinesInitialized;
	const bool initTranslucent = !m_RTTranslucentPipeline && !m_RTTranslucentInitializationFailed;
	auto baseFailed = [&]()
	{
		RetireRTResources(false);
		m_RTInitializationFailed = true;
		m_FailedRTTextureCount = view.materialTextureImages->size();
		m_FailedRTOpacityTextureCount = rtScene->GetOpacityTextureImages().size();
		m_FailedRTWithWorldGI = hasWorldGI;
		return false;
	};

	auto* device = KRenderGlobal::RenderDevice;
	if (initBase && (!device->CreateComputePipeline(m_RTTracePipeline) || !device->CreateComputePipeline(m_RTShadePipeline)))
		return baseFailed();
	if (initTranslucent) device->CreateComputePipeline(m_RTTranslucentPipeline);
	if (initBase || initTranslucent ||
		m_BoundGPUSceneRevision != view.snapshotRevision ||
		m_BoundRTMappingRevision != rtScene->GetMappingRevision() ||
		m_BoundRTOpacityRevision != rtScene->GetOpacityRevision() ||
		m_BoundRayCount != rayCount)
	{
		BindRTResources(view, rtScene);
	}

	KShaderCompileEnvironment rtEnv;
	rtEnv.enableSourceDebug = false;
	if (initBase)
	{
		if (!m_RTTracePipeline->Init("reflection/rt_trace.comp", rtEnv, false)) return baseFailed();
		m_RTTracePipeline->SetDebugName("Reflection_RTTrace");

		auto shadeEnv = rtEnv;
		if (!hasWorldGI) shadeEnv.macros.push_back({ "REFLECTION_SCREEN_GI_ONLY", "1" });
		if (!m_RTShadePipeline->Init("reflection/rt_shade.comp", shadeEnv, false)) return baseFailed();
		m_RTShadePipeline->SetDebugName("Reflection_RTShade");
		m_RTPipelinesInitialized = true;
	}

	if (initTranslucent)
	{
		if (m_RTTranslucentPipeline && m_RTTranslucentPipeline->Init("reflection/rt_translucent.comp", rtEnv, false))
		{
			m_RTTranslucentPipeline->SetDebugName("Reflection_RTTranslucent");
			m_HistoryCamera = nullptr;
		}
		else
		{
			Retire(m_RTTranslucentPipeline);
			m_RTTranslucentInitializationFailed = true;
			KG_LOGW(LM_RENDER, "RTR translucent pipeline unavailable. Opaque RTR remains active.");
		}
	}
	return true;
}

void KScreenSpaceReflection::RetiredResources::UnInit()
{
	for (auto& p : pipelines) SAFE_UNINIT(p);
	for (auto& t : targets) SAFE_UNINIT(t);
	for (auto& b : buffers) SAFE_UNINIT(b);
}

KScreenSpaceReflection::RetiredResources& KScreenSpaceReflection::Retirement()
{
	if (m_RetiredResources.empty() || m_RetiredResources.back().lastUseFrame != m_LastUseFrame)
	{
		m_RetiredResources.emplace_back();
		m_RetiredResources.back().lastUseFrame = m_LastUseFrame;
	}
	return m_RetiredResources.back();
}

void KScreenSpaceReflection::Retire(IKComputePipelinePtr& value)
{
	if (value) Retirement().pipelines.push_back(std::move(value));
}

void KScreenSpaceReflection::Retire(IKRenderTargetPtr& value)
{
	if (value) Retirement().targets.push_back(std::move(value));
}

void KScreenSpaceReflection::Retire(IKStorageBufferPtr& value)
{
	if (value) Retirement().buffers.push_back(std::move(value));
}

void KScreenSpaceReflection::DestroyReadyRetiredResources(uint64_t completedFrame)
{
	for (auto it = m_RetiredResources.begin(); it != m_RetiredResources.end();)
	{
		if (it->lastUseFrame <= completedFrame)
		{
			it->UnInit();
			it = m_RetiredResources.erase(it);
		}
		else ++it;
	}
}

void KScreenSpaceReflection::RetireRTResources(bool buffers)
{
	Retire(m_RTTracePipeline);
	Retire(m_RTShadePipeline);
	Retire(m_RTTranslucentPipeline);
	m_RTTranslucentInitializationFailed = false;
	m_BoundDiffuseGI.reset();
	m_BoundWorldDiffuseGI = {};
	if (buffers)
	{
		Retire(m_RTCompactPipeline);
		Retire(m_RTIntersectionBuffer);
		Retire(m_RTListBuffer);
		Retire(m_IndirectArgsBuffer);
		m_IntersectionCapacity = m_MaxRTBatches = 0;
	}
	m_RTPipelinesInitialized = false;
	m_BoundGPUSceneRevision = 0;
	m_BoundRTMappingRevision = 0;
	m_BoundRTOpacityRevision = 0;
	m_BoundRayCount = 0;
	m_BoundRTTextureCount = 0;
	m_BoundRTOpacityTextureCount = 0;
}

void KScreenSpaceReflection::ReleaseUnusedSceneResources()
{
	RetireRTResources(true);
	DestroyReadyRetiredResources(UINT64_MAX);
	m_SurfaceColorHistory = {};
	m_HistoryCamera = nullptr;
	m_HistoryMode = REFLECTION_MODE_DISABLED;
	m_DynamicLightReactionFrames = 0;
	m_DiagnosticsReadable = false;
}

void KScreenSpaceReflection::RetireWorkingResources()
{
	RetireRTResources(true);
	for (IKComputePipelinePtr* p : { &m_RayGenPipeline, &m_SSRTracePipeline, &m_SSRDiagnosticsPipeline, &m_ReusePipeline }) Retire(*p);
	for (uint32_t i = 0; i < 2; ++i)
	{
		for (IKComputePipelinePtr* p : { &m_AtrousPingPongPipeline[i], &m_AtrousComposeFromBlurPipeline[i] }) Retire(*p);
	}
	Retire(m_TemporalPipeline);
	Retire(m_BlitToComposePipeline);
	Retire(m_BlitToBlur0Pipeline);
	Retire(m_HistoryColorTarget);
	Retire(m_HistoryMomentsTarget);
	Retire(m_HistoryNormalDepthTarget);
	for (IKRenderTargetPtr* t : { &m_ResolvedColorTarget, &m_ResolvedHitInfoTarget, &m_TempFinalColorTarget, &m_TempFinalMomentsTarget, &m_VarianceTarget }) Retire(*t);
	for (IKStorageBufferPtr* b : { &m_RayBuffer, &m_SampleBuffer, &m_DiagnosticsBuffer, &m_PackingDiagnosticsBuffer }) Retire(*b);
	m_HistoryCamera = nullptr;
	m_HistoryMode = REFLECTION_MODE_DISABLED;
	m_DynamicLightReactionFrames = 0;
	m_DiagnosticsReadable = false;
}

bool KScreenSpaceReflection::PrepareResources(bool active, bool runSSR, bool runRT, bool writeVariance, bool retainRT)
{
	if (!active)
	{
		if (!retainRT) RetireWorkingResources();
		m_HistoryCamera = nullptr;
		m_HistoryMode = REFLECTION_MODE_DISABLED;
		m_DiagnosticsReadable = false;

		return true;
	}
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	const uint64_t rayCount = uint64_t(m_Width) * m_Height;
	const auto gb = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer();
	if (uint64_t(gb->GetWidth()) * gb->GetHeight() > (uint64_t(1) << 31u)) return false;
	auto buffer = [&](IKStorageBufferPtr& b, uint64_t size, const char* name, bool indirect = false)
	{
		if (b) return true;
		IKStorageBufferPtr created;
		if (!device->CreateStorageBuffer(created) || !created->InitMemory(size, nullptr) || !created->InitDevice(indirect, false))
		{
			SAFE_UNINIT(created);
			return false;
		}
		created->SetDebugName(name);
		b = std::move(created);
		return true;
	};
	auto image = [&](IKRenderTargetPtr& t, PixelFormat format, const char* name)
	{
		if (t) return true;
		IKRenderTargetPtr created;
		if (!device->CreateRenderTarget(created) || !created->InitFromStorage(m_FullWidth, m_FullHeight, 1, format))
		{
			SAFE_UNINIT(created);
			return false;
		}
		t = std::move(created);
		t->GetFrameBuffer()->SetDebugName(name);
		return true;
	};
	// Keep GPU counters local; optional Read() uses the existing staging readback.
	if (!buffer(m_RayBuffer, rayCount * REFLECTION_RAY_SIZE, "Reflection_RayBuffer") ||
		!buffer(m_SampleBuffer, rayCount * REFLECTION_SAMPLE_SIZE, "Reflection_SampleBuffer") ||
		!buffer(m_DiagnosticsBuffer, sizeof(Diagnostics), "Reflection_Diagnostics") ||
		!buffer(m_PackingDiagnosticsBuffer, sizeof(PackingDiagnostics), "Reflection_PackingDiagnostics")) return false;
	if (!image(m_ResolvedColorTarget, PF_R16G16B16A16_FLOAT, "Reflection_ResolvedColor") ||
		!image(m_ResolvedHitInfoTarget, m_ResolvedHitInfoFormat, "Reflection_ResolvedHitInfo") ||
		!image(m_TempFinalColorTarget, PF_R16G16B16A16_FLOAT, "Reflection_TempFinalColor") ||
		!image(m_TempFinalMomentsTarget, PF_R16G16B16A16_FLOAT, "Reflection_TempFinalMoments")) return false;
	{
		if (!image(m_HistoryColorTarget, PF_R16G16B16A16_FLOAT, "Reflection_HistoryColor") ||
			!image(m_HistoryMomentsTarget, PF_R16G16B16A16_FLOAT, "Reflection_HistoryMoments")) return false;
	}
	if (!image(m_HistoryNormalDepthTarget, PF_R16G16B16A16_FLOAT, "Reflection_HistoryNormalDepth")) return false;
	if (m_WriteVariance != writeVariance)
	{
		Retire(m_TemporalPipeline);
		if (!writeVariance) Retire(m_BlitToBlur0Pipeline);
		for (uint32_t i = 0; i < 2; ++i)
		{
			Retire(m_AtrousPingPongPipeline[i]);
			Retire(m_AtrousComposeFromBlurPipeline[i]);
		}
		if (!writeVariance) Retire(m_VarianceTarget);
		m_WriteVariance = writeVariance;
	}
	if (writeVariance)
	{
		if (!image(m_VarianceTarget, PF_R16G16B16A16_FLOAT, "Reflection_Variance")) return false;
	}
	if (runRT)
	{
		if (!m_RTIntersectionBuffer)
		{
			KRenderDeviceProperties* limits = nullptr;
			if (!device->QueryProperty(&limits) || !limits) return false;
			const uint64_t capacity = std::min({ rayCount, uint64_t(RT_BATCH_CAPACITY),
				uint64_t(limits->maxComputeWorkGroupCountX) * REFLECTION_RT_GROUP_SIZE, uint64_t(limits->storageBufferMaxRange) / RT_INTERSECTION_SIZE });
			if (!capacity) return false;
			m_IntersectionCapacity = uint32_t(capacity);
			m_MaxRTBatches = uint32_t((rayCount + capacity - 1u) / capacity);
		}
		if (!buffer(m_RTIntersectionBuffer, uint64_t(m_IntersectionCapacity) * RT_INTERSECTION_SIZE, "Reflection_RTIntersectionBuffer") ||
			!buffer(m_RTListBuffer, (rayCount + 1u) * sizeof(uint32_t), "Reflection_RTListBuffer") ||
			!buffer(m_IndirectArgsBuffer, uint64_t(m_MaxRTBatches) * 16u, "Reflection_RTIndirectArgs", true)) return false;
	}
	else if (!retainRT) RetireRTResources(true);
	if (!InitializeComputePipelines(runSSR))
	{
		RetireWorkingResources();

		return false;
	}

	return true;
}

void KScreenSpaceReflection::DispatchRTBatches(KRHICommandList& commandList, const KCamera& camera,
	const std::shared_ptr<KRayTraceScene>& rtScene, const KReflectionFrameParams& frame, bool mainView, bool historyColorValid)
{
	const uint32_t rayCount = m_Width * m_Height;
	auto& cache = KRenderGlobal::WorldDiffuseGICache;
	const auto screen = cache.GetScreenInput();
	if (screen.image != m_BoundDiffuseGI)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		m_RTShadePipeline->BindSampler(RT_SHADE_SCREEN_GI_BINDING,
			screen.image ? screen.image : KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2)->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);
		m_BoundDiffuseGI = screen.image;
		m_HistoryCamera = nullptr;
	}
	const auto volume = cache.GetVolume();
	const bool hasWorldGI = volume.IsValid();
	const bool useWorldGI = mainView && hasWorldGI && cache.IsReady();
	const glm::vec3 extent = hasWorldGI ? volume.cellSize * glm::vec3(volume.images[0]->GetWidth(),
		volume.images[0]->GetHeight(), volume.images[0]->GetDepth()) : glm::vec3(0.0f);
	const uint32_t worldFlags = (useWorldGI ? WORLD_GI_ENABLED : 0u) |
		(screen.reinhard ? WORLD_GI_REINHARD : 0u) |
		(screen.image ? WORLD_GI_SCREEN_ENABLED : 0u);
	RTShadeParamsGPU shade;
	const float maxPBRLod = float(KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer()->GetMipmaps() - 1);
	const glm::vec3 sunRad = KRenderGlobal::LightManager.IsInitialized() ? KRenderGlobal::LightManager.GetEffectiveSunRadiance() : glm::vec3(1.0f);
	shade.sunLightDirAndMaxPBRLod = glm::vec4(KRenderGlobal::CascadedShadowMap.GetCamera().GetForward(), maxPBRLod);
	shade.sunRadianceAndShadowMaxT = glm::vec4(sunRad, std::max(camera.GetFar(), 100.0f));
	const uint32_t rtQuality = static_cast<uint32_t>(std::max<int32_t>(RT_SHADE_QUALITY_1BOUNCE_NO_GI, std::min<int32_t>(RT_SHADE_QUALITY_2BOUNCE_1GI, m_RTShadeQuality)));
	shade.countsAndFlags = glm::uvec4(rayCount, rtQuality,
		(m_RTUnshadowed ? RT_SHADE_FLAG_UNSHADOWED : 0u) |
		(m_ForceMirror ? RT_SHADE_FLAG_FORCE_MIRROR : 0u) |
		((screen.image || useWorldGI) ? RT_SHADE_FLAG_ENABLE_GI : 0u) |
		(historyColorValid ? RT_SHADE_FLAG_HISTORY_COLOR_VALID : 0u),
		m_DebugView == REFLECTION_DEBUG_RT_SUN_VIS ? RT_SHADE_DEBUG_SUN_VISIBILITY : RT_SHADE_DEBUG_NONE);
	shade.lodAndIBLParams = glm::vec4(-1.0f, 0.1f, 1.0f, float(rtScene->GetInstanceMappingCount()));
	shade.frame = frame;
	shade.worldGIOriginAndCellSize = glm::vec4(volume.origin, volume.cellSize);
	shade.worldGIInvExtentAndFlags = glm::vec4(hasWorldGI ? 1.0f / extent : glm::vec3(0.0f), float(worldFlags));
	shade.worldGIOptions = glm::vec4(0.22f, volume.origin + extent);
	for (uint32_t batch = 0; batch < m_MaxRTBatches; ++batch)
	{
		const glm::uvec4 batchInfo(batch * m_IntersectionCapacity, m_IntersectionCapacity, 0u, 0u);
		const uint64_t indirectOffset = uint64_t(batch) * 16u;
		commandList.BeginDebugMarker("Reflection_RTTraceIndirect", glm::vec4(0.2f, 0.9f, 0.9f, 1.0f));
		RTTraceParamsGPU trace{ rayCount, 0u, 0u, 0x01u, frame, batchInfo };
		KDynamicConstantBufferUsage traceUsage;
		traceUsage.binding = 4;
		traceUsage.range = sizeof(trace);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&trace, traceUsage);
		commandList.ExecuteIndirect(m_RTTracePipeline, m_IndirectArgsBuffer, &traceUsage, indirectOffset);
		commandList.EndDebugMarker();

		commandList.BeginDebugMarker("Reflection_RTShadeIndirect", glm::vec4(0.2f, 0.6f, 0.95f, 1.0f));
		shade.batchInfo = batchInfo;
		KDynamicConstantBufferUsage shadeUsage;
		shadeUsage.binding = 19;
		shadeUsage.range = sizeof(shade);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&shade, shadeUsage);
		commandList.ExecuteIndirect(m_RTShadePipeline, m_IndirectArgsBuffer, &shadeUsage, indirectOffset);
		commandList.EndDebugMarker();
	}
}

void KScreenSpaceReflection::DispatchClearCompose(KRHICommandList& commandList)
{
	if (m_ComposeCleared) return;
	m_LastUseFrame = KRenderGlobal::CurrentFrameNum;
	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
	commandList.Execute(m_ClearComposePipeline, DivRoundUp(m_FullWidth, REFLECTION_SCREEN_GROUP_SIZE), DivRoundUp(m_FullHeight, REFLECTION_SCREEN_GROUP_SIZE), 1u);
	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER);
	m_ComposeCleared = true;
}

bool KScreenSpaceReflection::Init(uint32_t width, uint32_t height, float ratio, bool resolveInFullResolution)
{
	UnInit();
	m_Ratio = ratio;
	m_ResolveInFullResolution = resolveInFullResolution;
	return Resize(width, height);
}

bool KScreenSpaceReflection::UnInit()
{
	// Renderer shutdown and actual resize already run at the existing GPU-safe boundary.
	m_DebugDrawer.UnInit();
	RetireWorkingResources();
	DestroyReadyRetiredResources(UINT64_MAX);
	SAFE_UNINIT(m_ClearComposePipeline);
	SAFE_UNINIT(m_ComposeTarget);
	m_SurfaceColorHistory = {};
	m_BoundHistoryColor.reset();
	m_LastUseFrame = 0;
	m_FullWidth = m_FullHeight = m_Width = m_Height = 0;
	m_RTUnavailableFrames = 0;
	m_RTInitializationFailed = false;
	m_LastRequestedMode = REFLECTION_MODE_DISABLED;
	m_DynamicLightReactionFrames = 0;
	m_ComposeCleared = true;
	return true;
}

bool KScreenSpaceReflection::Reload()
{
	FLUSH_PENDING_RENDER_JOB();
	KRenderGlobal::ShaderManager.ClearSourceCache();
	bool success = true;
	auto reload = [&](IKComputePipelinePtr& pipeline)
	{
		if (pipeline) success = pipeline->Reload(true) && success;
		Retire(pipeline);
	};
	for (IKComputePipelinePtr* p : { &m_RayGenPipeline, &m_SSRTracePipeline, &m_RTCompactPipeline, &m_SSRDiagnosticsPipeline,
		&m_RTTracePipeline, &m_RTShadePipeline, &m_ReusePipeline, &m_ClearComposePipeline, &m_TemporalPipeline, &m_BlitToComposePipeline, &m_BlitToBlur0Pipeline })
	{
		reload(*p);
	}
	for (uint32_t i = 0; i < 2; ++i)
		for (IKComputePipelinePtr* p : { &m_AtrousPingPongPipeline[i], &m_AtrousComposeFromBlurPipeline[i] })
			reload(*p);

	if (m_RTTranslucentPipeline) m_RTTranslucentPipeline->Reload(true);
	RetireRTResources(false);
	OnShadersReloaded();
	m_DiagnosticsReadable = false;
	return success;
}

void KScreenSpaceReflection::OnShadersReloaded()
{
	Retire(m_RTTranslucentPipeline);
	m_RTTranslucentInitializationFailed = false;
	m_RTInitializationFailed = false;
	m_HistoryCamera = nullptr;
}

bool KScreenSpaceReflection::Resize(uint32_t width, uint32_t height)
{
	if (!width || !height || !(m_Ratio > 0.0f && m_Ratio <= 1.0f)) return false;
	const uint32_t rayWidth = std::max(uint32_t(width * m_Ratio), 1u);
	const uint32_t rayHeight = std::max(uint32_t(height * m_Ratio), 1u);
	const uint32_t fullWidth = m_ResolveInFullResolution ? width : rayWidth;
	const uint32_t fullHeight = m_ResolveInFullResolution ? height : rayHeight;
	if (uint64_t(rayWidth) * rayHeight > std::numeric_limits<uint32_t>::max()) return false;
	m_SurfaceColorHistory = {};
	m_RTInitializationFailed = false;
	m_RTTranslucentInitializationFailed = false;
	m_HistoryCamera = nullptr;
	m_HistoryMode = REFLECTION_MODE_DISABLED;
	m_DiagnosticsReadable = false;
	if (m_FullWidth == fullWidth && m_FullHeight == fullHeight && m_Width == rayWidth && m_Height == rayHeight) return true;
	RetireWorkingResources();
	DestroyReadyRetiredResources(UINT64_MAX);
	m_LastUseFrame = 0;
	m_Width = rayWidth; m_Height = rayHeight;
	m_FullWidth = fullWidth; m_FullHeight = fullHeight;
	KRenderDeviceProperties* properties = nullptr;
	KRenderGlobal::RenderDevice->QueryProperty(&properties);
	m_ResolvedHitInfoFormat = properties && properties->r32fStorageImageSupport ? PF_R32_FLOAT
		: properties && properties->r32uiStorageImageSupport ? PF_R32_UINT : PF_R16G16B16A16_FLOAT;
	m_DebugDrawer.UnInit();
	SAFE_UNINIT(m_ClearComposePipeline);
	if (!m_ComposeTarget) KRenderGlobal::RenderDevice->CreateRenderTarget(m_ComposeTarget);
	if (!m_ComposeTarget->InitFromStorage(fullWidth, fullHeight, 1, PF_R16G16B16A16_FLOAT)) return false;
	m_ComposeTarget->GetFrameBuffer()->SetDebugName("Reflection_ComposeTarget");
	m_ComposeCleared = true; // InitFromStorage clears the newly created image.
	m_DebugDrawer.Init(m_ComposeTarget->GetFrameBuffer(), 0, 0, 1, 1);
	return true;
}

bool KScreenSpaceReflection::ReadDiagnostics(Diagnostics& outDiagnostics) const
{
	outDiagnostics = {};
	if (!m_CollectDiagnostics || !m_Enable || m_Mode == REFLECTION_MODE_DISABLED || !m_DiagnosticsReadable || !m_DiagnosticsBuffer) return true;
	return m_DiagnosticsBuffer->Read(&outDiagnostics);
}

bool KScreenSpaceReflection::ReadPackingDiagnostics(PackingDiagnostics& outDiagnostics) const
{
	outDiagnostics = {};
	if (!m_CollectDiagnostics || !m_Enable || m_Mode == REFLECTION_MODE_DISABLED || !m_DiagnosticsReadable || !m_PackingDiagnosticsBuffer) return true;
	return m_PackingDiagnosticsBuffer->Read(&outDiagnostics);
}

bool KScreenSpaceReflection::DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	return m_DebugDrawer.Render(renderPass, commandList);
}

bool KScreenSpaceReflection::UsesPrimaryGI() const
{
	if (!m_Enable || (m_Mode != REFLECTION_MODE_RTR && m_Mode != REFLECTION_MODE_HYBRID) ||
		m_RTShadeQuality < RT_SHADE_QUALITY_1BOUNCE_GI || !KRenderGlobal::EnableRayTrace || !KRenderGlobal::EnableGPUScene)
	{
		return false;
	}
	KRenderDeviceProperties* properties = nullptr;
	return KRenderGlobal::RenderDevice->QueryProperty(&properties) && properties && properties->raytraceSupport;
}

void KScreenSpaceReflection::RecordSurfaceColorHistory(const IKRenderScene* scene, const KCamera& camera)
{
	m_SurfaceColorHistory = { KRenderGlobal::GBuffer.GetReflectionHistoryColor()->GetFrameBuffer(),
		scene, &camera, camera.GetPosition(), camera.GetForward() };
}

bool KScreenSpaceReflection::Execute(KRHICommandList& commandList, bool mainView, bool cameraOutdate)
{

	m_DiagnosticsReadable = false;
	if (!m_ClearComposePipeline)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		KRenderGlobal::RenderDevice->CreateComputePipeline(m_ClearComposePipeline);
		m_ClearComposePipeline->BindStorageImage(0, m_ComposeTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
		if (!m_ClearComposePipeline->Init("reflection/reflection_clear.comp", KShaderCompileEnvironment(), false))
		{
			SAFE_UNINIT(m_ClearComposePipeline);
			return false;
		}
		m_ClearComposePipeline->SetDebugName("Reflection_ClearCompose");
	}
	const int32_t requestedMode = m_Enable ? m_Mode : REFLECTION_MODE_DISABLED;
	if (requestedMode != m_LastRequestedMode)
	{
		m_RTInitializationFailed = false;
		m_RTTranslucentInitializationFailed = false;
		m_LastRequestedMode = requestedMode;
	}
	if (requestedMode == REFLECTION_MODE_DISABLED)
	{
		PrepareResources(false, false, false, false, false);
		DispatchClearCompose(commandList);
		return true;
	}
	const KCamera* camera = KRenderGlobal::Renderer.GetCamera();
	if (!camera) { m_HistoryCamera = nullptr; DispatchClearCompose(commandList); return true; }

	const IKFrameBufferPtr historyColor = KRenderGlobal::GBuffer.GetReflectionHistoryColor()->GetFrameBuffer();
	if (historyColor != m_BoundHistoryColor)
	{
		if (m_SSRTracePipeline || m_RTShadePipeline)
		{
			commandList.Flush(RHICommandFlush::FlushRHIThread);
			const auto sampler = KRenderGlobal::GBuffer.GetSampler();
			if (m_SSRTracePipeline) m_SSRTracePipeline->BindSampler(3, historyColor, sampler, true);
			if (m_RTShadePipeline) m_RTShadePipeline->BindSampler(25, historyColor, sampler, true);
		}
		m_BoundHistoryColor = historyColor;
	}

	constexpr float cameraCutDistance = 128.0f;
	constexpr float cameraCutForwardDot = 0.707107f; // 45 degrees
	const glm::vec3 cameraDelta = camera->GetPosition() - m_SurfaceColorHistory.cameraPosition;
	const bool historyColorValid = mainView && !cameraOutdate && m_HistoryCamera == camera &&
		KRenderGlobal::Renderer.GetViewFrameState().historyValid &&
		m_SurfaceColorHistory.image == historyColor && m_SurfaceColorHistory.camera == camera &&
		m_SurfaceColorHistory.scene == KRenderGlobal::Renderer.GetScene() &&
		glm::dot(cameraDelta, cameraDelta) <= cameraCutDistance * cameraCutDistance &&
		glm::dot(camera->GetForward(), m_SurfaceColorHistory.cameraForward) >= cameraCutForwardDot;
	if (mainView && !historyColorValid) m_HistoryCamera = nullptr;

	KGPUSceneComputeView gpuSceneView;
	std::shared_ptr<KRayTraceScene> rtScene;
	const bool wantsRT = requestedMode == REFLECTION_MODE_RTR || requestedMode == REFLECTION_MODE_HYBRID;
	bool rtSupported = false;
	auto queryRT = [&]()
	{
		bool available = wantsRT && CanUseRayQuery(gpuSceneView, rtScene, rtSupported);
		if (!rtSupported) m_RTTranslucentInitializationFailed = false;
		if (!rtSupported || (m_RTInitializationFailed && available &&
			(m_FailedRTTextureCount != gpuSceneView.materialTextureImages->size() ||
				m_FailedRTOpacityTextureCount != rtScene->GetOpacityTextureImages().size() ||
				m_FailedRTWithWorldGI != KRenderGlobal::WorldDiffuseGICache.GetVolume().IsValid())))
		{
			m_RTInitializationFailed = false;
		}
		return available && !m_RTInitializationFailed;
	};
	bool rtAvailable = queryRT();
	const int32_t effectiveAtrous = m_DebugView != REFLECTION_DEBUG_NONE ? 0 : std::max(0, std::min(5, m_AtrousLevel));
	const bool runSSR = requestedMode == REFLECTION_MODE_SSR || requestedMode == REFLECTION_MODE_HYBRID;
	const bool active = requestedMode != REFLECTION_MODE_RTR || rtAvailable;
	const bool needsPreparation = !m_RayBuffer || !m_TemporalPipeline || m_WriteVariance != (effectiveAtrous > 0) ||
		(runSSR && (!m_SSRTracePipeline || (m_CollectDiagnostics && !m_SSRDiagnosticsPipeline))) ||
		(rtAvailable && (!m_RTIntersectionBuffer || !m_RTPipelinesInitialized ||
			(!m_RTTranslucentPipeline && !m_RTTranslucentInitializationFailed) ||
			m_BoundRTTextureCount != gpuSceneView.materialTextureImages->size() ||
			m_BoundRTOpacityTextureCount != rtScene->GetOpacityTextureImages().size() ||
			m_BoundGPUSceneRevision != gpuSceneView.snapshotRevision ||
			m_BoundRTMappingRevision != rtScene->GetMappingRevision() ||
			m_BoundRTOpacityRevision != rtScene->GetOpacityRevision() ||
			m_BoundRayCount != m_Width * m_Height ||
			m_BoundWorldDiffuseGI != KRenderGlobal::WorldDiffuseGICache.GetVolume().images));
	if (active && needsPreparation)
	{
		// Resource initialization uses the backend's shared upload pool. Finish CPU
		// recording before borrowing it; old resources are retained until their last use completes.
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		if (wantsRT) rtAvailable = queryRT();
	}
	m_RTUnavailableFrames = rtAvailable ? 0u : std::min(m_RTUnavailableFrames + 1u, 3u);
	const bool retainRT = rtSupported && m_RTUnavailableFrames < 3u;
	bool prepared = PrepareResources(requestedMode != REFLECTION_MODE_RTR || rtAvailable, runSSR, rtAvailable, effectiveAtrous > 0, retainRT);
	if (rtAvailable && (!prepared || !EnsureRTPipelines(gpuSceneView, rtScene)))
	{
		m_RTInitializationFailed = true;
		m_FailedRTTextureCount = gpuSceneView.materialTextureImages->size();
		m_FailedRTOpacityTextureCount = rtScene->GetOpacityTextureImages().size();
		m_FailedRTWithWorldGI = KRenderGlobal::WorldDiffuseGICache.GetVolume().IsValid();
		KG_LOGW(LM_RENDER, "RTR resource or pipeline initialization failed.");
		rtAvailable = false;
		prepared = PrepareResources(requestedMode != REFLECTION_MODE_RTR, runSSR, false, effectiveAtrous > 0, false);
	}
	if (!prepared)
	{
		DispatchClearCompose(commandList);
		return false;
	}
	if (requestedMode == REFLECTION_MODE_RTR && !rtAvailable)
	{
		DispatchClearCompose(commandList);
		return true;
	}
	const int32_t effectiveMode = requestedMode == REFLECTION_MODE_HYBRID && !rtAvailable ? REFLECTION_MODE_SSR : requestedMode;
	const bool runRT = wantsRT && rtAvailable;
	m_LastUseFrame = KRenderGlobal::CurrentFrameNum;

	const uint32_t rayGroupsX = DivRoundUp(m_Width, REFLECTION_SCREEN_GROUP_SIZE);
	const uint32_t rayGroupsY = DivRoundUp(m_Height, REFLECTION_SCREEN_GROUP_SIZE);
	const uint32_t fullGroupsX = DivRoundUp(m_FullWidth, REFLECTION_SCREEN_GROUP_SIZE);
	const uint32_t fullGroupsY = DivRoundUp(m_FullHeight, REFLECTION_SCREEN_GROUP_SIZE);

	uint32_t raygenFlags = 0u;
	if (m_UseVNDF) raygenFlags |= REFLECTION_RAYGEN_FLAG_USE_VNDF;
	if (m_EnableJitter) raygenFlags |= REFLECTION_RAYGEN_FLAG_ENABLE_JITTER;
	const float fadeStartRoughness = m_ForceMirror ? 1.0f : 0.56f;
	const float maxTraceRoughness = m_ForceMirror ? 1.01f : 0.72f;
	const KReflectionFrameParams frame{
		glm::uvec4(m_Width, m_Height, static_cast<uint32_t>(KRenderGlobal::CurrentFrameNum), raygenFlags),
		glm::vec4(fadeStartRoughness, maxTraceRoughness, std::max(camera->GetFar(), 100.0f), 0.03f),
		glm::vec4(1e-4f, std::max(camera->GetFar(), 100.0f), m_CollectDiagnostics ? 1.0f : 0.0f, 0.0f)
	};

	commandList.BeginDebugMarker("HybridReflection", glm::vec4(0.2f, 0.8f, 1.0f, 1.0f));

	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);

	// =========================================================================
	// 1. Ray Generation
	// =========================================================================
	{
		commandList.BeginDebugMarker("Reflection_RayGen", glm::vec4(0.4f, 0.9f, 0.4f, 1.0f));

		KDynamicConstantBufferUsage usage;
		usage.binding = 5;
		usage.range = sizeof(frame);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&frame, usage);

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
		if (historyColorValid) ssrFlags |= REFLECTION_SSR_FLAG_HISTORY_COLOR_VALID;
		if (runRT) ssrFlags |= REFLECTION_SSR_FLAG_HYBRID;

		const uint32_t maxHiZMip = (KRenderGlobal::HiZBuffer.GetNumMips() > 0) ? (KRenderGlobal::HiZBuffer.GetNumMips() - 1u) : 0u;
		const float mostDetailMip = 0.0f;
		const float maxSteps = float(runRT ? HybridSteps : ScreenSteps);

		params.sizeMipFlags = glm::uvec4(m_Width, m_Height, maxHiZMip, ssrFlags);
		params.traceParams = glm::vec4(m_DepthThickness, 0.0f, maxSteps, mostDetailMip);
		params.frame = frame;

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
			CompactParamsGPU params{ m_Width, m_Height, phase, diagFlag, glm::uvec4(m_IntersectionCapacity, m_MaxRTBatches, 0u, 0u) };
			KDynamicConstantBufferUsage usage;
			usage.binding = 4;
			usage.range = sizeof(params);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);
			commandList.Execute(runRT ? m_RTCompactPipeline : m_SSRDiagnosticsPipeline, gx, gy, 1u, &usage);
		};

		dispatchCompactPhase(REFLECTION_COMPACT_RESET, 1u, 1u);
		dispatchCompactPhase(REFLECTION_COMPACT_UNRESOLVED, rayGroupsX, rayGroupsY);
		if (runRT) dispatchCompactPhase(REFLECTION_COMPACT_BUILD_ARGS, 1u, 1u);

		commandList.EndDebugMarker();
	}

	// =========================================================================
	// 4 & 5. Indirect Compute Ray Query Trace + Deferred Hit Shading
	// =========================================================================
	if (runRT)
	{
		DispatchRTBatches(commandList, *camera, rtScene, frame, mainView, historyColorValid);

		if (m_RTTranslucentPipeline && rtScene->HasTranslucentInstances() &&
			(m_DebugView == REFLECTION_DEBUG_NONE || m_DebugView == REFLECTION_DEBUG_RAW_LI))
		{
			commandList.BeginDebugMarker("Reflection_RTTranslucent", glm::vec4(0.35f, 0.85f, 1.0f, 1.0f));
			RTTranslucentParamsGPU params;
			const float maxPBRLod = float(KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer()->GetMipmaps() - 1);
			const glm::vec3 sunRad = KRenderGlobal::LightManager.IsInitialized() ? KRenderGlobal::LightManager.GetEffectiveSunRadiance() : glm::vec3(1.0f);
			params.sunLightDirAndMaxPBRLod = glm::vec4(KRenderGlobal::CascadedShadowMap.GetCamera().GetForward(), maxPBRLod);
			params.sunRadianceAndShadowMaxT = glm::vec4(sunRad, std::max(camera->GetFar(), 100.0f));
			const KAABBBox& bound = rtScene->GetTranslucentWorldBound();
			const bool hasFiniteBound = bound.IsDefault();
			params.boundsMinAndHasBounds = glm::vec4(hasFiniteBound ? bound.GetMin() : glm::vec3(0.0f), hasFiniteBound ? 1.0f : 0.0f);
			params.boundsMaxAndIBLFactor = glm::vec4(hasFiniteBound ? bound.GetMax() : glm::vec3(0.0f), 0.1f);
			params.countsAndFlags = glm::uvec4(
				m_Width,
				m_Height,
				(m_RTUnshadowed ? RT_SHADE_FLAG_UNSHADOWED : 0u) |
				(m_ForceMirror ? RT_SHADE_FLAG_FORCE_MIRROR : 0u),
				rtScene->GetInstanceMappingCount());
			params.frame = frame;

			KDynamicConstantBufferUsage usage;
			usage.binding = 20;
			usage.range = sizeof(params);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);
			commandList.Execute(m_RTTranslucentPipeline, rayGroupsX, rayGroupsY, 1u, &usage);
			commandList.EndDebugMarker();
		}

		if (m_CollectDiagnostics)
		{
			CompactParamsGPU params{ m_Width, m_Height, REFLECTION_COMPACT_STATS, 1u, glm::uvec4(m_IntersectionCapacity, m_MaxRTBatches, 0u, 0u) };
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
			static_cast<uint32_t>(KRenderGlobal::CurrentFrameNum),
			static_cast<uint32_t>(std::max(1, std::min(9, m_RayReuseCount))),
			0u,
			static_cast<uint32_t>(m_DebugView));
		const float reuseMaxPBRLod = (KRenderGlobal::CubeMap.GetSpecularIrradiance() && KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer())
			? float(std::max<int32_t>(int32_t(KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer()->GetMipmaps()) - 1, 0))
			: 0.0f;
		params.roughnessParams = glm::vec4(reuseMaxPBRLod, 1.0f, 0.03f, 1.5f);
		params.frame = frame;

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
		const uint64_t curRTOpacityRev = runRT ? rtScene->GetOpacityRevision() : m_HistoryRTOpacityRevision;
		if (KRenderGlobal::LightManager.WasLastFrameLightMotionSignificant())
		{
			m_DynamicLightReactionFrames = std::max(m_DynamicLightReactionFrames, 8u);
		}
		const bool dynamicLightReaction = (m_DynamicLightReactionFrames > 0u);
		if (dynamicLightReaction)
		{
			--m_DynamicLightReactionFrames;
		}

		const bool curTAAActive = KRenderGlobal::Renderer.GetViewFrameState().taaActive;
		const bool historyValid =
			KRenderGlobal::Renderer.GetViewFrameState().historyValid &&
			(m_HistoryCamera == camera) &&
			(m_HistoryMode == effectiveMode) &&
			(m_HistoryForceSSRMiss == m_ForceSSRMiss) &&
			(m_HistoryForceMirror == m_ForceMirror) &&
			(m_HistoryRTShadeQuality == m_RTShadeQuality) &&
			(m_HistoryTAAActive == curTAAActive) &&
			(!runRT || (m_HistoryGPUSceneRevision == curGPUSceneRev &&
				m_HistoryRTMappingRevision == curRTMapRev &&
				m_HistoryRTOpacityRevision == curRTOpacityRev)) &&
			(m_DebugView == REFLECTION_DEBUG_NONE) && !m_HistoryDebug;

		TemporalParamsGPU params;
		params.prevProj = (m_HistoryCamera == camera) ? m_PrevProj : camera->GetProjectiveMatrix();
		params.prevCameraPos = glm::vec4((m_HistoryCamera == camera) ? m_PrevCameraPos : camera->GetPosition(), 0.0f);
		params.sizeAndFlags = glm::uvec4(
			m_FullWidth,
			m_FullHeight,
			historyValid ? 1u : 0u,
			((m_DebugView != REFLECTION_DEBUG_NONE) ? 1u : 0u) | (dynamicLightReaction ? 2u : 0u));

		KDynamicConstantBufferUsage usage;
		usage.binding = 12;
		usage.range = sizeof(params);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);

		commandList.Execute(m_TemporalPipeline, fullGroupsX, fullGroupsY, 1u, &usage);

		m_HistoryCamera = camera;
		m_PrevProj = camera->GetProjectiveMatrix();
		m_PrevCameraPos = camera->GetPosition();
		m_HistoryMode = effectiveMode;
		m_HistoryForceSSRMiss = m_ForceSSRMiss;
		m_HistoryForceMirror = m_ForceMirror;
		m_HistoryRTShadeQuality = m_RTShadeQuality;
		m_HistoryGPUSceneRevision = curGPUSceneRev;
		m_HistoryRTMappingRevision = curRTMapRev;
		m_HistoryRTOpacityRevision = curRTOpacityRev;
		m_HistoryDebug = m_DebugView != REFLECTION_DEBUG_NONE;
		m_HistoryTAAActive = curTAAActive;

		commandList.EndDebugMarker();
	}

	// =========================================================================
	// 8. Shared-Memory 7x7 Outlier Removal Blit (reusing ssr_blit.frag) + 5x5 SVGF A-trous
	// =========================================================================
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
			? m_BlitToComposePipeline
			: m_BlitToBlur0Pipeline;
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

	commandList.EndDebugMarker();

	m_DiagnosticsReadable = m_CollectDiagnostics;

	return true;
}
