#pragma once
#include "KBase/Interface/Component/IKRenderComponent.h"
#include "Interface/IKMaterial.h"
#include "Interface/IKRenderScene.h"
#include "Internal/Asset/KMaterialSubMesh.h"
#include "Internal/Render/KRHICommandList.h"

class KMeshLODView;

struct KGPUSceneInstance
{
	glm::mat4 transform;
	glm::mat4 prevTransform;
	glm::vec4 boundMin; // World bounds. W is 1 for a static caster, 0 for a dynamic caster.
	glm::vec4 boundMax;
	enum
	{
		ENEITY_INDEX = 0,
		SUBMESH_INDEX,
		MEGA_SHADER_INDEX,
		SHADER_DRAW_INDEX
	};
	glm::uvec4 miscs;
};
static_assert((sizeof(KGPUSceneInstance) % 16) == 0, "Size must be a multiple of 16");

struct KGPUSceneMeshState
{
	glm::vec4 boundCenter;
	glm::vec4 boundHalfExtend;
	enum
	{
		INDEX_COUNT_INDEX,
		VERTEX_COUNT_INDEX,
		INDEX_BUFFER_OFFSET,
		VERTEX_BUFFER_OFFSET,
		VERTEX_FORMAT_MASK = VERTEX_BUFFER_OFFSET + VF_SCENE_COUNT
	};
	uint32_t miscs[16];
	static_assert(VERTEX_FORMAT_MASK < 16, "Must not overflow");
};
static_assert((sizeof(KGPUSceneMeshState) % 16) == 0, "Size must be a multiple of 16");

enum KGPUSceneMaterialType : uint32_t
{
	GPUSCENE_MATERIAL_PBR_METALLIC_ROUGHNESS = 0,
	GPUSCENE_MATERIAL_PBR_SPECULAR_GLOSSINESS = 1
};

enum KGPUSceneMaterialFeatureBits : uint32_t
{
	GPUSCENE_MAT_FLAG_HAS_TEX0 = 1u << 0,
	GPUSCENE_MAT_FLAG_HAS_TEX1 = 1u << 1,
	GPUSCENE_MAT_FLAG_HAS_TEX2 = 1u << 2,
	GPUSCENE_MAT_FLAG_HAS_TEX3 = 1u << 3,
	GPUSCENE_MAT_FLAG_HAS_TEX4 = 1u << 4,
	GPUSCENE_MAT_FLAG_TEX0_SRGB = 1u << 8,
	GPUSCENE_MAT_FLAG_TEX1_SRGB = 1u << 9,
	GPUSCENE_MAT_FLAG_TEX2_SRGB = 1u << 10,
	GPUSCENE_MAT_FLAG_TEX3_SRGB = 1u << 11,
	GPUSCENE_MAT_FLAG_TEX4_SRGB = 1u << 12,
	GPUSCENE_MAT_FLAG_SPECULAR_GLOSSINESS = 1u << 16,
	GPUSCENE_MAT_FLAG_DOUBLE_SIDED = 1u << 17,
	GPUSCENE_MAT_FLAG_VIRTUAL_TEXTURE = 1u << 18,
	GPUSCENE_MAT_FLAG_ALPHA_MASK = 1u << 19,
	GPUSCENE_MAT_FLAG_ALPHA_BLEND = 1u << 20,
	GPUSCENE_MAT_NORMAL_ENCODING_SHIFT = 21
};

struct KGPUSceneMaterialRecord
{
	uint32_t materialType = GPUSCENE_MATERIAL_PBR_METALLIC_ROUGHNESS;
	uint32_t parameterIndex = 0;
	uint32_t textureBindingIndex = 0;
	uint32_t featureFlags = 0;
	uint32_t shaderVariantID = 0;
	uint32_t reserved[3] = { 0 };
};
static_assert(sizeof(KGPUSceneMaterialRecord) == 32, "Must match GLSL MaterialRecordStruct");

