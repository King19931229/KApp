#include "KBase/Interface/Task/IKTaskGraph.h"
#include "KBase/Interface/Task/IKAsyncTask.h"
#include "KRender/Internal/KRenderThread.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#ifdef _WIN32
#include <crtdbg.h>
#endif

struct CancellationWork : IKTaskWork
{
	KEvent& cancelled;
	KEvent* resume;
	bool ran = false;

	explicit CancellationWork(KEvent& signal, KEvent* gate = nullptr) : cancelled(signal), resume(gate) {}
	void DoWork() override { ran = true; }
	void Abandon() override
	{
		cancelled.Notify();
		if (resume)
		{
			resume->Wait();
		}
	}
};

static bool RunAsyncChecks()
{
	auto& manager = *GetAsyncTaskManager();
	auto* pool = manager.GetThreadPool();
	KEvent cancelling, release, waiting, returned;
	const auto cancelled = manager.CreateAsyncTask(std::make_shared<CancellationWork>(cancelling, &release));
	std::thread cancel([&] { cancelled->Abandon(); });
	cancelling.Wait();
	const bool pending = !cancelled->IsCompleted();
	std::thread waiter([&] { waiting.Notify(); cancelled->WaitForCompletion(); returned.Notify(); });
	waiting.Wait();
	const bool early = returned.WaitFor(30);
	release.Notify();
	cancel.join();
	waiter.join();

	pool->StartUp(1);
	KEvent entered, stopping;
	const auto busy = manager.CreateAsyncTask(std::make_shared<KLambdaTaskWork>([&] { entered.Notify(); stopping.Wait(); }));
	busy->StartAsync(busy);
	entered.Wait();
	auto work = std::make_shared<CancellationWork>(stopping);
	const auto queued = manager.CreateAsyncTask(work);
	queued->StartAsync(queued);
	pool->ShutDown();
	const auto rejected = manager.CreateAsyncTask(work);
	rejected->StartAsync(rejected);
	const bool stopped = busy->IsCompleted() && queued->IsCompleted() && rejected->IsCompleted();

	pool->StartUp(1);
	std::atomic_uint32_t hits{0};
	const auto child = manager.CreateAsyncTask(std::make_shared<KLambdaTaskWork>([&] { ++hits; }));
	const auto parent = manager.CreateAsyncTask(std::make_shared<KLambdaTaskWork>([&]
	{
		child->StartAsync(child);
		child->WaitForCompletion();
	}));
	parent->StartAsync(parent);
	parent->WaitForCompletion();
	pool->ShutDown();
	const bool nested = child->IsCompleted() && hits == 1;
	std::printf("[KTaskGraphWaitTests] cancellation=%d shutdown=%d nested wait=%d\n", pending && !early, stopped && !work->ran, nested);
	return pending && !early && cancelled->IsCompleted() && stopped && !work->ran && nested;
}

static bool RunDebugNameCheck(IKTaskGraphManager& graph)
{
	char name[] = "Upload texture";
	auto work = std::make_shared<KEmptyTaskWork>(name);
	std::weak_ptr<KEmptyTaskWork> released = work;
	const auto queued = graph.CreateAndDispatch(work, NamedThread::RENDER_THREAD, {});
	const auto held = graph.CreateAndHold(work, NamedThread::RENDER_THREAD, {});
	work.reset();
	name[0] = 'X';
	const bool copied = std::strcmp(queued->GetDebugInfo(), "Upload texture") == 0;
	held->Abandon();
	graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);
	return copied && released.expired() && std::strcmp(queued->GetDebugInfo(), "Upload texture") == 0
		&& std::strcmp(held->GetDebugInfo(), "Upload texture") == 0;
}

static bool RunDependencyAndCancellationChecks(IKTaskGraphManager& graph)
{
	bool frameRan = false;
	bool uploaded = false;
	bool cancelledTaskRan = false;
	bool cancellationDependentRan = false;

	const auto decode = graph.CreateAndHold(std::make_shared<KEmptyTaskWork>("Decode fixture texture"),
		NamedThread::ANY_THREAD, {});
	const auto upload = graph.CreateAndDispatch(std::make_shared<KLambdaTaskWork>([&]() { uploaded = true; },
		"Upload fixture texture"), NamedThread::RENDER_THREAD, {decode}, "fixture");
	graph.CreateAndDispatch(std::make_shared<KLambdaTaskWork>([&]() { frameRan = true; }, "Frame before upload"),
		NamedThread::RENDER_THREAD, {});

	graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);
	const bool frameProgressed = frameRan && !upload->IsCompleted();
	graph.Dispatch(decode);
	decode->WaitForCompletion();
	graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);
	if (!upload->IsCompleted())
	{
		return false;
	}
	upload->WaitForCompletion();

	const auto cancelled = graph.CreateAndDispatch(std::make_shared<KLambdaTaskWork>([&]() { cancelledTaskRan = true; },
		"Cancelled upload"), NamedThread::RENDER_THREAD, {}, "fixture");
	graph.CreateAndDispatch(std::make_shared<KLambdaTaskWork>([&]() { cancellationDependentRan = true; },
		"Cancellation dependent"), NamedThread::RENDER_THREAD, {cancelled});
	cancelled->Abandon();
	graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);

	return frameProgressed && uploaded && cancelled->IsCompleted() && !cancelledTaskRan && cancellationDependentRan;
}

