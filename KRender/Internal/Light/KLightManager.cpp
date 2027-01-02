#include "KLightManager.h"
#include "Internal/Render/KRenderUtil.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/KConstantDefinition.h"
#include "Internal/ECS/Component/KLightComponent.h"
#include "Internal/ECS/Component/KTransformComponent.h"
#include "Internal/ECS/Component/KRenderComponent.h"
#include "Internal/Asset/KMaterialSubMesh.h"
#include "Interface/IKCommandBuffer.h"
#include "KBase/Interface/IKLog.h"
#include "KBase/Publish/KHash.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
	constexpr float kPi = 3.14159265358979323846f;

	template<typename T>
	inline T ClampVal(T v, T lo, T hi)
	{
		return v < lo ? lo : (v > hi ? hi : v);
	}

	float UintBitsToFloat(uint32_t bits)
	{
		float out = 0.0f;
		std::memcpy(&out, &bits, sizeof(out));
		return out;
	}

	float IntBitsToFloat(int32_t bits)
	{
		float out = 0.0f;
		std::memcpy(&out, &bits, sizeof(out));
		return out;
	}

	glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback)
	{
		float lenSq = glm::dot(v, v);
		if (lenSq > 1e-10f)
		{
			return v * (1.0f / std::sqrt(lenSq));
		}
		return fallback;
	}

	void SyncCameraForward(KCamera& cam, const glm::vec3& forwardDir)
	{
		glm::vec3 dir = SafeNormalize(forwardDir, glm::vec3(0.0f, -1.0f, 0.0f));
		glm::vec3 curForward = SafeNormalize(cam.GetForward(), glm::vec3(0.0f, -1.0f, 0.0f));
		if (glm::dot(dir, curForward) > 0.999999f)
		{
			return;
		}
		glm::vec3 up = (std::abs(dir.y) > 0.99f) ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
		cam.LookAt(cam.GetPosition() + dir * 100.0f, up);
	}

	struct KClusterBuildParams
	{
		glm::mat4 invProj = glm::mat4(1.0f);
		glm::mat4 view = glm::mat4(1.0f);
		glm::uvec4 gridDim = glm::uvec4(KLightManager::CLUSTER_GRID_X, KLightManager::CLUSTER_GRID_Y, KLightManager::CLUSTER_GRID_Z, KLightManager::MAX_LIGHTS_PER_CLUSTER);
		glm::vec4 screenAndZ = glm::vec4(1.0f, 1.0f, 0.1f, 1000.0f);
	};

	struct KLocalShadowObjectUBO
	{
		glm::mat4 model = glm::mat4(1.0f);
		uint32_t tileIndex = 0;
		uint32_t pad[3] = { 0, 0, 0 };
	};

	uint64_t HashMat4(const glm::mat4& m)
	{
		size_t h = 0;
		const uint32_t* p = reinterpret_cast<const uint32_t*>(&m[0][0]);
		for (int i = 0; i < 16; ++i)
		{
			KHash::HashCombine(h, p[i]);
		}
		return static_cast<uint64_t>(h);
	}

	uint64_t HashLightState(uint32_t dirCount, const std::vector<KGPULight>& dirLights,
		uint32_t localCount, const std::vector<KGPULight>& localLights)
	{
		size_t h = 0;
		KHash::HashCombine(h, dirCount);
		KHash::HashCombine(h, localCount);
		auto hashVec = [&](const std::vector<KGPULight>& list, uint32_t count)
		{
			for (uint32_t i = 0; i < count; ++i)
			{
				const uint32_t* words = reinterpret_cast<const uint32_t*>(&list[i]);
				const size_t wordCount = sizeof(KGPULight) / sizeof(uint32_t);
				for (size_t w = 0; w < wordCount; ++w)
				{
					KHash::HashCombine(h, words[w]);
				}
			}
		};
		hashVec(dirLights, dirCount);
		hashVec(localLights, localCount);
		return static_cast<uint64_t>(h);
	}
}

KLightManager::KLightManager()
{
	m_SceneChangedCallback = [this](EntitySceneOp op, IKEntity* entity)
	{
		if (entity && entity->HasComponent(CT_RENDER))
		{
			m_ForceRedrawLocalShadows = true;
		}
	};
}

KLightManager::~KLightManager()
{
	ASSERT_RESULT(!m_Initialized);
}

bool KLightManager::Init(uint32_t width, uint32_t height)
{
	UnInit();

	m_Width = std::max(width, 1u);
	m_Height = std::max(height, 1u);
	m_Dirty = true;
	m_AtlasCleared = false;
	m_ForceRedrawLocalShadows = true;
	m_ClusterAABBsDirty = true;

	if (!InitBuffers())
	{
		KG_LOGE(LM_RENDER, "KLightManager::InitBuffers failed");
		UnInit();
		return false;
	}

	if (!InitShadowAtlas())
	{
		KG_LOGE(LM_RENDER, "KLightManager::InitShadowAtlas failed");
		UnInit();
		return false;
	}

	InitClusteredPipelines();

	if (!InitLTCTextures())
	{
		KG_LOGW(LM_RENDER, "KLightManager::InitLTCTextures failed; Area Lights will fall back to diffuse point approximation.");
	}

	InitDebugDraw();

	if (!m_SceneObserverRegistered)
	{
		KRenderGlobal::Scene.RegisterEntityObserver(&m_SceneChangedCallback);
		m_SceneObserverRegistered = true;
	}

	m_DebugDrawFunc = [this](IKRenderPassPtr renderPass, KRHICommandList& commandList)
	{
		if (m_EnableDebugDraw)
		{
			RenderDebugWireframes(renderPass, commandList);
		}
	};

	m_Initialized = true;
	return true;
}

bool KLightManager::UnInit()
{
	if (m_SceneObserverRegistered)
	{
		KRenderGlobal::Scene.UnRegisterEntityObserver(&m_SceneChangedCallback);
		m_SceneObserverRegistered = false;
	}

	if (m_DebugDrawRegistered)
	{
		KRenderGlobal::DeferredRenderer.RemoveCallFunc(DRS_STATE_DEBUG_OBJECT, &m_DebugDrawFunc);
		m_DebugDrawRegistered = false;
	}

	SAFE_UNINIT(m_LightDataBuffer);
	SAFE_UNINIT(m_LightCullDataBuffer);
	SAFE_UNINIT(m_ShadowAtlasDataBuffer);
	SAFE_UNINIT(m_ClusterAABBBuffer);
	SAFE_UNINIT(m_ClusterLightGridBuffer);
	SAFE_UNINIT(m_ClusterLightIndicesBuffer);
	SAFE_UNINIT(m_ClusterParamsUBO);

	SAFE_UNINIT(m_ClusterBuildAABBPipeline);
	SAFE_UNINIT(m_ClusterCullLightsPipeline);

	for (auto& kv : m_LocalShadowPipelines)
	{
		SAFE_UNINIT(kv.second);
	}
	m_LocalShadowPipelines.clear();
	SAFE_UNINIT(m_LocalShadowTileClearPipeline);
	m_LocalShadowTileClearVertexData.Reset();
	m_LocalShadowVS.Release();
	m_LocalShadowClearVS.Release();
	m_LocalShadowFS.Release();

	SAFE_UNINIT(m_ShadowAtlasClearPass);
	SAFE_UNINIT(m_ShadowAtlasLoadPass);
	SAFE_UNINIT(m_ShadowAtlasTarget);
	SAFE_UNINIT(m_ShadowAtlasSampler);

	SAFE_UNINIT(m_LTC1Texture);
	SAFE_UNINIT(m_LTC2Texture);
	SAFE_UNINIT(m_LTCSampler);
	m_LTCReady = false;

	SAFE_UNINIT(m_DebugLinePipeline);
	m_DebugLineVS.Release();
	m_DebugLineFS.Release();
	SAFE_UNINIT(m_UnitPointWireVB);
	m_UnitPointWireData.Reset();
	SAFE_UNINIT(m_UnitSpotWireVB);
	m_UnitSpotWireData.Reset();
	SAFE_UNINIT(m_UnitDirWireVB);
	m_UnitDirWireData.Reset();
	SAFE_UNINIT(m_UnitAreaWireVB);
	m_UnitAreaWireData.Reset();

	m_LightUploadSnapshot.reset();
	m_LightCullUploadSnapshot.reset();
	m_ShadowTileUploadSnapshot.reset();
	m_PreviousLocalLights.clear();
	m_LastFrameLightMotionSignificant = false;
	m_LightEntities.clear();
	m_ShadowTileRequests.clear();
	m_LastTileSignatures.clear();
	m_DebugLights.clear();
	m_LastLightBufferHash = 0;
	m_LastClusterProj = glm::mat4(0.0f);
	m_LastClusterWidth = 0;
	m_LastClusterHeight = 0;
	m_AtlasCleared = false;
	m_ShadowAtlasAllocatedSize = 0;
	m_ClusterAABBsDirty = true;
	m_ForceRedrawLocalShadows = true;
	m_HasSceneDirectionalLight = false;
	m_SunOverrideDirection = false;
	m_SunOverrideRadiance = false;
	m_SunOverrideDir = glm::vec3(0.0f, -1.0f, 0.0f);
	m_SunOverrideRad = glm::vec3(1.0f);
	m_Dirty = true;
	m_Stats = {};
	m_Initialized = false;
	return true;
}

bool KLightManager::Resize(uint32_t width, uint32_t height)
{
	m_Width = std::max(width, 1u);
	m_Height = std::max(height, 1u);
	m_ClusterAABBsDirty = true;
	return true;
}

void KLightManager::Reload()
{
	if (!m_Initialized)
	{
		return;
	}
	if (m_ClusterBuildAABBPipeline)
	{
		m_ClusterBuildAABBPipeline->Reload(true);
	}
	if (m_ClusterCullLightsPipeline)
	{
		m_ClusterCullLightsPipeline->Reload(true);
	}
	if (m_LocalShadowVS) m_LocalShadowVS->Reload();
	if (m_LocalShadowClearVS) m_LocalShadowClearVS->Reload();
	if (m_LocalShadowFS) m_LocalShadowFS->Reload();
	for (auto& kv : m_LocalShadowPipelines)
	{
		if (kv.second) kv.second->Reload(false);
	}
	if (m_LocalShadowTileClearPipeline)
	{
		m_LocalShadowTileClearPipeline->Reload(false);
	}
	if (m_DebugLineVS) m_DebugLineVS->Reload();
	if (m_DebugLineFS) m_DebugLineFS->Reload();
	if (m_DebugLinePipeline)
	{
		m_DebugLinePipeline->Reload(false);
	}
	m_ClusterAABBsDirty = true;
	m_ForceRedrawLocalShadows = true;
}

