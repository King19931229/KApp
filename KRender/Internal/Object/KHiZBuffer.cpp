#include "KHiZBuffer.h"
#include "Internal/KRenderOptimizations.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Publish/KMath.h"

KHiZBuffer::KHiZBuffer()
	: m_NumMips(0)
	, m_HiZWidth(0)
	, m_HiZHeight(0)
{}

KHiZBuffer::~KHiZBuffer()
{
}

void KHiZBuffer::InitializePipeline()
{
	IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);

	m_ReadDepthPipeline->UnInit();

	m_ReadDepthPipeline->SetVertexBinding(KRenderGlobal::QuadDataProvider.GetVertexFormat(), KRenderGlobal::QuadDataProvider.GetVertexFormatArraySize());
	m_ReadDepthPipeline->SetShader(ST_VERTEX, *m_QuadVS);
	m_ReadDepthPipeline->SetShader(ST_FRAGMENT, *m_ReadDepthFS);

	m_ReadDepthPipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
	m_ReadDepthPipeline->SetBlendEnable(false);
	m_ReadDepthPipeline->SetCullMode(CM_NONE);
	m_ReadDepthPipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
	m_ReadDepthPipeline->SetPolygonMode(PM_FILL);
	m_ReadDepthPipeline->SetColorWrite(true, true, true, true);
	m_ReadDepthPipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

	m_ReadDepthPipeline->SetSampler(SHADER_BINDING_TEXTURE0,
		KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer(),
		*m_ReadDepthSampler,
		true);

	m_ReadDepthPipeline->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_FRAGMENT, cameraBuffer);
	m_ReadDepthPipeline->Init();

	SAFE_UNINIT_CONTAINER(m_BuildHiZMinPipelines);
	SAFE_UNINIT_CONTAINER(m_BuildHiZMaxPipelines);

	m_BuildHiZMinPipelines.resize(m_NumMips - 1);
	m_BuildHiZMaxPipelines.resize(m_NumMips - 1);

	for (uint32_t i = 0; i < m_NumMips - 1; ++i)
	{
		for (bool buildMin : {true, false})
		{
			IKPipelinePtr& pipeline = buildMin ? m_BuildHiZMinPipelines[i] : m_BuildHiZMaxPipelines[i];

			KRenderGlobal::RenderDevice->CreatePipeline(pipeline);

			pipeline->SetVertexBinding(KRenderGlobal::QuadDataProvider.GetVertexFormat(), KRenderGlobal::QuadDataProvider.GetVertexFormatArraySize());
			pipeline->SetShader(ST_VERTEX, *m_QuadVS);
			pipeline->SetShader(ST_FRAGMENT, *m_BuildHiZFS);

			pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
			pipeline->SetBlendEnable(false);
			pipeline->SetCullMode(CM_NONE);
			pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
			pipeline->SetPolygonMode(PM_FILL);
			pipeline->SetColorWrite(true, true, true, true);
			pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

			if (buildMin)
			{
				pipeline->SetSamplerMipmap(SHADER_BINDING_TEXTURE0,
					m_HiZMinBuffer->GetFrameBuffer(),
					*m_HiZBuildSampler,
					i, 1,
					true);
			}
			else
			{
				pipeline->SetSamplerMipmap(SHADER_BINDING_TEXTURE0,
					m_HiZMaxBuffer->GetFrameBuffer(),
					*m_HiZBuildSampler,
					i, 1,
					true);
			}

			pipeline->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_FRAGMENT, cameraBuffer);
			pipeline->Init();
		}
	}
}

namespace
{
	constexpr uint32_t ReductionLevels = 4;
	constexpr uint32_t ReductionTile = 1u << ReductionLevels;
}

