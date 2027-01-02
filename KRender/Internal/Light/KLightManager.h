#pragma once
#include "Interface/IKRenderDevice.h"
#include "Interface/IKRenderScene.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKSampler.h"
#include "Interface/IKTexture.h"
#include "Interface/IKBuffer.h"
#include "Interface/IKPipeline.h"
#include "Interface/IKComputePipeline.h"
#include "Interface/IKRenderPass.h"
#include "Internal/Render/KRHICommandList.h"
#include "KBase/Interface/Component/IKLightComponent.h"
#include "KBase/Interface/Entity/IKEntity.h"
#include "Publish/KCamera.h"
#include "glm/glm.hpp"
#include <atomic>
#include <map>
#include <memory>
#include <vector>
#include <unordered_map>

// Must match Product/Shaders/shading/light_types.h byte-for-byte.
struct KGPULightHeader
{
	glm::uvec4 counts = glm::uvec4(0);         // x = directionalCount, y = localCount, z = shadowTileCount, w = flags
	glm::uvec4 clusterDim = glm::uvec4(16, 9, 24, 256);
	glm::vec4 clusterZParams = glm::vec4(0.0f); // x = logScale, y = logBias, z = nearZ, w = farZ
};
static_assert(sizeof(KGPULightHeader) == 48, "KGPULightHeader ABI mismatch");

struct KGPULight
{
	glm::vec4 positionAndRange = glm::vec4(0.0f);      // xyz = worldPos, w = range (0 for directional)
	glm::vec4 directionAndType = glm::vec4(0.0f);      // xyz = forward dir, w = uintBitsToFloat(type | (flags << 8))
	glm::vec4 colorAndVolumetric = glm::vec4(0.0f);    // rgb = linearColor * intensity, w = volumetricIntensity
	glm::vec4 shapeParams = glm::vec4(0.0f);           // Spot: (cosInner, cosOuter, invRangeSq, 0); Point: (radius, invRangeSq, 0, 0); Area: (halfW, halfH, invRangeSq, 0)
	glm::vec4 areaRightAndShadowIdx = glm::vec4(0.0f); // xyz = areaRight, w = intBitsToFloat(shadowTileBaseIndex, -1 = none)
	glm::vec4 areaUpAndShadowBias = glm::vec4(0.0f);   // xyz = areaUp, w = shadowNormalBias
};
static_assert(sizeof(KGPULight) == 96, "KGPULight ABI mismatch");

struct KGPUShadowTile
{
	glm::mat4 lightViewProj = glm::mat4(1.0f);
	glm::vec4 atlasRect = glm::vec4(0.0f); // xy = uvOffset, zw = uvScale
	glm::vec4 params = glm::vec4(0.0f);    // x = depthBias, y = normalBias, z = texelSize, w = nearPlane
};
static_assert(sizeof(KGPUShadowTile) == 96, "KGPUShadowTile ABI mismatch");

// Compact 32-byte view-space culling payload (3x smaller L2 footprint, zero per-tile view transforms)
struct KGPULightCullData
{
	glm::vec4 viewSphere = glm::vec4(0.0f);     // xyz = view-space tight bounding sphere center, w = radius (< 0 => unbounded)
	glm::vec4 viewDirAndMeta = glm::vec4(0.0f); // xyz = view-space forward dir, w = uintBitsToFloat(type | (hasShadow<<8) | (twoSided<<9) | (cosOuter16<<16))
};
static_assert(sizeof(KGPULightCullData) == 32, "KGPULightCullData ABI mismatch");

enum KGPULightHeaderFlags : uint32_t
{
	GPU_LIGHT_HEADER_CLUSTERED = 1u << 0,
	GPU_LIGHT_HEADER_SHADOW_ATLAS = 1u << 1,
	GPU_LIGHT_HEADER_LTC_READY = 1u << 2,
};

enum KGPULightFlags : uint32_t
{
	GPU_LIGHT_FLAG_TWO_SIDED = 1u << 0,
	GPU_LIGHT_FLAG_PRIMARY_SUN = 1u << 1,
	GPU_LIGHT_FLAG_CAST_SHADOW = 1u << 2,
};

