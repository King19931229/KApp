#pragma once
#include "Interface/IKRenderScene.h"
#include "Interface/IKSampler.h"
#include "Product/Shaders/reflection/reflection_config.h"
#include <array>

class KRHICommandList;

class KWorldDiffuseGICache
{
public:
	static constexpr uint32_t FACE_COUNT = WORLD_GI_FACE_COUNT;

	struct ScreenInput
	{
		IKFrameBufferPtr image;
		bool reinhard = false;
	};

	struct Volume
	{
		std::array<IKFrameBufferPtr, FACE_COUNT> images;
		glm::vec3 origin = glm::vec3(0.0f);
		float cellSize = 0.0f;

		bool IsValid() const
		{
			for (const auto& image : images)
			{
				if (!image) return false;
			}
			return true;
		}
	};

	static ScreenInput GetScreenInput();
	bool Init();
	void UnInit();
	void Update(KRHICommandList& commandList, const IKRenderScene* scene, const KCamera& camera, bool enabled, uint64_t materialRevision);

	// The provider publishes 6 sampled 3D images (+X,-X,+Y,-Y,+Z,-Z) of (irradiance * confidence, confidence).
	// Their origin is cell-aligned and each image uses absolute world cells modulo its dimensions.
	// Publish on the render thread after making the images available to compute on the graphics queue.
	bool SetProviderVolume(const Volume& volume);
	Volume GetVolume() const;
	bool IsReady() const { return m_ProviderVolume.IsValid() || m_HistoryValid; }
	IKSamplerPtr GetScreenSampler() const { return *m_ScreenSampler; }
	IKSamplerPtr GetVolumeSampler() const { return *m_VolumeSampler; }

private:
	std::array<IKRenderTargetPtr, FACE_COUNT> m_HistoryVolumes;
	std::array<IKRenderTargetPtr, FACE_COUNT> m_RenderVolumes;
	IKStorageBufferPtr m_Accumulation;
	IKComputePipelinePtr m_InjectPipeline;
	IKComputePipelinePtr m_ResolvePipeline;
	IKComputePipelinePtr m_FillPipeline;
	KSamplerRef m_ScreenSampler;
	KSamplerRef m_VolumeSampler;

	std::array<IKFrameBufferPtr, 4> m_BoundInjectImages;
	Volume m_ProviderVolume;
	glm::ivec3 m_OriginCell = glm::ivec3(0);
	glm::vec3 m_CameraPosition = glm::vec3(0.0f);
	glm::vec3 m_CameraForward = glm::vec3(0.0f);
	const IKRenderScene* m_Scene = nullptr;
	const KCamera* m_Camera = nullptr;
	EntityObserverFunc m_SceneObserver;
	uint64_t m_MaterialRevision = 0;
	bool m_Reinhard = false;
	bool m_HistoryValid = false;

	bool AcquireVolumeSampler();
	void BindInjectImages(const std::array<IKFrameBufferPtr, 4>& images);
};
