#include "pch.h"
#include "punk_widgets.h"
#include "punk_theme.h"

#include <Config.h>
#include <imgui/imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace
{
ImGuiID g_cleanViewActiveId = 0;
ImGuiID g_cleanViewNextId = 0;
int g_dimStackDepth = 0;

std::string g_toastText;
bool g_toastWarn = false;
double g_toastUntilMs = 0.0;
double g_lastNowMs = 0.0;

// Embedded Neural shim tracking (last row rect for unified row tooltips & instant slider reset)
ImVec2 g_lastRowMin {};
ImVec2 g_lastRowMax {};
ImGuiID g_lastRowWinId = 0;
int g_lastRowFrame = -1;
bool g_lastSliderInstantCommit = false;

float UiScale()
{
    return std::clamp(ImGui::GetFontSize() / 14.0f, 0.75f, 2.0f);
}

ImVec4 MixCol(const ImVec4& a, const ImVec4& b, float t)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

std::string VisibleLabel(const char* label)
{
    if (label == nullptr)
        return {};
    const char* hash = std::strstr(label, "##");
    if (hash == nullptr)
        return std::string(label);
    return std::string(label, static_cast<size_t>(hash - label));
}

void RecordLastRow(ImVec2 rMin, ImVec2 rMax)
{
    g_lastRowMin = rMin;
    g_lastRowMax = rMax;
    g_lastRowWinId = ImGui::GetCurrentWindow() ? ImGui::GetCurrentWindow()->ID : 0;
    g_lastRowFrame = ImGui::GetFrameCount();
}

void ShowStyledTooltip(const char* text)
{
    const auto& pal = PunkTheme::Current();
    ImGui::PushStyleColor(ImGuiCol_PopupBg, pal.bg);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.borderStrong);
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(360.0f * UiScale());
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
    ImGui::PopStyleColor(2);
}
} // namespace

namespace PunkWidgets
{
void BeginFrame(double nowMs)
{
    g_lastNowMs = nowMs;
    g_cleanViewActiveId = g_cleanViewNextId;
    g_cleanViewNextId = 0;
    g_dimStackDepth = 0;
    g_lastRowFrame = -1;
    g_lastSliderInstantCommit = false;
}

bool IsCleanViewActive()
{
    return g_cleanViewActiveId != 0 && Config::Instance()->PunkCleanView.value_or_default();
}

ImGuiID ActiveCleanViewId() { return g_cleanViewActiveId; }

void PushDimIfCleanView(ImGuiID rowId)
{
    if (!IsCleanViewActive())
        return;
    if (rowId != 0 && rowId == g_cleanViewActiveId)
        return;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.16f);
    ++g_dimStackDepth;
}

void PopDimIfCleanView(ImGuiID rowId)
{
    if (!IsCleanViewActive())
        return;
    if (rowId != 0 && rowId == g_cleanViewActiveId)
        return;
    if (g_dimStackDepth > 0)
    {
        ImGui::PopStyleVar();
        --g_dimStackDepth;
    }
}

void DrawShellElevation(ImVec2 winMin, ImVec2 winMax, float rounding)
{
    const auto& pal = PunkTheme::Current();
    if (ImDrawList* bgDl = ImGui::GetBackgroundDrawList())
    {
        static constexpr struct
        {
            float spread;
            float offsetY;
            float alpha;
        } kShadowLayers[] = {
            { 14.0f, 5.0f, 0.07f },
            { 9.0f,  3.0f, 0.11f },
            { 5.0f,  2.0f, 0.16f },
            { 2.0f,  1.0f, 0.22f },
        };
        for (const auto& s : kShadowLayers)
        {
            bgDl->AddRectFilled(ImVec2(winMin.x - s.spread, winMin.y - s.spread * 0.65f + s.offsetY),
                                ImVec2(winMax.x + s.spread, winMax.y + s.spread + s.offsetY),
                                ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, s.alpha)), rounding + s.spread * 0.5f);
        }
    }

    if (ImDrawList* dl = ImGui::GetWindowDrawList())
    {
        dl->AddLine(ImVec2(winMin.x + rounding, winMin.y + 1.0f), ImVec2(winMax.x - rounding, winMin.y + 1.0f),
                    ImGui::GetColorU32(pal.hairlineTop), 1.0f);
    }
}

void ShowToast(const std::string& message, bool isWarning)
{
    g_toastText = message;
    g_toastWarn = isWarning;
    const double baseMs = std::clamp(1400.0 + 45.0 * static_cast<double>(message.size()), 1900.0, 4500.0);
    g_toastUntilMs = g_lastNowMs + (isWarning ? (std::min)(5200.0, baseMs + 600.0) : baseMs);
}

void RenderToast(double nowMs)
{
    if (g_toastText.empty() || nowMs > g_toastUntilMs)
        return;

    const auto& pal = PunkTheme::Current();
    const ImGuiIO& io = ImGui::GetIO();
    const float uiScale = std::clamp(Config::Instance()->PunkUiScale.value_or_default(), 80, 125) / 100.0f;

    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 14.0f, io.DisplaySize.y - 14.0f), ImGuiCond_Always,
                            ImVec2(1.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bg);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.borderStrong);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * uiScale, 6.0f * uiScale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 3.0f);

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##PunkToast", nullptr, flags))
    {
        ImGui::SetWindowFontScale(uiScale);
        StatusDot(g_toastWarn ? pal.statusWarn : pal.statusOk, 6.0f);
        ImGui::SameLine(0.0f, 7.0f * uiScale);
        ImGui::TextUnformatted(g_toastText.c_str());
    }
    ImGui::End();

    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

void StatusDot(const ImVec4& color, float size)
{
    const float s = UiScale();
    const float scaledSz = size * s;
    const float lineH = ImGui::GetTextLineHeight();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float yOff = (lineH - scaledSz) * 0.5f;
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(pos.x, pos.y + yOff),
                                              ImVec2(pos.x + scaledSz, pos.y + yOff + scaledSz),
                                              ImGui::GetColorU32(color), 1.0f);
    ImGui::Dummy(ImVec2(scaledSz, lineH));
}

void SectionHeader(const char* title, const char* rightText)
{
    const auto& pal = PunkTheme::Current();
    const auto& fonts = PunkTheme::GetFonts();

    ImGui::Spacing();
    if (fonts.medium != nullptr)
        ImGui::PushFont(fonts.medium);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();
    if (fonts.medium != nullptr)
        ImGui::PopFont();

    if (rightText != nullptr && rightText[0] != '\0')
    {
        const float textW = ImGui::CalcTextSize(rightText).x;
        ImGui::SameLine();
        const float targetX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - textW;
        if (targetX > ImGui::GetCursorPosX())
            ImGui::SetCursorPosX(targetX);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.textMut);
        ImGui::TextUnformatted(rightText);
        ImGui::PopStyleColor();
    }

    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y), ImVec2(p.x + w, p.y), ImGui::GetColorU32(pal.border), 1.0f);
    ImGui::Dummy(ImVec2(0.0f, 3.0f));
}

