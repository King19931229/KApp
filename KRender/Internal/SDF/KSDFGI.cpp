#include "Internal/KRenderOptimizations.h"
#include "KSDFGI.h"
#include "Internal/KConstantGlobal.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Interface/IKLog.h"
#include "KBase/Publish/KMath.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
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

	struct SDFGIMipParamsGPU
	{
		glm::uvec4 srcDstDim;
		glm::vec4 mipConfig; // x = mipAlpha, yzw = reserved
	};
	static_assert(sizeof(SDFGIMipParamsGPU) == 32, "SDFGIMipParamsGPU mismatch");

	struct SDFGIAtrousParamsGPU
	{
		glm::uvec4 sizeAndStep;
		glm::vec4 sigmas;
	};
	static_assert(sizeof(SDFGIAtrousParamsGPU) == 32, "SDFGIAtrousParamsGPU mismatch");

	int32_t FloorDivPow2(int32_t v, uint32_t shift)
	{
		const int32_t mask = (1 << shift) - 1;
		return (v >= 0) ? (v >> shift) : -((-v + mask) >> shift);
	}

	int32_t CeilDivPow2(int32_t v, uint32_t shift)
	{
		const int32_t mask = (1 << shift) - 1;
		return (v >= 0) ? ((v + mask) >> shift) : -((-v) >> shift);
	}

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

	if (!m_EnvChecked)
	{
		m_EnvChecked = true;
#ifdef _WIN32
		char* envBuf = nullptr;
		size_t envLen = 0;
		if (_dupenv_s(&envBuf, &envLen, "KAPP_SDFGI_RESTIR") == 0 && envBuf)
		{
			m_EnableReSTIR = (std::strcmp(envBuf, "0") != 0);
			std::free(envBuf);
		}
#else
		if (const char* envReSTIR = std::getenv("KAPP_SDFGI_RESTIR"))
		{
			m_EnableReSTIR = (std::strcmp(envReSTIR, "0") != 0);
		}
#endif
	}

	m_SDFClipmap = sdfClipmap;
	const KClipmapGrid& grid = m_SDFClipmap->GetGrid();
	m_Dimension = grid.GetDimension();
	const uint32_t radDivisor = (m_SDFClipmap->GetConfig().radDivisor >= 4u) ? 4u : 2u;
	m_RadDimension = std::max(8u, std::min(128u, m_Dimension / radDivisor));
	const uint32_t ratio = std::max(1u, m_Dimension / std::max(m_RadDimension, 1u));
	m_RadShift = 0u;
	while ((1u << (m_RadShift + 1u)) <= ratio)
	{
		++m_RadShift;
	}
	m_LevelCount = grid.GetLevelCount();
	if (m_Dimension == 0 || m_LevelCount == 0 || m_LevelCount > KClipmapGrid::MAX_LEVELS)
	{
		UnInit();
		return false;
	}
	m_SliceLevel = std::min(m_SliceLevel, m_LevelCount - 1u);

	// XY toroidal repeat + Z clamp-to-edge so 6 directional faces stacked along Z never bleed across faces.
	KSamplerDescription radSamplerDesc;
	radSamplerDesc.minFilter = radSamplerDesc.magFilter = FM_LINEAR;
	radSamplerDesc.addressU = radSamplerDesc.addressV = AM_REPEAT;
	radSamplerDesc.addressW = AM_CLAMP_TO_EDGE;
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

	const uint32_t radDepth = m_RadDimension * RADIANCE_FACES;
	for (uint32_t level = 0; level < m_LevelCount; ++level)
	{
		if (!KRenderGlobal::RenderDevice->CreateRenderTarget(m_RadianceVolumes[level]) ||
			!m_RadianceVolumes[level]->InitFromStorage3D(m_RadDimension, m_RadDimension, radDepth, 1, PF_R16G16B16A16_FLOAT))
		{
			UnInit();
			return false;
		}
		radImages[level] = m_RadianceVolumes[level]->GetFrameBuffer();
		radImages[level]->SetDebugName(("SDFGI_DirRadiance_L" + std::to_string(level)).c_str());
		m_RadianceGPUMemoryBytes += uint64_t(m_RadDimension) * m_RadDimension * radDepth * sizeof(uint16_t) * 4u;
	}

	const size_t voxelFaceCount = size_t(m_RadDimension) * size_t(m_RadDimension) * size_t(radDepth);
	std::vector<glm::uvec4> zeros(voxelFaceCount, glm::uvec4(0u));
	if (!KRenderGlobal::RenderDevice->CreateStorageBuffer(m_AccumBuffer) ||
		!m_AccumBuffer->InitMemory(zeros.size() * sizeof(glm::uvec4), zeros.data()) ||
		!m_AccumBuffer->InitDevice(false, false, true))
	{
		UnInit();
		return false;
	}
	m_AccumBuffer->SetDebugName("SDFGI_AccumBuffer");

	const size_t maxActiveVoxels = voxelFaceCount;
	if (!KRenderGlobal::RenderDevice->CreateStorageBuffer(m_ActiveVoxelListBuffer) ||
		!m_ActiveVoxelListBuffer->InitMemory(maxActiveVoxels * sizeof(uint32_t), nullptr) ||
		!m_ActiveVoxelListBuffer->InitDevice(false, false, true))
	{
		UnInit();
		return false;
	}
	m_ActiveVoxelListBuffer->SetDebugName("SDFGI_ActiveVoxelList");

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
		device->CreateComputePipeline(m_ResolvePipeline) &&
		device->CreateComputePipeline(m_RadianceMipPipeline);
	for (uint32_t i = 0; i < 2; ++i)
	{
		ok = ok &&
			device->CreateComputePipeline(m_InjectPipelines[i]) &&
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
	env.defines.Set(KShaderDefine::SDFClipmapLevelCount, m_LevelCount);
	env.defines.Set(KShaderDefine::SDFGIClipmapLevelCount, m_LevelCount);

	IKUniformBufferPtr cameraUBO = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);

	// 1. Invalidate & ResetArgs
	m_InvalidatePipeline->BindStorageImages(0, radImages, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_InvalidatePipeline->BindDynamicUniformBuffer(1);
	m_ResetArgsPipeline->BindStorageBuffer(0, m_ResolveDispatchArgsBuffer, COMPUTE_RESOURCE_OUT, false);

	if (!KRenderGlobal::LightManager.IsInitialized() ||
		!KRenderGlobal::LightManager.GetLightDataBuffer() ||
		!KRenderGlobal::LightManager.GetShadowAtlasDataBuffer() ||
		!KRenderGlobal::LightManager.GetShadowAtlasTarget() ||
		!KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer() ||
		!KRenderGlobal::LightManager.GetClusterLightGridBuffer() ||
		!KRenderGlobal::LightManager.GetClusterLightIndicesBuffer())
	{
		UnInit();
		return false;
	}

	// 2. Inject pipelines (ping-pong PrevHistory for multi-bounce feedback)
	for (uint32_t curr = 0; curr < 2; ++curr)
	{
		m_InjectPipelines[curr]->BindUniformBuffer(5, cameraUBO);
		m_InjectPipelines[curr]->BindUniformBuffer(6, m_UniformBuffer);
		m_InjectPipelines[curr]->BindDynamicUniformBuffer(7);
		m_InjectPipelines[curr]->BindStorageBuffer(8, m_AccumBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, false);
		m_InjectPipelines[curr]->BindStorageBuffer(9, m_ActiveVoxelListBuffer, COMPUTE_RESOURCE_OUT, false);
		m_InjectPipelines[curr]->BindStorageBuffer(10, m_ResolveDispatchArgsBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, false);
		m_InjectPipelines[curr]->BindStorageBuffer(12, KRenderGlobal::LightManager.GetLightDataBuffer(), COMPUTE_RESOURCE_IN, true);
		m_InjectPipelines[curr]->BindStorageBuffer(13, KRenderGlobal::LightManager.GetShadowAtlasDataBuffer(), COMPUTE_RESOURCE_IN, true);
		m_InjectPipelines[curr]->BindSampler(14, KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer(),
			KRenderGlobal::LightManager.GetShadowAtlasSampler(), true);
		m_InjectPipelines[curr]->BindStorageBuffer(15, KRenderGlobal::LightManager.GetClusterLightGridBuffer(), COMPUTE_RESOURCE_IN, false);
		m_InjectPipelines[curr]->BindStorageBuffer(16, KRenderGlobal::LightManager.GetClusterLightIndicesBuffer(), COMPUTE_RESOURCE_IN, false);
	}

	// 3. Resolve & Coarse Radiance Mip Propagation
	m_ResolvePipeline->BindStorageBuffer(0, m_AccumBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, false);
	m_ResolvePipeline->BindStorageImages(1, radImages, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_ResolvePipeline->BindDynamicUniformBuffer(2);
	m_ResolvePipeline->BindStorageBuffer(3, m_ActiveVoxelListBuffer, COMPUTE_RESOURCE_IN, false);
	m_ResolvePipeline->BindStorageBuffer(4, m_ResolveDispatchArgsBuffer, COMPUTE_RESOURCE_IN, false);

	m_RadianceMipPipeline->BindStorageImages(0, radImages, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_RadianceMipPipeline->BindUniformBuffer(1, m_UniformBuffer);
	m_RadianceMipPipeline->BindDynamicUniformBuffer(2);

	// 4. Temporal, A-Trous & Upsample static UBO bindings (Trace & ReSTIR Spatial built via RebuildSDFTracePipelines)
	for (uint32_t i = 0; i < 2; ++i)
	{
		m_TemporalPipelines[i]->BindUniformBuffer(5, cameraUBO);
		m_TemporalPipelines[i]->BindUniformBuffer(6, m_UniformBuffer);

		m_AtrousFromHistoryPipelines[i]->BindDynamicUniformBuffer(2);
		m_AtrousFromHistoryPipelines[i]->BindUniformBuffer(5, cameraUBO);
		m_AtrousPingPipelines[i]->BindDynamicUniformBuffer(2);
		m_AtrousPingPipelines[i]->BindUniformBuffer(5, cameraUBO);
		m_AtrousPongPipelines[i]->BindDynamicUniformBuffer(2);
		m_AtrousPongPipelines[i]->BindUniformBuffer(5, cameraUBO);

		m_UpsampleFromHistoryPipelines[i]->BindUniformBuffer(6, m_UniformBuffer);
		m_UpsampleFromHistoryPipelines[i]->BindUniformBuffer(9, cameraUBO);
		for (uint32_t aSlot = 0; aSlot < 2; ++aSlot)
		{
			m_UpsampleFromAtrousPipelines[aSlot][i]->BindUniformBuffer(6, m_UniformBuffer);
			m_UpsampleFromAtrousPipelines[aSlot][i]->BindUniformBuffer(9, cameraUBO);
		}
	}

	if (!BindScreenTargetsToPipelines())
	{
		UnInit();
		return false;
	}

	if (!m_InvalidatePipeline->Init("sdf/sdfgi_invalidate.comp", env, false) ||
		!m_ResetArgsPipeline->Init("sdf/sdfgi_reset_args.comp", env, false) ||
		!m_ResolvePipeline->Init("sdf/sdfgi_resolve.comp", env, false) ||
		!m_RadianceMipPipeline->Init("sdf/sdfgi_radiance_mip.comp", env, false))
	{
		UnInit();
		return false;
	}
	m_InvalidatePipeline->SetDebugName("SDFGI_Invalidate");
	m_ResetArgsPipeline->SetDebugName("SDFGI_ResetArgs");
	m_ResolvePipeline->SetDebugName("SDFGI_Resolve");
	m_RadianceMipPipeline->SetDebugName("SDFGI_RadianceMip");

	for (uint32_t i = 0; i < 2; ++i)
	{
		if (!m_InjectPipelines[i]->Init("sdf/sdfgi_inject.comp", env, false) ||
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
		m_InjectPipelines[i]->SetDebugName(("SDFGI_Inject_" + std::to_string(i)).c_str());
		m_TemporalPipelines[i]->SetDebugName(("SDFGI_Temporal_" + std::to_string(i)).c_str());
		m_AtrousFromHistoryPipelines[i]->SetDebugName(("SDFGI_AtrousHist_" + std::to_string(i)).c_str());
		m_AtrousPingPipelines[i]->SetDebugName(("SDFGI_AtrousPing_" + std::to_string(i)).c_str());
		m_AtrousPongPipelines[i]->SetDebugName(("SDFGI_AtrousPong_" + std::to_string(i)).c_str());
		m_UpsampleFromHistoryPipelines[i]->SetDebugName(("SDFGI_UpsampleHist_" + std::to_string(i)).c_str());
		m_UpsampleFromAtrousPipelines[0][i]->SetDebugName(("SDFGI_UpsampleA0_" + std::to_string(i)).c_str());
		m_UpsampleFromAtrousPipelines[1][i]->SetDebugName(("SDFGI_UpsampleA1_" + std::to_string(i)).c_str());
	}

	if (!RebuildSDFTracePipelines(0u))
	{
		UnInit();
		return false;
	}
	if (m_SDFClipmap->HasFloodResources() && !RebuildSDFTracePipelines(1u))
	{
		UnInit();
		return false;
	}
	m_BoundSDFResourceRevision = m_SDFClipmap->GetSDFResourceRevision();

	m_NeedFullRadianceClear = true;
	m_HistoryValid = false;
	m_HistorySlot = 0;
	m_FrameIndex = 0;
	m_HasLastSunDir = false;
	m_LastSDFUpdateSequence = 0;
	m_LastMaterialRevision = 0;
	m_LastLightRevision = 0;
	m_DynamicReactionFrames = 0;
	m_Initialized = true;
	return true;
}

bool KSDFGI::RebuildSDFTracePipelines(uint32_t sdfSlot)
{
	if (sdfSlot >= 2u || !m_SDFClipmap || !KRenderGlobal::RenderDevice)
	{
		return false;
	}
	if (sdfSlot == 1u && !m_SDFClipmap->HasFloodResources())
	{
		return false;
	}
	if (!m_RawTraceTarget || !m_RawSHDirTarget || !m_NormalDepthTargets[0] || !m_NormalDepthTargets[1] ||
		!m_HistoryTargets[0] || !m_HistoryTargets[1] || !m_ReSTIRBuffers[0] || !m_ReSTIRBuffers[1] ||
		!m_BoundGBuffer0 || !m_BoundGBuffer1 || !m_BoundGBuffer2 || !m_BoundGBuffer3 || !m_BoundGBuffer4 ||
		!m_BoundShadowMask || !m_BoundHiZMinBuffer || !m_BoundHiZSampler ||
		!KRenderGlobal::LightManager.IsInitialized() ||
		!KRenderGlobal::LightManager.GetLightDataBuffer() ||
		!KRenderGlobal::LightManager.GetShadowAtlasDataBuffer() ||
		!KRenderGlobal::LightManager.GetShadowAtlasTarget() ||
		!KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer() ||
		!KRenderGlobal::LightManager.GetClusterLightGridBuffer() ||
		!KRenderGlobal::LightManager.GetClusterLightIndicesBuffer())
	{
		return false;
	}

	std::vector<IKFrameBufferPtr> sdfVolumes = m_SDFClipmap->GetSDFVolumesSlot(sdfSlot);
	if (sdfVolumes.size() != m_LevelCount)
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
	env.defines.Set(KShaderDefine::SDFClipmapLevelCount, m_LevelCount);
	env.defines.Set(KShaderDefine::SDFGIClipmapLevelCount, m_LevelCount);

	IKFrameBufferPtr rawFB = m_RawTraceTarget->GetFrameBuffer();
	IKSamplerPtr gbClosest = KRenderGlobal::GBuffer.GetClosestSampler();
	IKSamplerPtr ptSampler = *m_ScreenPointSampler;
	IKUniformBufferPtr cameraUBO = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
	IKFrameBufferPtr specSkyFB = KRenderGlobal::CubeMap.GetSpecularIrradiance()
		? KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer()
		: KRenderGlobal::CubeMap.GetDiffuseIrradiance()->GetFrameBuffer();
	IKSamplerPtr specSkySampler = KRenderGlobal::CubeMap.GetSpecularIrradianceSampler()
		? KRenderGlobal::CubeMap.GetSpecularIrradianceSampler()
		: KRenderGlobal::CubeMap.GetDiffuseIrradianceSampler();

	if (!InitTraceBounds(m_TraceBoundsPipelines[sdfSlot], env, sdfVolumes, sdfSamplers,
		m_SDFClipmap->GetQueryUniformBuffer(), m_UniformBuffer, m_ResolveDispatchArgsBuffer))
	{
		return false;
	}

	const std::string slotTag = "S" + std::to_string(sdfSlot) + "_";
	for (uint32_t curr = 0; curr < 2; ++curr)
	{
		const uint32_t prev = 1u - curr;
		auto initTrace = [&](IKComputePipelinePtr& tp, const KShaderCompileEnvironment& compileEnv, const char* label)
		{
			SAFE_UNINIT(tp);
			if (!KRenderGlobal::RenderDevice->CreateComputePipeline(tp)) return false;
			tp->BindSamplers(0, sdfVolumes, sdfSamplers, false);
			tp->BindUniformBuffer(1, m_SDFClipmap->GetQueryUniformBuffer());
			tp->BindSamplers(2, radImages, radSamplers, false);
			tp->BindUniformBuffer(3, m_UniformBuffer);
			tp->BindSampler(4, m_BoundGBuffer0, gbClosest, true);
			tp->BindSampler(5, specSkyFB, specSkySampler, false);
			tp->BindUniformBuffer(6, cameraUBO);
			tp->BindStorageImage(7, rawFB, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
			tp->BindStorageImage(8, m_NormalDepthTargets[curr]->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
			tp->BindStorageBuffer(9, m_ResolveDispatchArgsBuffer, COMPUTE_RESOURCE_IN, false);
			tp->BindSampler(10, m_BoundHiZMinBuffer, m_BoundHiZSampler, true);
			tp->BindSampler(11, m_BoundGBuffer2, gbClosest, true);
			tp->BindSampler(12, m_BoundGBuffer3, gbClosest, true);
			tp->BindSampler(13, m_BoundGBuffer4, gbClosest, true);
			tp->BindSampler(14, m_BoundShadowMask, gbClosest, true);
			tp->BindSampler(15, m_HistoryTargets[prev]->GetFrameBuffer(), ptSampler, true);
			tp->BindStorageBuffer(16, KRenderGlobal::LightManager.GetLightDataBuffer(), COMPUTE_RESOURCE_IN, true);
			tp->BindStorageBuffer(17, KRenderGlobal::LightManager.GetShadowAtlasDataBuffer(), COMPUTE_RESOURCE_IN, true);
			tp->BindSampler(18, KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer(),
				KRenderGlobal::LightManager.GetShadowAtlasSampler(), true);
			tp->BindStorageBuffer(19, KRenderGlobal::LightManager.GetClusterLightGridBuffer(), COMPUTE_RESOURCE_IN, false);
			tp->BindStorageBuffer(20, KRenderGlobal::LightManager.GetClusterLightIndicesBuffer(), COMPUTE_RESOURCE_IN, false);
			tp->BindStorageBuffer(21, m_ReSTIRBuffers[curr], COMPUTE_RESOURCE_OUT, true);
			tp->BindStorageBuffer(22, m_ReSTIRBuffers[prev], COMPUTE_RESOURCE_IN, true);
			tp->BindSampler(23, m_NormalDepthTargets[prev]->GetFrameBuffer(), ptSampler, true);
			tp->BindSampler(24, m_BoundGBuffer1, gbClosest, true);
			if (!tp->Init("sdf/sdfgi_trace.comp", compileEnv, false))
			{
				SAFE_UNINIT(tp);
				return false;
			}
			tp->SetDebugName((label + slotTag + std::to_string(curr)).c_str());
			return true;
		};
		if (!initTrace(m_TracePipelines[sdfSlot][curr], env, "SDFGI_Trace_"))
		{
			for (auto& pipeline : m_TracePipelines[sdfSlot]) SAFE_UNINIT(pipeline);
			for (auto& pipeline : m_DefaultTracePipelines[sdfSlot]) SAFE_UNINIT(pipeline);
			return false;
		}

		auto& specialized = m_DefaultTracePipelines[sdfSlot][curr];
		SAFE_UNINIT(specialized);
		if (KRenderOptimizations::Get().specializeGI)
		{
			KShaderCompileEnvironment variant = env;
			variant.defines.Set(KShaderDefine::SDFGIDefaultRays, m_TraceScale >= 4 ? 1u : 2u);
			variant.defines.Set(KShaderDefine::SDFGIDefaultSteps, m_TraceScale >= 4 ? 20u : 36u);
			m_DefaultTraceScale[sdfSlot] = m_TraceScale;
			initTrace(specialized, variant, "SDFGI_DefaultTrace_");
		}

		SAFE_UNINIT(m_ReSTIRSpatialPipelines[sdfSlot][curr]);
		if (!KRenderGlobal::RenderDevice->CreateComputePipeline(m_ReSTIRSpatialPipelines[sdfSlot][curr]))
		{
			return false;
		}
		auto& sp = m_ReSTIRSpatialPipelines[sdfSlot][curr];
		sp->BindSamplers(0, sdfVolumes, sdfSamplers, false);
		sp->BindUniformBuffer(1, m_SDFClipmap->GetQueryUniformBuffer());
		sp->BindStorageBuffer(2, m_ReSTIRBuffers[curr], COMPUTE_RESOURCE_IN, true);
		sp->BindSampler(3, m_NormalDepthTargets[curr]->GetFrameBuffer(), ptSampler, true);
		sp->BindUniformBuffer(4, cameraUBO);
		sp->BindUniformBuffer(5, m_UniformBuffer);
		sp->BindStorageImage(6, rawFB, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		sp->BindStorageImage(7, m_RawSHDirTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, true);
		if (!sp->Init("sdf/sdfgi_restir_spatial.comp", env, false))
		{
			SAFE_UNINIT(m_ReSTIRSpatialPipelines[sdfSlot][0]);
			SAFE_UNINIT(m_ReSTIRSpatialPipelines[sdfSlot][1]);
			return false;
		}
		sp->SetDebugName(("SDFGI_ReSTIR_Spatial_" + slotTag + std::to_string(curr)).c_str());
	}
	return true;
}

bool KSDFGI::EnsureDebugResources()
{
	if (m_DebugTarget && m_DebugFromHistoryPipelines[0])
	{
		return true;
	}
	if (!KRenderGlobal::RenderDevice || !m_FinalMask || !m_RawTraceTarget || !m_BoundGBuffer0 ||
		!m_HistoryTargets[0] || !m_HistoryTargets[1] || !m_AtrousTargets[0] || !m_AtrousTargets[1])
	{
		return false;
	}
	auto* device = KRenderGlobal::RenderDevice;
	if (!m_DebugTarget)
	{
		if (!device->CreateRenderTarget(m_DebugTarget) ||
			!m_DebugTarget->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R8G8B8A8_UNORM))
		{
			SAFE_UNINIT(m_DebugTarget);
			return false;
		}
		m_DebugTarget->GetFrameBuffer()->SetDebugName("SDFGI_DebugTarget");
		m_DebugDrawer.UnInit();
		m_DebugDrawer.Init(m_DebugTarget->GetFrameBuffer(), 0.0f, 0.0f, 1.0f, 1.0f, false);
	}

	KShaderCompileEnvironment env;
	env.enableSourceDebug = false;
	env.defines.Set(KShaderDefine::SDFClipmapLevelCount, m_LevelCount);
	env.defines.Set(KShaderDefine::SDFGIClipmapLevelCount, m_LevelCount);

	std::vector<IKFrameBufferPtr> radImages(m_LevelCount);
	std::vector<IKSamplerPtr> radSamplers(m_LevelCount, *m_RadianceSampler);
	for (uint32_t l = 0; l < m_LevelCount; ++l)
	{
		radImages[l] = m_RadianceVolumes[l]->GetFrameBuffer();
	}
	IKSamplerPtr ptSampler = *m_ScreenPointSampler;
	IKSamplerPtr gbClosest = KRenderGlobal::GBuffer.GetClosestSampler();
	IKFrameBufferPtr finalFB = m_FinalMask->GetFrameBuffer();
	IKFrameBufferPtr rawFB = m_RawTraceTarget->GetFrameBuffer();
	IKFrameBufferPtr debugFB = m_DebugTarget->GetFrameBuffer();

	auto InitDebugPipe = [&](IKComputePipelinePtr& pipe, IKFrameBufferPtr denoisedFB, const std::string& name) -> bool
	{
		SAFE_UNINIT(pipe);
		if (!device->CreateComputePipeline(pipe))
		{
			return false;
		}
		pipe->BindSampler(0, finalFB, ptSampler, true);
		pipe->BindSampler(1, denoisedFB, ptSampler, true);
		pipe->BindSampler(2, rawFB, ptSampler, true);
		pipe->BindSampler(3, m_BoundGBuffer0, gbClosest, true);
		pipe->BindSamplers(4, radImages, radSamplers, false);
		pipe->BindUniformBuffer(5, m_UniformBuffer);
		pipe->BindStorageImage(6, debugFB, PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, true);
		if (!pipe->Init("sdf/sdfgi_debug.comp", env, false))
		{
			SAFE_UNINIT(pipe);
			return false;
		}
		pipe->SetDebugName(name.c_str());
		return true;
	};

	for (uint32_t curr = 0; curr < 2; ++curr)
	{
		if (!InitDebugPipe(m_DebugFromHistoryPipelines[curr], m_HistoryTargets[curr]->GetFrameBuffer(), "SDFGI_DebugHist_" + std::to_string(curr)) ||
			!InitDebugPipe(m_DebugFromAtrousPipelines[0][curr], m_AtrousTargets[0]->GetFrameBuffer(), "SDFGI_DebugA0_" + std::to_string(curr)) ||
			!InitDebugPipe(m_DebugFromAtrousPipelines[1][curr], m_AtrousTargets[1]->GetFrameBuffer(), "SDFGI_DebugA1_" + std::to_string(curr)))
		{
			return false;
		}
	}
	return true;
}

bool KSDFGI::ReconfigureFromClipmap()
{
	if (!m_SDFClipmap || !m_SDFClipmap->IsReady())
	{
		return false;
	}
	KGlobalSDFClipmap* clipmap = m_SDFClipmap;
	const uint32_t w = std::max(1u, m_FullWidth);
	const uint32_t h = std::max(1u, m_FullHeight);
	return Init(clipmap, w, h);
}

void KSDFGI::UnInit()
{
	m_DebugDrawer.UnInit();

	SAFE_UNINIT(m_InvalidatePipeline);
	SAFE_UNINIT(m_ResetArgsPipeline);
	for (auto& bounds : m_TraceBoundsPipelines) SAFE_UNINIT(bounds);
	SAFE_UNINIT(m_ResolvePipeline);
	SAFE_UNINIT(m_RadianceMipPipeline);
	for (uint32_t i = 0; i < 2; ++i)
	{
		SAFE_UNINIT(m_InjectPipelines[i]);
		SAFE_UNINIT(m_DefaultTracePipelines[0][i]);
		SAFE_UNINIT(m_DefaultTracePipelines[1][i]);
		SAFE_UNINIT(m_TracePipelines[0][i]);
		SAFE_UNINIT(m_TracePipelines[1][i]);
		SAFE_UNINIT(m_ReSTIRSpatialPipelines[0][i]);
		SAFE_UNINIT(m_ReSTIRSpatialPipelines[1][i]);
		SAFE_UNINIT(m_TemporalPipelines[i]);
		SAFE_UNINIT(m_AtrousFromHistoryPipelines[i]);
		SAFE_UNINIT(m_AtrousPingPipelines[i]);
		SAFE_UNINIT(m_AtrousPongPipelines[i]);
		SAFE_UNINIT(m_UpsampleFromHistoryPipelines[i]);
		SAFE_UNINIT(m_UpsampleFromAtrousPipelines[0][i]);
		SAFE_UNINIT(m_UpsampleFromAtrousPipelines[1][i]);
		SAFE_UNINIT(m_DebugFromHistoryPipelines[i]);
		SAFE_UNINIT(m_DebugFromAtrousPipelines[0][i]);
		SAFE_UNINIT(m_DebugFromAtrousPipelines[1][i]);
	}
	m_BoundSDFResourceRevision = 0;

	SAFE_UNINIT(m_RawTraceTarget);
	SAFE_UNINIT(m_RawSHDirTarget);
	for (auto& buf : m_ReSTIRBuffers)
	{
		SAFE_UNINIT(buf);
	}
	for (uint32_t i = 0; i < 2; ++i)
	{
		SAFE_UNINIT(m_HistoryTargets[i]);
		SAFE_UNINIT(m_SkyVisTargets[i]);
		SAFE_UNINIT(m_SHDirTargets[i]);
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
	m_BoundHiZMinBuffer = nullptr;
	m_BoundHiZSampler = nullptr;

	m_SDFClipmap = nullptr;
	m_Dimension = 0;
	m_RadDimension = 0;
	m_LevelCount = 0;
	m_RadianceGPUMemoryBytes = 0;
	m_ScratchGPUMemoryBytes = 0;
	m_LastFrameInvalidatedBoxes = 0;
	m_NeedFullRadianceClear = true;
	m_HistoryValid = false;
	m_HistorySlot = 0;
	m_FrameIndex = 0;
	m_LastExecutedFrameNum = UINT64_MAX;
	m_HasLastSunDir = false;
	m_LastSDFUpdateSequence = 0;
	m_LastMaterialRevision = 0;
	m_LastLightRevision = 0;
	m_LastDirLightCount = 0;
	m_LastLocalLightCount = 0;
	m_AdaptiveRadBoostFrames = 0;
	m_DynamicReactionFrames = 0;
	m_Initialized = false;
}

bool KSDFGI::RecreateScreenTargets(uint32_t width, uint32_t height)
{
	m_FullWidth = std::max(1u, width);
	m_FullHeight = std::max(1u, height);
	// Adaptive internal trace scale keeps diffuse GI resolution-independent (~518K trace pixels at 4K = 16x denser than Lumen 16x16 probes!)
	// while full-res 4K plane-distance joint-bilateral upsampling preserves razor-sharp geometric edges!
	if (m_FullWidth > 2880u || m_FullHeight > 1620u)
	{
		m_TraceScale = 4u;
	}
	else if (m_FullWidth > 2048u || m_FullHeight > 1200u)
	{
		m_TraceScale = 3u;
	}
	else
	{
		m_TraceScale = 2u;
	}
	m_HalfWidth = std::max(1u, (m_FullWidth + m_TraceScale - 1u) / m_TraceScale);
	m_HalfHeight = std::max(1u, (m_FullHeight + m_TraceScale - 1u) / m_TraceScale);

	m_DebugDrawer.UnInit();
	for (uint32_t i = 0; i < 2; ++i)
	{
		SAFE_UNINIT(m_DebugFromHistoryPipelines[i]);
		SAFE_UNINIT(m_DebugFromAtrousPipelines[0][i]);
		SAFE_UNINIT(m_DebugFromAtrousPipelines[1][i]);
	}
	SAFE_UNINIT(m_RawTraceTarget);
	SAFE_UNINIT(m_RawSHDirTarget);
	for (auto& buf : m_ReSTIRBuffers)
	{
		SAFE_UNINIT(buf);
	}
	for (uint32_t i = 0; i < 2; ++i)
	{
		SAFE_UNINIT(m_HistoryTargets[i]);
		SAFE_UNINIT(m_SkyVisTargets[i]);
		SAFE_UNINIT(m_SHDirTargets[i]);
		SAFE_UNINIT(m_NormalDepthTargets[i]);
		SAFE_UNINIT(m_AtrousTargets[i]);
	}
	SAFE_UNINIT(m_FinalMask);
	SAFE_UNINIT(m_DebugTarget);

	auto* device = KRenderGlobal::RenderDevice;
	if (!device->CreateRenderTarget(m_RawTraceTarget) ||
		!m_RawTraceTarget->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R16G16B16A16_FLOAT) ||
		!device->CreateRenderTarget(m_RawSHDirTarget) ||
		!m_RawSHDirTarget->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R8G8B8A8_UNORM))
	{
		return false;
	}
	m_RawTraceTarget->GetFrameBuffer()->SetDebugName("SDFGI_RawTrace");
	m_RawSHDirTarget->GetFrameBuffer()->SetDebugName("SDFGI_RawSHDir");

	const size_t restirBytes = size_t(m_HalfWidth) * size_t(m_HalfHeight) * 32u;
	std::vector<uint8_t> restirZeros(restirBytes, 0u);
	static const char* kReSTIRNames[2] = { "SDFGI_ReSTIR_Res0", "SDFGI_ReSTIR_Res1" };
	for (uint32_t i = 0; i < 2; ++i)
	{
		if (!device->CreateStorageBuffer(m_ReSTIRBuffers[i]) ||
			!m_ReSTIRBuffers[i]->InitMemory(restirBytes, restirZeros.data()) ||
			!m_ReSTIRBuffers[i]->InitDevice(false, false, true))
		{
			return false;
		}
		m_ReSTIRBuffers[i]->SetDebugName(kReSTIRNames[i]);
	}

	for (uint32_t i = 0; i < 2; ++i)
	{
		if (!device->CreateRenderTarget(m_HistoryTargets[i]) ||
			!m_HistoryTargets[i]->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R16G16B16A16_FLOAT) ||
			!device->CreateRenderTarget(m_SkyVisTargets[i]) ||
			!m_SkyVisTargets[i]->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R16_FLOAT) ||
			!device->CreateRenderTarget(m_SHDirTargets[i]) ||
			!m_SHDirTargets[i]->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R8G8B8A8_UNORM) ||
			!device->CreateRenderTarget(m_NormalDepthTargets[i]) ||
			!m_NormalDepthTargets[i]->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R16G16B16A16_FLOAT) ||
			!device->CreateRenderTarget(m_AtrousTargets[i]) ||
			!m_AtrousTargets[i]->InitFromStorage(m_HalfWidth, m_HalfHeight, 1, PF_R16G16B16A16_FLOAT))
		{
			return false;
		}
		m_HistoryTargets[i]->GetFrameBuffer()->SetDebugName(("SDFGI_History_" + std::to_string(i)).c_str());
		m_SkyVisTargets[i]->GetFrameBuffer()->SetDebugName(("SDFGI_SkyVis_" + std::to_string(i)).c_str());
		m_SHDirTargets[i]->GetFrameBuffer()->SetDebugName(("SDFGI_SHDir_" + std::to_string(i)).c_str());
		m_NormalDepthTargets[i]->GetFrameBuffer()->SetDebugName(("SDFGI_NormalDepth_" + std::to_string(i)).c_str());
		m_AtrousTargets[i]->GetFrameBuffer()->SetDebugName(("SDFGI_Atrous_" + std::to_string(i)).c_str());
	}

	if (!device->CreateRenderTarget(m_FinalMask) ||
		!m_FinalMask->InitFromStorage(m_FullWidth, m_FullHeight, 1, PF_R16G16B16A16_FLOAT))
	{
		return false;
	}
	m_FinalMask->GetFrameBuffer()->SetDebugName("SDFGI_FinalMask");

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
	IKRenderTargetPtr hiZMinRT = KRenderGlobal::HiZBuffer.GetMinBuffer();
	IKFrameBufferPtr hiZMinFB = hiZMinRT ? hiZMinRT->GetFrameBuffer() : nullptr;
	IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();

	if (!gb0 || !gb1 || !gb2 || !gb3 || !gb4 || !hiZMinFB || !hiZSampler)
	{
		return false;
	}
	IKFrameBufferPtr effectiveShadowMask = shadowMask ? shadowMask : gb0;

	IKSamplerPtr gbClosest = KRenderGlobal::GBuffer.GetClosestSampler();
	IKSamplerPtr ptSampler = *m_ScreenPointSampler;

	const bool dynamic = true;
	IKFrameBufferPtr rawFB = m_RawTraceTarget->GetFrameBuffer();
	IKFrameBufferPtr rawSHDirFB = m_RawSHDirTarget->GetFrameBuffer();
	IKFrameBufferPtr finalFB = m_FinalMask->GetFrameBuffer();
	IKFrameBufferPtr debugFB = m_DebugTarget ? m_DebugTarget->GetFrameBuffer() : nullptr;

	for (uint32_t curr = 0; curr < 2; ++curr)
	{
		const uint32_t prev = 1u - curr;
		IKFrameBufferPtr currHist = m_HistoryTargets[curr]->GetFrameBuffer();
		IKFrameBufferPtr prevHist = m_HistoryTargets[prev]->GetFrameBuffer();
		IKFrameBufferPtr currSkyVis = m_SkyVisTargets[curr]->GetFrameBuffer();
		IKFrameBufferPtr prevSkyVis = m_SkyVisTargets[prev]->GetFrameBuffer();
		IKFrameBufferPtr currSHDir = m_SHDirTargets[curr]->GetFrameBuffer();
		IKFrameBufferPtr prevSHDir = m_SHDirTargets[prev]->GetFrameBuffer();
		IKFrameBufferPtr currND = m_NormalDepthTargets[curr]->GetFrameBuffer();
		IKFrameBufferPtr prevND = m_NormalDepthTargets[prev]->GetFrameBuffer();
		IKFrameBufferPtr atrous0 = m_AtrousTargets[0]->GetFrameBuffer();
		IKFrameBufferPtr atrous1 = m_AtrousTargets[1]->GetFrameBuffer();

		m_InjectPipelines[curr]->BindSampler(0, gb0, gbClosest, dynamic);
		m_InjectPipelines[curr]->BindSampler(1, gb2, gbClosest, dynamic);
		m_InjectPipelines[curr]->BindSampler(2, gb3, gbClosest, dynamic);
		m_InjectPipelines[curr]->BindSampler(3, gb4, gbClosest, dynamic);
		m_InjectPipelines[curr]->BindSampler(4, effectiveShadowMask, gbClosest, dynamic);
		m_InjectPipelines[curr]->BindSampler(11, prevHist, ptSampler, dynamic);
		m_InjectPipelines[curr]->BindSampler(17, prevND, ptSampler, dynamic);

		for (uint32_t sdfSlot = 0; sdfSlot < 2; ++sdfSlot)
		{
			for (const auto& trace : { m_TracePipelines[sdfSlot][curr], m_DefaultTracePipelines[sdfSlot][curr] })
			{
				if (!trace) continue;
				trace->BindSampler(4, gb0, gbClosest, dynamic);
				trace->BindStorageImage(7, rawFB, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
				trace->BindStorageImage(8, currND, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
				trace->BindSampler(10, hiZMinFB, hiZSampler, dynamic);
				trace->BindSampler(11, gb2, gbClosest, dynamic);
				trace->BindSampler(12, gb3, gbClosest, dynamic);
				trace->BindSampler(13, gb4, gbClosest, dynamic);
				trace->BindSampler(14, effectiveShadowMask, gbClosest, dynamic);
				trace->BindSampler(15, prevHist, ptSampler, dynamic);
				trace->BindStorageBuffer(21, m_ReSTIRBuffers[curr], COMPUTE_RESOURCE_OUT, dynamic);
				trace->BindStorageBuffer(22, m_ReSTIRBuffers[prev], COMPUTE_RESOURCE_IN, dynamic);
				trace->BindSampler(23, prevND, ptSampler, dynamic);
				trace->BindSampler(24, gb1, gbClosest, dynamic);
			}
			if (m_ReSTIRSpatialPipelines[sdfSlot][curr])
			{
				m_ReSTIRSpatialPipelines[sdfSlot][curr]->BindStorageBuffer(2, m_ReSTIRBuffers[curr], COMPUTE_RESOURCE_IN, dynamic);
				m_ReSTIRSpatialPipelines[sdfSlot][curr]->BindSampler(3, currND, ptSampler, dynamic);
				m_ReSTIRSpatialPipelines[sdfSlot][curr]->BindStorageImage(6, rawFB, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
				m_ReSTIRSpatialPipelines[sdfSlot][curr]->BindStorageImage(7, rawSHDirFB, PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, dynamic);
			}
		}

		m_TemporalPipelines[curr]->BindSampler(0, rawFB, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindSampler(1, currND, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindSampler(2, prevHist, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindSampler(3, prevND, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindSampler(4, gb1, gbClosest, dynamic);
		m_TemporalPipelines[curr]->BindStorageImage(7, currHist, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
		m_TemporalPipelines[curr]->BindSampler(8, prevSkyVis, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindStorageImage(9, currSkyVis, PF_R16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
		m_TemporalPipelines[curr]->BindSampler(10, rawSHDirFB, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindSampler(11, prevSHDir, ptSampler, dynamic);
		m_TemporalPipelines[curr]->BindStorageImage(12, currSHDir, PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, dynamic);

		m_AtrousFromHistoryPipelines[curr]->BindSampler(0, currHist, ptSampler, dynamic);
		m_AtrousFromHistoryPipelines[curr]->BindSampler(1, currND, ptSampler, dynamic);
		m_AtrousFromHistoryPipelines[curr]->BindStorageImage(3, atrous0, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
		m_AtrousFromHistoryPipelines[curr]->BindSampler(4, currSkyVis, ptSampler, dynamic);

		m_AtrousPingPipelines[curr]->BindSampler(0, atrous0, ptSampler, dynamic);
		m_AtrousPingPipelines[curr]->BindSampler(1, currND, ptSampler, dynamic);
		m_AtrousPingPipelines[curr]->BindStorageImage(3, atrous1, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
		m_AtrousPingPipelines[curr]->BindSampler(4, currSkyVis, ptSampler, dynamic);

		m_AtrousPongPipelines[curr]->BindSampler(0, atrous1, ptSampler, dynamic);
		m_AtrousPongPipelines[curr]->BindSampler(1, currND, ptSampler, dynamic);
		m_AtrousPongPipelines[curr]->BindStorageImage(3, atrous0, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
		m_AtrousPongPipelines[curr]->BindSampler(4, currSkyVis, ptSampler, dynamic);

		auto BindUpsample = [&](IKComputePipelinePtr& pipe, IKFrameBufferPtr denoisedFB)
		{
			pipe->BindSampler(0, denoisedFB, ptSampler, dynamic);
			pipe->BindSampler(2, currND, ptSampler, dynamic);
			pipe->BindSampler(3, gb0, gbClosest, dynamic);
			pipe->BindSampler(4, gb2, gbClosest, dynamic);
			pipe->BindStorageImage(7, finalFB, PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, dynamic);
			pipe->BindSampler(10, currSkyVis, ptSampler, dynamic);
			pipe->BindSampler(11, currSHDir, ptSampler, dynamic);
		};
		BindUpsample(m_UpsampleFromHistoryPipelines[curr], currHist);
		BindUpsample(m_UpsampleFromAtrousPipelines[0][curr], atrous0);
		BindUpsample(m_UpsampleFromAtrousPipelines[1][curr], atrous1);

		if (debugFB)
		{
			auto BindDebug = [&](IKComputePipelinePtr& pipe, IKFrameBufferPtr denoisedFB)
			{
				if (!pipe) return;
				pipe->BindSampler(0, finalFB, ptSampler, dynamic);
				pipe->BindSampler(1, denoisedFB, ptSampler, dynamic);
				pipe->BindSampler(2, rawFB, ptSampler, dynamic);
				pipe->BindSampler(3, gb0, gbClosest, dynamic);
				pipe->BindStorageImage(6, debugFB, PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, dynamic);
			};
			BindDebug(m_DebugFromHistoryPipelines[curr], currHist);
			BindDebug(m_DebugFromAtrousPipelines[0][curr], atrous0);
			BindDebug(m_DebugFromAtrousPipelines[1][curr], atrous1);
		}
	}

	m_BoundGBuffer0 = gb0;
	m_BoundGBuffer1 = gb1;
	m_BoundGBuffer2 = gb2;
	m_BoundGBuffer3 = gb3;
	m_BoundGBuffer4 = gb4;
	m_BoundShadowMask = effectiveShadowMask;
	m_BoundHiZMinBuffer = hiZMinFB;
	m_BoundHiZSampler = hiZSampler;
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
	const bool wasQuarterResolution = m_TraceScale >= 4u;
	if (!RecreateScreenTargets(width, height) || !BindScreenTargetsToPipelines())
	{
		UnInit();
		return;
	}
	// Rebuild only when the compiled ray/step budget changes, after the device wait above.
	if (KRenderOptimizations::Get().specializeGI && wasQuarterResolution != (m_TraceScale >= 4u) &&
		(!RebuildSDFTracePipelines(0) || (m_SDFClipmap->HasFloodResources() && !RebuildSDFTracePipelines(1))))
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

void KSDFGI::UpdateUniformBuffer(KRHICommandList& commandList, const glm::vec3& sunDirToLight, bool hasShadowMask, bool allowMultiBounce, bool dynamicReaction)
{
	const KClipmapGrid& grid = m_SDFClipmap->GetGrid();
	const uint32_t outerLevel = m_LevelCount - 1u;
	const float maxTraceDist = grid.GetLevel(outerLevel).GetWorldExtent() * 1.25f;

	float specMaxLod = 4.0f;
	if (IKTexturePtr specTex = KRenderGlobal::CubeMap.GetSpecularIrradiance())
	{
		if (IKFrameBufferPtr specFB = specTex->GetFrameBuffer())
		{
			specMaxLod = static_cast<float>(std::max<uint32_t>(specFB->GetMipmaps(), 1u) - 1u);
		}
	}

	KSDFGIUniformGPU ubo{};
	for (uint32_t i = 0; i < m_LevelCount && i < KClipmapGrid::MAX_LEVELS; ++i)
	{
		const KClipmapLevelState& lvl = grid.GetLevel(i);
		ubo.levelMinAndVoxelSize[i] = glm::vec4(lvl.GetWorldMin(), lvl.voxelSize);
		ubo.levelMaxAndExtent[i] = glm::vec4(lvl.GetWorldMax(), lvl.GetWorldExtent());
		ubo.logicalMinAndDim[i] = glm::ivec4(lvl.logicalBounds.min, static_cast<int32_t>(lvl.dimension));
	}
	ubo.floodCenter = glm::vec4(m_SDFClipmap->GetFloodCenter(), static_cast<float>(m_Dimension));
	// Consistent 2x ray reduction with ReSTIR GI across resolutions: 2 antithetic candidate rays at 1080p (vs 4),
	// and 1 candidate ray at 4K (vs 2) to stay well under the 2.00 ms 4K hardware budget.
	const uint32_t effectiveRays = m_EnableReSTIR
		? ((m_TraceScale >= 4u) ? 1u : std::max(1u, std::min(8u, (m_RaysPerPixel + 1u) >> 1u)))
		: ((m_TraceScale >= 4u)
			? std::max(1u, (m_RaysPerPixel + 1u) >> 1u)
			: ((m_TraceScale == 3u && m_RaysPerPixel == 4u) ? 3u : std::max(1u, std::min(16u, m_RaysPerPixel))));
	const uint32_t effectiveMaxSteps = (m_TraceScale >= 4u)
		? std::min(std::max(8u, m_MaxTraceSteps), 20u)
		: std::max(8u, m_MaxTraceSteps);
	ubo.gridAndFrame = glm::uvec4(m_RadDimension, m_LevelCount, m_FrameIndex, effectiveMaxSteps);
	ubo.screenAndHalfSize = glm::uvec4(m_FullWidth, m_FullHeight, m_HalfWidth, m_HalfHeight);
	ubo.traceConfig = glm::vec4(
		static_cast<float>(std::min(16u, effectiveRays)),
		m_NormalBiasVoxels,
		m_GIIntensity,
		m_SkyIntensity);
	const uint32_t atrousPasses = std::min(m_AtrousPasses, 4u);
	ubo.denoiseConfig = glm::vec4(
		m_TemporalAlpha,
		m_HistoryMaxFrames,
		m_AtrousNormalSigma,
		(atrousPasses == 0u) ? -std::max(std::abs(m_AtrousDepthSigma), 1e-4f) : std::abs(m_AtrousDepthSigma));
	ubo.sunDirAndRadAlpha = glm::vec4(sunDirToLight, m_RadianceTemporalAlpha);
	const uint32_t frameFlags = (m_HistoryValid ? 1u : 0u) | (hasShadowMask ? 2u : 0u) | (allowMultiBounce ? 4u : 0u) |
		(m_EnableReSTIR ? 8u : 0u) | (dynamicReaction ? 16u : 0u);
	ubo.debugAndSlice = glm::uvec4(
		m_DebugView,
		std::min(m_SliceLevel, m_LevelCount - 1u),
		std::min(m_SliceAxis, 2u),
		frameFlags);
	ubo.slicePosAndMaxDist = glm::vec4(
		std::max(0.0f, std::min(1.0f, m_SlicePosition)),
		maxTraceDist,
		m_BounceDiffuseIBL ? 1.0f : 0.0f,
		specMaxLod);

	commandList.UpdateUniformBuffer(m_UniformBuffer, &ubo, 0, sizeof(ubo));
}

void KSDFGI::DispatchInvalidate(KRHICommandList& commandList, uint32_t level, const KClipmapIntBox& sdfLogicalBox)
{
	if (sdfLogicalBox.IsEmpty() || level >= m_LevelCount)
	{
		return;
	}
	const KClipmapLevelState& lvl = m_SDFClipmap->GetGrid().GetLevel(level);
	const glm::ivec3 radLvlMin(
		FloorDivPow2(lvl.logicalBounds.min.x, m_RadShift),
		FloorDivPow2(lvl.logicalBounds.min.y, m_RadShift),
		FloorDivPow2(lvl.logicalBounds.min.z, m_RadShift));
	const KClipmapIntBox radLvlBounds(radLvlMin, radLvlMin + glm::ivec3(static_cast<int32_t>(m_RadDimension)));

	const glm::ivec3 radMin(
		FloorDivPow2(sdfLogicalBox.min.x, m_RadShift),
		FloorDivPow2(sdfLogicalBox.min.y, m_RadShift),
		FloorDivPow2(sdfLogicalBox.min.z, m_RadShift));
	const glm::ivec3 radMax(
		CeilDivPow2(sdfLogicalBox.max.x, m_RadShift),
		CeilDivPow2(sdfLogicalBox.max.y, m_RadShift),
		CeilDivPow2(sdfLogicalBox.max.z, m_RadShift));
	const KClipmapIntBox radBox = KClipmapIntBox(radMin, radMax).Intersect(radLvlBounds);
	if (radBox.IsEmpty())
	{
		return;
	}

	const glm::ivec3 extent = radBox.Extent();
	SDFGIInvalidateParamsGPU params{};
	params.logicalMinAndDim = glm::ivec4(radBox.min, static_cast<int32_t>(m_RadDimension));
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

	IKRenderTargetPtr gbRT0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0);
	IKRenderTargetPtr gbRT1 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1);
	IKRenderTargetPtr gbRT2 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2);
	IKRenderTargetPtr gbRT3 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3);
	IKRenderTargetPtr gbRT4 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET4);
	IKRenderTargetPtr hiZMinRT = KRenderGlobal::HiZBuffer.GetMinBuffer();
	IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();
	if (!gbRT0 || !gbRT1 || !gbRT2 || !gbRT3 || !gbRT4 || !hiZMinRT || !hiZSampler)
	{
		m_HistoryValid = false;
		return;
	}
	IKFrameBufferPtr gb0 = gbRT0->GetFrameBuffer();
	IKFrameBufferPtr gb1 = gbRT1->GetFrameBuffer();
	IKFrameBufferPtr gb2 = gbRT2->GetFrameBuffer();
	IKFrameBufferPtr gb3 = gbRT3->GetFrameBuffer();
	IKFrameBufferPtr gb4 = gbRT4->GetFrameBuffer();
	IKFrameBufferPtr hiZMinFB = hiZMinRT->GetFrameBuffer();
	IKRenderTargetPtr shadowRT = KRenderGlobal::CascadedShadowMap.GetFinalMask();
	IKFrameBufferPtr actualShadowMask = shadowRT ? shadowRT->GetFrameBuffer() : nullptr;
	IKFrameBufferPtr shadowMask = actualShadowMask ? actualShadowMask : gb0;
	const uint32_t hasShadowMask = actualShadowMask ? 1u : 0u;
	if (gb0 != m_BoundGBuffer0 || gb1 != m_BoundGBuffer1 || gb2 != m_BoundGBuffer2 ||
		gb3 != m_BoundGBuffer3 || gb4 != m_BoundGBuffer4 || shadowMask != m_BoundShadowMask ||
		hiZMinFB != m_BoundHiZMinBuffer || hiZSampler != m_BoundHiZSampler)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		if (!BindScreenTargetsToPipelines())
		{
			return;
		}
	}

	const uint64_t sdfRev = m_SDFClipmap->GetSDFResourceRevision();
	const bool revChanged = (m_BoundSDFResourceRevision != sdfRev);
	const bool needSlot1 = m_SDFClipmap->HasFloodResources() &&
		(!m_TraceBoundsPipelines[1] || !m_TracePipelines[1][0] || !m_TracePipelines[1][1] ||
		 !m_ReSTIRSpatialPipelines[1][0] || !m_ReSTIRSpatialPipelines[1][1]);
	if (revChanged || needSlot1)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		if (revChanged && !RebuildSDFTracePipelines(0u)) return;
		if (m_SDFClipmap->HasFloodResources())
		{
			if (!RebuildSDFTracePipelines(1u)) return;
		}
		else if (revChanged)
		{
			SAFE_UNINIT(m_TraceBoundsPipelines[1]);
			for (uint32_t i = 0; i < 2; ++i)
			{
				SAFE_UNINIT(m_TracePipelines[1][i]);
				SAFE_UNINIT(m_DefaultTracePipelines[1][i]);
				SAFE_UNINIT(m_ReSTIRSpatialPipelines[1][i]);
			}
			m_DefaultTraceScale[1] = 0u;
		}
		m_BoundSDFResourceRevision = sdfRev;
	}

	if (m_LastExecutedFrameNum == UINT64_MAX ||
		uint32_t(KRenderGlobal::CurrentFrameNum - m_LastExecutedFrameNum) != 1u)
	{
		m_HistoryValid = false;
	}
	m_LastExecutedFrameNum = KRenderGlobal::CurrentFrameNum;

	glm::vec3 sunForward = KRenderGlobal::CascadedShadowMap.GetCamera().GetForward();
	float sunLenSq = glm::dot(sunForward, sunForward);
	glm::vec3 sunDirToLight = (sunLenSq > 1e-8f) ? (-sunForward / std::sqrt(sunLenSq)) : glm::vec3(0.0f, 1.0f, 0.0f);

	// Smooth continuous Time-of-Day sweeps adapt via multi-frame elevated EMA (16 frames covers full L1-L3 stride^2)
	// while discrete light count changes, material changes, or cumulative >= ~25 deg sun drift trigger a clean cache reset.
	float frameRadAlpha = m_RadianceTemporalAlpha;
	const KLightStats lightStats = KRenderGlobal::LightManager.GetStats();
	const uint32_t localLightCount = lightStats.pointCount + lightStats.spotCount + lightStats.areaCount;
	const uint32_t dirLightCount = lightStats.directionalCount;

	bool majorLightDiscontinuity = false;
	if (!m_HasLastSunDir)
	{
		m_NeedFullRadianceClear = true;
		m_LastSunDirToLight = sunDirToLight;
		m_LastCacheClearSunDir = sunDirToLight;
		m_LastDirLightCount = dirLightCount;
		m_LastLocalLightCount = localLightCount;
		m_HasLastSunDir = true;
	}
	else
	{
		if (localLightCount != m_LastLocalLightCount || dirLightCount != m_LastDirLightCount)
		{
			m_NeedFullRadianceClear = true;
			const int32_t localDelta = std::abs(static_cast<int32_t>(localLightCount) - static_cast<int32_t>(m_LastLocalLightCount));
			if ((localLightCount == 0u && m_LastLocalLightCount > 0u) || localDelta >= 4 || dirLightCount != m_LastDirLightCount)
			{
				majorLightDiscontinuity = true;
			}
			m_LastDirLightCount = dirLightCount;
			m_LastLocalLightCount = localLightCount;
		}
		const float stepCos = glm::dot(sunDirToLight, m_LastSunDirToLight);
		const float cumCos = glm::dot(sunDirToLight, m_LastCacheClearSunDir);
		if (stepCos < 0.94f || cumCos < 0.90f)
		{
			m_NeedFullRadianceClear = true;
			m_LastSunDirToLight = sunDirToLight;
			m_LastCacheClearSunDir = sunDirToLight;
		}
		else if (stepCos < 0.99995f)
		{
			m_AdaptiveRadBoostFrames = std::max(m_AdaptiveRadBoostFrames, 16u);
			m_LastSunDirToLight = sunDirToLight;
		}
	}
	if (materialRevision != m_LastMaterialRevision)
	{
		m_NeedFullRadianceClear = true;
		m_LastMaterialRevision = materialRevision;
	}
	const uint64_t lightRevision = KRenderGlobal::LightManager.GetLightRevision();
	if (lightRevision != m_LastLightRevision)
	{
		m_AdaptiveRadBoostFrames = std::max(m_AdaptiveRadBoostFrames, 16u);
		if (KRenderGlobal::LightManager.WasLastFrameLightMotionSignificant())
		{
			m_DynamicReactionFrames = std::max(m_DynamicReactionFrames, 8u);
		}
		m_LastLightRevision = lightRevision;
	}
	const bool hasDynamicEntities = !m_SDFClipmap->GetLastFrameEntityDirtyBoxes().empty();
	if (hasDynamicEntities)
	{
		// Dynamic emissives or moving occluders can rapidly alter static-surface indirect radiance even when localLightCount == 0.
		m_AdaptiveRadBoostFrames = std::max(m_AdaptiveRadBoostFrames, 6u);
	}

	const KClipmapGrid& grid = m_SDFClipmap->GetGrid();
	const uint64_t sdfSeq = m_SDFClipmap->GetUpdateSequence();
	if (m_SDFClipmap->WasLastFrameFullRebuild() ||
		(m_LastSDFUpdateSequence != 0u && sdfSeq != m_LastSDFUpdateSequence && sdfSeq != m_LastSDFUpdateSequence + 1u))
	{
		m_NeedFullRadianceClear = true;
		m_HistoryValid = false;
	}
	if (majorLightDiscontinuity)
	{
		// Instant blackout / bulk light toggle: break temporal & multi-bounce feedback immediately (0 zombie glow).
		m_HistoryValid = false;
	}

	const bool isFullClearFrame = m_NeedFullRadianceClear;
	const bool adaptiveBoostActive = (m_AdaptiveRadBoostFrames > 0u);
	const bool dynamicReaction = (m_DynamicReactionFrames > 0u);
	float frameMipAlpha = 0.45f;
	if (isFullClearFrame)
	{
		m_LastCacheClearSunDir = sunDirToLight;
		m_AdaptiveRadBoostFrames = std::max(m_AdaptiveRadBoostFrames, 4u);
		frameRadAlpha = 1.0f;
		frameMipAlpha = 1.0f;
	}
	else if (adaptiveBoostActive)
	{
		// Keep global radiance EMA smooth (0.28-0.35) when lights/movers animate so distant car headlights
		// never cause strided-injection phase strobing on static neon signs; fast decay is handled per-voxel in Resolve!
		frameRadAlpha = std::max(frameRadAlpha, (localLightCount > 0u || hasDynamicEntities) ? 0.28f : 0.38f);
		frameMipAlpha = (localLightCount > 0u || hasDynamicEntities) ? 0.38f : 0.40f;
		--m_AdaptiveRadBoostFrames;
	}
	if (dynamicReaction && !isFullClearFrame)
	{
		// Keep global radiance EMA moderate so moving lights never strobe static buildings.
		frameRadAlpha = std::max(frameRadAlpha, 0.35f);
		frameMipAlpha = std::max(frameMipAlpha, 0.45f);
		--m_DynamicReactionFrames;
	}

	// Gate multi-bounce feedback off on full-clear frames so pre-clear / pre-blackout PrevHistoryInput
	// can NEVER be re-injected back into a freshly cleared 3D radiance cache!
	const bool allowMultiBounce = m_HistoryValid && !isFullClearFrame;
	UpdateUniformBuffer(commandList, sunDirToLight, hasShadowMask != 0u, allowMultiBounce, dynamicReaction);

	const uint32_t currSlot = m_HistorySlot;
	const uint32_t halfGX = KMath::DivideAndRoundUp(m_HalfWidth, 8u);
	const uint32_t halfGY = KMath::DivideAndRoundUp(m_HalfHeight, 8u);
	const uint32_t upsampleGX = KMath::DivideAndRoundUp(m_FullWidth, 16u);
	const uint32_t upsampleGY = KMath::DivideAndRoundUp(m_FullHeight, 8u);
	const uint32_t fullGX = KMath::DivideAndRoundUp(m_FullWidth, 8u);
	const uint32_t fullGY = KMath::DivideAndRoundUp(m_FullHeight, 8u);

	commandList.BeginDebugMarker("SDFGI", glm::vec4(0.95f, 0.55f, 0.15f, 1.0f));

	// Stage 1: Directional Radiance Cache Invalidation + ResetArgs (share one barrier!)
	uint32_t scrolledLevelMask = 0u;
	{
		commandList.BeginDebugMarker("SDFGI_Invalidate", glm::vec4(0.9f, 0.25f, 0.25f, 1.0f));
		commandList.Execute(m_ResetArgsPipeline, 1u, 1u, 1u);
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
			for (const auto& rec : m_SDFClipmap->GetLastFrameScrollDirtyBoxes())
			{
				DispatchInvalidate(commandList, rec.level, rec.logicalBox);
				if (rec.level < 32u)
				{
					scrolledLevelMask |= (1u << rec.level);
				}
			}
			for (const KAABBBox& entityBox : m_SDFClipmap->GetLastFrameEntityDirtyBoxes())
			{
				const glm::vec3 ext = entityBox.GetMax() - entityBox.GetMin();
				const float maxExt = std::max({ ext.x, ext.y, ext.z });
				for (uint32_t level = 0; level < m_LevelCount; ++level)
				{
					const float sdfVox = grid.GetLevel(level).voxelSize;
					const float radVox = sdfVox * (static_cast<float>(m_Dimension) / static_cast<float>(std::max(1u, m_RadDimension)));
					// Only invalidate clipmap levels that resolve this moving entity (prevents small vehicles from wiping
					// hundreds of units of adjacent static skyscraper radiance in L2/L3 every frame).
					if (level > 0u && maxExt < 0.75f * radVox)
					{
						continue;
					}
					const float margin = radVox * 0.5f;
					KClipmapIntBox clipped;
					if (grid.ClipWorldBoxToLevel(level, entityBox, margin, clipped))
					{
						DispatchInvalidate(commandList, level, clipped);
					}
				}
			}
		}
		m_LastSDFUpdateSequence = sdfSeq;
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
	}

	// Stage 2: 6-Face Directional Multi-Bounce Screen Injection + Active-Voxel Resolve
	{
		commandList.BeginDebugMarker("SDFGI_InjectResolve", glm::vec4(0.95f, 0.75f, 0.20f, 1.0f));

		const uint32_t baseStride = std::min(4u, std::max(m_TraceScale, std::max(1u, m_InjectStride)));
		const uint32_t maxDynamicStride = (m_TraceScale >= 4u) ? (adaptiveBoostActive ? 4u : 8u) : (adaptiveBoostActive ? 2u : 4u);
		const uint32_t clearL0Stride = (m_TraceScale >= 4u) ? 2u : 1u;
		// At 4K (m_TraceScale >= 4), always inject L0 every frame while time-slicing coarse L1-L3 (plus any level that actually scrolled).
		// Small moving-entity AABB invalidations do NOT force all 4 coarse levels to re-inject simultaneously!
		const bool sliceCoarse4K = (m_TraceScale >= 4u) && !isFullClearFrame;
		const uint32_t activeCoarseLevel = (m_LevelCount > 1u) ? (1u + (m_FrameIndex % (m_LevelCount - 1u))) : 0u;
		for (uint32_t level = 0; level < m_LevelCount; ++level)
		{
			const bool levelScrolled = (level < 32u) && ((scrolledLevelMask & (1u << level)) != 0u);
			if (sliceCoarse4K && level > 0u && level != activeCoarseLevel && !levelScrolled)
			{
				continue;
			}
			const uint32_t levelStride = isFullClearFrame
				? ((level == 0u) ? clearL0Stride : std::min(baseStride, clearL0Stride << level))
				: ((sliceCoarse4K && level > 0u) ? 8u : std::min(maxDynamicStride, baseStride << level));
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
				commandList.Execute(m_InjectPipelines[currSlot], injectGX, injectGY, 1u, &injectUsage);
			}

			commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER,
				PIPELINE_STAGE_DRAW_INDIRECT | PIPELINE_STAGE_COMPUTE_SHADER);

			SDFGIResolveParamsGPU resolveParams{};
			resolveParams.dimAndLevel = glm::uvec4(m_RadDimension, level, 0u, 0u);
			resolveParams.blendParams = glm::vec4(frameRadAlpha, dynamicReaction ? 1.0f : 0.0f, 0.0f, 0.0f);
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

	// Stage 2b: Coarse-Level Directional Mip Propagation (L0 -> L1 -> L2 -> L3)
	// Preserves fine-level radiance persistently in coarser levels as camera moves forward!
	// Dispatches 6 directional faces in parallel along Z for high SM occupancy; time-slices steady 4K frames.
	if (m_LevelCount > 1u && m_RadianceMipPipeline)
	{
		commandList.BeginDebugMarker("SDFGI_RadianceMip", glm::vec4(0.90f, 0.65f, 0.15f, 1.0f));
		const uint32_t halfRadDim = std::max(1u, (m_RadDimension >> 1u) + 1u);
		const uint32_t mipGroups = KMath::DivideAndRoundUp(halfRadDim, 4u);
		const bool steadyMipSlice = (m_TraceScale >= 4u) && !isFullClearFrame;
		const uint32_t activeMipDst = 1u + (m_FrameIndex % (m_LevelCount - 1u));
		for (uint32_t dstLevel = 1u; dstLevel < m_LevelCount; ++dstLevel)
		{
			if (steadyMipSlice && dstLevel != activeMipDst)
			{
				continue;
			}
			SDFGIMipParamsGPU mipParams{};
			mipParams.srcDstDim = glm::uvec4(dstLevel - 1u, dstLevel, m_RadDimension, halfRadDim);
			mipParams.mipConfig = glm::vec4(frameMipAlpha, 0.0f, 0.0f, 0.0f);
			KDynamicConstantBufferUsage mipUsage;
			mipUsage.binding = 2;
			mipUsage.range = sizeof(mipParams);
			if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&mipParams, mipUsage))
			{
				commandList.Execute(m_RadianceMipPipeline, mipGroups, mipGroups, mipGroups * RADIANCE_FACES, &mipUsage);
				commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
			}
		}
		commandList.EndDebugMarker();
	}

	// Stage 3: Half-res Hybrid Screen-Space Contact + Global SDF Diffuse & Sky Trace (+ Optional 1-Ray ReSTIR GI)
	const uint32_t sdfSlot = (m_SDFClipmap->GetActiveSDFSlot() == 1u && m_TracePipelines[1][currSlot]) ? 1u : 0u;
	{
		commandList.BeginDebugMarker("SDFGI_Trace", glm::vec4(0.25f, 0.85f, 0.45f, 1.0f));
		if (m_SkyIntensity <= 0.0f)
		{
			const uint32_t groups = KMath::DivideAndRoundUp(m_Dimension, 8u);
			commandList.Execute(m_TraceBoundsPipelines[sdfSlot], groups, groups, groups * m_LevelCount);
			commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		}
		// Resize or a runtime quality edit must never silently change the GI budget.
		const auto& specialized = m_DefaultTracePipelines[sdfSlot][currSlot];
		const bool useDefault = specialized && m_EnableReSTIR && m_RaysPerPixel == 4u &&
			m_MaxTraceSteps == 36u && (m_DefaultTraceScale[sdfSlot] >= 4u) == (m_TraceScale >= 4u);
		commandList.Execute(useDefault ? specialized : m_TracePipelines[sdfSlot][currSlot], halfGX, halfGY, 1u);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
	}

	if (m_EnableReSTIR && m_ReSTIRSpatialPipelines[sdfSlot][currSlot])
	{
		commandList.BeginDebugMarker("SDFGI_ReSTIR_Spatial", glm::vec4(0.15f, 0.80f, 0.88f, 1.0f));
		commandList.Execute(m_ReSTIRSpatialPipelines[sdfSlot][currSlot], halfGX, halfGY, 1u);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
	}

	// Stage 4: Half-res Temporal Accumulation (Irradiance + Macro Sky Visibility)
	{
		commandList.BeginDebugMarker("SDFGI_Temporal", glm::vec4(0.25f, 0.70f, 0.95f, 1.0f));
		commandList.Execute(m_TemporalPipelines[currSlot], halfGX, halfGY, 1u);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
	}

	// Stage 5: Plane-Distance Edge-Stopping A-Trous Spatial Filter (co-filters rgb + skyVis).
	// ReSTIR spatial MIS already covers a 9x9 trace-pixel disk, so 3 passes (step=1,2,4) preserve crisp contact GI & save 1 pass!
	const uint32_t atrousPasses = std::min(m_AtrousPasses, 4u);
	uint32_t finalAtrousSlot = 0u;
	if (atrousPasses > 0u)
	{
		commandList.BeginDebugMarker("SDFGI_Atrous", glm::vec4(0.65f, 0.45f, 0.95f, 1.0f));
		for (uint32_t pass = 0; pass < atrousPasses; ++pass)
		{
			SDFGIAtrousParamsGPU params{};
			params.sizeAndStep = glm::uvec4(m_HalfWidth, m_HalfHeight, 1u << pass, (pass == 0u) ? 1u : 0u);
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

	// Stage 6: Full-res Plane-Distance Joint-Bilateral Upsample (16x8 WG, pure hot-path!) + Albedo Re-modulation
	{
		commandList.BeginDebugMarker("SDFGI_Upsample", glm::vec4(0.95f, 0.35f, 0.70f, 1.0f));
		IKComputePipelinePtr& upsamplePipe = (atrousPasses == 0u)
			? m_UpsampleFromHistoryPipelines[currSlot]
			: m_UpsampleFromAtrousPipelines[finalAtrousSlot][currSlot];
		commandList.Execute(upsamplePipe, upsampleGX, upsampleGY, 1u);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
	}

	// Stage 6b: Optional Debug View Pass (lazy-allocated & dispatched ONLY when m_DebugView != DV_OFF!)
	if (m_DebugView != DV_OFF)
	{
		if (!m_DebugTarget || !m_DebugFromHistoryPipelines[currSlot])
		{
			commandList.Flush(RHICommandFlush::FlushRHIThread);
			EnsureDebugResources();
		}
		IKComputePipelinePtr& debugPipe = (atrousPasses == 0u)
			? m_DebugFromHistoryPipelines[currSlot]
			: m_DebugFromAtrousPipelines[finalAtrousSlot][currSlot];
		if (debugPipe)
		{
			commandList.BeginDebugMarker("SDFGI_Debug", glm::vec4(0.85f, 0.85f, 0.25f, 1.0f));
			commandList.Execute(debugPipe, fullGX, fullGY, 1u);
			commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER);
			commandList.EndDebugMarker();
		}
	}

	commandList.EndDebugMarker();

	m_HistorySlot = 1u - m_HistorySlot;
	m_HistoryValid = true;
	++m_FrameIndex;
}

bool KSDFGI::DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	m_DebugDrawer.GetEnable() = IsActive() && (m_DebugView != DV_OFF) && (m_DebugTarget != nullptr);
	return m_DebugDrawer.Render(renderPass, commandList);
}
