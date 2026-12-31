#include "KRenderer.h"
#include "Internal/KFrameProfile.h"
#include "KRenderUtil.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/KRenderThread.h"
#include "Internal/ECS/Component/KRenderComponent.h"
#include "Internal/Gizmo/KCameraCube.h"
#include "Internal/KConstantGlobal.h"
#include "KBase/Publish/KHash.h"
#include "KBase/Publish/KNumerical.h"
#include "KBase/Interface/IKLog.h"
#include <chrono>

static KSemaphoreWaitInfo ImageAvailableWait(IKSwapChain* swapChain)
{
	// Headless rendering shares both the color and depth attachments.
	const PipelineStages stages = swapChain->GetWindow()->GetType() == RENDER_WINDOW_HEADLESS
		? PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS | PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT
		: PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT;
	return { swapChain->GetImageAvailableSemaphore(), stages };
}

KMainPass::KMainPass(KRenderer& master)
	: m_Master(master),
	KFrameGraphPass("MainPass")
{
}

KMainPass::~KMainPass()
{
}

bool KMainPass::Init()
{
	KRenderGlobal::FrameGraph.RegisterPass(this);
	return true;
}

bool KMainPass::UnInit()
{
	KRenderGlobal::FrameGraph.UnRegisterPass(this);
	return true;
}

bool KMainPass::Setup(KFrameGraphBuilder& builder)
{
	KCascadedShadowMapCasterPassPtr casterPass = KRenderGlobal::CascadedShadowMap.GetCasterPass();
	for (const KFrameGraphID& id : casterPass->GetAllTargetID())
	{
		builder.Read(id);
	}

	KCascadedShadowMapReceiverPassPtr receiverPass = KRenderGlobal::CascadedShadowMap.GetReceiverPass();
	builder.Read(receiverPass->GetStaticTargetID());
	builder.Read(receiverPass->GetDynamicTargetID());

	return true;
}

bool KMainPass::Execute(KFrameGraphExecutor& executor)
{
	KRHICommandList& commandList = executor.GetCommandList();
	uint32_t chainIndex = executor.GetChainIndex();
	return true;
}

static int GetActiveDepthPeelingMethod()
{
	return KRenderGlobal::EnablePeeling ? KRenderGlobal::DepthPeelingMethod : -1;
}

KRenderer::KRenderer()
	: m_SwapChain(nullptr),
	m_UIOverlay(nullptr),
	m_Scene(nullptr),
	m_Camera(nullptr),
	m_CameraCube(nullptr),
	m_PrevMultithreadCount(std::thread::hardware_concurrency()),
	m_MultithreadCount(std::thread::hardware_concurrency()),
	m_PrevEnableAsyncCompute(false),
	m_PrevPeelingMethod(-1),
	m_PrevGIMethod(static_cast<int>(KRenderGlobal::SDF_GI)),
	m_DisplayCameraCube(true),
	m_CameraOutdate(true)
{
}

KRenderer::~KRenderer()
{
	ASSERT_RESULT(m_SwapChain == nullptr);
	ASSERT_RESULT(m_UIOverlay == nullptr);
	ASSERT_RESULT(m_CameraCube == nullptr);
}

void KRenderer::GPUQueueMiscs::Init(QueueCategory inCategory, uint32_t inQueueIndex, uint32_t threadNum, const char* name)
{
	UnInit();

	category = inCategory;
	queueIndex = inQueueIndex;

	KRenderGlobal::RenderDevice->CreateCommandPool(pool);
	pool->Init(category, queueIndex, CBR_RESET_POOL);
	pool->SetDebugName((name + std::string("CommandPool")).c_str());

	KRenderGlobal::RenderDevice->CreateQueue(queue);
	queue->Init(category, queueIndex);

	KRenderGlobal::RenderDevice->CreateSemaphore(finish);
	finish->Init();
	finish->SetDebugName((name + std::string("Finish")).c_str());

	SetThreadNum(threadNum);
}

void KRenderer::GPUQueueMiscs::UnInit()
{
	SAFE_UNINIT(finish);
	SAFE_UNINIT(queue);
	SAFE_UNINIT(pool);
	SAFE_UNINIT_CONTAINER(threadPools);
	threadPools.clear();
}

void KRenderer::GPUQueueMiscs::SetThreadNum(uint32_t threadNum)
{
	size_t prevSize = threadPools.size();
	size_t currSize = threadNum;

	if (prevSize < currSize)
	{
		threadPools.resize(threadNum);
		for (size_t i = prevSize; i < currSize; ++i)
		{
			KRenderGlobal::RenderDevice->CreateCommandPool(threadPools[i]);
			threadPools[i]->Init(category, queueIndex, CBR_RESET_POOL);
		}
	}
	else if (prevSize > currSize)
	{
		for (size_t i = currSize; i < prevSize; ++i)
		{
			threadPools[i]->UnInit();
			threadPools[i] = nullptr;
		}
		threadPools.resize(threadNum);
	}
}

void KRenderer::SyncActiveGIMethod()
{
	FLUSH_PENDING_RENDER_JOB();

	const KCamera* giCamera = m_MainCamera ? m_MainCamera : m_Camera;
	const uint32_t width = std::max(1u, KRenderGlobal::GBuffer.GetWidth());
	const uint32_t height = std::max(1u, KRenderGlobal::GBuffer.GetHeight());

	if (KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI)
	{
		if (!KRenderGlobal::Voxilzer.IsInit() && giCamera)
		{
			KRenderGlobal::Voxilzer.Init(&KRenderGlobal::Scene, giCamera, 128, width, height);
		}
		if (KRenderGlobal::Voxilzer.IsInit())
		{
			KRenderGlobal::Voxilzer.GetEnable() = true;
			KRenderGlobal::Voxilzer.MarkDirty();
		}
	}
	else if (KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI)
	{
		if (!KRenderGlobal::ClipmapVoxilzer.IsInit() && giCamera)
		{
			KRenderGlobal::ClipmapVoxilzer.Init(&KRenderGlobal::Scene, giCamera, 64, 7, 32, width, height, 1.0f);
		}
		if (KRenderGlobal::ClipmapVoxilzer.IsInit())
		{
			KRenderGlobal::ClipmapVoxilzer.GetEnable() = true;
			KRenderGlobal::ClipmapVoxilzer.MarkDirty();
		}
	}
	else if (KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI)
	{
		KRenderGlobal::GlobalSDFClipmap.GetEnable() = true;
		KRenderGlobal::SDFGI.GetEnable() = true;
		KRenderGlobal::SDFGI.RequestFullRadianceClear();
	}

	m_PrevGIMethod = static_cast<int>(KRenderGlobal::GIMethod);
}

