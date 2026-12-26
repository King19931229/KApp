#include "KRayTraceScene.h"
#include "KRayTraceManager.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/Render/KRenderUtil.h"
#include "Internal/ECS/Component/KRenderComponent.h"
#include "Internal/ECS/Component/KTransformComponent.h"
#include <algorithm>
#include <map>

KRayTraceScene::KRayTraceScene()
	: m_Scene(nullptr)
	, m_Camera(nullptr)
	, m_DebugClip(glm::mat4(1.0f))
	, m_Width(1024)
	, m_Height(1024)
	, m_ImageScale(1.0f)
	, m_DebugEnable(false)
	, m_AutoUpdateImageSize(false)
	, m_bNeedRecreateAS(false)
	, m_bTransformDirty(false)
	, m_GPUSceneRevision(0)
	, m_MappingRevision(0)
	, m_OpacityRevision(0)
	, m_HasTranslucentInstances(false)
{
	m_OnSceneChangedFunc = std::bind(&KRayTraceScene::OnSceneChanged, this, std::placeholders::_1, std::placeholders::_2);
	m_OnRenderComponentChangedFunc = std::bind(&KRayTraceScene::OnRenderComponentChanged, this, std::placeholders::_1, std::placeholders::_2);
}

KRayTraceScene::~KRayTraceScene()
{
	ASSERT_RESULT(!m_Scene);
	ASSERT_RESULT(!m_Camera);
	ASSERT_RESULT(m_RaytracePipelineInfos.empty());
}

namespace
{
	uint32_t ComputeRTInstanceMask(const KMaterialRef& material, const KSubMeshPtr& subMesh)
	{
		if (!material || (material->GetShadingMode() != MSM_OPAQUE && material->GetShadingMode() != MSM_TRANSRPANT))
		{
			return 0x02u;
		}
		if (subMesh)
		{
			const KVertexData* vertexData = subMesh->GetVertexData();
			if (vertexData)
			{
				for (VertexFormat vf : vertexData->vertexFormats)
				{
					if (vf == VF_BLEND_WEIGHTS_INDICES)
					{
						return 0x02u;
					}
				}
			}
		}
		if (material->GetShadingMode() == MSM_TRANSRPANT)
		{
			return 0x04u;
		}
		return 0x01u;
	}

	float ReadMaterialFloatParam(const IKMaterialParameterPtr& parameter, const char* name, float defaultValue)
	{
		if (!parameter)
		{
			return defaultValue;
		}
		const auto value = parameter->GetValue(name);
		if (!value || value->GetType() != MaterialValueType::FLOAT || !value->GetData())
		{
			return defaultValue;
		}
		return *static_cast<const float*>(value->GetData());
	}

	float ReadMaterialVec4Alpha(const IKMaterialParameterPtr& parameter, const char* name, float defaultAlpha)
	{
		if (!parameter)
		{
			return defaultAlpha;
		}
		const auto value = parameter->GetValue(name);
		if (!value || value->GetType() != MaterialValueType::FLOAT || !value->GetData() || value->GetVecSize() < 4)
		{
			return defaultAlpha;
		}
		return static_cast<const float*>(value->GetData())[3];
	}

	void InspectMaterialOpacity(
		const KMaterialRef& material,
		bool& outAlphaMasked,
		bool& outAlphaBlend,
		float& outBaseColorAlpha,
		float& outAlphaCutoff)
	{
		outAlphaMasked = false;
		outAlphaBlend = false;
		outBaseColorAlpha = 1.0f;
		outAlphaCutoff = 0.5f;

		if (!material)
		{
			return;
		}

		outAlphaBlend = (material->GetShadingMode() == MSM_TRANSRPANT);
		const IKMaterialParameterPtr parameter = material->GetParameter();
		if (parameter)
		{
			const float alphaMask = ReadMaterialFloatParam(parameter, "alphaMask", 0.0f);
			outAlphaCutoff = ReadMaterialFloatParam(parameter, "alphaMaskCutoff", 0.5f);
			outAlphaMasked = (!outAlphaBlend) && (alphaMask > 0.0f);
			if (parameter->GetValue("diffuseFactor") && parameter->GetValue("specularFactor"))
			{
				outBaseColorAlpha = ReadMaterialVec4Alpha(parameter, "diffuseFactor", 1.0f);
			}
			else
			{
				outBaseColorAlpha = ReadMaterialVec4Alpha(parameter, "baseColorFactor", 1.0f);
			}
		}
	}
}

