#include "pch.h"
#include "punk_theme.h"

#include "fonts/ibm_plex_sans_regular.h"
#include "fonts/ibm_plex_sans_medium.h"
#include "fonts/ibm_plex_sans_semibold.h"
#include "fonts/ibm_plex_mono_regular.h"

#include <Config.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
PunkTheme::Palette g_palette {};
PunkTheme::Fonts g_fonts {};

// Latin Basic + Latin-1 Supplement (áéíóúñÁÉÍÓÚÑ¿¡×·°) + Dashes + Arrows (→) + Bullet
static const ImWchar kSpanishGlyphRanges[] = {
    0x0020, 0x00FF, // Basic Latin + Latin-1 Supplement
    0x2013, 0x2022, // En-dash, Em-dash, quotes, bullet
    0x2190, 0x2193, // Arrows (← ↑ → ↓)
    0,
};

float RelLuminance(const ImVec4& c)
{
    auto lin = [](float v) { return v <= 0.03928f ? (v / 12.92f) : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    return 0.2126f * lin(c.x) + 0.7152f * lin(c.y) + 0.0722f * lin(c.z);
}

float ContrastRatioLum(float l1, float l2)
{
    const float hi = (std::max)(l1, l2);
    const float lo = (std::min)(l1, l2);
    return (hi + 0.05f) / (lo + 0.05f);
}

ImVec4 MixColor(const ImVec4& a, const ImVec4& b, float t, float alpha = 1.0f)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, alpha);
}

ImVec4 EnsureContrast(const ImVec4& base, float bgLum, float surfLum, float minRatio, bool isLight)
{
    auto minContrast = [&](const ImVec4& c)
    {
        const float cl = RelLuminance(c);
        return (std::min)(ContrastRatioLum(cl, bgLum), ContrastRatioLum(cl, surfLum));
    };

    if (minContrast(base) >= minRatio)
        return base;

    const ImVec4 target = isLight ? ImVec4(0.0f, 0.0f, 0.0f, 1.0f) : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    float lo = 0.0f;
    float hi = 0.88f;
    for (int i = 0; i < 18; ++i)
    {
        const float mid = (lo + hi) * 0.5f;
        if (minContrast(MixColor(base, target, mid)) >= minRatio)
            hi = mid;
        else
            lo = mid;
    }
    return MixColor(base, target, hi);
}

ImVec4 WithAlpha(const ImVec4& c, float a) { return ImVec4(c.x, c.y, c.z, std::clamp(a, 0.0f, 1.0f)); }
} // namespace

namespace PunkTheme
{
bool ParseHex(const std::string& hex, ImVec4& out)
{
    std::string s = hex;
    if (!s.empty() && s[0] == '#')
        s.erase(0, 1);
    if (s.size() != 6)
        return false;

    unsigned int r = 0, g = 0, b = 0;
    if (std::sscanf(s.c_str(), "%02x%02x%02x", &r, &g, &b) != 3)
        return false;

    out = ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, 1.0f);
    return true;
}

std::string FormatHex(const ImVec4& col)
{
    const int r = std::clamp(static_cast<int>(std::lround(col.x * 255.0f)), 0, 255);
    const int g = std::clamp(static_cast<int>(std::lround(col.y * 255.0f)), 0, 255);
    const int b = std::clamp(static_cast<int>(std::lround(col.z * 255.0f)), 0, 255);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return buf;
}

float ContrastRatio(const ImVec4& a, const ImVec4& b)
{
    return ContrastRatioLum(RelLuminance(a), RelLuminance(b));
}

void GetActiveColors(ImVec4& bg, ImVec4& surface, ImVec4& accent)
{
    const auto* cfg = Config::Instance();
    const int slot = std::clamp(cfg->PunkThemeSlot.value_or_default(), 0, 2);

    if (slot == 0)
    {
        // Slot 0: Grafito oscuro tonal (#151515 ventana, #1C1C1C cards, #222222 controles, #333333 activos)
        ParseHex("#151515", bg);
        ParseHex("#1C1C1C", surface);
        ParseHex("#333333", accent);
    }
    else if (slot == 1)
    {
        // Slot 1: Naranja PUNK (#F97316)
        ParseHex("#0D0D0D", bg);
        ParseHex("#171717", surface);
        ParseHex("#F97316", accent);
    }
    else
    {
        // Slot 2: Personalizado
        if (!ParseHex(cfg->PunkCustomBg.value_or_default(), bg))
            ParseHex("#151515", bg);
        if (!ParseHex(cfg->PunkCustomSurface.value_or_default(), surface))
            ParseHex("#1C1C1C", surface);
        if (!ParseHex(cfg->PunkCustomAccent.value_or_default(), accent))
            ParseHex("#333333", accent);
    }
}

