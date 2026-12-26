#include "KHeadlessSwapChain.h"
#include "Interface/IKRenderWindow.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKRenderPass.h"
#include "Interface/IKQueue.h"
#include "Internal/KRenderGlobal.h"
#include "Interface/IKRenderDevice.h"

KHeadlessSwapChain::~KHeadlessSwapChain()
{
	ASSERT_RESULT(!m_RenderPass);
}

bool KHeadlessSwapChain::Init(IKRenderWindow* window)
{
	UnInit();
	uint32_t width = 0, height = 0;
	if (!window || !window->GetSize(width, height) || !width || !height)
	{
		return false;
	}
	m_Window = window;
	m_Width = (uint32_t)width;
	m_Height = (uint32_t)height;
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	if (!device->CreateQueue(m_Queue) || !m_Queue->Init(QUEUE_GRAPHICS, 0) ||
		!device->CreateSemaphore(m_ImageAvailable) || !m_ImageAvailable->Init() ||
		!device->CreateSemaphore(m_RenderFinished) || !m_RenderFinished->Init())
	{
		UnInit();
		return false;
	}
	{
		device->CreateRenderTarget(m_Color);
		device->CreateRenderTarget(m_Depth);
		device->CreateRenderPass(m_RenderPass);
		if (!m_Color->InitFromColor(m_Width, m_Height, 1, 1, PF_R8G8B8A8_UNORM) ||
			!m_Depth->InitFromDepthStencil(m_Width, m_Height, 1, true))
		{
			UnInit();
			return false;
		}
		m_RenderPass->SetAsSwapChainPass(false);
		m_RenderPass->SetColorAttachment(0, m_Color->GetFrameBuffer());
		m_RenderPass->SetClearColor(0, { 0, 0, 0, 0 });
		m_RenderPass->SetDepthStencilAttachment(m_Depth->GetFrameBuffer());
		m_RenderPass->SetClearDepthStencil({ 1, 0 });
		if (!m_RenderPass->Init())
		{
			UnInit();
			return false;
		}
	}
	for (auto callback : m_RecreateCallbacks) (*callback)(m_Width, m_Height);
	return true;
}

bool KHeadlessSwapChain::UnInit()
{
	if (m_Window) KRenderGlobal::RenderDevice->Wait();
	SAFE_UNINIT(m_RenderPass);
	SAFE_UNINIT(m_Color);
	SAFE_UNINIT(m_Depth);
	SAFE_UNINIT(m_CompletionFence);
	SAFE_UNINIT(m_ImageAvailable);
	SAFE_UNINIT(m_RenderFinished);
	SAFE_UNINIT(m_Queue);
	m_Submitted = false;
	m_Window = nullptr;
	m_Width = m_Height = 0;
	// Device::RecreateSwapChain uses UnInit/Init on the same object.
	return true;
}

bool KHeadlessSwapChain::Recreate()
{
	return Init(m_Window);
}

IKFencePtr KHeadlessSwapChain::TakeCompletionFence()
{
	return std::move(m_CompletionFence);
}

SwapChainAcquireResult KHeadlessSwapChain::AcquireNextImage(uint32_t& imageIndex)
{
	uint32_t width = 0, height = 0;
	if (!m_Window || !m_Window->GetSize(width, height)) return SCAR_FAILED;
	if (width != m_Width || height != m_Height) return SCAR_OUT_OF_DATE;
	if (!KRenderGlobal::RenderDevice->CreateFence(m_CompletionFence) || !m_CompletionFence->Init(false))
	{
		SAFE_UNINIT(m_CompletionFence);
		return SCAR_FAILED;
	}

	// Graphics queue 0 alternates acquire and render. Each wait consumes the
	// previous signal before the same binary semaphore is signaled again.
	std::vector<KSemaphoreWaitInfo> waits;
	if (m_Submitted) waits.push_back({ m_RenderFinished, PIPELINE_STAGE_ALL_COMMANDS });
	if (!m_Queue->Submit(nullptr, waits, { m_ImageAvailable }, nullptr))
	{
		SAFE_UNINIT(m_CompletionFence);
		return SCAR_FAILED;
	}
	imageIndex = 0;
	return SCAR_SUCCESS;
}

void KHeadlessSwapChain::PresentQueue(bool& needResize)
{
	for (auto callback : m_PrePresentCallbacks) (*callback)(0, KRenderGlobal::CurrentFrameNum);
	m_Submitted = true;
	needResize = false;
	for (auto callback : m_PostPresentCallbacks) (*callback)(0, KRenderGlobal::CurrentFrameNum);
}

IKRenderPassPtr KHeadlessSwapChain::GetRenderPass(uint32_t chainIndex)
{
	return chainIndex == 0 ? m_RenderPass : nullptr;
}

IKFrameBufferPtr KHeadlessSwapChain::GetColorFrameBuffer(uint32_t chainIndex)
{
	return chainIndex == 0 && m_Color ? m_Color->GetFrameBuffer() : nullptr;
}

IKFrameBufferPtr KHeadlessSwapChain::GetDepthStencilFrameBuffer(uint32_t chainIndex)
{
	return chainIndex == 0 && m_Depth ? m_Depth->GetFrameBuffer() : nullptr;
}