struct KLightStats
{
	uint32_t totalLights = 0;
	uint32_t directionalCount = 0;
	uint32_t pointCount = 0;
	uint32_t spotCount = 0;
	uint32_t areaCount = 0;
	uint32_t activeShadowTiles = 0;
	uint32_t renderedShadowTiles = 0;
	bool clusteredActive = false;
};

class KLightManager
{
public:
	enum : uint32_t
	{
		MAX_GPU_LIGHTS = 2048u,
		ATLAS_GRID_DIM = 8u,
		MAX_SHADOW_TILES = ATLAS_GRID_DIM * ATLAS_GRID_DIM,
		CLUSTER_GRID_X = 16u,
		CLUSTER_GRID_Y = 9u,
		CLUSTER_GRID_Z = 24u,
		CLUSTER_COUNT = CLUSTER_GRID_X * CLUSTER_GRID_Y * CLUSTER_GRID_Z,
		MAX_LIGHTS_PER_CLUSTER = 256u,
		CLUSTER_MAX_INDICES = CLUSTER_COUNT * MAX_LIGHTS_PER_CLUSTER,
		CLUSTER_CULL_GROUP_SIZE = 4u,
		DEFAULT_SHADOW_ATLAS_SIZE = 4096u
	};

protected:
	struct KShadowTileRequest
	{
		uint32_t tileIndex = 0;
		uint32_t pixelX = 0;
		uint32_t pixelY = 0;
		uint32_t pixelSize = 0;
		KCamera camera;
		bool dirty = true;
		uint64_t signature = 0;
	};

	struct KDebugLineVertex
	{
		glm::vec3 pos;
	};

	bool m_Initialized = false;
	uint32_t m_Width = 1;
	uint32_t m_Height = 1;
	uint32_t m_ShadowAtlasSize = DEFAULT_SHADOW_ATLAS_SIZE;
	uint32_t m_ShadowAtlasAllocatedSize = 0;

	// Render-thread owned entity registry (independent of Octree bounds)
	std::vector<IKEntity*> m_LightEntities;
	bool m_Dirty = true;
	bool m_AtlasCleared = false;
	std::atomic<uint64_t> m_LightRevision{ 1 };
	uint64_t m_LastLightBufferHash = 0;

	// Fallback default sun when scene has no directional light entity
	glm::vec3 m_DefaultSunColor = glm::vec3(1.0f, 1.0f, 1.0f);
	float m_DefaultSunIntensity = 1.0f;
	glm::vec3 m_EffectiveSunDirection = glm::vec3(0.0f, -1.0f, 0.0f); // travel direction (matches CSM camera forward)
	glm::vec3 m_EffectiveSunRadiance = glm::vec3(1.0f, 1.0f, 1.0f);
	bool m_HasSceneDirectionalLight = false;

	// Optional sky/Time-of-Day override for the single primary sun + CSM
	bool m_SunOverrideDirection = false;
	bool m_SunOverrideRadiance = false;
	glm::vec3 m_SunOverrideDir = glm::vec3(0.0f, -1.0f, 0.0f);
	glm::vec3 m_SunOverrideRad = glm::vec3(1.0f, 1.0f, 1.0f);

	// GPU buffers
	IKStorageBufferPtr m_LightDataBuffer;       // hostVisible=false, persistent=false (RecordUpload)
	IKStorageBufferPtr m_LightCullDataBuffer;   // hostVisible=false, persistent=false (32B view-space cull payload)
	IKStorageBufferPtr m_ShadowAtlasDataBuffer; // hostVisible=false, persistent=false (RecordUpload)
	IKStorageBufferPtr m_ClusterAABBBuffer;     // hostVisible=false, persistent=true
	IKStorageBufferPtr m_ClusterLightGridBuffer;    // hostVisible=false, persistent=true
	IKStorageBufferPtr m_ClusterLightIndicesBuffer; // hostVisible=false, persistent=true

	// Cached CPU snapshots for per-frame RecordUpload
	std::shared_ptr<std::vector<uint8_t>> m_LightUploadSnapshot;
	std::shared_ptr<std::vector<KGPULightCullData>> m_LightCullUploadSnapshot;
	std::shared_ptr<std::vector<KGPUShadowTile>> m_ShadowTileUploadSnapshot;
	std::vector<KGPULight> m_PreviousLocalLights;
	bool m_LastFrameLightMotionSignificant = false;

