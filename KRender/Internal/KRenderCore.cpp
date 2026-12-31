#include "KRenderCore.h"
#include "KFrameProfile.h"

#include "Interface/IKRenderWindow.h"
#include "Interface/IKRenderDevice.h"

#include "Internal/KRenderGlobal.h"

#include "KBase/Interface/IKAssetLoader.h"
#include "KBase/Interface/IKCodec.h"
#include "KBase/Interface/IKLog.h"
#include "KBase/Interface/Entity/IKEntityManager.h"
#include "KBase/Publish/KPlatform.h"
#include "KBase/Publish/KTimer.h"

#include "Internal/Object/KDebugDrawer.h"

#include "Internal/KRenderGlobal.h"
#include "Internal/KConstantGlobal.h"
#include "Internal/ECS/KECSGlobal.h"

#include "KRenderImGui.h"

#ifdef _WIN32
#	pragma warning(disable:4996)
#endif

EXPORT_DLL IKRenderCorePtr CreateRenderCore()
{
	return IKRenderCorePtr(KNEW KRenderCore());
}

KRenderCore::KRenderCore()
	: m_bInit(false),
	m_bTickShouldEnd(false),
	m_bSwapChainResized(false),
	m_Device(nullptr),
	m_MainWindow(nullptr),
	m_DebugConsole(nullptr),
	m_Gizmo(nullptr)
{
}

KRenderCore::~KRenderCore()
{
	ASSERT_RESULT(m_SecordaryWindows.empty());
	assert(!m_DebugConsole);
}

bool KRenderCore::InitPostProcess()
{
	uint32_t width = 0, height = 0;
	m_MainWindow->GetSize(width, height);

	KRenderGlobal::PostProcessManager.Init(width, height, 1, PF_R16G16B16A16_FLOAT);
#if 0
	auto startPoint = KRenderGlobal::PostProcessManager.GetStartPointPass();

	auto pass = KRenderGlobal::PostProcessManager.CreatePass();
	pass->CastPass()->SetShader("postprocess/screenquad.vert", "postprocess/postprocess.frag");
	pass->CastPass()->SetScale(1.0f);
	pass->CastPass()->SetFormat(PF_R8G8B8A8_UNORM);

	auto pass2 = KRenderGlobal::PostProcessManager.CreatePass();
	pass2->CastPass()->SetShader("postprocess/screenquad.vert", "postprocess/postprocess2.frag");
	pass2->CastPass()->SetScale(1.0f);
	pass2->CastPass()->SetFormat(PF_R8G8B8A8_UNORM);

	auto pass3 = KRenderGlobal::PostProcessManager.CreatePass();
	pass3->CastPass()->SetShader("postprocess/screenquad.vert", "postprocess/postprocess3.frag");
	pass3->CastPass()->SetScale(1.0f);
	pass3->CastPass()->SetFormat(PF_R8G8B8A8_UNORM);

	KRenderGlobal::PostProcessManager.CreateConnection(startPoint, 0, pass, 0);
	KRenderGlobal::PostProcessManager.CreateConnection(startPoint, 0, pass2, 0);
	KRenderGlobal::PostProcessManager.CreateConnection(pass, 0, pass3, 0);
	KRenderGlobal::PostProcessManager.CreateConnection(pass2, 0, pass3, 1);

#ifdef _WIN32
	KRenderGlobal::PostProcessManager.Save("postprocess.json");
	KRenderGlobal::PostProcessManager.Load("postprocess.json");
#endif

#endif
	KRenderGlobal::PostProcessManager.Construct();
	return true;
}

bool KRenderCore::UnInitPostProcess()
{
	if (m_EditorTexture && m_MainWindow->GetUIOverlay()) m_MainWindow->GetUIOverlay()->UnregisterTexture(m_EditorTexture);
	m_EditorTexture = 0;
	m_EditorFramebuffer.reset();
	m_EditorRenderWidth = m_EditorRenderHeight = 0;
	KRenderGlobal::PostProcessManager.UnInit();
	return true;
}

bool KRenderCore::InitGlobalManager()
{
	KRenderDeviceProperties* property = nullptr;
	ASSERT_RESULT(m_Device->QueryProperty(&property));

	KRenderGlobal::RenderDevice = m_Device;
	KRenderGlobal::Statistics.ResetDrawStatistics();
	KRenderGlobal::ImmediateCommandList.Init();
	KRenderGlobal::FrameResourceManager.Init();
	KRenderGlobal::MeshManager.Init();
	KRenderGlobal::ShaderManager.Init();
	KRenderGlobal::TextureManager.Init();
	KRenderGlobal::SamplerManager.Init();
	KRenderGlobal::PipelineManager.Init();
	KRenderGlobal::MaterialManager.Init();
	KRenderGlobal::DynamicConstantBufferManager.Init(property->uniformBufferOffsetAlignment, property->uniformBufferMaxRange);
	KRenderGlobal::InstanceBufferManager.Init(sizeof(KVertexDefinition::INSTANCE_DATA_MATRIX4F), 65536);
	KRenderGlobal::VirtualGeometryManager.Init();
	KRenderGlobal::VirtualTextureManager.Init(256, 4, 4);

	KRenderGlobal::QuadDataProvider.Init();

	return true;
}

