#include "KWorldDiffuseGICache.h"
#include "Internal/KConstantGlobal.h"
#include "Internal/KRenderGlobal.h"
#include "Publish/KCamera.h"
#include <cmath>
#include <limits>
#include <string>

namespace
{
	constexpr uint32_t GRID_X = WORLD_GI_GRID_X;
	constexpr uint32_t GRID_Y = WORLD_GI_GRID_Y;
	constexpr uint32_t GRID_Z = WORLD_GI_GRID_Z;
	constexpr uint32_t FACE_COUNT = KWorldDiffuseGICache::FACE_COUNT;
	constexpr float CELL_SIZE = WORLD_GI_CELL_SIZE;
	static_assert(GRID_X % WORLD_GI_VOLUME_GROUP_X == 0 && GRID_Y % WORLD_GI_VOLUME_GROUP_Y == 0 &&
		GRID_Z % WORLD_GI_VOLUME_GROUP_Z == 0, "World GI volume dispatch must cover whole workgroups");
	constexpr PixelFormat VOLUME_FORMAT = PF_R16G16B16A16_FLOAT;

	struct WorldGIUpdateGPU
	{
		glm::ivec4 originAndPhase;
		glm::ivec4 previousOriginAndReset;
		glm::uvec4 injectionParams;
	};
	static_assert(sizeof(WorldGIUpdateGPU) == 48 && offsetof(WorldGIUpdateGPU, injectionParams) == 32, "World GI update ABI mismatch");

	uint32_t DivideRoundUp(uint32_t value, uint32_t divisor)
	{
		return (value + divisor - 1) / divisor;
	}
}

KWorldDiffuseGICache::ScreenInput KWorldDiffuseGICache::GetScreenInput()
{
	IKRenderTargetPtr target;
	if (KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI && KRenderGlobal::SDFGI.IsActive())
	{
		target = KRenderGlobal::SDFGI.GetFinalMask();
		return { target ? target->GetFrameBuffer() : nullptr, false };
	}
	if (KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI && KRenderGlobal::Voxilzer.IsInit() && KRenderGlobal::Voxilzer.GetEnable())
	{
		target = KRenderGlobal::Voxilzer.GetFinalMask();
	}
	else if (KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI && KRenderGlobal::ClipmapVoxilzer.IsInit() && KRenderGlobal::ClipmapVoxilzer.GetEnable())
	{
		target = KRenderGlobal::ClipmapVoxilzer.GetFinalMask();
	}
	return { target ? target->GetFrameBuffer() : nullptr, false };
}

bool KWorldDiffuseGICache::Init()
{
	auto* device = KRenderGlobal::RenderDevice;
	std::vector<glm::uvec4> zeros(GRID_X * GRID_Y * GRID_Z * FACE_COUNT, glm::uvec4(0));
	if (!device->CreateStorageBuffer(m_Accumulation) ||
		!m_Accumulation->InitMemory(zeros.size() * sizeof(zeros[0]), zeros.data()) ||
		!m_Accumulation->InitDevice(false, false, true))
	{
		UnInit();
		return false;
	}
	m_Accumulation->SetDebugName("WorldGI_Accumulation");

	std::vector<IKFrameBufferPtr> historyImages(FACE_COUNT);
	std::vector<IKFrameBufferPtr> renderImages(FACE_COUNT);
	static const char* kFaceNames[FACE_COUNT] = { "PosX", "NegX", "PosY", "NegY", "PosZ", "NegZ" };
	for (uint32_t face = 0; face < FACE_COUNT; ++face)
	{
		if (!device->CreateRenderTarget(m_HistoryVolumes[face]) ||
			!m_HistoryVolumes[face]->InitFromStorage3D(GRID_X, GRID_Y, GRID_Z, 1, VOLUME_FORMAT) ||
			!device->CreateRenderTarget(m_RenderVolumes[face]) ||
			!m_RenderVolumes[face]->InitFromStorage3D(GRID_X, GRID_Y, GRID_Z, 1, VOLUME_FORMAT))
		{
			UnInit();
			return false;
		}
		historyImages[face] = m_HistoryVolumes[face]->GetFrameBuffer();
		renderImages[face] = m_RenderVolumes[face]->GetFrameBuffer();
		historyImages[face]->SetDebugName((std::string("WorldGI_History_") + kFaceNames[face]).c_str());
		renderImages[face]->SetDebugName((std::string("WorldGI_Render_") + kFaceNames[face]).c_str());
	}

	KSamplerDescription sampler;
	sampler.minFilter = sampler.magFilter = FM_LINEAR;
	sampler.addressU = sampler.addressV = sampler.addressW = AM_CLAMP_TO_EDGE;
	if (!AcquireVolumeSampler() || !KRenderGlobal::SamplerManager.Acquire(sampler, m_ScreenSampler))
	{
		UnInit();
		return false;
	}

	if (!device->CreateComputePipeline(m_InjectPipeline) || !device->CreateComputePipeline(m_ResolvePipeline) ||
		!device->CreateComputePipeline(m_FillPipeline))
	{
		UnInit();
		return false;
	}

	auto screen = GetScreenInput();
	auto material = KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2)->GetFrameBuffer();
	BindInjectImages({
		KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(),
		material,
		KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(),
		screen.image ? screen.image : material
	});
	m_InjectPipeline->BindUniformBuffer(SHADER_BINDING_CAMERA, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
	m_InjectPipeline->BindUniformBuffer(SHADER_BINDING_GLOBAL, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL));
	m_InjectPipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);
	m_InjectPipeline->BindStorageBuffer(SHADER_BINDING_TEXTURE4, m_Accumulation, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, false);

	m_ResolvePipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);
	m_ResolvePipeline->BindStorageBuffer(SHADER_BINDING_TEXTURE0, m_Accumulation, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, false);
	m_ResolvePipeline->BindStorageImages(SHADER_BINDING_TEXTURE1, historyImages, VOLUME_FORMAT, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);

	m_FillPipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);
	m_FillPipeline->BindStorageImages(SHADER_BINDING_TEXTURE0, historyImages, VOLUME_FORMAT, COMPUTE_RESOURCE_IN, 0, false);
	m_FillPipeline->BindStorageImages(SHADER_BINDING_TEXTURE1, renderImages, VOLUME_FORMAT, COMPUTE_RESOURCE_OUT, 0, false);

	KShaderCompileEnvironment env;
	env.enableSourceDebug = false;
	if (!m_InjectPipeline->Init("reflection/world_gi_inject.comp", env, false) ||
		!m_ResolvePipeline->Init("reflection/world_gi_resolve.comp", env, false) ||
		!m_FillPipeline->Init("reflection/world_gi_fill.comp", env, false))
	{
		UnInit();
		return false;
	}
	m_InjectPipeline->SetDebugName("WorldGI_Inject");
	m_ResolvePipeline->SetDebugName("WorldGI_Resolve");
	m_FillPipeline->SetDebugName("WorldGI_Fill");
	m_SceneObserver = [this](EntitySceneOp op, IKEntity*)
	{
		if (op == ESO_ADD || op == ESO_REMOVE || op == ESO_TRANSFORM) m_HistoryValid = false;
	};
	KRenderGlobal::Scene.RegisterEntityObserver(&m_SceneObserver);
	return true;
}

