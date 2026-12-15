#pragma once
#include "Interface/IKBuffer.h"
#include "Interface/IKComputePipeline.h"
#include "Interface/IKRenderScene.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKSampler.h"
#include "KBase/Interface/Component/IKRenderComponent.h"
#include "Internal/Object/KDebugDrawer.h"
#include "Internal/Render/KRHICommandList.h"
#include "Internal/SDF/KClipmapGrid.h"
#include <cstdint>
#include <unordered_map>
#include <vector>

struct KSDFInstanceDescGPU
{
	glm::mat4 worldToLocal = glm::mat4(1.0f);
	glm::vec4 worldBoundMinAndMinScale = glm::vec4(0.0f);
	glm::vec4 worldBoundMaxAndMeshIdx = glm::vec4(0.0f);
};
static_assert(sizeof(KSDFInstanceDescGPU) == 96, "KSDFInstanceDescGPU must match GLSL SDFInstanceDesc");

struct KGlobalSDFQueryUniformGPU
{
	glm::vec4 levelMinAndVoxelSize[KClipmapGrid::MAX_LEVELS];
	glm::vec4 levelMaxAndExtent[KClipmapGrid::MAX_LEVELS];
	glm::uvec4 gridParams;  // x = dimension, y = levelCount, z = maxSteps, w = reserved
	glm::vec4 traceParams;  // x = truncVoxels, y = hitEpsScale, z = stepScale, w = minStepScale
};
static_assert(sizeof(KGlobalSDFQueryUniformGPU) == 288, "KGlobalSDFQueryUniformGPU must match GLSL SDF_GlobalQueryUBO");

class KRenderComponent;

class KGlobalSDFClipmap
{
public:
	enum DebugView : uint32_t
	{
		DV_OFF = 0,
		DV_SLICE = 1,
		DV_NORMAL = 2,
		DV_HIT_LEVEL = 3,
		DV_STEP_COUNT = 4,
		DV_GBUFFER_DIFF = 5,
		DV_COUNT = 6
	};

	static constexpr uint32_t MAX_LEVELS = KClipmapGrid::MAX_LEVELS;
	static constexpr uint32_t DEBUG_SLICE_SIZE = 512u;

	KGlobalSDFClipmap();
	~KGlobalSDFClipmap();

	bool Init(IKRenderScene* scene, const KCamera* camera,
		uint32_t width, uint32_t height,
		uint32_t dimension = 128, uint32_t levelCount = 4, float baseVoxelSize = 10.0f,
		uint32_t minUpdateChange = 4, float truncationVoxels = 6.0f);
	void UnInit();
	void Resize(uint32_t width, uint32_t height);

	void Update(KRHICommandList& commandList, const KCamera* cameraOverride = nullptr);
	// Dispatches active debug visualization (runs after GBuffer is transitioned to SHADER_READ_ONLY).
	void UpdateDebug(KRHICommandList& commandList);
	bool DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList);

	void RequestFullRebuild();

	bool IsReady() const { return m_Initialized; }
	const KClipmapGrid& GetGrid() const { return m_Grid; }
	float GetTruncationVoxels() const { return m_TruncationVoxels; }

	IKFrameBufferPtr GetSDFVolume(uint32_t level) const;
	std::vector<IKFrameBufferPtr> GetSDFVolumes() const;
	IKSamplerPtr GetVolumeSampler() const { return m_VolumeSampler ? *m_VolumeSampler : nullptr; }
	IKUniformBufferPtr GetQueryUniformBuffer() const { return m_QueryUniformBuffer; }
	IKFrameBufferPtr GetTraceDebugTarget() const { return m_TraceDebugTarget ? m_TraceDebugTarget->GetFrameBuffer() : nullptr; }

	// Controls (exposed to ImGui & tests)
	bool& GetEnable() { return m_Enable; }
	uint32_t& GetDebugView() { return m_DebugView; }
	uint32_t& GetSliceLevel() { return m_SliceLevel; }
	uint32_t& GetSliceAxis() { return m_SliceAxis; }
	float& GetSlicePosition() { return m_SlicePosition; }
	uint32_t& GetTraceMaxSteps() { return m_TraceMaxSteps; }
	float& GetTraceHitEpsScale() { return m_TraceHitEpsScale; }
	float& GetTraceStepScale() { return m_TraceStepScale; }
	float& GetTraceMinStepScale() { return m_TraceMinStepScale; }

	// Live telemetry
	struct DirtyBoxRecord
	{
		uint32_t level = 0;
		KClipmapIntBox logicalBox;
	};
	uint32_t GetActiveInstanceCount() const { return m_ActiveInstanceCount; }
	uint32_t GetLastFrameDirtyRegions() const { return m_LastFrameDirtyRegions; }
	uint64_t GetLastFrameDirtyVoxels() const { return m_LastFrameDirtyVoxels; }
	uint64_t GetTotalGPUMemoryBytes() const { return m_TotalGPUMemoryBytes; }
	bool WasLastFrameFullRebuild() const { return m_LastFrameFullRebuild; }
	const std::vector<DirtyBoxRecord>& GetLastFrameScrollDirtyBoxes() const { return m_LastFrameScrollDirtyBoxes; }
	const std::vector<KAABBBox>& GetLastFrameEntityDirtyBoxes() const { return m_LastFrameEntityDirtyBoxes; }
	uint64_t GetUpdateSequence() const { return m_UpdateSequence; }

