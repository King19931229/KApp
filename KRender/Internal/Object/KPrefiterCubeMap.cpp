#include "KPrefiterCubeMap.h"

#include "Interface/IKRenderDevice.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKPipeline.h"
#include "Interface/IKBuffer.h"
#include "Interface/IKTexture.h"
#include "Interface/IKSampler.h"

#include "Internal/KConstantGlobal.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Interface/IKLog.h"

#include <algorithm>
#include <cmath>

constexpr uint32_t KPrefilerCubeMap::ENV_CUBEMAP_SIZE;
constexpr uint32_t KPrefilerCubeMap::DIFFUSE_CUBEMAP_SIZE;
constexpr uint32_t KPrefilerCubeMap::DEFAULT_SPECULAR_SIZE;
constexpr uint32_t KPrefilerCubeMap::COMPUTE_GROUP_SIZE;

namespace
{
	struct EnvConvertUBO
	{
		glm::vec4 params = glm::vec4(0.0f); // x = yawRad, y = intensity, z = srgbToLinear, w = 0
	};

	struct SpecularFilterUBO
	{
		glm::vec4 params = glm::vec4(0.0f); // x = roughness, y = envRes, z = sampleCount, w = maxEnvMip
	};
}

KPrefilerCubeMap::KPrefilerCubeMap()
{
}

KPrefilerCubeMap::~KPrefilerCubeMap()
{
	ASSERT_RESULT(!m_Initialized);
}

bool KPrefilerCubeMap::ComputeIntegrateBRDF(IKRenderDevice* renderDevice)
{
	renderDevice->CreateRenderTarget(m_IntegrateBRDFTarget);
	renderDevice->CreateRenderPass(m_IntegrateBRDFPass);
	if (!m_IntegrateBRDFTarget || !m_IntegrateBRDFPass ||
		!m_IntegrateBRDFTarget->InitFromColor(512, 512, 1, 1, PF_R16G16_FLOAT) ||
		!m_IntegrateBRDFTarget->GetFrameBuffer())
	{
		return false;
	}
	m_IntegrateBRDFTarget->GetFrameBuffer()->SetDebugName("IntegrateBRDF");
	m_IntegrateBRDFPass->SetColorAttachment(0, m_IntegrateBRDFTarget->GetFrameBuffer());
	m_IntegrateBRDFPass->SetClearColor(0, { 0.0f, 0.0f, 0.0f, 0.0f });
	if (!m_IntegrateBRDFPass->Init())
	{
		return false;
	}

	renderDevice->CreateSampler(m_IntegrateBRDFSampler);
	if (!m_IntegrateBRDFSampler)
	{
		return false;
	}
	m_IntegrateBRDFSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_IntegrateBRDFSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	if (!m_IntegrateBRDFSampler->Init(0, 0))
	{
		return false;
	}

	VertexFormat formats[] = { VF_SCREENQUAD_POS };
	KShaderMap brdfShaderMap;
	KShaderMapInitContext initContext = { "postprocess/screenquad.vert", "pbr/integrate_brdf.frag" };
	if (!brdfShaderMap.Init(initContext, false))
	{
		return false;
	}

	IKPipelinePtr pipeline;
	renderDevice->CreatePipeline(pipeline);
	if (!pipeline)
	{
		brdfShaderMap.UnInit();
		return false;
	}
	pipeline->SetVertexBinding(formats, ARRAY_SIZE(formats));
	pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
	pipeline->SetBlendEnable(false);
	pipeline->SetCullMode(CM_NONE);
	pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
	pipeline->SetPolygonMode(PM_FILL);
	pipeline->SetColorWrite(true, true, true, true);
	pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, false, false);
	pipeline->SetShader(ST_VERTEX, brdfShaderMap.GetVSShader(formats, ARRAY_SIZE(formats)));
	pipeline->SetShader(ST_FRAGMENT, brdfShaderMap.GetFSShader(formats, ARRAY_SIZE(formats), nullptr));
	pipeline->SetDebugName("IntegrateBRDFPipeline");
	if (!pipeline->Init())
	{
		brdfShaderMap.UnInit();
		return false;
	}

	KRenderCommand command;
	command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
	command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
	command.pipeline = pipeline;
	if (!command.pipeline->GetHandle(m_IntegrateBRDFPass, command.pipelineHandle))
	{
		pipeline->UnInit();
		brdfShaderMap.UnInit();
		return false;
	}
	command.indexDraw = true;

	KRHIImmediateCommandList& immediateCommandList = KRenderGlobal::ImmediateCommandList;
	immediateCommandList.BeginRecord();
	immediateCommandList.BeginDebugMarker("ComputeIntegrateBRDF", glm::vec4(1.0f));
	immediateCommandList.BeginRenderPass(m_IntegrateBRDFPass, SUBPASS_CONTENTS_INLINE);
	immediateCommandList.SetViewport(m_IntegrateBRDFPass->GetViewPort());
	immediateCommandList.Render(command);
	immediateCommandList.EndRenderPass();
	immediateCommandList.Transition(m_IntegrateBRDFTarget->GetFrameBuffer(),
		PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
	immediateCommandList.EndDebugMarker();
	immediateCommandList.EndRecord();

	pipeline->UnInit();
	brdfShaderMap.UnInit();
	return true;
}

