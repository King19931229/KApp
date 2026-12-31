#pragma once
#include "KHiZBuffer.h"
#include "Internal/Object/KDebugDrawer.h"
#include "Product/Shaders/reflection/reflection_config.h"
#include <array>

class KCamera;
class KRayTraceScene;
struct IKRenderScene;
struct KGPUSceneComputeView;
struct KShaderCompileEnvironment;

struct KReflectionFrameParams
{
	glm::uvec4 sizeFrameFlags;
	glm::vec4 roughnessParams;
	glm::vec4 rayRange;
};
static_assert(sizeof(KReflectionFrameParams) == 48 && offsetof(KReflectionFrameParams, rayRange) == 32, "Reflection frame ABI mismatch");

class KScreenSpaceReflection
{
public:
	enum ReflectionMode : int32_t
	{
		REFLECTION_MODE_DISABLED = REFLECTION_MODE_ID_DISABLED,
		REFLECTION_MODE_SSR = REFLECTION_MODE_ID_SSR,
		REFLECTION_MODE_RTR = REFLECTION_MODE_ID_RTR,
		REFLECTION_MODE_HYBRID = REFLECTION_MODE_ID_HYBRID
	};

	enum ReflectionDebugView : int32_t
	{
		REFLECTION_DEBUG_NONE = REFLECTION_DEBUG_ID_NONE,
		REFLECTION_DEBUG_BACKEND = REFLECTION_DEBUG_ID_BACKEND,
		REFLECTION_DEBUG_CONFIDENCE = REFLECTION_DEBUG_ID_CONFIDENCE,
		REFLECTION_DEBUG_HIT_T = REFLECTION_DEBUG_ID_HIT_T,
		REFLECTION_DEBUG_RAY_PDF = REFLECTION_DEBUG_ID_RAY_PDF,
		REFLECTION_DEBUG_RAW_LI = REFLECTION_DEBUG_ID_RAW_LI,
		REFLECTION_DEBUG_RT_SUN_VIS = REFLECTION_DEBUG_ID_RT_SUN_VIS
	};

	enum RTShadeQuality : int32_t
	{
		RT_SHADE_QUALITY_1BOUNCE_NO_GI = RT_SHADE_QUALITY_ID_1BOUNCE_NO_GI,
		RT_SHADE_QUALITY_1BOUNCE_GI = RT_SHADE_QUALITY_ID_1BOUNCE_GI,
		RT_SHADE_QUALITY_2BOUNCE_1GI = RT_SHADE_QUALITY_ID_2BOUNCE_1GI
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

	struct PackingDiagnostics
	{
		uint32_t nonFiniteLi = 0;
		uint32_t negativeLi = 0;
		uint32_t saturatedLi = 0;
		uint32_t invalidHitNormals = 0;
	};
	static_assert(sizeof(PackingDiagnostics) == 16, "PackingDiagnostics must match GLSL");

protected:
	// Shared intermediate buffers (Stages 7-9)
	IKStorageBufferPtr m_RayBuffer;
	IKStorageBufferPtr m_SampleBuffer;
	IKStorageBufferPtr m_RTIntersectionBuffer;
	IKStorageBufferPtr m_RTListBuffer;
	IKStorageBufferPtr m_IndirectArgsBuffer;
	IKStorageBufferPtr m_DiagnosticsBuffer;
	IKStorageBufferPtr m_PackingDiagnosticsBuffer;

	// Unified Resolve / Temporal / Blit(7x7 Outlier Removal) / Denoise(5x5 SVGF) storage targets
	IKRenderTargetPtr m_ResolvedColorTarget;
	IKRenderTargetPtr m_ResolvedHitInfoTarget;
	IKRenderTargetPtr m_TempFinalColorTarget;
	IKRenderTargetPtr m_TempFinalMomentsTarget;
	IKRenderTargetPtr m_HistoryColorTarget;
	IKRenderTargetPtr m_HistoryMomentsTarget;
	IKRenderTargetPtr m_HistoryNormalDepthTarget;
	IKRenderTargetPtr m_VarianceTarget;
	IKRenderTargetPtr m_ComposeTarget;