uint32_t KRayTraceScene::AddBottomLevelAS(IKAccelerationStructurePtr as, const glm::mat4& transform, IKMaterialTextureBindingPtr textureBinding, IKEntity* entity, size_t subMeshSlot, KSubMeshPtr subMesh, uint32_t instanceMask, KMaterialRef material)
{
	uint32_t handle = m_Handles.NewHandle();
	BottomASEntry entry;
	entry.tuple.as = as;
	entry.tuple.transform = transform;
	entry.tuple.tex = textureBinding;
	entry.tuple.customIndex = UINT32_MAX;
	entry.tuple.mask = instanceMask;
	entry.entity = entity;
	entry.subMeshSlot = subMeshSlot;
	entry.subMesh = std::move(subMesh);
	entry.material = material;
	m_BottomASMap[handle] = std::move(entry);
	return handle;
}

bool KRayTraceScene::RemoveBottomLevelAS(uint32_t handle)
{
	auto it = m_BottomASMap.find(handle);
	if (it != m_BottomASMap.end())
	{
		m_BottomASMap.erase(it);
		m_Handles.ReleaseHandle(handle);
	}
	return true;
}

bool KRayTraceScene::TransformBottomLevelAS(uint32_t handle, const glm::mat4& transform)
{
	auto it = m_BottomASMap.find(handle);
	if (it != m_BottomASMap.end())
	{
		it->second.tuple.transform = transform;
		return true;
	}
	return false;
}

bool KRayTraceScene::ClearBottomLevelAS()
{
	m_BottomASMap.clear();
	m_OrderedHandles.clear();
	m_InstanceMappings.clear();
	m_OpacityInstances.clear();
	m_OpacityTextureImages.clear();
	m_OpacityTextureSamplers.clear();
	m_PendingOpacityTextures.clear();
	m_HasTranslucentInstances = false;
	m_TranslucentWorldBound.SetNull();
	m_Handles.Clear();
	return true;
}

