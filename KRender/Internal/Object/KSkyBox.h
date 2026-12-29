#pragma once

#include "Interface/IKRenderDevice.h"
#include "Interface/IKTexture.h"
#include "Internal/KVertexDefinition.h"
#include "Internal/Render/KRHICommandList.h"
#include "Publish/KCamera.h"
#include <array>
#include <string>
#include <vector>

enum ESkyMode : int
{
	SKY_MODE_SKYBOX = 0,
	SKY_MODE_ATMOSPHERE = 1,
	SKY_MODE_COUNT
};

enum ESkyBoxSourceType : int
{
	SKY_SOURCE_CUBEMAP = 0,
	SKY_SOURCE_EQUIRECT = 1,
	SKY_SOURCE_SIX_FACE = 2,
	SKY_SOURCE_COUNT
};

class KSkyBox
{
public:
	static constexpr const char* kSixFaceLabels[6] = { "+X (Right)", "-X (Left)", "+Y (Top)", "-Y (Bottom)", "+Z (Front)", "-Z (Back)" };

protected:
	struct RetiredTextureEntry
	{
		uint64_t retireFrame = 0;
		IKTexturePtr texture;
		IKSamplerPtr sampler;
	};

	static const KVertexDefinition::POS_3F_NORM_3F_UV_2F ms_Positions[8];
	static const uint16_t ms_Indices[36];
	static const VertexFormat ms_VertexFormats[1];

	IKPipelinePtr m_CubemapPipeline;
	IKPipelinePtr m_EquirectPipeline;
	IKPipelinePtr m_SixFacePipeline;

	IKVertexBufferPtr m_VertexBuffer;
	IKIndexBufferPtr m_IndexBuffer;

	KShaderRef m_VertexShader;
	KShaderRef m_CubemapFS;
	KShaderRef m_EquirectFS;
	KShaderRef m_SixFaceFS;

	// Fallback dummy textures for unbound slots
	IKTexturePtr m_DummyCubeTex;
	IKTexturePtr m_Dummy2DTex;
	IKSamplerPtr m_DummySampler;

	// Active loaded source textures
	IKTexturePtr m_SourceCubeTex;
	IKSamplerPtr m_SourceCubeSampler;

	IKTexturePtr m_SourceEquirectTex;
	IKSamplerPtr m_SourceEquirectSampler;

	std::array<IKTexturePtr, 6> m_SourceSixFaces;
	IKSamplerPtr m_SourceSixFaceSampler;

	std::vector<RetiredTextureEntry> m_RetiredResources;

	KVertexData m_VertexData;
	KIndexData m_IndexData;

	// Mode & source state
	ESkyMode m_SkyMode = SKY_MODE_SKYBOX;
	ESkyBoxSourceType m_SourceType = SKY_SOURCE_CUBEMAP;

	std::string m_CubemapPath;
	std::string m_EquirectPath;
	std::array<std::string, 6> m_SixFacePaths;
	std::string m_LastStatus;

	// Visual parameters
	float m_YawDegrees = 0.0f;
	float m_Intensity = 1.0f;
	bool m_AutoSRGB = true;
	bool m_ForceSRGBToLinear = false;
	bool m_ActiveSourceIsLDR = false;

	// Per-source HDR auto-exposure calibration (brings over-bright uncalibrated HDR skyboxes into scene-referred range)
	float m_CubeAutoExposure = 1.0f;
	float m_EquirectAutoExposure = 1.0f;
	float m_SixFaceAutoExposure = 1.0f;
	std::array<float, 6> m_SixFaceHDRLum = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	std::array<bool, 6> m_SixFaceIsHDR = { false, false, false, false, false, false };

	// Runtime dirty flags
	bool m_Initialized = false;
	bool m_IBLDirty = true;
	bool m_HardEnvironmentSwitch = false;
	bool m_CubemapBindingDirty = true;
	bool m_EquirectBindingDirty = true;
	bool m_SixFaceBindingDirty = true;