bool KLightManager::InitBuffers()
{
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	if (!device)
	{
		return false;
	}

	const size_t lightDataBytes = sizeof(KGPULightHeader) + sizeof(KGPULight) * MAX_GPU_LIGHTS;
	ASSERT_RESULT(device->CreateStorageBuffer(m_LightDataBuffer));
	m_LightDataBuffer->InitMemory(lightDataBytes, nullptr);
	// per-frame async RecordUpload pattern (hostVisible=false, persistent=false)
	m_LightDataBuffer->InitDevice(false, false, false);
	m_LightDataBuffer->SetDebugName("LightDataBuffer");

	const size_t lightCullBytes = sizeof(KGPULightCullData) * MAX_GPU_LIGHTS;
	ASSERT_RESULT(device->CreateStorageBuffer(m_LightCullDataBuffer));
	m_LightCullDataBuffer->InitMemory(lightCullBytes, nullptr);
	m_LightCullDataBuffer->InitDevice(false, false, false);
	m_LightCullDataBuffer->SetDebugName("LightCullDataBuffer");

	const size_t shadowTileBytes = sizeof(KGPUShadowTile) * MAX_SHADOW_TILES;
	ASSERT_RESULT(device->CreateStorageBuffer(m_ShadowAtlasDataBuffer));
	m_ShadowAtlasDataBuffer->InitMemory(shadowTileBytes, nullptr);
	m_ShadowAtlasDataBuffer->InitDevice(false, false, false);
	m_ShadowAtlasDataBuffer->SetDebugName("ShadowAtlasDataBuffer");

	// GPU-only persistent buffers for clustered light culling
	// Each ClusterAABB = 2 * vec4 (min, max) = 32 bytes
	ASSERT_RESULT(device->CreateStorageBuffer(m_ClusterAABBBuffer));
	m_ClusterAABBBuffer->InitMemory(sizeof(glm::vec4) * 2 * CLUSTER_COUNT, nullptr);
	m_ClusterAABBBuffer->InitDevice(false, false, true);
	m_ClusterAABBBuffer->SetDebugName("ClusterAABBBuffer");

	// Zero-initialize ClusterGrid (uvec2(offset, count)) so frame 0 reads valid 0-count cells even before first cluster cull
	std::vector<glm::uvec2> zeroClusterGrid(CLUSTER_COUNT, glm::uvec2(0u));
	ASSERT_RESULT(device->CreateStorageBuffer(m_ClusterLightGridBuffer));
	m_ClusterLightGridBuffer->InitMemory(sizeof(glm::uvec2) * CLUSTER_COUNT, zeroClusterGrid.data());
	m_ClusterLightGridBuffer->InitDevice(false, false, true);
	m_ClusterLightGridBuffer->SetDebugName("ClusterLightGridBuffer");

	ASSERT_RESULT(device->CreateStorageBuffer(m_ClusterLightIndicesBuffer));
	m_ClusterLightIndicesBuffer->InitMemory(sizeof(uint32_t) * CLUSTER_MAX_INDICES, nullptr);
	m_ClusterLightIndicesBuffer->InitDevice(false, false, true);
	m_ClusterLightIndicesBuffer->SetDebugName("ClusterLightIndicesBuffer");

	ASSERT_RESULT(device->CreateUniformBuffer(m_ClusterParamsUBO));
	m_ClusterParamsUBO->InitMemory(sizeof(KClusterBuildParams), nullptr);
	m_ClusterParamsUBO->InitDevice(false);
	m_ClusterParamsUBO->SetDebugName("ClusterParamsUBO");

	m_LightUploadSnapshot = std::make_shared<std::vector<uint8_t>>(lightDataBytes, 0);
	m_ShadowTileUploadSnapshot = std::make_shared<std::vector<KGPUShadowTile>>(MAX_SHADOW_TILES);
	return true;
}

bool KLightManager::EnsureShadowAtlasSize(uint32_t targetSize)
{
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	if (!device || !m_ShadowAtlasTarget || targetSize == 0)
	{
		return false;
	}
	if (m_ShadowAtlasAllocatedSize == targetSize && m_ShadowAtlasClearPass && m_ShadowAtlasLoadPass)
	{
		return true;
	}

	// Drain any pending RHI thread commands and in-flight GPU work before recreating VkImage/VkImageView in place.
	if (m_ShadowAtlasAllocatedSize > 0)
	{
		KRenderGlobal::Renderer.GetRHICommandList().Flush(RHICommandFlush::FlushRHIThread);
		device->Wait();
	}

	if (!m_ShadowAtlasTarget->InitFromDepthStencil(targetSize, targetSize, 1, false))
	{
		return false;
	}
	m_ShadowAtlasTarget->GetFrameBuffer()->SetDebugName(targetSize > 1u ? "LocalShadowAtlas" : "LocalShadowAtlasDummy");

	if (!m_ShadowAtlasClearPass)
	{
		ASSERT_RESULT(device->CreateRenderPass(m_ShadowAtlasClearPass));
	}
	else
	{
		m_ShadowAtlasClearPass->UnInit();
	}
	m_ShadowAtlasClearPass->SetDepthStencilAttachment(m_ShadowAtlasTarget->GetFrameBuffer());
	m_ShadowAtlasClearPass->SetOpDepthStencil(LO_CLEAR, SO_STORE, LO_DONT_CARE, SO_DONT_CARE);
	m_ShadowAtlasClearPass->SetClearDepthStencil({ 1.0f, 0 });
	if (!m_ShadowAtlasClearPass->Init())
	{
		return false;
	}

	if (!m_ShadowAtlasLoadPass)
	{
		ASSERT_RESULT(device->CreateRenderPass(m_ShadowAtlasLoadPass));
	}
	else
	{
		m_ShadowAtlasLoadPass->UnInit();
	}
	m_ShadowAtlasLoadPass->SetDepthStencilAttachment(m_ShadowAtlasTarget->GetFrameBuffer());
	m_ShadowAtlasLoadPass->SetOpDepthStencil(LO_LOAD, SO_STORE, LO_DONT_CARE, SO_DONT_CARE);
	m_ShadowAtlasLoadPass->SetClearDepthStencil({ 1.0f, 0 });
	if (!m_ShadowAtlasLoadPass->Init())
	{
		return false;
	}

	const bool shrunk = (m_ShadowAtlasAllocatedSize > 1u && targetSize == 1u);
	m_ShadowAtlasAllocatedSize = targetSize;
	m_AtlasCleared = false;
	m_ForceRedrawLocalShadows = true;
	m_LastTileSignatures.clear();
	if (shrunk)
	{
		device->ReleaseUnusedMemory();
	}
	return true;
}

void KLightManager::ReleaseUnusedAtlas()
{
	if (!m_Initialized || !m_ShadowAtlasTarget)
	{
		return;
	}
	if (m_ShadowAtlasAllocatedSize > 1u && (!m_EnableLocalShadows || m_ShadowTileRequests.empty()))
	{
		EnsureShadowAtlasSize(1u);
	}
}

bool KLightManager::InitShadowAtlas()
{
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	if (!device)
	{
		return false;
	}

	ASSERT_RESULT(device->CreateSampler(m_ShadowAtlasSampler));
	m_ShadowAtlasSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	m_ShadowAtlasSampler->SetFilterMode(FM_NEAREST, FM_NEAREST);
	m_ShadowAtlasSampler->Init(0, 0);

	ASSERT_RESULT(device->CreateRenderTarget(m_ShadowAtlasTarget));
	// Lazy-allocate: start with a 1x1 dummy depth target (4 KB) so scenes without local
	// shadow-casting lights (e.g. CS2 Inferno) do not pin 64 MiB of VRAM at startup.
	ASSERT_RESULT(EnsureShadowAtlasSize(1u));

	// Acquire local shadow shaders; per-vertex-format pipelines are cached lazily in GetOrCreateLocalShadowPipeline().
	if (KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "shadow/local_shadow.vert", m_LocalShadowVS, false) &&
		KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "shadow/shadow.frag", m_LocalShadowFS, false))
	{
		std::vector<VertexFormat> defaultFormats = { VF_POINT_NORMAL_UV };
		GetOrCreateLocalShadowPipeline(defaultFormats, nullptr);
	}

	// Per-tile depth clear pipeline (draws 1 fullscreen triangle at z=1.0 inside dirty tile viewport during load pass)
	if (m_LocalShadowFS &&
		KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "shadow/local_shadow_clear.vert", m_LocalShadowClearVS, false))
	{
		ASSERT_RESULT(device->CreatePipeline(m_LocalShadowTileClearPipeline));
		m_LocalShadowTileClearPipeline->SetShader(ST_VERTEX, *m_LocalShadowClearVS);
		m_LocalShadowTileClearPipeline->SetShader(ST_FRAGMENT, *m_LocalShadowFS);
		m_LocalShadowTileClearPipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		m_LocalShadowTileClearPipeline->SetBlendEnable(false);
		m_LocalShadowTileClearPipeline->SetCullMode(CM_NONE);
		m_LocalShadowTileClearPipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		m_LocalShadowTileClearPipeline->SetPolygonMode(PM_FILL);
		m_LocalShadowTileClearPipeline->SetColorWrite(false, false, false, false);
		m_LocalShadowTileClearPipeline->SetDepthFunc(CF_ALWAYS, true, true);
		m_LocalShadowTileClearPipeline->SetDebugName("LocalShadowTileClearPipeline");
		m_LocalShadowTileClearPipeline->Init();

		m_LocalShadowTileClearVertexData.Reset();
		m_LocalShadowTileClearVertexData.vertexCount = 3;
		m_LocalShadowTileClearVertexData.vertexStart = 0;
	}

	return true;
}

