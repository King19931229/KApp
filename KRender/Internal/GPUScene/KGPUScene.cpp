#include "KGPUScene.h"
#include "KBase/Publish/KInteger.h"
#include "Internal/ECS/Component/KRenderComponent.h"
#include "Internal/ECS/Component/KTransformComponent.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/Render/KMeshLODView.h"
#include "Internal/Render/KRenderUtil.h"

KGPUScene::KGPUScene()
	: m_Scene(nullptr)
	, m_DataDirtyBits(0)
{
#define GPUSCENE_BINDING_TO_STR(x) #x

#define GPUSCENE_BINDING(SEMANTIC) m_ComputeBindingEnv.defines.SetBinding(GPUSCENE_BINDING_TO_STR(GPUSCENE_BINDING_##SEMANTIC), GPUSCENE_BINDING_##SEMANTIC);
#include "KGPUSceneBinding.inl"
#undef GPUSCENE_BINDING

#undef GPUSCENE_BINDING_TO_STR

	m_OnSceneChangedFunc = std::bind(&KGPUScene::OnSceneChanged, this, std::placeholders::_1, std::placeholders::_2);
	m_OnRenderComponentChangedFunc = std::bind(&KGPUScene::OnRenderComponentChanged, this, std::placeholders::_1, std::placeholders::_2);
}

KGPUScene::~KGPUScene()
{
}

KGPUScene::SceneEntityPtr KGPUScene::CreateEntity(IKEntity* entity)
{
	auto it = m_EntityMap.find(entity);
	if (it != m_EntityMap.end())
	{
		assert(false && "shuold not reach");
		return it->second;
	}
	else
	{
		SceneEntityPtr sceneEntity(KNEW SceneEntity());
		sceneEntity->entity = entity;
		sceneEntity->index = (uint32_t)m_EntityMap.size();
		m_Entities.push_back(sceneEntity);
		m_EntityMap.insert({ entity, sceneEntity });
		return sceneEntity;
	}
}

KGPUScene::SceneEntityPtr KGPUScene::GetEntity(IKEntity* entity)
{
	auto it = m_EntityMap.find(entity);
	if (it != m_EntityMap.end())
	{
		return it->second;
	}
	return nullptr;
}

uint32_t KGPUScene::CreateOrGetSubMeshIndex(KSubMeshPtr subMesh, bool create)
{
	uint32_t index = -1;
	auto it = m_SubMeshToIndex.find(subMesh);
	if (it != m_SubMeshToIndex.end())
	{
		index = it->second;
		m_SubMeshes[index].refCount += create;
	}
	else if (create)
	{
		m_DataDirtyBits |= MEGA_BUFFER_DIRTY;
		SubMeshItem newItem;
		newItem.refCount = 1;
		newItem.subMesh = subMesh;
		index = (uint32_t)m_SubMeshes.size();
		m_SubMeshes.push_back(newItem);
		m_SubMeshToIndex[subMesh] = index;
	}
	assert(index != -1);
	return index;
}

uint32_t KGPUScene::CreateOrGetMaterialIndex(IKMaterialPtr material, bool create)
{
	uint32_t index = -1;
	auto it = m_MaterialToIndex.find(material);
	if (it != m_MaterialToIndex.end())
	{
		index = it->second;
		m_Materials[index].refCount += create;
	}
	else if (create)
	{
		m_DataDirtyBits |= TEXTURE_BINDINGS_DIRTY;
		MaterialItem newItem;
		newItem.refCount = 1;
		newItem.material = material;
		newItem.paramRevision = material->GetParamRevision();
		newItem.textureRevision = material->GetTextureRevision();
		newItem.pipelineRevision = material->GetPipelineRevision();
		index = (uint32_t)m_Materials.size();
		m_Materials.push_back(newItem);
		m_MaterialToIndex[material] = index;
	}
	assert(index != -1);
	return index;
}

bool KGPUScene::MegaShaderKey::operator==(const MegaShaderKey& rhs) const
{
	return formatCount == rhs.formatCount && vtMask == rhs.vtMask && doubleSided == rhs.doubleSided &&
		shading == rhs.shading && castShadow == rhs.castShadow &&
		std::equal(formats.begin(), formats.begin() + formatCount, rhs.formats.begin()) &&
		(artifact == rhs.artifact || (artifact->code == rhs.artifact->code && artifact->vertexCode == rhs.artifact->vertexCode));
}

size_t KGPUScene::MegaShaderHash::operator()(const MegaShaderKey& key) const
{
	uint64_t hash = key.artifact->contentHash;
	KHash::HashCombine(hash, key.doubleSided);
	for (uint32_t i = 0; i < key.formatCount; ++i)
		KHash::HashCombine(hash, key.formats[i]);
	KHash::HashCombine(hash, key.vtMask);
	KHash::HashCombine(hash, key.shading);
	KHash::HashCombine(hash, key.castShadow);
	return static_cast<size_t>(hash);
}

const KGPUScene::MegaShaderMap::value_type* KGPUScene::AcquireMegaShader(KSubMeshPtr subMesh, IKMaterialPtr material)
{
	const auto& formats = subMesh->GetVertexData()->vertexFormats;
	MegaShaderKey key;
	key.artifact = material->GetShaderArtifact();
	if (!key.artifact || formats.size() > key.formats.size()) return nullptr;
	key.formatCount = static_cast<uint32_t>(formats.size());
	std::copy(formats.begin(), formats.end(), key.formats.begin());
	key.doubleSided = material->IsDoubleSide();
	key.vtMask = material->GetTextureBinding()->GetVirtualTextureMask();
	key.shading = material->GetShadingMode();
	key.castShadow = material->GetDesc() && material->GetDesc()->castShadow;
	auto it = m_MegaShaderToIndex.find(key);
	if (it != m_MegaShaderToIndex.end())
	{
		++m_MegaShaders[it->second].refCount;
		return &*it;
	}
	else
	{
		m_DataDirtyBits |= MEGA_SHADER_DIRTY;
		const uint32_t index = (uint32_t)m_MegaShaders.size();

		const KVertexData* vertexData = subMesh->GetVertexData();
		const KShaderInformation::Constant* constantInfo = material->GetShadingInfo();

		MegaShaderItem newItem;
		newItem.refCount = 1;
		newItem.vsShader = material->GetVSGPUSceneShader(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
		newItem.fsShader = material->GetFSGPUSceneShader(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
		newItem.doubleSided = material->IsDoubleSide();
		for (uint32_t shadowType = 0; shadowType < 2; ++shadowType)
		{
			newItem.shadowVS[shadowType] = material->GetVSGPUSceneCSMShader(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()), shadowType != 0);
			newItem.shadowFS[shadowType] = material->GetFSGPUSceneCSMShader(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()), shadowType != 0);
		}
		if (!newItem.vsShader || !newItem.fsShader ||
			!newItem.vsShader->WaitForShaderModule() || !newItem.fsShader->WaitForShaderModule()) return nullptr;
		if (key.castShadow)
		{
			for (uint32_t shadowType = 0; shadowType < 2; ++shadowType)
			{
				if (!newItem.shadowVS[shadowType] || !newItem.shadowFS[shadowType] ||
					!newItem.shadowVS[shadowType]->WaitForShaderModule() ||
					!newItem.shadowFS[shadowType]->WaitForShaderModule()) return nullptr;
			}
		}
		newItem.hasVirtualTexture = key.vtMask != 0;
		newItem.parameterDataSize = constantInfo->size;
		newItem.parameterDataCount = 0;

		KRenderGlobal::RenderDevice->CreateStorageBuffer(newItem.parametersBuffer);
		KRenderGlobal::RenderDevice->CreateStorageBuffer(newItem.materialIndicesBuffer);
		KRenderGlobal::RenderDevice->CreateStorageBuffer(newItem.indirectDrawArgsBuffer);

		for (GPUSceneRenderStage stage : {GPUSCENE_RENDER_STAGE_BASEPASS_MAIN})
		{
			if (material->GetShadingMode() == MSM_TRANSRPANT)
			{
				continue;
			}
			IKPipelinePtr pipeline = nullptr;
			KRenderGlobal::RenderDevice->CreatePipeline(pipeline);

			pipeline->SetVertexBinding(nullptr, 0);
			pipeline->SetShader(ST_VERTEX, newItem.vsShader);

			pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
			pipeline->SetBlendEnable(false);
			pipeline->SetCullMode(material->IsDoubleSide() ? CM_NONE : CM_BACK);
			pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
			pipeline->SetPolygonMode(PM_FILL);
			pipeline->SetColorWrite(true, true, true, true);
			pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

			pipeline->SetShader(ST_FRAGMENT, newItem.fsShader);
			// TODO: Bind on need
			for (uint32_t vertexFormat = 0; vertexFormat < VF_SCENE_COUNT; ++vertexFormat)
			{
				pipeline->SetStorageBuffer(SHADER_BINDING_POINT_NORMAL_UV + vertexFormat, ST_VERTEX, m_MegaBuffer.vertexBuffers[vertexFormat]);
			}
			pipeline->SetStorageBuffer(SHADER_BINDING_INDEX, ST_VERTEX, m_MegaBuffer.indexBuffer);
			pipeline->SetStorageBuffer(SHADER_BINDING_MESH_STATE, ST_VERTEX, m_MegaBuffer.meshStateBuffer);

			pipeline->SetStorageBuffer(SHADER_BINDING_INSTANCE_DATA, ST_VERTEX, m_InstanceDataBuffer);
			pipeline->SetStorageBuffer(SHADER_BINDING_DRAWING_GROUP, ST_VERTEX, m_GroupDataBuffer);

			pipeline->SetStorageBuffer(SHADER_BINDING_MATERIAL_PARAMETER, ST_VERTEX | ST_FRAGMENT, newItem.parametersBuffer);
			pipeline->SetStorageBuffer(SHADER_BINDING_MATERIAL_INDEX, ST_FRAGMENT, newItem.materialIndicesBuffer);
			pipeline->SetStorageBuffer(SHADER_BINDING_MATERIAL_TEXTURE_BINDING, ST_FRAGMENT, m_MaterialTextureBindingBuffer);
			pipeline->SetStorageBuffer(SHADER_BINDING_MEGA_SHADER_STATE, ST_FRAGMENT, m_MegaShaderStateBuffer);

			IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
			pipeline->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_VERTEX | ST_FRAGMENT, cameraBuffer);

			IKUniformBufferPtr globalBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL);
			pipeline->SetConstantBuffer(SHADER_BINDING_GLOBAL, ST_FRAGMENT, globalBuffer);

			if (newItem.hasVirtualTexture)
			{
				pipeline->SetStorageBuffer(SHADER_BINDING_VIRTUAL_TEXTURE_DESCRIPTION, ST_FRAGMENT, KRenderGlobal::VirtualTextureManager.GetVirtualTextrueDescriptionBuffer());
				pipeline->SetStorageBuffer(SHADER_BINDING_VIRTUAL_TEXTURE_FEEDBACK_RESULT, ST_FRAGMENT, KRenderGlobal::VirtualTextureManager.GetVirtualTextureFeedbackBuffer());
				for (uint8_t i = 0; i < MAX_VIRTUAL_PHYSICAL_TEXTURE_BINDING; ++i)
				{
					uint32_t binding = SHADER_BINDING_TEXTURE8 + i;
					pipeline->SetSampler(binding, KRenderGlobal::VirtualTextureManager.GetPhysicalTextureFramebuffer(i), *KRenderGlobal::VirtualTextureManager.GetPhysicalTextureSampler(i), true);
				}
			}

			IKUniformBufferPtr virtualTextureBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VIRTUAL_TEXTURE_CONSTANT);
			pipeline->SetConstantBuffer(CBT_VIRTUAL_TEXTURE_CONSTANT, ST_FRAGMENT, virtualTextureBuffer);

			ASSERT_RESULT(pipeline->Init());

			newItem.darwPipelines[stage] = pipeline;
		}

		{
			IKComputePipelinePtr pipeline = nullptr;
			KRenderGlobal::RenderDevice->CreateComputePipeline(pipeline);
			pipeline->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, m_SceneStateBuffer, COMPUTE_RESOURCE_IN, true);
			pipeline->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_DATA, m_InstanceDataBuffer, COMPUTE_RESOURCE_IN, true);
			pipeline->BindStorageBuffer(GPUSCENE_BINDING_MESH_STATE, m_MegaBuffer.meshStateBuffer, COMPUTE_RESOURCE_IN, true);
			pipeline->BindStorageBuffer(GPUSCENE_BINDING_MEGA_SHADER_STATE, m_MegaShaderStateBuffer, COMPUTE_RESOURCE_IN, true);
			pipeline->BindStorageBuffer(GPUSCENE_BINDING_GROUP_DATA, m_GroupDataBuffer, COMPUTE_RESOURCE_IN, true);
			pipeline->BindStorageBuffer(GPUSCENE_BINDING_INDIRECT_DRAW_ARGS, newItem.indirectDrawArgsBuffer, COMPUTE_RESOURCE_OUT, true);
			pipeline->BindDynamicUniformBuffer(GPUSCENE_BINDING_OBJECT);
			pipeline->Init("gpuscene/calc_draw_args.comp", m_ComputeBindingEnv, KRenderGlobal::EnableAsyncShaderCompile);
			newItem.calcDrawArgsPipeline = pipeline;
		}

		m_MegaShaders.push_back(newItem);
		return &*m_MegaShaderToIndex.emplace(std::move(key), index).first;
	}
}

void KGPUScene::RemoveSubMesh(KSubMeshPtr subMesh)
{
	uint32_t removeIndex = -1;
	auto it = m_SubMeshToIndex.find(subMesh);
	if (it != m_SubMeshToIndex.end())
	{
		uint32_t index = it->second;
		m_SubMeshes[index].refCount -= 1;
		if (m_SubMeshes[index].refCount == 0)
		{
			m_SubMeshToIndex.erase(it);
			removeIndex = index;
		}
	}
	if (removeIndex != -1)
	{
		m_DataDirtyBits |= MEGA_BUFFER_DIRTY;
		if (removeIndex != m_SubMeshes.size() - 1)
		{
			m_SubMeshes[removeIndex] = std::move(m_SubMeshes.back());
			m_SubMeshToIndex.at(m_SubMeshes[removeIndex].subMesh) = removeIndex;
		}
		m_SubMeshes.pop_back();
	}
}

void KGPUScene::RemoveMaterial(IKMaterialPtr material)
{
	uint32_t removeIndex = -1;
	auto it = m_MaterialToIndex.find(material);
	if (it != m_MaterialToIndex.end())
	{
		uint32_t index = it->second;
		m_Materials[index].refCount -= 1;
		if (m_Materials[index].refCount == 0)
		{
			m_MaterialToIndex.erase(it);
			removeIndex = index;
		}
	}
	if (removeIndex != -1)
	{
		m_DataDirtyBits |= TEXTURE_BINDINGS_DIRTY;
		for (auto& pair : m_MaterialToIndex)
		{
			if (pair.second > removeIndex)
			{
				pair.second -= 1;
			}
		}
		m_Materials.erase(m_Materials.begin() + removeIndex);
	}
}

