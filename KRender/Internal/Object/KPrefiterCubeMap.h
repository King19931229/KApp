#pragma once

#include "Interface/IKRenderDevice.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKPipeline.h"
#include "Interface/IKComputePipeline.h"
#include "Interface/IKSampler.h"
#include "Interface/IKTexture.h"
#include "Internal/Render/KRHICommandList.h"
#include <array>
#include <atomic>
#include <vector>

class KPrefilerCubeMap
{
public:
	static constexpr uint32_t ENV_CUBEMAP_SIZE = 256;
	static constexpr uint32_t DIFFUSE_CUBEMAP_SIZE = 32;
	static constexpr uint32_t DEFAULT_SPECULAR_SIZE = 128;
	static constexpr uint32_t COMPUTE_GROUP_SIZE = 8;

protected:
	uint32_t m_SpecularSize = DEFAULT_SPECULAR_SIZE;
	uint32_t m_SpecularMipmaps = 8;
	bool m_Initialized = false;
	std::atomic<uint64_t> m_IBLRevision{ 0 };

	// Unified persistent environment cubemap (always RGBA16F 256x256 full mipchain)
	// Used as IBL filter source AND bound as sky reflection miss texture for SSR/RTR.
	IKTexturePtr m_EnvCubeMap;
	IKSamplerPtr m_EnvCubeSampler;

	// Persistent IBL targets (never reallocated at runtime -> zero downstream pipeline rebuilds)
	IKTexturePtr m_DiffuseIrradianceMap;
	IKSamplerPtr m_DiffuseIrradianceSampler;

	IKTexturePtr m_SpecularIrradianceMap;
	IKSamplerPtr m_SpecularIrradianceSampler;

	IKRenderTargetPtr m_IntegrateBRDFTarget;
	IKRenderPassPtr m_IntegrateBRDFPass;
	IKSamplerPtr m_IntegrateBRDFSampler;

	// Dummy 1x1 textures so source compute pipelines never retain dangling handles to retired caller textures
	IKTexturePtr m_DummyCubeMap;
	IKTexturePtr m_Dummy2DTexture;
	IKSamplerPtr m_DummySampler;

	// Persistent compute pipelines for real-time IBL regeneration
	std::vector<IKComputePipelinePtr> m_EnvDownsamplePipelines; // mip 0->1, 1->2, ...
	IKComputePipelinePtr m_DiffuseComputePipeline;
	std::vector<IKComputePipelinePtr> m_SpecularComputePipelines; // one per specular mip

	// Source-to-EnvCubeMap conversion pipelines
	IKComputePipelinePtr m_CopyCubePipeline;
	IKComputePipelinePtr m_EquirectToCubePipeline;
	IKComputePipelinePtr m_SixFaceToCubePipeline;

	bool ComputeIntegrateBRDF(IKRenderDevice* renderDevice);
	bool InitComputePipelines(IKRenderDevice* renderDevice);
	void UnInitComputePipelines();

	bool DispatchSourceToEnvAndIBL(KRHICommandList& commandList, IKComputePipelinePtr& pipeline, uint32_t uboBinding,
		float yawRad, float intensity, bool srgbToLinear, bool fastMode);

	template <typename TCommandList>
	bool RecordEnvMipmapsAndIBL(TCommandList& commandList, bool fastMode);

public:
	KPrefilerCubeMap();
	~KPrefilerCubeMap();

	bool Init(uint32_t width, uint32_t height, uint32_t mipmaps, const char* cubemapPath);
	bool UnInit();
	bool Reload();

	// Synchronous initial bake on ImmediateCommandList using an already-loaded cubemap (avoids double disk decode at startup)
	bool BakeInitialFromCubemap(IKFrameBufferPtr srcCube, IKSamplerPtr srcSampler,
		float yawRad = 0.0f, float intensity = 1.0f, bool srgbToLinear = false);

	// Real-time GPU compute updates recorded directly onto commandList (zero pipeline rebuilds)
	bool UpdateFromCubemap(KRHICommandList& commandList, IKFrameBufferPtr srcCube, IKSamplerPtr srcSampler,
		float yawRad, float intensity, bool srgbToLinear, bool fastMode = false);
	bool UpdateFromEquirect(KRHICommandList& commandList, IKFrameBufferPtr src2D, IKSamplerPtr srcSampler,
		float yawRad, float intensity, bool srgbToLinear, bool fastMode = false);
	bool UpdateFromSixFaces(KRHICommandList& commandList, const std::array<IKFrameBufferPtr, 6>& faces, IKSamplerPtr srcSampler,
		float yawRad, float intensity, bool srgbToLinear, bool fastMode = false);

	// Expects m_EnvCubeMap mip 0 already written in IMAGE_LAYOUT_GENERAL; downsamples mips, transitions to SHADER_READ_ONLY, and recomputes diffuse + specular IBL.
	bool GenerateEnvMipmapsAndIBL(KRHICommandList& commandList, bool fastMode = false);

	IKTexturePtr GetEnvCubeMap() const { return m_EnvCubeMap; }
	IKSamplerPtr GetEnvCubeSampler() const { return m_EnvCubeSampler; }

	IKTexturePtr GetDiffuseIrradiance() const { return m_DiffuseIrradianceMap; }
	IKTexturePtr GetSpecularIrradiance() const { return m_SpecularIrradianceMap; }
	IKRenderTargetPtr GetIntegrateBRDF() const { return m_IntegrateBRDFTarget; }

	IKSamplerPtr GetDiffuseIrradianceSampler() const { return m_DiffuseIrradianceSampler; }
	IKSamplerPtr GetSpecularIrradianceSampler() const { return m_SpecularIrradianceSampler; }
	IKSamplerPtr GetIntegrateBRDFSampler() const { return m_IntegrateBRDFSampler; }

	uint64_t GetIBLRevision() const { return m_IBLRevision.load(std::memory_order_acquire); }
	bool IsInitialized() const { return m_Initialized; }
};
