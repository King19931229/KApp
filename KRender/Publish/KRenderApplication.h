#pragma once
#include "KBase/Publish/KConfig.h"
#include <cstdint>
#include <functional>

struct IKRenderCore;

namespace KRenderApplication
{
	// Resolve command-line paths against the caller's directory before locating resources.
	EXPORT_DLL bool PreparePaths(std::string& scene, std::string& output, std::string& error);
	EXPORT_DLL bool BakeStaticMeshLOD(const std::string& path, std::string& error);
	EXPORT_DLL bool BakeStaticMeshSDF(const std::string& path, std::string& error);
	EXPORT_DLL void SetStaticMeshOptions(int lodOverride, bool gpuScene);
	// Set before engine initialization. Automatic raster batching leaves RT opt-in.
	EXPORT_DLL void ConfigureSceneRendering(bool autoGPUDrivenRaster, bool useGBufferFlood);
	// Override GlobalSDF build backend (0 = MeshSDF, 1 = GBufferFlood, 2 = Hybrid).
	EXPORT_DLL void SetGlobalSDFBuildMode(uint32_t mode);
	// Configure lighting/GI globals for interior showcase presets (or restore defaults when false).
	EXPORT_DLL void SetSceneLightingPreset(bool disableDefaultSunAndSkyIBL);
	// Re-adapt clipmap voxel size and invalidate GI/shadow caches after switching or scaling a scene.
	EXPORT_DLL void RefreshSceneGIAndLights();
	// Configure physical sky atmosphere Time-of-Day and optionally enable SDFGI for outdoor dynamic showcases.
	EXPORT_DLL void SetAtmosphereTimeOfDay(float timeOfDayHours, float azimuthDeg = 185.0f, bool enableSDFGI = true);
	// Configure physical volumetric clouds preset and quality tier (preset: EVolumetricCloudPreset, quality: EVolumetricCloudQuality).
	EXPORT_DLL void SetVolumetricCloudPreset(bool enable, int preset = 0, int quality = 1, bool enableVolumetricFog = false);
	// Configure volumetric cloud animation, deterministic fixed dt (0 = wall clock), and motion time scale.
	EXPORT_DLL void SetVolumetricCloudMotion(bool animate, float fixedDtSec = 0.0f, float timeScale = 1.0f, float windSpeedMps = -1.0f);
	// Configure DepthOfField optics, AutoFocus screen UV, and optional debug view for headless/visual validation.
	EXPORT_DLL void SetDepthOfFieldOptions(bool enable, bool autoFocus, float fStop, float focalLength, float focusU, float focusV, int debugView = 0);
	EXPORT_DLL bool RunHeadless(IKRenderCore& core, uint32_t frames, const char* output,
		const std::function<void()>& beforeTick = {});
	EXPORT_DLL bool RunHeadlessSequence(IKRenderCore& core, uint32_t frames, const char* output,
		const char* seqDir, uint32_t seqCount, const std::function<void(uint32_t)>& beforeTick = {});
}
