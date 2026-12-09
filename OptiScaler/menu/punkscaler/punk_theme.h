#pragma once

#include <imgui/imgui.h>
#include <string>

namespace PunkTheme
{
struct Palette
{
    ImVec4 bg;
    ImVec4 bgAlpha;
    ImVec4 surface;
    ImVec4 surfaceAlpha;
    ImVec4 surfaceElev;
    ImVec4 surfaceHover;
    ImVec4 accent;
    ImVec4 accentHover;
    ImVec4 accentActive;
    ImVec4 accentSoft;
    ImVec4 accentBorder;
    ImVec4 accentFg;
    ImVec4 accentText;
    ImVec4 accentUi;
    ImVec4 border;
    ImVec4 borderStrong;
    ImVec4 hairlineTop;
    ImVec4 hairlineCtrl;
    ImVec4 text;
    ImVec4 textSec;
    ImVec4 textMut;
    ImVec4 track;
    ImVec4 barBase;
    ImVec4 statusOk;
    ImVec4 statusWarn;
    ImVec4 statusOff;
    ImVec4 hudBg;
    ImVec4 hudSurface;
};

struct Fonts
{
    ImFont* regular = nullptr;
    ImFont* medium = nullptr;
    ImFont* semibold = nullptr;
    ImFont* metricBig = nullptr;
    ImFont* mono = nullptr;
};

// Loads Inter Regular / Medium / SemiBold (with baked tnum digits) into ImGui's atlas.
void InitFonts(ImGuiIO& io, float baseSize = 14.0f);

// Recomputes all derived colors (borders, hover, contrast text) from Config's 3-slot theme
// (0=Grafito Claro #3B4252, 1=Naranja #F97316, 2=Personalizado) and applies flat matte ImGui style.
void ApplyImGuiStyle();

const Palette& Current();
const Fonts& GetFonts();

// Hex & contrast utilities
bool ParseHex(const std::string& hex, ImVec4& out);
std::string FormatHex(const ImVec4& col);
float ContrastRatio(const ImVec4& a, const ImVec4& b);

// Helper to get active slot colors (bg, surface, accent)
void GetActiveColors(ImVec4& bg, ImVec4& surface, ImVec4& accent);
} // namespace PunkTheme
