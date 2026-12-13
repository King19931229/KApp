#include "KTaskGraphManager.h"
#include "KTaskGraph.h"
#include "Publish/KWaitTrace.h"
#include <algorithm>
#include <deque>

thread_local NamedThread::Type KTaskGraphManager::m_ThreadIdTLS = -1;

void KTaskGraphManager::Init()
{
	UnInit();

	const uint32_t hardware = std::thread::hardware_concurrency();
	const uint32_t available = hardware > NamedThread::NUM_INTERNAL_THREAD ? hardware - NamedThread::NUM_INTERNAL_THREAD : 0;
	const uint32_t workersPerGroup = std::max(1U, available / TASK_THREAD_PRIORITY_NUM);
	for (auto& queue : m_NamedQueues)
	{
		queue.Init();
	}
	m_WorkerQueue.Init();

	for (uint32_t group = 0; group < TASK_THREAD_PRIORITY_NUM; ++group)
	{
		for (uint32_t i = 0; i < workersPerGroup; ++i)
		{
			const uint32_t threadId = NamedThread::TASK_THREAD_START + group * workersPerGroup + i;
			const std::string name = std::string("TaskThread") + TaskThreadPriorityName(static_cast<TaskThreadPriority>(group)) + std::to_string(i);
			auto execute = std::make_shared<KTaskThreadExecute>(m_WorkerQueue, threadId, group + 1);
			m_TaskThread.push_back(std::make_shared<KRunableThread>(execute, name));
			m_TaskThread.back()->StartUp();
		}
	}
	m_WorkersPerGroup = workersPerGroup;
}

void KTaskGraphManager::UnInit()
{
	// Stop submissions before cancellation can release tasks targeting another queue.
	decltype(m_HeldTasks) held;
	{
		std::lock_guard<std::mutex> lock(m_HoldLock);
		m_WorkersPerGroup = 0;
		held.swap(m_HeldTasks);
	}
	m_WorkerQueue.Close();
	for (auto& queue : m_NamedQueues)
	{
		queue.Close();
	}
	for (auto& entry : held)
	{
		entry.second->Abandon();
	}
	for (auto& queue : m_NamedQueues)
	{
		queue.UnInit();
	}
	m_WorkerQueue.UnInit();
	for (auto& thread : m_TaskThread)
	{
		thread->ShutDown();
	}
	m_TaskThread.clear();
}

IKGraphTaskEventRef KTaskGraphManager::CreateAndDispatch(IKTaskWorkPtr work, NamedThread::Type thread,
	const std::vector<IKGraphTaskEventRef>& prerequisites, const char* debugResource)
{
	IKGraphTaskEventRef task(new KGraphTaskEvent(thread, work ? work->GetDebugInfo() : nullptr));
	KGraphTaskEvent::Setup(task, work, prerequisites, m_WorkersPerGroup != 0, debugResource);
	return task;
}

IKGraphTaskEventRef KTaskGraphManager::CreateAndHold(IKTaskWorkPtr work, NamedThread::Type thread,
	const std::vector<IKGraphTaskEventRef>& prerequisites, const char* debugResource)
{
	IKGraphTaskEventRef task(new KGraphTaskEvent(thread, work ? work->GetDebugInfo() : nullptr, this));
	const bool accepting = m_WorkersPerGroup != 0;
	KGraphTaskEvent::Setup(task, work, prerequisites, accepting, debugResource);
	if (!accepting)
	{
		return task;
	}
	{
		std::lock_guard<std::mutex> lock(m_HoldLock);
		if (m_WorkersPerGroup != 0)
		{
			m_HeldTasks.emplace(task.Get(), task);
			return task;
		}
	}
	task->Abandon();
	return task;
}

bool KTaskGraphManager::ReleaseHold(IKGraphTaskEvent* task)
{
	std::lock_guard<std::mutex> lock(m_HoldLock);
	return m_HeldTasks.erase(task) != 0;
}

void KTaskGraphManager::Dispatch(IKGraphTaskEventRef taskEvent)
{
	if (ReleaseHold(taskEvent.Get()))
	{
		static_cast<KGraphTaskEvent*>(taskEvent.Get())->Dispatch();
	}
}

void KTaskGraphManager::AddTask(IKGraphTaskRef task, NamedThread::Type thread)
{
	const uint32_t workersPerGroup = m_WorkersPerGroup.load();
	const uint32_t index = thread & NamedThread::ANY_THREAD;
	const auto priority = static_cast<TaskPriority>((thread & NamedThread::TASK_PRIORITY_MASK) >> NamedThread::TASK_PRIORITY_SHIFT);
	const uint32_t end = NamedThread::TASK_THREAD_START + workersPerGroup * TASK_THREAD_PRIORITY_NUM;
	if (!workersPerGroup || (index != NamedThread::ANY_THREAD && index >= end) || priority >= TASK_PRIORITY_NUM)
	{
		// Cancelling a task can release another whole chain. Only the outer call drains it.
		static thread_local std::deque<IKGraphTaskRef> pending;
		pending.push_back(std::move(task));
		if (pending.size() == 1)
		{
			while (!pending.empty())
			{
				auto next = std::move(pending.front());
				next->DetachFromEvent();
				pending.pop_front();
			}
		}
		return;
	}

	if (index < NamedThread::NUM_INTERNAL_THREAD)
	{
		m_NamedQueues[index].AddTask(std::move(task), priority);
		return;
	}

	const uint32_t group = index == NamedThread::ANY_THREAD
		? (thread & NamedThread::THREAD_PRIORITY_MASK) >> NamedThread::THREAD_PRIORITY_SHIFT
		: 1 + (index - NamedThread::TASK_THREAD_START) / workersPerGroup;
	m_WorkerQueue.AddTask(std::move(task), priority, group);
}

void KTaskGraphManager::AttachToThread(NamedThread::Type thread)
{
	m_ThreadIdTLS = thread;
	KWaitTrace::SetThreadName(GetTaskThreadName(thread));
}

NamedThread::Type KTaskGraphManager::GetThisThreadId() const
{
	return m_ThreadIdTLS;
}

void KTaskGraphManager::ProcessTaskUntilIdle(NamedThread::Type thread)
{
	if (thread < NamedThread::NUM_INTERNAL_THREAD)
	{
		while (auto task = m_NamedQueues[thread].PopTask(false))
		{
			task->DoWork();
		}
	}
}

void KTaskGraphManager::ProcessTaskUntilQuit(NamedThread::Type thread)
{
	if (thread < NamedThread::NUM_INTERNAL_THREAD)
	{
		while (auto task = m_NamedQueues[thread].PopTask(true))
		{
			task->DoWork();
		}
	}
}

void KTaskGraphManager::RequestThreadQuit(NamedThread::Type thread)
{
	if (thread < NamedThread::NUM_INTERNAL_THREAD)
	{
		m_NamedQueues[thread].RequestQuit();
	}
}

KTaskGraphManager GTaskGraphManager;
IKTaskGraphManager* GetTaskGraphManager()
{
	return &GTaskGraphManager;
}
