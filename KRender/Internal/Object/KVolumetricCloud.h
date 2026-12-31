#pragma once

#include "Interface/IKRenderDevice.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKPipeline.h"
#include "Interface/IKComputePipeline.h"
#include "Interface/IKSampler.h"
#include "Interface/IKShader.h"
#include "Internal/Object/KSkyAtmosphere.h"
#include "Internal/Render/KRHICommandList.h"
#include "Publish/KCamera.h"
#include "glm/glm.hpp"
#include <chrono>
#include <cstdint>
#include <vector>

enum EVolumetricCloudQuality : int
{
	CLOUD_QUALITY_LOW = 0,
	CLOUD_QUALITY_MEDIUM = 1, // Default: strict <= 1.2 ms GPU budget at 2K (including CloudShadowMap)
	CLOUD_QUALITY_HIGH = 2,
	CLOUD_QUALITY_COUNT
};

enum EVolumetricCloudPreset : int
{
	CLOUD_PRESET_CUMULUS_HUMILIS = 0,     // 晴空碎积云（大面积留白 + 大小错落的蓬松碎云）
	CLOUD_PRESET_CUMULUS_CONGESTUS,       // 高耸浓积云（立体花椰菜塔云 + 强垂直落差）
	CLOUD_PRESET_CUMULONIMBUS_ANVIL,      // 雷暴积雨云（孤立巨型超级单体 + 顶部平展云砧）
	CLOUD_PRESET_STRATOCUMULUS_STREETS,   // 层积云街（风向对齐波状云带 + 晴空通道）
	CLOUD_PRESET_ALTOCUMULUS_MACKEREL,    // 高积鱼鳞云（中空波纹瓦片云群）
	CLOUD_PRESET_STRATUS_OVERCAST,        // 阴天多层次云（浓淡不均厚云幕 + 银亮透光隙）
	CLOUD_PRESET_HIGH_CIRRUS,             // 高空钩卷云（风切变冰晶丝缕云）
	CLOUD_PRESET_BROKEN_SUNSET_LAYERS,    // 多层晚霞复合云（低空碎积云 + 中空高积云 + 高空卷云）
	CLOUD_PRESET_COUNT,

	// Compatibility aliases
	CLOUD_PRESET_FAIR_WEATHER = CLOUD_PRESET_CUMULUS_HUMILIS,
	CLOUD_PRESET_PARTLY_CLOUDY = CLOUD_PRESET_CUMULUS_CONGESTUS,
	CLOUD_PRESET_DRAMATIC_CUMULUS = CLOUD_PRESET_CUMULONIMBUS_ANVIL,
	CLOUD_PRESET_OVERCAST_STORM = CLOUD_PRESET_STRATUS_OVERCAST,
	CLOUD_PRESET_GOLDEN_FIRE = CLOUD_PRESET_BROKEN_SUNSET_LAYERS
};

enum EVolumetricCloudDebugView : int
{
	CLOUD_DEBUG_FINAL = 0,
	CLOUD_DEBUG_CLOUDS_ONLY,
	CLOUD_DEBUG_TRANSMITTANCE,
	CLOUD_DEBUG_WEATHER_MAP,
	CLOUD_DEBUG_SHADOW_MAP,
	CLOUD_DEBUG_COUNT
};

// Matches Product/Shaders/cloud/cloud_shadow_common.h VolumetricCloudShadowParams byte-for-byte.
struct KVolumetricCloudShadowGPU
{
	glm::vec4 shadowOriginAndInvDiam; // xyz = texel-snapped center (km), w = 1 / (2 * radiusKm)
	glm::vec4 shadowRightAndWu;       // xyz = ortho right axis, w = worldUnitsPerKm
	glm::vec4 shadowUpAndCamAlt;      // xyz = ortho up axis, w = cameraAltitudeKm
	glm::vec4 shadowLightDirAndStr;   // xyz = clamped dir TO primary light, w = effectiveStrength (0 = bypass)
	glm::vec4 shadowParams;           // x = softness, y = contrast, z = minFloor, w = marchSteps
};
static_assert(sizeof(KVolumetricCloudShadowGPU) == 80, "KVolumetricCloudShadowGPU ABI mismatch");

