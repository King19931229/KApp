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
	// Configure lighting/GI globals for interior showcase presets (or restore defaults when false).
	EXPORT_DLL void SetSceneLightingPreset(bool disableDefaultSunAndSkyIBL);
	// Re-adapt clipmap voxel size and invalidate GI/shadow caches after switching or scaling a scene.
	EXPORT_DLL void RefreshSceneGIAndLights();
	// Configure physical sky atmosphere Time-of-Day and optionally enable SDFGI for outdoor dynamic showcases.
	EXPORT_DLL void SetAtmosphereTimeOfDay(float timeOfDayHours, float azimuthDeg = 185.0f, bool enableSDFGI = true);
	EXPORT_DLL bool RunHeadless(IKRenderCore& core, uint32_t frames, const char* output,
		const std::function<void()>& beforeTick = {});
}
