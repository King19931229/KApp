#include "KRenderImGui.h"
#include "KRenderGlobal.h"
#include "KBase/Interface/IKJson.h"
#include "Internal/Vulkan/KVulkanGlobal.h"
#include "imgui.h"
#include "Product/Shaders/taa/resolve_config.h"
#include <array>
#include <initializer_list>
#include <utility>

namespace
{
	template <std::size_t Count>
	std::array<const char*, Count> MakeComboLabels(std::initializer_list<std::pair<std::size_t, const char*>> labels)
	{
		std::array<const char*, Count> result{};
		for (const auto& label : labels) result[label.first] = label.second;
		return result;
	}

	constexpr const char* kGIMethodNames[KRenderGlobal::GI_METHOD_COUNT] =
	{
		"None (Off)",
		"SDF GI",
		"Clipmap VCT GI",
		"SVO GI"
	};

	void DrawGIMethodCombo(const char* label = "GI Method")
	{
		int giMethod = static_cast<int>(KRenderGlobal::GIMethod);
		if (giMethod < 0 || giMethod >= static_cast<int>(KRenderGlobal::GI_METHOD_COUNT))
		{
			giMethod = static_cast<int>(KRenderGlobal::SDF_GI);
		}
		if (ImGui::Combo(label, &giMethod, kGIMethodNames, static_cast<int>(KRenderGlobal::GI_METHOD_COUNT)))
		{
			KRenderGlobal::GIMethod = static_cast<KRenderGlobal::EGIMethod>(giMethod);
		}
	}
}

KRenderImGui GRenderImGui;

const char* KRenderImGui::SettingMenuName[] =
{
	"CSM",
	"Reflection",
	"TAA",
	"DOF",
	"HDR",
	"RTAO",
	"SVOGI",
	"ClipmapGI",
	"GlobalSDF",
	"HiZOcclusion",
	"HardwareOcclusion",
	"VolumetricFog",
	"VirtualGeometry",
	"VirtualTexture"
};

const char* KRenderImGui::DebugMenuName[] =
{
	"DeferredRenderer",
	"AdvancedContorl",
	"Vulkan"
};

KRenderImGui::KRenderImGui()
{
	memset(m_SettingMenuEnable, 0, sizeof(m_SettingMenuEnable));
	memset(m_DebugMenuEnable, 0, sizeof(m_DebugMenuEnable));
}

KRenderImGui::~KRenderImGui()
{
}

void KRenderImGui::Open()
{
	IKJsonDocumentPtr jsonDoc = GetJsonDocument();
	IKDataStreamPtr fileStream = GetDataStream(IT_FILEHANDLE);
	if (fileStream->Open(ConfigFile, IM_READ))
	{
		if (jsonDoc->ParseFromDataStream(fileStream))
		{
			for (uint32_t i = 0; i < SETTING_MENU_ITEM_COUNT; ++i)
			{
				assert(SettingMenuName[i]);
				if (jsonDoc->HasMember(SettingMenuName[i]))
				{
					m_SettingMenuEnable[i] = jsonDoc->GetMember(SettingMenuName[i])->GetBool();
				}
				else if (i == SSR && jsonDoc->HasMember("SSR"))
				{
					m_SettingMenuEnable[i] = jsonDoc->GetMember("SSR")->GetBool();
				}
			}

			for (uint32_t i = 0; i < DEBUG_MENU_ITEM_COUNT; ++i)
			{
				assert(DebugMenuName[i]);
				if (jsonDoc->HasMember(DebugMenuName[i]))
				{
					m_DebugMenuEnable[i] = jsonDoc->GetMember(DebugMenuName[i])->GetBool();
				}
			}
		}
		fileStream->Close();
	}
}

void KRenderImGui::Exit()
{
	IKJsonDocumentPtr jsonDoc = GetJsonDocument();
	IKJsonValuePtr root = jsonDoc->GetRoot();
	for (uint32_t i = 0; i < SETTING_MENU_ITEM_COUNT; ++i)
	{
		root->AddMember(SettingMenuName[i], jsonDoc->CreateBool(m_SettingMenuEnable[i]));
	}
	for (uint32_t i = 0; i < DEBUG_MENU_ITEM_COUNT; ++i)
	{
		root->AddMember(DebugMenuName[i], jsonDoc->CreateBool(m_DebugMenuEnable[i]));
	}
	jsonDoc->SaveAsFile(ConfigFile);
}

bool KRenderImGui::WantCaptureInput() const
{
	const ImGuiIO& io = ImGui::GetIO();
	return io.WantCaptureMouse || io.WantCaptureKeyboard || io.WantTextInput;
}

