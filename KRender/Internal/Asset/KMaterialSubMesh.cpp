#include "KMaterialSubMesh.h"
#include "KSubMesh.h"

#include "Interface/IKRenderDevice.h"
#include "Interface/IKPipeline.h"
#include "Interface/IKSampler.h"

#include "Internal/KRenderGlobal.h"
#include "KBase/Interface/IKLog.h"

KMaterialSubMesh::KMaterialSubMesh()
{
}

KMaterialSubMesh::~KMaterialSubMesh()
{
}

bool KMaterialSubMesh::CreateShadowPipeline()
{
	if (m_Material && m_Material->GetDesc() && (!m_Material->GetDesc()->castShadow || m_Material->GetDesc()->domain == KMaterialDomain::Custom)) return true;
	if (m_SubMesh && m_Material)
	{
		KShaderCompileEnvironment env;
		if (!m_Material->GetVertexCode().empty())
		{
			env.defines.Enable(KShaderDefine::KMatRuntime);
			env.includeSources.emplace_back("material_vertex_code.h", m_Material->GetVertexCode());
			if (!KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "shadow/local_shadow.vert", env, m_LocalDisplacedVS, false)) return false;
		}
		if (!KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "shadow/shadow.vert", env, m_ShadowVSShader, KRenderGlobal::EnableAsyncShaderCompile)) return false;
		ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "shadow/shadow.frag", m_ShadowFSShader, KRenderGlobal::EnableAsyncShaderCompile));

		for (RenderStage stage : {RENDER_STAGE_SHADOW_GEN})
		{
			IKPipelinePtr& pipeline = m_Pipelines[stage];
			assert(!pipeline);
			CreateFixedPipeline(stage, pipeline);
		}

		const KVertexData* vertexData = m_SubMesh->m_pVertexData;
		ASSERT_RESULT(vertexData);
		if (vertexData->vertexFormats.size() >= UINT32_MAX) return false;

		m_Pipelines[RENDER_STAGE_CASCADED_SHADOW_STATIC_GEN] = m_Material->CreateCSMPipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()), true);
		m_Pipelines[RENDER_STAGE_CASCADED_SHADOW_STATIC_GEN_INSTANCE] = m_Material->CreateCSMInstancePipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()), true);

		m_Pipelines[RENDER_STAGE_CASCADED_SHADOW_DYNAMIC_GEN] = m_Material->CreateCSMPipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()), false);
		m_Pipelines[RENDER_STAGE_CASCADED_SHADOW_DYNAMIC_GEN_INSTANCE] = m_Material->CreateCSMInstancePipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()), false);

		return m_Material->GetShadingMode() != MSM_OPAQUE ||
			(m_Pipelines[RENDER_STAGE_CASCADED_SHADOW_STATIC_GEN] &&
			 m_Pipelines[RENDER_STAGE_CASCADED_SHADOW_STATIC_GEN_INSTANCE] &&
			 m_Pipelines[RENDER_STAGE_CASCADED_SHADOW_DYNAMIC_GEN] &&
			 m_Pipelines[RENDER_STAGE_CASCADED_SHADOW_DYNAMIC_GEN_INSTANCE]);
	}
	return false;
}

bool KMaterialSubMesh::Init(KSubMeshPtr subMesh, KMaterialRef material)
{
	UnInit();
	if (!subMesh || !subMesh->m_pVertexData || !material) return false;
	if (BuildPipelines(subMesh, material)) return true;

	// Lazy compilation can first expose invalid material code at mesh attachment.
	// Never recurse if the fallback itself is invalid.
	KMaterialRef missing;
	if (!KRenderGlobal::MaterialManager.GetMissingMaterial(missing) || missing == material) return false;
	KG_LOGE(LM_RENDER, "Failed to build material %s, using Missing.kmat", material->GetPath().c_str());
	return BuildPipelines(subMesh, missing);
}