void KWorldDiffuseGICache::UnInit()
{
	if (m_SceneObserver)
	{
		KRenderGlobal::Scene.UnRegisterEntityObserver(&m_SceneObserver);
		m_SceneObserver = {};
	}
	SAFE_UNINIT(m_InjectPipeline);
	SAFE_UNINIT(m_ResolvePipeline);
	SAFE_UNINIT(m_FillPipeline);
	SAFE_UNINIT(m_Accumulation);
	for (uint32_t face = 0; face < FACE_COUNT; ++face)
	{
		SAFE_UNINIT(m_HistoryVolumes[face]);
		SAFE_UNINIT(m_RenderVolumes[face]);
	}
	m_ScreenSampler.Release();
	m_VolumeSampler.Release();
	m_BoundInjectImages = {};
	m_ProviderVolume = {};
	m_Scene = nullptr;
	m_Camera = nullptr;
	m_HistoryValid = false;
}

bool KWorldDiffuseGICache::AcquireVolumeSampler()
{
	if (m_VolumeSampler) return true;
	KSamplerDescription sampler;
	sampler.minFilter = sampler.magFilter = FM_LINEAR;
	sampler.addressU = sampler.addressV = sampler.addressW = AM_REPEAT;
	return KRenderGlobal::SamplerManager.Acquire(sampler, m_VolumeSampler);
}

void KWorldDiffuseGICache::BindInjectImages(const std::array<IKFrameBufferPtr, 4>& images)
{
	for (uint32_t index = 0; index < images.size(); ++index)
	{
		if (images[index] != m_BoundInjectImages[index])
		{
			m_InjectPipeline->BindSampler(SHADER_BINDING_TEXTURE0 + index, images[index],
				index == 3 ? GetScreenSampler() : KRenderGlobal::GBuffer.GetSampler(), true);
		}
	}
	m_BoundInjectImages = images;
}

bool KWorldDiffuseGICache::SetProviderVolume(const Volume& volume)
{
	bool anyImage = false;
	for (const auto& img : volume.images)
	{
		if (img)
		{
			anyImage = true;
			break;
		}
	}
	if (anyImage)
	{
		if (!volume.IsValid() || !std::isfinite(volume.cellSize) || volume.cellSize <= 0.0f ||
			!std::isfinite(volume.origin.x) || !std::isfinite(volume.origin.y) || !std::isfinite(volume.origin.z) ||
			volume.images[0]->GetWidth() == 0 || volume.images[0]->GetHeight() == 0 || volume.images[0]->GetDepth() <= 1)
		{
			return false;
		}
		const uint32_t w = volume.images[0]->GetWidth();
		const uint32_t h = volume.images[0]->GetHeight();
		const uint32_t d = volume.images[0]->GetDepth();
		for (uint32_t face = 1; face < FACE_COUNT; ++face)
		{
			if (volume.images[face]->GetWidth() != w ||
				volume.images[face]->GetHeight() != h ||
				volume.images[face]->GetDepth() != d)
			{
				return false;
			}
		}
	}
	if (anyImage && !AcquireVolumeSampler()) return false;
	if (volume.images != m_ProviderVolume.images)
	{
		m_HistoryValid = false;
	}
	m_ProviderVolume = anyImage ? volume : Volume{};
	return true;
}

