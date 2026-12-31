#include "KDeferredRenderer.h"
#include "KBase/Publish/KInteger.h"
#include "Interface/IKCommandBuffer.h"
#include "Interface/IKSampler.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKStatistics.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/Render/KRenderUtil.h"
#include "Internal/ECS/Component/KDebugComponent.h"
#include "KBase/Interface/IKLog.h"

struct KDeferredRenderStageDescription
{
	DeferredRenderStage stage;
	RenderStage renderStage;
	RenderStage instanceRenderStage;
	bool allowMultithread;
	const char* debugMarker;
};

constexpr KDeferredRenderStageDescription GDeferredRenderStageDescription[DRS_STAGE_COUNT] =
{
	{DRS_STAGE_PRE_PASS, RENDER_STAGE_PRE_Z, RENDER_STAGE_PRE_Z_INSTANCE, false, "PrePass"},
	{DRS_STAGE_MAIN_BASE_PASS, RENDER_STAGE_BASEPASS, RENDER_STAGE_BASEPASS_INSTANCE, true, "MainBasePass"},
	{DRS_STAGE_POST_BASE_PASS, RENDER_STAGE_BASEPASS, RENDER_STAGE_BASEPASS_INSTANCE, true, "PostBasePass" },
	{DRS_STAGE_DEFERRED_LIGHTING, RENDER_STAGE_UNKNOWN, RENDER_STAGE_UNKNOWN, false, "LightingPass"},
	{DRS_STAGE_FORWARD_OPAQUE, RENDER_STAGE_OPAQUE, RENDER_STAGE_UNKNOWN, true, "ForwardOpaquePass"},
	{DRS_STATE_COPY_OPAQUE_COLOR, RENDER_STAGE_UNKNOWN, RENDER_STAGE_UNKNOWN, false, "CopyOpaqueColor"},
	{DRS_STAGE_FORWARD_TRANSPRANT, RENDER_STAGE_TRANSPRANT, RENDER_STAGE_UNKNOWN, false, "ForwardTransprantPass"},
	{DRS_STATE_SKY, RENDER_STAGE_UNKNOWN, RENDER_STAGE_UNKNOWN, false, "SkyPass"},
	{DRS_STATE_POSTPROCESS_RESULT, RENDER_STAGE_UNKNOWN, RENDER_STAGE_UNKNOWN, false, "PostProcessResult"},
	{DRS_STATE_DEBUG_OBJECT, RENDER_STAGE_UNKNOWN, RENDER_STAGE_UNKNOWN, false, "DebugObjectPass"},
	{DRS_STATE_FOREGROUND, RENDER_STAGE_UNKNOWN, RENDER_STAGE_UNKNOWN, false, "ForegroundPass"}
};

static_assert(GDeferredRenderStageDescription[DRS_STAGE_PRE_PASS].stage == DRS_STAGE_PRE_PASS, "check");
static_assert(GDeferredRenderStageDescription[DRS_STAGE_MAIN_BASE_PASS].stage == DRS_STAGE_MAIN_BASE_PASS, "check");
static_assert(GDeferredRenderStageDescription[DRS_STAGE_POST_BASE_PASS].stage == DRS_STAGE_POST_BASE_PASS, "check");
static_assert(GDeferredRenderStageDescription[DRS_STAGE_DEFERRED_LIGHTING].stage == DRS_STAGE_DEFERRED_LIGHTING, "check");
static_assert(GDeferredRenderStageDescription[DRS_STAGE_FORWARD_TRANSPRANT].stage == DRS_STAGE_FORWARD_TRANSPRANT, "check");
static_assert(GDeferredRenderStageDescription[DRS_STAGE_FORWARD_OPAQUE].stage == DRS_STAGE_FORWARD_OPAQUE, "check");
static_assert(GDeferredRenderStageDescription[DRS_STATE_SKY].stage == DRS_STATE_SKY, "check");
static_assert(GDeferredRenderStageDescription[DRS_STATE_POSTPROCESS_RESULT].stage == DRS_STATE_POSTPROCESS_RESULT, "check");
static_assert(GDeferredRenderStageDescription[DRS_STATE_DEBUG_OBJECT].stage == DRS_STATE_DEBUG_OBJECT, "check");
static_assert(GDeferredRenderStageDescription[DRS_STATE_FOREGROUND].stage == DRS_STATE_FOREGROUND, "check");

static_assert(ARRAY_SIZE(GDeferredRenderDebugDescription) == DRD_COUNT, "check");

namespace
{
	// Must match Product/Shaders/shading/tiled_deferred.comp bindings
	enum TiledDeferredBinding : uint32_t
	{
		TILED_BIND_CAMERA              = 0u,
		TILED_BIND_GLOBAL              = 1u,
		TILED_BIND_PARAMS              = 2u,
		TILED_BIND_GBUFFER0            = 3u,
		// slot 4 reserved (gbuffer1 not read by tiled deferred)
		TILED_BIND_GBUFFER2            = 5u,
		TILED_BIND_GBUFFER3            = 6u,
		TILED_BIND_GBUFFER4            = 7u,
		TILED_BIND_SHADOW_MASK         = 8u,
		TILED_BIND_GI_MASK             = 9u,
		TILED_BIND_AO_MASK             = 10u,
		TILED_BIND_SCATTERING_MASK     = 11u,
		TILED_BIND_SSR_MASK            = 12u,
		TILED_BIND_DIFFUSE_IRRADIANCE  = 13u,
		TILED_BIND_SPECULAR_IRRADIANCE = 14u,
		TILED_BIND_INTEGRATE_BRDF      = 15u,
		TILED_BIND_SHADOW_ATLAS_TEX    = 16u,
		TILED_BIND_LTC1_TEX            = 17u,
		TILED_BIND_LTC2_TEX            = 18u,
		TILED_BIND_LIGHT_DATA          = 19u,
		TILED_BIND_SHADOW_ATLAS_DATA   = 20u,
		TILED_BIND_OUT_SCENE_COLOR     = 21u,
		TILED_BIND_OUT_SURFACE_COLOR   = 22u,
		TILED_BIND_LIGHT_CULL_DATA     = 23u,
	};
}

KDeferredRenderer::KDeferredRenderer()
	: m_Camera(nullptr)
	, m_DebugOption(DRD_NONE)
{
}

KDeferredRenderer::~KDeferredRenderer()
{
}

void KDeferredRenderer::Resize(uint32_t width, uint32_t height)
{
	RecreateRenderPass(width, height);
	RecreatePipeline();
}

void KDeferredRenderer::Init(const KCamera* camera, uint32_t width, uint32_t height)
{
	UnInit();

	IKRenderDevice* renderDevice = KRenderGlobal::RenderDevice;

	for (uint32_t i = 0; i < DRS_STAGE_COUNT; ++i)
	{
		m_DrawStatsStages[i] = KRenderGlobal::Statistics.RegisterDrawStatsStage(GDeferredRenderStageDescription[i].debugMarker);
	}

	KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "shading/quad.vert", m_QuadVS, KRenderGlobal::EnableAsyncShaderCompile);
	KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "shading/deferred.frag", m_DeferredLightingFS, KRenderGlobal::EnableAsyncShaderCompile);
	KShaderCompileEnvironment historyEnv;
	historyEnv.macros.push_back({ "DEFERRED_WRITE_REFLECTION_HISTORY", "1" });
	KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "shading/deferred.frag", historyEnv, m_DeferredLightingHistoryFS, KRenderGlobal::EnableAsyncShaderCompile);
	KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "shading/draw.frag", m_SceneColorDrawFS, KRenderGlobal::EnableAsyncShaderCompile);
	
	renderDevice->CreateRenderTarget(m_FinalTarget);
	if (renderDevice->CreateRenderTarget(m_EmptyGIMask))
	{
		m_EmptyGIMask->InitFromStorage(1, 1, 1, PF_R16G16B16A16_FLOAT);
		m_EmptyGIMask->GetFrameBuffer()->SetDebugName("EmptyGIMask");
	}

	RecreateRenderPass(width, height);
	RecreatePipeline();

	m_Camera = camera;
}

