#include "KRenderThread.h"
#include "KBase/Interface/Task/IKTaskGraph.h"

KRenderThread::KRenderThread()
{
}

KRenderThread::~KRenderThread()
{
}

void KRenderThread::StartUp()
{
}

void KRenderThread::Run()
{
	GetTaskGraphManager()->AttachToThread(NamedThread::RENDER_THREAD);
	GetTaskGraphManager()->ProcessTaskUntilQuit(NamedThread::RENDER_THREAD);
}

void KRenderThread::ShutDown()
{
	GetTaskGraphManager()->RequestThreadQuit(NamedThread::RENDER_THREAD);
}

KFrameSync::~KFrameSync()
{
	if (m_PreviousRenderTask) m_PreviousRenderTask->WaitForCompletion();
}

void KFrameSync::Sync()
{
	// Pace game-thread work against the previous render task, independently of GPU completion.
	static const IKTaskWorkPtr marker = std::make_shared<KEmptyTaskWork>("Frame sync marker");
	auto current = GetTaskGraphManager()->CreateAndDispatch(marker, NamedThread::RENDER_THREAD, {});
	if (m_PreviousRenderTask) m_PreviousRenderTask->WaitForCompletion();
	m_PreviousRenderTask = std::move(current);
}
