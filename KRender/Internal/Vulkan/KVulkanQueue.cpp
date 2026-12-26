#include "KVulkanQueue.h"
#include "KVulkanCommandBuffer.h"
#include "KVulkanGlobal.h"
#include "KVulkanHelper.h"
#include "KBase/Interface/IKLog.h"

KVulkanSemaphore::KVulkanSemaphore()
{
}

KVulkanSemaphore::~KVulkanSemaphore()
{
}

bool KVulkanSemaphore::Init()
{
	UnInit();
	VkSemaphoreCreateInfo semaphoreInfo = {};
	semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	return VK_CHECK_OOM(vkCreateSemaphore(KVulkanGlobal::device, &semaphoreInfo, nullptr, &m_Semaphore)) == VK_SUCCESS;
}

bool KVulkanSemaphore::UnInit()
{
	if (m_Semaphore != VK_NULL_HANDLE)
	{
		vkDestroySemaphore(KVulkanGlobal::device, m_Semaphore, nullptr);
		m_Semaphore = VK_NULL_HANDLE;
	}
	return true;
}

bool KVulkanSemaphore::SetDebugName(const char* name)
{
	if (m_Semaphore != VK_NULL_HANDLE)
		KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)m_Semaphore, VK_OBJECT_TYPE_SEMAPHORE, name);
	return true;
}

VkSemaphore KVulkanSemaphore::GetVkSemaphore()
{
	return m_Semaphore;
}

KVulkanFence::KVulkanFence()
{
}

KVulkanFence::~KVulkanFence()
{
}

bool KVulkanFence::Init(bool singaled)
{
	UnInit();
	std::lock_guard<std::mutex> lock(m_Mutex);
	VkFenceCreateInfo fenceInfo = {};
	fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	fenceInfo.flags = singaled ? VK_FENCE_CREATE_SIGNALED_BIT : VK_FLAGS_NONE;
	const VkResult result = VK_CHECK_OOM(vkCreateFence(KVulkanGlobal::device, &fenceInfo, nullptr, &m_Handle));
	m_Status = result == VK_SUCCESS ? (singaled ? Status::Signaled : Status::Pending) : Status::Failed;
	return result == VK_SUCCESS;
}

bool KVulkanFence::UnInit()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	UpdateStatus();
	if (m_Status == Status::Pending)
	{
		m_Status = Status::Failed;
	}
	if (m_Handle != VK_NULL_HANDLE)
	{
		if (KVulkanGlobal::device != VK_NULL_HANDLE)
		{
			vkDestroyFence(KVulkanGlobal::device, m_Handle, nullptr);
		}
		m_Handle = VK_NULL_HANDLE;
	}
	m_Payload = {};
	return true;
}

bool KVulkanFence::SetDebugName(const char* name)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (m_Handle != VK_NULL_HANDLE)
	{
		KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)m_Handle, VK_OBJECT_TYPE_FENCE, name);
	}
	return true;
}

bool KVulkanFence::Wait()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	return WaitLocked();
}

bool KVulkanFence::WaitLocked()
{
	const Status status = m_Status.load();
	if (status != Status::Pending || !m_Payload.submitted)
	{
		return status == Status::Signaled;
	}
	const VkResult result = KVulkanGlobal::WaitForFence(m_Handle, UINT64_MAX, m_Payload.submissionId);
	m_Status = result == VK_SUCCESS ? Status::Signaled : Status::Failed;
	return result == VK_SUCCESS;
}

bool KVulkanFence::Reset()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (m_Handle == VK_NULL_HANDLE)
	{
		return false;
	}
	const VkResult result = VK_CHECK_OOM(vkResetFences(KVulkanGlobal::device, 1, &m_Handle));
	m_Status = result == VK_SUCCESS ? Status::Pending : Status::Failed;
	if (result == VK_SUCCESS)
	{
		m_Payload = {};
	}
	return result == VK_SUCCESS;
}

void KVulkanFence::UpdateStatus() const
{
	if (m_Status == Status::Pending && m_Payload.submitted && m_Handle != VK_NULL_HANDLE)
	{
		if (KVulkanGlobal::device == VK_NULL_HANDLE)
		{
			m_Status = Status::Failed;
			return;
		}
		const VkResult result = vkGetFenceStatus(KVulkanGlobal::device, m_Handle);
		if (result == VK_SUCCESS)
		{
			m_Status = Status::Signaled;
		}
		else if (result != VK_NOT_READY)
		{
			m_Status = Status::Failed;
		}
	}
}

IKFence::Status KVulkanFence::GetStatus() const
{
	// A concurrent Wait may hold the handle lock until the GPU signals it.
	std::unique_lock<std::mutex> lock(m_Mutex, std::try_to_lock);
	if (lock.owns_lock())
	{
		UpdateStatus();
	}
	return m_Status.load();
}

VkResult KVulkanFence::Submit(VkQueue queue, const VkSubmitInfo& info)
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (m_Status != Status::Pending || m_Payload.submitted)
	{
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	uint64_t submissionId = 0;
	const VkResult result = m_Handle != VK_NULL_HANDLE
		? KVulkanGlobal::QueueSubmit(queue, 1, &info, m_Handle, &submissionId)
		: VK_ERROR_INITIALIZATION_FAILED;
	if (result == VK_SUCCESS)
	{
		m_Payload = { true, submissionId };
	}
	else
	{
		m_Status = Status::Failed;
	}
	return result;
}

