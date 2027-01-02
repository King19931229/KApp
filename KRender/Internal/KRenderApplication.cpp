#include "Publish/KRenderApplication.h"
#include "Interface/IKRenderCore.h"
#include "Interface/IKRenderWindow.h"
#include "Interface/IKSwapChain.h"
#include "Interface/IKFrameBuffer.h"
#include "Interface/IKRenderTarget.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/KRenderThread.h"
#include "KBase/Interface/IKCodec.h"
#include "KBase/Interface/IKLog.h"
#include "KBase/Publish/KFileTool.h"
#include <atomic>
#include <chrono>
#ifdef _WIN32
#include <Windows.h>
#else
#include <unistd.h>
#endif

namespace KRenderApplication
{
	bool BakeStaticMeshLOD(const std::string& path, std::string& error)
	{
		return KMesh::BakeLOD(path, error);
	}

	bool BakeStaticMeshSDF(const std::string& path, std::string& error)
	{
		return KMesh::BakeSDF(path, error);
	}

	void SetStaticMeshOptions(int lodOverride, bool gpuScene)
	{
		KRenderGlobal::StaticMeshLODOverride = lodOverride;
		KRenderGlobal::EnableGPUScene = gpuScene;
	}

	void ConfigureSceneRendering(bool autoGPUDrivenRaster, bool useGBufferFlood)
	{
		KRenderGlobal::AutoGPUDrivenRaster = autoGPUDrivenRaster;
		KRenderGlobal::GlobalSDFClipmap.SetBuildMode(useGBufferFlood ?
			KGlobalSDFBuildMode::Hybrid : KGlobalSDFBuildMode::MeshSDF);
	}

	void SetGlobalSDFBuildMode(uint32_t mode)
	{
		if (mode <= static_cast<uint32_t>(KGlobalSDFBuildMode::Hybrid))
		{
			KRenderGlobal::GlobalSDFClipmap.SetBuildMode(static_cast<KGlobalSDFBuildMode>(mode));
		}
	}

	namespace
	{
		struct SavedAtmosphereState
		{
			bool overridden = false;
			ESkyMode skyMode = SKY_MODE_SKYBOX;
			bool useTimeOfDay = true;
			bool autoTimeOfDay = false;
			float latitudeDeg = 35.0f;
			float sunAzimuthDeg = 135.0f;
			float timeOfDayHours = 10.5f;
			bool drivePrimarySun = true;
			bool driveSunColor = true;
			bool realtimeIBLUpdate = true;
			float directSunIntensity = 3.0f;
			float skyLuminanceScale = 8.0f;
			bool cloudEnable = true;
		};
		SavedAtmosphereState s_SavedAtmosphere;
	}