void KDeferredRenderer::UnInit()
{
	m_QuadVS.Release();
	m_DeferredLightingFS.Release();
	m_DeferredLightingHistoryFS.Release();
	m_SceneColorDrawFS.Release();

	SAFE_UNINIT(m_FinalTarget);
	SAFE_UNINIT(m_EmptyGIMask);
	SAFE_UNINIT(m_LightingPipeline);
	SAFE_UNINIT(m_LightingHistoryPipeline);
	SAFE_UNINIT(m_TiledLightingPipeline);
	SAFE_UNINIT(m_TiledLightingHistoryPipeline);
	SAFE_UNINIT(m_LightingHistoryPass);
	SAFE_UNINIT(m_DrawSceneColorPipeline);
	SAFE_UNINIT(m_DrawProcessResultPipeline);
	SAFE_UNINIT(m_DrawFinalPipeline);
	m_BoundProcessResultTarget.reset();
	m_BoundGIMask.reset();
	m_TiledBoundGIMask.reset();

	SAFE_UNINIT(m_EmptyAORenderPass);
	SAFE_UNINIT(m_ClearTemporalReactivePass);
	SAFE_UNINIT(m_StableDebugPass);
	SAFE_UNINIT(m_StableForegroundPass);

	for (uint32_t i = 0; i < DRS_STAGE_COUNT; ++i)
	{
		SAFE_UNINIT(m_RenderPass[i]);
		m_RenderCallFuncs[i].clear();
	}
	m_Camera = nullptr;
}

void KDeferredRenderer::AddCallFunc(DeferredRenderStage stage, RenderPassCallFuncType* func)
{
	auto it = std::find(m_RenderCallFuncs[stage].begin(), m_RenderCallFuncs[stage].end(), func);
	if (it == m_RenderCallFuncs[stage].end())
	{
		m_RenderCallFuncs[stage].push_back(func);
	}
}

void KDeferredRenderer::RemoveCallFunc(DeferredRenderStage stage, RenderPassCallFuncType* func)
{
	auto it = std::find(m_RenderCallFuncs[stage].begin(), m_RenderCallFuncs[stage].end(), func);
	if (it != m_RenderCallFuncs[stage].end())
	{
		m_RenderCallFuncs[stage].erase(it);
	}
}

void KDeferredRenderer::RecreateRenderPass(uint32_t width, uint32_t height)
{
	m_Width = std::max<uint32_t>(width, 1u);
	m_Height = std::max<uint32_t>(height, 1u);

	m_FinalTarget->UnInit();
	m_FinalTarget->InitFromColor(width, height, 1, 1, PF_R16G16B16A16_FLOAT);
	m_FinalTarget->GetFrameBuffer()->SetDebugName("FinalTarget");

	auto EnsureRenderPass = [](IKRenderPassPtr& renderPass)
	{
		if (renderPass) renderPass->UnInit();
		else ASSERT_RESULT(KRenderGlobal::RenderDevice->CreateRenderPass(renderPass));
	};

	EnsureRenderPass(m_EmptyAORenderPass);
	m_EmptyAORenderPass->SetColorAttachment(0, KRenderGlobal::GBuffer.GetAOTarget()->GetFrameBuffer());
	m_EmptyAORenderPass->SetOpColor(0, LO_CLEAR, SO_STORE);
	m_EmptyAORenderPass->SetClearColor(0, { 1.0f, 1.0f, 1.0f, 1.0f });
	ASSERT_RESULT(m_EmptyAORenderPass->Init());

	for (uint32_t idx = 0; idx < DRS_STAGE_COUNT; ++idx)
	{
		IKRenderPassPtr& renderPass = m_RenderPass[idx];
		EnsureRenderPass(renderPass);

		if (idx == DRS_STAGE_MAIN_BASE_PASS || idx == DRS_STAGE_POST_BASE_PASS)
		{
			LoadOperation loadOp = (idx == DRS_STAGE_MAIN_BASE_PASS) ? LO_CLEAR : LO_LOAD;
			for (uint32_t gbuffer = GBUFFER_TARGET0; gbuffer < GBUFFER_TARGET_COUNT; ++gbuffer)
			{
				renderPass->SetColorAttachment(gbuffer, KRenderGlobal::GBuffer.GetGBufferTarget((GBufferTarget)gbuffer)->GetFrameBuffer());
				renderPass->SetOpColor(gbuffer, loadOp, SO_STORE);
				// GBUFFER_TARGET0.w 存线性深度；清为 1.0（远平面）且法线保持 0，避免天空被误解码为近平面。
				renderPass->SetClearColor(gbuffer, { 0.0f, 0.0f, 0.0f, gbuffer == GBUFFER_TARGET0 ? 1.0f : 0.0f });
			}

			renderPass->SetDepthStencilAttachment(KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer());
			renderPass->SetClearDepthStencil({ 1.0f, 0 });
			renderPass->SetOpDepthStencil(loadOp, SO_STORE, loadOp, SO_STORE);
			ASSERT_RESULT(renderPass->Init());
		}

		if (idx == DRS_STAGE_DEFERRED_LIGHTING)
		{
			EnsureRenderPass(m_LightingHistoryPass);
			for (const auto& lightingPass : { renderPass, m_LightingHistoryPass })
			{
				lightingPass->SetColorAttachment(0, KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer());
				lightingPass->SetOpColor(0, LO_CLEAR, SO_STORE);
				lightingPass->SetClearColor(0, { 0.0f, 0.0f, 0.0f, 0.0f });
			}
			m_LightingHistoryPass->SetColorAttachment(1, KRenderGlobal::GBuffer.GetReflectionHistoryColor()->GetFrameBuffer());
			m_LightingHistoryPass->SetOpColor(1, LO_CLEAR, SO_STORE);
			m_LightingHistoryPass->SetClearColor(1, { 0.0f, 0.0f, 0.0f, 0.0f });
			ASSERT_RESULT(renderPass->Init());
			ASSERT_RESULT(m_LightingHistoryPass->Init());
		}

		if (idx == DRS_STAGE_FORWARD_OPAQUE)
		{
			renderPass->SetColorAttachment(0, KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer());
			renderPass->SetOpColor(0, LO_LOAD, SO_STORE);
			renderPass->SetDepthStencilAttachment(KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer());
			renderPass->SetOpDepthStencil(LO_LOAD, SO_STORE, LO_LOAD, SO_STORE);
			ASSERT_RESULT(renderPass->Init());
		}

		if (idx == DRS_STAGE_FORWARD_TRANSPRANT)
		{
			renderPass->SetColorAttachment(0, KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer());
			renderPass->SetOpColor(0, LO_LOAD, SO_STORE);
			renderPass->SetColorAttachment(1, KRenderGlobal::GBuffer.GetTemporalReactive()->GetFrameBuffer());
			renderPass->SetOpColor(1, LO_LOAD, SO_STORE);
			renderPass->SetDepthStencilAttachment(KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer());
			renderPass->SetOpDepthStencil(LO_LOAD, SO_STORE, LO_LOAD, SO_STORE);
			ASSERT_RESULT(renderPass->Init());
		}

		if (idx == DRS_STATE_COPY_OPAQUE_COLOR)
		{
			renderPass->SetColorAttachment(0, KRenderGlobal::GBuffer.GetOpaqueColorCopy()->GetFrameBuffer());
			renderPass->SetOpColor(0, LO_CLEAR, SO_STORE);
			renderPass->SetClearColor(0, { 0.0f, 0.0f, 0.0f, 0.0f });
			ASSERT_RESULT(renderPass->Init());
		}

		if (idx == DRS_STATE_SKY)
		{
			renderPass->SetColorAttachment(0, KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer());
			renderPass->SetOpColor(0, LO_LOAD, SO_STORE);
			renderPass->SetDepthStencilAttachment(KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer());
			renderPass->SetOpDepthStencil(LO_LOAD, SO_STORE, LO_LOAD, SO_STORE);
			ASSERT_RESULT(renderPass->Init());
		}

		if (idx == DRS_STATE_POSTPROCESS_RESULT)
		{
			renderPass->SetColorAttachment(0, m_FinalTarget->GetFrameBuffer());
			renderPass->SetOpColor(0, LO_CLEAR, SO_STORE);
			renderPass->SetClearColor(0, { 0.0f, 0.0f, 0.0f, 0.0f });
			ASSERT_RESULT(renderPass->Init());
		}

		if (idx == DRS_STATE_DEBUG_OBJECT)
		{
			renderPass->SetColorAttachment(0, m_FinalTarget->GetFrameBuffer());
			renderPass->SetOpColor(0, LO_LOAD, SO_STORE);
			renderPass->SetDepthStencilAttachment(KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer());
			renderPass->SetOpDepthStencil(LO_LOAD, SO_STORE, LO_LOAD, SO_STORE);
			ASSERT_RESULT(renderPass->Init());
		}

		if (idx == DRS_STATE_FOREGROUND)
		{
			renderPass->SetColorAttachment(0, m_FinalTarget->GetFrameBuffer());
			renderPass->SetOpColor(0, LO_LOAD, SO_STORE);
			renderPass->SetDepthStencilAttachment(KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer());
			renderPass->SetClearDepthStencil({ 1.0f, 0 });
			renderPass->SetOpDepthStencil(LO_CLEAR, SO_STORE, LO_CLEAR, SO_STORE);
			ASSERT_RESULT(renderPass->Init());
		}
	}
	EnsureRenderPass(m_ClearTemporalReactivePass);
	m_ClearTemporalReactivePass->SetColorAttachment(0, KRenderGlobal::GBuffer.GetTemporalReactive()->GetFrameBuffer());
	m_ClearTemporalReactivePass->SetOpColor(0, LO_CLEAR, SO_STORE);
	m_ClearTemporalReactivePass->SetClearColor(0, { 0.0f, 0.0f, 0.0f, 0.0f });
	ASSERT_RESULT(m_ClearTemporalReactivePass->Init());
}

