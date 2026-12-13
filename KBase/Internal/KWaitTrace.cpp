#include "Publish/KWaitTrace.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <limits>
#include <mutex>
#include <new>
#include <sstream>
#include <string>
#include <thread>

#ifdef _WIN32
#include <Windows.h>
#else
#include <cerrno>
#include <csignal>
#include <pthread.h>
#include <unistd.h>
#endif

namespace KWaitTraceDetail
{
	using Kind = KWaitTrace::Kind;
	using Target = KWaitTrace::Target;
	using Clock = std::chrono::steady_clock;

	enum class Event
	{
		Queued, Started, Completed, Cancelled, Held, Released,
		DependencyAdded, DependencyResolved, Member, SelfWait, Begin, End,
		QueueOperation, SemaphoreWait, SemaphoreSignal
	};

	constexpr int32_t NoResult = (std::numeric_limits<int32_t>::min)();
	constexpr size_t QueueCapacity = 1024;

	static thread_local char threadName[32] = "Unregistered";
	static thread_local Target currentTask;

	static uint64_t AllocateId() noexcept
	{
		static std::atomic<uint64_t> nextId{1};
		return nextId.fetch_add(1, std::memory_order_relaxed);
	}

	static long long Microseconds(Clock::duration duration) noexcept
	{
		return std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
	}

	template<size_t N>
	static void CopyText(char (&destination)[N], const char* source) noexcept
	{
		if (!source || !*source)
		{
			source = "-";
		}
		size_t length = 0;
		while (length < N - 1 && source[length])
		{
			++length;
		}
		std::memcpy(destination, source, length);
		destination[length] = '\0';
	}

	struct Record
	{
		Event event;
		Kind kind;
		uint64_t id;
		uint64_t task;
		uint64_t target;
		uint64_t related;
		uint64_t queue;
		uint32_t submitIndex;
		int32_t result;
		long long timestamp;
		long long elapsed;
		std::thread::id osThread;
		char thread[32];
		char taskName[64];
		char targetName[64];
		char targetThread[32];
		char resource[384];
	};

	static const char* EventName(const Record& record)
	{
		switch (record.event)
		{
		case Event::Queued:             return "task-queued";
		case Event::Started:            return "task-start";
		case Event::Completed:          return "task-complete";
		case Event::Cancelled:          return "task-cancelled";
		case Event::Held:               return "task-held";
		case Event::Released:           return "task-released";
		case Event::DependencyAdded:    return "dependency-added";
		case Event::DependencyResolved: return "dependency-resolved";
		case Event::Member:             return "batch-member";
		case Event::SelfWait:           return "self-wait";
		case Event::Begin:              return "begin";
		case Event::End:                return "end";
		case Event::QueueOperation:     return record.kind == Kind::GpuPresent ? "gpu-present" : "gpu-submit";
		case Event::SemaphoreWait:      return "gpu-semaphore-wait";
		case Event::SemaphoreSignal:    return "gpu-semaphore-signal";
		}
		return "unknown";
	}

	static const char* KindName(Kind kind)
	{
		switch (kind)
		{
		case Kind::GraphTask:      return "task";
		case Kind::AsyncTask:      return "async-task";
		case Kind::ParallelFor:    return "parallel-for";
		case Kind::RecordingBatch: return "recording-batch";
		case Kind::RecordingJob:   return "recording-job";
		case Kind::GpuSubmission:  return "gpu-submission";
		case Kind::GpuFence:       return "gpu-fence";
		case Kind::GpuDevice:      return "gpu-device";
		case Kind::GpuPresent:     return "gpu-present";
		case Kind::Swapchain:      return "swapchain";
		}
		return "unknown";
	}