	// Compute pipelines
	IKComputePipelinePtr m_RayGenPipeline;
	IKComputePipelinePtr m_SSRTracePipeline;
	IKComputePipelinePtr m_RTCompactPipeline;
	IKComputePipelinePtr m_SSRDiagnosticsPipeline;
	IKComputePipelinePtr m_ClearComposePipeline;
	IKComputePipelinePtr m_RTTracePipeline;
	IKComputePipelinePtr m_RTShadePipeline;
	IKComputePipelinePtr m_RTTranslucentPipeline;
	IKComputePipelinePtr m_ReusePipeline;
	IKComputePipelinePtr m_TemporalPipeline;
	IKComputePipelinePtr m_BlitToComposePipeline;
	IKComputePipelinePtr m_BlitToBlur0Pipeline;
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
	int32_t m_RTShadeQuality;
	float m_Ratio;
	float m_DepthThickness;
	bool m_Enable;
	bool m_ResolveInFullResolution;
	bool m_UseVNDF;
	bool m_EnableJitter;
	bool m_ForceSSRMiss;
	bool m_ForceMirror;
	bool m_RTUnshadowed;
	bool m_CollectDiagnostics;
	bool m_ComposeCleared;
	const KCamera* m_HistoryCamera;
	glm::mat4 m_PrevProj;
	glm::vec3 m_PrevCameraPos;
	int32_t m_HistoryMode;
	bool m_HistoryForceSSRMiss;
	bool m_HistoryForceMirror;
	int32_t m_HistoryRTShadeQuality;
	uint64_t m_HistoryGPUSceneRevision;
	uint64_t m_HistoryRTMappingRevision;
	uint64_t m_HistoryRTOpacityRevision;
	uint64_t m_BoundGPUSceneRevision;
	uint64_t m_BoundRTMappingRevision;
	uint64_t m_BoundRTOpacityRevision;
	uint32_t m_BoundRayCount;
	uint32_t m_IntersectionCapacity;
	uint32_t m_MaxRTBatches;
	bool m_RTPipelinesInitialized;
	bool m_RTInitializationFailed;
	bool m_RTTranslucentInitializationFailed = false;
	int32_t m_LastRequestedMode;
	size_t m_FailedRTTextureCount;
	size_t m_FailedRTOpacityTextureCount;
	bool m_FailedRTWithWorldGI = false;
	PixelFormat m_ResolvedHitInfoFormat;

	struct RetiredResources
	{
		uint64_t lastUseFrame = 0;
		std::vector<IKComputePipelinePtr> pipelines;
		std::vector<IKRenderTargetPtr> targets;
		std::vector<IKStorageBufferPtr> buffers;
		void UnInit();
	};
	uint64_t m_LastUseFrame = 0;
	std::vector<RetiredResources> m_RetiredResources;
	uint32_t m_RTUnavailableFrames;
	size_t m_BoundRTTextureCount;
	size_t m_BoundRTOpacityTextureCount;
	bool m_WriteVariance;
	bool m_DiagnosticsReadable;
	bool m_HistoryDebug;
	bool m_HistoryTAAActive;
	uint32_t m_DynamicLightReactionFrames;
	struct SurfaceColorHistory
	{
		IKFrameBufferPtr image;
		const IKRenderScene* scene = nullptr;
		const KCamera* camera = nullptr;
		glm::vec3 cameraPosition = glm::vec3(0.0f);
		glm::vec3 cameraForward = glm::vec3(0.0f);
	} m_SurfaceColorHistory;
	IKFrameBufferPtr m_BoundHistoryColor;
	IKFrameBufferPtr m_BoundDiffuseGI;
	std::array<IKFrameBufferPtr, WORLD_GI_FACE_COUNT> m_BoundWorldDiffuseGI;
	KRTDebugDrawer m_DebugDrawer;