void KRenderer::RemoveUnreferenced()
{
	KRenderGlobal::VirtualGeometryManager.RemoveUnreferenced();
	KRenderGlobal::MeshManager.RemoveUnreferenced();
	KRenderGlobal::MaterialManager.RemoveUnreferenced();
	KRenderGlobal::TextureManager.RemoveUnreferenced();
}

bool KRenderer::Render(uint32_t chainImageIndex, const IKFencePtr& presentFence)
{
	static const auto giStage = KRenderGlobal::Statistics.RegisterDrawStatsStage("GI");
	static const auto hiZStage = KRenderGlobal::Statistics.RegisterDrawStatsStage("Hi-Z");
	static const auto postProcessStage = KRenderGlobal::Statistics.RegisterDrawStatsStage("PostProcess");

	KFrameProfile::Scope viewProfile("ViewAndCull", KRenderGlobal::CurrentFrameNum);
	UpdateCamera();
	const bool cameraOutdate = m_ViewFrame.resetHistory;
	const uint64_t materialRevision = KRenderGlobal::GetMaterialRevision();

	IKRenderWindow* window = m_SwapChain->GetWindow();
	const bool mainView = window == KRenderGlobal::MainWindow;

	if (m_PrevEnableAsyncCompute != KRenderGlobal::EnableAsyncCompute)
	{
		FLUSH_PENDING_RENDER_JOB();
		SwitchAsyncCompute(KRenderGlobal::EnableAsyncCompute);
	}

	if (m_PrevMultithreadCount != m_MultithreadCount)
	{
		FLUSH_PENDING_RENDER_JOB();
		ResetThreadNum(m_MultithreadCount);
	}

	if (mainView && m_PrevGIMethod != static_cast<int>(KRenderGlobal::GIMethod))
	{
		SyncActiveGIMethod();
	}

	if (mainView && KRenderGlobal::GlobalSDFClipmap.HasPendingConfig())
	{
		FLUSH_PENDING_RENDER_JOB();
		if (KRenderGlobal::RenderDevice)
		{
			KRenderGlobal::RenderDevice->Wait();
		}
		bool rebuiltResources = false;
		if (KRenderGlobal::GlobalSDFClipmap.ApplyPendingConfig(rebuiltResources) && rebuiltResources)
		{
			KRenderGlobal::SDFGI.ReconfigureFromClipmap();
		}
	}

	m_RHICommandList.SetImmediate(KRenderGlobal::EnableRHIImmediate);
	m_RHICommandList.TickRenderDevice();

	RemoveUnreferenced();

	std::vector<IKEntity*> cullRes;
	m_Scene->GetVisibleEntities(m_CullCamera, cullRes);

	auto& view = m_LODViews[window];
	if (view.scene != m_Scene || view.camera != m_Camera)
	{
		view = { m_Scene, m_Camera, {} };
	}
	view.selection.Update(cullRes, *m_Camera, KRenderGlobal::StaticMeshLODOverride);

	m_RHICommandList.SetCommandBuffer(m_PreGraphics.pool->Request(CBL_PRIMARY));
	bool gpuScene = false;

	viewProfile.Finish();
	m_RHICommandList.BeginRecord();
	{
		{
			KFrameProfile::Scope profile("Scene", KRenderGlobal::CurrentFrameNum);
			if (mainView)
			{
				KRenderGlobal::SkyAtmosphere.UpdateSunBeforeLightManager();
			}
			KRenderGlobal::LightManager.Update(m_RHICommandList, m_Camera);
			UpdateGlobal();
			if (mainView)
			{
				KRenderGlobal::VolumetricCloud.EnsureNoiseGenerated(m_RHICommandList);
				KRenderGlobal::SkyBox.Update(m_RHICommandList, m_Camera);
			}
			KRenderGlobal::VirtualTextureManager.Update(m_RHICommandList, cullRes, view.selection);
			gpuScene = KRenderGlobal::GPUScene.Execute(m_RHICommandList, m_Scene, m_CullCamera, view.selection, mainView);
			if (mainView)
			{
				m_MainUsesGPUScene = gpuScene;
			}
		}

		{
			KFrameProfile::Scope profile("Shadows", KRenderGlobal::CurrentFrameNum);
			KRenderGlobal::CascadedShadowMap.UpdateShadowMap(m_RHICommandList, view.selection);

			m_RHICommandList.SetThreadCommandPools(m_PreGraphics.threadPools);
			m_RHICommandList.SetMultiThreadPool(&m_RenderJobExecuteThreadPool);

			KRenderGlobal::CascadedShadowMap.UpdateCasters(m_RHICommandList, view.selection, gpuScene);
			KRenderGlobal::LightManager.UpdateLocalShadows(m_RHICommandList, m_Scene);
		}

		KFrameProfile::Scope baseProfile("BuildBase", KRenderGlobal::CurrentFrameNum);
		KRenderGlobal::RayTraceManager.Execute(m_RHICommandList);

		if (KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI && KRenderGlobal::Voxilzer.IsInit())
		{
			KScopedDrawStatsStage statsStage(m_RHICommandList, giStage);
			KRenderGlobal::Voxilzer.UpdateVoxel(m_RHICommandList);
		}
		if (KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI && KRenderGlobal::ClipmapVoxilzer.IsInit())
		{
			KScopedDrawStatsStage statsStage(m_RHICommandList, giStage);
			KRenderGlobal::ClipmapVoxilzer.UpdateVoxel(m_RHICommandList);
		}
		if (mainView)
		{
			KRenderGlobal::GlobalSDFClipmap.Update(m_RHICommandList, m_Camera);
		}

		{
			KScopedDrawStatsStage statsStage(m_RHICommandList, hiZStage);
			KRenderGlobal::HiZOcclusion.Execute(m_RHICommandList, cullRes);
		}

		m_RHICommandList.SetThreadCommandPools(m_PreGraphics.threadPools);
		m_RHICommandList.SetMultiThreadPool(&m_RenderJobExecuteThreadPool);

		KRenderGlobal::VirtualTextureManager.InitFeedbackTarget(m_RHICommandList);
		KRenderGlobal::VirtualGeometryManager.ExecuteMain(m_RHICommandList);
		KRenderGlobal::DeferredRenderer.PrePass(m_RHICommandList, cullRes);
		KRenderGlobal::DeferredRenderer.MainBasePass(m_RHICommandList, cullRes, view.selection, gpuScene);

		if (KRenderGlobal::VirtualGeometryManager.HasPostOcclusionWork())
		{
			KRenderGlobal::GBuffer.TransitionDepthStencil(m_RHICommandList, m_PreGraphics.queue, m_PreGraphics.queue, PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
			{
				KScopedDrawStatsStage statsStage(m_RHICommandList, hiZStage);
				KRenderGlobal::HiZBuffer.Construct(m_RHICommandList);
			}
			KRenderGlobal::VirtualGeometryManager.ExecutePost(m_RHICommandList);
			KRenderGlobal::GBuffer.TransitionDepthStencil(m_RHICommandList, m_PreGraphics.queue, m_PreGraphics.queue, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS, IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT);
		}
		m_RHICommandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_HOST);
		KRenderGlobal::DeferredRenderer.PostBasePass(m_RHICommandList);

		KRenderGlobal::GBuffer.TransitionGBuffer(m_RHICommandList, m_PreGraphics.queue, m_PreGraphics.queue, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
		KRenderGlobal::GBuffer.TransitionDepthStencil(m_RHICommandList, m_PreGraphics.queue, m_PreGraphics.queue, PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);

		// 清空AO结果
		KRenderGlobal::DeferredRenderer.EmptyAO(m_RHICommandList);
	}
	m_RHICommandList.EndRecord();
	m_RHICommandList.QueueSubmit(m_PreGraphics.queue, {}, { m_PreGraphics.finish }, nullptr);
	m_RHICommandList.Flush(RHICommandFlush::DispatchToRHIThread);

	m_RHICommandList.SetCommandBuffer(m_Compute.pool->Request(CBL_PRIMARY));

	m_RHICommandList.BeginRecord();
	{
		KFrameProfile::Scope profile("BuildAO", KRenderGlobal::CurrentFrameNum);
		KRenderGlobal::RTAO.Execute(m_RHICommandList);
	}

	m_RHICommandList.EndRecord();
	m_RHICommandList.QueueSubmit(m_Compute.queue, { { m_PreGraphics.finish, PIPELINE_STAGE_COMPUTE_SHADER } }, { m_Compute.finish }, nullptr);
	m_RHICommandList.Flush(RHICommandFlush::DispatchToRHIThread);

	bool hasTransparent = false;
	for (IKEntity* entity : cullRes)
	{
		KRenderComponent* renderComp = nullptr;
		if (entity && entity->GetComponent(CT_RENDER, &renderComp) && renderComp->HasTransparentSubMesh())
		{
			hasTransparent = true;
			break;
		}
	}

	m_RHICommandList.SetCommandBuffer(m_ParallelGraphics.pool->Request(CBL_PRIMARY));
	m_RHICommandList.BeginRecord();
	{
		KFrameProfile::Scope profile("BuildParallel", KRenderGlobal::CurrentFrameNum);
		// Build current-frame HiZ Min/Max pyramid up front so GlobalSDF GBufferFlood Validate/Inject
		// and SSR can all consume exact 32-bit hardware depth without redundant copies.
		{
			KScopedDrawStatsStage hiZStats(m_RHICommandList, hiZStage);
			KRenderGlobal::HiZBuffer.Construct(m_RHICommandList);
		}
		if (mainView)
		{
			KRenderGlobal::GlobalSDFClipmap.UpdatePostGBuffer(m_RHICommandList, m_Camera);
			KRenderGlobal::VolumetricCloud.UpdateCloudShadowMap(m_RHICommandList, m_Camera);
		}
		// Update CSM shadow mask before GI so SDFGI Screen Radiance Injection reads both CSM & cloud shadows.
		KRenderGlobal::CascadedShadowMap.UpdateMask(m_RHICommandList);

		const bool tiledOpaqueActive = KRenderGlobal::DeferredRenderer.WillUseTiledDeferred(mainView);
		const bool sdfgiActive = (KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI) &&
			mainView && KRenderGlobal::SDFGI.IsActive();
		const bool needTranslucentClusters = hasTransparent || KRenderGlobal::DeferredRenderer.HasForwardTransparentCallbacks();
		if (!tiledOpaqueActive || needTranslucentClusters || sdfgiActive)
		{
			KRenderGlobal::LightManager.ExecuteClusterCull(m_RHICommandList, m_Camera);
		}
		if (KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI)
		{
			if (mainView && KRenderGlobal::SDFGI.IsActive())
			{
				KScopedDrawStatsStage statsStage(m_RHICommandList, giStage);
				KRenderGlobal::SDFGI.Execute(m_RHICommandList, m_Camera, materialRevision);
			}
		}
		else if (KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI && KRenderGlobal::Voxilzer.IsInit())
		{
			KScopedDrawStatsStage statsStage(m_RHICommandList, giStage);
			KRenderGlobal::Voxilzer.UpdateFrame(m_RHICommandList);
		}
		else if (KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI && KRenderGlobal::ClipmapVoxilzer.IsInit())
		{
			KScopedDrawStatsStage statsStage(m_RHICommandList, giStage);
			KRenderGlobal::ClipmapVoxilzer.UpdateFrame(m_RHICommandList);
		}
		if (mainView)
		{
			KRenderGlobal::GlobalSDFClipmap.UpdateDebug(m_RHICommandList);
			KRenderGlobal::WorldDiffuseGICache.Update(m_RHICommandList, m_Scene, *m_Camera,
				KRenderGlobal::ScreenSpaceReflection.UsesPrimaryGI(), materialRevision);
		}
		{
			KScopedDrawStatsStage statsStage(m_RHICommandList, postProcessStage);
			if (mainView)
			{
				KRenderGlobal::VolumetricCloud.Execute(m_RHICommandList, m_Camera);
			}
			KRenderGlobal::VolumetricFog.Execute(m_RHICommandList);
			KRenderGlobal::ScreenSpaceReflection.Execute(m_RHICommandList, mainView, cameraOutdate);
		}
	}
	m_RHICommandList.EndRecord();
	// This branch follows PreGraphics on the same queue and does not wait for AO.
	m_RHICommandList.QueueSubmit(m_ParallelGraphics.queue, {}, {}, nullptr);
	m_RHICommandList.Flush(RHICommandFlush::DispatchToRHIThread);

	m_RHICommandList.SetCommandBuffer(m_PostGraphics.pool->Request(CBL_PRIMARY));

	m_RHICommandList.BeginRecord();
	{
		KFrameProfile::Scope profile("BuildPost", KRenderGlobal::CurrentFrameNum);
		m_RHICommandList.Transition(KRenderGlobal::GBuffer.GetAOTarget()->GetFrameBuffer(), PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_SHADER_READ_ONLY);

		KRenderGlobal::DeferredRenderer.DeferredLighting(m_RHICommandList, mainView);
		if (mainView)
		{
			KRenderGlobal::SkyAtmosphere.ApplyAerialPerspective(m_RHICommandList, m_Camera);
			KRenderGlobal::ScreenSpaceReflection.RecordSurfaceColorHistory(m_Scene, *m_Camera);
		}

		// 转换 GBufferRT 到 Attachment
		KRenderGlobal::GBuffer.TransitionGBuffer(m_RHICommandList, m_PostGraphics.queue, m_PostGraphics.queue, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_COLOR_ATTACHMENT);
		KRenderGlobal::GBuffer.TransitionDepthStencil(m_RHICommandList, m_PostGraphics.queue, m_PostGraphics.queue, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS, IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT);

		m_RHICommandList.SetThreadCommandPools(m_PostGraphics.threadPools);
		m_RHICommandList.SetMultiThreadPool(&m_RenderJobExecuteThreadPool);

		KFrameProfile::Scope forwardProfile("BuildForward", KRenderGlobal::CurrentFrameNum);
		KRenderGlobal::DeferredRenderer.SkyPass(m_RHICommandList, mainView);
		KRenderGlobal::DeferredRenderer.ForwardOpaque(m_RHICommandList, cullRes);
		// Sorted alpha blends into SceneColor directly. Only normal depth
		// peeling samples a copy. Preserve the snapshot for custom callbacks.
		const bool needsPeelingCopy = hasTransparent && GetActiveDepthPeelingMethod() == KRenderGlobal::NORMAL_DEPTH_PEELING;
		if (needsPeelingCopy || KRenderGlobal::DeferredRenderer.HasForwardTransparentCallbacks())
		{
			KRenderGlobal::DeferredRenderer.CopyOpaqueColor(m_RHICommandList);
		}
		KRenderGlobal::DeferredRenderer.ForwardTransprant(m_RHICommandList, cullRes, hasTransparent);
		forwardProfile.Finish();

		//
		bool hdrExecuted = false;
		{
			KScopedDrawStatsStage statsStage(m_RHICommandList, postProcessStage);
			KDepthOfField::Input color{}, depth{};
			if (m_ViewFrame.taaActive)
			{
				auto& taa = KRenderGlobal::TemporalAntiAliasing;
				taa.Execute(m_RHICommandList, m_ViewFrame);
				const auto readStages = PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER;
				color = { taa.GetFinal(), IMAGE_LAYOUT_SHADER_READ_ONLY, readStages };
				depth = { taa.GetDepth(), IMAGE_LAYOUT_SHADER_READ_ONLY, readStages };
			}
			KRenderGlobal::DepthOfField.Execute(m_RHICommandList, color, depth);
			const bool hdrDebugBypass =
				(KRenderGlobal::DeferredRenderer.GetDebugOption() != DRD_NONE) ||
				(KRenderGlobal::DepthOfField.GetDebugView() != KDepthOfField::DV_FINAL);
			hdrExecuted = KRenderGlobal::HDRPostProcess.Execute(m_RHICommandList,
				KRenderGlobal::DepthOfField.GetFinal(),
				m_ViewFrame,
				mainView,
				hdrDebugBypass);
		}
		KRenderGlobal::DeferredRenderer.PostProcessResult(m_RHICommandList,
			hdrExecuted ? KRenderGlobal::HDRPostProcess.GetFinal() : KRenderGlobal::DepthOfField.GetFinal());

		// The built-in depth-tested callback only draws voxel debug views.
		const bool drawVoxels = (KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI &&
			KRenderGlobal::Voxilzer.IsInit() && KRenderGlobal::Voxilzer.IsVoxelDrawEnable()) ||
			(KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI &&
			KRenderGlobal::ClipmapVoxilzer.IsInit() && KRenderGlobal::ClipmapVoxilzer.IsVoxelDrawEnable());
		if (drawVoxels)
			KRenderGlobal::DeferredRenderer.AddCallFunc(DRS_STATE_DEBUG_OBJECT, &m_DebugCallFunc);
		else
			KRenderGlobal::DeferredRenderer.RemoveCallFunc(DRS_STATE_DEBUG_OBJECT, &m_DebugCallFunc);
		KRenderGlobal::DeferredRenderer.DebugObject(m_RHICommandList, cullRes, m_ViewFrame.taaActive);
		// Foreground clears and writes depth as an attachment. Keep depth and
		// stencil in the same layout and order its writes after DebugObject.
		m_RHICommandList.Transition((m_ViewFrame.taaActive ? KRenderGlobal::TemporalAntiAliasing.GetOverlayDepth() :
			KRenderGlobal::GBuffer.GetDepthStencilTarget())->GetFrameBuffer(),
			PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS,
			PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS,
			IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT, IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT);
		KRenderGlobal::DeferredRenderer.Foreground(m_RHICommandList, m_ViewFrame.taaActive);

		// 绘制Final

		KRenderGlobal::PostProcessManager.Execute(chainImageIndex, m_SwapChain, m_UIOverlay, m_RHICommandList);
	}
	m_RHICommandList.EndRecord();

	m_RHICommandList.QueueSubmit(m_PostGraphics.queue, { { m_Compute.finish, PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER }, ImageAvailableWait(m_SwapChain) }, { m_SwapChain->GetRenderFinishSemaphore() }, presentFence);
	KRenderGlobal::Renderer.GetRHICommandList().Flush(RHICommandFlush::DispatchToRHIThread);
	m_TemporalViews[window].Commit(m_ViewFrame, m_Camera, m_Scene,
		KRenderGlobal::TemporalAntiAliasing.GetGeneration() + (m_Scene->GetTemporalHistoryRevision() << 32));
	if (mainView && m_ViewFrame.taaActive)
		KRenderGlobal::TemporalAntiAliasing.CommitSubmittedFrame();

	return true;
}

bool KRenderer::Init(const KRendererInitContext& initContext)
{
	m_RHIThread = KRunableThreadPtr(new KRunableThread(IKRunablePtr(new KRHIThread), "RHIThread"));
	m_RHIThread->StartUp();

	m_RHICommandList.SetImmediate(KRenderGlobal::EnableRHIImmediate);

	const KCamera* camera = initContext.camera;
	IKCameraCubePtr cameraCube = initContext.cameraCube;
	uint32_t width = initContext.width;
	uint32_t height = initContext.height;
	bool enableAsyncCompute = initContext.enableAsyncCompute;

	IKRenderDevice* device = KRenderGlobal::RenderDevice;

	KRenderGlobal::FrameGraph.Init(device);
	KRenderGlobal::GBuffer.Init(width, height);
	m_PrevPeelingMethod = GetActiveDepthPeelingMethod();
	const bool normalPeeling = m_PrevPeelingMethod == KRenderGlobal::NORMAL_DEPTH_PEELING;
	const bool aBufferPeeling = m_PrevPeelingMethod == KRenderGlobal::ABUFFER_DEPTH_PEELING;
	KRenderGlobal::DepthPeeling.Init(normalPeeling ? width : 1, normalPeeling ? height : 1, 4);
	KRenderGlobal::ABufferDepthPeeling.Init(aBufferPeeling ? width : 1, aBufferPeeling ? height : 1, 4);
	KRenderGlobal::HiZBuffer.Init(width, height);
	KRenderGlobal::HiZOcclusion.Init();
	KRenderGlobal::RayTraceManager.Init();

	// Pass nullptr to CubeMap.Init so SkyBox.Init decodes uffizi_cube.ktx once and triggers the initial synchronous IBL bake
	if (!KRenderGlobal::CubeMap.Init(128, 128, 8, nullptr))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize KPrefilerCubeMap");
	}
	if (!KRenderGlobal::SkyBox.Init(device, "Textures/uffizi_cube.ktx"))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize KSkyBox");
	}
	if (!KRenderGlobal::SkyAtmosphere.Init(device))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize KSkyAtmosphere");
	}
	if (!KRenderGlobal::VolumetricCloud.Init(device, width, height))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize KVolumetricCloud");
	}

	KRenderGlobal::OcclusionBox.Init(device);
	KRenderGlobal::LightManager.Init(width, height);
	KRenderGlobal::CascadedShadowMap.Init(camera, 3, 2048, width, height);

	if (KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI)
	{
		KRenderGlobal::Voxilzer.Init(&KRenderGlobal::Scene, camera, 128, width, height);
	}
	if (KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI)
	{
		KRenderGlobal::ClipmapVoxilzer.Init(&KRenderGlobal::Scene, camera, 64, 7, 32, width, height, 1.0f);
	}
	if (!KRenderGlobal::MeshSDFManager.Init() ||
		!KRenderGlobal::GlobalSDFClipmap.Init(&KRenderGlobal::Scene, camera, width, height, 128, 4, 10.0f, 4, 6.0f))
	{
		KG_LOGW(LM_RENDER, "Global SDF Clipmap initialization failed.");
	}
	else if (!KRenderGlobal::SDFGI.Init(&KRenderGlobal::GlobalSDFClipmap, width, height))
	{
		KG_LOGW(LM_RENDER, "SDFGI initialization failed.");
	}
	m_PrevGIMethod = static_cast<int>(KRenderGlobal::GIMethod);

	KRenderGlobal::VolumetricFog.Init(64, 64, 128, (camera->GetFar() - camera->GetNear()) * 0.5f, width, height, camera);

	if (!KRenderGlobal::WorldDiffuseGICache.Init())
	{
		KG_LOGW(LM_RENDER, "World GI initialization failed. RTR can still use screen-space GI.");
	}
	KRenderGlobal::ScreenSpaceReflection.Init(width, height, 0.5f, false);

	KRenderGlobal::TemporalAntiAliasing.Init(width, height);
	KRenderGlobal::DepthOfField.Init(width, height, 0.5f);
	KRenderGlobal::HDRPostProcess.Init(width, height);

	KRenderGlobal::DeferredRenderer.Init(camera, width, height);
	KRenderGlobal::DeferredRenderer.BindOverlayDepth(KRenderGlobal::TemporalAntiAliasing.GetOverlayDepth());

	KRenderGlobal::RTAO.Init(KRenderGlobal::Scene.GetRayTraceScene().get());

	KRenderGlobal::VirtualTextureManager.Resize(width, height);

	// 需要先创建资源 之后会在Tick时候执行Compile把无用的释放掉
	KRenderGlobal::FrameGraph.Alloc();

	m_CameraCube = cameraCube;

	m_Pass = KMainPassPtr(KNEW KMainPass(*this));
	m_Pass->Init();

	m_BasePassMainCallFunc = [](IKRenderPassPtr renderPass, KRHICommandList& commandList)
	{
		KRenderGlobal::Scene.GetVirtualGeometryScene()->BasePassMain(renderPass, commandList);
	};
	m_BasePassPostCallFunc = [](IKRenderPassPtr renderPass, KRHICommandList& commandList)
	{
		KRenderGlobal::Scene.GetVirtualGeometryScene()->BasePassPost(renderPass, commandList);
	};

	m_DebugCallFunc = [](IKRenderPassPtr renderPass, KRHICommandList& commandList)
	{
		KRenderGlobal::Scene.GetVirtualGeometryScene()->DebugRender(renderPass, commandList);

		if (KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI && KRenderGlobal::Voxilzer.IsInit())
		{
			if (KRenderGlobal::Voxilzer.IsVoxelDrawEnable())
			{
				KRenderGlobal::Voxilzer.RenderVoxel(renderPass, commandList);
			}
		}
		if (KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI && KRenderGlobal::ClipmapVoxilzer.IsInit())
		{
			if (KRenderGlobal::ClipmapVoxilzer.IsVoxelDrawEnable())
			{
				KRenderGlobal::ClipmapVoxilzer.RenderVoxel(renderPass, commandList);
			}
		}
	};

	m_ForegroundCallFunc = [this](IKRenderPassPtr renderPass, KRHICommandList& commandList)
	{
		KCameraCube* cameraCube = (KCameraCube*)m_CameraCube.get();
		if (m_DisplayCameraCube)
		{
			cameraCube->Render(renderPass, commandList);
		}
		if (KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI && KRenderGlobal::Voxilzer.IsInit())
		{
			KRenderGlobal::Voxilzer.DebugRender(renderPass, commandList);
			KRenderGlobal::Voxilzer.OctreeRayTestRender(renderPass, commandList);
		}
		if (KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI && KRenderGlobal::ClipmapVoxilzer.IsInit())
		{
			KRenderGlobal::ClipmapVoxilzer.DebugRender(renderPass, commandList);
		}
		KRenderGlobal::GlobalSDFClipmap.DebugRender(renderPass, commandList);
		if (KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI)
		{
			KRenderGlobal::SDFGI.DebugRender(renderPass, commandList);
		}
		KRenderGlobal::RayTraceManager.DebugRender(renderPass, commandList);

		KRenderGlobal::VirtualTextureManager.FeedbackDebugRender(renderPass, commandList);
		KRenderGlobal::VirtualTextureManager.PhysicalDebugRender(renderPass, commandList);
		KRenderGlobal::VirtualTextureManager.TableDebugRender(renderPass, commandList);

		KRenderGlobal::RTAO.DebugRender(renderPass, commandList);
		KRenderGlobal::HiZOcclusion.DebugRender(renderPass, commandList);
		KRenderGlobal::ScreenSpaceReflection.DebugRender(renderPass, commandList);
		KRenderGlobal::DepthOfField.DebugRender(renderPass, commandList);
	};

	KRenderGlobal::DeferredRenderer.AddCallFunc(DRS_STAGE_MAIN_BASE_PASS, &m_BasePassMainCallFunc);
	KRenderGlobal::DeferredRenderer.AddCallFunc(DRS_STAGE_POST_BASE_PASS, &m_BasePassPostCallFunc);
	KRenderGlobal::DeferredRenderer.AddCallFunc(DRS_STATE_FOREGROUND, &m_ForegroundCallFunc);

	m_Camera = camera;
	m_MainCamera = camera;

	SwitchAsyncCompute(enableAsyncCompute);
	ResetThreadNum(std::thread::hardware_concurrency());

	return true;
}