	// Local shadow atlas resources
	IKRenderTargetPtr m_ShadowAtlasTarget;
	IKRenderPassPtr m_ShadowAtlasClearPass;
	IKRenderPassPtr m_ShadowAtlasLoadPass;
	IKSamplerPtr m_ShadowAtlasSampler;
	std::vector<KShadowTileRequest> m_ShadowTileRequests;
	std::unordered_map<uint32_t, uint64_t> m_LastTileSignatures;
	bool m_EnableLocalShadows = true;
	bool m_ForceRedrawLocalShadows = true;
	KShaderRef m_LocalShadowVS;
	KShaderRef m_LocalShadowClearVS;
	KShaderRef m_LocalShadowFS;
	std::map<std::pair<std::vector<VertexFormat>, IKShaderPtr>, IKPipelinePtr> m_LocalShadowPipelines;
	IKPipelinePtr m_LocalShadowTileClearPipeline;
	KVertexData m_LocalShadowTileClearVertexData;

	// Clustered light culling compute pipelines
	bool m_EnableClusteredCulling = true;
	bool m_ClusterAABBsDirty = true;
	glm::mat4 m_LastClusterProj = glm::mat4(0.0f);
	uint32_t m_LastClusterWidth = 0;
	uint32_t m_LastClusterHeight = 0;
	IKComputePipelinePtr m_ClusterBuildAABBPipeline;
	IKComputePipelinePtr m_ClusterCullLightsPipeline;
	IKUniformBufferPtr m_ClusterParamsUBO;

	// LTC Area Light LUT textures (64x64 RGBA16F/RGBA32F)
	IKTexturePtr m_LTC1Texture;
	IKTexturePtr m_LTC2Texture;
	IKSamplerPtr m_LTCSampler;
	bool m_LTCReady = false;

	// Debug wireframe rendering (DRS_STATE_DEBUG_OBJECT)
	bool m_EnableDebugDraw = false;
	bool m_DebugDrawRegistered = false;
	RenderPassCallFuncType m_DebugDrawFunc;
	KShaderRef m_DebugLineVS;
	KShaderRef m_DebugLineFS;
	IKPipelinePtr m_DebugLinePipeline;
	IKVertexBufferPtr m_UnitPointWireVB;
	KVertexData m_UnitPointWireData;
	IKVertexBufferPtr m_UnitSpotWireVB;
	KVertexData m_UnitSpotWireData;
	IKVertexBufferPtr m_UnitDirWireVB;
	KVertexData m_UnitDirWireData;
	IKVertexBufferPtr m_UnitAreaWireVB;
	KVertexData m_UnitAreaWireData;

	// Stats & per-frame snapshot of active lights for debug drawing
	struct KDebugLightEntry
	{
		LightType type = LT_POINT;
		glm::vec3 position = glm::vec3(0.0f);
		glm::vec3 forward = glm::vec3(0.0f, 0.0f, -1.0f);
		glm::vec3 right = glm::vec3(1.0f, 0.0f, 0.0f);
		glm::vec3 up = glm::vec3(0.0f, 1.0f, 0.0f);
		glm::vec3 color = glm::vec3(1.0f);
		float range = 100.0f;
		float outerConeRad = 0.5f;
		float areaWidth = 40.0f;
		float areaHeight = 40.0f;
	};
	std::vector<KDebugLightEntry> m_DebugLights;
	KLightStats m_Stats;

	EntityObserverFunc m_SceneChangedCallback;
	bool m_SceneObserverRegistered = false;

	bool InitBuffers();
	bool InitShadowAtlas();
	bool EnsureShadowAtlasSize(uint32_t targetSize);
	bool InitClusteredPipelines();
	bool InitLTCTextures();
	bool InitDebugDraw();
	IKPipelinePtr GetOrCreateLocalShadowPipeline(const std::vector<VertexFormat>& formats, IKShaderPtr displacedVS);

	void RebuildLightBuffers(const KCamera* mainCamera);
	void RenderDebugWireframes(IKRenderPassPtr renderPass, KRHICommandList& commandList);
	void DrawDebugLineMesh(IKRenderPassPtr renderPass, KRHICommandList& commandList, const KVertexData& vertexData, const glm::mat4& model, const glm::vec4& color);

public:
	KLightManager();
	~KLightManager();

