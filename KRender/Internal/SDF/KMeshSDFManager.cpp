#include "KMeshSDFManager.h"
#include "KMeshSDFBaker.h"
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

KMeshSDFManager::~KMeshSDFManager()
{
	CancelAndJoinAsyncBakes();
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

	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		m_AcceptingAsyncBakes = true;
	}
	m_Initialized = true;
	++m_ResourceRevision;
	return true;
}

void KMeshSDFManager::UnInit()
{
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		m_AcceptingAsyncBakes = false;
	}
	CancelAndJoinAsyncBakes();
	for (PendingBrickUpload& upload : m_PendingUploads)
	{
		SAFE_UNINIT(upload.stagingBuffer);
	}
	m_PendingUploads.clear();
	for (RetiredBuffer& retired : m_RetiredBuffers)
	{
		SAFE_UNINIT(retired.buffer);
	}
	m_RetiredBuffers.clear();
	m_DataToIndex.clear();
	m_Entries.clear();
	m_IndirectionCPU.clear();
	SAFE_UNINIT(m_UploadPipeline);
	SAFE_UNINIT(m_DescBuffer);
	SAFE_UNINIT(m_IndirectionBuffer);
	SAFE_UNINIT(m_BrickAtlas);
	m_AtlasSampler.Release();
	m_DescBufferCapacity = 0;
	m_UploadedDescCount = 0;
	m_IndirectionBufferCapacity = 0;
	m_UploadedIndirCount = 0;
	m_NextAtlasSlot = 0;
	m_MissingBricks = 0;
	m_WarnedFull = false;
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
		m_RetiredBuffers.push_back({ KRenderGlobal::CurrentFrameNum, std::move(m_DescBuffer) });
	}
	m_DescBuffer = newBuffer;
	m_DescBufferCapacity = newCap;
	m_UploadedDescCount = 0;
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
		m_RetiredBuffers.push_back({ KRenderGlobal::CurrentFrameNum, std::move(m_IndirectionBuffer) });
	}
	m_IndirectionBuffer = newBuffer;
	m_IndirectionBufferCapacity = newCap;
	m_UploadedIndirCount = 0;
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
	if (brickCount == 0u || brickCount > ATLAS_MAX_BRICKS - m_NextAtlasSlot)
	{
		// Wait for the complete set of tracked entities before choosing eviction candidates.
		if (brickCount && (!m_MissingBricks || brickCount < m_MissingBricks))
		{
			m_MissingBricks = brickCount;
		}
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

	// Tag active bricks whose texels are all > 0.90*voxelSize (> sqrt(3)/2*voxelSize): no triangle can intersect them,
	// allowing sdf_update.comp to compute exact zero-overshoot distances past narrow-band maxDistance on existing caches.
	const uint16_t surfThreshHalf = KMeshSDFData::FloatToHalf(std::max(0.90f * sdfData->voxelSize, 0.0f));
	std::vector<uint8_t> brickHasSurface(brickCount, 0u);
	const uint16_t* fp16Data = sdfData->brickDataFP16.data();
	for (uint32_t bi = 0u; bi < brickCount; ++bi)
	{
		const uint16_t* texels = fp16Data + static_cast<size_t>(bi) * KMESH_SDF_BRICK_VOXELS;
		for (uint32_t t = 0u; t < KMESH_SDF_BRICK_VOXELS; ++t)
		{
			const uint16_t bits = texels[t];
			if ((bits & 0x8000u) != 0u || bits <= surfThreshHalf)
			{
				brickHasSurface[bi] = 1u;
				break;
			}
		}
	}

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
			uint32_t encodedSlot = firstAtlasSlot + localBrickIdx;
			if (localBrickIdx < brickCount && !brickHasSurface[localBrickIdx])
			{
				encodedSlot |= KMESH_SDF_BRICK_NO_SURFACE_BIT;
			}
			m_IndirectionCPU.push_back(encodedSlot);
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

bool KMeshSDFManager::ReclaimUnused(const std::vector<bool>& referenced, KRHICommandList& commandList)
{
	if (!m_MissingBricks || referenced.size() != m_Entries.size())
	{
		return false;
	}

	// A cached CPU mesh can outlive its scene. Only current scene references pin GPU slots.
	uint32_t required = 1;
	std::vector<std::shared_ptr<KMeshSDFData>> pinned;
	for (size_t i = 1; i < m_Entries.size(); ++i)
	{
		if (referenced[i])
		{
			if (auto owner = m_Entries[i].owner.lock())
			{
				required += m_Entries[i].brickCount;
				pinned.push_back(std::move(owner));
			}
		}
	}
	if (m_MissingBricks > ATLAS_MAX_BRICKS - required)
	{
		return false;
	}

	// Preserve slot zero, including its staging data if this is the first frame.
	for (auto& upload : m_PendingUploads)
	{
		if (upload.firstAtlasSlot != 0)
		{
			SAFE_UNINIT(upload.stagingBuffer);
		}
	}
	m_PendingUploads.erase(std::remove_if(m_PendingUploads.begin(), m_PendingUploads.end(),
		[](const PendingBrickUpload& upload) { return upload.firstAtlasSlot != 0; }), m_PendingUploads.end());

	// Old frames may still read both SSBOs. Force Ensure*Capacity to rotate them
	// through the normal deferred retirement path, and order atlas writes after reads.
	m_DescBufferCapacity = 0;
	m_IndirectionBufferCapacity = 0;
	m_DescBufferDirty = m_IndirectionBufferDirty = true;
	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
	m_DataToIndex.clear();
	m_Entries.resize(1);
	m_IndirectionCPU.resize(1);
	m_NextAtlasSlot = 1;
	m_MissingBricks = 0;
	for (const auto& data : pinned)
	{
		RegisterOrGet(data);
	}
	return true;
}

void KMeshSDFManager::FlushPendingUploads(KRHICommandList& commandList)
{
	if (!m_Initialized)
	{
		return;
	}

	if (m_MissingBricks && !m_WarnedFull)
	{
		KG_LOGW(LM_RENDER, "MeshSDF GlobalBrickAtlas full (used=%u, needed=%u, cap=%u).",
			GetAllocatedBrickCount(), m_MissingBricks, GetAtlasCapacityBricks());
	}
	m_WarnedFull = m_MissingBricks != 0;
	m_MissingBricks = 0;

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
			m_RetiredBuffers.push_back({ KRenderGlobal::CurrentFrameNum, std::move(upload.stagingBuffer) });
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
			// Strictly append-only write while pending GPU work may read the buffer.
			if (m_UploadedDescCount < m_Entries.size())
			{
				const size_t newCount = m_Entries.size() - m_UploadedDescCount;
				std::vector<KMeshSDFDescGPU> tailDescs;
				tailDescs.reserve(newCount);
				for (size_t i = m_UploadedDescCount; i < m_Entries.size(); ++i)
				{
					tailDescs.push_back(m_Entries[i].desc);
				}
				m_DescBuffer->Write(
					tailDescs.data(),
					m_UploadedDescCount * sizeof(KMeshSDFDescGPU),
					tailDescs.size() * sizeof(KMeshSDFDescGPU));
				m_UploadedDescCount = m_Entries.size();
			}
			m_DescBufferDirty = false;
		}
	}

	if (m_IndirectionBufferDirty && !m_IndirectionCPU.empty())
	{
		if (EnsureIndirectionBufferCapacity(m_IndirectionCPU.size()))
		{
			// Strictly append-only write while pending GPU work may read the buffer.
			if (m_UploadedIndirCount < m_IndirectionCPU.size())
			{
				const size_t newCount = m_IndirectionCPU.size() - m_UploadedIndirCount;
				m_IndirectionBuffer->Write(
					m_IndirectionCPU.data() + m_UploadedIndirCount,
					m_UploadedIndirCount * sizeof(uint32_t),
					newCount * sizeof(uint32_t));
				m_UploadedIndirCount = m_IndirectionCPU.size();
			}
			m_IndirectionBufferDirty = false;
		}
	}
}

