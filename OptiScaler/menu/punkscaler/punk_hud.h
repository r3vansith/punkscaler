#pragma once

#include <imgui/imgui.h>
#include <string>

namespace PunkHud
{
struct TelemetryFrame
{
    double fps = 0.0;
    double baseFps = 0.0;
    double frametimeMs = 0.0;
    bool fgActive = false;
    int fgMultiplier = 1;
    std::string fgLabel;
    std::string upscalerLabel;
    bool rrActive = false;
    std::string rrLabel;
    uint32_t renderW = 0;
    uint32_t renderH = 0;
    uint32_t displayW = 0;
    uint32_t displayH = 0;
};

void PushFrametime(float ms);
void Render(const TelemetryFrame& frame);
void CycleDensity();

// Renders the 48-sample frametime sparkline with midline at `pos` inside `dl`.
void RenderSparkline(ImDrawList* dl, ImVec2 pos, float width, float height, bool accentColor);
} // namespace PunkHud
