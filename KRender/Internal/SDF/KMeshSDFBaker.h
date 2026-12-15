#pragma once
#include "KMeshSDF.h"
#include <atomic>
#include <cstdint>

struct KMeshSDFBakeControl
{
	const std::atomic<bool>* cancel = nullptr;
	std::atomic<float>* progress = nullptr; // [0.0, 1.0]
	const char* debugName = nullptr;
	uint32_t maxThreads = 0; // 0 = all hardware threads
};

namespace KMeshSDFBaker
{
	// Extracts merged opaque triangle geometry from KMeshRawData into tightly packed positions + indices.
	bool ExtractOpaqueTriangles(
		const KMeshRawData& source,
		std::vector<glm::vec3>& outPositions,
		std::vector<uint32_t>& outIndices);

	// Bakes a truncated signed distance field from triangle soup using a parallel CPU BVH
	// (exact point-to-triangle distance + multi-ray backface voting + adaptive thin-surface zero-crossing).
	bool Bake(
		const std::vector<glm::vec3>& positions,
		const std::vector<uint32_t>& indices,
		const KMeshSDFBakeConfig& config,
		KMeshSDFData& outData,
		const KMeshSDFBakeControl* control = nullptr);

	// Extracts opaque geometry from KMeshRawData, computes sourceHash, and bakes the Mesh SDF.
	bool BakeFromRawData(
		const KMeshRawData& source,
		const KMeshSDFBakeConfig& config,
		KMeshSDFData& outData,
		const KMeshSDFBakeControl* control = nullptr);
}