void KRayTraceScene::BuildBottomASListAndMappings(std::vector<IKAccelerationStructure::BottomASTransformTuple>& bottomASs)
{
	m_OrderedHandles.clear();
	m_OrderedHandles.reserve(m_BottomASMap.size());
	for (const auto& pair : m_BottomASMap)
	{
		m_OrderedHandles.push_back(pair.first);
	}
	std::sort(m_OrderedHandles.begin(), m_OrderedHandles.end());
	// Keep visibility masks contiguous before assigning the shared shader table indices.
	if (m_OrderedHandles.size() >= 128)
	{
		std::stable_sort(m_OrderedHandles.begin(), m_OrderedHandles.end(), [this](uint32_t a, uint32_t b)
		{
			return m_BottomASMap.at(a).tuple.mask < m_BottomASMap.at(b).tuple.mask;
		});
	}

	ASSERT_RESULT(m_OrderedHandles.size() < (1u << 24));

	bottomASs.clear();
	bottomASs.reserve(m_OrderedHandles.size());
	m_InstanceMappings.clear();
	m_InstanceMappings.reserve(m_OrderedHandles.size());
	m_OpacityInstances.clear();
	m_OpacityInstances.reserve(m_OrderedHandles.size());
	m_OpacityTextureImages.clear();
	m_OpacityTextureSamplers.clear();
	m_PendingOpacityTextures.clear();
	m_HasTranslucentInstances = false;
	m_TranslucentWorldBound.SetNull();

	std::map<std::pair<IKTexturePtr, IKSamplerPtr>, int32_t> opacityTexIndexMap;
	const bool gpuSceneActive = KRenderGlobal::GPUScene.IsActiveForScene(m_Scene);
	for (uint32_t customIndex = 0; customIndex < static_cast<uint32_t>(m_OrderedHandles.size()); ++customIndex)
	{
		BottomASEntry& entry = m_BottomASMap.at(m_OrderedHandles[customIndex]);
		IKAccelerationStructure::BottomASTransformTuple tuple = entry.tuple;
		tuple.customIndex = customIndex;

		bool alphaMasked = false;
		bool alphaBlend = false;
		float baseColorAlpha = 1.0f;
		float alphaCutoff = 0.5f;
		InspectMaterialOpacity(entry.material, alphaMasked, alphaBlend, baseColorAlpha, alphaCutoff);
		tuple.opaque = (!alphaMasked && !alphaBlend);
		entry.tuple.opaque = tuple.opaque;
		if (tuple.mask == 0x04u)
		{
			m_HasTranslucentInstances = true;
			if (entry.subMesh && entry.subMesh->GetBound().IsDefault())
			{
				KAABBBox worldBound = entry.subMesh->GetBound().Transform(tuple.transform);
				if (worldBound.IsDefault())
				{
					constexpr float kPad = 0.01f;
					KAABBBox padded;
					padded.InitFromMinMax(worldBound.GetMin() - glm::vec3(kPad), worldBound.GetMax() + glm::vec3(kPad));
					m_TranslucentWorldBound = m_TranslucentWorldBound.Merge(padded);
				}
				else
				{
					m_TranslucentWorldBound.SetInfinite();
				}
			}
			else
			{
				m_TranslucentWorldBound.SetInfinite();
			}
		}

		KRTOpacityInstance opacityInst;
		opacityInst.baseColorAlpha = baseColorAlpha;
		opacityInst.alphaCutoff = alphaCutoff;
		if (!tuple.opaque)
		{
			opacityInst.flags = (alphaMasked ? RT_OPACITY_FLAG_ALPHA_MASKED : 0u) |
				(alphaBlend ? RT_OPACITY_FLAG_ALPHA_BLEND : 0u);
			if (tuple.as)
			{
				opacityInst.vertexAddress = tuple.as->GetVertexDeviceAddress();
				opacityInst.indexAddress = tuple.as->GetIndexDeviceAddress();
				opacityInst.indexCount = tuple.as->GetIndexCount();
				opacityInst.indexIs16Bit = tuple.as->IsIndex16Bit() ? 1u : 0u;
			}
			if (tuple.tex && !tuple.tex->GetIsVirtualTexture(MTS_DIFFUSE))
			{
				IKTexturePtr diffuseTex = tuple.tex->GetTexture(MTS_DIFFUSE);
				const ResourceState state = diffuseTex ? diffuseTex->GetResourceState() : RS_UNLOADED;
				if (IsResourceLoading(state))
				{
					m_PendingOpacityTextures.insert(diffuseTex);
				}
				IKSamplerPtr diffuseSampler = state == RS_DEVICE_LOADED ? tuple.tex->GetSampler(MTS_DIFFUSE) : nullptr;
				if (diffuseSampler)
				{
					const auto texKey = std::make_pair(diffuseTex, diffuseSampler);
					auto itTex = opacityTexIndexMap.find(texKey);
					if (itTex == opacityTexIndexMap.end())
					{
						IKFrameBufferPtr fb = diffuseTex->GetFrameBuffer();
						if (fb)
						{
							int32_t newIdx = static_cast<int32_t>(m_OpacityTextureImages.size());
							m_OpacityTextureImages.push_back(fb);
							m_OpacityTextureSamplers.push_back(diffuseSampler);
							opacityTexIndexMap.emplace(texKey, newIdx);
							opacityInst.diffuseTexIndex = newIdx;
						}
					}
					else
					{
						opacityInst.diffuseTexIndex = itTex->second;
					}
				}
			}
		}
		m_OpacityInstances.push_back(opacityInst);
		bottomASs.push_back(std::move(tuple));

		KRTInstanceMapping mapping;
		if (gpuSceneActive && entry.entity)
		{
			KGPUScene::InstanceLookup lookup;
			if (KRenderGlobal::GPUScene.FindInstance(entry.entity, entry.subMeshSlot, lookup) ||
				(entry.subMesh && KRenderGlobal::GPUScene.FindInstanceBySubMesh(entry.entity, entry.subMesh, lookup)))
			{
				mapping.gpuSceneInstanceIndex = lookup.gpuSceneInstanceIndex;
				mapping.meshStateIndex = lookup.meshStateIndex;
				mapping.materialID = lookup.materialID;
				mapping.geometryBase = 0;
			}
		}
		m_InstanceMappings.push_back(mapping);
	}

	if (m_OpacityTextureImages.empty())
	{
		KTextureRef errorTex;
		KSamplerRef errorSampler;
		if (KRenderGlobal::TextureManager.GetErrorTexture(errorTex) &&
			KRenderGlobal::SamplerManager.GetErrorSampler(errorSampler) &&
			errorTex && errorSampler)
		{
			m_OpacityTextureImages.push_back(errorTex->GetFrameBuffer());
			m_OpacityTextureSamplers.push_back(errorSampler.Get());
		}
	}

	m_GPUSceneRevision = gpuSceneActive ? KRenderGlobal::GPUScene.GetSnapshotRevision() : 0;
	++m_MappingRevision;
	++m_OpacityRevision;
}

