#include "KMeshLODView.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/ECS/Component/KRenderComponent.h"
#include "Internal/ECS/Component/KTransformComponent.h"
#include "Publish/KCamera.h"
#include <cmath>

static float ProjectedHeightFast(const glm::vec3& center, const glm::vec3& halfExt, bool hasBound,
	const glm::mat4& modelView, float absM01, float absM11, float absM21,
	float absM02, float absM12, float absM22, float projScaleY, float nearPlane, bool isOrtho)
{
	const float infinity = std::numeric_limits<float>::infinity();
	if (!hasBound)
	{
		return infinity;
	}
	const float vy = modelView[0][1] * center.x + modelView[1][1] * center.y + modelView[2][1] * center.z + modelView[3][1];
	const float vz = modelView[0][2] * center.x + modelView[1][2] * center.y + modelView[2][2] * center.z + modelView[3][2];
	const float viewHalfY = absM01 * halfExt.x + absM11 * halfExt.y + absM21 * halfExt.z;
	const float viewHalfZ = absM02 * halfExt.x + absM12 * halfExt.y + absM22 * halfExt.z;

	if (isOrtho)
	{
		const float height = projScaleY * viewHalfY;
		return std::isfinite(height) ? height : infinity;
	}

	const float closestZ = vz + viewHalfZ;
	if (closestZ >= -nearPlane)
	{
		return infinity;
	}
	const float minDepth = -closestZ;
	const float maxDepth = -(vz - viewHalfZ);
	const float yTop = vy + viewHalfY;
	const float yBot = vy - viewHalfY;
	const float ndcTop = projScaleY * (yTop / ((yTop >= 0.0f) ? minDepth : maxDepth));
	const float ndcBot = projScaleY * (yBot / ((yBot <= 0.0f) ? minDepth : maxDepth));
	const float height = std::abs(ndcTop - ndcBot) * 0.5f;
	return std::isfinite(height) ? height : infinity;
}

static uint8_t SelectLOD(float height, uint8_t previous)
{
	constexpr float thresholds[] = { KMeshLODView::LOD_THRESHOLD_0, KMeshLODView::LOD_THRESHOLD_1 };
	constexpr float hysteresis = KMeshLODView::LOD_HYSTERESIS;
	if (previous >= KSubMesh::LOD_COUNT)
	{
		return height >= thresholds[0] ? 0 : height >= thresholds[1] ? 1 : 2;
	}
	while (previous > 0 && height >= thresholds[previous - 1] * (1.0f + hysteresis))
	{
		--previous;
	}
	while (previous + 1u < KSubMesh::LOD_COUNT && height < thresholds[previous] * (1.0f - hysteresis))
	{
		++previous;
	}
	return previous;
}

