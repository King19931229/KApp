#pragma once
#include <memory>
#include <functional>
#include <type_traits>
#include <utility>

struct IKTaskWork
{
	virtual ~IKTaskWork() {}
	virtual void DoWork() = 0;
	virtual void Abandon() {}
	virtual const char* GetDebugInfo() { return "PleaseAssignTaskWorkName"; }
};
typedef std::shared_ptr<IKTaskWork> IKTaskWorkPtr;

template<typename Task>
class KTaskWork : public IKTaskWork
{
protected:
	Task m_Task;
public:
	template <typename Arg0Type, typename... ArgTypes>
	KTaskWork(Arg0Type&& Arg0, ArgTypes&&... Args)
		: m_Task(std::forward<Arg0Type>(Arg0), std::forward<ArgTypes>(Args)...)
	{
	}

	void DoWork() override
	{
		m_Task.DoWork();
	}

	void Abandon() override
	{
		m_Task.Abandon();
	}

	const char* GetDebugInfo() override
	{
		return m_Task.GetDebugInfo();
	}
};

struct KEmptyTaskWork : public IKTaskWork
{
	const char* name;

	explicit KEmptyTaskWork(const char* taskName = "Empty task")
		: name(taskName)
	{}
	void DoWork() override {}
	const char* GetDebugInfo() override { return name; }
};

template<typename Function>
struct KCallableTaskWork : public IKTaskWork
{
	Function function;
	const char* name;
	KCallableTaskWork(Function task, const char* taskName = "Lambda task")
		: function(std::move(task)), name(taskName)
	{}

	void DoWork() override
	{
		function();
	}

	const char* GetDebugInfo() override { return name; }
};

using KLambdaTaskWork = KCallableTaskWork<std::function<void()>>;

template<typename Function>
IKTaskWorkPtr MakeLambdaTaskWork(Function&& task, const char* taskName = "Lambda task")
{
	return std::make_shared<KCallableTaskWork<std::decay_t<Function>>>(std::forward<Function>(task), taskName);
}

IKTaskWorkPtr CreateTaskWork(IKTaskWork* work);