// Matches Product/Shaders/cloud/cloud_common.h VolumetricCloudParams byte-for-byte.
struct KVolumetricCloudParamsGPU
{
	glm::vec4 layerParams;       // x=bottomAltKm, y=topAltKm, z=invThicknessKm, w=planetBottomRadiusKm
	glm::vec4 shapeParams;       // x=coverage, y=cloudType, z=densityScale, w=erosionStrength
	glm::vec4 scaleParams;       // x=weatherScale, y=shapeScale, z=detailScale, w=curlStrength
	glm::vec4 windAndTime;       // xyz=baseWindOffsetKm (x,0,z) + manualOffset, w=elapsedTimeSec
	glm::vec4 windDeltaAndMisc;  // xyz=baseFrameWindDeltaKm, w=anvilFactor
	glm::vec4 morphParams;       // x=heightVariation(0..1), y=billowCrispness(0..1), z=windShearLean(0..2), w=midLayerCoverage(0..1)
	glm::vec4 motionEvolution;   // x=updraftOffsetKm, y=detailMorphOffsetKm, z=curlEvolPhase, w=weatherEvolPhase
	glm::vec4 layerWindOffset;   // xy=midLayerWindUVPhase, zw=cirrusWindUVPhase (exact period-wrapped!)
	glm::vec4 layerWindDelta;    // xy=midFrameWindDeltaKm.xz, zw=cirrusFrameWindDeltaKm.xz
	glm::vec4 motionParams;      // x=windShearSpeedMul, y=updraftStrengthNorm, z=motionTimeScale, w=traceEpochMod32
	glm::vec4 lightingParams;    // x=silverLiningG, y=backScatterG, z=multiScatterAtten, w=multiScatterExt
	glm::vec4 ambientParams;     // x=ambientIntensity, y=powderStrength, z=groundBounceScale, w=wetnessDarkening
	glm::vec4 cirrusParams;      // x=cirrusCoverage, y=cirrusAltKm, z=cirrusScale, w=cirrusDensity
	glm::vec4 marchParams;       // x=maxViewSteps, y=lightSteps, z=maxRayDistKm, w=detailFadeDistKm
	glm::vec4 screenParams;      // x=histW, y=histH, z=traceW, w=traceH
	glm::vec4 fullScreenAndMip;  // x=fullW, y=fullH, z=hiZTraceMip, w=hiZEdgeMip
	glm::vec4 temporalParams;    // x=subpixelIdx(0..3), y=temporalBlend, z=historyValid, w=evolAndParamActivity
	glm::vec4 debugAndMisc;      // x=debugView, y=worldUnitsPerKm, z=cameraAltKm, w=enableFlags
	glm::vec4 prevCamPosAndDt;   // xyz=prevCameraWorldPos, w=frameDtSec
	glm::mat4 unjitteredProjInv; // CPU-precomputed inverse(unjitteredProj)
	glm::mat4 prevUnjitteredProj;// CPU-precomputed previous frame unjitteredProj
};
static_assert(sizeof(KVolumetricCloudParamsGPU) == 432, "KVolumetricCloudParamsGPU ABI mismatch");

// Combined single dynamic UBO block shared by all cloud compute & composite shaders.
struct KVolumetricCloudFrameGPU
{
	KSkyAtmosphereParamsGPU atmo;
	KVolumetricCloudParamsGPU cloud;
	KVolumetricCloudShadowGPU shadow;
};
static_assert(sizeof(KVolumetricCloudFrameGPU) == 704, "KVolumetricCloudFrameGPU ABI mismatch");

class KVolumetricCloud
{
public:
	static constexpr uint32_t SHAPE_NOISE_SIZE = 128;
	static constexpr uint32_t SHAPE_NOISE_MIPS = 2; // mip0=128^3, mip1=64^3 (L2-hot light/shadow march)
	static constexpr uint32_t DETAIL_NOISE_SIZE = 32;
	static constexpr uint32_t CURL_NOISE_SIZE = 128;
	static constexpr uint32_t WEATHER_MAP_SIZE = 512;
	static constexpr uint32_t SHADOW_MAP_SIZE = 512;

protected:
	struct RetiredTargetEntry
	{
		uint64_t retireFrame = 0;
		IKRenderTargetPtr target;
	};

	bool m_Initialized = false;
	bool m_Enable = true;
	bool m_ShapeNoiseDirty = true;
	bool m_DetailNoiseDirty = true;
	bool m_CurlNoiseDirty = true;
	bool m_WeatherDirty = true;
	bool m_HistoryValid = false;
	bool m_ScreenTargetsValid = false;
	bool m_ScreenResourcesDirty = false;
	bool m_SyncCloudsToIBL = true;