void KRayTraceScene::UploadOpacityBuffer(KRHICommandList* commandList)
{
	if (!m_OpacityInstanceBuffer)
	{
		KRenderGlobal::RenderDevice->CreateStorageBuffer(m_OpacityInstanceBuffer);
	}
	const size_t requiredCount = std::max<size_t>(1, m_OpacityInstances.size());
	const uint64_t requiredBytes = uint64_t(requiredCount) * sizeof(KRTOpacityInstance);
	const bool needRecreate = m_OpacityInstanceBuffer->GetBufferSize() < requiredBytes;
	if (needRecreate)
	{
		if (commandList)
		{
			FLUSH_PENDING_RENDER_JOB();
		}
		m_OpacityInstanceBuffer->UnInit();
		m_OpacityInstanceBuffer->InitMemory(requiredBytes, nullptr);
		m_OpacityInstanceBuffer->InitDevice(false, false);
		m_OpacityInstanceBuffer->SetDebugName(((m_Scene ? m_Scene->GetName() : std::string("RT")) + "_OpacityInstances").c_str());
	}
	if (!m_OpacityInstances.empty())
	{
		const uint32_t uploadBytes = static_cast<uint32_t>(m_OpacityInstances.size() * sizeof(KRTOpacityInstance));
		if (commandList && !needRecreate)
		{
			commandList->UpdateStorageBuffer(m_OpacityInstanceBuffer, m_OpacityInstances.data(), 0, uploadBytes);
		}
		else
		{
			m_OpacityInstanceBuffer->Write(m_OpacityInstances.data(), 0, uploadBytes);
		}
	}
	else
	{
		KRTOpacityInstance emptyInst;
		m_OpacityInstanceBuffer->Write(&emptyInst, 0, sizeof(KRTOpacityInstance));
	}
}

void KRayTraceScene::UploadInstanceMappingBuffer(KRHICommandList* commandList)
{
	if (!m_InstanceMappingBuffer)
	{
		KRenderGlobal::RenderDevice->CreateStorageBuffer(m_InstanceMappingBuffer);
	}
	const size_t requiredCount = std::max<size_t>(1, m_InstanceMappings.size());
	const uint64_t requiredBytes = uint64_t(requiredCount) * sizeof(KRTInstanceMapping);
	const bool needRecreate = m_InstanceMappingBuffer->GetBufferSize() < requiredBytes;
	if (needRecreate)
	{
		if (commandList)
		{
			FLUSH_PENDING_RENDER_JOB();
		}
		m_InstanceMappingBuffer->UnInit();
		m_InstanceMappingBuffer->InitMemory(requiredBytes, nullptr);
		m_InstanceMappingBuffer->InitDevice(false, false);
		m_InstanceMappingBuffer->SetDebugName(((m_Scene ? m_Scene->GetName() : std::string("RT")) + "_InstanceMapping").c_str());
	}
	if (!m_InstanceMappings.empty())
	{
		const uint32_t uploadBytes = static_cast<uint32_t>(m_InstanceMappings.size() * sizeof(KRTInstanceMapping));
		if (commandList && !needRecreate)
		{
			commandList->UpdateStorageBuffer(m_InstanceMappingBuffer, m_InstanceMappings.data(), 0, uploadBytes);
		}
		else
		{
			m_InstanceMappingBuffer->Write(m_InstanceMappings.data(), 0, uploadBytes);
		}
	}
}

void KRayTraceScene::RefreshInstanceMappings(KRHICommandList& commandList)
{
	const bool gpuSceneActive = KRenderGlobal::GPUScene.IsActiveForScene(m_Scene);
	m_InstanceMappings.clear();
	m_InstanceMappings.reserve(m_OrderedHandles.size());
	for (uint32_t handle : m_OrderedHandles)
	{
		KRTInstanceMapping mapping;
		auto it = m_BottomASMap.find(handle);
		if (gpuSceneActive && it != m_BottomASMap.end() && it->second.entity)
		{
			const BottomASEntry& entry = it->second;
			KGPUScene::InstanceLookup lookup;
			if (KRenderGlobal::GPUScene.FindInstance(entry.entity, entry.subMeshSlot, lookup) ||
				(entry.subMesh && KRenderGlobal::GPUScene.FindInstanceBySubMesh(entry.entity, entry.subMesh, lookup)))
			{
				mapping.gpuSceneInstanceIndex = lookup.gpuSceneInstanceIndex;
				mapping.meshStateIndex = lookup.meshStateIndex;
				mapping.materialID = lookup.materialID;
				mapping.geometryBase = 0;
			}
		}
		m_InstanceMappings.push_back(mapping);
	}
	m_GPUSceneRevision = gpuSceneActive ? KRenderGlobal::GPUScene.GetSnapshotRevision() : 0;
	++m_MappingRevision;
	UploadInstanceMappingBuffer(&commandList);
}

void KRayTraceScene::UpdateAccelerationStructure()
{
	std::vector<IKAccelerationStructure::BottomASTransformTuple> bottomASs;
	BuildBottomASListAndMappings(bottomASs);
	ASSERT_RESULT(m_TopDown->UpdateTopDown(bottomASs));
	UploadInstanceMappingBuffer(nullptr);
	UploadOpacityBuffer(nullptr);
}

