#pragma once

#include "low_latency_tech.h"

#include <ffx_antilag2_dx12.h>
#include <ffx_antilag2_dx11.h>

class AntiLag2 : public LowLatencyTech
{
  private:
    AMD::AntiLag2DX12::Context dx12_ctx = {};
    AMD::AntiLag2DX11::Context dx11_ctx = {};

    std::mutex amdxc64_load_mutex;
    uint64_t amdxc64_load_times = 0;

    uint32_t minimum_interval_us = 0;

    uint64_t last_sleep_framecount = 0;
    uint64_t simulation_framecount = 0;
    const uint64_t call_spot_switch_threshold = 20;

    // OptiScaler's present count at the last PRESENT_START marker (0 before the first)
    std::atomic<uint64_t> last_present_marker_framecount = 0;
    const uint64_t present_marker_stall_threshold = 3;

    // Tracks whether amdxc64's AntiLag 2 context was last told the present was an interpolated FG frame.
    // Must be cleared back to false before disabling/deiniting or exiting FG so the driver never stalls presents.
    std::atomic<bool> last_fg_interpolated = false;
    uint64_t previous_frame_id = 0;
    bool has_previous_frame_id = false;

    HRESULT al2_sleep();

  public:
    AntiLag2() : LowLatencyTech() {}

    // From LowLatencyTech
    bool init(IUnknown* pDevice) override;
    void deinit() override;

    LowLatencyMode get_mode() override { return LowLatencyMode::AntiLag2; };
    void* get_tech_context() override;
    void set_fg_type(bool interpolated, uint64_t frame_id) override;
    void set_low_latency_override(ForceReflex low_latency_override) override
    {
        this->low_latency_override = low_latency_override;
    };
    void set_effective_fg_state(bool effective_fg_state) override { this->effective_fg_state = effective_fg_state; };

    bool is_enabled() override
    {
        return low_latency_override != ForceReflex::InGame ? low_latency_override == ForceReflex::ForceEnable
                                                           : low_latency_enabled;
    };

    void get_sleep_status(SleepParams* sleep_params) override;
    void set_sleep_mode(SleepMode* sleep_mode) override;
    void sleep(std::optional<uint32_t> frame_id) override;
    void set_marker(IUnknown* pDevice, const MarkerParams& marker_params) override;
    void set_async_marker(IUnknown* pCommandQueue, const MarkerParams& marker_params) override;
};