bool KPrefilerCubeMap::InitComputePipelines(IKRenderDevice* renderDevice)
{
	UnInitComputePipelines();

	if (!m_EnvCubeMap || !m_DiffuseIrradianceMap || !m_SpecularIrradianceMap ||
		!m_EnvCubeMap->GetFrameBuffer() || !m_DiffuseIrradianceMap->GetFrameBuffer() || !m_SpecularIrradianceMap->GetFrameBuffer() ||
		!m_DummyCubeMap || !m_Dummy2DTexture || !m_DummyCubeMap->GetFrameBuffer() || !m_Dummy2DTexture->GetFrameBuffer())
	{
		return false;
	}

	// 1. EnvCubeMap mipchain downsample pipelines (mip 0->1, 1->2, ..., N-2->N-1)
	const uint32_t envMips = m_EnvCubeMap->GetMipmaps();
	if (envMips > 1)
	{
		m_EnvDownsamplePipelines.resize(envMips - 1);
		for (uint32_t mip = 1; mip < envMips; ++mip)
		{
			IKComputePipelinePtr& pipe = m_EnvDownsamplePipelines[mip - 1];
			renderDevice->CreateComputePipeline(pipe);
			pipe->BindStorageImage(0, m_EnvCubeMap->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_IN, mip - 1, false);
			pipe->BindStorageImage(1, m_EnvCubeMap->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, mip, false);
			if (!pipe->Init("sky/env_downsample.comp", KShaderCompileEnvironment()))
			{
				KG_LOGE(LM_RENDER, "Failed to initialize sky/env_downsample.comp for mip %u", mip);
				UnInitComputePipelines();
				return false;
			}
		}
	}

	// 2. Diffuse irradiance convolution pipeline (32x32x6)
	renderDevice->CreateComputePipeline(m_DiffuseComputePipeline);
	m_DiffuseComputePipeline->BindSampler(0, m_EnvCubeMap->GetFrameBuffer(), m_EnvCubeSampler, false);
	m_DiffuseComputePipeline->BindStorageImage(1, m_DiffuseIrradianceMap->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	if (!m_DiffuseComputePipeline->Init("sky/ibl_diffuse.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize sky/ibl_diffuse.comp");
		UnInitComputePipelines();
		return false;
	}

	// 3. Specular GGX prefilter pipelines (one per mip level of m_SpecularIrradianceMap)
	const uint32_t specMips = m_SpecularIrradianceMap->GetMipmaps();
	m_SpecularMipmaps = specMips;
	m_SpecularComputePipelines.resize(specMips);
	for (uint32_t mip = 0; mip < specMips; ++mip)
	{
		IKComputePipelinePtr& pipe = m_SpecularComputePipelines[mip];
		renderDevice->CreateComputePipeline(pipe);
		pipe->BindSampler(0, m_EnvCubeMap->GetFrameBuffer(), m_EnvCubeSampler, false);
		pipe->BindStorageImage(1, m_SpecularIrradianceMap->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, mip, false);
		pipe->BindDynamicUniformBuffer(2);
		if (!pipe->Init("sky/ibl_specular.comp", KShaderCompileEnvironment()))
		{
			KG_LOGE(LM_RENDER, "Failed to initialize sky/ibl_specular.comp for mip %u", mip);
			UnInitComputePipelines();
			return false;
		}
	}

	// 4. Source -> EnvCubeMap mip 0 conversion pipelines
	renderDevice->CreateComputePipeline(m_CopyCubePipeline);
	m_CopyCubePipeline->BindSampler(0, m_DummyCubeMap->GetFrameBuffer(), m_DummySampler, true);
	m_CopyCubePipeline->BindStorageImage(1, m_EnvCubeMap->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_CopyCubePipeline->BindDynamicUniformBuffer(2);
	if (!m_CopyCubePipeline->Init("sky/env_from_cubemap.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize sky/env_from_cubemap.comp");
		UnInitComputePipelines();
		return false;
	}

	renderDevice->CreateComputePipeline(m_EquirectToCubePipeline);
	m_EquirectToCubePipeline->BindSampler(0, m_Dummy2DTexture->GetFrameBuffer(), m_DummySampler, true);
	m_EquirectToCubePipeline->BindStorageImage(1, m_EnvCubeMap->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_EquirectToCubePipeline->BindDynamicUniformBuffer(2);
	if (!m_EquirectToCubePipeline->Init("sky/env_from_equirect.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize sky/env_from_equirect.comp");
		UnInitComputePipelines();
		return false;
	}

	renderDevice->CreateComputePipeline(m_SixFaceToCubePipeline);
	for (uint32_t face = 0; face < 6; ++face)
	{
		m_SixFaceToCubePipeline->BindSampler(face, m_Dummy2DTexture->GetFrameBuffer(), m_DummySampler, true);
	}
	m_SixFaceToCubePipeline->BindStorageImage(6, m_EnvCubeMap->GetFrameBuffer(), PF_R16G16B16A16_FLOAT, COMPUTE_RESOURCE_OUT, 0, false);
	m_SixFaceToCubePipeline->BindDynamicUniformBuffer(7);
	if (!m_SixFaceToCubePipeline->Init("sky/env_from_sixface.comp", KShaderCompileEnvironment()))
	{
		KG_LOGE(LM_RENDER, "Failed to initialize sky/env_from_sixface.comp");
		UnInitComputePipelines();
		return false;
	}

	return true;
}

void KPrefilerCubeMap::UnInitComputePipelines()
{
	for (auto& pipe : m_EnvDownsamplePipelines)
	{
		SAFE_UNINIT(pipe);
	}
	m_EnvDownsamplePipelines.clear();

	SAFE_UNINIT(m_DiffuseComputePipeline);

	for (auto& pipe : m_SpecularComputePipelines)
	{
		SAFE_UNINIT(pipe);
	}
	m_SpecularComputePipelines.clear();

	SAFE_UNINIT(m_CopyCubePipeline);
	SAFE_UNINIT(m_EquirectToCubePipeline);
	SAFE_UNINIT(m_SixFaceToCubePipeline);
}

bool KPrefilerCubeMap::Init(uint32_t width, uint32_t height, uint32_t mipmaps, const char* cubemapPath)
{
	UnInit();

	IKRenderDevice* renderDevice = KRenderGlobal::RenderDevice;
	if (!renderDevice)
	{
		return false;
	}

	const uint32_t requestedSize = std::max(width, height);
	m_SpecularSize = (requestedSize >= 16u) ? requestedSize : DEFAULT_SPECULAR_SIZE;
	(void)mipmaps; // Full mipchain is generated for m_SpecularSize and synced into m_SpecularMipmaps below.

	// 1. Unified Environment Cubemap (256x256, full mipchain, RGBA16F)
	renderDevice->CreateTexture(m_EnvCubeMap);
	if (!m_EnvCubeMap ||
		!m_EnvCubeMap->InitMemoryFromData(nullptr, "UnifiedEnvCubeMap", ENV_CUBEMAP_SIZE, ENV_CUBEMAP_SIZE, 1,
			PF_R16G16B16A16_FLOAT, true, true, false) ||
		!m_EnvCubeMap->InitDevice(false) ||
		!m_EnvCubeMap->GetFrameBuffer())
	{
		UnInit();
		return false;
	}
	m_EnvCubeMap->GetFrameBuffer()->SetDebugName("UnifiedEnvCubeMap");

	renderDevice->CreateSampler(m_EnvCubeSampler);
	if (!m_EnvCubeSampler)
	{
		UnInit();
		return false;
	}
	m_EnvCubeSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_EnvCubeSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	if (!m_EnvCubeSampler->Init(0, std::max<uint32_t>(m_EnvCubeMap->GetMipmaps(), 1u) - 1u))
	{
		UnInit();
		return false;
	}

	// 2. Diffuse Irradiance Cubemap (32x32, 1 mip, RGBA16F)
	renderDevice->CreateTexture(m_DiffuseIrradianceMap);
	if (!m_DiffuseIrradianceMap ||
		!m_DiffuseIrradianceMap->InitMemoryFromData(nullptr, "DiffuseIrradianceMap", DIFFUSE_CUBEMAP_SIZE, DIFFUSE_CUBEMAP_SIZE, 1,
			PF_R16G16B16A16_FLOAT, true, false, false) ||
		!m_DiffuseIrradianceMap->InitDevice(false) ||
		!m_DiffuseIrradianceMap->GetFrameBuffer())
	{
		UnInit();
		return false;
	}
	m_DiffuseIrradianceMap->GetFrameBuffer()->SetDebugName("DiffuseIrradianceMap");

	renderDevice->CreateSampler(m_DiffuseIrradianceSampler);
	if (!m_DiffuseIrradianceSampler)
	{
		UnInit();
		return false;
	}
	m_DiffuseIrradianceSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_DiffuseIrradianceSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	if (!m_DiffuseIrradianceSampler->Init(0, std::max<uint32_t>(m_DiffuseIrradianceMap->GetMipmaps(), 1u) - 1u))
	{
		UnInit();
		return false;
	}

	// 3. Specular Irradiance Cubemap (m_SpecularSize x m_SpecularSize, full mipchain, RGBA16F)
	renderDevice->CreateTexture(m_SpecularIrradianceMap);
	if (!m_SpecularIrradianceMap ||
		!m_SpecularIrradianceMap->InitMemoryFromData(nullptr, "SpecularIrradianceMap", m_SpecularSize, m_SpecularSize, 1,
			PF_R16G16B16A16_FLOAT, true, true, false) ||
		!m_SpecularIrradianceMap->InitDevice(false) ||
		!m_SpecularIrradianceMap->GetFrameBuffer())
	{
		UnInit();
		return false;
	}
	m_SpecularIrradianceMap->GetFrameBuffer()->SetDebugName("SpecularIrradianceMap");
	m_SpecularMipmaps = m_SpecularIrradianceMap->GetMipmaps();

	renderDevice->CreateSampler(m_SpecularIrradianceSampler);
	if (!m_SpecularIrradianceSampler)
	{
		UnInit();
		return false;
	}
	m_SpecularIrradianceSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_SpecularIrradianceSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	if (!m_SpecularIrradianceSampler->Init(0, std::max<uint32_t>(m_SpecularMipmaps, 1u) - 1u))
	{
		UnInit();
		return false;
	}

	// 4. Dummy textures for safe unbound compute descriptor slots
	const uint32_t blackPixel[6] = { 0, 0, 0, 0, 0, 0 };
	renderDevice->CreateTexture(m_DummyCubeMap);
	if (!m_DummyCubeMap ||
		!m_DummyCubeMap->InitMemoryFromData(blackPixel, "IBLDummyCube", 1, 1, 1, PF_R8G8B8A8_UNORM, true, false, false) ||
		!m_DummyCubeMap->InitDevice(false))
	{
		UnInit();
		return false;
	}

	renderDevice->CreateTexture(m_Dummy2DTexture);
	if (!m_Dummy2DTexture ||
		!m_Dummy2DTexture->InitMemoryFromData(blackPixel, "IBLDummy2D", 1, 1, 1, PF_R8G8B8A8_UNORM, false, false, false) ||
		!m_Dummy2DTexture->InitDevice(false))
	{
		UnInit();
		return false;
	}

	renderDevice->CreateSampler(m_DummySampler);
	if (!m_DummySampler)
	{
		UnInit();
		return false;
	}
	m_DummySampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_DummySampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	if (!m_DummySampler->Init(0, 0))
	{
		UnInit();
		return false;
	}

	// 5. Compute BRDF LUT once + initialize persistent IBL compute pipelines
	if (!ComputeIntegrateBRDF(renderDevice) || !InitComputePipelines(renderDevice))
	{
		UnInit();
		return false;
	}

	m_Initialized = true;

	// 6. Optional initial synchronous bake if caller provided a cubemap path directly
	if (cubemapPath && cubemapPath[0])
	{
		IKTexturePtr initCube;
		IKSamplerPtr initSampler;
		renderDevice->CreateTexture(initCube);
		if (initCube && initCube->InitMemoryFromFile(cubemapPath, true, false))
		{
			if (initCube->GetTextureType() == TT_TEXTURE_CUBE_MAP && initCube->InitDevice(false))
			{
				renderDevice->CreateSampler(initSampler);
				if (initSampler)
				{
					initSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
					initSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
					if (initSampler->Init(0, std::max<uint32_t>(initCube->GetMipmaps(), 1u) - 1u))
					{
						BakeInitialFromCubemap(initCube->GetFrameBuffer(), initSampler);
					}
					SAFE_UNINIT(initSampler);
				}
			}
			else
			{
				KG_LOGW(LM_RENDER, "KPrefilerCubeMap::Init: '%s' is not a cubemap texture; skipping initial bake", cubemapPath);
			}
		}
		SAFE_UNINIT(initCube);
	}

	return true;
}

bool KPrefilerCubeMap::BakeInitialFromCubemap(IKFrameBufferPtr srcCube, IKSamplerPtr srcSampler,
	float yawRad, float intensity, bool srgbToLinear)
{
	if (!m_Initialized || !srcCube || !srcSampler || !m_CopyCubePipeline)
	{
		return false;
	}

	EnvConvertUBO ubo;
	ubo.params = glm::vec4(yawRad, intensity, srgbToLinear ? 1.0f : 0.0f, 0.0f);
	KDynamicConstantBufferUsage copyUsage;
	copyUsage.binding = 2;
	copyUsage.range = sizeof(ubo);
	if (!KRenderGlobal::DynamicConstantBufferManager.Alloc(&ubo, copyUsage))
	{
		return false;
	}

	m_CopyCubePipeline->BindSampler(0, srcCube, srcSampler, true);

	auto& imm = KRenderGlobal::ImmediateCommandList;
	imm.BeginRecord();
	imm.BeginDebugMarker("IBL_InitialBake", glm::vec4(0.3f, 0.7f, 1.0f, 1.0f));
	imm.Transition(m_EnvCubeMap->GetFrameBuffer(),
		PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_SHADER_READ_ONLY,
		IMAGE_LAYOUT_GENERAL);

	const uint32_t envGroups = (ENV_CUBEMAP_SIZE + COMPUTE_GROUP_SIZE - 1u) / COMPUTE_GROUP_SIZE;
	imm.Execute(m_CopyCubePipeline, envGroups, envGroups, 6u, &copyUsage);
	const bool ok = RecordEnvMipmapsAndIBL(imm, false);

	imm.EndDebugMarker();
	imm.EndRecord();

	// Immediately restore dummy binding so pipeline never retains caller texture handles
	m_CopyCubePipeline->BindSampler(0, m_DummyCubeMap->GetFrameBuffer(), m_DummySampler, true);
	return ok;
}

bool KPrefilerCubeMap::UnInit()
{
	m_Initialized = false;
	UnInitComputePipelines();

	SAFE_UNINIT(m_DummySampler);
	SAFE_UNINIT(m_Dummy2DTexture);
	SAFE_UNINIT(m_DummyCubeMap);

	SAFE_UNINIT(m_EnvCubeMap);
	SAFE_UNINIT(m_EnvCubeSampler);
	SAFE_UNINIT(m_DiffuseIrradianceMap);
	SAFE_UNINIT(m_DiffuseIrradianceSampler);
	SAFE_UNINIT(m_SpecularIrradianceMap);
	SAFE_UNINIT(m_SpecularIrradianceSampler);
	SAFE_UNINIT(m_IntegrateBRDFSampler);
	SAFE_UNINIT(m_IntegrateBRDFPass);
	SAFE_UNINIT(m_IntegrateBRDFTarget);
	return true;
}

bool KPrefilerCubeMap::Reload()
{
	if (!m_Initialized) return false;
	for (auto& pipe : m_EnvDownsamplePipelines)
	{
		if (pipe) pipe->Reload(true);
	}
	if (m_DiffuseComputePipeline) m_DiffuseComputePipeline->Reload(true);
	for (auto& pipe : m_SpecularComputePipelines)
	{
		if (pipe) pipe->Reload(true);
	}
	if (m_CopyCubePipeline) m_CopyCubePipeline->Reload(true);
	if (m_EquirectToCubePipeline) m_EquirectToCubePipeline->Reload(true);
	if (m_SixFaceToCubePipeline) m_SixFaceToCubePipeline->Reload(true);
	return true;
}

bool KPrefilerCubeMap::DispatchSourceToEnvAndIBL(KRHICommandList& commandList, IKComputePipelinePtr& pipeline, uint32_t uboBinding,
	float yawRad, float intensity, bool srgbToLinear, bool fastMode)
{
	EnvConvertUBO ubo;
	ubo.params = glm::vec4(yawRad, intensity, srgbToLinear ? 1.0f : 0.0f, 0.0f);
	KDynamicConstantBufferUsage usage;
	usage.binding = uboBinding;
	usage.range = sizeof(ubo);
	if (!KRenderGlobal::DynamicConstantBufferManager.Alloc(&ubo, usage))
	{
		return false;
	}

	commandList.Transition(m_EnvCubeMap->GetFrameBuffer(),
		PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_SHADER_READ_ONLY,
		IMAGE_LAYOUT_GENERAL);

	const uint32_t gx = (ENV_CUBEMAP_SIZE + COMPUTE_GROUP_SIZE - 1u) / COMPUTE_GROUP_SIZE;
	commandList.Execute(pipeline, gx, gx, 6u, &usage);

	return GenerateEnvMipmapsAndIBL(commandList, fastMode);
}

bool KPrefilerCubeMap::UpdateFromCubemap(KRHICommandList& commandList, IKFrameBufferPtr srcCube, IKSamplerPtr srcSampler,
	float yawRad, float intensity, bool srgbToLinear, bool fastMode)
{
	if (!m_Initialized || !srcCube || !srcSampler || !m_CopyCubePipeline)
	{
		return false;
	}

	commandList.BeginDebugMarker("IBL_UpdateFromCubemap", glm::vec4(0.3f, 0.7f, 1.0f, 1.0f));
	commandList.SetSampler(m_CopyCubePipeline, 0, srcCube, srcSampler);
	const bool ok = DispatchSourceToEnvAndIBL(commandList, m_CopyCubePipeline, 2u, yawRad, intensity, srgbToLinear, fastMode);
	// Restore dummy binding so m_CopyCubePipeline never retains a destroyed handle after caller retires srcCube
	commandList.SetSampler(m_CopyCubePipeline, 0, m_DummyCubeMap->GetFrameBuffer(), m_DummySampler);
	commandList.EndDebugMarker();
	return ok;
}

bool KPrefilerCubeMap::UpdateFromEquirect(KRHICommandList& commandList, IKFrameBufferPtr src2D, IKSamplerPtr srcSampler,
	float yawRad, float intensity, bool srgbToLinear, bool fastMode)
{
	if (!m_Initialized || !src2D || !srcSampler || !m_EquirectToCubePipeline)
	{
		return false;
	}

	commandList.BeginDebugMarker("IBL_UpdateFromEquirect", glm::vec4(0.3f, 0.7f, 1.0f, 1.0f));
	commandList.SetSampler(m_EquirectToCubePipeline, 0, src2D, srcSampler);
	const bool ok = DispatchSourceToEnvAndIBL(commandList, m_EquirectToCubePipeline, 2u, yawRad, intensity, srgbToLinear, fastMode);
	commandList.SetSampler(m_EquirectToCubePipeline, 0, m_Dummy2DTexture->GetFrameBuffer(), m_DummySampler);
	commandList.EndDebugMarker();
	return ok;
}

bool KPrefilerCubeMap::UpdateFromSixFaces(KRHICommandList& commandList, const std::array<IKFrameBufferPtr, 6>& faces, IKSamplerPtr srcSampler,
	float yawRad, float intensity, bool srgbToLinear, bool fastMode)
{
	if (!m_Initialized || !srcSampler || !m_SixFaceToCubePipeline)
	{
		return false;
	}

	commandList.BeginDebugMarker("IBL_UpdateFromSixFaces", glm::vec4(0.3f, 0.7f, 1.0f, 1.0f));
	for (uint32_t i = 0; i < 6; ++i)
	{
		IKFrameBufferPtr fb = faces[i] ? faces[i] : m_Dummy2DTexture->GetFrameBuffer();
		commandList.SetSampler(m_SixFaceToCubePipeline, i, fb, srcSampler);
	}
	const bool ok = DispatchSourceToEnvAndIBL(commandList, m_SixFaceToCubePipeline, 7u, yawRad, intensity, srgbToLinear, fastMode);
	for (uint32_t i = 0; i < 6; ++i)
	{
		commandList.SetSampler(m_SixFaceToCubePipeline, i, m_Dummy2DTexture->GetFrameBuffer(), m_DummySampler);
	}
	commandList.EndDebugMarker();
	return ok;
}

template <typename TCommandList>
bool KPrefilerCubeMap::RecordEnvMipmapsAndIBL(TCommandList& commandList, bool fastMode)
{
	if (!m_Initialized || !m_EnvCubeMap || !m_DiffuseIrradianceMap || !m_SpecularIrradianceMap)
	{
		return false;
	}

	// 1. Downsample m_EnvCubeMap mip 0 -> 1 -> ... -> last (KVulkanComputePipeline inserts per-mip storage image barriers)
	const uint32_t envMips = m_EnvCubeMap->GetMipmaps();
	for (uint32_t mip = 1; mip < envMips; ++mip)
	{
		const uint32_t dstDim = std::max(1u, ENV_CUBEMAP_SIZE >> mip);
		const uint32_t groups = (dstDim + COMPUTE_GROUP_SIZE - 1u) / COMPUTE_GROUP_SIZE;
		commandList.Execute(m_EnvDownsamplePipelines[mip - 1], groups, groups, 6u);
	}

	// 2. Transition m_EnvCubeMap to SHADER_READ_ONLY for diffuse + specular sampling (and RT sky miss)
	commandList.Transition(m_EnvCubeMap->GetFrameBuffer(),
		PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_COMPUTE_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
		IMAGE_LAYOUT_GENERAL,
		IMAGE_LAYOUT_SHADER_READ_ONLY);

	// 3. Transition diffuse & specular outputs to GENERAL
	commandList.Transition(m_DiffuseIrradianceMap->GetFrameBuffer(),
		PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_SHADER_READ_ONLY,
		IMAGE_LAYOUT_GENERAL);
	commandList.Transition(m_SpecularIrradianceMap->GetFrameBuffer(),
		PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_SHADER_READ_ONLY,
		IMAGE_LAYOUT_GENERAL);

	// 4. Diffuse irradiance convolution (32x32 x 6, 128 cosine-weighted Fibonacci samples)
	{
		const uint32_t diffGroups = (DIFFUSE_CUBEMAP_SIZE + COMPUTE_GROUP_SIZE - 1u) / COMPUTE_GROUP_SIZE;
		commandList.Execute(m_DiffuseComputePipeline, diffGroups, diffGroups, 6u);
	}

	// 5. Specular GGX prefilter across all mip levels with roughness-adaptive sample budgets
	const uint32_t specMips = static_cast<uint32_t>(m_SpecularComputePipelines.size());
	const float maxEnvMip = static_cast<float>(std::max(envMips, 1u) - 1u);
	for (uint32_t mip = 0; mip < specMips; ++mip)
	{
		const uint32_t mipDim = std::max(1u, m_SpecularSize >> mip);
		const uint32_t groups = (mipDim + COMPUTE_GROUP_SIZE - 1u) / COMPUTE_GROUP_SIZE;
		const float roughness = (specMips > 1u)
			? (static_cast<float>(mip) / static_cast<float>(specMips - 1u))
			: 0.0f;

		float sampleCount = 64.0f;
		if (mip <= 1u)
		{
			sampleCount = fastMode ? 32.0f : 64.0f;
		}
		else if (mip <= 3u)
		{
			sampleCount = fastMode ? 48.0f : 96.0f;
		}
		else
		{
			sampleCount = fastMode ? 64.0f : 128.0f;
		}

		SpecularFilterUBO ubo;
		ubo.params = glm::vec4(roughness, static_cast<float>(ENV_CUBEMAP_SIZE), sampleCount, maxEnvMip);
		KDynamicConstantBufferUsage usage;
		usage.binding = 2;
		usage.range = sizeof(ubo);
		if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&ubo, usage))
		{
			commandList.Execute(m_SpecularComputePipelines[mip], groups, groups, 6u, &usage);
		}
	}

	// 6. Transition diffuse & specular back to SHADER_READ_ONLY for all downstream passes
	commandList.Transition(m_DiffuseIrradianceMap->GetFrameBuffer(),
		PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_GENERAL,
		IMAGE_LAYOUT_SHADER_READ_ONLY);
	commandList.Transition(m_SpecularIrradianceMap->GetFrameBuffer(),
		PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_GENERAL,
		IMAGE_LAYOUT_SHADER_READ_ONLY);

	m_IBLRevision.fetch_add(1, std::memory_order_release);
	return true;
}

bool KPrefilerCubeMap::GenerateEnvMipmapsAndIBL(KRHICommandList& commandList, bool fastMode)
{
	if (!m_Initialized)
	{
		return false;
	}
	commandList.BeginDebugMarker("IBL_FilterMipAndIrradiance", glm::vec4(0.2f, 0.8f, 0.9f, 1.0f));
	const bool ok = RecordEnvMipmapsAndIBL(commandList, fastMode);
	commandList.EndDebugMarker();
	return ok;
}