void KRayTraceScene::UpdateTransformsOnly()
{
	std::vector<IKAccelerationStructure::BottomASTransformTuple> bottomASs;
	bottomASs.reserve(m_OrderedHandles.size());
	m_TranslucentWorldBound.SetNull();
	for (uint32_t customIndex = 0; customIndex < static_cast<uint32_t>(m_OrderedHandles.size()); ++customIndex)
	{
		auto it = m_BottomASMap.find(m_OrderedHandles[customIndex]);
		if (it == m_BottomASMap.end()) continue;
		const BottomASEntry& entry = it->second;
		IKAccelerationStructure::BottomASTransformTuple tuple = entry.tuple;
		tuple.customIndex = customIndex;
		if (tuple.mask == 0x04u && entry.subMesh && entry.subMesh->GetBound().IsDefault())
		{
			KAABBBox worldBound = entry.subMesh->GetBound().Transform(tuple.transform);
			if (worldBound.IsDefault())
			{
				constexpr float kPad = 0.01f;
				KAABBBox padded;
				padded.InitFromMinMax(worldBound.GetMin() - glm::vec3(kPad), worldBound.GetMax() + glm::vec3(kPad));
				m_TranslucentWorldBound = m_TranslucentWorldBound.Merge(padded);
			}
		}
		bottomASs.push_back(std::move(tuple));
	}
	ASSERT_RESULT(m_TopDown->UpdateTopDown(bottomASs));
}

void KRayTraceScene::CreateAccelerationStructure()
{
	std::vector<IKAccelerationStructure::BottomASTransformTuple> bottomASs;
	BuildBottomASListAndMappings(bottomASs);
	m_TopDown->SetDebugName((m_Scene->GetName() + "_TLAS").c_str());
	ASSERT_RESULT(m_TopDown->InitTopDown(bottomASs));
	UploadInstanceMappingBuffer(nullptr);
	UploadOpacityBuffer(nullptr);
}

void KRayTraceScene::DestroyAccelerationStructure()
{
	m_TopDown->UnInit();
}

void KRayTraceScene::RecreateAS()
{
	if (m_bNeedRecreateAS)
	{
		m_bNeedRecreateAS = false;

		UpdateAccelerationStructure();

		for (auto it = m_RaytracePipelineInfos.begin(); it != m_RaytracePipelineInfos.end(); ++it)
		{
			IKRayTracePipelinePtr& pipeline = it->pipeline;
			pipeline->MarkASUpdated();
		}
	}
}

bool KRayTraceScene::DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	for (auto it = m_RaytracePipelineInfos.begin(); it != m_RaytracePipelineInfos.end(); ++it)
	{
		return it->debugDrawer.Render(renderPass, commandList);
	}
	return true;
}

bool KRayTraceScene::AddEntityBottomLevelAS(IKEntity* entity, IKRenderComponent* renderComponent, const glm::mat4& transform)
{
	if (!entity || !renderComponent)
	{
		return false;
	}
	bool changed = false;
	KRenderComponent* concreteRenderComp = static_cast<KRenderComponent*>(renderComponent);
	const std::vector<KMaterialSubMeshPtr>& materialSubMeshes = concreteRenderComp->GetMaterialSubMeshs();
	if (!materialSubMeshes.empty())
	{
		for (size_t slot = 0; slot < materialSubMeshes.size(); ++slot)
		{
			const KMaterialSubMeshPtr& binding = materialSubMeshes[slot];
			KSubMeshPtr subMesh = binding ? binding->GetSubMesh() : nullptr;
			IKAccelerationStructurePtr as = subMesh ? subMesh->GetIKAccelerationStructure() : nullptr;
			KMaterialRef material = binding ? binding->GetMaterial() : KMaterialRef();
			IKMaterialTextureBindingPtr tex = material ? material->GetTextureBinding() : nullptr;
			if (as && tex)
			{
				uint32_t handle = AddBottomLevelAS(as, transform, tex, entity, slot, subMesh, ComputeRTInstanceMask(material, subMesh), material);
				m_ASHandles[entity].insert(handle);
				changed = true;
			}
		}
	}
	else
	{
		std::vector<IKAccelerationStructurePtr> subAS;
		std::vector<IKMaterialTextureBindingPtr> mtlTex;
		renderComponent->GetAllAccelerationStructure(subAS);
		renderComponent->GetAllTextrueBinding(mtlTex);
		if (subAS.size() == mtlTex.size() && !subAS.empty())
		{
			for (uint32_t idx = 0; idx < subAS.size(); ++idx)
			{
				uint32_t handle = AddBottomLevelAS(subAS[idx], transform, mtlTex[idx], entity, idx, nullptr);
				m_ASHandles[entity].insert(handle);
			}
			changed = true;
		}
	}
	return changed;
}

