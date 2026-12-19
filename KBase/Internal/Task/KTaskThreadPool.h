#pragma once
#include "Interface/Task/IKAsyncTask.h"
#include "KTaskNodeCache.h"
#include "Publish/KWaitTrace.h"
#include "Publish/KSystem.h"
#include <list>
#include <vector>
#include <mutex>
#include <condition_variable>

class KTaskThreadPool : public IKTaskThreadPool
{
protected:
	std::vector<std::thread> m_Workers;
	std::list<IKAsyncTaskRef> m_Tasks;
	KTaskNodeCache<IKAsyncTaskRef> m_NodeCache;

	mutable std::mutex m_QueueMutex;
	std::condition_variable m_Condition;
	uint32_t m_NumWorkers = 0;
	static thread_local KTaskThreadPool* m_CurrentPool;

	bool RemoveTask(IKTaskThreadPoolWork* task)
	{
		std::lock_guard<std::mutex> lock(m_QueueMutex);
		if (!m_NumWorkers)
		{
			return false;
		}
		m_NodeCache.Remove(m_Tasks, task);
		return true;
	}

	void ThreadLoopFunction()
	{
		m_CurrentPool = this;
		KWaitTrace::SetThreadName("AsyncWorker");
		while (true)
		{
			IKAsyncTaskRef task;
			{
				std::unique_lock<decltype(m_QueueMutex)> lock(m_QueueMutex);
				m_Condition.wait(lock, [this] { return !m_NumWorkers || !m_Tasks.empty(); });
				if (!m_NumWorkers)
				{
					return;
				}
				task = m_NodeCache.PopFront(m_Tasks);
			}
			task->DoWork();
		}
	}
public:
	~KTaskThreadPool()
	{
		ShutDown();
	}

	void StartUp(uint32_t threadNum) override
	{
		ShutDown();
		{
			std::lock_guard<std::mutex> lock(m_QueueMutex);
			m_NumWorkers = threadNum;
		}
		for (uint32_t i = 0; i < threadNum; ++i)
		{
			m_Workers.emplace_back([this]()
			{
				ThreadLoopFunction();
			});
			KSystem::SetThreadName(m_Workers[i], "TaskThreadPoolWorker" + std::to_string(i));
		}
	}

	void ShutDown() override
	{
		decltype(m_Tasks) pending;
		{
			std::lock_guard<std::mutex> lock(m_QueueMutex);
			m_NumWorkers = 0;
			pending.swap(m_Tasks);
			m_NodeCache.Clear();
		}
		m_Condition.notify_all();
		for (const auto& task : pending)
		{
			task->Abandon();
		}
		for (std::thread& worker : m_Workers)
		{
			worker.join();
		}
		m_Workers.clear();
	}

	void PushTask(const IKAsyncTaskRef& task) override
	{
		std::unique_lock<decltype(m_QueueMutex)> lock(m_QueueMutex);
		if (!m_NumWorkers)
		{
			lock.unlock();
			task->Abandon();
			return;
		}
		m_NodeCache.PushBack(m_Tasks, task);
		lock.unlock();
		m_Condition.notify_one();
	}

	void PopTask(IKTaskThreadPoolWork* task) override
	{
		RemoveTask(task);
	}

	static bool TryTakeTask(IKTaskThreadPool* pool, IKTaskThreadPoolWork* task)
	{
		// A concurrent submit or pop may already own the queue entry. DoWork claims execution atomically.
		return m_CurrentPool && m_CurrentPool == pool && m_CurrentPool->RemoveTask(task);
	}

	uint32_t GetNumWorkers() const override
	{
		std::lock_guard<std::mutex> lock(m_QueueMutex);
		return m_NumWorkers;
	}
};