bool KMaterialSubMesh::BuildPipelines(const KSubMeshPtr& subMesh, const KMaterialRef& material)
{
	m_SubMesh = subMesh;
	m_Material = material;

	m_PipelineRevision = m_Material->GetPipelineRevision();
	m_TextureRevision = m_Material->GetTextureRevision();
	const auto& formats = m_SubMesh->m_pVertexData->vertexFormats;
	if (formats.size() > UINT32_MAX || !m_Material->PrewarmMeshShaders(formats.data(), static_cast<uint32_t>(formats.size())) ||
		!CreateMaterialPipeline() || !CreateShadowPipeline() || !CreateGBufferPipeline() || !CreateVoxelPipeline() || !CreateVirtualFeedbackPipeline())
	{
		UnInit();
		return false;
	}

	for (size_t i = 0; i < RENDER_STAGE_COUNT; ++i)
	{
		m_PipelinesPreqReady[i] = false;
	}

	return true;
}

bool KMaterialSubMesh::InitDebug(KSubMeshPtr subMesh, DebugPrimitive primtive)
{
	m_SubMesh = subMesh;

	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "debug.vert", m_DebugVSShader, KRenderGlobal::EnableAsyncShaderCompile));
	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "debug.frag", m_DebugFSShader, KRenderGlobal::EnableAsyncShaderCompile));

	RenderStage debugStage = RENDER_STAGE_UNKNOWN;
	switch (primtive)
	{
		case DEBUG_PRIMITIVE_LINE:
			debugStage = RENDER_STAGE_DEBUG_LINE;
			break;
		case DEBUG_PRIMITIVE_TRIANGLE:
			debugStage = RENDER_STAGE_DEBUG_TRIANGLE;
			break;
		default:
			assert(false && "impossible to reach");
			break;
	}

	IKPipelinePtr& pipeline = m_Pipelines[debugStage];
	assert(pipeline == nullptr);
	CreateFixedPipeline(debugStage, pipeline);

	return true;
}

bool KMaterialSubMesh::UnInit()
{
	m_SubMesh = nullptr;
	m_Material.Release();

	m_DebugVSShader.Release();
	m_DebugFSShader.Release();

	m_ShadowVSShader.Release();
	m_LocalDisplacedVS.Release();
	m_ShadowFSShader.Release();

	for (size_t i = 0; i < RENDER_STAGE_COUNT; ++i)
	{
		SAFE_UNINIT(m_Pipelines[i]);
		m_PipelinesPreqReady[i] = false;
	}

	return true;
}

bool KMaterialSubMesh::CreateMaterialPipeline()
{
	if (m_SubMesh && m_Material)
	{
		const KVertexData* vertexData = m_SubMesh->m_pVertexData;
		if (vertexData->vertexFormats.size() >= UINT32_MAX) return false;

		MaterialShadingMode shaingMode = m_Material->GetShadingMode();

		for (RenderStage stage : {RENDER_STAGE_OPAQUE, RENDER_STAGE_OPAQUE_INSTANCE, RENDER_STAGE_TRANSPRANT, RENDER_STAGE_TRANSPRANT_DEPTH_PEELING})
		{
			SAFE_UNINIT(m_Pipelines[stage]);
		}

		if (shaingMode == MSM_OPAQUE)
		{
			m_Pipelines[RENDER_STAGE_OPAQUE] = m_Material->CreatePipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
			m_Pipelines[RENDER_STAGE_OPAQUE_INSTANCE] = m_Material->CreateInstancePipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
			return m_Pipelines[RENDER_STAGE_OPAQUE] && m_Pipelines[RENDER_STAGE_OPAQUE_INSTANCE];
		}
		else
		{
			m_Pipelines[RENDER_STAGE_TRANSPRANT] = m_Material->CreatePipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));

			if (m_Material->GetDesc() && m_Material->GetDesc()->domain == KMaterialDomain::Custom) return !!m_Pipelines[RENDER_STAGE_TRANSPRANT];
			m_Pipelines[RENDER_STAGE_TRANSPRANT_DEPTH_PEELING] = m_Material->CreateDepthPeelingPipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
			m_Pipelines[RENDER_STAGE_TRANSPRANT_DEPTH_PEELING_INSTANCE] = m_Material->CreateDepthPeelingInstancePipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));

			m_Pipelines[RENDER_STAGE_TRANSPRANT_ABUFFER_DEPTH_PEELING] = m_Material->CreateABufferDepthPeelingPipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
			m_Pipelines[RENDER_STAGE_TRANSPRANT_ABUFFER_DEPTH_PEELING_INSTANCE] = m_Material->CreateABufferDepthPeelingInstancePipeline(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
			return m_Pipelines[RENDER_STAGE_TRANSPRANT] && m_Pipelines[RENDER_STAGE_TRANSPRANT_DEPTH_PEELING]
				&& m_Pipelines[RENDER_STAGE_TRANSPRANT_DEPTH_PEELING_INSTANCE] && m_Pipelines[RENDER_STAGE_TRANSPRANT_ABUFFER_DEPTH_PEELING]
				&& m_Pipelines[RENDER_STAGE_TRANSPRANT_ABUFFER_DEPTH_PEELING_INSTANCE];
		}
	}
	return false;
}

