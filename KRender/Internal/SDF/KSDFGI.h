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
	glm::uvec4 gridAndFrame;      // x = dim, y = levelCount, z = frameIndex, w = maxTraceSteps
	glm::uvec4 screenAndHalfSize; // x = fullW, y = fullH, z = halfW, w = halfH
	glm::vec4 traceConfig;        // x = raysPerPixel, y = normalBiasVoxels, z = giIntensity, w = skyIntensity
	glm::vec4 denoiseConfig;      // x = temporalAlpha, y = historyMaxFrames, z = atrousNormalSigma, w = atrousDepthSigma
	glm::vec4 sunDirAndRadAlpha;  // xyz = sunDirToLight, w = radianceTemporalAlpha
	glm::uvec4 debugAndSlice;     // x = debugView, y = sliceLevel, z = sliceAxis, w = historyValid
	glm::vec4 slicePosAndMaxDist; // x = slicePos, y = maxTraceDist, z = diffuse IBL bounce weight, w = reserved
	glm::vec4 floodCenter;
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

	KSDFGI();
	~KSDFGI();

	bool Init(KGlobalSDFClipmap* sdfClipmap, uint32_t width, uint32_t height);
	void UnInit();
	void Resize(uint32_t width, uint32_t height);

	// Runs after GlobalSDFClipmap::Update, GBuffer BasePass, and CascadedShadowMap::UpdateMask.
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
	float& GetSkyIntensity() { return m_SkyIntensity; }
	float& GetRadianceTemporalAlpha() { return m_RadianceTemporalAlpha; }
	float& GetTemporalAlpha() { return m_TemporalAlpha; }
	float& GetHistoryMaxFrames() { return m_HistoryMaxFrames; }
	float& GetAtrousNormalSigma() { return m_AtrousNormalSigma; }
	float& GetAtrousDepthSigma() { return m_AtrousDepthSigma; }
	float& GetAtrousLumaSigma() { return m_AtrousLumaSigma; }

	// Live telemetry
	uint64_t GetRadianceGPUMemoryBytes() const { return m_RadianceGPUMemoryBytes; }
	uint64_t GetScratchGPUMemoryBytes() const { return m_ScratchGPUMemoryBytes; }
	uint32_t GetLastFrameInvalidatedBoxes() const { return m_LastFrameInvalidatedBoxes; }
	uint32_t GetFrameIndex() const { return m_FrameIndex; }

private:
	bool RecreateScreenTargets(uint32_t width, uint32_t height);
	bool BindScreenTargetsToPipelines();
	bool EnsureTraceSlot1Pipelines();
	void UpdateUniformBuffer(KRHICommandList& commandList, const glm::vec3& sunDirToLight);
	void DispatchInvalidate(KRHICommandList& commandList, uint32_t level, const KClipmapIntBox& logicalBox);

	KGlobalSDFClipmap* m_SDFClipmap = nullptr;
	uint32_t m_FullWidth = 1;
	uint32_t m_FullHeight = 1;
	uint32_t m_HalfWidth = 1;
	uint32_t m_HalfHeight = 1;
	uint32_t m_Dimension = 0;
	uint32_t m_LevelCount = 0;

	// Persistent clipmap radiance volumes (RGBA16F, RGB = linear HDR direct diffuse + emissive, A = 0/1 valid)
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
	std::array<IKRenderTargetPtr, 2> m_HistoryTargets;
	std::array<IKRenderTargetPtr, 2> m_NormalDepthTargets;
	std::array<IKRenderTargetPtr, 2> m_AtrousTargets;
	IKRenderTargetPtr m_FinalMask;
	IKRenderTargetPtr m_DebugTarget;
	KRTDebugDrawer m_DebugDrawer;

	// Compute pipelines (pre-bound ping-pong slots -> zero per-frame descriptor rebuilds)
	IKComputePipelinePtr m_InvalidatePipeline;
	IKComputePipelinePtr m_ResetArgsPipeline;
	std::array<IKComputePipelinePtr, 2> m_TraceBoundsPipelines;
	IKComputePipelinePtr m_InjectPipeline;
	IKComputePipelinePtr m_ResolvePipeline;
	std::array<std::array<IKComputePipelinePtr, 2>, 2> m_TracePipelines; // [sdfSlot][currND]
	std::array<IKComputePipelinePtr, 2> m_TemporalPipelines;
	std::array<IKComputePipelinePtr, 2> m_AtrousFromHistoryPipelines;
	std::array<IKComputePipelinePtr, 2> m_AtrousPingPipelines; // Atrous[0] -> Atrous[1]
	std::array<IKComputePipelinePtr, 2> m_AtrousPongPipelines; // Atrous[1] -> Atrous[0]
	std::array<IKComputePipelinePtr, 2> m_UpsampleFromHistoryPipelines;
	std::array<std::array<IKComputePipelinePtr, 2>, 2> m_UpsampleFromAtrousPipelines; // [atrousSlot][currND]

	// Cached bound GBuffer pointers to detect Resize/Recreate
	IKFrameBufferPtr m_BoundGBuffer0;
	IKFrameBufferPtr m_BoundGBuffer1;
	IKFrameBufferPtr m_BoundGBuffer2;
	IKFrameBufferPtr m_BoundGBuffer3;
	IKFrameBufferPtr m_BoundGBuffer4;
	IKFrameBufferPtr m_BoundShadowMask;

	// State tracking for cache invalidation
	uint64_t m_LastSDFUpdateSequence = 0;
	uint64_t m_BoundSDFResourceRevision = 0;
	uint64_t m_LastMaterialRevision = 0;
	uint64_t m_LastLightRevision = 0;
	uint64_t m_LastExecutedFrameNum = UINT64_MAX;
	glm::vec3 m_LastSunDirToLight = glm::vec3(0.0f, 1.0f, 0.0f);
	bool m_HasLastSunDir = false;
	bool m_NeedFullRadianceClear = true;
	bool m_HistoryValid = false;
	uint32_t m_HistorySlot = 0;
	uint32_t m_FrameIndex = 0;

	uint64_t m_RadianceGPUMemoryBytes = 0;
	uint64_t m_ScratchGPUMemoryBytes = 0;
	uint32_t m_LastFrameInvalidatedBoxes = 0;

	bool m_Initialized = false;
	bool m_Enable = true; // Active by default when GlobalSDF is ready; toggleable live vs VCT Clipmap in ImGui
	uint32_t m_DebugView = DV_OFF;
	uint32_t m_SliceLevel = 0;
	uint32_t m_SliceAxis = 1;
	float m_SlicePosition = 0.5f;

	uint32_t m_RaysPerPixel = 4u;
	uint32_t m_MaxTraceSteps = 64u;
	uint32_t m_InjectStride = 1u;
	uint32_t m_AtrousPasses = 4u;
	float m_NormalBiasVoxels = 1.15f;
	float m_GIIntensity = 1.0f;
	bool m_BounceDiffuseIBL = true;
	// Deferred lighting already applies Sky IBL (IBL_FACTOR * kD * diffuseIrradiance * albedo);
	// default skyIntensity = 0.0 avoids double-counting sky and keeps MeshSDF vs GBufferFlood aligned.
	float m_SkyIntensity = 0.0f;
	float m_RadianceTemporalAlpha = 1.0f;
	float m_TemporalAlpha = 0.10f;
	float m_HistoryMaxFrames = 16.0f;
	float m_AtrousNormalSigma = 64.0f;
	float m_AtrousDepthSigma = 0.02f;
	float m_AtrousLumaSigma = 2.50f;
};
