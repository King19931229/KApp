#pragma once
#include "KBase/Interface/IKRunable.h"
#include "KBase/Interface/Task/IKTaskGraph.h"

class KRenderThread : public IKRunable
{
public:
	KRenderThread();
	~KRenderThread();

	virtual void StartUp() override;
	virtual void Run() override;
	virtual void ShutDown() override;
};

template<typename TaskName, typename Command>
inline void EnqueueRenderCommand(Command command)
{
	if (IsInRenderThread())
	{
		command();
		return;
	}
	GetTaskGraphManager()->CreateAndDispatch(MakeLambdaTaskWork(std::move(command), TaskName::GetName()),
		NamedThread::RENDER_THREAD, {});
}

#define ENQUEUE_RENDER_COMMAND(Name)\
	struct KRender##Name##Task\
	{\
		static const char* GetName() { return #Name; }\
	};\
	EnqueueRenderCommand<KRender##Name##Task>

#define FLUSH_RENDER_COMMAND()\
{\
	if (!IsInRenderThread())\
	{\
		static const IKTaskWorkPtr marker = std::make_shared<KEmptyTaskWork>("Render queue flush marker");\
		IKGraphTaskEventRef completeEvent = GetTaskGraphManager()->CreateAndDispatch(marker, NamedThread::RENDER_THREAD, {});\
		completeEvent->WaitForCompletion();\
	}\
}

class KFrameSync
{
protected:
	IKGraphTaskEventRef m_Event[2];
	uint32_t m_CurrentIdx;
public:
	KFrameSync();
	~KFrameSync();

	void Sync();
};