bool KRayTraceScene::RemoveEntityBottomLevelAS(IKEntity* entity)
{
	auto it = m_ASHandles.find(entity);
	if (it != m_ASHandles.end())
	{
		for (uint32_t handle : it->second)
		{
			RemoveBottomLevelAS(handle);
		}
		m_ASHandles.erase(it);
		return true;
	}
	return false;
}

void KRayTraceScene::OnSceneChanged(EntitySceneOp op, IKEntity* entity)
{
	bool bottomUpChanged = false;

	if (op != ESO_REMOVE)
	{
		KRenderComponent* renderComponent = nullptr;
		KTransformComponent* transformComponent = nullptr;

		if (!entity || !entity->GetComponent(CT_RENDER, &renderComponent) || !renderComponent ||
			!entity->GetComponent(CT_TRANSFORM, &transformComponent) || !transformComponent)
		{
			return;
		}

		const glm::mat4& transform = transformComponent->GetFinal_RenderThread();

		if (op == ESO_ADD)
		{
			bottomUpChanged = AddEntityBottomLevelAS(entity, renderComponent, transform);
			renderComponent->RegisterCallback(&m_OnRenderComponentChangedFunc);
		}
		else if (op == ESO_TRANSFORM)
		{
			auto it = m_ASHandles.find(entity);
			if (it != m_ASHandles.end())
			{
				for (uint32_t handle : it->second)
				{
					TransformBottomLevelAS(handle, transform);
				}
				if (m_TopDown)
				{
					m_bTransformDirty = true;
				}
			}
		}
	}
	else
	{
		IKRenderComponent* renderComponent = nullptr;
		if (entity->GetComponent(CT_RENDER, &renderComponent))
		{
			renderComponent->UnRegisterCallback(&m_OnRenderComponentChangedFunc);
		}
		bottomUpChanged = RemoveEntityBottomLevelAS(entity);
	}

	if (m_TopDown && bottomUpChanged)
	{
		m_bNeedRecreateAS = true;
	}
}

void KRayTraceScene::OnRenderComponentChanged(IKRenderComponent* renderComponent, bool init)
{
	IKEntity* entity = renderComponent->GetEntityHandle();
	if (!entity)
	{
		return;
	}

	bool bottomUpChanged = false;

	if (init)
	{
		KTransformComponent* transformComponent = nullptr;
		ASSERT_RESULT(entity->GetComponent(CT_TRANSFORM, &transformComponent));

		const glm::mat4& transform = transformComponent->GetFinal_RenderThread();
		bottomUpChanged |= RemoveEntityBottomLevelAS(entity);
		bottomUpChanged |= AddEntityBottomLevelAS(entity, renderComponent, transform);
	}
	else
	{
		bottomUpChanged = RemoveEntityBottomLevelAS(entity);
	}

	if (m_TopDown && bottomUpChanged)
	{
		m_bNeedRecreateAS = true;
	}
}

bool KRayTraceScene::Init(IKRenderScene* scene, const KCamera* camera)
{
	UnInit();

	if (scene && camera)
	{
		m_Scene = scene;
		m_Camera = camera;

		IKUniformBufferPtr& cameraBuffer = m_CameraBuffer;
		ASSERT_RESULT(KRenderGlobal::RenderDevice->CreateUniformBuffer(cameraBuffer));

		Camera cam;
		cam.view = m_Camera->GetViewMatrix();
		cam.proj = m_Camera->GetProjectiveMatrix();
		cam.viewInv = glm::inverse(cam.view);
		cam.projInv = glm::inverse(cam.proj);
		cam.parameters = glm::vec4(m_Camera->GetNear(), m_Camera->GetFar(), m_Camera->GetFov(), m_Camera->GetAspect());

		ASSERT_RESULT(cameraBuffer->InitMemory(sizeof(cam), &cam));
		ASSERT_RESULT(cameraBuffer->InitDevice());

		cameraBuffer->SetDebugName((scene->GetName() + "RayTraceCameraBuffer").c_str());

		std::vector<IKEntity*> entites;
		scene->GetAllEntities(entites);

		for (IKEntity*& entity : entites)
		{
			OnSceneChanged(ESO_ADD, entity);
		}

		m_Scene->RegisterEntityObserver(&m_OnSceneChangedFunc);

		KRenderDeviceProperties *deviceProperty = nullptr;
		KRenderGlobal::RenderDevice->QueryProperty(&deviceProperty);
		if (deviceProperty && deviceProperty->raytraceSupport)
		{
			ASSERT_RESULT(KRenderGlobal::RenderDevice->CreateAccelerationStructure(m_TopDown));
			CreateAccelerationStructure();
		}

		m_bNeedRecreateAS = false;
		m_bTransformDirty = false;

		return true;
	}
	return false;
}

