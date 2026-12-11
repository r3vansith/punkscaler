#pragma once

#include <string>

namespace PunkHwSensors
{
struct Snapshot
{
    std::string gpuName;
    std::string cpuName;

    // GPU (AMD ADL2 + DXGI VRAM — 100% native in user-mode, zero external apps)
    bool gpuTempValid = false;
    float gpuEdgeC = 0.0f;
    bool gpuHotspotValid = false;
    float gpuHotspotC = 0.0f;
    bool gpuUsageValid = false;
    float gpuUsagePct = 0.0f;
    bool gpuPowerValid = false;
    float gpuPowerW = 0.0f;
    bool gpuClockValid = false;
    int gpuClockMhz = 0;

    bool vramValid = false;
    float vramUsedGb = 0.0f;
    float vramBudgetGb = 0.0f;

    // CPU (Win32 GetSystemTimes for %, cascade HWiNFO64 / Afterburner shared mem for °C & W)
    bool cpuUsageValid = false;
    float cpuUsagePct = 0.0f;
    bool cpuTempValid = false;
    float cpuTempC = 0.0f;
    bool cpuPowerValid = false;
    float cpuPowerW = 0.0f;
    std::string cpuTempSource; // "HWiNFO64", "Afterburner", or ""

    bool ramValid = false;
    float ramUsedGb = 0.0f;
    float ramTotalGb = 0.0f;
};

void Start();
void Stop();
void SetPollingActive(bool active);
Snapshot GetSnapshot();
} // namespace PunkHwSensors
