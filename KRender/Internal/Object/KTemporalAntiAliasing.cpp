#include "KTemporalAntiAliasing.h"
#include "Interface/IKFrameBuffer.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Interface/IKLog.h"
#include "Product/Shaders/taa/resolve_config.h"
#include <algorithm>
#include <cstddef>

static_assert(offsetof(KConstantDefinition::CAMERA, PREV_VIEW) == 496, "Camera prefix layout");
static_assert(offsetof(KConstantDefinition::CAMERA, JITTER_UV) == 752, "Camera temporal layout");
static_assert(sizeof(KConstantDefinition::CAMERA) == 816, "Camera std140 size");

void KTemporalAntiAliasing::Resources::UnInit()
{
	for (auto& pipeline : resolve) { SAFE_UNINIT(pipeline); }
	for (auto& pipeline : overlayPipeline) { SAFE_UNINIT(pipeline); }
	SAFE_UNINIT(overlayPass);
	SAFE_UNINIT(overlayDepth);
	debugDrawer.UnInit();
	SAFE_UNINIT(diagnostics);
	for (auto& target : color) { SAFE_UNINIT(target); }
	for (auto& target : depth) { SAFE_UNINIT(target); }
	quadVS.Release();
	depthFS.Release();
}

void KTemporalAntiAliasing::DestroyReadyRetiredResources(uint64_t completedFrame)
{
	for (auto it = m_Retired.begin(); it != m_Retired.end();)
	{
		if (it->lastUseFrame <= completedFrame)
		{
			it->resources.UnInit();
			it = m_Retired.erase(it);
		}
		else { ++it; }
	}
}

void KTemporalAntiAliasing::InvalidateHistory()
{
	m_HistoryValid = false;
	m_Pending = false;
	++m_Generation;
}

bool KTemporalAntiAliasing::Init(uint32_t width, uint32_t height)
{
	return Resize(width, height);
}

bool KTemporalAntiAliasing::UnInit()
{
	// Renderer teardown is a completed-GPU boundary, like the other post effects.
	m_Resources.UnInit();
	DestroyReadyRetiredResources(UINT64_MAX);
	m_LastUseFrame = 0;
	m_Width = m_Height = 0;
	m_Ready = false;
	InvalidateHistory();
	return true;
}

bool KTemporalAntiAliasing::CreateResolvePipelines(IKComputePipelinePtr (&pipelines)[2], const Resources& histories, IKRenderTargetPtr diagnostics)
{
	auto* device = KRenderGlobal::RenderDevice;
	for (uint32_t read = 0; read < 2; ++read)
	{
		const uint32_t write = 1 - read;
		auto& pipeline = pipelines[read];
		device->CreateComputePipeline(pipeline);
		if (!pipeline) { return false; }
		pipeline->BindUniformBuffer(0, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
		const IKSamplerPtr nearest = KRenderGlobal::GBuffer.GetClosestSampler();
		pipeline->BindSampler(1, KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);
		pipeline->BindSampler(2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), nearest, true);
		pipeline->BindSampler(3, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1)->GetFrameBuffer(), nearest, true);
		pipeline->BindSampler(4, KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer(), nearest, true);
		pipeline->BindSampler(5, KRenderGlobal::GBuffer.GetTemporalReactive()->GetFrameBuffer(), nearest, true);
		pipeline->BindSampler(6, histories.color[read]->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);
		pipeline->BindSampler(7, histories.depth[read]->GetFrameBuffer(), nearest, true);
		pipeline->BindStorageImage(8, histories.color[write]->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		pipeline->BindStorageImage(9, histories.depth[write]->GetFrameBuffer(), PF_R32_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		pipeline->BindDynamicUniformBuffer(10);
		pipeline->BindStorageImage(11, diagnostics->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, true);
		pipeline->BindSampler(12, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), nearest, true);
		if (!pipeline->Init("taa/resolve.comp", KShaderCompileEnvironment(), false))
			return false;
		pipeline->SetDebugName(("TAA_Resolve" + std::to_string(read)).c_str());

	}
	return true;
}