static bool RunLateDependencyCheck(IKTaskGraphManager& graph)
{
	const auto decode = graph.CreateAndHold(std::make_shared<KEmptyTaskWork>("Decode texture"), NamedThread::ANY_THREAD, {});
	bool decodedBeforeUpload = false;
	const auto upload = graph.CreateAndHold(std::make_shared<KLambdaTaskWork>([&]() { decodedBeforeUpload = decode->IsCompleted(); },
		"Upload texture"), NamedThread::ANY_THREAD, {});
	const auto bind = graph.CreateAndDispatch(std::make_shared<KEmptyTaskWork>("Bind texture"), NamedThread::RENDER_THREAD, {upload});

	// The dependent already exists when upload discovers its prerequisite.
	const bool added = upload->AddEventToWaitFor(decode);
	graph.Dispatch(upload);
	graph.Dispatch(decode);
	upload->WaitForCompletion();
	graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);

	std::printf("[KTaskGraphWaitTests] late dependency upload=%d bind=%d\n", upload->IsCompleted(), bind->IsCompleted());
	return added && decodedBeforeUpload && bind->IsCompleted();
}

static bool RunMixedDependencyCheck(IKTaskGraphManager& graph)
{
	const auto done = graph.CreateAndDispatch(std::make_shared<KEmptyTaskWork>("Completed prerequisite"), NamedThread::RENDER_THREAD, {});
	graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);

	const auto first = graph.CreateAndHold(std::make_shared<KEmptyTaskWork>("Initial prerequisite"), NamedThread::RENDER_THREAD, {});
	const auto second = graph.CreateAndHold(std::make_shared<KEmptyTaskWork>("Late prerequisite"), NamedThread::RENDER_THREAD, {});
	const auto task = graph.CreateAndDispatch(std::make_shared<KEmptyTaskWork>("Mixed dependencies"), NamedThread::RENDER_THREAD, {first});
	const bool registered = task->AddEventToWaitFor(done) && task->AddEventToWaitFor(second);
	const bool rejected = !task->AddEventToWaitFor(first) && !task->AddEventToWaitFor(second)
		&& !task->AddEventToWaitFor(task) && !task->AddEventToWaitFor({});

	graph.Dispatch(first);
	graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);
	const bool waiting = !task->IsCompleted();
	second->Abandon();
	const bool sealed = !task->AddEventToWaitFor(done);
	graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);
	return registered && rejected && waiting && sealed && task->IsCompleted();
}

static bool RunPrerequisiteListCheck(IKTaskGraphManager& graph)
{
	const auto thread = NamedThread::RENDER_THREAD;
	const auto work = std::make_shared<KEmptyTaskWork>();
	const auto root = graph.CreateAndHold(work, thread, {});
	std::vector<IKGraphTaskEventRef> inputs{root};
	const auto first = graph.CreateAndDispatch(work, thread, inputs);
	const auto second = graph.CreateAndHold(work, thread, inputs);
	inputs.clear();
	const auto last = graph.CreateAndDispatch(work, thread, {first, second});
	graph.Dispatch(root);
	graph.ProcessTaskUntilIdle(thread);
	const bool waiting = first->IsCompleted() && !second->IsCompleted() && !last->IsCompleted();
	graph.Dispatch(second);
	graph.ProcessTaskUntilIdle(thread);
	return waiting && last->IsCompleted();
}

static bool RunRenderCommandCheck(IKTaskGraphManager& graph)
{
	int value = 0;
	bool ranInline = false;
	graph.AttachToThread(NamedThread::GAME_THREAD);
	ENQUEUE_RENDER_COMMAND(MoveOnly)([&value, &ranInline, data = std::make_unique<int>(42)]() mutable
	{
		ENQUEUE_RENDER_COMMAND(InlineMoveOnly)([&value, owned = std::move(data)] { value = *owned; });
		ranInline = value == 42;
	});
	const bool queued = value == 0;
	graph.AttachToThread(NamedThread::RENDER_THREAD);
	graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);
	return queued && ranInline;
}