bool KRenderCore::UnInitGlobalManager()
{
	KRenderGlobal::QuadDataProvider.UnInit();

	KRenderGlobal::VirtualTextureManager.UnInit();
	KRenderGlobal::VirtualGeometryManager.UnInit();
	KRenderGlobal::MeshManager.UnInit();
	KRenderGlobal::MaterialManager.UnInit();
	KRenderGlobal::TextureManager.UnInit();
	KRenderGlobal::SamplerManager.UnInit();
	KRenderGlobal::ShaderManager.UnInit();
	KRenderGlobal::PipelineManager.UnInit();
	KRenderGlobal::FrameResourceManager.UnInit();
	KRenderGlobal::DynamicConstantBufferManager.UnInit();
	KRenderGlobal::InstanceBufferManager.UnInit();

	KRenderGlobal::ImmediateCommandList.UnInit();

	KRenderGlobal::RenderDevice = nullptr;

	return true;
}

bool KRenderCore::InitRenderer()
{
	uint32_t width = 0, height = 0;
	m_MainWindow->GetSize(width, height);

	m_CameraCube = CreateCameraCube();
	m_CameraCube->Init(m_Device, &m_Camera);

	KRendererInitContext initContext;
	initContext.camera = &m_Camera;
	initContext.cameraCube = m_CameraCube;
	initContext.width = (uint32_t)width;
	initContext.height = (uint32_t)height;
	initContext.enableAsyncCompute = false;
	initContext.enableMultithreadRender = true;

	KRenderGlobal::Renderer.Init(initContext);

	return true;
}

bool KRenderCore::UnInitRenderer()
{
	KRenderGlobal::Renderer.UnInit();

	m_CameraCube->UnInit();
	m_CameraCube = nullptr;

	return true;
}

bool KRenderCore::InitUISwapChain()
{
	ASSERT_RESULT(m_MainWindow != nullptr);
	m_MainWindow->CreateUISwapChain();

	for (IKRenderWindow* window : m_SecordaryWindows)
	{
		window->CreateUISwapChain();
	}
	return true;
}

bool KRenderCore::InitController()
{
	IKUIOverlay* ui = m_MainWindow->GetUIOverlay();
	m_CameraMoveController.Init(&m_Camera, m_MainWindow, m_Gizmo);
	m_UIController.Init(ui, m_MainWindow);
	m_GizmoContoller.Init(m_Gizmo, m_CameraCube, &m_Camera, m_MainWindow);

	m_KeyCallback = [this](InputKeyboard key, InputAction action)
	{
		ENQUEUE_RENDER_COMMAND(ReloadFromKeyboardInput)([this, key]()
		{
			if (key == INPUT_KEY_ENTER)
			{
				FLUSH_PENDING_RENDER_JOB();
				KRenderGlobal::VirtualGeometryManager.Reload();
			}
			if (key == INPUT_KEY_SPACE)
			{
				FLUSH_PENDING_RENDER_JOB();
				KRenderGlobal::VirtualTextureManager.Reload();
				// KRenderGlobal::GPUScene.Reload();
			}
			if (key == INPUT_KEY_R)
			{
				FLUSH_PENDING_RENDER_JOB();
				KRenderGlobal::PipelineManager.Reload();
				KRenderGlobal::LightManager.Reload();
				KRenderGlobal::CascadedShadowMap.InvalidateStatic();
				KRenderGlobal::TemporalAntiAliasing.Reload();
				KRenderGlobal::HDRPostProcess.OnShadersReloaded();
				KRenderGlobal::Renderer.InvalidateTemporalHistory();
			}
		});
	};

#if defined(_WIN32)
	if (!KRenderGlobal::InEditor) m_MainWindow->RegisterKeyboardCallback(&m_KeyCallback);
#endif
	return true;
}

bool KRenderCore::UnInitUISwapChain()
{
	ASSERT_RESULT(m_MainWindow != nullptr);
	m_MainWindow->DestroyUISwapChain();

	for (IKRenderWindow* window : m_SecordaryWindows)
	{
		window->DestroyUISwapChain();
	}
	return true;
}