	EVolumetricCloudQuality m_Quality = CLOUD_QUALITY_MEDIUM;
	EVolumetricCloudQuality m_PendingQuality = CLOUD_QUALITY_MEDIUM;
	int m_ActivePreset = CLOUD_PRESET_FAIR_WEATHER; // -1 = Custom
	EVolumetricCloudDebugView m_DebugView = CLOUD_DEBUG_FINAL;

	// Viewport & capped internal grid dimensions
	uint32_t m_FullWidth = 1;
	uint32_t m_FullHeight = 1;
	uint32_t m_HistoryWidth = 1;
	uint32_t m_HistoryHeight = 1;
	uint32_t m_TraceWidth = 1;
	uint32_t m_TraceHeight = 1;
	uint32_t m_HistoryWriteIndex = 0;
	uint32_t m_SubpixelFrame = 0;
	uint64_t m_TotalCloudFrames = 0;
	glm::mat4 m_PrevUnjitteredProj = glm::mat4(1.0f);
	glm::vec3 m_PrevCameraWorldPos = glm::vec3(0.0f);
	glm::vec3 m_PrevLightDir = glm::vec3(0.0f, 1.0f, 0.0f);
	uint64_t m_PrevParamHash = 0;
	float m_LastEvolActivity = 0.0f;
	bool m_HasPrevCamera = false;

	// Static procedural GPU noise & shadow targets (FT_STORAGE_IMAGE -> permanently IMAGE_LAYOUT_GENERAL)
	IKRenderTargetPtr m_Shape3D;        // 128^3 RGBA8, 2 mips
	IKRenderTargetPtr m_Detail3D;       // 32^3 RGBA8
	IKRenderTargetPtr m_Curl2D;         // 128^2 RG16F
	IKRenderTargetPtr m_Weather2D;      // 512^2 RGBA8 (R=Cov, G=Type, B=Wet, A=Cirrus)
	IKRenderTargetPtr m_CloudShadowRaw; // 512^2 RG16F (R=transmittance, G=meanAlongLightKm)
	IKRenderTargetPtr m_CloudShadowMap; // 512^2 RG16F (soft-filtered final shadow map; never recreated on Resize)

	// Screen-space dynamic targets (FT_STORAGE_IMAGE -> permanently IMAGE_LAYOUT_GENERAL)
	IKRenderTargetPtr m_TraceColor;       // Quarter-res RGBA16F (rgb=inscatter, a=transmittance)
	IKRenderTargetPtr m_TraceDepth;       // Quarter-res RGBA16F (r=weighted cloud dist km, g=HiZ depth, b=wMidFrac, a=wCirrusFrac)
	IKRenderTargetPtr m_HistoryColor[2];  // Half-res (capped <=1280x720) ping-pong RGBA16F
	IKRenderTargetPtr m_HistoryDepth[2];  // Half-res (capped <=1280x720) ping-pong RGBA16F (r=distKm, g=hiZ, b=layerPack, a=age)

	std::vector<RetiredTargetEntry> m_RetiredTargets;

	// Samplers
	IKSamplerPtr m_RepeatSampler;
	IKSamplerPtr m_RepeatSamplerMip;
	IKSamplerPtr m_ClampSampler;

	// Compute pipelines
	IKComputePipelinePtr m_ShapeNoisePipeline;
	IKComputePipelinePtr m_ShapeNoiseMipPipeline;
	IKComputePipelinePtr m_DetailNoisePipeline;
	IKComputePipelinePtr m_CurlNoisePipeline;
	IKComputePipelinePtr m_WeatherMapPipeline;
	IKComputePipelinePtr m_ShadowMapPipeline;
	IKComputePipelinePtr m_ShadowBlurPipeline;
	IKComputePipelinePtr m_RaymarchPipeline;
	IKComputePipelinePtr m_ReprojectPipeline[2];
	IKComputePipelinePtr m_CaptureCubePipeline;

	// Graphics composite pipeline (runs inside DRS_STATE_SKY with hardware premultiplied blend)
	KShaderRef m_QuadVS;
	KShaderRef m_CompositeFS;
	IKPipelinePtr m_CompositePipeline[2];

