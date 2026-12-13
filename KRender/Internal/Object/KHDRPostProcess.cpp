#include "KHDRPostProcess.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Interface/IKLog.h"
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace
{
	struct ReduceParamsGPU
	{
		glm::vec4 lumParams;
		glm::uvec4 sizeParams;
	};
	static_assert(sizeof(ReduceParamsGPU) == 32, "ReduceParamsGPU std140 layout mismatch");

	struct AdaptParamsGPU
	{
		glm::vec4 timingParams;
		glm::vec4 clampParams;
		glm::uvec4 countParams;
	};
	static_assert(sizeof(AdaptParamsGPU) == 48, "AdaptParamsGPU std140 layout mismatch");

	struct ToneMapParamsGPU
	{
		glm::vec4 exposureParams;
		glm::uvec4 modeParams;
		glm::vec4 debugParams;
	};
	static_assert(sizeof(ToneMapParamsGPU) == 48, "ToneMapParamsGPU std140 layout mismatch");

	struct RcasParamsGPU
	{
		glm::vec4 sharpenParams;
	};
	static_assert(sizeof(RcasParamsGPU) == 16, "RcasParamsGPU std140 layout mismatch");

	float SanitizeFinite(float value, float fallback, float lo, float hi)
	{
		if (!std::isfinite(value))
		{
			return fallback;
		}
		return std::max(lo, std::min(hi, value));
	}

	uint32_t CalcGroupCount(uint32_t width, uint32_t height)
	{
		const uint32_t groupX = (width + HDR_GROUP_X - 1) / HDR_GROUP_X;
		const uint32_t groupY = (height + HDR_GROUP_Y - 1) / HDR_GROUP_Y;
		return std::max(groupX * groupY, 1u);
	}
}

void KHDRPostProcess::RetiredResources::UnInit()
{
	SAFE_UNINIT(rcasPipeline);
	SAFE_UNINIT(adaptPipeline);
	SAFE_UNINIT(reducePipeline);
	SAFE_UNINIT(reduceBuffer);
	SAFE_UNINIT(toneMappedTarget);
	fence.reset();
}

KHDRPostProcess::KHDRPostProcess() = default;

KHDRPostProcess::~KHDRPostProcess()
{
	ASSERT_RESULT(!m_Final);
	ASSERT_RESULT(!m_ToneMappedTarget);
	ASSERT_RESULT(!m_ReduceBuffer);
	ASSERT_RESULT(!m_ExposureBuffer);
	ASSERT_RESULT(m_Retired.empty());
}

void KHDRPostProcess::ReleaseRetired(bool all)
{
	for (auto it = m_Retired.begin(); it != m_Retired.end();)
	{
		if (all || !it->fence || it->fence->GetStatus() == IKFence::Status::Signaled)
		{
			it->UnInit();
			it = m_Retired.erase(it);
		}
		else
		{
			++it;
		}
	}
}

void KHDRPostProcess::UpdateStatus()
{
	if (!m_Ready)
	{
		return;
	}
	std::string status = "Ready (ACES/AgX/PBRNeutral";
	if (m_AutoExposureEnable)
	{
		status += (m_ReducePipeline && m_AdaptPipeline && m_ReduceBuffer) ? " + LogAvg AutoExposure" : " + AutoExposure fallback";
	}
	if (m_RcasEnable)
	{
		status += (m_RcasPipeline && m_ToneMappedTarget) ? " + RCAS" : " + RCAS fallback";
	}
	status += ")";
	m_Status = std::move(status);
}

void KHDRPostProcess::InvalidateExposureHistory()
{
	m_PendingExposureReset = true;
}

IKFrameBufferPtr KHDRPostProcess::ResolveFallbackInput() const
{
	if (IKRenderTargetPtr dofFinal = KRenderGlobal::DepthOfField.GetFinal())
	{
		return dofFinal->GetFrameBuffer();
	}
	if (IKRenderTargetPtr sceneColor = KRenderGlobal::GBuffer.GetSceneColor())
	{
		return sceneColor->GetFrameBuffer();
	}
	return nullptr;
}

