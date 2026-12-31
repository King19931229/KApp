#include "KVolumetricCloud.h"

#include "Internal/KConstantGlobal.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/Object/KSkyBox.h"
#include "Internal/Object/KPrefiterCubeMap.h"
#include "Internal/Object/KHiZBuffer.h"
#include "KBase/Interface/IKLog.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
	float ClampFinite(float v, float lo, float hi, float fallback)
	{
		if (!std::isfinite(v)) return fallback;
		return glm::clamp(v, lo, hi);
	}

	glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback)
	{
		const float len2 = glm::dot(v, v);
		if (!std::isfinite(len2) || len2 < 1e-10f) return fallback;
		return v / std::sqrt(len2);
	}

	struct NoiseGenParamsGPU
	{
		glm::vec4 seedAndParams; // x=seed
	};

	struct WeatherGenParamsGPU
	{
		glm::vec4 seedAndPattern; // x=seed, y=patternMode(0..7), z=macroClumping(0..1), w=windAngleRad
		glm::vec4 randomParams;   // x=domainWarpStrength(0..2), y=clusterChaos(0..1), z=0, w=0
	};
}

KVolumetricCloud::KVolumetricCloud()
{
}

KVolumetricCloud::~KVolumetricCloud()
{
	ASSERT_RESULT(!m_Initialized);
}

bool KVolumetricCloud::IsActive() const
{
	return m_Initialized && m_Enable && KRenderGlobal::SkyBox.GetSkyMode() == SKY_MODE_ATMOSPHERE;
}

bool KVolumetricCloud::IsCloudShadowActive() const
{
	return IsActive() && m_CloudShadowEnable && m_CloudShadowStrength > 1e-4f && m_Coverage > 0.002f;
}

KVolumetricCloudShadowGPU KVolumetricCloud::GetShadowGPUParams() const
{
	if (!IsCloudShadowActive() || !m_ShadowUpdatedThisFrame)
	{
		KVolumetricCloudShadowGPU disabled{};
		disabled.shadowOriginAndInvDiam = glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		disabled.shadowRightAndWu = glm::vec4(1.0f, 0.0f, 0.0f, 100000.0f);
		disabled.shadowUpAndCamAlt = glm::vec4(0.0f, 0.0f, 1.0f, 0.1f);
		disabled.shadowLightDirAndStr = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f); // w=0 triggers 0-cost uniform bypass
		disabled.shadowParams = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
		return disabled;
	}
	return m_LastShadowGPU;
}

bool KVolumetricCloud::InitSamplers(IKRenderDevice* device)
{
	device->CreateSampler(m_RepeatSampler);
	device->CreateSampler(m_RepeatSamplerMip);
	device->CreateSampler(m_ClampSampler);
	if (!m_RepeatSampler || !m_RepeatSamplerMip || !m_ClampSampler)
	{
		return false;
	}

	m_RepeatSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_RepeatSampler->SetAddressMode(AM_REPEAT, AM_REPEAT, AM_REPEAT);

	m_RepeatSamplerMip->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_RepeatSamplerMip->SetAddressMode(AM_REPEAT, AM_REPEAT, AM_REPEAT);

	m_ClampSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_ClampSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);

	if (!m_RepeatSampler->Init(0, 0) ||
		!m_RepeatSamplerMip->Init(0, SHAPE_NOISE_MIPS - 1) ||
		!m_ClampSampler->Init(0, 0))
	{
		return false;
	}

	return true;
}

bool KVolumetricCloud::InitNoiseTargets(IKRenderDevice* device)
{
	device->CreateRenderTarget(m_Shape3D);
	device->CreateRenderTarget(m_Detail3D);
	device->CreateRenderTarget(m_Curl2D);
	device->CreateRenderTarget(m_Weather2D);
	device->CreateRenderTarget(m_CloudShadowRaw);
	device->CreateRenderTarget(m_CloudShadowMap);
	if (!m_Shape3D || !m_Detail3D || !m_Curl2D || !m_Weather2D || !m_CloudShadowRaw || !m_CloudShadowMap)
	{
		return false;
	}

	if (!m_Shape3D->InitFromStorage3D(SHAPE_NOISE_SIZE, SHAPE_NOISE_SIZE, SHAPE_NOISE_SIZE, SHAPE_NOISE_MIPS, PF_R8G8B8A8_UNORM) ||
		!m_Detail3D->InitFromStorage3D(DETAIL_NOISE_SIZE, DETAIL_NOISE_SIZE, DETAIL_NOISE_SIZE, 1, PF_R8G8B8A8_UNORM) ||
		!m_Curl2D->InitFromStorage(CURL_NOISE_SIZE, CURL_NOISE_SIZE, 1, PF_R16G16_FLOAT) ||
		!m_Weather2D->InitFromStorage(WEATHER_MAP_SIZE, WEATHER_MAP_SIZE, 1, PF_R8G8B8A8_UNORM) ||
		!m_CloudShadowRaw->InitFromStorage(SHADOW_MAP_SIZE, SHADOW_MAP_SIZE, 1, PF_R16G16_FLOAT) ||
		!m_CloudShadowMap->InitFromStorage(SHADOW_MAP_SIZE, SHADOW_MAP_SIZE, 1, PF_R16G16_FLOAT))
	{
		return false;
	}

	if (!m_Shape3D->GetFrameBuffer() || !m_Detail3D->GetFrameBuffer() ||
		!m_Curl2D->GetFrameBuffer() || !m_Weather2D->GetFrameBuffer() ||
		!m_CloudShadowRaw->GetFrameBuffer() || !m_CloudShadowMap->GetFrameBuffer())
	{
		return false;
	}

	m_Shape3D->GetFrameBuffer()->SetDebugName("VolCloud_Shape3D");
	m_Detail3D->GetFrameBuffer()->SetDebugName("VolCloud_Detail3D");
	m_Curl2D->GetFrameBuffer()->SetDebugName("VolCloud_Curl2D");
	m_Weather2D->GetFrameBuffer()->SetDebugName("VolCloud_Weather2D");
	m_CloudShadowRaw->GetFrameBuffer()->SetDebugName("VolCloud_ShadowRaw");
	m_CloudShadowMap->GetFrameBuffer()->SetDebugName("VolCloud_ShadowMap");
	return true;
}

void KVolumetricCloud::ComputeGridDimensions(uint32_t fullW, uint32_t fullH, EVolumetricCloudQuality quality,
	uint32_t& outHistW, uint32_t& outHistH, uint32_t& outTraceW, uint32_t& outTraceH) const
{
	const uint32_t safeW = std::max(fullW, 8u);
	const uint32_t safeH = std::max(fullH, 8u);

	// Resolution-capped internal history grid keeps 2K total (with CloudShadowMap) strictly <= 1.2 ms.
	float maxHistW = 1280.0f;
	float maxHistH = 720.0f;
	if (quality == CLOUD_QUALITY_LOW)
	{
		maxHistW = 960.0f;
		maxHistH = 540.0f;
	}
	else if (quality == CLOUD_QUALITY_HIGH)
	{
		maxHistW = 1920.0f;
		maxHistH = 1080.0f;
	}

	const float scaleW = maxHistW / static_cast<float>(safeW);
	const float scaleH = maxHistH / static_cast<float>(safeH);
	const float scale = std::min(0.5f, std::min(scaleW, scaleH));

	uint32_t histW = std::max(4u, static_cast<uint32_t>(std::floor(static_cast<float>(safeW) * scale)));
	uint32_t histH = std::max(4u, static_cast<uint32_t>(std::floor(static_cast<float>(safeH) * scale)));
	histW = std::max(4u, histW & ~1u);
	histH = std::max(4u, histH & ~1u);

	outHistW = histW;
	outHistH = histH;
	outTraceW = std::max(2u, histW / 2u);
	outTraceH = std::max(2u, histH / 2u);
}

void KVolumetricCloud::RetireTarget(IKRenderTargetPtr& target)
{
	if (target)
	{
		m_RetiredTargets.push_back({ KRenderGlobal::CurrentFrameNum, target });
		target = nullptr;
	}
}

void KVolumetricCloud::DestroyReadyRetiredResources(uint64_t completedFrame)
{
	if (m_RetiredTargets.empty()) return;
	auto it = m_RetiredTargets.begin();
	while (it != m_RetiredTargets.end())
	{
		if (completedFrame >= it->retireFrame)
		{
			SAFE_UNINIT(it->target);
			it = m_RetiredTargets.erase(it);
		}
		else
		{
			++it;
		}
	}
}

bool KVolumetricCloud::AllocateScreenTargets(IKRenderDevice* device, uint32_t fullW, uint32_t fullH, EVolumetricCloudQuality quality, bool retireOld)
{
	if (!device) return false;

	const uint32_t nextFullW = std::max(fullW, 1u);
	const uint32_t nextFullH = std::max(fullH, 1u);
	uint32_t nextHistW = 1u, nextHistH = 1u, nextTraceW = 1u, nextTraceH = 1u;
	ComputeGridDimensions(nextFullW, nextFullH, quality, nextHistW, nextHistH, nextTraceW, nextTraceH);

	// Allocate all 6 screen targets into temporaries first so partial failure never leaves null/dangling handles.
	IKRenderTargetPtr nextTraceColor;
	IKRenderTargetPtr nextTraceDepth;
	IKRenderTargetPtr nextHistoryColor[2];
	IKRenderTargetPtr nextHistoryDepth[2];

	auto cleanupTemporaries = [&]()
	{
		SAFE_UNINIT(nextTraceColor);
		SAFE_UNINIT(nextTraceDepth);
		SAFE_UNINIT(nextHistoryColor[0]);
		SAFE_UNINIT(nextHistoryColor[1]);
		SAFE_UNINIT(nextHistoryDepth[0]);
		SAFE_UNINIT(nextHistoryDepth[1]);
	};

	device->CreateRenderTarget(nextTraceColor);
	device->CreateRenderTarget(nextTraceDepth);
	device->CreateRenderTarget(nextHistoryColor[0]);
	device->CreateRenderTarget(nextHistoryColor[1]);
	device->CreateRenderTarget(nextHistoryDepth[0]);
	device->CreateRenderTarget(nextHistoryDepth[1]);

	const bool allocated =
		nextTraceColor && nextTraceDepth &&
		nextHistoryColor[0] && nextHistoryColor[1] &&
		nextHistoryDepth[0] && nextHistoryDepth[1] &&
		nextTraceColor->InitFromStorage(nextTraceW, nextTraceH, 1, PF_R16G16B16A16_FLOAT) &&
		nextTraceDepth->InitFromStorage(nextTraceW, nextTraceH, 1, PF_R16G16B16A16_FLOAT) &&
		nextHistoryColor[0]->InitFromStorage(nextHistW, nextHistH, 1, PF_R16G16B16A16_FLOAT) &&
		nextHistoryColor[1]->InitFromStorage(nextHistW, nextHistH, 1, PF_R16G16B16A16_FLOAT) &&
		nextHistoryDepth[0]->InitFromStorage(nextHistW, nextHistH, 1, PF_R16G16B16A16_FLOAT) &&
		nextHistoryDepth[1]->InitFromStorage(nextHistW, nextHistH, 1, PF_R16G16B16A16_FLOAT) &&
		nextTraceColor->GetFrameBuffer() && nextTraceDepth->GetFrameBuffer() &&
		nextHistoryColor[0]->GetFrameBuffer() && nextHistoryColor[1]->GetFrameBuffer() &&
		nextHistoryDepth[0]->GetFrameBuffer() && nextHistoryDepth[1]->GetFrameBuffer();

	if (!allocated)
	{
		cleanupTemporaries();
		KG_LOGE(LM_RENDER, "KVolumetricCloud::AllocateScreenTargets failed (%ux%u, hist=%ux%u, trace=%ux%u)",
			nextFullW, nextFullH, nextHistW, nextHistH, nextTraceW, nextTraceH);
		return false;
	}

	nextTraceColor->GetFrameBuffer()->SetDebugName("VolCloud_TraceColor");
	nextTraceDepth->GetFrameBuffer()->SetDebugName("VolCloud_TraceDepth");
	nextHistoryColor[0]->GetFrameBuffer()->SetDebugName("VolCloud_HistoryColor0");
	nextHistoryColor[1]->GetFrameBuffer()->SetDebugName("VolCloud_HistoryColor1");
	nextHistoryDepth[0]->GetFrameBuffer()->SetDebugName("VolCloud_HistoryDepth0");
	nextHistoryDepth[1]->GetFrameBuffer()->SetDebugName("VolCloud_HistoryDepth1");

	if (retireOld)
	{
		RetireTarget(m_TraceColor);
		RetireTarget(m_TraceDepth);
		RetireTarget(m_HistoryColor[0]);
		RetireTarget(m_HistoryColor[1]);
		RetireTarget(m_HistoryDepth[0]);
		RetireTarget(m_HistoryDepth[1]);
	}
	else
	{
		SAFE_UNINIT(m_TraceColor);
		SAFE_UNINIT(m_TraceDepth);
		SAFE_UNINIT(m_HistoryColor[0]);
		SAFE_UNINIT(m_HistoryColor[1]);
		SAFE_UNINIT(m_HistoryDepth[0]);
		SAFE_UNINIT(m_HistoryDepth[1]);
	}

	m_TraceColor = nextTraceColor;
	m_TraceDepth = nextTraceDepth;
	m_HistoryColor[0] = nextHistoryColor[0];
	m_HistoryColor[1] = nextHistoryColor[1];
	m_HistoryDepth[0] = nextHistoryDepth[0];
	m_HistoryDepth[1] = nextHistoryDepth[1];

	m_FullWidth = nextFullW;
	m_FullHeight = nextFullH;
	m_HistoryWidth = nextHistW;
	m_HistoryHeight = nextHistH;
	m_TraceWidth = nextTraceW;
	m_TraceHeight = nextTraceH;
	m_ScreenTargetsValid = true;
	m_HistoryValid = false;
	m_HistoryWriteIndex = 0;
	m_SubpixelFrame = 0;
	return true;
}