KWorldDiffuseGICache::Volume KWorldDiffuseGICache::GetVolume() const
{
	if (m_ProviderVolume.IsValid())
	{
		return m_ProviderVolume;
	}
	Volume volume;
	for (uint32_t face = 0; face < FACE_COUNT; ++face)
	{
		volume.images[face] = m_RenderVolumes[face] ? m_RenderVolumes[face]->GetFrameBuffer() : nullptr;
	}
	volume.origin = glm::vec3(m_OriginCell) * CELL_SIZE;
	volume.cellSize = CELL_SIZE;
	return volume;
}

void KWorldDiffuseGICache::Update(KRHICommandList& commandList, const IKRenderScene* scene, const KCamera& camera, bool enabled, uint64_t materialRevision)
{
	auto screen = GetScreenInput();
	if (!enabled || !m_InjectPipeline || !screen.image || m_ProviderVolume.IsValid())
	{
		m_HistoryValid = false;
		return;
	}

	const auto position = camera.GetPosition();
	const auto delta = position - m_CameraPosition;
	const std::array<IKFrameBufferPtr, 4> images = {
		KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(),
		KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2)->GetFrameBuffer(),
		KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(),
		screen.image
	};
	const uint64_t lightRevision = KRenderGlobal::LightManager.GetLightRevision();
	const bool reset = !m_HistoryValid || m_Scene != scene || m_Camera != &camera || m_Reinhard != screen.reinhard ||
		m_MaterialRevision != materialRevision || m_LightRevision != lightRevision || images[3] != m_BoundInjectImages[3] ||
		glm::dot(delta, delta) > (4 * CELL_SIZE) * (4 * CELL_SIZE);
	m_LightRevision = lightRevision;
	const auto origin = glm::ivec3(glm::floor(position / CELL_SIZE)) - glm::ivec3(GRID_X / 2, GRID_Y / 2, GRID_Z / 2);

	if (images != m_BoundInjectImages)
	{
		commandList.Flush(RHICommandFlush::FlushRHIThread);
		BindInjectImages(images);
	}

	const uint32_t width = DivideRoundUp(images[0]->GetWidth(), WORLD_GI_INJECT_STRIDE);
	const uint32_t height = DivideRoundUp(images[0]->GetHeight(), WORLD_GI_INJECT_STRIDE);
	const uint64_t maximumSamples = uint64_t(width) * height;
	if (maximumSamples == 0) return;
	// Even a single cell receiving the whole frame cannot overflow a channel.
	const uint32_t fixedScale = uint32_t(std::min(uint64_t(512), std::numeric_limits<uint32_t>::max() / (maximumSamples * 16)));
	if (fixedScale == 0) return;
	const WorldGIUpdateGPU params{
		glm::ivec4(origin, int(KRenderGlobal::CurrentFrameNum % (WORLD_GI_INJECT_STRIDE * WORLD_GI_INJECT_STRIDE))),
		glm::ivec4(m_OriginCell, reset ? 1 : 0),
		glm::uvec4(fixedScale, screen.reinhard ? 1u : 0u, 0, 0)
	};
	KDynamicConstantBufferUsage usage;
	usage.binding = SHADER_BINDING_OBJECT;
	usage.range = sizeof(params);
	if (!KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage)) return;

	commandList.BeginDebugMarker("WorldGI", glm::vec4(0.4f, 0.8f, 0.4f, 1.0f));
	commandList.Execute(m_InjectPipeline, DivideRoundUp(width, WORLD_GI_INJECT_GROUP_SIZE), DivideRoundUp(height, WORLD_GI_INJECT_GROUP_SIZE), 1, &usage);
	commandList.Execute(m_ResolvePipeline, GRID_X / WORLD_GI_VOLUME_GROUP_X, GRID_Y / WORLD_GI_VOLUME_GROUP_Y,
		GRID_Z / WORLD_GI_VOLUME_GROUP_Z, &usage);
	commandList.Execute(m_FillPipeline, GRID_X / WORLD_GI_VOLUME_GROUP_X, GRID_Y / WORLD_GI_VOLUME_GROUP_Y,
		GRID_Z / WORLD_GI_VOLUME_GROUP_Z, &usage);
	commandList.EndDebugMarker();

	m_OriginCell = origin;
	m_CameraPosition = position;
	m_Camera = &camera;
	m_Scene = scene;
	m_Reinhard = screen.reinhard;
	m_MaterialRevision = materialRevision;
	m_HistoryValid = true;
}
