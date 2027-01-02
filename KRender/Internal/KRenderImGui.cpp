#include "KRenderImGui.h"
#include "KRenderGlobal.h"
#include "KBase/Interface/IKJson.h"
#include "KBase/Interface/IKLog.h"
#include "Internal/Vulkan/KVulkanGlobal.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "Product/Shaders/taa/resolve_config.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#endif

namespace
{
	template <std::size_t Count>
	std::array<const char*, Count> MakeComboLabels(std::initializer_list<std::pair<std::size_t, const char*>> labels)
	{
		std::array<const char*, Count> result{};
		for (const auto& label : labels) result[label.first] = label.second;
		return result;
	}

	constexpr int kConfigVersion = 2;

	constexpr const char* kCategoryNames[KRenderImGui::CATEGORY_COUNT] =
	{
		"View",
		"Lighting",
		"GI",
		"Effects",
		"Scene",
		"System"
	};

	constexpr const char* kGIMethodNames[KRenderGlobal::GI_METHOD_COUNT] =
	{
		"None (Off)",
		"SDF GI",
		"Clipmap VCT GI",
		"SVO GI"
	};

	constexpr const char* kGIMethodShortNames[KRenderGlobal::GI_METHOD_COUNT] =
	{
		"Off",
		"SDF GI",
		"Clipmap",
		"SVO"
	};

	constexpr const char* kUIScaleLabels[] =
	{
		"Auto",
		"1.0x",
		"1.15x",
		"1.3x",
		"1.5x",
		"1.75x"
	};

	constexpr float kUIScaleValues[] =
	{
		0.0f,
		1.0f,
		1.15f,
		1.3f,
		1.5f,
		1.75f
	};

	struct PanelDescriptor
	{
		KRenderImGui::PanelId id;
		const char* configKey;
		const char* title;
		KRenderImGui::Category category;
		const char* keywords;
	};

	constexpr PanelDescriptor kPanels[KRenderImGui::PANEL_COUNT] =
	{
		{ KRenderImGui::PANEL_LIGHTS,           "Lights",            "Lights & Local Shadows",    KRenderImGui::CAT_LIGHTING, "light sun directional point spot area shadow tile tiled 2.5d heatmap clustered wireframe fallback" },
		{ KRenderImGui::PANEL_SKY,              "Sky",               "Sky & Atmosphere",          KRenderImGui::CAT_LIGHTING, "sky skybox cubemap equirect panorama hdri sixface atmosphere sun time of day tod sunset night stars moon aerial perspective ibl cloud volumetric cumulus cirrus anvil mackerel seed random warp chaos" },
		{ KRenderImGui::PANEL_CSM,              "CSM",               "Cascaded Shadow Map (CSM)", KRenderImGui::CAT_LIGHTING, "csm cascade shadow map depth bias slope fix scene texel minimize draw" },
		{ KRenderImGui::PANEL_VOLUMETRIC_FOG,   "VolumetricFog",     "Volumetric Fog",            KRenderImGui::CAT_LIGHTING, "fog volumetric atmosphere start depth anisotropy density scattering" },
		{ KRenderImGui::PANEL_GLOBAL_SDF,       "GlobalSDF",         "Global SDF",                KRenderImGui::CAT_GI,       "sdf global clipmap preset quality precision leak resolution voxel level range extent mesh flood seed iteration slice trace brick bake rebuild" },
		{ KRenderImGui::PANEL_SDF_GI,           "SDFGI",             "SDF GI",                    KRenderImGui::CAT_GI,       "sdfgi radiance clipmap gi trace atrous inject stride ibl sky temporal bias" },
		{ KRenderImGui::PANEL_CLIPMAP_GI,       "ClipmapGI",         "Clipmap VCT GI",            KRenderImGui::CAT_GI,       "clipmap vct voxel gi wireframe bias debug update voxelize light" },
		{ KRenderImGui::PANEL_SVO_GI,           "SVOGI",             "SVO GI",                    KRenderImGui::CAT_GI,       "svo octree sparse voxel gi raytest wireframe light" },
		{ KRenderImGui::PANEL_REFLECTION,       "Reflection",        "Reflection (SSR / RTR)",    KRenderImGui::CAT_EFFECTS,  "ssr rtr hybrid reflection mirror vndf atrous reuse quality sunvis hit" },
		{ KRenderImGui::PANEL_RTAO,             "RTAO",              "RTAO",                      KRenderImGui::CAT_EFFECTS,  "rtao ambient occlusion ray length strength power samples distance attenuate" },
		{ KRenderImGui::PANEL_TAA,              "TAA",               "TAA",                       KRenderImGui::CAT_EFFECTS,  "taa temporal antialiasing variance gamma weight history motion reactive" },
		{ KRenderImGui::PANEL_DOF,              "DOF",               "Depth of Field (DOF)",      KRenderImGui::CAT_EFFECTS,  "dof depth of field bokeh coc fstop focal focus autofocus tilemax bracketed" },
		{ KRenderImGui::PANEL_HDR,              "HDR",               "HDR & Tone Mapping",        KRenderImGui::CAT_EFFECTS,  "hdr tonemap aces agx reinhard pbr neutral exposure ev auto rcas sharpen srgb dither split" },
		{ KRenderImGui::PANEL_VIRTUAL_GEOMETRY, "VirtualGeometry",   "Virtual Geometry",          KRenderImGui::CAT_SCENE,    "virtual geometry nanite mesh pipeline double occlusion persistent cone cull" },
		{ KRenderImGui::PANEL_VIRTUAL_TEXTURE,  "VirtualTexture",    "Virtual Texture",           KRenderImGui::CAT_SCENE,    "virtual texture vt feedback physical draw gpu standalone pass" },
		{ KRenderImGui::PANEL_HIZ_OC,           "HiZOcclusion",      "HiZ Occlusion",             KRenderImGui::CAT_SCENE,    "hiz occlusion culling debug draw" },
		{ KRenderImGui::PANEL_HARDWARE_OC,      "HardwareOcclusion", "Hardware Occlusion",        KRenderImGui::CAT_SCENE,    "hardware occlusion box depth bias slope instance size" },
		{ KRenderImGui::PANEL_LOD_GPU_SCENE,    "LODGPUScene",       "LOD & GPU Scene",           KRenderImGui::CAT_SCENE,    "lod gpu scene auto raster megabuffer rebuild static mesh triangles" },
		{ KRenderImGui::PANEL_PIPELINE,         "Pipeline",          "Pipeline & Threading",      KRenderImGui::CAT_SYSTEM,   "pipeline async compute rhi immediate peeling multithread count thread" },
		{ KRenderImGui::PANEL_VULKAN,           "Vulkan",            "Vulkan Backend",            KRenderImGui::CAT_SYSTEM,   "vulkan descriptor buffer hash update" },
		{ KRenderImGui::PANEL_UI_OPTIONS,       "UIOptions",         "UI Options",                KRenderImGui::CAT_SYSTEM,   "ui scale font hud stats layout reset popout" }
	};

	std::string ToLowerASCII(const char* text)
	{
		std::string out;
		if (!text) return out;
		out.reserve(std::strlen(text));
		for (const char* p = text; *p; ++p)
		{
			out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
		}
		return out;
	}

	bool MatchesSearch(const PanelDescriptor& panel, const char* query)
	{
		if (!query || !query[0]) return true;
		const std::string needle = ToLowerASCII(query);
		return ToLowerASCII(panel.title).find(needle) != std::string::npos ||
			ToLowerASCII(kCategoryNames[panel.category]).find(needle) != std::string::npos ||
			ToLowerASCII(panel.keywords).find(needle) != std::string::npos;
	}

	int GetClampedGIMethod()
	{
		int giMethod = static_cast<int>(KRenderGlobal::GIMethod);
		if (giMethod < 0 || giMethod >= static_cast<int>(KRenderGlobal::GI_METHOD_COUNT))
		{
			giMethod = static_cast<int>(KRenderGlobal::SDF_GI);
		}
		return giMethod;
	}

	void HelpTooltip(const char* tip)
	{
		if (tip && tip[0] && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
		{
			ImGui::SetTooltip("%s", tip);
		}
	}

	void HelpTextWrapped(const char* fmt, ...)
	{
		va_list args;
		va_start(args, fmt);
		ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		ImGui::TextWrappedV(fmt, args);
		ImGui::PopStyleColor();
		va_end(args);
	}

	bool BeginPropertyGrid(const char* id)
	{
		if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoSavedSettings))
		{
			return false;
		}
		ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch, 0.44f);
		ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.56f);
		return true;
	}

	void EndPropertyGrid()
	{
		ImGui::EndTable();
	}

	void BeginPropertyRow(const char* label, const char* tooltip = nullptr)
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(label);
		HelpTooltip(tooltip);
		ImGui::TableNextColumn();
		ImGui::SetNextItemWidth(-1.0f);
	}

	bool PropertyCheckbox(const char* label, bool* value, const char* tooltip = nullptr)
	{
		const bool changed = ImGui::Checkbox(label, value);
		HelpTooltip(tooltip);
		return changed;
	}

	void DrawGIMethodCombo(const char* label = "GI Method")
	{
		int giMethod = GetClampedGIMethod();
		if (ImGui::Combo(label, &giMethod, kGIMethodNames, static_cast<int>(KRenderGlobal::GI_METHOD_COUNT)))
		{
			KRenderGlobal::GIMethod = static_cast<KRenderGlobal::EGIMethod>(giMethod);
		}
	}

	enum class ESkyBrowseTarget : int
	{
		None = 0,
		Cubemap,
		Equirect,
		AutoMatchSixFace,
		SixFaceSlot
	};

	struct AsyncSkyFileDialog
	{
		struct State
		{
			std::mutex mutex;
			std::atomic<bool> active{ false };
			std::atomic<bool> cancelled{ false };
			bool hasResult = false;
			ESkyBrowseTarget target = ESkyBrowseTarget::None;
			uint32_t faceSlot = 0;
			std::string resultPath;
		};

		std::shared_ptr<State> state = std::make_shared<State>();
		std::thread worker;

		~AsyncSkyFileDialog()
		{
			Shutdown();
		}

		bool IsActive() const { return state && state->active.load(std::memory_order_acquire); }

		void Launch(ESkyBrowseTarget reqTarget, uint32_t reqFaceSlot, const wchar_t* filter, size_t filterCharCount)
		{
#ifdef _WIN32
			if (KRenderGlobal::MainWindow && KRenderGlobal::MainWindow->GetType() == RENDER_WINDOW_HEADLESS)
			{
				return;
			}
			if (!state)
			{
				state = std::make_shared<State>();
			}
			bool expected = false;
			if (!state->active.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
			{
				return;
			}
			if (worker.joinable())
			{
				worker.join();
			}
			state->cancelled.store(false, std::memory_order_release);
			std::vector<wchar_t> filterCopy(filter, filter + filterCharCount);
			// Capture shared_ptr<State> by value so detached shutdown never triggers use-after-free
			std::shared_ptr<State> sharedState = state;
			worker = std::thread([sharedState, reqTarget, reqFaceSlot, filterCopy = std::move(filterCopy)]()
			{
				// Run GetOpenFileNameW off the Render Thread with hwndOwner = nullptr to avoid Win32 cross-thread
				// SendMessage deadlock against the Game Thread blocked in m_FrameSync.Sync().
				std::vector<wchar_t> fileBuf(32768, L'\0');
				OPENFILENAMEW ofn = {};
				ofn.lStructSize = sizeof(ofn);
				ofn.hwndOwner = nullptr;
				ofn.lpstrFilter = filterCopy.data();
				ofn.lpstrFile = fileBuf.data();
				ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
				ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
				if (GetOpenFileNameW(&ofn) && !sharedState->cancelled.load(std::memory_order_acquire))
				{
					const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, fileBuf.data(), -1, nullptr, 0, nullptr, nullptr);
					if (utf8Len > 1)
					{
						std::string utf8Path(static_cast<size_t>(utf8Len - 1), '\0');
						WideCharToMultiByte(CP_UTF8, 0, fileBuf.data(), -1, &utf8Path[0], utf8Len, nullptr, nullptr);
						std::lock_guard<std::mutex> lock(sharedState->mutex);
						if (!sharedState->cancelled.load(std::memory_order_acquire))
						{
							sharedState->target = reqTarget;
							sharedState->faceSlot = reqFaceSlot;
							sharedState->resultPath = std::move(utf8Path);
							sharedState->hasResult = true;
						}
					}
				}
				sharedState->active.store(false, std::memory_order_release);
			});
#else
			(void)reqTarget;
			(void)reqFaceSlot;
			(void)filter;
			(void)filterCharCount;
#endif
		}

		bool TryConsume(ESkyBrowseTarget& outTarget, uint32_t& outFaceSlot, std::string& outPath)
		{
			if (!state) return false;
			std::lock_guard<std::mutex> lock(state->mutex);
			if (!state->hasResult) return false;
			outTarget = state->target;
			outFaceSlot = state->faceSlot;
			outPath = std::move(state->resultPath);
			state->hasResult = false;
			state->target = ESkyBrowseTarget::None;
			state->faceSlot = 0;
			return true;
		}

		void Shutdown()
		{
			if (state)
			{
				state->cancelled.store(true, std::memory_order_release);
			}
			if (worker.joinable())
			{
				if (!state || !state->active.load(std::memory_order_acquire))
				{
					worker.join();
				}
				else
				{
					worker.detach();
				}
			}
			if (state)
			{
				std::lock_guard<std::mutex> lock(state->mutex);
				state->hasResult = false;
				state->resultPath.clear();
			}
		}
	};

	AsyncSkyFileDialog g_SkyFileDialog;

	std::string TruncatePathTailUtf8(const std::string& s, size_t maxBytes)
	{
		if (s.size() <= maxBytes || maxBytes <= 4)
		{
			return s;
		}
		size_t start = s.size() - (maxBytes - 3);
		// Advance past any UTF-8 continuation bytes (10xxxxxx) so we never split a multi-byte codepoint
		while (start < s.size() && (static_cast<unsigned char>(s[start]) & 0xC0u) == 0x80u)
		{
			++start;
		}
		return "..." + s.substr(start);
	}

	void DrawDeferredDebugMenuItems()
	{
		const DeferredRenderDebug current = KRenderGlobal::DeferredRenderer.GetDebugOption();
		if (ImGui::MenuItem("Final (Off)", nullptr, current == DRD_NONE))
		{
			KRenderGlobal::DeferredRenderer.SetDebugOption(DRD_NONE);
		}
		ImGui::Separator();

		struct RangeGroup
		{
			const char* label;
			int begin;
			int end;
		};
		static const RangeGroup kGroups[] =
		{
			{ "GBuffer",              DRD_ALBEDO,              DRD_EMISSIVE },
			{ "IBL",                  DRD_IBL_DIFFUSE,         DRD_IBL },
			{ "Direct Lighting",      DRD_DIRECTLIGHT_DIFFUSE, DRD_DIRECTLIGHT },
			{ "BRDF Terms",           DRD_NOV,                 DRD_KD },
			{ "Composition & Motion", DRD_DIRECT,              DRD_MOTION }
		};

		for (const auto& group : kGroups)
		{
			if (ImGui::BeginMenu(group.label))
			{
				for (int i = group.begin; i <= group.end && i < DRD_COUNT; ++i)
				{
					const bool selected = static_cast<int>(current) == i;
					if (ImGui::MenuItem(GDeferredRenderDebugDescription[i].name, nullptr, selected))
					{
						KRenderGlobal::DeferredRenderer.SetDebugOption(static_cast<DeferredRenderDebug>(i));
					}
				}
				ImGui::EndMenu();
			}
		}
	}

	void DrawDeferredDebugCombo(const char* label = "##debug_buffer")
	{
		const DeferredRenderDebug current = KRenderGlobal::DeferredRenderer.GetDebugOption();
		const char* currentText = (current == DRD_NONE) ? "Final" : GDeferredRenderDebugDescription[current].name;
		if (ImGui::BeginCombo(label, currentText, ImGuiComboFlags_HeightLarge))
		{
			struct RangeGroup
			{
				const char* label;
				int begin;
				int end;
			};
			static const RangeGroup kGroups[] =
			{
				{ "GBuffer",              DRD_ALBEDO,              DRD_EMISSIVE },
				{ "IBL",                  DRD_IBL_DIFFUSE,         DRD_IBL },
				{ "Direct Lighting",      DRD_DIRECTLIGHT_DIFFUSE, DRD_DIRECTLIGHT },
				{ "BRDF Terms",           DRD_NOV,                 DRD_KD },
				{ "Composition & Motion", DRD_DIRECT,              DRD_MOTION }
			};

			if (ImGui::Selectable("Final (Off)", current == DRD_NONE))
			{
				KRenderGlobal::DeferredRenderer.SetDebugOption(DRD_NONE);
			}
			for (const auto& group : kGroups)
			{
				ImGui::SeparatorText(group.label);
				for (int i = group.begin; i <= group.end && i < DRD_COUNT; ++i)
				{
					const bool selected = static_cast<int>(current) == i;
					if (ImGui::Selectable(GDeferredRenderDebugDescription[i].name, selected))
					{
						KRenderGlobal::DeferredRenderer.SetDebugOption(static_cast<DeferredRenderDebug>(i));
					}
					if (selected)
					{
						ImGui::SetItemDefaultFocus();
					}
				}
			}
			ImGui::EndCombo();
		}
	}

	std::vector<std::string> CollectActiveDiagnostics()
	{
		std::vector<std::string> active;
		const DeferredRenderDebug drd = KRenderGlobal::DeferredRenderer.GetDebugOption();
		if (drd != DRD_NONE)
		{
			active.push_back(std::string("Buffer: ") + GDeferredRenderDebugDescription[drd].name);
		}
		if (KRenderGlobal::GlobalSDFClipmap.GetDebugView() != 0)
		{
			static const char* names[] = { "Off", "Slice", "Normal", "Hit Level", "Steps", "Depth Err", "Seed Slice" };
			const uint32_t dv = KRenderGlobal::GlobalSDFClipmap.GetDebugView();
			active.push_back(std::string("SDF: ") + (dv < 7u ? names[dv] : "Debug"));
		}
		if (KRenderGlobal::SDFGI.GetDebugView() != 0)
		{
			static const char* names[] = { "Off", "Indirect", "Irradiance", "Raw Trace", "CacheMiss", "Rad Slice", "Valid Mask" };
			const uint32_t dv = KRenderGlobal::SDFGI.GetDebugView();
			active.push_back(std::string("SDF GI: ") + (dv < 7u ? names[dv] : "Debug"));
		}
		if (KRenderGlobal::ScreenSpaceReflection.GetDebugView() != REFLECTION_DEBUG_ID_NONE)
		{
			static const char* names[] = { "None", "Backend", "Confidence", "HitT", "RayPDF", "RawLi", "RTSunVis" };
			const int dv = KRenderGlobal::ScreenSpaceReflection.GetDebugView();
			active.push_back(std::string("Refl: ") + (dv >= 0 && dv < 7 ? names[dv] : "Debug"));
		}
		if (KRenderGlobal::ScreenSpaceReflection.GetForceMirror())
		{
			active.push_back("Override: All Mirror");
		}
		if (KRenderGlobal::ScreenSpaceReflection.GetForceSSRMiss())
		{
			active.push_back("Override: Force SSR Miss");
		}
		if (KRenderGlobal::ScreenSpaceReflection.GetRTUnshadowed())
		{
			active.push_back("Override: RT Unshadowed");
		}
		if (KRenderGlobal::StaticMeshLODOverride != -1)
		{
			char lodBuf[32];
			std::snprintf(lodBuf, sizeof(lodBuf), "Override: LOD%d", KRenderGlobal::StaticMeshLODOverride);
			active.push_back(lodBuf);
		}
		if (KRenderGlobal::TemporalAntiAliasing.GetDebugView() != TAA_DEBUG_FINAL)
		{
			static const char* names[] = { "Final", "Motion", "Hist UV", "Depth Err", "Rejection", "Reactive", "Weight", "Hist Len" };
			const int dv = KRenderGlobal::TemporalAntiAliasing.GetDebugView();
			active.push_back(std::string("TAA: ") + (dv >= 0 && dv < 8 ? names[dv] : "Debug"));
		}
		if (KRenderGlobal::DepthOfField.GetDebugView() != DOF_DEBUG_FINAL)
		{
			static const char* names[] = { "Final", "Optical CoC", "Full Radius", "Work Radius", "Signed CoC", "Near CoC", "Near Weight", "Near Alpha", "Near Result", "Base", "Tile CoC" };
			const int dv = KRenderGlobal::DepthOfField.GetDebugView();
			active.push_back(std::string("DOF: ") + (dv >= 0 && dv < 11 ? names[dv] : "Debug"));
		}
		if (KRenderGlobal::HDRPostProcess.GetDebugView() != 0)
		{
			static const char* names[] = { "Final", "Split A/B", "Clipped", "Exposure" };
			const int dv = KRenderGlobal::HDRPostProcess.GetDebugView();
			active.push_back(std::string("HDR: ") + (dv >= 0 && dv < 4 ? names[dv] : "Debug"));
		}
		return active;
	}

	void ResetAllDebugViewsAndOverrides()
	{
		KRenderGlobal::DeferredRenderer.SetDebugOption(DRD_NONE);
		KRenderGlobal::GlobalSDFClipmap.GetDebugView() = 0;
		KRenderGlobal::SDFGI.GetDebugView() = 0;
		KRenderGlobal::ScreenSpaceReflection.GetDebugView() = REFLECTION_DEBUG_ID_NONE;
		KRenderGlobal::ScreenSpaceReflection.GetForceMirror() = false;
		KRenderGlobal::ScreenSpaceReflection.GetForceSSRMiss() = false;
		KRenderGlobal::ScreenSpaceReflection.GetRTUnshadowed() = false;
		KRenderGlobal::StaticMeshLODOverride = -1;
		KRenderGlobal::TemporalAntiAliasing.GetDebugView() = TAA_DEBUG_FINAL;
		KRenderGlobal::DepthOfField.GetDebugView() = DOF_DEBUG_FINAL;
		KRenderGlobal::HDRPostProcess.GetDebugView() = 0;
	}

	void DrawToggleButton(const char* label, bool* active, const ImVec4& activeColor)
	{
		const bool wasActive = *active;
		if (wasActive)
		{
			ImGui::PushStyleColor(ImGuiCol_Button, activeColor);
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(activeColor.x * 1.15f, activeColor.y * 1.15f, activeColor.z * 1.15f, 1.0f));
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(activeColor.x * 0.9f, activeColor.y * 0.9f, activeColor.z * 0.9f, 1.0f));
		}
		if (ImGui::Button(label))
		{
			*active = !*active;
		}
		if (wasActive)
		{
			ImGui::PopStyleColor(3);
		}
	}

	void DrawMenuToggleButton(const char* label, bool* active, const ImVec4& activeColor)
	{
		const ImGuiStyle& style = ImGui::GetStyle();
		const float padY = std::max(1.0f, style.FramePadding.y - 2.0f);
		const float btnHeight = ImGui::GetTextLineHeight() + padY * 2.0f;
		const float barHeight = ImGui::GetWindowHeight();
		const float startY = ImGui::GetCursorPosY();
		ImGui::SetCursorPosY(startY + std::max(0.0f, (barHeight - btnHeight) * 0.5f - startY));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x + 2.0f, padY));
		DrawToggleButton(label, active, activeColor);
		ImGui::PopStyleVar();
		ImGui::SetCursorPosY(startY);
	}

	void DrawStatusPillText(const char* text, const ImVec4& color)
	{
		ImGui::TextColored(color, "[%s]", text);
	}

	void ClampCurrentWindowToViewport(float menuHeight)
	{
		const ImGuiIO& io = ImGui::GetIO();
		if (io.DisplaySize.x < 320.0f || io.DisplaySize.y < 200.0f) return;

		const ImVec2 pos = ImGui::GetWindowPos();
		const ImVec2 size = ImGui::GetWindowSize();
		float newX = pos.x;
		float newY = pos.y;
		const float minVisibleX = std::min(80.0f, size.x * 0.5f);
		if (pos.x > io.DisplaySize.x - minVisibleX) newX = io.DisplaySize.x - minVisibleX;
		if (pos.x + size.x < minVisibleX) newX = minVisibleX - size.x;
		if (pos.y < menuHeight) newY = menuHeight;
		if (pos.y > io.DisplaySize.y - 24.0f) newY = io.DisplaySize.y - 24.0f;

		if (newX != pos.x || newY != pos.y)
		{
			ImGui::SetWindowPos(ImVec2(newX, newY), ImGuiCond_Always);
		}
	}

	void DrawDrawStatsContent(const KRenderStatistics& statistics, bool includeFrameLine, bool includeStageTree)
	{
		if (includeFrameLine)
		{
			ImGui::Text("FPS: %.1f  |  Frame: %.2f ms", statistics.frame.fps, statistics.frame.frametime);
		}
		if (statistics.draw.valid)
		{
			const auto& total = statistics.draw.total;
			ImGui::Text("Draws: %llu  |  Prims: %llu  |  Tris: %llu",
				static_cast<unsigned long long>(total.drawCalls),
				static_cast<unsigned long long>(total.primitives),
				static_cast<unsigned long long>(total.triangles));
			if (includeStageTree && !statistics.draw.stages.empty() && ImGui::TreeNode("Direct Draws by Stage"))
			{
				for (const auto& stage : statistics.draw.stages)
				{
					const auto& counts = stage.counts;
					ImGui::Text("%s: %llu draws, %llu prims, %llu tris",
						stage.name.c_str(),
						static_cast<unsigned long long>(counts.drawCalls),
						static_cast<unsigned long long>(counts.primitives),
						static_cast<unsigned long long>(counts.triangles));
				}
				ImGui::TreePop();
			}
		}
	}
}

