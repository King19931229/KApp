#include "KVulkanHeapAllocator.h"
#include "KVulkanGlobal.h"
#include "KVulkanHelper.h"
#include "KBase/Publish/KNumerical.h"
#include "KBase/Publish/KMath.h"
#include "KBase/Interface/IKLog.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include <mutex>

#define KVUALKAN_HEAP_TRUELY_ALLOC
//#define KVUALKAN_HEAP_BRUTE_CHECK

namespace KVulkanHeapAllocator
{
	struct BlockInfo;
	struct PageInfo;
	struct MemoryHeap;

	static VkDevice DEVICE = nullptr;
	static VkPhysicalDevice PHYSICAL_DEVICE = nullptr;

	static uint32_t MEMORY_TYPE_COUNT = 0;

	static std::vector<VkDeviceSize> MIN_PAGE_SIZE;
	static std::vector<VkDeviceSize> HEAP_REMAIN_SIZE;
	static std::vector<MemoryHeap*> MEMORY_TYPE_TO_HEAP;

	static VkDeviceSize ALLOC_FACTOR = 1024;
	static VkDeviceSize MAX_ALLOC_COUNT = 0;

	const static VkDeviceSize BLOCK_SIZE_FACTOR = 4;
	const static size_t RELEASE_MEMORY_TICK = 180;

	static std::mutex ALLOC_FREE_LOCK;
	static VkDeviceSize ReleaseUnusedPages(uint32_t memoryHeapIndex);

	enum MemoryAllocateType
	{
		MAT_DEFAULT,
		MAT_ACCELERATION_STRUCTURE,
		MAT_DEVICE_ADDRESS,
		MAT_COUNT
	};

	struct MemoryAllocateTypeProperty
	{
		bool needDeviceAddress;
	};

	static MemoryAllocateTypeProperty MEMORY_ALLOCATE_TYPE_PROPERITES[MAT_COUNT] =
	{
		// MAT_DEFAULT
		{ false },
		// MAT_ACCELERATION_STRUCTURE
		{ true },
		// MAT_DEVICE_ADDRESS
		{ true },
	};

	struct BlockInfo
	{
		// 本block在page的偏移量
		VkDeviceSize offset;

		// 本block大小
		VkDeviceSize size;
		int isFree;

		BlockInfo* pNext;
		BlockInfo* pPre;
		// 额外信息 用于释放时索引
		PageInfo* pParent;

		BlockInfo(PageInfo* _pParent)
		{
			assert(_pParent);
			isFree = true;
			offset = 0;
			size = 0;
			pNext = pPre = nullptr;
			pParent = _pParent;
		}
	};

	struct AllocationStatus
	{
		VkResult result = VK_SUCCESS;
		const char* call = nullptr;
		int line = 0;
	};

	struct MemoryHeap;
	struct PageInfo
	{
		VkDevice vkDevice;
#ifdef KVUALKAN_HEAP_TRUELY_ALLOC
		VkDeviceMemory vkMemroy;
#else
		void* vkMemroy;
#endif
		VkDeviceSize size;
		void* pMapped;

		MemoryAllocateType type;

		uint32_t memoryTypeIndex;
		uint32_t memoryHeapIndex;

		BlockInfo* pHead;

		PageInfo* pPre;
		PageInfo* pNext;
		
		// 额外信息
		MemoryHeap* pParent;
		int persistentMap;
		int noShare;

		size_t releaseMemoryCounter;

		PageInfo(MemoryHeap* _pParent,
			VkDevice _vkDevice,
			VkDeviceSize _size,
			MemoryAllocateType _type,
			uint32_t _memoryTypeIndex,
			uint32_t _memoryHeapIndex,
			int _persistentMap,
			int _noShare)
		{
			vkDevice = _vkDevice;
			size = _size;
			type = _type;

			pMapped = nullptr;

			memoryTypeIndex = _memoryTypeIndex;
			memoryHeapIndex = _memoryHeapIndex;

			vkMemroy = VK_NULL_HANDLE;
			pHead = nullptr;
			pPre = pNext = nullptr;	

			pParent = _pParent;
			persistentMap = _persistentMap;
			noShare = _noShare;

			releaseMemoryCounter = 0;
		}

		~PageInfo()
		{
			assert(vkMemroy == VK_NULL_HANDLE);
			assert(pMapped == nullptr);
		}

		void Check()
		{
#ifdef KVUALKAN_HEAP_BRUTE_CHECK
			if(pHead)
			{
				VkDeviceSize sum = 0;
				for(BlockInfo* p = pHead; p; p = p->pNext)
				{
					sum += p->size;
				}
				assert(sum == size);
			}
#endif
		}

