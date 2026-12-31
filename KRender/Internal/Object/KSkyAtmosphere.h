#pragma once

#include "Interface/IKRenderDevice.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKPipeline.h"
#include "Interface/IKComputePipeline.h"
#include "Interface/IKSampler.h"
#include "Interface/IKShader.h"
#include "Internal/Render/KRHICommandList.h"
#include "Publish/KCamera.h"
#include "glm/glm.hpp"
#include <chrono>
#include <cstdint>

enum ESkyAtmospherePreset : int
{
	ATMO_PRESET_CLEAR_DAY = 0,
	ATMO_PRESET_GOLDEN_HOUR,
	ATMO_PRESET_SUNSET,
	ATMO_PRESET_TWILIGHT,
	ATMO_PRESET_STARRY_NIGHT,
	ATMO_PRESET_HIGH_ALTITUDE,
	ATMO_PRESET_MARS,
	ATMO_PRESET_COUNT
};

// Matches Product/Shaders/sky/atmosphere_common.h AtmosphereParams byte-for-byte.
struct KSkyAtmosphereParamsGPU
{
	glm::vec4 rayleighScatteringAndHeight;
	glm::vec4 mieScatteringAndHeight;
	glm::vec4 mieExtinctionAndG;
	glm::vec4 ozoneAbsorptionAndCenter;
	glm::vec4 groundAlbedoAndOzoneWidth;
	glm::vec4 planetRadiiAndAlt;
	glm::vec4 sunDirAndIlluminance;
	glm::vec4 sunColorAndDisk;
	glm::vec4 sunDiskAndAerial;
	glm::vec4 nightParams;
	glm::vec4 moonDirAndIntensity;
	glm::vec4 cameraPosAndFlags;
};
static_assert(sizeof(KSkyAtmosphereParamsGPU) == 192, "KSkyAtmosphereParamsGPU ABI mismatch");

class KSkyAtmosphere
{
public:
	static constexpr uint32_t TRANSMITTANCE_WIDTH = 256;
	static constexpr uint32_t TRANSMITTANCE_HEIGHT = 64;
	static constexpr uint32_t MULTISCATTER_SIZE = 32;
	static constexpr uint32_t SKYVIEW_WIDTH = 192;
	static constexpr uint32_t SKYVIEW_HEIGHT = 108;
	static constexpr uint32_t AERIAL_SIZE_XY = 32;
	static constexpr uint32_t AERIAL_SIZE_Z = 32;

protected:
	bool m_Initialized = false;

	// GPU LUTs (RGBA16F)
	IKRenderTargetPtr m_TransmittanceLUT;
	IKRenderTargetPtr m_MultiScatterLUT;
	IKRenderTargetPtr m_SkyViewLUT;
	IKRenderTargetPtr m_AerialVolumeLUT;

	IKSamplerPtr m_ClampSampler;
	IKSamplerPtr m_SkyViewSampler;

	// Compute pipelines
	IKComputePipelinePtr m_TransmittancePipeline;
	IKComputePipelinePtr m_MultiScatterPipeline;
	IKComputePipelinePtr m_SkyViewPipeline;
	IKComputePipelinePtr m_AerialVolumePipeline;
	IKComputePipelinePtr m_CaptureCubePipeline;
	IKComputePipelinePtr m_AerialApplyPipeline;

	// Graphics pipeline for SkyPass
	KShaderRef m_SkyVS;
	KShaderRef m_SkyFS;
	IKPipelinePtr m_SkyRenderPipeline;

	// Cached GBuffer/SceneColor bindings for AerialApply resize detection
	IKFrameBufferPtr m_BoundGBuffer0;
	IKFrameBufferPtr m_BoundSceneColor;

	// Physical atmosphere parameters (Earth defaults, Hillaire 2020)
	glm::vec3 m_RayleighScattering = glm::vec3(0.005802f, 0.013558f, 0.033100f);
	float m_RayleighScaleHeightKm = 8.0f;

	glm::vec3 m_MieScattering = glm::vec3(0.003996f);
	float m_MieAbsorption = 0.000444f; // mieExtinction = mieScattering + mieAbsorption
	float m_MieScaleHeightKm = 1.2f;
	float m_MiePhaseG = 0.8f;