bool KMaterialSubMesh::CreateGBufferPipeline()
{
	SAFE_UNINIT(m_Pipelines[RENDER_STAGE_BASEPASS]);
	SAFE_UNINIT(m_Pipelines[RENDER_STAGE_BASEPASS_INSTANCE]);

	if (m_SubMesh && m_Material->GetShadingMode() == MSM_OPAQUE)
	{
		const KVertexData* vertexData = m_SubMesh->m_pVertexData;
		if (vertexData->vertexFormats.size() >= UINT32_MAX) return false;

		IKShaderPtr vsShader = m_Material->GetVSShader(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
		IKShaderPtr vsInstanceShader = m_Material->GetVSInstanceShader(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
		IKShaderPtr fsShader = m_Material->GetFSShader(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));

		for (RenderStage stage : {RENDER_STAGE_BASEPASS, RENDER_STAGE_BASEPASS_INSTANCE})
		{
			IKPipelinePtr pipeline = nullptr;
			if (!KRenderGlobal::RenderDevice->CreatePipeline(pipeline, KPipelineBindingMode::DescriptorBuffer)) return false;

			if (stage == RENDER_STAGE_BASEPASS)
			{
				pipeline->SetVertexBinding((vertexData->vertexFormats).data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
				pipeline->SetShader(ST_VERTEX, vsShader);
			}
			else if (stage == RENDER_STAGE_BASEPASS_INSTANCE)
			{
				std::vector<VertexFormat> instanceFormats = vertexData->vertexFormats;
				instanceFormats.push_back(VF_INSTANCE);
				pipeline->SetVertexBinding(instanceFormats.data(), static_cast<uint32_t>(instanceFormats.size()));
				pipeline->SetShader(ST_VERTEX, vsInstanceShader);
			}

			pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
			pipeline->SetBlendEnable(false);
			pipeline->SetCullMode(m_Material->IsDoubleSide() ? CM_NONE : CM_BACK);
			pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
			pipeline->SetPolygonMode(PM_FILL);
			pipeline->SetColorWrite(true, true, true, true);
			pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

			pipeline->SetShader(ST_FRAGMENT, fsShader);

			IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
			pipeline->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_VERTEX | ST_FRAGMENT, cameraBuffer);

			IKUniformBufferPtr globalBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL);
			pipeline->SetConstantBuffer(SHADER_BINDING_GLOBAL, ST_FRAGMENT, globalBuffer);

			if (!pipeline->Init())
			{
				pipeline->UnInit();
				return false;
			}

			m_Pipelines[stage] = pipeline;
		}
	}

	return true;
}