		BlockInfo* Alloc(VkDeviceSize sizeToFit, VkDeviceSize alignment, AllocationStatus& status, const VkMemoryDedicatedAllocateInfo* dedicated = nullptr)
		{
			if(sizeToFit > size)
			{
				return nullptr;
			}
			if(vkMemroy == VK_NULL_HANDLE)
			{
				assert(pHead == nullptr);
				ReleaseUnusedPages(memoryHeapIndex);

#ifdef KVUALKAN_HEAP_TRUELY_ALLOC
				{
					VkMemoryAllocateInfo allocInfo = {};

					allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
					allocInfo.allocationSize = size;
					allocInfo.pNext = dedicated;
					VkMemoryAllocateFlagsInfo allocFlagsInfo = {};
					allocInfo.memoryTypeIndex = memoryTypeIndex;

					if (MEMORY_ALLOCATE_TYPE_PROPERITES[type].needDeviceAddress)
					{
						allocFlagsInfo.pNext = dedicated;
						// If the buffer has VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT set we also need to enable the appropriate flag during allocation
						allocFlagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
						allocFlagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT_KHR;
						allocInfo.pNext = &allocFlagsInfo;
					}

					status = { vkAllocateMemory(DEVICE, &allocInfo, nullptr, &vkMemroy), "vkAllocateMemory", __LINE__ };
					if (status.result != VK_SUCCESS)
					{
						vkMemroy = VK_NULL_HANDLE;
						return nullptr;
					}
					HEAP_REMAIN_SIZE[memoryHeapIndex] -= size;

					if (persistentMap)
					{
						assert(!pMapped);
						status = { vkMapMemory(DEVICE, vkMemroy, 0, size, 0, &pMapped), "vkMapMemory", __LINE__ };
						if (status.result != VK_SUCCESS)
						{
							pMapped = nullptr;
							Clear();
							return nullptr;
						}
					}
				}
#else
				{
					vkMemroy = malloc((size_t)size);
				}
#endif

				pHead = KNEW BlockInfo(this);
				pHead->isFree = true;
				pHead->offset = 0;
				pHead->pPre = pHead->pNext = nullptr;
				pHead->size = size;
				pHead->pParent = this;

				// 把多余的空间分裂出来
				Split(pHead, 0, sizeToFit);
				// 已被占用
				pHead->isFree = false;

				Check();
				return pHead;
			}
			else
			{
				assert(pHead);

				VkDeviceSize offset = 0;
				VkDeviceSize extraSize = 0;
				BlockInfo* pTemp = Find(sizeToFit, alignment, &offset, &extraSize);
				if(pTemp)
				{
					// 把多余的空间分裂出来
					Split(pTemp, offset, sizeToFit);
					// 已被占用
					pTemp->isFree = false;

					Check();

					return pTemp;
				}
				Check();
				return nullptr;
			}
		}

		void Free(BlockInfo* pBlock)
		{
			assert(pBlock->pParent == this);
			assert(!pBlock->isFree);
			assert(pHead);
			// 已被释放
			pBlock->isFree = true;
			// 与前后的freeblock合并
			Trim(pBlock);
			// 只剩下最后一个节点
			if (pHead->pNext == nullptr)
			{
				releaseMemoryCounter = 0;
			}
		}

		bool IsUnused() const
		{
			return pHead && pHead->isFree && !pHead->pNext;
		}

		void Tick()
		{
			if (IsUnused())
			{
				assert(pHead->offset == 0 && pHead->size == size);
				++releaseMemoryCounter;
				if (releaseMemoryCounter >= RELEASE_MEMORY_TICK)
				{
					Clear();
				}
			}
		}

		// 释放掉freeblock
		void Trim()
		{
			BlockInfo* pTemp = pHead;
			while(pTemp)
			{
				Trim(pTemp);
				pTemp = pTemp->pNext;
			}
		}

		void Clear()
		{
			if(vkMemroy)
			{
#ifdef KVUALKAN_HEAP_TRUELY_ALLOC
				if (pMapped)
				{
					vkUnmapMemory(vkDevice, vkMemroy);
				}
				vkFreeMemory(vkDevice, vkMemroy, nullptr);
				HEAP_REMAIN_SIZE[memoryHeapIndex] += size;
#else
				free(vkMemroy);
#endif
				vkMemroy = VK_NULL_HANDLE;
			}
			pMapped = nullptr;
			releaseMemoryCounter = 0;

			for(BlockInfo* p = pHead; p != nullptr;)
			{
				BlockInfo* pNext = p->pNext;
				SAFE_DELETE(p);
				p = pNext;
			}
			pHead = nullptr;
		}

		BlockInfo* Find(VkDeviceSize sizeToFit, VkDeviceSize alignment, VkDeviceSize* pOffset, VkDeviceSize* pExtraSize)
		{
			BlockInfo* pTemp = pHead;
			while(pTemp)
			{
				if(pTemp->isFree && pTemp->size >= sizeToFit)
				{
					VkDeviceSize offset = (pTemp->offset % alignment) ? pTemp->offset + alignment - (pTemp->offset % alignment) : pTemp->offset;
					VkDeviceSize extraSize = offset - pTemp->offset + sizeToFit;
					assert(offset % alignment == 0);
					if(extraSize <= pTemp->size)
					{
						if(pOffset)
						{
							*pOffset = offset;
						}
						if(pExtraSize)
						{
							*pExtraSize = extraSize;
						}
						return pTemp;
					}
				}
				pTemp = pTemp->pNext;
			}
			return nullptr;
		}