IKPipelinePtr KLightManager::GetOrCreateLocalShadowPipeline(const std::vector<VertexFormat>& formats, IKShaderPtr displacedVS)
{
	if (formats.empty() || !m_LocalShadowVS || !m_LocalShadowFS || !KRenderGlobal::RenderDevice)
	{
		return nullptr;
	}
	const auto key = std::make_pair(formats, displacedVS);
	auto it = m_LocalShadowPipelines.find(key);
	if (it != m_LocalShadowPipelines.end())
	{
		return it->second;
	}
	IKPipelinePtr pipeline;
	if (!KRenderGlobal::RenderDevice->CreatePipeline(pipeline))
	{
		return nullptr;
	}
	pipeline->SetVertexBinding(formats.data(), static_cast<uint32_t>(formats.size()));
	pipeline->SetShader(ST_VERTEX, displacedVS ? displacedVS : *m_LocalShadowVS);
	if (displacedVS) pipeline->SetConstantBuffer(CBT_CAMERA, ST_VERTEX, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
	pipeline->SetShader(ST_FRAGMENT, *m_LocalShadowFS);
	pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
	pipeline->SetBlendEnable(false);
	pipeline->SetCullMode(CM_BACK);
	pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
	pipeline->SetPolygonMode(PM_FILL);
	pipeline->SetColorWrite(false, false, false, false);
	pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);
	pipeline->SetDepthBiasEnable(true);
	pipeline->SetStorageBuffer(SBT_SHADOW_ATLAS_DATA, ST_VERTEX, m_ShadowAtlasDataBuffer);
	pipeline->SetDebugName("LocalShadowAtlasPipeline");
	if (!pipeline->Init())
	{
		SAFE_UNINIT(pipeline);
		return nullptr;
	}
	m_LocalShadowPipelines.emplace(key, pipeline);
	return pipeline;
}

bool KLightManager::InitClusteredPipelines()
{
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	if (!device)
	{
		return false;
	}

	KShaderCompileEnvironment env;
	if (device->CreateComputePipeline(m_ClusterBuildAABBPipeline))
	{
		m_ClusterBuildAABBPipeline->BindUniformBuffer(0, m_ClusterParamsUBO);
		m_ClusterBuildAABBPipeline->BindStorageBuffer(1, m_ClusterAABBBuffer, COMPUTE_RESOURCE_OUT, false);
		m_ClusterBuildAABBPipeline->SetDebugName("ClusterBuildAABB");
		if (!m_ClusterBuildAABBPipeline->Init("lighting/cluster_build_aabb.comp", env, false))
		{
			SAFE_UNINIT(m_ClusterBuildAABBPipeline);
		}
	}

	if (device->CreateComputePipeline(m_ClusterCullLightsPipeline))
	{
		m_ClusterCullLightsPipeline->BindUniformBuffer(0, m_ClusterParamsUBO);
		m_ClusterCullLightsPipeline->BindStorageBuffer(1, m_ClusterAABBBuffer, COMPUTE_RESOURCE_IN, false);
		// MANDATORY: dynamicWrite=true for persistent=false LIGHT_DATA SSBO!
		m_ClusterCullLightsPipeline->BindStorageBuffer(2, m_LightDataBuffer, COMPUTE_RESOURCE_IN, true);
		m_ClusterCullLightsPipeline->BindStorageBuffer(3, m_ClusterLightGridBuffer, COMPUTE_RESOURCE_OUT, false);
		m_ClusterCullLightsPipeline->BindStorageBuffer(4, m_ClusterLightIndicesBuffer, COMPUTE_RESOURCE_OUT, false);
		m_ClusterCullLightsPipeline->SetDebugName("ClusterCullLights");
		if (!m_ClusterCullLightsPipeline->Init("lighting/cluster_cull_lights.comp", env, false))
		{
			SAFE_UNINIT(m_ClusterCullLightsPipeline);
		}
	}

	return m_ClusterBuildAABBPipeline && m_ClusterCullLightsPipeline;
}

bool KLightManager::InitLTCTextures()
{
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	if (!device)
	{
		return false;
	}

	ASSERT_RESULT(device->CreateSampler(m_LTCSampler));
	m_LTCSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	m_LTCSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_LTCSampler->Init(0, 0);

	// 64x64 GGX-LTC LUTs (Heitz 2016 parameterization: u = roughness, v = sqrt(1 - NdotV))
	// - LTC1 stores M^-1 = [[m00, 0, m02], [0, m11, 0], [m20, 0, 1]] as (m00, m02, m20, m11),
	//   mapping the GGX specular lobe centered near R = (-sinTheta, 0, cosTheta) back to (0, 0, 1).
	// - LTC2 stores exact Hammersley-integrated GGX split-sum directional albedo (scale, bias)
	//   so F0 * t2.x + (1 - F0) * t2.y conserves energy identically to integrateBRDF.
	constexpr uint32_t kSize = 64;
	constexpr uint32_t kGGXSamples = 64;
	std::vector<glm::vec4> ltc1(kSize * kSize);
	std::vector<glm::vec4> ltc2(kSize * kSize);

	auto RadicalInverseVdC = [](uint32_t bits) -> float
	{
		bits = (bits << 16u) | (bits >> 16u);
		bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
		bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
		bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
		bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
		return static_cast<float>(bits) * 2.3283064365386963e-10f;
	};

	auto GeometrySchlickGGX_IBL = [](float NdotV, float roughness) -> float
	{
		const float a = roughness;
		const float k = (a * a) * 0.5f;
		return NdotV / (NdotV * (1.0f - k) + k);
	};

	for (uint32_t y = 0; y < kSize; ++y)
	{
		const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(kSize);
		const float cosTheta = ClampVal(1.0f - v * v, 0.005f, 1.0f);
		const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
		const float theta = std::acos(cosTheta);
		const glm::vec3 V(sinTheta, 0.0f, cosTheta);

		for (uint32_t x = 0; x < kSize; ++x)
		{
			const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(kSize);
			const float roughness = ClampVal(u, 0.03f, 1.0f);
			const float alpha = std::max(roughness * roughness, 0.001f);

			// Rotated GGX inverse transform:
			// Tilt angle shifts smoothly from mirror angle theta (low roughness) toward normal 0 (roughness -> 1).
			const float tiltWeight = ClampVal(1.0f - 0.82f * alpha, 0.05f, 1.0f);
			const float phi = ClampVal(theta * tiltWeight, 0.0f, 1.44f); // <= ~82.5 deg for numerical stability
			const float cosPhi = std::cos(phi);
			const float tanPhi = std::tan(phi);

			// Effective GGX lobe width (isotropic at normal incidence, foreshortened along grazing elevation).
			const float widthX = ClampVal(alpha * (1.0f + 0.35f * sinTheta * sinTheta * (1.0f - alpha)), 0.025f, 1.0f);
			const float widthY = ClampVal(alpha, 0.025f, 1.0f);

			// M^-1 normalized by m22 = cosPhi:
			// [[1/widthX, 0, +tanPhi/widthX], [0, 1/(widthY*cosPhi), 0], [-tanPhi, 0, 1]]
			const float m00 = ClampVal(1.0f / widthX, 1.0f, 40.0f);
			const float m11 = ClampVal(1.0f / std::max(widthY * cosPhi, 0.025f), 1.0f, 40.0f);
			const float m02 = ClampVal(tanPhi / widthX, -60.0f, 60.0f);
			const float m20 = ClampVal(-tanPhi, -10.0f, 10.0f);
			ltc1[y * kSize + x] = glm::vec4(m00, m02, m20, m11);

			// Exact 64-sample Hammersley GGX directional albedo (scale, bias) matching integrateBRDF
			float sumScale = 0.0f;
			float sumBias = 0.0f;
			for (uint32_t i = 0; i < kGGXSamples; ++i)
			{
				const float xi1 = (static_cast<float>(i) + 0.5f) / static_cast<float>(kGGXSamples);
				const float xi2 = RadicalInverseVdC(i);
				const float phiH = 2.0f * kPi * xi1;
				const float cosThetaH = std::sqrt((1.0f - xi2) / (1.0f + (alpha * alpha - 1.0f) * xi2));
				const float sinThetaH = std::sqrt(std::max(0.0f, 1.0f - cosThetaH * cosThetaH));
				const glm::vec3 H(std::cos(phiH) * sinThetaH, std::sin(phiH) * sinThetaH, cosThetaH);
				const float VdotH = std::max(glm::dot(V, H), 0.0f);
				const glm::vec3 L = 2.0f * VdotH * H - V;
				const float NdotL = L.z;
				const float NdotH = std::max(H.z, 0.0f);
				if (NdotL > 0.0f && NdotH > 1e-5f)
				{
					const float G = GeometrySchlickGGX_IBL(cosTheta, roughness) * GeometrySchlickGGX_IBL(NdotL, roughness);
					const float GVis = (G * VdotH) / (NdotH * cosTheta);
					const float oneMinusVH = 1.0f - VdotH;
					const float Fc = oneMinusVH * oneMinusVH * oneMinusVH * oneMinusVH * oneMinusVH;
					sumScale += (1.0f - Fc) * GVis;
					sumBias += Fc * GVis;
				}
			}
			const float scale = ClampVal(sumScale / static_cast<float>(kGGXSamples), 0.0f, 1.0f);
			const float bias = ClampVal(sumBias / static_cast<float>(kGGXSamples), 0.0f, 1.0f);
			ltc2[y * kSize + x] = glm::vec4(scale, bias, 0.0f, 1.0f);
		}
	}

	ASSERT_RESULT(device->CreateTexture(m_LTC1Texture));
	m_LTC1Texture->InitMemoryFromData(ltc1.data(), "LTC1_LUT", kSize, kSize, 1, PF_R32G32B32A32_FLOAT, false, false, false);
	m_LTC1Texture->InitDevice(false);

	ASSERT_RESULT(device->CreateTexture(m_LTC2Texture));
	m_LTC2Texture->InitMemoryFromData(ltc2.data(), "LTC2_LUT", kSize, kSize, 1, PF_R32G32B32A32_FLOAT, false, false, false);
	m_LTC2Texture->InitDevice(false);

	m_LTCReady = (m_LTC1Texture->GetFrameBuffer() != nullptr) && (m_LTC2Texture->GetFrameBuffer() != nullptr);
	return m_LTCReady;
}