	void SetSceneLightingPreset(bool disableDefaultSunAndSkyIBL)
	{
		struct SavedState
		{
			bool overridden = false;
			float defaultSunIntensity = 1.0f;
			glm::vec3 defaultSunColor = glm::vec3(1.0f);
			bool enableLocalShadows = true;
			bool enableClusteredCulling = true;
			bool bounceDiffuseIBL = true;
			float skyIntensity = 0.0f;
			bool atmoDrivePrimarySun = true;
			float atmoDirectSunIntensity = 3.0f;
			float atmoSkyLuminanceScale = 8.0f;
			bool cloudEnable = true;
		};
		static SavedState s_Saved;

		ENQUEUE_RENDER_COMMAND(SetSceneLightingPreset)([disableDefaultSunAndSkyIBL]()
		{
			if (disableDefaultSunAndSkyIBL)
			{
				if (!s_Saved.overridden)
				{
					s_Saved.overridden = true;
					s_Saved.defaultSunIntensity = KRenderGlobal::LightManager.GetDefaultSunIntensity();
					s_Saved.defaultSunColor = KRenderGlobal::LightManager.GetDefaultSunColor();
					s_Saved.enableLocalShadows = KRenderGlobal::LightManager.GetEnableLocalShadows();
					s_Saved.enableClusteredCulling = KRenderGlobal::LightManager.GetEnableClusteredCulling();
					s_Saved.bounceDiffuseIBL = KRenderGlobal::SDFGI.GetBounceDiffuseIBL();
					s_Saved.skyIntensity = KRenderGlobal::SDFGI.GetSkyIntensity();
					s_Saved.atmoDrivePrimarySun = KRenderGlobal::SkyAtmosphere.GetDrivePrimarySun();
					s_Saved.atmoDirectSunIntensity = KRenderGlobal::SkyAtmosphere.GetDirectSunIntensity();
					s_Saved.atmoSkyLuminanceScale = KRenderGlobal::SkyAtmosphere.GetSkyLuminanceScale();
					s_Saved.cloudEnable = KRenderGlobal::VolumetricCloud.GetEnable();
				}
				KRenderGlobal::SkyAtmosphere.SetDrivePrimarySun(false);
				KRenderGlobal::SkyAtmosphere.SetDirectSunIntensity(0.0f);
				KRenderGlobal::SkyAtmosphere.SetSkyLuminanceScale(0.0f);
				KRenderGlobal::VolumetricCloud.SetEnable(false);
				KRenderGlobal::LightManager.SetDefaultSunIntensity(0.0f);
				KRenderGlobal::LightManager.SetEnableLocalShadows(true);
				KRenderGlobal::LightManager.SetEnableClusteredCulling(true);
				KRenderGlobal::SDFGI.GetSkyIntensity() = 0.0f;
				KRenderGlobal::SDFGI.SetBounceDiffuseIBL(false);
			}
			else
			{
				if (s_Saved.overridden)
				{
					KRenderGlobal::SkyAtmosphere.SetDrivePrimarySun(s_Saved.atmoDrivePrimarySun);
					KRenderGlobal::SkyAtmosphere.SetDirectSunIntensity(s_Saved.atmoDirectSunIntensity);
					KRenderGlobal::SkyAtmosphere.SetSkyLuminanceScale(s_Saved.atmoSkyLuminanceScale);
					KRenderGlobal::VolumetricCloud.SetEnable(s_Saved.cloudEnable);
					KRenderGlobal::LightManager.SetDefaultSunColor(s_Saved.defaultSunColor);
					KRenderGlobal::LightManager.SetDefaultSunIntensity(s_Saved.defaultSunIntensity);
					KRenderGlobal::LightManager.SetEnableLocalShadows(s_Saved.enableLocalShadows);
					KRenderGlobal::LightManager.SetEnableClusteredCulling(s_Saved.enableClusteredCulling);
					KRenderGlobal::SDFGI.SetBounceDiffuseIBL(s_Saved.bounceDiffuseIBL);
					KRenderGlobal::SDFGI.GetSkyIntensity() = s_Saved.skyIntensity;
					s_Saved.overridden = false;
				}
				if (s_SavedAtmosphere.overridden)
				{
					auto& atmo = KRenderGlobal::SkyAtmosphere;
					atmo.SetUseTimeOfDay(s_SavedAtmosphere.useTimeOfDay);
					atmo.SetAutoTimeOfDay(s_SavedAtmosphere.autoTimeOfDay);
					atmo.SetLatitudeDeg(s_SavedAtmosphere.latitudeDeg);
					atmo.SetSunAzimuthDeg(s_SavedAtmosphere.sunAzimuthDeg);
					atmo.SetTimeOfDayHours(s_SavedAtmosphere.timeOfDayHours);
					atmo.SetDrivePrimarySun(s_SavedAtmosphere.drivePrimarySun);
					atmo.SetDriveSunColor(s_SavedAtmosphere.driveSunColor);
					atmo.SetRealtimeIBLUpdate(s_SavedAtmosphere.realtimeIBLUpdate);
					atmo.SetDirectSunIntensity(s_SavedAtmosphere.directSunIntensity);
					atmo.SetSkyLuminanceScale(s_SavedAtmosphere.skyLuminanceScale);
					KRenderGlobal::VolumetricCloud.SetEnable(s_SavedAtmosphere.cloudEnable);
					KRenderGlobal::SkyBox.SetSkyMode(s_SavedAtmosphere.skyMode);
					s_SavedAtmosphere.overridden = false;
				}
			}
		});
		FLUSH_RENDER_COMMAND();
	}

