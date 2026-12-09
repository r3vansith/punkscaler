#pragma once

#include <imgui/imgui.h>
#include <string>

namespace PunkWidgets
{
// Frame-scoped Clean View state: while dragging a visual slider with PunkCleanView enabled,
// dims the rest of the overlay to ~18% alpha while keeping the active slider row crisp at 100%.
void BeginFrame(double nowMs);
bool IsCleanViewActive();
ImGuiID ActiveCleanViewId();
void PushDimIfCleanView(ImGuiID rowId = 0);
void PopDimIfCleanView(ImGuiID rowId = 0);

// Architectural matte elevation: soft multi-layer perimeter drop shadow + 1px top interior hairline
void DrawShellElevation(ImVec2 winMin, ImVec2 winMax, float rounding = 4.0f);

// Flat toast (bottom-right, 1.8 s, zero modal popups)
void ShowToast(const std::string& message, bool isWarning = false);
void RenderToast(double nowMs);

// Section header: muted title + subtle 1px divider (or right status chip)
void SectionHeader(const char* title, const char* rightText = nullptr);
void SectionHeaderWithChip(const char* title, const char* chipText, const ImVec4& dotColor,
                           bool highlighted = false, const char* chipTooltip = nullptr);

// Flat 2px-radius rectangular switch (30x16px, never pill capsule)
bool Switch(const char* id, bool* value, bool disabled = false);

// Control row with label left and switch right (optional tooltip, optional restart badge)
bool ToggleRow(const char* label, bool* value, bool disabled = false, const char* tooltip = nullptr,
               bool needsRestart = false);

// Unified sunken segmented button group
float CalcSegmentedWidth(const char* const* labels, int count);
bool Segmented(const char* id, int* currentIndex, const char* const* labels, int count, bool disabled = false,
               bool accentSelected = true);

// Instrumented custom slider (4px track, accent fill, default-value tick, crisp thumb + double/right-click reset)
bool SliderFloatRow(const char* label, float* value, float minVal, float maxVal, float defaultVal,
                    const char* fmt = "%.2f", bool cleanView = true, bool disabled = false,
                    const char* tooltip = nullptr);
bool SliderIntRow(const char* label, int* value, int minVal, int maxVal, int defaultVal, const char* fmt = "%d",
                  bool cleanView = true, bool disabled = false, const char* tooltip = nullptr);

// Rich dropdown item with optional right badge and individual hover tooltip (with cursor delay)
struct RichComboItem
{
    const char* label = "";
    const char* badge = nullptr;
    const char* tooltip = nullptr;
    bool available = true;
};

// Styled architectural ComboBox (custom chevron, 1px top hairline, optional status dot, per-item hover tooltip)
bool RichComboInline(const char* id, int* currentIndex, const RichComboItem* items, int itemCount, float width = -1.0f,
                     bool disabled = false, const char* tooltip = nullptr, bool showStatusDot = false);
bool RichComboRow(const char* label, int* currentIndex, const RichComboItem* items, int itemCount,
                  float comboWidth = 280.0f, bool disabled = false, const char* rowTooltip = nullptr,
                  bool needsRestart = false, bool showStatusDot = true);

// Unified right-aligned combo row (label + optional restart badge + hover tooltip on left, styled combo on right)
bool ComboRow(const char* label, int* currentIndex, const char* const* items, int itemCount, float comboWidth = 220.0f,
              bool disabled = false, const char* tooltip = nullptr, bool needsRestart = false);

// Compact 3px hardware meter bar (VRAM / GPU)
void MiniMeter(float fraction, float width = -1.0f, float height = 3.0f, bool useAccent = true);

// Discrete amber tag ONLY for settings that require a restart / reload
void RestartTag(const char* text = "Reiniciar");

// Status dot (6x6px sharp 1px-radius square)
void StatusDot(const ImVec4& color, float size = 6.0f);

// Primary accent button (for "Aplicar" / "Guardar" when dirty)
bool AccentButton(const char* label, const ImVec2& size = ImVec2(0, 0), bool disabled = false);

// Clean tooltip on previous item hover
void ItemTooltip(const char* text);

// Clean key-value metric row
void KeyValueRow(const char* key, const char* value, const ImVec4* valueColor = nullptr);

// Phase 2 shims for embedded upstream DlssNr_Menu (preserves standalone mode, unifies visual style)
bool NrCheckbox(const char* label, bool* value, bool* outFullWidth = nullptr);
bool NrSliderFloat(const char* label, float* value, float minVal, float maxVal, const char* fmt = "%.3f",
                   ImGuiSliderFlags flags = 0);
bool NrSliderInt(const char* label, int* value, int minVal, int maxVal, const char* fmt = "%d",
                 ImGuiSliderFlags flags = 0);
bool NrCombo(const char* label, int* currentIndex, const char* const* items, int itemCount);
bool NrBeginCombo(const char* label, const char* previewValue, ImGuiComboFlags flags = 0,
                  bool* outFullWidth = nullptr);
void NrEndCombo();
void NrSectionHeader(const char* title);
bool NrIsItemDeactivatedAfterEdit();
void AttachLastRowTooltip(const char* text);
void ClearLastRowTooltipTarget();

// Phase 3 collapsible drawer for controls empirically verified unavailable in the active runtime
struct NrUnavailableEntry
{
    std::string label;
    std::string reason;
};
void NrUnavailableDrawer(const NrUnavailableEntry* items, int count);
} // namespace PunkWidgets
