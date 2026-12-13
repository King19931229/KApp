#pragma once
#include <chrono>
#include <cstdint>
#include <memory>

class KWaitTrace
{
	struct TaskInfo;

public:
	enum class Kind
	{
		GraphTask,
		AsyncTask,
		ParallelFor,
		RecordingBatch,
		RecordingJob,
		GpuSubmission,
		GpuFence,
		GpuDevice,
		GpuPresent,
		Swapchain
	};

	struct Target
	{
		Kind kind = Kind::GraphTask;
		uint64_t id = 0;
		const char* name = nullptr;
		const char* thread = nullptr;
		const char* resource = nullptr;
	};

	static bool IsEnabled() noexcept;
	static void SetThreadName(const char* name) noexcept;

	class WaitScope;

	class Task
	{
		std::shared_ptr<const TaskInfo> m_Info;

	public:
		Task() = default;
		Task(Kind kind, const char* name, const char* resource = nullptr) noexcept;

		explicit operator bool() const noexcept { return m_Info != nullptr; }
		Target Describe(const char* thread = nullptr) const noexcept;
		WaitScope OnWait(const char* thread) const noexcept;
		void Queued(const char* thread) const noexcept;
		void Done(bool cancelled = false) const noexcept;
		void SetHeld(bool held) const noexcept;
		void DependencyAdded(const Task& prerequisite) const noexcept;
		void DependencyResolved(const Task& prerequisite) const noexcept;
		void AddMember(const Task& member) const noexcept;
		void SelfWait(const char* thread) const noexcept;
	};

	class TaskScope
	{
		Target m_Previous;
		bool m_Active;

	public:
		explicit TaskScope(const Task& task) noexcept;
		~TaskScope();

		TaskScope(const TaskScope&) = delete;
		TaskScope& operator=(const TaskScope&) = delete;
	};

	class WaitScope
	{
		friend class Task;
		Target m_Target;
		uint64_t m_Id = 0;
		uint64_t m_Related = 0;
		std::chrono::steady_clock::time_point m_Start;

		WaitScope(const Target& target) noexcept : m_Target(target) {}

	public:
		WaitScope() = default;
		~WaitScope();

		// KEvent calls this only when it has to block. Destruction ends the wait.
		void operator()() noexcept { Begin(m_Target); }
		uint64_t Begin(const Target& target, uint64_t related = 0) noexcept;
		void End(int32_t result) noexcept;

		WaitScope(const WaitScope&) = delete;
		WaitScope& operator=(const WaitScope&) = delete;
	};

	static uint64_t QueueOperation(Kind kind, uint64_t queue, uint64_t fence, int32_t result) noexcept;
	static void Semaphore(Kind kind, uint64_t operation, uint64_t semaphore, uint32_t submitIndex, bool signal) noexcept;
};