	void RefreshSceneGIAndLights()
	{
		ENQUEUE_RENDER_COMMAND(RefreshSceneGIAndLights)([]()
		{
			KRenderGlobal::GlobalSDFClipmap.AdaptBaseVoxelSizeToScene();
			KRenderGlobal::GlobalSDFClipmap.RequestFullRebuild();
			KRenderGlobal::SDFGI.RequestFullRadianceClear();
			KRenderGlobal::SDFGI.InvalidateTemporalHistory();
			if (KRenderGlobal::ClipmapVoxilzer.IsInit())
			{
				KRenderGlobal::ClipmapVoxilzer.MarkDirty();
			}
			if (KRenderGlobal::Voxilzer.IsInit())
			{
				KRenderGlobal::Voxilzer.MarkDirty();
			}
			KRenderGlobal::LightManager.InvalidateLocalShadows();
			KRenderGlobal::LightManager.MarkDirty(true);
		});
		FLUSH_RENDER_COMMAND();
	}

	void SetAtmosphereTimeOfDay(float timeOfDayHours, float azimuthDeg, bool enableSDFGI)
	{
		ENQUEUE_RENDER_COMMAND(SetAtmosphereTimeOfDay)([timeOfDayHours, azimuthDeg, enableSDFGI]()
		{
			auto& atmo = KRenderGlobal::SkyAtmosphere;
			if (!s_SavedAtmosphere.overridden)
			{
				s_SavedAtmosphere.overridden = true;
				s_SavedAtmosphere.skyMode = KRenderGlobal::SkyBox.GetSkyMode();
				s_SavedAtmosphere.useTimeOfDay = atmo.GetUseTimeOfDay();
				s_SavedAtmosphere.autoTimeOfDay = atmo.GetAutoTimeOfDay();
				s_SavedAtmosphere.latitudeDeg = atmo.GetLatitudeDeg();
				s_SavedAtmosphere.sunAzimuthDeg = atmo.GetSunAzimuthDeg();
				s_SavedAtmosphere.timeOfDayHours = atmo.GetTimeOfDayHours();
				s_SavedAtmosphere.drivePrimarySun = atmo.GetDrivePrimarySun();
				s_SavedAtmosphere.driveSunColor = atmo.GetDriveSunColor();
				s_SavedAtmosphere.realtimeIBLUpdate = atmo.GetRealtimeIBLUpdate();
				s_SavedAtmosphere.directSunIntensity = atmo.GetDirectSunIntensity();
				s_SavedAtmosphere.skyLuminanceScale = atmo.GetSkyLuminanceScale();
				s_SavedAtmosphere.cloudEnable = KRenderGlobal::VolumetricCloud.GetEnable();
			}
			// Keep deterministic clear-sky baseline for GI/Reflection regression suites
			KRenderGlobal::VolumetricCloud.SetEnable(false);
			KRenderGlobal::SkyBox.SetSkyMode(SKY_MODE_ATMOSPHERE);
			atmo.SetUseTimeOfDay(true);
			atmo.SetAutoTimeOfDay(false);
			atmo.SetLatitudeDeg(35.0f);
			atmo.SetSunAzimuthDeg(azimuthDeg);
			atmo.SetTimeOfDayHours(timeOfDayHours);
			atmo.SetDrivePrimarySun(true);
			atmo.SetDriveSunColor(true);
			atmo.SetRealtimeIBLUpdate(true);
			atmo.SetDirectSunIntensity(12.0f);
			atmo.SetSkyLuminanceScale(10.0f);
			if (enableSDFGI)
			{
				KRenderGlobal::GIMethod = KRenderGlobal::SDF_GI;
				KRenderGlobal::GlobalSDFClipmap.GetEnable() = true;
				KRenderGlobal::SDFGI.GetEnable() = true;
			}
		});
		FLUSH_RENDER_COMMAND();
	}

