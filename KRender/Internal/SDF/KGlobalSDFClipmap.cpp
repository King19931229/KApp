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
		!KRenderGlobal::RenderDevice->CreateComputePipeline(m_SliceDebugPipeline) ||
		!KRenderGlobal::RenderDevice->CreateComputePipeline(m_TraceDebugPipeline))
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
	m_UpdatePipeline->BindStorageImages(5, volumeImages, PF_R16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_UpdatePipeline->BindDynamicUniformBuffer(6);
	m_BoundMeshSDFRevision = sdfMgr.GetResourceRevision();

	KShaderCompileEnvironment env;
	env.enableSourceDebug = false;
	env.macros.push_back({ "SDF_CLIPMAP_LEVEL_COUNT", std::to_string(levelCount) });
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

	m_SliceDebugPipeline->BindSamplers(0, volumeImages, volumeSamplers, false);
	m_SliceDebugPipeline->BindStorageImage(1, m_DebugTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, false);
	m_SliceDebugPipeline->BindDynamicUniformBuffer(2);
	if (!m_SliceDebugPipeline->Init("sdf/sdf_slice_debug.comp", env, false))
	{
		UnInit();
		return false;
	}
	m_SliceDebugPipeline->SetDebugName("GlobalSDF_SliceDebug");

	if (!RecreateTraceDebugTarget(m_ViewportWidth, m_ViewportHeight))
	{
		UnInit();
		return false;
	}

	m_BoundGBuffer0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer();
	m_TraceDebugPipeline->BindSamplers(0, volumeImages, volumeSamplers, false);
	m_TraceDebugPipeline->BindUniformBuffer(1, m_QueryUniformBuffer);
	m_TraceDebugPipeline->BindSampler(2, m_BoundGBuffer0, KRenderGlobal::GBuffer.GetClosestSampler(), true);
	m_TraceDebugPipeline->BindUniformBuffer(3, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
	m_TraceDebugPipeline->BindStorageImage(4, m_TraceDebugTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, true);
	m_TraceDebugPipeline->BindDynamicUniformBuffer(5);
	if (!m_TraceDebugPipeline->Init("sdf/sdf_debug.comp", env, false))
	{
		UnInit();
		return false;
	}
	m_TraceDebugPipeline->SetDebugName("GlobalSDF_TraceDebug");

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
	m_LastFrameScrollDirtyBoxes.clear();
	m_LastFrameEntityDirtyBoxes.clear();
	m_UpdateSequence = 0;
	m_LastFrameFullRebuild = false;

	m_DebugDrawer.UnInit();
	m_TraceDebugDrawer.UnInit();
	SAFE_UNINIT(m_DebugTarget);
	SAFE_UNINIT(m_TraceDebugTarget);
	SAFE_UNINIT(m_TraceDebugPipeline);
	SAFE_UNINIT(m_SliceDebugPipeline);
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
	m_Grid.UnInit();

	m_Scene = nullptr;
	m_Camera = nullptr;
	m_InstanceBufferCapacity = 0;
	m_DirtyIndexBufferCapacity = 0;
	m_BoundMeshSDFRevision = 0;
	m_TotalGPUMemoryBytes = 0;
	m_ActiveInstanceCount = 0;
	m_LastFrameDirtyRegions = 0;
	m_LastFrameDirtyVoxels = 0;
	m_NeedFullRebuild = true;
	m_Initialized = false;
}

bool KGlobalSDFClipmap::RecreateTraceDebugTarget(uint32_t width, uint32_t height)
{
	m_ViewportWidth = std::max(1u, width);
	m_ViewportHeight = std::max(1u, height);

	m_TraceDebugDrawer.UnInit();
	SAFE_UNINIT(m_TraceDebugTarget);

	if (!KRenderGlobal::RenderDevice->CreateRenderTarget(m_TraceDebugTarget) ||
		!m_TraceDebugTarget->InitFromStorage(m_ViewportWidth, m_ViewportHeight, 1, PF_R8G8B8A8_UNORM))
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
	if (RecreateTraceDebugTarget(width, height) && m_TraceDebugPipeline)
	{
		m_BoundGBuffer0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer();
		m_TraceDebugPipeline->BindSampler(2, m_BoundGBuffer0, KRenderGlobal::GBuffer.GetClosestSampler(), true);
		m_TraceDebugPipeline->BindStorageImage(4, m_TraceDebugTarget->GetFrameBuffer(), PF_R8G8B8A8_UNORM, COMPUTE_RESOURCE_OUT, 0, true);
	}
}

void KGlobalSDFClipmap::RequestFullRebuild()
{
	m_NeedFullRebuild = true;
}

IKFrameBufferPtr KGlobalSDFClipmap::GetSDFVolume(uint32_t level) const
{
	if (level < m_SDFVolumes.size() && m_SDFVolumes[level])
	{
		return m_SDFVolumes[level]->GetFrameBuffer();
	}
	return nullptr;
}

std::vector<IKFrameBufferPtr> KGlobalSDFClipmap::GetSDFVolumes() const
{
	std::vector<IKFrameBufferPtr> volumes;
	volumes.reserve(m_SDFVolumes.size());
	for (const IKRenderTargetPtr& target : m_SDFVolumes)
	{
		volumes.push_back(target ? target->GetFrameBuffer() : nullptr);
	}
	return volumes;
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
	// Use persistent = false so KVulkanBufferManager ring-buffers per-frame host-visible uploads across in-flight frames.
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
	if (tracked.hasValidSDF && tracked.lastWorldBound.IsDefault())
	{
		m_PendingEntityDirtyBoxes.push_back(tracked.lastWorldBound);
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

	const bool prevValid = tracked.hasValidSDF;
	const KAABBBox prevBound = tracked.lastWorldBound;

	KTransformComponent* transformComp = nullptr;
	KMeshPtr mesh = tracked.renderComponent->GetMesh();
	std::shared_ptr<KMeshSDFData> sdfData = (mesh && !tracked.renderComponent->IsUtility()) ? mesh->GetSDFData() : nullptr;

	uint32_t newMeshIdx = KMeshSDFManager::INVALID_INDEX;
	KAABBBox newBound;
	glm::mat4 newTransform(1.0f);
	bool newValid = false;

	if (sdfData && sdfData->IsValid() && tracked.entity->GetComponent(CT_TRANSFORM, &transformComp) && transformComp)
	{
		newMeshIdx = KRenderGlobal::MeshSDFManager.RegisterOrGet(sdfData);
		if (newMeshIdx != KMeshSDFManager::INVALID_INDEX)
		{
			newTransform = transformComp->GetFinal_RenderThread();
			KAABBBox localSDFBox;
			localSDFBox.InitFromMinMax(sdfData->localMin, sdfData->localMax);
			newBound = localSDFBox.Transform(newTransform);
			newValid = newBound.IsDefault();
		}
	}

	const bool changed = (prevValid != newValid) ||
		(newValid && (tracked.meshSDFIndex != newMeshIdx || MatricesDiffer(tracked.lastTransform, newTransform)));

	if (emitDirty && changed)
	{
		if (prevValid && prevBound.IsDefault())
		{
			m_PendingEntityDirtyBoxes.push_back(prevBound);
		}
		if (newValid && newBound.IsDefault())
		{
			m_PendingEntityDirtyBoxes.push_back(newBound);
		}
	}

	tracked.meshSDFIndex = newMeshIdx;
	tracked.lastTransform = newTransform;
	tracked.lastWorldBound = newBound;
	tracked.hasValidSDF = newValid;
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

void KGlobalSDFClipmap::Update(KRHICommandList& commandList, const KCamera* cameraOverride)
{
	const KCamera* activeCamera = cameraOverride ? cameraOverride : m_Camera;
	if (!m_Initialized || !m_Enable || !activeCamera)
	{
		m_LastFrameDirtyRegions = 0;
		m_LastFrameDirtyVoxels = 0;
		return;
	}
	m_Camera = activeCamera;

	// Detect any transform or SDF updates that occurred outside explicit observer callbacks.
	for (auto& kv : m_TrackedEntities)
	{
		RefreshTrackedEntity(kv.second, true);
	}

	// Upload any newly registered Mesh SDFs and sync descriptor arrays before updating clipmap volumes.
	KRenderGlobal::MeshSDFManager.FlushPendingUploads(commandList);
	BindMeshSDFResources(commandList);

	if (m_NeedFullRebuild)
	{
		m_Grid.Reset(m_Camera->GetPosition());
		m_NeedFullRebuild = false;
		m_LastFrameFullRebuild = true;
	}
	else
	{
		// Derive 1-slab per-frame scroll budget from clipmap geometry (minUpdateChange * dim^2) so motion stays flat.
		const uint64_t dim64 = static_cast<uint64_t>(m_Grid.GetDimension());
		const uint64_t step64 = (m_Grid.GetLevelCount() > 0u) ? static_cast<uint64_t>(m_Grid.GetLevel(0).minUpdateChange) : 4u;
		const uint64_t oneSlabVoxels = std::max<uint64_t>(1u, step64 * dim64 * dim64);
		m_Grid.UpdateCameraBudgeted(m_Camera->GetPosition(), oneSlabVoxels);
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
	m_LastFrameEntityDirtyBoxes = m_PendingEntityDirtyBoxes;
	++m_UpdateSequence;

	// Pack all active SDF instances (1 instance per entity; sparse bricks are addressed inside GlobalBrickAtlas).
	std::vector<ActiveInstanceCPU> activeInstances;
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

	// Build dirty dispatch items and per-dirty-box affected instance index lists.
	std::vector<DirtyDispatchItem> dispatches;
	std::vector<uint32_t> dirtyIndices;
	uint64_t totalDirtyVoxels = 0;

	const uint32_t levelCount = m_Grid.GetLevelCount();
	const uint32_t dim = m_Grid.GetDimension();
	const uint64_t fullLevelVoxels = uint64_t(dim) * dim * dim;

	for (uint32_t levelIdx = 0; levelIdx < levelCount; ++levelIdx)
	{
		const KClipmapLevelState& level = m_Grid.GetLevel(levelIdx);
		const float truncWorld = m_TruncationVoxels * level.voxelSize;

		std::vector<KClipmapIntBox> levelBoxes;
		if (level.fullRebuild)
		{
			levelBoxes.push_back(level.logicalBounds);
			m_LastFrameScrollDirtyBoxes.push_back({ levelIdx, level.logicalBounds });
		}
		else
		{
			levelBoxes = level.dirtyRegions;
			for (const KClipmapIntBox& scrollBox : level.dirtyRegions)
			{
				if (!scrollBox.IsEmpty())
				{
					m_LastFrameScrollDirtyBoxes.push_back({ levelIdx, scrollBox });
				}
			}
			for (const KAABBBox& entityBox : m_PendingEntityDirtyBoxes)
			{
				KClipmapIntBox clipped;
				if (m_Grid.ClipWorldBoxToLevel(levelIdx, entityBox, truncWorld, clipped))
				{
					levelBoxes.push_back(clipped);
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

	m_PendingEntityDirtyBoxes.clear();
	m_LastFrameDirtyRegions = static_cast<uint32_t>(dispatches.size());
	m_LastFrameDirtyVoxels = totalDirtyVoxels;

	if (!dispatches.empty())
	{
		bool needRebindBuffers = false;
		const size_t oldInstCap = m_InstanceBufferCapacity;
		const size_t oldIdxCap = m_DirtyIndexBufferCapacity;
		if (!EnsureStorageBuffer(m_InstanceBuffer, m_InstanceBufferCapacity, std::max<size_t>(1u, activeInstances.size()), sizeof(KSDFInstanceDescGPU), "GlobalSDF_Instances") ||
			!EnsureStorageBuffer(m_DirtyIndexBuffer, m_DirtyIndexBufferCapacity, std::max<size_t>(1u, dirtyIndices.size()), sizeof(uint32_t), "GlobalSDF_DirtyIndices"))
		{
			return;
		}
		needRebindBuffers = (oldInstCap != m_InstanceBufferCapacity) || (oldIdxCap != m_DirtyIndexBufferCapacity);
		if (needRebindBuffers)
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
		commandList.BeginDebugMarker("GlobalSDF_Update", glm::vec4(0.2f, 0.8f, 0.9f, 1.0f));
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
		commandList.EndDebugMarker();
	}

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
	ubo.gridParams = glm::uvec4(m_Grid.GetDimension(), levelCount, m_TraceMaxSteps, 0u);
	ubo.traceParams = glm::vec4(m_TruncationVoxels, m_TraceHitEpsScale, m_TraceStepScale, m_TraceMinStepScale);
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
	else if (m_DebugView >= DV_NORMAL && m_DebugView < DV_COUNT)
	{
		DispatchTraceDebug(commandList);
	}
}

void KGlobalSDFClipmap::DispatchSliceDebug(KRHICommandList& commandList)
{
	if (!m_SliceDebugPipeline || !m_DebugTarget)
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
			m_SliceDebugPipeline,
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
	if (!m_TraceDebugPipeline || !m_TraceDebugTarget || !m_Camera)
	{
		return;
	}

	IKFrameBufferPtr gbuffer0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer();
	if (gbuffer0 != m_BoundGBuffer0)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		m_BoundGBuffer0 = gbuffer0;
		m_TraceDebugPipeline->BindSampler(2, m_BoundGBuffer0, KRenderGlobal::GBuffer.GetClosestSampler(), true);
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
			m_TraceDebugPipeline,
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
	m_DebugDrawer.GetEnable() = active && (m_DebugView == DV_SLICE);
	m_TraceDebugDrawer.GetEnable() = active && (m_DebugView >= DV_NORMAL && m_DebugView < DV_COUNT);
	bool ok = m_DebugDrawer.Render(renderPass, commandList);
	ok = m_TraceDebugDrawer.Render(renderPass, commandList) && ok;
	return ok;
}
