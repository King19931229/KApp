#include "Internal/KRenderOptimizations.h"
#include "KRTAO.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/RayTrace/KRayTraceScene.h"
#include "interface/IKComputePipeline.h"

KRTAO::KRTAO()
	: m_RayTraceScene(nullptr)
	, m_BoundOpacityRevision(0)
	, m_Camera(nullptr)
	, m_PrevCamMat(glm::mat4(1.0f))
	, m_HistoryCamera(nullptr)
	, m_PrevProj(1.0f)
	, m_Width(1024)
	, m_Height(1024)
	, m_AllocatedWidth(0)
	, m_AllocatedHeight(0)
	, m_CurrentAOIndex(0)
	, m_Enable(true)
{
#define RTAO_BINDING_TO_STR(x) #x

#define RTAO_BINDING(SEMANTIC) m_RTAOEnv.defines.SetBinding(RTAO_BINDING_TO_STR(BINDING_##SEMANTIC), BINDING_##SEMANTIC);
#include "KRTAOBinding.inl"
#undef RTAO_BINDING

#undef RTAO_BINDING_TO_STR

	ZERO_MEMORY(m_AOComputePipeline);
	ZERO_MEMORY(m_ReprojectPipeline);
	ZERO_MEMORY(m_AOTemporalPipeline);
	ZERO_MEMORY(m_AtrousComputePipeline);
	ZERO_MEMORY(m_ComposePipeline);
	ZERO_MEMORY(m_BlurHorizontalComputePipeline);
	ZERO_MEMORY(m_BlurVerticalComputePipeline);
}

KRTAO::~KRTAO()
{
	ASSERT_RESULT(!m_AOComputePipeline[0]);
	ASSERT_RESULT(!m_AOUniformBuffer);
}

void KRTAO::UpdateAOUniform()
{
	if (m_AOUniformBuffer)
	{
		constexpr size_t SIZE = sizeof(AoControl) - MEMBER_SIZE(AoControl, frame);

		glm::mat4 camMat = m_Camera->GetViewMatrix();
		if (memcmp(&m_PrevCamMat, &camMat, sizeof(camMat)) != 0 ||
			memcmp(&m_PrevParameters, &m_AOParameters, SIZE) != 0)
		{
			m_PrevCamMat = camMat;
			memcpy(&m_PrevParameters, &m_AOParameters, SIZE);
		}
		m_AOUniformBuffer->Write(&m_AOParameters);
		++m_AOParameters.frame;
	}
}

void KRTAO::UpdateMeanUniform()
{
	if (m_MeanUniformBuffer)
	{
		m_MeanUniformBuffer->Write(&m_MeanParameters);
	}
}

void KRTAO::BindOpacityResources()
{
	KRayTraceScene* rtScene = dynamic_cast<KRayTraceScene*>(m_RayTraceScene);
	if (!rtScene || !rtScene->GetOpacityInstanceBuffer() ||
		rtScene->GetOpacityTextureImages().empty() ||
		rtScene->GetOpacityTextureImages().size() != rtScene->GetOpacityTextureSamplers().size())
	{
		return;
	}

	for (uint32_t i = 0; i < 2; ++i)
	{
		if (m_AOComputePipeline[i])
		{
			m_AOComputePipeline[i]->BindStorageBuffer(BINDING_OPACITY_INSTANCES, rtScene->GetOpacityInstanceBuffer(), COMPUTE_RESOURCE_IN, true);
			m_AOComputePipeline[i]->BindSamplers(BINDING_OPACITY_TEXTURES, rtScene->GetOpacityTextureImages(), rtScene->GetOpacityTextureSamplers(), true);
		}
	}
	m_BoundOpacityRevision = rtScene->GetOpacityRevision();
}