	void SetVolumetricCloudPreset(bool enable, int preset, int quality, bool enableVolumetricFog)
	{
		ENQUEUE_RENDER_COMMAND(SetVolumetricCloudPreset)([enable, preset, quality, enableVolumetricFog]()
		{
			auto& cloud = KRenderGlobal::VolumetricCloud;
			if (quality >= 0 && quality < CLOUD_QUALITY_COUNT)
			{
				cloud.SetQuality(static_cast<EVolumetricCloudQuality>(quality));
			}
			if (preset >= 0 && preset < CLOUD_PRESET_COUNT)
			{
				cloud.ApplyPreset(static_cast<EVolumetricCloudPreset>(preset));
			}
			cloud.SetEnable(enable);
			if (enableVolumetricFog)
			{
				KRenderGlobal::VolumetricFog.GetEnable() = true;
				KRenderGlobal::VolumetricFog.GetDensity() = 0.035f;
				KRenderGlobal::VolumetricFog.GetAnisotropy() = 0.72f;
			}
		});
		FLUSH_RENDER_COMMAND();
	}

	void SetVolumetricCloudMotion(bool animate, float fixedDtSec, float timeScale, float windSpeedMps)
	{
		ENQUEUE_RENDER_COMMAND(SetVolumetricCloudMotion)([animate, fixedDtSec, timeScale, windSpeedMps]()
		{
			auto& cloud = KRenderGlobal::VolumetricCloud;
			cloud.SetAnimateWind(animate);
			if (std::isfinite(fixedDtSec) && fixedDtSec >= 0.0f)
			{
				cloud.SetFixedDeltaTimeSec(fixedDtSec);
			}
			if (std::isfinite(timeScale) && timeScale >= 0.0f)
			{
				cloud.SetMotionTimeScale(timeScale);
			}
			if (std::isfinite(windSpeedMps) && windSpeedMps >= 0.0f)
			{
				cloud.SetWindSpeedMps(windSpeedMps);
			}
		});
		FLUSH_RENDER_COMMAND();
	}

	void SetDepthOfFieldOptions(bool enable, bool autoFocus, float fStop, float focalLength, float focusU, float focusV, int debugView)
	{
		ENQUEUE_RENDER_COMMAND(SetDepthOfFieldOptions)([enable, autoFocus, fStop, focalLength, focusU, focusV, debugView]()
		{
			auto& dof = KRenderGlobal::DepthOfField;
			dof.GetEnable() = enable;
			dof.SetFocusMode(autoFocus ? KDOFFocusMode::AutoFocusGPU : KDOFFocusMode::Manual);
			if (std::isfinite(fStop) && fStop > 0.0f)
			{
				dof.GetFStop() = glm::clamp(fStop, 0.5f, 128.0f);
			}
			if (std::isfinite(focalLength) && focalLength > 0.0f)
			{
				dof.GetFocalLength() = glm::clamp(focalLength, 1.0f, 500.0f);
			}
			auto& af = dof.GetAutoFocusSettings();
			if (std::isfinite(focusU) && std::isfinite(focusV) && focusU >= 0.0f && focusV >= 0.0f)
			{
				af.focusUV = glm::vec2(glm::clamp(focusU, 0.0f, 1.0f), glm::clamp(focusV, 0.0f, 1.0f));
			}
			if (debugView >= 0 && debugView < KDepthOfField::DV_COUNT)
			{
				dof.GetDebugView() = debugView;
			}
		});
		FLUSH_RENDER_COMMAND();
	}