private:
	struct TrackedEntity
	{
		IKEntity* entity = nullptr;
		KRenderComponent* renderComponent = nullptr;
		KAABBBox lastWorldBound;
		glm::mat4 lastTransform = glm::mat4(1.0f);
		uint32_t meshSDFIndex = UINT32_MAX;
		bool hasValidSDF = false;
	};

	struct ActiveInstanceCPU
	{
		KAABBBox worldBound;
		KSDFInstanceDescGPU gpu;
	};

	struct DirtyDispatchItem
	{
		uint32_t level = 0;
		KClipmapIntBox logicalBox;
		uint32_t firstInstanceIdx = 0;
		uint32_t instanceCount = 0;
	};

	void OnSceneChanged(EntitySceneOp op, IKEntity* entity);
	void OnRenderComponentChanged(IKRenderComponent* renderComponent, bool init);
	void TrackEntity(IKEntity* entity);
	void UntrackEntity(IKEntity* entity, bool unregisterCallback = true);
	void RefreshTrackedEntity(TrackedEntity& tracked, bool emitDirty);

	bool EnsureStorageBuffer(IKStorageBufferPtr& buffer, size_t& capacity, size_t requiredCount, size_t elemSize, const char* name);
	bool RecreateTraceDebugTarget(uint32_t width, uint32_t height);
	bool BindMeshSDFResources(KRHICommandList& commandList);
	void UpdateQueryUniformBuffer(KRHICommandList& commandList);
	void DispatchSliceDebug(KRHICommandList& commandList);
	void DispatchTraceDebug(KRHICommandList& commandList);

	IKRenderScene* m_Scene = nullptr;
	const KCamera* m_Camera = nullptr;
	KClipmapGrid m_Grid;
	float m_TruncationVoxels = 4.0f;
	uint32_t m_ViewportWidth = 1;
	uint32_t m_ViewportHeight = 1;

	std::vector<IKRenderTargetPtr> m_SDFVolumes;
	KSamplerRef m_VolumeSampler;
	IKUniformBufferPtr m_QueryUniformBuffer;

	IKStorageBufferPtr m_InstanceBuffer;
	size_t m_InstanceBufferCapacity = 0;
	IKStorageBufferPtr m_DirtyIndexBuffer;
	size_t m_DirtyIndexBufferCapacity = 0;

	IKComputePipelinePtr m_UpdatePipeline;
	IKComputePipelinePtr m_SliceDebugPipeline;
	IKComputePipelinePtr m_TraceDebugPipeline;

	IKRenderTargetPtr m_DebugTarget;
	KRTDebugDrawer m_DebugDrawer;
	IKRenderTargetPtr m_TraceDebugTarget;
	KRTDebugDrawer m_TraceDebugDrawer;
	IKFrameBufferPtr m_BoundGBuffer0;

	EntityObserverFunc m_OnSceneChangedFunc;
	RenderComponentObserverFunc m_OnRenderComponentChangedFunc;
	std::unordered_map<IKEntity*, TrackedEntity> m_TrackedEntities;
	std::unordered_map<IKRenderComponent*, IKEntity*> m_ComponentToEntity;
	std::vector<KAABBBox> m_PendingEntityDirtyBoxes;
	std::vector<DirtyBoxRecord> m_LastFrameScrollDirtyBoxes;
	std::vector<KAABBBox> m_LastFrameEntityDirtyBoxes;
	uint64_t m_UpdateSequence = 0;
	bool m_LastFrameFullRebuild = false;

	uint64_t m_BoundMeshSDFRevision = 0;
	uint64_t m_TotalGPUMemoryBytes = 0;
	uint32_t m_ActiveInstanceCount = 0;
	uint32_t m_LastFrameDirtyRegions = 0;
	uint64_t m_LastFrameDirtyVoxels = 0;

	bool m_Initialized = false;
	bool m_Enable = true;
	bool m_NeedFullRebuild = true;
	uint32_t m_DebugView = DV_OFF;
	uint32_t m_SliceLevel = 0;
	uint32_t m_SliceAxis = 1; // 0=X, 1=Y (horizontal top-down slice), 2=Z
	float m_SlicePosition = 0.5f;
	uint32_t m_TraceMaxSteps = 64u;
	float m_TraceHitEpsScale = 0.25f;
	float m_TraceStepScale = 0.9f;
	float m_TraceMinStepScale = 0.25f;
};