bool KHiZBuffer::InitReduction(IKComputePipelinePtr& pipeline, IKFrameBufferPtr target, bool minimum)
{
	if (!KRenderGlobal::RenderDevice->CreateComputePipeline(pipeline)) return false;
	for (uint32_t mip = 0; mip <= ReductionLevels; ++mip)
	{
		pipeline->BindStorageImage(mip, target, PF_UNKNOWN, mip == 0 ? COMPUTE_RESOURCE_IN : COMPUTE_RESOURCE_OUT, mip, true);
	}
	KShaderCompileEnvironment env;
	env.enableSourceDebug = false;
	env.macros.push_back({ "HIZ_MIN", minimum ? "1" : "0" });
	if (!pipeline->Init("shading/hiz_reduce.comp", env, false)) return false;
	pipeline->SetDebugName(minimum ? "HiZMinReduce" : "HiZMaxReduce");
	return true;
}

void KHiZBuffer::ReduceMips(KRHICommandList& commands, IKFrameBufferPtr target, IKComputePipelinePtr pipeline)
{
	const auto readers = PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER;
	commands.TransitionMipmap(target, 0, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_GENERAL);
	for (uint32_t mip = 1; mip <= ReductionLevels; ++mip)
	{
		commands.TransitionMipmap(target, mip, readers, PIPELINE_STAGE_COMPUTE_SHADER,
			IMAGE_LAYOUT_SHADER_READ_ONLY, IMAGE_LAYOUT_GENERAL);
	}
	commands.Execute(pipeline, m_HiZWidth / ReductionTile, m_HiZHeight / ReductionTile, 1);
	for (uint32_t mip = 0; mip <= ReductionLevels; ++mip)
	{
		commands.TransitionMipmap(target, mip, PIPELINE_STAGE_COMPUTE_SHADER, readers,
			IMAGE_LAYOUT_GENERAL, IMAGE_LAYOUT_SHADER_READ_ONLY);
	}
}