void KVulkanFence::SetFailed()
{
	std::lock_guard<std::mutex> lock(m_Mutex);
	if (m_Status == Status::Pending && !m_Payload.submitted)
	{
		m_Status = Status::Failed;
	}
}

KVulkanQueue::KVulkanQueue()
	: m_vkQueue(nullptr)
	, m_Category(QUEUE_GRAPHICS)
	, m_QueueFamilyIndex(0)
	, m_QueueIndex(0)
{
}

KVulkanQueue::~KVulkanQueue()
{
	ASSERT_RESULT(m_vkQueue == VK_NULL_HANDEL);
}

bool KVulkanQueue::Init(QueueCategory category, uint32_t queueIndex)
{
	if (category == QUEUE_PRESENT)
	{
		assert(queueIndex == 0);
		m_QueueFamilyIndex = KVulkanGlobal::graphicsFamilyIndices[0];
		m_vkQueue = KVulkanGlobal::presentQueue;
		m_Category = category;
		m_QueueIndex = queueIndex;
		return m_vkQueue != VK_NULL_HANDEL;
	}

	std::vector<uint32_t>* queueFamilyPtr = nullptr;
	std::vector<VkQueue>* queuePtr = nullptr;

	if (category == QUEUE_GRAPHICS)
	{
		queueFamilyPtr = &KVulkanGlobal::graphicsFamilyIndices;
		queuePtr = &KVulkanGlobal::graphicsQueues;
	}
	else if (category == QUEUE_COMPUTE)
	{
		queueFamilyPtr = &KVulkanGlobal::computeFamilyIndices;
		queuePtr = &KVulkanGlobal::computeQueues;
	}
	else if (category == QUEUE_TRANSFER)
	{
		queueFamilyPtr = &KVulkanGlobal::transferFamilyIndices;
		queuePtr = &KVulkanGlobal::transferQueues;
	}

	if (queuePtr && queueIndex < queuePtr->size() &&
		queueFamilyPtr && queueIndex < queueFamilyPtr->size())
	{
		// 一个家族只有一个Queue
		m_QueueFamilyIndex = (*queueFamilyPtr)[queueIndex];
		m_vkQueue = (*queuePtr)[queueIndex];
		m_Category = category;
		m_QueueIndex = queueIndex;
		return true;
	}
	else
	{
		assert(false);
		return false;
	}
}

bool KVulkanQueue::KVulkanQueue::UnInit()
{
	m_vkQueue = VK_NULL_HANDEL;
	return true;
}

QueueCategory KVulkanQueue::GetCategory() const
{
	return m_Category;
}

uint32_t KVulkanQueue::GetIndex() const
{
	return m_QueueIndex;
}

bool KVulkanQueue::Submit(IKCommandBufferPtr buffer, std::vector<KSemaphoreWaitInfo> waits, std::vector<IKSemaphorePtr> singals, IKFencePtr fence)
{
	auto* vulkanFence = static_cast<KVulkanFence*>(fence.get());
	if (m_vkQueue)
	{
		VkSubmitInfo submitInfo = {};
		submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;

		VkCommandBuffer commandBuffer = VK_NULL_HANDEL;
		auto* vulkanBuffer = static_cast<KVulkanCommandBuffer*>(buffer.get());

		std::vector<VkPipelineStageFlags> waitStages;
		std::vector<VkSemaphore> waitSemaphores;
		std::vector<VkSemaphore> singalSemaphores;

		if (vulkanBuffer)
		{
			commandBuffer = vulkanBuffer->GetVkHandle();
			submitInfo.commandBufferCount = 1;
			submitInfo.pCommandBuffers = &commandBuffer;
		}

		waitSemaphores.resize(waits.size());
		waitStages.resize(waits.size());

		for (size_t i = 0; i < waits.size(); ++i)
		{
			waitSemaphores[i] = ((KVulkanSemaphore*)waits[i].semaphore.get())->GetVkSemaphore();
			ASSERT_RESULT(KVulkanHelper::PipelineStagesToVkPipelineStageFlags(waits[i].stages, waitStages[i]));
		}

		submitInfo.waitSemaphoreCount = (uint32_t)waits.size();
		submitInfo.pWaitSemaphores = waitSemaphores.data();
		submitInfo.pWaitDstStageMask = waitStages.data();

		singalSemaphores.resize(singals.size());
		for (size_t i = 0; i < singals.size(); ++i)
		{
			singalSemaphores[i] = ((KVulkanSemaphore*)singals[i].get())->GetVkSemaphore();
		}

		submitInfo.signalSemaphoreCount = (uint32_t)singals.size();
		submitInfo.pSignalSemaphores = singalSemaphores.data();

		const VkResult result = vulkanFence
			? vulkanFence->Submit(m_vkQueue, submitInfo)
			: KVulkanGlobal::QueueSubmit(m_vkQueue, 1, &submitInfo, VK_NULL_HANDLE);
		if (result != VK_SUCCESS)
		{
			if (vulkanFence)
			{
				KG_LOGE(LM_RENDER, "Failed to submit queue with fence: %s (%d)", VK_ERROR_STRING(result), (int)result);
			}
			else
			{
				VK_ASSERT_RESULT(result);
			}
			return false;
		}
		if (vulkanBuffer)
		{
			vulkanBuffer->ReportSubmittedDraws();
		}

		return true;
	}
	if (vulkanFence)
	{
		vulkanFence->SetFailed();
	}
	return false;
}