bool KRenderer::SwitchAsyncCompute(bool enableAsyncCompute)
{
	m_PrevEnableAsyncCompute = enableAsyncCompute;

	m_PreGraphics.UnInit();
	m_ParallelGraphics.UnInit();
	m_PostGraphics.UnInit();
	m_Compute.UnInit();

	m_PreGraphics.Init(QUEUE_GRAPHICS, 0, m_MultithreadCount, "PreGraphics");
	m_ParallelGraphics.Init(QUEUE_GRAPHICS, 0, m_MultithreadCount, "ParallelGraphics");
	m_PostGraphics.Init(QUEUE_GRAPHICS, 0, m_MultithreadCount, "PostGraphics");
	bool asyncCompute = enableAsyncCompute && KRenderGlobal::NumComputeQueue > 0;
	m_Compute.Init(asyncCompute ? QUEUE_COMPUTE : QUEUE_GRAPHICS, 0, m_MultithreadCount, "Compute");
	if (enableAsyncCompute && !asyncCompute)
	{
		KG_LOG(LM_RENDER, "AsyncCompute unavailable: executing compute work on the graphics queue\n");
	}
	KRenderGlobal::RTAO.InvalidateHistory();

	return true;
}

bool KRenderer::ResetThreadNum(uint32_t threadNum)
{
	m_PrevMultithreadCount = m_MultithreadCount = threadNum;

	m_RenderJobExecuteThreadPool.SetThreadCount(threadNum);

	m_PreGraphics.SetThreadNum(threadNum);
	m_ParallelGraphics.SetThreadNum(threadNum);
	m_PostGraphics.SetThreadNum(threadNum);
	m_Compute.SetThreadNum(threadNum);

	return true;
}

