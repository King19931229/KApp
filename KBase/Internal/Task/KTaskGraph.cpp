#include "KTaskGraph.h"
#include "KTaskGraphManager.h"
#include <algorithm>
#include <assert.h>
#include <unordered_set>

static thread_local const KGraphTaskEvent* currentGraphTask = nullptr;

class KCurrentGraphTaskScope
{
	const KGraphTaskEvent* m_Previous = currentGraphTask;
public:
	explicit KCurrentGraphTaskScope(const KGraphTaskEvent* task) { currentGraphTask = task; }
	~KCurrentGraphTaskScope() { currentGraphTask = m_Previous; }
};

const char* GetTaskThreadName(NamedThread::Type thread)
{
	if (thread == NamedThread::Type(-1))
	{
		return "Unregistered";
	}
	switch (thread & NamedThread::ANY_THREAD)
	{
	case NamedThread::GAME_THREAD:   return "Game";
	case NamedThread::RENDER_THREAD: return "Render";
	case NamedThread::RHI_THREAD:    return "RHI";
	case NamedThread::ANY_THREAD:    return "AnyWorker";
	default:                         return "Worker";
	}
}

KGraphTask::KGraphTask(const IKGraphTaskEventRef& taskEvent, const IKTaskWorkPtr& taskWork, IKGraphTaskQueue* taskQueue)
	: m_TaskEvent(taskEvent)
	, m_TaskWork(taskWork)
	, m_TaskQueue(taskQueue)
{
}

KGraphTask::~KGraphTask()
{
}

bool KGraphTask::TrySetTaskQueue(IKGraphTaskQueue* queue)
{
	m_TaskQueue = queue;
	return static_cast<KGraphTaskEvent*>(m_TaskEvent.get())->m_State.load() == KGraphTaskEvent::GTS_IDLE;
}

void KGraphTask::DoWork()
{
	KGraphTaskEvent* taskEvent = (KGraphTaskEvent*)m_TaskEvent.get();
	int32_t expected = KGraphTaskEvent::GTS_IDLE;
	if (!taskEvent->m_State.compare_exchange_strong(expected, KGraphTaskEvent::GTS_RUNNING, std::memory_order_acq_rel, std::memory_order_acquire))
	{
		return;
	}
	KCurrentGraphTaskScope currentTask(taskEvent);
	KWaitTrace::TaskScope trace(taskEvent->m_Trace);
	if (m_TaskWork)
	{
		m_TaskWork->DoWork();
#if KTASK_GRAPH_DEBUG_PRINT_LEVEL
		printf("[GraphTask] Done %s\n", GetDebugInfo());
#endif
		m_TaskWork = nullptr;
	}
	m_TaskQueue = nullptr;
	taskEvent->OnTaskDone();
}

void KGraphTask::DetachFromEvent()
{
	KGraphTaskEvent* taskEvent = (KGraphTaskEvent*)m_TaskEvent.get();
	int32_t expected = KGraphTaskEvent::GTS_IDLE;
	if (!taskEvent->m_State.compare_exchange_strong(expected, KGraphTaskEvent::GTS_ABANDONING, std::memory_order_acq_rel, std::memory_order_acquire))
	{
		taskEvent->WaitForCompletion();
		return;
	}
	Abandon(taskEvent->m_Task);
}

void KGraphTask::Abandon(IKGraphTaskRef thisTask)
{
	assert(thisTask.get() == this);
	if (thisTask.get() != this)
	{
		return;
	}
	IKGraphTaskQueue* taskQueue = m_TaskQueue.exchange(nullptr);
	if (taskQueue)
	{
		taskQueue->RemoveTask(thisTask);
	}
	KGraphTaskEvent* taskEvent = static_cast<KGraphTaskEvent*>(m_TaskEvent.get());
	KCurrentGraphTaskScope currentTask(taskEvent);
	if (m_TaskWork)
	{
		m_TaskWork->Abandon();
		m_TaskWork = nullptr;
	}
	taskEvent->OnTaskDone(true);
}

const char* KGraphTask::GetDebugInfo()
{
	return m_TaskEvent->GetDebugInfo();
}

KGraphTaskEvent::KGraphTaskEvent(NamedThread::Type thread, const char* debugName, KTaskGraphManager* holdOwner)
	: m_DebugName(debugName ? debugName : "Unnamed")
	, m_HoldOwner(holdOwner)
	, m_ThreadToExecuteOn(thread)
{
}