void KMeshSDFManager::DestroyReadyRetiredResources(uint64_t completedFrame)
{
	auto removeIt = std::remove_if(m_RetiredBuffers.begin(), m_RetiredBuffers.end(),
		[completedFrame](RetiredBuffer& item)
		{
			if (item.submitFrame <= completedFrame)
			{
				SAFE_UNINIT(item.buffer);
				return true;
			}
			return false;
		});
	m_RetiredBuffers.erase(removeIt, m_RetiredBuffers.end());
}

void KMeshSDFManager::EnqueueAsyncBake(
	std::shared_ptr<KMeshSDFSlot> slot,
	std::vector<glm::vec3> positions,
	std::vector<uint32_t> indices,
	uint64_t sourceHash,
	const KMeshSDFBakeConfig& config,
	std::string cacheSavePath,
	std::string debugName)
{
	if (!slot || positions.empty() || indices.size() < 3)
	{
		return;
	}
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		if (!m_AcceptingAsyncBakes || m_StopAsyncWorker)
		{
			slot->cancelled.store(true, std::memory_order_release);
			return;
		}
		if (!m_AsyncWorker.joinable())
		{
			m_StopAsyncWorker = false;
			m_AsyncWorker = std::thread(&KMeshSDFManager::AsyncBakeWorkerLoop, this);
		}
		AsyncBakeJob job;
		job.slot = std::move(slot);
		job.positions = std::move(positions);
		job.indices = std::move(indices);
		job.sourceHash = sourceHash;
		job.config = config;
		job.cacheSavePath = std::move(cacheSavePath);
		job.debugName = std::move(debugName);
		m_AsyncQueue.push_back(std::move(job));
	}
	m_AsyncCV.notify_one();
}