void KGPUScene::RemoveMegaShader(const MegaShaderKey& key)
{

	uint32_t removeIndex = -1;
	auto it = m_MegaShaderToIndex.find(key);
	if (it != m_MegaShaderToIndex.end())
	{
		uint32_t index = it->second;
		m_MegaShaders[index].refCount -= 1;
		if (m_MegaShaders[index].refCount == 0)
		{
			m_MegaShaderToIndex.erase(it);
			removeIndex = index;
		}
	}
	if (removeIndex != -1)
	{
		m_DataDirtyBits |= MEGA_SHADER_DIRTY;
		for (auto& pair : m_MegaShaderToIndex)
		{
			if (pair.second > removeIndex)
			{
				pair.second -= 1;
			}
		}

		MegaShaderItem& megaShader = m_MegaShaders[removeIndex];
		for (uint32_t i = 0; i < GPUSCENE_RENDER_STAGE_COUNT; ++i)
		{
			SAFE_UNINIT(megaShader.darwPipelines[i]);
		}
		SAFE_UNINIT(megaShader.parametersBuffer);
		SAFE_UNINIT(megaShader.materialIndicesBuffer);
		SAFE_UNINIT(megaShader.indirectDrawArgsBuffer);
		SAFE_UNINIT(megaShader.calcDrawArgsPipeline);

		m_MegaShaders.erase(m_MegaShaders.begin() + removeIndex);
	}
}

bool KGPUScene::AddEntity(IKEntity* entity, const KAABBBox& worldBound, const glm::mat4& transform, const std::vector<KMaterialSubMeshPtr>& subMeshes)
{
	if (entity && !GetEntity(entity))
	{
		SceneEntityPtr sceneEntity = CreateEntity(entity);
		sceneEntity->prevTransform = transform;
		sceneEntity->transform = transform;
		sceneEntity->subMeshes.reserve(subMeshes.size());
		for (size_t slot = 0; slot < subMeshes.size(); ++slot)
		{
			const auto& binding = subMeshes[slot];
			const auto base = binding->GetSubMesh();
			const auto material = binding->GetMaterial();
			const bool isOpaque = material && (material->GetShadingMode() == MSM_OPAQUE) &&
				(!material->GetDesc() || material->GetDesc()->domain == KMaterialDomain::Surface);
			const bool isTransparent = material && (material->GetShadingMode() == MSM_TRANSRPANT);
			const bool custom = material && material->GetDesc() && material->GetDesc()->domain == KMaterialDomain::Custom;
			if (!base || !material || (!isOpaque && !isTransparent && !custom) || !base->GetDrawElementCount())
			{
				continue;
			}
			EntitySubMesh esm{};
			esm.binding = binding;
			esm.slot = slot;
			esm.shaderGroup = isOpaque ? AcquireMegaShader(base, material.Get()) : nullptr;
			esm.hasMegaShader = esm.shaderGroup != nullptr;
			esm.localBound = binding->GetLocalBound();
			esm.worldBound = esm.localBound.IsDefault() ? esm.localBound.Transform(transform) : worldBound;
			sceneEntity->subMeshes.push_back(std::move(esm));
			CreateOrGetSubMeshIndex(base, true);
			if (sceneEntity->subMeshes.back().hasMegaShader)
			{
				for (const auto& lod : base->GetReducedLODs())
				{
					if (lod)
					{
						CreateOrGetSubMeshIndex(lod, true);
					}
				}
			}
			CreateOrGetMaterialIndex(material.Get(), true);
		}
		sceneEntity->worldBound = worldBound;
		m_DataDirtyBits |= INSTANCE_DIRTY;
		return true;
	}
	return false;
}

bool KGPUScene::TransformEntity(IKEntity* entity, const KAABBBox& worldBound, const glm::mat4& transform)
{
	if (entity)
	{
		SceneEntityPtr sceneEntity = GetEntity(entity);
		if (sceneEntity)
		{
			sceneEntity->prevTransform = transform;
			sceneEntity->transform = transform;
			sceneEntity->worldBound = worldBound;
			sceneEntity->transformDirty = true;
		}
		return true;
	}
	return false;
}

bool KGPUScene::RemoveEntity(IKEntity* entity)
{
	auto it = m_EntityMap.find(entity);
	if (it != m_EntityMap.end())
	{
		uint32_t index = it->second->index;
		assert(index < m_Entities.size());

		SceneEntityPtr sceneEntity = m_Entities[index];
		if (sceneEntity->isStatic)
		{
			KRenderGlobal::CascadedShadowMap.InvalidateStatic();
		}
		for (const auto& subMesh : sceneEntity->subMeshes)
		{
			const auto base = subMesh.binding->GetSubMesh();
			if (subMesh.hasMegaShader)
			{
				for (const auto& lod : base->GetReducedLODs())
				{
					if (lod)
					{
						RemoveSubMesh(lod);
					}
				}
			}
			const auto material = subMesh.binding->GetMaterial();
			RemoveSubMesh(base);
			RemoveMaterial(material.Get());
			if (subMesh.hasMegaShader)
			{
				RemoveMegaShader(subMesh.shaderGroup->first);
			}
		}

		for (uint32_t i = index + 1; i < m_Entities.size(); ++i)
		{
			--m_Entities[i]->index;
		}
		m_EntityMap.erase(it);
		m_Entities.erase(m_Entities.begin() + index);
		m_DataDirtyBits |= INSTANCE_DIRTY;
	}
	return true;
}

void KGPUScene::RebuildEntityDataIndex()
{
	for (MegaShaderItem& megaShader : m_MegaShaders)
	{
		megaShader.materialIndices.clear();
	}

	for (const auto& sceneEntity : m_Entities)
	{
		for (auto& subMesh : sceneEntity->subMeshes)
		{
			const auto base = subMesh.binding->GetSubMesh();
			const auto material = subMesh.binding->GetMaterial();
			subMesh.meshIndices[0] = CreateOrGetSubMeshIndex(base, false);
			for (uint32_t level = 1; level < KSubMesh::LOD_COUNT; ++level)
			{
				const auto& lod = subMesh.hasMegaShader ? base->GetReducedLODs()[level - 1] : KSubMeshPtr();
				subMesh.meshIndices[level] = lod ? CreateOrGetSubMeshIndex(lod, false) : subMesh.meshIndices[level - 1];
			}
			subMesh.materialIndex = CreateOrGetMaterialIndex(material.Get(), false);
			if (subMesh.hasMegaShader)
			{
				subMesh.megaShaderIndex = subMesh.shaderGroup->second;
				MegaShaderItem& megaShader = m_MegaShaders[subMesh.megaShaderIndex];
				subMesh.shaderDrawIndex = static_cast<uint32_t>(megaShader.materialIndices.size());
				megaShader.materialIndices.push_back(subMesh.materialIndex);
			}
			else
			{
				subMesh.megaShaderIndex = UINT32_MAX;
				subMesh.shaderDrawIndex = UINT32_MAX;
			}
		}
	}
}

void KGPUScene::RebuildMegaBuffer()
{
	++m_MegaBufferRebuilds;
	std::unordered_map<IKVertexBufferPtr, uint32_t> vertexBufferOffsets[VF_SCENE_COUNT];
	std::unordered_map<IKIndexBufferPtr, uint32_t> indexBufferOffsets;
	std::unordered_map<uint32_t, uint32_t> generatedIndexOffsets;
	uint64_t vertexBufferSizes[VF_SCENE_COUNT] = { 0 };
	uint64_t indexBufferSize = 0;

	// 每个源缓冲只复制一次，子网格保留各自的范围。
	for (SubMeshItem& item : m_SubMeshes)
	{
		const KVertexData* vertexData = item.subMesh->GetVertexData();
		item.vertexCount = vertexData->vertexCount;
		item.vertexFormatMask = 0;
		for (uint32_t f = 0; f < VF_SCENE_COUNT; ++f)
		{
			item.vertexBufferOffset[f] = 0;
		}
		KIndexData indexData;
		bool indexDraw = false;
		item.subMesh->GetIndexData(indexData, indexDraw);
		for (size_t index = 0; index < vertexData->vertexFormats.size(); ++index)
		{
			VertexFormat format = vertexData->vertexFormats[index];
			if (format < VF_SCENE_COUNT)
			{
				item.vertexFormatMask |= (1u << format);
			}
			IKVertexBufferPtr buffer = vertexData->vertexBuffers[index];
			const KVertexDefinition::VertexDetail& detail = KVertexDefinition::GetVertexDetail(format);
			auto inserted = vertexBufferOffsets[format].emplace(buffer, (uint32_t)vertexBufferSizes[format]);
			if (inserted.second)
			{
				vertexBufferSizes[format] += buffer->GetBufferSize();
			}
			ASSERT_RESULT(KInteger::FitsUInt32(vertexBufferSizes[format]));
			// 索引绘制沿用普通绘制的绝对顶点索引。
			uint64_t start = indexDraw ? 0 : uint64_t(vertexData->vertexStart) * detail.vertexSize;
			uint64_t size = uint64_t(vertexData->vertexCount) * detail.vertexSize;
			ASSERT_RESULT(start + size <= buffer->GetBufferSize());
			item.vertexBufferOffset[format] = inserted.first->second + (uint32_t)start;
		}

		if (indexDraw)
		{
			IKIndexBufferPtr buffer = indexData.indexBuffer;
			auto inserted = indexBufferOffsets.emplace(buffer, (uint32_t)indexBufferSize);
			if (inserted.second)
			{
				indexBufferSize += uint64_t(buffer->GetIndexCount()) * sizeof(uint32_t);
			}
			ASSERT_RESULT(uint64_t(indexData.indexStart) + indexData.indexCount <= buffer->GetIndexCount());
			item.indexBufferOffset = inserted.first->second + indexData.indexStart * sizeof(uint32_t);
			item.indexCount = indexData.indexCount;
		}
		else
		{
			// 顶点偏移已包含 vertexStart，索引从零开始生成。
			auto inserted = generatedIndexOffsets.emplace(item.vertexCount, (uint32_t)indexBufferSize);
			if (inserted.second)
			{
				indexBufferSize += uint64_t(item.vertexCount) * sizeof(uint32_t);
			}
			item.indexBufferOffset = inserted.first->second;
			item.indexCount = item.vertexCount;
		}
		ASSERT_RESULT(KInteger::FitsUInt32(indexBufferSize));
	}

	for (uint32_t format = 0; format < VF_SCENE_COUNT; ++format)
	{
		const IKStorageBufferPtr& dstBuffer = m_MegaBuffer.vertexBuffers[format];
		if (!vertexBufferSizes[format])
		{
			if (dstBuffer->GetBufferSize() != sizeof(uint32_t))
			{
				dstBuffer->UnInit();
				dstBuffer->InitMemory(sizeof(uint32_t), nullptr);
				dstBuffer->InitDevice(false, false);
			}
			continue;
		}
		const auto& offsets = vertexBufferOffsets[format];
		if (offsets.size() == 1 && dstBuffer->InitFromVertexBuffer(offsets.begin()->first))
		{
			continue;
		}

		dstBuffer->UnInit();
		dstBuffer->InitMemory(vertexBufferSizes[format], nullptr);
		dstBuffer->InitDevice(false, false);
		const KVertexDefinition::VertexDetail& detail = KVertexDefinition::GetVertexDetail((VertexFormat)format);
		dstBuffer->SetDebugName((std::string("GPUSceneVertexData_") + detail.name).c_str());

		void* pDstData = nullptr;
		ASSERT_RESULT(dstBuffer->Map(&pDstData, MA_WRITE_DISCARD));
		for (const auto& source : offsets)
		{
			const IKVertexBufferPtr& srcBuffer = source.first;
			void* pSrcData = nullptr;
			ASSERT_RESULT(srcBuffer->Map(&pSrcData, MA_READ_ONLY));
			memcpy(POINTER_OFFSET(pDstData, source.second), pSrcData, (size_t)srcBuffer->GetBufferSize());
			srcBuffer->UnMap();
		}
		dstBuffer->UnMap();
	}

	const IKStorageBufferPtr& dstBuffer = m_MegaBuffer.indexBuffer;
	if (dstBuffer->GetBufferSize() != indexBufferSize)
	{
		dstBuffer->UnInit();
		if (indexBufferSize)
		{
			dstBuffer->InitMemory(indexBufferSize, nullptr);
			dstBuffer->InitDevice(false, false);
			dstBuffer->SetDebugName("GPUSceneIndexData");
		}
	}
	if (!indexBufferSize)
	{
		return;
	}

	void* pDstData = nullptr;
	ASSERT_RESULT(dstBuffer->Map(&pDstData, MA_WRITE_DISCARD));
	for (const auto& source : indexBufferOffsets)
	{
		const IKIndexBufferPtr& srcBuffer = source.first;
		void* pSrcData = nullptr;
		ASSERT_RESULT(srcBuffer->Map(&pSrcData, MA_READ_ONLY));
		uint32_t* pDstIndices = static_cast<uint32_t*>(POINTER_OFFSET(pDstData, source.second));
		const uint32_t count = srcBuffer->GetIndexCount();
		if (srcBuffer->GetIndexType() == IT_16)
		{
			const uint16_t* pSrcIndices = static_cast<const uint16_t*>(pSrcData);
			for (uint32_t i = 0; i < count; ++i)
			{
				pDstIndices[i] = pSrcIndices[i];
			}
		}
		else
		{
			memcpy(pDstIndices, pSrcData, size_t(count) * sizeof(uint32_t));
		}
		srcBuffer->UnMap();
	}
	for (const auto& generated : generatedIndexOffsets)
	{
		uint32_t* pDstIndices = static_cast<uint32_t*>(POINTER_OFFSET(pDstData, generated.second));
		for (uint32_t i = 0; i < generated.first; ++i)
		{
			pDstIndices[i] = i;
		}
	}
	dstBuffer->UnMap();
}

void KGPUScene::RebuildMeshStateBuffer()
{
	m_MeshStates.clear();
	m_MeshStates.reserve(m_SubMeshes.size());

	for (SubMeshItem& subMeshItem : m_SubMeshes)
	{
		KAABBBox subMeshBound = subMeshItem.subMesh->GetBound();

		KGPUSceneMeshState newMeshState{};

		newMeshState.boundCenter = glm::vec4(subMeshBound.GetCenter(), 0);
		newMeshState.boundHalfExtend = glm::vec4(subMeshBound.GetExtend() * 0.5f, subMeshBound.IsDefault() ? 1.0f : 0.0f);

		newMeshState.miscs[KGPUSceneMeshState::INDEX_COUNT_INDEX] = subMeshItem.indexCount;
		newMeshState.miscs[KGPUSceneMeshState::VERTEX_COUNT_INDEX] = subMeshItem.vertexCount;
		newMeshState.miscs[KGPUSceneMeshState::INDEX_BUFFER_OFFSET] = subMeshItem.indexBufferOffset / sizeof(uint32_t);

		for (uint32_t i = 0; i < VF_SCENE_COUNT; ++i)
		{
			const KVertexDefinition::VertexDetail& detail = KVertexDefinition::GetVertexDetail((VertexFormat)i);
			newMeshState.miscs[KGPUSceneMeshState::VERTEX_BUFFER_OFFSET + i] = subMeshItem.vertexBufferOffset[i] / (uint32_t)detail.vertexSize;
		}
		newMeshState.miscs[KGPUSceneMeshState::VERTEX_FORMAT_MASK] = subMeshItem.vertexFormatMask;

		m_MeshStates.push_back(newMeshState);
	}

	m_MegaBuffer.meshStateBuffer->UnInit();
	const size_t meshStateCount = std::max<size_t>(1, m_MeshStates.size());
	m_MegaBuffer.meshStateBuffer->InitMemory(uint64_t(sizeof(KGPUSceneMeshState)) * meshStateCount, m_MeshStates.empty() ? nullptr : m_MeshStates.data());
	m_MegaBuffer.meshStateBuffer->InitDevice(false, false);
}