KRenderImGui GRenderImGui;

KRenderImGui::KRenderImGui()
{
	LoadDefaults();
}

KRenderImGui::~KRenderImGui()
{
}

void KRenderImGui::LoadDefaults()
{
	m_PanelOpen = !KRenderGlobal::InEditor;
	m_PanelCollapsed = false;
	m_ShowStatsHUD = false;
	m_RequestResetLayout = false;
	m_ActiveTab = CAT_VIEW;
	m_RequestSwitchTab = -1;
	m_UIScaleMode = 0;
	m_LastInspectorLeft = 860.0f;
	m_LastInspectorWidth = 410.0f;
	memset(m_PopoutOpen, 0, sizeof(m_PopoutOpen));
	memset(m_SectionOpen, 0, sizeof(m_SectionOpen));
	memset(m_HasSavedSectionOpen, 0, sizeof(m_HasSavedSectionOpen));
	memset(m_ForceExpand, 0, sizeof(m_ForceExpand));
	memset(m_ForceCollapse, 0, sizeof(m_ForceCollapse));
	memset(m_SearchBuffer, 0, sizeof(m_SearchBuffer));
	m_LastSearchQuery.clear();
	memset(m_SkyCubePathBuffer, 0, sizeof(m_SkyCubePathBuffer));
	m_LastSyncedSkyCubePath.clear();
	memset(m_SkyEquirectPathBuffer, 0, sizeof(m_SkyEquirectPathBuffer));
	m_LastSyncedSkyEquirectPath.clear();
}

void KRenderImGui::Open()
{
	LoadDefaults();

	IKJsonDocumentPtr jsonDoc = GetJsonDocument();
	IKDataStreamPtr fileStream = GetDataStream(IT_FILEHANDLE);
	if (fileStream->Open(ConfigFile, IM_READ))
	{
		if (jsonDoc->ParseFromDataStream(fileStream))
		{
			const bool isV2 = jsonDoc->HasMember("ConfigVersion") &&
				jsonDoc->GetMember("ConfigVersion")->IsInt() &&
				jsonDoc->GetMember("ConfigVersion")->GetInt() >= kConfigVersion;

			if (isV2)
			{
				if (jsonDoc->HasMember("PanelOpen") && jsonDoc->GetMember("PanelOpen")->IsBool())
				{
					m_PanelOpen = jsonDoc->GetMember("PanelOpen")->GetBool();
				}
				if (jsonDoc->HasMember("ShowStatsHUD") && jsonDoc->GetMember("ShowStatsHUD")->IsBool())
				{
					m_ShowStatsHUD = jsonDoc->GetMember("ShowStatsHUD")->GetBool();
				}
				if (jsonDoc->HasMember("ActiveTab") && jsonDoc->GetMember("ActiveTab")->IsInt())
				{
					const int tab = jsonDoc->GetMember("ActiveTab")->GetInt();
					m_ActiveTab = std::max(0, std::min(static_cast<int>(CATEGORY_COUNT) - 1, tab));
					m_RequestSwitchTab = m_ActiveTab;
				}
				if (jsonDoc->HasMember("UIScaleMode") && jsonDoc->GetMember("UIScaleMode")->IsInt())
				{
					const int scale = jsonDoc->GetMember("UIScaleMode")->GetInt();
					const int maxScale = static_cast<int>(sizeof(kUIScaleValues) / sizeof(kUIScaleValues[0])) - 1;
					m_UIScaleMode = std::max(0, std::min(maxScale, scale));
				}
				if (jsonDoc->HasMember("Popouts") && jsonDoc->GetMember("Popouts")->IsObject())
				{
					IKJsonValuePtr popouts = jsonDoc->GetMember("Popouts");
					for (int i = 0; i < PANEL_COUNT; ++i)
					{
						const char* key = kPanels[i].configKey;
						if (popouts->HasMember(key) && popouts->GetMember(key)->IsBool())
						{
							m_PopoutOpen[i] = popouts->GetMember(key)->GetBool();
						}
					}
				}
				if (jsonDoc->HasMember("SectionsOpen") && jsonDoc->GetMember("SectionsOpen")->IsObject())
				{
					IKJsonValuePtr sections = jsonDoc->GetMember("SectionsOpen");
					for (int i = 0; i < PANEL_COUNT; ++i)
					{
						const char* key = kPanels[i].configKey;
						if (sections->HasMember(key) && sections->GetMember(key)->IsBool())
						{
							m_SectionOpen[i] = sections->GetMember(key)->GetBool();
							m_HasSavedSectionOpen[i] = true;
						}
					}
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
	root->AddMember("ConfigVersion", jsonDoc->CreateInt(kConfigVersion));
	root->AddMember("PanelOpen", jsonDoc->CreateBool(m_PanelOpen));
	root->AddMember("ShowStatsHUD", jsonDoc->CreateBool(m_ShowStatsHUD));
	root->AddMember("ActiveTab", jsonDoc->CreateInt(m_ActiveTab));
	root->AddMember("UIScaleMode", jsonDoc->CreateInt(m_UIScaleMode));

	IKJsonValuePtr popouts = jsonDoc->CreateObject();
	IKJsonValuePtr sections = jsonDoc->CreateObject();
	for (int i = 0; i < PANEL_COUNT; ++i)
	{
		popouts->AddMember(kPanels[i].configKey, jsonDoc->CreateBool(m_PopoutOpen[i]));
		if (m_HasSavedSectionOpen[i])
		{
			sections->AddMember(kPanels[i].configKey, jsonDoc->CreateBool(m_SectionOpen[i]));
		}
	}
	root->AddMember("Popouts", popouts);
	root->AddMember("SectionsOpen", sections);
	jsonDoc->SaveAsFile(ConfigFile);
	g_SkyFileDialog.Shutdown();
}

bool KRenderImGui::WantCaptureInput() const
{
	const ImGuiIO& io = ImGui::GetIO();
	return io.WantCaptureMouse || io.WantCaptureKeyboard || io.WantTextInput;
}

bool KRenderImGui::WantCaptureMouse() const
{
	return ImGui::GetIO().WantCaptureMouse;
}

bool KRenderImGui::WantCaptureTextInput() const
{
	return ImGui::GetIO().WantTextInput;
}

float KRenderImGui::GetLogicalUIScale() const
{
	const ImGuiIO& io = ImGui::GetIO();
	if (m_UIScaleMode > 0 && m_UIScaleMode < static_cast<int>(sizeof(kUIScaleValues) / sizeof(kUIScaleValues[0])))
	{
		return kUIScaleValues[m_UIScaleMode];
	}
	const float autoScale = io.DisplaySize.y > 0.0f ? (io.DisplaySize.y / 1080.0f) : 1.0f;
	return std::max(1.0f, std::min(1.75f, autoScale));
}

void KRenderImGui::ApplyFontScale()
{
	ImGuiIO& io = ImGui::GetIO();
	const float userScale = GetLogicalUIScale();
	float bakedSize = 16.0f;
	if (io.Fonts && !io.Fonts->Fonts.empty() && io.Fonts->Fonts[0]->FontSize > 0.0f)
	{
		bakedSize = io.Fonts->Fonts[0]->FontSize;
	}
	io.FontGlobalScale = (16.0f * userScale) / bakedSize;
}

void KRenderImGui::HandleHotkeys()
{
	const ImGuiIO& io = ImGui::GetIO();
	if (io.WantTextInput) return;

	if (ImGui::IsKeyPressed(ImGuiKey_F1, false))
	{
		m_PanelOpen = !m_PanelOpen;
	}
	if (!KRenderGlobal::InEditor && ImGui::IsKeyPressed(ImGuiKey_F2, false))
	{
		m_ShowStatsHUD = !m_ShowStatsHUD;
	}
}

void KRenderImGui::SetCategoryExpanded(Category category, bool expanded)
{
	for (int i = 0; i < PANEL_COUNT; ++i)
	{
		if (kPanels[i].category != category) continue;
		if (expanded)
		{
			m_ForceExpand[i] = true;
			m_ForceCollapse[i] = false;
		}
		else
		{
			m_ForceCollapse[i] = true;
			m_ForceExpand[i] = false;
		}
	}
}

void KRenderImGui::CloseAllPopouts()
{
	memset(m_PopoutOpen, 0, sizeof(m_PopoutOpen));
}

void KRenderImGui::JumpToPanel(PanelId id)
{
	const int idx = static_cast<int>(id);
	m_PanelOpen = true;
	m_SearchBuffer[0] = '\0';
	m_LastSearchQuery.clear();
	m_RequestSwitchTab = static_cast<int>(kPanels[idx].category);
	m_ForceExpand[idx] = true;
	m_ForceCollapse[idx] = false;
}

bool KRenderImGui::GetPanelEnabled(PanelId id, bool& hasState) const
{
	hasState = true;
	switch (id)
	{
	case PANEL_LIGHTS:         return KRenderGlobal::LightManager.IsInitialized();
	case PANEL_SKY:            return KRenderGlobal::SkyBox.IsInitialized();
	case PANEL_CSM:            return KRenderGlobal::CascadedShadowMap.GetEnable();
	case PANEL_VOLUMETRIC_FOG: return KRenderGlobal::VolumetricFog.GetEnable();
	case PANEL_GLOBAL_SDF:     return KRenderGlobal::GlobalSDFClipmap.GetEnable();
	case PANEL_SDF_GI:         return KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI && KRenderGlobal::SDFGI.GetEnable();
	case PANEL_CLIPMAP_GI:     return KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI && KRenderGlobal::ClipmapVoxilzer.GetEnable();
	case PANEL_SVO_GI:         return KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI && KRenderGlobal::Voxilzer.GetEnable();
	case PANEL_REFLECTION:     return KRenderGlobal::ScreenSpaceReflection.GetEnable();
	case PANEL_RTAO:           return KRenderGlobal::RTAO.GetEnable();
	case PANEL_TAA:            return KRenderGlobal::TemporalAntiAliasing.GetEnable();
	case PANEL_DOF:            return KRenderGlobal::DepthOfField.GetEnable();
	case PANEL_HDR:            return KRenderGlobal::HDRPostProcess.GetEnable();
	case PANEL_HIZ_OC:         return KRenderGlobal::HiZOcclusion.GetEnable();
	case PANEL_HARDWARE_OC:    return KRenderGlobal::OcclusionBox.GetEnable();
	case PANEL_LOD_GPU_SCENE:  return KRenderGlobal::EnableGPUScene;
	default:
		hasState = false;
		return false;
	}
}

const char* KRenderImGui::GetPanelStatusBadge(PanelId id, bool& highlight) const
{
	highlight = false;
	switch (id)
	{
	case PANEL_SKY:
		highlight = (KRenderGlobal::SkyBox.GetSkyMode() == SKY_MODE_ATMOSPHERE);
		return highlight ? "ATMO" : "SKYBOX";
	case PANEL_SDF_GI:
		if (KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI)
		{
			highlight = KRenderGlobal::SDFGI.GetEnable();
			return highlight ? "ACTIVE" : "OFF";
		}
		return "IDLE";
	case PANEL_CLIPMAP_GI:
		if (KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI)
		{
			highlight = KRenderGlobal::ClipmapVoxilzer.GetEnable();
			return highlight ? "ACTIVE" : "OFF";
		}
		return "IDLE";
	case PANEL_SVO_GI:
		if (KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI)
		{
			highlight = KRenderGlobal::Voxilzer.GetEnable();
			return highlight ? "ACTIVE" : "OFF";
		}
		return "IDLE";
	case PANEL_LOD_GPU_SCENE:
		highlight = KRenderGlobal::EnableGPUScene;
		return highlight ? "GPU" : "CPU";
	default:
		break;
	}

	bool hasState = false;
	const bool enabled = GetPanelEnabled(id, hasState);
	if (!hasState) return nullptr;
	highlight = enabled;
	return enabled ? "ON" : "OFF";
}

void KRenderImGui::DrawMainMenuBar(const KRenderStatistics& statistics)
{
	if (!ImGui::BeginMainMenuBar()) return;

	const std::vector<std::string> diagnostics = CollectActiveDiagnostics();
	const bool hasDiagnostics = !diagnostics.empty();

	if (KRenderGlobal::InEditor)
	{
		if (ImGui::BeginMenu("Render Debug"))
		{
			ImGui::MenuItem("Inspector Panel", "F1", &m_PanelOpen);
			ImGui::Separator();
			if (ImGui::BeginMenu("Debug Buffer"))
			{
				DrawDeferredDebugMenuItems();
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("GI Method"))
			{
				const int currentGI = GetClampedGIMethod();
				for (int i = 0; i < static_cast<int>(KRenderGlobal::GI_METHOD_COUNT); ++i)
				{
					if (ImGui::MenuItem(kGIMethodNames[i], nullptr, currentGI == i))
					{
						KRenderGlobal::GIMethod = static_cast<KRenderGlobal::EGIMethod>(i);
					}
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Panels"))
			{
				for (int cat = CAT_LIGHTING; cat < CATEGORY_COUNT; ++cat)
				{
					if (ImGui::BeginMenu(kCategoryNames[cat]))
					{
						for (int i = 0; i < PANEL_COUNT; ++i)
						{
							if (kPanels[i].category == cat)
							{
								ImGui::MenuItem(kPanels[i].title, nullptr, &m_PopoutOpen[i]);
							}
						}
						ImGui::EndMenu();
					}
				}
				ImGui::Separator();
				if (ImGui::MenuItem("Close All Pop-outs")) CloseAllPopouts();
				ImGui::EndMenu();
			}
			if (hasDiagnostics)
			{
				ImGui::Separator();
				if (ImGui::MenuItem("Reset All Debug Views")) ResetAllDebugViewsAndOverrides();
			}
			ImGui::EndMenu();
		}
		ImGui::EndMainMenuBar();
		return;
	}

	DrawMenuToggleButton("Inspector [F1]", &m_PanelOpen, ImVec4(0.20f, 0.45f, 0.72f, 0.95f));
	ImGui::SameLine(0.0f, 6.0f);

	if (ImGui::BeginMenu("Panels"))
	{
		for (int cat = CAT_LIGHTING; cat < CATEGORY_COUNT; ++cat)
		{
			if (ImGui::BeginMenu(kCategoryNames[cat]))
			{
				for (int i = 0; i < PANEL_COUNT; ++i)
				{
					if (kPanels[i].category != cat) continue;
					const PanelId id = static_cast<PanelId>(i);
					bool highlight = false;
					const char* badge = GetPanelStatusBadge(id, highlight);
					char shortcut[32] = {};
					if (m_PopoutOpen[i])
					{
						std::snprintf(shortcut, sizeof(shortcut), "  popped");
					}
					else if (badge)
					{
						std::snprintf(shortcut, sizeof(shortcut), "  %s", badge);
					}
					if (ImGui::MenuItem(kPanels[i].title, shortcut[0] ? shortcut : nullptr))
					{
						JumpToPanel(id);
					}
				}
				ImGui::EndMenu();
			}
		}
		ImGui::Separator();
		if (ImGui::BeginMenu("Pop out window..."))
		{
			for (int cat = CAT_LIGHTING; cat < CATEGORY_COUNT; ++cat)
			{
				if (ImGui::BeginMenu(kCategoryNames[cat]))
				{
					for (int i = 0; i < PANEL_COUNT; ++i)
					{
						if (kPanels[i].category == cat)
						{
							ImGui::MenuItem(kPanels[i].title, nullptr, &m_PopoutOpen[i]);
						}
					}
					ImGui::EndMenu();
				}
			}
			ImGui::EndMenu();
		}
		if (ImGui::MenuItem("Close All Pop-outs")) CloseAllPopouts();
		if (ImGui::MenuItem("Reset Panel Layout")) m_RequestResetLayout = true;
		ImGui::EndMenu();
	}

	char viewLabel[96];
	if (diagnostics.empty())
	{
		std::snprintf(viewLabel, sizeof(viewLabel), "View: Final");
	}
	else if (diagnostics.size() == 1)
	{
		std::snprintf(viewLabel, sizeof(viewLabel), "View: %s", diagnostics[0].c_str());
	}
	else
	{
		std::snprintf(viewLabel, sizeof(viewLabel), "View: %zu Active", diagnostics.size());
	}

	if (hasDiagnostics)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.28f, 1.0f));
	}
	if (ImGui::BeginMenu(viewLabel))
	{
		if (hasDiagnostics) ImGui::PopStyleColor();
		if (hasDiagnostics)
		{
			ImGui::SeparatorText("Active Diagnostics / Overrides");
			for (const std::string& item : diagnostics)
			{
				ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.30f, 1.0f), "  %s", item.c_str());
			}
			if (ImGui::MenuItem("Reset All Views & Overrides"))
			{
				ResetAllDebugViewsAndOverrides();
			}
			ImGui::SeparatorText("Buffer View");
		}
		DrawDeferredDebugMenuItems();
		ImGui::EndMenu();
	}
	else if (hasDiagnostics)
	{
		ImGui::PopStyleColor();
	}

	const int giIdx = GetClampedGIMethod();
	char giLabel[64];
	std::snprintf(giLabel, sizeof(giLabel), "GI: %s", kGIMethodShortNames[giIdx]);
	if (ImGui::BeginMenu(giLabel))
	{
		for (int i = 0; i < static_cast<int>(KRenderGlobal::GI_METHOD_COUNT); ++i)
		{
			if (ImGui::MenuItem(kGIMethodNames[i], nullptr, giIdx == i))
			{
				KRenderGlobal::GIMethod = static_cast<KRenderGlobal::EGIMethod>(i);
			}
		}
		ImGui::Separator();
		if (ImGui::MenuItem("Open GI Settings"))
		{
			m_PanelOpen = true;
			m_SearchBuffer[0] = '\0';
			m_LastSearchQuery.clear();
			m_RequestSwitchTab = CAT_GI;
		}
		ImGui::EndMenu();
	}

	ImGui::SameLine(0.0f, 6.0f);
	DrawMenuToggleButton("HUD [F2]", &m_ShowStatsHUD, ImVec4(0.20f, 0.45f, 0.72f, 0.95f));

	if (hasDiagnostics)
	{
		ImGui::SameLine(0.0f, 6.0f);
		const ImGuiStyle& style = ImGui::GetStyle();
		const float padY = std::max(1.0f, style.FramePadding.y - 2.0f);
		const float btnHeight = ImGui::GetTextLineHeight() + padY * 2.0f;
		const float barHeight = ImGui::GetWindowHeight();
		const float startY = ImGui::GetCursorPosY();
		ImGui::SetCursorPosY(startY + std::max(0.0f, (barHeight - btnHeight) * 0.5f - startY));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x + 2.0f, padY));
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.42f, 0.10f, 0.92f));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.88f, 0.52f, 0.14f, 1.0f));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.65f, 0.35f, 0.08f, 1.0f));
		if (ImGui::Button("Reset All"))
		{
			ResetAllDebugViewsAndOverrides();
		}
		ImGui::PopStyleColor(3);
		ImGui::PopStyleVar();
		ImGui::SetCursorPosY(startY);
	}

	char statsText[128];
	if (statistics.draw.valid)
	{
		std::snprintf(statsText, sizeof(statsText), "%.1f fps | %.2f ms | %llu draws",
			statistics.frame.fps,
			statistics.frame.frametime,
			static_cast<unsigned long long>(statistics.draw.total.drawCalls));
	}
	else
	{
		std::snprintf(statsText, sizeof(statsText), "%.1f fps | %.2f ms",
			statistics.frame.fps,
			statistics.frame.frametime);
	}

	const float textWidth = ImGui::CalcTextSize(statsText).x;
	const float targetX = ImGui::GetWindowWidth() - textWidth - 14.0f;
	if (targetX > ImGui::GetCursorPosX() + 12.0f)
	{
		ImGui::SetCursorPosX(targetX);
		ImGui::TextColored(ImVec4(0.76f, 0.84f, 0.94f, 0.95f), "%s", statsText);
	}

	ImGui::EndMainMenuBar();
}