		bool HasSpace(VkDeviceSize sizeToFit, VkDeviceSize alignment)
		{
			if(pHead)
			{
				return Find(sizeToFit, alignment, nullptr, nullptr) != nullptr;
			}
			else
			{
				return sizeToFit <= size;
			}
		}

		static void Split(BlockInfo* pBlock, VkDeviceSize offset, VkDeviceSize sizeToFit)
		{
			assert(pBlock->isFree && pBlock->size >= sizeToFit);
			if(pBlock->isFree && pBlock->size >= sizeToFit)
			{
				if(offset > 0)
				{
					BlockInfo* pPre = KNEW BlockInfo(pBlock->pParent);

					pPre->pPre = pBlock->pPre;
					if(pPre->pPre)
						pPre->pPre->pNext = pPre;

					pPre->pNext = pBlock;
					pBlock->pPre = pPre;

					if(pBlock == pBlock->pParent->pHead)
					{
						pBlock->pParent->pHead = pPre;
					}

					pPre->isFree = true;
					pPre->offset = pBlock->offset;
					pPre->size = offset - pBlock->offset;

					pBlock->offset += pPre->size;
					pBlock->size -= pPre->size;
				}

				VkDeviceSize remainSize = pBlock->size - sizeToFit;

				BlockInfo* pNext = pBlock->pNext;
				// 如果下一个block可以拿掉剩余空间
				if(pNext && pNext->isFree)
				{
					pNext->offset -= remainSize;
					pNext->size += remainSize;
				}
				// 否则分裂多一个block来记录剩余空间
				else if(remainSize > 0)
				{
					// 把剩余的空间分配到新节点上
					BlockInfo* pNewBlock = KNEW BlockInfo(pBlock->pParent);
					pNewBlock->isFree = true;
					pNewBlock->size = remainSize;
					pNewBlock->offset = pBlock->offset + sizeToFit;

					pNewBlock->pNext = pNext;
					pNewBlock->pPre = pBlock;

					if(pNext)
						pNext->pPre = pNewBlock;
					pBlock->pNext = pNewBlock;
				}

				// 重新分配本block空间
				pBlock->size = sizeToFit;
			}
		}

		static void Trim(BlockInfo* pBlock)
		{
			assert(pBlock->isFree);
			BlockInfo* pTemp = nullptr;
			if(pBlock->isFree)
			{
				// 与后面的freeblock合并
				while(pBlock->pNext && pBlock->pNext->isFree)
				{
					pBlock->size += pBlock->pNext->size;

					pTemp = pBlock->pNext;
					pBlock->pNext = pTemp->pNext;

					if(pTemp->pNext)
					{
						pTemp->pNext->pPre = pBlock;
					}
					SAFE_DELETE(pTemp);
				}
				// 与前面的freeblock合并
				while(pBlock->pPre && pBlock->pPre->isFree)
				{
					pBlock->size += pBlock->pPre->size;
					pBlock->offset = pBlock->pPre->offset;

					pTemp = pBlock->pPre;
					pBlock->pPre = pTemp->pPre;

					if(pTemp->pPre)
					{
						pTemp->pPre->pNext = pBlock;
					}
					SAFE_DELETE(pTemp);
				}
				// 成为头结点
				if(pBlock->pPre == nullptr)
				{
					assert(pBlock->pParent);
					pBlock->pParent->pHead = pBlock;
				}
			}
		}
	};

	struct MemoryHeap
	{
		VkDevice vkDevice;
		uint32_t memoryTypeIndex;
		uint32_t memoryHeapIndex;

		PageInfo* pHead[MAT_COUNT];
		PageInfo* pNoShareHead[MAT_COUNT];
		VkDeviceSize lastPageSize[MAT_COUNT];
		VkDeviceSize totalPageSize[MAT_COUNT];

		MemoryHeap(VkDevice _device, uint32_t _memoryTypeIndex, uint32_t _memoryHeapIndex)
		{
			vkDevice = _device;
			memoryTypeIndex = _memoryTypeIndex;
			memoryHeapIndex = _memoryHeapIndex;
			for (uint32_t i = 0; i < MAT_COUNT; ++i)
			{
				pHead[i] = nullptr;
				pNoShareHead[i] = nullptr;
				lastPageSize[i] = 0;
				totalPageSize[i] = 0;
			}
		}

		void Check()
		{
#ifdef KVUALKAN_HEAP_BRUTE_CHECK
			for (uint32_t i = 0; i < MAT_COUNT; ++i)
			{
				if (pHead[i])
				{
					VkDeviceSize sum = 0;
					for (PageInfo* p = pHead[i]; p; p = p->pNext)
					{
						p->Check();
						sum += p->size;
					}
					assert(sum == totalPageSize[i]);
				}
			}
#endif
		}