bool KLightManager::InitDebugDraw()
{
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	if (!device)
	{
		return false;
	}

	if (!KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "debug.vert", m_DebugLineVS, false) ||
		!KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "debug.frag", m_DebugLineFS, false))
	{
		return false;
	}

	VertexFormat formats[] = { VF_DEBUG_POINT };
	ASSERT_RESULT(device->CreatePipeline(m_DebugLinePipeline));
	m_DebugLinePipeline->SetVertexBinding(formats, ARRAY_SIZE(formats));
	m_DebugLinePipeline->SetShader(ST_VERTEX, *m_DebugLineVS);
	m_DebugLinePipeline->SetShader(ST_FRAGMENT, *m_DebugLineFS);
	m_DebugLinePipeline->SetPrimitiveTopology(PT_LINE_LIST);
	m_DebugLinePipeline->SetBlendEnable(false);
	m_DebugLinePipeline->SetCullMode(CM_NONE);
	m_DebugLinePipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
	m_DebugLinePipeline->SetPolygonMode(PM_FILL);
	m_DebugLinePipeline->SetColorWrite(true, true, true, true);
	m_DebugLinePipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, false);
	IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
	m_DebugLinePipeline->SetConstantBuffer(CBT_CAMERA, ST_VERTEX, cameraBuffer);
	m_DebugLinePipeline->SetDebugName("LightDebugWireframePipeline");
	m_DebugLinePipeline->Init();

	auto BuildLineVB = [&](const std::vector<KDebugLineVertex>& verts, IKVertexBufferPtr& outVB, KVertexData& outData, const char* name)
	{
		if (verts.empty()) return;
		ASSERT_RESULT(device->CreateVertexBuffer(outVB));
		outVB->InitMemory(static_cast<uint32_t>(verts.size()), sizeof(KDebugLineVertex), verts.data());
		outVB->InitDevice(false);
		outVB->SetDebugName(name);
		outData.Reset();
		outData.vertexBuffers.push_back(outVB);
		outData.vertexFormats.push_back(VF_DEBUG_POINT);
		outData.vertexCount = static_cast<uint32_t>(verts.size());
		outData.vertexStart = 0;
	};

	// 1. Unit point light wireframe: 3 orthogonal circles (radius 1) + center cross
	{
		constexpr int kSeg = 32;
		std::vector<KDebugLineVertex> verts;
		verts.reserve(kSeg * 6 + 6);
		for (int i = 0; i < kSeg; ++i)
		{
			float a0 = (2.0f * kPi * i) / kSeg;
			float a1 = (2.0f * kPi * (i + 1)) / kSeg;
			float c0 = std::cos(a0), s0 = std::sin(a0);
			float c1 = std::cos(a1), s1 = std::sin(a1);
			verts.push_back({ glm::vec3(c0, s0, 0.0f) }); verts.push_back({ glm::vec3(c1, s1, 0.0f) });
			verts.push_back({ glm::vec3(c0, 0.0f, s0) }); verts.push_back({ glm::vec3(c1, 0.0f, s1) });
			verts.push_back({ glm::vec3(0.0f, c0, s0) }); verts.push_back({ glm::vec3(0.0f, c1, s1) });
		}
		verts.push_back({ glm::vec3(-0.08f, 0.0f, 0.0f) }); verts.push_back({ glm::vec3(0.08f, 0.0f, 0.0f) });
		verts.push_back({ glm::vec3(0.0f, -0.08f, 0.0f) }); verts.push_back({ glm::vec3(0.0f, 0.08f, 0.0f) });
		verts.push_back({ glm::vec3(0.0f, 0.0f, -0.08f) }); verts.push_back({ glm::vec3(0.0f, 0.0f, 0.08f) });
		BuildLineVB(verts, m_UnitPointWireVB, m_UnitPointWireData, "LightDebugPointVB");
	}

	// 2. Unit spot cone: apex at origin, opening along -Z with length 1 and base radius 1
	{
		constexpr int kSeg = 24;
		std::vector<KDebugLineVertex> verts;
		for (int i = 0; i < kSeg; ++i)
		{
			float a0 = (2.0f * kPi * i) / kSeg;
			float a1 = (2.0f * kPi * (i + 1)) / kSeg;
			verts.push_back({ glm::vec3(std::cos(a0), std::sin(a0), -1.0f) });
			verts.push_back({ glm::vec3(std::cos(a1), std::sin(a1), -1.0f) });
		}
		for (int i = 0; i < 4; ++i)
		{
			float a = (0.5f * kPi * i);
			verts.push_back({ glm::vec3(0.0f, 0.0f, 0.0f) });
			verts.push_back({ glm::vec3(std::cos(a), std::sin(a), -1.0f) });
		}
		verts.push_back({ glm::vec3(0.0f, 0.0f, 0.0f) });
		verts.push_back({ glm::vec3(0.0f, 0.0f, -1.0f) });
		BuildLineVB(verts, m_UnitSpotWireVB, m_UnitSpotWireData, "LightDebugSpotVB");
	}

	// 3. Unit directional arrow along -Z
	{
		std::vector<KDebugLineVertex> verts = {
			{ glm::vec3(0.0f, 0.0f, 0.0f) }, { glm::vec3(0.0f, 0.0f, -1.0f) },
			{ glm::vec3(0.0f, 0.0f, -1.0f) }, { glm::vec3(0.15f, 0.0f, -0.75f) },
			{ glm::vec3(0.0f, 0.0f, -1.0f) }, { glm::vec3(-0.15f, 0.0f, -0.75f) },
			{ glm::vec3(0.0f, 0.0f, -1.0f) }, { glm::vec3(0.0f, 0.15f, -0.75f) },
			{ glm::vec3(0.0f, 0.0f, -1.0f) }, { glm::vec3(0.0f, -0.15f, -0.75f) },
		};
		BuildLineVB(verts, m_UnitDirWireVB, m_UnitDirWireData, "LightDebugDirVB");
	}

	// 4. Unit rect area light quad in XY plane ([-0.5, 0.5]) + normal arrow along -Z
	{
		std::vector<KDebugLineVertex> verts = {
			{ glm::vec3(-0.5f, -0.5f, 0.0f) }, { glm::vec3(0.5f, -0.5f, 0.0f) },
			{ glm::vec3(0.5f, -0.5f, 0.0f) },  { glm::vec3(0.5f, 0.5f, 0.0f) },
			{ glm::vec3(0.5f, 0.5f, 0.0f) },   { glm::vec3(-0.5f, 0.5f, 0.0f) },
			{ glm::vec3(-0.5f, 0.5f, 0.0f) },  { glm::vec3(-0.5f, -0.5f, 0.0f) },
			{ glm::vec3(0.0f, 0.0f, 0.0f) },   { glm::vec3(0.0f, 0.0f, -0.5f) },
		};
		BuildLineVB(verts, m_UnitAreaWireVB, m_UnitAreaWireData, "LightDebugAreaVB");
	}

	return true;
}

void KLightManager::RegisterLight(IKEntity* entity)
{
	if (!entity) return;
	auto it = std::find(m_LightEntities.begin(), m_LightEntities.end(), entity);
	if (it == m_LightEntities.end())
	{
		m_LightEntities.push_back(entity);
		MarkDirty(true);
		m_ForceRedrawLocalShadows = true;
	}
}

void KLightManager::UnregisterLight(IKEntity* entity)
{
	if (!entity) return;
	auto it = std::find(m_LightEntities.begin(), m_LightEntities.end(), entity);
	if (it != m_LightEntities.end())
	{
		m_LightEntities.erase(it);
		MarkDirty(true);
		m_ForceRedrawLocalShadows = true;
	}
}

void KLightManager::ClearRegisteredLights()
{
	if (!m_LightEntities.empty())
	{
		m_LightEntities.clear();
		MarkDirty(true);
		m_ForceRedrawLocalShadows = true;
	}
}

IKStorageBufferPtr KLightManager::GetGlobalStorageBuffer(uint16_t binding) const
{
	switch (binding)
	{
	case SBT_LIGHT_DATA:            return m_LightDataBuffer;
	case SBT_SHADOW_ATLAS_DATA:     return m_ShadowAtlasDataBuffer;
	case SBT_CLUSTER_LIGHT_GRID:    return m_ClusterLightGridBuffer;
	case SBT_CLUSTER_LIGHT_INDICES: return m_ClusterLightIndicesBuffer;
	default:                        return nullptr;
	}
}

void KLightManager::MarkDirty(bool bumpRevision)
{
	m_Dirty = true;
	if (bumpRevision)
	{
		m_LightRevision.fetch_add(1, std::memory_order_release);
	}
}

void KLightManager::InvalidateLocalShadows()
{
	m_ForceRedrawLocalShadows = true;
	m_LastTileSignatures.clear();
}

void KLightManager::SetSunOverride(bool overrideDirection, const glm::vec3& travelDir, bool overrideRadiance, const glm::vec3& radiance)
{
	const glm::vec3 normDir = SafeNormalize(travelDir, glm::vec3(0.0f, -1.0f, 0.0f));
	const glm::vec3 clampedRad(
		std::isfinite(radiance.x) ? std::max(radiance.x, 0.0f) : 0.0f,
		std::isfinite(radiance.y) ? std::max(radiance.y, 0.0f) : 0.0f,
		std::isfinite(radiance.z) ? std::max(radiance.z, 0.0f) : 0.0f);
	const bool changed =
		(m_SunOverrideDirection != overrideDirection) ||
		(m_SunOverrideRadiance != overrideRadiance) ||
		(overrideDirection && glm::dot(m_SunOverrideDir, normDir) < 0.999999f) ||
		(overrideRadiance && glm::length(m_SunOverrideRad - clampedRad) > 1e-4f);

	m_SunOverrideDirection = overrideDirection;
	m_SunOverrideRadiance = overrideRadiance;
	if (overrideDirection) m_SunOverrideDir = normDir;
	if (overrideRadiance) m_SunOverrideRad = clampedRad;

	if (changed)
	{
		MarkDirty(true);
	}
}

void KLightManager::ClearSunOverride()
{
	if (m_SunOverrideDirection || m_SunOverrideRadiance)
	{
		m_SunOverrideDirection = false;
		m_SunOverrideRadiance = false;
		MarkDirty(true);
	}
}

