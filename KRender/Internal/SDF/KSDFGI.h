#pragma once
#include "Interface/IKBuffer.h"
#include "Interface/IKComputePipeline.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKSampler.h"
#include "Internal/Object/KDebugDrawer.h"
#include "Internal/Render/KRHICommandList.h"
#include "Internal/SDF/KGlobalSDFClipmap.h"
#include <array>
#include <cstdint>
#include <vector>

struct KSDFGIUniformGPU
{
	glm::vec4 levelMinAndVoxelSize[KClipmapGrid::MAX_LEVELS];
	glm::vec4 levelMaxAndExtent[KClipmapGrid::MAX_LEVELS];
	glm::ivec4 logicalMinAndDim[KClipmapGrid::MAX_LEVELS];
	glm::uvec4 gridAndFrame;      // x = radDim, y = levelCount, z = frameIndex, w = maxTraceSteps
	glm::uvec4 screenAndHalfSize; // x = fullW, y = fullH, z = halfW, w = halfH
	glm::vec4 traceConfig;        // x = raysPerPixel, y = normalBiasVoxels, z = giIntensity, w = skyIntensity
	glm::vec4 denoiseConfig;      // x = temporalAlpha, y = historyMaxFrames, z = atrousNormalSigma, w = atrousDepthSigma
	glm::vec4 sunDirAndRadAlpha;  // xyz = sunDirToLight, w = radianceTemporalAlpha
	glm::uvec4 debugAndSlice;     // x = debugView, y = sliceLevel, z = sliceAxis, w = historyValid
	glm::vec4 slicePosAndMaxDist; // x = slicePos, y = maxTraceDist, z = multiBounceWeight, w = specMaxLod
	glm::vec4 floodCenter;        // xyz = floodCenter, w = sdfDim
};
static_assert(sizeof(KSDFGIUniformGPU) == 512, "KSDFGIUniformGPU must match GLSL SDFGIUniformUBO");

class KSDFGI
{
public:
	enum DebugView : uint32_t
	{
		DV_OFF = 0,
		DV_INDIRECT_DIFFUSE = 1,
		DV_DENOISED_IRRADIANCE = 2,
		DV_RAW_TRACE = 3,
		DV_CACHE_MISS = 4,
		DV_RADIANCE_SLICE = 5,
		DV_VALID_SLICE = 6,
		DV_COUNT = 7
	};

	static constexpr uint32_t RADIANCE_FACES = 6u;

	KSDFGI();
	~KSDFGI();

	bool Init(KGlobalSDFClipmap* sdfClipmap, uint32_t width, uint32_t height);
	bool ReconfigureFromClipmap();
	void UnInit();
	void Resize(uint32_t width, uint32_t height);

	// Runs after GlobalSDFClipmap::UpdatePostGBuffer, GBuffer BasePass, and CascadedShadowMap::UpdateMask.
	void Execute(KRHICommandList& commandList, const KCamera* camera, uint64_t materialRevision);
	bool DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList);

	void RequestFullRadianceClear();
	void InvalidateTemporalHistory();

	bool IsReady() const { return m_Initialized && m_SDFClipmap && m_SDFClipmap->IsReady(); }
	bool IsActive() const { return IsReady() && m_Enable && m_SDFClipmap->GetEnable(); }

	IKRenderTargetPtr GetFinalMask() const { return m_FinalMask; }
	IKFrameBufferPtr GetRadianceVolume(uint32_t level) const;
	IKFrameBufferPtr GetRawTraceTarget() const { return m_RawTraceTarget ? m_RawTraceTarget->GetFrameBuffer() : nullptr; }
	IKFrameBufferPtr GetCurrentNormalDepthTarget() const
	{
		const uint32_t lastSlot = 1u - m_HistorySlot;
		return m_NormalDepthTargets[lastSlot] ? m_NormalDepthTargets[lastSlot]->GetFrameBuffer() : nullptr;
	}
	IKFrameBufferPtr GetDebugTarget() const { return m_DebugTarget ? m_DebugTarget->GetFrameBuffer() : nullptr; }

	// Controls (exposed to ImGui & tests)
	bool& GetEnable() { return m_Enable; }
	uint32_t& GetDebugView() { return m_DebugView; }
	uint32_t& GetSliceLevel() { return m_SliceLevel; }
	uint32_t& GetSliceAxis() { return m_SliceAxis; }
	float& GetSlicePosition() { return m_SlicePosition; }

	uint32_t& GetRaysPerPixel() { return m_RaysPerPixel; }
	uint32_t& GetMaxTraceSteps() { return m_MaxTraceSteps; }
	uint32_t& GetInjectStride() { return m_InjectStride; }
	uint32_t& GetAtrousPasses() { return m_AtrousPasses; }
	float& GetNormalBiasVoxels() { return m_NormalBiasVoxels; }
	float& GetGIIntensity() { return m_GIIntensity; }
	bool GetBounceDiffuseIBL() const { return m_BounceDiffuseIBL; }
	void SetBounceDiffuseIBL(bool enabled)
	{
		if (enabled != m_BounceDiffuseIBL)
		{
			m_BounceDiffuseIBL = enabled;
			RequestFullRadianceClear();
		}
	}
	bool GetEnableReSTIR() const { return m_EnableReSTIR; }
	void SetEnableReSTIR(bool enabled)
	{
		if (enabled != m_EnableReSTIR)
		{
			m_EnableReSTIR = enabled;
			InvalidateTemporalHistory();
		}
	}
	float& GetSkyIntensity() { return m_SkyIntensity; }
	float& GetRadianceTemporalAlpha() { return m_RadianceTemporalAlpha; }
	float& GetTemporalAlpha() { return m_TemporalAlpha; }
	float& GetHistoryMaxFrames() { return m_HistoryMaxFrames; }
	float& GetAtrousNormalSigma() { return m_AtrousNormalSigma; }
	float& GetAtrousDepthSigma() { return m_AtrousDepthSigma; }
	float& GetAtrousLumaSigma() { return m_AtrousLumaSigma; }

	// Live telemetry
	uint32_t GetDimension() const { return m_Dimension; }
	uint32_t GetRadDimension() const { return m_RadDimension; }
	uint32_t GetLevelCount() const { return m_LevelCount; }
	uint64_t GetRadianceGPUMemoryBytes() const { return m_RadianceGPUMemoryBytes; }
	uint64_t GetScratchGPUMemoryBytes() const { return m_ScratchGPUMemoryBytes; }
	uint32_t GetLastFrameInvalidatedBoxes() const { return m_LastFrameInvalidatedBoxes; }
	uint32_t GetFrameIndex() const { return m_FrameIndex; }