	bool Init(uint32_t width, uint32_t height);
	bool UnInit();
	bool Resize(uint32_t width, uint32_t height);
	void Reload();

	// Render-thread light entity registration
	void RegisterLight(IKEntity* entity);
	void UnregisterLight(IKEntity* entity);
	void ClearRegisteredLights();
	void MarkDirty(bool bumpRevision = true);
	void InvalidateLocalShadows();
	void ReleaseUnusedAtlas();

	// Frame execution entry points
	void Update(KRHICommandList& commandList, const KCamera* mainCamera);
	void UpdateLocalShadows(KRHICommandList& commandList, IKRenderScene* scene);
	void ExecuteClusterCull(KRHICommandList& commandList, const KCamera* mainCamera);

	// Accessors for pipelines & subsystems
	IKStorageBufferPtr GetLightDataBuffer() const { return m_LightDataBuffer; }
	IKStorageBufferPtr GetLightCullDataBuffer() const { return m_LightCullDataBuffer; }
	IKStorageBufferPtr GetShadowAtlasDataBuffer() const { return m_ShadowAtlasDataBuffer; }
	IKStorageBufferPtr GetClusterLightGridBuffer() const { return m_ClusterLightGridBuffer; }
	IKStorageBufferPtr GetClusterLightIndicesBuffer() const { return m_ClusterLightIndicesBuffer; }
	IKStorageBufferPtr GetGlobalStorageBuffer(uint16_t binding) const;
	IKRenderTargetPtr GetShadowAtlasTarget() const { return m_ShadowAtlasTarget; }
	IKSamplerPtr GetShadowAtlasSampler() const { return m_ShadowAtlasSampler; }
	IKTexturePtr GetLTC1Texture() const { return m_LTC1Texture; }
	IKTexturePtr GetLTC2Texture() const { return m_LTC2Texture; }
	IKSamplerPtr GetLTCSampler() const { return m_LTCSampler; }

	uint64_t GetLightRevision() const { return m_LightRevision.load(std::memory_order_acquire); }
	bool WasLastFrameLightMotionSignificant() const { return m_LastFrameLightMotionSignificant; }
	const KLightStats& GetStats() const { return m_Stats; }
	const std::vector<IKEntity*>& GetLightEntities_RenderThread() const { return m_LightEntities; }

	// Effective primary sun state
	const glm::vec3& GetEffectiveSunDirection() const { return m_EffectiveSunDirection; }
	const glm::vec3& GetEffectiveSunRadiance() const { return m_EffectiveSunRadiance; }
	bool HasSceneDirectionalLight() const { return m_HasSceneDirectionalLight; }
	void SetSunOverride(bool overrideDirection, const glm::vec3& travelDir, bool overrideRadiance, const glm::vec3& radiance);
	void ClearSunOverride();

	// Controls (ImGui / tests)
	const glm::vec3& GetDefaultSunColor() const { return m_DefaultSunColor; }
	float GetDefaultSunIntensity() const { return m_DefaultSunIntensity; }
	void SetDefaultSunColor(const glm::vec3& color) { m_DefaultSunColor = color; MarkDirty(true); }
	void SetDefaultSunIntensity(float intensity) { m_DefaultSunIntensity = intensity; MarkDirty(true); }
	bool GetEnableLocalShadows() const { return m_EnableLocalShadows; }
	void SetEnableLocalShadows(bool enable) { if (m_EnableLocalShadows != enable) { m_EnableLocalShadows = enable; InvalidateLocalShadows(); MarkDirty(true); } }
	bool GetEnableClusteredCulling() const { return m_EnableClusteredCulling; }
	void SetEnableClusteredCulling(bool enable) { if (m_EnableClusteredCulling != enable) { m_EnableClusteredCulling = enable; MarkDirty(false); } }
	bool GetEnableDebugDraw() const { return m_EnableDebugDraw; }
	void SetEnableDebugDraw(bool enable) { m_EnableDebugDraw = enable; }
	bool IsInitialized() const { return m_Initialized; }
};