void KMeshLODView::Update(const std::vector<IKEntity*>& entities, const KCamera& camera, int forcedLevel)
{
	const uint64_t matRev = KRenderGlobal::GetMaterialRevision();
	if (m_ForcedLevel != forcedLevel || m_MaterialRevision != matRev)
	{
		m_Entities.clear();
		m_ForcedLevel = forcedLevel;
		m_MaterialRevision = matRev;
	}
	++m_Frame;
	m_Stats = {};

	for (IKEntity* entity : entities)
	{
		KRenderComponent* render = nullptr;
		KTransformComponent* transform = nullptr;
		if (!entity->GetComponent(CT_RENDER, &render) || !entity->GetComponent(CT_TRANSFORM, &transform))
		{
			continue;
		}
		const auto& slots = render->GetMaterialSubMeshs();
		if (slots.empty() || render->IsUtility())
		{
			continue;
		}
		auto& selection = m_Entities[entity->GetID()];
		if (selection.binding.lock() != slots.front() || selection.levels.size() != slots.size())
		{
			selection.binding = slots.front();
			selection.history.assign(slots.size(), KSubMesh::LOD_COUNT);
			selection.levels.assign(slots.size(), 0);
			selection.cache.resize(slots.size());
			for (size_t slot = 0; slot < slots.size(); ++slot)
			{
				SubMeshLODCache& c = selection.cache[slot];
				c = {};
				const auto base = slots[slot]->GetSubMesh();
				const auto material = slots[slot]->GetMaterial();
				if (base && material && material->GetShadingMode() == MSM_OPAQUE)
				{
					const KAABBBox& box = base->GetBound();
					c.hasBound = box.IsDefault();
					if (c.hasBound)
					{
						c.center = box.GetCenter();
						c.halfExt = box.GetExtend() * 0.5f;
					}
					c.opaqueWithLOD = (base->ResolveLOD(KSubMesh::LOD_COUNT - 1) != 0);
					for (uint32_t l = 0; l < KSubMesh::LOD_COUNT; ++l)
					{
						c.resolvedLOD[l] = static_cast<uint8_t>(base->ResolveLOD(l));
						c.lodTriangles[l] = base->GetLOD(c.resolvedLOD[l])->GetDrawElementCount() / 3;
					}
				}
			}
			selection.cacheValid = false;
		}
		selection.lastVisibleFrame = m_Frame;
		const glm::mat4 modelView = camera.GetViewMatrix() * transform->GetFinal_RenderThread();
		const float projScaleY = std::abs(camera.GetProjectiveMatrix()[1][1]);
		const float nearPlane = camera.GetNear();
		const bool isOrtho = (camera.GetProjectiveMode() == KCamera::PM_ORTHO);

		if (selection.cacheValid &&
			selection.lastModelView == modelView &&
			selection.lastProjY == projScaleY &&
			selection.lastNear == nearPlane &&
			selection.lastIsOrtho == isOrtho)
		{
			for (uint32_t l = 0; l < KSubMesh::LOD_COUNT; ++l)
			{
				m_Stats.subMeshes[l] += selection.entityStats.subMeshes[l];
				m_Stats.triangles[l] += selection.entityStats.triangles[l];
			}
			continue;
		}

		selection.entityStats = {};
		const float absM01 = std::abs(modelView[0][1]), absM11 = std::abs(modelView[1][1]), absM21 = std::abs(modelView[2][1]);
		const float absM02 = std::abs(modelView[0][2]), absM12 = std::abs(modelView[1][2]), absM22 = std::abs(modelView[2][2]);
		const size_t slotCount = selection.cache.size();
		const SubMeshLODCache* cachePtr = selection.cache.data();
		uint8_t* historyPtr = selection.history.data();
		uint8_t* levelsPtr = selection.levels.data();

		for (size_t slot = 0; slot < slotCount; ++slot)
		{
			const SubMeshLODCache& c = cachePtr[slot];
			uint32_t level = 0;
			if (c.opaqueWithLOD)
			{
				if (forcedLevel < 0)
				{
					uint8_t h = SelectLOD(
						ProjectedHeightFast(c.center, c.halfExt, c.hasBound, modelView,
							absM01, absM11, absM21, absM02, absM12, absM22, projScaleY, nearPlane, isOrtho),
						historyPtr[slot]);
					historyPtr[slot] = h;
					level = c.resolvedLOD[h];
				}
				else
				{
					level = c.resolvedLOD[std::min<uint32_t>(static_cast<uint32_t>(forcedLevel), KSubMesh::LOD_COUNT - 1)];
				}
			}
			levelsPtr[slot] = static_cast<uint8_t>(level);
			const uint32_t tris = c.lodTriangles[level];
			if (tris)
			{
				++selection.entityStats.subMeshes[level];
				selection.entityStats.triangles[level] += tris;
			}
		}
		for (uint32_t l = 0; l < KSubMesh::LOD_COUNT; ++l)
		{
			m_Stats.subMeshes[l] += selection.entityStats.subMeshes[l];
			m_Stats.triangles[l] += selection.entityStats.triangles[l];
		}
		selection.lastModelView = modelView;
		selection.lastProjY = projScaleY;
		selection.lastNear = nearPlane;
		selection.lastIsOrtho = isOrtho;
		selection.cacheValid = true;
	}
	for (auto entry = m_Entities.begin(); entry != m_Entities.end();)
	{
		if (entry->second.binding.expired())
		{
			entry = m_Entities.erase(entry);
		}
		else
		{
			++entry;
		}
	}
}

const std::vector<uint8_t>* KMeshLODView::GetLevels(IKEntity::IDType entity) const
{
	const auto entry = m_Entities.find(entity);
	return entry != m_Entities.end() && entry->second.lastVisibleFrame == m_Frame ? &entry->second.levels : nullptr;
}