private:
	bool RecreateScreenTargets(uint32_t width, uint32_t height);
	bool BindScreenTargetsToPipelines();
	bool RebuildSDFTracePipelines(uint32_t sdfSlot);
	bool EnsureDebugResources();
	void UpdateUniformBuffer(KRHICommandList& commandList, const glm::vec3& sunDirToLight, bool hasShadowMask, bool allowMultiBounce, bool dynamicReaction);
	void DispatchInvalidate(KRHICommandList& commandList, uint32_t level, const KClipmapIntBox& sdfLogicalBox);

	KGlobalSDFClipmap* m_SDFClipmap = nullptr;
	uint32_t m_FullWidth = 1;
	uint32_t m_FullHeight = 1;
	uint32_t m_HalfWidth = 1;
	uint32_t m_HalfHeight = 1;
	uint32_t m_TraceScale = 2;   // Adaptive downscale: 2x (<=1080p), 3x (1440p), 4x (4K) -> resolution-independent <2ms GI!
	uint32_t m_Dimension = 0;    // SDF clipmap dimension (e.g. 128)
	uint32_t m_RadDimension = 0; // 6-face directional radiance dimension (e.g. 64)
	uint32_t m_RadShift = 1;     // log2(m_Dimension / m_RadDimension) in [1..2]
	uint32_t m_LevelCount = 0;
	bool m_EnvChecked = false;

	// Persistent 6-face directional clipmap radiance volumes (radDim x radDim x (6*radDim), RGBA16F)
	std::vector<IKRenderTargetPtr> m_RadianceVolumes;
	KSamplerRef m_RadianceSampler;
	KSamplerRef m_ScreenPointSampler;

	// Single reusable fixed-point uvec4 atomic accumulator shared sequentially across clipmap levels
	IKStorageBufferPtr m_AccumBuffer;
	IKStorageBufferPtr m_ActiveVoxelListBuffer;
	IKStorageBufferPtr m_ResolveDispatchArgsBuffer;
	IKUniformBufferPtr m_UniformBuffer;

	// Screen-space half-res & full-res targets
	IKRenderTargetPtr m_RawTraceTarget;
	IKRenderTargetPtr m_RawSHDirTarget;                // Half-res L1 SH incident direction from ReSTIR (2.0MB at 4K)
	std::array<IKStorageBufferPtr, 2> m_ReSTIRBuffers; // Ping-pong temporal reservoirs [0/1] (32B/pixel; -16.6MB 4K VRAM vs 3-buffer)
	std::array<IKRenderTargetPtr, 2> m_HistoryTargets;
	std::array<IKRenderTargetPtr, 2> m_SkyVisTargets;
	std::array<IKRenderTargetPtr, 2> m_SHDirTargets;   // Ping-pong temporally stabilized L1 SH direction [0/1]
	std::array<IKRenderTargetPtr, 2> m_NormalDepthTargets;
	std::array<IKRenderTargetPtr, 2> m_AtrousTargets;
	IKRenderTargetPtr m_FinalMask;
	IKRenderTargetPtr m_DebugTarget; // Lazy-allocated only when m_DebugView != DV_OFF (-33.2MB 4K VRAM)
	KRTDebugDrawer m_DebugDrawer;

	// Compute pipelines (pre-bound ping-pong slots -> zero per-frame descriptor rebuilds)
	IKComputePipelinePtr m_InvalidatePipeline;
	IKComputePipelinePtr m_ResetArgsPipeline;
	std::array<IKComputePipelinePtr, 2> m_TraceBoundsPipelines;
	std::array<IKComputePipelinePtr, 2> m_InjectPipelines; // [currSlot] reads PrevHistory[1 - currSlot]
	IKComputePipelinePtr m_ResolvePipeline;
	IKComputePipelinePtr m_RadianceMipPipeline;
	std::array<std::array<IKComputePipelinePtr, 2>, 2> m_DefaultTracePipelines;
	std::array<uint32_t, 2> m_DefaultTraceScale = {};
	std::array<std::array<IKComputePipelinePtr, 2>, 2> m_TracePipelines; // [sdfSlot][currSlot] (fused trace + ReSTIR temporal)
	std::array<std::array<IKComputePipelinePtr, 2>, 2> m_ReSTIRSpatialPipelines; // [sdfSlot][currSlot] (read-only Pairwise MIS)
	std::array<IKComputePipelinePtr, 2> m_TemporalPipelines;
	std::array<IKComputePipelinePtr, 2> m_AtrousFromHistoryPipelines;
	std::array<IKComputePipelinePtr, 2> m_AtrousPingPipelines; // Atrous[0] -> Atrous[1]
	std::array<IKComputePipelinePtr, 2> m_AtrousPongPipelines; // Atrous[1] -> Atrous[0]
	std::array<IKComputePipelinePtr, 2> m_UpsampleFromHistoryPipelines;
	std::array<std::array<IKComputePipelinePtr, 2>, 2> m_UpsampleFromAtrousPipelines; // [atrousSlot][currSlot]
	std::array<IKComputePipelinePtr, 2> m_DebugFromHistoryPipelines;
	std::array<std::array<IKComputePipelinePtr, 2>, 2> m_DebugFromAtrousPipelines; // [atrousSlot][currSlot]

	// Cached bound screen targets to detect Resize/Recreate
	IKFrameBufferPtr m_BoundGBuffer0;
	IKFrameBufferPtr m_BoundGBuffer1;
	IKFrameBufferPtr m_BoundGBuffer2;
	IKFrameBufferPtr m_BoundGBuffer3;
	IKFrameBufferPtr m_BoundGBuffer4;
	IKFrameBufferPtr m_BoundShadowMask;
	IKFrameBufferPtr m_BoundHiZMinBuffer;
	IKSamplerPtr m_BoundHiZSampler;

	// State tracking for cache invalidation
	uint64_t m_LastSDFUpdateSequence = 0;
	uint64_t m_BoundSDFResourceRevision = 0;
	uint64_t m_LastMaterialRevision = 0;
	uint64_t m_LastLightRevision = 0;
	uint32_t m_LastDirLightCount = 0;
	uint32_t m_LastLocalLightCount = 0;
	uint32_t m_AdaptiveRadBoostFrames = 0;
	uint32_t m_DynamicReactionFrames = 0;
	uint64_t m_LastExecutedFrameNum = UINT64_MAX;
	glm::vec3 m_LastSunDirToLight = glm::vec3(0.0f, 1.0f, 0.0f);
	glm::vec3 m_LastCacheClearSunDir = glm::vec3(0.0f, 1.0f, 0.0f);
	bool m_HasLastSunDir = false;
	bool m_NeedFullRadianceClear = true;
	bool m_HistoryValid = false;
	uint32_t m_HistorySlot = 0;
	uint32_t m_FrameIndex = 0;

	uint64_t m_RadianceGPUMemoryBytes = 0;
	uint64_t m_ScratchGPUMemoryBytes = 0;
	uint32_t m_LastFrameInvalidatedBoxes = 0;

	bool m_Initialized = false;
	bool m_Enable = true;
	uint32_t m_DebugView = DV_OFF;
	uint32_t m_SliceLevel = 0;
	uint32_t m_SliceAxis = 1;
	float m_SlicePosition = 0.5f;

	uint32_t m_RaysPerPixel = 4u;
	uint32_t m_MaxTraceSteps = 36u;
	uint32_t m_InjectStride = 2u;
	uint32_t m_AtrousPasses = 4u;
	float m_NormalBiasVoxels = 1.15f;
	float m_GIIntensity = 1.0f;
	bool m_BounceDiffuseIBL = true;
	bool m_EnableReSTIR = true;
	// SDFGI owns ray-traced physical directional sky lighting & macro sky visibility (deferred pass zeroes flat diffuse IBL).
	float m_SkyIntensity = 1.0f;
	float m_RadianceTemporalAlpha = 0.22f;
	float m_TemporalAlpha = 0.055f;
	float m_HistoryMaxFrames = 24.0f;
	float m_AtrousNormalSigma = 12.0f;
	float m_AtrousDepthSigma = 0.02f;
	float m_AtrousLumaSigma = 2.50f;
};
