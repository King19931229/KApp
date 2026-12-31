#pragma once
#include "Interface/IKRenderDevice.h"
#include "Interface/IKStatistics.h"
#include "Internal/KVertexDefinition.h"
#include "Internal/ECS/Component/KRenderComponent.h"
#include "Internal/Render/KRenderUtil.h"
#include "Internal/Render/KRHICommandList.h"

class KDeferredRenderer
{
public:
	typedef std::vector<RenderPassCallFuncType*> RenderPassCallFuncList;

	enum : uint32_t
	{
		TILED_TILE_SIZE_X = 16u,
		TILED_TILE_SIZE_Y = 8u
	};
protected:
	IKRenderPassPtr			m_RenderPass[DRS_STAGE_COUNT];
	KDrawStatsStageId		m_DrawStatsStages[DRS_STAGE_COUNT] = {};
	RenderPassCallFuncList	m_RenderCallFuncs[DRS_STAGE_COUNT];
	IKRenderPassPtr			m_EmptyAORenderPass;
	IKRenderPassPtr m_ClearTemporalReactivePass;
	IKRenderPassPtr m_StableDebugPass;
	IKRenderPassPtr m_StableForegroundPass;

	IKRenderTargetPtr m_FinalTarget;
	IKRenderTargetPtr m_EmptyGIMask;

	IKPipelinePtr m_LightingPipeline;
	IKPipelinePtr m_LightingHistoryPipeline;
	IKComputePipelinePtr m_TiledLightingPipeline;
	IKComputePipelinePtr m_TiledLightingHistoryPipeline;
	IKRenderPassPtr m_LightingHistoryPass;
	IKPipelinePtr m_DrawSceneColorPipeline;
	IKPipelinePtr m_DrawProcessResultPipeline;
	IKPipelinePtr m_DrawFinalPipeline;
	IKFrameBufferPtr m_BoundProcessResultTarget;
	IKFrameBufferPtr m_BoundGIMask;
	IKFrameBufferPtr m_TiledBoundGIMask;

	KShaderRef m_QuadVS;
	KShaderRef m_DeferredLightingFS;
	KShaderRef m_DeferredLightingHistoryFS;
	KShaderRef m_SceneColorDrawFS;

	uint32_t m_CurrentVirtualFeedbackTargetBinding = 0;
	uint32_t m_Width = 1;
	uint32_t m_Height = 1;
	bool m_UseTiledDeferred = true;

	DeferredRenderDebug m_DebugOption;

	const class KCamera* m_Camera;

	void BuildMaterialSubMeshInstance(DeferredRenderStage renderStage, const std::vector<IKEntity*>& cullRes, std::vector<KMaterialSubMeshInstance>& instances, const KMeshLODView* lodView);

	void PopulateRenderCommand(DeferredRenderStage deferredRenderStage, const std::vector<IKEntity*>& cullRes, KRenderCommandList& renderCommands, const KMeshLODView* lodView);
	void ExecuteRenderPass(KRHICommandList& commandList, DeferredRenderStage deferredRenderStage, const std::vector<IKEntity*>& cullRes, const KMeshLODView* lodView = nullptr, bool gpuScene = false);

	void RecreateRenderPass(uint32_t width, uint32_t heigh);
	void RecreatePipeline();
	IKFrameBufferPtr ResolveActiveGIMask(bool mainView) const;
public:
	KDeferredRenderer();
	~KDeferredRenderer();

	void Init(const KCamera* camera, uint32_t width, uint32_t height);
	void UnInit();
	void Resize(uint32_t width, uint32_t height);
	void BindOverlayDepth(const IKRenderTargetPtr& target);

	void AddCallFunc(DeferredRenderStage stage, RenderPassCallFuncType* func);
	void RemoveCallFunc(DeferredRenderStage stage, RenderPassCallFuncType* func);
	
	void PrePass(KRHICommandList& commandList, const std::vector<IKEntity*>& cullRes);
	void MainBasePass(KRHICommandList& commandList, const std::vector<IKEntity*>& cullRes, const KMeshLODView& lodView, bool gpuScene);
	void PostBasePass(KRHICommandList& commandList);
	void DeferredLighting(KRHICommandList& commandList, bool writeReflectionHistory);
	void ForwardOpaque(KRHICommandList& commandList, const std::vector<IKEntity*>& cullRes);
	void CopyOpaqueColor(KRHICommandList& commandList);
	inline bool HasForwardTransparentCallbacks() const { return !m_RenderCallFuncs[DRS_STAGE_FORWARD_TRANSPRANT].empty(); }
	void ForwardTransprant(KRHICommandList& commandList, const std::vector<IKEntity*>& cullRes, bool hasTransparentEntities = true);
	void SkyPass(KRHICommandList& commandList, bool mainView = true);
	void PostProcessResult(KRHICommandList& commandList, IKRenderTargetPtr processResult = nullptr);
	void DebugObject(KRHICommandList& commandList, const std::vector<IKEntity*>& cullRes, bool stableDepth = false);
	void Foreground(KRHICommandList& commandList, bool stableDepth = false);
	void EmptyAO(KRHICommandList& commandList);

	void DrawFinalResult(IKRenderPassPtr renderPass, KRHICommandList& commandList);

	inline IKPipelinePtr GetFinalDrawPipeline() const { return m_DrawFinalPipeline; }
	inline IKRenderTargetPtr GetFinal() { return m_FinalTarget; }

	inline DeferredRenderDebug GetDebugOption() const { return m_DebugOption; }
	inline void SetDebugOption(DeferredRenderDebug option) { m_DebugOption = option; }
	inline bool GetUseTiledDeferred() const { return m_UseTiledDeferred; }
	inline void SetUseTiledDeferred(bool enable) { m_UseTiledDeferred = enable; }
	inline bool IsTiledDeferredReady() const { return m_TiledLightingPipeline != nullptr && m_TiledLightingHistoryPipeline != nullptr; }
	inline bool WillUseTiledDeferred(bool writeReflectionHistory) const
	{
		const IKComputePipelinePtr& pipe = writeReflectionHistory ? m_TiledLightingHistoryPipeline : m_TiledLightingPipeline;
		return m_UseTiledDeferred && pipe != nullptr && (m_DebugOption == DRD_NONE || m_DebugOption == DRD_LIGHT_HEATMAP);
	}

	void Reload();
};
