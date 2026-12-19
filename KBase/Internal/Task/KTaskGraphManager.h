#pragma once
#include "KBase/Interface/Task/IKTaskGraph.h"
#include "KBase/Publish/KRunableThread.h"
#include "KTaskGraphExecute.h"
#include <unordered_map>

class KTaskGraphManager : public IKTaskGraphManager
{
protected:
	KGraphTaskQueue m_NamedQueues[NamedThread::NUM_INTERNAL_THREAD];
	KGraphTaskQueue m_WorkerQueue;
	std::vector<KRunableThreadPtr> m_TaskThread;
	std::atomic_uint32_t m_WorkersPerGroup{0};
	std::mutex m_HoldLock;
	std::unordered_map<IKGraphTaskEvent*, IKGraphTaskEventRef> m_HeldTasks;
	static thread_local NamedThread::Type m_ThreadIdTLS;

	IKGraphTaskEventRef CreateTask(const IKTaskWorkPtr& work, NamedThread::Type thread,
		const IKGraphTaskEventRef* prerequisites, size_t count, bool hold, const char* debugResource);

	const char* TaskThreadPriorityName(TaskThreadPriority priority)
	{
		switch (priority)
		{
			case TASK_THREAD_PRIORITY_LOW:
				return "Low";
			case TASK_THREAD_PRIORITY_NORMAL:
				return "Normal";
			case TASK_THREAD_PRIORITY_HIGH:
				return "High";
			case TASK_THREAD_PRIORITY_NUM:
			default:
				return "";
		}
	}
public:
	bool ReleaseHold(IKGraphTaskEvent* task);

	virtual void Init() override;
	virtual void UnInit() override;
	virtual IKGraphTaskEventRef CreateAndDispatch(IKTaskWorkPtr work, NamedThread::Type thread,
		const std::vector<IKGraphTaskEventRef>& prerequisites, const char* debugResource = nullptr) override
	{
		return CreateTask(work, thread, prerequisites.data(), prerequisites.size(), false, debugResource);
	}
	virtual IKGraphTaskEventRef CreateAndDispatch(IKTaskWorkPtr work, NamedThread::Type thread,
		std::initializer_list<IKGraphTaskEventRef> prerequisites, const char* debugResource = nullptr) override
	{
		return CreateTask(work, thread, prerequisites.begin(), prerequisites.size(), false, debugResource);
	}
	virtual IKGraphTaskEventRef CreateAndHold(IKTaskWorkPtr work, NamedThread::Type thread,
		const std::vector<IKGraphTaskEventRef>& prerequisites, const char* debugResource = nullptr) override
	{
		return CreateTask(work, thread, prerequisites.data(), prerequisites.size(), true, debugResource);
	}
	virtual IKGraphTaskEventRef CreateAndHold(IKTaskWorkPtr work, NamedThread::Type thread,
		std::initializer_list<IKGraphTaskEventRef> prerequisites, const char* debugResource = nullptr) override
	{
		return CreateTask(work, thread, prerequisites.begin(), prerequisites.size(), true, debugResource);
	}
	virtual void Dispatch(IKGraphTaskEventRef taskEvent) override;
	virtual void AddTask(IKGraphTaskRef task, NamedThread::Type thread) override;
	virtual void AttachToThread(NamedThread::Type thread) override;
	virtual NamedThread::Type GetThisThreadId() const override;
	virtual void ProcessTaskUntilIdle(NamedThread::Type thread) override;
	virtual void ProcessTaskUntilQuit(NamedThread::Type thread) override;
	virtual void RequestThreadQuit(NamedThread::Type thread) override;
};