bool KRenderer::UnInit()
{
	FLUSH_PENDING_RENDER_JOB();

	KRenderGlobal::DeferredRenderer.RemoveCallFunc(DRS_STAGE_MAIN_BASE_PASS, &m_BasePassMainCallFunc);
	KRenderGlobal::DeferredRenderer.RemoveCallFunc(DRS_STAGE_POST_BASE_PASS, &m_BasePassPostCallFunc);
	KRenderGlobal::DeferredRenderer.RemoveCallFunc(DRS_STATE_DEBUG_OBJECT, &m_DebugCallFunc);
	KRenderGlobal::DeferredRenderer.RemoveCallFunc(DRS_STATE_FOREGROUND, &m_ForegroundCallFunc);

	KRenderGlobal::DeferredRenderer.UnInit();

	KRenderGlobal::SkyAtmosphere.UnInit();
	KRenderGlobal::SkyBox.UnInit();
	KRenderGlobal::CubeMap.UnInit();
	KRenderGlobal::OcclusionBox.UnInit();
	KRenderGlobal::CascadedShadowMap.UnInit();
	KRenderGlobal::RTAO.UnInit();
	KRenderGlobal::ScreenSpaceReflection.UnInit();
	KRenderGlobal::WorldDiffuseGICache.UnInit();
	KRenderGlobal::Voxilzer.UnInit();
	KRenderGlobal::ClipmapVoxilzer.UnInit();
	KRenderGlobal::SDFGI.UnInit();
	KRenderGlobal::GlobalSDFClipmap.UnInit();
	KRenderGlobal::MeshSDFManager.UnInit();
	KRenderGlobal::VolumetricFog.UnInit();
	KRenderGlobal::VolumetricCloud.UnInit();
	KRenderGlobal::LightManager.UnInit();
	KRenderGlobal::HDRPostProcess.UnInit();
	KRenderGlobal::DepthOfField.UnInit();
	KRenderGlobal::TemporalAntiAliasing.UnInit();
	m_TemporalViews.clear();

	KRenderGlobal::RayTraceManager.UnInit();
	KRenderGlobal::HiZOcclusion.UnInit();
	KRenderGlobal::HiZBuffer.UnInit();
	KRenderGlobal::ABufferDepthPeeling.UnInit();
	KRenderGlobal::DepthPeeling.UnInit();
	KRenderGlobal::GBuffer.UnInit();
	KRenderGlobal::FrameGraph.UnInit();

	m_SwapChain = nullptr;
	m_UIOverlay = nullptr;
	m_CameraCube = nullptr;
	m_LODViews.clear();
	m_MainUsesGPUScene = false;

	m_PreGraphics.UnInit();
	m_ParallelGraphics.UnInit();
	m_PostGraphics.UnInit();
	m_Compute.UnInit();
	m_MainCamera = nullptr;

	SAFE_UNINIT(m_Pass);

	m_RHICommandList.SetImmediate(true);
	m_RHIThread->ShutDown();
	m_RHIThread = nullptr;

	return true;
}