		void Tick()
		{
			std::lock_guard<decltype(ALLOC_FREE_LOCK)> guard(ALLOC_FREE_LOCK);

			for (uint32_t i = 0; i < MAT_COUNT; ++i)
			{
				for (PageInfo* page = pHead[i]; page; page = page->pNext)
				{
					page->Tick();
				}
			}
		}

		void Clear()
		{
			PageInfo* pTemp = nullptr;

			for (uint32_t i = 0; i < MAT_COUNT; ++i)
			{
				lastPageSize[i] = totalPageSize[i] = 0;

				pTemp = pHead[i];
				while (pTemp)
				{
					PageInfo* pNext = pTemp->pNext;
					pTemp->Clear();
					SAFE_DELETE(pTemp);
					pTemp = pNext;
				}

				pTemp = pNoShareHead[i];
				while (pTemp)
				{
					PageInfo* pNext = pTemp->pNext;
					pTemp->Clear();
					SAFE_DELETE(pTemp);
					pTemp = pNext;
				}
			}
		}

		VkDeviceSize NewPageSize(MemoryAllocateType type)
		{
			VkDeviceSize newSize = lastPageSize[type] ? lastPageSize[type] << 1 : MIN_PAGE_SIZE[memoryHeapIndex];
			newSize = std::max(MIN_PAGE_SIZE[memoryHeapIndex], newSize);
			return newSize;
		}

		BlockInfo* Alloc(VkDeviceSize sizeToFit, VkDeviceSize alignment, bool persistentMap, const VkMemoryDedicatedAllocateInfo* dedicated, MemoryAllocateType type, AllocationStatus& status)
		{
			std::lock_guard<decltype(ALLOC_FREE_LOCK)> guard(ALLOC_FREE_LOCK);

			if (dedicated)
			{
				PageInfo* pPage = KNEW PageInfo(this, vkDevice, sizeToFit, type, memoryTypeIndex, memoryHeapIndex, persistentMap, true);
				BlockInfo* pBlock = pPage->Alloc(sizeToFit, alignment, status, dedicated);
				if (!pBlock)
				{
					SAFE_DELETE(pPage);
					return nullptr;
				}

				pPage->pNext = pNoShareHead[type];
				if(pNoShareHead[type])
				{
					pNoShareHead[type]->pPre = pPage;
				}
				pNoShareHead[type] = pPage;

				assert(pBlock && !pBlock->isFree);
				return pBlock;
			}
			else
			{
				alignment = KNumerical::LCM(alignment, ALLOC_FACTOR);
				const VkDeviceSize minSize = KMath::DivideAndRoundUp(sizeToFit, ALLOC_FACTOR) * ALLOC_FACTOR;
				// Host-visible / ReBAR pools (e.g. small per-frame UBOs/SSBOs on heap=0 memType=4)
				// hold only a few hundred KB; cap their shared page at 4 MiB instead of 32 MiB.
				const VkDeviceSize rawMinPage = MIN_PAGE_SIZE[memoryHeapIndex];
				const VkDeviceSize minPage = persistentMap ? std::min<VkDeviceSize>(rawMinPage, 4ull << 20) : rawMinPage;
				// Large allocations (>= half of minPage) get an exact-sized page to avoid tail waste
				// and allow immediate VRAM reclamation on free/resize; smaller allocations sub-allocate
				// densely inside shared minPage blocks (avoiding 15k+ separate vkAllocateMemory calls).
				const bool useExactPage = (minPage > 0) && (minSize >= (minPage >> 1));

				PageInfo* pPage = nullptr;
				if (useExactPage)
				{
					for (PageInfo* pTemp = pHead[type]; pTemp; pTemp = pTemp->pNext)
					{
						if (pTemp->vkMemroy == VK_NULL_HANDLE && pTemp->size >= minSize)
						{
							pPage = pTemp;
							break;
						}
					}
				}
				else
				{
					pPage = Find(sizeToFit, alignment, type, persistentMap);
				}
				if(!pPage)
				{
					// 当前所有page里找不到足够空间 分配一个新的插入到最后 保证heap总空间2倍递增
					while (true)
					{
						pPage = Nail(type);
						VkDeviceSize newSize = NewPageSize(type);
						if (newSize < minSize)
						{
							newSize = std::max(minSize, minPage);
						}

						lastPageSize[type] = newSize;
						totalPageSize[type] += newSize;

						PageInfo* pNewPage = KNEW PageInfo(this, vkDevice, newSize, type, memoryTypeIndex, memoryHeapIndex, persistentMap, false);

						if(pPage)
							pPage->pNext = pNewPage;
						pNewPage->pPre = pPage;
						pNewPage->pNext = nullptr;

						// 头结点
						if(pHead[type] == nullptr)
						{
							pHead[type] = pNewPage;
						}

						if(pNewPage->size >= minSize)
						{
							pPage = pNewPage;
							break;
						}
					}
				}

				// 把多余的空间分裂出来 尽量节省实际分配的内存
				if(pPage->vkMemroy == VK_NULL_HANDLE)
				{
					// Ensure an unallocated (freed/merged) page adopts the requested persistentMap mode
					// before allocating VkDeviceMemory so mapped & unmapped allocations never share a VkDeviceMemory.
					pPage->persistentMap = persistentMap ? 1 : 0;
					VkDeviceSize targetPageSize = useExactPage ? minSize : std::max(minSize, minPage);
					VkDeviceSize newPageSize = std::min(pPage->size, targetPageSize);
					Split(pPage, newPageSize);
				}
				BlockInfo* pBlock = pPage->Alloc(sizeToFit, alignment, status);
				if (!pBlock && pPage->vkMemroy == VK_NULL_HANDLE && minSize < pPage->size)
				{
					Split(pPage, minSize);
					pBlock = pPage->Alloc(sizeToFit, alignment, status);
				}

				Check();
				return pBlock;
			}
		}

