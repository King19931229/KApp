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

KFrameSync::KFrameSync()
	: m_CurrentIdx(0)
{}

KFrameSync::~KFrameSync()
{
	if (m_Event[0])
	{
		m_Event[0]->WaitForCompletion();
	}
	if (m_Event[1])
	{
		m_Event[1]->WaitForCompletion();
	}
}

void KFrameSync::Sync()
{
	static const IKTaskWorkPtr marker = std::make_shared<KEmptyTaskWork>("Frame sync marker");
	m_Event[m_CurrentIdx] = GetTaskGraphManager()->CreateAndDispatch(marker, NamedThread::RENDER_THREAD, {});

	m_CurrentIdx = (m_CurrentIdx + 1) % 2;

	if (m_Event[m_CurrentIdx])
	{
		m_Event[m_CurrentIdx]->WaitForCompletion();
		m_Event[m_CurrentIdx].reset();
	}
}