bool KVolumetricCloud::InitPipelines(IKRenderDevice* device)
{
	IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
	auto& atmo = KRenderGlobal::SkyAtmosphere;
	IKRenderTargetPtr transLUT = atmo.GetTransmittanceLUT();
	IKRenderTargetPtr msLUT = atmo.GetMultiScatterLUT();
	IKRenderTargetPtr skyViewLUT = atmo.GetSkyViewLUT();
	IKSamplerPtr atmoClamp = atmo.GetClampSampler();
	IKSamplerPtr atmoSkyView = atmo.GetSkyViewSampler();

	IKRenderTargetPtr hiZMinRT = KRenderGlobal::HiZBuffer.GetMinBuffer();
	IKRenderTargetPtr hiZMaxRT = KRenderGlobal::HiZBuffer.GetMaxBuffer();
	IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();

	if (!cameraBuffer || !transLUT || !msLUT || !skyViewLUT || !atmoClamp || !atmoSkyView ||
		!hiZMinRT || !hiZMaxRT || !hiZSampler ||
		!hiZMinRT->GetFrameBuffer() || !hiZMaxRT->GetFrameBuffer())
	{
		KG_LOGE(LM_RENDER, "KVolumetricCloud::InitPipelines missing atmosphere or HiZ prerequisites");
		return false;
	}

	m_BoundHiZMin = hiZMinRT->GetFrameBuffer();
	m_BoundHiZMax = hiZMaxRT->GetFrameBuffer();

	// 1. Procedural 3D Shape Noise (128^3 mip 0)
	device->CreateComputePipeline(m_ShapeNoisePipeline);
	if (!m_ShapeNoisePipeline) return false;
	m_ShapeNoisePipeline->BindStorageImage(0, m_Shape3D->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, false);
	m_ShapeNoisePipeline->BindDynamicUniformBuffer(1);
	if (!m_ShapeNoisePipeline->Init("cloud/cloud_noise_shape.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize cloud/cloud_noise_shape.comp");
		return false;
	}

	// 2. 3D Shape Noise Mip 1 (64^3 L2-hot light/shadow march mip)
	device->CreateComputePipeline(m_ShapeNoiseMipPipeline);
	if (!m_ShapeNoiseMipPipeline) return false;
	m_ShapeNoiseMipPipeline->BindStorageImage(0, m_Shape3D->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_IN, 0, false);
	m_ShapeNoiseMipPipeline->BindStorageImage(1, m_Shape3D->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 1, false);
	if (!m_ShapeNoiseMipPipeline->Init("cloud/cloud_noise_shape_mip.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize cloud/cloud_noise_shape_mip.comp");
		return false;
	}

	// 3. Procedural 3D Detail Noise (32^3)
	device->CreateComputePipeline(m_DetailNoisePipeline);
	if (!m_DetailNoisePipeline) return false;
	m_DetailNoisePipeline->BindStorageImage(0, m_Detail3D->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, false);
	m_DetailNoisePipeline->BindDynamicUniformBuffer(1);
	if (!m_DetailNoisePipeline->Init("cloud/cloud_noise_detail.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize cloud/cloud_noise_detail.comp");
		return false;
	}

	// 4. Procedural 2D Curl Noise (128^2)
	device->CreateComputePipeline(m_CurlNoisePipeline);
	if (!m_CurlNoisePipeline) return false;
	m_CurlNoisePipeline->BindStorageImage(0, m_Curl2D->GetFrameBuffer(), PF_R16G16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_CurlNoisePipeline->BindDynamicUniformBuffer(1);
	if (!m_CurlNoisePipeline->Init("cloud/cloud_noise_curl.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize cloud/cloud_noise_curl.comp");
		return false;
	}

	// 5. Procedural 2D Weather + Cirrus Map (512^2)
	device->CreateComputePipeline(m_WeatherMapPipeline);
	if (!m_WeatherMapPipeline) return false;
	m_WeatherMapPipeline->BindStorageImage(0, m_Weather2D->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, false);
	m_WeatherMapPipeline->BindDynamicUniformBuffer(1);
	if (!m_WeatherMapPipeline->Init("cloud/cloud_weather_map.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize cloud/cloud_weather_map.comp");
		return false;
	}

	// 6. Phase 2: 2D Texel-Snapped Cloud Shadow Map Compute (512^2)
	device->CreateComputePipeline(m_ShadowMapPipeline);
	if (!m_ShadowMapPipeline) return false;
	m_ShadowMapPipeline->BindSampler(0, m_Shape3D->GetFrameBuffer(), m_RepeatSamplerMip, false);
	m_ShadowMapPipeline->BindSampler(1, m_Weather2D->GetFrameBuffer(), m_RepeatSampler, false);
	m_ShadowMapPipeline->BindStorageImage(2, m_CloudShadowRaw->GetFrameBuffer(), PF_R16G16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_ShadowMapPipeline->BindDynamicUniformBuffer(3);
	if (!m_ShadowMapPipeline->Init("cloud/cloud_shadow.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize cloud/cloud_shadow.comp");
		return false;
	}

	// 7. Phase 2: 2D Cloud Shadow Soft Penumbra Filter Compute (512^2)
	device->CreateComputePipeline(m_ShadowBlurPipeline);
	if (!m_ShadowBlurPipeline) return false;
	m_ShadowBlurPipeline->BindSampler(0, m_CloudShadowRaw->GetFrameBuffer(), m_ClampSampler, false);
	m_ShadowBlurPipeline->BindStorageImage(1, m_CloudShadowMap->GetFrameBuffer(), PF_R16G16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_ShadowBlurPipeline->BindDynamicUniformBuffer(2);
	if (!m_ShadowBlurPipeline->Init("cloud/cloud_shadow_blur.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize cloud/cloud_shadow_blur.comp");
		return false;
	}

	// 8. Quarter-Res Bayer Volumetric Raymarch Compute
	device->CreateComputePipeline(m_RaymarchPipeline);
	if (!m_RaymarchPipeline) return false;
	m_RaymarchPipeline->BindSampler(0, m_Shape3D->GetFrameBuffer(), m_RepeatSamplerMip, false);
	m_RaymarchPipeline->BindSampler(1, m_Detail3D->GetFrameBuffer(), m_RepeatSampler, false);
	m_RaymarchPipeline->BindSampler(2, m_Curl2D->GetFrameBuffer(), m_RepeatSampler, false);
	m_RaymarchPipeline->BindSampler(3, m_Weather2D->GetFrameBuffer(), m_RepeatSampler, false);
	m_RaymarchPipeline->BindSampler(4, transLUT->GetFrameBuffer(), atmoClamp, false);
	m_RaymarchPipeline->BindSampler(5, skyViewLUT->GetFrameBuffer(), atmoSkyView, false);
	m_RaymarchPipeline->BindSampler(6, m_BoundHiZMax, hiZSampler, true);
	m_RaymarchPipeline->BindStorageImage(7, m_TraceColor->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
	m_RaymarchPipeline->BindStorageImage(8, m_TraceDepth->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
	m_RaymarchPipeline->BindUniformBuffer(9, cameraBuffer);
	m_RaymarchPipeline->BindDynamicUniformBuffer(10);
	if (!m_RaymarchPipeline->Init("cloud/cloud_raymarch.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize cloud/cloud_raymarch.comp");
		return false;
	}

	// 9. Half-Res Temporal Reproject & Reconstruction Compute (Ping-Pong [0] and [1])
	for (uint32_t i = 0; i < 2; ++i)
	{
		const uint32_t readIdx = 1u - i;
		const uint32_t writeIdx = i;
		device->CreateComputePipeline(m_ReprojectPipeline[i]);
		if (!m_ReprojectPipeline[i]) return false;
		m_ReprojectPipeline[i]->BindSampler(0, m_TraceColor->GetFrameBuffer(), m_ClampSampler, true);
		m_ReprojectPipeline[i]->BindSampler(1, m_TraceDepth->GetFrameBuffer(), m_ClampSampler, true);
		m_ReprojectPipeline[i]->BindSampler(2, m_HistoryColor[readIdx]->GetFrameBuffer(), m_ClampSampler, true);
		m_ReprojectPipeline[i]->BindSampler(3, m_HistoryDepth[readIdx]->GetFrameBuffer(), m_ClampSampler, true);
		m_ReprojectPipeline[i]->BindSampler(4, m_BoundHiZMax, hiZSampler, true);
		m_ReprojectPipeline[i]->BindStorageImage(5, m_HistoryColor[writeIdx]->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		m_ReprojectPipeline[i]->BindStorageImage(6, m_HistoryDepth[writeIdx]->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		m_ReprojectPipeline[i]->BindUniformBuffer(7, cameraBuffer);
		m_ReprojectPipeline[i]->BindDynamicUniformBuffer(8);
		if (!m_ReprojectPipeline[i]->Init("cloud/cloud_reproject.comp", KShaderCompileEnvironment()))
		{
			KG_LOGE(LM_RENDER, "Failed to initialize cloud/cloud_reproject.comp");
			return false;
		}
	}

	// 10. EnvCubeMap Cloud Capture Overlay Compute (runs inside KSkyAtmosphere::Update IBL path)
	if (KRenderGlobal::CubeMap.GetEnvCubeMap() && KRenderGlobal::CubeMap.GetEnvCubeMap()->GetFrameBuffer())
	{
		device->CreateComputePipeline(m_CaptureCubePipeline);
		if (!m_CaptureCubePipeline) return false;
		m_CaptureCubePipeline->BindSampler(0, m_Shape3D->GetFrameBuffer(), m_RepeatSamplerMip, false);
		m_CaptureCubePipeline->BindSampler(1, m_Weather2D->GetFrameBuffer(), m_RepeatSampler, false);
		m_CaptureCubePipeline->BindSampler(2, transLUT->GetFrameBuffer(), atmoClamp, false);
		m_CaptureCubePipeline->BindSampler(3, skyViewLUT->GetFrameBuffer(), atmoSkyView, false);
		m_CaptureCubePipeline->BindStorageImage(4, KRenderGlobal::CubeMap.GetEnvCubeMap()->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
		m_CaptureCubePipeline->BindDynamicUniformBuffer(5);
		if (!m_CaptureCubePipeline->Init("cloud/cloud_capture_cube.comp", KShaderCompileEnvironment()))
		{
			KG_LOGE(LM_RENDER, "Failed to initialize cloud/cloud_capture_cube.comp");
			return false;
		}
	}
	else
	{
		KG_LOGW(LM_RENDER, "KVolumetricCloud: EnvCubeMap unavailable at Init; IBL cloud capture disabled");
	}

	// 11. Full-Res Hardware-Blended Composite Graphics Pipelines (inside DRS_STATE_SKY)
	if (!KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "shading/quad.vert", m_QuadVS, false) ||
		!KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "cloud/cloud_composite.frag", m_CompositeFS, false) ||
		!m_QuadVS || !m_CompositeFS)
	{
		KG_LOGE(LM_RENDER, "Failed to acquire KVolumetricCloud composite graphics shaders");
		return false;
	}

	static const VertexFormat kFormats[] = { VF_SCREENQUAD_POS };
	for (uint32_t i = 0; i < 2; ++i)
	{
		device->CreatePipeline(m_CompositePipeline[i]);
		if (!m_CompositePipeline[i]) return false;
		m_CompositePipeline[i]->SetVertexBinding(kFormats, ARRAY_SIZE(kFormats));
		m_CompositePipeline[i]->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		m_CompositePipeline[i]->SetBlendEnable(true);
		m_CompositePipeline[i]->SetColorBlend(BF_ONE, BF_SRC_ALPHA, BO_ADD);
		m_CompositePipeline[i]->SetAlphaBlend(BF_ZERO, BF_ONE, BO_ADD);
		m_CompositePipeline[i]->SetColorWrite(true, true, true, true);
		m_CompositePipeline[i]->SetCullMode(CM_NONE);
		m_CompositePipeline[i]->SetFrontFace(FF_COUNTER_CLOCKWISE);
		m_CompositePipeline[i]->SetPolygonMode(PM_FILL);
		m_CompositePipeline[i]->SetDepthFunc(CF_ALWAYS, false, false);
		m_CompositePipeline[i]->SetShader(ST_VERTEX, *m_QuadVS);
		m_CompositePipeline[i]->SetShader(ST_FRAGMENT, *m_CompositeFS);
		m_CompositePipeline[i]->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_FRAGMENT, cameraBuffer);
		m_CompositePipeline[i]->SetSampler(SHADER_BINDING_TEXTURE0, m_HistoryColor[i]->GetFrameBuffer(), m_ClampSampler, true);
		m_CompositePipeline[i]->SetSampler(SHADER_BINDING_TEXTURE1, m_HistoryDepth[i]->GetFrameBuffer(), m_ClampSampler, true);
		m_CompositePipeline[i]->SetSampler(SHADER_BINDING_TEXTURE2, m_BoundHiZMin, hiZSampler, true);
		m_CompositePipeline[i]->SetSampler(SHADER_BINDING_TEXTURE3, m_BoundHiZMax, hiZSampler, true);
		m_CompositePipeline[i]->SetSampler(SHADER_BINDING_TEXTURE4, m_Weather2D->GetFrameBuffer(), m_RepeatSampler, false);
		m_CompositePipeline[i]->SetSampler(SHADER_BINDING_TEXTURE5, m_CloudShadowMap->GetFrameBuffer(), m_ClampSampler, false);
		m_CompositePipeline[i]->SetDebugName(i == 0 ? "VolCloud_Composite0" : "VolCloud_Composite1");
		if (!m_CompositePipeline[i]->Init())
		{
			KG_LOGE(LM_RENDER, "Failed to initialize VolCloud_Composite pipeline %u", i);
			return false;
		}
	}

	return true;
}

void KVolumetricCloud::RebindScreenTargets()
{
	IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();
	IKRenderTargetPtr hiZMinRT = KRenderGlobal::HiZBuffer.GetMinBuffer();
	IKRenderTargetPtr hiZMaxRT = KRenderGlobal::HiZBuffer.GetMaxBuffer();
	if (hiZMinRT && hiZMinRT->GetFrameBuffer()) m_BoundHiZMin = hiZMinRT->GetFrameBuffer();
	if (hiZMaxRT && hiZMaxRT->GetFrameBuffer()) m_BoundHiZMax = hiZMaxRT->GetFrameBuffer();

	if (m_RaymarchPipeline && m_TraceColor && m_TraceDepth)
	{
		if (m_BoundHiZMax && hiZSampler)
		{
			m_RaymarchPipeline->BindSampler(6, m_BoundHiZMax, hiZSampler, true);
		}
		m_RaymarchPipeline->BindStorageImage(7, m_TraceColor->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		m_RaymarchPipeline->BindStorageImage(8, m_TraceDepth->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
	}

	for (uint32_t i = 0; i < 2; ++i)
	{
		const uint32_t readIdx = 1u - i;
		const uint32_t writeIdx = i;
		if (m_ReprojectPipeline[i] && m_TraceColor && m_TraceDepth &&
			m_HistoryColor[0] && m_HistoryColor[1] && m_HistoryDepth[0] && m_HistoryDepth[1])
		{
			m_ReprojectPipeline[i]->BindSampler(0, m_TraceColor->GetFrameBuffer(), m_ClampSampler, true);
			m_ReprojectPipeline[i]->BindSampler(1, m_TraceDepth->GetFrameBuffer(), m_ClampSampler, true);
			m_ReprojectPipeline[i]->BindSampler(2, m_HistoryColor[readIdx]->GetFrameBuffer(), m_ClampSampler, true);
			m_ReprojectPipeline[i]->BindSampler(3, m_HistoryDepth[readIdx]->GetFrameBuffer(), m_ClampSampler, true);
			if (m_BoundHiZMax && hiZSampler)
			{
				m_ReprojectPipeline[i]->BindSampler(4, m_BoundHiZMax, hiZSampler, true);
			}
			m_ReprojectPipeline[i]->BindStorageImage(5, m_HistoryColor[writeIdx]->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
			m_ReprojectPipeline[i]->BindStorageImage(6, m_HistoryDepth[writeIdx]->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		}

		if (m_CompositePipeline[i] && m_HistoryColor[i] && m_HistoryDepth[i])
		{
			m_CompositePipeline[i]->SetSampler(SHADER_BINDING_TEXTURE0, m_HistoryColor[i]->GetFrameBuffer(), m_ClampSampler, true);
			m_CompositePipeline[i]->SetSampler(SHADER_BINDING_TEXTURE1, m_HistoryDepth[i]->GetFrameBuffer(), m_ClampSampler, true);
			if (m_BoundHiZMin && hiZSampler)
			{
				m_CompositePipeline[i]->SetSampler(SHADER_BINDING_TEXTURE2, m_BoundHiZMin, hiZSampler, true);
			}
			if (m_BoundHiZMax && hiZSampler)
			{
				m_CompositePipeline[i]->SetSampler(SHADER_BINDING_TEXTURE3, m_BoundHiZMax, hiZSampler, true);
			}
		}
	}
}

void KVolumetricCloud::SyncExternalHiZBindings(KRHICommandList& commandList)
{
	IKRenderTargetPtr hiZMinRT = KRenderGlobal::HiZBuffer.GetMinBuffer();
	IKRenderTargetPtr hiZMaxRT = KRenderGlobal::HiZBuffer.GetMaxBuffer();
	IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();
	if (!hiZMinRT || !hiZMaxRT || !hiZSampler) return;

	IKFrameBufferPtr hiZMinFB = hiZMinRT->GetFrameBuffer();
	IKFrameBufferPtr hiZMaxFB = hiZMaxRT->GetFrameBuffer();
	if (!hiZMinFB || !hiZMaxFB) return;

	if (hiZMaxFB != m_BoundHiZMax)
	{
		m_BoundHiZMax = hiZMaxFB;
		if (m_RaymarchPipeline)
		{
			commandList.SetSampler(m_RaymarchPipeline, 6, m_BoundHiZMax, hiZSampler);
		}
		for (uint32_t i = 0; i < 2; ++i)
		{
			if (m_ReprojectPipeline[i])
			{
				commandList.SetSampler(m_ReprojectPipeline[i], 4, m_BoundHiZMax, hiZSampler);
			}
			if (m_CompositePipeline[i])
			{
				commandList.AddLowLevelRenderJob([pipe = m_CompositePipeline[i], fb = m_BoundHiZMax, samp = hiZSampler](IKCommandBufferPtr)
				{
					if (pipe) pipe->SetSampler(SHADER_BINDING_TEXTURE3, fb, samp, true);
				});
			}
		}
	}

	if (hiZMinFB != m_BoundHiZMin)
	{
		m_BoundHiZMin = hiZMinFB;
		for (uint32_t i = 0; i < 2; ++i)
		{
			if (m_CompositePipeline[i])
			{
				commandList.AddLowLevelRenderJob([pipe = m_CompositePipeline[i], fb = m_BoundHiZMin, samp = hiZSampler](IKCommandBufferPtr)
				{
					if (pipe) pipe->SetSampler(SHADER_BINDING_TEXTURE2, fb, samp, true);
				});
			}
		}
	}
}

bool KVolumetricCloud::Init(IKRenderDevice* renderDevice, uint32_t width, uint32_t height)
{
	if (!renderDevice) return false;
	UnInit();

	if (!InitSamplers(renderDevice) ||
		!InitNoiseTargets(renderDevice) ||
		!AllocateScreenTargets(renderDevice, width, height, m_Quality, false) ||
		!InitPipelines(renderDevice))
	{
		UnInit();
		return false;
	}

	ApplyPreset(CLOUD_PRESET_FAIR_WEATHER);
	m_ShapeNoiseDirty = true;
	m_DetailNoiseDirty = true;
	m_CurlNoiseDirty = true;
	m_WeatherDirty = true;
	m_HistoryValid = false;
	m_ScreenResourcesDirty = false;
	m_HasTickTime = false;
	m_LastWindTickFrame = UINT64_MAX;
	m_FrameWindDeltaKm = glm::vec3(0.0f);
	m_ExecutedThisFrame = false;
	m_ShadowUpdatedThisFrame = false;
	m_HasLastFrameUBO = false;
	m_Initialized = true;
	return true;
}

bool KVolumetricCloud::UnInit()
{
	m_Initialized = false;
	m_ScreenTargetsValid = false;
	m_HasTickTime = false;
	m_LastWindTickFrame = UINT64_MAX;
	m_ExecutedThisFrame = false;
	m_ShadowUpdatedThisFrame = false;
	m_HasLastFrameUBO = false;

	SAFE_UNINIT(m_CompositePipeline[0]);
	SAFE_UNINIT(m_CompositePipeline[1]);
	m_QuadVS.Release();
	m_CompositeFS.Release();

	SAFE_UNINIT(m_CaptureCubePipeline);
	SAFE_UNINIT(m_ReprojectPipeline[0]);
	SAFE_UNINIT(m_ReprojectPipeline[1]);
	SAFE_UNINIT(m_RaymarchPipeline);
	SAFE_UNINIT(m_ShadowBlurPipeline);
	SAFE_UNINIT(m_ShadowMapPipeline);
	SAFE_UNINIT(m_WeatherMapPipeline);
	SAFE_UNINIT(m_CurlNoisePipeline);
	SAFE_UNINIT(m_DetailNoisePipeline);
	SAFE_UNINIT(m_ShapeNoiseMipPipeline);
	SAFE_UNINIT(m_ShapeNoisePipeline);

	SAFE_UNINIT(m_TraceColor);
	SAFE_UNINIT(m_TraceDepth);
	SAFE_UNINIT(m_HistoryColor[0]);
	SAFE_UNINIT(m_HistoryColor[1]);
	SAFE_UNINIT(m_HistoryDepth[0]);
	SAFE_UNINIT(m_HistoryDepth[1]);

	DestroyReadyRetiredResources(UINT64_MAX);

	SAFE_UNINIT(m_CloudShadowMap);
	SAFE_UNINIT(m_CloudShadowRaw);
	SAFE_UNINIT(m_Shape3D);
	SAFE_UNINIT(m_Detail3D);
	SAFE_UNINIT(m_Curl2D);
	SAFE_UNINIT(m_Weather2D);

	SAFE_UNINIT(m_RepeatSampler);
	SAFE_UNINIT(m_RepeatSamplerMip);
	SAFE_UNINIT(m_ClampSampler);

	m_BoundHiZMin = nullptr;
	m_BoundHiZMax = nullptr;
	m_ShapeNoiseDirty = true;
	m_DetailNoiseDirty = true;
	m_CurlNoiseDirty = true;
	m_WeatherDirty = true;
	m_HistoryValid = false;
	return true;
}

bool KVolumetricCloud::Reload()
{
	if (!m_Initialized) return false;
	if (m_ShapeNoisePipeline) m_ShapeNoisePipeline->Reload(true);
	if (m_ShapeNoiseMipPipeline) m_ShapeNoiseMipPipeline->Reload(true);
	if (m_DetailNoisePipeline) m_DetailNoisePipeline->Reload(true);
	if (m_CurlNoisePipeline) m_CurlNoisePipeline->Reload(true);
	if (m_WeatherMapPipeline) m_WeatherMapPipeline->Reload(true);
	if (m_ShadowMapPipeline) m_ShadowMapPipeline->Reload(true);
	if (m_ShadowBlurPipeline) m_ShadowBlurPipeline->Reload(true);
	if (m_RaymarchPipeline) m_RaymarchPipeline->Reload(true);
	if (m_ReprojectPipeline[0]) m_ReprojectPipeline[0]->Reload(true);
	if (m_ReprojectPipeline[1]) m_ReprojectPipeline[1]->Reload(true);
	if (m_CaptureCubePipeline) m_CaptureCubePipeline->Reload(true);
	if (m_QuadVS) m_QuadVS->Reload();
	if (m_CompositeFS) m_CompositeFS->Reload();
	if (m_CompositePipeline[0]) m_CompositePipeline[0]->Reload(false);
	if (m_CompositePipeline[1]) m_CompositePipeline[1]->Reload(false);

	m_ShapeNoiseDirty = true;
	m_DetailNoiseDirty = true;
	m_CurlNoiseDirty = true;
	m_WeatherDirty = true;
	InvalidateHistory();
	return true;
}

bool KVolumetricCloud::EnsureScreenResourcesCurrent()
{
	if (!m_Initialized || !KRenderGlobal::RenderDevice) return false;
	if (!m_ScreenResourcesDirty && m_PendingQuality == m_Quality && m_ScreenTargetsValid)
	{
		return true;
	}
	const EVolumetricCloudQuality targetQuality = m_PendingQuality;
	if (AllocateScreenTargets(KRenderGlobal::RenderDevice, m_FullWidth, m_FullHeight, targetQuality, true))
	{
		m_Quality = targetQuality;
		RebindScreenTargets();
		m_ScreenResourcesDirty = false;
		return true;
	}
	m_ScreenResourcesDirty = false;
	return m_ScreenTargetsValid;
}

void KVolumetricCloud::Resize(uint32_t width, uint32_t height)
{
	if (!m_Initialized || !KRenderGlobal::RenderDevice) return;
	const EVolumetricCloudQuality targetQuality = m_PendingQuality;
	// Always retire old targets safely so in-flight GPU frames never reference destroyed Vulkan views.
	if (AllocateScreenTargets(KRenderGlobal::RenderDevice, width, height, targetQuality, true))
	{
		m_Quality = targetQuality;
		RebindScreenTargets();
	}
	m_ScreenResourcesDirty = false;
	m_ExecutedThisFrame = false;
}

void KVolumetricCloud::InvalidateHistory()
{
	m_HistoryValid = false;
	m_HasPrevCamera = false;
	m_SubpixelFrame = 0;
	m_FrameWindDeltaKm = glm::vec3(0.0f);
	m_MidFrameWindDeltaKm = glm::vec2(0.0f);
	m_CirrusFrameWindDeltaKm = glm::vec2(0.0f);
}

void KVolumetricCloud::TickWindClockOncePerFrame()
{
	const uint64_t frameNum = KRenderGlobal::CurrentFrameNum;
	if (m_LastWindTickFrame == frameNum)
	{
		return;
	}
	m_LastWindTickFrame = frameNum;

	float dt = 0.0f;
	if (m_FixedDeltaTimeSec > 0.0f)
	{
		dt = glm::clamp(m_FixedDeltaTimeSec, 0.001f, 0.10f);
	}
	else
	{
		const auto now = std::chrono::steady_clock::now();
		if (m_HasTickTime)
		{
			dt = glm::clamp(std::chrono::duration<float>(now - m_LastTickTime).count(), 0.0f, 0.10f);
		}
		m_LastTickTime = now;
		m_HasTickTime = true;
	}
	m_LastFrameDtSec = (dt > 1e-4f) ? dt : (1.0f / 60.0f);

	m_FrameWindDeltaKm = glm::vec3(0.0f);
	m_MidFrameWindDeltaKm = glm::vec2(0.0f);
	m_CirrusFrameWindDeltaKm = glm::vec2(0.0f);
	m_LastEvolActivity = 0.0f;

	if (m_AnimateWind && dt > 0.0f && m_MotionTimeScale > 0.0f)
	{
		const double scaledDt = static_cast<double>(dt) * static_cast<double>(m_MotionTimeScale);
		m_ElapsedTimeSec += scaledDt;
		m_LastEvolActivity = glm::clamp(
			(std::abs(m_UpdraftSpeedMps) * 0.035f + m_DetailMorphSpeed * 0.25f +
			 m_CurlEvolutionSpeed * 0.20f + m_WeatherEvolutionSpeed * 0.30f) * m_MotionTimeScale,
			0.0f, 1.0f);

		// Base cumulus advection vector
		const double baseRad = static_cast<double>(glm::radians(m_WindAngleDeg));
		const double baseSpeedKmS = static_cast<double>(m_WindSpeedMps) * 0.001;
		const double dx = std::cos(baseRad) * baseSpeedKmS * scaledDt;
		const double dz = std::sin(baseRad) * baseSpeedKmS * scaledDt;

		m_FrameWindDeltaKm = glm::vec3(static_cast<float>(dx), 0.0f, static_cast<float>(dz));
		m_WindOffsetKmX += dx;
		m_WindOffsetKmZ += dz;
		// Keep in float32-accurate double window without snapping (10000 km = years of runtime; zero wrap teleport!)
		m_WindOffsetKm = glm::vec3(static_cast<float>(m_WindOffsetKmX), 0.0f, static_cast<float>(m_WindOffsetKmZ));

		// Ekman-veered mid-layer (~5.5 km) advection — wrapped strictly modulo 1.0 UV period (100% seamless!)
		const double midRad = static_cast<double>(glm::radians(m_WindAngleDeg + m_WindShearAngleDeg * 0.6f));
		const double midSpeedKmS = baseSpeedKmS * static_cast<double>(m_MidLayerWindMul);
		const double midDx = std::cos(midRad) * midSpeedKmS * scaledDt;
		const double midDz = std::sin(midRad) * midSpeedKmS * scaledDt;
		m_MidFrameWindDeltaKm = glm::vec2(static_cast<float>(midDx), static_cast<float>(midDz));
		const double midScaleInv = (1.0 / std::max(static_cast<double>(m_WeatherScaleKm), 1.0)) * 1.05;
		m_MidWindUVX = std::fmod(m_MidWindUVX + midDx * midScaleInv, 1.0);
		m_MidWindUVZ = std::fmod(m_MidWindUVZ + midDz * midScaleInv, 1.0);
		if (m_MidWindUVX < 0.0) m_MidWindUVX += 1.0;
		if (m_MidWindUVZ < 0.0) m_MidWindUVZ += 1.0;

		// Ekman-veered high-altitude cirrus (~9 km) jet-stream advection — wrapped strictly modulo 1.0 UV period!
		const double cirRad = static_cast<double>(glm::radians(m_WindAngleDeg + m_WindShearAngleDeg));
		const double cirSpeedKmS = baseSpeedKmS * static_cast<double>(m_CirrusWindMul);
		const double cirDx = std::cos(cirRad) * cirSpeedKmS * scaledDt;
		const double cirDz = std::sin(cirRad) * cirSpeedKmS * scaledDt;
		m_CirrusFrameWindDeltaKm = glm::vec2(static_cast<float>(cirDx), static_cast<float>(cirDz));
		const double cirScaleInv = 1.0 / std::max(static_cast<double>(m_CirrusScaleKm), 1.0);
		m_CirrusWindUVX = std::fmod(m_CirrusWindUVX + cirDx * cirScaleInv, 1.0);
		m_CirrusWindUVZ = std::fmod(m_CirrusWindUVZ + cirDz * cirScaleInv, 1.0);
		if (m_CirrusWindUVX < 0.0) m_CirrusWindUVX += 1.0;
		if (m_CirrusWindUVZ < 0.0) m_CirrusWindUVZ += 1.0;

		// Internal convective boil, detail morph, curl vortex evolution, and synoptic birth/dissipation wave
		m_UpdraftOffsetKm += static_cast<double>(m_UpdraftSpeedMps) * 0.001 * scaledDt;
		m_DetailMorphOffsetKm += static_cast<double>(m_DetailMorphSpeed) * 0.012 * scaledDt;
		m_CurlEvolutionPhase = std::fmod(m_CurlEvolutionPhase + static_cast<double>(m_CurlEvolutionSpeed) * 0.035 * scaledDt, 1.0);
		if (m_CurlEvolutionPhase < 0.0) m_CurlEvolutionPhase += 1.0;
		constexpr double kTwoPi = 6.28318530717958647692;
		m_WeatherEvolutionPhase = std::fmod(m_WeatherEvolutionPhase + static_cast<double>(m_WeatherEvolutionSpeed) * 0.14 * scaledDt, kTwoPi);
		if (m_WeatherEvolutionPhase < 0.0) m_WeatherEvolutionPhase += kTwoPi;
	}
}

void KVolumetricCloud::RequestIBLSync()
{
	if (m_Initialized && m_SyncCloudsToIBL && KRenderGlobal::SkyBox.GetSkyMode() == SKY_MODE_ATMOSPHERE)
	{
		KRenderGlobal::SkyBox.RequestIBLRefresh(false);
	}
}

glm::vec3 KVolumetricCloud::ResolveActiveLightDir(const KSkyAtmosphereParamsGPU& atmoGPU) const
{
	const glm::vec3 sunDir = SafeNormalize(glm::vec3(atmoGPU.sunDirAndIlluminance), glm::vec3(0.0f, 1.0f, 0.0f));
	const glm::vec3 moonDir = SafeNormalize(glm::vec3(atmoGPU.moonDirAndIntensity), glm::vec3(0.0f, -1.0f, 0.0f));
	const float sunHorizonVis = glm::smoothstep(-0.08f, 0.04f, sunDir.y);
	const bool useMoon = (sunHorizonVis < 0.05f && atmoGPU.moonDirAndIntensity.w > 1e-4f && moonDir.y > 0.02f);
	return useMoon ? moonDir : sunDir;
}

uint64_t KVolumetricCloud::ComputeVisualParamHash() const
{
	auto hashFloat = [](uint64_t& h, float v)
	{
		uint32_t bits = 0;
		std::memcpy(&bits, &v, sizeof(bits));
		h ^= static_cast<uint64_t>(bits) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
	};
	uint64_t h = 1469598103934665603ULL;
	hashFloat(h, m_BottomAltitudeKm);
	hashFloat(h, m_TopAltitudeKm);
	hashFloat(h, m_Coverage);
	hashFloat(h, m_CloudType);
	hashFloat(h, m_DensityScale);
	hashFloat(h, m_ErosionStrength);
	hashFloat(h, m_WeatherScaleKm);
	hashFloat(h, m_ShapeScaleKm);
	hashFloat(h, m_DetailScaleKm);
	hashFloat(h, m_CurlStrength);
	hashFloat(h, m_AnvilFactor);
	hashFloat(h, m_HeightVariation);
	hashFloat(h, m_BillowCrispness);
	hashFloat(h, m_WindShearLean);
	hashFloat(h, m_MidLayerCoverage);
	hashFloat(h, m_MacroClumping);
	hashFloat(h, static_cast<float>(m_WeatherPatternMode));
	hashFloat(h, m_SilverLiningG);
	hashFloat(h, m_BackScatterG);
	hashFloat(h, m_MultiScatterAtten);
	hashFloat(h, m_MultiScatterExt);
	hashFloat(h, m_AmbientIntensity);
	hashFloat(h, m_PowderStrength);
	hashFloat(h, m_GroundBounceScale);
	hashFloat(h, m_WetnessDarkening);
	hashFloat(h, m_CirrusCoverage);
	hashFloat(h, m_CirrusAltitudeKm);
	hashFloat(h, m_CirrusScaleKm);
	hashFloat(h, m_CirrusDensity);
	hashFloat(h, m_WeatherSeed);
	hashFloat(h, m_ShapeNoiseSeed);
	hashFloat(h, m_DetailNoiseSeed);
	hashFloat(h, m_CurlNoiseSeed);
	hashFloat(h, m_DomainWarpStrength);
	hashFloat(h, m_ClusterChaos);
	hashFloat(h, m_WeatherOffsetKm.x);
	hashFloat(h, m_WeatherOffsetKm.y);
	return h;
}

KVolumetricCloudShadowGPU KVolumetricCloud::BuildShadowGPUParams(const KCamera* camera) const
{
	return BuildShadowGPUParams(camera, KRenderGlobal::SkyAtmosphere.BuildGPUParams(camera));
}

KVolumetricCloudShadowGPU KVolumetricCloud::BuildShadowGPUParams(const KCamera* camera, const KSkyAtmosphereParamsGPU& atmoGPU) const
{
	KVolumetricCloudShadowGPU s{};

	const float wu = std::max(atmoGPU.planetRadiiAndAlt.w, 1.0f);
	const float camAltKm = atmoGPU.planetRadiiAndAlt.z;
	const glm::vec3 camWorld = camera ? camera->GetPosition() : glm::vec3(atmoGPU.cameraPosAndFlags);

	// Match active directional light (Sun during day/twilight, Moon at night when enabled)
	const glm::vec3 activeLightDir = ResolveActiveLightDir(atmoGPU);

	// Dual low-elevation protection: clamp projection angle >= ~7 deg + smoothly fade strength at horizon
	const float elevFade = glm::smoothstep(0.03f, 0.14f, activeLightDir.y);
	const glm::vec3 projDir = SafeNormalize(glm::vec3(activeLightDir.x, std::max(activeLightDir.y, 0.12f), activeLightDir.z),
		glm::vec3(0.0f, 1.0f, 0.0f));

	// Orthonormal basis perpendicular to projDir
	const glm::vec3 refUp = (std::abs(projDir.y) < 0.99f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
	const glm::vec3 lightRight = SafeNormalize(glm::cross(refUp, projDir), glm::vec3(1.0f, 0.0f, 0.0f));
	const glm::vec3 lightUp = SafeNormalize(glm::cross(projDir, lightRight), glm::vec3(0.0f, 0.0f, 1.0f));

	const float radiusKm = std::max(m_CloudShadowRadiusKm, 1.0f);
	const float diamKm = 2.0f * radiusKm;
	const float texelKm = diamKm / static_cast<float>(SHADOW_MAP_SIZE);

	// World-space texel snapping eliminates shimmering when camera moves
	const glm::vec3 camPosKm(camWorld.x / wu, camAltKm + std::max(camWorld.y, 0.0f) / wu, camWorld.z / wu);
	const float projR = std::floor(glm::dot(camPosKm, lightRight) / texelKm) * texelKm;
	const float projU = std::floor(glm::dot(camPosKm, lightUp) / texelKm) * texelKm;
	const float projF = glm::dot(camPosKm, projDir);
	const glm::vec3 snappedCenterKm = lightRight * projR + lightUp * projU + projDir * projF;

	float shadowSteps = 12.0f;
	if (m_Quality == CLOUD_QUALITY_LOW) shadowSteps = 8.0f;
	else if (m_Quality == CLOUD_QUALITY_HIGH) shadowSteps = 16.0f;

	const float effectiveStr = IsCloudShadowActive() ? (m_CloudShadowStrength * elevFade) : 0.0f;

	s.shadowOriginAndInvDiam = glm::vec4(snappedCenterKm, 1.0f / diamKm);
	s.shadowRightAndWu = glm::vec4(lightRight, wu);
	s.shadowUpAndCamAlt = glm::vec4(lightUp, camAltKm);
	s.shadowLightDirAndStr = glm::vec4(projDir, effectiveStr);
	s.shadowParams = glm::vec4(m_CloudShadowSoftness, m_CloudShadowContrast, m_CloudShadowMinFloor, shadowSteps);
	return s;
}

KVolumetricCloudFrameGPU KVolumetricCloud::BuildFrameUBO(const KCamera* camera, uint64_t* outParamHash, glm::vec3* outActiveLightDir) const
{
	KVolumetricCloudFrameGPU frame{};
	frame.atmo = KRenderGlobal::SkyAtmosphere.BuildGPUParams(camera);
	frame.shadow = m_ShadowUpdatedThisFrame ? m_LastShadowGPU : BuildShadowGPUParams(camera, frame.atmo);

	const float bottomAlt = std::max(m_BottomAltitudeKm, 0.1f);
	const float topAlt = std::max(m_TopAltitudeKm, bottomAlt + 0.5f);
	const float invThick = 1.0f / (topAlt - bottomAlt);

	// Quality-tier raymarch budgets (Medium targets <= 1.2ms total @ 2K)
	float maxViewSteps = 64.0f;
	float lightSteps = 4.0f;
	float maxRayDistKm = 105.0f;
	float detailFadeKm = 28.0f;
	float curlStrength = m_CurlStrength;
	if (m_Quality == CLOUD_QUALITY_LOW)
	{
		maxViewSteps = 40.0f;
		lightSteps = 3.0f;
		maxRayDistKm = 75.0f;
		detailFadeKm = 16.0f;
		curlStrength = 0.0f;
	}
	else if (m_Quality == CLOUD_QUALITY_HIGH)
	{
		maxViewSteps = 72.0f;
		lightSteps = 5.0f;
		maxRayDistKm = 125.0f;
		detailFadeKm = 38.0f;
	}

	const float ratioW = static_cast<float>(m_FullWidth) / static_cast<float>(std::max(m_HistoryWidth, 1u));
	const float ratioH = static_cast<float>(m_FullHeight) / static_cast<float>(std::max(m_HistoryHeight, 1u));
	const float maxRatio = std::max(ratioW, ratioH);
	const uint32_t maxHiZMip = std::max<uint32_t>(KRenderGlobal::HiZBuffer.GetNumMips(), 1u) - 1u;
	const uint32_t hiZTraceMip = std::min<uint32_t>(std::max<uint32_t>(1u, static_cast<uint32_t>(std::ceil(std::log2(std::max(1.0f, maxRatio))))), maxHiZMip);
	const uint32_t hiZEdgeMip = hiZTraceMip;

	glm::mat4 unjitteredProj = camera ? camera->GetProjectiveMatrix() : glm::mat4(1.0f);
	const float projDet = glm::determinant(unjitteredProj);
	const bool projInvertible = std::isfinite(projDet) && std::abs(projDet) > 1e-12f;
	const glm::mat4 unjitteredProjInv = projInvertible ? glm::inverse(unjitteredProj) : glm::mat4(1.0f);
	if (!projInvertible)
	{
		unjitteredProj = glm::mat4(1.0f);
	}
	const glm::vec3 curCamPos = camera ? camera->GetPosition() : glm::vec3(frame.atmo.cameraPosAndFlags);
	const bool historyUsable = m_HistoryValid && m_HasPrevCamera && projInvertible;
	const glm::mat4 prevProj = historyUsable ? m_PrevUnjitteredProj : unjitteredProj;
	const glm::vec3 prevCam = historyUsable ? m_PrevCameraWorldPos : curCamPos;

	const float midManualUVX = (m_WeatherOffsetKm.x / std::max(m_WeatherScaleKm, 1.0f)) * 1.05f;
	const float midManualUVZ = (m_WeatherOffsetKm.y / std::max(m_WeatherScaleKm, 1.0f)) * 1.05f;
	const float cirManualUVX = m_WeatherOffsetKm.x / std::max(m_CirrusScaleKm, 1.0f);
	const float cirManualUVZ = m_WeatherOffsetKm.y / std::max(m_CirrusScaleKm, 1.0f);

	KVolumetricCloudParamsGPU& c = frame.cloud;
	c.layerParams = glm::vec4(bottomAlt, topAlt, invThick, frame.atmo.planetRadiiAndAlt.x);
	c.shapeParams = glm::vec4(m_Coverage, m_CloudType, m_DensityScale, m_ErosionStrength);
	c.scaleParams = glm::vec4(
		1.0f / std::max(m_WeatherScaleKm, 1.0f),
		1.0f / std::max(m_ShapeScaleKm, 0.25f),
		1.0f / std::max(m_DetailScaleKm, 0.05f),
		curlStrength);
	c.windAndTime = glm::vec4(
		m_WindOffsetKm.x + m_WeatherOffsetKm.x,
		m_WindOffsetKm.y,
		m_WindOffsetKm.z + m_WeatherOffsetKm.y,
		static_cast<float>(std::fmod(m_ElapsedTimeSec, 86400.0)));
	c.windDeltaAndMisc = glm::vec4(m_FrameWindDeltaKm, m_AnvilFactor);
	c.morphParams = glm::vec4(m_HeightVariation, m_BillowCrispness, m_WindShearLean, m_MidLayerCoverage);
	c.motionEvolution = glm::vec4(
		static_cast<float>(m_UpdraftOffsetKm),
		static_cast<float>(m_DetailMorphOffsetKm),
		static_cast<float>(m_CurlEvolutionPhase),
		static_cast<float>(m_WeatherEvolutionPhase));
	c.layerWindOffset = glm::vec4(
		static_cast<float>(m_MidWindUVX) + midManualUVX,
		static_cast<float>(m_MidWindUVZ) + midManualUVZ,
		static_cast<float>(m_CirrusWindUVX) + cirManualUVX,
		static_cast<float>(m_CirrusWindUVZ) + cirManualUVZ);
	c.layerWindDelta = glm::vec4(
		m_MidFrameWindDeltaKm.x, m_MidFrameWindDeltaKm.y,
		m_CirrusFrameWindDeltaKm.x, m_CirrusFrameWindDeltaKm.y);
	c.motionParams = glm::vec4(
		m_WindShearSpeedMul,
		glm::clamp(m_UpdraftSpeedMps / 15.0f, -1.0f, 2.0f),
		m_MotionTimeScale,
		static_cast<float>((m_TotalCloudFrames >> 2u) & 31u));
	c.lightingParams = glm::vec4(m_SilverLiningG, m_BackScatterG, m_MultiScatterAtten, m_MultiScatterExt);
	c.ambientParams = glm::vec4(m_AmbientIntensity, m_PowderStrength, m_GroundBounceScale, m_WetnessDarkening);
	c.cirrusParams = glm::vec4(m_CirrusCoverage, std::max(m_CirrusAltitudeKm, topAlt + 1.0f), 1.0f / std::max(m_CirrusScaleKm, 1.0f), m_CirrusDensity);
	c.marchParams = glm::vec4(maxViewSteps, lightSteps, maxRayDistKm, detailFadeKm);
	c.screenParams = glm::vec4(static_cast<float>(m_HistoryWidth), static_cast<float>(m_HistoryHeight),
		static_cast<float>(m_TraceWidth), static_cast<float>(m_TraceHeight));
	c.fullScreenAndMip = glm::vec4(static_cast<float>(m_FullWidth), static_cast<float>(m_FullHeight),
		static_cast<float>(hiZTraceMip), static_cast<float>(hiZEdgeMip));

	// Detect sun/moon lighting direction or cloud artistic slider changes so static convergence reacts instantaneously.
	const uint64_t paramHash = ComputeVisualParamHash();
	const glm::vec3 curLightDir = ResolveActiveLightDir(frame.atmo);
	if (outParamHash) *outParamHash = paramHash;
	if (outActiveLightDir) *outActiveLightDir = curLightDir;

	const bool lightingOrParamChanged = !m_HasPrevCamera ||
		(paramHash != m_PrevParamHash) ||
		(glm::dot(curLightDir, m_PrevLightDir) < 0.999995f);
	const float evolAndParamActivity = glm::clamp(m_LastEvolActivity + (lightingOrParamChanged ? 1.0f : 0.0f), 0.0f, 1.0f);

	c.temporalParams = glm::vec4(
		static_cast<float>(m_SubpixelFrame & 3u),
		m_TemporalBlend,
		historyUsable ? 1.0f : 0.0f,
		evolAndParamActivity);
	c.debugAndMisc = glm::vec4(
		static_cast<float>(m_DebugView),
		frame.atmo.planetRadiiAndAlt.w,
		frame.atmo.planetRadiiAndAlt.z,
		m_Enable ? 1.0f : 0.0f);
	c.prevCamPosAndDt = glm::vec4(prevCam, m_LastFrameDtSec);
	c.unjitteredProjInv = unjitteredProjInv;
	c.prevUnjitteredProj = prevProj;
	return frame;
}

void KVolumetricCloud::EnsureNoiseGenerated(KRHICommandList& commandList)
{
	if (!m_Initialized) return;
	if (!m_ShapeNoiseDirty && !m_DetailNoiseDirty && !m_CurlNoiseDirty && !m_WeatherDirty) return;

	commandList.BeginDebugMarker("VolumetricCloud_NoiseGen", glm::vec4(0.65f, 0.85f, 1.0f, 1.0f));

	if (m_ShapeNoiseDirty && m_ShapeNoisePipeline && m_Shape3D && m_Shape3D->GetFrameBuffer())
	{
		NoiseGenParamsGPU np{};
		np.seedAndParams = glm::vec4(m_ShapeNoiseSeed, 0.0f, 0.0f, 0.0f);
		KDynamicConstantBufferUsage usage;
		usage.binding = 1;
		usage.range = sizeof(np);
		if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&np, usage))
		{
			IKFrameBufferPtr shapeFB = m_Shape3D->GetFrameBuffer();
			commandList.TransitionMipmap(shapeFB, 0,
				PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
				IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
			const uint32_t g = (SHAPE_NOISE_SIZE + 3u) / 4u;
			commandList.Execute(m_ShapeNoisePipeline, g, g, g, &usage);
			commandList.TransitionMipmap(shapeFB, 0,
				PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
				IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);

			if (m_ShapeNoiseMipPipeline)
			{
				commandList.TransitionMipmap(shapeFB, 1,
					PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
					IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
				const uint32_t gm = ((SHAPE_NOISE_SIZE / 2u) + 3u) / 4u;
				commandList.Execute(m_ShapeNoiseMipPipeline, gm, gm, gm, nullptr);
			}
			commandList.Transition(shapeFB,
				PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
				IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
			m_ShapeNoiseDirty = false;
		}
		else
		{
			KG_LOGW(LM_RENDER, "KVolumetricCloud::EnsureNoiseGenerated failed to allocate Shape3D dynamic UBO");
		}
	}

	if (m_DetailNoiseDirty && m_DetailNoisePipeline && m_Detail3D && m_Detail3D->GetFrameBuffer())
	{
		NoiseGenParamsGPU np{};
		np.seedAndParams = glm::vec4(m_DetailNoiseSeed, 0.0f, 0.0f, 0.0f);
		KDynamicConstantBufferUsage usage;
		usage.binding = 1;
		usage.range = sizeof(np);
		if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&np, usage))
		{
			IKFrameBufferPtr detailFB = m_Detail3D->GetFrameBuffer();
			commandList.Transition(detailFB,
				PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
				IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
			const uint32_t gd = (DETAIL_NOISE_SIZE + 3u) / 4u;
			commandList.Execute(m_DetailNoisePipeline, gd, gd, gd, &usage);
			commandList.Transition(detailFB,
				PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
				IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
			m_DetailNoiseDirty = false;
		}
		else
		{
			KG_LOGW(LM_RENDER, "KVolumetricCloud::EnsureNoiseGenerated failed to allocate Detail3D dynamic UBO");
		}
	}

	if (m_CurlNoiseDirty && m_CurlNoisePipeline && m_Curl2D && m_Curl2D->GetFrameBuffer())
	{
		NoiseGenParamsGPU np{};
		np.seedAndParams = glm::vec4(m_CurlNoiseSeed, 0.0f, 0.0f, 0.0f);
		KDynamicConstantBufferUsage usage;
		usage.binding = 1;
		usage.range = sizeof(np);
		if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&np, usage))
		{
			IKFrameBufferPtr curlFB = m_Curl2D->GetFrameBuffer();
			commandList.Transition(curlFB,
				PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
				IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
			const uint32_t gc = (CURL_NOISE_SIZE + 7u) / 8u;
			commandList.Execute(m_CurlNoisePipeline, gc, gc, 1u, &usage);
			commandList.Transition(curlFB,
				PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
				IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
			m_CurlNoiseDirty = false;
		}
		else
		{
			KG_LOGW(LM_RENDER, "KVolumetricCloud::EnsureNoiseGenerated failed to allocate Curl2D dynamic UBO");
		}
	}

	if (m_WeatherDirty && m_WeatherMapPipeline && m_Weather2D && m_Weather2D->GetFrameBuffer())
	{
		WeatherGenParamsGPU wp{};
		wp.seedAndPattern = glm::vec4(
			m_WeatherSeed,
			static_cast<float>(m_WeatherPatternMode),
			m_MacroClumping,
			0.0f);
		wp.randomParams = glm::vec4(m_DomainWarpStrength, m_ClusterChaos, 0.0f, 0.0f);
		KDynamicConstantBufferUsage usage;
		usage.binding = 1;
		usage.range = sizeof(wp);
		if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&wp, usage))
		{
			IKFrameBufferPtr weatherFB = m_Weather2D->GetFrameBuffer();
			commandList.Transition(weatherFB,
				PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
				IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
			const uint32_t gw = (WEATHER_MAP_SIZE + 7u) / 8u;
			commandList.Execute(m_WeatherMapPipeline, gw, gw, 1u, &usage);
			commandList.Transition(weatherFB,
				PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
				IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
			m_WeatherDirty = false;
		}
		else
		{
			KG_LOGW(LM_RENDER, "KVolumetricCloud::EnsureNoiseGenerated failed to allocate Weather2D dynamic UBO");
		}
	}

	commandList.EndDebugMarker();
}

void KVolumetricCloud::CompositeIntoEnvCubeMap(KRHICommandList& commandList, const KCamera* camera)
{
	if (!IsActive() || !m_SyncCloudsToIBL || !m_CaptureCubePipeline) return;
	if (!KRenderGlobal::CubeMap.GetEnvCubeMap() || !KRenderGlobal::CubeMap.GetEnvCubeMap()->GetFrameBuffer()) return;

	EnsureNoiseGenerated(commandList);

	const KVolumetricCloudFrameGPU frameUBO = BuildFrameUBO(camera);
	KDynamicConstantBufferUsage usage;
	usage.binding = 5;
	usage.range = sizeof(frameUBO);
	if (!KRenderGlobal::DynamicConstantBufferManager.Alloc(&frameUBO, usage))
	{
		return;
	}

	IKFrameBufferPtr envFB = KRenderGlobal::CubeMap.GetEnvCubeMap()->GetFrameBuffer();
	commandList.BeginDebugMarker("VolumetricCloud_EnvCapture", glm::vec4(0.55f, 0.80f, 1.0f, 1.0f));
	commandList.Transition(envFB,
		PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
	const uint32_t groups = (KPrefilerCubeMap::ENV_CUBEMAP_SIZE + 7u) / 8u;
	commandList.Execute(m_CaptureCubePipeline, groups, groups, 6u, &usage);
	commandList.EndDebugMarker();
}

void KVolumetricCloud::UpdateCloudShadowMap(KRHICommandList& commandList, const KCamera* camera)
{
	m_ShadowUpdatedThisFrame = false;

	if (!IsCloudShadowActive() || !camera || !m_ShadowMapPipeline || !m_ShadowBlurPipeline)
	{
		return;
	}

	// Apply any pending quality tier change before shadow & raymarch passes so both agree on the same tier.
	EnsureScreenResourcesCurrent();

	// Advance wind once per frame here so ShadowMap and Raymarch share exact wind offset & delta
	TickWindClockOncePerFrame();
	EnsureNoiseGenerated(commandList);

	m_LastShadowGPU = BuildShadowGPUParams(camera);
	if (m_LastShadowGPU.shadowLightDirAndStr.w <= 1e-4f)
	{
		return;
	}

	m_ShadowUpdatedThisFrame = true;
	const KVolumetricCloudFrameGPU frameUBO = BuildFrameUBO(camera);
	KDynamicConstantBufferUsage baseUsage;
	baseUsage.range = sizeof(frameUBO);
	if (!KRenderGlobal::DynamicConstantBufferManager.Alloc(&frameUBO, baseUsage))
	{
		m_ShadowUpdatedThisFrame = false;
		return;
	}

	IKFrameBufferPtr rawFB = m_CloudShadowRaw->GetFrameBuffer();
	IKFrameBufferPtr finalFB = m_CloudShadowMap->GetFrameBuffer();
	const uint32_t groups = (SHADOW_MAP_SIZE + 7u) / 8u;

	commandList.BeginDebugMarker("VolumetricCloud_ShadowMap", glm::vec4(0.40f, 0.65f, 0.95f, 1.0f));

	// Pass A: 512x512 Texel-Snapped Cloud Optical Transmittance & Mean Height along light ray
	{
		commandList.Transition(rawFB,
			PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);

		KDynamicConstantBufferUsage shadowUsage = baseUsage;
		shadowUsage.binding = 3;
		commandList.Execute(m_ShadowMapPipeline, groups, groups, 1u, &shadowUsage);

		commandList.Transition(rawFB,
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
	}

	// Pass B: Soft Penumbra Filter (Raw -> Final ShadowMap)
	{
		commandList.BeginDebugMarker("VolumetricCloud_ShadowBlur", glm::vec4(0.45f, 0.70f, 0.95f, 1.0f));
		commandList.Transition(finalFB,
			PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);

		KDynamicConstantBufferUsage blurUsage = baseUsage;
		blurUsage.binding = 2;
		commandList.Execute(m_ShadowBlurPipeline, groups, groups, 1u, &blurUsage);

		commandList.Transition(finalFB,
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.EndDebugMarker();
	}

	commandList.EndDebugMarker();
}

void KVolumetricCloud::Execute(KRHICommandList& commandList, const KCamera* camera)
{
	m_ExecutedThisFrame = false;
	m_HasLastFrameUBO = false;

	if (!IsActive() || !camera || !m_RaymarchPipeline || !m_ReprojectPipeline[0] || !m_ReprojectPipeline[1])
	{
		return;
	}

	if (!EnsureScreenResourcesCurrent())
	{
		return;
	}

	SyncExternalHiZBindings(commandList);
	EnsureNoiseGenerated(commandList);
	TickWindClockOncePerFrame();

	uint64_t currentParamHash = 0;
	glm::vec3 currentLightDir(0.0f, 1.0f, 0.0f);
	const KVolumetricCloudFrameGPU frameUBO = BuildFrameUBO(camera, &currentParamHash, &currentLightDir);
	KDynamicConstantBufferUsage baseUsage;
	baseUsage.range = sizeof(frameUBO);
	if (!KRenderGlobal::DynamicConstantBufferManager.Alloc(&frameUBO, baseUsage))
	{
		return;
	}

	m_LastFrameUBOUsage = baseUsage;
	m_HasLastFrameUBO = true;

	const uint32_t writeIdx = m_HistoryWriteIndex;

	commandList.BeginDebugMarker("VolumetricCloud_Update", glm::vec4(0.50f, 0.78f, 1.0f, 1.0f));

	// Pass 1: Quarter-Res Bayer 2x2 Volumetric Raymarch (100% full wave utilization)
	{
		commandList.BeginDebugMarker("VolumetricCloud_Raymarch", glm::vec4(0.45f, 0.72f, 1.0f, 1.0f));
		IKFrameBufferPtr traceColFB = m_TraceColor->GetFrameBuffer();
		IKFrameBufferPtr traceDepFB = m_TraceDepth->GetFrameBuffer();
		commandList.Transition(traceColFB,
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.Transition(traceDepFB,
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);

		KDynamicConstantBufferUsage traceUsage = baseUsage;
		traceUsage.binding = 10;
		commandList.Execute(m_RaymarchPipeline, (m_TraceWidth + 7u) / 8u, (m_TraceHeight + 7u) / 8u, 1u, &traceUsage);

		commandList.Transition(traceColFB,
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.Transition(traceDepFB,
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.EndDebugMarker();
	}

	// Pass 2: Half-Res Wind-Compensated Unjittered Temporal Reprojection & Reconstruction
	{
		commandList.BeginDebugMarker("VolumetricCloud_Reproject", glm::vec4(0.55f, 0.82f, 1.0f, 1.0f));
		IKFrameBufferPtr dstColFB = m_HistoryColor[writeIdx]->GetFrameBuffer();
		IKFrameBufferPtr dstDepFB = m_HistoryDepth[writeIdx]->GetFrameBuffer();
		commandList.Transition(dstColFB,
			PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.Transition(dstDepFB,
			PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);

		KDynamicConstantBufferUsage reprojUsage = baseUsage;
		reprojUsage.binding = 8;
		commandList.Execute(m_ReprojectPipeline[writeIdx], (m_HistoryWidth + 7u) / 8u, (m_HistoryHeight + 7u) / 8u, 1u, &reprojUsage);

		commandList.Transition(dstColFB,
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.Transition(dstDepFB,
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.EndDebugMarker();
	}

	commandList.EndDebugMarker();

	m_ExecutedThisFrame = true;
	m_HistoryValid = true;
	m_PrevUnjitteredProj = camera->GetProjectiveMatrix();
	m_PrevCameraWorldPos = camera->GetPosition();
	m_PrevLightDir = currentLightDir;
	m_PrevParamHash = currentParamHash;
	m_HasPrevCamera = true;
	m_HistoryWriteIndex = 1u - writeIdx;
	m_SubpixelFrame = (m_SubpixelFrame + 1u) & 3u;
	++m_TotalCloudFrames;
}

bool KVolumetricCloud::Composite(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	if (!m_ExecutedThisFrame || !m_HasLastFrameUBO || !m_ScreenTargetsValid || !IsActive() || !renderPass)
	{
		return false;
	}

	const uint32_t activeIdx = 1u - m_HistoryWriteIndex;
	IKPipelinePtr pipe = m_CompositePipeline[activeIdx];
	if (!pipe) return false;

	KDynamicConstantBufferUsage usage = m_LastFrameUBOUsage;
	usage.binding = SHADER_BINDING_OBJECT;

	KRenderCommand command;
	command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
	command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
	command.pipeline = pipe;
	if (!command.pipeline->GetHandle(renderPass, command.pipelineHandle))
	{
		return false;
	}
	command.indexDraw = true;
	command.dynamicConstantUsages.push_back(usage);

	commandList.BeginDebugMarker("VolumetricCloud_Composite", glm::vec4(0.60f, 0.88f, 1.0f, 1.0f));
	commandList.Render(command);
	commandList.EndDebugMarker();
	return true;
}

namespace
{
	struct CloudPresetDesc
	{
		float bottomAltKm = 1.4f;
		float topAltKm = 5.4f;
		float weatherScaleKm = 56.0f;
		float shapeScaleKm = 3.6f;
		float detailScaleKm = 0.58f;
		float coverage = 0.42f;
		float cloudType = 0.52f;
		float densityScale = 0.048f;
		float erosionStrength = 0.56f;
		float curlStrength = 0.26f;
		float anvilFactor = 0.20f;
		float heightVariation = 0.88f;
		float billowCrispness = 0.72f;
		float windShearLean = 0.55f;
		float macroClumping = 0.72f;
		float midLayerCoverage = 0.14f;
		float silverLiningG = 0.82f;
		float multiScatterAtten = 0.62f;
		float ambientIntensity = 1.12f;
		float powderStrength = 0.34f;
		float wetnessDarkening = 0.24f;
		float cirrusCoverage = 0.28f;
		float cirrusAltitudeKm = 9.0f;
		float cirrusDensity = 0.44f;
		float shadowStrength = 0.80f;
		float shadowMinFloor = 0.16f;
	};

	static constexpr CloudPresetDesc kCloudPresets[CLOUD_PRESET_COUNT] = {
		// 0: CLOUD_PRESET_CUMULUS_HUMILIS (晴空碎积云)
		{ 1.5f, 4.4f, 48.0f, 3.2f, 0.58f, 0.42f, 0.52f, 0.048f, 0.56f, 0.26f, 0.20f, 0.85f, 0.75f, 0.45f, 0.78f, 0.06f, 0.82f, 0.62f, 1.12f, 0.34f, 0.24f, 0.28f,  9.0f, 0.36f, 0.80f, 0.16f },
		// 1: CLOUD_PRESET_CUMULUS_CONGESTUS (高耸浓积云)
		{ 1.4f, 6.6f, 58.0f, 3.8f, 0.54f, 0.52f, 0.82f, 0.064f, 0.52f, 0.28f, 0.22f, 0.96f, 0.86f, 0.65f, 0.80f, 0.12f, 0.84f, 0.62f, 1.12f, 0.40f, 0.24f, 0.26f,  9.0f, 0.44f, 0.85f, 0.16f },
		// 2: CLOUD_PRESET_CUMULONIMBUS_ANVIL (雷暴积雨云)
		{ 1.2f, 8.6f, 74.0f, 4.6f, 0.60f, 0.58f, 0.95f, 0.078f, 0.46f, 0.30f, 0.82f, 0.98f, 0.88f, 0.85f, 0.92f, 0.18f, 0.86f, 0.62f, 1.12f, 0.44f, 0.42f, 0.35f, 10.5f, 0.44f, 0.90f, 0.10f },
		// 3: CLOUD_PRESET_STRATOCUMULUS_STREETS (层积云街)
		{ 1.4f, 4.2f, 52.0f, 3.5f, 0.58f, 0.56f, 0.48f, 0.056f, 0.50f, 0.24f, 0.20f, 0.72f, 0.76f, 0.95f, 0.68f, 0.16f, 0.82f, 0.62f, 1.12f, 0.34f, 0.24f, 0.22f,  9.0f, 0.44f, 0.80f, 0.16f },
		// 4: CLOUD_PRESET_ALTOCUMULUS_MACKEREL (高积鱼鳞云)
		{ 2.8f, 5.4f, 44.0f, 2.6f, 0.45f, 0.46f, 0.34f, 0.044f, 0.62f, 0.32f, 0.20f, 0.65f, 0.80f, 0.70f, 0.74f, 0.72f, 0.82f, 0.62f, 1.12f, 0.34f, 0.24f, 0.42f,  9.0f, 0.46f, 0.60f, 0.16f },
		// 5: CLOUD_PRESET_STRATUS_OVERCAST (阴天多层次云)
		{ 1.1f, 4.6f, 62.0f, 4.2f, 0.58f, 0.84f, 0.36f, 0.072f, 0.42f, 0.26f, 0.15f, 0.78f, 0.66f, 0.50f, 0.55f, 0.45f, 0.82f, 0.54f, 0.92f, 0.34f, 0.48f, 0.20f,  9.0f, 0.44f, 0.92f, 0.08f },
		// 6: CLOUD_PRESET_HIGH_CIRRUS (高空钩卷云)
		{ 1.6f, 4.2f, 56.0f, 3.6f, 0.58f, 0.14f, 0.38f, 0.036f, 0.64f, 0.26f, 0.20f, 0.88f, 0.72f, 0.55f, 0.88f, 0.18f, 0.82f, 0.62f, 1.12f, 0.34f, 0.24f, 0.76f,  9.0f, 0.58f, 0.25f, 0.16f },
		// 7: CLOUD_PRESET_BROKEN_SUNSET_LAYERS (多层晚霞复合云)
		{ 1.5f, 5.6f, 56.0f, 3.6f, 0.58f, 0.48f, 0.68f, 0.048f, 0.54f, 0.30f, 0.32f, 0.94f, 0.82f, 0.80f, 0.82f, 0.56f, 0.86f, 0.68f, 1.25f, 0.34f, 0.24f, 0.62f,  9.0f, 0.52f, 0.80f, 0.16f },
	};
}

void KVolumetricCloud::ApplyPreset(EVolumetricCloudPreset preset)
{
	if (preset < CLOUD_PRESET_CUMULUS_HUMILIS || preset >= CLOUD_PRESET_COUNT) return;
	const int prevPattern = m_WeatherPatternMode;
	const float prevClump = m_MacroClumping;
	m_ActivePreset = static_cast<int>(preset);

	const CloudPresetDesc& p = kCloudPresets[static_cast<int>(preset)];
	m_BottomAltitudeKm = p.bottomAltKm;
	m_TopAltitudeKm = p.topAltKm;
	m_WeatherScaleKm = p.weatherScaleKm;
	m_ShapeScaleKm = p.shapeScaleKm;
	m_DetailScaleKm = p.detailScaleKm;
	m_Coverage = p.coverage;
	m_CloudType = p.cloudType;
	m_DensityScale = p.densityScale;
	m_ErosionStrength = p.erosionStrength;
	m_CurlStrength = p.curlStrength;
	m_AnvilFactor = p.anvilFactor;
	m_HeightVariation = p.heightVariation;
	m_BillowCrispness = p.billowCrispness;
	m_WindShearLean = p.windShearLean;
	m_MacroClumping = p.macroClumping;
	m_MidLayerCoverage = p.midLayerCoverage;
	m_WeatherPatternMode = static_cast<int>(preset);
	m_WindSpeedMps = 18.0f;
	m_SilverLiningG = p.silverLiningG;
	m_BackScatterG = -0.32f;
	m_MultiScatterAtten = p.multiScatterAtten;
	m_MultiScatterExt = 0.46f;
	m_AmbientIntensity = p.ambientIntensity;
	m_PowderStrength = p.powderStrength;
	m_GroundBounceScale = 0.62f;
	m_WetnessDarkening = p.wetnessDarkening;
	m_CirrusCoverage = p.cirrusCoverage;
	m_CirrusAltitudeKm = std::max(p.cirrusAltitudeKm, m_TopAltitudeKm + 1.0f);
	m_CirrusScaleKm = 32.0f;
	m_CirrusDensity = p.cirrusDensity;
	m_CloudShadowStrength = p.shadowStrength;
	m_CloudShadowRadiusKm = 6.0f;
	m_CloudShadowSoftness = 0.55f;
	m_CloudShadowContrast = 1.18f;
	m_CloudShadowMinFloor = p.shadowMinFloor;

	if (prevPattern != m_WeatherPatternMode || std::abs(prevClump - m_MacroClumping) > 1e-4f)
	{
		m_WeatherDirty = true;
	}

	InvalidateHistory();
	RequestIBLSync();
}

void KVolumetricCloud::OnAtmospherePresetApplied(ESkyAtmospherePreset atmoPreset)
{
	if (!m_Initialized) return;
	// KSkyAtmosphere::ApplyPreset() triggers RequestIBLRefresh(true) immediately afterward,
	// so avoid queuing a redundant IBL refresh while updating preset state.
	const bool prevSync = m_SyncCloudsToIBL;
	m_SyncCloudsToIBL = false;
	if (atmoPreset == ATMO_PRESET_MARS)
	{
		SetEnable(false);
	}
	else if (atmoPreset == ATMO_PRESET_SUNSET || atmoPreset == ATMO_PRESET_GOLDEN_HOUR)
	{
		if (m_Enable)
		{
			ApplyPreset(CLOUD_PRESET_GOLDEN_FIRE);
		}
	}
	m_SyncCloudsToIBL = prevSync;
}

void KVolumetricCloud::SetEnable(bool enable)
{
	if (m_Enable != enable)
	{
		m_Enable = enable;
		if (!enable) m_ShadowUpdatedThisFrame = false;
		InvalidateHistory();
		RequestIBLSync();
	}
}

void KVolumetricCloud::SetQuality(EVolumetricCloudQuality quality)
{
	if (quality < CLOUD_QUALITY_LOW || quality >= CLOUD_QUALITY_COUNT) return;
	if (m_PendingQuality != quality)
	{
		m_PendingQuality = quality;
		m_ScreenResourcesDirty = true;
		InvalidateHistory();
	}
}

void KVolumetricCloud::SetDebugView(EVolumetricCloudDebugView view)
{
	if (view < CLOUD_DEBUG_FINAL || view >= CLOUD_DEBUG_COUNT) return;
	m_DebugView = view;
}

void KVolumetricCloud::SetSyncCloudsToIBL(bool enable)
{
	if (m_SyncCloudsToIBL != enable)
	{
		m_SyncCloudsToIBL = enable;
		if (m_Initialized && KRenderGlobal::SkyBox.GetSkyMode() == SKY_MODE_ATMOSPHERE)
		{
			KRenderGlobal::SkyBox.RequestIBLRefresh(false);
		}
	}
}

void KVolumetricCloud::SetCloudShadowEnable(bool enable)
{
	if (m_CloudShadowEnable != enable)
	{
		m_CloudShadowEnable = enable;
		if (!enable) m_ShadowUpdatedThisFrame = false;
	}
}
void KVolumetricCloud::SetCloudShadowStrength(float v) { m_CloudShadowStrength = ClampFinite(v, 0.0f, 1.0f, m_CloudShadowStrength); }
void KVolumetricCloud::SetCloudShadowRadiusKm(float km) { m_CloudShadowRadiusKm = ClampFinite(km, 1.0f, 24.0f, m_CloudShadowRadiusKm); }
void KVolumetricCloud::SetCloudShadowSoftness(float v) { m_CloudShadowSoftness = ClampFinite(v, 0.0f, 1.0f, m_CloudShadowSoftness); }
void KVolumetricCloud::SetCloudShadowContrast(float v) { m_CloudShadowContrast = ClampFinite(v, 0.4f, 2.5f, m_CloudShadowContrast); }
void KVolumetricCloud::SetCloudShadowMinFloor(float v) { m_CloudShadowMinFloor = ClampFinite(v, 0.0f, 0.75f, m_CloudShadowMinFloor); }

void KVolumetricCloud::SetBottomAltitudeKm(float km)
{
	m_BottomAltitudeKm = ClampFinite(km, 0.2f, 12.0f, m_BottomAltitudeKm);
	if (m_TopAltitudeKm < m_BottomAltitudeKm + 0.5f) m_TopAltitudeKm = m_BottomAltitudeKm + 0.5f;
	if (m_CirrusAltitudeKm < m_TopAltitudeKm + 1.0f) m_CirrusAltitudeKm = std::min(18.0f, m_TopAltitudeKm + 1.0f);
	MarkCustomPreset();
	InvalidateHistory();
	RequestIBLSync();
}

void KVolumetricCloud::SetTopAltitudeKm(float km)
{
	m_TopAltitudeKm = ClampFinite(km, m_BottomAltitudeKm + 0.5f, 18.0f, m_TopAltitudeKm);
	if (m_CirrusAltitudeKm < m_TopAltitudeKm + 1.0f) m_CirrusAltitudeKm = std::min(18.0f, m_TopAltitudeKm + 1.0f);
	MarkCustomPreset();
	InvalidateHistory();
	RequestIBLSync();
}

void KVolumetricCloud::SetCoverage(float v) { m_Coverage = ClampFinite(v, 0.0f, 1.0f, m_Coverage); MarkCustomPreset(); RequestIBLSync(); }
void KVolumetricCloud::SetCloudType(float v) { m_CloudType = ClampFinite(v, 0.0f, 1.0f, m_CloudType); MarkCustomPreset(); RequestIBLSync(); }
void KVolumetricCloud::SetDensityScale(float v) { m_DensityScale = ClampFinite(v, 0.005f, 0.25f, m_DensityScale); MarkCustomPreset(); RequestIBLSync(); }
void KVolumetricCloud::SetErosionStrength(float v) { m_ErosionStrength = ClampFinite(v, 0.0f, 0.85f, m_ErosionStrength); MarkCustomPreset(); }
void KVolumetricCloud::SetWeatherScaleKm(float km) { m_WeatherScaleKm = ClampFinite(km, 8.0f, 160.0f, m_WeatherScaleKm); MarkCustomPreset(); InvalidateHistory(); }
void KVolumetricCloud::SetShapeScaleKm(float km) { m_ShapeScaleKm = ClampFinite(km, 1.0f, 24.0f, m_ShapeScaleKm); MarkCustomPreset(); }
void KVolumetricCloud::SetDetailScaleKm(float km) { m_DetailScaleKm = ClampFinite(km, 0.2f, 4.0f, m_DetailScaleKm); MarkCustomPreset(); }
void KVolumetricCloud::SetCurlStrength(float v) { m_CurlStrength = ClampFinite(v, 0.0f, 0.6f, m_CurlStrength); MarkCustomPreset(); }
void KVolumetricCloud::SetAnvilFactor(float v) { m_AnvilFactor = ClampFinite(v, 0.0f, 1.0f, m_AnvilFactor); MarkCustomPreset(); }
void KVolumetricCloud::SetHeightVariation(float v) { m_HeightVariation = ClampFinite(v, 0.0f, 1.0f, m_HeightVariation); MarkCustomPreset(); }
void KVolumetricCloud::SetBillowCrispness(float v) { m_BillowCrispness = ClampFinite(v, 0.0f, 1.0f, m_BillowCrispness); MarkCustomPreset(); }
void KVolumetricCloud::SetWindShearLean(float v) { m_WindShearLean = ClampFinite(v, 0.0f, 2.0f, m_WindShearLean); MarkCustomPreset(); }
void KVolumetricCloud::SetMidLayerCoverage(float v) { m_MidLayerCoverage = ClampFinite(v, 0.0f, 1.0f, m_MidLayerCoverage); MarkCustomPreset(); RequestIBLSync(); }
void KVolumetricCloud::SetMacroClumping(float v)
{
	const float c = ClampFinite(v, 0.0f, 1.0f, m_MacroClumping);
	if (std::abs(m_MacroClumping - c) > 1e-4f)
	{
		m_MacroClumping = c;
		m_WeatherDirty = true;
		MarkCustomPreset();
		InvalidateHistory();
		RequestIBLSync();
	}
}
void KVolumetricCloud::SetWeatherPatternMode(int mode)
{
	const int clamped = glm::clamp(mode, 0, CLOUD_PRESET_COUNT - 1);
	if (m_WeatherPatternMode != clamped)
	{
		m_WeatherPatternMode = clamped;
		m_WeatherDirty = true;
		MarkCustomPreset();
		InvalidateHistory();
		RequestIBLSync();
	}
}

void KVolumetricCloud::SetWindSpeedMps(float mps) { m_WindSpeedMps = ClampFinite(mps, 0.0f, 120.0f, m_WindSpeedMps); }
void KVolumetricCloud::SetWindAngleDeg(float deg) { m_WindAngleDeg = ClampFinite(deg, 0.0f, 360.0f, m_WindAngleDeg); }
void KVolumetricCloud::SetAnimateWind(bool animate) { m_AnimateWind = animate; }
void KVolumetricCloud::SetMotionTimeScale(float v) { m_MotionTimeScale = ClampFinite(v, 0.0f, 10.0f, m_MotionTimeScale); }
void KVolumetricCloud::SetUpdraftSpeedMps(float mps) { m_UpdraftSpeedMps = ClampFinite(mps, -15.0f, 30.0f, m_UpdraftSpeedMps); }
void KVolumetricCloud::SetDetailMorphSpeed(float v) { m_DetailMorphSpeed = ClampFinite(v, 0.0f, 3.0f, m_DetailMorphSpeed); }
void KVolumetricCloud::SetCurlEvolutionSpeed(float v) { m_CurlEvolutionSpeed = ClampFinite(v, 0.0f, 3.0f, m_CurlEvolutionSpeed); }
void KVolumetricCloud::SetWeatherEvolutionSpeed(float v) { m_WeatherEvolutionSpeed = ClampFinite(v, 0.0f, 2.0f, m_WeatherEvolutionSpeed); }
void KVolumetricCloud::SetWindShearSpeedMul(float v) { m_WindShearSpeedMul = ClampFinite(v, 0.5f, 3.0f, m_WindShearSpeedMul); }
void KVolumetricCloud::SetWindShearAngleDeg(float deg) { m_WindShearAngleDeg = ClampFinite(deg, -90.0f, 90.0f, m_WindShearAngleDeg); }
void KVolumetricCloud::SetMidLayerWindMul(float v) { m_MidLayerWindMul = ClampFinite(v, 0.0f, 4.0f, m_MidLayerWindMul); }
void KVolumetricCloud::SetCirrusWindMul(float v) { m_CirrusWindMul = ClampFinite(v, 0.0f, 5.0f, m_CirrusWindMul); }
void KVolumetricCloud::SetFixedDeltaTimeSec(float dtSec) { m_FixedDeltaTimeSec = ClampFinite(dtSec, 0.0f, 0.1f, 0.0f); }

void KVolumetricCloud::SetSilverLiningG(float g) { m_SilverLiningG = ClampFinite(g, 0.1f, 0.96f, m_SilverLiningG); MarkCustomPreset(); }
void KVolumetricCloud::SetBackScatterG(float g) { m_BackScatterG = ClampFinite(g, -0.85f, 0.0f, m_BackScatterG); MarkCustomPreset(); }
void KVolumetricCloud::SetMultiScatterAtten(float v) { m_MultiScatterAtten = ClampFinite(v, 0.1f, 0.9f, m_MultiScatterAtten); MarkCustomPreset(); RequestIBLSync(); }
void KVolumetricCloud::SetMultiScatterExt(float v) { m_MultiScatterExt = ClampFinite(v, 0.1f, 0.9f, m_MultiScatterExt); MarkCustomPreset(); }
void KVolumetricCloud::SetAmbientIntensity(float v) { m_AmbientIntensity = ClampFinite(v, 0.0f, 3.0f, m_AmbientIntensity); MarkCustomPreset(); RequestIBLSync(); }
void KVolumetricCloud::SetPowderStrength(float v) { m_PowderStrength = ClampFinite(v, 0.0f, 1.0f, m_PowderStrength); MarkCustomPreset(); }
void KVolumetricCloud::SetGroundBounceScale(float v) { m_GroundBounceScale = ClampFinite(v, 0.0f, 1.5f, m_GroundBounceScale); MarkCustomPreset(); }
void KVolumetricCloud::SetWetnessDarkening(float v) { m_WetnessDarkening = ClampFinite(v, 0.0f, 0.85f, m_WetnessDarkening); MarkCustomPreset(); }

void KVolumetricCloud::SetCirrusCoverage(float v) { m_CirrusCoverage = ClampFinite(v, 0.0f, 1.0f, m_CirrusCoverage); MarkCustomPreset(); RequestIBLSync(); }
void KVolumetricCloud::SetCirrusAltitudeKm(float km) { m_CirrusAltitudeKm = ClampFinite(km, 5.0f, 18.0f, m_CirrusAltitudeKm); MarkCustomPreset(); }
void KVolumetricCloud::SetCirrusScaleKm(float km) { m_CirrusScaleKm = ClampFinite(km, 8.0f, 100.0f, m_CirrusScaleKm); MarkCustomPreset(); }
void KVolumetricCloud::SetCirrusDensity(float v) { m_CirrusDensity = ClampFinite(v, 0.0f, 1.5f, m_CirrusDensity); MarkCustomPreset(); }

void KVolumetricCloud::SetWeatherSeed(float seed)
{
	const float c = ClampFinite(seed, 0.0f, 1000.0f, m_WeatherSeed);
	if (std::abs(m_WeatherSeed - c) > 1e-4f)
	{
		m_WeatherSeed = c;
		m_WeatherDirty = true;
		InvalidateHistory();
		RequestIBLSync();
	}
}

void KVolumetricCloud::SetShapeNoiseSeed(float seed)
{
	const float c = ClampFinite(seed, 0.0f, 1000.0f, m_ShapeNoiseSeed);
	if (std::abs(m_ShapeNoiseSeed - c) > 1e-4f)
	{
		m_ShapeNoiseSeed = c;
		m_ShapeNoiseDirty = true;
		InvalidateHistory();
		RequestIBLSync();
	}
}

void KVolumetricCloud::SetDetailNoiseSeed(float seed)
{
	const float c = ClampFinite(seed, 0.0f, 1000.0f, m_DetailNoiseSeed);
	if (std::abs(m_DetailNoiseSeed - c) > 1e-4f)
	{
		m_DetailNoiseSeed = c;
		m_DetailNoiseDirty = true;
		InvalidateHistory();
	}
}

void KVolumetricCloud::SetCurlNoiseSeed(float seed)
{
	const float c = ClampFinite(seed, 0.0f, 1000.0f, m_CurlNoiseSeed);
	if (std::abs(m_CurlNoiseSeed - c) > 1e-4f)
	{
		m_CurlNoiseSeed = c;
		m_CurlNoiseDirty = true;
		InvalidateHistory();
	}
}

void KVolumetricCloud::SetDomainWarpStrength(float v)
{
	const float c = ClampFinite(v, 0.0f, 2.0f, m_DomainWarpStrength);
	if (std::abs(m_DomainWarpStrength - c) > 1e-4f)
	{
		m_DomainWarpStrength = c;
		m_WeatherDirty = true;
		InvalidateHistory();
		RequestIBLSync();
	}
}

void KVolumetricCloud::SetClusterChaos(float v)
{
	const float c = ClampFinite(v, 0.0f, 1.0f, m_ClusterChaos);
	if (std::abs(m_ClusterChaos - c) > 1e-4f)
	{
		m_ClusterChaos = c;
		m_WeatherDirty = true;
		InvalidateHistory();
		RequestIBLSync();
	}
}

void KVolumetricCloud::SetWeatherOffsetKm(const glm::vec2& offsetKm)
{
	const glm::vec2 c(
		ClampFinite(offsetKm.x, -120.0f, 120.0f, m_WeatherOffsetKm.x),
		ClampFinite(offsetKm.y, -120.0f, 120.0f, m_WeatherOffsetKm.y));
	if (glm::length(m_WeatherOffsetKm - c) > 1e-4f)
	{
		m_WeatherOffsetKm = c;
		InvalidateHistory();
		RequestIBLSync();
	}
}

void KVolumetricCloud::RandomizeSeeds()
{
	// Fast deterministic hash roll mixed with frame counter for instant fresh sky layouts
	uint32_t state = m_RandomRollCounter++ * 747796405u + static_cast<uint32_t>(KRenderGlobal::CurrentFrameNum) * 2891336453u + 1337u;
	auto nextFloat = [&state](float lo, float hi) -> float
	{
		state = state * 1664525u + 1013904223u;
		const float u = static_cast<float>((state >> 8) & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
		return lo + (hi - lo) * u;
	};

	m_WeatherSeed = std::round(nextFloat(1.0f, 999.0f) * 10.0f) * 0.1f;
	m_ShapeNoiseSeed = std::round(nextFloat(1.0f, 999.0f) * 10.0f) * 0.1f;
	m_DetailNoiseSeed = std::round(nextFloat(1.0f, 999.0f) * 10.0f) * 0.1f;
	m_CurlNoiseSeed = std::round(nextFloat(1.0f, 999.0f) * 10.0f) * 0.1f;
	m_WeatherOffsetKm = glm::vec2(
		std::round(nextFloat(-45.0f, 45.0f) * 2.0f) * 0.5f,
		std::round(nextFloat(-45.0f, 45.0f) * 2.0f) * 0.5f);

	m_ShapeNoiseDirty = true;
	m_DetailNoiseDirty = true;
	m_CurlNoiseDirty = true;
	m_WeatherDirty = true;
	InvalidateHistory();
	RequestIBLSync();
}

void KVolumetricCloud::ResetRandomDefaults()
{
	m_WeatherSeed = 1.0f;
	m_ShapeNoiseSeed = 1.0f;
	m_DetailNoiseSeed = 1.0f;
	m_CurlNoiseSeed = 1.0f;
	m_DomainWarpStrength = 1.0f;
	m_ClusterChaos = 0.55f;
	m_WeatherOffsetKm = glm::vec2(0.0f);

	m_ShapeNoiseDirty = true;
	m_DetailNoiseDirty = true;
	m_CurlNoiseDirty = true;
	m_WeatherDirty = true;
	InvalidateHistory();
	RequestIBLSync();
}

void KVolumetricCloud::SetTemporalBlend(float blend) { m_TemporalBlend = ClampFinite(blend, 0.0f, 0.97f, m_TemporalBlend); }