		void Free(BlockInfo* pBlock)
		{
			std::lock_guard<decltype(ALLOC_FREE_LOCK)> guard(ALLOC_FREE_LOCK);

			assert(pBlock->pParent != nullptr);
			PageInfo* pPage = pBlock->pParent;
			assert(pPage->pParent == this);

			MemoryAllocateType type = pPage->type;
			// 特殊情况只能独占一个vkAllocateMemory特殊处理 这里连同page同时删除
			if(pPage->noShare)
			{
				if(pPage == pNoShareHead[type])
				{
					pNoShareHead[type] = pPage->pNext;
				}
				if(pPage->pPre)
				{
					pPage->pPre->pNext = pPage->pNext;
				}
				if(pPage->pNext)
				{
					pPage->pNext->pPre = pPage->pPre;
				}
				pPage->Clear();
				SAFE_DELETE(pPage);
				Check();
			}
			else
			{
				pPage->Free(pBlock);
				Check();
				// 空间为空 尝试合并临近page
				if(pPage->vkMemroy == VK_NULL_HANDLE)
				{
					Trim(pPage);
				}
				Check();
			}
		}

		PageInfo* Find(VkDeviceSize sizeToFit, VkDeviceSize alignment, MemoryAllocateType type, bool persistentMap)
		{
			PageInfo* pTemp = pHead[type];
			while(pTemp)
			{
				if(pTemp->size >= sizeToFit &&
					(pTemp->vkMemroy == VK_NULL_HANDLE || (pTemp->persistentMap != 0) == persistentMap))
				{
					if(pTemp->HasSpace(sizeToFit, alignment))
					{
						return pTemp;
					}
				}
				pTemp = pTemp->pNext;
			}
			return nullptr;
		}

		PageInfo* Nail(MemoryAllocateType type)
		{
			PageInfo* pTemp = pHead[type];
			while(pTemp && pTemp->pNext)
			{
				pTemp = pTemp->pNext;
			}
			return pTemp;
		}

		static void Trim(PageInfo* pPage)
		{
			assert(pPage->vkMemroy == VK_NULL_HANDLE);
			PageInfo* pTemp = nullptr;
			if(pPage->vkMemroy == VK_NULL_HANDLE)
			{
				// 与后面的freepage合并
				while(pPage->pNext && pPage->pNext->vkMemroy == VK_NULL_HANDLE)
				{
					pPage->size += pPage->pNext->size;

					pTemp = pPage->pNext;
					pPage->pNext = pTemp->pNext;

					if(pTemp->pNext)
					{
						pTemp->pNext->pPre = pPage;
					}
					SAFE_DELETE(pTemp);
					pPage->Check();
				}
				// 与前面的freepage合并
				while(pPage->pPre && pPage->pPre->vkMemroy == VK_NULL_HANDLE)
				{
					pPage->size += pPage->pPre->size;

					pTemp = pPage->pPre;
					pPage->pPre = pTemp->pPre;

					if(pTemp->pPre)
					{
						pTemp->pPre->pNext = pPage;
					}
					SAFE_DELETE(pTemp);
					pPage->Check();
				}
				// 成为头结点
				if(pPage->pPre == nullptr)
				{
					assert(pPage->pParent);
					MemoryAllocateType type = pPage->type;
					pPage->pParent->pHead[type] = pPage;
				}
			}
		}