	// Cached external HiZ framebuffer pointers to detect resize lazily
	IKFrameBufferPtr m_BoundHiZMin;
	IKFrameBufferPtr m_BoundHiZMax;

	// Cloud artistic & physical parameters
	float m_BottomAltitudeKm = 1.5f;
	float m_TopAltitudeKm = 4.8f;
	float m_Coverage = 0.42f;
	float m_CloudType = 0.68f;
	float m_DensityScale = 0.044f;
	float m_ErosionStrength = 0.46f;
	float m_WeatherScaleKm = 34.0f;
	float m_ShapeScaleKm = 4.4f;
	float m_DetailScaleKm = 0.65f;
	float m_CurlStrength = 0.24f;
	float m_AnvilFactor = 0.25f;
	float m_HeightVariation = 0.85f;    // Breaks uniform flat-ceiling horizon by giving each cloud cluster distinct heights
	float m_BillowCrispness = 0.72f;    // Sculptural cauliflower ridge sharpness vs wispy softness
	float m_WindShearLean = 0.55f;      // Downwind vertical tilt of cumulus towers
	float m_MidLayerCoverage = 0.20f;   // Mid-altitude altocumulus / mackerel cloud sheet coverage
	float m_MacroClumping = 0.70f;      // Weather map macro clustering (large open sky voids vs rich cloud groups)
	int m_WeatherPatternMode = 0;       // Selects bespoke meteorological Weather2D pattern per cloud formation

	// Dynamic cloud motion & evolution (all exposed in ImGui & API; double-precision period-safe accumulators!)
	float m_WindSpeedMps = 18.0f;
	float m_WindAngleDeg = 35.0f;
	bool m_AnimateWind = true;
	float m_MotionTimeScale = 1.0f;       // Master time-lapse / speed multiplier (0..10x)
	float m_UpdraftSpeedMps = 4.0f;       // Vertical convective boil speed (-15..+30 m/s)
	float m_DetailMorphSpeed = 0.65f;     // Internal 3D cauliflower billowing / morphing speed (0..3)
	float m_CurlEvolutionSpeed = 0.50f;   // Animated curl vortex turbulence speed (0..3)
	float m_WeatherEvolutionSpeed = 0.25f;// Macro synoptic cloud birth/dissipation speed (0..2)
	float m_WindShearSpeedMul = 1.35f;    // Upper-shell wind speed multiplier vs cloud base (0.5..3.0)
	float m_WindShearAngleDeg = 22.0f;    // Ekman wind-direction veering with altitude (-90..+90 deg)
	float m_MidLayerWindMul = 1.45f;      // Mid-altitude altocumulus drift multiplier (0..4)
	float m_CirrusWindMul = 1.90f;        // High-altitude cirrus jet-stream multiplier (0..5)
	float m_FixedDeltaTimeSec = 0.0f;     // Optional deterministic dt (>0 overrides steady_clock for tests)
	float m_LastFrameDtSec = 1.0f / 60.0f;

	// Double-precision phase accumulators (eliminates float32 jitter & fmod wrap teleports forever)
	double m_WindOffsetKmX = 0.0;
	double m_WindOffsetKmZ = 0.0;
	double m_MidWindUVX = 0.0;
	double m_MidWindUVZ = 0.0;
	double m_CirrusWindUVX = 0.0;
	double m_CirrusWindUVZ = 0.0;
	double m_UpdraftOffsetKm = 0.0;
	double m_DetailMorphOffsetKm = 0.0;
	double m_CurlEvolutionPhase = 0.0;
	double m_WeatherEvolutionPhase = 0.0;

	glm::vec3 m_WindOffsetKm = glm::vec3(0.0f);
	glm::vec3 m_FrameWindDeltaKm = glm::vec3(0.0f);
	glm::vec2 m_MidFrameWindDeltaKm = glm::vec2(0.0f);
	glm::vec2 m_CirrusFrameWindDeltaKm = glm::vec2(0.0f);
	double m_ElapsedTimeSec = 0.0;
	std::chrono::steady_clock::time_point m_LastTickTime{};
	bool m_HasTickTime = false;
	uint64_t m_LastWindTickFrame = UINT64_MAX;

	// Lighting & multi-scattering
	float m_SilverLiningG = 0.80f;
	float m_BackScatterG = -0.32f;
	float m_MultiScatterAtten = 0.62f;
	float m_MultiScatterExt = 0.45f;
	float m_AmbientIntensity = 1.15f;
	float m_PowderStrength = 0.26f;
	float m_GroundBounceScale = 0.65f;
	float m_WetnessDarkening = 0.22f;