	bool PreparePaths(std::string& scene, std::string& output, std::string& error)
	{
		error.clear();
		for (std::string* path : { &scene, &output })
		{
			if (path->empty()) continue;
#ifdef _WIN32
			DWORD length = GetFullPathNameA(path->c_str(), 0, nullptr, nullptr);
			std::string absolute(length, '\0');
			DWORD written = length ? GetFullPathNameA(path->c_str(), length, &absolute[0], nullptr) : 0;
			if (!written || written >= length)
			{
				error = "Cannot resolve path: " + *path;
				return false;
			}
			absolute.resize(written);
			*path = std::move(absolute);
#else
			if ((*path)[0] != '/')
			{
				char directory[4096];
				if (!getcwd(directory, sizeof(directory)))
				{
					error = "Cannot resolve the working directory";
					return false;
				}
				*path = std::string(directory) + "/" + *path;
			}
#endif
		}
		std::string directory;
#ifdef _WIN32
		if (!KFileTool::ExecFolder(directory) || !SetCurrentDirectoryA(directory.c_str()))
#else
		char executable[4096];
		ssize_t length = readlink("/proc/self/exe", executable, sizeof(executable) - 1);
		if (length > 0) { executable[length] = '\0'; KFileTool::ParentFolder(executable, directory); }
		if (directory.empty() || chdir(directory.c_str()) != 0)
#endif
		{
			error = "Cannot select the executable's resource directory";
			return false;
		}
		if (!KFileTool::IsFile("../../../KConfig.ini"))
		{
			error = "Resource configuration not found: " + directory + "/../../../KConfig.ini";
			return false;
		}
		return true;
	}

	bool RunHeadless(IKRenderCore& core, uint32_t frames, const char* output, const std::function<void()>& beforeTick)
	{
		return RunHeadlessSequence(core, frames, output, nullptr, 0,
			beforeTick ? std::function<void(uint32_t)>([&](uint32_t) { beforeTick(); }) : std::function<void(uint32_t)>());
	}