		static void Split(PageInfo* pPage, VkDeviceSize sizeToFit)
		{
			assert(pPage->vkMemroy == VK_NULL_HANDLE && pPage->size >= sizeToFit);
			if(pPage->vkMemroy == VK_NULL_HANDLE && pPage->size >= sizeToFit)
			{
				// page的新大小不是ALLOC_FACTOR的整数倍 无法分裂
				if(sizeToFit % ALLOC_FACTOR != 0)
				{
					return;
				}

				VkDeviceSize remainSize = pPage->size - sizeToFit;

				PageInfo* pNext = pPage->pNext;
				// 如果下一个page可以拿掉剩余空间
				if(pNext && pNext->vkMemroy == VK_NULL_HANDLE)
				{
					pNext->size += remainSize;
				}
				// 否则分裂多一个page来记录剩余空间
				else if(remainSize > 0)
				{
					// 把剩余的空间分配到新节点上
					PageInfo* pNewPage = KNEW PageInfo(pPage->pParent, pPage->vkDevice, remainSize, pPage->type, pPage->memoryTypeIndex, pPage->memoryHeapIndex, pPage->persistentMap, pPage->noShare);
					pNewPage->vkMemroy = VK_NULL_HANDLE;
					pNewPage->size = remainSize;

					pNewPage->pNext = pNext;
					pNewPage->pPre = pPage;

					if(pNext)
						pNext->pPre = pNewPage;
					pPage->pNext = pNewPage;
				}

				// 重新分配本page空间
				pPage->size = sizeToFit;
			}
		}
	};

	static VkDeviceSize ReleaseUnusedPages(uint32_t memoryHeapIndex)
	{
		VkDeviceSize released = 0;
		for (MemoryHeap* heap : MEMORY_TYPE_TO_HEAP)
		{
			if (heap->memoryHeapIndex != memoryHeapIndex) continue;
			for (uint32_t type = 0; type < MAT_COUNT; ++type)
			{
				for (PageInfo* page = heap->pHead[type]; page; page = page->pNext)
				{
					if (page->IsUnused())
					{
						released += page->size;
						page->Clear();
					}
				}
			}
		}
		return released;
	}

	VkDeviceSize ReleaseUnusedPages()
	{
		std::lock_guard<decltype(ALLOC_FREE_LOCK)> guard(ALLOC_FREE_LOCK);
		VkDeviceSize released = 0;
		for (uint32_t heapIndex = 0; heapIndex < HEAP_REMAIN_SIZE.size(); ++heapIndex)
		{
			released += ReleaseUnusedPages(heapIndex);
		}
		return released;
	}

	bool Init()
	{
		if(KVulkanGlobal::deviceReady)
		{
			DEVICE = KVulkanGlobal::device;
			PHYSICAL_DEVICE = KVulkanGlobal::physicalDevice;

			const VkPhysicalDeviceProperties& deviceProperties = KVulkanGlobal::deviceProperties;

			MAX_ALLOC_COUNT = deviceProperties.limits.maxMemoryAllocationCount;
			/*
			Linear buffer 0xXX is aliased with non-linear image 0xXX which may indicate a bug.
			For further info refer to the Buffer-Image Granularity section of the Vulkan specification. >
			(https://www.khronos.org/registry/vulkan/specs/1.0-extensions/xhtml/vkspec.html#resources-bufferimagegranularity)
			*/
			// 由于这里image与buffer共享同一份VkDeviceMemory 因此每次分配占用的空间大小必须是该factor的整数倍
			ALLOC_FACTOR = deviceProperties.limits.bufferImageGranularity;

			VkPhysicalDeviceMemoryProperties memoryProperties = {};
			vkGetPhysicalDeviceMemoryProperties(PHYSICAL_DEVICE, &memoryProperties);

			MEMORY_TYPE_COUNT = memoryProperties.memoryTypeCount;
			MEMORY_TYPE_TO_HEAP.resize(memoryProperties.memoryTypeCount);
			for(uint32_t memTypeIdx = 0; memTypeIdx < memoryProperties.memoryTypeCount; ++memTypeIdx)
			{
				uint32_t memHeapIndex = memoryProperties.memoryTypes[memTypeIdx].heapIndex;
				MEMORY_TYPE_TO_HEAP[memTypeIdx] = KNEW MemoryHeap(KVulkanGlobal::device, memTypeIdx, memHeapIndex);
			}

			HEAP_REMAIN_SIZE.resize(memoryProperties.memoryHeapCount);
			MIN_PAGE_SIZE.resize(memoryProperties.memoryHeapCount);

			for(uint32_t memHeapIdx = 0; memHeapIdx < memoryProperties.memoryHeapCount; ++memHeapIdx)
			{
				HEAP_REMAIN_SIZE[memHeapIdx] = memoryProperties.memoryHeaps[memHeapIdx].size;
				// Clamp effective allocation budget because drivers such as NVIDIA report
				// maxMemoryAllocationCount == UINT32_MAX, which previously drove MIN_PAGE_SIZE to
				// 16 bytes and forced 15,000+ individual vkAllocateMemory() calls (WDDM overhead & OOM).
				const VkDeviceSize effectiveMaxAllocs = std::min<VkDeviceSize>(std::max<VkDeviceSize>(MAX_ALLOC_COUNT, 1), 4096u);
				const VkDeviceSize computedPage = BLOCK_SIZE_FACTOR * KNumerical::Pow2GreaterEqual(
					std::max<VkDeviceSize>(1, memoryProperties.memoryHeaps[memHeapIdx].size * memoryProperties.memoryHeapCount / effectiveMaxAllocs));
				const VkDeviceSize targetFloor = (HEAP_REMAIN_SIZE[memHeapIdx] >= (512ull << 20)) ? (32ull << 20) : (8ull << 20);
				const VkDeviceSize targetCeil = 64ull << 20;
				const VkDeviceSize clampedPage = std::max(targetFloor, std::min(computedPage, targetCeil));
				MIN_PAGE_SIZE[memHeapIdx] = std::min(HEAP_REMAIN_SIZE[memHeapIdx], clampedPage);
			}

			return true;
		}
		else
		{
#ifdef KVUALKAN_HEAP_TRUELY_ALLOC
			return false;
#else
			MEMORY_TYPE_COUNT = 1;
			MEMORY_TYPE_TO_HEAP.resize(1);
			MEMORY_TYPE_TO_HEAP[0] = KNEW MemoryHeap(KVulkanGlobal::device, 0, 0);
			HEAP_REMAIN_SIZE.resize(1);
			HEAP_REMAIN_SIZE[0] = static_cast<VkDeviceSize>(512U * 1024U * 1024U);
			MIN_PAGE_SIZE.resize(1);
			MIN_PAGE_SIZE[0] = static_cast<VkDeviceSize>(1);
			MAX_PAGE_SIZE.resize(1);
			MAX_PAGE_SIZE[0] = static_cast<VkDeviceSize>(512U * 1024U * 1024U);
			return true;
#endif
		}
	}