	// High-altitude analytical cirrus layer
	float m_CirrusCoverage = 0.30f;
	float m_CirrusAltitudeKm = 8.8f;
	float m_CirrusScaleKm = 26.0f;
	float m_CirrusDensity = 0.42f;

	// Ground & VolumetricFog Cloud Shadow parameters (Phase 2)
	bool m_CloudShadowEnable = true;
	float m_CloudShadowStrength = 0.80f;
	float m_CloudShadowRadiusKm = 6.0f;
	float m_CloudShadowSoftness = 0.55f;
	float m_CloudShadowContrast = 1.15f;
	float m_CloudShadowMinFloor = 0.16f;
	KVolumetricCloudShadowGPU m_LastShadowGPU{};
	bool m_ShadowUpdatedThisFrame = false;

	// Procedural randomness & seed controls (all exposed to ImGui & API)
	float m_WeatherSeed = 1.0f;
	float m_ShapeNoiseSeed = 1.0f;
	float m_DetailNoiseSeed = 1.0f;
	float m_CurlNoiseSeed = 1.0f;
	float m_DomainWarpStrength = 1.0f;
	float m_ClusterChaos = 0.55f;
	glm::vec2 m_WeatherOffsetKm = glm::vec2(0.0f);
	uint32_t m_RandomRollCounter = 1u;

	// Temporal blending
	float m_TemporalBlend = 0.935f;

	// Last active execution state for Composite()
	bool m_ExecutedThisFrame = false;
	KDynamicConstantBufferUsage m_LastFrameUBOUsage{};
	bool m_HasLastFrameUBO = false;

	bool InitSamplers(IKRenderDevice* device);
	bool InitNoiseTargets(IKRenderDevice* device);
	void ComputeGridDimensions(uint32_t fullW, uint32_t fullH, EVolumetricCloudQuality quality,
		uint32_t& outHistW, uint32_t& outHistH, uint32_t& outTraceW, uint32_t& outTraceH) const;
	bool AllocateScreenTargets(IKRenderDevice* device, uint32_t fullW, uint32_t fullH, EVolumetricCloudQuality quality, bool retireOld);
	bool InitPipelines(IKRenderDevice* device);
	void RebindScreenTargets();
	void SyncExternalHiZBindings(KRHICommandList& commandList);
	void RetireTarget(IKRenderTargetPtr& target);
	bool EnsureScreenResourcesCurrent();
	uint64_t ComputeVisualParamHash() const;
	glm::vec3 ResolveActiveLightDir(const KSkyAtmosphereParamsGPU& atmoGPU) const;
	void TickWindClockOncePerFrame();
	void RequestIBLSync();
	void MarkCustomPreset() { m_ActivePreset = -1; }
	KVolumetricCloudShadowGPU BuildShadowGPUParams(const KCamera* camera, const KSkyAtmosphereParamsGPU& atmoGPU) const;
	KVolumetricCloudShadowGPU BuildShadowGPUParams(const KCamera* camera) const;
	KVolumetricCloudFrameGPU BuildFrameUBO(const KCamera* camera, uint64_t* outParamHash = nullptr, glm::vec3* outActiveLightDir = nullptr) const;

public:
	KVolumetricCloud();
	~KVolumetricCloud();

	bool Init(IKRenderDevice* renderDevice, uint32_t width, uint32_t height);
	bool UnInit();
	bool Reload();
	void Resize(uint32_t width, uint32_t height);
	void DestroyReadyRetiredResources(uint64_t completedFrame);
	void InvalidateHistory();

	// Called in PreGraphics before SkyBox.Update so procedural noises are ready for IBL capture & raymarch.
	void EnsureNoiseGenerated(KRHICommandList& commandList);

	// Called inside KSkyAtmosphere::Update's runIBL path to composite clouds onto EnvCubeMap mip0.
	void CompositeIntoEnvCubeMap(KRHICommandList& commandList, const KCamera* camera);

	// Called in ParallelGraphics BEFORE CascadedShadowMap::UpdateMask so ground shadows, SDFGI & VolumetricFog consume it.
	void UpdateCloudShadowMap(KRHICommandList& commandList, const KCamera* camera);

	// Called in ParallelGraphics (mainView only) after HiZBuffer.Construct().
	void Execute(KRHICommandList& commandList, const KCamera* camera);

