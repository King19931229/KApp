#pragma once
#include "KBase/Publish/KAABBBox.h"
#include "glm/glm.hpp"
#include <cstdint>
#include <vector>

struct KClipmapIntBox
{
	glm::ivec3 min = glm::ivec3(0);
	glm::ivec3 max = glm::ivec3(0); // Half-open [min, max)

	KClipmapIntBox() = default;
	KClipmapIntBox(const glm::ivec3& inMin, const glm::ivec3& inMax)
		: min(inMin), max(inMax)
	{
	}

	bool IsEmpty() const
	{
		return min.x >= max.x || min.y >= max.y || min.z >= max.z;
	}

	glm::ivec3 Extent() const
	{
		return IsEmpty() ? glm::ivec3(0) : (max - min);
	}

	uint64_t VoxelCount() const
	{
		if (IsEmpty()) return 0;
		const glm::ivec3 ext = max - min;
		return static_cast<uint64_t>(ext.x) * static_cast<uint64_t>(ext.y) * static_cast<uint64_t>(ext.z);
	}

	bool Contains(const glm::ivec3& coord) const
	{
		return coord.x >= min.x && coord.x < max.x &&
			coord.y >= min.y && coord.y < max.y &&
			coord.z >= min.z && coord.z < max.z;
	}

	KClipmapIntBox Intersect(const KClipmapIntBox& other) const
	{
		return KClipmapIntBox(glm::max(min, other.min), glm::min(max, other.max));
	}
};

struct KClipmapLevelState
{
	uint32_t levelIndex = 0;
	uint32_t dimension = 0;
	float voxelSize = 0.0f;
	uint32_t minUpdateChange = 4;
	KClipmapIntBox logicalBounds;
	glm::ivec3 lastMovement = glm::ivec3(0);
	std::vector<KClipmapIntBox> dirtyRegions;
	bool fullRebuild = false;

	glm::vec3 GetWorldMin() const { return glm::vec3(logicalBounds.min) * voxelSize; }
	glm::vec3 GetWorldMax() const { return glm::vec3(logicalBounds.max) * voxelSize; }
	float GetWorldExtent() const { return static_cast<float>(dimension) * voxelSize; }
	bool HasDirtyRegions() const { return !dirtyRegions.empty(); }
};

class KClipmapGrid
{
public:
	static constexpr uint32_t MAX_LEVELS = 8;

	bool Init(uint32_t dimension, uint32_t levelCount, float baseVoxelSize, uint32_t minUpdateChange = 4);
	void UnInit();

	bool IsValid() const { return !m_Levels.empty(); }
	uint32_t GetDimension() const { return m_Dimension; }
	uint32_t GetLevelCount() const { return static_cast<uint32_t>(m_Levels.size()); }
	float GetBaseVoxelSize() const { return m_BaseVoxelSize; }

	const KClipmapLevelState& GetLevel(uint32_t level) const { return m_Levels[level]; }

	// Centers all levels on cameraPos and marks every level for a full rebuild.
	void Reset(const glm::vec3& cameraPos);

	// Scrolls each level in snapped minUpdateChange steps and populates disjoint newly entered dirtyRegions.
	void UpdateCamera(const glm::vec3& cameraPos);

	// Smooth camera-movement variant: caps total newly entered dirty voxels per frame across all levels
	// so diagonal motion or multi-level crossings never cause single-frame GPU spikes.
	void UpdateCameraBudgeted(const glm::vec3& cameraPos, uint64_t maxScrollVoxelsPerFrame = 65536u);

	// Clips an expanded world AABB into a half-open logical voxel box resident in the specified level.
	bool ClipWorldBoxToLevel(uint32_t level, const KAABBBox& worldBox, float expandWorldMargin, KClipmapIntBox& outBox) const;

	// Toroidal coordinate helpers matching GLSL PositiveMod / clipmap addressing.
	static glm::ivec3 PositiveMod(const glm::ivec3& logicalCoord, uint32_t dimension);
	glm::ivec3 WorldToLogical(uint32_t level, const glm::vec3& worldPos) const;
	glm::vec3 LogicalCenterToWorld(uint32_t level, const glm::ivec3& logicalCoord) const;
	glm::ivec3 LogicalToPhysical(uint32_t level, const glm::ivec3& logicalCoord) const;
	glm::ivec3 PhysicalToLogical(uint32_t level, const glm::ivec3& physicalCoord) const;

	bool ContainsLogical(uint32_t level, const glm::ivec3& logicalCoord) const;
	bool ContainsWorld(uint32_t level, const glm::vec3& worldPos, float marginVoxels = 0.0f) const;

private:
	uint32_t m_Dimension = 0;
	float m_BaseVoxelSize = 0.0f;
	uint32_t m_MinUpdateChange = 4;
	bool m_InitializedPosition = false;
	std::vector<KClipmapLevelState> m_Levels;

	static glm::ivec3 ComputeCenteredMin(const glm::vec3& cameraPos, float voxelSize, uint32_t dimension, uint32_t snapStep);
	static void BuildDisjointScrollSlices(const KClipmapIntBox& newBounds, const glm::ivec3& movement,
		uint32_t dimension, std::vector<KClipmapIntBox>& outRegions, bool& outFullRebuild);
};