	glm::vec3 m_OzoneAbsorption = glm::vec3(0.000650f, 0.001881f, 0.000085f);
	float m_OzoneCenterKm = 25.0f;
	float m_OzoneHalfWidthKm = 15.0f;

	glm::vec3 m_GroundAlbedo = glm::vec3(0.22f, 0.24f, 0.26f);
	float m_BottomRadiusKm = 6360.0f;
	float m_TopRadiusKm = 6460.0f;
	float m_CameraAltitudeKm = 0.1f;
	float m_WorldUnitsPerKm = 100000.0f; // KApp engine scale: 1 world unit = 1 cm (100,000 cm = 1 km)
	float m_MultiScatterFactor = 1.0f;

	// Sun & Sky Radiance
	glm::vec3 m_SunColor = glm::vec3(1.0f, 0.98f, 0.95f);
	float m_SkyLuminanceScale = 8.0f;
	float m_SunDiskAngularRadiusDeg = 0.65f;
	float m_SunDiskIntensity = 40.0f;
	float m_DirectSunIntensity = 3.0f;

	// Aerial Perspective
	bool m_AerialPerspectiveEnable = false;
	float m_AerialMaxDistanceKm = 32.0f;
	float m_AerialDistanceScale = 1.0f;

	// Night Sky & Moon
	glm::vec3 m_NightSkyColor = glm::vec3(0.015f, 0.025f, 0.055f);
	float m_NightSkyIntensity = 1.0f;
	float m_StarIntensity = 1.0f;
	bool m_MoonEnable = true;
	float m_MoonIntensity = 1.0f;
	float m_MoonDirectIntensity = 0.15f;

	// Time of Day & Sun Controls
	bool m_UseTimeOfDay = true;
	bool m_AutoTimeOfDay = false;
	float m_TimeOfDayHours = 10.5f;     // [0, 24)
	float m_TimeOfDaySpeed = 0.5f;      // hours per real second
	float m_LatitudeDeg = 35.0f;        // sun arc tilt
	float m_SunAzimuthDeg = 135.0f;     // compass offset / manual azimuth
	float m_SunElevationDeg = 42.0f;    // manual elevation when m_UseTimeOfDay == false
	bool m_DrivePrimarySun = true;
	bool m_DriveSunColor = true;
	bool m_RealtimeIBLUpdate = true;
	float m_IBLUpdateAngleThresholdDeg = 0.5f;

	// Live resolved sun/moon directions (direction TO sun / moon, Y-up)
	glm::vec3 m_SunDirToLight = glm::vec3(0.4f, 0.7f, 0.5f);
	glm::vec3 m_MoonDirToLight = glm::vec3(-0.4f, -0.7f, -0.5f);
	glm::vec3 m_LastTransmittedSunColor = glm::vec3(1.0f);
	glm::vec3 m_LastCameraPos = glm::vec3(0.0f);

	// Per-instance ToD clock state (reset in Init/UnInit)
	std::chrono::steady_clock::time_point m_LastTickTime{};
	bool m_HasTickTime = false;

	// Tiered change tracking / dirty flags
	bool m_TransmittanceDirty = true;
	bool m_MultiScatterDirty = true;
	bool m_SkyViewDirty = true;
	bool m_AerialDirty = true;
	bool m_IBLCaptureDirty = true;
	uint64_t m_LastTransmittanceHash = 0;
	uint64_t m_LastMultiScatterHash = 0;
	uint64_t m_LastSkyViewHash = 0;
	uint64_t m_LastIBLAppearanceHash = 0;
	uint64_t m_LastAerialHash = 0;
	glm::vec3 m_LastIBLSunDir = glm::vec3(0.0f);
	float m_LastSkyViewCamAltKm = -1.0f;
	glm::vec3 m_LastSkyViewSunDir = glm::vec3(0.0f);
	int m_ActivePreset = ATMO_PRESET_CLEAR_DAY; // -1 = Custom

