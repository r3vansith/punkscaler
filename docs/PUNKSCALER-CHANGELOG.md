# PUNKSCALER Changelog

All notable changes to **PUNKSCALER** are documented in this file.

## Unreleased (`main`)

### Corner HUD & Hardware Telemetry
- **Extended hardware telemetry (`punk_hud.cpp`, `punk_hw_sensors.*`):** Displays GPU and CPU model names, real-time usage percentages (`%`), Edge/Hotspot temperatures, TBP power, VRAM, and system RAM (`used / total GB` and `%`) alongside the 1px frametime sparkline.

### AMD Flip Meter Swapchain DX12 (RDNA 4)
- **FlipMeter DX12 port on `v0.7.2-opennr`:** Added `FGOutput::FlipMeter` (`2x-6x` interpolation and *Constant FPS* target mode), compatible with both Streamline and `FGInput = Upscaler` (`OptiFG`).
- **Swapchain stability:** Preallocates 8 swapchain buffers and guards `FlipResource` behind `FGResourceFlip` to prevent invalid resource states during dynamic Frame Generation transitions.

### Tonal Graphite UI & Dynamic DLL Detection
- **Tonal Graphite theme & IBM Plex typography (`punk_theme.cpp`, `punk_widgets.cpp`):** Replaced Inter with embedded IBM Plex Sans + IBM Plex Mono, introduced the matte tonal Graphite theme (`#151515` / `#1C1C1C` / `#222222` / `#333333`), removed colored LED dots/dividers, and moved the master `Activar Frame Generation` toggle to the top of the Frame Gen header.
- **Dynamic DLL version detection (`punk_menu.cpp`):** Reads `VS_FIXEDFILEINFO` once via `g_diskCache` (zero per-frame syscalls) and labels Frame Generation payloads honestly (`DLSSG-XeFG`, `OpenFG 0.1.1`, `HelixSR-FG 3.2.0`, `FSR 3/4 FG 4.0.2`).

### Upscalers, Dynamic MFG & Benchmarking
- **Safe DX12 FSR 4 Hot-Swap:** Live `FSR_Versions` scanner, active FFX DLL badge, and automatic rollback on failure.
- **Unified catalog & Dynamic MFG:** Shared `Resumen` / `Escalado` upscaler selector, unified FG status badge, `Dynamic MFG` (`2x-6x`) with FPS-limiter conflict detection, and `3s / 5s / 30s / 60s / 120s` CSV frametime benchmark logger.
- **OpenNR `v0.7.2-opennr` rebase:** Restored `UseNtdllHooks = true` default and fixed `EnsureNgxHost`.
