#include "KVulkanBufferManager.h"
#include "Internal/KRenderGlobal.h"

static void InvalidateFrameRequest(KVulkanBufferTicket& ticket)
{
	ticket.frameRequest.frameNum.store(KVulkanBufferTicket::INVALID_REQUEST_FRAME, std::memory_order_release);
}

static KVulkanBuffer& PublishFrameRequest(KVulkanBufferTicket& ticket, KVulkanBuffer& buffer, uint64_t frameNum)
{
	if (ticket.hostVisible && ticket.bufferSize)
	{
		// A reader that sees the replacement pointer also sees the invalidation on its frame recheck.
		InvalidateFrameRequest(ticket);
		ticket.frameRequest.buffer.store(&buffer, std::memory_order_release);
		ticket.frameRequest.frameNum.store(frameNum, std::memory_order_release);
	}
	return buffer;
}

KVulkanBufferManager::~KVulkanBufferManager()
{
	ASSERT_RESULT(m_Tickets.empty());
}

KVulkanBufferTicket* KVulkanBufferManager::Create(VkBufferUsageFlags usages, const void* data, uint64_t bufferSize, bool hostVisible, bool hostReadback)
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	m_Tickets.emplace_back();
	KVulkanBufferTicket& ticket = m_Tickets.back();
	ticket.usages = usages;
	ticket.bufferSize = bufferSize;
	ticket.hostVisible = hostVisible;
	ticket.hostReadback = hostReadback;
	if (bufferSize)
	{
		ticket.buffers.emplace_back();
		if (!ticket.buffers.back().buffer.InitDevice(usages, data, bufferSize, hostVisible, hostReadback))
		{
			ticket.buffers.back().buffer.UnInit();
			m_Tickets.pop_back();
			return nullptr;
		}
		ticket.current = { &ticket.buffers.back().buffer, bufferSize };
	}
	return &ticket;
}

KVulkanBufferTicket* KVulkanBufferManager::Create(VkBufferUsageFlags usages, bool hostVisible, bool hostReadback)
{
	return Create(usages, nullptr, 0, hostVisible, hostReadback);
}

KVulkanBuffer& KVulkanBufferManager::Request(KVulkanBufferTicket* ticket, const void* initialData)
{
	assert(ticket);
	const uint64_t recordingFrame = KRenderGlobal::CurrentFrameNum;
	if (ticket->frameRequest.frameNum.load(std::memory_order_acquire) == recordingFrame)
	{
		KVulkanBuffer* buffer = ticket->frameRequest.buffer.load(std::memory_order_acquire);
		if (ticket->frameRequest.frameNum.load(std::memory_order_acquire) == recordingFrame)
		{
			return *buffer;
		}
	}

	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	ASSERT_RESULT(ticket && !ticket->retired);
	const uint64_t frameNum = KRenderGlobal::CurrentFrameNum;
	if (ticket->frameRequest.frameNum.load(std::memory_order_relaxed) == frameNum)
	{
		return *ticket->frameRequest.buffer.load(std::memory_order_relaxed);
	}
	if (ticket->current.buffer)
	{
		for (auto& allocation : ticket->buffers)
		{
			if (&allocation.buffer == ticket->current.buffer && allocation.occupied && allocation.frameNum == frameNum)
			{
				return PublishFrameRequest(*ticket, allocation.buffer, frameNum);
			}
		}
	}
	KVulkanBufferTicket::Allocation* available = nullptr;
	for (auto& allocation : ticket->buffers)
	{
		if (allocation.occupied && allocation.frameNum == frameNum)
		{
			available = &allocation;
			break;
		}
		if (!allocation.occupied && !available) available = &allocation;
	}
	if (!available)
	{
		ticket->buffers.emplace_back();
		available = &ticket->buffers.back();
		ASSERT_RESULT(available->buffer.InitDevice(ticket->usages, initialData, ticket->bufferSize, ticket->hostVisible, ticket->hostReadback));
		if (!ticket->name.empty())
		{
			available->buffer.SetDebugName((ticket->name + "_" + std::to_string(ticket->buffers.size() - 1)).c_str());
		}
	}
	available->frameNum = frameNum;
	available->occupied = true;
	ticket->current = { &available->buffer, ticket->bufferSize };
	return PublishFrameRequest(*ticket, available->buffer, frameNum);
}

