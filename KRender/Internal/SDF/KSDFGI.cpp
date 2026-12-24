#include "KSDFGI.h"
#include "Internal/KConstantGlobal.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Interface/IKLog.h"
#include "KBase/Publish/KMath.h"
#include <algorithm>
#include <cmath>
#include <string>

namespace
{
	struct SDFGIInvalidateParamsGPU
	{
		glm::ivec4 logicalMinAndDim;
		glm::ivec4 boxExtentAndLevel;
	};
	static_assert(sizeof(SDFGIInvalidateParamsGPU) == 32, "SDFGIInvalidateParamsGPU mismatch");

	struct SDFGIInjectParamsGPU
	{
		glm::uvec4 levelStridePhase;
	};
	static_assert(sizeof(SDFGIInjectParamsGPU) == 16, "SDFGIInjectParamsGPU mismatch");

	struct SDFGIResolveParamsGPU
	{
		glm::uvec4 dimAndLevel;
		glm::vec4 blendParams;
	};
	static_assert(sizeof(SDFGIResolveParamsGPU) == 32, "SDFGIResolveParamsGPU mismatch");

	struct SDFGIAtrousParamsGPU
	{
		glm::uvec4 sizeAndStep;
		glm::vec4 sigmas;
	};
	static_assert(sizeof(SDFGIAtrousParamsGPU) == 32, "SDFGIAtrousParamsGPU mismatch");

	bool InitTraceBounds(IKComputePipelinePtr& pipeline, const KShaderCompileEnvironment& env,
		const std::vector<IKFrameBufferPtr>& volumes, const std::vector<IKSamplerPtr>& samplers,
		IKUniformBufferPtr query, IKUniformBufferPtr grid, IKStorageBufferPtr args)
	{
		SAFE_UNINIT(pipeline);
		if (!KRenderGlobal::RenderDevice->CreateComputePipeline(pipeline))
		{
			return false;
		}
		pipeline->BindSamplers(0, volumes, samplers, false);
		pipeline->BindUniformBuffer(1, query);
		pipeline->BindUniformBuffer(2, grid);
		pipeline->BindStorageBuffer(3, args, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, false);
		if (!pipeline->Init("sdf/sdfgi_trace_bounds.comp", env, false))
		{
			SAFE_UNINIT(pipeline);
			return false;
		}
		return true;
	}
}

KSDFGI::KSDFGI() = default;

KSDFGI::~KSDFGI()
{
	UnInit();
}