void SectionHeaderWithChip(const char* title, const char* chipText, const ImVec4& dotColor, bool highlighted,
                           const char* chipTooltip)
{
    const auto& pal = PunkTheme::Current();
    const auto& fonts = PunkTheme::GetFonts();
    const float s = UiScale();

    ImGui::Spacing();
    const float lineH = ImGui::GetTextLineHeight();
    const float padY = 2.0f * s;
    const float chipH = lineH + padY * 2.0f;
    const float startY = ImGui::GetCursorPosY();

    if (fonts.medium != nullptr)
        ImGui::PushFont(fonts.medium);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
    ImGui::SetCursorPosY(startY + padY);
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();
    if (fonts.medium != nullptr)
        ImGui::PopFont();

    if (chipText != nullptr && chipText[0] != '\0')
    {
        ImFont* chipFont = (highlighted && fonts.medium != nullptr) ? fonts.medium : ImGui::GetFont();
        if (highlighted && fonts.medium != nullptr)
            ImGui::PushFont(fonts.medium);
        const ImVec2 txtSz = ImGui::CalcTextSize(chipText);
        if (highlighted && fonts.medium != nullptr)
            ImGui::PopFont();

        const float dotSz = 5.5f * s;
        const float gap = 6.0f * s;
        const float padX = 7.0f * s;
        const float chipW = padX * 2.0f + dotSz + gap + txtSz.x;

        ImGui::SameLine();
        const float targetX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - chipW;
        if (targetX > ImGui::GetCursorPosX())
            ImGui::SetCursorPosX(targetX);
        ImGui::SetCursorPosY(startY);

        const ImVec2 cMin = ImGui::GetCursorScreenPos();
        const ImVec2 cMax(cMin.x + chipW, cMin.y + chipH);
        ImGui::PushID(title);
        ImGui::InvisibleButton("##secChip", ImVec2(chipW, chipH));
        if (chipTooltip != nullptr && chipTooltip[0] != '\0')
            ItemTooltip(chipTooltip);
        ImGui::PopID();

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec4 fill = highlighted ? MixCol(pal.surface, dotColor, 0.08f) : pal.surface;
        const ImVec4 brd = highlighted ? ImVec4(dotColor.x, dotColor.y, dotColor.z, 0.42f) : pal.border;
        const ImVec4 txtCol = highlighted ? pal.text : pal.textSec;

        dl->AddRectFilled(cMin, cMax, ImGui::GetColorU32(fill), 2.0f);
        dl->AddRect(cMin, cMax, ImGui::GetColorU32(brd), 2.0f);
        dl->AddLine(ImVec2(cMin.x + 2.0f, cMin.y + 1.0f), ImVec2(cMax.x - 2.0f, cMin.y + 1.0f),
                    ImGui::GetColorU32(pal.hairlineCtrl), 1.0f);

        const float dotX = cMin.x + padX;
        const float dotY = cMin.y + (chipH - dotSz) * 0.5f;
        dl->AddRectFilled(ImVec2(dotX, dotY), ImVec2(dotX + dotSz, dotY + dotSz), ImGui::GetColorU32(dotColor), 1.0f);

        const float txtX = dotX + dotSz + gap;
        const float txtY = cMin.y + (chipH - txtSz.y) * 0.5f;
        dl->AddText(chipFont, ImGui::GetFontSize(), ImVec2(txtX, txtY), ImGui::GetColorU32(txtCol), chipText);
    }

    ImGui::SetCursorPosY(startY + chipH + 3.0f * s);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y), ImVec2(p.x + w, p.y), ImGui::GetColorU32(pal.border), 1.0f);
    ImGui::Dummy(ImVec2(0.0f, 3.0f * s));
}

void RestartTag(const char* text)
{
    const auto& pal = PunkTheme::Current();
    const float s = UiScale();
    ImGui::SameLine(0.0f, 6.0f * s);
    const float dotSz = 5.5f * s;
    const float lineH = ImGui::GetTextLineHeight();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float yOff = (lineH - dotSz) * 0.5f;
    const ImVec2 minP(pos.x, pos.y + yOff);
    const ImVec2 maxP(pos.x + dotSz, minP.y + dotSz);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(minP, maxP, ImGui::GetColorU32(pal.statusWarn), 1.0f);
    ImGui::Dummy(ImVec2(dotSz, lineH));
    ItemTooltip((text != nullptr && text[0] != '\0' && std::strcmp(text, "Reiniciar") != 0)
                    ? text
                    : "Requiere guardar y reiniciar el juego para aplicar.");
}

bool Switch(const char* id, bool* value, bool disabled)
{
    const auto& pal = PunkTheme::Current();
    const float s = UiScale();
    const float w = 30.0f * s;
    const float h = 16.0f * s;
    const float lineH = ImGui::GetFrameHeight();
    const float yOff = (std::max)(0.0f, (lineH - h) * 0.5f);

    if (disabled)
        ImGui::BeginDisabled();

    ImGui::PushID(id);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##sw", ImVec2(w, (std::max)(lineH, h)));
    if (clicked && !disabled)
        *value = !(*value);

    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 minP(pos.x, pos.y + yOff);
    const ImVec2 maxP(pos.x + w, minP.y + h);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 trackCol = *value ? (hovered ? pal.accentHover : pal.accent) : (hovered ? pal.surfaceHover : pal.track);
    const ImVec4 borderCol = *value ? trackCol : (hovered ? pal.textSec : pal.borderStrong);
    const ImVec4 knobCol = *value ? pal.accentFg : pal.textSec;

    dl->AddRectFilled(minP, maxP, ImGui::GetColorU32(trackCol), 2.0f);
    dl->AddRect(minP, maxP, ImGui::GetColorU32(borderCol), 2.0f);

    const float knobSz = 10.0f * s;
    const float knobPad = 3.0f * s;
    const float knobX = *value ? (maxP.x - knobSz - knobPad) : (minP.x + knobPad);
    const float knobY = minP.y + (h - knobSz) * 0.5f;
    dl->AddRectFilled(ImVec2(knobX, knobY), ImVec2(knobX + knobSz, knobY + knobSz), ImGui::GetColorU32(knobCol), 1.0f);

    ImGui::PopID();
    if (disabled)
        ImGui::EndDisabled();

    return clicked;
}