bool KMaterialSubMesh::CreateVirtualFeedbackPipeline()
{
	const auto* desc = m_Material->GetDesc();
	if (desc && (desc->domain == KMaterialDomain::Custom || desc->textures.empty())) return true;
	SAFE_UNINIT(m_Pipelines[RENDER_STAGE_VIRTUAL_TEXTURE_FEEDBACK]);
	SAFE_UNINIT(m_Pipelines[RENDER_STAGE_VIRTUAL_TEXTURE_FEEDBACK_INSTANCE]);

	if (m_SubMesh && m_Material->GetShadingMode() == MSM_OPAQUE)
	{
		const KVertexData* vertexData = m_SubMesh->m_pVertexData;
		if (vertexData->vertexFormats.size() >= UINT32_MAX) return false;

		IKShaderPtr vsShader = m_Material->GetVSVirtualFeedbackShader(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
		IKShaderPtr vsInstanceShader = m_Material->GetVSInstanceVirtualFeedbackShader(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
		IKShaderPtr fsShader = m_Material->GetFSVirtualFeedbackShader(vertexData->vertexFormats.data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));

		if (!vsShader || !vsInstanceShader || !fsShader || !vsShader->WaitForShaderModule() ||
			!vsInstanceShader->WaitForShaderModule() || !fsShader->WaitForShaderModule()) return false;
		for (RenderStage stage : {RENDER_STAGE_VIRTUAL_TEXTURE_FEEDBACK, RENDER_STAGE_VIRTUAL_TEXTURE_FEEDBACK_INSTANCE})
		{
			IKPipelinePtr pipeline = nullptr;
			KRenderGlobal::RenderDevice->CreatePipeline(pipeline);

			if (stage == RENDER_STAGE_VIRTUAL_TEXTURE_FEEDBACK)
			{
				pipeline->SetVertexBinding((vertexData->vertexFormats).data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));
				pipeline->SetShader(ST_VERTEX, vsShader);
			}
			else if (stage == RENDER_STAGE_VIRTUAL_TEXTURE_FEEDBACK_INSTANCE)
			{
				std::vector<VertexFormat> instanceFormats = vertexData->vertexFormats;
				instanceFormats.push_back(VF_INSTANCE);
				pipeline->SetVertexBinding(instanceFormats.data(), static_cast<uint32_t>(instanceFormats.size()));
				pipeline->SetShader(ST_VERTEX, vsInstanceShader);
			}

			pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
			pipeline->SetBlendEnable(false);
			pipeline->SetCullMode(m_Material->IsDoubleSide() ? CM_NONE : CM_BACK);
			pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
			pipeline->SetPolygonMode(PM_FILL);
			pipeline->SetColorWrite(true, true, true, true);
			pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

			pipeline->SetShader(ST_FRAGMENT, fsShader);

			IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
			pipeline->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_VERTEX | ST_FRAGMENT, cameraBuffer);

			IKUniformBufferPtr globalBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL);
			pipeline->SetConstantBuffer(SHADER_BINDING_GLOBAL, ST_FRAGMENT, globalBuffer);

			if (!pipeline->Init())
			{
				pipeline->UnInit();
				return false;
			}

			m_Pipelines[stage] = pipeline;
		}
	}

	return true;
}

