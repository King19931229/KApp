#pragma once
#include "Interface/IKBuffer.h"
#include "Interface/IKComputePipeline.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKSampler.h"
#include "Internal/Render/KRHICommandList.h"
#include "Internal/SDF/KMeshSDF.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

struct KMeshSDFDescGPU
{
	glm::vec4 localMinAndVoxelSize = glm::vec4(0.0f);
	glm::vec4 localMaxAndMaxDist = glm::vec4(0.0f);
	glm::uvec4 brickGridDimAndIndirOff = glm::uvec4(0u);
	glm::uvec4 flagsAndBrickCount = glm::uvec4(0u);
};
static_assert(sizeof(KMeshSDFDescGPU) == 64, "KMeshSDFDescGPU must match GLSL MeshSDFDesc");

class KMeshSDFManager
{
public:
	static constexpr uint32_t INVALID_INDEX = UINT32_MAX;
	static constexpr uint32_t ATLAS_BRICKS_X = 32u;
	static constexpr uint32_t ATLAS_BRICKS_Y = 32u;
	static constexpr uint32_t ATLAS_BRICKS_Z = 32u;
	static constexpr uint32_t ATLAS_TEXELS_X = ATLAS_BRICKS_X * KMESH_SDF_BRICK_SIZE; // 256
	static constexpr uint32_t ATLAS_TEXELS_Y = ATLAS_BRICKS_Y * KMESH_SDF_BRICK_SIZE; // 256
	static constexpr uint32_t ATLAS_TEXELS_Z = ATLAS_BRICKS_Z * KMESH_SDF_BRICK_SIZE; // 256
	static constexpr uint32_t ATLAS_MAX_BRICKS = ATLAS_BRICKS_X * ATLAS_BRICKS_Y * ATLAS_BRICKS_Z; // 32768

	~KMeshSDFManager();

	bool Init();
	void UnInit();
	bool IsReady() const { return m_Initialized; }

	// Enqueues a multi-threaded background Mesh SDF bake so large scenes load immediately without stalling.
	void EnqueueAsyncBake(
		std::shared_ptr<KMeshSDFSlot> slot,
		std::vector<glm::vec3> positions,
		std::vector<uint32_t> indices,
		uint64_t sourceHash,
		const KMeshSDFBakeConfig& config,
		std::string cacheSavePath,
		std::string debugName);
	void CancelAndJoinAsyncBakes();

	uint32_t GetPendingBakeCount() const;
	std::string GetActiveBakeName() const;
	float GetActiveBakeProgress() const { return m_ActiveBakeProgress.load(std::memory_order_relaxed); }

	// Registers CPU sparse-brick KMeshSDFData into the global 3D Brick Atlas and returns its MeshSDFDesc index (slot 0 = dummy).
	uint32_t RegisterOrGet(const std::shared_ptr<KMeshSDFData>& sdfData);

	bool HasAtlasPressure() const { return m_MissingBricks != 0; }
	// On success all consumers must refresh their descriptor indices before dispatch.
	bool ReclaimUnused(const std::vector<bool>& referenced, KRHICommandList& commandList);

	// Executes pending brick batch uploads into GlobalBrickAtlas and updates Desc / Indirection SSBOs.
	void FlushPendingUploads(KRHICommandList& commandList);
	void DestroyReadyRetiredResources(uint64_t completedFrame);

	uint64_t GetResourceRevision() const { return m_ResourceRevision; }
	IKFrameBufferPtr GetAtlasImage() const { return m_BrickAtlas ? m_BrickAtlas->GetFrameBuffer() : nullptr; }
	IKSamplerPtr GetAtlasSampler() const { return m_AtlasSampler ? *m_AtlasSampler : nullptr; }
	IKStorageBufferPtr GetDescBuffer() const { return m_DescBuffer; }
	IKStorageBufferPtr GetIndirectionBuffer() const { return m_IndirectionBuffer; }
	uint32_t GetMeshDescCount() const { return static_cast<uint32_t>(m_Entries.size()); }

	uint32_t GetResidentCount() const { return m_Entries.size() > 1 ? static_cast<uint32_t>(m_Entries.size() - 1) : 0u; }
	uint32_t GetAllocatedBrickCount() const { return m_NextAtlasSlot > 1u ? (m_NextAtlasSlot - 1u) : 0u; }
	uint32_t GetAtlasCapacityBricks() const { return ATLAS_MAX_BRICKS - 1u; }
	uint64_t GetTotalGPUMemoryBytes() const { return m_TotalGPUMemoryBytes; }

private:
	struct Entry
	{
		std::weak_ptr<KMeshSDFData> owner;
		KMeshSDFDescGPU desc;
		uint32_t firstAtlasSlot = 0;
		uint32_t brickCount = 0;
	};

	struct PendingBrickUpload
	{
		uint32_t firstAtlasSlot = 0;
		uint32_t brickCount = 0;
		IKStorageBufferPtr stagingBuffer;
	};

	struct RetiredBuffer
	{
		uint64_t submitFrame = 0;
		IKStorageBufferPtr buffer;
	};

	bool CreateDummyEntry();
	bool EnsureDescBufferCapacity(size_t count);
	bool EnsureIndirectionBufferCapacity(size_t count);

	bool m_Initialized = false;
	uint64_t m_ResourceRevision = 0;
	uint64_t m_TotalGPUMemoryBytes = 0;
	uint32_t m_NextAtlasSlot = 0;
	uint32_t m_MissingBricks = 0;
	bool m_WarnedFull = false;
	bool m_DescBufferDirty = false;
	bool m_IndirectionBufferDirty = false;

	IKRenderTargetPtr m_BrickAtlas;
	KSamplerRef m_AtlasSampler;
	IKComputePipelinePtr m_UploadPipeline;

	IKStorageBufferPtr m_DescBuffer;
	size_t m_DescBufferCapacity = 0;
	size_t m_UploadedDescCount = 0;
	IKStorageBufferPtr m_IndirectionBuffer;
	size_t m_IndirectionBufferCapacity = 0;
	size_t m_UploadedIndirCount = 0;

	std::vector<Entry> m_Entries;
	std::vector<uint32_t> m_IndirectionCPU;
	std::unordered_map<const KMeshSDFData*, uint32_t> m_DataToIndex;

	std::vector<PendingBrickUpload> m_PendingUploads;
	std::vector<RetiredBuffer> m_RetiredBuffers;

	struct AsyncBakeJob
	{
		std::shared_ptr<KMeshSDFSlot> slot;
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		uint64_t sourceHash = 0;
		KMeshSDFBakeConfig config;
		std::string cacheSavePath;
		std::string debugName;
	};

	void AsyncBakeWorkerLoop();

	mutable std::mutex m_AsyncMutex;
	std::condition_variable m_AsyncCV;
	std::deque<AsyncBakeJob> m_AsyncQueue;
	std::thread m_AsyncWorker;
	bool m_AcceptingAsyncBakes = false;
	bool m_StopAsyncWorker = false;
	bool m_ActiveBakeRunning = false;
	std::shared_ptr<KMeshSDFSlot> m_ActiveSlot;
	std::string m_ActiveBakeName;
	std::atomic<float> m_ActiveBakeProgress{ 0.0f };
};