void KRenderImGui::DrawStatsHUD(const KRenderStatistics& statistics)
{
	if (KRenderGlobal::InEditor || !m_ShowStatsHUD) return;

	const ImGuiIO& io = ImGui::GetIO();
	const float menuHeight = ImGui::GetFrameHeight();
	// Restore saved imgui.ini position across launches/resizes; only reset on explicit Reset Layout.
	const ImGuiCond cond = m_RequestResetLayout ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
	ImGui::SetNextWindowPos(ImVec2(10.0f, io.DisplaySize.y - 10.0f), cond, ImVec2(0.0f, 1.0f));
	ImGui::SetNextWindowBgAlpha(0.84f);
	if (ImGui::Begin("Stats HUD", &m_ShowStatsHUD, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing))
	{
		ClampCurrentWindowToViewport(menuHeight);
		DrawDrawStatsContent(statistics, true, true);
	}
	ImGui::End();
}

void KRenderImGui::DrawDiagnosticBanner()
{
	const std::vector<std::string> diagnostics = CollectActiveDiagnostics();
	if (diagnostics.empty()) return;

	std::string summary;
	for (size_t i = 0; i < diagnostics.size(); ++i)
	{
		if (i > 0) summary += ", ";
		summary += diagnostics[i];
	}

	ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.32f, 0.20f, 0.05f, 0.80f));
	ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.85f, 0.58f, 0.16f, 0.90f));
	if (ImGui::BeginChild("ActiveDebugBanner", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoScrollbar))
	{
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.82f, 0.34f, 1.0f));
		ImGui::TextWrapped("%s", summary.c_str());
		ImGui::PopStyleColor();
		if (ImGui::SmallButton("Reset All Views & Overrides"))
		{
			ResetAllDebugViewsAndOverrides();
		}
	}
	ImGui::EndChild();
	ImGui::PopStyleColor(2);
	ImGui::Spacing();
}

void KRenderImGui::DrawInspector(const KRenderStatistics& statistics)
{
	if (!m_PanelOpen) return;

	const ImGuiIO& io = ImGui::GetIO();
	const float menuHeight = ImGui::GetFrameHeight();
	const float uiScale = GetLogicalUIScale();
	const float defaultWidth = std::max(360.0f, std::min(410.0f * std::min(uiScale, 1.35f), io.DisplaySize.x * 0.38f));
	const float maxAutoHeight = std::min(io.DisplaySize.y - menuHeight - 16.0f, 820.0f * std::min(uiScale, 1.25f));
	const float defaultHeight = std::max(260.0f, maxAutoHeight);

	// Always honor saved imgui.ini position/size across launches and resizes; only reset on explicit Reset Layout.
	if (m_RequestResetLayout)
	{
		ImGui::SetNextWindowPos(ImVec2(std::max(8.0f, io.DisplaySize.x - defaultWidth - 10.0f), menuHeight + 8.0f), ImGuiCond_Always);
		ImGui::SetNextWindowSize(ImVec2(defaultWidth, KRenderGlobal::InEditor ? std::min(defaultHeight, 760.0f) : defaultHeight), ImGuiCond_Always);
	}
	else
	{
		ImGui::SetNextWindowPos(ImVec2(std::max(8.0f, io.DisplaySize.x - defaultWidth - 10.0f), menuHeight + 8.0f), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize(ImVec2(defaultWidth, defaultHeight), ImGuiCond_FirstUseEver);
	}

	const float maxWinH = std::max(160.0f, io.DisplaySize.y - menuHeight - 8.0f);
	const float minWinH = std::min(220.0f, maxWinH);
	ImGui::SetNextWindowSizeConstraints(
		ImVec2(320.0f, minWinH),
		ImVec2(std::max(420.0f, io.DisplaySize.x * 0.72f), maxWinH));
	ImGui::SetNextWindowBgAlpha(0.92f);

	const bool expanded = ImGui::Begin("Render Inspector", &m_PanelOpen);
	ClampCurrentWindowToViewport(menuHeight);
	m_PanelCollapsed = ImGui::IsWindowCollapsed();
	if (expanded)
	{
		m_LastInspectorLeft = ImGui::GetWindowPos().x;
		m_LastInspectorWidth = ImGui::GetWindowSize().x;

		// Search bar
		const float clearWidth = ImGui::CalcTextSize("X").x + ImGui::GetStyle().FramePadding.x * 2.0f + 6.0f;
		const bool hasSearch = m_SearchBuffer[0] != '\0';
		ImGui::SetNextItemWidth(hasSearch ? -(clearWidth + ImGui::GetStyle().ItemSpacing.x) : -1.0f);
		ImGui::InputTextWithHint("##inspector_search", "Filter settings (e.g. sdf, bias, mirror, taa)...", m_SearchBuffer, sizeof(m_SearchBuffer));
		if (hasSearch)
		{
			ImGui::SameLine();
			if (ImGui::Button("X##clear_search", ImVec2(clearWidth, 0.0f)))
			{
				m_SearchBuffer[0] = '\0';
			}
		}

		ImGui::Spacing();

	// Reserve footer space for active diagnostic banner so tabs/controls never jump vertically.
		const std::vector<std::string> diagnostics = CollectActiveDiagnostics();
		const bool showFooter = !diagnostics.empty();
		float footerReserve = 0.0f;
		if (showFooter)
		{
			std::string summary;
			for (size_t i = 0; i < diagnostics.size(); ++i)
			{
				if (i > 0) summary += ", ";
				summary += diagnostics[i];
			}
			const float wrapW = std::max(120.0f, ImGui::GetContentRegionAvail().x - ImGui::GetStyle().WindowPadding.x * 2.0f - 4.0f);
			const float textH = ImGui::CalcTextSize(summary.c_str(), nullptr, false, wrapW).y;
			footerReserve = textH + ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().WindowPadding.y * 2.0f + 8.0f;
		}

		if (m_SearchBuffer[0] != '\0')
		{
			if (ImGui::BeginChild("BodyArea", ImVec2(0.0f, -footerReserve), ImGuiChildFlags_None))
			{
				DrawSearchResults();
			}
			ImGui::EndChild();
		}
		else
		{
			m_LastSearchQuery.clear();
			if (ImGui::BeginTabBar("InspectorTabs", ImGuiTabBarFlags_FittingPolicyResizeDown))
			{
				for (int cat = 0; cat < CATEGORY_COUNT; ++cat)
				{
					ImGuiTabItemFlags flags = ImGuiTabItemFlags_None;
					if (m_RequestSwitchTab == cat)
					{
						flags |= ImGuiTabItemFlags_SetSelected;
					}
					if (ImGui::BeginTabItem(kCategoryNames[cat], nullptr, flags))
					{
						m_ActiveTab = cat;
						ImGui::Spacing();
						ImGui::BeginChild("TabContent", ImVec2(0.0f, -footerReserve), ImGuiChildFlags_None);
						if (cat == CAT_VIEW)
						{
							DrawOverviewTab(statistics);
						}
						else
						{
							DrawCategoryTab(static_cast<Category>(cat));
						}
						ImGui::EndChild();
						ImGui::EndTabItem();
					}
				}
				m_RequestSwitchTab = -1;
				ImGui::EndTabBar();
			}
		}

		if (showFooter)
		{
			ImGui::Spacing();
			DrawDiagnosticBanner();
		}
	}
	ImGui::End();
}

void KRenderImGui::DrawOverviewTab(const KRenderStatistics& statistics)
{
	ImGui::SeparatorText("Output & GI");
	if (BeginPropertyGrid("OverviewOutput"))
	{
		BeginPropertyRow("Debug Buffer", "Inspect GBuffer, lighting, BRDF terms, or motion vectors.");
		DrawDeferredDebugCombo("##overview_debug_buffer");

		BeginPropertyRow("GI Method", "Choose the active global illumination backend.");
		DrawGIMethodCombo("##overview_gi_method");

		BeginPropertyRow("Sky Mode", "Switch between multi-source Skybox and physical Sky Atmosphere.");
		{
			static const char* kSkyModes[] = { "Skybox", "Sky Atmosphere" };
			int skyMode = static_cast<int>(KRenderGlobal::SkyBox.GetSkyMode());
			if (ImGui::Combo("##overview_sky_mode", &skyMode, kSkyModes, 2))
			{
				KRenderGlobal::SkyBox.SetSkyMode(static_cast<ESkyMode>(skyMode));
			}
		}
		EndPropertyGrid();
	}

	ImGui::Spacing();

	// Uniform 3x3 grid of common debug buffer pills
	struct QuickView { const char* label; DeferredRenderDebug mode; };
	static const QuickView kQuickViews[] =
	{
		{ "Final",    DRD_NONE },
		{ "Albedo",   DRD_ALBEDO },
		{ "Normal",   DRD_NORMAL },
		{ "Rough",    DRD_ROUGHNESS },
		{ "Metal",    DRD_METAL },
		{ "AO",       DRD_AO },
		{ "Direct",   DRD_DIRECT },
		{ "Indirect", DRD_INDIRECT },
		{ "Motion",   DRD_MOTION }
	};
	const DeferredRenderDebug currentView = KRenderGlobal::DeferredRenderer.GetDebugOption();
	if (ImGui::BeginTable("QuickViewPills", 3, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings))
	{
		for (size_t i = 0; i < sizeof(kQuickViews) / sizeof(kQuickViews[0]); ++i)
		{
			if (i % 3 == 0) ImGui::TableNextRow();
			ImGui::TableNextColumn();
			const bool selected = (currentView == kQuickViews[i].mode);
			if (selected)
			{
				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.48f, 0.78f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.56f, 0.88f, 1.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.16f, 0.40f, 0.68f, 1.0f));
			}
			if (ImGui::Button(kQuickViews[i].label, ImVec2(-1.0f, 0.0f)))
			{
				KRenderGlobal::DeferredRenderer.SetDebugOption(kQuickViews[i].mode);
			}
			if (selected) ImGui::PopStyleColor(3);
		}
		ImGui::EndTable();
	}

	ImGui::Spacing();
	ImGui::SeparatorText("Quick Toggles");
	if (ImGui::BeginTable("QuickToggles", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoSavedSettings))
	{
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::Checkbox("CSM", &KRenderGlobal::CascadedShadowMap.GetEnable());
		ImGui::TableNextColumn();
		{
			bool localShadows = KRenderGlobal::LightManager.GetEnableLocalShadows();
			if (ImGui::Checkbox("Local Shadows", &localShadows))
			{
				KRenderGlobal::LightManager.SetEnableLocalShadows(localShadows);
			}
		}

		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		bool& reflEnable = KRenderGlobal::ScreenSpaceReflection.GetEnable();
		if (ImGui::Checkbox("Reflection", &reflEnable) && reflEnable &&
			KRenderGlobal::ScreenSpaceReflection.GetReflectionMode() == KScreenSpaceReflection::REFLECTION_MODE_DISABLED)
		{
			KRenderGlobal::ScreenSpaceReflection.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
		}
		ImGui::TableNextColumn();
		ImGui::Checkbox("RTAO", &KRenderGlobal::RTAO.GetEnable());

		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::Checkbox("Volumetric Fog", &KRenderGlobal::VolumetricFog.GetEnable());
		ImGui::TableNextColumn();
		ImGui::Checkbox("TAA", &KRenderGlobal::TemporalAntiAliasing.GetEnable());

		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::Checkbox("DOF", &KRenderGlobal::DepthOfField.GetEnable());
		ImGui::TableNextColumn();
		ImGui::Checkbox("HDR", &KRenderGlobal::HDRPostProcess.GetEnable());

		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::Checkbox("HiZ OC", &KRenderGlobal::HiZOcclusion.GetEnable());
		ImGui::TableNextColumn();
		ImGui::Checkbox("Hardware OC", &KRenderGlobal::OcclusionBox.GetEnable());

		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::Checkbox("GPU Scene", &KRenderGlobal::EnableGPUScene);
		ImGui::TableNextColumn();
		ImGui::Checkbox("Async Compute", &KRenderGlobal::EnableAsyncCompute);

		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::Checkbox("Global SDF", &KRenderGlobal::GlobalSDFClipmap.GetEnable());
		ImGui::TableNextColumn();
		{
			bool useTiled = KRenderGlobal::DeferredRenderer.GetUseTiledDeferred();
			if (ImGui::Checkbox("Tiled 2.5D", &useTiled))
			{
				KRenderGlobal::DeferredRenderer.SetUseTiledDeferred(useTiled);
			}
		}

		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		{
			bool clustered = KRenderGlobal::LightManager.GetEnableClusteredCulling();
			if (ImGui::Checkbox("Clustered Light", &clustered))
			{
				KRenderGlobal::LightManager.SetEnableClusteredCulling(clustered);
			}
		}
		ImGui::TableNextColumn();
		{
			bool heatmapOn = (KRenderGlobal::DeferredRenderer.GetDebugOption() == DRD_LIGHT_HEATMAP);
			if (ImGui::Checkbox("Light Heatmap", &heatmapOn))
			{
				KRenderGlobal::DeferredRenderer.SetDebugOption(heatmapOn ? DRD_LIGHT_HEATMAP : DRD_NONE);
			}
		}

		ImGui::EndTable();
	}

	ImGui::Spacing();
	ImGui::SeparatorText("Frame Statistics");
	if (m_ShowStatsHUD && !KRenderGlobal::InEditor)
	{
		HelpTextWrapped("Detailed draw breakdown open in Stats HUD [F2].");
		DrawDrawStatsContent(statistics, false, false);
	}
	else
	{
		DrawDrawStatsContent(statistics, false, true);
	}
}

void KRenderImGui::DrawCategoryTab(Category category)
{
	if (category == CAT_GI)
	{
		ImGui::SeparatorText("Active GI Backend");
		ImGui::SetNextItemWidth(-1.0f);
		DrawGIMethodCombo("##gi_tab_method");
		ImGui::Spacing();
	}

	int sectionCount = 0;
	for (int i = 0; i < PANEL_COUNT; ++i)
	{
		if (kPanels[i].category == category) ++sectionCount;
	}
	if (sectionCount > 2)
	{
		if (ImGui::SmallButton("Expand All")) SetCategoryExpanded(category, true);
		ImGui::SameLine();
		if (ImGui::SmallButton("Collapse All")) SetCategoryExpanded(category, false);
		ImGui::Spacing();
	}

	for (int i = 0; i < PANEL_COUNT; ++i)
	{
		if (kPanels[i].category != category) continue;
		const PanelId id = static_cast<PanelId>(i);
		bool defaultOpen = false;
		if (category == CAT_LIGHTING && (id == PANEL_LIGHTS || id == PANEL_SKY)) defaultOpen = true;
		if (category == CAT_GI)
		{
			if (id == PANEL_GLOBAL_SDF) defaultOpen = true;
			if (id == PANEL_SDF_GI && KRenderGlobal::GIMethod == KRenderGlobal::SDF_GI) defaultOpen = true;
			if (id == PANEL_CLIPMAP_GI && KRenderGlobal::GIMethod == KRenderGlobal::CLIPMAP_GI) defaultOpen = true;
			if (id == PANEL_SVO_GI && KRenderGlobal::GIMethod == KRenderGlobal::SVO_GI) defaultOpen = true;
		}
		if (category == CAT_EFFECTS && id == PANEL_REFLECTION) defaultOpen = true;
		if (category == CAT_SCENE && id == PANEL_LOD_GPU_SCENE) defaultOpen = true;
		if (category == CAT_SYSTEM) defaultOpen = true;

		DrawPanelSection(id, defaultOpen, false);
	}
}

void KRenderImGui::DrawSearchResults()
{
	const std::string query(m_SearchBuffer);
	const bool queryChanged = (query != m_LastSearchQuery);
	m_LastSearchQuery = query;

	std::vector<int> matched;
	for (int i = 0; i < PANEL_COUNT; ++i)
	{
		if (MatchesSearch(kPanels[i], m_SearchBuffer))
		{
			matched.push_back(i);
		}
	}

	if (queryChanged)
	{
		for (int idx : matched)
		{
			if (matched.size() <= 2)
			{
				m_ForceExpand[idx] = true;
				m_ForceCollapse[idx] = false;
			}
			else
			{
				m_ForceCollapse[idx] = true;
				m_ForceExpand[idx] = false;
			}
		}
	}

	ImGui::BeginChild("SearchResults", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
	if (matched.empty())
	{
		HelpTextWrapped("No settings match '%s'.", m_SearchBuffer);
		ImGui::EndChild();
		return;
	}

	ImGui::TextDisabled("%zu matching panel%s", matched.size(), matched.size() == 1 ? "" : "s");
	if (matched.size() > 1)
	{
		ImGui::SameLine();
		if (ImGui::SmallButton("Expand"))
		{
			for (int idx : matched) { m_ForceExpand[idx] = true; m_ForceCollapse[idx] = false; }
		}
		ImGui::SameLine();
		if (ImGui::SmallButton("Collapse"))
		{
			for (int idx : matched) { m_ForceCollapse[idx] = true; m_ForceExpand[idx] = false; }
		}
	}
	ImGui::Spacing();

	for (int idx : matched)
	{
		DrawPanelSection(static_cast<PanelId>(idx), matched.size() <= 2, true);
	}
	ImGui::EndChild();
}

void KRenderImGui::DrawPopoutButton(PanelId id)
{
	const int idx = static_cast<int>(id);
	const char* label = m_PopoutOpen[idx] ? "Dock##hdr_dock" : "Pop out##hdr_pop";
	if (ImGui::Button(label))
	{
		m_PopoutOpen[idx] = !m_PopoutOpen[idx];
	}
	HelpTooltip(m_PopoutOpen[idx] ? "Return panel to inspector" : "Pop out into floating window");
}

void KRenderImGui::DrawPanelSection(PanelId id, bool defaultOpen, bool showCategoryBadge)
{
	const int idx = static_cast<int>(id);
	const PanelDescriptor& desc = kPanels[idx];

	ImGui::PushID(idx);
	if (m_ForceExpand[idx])
	{
		ImGui::SetNextItemOpen(true, ImGuiCond_Always);
		m_ForceExpand[idx] = false;
	}
	else if (m_ForceCollapse[idx])
	{
		ImGui::SetNextItemOpen(false, ImGuiCond_Always);
		m_ForceCollapse[idx] = false;
	}
	else if (!showCategoryBadge && m_HasSavedSectionOpen[idx])
	{
		ImGui::SetNextItemOpen(m_SectionOpen[idx], ImGuiCond_Once);
	}

	ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_AllowOverlap;
	if (defaultOpen && !m_HasSavedSectionOpen[idx]) flags |= ImGuiTreeNodeFlags_DefaultOpen;

	char headerLabel[128];
	if (showCategoryBadge)
	{
		// Keep compact title in search results so the right-side status badge always fits.
		const char* shortTitle = (id == PANEL_CSM) ? "CSM" : ((id == PANEL_DOF) ? "DOF" : desc.title);
		std::snprintf(headerLabel, sizeof(headerLabel), "%s  [%s]", shortTitle, kCategoryNames[desc.category]);
	}
	else
	{
		std::snprintf(headerLabel, sizeof(headerLabel), "%s", desc.title);
	}

	const bool open = ImGui::CollapsingHeader(headerLabel, flags);
	if (!showCategoryBadge)
	{
		m_SectionOpen[idx] = open;
		m_HasSavedSectionOpen[idx] = true;
	}

	const ImVec2 headerMin = ImGui::GetItemRectMin();
	const ImVec2 headerMax = ImGui::GetItemRectMax();
	const float headerHeight = headerMax.y - headerMin.y;
	const float headerWidth = headerMax.x - headerMin.x;
	const ImVec2 afterHeaderPos = ImGui::GetCursorScreenPos();

	bool highlight = false;
	const char* badge = GetPanelStatusBadge(id, highlight);
	const char* popLabel = m_PopoutOpen[idx] ? "Dock" : "Pop out";
	const float textHeight = ImGui::GetTextLineHeight();
	const float popPadX = ImGui::GetStyle().FramePadding.x;
	const float popPadY = std::max(0.0f, (headerHeight - textHeight) * 0.5f - 3.0f);
	const float popWidth = ImGui::CalcTextSize(popLabel).x + popPadX * 2.0f;
	const float popHeight = textHeight + popPadY * 2.0f;
	const float titleWidth = ImGui::CalcTextSize(headerLabel).x + ImGui::GetFontSize() + 18.0f;
	const float badgeWidth = badge ? (ImGui::CalcTextSize(badge).x + ImGui::CalcTextSize("[]").x + 8.0f) : 0.0f;
	const float rightEdge = headerMax.x - 6.0f;

	if (badge && headerWidth > titleWidth + badgeWidth + popWidth + 12.0f)
	{
		ImGui::SetCursorScreenPos(ImVec2(rightEdge - popWidth - badgeWidth - 6.0f, headerMin.y + (headerHeight - textHeight) * 0.5f));
		DrawStatusPillText(badge, highlight ? ImVec4(0.38f, 0.90f, 0.52f, 1.0f) : ImVec4(0.58f, 0.62f, 0.68f, 0.90f));
	}
	ImGui::SetCursorScreenPos(ImVec2(rightEdge - popWidth, headerMin.y + std::max(0.0f, (headerHeight - popHeight) * 0.5f)));
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(popPadX, popPadY));
	DrawPopoutButton(id);
	ImGui::PopStyleVar();
	ImGui::SetCursorScreenPos(afterHeaderPos);

	if (open)
	{
		ImGui::Indent(6.0f);
		if (m_PopoutOpen[idx])
		{
			ImGui::TextDisabled("Open in floating window.");
			ImGui::SameLine();
			if (ImGui::SmallButton("Dock##body_dock"))
			{
				m_PopoutOpen[idx] = false;
			}
		}
		else
		{
			DrawPanelContents(id);
		}
		ImGui::Unindent(6.0f);
		ImGui::Spacing();
	}

	ImGui::PopID();
}