KVulkanBuffer* KVulkanBufferManager::RequestUpload(KVulkanBufferTicket* ticket, uint64_t size, uint64_t frameNum)
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	if (!ticket || ticket->retired || !size) return nullptr;

	auto available = ticket->buffers.end();
	for (auto it = ticket->buffers.begin(); it != ticket->buffers.end(); ++it)
	{
		if (it->occupied) continue;
		if (it->buffer.GetBufferSize() >= size)
		{
			available = it;
			break;
		}
		if (available == ticket->buffers.end()) available = it;
	}
	if (available == ticket->buffers.end()) available = ticket->buffers.emplace(available);

	KVulkanBuffer& buffer = available->buffer;
	if (buffer.GetBufferSize() < size)
	{
		if (!buffer.InitDevice(ticket->usages, nullptr, size, ticket->hostVisible, ticket->hostReadback)) return nullptr;
		if (!ticket->name.empty())
		{
			size_t index = std::distance(ticket->buffers.begin(), available);
			buffer.SetDebugName((ticket->name + "_" + std::to_string(index)).c_str());
		}
	}
	available->frameNum = frameNum;
	available->occupied = true;
	return &buffer;
}

void KVulkanBufferManager::CommitUpload(KVulkanBufferTicket* ticket, KVulkanBuffer* buffer, uint64_t size)
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	if (!ticket || ticket->retired) return;
	InvalidateFrameRequest(*ticket);
	ticket->current = { buffer, size };
}

void KVulkanBufferManager::CancelUpload(KVulkanBufferTicket* ticket, KVulkanBuffer* buffer)
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	if (!ticket || !buffer) return;
	for (auto& allocation : ticket->buffers)
	{
		if (&allocation.buffer == buffer)
		{
			if (ticket->current.buffer == buffer)
			{
				InvalidateFrameRequest(*ticket);
				ticket->current = {};
			}
			allocation.occupied = false;
			break;
		}
	}
	DestroyUnusedTickets();
}

void KVulkanBufferManager::ClearCurrent(KVulkanBufferTicket* ticket)
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	if (!ticket || ticket->retired) return;
	InvalidateFrameRequest(*ticket);
	ticket->current = {};
}

KVulkanBuffer* KVulkanBufferManager::GetCurrentBuffer(KVulkanBufferTicket* ticket)
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	return ticket ? ticket->current.buffer : nullptr;
}

uint64_t KVulkanBufferManager::GetCurrentSize(KVulkanBufferTicket* ticket)
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	return ticket ? ticket->current.size : 0;
}

void KVulkanBufferManager::DestroyUnusedTickets()
{
	for (auto it = m_Tickets.begin(); it != m_Tickets.end();)
	{
		KVulkanBufferTicket& ticket = *it;
		bool occupied = false;
		for (auto& allocation : ticket.buffers) occupied |= allocation.occupied;
		if (ticket.retired && !occupied)
		{
			for (auto& allocation : ticket.buffers) allocation.buffer.UnInit();
			it = m_Tickets.erase(it);
		}
		else
		{
			++it;
		}
	}
}

void KVulkanBufferManager::Destroy(KVulkanBufferTicket* ticket)
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	InvalidateFrameRequest(*ticket);
	ticket->retired = true;
	DestroyUnusedTickets();
}

void KVulkanBufferManager::RecycleFrameAllocations(uint64_t completedFrame)
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	for (auto& ticket : m_Tickets)
	{
		if (ticket.frameRequest.frameNum.load(std::memory_order_relaxed) <= completedFrame)
		{
			InvalidateFrameRequest(ticket);
		}
		for (auto& allocation : ticket.buffers)
		{
			if (allocation.occupied && allocation.frameNum <= completedFrame)
			{
				allocation.occupied = false;
				if (!ticket.bufferSize && ticket.current.buffer == &allocation.buffer)
				{
					ticket.current = {};
				}
			}
		}
	}
	DestroyUnusedTickets();
}

void KVulkanBufferManager::SetDebugName(KVulkanBufferTicket* ticket, const char* name)
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	ticket->name = name;
	size_t index = 0;
	for (auto& allocation : ticket->buffers)
	{
		allocation.buffer.SetDebugName((ticket->name + "_" + std::to_string(index++)).c_str());
	}
}

void KVulkanBufferManager::UnInit()
{
	std::lock_guard<decltype(m_Lock)> lockGuard(m_Lock);
	for (auto& ticket : m_Tickets)
	{
		for (auto& allocation : ticket.buffers) allocation.buffer.UnInit();
	}
	m_Tickets.clear();
}