void KGPUScene::RebuildMegaShaderState()
{
	m_MegaShaderStateBuffer->UnInit();
	m_MegaShaderStateBuffer->InitMemory(uint64_t(sizeof(KGPUSceneMegaShaderState)) * std::max<size_t>(1, m_MegaShaders.size()), nullptr);
	m_MegaShaderStateBuffer->InitDevice(false, false, false);
}

bool KGPUScene::CanRebuildTextureBindings() const
{
	for (const MaterialItem& item : m_Materials)
	{
		if (!item.material->GetTextureBinding()->IsResourceReady())
		{
			return false;
		}
	}
	for (const MegaShaderItem& shader : m_MegaShaders)
	{
		if (!shader.vsShader || shader.vsShader->GetResourceState() != RS_DEVICE_LOADED ||
			!shader.fsShader || shader.fsShader->GetResourceState() != RS_DEVICE_LOADED)
		{
			return false;
		}
	}
	return true;
}

void KGPUScene::RebuildTextureBindings()
{
	std::map<std::pair<IKTexturePtr, IKSamplerPtr>, uint32_t> textureLocations;
	std::vector<IKFrameBufferPtr> images;
	std::vector<IKSamplerPtr> samplers;
	std::vector<KGPUSceneMaterialTextureBinding> materialBindings(m_Materials.size());
	m_MaterialRecords.clear();
	m_MaterialRecords.resize(m_Materials.size());

	for (size_t materialIndex = 0; materialIndex < m_Materials.size(); ++materialIndex)
	{
		const MaterialItem& materialItem = m_Materials[materialIndex];
		KGPUSceneMaterialTextureBinding& materialTextureBinding = materialBindings[materialIndex];
		KGPUSceneMaterialRecord& record = m_MaterialRecords[materialIndex];
		record.materialType = GPUSCENE_MATERIAL_PBR_METALLIC_ROUGHNESS;
		record.parameterIndex = static_cast<uint32_t>(materialIndex);
		record.textureBindingIndex = static_cast<uint32_t>(materialIndex);
		record.featureFlags = 0;
		record.shaderVariantID = 0;

		IKMaterialPtr material = materialItem.material;
		IKMaterialTextureBindingPtr textureBinding = material->GetTextureBinding();
		KMaterialStandardPBRView view;
		material->FillStandardPBRView(view);
		record.featureFlags |= uint32_t(view.normalEncoding) << GPUSCENE_MAT_NORMAL_ENCODING_SHIFT;
		if (view.isDoubleSided) record.featureFlags |= GPUSCENE_MAT_FLAG_DOUBLE_SIDED;
		if (view.isAlphaBlend) record.featureFlags |= GPUSCENE_MAT_FLAG_ALPHA_BLEND;
		if (view.IsAlphaMasked()) record.featureFlags |= GPUSCENE_MAT_FLAG_ALPHA_MASK;
		if (view.isSpecGloss)
		{
			record.materialType = GPUSCENE_MATERIAL_PBR_SPECULAR_GLOSSINESS;
			record.featureFlags |= GPUSCENE_MAT_FLAG_SPECULAR_GLOSSINESS;
		}

		// The existing 16-word ABI stores eight bindless indices followed by eight VT IDs.
		static_assert(MAX_MATERIAL_TEXTURE_BINDING == 2 * KMaterialLang::MaxTextures, "GPUScene binding stride");
		std::fill_n(materialTextureBinding.binding, MAX_MATERIAL_TEXTURE_BINDING, UINT32_MAX);
		for (uint32_t slotIndex = 0; slotIndex < KMaterialLang::MaxTextures; ++slotIndex)
		{
			IKTexturePtr texture;
			IKSamplerPtr sampler;
			auto assigned = textureBinding->GetTexture(slotIndex);
			if (assigned && assigned->GetResourceState() == RS_DEVICE_LOADED &&
				textureBinding->GetTextureForBinding(slotIndex, texture, sampler))
			{
				const bool isVirtual = textureBinding->GetIsVirtualTexture(slotIndex);
				if (isVirtual)
				{
					record.featureFlags |= GPUSCENE_MAT_FLAG_VIRTUAL_TEXTURE;
					auto* vt = static_cast<KVirtualTexture*>(textureBinding->GetVirtualTextureSoul(slotIndex));
					materialTextureBinding.binding[KMaterialLang::MaxTextures + slotIndex] = vt->GetVirtualID();
				}
				if (slotIndex < 8)
				{
					record.featureFlags |= (1u << slotIndex);
					if (!isVirtual && KPixelFormatHelper::IsSRGBFormat(texture->GetTextureFormat()))
					{
						record.featureFlags |= (1u << (8u + slotIndex));
					}
				}
				auto inserted = textureLocations.emplace(std::make_pair(texture, sampler), (uint32_t)images.size());
				if (inserted.second)
				{
					images.push_back(texture->GetFrameBuffer());
					samplers.push_back(sampler);
				}
				materialTextureBinding.binding[slotIndex] = inserted.first->second;
			}
		}
		// Preserve declaration order for raster shaders. RT consumes feature bits
		// in PBR order and uses five packed nibbles to find the actual bindings.
		const auto& slots = view.textureSlots;
		const uint8_t pbr[] = { slots.diffuse, slots.normal, slots.metalRoughnessOrSpecGloss, slots.emissive, slots.ao };
		const uint32_t flags = record.featureFlags;
		record.featureFlags &= ~0x1f1fu;
		for (uint32_t semantic = 0; semantic < ARRAY_SIZE(pbr); ++semantic)
		{
			const uint32_t slot = pbr[semantic];
			record.reserved[0] |= (slot & 15u) << (4u * semantic);
			if (slot < KMaterialLang::MaxTextures && !textureBinding->GetIsVirtualTexture(slot))
				record.featureFlags |= ((flags >> slot) & 0x101u) << semantic;
		}
	}

	if (images.empty())
	{
		KTextureRef texture;
		KSamplerRef sampler;
		KRenderGlobal::TextureManager.GetErrorTexture(texture);
		KRenderGlobal::SamplerManager.GetErrorSampler(sampler);
		images.push_back(texture->GetFrameBuffer());
		samplers.push_back(sampler.Get());
	}

	const uint64_t bindingBufferSize = sizeof(KGPUSceneMaterialTextureBinding) * std::max<size_t>(1, materialBindings.size());
	m_MaterialTextureBindingBuffer->UnInit();
	m_MaterialTextureBindingBuffer->InitMemory(bindingBufferSize, materialBindings.empty() ? nullptr : materialBindings.data());
	m_MaterialTextureBindingBuffer->InitDevice(false, false);

	const uint64_t recordBufferSize = sizeof(KGPUSceneMaterialRecord) * std::max<size_t>(1, m_MaterialRecords.size());
	m_MaterialRecordBuffer->UnInit();
	m_MaterialRecordBuffer->InitMemory(recordBufferSize, m_MaterialRecords.empty() ? nullptr : m_MaterialRecords.data());
	m_MaterialRecordBuffer->InitDevice(false, false);
	m_MaterialRecordBuffer->SetDebugName("GPUSceneMaterialRecord");

	const uint64_t globalParamBufferSize = sizeof(KGPUScenePBRMaterialParams) * std::max<size_t>(1, m_Materials.size());
	if (m_GlobalPBRMaterialParamBuffer->GetBufferSize() != globalParamBufferSize)
	{
		m_GlobalPBRMaterialParamBuffer->UnInit();
		m_GlobalPBRMaterialParamBuffer->InitMemory(globalParamBufferSize, nullptr);
		m_GlobalPBRMaterialParamBuffer->InitDevice(false, false, true);
		m_GlobalPBRMaterialParamBuffer->SetDebugName("GPUSceneGlobalPBRMaterialParams");
		m_MaterialParamsDirty = true;
	}

	for (MegaShaderItem& shader : m_MegaShaders)
	{
		const auto& textures = shader.fsShader->GetInformation().textures;
		const bool hasTextureTable = std::any_of(textures.begin(), textures.end(), [](const KShaderInformation::Texture& texture)
		{
			return texture.runtimeArray && texture.bindingIndex == SHADER_BINDING_TEXTURE0;
		});
		if (!hasTextureTable)
		{
			continue;
		}
		for (const IKPipelinePtr& pipeline : shader.darwPipelines)
		{
			if (pipeline)
			{
				pipeline->SetSamplers(SHADER_BINDING_TEXTURE0, images, samplers, true);
			}
		}
	}
	m_MaterialTextureImages = std::move(images);
	m_MaterialTextureSamplers = std::move(samplers);
}

void KGPUScene::RebuildInstance()
{
	static_assert(KSubMesh::LOD_COUNT == 3, "GPUScene InstanceLOD uvec4 packs exactly 3 LOD levels");

	size_t totalSubMeshes = 0;
	for (const SceneEntityPtr& entity : m_Entities)
	{
		totalSubMeshes += entity->subMeshes.size();
	}
	m_Instances.clear();
	m_Instances.reserve(totalSubMeshes);
	m_InstanceMetadatas.clear();
	m_InstanceMetadatas.reserve(totalSubMeshes);
	std::vector<glm::uvec4> instanceLODs;
	instanceLODs.reserve(totalSubMeshes);

	for (SceneEntityPtr entity : m_Entities)
	{
		KGPUSceneInstance newInstance;

		newInstance.prevTransform = entity->prevTransform;
		newInstance.transform = entity->transform;

		for (auto& subMesh : entity->subMeshes)
		{
			subMesh.instanceIndex = static_cast<uint32_t>(m_Instances.size());
			subMesh.worldBound = subMesh.localBound.IsDefault() ? subMesh.localBound.Transform(entity->transform) : entity->worldBound;

			newInstance.boundMin = glm::vec4(subMesh.worldBound.GetMin(), entity->isStatic ? 1.0f : 0.0f);
			newInstance.boundMax = glm::vec4(subMesh.worldBound.GetMax(), 0);
			newInstance.miscs[KGPUSceneInstance::ENEITY_INDEX] = entity->index;
			newInstance.miscs[KGPUSceneInstance::SUBMESH_INDEX] = subMesh.meshIndices[0];
			newInstance.miscs[KGPUSceneInstance::MEGA_SHADER_INDEX] = subMesh.megaShaderIndex;
			newInstance.miscs[KGPUSceneInstance::SHADER_DRAW_INDEX] = subMesh.shaderDrawIndex;
			m_Instances.push_back(newInstance);

			const bool hasReduced = (subMesh.meshIndices[1] != subMesh.meshIndices[0]) || (subMesh.meshIndices[2] != subMesh.meshIndices[0]);
			instanceLODs.emplace_back(subMesh.meshIndices[0], subMesh.meshIndices[1], subMesh.meshIndices[2], hasReduced ? 1u : 0u);

			KGPUSceneInstanceMetadata metadata;
			metadata.materialID = subMesh.materialIndex;
			metadata.lod0MeshStateIndex = subMesh.meshIndices[0];
			metadata.entityIndex = entity->index;
			metadata.subMeshSlot = static_cast<uint32_t>(subMesh.slot);
			m_InstanceMetadatas.push_back(metadata);
		}
		entity->transformDirty = false;
	}
	m_InstancesDirty = true;
	m_UploadSnapshot.reset();
	m_LastInstanceUploadFrame = UINT64_MAX;

	size_t instanceBufferCount = std::max((size_t)GPUSCENE_GROUP_SIZE,
		(size_t)KMath::SmallestPowerOf2GreaterEqualThan(m_Instances.size()));
	if (m_InstanceDataBuffer->GetBufferSize() < uint64_t(instanceBufferCount) * sizeof(KGPUSceneInstance))
	{
		m_InstanceDataBuffer->UnInit();
		m_InstanceDataBuffer->InitMemory(uint64_t(instanceBufferCount) * sizeof(KGPUSceneInstance), nullptr);
		m_InstanceDataBuffer->InitDevice(false, false, false);
	}

	if (m_InstanceLODBuffer->GetBufferSize() < uint64_t(instanceBufferCount) * sizeof(glm::uvec4))
	{
		m_InstanceLODBuffer->UnInit();
		m_InstanceLODBuffer->InitMemory(uint64_t(instanceBufferCount) * sizeof(glm::uvec4), nullptr);
		m_InstanceLODBuffer->InitDevice(false, false, true);
		m_InstanceLODBuffer->SetDebugName("GPUSceneInstanceLOD");
	}
	if (!instanceLODs.empty())
	{
		m_InstanceLODBuffer->Write(instanceLODs.data(), 0, instanceLODs.size() * sizeof(glm::uvec4));
	}

	if (m_InstanceSelectedMeshBuffer->GetBufferSize() < uint64_t(instanceBufferCount) * sizeof(uint32_t))
	{
		m_InstanceSelectedMeshBuffer->UnInit();
		m_InstanceSelectedMeshBuffer->InitMemory(uint64_t(instanceBufferCount) * sizeof(uint32_t), nullptr);
		m_InstanceSelectedMeshBuffer->InitDevice(false, false, false);
		m_InstanceSelectedMeshBuffer->SetDebugName("GPUSceneInstanceSelectedMesh");
	}

	std::vector<uint32_t> initLodHistory(instanceBufferCount, KSubMesh::LOD_COUNT);
	if (m_InstanceLODHistoryBuffer->GetBufferSize() < uint64_t(instanceBufferCount) * sizeof(uint32_t))
	{
		m_InstanceLODHistoryBuffer->UnInit();
		m_InstanceLODHistoryBuffer->InitMemory(uint64_t(instanceBufferCount) * sizeof(uint32_t), initLodHistory.data());
		m_InstanceLODHistoryBuffer->InitDevice(false, false, true);
		m_InstanceLODHistoryBuffer->SetDebugName("GPUSceneInstanceLODHistory");
	}
	else if (!m_Instances.empty())
	{
		m_InstanceLODHistoryBuffer->Write(initLodHistory.data(), 0, m_Instances.size() * sizeof(uint32_t));
	}

	if (m_InstanceMetadataBuffer->GetBufferSize() < uint64_t(instanceBufferCount) * sizeof(KGPUSceneInstanceMetadata))
	{
		m_InstanceMetadataBuffer->UnInit();
		m_InstanceMetadataBuffer->InitMemory(uint64_t(instanceBufferCount) * sizeof(KGPUSceneInstanceMetadata), nullptr);
		m_InstanceMetadataBuffer->InitDevice(false, false);
		m_InstanceMetadataBuffer->SetDebugName("GPUSceneInstanceMetadata");
	}
	if (!m_InstanceMetadatas.empty())
	{
		m_InstanceMetadataBuffer->Write(m_InstanceMetadatas.data(), 0, m_InstanceMetadatas.size() * sizeof(KGPUSceneInstanceMetadata));
	}

	if (m_GroupDataBuffer->GetBufferSize() < uint64_t(instanceBufferCount) * sizeof(glm::uvec2))
	{
		m_GroupDataBuffer->UnInit();
		m_GroupDataBuffer->InitMemory(uint64_t(instanceBufferCount) * sizeof(glm::uvec2), nullptr);
		m_GroupDataBuffer->InitDevice(false, false, false);
	}

	if (m_InstanceCullResultBuffer->GetBufferSize() < uint64_t(instanceBufferCount) * sizeof(uint32_t))
	{
		m_InstanceCullResultBuffer->UnInit();
		m_InstanceCullResultBuffer->InitMemory(uint64_t(instanceBufferCount) * sizeof(uint32_t), nullptr);
		m_InstanceCullResultBuffer->InitDevice(false, false, false);
	}
}

