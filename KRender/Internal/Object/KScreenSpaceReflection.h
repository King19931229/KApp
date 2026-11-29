#pragma once
#include "KHiZBuffer.h"
#include "Internal/Object/KDebugDrawer.h"

class KCamera;
class KRayTraceScene;
struct KGPUSceneComputeView;

class KScreenSpaceReflection
{
public:
	enum ReflectionMode : int32_t
	{
		REFLECTION_MODE_DISABLED = 0,
		REFLECTION_MODE_SSR = 1,
		REFLECTION_MODE_RTR = 2,
		REFLECTION_MODE_HYBRID = 3
	};

	enum ReflectionDebugView : int32_t
	{
		REFLECTION_DEBUG_NONE = 0,
		REFLECTION_DEBUG_BACKEND = 1,
		REFLECTION_DEBUG_CONFIDENCE = 2,
		REFLECTION_DEBUG_HIT_T = 3,
		REFLECTION_DEBUG_RAY_PDF = 4,
		REFLECTION_DEBUG_RAW_LI = 5,
		REFLECTION_DEBUG_RT_SUN_VIS = 6
	};

	struct Diagnostics
	{
		uint32_t totalRays = 0;
		uint32_t skippedRoughness = 0;
		uint32_t invalidRays = 0;
		uint32_t ssrAccepted = 0;
		uint32_t rtDispatched = 0;
		uint32_t rtSurfaceHits = 0;
		uint32_t rtEnvHits = 0;
		uint32_t unresolvedAfterAll = 0;
	};
	static_assert(sizeof(Diagnostics) == 32, "Diagnostics must match GLSL ReflectionDiagnostics");

protected:
	// Shared intermediate buffers (Stages 7-9)
	IKStorageBufferPtr m_RayBuffer;
	IKStorageBufferPtr m_SampleBuffer;
	IKStorageBufferPtr m_RTIntersectionBuffer;
	IKStorageBufferPtr m_RTListBuffer;
	IKStorageBufferPtr m_IndirectArgsBuffer;
	IKStorageBufferPtr m_DiagnosticsBuffer;

	// Unified Resolve / Temporal / Blit(7x7 Outlier Removal) / Denoise(5x5 SVGF) storage targets
	IKRenderTargetPtr m_ResolvedColorTarget;
	IKRenderTargetPtr m_ResolvedHitInfoTarget;
	IKRenderTargetPtr m_TempFinalColorTarget;
	IKRenderTargetPtr m_TempFinalMomentsTarget;
	IKRenderTargetPtr m_HistoryColorTarget[2];
	IKRenderTargetPtr m_HistoryMomentsTarget[2];
	IKRenderTargetPtr m_HistoryNormalDepthTarget[2];
	IKRenderTargetPtr m_VarianceTarget;
	IKRenderTargetPtr m_BlurTarget[2];
	IKRenderTargetPtr m_ComposeTarget;

	// Compute pipelines
	IKComputePipelinePtr m_RayGenPipeline;
	IKComputePipelinePtr m_SSRTracePipeline;
	IKComputePipelinePtr m_RTCompactPipeline;
	IKComputePipelinePtr m_RTTracePipeline;
	IKComputePipelinePtr m_RTShadePipeline;
	IKComputePipelinePtr m_ReusePipeline;
	IKComputePipelinePtr m_TemporalPipeline[2];
	IKComputePipelinePtr m_BlitToComposePipeline[2];
	IKComputePipelinePtr m_BlitToBlur0Pipeline[2];
	IKComputePipelinePtr m_AtrousPingPongPipeline[2];
	IKComputePipelinePtr m_AtrousComposeFromBlurPipeline[2];

	uint32_t m_FullWidth;
	uint32_t m_FullHeight;
	uint32_t m_Width;
	uint32_t m_Height;
	int32_t m_RayReuseCount;
	int32_t m_AtrousLevel;
	int32_t m_Mode;
	int32_t m_DebugView;
	uint32_t m_CurrentIdx;
	float m_Ratio;
	float m_DepthThickness;
	float m_SSRAcceptThreshold;
	bool m_Enable;
	bool m_ResolveInFullResolution;
	bool m_UseVNDF;
	bool m_EnableJitter;
	bool m_ForceSSRMiss;
	bool m_RTUnshadowed;
	bool m_CollectDiagnostics;
	bool m_FirstFrame;
	bool m_ComposeCleared;
	const KCamera* m_HistoryCamera;
	glm::mat4 m_PrevProj;
	glm::vec3 m_PrevCameraPos;
	int32_t m_HistoryMode;
	bool m_HistoryForceSSRMiss;
	uint64_t m_HistoryGPUSceneRevision;
	uint64_t m_HistoryRTMappingRevision;
	uint64_t m_BoundGPUSceneRevision;
	uint64_t m_BoundRTMappingRevision;
	uint32_t m_BoundRayCount;
	bool m_RTPipelinesInitialized;

	KRTDebugDrawer m_DebugDrawer;

	void InitializeComputePipelines();
	bool CanUseRayQuery(KGPUSceneComputeView& outView, std::shared_ptr<KRayTraceScene>& outRTScene) const;
	bool EnsureRTPipelines(const KGPUSceneComputeView& view, const std::shared_ptr<KRayTraceScene>& rtScene);
	void BindRTResources(const KGPUSceneComputeView& view, const std::shared_ptr<KRayTraceScene>& rtScene);
	void DispatchClearCompose(KRHICommandList& commandList);

public:
	KScreenSpaceReflection();
	~KScreenSpaceReflection();

	bool Init(uint32_t width, uint32_t height, float ratio, bool resolveInFullResolution);
	bool UnInit();

	bool& GetEnable() { return m_Enable; }
	bool& GetDebugDrawEnable() { return m_DebugDrawer.GetEnable(); }
	int32_t& GetAtrousLevel() { return m_AtrousLevel; }
	int32_t& GetRayReuseCount() { return m_RayReuseCount; }
	int32_t& GetReflectionMode() { return m_Mode; }
	int32_t& GetDebugView() { return m_DebugView; }
	bool& GetUseVNDF() { return m_UseVNDF; }
	bool& GetEnableJitter() { return m_EnableJitter; }
	bool& GetForceSSRMiss() { return m_ForceSSRMiss; }
	bool& GetRTUnshadowed() { return m_RTUnshadowed; }
	bool& GetCollectDiagnostics() { return m_CollectDiagnostics; }

	uint32_t GetRayWidth() const { return m_Width; }
	uint32_t GetRayHeight() const { return m_Height; }
	uint32_t GetFullWidth() const { return m_FullWidth; }
	uint32_t GetFullHeight() const { return m_FullHeight; }
	bool ReadDiagnostics(Diagnostics& outDiagnostics) const;
	IKStorageBufferPtr GetRayBuffer() const { return m_RayBuffer; }
	IKStorageBufferPtr GetSampleBuffer() const { return m_SampleBuffer; }
	IKRenderTargetPtr GetResolvedColorTarget() const { return m_ResolvedColorTarget; }
	IKRenderTargetPtr GetResolvedHitInfoTarget() const { return m_ResolvedHitInfoTarget; }

	bool Reload();
	bool Resize(uint32_t width, uint32_t height);

	bool DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList);
	bool Execute(KRHICommandList& commandList);

	IKRenderTargetPtr GetAOTarget() { return m_ComposeTarget; }
};