struct KGPUScenePBRMaterialParams
{
	glm::vec4 baseColorFactor = glm::vec4(1.0f);
	glm::vec4 emissiveFactor = glm::vec4(0.0f);
	glm::vec4 specularFactor = glm::vec4(1.0f);
	float metallicFactor = 0.0f;
	float roughnessFactor = 1.0f;
	float alphaMask = 0.0f;
	float alphaMaskCutoff = 0.5f;
};
static_assert(sizeof(KGPUScenePBRMaterialParams) == 64, "Must match GLSL PBRMaterialParamsStruct");

struct KGPUSceneInstanceMetadata
{
	uint32_t materialID = UINT32_MAX;
	uint32_t lod0MeshStateIndex = UINT32_MAX;
	uint32_t entityIndex = UINT32_MAX;
	uint32_t subMeshSlot = 0;
};
static_assert(sizeof(KGPUSceneInstanceMetadata) == 16, "Must match GLSL InstanceMetadataStruct");

struct KGPUSceneComputeView
{
	bool valid = false;
	uint64_t snapshotRevision = 0;
	uint32_t instanceCount = 0;
	uint32_t meshStateCount = 0;
	uint32_t materialCount = 0;
	const IKStorageBufferPtr* vertexBuffers = nullptr;
	IKStorageBufferPtr indexBuffer;
	IKStorageBufferPtr meshStateBuffer;
	IKStorageBufferPtr instanceDataBuffer;
	IKStorageBufferPtr instanceMetadataBuffer;
	IKStorageBufferPtr materialRecordBuffer;
	IKStorageBufferPtr materialParamBuffer;
	IKStorageBufferPtr materialTextureBindingBuffer;
	const std::vector<IKFrameBufferPtr>* materialTextureImages = nullptr;
	const std::vector<IKSamplerPtr>* materialTextureSamplers = nullptr;
};

struct KGPUSceneState
{
	uint32_t megaShaderNum = 0;
	uint32_t instanceCount = 0;
	uint32_t groupAllocateOffset = 0;
	uint32_t padding = 0;
};
static_assert((sizeof(KGPUSceneState) % 16) == 0, "Size must be a multiple of 16");

struct KGPUSceneMaterialTextureBinding
{
	uint32_t binding[MAX_MATERIAL_TEXTURE_BINDING] = { 0 };
};
static_assert((sizeof(KGPUSceneMaterialTextureBinding) % 16) == 0, "Size must be a multiple of 16");

struct KGPUSceneMegaShaderState
{
	uint32_t instanceCount = 0;
	uint32_t groupWriteOffset = 0;
	uint32_t groupWriteNum = 0;
	uint32_t padding = 0;
};
static_assert((sizeof(KGPUSceneMegaShaderState) % 16) == 0, "Size must be a multiple of 16");

struct KGPUSceneDrawParameter
{
	uint32_t megaShaderIndex = 0;
	uint32_t cascadeIndex = 0;
	uint32_t padding[2] = { 0 };
};

struct KGPUSceneShadowCullParameters
{
	glm::mat4 viewProj;
	glm::vec4 litMin;
	glm::vec4 litMax;
	glm::vec4 receiverMin = glm::vec4(0);
	glm::vec4 receiverMax = glm::vec4(0);
	uint32_t instanceCount = 0;
	uint32_t isStatic = 0;
	uint32_t clipToReceiver = 0;
	uint32_t noReceivers = 0;
};
static_assert(sizeof(KGPUSceneShadowCullParameters) % 16 == 0, "Shadow cull layout");

enum GPUSceneBinding
{
	#define GPUSCENE_BINDING(SEMANTIC) GPUSCENE_BINDING_##SEMANTIC,
	#include "KGPUSceneBinding.inl"
	#undef GPUSCENE_BINDING
};

enum GPUSceneRenderStage
{
	GPUSCENE_RENDER_STAGE_BASEPASS_MAIN,
	GPUSCENE_RENDER_STAGE_BASEPASS_POST,
	GPUSCENE_RENDER_STAGE_COUNT
};

class KGPUScene
{
protected:
	enum
	{
		GPUSCENE_GROUP_SIZE = 64
	};

	IKRenderScene* m_Scene;