bool ToggleRow(const char* label, bool* value, bool disabled, const char* tooltip, bool needsRestart)
{
    if (disabled)
        ImGui::BeginDisabled();

    const ImVec2 rowStart = ImGui::GetCursorScreenPos();
    const float rowAvail = ImGui::GetContentRegionAvail().x;
    const std::string vis = VisibleLabel(label);

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(vis.c_str());
    if (tooltip != nullptr && tooltip[0] != '\0')
        ItemTooltip(tooltip);
    if (needsRestart)
        RestartTag();

    ImGui::SameLine();
    const float rightX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - (30.0f * UiScale());
    if (rightX > ImGui::GetCursorPosX())
        ImGui::SetCursorPosX(rightX);
    const bool changed = Switch(label, value, disabled);
    RecordLastRow(rowStart, ImVec2(rowStart.x + rowAvail, ImGui::GetItemRectMax().y));

    if (disabled)
        ImGui::EndDisabled();
    return changed;
}

float CalcSegmentedWidth(const char* const* labels, int count)
{
    if (count <= 0)
        return 0.0f;
    const float s = UiScale();
    float total = 4.0f * s; // 2px left + 2px right sunken channel padding
    for (int i = 0; i < count; ++i)
    {
        total += ImGui::CalcTextSize(labels[i]).x + 14.0f * s;
        if (i > 0)
            total += 2.0f * s;
    }
    return total;
}

bool Segmented(const char* id, int* currentIndex, const char* const* labels, int count, bool disabled,
               bool accentSelected)
{
    if (count <= 0)
        return false;

    const auto& pal = PunkTheme::Current();
    const auto& fonts = PunkTheme::GetFonts();
    const float s = UiScale();
    bool changed = false;

    if (disabled)
        ImGui::BeginDisabled();

    ImGui::PushID(id);
    const float pad = 2.0f * s;
    const float itemPadX = 14.0f * s;
    const float totalW = CalcSegmentedWidth(labels, count);
    const float totalH = ImGui::GetTextLineHeight() + 8.0f * s;
    const ImVec2 channelMin = ImGui::GetCursorScreenPos();
    const ImVec2 channelMax(channelMin.x + totalW, channelMin.y + totalH);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(channelMin, channelMax, ImGui::GetColorU32(pal.bg), 2.0f);
    dl->AddRect(channelMin, channelMax, ImGui::GetColorU32(pal.border), 2.0f);

    float curX = channelMin.x + pad;
    const float btnY0 = channelMin.y + pad;
    const float btnY1 = channelMax.y - pad;
    const float btnH = btnY1 - btnY0;

    for (int i = 0; i < count; ++i)
    {
        const ImVec2 textSz = ImGui::CalcTextSize(labels[i]);
        const float btnW = textSz.x + itemPadX;
        const ImVec2 bMin(curX, btnY0);
        const ImVec2 bMax(curX + btnW, btnY1);

        ImGui::SetCursorScreenPos(bMin);
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##segItem", ImVec2(btnW, btnH)) && !disabled)
        {
            if (*currentIndex != i)
            {
                *currentIndex = i;
                changed = true;
            }
        }
        const bool hovered = ImGui::IsItemHovered();
        const bool selected = (*currentIndex == i);

        if (selected)
        {
            const ImVec4 fill = accentSelected ? (hovered ? pal.accentHover : pal.accent) : pal.surfaceElev;
            const ImVec4 border = accentSelected ? fill : pal.borderStrong;
            dl->AddRectFilled(bMin, bMax, ImGui::GetColorU32(fill), 1.5f);
            dl->AddRect(bMin, bMax, ImGui::GetColorU32(border), 1.5f);
        }
        else if (hovered)
        {
            dl->AddRectFilled(bMin, bMax, ImGui::GetColorU32(pal.surfaceHover), 1.5f);
        }

        const ImVec4 txtCol = selected ? (accentSelected ? pal.accentFg : pal.text) : (hovered ? pal.text : pal.textSec);
        ImFont* font = (selected && fonts.medium != nullptr) ? fonts.medium : ImGui::GetFont();
        const ImVec2 txtPos(bMin.x + (btnW - textSz.x) * 0.5f, bMin.y + (btnH - textSz.y) * 0.5f);
        dl->AddText(font, ImGui::GetFontSize(), txtPos, ImGui::GetColorU32(txtCol), labels[i]);

        ImGui::PopID();
        curX += btnW + pad;
    }

    ImGui::SetCursorScreenPos(channelMin);
    ImGui::Dummy(ImVec2(totalW, totalH));

    ImGui::PopID();
    if (disabled)
        ImGui::EndDisabled();

    return changed;
}