bool KTemporalAntiAliasing::ApplySettings()
{

	if (!m_Ready || m_DebugView <= TAA_DEBUG_FINAL || m_FullDiagnostics) return true;
	Resources next;
	KRenderGlobal::RenderDevice->CreateRenderTarget(next.diagnostics);
	bool ok = next.diagnostics && next.diagnostics->InitFromColor(m_Width, m_Height, 1, 1, PF_R16G16B16A16_FLOAT, true) &&
		CreateResolvePipelines(next.resolve, m_Resources, next.diagnostics) &&
		next.debugDrawer.Init(next.diagnostics->GetFrameBuffer(), 0, 0, 1, 1, false);
	if (!ok)
	{
		next.UnInit();
		m_DebugView = TAA_DEBUG_FINAL;
		KG_LOGW(LM_RENDER, "TAA diagnostic allocation failed; retaining working resolve");
		return false;
	}
	next.diagnostics->GetFrameBuffer()->SetDebugName("TAA_Diagnostics");
	Resources old;
	for (uint32_t i = 0; i < 2; ++i)
	{
		old.resolve[i] = std::move(m_Resources.resolve[i]);
		m_Resources.resolve[i] = std::move(next.resolve[i]);
	}
	old.diagnostics = std::move(m_Resources.diagnostics);
	old.debugDrawer = std::move(m_Resources.debugDrawer);
	m_Resources.diagnostics = std::move(next.diagnostics);
	m_Resources.debugDrawer = std::move(next.debugDrawer);
	m_Retired.push_back({ std::move(old), m_LastUseFrame });
	m_FullDiagnostics = true;
	m_DiagnosticsNeedInitialTransition = true;
	return true;
}

void KTemporalAntiAliasing::DrawDiagnostics(IKRenderPassPtr pass, KRHICommandList& commandList)
{
	if (m_DebugView > TAA_DEBUG_FINAL && m_FullDiagnostics && m_Pending)
	{
		m_Resources.debugDrawer.GetEnable() = true;
		m_Resources.debugDrawer.Render(pass, commandList);
	}
}

bool KTemporalAntiAliasing::Resize(uint32_t width, uint32_t height)
{

	if (!width || !height) { InvalidateHistory(); return false; }
	if (m_Ready && width == m_Width && height == m_Height) { return true; }
	Resources next;
	auto fail = [&](const char* status)
	{
		next.UnInit();
		m_Status = status;
		m_Ready = false;
		InvalidateHistory();
		KG_LOGW(LM_RENDER, "TAA unavailable: %s", status);
		return false;
	};
	auto* device = KRenderGlobal::RenderDevice;
	const auto nearest = KRenderGlobal::GBuffer.GetClosestSampler();
	for (uint32_t i = 0; i < 2; ++i)
	{
		device->CreateRenderTarget(next.color[i]);
		device->CreateRenderTarget(next.depth[i]);
		if (!next.color[i] || !next.depth[i] ||
			!next.color[i]->InitFromColor(width, height, 1, 1, PF_R16G16B16A16_FLOAT, true) ||
			!next.depth[i]->InitFromColor(width, height, 1, 1, PF_R32_FLOAT, true))
			return fail("History allocation failed");
		next.color[i]->GetFrameBuffer()->SetDebugName(("TAA_ColorHistory" + std::to_string(i)).c_str());
		next.depth[i]->GetFrameBuffer()->SetDebugName(("TAA_DepthHistory" + std::to_string(i)).c_str());
	}
	device->CreateRenderTarget(next.overlayDepth);
	if (!next.overlayDepth || !next.overlayDepth->InitFromDepthStencil(width, height, 1, true))
		return fail("Overlay depth allocation failed");
	next.overlayDepth->GetFrameBuffer()->SetDebugName("TAA_OverlayDepth");
	device->CreateRenderPass(next.overlayPass);
	next.overlayPass->SetDepthStencilAttachment(next.overlayDepth->GetFrameBuffer());
	next.overlayPass->SetClearDepthStencil({ 1.0f, 0 });
	next.overlayPass->SetOpDepthStencil(LO_CLEAR, SO_STORE, LO_CLEAR, SO_STORE);
	if (!next.overlayPass->Init()) { return fail("Overlay depth render pass failed"); }
	if (!KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "shading/quad.vert", next.quadVS, false) ||
		!KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "taa/overlay_depth.frag", next.depthFS, false))
		return fail("Overlay shaders failed");
	for (uint32_t read = 0; read < 2; ++read)
	{
		const uint32_t write = 1 - read;

		auto& depthPipeline = next.overlayPipeline[write];
		device->CreatePipeline(depthPipeline);
		depthPipeline->SetVertexBinding(KRenderGlobal::QuadDataProvider.GetVertexFormat(), KRenderGlobal::QuadDataProvider.GetVertexFormatArraySize());
		depthPipeline->SetShader(ST_VERTEX, *next.quadVS);
		depthPipeline->SetShader(ST_FRAGMENT, *next.depthFS);
		depthPipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		depthPipeline->SetCullMode(CM_NONE);
		depthPipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		depthPipeline->SetPolygonMode(PM_FILL);
		depthPipeline->SetBlendEnable(false);
		depthPipeline->SetColorWrite(false, false, false, false);
		depthPipeline->SetDepthFunc(CF_ALWAYS, true, true);
		depthPipeline->SetConstantBuffer(CBT_CAMERA, ST_FRAGMENT, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
		depthPipeline->SetSampler(SHADER_BINDING_TEXTURE0, next.depth[write]->GetFrameBuffer(), nearest, true);
		IKPipelineHandlePtr handle;
		if (!depthPipeline->Init() || !depthPipeline->GetHandle(next.overlayPass, handle) || !handle)
			return fail("Overlay depth pipeline failed");
	}
	device->CreateRenderTarget(next.diagnostics);
	const bool fullDiagnostics = m_DebugView > TAA_DEBUG_FINAL;
	if (!next.diagnostics || !next.diagnostics->InitFromColor(fullDiagnostics ? width : 1,
		fullDiagnostics ? height : 1, 1, 1, PF_R16G16B16A16_FLOAT, true) ||
		!CreateResolvePipelines(next.resolve, next, next.diagnostics))
		return fail("Resolve pipeline/diagnostics allocation failed");
	if (fullDiagnostics && !next.debugDrawer.Init(next.diagnostics->GetFrameBuffer(), 0, 0, 1, 1, false))
		return fail("Diagnostic display initialization failed");
	if (m_Resources.color[0])
		m_Retired.push_back({ std::move(m_Resources), m_LastUseFrame });
	m_Resources = std::move(next);
	m_Width = width;
	m_Height = height;
	m_ReadIndex = m_OutputIndex = 0;
	m_NeedsInitialTransition = true;
	m_DiagnosticsNeedInitialTransition = true;
	m_FullDiagnostics = fullDiagnostics;
	m_Ready = true;
	m_Status = "Ready (main view, HDR, separate depth history)";
	InvalidateHistory();

	return true;
}

