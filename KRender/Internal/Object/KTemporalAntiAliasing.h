#pragma once
#include "Interface/IKRenderDevice.h"
#include "Internal/Render/KRHICommandList.h"
#include "Internal/Render/KViewFrameState.h"
#include "Internal/Object/KDebugDrawer.h"
#include <string>

// Single graphics-queue temporal resolve. Only the main view owns these histories.
class KTemporalAntiAliasing
{
	struct Resources
	{
		IKRenderTargetPtr color[2], depth[2], overlayDepth;
		IKRenderTargetPtr diagnostics;
		KRTDebugDrawer debugDrawer;
		IKComputePipelinePtr resolve[2];
		IKRenderPassPtr overlayPass;
		IKPipelinePtr overlayPipeline[2];
		KShaderRef quadVS, depthFS;
		void UnInit();
	} m_Resources;
	struct Retired
	{
		Resources resources;
		uint64_t lastUseFrame = 0;
	};
	std::vector<Retired> m_Retired;
	uint64_t m_LastUseFrame = 0;
	uint32_t m_Width = 0, m_Height = 0;
	uint32_t m_ReadIndex = 0, m_OutputIndex = 0;
	uint64_t m_Generation = 1;
	bool m_Enable = true, m_Ready = false, m_HistoryValid = false, m_Pending = false;
	bool m_NeedsInitialTransition = true;
	bool m_DiagnosticsNeedInitialTransition = true;
	bool m_FullDiagnostics = false;
	float m_VarianceGamma = 1.25f, m_MinCurrentWeight = 0.0625f;
	float m_FrameDeltaTime = 1.0f / 60.0f;
	int m_DebugView = 0;
	std::string m_Status;
	bool CreateResolvePipelines(IKComputePipelinePtr (&pipelines)[2], const Resources& histories, IKRenderTargetPtr diagnostics);
public:
	void DestroyReadyRetiredResources(uint64_t completedFrame);
	bool Init(uint32_t width, uint32_t height);
	bool UnInit();
	bool Resize(uint32_t width, uint32_t height);
	bool Reload();
	bool ApplySettings();
	void InvalidateHistory();
	bool Execute(KRHICommandList& commandList, const KViewFrameState& frame);
	void CommitSubmittedFrame();
	void ResolveOverlayDepth(KRHICommandList& commandList);
	void DrawDiagnostics(IKRenderPassPtr pass, KRHICommandList& commandList);
	void SetFrameDeltaTime(float dt) { m_FrameDeltaTime = dt; }

	bool& GetEnable() { return m_Enable; }
	float& GetVarianceGamma() { return m_VarianceGamma; }
	float& GetMinCurrentWeight() { return m_MinCurrentWeight; }
	int& GetDebugView() { return m_DebugView; }
	bool IsReady() const { return m_Ready; }
	bool IsHistoryValid() const { return m_HistoryValid; }
	uint64_t GetGeneration() const { return m_Generation; }
	const std::string& GetStatus() const { return m_Status; }
	IKRenderTargetPtr GetFinal() const { return m_Resources.color[m_OutputIndex]; }
	IKRenderTargetPtr GetDepth() const { return m_Resources.depth[m_OutputIndex]; }
	IKRenderTargetPtr GetOverlayDepth() const { return m_Ready ? m_Resources.overlayDepth : nullptr; }
	IKRenderTargetPtr GetDiagnostics() const { return m_Resources.diagnostics; }
};