void KMeshSDFManager::CancelAndJoinAsyncBakes()
{
	std::thread workerToJoin;
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		m_StopAsyncWorker = true;
		if (m_ActiveSlot)
		{
			m_ActiveSlot->cancelled.store(true, std::memory_order_release);
		}
		for (auto& queued : m_AsyncQueue)
		{
			if (queued.slot)
			{
				queued.slot->cancelled.store(true, std::memory_order_release);
			}
		}
		m_AsyncQueue.clear();
		if (m_AsyncWorker.joinable())
		{
			workerToJoin = std::move(m_AsyncWorker);
		}
	}
	m_AsyncCV.notify_all();
	if (workerToJoin.joinable())
	{
		workerToJoin.join();
	}
	{
		std::lock_guard<std::mutex> lock(m_AsyncMutex);
		m_StopAsyncWorker = false;
		m_ActiveBakeRunning = false;
		m_ActiveSlot.reset();
		m_ActiveBakeName.clear();
		m_ActiveBakeProgress.store(0.0f, std::memory_order_release);
	}
}

uint32_t KMeshSDFManager::GetPendingBakeCount() const
{
	std::lock_guard<std::mutex> lock(m_AsyncMutex);
	return static_cast<uint32_t>(m_AsyncQueue.size()) + (m_ActiveBakeRunning ? 1u : 0u);
}

std::string KMeshSDFManager::GetActiveBakeName() const
{
	std::lock_guard<std::mutex> lock(m_AsyncMutex);
	return m_ActiveBakeName;
}

void KMeshSDFManager::AsyncBakeWorkerLoop()
{
	const uint32_t hwThreads = std::max(1u, std::thread::hardware_concurrency());
	// Reserve 1 core for render/UI thread so the viewport stays smooth while baking huge scenes.
	const uint32_t bgThreads = (hwThreads > 2u) ? (hwThreads - 1u) : hwThreads;

	while (true)
	{
		AsyncBakeJob job;
		{
			std::unique_lock<std::mutex> lock(m_AsyncMutex);
			m_AsyncCV.wait(lock, [this]()
			{
				return m_StopAsyncWorker || !m_AsyncQueue.empty();
			});
			if (m_StopAsyncWorker)
			{
				m_ActiveBakeRunning = false;
				m_ActiveBakeName.clear();
				return;
			}
			job = std::move(m_AsyncQueue.front());
			m_AsyncQueue.pop_front();
			m_ActiveBakeRunning = true;
			m_ActiveSlot = job.slot;
			m_ActiveBakeName = job.debugName;
			m_ActiveBakeProgress.store(0.0f, std::memory_order_relaxed);
		}

		if (job.slot && !job.slot->cancelled.load(std::memory_order_acquire))
		{
			try
			{
				auto sdfData = std::make_shared<KMeshSDFData>();
				KMeshSDFBakeControl control{};
				control.cancel = &job.slot->cancelled;
				control.progress = &m_ActiveBakeProgress;
				control.debugName = job.debugName.c_str();
				control.maxThreads = bgThreads;

				if (KMeshSDFBaker::Bake(job.positions, job.indices, job.config, *sdfData, &control))
				{
					sdfData->sourceHash = job.sourceHash;
					if (!job.cacheSavePath.empty())
					{
						KMeshSDFCache::SaveToFile(job.cacheSavePath, *sdfData);
					}
					job.slot->Store(std::move(sdfData));
				}
			}
			catch (const std::exception& e)
			{
				if (KLog::Logger)
				{
					KG_LOGE(LM_RENDER, "Async MeshSDF bake failed for '%s': %s", job.debugName.c_str(), e.what());
				}
			}
			catch (...)
			{
				if (KLog::Logger)
				{
					KG_LOGE(LM_RENDER, "Async MeshSDF bake threw unknown exception for '%s'", job.debugName.c_str());
				}
			}
		}

		{
			std::lock_guard<std::mutex> lock(m_AsyncMutex);
			m_ActiveBakeRunning = false;
			m_ActiveSlot.reset();
			m_ActiveBakeName.clear();
			m_ActiveBakeProgress.store(0.0f, std::memory_order_relaxed);
		}
	}
}