bool KTemporalAntiAliasing::Reload()
{
	const auto& gbuffer = KRenderGlobal::GBuffer;
	if (!m_Resources.color[0] || m_Width != gbuffer.GetWidth() || m_Height != gbuffer.GetHeight())
		return Resize(gbuffer.GetWidth(), gbuffer.GetHeight());

	// The pipeline manager has reloaded source shaders at a completed-GPU boundary.
	// Preserve attachments referenced by DeferredRenderer's overlay render passes.
	InvalidateHistory();
	bool success = bool(m_Resources.color[0]);
	for (auto pipeline : m_Resources.resolve)
		success = pipeline && pipeline->Reload(false) && success;
	for (auto pipeline : m_Resources.overlayPipeline)
	{
		IKPipelineHandlePtr handle;
		success = pipeline && pipeline->Reload(false) && pipeline->GetHandle(m_Resources.overlayPass, handle) && handle && success;
	}
	m_Ready = success;
	m_Status = success ? "Ready (main view, HDR, separate depth history)" : "Shader reload failed; jitter disabled";
	return success;
}

bool KTemporalAntiAliasing::Execute(KRHICommandList& commandList, const KViewFrameState& frame)
{
	if (!m_Ready || !frame.taaActive) { return false; }
	m_LastUseFrame = KRenderGlobal::CurrentFrameNum;
	const auto readStages = PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER;
	commandList.BeginDebugMarker("TAA", glm::vec4(0.3f, 0.7f, 1.0f, 1.0f));
	if (m_NeedsInitialTransition)
	{
		for (auto target : { m_Resources.color[m_ReadIndex], m_Resources.depth[m_ReadIndex] })
		{
			commandList.AddLowLevelRenderJob([image = target->GetFrameBuffer(), readStages](IKCommandBufferPtr cmd)
			{
				ASSERT_RESULT(image->InitializeHistory(cmd.get(), readStages));
			});
		}
	}
	commandList.Transition(m_Resources.diagnostics->GetFrameBuffer(),
		m_DiagnosticsNeedInitialTransition ? PIPELINE_STAGE_TOP_OF_PIPE : readStages,
		PIPELINE_STAGE_COMPUTE_SHADER,
		m_DiagnosticsNeedInitialTransition ? IMAGE_LAYOUT_UNDEFINED : IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_GENERAL);
	m_DiagnosticsNeedInitialTransition = false;
	const IKRenderTargetPtr colorInputs[] = {
		KRenderGlobal::GBuffer.GetSceneColor(), KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0),
		KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1), KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3),
		KRenderGlobal::GBuffer.GetTemporalReactive()
	};
	for (const auto& target : colorInputs)
		commandList.Transition(target->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT,
			PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
	commandList.Transition(KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer(),
		PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS, PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
	m_OutputIndex = 1 - m_ReadIndex;
	for (auto target : { m_Resources.color[m_OutputIndex], m_Resources.depth[m_OutputIndex] })
		commandList.Transition(target->GetFrameBuffer(), m_NeedsInitialTransition ? PIPELINE_STAGE_TOP_OF_PIPE : readStages,
			PIPELINE_STAGE_COMPUTE_SHADER, m_NeedsInitialTransition ? IMAGE_LAYOUT_UNDEFINED : IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_GENERAL);
	m_NeedsInitialTransition = false;
	struct Params { glm::vec4 resolve; glm::vec4 debug; } params;
	const float dt = std::isfinite(m_FrameDeltaTime) && m_FrameDeltaTime > 0.0f ? std::min(m_FrameDeltaTime, 0.25f) : 1.0f / 60.0f;
	const float baseWeight = std::max(0.01f, std::min(1.0f, m_MinCurrentWeight));
	const float timeWeight = 1.0f - std::pow(1.0f - baseWeight, dt * 60.0f);
	params.resolve = glm::vec4(std::max(0.0f, m_VarianceGamma), timeWeight,
		m_HistoryValid && frame.historyValid ? 1.0f : 0.0f, dt);
	const bool hasReflections = KRenderGlobal::ScreenSpaceReflection.GetEnable() &&
		KRenderGlobal::ScreenSpaceReflection.GetReflectionMode() != KScreenSpaceReflection::REFLECTION_MODE_DISABLED;
	params.debug = glm::vec4(m_FullDiagnostics ? float(m_DebugView) : 0.0f, hasReflections ? 1.0f : 0.0f, 0, 0);
	KDynamicConstantBufferUsage usage;
	usage.binding = 10;
	usage.range = sizeof(params);
	KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage);
	commandList.Execute(m_Resources.resolve[m_ReadIndex], (m_Width + TAA_GROUP_X - 1) / TAA_GROUP_X,
		(m_Height + TAA_GROUP_Y - 1) / TAA_GROUP_Y, 1, &usage);
	for (auto target : { m_Resources.color[m_OutputIndex], m_Resources.depth[m_OutputIndex] })
		commandList.Transition(target->GetFrameBuffer(), PIPELINE_STAGE_COMPUTE_SHADER, readStages,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_SHADER_READ_ONLY);
	for (const auto& target : colorInputs)
		commandList.Transition(target->GetFrameBuffer(), PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT,
			IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_COLOR_ATTACHMENT);
	commandList.Transition(KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer(), PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS,
		IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT);
	commandList.Transition(m_Resources.diagnostics->GetFrameBuffer(), PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_FRAGMENT_SHADER, IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_SHADER_READ_ONLY);
	commandList.EndDebugMarker();
	m_Pending = true;
	return true;
}

void KTemporalAntiAliasing::CommitSubmittedFrame()
{
	if (m_Pending)
	{
		m_ReadIndex = m_OutputIndex;
		m_HistoryValid = true;
		m_Pending = false;
	}
}

void KTemporalAntiAliasing::ResolveOverlayDepth(KRHICommandList& commandList)
{
	if (!m_Ready || !m_Pending) { return; }
	commandList.BeginDebugMarker("TAA_OverlayDepth", glm::vec4(1.0f));
	commandList.Transition(m_Resources.overlayDepth->GetFrameBuffer(),
		PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS,
		PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS,
		IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT, IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT);
	commandList.BeginRenderPass(m_Resources.overlayPass, SUBPASS_CONTENTS_INLINE);
	commandList.SetViewport(m_Resources.overlayPass->GetViewPort());
	KRenderCommand command;
	command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
	command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
	command.indexDraw = true;
	command.pipeline = m_Resources.overlayPipeline[m_OutputIndex];
	command.pipeline->GetHandle(m_Resources.overlayPass, command.pipelineHandle);
	commandList.Render(command);
	commandList.EndRenderPass();
	commandList.EndDebugMarker();
}
