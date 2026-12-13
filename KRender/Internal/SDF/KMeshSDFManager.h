#pragma once
#include "Interface/IKBuffer.h"
#include "Interface/IKComputePipeline.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKSampler.h"
#include "Internal/Render/KRHICommandList.h"
#include "Internal/SDF/KMeshSDF.h"
#include <cstdint>
#include <memory>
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

	bool Init();
	void UnInit();
	bool IsReady() const { return m_Initialized; }

	// Registers CPU sparse-brick KMeshSDFData into the global 3D Brick Atlas and returns its MeshSDFDesc index (slot 0 = dummy).
	uint32_t RegisterOrGet(const std::shared_ptr<KMeshSDFData>& sdfData);

	// Executes pending brick batch uploads into GlobalBrickAtlas and updates Desc / Indirection SSBOs.
	void FlushPendingUploads(KRHICommandList& commandList);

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
		uint32_t submitFrame = 0;
		IKStorageBufferPtr buffer;
	};

	bool CreateDummyEntry();
	bool EnsureDescBufferCapacity(size_t count);
	bool EnsureIndirectionBufferCapacity(size_t count);

	bool m_Initialized = false;
	uint64_t m_ResourceRevision = 0;
	uint64_t m_TotalGPUMemoryBytes = 0;
	uint32_t m_NextAtlasSlot = 0;
	bool m_DescBufferDirty = false;
	bool m_IndirectionBufferDirty = false;

	IKRenderTargetPtr m_BrickAtlas;
	KSamplerRef m_AtlasSampler;
	IKComputePipelinePtr m_UploadPipeline;

	IKStorageBufferPtr m_DescBuffer;
	size_t m_DescBufferCapacity = 0;
	IKStorageBufferPtr m_IndirectionBuffer;
	size_t m_IndirectionBufferCapacity = 0;

	std::vector<Entry> m_Entries;
	std::vector<uint32_t> m_IndirectionCPU;
	std::unordered_map<const KMeshSDFData*, uint32_t> m_DataToIndex;

	std::vector<PendingBrickUpload> m_PendingUploads;
	std::vector<RetiredBuffer> m_InFlightRetired;
};