namespace
{
bool RenderInstrumentedSlider(const char* label, float* value, float minVal, float maxVal, float defaultVal,
                              const char* valStr, bool isInteger, bool cleanView, bool disabled, const char* tooltip,
                              ImGuiSliderFlags flags = 0)
{
    const auto& pal = PunkTheme::Current();
    const ImGuiID rowId = ImGui::GetID(label);
    const bool isMyCleanRow = cleanView && IsCleanViewActive() && g_cleanViewActiveId == rowId;
    const bool hasDefault = std::isfinite(defaultVal);
    const bool isLog = ((flags & ImGuiSliderFlags_Logarithmic) != 0) && (minVal > 0.0f) && (maxVal > minVal);
    g_lastSliderInstantCommit = false;

    const int savedDim = g_dimStackDepth;
    if (isMyCleanRow && savedDim > 0)
    {
        for (int i = 0; i < savedDim; ++i)
            ImGui::PopStyleVar();
    }

    if (disabled)
        ImGui::BeginDisabled();

    const float s = UiScale();
    const ImVec2 rowStart = ImGui::GetCursorScreenPos();
    const float fullAvailW = (std::max)(60.0f, ImGui::GetContentRegionAvail().x);
    const std::string visLabel = VisibleLabel(label);
    const float labelW = ImGui::CalcTextSize(visLabel.c_str()).x;
    const float valW = ImGui::CalcTextSize(valStr).x;
    const float valBoxW = (std::max)(54.0f * s, valW + 8.0f * s);
    const float gapX = 12.0f * s;

    // Single-row bounded layout when there is comfortable room (>= 400px scaled and track >= 170px scaled);
    // otherwise compact 2-line stacked layout (e.g. narrow Resumen Dock column or very long labels).
    const float maxSingleTrack = 310.0f * s;
    const float remForTrack = fullAvailW - labelW - gapX - valBoxW - 8.0f * s;
    const bool singleRow = (fullAvailW >= 400.0f * s) && (remForTrack >= 170.0f * s);

    const float hitH = (std::max)(18.0f * s, ImGui::GetFrameHeight());
    float trackW = fullAvailW;
    ImVec2 pos {};

    if (singleRow)
    {
        trackW = std::clamp(remForTrack, 170.0f * s, maxSingleTrack);
        const float rightBlockW = trackW + 8.0f * s + valBoxW;
        const float rowY = ImGui::GetCursorPosY();

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(visLabel.c_str());
        if (tooltip != nullptr && tooltip[0] != '\0')
            ItemTooltip(tooltip);

        ImGui::SameLine();
        const float targetTrackX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - rightBlockW;
        if (targetTrackX > ImGui::GetCursorPosX())
            ImGui::SetCursorPosX(targetTrackX);
        ImGui::SetCursorPosY(rowY);

        pos = ImGui::GetCursorScreenPos();
    }
    else
    {
        ImGui::TextUnformatted(visLabel.c_str());
        if (tooltip != nullptr && tooltip[0] != '\0')
            ItemTooltip(tooltip);

        ImGui::SameLine();
        const float targetX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - valW;
        if (targetX > ImGui::GetCursorPosX())
            ImGui::SetCursorPosX(targetX);
        ImGui::PushStyleColor(ImGuiCol_Text, disabled ? pal.textMut : pal.text);
        ImGui::TextUnformatted(valStr);
        ImGui::PopStyleColor();

        trackW = (std::min)(fullAvailW, 380.0f * s);
        pos = ImGui::GetCursorScreenPos();
    }

    const float sliderH = singleRow ? hitH : (16.0f * s);

    ImGui::PushID(rowId);
    ImGui::InvisibleButton("##slTrack", ImVec2(trackW, sliderH));
    const ImGuiID trackItemId = ImGui::GetItemID();
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();

    bool changed = false;
    const float span = maxVal - minVal;
    const float padX = 5.0f * s;
    const float usableW = (std::max)(1.0f, trackW - padX * 2.0f);

    auto valToNorm = [&](float v) -> float
    {
        if (span <= 0.0f)
            return 0.0f;
        const float clamped = std::clamp(v, minVal, maxVal);
        if (isLog)
            return std::clamp(std::log(clamped / minVal) / std::log(maxVal / minVal), 0.0f, 1.0f);
        return std::clamp((clamped - minVal) / span, 0.0f, 1.0f);
    };
    auto normToVal = [&](float t) -> float
    {
        const float ct = std::clamp(t, 0.0f, 1.0f);
        if (isLog)
            return minVal * std::pow(maxVal / minVal, ct);
        return minVal + ct * span;
    };

    static ImGuiID s_doubleClickLockId = 0;
    if (s_doubleClickLockId == trackItemId && !active)
        s_doubleClickLockId = 0;

    if (!disabled && hasDefault && hovered &&
        (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)))
    {
        *value = defaultVal;
        changed = true;
        g_lastSliderInstantCommit = true;
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            s_doubleClickLockId = trackItemId;
        ShowToast("Restablecido");
    }

    if (!disabled && active && s_doubleClickLockId != trackItemId && span > 0.0f)
    {
        const float mouseX = ImGui::GetIO().MousePos.x;
        const float t = std::clamp((mouseX - (pos.x + padX)) / usableW, 0.0f, 1.0f);
        float newVal = normToVal(t);
        if (isInteger)
            newVal = std::round(newVal);
        if (std::fabs(newVal - *value) > 1e-5f)
        {
            *value = newVal;
            changed = true;
        }
    }

    if (cleanView && active)
        g_cleanViewNextId = rowId;

    if (changed)
        ImGui::MarkItemEdited(trackItemId);

    // Draw custom architectural track + active fill + optional default tick + crisp thumb
    const float tVal = valToNorm(*value);
    const float midY = pos.y + sliderH * 0.5f;
    const float trackH = 4.0f * s;
    const ImVec2 tMin(pos.x, midY - trackH * 0.5f);
    const ImVec2 tMax(pos.x + trackW, midY + trackH * 0.5f);
    const float knobX = pos.x + padX + tVal * usableW;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(tMin, tMax, ImGui::GetColorU32(pal.track), 2.0f);
    dl->AddRect(tMin, tMax, ImGui::GetColorU32(pal.border), 2.0f);

    if (knobX > tMin.x + 1.0f)
    {
        const ImVec4 fillCol = disabled ? pal.textMut : pal.accentUi;
        dl->AddRectFilled(tMin, ImVec2(knobX, tMax.y), ImGui::GetColorU32(fillCol), 2.0f);
    }

    if (hasDefault)
    {
        const float tDef = valToNorm(defaultVal);
        const float defX = pos.x + padX + tDef * usableW;
        dl->AddLine(ImVec2(defX, midY - 4.5f * s), ImVec2(defX, midY + 4.5f * s), ImGui::GetColorU32(pal.textMut), 1.5f);
    }

    // Rectangular thumb (10x13 normal, 10x15 hovered/active)
    const float thumbW = 10.0f * s;
    const float thumbH = (hovered || active) ? (15.0f * s) : (13.0f * s);
    const ImVec2 kMin(knobX - thumbW * 0.5f, midY - thumbH * 0.5f);
    const ImVec2 kMax(knobX + thumbW * 0.5f, midY + thumbH * 0.5f);
    const ImVec4 hovThumb = (pal.bg.x > 0.5f) ? ImVec4(0.02f, 0.02f, 0.02f, 1.0f) : ImVec4(1, 1, 1, 1);
    const ImVec4 thumbCol = disabled ? pal.textMut : (active ? pal.accentUi : (hovered ? hovThumb : pal.text));

    dl->AddRectFilled(kMin, kMax, ImGui::GetColorU32(thumbCol), 2.0f);
    dl->AddRect(kMin, kMax, ImGui::GetColorU32(pal.bg), 2.0f);

    if (singleRow)
    {
        // Render value right-aligned in the fixed readout box via DrawList so InvisibleButton remains
        // ImGui's LastItem (preserving IsItemActive / IsItemDeactivatedAfterEdit for deferred sliders).
        const float textH = ImGui::GetTextLineHeight();
        const float valX = pos.x + trackW + 8.0f * s + (std::max)(0.0f, valBoxW - valW);
        const float valY = pos.y + (sliderH - textH) * 0.5f;
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(valX, valY),
                    ImGui::GetColorU32(disabled ? pal.textMut : pal.text), valStr);
    }

    RecordLastRow(rowStart, ImVec2(rowStart.x + fullAvailW, pos.y + sliderH));

    ImGui::PopID();

    if (disabled)
        ImGui::EndDisabled();

    if (isMyCleanRow && savedDim > 0)
    {
        for (int i = 0; i < savedDim; ++i)
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.16f);
    }

    return changed;
}
} // namespace