bool KRenderCore::UnInitController()
{
	if (!KRenderGlobal::InEditor) m_MainWindow->UnRegisterKeyboardCallback(&m_KeyCallback);
	m_CameraMoveController.UnInit();
	m_UIController.UnInit();
	m_GizmoContoller.UnInit();
	return true;
}

bool KRenderCore::InitGizmo()
{
	m_Gizmo = CreateGizmo();
	m_Gizmo->Init(&m_Camera);
	m_Gizmo->SetManipulateMode(GizmoManipulateMode::GIZMO_MANIPULATE_LOCAL);
	m_Gizmo->SetType(GizmoType::GIZMO_TYPE_MOVE);

	return true;
}

bool KRenderCore::UnInitGizmo()
{
	m_Gizmo->UnInit();
	m_Gizmo = nullptr;
	return true;
}

bool KRenderCore::InitRenderResource()
{
	if (KECS::EntityManager)
	{
		KECS::EntityManager->ViewAllEntity([](IKEntityPtr entity)
		{
			KRenderComponent* component = nullptr;
			if (entity->GetComponent(CT_RENDER, (IKComponentBase**)&component))
			{
				// TODO
			}
		});
	}

	KRenderGlobal::Scene.InitRenderResource(&m_Camera);

	return true;
}

bool KRenderCore::UnInitRenderResource()
{
	KRenderGlobal::Scene.UnInitRenderResource();

	if (KECS::EntityManager)
	{
		KECS::EntityManager->ViewAllEntity([](IKEntityPtr entity)
		{
			KRenderComponent* component = nullptr;
			if (entity->GetComponent(CT_RENDER, (IKComponentBase**)&component))
			{
				component->UnInit();
			}
		});
	}

	return true;
}

bool KRenderCore::Init(IKRenderDevicePtr& device, IKRenderWindowPtr& window, KRenderCoreWindowInit windowInit)
{
	UnInit();

	ENQUEUE_RENDER_COMMAND(KRenderCore_Init)([this, &device, &window, windowInit]()
	{
		if (!m_bInit)
		{
			m_PendingFrameFences.clear();
			m_CompletedRenderFrame = UINT64_MAX;
			KShaderMap::InitializePermuationMap();

			m_Device = device.get();
			m_MainWindow = window.get();
			m_DebugConsole = KNEW KDebugConsole();
			m_DebugConsole->Init();

			m_Camera.SetNear(1.0f);
			m_Camera.SetFar(5000.0f);
			m_Camera.SetCustomLockYAxis(glm::vec3(0, 1, 0));
			m_Camera.SetLockYEnable(true);

			KRenderGlobal::MainWindow = window.get();

			m_DeviceInitCallback = [this]()
			{
				InitGlobalManager();
				InitUISwapChain();
				InitPostProcess();
				InitRenderer();
				InitRenderResource();
				InitGizmo();
				InitController();

				for (KRenderCoreInitCallback* callback : m_InitCallbacks)
				{
					(*callback)();
				}

				DebugCode();
			};

			m_DeviceUnInitCallback = [this]()
			{
				FLUSH_PENDING_RENDER_JOB();
				DrainPendingFrameFences();

				KRenderGlobal::Scene.UnInit();

				UnInitController();
				UnInitGizmo();
				UnInitRenderResource();
				UnInitRenderer();
				UnInitPostProcess();
				UnInitUISwapChain();
				UnInitGlobalManager();
			};

			m_MainWindowRenderCB = [this](IKRenderer* dispatcher, uint32_t chainImageIndex)
			{
				dispatcher->SetSceneCamera(&KRenderGlobal::Scene, &m_Camera);
				dispatcher->SetCameraCubeDisplay(KRenderGlobal::InEditor || !GRenderImGui.IsPanelOpen());
			};

			KECSGlobal::Init();
			KRenderGlobal::Scene.Init("GlobalScene", SCENE_MANGER_TYPE_OCTREE, 100000.0f, glm::vec3(0.0f));
			KRenderGlobal::Renderer.SetCallback(m_MainWindow, &m_MainWindowRenderCB);

			m_Device->RegisterDeviceInitCallback(&m_DeviceInitCallback);
			m_Device->RegisterDeviceUnInitCallback(&m_DeviceUnInitCallback);

			GRenderImGui.Open();

			m_bInit = true;
			m_bTickShouldEnd = false;

			m_LastTickTime = STD_TIME_POINT_UNDEFINED();

			return true;
		}
		return false;
	});

	FLUSH_RENDER_COMMAND();
	windowInit(window);

	return true;
}