void InitFonts(ImGuiIO& io, float baseSize)
{
    ImFontAtlas* atlas = io.Fonts;
    atlas->Clear();

    ImFontConfig cfg {};
    cfg.FontDataOwnedByAtlas = false;
    cfg.OversampleH = 2;
    cfg.OversampleV = 2;
    cfg.PixelSnapH = true;

    const float sz = std::clamp(baseSize, 12.0f, 18.0f);

    g_fonts.regular = atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(punk_plex_sans_regular_data),
                                                  static_cast<int>(punk_plex_sans_regular_size), sz, &cfg,
                                                  kSpanishGlyphRanges);
    g_fonts.medium = atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(punk_plex_sans_medium_data),
                                                 static_cast<int>(punk_plex_sans_medium_size), sz, &cfg,
                                                 kSpanishGlyphRanges);
    g_fonts.semibold = atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(punk_plex_sans_semibold_data),
                                                   static_cast<int>(punk_plex_sans_semibold_size), sz, &cfg,
                                                   kSpanishGlyphRanges);
    g_fonts.metricBig = atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(punk_plex_sans_semibold_data),
                                                    static_cast<int>(punk_plex_sans_semibold_size), sz * 1.45f, &cfg,
                                                    kSpanishGlyphRanges);
    g_fonts.mono = atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(punk_plex_mono_regular_data),
                                               static_cast<int>(punk_plex_mono_regular_size), sz * 0.94f, &cfg,
                                               kSpanishGlyphRanges);
    if (g_fonts.mono == nullptr)
        g_fonts.mono = g_fonts.regular;

    if (g_fonts.regular != nullptr)
        io.FontDefault = g_fonts.regular;
}

