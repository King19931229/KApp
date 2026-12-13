#pragma once
#include <cassert>
#include <functional>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <memory>
#include <utility>
#include <vector>
#include "KBase/Publish/KSystem.h"
#include "KBase/Publish/KWaitTrace.h"

class KRenderJobExecuteThreadPool
{
public:
	class KRenderJobExecuteThread
	{
	protected:
		struct Job
		{
			std::function<void()> function;
			KWaitTrace::Task trace{KWaitTrace::Kind::RecordingJob, "Record secondary command buffer"};
		};

		std::thread m_Thread;
		std::deque<Job> m_JobQueue;
		std::mutex m_Lock;
		std::condition_variable m_Cond;
		bool m_bQuit;

		void ThreadFunc()
		{
			KWaitTrace::SetThreadName("Recording");
			while (true)
			{
				const Job* job;
				{
					std::unique_lock<std::mutex> lock(m_Lock);
					m_Cond.wait(lock, [this] { return !m_JobQueue.empty() || m_bQuit; });
					if(m_bQuit)
					{
						break;
					}
					job = &m_JobQueue.front();
				}
				{
					KWaitTrace::TaskScope trace(job->trace);
					job->function();
				}
				{
					std::unique_lock<std::mutex> lock(m_Lock);
					job->trace.Done();
					m_JobQueue.pop_front();
				}
				m_Cond.notify_all();
			}
		}
	public:
		KRenderJobExecuteThread(uint32_t threadIndex)
			: m_bQuit(false)
		{
			m_Thread = std::thread(&KRenderJobExecuteThread::ThreadFunc, this);
			KSystem::SetThreadName(m_Thread, "RenderJobExecuteThread" + std::to_string(threadIndex));
		}

		~KRenderJobExecuteThread()
		{
			if (m_Thread.joinable())
			{
				{
					std::lock_guard<std::mutex> lock(m_Lock);
					m_bQuit = true;
				}
				m_Cond.notify_all();
				m_Thread.join();
			}
			for (const Job& job : m_JobQueue)
			{
				job.trace.Done(true);
			}
		}

		void AddJob(std::function<void()> function)
		{
			{
				std::lock_guard<std::mutex> lock(m_Lock);
				m_JobQueue.push_back(Job{std::move(function)});
				m_JobQueue.back().trace.Queued("Recording");
			}
			m_Cond.notify_one();
		}

		void Wait(KWaitTrace::Task& batch, KWaitTrace::WaitScope& trace)
		{
			std::unique_lock<std::mutex> lock(m_Lock);
			if (!m_JobQueue.empty() && !m_bQuit)
			{
				if (KWaitTrace::IsEnabled())
				{
					if (!batch)
					{
						batch = KWaitTrace::Task(KWaitTrace::Kind::RecordingBatch, "Render recording jobs");
					}
					trace.Begin(batch.Describe("Recording"));
					for (const Job& job : m_JobQueue)
					{
						batch.AddMember(job.trace);
					}
				}
				m_Cond.wait(lock, [this]() { return m_JobQueue.empty() || m_bQuit; });
			}
		}
	};
	typedef std::shared_ptr<KRenderJobExecuteThread> KRenderJobExecuteThreadPtr;
protected:
	std::vector<KRenderJobExecuteThreadPtr> m_Threads;
public:	
	KRenderJobExecuteThreadPool()
	{
	}

	void AddJob(uint32_t idx, std::function<void()> job)
	{
		assert(idx < m_Threads.size());
		if(idx < m_Threads.size())
		{
			m_Threads[idx]->AddJob(std::move(job));
		}
	}

	void SetThreadCount(uint32_t count)
	{
		m_Threads.clear();
		for (uint32_t i = 0; i < count; i++)
		{
			m_Threads.push_back(KRenderJobExecuteThreadPtr(KNEW KRenderJobExecuteThread(i)));
		}
	}

	uint32_t GetThreadCount()
	{
		return static_cast<uint32_t>(m_Threads.size());
	}

	void WaitAll()
	{
		KWaitTrace::Task batch;
		KWaitTrace::WaitScope trace;
		for (auto &thread : m_Threads)
		{
			thread->Wait(batch, trace);
		}
	}

	void Wait(uint32_t idx)
	{
		assert(idx < m_Threads.size());
		if(idx < m_Threads.size())
		{
			KWaitTrace::Task batch;
			KWaitTrace::WaitScope trace;
			m_Threads[idx]->Wait(batch, trace);
		}
	}
};