bool KRenderCore::UnInit()
{
	ENQUEUE_RENDER_COMMAND(KRenderCore_UnInit)([this]()
	{
		if (m_bInit)
		{
			if (KRenderGlobal::RenderDevice)
			{
				FLUSH_PENDING_RENDER_JOB();
				DrainPendingFrameFences();
			}
			KRenderGlobal::Renderer.RemoveCallback(m_MainWindow);
			KRenderGlobal::Scene.UnInit();

			KECSGlobal::UnInit();

			m_DebugConsole->UnInit();
			SAFE_DELETE(m_DebugConsole);

			m_Device->UnRegisterDeviceInitCallback(&m_DeviceInitCallback);
			m_Device->UnRegisterDeviceUnInitCallback(&m_DeviceUnInitCallback);

			m_MainWindow = nullptr;
			m_Device = nullptr;

			GRenderImGui.Exit();

			for (IKRenderWindow* window : m_SecordaryWindows)
			{
				window->UnInit();
			}
			m_SecordaryWindows.clear();

			m_Device = nullptr;

			GRenderImGui.Exit();

			m_bInit = false;
			m_bTickShouldEnd = true;

			m_InitCallbacks.clear();
			m_UICallbacks.clear();

			KRenderGlobal::MainWindow = nullptr;
		}
		return true;
	});
	FLUSH_RENDER_COMMAND();

	return true;
}

bool KRenderCore::IsInit() const
{
	return m_bInit;
}

bool KRenderCore::StartRenderThread()
{
	if (!m_RenderThread)
	{
		m_RenderThread = KRunableThreadPtr(new KRunableThread(IKRunablePtr(new KRenderThread), "RenderThread"));
		m_RenderThread->StartUp();
	}
	return true;
}

bool KRenderCore::EndRenderThread()
{
	if (m_RenderThread)
	{
		m_RenderThread->ShutDown();
		m_RenderThread = nullptr;
	}
	return true;
}

bool KRenderCore::TickShouldEnd()
{
	return m_bTickShouldEnd;
}

void KRenderCore::Update()
{
	UpdateFrameTime();
	UpdateUIOverlay();
	if (!KRenderGlobal::InEditor)
	{
		UpdateController();
		UpdateGizmo();
	}

	const bool enableMouseControl = KRenderGlobal::InEditor ? m_EditorViewport.focused : !GRenderImGui.WantCaptureMouse();
	const bool enableKeyboardControl = KRenderGlobal::InEditor ? m_EditorViewport.focused : !GRenderImGui.WantCaptureTextInput();
	const bool enableGizmoControl = KRenderGlobal::InEditor ? m_EditorViewport.focused : !GRenderImGui.WantCaptureInput();
	m_CameraMoveController.SetMouseEnable(enableMouseControl);
	m_CameraMoveController.SetKeyboardEnable(enableKeyboardControl);
	m_GizmoContoller.SetEnable(enableGizmoControl);
}

void KRenderCore::PollCompletedFrames()
{
	uint64_t completedFrame = UINT64_MAX;
	while (!m_PendingFrameFences.empty())
	{
		const auto& pending = m_PendingFrameFences.front();
		bool ready = true;
		for (const auto& fence : pending.fences)
		{
			const auto status = fence ? fence->GetStatus() : IKFence::Status::Failed;
			if (status == IKFence::Status::Signaled) continue;
			if (status == IKFence::Status::Failed)
			{
				// Keep the whole submission alive until device idle. Never skip a failed frame.
				KG_LOGE(LM_RENDER, "Render frame %llu completion fence failed", (unsigned long long)pending.frameNum);
				m_bTickShouldEnd = true;
			}
			ready = false;
			break;
		}
		if (!ready) break;

		for (const auto& fence : pending.fences)
		{
			fence->UnInit();
		}
		completedFrame = pending.frameNum;
		m_PendingFrameFences.pop_front();
	}
	if (completedFrame != UINT64_MAX)
	{
		KRenderGlobal::Renderer.OnGpuFrameCompleted(completedFrame);
		m_CompletedRenderFrame = completedFrame;
	}
	else if (m_CompletedRenderFrame != UINT64_MAX)
	{
		// Resize/settings can retire an already finished resource after its notification.
		KRenderGlobal::Renderer.DestroyReadyRetiredResources(m_CompletedRenderFrame.load());
	}
}

void KRenderCore::DrainPendingFrameFences()
{
	PollCompletedFrames();
	for (PendingFrameFence& pending : m_PendingFrameFences)
	{
		for (const IKFencePtr& fence : pending.fences)
		{
			if (fence) fence->UnInit();
		}
	}
	m_PendingFrameFences.clear();
}