	static bool IsVramReportEnabled()
	{
#ifdef _WIN32
		char* val = nullptr;
		size_t len = 0;
		const bool set = (_dupenv_s(&val, &len, "KAPP_VRAM_REPORT") == 0 && val && val[0] != '\0');
		if (val) std::free(val);
		return set;
#else
		const char* val = std::getenv("KAPP_VRAM_REPORT");
		return val && val[0] != '\0';
#endif
	}

	static void DumpHeapStatsUnlocked(const char* reason)
	{
		std::fprintf(stderr, "=== KVulkanHeapAllocator Stats (%s) ALLOC_FACTOR=%llu ===\n",
			reason ? reason : "", (unsigned long long)ALLOC_FACTOR);
		for (uint32_t h = 0; h < HEAP_REMAIN_SIZE.size(); ++h)
		{
			std::fprintf(stderr, "  Heap[%u]: minPage=%.2f MiB remain=%.2f MiB\n",
				h, MIN_PAGE_SIZE[h] / (1024.0 * 1024.0), HEAP_REMAIN_SIZE[h] / (1024.0 * 1024.0));
		}
		for (uint32_t mt = 0; mt < MEMORY_TYPE_COUNT; ++mt)
		{
			MemoryHeap* heap = MEMORY_TYPE_TO_HEAP[mt];
			if (!heap) continue;
			for (uint32_t t = 0; t < MAT_COUNT; ++t)
			{
				uint64_t allocBytes = 0, usedBytes = 0, freeBytes = 0, unusedPageBytes = 0, dedBytes = 0;
				uint32_t livePages = 0, unusedPages = 0, dedPages = 0, blockCount = 0;
				for (PageInfo* p = heap->pHead[t]; p; p = p->pNext)
				{
					if (p->vkMemroy == VK_NULL_HANDLE) continue;
					++livePages;
					allocBytes += p->size;
					if (p->IsUnused()) { ++unusedPages; unusedPageBytes += p->size; }
					for (BlockInfo* b = p->pHead; b; b = b->pNext)
					{
						if (b->isFree) freeBytes += b->size;
						else { usedBytes += b->size; ++blockCount; }
					}
				}
				for (PageInfo* p = heap->pNoShareHead[t]; p; p = p->pNext)
				{
					if (p->vkMemroy == VK_NULL_HANDLE) continue;
					++dedPages;
					dedBytes += p->size;
				}
				if (livePages || dedPages)
				{
					std::fprintf(stderr,
						"  memType=%u(heap=%u) mat=%u: sharedPages=%u(unused=%u/%.1fMiB) alloc=%.1fMiB used=%.1fMiB(blocks=%u) freeInPages=%.1fMiB | dedPages=%u(%.1fMiB)\n",
						mt, heap->memoryHeapIndex, t, livePages, unusedPages, unusedPageBytes / (1024.0 * 1024.0),
						allocBytes / (1024.0 * 1024.0), usedBytes / (1024.0 * 1024.0), blockCount,
						freeBytes / (1024.0 * 1024.0), dedPages, dedBytes / (1024.0 * 1024.0));
					if (heap->memoryHeapIndex == 0 && usedBytes >= (64ull << 20))
					{
						std::vector<uint64_t> sizes;
						for (PageInfo* p = heap->pHead[t]; p; p = p->pNext)
						{
							if (p->vkMemroy == VK_NULL_HANDLE) continue;
							for (BlockInfo* b = p->pHead; b; b = b->pNext)
							{
								if (!b->isFree) sizes.push_back(b->size);
							}
						}
						std::sort(sizes.begin(), sizes.end(), [](uint64_t a, uint64_t b) { return a > b; });
						std::fprintf(stderr, "    top blocks (MiB):");
						for (size_t k = 0; k < std::min<size_t>(sizes.size(), 15); ++k)
						{
							std::fprintf(stderr, " %.1f", sizes[k] / (1024.0 * 1024.0));
						}
						std::fprintf(stderr, "\n");
					}
				}
			}
		}
	}