void KGraphTaskEvent::Setup(const IKGraphTaskEventRef& taskEvent, const IKTaskWorkPtr& work,
	const IKGraphTaskEventRef* prerequisites, size_t count, bool accepting, const char* debugResource)
{
	auto* graphTaskEvent = static_cast<KGraphTaskEvent*>(taskEvent.get());
	graphTaskEvent->m_Task = std::make_shared<KGraphTask>(taskEvent, work, nullptr);
	if (KWaitTrace::IsEnabled())
	{
		graphTaskEvent->m_Trace = KWaitTrace::Task(KWaitTrace::Kind::GraphTask,
			graphTaskEvent->GetDebugInfo(), debugResource);
	}
	// A cancellation callback can submit and wait for new work during shutdown.
	if (!accepting)
	{
		graphTaskEvent->Abandon();
		return;
	}
	const bool hold = graphTaskEvent->m_HoldOwner != nullptr;
	graphTaskEvent->m_NumPrerequisite = static_cast<int32_t>(count) + hold;
	if (hold)
	{
		graphTaskEvent->m_Trace.SetHeld(true);
	}
#if KTASK_GRAPH_DEBUG_PRINT_LEVEL
	printf("[GraphTask] SetupPrerequisite %s\n", taskEvent->GetDebugInfo());
#endif
	for (size_t i = 0; i < count; ++i)
	{
		const auto& prerequisite = prerequisites[i];
		if (!prerequisite || static_cast<KGraphTaskEvent*>(prerequisite.get())->AddSubsequent(taskEvent) != LinkResult::Added)
		{
			graphTaskEvent->m_NumPrerequisite.fetch_sub(1);
		}
#if KTASK_GRAPH_DEBUG_PRINT_LEVEL
		else
		{
			printf("\t[GraphTask] AddSubsequent %s->%s\n", prerequisite->GetDebugInfo(), taskEvent->GetDebugInfo());
		}
#endif
	}

	if (graphTaskEvent->m_NumPrerequisite.load() == 0)
	{
		graphTaskEvent->QueueTask();
	}
}

bool KGraphTaskEvent::HasPathTo(std::vector<IKGraphTaskEventRef> pending, const KGraphTaskEvent* target)
{
	std::unordered_set<KGraphTaskEvent*> visited;
	for (size_t i = 0; i < pending.size(); ++i)
	{
		auto* current = static_cast<KGraphTaskEvent*>(pending[i].get());
		if (current->IsCompleted() || !visited.insert(current).second)
		{
			continue;
		}
		if (current == target)
		{
			return true;
		}
		std::lock_guard<std::mutex> lock(current->m_TaskProcessLock);
		pending.insert(pending.end(), current->m_Subsequents.begin(), current->m_Subsequents.end());
	}
	return false;
}

bool KGraphTaskEvent::AddEventToWaitFor(IKGraphTaskEventRef eventToWait)
{
	auto* prerequisite = dynamic_cast<KGraphTaskEvent*>(eventToWait.get());
	if (!prerequisite || prerequisite == this)
	{
		return false;
	}

	// Serialize check + insertion only for late edges. Never lock two events at once.
	static std::mutex lateEdgeLock;
	std::unique_lock<std::mutex> edgeLock(lateEdgeLock);
	IKGraphTaskEventRef self;
	std::vector<IKGraphTaskEventRef> subsequents;
	{
		std::lock_guard<std::mutex> lock(m_TaskProcessLock);
		if (m_Queued || !m_Task || m_State.load(std::memory_order_acquire) != GTS_IDLE)
		{
			return false;
		}
		if (prerequisite->IsCompleted())
		{
			return true;
		}
		// Reserve the dependency before releasing our lock to register with the prerequisite.
		subsequents = m_Subsequents;
		self = static_cast<KGraphTask*>(m_Task.get())->m_TaskEvent;
		m_NumPrerequisite.fetch_add(1);
	}
	const bool cycle = !subsequents.empty() && HasPathTo(std::move(subsequents), prerequisite);
	const auto result = cycle ? LinkResult::Rejected : prerequisite->AddSubsequent(self);
	edgeLock.unlock();
	if (result != LinkResult::Added)
	{
		ConditionalQueueTask();
	}
	return result != LinkResult::Rejected;
}

KGraphTaskEvent::LinkResult KGraphTaskEvent::AddSubsequent(const IKGraphTaskEventRef& subsequent)
{
	std::lock_guard<std::mutex> lock(m_TaskProcessLock);
	if (IsCompleted())
	{
		return LinkResult::Completed;
	}
	if (std::find(m_Subsequents.begin(), m_Subsequents.end(), subsequent) != m_Subsequents.end())
	{
		return LinkResult::Rejected;
	}
	m_Subsequents.push_back(subsequent);
	static_cast<KGraphTaskEvent*>(subsequent.get())->m_Trace.DependencyAdded(m_Trace);
	return LinkResult::Added;
}