void KRenderImGui::DrawPopoutWindows()
{
	const ImGuiIO& io = ImGui::GetIO();
	const float menuHeight = ImGui::GetFrameHeight();
	const float uiScale = GetLogicalUIScale();
	const float popWidth = std::max(340.0f, std::min(400.0f * std::min(uiScale, 1.30f), io.DisplaySize.x * 0.36f));
	const float maxPopHeight = std::max(200.0f, io.DisplaySize.y - menuHeight - 32.0f);

	int openIndex = 0;
	for (int i = 0; i < PANEL_COUNT; ++i)
	{
		if (!m_PopoutOpen[i]) continue;

		const PanelDescriptor& desc = kPanels[i];
		const float stagger = static_cast<float>(openIndex % 5) * 26.0f;
		// Default placement (first time ever or Reset Layout) sits left of Render Inspector.
		const float rightAnchor = m_PanelOpen ? (m_LastInspectorLeft - 12.0f) : (io.DisplaySize.x - 12.0f);
		const float defaultX = std::max(12.0f, rightAnchor - popWidth - stagger);
		const float defaultY = std::min(io.DisplaySize.y - 120.0f, menuHeight + 8.0f + stagger);

		const ImGuiCond cond = m_RequestResetLayout ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
		ImGui::SetNextWindowPos(ImVec2(defaultX, defaultY), cond);
		ImGui::SetNextWindowSize(ImVec2(popWidth, 0.0f), cond);
		ImGui::SetNextWindowSizeConstraints(ImVec2(300.0f, 120.0f), ImVec2(std::max(520.0f, io.DisplaySize.x * 0.65f), maxPopHeight));
		ImGui::SetNextWindowBgAlpha(0.94f);

		char winTitle[128];
		std::snprintf(winTitle, sizeof(winTitle), "%s###Popout_%s", desc.title, desc.configKey);
		if (ImGui::Begin(winTitle, &m_PopoutOpen[i], ImGuiWindowFlags_None))
		{
			ClampCurrentWindowToViewport(menuHeight);
			ImGui::PushID(1000 + i);
			DrawPanelContents(static_cast<PanelId>(i));
			ImGui::PopID();
		}
		else
		{
			ClampCurrentWindowToViewport(menuHeight);
		}
		ImGui::End();
		++openIndex;
	}
}