	bool UnInit()
	{
		if (IsVramReportEnabled())
		{
			DumpHeapStatsUnlocked("UnInit");
		}
		for(uint32_t memoryTypeIndex = 0; memoryTypeIndex < MEMORY_TYPE_COUNT; ++memoryTypeIndex)
		{
			MemoryHeap* pHeap = MEMORY_TYPE_TO_HEAP[memoryTypeIndex];
			if(pHeap)
			{
				pHeap->Clear();
				SAFE_DELETE(pHeap);
			}
		}

		MEMORY_TYPE_COUNT = 0;
		MEMORY_TYPE_TO_HEAP.clear();
		HEAP_REMAIN_SIZE.clear();
		MIN_PAGE_SIZE.clear();

		return true;
	}

	bool Tick()
	{
		static uint32_t s_TickCount = 0;
		++s_TickCount;
		if (s_TickCount == 8 && IsVramReportEnabled())
		{
			std::lock_guard<decltype(ALLOC_FREE_LOCK)> guard(ALLOC_FREE_LOCK);
			DumpHeapStatsUnlocked("Tick8_Live");
		}
		for (uint32_t memoryTypeIndex = 0; memoryTypeIndex < MEMORY_TYPE_COUNT; ++memoryTypeIndex)
		{
			MemoryHeap* pHeap = MEMORY_TYPE_TO_HEAP[memoryTypeIndex];
			if (pHeap)
			{
				pHeap->Tick();
			}
		}
		return true;
	}

	bool Alloc(VkDeviceSize size, VkDeviceSize alignment, uint32_t memoryTypeIndex, VkMemoryPropertyFlags memoryUsage, VkBufferUsageFlags bufferUsage, const VkMemoryDedicatedAllocateInfo* dedicated, AllocInfo& info, bool allowFailure)
	{
		info = AllocInfo();
		if(memoryTypeIndex < MEMORY_TYPE_COUNT)
		{
			MemoryHeap* pHeap = MEMORY_TYPE_TO_HEAP[memoryTypeIndex];

			MemoryAllocateType type = MAT_DEFAULT;

			if (bufferUsage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
			{
				type = MAT_DEVICE_ADDRESS;
			}

			// 光追加速结构不能够与其他资源共享VkDeviceMemory
			if (bufferUsage & VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR)
			{
				type = MAT_ACCELERATION_STRUCTURE;
			}

			bool persistentMap = (memoryUsage & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;

			AllocationStatus status;
			info.internalData = pHeap->Alloc(size, alignment, persistentMap, dedicated, type, status);
			if (!info.internalData)
			{
				// Reclaim unused pages across all heaps before giving up or falling back.
				if (ReleaseUnusedPages() > 0)
				{
					info.internalData = pHeap->Alloc(size, alignment, persistentMap, dedicated, type, status);
				}
			}
			if (!info.internalData)
			{
				if (allowFailure)
				{
					return false;
				}
				std::fprintf(stderr, "Vulkan allocation failed: bytes=%llu heap=%u type=%u\n",
					(unsigned long long)size, pHeap->memoryHeapIndex, memoryTypeIndex);
				{
					std::lock_guard<decltype(ALLOC_FREE_LOCK)> guard(ALLOC_FREE_LOCK);
					DumpHeapStatsUnlocked("OOM");
				}
				KVulkanCheckOOM(status.result, status.call, __FILE__, status.line);
			}

			if(info.internalData)
			{
				BlockInfo* pBlock = (BlockInfo*)info.internalData;
				PageInfo* pPage = (PageInfo*)pBlock->pParent;

				info.vkMemroy = static_cast<VkDeviceMemory>(pPage->vkMemroy);
				info.vkOffset = pBlock->offset;

				if (pPage->persistentMap)
				{
					info.pMapped = POINTER_OFFSET(pPage->pMapped, pBlock->offset);
				}
				else
				{
					info.pMapped = nullptr;
				}

				return true;
			}
		}
		return false;
	}

	bool Free(const AllocInfo& data)
	{
		BlockInfo* pBlock = (BlockInfo*)data.internalData;
		if(pBlock)
		{
			MemoryHeap* pHeap = pBlock->pParent->pParent;
			pHeap->Free(pBlock);
			return true;
		}
		return false;
	}
}