void KRenderCore::Render()
{
	auto& commandList = KRenderGlobal::Renderer.GetRHICommandList();
	const auto waitStart = KFrameProfile::Enabled() ? KFrameProfile::Clock::now() : KFrameProfile::Clock::time_point{};
	commandList.Flush(RHICommandFlush::FlushRHIThread);
	if (KFrameProfile::Enabled())
	{
		KFrameProfile::Record(KRenderGlobal::CurrentFrameNum, "CPU", "WaitRHI", 0,
			std::chrono::duration<double, std::milli>(KFrameProfile::Clock::now() - waitStart).count());
	}

	KRenderGlobal::ApplyDescriptorSetFallback();
	if (m_bTickShouldEnd)
	{
		return;
	}

	const auto profileFrame = KRenderGlobal::CurrentFrameNum;
	{
		KFrameProfile::Scope profile("FenceAndDeviceRelease", profileFrame);
		PollCompletedFrames();

		// Bound CPU lead even when acquire never blocks (mailbox or headless).
		constexpr size_t MAX_PENDING_FRAMES = 3;
		if (!m_bTickShouldEnd && m_PendingFrameFences.size() >= MAX_PENDING_FRAMES)
		{
			for (const auto& fence : m_PendingFrameFences.front().fences)
			{
				if (!fence || !fence->Wait())
				{
					KG_LOGE(LM_RENDER, "Failed waiting for the oldest GPU submission");
					m_bTickShouldEnd = true;
					return;
				}
			}
			PollCompletedFrames();
		}
	}
	if (m_bTickShouldEnd) return;

	IKSwapChain* mainSwapChain = m_MainWindow->GetSwapChain();
	IKUIOverlay* uiOverlay = m_MainWindow->GetUIOverlay();

	if (m_MainWindow->IsMinimized())
	{
		// Simulation poses may advance while no scene frame is submitted.
		KRenderGlobal::Renderer.InvalidateTemporalHistory();
		return;
	}

	if (m_bSwapChainResized)
	{
		if (!KRenderGlobal::InEditor)
		{
			KRenderGlobal::Renderer.OnSwapChainRecreate(mainSwapChain->GetWidth(), mainSwapChain->GetHeight());
		}
		if (uiOverlay)
		{
			uiOverlay->Resize(mainSwapChain->GetWidth(), mainSwapChain->GetHeight());
		}
		m_bSwapChainResized = false;
	}

	const uint32_t editorWidth = static_cast<uint32_t>(m_EditorViewport.width);
	const uint32_t editorHeight = static_cast<uint32_t>(m_EditorViewport.height);
	if (KRenderGlobal::InEditor && editorWidth && editorHeight &&
		(editorWidth != m_EditorRenderWidth || editorHeight != m_EditorRenderHeight))
	{
		FLUSH_PENDING_RENDER_JOB();
		if (m_EditorTexture) uiOverlay->UnregisterTexture(m_EditorTexture);
		m_EditorTexture = 0;
		m_EditorFramebuffer.reset();
		KRenderGlobal::Renderer.OnSwapChainRecreate(editorWidth, editorHeight);
		m_EditorRenderWidth = editorWidth;
		m_EditorRenderHeight = editorHeight;
	}

	KFrameProfile::Scope renderProfile("AcquireAndBuild", profileFrame);

	uint32_t chainImageIndex = 0;
	SwapChainAcquireResult acquireResult = mainSwapChain->AcquireNextImage(chainImageIndex);
	if (acquireResult != SCAR_SUCCESS)
	{
		KRenderGlobal::Renderer.InvalidateTemporalHistory();
		if (acquireResult == SCAR_OUT_OF_DATE)
		{
			m_bSwapChainResized = m_Device->RecreateSwapChain(mainSwapChain);
			if (!m_bSwapChainResized && !m_MainWindow->IsMinimized()) m_bTickShouldEnd = true;
		}
		else
		{
			m_bTickShouldEnd = true;
		}
		return;
	}

	const IKFencePtr mainFence = mainSwapChain->TakeCompletionFence();
	if (!mainFence)
	{
		m_bTickShouldEnd = true;
		return;
	}
	m_PendingFrameFences.push_back({ profileFrame, { mainFence } });
	KRenderGlobal::Statistics.BeginDrawFrame(KRenderGlobal::CurrentFrameNum);
	Update();

	{
		KRenderGlobal::Renderer.SetSwapChain(mainSwapChain);
		KRenderGlobal::Renderer.SetUIOverlay(uiOverlay);

		KRenderGlobal::Renderer.Update();
		if (KRenderGlobal::Renderer.Execute(chainImageIndex, mainFence))
		{
			commandList.Present(mainSwapChain, [this](IKSwapChain*, bool needResize, bool submitted)
			{
				if (!submitted)
				{
					m_bTickShouldEnd = true;
					return;
				}
				m_bSwapChainResized = needResize;
			});
		}
		else
		{
			m_bTickShouldEnd = true;
		}
	}

	for (IKRenderWindow* window : m_SecordaryWindows)
	{
		if (m_bTickShouldEnd)
		{
			break;
		}
		IKSwapChain* secondarySwapChain = window->GetSwapChain();
		uint32_t width = 0, height = 0;
		if (!secondarySwapChain || window->IsMinimized() || !window->GetSize(width, height) || !width || !height)
		{
			continue;
		}
		// Views share writable buffers within a logical frame. Only the preceding
		// view must finish before these buffers can be overwritten.
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		const auto& previousView = m_PendingFrameFences.back().fences.back();
		if (m_bTickShouldEnd || !previousView || !previousView->Wait())
		{
			m_bTickShouldEnd = true;
			break;
		}

		IKUIOverlay* secondaryUI = window->GetUIOverlay();
		acquireResult = secondarySwapChain->AcquireNextImage(chainImageIndex);
		if (acquireResult != SCAR_SUCCESS)
		{
			if (acquireResult == SCAR_OUT_OF_DATE)
			{
				if (!m_Device->RecreateSwapChain(secondarySwapChain))
				{
					if (!window->IsMinimized()) m_bTickShouldEnd = true;
				}
				else if (secondaryUI)
				{
					secondaryUI->Resize(secondarySwapChain->GetWidth(), secondarySwapChain->GetHeight());
				}
			}
			else
			{
				m_bTickShouldEnd = true;
				break;
			}
			continue;
		}

		const IKFencePtr secondaryFence = secondarySwapChain->TakeCompletionFence();
		if (!secondaryFence)
		{
			m_bTickShouldEnd = true;
			break;
		}
		m_PendingFrameFences.back().fences.push_back(secondaryFence);
		KRenderGlobal::Renderer.SetSwapChain(secondarySwapChain);
		KRenderGlobal::Renderer.SetUIOverlay(secondaryUI);
		if (secondaryUI)
		{
			secondaryUI->StartNewFrame();
			secondaryUI->EndNewFrame();
		}
		KRenderGlobal::Renderer.Update();
		if (!KRenderGlobal::Renderer.Execute(chainImageIndex, secondaryFence))
		{
			KG_LOGE(LM_RENDER, "Failed to render acquired secondary swapchain image");
			m_bTickShouldEnd = true;
			break;
		}

		bool resized = false;
		commandList.Present(secondarySwapChain, [this, &resized](IKSwapChain*, bool needResize, bool submitted)
		{
			resized = needResize;
			if (!submitted)
			{
				m_bTickShouldEnd = true;
			}
		});
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		if (resized && secondaryUI)
		{
			secondaryUI->Resize(secondarySwapChain->GetWidth(), secondarySwapChain->GetHeight());
		}
	}
	KRenderGlobal::Renderer.SetSwapChain(mainSwapChain);
	KRenderGlobal::Renderer.SetUIOverlay(uiOverlay);
	// Publish in submission order, after both the main and secondary windows.
	commandList.AddLowLevelRenderJob([](IKCommandBufferPtr)
	{
		KRenderGlobal::Statistics.EndDrawFrame();
		// The acquired frame number is consumed even if a later window failed.
		++KRenderGlobal::CurrentFrameNum;
	});
	commandList.Flush(RHICommandFlush::DispatchToRHIThread);
}

