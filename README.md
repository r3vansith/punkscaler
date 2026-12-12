# PUNKSCALER

[![License: GPL-3.0](https://img.shields.io/badge/License-GPL--3.0-blue.svg)](LICENSE)
[![Repo Hygiene](https://github.com/r3vansith/punkscaler/actions/workflows/hygiene.yml/badge.svg)](https://github.com/r3vansith/punkscaler/actions/workflows/hygiene.yml)
[![Latest Release](https://img.shields.io/github/v/release/r3vansith/punkscaler)](https://github.com/r3vansith/punkscaler/releases/latest)

A custom fork of [`OpenNR-OptiScaler`](https://github.com/MatheusFerreiraS/OpenNR-OptiScaler) / [`OptiScaler`](https://github.com/optiscaler/OptiScaler) tailored for **AMD RDNA 4** GPUs, featuring a native **DX12 AMD Flip Meter Swapchain** implementation, **OpenRR FP8** stability tuning, **safe DX12 FSR 4 Hot-Swap**, **Dynamic MFG**, and a clean tonal Graphite ImGui interface.

> **License:** GPL-3.0 (see [`LICENSE`](LICENSE)).  
> **Redistribution policy:** This repository contains **source code only**. Proprietary vendor DLLs (`nvngx_dlss*.dll`, `libxess*.dll`, `amd_fidelityfx_*.dll`, etc.) are not included.  
> **Mirrors:** [GitHub (`r3vansith/punkscaler`)](https://github.com/r3vansith/punkscaler) · [git.gtahub.st (`r3vansith/punkscaler`)](https://git.gtahub.st/r3vansith/punkscaler) · See [**`docs/PUNKSCALER-CHANGELOG.md`**](docs/PUNKSCALER-CHANGELOG.md) for release history.

![PUNKSCALER Overlay UI (AMD Flip Meter + OpenRR)](images/punkscaler-ui.png)

---

## Key Features

### 1. AMD Flip Meter Swapchain DX12 (RDNA 4)
- Native DX12 Flip Meter swapchain pacing (`FlipMeterSwapChain`) integrated with `Amdxc64Hooks` and exposed directly in the PUNKSCALER overlay UI.
- Preallocates 8 swapchain buffers and guards `FlipResource` behind `FGResourceFlip` to prevent invalid resource states during dynamic Frame Generation transitions (validated at `29 -> 116 FPS 4x`, `8.6 ms` FlipMeter pacing on RX 9060 XT).

### 2. OpenRR FP8 & Ray Reconstruction Workflow
- Full integration with `OpenNrRrRuntime` (`RrBackend = openrr`, `Fp8 = true`) for real-time Ray Reconstruction on AMD RDNA 4 without requiring DXGI vendor spoofing (`[Spoofing] Dxgi = false`).
- Pairs seamlessly as a strictly decoupled external plugin (`winmm.dll`) with [**LarperZ3n**](https://github.com/r3vansith/LarperZ3n) or any DX12 title supporting NGX `DLSS-D` / `DLSS-G`.

### 3. Safe DX12 FSR 4 Hot-Swap & Upscaler Management
- Live `FSR_Versions` scanner with active DLL badge and safe DX12 hot-swapping between FSR 4 builds.
- Honest Frame Generation version labels matching loaded payloads (`DLSSG-XeFG`, `OpenFG`, `HelixSR-FG`, `FSR-FG`).
- Built-in 30s / 60s / 120s CSV frametime benchmark logger.

### 4. Tonal Graphite UI & Hardware Telemetry HUD
- Custom dark tonal Graphite ImGui theme (`punk_menu.cpp`) with IBM Plex Sans & IBM Plex Mono typography, horizontal Frame Generation pipeline header with master FG toggle, and unified upscaler/sharpening/VSync/latency layout.
- Configurable corner telemetry HUD (`punk_hud.cpp`, *Minimal* / *Compact* / *Full* densities with 1px frametime sparkline) displaying native **GPU & CPU model names**, **usage %**, **Edge/Hotspot temperatures**, **VRAM**, **ADL2/ADLX TBP power**, and **system RAM (`used / total GB`, `%`)**.

---

## Recommended `OptiScaler.ini` for AMD RDNA 4 (with LarperZ3n)

```ini
[Spoofing]
Dxgi = false

[FSR-RR]
RrBackend = openrr
Fp8 = true

[DlssNr]
Enabled = false
NrBackend = off
AmdGraphicsWait = 0
MochizukiRenoIntensity = auto
MochizukiRenoLocalTone = auto
```

> **Important:** Always edit `OptiScaler.ini` while the game is closed. Keeping `[Spoofing] Dxgi = false` is essential so AMD-specific workarounds in host applications (such as LarperZ3n) remain enabled.

---

## Building from Source (Windows / Visual Studio)

### Prerequisites
- Visual Studio 2022 / 2026 (Desktop development with C++, MSVC x64 toolset)
- Windows 11 SDK
- CMake / MSBuild

Open `OptiScaler.sln` in Visual Studio and build the **`Release | x64`** configuration, or build via MSBuild from a Developer Command Prompt:

```bat
msbuild OptiScaler.sln /p:Configuration=Release /p:Platform=x64 /m
```

Deploy the resulting proxy DLL as `winmm.dll` (or your preferred proxy name) alongside the target executable.

---

## Credits & Upstream Projects
- [`OptiScaler/OptiScaler`](https://github.com/optiscaler/OptiScaler) — core upscaler/FG middleware framework
- [`MatheusFerreiraS/OpenNR-OptiScaler`](https://github.com/MatheusFerreiraS/OpenNR-OptiScaler) — OpenNR / OpenRR / OpenSR / OpenFG integration
- [`r3vansith/LarperZ3n`](https://github.com/r3vansith/LarperZ3n) — companion RDNA 4–tuned emulator fork