void KRenderImGui::DrawPanelContents(PanelId id)
{
	switch (id)
	{
	case PANEL_LIGHTS:
	{
		const KLightStats& stats = KRenderGlobal::LightManager.GetStats();
		const bool hasSceneSun = KRenderGlobal::LightManager.HasSceneDirectionalLight();
		if (hasSceneSun)
		{
			ImGui::Text("Total: %u (Dir:%u Point:%u Spot:%u Area:%u)",
				stats.totalLights, stats.directionalCount, stats.pointCount, stats.spotCount, stats.areaCount);
		}
		else
		{
			ImGui::Text("Total: %u (Fallback Sun | Point:%u Spot:%u Area:%u)",
				stats.totalLights, stats.pointCount, stats.spotCount, stats.areaCount);
		}
		const uint32_t localLightCount = stats.pointCount + stats.spotCount + stats.areaCount;
		const bool tiledActive = KRenderGlobal::DeferredRenderer.WillUseTiledDeferred(true);
		char opaquePathBuf[64];
		if (tiledActive)
		{
			std::snprintf(opaquePathBuf, sizeof(opaquePathBuf), "Tiled 2.5D Compute (%ux%u)",
				KDeferredRenderer::TILED_TILE_SIZE_X, KDeferredRenderer::TILED_TILE_SIZE_Y);
		}
		else if (stats.clusteredActive)
		{
			std::snprintf(opaquePathBuf, sizeof(opaquePathBuf), "Clustered Fragment (%ux%ux%u)",
				KLightManager::CLUSTER_GRID_X, KLightManager::CLUSTER_GRID_Y, KLightManager::CLUSTER_GRID_Z);
		}
		else
		{
			std::snprintf(opaquePathBuf, sizeof(opaquePathBuf), "Linear Fragment");
		}
		const char* clusteredStatus = (localLightCount == 0u) ? "Idle (0 local)" : (stats.clusteredActive ? "ON" : "OFF");
		ImGui::Text("Opaque Path: %s", opaquePathBuf);
		ImGui::Text("Shadow Tiles: %u active / %u rendered | 3D Clustered: %s",
			stats.activeShadowTiles, stats.renderedShadowTiles, clusteredStatus);
		ImGui::Separator();

		char tiledLabel[64];
		std::snprintf(tiledLabel, sizeof(tiledLabel), "Tiled 2.5D Deferred (%ux%u)",
			KDeferredRenderer::TILED_TILE_SIZE_X, KDeferredRenderer::TILED_TILE_SIZE_Y);
		bool useTiled = KRenderGlobal::DeferredRenderer.GetUseTiledDeferred();
		if (PropertyCheckbox(tiledLabel, &useTiled, "Single-pass compute deferred shading with 32-bit 2.5D depth mask & type-bucketed LDS light lists."))
		{
			KRenderGlobal::DeferredRenderer.SetUseTiledDeferred(useTiled);
		}
		bool localShadows = KRenderGlobal::LightManager.GetEnableLocalShadows();
		if (PropertyCheckbox("Enable Local Shadows", &localShadows, "Render cached shadow maps for point and spot lights."))
		{
			KRenderGlobal::LightManager.SetEnableLocalShadows(localShadows);
		}
		bool clusteredCull = KRenderGlobal::LightManager.GetEnableClusteredCulling();
		if (PropertyCheckbox("3D Clustered (Translucent/GI)", &clusteredCull, "3D frustum clusters for transparent forward shading, SDFGI injection, and fragment fallback."))
		{
			KRenderGlobal::LightManager.SetEnableClusteredCulling(clusteredCull);
		}
		bool debugWire = KRenderGlobal::LightManager.GetEnableDebugDraw();
		if (PropertyCheckbox("Debug Wireframes", &debugWire, "Draw light volumes and frustums in the viewport."))
		{
			KRenderGlobal::LightManager.SetEnableDebugDraw(debugWire);
		}

		bool heatmapOn = (KRenderGlobal::DeferredRenderer.GetDebugOption() == DRD_LIGHT_HEATMAP);
		if (PropertyCheckbox("Light Count Heatmap", &heatmapOn, "Visualize active local lights per screen tile (or 3D cluster)."))
		{
			KRenderGlobal::DeferredRenderer.SetDebugOption(heatmapOn ? DRD_LIGHT_HEATMAP : DRD_NONE);
		}

		if (ImGui::Button("Invalidate Local Shadows"))
		{
			KRenderGlobal::LightManager.InvalidateLocalShadows();
		}

		if (!hasSceneSun)
		{
			ImGui::SeparatorText("Fallback Default Sun");
			glm::vec3 sunColor = KRenderGlobal::LightManager.GetDefaultSunColor();
			float sunIntensity = KRenderGlobal::LightManager.GetDefaultSunIntensity();
			bool colorChanged = false;
			bool intensityChanged = false;
			if (BeginPropertyGrid("FallbackSunGrid"))
			{
				BeginPropertyRow("Sun Color");
				colorChanged = ImGui::ColorEdit3("##sun_color", &sunColor.x);
				BeginPropertyRow("Sun Intensity");
				intensityChanged = ImGui::SliderFloat("##sun_intensity", &sunIntensity, 0.0f, 10.0f, "%.2f");
				EndPropertyGrid();
			}
			if (colorChanged)
			{
				KRenderGlobal::LightManager.SetDefaultSunColor(sunColor);
			}
			if (intensityChanged)
			{
				KRenderGlobal::LightManager.SetDefaultSunIntensity(sunIntensity);
			}
		}
		break;
	}

	case PANEL_SKY:
	{
		DrawSkyPanel();
		break;
	}

	case PANEL_CSM:
	{
		bool& enabled = KRenderGlobal::CascadedShadowMap.GetEnable();
		PropertyCheckbox("Enable", &enabled, "Toggle directional cascaded shadow maps.");
		ImGui::BeginDisabled(!enabled);
		if (BeginPropertyGrid("CSMGrid"))
		{
			for (int i = 0; i < 4; ++i)
			{
				char label[32];
				char id[32];
				std::snprintf(label, sizeof(label), "Depth Bias [%d]", i);
				std::snprintf(id, sizeof(id), "##csm_bias_%d", i);
				BeginPropertyRow(label, "Slope-scaled shadow depth bias for this cascade.");
				ImGui::SliderFloat(id, &KRenderGlobal::CascadedShadowMap.GetDepthBiasSlope(i), 0.0f, 8.0f, "%.2f");
			}
			EndPropertyGrid();
		}
		PropertyCheckbox("Fix to Scene", &KRenderGlobal::CascadedShadowMap.GetFixToScene(), "Align shadow bounds to the static scene box to reduce swimming.");
		PropertyCheckbox("Fix Texel", &KRenderGlobal::CascadedShadowMap.GetFixTexel(), "Snap shadow projection to texel increments to stabilize edges.");
		PropertyCheckbox("Minimize Draw", &KRenderGlobal::CascadedShadowMap.GetMinimizeShadowDraw(), "Skip casters that do not contribute to each cascade.");
		ImGui::EndDisabled();
		break;
	}

	case PANEL_VOLUMETRIC_FOG:
	{
		bool& enabled = KRenderGlobal::VolumetricFog.GetEnable();
		PropertyCheckbox("Enable", &enabled);
		ImGui::BeginDisabled(!enabled);
		if (BeginPropertyGrid("FogGrid"))
		{
			BeginPropertyRow("Start Distance");
			ImGui::SliderFloat("##fog_start", &KRenderGlobal::VolumetricFog.GetStart(), 1.0f, 5000.0f, "%.1f m", ImGuiSliderFlags_Logarithmic);
			BeginPropertyRow("Depth Range");
			ImGui::SliderFloat("##fog_depth", &KRenderGlobal::VolumetricFog.GetDepth(), 1.0f, 5000.0f, "%.1f m", ImGuiSliderFlags_Logarithmic);
			BeginPropertyRow("Anisotropy", "Forward vs isotropic Henyey-Greenstein scattering phase.");
			ImGui::SliderFloat("##fog_aniso", &KRenderGlobal::VolumetricFog.GetAnisotropy(), 0.0f, 1.0f, "%.2f");
			BeginPropertyRow("Density");
			ImGui::SliderFloat("##fog_density", &KRenderGlobal::VolumetricFog.GetDensity(), 0.0f, 1.0f, "%.3f");
			EndPropertyGrid();
		}
		ImGui::EndDisabled();
		break;
	}

	case PANEL_GLOBAL_SDF:
	{
		auto& sdf = KRenderGlobal::GlobalSDFClipmap;
		bool& enabled = sdf.GetEnable();
		PropertyCheckbox("Enable", &enabled);
		if (!sdf.IsReady())
		{
			HelpTextWrapped("Global SDF not ready.");
			break;
		}

		ImGui::BeginDisabled(!enabled);
		const bool usesFlood = sdf.UsesFloodBackend();
		const bool isPureFlood = (sdf.GetBuildMode() == KGlobalSDFBuildMode::GBufferFlood);

		ImGui::SeparatorText("Clipmap Quality & Range");
		{
			static KGlobalSDFClipmapConfig s_DraftCfg;
			static uint64_t s_SyncedRev = UINT64_MAX;
			static bool s_DraftInit = false;
			const KGlobalSDFClipmapConfig activeCfg = sdf.GetConfig();
			const uint64_t curRev = sdf.GetSDFResourceRevision();
			if (!s_DraftInit || s_SyncedRev != curRev)
			{
				s_DraftCfg = activeCfg;
				s_SyncedRev = curRev;
				s_DraftInit = true;
			}

			const bool structuralDirty =
				(s_DraftCfg.dimension != activeCfg.dimension) ||
				(s_DraftCfg.levelCount != activeCfg.levelCount) ||
				(s_DraftCfg.radDivisor != activeCfg.radDivisor) ||
				(std::abs(s_DraftCfg.truncationVoxels - activeCfg.truncationVoxels) > 1e-2f);

			if (BeginPropertyGrid("SDFClipmapPresetGrid"))
			{
				const char* presetNames[] = {
					"Performance (64^3 x 4)",
					"Balanced (128^3 x 4)",
					"High Precision (128^3 x 6)",
					"Ultra Precision (256^3 x 4)",
					"Extreme Anti-Leak (256^3 x 5)",
					"Custom"
				};
				BeginPropertyRow("Quality Preset", "Presets scale clipmap resolution, level count, and L0 voxel density to eliminate thin-wall GI light leaking.");
				const KGlobalSDFClipmapPreset matchedPreset = KGlobalSDFClipmap::MatchPreset(s_DraftCfg);
				int presetIdx = static_cast<int>(matchedPreset);
				if (ImGui::Combo("##sdf_preset", &presetIdx, presetNames, static_cast<int>(KGlobalSDFClipmapPreset::Count)))
				{
					if (presetIdx >= 0 && presetIdx < static_cast<int>(KGlobalSDFClipmapPreset::Custom))
					{
						const auto chosen = static_cast<KGlobalSDFClipmapPreset>(presetIdx);
						s_DraftCfg = KGlobalSDFClipmap::GetPresetConfig(chosen);
						s_DraftCfg.baseVoxelSize = activeCfg.baseVoxelSize;
						sdf.RequestPreset(chosen);
					}
				}

				BeginPropertyRow("Voxel Resolution", "3D clipmap texel resolution per cascade level (higher = sharper walls & wider L0 span).");
				const char* dimNames[] = { "64^3", "128^3", "256^3" };
				int dimIdx = (s_DraftCfg.dimension <= 64u) ? 0 : ((s_DraftCfg.dimension <= 128u) ? 1 : 2);
				if (ImGui::Combo("##sdf_dim", &dimIdx, dimNames, 3))
				{
					s_DraftCfg.dimension = (dimIdx == 0) ? 64u : ((dimIdx == 1) ? 128u : 256u);
					if (s_DraftCfg.dimension / s_DraftCfg.radDivisor < 8u)
					{
						s_DraftCfg.radDivisor = 2u;
					}
				}

				BeginPropertyRow("Clipmap Levels", "Number of nested 2x cascades (more levels extend max range without coarsening L0).");
				int levels = static_cast<int>(s_DraftCfg.levelCount);
				if (ImGui::SliderInt("##sdf_levels", &levels, 2, static_cast<int>(KGlobalSDFClipmap::MAX_LEVELS)))
				{
					s_DraftCfg.levelCount = static_cast<uint32_t>(levels);
				}

				BeginPropertyRow("Radiance Cache", "Directional 6-face radiance resolution relative to SDF voxel grid.");
				const char* radDivNames[] = { "1/2 SDF (Sharp Bounce)", "1/4 SDF (Lean VRAM)" };
				int radDivIdx = (s_DraftCfg.radDivisor >= 4u) ? 1 : 0;
				if (ImGui::Combo("##sdf_rad_div", &radDivIdx, radDivNames, 2))
				{
					s_DraftCfg.radDivisor = (radDivIdx == 1) ? 4u : 2u;
				}

				BeginPropertyRow("Truncation (vox)", "Signed distance narrow-band clamp in voxels.");
				ImGui::SliderFloat("##sdf_trunc", &s_DraftCfg.truncationVoxels, 2.0f, 12.0f, "%.1f");
				EndPropertyGrid();
			}

			bool rangeChanged = false;
			if (PropertyCheckbox("Auto-Fit Scene Bounds", &s_DraftCfg.autoAdaptToScene, "Automatically adapt L0 voxel size to scene AABB, scaled by Precision Scale."))
			{
				if (!s_DraftCfg.autoAdaptToScene)
				{
					s_DraftCfg.baseVoxelSize = sdf.GetGrid().GetBaseVoxelSize();
				}
				rangeChanged = true;
			}

			if (BeginPropertyGrid("SDFRangeGrid"))
			{
				if (s_DraftCfg.autoAdaptToScene)
				{
					BeginPropertyRow("Precision Scale", "Multiplier on auto-fit L0 voxel size. Lower values (e.g. 0.25x-0.50x) tighten walls and stop light leaks.");
					if (ImGui::SliderFloat("##sdf_auto_scale", &s_DraftCfg.autoVoxelScale, 0.10f, 2.00f, "%.2fx"))
					{
						rangeChanged = true;
					}
				}
				else
				{
					const float levelMult = static_cast<float>(1u << (std::max(1u, s_DraftCfg.levelCount) - 1u));
					const float dimF = static_cast<float>(s_DraftCfg.dimension);
					BeginPropertyRow("L0 Voxel Size", "Finest cascade world voxel size (smaller = tighter thin-wall occlusion).");
					if (ImGui::SliderFloat("##sdf_base_vox", &s_DraftCfg.baseVoxelSize, 0.02f, 20.0f, "%.3f", ImGuiSliderFlags_Logarithmic))
					{
						rangeChanged = true;
					}

					float totalRange = s_DraftCfg.baseVoxelSize * dimF * levelMult;
					const float minRange = 0.02f * dimF * levelMult;
					const float maxRange = 20.0f * dimF * levelMult;
					BeginPropertyRow("Max Clipmap Range", "Total world span covered by the coarsest cascade level (linked to L0 Voxel Size).");
					if (ImGui::SliderFloat("##sdf_total_range", &totalRange, minRange, maxRange, "%.1f", ImGuiSliderFlags_Logarithmic))
					{
						s_DraftCfg.baseVoxelSize = std::max(0.02f, std::min(20.0f, totalRange / std::max(1.0f, dimF * levelMult)));
						rangeChanged = true;
					}
				}
				EndPropertyGrid();
			}

			if (rangeChanged && !structuralDirty)
			{
				sdf.RequestConfig(s_DraftCfg);
			}

			const float previewBaseVox = s_DraftCfg.autoAdaptToScene
				? sdf.GetAutoFitBaseVoxelSize(s_DraftCfg.autoVoxelScale)
				: s_DraftCfg.baseVoxelSize;
			const float previewL0Extent = previewBaseVox * static_cast<float>(s_DraftCfg.dimension);
			const float previewMaxRange = previewL0Extent * static_cast<float>(1u << (std::max(1u, s_DraftCfg.levelCount) - 1u));
			const uint32_t previewRadDim = std::max(8u, std::min(128u, s_DraftCfg.dimension / s_DraftCfg.radDivisor));
			uint64_t estSDF = 0, estRad = 0, estScratch = 0;
			KGlobalSDFClipmap::EstimateGPUMemoryBytes(s_DraftCfg, usesFlood, estSDF, estRad, estScratch);
			const double estTotalMiB = static_cast<double>(estSDF + estRad + estScratch) / (1024.0 * 1024.0);

			if (structuralDirty)
			{
				ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f),
					"Pending: %u^3 x %u | Rad %u^3 x 6 | Est %.1f MiB",
					s_DraftCfg.dimension, s_DraftCfg.levelCount, previewRadDim, estTotalMiB);
				ImGui::TextDisabled("Target L0 Vox: %.3f | L0 Span: %.1f | Max Range: %.1f",
					previewBaseVox, previewL0Extent, previewMaxRange);
				if (ImGui::Button("Apply & Rebuild Clipmap"))
				{
					sdf.RequestConfig(s_DraftCfg);
				}
				ImGui::SameLine();
				if (ImGui::Button("Reset"))
				{
					s_DraftCfg = activeCfg;
				}
			}
			else
			{
				ImGui::TextDisabled("Est VRAM: %.1f MiB | L0 Vox: %.3f | Range: %.1f",
					estTotalMiB, previewBaseVox, previewMaxRange);
			}
		}

		ImGui::SeparatorText("Backend");
		if (BeginPropertyGrid("SDFBackendGrid"))
		{
			const char* buildModeNames[] = {
				"MeshSDF (Sparse Brick)",
				"GBuffer Flood (Dynamic)",
				"Hybrid (GBuffer + MeshSDF)"
			};
			BeginPropertyRow("Build Backend");
			int buildMode = static_cast<int>(sdf.GetBuildMode());
			if (ImGui::Combo("##sdf_backend", &buildMode, buildModeNames, 3))
			{
				sdf.SetBuildMode(static_cast<KGlobalSDFBuildMode>(buildMode));
			}
			EndPropertyGrid();
		}

		if (usesFlood)
		{
			ImGui::SeparatorText(isPureFlood ? "GBuffer Flood (Euclidean)" : "Hybrid Flood (GBuffer + MeshSDF)");
			auto& cfg = sdf.GetFloodConfig();
			if (BeginPropertyGrid("SDFFloodGrid"))
			{
				BeginPropertyRow("Iterations (K)", "26-neighbor Euclidean propagation passes per frame.");
				int iterations = static_cast<int>(cfg.iterations);
				if (ImGui::SliderInt("##flood_iter", &iterations, 1, 8))
				{
					cfg.iterations = static_cast<uint32_t>(iterations);
				}

				BeginPropertyRow("Depth Tol (vox)", "HiZ depth validation tolerance in voxels.");
				ImGui::SliderFloat("##flood_tol", &cfg.depthToleranceVoxels, 0.0f, 4.0f, "%.2f");
				EndPropertyGrid();
			}
			PropertyCheckbox("Coarse-to-Fine Boundary", &cfg.enableCoarseToFine);
			PropertyCheckbox("Allow Sky Empty Clear", &cfg.allowSkyEmpty);
			if (PropertyCheckbox("Conservative Unbuilt Occlusion", &cfg.conservativeUnbuilt,
				isPureFlood ? nullptr : "Used as fallback when no baked MeshSDF instances are active."))
			{
				sdf.InvalidateFloodHistory();
			}
			if (ImGui::Button("Invalidate Flood History"))
			{
				sdf.InvalidateFloodHistory();
			}
			if (!isPureFlood)
			{
				ImGui::SameLine();
				if (ImGui::Button("Force Full Rebuild"))
				{
					sdf.RequestFullRebuild();
				}
			}
			ImGui::Text("Active Slot: %s | Flood Supported: %s",
				sdf.GetActiveSDFSlot() == 0u ? "A (0)" : "B (1)",
				sdf.IsFloodSupported() ? "Yes" : "No");
		}
		else
		{
			if (ImGui::Button("Force Full Rebuild"))
			{
				sdf.RequestFullRebuild();
			}
		}

		ImGui::SeparatorText("Debug View");
		if (BeginPropertyGrid("SDFDebugGrid"))
		{
			const char* debugViewNames[] = {
				"Off",
				"3D Slice (Corner)",
				"Sphere Trace Normal",
				"Sphere Trace Hit Level",
				"Sphere Trace Step Count",
				"GBuffer Depth Error",
				"3D Seed Slice (Flood)"
			};
			BeginPropertyRow("View");
			int debugView = static_cast<int>(sdf.GetDebugView());
			if (ImGui::Combo("##sdf_dbg", &debugView, debugViewNames, static_cast<int>(KGlobalSDFClipmap::DV_COUNT)))
			{
				sdf.GetDebugView() = static_cast<uint32_t>(debugView);
			}

			if (sdf.GetDebugView() == KGlobalSDFClipmap::DV_SLICE ||
				sdf.GetDebugView() == KGlobalSDFClipmap::DV_SEED_SLICE)
			{
				BeginPropertyRow("Slice Level");
				int level = static_cast<int>(sdf.GetSliceLevel());
				const int maxLevel = static_cast<int>(sdf.GetGrid().GetLevelCount()) - 1;
				if (ImGui::SliderInt("##sdf_slice_lvl", &level, 0, maxLevel))
				{
					sdf.GetSliceLevel() = static_cast<uint32_t>(level);
				}
				BeginPropertyRow("Slice Axis");
				const char* axisNames[] = { "X (YZ plane)", "Y (XZ plane)", "Z (XY plane)" };
				int axis = static_cast<int>(sdf.GetSliceAxis());
				if (ImGui::Combo("##sdf_slice_axis", &axis, axisNames, 3))
				{
					sdf.GetSliceAxis() = static_cast<uint32_t>(axis);
				}
				BeginPropertyRow("Slice Position");
				ImGui::SliderFloat("##sdf_slice_pos", &sdf.GetSlicePosition(), 0.0f, 1.0f, "%.2f");
			}
			else if (sdf.GetDebugView() >= KGlobalSDFClipmap::DV_NORMAL &&
				sdf.GetDebugView() <= KGlobalSDFClipmap::DV_GBUFFER_DIFF)
			{
				BeginPropertyRow("Max Steps");
				int maxSteps = static_cast<int>(sdf.GetTraceMaxSteps());
				if (ImGui::SliderInt("##sdf_max_steps", &maxSteps, 8, 256))
				{
					sdf.GetTraceMaxSteps() = static_cast<uint32_t>(maxSteps);
				}
				BeginPropertyRow("Hit Eps (vox)");
				ImGui::SliderFloat("##sdf_hit_eps", &sdf.GetTraceHitEpsScale(), 0.05f, 1.0f, "%.2f");
				BeginPropertyRow("Step Scale");
				ImGui::SliderFloat("##sdf_step_scale", &sdf.GetTraceStepScale(), 0.5f, 1.0f, "%.2f");
				BeginPropertyRow("Min Step (vox)");
				ImGui::SliderFloat("##sdf_min_step", &sdf.GetTraceMinStepScale(), 0.05f, 1.0f, "%.2f");
			}
			EndPropertyGrid();
		}
		if (sdf.GetDebugView() == KGlobalSDFClipmap::DV_SEED_SLICE)
		{
			HelpTextWrapped("Green: ~0 seed | Cyan/Blue: +seed | Red: -seed | Black: INVALID");
		}
		else if (sdf.GetDebugView() == KGlobalSDFClipmap::DV_GBUFFER_DIFF)
		{
			HelpTextWrapped("Green <=0.5v | Blue: SDF closer | Red: SDF farther | Magenta: miss | Yellow: ghost");
		}

		ImGui::SeparatorText("Stats");
		if (!isPureFlood)
		{
			ImGui::Text("Mesh SDFs: %u | Bricks: %u / %u (%.2f MiB)",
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
			ImGui::Text("Active Instances: %u", sdf.GetActiveInstanceCount());
		}
		const auto& sdfgi = KRenderGlobal::SDFGI;
		ImGui::Text("Preset: %s | Rad: %u^3 x 6",
			KGlobalSDFClipmap::GetPresetName(sdf.GetPreset()),
			sdfgi.GetRadDimension());
		ImGui::Text("Clipmap: %u^3 x %u | L0 Vox: %.3f",
			sdf.GetGrid().GetDimension(),
			sdf.GetGrid().GetLevelCount(),
			sdf.GetGrid().GetBaseVoxelSize());
		ImGui::Text("Span: L0 %.1f | Max Range %.1f",
			sdf.GetLevel0WorldExtent(),
			sdf.GetMaxWorldRange());
		const double sdfMiB = static_cast<double>(sdf.GetTotalGPUMemoryBytes()) / (1024.0 * 1024.0);
		const double radMiB = static_cast<double>(sdfgi.GetRadianceGPUMemoryBytes()) / (1024.0 * 1024.0);
		const double scrMiB = static_cast<double>(sdfgi.GetScratchGPUMemoryBytes()) / (1024.0 * 1024.0);
		ImGui::Text("VRAM: SDF %.1f + Rad %.1f + Scr %.1f = %.1f MiB",
			sdfMiB, radMiB, scrMiB, sdfMiB + radMiB + scrMiB);
		ImGui::Text("Last Dirty: %u boxes, %llu voxels",
			sdf.GetLastFrameDirtyRegions(),
			static_cast<unsigned long long>(sdf.GetLastFrameDirtyVoxels()));
		ImGui::EndDisabled();
		break;
	}

	case PANEL_SDF_GI:
	{
		auto& sdf = KRenderGlobal::GlobalSDFClipmap;
		auto& sdfgi = KRenderGlobal::SDFGI;
		if (!sdfgi.IsReady())
		{
			HelpTextWrapped("SDF GI not ready.");
			break;
		}
		bool& enabled = sdfgi.GetEnable();
		PropertyCheckbox("Enable", &enabled);
		if (KRenderGlobal::GIMethod != KRenderGlobal::SDF_GI)
		{
			HelpTextWrapped("Inactive (current GI: %s)", kGIMethodNames[GetClampedGIMethod()]);
			if (ImGui::SmallButton("Activate SDF GI"))
			{
				KRenderGlobal::GIMethod = KRenderGlobal::SDF_GI;
			}
		}

		ImGui::BeginDisabled(!enabled);
		if (BeginPropertyGrid("SDFGIDebugGrid"))
		{
			const char* giDebugNames[] = {
				"Off",
				"Indirect Diffuse (giMask)",
				"Denoised Irradiance",
				"Raw Trace",
				"Macro Sky Visibility",
				"Radiance Slice",
				"Radiance Valid Mask"
			};
			BeginPropertyRow("Debug View");
			int giDbg = static_cast<int>(sdfgi.GetDebugView());
			if (ImGui::Combo("##sdfgi_dbg", &giDbg, giDebugNames, static_cast<int>(KSDFGI::DV_COUNT)))
			{
				sdfgi.GetDebugView() = static_cast<uint32_t>(giDbg);
			}

			if (sdfgi.GetDebugView() == KSDFGI::DV_RADIANCE_SLICE ||
				sdfgi.GetDebugView() == KSDFGI::DV_VALID_SLICE)
			{
				BeginPropertyRow("Slice Level");
				int level = static_cast<int>(sdfgi.GetSliceLevel());
				const int maxLevel = static_cast<int>(sdf.GetGrid().GetLevelCount()) - 1;
				if (ImGui::SliderInt("##sdfgi_slice_lvl", &level, 0, maxLevel))
				{
					sdfgi.GetSliceLevel() = static_cast<uint32_t>(level);
				}
				BeginPropertyRow("Slice Axis");
				const char* axisNames[] = { "X (YZ plane)", "Y (XZ plane)", "Z (XY plane)" };
				int axis = static_cast<int>(sdfgi.GetSliceAxis());
				if (ImGui::Combo("##sdfgi_slice_axis", &axis, axisNames, 3))
				{
					sdfgi.GetSliceAxis() = static_cast<uint32_t>(axis);
				}
				BeginPropertyRow("Slice Position");
				ImGui::SliderFloat("##sdfgi_slice_pos", &sdfgi.GetSlicePosition(), 0.0f, 1.0f, "%.2f");
			}
			EndPropertyGrid();
		}

		ImGui::SeparatorText("Quality & Blending");
		if (BeginPropertyGrid("SDFGIQualityGrid"))
		{
			BeginPropertyRow("Rays / Pixel");
			int rays = static_cast<int>(sdfgi.GetRaysPerPixel());
			if (ImGui::SliderInt("##sdfgi_rays", &rays, 1, 8))
			{
				sdfgi.GetRaysPerPixel() = static_cast<uint32_t>(rays);
			}

			BeginPropertyRow("Max Steps");
			int giSteps = static_cast<int>(sdfgi.GetMaxTraceSteps());
			if (ImGui::SliderInt("##sdfgi_steps", &giSteps, 16, 128))
			{
				sdfgi.GetMaxTraceSteps() = static_cast<uint32_t>(giSteps);
			}

			BeginPropertyRow("A-Trous Passes", "Edge-avoiding spatial denoise iterations.");
			int atrous = static_cast<int>(sdfgi.GetAtrousPasses());
			if (ImGui::SliderInt("##sdfgi_atrous", &atrous, 0, 4))
			{
				sdfgi.GetAtrousPasses() = static_cast<uint32_t>(atrous);
			}

			BeginPropertyRow("Inject Stride", "Screen-space radiance injection resolution (1x full vs 2x half).");
			static const char* kStrideNames[] = { "1x (Full)", "2x (Half)" };
			int strideIdx = (sdfgi.GetInjectStride() >= 2u) ? 1 : 0;
			if (ImGui::Combo("##sdfgi_stride", &strideIdx, kStrideNames, 2))
			{
				sdfgi.GetInjectStride() = strideIdx == 0 ? 1u : 2u;
			}

			BeginPropertyRow("GI Intensity");
			ImGui::SliderFloat("##sdfgi_gi_int", &sdfgi.GetGIIntensity(), 0.0f, 4.0f, "%.2f");
			BeginPropertyRow("Sky Intensity");
			ImGui::SliderFloat("##sdfgi_sky_int", &sdfgi.GetSkyIntensity(), 0.0f, 2.0f, "%.2f");
			BeginPropertyRow("Normal Bias (vox)");
			ImGui::SliderFloat("##sdfgi_nbias", &sdfgi.GetNormalBiasVoxels(), 0.5f, 3.0f, "%.2f");
			BeginPropertyRow("Temporal Alpha", "History blend factor for denoised screen-space GI irradiance.");
			ImGui::SliderFloat("##sdfgi_talpha", &sdfgi.GetTemporalAlpha(), 0.02f, 1.0f, "%.2f");
			BeginPropertyRow("Radiance Blend", "Temporal blend factor for cached radiance clipmap updates.");
			ImGui::SliderFloat("##sdfgi_rblend", &sdfgi.GetRadianceTemporalAlpha(), 0.1f, 1.0f, "%.2f");
			EndPropertyGrid();
		}

		bool enableReSTIR = sdfgi.GetEnableReSTIR();
		if (PropertyCheckbox("ReSTIR GI (1-Ray)", &enableReSTIR, "1-ray Temporal+Spatial Reservoir Resampling with live 6-face RadianceCache refresh & SDF visibility validation."))
		{
			sdfgi.SetEnableReSTIR(enableReSTIR);
		}
		bool bounceIBL = sdfgi.GetBounceDiffuseIBL();
		if (PropertyCheckbox("Bounce Diffuse IBL", &bounceIBL, "Include sky/IBL diffuse irradiance in secondary bounce."))
		{
			sdfgi.SetBounceDiffuseIBL(bounceIBL);
		}
		if (ImGui::Button("Clear Radiance Cache"))
		{
			sdfgi.RequestFullRadianceClear();
		}
		ImGui::Text("Radiance: %.2f MiB | Scratch: %.2f MiB | InvBoxes: %u",
			static_cast<double>(sdfgi.GetRadianceGPUMemoryBytes()) / (1024.0 * 1024.0),
			static_cast<double>(sdfgi.GetScratchGPUMemoryBytes()) / (1024.0 * 1024.0),
			sdfgi.GetLastFrameInvalidatedBoxes());
		ImGui::EndDisabled();
		break;
	}

	case PANEL_CLIPMAP_GI:
	{
		if (KRenderGlobal::GIMethod != KRenderGlobal::CLIPMAP_GI)
		{
			HelpTextWrapped("Inactive (current GI: %s)", kGIMethodNames[GetClampedGIMethod()]);
			if (ImGui::SmallButton("Activate Clipmap GI"))
			{
				KRenderGlobal::GIMethod = KRenderGlobal::CLIPMAP_GI;
			}
		}
		bool& enabled = KRenderGlobal::ClipmapVoxilzer.GetEnable();
		PropertyCheckbox("Enable", &enabled);
		ImGui::BeginDisabled(!enabled);
		PropertyCheckbox("Light Debug Draw", &KRenderGlobal::ClipmapVoxilzer.GetLightDebugDrawEnable());
		PropertyCheckbox("Debug Update", &KRenderGlobal::ClipmapVoxilzer.GetVoxelDebugUpdate());
		PropertyCheckbox("Debug Voxelize", &KRenderGlobal::ClipmapVoxilzer.GetVoxelDebugVoxelize());
		PropertyCheckbox("Draw Voxels", &KRenderGlobal::ClipmapVoxilzer.GetVoxelDrawEnable());
		PropertyCheckbox("Wireframe Voxels", &KRenderGlobal::ClipmapVoxilzer.GetVoxelDrawWireFrame());
		if (BeginPropertyGrid("ClipmapGrid"))
		{
			BeginPropertyRow("Voxel Bias");
			ImGui::SliderFloat("##clipmap_bias", &KRenderGlobal::ClipmapVoxilzer.GetVoxelDrawBias(), 0.0f, 16.0f, "%.2f");
			EndPropertyGrid();
		}
		ImGui::EndDisabled();
		break;
	}

	case PANEL_SVO_GI:
	{
		if (KRenderGlobal::GIMethod != KRenderGlobal::SVO_GI)
		{
			HelpTextWrapped("Inactive (current GI: %s)", kGIMethodNames[GetClampedGIMethod()]);
			if (ImGui::SmallButton("Activate SVO GI"))
			{
				KRenderGlobal::GIMethod = KRenderGlobal::SVO_GI;
			}
		}
		bool& enabled = KRenderGlobal::Voxilzer.GetEnable();
		PropertyCheckbox("Enable", &enabled);
		ImGui::BeginDisabled(!enabled);
		PropertyCheckbox("Use Octree", &KRenderGlobal::Voxilzer.GetVoxelUseOctree());
		PropertyCheckbox("Draw Voxels", &KRenderGlobal::Voxilzer.GetVoxelDrawEnable());
		PropertyCheckbox("Wireframe Voxels", &KRenderGlobal::Voxilzer.GetVoxelDrawWireFrame());
		PropertyCheckbox("Light Debug Draw", &KRenderGlobal::Voxilzer.GetLightDebugDrawEnable());
		PropertyCheckbox("Octree Ray Test Draw", &KRenderGlobal::Voxilzer.GetOctreeRayTestDrawEnable());
		ImGui::EndDisabled();
		break;
	}

	case PANEL_REFLECTION:
	{
		auto& refl = KRenderGlobal::ScreenSpaceReflection;
		bool& enable = refl.GetEnable();
		if (PropertyCheckbox("Enable", &enable) && enable &&
			refl.GetReflectionMode() == KScreenSpaceReflection::REFLECTION_MODE_DISABLED)
		{
			refl.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
		}

		ImGui::BeginDisabled(!enable);
		if (BeginPropertyGrid("ReflModeGrid"))
		{
			BeginPropertyRow("Mode");
			int32_t modeIdx = std::max(0, std::min(2, refl.GetReflectionMode() - 1));
			if (ImGui::Combo("##refl_mode", &modeIdx, "SSR\0RTR\0Hybrid\0"))
			{
				refl.GetReflectionMode() = modeIdx + 1;
			}

			BeginPropertyRow("Debug View");
			static const auto reflectionViews = MakeComboLabels<REFLECTION_DEBUG_ID_COUNT>({
				{ REFLECTION_DEBUG_ID_NONE, "None" },
				{ REFLECTION_DEBUG_ID_BACKEND, "Backend" },
				{ REFLECTION_DEBUG_ID_CONFIDENCE, "Confidence" },
				{ REFLECTION_DEBUG_ID_HIT_T, "HitT" },
				{ REFLECTION_DEBUG_ID_RAY_PDF, "RayPDF" },
				{ REFLECTION_DEBUG_ID_RAW_LI, "RawLi" },
				{ REFLECTION_DEBUG_ID_RT_SUN_VIS, "RTSunVis" }
			});
			ImGui::Combo("##refl_dbg", &refl.GetDebugView(), reflectionViews.data(), int(reflectionViews.size()));

			BeginPropertyRow("RT Quality");
			static const auto rtQualityItems = MakeComboLabels<RT_SHADE_QUALITY_ID_COUNT>({
				{ RT_SHADE_QUALITY_ID_1BOUNCE_NO_GI, "1-Bounce (No GI)" },
				{ RT_SHADE_QUALITY_ID_1BOUNCE_GI, "1-Bounce + GI" },
				{ RT_SHADE_QUALITY_ID_2BOUNCE_1GI, "2-Bounce + 1-GI" }
			});
			ImGui::Combo("##refl_rtq", &refl.GetRTShadeQuality(), rtQualityItems.data(), int(rtQualityItems.size()));

			BeginPropertyRow("Ray Reuse", "Spatial neighbor reuse kernel size (1..9).");
			ImGui::SliderInt("##refl_reuse", &refl.GetRayReuseCount(), 1, 9);

			BeginPropertyRow("A-Trous Levels", "Edge-preserving reflection denoise passes.");
			ImGui::SliderInt("##refl_atrous", &refl.GetAtrousLevel(), 0, 5);
			EndPropertyGrid();
		}

		ImGui::Text("Ray Grid: %u x %u", refl.GetRayWidth(), refl.GetRayHeight());
		if (!KRenderGlobal::WorldDiffuseGICache.GetVolume().IsValid())
		{
			HelpTextWrapped("World GI unavailable (RTR can use screen-space GI).");
		}
		if (!KRenderGlobal::EnableRayTrace || !KRenderGlobal::EnableGPUScene)
		{
			HelpTextWrapped("RT unavailable (EnableRayTrace / GPU Scene off -> SSR fallback).");
		}

		PropertyCheckbox("Debug Draw", &refl.GetDebugDrawEnable());
		PropertyCheckbox("Use VNDF", &refl.GetUseVNDF(), "Visible Normal Distribution Function importance sampling.");
		PropertyCheckbox("Force SSR Miss", &refl.GetForceSSRMiss(), "Skip SSR hits to isolate RTR / fallback path.");
		PropertyCheckbox("RT Unshadowed", &refl.GetRTUnshadowed(), "Skip sun shadow rays during RT reflection shading.");
		ImGui::EndDisabled();

		bool& forceMirror = refl.GetForceMirror();
		if (forceMirror)
		{
			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.8f, 0.15f, 0.15f, 1.0f));
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.9f, 0.25f, 0.25f, 1.0f));
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.7f, 0.1f, 0.1f, 1.0f));
		}
		if (ImGui::Button(forceMirror ? "All Mirror Override: ON" : "All Mirror Override: OFF"))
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
		HelpTooltip("Temporarily force every surface to roughness 0 to inspect reflections.");
		if (forceMirror)
		{
			ImGui::PopStyleColor(3);
		}
		break;
	}

	case PANEL_RTAO:
	{
		bool& enabled = KRenderGlobal::RTAO.GetEnable();
		PropertyCheckbox("Enable", &enabled);
		ImGui::BeginDisabled(!enabled);
		PropertyCheckbox("Debug Draw", &KRenderGlobal::RTAO.GetDebugDrawEnable());
		bool distanceBased = KRenderGlobal::RTAO.GetAoParameters().rtao_distance_based != 0;
		if (PropertyCheckbox("Attenuate by Distance", &distanceBased, "Weight occlusion falloff by ray hit distance."))
		{
			KRenderGlobal::RTAO.GetAoParameters().rtao_distance_based = distanceBased ? 1 : 0;
		}
		if (BeginPropertyGrid("RTAOGrid"))
		{
			BeginPropertyRow("Ray Length");
			ImGui::SliderFloat("##rtao_len", &KRenderGlobal::RTAO.GetAoParameters().rtao_radius, 0.0f, 50.0f, "%.2f m");
			BeginPropertyRow("Strength");
			ImGui::SliderFloat("##rtao_str", &KRenderGlobal::RTAO.GetAoParameters().rtao_power, 0.0001f, 10.0f, "%.3f", ImGuiSliderFlags_Logarithmic);
			BeginPropertyRow("Samples / Iter");
			ImGui::SliderInt("##rtao_samples", &KRenderGlobal::RTAO.GetAoParameters().rtao_samples, 1, 256, "%d", ImGuiSliderFlags_Logarithmic);
			EndPropertyGrid();
		}
		ImGui::EndDisabled();
		break;
	}

	case PANEL_TAA:
	{
		auto& taa = KRenderGlobal::TemporalAntiAliasing;
		bool& enabled = taa.GetEnable();
		PropertyCheckbox("Enable (Main View)", &enabled);
		ImGui::BeginDisabled(!enabled);
		if (BeginPropertyGrid("TAAGrid"))
		{
			BeginPropertyRow("Variance Gamma", "Neighborhood clamp box width in standard deviations.");
			ImGui::SliderFloat("##taa_gamma", &taa.GetVarianceGamma(), 0.5f, 2.5f, "%.2f");
			BeginPropertyRow("Min Weight", "Minimum current-frame blend weight.");
			ImGui::SliderFloat("##taa_minw", &taa.GetMinCurrentWeight(), 0.02f, 0.5f, "%.3f");
			BeginPropertyRow("Diagnostic");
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
			ImGui::Combo("##taa_dbg", &taa.GetDebugView(), taaViews.data(), int(taaViews.size()));
			EndPropertyGrid();
		}
		if (enabled)
		{
			ImGui::Text("History: %s", taa.IsHistoryValid() ? "valid" : "reset");
			if (taa.GetDebugView() == TAA_DEBUG_HISTORY_REJECTION)
			{
				HelpTextWrapped("Green: valid; gray: reset; blue: motion; yellow: UV; red: depth; magenta: reactive; cyan: numeric");
			}
			HelpTextWrapped("%s", taa.GetStatus().c_str());
		}
		else
		{
			HelpTextWrapped("Disabled.");
		}
		if (ImGui::Button("Reset History")) KRenderGlobal::Renderer.InvalidateTemporalHistory();
		ImGui::EndDisabled();
		break;
	}

	case PANEL_DOF:
	{
		auto& dof = KRenderGlobal::DepthOfField;
		bool& enabled = dof.GetEnable();
		PropertyCheckbox("Enable", &enabled);
		ImGui::BeginDisabled(!enabled);
		if (BeginPropertyGrid("DOFResGrid"))
		{
			BeginPropertyRow("Work Res");
			ImGui::Combo("##dof_res", &dof.GetWorkingResolution(), "1/2\0" "1/4\0");
			EndPropertyGrid();
		}
		ImGui::Text("Work Size: %u x %u", dof.GetWorkingWidth(), dof.GetWorkingHeight());

		ImGui::SeparatorText("Pipeline Options");
		if (dof.GetNearTileSupported())
		{
			PropertyCheckbox("Near TileMAX", &dof.GetNearTileEnable(), "8x8 workgroup, 64 threads, shared-memory MAX reduction.\nHorizontal 1x3 and Vertical 3x3 conservative culling.");
		}
		else
		{
			HelpTextWrapped("Near TileMAX unavailable (R16F storage)");
		}
		if (dof.GetNearTileEnable() && !dof.GetNearTileActive() && !dof.GetNearTileFallbackReason().empty())
		{
			HelpTextWrapped("Tile fallback: %s", dof.GetNearTileFallbackReason().c_str());
		}

		if (dof.GetComputePreprocessSupported())
		{
			PropertyCheckbox("Compute Preprocess", &dof.GetUseComputePreprocess(), "Single-pass compute preprocess; fuses Near TileMAX reduction in the same dispatch when TileMAX is enabled.");
		}
		else
		{
			HelpTextWrapped("Compute Preprocess unavailable (RGBA16F storage)");
		}
		if (dof.GetUseComputePreprocess() && !dof.GetComputePreprocessActive() && !dof.GetComputePreprocessFallbackReason().empty())
		{
			HelpTextWrapped("CS fallback: %s", dof.GetComputePreprocessFallbackReason().c_str());
		}

		if (dof.GetBracketedSupported())
		{
			PropertyCheckbox("Bracketing (HDR RGBA8)", &dof.GetBracketedEnable(), "Non-negative HDR compression: RGBA8_UNORM intermediates + RGBA16F ColorMean (5 MRT).\nRequires non-negative linear SceneColor; signed debug views automatically fall back to FP16.");
		}
		else
		{
			HelpTextWrapped("Bracketing unavailable (5 MRT / RGBA8_UNORM)");
		}
		if (dof.GetBracketedEnable() && !dof.GetBracketedActive() && !dof.GetBracketedFallbackReason().empty())
		{
			HelpTextWrapped("Bracketing fallback: %s", dof.GetBracketedFallbackReason().c_str());
		}

		ImGui::TextWrapped("Active: %s | Tile %s | %s | %s",
			dof.GetComputePreprocessActive() ? "CS Preprocess" : "PS Preprocess",
			dof.GetNearTileActive() ? "ON" : "OFF",
			dof.GetBracketedActive() ? "Bracketed HDR RGBA8" : "Baseline FP16",
			dof.GetAutoFocusActive() ? "AutoFocus GPU" : "Manual Focus");

		ImGui::SeparatorText("Focus & Optics");
		const bool autoFocus = (dof.GetFocusMode() == KDOFFocusMode::AutoFocusGPU);
		if (BeginPropertyGrid("DOFOpticsGrid"))
		{
			BeginPropertyRow("Focus Mode");
			int focusMode = static_cast<int>(dof.GetFocusMode());
			if (ImGui::Combo("##dof_focus_mode", &focusMode, "Manual\0AutoFocus GPU\0"))
			{
				dof.SetFocusMode(static_cast<KDOFFocusMode>(focusMode));
			}

			if (autoFocus)
			{
				KDOFAutoFocusSettings& af = dof.GetAutoFocusSettings();
				BeginPropertyRow("Focus UV", "Normalized screen UV (U=horizontal, V=vertical) sampled for GPU auto-focus.");
				ImGui::SliderFloat2("##dof_af_uv", &af.focusUV.x, 0.0f, 1.0f, "%.2f");
				BeginPropertyRow("Stride @1080p");
				ImGui::SliderFloat("##dof_af_stride", &af.sampleStride1080P, 1.0f, 32.0f, "%.1f px");
				BeginPropertyRow("Smooth Time");
				ImGui::SliderFloat("##dof_af_smooth", &af.smoothTime, 0.0f, 2.0f, "%.2f s");
				BeginPropertyRow("Start Thr (1/d)", "Minimum inverse-distance delta before refocusing begins.");
				if (ImGui::InputFloat("##dof_af_start", &af.startThreshold, 0.00005f, 0.0005f, "%.6f"))
				{
					af.startThreshold = std::max(af.startThreshold, af.snapThreshold + 1e-6f);
				}
				BeginPropertyRow("Snap Thr (1/d)", "Inverse-distance delta threshold for immediate focus snap.");
				if (ImGui::InputFloat("##dof_af_snap", &af.snapThreshold, 0.00001f, 0.0001f, "%.6f"))
				{
					af.snapThreshold = std::max(af.snapThreshold, 1e-6f);
					if (af.startThreshold <= af.snapThreshold)
					{
						af.startThreshold = af.snapThreshold + 1e-6f;
					}
				}
				BeginPropertyRow("Min Focus Dist");
				if (ImGui::SliderFloat("##dof_af_min", &af.minFocusDistance, 0.0f, 1000.0f, "%.1f m", ImGuiSliderFlags_Logarithmic))
				{
					if (af.maxFocusDistance > 0.0f)
					{
						af.maxFocusDistance = std::max(af.maxFocusDistance, af.minFocusDistance + 0.1f);
					}
				}
				BeginPropertyRow("Max Focus Dist", "0 = Auto (Camera Far / Sky & Distant Clouds).");
				const char* maxFocusFmt = (af.maxFocusDistance <= 0.0f) ? "Auto (Far/Sky)" : "%.1f m";
				if (ImGui::SliderFloat("##dof_af_max", &af.maxFocusDistance, 0.0f, 100000.0f, maxFocusFmt, ImGuiSliderFlags_Logarithmic))
				{
					if (af.maxFocusDistance > 0.0f)
					{
						af.minFocusDistance = std::min(af.minFocusDistance, af.maxFocusDistance);
					}
				}
			}

			BeginPropertyRow("F-Stop");
			ImGui::SliderFloat("##dof_fstop", &dof.GetFStop(), 0.50f, 128.0f, "f/%.1f", ImGuiSliderFlags_Logarithmic);
			BeginPropertyRow("Focal Length");
			ImGui::SliderFloat("##dof_focal", &dof.GetFocalLength(), 1.0f, 50.0f, "%.0f mm");
			BeginPropertyRow(autoFocus ? "Focus Seed" : "Focus Distance", autoFocus ? "Manual fallback/seed distance while AutoFocus GPU is active." : "Distance from camera to focal plane.");
			ImGui::SliderFloat("##dof_focus_dist", &dof.GetFocusDistance(), 1.0f, 5000.0f, "%.1f m", ImGuiSliderFlags_Logarithmic);
			EndPropertyGrid();
		}
		if (autoFocus)
		{
			if (ImGui::Button("Reset From Manual")) dof.ResetAutoFocus(false);
			ImGui::SameLine();
			if (ImGui::Button("Camera Cut (Snap)")) dof.NotifyCameraCut();
			if (!dof.GetAutoFocusFallbackReason().empty())
			{
				HelpTextWrapped("AutoFocus: %s", dof.GetAutoFocusFallbackReason().c_str());
			}
		}

		ImGui::SeparatorText("Debug View");
		PropertyCheckbox("Debug Draw", &dof.GetDebugDrawEnable());
		if (BeginPropertyGrid("DOFDebugGrid"))
		{
			BeginPropertyRow("View");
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
			ImGui::Combo("##dof_dbg", &dof.GetDebugView(), dofViews.data(), int(dofViews.size()));
			EndPropertyGrid();
		}
		if (dof.GetDebugView() == KDepthOfField::DV_NEAR_TILE_COC && !dof.GetNearTileActive())
		{
			HelpTextWrapped("Enable Near TileMAX to inspect TileCoC.");
		}
		const int dofView = dof.GetDebugView();
		if (dofView >= KDepthOfField::DV_OPTICAL_COC && dofView <= KDepthOfField::DV_SIGNED_COC)
		{
			HelpTextWrapped("Signed views: near/negative blue, far/positive red.");
		}
		if ((dofView >= KDepthOfField::DV_OPTICAL_COC && dofView <= KDepthOfField::DV_RADIUS_WORK) || dofView == KDepthOfField::DV_NEAR_WEIGHT)
		{
			HelpTextWrapped("Radius/optical/weight magnitude: abs(v)/(1+abs(v)).");
		}
		if (dofView == KDepthOfField::DV_NEAR_TILE_COC)
		{
			HelpTextWrapped("Conservative source near CoC MAX per tile (0..1, FP16).");
		}
		ImGui::EndDisabled();
		break;
	}

	case PANEL_HDR:
	{
		auto& hdr = KRenderGlobal::HDRPostProcess;
		bool& enabled = hdr.GetEnable();
		PropertyCheckbox("Enable", &enabled);
		ImGui::BeginDisabled(!enabled);
		if (BeginPropertyGrid("HDRGrid"))
		{
			BeginPropertyRow("Tone Map");
			ImGui::Combo("##hdr_tm", &hdr.GetToneMapOperator(), "Linear Bypass\0ACES Fitted\0AgX\0PBR Neutral\0Reinhard\0");
			BeginPropertyRow("Exposure Bias (EV)");
			ImGui::SliderFloat("##hdr_ev", &hdr.GetExposureBiasEV(), -6.0f, 6.0f, "%.2f EV");
			EndPropertyGrid();
		}
		PropertyCheckbox("sRGB Encode", &hdr.GetEncodeSRGB());
		ImGui::SameLine();
		PropertyCheckbox("8-bit Dither", &hdr.GetDitherEnable());

		ImGui::SeparatorText("Auto Exposure (Log-Average)");
		PropertyCheckbox("Enable Auto Exposure", &hdr.GetAutoExposureEnable());
		if (hdr.GetAutoExposureEnable())
		{
			if (BeginPropertyGrid("HDRAEGrid"))
			{
				BeginPropertyRow("Key Value");
				ImGui::SliderFloat("##hdr_key", &hdr.GetKeyValue(), 0.04f, 0.50f, "%.3f");
				BeginPropertyRow("Min Log2 Lum");
				ImGui::SliderFloat("##hdr_minlum", &hdr.GetMinLogLum(), -12.0f, 0.0f, "%.2f");
				BeginPropertyRow("Max Log2 Lum");
				ImGui::SliderFloat("##hdr_maxlum", &hdr.GetMaxLogLum(), 0.0f, 14.0f, "%.2f");
				BeginPropertyRow("Min EV");
				ImGui::SliderFloat("##hdr_minev", &hdr.GetMinEV(), -8.0f, 0.0f, "%.2f EV");
				BeginPropertyRow("Max EV");
				ImGui::SliderFloat("##hdr_maxev", &hdr.GetMaxEV(), 0.0f, 8.0f, "%.2f EV");
				BeginPropertyRow("Center Weight");
				ImGui::SliderFloat("##hdr_cw", &hdr.GetCenterWeight(), 0.0f, 1.0f, "%.2f");
				BeginPropertyRow("Speed Up");
				ImGui::SliderFloat("##hdr_up", &hdr.GetSpeedUp(), 0.1f, 12.0f, "%.2f /s");
				BeginPropertyRow("Speed Down");
				ImGui::SliderFloat("##hdr_down", &hdr.GetSpeedDown(), 0.1f, 12.0f, "%.2f /s");
				EndPropertyGrid();
			}
			if (ImGui::Button("Snap Exposure"))
			{
				hdr.InvalidateExposureHistory();
			}
		}

		ImGui::SeparatorText("RCAS Sharpen");
		PropertyCheckbox("Enable RCAS", &hdr.GetRcasEnable(), "Robust Contrast Adaptive Sharpening after tone mapping.");
		if (hdr.GetRcasEnable() && BeginPropertyGrid("HDRRCASGrid"))
		{
			BeginPropertyRow("Sharpness");
			ImGui::SliderFloat("##hdr_rcas", &hdr.GetRcasSharpness(), 0.0f, 1.0f, "%.2f");
			EndPropertyGrid();
		}

		ImGui::SeparatorText("Debug View");
		if (BeginPropertyGrid("HDRDiagGrid"))
		{
			BeginPropertyRow("View");
			ImGui::Combo("##hdr_diag", &hdr.GetDebugView(), "Final\0Split A/B (Legacy | HDR)\0Clipped Heatmap (>1.0)\0Exposure Meter\0");
			if (hdr.GetDebugView() == KHDRPostProcess::DV_SPLIT_AB)
			{
				BeginPropertyRow("Split X");
				ImGui::SliderFloat("##hdr_split", &hdr.GetSplitPosition(), 0.0f, 1.0f, "%.2f");
			}
			EndPropertyGrid();
		}
		HelpTextWrapped("%s", hdr.GetStatus().c_str());
		ImGui::EndDisabled();
		break;
	}

	case PANEL_VIRTUAL_GEOMETRY:
	{
		PropertyCheckbox("Use Mesh Pipeline", &KRenderGlobal::VirtualGeometryManager.GetUseMeshPipeline(), "Prefer mesh/task shader path over software/vertex fallback.");
		PropertyCheckbox("Double Occlusion", &KRenderGlobal::VirtualGeometryManager.GetUseDoubleOcclusion(), "Two-pass HiZ culling for tight cluster rejection.");
		PropertyCheckbox("Persistent Cull", &KRenderGlobal::VirtualGeometryManager.GetUsePersistentCull(), "Persistent workgroup queue traversal across BVH levels.");
		PropertyCheckbox("Cone Cull", &KRenderGlobal::VirtualGeometryManager.GetUseConeCull(), "Back-face normal-cone cluster culling.");
		break;
	}

	case PANEL_VIRTUAL_TEXTURE:
	{
		PropertyCheckbox("Feedback Debug", &KRenderGlobal::VirtualTextureManager.GetFeedbackDebugDrawEnable());
		PropertyCheckbox("Physical Draw", &KRenderGlobal::VirtualTextureManager.GetPhysicalDrawEnable());
		PropertyCheckbox("GPU Process Feedback", &KRenderGlobal::VirtualTextureManager.GetGPUProcessFeedback());
		PropertyCheckbox("Standalone Feedback Pass", &KRenderGlobal::VirtualTextureManager.GetEnableStandaloneFeedbackPass());
		break;
	}

	case PANEL_HIZ_OC:
	{
		bool& enabled = KRenderGlobal::HiZOcclusion.GetEnable();
		PropertyCheckbox("Enable", &enabled);
		ImGui::BeginDisabled(!enabled);
		PropertyCheckbox("Debug Draw", &KRenderGlobal::HiZOcclusion.GetDebugDrawEnable());
		ImGui::EndDisabled();
		break;
	}

	case PANEL_HARDWARE_OC:
	{
		bool& enabled = KRenderGlobal::OcclusionBox.GetEnable();
		PropertyCheckbox("Enable", &enabled);
		ImGui::BeginDisabled(!enabled);
		if (BeginPropertyGrid("HWOCGrid"))
		{
			BeginPropertyRow("Depth Bias Const");
			ImGui::SliderFloat("##hwoc_const", &KRenderGlobal::OcclusionBox.GetDepthBiasConstant(), -5.0f, 5.0f, "%.2f");
			BeginPropertyRow("Depth Bias Slope");
			ImGui::SliderFloat("##hwoc_slope", &KRenderGlobal::OcclusionBox.GetDepthBiasSlope(), -5.0f, 5.0f, "%.2f");
			BeginPropertyRow("Group Size", "Instance group bounding size for hardware occlusion queries.");
			ImGui::SliderFloat("##hwoc_size", &KRenderGlobal::OcclusionBox.GetInstanceGroupSize(), 10.0f, 100000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
			EndPropertyGrid();
		}
		ImGui::EndDisabled();
		break;
	}

	case PANEL_LOD_GPU_SCENE:
	{
		PropertyCheckbox("Use GPU Scene", &KRenderGlobal::EnableGPUScene, "GPU-driven culling and indirect draw submission.");
		if (!KRenderGlobal::EnableGPUScene)
		{
			PropertyCheckbox("Auto GPU Raster", &KRenderGlobal::AutoGPUDrivenRaster, "Automatically batch large scenes through GPU-driven raster.");
		}
		if (BeginPropertyGrid("LODGrid"))
		{
			BeginPropertyRow("Static Mesh LOD");
			int lodMode = KRenderGlobal::StaticMeshLODOverride + 1;
			if (ImGui::Combo("##lod_override", &lodMode, "Auto\0LOD0\0LOD1\0LOD2\0"))
			{
				KRenderGlobal::StaticMeshLODOverride = lodMode - 1;
			}
			EndPropertyGrid();
		}
		const auto& lodStats = KRenderGlobal::Renderer.GetLODStats();
		for (uint32_t level = 0; level < KSubMesh::LOD_COUNT; ++level)
		{
			ImGui::Text("LOD%u  %llu submeshes  %llu triangles", level,
				static_cast<unsigned long long>(lodStats.subMeshes[level]),
				static_cast<unsigned long long>(lodStats.triangles[level]));
		}
		ImGui::Text("MegaBuffer Rebuilds: %llu", static_cast<unsigned long long>(KRenderGlobal::GPUScene.GetMegaBufferRebuilds()));
		break;
	}

	case PANEL_PIPELINE:
	{
		PropertyCheckbox("Async Compute", &KRenderGlobal::EnableAsyncCompute, "Dispatch compatible compute passes on the async compute queue.");
		PropertyCheckbox("RHI Immediate", &KRenderGlobal::EnableRHIImmediate, "Execute RHI commands directly without deferred command thread.");
		PropertyCheckbox("Depth Peeling", &KRenderGlobal::EnablePeeling, "Enable order-independent transparency depth peeling.");
		PropertyCheckbox("Multithread Render", &KRenderGlobal::EnableMultithreadRender);
		ImGui::BeginDisabled(!KRenderGlobal::EnableMultithreadRender);
		if (BeginPropertyGrid("PipelineGrid"))
		{
			const unsigned int hwThreads = std::max(1u, std::thread::hardware_concurrency());
			char tip[64];
			std::snprintf(tip, sizeof(tip), "Worker thread count (detected HW threads: %u).", hwThreads);
			BeginPropertyRow("Thread Count", tip);
			ImGui::SliderInt("##mt_count", &KRenderGlobal::Renderer.GetMultithreadCount(), 1, 128, "%d", ImGuiSliderFlags_Logarithmic);
			EndPropertyGrid();
		}
		ImGui::EndDisabled();
		break;
	}

	case PANEL_VULKAN:
	{
		const bool supported = KRenderGlobal::SupportDescriptorBuffer;
		ImGui::BeginDisabled(!supported);
		PropertyCheckbox("Descriptor Buffer", &KRenderGlobal::EnableDescriptorBuffer,
			"Use descriptor buffers for compatible CPU GBuffer and cascaded shadow draws. First use may compile pipelines.");
		ImGui::EndDisabled();
		if (!supported) ImGui::TextDisabled("Descriptor buffers unavailable on this device.");
		PropertyCheckbox("Hash Descriptor Update", &KVulkanGlobal::hashDescriptorUpdate, "Skip redundant vkUpdateDescriptorSets calls via content hashing.");
		break;
	}

	case PANEL_UI_OPTIONS:
	{
		if (BeginPropertyGrid("UIOptGrid"))
		{
			BeginPropertyRow("Font Scale");
			ImGui::Combo("##ui_scale", &m_UIScaleMode, kUIScaleLabels, static_cast<int>(sizeof(kUIScaleLabels) / sizeof(kUIScaleLabels[0])));
			EndPropertyGrid();
		}
		if (!KRenderGlobal::InEditor)
		{
			PropertyCheckbox("Show Stats HUD [F2]", &m_ShowStatsHUD);
		}
		if (ImGui::Button("Reset Layout"))
		{
			m_RequestResetLayout = true;
			m_PanelOpen = true;
		}
		ImGui::SameLine();
		if (ImGui::Button("Close Pop-outs"))
		{
			CloseAllPopouts();
		}
		HelpTextWrapped("Hotkeys: F1 Inspector | F2 Stats HUD | F3 Scenes");
		break;
	}

	default:
		break;
	}
}

