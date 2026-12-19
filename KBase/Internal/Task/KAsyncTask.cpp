#include "KAsyncTask.h"
#include "KAsyncTaskManager.h"
#include <cassert>

KAsyncTask::KAsyncTask(IKTaskWorkPtr task, const char* debugResource, const KWaitTrace::Task& batch)
	: m_TaskWork(std::move(task))
	, m_State(m_TaskWork ? ATS_IDLE : ATS_DONE)
{
	if (m_TaskWork && KWaitTrace::IsEnabled())
	{
		m_Trace = KWaitTrace::Task(KWaitTrace::Kind::AsyncTask, m_TaskWork->GetDebugInfo(), debugResource);
		batch.AddMember(m_Trace);
	}
}

KAsyncTask::~KAsyncTask()
{
}

bool KAsyncTask::IsCompleted() const
{
	return m_State.load(std::memory_order_acquire) == ATS_DONE;
}

void KAsyncTask::WaitForCompletion()
{
	int32_t expected = ATS_IDLE;
	if (m_State.compare_exchange_strong(expected, ATS_RUNNING, std::memory_order_acq_rel, std::memory_order_acquire))
	{
		Execute();
		return;
	}

	if (expected == ATS_QUEUED && KTaskThreadPool::TryTakeTask(GetAsyncTaskManager()->GetThreadPool(), this))
	{
		DoWork();
	}
	if (!IsCompleted())
	{
		m_WorkFinishEvent.Wait(m_Trace.OnWait("AsyncWorker"));
	}
}

void KAsyncTask::StartAsync(const IKAsyncTaskRef& task)
{
	assert(task.get() == this);
	if (task.get() != this)
	{
		return;
	}

	int32_t expected = ATS_IDLE;
	if (!m_State.compare_exchange_strong(expected, ATS_QUEUED, std::memory_order_acq_rel, std::memory_order_acquire))
	{
		return;
	}

	m_Trace.Queued("AsyncWorker");
	GetAsyncTaskManager()->GetThreadPool()->PushTask(task);
}

void KAsyncTask::StartSync()
{
	WaitForCompletion();
}

void KAsyncTask::DoWork()
{
	int32_t expected = ATS_QUEUED;
	if (!m_State.compare_exchange_strong(expected, ATS_RUNNING, std::memory_order_acq_rel, std::memory_order_acquire))
	{
		return;
	}

	Execute();
}

void KAsyncTask::Execute()
{
	IKTaskWorkPtr taskWork = std::move(m_TaskWork);
	KWaitTrace::TaskScope trace(m_Trace);
	taskWork->DoWork();
	m_State.store(ATS_DONE, std::memory_order_release);
	m_Trace.Done();
	m_WorkFinishEvent.Notify();
}

void KAsyncTask::Abandon()
{
	int32_t state = m_State.load(std::memory_order_acquire);
	while (state == ATS_IDLE || state == ATS_QUEUED)
	{
		if (m_State.compare_exchange_weak(state, ATS_ABANDONING, std::memory_order_acq_rel, std::memory_order_acquire))
		{
			if (state == ATS_QUEUED)
			{
				GetAsyncTaskManager()->GetThreadPool()->PopTask(this);
			}

			IKTaskWorkPtr taskWork = std::move(m_TaskWork);
			taskWork->Abandon();
			m_State.store(ATS_DONE, std::memory_order_release);
			m_Trace.Done(true);
			m_WorkFinishEvent.Notify();
			return;
		}
	}
}