bool KMaterialSubMesh::CreateVoxelPipelineForStage(RenderStage stage)
{
	if (stage != RENDER_STAGE_VOXEL && stage != RENDER_STAGE_SPARSE_VOXEL && stage != RENDER_STAGE_CLIPMAP_VOXEL)
	{
		return false;
	}
	if ((stage == RENDER_STAGE_VOXEL || stage == RENDER_STAGE_SPARSE_VOXEL) && !KRenderGlobal::Voxilzer.IsInit())
	{
		return false;
	}
	if (stage == RENDER_STAGE_CLIPMAP_VOXEL && !KRenderGlobal::ClipmapVoxilzer.IsInit())
	{
		return false;
	}
	if (!m_SubMesh || !m_SubMesh->m_pVertexData)
	{
		return false;
	}

	SAFE_UNINIT(m_Pipelines[stage]);
	m_PipelinesPreqReady[stage] = false;

	IKPipelinePtr& pipeline = m_Pipelines[stage];
	const KVertexData* vertexData = m_SubMesh->m_pVertexData;
	if (vertexData->vertexFormats.size() > UINT32_MAX) return false;

	KRenderGlobal::RenderDevice->CreatePipeline(pipeline);

	pipeline->SetVertexBinding((vertexData->vertexFormats).data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));

	pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
	pipeline->SetBlendEnable(false);
	pipeline->SetCullMode(CM_NONE);
	pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
	pipeline->SetPolygonMode(PM_FILL);
	pipeline->SetColorWrite(true, true, true, true);
	pipeline->SetDepthFunc(CF_NEVER, false, false);

	if (stage == RENDER_STAGE_VOXEL)
	{
		pipeline->SetShader(ST_VERTEX, *m_VoxelVSShader);
		pipeline->SetShader(ST_GEOMETRY, *m_VoxelGSShader);
		pipeline->SetShader(ST_FRAGMENT, *m_VoxelFSShader);

		IKUniformBufferPtr voxelBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VOXEL);
		pipeline->SetConstantBuffer(CBT_VOXEL, ST_VERTEX | ST_GEOMETRY | ST_FRAGMENT, voxelBuffer);

		pipeline->SetStorageImage(SHADER_BINDING_TEXTURE3, KRenderGlobal::Voxilzer.GetVoxelAlbedo(), PF_R32_UINT);
		pipeline->SetStorageImage(SHADER_BINDING_TEXTURE4, KRenderGlobal::Voxilzer.GetVoxelNormal(), PF_R32_UINT);
		pipeline->SetStorageImage(SHADER_BINDING_TEXTURE5, KRenderGlobal::Voxilzer.GetVoxelEmissive(), PF_R32_UINT);
		pipeline->SetStorageImage(SHADER_BINDING_TEXTURE6, KRenderGlobal::Voxilzer.GetStaticFlag(), PF_UNKNOWN);
	}
	else if (stage == RENDER_STAGE_SPARSE_VOXEL)
	{
		pipeline->SetShader(ST_VERTEX, *m_VoxelVSShader);
		pipeline->SetShader(ST_GEOMETRY, *m_VoxelGSShader);
		pipeline->SetShader(ST_FRAGMENT, *m_VoxelSparseFSShader);

		IKUniformBufferPtr voxelBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VOXEL);
		pipeline->SetConstantBuffer(CBT_VOXEL, ST_VERTEX | ST_GEOMETRY | ST_FRAGMENT, voxelBuffer);

		pipeline->SetStorageBuffer(SHADER_BINDING_TEXTURE3, ST_FRAGMENT, KRenderGlobal::Voxilzer.GetCounterBuffer());
		pipeline->SetStorageBuffer(SHADER_BINDING_TEXTURE4, ST_FRAGMENT, KRenderGlobal::Voxilzer.GetFragmentlistBuffer());
		pipeline->SetStorageBuffer(SHADER_BINDING_TEXTURE5, ST_FRAGMENT, KRenderGlobal::Voxilzer.GetCountOnlyBuffer());
		pipeline->SetStorageImage(SHADER_BINDING_TEXTURE6, KRenderGlobal::Voxilzer.GetStaticFlag(), PF_UNKNOWN);
	}
	else
	{
		pipeline->SetShader(ST_VERTEX, *m_VoxelClipmapVSShader);
		pipeline->SetShader(ST_GEOMETRY, *m_VoxelClipmapGSShader);
		pipeline->SetShader(ST_FRAGMENT, *m_VoxelClipmapFSShader);

		IKUniformBufferPtr voxelClipmapBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VOXEL_CLIPMAP);
		pipeline->SetConstantBuffer(CBT_VOXEL_CLIPMAP, ST_VERTEX | ST_GEOMETRY | ST_FRAGMENT, voxelClipmapBuffer);

		pipeline->SetStorageImage(SHADER_BINDING_TEXTURE3, KRenderGlobal::ClipmapVoxilzer.GetVoxelAlbedo(), PF_R32_UINT);
		pipeline->SetStorageImage(SHADER_BINDING_TEXTURE4, KRenderGlobal::ClipmapVoxilzer.GetVoxelNormal(), PF_R32_UINT);
		pipeline->SetStorageImage(SHADER_BINDING_TEXTURE5, KRenderGlobal::ClipmapVoxilzer.GetVoxelEmissive(), PF_R32_UINT);
		pipeline->SetStorageImage(SHADER_BINDING_TEXTURE6, KRenderGlobal::ClipmapVoxilzer.GetVoxelVisibility(), PF_UNKNOWN);
		pipeline->SetStorageImage(SHADER_BINDING_TEXTURE7, KRenderGlobal::ClipmapVoxilzer.GetStaticFlag(), PF_UNKNOWN);
	}

	ASSERT_RESULT(pipeline->Init());
	return true;
}