bool KGraphTaskEvent::SetThreadToExetuceOn(NamedThread::Type thread)
{
	std::unique_lock<decltype(m_TaskProcessLock)> lock(m_TaskProcessLock);
	if (m_Task && !m_Queued && !IsCompleted())
	{
		m_ThreadToExecuteOn = thread;
		return true;
	}
	return false;
}

bool KGraphTaskEvent::IsCompleted() const
{
	return m_State.load(std::memory_order_acquire) == GTS_DONE;
}

void KGraphTaskEvent::WaitForCompletion()
{
	KEvent* done;
	NamedThread::Type targetThread;
	{
		std::lock_guard<std::mutex> lock(m_TaskProcessLock);
		if (m_CompletionPublished)
		{
			return;
		}
		if (!m_DoneEvent)
		{
			m_DoneEvent = std::make_unique<KEvent>();
		}
		done = m_DoneEvent.get();
		targetThread = m_ThreadToExecuteOn;
	}
#ifdef NDEBUG
	if (!m_Trace)
	{
		done->Wait();
		return;
	}
#endif
	const NamedThread::Type queue = targetThread & NamedThread::ANY_THREAD;
	const int32_t state = m_State.load(std::memory_order_acquire);
	const bool sameNamedThread = queue < NamedThread::NUM_INTERNAL_THREAD && queue == GetTaskGraphManager()->GetThisThreadId() && state != GTS_ABANDONING;
	const bool sameTask = currentGraphTask == this;
	if (state != GTS_DONE && (sameNamedThread || sameTask))
	{
		m_Trace.SelfWait(GetTaskThreadName(targetThread));
		assert(false && "[KWait] self-wait requires the current task or named thread to make progress");
	}
	done->Wait(m_Trace.OnWait(GetTaskThreadName(targetThread)));
}

void KGraphTaskEvent::Dispatch()
{
	m_Trace.SetHeld(false);
	ConditionalQueueTask();
}

void KGraphTaskEvent::OnTaskDone(bool abandoned)
{
	int32_t expected = abandoned ? GTS_ABANDONING : GTS_RUNNING;
	if (m_State.compare_exchange_strong(expected, GTS_DONE, std::memory_order_acq_rel, std::memory_order_acquire))
	{
		m_Trace.Done(abandoned);
		DispatchSubsequents();
		// GTS_DONE closes dependency registration. Waiters need the subsequent dispatch to finish too.
		KEvent* done;
		{
			std::lock_guard<std::mutex> lock(m_TaskProcessLock);
			m_CompletionPublished = true;
			done = m_DoneEvent.get();
		}
		if (done)
		{
			done->Notify();
		}
	}
}

void KGraphTaskEvent::QueueTask()
{
	IKGraphTaskRef task;
	NamedThread::Type thread;
	{
		std::lock_guard<decltype(m_TaskProcessLock)> lock(m_TaskProcessLock);
		if (m_Queued || !m_Task || m_State.load(std::memory_order_acquire) != GTS_IDLE || m_NumPrerequisite.load() != 0)
		{
			return;
		}
		task = m_Task;
		thread = m_ThreadToExecuteOn;
		m_Queued = true;
	}
	m_Trace.Queued(GetTaskThreadName(thread));
	GetTaskGraphManager()->AddTask(std::move(task), thread);
#if KTASK_GRAPH_DEBUG_PRINT_LEVEL
	printf("[GraphTask] Queue %s\n", GetDebugInfo());
#endif
}

void KGraphTaskEvent::Abandon()
{
	int32_t expected = GTS_IDLE;
	if (m_State.compare_exchange_strong(expected, GTS_ABANDONING, std::memory_order_acq_rel, std::memory_order_acquire))
	{
		if (m_HoldOwner)
		{
			m_HoldOwner->ReleaseHold(this);
		}
		if (m_Task)
		{
			((KGraphTask*)m_Task.get())->Abandon(m_Task);
		}
		else
		{
			OnTaskDone(true);
		}
	}
	else
	{
		WaitForCompletion();
	}
}

const char* KGraphTaskEvent::GetDebugInfo()
{
	return m_DebugName.c_str();
}

void KGraphTaskEvent::DispatchSubsequents()
{
	IKGraphTaskRef task;
	std::vector<IKGraphTaskEventRef> subsequents;
	{
		std::lock_guard<decltype(m_TaskProcessLock)> lock(m_TaskProcessLock);
		task = std::move(m_Task);
		subsequents = std::move(m_Subsequents);
	}
	for (const auto& subsequent : subsequents)
	{
		auto* event = static_cast<KGraphTaskEvent*>(subsequent.get());
		event->m_Trace.DependencyResolved(m_Trace);
		event->ConditionalQueueTask();
	}
}

void KGraphTaskEvent::ConditionalQueueTask()
{
	if (m_NumPrerequisite.fetch_sub(1) == 1)
	{
		QueueTask();
	}
}
