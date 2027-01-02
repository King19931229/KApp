#pragma once
#include "Internal/KVertexDefinition.h"
#include "Internal/KRenderStage.h"
#include "Interface/IKRenderDevice.h"
#include "Interface/IKMaterial.h"
#include "Internal/Asset/KSubMesh.h"
#include "Internal/ShaderMap/KShaderMap.h"

#include <functional>

class KMaterialSubMesh
{
protected:
	KSubMeshPtr				m_SubMesh;
	KMaterialRef			m_Material;

	IKPipelinePtr			m_Pipelines[RENDER_STAGE_COUNT];
	bool					m_PipelinesPreqReady[RENDER_STAGE_COUNT];
	uint64_t m_PipelineRevision = 0, m_TextureRevision = 0;
	bool RefreshMaterial();

	KShaderRef				m_DebugVSShader;
	KShaderRef				m_DebugFSShader;

	KShaderRef				m_ShadowVSShader, m_LocalDisplacedVS;
	KShaderRef				m_ShadowFSShader;

	KShaderRef				m_VoxelVSShader;
	KShaderRef				m_VoxelGSShader;
	KShaderRef				m_VoxelFSShader;
	KShaderRef				m_VoxelSparseFSShader;

	KShaderRef				m_VoxelClipmapVSShader;
	KShaderRef				m_VoxelClipmapGSShader;
	KShaderRef				m_VoxelClipmapFSShader;

	bool CreateFixedPipeline(RenderStage stage, IKPipelinePtr& pipeline);

	bool BuildPipelines(const KSubMeshPtr& subMesh, const KMaterialRef& material);
	bool CreateMaterialPipeline();
	bool CreateGBufferPipeline();
	bool CreateVirtualFeedbackPipeline();
	bool CreateShadowPipeline();
	bool CreateVoxelPipeline();
	bool CreateVoxelPipelineForStage(RenderStage stage);

public:
	KMaterialSubMesh();
	~KMaterialSubMesh();
	bool Init(KSubMeshPtr subMesh, KMaterialRef material);
	bool InitDebug(KSubMeshPtr subMesh, DebugPrimitive primtive);
	bool UnInit();
	bool GetRenderCommand(RenderStage stage, KRenderCommand& command, uint32_t lodLevel = 0);
	bool HasRenderPipeline(RenderStage stage) { return RefreshMaterial() && static_cast<uint32_t>(stage) < RENDER_STAGE_COUNT && m_Pipelines[stage] != nullptr; }

	KAABBBox GetLocalBound() const;
	inline KSubMeshPtr GetSubMesh() { return m_SubMesh; }
	IKShaderPtr GetLocalDisplacedVS() const { return m_LocalDisplacedVS.Get(); }
	inline KMaterialRef GetMaterial() { return m_Material; }
};

typedef std::shared_ptr<KMaterialSubMesh> KMaterialSubMeshPtr;
