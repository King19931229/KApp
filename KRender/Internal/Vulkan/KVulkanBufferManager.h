#pragma once
#include "KVulkanBuffer.h"
#include <atomic>
#include <list>
#include <mutex>

struct KVulkanBufferTicket
{
	struct Allocation
	{
		KVulkanBuffer buffer;
		uint64_t frameNum = 0;
		bool occupied = false;
	};
	std::list<Allocation> buffers;
	struct
	{
		KVulkanBuffer* buffer = nullptr;
		uint64_t size = 0;
	} current;
	VkBufferUsageFlags usages = 0;
	uint64_t bufferSize = 0;
	bool hostVisible = false;
	bool hostReadback = false;
	bool retired = false;
	std::string name;

	static constexpr uint64_t INVALID_REQUEST_FRAME = UINT64_MAX;
	struct
	{
		std::atomic<KVulkanBuffer*> buffer{ nullptr };
		std::atomic<uint64_t> frameNum{ INVALID_REQUEST_FRAME };
	} frameRequest;
};

class KVulkanBufferManager
{
protected:
	std::list<KVulkanBufferTicket> m_Tickets;
	std::mutex m_Lock;
	void DestroyUnusedTickets();
public:
	~KVulkanBufferManager();
	KVulkanBufferTicket* Create(VkBufferUsageFlags usages, const void* data, uint64_t bufferSize, bool hostVisible, bool hostReadback = false);
	KVulkanBufferTicket* Create(VkBufferUsageFlags usages, bool hostVisible, bool hostReadback = false);
	KVulkanBuffer& Request(KVulkanBufferTicket* ticket, const void* initialData);
	KVulkanBuffer* RequestUpload(KVulkanBufferTicket* ticket, uint64_t size, uint64_t frameNum);
	void CommitUpload(KVulkanBufferTicket* ticket, KVulkanBuffer* buffer, uint64_t size);
	void CancelUpload(KVulkanBufferTicket* ticket, KVulkanBuffer* buffer);
	void ClearCurrent(KVulkanBufferTicket* ticket);
	KVulkanBuffer* GetCurrentBuffer(KVulkanBufferTicket* ticket);
	uint64_t GetCurrentSize(KVulkanBufferTicket* ticket);
	void Destroy(KVulkanBufferTicket* ticket);
	void RecycleFrameAllocations(uint64_t completedFrame);
	void SetDebugName(KVulkanBufferTicket* ticket, const char* name);
	void UnInit();
};