	static void FormatRecord(std::ostream& output, const Record& record)
	{
		output << "[KWait] " << EventName(record) << " id=" << record.id
			<< " timestamp_us=" << record.timestamp << " thread=" << record.thread
			<< " os_thread=" << record.osThread << " task=" << record.task
			<< " task_name=" << std::quoted(record.taskName) << " target_kind=" << KindName(record.kind)
			<< " target=" << record.target << " target_name=" << std::quoted(record.targetName)
			<< " target_thread=" << std::quoted(record.targetThread)
			<< " resource=" << std::quoted(record.resource);
		switch (record.event)
		{
		case Event::Started:
			if (record.related)
			{
				output << " parent=" << record.related;
			}
			break;
		case Event::DependencyAdded:
		case Event::DependencyResolved:
			output << " prerequisite=" << record.related;
			break;
		case Event::Member:
			output << " member=" << record.related;
			break;
		case Event::QueueOperation:
			output << " queue=" << record.queue << " fence=" << record.related;
			break;
		case Event::SemaphoreWait:
		case Event::SemaphoreSignal:
			output << " semaphore=" << record.related << " submit_index=" << record.submitIndex;
			break;
		case Event::Begin:
		case Event::End:
			if (record.kind == Kind::GpuFence)
			{
				output << " submission=" << record.related;
			}
			break;
		default:
			break;
		}
		if (record.result != NoResult)
		{
			output << " result=" << record.result;
		}
		if (record.event == Event::End)
		{
			output << " elapsed_us=" << record.elapsed;
		}
		output << '\n';
	}

	static bool WriteOutput(const std::string& text)
	{
		const char* data = text.data();
		size_t remaining = text.size();
#ifdef _WIN32
		const HANDLE output = GetStdHandle(STD_ERROR_HANDLE);
#else
		// A closed pipe must not send SIGPIPE to the application.
		sigset_t blocked;
		sigemptyset(&blocked);
		sigaddset(&blocked, SIGPIPE);
		pthread_sigmask(SIG_BLOCK, &blocked, nullptr);
#endif
		// Bypass the CRT stream lock so a stalled sink cannot hold it across process exit.
		while (remaining)
		{
#ifdef _WIN32
			DWORD written = 0;
			if (!WriteFile(output, data, static_cast<DWORD>(remaining), &written, nullptr) || !written)
			{
				return false;
			}
#else
			const auto written = write(STDERR_FILENO, data, remaining);
			if (written < 0 && errno == EINTR)
			{
				continue;
			}
			if (written <= 0)
			{
				return false;
			}
#endif
			data += written;
			remaining -= written;
		}
		return true;
	}

	class Recorder
	{
		struct Slot
		{
			std::atomic<uint64_t> sequence{0};
			Record record;
		};

		std::array<Slot, QueueCapacity> m_Queue;
		std::atomic<uint64_t> m_Write{0};
		uint64_t m_Read = 0;
		std::mutex m_ShutdownMutex;
		std::condition_variable m_Changed;
		std::atomic<uint64_t> m_Dropped{0};
		std::atomic<bool> m_Closing{false};
		bool m_Stopped = false;

		bool Pop(Record& record) noexcept
		{
			Slot& slot = m_Queue[m_Read % m_Queue.size()];
			if (slot.sequence.load(std::memory_order_acquire) != m_Read + 1)
			{
				return false;
			}
			record = slot.record;
			slot.sequence.store(m_Read + m_Queue.size(), std::memory_order_release);
			++m_Read;
			return true;
		}

		void Drain()
		{
			std::array<Record, 16> batch;
			while (true)
			{
				size_t count = 0;
				while (count < batch.size() && Pop(batch[count]))
				{
					++count;
				}

				const uint64_t dropped = m_Dropped.exchange(0, std::memory_order_relaxed);
				if (count || dropped)
				{
					std::ostringstream output;
					for (size_t i = 0; i < count; ++i)
					{
						FormatRecord(output, batch[i]);
					}
					if (dropped)
					{
						output << "[KWait] dropped count=" << dropped << '\n';
					}
					if (!WriteOutput(output.str()))
					{
						return;
					}
				}
				else
				{
					std::unique_lock<std::mutex> lock(m_ShutdownMutex);
					if (m_Closing.load(std::memory_order_acquire))
					{
						return;
					}
					m_Changed.wait_for(lock, std::chrono::milliseconds(5),
						[this] { return m_Closing.load(std::memory_order_acquire); });
				}
			}
		}

	public:
		Recorder()
		{
			for (size_t i = 0; i < m_Queue.size(); ++i)
			{
				m_Queue[i].sequence.store(i, std::memory_order_relaxed);
			}
		}