void KGPUScene::RebuildMegaShaderBuffer()
{
	for (MegaShaderItem& shaderItem : m_MegaShaders)
	{
		if (shaderItem.parameterDataCount < shaderItem.refCount)
		{
			shaderItem.parameterDataCount = KMath::SmallestPowerOf2GreaterEqualThan(shaderItem.refCount);
			shaderItem.parametersBuffer->UnInit();
			shaderItem.parametersBuffer->InitMemory(uint64_t(shaderItem.parameterDataSize) * shaderItem.parameterDataCount, nullptr);
			shaderItem.parametersBuffer->InitDevice(false, false, true);
			shaderItem.materialIndicesBuffer->UnInit();
			shaderItem.materialIndicesBuffer->InitMemory(uint64_t(sizeof(uint32_t)) * shaderItem.parameterDataCount, nullptr);
			shaderItem.materialIndicesBuffer->InitDevice(false, false);
			m_MaterialParamsDirty = true;
		}
		const uint32_t requiredDrawArgs = std::max<uint32_t>(
			GPUSCENE_GROUP_SIZE,
			KMath::DivideAndRoundUp(shaderItem.refCount, uint32_t(GPUSCENE_GROUP_SIZE)) * GPUSCENE_GROUP_SIZE);
		if (shaderItem.drawArgsDataCount < requiredDrawArgs)
		{
			shaderItem.drawArgsDataCount = requiredDrawArgs;
			shaderItem.indirectDrawArgsBuffer->UnInit();
			shaderItem.indirectDrawArgsBuffer->InitMemory(uint64_t(sizeof(uint32_t)) * 4 * shaderItem.drawArgsDataCount, nullptr);
			shaderItem.indirectDrawArgsBuffer->InitDevice(true, false, false);
		}

		shaderItem.materialIndicesBuffer->Write(shaderItem.materialIndices.data(), 0, shaderItem.materialIndices.size() * sizeof(uint32_t));

		shaderItem.parametersBuffer->SetDebugName("KGPUSceneShaderParameter");
		shaderItem.materialIndicesBuffer->SetDebugName("KGPUSceneShaderMaterialIndices");
		shaderItem.indirectDrawArgsBuffer->SetDebugName("KGPUSceneIndirectDrawArgs");
	}
}

void KGPUScene::OnSceneChanged(EntitySceneOp op, IKEntity* entity)
{
	if (op == ESO_ADD)
	{
		KRenderComponent* renderComponent = nullptr;
		KTransformComponent* transformComponent = nullptr;
		if (!entity || !entity->GetComponent(CT_RENDER, &renderComponent) || !renderComponent ||
			!entity->GetComponent(CT_TRANSFORM, &transformComponent) || !transformComponent)
		{
			return;
		}
		const glm::mat4& transform = transformComponent->GetFinal_RenderThread();
		renderComponent->RegisterCallback(&m_OnRenderComponentChangedFunc);
		const std::vector<KMaterialSubMeshPtr>& subMeshes = renderComponent->GetMaterialSubMeshs();
		if (subMeshes.size() > 0)
		{
			KAABBBox worldBound;
			entity->GetBound(worldBound);
			AddEntity(entity, worldBound, transform, subMeshes);
		}
	}
	if (op == ESO_REMOVE)
	{
		IKRenderComponent* renderComponent = nullptr;
		if (entity && entity->GetComponent(CT_RENDER, &renderComponent))
		{
			renderComponent->UnRegisterCallback(&m_OnRenderComponentChangedFunc);
		}
		RemoveEntity(entity);
	}
	else if (op == ESO_TRANSFORM)
	{
		KTransformComponent* transformComponent = nullptr;
		if (!entity || !entity->HasComponent(CT_RENDER) || !entity->GetComponent(CT_TRANSFORM, &transformComponent) || !transformComponent)
		{
			return;
		}
		const glm::mat4& transform = transformComponent->GetFinal_RenderThread();
		KAABBBox worldBound;
		entity->GetBound(worldBound);
		TransformEntity(entity, worldBound, transform);
	}
}

void KGPUScene::OnRenderComponentChanged(IKRenderComponent* renderComponent, bool init)
{
	IKEntity* entity = renderComponent->GetEntityHandle();
	if (!entity)
	{
		return;
	}
	if (init)
	{
		OnSceneChanged(ESO_ADD, entity);
	}
	else
	{
		RemoveEntity(entity);
	}
}

void KGPUScene::InitializeBuffers()
{
	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_SceneStateBuffer);
	m_SceneStateBuffer->InitMemory(sizeof(KGPUSceneState), nullptr);
	m_SceneStateBuffer->InitDevice(false, false, false);
	m_SceneStateBuffer->SetDebugName("GPUSceneStateData");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_InstanceDataBuffer);
	m_InstanceDataBuffer->InitMemory(sizeof(KGPUSceneInstance), nullptr);
	m_InstanceDataBuffer->InitDevice(false, false, false);
	m_InstanceDataBuffer->SetDebugName("GPUSceneInstanceData");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_InstanceLODBuffer);
	m_InstanceLODBuffer->InitMemory(sizeof(glm::uvec4), nullptr);
	m_InstanceLODBuffer->InitDevice(false, false, true);
	m_InstanceLODBuffer->SetDebugName("GPUSceneInstanceLOD");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_InstanceSelectedMeshBuffer);
	m_InstanceSelectedMeshBuffer->InitMemory(sizeof(uint32_t), nullptr);
	m_InstanceSelectedMeshBuffer->InitDevice(false, false, false);
	m_InstanceSelectedMeshBuffer->SetDebugName("GPUSceneInstanceSelectedMesh");

	const uint32_t initLodVal = KSubMesh::LOD_COUNT;
	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_InstanceLODHistoryBuffer);
	m_InstanceLODHistoryBuffer->InitMemory(sizeof(uint32_t), &initLodVal);
	m_InstanceLODHistoryBuffer->InitDevice(false, false, true);
	m_InstanceLODHistoryBuffer->SetDebugName("GPUSceneInstanceLODHistory");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_InstanceMetadataBuffer);
	m_InstanceMetadataBuffer->InitMemory(sizeof(KGPUSceneInstanceMetadata), nullptr);
	m_InstanceMetadataBuffer->InitDevice(false, false);
	m_InstanceMetadataBuffer->SetDebugName("GPUSceneInstanceMetadata");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_GroupDataBuffer);
	m_GroupDataBuffer->InitMemory(sizeof(glm::uvec2), nullptr);
	m_GroupDataBuffer->InitDevice(false, false, false);
	m_GroupDataBuffer->SetDebugName("GPUSceneGroupData");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_DispatchArgsBuffer);
	m_DispatchArgsBuffer->InitMemory(sizeof(uint32_t) * 4, nullptr);
	m_DispatchArgsBuffer->InitDevice(true, false, false);
	m_DispatchArgsBuffer->SetDebugName("GPUSceneIndirectDispatchArgs");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_InstanceCullResultBuffer);
	m_InstanceCullResultBuffer->InitMemory(sizeof(uint32_t), nullptr);
	m_InstanceCullResultBuffer->InitDevice(false, false, false);
	m_InstanceCullResultBuffer->SetDebugName("GPUSceneInstanceCullResult");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_MegaShaderStateBuffer);
	m_MegaShaderStateBuffer->InitMemory(sizeof(KGPUSceneMegaShaderState), nullptr);
	m_MegaShaderStateBuffer->InitDevice(false, false, false);
	m_MegaShaderStateBuffer->SetDebugName("GPUSceneMegaShaderState");

	for (uint32_t vertexFormat = 0; vertexFormat < VF_SCENE_COUNT; ++vertexFormat)
	{
		const KVertexDefinition::VertexDetail& detail = KVertexDefinition::GetVertexDetail((VertexFormat)vertexFormat);
		KRenderGlobal::RenderDevice->CreateStorageBuffer(m_MegaBuffer.vertexBuffers[vertexFormat]);
		m_MegaBuffer.vertexBuffers[vertexFormat]->InitMemory(detail.vertexSize, nullptr);
		m_MegaBuffer.vertexBuffers[vertexFormat]->InitDevice(false, false);
		m_MegaBuffer.vertexBuffers[vertexFormat]->SetDebugName((std::string("GPUSceneVertexData_") + detail.name).c_str());
	}

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_MegaBuffer.indexBuffer);
	m_MegaBuffer.indexBuffer->InitMemory(sizeof(uint32_t), nullptr);
	m_MegaBuffer.indexBuffer->InitDevice(false, false);
	m_MegaBuffer.indexBuffer->SetDebugName("GPUSceneIndexData");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_MegaBuffer.meshStateBuffer);
	m_MegaBuffer.meshStateBuffer->InitMemory(sizeof(KGPUSceneMeshState), nullptr);
	m_MegaBuffer.meshStateBuffer->InitDevice(false, false);
	m_MegaBuffer.meshStateBuffer->SetDebugName("GPUSceneMeshState");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_MaterialTextureBindingBuffer);
	m_MaterialTextureBindingBuffer->InitMemory(sizeof(KGPUSceneMaterialTextureBinding), nullptr);
	m_MaterialTextureBindingBuffer->InitDevice(false, false);
	m_MaterialTextureBindingBuffer->SetDebugName("GPUSceneMaterialTextureBinding");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_MaterialRecordBuffer);
	m_MaterialRecordBuffer->InitMemory(sizeof(KGPUSceneMaterialRecord), nullptr);
	m_MaterialRecordBuffer->InitDevice(false, false);
	m_MaterialRecordBuffer->SetDebugName("GPUSceneMaterialRecord");

	KRenderGlobal::RenderDevice->CreateStorageBuffer(m_GlobalPBRMaterialParamBuffer);
	m_GlobalPBRMaterialParamBuffer->InitMemory(sizeof(KGPUScenePBRMaterialParams), nullptr);
	m_GlobalPBRMaterialParamBuffer->InitDevice(false, false, true);
	m_GlobalPBRMaterialParamBuffer->SetDebugName("GPUSceneGlobalPBRMaterialParams");
}

void KGPUScene::InitializePipelines()
{
	KRenderGlobal::RenderDevice->CreateComputePipeline(m_InitStatePipeline);
	m_InitStatePipeline->BindDynamicUniformBuffer(GPUSCENE_BINDING_OBJECT);
	m_InitStatePipeline->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, m_SceneStateBuffer, COMPUTE_RESOURCE_OUT, true);
	m_InitStatePipeline->BindStorageBuffer(GPUSCENE_BINDING_MEGA_SHADER_STATE, m_MegaShaderStateBuffer, COMPUTE_RESOURCE_OUT, true);
	m_InitStatePipeline->BindStorageBuffer(GPUSCENE_BINDING_INDIRECT_DISPATCH_ARGS, m_DispatchArgsBuffer, COMPUTE_RESOURCE_OUT, true);
	m_InitStatePipeline->Init("gpuscene/init_state.comp", m_ComputeBindingEnv, KRenderGlobal::EnableAsyncShaderCompile);

	KRenderGlobal::RenderDevice->CreateComputePipeline(m_InstanceCullPipeline);
	m_InstanceCullPipeline->BindDynamicUniformBuffer(GPUSCENE_BINDING_OBJECT);
	m_InstanceCullPipeline->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, m_SceneStateBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	m_InstanceCullPipeline->BindStorageBuffer(GPUSCENE_BINDING_MESH_STATE, m_MegaBuffer.meshStateBuffer, COMPUTE_RESOURCE_IN, true);
	m_InstanceCullPipeline->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_DATA, m_InstanceDataBuffer, COMPUTE_RESOURCE_IN, true);
	m_InstanceCullPipeline->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_LOD, m_InstanceLODBuffer, COMPUTE_RESOURCE_IN, true);
	m_InstanceCullPipeline->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_SELECTED_MESH, m_InstanceSelectedMeshBuffer, COMPUTE_RESOURCE_OUT, true);
	m_InstanceCullPipeline->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_LOD_HISTORY, m_InstanceLODHistoryBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	if (KRenderGlobal::HiZBuffer.GetMaxBuffer() && KRenderGlobal::HiZBuffer.GetMaxBuffer()->GetFrameBuffer() && KRenderGlobal::HiZBuffer.GetHiZSampler())
	{
		m_BoundHiZBuffer = KRenderGlobal::HiZBuffer.GetMaxBuffer()->GetFrameBuffer();
		m_BoundHiZSampler = KRenderGlobal::HiZBuffer.GetHiZSampler();
		m_InstanceCullPipeline->BindSampler(GPUSCENE_BINDING_HIZ, m_BoundHiZBuffer, m_BoundHiZSampler, true);
	}
	else
	{
		KTextureRef fallbackTex;
		KSamplerRef fallbackSamp;
		KRenderGlobal::TextureManager.GetWhiteTexture(fallbackTex);
		KRenderGlobal::SamplerManager.GetErrorSampler(fallbackSamp);
		m_BoundHiZBuffer = nullptr;
		m_BoundHiZSampler = nullptr;
		if (fallbackTex && fallbackSamp)
		{
			m_InstanceCullPipeline->BindSampler(GPUSCENE_BINDING_HIZ, fallbackTex->GetFrameBuffer(), *fallbackSamp, true);
		}
	}
	m_InstanceCullPipeline->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_CULL_RESULT, m_InstanceCullResultBuffer, COMPUTE_RESOURCE_OUT, true);
	m_InstanceCullPipeline->BindStorageBuffer(GPUSCENE_BINDING_INDIRECT_DISPATCH_ARGS, m_DispatchArgsBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	m_InstanceCullPipeline->BindStorageBuffer(GPUSCENE_BINDING_MEGA_SHADER_STATE, m_MegaShaderStateBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	m_InstanceCullPipeline->Init("gpuscene/instance_cull.comp", m_ComputeBindingEnv, KRenderGlobal::EnableAsyncShaderCompile);

	KRenderGlobal::RenderDevice->CreateComputePipeline(m_CalcDispatchArgsPipeline);
	m_CalcDispatchArgsPipeline->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, m_SceneStateBuffer, COMPUTE_RESOURCE_IN, true);
	m_CalcDispatchArgsPipeline->BindStorageBuffer(GPUSCENE_BINDING_INDIRECT_DISPATCH_ARGS, m_DispatchArgsBuffer, COMPUTE_RESOURCE_OUT, true);
	m_CalcDispatchArgsPipeline->Init("gpuscene/calc_dispatch_args.comp", m_ComputeBindingEnv, KRenderGlobal::EnableAsyncShaderCompile);

	KRenderGlobal::RenderDevice->CreateComputePipeline(m_GroupAllocatePipeline);
	m_GroupAllocatePipeline->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, m_SceneStateBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	m_GroupAllocatePipeline->BindStorageBuffer(GPUSCENE_BINDING_MEGA_SHADER_STATE, m_MegaShaderStateBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	m_GroupAllocatePipeline->Init("gpuscene/group_allocate.comp", m_ComputeBindingEnv, KRenderGlobal::EnableAsyncShaderCompile);

	KRenderGlobal::RenderDevice->CreateComputePipeline(m_GroupScatterPipeline);
	m_GroupScatterPipeline->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, m_SceneStateBuffer, COMPUTE_RESOURCE_IN, true);
	m_GroupScatterPipeline->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_DATA, m_InstanceDataBuffer, COMPUTE_RESOURCE_IN, true);
	m_GroupScatterPipeline->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_SELECTED_MESH, m_InstanceSelectedMeshBuffer, COMPUTE_RESOURCE_IN, true);
	m_GroupScatterPipeline->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_CULL_RESULT, m_InstanceCullResultBuffer, COMPUTE_RESOURCE_IN, true);
	m_GroupScatterPipeline->BindStorageBuffer(GPUSCENE_BINDING_MEGA_SHADER_STATE, m_MegaShaderStateBuffer, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	m_GroupScatterPipeline->BindStorageBuffer(GPUSCENE_BINDING_GROUP_DATA, m_GroupDataBuffer, COMPUTE_RESOURCE_OUT, true);
	m_GroupScatterPipeline->Init("gpuscene/group_scatter.comp", m_ComputeBindingEnv, KRenderGlobal::EnableAsyncShaderCompile);
}