bool KHiZBuffer::Resize(uint32_t width, uint32_t height)
{
	SAFE_UNINIT(m_FusedMin);
	SAFE_UNINIT(m_FusedMax);
	m_ViewValid = false;
	m_HiZWidth = width;
	m_HiZHeight = height;

	m_NumMips = (uint32_t)std::log2(std::max(m_HiZWidth, m_HiZHeight)) + 1;

	m_HiZMinBuffer->UnInit();
	m_HiZMinBuffer->InitFromColor(m_HiZWidth, m_HiZHeight, 1, m_NumMips, PF_R32_FLOAT);
	m_HiZMaxBuffer->UnInit();
	m_HiZMaxBuffer->InitFromColor(m_HiZWidth, m_HiZHeight, 1, m_NumMips, PF_R32_FLOAT);

	KRenderGlobal::ImmediateCommandList.BeginRecord();
	KRenderGlobal::ImmediateCommandList.Transition(m_HiZMinBuffer->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
	KRenderGlobal::ImmediateCommandList.Transition(m_HiZMaxBuffer->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
	KRenderGlobal::ImmediateCommandList.EndRecord();

	SAFE_UNINIT_CONTAINER(m_HiZMinRenderPass);
	SAFE_UNINIT_CONTAINER(m_HiZMaxRenderPass);

	m_HiZMinRenderPass.resize(m_NumMips);
	m_HiZMaxRenderPass.resize(m_NumMips);

	for (uint32_t mipmap = 0; mipmap < m_NumMips; ++mipmap)
	{
		KRenderGlobal::RenderDevice->CreateRenderPass(m_HiZMinRenderPass[mipmap]);
		m_HiZMinRenderPass[mipmap]->SetColorAttachment(0, m_HiZMinBuffer->GetFrameBuffer());
		m_HiZMinRenderPass[mipmap]->SetClearColor(0, { 0.0f, 0.0f, 0.0f, 0.0f });
		m_HiZMinRenderPass[mipmap]->SetOpColor(0, LO_DONT_CARE, SO_STORE);
		m_HiZMinRenderPass[mipmap]->InitInlineColor(mipmap);

		KRenderGlobal::RenderDevice->CreateRenderPass(m_HiZMaxRenderPass[mipmap]);
		m_HiZMaxRenderPass[mipmap]->SetColorAttachment(0, m_HiZMaxBuffer->GetFrameBuffer());
		m_HiZMaxRenderPass[mipmap]->SetClearColor(0, { 0.0f, 0.0f, 0.0f, 0.0f });
		m_HiZMaxRenderPass[mipmap]->SetOpColor(0, LO_DONT_CARE, SO_STORE);
		m_HiZMaxRenderPass[mipmap]->InitInlineColor(mipmap);
	}

	m_HiZSampler.Release();

	KSamplerDescription desc;
	desc.minFilter = desc.magFilter = FM_NEAREST;
	desc.addressU = desc.addressV = desc.addressW = AM_CLAMP_TO_EDGE;
	desc.minMipmap = 0;
	desc.maxMipmap = m_NumMips - 1;
	KRenderGlobal::SamplerManager.Acquire(desc, m_HiZSampler);

	InitializePipeline();

	// Odd extents require overlapping sample footprints. Keep the raster path there.
	KRenderDeviceProperties* properties = nullptr;
	if (KRenderOptimizations::Get().fusedHiZ && m_NumMips > ReductionLevels &&
		width % ReductionTile == 0 && height % ReductionTile == 0 &&
		KRenderGlobal::RenderDevice->QueryProperty(&properties) && properties && properties->r32fStorageImageSupport)
	{
		if (!InitReduction(m_FusedMin, m_HiZMinBuffer->GetFrameBuffer(), true) ||
			!InitReduction(m_FusedMax, m_HiZMaxBuffer->GetFrameBuffer(), false))
		{
			SAFE_UNINIT(m_FusedMin);
			SAFE_UNINIT(m_FusedMax);
		}
	}

	return true;
}

bool KHiZBuffer::Init(uint32_t width, uint32_t height)
{
	UnInit();

	KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "shading/quad.vert", m_QuadVS, KRenderGlobal::EnableAsyncShaderCompile);
	KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "shading/hiz_read.frag", m_ReadDepthFS, KRenderGlobal::EnableAsyncShaderCompile);
	KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "shading/hiz_build.frag", m_BuildHiZFS, KRenderGlobal::EnableAsyncShaderCompile);

	KRenderGlobal::RenderDevice->CreateRenderTarget(m_HiZMinBuffer);
	KRenderGlobal::RenderDevice->CreateRenderTarget(m_HiZMaxBuffer);

	KRenderGlobal::RenderDevice->CreatePipeline(m_ReadDepthPipeline);

	KSamplerDescription desc;

	desc.minFilter = FM_NEAREST;
	desc.magFilter = FM_NEAREST;
	KRenderGlobal::SamplerManager.Acquire(desc, m_ReadDepthSampler);

	desc.minFilter = FM_NEAREST;
	desc.magFilter = FM_NEAREST;
	KRenderGlobal::SamplerManager.Acquire(desc, m_HiZBuildSampler);

	Resize(width, height);

	return true;
}

bool KHiZBuffer::UnInit()
{
	SAFE_UNINIT(m_FusedMin);
	SAFE_UNINIT(m_FusedMax);
	m_QuadVS.Release();
	m_ReadDepthFS.Release();
	m_BuildHiZFS.Release();
	m_ReadDepthSampler.Release();
	m_HiZBuildSampler.Release();
	m_HiZSampler.Release();
	SAFE_UNINIT(m_HiZMinBuffer);
	SAFE_UNINIT(m_HiZMaxBuffer);
	SAFE_UNINIT(m_ReadDepthPipeline);
	SAFE_UNINIT_CONTAINER(m_BuildHiZMinPipelines);
	SAFE_UNINIT_CONTAINER(m_BuildHiZMaxPipelines);

	SAFE_UNINIT_CONTAINER(m_HiZMinRenderPass);
	SAFE_UNINIT_CONTAINER(m_HiZMaxRenderPass);

	m_NumMips = 0;
	m_HiZWidth = 0;
	m_HiZHeight = 0;
	return true;
}