bool KRayTraceScene::AddRaytracePipeline(IKRayTracePipelinePtr& pipeline)
{
	if (pipeline)
	{
		auto it = std::find_if(m_RaytracePipelineInfos.begin(), m_RaytracePipelineInfos.end(), [pipeline](const RayTracePipelineInfo& info)
		{
			return info.pipeline == pipeline;
		});
		if (it == m_RaytracePipelineInfos.end())
		{
			pipeline->Init(m_CameraBuffer,m_TopDown, m_Width, m_Height);
			KRTDebugDrawer debugDrawer;
			debugDrawer.Init(pipeline->GetStorageTarget()->GetFrameBuffer(), 0, 0, 1, 1);
			m_RaytracePipelineInfos.push_back({ pipeline, std::move(debugDrawer) });
		}
		return true;
	}
	return false;
}

bool KRayTraceScene::RemoveRaytracePipeline(IKRayTracePipelinePtr& pipeline)
{
	auto it = std::find_if(m_RaytracePipelineInfos.begin(), m_RaytracePipelineInfos.end(), [pipeline](const RayTracePipelineInfo& info)
	{
		return info.pipeline == pipeline;
	});
	if (it != m_RaytracePipelineInfos.end())
	{
		SAFE_UNINIT(it->pipeline);
		it->debugDrawer.UnInit();
		m_RaytracePipelineInfos.erase(it);
		return true;
	}
	return false;
}

bool KRayTraceScene::UnInit()
{
	if (m_Scene)
	{
		m_Scene->UnRegisterEntityObserver(&m_OnSceneChangedFunc);
		KRenderUtil::UnRegisterRenderComponentCallback(&m_OnRenderComponentChangedFunc);
		m_Scene = nullptr;
	}

	m_Camera = nullptr;
	m_ASHandles.clear();
	ClearBottomLevelAS();
	for (auto it = m_RaytracePipelineInfos.begin(); it != m_RaytracePipelineInfos.end(); ++it)
	{
		SAFE_UNINIT(it->pipeline);
		it->debugDrawer.UnInit();
	}
	m_RaytracePipelineInfos.clear();

	SAFE_UNINIT(m_CameraBuffer);
	SAFE_UNINIT(m_InstanceMappingBuffer);
	SAFE_UNINIT(m_OpacityInstanceBuffer);
	SAFE_UNINIT(m_TopDown);
	m_GPUSceneRevision = 0;
	m_MappingRevision = 0;
	m_OpacityRevision = 0;
	m_bNeedRecreateAS = false;
	m_bTransformDirty = false;

	return true;
}

bool KRayTraceScene::UpdateCamera()
{
	IKUniformBufferPtr& cameraBuffer = m_CameraBuffer;
	if (cameraBuffer)
	{
		Camera cam;
		cam.view = m_Camera->GetViewMatrix();
		cam.proj = m_Camera->GetProjectiveMatrix();
		cam.viewInv = glm::inverse(cam.view);
		cam.projInv = glm::inverse(cam.proj);
		cameraBuffer->Write(&cam);
	}
	return true;
}

bool KRayTraceScene::EnableDebugDraw()
{
	for (auto it = m_RaytracePipelineInfos.begin(); it != m_RaytracePipelineInfos.end(); ++it)
	{
		it->debugDrawer.EnableDraw();
	}
	return true;
}

bool KRayTraceScene::DisableDebugDraw()
{
	for (auto it = m_RaytracePipelineInfos.begin(); it != m_RaytracePipelineInfos.end(); ++it)
	{
		it->debugDrawer.DisableDraw();
	}
	return true;
}

bool KRayTraceScene::EnableAutoUpdateImageSize(float scale)
{
	m_ImageScale = scale;
	m_AutoUpdateImageSize = true;
	UpdateSize();
	return true;
}

bool KRayTraceScene::EnableCustomImageSize(uint32_t width, uint32_t height)
{
	m_Width = width;
	m_Height = height;
	m_AutoUpdateImageSize = false;
	return true;
}