bool KGPUScene::Init(IKRenderScene* scene)
{
	UnInit();
	if (scene)
	{
		InitializeBuffers();
		InitializePipelines();

		m_Scene = scene;

		m_Scene->RegisterEntityObserver(&m_OnSceneChangedFunc);
	}
	return true;
}

bool KGPUScene::UnInit()
{
	UnInitShadowDrawSets();
	m_MaterialTextureImages.clear();
	m_MaterialTextureSamplers.clear();
	if (m_Scene)
	{
		m_Scene->UnRegisterEntityObserver(&m_OnSceneChangedFunc);
		KRenderUtil::UnRegisterRenderComponentCallback(&m_OnRenderComponentChangedFunc);
		m_Scene = nullptr;
	}

	m_SubMeshes.clear();
	m_SubMeshToIndex.clear();

	m_Materials.clear();
	m_MaterialToIndex.clear();

	for (MegaShaderItem& megaShader : m_MegaShaders)
	{
		for (uint32_t i = 0; i < GPUSCENE_RENDER_STAGE_COUNT; ++i)
		{
			SAFE_UNINIT(megaShader.darwPipelines[i]);
		}
		SAFE_UNINIT(megaShader.parametersBuffer);
		SAFE_UNINIT(megaShader.materialIndicesBuffer);
		SAFE_UNINIT(megaShader.indirectDrawArgsBuffer);
		SAFE_UNINIT(megaShader.calcDrawArgsPipeline);
	}

	m_MegaShaders.clear();
	m_MegaShaderToIndex.clear();

	m_EntityMap.clear();
	m_Entities.clear();
	m_Instances.clear();
	m_InstanceMetadatas.clear();
	m_MeshStates.clear();
	m_MaterialRecords.clear();

	m_DataDirtyBits = 0;
	m_MegaBufferRebuilds = 0;
	m_SnapshotRevision = 0;
	m_LastUploadedMaterialRevision = UINT64_MAX;
	m_MaterialParamsDirty = true;
	m_InstancesDirty = true;
	m_UploadSnapshot.reset();
	m_LastInstanceUploadFrame = UINT64_MAX;
	m_HasBasePassDrawArgs = false;

	for (uint32_t i = 0; i < VF_SCENE_COUNT; ++i)
	{
		SAFE_UNINIT(m_MegaBuffer.vertexBuffers[i]);
	}
	SAFE_UNINIT(m_MegaBuffer.indexBuffer);
	SAFE_UNINIT(m_MegaBuffer.meshStateBuffer);

	SAFE_UNINIT(m_MaterialTextureBindingBuffer);
	SAFE_UNINIT(m_MaterialRecordBuffer);
	SAFE_UNINIT(m_GlobalPBRMaterialParamBuffer);

	SAFE_UNINIT(m_SceneStateBuffer);
	SAFE_UNINIT(m_InstanceDataBuffer);
	SAFE_UNINIT(m_InstanceLODBuffer);
	SAFE_UNINIT(m_InstanceSelectedMeshBuffer);
	SAFE_UNINIT(m_InstanceLODHistoryBuffer);
	SAFE_UNINIT(m_InstanceMetadataBuffer);
	SAFE_UNINIT(m_GroupDataBuffer);
	SAFE_UNINIT(m_DispatchArgsBuffer);
	SAFE_UNINIT(m_InstanceCullResultBuffer);
	SAFE_UNINIT(m_MegaShaderStateBuffer);
	m_BoundHiZBuffer = nullptr;
	m_BoundHiZSampler = nullptr;
	m_HasPrevHiZCam = false;

	SAFE_UNINIT(m_InitStatePipeline);
	SAFE_UNINIT(m_InstanceCullPipeline);
	SAFE_UNINIT(m_CalcDispatchArgsPipeline);
	SAFE_UNINIT(m_GroupAllocatePipeline);
	SAFE_UNINIT(m_GroupScatterPipeline);

	return true;
}

void KGPUScene::ReleaseEmptyResources()
{
	if (!m_Scene || !m_Entities.empty() || !m_SubMeshes.empty())
	{
		return;
	}

	UnInitShadowDrawSets();
	m_UploadSnapshot.reset();
	m_Instances.clear();
	m_Instances.shrink_to_fit();
	m_InstanceMetadatas.clear();
	m_InstanceMetadatas.shrink_to_fit();
	m_MeshStates.clear();
	m_MeshStates.shrink_to_fit();
	m_MaterialRecords.clear();
	m_MaterialRecords.shrink_to_fit();

	for (uint32_t vertexFormat = 0; vertexFormat < VF_SCENE_COUNT; ++vertexFormat)
	{
		if (m_MegaBuffer.vertexBuffers[vertexFormat])
		{
			const KVertexDefinition::VertexDetail& detail = KVertexDefinition::GetVertexDetail((VertexFormat)vertexFormat);
			m_MegaBuffer.vertexBuffers[vertexFormat]->UnInit();
			m_MegaBuffer.vertexBuffers[vertexFormat]->InitMemory(detail.vertexSize, nullptr);
			m_MegaBuffer.vertexBuffers[vertexFormat]->InitDevice(false, false);
			m_MegaBuffer.vertexBuffers[vertexFormat]->SetDebugName((std::string("GPUSceneVertexData_") + detail.name).c_str());
		}
	}

	if (m_MegaBuffer.indexBuffer)
	{
		m_MegaBuffer.indexBuffer->UnInit();
		m_MegaBuffer.indexBuffer->InitMemory(sizeof(uint32_t), nullptr);
		m_MegaBuffer.indexBuffer->InitDevice(false, false);
		m_MegaBuffer.indexBuffer->SetDebugName("GPUSceneIndexData");
	}

	if (m_MegaBuffer.meshStateBuffer)
	{
		m_MegaBuffer.meshStateBuffer->UnInit();
		m_MegaBuffer.meshStateBuffer->InitMemory(sizeof(KGPUSceneMeshState), nullptr);
		m_MegaBuffer.meshStateBuffer->InitDevice(false, false);
		m_MegaBuffer.meshStateBuffer->SetDebugName("GPUSceneMeshState");
	}

	if (m_MegaShaderStateBuffer)
	{
		m_MegaShaderStateBuffer->UnInit();
		m_MegaShaderStateBuffer->InitMemory(sizeof(KGPUSceneMegaShaderState), nullptr);
		m_MegaShaderStateBuffer->InitDevice(false, false, false);
		m_MegaShaderStateBuffer->SetDebugName("GPUSceneMegaShaderState");
	}

	if (m_InstanceDataBuffer && m_InstanceDataBuffer->GetBufferSize() > sizeof(KGPUSceneInstance))
	{
		m_InstanceDataBuffer->UnInit();
		m_InstanceDataBuffer->InitMemory(sizeof(KGPUSceneInstance), nullptr);
		m_InstanceDataBuffer->InitDevice(false, false, false);
		m_InstanceDataBuffer->SetDebugName("GPUSceneInstanceData");
	}

	if (m_InstanceLODBuffer && m_InstanceLODBuffer->GetBufferSize() > sizeof(glm::uvec4))
	{
		m_InstanceLODBuffer->UnInit();
		m_InstanceLODBuffer->InitMemory(sizeof(glm::uvec4), nullptr);
		m_InstanceLODBuffer->InitDevice(false, false, true);
		m_InstanceLODBuffer->SetDebugName("GPUSceneInstanceLOD");
	}

	if (m_InstanceSelectedMeshBuffer && m_InstanceSelectedMeshBuffer->GetBufferSize() > sizeof(uint32_t))
	{
		m_InstanceSelectedMeshBuffer->UnInit();
		m_InstanceSelectedMeshBuffer->InitMemory(sizeof(uint32_t), nullptr);
		m_InstanceSelectedMeshBuffer->InitDevice(false, false, false);
		m_InstanceSelectedMeshBuffer->SetDebugName("GPUSceneInstanceSelectedMesh");
	}

	if (m_InstanceLODHistoryBuffer && m_InstanceLODHistoryBuffer->GetBufferSize() > sizeof(uint32_t))
	{
		const uint32_t initLodVal = KSubMesh::LOD_COUNT;
		m_InstanceLODHistoryBuffer->UnInit();
		m_InstanceLODHistoryBuffer->InitMemory(sizeof(uint32_t), &initLodVal);
		m_InstanceLODHistoryBuffer->InitDevice(false, false, true);
		m_InstanceLODHistoryBuffer->SetDebugName("GPUSceneInstanceLODHistory");
	}

	if (m_InstanceMetadataBuffer && m_InstanceMetadataBuffer->GetBufferSize() > sizeof(KGPUSceneInstanceMetadata))
	{
		m_InstanceMetadataBuffer->UnInit();
		m_InstanceMetadataBuffer->InitMemory(sizeof(KGPUSceneInstanceMetadata), nullptr);
		m_InstanceMetadataBuffer->InitDevice(false, false);
		m_InstanceMetadataBuffer->SetDebugName("GPUSceneInstanceMetadata");
	}

	if (m_GroupDataBuffer && m_GroupDataBuffer->GetBufferSize() > sizeof(glm::uvec2))
	{
		m_GroupDataBuffer->UnInit();
		m_GroupDataBuffer->InitMemory(sizeof(glm::uvec2), nullptr);
		m_GroupDataBuffer->InitDevice(false, false, false);
		m_GroupDataBuffer->SetDebugName("GPUSceneGroupData");
	}

	if (m_InstanceCullResultBuffer && m_InstanceCullResultBuffer->GetBufferSize() > sizeof(uint32_t))
	{
		m_InstanceCullResultBuffer->UnInit();
		m_InstanceCullResultBuffer->InitMemory(sizeof(uint32_t), nullptr);
		m_InstanceCullResultBuffer->InitDevice(false, false, false);
		m_InstanceCullResultBuffer->SetDebugName("GPUSceneInstanceCullResult");
	}

	if (m_MaterialTextureBindingBuffer && m_MaterialRecordBuffer && m_GlobalPBRMaterialParamBuffer)
	{
		RebuildTextureBindings();
	}
	else
	{
		m_MaterialTextureImages.clear();
		m_MaterialTextureSamplers.clear();
	}

	m_DataDirtyBits = 0;
	++m_SnapshotRevision;
	m_LastUploadedMaterialRevision = UINT64_MAX;
	m_MaterialParamsDirty = true;
	m_InstancesDirty = true;
	m_LastInstanceUploadFrame = UINT64_MAX;
	m_HasBasePassDrawArgs = false;
	m_HasPrevHiZCam = false;
}

void KGPUScene::RefreshMaterials()
{
	std::unordered_set<IKMaterial*> changed;
	for (auto& item : m_Materials)
	{
		auto& material = item.material;
		const auto params = material->GetParamRevision();
		const auto textures = material->GetTextureRevision();
		const auto pipeline = material->GetPipelineRevision();
		if (params != item.paramRevision) m_MaterialParamsDirty = true;
		if (textures != item.textureRevision) m_DataDirtyBits |= TEXTURE_BINDINGS_DIRTY;
		if (pipeline != item.pipelineRevision) changed.insert(material.get());
		item.paramRevision = params;
		item.textureRevision = textures;
		item.pipelineRevision = pipeline;
	}
	if (changed.empty()) return;

	FLUSH_PENDING_RENDER_JOB();
	UnInitShadowDrawSets();
	for (auto& entity : m_Entities)
	{
		for (auto& part : entity->subMeshes)
		{
			auto material = part.binding->GetMaterial().Get();
			if (!changed.count(material.get())) continue;
			auto base = part.binding->GetSubMesh();
			part.localBound = part.binding->GetLocalBound();
			const bool eligible = material->GetShadingMode() == MSM_OPAQUE &&
				(!material->GetDesc() || material->GetDesc()->domain == KMaterialDomain::Surface);
			if (part.hasMegaShader) RemoveMegaShader(part.shaderGroup->first);
			part.shaderGroup = eligible ? AcquireMegaShader(base, material) : nullptr;
			const bool acquired = part.shaderGroup != nullptr;
			if (acquired != part.hasMegaShader)
			{
				for (const auto& lod : base->GetReducedLODs())
				{
					if (!lod) continue;
					if (acquired) CreateOrGetSubMeshIndex(lod, true);
					else RemoveSubMesh(lod);
				}
			}
			part.hasMegaShader = acquired;
		}
	}
	m_DataDirtyBits |= INSTANCE_DIRTY | MEGA_SHADER_DIRTY | TEXTURE_BINDINGS_DIRTY;
}

