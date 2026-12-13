#pragma once
#include "KMeshSDF.h"

namespace KMeshSDFBaker
{
	// Extracts merged opaque triangle geometry from KMeshRawData into tightly packed positions + indices.
	bool ExtractOpaqueTriangles(
		const KMeshRawData& source,
		std::vector<glm::vec3>& outPositions,
		std::vector<uint32_t>& outIndices);

	// Bakes a truncated signed distance field from triangle soup using an internal CPU BVH
	// (exact point-to-triangle distance + multi-ray backface voting for robust inside/outside sign).
	bool Bake(
		const std::vector<glm::vec3>& positions,
		const std::vector<uint32_t>& indices,
		const KMeshSDFBakeConfig& config,
		KMeshSDFData& outData);

	// Extracts opaque geometry from KMeshRawData, computes sourceHash, and bakes the Mesh SDF.
	bool BakeFromRawData(
		const KMeshRawData& source,
		const KMeshSDFBakeConfig& config,
		KMeshSDFData& outData);
}