bool KRenderCore::Tick()
{
	if (m_bInit && !m_bTickShouldEnd)
	{
		float dt = 0;

		STD_TIME_POINT_TYPE currentTickTime = STD_TIME_POINT_NOW();
		if (m_LastTickTime != STD_TIME_POINT_UNDEFINED())
		{
			dt = STD_TIME_POINT_SPAN(float, currentTickTime - m_LastTickTime);
		}
		m_LastTickTime = currentTickTime;

		if (m_MainWindow->Tick())
		{
			if (KRenderGlobal::InEditor)
			{
				UpdateController();
				UpdateGizmo();
			}
			if (KECS::EntityManager)
			{
				KECS::EntityManager->ViewAllEntity([dt](IKEntityPtr entity) { entity->Tick(dt); });
			}

			for (IKRenderWindow* window : m_SecordaryWindows)
			{
				window->Tick();
			}

			ENQUEUE_RENDER_COMMAND(KRenderCore_Render)([this, dt]()
			{
				KRenderGlobal::DepthOfField.SetFrameDeltaTime(dt);
				KRenderGlobal::TemporalAntiAliasing.SetFrameDeltaTime(dt);
				KRenderGlobal::HDRPostProcess.SetFrameDeltaTime(dt);
				KRenderGlobal::MaterialManager.Tick();
				Render();
			});
			m_FrameSync.Sync();

			return true;
		}
		else
		{
			m_bTickShouldEnd = true;
			return false;
		}
	}
	return false;
}