	bool RunHeadlessSequence(IKRenderCore& core, uint32_t frames, const char* output,
		const char* seqDir, uint32_t seqCount, const std::function<void(uint32_t)>& beforeTick)
	{
		IKRenderWindow* window = core.GetMainWindow();
		if (!core.IsInit() || !frames || !window || window->GetType() != RENDER_WINDOW_HEADLESS) return false;
		IKSwapChain* swapChain = window->GetSwapChain();
		if (!swapChain) return false;
		std::atomic<uint32_t> completed { 0 }, lastImage { 0 };
		constexpr uint32_t warmup = 60;
		std::chrono::steady_clock::time_point start, finish;
		KDevicePresentCallback presented = [&](uint32_t image, uint64_t)
		{
			lastImage = image;
			const uint32_t frame = ++completed;
			if (frame == warmup) start = std::chrono::steady_clock::now();
			if (frame == frames) finish = std::chrono::steady_clock::now();
		};
		bool registered = false;
		ENQUEUE_RENDER_COMMAND(RegisterHeadlessPresent)([&]() { registered = swapChain->RegisterPostPresentCallback(&presented); });
		FLUSH_RENDER_COMMAND();
		if (!registered) return false;

		auto captureCurrentFrame = [&](const char* path) -> bool
		{
			KCodecResult image;
			bool captured = false;
			ENQUEUE_RENDER_COMMAND(ReadHeadlessImage)([&]()
			{
				IKFrameBufferPtr source = swapChain->GetColorFrameBuffer(lastImage.load());
				IKRenderTargetPtr readback;
				core.GetRenderDevice()->CreateRenderTarget(readback);
				image.eFormat = PF_R8G8B8A8_UNORM;
				image.uWidth = source->GetWidth();
				image.uHeight = source->GetHeight();
				if (readback->InitFromReadback((uint32_t)image.uWidth, (uint32_t)image.uHeight, 1, 1, image.eFormat) &&
					source->CopyToReadback(readback->GetFrameBuffer().get()))
				{
					image.pData = KImageDataPtr(KNEW KImageData(image.uWidth * image.uHeight * 4));
					KSubImageInfo subImage;
					subImage.uWidth = image.uWidth;
					subImage.uHeight = image.uHeight;
					subImage.uSize = image.pData->GetSize();
					image.pData->GetSubImageInfo().push_back(subImage);
					captured = readback->GetFrameBuffer()->Readback(image.pData->GetData(), image.pData->GetSize());
				}
				readback->UnInit();
			});
			FLUSH_RENDER_COMMAND();
			IKCodecPtr codec = KCodec::GetCodec(path);
			if (!captured || !codec || !codec->Save(image, path))
			{
				KG_LOGE(LM_RENDER, "Cannot save headless output: %s", path);
				return false;
			}
			return true;
		};

		const bool dumpSeq = (seqDir && *seqDir && seqCount > 0);
		if (dumpSeq)
		{
			KFileTool::CreateFolder(seqDir);
		}
		const uint32_t seqStartFrame = (dumpSeq && frames > seqCount) ? (frames - seqCount) : 0;

		bool success = true;
		uint32_t tickIndex = 0;
		uint32_t lastCapturedFrame = 0;
		while (completed < frames)
		{
			FLUSH_RENDER_COMMAND();
			GetTaskGraphManager()->ProcessTaskUntilIdle(NamedThread::GAME_THREAD);
			if (beforeTick) beforeTick(tickIndex);
			if (!core.Tick()) { success = false; break; }
			++tickIndex;
			// Publish this frame's Present callback without waiting for GPU completion.
			ENQUEUE_RENDER_COMMAND(FlushHeadlessFrame)([]()
			{
				KRenderGlobal::Renderer.GetRHICommandList().Flush(RHICommandFlush::FlushRHIThread);
			});
			FLUSH_RENDER_COMMAND();
			if (dumpSeq && tickIndex > seqStartFrame)
			{
				// Drain GPU synchronously during the sequence capture window so no frame is skipped.
				core.Wait();
				const uint32_t curCompleted = completed.load();
				if (curCompleted > seqStartFrame && curCompleted <= frames && curCompleted != lastCapturedFrame)
				{
					lastCapturedFrame = curCompleted;
					const uint32_t idx = curCompleted - seqStartFrame - 1u;
					char suffix[32];
					std::snprintf(suffix, sizeof(suffix), "/frame_%03u.png", idx);
					const std::string seqPath = std::string(seqDir) + suffix;
					if (!captureCurrentFrame(seqPath.c_str())) { success = false; break; }
				}
			}
			if (core.TickShouldEnd()) { success = false; break; }
		}
		GetTaskGraphManager()->ProcessTaskUntilIdle(NamedThread::GAME_THREAD);
		core.Wait();
		ENQUEUE_RENDER_COMMAND(UnregisterHeadlessPresent)([&]() { swapChain->UnRegisterPostPresentCallback(&presented); });
		FLUSH_RENDER_COMMAND();
		if (!success)
		{
			KG_LOGE(LM_RENDER, "Headless rendering ended after %u of %u frames", completed.load(), frames);
			return false;
		}
		if (output && *output)
		{
			if (!captureCurrentFrame(output)) return false;
		}
		if (frames > warmup && finish > start)
		{
			const double ms = std::chrono::duration<double, std::milli>(finish - start).count() / (frames - warmup);
			KG_LOG(LM_RENDER, "Headless throughput after %u warmup frames: %.3f ms/frame (%.2f FPS)", warmup, ms, 1000.0 / ms);
		}
		KG_LOG(LM_RENDER, "Headless completed %u frames", completed.load());
		return true;
	}
}