	struct SubMeshItem
	{
		KSubMeshPtr subMesh;
		uint32_t vertexBufferOffset[VF_SCENE_COUNT] = { 0 };
		uint32_t vertexFormatMask = 0;
		uint32_t vertexCount = 0;
		uint32_t indexBufferOffset = 0;
		uint32_t indexCount = 0;
		uint32_t refCount = 0;
	};
	std::vector<SubMeshItem> m_SubMeshes;
	std::unordered_map<KSubMeshPtr, uint32_t> m_SubMeshToIndex;

	struct MaterialItem
	{
		IKMaterialPtr material;
		uint64_t paramRevision = 0, textureRevision = 0, pipelineRevision = 0;
		uint32_t refCount = 0;
	};
	std::vector<MaterialItem> m_Materials;
	std::unordered_map<IKMaterialPtr, uint32_t> m_MaterialToIndex;

	struct MegaShaderItem
	{
		IKShaderPtr vsShader;
		IKShaderPtr fsShader;
		IKShaderPtr shadowVS[2];
		IKShaderPtr shadowFS[2];
		bool doubleSided = false;
		bool hasVirtualTexture = false;
		IKPipelinePtr darwPipelines[GPUSCENE_RENDER_STAGE_COUNT];
		IKStorageBufferPtr parametersBuffer;
		IKStorageBufferPtr materialIndicesBuffer;
		IKStorageBufferPtr indirectDrawArgsBuffer;
		IKComputePipelinePtr calcDrawArgsPipeline;
		std::vector<uint32_t> materialIndices;
		uint32_t parameterDataSize = 0;
		uint32_t parameterDataCount = 0;
		uint32_t drawArgsDataCount = 0;
		uint32_t refCount = 0;
	};
	std::vector<MegaShaderItem> m_MegaShaders;
	struct MegaShaderKey
	{
		std::shared_ptr<const KMaterialCompileArtifact> artifact;
		std::array<VertexFormat, VF_COUNT> formats = {};
		uint32_t formatCount = 0;
		uint8_t vtMask = 0;
		MaterialShadingMode shading = MSM_OPAQUE;
		bool doubleSided = false;
		bool castShadow = false;
		bool operator==(const MegaShaderKey& rhs) const;
	};
	struct MegaShaderHash
	{
		size_t operator()(const MegaShaderKey& key) const;
	};
	using MegaShaderMap = std::unordered_map<MegaShaderKey, uint32_t, MegaShaderHash>;
	MegaShaderMap m_MegaShaderToIndex;

	std::vector<KGPUSceneInstance> m_Instances;
	std::vector<KGPUSceneInstanceMetadata> m_InstanceMetadatas;
	std::vector<KGPUSceneMeshState> m_MeshStates;
	std::vector<KGPUSceneMaterialRecord> m_MaterialRecords;
	uint64_t m_MegaBufferRebuilds = 0;
	uint64_t m_SnapshotRevision = 0;
	uint64_t m_ShadowRevision = 0;
	bool m_CacheableShadowMaterials = false;
	glm::mat4 m_ShadowLODView = glm::mat4(1);
	glm::vec2 m_ShadowLODProjection = glm::vec2(0);
	int32_t m_ShadowForcedLOD = -1;
	bool m_ShadowOrtho = false;
	bool m_ShadowMainView = false;
	uint64_t m_LastUploadedMaterialRevision = UINT64_MAX;
	bool m_MaterialParamsDirty = true;
	std::shared_ptr<const std::vector<KGPUSceneInstance>> m_UploadSnapshot;
	bool m_InstancesDirty = true;
	bool m_HasBasePassDrawArgs = false;

	// Each view owns its compute outputs until its draws have completed.
	// Main-view buffers above remain intact while all shadow cascades execute.
	struct ShadowDrawSet
	{
		IKStorageBufferPtr sceneState, cullResult, groupData, megaShaderState, dispatchArgs;
		IKComputePipelinePtr initState, instanceCull, calcDispatchArgs, groupAllocate, groupScatter;
		std::vector<IKStorageBufferPtr> indirectArgs;
		std::vector<IKComputePipelinePtr> calcDrawArgs;
		std::vector<IKPipelinePtr> drawPipelines;
		bool hasDrawArgs = false;
	};
	// key = cascade * 2 + static
	std::unordered_map<uint32_t, ShadowDrawSet> m_ShadowDrawSets;