void KRenderImGui::Run()
{
	ImGuiIO& io = ImGui::GetIO();

	io.FontGlobalScale = std::max(1.0f, 3.0f * (std::max(io.DisplaySize.x, io.DisplaySize.y) / 4096.0f));

	ImGui::PushStyleColor(ImGuiCol_MenuBarBg, ImVec4(0.0f, 0.0f, 0.0f, 0.8f));
	{
		KRenderStatistics statistics;
		KRenderGlobal::Statistics.GetAllStatistics(statistics);

		// Stat
		if (!KRenderGlobal::InEditor)
		{
			ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, 60), 0, ImVec2(0.5f, 0.0f));
			ImGui::Begin("Statistics", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);
			ImGui::Text("FPS [%f] FrameTime [%f]", statistics.frame.fps, statistics.frame.frametime);
			if (statistics.draw.valid)
			{
				const auto& total = statistics.draw.total;
				ImGui::Text("Direct draws [%llu] Primitives [%llu] Triangles [%llu]",
					static_cast<unsigned long long>(total.drawCalls), static_cast<unsigned long long>(total.primitives), static_cast<unsigned long long>(total.triangles));
				if (ImGui::TreeNode("Direct draws by stage"))
				{
					for (const auto& stage : statistics.draw.stages)
					{
						const auto& counts = stage.counts;
						ImGui::Text("%s: %llu draws, %llu primitives, %llu triangles", stage.name.c_str(),
							static_cast<unsigned long long>(counts.drawCalls), static_cast<unsigned long long>(counts.primitives), static_cast<unsigned long long>(counts.triangles));
					}
					ImGui::TreePop();
				}
			}
			ImGui::End();
		}

		if (ImGui::BeginMainMenuBar())
		{
			if (ImGui::BeginMenu("Settings"))
			{
				if (ImGui::BeginMenu("GI Method"))
				{
					for (int i = 0; i < static_cast<int>(KRenderGlobal::GI_METHOD_COUNT); ++i)
					{
						bool selected = (static_cast<int>(KRenderGlobal::GIMethod) == i);
						if (ImGui::MenuItem(kGIMethodNames[i], nullptr, selected))
						{
							KRenderGlobal::GIMethod = static_cast<KRenderGlobal::EGIMethod>(i);
						}
					}
					ImGui::EndMenu();
				}
				ImGui::Separator();
				for (uint32_t i = 0; i < SETTING_MENU_ITEM_COUNT; ++i)
				{
					ImGui::MenuItem(SettingMenuName[i], nullptr, &m_SettingMenuEnable[i]);
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Debug"))
			{
				for (uint32_t i = 0; i < DEBUG_MENU_ITEM_COUNT; ++i)
				{
					ImGui::MenuItem(DebugMenuName[i], nullptr, &m_DebugMenuEnable[i]);
				}
				ImGui::EndMenu();
			}
			ImGui::EndMainMenuBar();
		}

		if (m_DebugMenuEnable[DEFERRED])
		{
			ImGui::Begin(DebugMenuName[DEFERRED], nullptr, ImGuiWindowFlags_AlwaysAutoResize);

			// https://github.com/ocornut/imgui/issues/1658
			const char* currentOptionText = GDeferredRenderDebugDescription[KRenderGlobal::DeferredRenderer.GetDebugOption()].name;
			if (ImGui::BeginCombo("Debug", currentOptionText))
			{
				for (int i = 0; i < DRD_COUNT; ++i)
				{
					bool isSelected = currentOptionText == GDeferredRenderDebugDescription[i].name;
					if (ImGui::Selectable(GDeferredRenderDebugDescription[i].name, isSelected))
					{
						currentOptionText = GDeferredRenderDebugDescription[i].name;
						KRenderGlobal::DeferredRenderer.SetDebugOption((DeferredRenderDebug)i);
					}
					if (isSelected)
					{
						ImGui::SetItemDefaultFocus();
					}
				}
				ImGui::EndCombo();
			}

			DrawGIMethodCombo();
			ImGui::End();
		}

		if (m_DebugMenuEnable[ADVANCED_CONTROL])
		{
			ImGui::Begin(DebugMenuName[ADVANCED_CONTROL], nullptr, ImGuiWindowFlags_AlwaysAutoResize);
			ImGui::Checkbox("AsyncCompute", &KRenderGlobal::EnableAsyncCompute);
			ImGui::Checkbox("RHIImmediate", &KRenderGlobal::EnableRHIImmediate);
			ImGui::Checkbox("UseGPUScene", &KRenderGlobal::EnableGPUScene);
			if (!KRenderGlobal::EnableGPUScene)
			{
				ImGui::Checkbox("Auto GPU raster for large scenes", &KRenderGlobal::AutoGPUDrivenRaster);
			}
			int lodMode = KRenderGlobal::StaticMeshLODOverride + 1;
			if (ImGui::Combo("Static mesh LOD", &lodMode, "Auto\0LOD0\0LOD1\0LOD2\0"))
			{
				KRenderGlobal::StaticMeshLODOverride = lodMode - 1;
			}
			const auto& lodStats = KRenderGlobal::Renderer.GetLODStats();
			for (uint32_t level = 0; level < KSubMesh::LOD_COUNT; ++level)
			{
				ImGui::Text("LOD%u  %llu submeshes  %llu triangles", level,
					static_cast<unsigned long long>(lodStats.subMeshes[level]),
					static_cast<unsigned long long>(lodStats.triangles[level]));
			}
			ImGui::Text("MegaBuffer rebuilds  %llu", static_cast<unsigned long long>(KRenderGlobal::GPUScene.GetMegaBufferRebuilds()));
			ImGui::Checkbox("EnablePeeling", &KRenderGlobal::EnablePeeling);
			ImGui::Checkbox("MultithreadRender", &KRenderGlobal::EnableMultithreadRender);
			ImGui::SliderInt("MultithreadCount", &KRenderGlobal::Renderer.GetMultithreadCount(), 1, 128);
			ImGui::End();
		}

		if (m_DebugMenuEnable[VULKAN])
		{
			ImGui::Begin(DebugMenuName[VULKAN], nullptr, ImGuiWindowFlags_AlwaysAutoResize);
			ImGui::Checkbox("HashDescriptorUpdate", &KVulkanGlobal::hashDescriptorUpdate);
			ImGui::End();
		}

		if (m_SettingMenuEnable[CSM])
		{
			ImGui::Begin(SettingMenuName[CSM], nullptr, ImGuiWindowFlags_AlwaysAutoResize);

			ImGui::Checkbox("Enable", &KRenderGlobal::CascadedShadowMap.GetEnable());

			ImGui::SliderFloat("DepthBias Slope[0]", &KRenderGlobal::CascadedShadowMap.GetDepthBiasSlope(0), 0.0f, 5.0f);
			ImGui::SliderFloat("DepthBias Slope[1]", &KRenderGlobal::CascadedShadowMap.GetDepthBiasSlope(1), 0.0f, 5.0f);
			ImGui::SliderFloat("DepthBias Slope[2]", &KRenderGlobal::CascadedShadowMap.GetDepthBiasSlope(2), 0.0f, 5.0f);
			ImGui::SliderFloat("DepthBias Slope[3]", &KRenderGlobal::CascadedShadowMap.GetDepthBiasSlope(3), 0.0f, 5.0f);

			// ImGui::SliderFloat("ShadowRange", &KRenderGlobal::CascadedShadowMap.GetShadowRange(), 0.1f, 5000.0f);
			// ImGui::SliderFloat("SplitLambda", &KRenderGlobal::CascadedShadowMap.GetSplitLambda(), 0.001f, 1.0f);
			// ImGui::SliderFloat("LightSize", &KRenderGlobal::CascadedShadowMap.GetLightSize(), 0.0f, 0.1f);

			ImGui::Checkbox("FixToScene", &KRenderGlobal::CascadedShadowMap.GetFixToScene());
			ImGui::Checkbox("FixTexel", &KRenderGlobal::CascadedShadowMap.GetFixTexel());
			ImGui::Checkbox("Minimize Draw", &KRenderGlobal::CascadedShadowMap.GetMinimizeShadowDraw());

			ImGui::End();
		}

		if (m_SettingMenuEnable[SSR])
		{
			ImGui::Begin(SettingMenuName[SSR], nullptr, ImGuiWindowFlags_AlwaysAutoResize);

			auto& refl = KRenderGlobal::ScreenSpaceReflection;
			bool& enable = refl.GetEnable();
			if (ImGui::Checkbox("Enable Reflection", &enable) && enable &&
				refl.GetReflectionMode() == KScreenSpaceReflection::REFLECTION_MODE_DISABLED)
			{
				refl.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
			}

			int32_t modeIdx = std::max(0, std::min(2, refl.GetReflectionMode() - 1));
			if (ImGui::Combo("Mode", &modeIdx, "SSR\0RTR\0Hybrid\0"))
			{
				refl.GetReflectionMode() = modeIdx + 1;
			}
			ImGui::Text("Ray Grid: %u x %u", refl.GetRayWidth(), refl.GetRayHeight());
			if (!KRenderGlobal::WorldDiffuseGICache.GetVolume().IsValid())
			{
				ImGui::TextDisabled("World GI unavailable (RTR can use screen-space GI)");
			}
			if (!KRenderGlobal::EnableRayTrace || !KRenderGlobal::EnableGPUScene)
			{
				ImGui::TextDisabled("RT unavailable (EnableRayTrace/GPUScene off -> SSR fallback)");
			}

			static const auto reflectionViews = MakeComboLabels<REFLECTION_DEBUG_ID_COUNT>({
				{ REFLECTION_DEBUG_ID_NONE, "None" },
				{ REFLECTION_DEBUG_ID_BACKEND, "Backend" },
				{ REFLECTION_DEBUG_ID_CONFIDENCE, "Confidence" },
				{ REFLECTION_DEBUG_ID_HIT_T, "HitT" },
				{ REFLECTION_DEBUG_ID_RAY_PDF, "RayPDF" },
				{ REFLECTION_DEBUG_ID_RAW_LI, "RawLi" },
				{ REFLECTION_DEBUG_ID_RT_SUN_VIS, "RTSunVis" }
			});
			ImGui::Combo("DebugView", &refl.GetDebugView(), reflectionViews.data(), int(reflectionViews.size()));
			static const auto rtQualityItems = MakeComboLabels<RT_SHADE_QUALITY_ID_COUNT>({
				{ RT_SHADE_QUALITY_ID_1BOUNCE_NO_GI, "1-Bounce (No GI)" },
				{ RT_SHADE_QUALITY_ID_1BOUNCE_GI, "1-Bounce + GI" },
				{ RT_SHADE_QUALITY_ID_2BOUNCE_1GI, "2-Bounce + 1-GI" }
			});
			ImGui::Combo("RTQuality", &refl.GetRTShadeQuality(), rtQualityItems.data(), int(rtQualityItems.size()));
			ImGui::Checkbox("DebugDraw", &refl.GetDebugDrawEnable());
			ImGui::SliderInt("RayReuse", &refl.GetRayReuseCount(), 1, 9);
			ImGui::SliderInt("Atrous", &refl.GetAtrousLevel(), 0, 5);
			ImGui::Checkbox("UseVNDF", &refl.GetUseVNDF());
			ImGui::Checkbox("ForceSSRMiss", &refl.GetForceSSRMiss());
			ImGui::Checkbox("RTUnshadowed", &refl.GetRTUnshadowed());

			bool& forceMirror = refl.GetForceMirror();
			if (forceMirror)
			{
				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.8f, 0.15f, 0.15f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.9f, 0.25f, 0.25f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.7f, 0.1f, 0.1f, 1.0f));
			}
			if (ImGui::Button(forceMirror ? "All Mirror: ON" : "All Mirror: OFF"))
			{
				forceMirror = !forceMirror;
				if (forceMirror)
				{
					refl.GetEnable() = true;
					if (refl.GetReflectionMode() == KScreenSpaceReflection::REFLECTION_MODE_DISABLED)
					{
						refl.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
					}
				}
			}
			if (forceMirror)
			{
				ImGui::PopStyleColor(3);
			}

			ImGui::End();
		}

		if (m_SettingMenuEnable[TAA])
		{
			ImGui::Begin(SettingMenuName[TAA], nullptr, ImGuiWindowFlags_AlwaysAutoResize);
			auto& taa = KRenderGlobal::TemporalAntiAliasing;
			ImGui::Checkbox("Enable (main view)", &taa.GetEnable());
			ImGui::SliderFloat("Variance gamma", &taa.GetVarianceGamma(), 0.5f, 2.5f);
			ImGui::SliderFloat("Minimum current weight", &taa.GetMinCurrentWeight(), 0.02f, 0.5f);
			static const auto taaViews = MakeComboLabels<TAA_DEBUG_COUNT>({
				{ TAA_DEBUG_FINAL, "Final" },
				{ TAA_DEBUG_MOTION, "Unjittered motion" },
				{ TAA_DEBUG_HISTORY_UV, "History UV" },
				{ TAA_DEBUG_DEPTH_ERROR, "Depth error" },
				{ TAA_DEBUG_HISTORY_REJECTION, "History rejection" },
				{ TAA_DEBUG_REACTIVE, "Reactive coverage" },
				{ TAA_DEBUG_CURRENT_WEIGHT, "Current weight" },
				{ TAA_DEBUG_HISTORY_LENGTH, "History length" }
			});
			ImGui::Combo("Diagnostic", &taa.GetDebugView(), taaViews.data(), int(taaViews.size()));
			ImGui::Text("History: %s", taa.IsHistoryValid() ? "valid" : "reset");
			if (taa.GetDebugView() == TAA_DEBUG_HISTORY_REJECTION) ImGui::TextDisabled("Green: valid; gray: reset; blue: motion; yellow: UV; red: depth; magenta: reactive; cyan: numeric");
			ImGui::TextDisabled("%s", taa.GetStatus().c_str());
			if (ImGui::Button("Reset history")) KRenderGlobal::Renderer.InvalidateTemporalHistory();
			ImGui::End();
		}

		if (m_SettingMenuEnable[DOF])
		{
			ImGui::Begin(SettingMenuName[DOF], nullptr, ImGuiWindowFlags_AlwaysAutoResize);

			ImGui::Checkbox("Enable", &KRenderGlobal::DepthOfField.GetEnable());
			ImGui::Combo("Working resolution", &KRenderGlobal::DepthOfField.GetWorkingResolution(), "1/2\0" "1/4\0");
			ImGui::Text("Work size: %u x %u", KRenderGlobal::DepthOfField.GetWorkingWidth(), KRenderGlobal::DepthOfField.GetWorkingHeight());
			if (KRenderGlobal::DepthOfField.GetNearTileSupported())
			{
				ImGui::Checkbox("Near TileMAX", &KRenderGlobal::DepthOfField.GetNearTileEnable());
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("8x8 workgroup, 64 threads, shared-memory MAX reduction.\nHorizontal 1x3 and Vertical 3x3 conservative culling.");
			}
			else
				ImGui::TextDisabled("Near TileMAX unavailable (R16F storage)");
			if (KRenderGlobal::DepthOfField.GetNearTileEnable() && !KRenderGlobal::DepthOfField.GetNearTileActive() && !KRenderGlobal::DepthOfField.GetNearTileFallbackReason().empty())
			{
				ImGui::TextDisabled("Tile fallback: %s", KRenderGlobal::DepthOfField.GetNearTileFallbackReason().c_str());
			}
			if (KRenderGlobal::DepthOfField.GetComputePreprocessSupported())
			{
				ImGui::Checkbox("Compute Preprocess", &KRenderGlobal::DepthOfField.GetUseComputePreprocess());
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("Single-pass compute preprocess; fuses Near TileMAX reduction in the same dispatch when TileMAX is enabled.");
			}
			else
			{
				ImGui::TextDisabled("Compute Preprocess unavailable (RGBA16F storage)");
			}
			if (KRenderGlobal::DepthOfField.GetUseComputePreprocess() && !KRenderGlobal::DepthOfField.GetComputePreprocessActive() && !KRenderGlobal::DepthOfField.GetComputePreprocessFallbackReason().empty())
			{
				ImGui::TextDisabled("CS fallback: %s", KRenderGlobal::DepthOfField.GetComputePreprocessFallbackReason().c_str());
			}
			if (KRenderGlobal::DepthOfField.GetBracketedSupported())
			{
				ImGui::Checkbox("Bracketing (HDR RGBA8 UNORM)", &KRenderGlobal::DepthOfField.GetBracketedEnable());
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("Non-negative HDR compression: RGBA8_UNORM intermediates + RGBA16F ColorMean (5 MRT).\nRequires non-negative linear SceneColor; signed debug views automatically fall back to FP16.");
			}
			else
			{
				ImGui::TextDisabled("Bracketing unavailable (5 MRT / RGBA8_UNORM)");
			}
			if (KRenderGlobal::DepthOfField.GetBracketedEnable() && !KRenderGlobal::DepthOfField.GetBracketedActive() && !KRenderGlobal::DepthOfField.GetBracketedFallbackReason().empty())
			{
				ImGui::TextDisabled("Bracketing fallback: %s", KRenderGlobal::DepthOfField.GetBracketedFallbackReason().c_str());
			}
			ImGui::Text("Active: %s | Tile %s | %s | %s",
				KRenderGlobal::DepthOfField.GetComputePreprocessActive() ? "CS Preprocess" : "PS Preprocess",
				KRenderGlobal::DepthOfField.GetNearTileActive() ? "ON" : "OFF",
				KRenderGlobal::DepthOfField.GetBracketedActive() ? "Bracketed HDR RGBA8" : "Baseline FP16",
				KRenderGlobal::DepthOfField.GetAutoFocusActive() ? "AutoFocus GPU" : "Manual Focus");
			int focusMode = static_cast<int>(KRenderGlobal::DepthOfField.GetFocusMode());
			if (ImGui::Combo("Focus Mode", &focusMode, "Manual\0AutoFocus GPU\0"))
			{
				KRenderGlobal::DepthOfField.SetFocusMode(static_cast<KDOFFocusMode>(focusMode));
			}
			if (KRenderGlobal::DepthOfField.GetFocusMode() == KDOFFocusMode::AutoFocusGPU)
			{
				KDOFAutoFocusSettings& af = KRenderGlobal::DepthOfField.GetAutoFocusSettings();
				ImGui::SliderFloat2("Focus UV", &af.focusUV.x, 0.0f, 1.0f);
				ImGui::SliderFloat("Sample Stride @1080p", &af.sampleStride1080P, 1.0f, 32.0f);
				ImGui::SliderFloat("Smooth Time (s)", &af.smoothTime, 0.0f, 2.0f);
				ImGui::InputFloat("Start Threshold (1/dist)", &af.startThreshold, 0.0001f, 0.001f, "%.6f");
				ImGui::InputFloat("Snap Threshold (1/dist)", &af.snapThreshold, 0.00005f, 0.0005f, "%.6f");
				ImGui::SliderFloat("Min Focus Distance", &af.minFocusDistance, 0.0f, 1000.0f);
				ImGui::SliderFloat("Max Focus Distance", &af.maxFocusDistance, 1.0f, 10000.0f);
				if (ImGui::Button("Reset From Manual"))
				{
					KRenderGlobal::DepthOfField.ResetAutoFocus(false);
				}
				ImGui::SameLine();
				if (ImGui::Button("Camera Cut (Snap)"))
				{
					KRenderGlobal::DepthOfField.NotifyCameraCut();
				}
				if (!KRenderGlobal::DepthOfField.GetAutoFocusFallbackReason().empty())
				{
					ImGui::TextDisabled("AutoFocus: %s", KRenderGlobal::DepthOfField.GetAutoFocusFallbackReason().c_str());
				}
			}
			ImGui::Checkbox("DebugDraw", &KRenderGlobal::DepthOfField.GetDebugDrawEnable());
			static const auto dofViews = MakeComboLabels<DOF_DEBUG_COUNT>({
				{ DOF_DEBUG_FINAL, "Final" },
				{ DOF_DEBUG_OPTICAL_COC, "Optical CoC" },
				{ DOF_DEBUG_RADIUS_FULL, "Full pixel radius" },
				{ DOF_DEBUG_RADIUS_WORK, "Work pixel radius" },
				{ DOF_DEBUG_SIGNED_COC, "Signed CoC" },
				{ DOF_DEBUG_NEAR_COC, "Near CoC" },
				{ DOF_DEBUG_NEAR_WEIGHT, "Near weight" },
				{ DOF_DEBUG_NEAR_ALPHA, "Near alpha" },
				{ DOF_DEBUG_NEAR_RESULT, "Near result" },
				{ DOF_DEBUG_BASE, "Base" },
				{ DOF_DEBUG_NEAR_TILE_COC, "Near TileCoC" }
			});
			ImGui::Combo("View", &KRenderGlobal::DepthOfField.GetDebugView(), dofViews.data(), int(dofViews.size()));
			if (KRenderGlobal::DepthOfField.GetDebugView() == KDepthOfField::DV_NEAR_TILE_COC && !KRenderGlobal::DepthOfField.GetNearTileActive())
				ImGui::TextUnformatted("Enable Near TileMAX to inspect TileCoC.");
			const int dofView = KRenderGlobal::DepthOfField.GetDebugView();
			if (dofView >= KDepthOfField::DV_OPTICAL_COC && dofView <= KDepthOfField::DV_SIGNED_COC)
			{
				ImGui::TextUnformatted("Signed views: near/negative blue, far/positive red.");
			}
			if ((dofView >= KDepthOfField::DV_OPTICAL_COC && dofView <= KDepthOfField::DV_RADIUS_WORK) || dofView == KDepthOfField::DV_NEAR_WEIGHT)
			{
				ImGui::TextUnformatted("Radius/optical/weight magnitude: abs(v)/(1+abs(v)).");
			}
			if (dofView == KDepthOfField::DV_NEAR_TILE_COC)
				ImGui::TextUnformatted("Conservative source near CoC MAX per tile (0..1, FP16).");
			ImGui::SliderFloat("FStop", &KRenderGlobal::DepthOfField.GetFStop(), 0.50f, 128.0f);
			ImGui::SliderFloat("FocalLength", &KRenderGlobal::DepthOfField.GetFocalLength(), 1.0f, 50.0f);
			ImGui::SliderFloat("FocusDistance", &KRenderGlobal::DepthOfField.GetFocusDistance(), 1.0f, 5000.0f);

			ImGui::End();
		}

		if (m_SettingMenuEnable[HDR])
		{
			ImGui::Begin(SettingMenuName[HDR], nullptr, ImGuiWindowFlags_AlwaysAutoResize);
			auto& hdr = KRenderGlobal::HDRPostProcess;
			ImGui::Checkbox("Enable", &hdr.GetEnable());
			ImGui::Combo("ToneMap", &hdr.GetToneMapOperator(), "Linear Bypass\0ACES Fitted\0AgX\0PBR Neutral\0Reinhard\0");
			ImGui::SliderFloat("Exposure Bias (EV)", &hdr.GetExposureBiasEV(), -6.0f, 6.0f);
			ImGui::Checkbox("sRGB Encode", &hdr.GetEncodeSRGB());
			ImGui::SameLine();
			ImGui::Checkbox("8-bit Dither", &hdr.GetDitherEnable());

			ImGui::Separator();
			ImGui::Checkbox("Auto Exposure (Log-Average)", &hdr.GetAutoExposureEnable());
			if (hdr.GetAutoExposureEnable())
			{
				ImGui::SliderFloat("Key Value", &hdr.GetKeyValue(), 0.04f, 0.50f);
				ImGui::SliderFloat("Min Log2 Lum", &hdr.GetMinLogLum(), -12.0f, 0.0f);
				ImGui::SliderFloat("Max Log2 Lum", &hdr.GetMaxLogLum(), 0.0f, 14.0f);
				ImGui::SliderFloat("Min EV", &hdr.GetMinEV(), -8.0f, 0.0f);
				ImGui::SliderFloat("Max EV", &hdr.GetMaxEV(), 0.0f, 8.0f);
				ImGui::SliderFloat("Center Weight", &hdr.GetCenterWeight(), 0.0f, 1.0f);
				ImGui::SliderFloat("Speed Up", &hdr.GetSpeedUp(), 0.1f, 12.0f);
				ImGui::SliderFloat("Speed Down", &hdr.GetSpeedDown(), 0.1f, 12.0f);
				if (ImGui::Button("Snap Exposure"))
				{
					hdr.InvalidateExposureHistory();
				}
			}

			ImGui::Separator();
			ImGui::Checkbox("RCAS Sharpen", &hdr.GetRcasEnable());
			if (hdr.GetRcasEnable())
			{
				ImGui::SliderFloat("RCAS Sharpness", &hdr.GetRcasSharpness(), 0.0f, 1.0f);
			}

			ImGui::Separator();
			ImGui::Combo("Diagnostic", &hdr.GetDebugView(), "Final\0Split A/B (Legacy | HDR)\0Clipped Heatmap (>1.0)\0Exposure Meter\0");
			if (hdr.GetDebugView() == KHDRPostProcess::DV_SPLIT_AB)
			{
				ImGui::SliderFloat("Split X", &hdr.GetSplitPosition(), 0.0f, 1.0f);
			}
			ImGui::TextDisabled("%s", hdr.GetStatus().c_str());
			ImGui::End();
		}

		if (m_SettingMenuEnable[RTAO])
		{
			ImGui::Begin(SettingMenuName[RTAO], nullptr, ImGuiWindowFlags_AlwaysAutoResize);

			ImGui::Checkbox("Enable", &KRenderGlobal::RTAO.GetEnable());
			ImGui::Checkbox("DebugDraw", &KRenderGlobal::RTAO.GetDebugDrawEnable());
			ImGui::SliderFloat("Length of the ray", &KRenderGlobal::RTAO.GetAoParameters().rtao_radius, 0.0f, 20.0f);
			ImGui::SliderFloat("Strenth of darkness", &KRenderGlobal::RTAO.GetAoParameters().rtao_power, 0.0001f, 10.0f);
			ImGui::SliderInt("Number of samples at each iteration", &KRenderGlobal::RTAO.GetAoParameters().rtao_samples, 1, 256);
			ImGui::SliderInt("Attenuate based on distance", &KRenderGlobal::RTAO.GetAoParameters().rtao_distance_based, 0, 1);

			ImGui::End();
		}

		if (m_SettingMenuEnable[SVO_GI])
		{
			ImGui::Begin(SettingMenuName[SVO_GI], nullptr, ImGuiWindowFlags_AlwaysAutoResize);
			DrawGIMethodCombo();
			if (KRenderGlobal::GIMethod != KRenderGlobal::SVO_GI)
			{
				ImGui::TextDisabled("Select 'SVO GI' above to activate");
			}
			ImGui::Separator();

			ImGui::Checkbox("Enable", &KRenderGlobal::Voxilzer.GetEnable());
			ImGui::Checkbox("Octree", &KRenderGlobal::Voxilzer.GetVoxelUseOctree());
			ImGui::Checkbox("VoxelDraw", &KRenderGlobal::Voxilzer.GetVoxelDrawEnable());
			ImGui::Checkbox("VoxelDrawWireFrame", &KRenderGlobal::Voxilzer.GetVoxelDrawWireFrame());
			ImGui::Checkbox("LightDraw", &KRenderGlobal::Voxilzer.GetLightDebugDrawEnable());
			ImGui::Checkbox("OctreeRayTestDraw", &KRenderGlobal::Voxilzer.GetOctreeRayTestDrawEnable());

			ImGui::End();
		}
		
		if (m_SettingMenuEnable[CLIPMAP_GI])
		{
			ImGui::Begin(SettingMenuName[CLIPMAP_GI], nullptr, ImGuiWindowFlags_AlwaysAutoResize);
			DrawGIMethodCombo();
			if (KRenderGlobal::GIMethod != KRenderGlobal::CLIPMAP_GI)
			{
				ImGui::TextDisabled("Select 'Clipmap VCT GI' above to activate");
			}
			ImGui::Separator();

			ImGui::Checkbox("Enable", &KRenderGlobal::ClipmapVoxilzer.GetEnable());
			ImGui::Checkbox("LightDraw", &KRenderGlobal::ClipmapVoxilzer.GetLightDebugDrawEnable());
			ImGui::Checkbox("VoxelDebugUpdate", &KRenderGlobal::ClipmapVoxilzer.GetVoxelDebugUpdate());
			ImGui::Checkbox("VoxelDebugVoxelize", &KRenderGlobal::ClipmapVoxilzer.GetVoxelDebugVoxelize());
			ImGui::Checkbox("VoxelDraw", &KRenderGlobal::ClipmapVoxilzer.GetVoxelDrawEnable());
			ImGui::Checkbox("VoxelDrawWireFrame", &KRenderGlobal::ClipmapVoxilzer.GetVoxelDrawWireFrame());
			ImGui::SliderFloat("VoxelBias", &KRenderGlobal::ClipmapVoxilzer.GetVoxelDrawBias(), 0, 16);
			ImGui::End();
		}

		if (m_SettingMenuEnable[GLOBAL_SDF])
		{
			auto& sdf = KRenderGlobal::GlobalSDFClipmap;
			ImGui::Begin(SettingMenuName[GLOBAL_SDF], nullptr, ImGuiWindowFlags_AlwaysAutoResize);
			ImGui::Checkbox("Enable", &sdf.GetEnable());
			if (sdf.IsReady())
			{
				const char* buildModeNames[] = {
					"MeshSDF (Sparse Brick)",
					"GBuffer Flood (Dynamic)"
				};
				int buildMode = static_cast<int>(sdf.GetBuildMode());
				if (ImGui::Combo("Build Backend", &buildMode, buildModeNames, 2))
				{
					sdf.SetBuildMode(static_cast<KGlobalSDFBuildMode>(buildMode));
				}

				if (sdf.GetBuildMode() == KGlobalSDFBuildMode::GBufferFlood)
				{
					auto& cfg = sdf.GetFloodConfig();
					const char* seedModeNames[] = {
						"Unsigned Occupancy (0.0)",
						"Unsigned Dist (Euclidean)",
						"Signed 2-Voxel (GeoN)"
					};
					int seedMode = static_cast<int>(cfg.seedMode);
					if (ImGui::Combo("Flood Seed Mode", &seedMode, seedModeNames, 3))
					{
						cfg.seedMode = static_cast<KSDFloodSeedMode>(seedMode);
					}
					int iterations = static_cast<int>(cfg.iterations);
					if (ImGui::SliderInt("Flood Iterations (K)", &iterations, 1, 8))
					{
						cfg.iterations = static_cast<uint32_t>(iterations);
					}
					ImGui::Checkbox("26 Neighbors (off = 6 Face)", &cfg.use26Neighbors);
					ImGui::Checkbox("Signed Propagation (off = 1-voxel Shell)", &cfg.signedPropagation);
					ImGui::Checkbox("Coarse-to-Fine Boundary", &cfg.enableCoarseToFine);
					ImGui::Checkbox("Allow Sky Empty Clear", &cfg.allowSkyEmpty);
					ImGui::SliderFloat("Validate Depth Tol (voxels)", &cfg.depthToleranceVoxels, 0.0f, 4.0f);
					if (ImGui::Button("Invalidate Flood History"))
					{
						sdf.InvalidateFloodHistory();
					}
					ImGui::Text("Active Ping-Pong Slot: %s | Flood Supported: %s",
						sdf.GetActiveSDFSlot() == 0u ? "A (0)" : "B (1)",
						sdf.IsFloodSupported() ? "Yes" : "No");
					ImGui::Separator();
				}

				const char* debugViewNames[] = {
					"Off",
					"3D Slice (Corner)",
					"Sphere Trace Normal",
					"Sphere Trace Hit Level",
					"Sphere Trace Step Count",
					"GBuffer Depth Error",
					"3D Seed Slice (Flood)"
				};
				int debugView = static_cast<int>(sdf.GetDebugView());
				if (ImGui::Combo("Debug View", &debugView, debugViewNames, static_cast<int>(KGlobalSDFClipmap::DV_COUNT)))
				{
					sdf.GetDebugView() = static_cast<uint32_t>(debugView);
				}

				if (sdf.GetDebugView() == KGlobalSDFClipmap::DV_SLICE ||
					sdf.GetDebugView() == KGlobalSDFClipmap::DV_SEED_SLICE)
				{
					int level = static_cast<int>(sdf.GetSliceLevel());
					const int maxLevel = static_cast<int>(sdf.GetGrid().GetLevelCount()) - 1;
					if (ImGui::SliderInt("Slice Level", &level, 0, maxLevel))
					{
						sdf.GetSliceLevel() = static_cast<uint32_t>(level);
					}
					const char* axisNames[] = { "X (YZ plane)", "Y (XZ plane)", "Z (XY plane)" };
					int axis = static_cast<int>(sdf.GetSliceAxis());
					if (ImGui::Combo("Slice Axis", &axis, axisNames, 3))
					{
						sdf.GetSliceAxis() = static_cast<uint32_t>(axis);
					}
					ImGui::SliderFloat("Slice Position", &sdf.GetSlicePosition(), 0.0f, 1.0f);
					if (sdf.GetDebugView() == KGlobalSDFClipmap::DV_SEED_SLICE)
					{
						ImGui::TextUnformatted("Green: ~0 seed | Cyan/Blue: +seed | Red: -seed | Black: INVALID");
					}
				}
				else if (sdf.GetDebugView() >= KGlobalSDFClipmap::DV_NORMAL &&
					sdf.GetDebugView() <= KGlobalSDFClipmap::DV_GBUFFER_DIFF)
				{
					int maxSteps = static_cast<int>(sdf.GetTraceMaxSteps());
					if (ImGui::SliderInt("Max Steps", &maxSteps, 8, 256))
					{
						sdf.GetTraceMaxSteps() = static_cast<uint32_t>(maxSteps);
					}
					ImGui::SliderFloat("Hit Eps (voxels)", &sdf.GetTraceHitEpsScale(), 0.05f, 1.0f);
					ImGui::SliderFloat("Step Scale", &sdf.GetTraceStepScale(), 0.5f, 1.0f);
					ImGui::SliderFloat("Min Step (voxels)", &sdf.GetTraceMinStepScale(), 0.05f, 1.0f);
					if (sdf.GetDebugView() == KGlobalSDFClipmap::DV_GBUFFER_DIFF)
					{
						ImGui::TextUnformatted("Green <=0.5v | Blue: SDF closer | Red: SDF farther | Magenta: miss | Yellow: ghost");
					}
				}

				if (ImGui::Button("Force Full Rebuild"))
				{
					sdf.RequestFullRebuild();
				}
				ImGui::Separator();
				ImGui::Text("Resident Mesh SDFs: %u | Sparse Bricks: %u / %u (%.2f MiB Atlas)",
					KRenderGlobal::MeshSDFManager.GetResidentCount(),
					KRenderGlobal::MeshSDFManager.GetAllocatedBrickCount(),
					KRenderGlobal::MeshSDFManager.GetAtlasCapacityBricks(),
					static_cast<double>(KRenderGlobal::MeshSDFManager.GetTotalGPUMemoryBytes()) / (1024.0 * 1024.0));
				const uint32_t pendingBakes = KRenderGlobal::MeshSDFManager.GetPendingBakeCount();
				if (pendingBakes > 0u)
				{
					const std::string activeName = KRenderGlobal::MeshSDFManager.GetActiveBakeName();
					const float prog = KRenderGlobal::MeshSDFManager.GetActiveBakeProgress();
					ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f),
						"Async SDF Bake (%u pending): %s", pendingBakes, activeName.c_str());
					ImGui::ProgressBar(prog, ImVec2(-1.0f, 0.0f));
				}
				ImGui::Text("Clipmap Volume: %u^3 x %u (%.2f MiB)",
					sdf.GetGrid().GetDimension(),
					sdf.GetGrid().GetLevelCount(),
					static_cast<double>(sdf.GetTotalGPUMemoryBytes()) / (1024.0 * 1024.0));
				ImGui::Text("Active SDF Instances: %u", sdf.GetActiveInstanceCount());
				ImGui::Text("Last Frame Dirty: %u boxes, %llu voxels",
					sdf.GetLastFrameDirtyRegions(),
					static_cast<unsigned long long>(sdf.GetLastFrameDirtyVoxels()));

				auto& sdfgi = KRenderGlobal::SDFGI;
				if (sdfgi.IsReady())
				{
					ImGui::Separator();
					ImGui::TextUnformatted("GI Switcher & SDFGI (Screen Radiance Clipmap)");
					DrawGIMethodCombo();
					ImGui::Checkbox("Enable SDFGI", &sdfgi.GetEnable());
					if (KRenderGlobal::GIMethod != KRenderGlobal::SDF_GI)
					{
						const int giIdx = std::max(0, std::min(static_cast<int>(KRenderGlobal::GIMethod),
							static_cast<int>(sizeof(kGIMethodNames) / sizeof(kGIMethodNames[0])) - 1));
						ImGui::TextDisabled("Active GI: %s (switch to 'SDF GI' above to use)",
							kGIMethodNames[giIdx]);
					}
					if (KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI && sdfgi.GetEnable())
					{
						const char* giDebugNames[] = {
							"Off",
							"Indirect Diffuse (giMask)",
							"Denoised Irradiance",
							"Raw Trace",
							"CacheMiss Mask",
							"Radiance Slice",
							"Radiance Valid Mask"
						};
						int giDbg = static_cast<int>(sdfgi.GetDebugView());
						if (ImGui::Combo("GI Debug View", &giDbg, giDebugNames, static_cast<int>(KSDFGI::DV_COUNT)))
						{
							sdfgi.GetDebugView() = static_cast<uint32_t>(giDbg);
						}

						if (sdfgi.GetDebugView() == KSDFGI::DV_RADIANCE_SLICE ||
							sdfgi.GetDebugView() == KSDFGI::DV_VALID_SLICE)
						{
							int level = static_cast<int>(sdfgi.GetSliceLevel());
							const int maxLevel = static_cast<int>(sdf.GetGrid().GetLevelCount()) - 1;
							if (ImGui::SliderInt("GI Slice Level", &level, 0, maxLevel))
							{
								sdfgi.GetSliceLevel() = static_cast<uint32_t>(level);
							}
							const char* axisNames[] = { "X (YZ plane)", "Y (XZ plane)", "Z (XY plane)" };
							int axis = static_cast<int>(sdfgi.GetSliceAxis());
							if (ImGui::Combo("GI Slice Axis", &axis, axisNames, 3))
							{
								sdfgi.GetSliceAxis() = static_cast<uint32_t>(axis);
							}
							ImGui::SliderFloat("GI Slice Position", &sdfgi.GetSlicePosition(), 0.0f, 1.0f);
						}

						int rays = static_cast<int>(sdfgi.GetRaysPerPixel());
						if (ImGui::SliderInt("GI Rays/Pixel", &rays, 1, 8))
						{
							sdfgi.GetRaysPerPixel() = static_cast<uint32_t>(rays);
						}
						int giSteps = static_cast<int>(sdfgi.GetMaxTraceSteps());
						if (ImGui::SliderInt("GI Max Steps", &giSteps, 16, 128))
						{
							sdfgi.GetMaxTraceSteps() = static_cast<uint32_t>(giSteps);
						}
						int atrous = static_cast<int>(sdfgi.GetAtrousPasses());
						if (ImGui::SliderInt("A-Trous Passes", &atrous, 0, 4))
						{
							sdfgi.GetAtrousPasses() = static_cast<uint32_t>(atrous);
						}
						int stride = static_cast<int>(sdfgi.GetInjectStride());
						if (ImGui::SliderInt("Inject Stride", &stride, 1, 2))
						{
							sdfgi.GetInjectStride() = static_cast<uint32_t>(stride);
						}
						bool bounceIBL = sdfgi.GetBounceDiffuseIBL();
						if (ImGui::Checkbox("Bounce Diffuse IBL", &bounceIBL))
						{
							sdfgi.SetBounceDiffuseIBL(bounceIBL);
						}
						ImGui::SliderFloat("GI Intensity", &sdfgi.GetGIIntensity(), 0.0f, 4.0f);
						ImGui::SliderFloat("Sky Intensity", &sdfgi.GetSkyIntensity(), 0.0f, 2.0f);
						ImGui::SliderFloat("Normal Bias (voxels)", &sdfgi.GetNormalBiasVoxels(), 0.5f, 3.0f);
						ImGui::SliderFloat("Temporal Alpha", &sdfgi.GetTemporalAlpha(), 0.02f, 1.0f);
						ImGui::SliderFloat("Radiance Blend", &sdfgi.GetRadianceTemporalAlpha(), 0.1f, 1.0f);

						if (ImGui::Button("Clear Radiance Cache"))
						{
							sdfgi.RequestFullRadianceClear();
						}
						ImGui::Text("Radiance Clipmap: %.2f MiB | Scratch: %.2f MiB | InvBoxes: %u",
							static_cast<double>(sdfgi.GetRadianceGPUMemoryBytes()) / (1024.0 * 1024.0),
							static_cast<double>(sdfgi.GetScratchGPUMemoryBytes()) / (1024.0 * 1024.0),
							sdfgi.GetLastFrameInvalidatedBoxes());
					}
				}
			}
			ImGui::End();
		}

		if (m_SettingMenuEnable[HIZ_OC])
		{
			ImGui::Begin(SettingMenuName[HIZ_OC], nullptr, ImGuiWindowFlags_AlwaysAutoResize);

			ImGui::Checkbox("Enable", &KRenderGlobal::HiZOcclusion.GetEnable());
			ImGui::Checkbox("DebugDraw", &KRenderGlobal::HiZOcclusion.GetDebugDrawEnable());

			ImGui::End();
		}

		if (m_SettingMenuEnable[HARDWARE_OC])
		{
			ImGui::Begin(SettingMenuName[HARDWARE_OC], nullptr, ImGuiWindowFlags_AlwaysAutoResize);

			ImGui::Checkbox("Enable", &KRenderGlobal::OcclusionBox.GetEnable());
			ImGui::SliderFloat("DepthBiasConstant", &KRenderGlobal::OcclusionBox.GetDepthBiasConstant(), -5.0f, 5.0f);
			ImGui::SliderFloat("DepthBiasSlope", &KRenderGlobal::OcclusionBox.GetDepthBiasSlope(), -5.0f, 5.0f);
			ImGui::SliderFloat("Instance Size", &KRenderGlobal::OcclusionBox.GetInstanceGroupSize(), 10.0f, 100000.0f);
		
			ImGui::End();
		}

		if (m_SettingMenuEnable[VOLUMETIRIC_FOG])
		{
			ImGui::Begin(SettingMenuName[VOLUMETIRIC_FOG], nullptr, ImGuiWindowFlags_AlwaysAutoResize);

			ImGui::Checkbox("Enable", &KRenderGlobal::VolumetricFog.GetEnable());
			ImGui::SliderFloat("Start", &KRenderGlobal::VolumetricFog.GetStart(), 1.0f, 5000.0f);
			ImGui::SliderFloat("Depth", &KRenderGlobal::VolumetricFog.GetDepth(), 1.0f, 5000.0f);
			ImGui::SliderFloat("Anisotropy", &KRenderGlobal::VolumetricFog.GetAnisotropy(), 0.0f, 1.0f);
			ImGui::SliderFloat("Density", &KRenderGlobal::VolumetricFog.GetDensity(), 0.0f, 1.0f);

			ImGui::End();
		}

		if (m_SettingMenuEnable[VIRTUAL_GEOMETRY])
		{
			ImGui::Checkbox("UseMeshPipeline", &KRenderGlobal::VirtualGeometryManager.GetUseMeshPipeline());
			ImGui::Checkbox("UseDoubleOcclusion", &KRenderGlobal::VirtualGeometryManager.GetUseDoubleOcclusion());
			ImGui::Checkbox("UsePersistentCull", &KRenderGlobal::VirtualGeometryManager.GetUsePersistentCull());
			ImGui::Checkbox("UseConeCull", &KRenderGlobal::VirtualGeometryManager.GetUseConeCull());
		}

		if (m_SettingMenuEnable[VIRTUAL_TEXTURE])
		{
			ImGui::Checkbox("FeedbackDebug", &KRenderGlobal::VirtualTextureManager.GetFeedbackDebugDrawEnable());
			ImGui::Checkbox("PhysicalDraw", &KRenderGlobal::VirtualTextureManager.GetPhysicalDrawEnable());
			ImGui::Checkbox("GPUProcessFeedback", &KRenderGlobal::VirtualTextureManager.GetGPUProcessFeedback());
			ImGui::Checkbox("EnableStandaloneFeedbackPass", &KRenderGlobal::VirtualTextureManager.GetEnableStandaloneFeedbackPass());
		}
	}
	ImGui::PopStyleColor(1);
}