bool KGPUScene::RebuildDirtyBuffer()
{
	bool flushed = false;
	if (m_DataDirtyBits)
	{
		FLUSH_PENDING_RENDER_JOB();
		flushed = true;
		UnInitShadowDrawSets();
		RebuildEntityDataIndex();
	}
	if (m_DataDirtyBits & MEGA_BUFFER_DIRTY)
	{
		RebuildMegaBuffer();
		RebuildMeshStateBuffer();
	}
	if (m_DataDirtyBits & MEGA_SHADER_DIRTY)
	{
		RebuildMegaShaderState();
	}
	if (m_DataDirtyBits & (TEXTURE_BINDINGS_DIRTY | MEGA_SHADER_DIRTY))
	{
		RebuildTextureBindings();
	}
	if (m_DataDirtyBits & INSTANCE_DIRTY)
	{
		RebuildInstance();
		RebuildMegaShaderBuffer();
	}
	if (m_DataDirtyBits)
	{
		++m_SnapshotRevision;
		m_MaterialParamsDirty = true;
		m_InstancesDirty = true;
		m_UploadSnapshot.reset();
		m_LastInstanceUploadFrame = UINT64_MAX;
	}
	m_DataDirtyBits = 0;
	return flushed;
}

void KGPUScene::UpdateInstanceDataBuffer(KRHICommandList& commandList, const KMeshLODView&)
{
	if (m_Instances.size() > 0)
	{
		assert(m_InstanceDataBuffer->GetBufferSize() >= m_Instances.size() * sizeof(KGPUSceneInstance));

		const bool fullRefresh = m_InstancesDirty;

		size_t instanceIndex = 0;
		for (const auto& entity : m_Entities)
		{
			if (entity->subMeshes.empty()) continue;
			IKTransformComponent* transform = nullptr;
			const bool isStatic = entity->entity->GetComponent(CT_TRANSFORM, &transform) && transform->IsStatic();
			const bool staticChanged = (entity->isStatic != isStatic);
			if (staticChanged)
			{
				entity->isStatic = isStatic;
				KRenderGlobal::CascadedShadowMap.InvalidateStatic();
			}
			const glm::mat4 prevTransform = transform ? transform->GetPrevFinal_RenderThread() : entity->prevTransform;
			const bool needUpdate = entity->transformDirty || staticChanged || fullRefresh ||
				(prevTransform != entity->prevTransform);
			entity->prevTransform = prevTransform;

			if (needUpdate)
			{
				m_UploadSnapshot.reset();
				for (auto& subMesh : entity->subMeshes)
				{
					if (entity->transformDirty)
					{
						subMesh.worldBound = subMesh.localBound.IsDefault()
							? subMesh.localBound.Transform(entity->transform)
							: entity->worldBound;
					}
					auto& instance = m_Instances[instanceIndex++];
					instance.prevTransform = prevTransform;
					instance.transform = entity->transform;
					instance.boundMin = glm::vec4(subMesh.worldBound.GetMin(), isStatic ? 1.0f : 0.0f);
					instance.boundMax = glm::vec4(subMesh.worldBound.GetMax(), 0);
					// Keep InstanceData.miscs[SUBMESH_INDEX] at base LOD0 (matches RT BLAS); raster LOD lives in per-frame m_InstanceSelectedMeshBuffer.
					instance.miscs[KGPUSceneInstance::SUBMESH_INDEX] = subMesh.meshIndices[0];
				}
				entity->transformDirty = false;
			}
			else
			{
				instanceIndex += entity->subMeshes.size();
			}
		}
		m_InstancesDirty = false;

		// m_InstanceDataBuffer is pure DEVICE_LOCAL & per-frame ring-buffered (persistent = false):
		// record an async vkCmdCopyBuffer + TRANSFER->COMPUTE|VERTEX|FRAGMENT barrier directly inside
		// the active primary command buffer (zero vkWaitForFences stall, zero cross-frame WAR/ABA hazard,
		// full VRAM bandwidth on all GPUs).
		m_LastInstanceUploadFrame = KRenderGlobal::CurrentFrameNum;
		// Reuse immutable CPU data across ring uploads. Queued jobs retain their own revision.
		if (!m_UploadSnapshot)
		{
			++m_ShadowRevision;
			m_UploadSnapshot = std::make_shared<const std::vector<KGPUSceneInstance>>(m_Instances);
		}
		commandList.AddLowLevelRenderJob(
			[storage = m_InstanceDataBuffer, instances = m_UploadSnapshot](IKCommandBufferPtr buffer)
			{
				if (buffer && storage && !instances->empty())
				{
					const bool uploaded = buffer->UpdateStorageBuffer(
						storage,
						instances->data(),
						0,
						uint64_t(instances->size()) * sizeof(KGPUSceneInstance));
					ASSERT_RESULT(uploaded);
				}
			});
	}
}

bool KGPUScene::Execute(KRHICommandList& commandList, IKRenderScene* scene, const KCamera& camera, const KMeshLODView& lodView, bool mainView)
{
	// Thousands of distinct materials make per-draw descriptor updates and recording
	// CPU-bound. Batch base and shadow draws without changing the RT reflection path.
	constexpr size_t autoRasterMaterialThreshold = 1024;
	const bool autoRaster = KRenderGlobal::AutoGPUDrivenRaster && m_Materials.size() >= autoRasterMaterialThreshold;
	if ((!KRenderGlobal::EnableGPUScene && !autoRaster) || scene != m_Scene || m_SubMeshes.empty())
	{
		if (mainView) m_HasPrevHiZCam = false;
		return false;
	}

	// A custom VS consumes its own vertex stream. Keep the whole opaque pass on the
	// regular draw path so a mixed scene cannot silently omit those meshes.
	for (const auto& item : m_Materials)
	{
		const auto* desc = item.material->GetDesc();
		if (desc && desc->domain == KMaterialDomain::Custom && item.material->GetShadingMode() == MSM_OPAQUE)
		{
			if (mainView) m_HasPrevHiZCam = false;
			return false;
		}
	}
	RefreshMaterials();
	if ((m_DataDirtyBits & (TEXTURE_BINDINGS_DIRTY | MEGA_SHADER_DIRTY)) && !CanRebuildTextureBindings())
	{
		if (mainView) m_HasPrevHiZCam = false;
		return false;
	}

	const bool flushedPending = RebuildDirtyBuffer();
	UpdateMaterialParameterBuffers(commandList, flushedPending);
	UpdateInstanceDataBuffer(commandList, lodView);

	uint32_t megaShaderNum = (uint32_t)m_MegaShaders.size();
	if (megaShaderNum == 0)
	{
		if (mainView) m_HasPrevHiZCam = false;
		return true;
	}
	const uint32_t instanceGroups = (static_cast<uint32_t>(m_Instances.size()) + GPUSCENE_GROUP_SIZE - 1) / GPUSCENE_GROUP_SIZE;

	commandList.BeginDebugMarker("GPUScene", glm::vec4(1));

	{
		const glm::uvec4 initParams(megaShaderNum, 0u, 0u, 0u);
		KDynamicConstantBufferUsage initUsage;
		initUsage.binding = GPUSCENE_BINDING_OBJECT;
		initUsage.range = sizeof(initParams);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&initParams, initUsage);

		uint32_t numDispatch = ((uint32_t)megaShaderNum + GPUSCENE_GROUP_SIZE - 1) / GPUSCENE_GROUP_SIZE;

		commandList.BeginDebugMarker("GPUScene_InitState", glm::vec4(1));
		commandList.Execute(m_InitStatePipeline, numDispatch, 1, 1, &initUsage);
		commandList.EndDebugMarker();
	}

	{
		// Rebind HiZ sampler via RHI command list if HiZBuffer or its sampler (maxMipmap) changed on Resize.
		IKFrameBufferPtr hiZFB = (KRenderGlobal::HiZBuffer.GetMaxBuffer())
			? KRenderGlobal::HiZBuffer.GetMaxBuffer()->GetFrameBuffer()
			: nullptr;
		IKSamplerPtr hiZSampler = hiZFB ? KRenderGlobal::HiZBuffer.GetHiZSampler() : nullptr;
		if (hiZFB && hiZSampler && (hiZFB != m_BoundHiZBuffer || hiZSampler != m_BoundHiZSampler) && m_InstanceCullPipeline)
		{
			m_BoundHiZBuffer = hiZFB;
			m_BoundHiZSampler = hiZSampler;
			commandList.SetSampler(m_InstanceCullPipeline, GPUSCENE_BINDING_HIZ, m_BoundHiZBuffer, m_BoundHiZSampler);
		}

		commandList.BeginDebugMarker("GPUScene_InstanceCull", glm::vec4(1));
		struct
		{
			glm::mat4 view;
			glm::mat4 proj;
			glm::mat4 viewProj;
			glm::mat4 prevViewProj;
			glm::vec4 lodParams;
			uint32_t instanceCount = 0;
			int32_t forcedLOD = -1;
			float projScaleY = 1.0f;
			float nearPlane = 0.1f;
			uint32_t useHiZ = 0;
			float hizPadNDC = 0.02f;
			uint32_t isOrtho = 0;
			uint32_t updateLODHistory = 0;
		} cameraObjectUsage;
		static_assert((sizeof(cameraObjectUsage) % 16) == 0, "Size must be a multiple of 16");

		const KCamera* mainCam = KRenderGlobal::Renderer.GetCamera();
		const KCamera* lodCamera = (mainView && mainCam) ? mainCam : &camera;

		cameraObjectUsage.view = camera.GetViewMatrix();
		cameraObjectUsage.proj = camera.GetProjectiveMatrix();
		cameraObjectUsage.viewProj = cameraObjectUsage.proj * cameraObjectUsage.view;
		cameraObjectUsage.prevViewProj = KRenderGlobal::HiZBuffer.GetViewProjection();
		cameraObjectUsage.lodParams = glm::vec4(KMeshLODView::LOD_THRESHOLD_0, KMeshLODView::LOD_THRESHOLD_1, KMeshLODView::LOD_HYSTERESIS, 0.0f);
		cameraObjectUsage.instanceCount = (uint32_t)m_Instances.size();
		cameraObjectUsage.forcedLOD = KRenderGlobal::StaticMeshLODOverride;
		cameraObjectUsage.projScaleY = std::abs(lodCamera->GetProjectiveMatrix()[1][1]);
		cameraObjectUsage.nearPlane = lodCamera->GetNear();
		cameraObjectUsage.isOrtho = (lodCamera->GetProjectiveMode() == KCamera::PM_ORTHO) ? 1u : 0u;
		cameraObjectUsage.updateLODHistory = mainView ? 1u : 0u;
		// Shadow group scatter reads the main cull's selected mesh. Track all
		// inputs to SelectLODLevel, including view switches and forced LOD.
		const glm::vec2 lodProjection(cameraObjectUsage.projScaleY, cameraObjectUsage.nearPlane);
		const bool ortho = cameraObjectUsage.isOrtho != 0;
		if (m_ShadowLODView != cameraObjectUsage.view || m_ShadowLODProjection != lodProjection ||
			m_ShadowForcedLOD != cameraObjectUsage.forcedLOD || m_ShadowOrtho != ortho || m_ShadowMainView != mainView)
		{
			m_ShadowLODView = cameraObjectUsage.view;
			m_ShadowLODProjection = lodProjection;
			m_ShadowForcedLOD = cameraObjectUsage.forcedLOD;
			m_ShadowOrtho = ortho;
			m_ShadowMainView = mainView;
			++m_ShadowRevision;
		}


		const auto& viewFrame = KRenderGlobal::Renderer.GetViewFrameState();
		if (mainView)
		{
			if (!viewFrame.historyValid || uint32_t(KRenderGlobal::CurrentFrameNum - m_PrevHiZFrameNum) != 1u)
			{
				m_HasPrevHiZCam = false;
			}
			const glm::vec3 curPos = lodCamera->GetPosition();
			const glm::vec3 curFwd = lodCamera->GetForward();
			const float fwdDot = m_HasPrevHiZCam ? glm::clamp(glm::dot(curFwd, m_PrevHiZCamFwd), -1.0f, 1.0f) : 0.0f;
			const float moveDist = m_HasPrevHiZCam ? glm::length(curPos - m_PrevHiZCamPos) : 0.0f;
			const float maxHiZMove = std::max(5.0f, lodCamera->GetNear() * 50.0f);
			const bool hiZReady = (m_BoundHiZBuffer != nullptr) &&
				(mainCam != nullptr) &&
				viewFrame.historyValid &&
				m_HasPrevHiZCam &&
				(fwdDot >= 0.94f) &&
				(moveDist <= maxHiZMove) &&
				KRenderGlobal::HiZBuffer.MatchesPreviousView(mainCam, m_Scene, KRenderGlobal::CurrentFrameNum);
			cameraObjectUsage.useHiZ = hiZReady ? 1u : 0u;
			if (hiZReady)
			{
				const float angleRad = std::acos(fwdDot);
				const float transPad = std::min(0.08f, moveDist * 0.01f);
				cameraObjectUsage.hizPadNDC = std::min(0.16f, 0.015f + angleRad * 1.5f + transPad);
			}
			m_PrevHiZCamPos = curPos;
			m_PrevHiZCamFwd = curFwd;
			m_PrevHiZFrameNum = KRenderGlobal::CurrentFrameNum;
			m_HasPrevHiZCam = true;
		}
		else
		{
			cameraObjectUsage.useHiZ = 0u;
		}

		KDynamicConstantBufferUsage objectUsage;
		objectUsage.binding = GPUSCENE_BINDING_OBJECT;
		objectUsage.range = sizeof(cameraObjectUsage);

		KRenderGlobal::DynamicConstantBufferManager.Alloc(&cameraObjectUsage, objectUsage);

		commandList.Execute(m_InstanceCullPipeline, instanceGroups, 1, 1, &objectUsage);
		commandList.EndDebugMarker();
	}

	{
		commandList.BeginDebugMarker("GPUScene_CalcDispatchArgs", glm::vec4(1));
		commandList.Execute(m_CalcDispatchArgsPipeline, 1, 1, 1, nullptr);
		commandList.EndDebugMarker();
	}

	{
		commandList.BeginDebugMarker("GPUScene_GroupAllocate", glm::vec4(1));
		uint32_t numDispatch = (megaShaderNum + GPUSCENE_GROUP_SIZE - 1) / GPUSCENE_GROUP_SIZE;
		commandList.Execute(m_GroupAllocatePipeline, numDispatch, 1, 1, nullptr);
		commandList.EndDebugMarker();
	}

	{
		commandList.BeginDebugMarker("GPUScene_GroupScatter", glm::vec4(1));
		commandList.ExecuteIndirect(m_GroupScatterPipeline, m_DispatchArgsBuffer, nullptr);
		commandList.EndDebugMarker();
	}

	{
		struct
		{
			uint32_t index = 0;
			uint32_t padding[3] = { 0 };
		} megaShaderUsage;
		static_assert((sizeof(megaShaderUsage) % 16) == 0, "Size must be a multiple of 16");

		for (uint32_t i = 0; i < m_MegaShaders.size(); ++i)
		{
			commandList.BeginDebugMarker((std::string("GPUScene_MegaShaderCalcDrawArgs_") + std::to_string(i)).c_str(), glm::vec4(1));

			MegaShaderItem& megaShader = m_MegaShaders[i];
			megaShaderUsage.index = i;

			KDynamicConstantBufferUsage objectUsage;
			objectUsage.binding = GPUSCENE_BINDING_OBJECT;
			objectUsage.range = sizeof(megaShaderUsage);

			KRenderGlobal::DynamicConstantBufferManager.Alloc(&megaShaderUsage, objectUsage);

			const uint32_t drawGroups = KMath::DivideAndRoundUp(megaShader.refCount, uint32_t(GPUSCENE_GROUP_SIZE));
			commandList.Execute(megaShader.calcDrawArgsPipeline, drawGroups, 1, 1, &objectUsage);

			commandList.EndDebugMarker();
		}
	}

	// Make compute outputs visible to indirect draws and vertex shader reads.
	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_DRAW_INDIRECT | PIPELINE_STAGE_VERTEX_SHADER);
	commandList.EndDebugMarker();

	return true;
}

