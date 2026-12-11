#include "pch.h"
#include "punk_hud.h"
#include "punk_theme.h"
#include "punk_widgets.h"
#include "punk_hw_sensors.h"
#include "punk_fg_bench.h"

#include <Config.h>
#include <imgui/imgui.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace
{
constexpr size_t kHistorySize = 48;
std::array<float, kHistorySize> g_ftRing {};
size_t g_ftHead = 0;
size_t g_ftCount = 0;
} // namespace

namespace PunkHud
{
void PushFrametime(float ms)
{
    if (ms <= 0.1f || ms > 250.0f || !std::isfinite(ms))
        return;
    g_ftRing[g_ftHead] = ms;
    g_ftHead = (g_ftHead + 1) % kHistorySize;
    if (g_ftCount < kHistorySize)
        ++g_ftCount;
}

void CycleDensity()
{
    auto* cfg = Config::Instance();
    if (!cfg->PunkHudEnabled.value_or_default())
    {
        cfg->PunkHudEnabled = true;
        PunkWidgets::ShowToast("HUD activado");
        return;
    }
    const int next = (cfg->PunkHudDensity.value_or_default() + 1) % 3;
    cfg->PunkHudDensity = next;
    static constexpr const char* kNames[] = { "HUD: Mínimo", "HUD: Compacto", "HUD: Completo" };
    PunkWidgets::ShowToast(kNames[next]);
}

void RenderSparkline(ImDrawList* dl, ImVec2 pos, float width, float height, bool accentColor)
{
    if (dl == nullptr || width <= 4.0f || height <= 4.0f)
        return;

    const auto& pal = PunkTheme::Current();
    dl->AddLine(ImVec2(pos.x, pos.y + height * 0.5f), ImVec2(pos.x + width, pos.y + height * 0.5f),
                ImGui::GetColorU32(pal.border), 1.0f);

    if (g_ftCount < 2)
        return;

    float minV = 1e9f, maxV = 0.0f;
    const size_t start = (g_ftHead + kHistorySize - g_ftCount) % kHistorySize;
    for (size_t i = 0; i < g_ftCount; ++i)
    {
        const float v = g_ftRing[(start + i) % kHistorySize];
        if (v < minV)
            minV = v;
        if (v > maxV)
            maxV = v;
    }
    minV = (std::max)(2.0f, minV - 1.5f);
    maxV = (std::max)(minV + 4.0f, maxV + 1.5f);

    const float step = width / static_cast<float>(g_ftCount - 1);
    const ImU32 lineCol = ImGui::GetColorU32(accentColor ? pal.accentUi : pal.textSec);

    ImVec2 prev {};
    for (size_t i = 0; i < g_ftCount; ++i)
    {
        const float v = g_ftRing[(start + i) % kHistorySize];
        const float norm = std::clamp((v - minV) / (maxV - minV), 0.0f, 1.0f);
        const ImVec2 cur(pos.x + step * static_cast<float>(i), pos.y + height - 1.0f - norm * (height - 2.0f));
        if (i > 0)
            dl->AddLine(prev, cur, lineCol, 1.15f);
        prev = cur;
    }
}

void Render(const TelemetryFrame& f)
{
    const auto* cfg = Config::Instance();
    const bool enabled = cfg->PunkHudEnabled.value_or_default();
    if (!enabled)
        return;

    const auto& pal = PunkTheme::Current();
    const auto& fonts = PunkTheme::GetFonts();
    const ImGuiIO& io = ImGui::GetIO();

    const int density = std::clamp(cfg->PunkHudDensity.value_or_default(), 0, 2);
    const int corner = std::clamp(cfg->PunkHudCorner.value_or_default(), 0, 3);
    const float uiScale = std::clamp(cfg->PunkUiScale.value_or_default(), 80, 125) / 100.0f;
    const float resScale = (io.DisplaySize.y > 0.0f) ? std::clamp(io.DisplaySize.y / 1080.0f, 1.0f, 1.75f) : 1.0f;
    const float hudScale = uiScale * resScale;
    const float ox = static_cast<float>(std::clamp(cfg->PunkHudOffsetX.value_or_default(), 0, 48)) * resScale;
    const float oy = static_cast<float>(std::clamp(cfg->PunkHudOffsetY.value_or_default(), 0, 48)) * resScale;

    ImVec2 pos {};
    ImVec2 pivot {};
    switch (corner)
    {
    case 0: // Superior izq.
        pos = ImVec2(ox, oy);
        pivot = ImVec2(0.0f, 0.0f);
        break;
    case 1: // Superior der.
    default:
        pos = ImVec2(io.DisplaySize.x - ox, oy);
        pivot = ImVec2(1.0f, 0.0f);
        break;
    case 2: // Inferior izq.
        pos = ImVec2(ox, io.DisplaySize.y - oy);
        pivot = ImVec2(0.0f, 1.0f);
        break;
    case 3: // Inferior der.
        pos = ImVec2(io.DisplaySize.x - ox, io.DisplaySize.y - oy);
        pivot = ImVec2(1.0f, 1.0f);
        break;
    }

    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivot);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.hudBg);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.borderStrong);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 3.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(9.0f * hudScale, 6.0f * hudScale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * hudScale, 4.0f * hudScale));

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoInputs;

    if (ImGui::Begin("##PunkCornerHud", nullptr, flags))
    {
        ImGui::SetWindowFontScale(hudScale);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 winMin = ImGui::GetWindowPos();
        const ImVec2 winMax(winMin.x + ImGui::GetWindowWidth(), winMin.y + ImGui::GetWindowHeight());
        dl->AddLine(ImVec2(winMin.x + 2.0f, winMin.y + 1.0f), ImVec2(winMax.x - 2.0f, winMin.y + 1.0f),
                    ImGui::GetColorU32(pal.hairlineTop), 1.0f);

        const float shadowAlpha = (pal.hudBg.w < 0.90f) ? std::clamp((0.95f - pal.hudBg.w) * 1.35f, 0.20f, 0.72f) : 0.0f;
        const bool lightText = (pal.text.x > 0.5f);
        const ImU32 shadowCol = ImGui::GetColorU32(
            lightText ? ImVec4(0.0f, 0.0f, 0.0f, shadowAlpha) : ImVec4(1.0f, 1.0f, 1.0f, shadowAlpha * 0.60f));
        auto hudText = [&](const ImVec4& col, const char* txt)
        {
            if (shadowAlpha > 0.01f)
            {
                const ImVec2 p = ImGui::GetCursorScreenPos();
                dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p.x + 1.0f, p.y + 1.0f), shadowCol, txt);
            }
            ImGui::PushStyleColor(ImGuiCol_Text, col);
            ImGui::TextUnformatted(txt);
            ImGui::PopStyleColor();
        };

        const int fpsInt = static_cast<int>(std::lround(f.fps));
        const double rawBase =
            (f.baseFps > 0.0)
                ? f.baseFps
                : ((f.fgActive && f.fgMultiplier > 1) ? (f.fps / static_cast<double>(f.fgMultiplier)) : f.fps);
        const int baseEst = static_cast<int>(std::lround(rawBase));

        if (density == 0)
        {
            // Mínimo: 1 línea ultra limpia
            if (fonts.medium != nullptr)
                ImGui::PushFont(fonts.medium);
            if (f.fgActive && f.fgMultiplier > 1)
            {
                char fpsBuf[48], multBuf[16];
                std::snprintf(fpsBuf, sizeof(fpsBuf), "%d → %d FPS", baseEst, fpsInt);
                std::snprintf(multBuf, sizeof(multBuf), "%d×", f.fgMultiplier);
                hudText(pal.text, fpsBuf);
                ImGui::SameLine();
                hudText(pal.textSec, "·");
                ImGui::SameLine();
                hudText(pal.accentText, multBuf);
            }
            else
            {
                char fpsBuf[32], msBuf[24];
                std::snprintf(fpsBuf, sizeof(fpsBuf), "%d FPS", fpsInt);
                std::snprintf(msBuf, sizeof(msBuf), "%.1f ms", f.frametimeMs);
                hudText(pal.text, fpsBuf);
                ImGui::SameLine();
                hudText(pal.textSec, "·");
                ImGui::SameLine();
                hudText(pal.textSec, msBuf);
            }
            if (fonts.medium != nullptr)
                ImGui::PopFont();
        }
        else
        {
            // Compacto & Completo: Fila superior FPS + estado FG / benchmark delta
            char fpsMain[32];
            if (f.fgActive && f.fgMultiplier > 1)
                std::snprintf(fpsMain, sizeof(fpsMain), "%d → %d", baseEst, fpsInt);
            else
                std::snprintf(fpsMain, sizeof(fpsMain), "%d", fpsInt);

            if (fonts.semibold != nullptr)
                ImGui::PushFont(fonts.semibold);
            hudText(pal.text, fpsMain);
            if (fonts.semibold != nullptr)
                ImGui::PopFont();

            ImGui::SameLine(0.0f, 5.0f * hudScale);
            if (f.fgActive && f.fgMultiplier > 1)
            {
                char fpsTag[24];
                std::snprintf(fpsTag, sizeof(fpsTag), "FPS (%d×)", f.fgMultiplier);
                hudText(pal.textSec, fpsTag);
            }
            else
            {
                hudText(pal.textSec, "FPS");
            }

            if (PunkFgBench::HasComparison() && f.fgActive)
            {
                char dBuf[48];
                std::snprintf(dBuf, sizeof(dBuf), "%+.0f FPS (%.0f%%)", PunkFgBench::BaseFpsDelta(),
                              PunkFgBench::BaseFpsDeltaPct());
                ImGui::SameLine(0.0f, 10.0f * hudScale);
                hudText(pal.statusWarn, dBuf);
            }
            else if (f.fgActive && !f.fgLabel.empty())
            {
                ImGui::SameLine(0.0f, 10.0f * hudScale);
                hudText(pal.textSec, f.fgLabel.c_str());
            }

            // Sparkline 1px de frametime (48 muestras) + ms alineado a la derecha
            char msBuf[24];
            std::snprintf(msBuf, sizeof(msBuf), "%.1f ms", f.frametimeMs);
            const float msW = ImGui::CalcTextSize(msBuf).x;
            const float availW = (std::max)(204.0f * hudScale, ImGui::GetContentRegionAvail().x);
            const float graphW = (std::max)(110.0f * hudScale, availW - msW - 10.0f * hudScale);
            const float graphH = 18.0f * hudScale;
            const ImVec2 p0 = ImGui::GetCursorScreenPos();

            dl->AddLine(ImVec2(p0.x, p0.y), ImVec2(p0.x + availW, p0.y), ImGui::GetColorU32(pal.border), 1.0f);
            RenderSparkline(dl, ImVec2(p0.x, p0.y + 4.0f * hudScale), graphW, graphH, f.fgActive);

            const float textH = ImGui::GetTextLineHeight();
            const float msY = p0.y + 4.0f * hudScale + (std::max)(0.0f, (graphH - textH) * 0.5f);
            if (shadowAlpha > 0.01f)
                dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p0.x + availW - msW + 1.0f, msY + 1.0f),
                            shadowCol, msBuf);
            dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(p0.x + availW - msW, msY),
                        ImGui::GetColorU32(pal.textSec), msBuf);
            ImGui::Dummy(ImVec2(availW, graphH + 5.0f * hudScale));

            // Completo: resolución + escalador + RR + fila opcional de sensores HW
            if (density == 2)
            {
                const ImVec2 sepP = ImGui::GetCursorScreenPos();
                const float rowW = (std::max)(graphW + 52.0f * hudScale, ImGui::GetContentRegionAvail().x);
                dl->AddLine(sepP, ImVec2(sepP.x + rowW, sepP.y), ImGui::GetColorU32(pal.border), 1.0f);
                ImGui::Dummy(ImVec2(0.0f, 2.0f * hudScale));

                char resBuf[64];
                if (f.renderW > 0 && f.displayW > 0)
                    std::snprintf(resBuf, sizeof(resBuf), "%u×%u → %u×%u", f.renderW, f.renderH, f.displayW, f.displayH);
                else
                    std::snprintf(resBuf, sizeof(resBuf), "Resolución —");
                hudText(pal.textSec, resBuf);

                if (!f.rrActive && !f.upscalerLabel.empty())
                {
                    ImGui::SameLine(0.0f, 8.0f * hudScale);
                    hudText(pal.textSec, f.upscalerLabel.c_str());
                }

                if (f.rrActive)
                {
                    ImGui::SameLine(0.0f, 8.0f * hudScale);
                    PunkWidgets::StatusDot(pal.statusOk, 5.0f);
                    ImGui::SameLine(0.0f, 4.0f * hudScale);
                    hudText(pal.textSec, f.rrLabel.empty() ? "RR" : f.rrLabel.c_str());
                }

                // Fila opcional de sensores de hardware (GPU / CPU °C, %, VRAM, W)
                if (cfg->PunkHudShowHwSensors.value_or_default())
                {
                    const auto hw = PunkHwSensors::GetSnapshot();
                    const ImVec2 hwSep = ImGui::GetCursorScreenPos();
                    dl->AddLine(hwSep, ImVec2(hwSep.x + rowW, hwSep.y), ImGui::GetColorU32(pal.border), 1.0f);
                    ImGui::Dummy(ImVec2(0.0f, 2.0f * hudScale));

                    std::string gpuLine = hw.gpuName.empty() ? "GPU" : hw.gpuName;
                    if (hw.gpuUsageValid)
                    {
                        char b[16];
                        std::snprintf(b, sizeof(b), " · %.0f%%", hw.gpuUsagePct);
                        gpuLine += b;
                    }
                    if (hw.gpuTempValid)
                    {
                        char b[32];
                        if (hw.gpuHotspotValid)
                            std::snprintf(b, sizeof(b), " · %.0f°C (%.0f°)", hw.gpuEdgeC, hw.gpuHotspotC);
                        else
                            std::snprintf(b, sizeof(b), " · %.0f°C", hw.gpuEdgeC);
                        gpuLine += b;
                    }
                    if (hw.gpuPowerValid)
                    {
                        char b[16];
                        std::snprintf(b, sizeof(b), " · %.0fW", hw.gpuPowerW);
                        gpuLine += b;
                    }
                    if (hw.vramValid)
                    {
                        char b[24];
                        std::snprintf(b, sizeof(b), " · %.1f GB", hw.vramUsedGb);
                        gpuLine += b;
                    }

                    std::string cpuLine;
                    if (hw.cpuUsageValid || hw.cpuTempValid || !hw.cpuName.empty())
                    {
                        cpuLine = hw.cpuName.empty() ? "CPU" : hw.cpuName;
                        if (hw.cpuUsageValid)
                        {
                            char b[16];
                            std::snprintf(b, sizeof(b), " · %.0f%%", hw.cpuUsagePct);
                            cpuLine += b;
                        }
                        if (hw.cpuTempValid)
                        {
                            char b[16];
                            std::snprintf(b, sizeof(b), " · %.0f°C", hw.cpuTempC);
                            cpuLine += b;
                        }
                        if (hw.cpuPowerValid)
                        {
                            char b[16];
                            std::snprintf(b, sizeof(b), " · %.0fW", hw.cpuPowerW);
                            cpuLine += b;
                        }
                    }

                    std::string ramLine;
                    if (hw.ramValid && hw.ramTotalGb > 0.0f)
                    {
                        char b[40];
                        const float ramPct = (hw.ramUsedGb / hw.ramTotalGb) * 100.0f;
                        std::snprintf(b, sizeof(b), "RAM %.1f/%.0f GB (%.0f%%)", hw.ramUsedGb, hw.ramTotalGb, ramPct);
                        ramLine = b;
                    }

                    hudText(pal.textSec, gpuLine.c_str());
                    if (!cpuLine.empty() || !ramLine.empty())
                    {
                        std::string row2;
                        if (!cpuLine.empty() && !ramLine.empty())
                            row2 = cpuLine + " | " + ramLine;
                        else if (!cpuLine.empty())
                            row2 = cpuLine;
                        else
                            row2 = ramLine;
                        hudText(pal.textSec, row2.c_str());
                    }
                }
            }
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(2);
}
} // namespace PunkHud