		void Push(const Record& record) noexcept
		{
			if (m_Closing.load(std::memory_order_relaxed))
			{
				return;
			}
			// Each slot alternates between one producer's ticket and the reader's ticket.
			uint64_t ticket = m_Write.load(std::memory_order_relaxed);
			while (true)
			{
				Slot& slot = m_Queue[ticket % m_Queue.size()];
				const uint64_t sequence = slot.sequence.load(std::memory_order_acquire);
				if (sequence < ticket)
				{
					m_Dropped.fetch_add(1, std::memory_order_relaxed);
					return;
				}
				if (sequence == ticket && m_Write.compare_exchange_weak(ticket, ticket + 1, std::memory_order_relaxed))
				{
					slot.record = record;
					slot.sequence.store(ticket + 1, std::memory_order_release);
					return;
				}
				ticket = m_Write.load(std::memory_order_relaxed);
			}
		}

		void Run() noexcept
		{
			try
			{
				Drain();
			}
			catch (...)
			{
				// The diagnostic thread can stop if formatting or the output sink fails.
			}
			{
				std::lock_guard<std::mutex> lock(m_ShutdownMutex);
				m_Closing.store(true, std::memory_order_release);
				m_Stopped = true;
			}
			m_Changed.notify_all();
		}

		void Close() noexcept
		{
			std::unique_lock<std::mutex> lock(m_ShutdownMutex);
			m_Closing.store(true, std::memory_order_release);
			m_Changed.notify_all();
			m_Changed.wait_for(lock, std::chrono::milliseconds(100), [this] { return m_Stopped; });
		}
	};

	static Recorder* GetRecorder() noexcept
	{
		// A writer stuck in the OS may outlive the bounded exit drain.
		alignas(Recorder) static unsigned char storage[sizeof(Recorder)];
		static Recorder* const recorder = []() noexcept -> Recorder*
		{
			try
			{
				Recorder* instance = new (storage) Recorder;
				std::thread([instance] { instance->Run(); }).detach();
				std::atexit([] { GetRecorder()->Close(); });
				return instance;
			}
			catch (...)
			{
				return nullptr;
			}
		}();
		return recorder;
	}

	static void Emit(Event event, uint64_t id, const Target& target, uint64_t related = 0,
		uint64_t queue = 0, uint32_t submitIndex = 0, int32_t result = NoResult,
		long long elapsed = 0) noexcept
	{
		if (Recorder* recorder = GetRecorder())
		{
			Record record{};
			record.event = event;
			record.kind = target.kind;
			record.id = id;
			record.task = currentTask.id;
			record.target = target.id;
			record.related = related;
			record.queue = queue;
			record.submitIndex = submitIndex;
			record.result = result;
			record.timestamp = Microseconds(Clock::now().time_since_epoch());
			record.elapsed = elapsed;
			record.osThread = std::this_thread::get_id();
			CopyText(record.thread, threadName);
			CopyText(record.taskName, currentTask.name);
			CopyText(record.targetName, target.name);
			CopyText(record.targetThread, target.thread);
			CopyText(record.resource, target.resource);
			recorder->Push(record);
		}
	}
}

using KWaitTraceDetail::AllocateId;
using KWaitTraceDetail::Clock;
using KWaitTraceDetail::CopyText;
using KWaitTraceDetail::Emit;
using KWaitTraceDetail::Event;
using KWaitTraceDetail::Microseconds;
using KWaitTraceDetail::NoResult;

struct KWaitTrace::TaskInfo
{
	Kind kind;
	uint64_t id;
	char name[64];
	char resource[384];
};

bool KWaitTrace::IsEnabled() noexcept
{
	static const bool enabled = []()
	{
#ifdef _WIN32
		char* value = nullptr;
		size_t size = 0;
		_dupenv_s(&value, &size, "KAPP_TRACE_WAITS");
		const bool result = value && std::strcmp(value, "1") == 0;
		std::free(value);
		return result;
#else
		const char* value = std::getenv("KAPP_TRACE_WAITS");
		return value && std::strcmp(value, "1") == 0;
#endif
	}();
	return enabled;
}

void KWaitTrace::SetThreadName(const char* name) noexcept
{
	if (IsEnabled())
	{
		CopyText(KWaitTraceDetail::threadName, name);
	}
}

