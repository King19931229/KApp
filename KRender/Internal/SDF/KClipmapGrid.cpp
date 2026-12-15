#include "KClipmapGrid.h"
#include "KBase/Publish/KMath.h"
#include <algorithm>
#include <cmath>

namespace
{
	int32_t PositiveModScalar(int32_t value, uint32_t dim)
	{
		if (value >= 0)
		{
			return static_cast<int32_t>(static_cast<uint32_t>(value) % dim);
		}
		// ~uint32_t(value) == -(value) - 1 even at INT32_MIN, avoiding signed overflow.
		const uint32_t rem = (~static_cast<uint32_t>(value)) % dim;
		return static_cast<int32_t>((dim - 1u) - rem);
	}

	int32_t FloorDivInt(int32_t value, int32_t divisor)
	{
		int32_t q = value / divisor;
		int32_t r = value % divisor;
		if (r != 0 && ((r < 0) != (divisor < 0)))
		{
			--q;
		}
		return q;
	}
}

bool KClipmapGrid::Init(uint32_t dimension, uint32_t levelCount, float baseVoxelSize, uint32_t minUpdateChange)
{
	UnInit();

	if (dimension < 8 || !KMath::IsPowerOf2(dimension))
	{
		return false;
	}
	if (levelCount == 0 || levelCount > MAX_LEVELS)
	{
		return false;
	}
	if (!std::isfinite(baseVoxelSize) || baseVoxelSize <= 0.0f)
	{
		return false;
	}

	m_Dimension = dimension;
	m_BaseVoxelSize = baseVoxelSize;
	m_MinUpdateChange = std::max(1u, std::min(minUpdateChange, dimension));
	m_InitializedPosition = false;

	m_Levels.resize(levelCount);
	const int32_t halfDim = static_cast<int32_t>(dimension / 2u);
	for (uint32_t i = 0; i < levelCount; ++i)
	{
		KClipmapLevelState& level = m_Levels[i];
		level.levelIndex = i;
		level.dimension = dimension;
		level.voxelSize = baseVoxelSize * static_cast<float>(1u << i);
		level.minUpdateChange = m_MinUpdateChange;
		level.logicalBounds = KClipmapIntBox(glm::ivec3(-halfDim), glm::ivec3(halfDim));
		level.lastMovement = glm::ivec3(0);
		level.dirtyRegions.clear();
		level.fullRebuild = true;
	}
	return true;
}

void KClipmapGrid::UnInit()
{
	m_Levels.clear();
	m_Dimension = 0;
	m_BaseVoxelSize = 0.0f;
	m_MinUpdateChange = 4;
	m_InitializedPosition = false;
}

glm::ivec3 KClipmapGrid::ComputeCenteredMin(const glm::vec3& cameraPos, float voxelSize, uint32_t dimension, uint32_t snapStep)
{
	const int32_t halfDim = static_cast<int32_t>(dimension / 2u);
	const glm::ivec3 camCell(
		static_cast<int32_t>(std::floor(cameraPos.x / voxelSize)),
		static_cast<int32_t>(std::floor(cameraPos.y / voxelSize)),
		static_cast<int32_t>(std::floor(cameraPos.z / voxelSize)));
	const glm::ivec3 rawMin = camCell - glm::ivec3(halfDim);
	const int32_t step = static_cast<int32_t>(std::max(1u, snapStep));
	return glm::ivec3(
		FloorDivInt(rawMin.x, step) * step,
		FloorDivInt(rawMin.y, step) * step,
		FloorDivInt(rawMin.z, step) * step);
}