KMeshLODSelectionStats KRenderer::GetLODStats() const
{
	const auto view = m_LODViews.find(KRenderGlobal::MainWindow);
	return view != m_LODViews.end() ? view->second.selection.GetStats() : KMeshLODSelectionStats{};
}

bool KRenderer::SetCameraCubeDisplay(bool display)
{
	m_DisplayCameraCube = display;
	return true;
}

bool KRenderer::SetSwapChain(IKSwapChain* swapChain)
{
	m_SwapChain = swapChain;
	return true;
}

bool KRenderer::SetUIOverlay(IKUIOverlay* uiOverlay)
{
	m_UIOverlay = uiOverlay;
	return true;
}

bool KRenderer::SetSceneCamera(IKRenderScene* scene, const KCamera* camera)
{
	m_Scene = scene;
	if (camera && m_Camera != camera)
	{
		m_CameraOutdate = true;
	}
	m_Camera = camera;
	return true;
}

bool KRenderer::SetCallback(IKRenderWindow* window, OnWindowRenderCallback* callback)
{
	if (!IsInRenderThread())
	{
		bool result = false;
		ENQUEUE_RENDER_COMMAND(SetWindowRenderCallback)([this, window, callback, &result]()
		{
			result = SetCallback(window, callback);
		});
		FLUSH_RENDER_COMMAND();
		return result;
	}
	if (window && callback)
	{
		m_WindowRenderCB[window] = callback;
		return true;
	}
	return false;
}

