#include "KMeshSDFManager.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Interface/IKLog.h"
#include "KBase/Publish/KMath.h"
#include <algorithm>
#include <cstring>

namespace
{
	struct SDFBrickUploadParamsGPU
	{
		glm::uvec4 slotRange; // x = firstAtlasSlot, y = brickCount, zw = reserved
	};
	static_assert(sizeof(SDFBrickUploadParamsGPU) == 16, "SDFBrickUploadParamsGPU layout mismatch");

	IKStorageBufferPtr CreatePackedHalfStagingBuffer(const std::vector<uint16_t>& halfData, const char* debugName)
	{
		const size_t wordCount = (halfData.size() + 1u) / 2u;
		std::vector<uint32_t> packed(std::max<size_t>(1u, wordCount), 0u);
		if (!halfData.empty())
		{
			std::memcpy(packed.data(), halfData.data(), halfData.size() * sizeof(uint16_t));
		}

		IKStorageBufferPtr staging;
		if (!KRenderGlobal::RenderDevice->CreateStorageBuffer(staging) ||
			!staging->InitMemory(packed.size() * sizeof(uint32_t), packed.data()) ||
			!staging->InitDevice(false, true, true))
		{
			SAFE_UNINIT(staging);
			return nullptr;
		}
		if (debugName)
		{
			staging->SetDebugName(debugName);
		}
		return staging;
	}
}

