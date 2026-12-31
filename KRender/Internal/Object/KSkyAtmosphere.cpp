#include "KSkyAtmosphere.h"

#include "Internal/KConstantGlobal.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/Object/KSkyBox.h"
#include "Internal/Object/KPrefiterCubeMap.h"
#include "KBase/Interface/IKLog.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
	constexpr float kPi = 3.14159265358979323846f;

	float ClampFinite(float v, float lo, float hi, float fallback)
	{
		if (!std::isfinite(v)) return fallback;
		return glm::clamp(v, lo, hi);
	}

	glm::vec3 ClampFiniteVec3(const glm::vec3& v, float lo, float hi, const glm::vec3& fallback)
	{
		return glm::vec3(
			ClampFinite(v.x, lo, hi, fallback.x),
			ClampFinite(v.y, lo, hi, fallback.y),
			ClampFinite(v.z, lo, hi, fallback.z));
	}

	void HashFloat(size_t& h, float v)
	{
		uint32_t bits = 0;
		std::memcpy(&bits, &v, sizeof(bits));
		h ^= static_cast<size_t>(bits) + 0x9e3779b9u + (h << 6) + (h >> 2);
	}

	void HashVec3(size_t& h, const glm::vec3& v)
	{
		HashFloat(h, v.x);
		HashFloat(h, v.y);
		HashFloat(h, v.z);
	}

	glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback)
	{
		const float len2 = glm::dot(v, v);
		if (!std::isfinite(len2) || len2 < 1e-10f) return fallback;
		return v / std::sqrt(len2);
	}

	float RaySphereNearestCPU(const glm::vec3& ro, const glm::vec3& rd, float rad)
	{
		const float b = glm::dot(ro, rd);
		const float c = glm::dot(ro, ro) - rad * rad;
		const float disc = b * b - c;
		if (disc < 0.0f) return -1.0f;
		const float s = std::sqrt(disc);
		const float t0 = -b - s;
		const float t1 = -b + s;
		if (t1 < 0.0f) return -1.0f;
		return (t0 >= 0.0f) ? t0 : t1;
	}
}

KSkyAtmosphere::KSkyAtmosphere()
{
}

KSkyAtmosphere::~KSkyAtmosphere()
{
	ASSERT_RESULT(!m_Initialized);
}