bool KRenderCore::Wait()
{
	if (m_bInit)
	{
		bool completed = false;
		ENQUEUE_RENDER_COMMAND(KRenderCore_Wait)([this, &completed]()
		{
			KRenderGlobal::Renderer.GetRHICommandList().Flush(RHICommandFlush::FlushRHIThread);
			if (m_Device && m_Device->Wait())
			{
				PollCompletedFrames();
				completed = m_PendingFrameFences.empty();
			}
		});
		FLUSH_RENDER_COMMAND();
		return completed;
	}
	return false;
}

void KRenderCore::CollectUnusedResources()
{
	ENQUEUE_RENDER_COMMAND(KRenderCore_CollectUnusedResources)([this]()
	{
		FLUSH_PENDING_RENDER_JOB();
		PollCompletedFrames();
		KRenderGlobal::ScreenSpaceReflection.ReleaseUnusedSceneResources();
		KRenderGlobal::GPUScene.ReleaseEmptyResources();
		KRenderGlobal::RayTraceManager.ReleaseEmptyResources();
		KRenderGlobal::Renderer.RemoveUnreferenced();
		KRenderGlobal::LightManager.ReleaseUnusedAtlas();
		if (m_Device)
		{
			m_Device->ReleaseUnusedMemory();
		}
	});
	FLUSH_RENDER_COMMAND();
}

void KRenderCore::OnSceneLoaded()
{
	ENQUEUE_RENDER_COMMAND(KRenderCore_OnSceneLoaded)([]()
	{
		KRenderGlobal::GlobalSDFClipmap.AdaptBaseVoxelSizeToScene();
		if (KRenderGlobal::ClipmapVoxilzer.IsInit())
		{
			KRenderGlobal::ClipmapVoxilzer.MarkDirty();
		}
		if (KRenderGlobal::Voxilzer.IsInit())
		{
			KRenderGlobal::Voxilzer.MarkDirty();
		}
		KRenderGlobal::SDFGI.RequestFullRadianceClear();
		KRenderGlobal::SDFGI.InvalidateTemporalHistory();
	});
	FLUSH_RENDER_COMMAND();
}

bool KRenderCore::RegisterSecordaryWindow(IKRenderWindowPtr& window)
{
	if (!IsInRenderThread())
	{
		bool result = false;
		ENQUEUE_RENDER_COMMAND(RegisterSecondaryWindow)([this, &window, &result]()
		{
			result = RegisterSecordaryWindow(window);
		});
		FLUSH_RENDER_COMMAND();
		return result;
	}
	if (m_bInit && window)
	{
		if (std::find(m_SecordaryWindows.begin(), m_SecordaryWindows.end(), window.get()) == m_SecordaryWindows.end())
		{
			if (!window->CreateUISwapChain()) return false;
			m_SecordaryWindows.push_back(window.get());
			return true;
		}
	}
	return false;
}

bool KRenderCore::UnRegisterSecordaryWindow(IKRenderWindowPtr& window)
{
	bool result = false;
	auto unregister = [this, &window, &result]()
	{
		if (m_bInit && window)
		{
			auto it = std::find(m_SecordaryWindows.begin(), m_SecordaryWindows.end(), window.get());
			if (it != m_SecordaryWindows.end())
			{
				FLUSH_PENDING_RENDER_JOB();
				KRenderGlobal::Renderer.RemoveCallback(window.get());
				m_SecordaryWindows.erase(it);
				window->DestroyUISwapChain();
				result = true;
			}
		}
	};
	ENQUEUE_RENDER_COMMAND(UnregisterSecondaryWindow)(unregister);
	FLUSH_RENDER_COMMAND();
	if (result)
	{
		SAFE_UNINIT(window);
	}
	return result;
}

bool KRenderCore::RegisterInitCallback(KRenderCoreInitCallback* callback)
{
	if (!m_bInit)
	{
		if (callback)
		{
			m_InitCallbacks.insert(callback);
			return true;
		}
	}
	return false;
}

bool KRenderCore::UnRegisterInitCallback(KRenderCoreInitCallback* callback)
{
	if (callback)
	{
		auto it = m_InitCallbacks.find(callback);
		if (it != m_InitCallbacks.end())
		{
			m_InitCallbacks.erase(it);
			return true;
		}
	}
	return false;
}

bool KRenderCore::UnRegistertAllInitCallback()
{
	m_InitCallbacks.clear();
	return true;
}

