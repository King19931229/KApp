#pragma once
#include "Interface/IKRenderScene.h"
#include "Interface/IKSampler.h"
#include <array>

class KRHICommandList;

class KWorldDiffuseGICache
{
public:
	struct ScreenInput
	{
		IKFrameBufferPtr image;
		bool reinhard = false;
	};

	struct Volume
	{
		IKFrameBufferPtr image;
		glm::vec3 origin = glm::vec3(0.0f);
		float cellSize = 0.0f;
	};

	static ScreenInput GetScreenInput();
	bool Init();
	void UnInit();
	void Update(KRHICommandList& commandList, const IKRenderScene* scene, const KCamera& camera, bool enabled);

	// The provider publishes a sampled 3D image of (irradiance * confidence, confidence).
	// Its origin is cell-aligned and the image uses absolute world cells modulo its dimensions.
	// Publish on the render thread after making the image available to compute on the graphics queue.
	bool SetProviderVolume(const Volume& volume);
	Volume GetVolume() const;
	bool IsReady() const { return m_ProviderVolume.image || m_HistoryValid; }
	IKSamplerPtr GetScreenSampler() const { return *m_ScreenSampler; }
	IKSamplerPtr GetVolumeSampler() const { return *m_VolumeSampler; }

private:
	IKRenderTargetPtr m_HistoryVolume;
	IKRenderTargetPtr m_RenderVolume;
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
	bool m_Reinhard = false;
	bool m_HistoryValid = false;

	void BindInjectImages(const std::array<IKFrameBufferPtr, 4>& images);
};
