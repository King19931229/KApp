#pragma once
#include "Interface/IKRenderCore.h"
#include "Interface/IKRenderDevice.h"
#include "Interface/IKRenderer.h"
#include "Interface/IKSwapChain.h"
#include "Interface/IKRenderWindow.h"

#include "KRender/Internal/KDebugConsole.h"

#include "Internal/Controller/KCameraMoveController.h"
#include "Internal/Controller/KUIOverlayController.h"
#include "Internal/Controller/KGizmoController.h"

#include "KBase/Publish/KRunableThread.h"
#include "KRenderThread.h"

#include <unordered_set>
#include <chrono>
#include <atomic>
#include <deque>
#include <algorithm>

#define STD_TIME_POINT_NOW() std::chrono::high_resolution_clock::now()
#define STD_TIME_POINT_UNDEFINED() std::chrono::high_resolution_clock::time_point()
#define STD_TIME_POINT_SPAN(type, span) std::chrono::duration_cast<std::chrono::duration<type>>(span).count()
#define STD_TIME_POINT_TYPE std::chrono::high_resolution_clock::time_point

class KRenderCore : public IKRenderCore
{
protected:
	IKRenderDevice* m_Device;
	KDebugConsole* m_DebugConsole;
	KCamera m_Camera;

	KRunableThreadPtr m_RenderThread;
	KFrameSync m_FrameSync;

	IKGizmoPtr m_Gizmo;
	IKCameraCubePtr m_CameraCube;

	KCameraMoveController m_CameraMoveController;
	KUIOverlayController m_UIController;
	KGizmoController m_GizmoContoller;

	KKeyboardCallbackType m_KeyCallback;

	KDeviceInitCallback m_DeviceInitCallback;
	KDeviceUnInitCallback m_DeviceUnInitCallback;

	IKRenderer::OnWindowRenderCallback m_MainWindowRenderCB;

	IKRenderWindow* m_MainWindow;
	std::vector<IKRenderWindow*> m_SecordaryWindows;
	struct PendingFrameFence
	{
		uint64_t frameNum = 0;
		std::vector<IKFencePtr> fences;
	};
	std::deque<PendingFrameFence> m_PendingFrameFences;
	std::atomic<uint64_t> m_CompletedRenderFrame{ UINT64_MAX };

	typedef std::unordered_set<KRenderCoreInitCallback*> InitCallbackSet;
	InitCallbackSet m_InitCallbacks;

	typedef std::unordered_set<KRenderCoreUIRenderCallback*> UICallbackSet;
	UICallbackSet m_UICallbacks;

	STD_TIME_POINT_TYPE m_LastTickTime;

	bool m_bInit;
	std::atomic_bool m_bTickShouldEnd;
	bool m_bSwapChainResized;
	KEditorViewport m_EditorViewport;
	uint32_t m_EditorRenderWidth = 0, m_EditorRenderHeight = 0;
	uint64_t m_EditorTexture = 0;
	IKFrameBufferPtr m_EditorFramebuffer;

	bool InitPostProcess();
	bool UnInitPostProcess();

	bool InitGlobalManager();
	bool UnInitGlobalManager();

	bool InitRenderer();
	bool InitUISwapChain();
	bool InitController();
	bool InitGizmo();

	bool UnInitRenderer();
	bool UnInitUISwapChain();
	bool UnInitController();
	bool UnInitGizmo();

	bool InitRenderResource();
	bool UnInitRenderResource();

	bool UpdateFrameTime();
	bool UpdateUIOverlay();
	bool UpdateController();
	bool UpdateGizmo();

	void Update();
	void Render();
	void PollCompletedFrames();
	void DrainPendingFrameFences();

	// 为了敏捷开发插入的测试代码
	void DebugCode();
public:
	KRenderCore();
	virtual ~KRenderCore();

	virtual bool Init(IKRenderDevicePtr& device, IKRenderWindowPtr& window, KRenderCoreWindowInit windowInit);
	virtual bool UnInit();
	virtual bool IsInit() const;

	virtual bool StartRenderThread();
	virtual bool EndRenderThread();

	virtual bool TickShouldEnd();
	virtual bool Tick();
	virtual bool Wait();

	virtual bool RegisterSecordaryWindow(IKRenderWindowPtr& window);
	virtual bool UnRegisterSecordaryWindow(IKRenderWindowPtr& window);

	virtual bool RegisterInitCallback(KRenderCoreInitCallback* callback);
	virtual bool UnRegisterInitCallback(KRenderCoreInitCallback* callback);
	virtual bool UnRegistertAllInitCallback();

	virtual bool RegisterUIRenderCallback(KRenderCoreUIRenderCallback* callback);
	virtual bool UnRegisterUIRenderCallback(KRenderCoreUIRenderCallback* callback);
	virtual bool UnRegistertAllUIRenderCallback();

	virtual IKRenderScene* GetRenderScene();
	virtual IKRenderer* GetRenderer();
	bool IsRenderFrameFinished(uint64_t frameNum) const override
	{
		const uint64_t completed = m_CompletedRenderFrame.load();
		return completed != UINT64_MAX && frameNum <= completed;
	}

	virtual IKRenderWindow* GetMainWindow() { return m_MainWindow; }
	virtual IKRenderDevice* GetRenderDevice() { return m_Device; }

	virtual IKGizmoPtr GetGizmo() { return m_Gizmo; }
	virtual KCamera* GetCamera() { return &m_Camera; }
	virtual IKCameraMoveController* GetCameraController() { return &m_CameraMoveController; }
	void SetEditorViewport(const KEditorViewport& viewport) override;
	uint64_t GetEditorViewportTexture() override;
	void CollectUnusedResources() override;
	void OnSceneLoaded() override;
};