	// Called inside DRS_STATE_SKY right after SkyBox.Render() (mainView && DRD_NONE).
	bool Composite(IKRenderPassPtr renderPass, KRHICommandList& commandList);

	// Presets & atmosphere coupling
	void ApplyPreset(EVolumetricCloudPreset preset);
	void OnAtmospherePresetApplied(ESkyAtmospherePreset atmoPreset);

	bool IsInitialized() const { return m_Initialized; }
	bool IsActive() const;
	bool IsCloudShadowActive() const;

	// Shared read-only accessors for CascadedShadowMap::UpdateMask and VolumetricFog::UpdateVoxel
	IKRenderTargetPtr GetCloudShadowTarget() const { return m_CloudShadowMap; }
	IKSamplerPtr GetClampSampler() const { return m_ClampSampler; }
	KVolumetricCloudShadowGPU GetShadowGPUParams() const;

	bool GetEnable() const { return m_Enable; }
	void SetEnable(bool enable);

	EVolumetricCloudQuality GetQuality() const { return m_PendingQuality; }
	void SetQuality(EVolumetricCloudQuality quality);

	int GetActivePreset() const { return m_ActivePreset; }
	EVolumetricCloudDebugView GetDebugView() const { return m_DebugView; }
	void SetDebugView(EVolumetricCloudDebugView view);

	bool GetSyncCloudsToIBL() const { return m_SyncCloudsToIBL; }
	void SetSyncCloudsToIBL(bool enable);

	// Phase 2 Cloud Shadow getters/setters
	bool GetCloudShadowEnable() const { return m_CloudShadowEnable; }
	void SetCloudShadowEnable(bool enable);
	float GetCloudShadowStrength() const { return m_CloudShadowStrength; }
	void SetCloudShadowStrength(float v);
	float GetCloudShadowRadiusKm() const { return m_CloudShadowRadiusKm; }
	void SetCloudShadowRadiusKm(float km);
	float GetCloudShadowSoftness() const { return m_CloudShadowSoftness; }
	void SetCloudShadowSoftness(float v);
	float GetCloudShadowContrast() const { return m_CloudShadowContrast; }
	void SetCloudShadowContrast(float v);
	float GetCloudShadowMinFloor() const { return m_CloudShadowMinFloor; }
	void SetCloudShadowMinFloor(float v);

	// Validated artistic & physical getters/setters
	float GetBottomAltitudeKm() const { return m_BottomAltitudeKm; }
	void SetBottomAltitudeKm(float km);
	float GetTopAltitudeKm() const { return m_TopAltitudeKm; }
	void SetTopAltitudeKm(float km);
	float GetCoverage() const { return m_Coverage; }
	void SetCoverage(float v);
	float GetCloudType() const { return m_CloudType; }
	void SetCloudType(float v);
	float GetDensityScale() const { return m_DensityScale; }
	void SetDensityScale(float v);
	float GetErosionStrength() const { return m_ErosionStrength; }
	void SetErosionStrength(float v);
	float GetWeatherScaleKm() const { return m_WeatherScaleKm; }
	void SetWeatherScaleKm(float km);
	float GetShapeScaleKm() const { return m_ShapeScaleKm; }
	void SetShapeScaleKm(float km);
	float GetDetailScaleKm() const { return m_DetailScaleKm; }
	void SetDetailScaleKm(float km);
	float GetCurlStrength() const { return m_CurlStrength; }
	void SetCurlStrength(float v);
	float GetAnvilFactor() const { return m_AnvilFactor; }
	void SetAnvilFactor(float v);
	float GetHeightVariation() const { return m_HeightVariation; }
	void SetHeightVariation(float v);
	float GetBillowCrispness() const { return m_BillowCrispness; }
	void SetBillowCrispness(float v);
	float GetWindShearLean() const { return m_WindShearLean; }
	void SetWindShearLean(float v);
	float GetMidLayerCoverage() const { return m_MidLayerCoverage; }
	void SetMidLayerCoverage(float v);
	float GetMacroClumping() const { return m_MacroClumping; }
	void SetMacroClumping(float v);
	int GetWeatherPatternMode() const { return m_WeatherPatternMode; }
	void SetWeatherPatternMode(int mode);