	// Discovered texture asset lists for ImGui combo boxes
	std::vector<std::string> m_AvailableCubemaps;
	std::vector<std::string> m_AvailableEquirects;

	void InitRenderData();
	bool PreparePipelines();
	bool LoadCubemapInternal(const std::string& path);
	bool LoadEquirectInternal(const std::string& path);
	bool LoadSixFaceInternal(uint32_t faceIndex, const std::string& path);
	void ClearSixFaceSlot(uint32_t faceIndex);
	void RefreshActiveSourceLDRFlag();
	void RecomputeSixFaceAutoExposure();
	void FlushDirtyPipelineBindings(KRHICommandList& commandList);
	void RetireResource(IKTexturePtr& tex, IKSamplerPtr& sampler);
	void CollectRetiredResources(bool forceAll = false);
	bool ResolveSRGBToLinear() const;
	static bool IsLDRUnormFormat(PixelFormat format);
	void NotifyDownstreamEnvironmentSwitch();

public:
	KSkyBox();
	~KSkyBox();

	bool Init(IKRenderDevice* renderDevice, const char* cubeTexPath);
	bool UnInit();
	bool Reload();

	bool IsInitialized() const { return m_Initialized; }

	// Invoked from KRenderer::OnGpuFrameCompleted once GPU fence confirms completedFrame is finished
	void DestroyReadyRetiredResources(uint64_t completedFrame);

	// Per-frame GPU update (runs before GI / SSR / DeferredLighting)
	void Update(KRHICommandList& commandList, const KCamera* camera);

	// Sky background rendering in DRS_STATE_SKY
	bool Render(IKRenderPassPtr renderPass, KRHICommandList& commandList);

	// Mode & source switching (real-time, immediate IBL/GI/reflection refresh)
	ESkyMode GetSkyMode() const { return m_SkyMode; }
	void SetSkyMode(ESkyMode mode);

	ESkyBoxSourceType GetSourceType() const { return m_SourceType; }
	void SetSourceType(ESkyBoxSourceType sourceType);

	bool SetCubemapPath(const std::string& path);
	bool SetEquirectPath(const std::string& path);
	bool SetSixFacePath(uint32_t faceIndex, const std::string& path);
	bool SetSixFacePaths(const std::array<std::string, 6>& paths);
	bool AutoMatchAndLoadSixFaces(const std::string& anyFacePath);

	const std::string& GetCubemapPath() const { return m_CubemapPath; }
	const std::string& GetEquirectPath() const { return m_EquirectPath; }
	const std::array<std::string, 6>& GetSixFacePaths() const { return m_SixFacePaths; }
	const std::string& GetLastStatus() const { return m_LastStatus; }

	// Skybox visual parameters
	float GetYawDegrees() const { return m_YawDegrees; }
	void SetYawDegrees(float deg);
	float GetIntensity() const { return m_Intensity; }
	void SetIntensity(float intensity);
	float GetActiveAutoExposureScale() const;
	float GetEffectiveIntensity() const { return m_Intensity * GetActiveAutoExposureScale(); }
	bool GetAutoSRGB() const { return m_AutoSRGB; }
	void SetAutoSRGB(bool autoSrgb);
	bool GetForceSRGBToLinear() const { return m_ForceSRGBToLinear; }
	void SetForceSRGBToLinear(bool forceSrgb);

	void RequestIBLRefresh(bool hardSwitch = false);

	// Asset scanning
	void ScanAvailableAssets();
	const std::vector<std::string>& GetAvailableCubemaps() const { return m_AvailableCubemaps; }
	const std::vector<std::string>& GetAvailableEquirects() const { return m_AvailableEquirects; }

	// Returns unified live EnvCubeMap (synced with both Skybox sources & SkyAtmosphere) for SSR/RTR miss sampling
	IKTexturePtr GetCubeTexture();
	IKSamplerPtr GetSampler();
};