void KClipmapGrid::BuildDisjointScrollSlices(
	const KClipmapIntBox& newBounds,
	const glm::ivec3& movement,
	uint32_t dimension,
	std::vector<KClipmapIntBox>& outRegions,
	bool& outFullRebuild)
{
	outRegions.clear();
	outFullRebuild = false;

	if (movement.x == 0 && movement.y == 0 && movement.z == 0)
	{
		return;
	}

	const int32_t dim = static_cast<int32_t>(dimension);
	if (std::abs(movement.x) >= dim || std::abs(movement.y) >= dim || std::abs(movement.z) >= dim)
	{
		outFullRebuild = true;
		outRegions.push_back(newBounds);
		return;
	}

	int32_t remMinX = newBounds.min.x;
	int32_t remMaxX = newBounds.max.x;
	int32_t remMinY = newBounds.min.y;
	int32_t remMaxY = newBounds.max.y;

	if (movement.x > 0)
	{
		const int32_t splitX = newBounds.max.x - movement.x;
		outRegions.emplace_back(
			glm::ivec3(splitX, newBounds.min.y, newBounds.min.z),
			glm::ivec3(newBounds.max.x, newBounds.max.y, newBounds.max.z));
		remMaxX = splitX;
	}
	else if (movement.x < 0)
	{
		const int32_t splitX = newBounds.min.x - movement.x;
		outRegions.emplace_back(
			glm::ivec3(newBounds.min.x, newBounds.min.y, newBounds.min.z),
			glm::ivec3(splitX, newBounds.max.y, newBounds.max.z));
		remMinX = splitX;
	}

	if (movement.y > 0)
	{
		const int32_t splitY = newBounds.max.y - movement.y;
		outRegions.emplace_back(
			glm::ivec3(remMinX, splitY, newBounds.min.z),
			glm::ivec3(remMaxX, newBounds.max.y, newBounds.max.z));
		remMaxY = splitY;
	}
	else if (movement.y < 0)
	{
		const int32_t splitY = newBounds.min.y - movement.y;
		outRegions.emplace_back(
			glm::ivec3(remMinX, newBounds.min.y, newBounds.min.z),
			glm::ivec3(remMaxX, splitY, newBounds.max.z));
		remMinY = splitY;
	}

	if (movement.z > 0)
	{
		const int32_t splitZ = newBounds.max.z - movement.z;
		outRegions.emplace_back(
			glm::ivec3(remMinX, remMinY, splitZ),
			glm::ivec3(remMaxX, remMaxY, newBounds.max.z));
	}
	else if (movement.z < 0)
	{
		const int32_t splitZ = newBounds.min.z - movement.z;
		outRegions.emplace_back(
			glm::ivec3(remMinX, remMinY, newBounds.min.z),
			glm::ivec3(remMaxX, remMaxY, splitZ));
	}
}

void KClipmapGrid::Reset(const glm::vec3& cameraPos)
{
	const glm::ivec3 dimVec(static_cast<int32_t>(m_Dimension));
	for (KClipmapLevelState& level : m_Levels)
	{
		const glm::ivec3 newMin = ComputeCenteredMin(cameraPos, level.voxelSize, level.dimension, level.minUpdateChange);
		level.logicalBounds = KClipmapIntBox(newMin, newMin + dimVec);
		level.lastMovement = glm::ivec3(0);
		level.dirtyRegions.clear();
		level.dirtyRegions.push_back(level.logicalBounds);
		level.fullRebuild = true;
	}
	m_InitializedPosition = true;
}

void KClipmapGrid::UpdateCamera(const glm::vec3& cameraPos)
{
	if (m_Levels.empty())
	{
		return;
	}
	if (!m_InitializedPosition)
	{
		Reset(cameraPos);
		return;
	}

	const glm::ivec3 dimVec(static_cast<int32_t>(m_Dimension));
	for (KClipmapLevelState& level : m_Levels)
	{
		const glm::vec3 worldCenter = (level.GetWorldMin() + level.GetWorldMax()) * 0.5f;
		const float stepWorld = static_cast<float>(level.minUpdateChange) * level.voxelSize;
		const glm::vec3 deltaSteps = (cameraPos - worldCenter) / stepWorld;
		const glm::ivec3 movement(
			static_cast<int32_t>(std::trunc(deltaSteps.x)) * static_cast<int32_t>(level.minUpdateChange),
			static_cast<int32_t>(std::trunc(deltaSteps.y)) * static_cast<int32_t>(level.minUpdateChange),
			static_cast<int32_t>(std::trunc(deltaSteps.z)) * static_cast<int32_t>(level.minUpdateChange));

		level.lastMovement = movement;
		const glm::ivec3 newMin = level.logicalBounds.min + movement;
		level.logicalBounds = KClipmapIntBox(newMin, newMin + dimVec);
		BuildDisjointScrollSlices(level.logicalBounds, movement, level.dimension, level.dirtyRegions, level.fullRebuild);
	}
}