bool KMaterialSubMesh::CreateVoxelPipeline()
{
	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "voxel/svo/voxelzation/voxelzation.vert", m_VoxelVSShader, KRenderGlobal::EnableAsyncShaderCompile));
	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_GEOMETRY, "voxel/svo/voxelzation/voxelzation.geom", m_VoxelGSShader, KRenderGlobal::EnableAsyncShaderCompile));

	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "voxel/svo/voxelzation/voxelzation.frag", m_VoxelFSShader, KRenderGlobal::EnableAsyncShaderCompile));
	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "voxel/svo/voxelzation/voxelzation_sparse.frag", m_VoxelSparseFSShader, KRenderGlobal::EnableAsyncShaderCompile));

	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "voxel/clipmap/voxelzation/voxelzation_clipmap.vert", m_VoxelClipmapVSShader, KRenderGlobal::EnableAsyncShaderCompile));
	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_GEOMETRY, "voxel/clipmap/voxelzation/voxelzation_clipmap.geom", m_VoxelClipmapGSShader, KRenderGlobal::EnableAsyncShaderCompile));
	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "voxel/clipmap/voxelzation/voxelzation_clipmap.frag", m_VoxelClipmapFSShader, KRenderGlobal::EnableAsyncShaderCompile));

	for (RenderStage stage : {RENDER_STAGE_VOXEL, RENDER_STAGE_SPARSE_VOXEL, RENDER_STAGE_CLIPMAP_VOXEL})
	{
		CreateVoxelPipelineForStage(stage);
	}

	return true;
}

bool KMaterialSubMesh::CreateFixedPipeline(RenderStage stage, IKPipelinePtr& pipeline)
{
	const KVertexData* vertexData = m_SubMesh->m_pVertexData;
	ASSERT_RESULT(vertexData);
	if (vertexData->vertexFormats.size() > UINT32_MAX) return false;

	if (stage == RENDER_STAGE_SHADOW_GEN)
	{
		KRenderGlobal::RenderDevice->CreatePipeline(pipeline);

		pipeline->SetVertexBinding((vertexData->vertexFormats).data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));

		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetBlendEnable(false);

		if (m_Material && m_Material->IsDoubleSide())
		{
			pipeline->SetCullMode(CM_NONE);
		}
		else
		{
			pipeline->SetCullMode(CM_BACK);
		}

		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetColorWrite(false, false, false, false);
		pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

		pipeline->SetDepthBiasEnable(true);

		pipeline->SetShader(ST_VERTEX, *m_ShadowVSShader);
		pipeline->SetShader(ST_FRAGMENT, *m_ShadowFSShader);

		IKUniformBufferPtr shadowBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_SHADOW);
		pipeline->SetConstantBuffer(CBT_SHADOW, ST_VERTEX, shadowBuffer);
		if (m_LocalDisplacedVS)
			pipeline->SetConstantBuffer(CBT_CAMERA, ST_VERTEX, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));

		pipeline->CreateConstantBlock(ST_VERTEX, sizeof(KConstantDefinition::OBJECT));

		ASSERT_RESULT(pipeline->Init());
		return true;
	}
	else if (stage == RENDER_STAGE_DEBUG_LINE)
	{
		KRenderGlobal::RenderDevice->CreatePipeline(pipeline);

		pipeline->SetVertexBinding((vertexData->vertexFormats).data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));

		pipeline->SetPrimitiveTopology(PT_LINE_LIST);
		pipeline->SetBlendEnable(true);
		pipeline->SetCullMode(CM_NONE);
		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_LINE);
		pipeline->SetColorWrite(true, true, true, true);
		pipeline->SetColorBlend(BF_SRC_ALPHA, BF_ONE_MINUS_SRC_ALPHA, BO_ADD);
		pipeline->SetAlphaBlend(BF_ONE, BF_ONE_MINUS_SRC_ALPHA, BO_ADD);
		pipeline->SetDepthFunc(CF_ALWAYS, false, true);

		pipeline->SetDepthBiasEnable(false);

		pipeline->SetShader(ST_VERTEX, *m_DebugVSShader);
		pipeline->SetShader(ST_FRAGMENT, *m_DebugFSShader);

		IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
		pipeline->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_VERTEX, cameraBuffer);

		ASSERT_RESULT(pipeline->Init());
		return true;
	}
	else if (stage == RENDER_STAGE_DEBUG_TRIANGLE)
	{
		KRenderGlobal::RenderDevice->CreatePipeline(pipeline);

		pipeline->SetVertexBinding((vertexData->vertexFormats).data(), static_cast<uint32_t>(vertexData->vertexFormats.size()));

		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetBlendEnable(true);
		pipeline->SetCullMode(CM_NONE);
		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetColorWrite(true, true, true, true);
		pipeline->SetColorBlend(BF_SRC_ALPHA, BF_ONE_MINUS_SRC_ALPHA, BO_ADD);
		pipeline->SetAlphaBlend(BF_ONE, BF_ONE_MINUS_SRC_ALPHA, BO_ADD);
		pipeline->SetDepthFunc(CF_ALWAYS, false, true);

		pipeline->SetDepthBiasEnable(false);

		pipeline->SetShader(ST_VERTEX, *m_DebugVSShader);
		pipeline->SetShader(ST_FRAGMENT, *m_DebugFSShader);

		IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
		pipeline->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_VERTEX, cameraBuffer);

		ASSERT_RESULT(pipeline->Init());
		return true;
	}
	else
	{
		assert(false && "not impl");
		return false;
	}
}

