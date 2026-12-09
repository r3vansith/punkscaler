#pragma once

#include <string>

namespace PunkFgBench
{
struct CaptureResult
{
    bool valid = false;
    double avgFps = 0.0;
    double onePercentLowFps = 0.0;
    double pointOnePercentLowFps = 0.0;
    double avgFrameMs = 0.0;
    double baseFpsEst = 0.0;
    int multiplier = 1;
    int sampleCount = 0;
    double durationSec = 0.0;
    std::string label;
};

enum class CapturePhase
{
    Idle = 0,
    CapturingBase,
    CapturingFg,
};

// Feed real per-frame interval (ms) every frame from MenuCommon::UpdateFrameTimeAverages
void RecordFrame(double nowMs, double presentFrameMs, bool fgActive, int multiplier, const std::string& fgLabel);

void StartBaseCapture(double nowMs, int durationSeconds);
void StartFgCapture(double nowMs, int durationSeconds);
void Cancel();
void Clear();

CapturePhase Phase();
float Progress(double nowMs); // 0..1 while capturing
const CaptureResult& BaseResult();
const CaptureResult& FgResult();

// True only when BOTH real baseline (without FG) and real FG samples were captured
bool HasComparison();
double BaseFpsDelta();    // FgBase - NoFgBase (negative = real cost)
double BaseFpsDeltaPct(); // % change in base FPS
double PassCostMs();      // (1000/FgBase) - (1000/NoFgBase)

// Exports latest Base/FG benchmark results to OptiScaler/benchmarks/*.csv and returns saved path (or empty on error)
std::string ExportCsv(const std::string& upscalerLabel, const std::string& fgLabel);
} // namespace PunkFgBench