void KClipmapGrid::UpdateCameraBudgeted(const glm::vec3& cameraPos, uint64_t maxScrollVoxelsPerFrame)
{
	if (m_Levels.empty())
	{
		return;
	}
	if (!m_InitializedPosition)
	{
		Reset(cameraPos);
		return;
	}
	if (maxScrollVoxelsPerFrame == 0u)
	{
		UpdateCamera(cameraPos);
		return;
	}

	const glm::ivec3 dimVec(static_cast<int32_t>(m_Dimension));
	const int32_t dim = static_cast<int32_t>(m_Dimension);
	uint64_t usedVoxels = 0u;
	bool didAnyLevel = false;

	// Check whether the outermost clipmap level needs a full teleport: if so, snap all levels atomically
	// so outerLevel coverage (SDF_TraceRay clip AABB) and nested containment (L0 c L1 c ... c Lmax) never break.
	if (!m_Levels.empty())
	{
		const KClipmapLevelState& outer = m_Levels.back();
		const glm::vec3 outerCenter = (outer.GetWorldMin() + outer.GetWorldMax()) * 0.5f;
		const float outerStepWorld = static_cast<float>(outer.minUpdateChange) * outer.voxelSize;
		const glm::vec3 outerDelta = (cameraPos - outerCenter) / outerStepWorld;
		const glm::ivec3 outerDesired(
			static_cast<int32_t>(std::trunc(outerDelta.x)) * static_cast<int32_t>(outer.minUpdateChange),
			static_cast<int32_t>(std::trunc(outerDelta.y)) * static_cast<int32_t>(outer.minUpdateChange),
			static_cast<int32_t>(std::trunc(outerDelta.z)) * static_cast<int32_t>(outer.minUpdateChange));
		if (std::abs(outerDesired.x) >= dim || std::abs(outerDesired.y) >= dim || std::abs(outerDesired.z) >= dim)
		{
			Reset(cameraPos);
			return;
		}
	}

	// Iterate coarsest-to-finest so coarser levels (which step 2x-8x less frequently) are never starved by L0
	// and nested level containment is preserved during sustained high-speed movement.
	for (size_t idx = m_Levels.size(); idx-- > 0;)
	{
		KClipmapLevelState& level = m_Levels[idx];
		level.lastMovement = glm::ivec3(0);
		level.dirtyRegions.clear();
		level.fullRebuild = false;

		const glm::vec3 worldCenter = (level.GetWorldMin() + level.GetWorldMax()) * 0.5f;
		const float stepWorld = static_cast<float>(level.minUpdateChange) * level.voxelSize;
		const glm::vec3 deltaSteps = (cameraPos - worldCenter) / stepWorld;
		const glm::ivec3 desired(
			static_cast<int32_t>(std::trunc(deltaSteps.x)) * static_cast<int32_t>(level.minUpdateChange),
			static_cast<int32_t>(std::trunc(deltaSteps.y)) * static_cast<int32_t>(level.minUpdateChange),
			static_cast<int32_t>(std::trunc(deltaSteps.z)) * static_cast<int32_t>(level.minUpdateChange));

		if (desired.x == 0 && desired.y == 0 && desired.z == 0)
		{
			continue;
		}

		if (didAnyLevel && usedVoxels >= maxScrollVoxelsPerFrame)
		{
			continue;
		}

		glm::ivec3 stepMove = desired;
		const bool isTeleport = (std::abs(desired.x) >= dim || std::abs(desired.y) >= dim || std::abs(desired.z) >= dim);
		if (isTeleport)
		{
			if (didAnyLevel)
			{
				continue;
			}
		}
		else
		{
			const uint64_t estVoxels =
				(static_cast<uint64_t>(std::abs(desired.x)) +
				 static_cast<uint64_t>(std::abs(desired.y)) +
				 static_cast<uint64_t>(std::abs(desired.z))) *
				static_cast<uint64_t>(m_Dimension) * static_cast<uint64_t>(m_Dimension);
			if (usedVoxels + estVoxels > maxScrollVoxelsPerFrame)
			{
				if (didAnyLevel)
				{
					continue;
				}
				const int32_t ax = std::abs(desired.x);
				const int32_t ay = std::abs(desired.y);
				const int32_t az = std::abs(desired.z);
				const int32_t step = static_cast<int32_t>(level.minUpdateChange);
				stepMove = glm::ivec3(0);
				if (ax >= ay && ax >= az)
				{
					stepMove.x = (desired.x > 0) ? std::min(desired.x, step) : std::max(desired.x, -step);
				}
				else if (ay >= az)
				{
					stepMove.y = (desired.y > 0) ? std::min(desired.y, step) : std::max(desired.y, -step);
				}
				else
				{
					stepMove.z = (desired.z > 0) ? std::min(desired.z, step) : std::max(desired.z, -step);
				}
			}
		}

		level.lastMovement = stepMove;
		const glm::ivec3 newMin = level.logicalBounds.min + stepMove;
		level.logicalBounds = KClipmapIntBox(newMin, newMin + dimVec);
		BuildDisjointScrollSlices(level.logicalBounds, stepMove, level.dimension, level.dirtyRegions, level.fullRebuild);

		for (const KClipmapIntBox& box : level.dirtyRegions)
		{
			usedVoxels += box.VoxelCount();
		}
		didAnyLevel = true;
	}
}