KAABBBox KMaterialSubMesh::GetLocalBound() const
{
	auto bound = m_SubMesh->GetBound();
	const auto* desc = m_Material ? m_Material->GetDesc() : nullptr;
	if (desc && desc->vertexStage.kind != KMaterialShaderSrcKind::None && bound.IsDefault())
	{
		const glm::vec3 pad(1.0f); // Same local-space clamp as KMatDisplace.
		bound.InitFromMinMax(bound.GetMin() - pad, bound.GetMax() + pad);
	}
	return bound;
}

bool KMaterialSubMesh::RefreshMaterial()
{
	if (!m_Material) return true;
	if (m_PipelineRevision != m_Material->GetPipelineRevision())
	{
		FLUSH_PENDING_RENDER_JOB();
		return Init(m_SubMesh, m_Material);
	}
	uint64_t revision = m_Material->GetTextureRevision();
	if (m_TextureRevision != revision)
	{
		m_TextureRevision = revision;
		std::fill_n(m_PipelinesPreqReady, RENDER_STAGE_COUNT, false);
	}
	return true;
}

bool KMaterialSubMesh::GetRenderCommand(RenderStage stage, KRenderCommand& command, uint32_t lodLevel)
{
	if (stage >= RENDER_STAGE_COUNT)
	{
		assert(false && "pipeline stage count out of bound");
		return false;
	}

	if (!RefreshMaterial()) return false;
	IKPipelinePtr pipeline = m_Pipelines[stage];
	if (!pipeline && (stage == RENDER_STAGE_VOXEL || stage == RENDER_STAGE_SPARSE_VOXEL || stage == RENDER_STAGE_CLIPMAP_VOXEL))
	{
		if (CreateVoxelPipelineForStage(stage))
		{
			pipeline = m_Pipelines[stage];
		}
	}
	if (pipeline)
	{
		const IKMaterialTextureBinding* textureBinding = m_Material ? m_Material->GetTextureBinding().get() : nullptr;

		if (textureBinding && !textureBinding->IsResourceReady())
		{
			return false;
		}

		if (!m_PipelinesPreqReady[stage])
		{
			const bool voxelStage = stage >= RENDER_STAGE_VOXEL && stage <= RENDER_STAGE_CLIPMAP_VOXEL;
			bool voxelDiffuseBound = false;
			bool voxelEmissiveBound = false;
			if (textureBinding)
			{
				KMaterialStandardPBRView view;
				if (voxelStage) m_Material->FillStandardPBRView(view);
				bool hasVirtualTexture = false;
				for (uint8_t i = 0; i < MAX_MATERIAL_TEXTURE_BINDING; ++i)
				{
					if (voxelStage && i != view.textureSlots.diffuse && i != view.textureSlots.emissive)
					{
						continue;
					}
					IKTexturePtr texture;
					IKSamplerPtr sampler;
					hasVirtualTexture |= textureBinding->GetIsVirtualTexture(i);
					if (textureBinding->GetTextureForBinding(i, texture, sampler))
					{
						uint32_t binding = voxelStage
							? (i == view.textureSlots.emissive ? SHADER_BINDING_TEXTURE14 : SHADER_BINDING_TEXTURE12)
							: (SHADER_BINDING_TEXTURE0 + i);
						pipeline->SetSampler(binding, texture->GetFrameBuffer(), sampler, true);
						if (voxelStage && i == view.textureSlots.diffuse) voxelDiffuseBound = true;
						if (voxelStage && i == view.textureSlots.emissive) voxelEmissiveBound = true;
					}
				}

				// 绑定PhysicalTexture
				if (hasVirtualTexture && !voxelStage)
				{
					for (uint8_t i = 0; i < MAX_VIRTUAL_PHYSICAL_TEXTURE_BINDING; ++i)
					{
						uint32_t binding = SHADER_BINDING_TEXTURE8 + i;
						pipeline->SetSampler(binding, KRenderGlobal::VirtualTextureManager.GetPhysicalTextureFramebuffer(i), *KRenderGlobal::VirtualTextureManager.GetPhysicalTextureSampler(i), true);
					}
					pipeline->SetConstantBuffer(SHADER_BINDING_VIRTUAL_TEXTURE_CONSTANT, ST_FRAGMENT, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VIRTUAL_TEXTURE_CONSTANT));
					pipeline->SetStorageBuffer(SHADER_BINDING_VIRTUAL_TEXTURE_DESCRIPTION, ST_FRAGMENT, KRenderGlobal::VirtualTextureManager.GetVirtualTextrueDescriptionBuffer());
					pipeline->SetStorageBuffer(SHADER_BINDING_VIRTUAL_TEXTURE_FEEDBACK_RESULT, ST_FRAGMENT, KRenderGlobal::VirtualTextureManager.GetVirtualTextureFeedbackBuffer());
				}
			}
			if (voxelStage)
			{
				KTextureRef white;
				KSamplerRef sampler;
				if (KRenderGlobal::TextureManager.GetWhiteTexture(white) && KRenderGlobal::SamplerManager.GetErrorSampler(sampler))
				{
					pipeline->SetSampler(SHADER_BINDING_TEXTURE13, white->GetFrameBuffer(), sampler.Get(), true);
					if (!voxelDiffuseBound)
						pipeline->SetSampler(SHADER_BINDING_TEXTURE12, white->GetFrameBuffer(), sampler.Get(), true);
					if (!voxelEmissiveBound)
						pipeline->SetSampler(SHADER_BINDING_TEXTURE14, white->GetFrameBuffer(), sampler.Get(), true);
				}
			}
			m_PipelinesPreqReady[stage] = true;
		}

		const KSubMesh* geometry = m_SubMesh->GetLOD(lodLevel);
		if (!geometry->GetDrawElementCount())
		{
			return false;
		}

		command.vertexData = geometry->m_pVertexData;
		command.indexData = &geometry->m_IndexData;
		command.textureBinding = textureBinding;
		command.pipeline = pipeline;
		command.indexDraw = geometry->m_IndexDraw;

		if (stage >= RENDER_STAGE_OPAQUE_MESH && stage <= RENDER_STAGE_OPAQUE_MESH)
		{
			command.meshShaderDraw = true;
		}

		return true;
	}
	else
	{
		return false;
	}
}
