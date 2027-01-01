#pragma once
#include "KBase/Interface/IKAssetLoader.h"
#include "glm/glm.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

constexpr uint32_t KMESH_SDF_BRICK_SIZE = 8u;
constexpr uint32_t KMESH_SDF_BRICK_UNIQUE = 7u; // Shared boundary texels across adjacent bricks (exact hardware trilinear).
constexpr uint32_t KMESH_SDF_BRICK_VOXELS = KMESH_SDF_BRICK_SIZE * KMESH_SDF_BRICK_SIZE * KMESH_SDF_BRICK_SIZE; // 512
constexpr uint32_t KMESH_SDF_INVALID_BRICK_OUTSIDE = 0xFFFFFFFFu;
constexpr uint32_t KMESH_SDF_INVALID_BRICK_INSIDE = 0xFFFFFFFEu;
constexpr uint32_t KMESH_SDF_BRICK_NO_SURFACE_BIT = 0x80000000u; // Active padding brick containing no triangles.

struct KMeshSDFBakeConfig
{
	uint32_t maxResolution = 48;
	uint32_t minResolution = 8;
	uint32_t paddingVoxels = 2;
	// <= 0 selects full local diagonal for compact props or narrow band (max(8*voxelSize, 96)) for large sparse meshes.
	float truncationVoxels = 0.0f;
	uint32_t signRayCount = 26;
	float interiorBackfaceThreshold = 0.5f;
	// Target world-unit voxel spacing for large scenes; sparse bricks automatically scale up if needed to fit maxSparseBricks.
	float targetVoxelSize = 8.0f;
	uint32_t maxSparseBricks = 24576;
	// Half-thickness shell bias (in voxels) applied ONLY to thin / single-sided sheets lacking solid interior,
	// producing watertight zero-crossings (even after L0 clipmap resampling) without bloating closed solid geometry.
	float thinSurfaceBiasVoxels = 0.58f;
};

struct KMeshSDFHeader
{
	static constexpr uint32_t MAGIC = 0x4644534Bu; // 'KSDF'
	static constexpr uint32_t VERSION = 3u;

	uint32_t magic = MAGIC;
	uint32_t version = VERSION;
	uint64_t sourceHash = 0;
	uint64_t payloadHash = 0;
	uint32_t brickGridDim[3] = { 0, 0, 0 };
	uint32_t flags = 0;
	float localMin[3] = { 0.0f, 0.0f, 0.0f };
	float localMax[3] = { 0.0f, 0.0f, 0.0f };
	float voxelSize = 0.0f;
	float maxDistance = 0.0f;
	uint32_t brickCount = 0;
	uint32_t reserved = 0;
};
static_assert(sizeof(KMeshSDFHeader) == 80, "KMeshSDFHeader layout mismatch");

enum KMeshSDFFlags : uint32_t
{
	KMESH_SDF_FLAG_NONE = 0,
	KMESH_SDF_FLAG_HAS_INTERIOR = 1u << 0,
	KMESH_SDF_FLAG_SPARSE_BRICKS = 1u << 1,
};

struct KMeshSDFData
{
	// Logical voxel dimensions = brickGridDim * KMESH_SDF_BRICK_UNIQUE + 1
	glm::uvec3 dimensions = glm::uvec3(0);
	glm::uvec3 brickGridDim = glm::uvec3(0);
	glm::vec3 localMin = glm::vec3(0.0f);
	glm::vec3 localMax = glm::vec3(0.0f);
	float voxelSize = 0.0f;
	float maxDistance = 0.0f;
	uint32_t flags = KMESH_SDF_FLAG_NONE;
	uint64_t sourceHash = 0;

	// 3D indirection table (brickGridDim.x * brickGridDim.y * brickGridDim.z).
	// Entry is local brick index [0..brickCount-1], KMESH_SDF_INVALID_BRICK_OUTSIDE, or KMESH_SDF_INVALID_BRICK_INSIDE.
	std::vector<uint32_t> indirection;
	// Compact FP16 payload: brickCount * 512 uint16_t texels (each brick is 8x8x8 shared-corner texels).
	std::vector<uint16_t> brickDataFP16;

	uint32_t GetBrickCount() const { return static_cast<uint32_t>(brickDataFP16.size() / KMESH_SDF_BRICK_VOXELS); }
	size_t GetIndirectionCount() const { return static_cast<size_t>(brickGridDim.x) * brickGridDim.y * brickGridDim.z; }
	bool IsValid() const;
	size_t GetVoxelCount() const { return brickDataFP16.size(); }
	float SampleLocal(const glm::vec3& localPos) const;
	glm::vec3 EstimateLocalNormal(const glm::vec3& localPos) const;
	void Clear();

	static uint16_t FloatToHalf(float value);
	static float HalfToFloat(uint16_t bits);
};

// Thread-safe holder shared between KMesh and background async SDF baker jobs.
struct KMeshSDFSlot
{
	mutable std::mutex mutex;
	std::shared_ptr<KMeshSDFData> data;
	std::atomic<bool> cancelled{ false };

	std::shared_ptr<KMeshSDFData> Load() const
	{
		std::lock_guard<std::mutex> lock(mutex);
		return data;
	}

	void Store(std::shared_ptr<KMeshSDFData> newData)
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (!cancelled.load(std::memory_order_acquire))
		{
			data = std::move(newData);
		}
	}

	void CancelAndClear()
	{
		cancelled.store(true, std::memory_order_release);
		std::lock_guard<std::mutex> lock(mutex);
		data.reset();
	}
};

namespace KMeshSDFCache
{
	std::string GetSidecarPath(const std::string& meshPath);

	uint64_t ComputeGeometryFingerprint(
		const std::vector<glm::vec3>& positions,
		const std::vector<uint32_t>& indices,
		const KMeshSDFBakeConfig& config);

	uint64_t ComputeSourceFingerprint(
		const KMeshRawData& source,
		const KMeshSDFBakeConfig& config);

	uint64_t ComputePayloadFingerprint(const KMeshSDFData& data);

	bool SaveToFile(const std::string& cachePath, const KMeshSDFData& data);

	// Loads and strictly validates magic/version, byte size, sourceHash, and payloadHash.
	bool LoadFromFile(const std::string& cachePath, uint64_t expectedSourceHash, KMeshSDFData& outData);

	// Searches { FSD_RESOURCE, FSD_BACKUP } via KFileSystem::Manager for meshPath + ".ksdf".
	bool LoadFromResourcePath(const std::string& meshPath, uint64_t expectedSourceHash, KMeshSDFData& outData);
}