static bool RunPriorityCheck(IKTaskGraphManager& graph)
{
	std::string order;
	auto submit = [&](NamedThread::Type priority, char label)
	{
		graph.CreateAndDispatch(std::make_shared<KLambdaTaskWork>([&, label] { order.push_back(label); }),
			NamedThread::RENDER_THREAD | priority, {});
	};
	submit(NamedThread::LOW_TASK_PRIORITY, 'L');
	submit(NamedThread::NORMAL_TASK_PRIORITY, 'N');
	submit(NamedThread::HIGH_TASK_PRIORITY, 'H');
	submit(NamedThread::HIGH_TASK_PRIORITY, '2');
	graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);
	return order == "H2NL";
}

static bool RunQueueBurstCheck(IKTaskGraphManager& graph)
{
	// A second burst reuses nodes and must still grow beyond the cache limit.
	for (int round = 0; round < 2; ++round)
	{
		std::vector<int> expected, actual;
		for (int i = 0; i < 512; ++i)
		{
			auto task = graph.CreateAndDispatch(std::make_shared<KLambdaTaskWork>([&, i] { actual.push_back(i); }),
				NamedThread::RENDER_THREAD, {});
			if (i % 17 == 0)
			{
				task->Abandon();
			}
			else
			{
				expected.push_back(i);
			}
		}
		graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);
		if (actual != expected)
		{
			return false;
		}
	}
	return true;
}

static bool RunBusyGroupCheck(IKTaskGraphManager& graph)
{
	const uint32_t hardware = std::thread::hardware_concurrency();
	const uint32_t count = hardware > NamedThread::NUM_INTERNAL_THREAD
		? std::max(1U, (hardware - NamedThread::NUM_INTERNAL_THREAD) / TASK_THREAD_PRIORITY_NUM) : 1;
	const uint32_t first = NamedThread::TASK_THREAD_START + TASK_THREAD_PRIORITY_HIGH * count;
	KEvent full, release;
	std::atomic_uint32_t entered{0};
	std::vector<IKGraphTaskEventRef> busy;
	for (uint32_t i = 0; i < count; ++i)
	{
		busy.push_back(graph.CreateAndDispatch(std::make_shared<KLambdaTaskWork>([&]
		{
			if (++entered == count)
			{
				full.Notify();
			}
			release.Wait();
		}), first + i, {}));
	}
	full.Wait();
	uint32_t executedOn = NamedThread::ANY_THREAD;
	const auto high = graph.CreateAndDispatch(std::make_shared<KLambdaTaskWork>([&] { executedOn = graph.GetThisThreadId(); }),
		NamedThread::HIGH_THREAD_NORMAL_TASK_ANY_THREAD, {});
	const auto any = graph.CreateAndDispatch(std::make_shared<KEmptyTaskWork>(), NamedThread::ANY_THREAD, {});
	any->WaitForCompletion();
	release.Notify();
	high->WaitForCompletion();
	for (const auto& task : busy)
	{
		task->WaitForCompletion();
	}
	return executedOn >= first && executedOn < first + count;
}

static bool RunHoldChecks(IKTaskGraphManager& graph)
{
	const auto work = std::make_shared<KEmptyTaskWork>();
	const auto thread = NamedThread::RENDER_THREAD;
	const auto first = graph.CreateAndHold(work, thread, {});
	const auto second = graph.CreateAndHold(work, thread, {first});
	const auto last = graph.CreateAndDispatch(work, thread, {second});
	const bool cycle = first->AddEventToWaitFor(last);
	graph.Dispatch(second);
	graph.Dispatch(second);
	graph.Dispatch(last);
	graph.ProcessTaskUntilIdle(thread);
	const bool waiting = !second->IsCompleted() && !last->IsCompleted();
	graph.Dispatch(first);
	graph.ProcessTaskUntilIdle(thread);

	const auto source = graph.CreateAndHold(work, thread, {});
	const auto abandoned = graph.CreateAndDispatch(work, thread, {source});
	abandoned->Abandon();
	const bool completedInput = source->AddEventToWaitFor(abandoned);
	graph.Dispatch(source);
	graph.ProcessTaskUntilIdle(thread);

	const auto left = graph.CreateAndHold(work, thread, {});
	const auto right = graph.CreateAndHold(work, thread, {});
	bool leftAdded = false;
	KEvent start;
	std::thread adding([&] { start.Wait(); leftAdded = left->AddEventToWaitFor(right); });
	start.Notify();
	const bool rightAdded = right->AddEventToWaitFor(left);
	adding.join();
	graph.Dispatch(left);
	graph.Dispatch(right);
	graph.ProcessTaskUntilIdle(thread);
	return !cycle && waiting && last->IsCompleted() && completedInput && source->IsCompleted()
		&& (leftAdded != rightAdded) && left->IsCompleted() && right->IsCompleted();
}