	bool InitLUTs(IKRenderDevice* device);
	bool InitPipelines(IKRenderDevice* device);
	uint64_t ComputeTransmittanceHash() const;
	uint64_t ComputeMultiScatterHash(uint64_t transmittanceHash) const;
	uint64_t ComputeSkyViewHash(uint64_t multiScatterHash) const;
	uint64_t ComputeIBLAppearanceHash(uint64_t skyViewHash) const;
	uint64_t ComputeAerialHash(uint64_t skyViewHash, const KCamera* camera) const;
	glm::vec3 ComputeDesiredSunDirToLight() const;
	glm::vec3 EvaluateSunTransmittanceCPU(const glm::vec3& dirToSun) const;
	void MarkCustomPreset() { m_ActivePreset = -1; }

public:
	KSkyAtmosphere();
	~KSkyAtmosphere();

	bool Init(IKRenderDevice* renderDevice);
	bool UnInit();
	bool Reload();
	void Resize(uint32_t width, uint32_t height);

	// Called before KLightManager::Update so the single primary sun & CSM receive current-frame ToD direction/color.
	void UpdateSunBeforeLightManager();
	void UpdateSunBeforeLightManager(float deltaTimeSeconds);

	// Called before GI / SSR / DeferredLighting to update LUTs & capture EnvCubeMap + IBL.
	void Update(KRHICommandList& commandList, const KCamera* camera, bool forceIBLRefresh = false);

	// Called in DRS_STATE_SKY to render the physical sky dome + sun disk + night sky.
	bool RenderSky(IKRenderPassPtr renderPass, KRHICommandList& commandList, const KVertexData& vertexData, const KIndexData& indexData);

	// Called right after DeferredLighting (while GBuffer0 is SHADER_READ_ONLY) to composite aerial perspective onto SceneColor.
	void ApplyAerialPerspective(KRHICommandList& commandList, const KCamera* camera);

	void MarkAllDirty();
	void ApplyPreset(ESkyAtmospherePreset preset);

	bool IsInitialized() const { return m_Initialized; }
	int GetActivePreset() const { return m_ActivePreset; }

	// Validated getters & setters (prevents NaN/Inf/out-of-range corruption & keeps preset/dirty invariants coherent)
	bool GetUseTimeOfDay() const { return m_UseTimeOfDay; }
	void SetUseTimeOfDay(bool v);
	bool GetAutoTimeOfDay() const { return m_AutoTimeOfDay; }
	void SetAutoTimeOfDay(bool v) { m_AutoTimeOfDay = v; }
	float GetTimeOfDayHours() const { return m_TimeOfDayHours; }
	void SetTimeOfDayHours(float hours);
	float GetTimeOfDaySpeed() const { return m_TimeOfDaySpeed; }
	void SetTimeOfDaySpeed(float speed);
	float GetLatitudeDeg() const { return m_LatitudeDeg; }
	void SetLatitudeDeg(float deg);
	float GetSunAzimuthDeg() const { return m_SunAzimuthDeg; }
	void SetSunAzimuthDeg(float deg);
	float GetSunElevationDeg() const { return m_SunElevationDeg; }
	void SetSunElevationDeg(float deg);
	bool GetDrivePrimarySun() const { return m_DrivePrimarySun; }
	void SetDrivePrimarySun(bool v) { m_DrivePrimarySun = v; }
	bool GetDriveSunColor() const { return m_DriveSunColor; }
	void SetDriveSunColor(bool v) { m_DriveSunColor = v; }
	bool GetRealtimeIBLUpdate() const { return m_RealtimeIBLUpdate; }
	void SetRealtimeIBLUpdate(bool v) { m_RealtimeIBLUpdate = v; }
	float GetIBLUpdateAngleThresholdDeg() const { return m_IBLUpdateAngleThresholdDeg; }
	void SetIBLUpdateAngleThresholdDeg(float deg);

