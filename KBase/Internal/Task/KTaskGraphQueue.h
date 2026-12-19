#pragma once
#include "KTaskGraph.h"
#include "KTaskNodeCache.h"
#include <array>
#include <condition_variable>
#include <list>
#include <mutex>

class KGraphTaskQueue : public IKGraphTaskQueue
{
	// Group zero accepts any worker. A worker can also take tasks restricted to its group.
	using TaskList = std::list<IKGraphTaskRef>;
	using PriorityLists = std::array<TaskList, TASK_PRIORITY_NUM>;
	std::array<PriorityLists, TASK_THREAD_PRIORITY_NUM + 1> m_Tasks;
	KTaskNodeCache<IKGraphTaskRef> m_NodeCache;
	mutable std::mutex m_QueueMutex;
	std::condition_variable m_Ready;
	bool m_Done = true;
	bool m_QuitRequested = false;

public:
	void Init() override
	{
		std::lock_guard<std::mutex> lock(m_QueueMutex);
		m_Done = false;
		m_QuitRequested = false;
	}

	void Close()
	{
		{
			std::lock_guard<std::mutex> lock(m_QueueMutex);
			m_Done = true;
		}
		m_Ready.notify_all();
	}

	void UnInit() override
	{
		Close();
		TaskList pending;
		{
			std::lock_guard<std::mutex> lock(m_QueueMutex);
			m_NodeCache.Clear();
			for (auto& group : m_Tasks)
			{
				for (auto& tasks : group)
				{
					pending.splice(pending.end(), tasks);
				}
			}
		}
		for (const auto& task : pending)
		{
			task->DetachFromEvent();
		}
	}

	bool IsDone() const override
	{
		std::lock_guard<std::mutex> lock(m_QueueMutex);
		return m_Done;
	}

	// A named thread can stop and restart independently of the task graph.
	void RequestQuit()
	{
		{
			std::lock_guard<std::mutex> lock(m_QueueMutex);
			m_QuitRequested = true;
		}
		m_Ready.notify_all();
	}

	void AddTask(IKGraphTaskRef task, TaskPriority priority) override
	{
		AddTask(std::move(task), priority, 0);
	}

	void AddTask(IKGraphTaskRef task, TaskPriority priority, uint32_t group)
	{
		std::unique_lock<std::mutex> lock(m_QueueMutex);
		if (m_Done || group >= m_Tasks.size() || static_cast<uint32_t>(priority) >= TASK_PRIORITY_NUM)
		{
			lock.unlock();
			task->DetachFromEvent();
			return;
		}
		// An earlier cancellation prevents insertion. A later one removes the task under this lock.
		if (!static_cast<KGraphTask*>(task.get())->TrySetTaskQueue(this))
		{
			return;
		}
		m_NodeCache.PushBack(m_Tasks[group][priority], std::move(task));
		lock.unlock();
		if (group == 0)
		{
			m_Ready.notify_one();
		}
		else
		{
			// A single wake could select a worker that cannot service this group.
			m_Ready.notify_all();
		}
	}

	void RemoveTask(IKGraphTaskRef task) override
	{
		std::lock_guard<std::mutex> lock(m_QueueMutex);
		for (auto& group : m_Tasks)
		{
			for (auto& tasks : group)
			{
				m_NodeCache.Remove(tasks, task.get());
			}
		}
	}

	IKGraphTaskRef PopTask(bool wait, uint32_t group = 0)
	{
		std::unique_lock<std::mutex> lock(m_QueueMutex);
		while (!m_Done)
		{
			if (wait && m_QuitRequested)
			{
				m_QuitRequested = false;
				break;
			}
			for (const auto priority : {TASK_PRIORITY_HIGH, TASK_PRIORITY_NORMAL, TASK_PRIORITY_LOW})
			{
				auto& local = m_Tasks[group][priority];
				auto& tasks = local.empty() ? m_Tasks[0][priority] : local;
				if (!tasks.empty())
				{
					return m_NodeCache.PopFront(tasks);
				}
			}
			if (!wait)
			{
				break;
			}
			m_Ready.wait(lock);
		}
		return {};
	}
};