bool KHiZBuffer::Construct(KRHICommandList& commandList)
{
	m_ViewCamera = KRenderGlobal::Renderer.GetCamera();
	m_ViewScene = KRenderGlobal::Renderer.GetScene();
	m_ViewProjection = KRenderGlobal::Renderer.GetViewFrameState().camera.VIEW_PROJ;
	m_ViewFrameNumber = KRenderGlobal::CurrentFrameNum;
	m_ViewValid = true;
	commandList.BeginDebugMarker("HiZMinBuild", glm::vec4(1));
	for (uint32_t i = 0; i < m_NumMips; ++i)
	{
		if (i == 0)
		{
			KRenderCommand command;
			command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
			command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
			command.indexDraw = true;

			IKRenderPassPtr renderPass = m_HiZMinRenderPass[i];

			commandList.BeginDebugMarker("HiZMinInit", glm::vec4(1));

			commandList.BeginRenderPass(renderPass, SUBPASS_CONTENTS_INLINE);
			commandList.SetViewport(renderPass->GetViewPort());

			command.pipeline = m_ReadDepthPipeline;
			command.pipeline->GetHandle(renderPass, command.pipelineHandle);

			struct ObjectData
			{
				glm::vec4 sampleScaleBias;
				int32_t minBuild;
			} objectData;

			IKFrameBufferPtr srcBuffer = KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer();
			IKFrameBufferPtr destBuffer = m_HiZMinBuffer->GetFrameBuffer();

			objectData.sampleScaleBias.x = (float)srcBuffer->GetWidth();
			objectData.sampleScaleBias.y = (float)srcBuffer->GetHeight();
			objectData.sampleScaleBias.z = (0.5f / destBuffer->GetWidth()) * srcBuffer->GetWidth();
			objectData.sampleScaleBias.w = (0.5f / destBuffer->GetHeight()) * srcBuffer->GetHeight();

			objectData.minBuild = true;

			KDynamicConstantBufferUsage objectUsage;

			objectUsage.binding = SHADER_BINDING_OBJECT;
			objectUsage.range = sizeof(objectData);

			KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

			command.dynamicConstantUsages = { objectUsage };

			objectUsage.binding = SHADER_BINDING_OBJECT;
			objectUsage.range = sizeof(objectData);

			KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

			command.dynamicConstantUsages = { objectUsage };

			commandList.Render(command);

			commandList.EndRenderPass();
			commandList.EndDebugMarker();
			if (m_FusedMin)
			{
				ReduceMips(commandList, m_HiZMinBuffer->GetFrameBuffer(), m_FusedMin);
				i = ReductionLevels;
			}
			else
			{
				commandList.TransitionMipmap(m_HiZMinBuffer->GetFrameBuffer(), i, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
			}
		}
		else
		{
			KRenderCommand command;
			command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
			command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
			command.indexDraw = true;

			IKRenderPassPtr renderPass = m_HiZMinRenderPass[i];

			commandList.BeginDebugMarker("HiZMinBuild_" + std::to_string(i), glm::vec4(1));

			commandList.BeginRenderPass(renderPass, SUBPASS_CONTENTS_INLINE);
			commandList.SetViewport(renderPass->GetViewPort());

			command.pipeline = m_BuildHiZMinPipelines[i - 1];
			command.pipeline->GetHandle(renderPass, command.pipelineHandle);

			struct ObjectData
			{
				int32_t minBuild;
			} objectData;
			objectData.minBuild = true;

			KDynamicConstantBufferUsage objectUsage;
			objectUsage.binding = SHADER_BINDING_OBJECT;
			objectUsage.range = sizeof(objectData);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

			command.dynamicConstantUsages.push_back(objectUsage);

			commandList.Render(command);

			commandList.EndRenderPass();
			commandList.EndDebugMarker();
			commandList.TransitionMipmap(m_HiZMinBuffer->GetFrameBuffer(), i, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
		}
	}
	commandList.EndDebugMarker();

	commandList.BeginDebugMarker("HiZMaxBuild", glm::vec4(1));
	for (uint32_t i = 0; i < m_NumMips; ++i)
	{
		if (i == 0)
		{
			KRenderCommand command;
			command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
			command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
			command.indexDraw = true;

			IKRenderPassPtr renderPass = m_HiZMaxRenderPass[i];

			commandList.BeginDebugMarker("HiZMaxInit", glm::vec4(1));

			commandList.BeginRenderPass(renderPass, SUBPASS_CONTENTS_INLINE);
			commandList.SetViewport(renderPass->GetViewPort());

			command.pipeline = m_ReadDepthPipeline;
			command.pipeline->GetHandle(renderPass, command.pipelineHandle);

			struct ObjectData
			{
				glm::vec4 sampleScaleBias;
				int32_t minBuild;
			} objectData;

			IKFrameBufferPtr srcBuffer = KRenderGlobal::GBuffer.GetDepthStencilTarget()->GetFrameBuffer();
			IKFrameBufferPtr destBuffer = m_HiZMinBuffer->GetFrameBuffer();

			objectData.sampleScaleBias.x = (float)srcBuffer->GetWidth();
			objectData.sampleScaleBias.y = (float)srcBuffer->GetHeight();
			objectData.sampleScaleBias.z = (0.5f / destBuffer->GetWidth()) * srcBuffer->GetWidth();
			objectData.sampleScaleBias.w = (0.5f / destBuffer->GetHeight()) * srcBuffer->GetHeight();

			objectData.minBuild = false;

			KDynamicConstantBufferUsage objectUsage;
			objectUsage.binding = SHADER_BINDING_OBJECT;
			objectUsage.range = sizeof(objectData);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

			command.dynamicConstantUsages.push_back(objectUsage);

			commandList.Render(command);

			commandList.EndRenderPass();
			commandList.EndDebugMarker();
			if (m_FusedMax)
			{
				ReduceMips(commandList, m_HiZMaxBuffer->GetFrameBuffer(), m_FusedMax);
				i = ReductionLevels;
			}
			else
			{
				commandList.TransitionMipmap(m_HiZMaxBuffer->GetFrameBuffer(), i, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
			}
		}
		else
		{
			KRenderCommand command;
			command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
			command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
			command.indexDraw = true;

			IKRenderPassPtr renderPass = m_HiZMaxRenderPass[i];

			commandList.BeginDebugMarker("HiZMaxBuild_" + std::to_string(i), glm::vec4(1));

			commandList.BeginRenderPass(renderPass, SUBPASS_CONTENTS_INLINE);
			commandList.SetViewport(renderPass->GetViewPort());

			command.pipeline = m_BuildHiZMaxPipelines[i - 1];
			command.pipeline->GetHandle(renderPass, command.pipelineHandle);

			struct ObjectData
			{
				int32_t minBuild;
			} objectData;
			objectData.minBuild = false;

			KDynamicConstantBufferUsage objectUsage;
			objectUsage.binding = SHADER_BINDING_OBJECT;
			objectUsage.range = sizeof(objectData);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

			command.dynamicConstantUsages.push_back(objectUsage);

			commandList.Render(command);

			commandList.EndRenderPass();
			commandList.EndDebugMarker();
			commandList.TransitionMipmap(m_HiZMaxBuffer->GetFrameBuffer(), i, PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
		}
	}
	commandList.EndDebugMarker();

	return true;
}

bool KHiZBuffer::Reload()
{
	if (m_FusedMin && !m_FusedMin->Reload()) return false;
	if (m_FusedMax && !m_FusedMax->Reload()) return false;
	if (m_QuadVS)
		m_QuadVS->Reload();
	if (m_ReadDepthFS)
		m_ReadDepthFS->Reload();
	if (m_BuildHiZFS)
		m_BuildHiZFS->Reload();
	if (m_ReadDepthPipeline)
	{
		m_ReadDepthPipeline->Reload(false);
	}
	for (IKPipelinePtr& pipeline : m_BuildHiZMinPipelines)
	{
		pipeline->Reload(false);
	}
	for (IKPipelinePtr& pipeline : m_BuildHiZMaxPipelines)
	{
		pipeline->Reload(false);
	}
	return true;
}