KWaitTrace::Task::Task(Kind kind, const char* name, const char* resource) noexcept
{
	if (IsEnabled())
	{
		try
		{
			auto info = std::make_shared<TaskInfo>();
			info->kind = kind;
			info->id = AllocateId();
			CopyText(info->name, name);
			CopyText(info->resource, resource);
			m_Info = std::move(info);
		}
		catch (...)
		{
			// A task can run without a trace descriptor.
		}
	}
}

KWaitTrace::Target KWaitTrace::Task::Describe(const char* thread) const noexcept
{
	return m_Info ? Target{m_Info->kind, m_Info->id, m_Info->name, thread, m_Info->resource} : Target{};
}

KWaitTrace::WaitScope KWaitTrace::Task::OnWait(const char* thread) const noexcept
{
	return {Describe(thread)};
}

void KWaitTrace::Task::Queued(const char* thread) const noexcept
{
	if (m_Info)
	{
		Emit(Event::Queued, m_Info->id, Describe(thread));
	}
}

void KWaitTrace::Task::Done(bool cancelled) const noexcept
{
	if (m_Info)
	{
		Emit(cancelled ? Event::Cancelled : Event::Completed, m_Info->id, Describe());
	}
}

void KWaitTrace::Task::SetHeld(bool held) const noexcept
{
	if (m_Info)
	{
		Emit(held ? Event::Held : Event::Released, m_Info->id, Describe());
	}
}

void KWaitTrace::Task::DependencyAdded(const Task& prerequisite) const noexcept
{
	if (m_Info && prerequisite.m_Info)
	{
		Emit(Event::DependencyAdded, m_Info->id, Describe(), prerequisite.m_Info->id);
	}
}

void KWaitTrace::Task::DependencyResolved(const Task& prerequisite) const noexcept
{
	if (m_Info && prerequisite.m_Info)
	{
		Emit(Event::DependencyResolved, m_Info->id, Describe(), prerequisite.m_Info->id);
	}
}

void KWaitTrace::Task::AddMember(const Task& member) const noexcept
{
	if (m_Info && member.m_Info)
	{
		Emit(Event::Member, m_Info->id, Describe(), member.m_Info->id);
	}
}

void KWaitTrace::Task::SelfWait(const char* thread) const noexcept
{
	if (m_Info)
	{
		Emit(Event::SelfWait, m_Info->id, Describe(thread));
	}
}

KWaitTrace::TaskScope::TaskScope(const Task& task) noexcept
	: m_Active(static_cast<bool>(task))
{
	if (m_Active)
	{
		m_Previous = KWaitTraceDetail::currentTask;
		KWaitTraceDetail::currentTask = task.Describe(KWaitTraceDetail::threadName);
		Emit(Event::Started, KWaitTraceDetail::currentTask.id, KWaitTraceDetail::currentTask, m_Previous.id);
	}
}

KWaitTrace::TaskScope::~TaskScope()
{
	if (m_Active)
	{
		KWaitTraceDetail::currentTask = m_Previous;
	}
}

KWaitTrace::WaitScope::~WaitScope()
{
	End(NoResult);
}

uint64_t KWaitTrace::WaitScope::Begin(const Target& target, uint64_t related) noexcept
{
	if (!m_Id && target.id && IsEnabled())
	{
		m_Id = AllocateId();
		m_Target = target;
		m_Related = related;
		m_Start = Clock::now();
		Emit(Event::Begin, m_Id, m_Target, m_Related);
	}
	return m_Id;
}

void KWaitTrace::WaitScope::End(int32_t result) noexcept
{
	if (m_Id)
	{
		Emit(Event::End, m_Id, m_Target, m_Related, 0, 0, result, Microseconds(Clock::now() - m_Start));
		m_Id = 0;
	}
}

uint64_t KWaitTrace::QueueOperation(Kind kind, uint64_t queue, uint64_t fence, int32_t result) noexcept
{
	if (!IsEnabled())
	{
		return 0;
	}
	const uint64_t id = AllocateId();
	Emit(Event::QueueOperation, id, {kind, id}, fence, queue, 0, result);
	return id;
}

void KWaitTrace::Semaphore(Kind kind, uint64_t operation, uint64_t semaphore, uint32_t submitIndex, bool signal) noexcept
{
	if (operation)
	{
		Emit(signal ? Event::SemaphoreSignal : Event::SemaphoreWait, operation,
			{kind, operation}, semaphore, 0, submitIndex);
	}
}
