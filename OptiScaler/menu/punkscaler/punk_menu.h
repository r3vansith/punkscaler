#pragma once

#include <imgui/imgui.h>
#include "punk_hud.h"

namespace PunkMenu
{
struct FrameInput
{
    double nowMs = 0.0;
    double fps = 0.0;
    double frametimeMs = 0.0;
    float menuResScale = 1.0f;
    ImTextureID bgBlurTexture = ImTextureID_Invalid;
    ImVec2 bgBlurUVScale { 1.0f, 1.0f };
    bool* bgBlurUsedOut = nullptr;
    bool* isVisible = nullptr;
};

// Called every frame when menu is open. Draws the dual-geometry PUNKScaler overlay
// (horizontal dock for Resumen, centered resizable 760x540 window for the other 7 tabs).
void Render(const FrameInput& in);

// Builds real live telemetry for both HUD and Resumen dock.
PunkHud::TelemetryFrame BuildTelemetry(double fps, double frametimeMs);
} // namespace PunkMenu