	const glm::vec3& GetRayleighScattering() const { return m_RayleighScattering; }
	void SetRayleighScattering(const glm::vec3& v);
	float GetRayleighScaleHeightKm() const { return m_RayleighScaleHeightKm; }
	void SetRayleighScaleHeightKm(float km);
	const glm::vec3& GetMieScattering() const { return m_MieScattering; }
	void SetMieScattering(const glm::vec3& v);
	float GetMieAbsorption() const { return m_MieAbsorption; }
	void SetMieAbsorption(float v);
	float GetMieScaleHeightKm() const { return m_MieScaleHeightKm; }
	void SetMieScaleHeightKm(float km);
	float GetMiePhaseG() const { return m_MiePhaseG; }
	void SetMiePhaseG(float g);
	const glm::vec3& GetOzoneAbsorption() const { return m_OzoneAbsorption; }
	void SetOzoneAbsorption(const glm::vec3& v);
	float GetOzoneCenterKm() const { return m_OzoneCenterKm; }
	void SetOzoneCenterKm(float km);
	float GetOzoneHalfWidthKm() const { return m_OzoneHalfWidthKm; }
	void SetOzoneHalfWidthKm(float km);
	const glm::vec3& GetGroundAlbedo() const { return m_GroundAlbedo; }
	void SetGroundAlbedo(const glm::vec3& v);
	float GetBottomRadiusKm() const { return m_BottomRadiusKm; }
	void SetBottomRadiusKm(float km);
	float GetTopRadiusKm() const { return m_TopRadiusKm; }
	void SetTopRadiusKm(float km);
	float GetCameraAltitudeKm() const { return m_CameraAltitudeKm; }
	void SetCameraAltitudeKm(float km);
	float GetWorldUnitsPerKm() const { return m_WorldUnitsPerKm; }
	void SetWorldUnitsPerKm(float units);
	float GetMultiScatterFactor() const { return m_MultiScatterFactor; }
	void SetMultiScatterFactor(float factor);

	const glm::vec3& GetSunColor() const { return m_SunColor; }
	void SetSunColor(const glm::vec3& v);
	float GetSkyLuminanceScale() const { return m_SkyLuminanceScale; }
	void SetSkyLuminanceScale(float scale);
	float GetSunDiskAngularRadiusDeg() const { return m_SunDiskAngularRadiusDeg; }
	void SetSunDiskAngularRadiusDeg(float deg);
	float GetSunDiskIntensity() const { return m_SunDiskIntensity; }
	void SetSunDiskIntensity(float intensity);
	float GetDirectSunIntensity() const { return m_DirectSunIntensity; }
	void SetDirectSunIntensity(float intensity);

	bool GetAerialPerspectiveEnable() const { return m_AerialPerspectiveEnable; }
	void SetAerialPerspectiveEnable(bool enable);
	float GetAerialMaxDistanceKm() const { return m_AerialMaxDistanceKm; }
	void SetAerialMaxDistanceKm(float km);
	float GetAerialDistanceScale() const { return m_AerialDistanceScale; }
	void SetAerialDistanceScale(float scale);

	const glm::vec3& GetNightSkyColor() const { return m_NightSkyColor; }
	void SetNightSkyColor(const glm::vec3& v);
	float GetNightSkyIntensity() const { return m_NightSkyIntensity; }
	void SetNightSkyIntensity(float intensity);
	float GetStarIntensity() const { return m_StarIntensity; }
	void SetStarIntensity(float intensity);
	bool GetMoonEnable() const { return m_MoonEnable; }
	void SetMoonEnable(bool enable);
	float GetMoonIntensity() const { return m_MoonIntensity; }
	void SetMoonIntensity(float intensity);
	float GetMoonDirectIntensity() const { return m_MoonDirectIntensity; }
	void SetMoonDirectIntensity(float intensity);

	const glm::vec3& GetSunDirToLight() const { return m_SunDirToLight; }
	const glm::vec3& GetLastTransmittedSunColor() const { return m_LastTransmittedSunColor; }

	// Read-only LUT / GPU parameter accessors shared with KVolumetricCloud
	KSkyAtmosphereParamsGPU BuildGPUParams(const KCamera* camera) const;
	IKRenderTargetPtr GetTransmittanceLUT() const { return m_TransmittanceLUT; }
	IKRenderTargetPtr GetMultiScatterLUT() const { return m_MultiScatterLUT; }
	IKRenderTargetPtr GetSkyViewLUT() const { return m_SkyViewLUT; }
	IKSamplerPtr GetClampSampler() const { return m_ClampSampler; }
	IKSamplerPtr GetSkyViewSampler() const { return m_SkyViewSampler; }
};
