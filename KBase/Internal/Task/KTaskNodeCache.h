#pragma once
#include <cstddef>
#include <list>
#include <utility>

// Each queue owns its cache and protects it with the queue lock.
template<typename TaskRef>
class KTaskNodeCache
{
	using TaskList = std::list<TaskRef>;
	static constexpr std::size_t MAX_FREE_NODES = 256;
	TaskList m_FreeNodes;

	TaskRef Take(TaskList& tasks, typename TaskList::iterator node)
	{
		auto task = std::move(*node);
		if (m_FreeNodes.size() < MAX_FREE_NODES)
		{
			m_FreeNodes.splice(m_FreeNodes.end(), tasks, node);
		}
		else
		{
			tasks.erase(node);
		}
		return task;
	}

public:
	void PushBack(TaskList& tasks, TaskRef task)
	{
		if (m_FreeNodes.empty())
		{
			tasks.push_back(std::move(task));
		}
		else
		{
			m_FreeNodes.front() = std::move(task);
			tasks.splice(tasks.end(), m_FreeNodes, m_FreeNodes.begin());
		}
	}

	TaskRef PopFront(TaskList& tasks)
	{
		return Take(tasks, tasks.begin());
	}

	template<typename Task>
	void Remove(TaskList& tasks, Task* task)
	{
		for (auto it = tasks.begin(); it != tasks.end();)
		{
			auto node = it++;
			if (node->get() == task)
			{
				Take(tasks, node);
			}
		}
	}

	void Clear() { m_FreeNodes.clear(); }
};