void KDeferredRenderer::BindOverlayDepth(const IKRenderTargetPtr& target)
{
	for (auto* pass : { &m_StableDebugPass, &m_StableForegroundPass })
	{
		if (*pass) (*pass)->UnInit();
		if (!target) continue;
		if (!*pass) ASSERT_RESULT(KRenderGlobal::RenderDevice->CreateRenderPass(*pass));
		(*pass)->SetColorAttachment(0, m_FinalTarget->GetFrameBuffer());
		(*pass)->SetOpColor(0, LO_LOAD, SO_STORE);
		(*pass)->SetDepthStencilAttachment(target->GetFrameBuffer());
		(*pass)->SetClearDepthStencil({ 1.0f, 0 });
		const auto op = pass == &m_StableForegroundPass ? LO_CLEAR : LO_LOAD;
		(*pass)->SetOpDepthStencil(op, SO_STORE, op, SO_STORE);
		ASSERT_RESULT((*pass)->Init());
	}
}

void KDeferredRenderer::RecreatePipeline()
{
	auto EnsurePipeline = [](IKPipelinePtr& pipeline)
	{
		if (pipeline) pipeline->UnInit();
		else ASSERT_RESULT(KRenderGlobal::RenderDevice->CreatePipeline(pipeline));
	};

	auto SetupLightingPipeline = [&](IKPipelinePtr& pipeline, const KShaderRef& fragmentShader, const char* name)
	{
		EnsurePipeline(pipeline);
		pipeline->SetVertexBinding(KRenderGlobal::QuadDataProvider.GetVertexFormat(), KRenderGlobal::QuadDataProvider.GetVertexFormatArraySize());
		pipeline->SetShader(ST_VERTEX, *m_QuadVS);
		pipeline->SetShader(ST_FRAGMENT, *fragmentShader);

		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetBlendEnable(false);
		pipeline->SetCullMode(CM_NONE);
		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetColorWrite(true, true, true, true);
		pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

		IKUniformBufferPtr voxelSVOBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VOXEL);
		pipeline->SetConstantBuffer(CBT_VOXEL, ST_VERTEX | ST_FRAGMENT, voxelSVOBuffer);

		IKUniformBufferPtr voxelClipmapBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VOXEL_CLIPMAP);
		pipeline->SetConstantBuffer(CBT_VOXEL_CLIPMAP, ST_VERTEX | ST_FRAGMENT, voxelClipmapBuffer);

		IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
		pipeline->SetConstantBuffer(CBT_CAMERA, ST_VERTEX | ST_FRAGMENT, cameraBuffer);

		IKUniformBufferPtr globalBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL);
		pipeline->SetConstantBuffer(CBT_GLOBAL, ST_VERTEX | ST_FRAGMENT, globalBuffer);

		pipeline->SetSampler(SHADER_BINDING_TEXTURE0,
			KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetSampler(),
			true);
		pipeline->SetSampler(SHADER_BINDING_TEXTURE1,
			KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetSampler(),
			true);
		pipeline->SetSampler(SHADER_BINDING_TEXTURE2,
			KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetSampler(),
			true);
		pipeline->SetSampler(SHADER_BINDING_TEXTURE3,
			KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetSampler(),
			true);
		pipeline->SetSampler(SHADER_BINDING_TEXTURE4,
			KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET4)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetSampler(),
			true);

		pipeline->SetSampler(SHADER_BINDING_TEXTURE5,
			KRenderGlobal::CascadedShadowMap.GetFinalMask()->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetSampler(),
			true);

		IKFrameBufferPtr giMaskFB = ResolveActiveGIMask(true);
		if (giMaskFB)
		{
			m_BoundGIMask = giMaskFB;
			pipeline->SetSampler(SHADER_BINDING_TEXTURE6,
				giMaskFB,
				KRenderGlobal::GBuffer.GetSampler(),
				true);
		}

		pipeline->SetSampler(SHADER_BINDING_TEXTURE7,
			KRenderGlobal::GBuffer.GetAOTarget()->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetSampler(),
			true);

		pipeline->SetSampler(SHADER_BINDING_TEXTURE8,
			KRenderGlobal::VolumetricFog.GetScatteringTarget()->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetSampler(),
			true);

		pipeline->SetSampler(SHADER_BINDING_TEXTURE9,
			KRenderGlobal::ScreenSpaceReflection.GetAOTarget()->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetSampler(),
			true);

		pipeline->SetSampler(SHADER_BINDING_TEXTURE10,
			KRenderGlobal::CubeMap.GetDiffuseIrradiance()->GetFrameBuffer(),
			KRenderGlobal::CubeMap.GetDiffuseIrradianceSampler(),
			true);

		pipeline->SetSampler(SHADER_BINDING_TEXTURE11,
			KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer(),
			KRenderGlobal::CubeMap.GetSpecularIrradianceSampler(),
			true);

		pipeline->SetSampler(SHADER_BINDING_TEXTURE12,
			KRenderGlobal::CubeMap.GetIntegrateBRDF()->GetFrameBuffer(),
			KRenderGlobal::CubeMap.GetIntegrateBRDFSampler(),
			true);

		if (KRenderGlobal::LightManager.IsInitialized())
		{
			pipeline->SetStorageBuffer(SBT_LIGHT_DATA, ST_FRAGMENT, KRenderGlobal::LightManager.GetLightDataBuffer());
			pipeline->SetStorageBuffer(SBT_SHADOW_ATLAS_DATA, ST_FRAGMENT, KRenderGlobal::LightManager.GetShadowAtlasDataBuffer());
			pipeline->SetStorageBuffer(SBT_CLUSTER_LIGHT_GRID, ST_FRAGMENT, KRenderGlobal::LightManager.GetClusterLightGridBuffer());
			pipeline->SetStorageBuffer(SBT_CLUSTER_LIGHT_INDICES, ST_FRAGMENT, KRenderGlobal::LightManager.GetClusterLightIndicesBuffer());
			pipeline->SetSampler(SHADER_BINDING_TEXTURE13,
				KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer(),
				KRenderGlobal::LightManager.GetShadowAtlasSampler(),
				true);
			if (KRenderGlobal::LightManager.GetLTC1Texture() && KRenderGlobal::LightManager.GetLTC2Texture())
			{
				pipeline->SetSampler(SHADER_BINDING_TEXTURE14,
					KRenderGlobal::LightManager.GetLTC1Texture()->GetFrameBuffer(),
					KRenderGlobal::LightManager.GetLTCSampler(),
					true);
				pipeline->SetSampler(SHADER_BINDING_TEXTURE15,
					KRenderGlobal::LightManager.GetLTC2Texture()->GetFrameBuffer(),
					KRenderGlobal::LightManager.GetLTCSampler(),
					true);
			}
		}

		pipeline->SetDebugName(name);
		pipeline->Init();
	};
	SetupLightingPipeline(m_LightingPipeline, m_DeferredLightingFS, "LightingPipeline");
	SetupLightingPipeline(m_LightingHistoryPipeline, m_DeferredLightingHistoryFS, "LightingHistoryPipeline");

	auto SetupTiledLightingPipeline = [&](IKComputePipelinePtr& pipeline, bool writeHistory, const char* name)
	{
		SAFE_UNINIT(pipeline);
		IKFrameBufferPtr giMaskFB = ResolveActiveGIMask(true);
		if (!KRenderGlobal::LightManager.IsInitialized() ||
			!KRenderGlobal::LightManager.GetShadowAtlasTarget() ||
			!KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer() ||
			!KRenderGlobal::LightManager.GetLTC1Texture() ||
			!KRenderGlobal::LightManager.GetLTC1Texture()->GetFrameBuffer() ||
			!KRenderGlobal::LightManager.GetLTC2Texture() ||
			!KRenderGlobal::LightManager.GetLTC2Texture()->GetFrameBuffer() ||
			!KRenderGlobal::LightManager.GetLightDataBuffer() ||
			!KRenderGlobal::LightManager.GetShadowAtlasDataBuffer() ||
			!KRenderGlobal::LightManager.GetLightCullDataBuffer() ||
			!giMaskFB)
		{
			return;
		}
		if (!KRenderGlobal::RenderDevice->CreateComputePipeline(pipeline))
		{
			return;
		}

		pipeline->BindUniformBuffer(TILED_BIND_CAMERA, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
		pipeline->BindUniformBuffer(TILED_BIND_GLOBAL, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL));
		pipeline->BindDynamicUniformBuffer(TILED_BIND_PARAMS);

		IKSamplerPtr gbufSampler = KRenderGlobal::GBuffer.GetSampler();
		pipeline->BindSampler(TILED_BIND_GBUFFER0, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(), gbufSampler, false);
		pipeline->BindSampler(TILED_BIND_GBUFFER2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2)->GetFrameBuffer(), gbufSampler, false);
		pipeline->BindSampler(TILED_BIND_GBUFFER3, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(), gbufSampler, false);
		pipeline->BindSampler(TILED_BIND_GBUFFER4, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET4)->GetFrameBuffer(), gbufSampler, false);
		pipeline->BindSampler(TILED_BIND_SHADOW_MASK, KRenderGlobal::CascadedShadowMap.GetFinalMask()->GetFrameBuffer(), gbufSampler, false);

		// GI mask, VolumetricFog scattering, and SSR targets can resize/recreate independently of DeferredRenderer -> dynamicWrite = true.
		m_TiledBoundGIMask = giMaskFB;
		pipeline->BindSampler(TILED_BIND_GI_MASK, giMaskFB, gbufSampler, true);
		pipeline->BindSampler(TILED_BIND_AO_MASK, KRenderGlobal::GBuffer.GetAOTarget()->GetFrameBuffer(), gbufSampler, false);
		pipeline->BindSampler(TILED_BIND_SCATTERING_MASK, KRenderGlobal::VolumetricFog.GetScatteringTarget()->GetFrameBuffer(), gbufSampler, true);
		pipeline->BindSampler(TILED_BIND_SSR_MASK, KRenderGlobal::ScreenSpaceReflection.GetAOTarget()->GetFrameBuffer(), gbufSampler, true);

		pipeline->BindSampler(TILED_BIND_DIFFUSE_IRRADIANCE, KRenderGlobal::CubeMap.GetDiffuseIrradiance()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetDiffuseIrradianceSampler(), false);
		pipeline->BindSampler(TILED_BIND_SPECULAR_IRRADIANCE, KRenderGlobal::CubeMap.GetSpecularIrradiance()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetSpecularIrradianceSampler(), false);
		pipeline->BindSampler(TILED_BIND_INTEGRATE_BRDF, KRenderGlobal::CubeMap.GetIntegrateBRDF()->GetFrameBuffer(), KRenderGlobal::CubeMap.GetIntegrateBRDFSampler(), false);

		pipeline->BindSampler(TILED_BIND_SHADOW_ATLAS_TEX, KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer(), KRenderGlobal::LightManager.GetShadowAtlasSampler(), true);
		pipeline->BindSampler(TILED_BIND_LTC1_TEX, KRenderGlobal::LightManager.GetLTC1Texture()->GetFrameBuffer(), KRenderGlobal::LightManager.GetLTCSampler(), false);
		pipeline->BindSampler(TILED_BIND_LTC2_TEX, KRenderGlobal::LightManager.GetLTC2Texture()->GetFrameBuffer(), KRenderGlobal::LightManager.GetLTCSampler(), false);

		// LightDataBuffer, LightCullDataBuffer, and ShadowAtlasDataBuffer use persistent = false (RecordUpload), so dynamicWrite = true is required.
		pipeline->BindStorageBuffer(TILED_BIND_LIGHT_DATA, KRenderGlobal::LightManager.GetLightDataBuffer(), COMPUTE_RESOURCE_IN, true);
		pipeline->BindStorageBuffer(TILED_BIND_SHADOW_ATLAS_DATA, KRenderGlobal::LightManager.GetShadowAtlasDataBuffer(), COMPUTE_RESOURCE_IN, true);
		pipeline->BindStorageBuffer(TILED_BIND_LIGHT_CULL_DATA, KRenderGlobal::LightManager.GetLightCullDataBuffer(), COMPUTE_RESOURCE_IN, true);

		pipeline->BindStorageImage(TILED_BIND_OUT_SCENE_COLOR, KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
		if (writeHistory)
		{
			pipeline->BindStorageImage(TILED_BIND_OUT_SURFACE_COLOR, KRenderGlobal::GBuffer.GetReflectionHistoryColor()->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
		}

		KShaderCompileEnvironment env;
		env.macros.push_back({ "TILED_GROUP_X", std::to_string(TILED_TILE_SIZE_X) });
		env.macros.push_back({ "TILED_GROUP_Y", std::to_string(TILED_TILE_SIZE_Y) });
		if (writeHistory)
		{
			env.macros.push_back({ "DEFERRED_WRITE_REFLECTION_HISTORY", "1" });
		}
		KRenderDeviceProperties* devProps = nullptr;
		if (KRenderGlobal::RenderDevice->QueryProperty(&devProps) && devProps && devProps->computeSubgroupReduction)
		{
			env.macros.push_back({ "TILED_ENABLE_SUBGROUPS", "1" });
		}
		pipeline->SetDebugName(name);
		// Compile synchronously so IsTiledDeferredReady() guarantees a valid compiled pipeline with clean fragment fallback on error.
		if (!pipeline->Init("shading/tiled_deferred.comp", env, false))
		{
			KG_LOGW(LM_RENDER, "Failed to initialize %s; falling back to fragment deferred lighting.", name);
			SAFE_UNINIT(pipeline);
		}
	};
	SetupTiledLightingPipeline(m_TiledLightingPipeline, false, "TiledLightingPipeline");
	SetupTiledLightingPipeline(m_TiledLightingHistoryPipeline, true, "TiledLightingHistoryPipeline");

	{
		EnsurePipeline(m_DrawFinalPipeline);
		IKPipelinePtr& pipeline = m_DrawFinalPipeline;

		pipeline->SetVertexBinding(KRenderGlobal::QuadDataProvider.GetVertexFormat(), KRenderGlobal::QuadDataProvider.GetVertexFormatArraySize());
		pipeline->SetShader(ST_VERTEX, *m_QuadVS);
		pipeline->SetShader(ST_FRAGMENT, *m_SceneColorDrawFS);

		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetBlendEnable(false);
		pipeline->SetCullMode(CM_NONE);
		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetColorWrite(true, true, true, true);
		pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

		pipeline->SetSampler(SHADER_BINDING_TEXTURE0, m_FinalTarget->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);
	
		pipeline->SetDebugName("DrawFinalPipeline");
		pipeline->Init();
	}

	{
		EnsurePipeline(m_DrawProcessResultPipeline);
		IKPipelinePtr& pipeline = m_DrawProcessResultPipeline;

		pipeline->SetVertexBinding(KRenderGlobal::QuadDataProvider.GetVertexFormat(), KRenderGlobal::QuadDataProvider.GetVertexFormatArraySize());
		pipeline->SetShader(ST_VERTEX, *m_QuadVS);
		pipeline->SetShader(ST_FRAGMENT, *m_SceneColorDrawFS);

		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetBlendEnable(false);
		pipeline->SetCullMode(CM_NONE);
		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetColorWrite(true, true, true, true);
		pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

		// TODO PostProcessMgr
		IKRenderTargetPtr processResult = KRenderGlobal::HDRPostProcess.IsReady()
			? KRenderGlobal::HDRPostProcess.GetFinal()
			: KRenderGlobal::DepthOfField.GetFinal();
		m_BoundProcessResultTarget = processResult ? processResult->GetFrameBuffer() : nullptr;
		if (m_BoundProcessResultTarget)
		{
			pipeline->SetSampler(SHADER_BINDING_TEXTURE0, m_BoundProcessResultTarget, KRenderGlobal::GBuffer.GetSampler(), true);
		}

		pipeline->SetDebugName("DrawProcessResultPipeline");
		pipeline->Init();
	}

	{
		EnsurePipeline(m_DrawSceneColorPipeline);
		IKPipelinePtr& pipeline = m_DrawSceneColorPipeline;

		pipeline->SetVertexBinding(KRenderGlobal::QuadDataProvider.GetVertexFormat(), KRenderGlobal::QuadDataProvider.GetVertexFormatArraySize());
		pipeline->SetShader(ST_VERTEX, *m_QuadVS);
		pipeline->SetShader(ST_FRAGMENT, *m_SceneColorDrawFS);

		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetBlendEnable(false);
		pipeline->SetCullMode(CM_NONE);
		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetColorWrite(true, true, true, true);
		pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

		pipeline->SetSampler(SHADER_BINDING_TEXTURE0, KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);

		pipeline->SetDebugName("DrawSceneColorPipeline");
		pipeline->Init();
	}
}

