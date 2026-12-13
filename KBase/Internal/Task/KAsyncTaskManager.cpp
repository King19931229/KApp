#include "KAsyncTaskManager.h"
#include "Publish/KWaitTrace.h"
#include "KAsyncTask.h"

KAsyncTaskManager GAsyncTaskManager;
thread_local KTaskThreadPool* KTaskThreadPool::m_CurrentPool = nullptr;

KAsyncTaskManager::KAsyncTaskManager()
{
}

KAsyncTaskManager::~KAsyncTaskManager()
{
}

IKAsyncTaskRef KAsyncTaskManager::CreateAsyncTask(IKTaskWorkPtr work, const char* debugResource)
{
	IKAsyncTaskRef ref = IKAsyncTaskRef(new KAsyncTask(work, debugResource));
	return ref;
}

IKTaskThreadPool* KAsyncTaskManager::GetThreadPool()
{
	return &m_ThreadPool;
}

struct KParallelForState
{
	std::atomic_uint32_t batchIndexCounter{0};
	std::atomic_uint32_t remainingBatchCount;
	KEvent finishEvent;
	KWaitTrace::Task trace{KWaitTrace::Kind::ParallelFor, "ParallelFor"};
	const uint32_t batchSize;
	const uint32_t batchCount;
	const uint32_t taskNum;

	KParallelForState(uint32_t inBatchSize, uint32_t inBatchCount, uint32_t inTaskNum)
		: remainingBatchCount(inBatchCount)
		, batchSize(inBatchSize)
		, batchCount(inBatchCount)
		, taskNum(inTaskNum)
	{
	}

	bool RunBatches(const std::function<void(uint32_t)>& body)
	{
		while (true)
		{
			const uint32_t batchIndex = batchIndexCounter.fetch_add(1, std::memory_order_relaxed);
			if (batchIndex >= batchCount)
			{
				return false;
			}

			const uint32_t startIndex = batchIndex * batchSize;
			const uint32_t endIndex = startIndex + std::min(batchSize, taskNum - startIndex);
			for (uint32_t index = startIndex; index < endIndex; ++index)
			{
				body(index);
			}

			if (remainingBatchCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
			{
				return true;
			}
		}
	}
};

struct KParallelForTask
{
	std::function<void(uint32_t)> body;
	std::shared_ptr<KParallelForState> state;

	KParallelForTask(const std::function<void(uint32_t)>& inBody, const std::shared_ptr<KParallelForState>& inState)
		: body(inBody)
		, state(inState)
	{
	}

	void DoWork()
	{
		if (state->RunBatches(body))
		{
			state->finishEvent.Notify();
		}
	}
	void Abandon() {}

	const char* GetDebugInfo()
	{
		return "ParallelForTask";
	}
};

void KAsyncTaskManager::ParallelFor(std::function<void(uint32_t)> body, uint32_t taskNum)
{
	if (taskNum == 0)
	{
		return;
	}

	uint32_t numWorker = m_ThreadPool.GetNumWorkers();
	// +1 For this thread local execution
	++numWorker;

	uint32_t batchSize = 1;
	uint32_t numBatch = numWorker;

	if (true)
	{
		batchSize = std::max(1U, static_cast<uint32_t>((uint64_t(taskNum) + numWorker / 2) / numWorker));
		numBatch = 1 + (taskNum - 1) / batchSize;
	}
	else
	{
		for (uint32_t i = 6; i >= 1; --i)
		{
			uint32_t div = i * numWorker;
			batchSize = std::max(1U, static_cast<uint32_t>((uint64_t(taskNum) + div / 2) / div));
			numBatch = 1 + (taskNum - 1) / batchSize;
			if (numBatch >= numWorker)
			{
				break;
			}
		}
	}

	const uint32_t numAsyncWorkers = std::min(numWorker, numBatch) - 1;
	const auto state = std::make_shared<KParallelForState>(batchSize, numBatch, taskNum);

	std::vector<IKAsyncTaskRef> workerTasks;
	workerTasks.reserve(numAsyncWorkers);
	for (uint32_t workerIndex = 0; workerIndex < numAsyncWorkers; ++workerIndex)
	{
		IKAsyncTaskRef workerTask(new KAsyncTask(IKTaskWorkPtr(new KTaskWork<KParallelForTask>(body, state)),
			nullptr, state->trace));
		workerTask->StartAsync(workerTask);
		workerTasks.push_back(std::move(workerTask));
	}

	const bool callerFinishedLastBatch = state->RunBatches(body);
	// 本线程已领完可用批次，尚未开始的辅助任务无需再运行。
	for (const IKAsyncTaskRef& workerTask : workerTasks)
	{
		workerTask->Abandon();
	}

	if (!callerFinishedLastBatch)
	{
		state->finishEvent.Wait(state->trace.OnWait("AsyncWorker"));
	}
}

void KAsyncTaskManager::Init()
{
	const uint32_t hardware = std::thread::hardware_concurrency();
	m_ThreadPool.StartUp(hardware > 2 ? hardware - 1 : 2);
}

void KAsyncTaskManager::UnInit()
{
	m_ThreadPool.ShutDown();
}

IKAsyncTaskManager* GetAsyncTaskManager()
{
	return &GAsyncTaskManager;
}