void KLightManager::RebuildLightBuffers(const KCamera* mainCamera)
{
	std::vector<KGPULight> dirLights;
	std::vector<KGPULight> localLights;
	m_ShadowTileRequests.clear();
	m_DebugLights.clear();
	m_Stats = {};

	// 2D Shadow Atlas: ATLAS_GRID_DIM x ATLAS_GRID_DIM (8x8 = 64 tiles; 512px each in 4096 atlas)
	const uint32_t tilePixelSize = m_ShadowAtlasSize / ATLAS_GRID_DIM;
	const float tileUVScale = 1.0f / static_cast<float>(ATLAS_GRID_DIM);
	uint32_t nextTileIndex = 0;

	std::vector<KGPUShadowTile> shadowTiles(MAX_SHADOW_TILES);
	auto AllocShadowTile = [&](const KCamera& lightCam, float depthBias, float normalBias, uint32_t& outTileIdx) -> bool
	{
		if (nextTileIndex >= MAX_SHADOW_TILES)
		{
			return false;
		}
		outTileIdx = nextTileIndex++;
		const uint32_t gx = outTileIdx % ATLAS_GRID_DIM;
		const uint32_t gy = outTileIdx / ATLAS_GRID_DIM;

		KShadowTileRequest req;
		req.tileIndex = outTileIdx;
		req.pixelX = gx * tilePixelSize;
		req.pixelY = gy * tilePixelSize;
		req.pixelSize = tilePixelSize;
		req.camera = lightCam;

		const glm::mat4 vp = lightCam.GetProjectiveMatrix() * lightCam.GetViewMatrix();
		req.signature = HashMat4(vp) ^ KRenderGlobal::GetMaterialRevision();
		auto prevIt = m_LastTileSignatures.find(outTileIdx);
		req.dirty = m_ForceRedrawLocalShadows || !m_AtlasCleared || (prevIt == m_LastTileSignatures.end()) || (prevIt->second != req.signature);

		m_ShadowTileRequests.push_back(req);

		KGPUShadowTile& outGPU = shadowTiles[outTileIdx];
		outGPU.lightViewProj = vp;
		outGPU.atlasRect = glm::vec4(static_cast<float>(gx) * tileUVScale, static_cast<float>(gy) * tileUVScale, tileUVScale, tileUVScale);
		outGPU.params = glm::vec4(depthBias, normalBias, 1.0f / static_cast<float>(m_ShadowAtlasSize), lightCam.GetNear());
		return true;
	};

	int primarySunIdx = -1;
	int primarySunDebugIdx = -1;
	m_HasSceneDirectionalLight = false;

	for (IKEntity* entity : m_LightEntities)
	{
		if (!entity) continue;
		KLightComponent* lightComp = nullptr;
		if (!entity->GetComponent(CT_LIGHT, &lightComp) || !lightComp)
		{
			continue;
		}
		const KLightDesc& desc = lightComp->GetDesc_RenderThread();
		if (!desc.enabled)
		{
			continue;
		}

		glm::mat4 world(1.0f);
		KTransformComponent* transformComp = nullptr;
		if (entity->GetComponent(CT_TRANSFORM, &transformComp) && transformComp)
		{
			world = transformComp->GetFinal_RenderThread();
		}

		const glm::vec3 worldPos = glm::vec3(world[3]);
		const glm::mat3 rotMat(world);
		const glm::vec3 worldForward = SafeNormalize(rotMat * glm::vec3(0.0f, 0.0f, -1.0f), glm::vec3(0.0f, -1.0f, 0.0f));
		const glm::vec3 worldRight = SafeNormalize(rotMat * glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f));
		// Right-handed basis (right, up, -forward): (-forward) x right = right x forward = +up
		const glm::vec3 worldUp = SafeNormalize(glm::cross(worldRight, worldForward), glm::vec3(0.0f, 1.0f, 0.0f));

		const glm::vec3 radiance = glm::max(desc.color, glm::vec3(0.0f)) * std::max(desc.intensity, 0.0f);

		KGPULight gpu{};
		uint32_t flags = 0;
		if (desc.twoSided) flags |= GPU_LIGHT_FLAG_TWO_SIDED;
		if (desc.castShadow) flags |= GPU_LIGHT_FLAG_CAST_SHADOW;

		gpu.colorAndVolumetric = glm::vec4(radiance, std::max(desc.volumetricIntensity, 0.0f));
		gpu.areaRightAndShadowIdx = glm::vec4(worldRight, IntBitsToFloat(-1));
		gpu.areaUpAndShadowBias = glm::vec4(worldUp, desc.shadowNormalBias);

		KDebugLightEntry dbg{};
		dbg.type = desc.type;
		dbg.position = worldPos;
		dbg.forward = worldForward;
		dbg.right = worldRight;
		dbg.up = worldUp;
		dbg.color = glm::clamp(desc.color, glm::vec3(0.05f), glm::vec3(1.0f));
		dbg.range = desc.range;
		dbg.outerConeRad = glm::radians(ClampVal(desc.outerConeAngle, 1.0f, 89.0f));
		dbg.areaWidth = desc.areaWidth;
		dbg.areaHeight = desc.areaHeight;
		m_DebugLights.push_back(dbg);

		if (desc.type == LT_DIRECTIONAL)
		{
			if (dirLights.size() + localLights.size() >= MAX_GPU_LIGHTS) continue;
			m_HasSceneDirectionalLight = true;
			const bool isSun = desc.isPrimarySun || (primarySunIdx < 0);
			if (desc.isPrimarySun || primarySunIdx < 0)
			{
				if (primarySunIdx >= 0 && desc.isPrimarySun)
				{
					// Clear previous auto-selected primary flag
					uint32_t prevBits = 0;
					std::memcpy(&prevBits, &dirLights[primarySunIdx].directionAndType.w, sizeof(prevBits));
					prevBits &= ~(GPU_LIGHT_FLAG_PRIMARY_SUN << 8);
					dirLights[primarySunIdx].directionAndType.w = UintBitsToFloat(prevBits);
				}
				primarySunIdx = static_cast<int>(dirLights.size());
				primarySunDebugIdx = static_cast<int>(m_DebugLights.size()) - 1;
			}
			if (isSun)
			{
				flags |= GPU_LIGHT_FLAG_PRIMARY_SUN;
			}
			gpu.positionAndRange = glm::vec4(worldPos, 0.0f);
			gpu.directionAndType = glm::vec4(worldForward, UintBitsToFloat(static_cast<uint32_t>(LT_DIRECTIONAL) | (flags << 8)));
			dirLights.push_back(gpu);
			m_Stats.directionalCount++;
		}
		else if (desc.type == LT_POINT)
		{
			// Reserve 1 slot for fallback default sun if no directional light has been seen yet
			const uint32_t maxLocalAllowed = MAX_GPU_LIGHTS - std::max<uint32_t>(static_cast<uint32_t>(dirLights.size()), 1u);
			if (localLights.size() >= maxLocalAllowed) continue;
			const float range = std::max(desc.range, 0.01f);
			const float invRangeSq = 1.0f / (range * range);
			int32_t shadowBase = -1;
			if (m_EnableLocalShadows && desc.castShadow && (nextTileIndex + 6u <= MAX_SHADOW_TILES))
			{
				static const glm::vec3 kCubeDirs[6] = {
					glm::vec3( 1.0f,  0.0f,  0.0f),
					glm::vec3(-1.0f,  0.0f,  0.0f),
					glm::vec3( 0.0f,  1.0f,  0.0f),
					glm::vec3( 0.0f, -1.0f,  0.0f),
					glm::vec3( 0.0f,  0.0f,  1.0f),
					glm::vec3( 0.0f,  0.0f, -1.0f)
				};
				static const glm::vec3 kCubeUps[6] = {
					glm::vec3(0.0f, -1.0f,  0.0f),
					glm::vec3(0.0f, -1.0f,  0.0f),
					glm::vec3(0.0f,  0.0f,  1.0f),
					glm::vec3(0.0f,  0.0f, -1.0f),
					glm::vec3(0.0f, -1.0f,  0.0f),
					glm::vec3(0.0f, -1.0f,  0.0f)
				};
				shadowBase = static_cast<int32_t>(nextTileIndex);
				const float pointNear = std::min(std::max(0.15f, range * 0.015f), range * 0.25f);
				for (int face = 0; face < 6; ++face)
				{
					KCamera faceCam;
					faceCam.SetPosition(worldPos);
					faceCam.LookAt(worldPos + kCubeDirs[face], kCubeUps[face]);
					// 92 deg FOV provides ~3px guard-band overlap across cube-face seams for seamless 3x3 PCF
					faceCam.SetPerspective(glm::radians(92.0f), 1.0f, pointNear, range);
					uint32_t tileIdx = 0;
					AllocShadowTile(faceCam, desc.shadowBias, desc.shadowNormalBias, tileIdx);
				}
			}
			gpu.positionAndRange = glm::vec4(worldPos, range);
			gpu.directionAndType = glm::vec4(worldForward, UintBitsToFloat(static_cast<uint32_t>(LT_POINT) | (flags << 8)));
			gpu.shapeParams = glm::vec4(std::max(desc.sourceRadius, 0.0f), invRangeSq, 0.0f, 0.0f);
			gpu.areaRightAndShadowIdx.w = IntBitsToFloat(shadowBase);
			localLights.push_back(gpu);
			m_Stats.pointCount++;
		}
		else if (desc.type == LT_SPOT)
		{
			const uint32_t maxLocalAllowed = MAX_GPU_LIGHTS - std::max<uint32_t>(static_cast<uint32_t>(dirLights.size()), 1u);
			if (localLights.size() >= maxLocalAllowed) continue;
			const float range = std::max(desc.range, 0.01f);
			const float invRangeSq = 1.0f / (range * range);
			const float outerRad = glm::radians(ClampVal(desc.outerConeAngle, 1.0f, 89.0f));
			const float innerRad = glm::radians(ClampVal(desc.innerConeAngle, 0.0f, desc.outerConeAngle));
			const float cosOuter = std::cos(outerRad);
			const float cosInner = std::max(std::cos(innerRad), cosOuter + 1e-4f);
			int32_t shadowBase = -1;
			if (m_EnableLocalShadows && desc.castShadow)
			{
				KCamera spotCam;
				spotCam.SetPosition(worldPos);
				glm::vec3 up = (std::abs(worldForward.y) > 0.99f) ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
				spotCam.LookAt(worldPos + worldForward, up);
				const float spotNear = std::min(std::max(0.15f, range * 0.015f), range * 0.25f);
				spotCam.SetPerspective(std::min(outerRad * 2.0f, glm::radians(170.0f)), 1.0f, spotNear, range);
				uint32_t tileIdx = 0;
				if (AllocShadowTile(spotCam, desc.shadowBias, desc.shadowNormalBias, tileIdx))
				{
					shadowBase = static_cast<int32_t>(tileIdx);
				}
			}
			gpu.positionAndRange = glm::vec4(worldPos, range);
			gpu.directionAndType = glm::vec4(worldForward, UintBitsToFloat(static_cast<uint32_t>(LT_SPOT) | (flags << 8)));
			gpu.shapeParams = glm::vec4(cosInner, cosOuter, invRangeSq, 0.0f);
			gpu.areaRightAndShadowIdx.w = IntBitsToFloat(shadowBase);
			localLights.push_back(gpu);
			m_Stats.spotCount++;
		}
		else if (desc.type == LT_RECT_AREA)
		{
			const uint32_t maxLocalAllowed = MAX_GPU_LIGHTS - std::max<uint32_t>(static_cast<uint32_t>(dirLights.size()), 1u);
			if (localLights.size() >= maxLocalAllowed) continue;
			const float range = std::max(desc.range, 0.01f);
			const float invRangeSq = 1.0f / (range * range);
			gpu.positionAndRange = glm::vec4(worldPos, range);
			gpu.directionAndType = glm::vec4(worldForward, UintBitsToFloat(static_cast<uint32_t>(LT_RECT_AREA) | (flags << 8)));
			gpu.shapeParams = glm::vec4(std::max(desc.areaWidth * 0.5f, 0.01f), std::max(desc.areaHeight * 0.5f, 0.01f), invRangeSq, 0.0f);
			localLights.push_back(gpu);
			m_Stats.areaCount++;
		}
	}

	// Backward compatibility: if no directional light entity exists in scene, synthesize the default CSM sun light
	if (dirLights.empty())
	{
		glm::vec3 sunForward = SafeNormalize(KRenderGlobal::CascadedShadowMap.GetCamera().GetForward(), glm::vec3(0.0f, -1.0f, 0.0f));
		glm::vec3 sunRadiance = glm::max(m_DefaultSunColor, glm::vec3(0.0f)) * std::max(m_DefaultSunIntensity, 0.0f);

		KGPULight sun{};
		const uint32_t flags = GPU_LIGHT_FLAG_PRIMARY_SUN | GPU_LIGHT_FLAG_CAST_SHADOW;
		sun.positionAndRange = glm::vec4(0.0f, 0.0f, 0.0f, 0.0f);
		sun.directionAndType = glm::vec4(sunForward, UintBitsToFloat(static_cast<uint32_t>(LT_DIRECTIONAL) | (flags << 8)));
		sun.colorAndVolumetric = glm::vec4(sunRadiance, 1.0f);
		sun.areaRightAndShadowIdx = glm::vec4(1.0f, 0.0f, 0.0f, IntBitsToFloat(-1));
		sun.areaUpAndShadowBias = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);
		dirLights.push_back(sun);
		primarySunIdx = 0;
		m_EffectiveSunDirection = sunForward;
		m_EffectiveSunRadiance = sunRadiance;
		m_Stats.directionalCount = 1;
	}
	else if (primarySunIdx >= 0)
	{
		const KGPULight& sun = dirLights[primarySunIdx];
		m_EffectiveSunDirection = glm::vec3(sun.directionAndType);
		m_EffectiveSunRadiance = glm::vec3(sun.colorAndVolumetric);
	}

	// Apply Sky Atmosphere / Time-of-Day override to the single primary sun + CSM
	if (primarySunIdx >= 0 && (m_SunOverrideDirection || m_SunOverrideRadiance))
	{
		KGPULight& sun = dirLights[primarySunIdx];
		if (m_SunOverrideDirection)
		{
			sun.directionAndType.x = m_SunOverrideDir.x;
			sun.directionAndType.y = m_SunOverrideDir.y;
			sun.directionAndType.z = m_SunOverrideDir.z;
			m_EffectiveSunDirection = m_SunOverrideDir;
		}
		if (m_SunOverrideRadiance)
		{
			sun.colorAndVolumetric.x = m_SunOverrideRad.x;
			sun.colorAndVolumetric.y = m_SunOverrideRad.y;
			sun.colorAndVolumetric.z = m_SunOverrideRad.z;
			m_EffectiveSunRadiance = m_SunOverrideRad;
		}
		// Keep the primary directional light debug gizmo aligned with the active ToD sun
		if (primarySunDebugIdx >= 0 && primarySunDebugIdx < static_cast<int>(m_DebugLights.size()))
		{
			KDebugLightEntry& dbg = m_DebugLights[primarySunDebugIdx];
			if (m_SunOverrideDirection)
			{
				dbg.forward = m_EffectiveSunDirection;
			}
			if (m_SunOverrideRadiance)
			{
				const float maxComp = std::max({ m_EffectiveSunRadiance.r, m_EffectiveSunRadiance.g, m_EffectiveSunRadiance.b, 1e-4f });
				dbg.color = glm::clamp(m_EffectiveSunRadiance / maxComp, glm::vec3(0.05f), glm::vec3(1.0f));
			}
		}
	}

	if (primarySunIdx >= 0 && (m_HasSceneDirectionalLight || m_SunOverrideDirection))
	{
		SyncCameraForward(KRenderGlobal::CascadedShadowMap.GetCamera(), m_EffectiveSunDirection);
	}

	// Truncate if exceeding MAX_GPU_LIGHTS
	const uint32_t dirCount = std::min<uint32_t>(static_cast<uint32_t>(dirLights.size()), MAX_GPU_LIGHTS);
	const uint32_t localCount = std::min<uint32_t>(static_cast<uint32_t>(localLights.size()), MAX_GPU_LIGHTS - dirCount);

	const float nearZ = (mainCamera && mainCamera->GetNear() > 1e-4f) ? mainCamera->GetNear() : 0.1f;
	const float farZ = (mainCamera && mainCamera->GetFar() > nearZ) ? mainCamera->GetFar() : 1000.0f;
	const float logScale = static_cast<float>(CLUSTER_GRID_Z) / std::log(farZ / nearZ);
	const float logBias = -static_cast<float>(CLUSTER_GRID_Z) * std::log(nearZ) / std::log(farZ / nearZ);

	const bool useClustered = m_EnableClusteredCulling && m_ClusterBuildAABBPipeline && m_ClusterCullLightsPipeline && (localCount > 0);
	uint32_t headerFlags = 0;
	if (useClustered) headerFlags |= GPU_LIGHT_HEADER_CLUSTERED;
	if (m_EnableLocalShadows && nextTileIndex > 0) headerFlags |= GPU_LIGHT_HEADER_SHADOW_ATLAS;
	if (m_LTCReady) headerFlags |= GPU_LIGHT_HEADER_LTC_READY;

	KGPULightHeader header{};
	header.counts = glm::uvec4(dirCount, localCount, nextTileIndex, headerFlags);
	header.clusterDim = glm::uvec4(CLUSTER_GRID_X, CLUSTER_GRID_Y, CLUSTER_GRID_Z, MAX_LIGHTS_PER_CLUSTER);
	header.clusterZParams = glm::vec4(logScale, logBias, nearZ, farZ);

	const uint32_t allocLightSlots = std::max<uint32_t>(dirCount + localCount, 1u);
	const size_t totalBytes = sizeof(KGPULightHeader) + sizeof(KGPULight) * allocLightSlots;
	auto snapshot = std::make_shared<std::vector<uint8_t>>(totalBytes, 0);
	std::memcpy(snapshot->data(), &header, sizeof(KGPULightHeader));
	uint8_t* dst = snapshot->data() + sizeof(KGPULightHeader);
	if (dirCount > 0)
	{
		std::memcpy(dst, dirLights.data(), sizeof(KGPULight) * dirCount);
		dst += sizeof(KGPULight) * dirCount;
	}
	if (localCount > 0)
	{
		std::memcpy(dst, localLights.data(), sizeof(KGPULight) * localCount);
	}
	m_LightUploadSnapshot = std::move(snapshot);

	// Pre-transform compact 32-byte view-space culling data once per frame on CPU
	// (eliminates 8,000+ redundant per-tile mat4 transforms & sqrt spot spheres on GPU)
	const glm::mat4 viewMat = mainCamera ? mainCamera->GetViewMatrix() : glm::mat4(1.0f);
	const glm::mat3 viewRot(viewMat);
	auto cullSnapshot = std::make_shared<std::vector<KGPULightCullData>>(std::max<uint32_t>(localCount, 1u));
	for (uint32_t i = 0; i < localCount; ++i)
	{
		const KGPULight& l = localLights[i];
		uint32_t packed = 0;
		std::memcpy(&packed, &l.directionAndType.w, sizeof(uint32_t));
		const uint32_t lightType = packed & 0xFFu;
		const uint32_t lightFlags = (packed >> 8u) & 0xFFu;
		int32_t shadowBase = -1;
		std::memcpy(&shadowBase, &l.areaRightAndShadowIdx.w, sizeof(int32_t));
		const bool hasShadow = m_EnableLocalShadows && (nextTileIndex > 0) && (shadowBase >= 0);
		const bool twoSided = (lightFlags & GPU_LIGHT_FLAG_TWO_SIDED) != 0u;

		const glm::vec3 posW(l.positionAndRange.x, l.positionAndRange.y, l.positionAndRange.z);
		const float range = l.positionAndRange.w;
		glm::vec3 fwdW(l.directionAndType.x, l.directionAndType.y, l.directionAndType.z);
		const float fwdLenSq = glm::dot(fwdW, fwdW);
		fwdW = (fwdLenSq > 1e-10f) ? (fwdW * (1.0f / std::sqrt(fwdLenSq))) : glm::vec3(0.0f, -1.0f, 0.0f);

		glm::vec3 boundCenterW = posW;
		float boundRadius = range;
		float cosOuter = 0.0f;

		if (lightType == static_cast<uint32_t>(LT_SPOT) && range > 0.0f)
		{
			cosOuter = std::max(0.001f, std::min(0.9999f, l.shapeParams.y));
			if (cosOuter < 0.70710678f)
			{
				boundCenterW = posW + fwdW * (range * cosOuter);
				boundRadius = range * std::sqrt(std::max(1.0f - cosOuter * cosOuter, 0.0f));
			}
			else
			{
				const float r = range / (2.0f * cosOuter);
				boundCenterW = posW + fwdW * r;
				boundRadius = r;
			}
		}

		const glm::vec3 viewCenter = glm::vec3(viewMat * glm::vec4(boundCenterW, 1.0f));
		glm::vec3 viewFwd = viewRot * fwdW;
		const float vfLenSq = glm::dot(viewFwd, viewFwd);
		if (vfLenSq > 1e-10f) viewFwd *= (1.0f / std::sqrt(vfLenSq));

		const uint32_t cosOuter16 = static_cast<uint32_t>(std::round(std::max(0.0f, std::min(1.0f, cosOuter)) * 65535.0f)) & 0xFFFFu;
		const uint32_t metaBits = (lightType & 0xFFu)
			| (hasShadow ? (1u << 8u) : 0u)
			| (twoSided ? (1u << 9u) : 0u)
			| (cosOuter16 << 16u);
		float metaFloat = 0.0f;
		std::memcpy(&metaFloat, &metaBits, sizeof(float));

		KGPULightCullData& dstCull = (*cullSnapshot)[i];
		dstCull.viewSphere = glm::vec4(viewCenter, boundRadius);
		dstCull.viewDirAndMeta = glm::vec4(viewFwd, metaFloat);
	}
	m_LightCullUploadSnapshot = std::move(cullSnapshot);

	shadowTiles.resize(std::max<uint32_t>(nextTileIndex, 1u));
	auto tileSnapshot = std::make_shared<std::vector<KGPUShadowTile>>(std::move(shadowTiles));
	m_ShadowTileUploadSnapshot = std::move(tileSnapshot);

	// Detect any transform/parameter/count change automatically so all GI backends invalidate on moved lights.
	const uint64_t lightHash = HashLightState(dirCount, dirLights, localCount, localLights);
	if (lightHash != m_LastLightBufferHash)
	{
		m_LastLightBufferHash = lightHash;
		m_LightRevision.fetch_add(1, std::memory_order_release);
	}
	bool significantLightMotion = false;
	if (m_PreviousLocalLights.size() != localCount)
	{
		significantLightMotion = true;
	}
	else
	{
		const float activeViewFar = mainCamera ? std::max(mainCamera->GetFar(), 1000.0f) : 10000.0f;
		for (uint32_t i = 0; i < localCount; ++i)
		{
			// Only lights that influence the active camera neighborhood can trigger viewport dynamic reaction
			// (prevents off-screen distant vehicle wraps kilometers away from pulsing static buildings).
			if (m_LightCullUploadSnapshot && i < m_LightCullUploadSnapshot->size())
			{
				const glm::vec4 vs = (*m_LightCullUploadSnapshot)[i].viewSphere;
				const float viewDist = glm::length(glm::vec3(vs));
				const float reach = std::max(vs.w, 100.0f) * 2.5f + 600.0f;
				const bool inFront = (-vs.z + vs.w * 2.0f) > -200.0f && (-vs.z - vs.w * 2.0f) < activeViewFar;
				if (!inFront || viewDist > reach)
				{
					continue;
				}
			}

			const KGPULight& prev = m_PreviousLocalLights[i];
			const KGPULight& curr = localLights[i];
			const float rangeScale = std::max(prev.positionAndRange.w, curr.positionAndRange.w);
			const float moveThreshold = std::max(0.75f, rangeScale * 0.035f);
			if (glm::length(glm::vec3(curr.positionAndRange) - glm::vec3(prev.positionAndRange)) > moveThreshold)
			{
				significantLightMotion = true;
				break;
			}

			const glm::vec3 prevDir = SafeNormalize(glm::vec3(prev.directionAndType), glm::vec3(0.0f));
			const glm::vec3 currDir = SafeNormalize(glm::vec3(curr.directionAndType), glm::vec3(0.0f));
			if (glm::length(prevDir) > 0.5f && glm::length(currDir) > 0.5f &&
				glm::dot(prevDir, currDir) < 0.985f)
			{
				significantLightMotion = true;
				break;
			}

			const glm::vec3 prevColor(prev.colorAndVolumetric);
			const glm::vec3 currColor(curr.colorAndVolumetric);
			const float prevScale = std::max({ prevColor.r, prevColor.g, prevColor.b, 0.0f });
			const float currScale = std::max({ currColor.r, currColor.g, currColor.b, 0.0f });
			const glm::vec3 prevHue = (prevScale > 1e-5f) ? (prevColor / prevScale) : glm::vec3(0.0f);
			const glm::vec3 currHue = (currScale > 1e-5f) ? (currColor / currScale) : glm::vec3(0.0f);
			if (std::abs(currScale - prevScale) > std::max(0.5f, 0.30f * std::max(currScale, prevScale)) ||
				(prevScale > 1e-5f && currScale > 1e-5f && glm::length(currHue - prevHue) > 0.35f))
			{
				significantLightMotion = true;
				break;
			}
		}
	}
	m_LastFrameLightMotionSignificant = significantLightMotion;
	m_PreviousLocalLights.assign(localLights.begin(), localLights.begin() + localCount);

	m_Stats.totalLights = dirCount + localCount;
	m_Stats.activeShadowTiles = nextTileIndex;
	m_Stats.clusteredActive = useClustered;
	m_Dirty = false;
}