	struct EntitySubMesh
	{
		KMaterialSubMeshPtr binding;
		size_t slot = 0;
		bool hasMegaShader = false;
		// Map nodes survive rehash. RemoveMegaShader erases only after the last owner releases its node.
		const MegaShaderMap::value_type* shaderGroup = nullptr;
		KAABBBox localBound;
		KAABBBox worldBound;
		std::array<uint32_t, KSubMesh::LOD_COUNT> meshIndices{};
		uint32_t materialIndex = UINT32_MAX;
		uint32_t instanceIndex = UINT32_MAX;
		uint32_t megaShaderIndex = 0;
		uint32_t shaderDrawIndex = 0;
	};

	struct SceneEntity
	{
		IKEntity* entity = nullptr;
		uint32_t index = 0;
		KAABBBox worldBound;
		glm::mat4 prevTransform;
		glm::mat4 transform;
		bool isStatic = false;
		bool transformDirty = true;
		std::vector<EntitySubMesh> subMeshes;
	};
	typedef std::shared_ptr<SceneEntity> SceneEntityPtr;
	std::unordered_map<IKEntity*, SceneEntityPtr> m_EntityMap;
	std::vector<SceneEntityPtr> m_Entities;

	struct MegaBufferCollection
	{
		IKStorageBufferPtr vertexBuffers[VF_COUNT] = { nullptr };
		IKStorageBufferPtr indexBuffer = nullptr;
		IKStorageBufferPtr meshStateBuffer = nullptr;
	} m_MegaBuffer;

	IKStorageBufferPtr m_MaterialTextureBindingBuffer;
	IKStorageBufferPtr m_MaterialRecordBuffer;
	IKStorageBufferPtr m_GlobalPBRMaterialParamBuffer;
	std::vector<IKFrameBufferPtr> m_MaterialTextureImages;
	std::vector<IKSamplerPtr> m_MaterialTextureSamplers;

	IKStorageBufferPtr m_SceneStateBuffer;
	IKStorageBufferPtr m_InstanceDataBuffer;
	IKStorageBufferPtr m_InstanceLODBuffer;
	IKStorageBufferPtr m_InstanceSelectedMeshBuffer;
	IKStorageBufferPtr m_InstanceLODHistoryBuffer;
	IKStorageBufferPtr m_InstanceMetadataBuffer;
	IKStorageBufferPtr m_GroupDataBuffer;
	IKStorageBufferPtr m_DispatchArgsBuffer;
	IKStorageBufferPtr m_InstanceCullResultBuffer;
	IKStorageBufferPtr m_MegaShaderStateBuffer;
	IKFrameBufferPtr m_BoundHiZBuffer;
	IKSamplerPtr m_BoundHiZSampler;
	glm::vec3 m_PrevHiZCamPos = glm::vec3(0.0f);
	glm::vec3 m_PrevHiZCamFwd = glm::vec3(0.0f, 0.0f, -1.0f);
	uint64_t m_PrevHiZFrameNum = 0;
	uint64_t m_LastInstanceUploadFrame = UINT64_MAX;
	bool m_HasPrevHiZCam = false;

	IKComputePipelinePtr m_InitStatePipeline;
	IKComputePipelinePtr m_InstanceCullPipeline;
	IKComputePipelinePtr m_CalcDispatchArgsPipeline;
	IKComputePipelinePtr m_GroupAllocatePipeline;
	IKComputePipelinePtr m_GroupScatterPipeline;

	KShaderCompileEnvironment m_ComputeBindingEnv;

	enum DataDirtyBitMask
	{
		MEGA_BUFFER_DIRTY = 1,
		TEXTURE_BINDINGS_DIRTY = 2,
		MEGA_SHADER_DIRTY = 4,
		INSTANCE_DIRTY = 8
	};
	uint32_t m_DataDirtyBits;