void KRayTraceScene::UpdateSize()
{
	if (m_AutoUpdateImageSize)
	{
		IKSwapChain* chain = KRenderGlobal::MainWindow->GetSwapChain();
		if (chain->GetWidth() && chain->GetHeight())
		{
			m_Width = static_cast<uint32_t>(static_cast<float>(chain->GetWidth()) * m_ImageScale);
			m_Height = static_cast<uint32_t>(static_cast<float>(chain->GetHeight()) * m_ImageScale);
			for (auto it = m_RaytracePipelineInfos.begin(); it != m_RaytracePipelineInfos.end(); ++it)
			{
				it->pipeline->ResizeImage(m_Width, m_Height);
			}
		}
	}
}

void KRayTraceScene::Reload()
{
	for (auto it = m_RaytracePipelineInfos.begin(); it != m_RaytracePipelineInfos.end(); ++it)
	{
		it->pipeline->Reload();
	}
}

void KRayTraceScene::ReleaseEmptyResources()
{
	if (!m_BottomASMap.empty())
	{
		return;
	}

	m_OrderedHandles.clear();
	m_OrderedHandles.shrink_to_fit();
	m_InstanceMappings.clear();
	m_InstanceMappings.shrink_to_fit();
	m_OpacityInstances.clear();
	m_OpacityInstances.shrink_to_fit();
	m_OpacityTextureImages.clear();
	m_OpacityTextureSamplers.clear();
	m_PendingOpacityTextures.clear();
	m_HasTranslucentInstances = false;
	m_TranslucentWorldBound.SetNull();

	if (m_TopDown && m_bNeedRecreateAS)
	{
		RecreateAS();
	}

	if (m_InstanceMappingBuffer && m_InstanceMappingBuffer->GetBufferSize() > sizeof(KRTInstanceMapping))
	{
		m_InstanceMappingBuffer->UnInit();
		m_InstanceMappingBuffer->InitMemory(sizeof(KRTInstanceMapping), nullptr);
		m_InstanceMappingBuffer->InitDevice(false, false);
		m_InstanceMappingBuffer->SetDebugName(((m_Scene ? m_Scene->GetName() : std::string("RT")) + "_InstanceMapping").c_str());
	}

	if (m_OpacityInstanceBuffer && m_OpacityInstanceBuffer->GetBufferSize() > sizeof(KRTOpacityInstance))
	{
		KRTOpacityInstance emptyInst;
		m_OpacityInstanceBuffer->UnInit();
		m_OpacityInstanceBuffer->InitMemory(sizeof(KRTOpacityInstance), &emptyInst);
		m_OpacityInstanceBuffer->InitDevice(false, false);
		m_OpacityInstanceBuffer->SetDebugName(((m_Scene ? m_Scene->GetName() : std::string("RT")) + "_OpacityInstances").c_str());
	}
}

bool KRayTraceScene::Execute(KRHICommandList& commandList)
{
	if (!m_PendingOpacityTextures.empty() && std::none_of(m_PendingOpacityTextures.begin(), m_PendingOpacityTextures.end(),
		[](const IKTexturePtr& texture) { return IsResourceLoading(texture->GetResourceState()); }))
	{
		m_bNeedRecreateAS = true;
	}

	if (m_bNeedRecreateAS)
	{
		FLUSH_PENDING_RENDER_JOB();
		RecreateAS();
		m_bTransformDirty = false;
	}
	else if (m_bTransformDirty && m_TopDown && !m_OrderedHandles.empty())
	{
		FLUSH_PENDING_RENDER_JOB();
		UpdateTransformsOnly();
		m_bTransformDirty = false;
	}

	if (m_TopDown)
	{
		const bool gpuSceneActive = KRenderGlobal::GPUScene.IsActiveForScene(m_Scene);
		const uint64_t currentGPUSceneRev = gpuSceneActive ? KRenderGlobal::GPUScene.GetSnapshotRevision() : 0;
		if (m_GPUSceneRevision != currentGPUSceneRev || !m_InstanceMappingBuffer)
		{
			RefreshInstanceMappings(commandList);
		}
	}

	for (auto it = m_RaytracePipelineInfos.begin(); it != m_RaytracePipelineInfos.end(); ++it)
	{
		commandList.Execute(it->pipeline);
	}
	return true;
}

const KCamera* KRayTraceScene::GetCamera()
{
	return m_Camera;
}

IKAccelerationStructurePtr KRayTraceScene::GetTopDownAS()
{
	return m_TopDown;
}

IKStorageBufferPtr KRayTraceScene::GetInstanceMappingBuffer()
{
	return m_InstanceMappingBuffer;
}

uint32_t KRayTraceScene::GetInstanceMappingCount() const
{
	return static_cast<uint32_t>(m_InstanceMappings.size());
}

uint64_t KRayTraceScene::GetMappingRevision() const
{
	return m_MappingRevision;
}