void ApplyImGuiStyle()
{
    const auto* cfg = Config::Instance();

    ImVec4 bg, surface, accent;
    GetActiveColors(bg, surface, accent);

    const float bgLum = RelLuminance(bg);
    const float surfLum = RelLuminance(surface);
    const float accLum = RelLuminance(accent);
    const bool isLight = bgLum > 0.42f;
    const bool isTonalGraphite =
        !isLight && (std::abs(accent.x - accent.y) < 0.025f && std::abs(accent.y - accent.z) < 0.025f);

    const ImVec4 white(1.0f, 1.0f, 1.0f, 1.0f);
    const ImVec4 black(0.0f, 0.0f, 0.0f, 1.0f);
    const ImVec4 ref = isLight ? (bgLum < surfLum ? bg : surface) : (bgLum > surfLum ? bg : surface);

    const float bgAlpha = std::clamp(cfg->PunkBgOpacity.value_or_default(), 65, 100) / 100.0f;
    const float hudAlpha = std::clamp(cfg->PunkHudOpacity.value_or_default(), 40, 100) / 100.0f;

    g_palette.bg = bg;
    g_palette.bgAlpha = WithAlpha(bg, bgAlpha);
    g_palette.surface = surface;
    g_palette.surfaceAlpha = WithAlpha(surface, (std::min)(1.0f, bgAlpha + 0.02f));
    if (isTonalGraphite)
    {
        ParseHex("#222222", g_palette.surfaceElev);
        ParseHex("#2A2A2A", g_palette.surfaceHover);
        g_palette.accent = accent; // #333333
        ParseHex("#3A3A3A", g_palette.accentHover);
        ParseHex("#404040", g_palette.accentActive);
        ParseHex("#2C2C2C", g_palette.accentSoft);
        ParseHex("#4A4A4A", g_palette.accentBorder);
        ParseHex("#EDEDED", g_palette.accentFg);
        ParseHex("#E6E6E6", g_palette.accentText);
        ParseHex("#D8D8D8", g_palette.accentUi);
    }
    else
    {
        g_palette.surfaceElev = isLight ? MixColor(surface, black, 0.035f) : MixColor(surface, white, 0.035f);
        g_palette.surfaceHover = isLight ? MixColor(surface, black, 0.07f) : MixColor(surface, white, 0.07f);
        g_palette.accent = accent;
        g_palette.accentHover = isLight ? MixColor(accent, white, 0.14f)
                                        : (accLum > 0.35f ? MixColor(accent, black, 0.14f) : MixColor(accent, white, 0.10f));
        g_palette.accentActive = isLight ? MixColor(accent, black, 0.16f)
                                         : (accLum < 0.08f ? MixColor(accent, white, 0.16f) : MixColor(accent, black, 0.16f));
        g_palette.accentSoft = WithAlpha(accent, isLight ? 0.12f : 0.14f);
        g_palette.accentBorder = WithAlpha(accent, 0.55f);

        const ImVec4 darkFg(0.07f, 0.07f, 0.07f, 1.0f);
        const float darkContrast = ContrastRatioLum(accLum, RelLuminance(darkFg));
        const float whiteContrast = ContrastRatioLum(accLum, 1.0f);
        g_palette.accentFg = (darkContrast > whiteContrast) ? darkFg : white;
        g_palette.accentText = EnsureContrast(accent, bgLum, surfLum, 4.5f, isLight);
        g_palette.accentUi = EnsureContrast(accent, bgLum, surfLum, 3.0f, isLight);
    }

    g_palette.border = isLight ? MixColor(ref, black, 0.14f) : ImVec4(0.18f, 0.18f, 0.18f, 1.0f);
    g_palette.borderStrong = isLight ? MixColor(ref, black, 0.25f) : ImVec4(0.25f, 0.25f, 0.25f, 1.0f);
    g_palette.hairlineTop = isLight ? ImVec4(1.0f, 1.0f, 1.0f, 0.65f) : ImVec4(1.0f, 1.0f, 1.0f, 0.045f);
    g_palette.hairlineCtrl = isLight ? ImVec4(1.0f, 1.0f, 1.0f, 0.50f) : ImVec4(1.0f, 1.0f, 1.0f, 0.03f);
    g_palette.text = isLight ? ImVec4(0.09f, 0.095f, 0.11f, 1.0f) : ImVec4(0.925f, 0.925f, 0.925f, 1.0f);
    g_palette.textSec = isLight ? ImVec4(0.28f, 0.30f, 0.34f, 1.0f) : ImVec4(0.620f, 0.620f, 0.620f, 1.0f);
    g_palette.textMut = isLight ? ImVec4(0.39f, 0.41f, 0.45f, 1.0f) : ImVec4(0.490f, 0.490f, 0.490f, 1.0f);
    g_palette.track = isLight ? MixColor(bg, black, 0.11f) : ImVec4(0.133f, 0.133f, 0.133f, 1.0f);
    g_palette.barBase = isLight ? MixColor(bg, black, 0.42f) : ImVec4(0.36f, 0.36f, 0.36f, 1.0f);
    g_palette.statusOk = isTonalGraphite
                             ? ImVec4(0.72f, 0.72f, 0.72f, 1.0f)
                             : (isLight ? ImVec4(0.180f, 0.490f, 0.322f, 1.0f) : ImVec4(0.298f, 0.631f, 0.431f, 1.0f));
    g_palette.statusWarn = isTonalGraphite
                               ? ImVec4(0.58f, 0.58f, 0.58f, 1.0f)
                               : (isLight ? ImVec4(0.71f, 0.384f, 0.09f, 1.0f) : ImVec4(0.82f, 0.541f, 0.231f, 1.0f));
    g_palette.statusOff = isLight ? ImVec4(0.45f, 0.47f, 0.51f, 1.0f) : ImVec4(0.30f, 0.30f, 0.30f, 1.0f);
    g_palette.hudBg = WithAlpha(bg, hudAlpha);
    g_palette.hudSurface = WithAlpha(surface, hudAlpha);

    // Sync MenuBGColorA so MenuBlur backend activates cleanly when MenuOpacity < 100%
    if (auto* mutCfg = Config::Instance())
    {
        mutCfg->MenuBGColorA.set_volatile_value(bgAlpha);
        mutCfg->MenuBGColorR.set_volatile_value(bg.x);
        mutCfg->MenuBGColorG.set_volatile_value(bg.y);
        mutCfg->MenuBGColorB.set_volatile_value(bg.z);
        mutCfg->MenuAccentColorR.set_volatile_value(accent.x);
        mutCfg->MenuAccentColorG.set_volatile_value(accent.y);
        mutCfg->MenuAccentColorB.set_volatile_value(accent.z);
    }

    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle(); // Reset clean

    // Flat matte architectural geometry (exact prototype radii: 4px shell, 3px panel, 2px ctrl)
    style.WindowRounding = 4.0f;
    style.ChildRounding = 3.0f;
    style.FrameRounding = 2.0f;
    style.PopupRounding = 3.0f;
    style.ScrollbarRounding = 1.0f;
    style.GrabRounding = 2.0f;
    style.TabRounding = 2.0f;

    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.TabBorderSize = 1.0f;

    style.WindowPadding = ImVec2(10.0f, 8.0f);
    style.FramePadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    style.CellPadding = ImVec2(8.0f, 5.0f);
    style.ScrollbarSize = 7.0f;
    style.GrabMinSize = 10.0f;
    style.AntiAliasedLines = true;
    style.AntiAliasedFill = true;
    style.HoverStationaryDelay = 0.22f;
    style.HoverDelayShort = 0.30f;
    style.HoverDelayNormal = 0.38f;

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = g_palette.text;
    c[ImGuiCol_TextDisabled] = g_palette.textMut;
    c[ImGuiCol_WindowBg] = g_palette.bgAlpha;
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = WithAlpha(g_palette.bg, 0.98f);
    c[ImGuiCol_Border] = g_palette.borderStrong;
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);

    c[ImGuiCol_FrameBg] = g_palette.surfaceAlpha;
    c[ImGuiCol_FrameBgHovered] = g_palette.surfaceHover;
    c[ImGuiCol_FrameBgActive] = MixColor(g_palette.surfaceHover, g_palette.accent, 0.18f);

    c[ImGuiCol_TitleBg] = g_palette.bgAlpha;
    c[ImGuiCol_TitleBgActive] = g_palette.bgAlpha;
    c[ImGuiCol_TitleBgCollapsed] = g_palette.bgAlpha;
    c[ImGuiCol_MenuBarBg] = g_palette.bgAlpha;

    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = g_palette.borderStrong;
    c[ImGuiCol_ScrollbarGrabHovered] = g_palette.textMut;
    c[ImGuiCol_ScrollbarGrabActive] = g_palette.textSec;

    c[ImGuiCol_CheckMark] = g_palette.accentUi;
    c[ImGuiCol_SliderGrab] = g_palette.text;
    c[ImGuiCol_SliderGrabActive] = g_palette.accentUi;

    c[ImGuiCol_Button] = g_palette.surfaceAlpha;
    c[ImGuiCol_ButtonHovered] = g_palette.surfaceHover;
    c[ImGuiCol_ButtonActive] = MixColor(g_palette.surfaceHover, g_palette.accent, 0.25f);

    c[ImGuiCol_Header] = g_palette.surfaceAlpha;
    c[ImGuiCol_HeaderHovered] = g_palette.surfaceHover;
    c[ImGuiCol_HeaderActive] = MixColor(g_palette.surfaceHover, g_palette.accent, 0.20f);

    c[ImGuiCol_Separator] = g_palette.border;
    c[ImGuiCol_SeparatorHovered] = g_palette.borderStrong;
    c[ImGuiCol_SeparatorActive] = g_palette.accentUi;

    c[ImGuiCol_ResizeGrip] = WithAlpha(g_palette.borderStrong, 0.55f);
    c[ImGuiCol_ResizeGripHovered] = g_palette.textSec;
    c[ImGuiCol_ResizeGripActive] = g_palette.accentUi;

    c[ImGuiCol_Tab] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TabHovered] = g_palette.surfaceAlpha;
    c[ImGuiCol_TabSelected] = g_palette.surfaceAlpha;
    c[ImGuiCol_TabDimmed] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TabDimmedSelected] = g_palette.surfaceAlpha;

    c[ImGuiCol_TableHeaderBg] = g_palette.bg;
    c[ImGuiCol_TableBorderStrong] = g_palette.border;
    c[ImGuiCol_TableBorderLight] = g_palette.border;
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = WithAlpha(g_palette.surface, 0.35f);

    c[ImGuiCol_TextSelectedBg] = WithAlpha(g_palette.accent, 0.35f);
    c[ImGuiCol_NavCursor] = g_palette.accentUi;
}

const Palette& Current() { return g_palette; }
const Fonts& GetFonts() { return g_fonts; }
} // namespace PunkTheme
