#pragma once
#include "Internal/Asset/KSubMesh.h"
#include "KBase/Interface/Entity/IKEntity.h"
#include <unordered_map>

class KCamera;
class KMaterialSubMesh;

struct KMeshLODSelectionStats
{
	std::array<uint64_t, KSubMesh::LOD_COUNT> subMeshes{};
	std::array<uint64_t, KSubMesh::LOD_COUNT> triangles{};
};

class KMeshLODView
{
public:
	static constexpr float LOD_THRESHOLD_0 = 0.25f;
	static constexpr float LOD_THRESHOLD_1 = 0.08f;
	static constexpr float LOD_HYSTERESIS = 0.10f;
private:
	struct SubMeshLODCache
	{
		glm::vec3 center = glm::vec3(0.0f);
		glm::vec3 halfExt = glm::vec3(0.0f);
		std::array<uint32_t, KSubMesh::LOD_COUNT> lodTriangles{};
		std::array<uint8_t, KSubMesh::LOD_COUNT> resolvedLOD{};
		bool hasBound = false;
		bool opaqueWithLOD = false;
	};

	struct EntitySelection
	{
		std::weak_ptr<KMaterialSubMesh> binding;
		std::vector<SubMeshLODCache> cache;
		std::vector<uint8_t> history;
		std::vector<uint8_t> levels;
		KMeshLODSelectionStats entityStats;
		glm::mat4 lastModelView = glm::mat4(0.0f);
		float lastProjY = 0.0f;
		float lastNear = 0.0f;
		uint64_t lastVisibleFrame = 0;
		bool lastIsOrtho = false;
		bool cacheValid = false;
	};

	std::unordered_map<IKEntity::IDType, EntitySelection> m_Entities;
	KMeshLODSelectionStats m_Stats;
	uint64_t m_Frame = 0;
	uint64_t m_MaterialRevision = UINT64_MAX;
	int m_ForcedLevel = -1;
public:
	void Update(const std::vector<IKEntity*>& entities, const KCamera& camera, int forcedLevel);
	const std::vector<uint8_t>* GetLevels(IKEntity::IDType entity) const;
	const KMeshLODSelectionStats& GetStats() const { return m_Stats; }
};