void KGPUScene::UpdateMaterialParameterBuffers(KRHICommandList& commandList, bool alreadyFlushed)
{
	const uint64_t materialRevision = KRenderGlobal::GetMaterialRevision();
	if (!m_MaterialParamsDirty && materialRevision == m_LastUploadedMaterialRevision)
	{
		return;
	}
	// Drain pending GPU reads of persistent material parameter buffers before overwriting (only runs on material edit/rebuild).
	if (!alreadyFlushed)
	{
		FLUSH_PENDING_RENDER_JOB();
	}
	// Imported PBR has rigid shadow vertices and texture/parameter-only
	// opacity. File-defined shaders and streaming virtual textures may vary over time.
	++m_ShadowRevision;
	m_CacheableShadowMaterials = std::all_of(m_Materials.begin(), m_Materials.end(),
		[](const MaterialItem& item) { return item.material && item.material->IsShadowCacheable(); }) &&
		std::none_of(m_MegaShaders.begin(), m_MegaShaders.end(),
			[](const MegaShaderItem& shader) { return shader.hasVirtualTexture; });
	m_MaterialParamsDirty = false;
	m_LastUploadedMaterialRevision = materialRevision;

	for (const MegaShaderItem& megaShader : m_MegaShaders)
	{
		std::vector<char> data;
		if (megaShader.parametersBuffer->GetBufferSize() > data.max_size()) continue;
		data.resize(static_cast<size_t>(megaShader.parametersBuffer->GetBufferSize()));
		void* destination = data.data();
		for (uint32_t materialIndex : megaShader.materialIndices)
		{
			const auto material = m_Materials[materialIndex].material;
			if (!material->CopyParameterBlock(destination, megaShader.parameterDataSize)) return;
			destination = POINTER_OFFSET(destination, megaShader.parameterDataSize);
		}
		commandList.UpdateStorageBuffer(megaShader.parametersBuffer, data.data(), 0, static_cast<uint32_t>(data.size()));
	}

	if (!m_Materials.empty() && m_GlobalPBRMaterialParamBuffer)
	{
		std::vector<KGPUScenePBRMaterialParams> globalParams(m_Materials.size());
		bool alphaMaskFlagChanged = false;
		for (size_t i = 0; i < m_Materials.size(); ++i)
		{
			const auto material = m_Materials[i].material;
			KMaterialStandardPBRView view;
			material->FillStandardPBRView(view);
			KGPUScenePBRMaterialParams& dst = globalParams[i];
			dst.baseColorFactor = view.ColorFactor();
			dst.specularFactor = view.specularFactor;
			dst.emissiveFactor = view.emissiveFactor;
			dst.metallicFactor = view.metallicFactor;
			dst.roughnessFactor = view.roughnessFactor;
			dst.alphaMask = view.alphaMask;
			dst.alphaMaskCutoff = view.alphaMaskCutoff;

			if (i < m_MaterialRecords.size())
			{
				const uint32_t prevFlags = m_MaterialRecords[i].featureFlags;
				if (view.IsAlphaMasked())
				{
					m_MaterialRecords[i].featureFlags |= GPUSCENE_MAT_FLAG_ALPHA_MASK;
				}
				else
				{
					m_MaterialRecords[i].featureFlags &= ~GPUSCENE_MAT_FLAG_ALPHA_MASK;
				}
				alphaMaskFlagChanged |= (prevFlags != m_MaterialRecords[i].featureFlags);
			}
		}

		const uint64_t requiredBytes = uint64_t(globalParams.size()) * sizeof(KGPUScenePBRMaterialParams);
		if (m_GlobalPBRMaterialParamBuffer->GetBufferSize() >= requiredBytes)
		{
			commandList.UpdateStorageBuffer(m_GlobalPBRMaterialParamBuffer, globalParams.data(), 0, static_cast<uint32_t>(requiredBytes));
		}
		if (alphaMaskFlagChanged && m_MaterialRecordBuffer &&
			m_MaterialRecordBuffer->GetBufferSize() >= uint64_t(m_MaterialRecords.size()) * sizeof(KGPUSceneMaterialRecord))
		{
			commandList.UpdateStorageBuffer(m_MaterialRecordBuffer, m_MaterialRecords.data(), 0,
				static_cast<uint32_t>(m_MaterialRecords.size() * sizeof(KGPUSceneMaterialRecord)));
		}
	}
}

void KGPUScene::AppendBasePassCommands(IKRenderPassPtr renderPass, KRenderCommandList& commands)
{
	m_HasBasePassDrawArgs = true;

	KGPUSceneDrawParameter drawParameter;

	for (size_t i = 0; i < m_MegaShaders.size(); ++i)
	{
		const MegaShaderItem& megaShader = m_MegaShaders[i];
		if (!megaShader.darwPipelines[GPUSCENE_RENDER_STAGE_BASEPASS_MAIN])
		{
			continue;
		}

		KDynamicConstantBufferUsage objectUsage;
		objectUsage.binding = SHADER_BINDING_OBJECT;
		objectUsage.range = sizeof(drawParameter);

		drawParameter.megaShaderIndex = (uint32_t)i;
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&drawParameter, objectUsage);

		{
			KRenderCommand command;
			command.dynamicConstantUsages.push_back(objectUsage);
			command.pipeline = megaShader.darwPipelines[GPUSCENE_RENDER_STAGE_BASEPASS_MAIN];
			command.indirectArgsBuffer = megaShader.indirectDrawArgsBuffer;
			if (!command.pipeline->GetHandle(renderPass, command.pipelineHandle))
			{
				continue;
			}
			command.indexDraw = false;
			command.indirectDraw = true;
			command.indirectOffset = 0;
			command.indirectCount = megaShader.refCount;
			commands.push_back(std::move(command));
		}
	}
}

void KGPUScene::UnInitShadowDrawSet(ShadowDrawSet& drawSet)
{
	SAFE_UNINIT_CONTAINER(drawSet.drawPipelines);
	SAFE_UNINIT_CONTAINER(drawSet.calcDrawArgs);
	SAFE_UNINIT(drawSet.initState);
	SAFE_UNINIT(drawSet.instanceCull);
	SAFE_UNINIT(drawSet.calcDispatchArgs);
	SAFE_UNINIT(drawSet.groupAllocate);
	SAFE_UNINIT(drawSet.groupScatter);
	SAFE_UNINIT_CONTAINER(drawSet.indirectArgs);
	SAFE_UNINIT(drawSet.sceneState);
	SAFE_UNINIT(drawSet.cullResult);
	SAFE_UNINIT(drawSet.groupData);
	SAFE_UNINIT(drawSet.megaShaderState);
	SAFE_UNINIT(drawSet.dispatchArgs);
	drawSet = {};
}

void KGPUScene::UnInitShadowDrawSets()
{
	for (auto& view : m_ShadowDrawSets)
	{
		UnInitShadowDrawSet(view.second);
	}
	m_ShadowDrawSets.clear();
}

bool KGPUScene::InitializeShadowDrawSet(ShadowDrawSet& drawSet, bool isStatic)
{
	const uint32_t shadowType = isStatic ? 1u : 0u;
	for (const auto& shader : m_MegaShaders)
	{
		if (!shader.shadowVS[shadowType] || !shader.shadowFS[shadowType]) return false;
	}
	const size_t capacity = std::max(size_t(GPUSCENE_GROUP_SIZE), KMath::SmallestPowerOf2GreaterEqualThan(m_Instances.size()));
	auto createBuffer = [](IKStorageBufferPtr& buffer, uint64_t size, bool indirect, const char* name)
	{
		KRenderGlobal::RenderDevice->CreateStorageBuffer(buffer);
		if (!buffer->InitMemory(size, nullptr) || !buffer->InitDevice(indirect, false, false)) return false;
		buffer->SetDebugName(name);
		return true;
	};
	if (!createBuffer(drawSet.sceneState, sizeof(KGPUSceneState), false, "GPUSceneShadowState") ||
		!createBuffer(drawSet.cullResult, capacity * sizeof(uint32_t), false, "GPUSceneShadowCullResult") ||
		!createBuffer(drawSet.groupData, capacity * sizeof(glm::uvec2), false, "GPUSceneShadowGroups") ||
		!createBuffer(drawSet.megaShaderState, m_MegaShaders.size() * sizeof(KGPUSceneMegaShaderState), false, "GPUSceneShadowMegaShaderState") ||
		!createBuffer(drawSet.dispatchArgs, sizeof(uint32_t) * 4, true, "GPUSceneShadowDispatchArgs")) return false;

	KRenderGlobal::RenderDevice->CreateComputePipeline(drawSet.initState);
	drawSet.initState->BindDynamicUniformBuffer(GPUSCENE_BINDING_OBJECT);
	drawSet.initState->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, drawSet.sceneState, COMPUTE_RESOURCE_OUT, true);
	drawSet.initState->BindStorageBuffer(GPUSCENE_BINDING_MEGA_SHADER_STATE, drawSet.megaShaderState, COMPUTE_RESOURCE_OUT, true);
	drawSet.initState->BindStorageBuffer(GPUSCENE_BINDING_INDIRECT_DISPATCH_ARGS, drawSet.dispatchArgs, COMPUTE_RESOURCE_OUT, true);
	if (!drawSet.initState->Init("gpuscene/init_state.comp", m_ComputeBindingEnv, false)) return false;

	KRenderGlobal::RenderDevice->CreateComputePipeline(drawSet.instanceCull);
	drawSet.instanceCull->BindDynamicUniformBuffer(GPUSCENE_BINDING_OBJECT);
	drawSet.instanceCull->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, drawSet.sceneState, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	drawSet.instanceCull->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_DATA, m_InstanceDataBuffer, COMPUTE_RESOURCE_IN, true);
	drawSet.instanceCull->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_CULL_RESULT, drawSet.cullResult, COMPUTE_RESOURCE_OUT, true);
	drawSet.instanceCull->BindStorageBuffer(GPUSCENE_BINDING_MEGA_SHADER_STATE, drawSet.megaShaderState, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	if (!drawSet.instanceCull->Init("gpuscene/shadow_instance_cull.comp", m_ComputeBindingEnv, false)) return false;

	KRenderGlobal::RenderDevice->CreateComputePipeline(drawSet.calcDispatchArgs);
	drawSet.calcDispatchArgs->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, drawSet.sceneState, COMPUTE_RESOURCE_IN, true);
	drawSet.calcDispatchArgs->BindStorageBuffer(GPUSCENE_BINDING_INDIRECT_DISPATCH_ARGS, drawSet.dispatchArgs, COMPUTE_RESOURCE_OUT, true);
	if (!drawSet.calcDispatchArgs->Init("gpuscene/calc_dispatch_args.comp", m_ComputeBindingEnv, false)) return false;

	KRenderGlobal::RenderDevice->CreateComputePipeline(drawSet.groupAllocate);
	drawSet.groupAllocate->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, drawSet.sceneState, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	drawSet.groupAllocate->BindStorageBuffer(GPUSCENE_BINDING_MEGA_SHADER_STATE, drawSet.megaShaderState, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	if (!drawSet.groupAllocate->Init("gpuscene/group_allocate.comp", m_ComputeBindingEnv, false)) return false;

	KRenderGlobal::RenderDevice->CreateComputePipeline(drawSet.groupScatter);
	drawSet.groupScatter->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, drawSet.sceneState, COMPUTE_RESOURCE_IN, true);
	drawSet.groupScatter->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_DATA, m_InstanceDataBuffer, COMPUTE_RESOURCE_IN, true);
	drawSet.groupScatter->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_SELECTED_MESH, m_InstanceSelectedMeshBuffer, COMPUTE_RESOURCE_IN, true);
	drawSet.groupScatter->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_CULL_RESULT, drawSet.cullResult, COMPUTE_RESOURCE_IN, true);
	drawSet.groupScatter->BindStorageBuffer(GPUSCENE_BINDING_MEGA_SHADER_STATE, drawSet.megaShaderState, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, true);
	drawSet.groupScatter->BindStorageBuffer(GPUSCENE_BINDING_GROUP_DATA, drawSet.groupData, COMPUTE_RESOURCE_OUT, true);
	if (!drawSet.groupScatter->Init("gpuscene/group_scatter.comp", m_ComputeBindingEnv, false)) return false;

	drawSet.indirectArgs.resize(m_MegaShaders.size());
	drawSet.calcDrawArgs.resize(m_MegaShaders.size());
	drawSet.drawPipelines.resize(m_MegaShaders.size());
	for (size_t i = 0; i < m_MegaShaders.size(); ++i)
	{
		const auto& shader = m_MegaShaders[i];
		const uint32_t drawGroups = KMath::DivideAndRoundUp(shader.refCount, uint32_t(GPUSCENE_GROUP_SIZE));
		const uint64_t argsSize = uint64_t(drawGroups) * GPUSCENE_GROUP_SIZE * 4 * sizeof(uint32_t);
		if (!createBuffer(drawSet.indirectArgs[i], argsSize, true, "GPUSceneShadowDrawArgs")) return false;
		auto& calculate = drawSet.calcDrawArgs[i];
		KRenderGlobal::RenderDevice->CreateComputePipeline(calculate);
		calculate->BindStorageBuffer(GPUSCENE_BINDING_SCENE_STATE, drawSet.sceneState, COMPUTE_RESOURCE_IN, true);
		calculate->BindStorageBuffer(GPUSCENE_BINDING_INSTANCE_DATA, m_InstanceDataBuffer, COMPUTE_RESOURCE_IN, true);
		calculate->BindStorageBuffer(GPUSCENE_BINDING_MESH_STATE, m_MegaBuffer.meshStateBuffer, COMPUTE_RESOURCE_IN, true);
		calculate->BindStorageBuffer(GPUSCENE_BINDING_MEGA_SHADER_STATE, drawSet.megaShaderState, COMPUTE_RESOURCE_IN, true);
		calculate->BindStorageBuffer(GPUSCENE_BINDING_GROUP_DATA, drawSet.groupData, COMPUTE_RESOURCE_IN, true);
		calculate->BindStorageBuffer(GPUSCENE_BINDING_INDIRECT_DRAW_ARGS, drawSet.indirectArgs[i], COMPUTE_RESOURCE_OUT, true);
		calculate->BindDynamicUniformBuffer(GPUSCENE_BINDING_OBJECT);
		if (!calculate->Init("gpuscene/calc_draw_args.comp", m_ComputeBindingEnv, false)) return false;

		auto& pipeline = drawSet.drawPipelines[i];
		KRenderGlobal::RenderDevice->CreatePipeline(pipeline);
		pipeline->SetVertexBinding(nullptr, 0);
		pipeline->SetShader(ST_VERTEX, shader.shadowVS[shadowType]);
		pipeline->SetShader(ST_FRAGMENT, shader.shadowFS[shadowType]);
		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetBlendEnable(false);
		pipeline->SetCullMode(shader.doubleSided ? CM_NONE : CM_BACK);
		// CSM projection has no main-camera Y flip.
		pipeline->SetFrontFace(FF_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetColorWrite(false, false, false, false);
		pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);
		pipeline->SetDepthBiasEnable(true);
		for (uint32_t format = 0; format < VF_SCENE_COUNT; ++format)
		{
			pipeline->SetStorageBuffer(SHADER_BINDING_POINT_NORMAL_UV + format, ST_VERTEX, m_MegaBuffer.vertexBuffers[format]);
		}
		pipeline->SetStorageBuffer(SHADER_BINDING_INDEX, ST_VERTEX, m_MegaBuffer.indexBuffer);
		pipeline->SetStorageBuffer(SHADER_BINDING_MESH_STATE, ST_VERTEX, m_MegaBuffer.meshStateBuffer);
		pipeline->SetStorageBuffer(SHADER_BINDING_INSTANCE_DATA, ST_VERTEX, m_InstanceDataBuffer);
		pipeline->SetStorageBuffer(SHADER_BINDING_DRAWING_GROUP, ST_VERTEX, drawSet.groupData);
		pipeline->SetStorageBuffer(SHADER_BINDING_MEGA_SHADER_STATE, ST_VERTEX, drawSet.megaShaderState);
		pipeline->SetStorageBuffer(SHADER_BINDING_MATERIAL_PARAMETER, ST_VERTEX | ST_FRAGMENT, shader.parametersBuffer);
		pipeline->SetStorageBuffer(SHADER_BINDING_MATERIAL_INDEX, ST_FRAGMENT, shader.materialIndicesBuffer);
		pipeline->SetStorageBuffer(SHADER_BINDING_MATERIAL_TEXTURE_BINDING, ST_FRAGMENT, m_MaterialTextureBindingBuffer);
		pipeline->SetSamplers(SHADER_BINDING_TEXTURE0, m_MaterialTextureImages, m_MaterialTextureSamplers, true);
		const auto shadowBuffer = isStatic ? CBT_STATIC_CASCADED_SHADOW : CBT_DYNAMIC_CASCADED_SHADOW;
		pipeline->SetConstantBuffer(shadowBuffer, ST_VERTEX, KRenderGlobal::FrameResourceManager.GetConstantBuffer(shadowBuffer));
		pipeline->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_VERTEX | ST_FRAGMENT, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
		pipeline->SetConstantBuffer(SHADER_BINDING_GLOBAL, ST_FRAGMENT, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL));
		if (shader.hasVirtualTexture)
		{
			for (uint8_t binding = 0; binding < MAX_VIRTUAL_PHYSICAL_TEXTURE_BINDING; ++binding)
			{
				pipeline->SetSampler(SHADER_BINDING_TEXTURE8 + binding,
					KRenderGlobal::VirtualTextureManager.GetPhysicalTextureFramebuffer(binding),
					*KRenderGlobal::VirtualTextureManager.GetPhysicalTextureSampler(binding), true);
			}
			pipeline->SetStorageBuffer(SHADER_BINDING_VIRTUAL_TEXTURE_DESCRIPTION, ST_FRAGMENT, KRenderGlobal::VirtualTextureManager.GetVirtualTextrueDescriptionBuffer());
			pipeline->SetStorageBuffer(SHADER_BINDING_VIRTUAL_TEXTURE_FEEDBACK_RESULT, ST_FRAGMENT, KRenderGlobal::VirtualTextureManager.GetVirtualTextureFeedbackBuffer());
		}
		pipeline->SetConstantBuffer(SHADER_BINDING_VIRTUAL_TEXTURE_CONSTANT, ST_FRAGMENT,
			KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VIRTUAL_TEXTURE_CONSTANT));
		if (!pipeline->Init()) return false;
	}
	return true;
}