static bool RunNamedThreadCheck(IKTaskGraphManager& graph)
{
	const auto thread = NamedThread::RHI_THREAD;
	auto run = [&] { graph.AttachToThread(thread); graph.ProcessTaskUntilQuit(thread); };
	std::thread first(run);
	graph.RequestThreadQuit(thread);
	first.join();
	std::thread restarted(run);
	const auto marker = graph.CreateAndDispatch(std::make_shared<KEmptyTaskWork>(), thread, {});
	marker->WaitForCompletion();
	graph.RequestThreadQuit(thread);
	restarted.join();
	return marker->IsCompleted();
}

static bool RunGraphShutdownCheck(IKTaskGraphManager& graph)
{
	struct SubmitOnCancel : IKTaskWork
	{
		bool ran = false;
		bool rejected = false;
		KEvent entered, resume;
		void DoWork() override { ran = true; }
		void Abandon() override
		{
			const auto task = GetTaskGraphManager()->CreateAndDispatch(std::make_shared<KEmptyTaskWork>(), NamedThread::RHI_THREAD, {});
			rejected = task->IsCompleted();
			entered.Notify();
			resume.Wait();
		}
	};
	auto empty = std::make_shared<KEmptyTaskWork>();
	KEvent started, stopping;
	const auto worker = graph.CreateAndDispatch(std::make_shared<KLambdaTaskWork>([&] { started.Notify(); stopping.Wait(); }),
		NamedThread::ANY_THREAD, {});
	started.Wait();
	const auto dependent = graph.CreateAndDispatch(empty, NamedThread::RENDER_THREAD, {worker});
	const auto rhi = graph.CreateAndDispatch(std::make_shared<CancellationWork>(stopping), NamedThread::RHI_THREAD, {});
	const auto resubmit = std::make_shared<SubmitOnCancel>();
	const auto render = graph.CreateAndDispatch(resubmit, NamedThread::RENDER_THREAD, {rhi});
	auto work = std::make_shared<KEmptyTaskWork>();
	std::weak_ptr<KEmptyTaskWork> dropped = work;
	graph.CreateAndHold(work, NamedThread::RENDER_THREAD, {});
	work.reset();
	const auto held = graph.CreateAndHold(empty, NamedThread::RENDER_THREAD, {});
	const auto afterHeld = graph.CreateAndDispatch(empty, NamedThread::RHI_THREAD, {held});
	auto tail = rhi;
	for (int i = 0; i < 4096; ++i)
	{
		tail = graph.CreateAndDispatch(empty, NamedThread::RENDER_THREAD, {tail});
	}
	// The RHI work is done, but its first dependent is still inside Abandon().
	std::thread shutdown([&] { graph.UnInit(); });
	resubmit->entered.Wait();
	KEvent waiting, returned;
	std::atomic_uint32_t waiters{0};
	auto wait = [&]
	{
		if (++waiters == 2)
		{
			waiting.Notify();
		}
		rhi->WaitForCompletion();
		returned.Notify();
	};
	std::thread first(wait), second(wait);
	waiting.Wait();
	const bool returnedEarly = returned.WaitFor(30);
	resubmit->resume.Notify();
	first.join();
	second.join();
	shutdown.join();
	rhi->WaitForCompletion();
	const auto rejected = graph.CreateAndDispatch(empty, NamedThread::ANY_THREAD, {});
	const auto rejectedHold = graph.CreateAndHold(empty, NamedThread::ANY_THREAD, {});
	return worker->IsCompleted() && dependent->IsCompleted() && rhi->IsCompleted() && render->IsCompleted()
		&& !returnedEarly && !resubmit->ran && resubmit->rejected
		&& tail->IsCompleted() && dropped.expired() && held->IsCompleted() && afterHeld->IsCompleted()
		&& rejected->IsCompleted() && rejectedHold->IsCompleted();
}