bool SliderFloatRow(const char* label, float* value, float minVal, float maxVal, float defaultVal, const char* fmt,
                    bool cleanView, bool disabled, const char* tooltip)
{
    char valBuf[64];
    std::snprintf(valBuf, sizeof(valBuf), fmt, *value);
    return RenderInstrumentedSlider(label, value, minVal, maxVal, defaultVal, valBuf, false, cleanView, disabled,
                                    tooltip);
}

bool SliderIntRow(const char* label, int* value, int minVal, int maxVal, int defaultVal, const char* fmt,
                  bool cleanView, bool disabled, const char* tooltip)
{
    char valBuf[64];
    std::snprintf(valBuf, sizeof(valBuf), fmt, *value);
    float fVal = static_cast<float>(*value);
    const bool changed = RenderInstrumentedSlider(label, &fVal, static_cast<float>(minVal), static_cast<float>(maxVal),
                                                  static_cast<float>(defaultVal), valBuf, true, cleanView, disabled,
                                                  tooltip);
    if (changed)
        *value = std::clamp(static_cast<int>(std::lround(fVal)), minVal, maxVal);
    return changed;
}

bool RichComboInline(const char* id, int* currentIndex, const RichComboItem* items, int itemCount, float width,
                     bool disabled, const char* tooltip, bool showStatusDot)
{
    if (items == nullptr || itemCount <= 0 || currentIndex == nullptr)
        return false;

    const auto& pal = PunkTheme::Current();
    const auto& fonts = PunkTheme::GetFonts();
    const int curIdx = std::clamp(*currentIndex, 0, itemCount - 1);
    const auto& curItem = items[curIdx];

    const float btnW = (width > 1.0f) ? width : (std::max)(80.0f, ImGui::GetContentRegionAvail().x);
    const float btnH = ImGui::GetFrameHeight();

    if (disabled)
        ImGui::BeginDisabled();

    ImGui::PushID(id);
    const ImVec2 btnMin = ImGui::GetCursorScreenPos();
    const ImVec2 btnMax(btnMin.x + btnW, btnMin.y + btnH);
    const char* popupId = "##PunkRichPop";
    const bool popupOpen = ImGui::IsPopupOpen(popupId);

    if (ImGui::InvisibleButton("##cmbBtn", ImVec2(btnW, btnH)) && !disabled)
        ImGui::OpenPopup(popupId);

    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 bgCol = popupOpen ? pal.surfaceElev : (hovered ? pal.surfaceHover : pal.surfaceAlpha);
    const ImVec4 brdCol = popupOpen ? pal.accentBorder : (hovered ? pal.borderStrong : pal.border);

    dl->AddRectFilled(btnMin, btnMax, ImGui::GetColorU32(bgCol), 2.0f);
    dl->AddRect(btnMin, btnMax, ImGui::GetColorU32(brdCol), 2.0f);
    dl->AddLine(ImVec2(btnMin.x + 2.0f, btnMin.y + 1.0f), ImVec2(btnMax.x - 2.0f, btnMin.y + 1.0f),
                ImGui::GetColorU32(pal.hairlineCtrl), 1.0f);

    float textX = btnMin.x + 9.0f;
    if (showStatusDot)
    {
        const float dotSz = 5.5f;
        const float dotY = btnMin.y + (btnH - dotSz) * 0.5f;
        const ImVec4 dotCol = (!curItem.available || disabled) ? pal.statusOff : pal.statusOk;
        dl->AddRectFilled(ImVec2(textX, dotY), ImVec2(textX + dotSz, dotY + dotSz), ImGui::GetColorU32(dotCol), 1.0f);
        textX += dotSz + 6.0f;
    }

    // Minimal crisp chevron on right (flips up when open)
    const float chevCx = btnMax.x - 12.0f;
    const float chevCy = btnMin.y + btnH * 0.5f;
    const float chevHalf = 3.2f;
    const float chevDy = popupOpen ? -1.8f : 1.8f;
    const ImU32 chevCol = ImGui::GetColorU32((popupOpen || hovered) ? pal.text : pal.textSec);
    dl->AddLine(ImVec2(chevCx - chevHalf, chevCy - chevDy * 0.5f), ImVec2(chevCx, chevCy + chevDy), chevCol, 1.35f);
    dl->AddLine(ImVec2(chevCx, chevCy + chevDy), ImVec2(chevCx + chevHalf, chevCy - chevDy * 0.5f), chevCol, 1.35f);

    // Preview text clipped cleanly before chevron
    const float lineH = ImGui::GetTextLineHeight();
    const float textY = btnMin.y + (btnH - lineH) * 0.5f;
    const float clipMaxX = (std::max)(textX + 8.0f, btnMax.x - 22.0f);
    dl->PushClipRect(ImVec2(textX, btnMin.y), ImVec2(clipMaxX, btnMax.y), true);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(textX, textY),
                ImGui::GetColorU32((disabled || !curItem.available) ? pal.textMut : pal.text), curItem.label);
    dl->PopClipRect();

    if (!popupOpen)
    {
        const char* activeTip = (curItem.tooltip != nullptr && curItem.tooltip[0] != '\0') ? curItem.tooltip : tooltip;
        if (activeTip != nullptr && activeTip[0] != '\0')
            ItemTooltip(activeTip);
    }

    bool changed = false;

    // Compute natural popup width so long provider labels + badges stay crisp without clipping
    float contentW = btnW;
    for (int i = 0; i < itemCount; ++i)
    {
        float rowW = ImGui::CalcTextSize(items[i].label).x + 24.0f + (showStatusDot ? 12.0f : 0.0f);
        if (items[i].badge != nullptr && items[i].badge[0] != '\0')
            rowW += ImGui::CalcTextSize(items[i].badge).x + 22.0f;
        if (rowW > contentW)
            contentW = rowW;
    }
    const float popW = std::clamp(contentW, btnW, 460.0f);
    const float itemH = lineH + 9.0f;
    const float popEstH = (std::min)(300.0f, itemCount * (itemH + 2.0f) + 12.0f);
    const ImGuiIO& io = ImGui::GetIO();
    const bool openUp = (btnMax.y + 4.0f + popEstH > io.DisplaySize.y - 10.0f) && (btnMin.y - 4.0f - popEstH > 10.0f);
    const float popX = std::clamp(btnMin.x, 8.0f, (std::max)(8.0f, io.DisplaySize.x - popW - 8.0f));

    if (openUp)
        ImGui::SetNextWindowPos(ImVec2(popX, btnMin.y - 3.0f), ImGuiCond_Appearing, ImVec2(0.0f, 1.0f));
    else
        ImGui::SetNextWindowPos(ImVec2(popX, btnMax.y + 3.0f), ImGuiCond_Appearing, ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(popW, 0.0f), ImVec2(popW, 320.0f));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5.0f, 5.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 3.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 2.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(pal.bg.x, pal.bg.y, pal.bg.z, 0.985f));
    ImGui::PushStyleColor(ImGuiCol_Border, pal.borderStrong);

    if (ImGui::BeginPopup(popupId))
    {
        ImDrawList* pdl = ImGui::GetWindowDrawList();
        const ImVec2 pWinMin = ImGui::GetWindowPos();
        const ImVec2 pWinMax(pWinMin.x + ImGui::GetWindowWidth(), pWinMin.y + ImGui::GetWindowHeight());
        pdl->AddLine(ImVec2(pWinMin.x + 2.0f, pWinMin.y + 1.0f), ImVec2(pWinMax.x - 2.0f, pWinMin.y + 1.0f),
                     ImGui::GetColorU32(pal.hairlineTop), 1.0f);

        const float innerW = ImGui::GetContentRegionAvail().x;
        for (int i = 0; i < itemCount; ++i)
        {
            const auto& it = items[i];
            const bool isSel = (i == curIdx);

            ImGui::PushID(i);
            const ImVec2 rMin = ImGui::GetCursorScreenPos();
            const ImVec2 rMax(rMin.x + innerW, rMin.y + itemH);
            const bool clicked = ImGui::InvisibleButton("##opt", ImVec2(innerW, itemH));
            const bool rHov = ImGui::IsItemHovered();

            if (isSel)
            {
                pdl->AddRectFilled(rMin, rMax, ImGui::GetColorU32(pal.accentSoft), 2.0f);
                pdl->AddRectFilled(ImVec2(rMin.x, rMin.y + 2.0f), ImVec2(rMin.x + 2.5f, rMax.y - 2.0f),
                                   ImGui::GetColorU32(pal.accentUi), 1.0f);
            }
            else if (rHov && it.available)
            {
                pdl->AddRectFilled(rMin, rMax, ImGui::GetColorU32(pal.surfaceHover), 2.0f);
            }

            float ix = rMin.x + 8.0f;
            if (showStatusDot)
            {
                const float dotSz = 5.5f * UiScale();
                const float dotY = rMin.y + (itemH - dotSz) * 0.5f;
                const ImVec4 dCol = !it.available ? pal.statusOff : (isSel ? pal.accentUi : pal.textMut);
                pdl->AddRectFilled(ImVec2(ix, dotY), ImVec2(ix + dotSz, dotY + dotSz), ImGui::GetColorU32(dCol), 1.0f);
                ix += dotSz + 6.0f;
            }

            float rightReserve = 8.0f;
            if (it.badge != nullptr && it.badge[0] != '\0')
            {
                const ImVec2 bSz = ImGui::CalcTextSize(it.badge);
                const float bW = bSz.x + 10.0f;
                const float bH = lineH + 2.0f;
                const ImVec2 bMin(rMax.x - bW - 6.0f, rMin.y + (itemH - bH) * 0.5f);
                const ImVec2 bMax(rMax.x - 6.0f, bMin.y + bH);

                const ImVec4 bBg = !it.available ? pal.bg : (isSel ? pal.surfaceElev : pal.surfaceAlpha);
                const ImVec4 bBrd = !it.available ? pal.border : (isSel ? pal.accentBorder : pal.border);
                const ImVec4 bTxt = !it.available ? pal.textMut : (isSel ? pal.text : pal.textSec);

                pdl->AddRectFilled(bMin, bMax, ImGui::GetColorU32(bBg), 2.0f);
                pdl->AddRect(bMin, bMax, ImGui::GetColorU32(bBrd), 2.0f);
                pdl->AddText(ImVec2(bMin.x + 5.0f, bMin.y + 1.0f), ImGui::GetColorU32(bTxt), it.badge);
                rightReserve = bW + 14.0f;
            }

            ImFont* itemFont = (isSel && fonts.medium != nullptr) ? fonts.medium : ImGui::GetFont();
            const ImVec4 txtCol = !it.available ? pal.textMut : (isSel ? pal.text : (rHov ? pal.text : pal.textSec));
            const float ty = rMin.y + (itemH - lineH) * 0.5f;
            pdl->PushClipRect(ImVec2(ix, rMin.y), ImVec2((std::max)(ix + 8.0f, rMax.x - rightReserve), rMax.y), true);
            pdl->AddText(itemFont, ImGui::GetFontSize(), ImVec2(ix, ty), ImGui::GetColorU32(txtCol), it.label);
            pdl->PopClipRect();

            if (it.tooltip != nullptr && it.tooltip[0] != '\0')
                ItemTooltip(it.tooltip);

            if (clicked && it.available)
            {
                if (*currentIndex != i)
                {
                    *currentIndex = i;
                    changed = true;
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    ImGui::PopID();

    if (disabled)
        ImGui::EndDisabled();

    (void) active;
    return changed;
}

bool RichComboRow(const char* label, int* currentIndex, const RichComboItem* items, int itemCount, float comboWidth,
                  bool disabled, const char* rowTooltip, bool needsRestart, bool showStatusDot)
{
    if (disabled)
        ImGui::BeginDisabled();

    const float s = UiScale();
    const ImVec2 rowStart = ImGui::GetCursorScreenPos();
    const float rowAvail = ImGui::GetContentRegionAvail().x;
    const std::string vis = VisibleLabel(label);

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(vis.c_str());
    if (rowTooltip != nullptr && rowTooltip[0] != '\0')
        ItemTooltip(rowTooltip);
    if (needsRestart)
        RestartTag();

    ImGui::SameLine();
    const float avail = ImGui::GetContentRegionAvail().x;
    const float scaledW = comboWidth * s;
    const float w = (std::min)(scaledW, (std::max)(120.0f * s, avail - 8.0f * s));
    const float rightX = ImGui::GetCursorPosX() + avail - w;
    if (rightX > ImGui::GetCursorPosX())
        ImGui::SetCursorPosX(rightX);

    const bool changed = RichComboInline(label, currentIndex, items, itemCount, w, disabled, rowTooltip, showStatusDot);
    RecordLastRow(rowStart, ImVec2(rowStart.x + rowAvail, ImGui::GetItemRectMax().y));

    if (disabled)
        ImGui::EndDisabled();
    return changed;
}

bool ComboRow(const char* label, int* currentIndex, const char* const* items, int itemCount, float comboWidth,
              bool disabled, const char* tooltip, bool needsRestart)
{
    std::vector<RichComboItem> rich;
    rich.reserve(static_cast<size_t>((std::max)(0, itemCount)));
    for (int i = 0; i < itemCount; ++i)
        rich.push_back({ items[i], nullptr, nullptr, true });

    return RichComboRow(label, currentIndex, rich.data(), itemCount, comboWidth, disabled, tooltip, needsRestart, false);
}

void MiniMeter(float fraction, float width, float height, bool useAccent)
{
    const auto& pal = PunkTheme::Current();
    const float w = (width > 0.0f) ? width : ImGui::GetContentRegionAvail().x;
    const float h = height * UiScale();
    const float f = std::clamp(fraction, 0.0f, 1.0f);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 p1(p0.x + w, p0.y + h);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, ImGui::GetColorU32(pal.track), 1.0f);
    if (f > 0.01f)
    {
        dl->AddRectFilled(p0, ImVec2(p0.x + w * f, p1.y), ImGui::GetColorU32(useAccent ? pal.accentUi : pal.barBase),
                          1.0f);
    }
    ImGui::Dummy(ImVec2(w, h));
}

bool AccentButton(const char* label, const ImVec2& size, bool disabled)
{
    const auto& pal = PunkTheme::Current();
    if (disabled)
        ImGui::BeginDisabled();

    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accentHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accentActive);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.accent);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.accentFg);

    const bool clicked = ImGui::Button(label, size);

    ImGui::PopStyleColor(5);
    if (disabled)
        ImGui::EndDisabled();
    return clicked;
}