void KLightManager::Update(KRHICommandList& commandList, const KCamera* mainCamera)
{
	if (!m_Initialized)
	{
		return;
	}

	if (m_EnableDebugDraw != m_DebugDrawRegistered)
	{
		if (m_EnableDebugDraw)
		{
			KRenderGlobal::DeferredRenderer.AddCallFunc(DRS_STATE_DEBUG_OBJECT, &m_DebugDrawFunc);
		}
		else
		{
			KRenderGlobal::DeferredRenderer.RemoveCallFunc(DRS_STATE_DEBUG_OBJECT, &m_DebugDrawFunc);
		}
		m_DebugDrawRegistered = m_EnableDebugDraw;
	}

	RebuildLightBuffers(mainCamera);

	// async RecordUpload every frame on PreGraphics command buffer (outside any RenderPass)
	if (m_LightDataBuffer && m_LightUploadSnapshot && !m_LightUploadSnapshot->empty())
	{
		IKStorageBufferPtr storage = m_LightDataBuffer;
		auto snapshot = m_LightUploadSnapshot;
		const size_t bytes = snapshot->size();
		commandList.AddLowLevelRenderJob([storage, snapshot, bytes](IKCommandBufferPtr cb)
		{
			cb->UpdateStorageBuffer(storage, snapshot->data(), 0, bytes);
		});
	}

	if (m_LightCullDataBuffer && m_LightCullUploadSnapshot && !m_LightCullUploadSnapshot->empty())
	{
		IKStorageBufferPtr storage = m_LightCullDataBuffer;
		auto snapshot = m_LightCullUploadSnapshot;
		const size_t bytes = sizeof(KGPULightCullData) * snapshot->size();
		commandList.AddLowLevelRenderJob([storage, snapshot, bytes](IKCommandBufferPtr cb)
		{
			cb->UpdateStorageBuffer(storage, snapshot->data(), 0, bytes);
		});
	}

	if (m_ShadowAtlasDataBuffer && m_ShadowTileUploadSnapshot && !m_ShadowTileUploadSnapshot->empty())
	{
		IKStorageBufferPtr storage = m_ShadowAtlasDataBuffer;
		auto snapshot = m_ShadowTileUploadSnapshot;
		const size_t bytes = sizeof(KGPUShadowTile) * snapshot->size();
		commandList.AddLowLevelRenderJob([storage, snapshot, bytes](IKCommandBufferPtr cb)
		{
			cb->UpdateStorageBuffer(storage, snapshot->data(), 0, bytes);
		});
	}
}