void KDeferredRenderer::BuildMaterialSubMeshInstance(DeferredRenderStage renderStage, const std::vector<IKEntity*>& cullRes, std::vector<KMaterialSubMeshInstance>& instances, const KMeshLODView* lodView)
{
	if (renderStage == DRS_STAGE_MAIN_BASE_PASS)
	{
		KRenderUtil::CalculateInstancesByMaterial(cullRes, instances, lodView);
	}
	else if(renderStage == DRS_STAGE_FORWARD_TRANSPRANT)
	{
		KMaterialSubMeshInstanceCompareFunction comp = [this](const KMaterialSubMeshInstance& lhs, const KMaterialSubMeshInstance& rhs) ->bool
		{
			const glm::vec3& cameraPos = m_Camera->GetPosition();
			const glm::vec3& cameraForward = m_Camera->GetForward();

			assert(lhs.instanceData.size() == 1 && rhs.instanceData.size() == 1);
			const glm::vec3 lhsPos = glm::vec3(lhs.instanceData[0].ROW0[3], lhs.instanceData[0].ROW1[3], lhs.instanceData[0].ROW2[3]);
			const glm::vec3 rhsPos = glm::vec3(rhs.instanceData[0].ROW0[3], rhs.instanceData[0].ROW1[3], rhs.instanceData[0].ROW2[3]);

			const float lhsDis = glm::dot(lhsPos - cameraPos, cameraForward);
			const float rhsDis = glm::dot(rhsPos - cameraPos, cameraForward);

			return lhsDis > rhsDis;
		};

		KRenderUtil::GetInstances(cullRes, instances, RENDER_STAGE_TRANSPRANT, comp);
	}
}

