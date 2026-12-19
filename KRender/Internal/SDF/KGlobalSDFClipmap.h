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
#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

enum class KGlobalSDFBuildMode : uint32_t
{
	MeshSDF = 0,
	GBufferFlood = 1
};

enum class KSDFloodSeedMode : uint32_t
{
	UnsignedOccupancy = 0, // A0: single-cell 0.0 occupancy seed
	UnsignedPlane = 1,     // A1: single-cell exact Euclidean ||C - P|| / h (zero normal noise/bloat)
	Signed2Voxel = 2       // B:  normal-straddled 2-voxel (q0 + opposite face neighbor along N)
};

struct KSDFloodConfig
{
	uint32_t iterations = 1u;
	bool use26Neighbors = true;
	KSDFloodSeedMode seedMode = KSDFloodSeedMode::Signed2Voxel;
	bool signedPropagation = false;
	bool enableCoarseToFine = true;
	bool allowSkyEmpty = true;
	float depthToleranceVoxels = 0.15f;
	float depthToleranceBase = 0.10f;
};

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
		DV_SEED_SLICE = 6,
		DV_COUNT = 7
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

	// Pre-GBuffer update (active in MeshSDF mode).
	void Update(KRHICommandList& commandList, const KCamera* cameraOverride = nullptr);
	// Post-GBuffer / Post-HiZ update (active in GBufferFlood mode).
	void UpdatePostGBuffer(KRHICommandList& commandList, const KCamera* cameraOverride = nullptr);
	// Dispatches active debug visualization (runs after GBuffer is transitioned to SHADER_READ_ONLY).
	void UpdateDebug(KRHICommandList& commandList);
	bool DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList);

	void RequestFullRebuild();
	void InvalidateFloodHistory();
	bool SetBaseVoxelSize(float baseVoxelSize);
	void AdaptBaseVoxelSizeToScene();

	bool IsReady() const { return m_Initialized; }
	bool HasFloodResources() const { return m_FloodResourcesReady; }
	bool IsFloodSupported() const;
	const KClipmapGrid& GetGrid() const { return m_Grid; }
	float GetTruncationVoxels() const { return m_TruncationVoxels; }

	KGlobalSDFBuildMode GetBuildMode() const { return m_BuildMode; }
	bool SetBuildMode(KGlobalSDFBuildMode mode);
	KSDFloodConfig& GetFloodConfig() { return m_FloodConfig; }
	const glm::vec3& GetFloodCenter() const { return m_FloodCenter; }
	const KSDFloodConfig& GetFloodConfig() const { return m_FloodConfig; }
	uint32_t GetActiveSDFSlot() const { return m_ReadSDFIndex; }
	uint64_t GetSDFResourceRevision() const { return m_SDFResourceRevision; }

	IKFrameBufferPtr GetSDFVolume(uint32_t level) const;
	IKFrameBufferPtr GetSDFVolumeSlot(uint32_t slot, uint32_t level) const;
	std::vector<IKFrameBufferPtr> GetSDFVolumes() const;
	std::vector<IKFrameBufferPtr> GetSDFVolumesSlot(uint32_t slot) const;
	IKFrameBufferPtr GetSeedVolume(uint32_t level) const;
	IKSamplerPtr GetVolumeSampler() const { return m_VolumeSampler ? *m_VolumeSampler : nullptr; }
	IKUniformBufferPtr GetQueryUniformBuffer() const { return m_QueryUniformBuffer; }
	IKFrameBufferPtr GetTraceDebugTarget() const { return m_TraceDebugTarget ? m_TraceDebugTarget->GetFrameBuffer() : nullptr; }
	IKFrameBufferPtr GetSliceDebugTarget() const { return m_DebugTarget ? m_DebugTarget->GetFrameBuffer() : nullptr; }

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
	bool EnsureFloodResources();
	void ReleaseFloodResources();
	bool RecreateTraceDebugTarget(uint32_t width, uint32_t height);
	bool BindMeshSDFResources(KRHICommandList& commandList);
	void UpdateFlood(KRHICommandList& commandList, const KCamera* activeCamera);
	void UpdateQueryUniformBuffer(KRHICommandList& commandList);
	void DispatchSliceDebug(KRHICommandList& commandList);
	void DispatchSeedSliceDebug(KRHICommandList& commandList);
	void DispatchTraceDebug(KRHICommandList& commandList);

	IKRenderScene* m_Scene = nullptr;
	const KCamera* m_Camera = nullptr;
	KClipmapGrid m_Grid;
	float m_TruncationVoxels = 4.0f;
	uint32_t m_ViewportWidth = 1;
	uint32_t m_ViewportHeight = 1;

	std::vector<IKRenderTargetPtr> m_SDFVolumes;     // Slot 0 (A)
	std::vector<IKRenderTargetPtr> m_SDFPongVolumes; // Slot 1 (B, lazily allocated for GBufferFlood)
	std::vector<IKRenderTargetPtr> m_SeedVolumes;    // PF_R32_UINT persistent Seed volumes (lazily allocated)
	KSamplerRef m_VolumeSampler;
	IKUniformBufferPtr m_QueryUniformBuffer;
	IKUniformBufferPtr m_FloodGridUniformBuffer;

	IKStorageBufferPtr m_InstanceBuffer;
	size_t m_InstanceBufferCapacity = 0;
	IKStorageBufferPtr m_DirtyIndexBuffer;
	size_t m_DirtyIndexBufferCapacity = 0;

	IKComputePipelinePtr m_UpdatePipeline;
	IKComputePipelinePtr m_SeedValidatePipeline;
	IKComputePipelinePtr m_SeedInjectResetPipeline;
	IKComputePipelinePtr m_SeedInjectWritePipeline;
	IKComputePipelinePtr m_FloodPipeline[2];
	IKComputePipelinePtr m_SliceDebugPipeline[2];
	IKComputePipelinePtr m_SeedSliceDebugPipeline;
	IKComputePipelinePtr m_TraceDebugPipeline[2];

	IKRenderTargetPtr m_DebugTarget;
	KRTDebugDrawer m_DebugDrawer;
	IKRenderTargetPtr m_TraceDebugTarget;
	KRTDebugDrawer m_TraceDebugDrawer;
	IKFrameBufferPtr m_BoundGBuffer0;
	IKFrameBufferPtr m_BoundHiZMinBuffer;
	IKSamplerPtr m_BoundHiZSampler;

	EntityObserverFunc m_OnSceneChangedFunc;
	RenderComponentObserverFunc m_OnRenderComponentChangedFunc;
	std::unordered_map<IKEntity*, TrackedEntity> m_TrackedEntities;
	std::unordered_map<IKRenderComponent*, IKEntity*> m_ComponentToEntity;
	std::vector<KAABBBox> m_PendingEntityDirtyBoxes;
	std::vector<DirtyBoxRecord> m_LastFrameScrollDirtyBoxes;
	std::vector<KAABBBox> m_LastFrameEntityDirtyBoxes;
	uint64_t m_UpdateSequence = 0;
	bool m_LastFrameFullRebuild = false;

	KGlobalSDFBuildMode m_BuildMode = KGlobalSDFBuildMode::MeshSDF;
	glm::vec3 m_FloodCenter = glm::vec3(0.0f);
	KSDFloodConfig m_FloodConfig;
	KSDFloodSeedMode m_LastFloodSeedMode = KSDFloodSeedMode::Signed2Voxel;
	bool m_LastFloodSignedPropagation = false;
	uint32_t m_ReadSDFIndex = 0u;
	uint64_t m_SDFResourceRevision = 1u;
	std::array<KClipmapIntBox, MAX_LEVELS> m_PreviousLevelBounds{};
	std::array<bool, MAX_LEVELS> m_FloodHistoryValid{};
	bool m_FloodHistoryReady = false;
	bool m_FloodResourcesReady = false;
	bool m_FloodInitFailed = false;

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
