#include "KGlobalSDFClipmap.h"
#include "Internal/ECS/Component/KRenderComponent.h"
#include "Internal/ECS/Component/KTransformComponent.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/KRenderThread.h"
#include "Internal/Render/KRenderUtil.h"
#include "Internal/SDF/KMeshSDFManager.h"
#include "KBase/Publish/KMath.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
	struct SDFUpdateParamsGPU
	{
		glm::ivec4 dirtyMinAndLevel;
		glm::ivec4 dirtyExtentAndDim;
		glm::vec4 voxelSizeAndTrunc;
		glm::uvec4 instanceRange;
	};
	static_assert(sizeof(SDFUpdateParamsGPU) == 64, "SDFUpdateParamsGPU layout mismatch");

	struct SDFSliceDebugParamsGPU
	{
		glm::ivec4 logicalMinAndDim;
		glm::uvec4 outputSizeLevelAxis;
		glm::vec4 slicePosAndTrunc;
	};
	static_assert(sizeof(SDFSliceDebugParamsGPU) == 48, "SDFSliceDebugParamsGPU layout mismatch");

	struct SDFTraceDebugParamsGPU
	{
		glm::uvec4 sizeModeMaxSteps;
		glm::vec4 traceRange;
	};
	static_assert(sizeof(SDFTraceDebugParamsGPU) == 32, "SDFTraceDebugParamsGPU layout mismatch");

	struct SDFFloodLevelGPU
	{
		glm::ivec4 currentMinAndDim;
		glm::ivec4 currentMaxAndFullReset;
		glm::ivec4 previousMinAndHistoryValid;
		glm::ivec4 previousMaxAndReserved;
		glm::vec4 voxelSizeAndTrunc;
	};
	static_assert(sizeof(SDFFloodLevelGPU) == 80, "SDFFloodLevelGPU must match GLSL SDFFloodLevelDesc");

	struct SDFFloodGridGPU
	{
		SDFFloodLevelGPU levels[KClipmapGrid::MAX_LEVELS];
		glm::uvec4 gridAndRenderSize;
		glm::uvec4 floodConfig;
		glm::vec4 tolerances;
	};
	static_assert(sizeof(SDFFloodGridGPU) == 688, "SDFFloodGridGPU must match GLSL SDFFloodGridUBO");

	constexpr uint32_t MAX_FLOOD_DIRTY_BOXES = 128u;
	struct SDFFloodDirtyBoxesGPU
	{
		glm::vec4 minBoxes[MAX_FLOOD_DIRTY_BOXES];
		glm::vec4 maxBoxes[MAX_FLOOD_DIRTY_BOXES];
	};
	static_assert(sizeof(SDFFloodDirtyBoxesGPU) == MAX_FLOOD_DIRTY_BOXES * 32u, "SDFFloodDirtyBoxesGPU size mismatch");

	float ComputeMinAxisScale(const glm::mat4& transform)
	{
		const float sx = glm::length(glm::vec3(transform[0]));
		const float sy = glm::length(glm::vec3(transform[1]));
		const float sz = glm::length(glm::vec3(transform[2]));
		const float minScale = std::min(sx, std::min(sy, sz));
		return (std::isfinite(minScale) && minScale > 1e-5f) ? minScale : 1.0f;
	}

	bool MatricesDiffer(const glm::mat4& a, const glm::mat4& b)
	{
		return std::memcmp(&a[0][0], &b[0][0], sizeof(glm::mat4)) != 0;
	}
}

KGlobalSDFClipmap::KGlobalSDFClipmap()
{
	m_OnSceneChangedFunc = [this](EntitySceneOp op, IKEntity* entity)
	{
		OnSceneChanged(op, entity);
	};
	m_OnRenderComponentChangedFunc = [this](IKRenderComponent* comp, bool init)
	{
		OnRenderComponentChanged(comp, init);
	};
}

KGlobalSDFClipmap::~KGlobalSDFClipmap()
{
	UnInit();
}