bool KRTAO::Init(IKRayTraceScene* scene)
{
	if (scene)
	{
		IKRenderDevice* renderDevice = KRenderGlobal::RenderDevice;

		KRenderDeviceProperties* property = nullptr;
		renderDevice->QueryProperty(&property);

		if (property->raytraceSupport)
		{
			for (uint32_t i = 0; i < 2; ++i)
			{
				renderDevice->CreateRenderTarget(m_AOTarget[i]);
				renderDevice->CreateRenderTarget(m_HitDistanceTarget[i]);
				renderDevice->CreateRenderTarget(m_NormalDepthTarget[i]);
				renderDevice->CreateRenderTarget(m_SquaredMeanTarget[i]);
				renderDevice->CreateRenderTarget(m_TSPP[i]);
			}

			renderDevice->CreateRenderTarget(m_MeanVarianceTarget[0]);
			renderDevice->CreateRenderTarget(m_MeanVarianceTarget[1]);

			renderDevice->CreateRenderTarget(m_ReprojectedTarget);
			renderDevice->CreateRenderTarget(m_VarianceTarget);
			renderDevice->CreateRenderTarget(m_BlurStrengthTarget);
			renderDevice->CreateRenderTarget(m_AtrousAOTarget);

			renderDevice->CreateRenderTarget(m_BlurTempTarget);

			IKSwapChain* chain = KRenderGlobal::MainWindow->GetSwapChain();
			Resize(chain->GetWidth(), chain->GetHeight());

			m_RayTraceScene = scene;
			m_BoundOpacityRevision = 0;
			m_Camera = scene->GetCamera();
			m_PrevCamMat = glm::mat4(0.0f);

			renderDevice->CreateUniformBuffer(m_AOUniformBuffer);
			m_AOUniformBuffer->InitMemory(sizeof(m_AOParameters), &m_AOParameters);
			m_AOUniformBuffer->InitDevice();

			renderDevice->CreateUniformBuffer(m_MeanUniformBuffer);
			m_MeanUniformBuffer->InitMemory(sizeof(m_MeanParameters), &m_MeanParameters);
			m_MeanUniformBuffer->InitDevice();

			IKRenderTargetPtr gbuffer0 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0);
			IKRenderTargetPtr gbuffer1 = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1);
			IKRenderTargetPtr ao = KRenderGlobal::GBuffer.GetAOTarget();

			IKUniformBufferPtr& cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);

			for (uint32_t i = 0; i < 2; ++i)
			{
				renderDevice->CreateComputePipeline(m_AOComputePipeline[i]);
				m_AOComputePipeline[i]->BindSampler(BINDING_GBUFFER_RT0, gbuffer0->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);
				m_AOComputePipeline[i]->BindSampler(BINDING_GBUFFER_RT1, gbuffer1->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);
				m_AOComputePipeline[i]->BindAccelerationStructure(BINDING_AS, scene->GetTopDownAS(), true);
				m_AOComputePipeline[i]->BindUniformBuffer(BINDING_CAMERA, cameraBuffer);
				m_AOComputePipeline[i]->BindUniformBuffer(BINDING_UNIFORM, m_AOUniformBuffer);

				m_AOComputePipeline[i]->BindStorageImage(BINDING_CUR_AO, m_AOTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
				m_AOComputePipeline[i]->BindStorageImage(BINDING_CUR_HITDISTANCE, m_HitDistanceTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
				m_AOComputePipeline[i]->BindStorageImage(BINDING_LOCAL_MEAN_VARIANCE_OUTPUT, m_MeanVarianceTarget[1]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
				m_AOComputePipeline[i]->BindStorageImage(BINDING_CUR_NORMAL_DEPTH, m_NormalDepthTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
			}

			BindOpacityResources();

			for (uint32_t i = 0; i < 2; ++i)
			{
				// 似乎目前SPIRV源码级别调试处理不了光追ComputeShader(glslang 12.3.1)
				KShaderCompileEnvironment env;
				env.parentEnv = &m_RTAOEnv;
				env.enableSourceDebug = false;
				if (KRenderOptimizations::Get().specializeAO)
				{
					env.defines.Enable(KShaderDefine::RTAOSingleSample);
				}
				const char* shader = "ao/rtao.comp";
				const bool specialized = !env.defines.Empty() && m_AOComputePipeline[i]->Init(shader, env, false);
				env.defines.Clear();
				if (!specialized && !m_AOComputePipeline[i]->Init(shader, env, KRenderGlobal::EnableAsyncShaderCompile))
				{
					UnInit();
					return false;
				}
			}

			renderDevice->CreateComputePipeline(m_MeanHorizontalComputePipeline);
			m_MeanHorizontalComputePipeline->BindStorageImage(0, m_MeanVarianceTarget[1]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
			m_MeanHorizontalComputePipeline->BindUniformBuffer(2, m_MeanUniformBuffer);
			m_MeanHorizontalComputePipeline->BindStorageImage(1, m_MeanVarianceTarget[0]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
			KShaderCompileEnvironment horizontalEnv;
			horizontalEnv.parentEnv = &m_RTAOEnv;
			horizontalEnv.defines.Enable(KShaderDefine::Horizontal);
			m_MeanHorizontalComputePipeline->Init("ao/mean.comp", horizontalEnv, KRenderGlobal::EnableAsyncShaderCompile);

			renderDevice->CreateComputePipeline(m_MeanVerticalComputePipeline);
			m_MeanVerticalComputePipeline->BindStorageImage(0, m_MeanVarianceTarget[0]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
			m_MeanVerticalComputePipeline->BindUniformBuffer(2, m_MeanUniformBuffer);
			m_MeanVerticalComputePipeline->BindStorageImage(1, m_MeanVarianceTarget[1]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
			KShaderCompileEnvironment verticalEnv;
			verticalEnv.parentEnv = &m_RTAOEnv;
			verticalEnv.defines.Enable(KShaderDefine::Vertical);
			m_MeanVerticalComputePipeline->Init("ao/mean.comp", verticalEnv, KRenderGlobal::EnableAsyncShaderCompile);

			for (uint32_t i = 0; i < 2; ++i)
			{
				renderDevice->CreateComputePipeline(m_ReprojectPipeline[i]);
				m_ReprojectPipeline[i]->BindSampler(BINDING_GBUFFER_RT0, gbuffer0->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);
				m_ReprojectPipeline[i]->BindSampler(BINDING_GBUFFER_RT1, gbuffer1->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);

				m_ReprojectPipeline[i]->BindStorageImage(BINDING_PREV_NORMAL_DEPTH, m_NormalDepthTarget[(i + 1) & 1]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_ReprojectPipeline[i]->BindStorageImage(BINDING_CUR_NORMAL_DEPTH, m_NormalDepthTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);

				m_ReprojectPipeline[i]->BindStorageImage(BINDING_PREV_AO, m_AOTarget[(i + 1) & 1]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_ReprojectPipeline[i]->BindStorageImage(BINDING_PREV_HITDISTANCE, m_HitDistanceTarget[(i + 1) & 1]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_ReprojectPipeline[i]->BindStorageImage(BINDING_PREV_SQARED_MEAN, m_SquaredMeanTarget[(i + 1) & 1]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_ReprojectPipeline[i]->BindStorageImage(BINDING_PREV_TSPP, m_TSPP[(i + 1) & 1]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_ReprojectPipeline[i]->BindStorageImage(BINDING_CUR_TSPP, m_TSPP[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);

				m_ReprojectPipeline[i]->BindStorageImage(BINDING_REPROJECTED, m_ReprojectedTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
				m_ReprojectPipeline[i]->BindUniformBuffer(BINDING_CAMERA, cameraBuffer);
				m_ReprojectPipeline[i]->BindDynamicUniformBuffer(BINDING_UNIFORM);
				m_ReprojectPipeline[i]->Init("ao/reproject.comp", m_RTAOEnv, KRenderGlobal::EnableAsyncShaderCompile);
			}

			for (uint32_t i = 0; i < 2; ++i)
			{
				renderDevice->CreateComputePipeline(m_AOTemporalPipeline[i]);
				m_AOTemporalPipeline[i]->BindStorageImage(BINDING_REPROJECTED, m_ReprojectedTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_AOTemporalPipeline[i]->BindStorageImage(BINDING_CUR_HITDISTANCE, m_HitDistanceTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, true);
				m_AOTemporalPipeline[i]->BindStorageImage(BINDING_CUR_SQARED_MEAN, m_SquaredMeanTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, true);
				m_AOTemporalPipeline[i]->BindStorageImage(BINDING_CUR_TSPP, m_TSPP[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, true);
				m_AOTemporalPipeline[i]->BindStorageImage(BINDING_CUR_AO, m_AOTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, true);
				m_AOTemporalPipeline[i]->BindStorageImage(BINDING_LOCAL_MEAN_VARIANCE_OUTPUT, m_MeanVarianceTarget[1]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_AOTemporalPipeline[i]->BindStorageImage(BINDING_VARIANCE, m_VarianceTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
				m_AOTemporalPipeline[i]->BindStorageImage(BINDING_BLUR_STRENGTH, m_BlurStrengthTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
				m_AOTemporalPipeline[i]->BindUniformBuffer(BINDING_UNIFORM, m_AOUniformBuffer);
				m_AOTemporalPipeline[i]->Init("ao/rtao_temp.comp", m_RTAOEnv, KRenderGlobal::EnableAsyncShaderCompile);
			}

			for (uint32_t i = 0; i < 2; ++i)
			{
				renderDevice->CreateComputePipeline(m_AtrousComputePipeline[i]);
				m_AtrousComputePipeline[i]->BindStorageImage(BINDING_VARIANCE, m_VarianceTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_AtrousComputePipeline[i]->BindStorageImage(BINDING_CUR_AO, m_AOTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_AtrousComputePipeline[i]->BindStorageImage(BINDING_CUR_NORMAL_DEPTH, m_NormalDepthTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
				m_AtrousComputePipeline[i]->BindStorageImage(BINDING_ATROUS_AO, m_AtrousAOTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
				m_AtrousComputePipeline[i]->Init("ao/atrous.comp", m_RTAOEnv, KRenderGlobal::EnableAsyncShaderCompile);
			}

			for (uint32_t i = 0; i < 2; ++i)
			{
				for (uint32_t j = 0; j < 3; ++j)
				{
					renderDevice->CreateComputePipeline(m_BlurHorizontalComputePipeline[i][j]);
					renderDevice->CreateComputePipeline(m_BlurVerticalComputePipeline[i][j]);

					KShaderCompileEnvironment env;
					env.parentEnv = &m_RTAOEnv;
					if (j == 0)
					{
						env.defines.Enable(KShaderDefine::GaussianKernel3x3);
					}
					else if (j == 1)
					{
						env.defines.Enable(KShaderDefine::GaussianKernel5x5);
					}
					else if (j == 2)
					{
						env.defines.Enable(KShaderDefine::GaussianKernel7x7);
					}

					m_BlurVerticalComputePipeline[i][j]->BindStorageImage(0, m_BlurTempTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
					m_BlurVerticalComputePipeline[i][j]->BindStorageImage(1, m_BlurStrengthTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
					m_BlurVerticalComputePipeline[i][j]->BindStorageImage(2, m_NormalDepthTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
					m_BlurVerticalComputePipeline[i][j]->BindStorageImage(3, m_AtrousAOTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
					m_BlurVerticalComputePipeline[i][j]->Init("ao/disconnected.comp", env, KRenderGlobal::EnableAsyncShaderCompile);

					env.defines.Enable(KShaderDefine::Horizontal);
					m_BlurHorizontalComputePipeline[i][j]->BindStorageImage(0, m_AtrousAOTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
					m_BlurHorizontalComputePipeline[i][j]->BindStorageImage(1, m_BlurStrengthTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
					m_BlurHorizontalComputePipeline[i][j]->BindStorageImage(2, m_NormalDepthTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
					m_BlurHorizontalComputePipeline[i][j]->BindStorageImage(3, m_BlurTempTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
					m_BlurHorizontalComputePipeline[i][j]->Init("ao/disconnected.comp", env, KRenderGlobal::EnableAsyncShaderCompile);
				}
			}

			for (uint32_t i = 0; i < 2; ++i)
			{
				renderDevice->CreateComputePipeline(m_ComposePipeline[i]);
				m_ComposePipeline[i]->BindStorageImage(BINDING_CUR_AO, m_AtrousAOTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_ComposePipeline[i]->BindStorageImage(BINDING_CUR_HITDISTANCE, m_HitDistanceTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_ComposePipeline[i]->BindSampler(BINDING_GBUFFER_RT0, gbuffer0->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);
				m_ComposePipeline[i]->BindSampler(BINDING_GBUFFER_RT1, gbuffer1->GetFrameBuffer(), KRenderGlobal::GBuffer.GetSampler(), true);
				m_ComposePipeline[i]->BindStorageImage(BINDING_PREV_NORMAL_DEPTH, m_NormalDepthTarget[(i + 1) & 1]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_ComposePipeline[i]->BindStorageImage(BINDING_CUR_NORMAL_DEPTH, m_NormalDepthTarget[i]->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_ComposePipeline[i]->BindStorageImage(BINDING_REPROJECTED, m_ReprojectedTarget->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, true);
				m_ComposePipeline[i]->BindUniformBuffer(BINDING_CAMERA, cameraBuffer);
				m_ComposePipeline[i]->BindStorageImage(BINDING_COMPOSED, ao->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, true);
				m_ComposePipeline[i]->BindUniformBuffer(BINDING_UNIFORM, m_AOUniformBuffer);
				m_ComposePipeline[i]->Init("ao/compose.comp", m_RTAOEnv, KRenderGlobal::EnableAsyncShaderCompile);
			}
		}
	}

	m_DebugDrawer.Init(KRenderGlobal::GBuffer.GetAOTarget()->GetFrameBuffer(), 0, 0, 1, 1);

	m_CurrentAOIndex = 0;

	return true;
}

bool KRTAO::UnInit()
{
	m_DebugDrawer.UnInit();

	for (uint32_t i = 0; i < 2; ++i)
	{
		SAFE_UNINIT(m_AOComputePipeline[i]);
		SAFE_UNINIT(m_AOTemporalPipeline[i]);
		SAFE_UNINIT(m_ComposePipeline[i]);
		SAFE_UNINIT(m_AtrousComputePipeline[i]);
		SAFE_UNINIT(m_ReprojectPipeline[i]);

		for (uint32_t j = 0; j < 3; ++j)
		{
			SAFE_UNINIT(m_BlurHorizontalComputePipeline[i][j]);
			SAFE_UNINIT(m_BlurVerticalComputePipeline[i][j]);
		}
	}

	SAFE_UNINIT(m_MeanHorizontalComputePipeline);
	SAFE_UNINIT(m_MeanVerticalComputePipeline);

	for (uint32_t i = 0; i < 2; ++i)
	{
		SAFE_UNINIT(m_AOTarget[i]);
		SAFE_UNINIT(m_HitDistanceTarget[i]);
		SAFE_UNINIT(m_NormalDepthTarget[i]);
		SAFE_UNINIT(m_SquaredMeanTarget[i]);
		SAFE_UNINIT(m_TSPP[i]);
	}

	SAFE_UNINIT(m_MeanVarianceTarget[0]);
	SAFE_UNINIT(m_MeanVarianceTarget[1]);

	SAFE_UNINIT(m_ReprojectedTarget);
	SAFE_UNINIT(m_VarianceTarget);
	SAFE_UNINIT(m_BlurStrengthTarget);
	SAFE_UNINIT(m_AtrousAOTarget);

	SAFE_UNINIT(m_BlurTempTarget);

	SAFE_UNINIT(m_AOUniformBuffer);
	SAFE_UNINIT(m_MeanUniformBuffer);

	m_RayTraceScene = nullptr;
	m_BoundOpacityRevision = 0;
	m_Camera = nullptr;
	m_HistoryCamera = nullptr;
	return true;
}

bool KRTAO::EnableDebugDraw()
{
	m_DebugDrawer.EnableDraw();
	return true;
}

bool KRTAO::DisableDebugDraw()
{
	m_DebugDrawer.DisableDraw();
	return true;
}

bool KRTAO::DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	return m_DebugDrawer.Render(renderPass, commandList);
}

void KRTAO::InvalidateHistory()
{
	m_HistoryCamera = nullptr;
	m_PrevCamMat = glm::mat4(0.0f);
	m_AOParameters.frame = 0;
}

bool KRTAO::Execute(KRHICommandList& commandList)
{
	if (!m_Enable)
	{
		if (m_AtrousAOTarget && (m_AllocatedWidth > 1u || m_AllocatedHeight > 1u))
		{
			commandList.Flush(RHICommandFlush::FlushRHIThread);
			if (KRenderGlobal::RenderDevice) KRenderGlobal::RenderDevice->Wait();
			AllocateTargets(1u, 1u);
			if (KRenderGlobal::RenderDevice) KRenderGlobal::RenderDevice->ReleaseUnusedMemory();
		}
		return false;
	}
	if (m_AOComputePipeline[m_CurrentAOIndex])
	{
		if (m_AtrousAOTarget && (m_AllocatedWidth != m_Width || m_AllocatedHeight != m_Height))
		{
			commandList.Flush(RHICommandFlush::FlushRHIThread);
			if (KRenderGlobal::RenderDevice) KRenderGlobal::RenderDevice->Wait();
			AllocateTargets(m_Width, m_Height);
			InvalidateHistory();
		}
		commandList.BeginDebugMarker("RTAO", glm::vec4(1));

		uint32_t groupX = (m_Width + (RTAO_GROUP_SIZE - 1)) / RTAO_GROUP_SIZE;
		uint32_t groupY = (m_Height + (RTAO_GROUP_SIZE - 1)) / RTAO_GROUP_SIZE;

		{
			commandList.BeginDebugMarker("RTAO_ComputeAO", glm::vec4(1));
			if (KRayTraceScene* rtScene = dynamic_cast<KRayTraceScene*>(m_RayTraceScene))
			{
				if (rtScene->GetOpacityRevision() != m_BoundOpacityRevision)
				{
					commandList.Flush(RHICommandFlush::FlushRHIThread);
					BindOpacityResources();
				}
			}
			UpdateAOUniform();
			commandList.Execute(m_AOComputePipeline[m_CurrentAOIndex], groupX, groupY, 1);
			commandList.EndDebugMarker();
		}

		{
			commandList.BeginDebugMarker("RTAO_ComputeMeanVariance", glm::vec4(1));
			UpdateMeanUniform();
			commandList.Execute(m_MeanHorizontalComputePipeline, groupX, groupY, 1);
			commandList.Execute(m_MeanVerticalComputePipeline, groupX, groupY, 1);
			commandList.EndDebugMarker();
		}

		{
			commandList.BeginDebugMarker("RTAO_Reproject", glm::vec4(1));
			const KCamera* camera = KRenderGlobal::Renderer.GetCamera();
			struct ObjectData
			{
				glm::mat4 prevProj;
				uint32_t historyValid;
			} objectData;
			objectData.prevProj = m_HistoryCamera ? m_PrevProj : camera->GetProjectiveMatrix();
			objectData.historyValid = m_HistoryCamera == camera;

			KDynamicConstantBufferUsage objectUsage;
			objectUsage.binding = BINDING_UNIFORM;
			objectUsage.range = sizeof(objectData);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);
			commandList.Execute(m_ReprojectPipeline[m_CurrentAOIndex], groupX, groupY, 1, &objectUsage);
			commandList.EndDebugMarker();
		}

		{
			commandList.BeginDebugMarker("RTAO_Temporal", glm::vec4(1));
			commandList.Execute(m_AOTemporalPipeline[m_CurrentAOIndex], groupX, groupY, 1);
			commandList.EndDebugMarker();
		}

		{
			commandList.BeginDebugMarker("RTAO_Atrous", glm::vec4(1));
			commandList.Execute(m_AtrousComputePipeline[m_CurrentAOIndex], groupX, groupY, 1);
			commandList.EndDebugMarker();
		}

		{
			for (uint32_t i = 0; i < 3; ++i)
			{
				std::string marker = "RTAO_Blur_" + std::to_string(i);
				commandList.BeginDebugMarker(marker, glm::vec4(1));
				commandList.Execute(m_BlurHorizontalComputePipeline[m_CurrentAOIndex][i], groupX, groupY, 1);
				commandList.Execute(m_BlurVerticalComputePipeline[m_CurrentAOIndex][i], groupX, groupY, 1);
				commandList.EndDebugMarker();
			}
		}

		{
			IKRenderTargetPtr aoTarget = KRenderGlobal::GBuffer.GetAOTarget();
			groupX = (aoTarget->GetFrameBuffer()->GetWidth() + (RTAO_GROUP_SIZE - 1)) / RTAO_GROUP_SIZE;
			groupY = (aoTarget->GetFrameBuffer()->GetHeight() + (RTAO_GROUP_SIZE - 1)) / RTAO_GROUP_SIZE;
			commandList.BeginDebugMarker("RTAO_Composed", glm::vec4(1));
			commandList.Execute(m_ComposePipeline[m_CurrentAOIndex], groupX, groupY, 1);
			commandList.EndDebugMarker();
		}

		commandList.EndDebugMarker();

		m_HistoryCamera = KRenderGlobal::Renderer.GetCamera();
		m_PrevProj = m_HistoryCamera->GetProjectiveMatrix();
		m_CurrentAOIndex = (m_CurrentAOIndex + 1) & 1;
	}
	else
	{
		m_HistoryCamera = nullptr;
	}
	return true;
}

bool KRTAO::Reload()
{
	for (uint32_t i = 0; i < 2; ++i)
	{
		if (m_AOComputePipeline[i])
		{
			m_AOComputePipeline[i]->Reload();
		}
		if (m_AOTemporalPipeline[i])
		{
			m_AOTemporalPipeline[i]->Reload();
		}
		if (m_ReprojectPipeline[i])
		{
			m_ReprojectPipeline[i]->Reload();
		}
		if (m_AtrousComputePipeline[i])
		{
			m_AtrousComputePipeline[i]->Reload();
		}
		if (m_ComposePipeline[i])
		{
			m_ComposePipeline[i]->Reload();
		}
	}
	if (m_MeanHorizontalComputePipeline)
	{
		m_MeanHorizontalComputePipeline->Reload();
	}
	if (m_MeanVerticalComputePipeline)
	{
		m_MeanVerticalComputePipeline->Reload();
	}

	return true;
}

void KRTAO::AllocateTargets(uint32_t width, uint32_t height)
{
	width = std::max(width, 1u);
	height = std::max(height, 1u);
	if (!m_AtrousAOTarget || (m_AllocatedWidth == width && m_AllocatedHeight == height))
	{
		return;
	}

	for (uint32_t i = 0; i < 2; ++i)
	{
		m_AOTarget[i]->UnInit();
		m_AOTarget[i]->InitFromStorage(width, height, 1, PF_R16_FLOAT);

		m_HitDistanceTarget[i]->UnInit();
		m_HitDistanceTarget[i]->InitFromStorage(width, height, 1, PF_R16_FLOAT);

		m_NormalDepthTarget[i]->UnInit();
		m_NormalDepthTarget[i]->InitFromStorage(width, height, 1, PF_R16G16B16A16_FLOAT);

		m_SquaredMeanTarget[i]->UnInit();
		m_SquaredMeanTarget[i]->InitFromStorage(width, height, 1, PF_R16_FLOAT);

		m_TSPP[i]->UnInit();
		m_TSPP[i]->InitFromStorage(width, height, 1, PF_R16_FLOAT);
	}

	m_MeanVarianceTarget[0]->UnInit();
	m_MeanVarianceTarget[0]->InitFromStorage(width, height, 1, PF_R16G16_FLOAT);
	m_MeanVarianceTarget[1]->UnInit();
	m_MeanVarianceTarget[1]->InitFromStorage(width, height, 1, PF_R16G16_FLOAT);

	m_ReprojectedTarget->UnInit();
	m_ReprojectedTarget->InitFromStorage(width, height, 1, PF_R16G16B16A16_FLOAT);

	m_VarianceTarget->UnInit();
	m_VarianceTarget->InitFromStorage(width, height, 1, PF_R16_FLOAT);

	m_BlurStrengthTarget->UnInit();
	m_BlurStrengthTarget->InitFromStorage(width, height, 1, PF_R16_FLOAT);

	m_AtrousAOTarget->UnInit();
	m_AtrousAOTarget->InitFromStorage(width, height, 1, PF_R16_FLOAT);

	m_BlurTempTarget->UnInit();
	m_BlurTempTarget->InitFromStorage(width, height, 1, PF_R16_FLOAT);

	m_AllocatedWidth = width;
	m_AllocatedHeight = height;
}

void KRTAO::Resize(uint32_t width, uint32_t height)
{
	m_HistoryCamera = nullptr;
	if (m_AtrousAOTarget)
	{
		uint32_t newWidth = width ? (width / 2) : m_Width;
		uint32_t newHeight = height ? (height / 2) : m_Height;

		if (m_Width != newWidth || m_Height != newHeight)
		{
			m_PrevCamMat = glm::mat4(0.0f);
			m_Width = newWidth;
			m_Height = newHeight;
		}

		AllocateTargets(m_Enable ? m_Width : 1u, m_Enable ? m_Height : 1u);
	}
}