void ItemTooltip(const char* text)
{
    if (text == nullptr || text[0] == '\0')
        return;
    constexpr ImGuiHoveredFlags kTipFlags = ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_Stationary |
                                            ImGuiHoveredFlags_NoSharedDelay | ImGuiHoveredFlags_AllowWhenDisabled |
                                            ImGuiHoveredFlags_AllowWhenBlockedByPopup;
    if (!ImGui::IsItemHovered(kTipFlags))
        return;

    const auto& pal = PunkTheme::Current();
    ImGui::PushStyleColor(ImGuiCol_PopupBg, pal.bg);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.borderStrong);
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(320.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
    ImGui::PopStyleColor(2);
}

void KeyValueRow(const char* key, const char* value, const ImVec4* valueColor)
{
    const auto& pal = PunkTheme::Current();
    ImGui::PushStyleColor(ImGuiCol_Text, pal.textMut);
    ImGui::TextUnformatted(key);
    ImGui::PopStyleColor();

    const float valW = ImGui::CalcTextSize(value).x;
    ImGui::SameLine();
    const float targetX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - valW;
    if (targetX > ImGui::GetCursorPosX() + 8.0f)
        ImGui::SetCursorPosX(targetX);
    if (valueColor != nullptr)
        ImGui::PushStyleColor(ImGuiCol_Text, *valueColor);
    ImGui::TextUnformatted(value);
    if (valueColor != nullptr)
        ImGui::PopStyleColor();
}