void KDeferredRenderer::PopulateRenderCommand(DeferredRenderStage deferredRenderStage, const std::vector<IKEntity*>& cullRes, KRenderCommandList& renderCommands, const KMeshLODView* lodView)
{
	RenderStage renderStage = GDeferredRenderStageDescription[deferredRenderStage].renderStage;
	RenderStage instanceRenderStage = GDeferredRenderStageDescription[deferredRenderStage].instanceRenderStage;

	renderCommands.clear();

	std::vector<KMaterialSubMeshInstance> subMeshInstances;
	BuildMaterialSubMeshInstance(deferredRenderStage, cullRes, subMeshInstances, lodView);
	renderCommands.reserve(subMeshInstances.size());

	for (KMaterialSubMeshInstance& subMeshInstance : subMeshInstances)
	{
		const std::vector<KVertexDefinition::INSTANCE_DATA_MATRIX4F>& instances = subMeshInstance.instanceData;

		ASSERT_RESULT(!instances.empty());

		if (instanceRenderStage != RENDER_STAGE_UNKNOWN && instances.size() > 1)
		{
			KRenderCommand command;
			if (!subMeshInstance.materialSubMesh->GetRenderCommand(instanceRenderStage, command, subMeshInstance.lodLevel))
			{
				continue;
			}

			if (!KRenderUtil::AssignShadingParameter(command, subMeshInstance.materialSubMesh->GetMaterial()))
			{
				continue;
			}

			if (deferredRenderStage == DRS_STAGE_MAIN_BASE_PASS || deferredRenderStage == DRS_STAGE_POST_BASE_PASS)
			{
				KVirtualTexture* virtualTexture = nullptr;
				if (command.textureBinding->GetIsVirtualTexture(m_CurrentVirtualFeedbackTargetBinding))
				{
					virtualTexture = (KVirtualTexture*)command.textureBinding->GetVirtualTextureSoul(m_CurrentVirtualFeedbackTargetBinding);
				}
				if (virtualTexture && !KRenderUtil::AssignVirtualFeedbackParameter(command, m_CurrentVirtualFeedbackTargetBinding, virtualTexture))
				{
					continue;
				}
			}

			std::vector<KInstanceBufferManager::AllocResultBlock> allocRes;
			ASSERT_RESULT(KRenderGlobal::InstanceBufferManager.GetVertexSize() == sizeof(instances[0]));
			if (!KInteger::FitsUInt32(instances.size())) continue;
			ASSERT_RESULT(KRenderGlobal::InstanceBufferManager.Alloc(static_cast<uint32_t>(instances.size()), instances.data(), allocRes));

			command.instanceDraw = true;
			command.instanceUsages.resize(allocRes.size());
			for (size_t i = 0; i < allocRes.size(); ++i)
			{
				KInstanceBufferUsage& usage = command.instanceUsages[i];
				KInstanceBufferManager::AllocResultBlock& allocResult = allocRes[i];
				usage.buffer = allocResult.buffer;
				usage.start = allocResult.start;
				usage.count = allocResult.count;
				usage.offset = allocResult.offset;
			}

			KRenderUtil::AssignRenderStageBinding(command, instanceRenderStage, m_DebugOption);
			command.pipeline->GetHandle(m_RenderPass[deferredRenderStage], command.pipelineHandle);

			if (command.Complete())
			{
				renderCommands.push_back(std::move(command));
			}
		}
		else
		{
			KRenderCommand baseCommand;
			if (!subMeshInstance.materialSubMesh->GetRenderCommand(renderStage, baseCommand, subMeshInstance.lodLevel))
			{
				continue;
			}

			if (!KRenderUtil::AssignShadingParameter(baseCommand, subMeshInstance.materialSubMesh->GetMaterial()))
			{
				continue;
			}

			if (deferredRenderStage == DRS_STAGE_MAIN_BASE_PASS || deferredRenderStage == DRS_STAGE_POST_BASE_PASS)
			{
				KVirtualTexture* virtualTexture = nullptr;
				if (baseCommand.textureBinding->GetIsVirtualTexture(m_CurrentVirtualFeedbackTargetBinding))
				{
					virtualTexture = (KVirtualTexture*)baseCommand.textureBinding->GetVirtualTextureSoul(m_CurrentVirtualFeedbackTargetBinding);
				}
				if (virtualTexture && !KRenderUtil::AssignVirtualFeedbackParameter(baseCommand, m_CurrentVirtualFeedbackTargetBinding, virtualTexture))
				{
					KG_LOGE(LM_RENDER, "Has virtualTexture but can't AssignVirtualFeedbackParameter");
					continue;
				}
			}

			for (size_t idx = 0; idx < instances.size(); ++idx)
			{
				KRenderCommand command = (idx + 1 == instances.size()) ? std::move(baseCommand) : baseCommand;

				const KVertexDefinition::INSTANCE_DATA_MATRIX4F& instance = instances[idx];

				KConstantDefinition::OBJECT objectData;
				objectData.MODEL = glm::transpose(glm::mat4(instance.ROW0, instance.ROW1, instance.ROW2, glm::vec4(0, 0, 0, 1)));
				objectData.PRVE_MODEL = glm::transpose(glm::mat4(instance.PREV_ROW0, instance.PREV_ROW1, instance.PREV_ROW2, glm::vec4(0, 0, 0, 1)));

				KDynamicConstantBufferUsage objectUsage;
				objectUsage.binding = SHADER_BINDING_OBJECT;
				objectUsage.range = sizeof(objectData);
				KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

				command.dynamicConstantUsages.push_back(objectUsage);

				KRenderUtil::AssignRenderStageBinding(command, renderStage, m_DebugOption);
				command.pipeline->GetHandle(m_RenderPass[deferredRenderStage], command.pipelineHandle);

				if (command.Complete())
				{
					renderCommands.push_back(std::move(command));
				}
			}
		}
	}
}