void KLightManager::UpdateLocalShadows(KRHICommandList& commandList, IKRenderScene* scene)
{
	if (!m_Initialized || !m_ShadowAtlasTarget)
	{
		return;
	}

	m_Stats.renderedShadowTiles = 0;

	const bool needFullAtlas = m_EnableLocalShadows && !m_ShadowTileRequests.empty();
	if (needFullAtlas && m_ShadowAtlasAllocatedSize != m_ShadowAtlasSize)
	{
		if (!EnsureShadowAtlasSize(m_ShadowAtlasSize))
		{
			KG_LOGW(LM_RENDER, "Failed to allocate %ux%u LocalShadowAtlas; skipping local shadow pass.", m_ShadowAtlasSize, m_ShadowAtlasSize);
			return;
		}
	}
	else if (!needFullAtlas && m_ShadowAtlasAllocatedSize > 1u)
	{
		EnsureShadowAtlasSize(1u);
	}

	const bool needInitialClear = !m_AtlasCleared;
	bool anyDirtyTile = false;
	for (const KShadowTileRequest& req : m_ShadowTileRequests)
	{
		if (req.dirty)
		{
			anyDirtyTile = true;
			break;
		}
	}

	if (!needInitialClear && (!m_EnableLocalShadows || !m_LocalShadowVS || !m_LocalShadowFS || !anyDirtyTile))
	{
		return;
	}

	commandList.BeginDebugMarker("LocalShadowAtlas", glm::vec4(0.85f, 0.7f, 0.2f, 1.0f));

	if (m_AtlasCleared)
	{
		commandList.Transition(
			m_ShadowAtlasTarget->GetFrameBuffer(),
			PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER,
			PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS,
			IMAGE_LAYOUT_SHADER_READ_ONLY,
			IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT);
	}

	// Clear entire atlas whenever first frame or full redraw is triggered; otherwise load cached tiles and depth-clear only dirty tiles.
	const bool clearWholeAtlas = needInitialClear || m_ForceRedrawLocalShadows || !m_LocalShadowTileClearPipeline;
	IKRenderPassPtr activePass = clearWholeAtlas ? m_ShadowAtlasClearPass : m_ShadowAtlasLoadPass;
	commandList.BeginRenderPass(activePass, SUBPASS_CONTENTS_INLINE);

	if (m_EnableLocalShadows && m_LocalShadowVS && m_LocalShadowFS && scene && !m_ShadowTileRequests.empty())
	{
		IKPipelineHandlePtr clearTileHandle = nullptr;
		if (!clearWholeAtlas && m_LocalShadowTileClearPipeline)
		{
			m_LocalShadowTileClearPipeline->GetHandle(activePass, clearTileHandle);
		}

		std::vector<IKEntity*> tileEntities;
		for (const KShadowTileRequest& req : m_ShadowTileRequests)
		{
			if (!req.dirty && !clearWholeAtlas)
			{
				continue;
			}

			KViewPortArea area;
			area.x = req.pixelX;
			area.y = req.pixelY;
			area.width = req.pixelSize;
			area.height = req.pixelSize;
			commandList.SetViewport(area);

			// Clear ONLY this dirty tile's depth to 1.0 when reusing cached static tiles in load pass
			if (!clearWholeAtlas && clearTileHandle)
			{
				KRenderCommand clearCmd;
				clearCmd.vertexData = &m_LocalShadowTileClearVertexData;
				clearCmd.indexDraw = false;
				clearCmd.pipeline = m_LocalShadowTileClearPipeline;
				clearCmd.pipelineHandle = clearTileHandle;
				commandList.Render(clearCmd);
			}

			commandList.SetDepthBias(0.5f, 0.0f, 1.0f);

			tileEntities.clear();
			scene->GetVisibleEntities(req.camera, tileEntities);

			bool anySubMeshNotReady = false, animatedTile = false;
			for (IKEntity* entity : tileEntities)
			{
				if (!entity) continue;
				KTransformComponent* transform = nullptr;
				KRenderComponent* render = nullptr;
				if (!entity->GetComponent(CT_TRANSFORM, &transform) || !entity->GetComponent(CT_RENDER, &render) || !transform || !render)
				{
					continue;
				}
				const glm::mat4& modelMat = transform->GetFinal_RenderThread();
				const std::vector<KMaterialSubMeshPtr>& subMeshes = render->GetMaterialSubMeshs();
				if (subMeshes.empty())
				{
					// VirtualGeometry or utility render components may have no traditional subMeshes; do not invalidate cache.
					continue;
				}
				for (const KMaterialSubMeshPtr& subMesh : subMeshes)
				{
					if (!subMesh) continue;
					KRenderCommand cmd;
					if (!subMesh->GetRenderCommand(RENDER_STAGE_SHADOW_GEN, cmd))
					{
						anySubMeshNotReady = true;
						continue;
					}
					if (!cmd.vertexData || cmd.vertexData->vertexFormats.empty())
					{
						continue;
					}
					auto displacedVS = subMesh->GetLocalDisplacedVS();
					animatedTile |= displacedVS != nullptr;
					IKPipelinePtr shadowPipe = GetOrCreateLocalShadowPipeline(cmd.vertexData->vertexFormats, displacedVS);
					IKPipelineHandlePtr pipeHandle = nullptr;
					if (!shadowPipe || !shadowPipe->GetHandle(activePass, pipeHandle) || !pipeHandle)
					{
						anySubMeshNotReady = true;
						continue;
					}
					cmd.pipeline = shadowPipe;
					cmd.pipelineHandle = pipeHandle;
					cmd.dynamicConstantUsages.clear();
					if (displacedVS && !KRenderUtil::AssignShadingParameter(cmd, subMesh->GetMaterial())) continue;

					KLocalShadowObjectUBO obj{};
					obj.model = modelMat;
					obj.tileIndex = req.tileIndex;

					KDynamicConstantBufferUsage usage;
					usage.binding = SHADER_BINDING_OBJECT;
					usage.range = sizeof(obj);
					KRenderGlobal::DynamicConstantBufferManager.Alloc(&obj, usage);
					cmd.dynamicConstantUsages.push_back(usage);

					commandList.Render(cmd);
				}
			}

			if (animatedTile) m_LastTileSignatures.erase(req.tileIndex);
			else if (!anySubMeshNotReady)
			{
				m_LastTileSignatures[req.tileIndex] = req.signature;
			}
			m_Stats.renderedShadowTiles++;
		}
	}

	commandList.EndRenderPass();
	commandList.Transition(
		m_ShadowAtlasTarget->GetFrameBuffer(),
		PIPELINE_STAGE_EARLY_FRAGMENT_TESTS | PIPELINE_STAGE_LATE_FRAGMENT_TESTS,
		PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER,
		IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT,
		IMAGE_LAYOUT_SHADER_READ_ONLY);

	m_AtlasCleared = true;
	m_ForceRedrawLocalShadows = false;
	commandList.EndDebugMarker();
}