bool KHDRPostProcess::EnsureExposureBuffer()
{
	if (m_ExposureBuffer)
	{
		return true;
	}
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	device->CreateStorageBuffer(m_ExposureBuffer);
	if (!m_ExposureBuffer)
	{
		return false;
	}
	const glm::vec4 initialData(1.0f, 0.18f, 0.18f, 0.0f);
	if (!m_ExposureBuffer->InitMemory(sizeof(initialData), &initialData) ||
		!m_ExposureBuffer->InitDevice(false, false, true))
	{
		SAFE_UNINIT(m_ExposureBuffer);
		return false;
	}
	m_ExposureBuffer->SetDebugName("HDR_ExposureState");
	return true;
}

bool KHDRPostProcess::CreateToneMapPipeline()
{
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	IKFrameBufferPtr fallbackInput = ResolveFallbackInput();
	IKSamplerPtr nearest = KRenderGlobal::GBuffer.GetClosestSampler();
	if (!fallbackInput || !nearest || !m_Final || !m_ExposureBuffer)
	{
		return false;
	}

	IKComputePipelinePtr nextToneMap;
	device->CreateComputePipeline(nextToneMap);
	if (!nextToneMap)
	{
		return false;
	}
	IKFrameBufferPtr finalFB = m_Final->GetFrameBuffer();
	nextToneMap->BindSampler(0, fallbackInput, nearest, true);
	nextToneMap->BindStorageBuffer(1, m_ExposureBuffer, COMPUTE_RESOURCE_IN, false);
	nextToneMap->BindStorageImage(2, finalFB, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
	nextToneMap->BindDynamicUniformBuffer(3);
	if (!nextToneMap->Init("hdr/tonemap.comp", KShaderCompileEnvironment(), false))
	{
		SAFE_UNINIT(nextToneMap);
		return false;
	}
	nextToneMap->SetDebugName("HDR_ToneMap");

	SAFE_UNINIT(m_ToneMapPipeline);
	m_ToneMapPipeline = std::move(nextToneMap);
	m_BoundToneMapInput = fallbackInput;
	m_BoundToneMapOutput = finalFB;
	return true;
}

bool KHDRPostProcess::CreateExposurePipelines()
{
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	IKFrameBufferPtr fallbackInput = ResolveFallbackInput();
	IKSamplerPtr nearest = KRenderGlobal::GBuffer.GetClosestSampler();
	if (!fallbackInput || !nearest || !m_ReduceBuffer || !m_ExposureBuffer)
	{
		return false;
	}

	IKComputePipelinePtr nextReduce;
	IKComputePipelinePtr nextAdapt;
	device->CreateComputePipeline(nextReduce);
	device->CreateComputePipeline(nextAdapt);
	if (!nextReduce || !nextAdapt)
	{
		SAFE_UNINIT(nextReduce);
		SAFE_UNINIT(nextAdapt);
		return false;
	}

	nextReduce->BindSampler(0, fallbackInput, nearest, true);
	nextReduce->BindStorageBuffer(1, m_ReduceBuffer, COMPUTE_RESOURCE_OUT, true);
	nextReduce->BindDynamicUniformBuffer(2);

	nextAdapt->BindStorageBuffer(0, m_ReduceBuffer, COMPUTE_RESOURCE_IN, true);
	nextAdapt->BindStorageBuffer(1, m_ExposureBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, false);
	nextAdapt->BindDynamicUniformBuffer(2);

	if (!nextReduce->Init("hdr/luminance_reduce.comp", KShaderCompileEnvironment(), false) ||
		!nextAdapt->Init("hdr/exposure_adapt.comp", KShaderCompileEnvironment(), false))
	{
		SAFE_UNINIT(nextReduce);
		SAFE_UNINIT(nextAdapt);
		return false;
	}
	nextReduce->SetDebugName("HDR_LuminanceReduce");
	nextAdapt->SetDebugName("HDR_ExposureAdapt");

	SAFE_UNINIT(m_ReducePipeline);
	SAFE_UNINIT(m_AdaptPipeline);
	m_ReducePipeline = std::move(nextReduce);
	m_AdaptPipeline = std::move(nextAdapt);
	m_BoundReduceInput = fallbackInput;
	return true;
}

bool KHDRPostProcess::CreateRcasPipeline()
{
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	IKSamplerPtr nearest = KRenderGlobal::GBuffer.GetClosestSampler();
	if (!nearest || !m_Final || !m_ToneMappedTarget)
	{
		return false;
	}

	IKComputePipelinePtr nextRcas;
	device->CreateComputePipeline(nextRcas);
	if (!nextRcas)
	{
		return false;
	}
	nextRcas->BindSampler(0, m_ToneMappedTarget->GetFrameBuffer(), nearest, true);
	nextRcas->BindStorageImage(1, m_Final->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
	nextRcas->BindDynamicUniformBuffer(2);
	if (!nextRcas->Init("hdr/rcas.comp", KShaderCompileEnvironment(), false))
	{
		SAFE_UNINIT(nextRcas);
		return false;
	}
	nextRcas->SetDebugName("HDR_RCAS");

	SAFE_UNINIT(m_RcasPipeline);
	m_RcasPipeline = std::move(nextRcas);
	return true;
}

bool KHDRPostProcess::EnsureAutoExposureResources(uint32_t groupCount, bool retireOld)
{
	const uint32_t needed = std::max(groupCount, 1u);
	if (!m_ReduceBuffer || needed > m_ReduceCapacity)
	{
		IKRenderDevice* device = KRenderGlobal::RenderDevice;
		IKStorageBufferPtr nextBuffer;
		device->CreateStorageBuffer(nextBuffer);
		if (!nextBuffer)
		{
			return false;
		}
		// Scratch reduction buffer is fully overwritten by luminance_reduce.comp before read; skip staging upload.
		if (!nextBuffer->InitMemory(static_cast<size_t>(needed) * sizeof(glm::vec2), nullptr) ||
			!nextBuffer->InitDevice(false, false, true))
		{
			SAFE_UNINIT(nextBuffer);
			return false;
		}
		nextBuffer->SetDebugName("HDR_LuminanceReduceBuffer");

		if (m_ReduceBuffer)
		{
			if (retireOld)
			{
				RetiredResources retired;
				retired.fence = m_LastFrameFence;
				retired.reduceBuffer = std::move(m_ReduceBuffer);
				m_Retired.push_back(std::move(retired));
			}
			else
			{
				SAFE_UNINIT(m_ReduceBuffer);
			}
		}
		m_ReduceBuffer = std::move(nextBuffer);
		m_ReduceCapacity = needed;

		if (m_ReducePipeline)
		{
			m_ReducePipeline->BindStorageBuffer(1, m_ReduceBuffer, COMPUTE_RESOURCE_OUT, true);
		}
		if (m_AdaptPipeline)
		{
			m_AdaptPipeline->BindStorageBuffer(0, m_ReduceBuffer, COMPUTE_RESOURCE_IN, true);
		}
	}

	if ((!m_ReducePipeline || !m_AdaptPipeline) && !CreateExposurePipelines())
	{
		return false;
	}
	return true;
}

bool KHDRPostProcess::EnsureRcasResources(bool retireOld)
{
	if (!m_Width || !m_Height)
	{
		return false;
	}

	const bool sizeMismatch = !m_ToneMappedTarget || !m_ToneMappedTarget->GetFrameBuffer() ||
		m_ToneMappedTarget->GetFrameBuffer()->GetWidth() != m_Width ||
		m_ToneMappedTarget->GetFrameBuffer()->GetHeight() != m_Height;
	if (sizeMismatch)
	{
		IKRenderDevice* device = KRenderGlobal::RenderDevice;
		if (!retireOld)
		{
			if (!m_ToneMappedTarget)
			{
				device->CreateRenderTarget(m_ToneMappedTarget);
			}
			if (!m_ToneMappedTarget ||
				!m_ToneMappedTarget->InitFromColor(m_Width, m_Height, 1, 1, PF_R16G16B16A16_FLOAT, true))
			{
				return false;
			}
			m_ToneMappedTarget->GetFrameBuffer()->SetDebugName("HDR_ToneMapped");
		}
		else
		{
			IKRenderTargetPtr nextTarget;
			device->CreateRenderTarget(nextTarget);
			if (!nextTarget ||
				!nextTarget->InitFromColor(m_Width, m_Height, 1, 1, PF_R16G16B16A16_FLOAT, true))
			{
				SAFE_UNINIT(nextTarget);
				return false;
			}
			nextTarget->GetFrameBuffer()->SetDebugName("HDR_ToneMapped");

			if (m_ToneMappedTarget)
			{
				RetiredResources retired;
				retired.fence = m_LastFrameFence;
				retired.toneMappedTarget = std::move(m_ToneMappedTarget);
				m_Retired.push_back(std::move(retired));
			}
			m_ToneMappedTarget = std::move(nextTarget);
			if (m_RcasPipeline)
			{
				IKSamplerPtr nearest = KRenderGlobal::GBuffer.GetClosestSampler();
				m_RcasPipeline->BindSampler(0, m_ToneMappedTarget->GetFrameBuffer(), nearest, true);
			}
		}
		m_ToneMappedNeedsInitialTransition = true;
		if (m_BoundToneMapOutput != (m_Final ? m_Final->GetFrameBuffer() : nullptr))
		{
			m_BoundToneMapOutput.reset();
		}
	}

	if (!m_RcasPipeline && !CreateRcasPipeline())
	{
		return false;
	}
	return true;
}

bool KHDRPostProcess::Init(uint32_t width, uint32_t height)
{
	UnInit();
	return Resize(width, height);
}

bool KHDRPostProcess::UnInit()
{
	ReleaseRetired(true);
	m_LastFrameFence.reset();

	SAFE_UNINIT(m_RcasPipeline);
	SAFE_UNINIT(m_ToneMapPipeline);
	SAFE_UNINIT(m_AdaptPipeline);
	SAFE_UNINIT(m_ReducePipeline);
	SAFE_UNINIT(m_ExposureBuffer);
	SAFE_UNINIT(m_ReduceBuffer);
	SAFE_UNINIT(m_ToneMappedTarget);
	SAFE_UNINIT(m_Final);

	m_BoundToneMapInput.reset();
	m_BoundToneMapOutput.reset();
	m_BoundReduceInput.reset();

	m_Width = 0;
	m_Height = 0;
	m_ReduceCapacity = 0;
	m_Ready = false;
	m_FinalNeedsInitialTransition = true;
	m_ToneMappedNeedsInitialTransition = true;
	m_PendingExposureReset = true;
	m_PrevAutoExposureEnable = false;
	m_LastAutoExposureAttemptFailed = false;
	m_LastRcasAttemptFailed = false;
	m_Status.clear();
	return true;
}

bool KHDRPostProcess::Resize(uint32_t width, uint32_t height)
{
	ReleaseRetired();
	if (!width || !height)
	{
		// Preserve existing ready state across minimize (0x0); matching KDepthOfField/TAA.
		InvalidateExposureHistory();
		return false;
	}
	if (m_Ready && m_ToneMapPipeline && width == m_Width && height == m_Height)
	{
		return true;
	}

	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	KRenderDeviceProperties* props = nullptr;
	device->QueryProperty(&props);
	if (!props || !props->rgba16fStorageImageSupport)
	{
		m_Ready = false;
		m_Status = "RGBA16F storage image unsupported";
		KG_LOGW(LM_RENDER, "KHDRPostProcess unavailable: %s", m_Status.c_str());
		return false;
	}

	// Keep m_Final stable in place so pipelines referencing its IKFrameBuffer (dynamicWrite=true)
	// remain valid across swapchain resizes.
	if (!m_Final)
	{
		device->CreateRenderTarget(m_Final);
	}
	if (!m_Final ||
		!m_Final->InitFromColor(width, height, 1, 1, PF_R16G16B16A16_FLOAT, true))
	{
		m_Ready = false;
		m_Status = "Render target allocation failed";
		KG_LOGW(LM_RENDER, "KHDRPostProcess unavailable: %s", m_Status.c_str());
		return false;
	}
	m_Final->GetFrameBuffer()->SetDebugName("HDR_Final");

	if (!EnsureExposureBuffer())
	{
		m_Ready = false;
		m_Status = "Exposure SSBO allocation failed";
		KG_LOGW(LM_RENDER, "KHDRPostProcess unavailable: %s", m_Status.c_str());
		return false;
	}

	if (!m_ToneMapPipeline && !CreateToneMapPipeline())
	{
		m_Ready = false;
		m_Status = "ToneMap pipeline initialization failed";
		KG_LOGW(LM_RENDER, "KHDRPostProcess unavailable: %s", m_Status.c_str());
		return false;
	}

	m_Width = width;
	m_Height = height;
	m_FinalNeedsInitialTransition = true;
	m_PendingExposureReset = true;
	m_LastAutoExposureAttemptFailed = false;
	m_LastRcasAttemptFailed = false;

	// Optional features allocate lazily or release unused GPU memory at completed-GPU resize boundaries.
	if (m_AutoExposureEnable)
	{
		if (!EnsureAutoExposureResources(CalcGroupCount(width, height), false))
		{
			m_LastAutoExposureAttemptFailed = true;
			KG_LOGW(LM_RENDER, "KHDRPostProcess auto exposure unavailable; falling back to manual exposure");
		}
	}
	else if (m_ReduceBuffer || m_ReducePipeline || m_AdaptPipeline)
	{
		SAFE_UNINIT(m_AdaptPipeline);
		SAFE_UNINIT(m_ReducePipeline);
		SAFE_UNINIT(m_ReduceBuffer);
		m_BoundReduceInput.reset();
		m_ReduceCapacity = 0;
	}

	if (m_RcasEnable)
	{
		if (!EnsureRcasResources(false))
		{
			m_LastRcasAttemptFailed = true;
			KG_LOGW(LM_RENDER, "KHDRPostProcess RCAS unavailable; falling back to direct tonemap");
		}
	}
	else if (m_ToneMappedTarget || m_RcasPipeline)
	{
		SAFE_UNINIT(m_RcasPipeline);
		SAFE_UNINIT(m_ToneMappedTarget);
		m_ToneMappedNeedsInitialTransition = true;
		if (m_BoundToneMapOutput != m_Final->GetFrameBuffer())
		{
			m_BoundToneMapOutput.reset();
		}
	}

	m_Ready = true;
	UpdateStatus();
	return true;
}

bool KHDRPostProcess::ApplySettings()
{
	ReleaseRetired();
	if (!m_Ready || !m_Width || !m_Height)
	{
		return false;
	}

	bool allOk = true;
	if (!m_AutoExposureEnable)
	{
		m_LastAutoExposureAttemptFailed = false;
	}
	else if (!m_LastAutoExposureAttemptFailed)
	{
		if (!EnsureAutoExposureResources(CalcGroupCount(m_Width, m_Height), true))
		{
			m_LastAutoExposureAttemptFailed = true;
			allOk = false;
			KG_LOGW(LM_RENDER, "KHDRPostProcess auto exposure allocation failed; retaining manual exposure");
		}
	}

	if (!m_RcasEnable)
	{
		m_LastRcasAttemptFailed = false;
	}
	else if (!m_LastRcasAttemptFailed)
	{
		if (!EnsureRcasResources(true))
		{
			m_LastRcasAttemptFailed = true;
			allOk = false;
			KG_LOGW(LM_RENDER, "KHDRPostProcess RCAS allocation failed; retaining direct tonemap");
		}
	}

	UpdateStatus();
	return allOk;
}

bool KHDRPostProcess::Reload()
{
	InvalidateExposureHistory();
	m_LastAutoExposureAttemptFailed = false;
	m_LastRcasAttemptFailed = false;

	bool ok = (m_Final != nullptr);
	if (m_ToneMapPipeline)
	{
		ok = m_ToneMapPipeline->Reload(true) && ok;
	}
	else if (m_Width && m_Height && EnsureExposureBuffer())
	{
		ok = CreateToneMapPipeline() && ok;
	}
	else
	{
		ok = false;
	}

	for (IKComputePipelinePtr* pipeline : { &m_ReducePipeline, &m_AdaptPipeline, &m_RcasPipeline })
	{
		if (*pipeline)
		{
			if (!(*pipeline)->Reload(true))
			{
				ok = false;
			}
		}
	}

	m_Ready = ok && (m_ToneMapPipeline != nullptr);
	if (m_Ready)
	{
		ApplySettings();
	}
	else
	{
		m_Status = "Shader reload failed";
	}
	return ok;
}

bool KHDRPostProcess::OnShadersReloaded()
{
	// KPipelineManager::Reload() already reloaded all registered compute pipelines once.
	// Only recover pipelines that failed initial creation and refresh status/lazy flags.
	InvalidateExposureHistory();
	m_LastAutoExposureAttemptFailed = false;
	m_LastRcasAttemptFailed = false;

	if (!m_ToneMapPipeline && m_Final && m_Width && m_Height && EnsureExposureBuffer())
	{
		CreateToneMapPipeline();
	}
	m_Ready = (m_Final != nullptr) && (m_ToneMapPipeline != nullptr);
	if (m_Ready)
	{
		ApplySettings();
	}
	else
	{
		m_Status = "Shader reload failed";
	}
	return m_Ready;
}

bool KHDRPostProcess::Execute(KRHICommandList& commandList,
	IKRenderTargetPtr inputColor,
	const KViewFrameState& viewFrame,
	bool mainView,
	bool debugBypass)
{
	ReleaseRetired();

	if (mainView)
	{
		if (m_AutoExposureEnable && !m_PrevAutoExposureEnable)
		{
			m_PendingExposureReset = true;
		}
		m_PrevAutoExposureEnable = m_AutoExposureEnable;
	}

	// Short-circuit cleanly when disabled or bypassed so KRenderer directly displays the upstream RT.
	if (!m_Enable || debugBypass)
	{
		return false;
	}

	if (!m_Ready || !m_Final || !m_ToneMapPipeline)
	{
		return false;
	}

	IKRenderTargetPtr source = inputColor ? inputColor : KRenderGlobal::DepthOfField.GetFinal();
	if (!source || !source->GetFrameBuffer())
	{
		return false;
	}

	IKFrameBufferPtr inputFB = source->GetFrameBuffer();
	if (inputFB->GetWidth() != m_Width || inputFB->GetHeight() != m_Height)
	{
		return false;
	}

	const uint32_t groupX = (m_Width + HDR_GROUP_X - 1) / HDR_GROUP_X;
	const uint32_t groupY = (m_Height + HDR_GROUP_Y - 1) / HDR_GROUP_Y;
	const PipelineStages readStages = PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER;
	IKSamplerPtr nearest = KRenderGlobal::GBuffer.GetClosestSampler();

	const int clampedOp = std::max<int>(TM_BYPASS, std::min<int>(TM_COUNT - 1, m_ToneMapOperator));
	const int clampedDebug = std::max<int>(DV_FINAL, std::min<int>(DV_COUNT - 1, m_DebugView));

	const float exposureBiasEV = SanitizeFinite(m_ExposureBiasEV, 0.0f, -20.0f, 20.0f);
	const float keyValue = SanitizeFinite(m_KeyValue, 0.18f, 1e-4f, 10.0f);
	const float rawMinLog = SanitizeFinite(m_MinLogLum, -8.0f, -20.0f, 20.0f);
	const float rawMaxLog = SanitizeFinite(m_MaxLogLum, 8.0f, -20.0f, 20.0f);
	const float minLogLum = std::min(rawMinLog, rawMaxLog);
	const float maxLogLum = std::max(rawMinLog, rawMaxLog);
	const float rawMinEV = SanitizeFinite(m_MinEV, -4.0f, -20.0f, 20.0f);
	const float rawMaxEV = SanitizeFinite(m_MaxEV, 4.0f, -20.0f, 20.0f);
	const float minEV = std::min(rawMinEV, rawMaxEV);
	const float maxEV = std::max(rawMinEV, rawMaxEV);
	const float centerWeight = SanitizeFinite(m_CenterWeight, 0.5f, 0.0f, 1.0f);
	const float speedUp = SanitizeFinite(m_SpeedUp, 3.0f, 0.0f, 100.0f);
	const float speedDown = SanitizeFinite(m_SpeedDown, 1.5f, 0.0f, 100.0f);
	const float clampedSharpness = SanitizeFinite(m_RcasSharpness, 0.35f, 0.0f, 1.0f);
	const float splitPosition = SanitizeFinite(m_SplitPosition, 0.5f, 0.0f, 1.0f);

	const bool runAutoExposure = m_AutoExposureEnable && mainView &&
		m_ReducePipeline && m_AdaptPipeline && m_ReduceBuffer && (groupX * groupY <= m_ReduceCapacity);
	const bool runRcas = m_RcasEnable && (clampedSharpness > 0.0f) &&
		(clampedOp != TM_BYPASS) && (clampedDebug == DV_FINAL) &&
		m_ToneMappedTarget && m_RcasPipeline;

	IKFrameBufferPtr toneMapOutputFB = runRcas ? m_ToneMappedTarget->GetFrameBuffer() : m_Final->GetFrameBuffer();
	const bool rebindToneMapInput = (m_BoundToneMapInput != inputFB);
	const bool rebindToneMapOutput = (m_BoundToneMapOutput != toneMapOutputFB);
	const bool rebindReduceInput = runAutoExposure && (m_BoundReduceInput != inputFB);
	if (rebindToneMapInput || rebindToneMapOutput || rebindReduceInput)
	{
		if (rebindToneMapInput) m_BoundToneMapInput = inputFB;
		if (rebindToneMapOutput) m_BoundToneMapOutput = toneMapOutputFB;
		if (rebindReduceInput) m_BoundReduceInput = inputFB;

		commandList.AddLowLevelRenderJob([reduce = rebindReduceInput ? m_ReducePipeline : IKComputePipelinePtr(),
			toneMap = (rebindToneMapInput || rebindToneMapOutput) ? m_ToneMapPipeline : IKComputePipelinePtr(),
			rebindToneMapInput,
			rebindToneMapOutput,
			inputFB,
			toneMapOutputFB,
			nearest](IKCommandBufferPtr)
		{
			if (reduce) reduce->BindSampler(0, inputFB, nearest, true);
			if (toneMap)
			{
				if (rebindToneMapInput) toneMap->BindSampler(0, inputFB, nearest, true);
				if (rebindToneMapOutput) toneMap->BindStorageImage(2, toneMapOutputFB, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
			}
		});
	}

	commandList.BeginDebugMarker("HDR_PostProcess", glm::vec4(1.0f, 0.75f, 0.25f, 1.0f));

	if (m_FinalNeedsInitialTransition)
	{
		commandList.Transition(m_Final->GetFrameBuffer(), PIPELINE_STAGE_TOP_OF_PIPE, readStages,
			IMAGE_LAYOUT_UNDEFINED, IMAGE_LAYOUT_SHADER_READ_ONLY);
		m_FinalNeedsInitialTransition = false;
	}
	if (runRcas && m_ToneMappedNeedsInitialTransition)
	{
		commandList.Transition(m_ToneMappedTarget->GetFrameBuffer(), PIPELINE_STAGE_TOP_OF_PIPE,
			PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_UNDEFINED, IMAGE_LAYOUT_SHADER_READ_ONLY);
		m_ToneMappedNeedsInitialTransition = false;
	}

	if (runAutoExposure)
	{
		const float dt = SanitizeFinite(m_FrameDeltaTime, 1.0f / 60.0f, 0.0f, 0.5f);

		commandList.BeginDebugMarker("HDR_LuminanceReduce", glm::vec4(0.95f, 0.8f, 0.3f, 1.0f));
		ReduceParamsGPU reduceParams = {};
		reduceParams.lumParams = glm::vec4(minLogLum, maxLogLum, centerWeight, 0.0f);
		reduceParams.sizeParams = glm::uvec4(m_Width, m_Height, groupX, groupY);
		KDynamicConstantBufferUsage reduceUsage;
		reduceUsage.binding = 2;
		reduceUsage.range = sizeof(reduceParams);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&reduceParams, reduceUsage);
		commandList.Execute(m_ReducePipeline, groupX, groupY, 1, &reduceUsage);
		commandList.EndDebugMarker();

		commandList.BeginDebugMarker("HDR_ExposureAdapt", glm::vec4(0.95f, 0.65f, 0.2f, 1.0f));
		AdaptParamsGPU adaptParams = {};
		adaptParams.timingParams = glm::vec4(dt, speedUp, speedDown, keyValue);
		adaptParams.clampParams = glm::vec4(minEV, maxEV, minLogLum, maxLogLum);
		const bool resetExposure = m_PendingExposureReset || viewFrame.resetHistory;
		adaptParams.countParams = glm::uvec4(groupX * groupY, resetExposure ? 1u : 0u, 0u, 0u);
		KDynamicConstantBufferUsage adaptUsage;
		adaptUsage.binding = 2;
		adaptUsage.range = sizeof(adaptParams);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&adaptParams, adaptUsage);
		commandList.Execute(m_AdaptPipeline, 1, 1, 1, &adaptUsage);
		commandList.EndDebugMarker();

		m_PendingExposureReset = false;
	}

	const float framePhase = float(viewFrame.frameNumber & 63u);
	ToneMapParamsGPU tmParams = {};
	tmParams.exposureParams = glm::vec4(
		std::exp2(exposureBiasEV),
		runAutoExposure ? 1.0f : 0.0f,
		framePhase,
		splitPosition);
	tmParams.modeParams = glm::uvec4(
		static_cast<uint32_t>(clampedOp),
		m_EncodeSRGB ? 1u : 0u,
		(!runRcas && m_DitherEnable) ? 1u : 0u,
		static_cast<uint32_t>(clampedDebug));
	tmParams.debugParams = glm::vec4(minEV, maxEV, minLogLum, maxLogLum);

	KDynamicConstantBufferUsage tmUsage;
	tmUsage.binding = 3;
	tmUsage.range = sizeof(tmParams);
	KRenderGlobal::DynamicConstantBufferManager.Alloc(&tmParams, tmUsage);

	if (runRcas)
	{
		commandList.Transition(m_ToneMappedTarget->GetFrameBuffer(), PIPELINE_STAGE_COMPUTE_SHADER,
			PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_GENERAL);
		commandList.BeginDebugMarker("HDR_ToneMap", glm::vec4(1.0f, 0.6f, 0.2f, 1.0f));
		commandList.Execute(m_ToneMapPipeline, groupX, groupY, 1, &tmUsage);
		commandList.EndDebugMarker();
		commandList.Transition(m_ToneMappedTarget->GetFrameBuffer(), PIPELINE_STAGE_COMPUTE_SHADER,
			PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_SHADER_READ_ONLY);

		commandList.Transition(m_Final->GetFrameBuffer(), readStages, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_GENERAL);
		commandList.BeginDebugMarker("HDR_RCAS", glm::vec4(0.9f, 0.5f, 0.8f, 1.0f));
		RcasParamsGPU rcasParams = {};
		rcasParams.sharpenParams = glm::vec4(clampedSharpness, m_DitherEnable ? 1.0f : 0.0f, framePhase, 0.0f);
		KDynamicConstantBufferUsage rcasUsage;
		rcasUsage.binding = 2;
		rcasUsage.range = sizeof(rcasParams);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&rcasParams, rcasUsage);
		commandList.Execute(m_RcasPipeline, groupX, groupY, 1, &rcasUsage);
		commandList.EndDebugMarker();
		commandList.Transition(m_Final->GetFrameBuffer(), PIPELINE_STAGE_COMPUTE_SHADER, readStages,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_SHADER_READ_ONLY);
	}
	else
	{
		commandList.Transition(m_Final->GetFrameBuffer(), readStages, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_GENERAL);
		commandList.BeginDebugMarker("HDR_ToneMap", glm::vec4(1.0f, 0.6f, 0.2f, 1.0f));
		commandList.Execute(m_ToneMapPipeline, groupX, groupY, 1, &tmUsage);
		commandList.EndDebugMarker();
		commandList.Transition(m_Final->GetFrameBuffer(), PIPELINE_STAGE_COMPUTE_SHADER, readStages,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_SHADER_READ_ONLY);
	}

	commandList.EndDebugMarker();
	return true;
}
