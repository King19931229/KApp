#pragma once
#include <stdint.h>
#include <string>

class KRenderImGui
{
public:
	enum Category
	{
		CAT_VIEW = 0,
		CAT_LIGHTING,
		CAT_GI,
		CAT_EFFECTS,
		CAT_SCENE,
		CAT_SYSTEM,
		CATEGORY_COUNT
	};

	enum PanelId
	{
		PANEL_LIGHTS = 0,
		PANEL_SKY,
		PANEL_CSM,
		PANEL_VOLUMETRIC_FOG,
		PANEL_GLOBAL_SDF,
		PANEL_SDF_GI,
		PANEL_CLIPMAP_GI,
		PANEL_SVO_GI,
		PANEL_REFLECTION,
		PANEL_RTAO,
		PANEL_TAA,
		PANEL_DOF,
		PANEL_HDR,
		PANEL_VIRTUAL_GEOMETRY,
		PANEL_VIRTUAL_TEXTURE,
		PANEL_HIZ_OC,
		PANEL_HARDWARE_OC,
		PANEL_LOD_GPU_SCENE,
		PANEL_PIPELINE,
		PANEL_VULKAN,
		PANEL_UI_OPTIONS,
		PANEL_COUNT
	};

	static constexpr const char* ConfigFile = "render_gui.json";
protected:
	bool m_PanelOpen;
	bool m_PanelCollapsed;
	bool m_ShowStatsHUD;
	bool m_RequestResetLayout;
	bool m_PopoutOpen[PANEL_COUNT];
	bool m_ForceExpand[PANEL_COUNT];
	bool m_ForceCollapse[PANEL_COUNT];
	int m_ActiveTab;
	int m_RequestSwitchTab;
	int m_UIScaleMode;
	int m_PreviousDisplayWidth;
	int m_PreviousDisplayHeight;
	int m_HudPreviousDisplayWidth;
	int m_HudPreviousDisplayHeight;
	int m_PopoutPreviousDisplayWidth;
	int m_PopoutPreviousDisplayHeight;
	float m_LastInspectorLeft;
	float m_LastInspectorWidth;
	char m_SearchBuffer[128];
	std::string m_LastSearchQuery;
	char m_SkyCubePathBuffer[2048];
	std::string m_LastSyncedSkyCubePath;
	char m_SkyEquirectPathBuffer[2048];
	std::string m_LastSyncedSkyEquirectPath;

	void LoadDefaults();
	float GetLogicalUIScale() const;
	void ApplyFontScale();
	void HandleHotkeys();
	void DrawMainMenuBar(const struct KRenderStatistics& statistics);
	void DrawStatsHUD(const struct KRenderStatistics& statistics);
	void DrawInspector(const struct KRenderStatistics& statistics);
	void DrawDiagnosticBanner();
	void DrawOverviewTab(const struct KRenderStatistics& statistics);
	void DrawCategoryTab(Category category);
	void DrawSearchResults();
	void DrawPopoutWindows();
	void DrawPanelSection(PanelId id, bool defaultOpen, bool showCategoryBadge);
	void DrawPanelContents(PanelId id);
	void DrawSkyPanel();
	void DrawSkyBoxControls();
	void DrawSkyAtmosphereControls();
	void DrawPopoutButton(PanelId id);
	bool GetPanelEnabled(PanelId id, bool& hasState) const;
	const char* GetPanelStatusBadge(PanelId id, bool& highlight) const;
	void SetCategoryExpanded(Category category, bool expanded);
	void CloseAllPopouts();
	void JumpToPanel(PanelId id);
public:
	KRenderImGui();
	~KRenderImGui();

	void Open();
	void Exit();
	void Run();

	bool WantCaptureInput() const;
	bool IsPanelOpen() const { return m_PanelOpen; }
	bool IsInspectorExpanded() const { return m_PanelOpen && !m_PanelCollapsed; }
};

extern KRenderImGui GRenderImGui;