bool KRenderCore::RegisterUIRenderCallback(KRenderCoreUIRenderCallback* callback)
{
	if (callback)
	{
		m_UICallbacks.insert(callback);
		return true;
	}
	return false;
}

bool KRenderCore::UnRegisterUIRenderCallback(KRenderCoreUIRenderCallback* callback)
{
	if (callback)
	{
		auto it = m_UICallbacks.find(callback);
		if (it != m_UICallbacks.end())
		{
			m_UICallbacks.erase(it);
			return true;
		}
	}
	return false;
}

bool KRenderCore::UnRegistertAllUIRenderCallback()
{
	m_UICallbacks.clear();
	return true;
}

IKRenderScene* KRenderCore::GetRenderScene()
{
	return &KRenderGlobal::Scene;
}

void KRenderCore::SetEditorViewport(const KEditorViewport& viewport)
{
	m_EditorViewport = viewport;
	if (m_MainWindow) m_MainWindow->SetEditorViewport(viewport);
}

uint64_t KRenderCore::GetEditorViewportTexture()
{
	IKFrameBufferPtr framebuffer = KRenderGlobal::PostProcessManager.GetFinalFrameBuffer();
	if (framebuffer != m_EditorFramebuffer)
	{
		IKUIOverlay* ui = m_MainWindow->GetUIOverlay();
		if (m_EditorTexture) ui->UnregisterTexture(m_EditorTexture);
		m_EditorFramebuffer = framebuffer;
		m_EditorTexture = framebuffer ? ui->RegisterTexture(framebuffer) : 0;
	}
	return m_EditorTexture;
}

IKRenderer* KRenderCore::GetRenderer()
{
	return &KRenderGlobal::Renderer;
}

bool KRenderCore::UpdateFrameTime()
{
	KRenderGlobal::Statistics.Update();

	const KRenderFrameStatistics frame = KRenderGlobal::Statistics.GetFrameStatistics();

	auto UpdateWindowFPS = [this, frame]()
	{
		char szBuffer[1024] = {};
		sprintf(szBuffer, "[FPS] %f [FrameTime] %f", frame.fps, frame.frametime);
		m_MainWindow->SetWindowTitle(szBuffer);
	};

	if (IsInGameThread())
	{
		UpdateWindowFPS();
	}
	else if (IsInRenderThread())
	{
		GetTaskGraphManager()->CreateAndDispatch(MakeLambdaTaskWork(std::move(UpdateWindowFPS)), NamedThread::GAME_THREAD, {});
	}

	return true;
}

bool KRenderCore::UpdateUIOverlay()
{
	IKUIOverlay* ui = m_MainWindow->GetUIOverlay();
	ui->StartNewFrame();
	GRenderImGui.Run();
	for (KRenderCoreUIRenderCallback* callback : m_UICallbacks)
	{
		(*callback)();
	}
	ui->EndNewFrame();
	return true;
}

bool KRenderCore::UpdateController()
{
	static KTimer m_MoveTimer;

	const float dt = m_MoveTimer.GetSeconds();
	m_MoveTimer.Reset();

	m_CameraMoveController.Update(dt);
	m_GizmoContoller.Update(dt);

	return true;
}

bool KRenderCore::UpdateGizmo()
{
	m_Gizmo->Update();
	return true;
}

#include "ShaderMap/KShaderMap.h"
#include "KBase/Interface/IKSourceFile.h"

void KRenderCore::DebugCode()
{
	KShaderMap shaderMap;

	KShaderMapInitContext initContext;
	initContext.vsFile = "shading/basepass.vert";
	initContext.fsFile = "shading/basepass.frag";

	IKSourceFilePtr materialSourceFile = GetSourceFile();
	materialSourceFile->SetIOHooker(KRenderGlobal::ShaderManager.GetSourceFileIOHooker());
	materialSourceFile->AddIncludeSource(KRenderGlobal::ShaderManager.GetBindingGenerateCode());
	materialSourceFile->Open("material/diffuse.glsl");

	initContext.includeSources = { {"material_generate_code.h", materialSourceFile->GetFinalSource()} };

	VertexFormat formats[] = { VF_POINT_NORMAL_UV };

	shaderMap.Init(initContext, KRenderGlobal::EnableAsyncShaderCompile);
	shaderMap.GetVSShader(formats, ARRAY_SIZE(formats));
	shaderMap.GetFSShader(formats, ARRAY_SIZE(formats), nullptr);

	shaderMap.UnInit();

	//KVirtualTextureResourceRef virtualTexture;
	//KRenderGlobal::VirtualTextureManager.Acqiure("Textures/StreamingAssets/", 64, virtualTexture);
}