bool KSkyAtmosphere::InitLUTs(IKRenderDevice* device)
{
	device->CreateRenderTarget(m_TransmittanceLUT);
	device->CreateRenderTarget(m_MultiScatterLUT);
	device->CreateRenderTarget(m_SkyViewLUT);
	device->CreateRenderTarget(m_AerialVolumeLUT);
	if (!m_TransmittanceLUT || !m_MultiScatterLUT || !m_SkyViewLUT || !m_AerialVolumeLUT)
	{
		return false;
	}

	if (!m_TransmittanceLUT->InitFromStorage(TRANSMITTANCE_WIDTH, TRANSMITTANCE_HEIGHT, 1, PF_R16G16B16A16_FLOAT) ||
		!m_MultiScatterLUT->InitFromStorage(MULTISCATTER_SIZE, MULTISCATTER_SIZE, 1, PF_R16G16B16A16_FLOAT) ||
		!m_SkyViewLUT->InitFromStorage(SKYVIEW_WIDTH, SKYVIEW_HEIGHT, 1, PF_R16G16B16A16_FLOAT) ||
		!m_AerialVolumeLUT->InitFromStorage3D(AERIAL_SIZE_XY, AERIAL_SIZE_XY, AERIAL_SIZE_Z, 1, PF_R16G16B16A16_FLOAT) ||
		!m_TransmittanceLUT->GetFrameBuffer() || !m_MultiScatterLUT->GetFrameBuffer() ||
		!m_SkyViewLUT->GetFrameBuffer() || !m_AerialVolumeLUT->GetFrameBuffer())
	{
		return false;
	}

	m_TransmittanceLUT->GetFrameBuffer()->SetDebugName("SkyAtmo_TransmittanceLUT");
	m_MultiScatterLUT->GetFrameBuffer()->SetDebugName("SkyAtmo_MultiScatterLUT");
	m_SkyViewLUT->GetFrameBuffer()->SetDebugName("SkyAtmo_SkyViewLUT");
	m_AerialVolumeLUT->GetFrameBuffer()->SetDebugName("SkyAtmo_AerialVolumeLUT");

	device->CreateSampler(m_ClampSampler);
	device->CreateSampler(m_SkyViewSampler);
	if (!m_ClampSampler || !m_SkyViewSampler)
	{
		return false;
	}

	m_ClampSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_ClampSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	m_SkyViewSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_SkyViewSampler->SetAddressMode(AM_REPEAT, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	if (!m_ClampSampler->Init(0, 0) || !m_SkyViewSampler->Init(0, 0))
	{
		return false;
	}

	return true;
}

bool KSkyAtmosphere::InitPipelines(IKRenderDevice* device)
{
	IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
	if (!cameraBuffer)
	{
		return false;
	}

	// 1. Transmittance LUT compute
	device->CreateComputePipeline(m_TransmittancePipeline);
	if (!m_TransmittancePipeline) return false;
	m_TransmittancePipeline->BindStorageImage(0, m_TransmittanceLUT->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_TransmittancePipeline->BindDynamicUniformBuffer(1);
	if (!m_TransmittancePipeline->Init("sky/atmo_transmittance.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize sky/atmo_transmittance.comp");
		return false;
	}

	// 2. Multi-Scattering LUT compute
	device->CreateComputePipeline(m_MultiScatterPipeline);
	if (!m_MultiScatterPipeline) return false;
	m_MultiScatterPipeline->BindSampler(0, m_TransmittanceLUT->GetFrameBuffer(), m_ClampSampler, false);
	m_MultiScatterPipeline->BindStorageImage(1, m_MultiScatterLUT->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_MultiScatterPipeline->BindDynamicUniformBuffer(2);
	if (!m_MultiScatterPipeline->Init("sky/atmo_multiscatter.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize sky/atmo_multiscatter.comp");
		return false;
	}

	// 3. Sky-View LUT compute
	device->CreateComputePipeline(m_SkyViewPipeline);
	if (!m_SkyViewPipeline) return false;
	m_SkyViewPipeline->BindSampler(0, m_TransmittanceLUT->GetFrameBuffer(), m_ClampSampler, false);
	m_SkyViewPipeline->BindSampler(1, m_MultiScatterLUT->GetFrameBuffer(), m_ClampSampler, false);
	m_SkyViewPipeline->BindStorageImage(2, m_SkyViewLUT->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_SkyViewPipeline->BindDynamicUniformBuffer(3);
	if (!m_SkyViewPipeline->Init("sky/atmo_skyview.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize sky/atmo_skyview.comp");
		return false;
	}

	// 4. Aerial Perspective 3D Volume LUT compute
	device->CreateComputePipeline(m_AerialVolumePipeline);
	if (!m_AerialVolumePipeline) return false;
	m_AerialVolumePipeline->BindSampler(0, m_TransmittanceLUT->GetFrameBuffer(), m_ClampSampler, false);
	m_AerialVolumePipeline->BindSampler(1, m_MultiScatterLUT->GetFrameBuffer(), m_ClampSampler, false);
	m_AerialVolumePipeline->BindStorageImage(2, m_AerialVolumeLUT->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_AerialVolumePipeline->BindUniformBuffer(3, cameraBuffer);
	m_AerialVolumePipeline->BindDynamicUniformBuffer(4);
	if (!m_AerialVolumePipeline->Init("sky/atmo_aerial.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize sky/atmo_aerial.comp");
		return false;
	}

	// 5. Sky-View -> Unified EnvCubeMap capture compute
	if (KRenderGlobal::CubeMap.GetEnvCubeMap() && KRenderGlobal::CubeMap.GetEnvCubeMap()->GetFrameBuffer())
	{
		device->CreateComputePipeline(m_CaptureCubePipeline);
		if (!m_CaptureCubePipeline) return false;
		m_CaptureCubePipeline->BindSampler(0, m_SkyViewLUT->GetFrameBuffer(), m_SkyViewSampler, false);
		m_CaptureCubePipeline->BindSampler(1, m_TransmittanceLUT->GetFrameBuffer(), m_ClampSampler, false);
		m_CaptureCubePipeline->BindStorageImage(2, KRenderGlobal::CubeMap.GetEnvCubeMap()->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
		m_CaptureCubePipeline->BindDynamicUniformBuffer(3);
		if (!m_CaptureCubePipeline->Init("sky/atmo_capture_cube.comp", KShaderCompileEnvironment()))
		{
			KG_LOGE(LM_RENDER, "Failed to initialize sky/atmo_capture_cube.comp");
			return false;
		}
	}

	// 6. Aerial Perspective fullscreen compute composite onto SceneColor
	IKRenderTargetPtr gbuf0RT = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0);
	IKRenderTargetPtr sceneColorRT = KRenderGlobal::GBuffer.GetSceneColor();
	if (gbuf0RT && sceneColorRT && gbuf0RT->GetFrameBuffer() && sceneColorRT->GetFrameBuffer())
	{
		m_BoundGBuffer0 = gbuf0RT->GetFrameBuffer();
		m_BoundSceneColor = sceneColorRT->GetFrameBuffer();
		device->CreateComputePipeline(m_AerialApplyPipeline);
		if (!m_AerialApplyPipeline) return false;
		m_AerialApplyPipeline->BindSampler(0, m_BoundGBuffer0, KRenderGlobal::GBuffer.GetSampler(), true);
		m_AerialApplyPipeline->BindSampler(1, m_AerialVolumeLUT->GetFrameBuffer(), m_ClampSampler, false);
		m_AerialApplyPipeline->BindStorageImage(2, m_BoundSceneColor, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, true);
		m_AerialApplyPipeline->BindUniformBuffer(3, cameraBuffer);
		m_AerialApplyPipeline->BindDynamicUniformBuffer(4);
		if (!m_AerialApplyPipeline->Init("sky/atmo_aerial_apply.comp", KShaderCompileEnvironment()))
		{
			KG_LOGE(LM_RENDER, "Failed to initialize sky/atmo_aerial_apply.comp");
			return false;
		}
	}

	// 7. Sky dome graphics pipeline (renders in DRS_STATE_SKY)
	if (!KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "others/skybox.vert", m_SkyVS, false) ||
		!KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "sky/atmo_sky.frag", m_SkyFS, false) ||
		!m_SkyVS || !m_SkyFS)
	{
		KG_LOGE(LM_RENDER, "Failed to acquire SkyAtmosphere graphics shaders");
		return false;
	}

	static const VertexFormat kFormats[] = { VF_SCREENQUAD_POS };
	device->CreatePipeline(m_SkyRenderPipeline);
	if (!m_SkyRenderPipeline) return false;
	m_SkyRenderPipeline->SetVertexBinding(kFormats, ARRAY_SIZE(kFormats));
	m_SkyRenderPipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
	m_SkyRenderPipeline->SetBlendEnable(false);
	m_SkyRenderPipeline->SetCullMode(CM_NONE);
	m_SkyRenderPipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
	m_SkyRenderPipeline->SetPolygonMode(PM_FILL);
	m_SkyRenderPipeline->SetDepthFunc(CF_LESS_OR_EQUAL, false, true);
	m_SkyRenderPipeline->SetShader(ST_VERTEX, *m_SkyVS);
	m_SkyRenderPipeline->SetShader(ST_FRAGMENT, *m_SkyFS);
	m_SkyRenderPipeline->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_VERTEX, cameraBuffer);
	m_SkyRenderPipeline->SetSampler(SHADER_BINDING_TEXTURE0, m_SkyViewLUT->GetFrameBuffer(), m_SkyViewSampler, false);
	m_SkyRenderPipeline->SetSampler(SHADER_BINDING_TEXTURE1, m_TransmittanceLUT->GetFrameBuffer(), m_ClampSampler, false);
	m_SkyRenderPipeline->SetDebugName("SkyAtmo_RenderPipeline");
	if (!m_SkyRenderPipeline->Init())
	{
		KG_LOGE(LM_RENDER, "Failed to initialize SkyAtmo_RenderPipeline");
		return false;
	}

	return true;
}

bool KSkyAtmosphere::Init(IKRenderDevice* renderDevice)
{
	if (!renderDevice) return false;
	UnInit();

	if (!InitLUTs(renderDevice) || !InitPipelines(renderDevice))
	{
		UnInit();
		return false;
	}

	ApplyPreset(ATMO_PRESET_CLEAR_DAY);
	m_SunDirToLight = ComputeDesiredSunDirToLight();
	m_MoonDirToLight = -m_SunDirToLight;
	m_LastTransmittedSunColor = EvaluateSunTransmittanceCPU(m_SunDirToLight) * m_SunColor;
	m_HasTickTime = false;
	m_Initialized = true;
	return true;
}

bool KSkyAtmosphere::UnInit()
{
	m_Initialized = false;
	m_HasTickTime = false;

	SAFE_UNINIT(m_SkyRenderPipeline);
	m_SkyVS.Release();
	m_SkyFS.Release();

	SAFE_UNINIT(m_AerialApplyPipeline);
	SAFE_UNINIT(m_CaptureCubePipeline);
	SAFE_UNINIT(m_AerialVolumePipeline);
	SAFE_UNINIT(m_SkyViewPipeline);
	SAFE_UNINIT(m_MultiScatterPipeline);
	SAFE_UNINIT(m_TransmittancePipeline);

	SAFE_UNINIT(m_SkyViewSampler);
	SAFE_UNINIT(m_ClampSampler);

	SAFE_UNINIT(m_TransmittanceLUT);
	SAFE_UNINIT(m_MultiScatterLUT);
	SAFE_UNINIT(m_SkyViewLUT);
	SAFE_UNINIT(m_AerialVolumeLUT);

	m_BoundGBuffer0 = nullptr;
	m_BoundSceneColor = nullptr;
	m_LastTransmittanceHash = 0;
	m_LastMultiScatterHash = 0;
	m_LastSkyViewHash = 0;
	m_LastIBLAppearanceHash = 0;
	m_LastAerialHash = 0;
	m_LastSkyViewCamAltKm = -1.0f;
	m_LastSkyViewSunDir = glm::vec3(0.0f);
	m_LastIBLSunDir = glm::vec3(0.0f);
	MarkAllDirty();
	return true;
}

bool KSkyAtmosphere::Reload()
{
	if (!m_Initialized) return false;
	if (m_TransmittancePipeline) m_TransmittancePipeline->Reload(true);
	if (m_MultiScatterPipeline) m_MultiScatterPipeline->Reload(true);
	if (m_SkyViewPipeline) m_SkyViewPipeline->Reload(true);
	if (m_AerialVolumePipeline) m_AerialVolumePipeline->Reload(true);
	if (m_CaptureCubePipeline) m_CaptureCubePipeline->Reload(true);
	if (m_AerialApplyPipeline) m_AerialApplyPipeline->Reload(true);
	if (m_SkyVS) m_SkyVS->Reload();
	if (m_SkyFS) m_SkyFS->Reload();
	if (m_SkyRenderPipeline) m_SkyRenderPipeline->Reload(false);
	MarkAllDirty();
	return true;
}

void KSkyAtmosphere::Resize(uint32_t width, uint32_t height)
{
	(void)width;
	(void)height;
	if (!m_Initialized || !m_AerialApplyPipeline) return;
	IKRenderTargetPtr gbuf0RT = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0);
	IKRenderTargetPtr sceneColorRT = KRenderGlobal::GBuffer.GetSceneColor();
	if (gbuf0RT && sceneColorRT && gbuf0RT->GetFrameBuffer() && sceneColorRT->GetFrameBuffer())
	{
		m_BoundGBuffer0 = gbuf0RT->GetFrameBuffer();
		m_BoundSceneColor = sceneColorRT->GetFrameBuffer();
		m_AerialApplyPipeline->BindSampler(0, m_BoundGBuffer0, KRenderGlobal::GBuffer.GetSampler(), true);
		m_AerialApplyPipeline->BindStorageImage(2, m_BoundSceneColor, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, true);
	}
	m_AerialDirty = true;
}

void KSkyAtmosphere::MarkAllDirty()
{
	m_TransmittanceDirty = true;
	m_MultiScatterDirty = true;
	m_SkyViewDirty = true;
	m_AerialDirty = true;
	m_IBLCaptureDirty = true;
}

uint64_t KSkyAtmosphere::ComputeTransmittanceHash() const
{
	size_t h = 0;
	HashVec3(h, m_RayleighScattering);
	HashFloat(h, m_RayleighScaleHeightKm);
	HashVec3(h, m_MieScattering);
	HashFloat(h, m_MieAbsorption);
	HashFloat(h, m_MieScaleHeightKm);
	HashVec3(h, m_OzoneAbsorption);
	HashFloat(h, m_OzoneCenterKm);
	HashFloat(h, m_OzoneHalfWidthKm);
	HashFloat(h, m_BottomRadiusKm);
	HashFloat(h, m_TopRadiusKm);
	return static_cast<uint64_t>(h);
}

uint64_t KSkyAtmosphere::ComputeMultiScatterHash(uint64_t transmittanceHash) const
{
	size_t h = static_cast<size_t>(transmittanceHash);
	HashVec3(h, m_GroundAlbedo);
	return static_cast<uint64_t>(h);
}

uint64_t KSkyAtmosphere::ComputeSkyViewHash(uint64_t multiScatterHash) const
{
	size_t h = static_cast<size_t>(multiScatterHash);
	HashFloat(h, m_MiePhaseG);
	HashFloat(h, m_MultiScatterFactor);
	HashVec3(h, m_SunColor);
	HashFloat(h, m_SkyLuminanceScale);
	return static_cast<uint64_t>(h);
}

uint64_t KSkyAtmosphere::ComputeIBLAppearanceHash(uint64_t skyViewHash) const
{
	// Sun disk & night sky parameters affect EnvCubeMap capture / IBL, not SkyViewLUT or AerialVolumeLUT
	size_t h = static_cast<size_t>(skyViewHash);
	HashFloat(h, m_SunDiskAngularRadiusDeg);
	HashFloat(h, m_SunDiskIntensity);
	HashVec3(h, m_NightSkyColor);
	HashFloat(h, m_NightSkyIntensity);
	return static_cast<uint64_t>(h);
}

uint64_t KSkyAtmosphere::ComputeAerialHash(uint64_t skyViewHash, const KCamera* camera) const
{
	size_t h = static_cast<size_t>(skyViewHash);
	HashVec3(h, m_SunDirToLight);
	HashFloat(h, m_AerialMaxDistanceKm);
	HashFloat(h, m_AerialDistanceScale);
	HashFloat(h, m_CameraAltitudeKm);
	HashFloat(h, m_WorldUnitsPerKm);
	if (camera)
	{
		const glm::mat4& view = camera->GetViewMatrix();
		const glm::mat4& proj = camera->GetProjectiveMatrix();
		for (int c = 0; c < 4; ++c)
		{
			for (int r = 0; r < 4; ++r)
			{
				HashFloat(h, view[c][r]);
				HashFloat(h, proj[c][r]);
			}
		}
	}
	return static_cast<uint64_t>(h);
}

glm::vec3 KSkyAtmosphere::ComputeDesiredSunDirToLight() const
{
	if (m_UseTimeOfDay)
	{
		const float theta = ((m_TimeOfDayHours - 6.0f) / 12.0f) * kPi;
		const float latRad = glm::radians(glm::clamp(m_LatitudeDeg, -85.0f, 85.0f));
		const float azRad = glm::radians(m_SunAzimuthDeg);

		const float cT = std::cos(theta);
		const float sT = std::sin(theta);
		const glm::vec3 local(cT, sT * std::cos(latRad), sT * std::sin(latRad));

		const float cA = std::cos(azRad);
		const float sA = std::sin(azRad);
		return SafeNormalize(glm::vec3(
			cA * local.x + sA * local.z,
			local.y,
			-sA * local.x + cA * local.z), glm::vec3(0.0f, 1.0f, 0.0f));
	}
	else
	{
		const float elevRad = glm::radians(glm::clamp(m_SunElevationDeg, -89.0f, 89.0f));
		const float azRad = glm::radians(m_SunAzimuthDeg);
		const float cosE = std::cos(elevRad);
		return SafeNormalize(glm::vec3(cosE * std::cos(azRad), std::sin(elevRad), cosE * std::sin(azRad)),
			glm::vec3(0.0f, 1.0f, 0.0f));
	}
}

glm::vec3 KSkyAtmosphere::EvaluateSunTransmittanceCPU(const glm::vec3& dirToSun) const
{
	const float bottomR = std::max(m_BottomRadiusKm, 100.0f);
	const float topR = std::max(m_TopRadiusKm, bottomR + 1.0f);
	const float worldYKm = std::max(m_LastCameraPos.y, 0.0f) / std::max(m_WorldUnitsPerKm, 1.0f);
	const float viewH = glm::clamp(bottomR + std::max(m_CameraAltitudeKm + worldYKm, 0.001f), bottomR + 0.001f, topR - 0.01f);
	const glm::vec3 ro(0.0f, viewH, 0.0f);
	const glm::vec3 rd = SafeNormalize(dirToSun, glm::vec3(0.0f, 1.0f, 0.0f));

	if (RaySphereNearestCPU(ro, rd, bottomR) >= 0.0f)
	{
		return glm::vec3(0.0f);
	}
	const float tMax = RaySphereNearestCPU(ro, rd, topR);
	if (tMax <= 0.0f)
	{
		return glm::vec3(1.0f);
	}

	constexpr int kSteps = 24;
	const float invSteps = 1.0f / static_cast<float>(kSteps);
	const float invRayleighH = 1.0f / std::max(m_RayleighScaleHeightKm, 1e-3f);
	const float invMieH = 1.0f / std::max(m_MieScaleHeightKm, 1e-3f);
	const float invOzoneW = 1.0f / std::max(m_OzoneHalfWidthKm, 1e-3f);
	const glm::vec3 mieExt = m_MieScattering + glm::vec3(std::max(m_MieAbsorption, 0.0f));
	glm::vec3 opticalDepth(0.0f);
	float tPrev = 0.0f;

	for (int i = 0; i < kSteps; ++i)
	{
		const float f1 = static_cast<float>(i + 1) * invSteps;
		const float t1 = tMax * (0.3f * f1 + 0.7f * f1 * f1);
		const float dt = std::max(t1 - tPrev, 1e-4f);
		const float tMid = 0.5f * (tPrev + t1);
		tPrev = t1;

		const glm::vec3 p = ro + rd * tMid;
		const float h = std::max(glm::length(p) - bottomR, 0.0f);
		const float dR = std::exp(-h * invRayleighH);
		const float dM = std::exp(-h * invMieH);
		const float dO = std::max(0.0f, 1.0f - std::abs(h - m_OzoneCenterKm) * invOzoneW);
		opticalDepth += (m_RayleighScattering * dR + mieExt * dM + m_OzoneAbsorption * dO) * dt;
	}

	return glm::vec3(std::exp(-opticalDepth.x), std::exp(-opticalDepth.y), std::exp(-opticalDepth.z));
}

void KSkyAtmosphere::UpdateSunBeforeLightManager()
{
	const auto now = std::chrono::steady_clock::now();
	float dt = 0.0f;
	if (m_HasTickTime)
	{
		dt = glm::clamp(std::chrono::duration<float>(now - m_LastTickTime).count(), 0.0f, 0.25f);
	}
	m_LastTickTime = now;
	m_HasTickTime = true;
	UpdateSunBeforeLightManager(dt);
}

void KSkyAtmosphere::UpdateSunBeforeLightManager(float deltaTimeSeconds)
{
	if (!m_Initialized) return;

	if (KRenderGlobal::SkyBox.GetSkyMode() != SKY_MODE_ATMOSPHERE)
	{
		KRenderGlobal::LightManager.ClearSunOverride();
		return;
	}

	if (m_AutoTimeOfDay && m_UseTimeOfDay && std::isfinite(deltaTimeSeconds) && deltaTimeSeconds > 0.0f)
	{
		m_TimeOfDayHours = std::fmod(m_TimeOfDayHours + m_TimeOfDaySpeed * deltaTimeSeconds, 24.0f);
		if (m_TimeOfDayHours < 0.0f) m_TimeOfDayHours += 24.0f;
	}

	m_SunDirToLight = ComputeDesiredSunDirToLight();
	m_MoonDirToLight = -m_SunDirToLight;

	const glm::vec3 trans = EvaluateSunTransmittanceCPU(m_SunDirToLight);
	m_LastTransmittedSunColor = trans * m_SunColor;

	// Smoothly fade direct sun radiance as sun dips across horizon (-2 deg .. +3 deg)
	const float horizonFade = glm::smoothstep(-0.035f, 0.055f, m_SunDirToLight.y);

	if (m_DrivePrimarySun)
	{
		glm::vec3 activeTravelDir = -m_SunDirToLight;
		glm::vec3 activeRadiance = m_LastTransmittedSunColor * (m_DirectSunIntensity * horizonFade);

		if (horizonFade < 0.02f && m_MoonEnable && m_MoonDirToLight.y > 0.05f && m_MoonDirectIntensity > 1e-4f)
		{
			const float moonFade = glm::smoothstep(0.05f, 0.20f, m_MoonDirToLight.y);
			activeTravelDir = -m_MoonDirToLight;
			activeRadiance = glm::vec3(0.55f, 0.68f, 1.0f) * (m_MoonDirectIntensity * moonFade);
		}
		else if (activeTravelDir.y > -0.05f)
		{
			activeTravelDir = SafeNormalize(glm::vec3(activeTravelDir.x, -0.05f, activeTravelDir.z), glm::vec3(0.0f, -1.0f, 0.0f));
		}

		KRenderGlobal::LightManager.SetSunOverride(true, activeTravelDir, m_DriveSunColor, activeRadiance);
	}
	else if (m_DriveSunColor)
	{
		const glm::vec3 activeRadiance = m_LastTransmittedSunColor * (m_DirectSunIntensity * horizonFade);
		KRenderGlobal::LightManager.SetSunOverride(false, -m_SunDirToLight, true, activeRadiance);
	}
	else
	{
		KRenderGlobal::LightManager.ClearSunOverride();
	}
}

KSkyAtmosphereParamsGPU KSkyAtmosphere::BuildGPUParams(const KCamera* camera) const
{
	KSkyAtmosphereParamsGPU gpu{};
	const float bottomR = std::max(m_BottomRadiusKm, 100.0f);
	const float topR = std::max(m_TopRadiusKm, bottomR + 1.0f);
	const glm::vec3 mieExt = m_MieScattering + glm::vec3(std::max(m_MieAbsorption, 0.0f));
	const glm::vec3 camPos = camera ? camera->GetPosition() : m_LastCameraPos;
	const float cosDisk = std::cos(glm::radians(glm::clamp(m_SunDiskAngularRadiusDeg, 0.05f, 10.0f)));

	gpu.rayleighScatteringAndHeight = glm::vec4(glm::max(m_RayleighScattering, glm::vec3(0.0f)), std::max(m_RayleighScaleHeightKm, 0.1f));
	gpu.mieScatteringAndHeight = glm::vec4(glm::max(m_MieScattering, glm::vec3(0.0f)), std::max(m_MieScaleHeightKm, 0.05f));
	gpu.mieExtinctionAndG = glm::vec4(glm::max(mieExt, glm::vec3(0.0f)), glm::clamp(m_MiePhaseG, -0.99f, 0.99f));
	gpu.ozoneAbsorptionAndCenter = glm::vec4(glm::max(m_OzoneAbsorption, glm::vec3(0.0f)), std::max(m_OzoneCenterKm, 0.0f));
	gpu.groundAlbedoAndOzoneWidth = glm::vec4(glm::clamp(m_GroundAlbedo, glm::vec3(0.0f), glm::vec3(1.0f)), std::max(m_OzoneHalfWidthKm, 0.1f));
	gpu.planetRadiiAndAlt = glm::vec4(bottomR, topR, std::max(m_CameraAltitudeKm, 0.001f), std::max(m_WorldUnitsPerKm, 1.0f));
	gpu.sunDirAndIlluminance = glm::vec4(SafeNormalize(m_SunDirToLight, glm::vec3(0.0f, 1.0f, 0.0f)), std::max(m_SkyLuminanceScale, 0.0f));
	gpu.sunColorAndDisk = glm::vec4(glm::max(m_SunColor, glm::vec3(0.0f)), cosDisk);
	gpu.sunDiskAndAerial = glm::vec4(std::max(m_SunDiskIntensity, 0.0f), std::max(m_AerialMaxDistanceKm, 0.5f), std::max(m_AerialDistanceScale, 0.0f), m_AerialPerspectiveEnable ? 1.0f : 0.0f);
	gpu.nightParams = glm::vec4(glm::max(m_NightSkyColor, glm::vec3(0.0f)) * std::max(m_NightSkyIntensity, 0.0f), std::max(m_StarIntensity, 0.0f));
	gpu.moonDirAndIntensity = glm::vec4(SafeNormalize(m_MoonDirToLight, glm::vec3(0.0f, 1.0f, 0.0f)), m_MoonEnable ? std::max(m_MoonIntensity, 0.0f) : 0.0f);
	gpu.cameraPosAndFlags = glm::vec4(camPos, std::max(m_MultiScatterFactor, 0.0f));
	return gpu;
}

void KSkyAtmosphere::Update(KRHICommandList& commandList, const KCamera* camera, bool forceIBLRefresh)
{
	if (!m_Initialized) return;
	if (camera)
	{
		m_LastCameraPos = camera->GetPosition();
	}

	// Tiered dependency hashing avoids recomputing unaffected LUTs when parameters change.
	const uint64_t transHash = ComputeTransmittanceHash();
	if (transHash != m_LastTransmittanceHash)
	{
		m_LastTransmittanceHash = transHash;
		m_TransmittanceDirty = true;
		m_MultiScatterDirty = true;
		m_SkyViewDirty = true;
		m_AerialDirty = true;
		m_IBLCaptureDirty = true;
	}

	const uint64_t msHash = ComputeMultiScatterHash(transHash);
	if (msHash != m_LastMultiScatterHash)
	{
		m_LastMultiScatterHash = msHash;
		m_MultiScatterDirty = true;
		m_SkyViewDirty = true;
		m_AerialDirty = true;
		m_IBLCaptureDirty = true;
	}

	const uint64_t skyViewHash = ComputeSkyViewHash(msHash);
	if (skyViewHash != m_LastSkyViewHash)
	{
		m_LastSkyViewHash = skyViewHash;
		m_SkyViewDirty = true;
		m_AerialDirty = true;
		m_IBLCaptureDirty = true;
	}

	const uint64_t iblAppearanceHash = ComputeIBLAppearanceHash(skyViewHash);
	if (iblAppearanceHash != m_LastIBLAppearanceHash)
	{
		m_LastIBLAppearanceHash = iblAppearanceHash;
		m_IBLCaptureDirty = true;
	}

	const float camAltKm = m_CameraAltitudeKm + std::max(m_LastCameraPos.y, 0.0f) / std::max(m_WorldUnitsPerKm, 1.0f);
	const bool altChanged = std::abs(camAltKm - m_LastSkyViewCamAltKm) > 0.02f;
	if (altChanged || glm::dot(m_SunDirToLight, m_LastSkyViewSunDir) < 0.999995f)
	{
		m_SkyViewDirty = true;
		if (altChanged && m_RealtimeIBLUpdate)
		{
			m_IBLCaptureDirty = true;
		}
	}

	const uint64_t aerialHash = ComputeAerialHash(skyViewHash, camera);
	if (m_AerialPerspectiveEnable && aerialHash != m_LastAerialHash)
	{
		m_LastAerialHash = aerialHash;
		m_AerialDirty = true;
	}

	const float iblCosThreshold = std::cos(glm::radians(std::max(m_IBLUpdateAngleThresholdDeg, 0.05f)));
	if (forceIBLRefresh || (m_RealtimeIBLUpdate && glm::dot(m_SunDirToLight, m_LastIBLSunDir) < iblCosThreshold))
	{
		m_IBLCaptureDirty = true;
	}

	const bool runTrans = m_TransmittanceDirty && m_TransmittancePipeline;
	const bool runMS = (m_MultiScatterDirty || runTrans) && m_MultiScatterPipeline;
	const bool runSkyView = (m_SkyViewDirty || runMS) && m_SkyViewPipeline;
	const bool runAerial = m_AerialPerspectiveEnable && (m_AerialDirty || runMS) && m_AerialVolumePipeline;
	const bool runIBL = m_IBLCaptureDirty && m_CaptureCubePipeline && KRenderGlobal::CubeMap.GetEnvCubeMap();

	if (!runTrans && !runMS && !runSkyView && !runAerial && !runIBL)
	{
		return;
	}

	// Allocate AtmosphereParams once per Update() and reuse the dynamic buffer slice across all dispatches
	const KSkyAtmosphereParamsGPU gpuParams = BuildGPUParams(camera);
	KDynamicConstantBufferUsage baseUsage;
	baseUsage.range = sizeof(gpuParams);
	if (!KRenderGlobal::DynamicConstantBufferManager.Alloc(&gpuParams, baseUsage))
	{
		return;
	}

	commandList.BeginDebugMarker("SkyAtmosphere_Update", glm::vec4(0.35f, 0.65f, 1.0f, 1.0f));

	// 1. Transmittance LUT (FT_STORAGE_IMAGE stays permanently in IMAGE_LAYOUT_GENERAL per KEngine descriptor conventions)
	if (runTrans)
	{
		KDynamicConstantBufferUsage usage = baseUsage;
		usage.binding = 1;
		commandList.Transition(m_TransmittanceLUT->GetFrameBuffer(),
			PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.Execute(m_TransmittancePipeline, (TRANSMITTANCE_WIDTH + 7u) / 8u, (TRANSMITTANCE_HEIGHT + 7u) / 8u, 1u, &usage);
		commandList.Transition(m_TransmittanceLUT->GetFrameBuffer(),
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);

		m_TransmittanceDirty = false;
	}

	// 2. Multi-Scattering LUT (1 workgroup of 8x8 threads per output texel with shared-memory reduction)
	if (runMS)
	{
		KDynamicConstantBufferUsage usage = baseUsage;
		usage.binding = 2;
		commandList.Transition(m_MultiScatterLUT->GetFrameBuffer(),
			PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.Execute(m_MultiScatterPipeline, MULTISCATTER_SIZE, MULTISCATTER_SIZE, 1u, &usage);
		commandList.Transition(m_MultiScatterLUT->GetFrameBuffer(),
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);

		m_MultiScatterDirty = false;
	}

	// 3. Sky-View LUT (fast 192x108 compute whenever sun, altitude, or appearance changes)
	if (runSkyView)
	{
		KDynamicConstantBufferUsage usage = baseUsage;
		usage.binding = 3;
		commandList.Transition(m_SkyViewLUT->GetFrameBuffer(),
			PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.Execute(m_SkyViewPipeline, (SKYVIEW_WIDTH + 7u) / 8u, (SKYVIEW_HEIGHT + 7u) / 8u, 1u, &usage);
		commandList.Transition(m_SkyViewLUT->GetFrameBuffer(),
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);

		m_SkyViewDirty = false;
		m_LastSkyViewCamAltKm = camAltKm;
		m_LastSkyViewSunDir = m_SunDirToLight;
	}

	// 4. Aerial Perspective 3D Camera Volume LUT (32x32x32, only rebuilt when camera/sun/atmo changes)
	if (runAerial)
	{
		KDynamicConstantBufferUsage usage = baseUsage;
		usage.binding = 4;
		commandList.Transition(m_AerialVolumeLUT->GetFrameBuffer(),
			PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);
		commandList.Execute(m_AerialVolumePipeline, (AERIAL_SIZE_XY + 3u) / 4u, (AERIAL_SIZE_XY + 3u) / 4u, 1u, &usage);
		commandList.Transition(m_AerialVolumeLUT->GetFrameBuffer(),
			PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_GENERAL);

		m_AerialDirty = false;
	}

	// 5. Real-time Atmosphere -> Unified EnvCubeMap + IBL regeneration
	if (runIBL)
	{
		KDynamicConstantBufferUsage usage = baseUsage;
		usage.binding = 3;

		IKFrameBufferPtr envFB = KRenderGlobal::CubeMap.GetEnvCubeMap()->GetFrameBuffer();
		commandList.Transition(envFB,
			PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_GENERAL);

		const uint32_t groups = (KPrefilerCubeMap::ENV_CUBEMAP_SIZE + 7u) / 8u;
		commandList.Execute(m_CaptureCubePipeline, groups, groups, 6u, &usage);

		// Composite live volumetric clouds onto EnvCubeMap mip0 before IBL prefiltering
		KRenderGlobal::VolumetricCloud.CompositeIntoEnvCubeMap(commandList, camera);

		// Use reduced sample budget only during continuous ToD animation; full quality on static/preset/manual updates
		const bool fastMode = !forceIBLRefresh && m_AutoTimeOfDay;
		KRenderGlobal::CubeMap.GenerateEnvMipmapsAndIBL(commandList, fastMode);

		m_IBLCaptureDirty = false;
		m_LastIBLSunDir = m_SunDirToLight;
	}

	commandList.EndDebugMarker();
}

bool KSkyAtmosphere::RenderSky(IKRenderPassPtr renderPass, KRHICommandList& commandList, const KVertexData& vertexData, const KIndexData& indexData)
{
	if (!m_Initialized || !m_SkyRenderPipeline) return false;

	const KSkyAtmosphereParamsGPU gpuParams = BuildGPUParams(nullptr);
	KDynamicConstantBufferUsage usage;
	usage.binding = SHADER_BINDING_OBJECT;
	usage.range = sizeof(gpuParams);
	if (!KRenderGlobal::DynamicConstantBufferManager.Alloc(&gpuParams, usage))
	{
		return false;
	}

	KRenderCommand command;
	command.vertexData = const_cast<KVertexData*>(&vertexData);
	command.indexData = const_cast<KIndexData*>(&indexData);
	command.pipeline = m_SkyRenderPipeline;
	if (!command.pipeline->GetHandle(renderPass, command.pipelineHandle))
	{
		return false;
	}
	command.indexDraw = true;
	command.dynamicConstantUsages.push_back(usage);
	commandList.Render(command);
	return true;
}

void KSkyAtmosphere::ApplyAerialPerspective(KRHICommandList& commandList, const KCamera* camera)
{
	if (!m_Initialized || !m_AerialPerspectiveEnable || !m_AerialApplyPipeline) return;
	if (KRenderGlobal::SkyBox.GetSkyMode() != SKY_MODE_ATMOSPHERE) return;
	if (KRenderGlobal::DeferredRenderer.GetDebugOption() != DRD_NONE) return;

	IKRenderTargetPtr gbuf0RT = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0);
	IKRenderTargetPtr sceneColorRT = KRenderGlobal::GBuffer.GetSceneColor();
	if (!gbuf0RT || !sceneColorRT) return;

	IKFrameBufferPtr gbuf0FB = gbuf0RT->GetFrameBuffer();
	IKFrameBufferPtr sceneColorFB = sceneColorRT->GetFrameBuffer();
	if (!gbuf0FB || !sceneColorFB) return;

	const uint32_t w = sceneColorFB->GetWidth();
	const uint32_t h = sceneColorFB->GetHeight();
	if (w == 0u || h == 0u) return;

	if (gbuf0FB != m_BoundGBuffer0)
	{
		m_BoundGBuffer0 = gbuf0FB;
		commandList.SetSampler(m_AerialApplyPipeline, 0, m_BoundGBuffer0, KRenderGlobal::GBuffer.GetSampler());
	}
	if (sceneColorFB != m_BoundSceneColor)
	{
		m_BoundSceneColor = sceneColorFB;
		commandList.AddLowLevelRenderJob([pipe = m_AerialApplyPipeline, target = m_BoundSceneColor](IKCommandBufferPtr)
		{
			if (pipe) pipe->BindStorageImage(2, target, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, true);
		});
	}

	const KSkyAtmosphereParamsGPU gpuParams = BuildGPUParams(camera);
	KDynamicConstantBufferUsage usage;
	usage.binding = 4;
	usage.range = sizeof(gpuParams);
	if (!KRenderGlobal::DynamicConstantBufferManager.Alloc(&gpuParams, usage))
	{
		return;
	}

	commandList.BeginDebugMarker("SkyAtmo_AerialPerspective", glm::vec4(0.45f, 0.75f, 1.0f, 1.0f));
	commandList.Transition(sceneColorFB,
		PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT | PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_COLOR_ATTACHMENT,
		IMAGE_LAYOUT_GENERAL);

	commandList.Execute(m_AerialApplyPipeline, (w + 7u) / 8u, (h + 7u) / 8u, 1u, &usage);

	commandList.Transition(sceneColorFB,
		PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT | PIPELINE_STAGE_FRAGMENT_SHADER,
		IMAGE_LAYOUT_GENERAL,
		IMAGE_LAYOUT_COLOR_ATTACHMENT);
	commandList.EndDebugMarker();
}

void KSkyAtmosphere::ApplyPreset(ESkyAtmospherePreset preset)
{
	if (preset < ATMO_PRESET_CLEAR_DAY || preset >= ATMO_PRESET_COUNT)
	{
		return;
	}
	m_ActivePreset = static_cast<int>(preset);

	// Reset Earth base defaults first
	m_RayleighScattering = glm::vec3(0.005802f, 0.013558f, 0.033100f);
	m_RayleighScaleHeightKm = 8.0f;
	m_MieScattering = glm::vec3(0.003996f);
	m_MieAbsorption = 0.000444f;
	m_MieScaleHeightKm = 1.2f;
	m_MiePhaseG = 0.8f;
	m_OzoneAbsorption = glm::vec3(0.000650f, 0.001881f, 0.000085f);
	m_OzoneCenterKm = 25.0f;
	m_OzoneHalfWidthKm = 15.0f;
	m_GroundAlbedo = glm::vec3(0.22f, 0.24f, 0.26f);
	m_BottomRadiusKm = 6360.0f;
	m_TopRadiusKm = 6460.0f;
	m_CameraAltitudeKm = 0.1f;
	m_MultiScatterFactor = 1.0f;
	m_SunColor = glm::vec3(1.0f, 0.98f, 0.95f);
	m_SkyLuminanceScale = 8.0f;
	m_SunDiskAngularRadiusDeg = 0.65f;
	m_SunDiskIntensity = 40.0f;
	m_DirectSunIntensity = 3.0f;
	m_NightSkyColor = glm::vec3(0.015f, 0.025f, 0.055f);
	m_NightSkyIntensity = 1.0f;
	m_StarIntensity = 1.0f;
	m_MoonEnable = true;
	m_MoonIntensity = 1.0f;
	m_MoonDirectIntensity = 0.15f;
	m_UseTimeOfDay = true;
	m_LatitudeDeg = 35.0f;
	m_SunAzimuthDeg = 135.0f;

	switch (preset)
	{
	case ATMO_PRESET_CLEAR_DAY:
		m_TimeOfDayHours = 10.5f;
		break;
	case ATMO_PRESET_GOLDEN_HOUR:
		m_TimeOfDayHours = 17.55f;
		m_MieScattering = glm::vec3(0.0075f);
		m_MiePhaseG = 0.84f;
		m_SkyLuminanceScale = 10.0f;
		break;
	case ATMO_PRESET_SUNSET:
		m_TimeOfDayHours = 18.02f;
		m_MieScattering = glm::vec3(0.0095f);
		m_MieAbsorption = 0.0012f;
		m_MiePhaseG = 0.86f;
		m_SkyLuminanceScale = 12.0f;
		break;
	case ATMO_PRESET_TWILIGHT:
		m_TimeOfDayHours = 18.22f;
		m_MieScattering = glm::vec3(0.0055f);
		m_MiePhaseG = 0.82f;
		m_SkyLuminanceScale = 12.0f;
		m_NightSkyColor = glm::vec3(0.016f, 0.028f, 0.068f);
		m_StarIntensity = 0.9f;
		break;
	case ATMO_PRESET_STARRY_NIGHT:
		m_TimeOfDayHours = 23.0f;
		m_NightSkyColor = glm::vec3(0.012f, 0.020f, 0.048f);
		m_NightSkyIntensity = 1.2f;
		m_StarIntensity = 1.8f;
		m_MoonEnable = true;
		m_MoonIntensity = 1.4f;
		m_MoonDirectIntensity = 0.22f;
		break;
	case ATMO_PRESET_HIGH_ALTITUDE:
		m_TimeOfDayHours = 11.0f;
		m_CameraAltitudeKm = 14.0f;
		m_MieScattering = glm::vec3(0.0020f);
		m_SkyLuminanceScale = 7.5f;
		break;
	case ATMO_PRESET_MARS:
		m_TimeOfDayHours = 15.5f;
		m_BottomRadiusKm = 3390.0f;
		m_TopRadiusKm = 3470.0f;
		m_RayleighScattering = glm::vec3(0.0199f, 0.0136f, 0.0058f);
		m_RayleighScaleHeightKm = 11.0f;
		m_MieScattering = glm::vec3(0.0180f, 0.0110f, 0.0060f);
		m_MieAbsorption = 0.0035f;
		m_MieScaleHeightKm = 6.0f;
		m_MiePhaseG = 0.72f;
		m_OzoneAbsorption = glm::vec3(0.0f);
		m_GroundAlbedo = glm::vec3(0.45f, 0.22f, 0.12f);
		m_SunColor = glm::vec3(1.0f, 0.94f, 0.88f);
		m_SkyLuminanceScale = 7.0f;
		break;
	default:
		break;
	}

	MarkAllDirty();
	KRenderGlobal::VolumetricCloud.OnAtmospherePresetApplied(preset);
	if (m_Initialized && KRenderGlobal::SkyBox.GetSkyMode() == SKY_MODE_ATMOSPHERE)
	{
		// Trigger full-quality IBL refresh and downstream GI/exposure reset on preset change
		KRenderGlobal::SkyBox.RequestIBLRefresh(true);
	}
}

// Validated parameter setters
void KSkyAtmosphere::SetUseTimeOfDay(bool v) { if (m_UseTimeOfDay != v) { m_UseTimeOfDay = v; MarkCustomPreset(); } }
void KSkyAtmosphere::SetTimeOfDayHours(float hours)
{
	if (!std::isfinite(hours)) return;
	float wrapped = std::fmod(hours, 24.0f);
	if (wrapped < 0.0f) wrapped += 24.0f;
	if (std::abs(m_TimeOfDayHours - wrapped) > 1e-4f) { m_TimeOfDayHours = wrapped; MarkCustomPreset(); }
}
void KSkyAtmosphere::SetTimeOfDaySpeed(float speed) { m_TimeOfDaySpeed = ClampFinite(speed, 0.0f, 12.0f, m_TimeOfDaySpeed); }
void KSkyAtmosphere::SetLatitudeDeg(float deg)
{
	const float c = ClampFinite(deg, -85.0f, 85.0f, m_LatitudeDeg);
	if (std::abs(m_LatitudeDeg - c) > 1e-4f) { m_LatitudeDeg = c; MarkCustomPreset(); }
}
void KSkyAtmosphere::SetSunAzimuthDeg(float deg)
{
	const float c = ClampFinite(deg, 0.0f, 360.0f, m_SunAzimuthDeg);
	if (std::abs(m_SunAzimuthDeg - c) > 1e-4f) { m_SunAzimuthDeg = c; MarkCustomPreset(); }
}
void KSkyAtmosphere::SetSunElevationDeg(float deg)
{
	const float c = ClampFinite(deg, -89.0f, 89.0f, m_SunElevationDeg);
	if (std::abs(m_SunElevationDeg - c) > 1e-4f) { m_SunElevationDeg = c; MarkCustomPreset(); }
}
void KSkyAtmosphere::SetIBLUpdateAngleThresholdDeg(float deg) { m_IBLUpdateAngleThresholdDeg = ClampFinite(deg, 0.05f, 15.0f, m_IBLUpdateAngleThresholdDeg); }

void KSkyAtmosphere::SetRayleighScattering(const glm::vec3& v) { m_RayleighScattering = ClampFiniteVec3(v, 0.0f, 0.5f, m_RayleighScattering); MarkCustomPreset(); }
void KSkyAtmosphere::SetRayleighScaleHeightKm(float km) { m_RayleighScaleHeightKm = ClampFinite(km, 0.1f, 50.0f, m_RayleighScaleHeightKm); MarkCustomPreset(); }
void KSkyAtmosphere::SetMieScattering(const glm::vec3& v) { m_MieScattering = ClampFiniteVec3(v, 0.0f, 0.5f, m_MieScattering); MarkCustomPreset(); }
void KSkyAtmosphere::SetMieAbsorption(float v) { m_MieAbsorption = ClampFinite(v, 0.0f, 0.5f, m_MieAbsorption); MarkCustomPreset(); }
void KSkyAtmosphere::SetMieScaleHeightKm(float km) { m_MieScaleHeightKm = ClampFinite(km, 0.05f, 30.0f, m_MieScaleHeightKm); MarkCustomPreset(); }
void KSkyAtmosphere::SetMiePhaseG(float g) { m_MiePhaseG = ClampFinite(g, -0.99f, 0.99f, m_MiePhaseG); MarkCustomPreset(); }
void KSkyAtmosphere::SetOzoneAbsorption(const glm::vec3& v) { m_OzoneAbsorption = ClampFiniteVec3(v, 0.0f, 0.1f, m_OzoneAbsorption); MarkCustomPreset(); }
void KSkyAtmosphere::SetOzoneCenterKm(float km) { m_OzoneCenterKm = ClampFinite(km, 0.0f, 80.0f, m_OzoneCenterKm); MarkCustomPreset(); }
void KSkyAtmosphere::SetOzoneHalfWidthKm(float km) { m_OzoneHalfWidthKm = ClampFinite(km, 0.1f, 50.0f, m_OzoneHalfWidthKm); MarkCustomPreset(); }
void KSkyAtmosphere::SetGroundAlbedo(const glm::vec3& v) { m_GroundAlbedo = ClampFiniteVec3(v, 0.0f, 1.0f, m_GroundAlbedo); MarkCustomPreset(); }
void KSkyAtmosphere::SetBottomRadiusKm(float km)
{
	m_BottomRadiusKm = ClampFinite(km, 100.0f, 50000.0f, m_BottomRadiusKm);
	if (m_TopRadiusKm < m_BottomRadiusKm + 1.0f) m_TopRadiusKm = m_BottomRadiusKm + 1.0f;
	MarkCustomPreset();
}
void KSkyAtmosphere::SetTopRadiusKm(float km)
{
	m_TopRadiusKm = ClampFinite(km, m_BottomRadiusKm + 1.0f, 60000.0f, m_TopRadiusKm);
	MarkCustomPreset();
}
void KSkyAtmosphere::SetCameraAltitudeKm(float km)
{
	const float maxAlt = std::max(m_TopRadiusKm - m_BottomRadiusKm - 0.5f, 0.1f);
	m_CameraAltitudeKm = ClampFinite(km, 0.001f, maxAlt, m_CameraAltitudeKm);
	MarkCustomPreset();
}
void KSkyAtmosphere::SetWorldUnitsPerKm(float units) { m_WorldUnitsPerKm = ClampFinite(units, 1.0f, 100000.0f, m_WorldUnitsPerKm); }
void KSkyAtmosphere::SetMultiScatterFactor(float factor) { m_MultiScatterFactor = ClampFinite(factor, 0.0f, 4.0f, m_MultiScatterFactor); MarkCustomPreset(); }

void KSkyAtmosphere::SetSunColor(const glm::vec3& v) { m_SunColor = ClampFiniteVec3(v, 0.0f, 10.0f, m_SunColor); MarkCustomPreset(); }
void KSkyAtmosphere::SetSkyLuminanceScale(float scale) { m_SkyLuminanceScale = ClampFinite(scale, 0.0f, 100.0f, m_SkyLuminanceScale); MarkCustomPreset(); }
void KSkyAtmosphere::SetSunDiskAngularRadiusDeg(float deg) { m_SunDiskAngularRadiusDeg = ClampFinite(deg, 0.05f, 10.0f, m_SunDiskAngularRadiusDeg); MarkCustomPreset(); }
void KSkyAtmosphere::SetSunDiskIntensity(float intensity) { m_SunDiskIntensity = ClampFinite(intensity, 0.0f, 500.0f, m_SunDiskIntensity); MarkCustomPreset(); }
void KSkyAtmosphere::SetDirectSunIntensity(float intensity) { m_DirectSunIntensity = ClampFinite(intensity, 0.0f, 50.0f, m_DirectSunIntensity); MarkCustomPreset(); }

void KSkyAtmosphere::SetAerialPerspectiveEnable(bool enable)
{
	if (m_AerialPerspectiveEnable != enable)
	{
		m_AerialPerspectiveEnable = enable;
		if (enable) m_AerialDirty = true;
	}
}
void KSkyAtmosphere::SetAerialMaxDistanceKm(float km) { m_AerialMaxDistanceKm = ClampFinite(km, 0.5f, 200.0f, m_AerialMaxDistanceKm); }
void KSkyAtmosphere::SetAerialDistanceScale(float scale) { m_AerialDistanceScale = ClampFinite(scale, 0.0f, 10.0f, m_AerialDistanceScale); }

void KSkyAtmosphere::SetNightSkyColor(const glm::vec3& v) { m_NightSkyColor = ClampFiniteVec3(v, 0.0f, 1.0f, m_NightSkyColor); MarkCustomPreset(); }
void KSkyAtmosphere::SetNightSkyIntensity(float intensity) { m_NightSkyIntensity = ClampFinite(intensity, 0.0f, 10.0f, m_NightSkyIntensity); MarkCustomPreset(); }
void KSkyAtmosphere::SetStarIntensity(float intensity) { m_StarIntensity = ClampFinite(intensity, 0.0f, 10.0f, m_StarIntensity); MarkCustomPreset(); }
void KSkyAtmosphere::SetMoonEnable(bool enable) { m_MoonEnable = enable; MarkCustomPreset(); }
void KSkyAtmosphere::SetMoonIntensity(float intensity) { m_MoonIntensity = ClampFinite(intensity, 0.0f, 10.0f, m_MoonIntensity); MarkCustomPreset(); }
void KSkyAtmosphere::SetMoonDirectIntensity(float intensity) { m_MoonDirectIntensity = ClampFinite(intensity, 0.0f, 5.0f, m_MoonDirectIntensity); MarkCustomPreset(); }
