#pragma once
#include "Interface/IKRunable.h"
#include "KTaskGraphQueue.h"

class KTaskThreadExecute : public IKRunable
{
	KGraphTaskQueue& m_Queue;
	const NamedThread::Type m_ThreadId;
	const uint32_t m_Group;

public:
	KTaskThreadExecute(KGraphTaskQueue& queue, NamedThread::Type threadId, uint32_t group)
		: m_Queue(queue)
		, m_ThreadId(threadId)
		, m_Group(group)
	{}

	void StartUp() override {}

	void Run() override
	{
		GetTaskGraphManager()->AttachToThread(m_ThreadId);
		while (auto task = m_Queue.PopTask(true, m_Group))
		{
			task->DoWork();
		}
	}

	// The manager closes the shared queue before joining any worker.
	void ShutDown() override {}
};