bool KSDFGI::Init(KGlobalSDFClipmap* sdfClipmap, uint32_t width, uint32_t height)
{
	UnInit();

	if (!sdfClipmap || !sdfClipmap->IsReady() || !KRenderGlobal::RenderDevice)
	{
		return false;
	}

	m_SDFClipmap = sdfClipmap;
	const KClipmapGrid& grid = m_SDFClipmap->GetGrid();
	m_Dimension = grid.GetDimension();
	m_LevelCount = grid.GetLevelCount();
	if (m_Dimension == 0 || m_LevelCount == 0 || m_LevelCount > KClipmapGrid::MAX_LEVELS)
	{
		UnInit();
		return false;
	}

	KSamplerDescription radSamplerDesc;
	radSamplerDesc.minFilter = radSamplerDesc.magFilter = FM_LINEAR;
	radSamplerDesc.addressU = radSamplerDesc.addressV = radSamplerDesc.addressW = AM_REPEAT;
	if (!KRenderGlobal::SamplerManager.Acquire(radSamplerDesc, m_RadianceSampler))
	{
		UnInit();
		return false;
	}

	KSamplerDescription pointDesc;
	pointDesc.minFilter = pointDesc.magFilter = FM_NEAREST;
	pointDesc.addressU = pointDesc.addressV = pointDesc.addressW = AM_CLAMP_TO_EDGE;
	if (!KRenderGlobal::SamplerManager.Acquire(pointDesc, m_ScreenPointSampler))
	{
		UnInit();
		return false;
	}

	m_RadianceVolumes.resize(m_LevelCount);
	std::vector<IKFrameBufferPtr> radImages(m_LevelCount);
	std::vector<IKSamplerPtr> radSamplers(m_LevelCount, *m_RadianceSampler);
	m_RadianceGPUMemoryBytes = 0;

	for (uint32_t level = 0; level < m_LevelCount; ++level)
	{
		if (!KRenderGlobal::RenderDevice->CreateRenderTarget(m_RadianceVolumes[level]) ||
			!m_RadianceVolumes[level]->InitFromStorage3D(m_Dimension, m_Dimension, m_Dimension, 1, PF_R16G16B16A16_FLOAT))
		{
			UnInit();
			return false;
		}
		radImages[level] = m_RadianceVolumes[level]->GetFrameBuffer();
		radImages[level]->SetDebugName(("SDFGI_Radiance_L" + std::to_string(level)).c_str());
		m_RadianceGPUMemoryBytes += uint64_t(m_Dimension) * m_Dimension * m_Dimension * sizeof(uint16_t) * 4u;
	}

	// Single reusable fixed-point uvec4 atomic accumulator (zero-initialized once; cleared inline during Resolve).
	const size_t voxelCount = size_t(m_Dimension) * size_t(m_Dimension) * size_t(m_Dimension);
	std::vector<glm::uvec4> zeros(voxelCount, glm::uvec4(0u));
	if (!KRenderGlobal::RenderDevice->CreateStorageBuffer(m_AccumBuffer) ||
		!m_AccumBuffer->InitMemory(zeros.size() * sizeof(glm::uvec4), zeros.data()) ||
		!m_AccumBuffer->InitDevice(false, false, true))
	{
		UnInit();
		return false;
	}
	m_AccumBuffer->SetDebugName("SDFGI_AccumBuffer");

	// Size ActiveVoxelList to dim^3 so it can mathematically never overflow (eliminates uncleared zombie voxels in m_AccumBuffer).
	const size_t maxActiveVoxels = voxelCount;
	if (!KRenderGlobal::RenderDevice->CreateStorageBuffer(m_ActiveVoxelListBuffer) ||
		!m_ActiveVoxelListBuffer->InitMemory(maxActiveVoxels * sizeof(uint32_t), nullptr) ||
		!m_ActiveVoxelListBuffer->InitDevice(false, false, true))
	{
		UnInit();
		return false;
	}
	m_ActiveVoxelListBuffer->SetDebugName("SDFGI_ActiveVoxelList");

	// Indirect arguments followed by per-level min/max bounds for the trace pass.
	std::array<glm::uvec4, 3 * KClipmapGrid::MAX_LEVELS> initArgs{};
	for (auto& a : initArgs) a = glm::uvec4(0u, 1u, 1u, 0u);
	if (!KRenderGlobal::RenderDevice->CreateStorageBuffer(m_ResolveDispatchArgsBuffer) ||
		!m_ResolveDispatchArgsBuffer->InitMemory(sizeof(initArgs), initArgs.data()) ||
		!m_ResolveDispatchArgsBuffer->InitDevice(true, false, true))
	{
		UnInit();
		return false;
	}
	m_ResolveDispatchArgsBuffer->SetDebugName("SDFGI_ResolveDispatchArgs");

	m_ScratchGPUMemoryBytes = uint64_t(zeros.size()) * sizeof(glm::uvec4) + maxActiveVoxels * sizeof(uint32_t) + sizeof(initArgs);

	KSDFGIUniformGPU initUbo{};
	if (!KRenderGlobal::RenderDevice->CreateUniformBuffer(m_UniformBuffer) ||
		!m_UniformBuffer->InitMemory(sizeof(KSDFGIUniformGPU), &initUbo) ||
		!m_UniformBuffer->InitDevice(false))
	{
		UnInit();
		return false;
	}
	m_UniformBuffer->SetDebugName("SDFGI_UniformUBO");

	if (!RecreateScreenTargets(width, height))
	{
		UnInit();
		return false;
	}

	auto* device = KRenderGlobal::RenderDevice;
	bool ok = device->CreateComputePipeline(m_InvalidatePipeline) &&
		device->CreateComputePipeline(m_ResetArgsPipeline) &&
		device->CreateComputePipeline(m_InjectPipeline) &&
		device->CreateComputePipeline(m_ResolvePipeline);
	for (uint32_t i = 0; i < 2; ++i)
	{
		ok = ok &&
			device->CreateComputePipeline(m_TracePipelines[0][i]) &&
			device->CreateComputePipeline(m_TemporalPipelines[i]) &&
			device->CreateComputePipeline(m_AtrousFromHistoryPipelines[i]) &&
			device->CreateComputePipeline(m_AtrousPingPipelines[i]) &&
			device->CreateComputePipeline(m_AtrousPongPipelines[i]) &&
			device->CreateComputePipeline(m_UpsampleFromHistoryPipelines[i]) &&
			device->CreateComputePipeline(m_UpsampleFromAtrousPipelines[0][i]) &&
			device->CreateComputePipeline(m_UpsampleFromAtrousPipelines[1][i]);
	}
	if (!ok)
	{
		UnInit();
		return false;
	}

	KShaderCompileEnvironment env;
	env.enableSourceDebug = false;
	env.macros.push_back({ "SDF_CLIPMAP_LEVEL_COUNT", std::to_string(m_LevelCount) });
	env.macros.push_back({ "SDFGI_CLIPMAP_LEVEL_COUNT", std::to_string(m_LevelCount) });

	// 1. Invalidate pipeline
	m_InvalidatePipeline->BindStorageImages(0, radImages, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_InvalidatePipeline->BindDynamicUniformBuffer(1);

	// 1b. Reset resolve indirect dispatch args
	m_ResetArgsPipeline->BindStorageBuffer(0, m_ResolveDispatchArgsBuffer, COMPUTE_RESOURCE_OUT, false);

	// 2. Inject pipeline
	m_InjectPipeline->BindUniformBuffer(5, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
	m_InjectPipeline->BindUniformBuffer(6, m_UniformBuffer);
	m_InjectPipeline->BindDynamicUniformBuffer(7);
	m_InjectPipeline->BindStorageBuffer(8, m_AccumBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, false);
	m_InjectPipeline->BindStorageBuffer(9, m_ActiveVoxelListBuffer, COMPUTE_RESOURCE_OUT, false);
	m_InjectPipeline->BindStorageBuffer(10, m_ResolveDispatchArgsBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, false);
	m_InjectPipeline->BindSampler(11, KRenderGlobal::CubeMap.GetDiffuseIrradiance()->GetFrameBuffer(),
		KRenderGlobal::CubeMap.GetDiffuseIrradianceSampler(), false);
	if (KRenderGlobal::LightManager.IsInitialized() &&
		KRenderGlobal::LightManager.GetShadowAtlasTarget() &&
		KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer())
	{
		m_InjectPipeline->BindStorageBuffer(12, KRenderGlobal::LightManager.GetLightDataBuffer(), COMPUTE_RESOURCE_IN, true);
		m_InjectPipeline->BindStorageBuffer(13, KRenderGlobal::LightManager.GetShadowAtlasDataBuffer(), COMPUTE_RESOURCE_IN, true);
		m_InjectPipeline->BindSampler(14, KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer(),
			KRenderGlobal::LightManager.GetShadowAtlasSampler(), false);
		m_InjectPipeline->BindStorageBuffer(15, KRenderGlobal::LightManager.GetClusterLightGridBuffer(), COMPUTE_RESOURCE_IN, false);
		m_InjectPipeline->BindStorageBuffer(16, KRenderGlobal::LightManager.GetClusterLightIndicesBuffer(), COMPUTE_RESOURCE_IN, false);
	}

	// 3. Resolve pipeline (indirect over active voxels only)
	m_ResolvePipeline->BindStorageBuffer(0, m_AccumBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, false);
	m_ResolvePipeline->BindStorageImages(1, radImages, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_ResolvePipeline->BindDynamicUniformBuffer(2);
	m_ResolvePipeline->BindStorageBuffer(3, m_ActiveVoxelListBuffer, COMPUTE_RESOURCE_IN, false);
	m_ResolvePipeline->BindStorageBuffer(4, m_ResolveDispatchArgsBuffer, COMPUTE_RESOURCE_IN, false);

	// 4. Trace pipelines (ping-pong NormalDepth[0/1], static SDF slot 0; slot 1 lazily created when Flood activates)
	std::vector<IKFrameBufferPtr> sdfVolumes = m_SDFClipmap->GetSDFVolumesSlot(0u);
	std::vector<IKSamplerPtr> sdfSamplers(m_LevelCount, m_SDFClipmap->GetVolumeSampler());
	if (!InitTraceBounds(m_TraceBoundsPipelines[0], env, sdfVolumes, sdfSamplers,
		m_SDFClipmap->GetQueryUniformBuffer(), m_UniformBuffer, m_ResolveDispatchArgsBuffer))
	{
		UnInit();
		return false;
	}

	for (uint32_t i = 0; i < 2; ++i)
	{
		m_TracePipelines[0][i]->BindStorageBuffer(9, m_ResolveDispatchArgsBuffer, COMPUTE_RESOURCE_IN, false);
		m_TracePipelines[0][i]->BindSamplers(0, sdfVolumes, sdfSamplers, false);
		m_TracePipelines[0][i]->BindUniformBuffer(1, m_SDFClipmap->GetQueryUniformBuffer());
		m_TracePipelines[0][i]->BindSamplers(2, radImages, radSamplers, false);
		m_TracePipelines[0][i]->BindUniformBuffer(3, m_UniformBuffer);
		m_TracePipelines[0][i]->BindSampler(5,
			KRenderGlobal::CubeMap.GetDiffuseIrradiance()->GetFrameBuffer(),
			KRenderGlobal::CubeMap.GetDiffuseIrradianceSampler(), false);
		m_TracePipelines[0][i]->BindUniformBuffer(6, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
	}

	// 5. Temporal pipelines
	for (uint32_t i = 0; i < 2; ++i)
	{
		m_TemporalPipelines[i]->BindUniformBuffer(5, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
		m_TemporalPipelines[i]->BindUniformBuffer(6, m_UniformBuffer);
	}

	// 6. A-Trous pipelines
	for (uint32_t i = 0; i < 2; ++i)
	{
		m_AtrousFromHistoryPipelines[i]->BindDynamicUniformBuffer(2);
		m_AtrousPingPipelines[i]->BindDynamicUniformBuffer(2);
		m_AtrousPongPipelines[i]->BindDynamicUniformBuffer(2);
	}

	// 7. Upsample pipelines
	for (uint32_t i = 0; i < 2; ++i)
	{
		m_UpsampleFromHistoryPipelines[i]->BindSamplers(5, radImages, radSamplers, false);
		m_UpsampleFromHistoryPipelines[i]->BindUniformBuffer(6, m_UniformBuffer);
		for (uint32_t aSlot = 0; aSlot < 2; ++aSlot)
		{
			m_UpsampleFromAtrousPipelines[aSlot][i]->BindSamplers(5, radImages, radSamplers, false);
			m_UpsampleFromAtrousPipelines[aSlot][i]->BindUniformBuffer(6, m_UniformBuffer);
		}
	}

	// Bind screen targets & GBuffer before compiling pipelines
	if (!BindScreenTargetsToPipelines())
	{
		UnInit();
		return false;
	}

	if (!m_InvalidatePipeline->Init("sdf/sdfgi_invalidate.comp", env, false) ||
		!m_ResetArgsPipeline->Init("sdf/sdfgi_reset_args.comp", env, false) ||
		!m_InjectPipeline->Init("sdf/sdfgi_inject.comp", env, false) ||
		!m_ResolvePipeline->Init("sdf/sdfgi_resolve.comp", env, false))
	{
		UnInit();
		return false;
	}
	m_InvalidatePipeline->SetDebugName("SDFGI_Invalidate");
	m_ResetArgsPipeline->SetDebugName("SDFGI_ResetArgs");
	m_InjectPipeline->SetDebugName("SDFGI_Inject");
	m_ResolvePipeline->SetDebugName("SDFGI_Resolve");

	for (uint32_t i = 0; i < 2; ++i)
	{
		if (!m_TracePipelines[0][i]->Init("sdf/sdfgi_trace.comp", env, false) ||
			!m_TemporalPipelines[i]->Init("sdf/sdfgi_temporal.comp", env, false) ||
			!m_AtrousFromHistoryPipelines[i]->Init("sdf/sdfgi_atrous.comp", env, false) ||
			!m_AtrousPingPipelines[i]->Init("sdf/sdfgi_atrous.comp", env, false) ||
			!m_AtrousPongPipelines[i]->Init("sdf/sdfgi_atrous.comp", env, false) ||
			!m_UpsampleFromHistoryPipelines[i]->Init("sdf/sdfgi_upsample.comp", env, false) ||
			!m_UpsampleFromAtrousPipelines[0][i]->Init("sdf/sdfgi_upsample.comp", env, false) ||
			!m_UpsampleFromAtrousPipelines[1][i]->Init("sdf/sdfgi_upsample.comp", env, false))
		{
			UnInit();
			return false;
		}
		m_TracePipelines[0][i]->SetDebugName(("SDFGI_Trace_S0_" + std::to_string(i)).c_str());
		m_TemporalPipelines[i]->SetDebugName(("SDFGI_Temporal_" + std::to_string(i)).c_str());
		m_AtrousFromHistoryPipelines[i]->SetDebugName(("SDFGI_AtrousHist_" + std::to_string(i)).c_str());
		m_AtrousPingPipelines[i]->SetDebugName(("SDFGI_AtrousPing_" + std::to_string(i)).c_str());
		m_AtrousPongPipelines[i]->SetDebugName(("SDFGI_AtrousPong_" + std::to_string(i)).c_str());
		m_UpsampleFromHistoryPipelines[i]->SetDebugName(("SDFGI_UpsampleHist_" + std::to_string(i)).c_str());
		m_UpsampleFromAtrousPipelines[0][i]->SetDebugName(("SDFGI_UpsampleA0_" + std::to_string(i)).c_str());
		m_UpsampleFromAtrousPipelines[1][i]->SetDebugName(("SDFGI_UpsampleA1_" + std::to_string(i)).c_str());
	}

	m_BoundSDFResourceRevision = m_SDFClipmap->GetSDFResourceRevision();
	if (m_SDFClipmap->HasFloodResources())
	{
		if (!EnsureTraceSlot1Pipelines())
		{
			UnInit();
			return false;
		}
	}

	m_NeedFullRadianceClear = true;
	m_HistoryValid = false;
	m_HistorySlot = 0;
	m_FrameIndex = 0;
	m_HasLastSunDir = false;
	m_LastSDFUpdateSequence = 0;
	m_LastMaterialRevision = 0;
	m_LastLightRevision = 0;
	m_Initialized = true;
	return true;
}

bool KSDFGI::EnsureTraceSlot1Pipelines()
{
	if (!m_SDFClipmap || !m_SDFClipmap->HasFloodResources() || !KRenderGlobal::RenderDevice)
	{
		return false;
	}
	if (!m_RawTraceTarget || !m_NormalDepthTargets[0] || !m_NormalDepthTargets[1] || !m_BoundGBuffer0)
	{
		return false;
	}

	std::vector<IKFrameBufferPtr> sdfSlot1 = m_SDFClipmap->GetSDFVolumesSlot(1u);
	if (sdfSlot1.size() != m_LevelCount)
	{
		return false;
	}
	std::vector<IKSamplerPtr> sdfSamplers(m_LevelCount, m_SDFClipmap->GetVolumeSampler());
	std::vector<IKFrameBufferPtr> radImages(m_LevelCount);
	std::vector<IKSamplerPtr> radSamplers(m_LevelCount, *m_RadianceSampler);
	for (uint32_t l = 0; l < m_LevelCount; ++l)
	{
		radImages[l] = m_RadianceVolumes[l]->GetFrameBuffer();
	}

	KShaderCompileEnvironment env;
	env.enableSourceDebug = false;
	env.macros.push_back({ "SDF_CLIPMAP_LEVEL_COUNT", std::to_string(m_LevelCount) });
	env.macros.push_back({ "SDFGI_CLIPMAP_LEVEL_COUNT", std::to_string(m_LevelCount) });

	IKFrameBufferPtr rawFB = m_RawTraceTarget->GetFrameBuffer();
	IKSamplerPtr gbClosest = KRenderGlobal::GBuffer.GetClosestSampler();

	if (!InitTraceBounds(m_TraceBoundsPipelines[1], env, sdfSlot1, sdfSamplers,
		m_SDFClipmap->GetQueryUniformBuffer(), m_UniformBuffer, m_ResolveDispatchArgsBuffer))
	{
		return false;
	}

	for (uint32_t curr = 0; curr < 2; ++curr)
	{
		SAFE_UNINIT(m_TracePipelines[1][curr]);
		if (!KRenderGlobal::RenderDevice->CreateComputePipeline(m_TracePipelines[1][curr]))
		{
			return false;
		}
		m_TracePipelines[1][curr]->BindStorageBuffer(9, m_ResolveDispatchArgsBuffer, COMPUTE_RESOURCE_IN, false);
		m_TracePipelines[1][curr]->BindSamplers(0, sdfSlot1, sdfSamplers, false);
		m_TracePipelines[1][curr]->BindUniformBuffer(1, m_SDFClipmap->GetQueryUniformBuffer());
		m_TracePipelines[1][curr]->BindSamplers(2, radImages, radSamplers, false);
		m_TracePipelines[1][curr]->BindUniformBuffer(3, m_UniformBuffer);
		m_TracePipelines[1][curr]->BindSampler(4, m_BoundGBuffer0, gbClosest, true);
		m_TracePipelines[1][curr]->BindSampler(5,
			KRenderGlobal::CubeMap.GetDiffuseIrradiance()->GetFrameBuffer(),
			KRenderGlobal::CubeMap.GetDiffuseIrradianceSampler(), false);
		m_TracePipelines[1][curr]->BindUniformBuffer(6, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
		m_TracePipelines[1][curr]->BindStorageImage(7, rawFB, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		m_TracePipelines[1][curr]->BindStorageImage(8, m_NormalDepthTargets[curr]->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		if (!m_TracePipelines[1][curr]->Init("sdf/sdfgi_trace.comp", env, false))
		{
			SAFE_UNINIT(m_TracePipelines[1][0]);
			SAFE_UNINIT(m_TracePipelines[1][1]);
			return false;
		}
		m_TracePipelines[1][curr]->SetDebugName(("SDFGI_Trace_S1_" + std::to_string(curr)).c_str());
	}
	m_BoundSDFResourceRevision = m_SDFClipmap->GetSDFResourceRevision();
	return true;
}

void KSDFGI::UnInit()
{
	m_DebugDrawer.UnInit();

	SAFE_UNINIT(m_InvalidatePipeline);
	SAFE_UNINIT(m_ResetArgsPipeline);
	for (auto& bounds : m_TraceBoundsPipelines) SAFE_UNINIT(bounds);
	SAFE_UNINIT(m_InjectPipeline);
	SAFE_UNINIT(m_ResolvePipeline);
	for (uint32_t i = 0; i < 2; ++i)
	{
		SAFE_UNINIT(m_TracePipelines[0][i]);
		SAFE_UNINIT(m_TracePipelines[1][i]);
		SAFE_UNINIT(m_TemporalPipelines[i]);
		SAFE_UNINIT(m_AtrousFromHistoryPipelines[i]);
		SAFE_UNINIT(m_AtrousPingPipelines[i]);
		SAFE_UNINIT(m_AtrousPongPipelines[i]);
		SAFE_UNINIT(m_UpsampleFromHistoryPipelines[i]);
		SAFE_UNINIT(m_UpsampleFromAtrousPipelines[0][i]);
		SAFE_UNINIT(m_UpsampleFromAtrousPipelines[1][i]);
	}
	m_BoundSDFResourceRevision = 0;

	SAFE_UNINIT(m_RawTraceTarget);
	for (uint32_t i = 0; i < 2; ++i)
	{
		SAFE_UNINIT(m_HistoryTargets[i]);
		SAFE_UNINIT(m_NormalDepthTargets[i]);
		SAFE_UNINIT(m_AtrousTargets[i]);
	}
	SAFE_UNINIT(m_FinalMask);
	SAFE_UNINIT(m_DebugTarget);

	SAFE_UNINIT(m_AccumBuffer);
	SAFE_UNINIT(m_ActiveVoxelListBuffer);
	SAFE_UNINIT(m_ResolveDispatchArgsBuffer);
	SAFE_UNINIT(m_UniformBuffer);

	for (IKRenderTargetPtr& target : m_RadianceVolumes)
	{
		SAFE_UNINIT(target);
	}
	m_RadianceVolumes.clear();

	m_RadianceSampler.Release();
	m_ScreenPointSampler.Release();

	m_BoundGBuffer0 = nullptr;
	m_BoundGBuffer1 = nullptr;
	m_BoundGBuffer2 = nullptr;
	m_BoundGBuffer3 = nullptr;
	m_BoundGBuffer4 = nullptr;
	m_BoundShadowMask = nullptr;

	m_SDFClipmap = nullptr;
	m_Dimension = 0;
	m_LevelCount = 0;
	m_RadianceGPUMemoryBytes = 0;
	m_ScratchGPUMemoryBytes = 0;
	m_LastFrameInvalidatedBoxes = 0;
	m_NeedFullRadianceClear = true;
	m_HistoryValid = false;
	m_HistorySlot = 0;
	m_FrameIndex = 0;
	m_LastExecutedFrameNum = UINT32_MAX;
	m_HasLastSunDir = false;
	m_LastSDFUpdateSequence = 0;
	m_LastMaterialRevision = 0;
	m_LastLightRevision = 0;
	m_Initialized = false;
}

bool KSDFGI::RecreateScreenTargets(uint32_t width, uint32_t height)
{
	m_FullWidth = std::max(1u, width);
	m_FullHeight = std::max(1u, height);
	m_HalfWidth = std::max(1u, (m_FullWidth + 1u) / 2u);
	m_HalfHeight = std::max(1u, (m_FullHeight + 1u) / 2u);

	m_DebugDrawer.UnInit();
	SAFE_UNINIT(m_RawTraceTarget);
	for (uint32_t i = 0; i < 2; ++i)
	{
		SAFE_UNINIT(m_HistoryTargets[i]);
		SAFE_UNINIT(m_NormalDepthTargets[i]);
		SAFE_UNINIT(m_AtrousTargets[i]);
	}
	SAFE_UNINIT(m_FinalMask);
	SAFE_UNINIT(m_DebugTarget);

	auto* device = KRenderGlobal::RenderDevice;
	if (!device->CreateRenderTarget(m_RawTraceTarget) ||
		!m_RawTraceTarget->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R16G16B16A16_FLOAT))
	{
		return false;
	}
	m_RawTraceTarget->GetFrameBuffer()->SetDebugName("SDFGI_RawTrace");

	for (uint32_t i = 0; i < 2; ++i)
	{
		if (!device->CreateRenderTarget(m_HistoryTargets[i]) ||
			!m_HistoryTargets[i]->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R16G16B16A16_FLOAT) ||
			!device->CreateRenderTarget(m_NormalDepthTargets[i]) ||
			!m_NormalDepthTargets[i]->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R16G16B16A16_FLOAT) ||
			!device->CreateRenderTarget(m_AtrousTargets[i]) ||
			!m_AtrousTargets[i]->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R16G16B16A16_FLOAT))
		{
			return false;
		}
		m_HistoryTargets[i]->GetFrameBuffer()->SetDebugName(("SDFGI_History_" + std::to_string(i)).c_str());
		m_NormalDepthTargets[i]->GetFrameBuffer()->SetDebugName(("SDFGI_NormalDepth_" + std::to_string(i)).c_str());
		m_AtrousTargets[i]->GetFrameBuffer()->SetDebugName(("SDFGI_Atrous_" + std::to_string(i)).c_str());
	}

	if (!device->CreateRenderTarget(m_FinalMask) ||
		!m_FinalMask->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT) ||
		!device->CreateRenderTarget(m_DebugTarget) ||
		!m_DebugTarget->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R8G8B8A8_UNORM))
	{
		return false;
	}
	m_FinalMask->GetFrameBuffer()->SetDebugName("SDFGI_FinalMask");
	m_DebugTarget->GetFrameBuffer()->SetDebugName("SDFGI_DebugTarget");
	m_DebugDrawer.Init(m_DebugTarget->GetFrameBuffer(), 0.0f, 0.0f, 1.0f, 1.0f, false);

	m_HistoryValid = false;
	m_HistorySlot = 0;
	return true;
}

bool KSDFGI::BindScreenTargetsToPipelines()
{
	IKFrameBufferPtr gb0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)
		? KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer() : nullptr;
	IKFrameBufferPtr gb1 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1)
		? KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1)->GetFrameBuffer() : nullptr;
	IKFrameBufferPtr gb2 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2)
		? KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2)->GetFrameBuffer() : nullptr;
	IKFrameBufferPtr gb3 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)
		? KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer() : nullptr;
	IKFrameBufferPtr gb4 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET4)
		? KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET4)->GetFrameBuffer() : nullptr;
	IKFrameBufferPtr shadowMask = KRenderGlobal::CascadedShadowMap.GetFinalMask()
		? KRenderGlobal::CascadedShadowMap.GetFinalMask()->GetFrameBuffer() : nullptr;

	if (!gb0 || !gb1 || !gb2 || !gb3 || !gb4)
	{
		return false;
	}
	IKFrameBufferPtr effectiveShadowMask = shadowMask ? shadowMask : gb0;

	IKSamplerPtr gbClosest = KRenderGlobal::GBuffer.GetClosestSampler();
	IKSamplerPtr ptSampler = *m_ScreenPointSampler;

	const bool dynamic = true;
	m_InjectPipeline->BindSampler(0, gb0, gbClosest, dynamic);
	m_InjectPipeline->BindSampler(1, gb2, gbClosest, dynamic);
	m_InjectPipeline->BindSampler(2, gb3, gbClosest, dynamic);
	m_InjectPipeline->BindSampler(3, gb4, gbClosest, dynamic);
	m_InjectPipeline->BindSampler(4, effectiveShadowMask, gbClosest, dynamic);

	IKFrameBufferPtr rawFB = m_RawTraceTarget->GetFrameBuffer();
	IKFrameBufferPtr finalFB = m_FinalMask->GetFrameBuffer();
	IKFrameBufferPtr debugFB = m_DebugTarget->GetFrameBuffer();

	for (uint32_t curr = 0; curr < 2; ++curr)
	{
		const uint32_t prev = 1u - curr;
		IKFrameBufferPtr currHist = m_HistoryTargets[curr]->GetFrameBuffer();
		IKFrameBufferPtr prevHist = m_HistoryTargets[prev]->GetFrameBuffer();
		IKFrameBufferPtr currND = m_NormalDepthTargets[curr]->GetFrameBuffer();
		IKFrameBufferPtr prevND = m_NormalDepthTargets[prev]->GetFrameBuffer();
		IKFrameBufferPtr atrous0 = m_AtrousTargets[0]->GetFrameBuffer();
		IKFrameBufferPtr atrous1 = m_AtrousTargets[1]->GetFrameBuffer();

		for (uint32_t sdfSlot = 0; sdfSlot < 2; ++sdfSlot)
		{
			if (m_TracePipelines[sdfSlot][curr])
			{
				m_TracePipelines[sdfSlot][curr]->BindSampler(4, gb0, gbClosest, dynamic);
				m_TracePipelines[sdfSlot][curr]->BindStorageImage(7, rawFB, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
				m_TracePipelines[sdfSlot][curr]->BindStorageImage(8, currND, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
			}
		}

		m_TemporalPipelines[curr]->BindSampler(0, rawFB, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindSampler(1, currND, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindSampler(2, prevHist, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindSampler(3, prevND, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindSampler(4, gb1, gbClosest, dynamic);
		m_TemporalPipelines[curr]->BindStorageImage(7, currHist, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);

		m_AtrousFromHistoryPipelines[curr]->BindSampler(0, currHist, ptSampler, dynamic);
		m_AtrousFromHistoryPipelines[curr]->BindSampler(1, currND, ptSampler, dynamic);
		m_AtrousFromHistoryPipelines[curr]->BindStorageImage(3, atrous0, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);

		m_AtrousPingPipelines[curr]->BindSampler(0, atrous0, ptSampler, dynamic);
		m_AtrousPingPipelines[curr]->BindSampler(1, currND, ptSampler, dynamic);
		m_AtrousPingPipelines[curr]->BindStorageImage(3, atrous1, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);

		m_AtrousPongPipelines[curr]->BindSampler(0, atrous1, ptSampler, dynamic);
		m_AtrousPongPipelines[curr]->BindSampler(1, currND, ptSampler, dynamic);
		m_AtrousPongPipelines[curr]->BindStorageImage(3, atrous0, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);

		auto BindUpsample = [&](IKComputePipelinePtr& pipe, IKFrameBufferPtr denoisedFB)
		{
			pipe->BindSampler(0, denoisedFB, ptSampler, dynamic);
			pipe->BindSampler(1, rawFB, ptSampler, dynamic);
			pipe->BindSampler(2, currND, ptSampler, dynamic);
			pipe->BindSampler(3, gb0, gbClosest, dynamic);
			pipe->BindSampler(4, gb2, gbClosest, dynamic);
			pipe->BindStorageImage(7, finalFB, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
			pipe->BindStorageImage(8, debugFB, PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, dynamic);
		};
		BindUpsample(m_UpsampleFromHistoryPipelines[curr], currHist);
		BindUpsample(m_UpsampleFromAtrousPipelines[0][curr], atrous0);
		BindUpsample(m_UpsampleFromAtrousPipelines[1][curr], atrous1);
	}

	m_BoundGBuffer0 = gb0;
	m_BoundGBuffer1 = gb1;
	m_BoundGBuffer2 = gb2;
	m_BoundGBuffer3 = gb3;
	m_BoundGBuffer4 = gb4;
	m_BoundShadowMask = effectiveShadowMask;
	return true;
}

void KSDFGI::Resize(uint32_t width, uint32_t height)
{
	if (!m_Initialized)
	{
		return;
	}
	if (width == m_FullWidth && height == m_FullHeight)
	{
		return;
	}
	if (KRenderGlobal::RenderDevice)
	{
		KRenderGlobal::RenderDevice->Wait();
	}
	if (!RecreateScreenTargets(width, height) || !BindScreenTargetsToPipelines())
	{
		UnInit();
	}
}

void KSDFGI::RequestFullRadianceClear()
{
	m_NeedFullRadianceClear = true;
	m_HistoryValid = false;
}

void KSDFGI::InvalidateTemporalHistory()
{
	m_HistoryValid = false;
}

IKFrameBufferPtr KSDFGI::GetRadianceVolume(uint32_t level) const
{
	if (level >= m_RadianceVolumes.size() || !m_RadianceVolumes[level])
	{
		return nullptr;
	}
	return m_RadianceVolumes[level]->GetFrameBuffer();
}

void KSDFGI::UpdateUniformBuffer(KRHICommandList& commandList, const glm::vec3& sunDirToLight)
{
	const KClipmapGrid& grid = m_SDFClipmap->GetGrid();
	const uint32_t outerLevel = m_LevelCount - 1u;
	const float maxTraceDist = grid.GetLevel(outerLevel).GetWorldExtent() * 1.25f;

	KSDFGIUniformGPU ubo{};
	for (uint32_t i = 0; i < m_LevelCount && i < KClipmapGrid::MAX_LEVELS; ++i)
	{
		const KClipmapLevelState& lvl = grid.GetLevel(i);
		ubo.levelMinAndVoxelSize[i] = glm::vec4(lvl.GetWorldMin(), lvl.voxelSize);
		ubo.levelMaxAndExtent[i] = glm::vec4(lvl.GetWorldMax(), lvl.GetWorldExtent());
		ubo.logicalMinAndDim[i] = glm::ivec4(lvl.logicalBounds.min, static_cast<int32_t>(lvl.dimension));
	}
	ubo.floodCenter = glm::vec4(m_SDFClipmap->GetFloodCenter(), 0.0f);
	ubo.gridAndFrame = glm::uvec4(m_Dimension, m_LevelCount, m_FrameIndex, std::max(8u, m_MaxTraceSteps));
	ubo.screenAndHalfSize = glm::uvec4(m_FullWidth, m_FullHeight, m_HalfWidth, m_HalfHeight);
	ubo.traceConfig = glm::vec4(
		static_cast<float>(std::max(1u, std::min(16u, m_RaysPerPixel))),
		m_NormalBiasVoxels,
		m_GIIntensity,
		m_SkyIntensity);
	ubo.denoiseConfig = glm::vec4(
		m_TemporalAlpha,
		m_HistoryMaxFrames,
		m_AtrousNormalSigma,
		m_AtrousDepthSigma);
	ubo.sunDirAndRadAlpha = glm::vec4(sunDirToLight, m_RadianceTemporalAlpha);
	ubo.debugAndSlice = glm::uvec4(
		m_DebugView,
		std::min(m_SliceLevel, m_LevelCount - 1u),
		std::min(m_SliceAxis, 2u),
		m_HistoryValid ? 1u : 0u);
	ubo.slicePosAndMaxDist = glm::vec4(
		std::max(0.0f, std::min(1.0f, m_SlicePosition)),
		maxTraceDist,
		m_BounceDiffuseIBL ? 1.0f : 0.0f,
		0.0f);

	commandList.UpdateUniformBuffer(m_UniformBuffer, &ubo, 0, sizeof(ubo));
}

void KSDFGI::DispatchInvalidate(KRHICommandList& commandList, uint32_t level, const KClipmapIntBox& logicalBox)
{
	if (logicalBox.IsEmpty() || level >= m_LevelCount)
	{
		return;
	}
	const glm::ivec3 extent = logicalBox.Extent();
	SDFGIInvalidateParamsGPU params{};
	params.logicalMinAndDim = glm::ivec4(logicalBox.min, static_cast<int32_t>(m_Dimension));
	params.boxExtentAndLevel = glm::ivec4(extent, static_cast<int32_t>(level));

	KDynamicConstantBufferUsage usage;
	usage.binding = 1;
	usage.range = sizeof(params);
	if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage))
	{
		commandList.Execute(
			m_InvalidatePipeline,
			KMath::DivideAndRoundUp(static_cast<uint32_t>(extent.x), 4u),
			KMath::DivideAndRoundUp(static_cast<uint32_t>(extent.y), 4u),
			KMath::DivideAndRoundUp(static_cast<uint32_t>(extent.z), 4u),
			&usage);
		++m_LastFrameInvalidatedBoxes;
	}
}

void KSDFGI::Execute(KRHICommandList& commandList, const KCamera* camera, uint64_t materialRevision)
{
	m_LastFrameInvalidatedBoxes = 0;
	if (!IsActive() || !camera)
	{
		m_HistoryValid = false;
		return;
	}

	// Rebind if GBuffer or CSM shadow mask targets were recreated on Resize.
	IKRenderTargetPtr gbRT0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0);
	IKRenderTargetPtr gbRT1 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1);
	IKRenderTargetPtr gbRT2 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2);
	IKRenderTargetPtr gbRT3 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3);
	IKRenderTargetPtr gbRT4 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET4);
	if (!gbRT0 || !gbRT1 || !gbRT2 || !gbRT3 || !gbRT4)
	{
		m_HistoryValid = false;
		return;
	}
	IKFrameBufferPtr gb0 = gbRT0->GetFrameBuffer();
	IKFrameBufferPtr gb1 = gbRT1->GetFrameBuffer();
	IKFrameBufferPtr gb2 = gbRT2->GetFrameBuffer();
	IKFrameBufferPtr gb3 = gbRT3->GetFrameBuffer();
	IKFrameBufferPtr gb4 = gbRT4->GetFrameBuffer();
	IKRenderTargetPtr shadowRT = KRenderGlobal::CascadedShadowMap.GetFinalMask();
	IKFrameBufferPtr actualShadowMask = shadowRT ? shadowRT->GetFrameBuffer() : nullptr;
	IKFrameBufferPtr shadowMask = actualShadowMask ? actualShadowMask : gb0;
	const uint32_t hasShadowMask = actualShadowMask ? 1u : 0u;
	if (gb0 != m_BoundGBuffer0 || gb1 != m_BoundGBuffer1 || gb2 != m_BoundGBuffer2 ||
		gb3 != m_BoundGBuffer3 || gb4 != m_BoundGBuffer4 || shadowMask != m_BoundShadowMask)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		if (!BindScreenTargetsToPipelines())
		{
			return;
		}
	}

	// Lazily initialize slot-1 Trace pipelines once when GBufferFlood allocates its Pong volumes.
	if (m_SDFClipmap->HasFloodResources() &&
		(!m_TraceBoundsPipelines[1] || !m_TracePipelines[1][0] || m_BoundSDFResourceRevision != m_SDFClipmap->GetSDFResourceRevision()))
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		if (!EnsureTraceSlot1Pipelines()) return;
	}

	// If SDFGI was disabled/skipped for one or more frames, invalidate temporal history.
	if (m_LastExecutedFrameNum == UINT32_MAX ||
		uint32_t(KRenderGlobal::CurrentFrameNum - m_LastExecutedFrameNum) != 1u)
	{
		m_HistoryValid = false;
	}
	m_LastExecutedFrameNum = KRenderGlobal::CurrentFrameNum;

	// Sun direction matches KRenderer.cpp: global.sunLightDir = CascadedShadowMap.GetCamera().GetForward(); L = normalize(-sunLightDir)
	glm::vec3 sunForward = KRenderGlobal::CascadedShadowMap.GetCamera().GetForward();
	float sunLenSq = glm::dot(sunForward, sunForward);
	glm::vec3 sunDirToLight = (sunLenSq > 1e-8f) ? (-sunForward / std::sqrt(sunLenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);

	// Detect global lighting or material changes -> full radiance cache invalidation for baseline correctness.
	if (!m_HasLastSunDir || glm::dot(sunDirToLight, m_LastSunDirToLight) < 0.9995f)
	{
		m_NeedFullRadianceClear = true;
		m_LastSunDirToLight = sunDirToLight;
		m_HasLastSunDir = true;
	}
	if (materialRevision != m_LastMaterialRevision)
	{
		m_NeedFullRadianceClear = true;
		m_LastMaterialRevision = materialRevision;
	}
	const uint64_t lightRevision = KRenderGlobal::LightManager.GetLightRevision();
	if (lightRevision != m_LastLightRevision)
	{
		m_NeedFullRadianceClear = true;
		m_LastLightRevision = lightRevision;
	}

	const KClipmapGrid& grid = m_SDFClipmap->GetGrid();
	const uint64_t sdfSeq = m_SDFClipmap->GetUpdateSequence();
	if (m_SDFClipmap->WasLastFrameFullRebuild() ||
		(m_LastSDFUpdateSequence != 0u && sdfSeq != m_LastSDFUpdateSequence && sdfSeq != m_LastSDFUpdateSequence + 1u))
	{
		// Missed one or more SDF clipmap scroll/entity update frames (e.g. while SDFGI was toggled off): clear full radiance cache.
		m_NeedFullRadianceClear = true;
		m_HistoryValid = false;
	}

	UpdateUniformBuffer(commandList, sunDirToLight);

	commandList.BeginDebugMarker("SDFGI", glm::vec4(0.95f, 0.55f, 0.15f, 1.0f));

	// Stage 1: Radiance Cache Invalidation (scroll slices + dynamic entity AABBs + full clear)
	{
		commandList.BeginDebugMarker("SDFGI_Invalidate", glm::vec4(0.9f, 0.25f, 0.25f, 1.0f));
		if (m_NeedFullRadianceClear)
		{
			for (uint32_t level = 0; level < m_LevelCount; ++level)
			{
				DispatchInvalidate(commandList, level, grid.GetLevel(level).logicalBounds);
			}
			m_NeedFullRadianceClear = false;
		}
		else if (sdfSeq != m_LastSDFUpdateSequence)
		{
			// Scroll slices newly entering each level must be cleared so old wrapped radiance is never reused.
			for (const auto& rec : m_SDFClipmap->GetLastFrameScrollDirtyBoxes())
			{
				DispatchInvalidate(commandList, rec.level, rec.logicalBox);
			}
			// Dynamic entities moved/added/removed: clear old & new surface AABBs expanded by 2 voxels.
			for (const KAABBBox& entityBox : m_SDFClipmap->GetLastFrameEntityDirtyBoxes())
			{
				for (uint32_t level = 0; level < m_LevelCount; ++level)
				{
					const float margin = grid.GetLevel(level).voxelSize * 2.0f;
					KClipmapIntBox clipped;
					if (grid.ClipWorldBoxToLevel(level, entityBox, margin, clipped))
					{
						DispatchInvalidate(commandList, level, clipped);
					}
				}
			}
		}
		m_LastSDFUpdateSequence = sdfSeq;
		if (m_LastFrameInvalidatedBoxes > 0)
		{
			commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		}
		commandList.EndDebugMarker();
	}

	// Stage 2: Screen Radiance Injection + Active-Voxel Indirect Resolve (sequential per level reusing one uvec4 scratch buffer)
	{
		commandList.BeginDebugMarker("SDFGI_InjectResolve", glm::vec4(0.95f, 0.75f, 0.20f, 1.0f));
		commandList.Execute(m_ResetArgsPipeline, 1u, 1u, 1u);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);

		const uint32_t baseStride = std::max(1u, std::min(4u, m_InjectStride));

		for (uint32_t level = 0; level < m_LevelCount; ++level)
		{
			// Coarser clipmap levels have 4x/16x/64x larger voxel screen footprints:
			// keep L0 at baseStride (pixel-exact at default 1), scale L1..L3 stride with temporal subpixel phase.
			const uint32_t levelStride = std::min(4u, baseStride << level);
			const uint32_t phase = (levelStride > 1u) ? (m_FrameIndex % (levelStride * levelStride)) : 0u;
			const uint32_t injectGX = KMath::DivideAndRoundUp(KMath::DivideAndRoundUp(m_FullWidth, levelStride), 8u);
			const uint32_t injectGY = KMath::DivideAndRoundUp(KMath::DivideAndRoundUp(m_FullHeight, levelStride), 8u);

			SDFGIInjectParamsGPU injectParams{};
			injectParams.levelStridePhase = glm::uvec4(level, levelStride, phase, hasShadowMask);
			KDynamicConstantBufferUsage injectUsage;
			injectUsage.binding = 7;
			injectUsage.range = sizeof(injectParams);
			if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&injectParams, injectUsage))
			{
				commandList.Execute(m_InjectPipeline, injectGX, injectGY, 1u, &injectUsage);
			}

			commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER,
				PIPELINE_STAGE_DRAW_INDIRECT | PIPELINE_STAGE_COMPUTE_SHADER);

			SDFGIResolveParamsGPU resolveParams{};
			resolveParams.dimAndLevel = glm::uvec4(m_Dimension, level, 0u, 0u);
			resolveParams.blendParams = glm::vec4(m_RadianceTemporalAlpha, 0.0f, 0.0f, 0.0f);
			KDynamicConstantBufferUsage resolveUsage;
			resolveUsage.binding = 2;
			resolveUsage.range = sizeof(resolveParams);
			if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&resolveParams, resolveUsage))
			{
				commandList.ExecuteIndirect(m_ResolvePipeline, m_ResolveDispatchArgsBuffer,
					&resolveUsage, uint64_t(level) * sizeof(glm::uvec4));
			}

			commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		}
		commandList.EndDebugMarker();
	}

	const uint32_t currSlot = m_HistorySlot;
	const uint32_t halfGX = KMath::DivideAndRoundUp(m_HalfWidth, 8u);
	const uint32_t halfGY = KMath::DivideAndRoundUp(m_HalfHeight, 8u);
	const uint32_t fullGX = KMath::DivideAndRoundUp(m_FullWidth, 8u);
	const uint32_t fullGY = KMath::DivideAndRoundUp(m_FullHeight, 8u);

	// Stage 3: Half-res SDF Diffuse Ray Trace
	{
		commandList.BeginDebugMarker("SDFGI_Trace", glm::vec4(0.25f, 0.85f, 0.45f, 1.0f));
		const uint32_t sdfSlot = (m_SDFClipmap->GetActiveSDFSlot() == 1u && m_TracePipelines[1][currSlot]) ? 1u : 0u;
		if (m_SkyIntensity <= 0.0f)
		{
			const uint32_t groups = KMath::DivideAndRoundUp(m_Dimension, 8u);
			commandList.Execute(m_TraceBoundsPipelines[sdfSlot], groups, groups, groups * m_LevelCount);
			commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		}
		commandList.Execute(m_TracePipelines[sdfSlot][currSlot], halfGX, halfGY, 1u);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
	}

	// Stage 4: Half-res Temporal Accumulation
	{
		commandList.BeginDebugMarker("SDFGI_Temporal", glm::vec4(0.25f, 0.70f, 0.95f, 1.0f));
		commandList.Execute(m_TemporalPipelines[currSlot], halfGX, halfGY, 1u);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
	}

	// Stage 5: Half-res Edge-Stopping A-Trous Spatial Filter
	const uint32_t atrousPasses = std::min(m_AtrousPasses, 4u);
	uint32_t finalAtrousSlot = 0u;
	if (atrousPasses > 0u)
	{
		commandList.BeginDebugMarker("SDFGI_Atrous", glm::vec4(0.65f, 0.45f, 0.95f, 1.0f));
		for (uint32_t pass = 0; pass < atrousPasses; ++pass)
		{
			SDFGIAtrousParamsGPU params{};
			params.sizeAndStep = glm::uvec4(m_HalfWidth, m_HalfHeight, 1u << pass, 0u);
			params.sigmas = glm::vec4(m_AtrousNormalSigma, m_AtrousDepthSigma, m_AtrousLumaSigma, 0.0f);

			KDynamicConstantBufferUsage usage;
			usage.binding = 2;
			usage.range = sizeof(params);
			if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage))
			{
				if (pass == 0u)
				{
					commandList.Execute(m_AtrousFromHistoryPipelines[currSlot], halfGX, halfGY, 1u, &usage);
					finalAtrousSlot = 0u;
				}
				else if ((pass & 1u) == 1u)
				{
					commandList.Execute(m_AtrousPingPipelines[currSlot], halfGX, halfGY, 1u, &usage);
					finalAtrousSlot = 1u;
				}
				else
				{
					commandList.Execute(m_AtrousPongPipelines[currSlot], halfGX, halfGY, 1u, &usage);
					finalAtrousSlot = 0u;
				}
				commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
			}
		}
		commandList.EndDebugMarker();
	}

	// Stage 6: Full-res Joint-Bilateral Upsample + Albedo Re-modulation + Optional Debug Output
	{
		commandList.BeginDebugMarker("SDFGI_Upsample", glm::vec4(0.95f, 0.35f, 0.70f, 1.0f));
		IKComputePipelinePtr& upsamplePipe = (atrousPasses == 0u)
			? m_UpsampleFromHistoryPipelines[currSlot]
			: m_UpsampleFromAtrousPipelines[finalAtrousSlot][currSlot];
		commandList.Execute(upsamplePipe, fullGX, fullGY, 1u);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
	}

	commandList.EndDebugMarker();

	m_HistorySlot = 1u - m_HistorySlot;
	m_HistoryValid = true;
	++m_FrameIndex;
}

bool KSDFGI::DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	m_DebugDrawer.GetEnable() = IsActive() && (m_DebugView != DV_OFF);
	return m_DebugDrawer.Render(renderPass, commandList);
}