void KDeferredRenderer::ExecuteRenderPass(KRHICommandList& commandList, DeferredRenderStage deferredRenderStage, const std::vector<IKEntity*>& cullRes, const KMeshLODView* lodView, bool gpuScene)
{
	IKRenderPassPtr renderPass = m_RenderPass[deferredRenderStage];

	const char* debugMarker = GDeferredRenderStageDescription[deferredRenderStage].debugMarker;
	commandList.BeginDebugMarker(debugMarker, glm::vec4(1));

	KRenderCommandList renderCmdList;
	if (gpuScene)
	{
		KRenderGlobal::GPUScene.AppendBasePassCommands(renderPass, renderCmdList);
	}
	else
	{
		PopulateRenderCommand(deferredRenderStage, cullRes, renderCmdList, lodView);
	}

	if (renderCmdList.empty() &&
		m_RenderCallFuncs[deferredRenderStage].empty() &&
		deferredRenderStage != DRS_STAGE_MAIN_BASE_PASS)
	{
		commandList.EndDebugMarker();
		return;
	}

	bool allowMultithread = GDeferredRenderStageDescription[deferredRenderStage].allowMultithread;
	if (allowMultithread && KRenderGlobal::EnableMultithreadRender)
	{
		commandList.BeginRenderPass(renderPass, SUBPASS_CONTENTS_SECONDARY, m_DrawStatsStages[deferredRenderStage]);

		uint32_t threadNum = commandList.GetThreadPoolSize();

		uint32_t commandEachThread = (uint32_t)renderCmdList.size() / threadNum;
		uint32_t currentCommandIndex = 0;
		uint32_t currentCommandCount = commandEachThread + renderCmdList.size() % threadNum;

		for (auto it = renderCmdList.begin(); it != renderCmdList.end(); ++it)
		{
			KRenderCommand& command = *it;
			ASSERT_RESULT(command.pipeline->GetHandle(renderPass, command.pipelineHandle));
		}

		threadNum = (commandEachThread > 0) ? threadNum : 1;

		commandList.BeginThreadedRender(threadNum, renderPass, std::move(renderCmdList));
		for (uint32_t threadIndex = 0; threadIndex < threadNum; ++threadIndex)
		{
			commandList.SetThreadedRenderJob(threadIndex, [this, deferredRenderStage, currentCommandIndex, currentCommandCount, threadIndex](KRHICommandList& commandList, IKCommandBufferPtr commandBuffer, IKRenderPassPtr renderPass, KRenderCommandList& renderCmdList)
			{
				commandBuffer->SetViewport(renderPass->GetViewPort());

				for (uint32_t idx = 0; idx < currentCommandCount; ++idx)
				{
					KRenderCommand& command = renderCmdList[currentCommandIndex + idx];
					command.threadIndex = (uint32_t)threadIndex;
					commandBuffer->Render(command);
				}

				if (threadIndex == 0)
				{
					KRHICommandList subCommandList;
					subCommandList.SetCommandBuffer(commandBuffer);
					subCommandList.SetImmediate(true);
					std::for_each(m_RenderCallFuncs[deferredRenderStage].begin(), m_RenderCallFuncs[deferredRenderStage].end(), [renderPass, &subCommandList](RenderPassCallFuncType* func)
					{
						(*func)(renderPass, subCommandList);
					});
				}
			});
			currentCommandIndex += currentCommandCount;
			currentCommandCount = commandEachThread;
		}
		commandList.EndThreadedRender();
	}
	else
	{
		commandList.BeginRenderPass(renderPass, SUBPASS_CONTENTS_INLINE, m_DrawStatsStages[deferredRenderStage]);
		commandList.SetViewport(renderPass->GetViewPort());
		for (KRenderCommand& command : renderCmdList)
		{
			IKPipelineHandlePtr handle = nullptr;
			if (command.pipeline->GetHandle(renderPass, handle))
			{
				commandList.Render(command);
			}
		}

		std::for_each(m_RenderCallFuncs[deferredRenderStage].begin(), m_RenderCallFuncs[deferredRenderStage].end(), [renderPass, &commandList](RenderPassCallFuncType* func)
		{
			(*func)(renderPass, commandList);
		});
	}

	commandList.EndRenderPass();
	commandList.EndDebugMarker();
}

void KDeferredRenderer::EmptyAO(KRHICommandList& commandList)
{
	commandList.BeginDebugMarker("EmptyAO", glm::vec4(1));
	commandList.BeginRenderPass(m_EmptyAORenderPass, SUBPASS_CONTENTS_INLINE);
	commandList.SetViewport(m_EmptyAORenderPass->GetViewPort());

	commandList.EndRenderPass();
	commandList.Transition(KRenderGlobal::GBuffer.GetAOTarget()->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_GENERAL);
	commandList.EndDebugMarker();
}

void KDeferredRenderer::Foreground(KRHICommandList& commandList, bool stableDepth)
{
	const auto renderPass = stableDepth ? m_StableForegroundPass : m_RenderPass[DRS_STATE_FOREGROUND];
	commandList.BeginDebugMarker(GDeferredRenderStageDescription[DRS_STATE_FOREGROUND].debugMarker, glm::vec4(1));
	commandList.BeginRenderPass(renderPass, SUBPASS_CONTENTS_INLINE, m_DrawStatsStages[DRS_STATE_FOREGROUND]);
	commandList.SetViewport(renderPass->GetViewPort());

	std::for_each(m_RenderCallFuncs[DRS_STATE_FOREGROUND].begin(), m_RenderCallFuncs[DRS_STATE_FOREGROUND].end(), [this, &commandList, renderPass](RenderPassCallFuncType* func)
	{
		(*func)(renderPass, commandList);
	});

	commandList.EndRenderPass();
	commandList.EndDebugMarker();
}

void KDeferredRenderer::SkyPass(KRHICommandList& commandList, bool mainView)
{
	commandList.BeginDebugMarker(GDeferredRenderStageDescription[DRS_STATE_SKY].debugMarker, glm::vec4(1));
	commandList.BeginRenderPass(m_RenderPass[DRS_STATE_SKY], SUBPASS_CONTENTS_INLINE, m_DrawStatsStages[DRS_STATE_SKY]);
	commandList.SetViewport(m_RenderPass[DRS_STATE_SKY]->GetViewPort());

	KRenderGlobal::SkyBox.Render(m_RenderPass[DRS_STATE_SKY], commandList);
	if (mainView && m_DebugOption == DRD_NONE)
	{
		KRenderGlobal::VolumetricCloud.Composite(m_RenderPass[DRS_STATE_SKY], commandList);
	}

	commandList.EndRenderPass();
	commandList.EndDebugMarker();
}

void KDeferredRenderer::PostProcessResult(KRHICommandList& commandList, IKRenderTargetPtr processResult)
{
	IKRenderTargetPtr activeResult = processResult ? processResult : KRenderGlobal::DepthOfField.GetFinal();
	IKFrameBufferPtr activeFB = activeResult ? activeResult->GetFrameBuffer() : nullptr;
	if (activeFB && activeFB != m_BoundProcessResultTarget)
	{
		m_BoundProcessResultTarget = activeFB;
		commandList.AddLowLevelRenderJob([pipeline = m_DrawProcessResultPipeline,
			target = activeFB,
			sampler = KRenderGlobal::GBuffer.GetSampler()](IKCommandBufferPtr)
		{
			if (pipeline) pipeline->SetSampler(SHADER_BINDING_TEXTURE0, target, sampler, true);
		});
	}

	commandList.Transition(KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);

	commandList.BeginDebugMarker(GDeferredRenderStageDescription[DRS_STATE_POSTPROCESS_RESULT].debugMarker, glm::vec4(1));
	commandList.BeginRenderPass(m_RenderPass[DRS_STATE_POSTPROCESS_RESULT], SUBPASS_CONTENTS_INLINE, m_DrawStatsStages[DRS_STATE_POSTPROCESS_RESULT]);
	commandList.SetViewport(m_RenderPass[DRS_STATE_POSTPROCESS_RESULT]->GetViewPort());

	KRenderCommand command;
	command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
	command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
	command.pipeline = m_DrawProcessResultPipeline;
	command.pipeline->GetHandle(m_RenderPass[DRS_STATE_POSTPROCESS_RESULT], command.pipelineHandle);
	command.indexDraw = true;
	commandList.Render(command);
	if (KRenderGlobal::Renderer.GetViewFrameState().taaActive)
		KRenderGlobal::TemporalAntiAliasing.DrawDiagnostics(m_RenderPass[DRS_STATE_POSTPROCESS_RESULT], commandList);

	commandList.EndRenderPass();
	commandList.EndDebugMarker();

	commandList.Transition(KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer(), PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_COLOR_ATTACHMENT);
}

void KDeferredRenderer::PrePass(KRHICommandList& commandList, const std::vector<IKEntity*>& cullRes)
{
}

void KDeferredRenderer::MainBasePass(KRHICommandList& commandList, const std::vector<IKEntity*>& cullRes, const KMeshLODView& lodView, bool gpuScene)
{
	ExecuteRenderPass(commandList, DRS_STAGE_MAIN_BASE_PASS, cullRes, &lodView, gpuScene);
}

void KDeferredRenderer::PostBasePass(KRHICommandList& commandList)
{
	ExecuteRenderPass(commandList, DRS_STAGE_POST_BASE_PASS, {});
}

void KDeferredRenderer::ForwardOpaque(KRHICommandList& commandList, const std::vector<IKEntity*>& cullRes)
{
	ExecuteRenderPass(commandList, DRS_STAGE_FORWARD_OPAQUE, cullRes);
}