bool NrCheckbox(const char* label, bool* value, bool* outFullWidth)
{
    const std::string vis = VisibleLabel(label);
    if (vis.empty())
    {
        if (outFullWidth)
            *outFullWidth = false;
        ClearLastRowTooltipTarget();
        return Switch(label, value, false);
    }
    if (outFullWidth)
        *outFullWidth = true;
    return ToggleRow(label, value, false, nullptr, false);
}

bool NrSliderFloat(const char* label, float* value, float minVal, float maxVal, const char* fmt,
                   ImGuiSliderFlags flags)
{
    char valBuf[64];
    std::snprintf(valBuf, sizeof(valBuf), (fmt != nullptr && fmt[0] != '\0') ? fmt : "%.3f", *value);
    return RenderInstrumentedSlider(label, value, minVal, maxVal, std::numeric_limits<float>::quiet_NaN(), valBuf,
                                    false, false, false, nullptr, flags);
}

bool NrSliderInt(const char* label, int* value, int minVal, int maxVal, const char* fmt, ImGuiSliderFlags flags)
{
    char valBuf[64];
    std::snprintf(valBuf, sizeof(valBuf), (fmt != nullptr && fmt[0] != '\0') ? fmt : "%d", *value);
    float fVal = static_cast<float>(*value);
    const bool changed = RenderInstrumentedSlider(label, &fVal, static_cast<float>(minVal), static_cast<float>(maxVal),
                                                  std::numeric_limits<float>::quiet_NaN(), valBuf, true, false, false,
                                                  nullptr, flags);
    if (changed)
        *value = std::clamp(static_cast<int>(std::lround(fVal)), minVal, maxVal);
    return changed;
}

bool NrCombo(const char* label, int* currentIndex, const char* const* items, int itemCount)
{
    return ComboRow(label, currentIndex, items, itemCount, 240.0f, false, nullptr, false);
}