bool KGlobalSDFClipmap::Init(
	IKRenderScene* scene,
	const KCamera* camera,
	uint32_t width,
	uint32_t height,
	uint32_t dimension,
	uint32_t levelCount,
	float baseVoxelSize,
	uint32_t minUpdateChange,
	float truncationVoxels)
{
	UnInit();

	if (!scene || !camera || !KRenderGlobal::RenderDevice || !KRenderGlobal::MeshSDFManager.IsReady())
	{
		return false;
	}
	if (!m_Grid.Init(dimension, levelCount, baseVoxelSize, minUpdateChange))
	{
		return false;
	}

	m_Scene = scene;
	m_Camera = camera;
	m_TruncationVoxels = std::max(1.0f, truncationVoxels);
	m_ViewportWidth = std::max(1u, width);
	m_ViewportHeight = std::max(1u, height);

	KSamplerDescription samplerDesc;
	samplerDesc.minFilter = samplerDesc.magFilter = FM_LINEAR;
	samplerDesc.addressU = samplerDesc.addressV = samplerDesc.addressW = AM_REPEAT;
	if (!KRenderGlobal::SamplerManager.Acquire(samplerDesc, m_VolumeSampler))
	{
		UnInit();
		return false;
	}

	m_SDFVolumes.resize(levelCount);
	std::vector<IKFrameBufferPtr> volumeImages(levelCount);
	std::vector<IKSamplerPtr> volumeSamplers(levelCount, *m_VolumeSampler);
	m_TotalGPUMemoryBytes = 0;

	for (uint32_t level = 0; level < levelCount; ++level)
	{
		if (!KRenderGlobal::RenderDevice->CreateRenderTarget(m_SDFVolumes[level]) ||
			!m_SDFVolumes[level]->InitFromStorage3D(dimension, dimension, dimension, 1, PF_R16_FLOAT))
		{
			UnInit();
			return false;
		}
		volumeImages[level] = m_SDFVolumes[level]->GetFrameBuffer();
		volumeImages[level]->SetDebugName(("GlobalSDF_L" + std::to_string(level)).c_str());
		m_TotalGPUMemoryBytes += uint64_t(dimension) * dimension * dimension * sizeof(uint16_t);
	}

	if (!EnsureStorageBuffer(m_InstanceBuffer, m_InstanceBufferCapacity, 64, sizeof(KSDFInstanceDescGPU), "GlobalSDF_Instances") ||
		!EnsureStorageBuffer(m_DirtyIndexBuffer, m_DirtyIndexBufferCapacity, 256, sizeof(uint32_t), "GlobalSDF_DirtyIndices"))
	{
		UnInit();
		return false;
	}

	KGlobalSDFQueryUniformGPU initQuery{};
	if (!KRenderGlobal::RenderDevice->CreateUniformBuffer(m_QueryUniformBuffer) ||
		!m_QueryUniformBuffer->InitMemory(sizeof(KGlobalSDFQueryUniformGPU), &initQuery) ||
		!m_QueryUniformBuffer->InitDevice(false))
	{
		UnInit();
		return false;
	}
	m_QueryUniformBuffer->SetDebugName("GlobalSDF_QueryUBO");

	if (!KRenderGlobal::RenderDevice->CreateComputePipeline(m_UpdatePipeline) ||
		!KRenderGlobal::RenderDevice->CreateComputePipeline(m_SliceDebugPipeline[0]) ||
		!KRenderGlobal::RenderDevice->CreateComputePipeline(m_TraceDebugPipeline[0]))
	{
		UnInit();
		return false;
	}

	const auto& sdfMgr = KRenderGlobal::MeshSDFManager;
	m_UpdatePipeline->BindStorageBuffer(0, sdfMgr.GetDescBuffer(), COMPUTE_RESOURCE_IN, true);
	m_UpdatePipeline->BindStorageBuffer(1, sdfMgr.GetIndirectionBuffer(), COMPUTE_RESOURCE_IN, true);
	m_UpdatePipeline->BindStorageBuffer(2, m_InstanceBuffer, COMPUTE_RESOURCE_IN, true);
	m_UpdatePipeline->BindStorageBuffer(3, m_DirtyIndexBuffer, COMPUTE_RESOURCE_IN, true);
	m_UpdatePipeline->BindSampler(4, sdfMgr.GetAtlasImage(), sdfMgr.GetAtlasSampler(), false);
	m_UpdatePipeline->BindStorageImages(5, volumeImages, PF_R16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
	m_UpdatePipeline->BindDynamicUniformBuffer(6);
	m_BoundMeshSDFRevision = sdfMgr.GetResourceRevision();
	m_UpdatePipelineBoundToHybrid = false;
	m_MeshSDFValid = false;

	KShaderCompileEnvironment env;
	env.enableSourceDebug = false;
	env.defines.Set(KShaderDefine::SDFClipmapLevelCount, levelCount);
	if (!m_UpdatePipeline->Init("sdf/sdf_update.comp", env, false))
	{
		UnInit();
		return false;
	}
	m_UpdatePipeline->SetDebugName("GlobalSDF_Update");

	if (!KRenderGlobal::RenderDevice->CreateRenderTarget(m_DebugTarget) ||
		!m_DebugTarget->InitFromStorage(DEBUG_SLICE_SIZE, DEBUG_SLICE_SIZE, 1, PF_R8G8B8A8_UNORM))
	{
		UnInit();
		return false;
	}
	m_DebugTarget->GetFrameBuffer()->SetDebugName("GlobalSDF_SliceDebug");
	m_DebugDrawer.Init(m_DebugTarget->GetFrameBuffer(), 0.02f, 0.52f, 0.45f, 0.45f, false);

	m_SliceDebugPipeline[0]->BindSamplers(0, volumeImages, volumeSamplers, false);
	m_SliceDebugPipeline[0]->BindStorageImage(1, m_DebugTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, false);
	m_SliceDebugPipeline[0]->BindDynamicUniformBuffer(2);
	if (!m_SliceDebugPipeline[0]->Init("sdf/sdf_slice_debug.comp", env, false))
	{
		UnInit();
		return false;
	}
	m_SliceDebugPipeline[0]->SetDebugName("GlobalSDF_SliceDebug_Slot0");

	if (!RecreateTraceDebugTarget(m_ViewportWidth, m_ViewportHeight))
	{
		UnInit();
		return false;
	}

	m_BoundGBuffer0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer();
	m_TraceDebugPipeline[0]->BindSamplers(0, volumeImages, volumeSamplers, false);
	m_TraceDebugPipeline[0]->BindUniformBuffer(1, m_QueryUniformBuffer);
	m_TraceDebugPipeline[0]->BindSampler(2, m_BoundGBuffer0, KRenderGlobal::GBuffer.GetClosestSampler(), true);
	m_TraceDebugPipeline[0]->BindUniformBuffer(3, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
	m_TraceDebugPipeline[0]->BindStorageImage(4, m_TraceDebugTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, true);
	m_TraceDebugPipeline[0]->BindDynamicUniformBuffer(5);
	if (!m_TraceDebugPipeline[0]->Init("sdf/sdf_debug.comp", env, false))
	{
		UnInit();
		return false;
	}
	m_TraceDebugPipeline[0]->SetDebugName("GlobalSDF_TraceDebug_Slot0");

	m_ReadSDFIndex = 0u;
	++m_SDFResourceRevision;
	if (m_SDFResourceRevision == 0u)
	{
		m_SDFResourceRevision = 1u;
	}
	m_FloodHistoryValid.fill(false);
	m_FloodHistoryReady = false;
	m_FloodResourcesReady = false;
	m_FloodInitFailed = false;
	if (UsesFloodBackend() && !IsFloodSupported())
	{
		m_BuildMode = KGlobalSDFBuildMode::MeshSDF;
	}

	m_Config.dimension = dimension;
	m_Config.levelCount = levelCount;
	m_Config.baseVoxelSize = baseVoxelSize;
	m_Config.truncationVoxels = m_TruncationVoxels;
	m_Config = SanitizeConfig(m_Config);
	m_Preset = MatchPreset(m_Config);
	m_SliceLevel = std::min(m_SliceLevel, levelCount - 1u);

	m_Scene->RegisterEntityObserver(&m_OnSceneChangedFunc);
	std::vector<IKEntity*> existingEntities;
	if (m_Scene->GetAllEntities(existingEntities))
	{
		for (IKEntity* entity : existingEntities)
		{
			TrackEntity(entity);
		}
	}

	m_NeedFullRebuild = true;
	m_Initialized = true;
	return true;
}

void KGlobalSDFClipmap::UnInit()
{
	if (m_Scene)
	{
		m_Scene->UnRegisterEntityObserver(&m_OnSceneChangedFunc);
		KRenderUtil::UnRegisterRenderComponentCallback(&m_OnRenderComponentChangedFunc);
	}
	m_TrackedEntities.clear();
	m_ComponentToEntity.clear();
	m_PendingEntityDirtyBoxes.clear();
	m_PendingMeshSDFDirtyBoxes.clear();
	m_LastFrameScrollDirtyBoxes.clear();
	m_LastFrameEntityDirtyBoxes.clear();
	m_UpdateSequence = 0;
	m_LastFrameFullRebuild = false;

	ReleaseFloodResources();

	m_DebugDrawer.UnInit();
	m_TraceDebugDrawer.UnInit();
	SAFE_UNINIT(m_DebugTarget);
	SAFE_UNINIT(m_TraceDebugTarget);
	SAFE_UNINIT(m_TraceDebugPipeline[0]);
	SAFE_UNINIT(m_SliceDebugPipeline[0]);
	SAFE_UNINIT(m_UpdatePipeline);
	SAFE_UNINIT(m_QueryUniformBuffer);
	SAFE_UNINIT(m_InstanceBuffer);
	SAFE_UNINIT(m_DirtyIndexBuffer);
	for (IKRenderTargetPtr& target : m_SDFVolumes)
	{
		SAFE_UNINIT(target);
	}
	m_SDFVolumes.clear();
	m_VolumeSampler.Release();
	m_BoundGBuffer0 = nullptr;
	m_BoundHiZMinBuffer = nullptr;
	m_BoundHiZSampler = nullptr;
	m_Grid.UnInit();

	m_Scene = nullptr;
	m_Camera = nullptr;
	m_SceneWorldBounds.SetNull();
	m_InstanceBufferCapacity = 0;
	m_DirtyIndexBufferCapacity = 0;
	m_BoundMeshSDFRevision = 0;
	m_TotalGPUMemoryBytes = 0;
	m_ActiveInstanceCount = 0;
	m_LastFrameDirtyRegions = 0;
	m_LastFrameDirtyVoxels = 0;
	m_ReadSDFIndex = 0u;
	++m_SDFResourceRevision;
	m_FloodHistoryValid.fill(false);
	m_FloodHistoryReady = false;
	m_FloodResourcesReady = false;
	m_FloodInitFailed = false;
	m_MeshSDFValid = false;
	m_UpdatePipelineBoundToHybrid = false;
	m_NeedFullRebuild = true;
	m_Initialized = false;
}

bool KGlobalSDFClipmap::IsFloodSupported() const
{
	if (!KRenderGlobal::RenderDevice)
	{
		return false;
	}
	KRenderDeviceProperties* props = nullptr;
	if (!KRenderGlobal::RenderDevice->QueryProperty(&props) || !props)
	{
		return false;
	}
	return props->r16fStorageImageSupport && props->r32uiStorageImageAtomic3DSupport;
}

void KGlobalSDFClipmap::ReleaseFloodResources()
{
	SAFE_UNINIT(m_SeedValidatePipeline);
	SAFE_UNINIT(m_SeedInjectResetPipeline);
	SAFE_UNINIT(m_SeedInjectWritePipeline);
	SAFE_UNINIT(m_FloodPipeline[0]);
	SAFE_UNINIT(m_FloodPipeline[1]);
	SAFE_UNINIT(m_SliceDebugPipeline[1]);
	SAFE_UNINIT(m_SeedSliceDebugPipeline);
	SAFE_UNINIT(m_TraceDebugPipeline[1]);
	SAFE_UNINIT(m_FloodGridUniformBuffer);
	SAFE_UNINIT(m_DirtyBoxUniformBuffer);
	if (m_UpdatePipeline && m_UpdatePipelineBoundToHybrid && !m_SDFVolumes.empty())
	{
		std::vector<IKFrameBufferPtr> slotAImages;
		slotAImages.reserve(m_SDFVolumes.size());
		for (const IKRenderTargetPtr& target : m_SDFVolumes)
		{
			slotAImages.push_back(target ? target->GetFrameBuffer() : nullptr);
		}
		m_UpdatePipeline->BindStorageImages(5, slotAImages, PF_R16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
	}
	m_UpdatePipelineBoundToHybrid = false;
	for (IKRenderTargetPtr& target : m_SDFPongVolumes)
	{
		SAFE_UNINIT(target);
	}
	m_SDFPongVolumes.clear();
	for (IKRenderTargetPtr& target : m_SeedVolumes)
	{
		SAFE_UNINIT(target);
	}
	m_SeedVolumes.clear();
	for (IKRenderTargetPtr& target : m_MeshSDFVolumes)
	{
		SAFE_UNINIT(target);
	}
	m_MeshSDFVolumes.clear();
	m_BoundHiZMinBuffer = nullptr;
	m_BoundHiZSampler = nullptr;
	m_FloodResourcesReady = false;
	m_FloodHistoryReady = false;
	m_FloodHistoryValid.fill(false);
	m_MeshSDFValid = false;
	m_ReadSDFIndex = 0u;
}

bool KGlobalSDFClipmap::EnsureFloodResources()
{
	if (m_FloodResourcesReady)
	{
		return true;
	}
	if (!m_Initialized || m_FloodInitFailed || !KRenderGlobal::RenderDevice || !IsFloodSupported())
	{
		m_FloodInitFailed = true;
		return false;
	}

	IKRenderTargetPtr hiZMinRT = KRenderGlobal::HiZBuffer.GetMinBuffer();
	IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();
	IKRenderTargetPtr gbRT0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0);
	if (!hiZMinRT || !hiZSampler || !gbRT0 || !m_VolumeSampler || !m_DebugTarget || !m_TraceDebugTarget)
	{
		return false;
	}

	IKFrameBufferPtr hiZMinFB = hiZMinRT->GetFrameBuffer();
	IKFrameBufferPtr gb0FB = gbRT0->GetFrameBuffer();
	IKSamplerPtr gbClosest = KRenderGlobal::GBuffer.GetClosestSampler();
	if (!hiZMinFB || !gb0FB || !gbClosest)
	{
		return false;
	}

	const uint32_t levelCount = m_Grid.GetLevelCount();
	const uint32_t dim = m_Grid.GetDimension();

	m_SDFPongVolumes.resize(levelCount);
	m_SeedVolumes.resize(levelCount);
	m_MeshSDFVolumes.resize(levelCount);
	std::vector<IKFrameBufferPtr> slotAImages(levelCount);
	std::vector<IKFrameBufferPtr> slotBImages(levelCount);
	std::vector<IKFrameBufferPtr> seedImages(levelCount);
	std::vector<IKFrameBufferPtr> meshSDFImages(levelCount);
	std::vector<IKSamplerPtr> volumeSamplers(levelCount, *m_VolumeSampler);

	for (uint32_t level = 0; level < levelCount; ++level)
	{
		slotAImages[level] = m_SDFVolumes[level]->GetFrameBuffer();
		if (!KRenderGlobal::RenderDevice->CreateRenderTarget(m_SDFPongVolumes[level]) ||
			!m_SDFPongVolumes[level]->InitFromStorage3D(dim, dim, dim, 1, PF_R16_FLOAT) ||
			!KRenderGlobal::RenderDevice->CreateRenderTarget(m_SeedVolumes[level]) ||
			!m_SeedVolumes[level]->InitFromStorage3D(dim, dim, dim, 1, PF_R32_UINT) ||
			!KRenderGlobal::RenderDevice->CreateRenderTarget(m_MeshSDFVolumes[level]) ||
			!m_MeshSDFVolumes[level]->InitFromStorage3D(dim, dim, dim, 1, PF_R16_FLOAT))
		{
			ReleaseFloodResources();
			m_FloodInitFailed = true;
			return false;
		}
		slotBImages[level] = m_SDFPongVolumes[level]->GetFrameBuffer();
		seedImages[level] = m_SeedVolumes[level]->GetFrameBuffer();
		meshSDFImages[level] = m_MeshSDFVolumes[level]->GetFrameBuffer();
		slotBImages[level]->SetDebugName(("GlobalSDF_Pong_L" + std::to_string(level)).c_str());
		seedImages[level]->SetDebugName(("GlobalSDF_Seed_L" + std::to_string(level)).c_str());
		meshSDFImages[level]->SetDebugName(("GlobalSDF_MeshSDF_L" + std::to_string(level)).c_str());
	}

	SDFFloodGridGPU initGridUbo{};
	if (!KRenderGlobal::RenderDevice->CreateUniformBuffer(m_FloodGridUniformBuffer) ||
		!m_FloodGridUniformBuffer->InitMemory(sizeof(SDFFloodGridGPU), &initGridUbo) ||
		!m_FloodGridUniformBuffer->InitDevice(false))
	{
		ReleaseFloodResources();
		m_FloodInitFailed = true;
		return false;
	}
	m_FloodGridUniformBuffer->SetDebugName("GlobalSDF_FloodGridUBO");

	SDFFloodDirtyBoxesGPU initDirtyBoxesUbo{};
	if (!KRenderGlobal::RenderDevice->CreateUniformBuffer(m_DirtyBoxUniformBuffer) ||
		!m_DirtyBoxUniformBuffer->InitMemory(sizeof(SDFFloodDirtyBoxesGPU), &initDirtyBoxesUbo) ||
		!m_DirtyBoxUniformBuffer->InitDevice(false))
	{
		ReleaseFloodResources();
		m_FloodInitFailed = true;
		return false;
	}
	m_DirtyBoxUniformBuffer->SetDebugName("GlobalSDF_DirtyBoxesUBO");

	auto* device = KRenderGlobal::RenderDevice;
	if (!device->CreateComputePipeline(m_SeedValidatePipeline) ||
		!device->CreateComputePipeline(m_SeedInjectResetPipeline) ||
		!device->CreateComputePipeline(m_SeedInjectWritePipeline) ||
		!device->CreateComputePipeline(m_FloodPipeline[0]) ||
		!device->CreateComputePipeline(m_FloodPipeline[1]) ||
		!device->CreateComputePipeline(m_SliceDebugPipeline[1]) ||
		!device->CreateComputePipeline(m_SeedSliceDebugPipeline) ||
		!device->CreateComputePipeline(m_TraceDebugPipeline[1]))
	{
		ReleaseFloodResources();
		m_FloodInitFailed = true;
		return false;
	}

	KShaderCompileEnvironment env;
	env.enableSourceDebug = false;
	env.defines.Set(KShaderDefine::SDFClipmapLevelCount, levelCount);

	IKUniformBufferPtr cameraUBO = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);

	// Pass 1: Seed Validate & Clear
	m_SeedValidatePipeline->BindSampler(0, hiZMinFB, hiZSampler, true);
	m_SeedValidatePipeline->BindUniformBuffer(1, cameraUBO);
	m_SeedValidatePipeline->BindUniformBuffer(2, m_FloodGridUniformBuffer);
	m_SeedValidatePipeline->BindStorageImages(3, seedImages, PF_R32_UINT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_SeedValidatePipeline->BindStorageImages(4, slotAImages, PF_R16_FLOAT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_SeedValidatePipeline->BindStorageImages(5, slotBImages, PF_R16_FLOAT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_SeedValidatePipeline->BindUniformBuffer(6, m_DirtyBoxUniformBuffer);
	m_SeedValidatePipeline->BindSamplers(7, meshSDFImages, volumeSamplers, false);
	if (!m_SeedValidatePipeline->Init("sdf/sdf_seed_validate.comp", env, false))
	{
		ReleaseFloodResources();
		m_FloodInitFailed = true;
		return false;
	}
	m_SeedValidatePipeline->SetDebugName("GlobalSDF_SeedValidate");

	// Pass 2a & 2b: Seed Inject (exact unsigned Euclidean distance from HiZMinBuffer, zero GBuffer0/normal reads)
	KRenderDeviceProperties* props = nullptr;
	const bool subgroup = KRenderGlobal::RenderDevice->QueryProperty(&props) && props && props->computeSubgroupReduction;
	KShaderCompileEnvironment resetEnv = env;
	resetEnv.defines.Set(KShaderDefine::SDFSeedSubgroup, subgroup);
	resetEnv.defines.Set(KShaderDefine::SDFInjectResetOnly, true);
	m_SeedInjectResetPipeline->BindSampler(0, hiZMinFB, hiZSampler, true);
	m_SeedInjectResetPipeline->BindUniformBuffer(1, cameraUBO);
	m_SeedInjectResetPipeline->BindUniformBuffer(2, m_FloodGridUniformBuffer);
	m_SeedInjectResetPipeline->BindStorageImages(3, seedImages, PF_R32_UINT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	if (!m_SeedInjectResetPipeline->Init("sdf/sdf_seed_inject.comp", resetEnv, false))
	{
		ReleaseFloodResources();
		m_FloodInitFailed = true;
		return false;
	}
	m_SeedInjectResetPipeline->SetDebugName("GlobalSDF_SeedInjectReset");

	KShaderCompileEnvironment writeEnv = env;
	writeEnv.defines.Set(KShaderDefine::SDFSeedSubgroup, subgroup);
	writeEnv.defines.Set(KShaderDefine::SDFInjectResetOnly, false);
	m_SeedInjectWritePipeline->BindSampler(0, hiZMinFB, hiZSampler, true);
	m_SeedInjectWritePipeline->BindUniformBuffer(1, cameraUBO);
	m_SeedInjectWritePipeline->BindUniformBuffer(2, m_FloodGridUniformBuffer);
	m_SeedInjectWritePipeline->BindStorageImages(3, seedImages, PF_R32_UINT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	if (!m_SeedInjectWritePipeline->Init("sdf/sdf_seed_inject.comp", writeEnv, false))
	{
		ReleaseFloodResources();
		m_FloodInitFailed = true;
		return false;
	}
	m_SeedInjectWritePipeline->SetDebugName("GlobalSDF_SeedInjectWrite");

	// Pass 3: Linear Flood (static Ping->Pong directions: 0 = A->B, 1 = B->A)
	for (uint32_t dir = 0u; dir < 2u; ++dir)
	{
		const auto& pingImages = (dir == 0u) ? slotAImages : slotBImages;
		const auto& pongImages = (dir == 0u) ? slotBImages : slotAImages;
		m_FloodPipeline[dir]->BindStorageImages(0, seedImages, PF_R32_UINT, COMPUTE_RESOURCE_IN, 0, false);
		m_FloodPipeline[dir]->BindStorageImages(1, pingImages, PF_R16_FLOAT, COMPUTE_RESOURCE_IN, 0, false);
		m_FloodPipeline[dir]->BindStorageImages(2, pongImages, PF_R16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
		m_FloodPipeline[dir]->BindUniformBuffer(3, m_FloodGridUniformBuffer);
		m_FloodPipeline[dir]->BindSamplers(4, meshSDFImages, volumeSamplers, false);
		if (!m_FloodPipeline[dir]->Init("sdf/sdf_propagate.comp", env, false))
		{
			ReleaseFloodResources();
			m_FloodInitFailed = true;
			return false;
		}
		m_FloodPipeline[dir]->SetDebugName(dir == 0u ? "GlobalSDF_Flood_AtoB" : "GlobalSDF_Flood_BtoA");
	}

	// Slot 1 debug pipelines + Seed slice debug pipeline
	m_SliceDebugPipeline[1]->BindSamplers(0, slotBImages, volumeSamplers, false);
	m_SliceDebugPipeline[1]->BindStorageImage(1, m_DebugTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, false);
	m_SliceDebugPipeline[1]->BindDynamicUniformBuffer(2);
	if (!m_SliceDebugPipeline[1]->Init("sdf/sdf_slice_debug.comp", env, false))
	{
		ReleaseFloodResources();
		m_FloodInitFailed = true;
		return false;
	}
	m_SliceDebugPipeline[1]->SetDebugName("GlobalSDF_SliceDebug_Slot1");

	m_SeedSliceDebugPipeline->BindStorageImages(0, seedImages, PF_R32_UINT, COMPUTE_RESOURCE_IN, 0, false);
	m_SeedSliceDebugPipeline->BindStorageImage(1, m_DebugTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, false);
	m_SeedSliceDebugPipeline->BindDynamicUniformBuffer(2);
	if (!m_SeedSliceDebugPipeline->Init("sdf/sdf_seed_slice_debug.comp", env, false))
	{
		ReleaseFloodResources();
		m_FloodInitFailed = true;
		return false;
	}
	m_SeedSliceDebugPipeline->SetDebugName("GlobalSDF_SeedSliceDebug");

	m_TraceDebugPipeline[1]->BindSamplers(0, slotBImages, volumeSamplers, false);
	m_TraceDebugPipeline[1]->BindUniformBuffer(1, m_QueryUniformBuffer);
	m_TraceDebugPipeline[1]->BindSampler(2, gb0FB, gbClosest, true);
	m_TraceDebugPipeline[1]->BindUniformBuffer(3, cameraUBO);
	m_TraceDebugPipeline[1]->BindStorageImage(4, m_TraceDebugTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, true);
	m_TraceDebugPipeline[1]->BindDynamicUniformBuffer(5);
	if (!m_TraceDebugPipeline[1]->Init("sdf/sdf_debug.comp", env, false))
	{
		ReleaseFloodResources();
		m_FloodInitFailed = true;
		return false;
	}
	m_TraceDebugPipeline[1]->SetDebugName("GlobalSDF_TraceDebug_Slot1");

	m_BoundHiZMinBuffer = hiZMinFB;
	m_BoundHiZSampler = hiZSampler;
	m_BoundGBuffer0 = gb0FB;

	const uint64_t voxelsPerLevel = uint64_t(dim) * dim * dim;
	m_TotalGPUMemoryBytes = uint64_t(levelCount) * voxelsPerLevel * (sizeof(uint16_t) * 3u + sizeof(uint32_t));
	m_FloodResourcesReady = true;
	m_FloodHistoryReady = false;
	m_FloodHistoryValid.fill(false);
	m_MeshSDFValid = false;
	m_ReadSDFIndex = 0u;
	++m_SDFResourceRevision;
	return true;
}

bool KGlobalSDFClipmap::SetBuildMode(KGlobalSDFBuildMode mode)
{
	if (mode == m_BuildMode)
	{
		return true;
	}
	if (mode == KGlobalSDFBuildMode::GBufferFlood || mode == KGlobalSDFBuildMode::Hybrid)
	{
		if (m_Initialized && !IsFloodSupported())
		{
			return false;
		}
		m_BuildMode = mode;
		InvalidateFloodHistory();
		m_MeshSDFValid = false;
		m_NeedFullRebuild = true;
		return true;
	}
	m_BuildMode = KGlobalSDFBuildMode::MeshSDF;
	m_ReadSDFIndex = 0u;
	m_MeshSDFValid = false;
	m_NeedFullRebuild = true;
	return true;
}

void KGlobalSDFClipmap::InvalidateFloodHistory()
{
	m_FloodHistoryReady = false;
	m_FloodHistoryValid.fill(false);
	m_ReadSDFIndex = 0u;
}

bool KGlobalSDFClipmap::RecreateTraceDebugTarget(uint32_t width, uint32_t height)
{
	m_ViewportWidth = std::max(1u, width);
	m_ViewportHeight = std::max(1u, height);

	const bool needFullTraceDebug = (m_DebugView >= DV_NORMAL && m_DebugView <= DV_GBUFFER_DIFF);
	const uint32_t allocW = needFullTraceDebug ? m_ViewportWidth : 1u;
	const uint32_t allocH = needFullTraceDebug ? m_ViewportHeight : 1u;

	m_TraceDebugDrawer.UnInit();
	SAFE_UNINIT(m_TraceDebugTarget);

	if (!KRenderGlobal::RenderDevice->CreateRenderTarget(m_TraceDebugTarget) ||
		!m_TraceDebugTarget->InitFromStorage(allocW, allocH, 1, PF_R8G8B8A8_UNORM))
	{
		return false;
	}
	m_TraceDebugTarget->GetFrameBuffer()->SetDebugName("GlobalSDF_TraceDebug");
	m_TraceDebugDrawer.Init(m_TraceDebugTarget->GetFrameBuffer(), 0.0f, 0.0f, 1.0f, 1.0f, false);
	return true;
}

void KGlobalSDFClipmap::Resize(uint32_t width, uint32_t height)
{
	if (!m_Initialized)
	{
		return;
	}
	if (width == m_ViewportWidth && height == m_ViewportHeight)
	{
		return;
	}
	if (RecreateTraceDebugTarget(width, height))
	{
		m_BoundGBuffer0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer();
		IKSamplerPtr gbClosest = KRenderGlobal::GBuffer.GetClosestSampler();
		for (uint32_t slot = 0u; slot < 2u; ++slot)
		{
			if (m_TraceDebugPipeline[slot])
			{
				m_TraceDebugPipeline[slot]->BindSampler(2, m_BoundGBuffer0, gbClosest, true);
				m_TraceDebugPipeline[slot]->BindStorageImage(4, m_TraceDebugTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, true);
			}
		}
		IKRenderTargetPtr hiZMinRT = KRenderGlobal::HiZBuffer.GetMinBuffer();
		IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();
		if (hiZMinRT && hiZSampler)
		{
			m_BoundHiZMinBuffer = hiZMinRT->GetFrameBuffer();
			m_BoundHiZSampler = hiZSampler;
			if (m_SeedValidatePipeline)
			{
				m_SeedValidatePipeline->BindSampler(0, m_BoundHiZMinBuffer, m_BoundHiZSampler, true);
			}
			if (m_SeedInjectResetPipeline)
			{
				m_SeedInjectResetPipeline->BindSampler(0, m_BoundHiZMinBuffer, m_BoundHiZSampler, true);
			}
			if (m_SeedInjectWritePipeline)
			{
				m_SeedInjectWritePipeline->BindSampler(0, m_BoundHiZMinBuffer, m_BoundHiZSampler, true);
			}
		}
	}
}

void KGlobalSDFClipmap::RequestFullRebuild()
{
	m_NeedFullRebuild = true;
	m_MeshSDFValid = false;
	if (UsesFloodBackend())
	{
		InvalidateFloodHistory();
	}
}

bool KGlobalSDFClipmap::SetBaseVoxelSize(float baseVoxelSize)
{
	if (!m_Initialized || !std::isfinite(baseVoxelSize) || baseVoxelSize <= 1e-3f)
	{
		return false;
	}
	if (std::abs(baseVoxelSize - m_Grid.GetBaseVoxelSize()) <= 1e-3f)
	{
		m_Config.baseVoxelSize = m_Grid.GetBaseVoxelSize();
		return true;
	}
	const uint32_t dim = m_Grid.GetDimension();
	const uint32_t levels = m_Grid.GetLevelCount();
	const uint32_t minChange = (levels > 0u) ? m_Grid.GetLevel(0).minUpdateChange : 4u;
	if (!m_Grid.Init(dim, levels, baseVoxelSize, minChange))
	{
		return false;
	}
	m_Config.baseVoxelSize = m_Grid.GetBaseVoxelSize();
	m_NeedFullRebuild = true;
	m_MeshSDFValid = false;
	InvalidateFloodHistory();
	KRenderGlobal::SDFGI.RequestFullRadianceClear();
	KRenderGlobal::SDFGI.InvalidateTemporalHistory();
	return true;
}

float KGlobalSDFClipmap::GetAutoFitBaseVoxelSize(float scaleOverride) const
{
	const float scale = (scaleOverride > 0.0f && std::isfinite(scaleOverride)) ? scaleOverride : m_Config.autoVoxelScale;
	if (!m_Scene)
	{
		return std::max(0.02f, std::min(20.0f, m_Config.baseVoxelSize));
	}
	KAABBBox sceneBox;
	m_Scene->GetSceneObjectBound(sceneBox);
	if (sceneBox.IsNull())
	{
		return std::max(0.02f, std::min(20.0f, m_Config.baseVoxelSize));
	}
	const glm::vec3 ext = sceneBox.GetExtend();
	const float maxExt = std::max(ext.x, std::max(ext.y, ext.z));
	if (!std::isfinite(maxExt) || maxExt <= 1e-3f)
	{
		return std::max(0.02f, std::min(20.0f, m_Config.baseVoxelSize));
	}
	// Scale L0 voxel size proportionally to scene extent, modulated by precision preset autoVoxelScale.
	const float rawBase = (maxExt / 140.0f) * std::max(0.10f, std::min(4.0f, scale));
	return std::max(0.02f, std::min(10.0f, rawBase));
}

void KGlobalSDFClipmap::AdaptBaseVoxelSizeToScene()
{
	if (!m_Initialized || !m_Scene || !m_Config.autoAdaptToScene)
	{
		return;
	}
	const float targetBase = GetAutoFitBaseVoxelSize();
	SetBaseVoxelSize(targetBase);
}

KGlobalSDFClipmapConfig KGlobalSDFClipmap::GetPresetConfig(KGlobalSDFClipmapPreset preset)
{
	KGlobalSDFClipmapConfig cfg;
	switch (preset)
	{
	case KGlobalSDFClipmapPreset::Performance:
		cfg.dimension = 64u;
		cfg.levelCount = 4u;
		cfg.radDivisor = 2u;
		cfg.truncationVoxels = 6.0f;
		cfg.autoAdaptToScene = true;
		cfg.autoVoxelScale = 1.50f;
		break;
	case KGlobalSDFClipmapPreset::Balanced:
		cfg.dimension = 128u;
		cfg.levelCount = 4u;
		cfg.radDivisor = 2u;
		cfg.truncationVoxels = 6.0f;
		cfg.autoAdaptToScene = true;
		cfg.autoVoxelScale = 1.00f;
		break;
	case KGlobalSDFClipmapPreset::High:
		cfg.dimension = 128u;
		cfg.levelCount = 6u;
		cfg.radDivisor = 2u;
		cfg.truncationVoxels = 6.0f;
		cfg.autoAdaptToScene = true;
		cfg.autoVoxelScale = 0.50f;
		break;
	case KGlobalSDFClipmapPreset::Ultra:
		cfg.dimension = 256u;
		cfg.levelCount = 4u;
		cfg.radDivisor = 4u;
		cfg.truncationVoxels = 6.0f;
		cfg.autoAdaptToScene = true;
		cfg.autoVoxelScale = 0.35f;
		break;
	case KGlobalSDFClipmapPreset::Extreme:
		cfg.dimension = 256u;
		cfg.levelCount = 5u;
		cfg.radDivisor = 2u;
		cfg.truncationVoxels = 6.0f;
		cfg.autoAdaptToScene = true;
		cfg.autoVoxelScale = 0.25f;
		break;
	default:
		break;
	}
	return cfg;
}

const char* KGlobalSDFClipmap::GetPresetName(KGlobalSDFClipmapPreset preset)
{
	switch (preset)
	{
	case KGlobalSDFClipmapPreset::Performance: return "Performance (64^3 x 4)";
	case KGlobalSDFClipmapPreset::Balanced:    return "Balanced (128^3 x 4)";
	case KGlobalSDFClipmapPreset::High:        return "High Precision (128^3 x 6)";
	case KGlobalSDFClipmapPreset::Ultra:       return "Ultra Precision (256^3 x 4)";
	case KGlobalSDFClipmapPreset::Extreme:     return "Extreme Anti-Leak (256^3 x 5)";
	default:                                   return "Custom";
	}
}

KGlobalSDFClipmapConfig KGlobalSDFClipmap::SanitizeConfig(const KGlobalSDFClipmapConfig& cfg)
{
	KGlobalSDFClipmapConfig out = cfg;
	if (out.dimension <= 64u)
	{
		out.dimension = 64u;
	}
	else if (out.dimension <= 128u)
	{
		out.dimension = 128u;
	}
	else
	{
		out.dimension = 256u;
	}
	out.levelCount = std::max(2u, std::min(MAX_LEVELS, out.levelCount));
	out.radDivisor = (out.radDivisor >= 4u) ? 4u : 2u;
	if (out.dimension / out.radDivisor < 8u)
	{
		out.radDivisor = 2u;
	}
	if (!std::isfinite(out.baseVoxelSize) || out.baseVoxelSize < 0.02f)
	{
		out.baseVoxelSize = 0.02f;
	}
	else if (out.baseVoxelSize > 50.0f)
	{
		out.baseVoxelSize = 50.0f;
	}
	if (!std::isfinite(out.truncationVoxels))
	{
		out.truncationVoxels = 6.0f;
	}
	out.truncationVoxels = std::max(2.0f, std::min(12.0f, out.truncationVoxels));
	if (!std::isfinite(out.autoVoxelScale))
	{
		out.autoVoxelScale = 1.0f;
	}
	out.autoVoxelScale = std::max(0.10f, std::min(2.00f, out.autoVoxelScale));
	return out;
}

KGlobalSDFClipmapPreset KGlobalSDFClipmap::MatchPreset(const KGlobalSDFClipmapConfig& cfg)
{
	const KGlobalSDFClipmapConfig s = SanitizeConfig(cfg);
	for (uint32_t i = 0; i < static_cast<uint32_t>(KGlobalSDFClipmapPreset::Custom); ++i)
	{
		const auto preset = static_cast<KGlobalSDFClipmapPreset>(i);
		const KGlobalSDFClipmapConfig p = GetPresetConfig(preset);
		if (s.dimension == p.dimension &&
			s.levelCount == p.levelCount &&
			s.radDivisor == p.radDivisor &&
			s.autoAdaptToScene == p.autoAdaptToScene &&
			std::abs(s.truncationVoxels - p.truncationVoxels) <= 1e-2f &&
			(!s.autoAdaptToScene || std::abs(s.autoVoxelScale - p.autoVoxelScale) <= 1e-2f))
		{
			return preset;
		}
	}
	return KGlobalSDFClipmapPreset::Custom;
}

void KGlobalSDFClipmap::EstimateGPUMemoryBytes(
	const KGlobalSDFClipmapConfig& cfg,
	bool isFloodMode,
	uint64_t& outSDFBytes,
	uint64_t& outRadBytes,
	uint64_t& outScratchBytes)
{
	const KGlobalSDFClipmapConfig s = SanitizeConfig(cfg);
	const uint64_t sdfVoxelsPerLevel = uint64_t(s.dimension) * s.dimension * s.dimension;
	const uint64_t bytesPerSDFVoxel = isFloodMode
		? (sizeof(uint16_t) * 3u + sizeof(uint32_t))
		: sizeof(uint16_t);
	outSDFBytes = uint64_t(s.levelCount) * sdfVoxelsPerLevel * bytesPerSDFVoxel;

	const uint32_t radDim = std::max(8u, std::min(128u, s.dimension / s.radDivisor));
	const uint64_t radVoxelFaces = uint64_t(radDim) * radDim * radDim * 6u;
	outRadBytes = uint64_t(s.levelCount) * radVoxelFaces * (sizeof(uint16_t) * 4u);
	outScratchBytes = radVoxelFaces * (sizeof(glm::uvec4) + sizeof(uint32_t)) +
		sizeof(glm::uvec4) * 3u * MAX_LEVELS;
}

float KGlobalSDFClipmap::GetLevel0WorldExtent() const
{
	if (!m_Grid.IsValid())
	{
		return 0.0f;
	}
	return m_Grid.GetLevel(0).GetWorldExtent();
}

float KGlobalSDFClipmap::GetMaxWorldRange() const
{
	if (!m_Grid.IsValid() || m_Grid.GetLevelCount() == 0u)
	{
		return 0.0f;
	}
	return m_Grid.GetLevel(m_Grid.GetLevelCount() - 1u).GetWorldExtent();
}

void KGlobalSDFClipmap::RequestPreset(KGlobalSDFClipmapPreset preset)
{
	if (preset >= KGlobalSDFClipmapPreset::Custom)
	{
		return;
	}
	KGlobalSDFClipmapConfig target = GetPresetConfig(preset);
	target.baseVoxelSize = m_Config.baseVoxelSize;
	RequestConfig(target);
}

void KGlobalSDFClipmap::RequestConfig(const KGlobalSDFClipmapConfig& cfg)
{
	m_PendingConfig = SanitizeConfig(cfg);
	m_HasPendingConfig = true;
}

bool KGlobalSDFClipmap::ApplyPendingConfig(bool& outRebuiltResources)
{
	outRebuiltResources = false;
	if (!m_HasPendingConfig)
	{
		return false;
	}
	m_HasPendingConfig = false;
	if (!m_Initialized || !m_Scene || !m_Camera)
	{
		return false;
	}

	const KGlobalSDFClipmapConfig target = SanitizeConfig(m_PendingConfig);
	const bool structuralChanged =
		(target.dimension != m_Grid.GetDimension()) ||
		(target.levelCount != m_Grid.GetLevelCount()) ||
		(target.radDivisor != m_Config.radDivisor) ||
		(std::abs(target.truncationVoxels - m_TruncationVoxels) > 1e-3f);

	if (!structuralChanged)
	{
		m_Config = target;
		m_Preset = MatchPreset(m_Config);
		if (m_Config.autoAdaptToScene)
		{
			AdaptBaseVoxelSizeToScene();
		}
		else
		{
			SetBaseVoxelSize(m_Config.baseVoxelSize);
		}
		return true;
	}

	IKRenderScene* savedScene = m_Scene;
	const KCamera* savedCamera = m_Camera;
	const uint32_t savedWidth = m_ViewportWidth;
	const uint32_t savedHeight = m_ViewportHeight;
	const KGlobalSDFBuildMode savedBuildMode = m_BuildMode;
	const KSDFloodConfig savedFloodConfig = m_FloodConfig;
	const bool savedEnable = m_Enable;
	const uint32_t savedDebugView = m_DebugView;
	const uint32_t savedSliceLevel = m_SliceLevel;
	const uint32_t savedSliceAxis = m_SliceAxis;
	const float savedSlicePosition = m_SlicePosition;
	const uint32_t savedTraceMaxSteps = m_TraceMaxSteps;
	const float savedTraceHitEpsScale = m_TraceHitEpsScale;
	const float savedTraceStepScale = m_TraceStepScale;
	const float savedTraceMinStepScale = m_TraceMinStepScale;

	const float initialBaseVoxel = target.autoAdaptToScene
		? GetAutoFitBaseVoxelSize(target.autoVoxelScale)
		: target.baseVoxelSize;
	// Snap clipmap scrolling to 2 * radDivisor SDF voxels so directional radiance mipmaps stay exact on level boundaries.
	const uint32_t minUpdateChange = std::max(4u, target.radDivisor * 2u);

	m_Config = target;
	bool ok = Init(
		savedScene,
		savedCamera,
		savedWidth,
		savedHeight,
		target.dimension,
		target.levelCount,
		initialBaseVoxel,
		minUpdateChange,
		target.truncationVoxels);

	if (!ok)
	{
		const KGlobalSDFClipmapConfig fallback = GetPresetConfig(KGlobalSDFClipmapPreset::Balanced);
		m_Config = fallback;
		ok = Init(
			savedScene,
			savedCamera,
			savedWidth,
			savedHeight,
			fallback.dimension,
			fallback.levelCount,
			initialBaseVoxel,
			4u,
			fallback.truncationVoxels);
		if (!ok)
		{
			return false;
		}
	}

	m_BuildMode = savedBuildMode;
	if (UsesFloodBackend() && !IsFloodSupported())
	{
		m_BuildMode = KGlobalSDFBuildMode::MeshSDF;
	}
	m_FloodConfig = savedFloodConfig;
	m_Enable = savedEnable;
	m_DebugView = savedDebugView;
	m_SliceLevel = std::min(savedSliceLevel, m_Grid.GetLevelCount() - 1u);
	m_SliceAxis = savedSliceAxis;
	m_SlicePosition = savedSlicePosition;
	m_TraceMaxSteps = savedTraceMaxSteps;
	m_TraceHitEpsScale = savedTraceHitEpsScale;
	m_TraceStepScale = savedTraceStepScale;
	m_TraceMinStepScale = savedTraceMinStepScale;
	m_Config.baseVoxelSize = m_Grid.GetBaseVoxelSize();
	m_Preset = MatchPreset(m_Config);
	outRebuiltResources = true;
	return true;
}

IKFrameBufferPtr KGlobalSDFClipmap::GetSDFVolumeSlot(uint32_t slot, uint32_t level) const
{
	const auto& vec = (slot == 1u && m_FloodResourcesReady) ? m_SDFPongVolumes : m_SDFVolumes;
	if (level < vec.size() && vec[level])
	{
		return vec[level]->GetFrameBuffer();
	}
	return nullptr;
}

IKFrameBufferPtr KGlobalSDFClipmap::GetSDFVolume(uint32_t level) const
{
	return GetSDFVolumeSlot(m_ReadSDFIndex, level);
}

std::vector<IKFrameBufferPtr> KGlobalSDFClipmap::GetSDFVolumesSlot(uint32_t slot) const
{
	const auto& vec = (slot == 1u && m_FloodResourcesReady) ? m_SDFPongVolumes : m_SDFVolumes;
	std::vector<IKFrameBufferPtr> volumes;
	volumes.reserve(vec.size());
	for (const IKRenderTargetPtr& target : vec)
	{
		volumes.push_back(target ? target->GetFrameBuffer() : nullptr);
	}
	return volumes;
}

std::vector<IKFrameBufferPtr> KGlobalSDFClipmap::GetSDFVolumes() const
{
	return GetSDFVolumesSlot(m_ReadSDFIndex);
}

IKFrameBufferPtr KGlobalSDFClipmap::GetSeedVolume(uint32_t level) const
{
	if (level < m_SeedVolumes.size() && m_SeedVolumes[level])
	{
		return m_SeedVolumes[level]->GetFrameBuffer();
	}
	return nullptr;
}

bool KGlobalSDFClipmap::EnsureStorageBuffer(
	IKStorageBufferPtr& buffer,
	size_t& capacity,
	size_t requiredCount,
	size_t elemSize,
	const char* name)
{
	const size_t minCount = std::max<size_t>(1u, requiredCount);
	if (buffer && minCount <= capacity)
	{
		return true;
	}

	size_t newCap = std::max<size_t>(16u, capacity);
	while (newCap < minCount)
	{
		newCap *= 2u;
	}

	IKStorageBufferPtr newBuffer;
	// Use persistent = false so KVulkanBufferManager can recycle host-visible uploads after completion.
	if (!KRenderGlobal::RenderDevice->CreateStorageBuffer(newBuffer) ||
		!newBuffer->InitMemory(newCap * elemSize, nullptr) ||
		!newBuffer->InitDevice(false, true, false))
	{
		SAFE_UNINIT(newBuffer);
		return false;
	}
	if (name)
	{
		newBuffer->SetDebugName(name);
	}
	if (buffer)
	{
		KRenderGlobal::RenderDevice->Wait();
		SAFE_UNINIT(buffer);
	}
	buffer = newBuffer;
	capacity = newCap;
	return true;
}

void KGlobalSDFClipmap::TrackEntity(IKEntity* entity)
{
	if (!entity || m_TrackedEntities.find(entity) != m_TrackedEntities.end())
	{
		return;
	}

	KRenderComponent* renderComp = nullptr;
	if (!entity->GetComponent(CT_RENDER, &renderComp) || !renderComp || renderComp->IsUtility())
	{
		return;
	}

	TrackedEntity tracked;
	tracked.entity = entity;
	tracked.renderComponent = renderComp;
	renderComp->RegisterCallback(&m_OnRenderComponentChangedFunc);
	m_ComponentToEntity[renderComp] = entity;

	auto inserted = m_TrackedEntities.emplace(entity, tracked);
	RefreshTrackedEntity(inserted.first->second, true);
}

void KGlobalSDFClipmap::UntrackEntity(IKEntity* entity, bool unregisterCallback)
{
	auto it = m_TrackedEntities.find(entity);
	if (it == m_TrackedEntities.end())
	{
		return;
	}

	TrackedEntity& tracked = it->second;
	if (tracked.hasWorldBound && tracked.lastWorldBound.IsDefault())
	{
		m_PendingEntityDirtyBoxes.push_back(tracked.lastWorldBound);
		if (tracked.hasValidSDF)
		{
			m_PendingMeshSDFDirtyBoxes.push_back(tracked.lastWorldBound);
		}
	}
	if (unregisterCallback && entity)
	{
		IKRenderComponent* renderComp = nullptr;
		if (entity->GetComponent(CT_RENDER, &renderComp) && renderComp)
		{
			renderComp->UnRegisterCallback(&m_OnRenderComponentChangedFunc);
		}
	}
	if (tracked.renderComponent)
	{
		m_ComponentToEntity.erase(tracked.renderComponent);
	}
	m_TrackedEntities.erase(it);
}

void KGlobalSDFClipmap::RefreshTrackedEntity(TrackedEntity& tracked, bool emitDirty)
{
	if (!tracked.entity || !tracked.renderComponent)
	{
		return;
	}

	const bool prevHasBound = tracked.hasWorldBound;
	const bool prevValid = tracked.hasValidSDF;
	const KAABBBox prevBound = tracked.lastWorldBound;

	KTransformComponent* transformComp = nullptr;
	KMeshPtr mesh = tracked.renderComponent->GetMesh();
	std::shared_ptr<KMeshSDFData> sdfData = (mesh && !tracked.renderComponent->IsUtility()) ? mesh->GetSDFData() : nullptr;

	uint32_t newMeshIdx = KMeshSDFManager::INVALID_INDEX;
	KAABBBox newBound;
	glm::mat4 newTransform(1.0f);
	bool newValid = false;
	bool newHasBound = false;

	if (tracked.entity->GetComponent(CT_TRANSFORM, &transformComp) && transformComp)
	{
		newTransform = transformComp->GetFinal_RenderThread();
		if (sdfData && sdfData->IsValid())
		{
			newMeshIdx = KRenderGlobal::MeshSDFManager.RegisterOrGet(sdfData);
			if (newMeshIdx != KMeshSDFManager::INVALID_INDEX)
			{
				KAABBBox localSDFBox;
				localSDFBox.InitFromMinMax(sdfData->localMin, sdfData->localMax);
				newBound = localSDFBox.Transform(newTransform);
				newValid = newBound.IsDefault();
				newHasBound = newValid;
			}
		}
		// Track world bounds for ALL renderable entities (including procedural/emissive/skinned meshes without .ksdf)
		// so GBufferFlood & SDFGI immediately invalidate old/new radiance voxels whenever dynamic objects move!
		if (!newHasBound && !tracked.renderComponent->IsUtility())
		{
			KAABBBox localBox;
			if (tracked.renderComponent->GetLocalBound(localBox) && localBox.IsDefault())
			{
				newBound = localBox.Transform(newTransform);
				newHasBound = newBound.IsDefault();
			}
		}
	}

	const bool changed = (prevValid != newValid) || (prevHasBound != newHasBound) ||
		(newHasBound && (tracked.meshSDFIndex != newMeshIdx || MatricesDiffer(tracked.lastTransform, newTransform)));

	if (emitDirty && changed)
	{
		if (prevHasBound && prevBound.IsDefault())
		{
			m_PendingEntityDirtyBoxes.push_back(prevBound);
			if (prevValid)
			{
				m_PendingMeshSDFDirtyBoxes.push_back(prevBound);
			}
		}
		if (newHasBound && newBound.IsDefault())
		{
			m_PendingEntityDirtyBoxes.push_back(newBound);
			if (newValid)
			{
				m_PendingMeshSDFDirtyBoxes.push_back(newBound);
			}
		}
	}

	tracked.meshSDFIndex = newMeshIdx;
	tracked.lastTransform = newTransform;
	tracked.lastWorldBound = newBound;
	tracked.hasValidSDF = newValid;
	tracked.hasWorldBound = newHasBound;
}

void KGlobalSDFClipmap::OnSceneChanged(EntitySceneOp op, IKEntity* entity)
{
	if (!entity)
	{
		return;
	}
	if (!IsInRenderThread())
	{
		if (op == ESO_REMOVE)
		{
			IKRenderComponent* renderComp = nullptr;
			if (entity->GetComponent(CT_RENDER, &renderComp) && renderComp)
			{
				renderComp->UnRegisterCallback(&m_OnRenderComponentChangedFunc);
			}
			ENQUEUE_RENDER_COMMAND(KGlobalSDFClipmap_OnSceneRemoved)([this, entity]()
			{
				if (m_Initialized)
				{
					UntrackEntity(entity, false);
				}
			});
			return;
		}
		ENQUEUE_RENDER_COMMAND(KGlobalSDFClipmap_OnSceneChanged)([this, op, entity]()
		{
			if (m_Initialized)
			{
				OnSceneChanged(op, entity);
			}
		});
		return;
	}
	if (op == ESO_ADD)
	{
		TrackEntity(entity);
	}
	else if (op == ESO_REMOVE)
	{
		UntrackEntity(entity);
	}
	else if (op == ESO_TRANSFORM)
	{
		auto it = m_TrackedEntities.find(entity);
		if (it != m_TrackedEntities.end())
		{
			RefreshTrackedEntity(it->second, true);
		}
		else
		{
			TrackEntity(entity);
		}
	}
}

void KGlobalSDFClipmap::OnRenderComponentChanged(IKRenderComponent* renderComponent, bool init)
{
	if (!renderComponent)
	{
		return;
	}
	if (!IsInRenderThread())
	{
		ENQUEUE_RENDER_COMMAND(KGlobalSDFClipmap_OnRenderComponentChanged)([this, renderComponent, init]()
		{
			if (m_Initialized)
			{
				OnRenderComponentChanged(renderComponent, init);
			}
		});
		return;
	}
	auto it = m_ComponentToEntity.find(renderComponent);
	if (it == m_ComponentToEntity.end())
	{
		return;
	}
	auto trackedIt = m_TrackedEntities.find(it->second);
	if (trackedIt != m_TrackedEntities.end())
	{
		RefreshTrackedEntity(trackedIt->second, true);
	}
}

bool KGlobalSDFClipmap::BindMeshSDFResources(KRHICommandList& commandList)
{
	auto& sdfMgr = KRenderGlobal::MeshSDFManager;
	if (sdfMgr.GetResourceRevision() == m_BoundMeshSDFRevision)
	{
		return true;
	}
	commandList.Flush(RHICommandFlush::FlushRHIThread);
	m_UpdatePipeline->BindStorageBuffer(0, sdfMgr.GetDescBuffer(), COMPUTE_RESOURCE_IN, true);
	m_UpdatePipeline->BindStorageBuffer(1, sdfMgr.GetIndirectionBuffer(), COMPUTE_RESOURCE_IN, true);
	m_BoundMeshSDFRevision = sdfMgr.GetResourceRevision();
	return true;
}

void KGlobalSDFClipmap::UpdateMeshSDFPass(
	KRHICommandList& commandList,
	const std::vector<ActiveInstanceCPU>& activeInstances,
	bool forceFullRebuild,
	bool useHybridTarget)
{
	const uint32_t levelCount = m_Grid.GetLevelCount();
	const uint32_t dim = m_Grid.GetDimension();
	if (levelCount == 0u || dim == 0u || !m_UpdatePipeline)
	{
		return;
	}
	if (useHybridTarget && m_MeshSDFVolumes.size() < levelCount)
	{
		return;
	}

	if (m_UpdatePipelineBoundToHybrid != useHybridTarget)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		const auto& targetVolumes = useHybridTarget ? m_MeshSDFVolumes : m_SDFVolumes;
		std::vector<IKFrameBufferPtr> targetImages(levelCount);
		for (uint32_t l = 0u; l < levelCount; ++l)
		{
			targetImages[l] = targetVolumes[l]->GetFrameBuffer();
		}
		m_UpdatePipeline->BindStorageImages(5, targetImages, PF_R16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		m_UpdatePipelineBoundToHybrid = useHybridTarget;
	}

	std::vector<DirtyDispatchItem> dispatches;
	std::vector<uint32_t> dirtyIndices;
	uint64_t totalDirtyVoxels = 0;
	const uint64_t fullLevelVoxels = uint64_t(dim) * dim * dim;

	for (uint32_t levelIdx = 0; levelIdx < levelCount; ++levelIdx)
	{
		const KClipmapLevelState& level = m_Grid.GetLevel(levelIdx);
		const float truncWorld = m_TruncationVoxels * level.voxelSize;

		std::vector<KClipmapIntBox> levelBoxes;
		if (level.fullRebuild || forceFullRebuild)
		{
			levelBoxes.push_back(level.logicalBounds);
		}
		else
		{
			levelBoxes = level.dirtyRegions;
			for (const KAABBBox& entityBox : m_PendingMeshSDFDirtyBoxes)
			{
				if (!entityBox.IsDefault())
				{
					continue;
				}
				const glm::vec3 bext = entityBox.GetExtend();
				const float maxExt = std::max(bext.x, std::max(bext.y, bext.z));
				// Skip sub-voxel movers on coarse cascades (matches Flood Validate & SDFGI invalidation).
				if (levelIdx > 0u && maxExt < 0.5f * level.voxelSize)
				{
					continue;
				}
				KClipmapIntBox clipped;
				if (m_Grid.ClipWorldBoxToLevel(levelIdx, entityBox, truncWorld, clipped))
				{
					levelBoxes.push_back(clipped);
				}
			}

			// Greedily coalesce overlapping/adjacent dirty boxes so dynamic scenes don't issue dozens of tiny dispatches.
			for (size_t i = 0; i < levelBoxes.size(); ++i)
			{
				if (levelBoxes[i].IsEmpty())
				{
					continue;
				}
				bool mergedAny = true;
				while (mergedAny)
				{
					mergedAny = false;
					for (size_t j = i + 1; j < levelBoxes.size(); ++j)
					{
						if (levelBoxes[j].IsEmpty())
						{
							continue;
						}
						const KClipmapIntBox uni(
							glm::min(levelBoxes[i].min, levelBoxes[j].min),
							glm::max(levelBoxes[i].max, levelBoxes[j].max));
						if (uni.VoxelCount() <= levelBoxes[i].VoxelCount() + levelBoxes[j].VoxelCount() + 4096u)
						{
							levelBoxes[i] = uni;
							levelBoxes[j] = KClipmapIntBox();
							mergedAny = true;
						}
					}
				}
			}

			// Collapse excessive fragmented dirty boxes into a single full rebuild.
			uint64_t sumVoxels = 0;
			for (const KClipmapIntBox& b : levelBoxes)
			{
				sumVoxels += b.VoxelCount();
			}
			if (sumVoxels > (fullLevelVoxels / 2u))
			{
				levelBoxes.clear();
				levelBoxes.push_back(level.logicalBounds);
			}
		}

		for (const KClipmapIntBox& box : levelBoxes)
		{
			if (box.IsEmpty())
			{
				continue;
			}
			KAABBBox expandedWorldBox;
			expandedWorldBox.InitFromMinMax(
				glm::vec3(box.min) * level.voxelSize - glm::vec3(truncWorld),
				glm::vec3(box.max) * level.voxelSize + glm::vec3(truncWorld));

			const uint32_t firstIndex = static_cast<uint32_t>(dirtyIndices.size());
			for (uint32_t instIdx = 0; instIdx < activeInstances.size(); ++instIdx)
			{
				if (expandedWorldBox.Intersect(activeInstances[instIdx].worldBound))
				{
					dirtyIndices.push_back(instIdx);
				}
			}
			const uint32_t count = static_cast<uint32_t>(dirtyIndices.size()) - firstIndex;

			DirtyDispatchItem item;
			item.level = levelIdx;
			item.logicalBox = box;
			item.firstInstanceIdx = firstIndex;
			item.instanceCount = count;
			dispatches.push_back(item);
			totalDirtyVoxels += box.VoxelCount();
		}
	}

	m_LastFrameDirtyRegions += static_cast<uint32_t>(dispatches.size());
	m_LastFrameDirtyVoxels += totalDirtyVoxels;

	if (dispatches.empty())
	{
		return;
	}

	const size_t oldInstCap = m_InstanceBufferCapacity;
	const size_t oldIdxCap = m_DirtyIndexBufferCapacity;
	if (!EnsureStorageBuffer(m_InstanceBuffer, m_InstanceBufferCapacity, std::max<size_t>(1u, activeInstances.size()), sizeof(KSDFInstanceDescGPU), "GlobalSDF_Instances") ||
		!EnsureStorageBuffer(m_DirtyIndexBuffer, m_DirtyIndexBufferCapacity, std::max<size_t>(1u, dirtyIndices.size()), sizeof(uint32_t), "GlobalSDF_DirtyIndices"))
	{
		return;
	}
	if ((oldInstCap != m_InstanceBufferCapacity) || (oldIdxCap != m_DirtyIndexBufferCapacity))
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		m_UpdatePipeline->BindStorageBuffer(2, m_InstanceBuffer, COMPUTE_RESOURCE_IN, true);
		m_UpdatePipeline->BindStorageBuffer(3, m_DirtyIndexBuffer, COMPUTE_RESOURCE_IN, true);
	}

	if (!activeInstances.empty())
	{
		std::vector<KSDFInstanceDescGPU> gpuInstances;
		gpuInstances.reserve(activeInstances.size());
		for (const ActiveInstanceCPU& item : activeInstances)
		{
			gpuInstances.push_back(item.gpu);
		}
		m_InstanceBuffer->Write(gpuInstances.data(), 0, gpuInstances.size() * sizeof(KSDFInstanceDescGPU));
	}
	if (!dirtyIndices.empty())
	{
		m_DirtyIndexBuffer->Write(dirtyIndices.data(), 0, dirtyIndices.size() * sizeof(uint32_t));
	}

	const uint32_t meshSDFCount = KRenderGlobal::MeshSDFManager.GetMeshDescCount();
	commandList.BeginDebugMarker(useHybridTarget ? "GlobalSDF_HybridMeshUpdate" : "GlobalSDF_Update", glm::vec4(0.2f, 0.8f, 0.9f, 1.0f));
	for (const DirtyDispatchItem& item : dispatches)
	{
		const KClipmapLevelState& level = m_Grid.GetLevel(item.level);
		const glm::ivec3 extent = item.logicalBox.Extent();

		SDFUpdateParamsGPU params;
		params.dirtyMinAndLevel = glm::ivec4(item.logicalBox.min, static_cast<int32_t>(item.level));
		params.dirtyExtentAndDim = glm::ivec4(extent, static_cast<int32_t>(level.dimension));
		params.voxelSizeAndTrunc = glm::vec4(level.voxelSize, m_TruncationVoxels, m_TruncationVoxels * level.voxelSize, 0.0f);
		params.instanceRange = glm::uvec4(item.firstInstanceIdx, item.instanceCount, meshSDFCount, 0u);

		KDynamicConstantBufferUsage usage;
		usage.binding = 6;
		usage.range = sizeof(params);
		if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage))
		{
			const uint32_t gx = KMath::DivideAndRoundUp(static_cast<uint32_t>(extent.x), 8u);
			const uint32_t gy = KMath::DivideAndRoundUp(static_cast<uint32_t>(extent.y), 8u);
			const uint32_t gz = KMath::DivideAndRoundUp(static_cast<uint32_t>(extent.z), 8u);
			commandList.Execute(m_UpdatePipeline, gx, gy, gz, &usage);
		}
	}
	if (useHybridTarget)
	{
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
	}
	commandList.EndDebugMarker();
}

void KGlobalSDFClipmap::Update(KRHICommandList& commandList, const KCamera* cameraOverride)
{
	const KCamera* activeCamera = cameraOverride ? cameraOverride : m_Camera;
	if (!m_Initialized || !m_Enable || !activeCamera)
	{
		m_LastFrameDirtyRegions = 0;
		m_LastFrameDirtyVoxels = 0;
		return;
	}
	if (m_BuildMode != KGlobalSDFBuildMode::MeshSDF)
	{
		return;
	}
	m_ReadSDFIndex = 0u;
	m_Camera = activeCamera;

	// Detect any transform or SDF updates that occurred outside explicit observer callbacks.
	for (auto& kv : m_TrackedEntities)
	{
		RefreshTrackedEntity(kv.second, true);
	}

	auto& atlas = KRenderGlobal::MeshSDFManager;
	if (atlas.HasAtlasPressure())
	{
		std::vector<bool> referenced(atlas.GetMeshDescCount(), false);
		for (const auto& kv : m_TrackedEntities)
		{
			const uint32_t index = kv.second.meshSDFIndex;
			if (index < referenced.size())
			{
				referenced[index] = true;
			}
		}
		if (atlas.ReclaimUnused(referenced, commandList))
		{
			for (auto& kv : m_TrackedEntities)
			{
				RefreshTrackedEntity(kv.second, true);
			}
			m_NeedFullRebuild = true;
		}
	}

	// Upload any newly registered Mesh SDFs and sync descriptor arrays before updating clipmap volumes.
	atlas.FlushPendingUploads(commandList);
	BindMeshSDFResources(commandList);

	// Pack all active SDF instances (1 instance per entity; sparse bricks are addressed inside GlobalBrickAtlas).
	KAABBBox activeBounds;
	KAABBBox allSceneBounds;
	std::vector<ActiveInstanceCPU> activeInstances;
	activeInstances.reserve(m_TrackedEntities.size());
	for (const auto& kv : m_TrackedEntities)
	{
		const TrackedEntity& tracked = kv.second;
		if (tracked.hasWorldBound && tracked.lastWorldBound.IsDefault())
		{
			allSceneBounds = allSceneBounds.Merge(tracked.lastWorldBound);
		}
		if (!tracked.hasValidSDF || tracked.meshSDFIndex == KMeshSDFManager::INVALID_INDEX)
		{
			continue;
		}
		ActiveInstanceCPU item;
		item.worldBound = tracked.lastWorldBound;
		activeBounds = activeBounds.Merge(item.worldBound);
		item.gpu.worldToLocal = glm::inverse(tracked.lastTransform);
		item.gpu.worldBoundMinAndMinScale = glm::vec4(tracked.lastWorldBound.GetMin(), ComputeMinAxisScale(tracked.lastTransform));
		float meshIdxBits = 0.0f;
		std::memcpy(&meshIdxBits, &tracked.meshSDFIndex, sizeof(meshIdxBits));
		item.gpu.worldBoundMaxAndMeshIdx = glm::vec4(tracked.lastWorldBound.GetMax(), meshIdxBits);
		activeInstances.push_back(item);
	}
	m_SceneWorldBounds = allSceneBounds;
	m_ActiveInstanceCount = static_cast<uint32_t>(activeInstances.size());

	// Keep the finest distance and radiance grids on visible geometry when
	// dollying through empty space outside the scene. Use the same center
	// on rebuild and scroll so the first movement cannot invalidate the grid.
	const glm::vec3 eye = m_Camera->GetPosition();
	const glm::vec3 gridCenter = activeBounds.IsDefault()
		? glm::clamp(eye, activeBounds.GetMin(), activeBounds.GetMax()) : eye;

	if (m_NeedFullRebuild)
	{
		m_Grid.Reset(gridCenter);
		m_NeedFullRebuild = false;
		m_LastFrameFullRebuild = true;
	}
	else
	{
		// Derive 1-slab per-frame scroll budget from clipmap geometry (minUpdateChange * dim^2) so motion stays flat.
		const uint64_t dim64 = static_cast<uint64_t>(m_Grid.GetDimension());
		const uint64_t step64 = (m_Grid.GetLevelCount() > 0u) ? static_cast<uint64_t>(m_Grid.GetLevel(0).minUpdateChange) : 4u;
		const uint64_t oneSlabVoxels = std::max<uint64_t>(1u, step64 * dim64 * dim64);
		m_Grid.UpdateCameraBudgeted(gridCenter, oneSlabVoxels);
		bool allLevelsFullRebuild = (m_Grid.GetLevelCount() > 0u);
		for (uint32_t levelIdx = 0; levelIdx < m_Grid.GetLevelCount(); ++levelIdx)
		{
			if (!m_Grid.GetLevel(levelIdx).fullRebuild)
			{
				allLevelsFullRebuild = false;
				break;
			}
		}
		m_LastFrameFullRebuild = allLevelsFullRebuild;
	}
	m_LastFrameScrollDirtyBoxes.clear();
	for (uint32_t levelIdx = 0; levelIdx < m_Grid.GetLevelCount(); ++levelIdx)
	{
		const KClipmapLevelState& level = m_Grid.GetLevel(levelIdx);
		if (level.fullRebuild)
		{
			m_LastFrameScrollDirtyBoxes.push_back({ levelIdx, level.logicalBounds });
		}
		else
		{
			for (const KClipmapIntBox& scrollBox : level.dirtyRegions)
			{
				if (!scrollBox.IsEmpty())
				{
					m_LastFrameScrollDirtyBoxes.push_back({ levelIdx, scrollBox });
				}
			}
		}
	}
	m_LastFrameEntityDirtyBoxes = m_PendingEntityDirtyBoxes;
	++m_UpdateSequence;

	m_LastFrameDirtyRegions = 0;
	m_LastFrameDirtyVoxels = 0;
	UpdateMeshSDFPass(commandList, activeInstances, /*forceFullRebuild=*/false, /*useHybridTarget=*/false);

	m_PendingEntityDirtyBoxes.clear();
	m_PendingMeshSDFDirtyBoxes.clear();
	UpdateQueryUniformBuffer(commandList);
}

void KGlobalSDFClipmap::UpdatePostGBuffer(KRHICommandList& commandList, const KCamera* cameraOverride)
{
	const KCamera* activeCamera = cameraOverride ? cameraOverride : m_Camera;
	if (!m_Initialized || !m_Enable || !activeCamera)
	{
		return;
	}
	if (!UsesFloodBackend())
	{
		return;
	}
	UpdateFlood(commandList, activeCamera);
}

void KGlobalSDFClipmap::UpdateFlood(KRHICommandList& commandList, const KCamera* activeCamera)
{
	m_Camera = activeCamera;
	if (!EnsureFloodResources())
	{
		m_BuildMode = KGlobalSDFBuildMode::MeshSDF;
		m_ReadSDFIndex = 0u;
		m_MeshSDFValid = false;
		m_NeedFullRebuild = true;
		Update(commandList, activeCamera);
		return;
	}

	IKRenderTargetPtr hiZMinRT = KRenderGlobal::HiZBuffer.GetMinBuffer();
	IKSamplerPtr hiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();
	IKRenderTargetPtr gbRT0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0);
	IKSamplerPtr gbClosest = KRenderGlobal::GBuffer.GetClosestSampler();
	if (!hiZMinRT || !hiZSampler || !gbRT0 || !gbClosest)
	{
		return;
	}

	IKFrameBufferPtr hiZMinFB = hiZMinRT->GetFrameBuffer();
	IKFrameBufferPtr gb0FB = gbRT0->GetFrameBuffer();
	if (!hiZMinFB || !gb0FB)
	{
		return;
	}

	if (hiZMinFB != m_BoundHiZMinBuffer || hiZSampler != m_BoundHiZSampler || gb0FB != m_BoundGBuffer0)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		m_BoundHiZMinBuffer = hiZMinFB;
		m_BoundHiZSampler = hiZSampler;
		m_BoundGBuffer0 = gb0FB;
		m_SeedValidatePipeline->BindSampler(0, m_BoundHiZMinBuffer, m_BoundHiZSampler, true);
		m_SeedInjectResetPipeline->BindSampler(0, m_BoundHiZMinBuffer, m_BoundHiZSampler, true);
		m_SeedInjectWritePipeline->BindSampler(0, m_BoundHiZMinBuffer, m_BoundHiZSampler, true);
		for (uint32_t slot = 0u; slot < 2u; ++slot)
		{
			if (m_TraceDebugPipeline[slot])
			{
				m_TraceDebugPipeline[slot]->BindSampler(2, m_BoundGBuffer0, gbClosest, true);
			}
		}
	}

	// Single-owner entity tracking pass for both GBufferFlood and Hybrid modes.
	// Include meshes without baked SDFs: Flood uses rasterized geometry.
	KAABBBox sceneBounds;
	for (auto& kv : m_TrackedEntities)
	{
		auto& tracked = kv.second;
		RefreshTrackedEntity(tracked, true);
		if (tracked.hasWorldBound && tracked.lastWorldBound.IsDefault())
		{
			sceneBounds = sceneBounds.Merge(tracked.lastWorldBound);
		}
	}
	m_SceneWorldBounds = sceneBounds;
	m_FloodCenter = m_Camera->GetPosition();
	if (sceneBounds.IsDefault())
	{
		m_FloodCenter = glm::clamp(m_FloodCenter, sceneBounds.GetMin(), sceneBounds.GetMax());
	}

	const bool isHybridMode = (m_BuildMode == KGlobalSDFBuildMode::Hybrid);
	std::vector<ActiveInstanceCPU> activeInstances;
	if (isHybridMode)
	{
		auto& atlas = KRenderGlobal::MeshSDFManager;
		if (atlas.HasAtlasPressure())
		{
			std::vector<bool> referenced(atlas.GetMeshDescCount(), false);
			for (const auto& kv : m_TrackedEntities)
			{
				const uint32_t index = kv.second.meshSDFIndex;
				if (index < referenced.size())
				{
					referenced[index] = true;
				}
			}
			if (atlas.ReclaimUnused(referenced, commandList))
			{
				for (auto& kv : m_TrackedEntities)
				{
					RefreshTrackedEntity(kv.second, true);
				}
				m_NeedFullRebuild = true;
				m_MeshSDFValid = false;
				InvalidateFloodHistory();
			}
		}

		atlas.FlushPendingUploads(commandList);
		BindMeshSDFResources(commandList);

		activeInstances.reserve(m_TrackedEntities.size());
		for (const auto& kv : m_TrackedEntities)
		{
			const TrackedEntity& tracked = kv.second;
			if (!tracked.hasValidSDF || tracked.meshSDFIndex == KMeshSDFManager::INVALID_INDEX)
			{
				continue;
			}
			ActiveInstanceCPU item;
			item.worldBound = tracked.lastWorldBound;
			item.gpu.worldToLocal = glm::inverse(tracked.lastTransform);
			item.gpu.worldBoundMinAndMinScale = glm::vec4(tracked.lastWorldBound.GetMin(), ComputeMinAxisScale(tracked.lastTransform));
			float meshIdxBits = 0.0f;
			std::memcpy(&meshIdxBits, &tracked.meshSDFIndex, sizeof(meshIdxBits));
			item.gpu.worldBoundMaxAndMeshIdx = glm::vec4(tracked.lastWorldBound.GetMax(), meshIdxBits);
			activeInstances.push_back(item);
		}
		m_ActiveInstanceCount = static_cast<uint32_t>(activeInstances.size());

		// Trigger a clean 1-frame Flood history reset whenever Hybrid switches between 0 and >0 MeshSDF instances.
		if (activeInstances.empty() && m_MeshSDFValid)
		{
			m_MeshSDFValid = false;
			m_NeedFullRebuild = true;
		}
		else if (!activeInstances.empty() && !m_MeshSDFValid)
		{
			m_NeedFullRebuild = true;
		}
	}
	else
	{
		m_ActiveInstanceCount = 0u;
		m_MeshSDFValid = false;
	}

	const uint32_t levelCount = m_Grid.GetLevelCount();
	const uint32_t dim = m_Grid.GetDimension();

	std::array<KClipmapIntBox, MAX_LEVELS> prevBounds = m_PreviousLevelBounds;
	std::array<bool, MAX_LEVELS> prevValid = m_FloodHistoryValid;

	if (m_NeedFullRebuild || !m_FloodHistoryReady)
	{
		m_Grid.Reset(m_FloodCenter);
		prevValid.fill(false);
		m_ReadSDFIndex = 0u;
		m_NeedFullRebuild = false;
		m_LastFrameFullRebuild = true;
	}
	else if (isHybridMode && !activeInstances.empty())
	{
		// Keep Hybrid MeshSDF scroll work bounded to 1 slab per frame so sprinting stays flat.
		const uint64_t dim64 = static_cast<uint64_t>(dim);
		const uint64_t step64 = (levelCount > 0u) ? static_cast<uint64_t>(m_Grid.GetLevel(0).minUpdateChange) : 4u;
		const uint64_t oneSlabVoxels = std::max<uint64_t>(1u, step64 * dim64 * dim64);
		m_Grid.UpdateCameraBudgeted(m_FloodCenter, oneSlabVoxels);
		bool allLevelsFullRebuild = (levelCount > 0u);
		for (uint32_t l = 0u; l < levelCount; ++l)
		{
			if (!m_Grid.GetLevel(l).fullRebuild)
			{
				allLevelsFullRebuild = false;
				break;
			}
		}
		m_LastFrameFullRebuild = allLevelsFullRebuild;
	}
	else
	{
		// Flood Validate already sweeps N^3 every frame, so unbudgeted immediate scrolling costs nothing extra.
		m_Grid.UpdateCamera(m_FloodCenter);
		bool allLevelsFullRebuild = (levelCount > 0u);
		for (uint32_t l = 0u; l < levelCount; ++l)
		{
			if (!m_Grid.GetLevel(l).fullRebuild)
			{
				allLevelsFullRebuild = false;
				break;
			}
		}
		m_LastFrameFullRebuild = allLevelsFullRebuild;
	}

	m_LastFrameScrollDirtyBoxes.clear();
	m_LastFrameEntityDirtyBoxes = m_PendingEntityDirtyBoxes;
	m_PendingEntityDirtyBoxes.clear();
	++m_UpdateSequence;

	uint32_t scrollBoxCount = 0u;
	uint64_t scrollVoxels = 0u;
	for (uint32_t l = 0u; l < levelCount; ++l)
	{
		const KClipmapLevelState& lvl = m_Grid.GetLevel(l);
		if (lvl.fullRebuild || !prevValid[l])
		{
			m_LastFrameScrollDirtyBoxes.push_back({ l, lvl.logicalBounds });
			++scrollBoxCount;
			scrollVoxels += lvl.logicalBounds.VoxelCount();
		}
		else
		{
			for (const KClipmapIntBox& scrollBox : lvl.dirtyRegions)
			{
				if (!scrollBox.IsEmpty())
				{
					m_LastFrameScrollDirtyBoxes.push_back({ l, scrollBox });
					++scrollBoxCount;
					scrollVoxels += scrollBox.VoxelCount();
				}
			}
		}
	}
	m_LastFrameDirtyRegions = scrollBoxCount;
	m_LastFrameDirtyVoxels = scrollVoxels;

	// In Hybrid mode, update the disjoint MeshSDF backing volumes before Flood SeedValidate/Propagate sample them.
	if (isHybridMode && !activeInstances.empty())
	{
		UpdateMeshSDFPass(commandList, activeInstances, /*forceFullRebuild=*/!m_MeshSDFValid, /*useHybridTarget=*/true);
		m_MeshSDFValid = true;
	}
	m_PendingMeshSDFDirtyBoxes.clear();

	const bool hasHybridMesh = (isHybridMode && !activeInstances.empty() && m_MeshSDFValid);

	const uint32_t renderW = std::max(1u, hiZMinFB->GetWidth());
	const uint32_t renderH = std::max(1u, hiZMinFB->GetHeight());
	const uint32_t hiZMaxMip = (KRenderGlobal::HiZBuffer.GetNumMips() > 0u)
		? (KRenderGlobal::HiZBuffer.GetNumMips() - 1u) : 0u;
	// Target ~960x540..1280x720 depth injection footprint regardless of display resolution (4x faster at 4K, 100% unchanged at 720p).
	uint32_t baseHiZMip = 0u;
	while ((renderW >> baseHiZMip) > 1280u && baseHiZMip < hiZMaxMip)
	{
		++baseHiZMip;
	}

	SDFFloodGridGPU gridUbo{};
	for (uint32_t l = 0u; l < levelCount && l < MAX_LEVELS; ++l)
	{
		const KClipmapLevelState& lvl = m_Grid.GetLevel(l);
		SDFFloodLevelGPU& dst = gridUbo.levels[l];
		const bool fullReset = (!prevValid[l] || lvl.fullRebuild);
		dst.currentMinAndDim = glm::ivec4(lvl.logicalBounds.min, static_cast<int32_t>(lvl.dimension));
		dst.currentMaxAndFullReset = glm::ivec4(lvl.logicalBounds.max, fullReset ? 1 : 0);
		dst.previousMinAndHistoryValid = glm::ivec4(prevBounds[l].min, prevValid[l] ? 1 : 0);
		dst.previousMaxAndReserved = glm::ivec4(prevBounds[l].max, 0);
		const float invH = (lvl.voxelSize > 1e-6f) ? (1.0f / lvl.voxelSize) : 1.0f;
		dst.voxelSizeAndTrunc = glm::vec4(lvl.voxelSize, m_TruncationVoxels, m_TruncationVoxels * lvl.voxelSize, invH);
	}
	uint32_t dirtyBoxCount = 0u;
	if (!m_LastFrameEntityDirtyBoxes.empty() && m_DirtyBoxUniformBuffer)
	{
		SDFFloodDirtyBoxesGPU dirtyUbo{};
		for (const KAABBBox& box : m_LastFrameEntityDirtyBoxes)
		{
			if (!box.IsDefault())
			{
				continue;
			}
			if (dirtyBoxCount < MAX_FLOOD_DIRTY_BOXES)
			{
				dirtyUbo.minBoxes[dirtyBoxCount] = glm::vec4(box.GetMin(), 0.0f);
				dirtyUbo.maxBoxes[dirtyBoxCount] = glm::vec4(box.GetMax(), 0.0f);
				++dirtyBoxCount;
			}
			else
			{
				// Merge overflow boxes into the last slot so no moving entity is ever skipped.
				const uint32_t last = MAX_FLOOD_DIRTY_BOXES - 1u;
				dirtyUbo.minBoxes[last] = glm::vec4(glm::min(glm::vec3(dirtyUbo.minBoxes[last]), box.GetMin()), 0.0f);
				dirtyUbo.maxBoxes[last] = glm::vec4(glm::max(glm::vec3(dirtyUbo.maxBoxes[last]), box.GetMax()), 0.0f);
			}
		}
		if (dirtyBoxCount > 0u)
		{
			commandList.UpdateUniformBuffer(m_DirtyBoxUniformBuffer, &dirtyUbo, 0, sizeof(dirtyUbo));
		}
	}

	gridUbo.gridAndRenderSize = glm::uvec4(dim, levelCount, renderW, renderH);
	gridUbo.floodConfig = glm::uvec4(
		baseHiZMip,
		dirtyBoxCount,
		(m_ReadSDFIndex & 1u) | (m_FloodConfig.conservativeUnbuilt ? 2u : 0u) | (hasHybridMesh ? 4u : 0u),
		m_FloodConfig.enableCoarseToFine ? 1u : 0u);
	gridUbo.tolerances = glm::vec4(
		std::max(0.0f, m_FloodConfig.depthToleranceVoxels),
		std::max(0.0f, m_FloodConfig.depthToleranceBase),
		static_cast<float>(hiZMaxMip),
		m_FloodConfig.allowSkyEmpty ? 1.0f : 0.0f);

	commandList.UpdateUniformBuffer(m_FloodGridUniformBuffer, &gridUbo, 0, sizeof(gridUbo));

	const uint32_t gxy = KMath::DivideAndRoundUp(dim, 8u);
	const uint32_t gz = KMath::DivideAndRoundUp(dim, 4u) * levelCount;
	const uint32_t injW = std::max(1u, renderW >> baseHiZMip);
	const uint32_t injH = std::max(1u, renderH >> baseHiZMip);
	const uint32_t injGX = KMath::DivideAndRoundUp(injW, 8u);
	const uint32_t injGY = KMath::DivideAndRoundUp(injH, 8u);
	const uint32_t baseIterations = std::max(1u, std::min(16u, m_FloodConfig.iterations));
	const uint32_t iterations = (m_LastFrameFullRebuild && (m_FloodConfig.conservativeUnbuilt || hasHybridMesh))
		? std::min(16u, std::max(baseIterations, static_cast<uint32_t>(std::ceil(m_TruncationVoxels))))
		: baseIterations;

	commandList.BeginDebugMarker("GlobalSDF_Flood", glm::vec4(0.15f, 0.85f, 0.70f, 1.0f));

	// Pass 1: Seed Validate & Scroll Clear (single multi-level dispatch, 8x8x4)
	{
		commandList.BeginDebugMarker("GlobalSDF_SeedValidate", glm::vec4(0.85f, 0.35f, 0.25f, 1.0f));
		commandList.Execute(m_SeedValidatePipeline, gxy, gxy, gz);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
	}

	// Pass 2a & 2b: GBuffer Seed Injection (Reset touched seeds -> Barrier -> AtomicMin write)
	{
		commandList.BeginDebugMarker("GlobalSDF_SeedInject", glm::vec4(0.95f, 0.75f, 0.20f, 1.0f));
		commandList.Execute(m_SeedInjectResetPipeline, injGX, injGY, 1u);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.Execute(m_SeedInjectWritePipeline, injGX, injGY, 1u);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
	}

	// Pass 3: Multi-Level Linear Flood (all levels advance in lockstep per iteration, then flip read slot)
	{
		commandList.BeginDebugMarker("GlobalSDF_Propagate", glm::vec4(0.20f, 0.70f, 0.95f, 1.0f));
		for (uint32_t it = 0u; it < iterations; ++it)
		{
			const uint32_t readSlot = m_ReadSDFIndex;
			commandList.Execute(m_FloodPipeline[readSlot], gxy, gxy, gz);
			commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
			m_ReadSDFIndex = 1u - readSlot;
		}
		commandList.EndDebugMarker();
	}

	commandList.EndDebugMarker();

	// Commit GPU-submitted bounds as next frame's valid history.
	for (uint32_t l = 0u; l < levelCount && l < MAX_LEVELS; ++l)
	{
		m_PreviousLevelBounds[l] = m_Grid.GetLevel(l).logicalBounds;
		m_FloodHistoryValid[l] = true;
	}
	m_FloodHistoryReady = true;

	UpdateQueryUniformBuffer(commandList);
}

void KGlobalSDFClipmap::UpdateQueryUniformBuffer(KRHICommandList& commandList)
{
	if (!m_QueryUniformBuffer)
	{
		return;
	}
	KGlobalSDFQueryUniformGPU ubo{};
	const uint32_t levelCount = m_Grid.GetLevelCount();
	for (uint32_t i = 0; i < levelCount && i < MAX_LEVELS; ++i)
	{
		const KClipmapLevelState& level = m_Grid.GetLevel(i);
		ubo.levelMinAndVoxelSize[i] = glm::vec4(level.GetWorldMin(), level.voxelSize);
		ubo.levelMaxAndExtent[i] = glm::vec4(level.GetWorldMax(), level.GetWorldExtent());
	}
	// gridParams.w flags: bit 0 = Flood backend active, bit 1 = conservative unbuilt-as-occluded, bit 2 = Hybrid MeshSDF fallback active.
	uint32_t queryFlags = 0u;
	if (m_BuildMode == KGlobalSDFBuildMode::Hybrid && m_ActiveInstanceCount > 0u && m_MeshSDFValid)
	{
		queryFlags = 1u | 4u;
	}
	else if (UsesFloodBackend())
	{
		queryFlags = 1u | (m_FloodConfig.conservativeUnbuilt ? 2u : 0u);
	}
	ubo.gridParams = glm::uvec4(m_Grid.GetDimension(), levelCount, m_TraceMaxSteps, queryFlags);
	ubo.traceParams = glm::vec4(m_TruncationVoxels, m_TraceHitEpsScale, m_TraceStepScale, m_TraceMinStepScale);
	if (m_SceneWorldBounds.IsDefault() && levelCount > 0u)
	{
		const float outerVox = m_Grid.GetLevel(levelCount - 1u).voxelSize;
		const glm::vec3 pad(std::max(outerVox, 2.0f * m_Grid.GetBaseVoxelSize()));
		ubo.sceneBoundsMin = glm::vec4(m_SceneWorldBounds.GetMin() - pad, 1.0f);
		ubo.sceneBoundsMax = glm::vec4(m_SceneWorldBounds.GetMax() + pad, 0.0f);
	}
	else
	{
		ubo.sceneBoundsMin = glm::vec4(0.0f);
		ubo.sceneBoundsMax = glm::vec4(0.0f);
	}
	commandList.UpdateUniformBuffer(m_QueryUniformBuffer, &ubo, 0, sizeof(ubo));
}

void KGlobalSDFClipmap::UpdateDebug(KRHICommandList& commandList)
{
	if (!m_Initialized || !m_Enable || m_DebugView == DV_OFF)
	{
		return;
	}
	if (m_DebugView == DV_SLICE)
	{
		DispatchSliceDebug(commandList);
	}
	else if (m_DebugView == DV_SEED_SLICE)
	{
		DispatchSeedSliceDebug(commandList);
	}
	else if (m_DebugView >= DV_NORMAL && m_DebugView <= DV_GBUFFER_DIFF)
	{
		DispatchTraceDebug(commandList);
	}
}

void KGlobalSDFClipmap::DispatchSliceDebug(KRHICommandList& commandList)
{
	const uint32_t slot = (m_ReadSDFIndex == 1u && m_SliceDebugPipeline[1]) ? 1u : 0u;
	if (!m_SliceDebugPipeline[slot] || !m_DebugTarget)
	{
		return;
	}

	const uint32_t levelIdx = std::min(m_SliceLevel, m_Grid.GetLevelCount() - 1u);
	const uint32_t axis = std::min(m_SliceAxis, 2u);
	const KClipmapLevelState& level = m_Grid.GetLevel(levelIdx);

	SDFSliceDebugParamsGPU params;
	params.logicalMinAndDim = glm::ivec4(level.logicalBounds.min, static_cast<int32_t>(level.dimension));
	params.outputSizeLevelAxis = glm::uvec4(DEBUG_SLICE_SIZE, DEBUG_SLICE_SIZE, levelIdx, axis);
	params.slicePosAndTrunc = glm::vec4(std::max(0.0f, std::min(1.0f, m_SlicePosition)), m_TruncationVoxels, level.voxelSize, 0.0f);

	KDynamicConstantBufferUsage usage;
	usage.binding = 2;
	usage.range = sizeof(params);
	if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage))
	{
		commandList.BeginDebugMarker("GlobalSDF_SliceDebug", glm::vec4(0.9f, 0.6f, 0.2f, 1.0f));
		commandList.Execute(
			m_SliceDebugPipeline[slot],
			KMath::DivideAndRoundUp(DEBUG_SLICE_SIZE, 8u),
			KMath::DivideAndRoundUp(DEBUG_SLICE_SIZE, 8u),
			1u,
			&usage);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER);
		commandList.EndDebugMarker();
	}
}