	float GetWindSpeedMps() const { return m_WindSpeedMps; }
	void SetWindSpeedMps(float mps);
	float GetWindAngleDeg() const { return m_WindAngleDeg; }
	void SetWindAngleDeg(float deg);
	bool GetAnimateWind() const { return m_AnimateWind; }
	void SetAnimateWind(bool animate);
	float GetMotionTimeScale() const { return m_MotionTimeScale; }
	void SetMotionTimeScale(float v);
	float GetUpdraftSpeedMps() const { return m_UpdraftSpeedMps; }
	void SetUpdraftSpeedMps(float mps);
	float GetDetailMorphSpeed() const { return m_DetailMorphSpeed; }
	void SetDetailMorphSpeed(float v);
	float GetCurlEvolutionSpeed() const { return m_CurlEvolutionSpeed; }
	void SetCurlEvolutionSpeed(float v);
	float GetWeatherEvolutionSpeed() const { return m_WeatherEvolutionSpeed; }
	void SetWeatherEvolutionSpeed(float v);
	float GetWindShearSpeedMul() const { return m_WindShearSpeedMul; }
	void SetWindShearSpeedMul(float v);
	float GetWindShearAngleDeg() const { return m_WindShearAngleDeg; }
	void SetWindShearAngleDeg(float deg);
	float GetMidLayerWindMul() const { return m_MidLayerWindMul; }
	void SetMidLayerWindMul(float v);
	float GetCirrusWindMul() const { return m_CirrusWindMul; }
	void SetCirrusWindMul(float v);
	float GetFixedDeltaTimeSec() const { return m_FixedDeltaTimeSec; }
	void SetFixedDeltaTimeSec(float dtSec);

	float GetSilverLiningG() const { return m_SilverLiningG; }
	void SetSilverLiningG(float g);
	float GetBackScatterG() const { return m_BackScatterG; }
	void SetBackScatterG(float g);
	float GetMultiScatterAtten() const { return m_MultiScatterAtten; }
	void SetMultiScatterAtten(float v);
	float GetMultiScatterExt() const { return m_MultiScatterExt; }
	void SetMultiScatterExt(float v);
	float GetAmbientIntensity() const { return m_AmbientIntensity; }
	void SetAmbientIntensity(float v);
	float GetPowderStrength() const { return m_PowderStrength; }
	void SetPowderStrength(float v);
	float GetGroundBounceScale() const { return m_GroundBounceScale; }
	void SetGroundBounceScale(float v);
	float GetWetnessDarkening() const { return m_WetnessDarkening; }
	void SetWetnessDarkening(float v);

	float GetCirrusCoverage() const { return m_CirrusCoverage; }
	void SetCirrusCoverage(float v);
	float GetCirrusAltitudeKm() const { return m_CirrusAltitudeKm; }
	void SetCirrusAltitudeKm(float km);
	float GetCirrusScaleKm() const { return m_CirrusScaleKm; }
	void SetCirrusScaleKm(float km);
	float GetCirrusDensity() const { return m_CirrusDensity; }
	void SetCirrusDensity(float v);

	float GetWeatherSeed() const { return m_WeatherSeed; }
	void SetWeatherSeed(float seed);
	float GetShapeNoiseSeed() const { return m_ShapeNoiseSeed; }
	void SetShapeNoiseSeed(float seed);
	float GetDetailNoiseSeed() const { return m_DetailNoiseSeed; }
	void SetDetailNoiseSeed(float seed);
	float GetCurlNoiseSeed() const { return m_CurlNoiseSeed; }
	void SetCurlNoiseSeed(float seed);
	float GetDomainWarpStrength() const { return m_DomainWarpStrength; }
	void SetDomainWarpStrength(float v);
	float GetClusterChaos() const { return m_ClusterChaos; }
	void SetClusterChaos(float v);
	glm::vec2 GetWeatherOffsetKm() const { return m_WeatherOffsetKm; }
	void SetWeatherOffsetKm(const glm::vec2& offsetKm);
	void RandomizeSeeds();
	void ResetRandomDefaults();
	float GetTemporalBlend() const { return m_TemporalBlend; }
	void SetTemporalBlend(float blend);

	uint32_t GetHistoryWidth() const { return m_HistoryWidth; }
	uint32_t GetHistoryHeight() const { return m_HistoryHeight; }
	uint32_t GetTraceWidth() const { return m_TraceWidth; }
	uint32_t GetTraceHeight() const { return m_TraceHeight; }
};