bool KRenderer::RemoveCallback(IKRenderWindow* window)
{
	if (!IsInRenderThread())
	{
		bool result = false;
		ENQUEUE_RENDER_COMMAND(RemoveWindowRenderCallback)([this, window, &result]()
		{
			result = RemoveCallback(window);
		});
		FLUSH_RENDER_COMMAND();
		return result;
	}
	if (window)
	{
		m_LODViews.erase(window);
		m_TemporalViews.erase(window);
		if (m_WindowRenderCB.erase(window))
		{
			return true;
		}
	}
	return false;
}

void KRenderer::ReloadTemporalAntiAliasing()
{
	auto& taa = KRenderGlobal::TemporalAntiAliasing;
	const auto previousDepth = taa.GetOverlayDepth();
	taa.Reload();
	const auto overlayDepth = taa.GetOverlayDepth();
	if (overlayDepth != previousDepth)
		KRenderGlobal::DeferredRenderer.BindOverlayDepth(overlayDepth);
	InvalidateTemporalHistory();
}

void KRenderer::InvalidateTemporalHistory()
{
	for (auto& view : m_TemporalViews) view.second.Invalidate();
	KRenderGlobal::TemporalAntiAliasing.InvalidateHistory();
	KRenderGlobal::HDRPostProcess.InvalidateExposureHistory();
	KRenderGlobal::RTAO.InvalidateHistory();
	KRenderGlobal::SDFGI.InvalidateTemporalHistory();
	KRenderGlobal::VolumetricCloud.InvalidateHistory();
	m_CameraOutdate = true;
}

