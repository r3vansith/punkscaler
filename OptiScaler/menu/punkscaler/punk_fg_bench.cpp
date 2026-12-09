#include "pch.h"
#include "punk_fg_bench.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
PunkFgBench::CapturePhase g_phase = PunkFgBench::CapturePhase::Idle;
double g_startMs = 0.0;
double g_durationMs = 3000.0;
std::vector<double> g_samplesMs;
int g_captureMult = 1;
std::string g_captureLabel;

PunkFgBench::CaptureResult g_base {};
PunkFgBench::CaptureResult g_fg {};

PunkFgBench::CaptureResult Finalize(const std::vector<double>& samples, double durationSec, int mult,
                                    const std::string& label)
{
    PunkFgBench::CaptureResult r {};
    if (samples.size() < 5)
        return r;

    double sum = 0.0;
    for (double ms : samples)
        sum += ms;

    const double avgMs = sum / static_cast<double>(samples.size());
    if (avgMs <= 0.01)
        return r;

    // 1% low = 99th percentile worst frametime
    std::vector<double> sorted = samples;
    std::sort(sorted.begin(), sorted.end());
    const size_t idx99 = (std::min)(sorted.size() - 1, static_cast<size_t>(sorted.size() * 0.99));
    const double p99Ms = (std::max)(0.01, sorted[idx99]);

    r.valid = true;
    r.avgFrameMs = avgMs;
    r.avgFps = 1000.0 / avgMs;
    r.onePercentLowFps = 1000.0 / p99Ms;
    r.multiplier = (std::max)(1, mult);
    r.baseFpsEst = r.avgFps / static_cast<double>(r.multiplier);
    r.sampleCount = static_cast<int>(samples.size());
    r.durationSec = durationSec;
    r.label = label;
    return r;
}
} // namespace

namespace PunkFgBench
{
void RecordFrame(double nowMs, double presentFrameMs, bool fgActive, int multiplier, const std::string& fgLabel)
{
    if (g_phase == CapturePhase::Idle)
        return;

    // Filter out implausible pause/alt-tab spikes (> 500 ms) and zero ticks
    if (presentFrameMs > 0.2 && presentFrameMs < 500.0)
        g_samplesMs.push_back(presentFrameMs);

    if (g_phase == CapturePhase::CapturingFg)
    {
        g_captureMult = fgActive ? (std::max)(2, multiplier) : 1;
        g_captureLabel = fgLabel;
    }

    if ((nowMs - g_startMs) >= g_durationMs)
    {
        const double elapsedSec = (nowMs - g_startMs) / 1000.0;
        if (g_phase == CapturePhase::CapturingBase)
            g_base = Finalize(g_samplesMs, elapsedSec, 1, "Sin FG");
        else if (g_phase == CapturePhase::CapturingFg)
            g_fg = Finalize(g_samplesMs, elapsedSec, g_captureMult, g_captureLabel);

        g_phase = CapturePhase::Idle;
        g_samplesMs.clear();
    }
}

void StartBaseCapture(double nowMs, int durationSeconds)
{
    g_phase = CapturePhase::CapturingBase;
    g_startMs = nowMs;
    g_durationMs = static_cast<double>(std::clamp(durationSeconds, 2, 15)) * 1000.0;
    g_samplesMs.clear();
    g_samplesMs.reserve(2048);
    g_captureMult = 1;
    g_captureLabel = "Sin FG";
}

void StartFgCapture(double nowMs, int durationSeconds)
{
    g_phase = CapturePhase::CapturingFg;
    g_startMs = nowMs;
    g_durationMs = static_cast<double>(std::clamp(durationSeconds, 2, 15)) * 1000.0;
    g_samplesMs.clear();
    g_samplesMs.reserve(2048);
    g_captureMult = 2;
    g_captureLabel = "FG";
}

void Cancel()
{
    g_phase = CapturePhase::Idle;
    g_samplesMs.clear();
}

void Clear()
{
    g_phase = CapturePhase::Idle;
    g_samplesMs.clear();
    g_base = {};
    g_fg = {};
}

CapturePhase Phase() { return g_phase; }

float Progress(double nowMs)
{
    if (g_phase == CapturePhase::Idle || g_durationMs <= 0.0)
        return 0.0f;
    return std::clamp(static_cast<float>((nowMs - g_startMs) / g_durationMs), 0.0f, 1.0f);
}

const CaptureResult& BaseResult() { return g_base; }
const CaptureResult& FgResult() { return g_fg; }

bool HasComparison() { return g_base.valid && g_fg.valid; }

double BaseFpsDelta()
{
    if (!HasComparison())
        return 0.0;
    return g_fg.baseFpsEst - g_base.avgFps;
}

double BaseFpsDeltaPct()
{
    if (!HasComparison() || g_base.avgFps <= 0.01)
        return 0.0;
    return ((g_fg.baseFpsEst - g_base.avgFps) / g_base.avgFps) * 100.0;
}

double PassCostMs()
{
    if (!HasComparison() || g_fg.baseFpsEst <= 0.01 || g_base.avgFps <= 0.01)
        return 0.0;
    return (1000.0 / g_fg.baseFpsEst) - (1000.0 / g_base.avgFps);
}
} // namespace PunkFgBench