void KLightManager::ExecuteClusterCull(KRHICommandList& commandList, const KCamera* mainCamera)
{
	if (!m_Initialized || !m_Stats.clusteredActive || !mainCamera)
	{
		return;
	}
	if (!m_ClusterBuildAABBPipeline || !m_ClusterCullLightsPipeline)
	{
		return;
	}

	const glm::mat4 proj = mainCamera->GetProjectiveMatrix();
	const glm::mat4 view = mainCamera->GetViewMatrix();
	if (m_LastClusterWidth != m_Width || m_LastClusterHeight != m_Height || proj != m_LastClusterProj)
	{
		m_ClusterAABBsDirty = true;
		m_LastClusterWidth = m_Width;
		m_LastClusterHeight = m_Height;
		m_LastClusterProj = proj;
	}

	KClusterBuildParams params{};
	params.invProj = glm::inverse(proj);
	params.view = view;
	params.gridDim = glm::uvec4(CLUSTER_GRID_X, CLUSTER_GRID_Y, CLUSTER_GRID_Z, MAX_LIGHTS_PER_CLUSTER);
	params.screenAndZ = glm::vec4(static_cast<float>(m_Width), static_cast<float>(m_Height),
		std::max(mainCamera->GetNear(), 1e-4f), std::max(mainCamera->GetFar(), mainCamera->GetNear() + 1.0f));
	commandList.UpdateUniformBuffer(m_ClusterParamsUBO, &params, 0, sizeof(params));

	commandList.BeginDebugMarker("ClusteredLightCull", glm::vec4(0.95f, 0.85f, 0.25f, 1.0f));

	const uint32_t groupX = (CLUSTER_GRID_X + CLUSTER_CULL_GROUP_SIZE - 1u) / CLUSTER_CULL_GROUP_SIZE;
	const uint32_t groupY = (CLUSTER_GRID_Y + CLUSTER_CULL_GROUP_SIZE - 1u) / CLUSTER_CULL_GROUP_SIZE;
	const uint32_t groupZ = (CLUSTER_GRID_Z + CLUSTER_CULL_GROUP_SIZE - 1u) / CLUSTER_CULL_GROUP_SIZE;

	if (m_ClusterAABBsDirty)
	{
		commandList.Execute(m_ClusterBuildAABBPipeline, groupX, groupY, groupZ);
		m_ClusterAABBsDirty = false;
	}

	// Deterministic fixed-stride per-cluster allocation (offset = clusterIdx * MAX_LIGHTS_PER_CLUSTER); no counter clear needed.
	commandList.Execute(m_ClusterCullLightsPipeline, groupX, groupY, groupZ);

	commandList.EndDebugMarker();
}

void KLightManager::DrawDebugLineMesh(IKRenderPassPtr renderPass, KRHICommandList& commandList, const KVertexData& vertexData, const glm::mat4& model, const glm::vec4& color)
{
	if (vertexData.vertexBuffers.empty() || vertexData.vertexCount == 0 || !m_DebugLinePipeline || !renderPass)
	{
		return;
	}

	IKPipelineHandlePtr handle = nullptr;
	if (!m_DebugLinePipeline->GetHandle(renderPass, handle) || !handle)
	{
		return;
	}

	KRenderCommand cmd;
	cmd.vertexData = &vertexData;
	cmd.indexDraw = false;
	cmd.pipeline = m_DebugLinePipeline;
	cmd.pipelineHandle = handle;

	KConstantDefinition::DEBUG debugData;
	debugData.MODEL.MODEL = model;
	debugData.MODEL.PRVE_MODEL = model;
	debugData.COLOR = color;

	KDynamicConstantBufferUsage usage;
	usage.binding = SHADER_BINDING_OBJECT;
	usage.range = sizeof(debugData);
	KRenderGlobal::DynamicConstantBufferManager.Alloc(&debugData, usage);
	cmd.dynamicConstantUsages.push_back(usage);

	commandList.Render(cmd);
}

void KLightManager::RenderDebugWireframes(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	if (!m_DebugLinePipeline || m_DebugLights.empty())
	{
		return;
	}

	for (const KDebugLightEntry& light : m_DebugLights)
	{
		glm::mat4 basis(1.0f);
		basis[0] = glm::vec4(light.right, 0.0f);
		basis[1] = glm::vec4(light.up, 0.0f);
		basis[2] = glm::vec4(-light.forward, 0.0f);
		basis[3] = glm::vec4(light.position, 1.0f);

		const glm::vec4 col(light.color, 1.0f);

		if (light.type == LT_POINT)
		{
			glm::mat4 model = basis * glm::scale(glm::mat4(1.0f), glm::vec3(light.range));
			DrawDebugLineMesh(renderPass, commandList, m_UnitPointWireData, model, col);
		}
		else if (light.type == LT_SPOT)
		{
			const float radius = light.range * std::tan(std::min(light.outerConeRad, 1.45f));
			glm::mat4 model = basis * glm::scale(glm::mat4(1.0f), glm::vec3(radius, radius, light.range));
			DrawDebugLineMesh(renderPass, commandList, m_UnitSpotWireData, model, col);
		}
		else if (light.type == LT_DIRECTIONAL)
		{
			glm::mat4 model = basis * glm::scale(glm::mat4(1.0f), glm::vec3(10.0f));
			DrawDebugLineMesh(renderPass, commandList, m_UnitDirWireData, model, col);
		}
		else if (light.type == LT_RECT_AREA)
		{
			glm::mat4 model = basis * glm::scale(glm::mat4(1.0f), glm::vec3(light.areaWidth, light.areaHeight, std::max(light.areaWidth, light.areaHeight) * 0.5f));
			DrawDebugLineMesh(renderPass, commandList, m_UnitAreaWireData, model, col);
		}
	}
}