void KGlobalSDFClipmap::DispatchSeedSliceDebug(KRHICommandList& commandList)
{
	if (!m_FloodResourcesReady || !m_FloodHistoryReady || !m_SeedSliceDebugPipeline || !m_DebugTarget)
	{
		return;
	}

	const uint32_t levelIdx = std::min(m_SliceLevel, m_Grid.GetLevelCount() - 1u);
	const uint32_t axis = std::min(m_SliceAxis, 2u);
	const KClipmapLevelState& level = m_Grid.GetLevel(levelIdx);

	SDFSliceDebugParamsGPU params;
	params.logicalMinAndDim = glm::ivec4(level.logicalBounds.min, static_cast<int32_t>(level.dimension));
	params.outputSizeLevelAxis = glm::uvec4(DEBUG_SLICE_SIZE, DEBUG_SLICE_SIZE, levelIdx, axis);
	params.slicePosAndTrunc = glm::vec4(std::max(0.0f, std::min(1.0f, m_SlicePosition)), m_TruncationVoxels, level.voxelSize, 0.0f);

	KDynamicConstantBufferUsage usage;
	usage.binding = 2;
	usage.range = sizeof(params);
	if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage))
	{
		commandList.BeginDebugMarker("GlobalSDF_SeedSliceDebug", glm::vec4(0.25f, 0.95f, 0.45f, 1.0f));
		commandList.Execute(
			m_SeedSliceDebugPipeline,
			KMath::DivideAndRoundUp(DEBUG_SLICE_SIZE, 8u),
			KMath::DivideAndRoundUp(DEBUG_SLICE_SIZE, 8u),
			1u,
			&usage);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER);
		commandList.EndDebugMarker();
	}
}