bool KRenderer::UpdateCamera()
{
	KRenderGlobal::RayTraceManager.UpdateCamera();
	if (!m_Camera || !m_Scene || !m_SwapChain) return false;
	auto& taa = KRenderGlobal::TemporalAntiAliasing;
	const bool mainView = m_SwapChain->GetWindow() == KRenderGlobal::MainWindow;
	const bool active = mainView && taa.GetEnable() && taa.IsReady() &&
		KRenderGlobal::DeferredRenderer.GetDebugOption() == DRD_NONE;
	const uint32_t width = KRenderGlobal::GBuffer.GetWidth(), height = KRenderGlobal::GBuffer.GetHeight();
	m_ViewFrame = m_TemporalViews[m_SwapChain->GetWindow()].Prepare(*m_Camera, m_Scene,
		KRenderGlobal::CurrentFrameNum, width, height, active,
		taa.GetGeneration() + (m_Scene->GetTemporalHistoryRevision() << 32), m_CameraOutdate);
	// Culling encloses every sample in the jitter sequence; physical LOD uses m_Camera.
	m_CullCamera = *m_Camera;
	if (active && m_Camera->GetProjectiveMode() == KCamera::PM_PERSPECTIVE)
	{
		const float expandX = 1.0f + 1.0f / float(width);
		const float expandY = 1.0f + 1.0f / float(height);
		m_CullCamera.SetPerspective(2.0f * std::atan(std::tan(m_Camera->GetFov() * 0.5f) * expandY),
			m_Camera->GetAspect() * expandX / expandY, m_Camera->GetNear(), m_Camera->GetFar());
	}
	if (active && m_Camera->GetProjectiveMode() == KCamera::PM_ORTHO)
		m_CullCamera.SetOrtho(m_Camera->GetWidth() * (1.0f + 1.0f / float(width)),
			m_Camera->GetHeight() * (1.0f + 1.0f / float(height)), m_Camera->GetNear(), m_Camera->GetFar());
	for (uint32_t i = 0; i < 6; ++i)
		m_ViewFrame.camera.FRUSTUM_PLANES[i] = m_CullCamera.GetPlane((KCamera::FrustumPlane)i).GetVec4();
	if (m_ViewFrame.resetHistory)
	{
		KRenderGlobal::RTAO.InvalidateHistory();
		KRenderGlobal::DepthOfField.NotifyCameraCut(m_Camera);
		if (mainView)
		{
			KRenderGlobal::HDRPostProcess.InvalidateExposureHistory();
			KRenderGlobal::SDFGI.InvalidateTemporalHistory();
			KRenderGlobal::VolumetricCloud.InvalidateHistory();
		}
		KRenderGlobal::VolumetricFog.InvalidateHistory();
	}
	m_PrevViewProj = m_ViewFrame.camera.VIEW_PROJ;
	m_CameraOutdate = false;
	auto buffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
	if (!buffer) return false;
	m_RHICommandList.UpdateUniformBuffer(buffer, &m_ViewFrame.camera, 0, sizeof(m_ViewFrame.camera));
	return true;
}

bool KRenderer::UpdateGlobal()
{
	IKUniformBufferPtr globalBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL);
	if (globalBuffer)
	{
		float maxLod = 0.0f;
		if (IKTexturePtr specTex = KRenderGlobal::CubeMap.GetSpecularIrradiance())
		{
			if (IKFrameBufferPtr specFB = specTex->GetFrameBuffer())
			{
				maxLod = static_cast<float>(std::max<uint32_t>(specFB->GetMipmaps(), 1u) - 1u);
			}
		}
		glm::vec4 sunLightDirAndMaxReflectionLod = glm::vec4(KRenderGlobal::CascadedShadowMap.GetCamera().GetForward(), maxLod);

		KConstantDefinition::GLOBAL GLOBAL;
		GLOBAL.SUN_LIGHT_DIRECTION_AND_PBR_MAX_REFLECTION_LOD = sunLightDirAndMaxReflectionLod;
		GLOBAL.MISCS[0] = KRenderGlobal::ABufferDepthPeeling.GetMaxElementCount();
		GLOBAL.MISCS[1] = KRenderGlobal::ScreenSpaceReflection.GetForceMirror() ? 1u : 0u;
		const bool mainView = m_SwapChain && m_SwapChain->GetWindow() == KRenderGlobal::MainWindow;
		const bool sdfgiOwnsSky = mainView &&
			KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI &&
			KRenderGlobal::SDFGI.IsActive();
		GLOBAL.MISCS[2] = sdfgiOwnsSky ? 1u : 0u;

		m_RHICommandList.UpdateUniformBuffer(globalBuffer, &GLOBAL, 0, (uint32_t)sizeof(GLOBAL));
		return true;
	}
	return false;
}

void KRenderer::ResizePeelingResources(uint32_t width, uint32_t height)
{
	m_PrevPeelingMethod = GetActiveDepthPeelingMethod();
	const bool normalPeeling = m_PrevPeelingMethod == KRenderGlobal::NORMAL_DEPTH_PEELING;
	const bool aBufferPeeling = m_PrevPeelingMethod == KRenderGlobal::ABUFFER_DEPTH_PEELING;
	KRenderGlobal::ABufferDepthPeeling.Resize(aBufferPeeling ? width : 1, aBufferPeeling ? height : 1);
	KRenderGlobal::DepthPeeling.Resize(normalPeeling ? width : 1, normalPeeling ? height : 1);
}