void KDeferredRenderer::CopyOpaqueColor(KRHICommandList& commandList)
{
	{
		commandList.BeginDebugMarker(GDeferredRenderStageDescription[DRS_STATE_COPY_OPAQUE_COLOR].debugMarker, glm::vec4(1));

		commandList.Transition(KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
		commandList.BeginRenderPass(m_RenderPass[DRS_STATE_COPY_OPAQUE_COLOR], SUBPASS_CONTENTS_INLINE, m_DrawStatsStages[DRS_STATE_COPY_OPAQUE_COLOR]);
		commandList.SetViewport(m_RenderPass[DRS_STATE_COPY_OPAQUE_COLOR]->GetViewPort());

		KRenderCommand command;
		command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
		command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
		command.pipeline = m_DrawSceneColorPipeline;
		command.pipeline->GetHandle(m_RenderPass[DRS_STATE_COPY_OPAQUE_COLOR], command.pipelineHandle);
		command.indexDraw = true;
		commandList.Render(command);

		commandList.EndRenderPass();
		commandList.Transition(KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer(), PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_COLOR_ATTACHMENT);
		commandList.EndDebugMarker();
	}
}

void KDeferredRenderer::ForwardTransprant(KRHICommandList& commandList, const std::vector<IKEntity*>& cullRes, bool hasTransparentEntities)
{
	commandList.BeginDebugMarker("ClearTemporalReactive", glm::vec4(1));
	commandList.BeginRenderPass(m_ClearTemporalReactivePass, SUBPASS_CONTENTS_INLINE);
	commandList.EndRenderPass();
	commandList.Transition(KRenderGlobal::GBuffer.GetTemporalReactive()->GetFrameBuffer(),
		PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT,
		IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_COLOR_ATTACHMENT);
	commandList.EndDebugMarker();

	if (!hasTransparentEntities && m_RenderCallFuncs[DRS_STAGE_FORWARD_TRANSPRANT].empty())
	{
		return;
	}

	if (KRenderGlobal::EnablePeeling)
	{
		KScopedDrawStatsStage statsStage(commandList, m_DrawStatsStages[DRS_STAGE_FORWARD_TRANSPRANT]);
		if (KRenderGlobal::DepthPeelingMethod == KRenderGlobal::NORMAL_DEPTH_PEELING)
		{
			KRenderGlobal::DepthPeeling.Execute(commandList, cullRes);
		}
		else if (KRenderGlobal::DepthPeelingMethod == KRenderGlobal::ABUFFER_DEPTH_PEELING)
		{
			IKRenderPassPtr renderPass = m_RenderPass[DRS_STAGE_FORWARD_TRANSPRANT];
			KRenderGlobal::ABufferDepthPeeling.Execute(commandList, renderPass, cullRes);
		}
	}
	else
	{
		ExecuteRenderPass(commandList, DRS_STAGE_FORWARD_TRANSPRANT, cullRes);
	}
}

void KDeferredRenderer::DebugObject(KRHICommandList& commandList, const std::vector<IKEntity*>& cullRes, bool stableDepth)
{
	const auto renderPass = stableDepth ? m_StableDebugPass : m_RenderPass[DRS_STATE_DEBUG_OBJECT];
	std::vector<KRenderCommand> commands;
	std::vector<glm::vec3> positions;
	std::vector<size_t> sortedIndices;

	auto BuildCommand = [&commands, &sortedIndices, &positions, this, renderPass](const std::vector<KMaterialSubMeshPtr>& materialSubMeshes, const KConstantDefinition::DEBUG& objectData)
	{
		glm::vec3 position = KMath::ExtractPosition(objectData.MODEL.MODEL);

		for (KMaterialSubMeshPtr materialSubMesh : materialSubMeshes)
		{
			KRenderCommand command;

			if (materialSubMesh->GetRenderCommand(RENDER_STAGE_DEBUG_TRIANGLE, command))
			{
				KDynamicConstantBufferUsage objectUsage;
				objectUsage.binding = SHADER_BINDING_OBJECT;
				objectUsage.range = sizeof(objectData);
				KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

				command.dynamicConstantUsages.push_back(objectUsage);

				command.pipeline->GetHandle(renderPass, command.pipelineHandle);

				if (command.Complete())
				{
					sortedIndices.push_back(commands.size());
					positions.push_back(position);
					commands.push_back(std::move(command));
				}
			}

			if (materialSubMesh->GetRenderCommand(RENDER_STAGE_DEBUG_LINE, command))
			{
				KDynamicConstantBufferUsage objectUsage;
				objectUsage.binding = SHADER_BINDING_OBJECT;
				objectUsage.range = sizeof(objectData);
				KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

				command.dynamicConstantUsages.push_back(objectUsage);

				command.pipeline->GetHandle(renderPass, command.pipelineHandle);

				if (command.Complete())
				{
					sortedIndices.push_back(commands.size());
					positions.push_back(position);
					commands.push_back(std::move(command));
				}
			}
		}
	};

	for (IKEntity* entity : cullRes)
	{
		KRenderComponent* render = nullptr;
		KTransformComponent* transform = nullptr;
		if (entity->GetComponent(CT_RENDER, &render) && render->HasDebugSubMesh() &&
			entity->GetComponent(CT_TRANSFORM, &transform) &&
			(!render->IsUtility() || render->GetUtilityColor().a > 0.0f))
		{
			const std::vector<KMaterialSubMeshPtr>& materialSubMeshes = render->GetMaterialSubMeshs();

			KConstantDefinition::DEBUG objectData;
			objectData.MODEL = transform->FinalTransform_RenderThread();
			objectData.COLOR = render->GetUtilityColor();

			BuildCommand(materialSubMeshes, objectData);
		}

		KDebugComponent* debug = nullptr;
		if (entity->GetComponent(CT_DEBUG, &debug))
		{
			const std::vector<KMaterialSubMeshPtr>& materialSubMeshes = debug->GetMaterialSubMeshs();
			const std::vector<glm::vec4>& colors = debug->GetColors();

			assert(colors.size() == materialSubMeshes.size());

			for (size_t i = 0; i < materialSubMeshes.size(); ++i)
			{
				KConstantDefinition::DEBUG objectData;
				objectData.MODEL.MODEL = glm::mat4(1.0f);
				objectData.MODEL.PRVE_MODEL = glm::mat4(1.0f);
				objectData.COLOR = colors[i];

				BuildCommand({ materialSubMeshes[i] }, objectData);
			}
		}
	}

	// Foreground clears its own depth. Only debug geometry needs the TAA depth copy.
	if (commands.empty() && m_RenderCallFuncs[DRS_STATE_DEBUG_OBJECT].empty())
	{
		return;
	}
	if (stableDepth)
	{
		KRenderGlobal::TemporalAntiAliasing.ResolveOverlayDepth(commandList);
	}
	commandList.BeginDebugMarker(GDeferredRenderStageDescription[DRS_STATE_DEBUG_OBJECT].debugMarker, glm::vec4(1));
	commandList.BeginRenderPass(renderPass, SUBPASS_CONTENTS_INLINE, m_DrawStatsStages[DRS_STATE_DEBUG_OBJECT]);
	commandList.SetViewport(renderPass->GetViewPort());

	const glm::vec3& cameraPos = m_Camera->GetPosition();
	const glm::vec3& cameraForward = m_Camera->GetForward();

	std::sort(sortedIndices.begin(), sortedIndices.end(), [&cameraPos, &cameraForward, &positions](size_t lhs, size_t rhs) ->bool
	{
		const glm::vec3 lhsPos = positions[lhs];
		const glm::vec3 rhsPos = positions[rhs];

		const float lhsDis = glm::dot(lhsPos - cameraPos, cameraForward);
		const float rhsDis = glm::dot(rhsPos - cameraPos, cameraForward);

		return lhsDis > rhsDis;
	});

	for (size_t index : sortedIndices)
	{
		KRenderCommand& command = commands[index];
		IKPipelineHandlePtr handle = nullptr;
		if (command.pipeline->GetHandle(renderPass, handle))
		{
			commandList.Render(command);
		}
	}

	std::for_each(m_RenderCallFuncs[DRS_STATE_DEBUG_OBJECT].begin(), m_RenderCallFuncs[DRS_STATE_DEBUG_OBJECT].end(), [this, &commandList, renderPass](RenderPassCallFuncType* func)
	{
		(*func)(renderPass, commandList);
	});

	commandList.EndRenderPass();
	commandList.EndDebugMarker();
}

IKFrameBufferPtr KDeferredRenderer::ResolveActiveGIMask(bool mainView) const
{
	if (KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI)
	{
		if (mainView && KRenderGlobal::SDFGI.IsActive() && KRenderGlobal::SDFGI.GetFinalMask())
		{
			return KRenderGlobal::SDFGI.GetFinalMask()->GetFrameBuffer();
		}
	}
	else if (KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI)
	{
		if (KRenderGlobal::Voxilzer.IsInit() && KRenderGlobal::Voxilzer.GetEnable() && KRenderGlobal::Voxilzer.GetFinalMask())
		{
			return KRenderGlobal::Voxilzer.GetFinalMask()->GetFrameBuffer();
		}
	}
	else if (KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI)
	{
		if (KRenderGlobal::ClipmapVoxilzer.IsInit() && KRenderGlobal::ClipmapVoxilzer.GetEnable() && KRenderGlobal::ClipmapVoxilzer.GetFinalMask())
		{
			return KRenderGlobal::ClipmapVoxilzer.GetFinalMask()->GetFrameBuffer();
		}
	}
	return m_EmptyGIMask ? m_EmptyGIMask->GetFrameBuffer() : nullptr;
}

void KDeferredRenderer::DeferredLighting(KRHICommandList& commandList, bool writeReflectionHistory)
{
	IKFrameBufferPtr activeGIMask = ResolveActiveGIMask(writeReflectionHistory);
	if (WillUseTiledDeferred(writeReflectionHistory))
	{
		IKComputePipelinePtr tiledPipeline = writeReflectionHistory ? m_TiledLightingHistoryPipeline : m_TiledLightingPipeline;
		if (activeGIMask && activeGIMask != m_TiledBoundGIMask)
		{
			m_TiledBoundGIMask = activeGIMask;
			commandList.AddLowLevelRenderJob([p0 = m_TiledLightingPipeline, p1 = m_TiledLightingHistoryPipeline,
				target = activeGIMask,
				sampler = KRenderGlobal::GBuffer.GetSampler()](IKCommandBufferPtr)
			{
				if (p0) p0->BindSampler(TILED_BIND_GI_MASK, target, sampler, true);
				if (p1) p1->BindSampler(TILED_BIND_GI_MASK, target, sampler, true);
			});
		}

		KScopedDrawStatsStage statsStage(commandList, m_DrawStatsStages[DRS_STAGE_DEFERRED_LIGHTING]);
		commandList.BeginDebugMarker("TiledDeferredLighting25D", glm::vec4(0.25f, 0.85f, 1.0f, 1.0f));
		IKFrameBufferPtr sceneColor = KRenderGlobal::GBuffer.GetSceneColor()->GetFrameBuffer();
		IKFrameBufferPtr historyColor = writeReflectionHistory
			? KRenderGlobal::GBuffer.GetReflectionHistoryColor()->GetFrameBuffer()
			: nullptr;

		commandList.Transition(sceneColor,
			PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT | PIPELINE_STAGE_FRAGMENT_SHADER,
			PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_COLOR_ATTACHMENT,
			IMAGE_LAYOUT_GENERAL);
		if (historyColor)
		{
			commandList.Transition(historyColor,
				PIPELINE_STAGE_COMPUTE_SHADER,
				PIPELINE_STAGE_COMPUTE_SHADER,
				IMAGE_LAYOUT_SHADER_READ_ONLY,
				IMAGE_LAYOUT_GENERAL);
		}

		struct TiledParams
		{
			glm::uvec4 params;
		} tiledParams;
		tiledParams.params = glm::uvec4(static_cast<uint32_t>(m_DebugOption), m_Width, m_Height, 0u);

		KDynamicConstantBufferUsage paramsUsage;
		paramsUsage.binding = TILED_BIND_PARAMS;
		paramsUsage.range = sizeof(tiledParams);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&tiledParams, paramsUsage);

		const uint32_t groupX = (m_Width + TILED_TILE_SIZE_X - 1u) / TILED_TILE_SIZE_X;
		const uint32_t groupY = (m_Height + TILED_TILE_SIZE_Y - 1u) / TILED_TILE_SIZE_Y;
		commandList.Execute(tiledPipeline, groupX, groupY, 1u, &paramsUsage);

		commandList.Transition(sceneColor,
			PIPELINE_STAGE_COMPUTE_SHADER,
			PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT | PIPELINE_STAGE_FRAGMENT_SHADER,
			IMAGE_LAYOUT_GENERAL,
			IMAGE_LAYOUT_COLOR_ATTACHMENT);
		if (historyColor)
		{
			commandList.Transition(historyColor,
				PIPELINE_STAGE_COMPUTE_SHADER,
				PIPELINE_STAGE_COMPUTE_SHADER,
				IMAGE_LAYOUT_GENERAL,
				IMAGE_LAYOUT_SHADER_READ_ONLY);
		}
		commandList.EndDebugMarker();
		return;
	}

	if (activeGIMask && activeGIMask != m_BoundGIMask)
	{
		m_BoundGIMask = activeGIMask;
		commandList.AddLowLevelRenderJob([p0 = m_LightingPipeline, p1 = m_LightingHistoryPipeline,
			target = activeGIMask,
			sampler = KRenderGlobal::GBuffer.GetSampler()](IKCommandBufferPtr)
		{
			if (p0) p0->SetSampler(SHADER_BINDING_TEXTURE6, target, sampler, true);
			if (p1) p1->SetSampler(SHADER_BINDING_TEXTURE6, target, sampler, true);
		});
	}

	commandList.BeginDebugMarker(GDeferredRenderStageDescription[DRS_STAGE_DEFERRED_LIGHTING].debugMarker, glm::vec4(1));
	IKFrameBufferPtr historyColor;
	if (writeReflectionHistory)
	{
		historyColor = KRenderGlobal::GBuffer.GetReflectionHistoryColor()->GetFrameBuffer();
		commandList.Transition(historyColor, PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT,
			IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_COLOR_ATTACHMENT);
	}

	const IKRenderPassPtr& renderPass = writeReflectionHistory ? m_LightingHistoryPass : m_RenderPass[DRS_STAGE_DEFERRED_LIGHTING];
	commandList.BeginRenderPass(renderPass, SUBPASS_CONTENTS_INLINE, m_DrawStatsStages[DRS_STAGE_DEFERRED_LIGHTING]);
	commandList.SetViewport(renderPass->GetViewPort());

	KRenderCommand command;
	command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
	command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
	command.pipeline = writeReflectionHistory ? m_LightingHistoryPipeline : m_LightingPipeline;
	command.pipeline->GetHandle(renderPass, command.pipelineHandle);
	command.indexDraw = true;

	struct Debug
	{
		uint32_t debugOption;
	} debug;

	debug.debugOption = m_DebugOption;

	KDynamicConstantBufferUsage debugUsage;	
	debugUsage.binding = SHADER_BINDING_DEBUG;
	debugUsage.range = sizeof(debug);
	KRenderGlobal::DynamicConstantBufferManager.Alloc(&debug, debugUsage);

	command.dynamicConstantUsages.push_back(debugUsage);

	commandList.Render(command);

	commandList.EndRenderPass();
	if (writeReflectionHistory)
	{
		commandList.Transition(historyColor, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
	}
	commandList.EndDebugMarker();
}

void KDeferredRenderer::DrawFinalResult(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	static const auto statsStage = KRenderGlobal::Statistics.RegisterDrawStatsStage("DrawFinalResult");
	commandList.BeginDebugMarker("DrawFinalResult", glm::vec4(1));
	commandList.BeginRenderPass(renderPass, SUBPASS_CONTENTS_INLINE, statsStage);
	commandList.SetViewport(renderPass->GetViewPort());

	KRenderCommand command;
	command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
	command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
	command.pipeline = m_DrawFinalPipeline;
	command.pipeline->GetHandle(renderPass, command.pipelineHandle);
	command.indexDraw = true;
	commandList.Render(command);

	commandList.EndRenderPass();
	commandList.EndDebugMarker();
}

void KDeferredRenderer::Reload()
{
	if (m_QuadVS)
		m_QuadVS->Reload();
	if (m_DeferredLightingFS)
		m_DeferredLightingFS->Reload();
	if (m_DeferredLightingHistoryFS)
		m_DeferredLightingHistoryFS->Reload();
	if (m_SceneColorDrawFS)
		m_SceneColorDrawFS->Reload();
	if (m_LightingPipeline)
		m_LightingPipeline->Reload(false);
	if (m_LightingHistoryPipeline)
		m_LightingHistoryPipeline->Reload(false);
	if (m_TiledLightingPipeline)
		m_TiledLightingPipeline->Reload(true);
	if (m_TiledLightingHistoryPipeline)
		m_TiledLightingHistoryPipeline->Reload(true);
	if (m_DrawSceneColorPipeline)
		m_DrawSceneColorPipeline->Reload(false);
	if (m_DrawProcessResultPipeline)
		m_DrawProcessResultPipeline->Reload(false);
	if (m_DrawFinalPipeline)
		m_DrawFinalPipeline->Reload(false);
}