void KGlobalSDFClipmap::DispatchTraceDebug(KRHICommandList& commandList)
{
	const uint32_t slot = (m_ReadSDFIndex == 1u && m_TraceDebugPipeline[1]) ? 1u : 0u;
	if (!m_TraceDebugPipeline[slot] || !m_TraceDebugTarget || !m_Camera)
	{
		return;
	}

	if (m_TraceDebugTarget->GetFrameBuffer()->GetWidth() != m_ViewportWidth ||
		m_TraceDebugTarget->GetFrameBuffer()->GetHeight() != m_ViewportHeight)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		if (KRenderGlobal::RenderDevice) KRenderGlobal::RenderDevice->Wait();
		if (!RecreateTraceDebugTarget(m_ViewportWidth, m_ViewportHeight))
		{
			return;
		}
		for (uint32_t s = 0u; s < 2u; ++s)
		{
			if (m_TraceDebugPipeline[s])
			{
				m_TraceDebugPipeline[s]->BindStorageImage(4, m_TraceDebugTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, true);
			}
		}
	}

	IKFrameBufferPtr gbuffer0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer();
	if (gbuffer0 != m_BoundGBuffer0)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		m_BoundGBuffer0 = gbuffer0;
		IKSamplerPtr gbClosest = KRenderGlobal::GBuffer.GetClosestSampler();
		for (uint32_t s = 0u; s < 2u; ++s)
		{
			if (m_TraceDebugPipeline[s])
			{
				m_TraceDebugPipeline[s]->BindSampler(2, m_BoundGBuffer0, gbClosest, true);
			}
		}
	}

	const uint32_t outerLevel = m_Grid.GetLevelCount() - 1u;
	const float maxTraceDist = m_Grid.GetLevel(outerLevel).GetWorldExtent() * 1.73205f;

	SDFTraceDebugParamsGPU params;
	params.sizeModeMaxSteps = glm::uvec4(m_ViewportWidth, m_ViewportHeight, m_DebugView, std::max(1u, m_TraceMaxSteps));
	params.traceRange = glm::vec4(std::max(0.05f, m_Camera->GetNear()), maxTraceDist, 4.0f, 0.0f);

	KDynamicConstantBufferUsage usage;
	usage.binding = 5;
	usage.range = sizeof(params);
	if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage))
	{
		commandList.BeginDebugMarker("GlobalSDF_TraceDebug", glm::vec4(0.2f, 0.9f, 0.5f, 1.0f));
		commandList.Execute(
			m_TraceDebugPipeline[slot],
			KMath::DivideAndRoundUp(m_ViewportWidth, 8u),
			KMath::DivideAndRoundUp(m_ViewportHeight, 8u),
			1u,
			&usage);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER);
		commandList.EndDebugMarker();
	}
}

bool KGlobalSDFClipmap::DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	const bool active = m_Initialized && m_Enable;
	m_DebugDrawer.GetEnable() = active && (m_DebugView == DV_SLICE || (m_DebugView == DV_SEED_SLICE && m_FloodResourcesReady && m_FloodHistoryReady));
	m_TraceDebugDrawer.GetEnable() = active && (m_DebugView >= DV_NORMAL && m_DebugView <= DV_GBUFFER_DIFF);
	bool ok = m_DebugDrawer.Render(renderPass, commandList);
	ok = m_TraceDebugDrawer.Render(renderPass, commandList) && ok;
	return ok;
}