void KRenderer::OnSwapChainRecreate(uint32_t width, uint32_t height)
{
	KRenderGlobal::FrameGraph.Resize(width, height);
	KRenderGlobal::PostProcessManager.Resize(width, height);
	KRenderGlobal::CascadedShadowMap.Resize(width, height);
	KRenderGlobal::LightManager.Resize(width, height);
	KRenderGlobal::GBuffer.Resize(width, height);
	KRenderGlobal::SkyAtmosphere.Resize(width, height);
	ResizePeelingResources(width, height);
	KRenderGlobal::HiZBuffer.Resize(width, height);
	KRenderGlobal::VolumetricCloud.Resize(width, height);
	KRenderGlobal::HiZOcclusion.Resize();
	KRenderGlobal::TemporalAntiAliasing.Resize(width, height);
	KRenderGlobal::DepthOfField.Resize(width, height);
	KRenderGlobal::HDRPostProcess.Resize(width, height);
	KRenderGlobal::GlobalSDFClipmap.Resize(width, height);
	KRenderGlobal::SDFGI.Resize(width, height);
	if (KRenderGlobal::Voxilzer.IsInit())
	{
		KRenderGlobal::Voxilzer.Resize(width, height);
	}
	if (KRenderGlobal::ClipmapVoxilzer.IsInit())
	{
		KRenderGlobal::ClipmapVoxilzer.Resize(width, height);
	}
	KRenderGlobal::VolumetricFog.Resize(width, height);
	KRenderGlobal::ScreenSpaceReflection.Resize(width, height);
	// Resize DeferredRenderer AFTER all GI / VolumetricFog / SSR targets it binds are recreated (matches Init order).
	KRenderGlobal::DeferredRenderer.Resize(width, height);
	KRenderGlobal::DeferredRenderer.BindOverlayDepth(KRenderGlobal::TemporalAntiAliasing.GetOverlayDepth());
	KRenderGlobal::RTAO.Resize(width, height);
	KRenderGlobal::RayTraceManager.Resize(width, height);
	KRenderGlobal::VirtualTextureManager.Resize(width, height);
	if (KRenderGlobal::RenderDevice)
	{
		KRenderGlobal::RenderDevice->ReleaseUnusedMemory();
	}
}

void KRenderer::OnGpuFrameCompleted(uint64_t completedFrame)
{
	KRenderGlobal::RenderDevice->RecycleCompletedFrameResources(completedFrame);
	KRenderGlobal::InstanceBufferManager.RecycleFrameAllocations(completedFrame);
	KRenderGlobal::DynamicConstantBufferManager.RecycleFrameAllocations(completedFrame);
	DestroyReadyRetiredResources(completedFrame);
	KRenderGlobal::VirtualTextureManager.ReleaseCompletedSourceTextures(completedFrame);
	KRenderGlobal::VirtualGeometryManager.ReadCompletedStreamingRequests(completedFrame);
	KRenderGlobal::HiZOcclusion.ReadCompletedResults(completedFrame);
}

void KRenderer::DestroyReadyRetiredResources(uint64_t completedFrame)
{
	KRenderGlobal::MeshSDFManager.DestroyReadyRetiredResources(completedFrame);
	KRenderGlobal::SkyBox.DestroyReadyRetiredResources(completedFrame);
	KRenderGlobal::VolumetricCloud.DestroyReadyRetiredResources(completedFrame);
	KRenderGlobal::TemporalAntiAliasing.DestroyReadyRetiredResources(completedFrame);
	KRenderGlobal::ScreenSpaceReflection.DestroyReadyRetiredResources(completedFrame);
	KRenderGlobal::DepthOfField.DestroyReadyRetiredResources(completedFrame);
	KRenderGlobal::HDRPostProcess.DestroyReadyRetiredResources(completedFrame);
}

bool KRenderer::Update()
{
	KRenderGlobal::TemporalAntiAliasing.ApplySettings();
	KRenderGlobal::DepthOfField.ApplySettings();
	KRenderGlobal::HDRPostProcess.ApplySettings();
	if (m_PrevPeelingMethod != GetActiveDepthPeelingMethod())
	{
		FLUSH_PENDING_RENDER_JOB();
		ResizePeelingResources(KRenderGlobal::GBuffer.GetWidth(), KRenderGlobal::GBuffer.GetHeight());
	}
	UpdateGlobal();
	return true;
}

bool KRenderer::Execute(uint32_t chainImageIndex, const IKFencePtr& presentFence)
{
	if (!m_SwapChain)
	{
		return false;
	}

	IKRenderWindow* window = m_SwapChain->GetWindow();
	ASSERT_RESULT(window);
	bool secondaryWindow = window != KRenderGlobal::MainWindow;
	IKRenderScene* previousScene = m_Scene;
	const KCamera* previousCamera = m_Camera;
	bool previousCameraCube = m_DisplayCameraCube;
	bool previousCameraOutdate = m_CameraOutdate;
	const KViewFrameState previousFrame = m_ViewFrame;
	const KCamera previousCullCamera = m_CullCamera;
	glm::mat4 previousViewProj = m_CameraOutdate ? glm::mat4(1.0f) : m_PrevViewProj;

	uint32_t windowWidth = 0, windowHeight = 0;
	bool drawable = window->GetSize(windowWidth, windowHeight) && windowWidth && windowHeight;
	if (drawable)
	{
		auto it = m_WindowRenderCB.find(window);
		if (it != m_WindowRenderCB.end() && *(it->second))
		{
			(*(it->second))(this, chainImageIndex);
		}
	}

	bool rendered = false;
	if (drawable && m_Scene && m_Camera)
	{
		rendered = Render(chainImageIndex, presentFence);
	}
	else
	{
		// Acquire has succeeded: consume its semaphore even without scene draws.
		m_RHICommandList.SetImmediate(KRenderGlobal::EnableRHIImmediate);
		m_RHICommandList.SetCommandBuffer(m_PostGraphics.pool->Request(CBL_PRIMARY));
		m_RHICommandList.BeginRecord();
		m_RHICommandList.BeginRenderPass(m_SwapChain->GetRenderPass(chainImageIndex), SUBPASS_CONTENTS_INLINE);
		m_RHICommandList.EndRenderPass();
		m_RHICommandList.EndRecord();
		m_RHICommandList.QueueSubmit(m_PostGraphics.queue, { ImageAvailableWait(m_SwapChain) }, { m_SwapChain->GetRenderFinishSemaphore() }, presentFence);
		m_RHICommandList.Flush(RHICommandFlush::DispatchToRHIThread);
		rendered = true;
	}

	if (secondaryWindow)
	{
		m_Scene = previousScene;
		m_Camera = previousCamera;
		m_DisplayCameraCube = previousCameraCube;
		m_PrevViewProj = previousViewProj;
		m_CameraOutdate = previousCameraOutdate;
		m_ViewFrame = previousFrame;
		m_CullCamera = previousCullCamera;
	}
	return rendered;
}
