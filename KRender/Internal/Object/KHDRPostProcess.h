#pragma once
#include "Interface/IKRenderDevice.h"
#include "Internal/Render/KRHICommandList.h"
#include "Internal/Render/KViewFrameState.h"
#include "Product/Shaders/hdr/hdr_config.h"
#include <string>
#include <vector>

class KHDRPostProcess
{
public:
	enum ToneMapOperator : int
	{
		TM_BYPASS = HDR_TONEMAP_BYPASS,
		TM_ACES_FITTED = HDR_TONEMAP_ACES_FITTED,
		TM_AGX = HDR_TONEMAP_AGX,
		TM_PBR_NEUTRAL = HDR_TONEMAP_PBR_NEUTRAL,
		TM_REINHARD = HDR_TONEMAP_REINHARD,
		TM_COUNT
	};

	enum DebugView : int
	{
		DV_FINAL = HDR_DEBUG_FINAL,
		DV_SPLIT_AB = HDR_DEBUG_SPLIT_AB,
		DV_CLIPPED_HEATMAP = HDR_DEBUG_CLIPPED_HEATMAP,
		DV_EXPOSURE_METER = HDR_DEBUG_EXPOSURE_METER,
		DV_COUNT
	};

protected:
	struct RetiredResources
	{
		IKFencePtr fence;
		IKRenderTargetPtr toneMappedTarget;
		IKStorageBufferPtr reduceBuffer;
		IKComputePipelinePtr reducePipeline;
		IKComputePipelinePtr adaptPipeline;
		IKComputePipelinePtr rcasPipeline;
		void UnInit();
	};

	IKRenderTargetPtr m_Final;
	IKRenderTargetPtr m_ToneMappedTarget;
	IKStorageBufferPtr m_ReduceBuffer;
	IKStorageBufferPtr m_ExposureBuffer;

	IKComputePipelinePtr m_ReducePipeline;
	IKComputePipelinePtr m_AdaptPipeline;
	IKComputePipelinePtr m_ToneMapPipeline;
	IKComputePipelinePtr m_RcasPipeline;

	IKFrameBufferPtr m_BoundToneMapInput;
	IKFrameBufferPtr m_BoundToneMapOutput;
	IKFrameBufferPtr m_BoundReduceInput;

	IKFencePtr m_LastFrameFence;
	std::vector<RetiredResources> m_Retired;

	uint32_t m_Width = 0;
	uint32_t m_Height = 0;
	uint32_t m_ReduceCapacity = 0;
	bool m_Ready = false;
	bool m_FinalNeedsInitialTransition = true;
	bool m_ToneMappedNeedsInitialTransition = true;
	bool m_PendingExposureReset = true;
	bool m_PrevAutoExposureEnable = false;
	bool m_LastAutoExposureAttemptFailed = false;
	bool m_LastRcasAttemptFailed = false;

	// Tone mapping & display output parameters
	bool m_Enable = true;
	int m_ToneMapOperator = TM_ACES_FITTED;
	float m_ExposureBiasEV = 0.0f;
	bool m_EncodeSRGB = true;
	bool m_DitherEnable = true;

	// Log-average auto exposure parameters
	bool m_AutoExposureEnable = false;
	float m_KeyValue = 0.18f;
	float m_MinLogLum = -8.0f;
	float m_MaxLogLum = 8.0f;
	float m_MinEV = -4.0f;
	float m_MaxEV = 4.0f;
	float m_CenterWeight = 0.5f;
	float m_SpeedUp = 3.0f;
	float m_SpeedDown = 1.5f;
	float m_FrameDeltaTime = 1.0f / 60.0f;

	// RCAS sharpening parameters
	bool m_RcasEnable = true;
	float m_RcasSharpness = 0.35f;

	// Diagnostics
	int m_DebugView = DV_FINAL;
	float m_SplitPosition = 0.5f;
	std::string m_Status;

	void ReleaseRetired(bool all = false);
	void UpdateStatus();
	IKFrameBufferPtr ResolveFallbackInput() const;
	bool EnsureExposureBuffer();
	bool CreateToneMapPipeline();
	bool CreateExposurePipelines();
	bool CreateRcasPipeline();
	bool EnsureAutoExposureResources(uint32_t groupCount, bool retireOld);
	bool EnsureRcasResources(bool retireOld);

public:
	KHDRPostProcess();
	~KHDRPostProcess();

	bool Init(uint32_t width, uint32_t height);
	bool UnInit();
	bool Resize(uint32_t width, uint32_t height);
	bool ApplySettings();
	bool Reload();
	bool OnShadersReloaded();

	void InvalidateExposureHistory();
	void SetFrameDeltaTime(float dt) { m_FrameDeltaTime = dt; }
	void SetFrameCompletionFence(const IKFencePtr& fence) { m_LastFrameFence = fence; }

	bool Execute(KRHICommandList& commandList,
		IKRenderTargetPtr inputColor,
		const KViewFrameState& viewFrame,
		bool mainView,
		bool debugBypass);

	bool IsReady() const { return m_Ready; }
	const std::string& GetStatus() const { return m_Status; }
	IKRenderTargetPtr GetFinal() const { return m_Final; }
	IKStorageBufferPtr GetExposureBuffer() const { return m_ExposureBuffer; }

	bool& GetEnable() { return m_Enable; }
	int& GetToneMapOperator() { return m_ToneMapOperator; }
	float& GetExposureBiasEV() { return m_ExposureBiasEV; }
	bool& GetEncodeSRGB() { return m_EncodeSRGB; }
	bool& GetDitherEnable() { return m_DitherEnable; }

	bool& GetAutoExposureEnable() { return m_AutoExposureEnable; }
	float& GetKeyValue() { return m_KeyValue; }
	float& GetMinLogLum() { return m_MinLogLum; }
	float& GetMaxLogLum() { return m_MaxLogLum; }
	float& GetMinEV() { return m_MinEV; }
	float& GetMaxEV() { return m_MaxEV; }
	float& GetCenterWeight() { return m_CenterWeight; }
	float& GetSpeedUp() { return m_SpeedUp; }
	float& GetSpeedDown() { return m_SpeedDown; }

	bool& GetRcasEnable() { return m_RcasEnable; }
	float& GetRcasSharpness() { return m_RcasSharpness; }

	int& GetDebugView() { return m_DebugView; }
	float& GetSplitPosition() { return m_SplitPosition; }
};