bool KMeshSDFManager::Init()
{
	UnInit();

	if (!KRenderGlobal::RenderDevice)
	{
		return false;
	}

	KSamplerDescription samplerDesc;
	samplerDesc.minFilter = samplerDesc.magFilter = FM_LINEAR;
	samplerDesc.addressU = samplerDesc.addressV = samplerDesc.addressW = AM_CLAMP_TO_EDGE;
	if (!KRenderGlobal::SamplerManager.Acquire(samplerDesc, m_AtlasSampler))
	{
		UnInit();
		return false;
	}

	if (!KRenderGlobal::RenderDevice->CreateRenderTarget(m_BrickAtlas) ||
		!m_BrickAtlas->InitFromStorage3D(ATLAS_TEXELS_X, ATLAS_TEXELS_Y, ATLAS_TEXELS_Z, 1, PF_R16_FLOAT))
	{
		UnInit();
		return false;
	}
	m_BrickAtlas->GetFrameBuffer()->SetDebugName("MeshSDF_GlobalBrickAtlas");
	m_TotalGPUMemoryBytes = uint64_t(ATLAS_TEXELS_X) * ATLAS_TEXELS_Y * ATLAS_TEXELS_Z * sizeof(uint16_t);

	if (!KRenderGlobal::RenderDevice->CreateComputePipeline(m_UploadPipeline))
	{
		UnInit();
		return false;
	}

	if (!EnsureDescBufferCapacity(32) || !EnsureIndirectionBufferCapacity(1024))
	{
		UnInit();
		return false;
	}

	if (!CreateDummyEntry())
	{
		UnInit();
		return false;
	}

	// Bind initial resources before Init() so pipeline layout creation succeeds immediately.
	m_UploadPipeline->BindStorageBuffer(0, m_DescBuffer, COMPUTE_RESOURCE_IN, true);
	m_UploadPipeline->BindStorageImage(1, m_BrickAtlas->GetFrameBuffer(), PF_R16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_UploadPipeline->BindDynamicUniformBuffer(2);

	KShaderCompileEnvironment env;
	env.enableSourceDebug = false;
	if (!m_UploadPipeline->Init("sdf/sdf_upload.comp", env, false))
	{
		UnInit();
		return false;
	}
	m_UploadPipeline->SetDebugName("MeshSDF_BrickUpload");

	m_Initialized = true;
	++m_ResourceRevision;
	return true;
}

void KMeshSDFManager::UnInit()
{
	for (PendingBrickUpload& upload : m_PendingUploads)
	{
		SAFE_UNINIT(upload.stagingBuffer);
	}
	m_PendingUploads.clear();
	for (RetiredBuffer& retired : m_InFlightRetired)
	{
		SAFE_UNINIT(retired.buffer);
	}
	m_InFlightRetired.clear();
	m_DataToIndex.clear();
	m_Entries.clear();
	m_IndirectionCPU.clear();
	SAFE_UNINIT(m_UploadPipeline);
	SAFE_UNINIT(m_DescBuffer);
	SAFE_UNINIT(m_IndirectionBuffer);
	SAFE_UNINIT(m_BrickAtlas);
	m_AtlasSampler.Release();
	m_DescBufferCapacity = 0;
	m_IndirectionBufferCapacity = 0;
	m_NextAtlasSlot = 0;
	m_TotalGPUMemoryBytes = 0;
	m_DescBufferDirty = false;
	m_IndirectionBufferDirty = false;
	m_Initialized = false;
}

bool KMeshSDFManager::CreateDummyEntry()
{
	const uint16_t farHalf = KMeshSDFData::FloatToHalf(1000.0f);
	std::vector<uint16_t> dummyBrick(KMESH_SDF_BRICK_VOXELS, farHalf);
	IKStorageBufferPtr staging = CreatePackedHalfStagingBuffer(dummyBrick, "MeshSDF_DummyBrickStaging");
	if (!staging)
	{
		return false;
	}

	const uint32_t indirOffset = static_cast<uint32_t>(m_IndirectionCPU.size());
	m_IndirectionCPU.push_back(0u); // slot 0 = dummy brick

	Entry entry;
	entry.firstAtlasSlot = 0u;
	entry.brickCount = 1u;
	entry.desc.localMinAndVoxelSize = glm::vec4(-1.0f, -1.0f, -1.0f, 1.0f);
	entry.desc.localMaxAndMaxDist = glm::vec4(1.0f, 1.0f, 1.0f, 1000.0f);
	entry.desc.brickGridDimAndIndirOff = glm::uvec4(1u, 1u, 1u, indirOffset);
	entry.desc.flagsAndBrickCount = glm::uvec4(0u, 1u, 0u, 0u);

	m_Entries.push_back(entry);
	m_NextAtlasSlot = 1u;
	m_DescBufferDirty = true;
	m_IndirectionBufferDirty = true;

	PendingBrickUpload upload;
	upload.firstAtlasSlot = 0u;
	upload.brickCount = 1u;
	upload.stagingBuffer = staging;
	m_PendingUploads.push_back(std::move(upload));
	return true;
}

bool KMeshSDFManager::EnsureDescBufferCapacity(size_t count)
{
	if (count <= m_DescBufferCapacity && m_DescBuffer)
	{
		return true;
	}

	size_t newCap = std::max<size_t>(32u, m_DescBufferCapacity);
	while (newCap < count)
	{
		newCap *= 2u;
	}

	IKStorageBufferPtr newBuffer;
	if (!KRenderGlobal::RenderDevice->CreateStorageBuffer(newBuffer) ||
		!newBuffer->InitMemory(newCap * sizeof(KMeshSDFDescGPU), nullptr) ||
		!newBuffer->InitDevice(false, true, true))
	{
		SAFE_UNINIT(newBuffer);
		return false;
	}
	newBuffer->SetDebugName("MeshSDF_DescBuffer");

	if (m_DescBuffer)
	{
		m_InFlightRetired.push_back({ KRenderGlobal::CurrentFrameNum, std::move(m_DescBuffer) });
	}
	m_DescBuffer = newBuffer;
	m_DescBufferCapacity = newCap;
	m_DescBufferDirty = true;
	++m_ResourceRevision;
	return true;
}

bool KMeshSDFManager::EnsureIndirectionBufferCapacity(size_t count)
{
	if (count <= m_IndirectionBufferCapacity && m_IndirectionBuffer)
	{
		return true;
	}

	size_t newCap = std::max<size_t>(1024u, m_IndirectionBufferCapacity);
	while (newCap < count)
	{
		newCap *= 2u;
	}

	IKStorageBufferPtr newBuffer;
	if (!KRenderGlobal::RenderDevice->CreateStorageBuffer(newBuffer) ||
		!newBuffer->InitMemory(newCap * sizeof(uint32_t), nullptr) ||
		!newBuffer->InitDevice(false, true, true))
	{
		SAFE_UNINIT(newBuffer);
		return false;
	}
	newBuffer->SetDebugName("MeshSDF_IndirectionBuffer");

	if (m_IndirectionBuffer)
	{
		m_InFlightRetired.push_back({ KRenderGlobal::CurrentFrameNum, std::move(m_IndirectionBuffer) });
	}
	m_IndirectionBuffer = newBuffer;
	m_IndirectionBufferCapacity = newCap;
	m_IndirectionBufferDirty = true;
	++m_ResourceRevision;
	return true;
}

uint32_t KMeshSDFManager::RegisterOrGet(const std::shared_ptr<KMeshSDFData>& sdfData)
{
	if (!m_Initialized || !sdfData || !sdfData->IsValid())
	{
		return INVALID_INDEX;
	}

	const KMeshSDFData* key = sdfData.get();
	auto it = m_DataToIndex.find(key);
	if (it != m_DataToIndex.end())
	{
		const uint32_t idx = it->second;
		if (idx < m_Entries.size() && !m_Entries[idx].owner.expired())
		{
			return idx;
		}
		m_DataToIndex.erase(it);
	}

	const uint32_t brickCount = sdfData->GetBrickCount();
	if (brickCount == 0u || m_NextAtlasSlot + brickCount > ATLAS_MAX_BRICKS)
	{
		KG_LOGW(LM_RENDER, "MeshSDF GlobalBrickAtlas full (used=%u, needed=%u, cap=%u).",
			m_NextAtlasSlot, brickCount, ATLAS_MAX_BRICKS);
		return INVALID_INDEX;
	}

	const uint32_t entryIndex = static_cast<uint32_t>(m_Entries.size());
	IKStorageBufferPtr staging = CreatePackedHalfStagingBuffer(
		sdfData->brickDataFP16,
		("MeshSDF_BrickStaging_" + std::to_string(entryIndex)).c_str());
	if (!staging)
	{
		return INVALID_INDEX;
	}

	const uint32_t firstAtlasSlot = m_NextAtlasSlot;
	m_NextAtlasSlot += brickCount;

	const uint32_t indirOffset = static_cast<uint32_t>(m_IndirectionCPU.size());
	m_IndirectionCPU.reserve(m_IndirectionCPU.size() + sdfData->indirection.size());
	for (uint32_t localBrickIdx : sdfData->indirection)
	{
		if (localBrickIdx == KMESH_SDF_INVALID_BRICK_OUTSIDE ||
			localBrickIdx == KMESH_SDF_INVALID_BRICK_INSIDE)
		{
			m_IndirectionCPU.push_back(localBrickIdx);
		}
		else
		{
			m_IndirectionCPU.push_back(firstAtlasSlot + localBrickIdx);
		}
	}

	Entry entry;
	entry.owner = sdfData;
	entry.firstAtlasSlot = firstAtlasSlot;
	entry.brickCount = brickCount;
	entry.desc.localMinAndVoxelSize = glm::vec4(sdfData->localMin, sdfData->voxelSize);
	entry.desc.localMaxAndMaxDist = glm::vec4(sdfData->localMax, sdfData->maxDistance);
	entry.desc.brickGridDimAndIndirOff = glm::uvec4(sdfData->brickGridDim, indirOffset);
	entry.desc.flagsAndBrickCount = glm::uvec4(sdfData->flags, brickCount, 0u, 0u);

	m_Entries.push_back(entry);
	m_DataToIndex[key] = entryIndex;
	m_DescBufferDirty = true;
	m_IndirectionBufferDirty = true;

	PendingBrickUpload upload;
	upload.firstAtlasSlot = firstAtlasSlot;
	upload.brickCount = brickCount;
	upload.stagingBuffer = staging;
	m_PendingUploads.push_back(std::move(upload));
	return entryIndex;
}

void KMeshSDFManager::FlushPendingUploads(KRHICommandList& commandList)
{
	if (!m_Initialized)
	{
		return;
	}

	// Retire staging / resized buffers that are safely past all in-flight frames.
	if (!m_InFlightRetired.empty())
	{
		const uint32_t currentFrame = KRenderGlobal::CurrentFrameNum;
		const uint32_t safeDelay = KRenderGlobal::NumFramesInFlight + 1u;
		auto removeIt = std::remove_if(m_InFlightRetired.begin(), m_InFlightRetired.end(),
			[currentFrame, safeDelay](RetiredBuffer& item)
			{
				if (currentFrame >= item.submitFrame + safeDelay)
				{
					SAFE_UNINIT(item.buffer);
					return true;
				}
				return false;
			});
		m_InFlightRetired.erase(removeIt, m_InFlightRetired.end());
	}

	if (!m_PendingUploads.empty())
	{
		commandList.BeginDebugMarker("MeshSDF_BrickUpload", glm::vec4(0.3f, 0.7f, 1.0f, 1.0f));
		for (PendingBrickUpload& upload : m_PendingUploads)
		{
			if (upload.brickCount == 0u || !upload.stagingBuffer)
			{
				SAFE_UNINIT(upload.stagingBuffer);
				continue;
			}

			commandList.Flush(RHICommandFlush::FlushRHIThread);
			m_UploadPipeline->BindStorageBuffer(0, upload.stagingBuffer, COMPUTE_RESOURCE_IN, true);

			SDFBrickUploadParamsGPU params;
			params.slotRange = glm::uvec4(upload.firstAtlasSlot, upload.brickCount, 0u, 0u);
			KDynamicConstantBufferUsage usage;
			usage.binding = 2;
			usage.range = sizeof(params);
			if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage))
			{
				// Each brick is 8x8x8, workgroup is 4x4x4 -> (2, 2, 2 * brickCount) workgroups in ONE dispatch!
				commandList.Execute(m_UploadPipeline, 2u, 2u, 2u * upload.brickCount, &usage);
			}
			m_InFlightRetired.push_back({ KRenderGlobal::CurrentFrameNum, std::move(upload.stagingBuffer) });
		}
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		commandList.EndDebugMarker();
		for (PendingBrickUpload& upload : m_PendingUploads)
		{
			SAFE_UNINIT(upload.stagingBuffer);
		}
		m_PendingUploads.clear();
	}

	if (m_DescBufferDirty && !m_Entries.empty())
	{
		if (EnsureDescBufferCapacity(m_Entries.size()))
		{
			std::vector<KMeshSDFDescGPU> descs;
			descs.reserve(m_Entries.size());
			for (const Entry& entry : m_Entries)
			{
				descs.push_back(entry.desc);
			}
			m_DescBuffer->Write(descs.data(), 0, descs.size() * sizeof(KMeshSDFDescGPU));
			m_DescBufferDirty = false;
		}
	}

	if (m_IndirectionBufferDirty && !m_IndirectionCPU.empty())
	{
		if (EnsureIndirectionBufferCapacity(m_IndirectionCPU.size()))
		{
			m_IndirectionBuffer->Write(m_IndirectionCPU.data(), 0, m_IndirectionCPU.size() * sizeof(uint32_t));
			m_IndirectionBufferDirty = false;
		}
	}
}