static bool RunNestedParallelForCheck(IKAsyncTaskManager& manager)
{
	constexpr uint32_t participantCount = 3;
	constexpr uint32_t innerTaskCount = 2;
	std::atomic_uint32_t hits[participantCount][innerTaskCount] = {};
	std::atomic_uint32_t entered{0};
	std::atomic_uint32_t returned{0};
	KEvent allEntered;
	KEvent allReturned;

	manager.ParallelFor([&](uint32_t outerIndex)
	{
		if (entered.fetch_add(1) + 1 == participantCount)
		{
			allEntered.Notify();
		}
		allEntered.Wait();

		manager.ParallelFor([&, outerIndex](uint32_t innerIndex)
		{
			++hits[outerIndex][innerIndex];
		}, innerTaskCount);

		// Keep the pool occupied until every nested call has returned.
		if (returned.fetch_add(1) + 1 == participantCount)
		{
			allReturned.Notify();
		}
		allReturned.Wait();
	}, participantCount);

	for (const auto& outerHits : hits)
	{
		for (const auto& count : outerHits)
		{
			if (count.load() != 1)
			{
				return false;
			}
		}
	}
	return returned.load() == participantCount;
}

static bool RunParallelForWorkerCheck(IKAsyncTaskManager& manager)
{
	constexpr uint32_t taskCount = 5;
	std::atomic_uint32_t hits[taskCount] = {};
	KEvent workerEntered;
	KEvent callerEntered;
	KEvent allowWorkerToFinish;
	KEvent callReturned;

	std::thread caller([&]()
	{
		const auto callerThread = std::this_thread::get_id();
		manager.ParallelFor([&](uint32_t index)
		{
			++hits[index];
			if (std::this_thread::get_id() == callerThread)
			{
				workerEntered.Wait();
				callerEntered.Notify();
			}
			else
			{
				workerEntered.Notify();
				allowWorkerToFinish.Wait();
			}
		}, taskCount);
		callReturned.Notify();
	});

	callerEntered.Wait();
	const bool returnedEarly = callReturned.WaitFor(30);
	allowWorkerToFinish.Notify();
	caller.join();

	for (const auto& count : hits)
	{
		if (count.load() != 1)
		{
			return false;
		}
	}
	return !returnedEarly;
}

static bool RunParallelForChecks()
{
	IKAsyncTaskManager& manager = *GetAsyncTaskManager();
	manager.GetThreadPool()->StartUp(2);
	const bool nested = RunNestedParallelForCheck(manager);
	const bool worker = RunParallelForWorkerCheck(manager);
	manager.UnInit();

	std::printf("[KTaskGraphWaitTests] ParallelFor nested=%d worker completion=%d\n", nested, worker);
	return nested && worker;
}

int main(int argc, char** argv)
{
	const bool selfWait = argc == 2 && std::strcmp(argv[1], "--self-wait") == 0;
	if (selfWait)
	{
#ifdef NDEBUG
		std::fprintf(stderr, "--self-wait requires a Debug build\n");
		return 2;
#elif defined(_WIN32)
		_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
		_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
		_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
	}

	KEvent testsFinished;
	std::thread watchdog([&]()
	{
		if (!testsFinished.WaitFor(10000))
		{
			std::fprintf(stderr, "[KTaskGraphWaitTests] timed out\n");
			std::fflush(stderr);
			std::_Exit(1);
		}
	});
	IKTaskGraphManager& graph = *GetTaskGraphManager();
	graph.Init();
	graph.AttachToThread(NamedThread::RENDER_THREAD);
	bool success = false;
	if (selfWait)
	{
		IKGraphTaskEventRef upload;
		graph.CreateAndDispatch(std::make_shared<KLambdaTaskWork>([&]() { upload->WaitForCompletion(); },
			"Frame waiting on upload"), NamedThread::RENDER_THREAD, {});
		upload = graph.CreateAndDispatch(std::make_shared<KEmptyTaskWork>("Upload queued behind frame"),
			NamedThread::RENDER_THREAD, {});
		graph.ProcessTaskUntilIdle(NamedThread::RENDER_THREAD);
	}
	else
	{
		success = RunDebugNameCheck(graph) && RunDependencyAndCancellationChecks(graph)
			&& RunLateDependencyCheck(graph) && RunMixedDependencyCheck(graph)
			&& RunPrerequisiteListCheck(graph) && RunRenderCommandCheck(graph)
			&& RunQueueBurstCheck(graph) && RunPriorityCheck(graph) && RunBusyGroupCheck(graph) && RunHoldChecks(graph)
			&& RunNamedThreadCheck(graph) && RunGraphShutdownCheck(graph);
	}
	graph.UnInit();
	if (!selfWait)
	{
		success = RunParallelForChecks() && success;
		success = RunAsyncChecks() && success;
	}
	testsFinished.Notify();
	watchdog.join();
	std::fprintf(success ? stdout : stderr, "[KTaskGraphWaitTests] %s\n", success ? "PASS" : "FAIL");
	return success ? 0 : 1;
}