	EntityObserverFunc m_OnSceneChangedFunc;
	void OnSceneChanged(EntitySceneOp op, IKEntity* entity);

	RenderComponentObserverFunc m_OnRenderComponentChangedFunc;
	void OnRenderComponentChanged(IKRenderComponent* renderComponent, bool init);

	uint32_t CreateOrGetSubMeshIndex(KSubMeshPtr subMesh, bool create);
	uint32_t CreateOrGetMaterialIndex(IKMaterialPtr material, bool create);
	const MegaShaderMap::value_type* AcquireMegaShader(KSubMeshPtr subMesh, IKMaterialPtr material);

	void RemoveSubMesh(KSubMeshPtr subMesh);
	void RemoveMaterial(IKMaterialPtr material);
	void RemoveMegaShader(const MegaShaderKey& key);
	void RefreshMaterials();

	SceneEntityPtr CreateEntity(IKEntity* entity);
	SceneEntityPtr GetEntity(IKEntity* entity);

	bool AddEntity(IKEntity* entity, const KAABBBox& worldBound, const glm::mat4& transform, const std::vector<KMaterialSubMeshPtr>& subMeshes);
	bool TransformEntity(IKEntity* entity, const KAABBBox& worldBound, const glm::mat4& transform);
	bool RemoveEntity(IKEntity* entity);

	bool CanRebuildTextureBindings() const;
	bool RebuildDirtyBuffer();
	void UpdateInstanceDataBuffer(KRHICommandList& commandList, const KMeshLODView& lodView);
	void UpdateMaterialParameterBuffers(KRHICommandList& commandList, bool alreadyFlushed = false);
	void UnInitShadowDrawSets();
	void UnInitShadowDrawSet(ShadowDrawSet& drawSet);
	bool InitializeShadowDrawSet(ShadowDrawSet& drawSet, bool isStatic);

	void RebuildEntityDataIndex();
	void RebuildMegaBuffer();
	void RebuildMeshStateBuffer();
	void RebuildMegaShaderState();
	void RebuildTextureBindings();
	void RebuildInstance();
	void RebuildMegaShaderBuffer();

	void InitializeBuffers();
	void InitializePipelines();
public:
	KGPUScene();
	~KGPUScene();

	bool Init(IKRenderScene* scene);
	bool UnInit();

	bool Execute(KRHICommandList& commandList, IKRenderScene* scene, const KCamera& camera, const KMeshLODView& lodView, bool mainView = true);

	void AppendBasePassCommands(IKRenderPassPtr renderPass, KRenderCommandList& commands);
	void PrepareShadowCommands(KRHICommandList& commandList, IKRenderPassPtr renderPass, uint32_t cascadeIndex, bool isStatic,
		const KGPUSceneShadowCullParameters& parameters, KRenderCommandList& commands);
	bool ReadShadowPassTriangles(uint32_t cascadeIndex, bool isStatic, uint64_t& triangles) const;
	struct InstanceLookup
	{
		uint32_t gpuSceneInstanceIndex = UINT32_MAX;
		uint32_t meshStateIndex = UINT32_MAX;
		uint32_t materialID = UINT32_MAX;
	};

	bool FindInstance(IKEntity* entity, size_t subMeshSlot, InstanceLookup& outLookup) const;
	bool FindInstanceBySubMesh(IKEntity* entity, const KSubMeshPtr& subMesh, InstanceLookup& outLookup) const;
	KGPUSceneComputeView GetComputeResourceView() const;
	bool GetShadowRevision(uint64_t& revision) const
	{
		revision = m_ShadowRevision;
		return m_CacheableShadowMaterials && m_DataDirtyBits == 0 && !m_Instances.empty();
	}
	uint64_t GetSnapshotRevision() const { return m_SnapshotRevision; }
	bool IsActiveForScene(const IKRenderScene* scene) const;
	bool IsInstanceDataReadyForCurrentFrame() const;

	uint64_t GetMegaBufferRebuilds() const { return m_MegaBufferRebuilds; }
	bool ReadBasePassTriangles(uint64_t& triangles) const;

	void ReleaseEmptyResources();
	void Reload();
};