void KGPUScene::PrepareShadowCommands(KRHICommandList& commandList, IKRenderPassPtr renderPass, uint32_t cascadeIndex, bool isStatic,
	const KGPUSceneShadowCullParameters& parameters, KRenderCommandList& commands)
{
	assert(commands.empty());
	if (m_Instances.empty() || m_MegaShaders.empty()) return;
	const uint32_t key = cascadeIndex * 2 + (isStatic ? 1u : 0u);
	auto& drawSet = m_ShadowDrawSets[key];
	drawSet.hasDrawArgs = false;
	if (!drawSet.sceneState && !InitializeShadowDrawSet(drawSet, isStatic))
	{
		UnInitShadowDrawSet(drawSet);
		return;
	}

	// Resolve every pipeline before dispatching. A failed pipeline leaves the
	// whole cascade on the CPU path instead of submitting a partial shadow map.
	commands.reserve(m_MegaShaders.size());
	for (uint32_t shader = 0; shader < m_MegaShaders.size(); ++shader)
	{
		KRenderCommand command;
		command.pipeline = drawSet.drawPipelines[shader];
		if (!command.pipeline->GetHandle(renderPass, command.pipelineHandle))
		{
			commands.clear();
			return;
		}
		KGPUSceneDrawParameter parameter;
		parameter.megaShaderIndex = shader;
		parameter.cascadeIndex = cascadeIndex;
		KDynamicConstantBufferUsage usage;
		usage.binding = SHADER_BINDING_OBJECT;
		usage.range = sizeof(parameter);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&parameter, usage);
		command.dynamicConstantUsages.push_back(usage);
		command.indirectDraw = true;
		command.indirectArgsBuffer = drawSet.indirectArgs[shader];
		command.indirectCount = m_MegaShaders[shader].refCount;
		commands.push_back(std::move(command));
	}

	const uint32_t shaderCount = static_cast<uint32_t>(m_MegaShaders.size());
	const uint32_t shaderGroups = KMath::DivideAndRoundUp(shaderCount, uint32_t(GPUSCENE_GROUP_SIZE));
	const uint32_t instanceCount = static_cast<uint32_t>(m_Instances.size());
	const uint32_t instanceGroups = KMath::DivideAndRoundUp(instanceCount, uint32_t(GPUSCENE_GROUP_SIZE));
	commandList.BeginDebugMarker("GPUScene_Shadow_" + std::to_string(key), glm::vec4(1));
	const glm::uvec4 initParams(shaderCount, 0u, 0u, 0u);
	KDynamicConstantBufferUsage initUsage;
	initUsage.binding = GPUSCENE_BINDING_OBJECT;
	initUsage.range = sizeof(initParams);
	KRenderGlobal::DynamicConstantBufferManager.Alloc(&initParams, initUsage);
	commandList.Execute(drawSet.initState, shaderGroups, 1, 1, &initUsage);
	auto cull = parameters;
	cull.instanceCount = instanceCount;
	cull.isStatic = isStatic ? 1u : 0u;
	KDynamicConstantBufferUsage cullUsage;
	cullUsage.binding = GPUSCENE_BINDING_OBJECT;
	cullUsage.range = sizeof(cull);
	KRenderGlobal::DynamicConstantBufferManager.Alloc(&cull, cullUsage);
	commandList.Execute(drawSet.instanceCull, instanceGroups, 1, 1, &cullUsage);
	commandList.Execute(drawSet.calcDispatchArgs, 1, 1, 1, nullptr);
	commandList.Execute(drawSet.groupAllocate, shaderGroups, 1, 1, nullptr);
	commandList.ExecuteIndirect(drawSet.groupScatter, drawSet.dispatchArgs, nullptr);
	for (uint32_t shader = 0; shader < shaderCount; ++shader)
	{
		const glm::uvec4 index(shader, 0, 0, 0);
		KDynamicConstantBufferUsage usage;
		usage.binding = GPUSCENE_BINDING_OBJECT;
		usage.range = sizeof(index);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&index, usage);
		const uint32_t drawGroups = KMath::DivideAndRoundUp(m_MegaShaders[shader].refCount, uint32_t(GPUSCENE_GROUP_SIZE));
		commandList.Execute(drawSet.calcDrawArgs[shader], drawGroups, 1, 1, &usage);
	}
	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_DRAW_INDIRECT | PIPELINE_STAGE_VERTEX_SHADER);
	commandList.EndDebugMarker();
	drawSet.hasDrawArgs = true;
}

bool KGPUScene::ReadShadowPassTriangles(uint32_t cascadeIndex, bool isStatic, uint64_t& triangles) const
{
	triangles = 0;
	const uint32_t key = cascadeIndex * 2 + (isStatic ? 1u : 0u);
	const auto view = m_ShadowDrawSets.find(key);
	if (view == m_ShadowDrawSets.end() || !view->second.hasDrawArgs) return false;
	const auto& drawSet = view->second;
	std::vector<std::array<uint32_t, 4>> args;
	for (size_t shader = 0; shader < drawSet.indirectArgs.size(); ++shader)
	{
		args.resize(m_MegaShaders[shader].refCount);
		const auto& buffer = drawSet.indirectArgs[shader];
		if (!buffer->Read(args.data(), 0, uint64_t(args.size()) * sizeof(args[0]))) return false;
		for (const auto& draw : args) triangles += uint64_t(draw[0] / 3) * draw[1];
	}
	return true;
}

bool KGPUScene::ReadBasePassTriangles(uint64_t& triangles) const
{
	triangles = 0;
	if (!m_HasBasePassDrawArgs)
	{
		return false;
	}
	std::vector<std::array<uint32_t, 4>> args;
	for (const auto& shader : m_MegaShaders)
	{
		if (!shader.darwPipelines[GPUSCENE_RENDER_STAGE_BASEPASS_MAIN])
		{
			continue;
		}
		args.resize(shader.refCount);
		const auto& buffer = shader.indirectDrawArgsBuffer;
		if (!buffer->Read(args.data(), 0, uint64_t(args.size()) * sizeof(args[0])))
		{
			return false;
		}
		for (const auto& draw : args)
		{
			triangles += uint64_t(draw[0] / 3) * draw[1];
		}
	}
	return true;
}

void KGPUScene::Reload()
{
	for (const IKComputePipelinePtr& pipeline : { m_InitStatePipeline, m_InstanceCullPipeline, m_CalcDispatchArgsPipeline, m_GroupAllocatePipeline, m_GroupScatterPipeline })
	{
		if (pipeline) pipeline->Reload();
	}
	for (MegaShaderItem& megaShader : m_MegaShaders)
	{
		megaShader.calcDrawArgsPipeline->Reload();
		megaShader.vsShader->Reload();
		megaShader.fsShader->Reload();
		IKPipelinePtr& pipeline = megaShader.darwPipelines[GPUSCENE_RENDER_STAGE_BASEPASS_MAIN];
		if (pipeline)
		{
			pipeline->Reload(false);
		}
	}
}

bool KGPUScene::IsActiveForScene(const IKRenderScene* scene) const
{
	return KRenderGlobal::EnableGPUScene && scene != nullptr && scene == m_Scene && !m_SubMeshes.empty() && m_DataDirtyBits == 0;
}

bool KGPUScene::FindInstance(IKEntity* entity, size_t subMeshSlot, InstanceLookup& outLookup) const
{
	outLookup = {};
	if (!entity) return false;
	auto it = m_EntityMap.find(entity);
	if (it == m_EntityMap.end() || !it->second) return false;
	for (const EntitySubMesh& subMesh : it->second->subMeshes)
	{
		if (subMesh.slot == subMeshSlot)
		{
			outLookup.gpuSceneInstanceIndex = subMesh.instanceIndex;
			outLookup.meshStateIndex = subMesh.meshIndices[0];
			outLookup.materialID = subMesh.materialIndex;
			return outLookup.gpuSceneInstanceIndex != UINT32_MAX;
		}
	}
	return false;
}

bool KGPUScene::FindInstanceBySubMesh(IKEntity* entity, const KSubMeshPtr& subMeshPtr, InstanceLookup& outLookup) const
{
	outLookup = {};
	if (!entity || !subMeshPtr) return false;
	auto it = m_EntityMap.find(entity);
	if (it == m_EntityMap.end() || !it->second) return false;
	for (const EntitySubMesh& subMesh : it->second->subMeshes)
	{
		if (subMesh.binding && subMesh.binding->GetSubMesh() == subMeshPtr)
		{
			outLookup.gpuSceneInstanceIndex = subMesh.instanceIndex;
			outLookup.meshStateIndex = subMesh.meshIndices[0];
			outLookup.materialID = subMesh.materialIndex;
			return outLookup.gpuSceneInstanceIndex != UINT32_MAX;
		}
	}
	return false;
}

bool KGPUScene::IsInstanceDataReadyForCurrentFrame() const
{
	return !m_Instances.empty() && m_LastInstanceUploadFrame == KRenderGlobal::CurrentFrameNum;
}

KGPUSceneComputeView KGPUScene::GetComputeResourceView() const
{
	KGPUSceneComputeView view;
	if (!IsActiveForScene(m_Scene))
	{
		return view;
	}
	view.valid =
		!m_Instances.empty() &&
		!m_Materials.empty() &&
		m_MegaBuffer.indexBuffer != nullptr &&
		m_MegaBuffer.meshStateBuffer != nullptr &&
		m_InstanceDataBuffer != nullptr &&
		m_InstanceMetadataBuffer != nullptr &&
		m_MaterialRecordBuffer != nullptr &&
		m_GlobalPBRMaterialParamBuffer != nullptr &&
		m_MaterialTextureBindingBuffer != nullptr;
	view.snapshotRevision = m_SnapshotRevision;
	view.instanceCount = static_cast<uint32_t>(m_Instances.size());
	view.meshStateCount = static_cast<uint32_t>(m_MeshStates.size());
	view.materialCount = static_cast<uint32_t>(m_Materials.size());
	view.vertexBuffers = m_MegaBuffer.vertexBuffers;
	view.indexBuffer = m_MegaBuffer.indexBuffer;
	view.meshStateBuffer = m_MegaBuffer.meshStateBuffer;
	view.instanceDataBuffer = m_InstanceDataBuffer;
	view.instanceMetadataBuffer = m_InstanceMetadataBuffer;
	view.materialRecordBuffer = m_MaterialRecordBuffer;
	view.materialParamBuffer = m_GlobalPBRMaterialParamBuffer;
	view.materialTextureBindingBuffer = m_MaterialTextureBindingBuffer;
	view.materialTextureImages = &m_MaterialTextureImages;
	view.materialTextureSamplers = &m_MaterialTextureSamplers;
	return view;
}