	IKRenderTargetPtr GetBlurTarget(uint32_t index) const { return index == 0 ? m_ResolvedColorTarget : m_TempFinalMomentsTarget; }
	bool InitializeComputePipelines(bool runSSR);
	bool PrepareResources(bool active, bool runSSR, bool runRT, bool writeVariance, bool retainRT);
	RetiredResources& Retirement();
	void Retire(IKComputePipelinePtr& pipeline);
	void Retire(IKRenderTargetPtr& target);
	void Retire(IKStorageBufferPtr& buffer);
	void RetireRTResources(bool buffers);
	void RetireWorkingResources();
	KShaderCompileEnvironment CreateHitInfoEnvironment() const;
	bool CanUseRayQuery(KGPUSceneComputeView& outView, std::shared_ptr<KRayTraceScene>& outRTScene, bool& supported) const;
	bool EnsureRTPipelines(const KGPUSceneComputeView& view, const std::shared_ptr<KRayTraceScene>& rtScene);
	void BindRTResources(const KGPUSceneComputeView& view, const std::shared_ptr<KRayTraceScene>& rtScene);
	void DispatchRTBatches(KRHICommandList& commandList, const KCamera& camera, const std::shared_ptr<KRayTraceScene>& rtScene, const KReflectionFrameParams& frame, bool mainView, bool historyColorValid);
	void DispatchClearCompose(KRHICommandList& commandList);

public:
	KScreenSpaceReflection();
	~KScreenSpaceReflection();

	void DestroyReadyRetiredResources(uint64_t completedFrame);
	bool Init(uint32_t width, uint32_t height, float ratio, bool resolveInFullResolution);
	bool UnInit();

	bool& GetEnable() { return m_Enable; }
	bool& GetDebugDrawEnable() { return m_DebugDrawer.GetEnable(); }
	int32_t& GetAtrousLevel() { return m_AtrousLevel; }
	int32_t& GetRayReuseCount() { return m_RayReuseCount; }
	int32_t& GetReflectionMode() { return m_Mode; }
	int32_t& GetDebugView() { return m_DebugView; }
	int32_t& GetRTShadeQuality() { return m_RTShadeQuality; }
	bool& GetUseVNDF() { return m_UseVNDF; }
	bool& GetEnableJitter() { return m_EnableJitter; }
	bool& GetForceSSRMiss() { return m_ForceSSRMiss; }
	bool& GetForceMirror() { return m_ForceMirror; }
	bool& GetRTUnshadowed() { return m_RTUnshadowed; }
	bool& GetCollectDiagnostics() { return m_CollectDiagnostics; }

	uint32_t GetRayWidth() const { return m_Width; }
	uint32_t GetRayHeight() const { return m_Height; }
	uint32_t GetFullWidth() const { return m_FullWidth; }
	uint32_t GetFullHeight() const { return m_FullHeight; }
	bool ReadDiagnostics(Diagnostics& outDiagnostics) const;
	bool ReadPackingDiagnostics(PackingDiagnostics& outDiagnostics) const;
	IKStorageBufferPtr GetRayBuffer() const { return m_RayBuffer; }
	IKStorageBufferPtr GetSampleBuffer() const { return m_SampleBuffer; }
	IKRenderTargetPtr GetResolvedColorTarget() const { return m_ResolvedColorTarget; }
	IKRenderTargetPtr GetResolvedHitInfoTarget() const { return m_ResolvedHitInfoTarget; }

	bool Reload();
	void OnShadersReloaded();
	void ReleaseUnusedSceneResources();
	bool Resize(uint32_t width, uint32_t height);

	bool DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList);
	bool Execute(KRHICommandList& commandList, bool mainView, bool cameraOutdate);
	void RecordSurfaceColorHistory(const IKRenderScene* scene, const KCamera& camera);
	bool UsesPrimaryGI() const;

	IKRenderTargetPtr GetAOTarget() { return m_ComposeTarget; }
};