bool KClipmapGrid::ClipWorldBoxToLevel(uint32_t levelIndex, const KAABBBox& worldBox, float expandWorldMargin, KClipmapIntBox& outBox) const
{
	outBox = KClipmapIntBox();
	if (levelIndex >= m_Levels.size() || !worldBox.IsDefault())
	{
		return false;
	}

	const KClipmapLevelState& level = m_Levels[levelIndex];
	const float margin = std::max(0.0f, expandWorldMargin);
	const glm::vec3 wMin = worldBox.GetMin() - glm::vec3(margin);
	const glm::vec3 wMax = worldBox.GetMax() + glm::vec3(margin);

	const glm::ivec3 cellMin(
		static_cast<int32_t>(std::floor(wMin.x / level.voxelSize)),
		static_cast<int32_t>(std::floor(wMin.y / level.voxelSize)),
		static_cast<int32_t>(std::floor(wMin.z / level.voxelSize)));
	const glm::ivec3 cellMax(
		static_cast<int32_t>(std::ceil(wMax.x / level.voxelSize)),
		static_cast<int32_t>(std::ceil(wMax.y / level.voxelSize)),
		static_cast<int32_t>(std::ceil(wMax.z / level.voxelSize)));

	outBox = KClipmapIntBox(cellMin, cellMax).Intersect(level.logicalBounds);
	return !outBox.IsEmpty();
}

glm::ivec3 KClipmapGrid::PositiveMod(const glm::ivec3& logicalCoord, uint32_t dimension)
{
	return glm::ivec3(
		PositiveModScalar(logicalCoord.x, dimension),
		PositiveModScalar(logicalCoord.y, dimension),
		PositiveModScalar(logicalCoord.z, dimension));
}

glm::ivec3 KClipmapGrid::WorldToLogical(uint32_t levelIndex, const glm::vec3& worldPos) const
{
	const float vs = m_Levels[levelIndex].voxelSize;
	return glm::ivec3(
		static_cast<int32_t>(std::floor(worldPos.x / vs)),
		static_cast<int32_t>(std::floor(worldPos.y / vs)),
		static_cast<int32_t>(std::floor(worldPos.z / vs)));
}

glm::vec3 KClipmapGrid::LogicalCenterToWorld(uint32_t levelIndex, const glm::ivec3& logicalCoord) const
{
	return (glm::vec3(logicalCoord) + glm::vec3(0.5f)) * m_Levels[levelIndex].voxelSize;
}

glm::ivec3 KClipmapGrid::LogicalToPhysical(uint32_t levelIndex, const glm::ivec3& logicalCoord) const
{
	return PositiveMod(logicalCoord, m_Levels[levelIndex].dimension);
}

glm::ivec3 KClipmapGrid::PhysicalToLogical(uint32_t levelIndex, const glm::ivec3& physicalCoord) const
{
	const KClipmapLevelState& level = m_Levels[levelIndex];
	return level.logicalBounds.min + PositiveMod(physicalCoord - level.logicalBounds.min, level.dimension);
}

bool KClipmapGrid::ContainsLogical(uint32_t levelIndex, const glm::ivec3& logicalCoord) const
{
	return levelIndex < m_Levels.size() && m_Levels[levelIndex].logicalBounds.Contains(logicalCoord);
}

bool KClipmapGrid::ContainsWorld(uint32_t levelIndex, const glm::vec3& worldPos, float marginVoxels) const
{
	if (levelIndex >= m_Levels.size())
	{
		return false;
	}
	const KClipmapLevelState& level = m_Levels[levelIndex];
	const float margin = std::max(0.0f, marginVoxels) * level.voxelSize;
	const glm::vec3 wMin = level.GetWorldMin() + glm::vec3(margin);
	const glm::vec3 wMax = level.GetWorldMax() - glm::vec3(margin);
	return worldPos.x >= wMin.x && worldPos.x < wMax.x &&
		worldPos.y >= wMin.y && worldPos.y < wMax.y &&
		worldPos.z >= wMin.z && worldPos.z < wMax.z;
}
