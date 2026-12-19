#pragma once
#include "Interface/Task/IKTaskGraph.h"
#include "Publish/KWaitTrace.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

const char* GetTaskThreadName(NamedThread::Type thread);
class KTaskGraphManager;

class KGraphTask : public IKGraphTask
{
friend class KGraphTaskEvent;
protected:
	IKGraphTaskEventRef m_TaskEvent;
	IKTaskWorkPtr m_TaskWork;
	std::atomic<IKGraphTaskQueue*> m_TaskQueue;

	void Abandon(IKGraphTaskRef thisTask);
public:
	KGraphTask(const IKGraphTaskEventRef& taskEvent, const IKTaskWorkPtr& taskWork, IKGraphTaskQueue* taskQueue);
	~KGraphTask();

	bool TrySetTaskQueue(IKGraphTaskQueue* queue);

	virtual void DoWork() override;	
	virtual void DetachFromEvent() override;
	virtual const char* GetDebugInfo() override;
};

class KGraphTaskEvent : public IKGraphTaskEvent
{
friend class KGraphTask;
protected:
	enum GraphTaskState
	{
		GTS_IDLE = 0,
		GTS_RUNNING = 1,
		GTS_ABANDONING = 2,
		GTS_DONE = -1,
	};

	IKGraphTaskRef m_Task;
	const std::string m_DebugName;
	KTaskGraphManager* const m_HoldOwner;

	std::mutex m_TaskProcessLock;
	std::unique_ptr<KEvent> m_DoneEvent;
	std::atomic<int32_t> m_State{GTS_IDLE};
	bool m_Queued = false;
	bool m_CompletionPublished = false;

	NamedThread::Type m_ThreadToExecuteOn;
	std::vector<IKGraphTaskEventRef> m_Subsequents;
	std::atomic_int32_t m_NumPrerequisite{0};
	KWaitTrace::Task m_Trace;

	enum class LinkResult { Added, Completed, Rejected };
	static bool HasPathTo(std::vector<IKGraphTaskEventRef> pending, const KGraphTaskEvent* target);
	LinkResult AddSubsequent(const IKGraphTaskEventRef& subsequent);
	void DispatchSubsequents();
	void QueueTask();
	void ConditionalQueueTask();
public:
	KGraphTaskEvent(NamedThread::Type thread, const char* debugName, KTaskGraphManager* holdOwner = nullptr);

	static void Setup(const IKGraphTaskEventRef& taskEvent, const IKTaskWorkPtr& work,
		const IKGraphTaskEventRef* prerequisites, size_t count, bool accepting, const char* debugResource);

	virtual bool AddEventToWaitFor(IKGraphTaskEventRef eventToWait) override;
	virtual bool SetThreadToExetuceOn(NamedThread::Type thread) override;
	virtual bool IsCompleted() const override;
	virtual void WaitForCompletion() override;
	virtual void Abandon() override;
	virtual const char* GetDebugInfo() override;

	void Dispatch();
	void OnTaskDone(bool abandoned = false);
};
