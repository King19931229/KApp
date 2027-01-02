#ifndef GPUSCENE_DEFINE_H
#define GPUSCENE_DEFINE_H

#define GPUSCENE_GROUP_SIZE 64
#define GPUSCENE_DRAW_INDEX_LOCATION 12
#define GPUSCENE_INVALID_ID 0xFFFFFFFFu
#define GPUSCENE_MESH_STATE_VERTEX_FORMAT_MASK_INDEX 13u

// Material types (must match KGPUSceneMaterialType)
#define GPUSCENE_MATERIAL_PBR_METALLIC_ROUGHNESS 0u
#define GPUSCENE_MATERIAL_PBR_SPECULAR_GLOSSINESS 1u

// Material feature flags (must match KGPUSceneMaterialFeatureBits)
#define GPUSCENE_MAT_FLAG_HAS_TEX0            (1u << 0u)
#define GPUSCENE_MAT_FLAG_HAS_TEX1            (1u << 1u)
#define GPUSCENE_MAT_FLAG_HAS_TEX2            (1u << 2u)
#define GPUSCENE_MAT_FLAG_HAS_TEX3            (1u << 3u)
#define GPUSCENE_MAT_FLAG_HAS_TEX4            (1u << 4u)
#define GPUSCENE_MAT_FLAG_TEX0_SRGB           (1u << 8u)
#define GPUSCENE_MAT_FLAG_TEX1_SRGB           (1u << 9u)
#define GPUSCENE_MAT_FLAG_TEX2_SRGB           (1u << 10u)
#define GPUSCENE_MAT_FLAG_TEX3_SRGB           (1u << 11u)
#define GPUSCENE_MAT_FLAG_TEX4_SRGB           (1u << 12u)
#define GPUSCENE_MAT_FLAG_SPECULAR_GLOSSINESS (1u << 16u)
#define GPUSCENE_MAT_FLAG_DOUBLE_SIDED        (1u << 17u)
#define GPUSCENE_MAT_FLAG_VIRTUAL_TEXTURE     (1u << 18u)
#define GPUSCENE_MAT_FLAG_ALPHA_MASK          (1u << 19u)
#define GPUSCENE_MAT_FLAG_ALPHA_BLEND         (1u << 20u)
#define GPUSCENE_MAT_NORMAL_ENCODING_SHIFT    21u

// Must match KGPUSceneInstance
struct InstanceStruct
{
	mat4 transform;
	mat4 prevTransform;
	vec4 boundMin;
	vec4 boundMax;
	uvec4 miscs;
};

// Must match KGPUSceneMeshState
struct MeshStateStruct
{
	vec4 boundCenter;
	vec4 boundHalfExtend;
	uint miscs[16];
};

// Must match KGPUSceneState
struct SceneStateStruct
{
	uint megaShaderNum;
	uint instanceCount;
	uint groupAllocateOffset;
	uint padding;
};

// Must match KGPUSceneMegaShaderState
struct MegaShaderStateStruct
{
	uint instanceCount;
	uint groupWriteOffset;
	uint groupWriteNum;
	uint padding;
};

// Must match KGPUSceneMaterialTextureBinding
struct MaterialTextureBindingStruct
{
	uint binding[16];
};

// Must match KGPUSceneMaterialRecord
struct MaterialRecordStruct
{
	uint materialType;
	uint parameterIndex;
	uint textureBindingIndex;
	uint featureFlags;
	uint shaderVariantID;
	uint reserved0;
	uint reserved1;
	uint reserved2;
};

// Must match KGPUScenePBRMaterialParams
struct PBRMaterialParamsStruct
{
	vec4 baseColorFactor;
	vec4 emissiveFactor;
	vec4 specularFactor;
	float metallicFactor;
	float roughnessFactor;
	float alphaMask;
	float alphaMaskCutoff;
};

// Must match KGPUSceneInstanceMetadata
struct InstanceMetadataStruct
{
	uint materialID;
	uint lod0MeshStateIndex;
	uint entityIndex;
	uint subMeshSlot;
};

#endif