bool NrBeginCombo(const char* label, const char* previewValue, ImGuiComboFlags flags, bool* outFullWidth)
{
    (void) flags;
    const auto& pal = PunkTheme::Current();
    const float s = UiScale();
    const std::string vis = VisibleLabel(label);
    const bool hasLabel = !vis.empty();
    if (outFullWidth)
        *outFullWidth = hasLabel;

    const ImVec2 rowStart = ImGui::GetCursorScreenPos();
    const float rowAvail = ImGui::GetContentRegionAvail().x;
    float btnW = 240.0f * s;

    if (hasLabel)
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(vis.c_str());
        ImGui::SameLine();
        const float avail = ImGui::GetContentRegionAvail().x;
        btnW = (std::min)(240.0f * s, (std::max)(120.0f * s, avail - 8.0f * s));
        const float rightX = ImGui::GetCursorPosX() + avail - btnW;
        if (rightX > ImGui::GetCursorPosX())
            ImGui::SetCursorPosX(rightX);
    }
    else
    {
        const float reqW = ImGui::CalcItemWidth();
        const float avail = ImGui::GetContentRegionAvail().x;
        btnW = std::clamp((reqW > 1.0f) ? reqW : (96.0f * s), 56.0f * s, (std::max)(56.0f * s, avail));
    }

    const float btnH = ImGui::GetFrameHeight();
    ImGui::PushID(label);
    const ImVec2 btnMin = ImGui::GetCursorScreenPos();
    const ImVec2 btnMax(btnMin.x + btnW, btnMin.y + btnH);
    const char* popupId = "##PunkNrCmbPop";
    const bool popupOpen = ImGui::IsPopupOpen(popupId);

    if (ImGui::InvisibleButton("##nrCmbBtn", ImVec2(btnW, btnH)))
        ImGui::OpenPopup(popupId);

    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec4 bgCol = popupOpen ? pal.surfaceElev : (hovered ? pal.surfaceHover : pal.surfaceAlpha);
    const ImVec4 brdCol = popupOpen ? pal.accentBorder : (hovered ? pal.borderStrong : pal.border);

    dl->AddRectFilled(btnMin, btnMax, ImGui::GetColorU32(bgCol), 2.0f);
    dl->AddRect(btnMin, btnMax, ImGui::GetColorU32(brdCol), 2.0f);
    dl->AddLine(ImVec2(btnMin.x + 2.0f, btnMin.y + 1.0f), ImVec2(btnMax.x - 2.0f, btnMin.y + 1.0f),
                ImGui::GetColorU32(pal.hairlineCtrl), 1.0f);

    const float chevCx = btnMax.x - 12.0f;
    const float chevCy = btnMin.y + btnH * 0.5f;
    const float chevHalf = 3.2f;
    const float chevDy = popupOpen ? -1.8f : 1.8f;
    const ImU32 chevCol = ImGui::GetColorU32((popupOpen || hovered) ? pal.text : pal.textSec);
    dl->AddLine(ImVec2(chevCx - chevHalf, chevCy - chevDy * 0.5f), ImVec2(chevCx, chevCy + chevDy), chevCol, 1.35f);
    dl->AddLine(ImVec2(chevCx, chevCy + chevDy), ImVec2(chevCx + chevHalf, chevCy - chevDy * 0.5f), chevCol, 1.35f);

    const float textX = btnMin.x + 9.0f;
    const float lineH = ImGui::GetTextLineHeight();
    const float textY = btnMin.y + (btnH - lineH) * 0.5f;
    const float clipMaxX = (std::max)(textX + 8.0f, btnMax.x - 22.0f);
    dl->PushClipRect(ImVec2(textX, btnMin.y), ImVec2(clipMaxX, btnMax.y), true);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(textX, textY), ImGui::GetColorU32(pal.text),
                previewValue != nullptr ? previewValue : "");
    dl->PopClipRect();

    if (hasLabel)
        RecordLastRow(rowStart, ImVec2(rowStart.x + rowAvail, btnMax.y));
    else
        RecordLastRow(btnMin, btnMax);

    const float popW = (std::max)(btnW, 180.0f * s);
    const ImGuiIO& io = ImGui::GetIO();
    const float popX = std::clamp(btnMin.x, 8.0f, (std::max)(8.0f, io.DisplaySize.x - popW - 8.0f));
    ImGui::SetNextWindowPos(ImVec2(popX, btnMax.y + 3.0f), ImGuiCond_Appearing, ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(popW, 0.0f), ImVec2((std::max)(popW, 380.0f * s), 300.0f * s));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 3.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 3.0f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(pal.bg.x, pal.bg.y, pal.bg.z, 0.985f));
    ImGui::PushStyleColor(ImGuiCol_Border, pal.borderStrong);

    if (!ImGui::BeginPopup(popupId))
    {
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        ImGui::PopID();
        return false;
    }
    return true;
}

void NrEndCombo()
{
    ImGui::EndPopup();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    ImGui::PopID();
}

void NrSectionHeader(const char* title)
{
    ClearLastRowTooltipTarget();
    SectionHeader(title);
}

bool NrIsItemDeactivatedAfterEdit()
{
    return ImGui::IsItemDeactivatedAfterEdit() || g_lastSliderInstantCommit;
}

void ClearLastRowTooltipTarget()
{
    g_lastRowFrame = -1;
}

void AttachLastRowTooltip(const char* text)
{
    if (text == nullptr || text[0] == '\0')
        return;

    constexpr ImGuiHoveredFlags kTipFlags = ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_Stationary |
                                            ImGuiHoveredFlags_NoSharedDelay | ImGuiHoveredFlags_AllowWhenDisabled |
                                            ImGuiHoveredFlags_AllowWhenBlockedByPopup;
    if (ImGui::IsItemHovered(kTipFlags))
    {
        ShowStyledTooltip(text);
        return;
    }

    const ImGuiWindow* curWin = ImGui::GetCurrentWindow();
    const bool rowValid =
        (curWin != nullptr) && (g_lastRowWinId == curWin->ID) && (g_lastRowFrame == ImGui::GetFrameCount());
    if (!rowValid)
        return;

    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        ImGui::IsMouseHoveringRect(g_lastRowMin, g_lastRowMax, true) &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId))
    {
        const ImGuiContext& g = *GImGui;
        if (g.HoverItemDelayTimer >= ImGui::GetStyle().HoverDelayNormal ||
            g.HoveredIdTimer >= ImGui::GetStyle().HoverDelayNormal)
        {
            ShowStyledTooltip(text);
        }
    }
}

void NrUnavailableDrawer(const NrUnavailableEntry* items, int count)
{
    if (items == nullptr || count <= 0)
        return;

    const auto& pal = PunkTheme::Current();
    const float s = UiScale();
    ClearLastRowTooltipTarget();

    ImGui::Spacing();
    ImGui::Spacing();

    char hdr[128];
    std::snprintf(hdr, sizeof(hdr), "No disponible en este runtime (%d)##PunkNrUnavailDrawer", count);

    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(pal.surface.x, pal.surface.y, pal.surface.z, 0.55f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(pal.surfaceHover.x, pal.surfaceHover.y, pal.surfaceHover.z, 0.80f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(pal.surfaceElev.x, pal.surfaceElev.y, pal.surfaceElev.z, 0.90f));
    ImGui::PushStyleColor(ImGuiCol_Text, pal.textMut);
    const bool open = ImGui::CollapsingHeader(hdr);
    ImGui::PopStyleColor(4);

    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_Stationary))
    {
        ShowStyledTooltip(
            "Controles y secciones comprobados en 3D sin efecto en el runtime activo (o sin assets instalados). "
            "Se mantienen aqui como referencia sin ensuciar las secciones activas.");
    }

    if (!open)
        return;

    ImGui::Indent(10.0f * s);
    ImGui::Spacing();
    for (int i = 0; i < count; ++i)
    {
        ImGui::PushID(i);
        const ImVec2 rowStart = ImGui::GetCursorScreenPos();
        const float avail = ImGui::GetContentRegionAvail().x;
        ImGui::BeginDisabled(true);
        ImGui::TextUnformatted(items[i].label.c_str());
        ImGui::EndDisabled();
        const ImVec2 rowEnd(rowStart.x + avail, ImGui::GetItemRectMax().y);
        if (!items[i].reason.empty())
        {
            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                ImGui::IsMouseHoveringRect(rowStart, rowEnd, true))
            {
                ShowStyledTooltip(items[i].reason.c_str());
            }
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(pal.textMut.x, pal.textMut.y, pal.textMut.z, 0.72f));
            ImGui::Indent(8.0f * s);
            ImGui::TextWrapped("%s", items[i].reason.c_str());
            ImGui::Unindent(8.0f * s);
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        ImGui::PopID();
    }
    ImGui::Unindent(10.0f * s);
}
} // namespace PunkWidgets