void KRenderImGui::DrawSkyPanel()
{
	auto& sky = KRenderGlobal::SkyBox;
	auto& atmo = KRenderGlobal::SkyAtmosphere;

	static const char* kSkyModeNames[] = { "Skybox (Texture)", "Sky Atmosphere (Physical)" };
	int mode = static_cast<int>(sky.GetSkyMode());
	if (BeginPropertyGrid("SkyModeGrid"))
	{
		BeginPropertyRow("Sky Mode", "Real-time switch between multi-source Skybox and Hillaire 2020 Sky Atmosphere.");
		if (ImGui::Combo("##sky_mode", &mode, kSkyModeNames, 2))
		{
			sky.SetSkyMode(static_cast<ESkyMode>(mode));
		}
		EndPropertyGrid();
	}

	if (ImGui::SmallButton("Refresh IBL"))
	{
		sky.RequestIBLRefresh(true);
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Rescan Assets"))
	{
		sky.ScanAvailableAssets();
	}
	ImGui::SameLine();
	if (ImGui::SmallButton("Reload Shaders"))
	{
		// Wait for all in-flight GPU work before destroying and rebuilding pipelines
		FLUSH_PENDING_RENDER_JOB();
		if (KRenderGlobal::RenderDevice)
		{
			KRenderGlobal::RenderDevice->Wait();
		}
		KRenderGlobal::CubeMap.Reload();
		sky.Reload();
		atmo.Reload();
		if (!KRenderGlobal::VolumetricCloud.Reload())
		{
			KG_LOGW(LM_RENDER, "KVolumetricCloud::Reload failed during shader reload");
		}
		sky.RequestIBLRefresh(true);
	}
	ImGui::SameLine();
	ImGui::TextDisabled("IBL #%llu", static_cast<unsigned long long>(KRenderGlobal::CubeMap.GetIBLRevision()));
	ImGui::Separator();

	if (sky.GetSkyMode() == SKY_MODE_SKYBOX)
	{
		DrawSkyBoxControls();
	}
	else
	{
		DrawSkyAtmosphereControls();
	}
}

void KRenderImGui::DrawSkyBoxControls()
{
	auto& sky = KRenderGlobal::SkyBox;
	const bool dialogBusy = g_SkyFileDialog.IsActive();

	static const char* kSourceNames[] = {
		"Cubemap (.ktx / .dds)",
		"2D Equirectangular (.hdr / .exr / .png / .jpg)",
		"6-Face Images (+X/-X/+Y/-Y/+Z/-Z)"
	};
	int srcType = static_cast<int>(sky.GetSourceType());
	if (BeginPropertyGrid("SkyBoxSourceGrid"))
	{
		BeginPropertyRow("Texture Source", "Select cubemap, 2D equirectangular panorama, or 6 separate face images.");
		if (ImGui::Combo("##sky_src_type", &srcType, kSourceNames, 3))
		{
			sky.SetSourceType(static_cast<ESkyBoxSourceType>(srcType));
		}
		EndPropertyGrid();
	}

	auto DrawSingleTexturePicker = [&](const char* gridId, const char* rowLabel, const char* emptyPreview,
		const char* comboId, const char* inputId, const char* loadBtnId, const char* browseBtnId,
		const std::vector<std::string>& assetList, const std::string& curPath,
		char* pathBuf, size_t pathBufSize, std::string& lastSyncedPath,
		ESkyBrowseTarget browseTarget, const wchar_t* filter, size_t filterLen,
		bool (KSkyBox::*setter)(const std::string&))
	{
		if (BeginPropertyGrid(gridId))
		{
			BeginPropertyRow(rowLabel);
			const char* preview = curPath.empty() ? emptyPreview : curPath.c_str();
			if (ImGui::BeginCombo(comboId, preview))
			{
				for (const std::string& item : assetList)
				{
					const bool selected = (item == curPath);
					if (ImGui::Selectable(item.c_str(), selected))
					{
						(sky.*setter)(item);
					}
					if (selected) ImGui::SetItemDefaultFocus();
				}
				ImGui::EndCombo();
			}
			EndPropertyGrid();
		}

		if (lastSyncedPath != curPath)
		{
			std::snprintf(pathBuf, pathBufSize, "%s", curPath.c_str());
			lastSyncedPath = curPath;
		}
		ImGui::SetNextItemWidth(-120.0f);
		ImGui::InputText(inputId, pathBuf, pathBufSize);
		ImGui::SameLine();
		if (ImGui::Button(loadBtnId))
		{
			(sky.*setter)(pathBuf);
		}
		ImGui::SameLine();
		ImGui::BeginDisabled(dialogBusy);
		if (ImGui::Button(browseBtnId))
		{
			g_SkyFileDialog.Launch(browseTarget, 0, filter, filterLen);
		}
		ImGui::EndDisabled();
	};

	if (sky.GetSourceType() == SKY_SOURCE_CUBEMAP)
	{
		static constexpr wchar_t kCubeFilter[] = L"Cubemap Textures (*.ktx;*.dds)\0*.ktx;*.dds\0All Files\0*.*\0\0";
		DrawSingleTexturePicker("SkyCubePickerGrid", "Preset Cubemap", "<None>",
			"##sky_cube_combo", "##sky_cube_path", "Load##cube", "Browse##cube",
			sky.GetAvailableCubemaps(), sky.GetCubemapPath(),
			m_SkyCubePathBuffer, sizeof(m_SkyCubePathBuffer), m_LastSyncedSkyCubePath,
			ESkyBrowseTarget::Cubemap, kCubeFilter, ARRAY_SIZE(kCubeFilter), &KSkyBox::SetCubemapPath);
	}
	else if (sky.GetSourceType() == SKY_SOURCE_EQUIRECT)
	{
		static constexpr wchar_t kEqFilter[] = L"2D Panorama (*.hdr;*.exr;*.png;*.jpg;*.jpeg;*.tga)\0*.hdr;*.exr;*.png;*.jpg;*.jpeg;*.tga\0All Files\0*.*\0\0";
		DrawSingleTexturePicker("SkyEqPickerGrid", "Preset 2D Sky", "<Select 2D Panorama>",
			"##sky_eq_combo", "##sky_eq_path", "Load##eq", "Browse##eq",
			sky.GetAvailableEquirects(), sky.GetEquirectPath(),
			m_SkyEquirectPathBuffer, sizeof(m_SkyEquirectPathBuffer), m_LastSyncedSkyEquirectPath,
			ESkyBrowseTarget::Equirect, kEqFilter, ARRAY_SIZE(kEqFilter), &KSkyBox::SetEquirectPath);
	}
	else if (sky.GetSourceType() == SKY_SOURCE_SIX_FACE)
	{
		static constexpr wchar_t kFaceFilter[] = L"Image Files (*.png;*.jpg;*.jpeg;*.tga;*.hdr;*.exr)\0*.png;*.jpg;*.jpeg;*.tga;*.hdr;*.exr\0All Files\0*.*\0\0";
		ImGui::BeginDisabled(dialogBusy);
		if (ImGui::Button("Auto-Match 6 Faces from Any Face..."))
		{
			g_SkyFileDialog.Launch(ESkyBrowseTarget::AutoMatchSixFace, 0, kFaceFilter, ARRAY_SIZE(kFaceFilter));
		}
		ImGui::EndDisabled();
		HelpTooltip("Pick any one face named with posx/negx/..., px/nx/..., right/left/..., or rt/lf/... to auto-load all 6 faces.");

		const auto& facePaths = sky.GetSixFacePaths();
		for (uint32_t f = 0; f < 6; ++f)
		{
			ImGui::PushID(static_cast<int>(f));
			ImGui::AlignTextToFramePadding();
			ImGui::Text("%-11s", KSkyBox::kSixFaceLabels[f]);
			ImGui::SameLine();
			std::string display = facePaths[f].empty() ? "<Unassigned>" : TruncatePathTailUtf8(facePaths[f], 36);
			ImGui::TextDisabled("%s", display.c_str());
			ImGui::SameLine();
			ImGui::BeginDisabled(dialogBusy);
			if (ImGui::SmallButton("Browse"))
			{
				g_SkyFileDialog.Launch(ESkyBrowseTarget::SixFaceSlot, f, kFaceFilter, ARRAY_SIZE(kFaceFilter));
			}
			ImGui::EndDisabled();
			ImGui::PopID();
		}
	}

	ImGui::SeparatorText("Skybox Appearance");
	if (BeginPropertyGrid("SkyBoxAppearGrid"))
	{
		BeginPropertyRow("Yaw Rotation", "Rotate skybox and IBL around the vertical Y axis in real time.");
		float yaw = sky.GetYawDegrees();
		if (ImGui::SliderFloat("##sky_yaw", &yaw, -180.0f, 180.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp))
		{
			sky.SetYawDegrees(yaw);
		}

		BeginPropertyRow("Intensity", "Linear brightness multiplier applied to both sky background and IBL.");
		float intensity = sky.GetIntensity();
		if (ImGui::SliderFloat("##sky_intensity", &intensity, 0.0f, 8.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
		{
			sky.SetIntensity(intensity);
		}
		EndPropertyGrid();
	}

	bool autoSrgb = sky.GetAutoSRGB();
	if (PropertyCheckbox("Auto sRGB to Linear (LDR)", &autoSrgb, "Automatically linearize 8-bit UNORM images while keeping HDR/KTX linear."))
	{
		sky.SetAutoSRGB(autoSrgb);
	}
	if (!autoSrgb)
	{
		bool forceSrgb = sky.GetForceSRGBToLinear();
		if (PropertyCheckbox("Force sRGB to Linear", &forceSrgb))
		{
			sky.SetForceSRGBToLinear(forceSrgb);
		}
	}

	if (!sky.GetLastStatus().empty())
	{
		HelpTextWrapped("%s", sky.GetLastStatus().c_str());
	}
}

void KRenderImGui::DrawSkyAtmosphereControls()
{
	auto& atmo = KRenderGlobal::SkyAtmosphere;

	static const char* kPresetNames[ATMO_PRESET_COUNT] = {
		"Clear Day",
		"Golden Hour",
		"Sunset",
		"Twilight (Blue Hour)",
		"Starry Night",
		"High Altitude (14 km)",
		"Mars"
	};

	if (BeginPropertyGrid("AtmoPresetGrid"))
	{
		BeginPropertyRow("Preset");
		const int activePreset = atmo.GetActivePreset();
		const char* preview = (activePreset >= 0 && activePreset < ATMO_PRESET_COUNT) ? kPresetNames[activePreset] : "Custom";
		if (ImGui::BeginCombo("##atmo_preset", preview))
		{
			for (int i = 0; i < ATMO_PRESET_COUNT; ++i)
			{
				const bool selected = (activePreset == i);
				if (ImGui::Selectable(kPresetNames[i], selected))
				{
					atmo.ApplyPreset(static_cast<ESkyAtmospherePreset>(i));
				}
				if (selected) ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}
		EndPropertyGrid();
	}

	ImGui::SeparatorText("Time of Day & Sun");
	bool useToD = atmo.GetUseTimeOfDay();
	if (PropertyCheckbox("Use 24h Time of Day", &useToD, "Drive sun position from 0-24h clock instead of manual elevation."))
	{
		atmo.SetUseTimeOfDay(useToD);
	}

	if (atmo.GetUseTimeOfDay())
	{
		float tod = atmo.GetTimeOfDayHours();
		const float safeTod = std::isfinite(tod) ? std::fmod(std::fmod(tod, 24.0f) + 24.0f, 24.0f) : 0.0f;
		const int hours = static_cast<int>(safeTod) % 24;
		const int mins = static_cast<int>((safeTod - std::floor(safeTod)) * 60.0f) % 60;
		char timeBuf[32];
		std::snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d", hours, mins);

		if (BeginPropertyGrid("AtmoToDGrid"))
		{
			BeginPropertyRow("Time of Day");
			if (ImGui::SliderFloat("##atmo_tod", &tod, 0.0f, 24.0f, timeBuf, ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetTimeOfDayHours(tod);
			}

			BeginPropertyRow("Cycle Speed", "In-game hours advanced per real second when Auto Cycle is enabled.");
			float speed = atmo.GetTimeOfDaySpeed();
			if (ImGui::SliderFloat("##atmo_tod_speed", &speed, 0.0f, 6.0f, "%.2f h/s", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetTimeOfDaySpeed(speed);
			}

			BeginPropertyRow("Latitude Tilt");
			float lat = atmo.GetLatitudeDeg();
			if (ImGui::SliderFloat("##atmo_lat", &lat, -80.0f, 80.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetLatitudeDeg(lat);
			}

			BeginPropertyRow("Azimuth Offset");
			float az = atmo.GetSunAzimuthDeg();
			if (ImGui::SliderFloat("##atmo_az", &az, 0.0f, 360.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetSunAzimuthDeg(az);
			}
			EndPropertyGrid();
		}

		bool autoToD = atmo.GetAutoTimeOfDay();
		if (PropertyCheckbox("Auto Cycle Time", &autoToD, "Continuously advance Time of Day for live day-night transition."))
		{
			atmo.SetAutoTimeOfDay(autoToD);
		}
	}
	else if (BeginPropertyGrid("AtmoManualSunGrid"))
	{
		BeginPropertyRow("Sun Elevation");
		float elev = atmo.GetSunElevationDeg();
		if (ImGui::SliderFloat("##atmo_elev", &elev, -30.0f, 89.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp))
		{
			atmo.SetSunElevationDeg(elev);
		}

		BeginPropertyRow("Sun Azimuth");
		float az = atmo.GetSunAzimuthDeg();
		if (ImGui::SliderFloat("##atmo_manual_az", &az, 0.0f, 360.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp))
		{
			atmo.SetSunAzimuthDeg(az);
		}
		EndPropertyGrid();
	}

	bool driveSun = atmo.GetDrivePrimarySun();
	if (PropertyCheckbox("Drive Primary Sun & CSM", &driveSun, "Sync the single primary directional light and CSM shadow direction with the sky sun."))
	{
		atmo.SetDrivePrimarySun(driveSun);
	}
	bool driveSunColor = atmo.GetDriveSunColor();
	if (PropertyCheckbox("Atmospheric Sun Color", &driveSunColor, "Tint and attenuate direct sunlight by physical atmospheric transmittance."))
	{
		atmo.SetDriveSunColor(driveSunColor);
	}
	bool rtIBL = atmo.GetRealtimeIBLUpdate();
	if (PropertyCheckbox("Real-time IBL Capture", &rtIBL, "Capture sky atmosphere into the unified cubemap and update IBL/reflections/GI live."))
	{
		atmo.SetRealtimeIBLUpdate(rtIBL);
	}

	if (BeginPropertyGrid("AtmoSunRadianceGrid"))
	{
		BeginPropertyRow("Direct Sun Intensity");
		float directSun = atmo.GetDirectSunIntensity();
		if (ImGui::SliderFloat("##atmo_direct_sun", &directSun, 0.0f, 12.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
		{
			atmo.SetDirectSunIntensity(directSun);
		}

		BeginPropertyRow("Sky Luminance");
		float skyLum = atmo.GetSkyLuminanceScale();
		if (ImGui::SliderFloat("##atmo_sky_lum", &skyLum, 0.5f, 30.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp))
		{
			atmo.SetSkyLuminanceScale(skyLum);
		}

		BeginPropertyRow("Sun Color");
		glm::vec3 sunCol = atmo.GetSunColor();
		if (ImGui::ColorEdit3("##atmo_sun_col", &sunCol.x))
		{
			atmo.SetSunColor(sunCol);
		}

		BeginPropertyRow("Sun Disk Radius");
		float diskRad = atmo.GetSunDiskAngularRadiusDeg();
		if (ImGui::SliderFloat("##atmo_disk_rad", &diskRad, 0.15f, 3.0f, "%.2f deg", ImGuiSliderFlags_AlwaysClamp))
		{
			atmo.SetSunDiskAngularRadiusDeg(diskRad);
		}

		BeginPropertyRow("Sun Disk Intensity");
		float diskInt = atmo.GetSunDiskIntensity();
		if (ImGui::SliderFloat("##atmo_disk_int", &diskInt, 0.0f, 120.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp))
		{
			atmo.SetSunDiskIntensity(diskInt);
		}

		BeginPropertyRow("Multi-Scattering");
		float msFactor = atmo.GetMultiScatterFactor();
		if (ImGui::SliderFloat("##atmo_ms", &msFactor, 0.0f, 2.5f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
		{
			atmo.SetMultiScatterFactor(msFactor);
		}

		BeginPropertyRow("IBL Angle Threshold");
		float iblThresh = atmo.GetIBLUpdateAngleThresholdDeg();
		if (ImGui::SliderFloat("##atmo_ibl_thresh", &iblThresh, 0.1f, 5.0f, "%.2f deg", ImGuiSliderFlags_AlwaysClamp))
		{
			atmo.SetIBLUpdateAngleThresholdDeg(iblThresh);
		}
		EndPropertyGrid();
	}

	const glm::vec3 txCol = atmo.GetLastTransmittedSunColor();
	ImGui::ColorButton("##atmo_tx_preview", ImVec4(txCol.r, txCol.g, txCol.b, 1.0f),
		ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_NoTooltip, ImVec2(16, 16));
	ImGui::SameLine();
	ImGui::TextDisabled("Transmitted Sun: (%.2f, %.2f, %.2f)", txCol.r, txCol.g, txCol.b);

	if (ImGui::TreeNode("Aerial Perspective"))
	{
		bool aerialEnable = atmo.GetAerialPerspectiveEnable();
		if (PropertyCheckbox("Enable Aerial Perspective", &aerialEnable, "Apply 32x32x32 3D atmospheric perspective LUT to distant scene geometry."))
		{
			atmo.SetAerialPerspectiveEnable(aerialEnable);
		}
		ImGui::BeginDisabled(!atmo.GetAerialPerspectiveEnable());
		if (BeginPropertyGrid("AtmoAerialGrid"))
		{
			BeginPropertyRow("Max Distance");
			float maxDist = atmo.GetAerialMaxDistanceKm();
			if (ImGui::SliderFloat("##atmo_aerial_dist", &maxDist, 1.0f, 128.0f, "%.1f km", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetAerialMaxDistanceKm(maxDist);
			}
			BeginPropertyRow("Distance Scale", "Artistic multiplier for aerial haze density (increase on smaller scenes).");
			float distScale = atmo.GetAerialDistanceScale();
			if (ImGui::SliderFloat("##atmo_aerial_scale", &distScale, 0.0f, 20.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetAerialDistanceScale(distScale);
			}
			EndPropertyGrid();
		}
		ImGui::EndDisabled();
		ImGui::TreePop();
	}

	if (ImGui::TreeNode("Night Sky & Moon"))
	{
		if (BeginPropertyGrid("AtmoNightGrid"))
		{
			BeginPropertyRow("Night Sky Color");
			glm::vec3 nightCol = atmo.GetNightSkyColor();
			if (ImGui::ColorEdit3("##atmo_night_col", &nightCol.x))
			{
				atmo.SetNightSkyColor(nightCol);
			}
			BeginPropertyRow("Night Ambient");
			float nightInt = atmo.GetNightSkyIntensity();
			if (ImGui::SliderFloat("##atmo_night_int", &nightInt, 0.0f, 5.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetNightSkyIntensity(nightInt);
			}
			BeginPropertyRow("Starfield");
			float starInt = atmo.GetStarIntensity();
			if (ImGui::SliderFloat("##atmo_stars", &starInt, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetStarIntensity(starInt);
			}
			EndPropertyGrid();
		}

		bool moonEn = atmo.GetMoonEnable();
		if (PropertyCheckbox("Enable Moon", &moonEn))
		{
			atmo.SetMoonEnable(moonEn);
		}
		if (atmo.GetMoonEnable() && BeginPropertyGrid("AtmoMoonGrid"))
		{
			BeginPropertyRow("Moon Brightness");
			float moonInt = atmo.GetMoonIntensity();
			if (ImGui::SliderFloat("##atmo_moon_int", &moonInt, 0.0f, 5.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetMoonIntensity(moonInt);
			}
			BeginPropertyRow("Moon Direct Light");
			float moonDir = atmo.GetMoonDirectIntensity();
			if (ImGui::SliderFloat("##atmo_moon_dir", &moonDir, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetMoonDirectIntensity(moonDir);
			}
			EndPropertyGrid();
		}
		ImGui::TreePop();
	}

	if (ImGui::TreeNode("Atmosphere Medium (Advanced)"))
	{
		if (BeginPropertyGrid("AtmoMediumGrid"))
		{
			BeginPropertyRow("Rayleigh (x1e-3)");
			glm::vec3 rayScaled = atmo.GetRayleighScattering() * 1000.0f;
			if (ImGui::DragFloat3("##atmo_ray", &rayScaled.x, 0.1f, 0.0f, 100.0f, "%.2f"))
			{
				atmo.SetRayleighScattering(rayScaled * 0.001f);
			}
			BeginPropertyRow("Rayleigh Height");
			float rayH = atmo.GetRayleighScaleHeightKm();
			if (ImGui::SliderFloat("##atmo_ray_h", &rayH, 0.5f, 30.0f, "%.1f km", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetRayleighScaleHeightKm(rayH);
			}

			BeginPropertyRow("Mie Scat (x1e-3)");
			glm::vec3 mieScaled = atmo.GetMieScattering() * 1000.0f;
			if (ImGui::DragFloat3("##atmo_mie", &mieScaled.x, 0.1f, 0.0f, 100.0f, "%.2f"))
			{
				atmo.SetMieScattering(mieScaled * 0.001f);
			}
			BeginPropertyRow("Mie Absorb (x1e-3)");
			float mieAbsScaled = atmo.GetMieAbsorption() * 1000.0f;
			if (ImGui::SliderFloat("##atmo_mie_abs", &mieAbsScaled, 0.0f, 50.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetMieAbsorption(mieAbsScaled * 0.001f);
			}
			BeginPropertyRow("Mie Height");
			float mieH = atmo.GetMieScaleHeightKm();
			if (ImGui::SliderFloat("##atmo_mie_h", &mieH, 0.1f, 12.0f, "%.2f km", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetMieScaleHeightKm(mieH);
			}
			BeginPropertyRow("Mie Phase g");
			float mieG = atmo.GetMiePhaseG();
			if (ImGui::SliderFloat("##atmo_mie_g", &mieG, -0.5f, 0.96f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetMiePhaseG(mieG);
			}

			BeginPropertyRow("Ozone (x1e-3)");
			glm::vec3 ozScaled = atmo.GetOzoneAbsorption() * 1000.0f;
			if (ImGui::DragFloat3("##atmo_ozone", &ozScaled.x, 0.05f, 0.0f, 20.0f, "%.3f"))
			{
				atmo.SetOzoneAbsorption(ozScaled * 0.001f);
			}
			BeginPropertyRow("Ground Albedo");
			glm::vec3 ground = atmo.GetGroundAlbedo();
			if (ImGui::ColorEdit3("##atmo_ground", &ground.x))
			{
				atmo.SetGroundAlbedo(ground);
			}
			BeginPropertyRow("Camera Altitude");
			float camAlt = atmo.GetCameraAltitudeKm();
			if (ImGui::SliderFloat("##atmo_cam_alt", &camAlt, 0.01f, 40.0f, "%.2f km", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetCameraAltitudeKm(camAlt);
			}
			BeginPropertyRow("World Units / km");
			float unitScale = atmo.GetWorldUnitsPerKm();
			if (ImGui::SliderFloat("##atmo_unit_scale", &unitScale, 10.0f, 100000.0f, "%.0f", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp))
			{
				atmo.SetWorldUnitsPerKm(unitScale);
			}
			EndPropertyGrid();
		}
		ImGui::TreePop();
	}

	DrawVolumetricCloudControls();
}

void KRenderImGui::DrawVolumetricCloudControls()
{
	auto& cloud = KRenderGlobal::VolumetricCloud;

	if (!ImGui::TreeNodeEx("Volumetric Clouds (2K <=1.2ms)", ImGuiTreeNodeFlags_DefaultOpen))
	{
		return;
	}

	bool enable = cloud.GetEnable();
	if (PropertyCheckbox("Enable Volumetric Clouds", &enable, "Real-time Nubis/Hillaire volumetric clouds + high-altitude cirrus + ground/fog cloud shadows."))
	{
		cloud.SetEnable(enable);
	}

	ImGui::BeginDisabled(!cloud.GetEnable());

	auto cloudSlider = [&](const char* label, const char* id, float value, float minV, float maxV, const char* fmt, auto setter, const char* tooltip = nullptr)
	{
		BeginPropertyRow(label, tooltip);
		if (ImGui::SliderFloat(id, &value, minV, maxV, fmt, ImGuiSliderFlags_AlwaysClamp))
		{
			setter(value);
		}
	};

	static const char* kQualityNames[CLOUD_QUALITY_COUNT] = {
		"Low (Ultra Fast ~0.4ms)",
		"Medium (<=1.2ms @ 2K)",
		"High (Cinematic)"
	};
	static const char* kPresetNames[CLOUD_PRESET_COUNT] = {
		"Cumulus Humilis (Fair Scattered)",
		"Cumulus Congestus (Towering Billows)",
		"Cumulonimbus Anvil (Supercell Tower)",
		"Stratocumulus Streets (Wind Lanes)",
		"Altocumulus Mackerel (Rippled Patches)",
		"Stratus Overcast (Brooding Storm)",
		"High Cirrus (Wispy Mares' Tails)",
		"Broken Sunset Layers (3-Tier Sky)"
	};
	static const char* kPatternNames[CLOUD_PRESET_COUNT] = {
		"Scattered Clusters",
		"Convective Towers",
		"Isolated Supercell",
		"Rolling Cloud Streets",
		"Mackerel Wavelets",
		"Undulating Overcast",
		"Sparse Horizon Puffs",
		"Broken Multi-Layer"
	};
	static const char* kDebugNames[CLOUD_DEBUG_COUNT] = {
		"Final Composite",
		"Clouds Only",
		"Transmittance",
		"Weather Map (R:Cov G:Type A:Cirrus)",
		"Cloud Shadow Map (512x512)"
	};

	if (BeginPropertyGrid("CloudCoreGrid"))
	{
		BeginPropertyRow("Quality Budget", "Caps internal trace/history grid to stay within the <=1.2 ms @ 2K GPU budget.");
		int qual = static_cast<int>(cloud.GetQuality());
		if (ImGui::Combo("##cloud_qual", &qual, kQualityNames, CLOUD_QUALITY_COUNT))
		{
			cloud.SetQuality(static_cast<EVolumetricCloudQuality>(qual));
		}

		BeginPropertyRow("Cloud Formation", "Select from 8 distinct meteorological cloud formations (changes macro weather pattern, 3D vertical shaping, and multi-layer balance).");
		const int activePreset = cloud.GetActivePreset();
		const char* presetPreview = (activePreset >= 0 && activePreset < CLOUD_PRESET_COUNT) ? kPresetNames[activePreset] : "Custom";
		if (ImGui::BeginCombo("##cloud_preset", presetPreview))
		{
			for (int i = 0; i < CLOUD_PRESET_COUNT; ++i)
			{
				const bool selected = (activePreset == i);
				if (ImGui::Selectable(kPresetNames[i], selected))
				{
					cloud.ApplyPreset(static_cast<EVolumetricCloudPreset>(i));
				}
				if (selected) ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}

		BeginPropertyRow("Weather Pattern", "Macro 2D weather layout generator (independent of fine-tuned sliders).");
		int patternMode = cloud.GetWeatherPatternMode();
		if (ImGui::Combo("##cloud_pattern", &patternMode, kPatternNames, CLOUD_PRESET_COUNT))
		{
			cloud.SetWeatherPatternMode(patternMode);
		}

		BeginPropertyRow("Debug View");
		int dbg = static_cast<int>(cloud.GetDebugView());
		if (ImGui::Combo("##cloud_dbg", &dbg, kDebugNames, CLOUD_DEBUG_COUNT))
		{
			cloud.SetDebugView(static_cast<EVolumetricCloudDebugView>(dbg));
		}
		EndPropertyGrid();
	}

	ImGui::TextDisabled("Grid: History %ux%u | Trace %ux%u (2x2 Bayer)",
		cloud.GetHistoryWidth(), cloud.GetHistoryHeight(),
		cloud.GetTraceWidth(), cloud.GetTraceHeight());

	bool syncIBL = cloud.GetSyncCloudsToIBL();
	if (PropertyCheckbox("Sync Clouds to IBL & Reflections", &syncIBL, "Composite volumetric clouds into EnvCubeMap so reflections & SDFGI respond to cloud cover."))
	{
		cloud.SetSyncCloudsToIBL(syncIBL);
	}

	if (BeginPropertyGrid("CloudShapeGrid"))
	{
		cloudSlider("Coverage", "##cloud_cov", cloud.GetCoverage(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetCoverage(v); });
		cloudSlider("Cloud Type", "##cloud_type", cloud.GetCloudType(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetCloudType(v); }, "0 = Flat Stratus, 0.5 = Stratocumulus, 1 = Towering Cumulus.");
		cloudSlider("Density", "##cloud_dens", cloud.GetDensityScale(), 0.005f, 0.25f, "%.3f", [&](float v) { cloud.SetDensityScale(v); });
		cloudSlider("Edge Erosion", "##cloud_eros", cloud.GetErosionStrength(), 0.0f, 0.85f, "%.2f", [&](float v) { cloud.SetErosionStrength(v); });
		cloudSlider("Curl Turbulence", "##cloud_curl", cloud.GetCurlStrength(), 0.0f, 0.60f, "%.2f", [&](float v) { cloud.SetCurlStrength(v); });
		cloudSlider("Anvil Top Spread", "##cloud_anvil", cloud.GetAnvilFactor(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetAnvilFactor(v); }, "Cumulonimbus upper-level anvil spread near the cloud ceiling.");
		cloudSlider("Macro Clumping", "##cloud_clump", cloud.GetMacroClumping(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetMacroClumping(v); }, "Higher values create large clear-sky voids beside dense organic cloud clusters.");
		cloudSlider("Height Variation", "##cloud_hvar", cloud.GetHeightVariation(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetHeightVariation(v); }, "Randomizes per-cloud ceiling height so clouds never form a uniform flat shelf.");
		cloudSlider("Billow Crispness", "##cloud_crisp", cloud.GetBillowCrispness(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetBillowCrispness(v); }, "Sharpens cauliflower ridges and multi-scale volumetric carving.");
		cloudSlider("Wind Shear Lean", "##cloud_shear", cloud.GetWindShearLean(), 0.0f, 2.0f, "%.2f", [&](float v) { cloud.SetWindShearLean(v); }, "Downwind vertical tilt of convective cloud towers.");
		cloudSlider("Mid Altocumulus", "##cloud_midcov", cloud.GetMidLayerCoverage(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetMidLayerCoverage(v); }, "Mid-altitude rippled altocumulus / mackerel sheet coverage (~5.5 km).");
		cloudSlider("Bottom Altitude", "##cloud_bot", cloud.GetBottomAltitudeKm(), 0.2f, 12.0f, "%.2f km", [&](float v) { cloud.SetBottomAltitudeKm(v); });
		cloudSlider("Top Altitude", "##cloud_top", cloud.GetTopAltitudeKm(), cloud.GetBottomAltitudeKm() + 0.5f, 18.0f, "%.2f km", [&](float v) { cloud.SetTopAltitudeKm(v); });
		EndPropertyGrid();
	}

	if (ImGui::TreeNodeEx("Randomness & Procedural Noise", ImGuiTreeNodeFlags_DefaultOpen))
	{
		if (ImGui::Button("Randomize Sky Seeds")) cloud.RandomizeSeeds();
		HelpTooltip("Roll fresh random seeds for Weather2D, 3D Shape, 3D Detail, 2D Curl, and spatial offset.");
		ImGui::SameLine();
		if (ImGui::Button("Reset Seeds")) cloud.ResetRandomDefaults();
		HelpTooltip("Restore default procedural seeds, domain warp, cluster chaos, and zero spatial offset.");

		if (BeginPropertyGrid("CloudRandomGrid"))
		{
			cloudSlider("Weather Seed", "##cloud_seed_w", cloud.GetWeatherSeed(), 0.0f, 1000.0f, "%.1f", [&](float v) { cloud.SetWeatherSeed(v); }, "Random seed for 2D macro cloud layout, synoptic fronts, and cirrus bands.");
			cloudSlider("3D Shape Seed", "##cloud_seed_s", cloud.GetShapeNoiseSeed(), 0.0f, 1000.0f, "%.1f", [&](float v) { cloud.SetShapeNoiseSeed(v); }, "Random seed for the 128^3 Perlin-Worley 3D cauliflower cloud skeleton.");
			cloudSlider("3D Detail Seed", "##cloud_seed_d", cloud.GetDetailNoiseSeed(), 0.0f, 1000.0f, "%.1f", [&](float v) { cloud.SetDetailNoiseSeed(v); }, "Random seed for the 32^3 high-frequency Worley edge-erosion detail noise.");
			cloudSlider("2D Curl Seed", "##cloud_seed_c", cloud.GetCurlNoiseSeed(), 0.0f, 1000.0f, "%.1f", [&](float v) { cloud.SetCurlNoiseSeed(v); }, "Random seed for the 128^2 divergence-free curl turbulence field.");
			cloudSlider("Domain Warp", "##cloud_dwarp", cloud.GetDomainWarpStrength(), 0.0f, 2.0f, "%.2f", [&](float v) { cloud.SetDomainWarpStrength(v); }, "Controls multi-scale weather domain warping (0 = calm, 2 = wildly organic fronts).");
			cloudSlider("Cluster Chaos", "##cloud_chaos", cloud.GetClusterChaos(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetClusterChaos(v); }, "Balances giant uniform cloud banks vs chaotic multi-scale clusters & detached puffs.");
			BeginPropertyRow("Sky Offset X/Z", "Manually shift the cloud field in world km to frame any formation in front of camera.");
			glm::vec2 wOff = cloud.GetWeatherOffsetKm();
			if (ImGui::DragFloat2("##cloud_woff", &wOff.x, 0.5f, -120.0f, 120.0f, "%.1f km"))
			{
				cloud.SetWeatherOffsetKm(wOff);
			}
			cloudSlider("Weather Tile Scale", "##cloud_wscale", cloud.GetWeatherScaleKm(), 8.0f, 160.0f, "%.0f km", [&](float v) { cloud.SetWeatherScaleKm(v); }, "World size of one macro weather map tile.");
			cloudSlider("3D Shape Scale", "##cloud_sscale", cloud.GetShapeScaleKm(), 1.0f, 24.0f, "%.2f km", [&](float v) { cloud.SetShapeScaleKm(v); }, "World repeat scale of primary 3D Perlin-Worley cauliflower domes.");
			cloudSlider("3D Detail Scale", "##cloud_dscale", cloud.GetDetailScaleKm(), 0.20f, 4.0f, "%.2f km", [&](float v) { cloud.SetDetailScaleKm(v); }, "World repeat scale of fine 3D Worley wispy edge erosion.");
			EndPropertyGrid();
		}
		ImGui::TreePop();
	}

	if (ImGui::TreeNode("Lighting & Multi-Scattering"))
	{
		if (BeginPropertyGrid("CloudLightGrid"))
		{
			cloudSlider("Silver Lining g", "##cloud_sl", cloud.GetSilverLiningG(), 0.10f, 0.96f, "%.2f", [&](float v) { cloud.SetSilverLiningG(v); });
			cloudSlider("Back-Scatter g", "##cloud_bs", cloud.GetBackScatterG(), -0.85f, 0.0f, "%.2f", [&](float v) { cloud.SetBackScatterG(v); });
			cloudSlider("Multi-Scatter Energy", "##cloud_msa", cloud.GetMultiScatterAtten(), 0.10f, 0.90f, "%.2f", [&](float v) { cloud.SetMultiScatterAtten(v); });
			cloudSlider("Multi-Scatter Ext", "##cloud_mse", cloud.GetMultiScatterExt(), 0.10f, 0.90f, "%.2f", [&](float v) { cloud.SetMultiScatterExt(v); });
			cloudSlider("Ambient Sky Light", "##cloud_amb", cloud.GetAmbientIntensity(), 0.0f, 3.0f, "%.2f", [&](float v) { cloud.SetAmbientIntensity(v); });
			cloudSlider("Ground Bounce", "##cloud_gb", cloud.GetGroundBounceScale(), 0.0f, 1.5f, "%.2f", [&](float v) { cloud.SetGroundBounceScale(v); });
			cloudSlider("Powder Contrast", "##cloud_pow", cloud.GetPowderStrength(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetPowderStrength(v); });
			cloudSlider("Rain Core Darkening", "##cloud_wet", cloud.GetWetnessDarkening(), 0.0f, 0.85f, "%.2f", [&](float v) { cloud.SetWetnessDarkening(v); });
			EndPropertyGrid();
		}
		ImGui::TreePop();
	}

	if (ImGui::TreeNodeEx("Dynamic Motion & Evolution", ImGuiTreeNodeFlags_DefaultOpen))
	{
		bool animWind = cloud.GetAnimateWind();
		if (PropertyCheckbox("Animate Cloud Motion", &animWind, "Master toggle for live wind advection, convective updraft boiling, curl swirling, and weather evolution."))
		{
			cloud.SetAnimateWind(animWind);
		}

		ImGui::BeginDisabled(!cloud.GetAnimateWind());
		if (BeginPropertyGrid("CloudMotionGrid"))
		{
			cloudSlider("Motion Time Scale", "##cloud_mscale", cloud.GetMotionTimeScale(), 0.0f, 10.0f, "%.2fx", [&](float v) { cloud.SetMotionTimeScale(v); }, "Master speed / cinematic time-lapse multiplier (0 = frozen, 1 = real-time, 10 = time-lapse).");
			cloudSlider("Wind Speed", "##cloud_wind", cloud.GetWindSpeedMps(), 0.0f, 120.0f, "%.1f m/s", [&](float v) { cloud.SetWindSpeedMps(v); }, "Horizontal advection speed of the primary cumulus layer.");
			cloudSlider("Wind Direction", "##cloud_wind_ang", cloud.GetWindAngleDeg(), 0.0f, 360.0f, "%.0f deg", [&](float v) { cloud.SetWindAngleDeg(v); }, "Primary wind azimuth angle.");
			cloudSlider("Updraft Boil Speed", "##cloud_updraft", cloud.GetUpdraftSpeedMps(), -15.0f, 30.0f, "%.1f m/s", [&](float v) { cloud.SetUpdraftSpeedMps(v); }, "Vertical convective rise speed causing cumulus turrets to visibly billow & boil upward.");
			cloudSlider("Detail Morph Speed", "##cloud_dmorph", cloud.GetDetailMorphSpeed(), 0.0f, 3.0f, "%.2f", [&](float v) { cloud.SetDetailMorphSpeed(v); }, "Internal 3D cauliflower wisp evolution & fraying speed.");
			cloudSlider("Curl Swirl Speed", "##cloud_cswirl", cloud.GetCurlEvolutionSpeed(), 0.0f, 3.0f, "%.2f", [&](float v) { cloud.SetCurlEvolutionSpeed(v); }, "Speed of animated 2D curl turbulence eddies twisting cloud edges.");
			cloudSlider("Weather Evolution", "##cloud_wevol", cloud.GetWeatherEvolutionSpeed(), 0.0f, 2.0f, "%.2f", [&](float v) { cloud.SetWeatherEvolutionSpeed(v); }, "Slow synoptic pressure wave causing cloud banks to form & dissipate over time.");
			cloudSlider("Altitude Shear Speed", "##cloud_shmul", cloud.GetWindShearSpeedMul(), 0.5f, 3.0f, "%.2fx", [&](float v) { cloud.SetWindShearSpeedMul(v); }, "Upper-cloud wind speed multiplier relative to cloud base.");
			cloudSlider("Altitude Shear Angle", "##cloud_shang", cloud.GetWindShearAngleDeg(), -90.0f, 90.0f, "%.0f deg", [&](float v) { cloud.SetWindShearAngleDeg(v); }, "Ekman wind-direction veering with altitude.");
			cloudSlider("Mid-Layer Wind Mul", "##cloud_mmul", cloud.GetMidLayerWindMul(), 0.0f, 4.0f, "%.2fx", [&](float v) { cloud.SetMidLayerWindMul(v); }, "Drift speed multiplier for ~5.5 km Altocumulus / Mackerel layer.");
			cloudSlider("Cirrus Jet-Stream Mul", "##cloud_cmul", cloud.GetCirrusWindMul(), 0.0f, 5.0f, "%.2fx", [&](float v) { cloud.SetCirrusWindMul(v); }, "Drift speed multiplier for ~9 km High Cirrus ice-crystal layer.");
			EndPropertyGrid();
		}
		ImGui::EndDisabled();
		ImGui::TreePop();
	}

	if (ImGui::TreeNode("High-Altitude Cirrus & Temporal"))
	{
		if (BeginPropertyGrid("CloudCirrusWindGrid"))
		{
			cloudSlider("Cirrus Coverage", "##cloud_ccov", cloud.GetCirrusCoverage(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetCirrusCoverage(v); });
			cloudSlider("Cirrus Density", "##cloud_cdens", cloud.GetCirrusDensity(), 0.0f, 1.5f, "%.2f", [&](float v) { cloud.SetCirrusDensity(v); });
			cloudSlider("Cirrus Altitude", "##cloud_calt", cloud.GetCirrusAltitudeKm(), 5.0f, 18.0f, "%.1f km", [&](float v) { cloud.SetCirrusAltitudeKm(v); });
			cloudSlider("Cirrus Scale", "##cloud_cscale", cloud.GetCirrusScaleKm(), 8.0f, 100.0f, "%.0f km", [&](float v) { cloud.SetCirrusScaleKm(v); });
			cloudSlider("Temporal Stability", "##cloud_tblend", cloud.GetTemporalBlend(), 0.0f, 0.97f, "%.3f", [&](float v) { cloud.SetTemporalBlend(v); });
			EndPropertyGrid();
		}
		ImGui::TreePop();
	}

	if (ImGui::TreeNode("Cloud Shadows (Ground, SDFGI & God Rays)"))
	{
		bool shEn = cloud.GetCloudShadowEnable();
		if (PropertyCheckbox("Enable Cloud Shadows", &shEn, "Project 512x512 texel-snapped cloud shadows onto terrain, SDFGI bounce lighting, and VolumetricFog god rays."))
		{
			cloud.SetCloudShadowEnable(shEn);
		}
		ImGui::BeginDisabled(!cloud.GetCloudShadowEnable());
		if (BeginPropertyGrid("CloudShadowGrid"))
		{
			cloudSlider("Shadow Strength", "##cloud_sh_str", cloud.GetCloudShadowStrength(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetCloudShadowStrength(v); });
			cloudSlider("Coverage Radius", "##cloud_sh_rad", cloud.GetCloudShadowRadiusKm(), 1.0f, 24.0f, "%.1f km", [&](float v) { cloud.SetCloudShadowRadiusKm(v); }, "Half-extent of the orthographic cloud shadow map around camera.");
			cloudSlider("Penumbra Softness", "##cloud_sh_soft", cloud.GetCloudShadowSoftness(), 0.0f, 1.0f, "%.2f", [&](float v) { cloud.SetCloudShadowSoftness(v); });
			cloudSlider("Shadow Contrast", "##cloud_sh_con", cloud.GetCloudShadowContrast(), 0.4f, 2.5f, "%.2f", [&](float v) { cloud.SetCloudShadowContrast(v); });
			cloudSlider("Ambient Shadow Floor", "##cloud_sh_floor", cloud.GetCloudShadowMinFloor(), 0.0f, 0.75f, "%.2f", [&](float v) { cloud.SetCloudShadowMinFloor(v); });
			EndPropertyGrid();
		}
		ImGui::EndDisabled();
		ImGui::TreePop();
	}

	ImGui::EndDisabled();
	ImGui::TreePop();
}

void KRenderImGui::Run()
{
	// Apply completed async file picker results on the Render Thread
	ESkyBrowseTarget browseTarget = ESkyBrowseTarget::None;
	uint32_t browseSlot = 0;
	std::string browsePath;
	if (g_SkyFileDialog.TryConsume(browseTarget, browseSlot, browsePath))
	{
		auto& sky = KRenderGlobal::SkyBox;
		if (browseTarget == ESkyBrowseTarget::Cubemap) sky.SetCubemapPath(browsePath);
		else if (browseTarget == ESkyBrowseTarget::Equirect) sky.SetEquirectPath(browsePath);
		else if (browseTarget == ESkyBrowseTarget::AutoMatchSixFace) sky.AutoMatchAndLoadSixFaces(browsePath);
		else if (browseTarget == ESkyBrowseTarget::SixFaceSlot) sky.SetSixFacePath(browseSlot, browsePath);
	}

	ApplyFontScale();
	HandleHotkeys();

	KRenderStatistics statistics;
	KRenderGlobal::Statistics.GetAllStatistics(statistics);

	DrawMainMenuBar(statistics);
	DrawInspector(statistics);
	DrawStatsHUD(statistics);
	DrawPopoutWindows();
	m_RequestResetLayout = false;
}
