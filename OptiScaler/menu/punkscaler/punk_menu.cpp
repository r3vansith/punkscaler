#include "pch.h"
#include "punk_menu.h"
#include "punk_theme.h"
#include "punk_widgets.h"
#include "punk_fg_bench.h"
#include "punk_hw_sensors.h"

#include <Config.h>
#include <State.h>
#include <Util.h>
#include <misc/IdentifyGpu.h>
#include <misc/Quirks.h>
#include <proxies/FfxApi_Proxy.h>
#include <proxies/XeFG_Proxy.h>
#include <framegen/IFGFeature.h>
#include <framegen/nvngx/Nvngx_FG.h>
#include <framegen/nvngx/Nvngx_Custom.h>
#include <hooks/Streamline_Hooks.h>
#include <low_latency/input/input_common.h>
#include <inputs/FG/XeFG_Inputs_Dx12.h>
#include <upscalers/IFeature.h>
#include <upscalers/opennr_rr/OpenNrRrFeature_Dx12.h>
#include <upscalers/opensr/OpenSrFeature_Dx12.h>
#include <upscalers/wronggpu_rr/WrongGpuRrBridge.h>
#include <framegen/nvngx/Nvngx_OpenFG.h>
#include <framegen/openfg/OpenFG_Bridge.h>
#include <framegen/openfg/OpenFG_Pacer.h>
#include <framegen/openfg/OpenFG_VkMulti.h>
#include <dlssnr/DlssNrFeature_Dx12.h>
#include <dlssnr/amd/AmdBridge.h>
#include <dlssnr/amd/AmdPreSr.h>
#include <dlssnr/backend/Selector.h>
#include <plugins/PluginApi.h>
#include <menu/menu_common.h>

#pragma comment(lib, "Version.lib")

#include <magic_enum.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
enum PunkTab : int
{
    TabResumen = 0,
    TabEscalado,
    TabFrameGen,
    TabRayRecon,
    TabNeural,
    TabLatencia,
    TabSistema,
    TabExtras,
    TabCount
};

constexpr const char* kTabLabels[TabCount] = {
    "Resumen",
    "Escalado",
    "Frame Gen",
    "Ray Reconstruction",
    "Neural",
    "Latencia",
    "Sistema",
    "Avanzado",
};

int g_activeTab = TabResumen;
int g_prevTab = -1;
bool g_dirty = false;
bool g_restartPending = false;
bool g_customPluginsScanned = false;
std::vector<CustomNvngxFgPlugin> g_customFgPlugins;
bool g_showLegacyFg = false;

std::string QueryDllVersionStr(const std::filesystem::path& path, const char* fallback, int maxParts = 4)
{
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec))
        return fallback ? std::string(fallback) : std::string();

    DWORD dummy = 0;
    const DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (sz == 0)
        return fallback ? std::string(fallback) : std::string();

    std::vector<BYTE> buf(sz);
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, buf.data()))
        return fallback ? std::string(fallback) : std::string();

    VS_FIXEDFILEINFO* fi = nullptr;
    UINT fiLen = 0;
    if (!VerQueryValueW(buf.data(), L"\\", reinterpret_cast<LPVOID*>(&fi), &fiLen) || fi == nullptr ||
        fiLen < sizeof(VS_FIXEDFILEINFO))
        return fallback ? std::string(fallback) : std::string();

    const unsigned v0 = HIWORD(fi->dwFileVersionMS);
    const unsigned v1 = LOWORD(fi->dwFileVersionMS);
    const unsigned v2 = HIWORD(fi->dwFileVersionLS);
    const unsigned v3 = LOWORD(fi->dwFileVersionLS);
    if (v0 == 0 && v1 == 0 && v2 == 0 && v3 == 0)
        return fallback ? std::string(fallback) : std::string();

    char out[48];
    if (maxParts <= 3 || v3 == 0)
        std::snprintf(out, sizeof(out), "%u.%u.%u", v0, v1, v2);
    else
        std::snprintf(out, sizeof(out), "%u.%u.%u.%u", v0, v1, v2, v3);
    return std::string(out);
}

std::string QueryFirstDllVersion(const std::filesystem::path& primary, const std::filesystem::path& secondary,
                                 const char* fallback, int maxParts = 4)
{
    std::error_code ec;
    if (std::filesystem::exists(primary, ec))
        return QueryDllVersionStr(primary, fallback, maxParts);
    if (std::filesystem::exists(secondary, ec))
        return QueryDllVersionStr(secondary, fallback, maxParts);
    return fallback ? std::string(fallback) : std::string();
}

struct DiskAvailabilityCache
{
    bool scanned = false;
    std::array<bool, 4> srVariants { true, false, false, false }; // default, community-4.1.1b, helixsr, wronggpu
    bool openFgDll = false;
    std::array<bool, 4> nrRuntimes { false, false, false, true }; // lmxxf, mochizuki, daniel, off
    bool neuralHubFgOnDisk = false;
    bool neuralHubGpuOk = false;
    bool neuralHubSupportsDmfg = false;
    bool neuralHubSupportsNativeD3d12Nr = false;
    std::string neuralHubBuildVer;
    bool openSrUsable = false;
    std::string openSrReason;
    // Cached real DLL versions (VS_FIXEDFILEINFO) read once per scan
    std::string xefgRootVer = "1.3.1.78";
    std::string fsrFgVer = "4.0.2";
    std::string dlssEnablerVer = "4.10.0.33";
    std::string openFgVer = "0.1.1";
    std::string fakeMichauXefgVer = "1.3.4.95";
    std::string xemfgXefgVer = "1.3.4.95";
    std::string helixSrFgVer = "3.2.0";
    std::string dlssgVer = "310.9.16";
};
DiskAvailabilityCache g_diskCache {};
std::unordered_map<ImGuiID, float> g_nrPendingSliders;

void RefreshDiskAvailabilityCache()
{
    g_diskCache = {};
    g_diskCache.scanned = true;
    g_diskCache.srVariants[0] = true;
    g_diskCache.nrRuntimes[3] = true;

    std::error_code ec;
    const auto dllDir = Util::DllPath().parent_path();
    const auto optiDir = dllDir / L"OptiScaler";
    const auto customDir = optiDir / L"custom";

    static constexpr const wchar_t* kSrSubdirs[4] = { L"", L"FSR4_Community_4.1.1B", L"HelixSR", L"wronggpu" };
    for (int i = 1; i < 4; ++i)
    {
        g_diskCache.srVariants[i] =
            std::filesystem::exists(optiDir / kSrSubdirs[i] / L"amd_fidelityfx_upscaler_dx12.dll", ec) ||
            std::filesystem::exists(dllDir / kSrSubdirs[i] / L"amd_fidelityfx_upscaler_dx12.dll", ec);
    }

    g_diskCache.openFgDll = std::filesystem::exists(dllDir / L"OpenFgRuntime.dll", ec);

    // Dynamic DLL version probes (zero per-frame syscalls)
    g_diskCache.xefgRootVer =
        QueryFirstDllVersion(optiDir / L"libxess_fg.dll", dllDir / L"libxess_fg.dll", "1.3.1.78", 4);
    g_diskCache.fsrFgVer = QueryFirstDllVersion(optiDir / L"amd_fidelityfx_framegeneration_dx12.dll",
                                                dllDir / L"amd_fidelityfx_framegeneration_dx12.dll", "4.0.2", 3);
    g_diskCache.dlssEnablerVer = QueryFirstDllVersion(optiDir / L"dlss-enabler-headless.dll",
                                                      dllDir / L"dlss-enabler-headless.dll", "4.10.0.33", 4);
    g_diskCache.openFgVer = QueryDllVersionStr(dllDir / L"OpenFgRuntime.dll", "0.1.1", 3);
    g_diskCache.fakeMichauXefgVer =
        QueryDllVersionStr(customDir / L"DLSSG-XeFG" / L"dlssg" / L"libxess_fg.dll", "1.3.4.95", 4);
    g_diskCache.xemfgXefgVer =
        QueryDllVersionStr(customDir / L"XeMFG XMX" / L"dlssg" / L"libxess_fg.dll", "1.3.4.95", 4);
    g_diskCache.helixSrFgVer =
        QueryDllVersionStr(customDir / L"HelixSR-FG" / L"dlssg" / L"nvngx_dlssg.dll", "3.2.0", 3);
    g_diskCache.dlssgVer =
        QueryFirstDllVersion(optiDir / L"nvngx_dlssg.dll", dllDir / L"nvngx_dlssg.dll", "310.9.16", 3);

    static constexpr const wchar_t* kNrFiles[3] = { L"LmxxfNrRuntime.dll", L"MochizukiNrRuntime.dll",
                                                    L"dlssnr_amd_pass1.dll" };
    for (int i = 0; i < 3; ++i)
        g_diskCache.nrRuntimes[i] = std::filesystem::exists(dllDir / kNrFiles[i], ec);

    // Cache NeuralHub & OpenSR probes so render loop performs zero filesystem syscalls per frame
    g_diskCache.neuralHubFgOnDisk = DlssNr::AmdBridge::NeuralHubFgFilesOnDisk();
    g_diskCache.neuralHubGpuOk = DlssNr::AmdBridge::HostD3d12Supported();
    g_diskCache.neuralHubSupportsDmfg = DlssNr::AmdBridge::NeuralHubSupportsDmfg();
    g_diskCache.neuralHubSupportsNativeD3d12Nr = DlssNr::AmdBridge::NeuralHubSupportsNativeD3d12Nr();
    if (const char* v = DlssNr::AmdBridge::NeuralHubBuildVersion(); v != nullptr && v[0] != '\0')
        g_diskCache.neuralHubBuildVer = v;

    const auto primaryGpu = IdentifyGpu::getPrimaryGpu();
    if (primaryGpu.vendorId == VendorId::Nvidia)
    {
        g_diskCache.openSrUsable = false;
        g_diskCache.openSrReason = "No disponible en GPU NVIDIA (usa DLSS nativo)";
    }
    else
    {
        if (!OpenSr::Checked())
            OpenSr::Usable(primaryGpu.luid);
        g_diskCache.openSrReason = OpenSr::Reason();
        g_diskCache.openSrUsable = g_diskCache.openSrReason.empty();
    }
}

// Pending selectors
int g_pendingRrEngineIdx = -1;
int g_savedDlssgOverride = -1;
int g_savedXeFgOverride = -1;
float g_pendingOsRatio = 1.5f;
bool g_pendingOsInit = false;

// Custom color hex edit buffers for Sistema -> Tema Personalizado
char g_hexBg[16] = "#0D0D0D";
char g_hexSurf[16] = "#171717";
char g_hexAcc[16] = "#C86428";
bool g_hexInit = false;

// Remembered independent geometries per mode (persisted in [PUNKScaler] of OptiScaler.ini)
bool g_geomLoaded = false;
bool g_dockHasCustomPos = false;
ImVec2 g_dockPos {};
ImVec2 g_dockSize(1180.0f, 192.0f);
bool g_winHasCustomPos = false;
ImVec2 g_winPos {};
ImVec2 g_winSize(780.0f, 560.0f);
bool g_forceApplyGeom = false;
bool g_geomDragPendingDirty = false;
ImVec2 g_lastViewport {};

void LoadGeometryFromConfig()
{
    const auto* cfg = Config::Instance();
    const int dx = cfg->PunkDockPosX.value_or_default();
    const int dy = cfg->PunkDockPosY.value_or_default();
    g_dockHasCustomPos = (dx >= 0 && dy >= 0);
    if (g_dockHasCustomPos)
        g_dockPos = ImVec2(static_cast<float>(dx), static_cast<float>(dy));
    g_dockSize = ImVec2(static_cast<float>(std::clamp(cfg->PunkDockWidth.value_or_default(), 720, 3840)),
                        static_cast<float>(std::clamp(cfg->PunkDockHeight.value_or_default(), 164, 1440)));

    const int wx = cfg->PunkWinPosX.value_or_default();
    const int wy = cfg->PunkWinPosY.value_or_default();
    g_winHasCustomPos = (wx >= 0 && wy >= 0);
    if (g_winHasCustomPos)
        g_winPos = ImVec2(static_cast<float>(wx), static_cast<float>(wy));
    g_winSize = ImVec2(static_cast<float>(std::clamp(cfg->PunkWinWidth.value_or_default(), 640, 3840)),
                       static_cast<float>(std::clamp(cfg->PunkWinHeight.value_or_default(), 380, 2160)));

    g_geomLoaded = true;
    g_forceApplyGeom = true;
}

void SyncGeometryToConfig()
{
    auto* cfg = Config::Instance();
    cfg->PunkDockPosX = g_dockHasCustomPos ? static_cast<int>(std::lround(g_dockPos.x)) : -1;
    cfg->PunkDockPosY = g_dockHasCustomPos ? static_cast<int>(std::lround(g_dockPos.y)) : -1;
    cfg->PunkDockWidth = std::clamp(static_cast<int>(std::lround(g_dockSize.x)), 720, 3840);
    cfg->PunkDockHeight = std::clamp(static_cast<int>(std::lround(g_dockSize.y)), 164, 1440);

    cfg->PunkWinPosX = g_winHasCustomPos ? static_cast<int>(std::lround(g_winPos.x)) : -1;
    cfg->PunkWinPosY = g_winHasCustomPos ? static_cast<int>(std::lround(g_winPos.y)) : -1;
    cfg->PunkWinWidth = std::clamp(static_cast<int>(std::lround(g_winSize.x)), 640, 3840);
    cfg->PunkWinHeight = std::clamp(static_cast<int>(std::lround(g_winSize.y)), 380, 2160);
}

void ResetGeometryDefaults(bool dockPosOnly)
{
    if (dockPosOnly)
    {
        g_dockHasCustomPos = false;
    }
    else
    {
        g_dockHasCustomPos = false;
        g_dockSize = ImVec2(1180.0f, 192.0f);
        g_winHasCustomPos = false;
        g_winSize = ImVec2(780.0f, 560.0f);
    }
    SyncGeometryToConfig();
    g_forceApplyGeom = true;
}

void ClampRectToViewport(ImVec2& pos, ImVec2& size, float minW, float minH, float vw, float vh)
{
    const float maxW = (std::max)(320.0f, vw - 16.0f);
    const float maxH = (std::max)(160.0f, vh - 16.0f);
    size.x = std::clamp(size.x, (std::min)(minW, maxW), maxW);
    size.y = std::clamp(size.y, (std::min)(minH, maxH), maxH);
    pos.x = std::clamp(pos.x, 8.0f, (std::max)(8.0f, vw - size.x - 8.0f));
    pos.y = std::clamp(pos.y, 8.0f, (std::max)(8.0f, vh - size.y - 8.0f));
}

void MarkAllBackendsChanged()
{
    for (auto& kv : State::Instance().changeBackend)
        kv.second = true;
}

void MarkDirty(bool needsRestart = false)
{
    g_dirty = true;
    if (needsRestart)
        g_restartPending = true;
}

void RefreshCustomFgPlugins()
{
    g_customFgPlugins = Nvngx_Custom::DiscoverPlugins();
    g_customPluginsScanned = true;
}

std::string ApiShortName(API api)
{
    switch (api)
    {
    case DX12:
        return "D3D12";
    case DX11:
        return "D3D11";
    case Vulkan:
        return "Vulkan";
    case DX9:
        return "D3D9";
    case OpenGL:
        return "OpenGL";
    default:
        return "—";
    }
}

std::string ActiveUpscalerShortName()
{
    auto* f = State::Instance().currentFeature;
    if (f == nullptr)
        return "Sin escalador";

    switch (f->GetUpscalerType())
    {
    case Upscaler::FFX:
    case Upscaler::FFX_on12:
        return FfxApiProxy::VersionDx12_SR().major >= 4 ? "FSR 4" : "FSR 3.1 / FFX";
    case Upscaler::XeSS:
    case Upscaler::XeSS_on12:
        return "XeSS";
    case Upscaler::FSR22:
    case Upscaler::FSR22_on12:
        return "FSR 2.2";
    case Upscaler::FSR21:
    case Upscaler::FSR21_on12:
        return "FSR 2.1.2";
    case Upscaler::FSR31:
        return "FSR 3.1";
    case Upscaler::DLSS:
    case Upscaler::DLSS_on12:
        return "DLSS";
    case Upscaler::DLSSD:
        return "DLSS-D";
    case Upscaler::FSR_RR:
        return "FSR-RR";
    case Upscaler::OpenNrRr:
        return "OpenRR";
    case Upscaler::OpenSr:
        return "OpenSR";
    default:
        return f->Name();
    }
}

bool IsRayReconFeatureActive(std::string* outLabel = nullptr)
{
    auto& state = State::Instance();

    // Check active OptiScaler feature first: if the game switched back to SuperSampling (FFX/XeSS/DLSS/FSR2),
    // Ray Reconstruction is OFF even if WrongGPU plugin was loaded earlier in the session.
    if (auto* f = state.currentFeature; f != nullptr && !f->IsFrozen())
    {
        const auto t = f->GetUpscalerType();
        if (t == Upscaler::OpenNrRr)
        {
            if (outLabel)
                *outLabel = "OpenRR";
            return true;
        }
        if (t == Upscaler::FSR_RR)
        {
            if (outLabel)
                *outLabel = _stricmp(Config::Instance()->PunkRrEngine.value_or_default().c_str(), "amdnr") == 0
                                ? "AMDNR RR"
                                : "FSR-RR 1.2";
            return true;
        }
        if (t == Upscaler::DLSSD)
        {
            if (outLabel)
                *outLabel = "DLSS-D";
            return true;
        }
        // Regular SR upscaler is active -> RR is NOT active
        return false;
    }

    if (PluginApi::NgxRayReconstruction() != nullptr && state.activePunkRrEngine == PunkRrEngine::WrongGPU)
    {
        std::string pluginName;
        if (PluginApi::ReportedUpscaler(&pluginName, nullptr) || state.currentFeature == nullptr)
        {
            if (outLabel)
                *outLabel = pluginName.empty() ? "WrongGPU RR" : pluginName;
            return true;
        }
    }

    return false;
}

bool UsesNvngxOrGameDlssg()
{
    const auto& state = State::Instance();
    const auto* cfg = Config::Instance();
    return state.activeFgInput == FGInput::NvngxFG || state.GameDlssgBlocksOwnFG() ||
           (state.currentFG == nullptr && cfg->FGInput.value_or_default() == FGInput::NvngxFG);
}

bool IsNativeXeFgPassthrough()
{
    const auto& state = State::Instance();
    return XeFGInputs::Passthrough() ||
           (state.activeFgInput == FGInput::XeFG && state.activeFgOutput == FGOutput::NoFG);
}

bool IsNativeFsrFgPassthrough()
{
    const auto& state = State::Instance();
    return (state.fsrfgInputActive && state.activeFgOutput == FGOutput::NoFG) ||
           ((state.activeFgInput == FGInput::FSRFG || state.activeFgInput == FGInput::FSRFG30) &&
            state.activeFgOutput == FGOutput::NoFG);
}

bool IsFgSwitchOn()
{
    const auto* cfg = Config::Instance();
    if (IsNativeXeFgPassthrough())
        return !(cfg->FGXeFGOverrideInterpolationCount.has_value() &&
                 cfg->FGXeFGOverrideInterpolationCount.value() == 0);
    if (UsesNvngxOrGameDlssg())
        return !(cfg->FGDLSSGOverrideInterpolationCount.has_value() &&
                 cfg->FGDLSSGOverrideInterpolationCount.value() == 0);
    return cfg->IsFGEnabled();
}

void ApplyFgSwitch(bool enable)
{
    auto& state = State::Instance();
    auto* cfg = Config::Instance();

    if (IsNativeXeFgPassthrough())
    {
        if (!enable)
        {
            if (cfg->FGXeFGOverrideInterpolationCount.has_value() &&
                cfg->FGXeFGOverrideInterpolationCount.value() > 0)
            {
                g_savedXeFgOverride = cfg->FGXeFGOverrideInterpolationCount.value();
            }
            cfg->FGXeFGOverrideInterpolationCount = 0;
        }
        else
        {
            if (g_savedXeFgOverride > 0)
                cfg->FGXeFGOverrideInterpolationCount = g_savedXeFgOverride;
            else
                cfg->FGXeFGOverrideInterpolationCount.reset();
        }
    }
    else if (UsesNvngxOrGameDlssg())
    {
        if (!enable)
        {
            if (cfg->FGDLSSGOverrideInterpolationCount.has_value() &&
                cfg->FGDLSSGOverrideInterpolationCount.value() > 0)
            {
                g_savedDlssgOverride = cfg->FGDLSSGOverrideInterpolationCount.value();
            }
            else if (state.dlssgLastSetFrames > 0)
            {
                g_savedDlssgOverride = state.dlssgLastSetFrames;
            }
            cfg->FGDLSSGOverrideInterpolationCount = 0;
            cfg->FGDLSSGOverrideForceDMFG = false;
        }
        else
        {
            if (g_savedDlssgOverride > 0)
                cfg->FGDLSSGOverrideInterpolationCount = g_savedDlssgOverride;
            else
                cfg->FGDLSSGOverrideInterpolationCount.reset();
        }
        StreamlineHooks::updateDlssgOptions();
    }
    else if (state.openFgActive && state.activeFgOutput == FGOutput::FSRFG)
    {
        cfg->OpenFGEnabled = enable;
        if (enable)
            state.fgChanged = true;
    }
    else
    {
        cfg->FGEnabled = enable;
        state.fgChanged = true;
    }
}

bool IsFgActiveNow(int* outMultiplier = nullptr, std::string* outName = nullptr)
{
    auto& state = State::Instance();
    const auto* cfg = Config::Instance();

    const bool nvngxReplActive = state.activeFgNvngx != FGNvngxReplacement::None &&
                                 (Nvngx_FG::isDx12Available() || Nvngx_FG::isVulkanAvailable());
    const bool nativeOrNhDlssg =
        state.gameDlssgNative ||
        (state.activeFgInput == FGInput::NvngxFG && state.activeFgNvngx == FGNvngxReplacement::None);
    if (nvngxReplActive || nativeOrNhDlssg)
    {
        const bool forcedOff = cfg->FGDLSSGOverrideInterpolationCount.has_value() &&
                               cfg->FGDLSSGOverrideInterpolationCount.value() == 0;
        const int gameReq = StreamlineHooks::GameRequestedInterpolationCount();
        const bool gameActive = (gameReq > 0) || (state.dlssgLastSetMode != sl::DLSSGMode::eOff);
        const bool enabled = !forcedOff && gameActive;
        const bool dmfgOn = cfg->FGDLSSGOverrideForceDMFG.value_or_default() && state.dlssgGameDMFGSupported;

        int providerMax = 1;
        if (nvngxReplActive)
            providerMax = (std::max)(Nvngx_FG::getMaxFakeFramesCount(), 1);
        else if (state.dlssgMfgMax.has_value() && state.dlssgMfgMax.value() >= 1)
            providerMax = state.dlssgMfgMax.value();
        int fakeFrames = 1;
        if (nvngxReplActive && state.activeFgNvngx == FGNvngxReplacement::OpenFG &&
            OpenFG::PacerInstalled() && OpenFG::PacerOwnFrames() > 0)
            fakeFrames = static_cast<int>(OpenFG::PacerOwnFrames());
        else if (state.dlssgDetectedInterpolationCount > 0)
            fakeFrames = state.dlssgDetectedInterpolationCount;
        else if (state.dlssgLastSetFrames > 0)
            fakeFrames = state.dlssgLastSetFrames;
        else if (!dmfgOn && cfg->FGDLSSGOverrideInterpolationCount.has_value() &&
                 cfg->FGDLSSGOverrideInterpolationCount.value() > 0)
            fakeFrames = cfg->FGDLSSGOverrideInterpolationCount.value();
        else if (gameReq > 0)
            fakeFrames = gameReq;
        else
            fakeFrames = cfg->FGDLSSGInterpolationCount.value_or_default();

        fakeFrames = std::clamp(fakeFrames, 1, providerMax);
        const int mult = std::clamp(fakeFrames + 1, 2, 8);
        if (outMultiplier)
            *outMultiplier = enabled ? mult : 1;
        if (outName)
        {
            if (nvngxReplActive)
                *outName = Nvngx_FG::activeProviderName();
            else
                *outName = (IdentifyGpu::getPrimaryGpu().vendorId == VendorId::Nvidia) ? "DLSS-G" : "NeuralHub DLSS-G";
        }
        return enabled;
    }

    if (state.currentFG != nullptr && state.currentFG->IsActive() && !state.currentFG->IsPaused())
    {
        int mult = 2;
        if (state.openFgActive && state.activeFgOutput == FGOutput::FSRFG)
        {
            mult = (OpenFG::PacerFed() && OpenFG::PacerOwnFrames() > 0)
                       ? std::clamp<int>(static_cast<int>(OpenFG::PacerOwnFrames()) + 1, 2, 6)
                       : 2;
        }
        else if (state.activeFgOutput == FGOutput::XeFG)
        {
            const int live = state.currentFG->GetInterpolatedFrameCount();
            const int cfgCount = cfg->FGXeFGInterpolationCount.value_or_default();
            mult = std::clamp((live > 0 ? live : cfgCount) + 1, 2, 8);
        }
        else if (state.activeFgOutput == FGOutput::DLSSG)
        {
            const int live = state.dlssgDetectedInterpolationCount;
            const int cfgCount = cfg->FGDLSSGInterpolationCount.value_or_default();
            mult = std::clamp((live > 0 ? live : cfgCount) + 1, 2, 8);
        }
        if (outMultiplier)
            *outMultiplier = mult;
        if (outName)
        {
            switch (state.activeFgOutput)
            {
            case FGOutput::FSRFG:
                *outName = state.openFgActive ? "OpenFG" : "FSR 3/4 FG";
                break;
            case FGOutput::OpenFG:
                *outName = "OpenFG";
                break;
            case FGOutput::XeFG:
                *outName = "Intel XeFG";
                break;
            case FGOutput::Reprojection:
                *outName = "Reprojection FG";
                break;
            case FGOutput::DLSSG:
                *outName = (state.activeFgNvngx != FGNvngxReplacement::None) ? Nvngx_FG::activeProviderName()
                                                                             : "DLSS-G";
                break;
            default:
                *outName = "FG";
                break;
            }
        }
        return true;
    }

    if (IsNativeXeFgPassthrough())
    {
        uint32_t passCount = 1;
        const bool forcedOff = cfg->FGXeFGOverrideInterpolationCount.has_value() &&
                               cfg->FGXeFGOverrideInterpolationCount.value() == 0;
        const bool enabled = !forcedOff && XeFGInputs::IsPassthroughActive(&passCount);
        int fakeFrames = static_cast<int>(passCount > 0 ? passCount : 1u);
        if (cfg->FGXeFGOverrideInterpolationCount.has_value() && cfg->FGXeFGOverrideInterpolationCount.value() > 0)
            fakeFrames = cfg->FGXeFGOverrideInterpolationCount.value();
        if (outMultiplier)
            *outMultiplier = enabled ? std::clamp(fakeFrames + 1, 2, 8) : 1;
        if (outName)
            *outName = "XeFG Nativo";
        return enabled;
    }

    if (IsNativeFsrFgPassthrough())
    {
        const bool enabled = state.fsrfgInputActive;
        if (outMultiplier)
            *outMultiplier = enabled ? 2 : 1;
        if (outName)
            *outName = (state.activeFgInput == FGInput::FSRFG30) ? "FSR 3.0 Nativo" : "FSR 3.1 Nativo";
        return enabled;
    }

    if (outMultiplier)
        *outMultiplier = 1;
    if (outName)
        *outName = "Apagado";
    return false;
}

// ============================================================================
// CATÁLOGO UNIFICADO DE ESCALADORES Y ESTADO UNIFICADO DE FRAME GEN
// ============================================================================
struct UpscalerSpec
{
    Upscaler value;
    const char* label;
    const char* sublabel;
    const char* tip;
};

constexpr std::array<UpscalerSpec, 6> kUpscalerCatalog = {{
    { Upscaler::FFX, "FSR 4 / 3.1 (FFX)", "FFX 4.1 / 3.1",
      "AMD FidelityFX Super Resolution 4 (FP8 en RDNA 4) o FSR 3.1 según el proveedor FFX seleccionado." },
    { Upscaler::XeSS, "XeSS", "Intel XeSS 2.0",
      "Intel Xe Super Sampling 2.0 (DP4a en GPU AMD/NVIDIA o XMX en Intel Arc)." },
    { Upscaler::FSR22, "FSR 2.2", "FidelityFX 2.2",
      "AMD FSR 2.2.1 temporal clásico. Útil si un motor presenta artefactos con FSR 3.1/4." },
    { Upscaler::FSR21, "FSR 2.1.2", "FidelityFX 2.1",
      "AMD FSR 2.1.2 legado para máxima compatibilidad en juegos antiguos." },
    { Upscaler::DLSS, "DLSS", "NVIDIA NGX",
      "Passthrough directo a nvngx_dlss.dll (en AMD usa NeuralHub 0.9.0 si está instalado)." },
    { Upscaler::OpenSr, "OpenSR (DLSS AMD)", "Presets K / L / M",
      "Ejecuta los pesos reales de nvngx_dlss.dll en GPU AMD RDNA 4 mediante OpenSrRuntime.dll (Presets K, L, M)." },
}};

Upscaler GetConfiguredUpscaler()
{
    const auto* cfg = Config::Instance();
    return cfg->OpenSrEnabled.value_or_default() ? Upscaler::OpenSr : cfg->Dx12Upscaler.value_or_default();
}

int GetConfiguredUpscalerIndex()
{
    const Upscaler cur = GetConfiguredUpscaler();
    for (int i = 0; i < static_cast<int>(kUpscalerCatalog.size()); ++i)
    {
        if (kUpscalerCatalog[i].value == cur)
            return i;
    }
    return 0;
}

std::string GetActiveFfxVariantShortLabel()
{
    const auto curVar = Config::Instance()->FfxSrVariant.value_or_default();
    if (curVar.empty() || _stricmp(curVar.c_str(), "default") == 0)
        return {};
    if (_stricmp(curVar.c_str(), "community-4.1.1b") == 0)
        return "FSR 4.1.1B";
    if (_stricmp(curVar.c_str(), "helixsr") == 0)
        return "HelixSR";
    if (_stricmp(curVar.c_str(), "wronggpu") == 0)
        return "WrongGPU";
    const size_t sep = curVar.find_last_of(":/\\");
    std::string shortName = (sep != std::string::npos) ? curVar.substr(sep + 1) : curVar;
    if (shortName.size() > 18)
        shortName.resize(18);
    return shortName;
}

std::array<PunkWidgets::RichComboItem, 6> BuildUpscalerComboItems(bool includeSublabels)
{
    auto& state = State::Instance();
    const Upscaler curUp = GetConfiguredUpscaler();
    const bool openSrOk = g_diskCache.openSrUsable || (curUp == Upscaler::OpenSr) ||
                          (state.currentFeature != nullptr &&
                           state.currentFeature->GetUpscalerType() == Upscaler::OpenSr);
    const std::string& openSrReason = g_diskCache.openSrReason;

    std::array<PunkWidgets::RichComboItem, 6> items {};
    for (int i = 0; i < static_cast<int>(kUpscalerCatalog.size()); ++i)
    {
        const auto& spec = kUpscalerCatalog[i];
        const bool isOpenSr = (spec.value == Upscaler::OpenSr);
        const bool itemEnabled = !isOpenSr || openSrOk;
        const char* sub = nullptr;
        if (isOpenSr && !itemEnabled)
            sub = "No disp.";
        else if (includeSublabels)
            sub = spec.sublabel;
        const char* tip = (isOpenSr && !itemEnabled && !openSrReason.empty()) ? openSrReason.c_str() : spec.tip;
        items[i] = { spec.label, sub, tip, itemEnabled };
    }
    return items;
}

void ApplyUpscalerSelection(int idx, bool rrActive)
{
    auto* cfg = Config::Instance();
    auto& state = State::Instance();
    const int safeIdx = std::clamp(idx, 0, static_cast<int>(kUpscalerCatalog.size()) - 1);
    const auto& spec = kUpscalerCatalog[safeIdx];
    cfg->Dx12Upscaler = spec.value;
    cfg->OpenSrEnabled = (spec.value == Upscaler::OpenSr);
    if (!rrActive)
    {
        state.newBackend = spec.value;
        MarkAllBackendsChanged();
        PunkWidgets::ShowToast(std::string("Escalador → ") + spec.label);
    }
    else
    {
        PunkWidgets::ShowToast(std::string("Escalador de respaldo → ") + spec.label);
    }
    MarkDirty();
}

struct FgUiStatus
{
    std::string chipText;
    std::string compactText;
    const char* tooltip = "";
    bool isLive = false;
    bool isWarn = false;
};

FgUiStatus ResolveFgUiStatus(const PunkHud::TelemetryFrame& tel)
{
    const auto& state = State::Instance();
    FgUiStatus st {};
    if (tel.fgActive)
    {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "ON %d× · %s", tel.fgMultiplier, tel.fgLabel.c_str());
        st.chipText = buf;
        st.compactText = tel.fgLabel;
        st.tooltip = "Frame Generation activo en tiempo real en esta sesión.";
        st.isLive = true;
        return st;
    }
    if (state.fgSettingsChanged)
    {
        st.chipText = "Pendiente reiniciar";
        st.compactText = "Reiniciar";
        st.tooltip = "Cambiaste el motor o entradas de Frame Gen. Guarda y reinicia el juego para aplicarlo.";
        st.isWarn = true;
        return st;
    }
    if (IsFgSwitchOn())
    {
        st.chipText = "En espera";
        st.compactText = "En espera";
        st.tooltip = "Activar FG está encendido, pero el juego aún no ha activado o enviado fotogramas de FG.";
        st.isWarn = true;
        return st;
    }
    st.chipText = "Apagado";
    st.compactText = "Apagado";
    st.tooltip = "Frame Generation desactivado en la sesión actual.";
    return st;
}

int DetectDisplayRefreshHz()
{
    DEVMODEW dm {};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30 &&
        dm.dmDisplayFrequency <= 1000)
    {
        return static_cast<int>(dm.dmDisplayFrequency);
    }
    return 144;
}

float ComputeOptimalVrrCap(int hz)
{
    if (hz <= 30)
        return static_cast<float>(hz);
    const float f = static_cast<float>(hz);
    return std::floor(f - (f * f) / 3600.0f);
}

void SyncHexFromConfig()
{
    const auto* cfg = Config::Instance();
    std::snprintf(g_hexBg, sizeof(g_hexBg), "%s", cfg->PunkCustomBg.value_or_default().c_str());
    std::snprintf(g_hexSurf, sizeof(g_hexSurf), "%s", cfg->PunkCustomSurface.value_or_default().c_str());
    std::snprintf(g_hexAcc, sizeof(g_hexAcc), "%s", cfg->PunkCustomAccent.value_or_default().c_str());
    g_hexInit = true;
}

void SameLineRight(float width, float minGap = 6.0f)
{
    ImGui::SameLine(0.0f, minGap);
    const float targetX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - width;
    if (targetX > ImGui::GetCursorPosX())
        ImGui::SetCursorPosX(targetX);
}

int GetActiveFgMaxGenerated()
{
    auto& state = State::Instance();
    const auto* cfg = Config::Instance();

    if (IsNativeXeFgPassthrough())
    {
        const int passMax = static_cast<int>(XeFGInputs::MaxInterpolations());
        if (passMax >= 1)
            return std::clamp(passMax, 1, 7);
        return cfg->FGXeFGUnlockEnabled.value_or_default() ? 7 : 3;
    }

    if (IsNativeFsrFgPassthrough())
        return 1; // Native FSR 3.x is 2x

    const bool isXeFg = (state.activeFgOutput == FGOutput::XeFG ||
                         (state.activeFgInput != FGInput::NvngxFG && cfg->FGOutput.value_or_default() == FGOutput::XeFG));
    if (isXeFg)
    {
        if (state.currentFG != nullptr)
            return std::clamp(state.currentFG->GetMaxInterpolationCount(), 1, 7);
        return cfg->FGXeFGUnlockEnabled.value_or_default() ? 7 : 3;
    }

    if ((state.openFgActive && state.activeFgOutput == FGOutput::FSRFG) ||
        (state.activeFgInput != FGInput::NvngxFG && cfg->FGOutput.value_or_default() == FGOutput::OpenFG))
    {
        return static_cast<int>(OpenFG::MaxGenerated); // up to 6x
    }

    if (state.activeFgOutput == FGOutput::FSRFG || state.activeFgOutput == FGOutput::Reprojection)
        return 1; // 2x only

    if (UsesNvngxOrGameDlssg() || state.activeFgOutput == FGOutput::DLSSG)
    {
        const auto activeNvx = (state.activeFgNvngx != FGNvngxReplacement::None)
                                   ? state.activeFgNvngx
                                   : cfg->FGNvngxReplacement.value_or_default();

        if (activeNvx == FGNvngxReplacement::Nukems || activeNvx == FGNvngxReplacement::FFX)
            return 1; // Nukem9 dlssg-to-fsr3 and Nvngx FFX are strictly 2x

        if (activeNvx == FGNvngxReplacement::OpenFG)
        {
            const int nvxMax = Nvngx_FG::getMaxFakeFramesCount();
            return std::clamp(nvxMax > 0 ? nvxMax : static_cast<int>(OpenFG::MaxGenerated), 1,
                              static_cast<int>(OpenFG::MaxGenerated));
        }

        if (activeNvx == FGNvngxReplacement::Arturs || activeNvx == FGNvngxReplacement::Combo)
        {
            int maxGen = 5; // DLSS Enabler / Combo support up to 6x
            if (const int nvxMax = Nvngx_FG::getMaxFakeFramesCount(); nvxMax > maxGen)
                maxGen = nvxMax;
            return std::clamp(maxGen, 1, 7);
        }

        if (activeNvx == FGNvngxReplacement::Custom)
        {
            int maxGen = Nvngx_FG::getMaxFakeFramesCount();
            const auto& customName = !state.activeFgNvngxCustomName.empty() ? state.activeFgNvngxCustomName
                                                                            : cfg->FGNvngxCustomName.value_or_default();
            if (maxGen <= 0 && !customName.empty())
            {
                if (!g_customPluginsScanned)
                    RefreshCustomFgPlugins();
                for (const auto& p : g_customFgPlugins)
                {
                    if (_stricmp(p.name.c_str(), customName.c_str()) == 0)
                    {
                        maxGen = p.maxFakeFrames;
                        break;
                    }
                }
            }
            if (maxGen <= 0)
                maxGen = 5;
            if (state.dlssgMfgMax.has_value() && state.dlssgMfgMax.value() > maxGen)
                maxGen = state.dlssgMfgMax.value();
            return std::clamp(maxGen, 1, 7);
        }

        // Real DLSS-G / NeuralHub
        if (state.dlssgMfgMax.has_value() && state.dlssgMfgMax.value() >= 1)
            return std::clamp(state.dlssgMfgMax.value(), 1, 7);
        if (state.currentFG != nullptr)
            return std::clamp(state.currentFG->GetMaxInterpolationCount(), 1, 7);
        return 1;
    }

    return 1;
}

float CalcSegmentedWidth(const char* const* labels, int count)
{
    return PunkWidgets::CalcSegmentedWidth(labels, count);
}

// ============================================================================
// CABECERA COMPACTA CON BARRA DE ACENTO Y CADENA DE PIPELINE EN VIVO
// ============================================================================
void RenderHeader(const PunkHud::TelemetryFrame& tel, bool* isVisible)
{
    const auto& pal = PunkTheme::Current();
    const auto& fonts = PunkTheme::GetFonts();
    auto& state = State::Instance();
    auto* cfg = Config::Instance();

    // 3px vertical accent bar next to PUNKScaler brand
    {
        const float lineH = ImGui::GetFrameHeight();
        const float barH = 14.0f;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const float yOff = (lineH - barH) * 0.5f;
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + yOff), ImVec2(p.x + 3.0f, p.y + yOff + barH),
                                                  ImGui::GetColorU32(pal.accentUi), 1.0f);
        ImGui::Dummy(ImVec2(3.0f, lineH));
        ImGui::SameLine(0.0f, 6.0f);
    }

    if (fonts.semibold != nullptr)
        ImGui::PushFont(fonts.semibold);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("PUNKScaler");
    if (fonts.semibold != nullptr)
        ImGui::PopFont();

    // Live pipeline pill clickable -> compact hook popover
    ImGui::SameLine(0.0f, 10.0f);
    const std::string exeName = wstring_to_string(Util::ExePath().filename().wstring());
    std::string pillLabel = exeName + " · " + ApiShortName(state.api) + "  |  " +
                            (tel.rrActive ? tel.rrLabel : tel.upscalerLabel);
    if (tel.fgActive)
    {
        char fgTag[48];
        std::snprintf(fgTag, sizeof(fgTag), " → %s %d×", tel.fgLabel.c_str(), tel.fgMultiplier);
        pillLabel += fgTag;
    }

    ImGui::PushStyleColor(ImGuiCol_Button, pal.surfaceAlpha);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.surfaceHover);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.text);
    if (ImGui::Button(pillLabel.c_str()))
        ImGui::OpenPopup("##PunkHookPop");
    ImGui::PopStyleColor(4);
    PunkWidgets::ItemTooltip("Pipeline activo en tiempo real. Haz clic para ver resolución, GPU y motores cargados.");

    if (ImGui::BeginPopup("##PunkHookPop"))
    {
        const auto gpu = IdentifyGpu::getPrimaryGpu();
        PunkWidgets::KeyValueRow("Ejecutable", exeName.c_str());
        PunkWidgets::KeyValueRow("API gráfica", ApiShortName(state.api).c_str());
        PunkWidgets::KeyValueRow("GPU", gpu.name.empty() ? "—" : gpu.name.c_str());
        char resBuf[64];
        if (tel.renderW > 0 && tel.displayW > 0)
            std::snprintf(resBuf, sizeof(resBuf), "%u×%u → %u×%u", tel.renderW, tel.renderH, tel.displayW, tel.displayH);
        else
            std::snprintf(resBuf, sizeof(resBuf), "—");
        PunkWidgets::KeyValueRow("Resolución", resBuf);
        PunkWidgets::KeyValueRow("Escalador", tel.upscalerLabel.c_str());
        PunkWidgets::KeyValueRow("Frame Gen", tel.fgActive ? tel.fgLabel.c_str() : "Apagado");
        PunkWidgets::KeyValueRow("Ray Recon", tel.rrActive ? tel.rrLabel.c_str() : "Apagado");
        {
            const auto nrKind = DlssNr::Backend::ActiveKindFromConfig();
            const bool nrOnNow = cfg->DlssNrEnabled.value_or_default() && nrKind != DlssNr::Backend::Kind::Off;
            char nrPopBuf[64] {};
            if (!nrOnNow)
            {
                std::snprintf(nrPopBuf, sizeof(nrPopBuf), "Apagado");
            }
            else
            {
                const char* kName = (nrKind == DlssNr::Backend::Kind::Daniel)      ? "danielblnc"
                                    : (nrKind == DlssNr::Backend::Kind::Mochizuki) ? "Mochizuki"
                                                                                   : "lmxxf";
                const float ms = DlssNr::AmdBridge::NeuralMsLast();
                if (ms > 0.01f)
                    std::snprintf(nrPopBuf, sizeof(nrPopBuf), "%s · %.1f ms", kName, ms);
                else
                    std::snprintf(nrPopBuf, sizeof(nrPopBuf), "%s", kName);
            }
            PunkWidgets::KeyValueRow("Neural", nrPopBuf);
        }
        ImGui::EndPopup();
    }

    // Right side controls: [Reiniciar] [Revertir] [Guardar] [×]
    const float closeW = 26.0f;
    const float saveW = 74.0f;
    const float revertW = 68.0f;
    const float restartW = g_restartPending ? 84.0f : 0.0f;
    const float spacing = 6.0f;
    const float totalRight = closeW + saveW + revertW + (g_restartPending ? restartW + spacing : 0.0f) + spacing * 2.0f;

    SameLineRight(totalRight, 8.0f);

    if (g_restartPending)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.surfaceAlpha);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.surfaceAlpha);
        ImGui::PushStyleColor(ImGuiCol_Border, pal.statusWarn);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.statusWarn);
        ImGui::Button("Reiniciar", ImVec2(restartW, 0.0f));
        PunkWidgets::ItemTooltip("Hay cambios guardados o pendientes que aplican al reiniciar el juego.");
        ImGui::PopStyleColor(4);
        ImGui::SameLine(0.0f, spacing);
    }

    if (!g_dirty)
        ImGui::BeginDisabled();
    if (ImGui::Button("Revertir", ImVec2(revertW, 0.0f)))
    {
        cfg->LoadFromPath(Util::DllPath().parent_path().c_str());
        MenuCommon::ApplyThemeStyle();
        SyncHexFromConfig();
        LoadGeometryFromConfig();
        g_dirty = false;
        g_restartPending = false;
        g_pendingRrEngineIdx = -1;
        g_nrPendingSliders.clear();
        PunkWidgets::ShowToast("Cambios revertidos desde OptiScaler.ini");
    }
    if (!g_dirty)
        ImGui::EndDisabled();

    ImGui::SameLine(0.0f, spacing);

    const bool saveClicked =
        g_dirty ? PunkWidgets::AccentButton("Guardar", ImVec2(saveW, 0.0f)) : ImGui::Button("Guardar", ImVec2(saveW, 0.0f));
    if (saveClicked)
    {
        SyncGeometryToConfig();
        if (cfg->SaveIni())
        {
            g_dirty = false;
            g_geomDragPendingDirty = false;
            PunkWidgets::ShowToast(g_restartPending ? "Guardado · Requiere reiniciar el juego"
                                                    : "Guardado en OptiScaler.ini",
                                   g_restartPending);
        }
        else
        {
            PunkWidgets::ShowToast("Error al escribir OptiScaler.ini", true);
        }
    }

    ImGui::SameLine(0.0f, spacing);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
    if (ImGui::Button("×##ClosePunk", ImVec2(closeW, 0.0f)) && isVisible != nullptr)
        *isVisible = false;
    ImGui::PopStyleColor(3);
}

// ============================================================================
// BARRA DE 8 PESTAÑAS (CON INDICADOR INFERIOR DE 2PX EN ACENTO)
// ============================================================================
void RenderTabBar()
{
    const auto& pal = PunkTheme::Current();
    const auto& fonts = PunkTheme::GetFonts();

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9.0f, 5.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);

    const float padX = ImGui::GetStyle().FramePadding.x;
    for (int i = 0; i < TabCount; ++i)
    {
        if (i > 0)
            ImGui::SameLine();

        const bool active = (g_activeTab == i);
        if (fonts.medium != nullptr)
            ImGui::PushFont(fonts.medium);
        const float tabW = ImGui::CalcTextSize(kTabLabels[i]).x + padX * 2.0f;
        if (fonts.medium != nullptr)
            ImGui::PopFont();

        if (active)
        {
            if (fonts.medium != nullptr)
                ImGui::PushFont(fonts.medium);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(pal.text.x, pal.text.y, pal.text.z, 0.035f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(pal.text.x, pal.text.y, pal.text.z, 0.05f));
            ImGui::PushStyleColor(ImGuiCol_Text, pal.text);
        }
        else
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(pal.text.x, pal.text.y, pal.text.z, 0.025f));
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
        }

        if (ImGui::Button(kTabLabels[i], ImVec2(tabW, 0.0f)))
            g_activeTab = i;

        if (active)
        {
            const ImVec2 bMin = ImGui::GetItemRectMin();
            const ImVec2 bMax = ImGui::GetItemRectMax();
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(bMin.x + 6.0f, bMax.y - 2.0f),
                                                      ImVec2(bMax.x - 6.0f, bMax.y),
                                                      ImGui::GetColorU32(pal.accentUi), 1.0f);
        }

        ImGui::PopStyleColor(3);
        if (active && fonts.medium != nullptr)
            ImGui::PopFont();
    }

    ImGui::PopStyleVar(3);
    ImGui::Separator();
}

// ============================================================================
// PESTAÑA 1: RESUMEN (DOCK HORIZONTAL COMPACTO · 4 COLUMNAS · TELEMETRÍA REAL)
// ============================================================================
// ============================================================================
// V-SYNC (compartido: on/off en Resumen, opciones avanzadas en Frame Gen)
// ForceVsync vacío = lo decide el juego; true = V-Sync forzado; false = presentación inmediata.
// ============================================================================
bool IsVsyncApplicable()
{
    const auto api = State::Instance().swapchainApi;
    return api != Vulkan && api != DX9;
}

void OnVsyncChanged()
{
    auto& state = State::Instance();
    // Igual que el menú original: XeFG se reinicia al cambiar V-Sync para evitar problemas con XeLL.
    if (state.activeFgOutput == FGOutput::XeFG && state.currentFG != nullptr)
        state.WAR_xefgRequestFGToggle = true;
    MarkDirty();
}

// On/off simple. Devuelve true si el usuario lo cambió.
bool RenderVsyncToggle()
{
    auto* cfg = Config::Instance();
    bool on = cfg->ForceVsync.has_value() && cfg->ForceVsync.value();
    if (!PunkWidgets::ToggleRow("V-Sync", &on, !IsVsyncApplicable(),
                                "Activado: fuerza V-Sync. Desactivado: presenta sin esperar al refresco (con VRR "
                                "permite tearing). Si no lo tocas, lo decide el juego."))
        return false;
    cfg->ForceVsync = on;
    OnVsyncChanged();
    return true;
}

// Sección completa para la pestaña Frame Gen: on/off + opciones avanzadas.
void RenderVsyncSection()
{
    auto* cfg = Config::Instance();
    const bool forced = cfg->ForceVsync.has_value();
    const bool forcedOn = forced && cfg->ForceVsync.value();
    PunkWidgets::SectionHeader("V-Sync", !IsVsyncApplicable() ? "No disponible (Vulkan / DX9)"
                                         : !forced           ? "Lo decide el juego"
                                         : forcedOn          ? "Forzado: activado"
                                                             : "Forzado: desactivado");
    if (!IsVsyncApplicable())
        return;

    RenderVsyncToggle();

    if (ImGui::CollapsingHeader("V-Sync avanzado"))
    {
        bool ovVs = cfg->OverrideVsync.value_or_default();
        if (PunkWidgets::ToggleRow("Sobrescribir V-Sync del juego", &ovVs, false,
                                   "Sobrescribe el V-Sync del juego (útil si XeFG queda atado al límite de V-Sync "
                                   "aunque lo apagues, como en Nioh 3). Requiere guardar y reiniciar.",
                                   true))
        {
            cfg->OverrideVsync = ovVs;
            MarkDirty(true);
        }

        // Con V-Sync forzado el intervalo mínimo efectivo es 1 (los hooks lo fuerzan a >= 1).
        static constexpr const char* kIntervals[] = { "1 (cada refresco)", "2", "3", "4" };
        int syncIdx = std::clamp(static_cast<int>(cfg->VsyncInterval.value_or_default()), 1, 4) - 1;
        if (PunkWidgets::ComboRow("Intervalo de sincronización", &syncIdx, kIntervals, 4, 180.0f, !forcedOn,
                                  "Intervalo de sincronización vertical (1 = cada refresco; 2+ = cada N refrescos, "
                                  "reduce los FPS efectivos). Solo aplica con V-Sync forzado en activado."))
        {
            cfg->VsyncInterval = static_cast<UINT>(syncIdx + 1);
            OnVsyncChanged();
        }

        ImGui::BeginDisabled(!forced);
        if (ImGui::Button("Dejar que decida el juego"))
        {
            cfg->ForceVsync.reset();
            OnVsyncChanged();
        }
        ImGui::EndDisabled();
    }
}
void RenderTabResumen(const PunkHud::TelemetryFrame& tel)
{
    const auto& pal = PunkTheme::Current();
    const auto& fonts = PunkTheme::GetFonts();
    auto* cfg = Config::Instance();
    auto& state = State::Instance();

    if (!ImGui::BeginTable("##DockGrid", 4, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp))
        return;

    ImGui::TableSetupColumn("c1", ImGuiTableColumnFlags_WidthStretch, 1.00f);
    ImGui::TableSetupColumn("c2", ImGuiTableColumnFlags_WidthStretch, 1.15f);
    ImGui::TableSetupColumn("c3", ImGuiTableColumnFlags_WidthStretch, 1.05f);
    ImGui::TableSetupColumn("c4", ImGuiTableColumnFlags_WidthStretch, 1.40f);
    ImGui::TableNextRow();

    // --- Columna 1: Escalado rápido ---
    ImGui::TableSetColumnIndex(0);
    {
        PunkWidgets::PushDimIfCleanView();
        ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
        ImGui::TextUnformatted("Escalado");
        ImGui::PopStyleColor();
        if (tel.renderW > 0 && tel.displayW > 0)
        {
            char resBuf[48];
            std::snprintf(resBuf, sizeof(resBuf), "%u×%u → %u×%u", tel.renderW, tel.renderH, tel.displayW, tel.displayH);
            SameLineRight(ImGui::CalcTextSize(resBuf).x, 6.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textMut);
            ImGui::TextUnformatted(resBuf);
            ImGui::PopStyleColor();
        }

        const float pct = (tel.displayW > 0 && tel.renderW > 0)
                              ? (static_cast<float>(tel.renderW) * 100.0f / static_cast<float>(tel.displayW))
                              : 0.0f;
        char scaleBuf[64];
        const std::string ffxVarShort =
            (GetConfiguredUpscaler() == Upscaler::FFX) ? GetActiveFfxVariantShortLabel() : std::string {};
        if (pct > 1.0f)
        {
            if (!tel.rrActive && !ffxVarShort.empty())
                std::snprintf(scaleBuf, sizeof(scaleBuf), "%.0f%% · %s", pct, ffxVarShort.c_str());
            else
                std::snprintf(scaleBuf, sizeof(scaleBuf), "%.0f%%", pct);
        }
        else
        {
            if (!tel.rrActive && !ffxVarShort.empty())
                std::snprintf(scaleBuf, sizeof(scaleBuf), "— · %s", ffxVarShort.c_str());
            else
                std::snprintf(scaleBuf, sizeof(scaleBuf), "—");
        }

        if (tel.rrActive)
        {
            PunkWidgets::KeyValueRow("Motor activo", tel.rrLabel.c_str(), &pal.statusWarn);
            PunkWidgets::ItemTooltip("Ray Reconstruction gestiona el escalado activo. Cambia de motor en la pestaña Ray Reconstruction.");
            PunkWidgets::KeyValueRow("Escala interna", scaleBuf);
        }
        else
        {
            if (!g_diskCache.scanned)
                RefreshDiskAvailabilityCache();
            int curUpIdx = GetConfiguredUpscalerIndex();
            const auto dockUpItems = BuildUpscalerComboItems(false);
            const float cmbW = (std::max)(120.0f, ImGui::GetContentRegionAvail().x);
            if (PunkWidgets::RichComboInline("##DockUp", &curUpIdx, dockUpItems.data(),
                                             static_cast<int>(dockUpItems.size()), cmbW, false,
                                             "Tecnología de superresolución DX12 (mismo selector que Escalado). Cambia al seleccionar.",
                                             false))
            {
                ApplyUpscalerSelection(curUpIdx, false);
            }
            PunkWidgets::KeyValueRow("Escala interna", scaleBuf);
        }
        PunkWidgets::PopDimIfCleanView();
    }

    // --- Columna 2: Frame Gen rápido ---
    ImGui::TableSetColumnIndex(1);
    {
        PunkWidgets::PushDimIfCleanView();
        const FgUiStatus fgSt = ResolveFgUiStatus(tel);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
        ImGui::TextUnformatted("Frame Gen");
        ImGui::PopStyleColor();
        SameLineRight(ImGui::CalcTextSize(fgSt.compactText.c_str()).x);
        ImGui::PushStyleColor(ImGuiCol_Text, fgSt.isLive ? pal.text : (fgSt.isWarn ? pal.statusWarn : pal.textSec));
        ImGui::TextUnformatted(fgSt.compactText.c_str());
        ImGui::PopStyleColor();
        PunkWidgets::ItemTooltip(fgSt.tooltip);

        bool fgOn = IsFgSwitchOn();
        if (PunkWidgets::ToggleRow("Activar FG", &fgOn, false, "Activa o desactiva la generación de fotogramas en vivo"))
        {
            ApplyFgSwitch(fgOn);
            MarkDirty();
        }
        RenderVsyncToggle();


        const int maxGen = GetActiveFgMaxGenerated();
        const bool nativeXePass = IsNativeXeFgPassthrough();
        const bool usesGameOverride = nativeXePass || UsesNvngxOrGameDlssg();
        const bool isOptiOpenFg = (!usesGameOverride && state.openFgActive && state.activeFgOutput == FGOutput::FSRFG);
        const bool isOptiXeFg = (!usesGameOverride && state.activeFgOutput == FGOutput::XeFG);
        const bool isOptiDlssg = (!usesGameOverride && state.activeFgOutput == FGOutput::DLSSG);

        if (maxGen <= 1)
        {
            PunkWidgets::KeyValueRow("Multiplicador", "2× (fijo)", &pal.textSec);
        }
        else
        {
            const int maxFixedButtons = std::clamp(maxGen, 1, 5); // Dock compact: up to 6x (full 8x in Frame Gen tab)
            if (usesGameOverride)
            {
                // Index 0 = Auto (follows game without overriding), 1..maxFixedButtons = 2x..6x
                static constexpr const char* kAutoMults[] = { "Auto", "2×", "3×", "4×", "5×", "6×" };
                const int btnCount = maxFixedButtons + 1;
                const bool hasOverride =
                    nativeXePass ? (cfg->FGXeFGOverrideInterpolationCount.has_value() &&
                                    cfg->FGXeFGOverrideInterpolationCount.value() > 0)
                                 : (cfg->FGDLSSGOverrideInterpolationCount.has_value() &&
                                    cfg->FGDLSSGOverrideInterpolationCount.value() > 0);
                const bool isDmfg = !nativeXePass && cfg->FGDLSSGOverrideForceDMFG.value_or_default() &&
                                    state.dlssgGameDMFGSupported;
                int curIdx = isDmfg ? -1 : 0;
                if (!isDmfg && hasOverride)
                {
                    const int ff = nativeXePass ? cfg->FGXeFGOverrideInterpolationCount.value()
                                                : cfg->FGDLSSGOverrideInterpolationCount.value();
                    curIdx = std::clamp(ff, 1, maxFixedButtons);
                }

                ImGui::AlignTextToFramePadding();
                ImGui::PushStyleColor(ImGuiCol_Text, isDmfg ? pal.accentText : pal.textSec);
                ImGui::TextUnformatted(isDmfg ? "DMFG" : "Mult.");
                ImGui::PopStyleColor();
                PunkWidgets::ItemTooltip(isDmfg
                                             ? "Dynamic MFG activo. Haz clic en Auto o 2×–6× para salir de DMFG y fijar modo."
                                             : "Auto usa el multiplicador del juego; 2×–6× fuerza un multiplicador fijo con reinicio limpio.");
                SameLineRight(CalcSegmentedWidth(kAutoMults, btnCount));
                if (PunkWidgets::Segmented("##DockMultAuto", &curIdx, kAutoMults, btnCount, !fgOn))
                {
                    if (curIdx == 0)
                    {
                        if (nativeXePass)
                        {
                            g_savedXeFgOverride = -1;
                            cfg->FGXeFGOverrideInterpolationCount.reset();
                        }
                        else
                        {
                            g_savedDlssgOverride = -1;
                            cfg->FGDLSSGOverrideInterpolationCount.reset();
                            cfg->FGDLSSGOverrideForceDMFG = false;
                            StreamlineHooks::updateDlssgOptions();
                        }
                    }
                    else
                    {
                        const int fakeFrames = curIdx; // 1=2x .. 5=6x
                        if (nativeXePass)
                        {
                            g_savedXeFgOverride = fakeFrames;
                            cfg->FGXeFGOverrideInterpolationCount = fakeFrames;
                            cfg->FGXeFGInterpolationCount = fakeFrames;
                        }
                        else
                        {
                            g_savedDlssgOverride = fakeFrames;
                            cfg->FGDLSSGOverrideInterpolationCount = fakeFrames;
                            cfg->FGDLSSGOverrideForceDMFG = false;
                            StreamlineHooks::updateDlssgOptions();
                        }
                    }
                    MarkDirty();
                }
            }
            else
            {
                static constexpr const char* kMults[] = { "2×", "3×", "4×", "5×", "6×" };
                const int curFf = isOptiOpenFg ? std::clamp(cfg->OpenFGMultiplier.value_or_default() - 1, 1, 5)
                                  : isOptiXeFg  ? cfg->FGXeFGInterpolationCount.value_or_default()
                                               : cfg->FGDLSSGInterpolationCount.value_or_default();
                int multIdx = std::clamp(curFf - 1, 0, maxFixedButtons - 1);
                const bool isDmfg = isOptiXeFg ? cfg->FGXeFGDynamicMFG.value_or_default()
                                               : (isOptiDlssg && cfg->FGDLSSGForceDMFG.value_or_default());
                ImGui::AlignTextToFramePadding();
                ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
                ImGui::TextUnformatted(isDmfg ? "DMFG" : "Mult.");
                ImGui::PopStyleColor();
                SameLineRight(CalcSegmentedWidth(kMults, maxFixedButtons));
                if (PunkWidgets::Segmented("##DockMult", &multIdx, kMults, maxFixedButtons, !fgOn))
                {
                    const int fakeFrames = multIdx + 1;
                    if (isOptiOpenFg)
                    {
                        cfg->OpenFGMultiplier = fakeFrames + 1;
                        cfg->OpenFGEnabled = true;
                        state.fgChanged = true;
                    }
                    else if (isOptiXeFg)
                    {
                        cfg->FGXeFGInterpolationCount = fakeFrames;
                        cfg->FGEnabled = true;
                        state.fgChanged = true;
                    }
                    else if (isOptiDlssg)
                    {
                        cfg->FGDLSSGInterpolationCount = fakeFrames;
                        cfg->FGDLSSGForceDMFG = false;
                        cfg->FGEnabled = true;
                        state.fgChanged = true;
                    }
                    MarkDirty();
                }
            }
        }
        PunkWidgets::PopDimIfCleanView();
    }

    // --- Columna 3: Ajustes rápidos útiles (Nitidez + Tope FPS/VRR + HUD rápido) ---
    ImGui::TableSetColumnIndex(2);
    {
        // 1. Slider Nitidez con Vista Limpia (honesto con RcasEnabled / OverrideSharpness)
        const bool sharpPassOn = cfg->RcasEnabled.value_or_default() || cfg->OverrideSharpness.value_or_default();
        float sharpPct = cfg->Sharpness.value_or_default() * 100.0f;
        if (PunkWidgets::SliderFloatRow(
                sharpPassOn ? "Nitidez" : "Nitidez (Off)", &sharpPct, 0.0f, 100.0f, 40.0f, "%.0f%%", true, false,
                sharpPassOn
                    ? "Ajuste de nitidez en vivo (doble clic o clic derecho para restablecer a 40%)."
                    : "El pase de nitidez está apagado. Arrastrar este slider lo activa automáticamente."))
        {
            cfg->OverrideSharpness = true;
            cfg->RcasEnabled = true;
            cfg->Sharpness = std::clamp(sharpPct / 100.0f, 0.0f, 1.0f);
            MarkDirty();
        }

        PunkWidgets::PushDimIfCleanView();

        // 2. Limitador de FPS rápido (Segmented unificado Off | VRR sincronizado con Latencia)
        {
            static const int s_hz = DetectDisplayRefreshHz();
            const float vrrCap = ComputeOptimalVrrCap(s_hz);
            const float curLim = cfg->FramerateLimit.value_or_default();
            const bool limActive = curLim >= 1.0f;

            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            ImGui::TextUnformatted("Tope FPS");
            ImGui::PopStyleColor();
            char limTip[128];
            std::snprintf(limTip, sizeof(limTip),
                          "Límite de FPS sincronizado con Latencia (monitor %d Hz → VRR óptimo %.0f FPS).", s_hz, vrrCap);
            PunkWidgets::ItemTooltip(limTip);

            if (limActive && std::fabs(curLim - vrrCap) >= 0.6f)
            {
                ImGui::SameLine(0.0f, 6.0f);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.text);
                ImGui::Text("%.0f", curLim);
                ImGui::PopStyleColor();
            }

            char vrrLbl[32];
            std::snprintf(vrrLbl, sizeof(vrrLbl), "VRR %.0f", vrrCap);
            const char* kLimSegLabels[] = { "Off", vrrLbl };
            int limSegIdx = limActive ? 1 : 0;
            SameLineRight(CalcSegmentedWidth(kLimSegLabels, 2), 6.0f);
            if (PunkWidgets::Segmented("##DockLimSeg", &limSegIdx, kLimSegLabels, 2))
            {
                if (limSegIdx == 0)
                {
                    cfg->FramerateLimit = 0.0f;
                    PunkWidgets::ShowToast("Límite de FPS desactivado");
                }
                else
                {
                    cfg->FramerateLimit = vrrCap;
                    PunkWidgets::ShowToast(std::string("Tope VRR aplicado: ") +
                                           std::to_string(static_cast<int>(vrrCap)) + " FPS");
                }
                MarkDirty();
            }
            PunkWidgets::ItemTooltip(limTip);
        }

        // 3. HUD rápido (ON/OFF + densidad sincronizados con pestaña Sistema)
        {
            bool hudOn = cfg->PunkHudEnabled.value_or_default();
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            ImGui::TextUnformatted("HUD");
            ImGui::PopStyleColor();
            PunkWidgets::ItemTooltip("Activa o cambia la densidad del HUD de esquina sin salir de Resumen.");
            ImGui::SameLine(0.0f, 6.0f);
            if (PunkWidgets::Switch("##DockHudSw", &hudOn))
            {
                cfg->PunkHudEnabled = hudOn;
                cfg->ShowFps = hudOn;
                MarkDirty();
            }

            static constexpr const char* kDockHudDens[] = { "Mín", "Comp", "Full" };
            int dens = std::clamp(cfg->PunkHudDensity.value_or_default(), 0, 2);
            SameLineRight(CalcSegmentedWidth(kDockHudDens, 3), 6.0f);
            if (PunkWidgets::Segmented("##DockHudDens", &dens, kDockHudDens, 3, !hudOn))
            {
                cfg->PunkHudDensity = dens;
                MarkDirty();
            }
        }

        PunkWidgets::PopDimIfCleanView();
    }

    // --- Columna 4: Telemetría 100% REAL + Sparkline + Barra VRAM ---
    ImGui::TableSetColumnIndex(3);
    {
        PunkWidgets::PushDimIfCleanView();
        const auto hw = PunkHwSensors::GetSnapshot();
        const int fpsOut = static_cast<int>(std::lround(tel.fps));
        const double rawBase =
            (tel.baseFps > 0.0)
                ? tel.baseFps
                : ((tel.fgActive && tel.fgMultiplier > 1) ? (tel.fps / static_cast<double>(tel.fgMultiplier)) : tel.fps);
        const int fpsBase = static_cast<int>(std::lround(rawBase));
        const double baseFtMs = (fpsBase > 0) ? (1000.0 / static_cast<double>(fpsBase)) : tel.frametimeMs;

        if (ImGui::BeginTable("##DockTel", 3, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("t1", ImGuiTableColumnFlags_WidthStretch, 0.88f);
            ImGui::TableSetupColumn("t2", ImGuiTableColumnFlags_WidthStretch, 0.96f);
            ImGui::TableSetupColumn("t3", ImGuiTableColumnFlags_WidthStretch, 1.32f);
            ImGui::TableNextRow();

            ImGui::TableSetColumnIndex(0);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            ImGui::TextUnformatted(tel.fgActive ? "FPS base est." : "FPS reales");
            ImGui::PopStyleColor();
            if (fonts.metricBig != nullptr)
                ImGui::PushFont(fonts.metricBig);
            ImGui::Text("%d", fpsBase);
            if (fonts.metricBig != nullptr)
                ImGui::PopFont();
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            ImGui::Text("%.1f ms", baseFtMs);
            ImGui::PopStyleColor();

            ImGui::TableSetColumnIndex(1);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            if (tel.fgActive)
                ImGui::Text("FPS salida (%d×)", tel.fgMultiplier);
            else
                ImGui::TextUnformatted("FPS salida");
            ImGui::PopStyleColor();
            if (fonts.metricBig != nullptr)
                ImGui::PushFont(fonts.metricBig);
            ImGui::PushStyleColor(ImGuiCol_Text, tel.fgActive ? pal.text : pal.textSec);
            ImGui::Text("%d", fpsOut);
            ImGui::PopStyleColor();
            if (fonts.metricBig != nullptr)
                ImGui::PopFont();
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            if (tel.fgActive)
                ImGui::Text("%.1f ms salida", tel.frametimeMs);
            else
                ImGui::TextUnformatted("1× (sin FG)");
            ImGui::PopStyleColor();

            ImGui::TableSetColumnIndex(2);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            ImGui::TextUnformatted(PunkFgBench::HasComparison() ? "Coste FG medido" : "Hardware");
            ImGui::PopStyleColor();

            if (PunkFgBench::HasComparison())
            {
                char b1[32], b2[32];
                std::snprintf(b1, sizeof(b1), "%+.0f (%.0f%%)", PunkFgBench::BaseFpsDelta(),
                              PunkFgBench::BaseFpsDeltaPct());
                std::snprintf(b2, sizeof(b2), "%+.1f ms", PunkFgBench::PassCostMs());
                PunkWidgets::KeyValueRow("Base", b1, &pal.statusWarn);
                PunkWidgets::KeyValueRow("Pase", b2, &pal.accentText);
            }
            else
            {
                char tBuf[32];
                if (hw.gpuTempValid && hw.gpuPowerValid)
                    std::snprintf(tBuf, sizeof(tBuf), "%.0f°C · %.0fW", hw.gpuEdgeC, hw.gpuPowerW);
                else if (hw.gpuTempValid)
                    std::snprintf(tBuf, sizeof(tBuf), "%.0f°C", hw.gpuEdgeC);
                else
                    std::snprintf(tBuf, sizeof(tBuf), "—");
                PunkWidgets::KeyValueRow("GPU", tBuf);

                if (hw.vramValid)
                {
                    char vBuf[24];
                    std::snprintf(vBuf, sizeof(vBuf), "%.1f/%.0fG", hw.vramUsedGb, hw.vramBudgetGb);
                    PunkWidgets::KeyValueRow("VRAM", vBuf);
                    const float vFrac = (hw.vramBudgetGb > 0.1f) ? (hw.vramUsedGb / hw.vramBudgetGb) : 0.0f;
                    PunkWidgets::MiniMeter(vFrac, -1.0f, 3.0f, true);
                }
                else if (hw.cpuUsageValid)
                {
                    char cBuf[24];
                    std::snprintf(cBuf, sizeof(cBuf), "%.0f%%", hw.cpuUsagePct);
                    PunkWidgets::KeyValueRow("CPU", cBuf);
                }
            }

            // Live 48-sample frametime sparkline at bottom of Hardware cell
            {
                ImGui::Spacing();
                const float spW = (std::max)(40.0f, ImGui::GetContentRegionAvail().x);
                const float spH = 14.0f;
                const ImVec2 spPos = ImGui::GetCursorScreenPos();
                PunkHud::RenderSparkline(ImGui::GetWindowDrawList(), spPos, spW, spH, tel.fgActive);
                ImGui::Dummy(ImVec2(spW, spH));
                PunkWidgets::ItemTooltip("Historial en vivo de frametime (últimos 48 cuadros).");
            }

            ImGui::EndTable();
        }
        PunkWidgets::PopDimIfCleanView();
    }

    ImGui::EndTable();
}

// ============================================================================
// PESTAÑA 2: ESCALADO
// ============================================================================
void RenderTabEscalado(const PunkHud::TelemetryFrame& tel)
{
    const auto& pal = PunkTheme::Current();
    auto* cfg = Config::Instance();
    auto& state = State::Instance();
    const auto gpu = IdentifyGpu::getPrimaryGpu();
    const bool isRdna4 = gpu.realFsr4Support == FSR4Support::FP8;

    if (!g_diskCache.scanned)
        RefreshDiskAvailabilityCache();

    PunkWidgets::PushDimIfCleanView();

    // --- Motor de escalado ---
    char resRight[64];
    if (tel.renderW > 0 && tel.displayW > 0)
        std::snprintf(resRight, sizeof(resRight), "%u×%u → %u×%u", tel.renderW, tel.renderH, tel.displayW, tel.displayH);
    else
        std::snprintf(resRight, sizeof(resRight), "Sin contexto activo");
    PunkWidgets::SectionHeader("Motor de escalado", resRight);

    const Upscaler curUp = GetConfiguredUpscaler();

    auto renderSrSelectorAndEngineSettings = [&]()
    {
        {
            int curUpIdx = GetConfiguredUpscalerIndex();
            const auto upItems = BuildUpscalerComboItems(true);
            if (PunkWidgets::RichComboRow(tel.rrActive ? "Escalador DX12 (respaldo)" : "Escalador DX12", &curUpIdx,
                                          upItems.data(), static_cast<int>(upItems.size()), 250.0f, false,
                                          tel.rrActive
                                              ? "Escalador de respaldo que se usará cuando apagues Ray Reconstruction. "
                                                "No interrumpe OpenRR mientras RR siga activo."
                                              : "Tecnología de superresolución activa en DirectX 12. Cambia al seleccionar.",
                                          false, true))
            {
                ApplyUpscalerSelection(curUpIdx, tel.rrActive);
            }
        }

        if (!tel.rrActive)
        {
            if (ImGui::Button("Recrear contexto de escalado"))
            {
                state.newBackend = GetConfiguredUpscaler();
                MarkAllBackendsChanged();
                PunkWidgets::ShowToast("Recreando contexto de escalado");
            }
            PunkWidgets::ItemTooltip("Fuerza la reinicialización del backend de superresolución actual sin reiniciar el juego.");
        }

        // Ajustes contextuales: SOLO del escalador actualmente seleccionado
        const bool showOpenSrSettings =
            (curUp == Upscaler::OpenSr) || cfg->OpenSrEnabled.value_or_default() ||
            (!tel.rrActive && state.currentFeature != nullptr && state.currentFeature->GetUpscalerType() == Upscaler::OpenSr);
        if (showOpenSrSettings)
        {
            PunkWidgets::SectionHeader("Ajustes OpenSR 0.1.0");
            static constexpr const char* kOsrPresets[] = { "K — Ligero", "L — Pesado (Transformer)", "M — Equilibrado" };
            static constexpr const char* kOsrKeys[] = { "K", "L", "M" };
            const uint32_t wantedPreset = OpenSr::PresetFromConfig();
            int presetIdx = (wantedPreset == OSR_PRESET_M) ? 2 : (wantedPreset == OSR_PRESET_L ? 1 : 0);
            if (PunkWidgets::ComboRow("Preset OpenSR", &presetIdx, kOsrPresets, 3, 220.0f, false,
                                      "K: red más rápida. L y M: Transformer más pesados (reconstruye OpenSR al instante)."))
            {
                cfg->OpenSrPreset = kOsrKeys[presetIdx];
                if (!tel.rrActive)
                {
                    state.newBackend = Upscaler::OpenSr;
                    MarkAllBackendsChanged();
                }
                MarkDirty();
            }
            if (wantedPreset != OSR_PRESET_K)
            {
                bool hist = cfg->OpenSrHistoryFilter.value_or_default();
                if (PunkWidgets::ToggleRow("Filtro de historial (HistoryFilter)", &hist, false,
                                           "L y M: filtro más preciso para fotogramas previos (~0.4 ms extra)."))
                {
                    cfg->OpenSrHistoryFilter = hist;
                    if (!tel.rrActive)
                    {
                        state.newBackend = Upscaler::OpenSr;
                        MarkAllBackendsChanged();
                    }
                    MarkDirty();
                }
                bool fast = cfg->OpenSrFast.value_or_default();
                if (PunkWidgets::ToggleRow("Modo rápido (Fast)", &fast, false,
                                           "L y M: matemática simplificada dentro de la red (~0.25 ms más rápido)."))
                {
                    cfg->OpenSrFast = fast;
                    if (!tel.rrActive)
                    {
                        state.newBackend = Upscaler::OpenSr;
                        MarkAllBackendsChanged();
                    }
                    MarkDirty();
                }
            }
            OsrInfo osrInfo {};
            if (OpenSr::Info(osrInfo))
            {
                char osrBuf[160];
                std::snprintf(osrBuf, sizeof(osrBuf), "Preset %s · Red %ux%u · GPU %.2f ms (in %.2f / net %.2f / out %.2f)",
                              osrInfo.preset == OSR_PRESET_M ? "M" : (osrInfo.preset == OSR_PRESET_L ? "L" : "K"),
                              osrInfo.network_width, osrInfo.network_height, osrInfo.gpu_ms_average,
                              osrInfo.gpu_ms_parts[1], osrInfo.gpu_ms_parts[2], osrInfo.gpu_ms_parts[3]);
                PunkWidgets::KeyValueRow("OpenSR en vivo", osrBuf, &pal.statusOk);
            }
            const std::string dlssShown = OpenSr::DlssShown();
            if (!dlssShown.empty())
                PunkWidgets::KeyValueRow("Pesos DLSS", dlssShown.c_str(), &pal.textSec);
        }
        else if (curUp == Upscaler::FFX)
        {
            // Proveedor FFX / Mods DLSS en AMD (solo 4 variantes reales presentes en PUNKScaler, sin mocks)
            static constexpr const char* kSrVarBaseLabels[] = {
                "Stock FSR 4.1.2 / FFX",
                "FSR 4.1.1B (Comunidad)",
                "HelixSR 3.4.1 (HLX-FSR4)",
                "WrongGPU 0.6.5 (Model M/K/L)",
            };
            static constexpr const char* kSrVarTips[] = {
                "DLL oficial AMD FidelityFX incluida por defecto. Equilibrio estándar (Hot-Swap en DX12).",
                "Build comunitaria FSR 4.1.1B optimizada para estabilidad en movimiento y detalle fino (Hot-Swap en DX12).",
                "Runtime neuronal HelixSR 3.4.1 (HLX-FSR4) sobre interfaz FFX DX12 (Hot-Swap en DX12).",
                "Wrapper WrongGPU 0.6.5 para ejecutar DLSS Transformer (Model M/K/L) en AMD RX 9000 (Hot-Swap en DX12).",
            };
            static constexpr const char* kSrVarKeys[] = { "default", "community-4.1.1b", "helixsr", "wronggpu" };

            // Escanea variantes personalizadas en OptiScaler\FSR_Versions\ (caché refrescable)
            static std::vector<FfxApiProxy::FsrVersionEntry> s_customFsrVersions;
            static bool s_scannedFsrVersions = false;
            if (!s_scannedFsrVersions)
            {
                s_customFsrVersions = FfxApiProxy::ScanFsrVersions();
                s_scannedFsrVersions = true;
            }

            std::vector<std::string> varKeys(kSrVarKeys, kSrVarKeys + 4);
            std::vector<std::string> varLabels(kSrVarBaseLabels, kSrVarBaseLabels + 4);
            std::vector<std::string> varTips(kSrVarTips, kSrVarTips + 4);
            std::vector<bool> varInstalled(4, false);
            for (int i = 0; i < 4; ++i)
                varInstalled[i] = g_diskCache.srVariants[i];

            for (const auto& cv : s_customFsrVersions)
            {
                varKeys.push_back(cv.key);
                varLabels.push_back("FSR_Versions · " + cv.label);
                varTips.push_back("DLL personalizada en OptiScaler\\FSR_Versions\\ [" + cv.shortHash +
                                  "]. Soporta Hot-Swap en vivo en DX12.");
                varInstalled.push_back(true);
            }

            int srVarIdx = 0;
            const auto curVar = cfg->FfxSrVariant.value_or_default();
            for (size_t i = 0; i < varKeys.size(); ++i)
                if (_stricmp(curVar.c_str(), varKeys[i].c_str()) == 0)
                    srVarIdx = static_cast<int>(i);

            {
                std::vector<PunkWidgets::RichComboItem> srItems(varKeys.size());
                for (size_t i = 0; i < varKeys.size(); ++i)
                {
                    srItems[i] = { varLabels[i].c_str(), varInstalled[i] ? "Listo" : "No instalado",
                                   varTips[i].c_str(), varInstalled[i] };
                }
                const bool canHotSwapDx12 =
                    (state.currentFeature != nullptr && curUp == Upscaler::FFX &&
                     state.currentFeature->Api() == API::DX12);
                if (PunkWidgets::RichComboRow(
                        "Proveedor FFX / Mod DLSS", &srVarIdx, srItems.data(), static_cast<int>(srItems.size()),
                        260.0f, false,
                        canHotSwapDx12
                            ? "Cambia la DLL FFX/FSR 4 en vivo (Hot-Swap DX12 con rollback automático) o desde OptiScaler\\FSR_Versions\\."
                            : "Selecciona la DLL de superresolución FFX/DLSS en disco (también detecta OptiScaler\\FSR_Versions\\).",
                        !canHotSwapDx12, true))
                {
                    cfg->FfxSrVariant = varKeys[srVarIdx];
                    if (canHotSwapDx12)
                    {
                        state.pendingFfxSrHotSwap = true;
                        state.newBackend = Upscaler::FFX;
                        state.changeBackend[state.currentFeature->Handle()->Id] = true;
                        MarkDirty(false);
                        PunkWidgets::ShowToast("Hot-Swap FFX → " + varLabels[srVarIdx] + "...");
                    }
                    else
                    {
                        MarkDirty(true);
                        PunkWidgets::ShowToast("Proveedor → " + varLabels[srVarIdx] + " · Reiniciar", true);
                    }
                }
            }

            // Badge de DLL FFX activa en memoria
            {
                const std::string activeDll = FfxApiProxy::GetActiveFfxSrSummary();
                PunkWidgets::KeyValueRow("DLL FFX activa", activeDll.c_str(), &pal.textSec);
            }

            if (!isRdna4)
            {
                static constexpr const char* kFastLabels[] = { "Apagado", "Exact", "Lossy", "Exact (Experimental)",
                                                               "Lossy (Experimental)" };
                static constexpr const char* kFastKeys[] = { "off", "exact", "lossy", "exact-experimental",
                                                             "lossy-experimental" };
                int fastIdx = 0;
                const auto curFast = cfg->Fsr4FastShaders.value_or_default();
                for (int i = 0; i < 5; ++i)
                    if (_stricmp(curFast.c_str(), kFastKeys[i]) == 0)
                        fastIdx = i;

                const char* fastTip = "Shaders acelerados FP16/INT8 para GPU RDNA 2 y RDNA 3. Requiere reiniciar.";
                if (PunkWidgets::ComboRow("FSR4Fast (RX 6000 / RX 7000)", &fastIdx, kFastLabels, 5, 220.0f, false,
                                          fastTip, true))
                {
                    cfg->Fsr4FastShaders = kFastKeys[fastIdx];
                    MarkDirty(true);
                }
            }

            PunkWidgets::SectionHeader("Ajustes FSR 4 / FFX");

            static constexpr const char* kFsr4Models[] = { "Automático", "FP8 (RDNA 4)", "INT8", "INT8_2 (RDNA 2)",
                                                           "INT8 Lite (iGPU)" };
            int modelIdx = cfg->Fsr4Model.has_value() ? (static_cast<int>(cfg->Fsr4Model.value()) + 1) : 0;
            if (PunkWidgets::ComboRow("Modelo FSR 4", &modelIdx, kFsr4Models, 5, 220.0f, false,
                                      "Selecciona la variante de cuantización del modelo neural FSR 4."))
            {
                if (modelIdx == 0)
                    cfg->Fsr4Model.reset();
                else
                    cfg->Fsr4Model = static_cast<FSR4Model>(modelIdx - 1);
                MarkDirty();
            }

            static constexpr const char* kFsr4Presets[] = { "Por defecto", "0", "1", "2", "3", "4", "5" };
            int presetIdx = cfg->Fsr4Preset.has_value() ? (static_cast<int>(cfg->Fsr4Preset.value()) + 1) : 0;
            if (PunkWidgets::ComboRow("Preset FSR 4", &presetIdx, kFsr4Presets, 7, 160.0f, false,
                                      "Perfil interno de calidad y estabilidad temporal de FidelityFX Super Resolution 4."))
            {
                if (presetIdx == 0)
                    cfg->Fsr4Preset.reset();
                else
                    cfg->Fsr4Preset = static_cast<uint32_t>(presetIdx - 1);
                MarkDirty();
            }

            if (ImGui::CollapsingHeader("Depuración FSR 4"))
            {
                bool dbgView = cfg->FsrDebugView.value_or_default();
                if (PunkWidgets::ToggleRow("Vista de depuración (Debug View)", &dbgView))
                {
                    cfg->FsrDebugView = dbgView;
                    MarkDirty();
                }
                bool wm = cfg->Fsr4EnableWatermark.value_or_default();
                if (PunkWidgets::ToggleRow("Marca de agua FSR 4", &wm))
                {
                    cfg->Fsr4EnableWatermark = wm;
                    MarkDirty();
                }
            }
        }
        else if (curUp == Upscaler::DLSS && gpu.vendorId != VendorId::Nvidia && g_diskCache.neuralHubSupportsNativeD3d12Nr)
        {
            PunkWidgets::SectionHeader("Ajustes DLSS-SR (NeuralHub 0.9.0)");
            static constexpr const char* kSrModelLabels[] = { "Auto (K/M/L según modo)", "K (DLSS 4 Transformer)", "J",
                                                              "M", "L" };
            static constexpr const char* kSrModelKeys[] = { "Auto", "K", "J", "M", "L" };
            const auto curSr = cfg->NeuralHubSrModel.value_or_default();
            int srIdx = 0;
            for (int k = 0; k < 5; ++k)
                if (_stricmp(curSr.c_str(), kSrModelKeys[k]) == 0)
                    srIdx = k;
            if (PunkWidgets::ComboRow(
                    "Preset DLSS-SR (NeuralHub 0.9.0)", &srIdx, kSrModelLabels, 5, 240.0f, false,
                    "Preset usado por NeuralHub 0.9.0 al ejecutar DLSS-SR en AMD (Auto elige K/M/L como NVIDIA). Guarda y reinicia.",
                    true))
            {
                cfg->NeuralHubSrModel = kSrModelKeys[srIdx];
                MarkDirty(true);
                PunkWidgets::ShowToast(std::string("Preset DLSS-SR (0.9.0) → ") + kSrModelKeys[srIdx] + " · Reiniciar",
                                       true);
            }
        }
    };

    if (tel.rrActive)
    {
        if (ImGui::BeginChild("##EscaladoRrBox", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY))
        {
            PunkWidgets::KeyValueRow("Motor activo en sesión", (tel.rrLabel + " (vía Ray Reconstruction)").c_str(),
                                     &pal.statusOk);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            ImGui::TextWrapped("Ray Reconstruction reemplaza al escalador DX12 mientras está encendido en el juego. "
                               "La nitidez y el MIP Bias de abajo sí aplican sobre su salida.");
            ImGui::PopStyleColor();
            if (PunkWidgets::AccentButton("Configurar en Ray Reconstruction →"))
                g_activeTab = TabRayRecon;
        }
        ImGui::EndChild();

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Escalador de respaldo (cuando apagues Ray Recon)"))
        {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            ImGui::TextWrapped("Puedes pre-configurar tu escalador de respaldo aquí sin interrumpir %s.",
                               tel.rrLabel.c_str());
            ImGui::PopStyleColor();
            renderSrSelectorAndEngineSettings();
        }
    }
    else
    {
        renderSrSelectorAndEngineSettings();
    }

    // --- Nitidez y MIP Bias (Clean View) ---
    PunkWidgets::SectionHeader("Nitidez y MIP Bias",
                               tel.rrActive ? ("Aplica sobre " + tel.rrLabel).c_str() : nullptr);

    bool rcasOn = cfg->RcasEnabled.value_or_default();
    if (PunkWidgets::ToggleRow("Activar pase de nitidez", &rcasOn, false,
                               "Ejecuta el shader de nitidez post-escalado seleccionado abajo (RCAS, Depth Aware, BaBa Neural u OptiSharpen)."))
    {
        cfg->RcasEnabled = rcasOn;
        MarkDirty();
    }

    bool ovSharp = cfg->OverrideSharpness.value_or_default();
    if (PunkWidgets::ToggleRow("Sobrescribir nitidez del juego", &ovSharp, false,
                               "Reemplaza el valor de nitidez que envía el juego por el deslizador de intensidad."))
    {
        cfg->OverrideSharpness = ovSharp;
        MarkDirty();
    }

    if (rcasOn)
    {
        static constexpr const char* kSharpShaders[] = { "RCAS (AMD)", "Depth Aware", "Depth Aware (DAS)",
                                                         "BaBa Neural", "OptiSharpen (D10)" };
        int shaderIdx = std::clamp(static_cast<int>(cfg->SharpnessShader.value_or_default()), 0, 4);
        if (PunkWidgets::ComboRow("Algoritmo de nitidez", &shaderIdx, kSharpShaders, 5, 230.0f, false,
                                  "Selecciona el pase de nitidez: RCAS clásico, Depth Aware, BaBa Neural u OptiSharpen Crisp-D10."))
        {
            cfg->SharpnessShader = static_cast<SharpenShader>(shaderIdx);
            MarkDirty();
        }

        if (cfg->SharpnessShader.value_or_default() == SharpenShader::OptiSharpen)
        {
            static constexpr const char* kOptiModels[] = { "Natural (FP32)", "Crisp (FP32)", "Natural (FP16)",
                                                           "Crisp (FP16 · Rec.)" };
            int optiModelIdx = std::clamp(cfg->OptiSharpenModel.value_or_default(), 0, 3);
            if (PunkWidgets::ComboRow("Modelo OptiSharpen", &optiModelIdx, kOptiModels, 4, 210.0f, false,
                                      "Crisp-D10 FP16 empaquetado ofrece máxima nitidez con mínimo coste en RDNA 4."))
            {
                cfg->OptiSharpenModel = optiModelIdx;
                MarkDirty();
            }
            static constexpr const char* kOptiDbg[] = { "Normal", "Mapa de nitidez", "Magnitud de cambio" };
            int optiDbgIdx = std::clamp(cfg->OptiSharpenDebugView.value_or_default(), 0, 2);
            if (PunkWidgets::ComboRow("Vista debug OptiSharpen", &optiDbgIdx, kOptiDbg, 3, 210.0f))
            {
                cfg->OptiSharpenDebugView = optiDbgIdx;
                MarkDirty();
            }
        }
        else if (cfg->SharpnessShader.value_or_default() == SharpenShader::BabaNeural)
        {
            static constexpr const char* kBabaModels[] = { "Modelo A (Estándar)", "Modelo B (Bordes)" };
            int babaModelIdx = std::clamp(cfg->BabaNeuralModel.value_or_default(), 0, 1);
            if (PunkWidgets::ComboRow("Modelo BaBa Neural", &babaModelIdx, kBabaModels, 2, 210.0f))
            {
                cfg->BabaNeuralModel = babaModelIdx;
                MarkDirty();
            }
            float edgeResp = cfg->BabaNeuralEdgeResponse.value_or_default();
            if (PunkWidgets::SliderFloatRow("Respuesta de bordes", &edgeResp, -1.0f, 1.0f, 0.0f, "%+.2f", true, false,
                                            "-1.0 suaviza bordes, +1.0 los realza"))
            {
                cfg->BabaNeuralEdgeResponse = edgeResp;
                MarkDirty();
            }
        }
    }

    PunkWidgets::PopDimIfCleanView();

    float sharpVal = cfg->Sharpness.value_or_default();
    if (PunkWidgets::SliderFloatRow("Intensidad de nitidez", &sharpVal, 0.0f, 1.0f, 0.40f, "%.2f", true))
    {
        cfg->Sharpness = sharpVal;
        MarkDirty();
    }

    float mipVal = cfg->MipmapBiasOverride.value_or(-0.5f);
    if (PunkWidgets::SliderFloatRow("Ajuste de MIP Bias", &mipVal, -3.0f, 1.0f, -0.50f, "%+.2f", true, false,
                                    "Doble clic o clic derecho para restablecer a -0.50"))
    {
        cfg->MipmapBiasOverride = mipVal;
        MarkDirty();
    }

    PunkWidgets::PushDimIfCleanView();

    // --- Resolución y Output Scaling ---
    PunkWidgets::SectionHeader("Resolución y Output Scaling");

    bool ratioOv = cfg->UpscaleRatioOverrideEnabled.value_or_default();
    if (PunkWidgets::ToggleRow("Sobrescribir ratio de escalado (global)", &ratioOv))
    {
        cfg->UpscaleRatioOverrideEnabled = ratioOv;
        MarkDirty();
    }
    if (ratioOv)
    {
        float ratioVal = cfg->UpscaleRatioOverrideValue.value_or_default();
        PunkWidgets::PopDimIfCleanView();
        if (PunkWidgets::SliderFloatRow("Factor de división", &ratioVal, 1.0f, 3.0f, 1.50f, "%.2f×", true))
        {
            cfg->UpscaleRatioOverrideValue = ratioVal;
            MarkDirty();
        }
        PunkWidgets::PushDimIfCleanView();
    }

    bool osOn = cfg->OutputScalingEnabled.value_or_default();
    if (PunkWidgets::ToggleRow("Output Scaling (supersampling / downscaling)", &osOn, false, nullptr, false))
    {
        cfg->OutputScalingEnabled = osOn;
        MarkDirty();
    }
    if (osOn)
    {
        if (!g_pendingOsInit)
        {
            g_pendingOsRatio = cfg->OutputScalingMultiplier.value_or_default();
            g_pendingOsInit = true;
        }
        static constexpr const char* kDownscalers[] = { "FSR1", "Bicubic", "CatmullRom", "Lanczos2",
                                                        "Lanczos3", "Kaiser2", "Kaiser3", "Magic" };
        int dsIdx = static_cast<int>(cfg->OutputScalingDownscaler.value_or_default());
        if (PunkWidgets::ComboRow("Downscaler", &dsIdx, kDownscalers, 8, 180.0f, false,
                                  "Filtro de reescalado descendente aplicado cuando Output Scaling supera 1.0×."))
        {
            cfg->OutputScalingDownscaler = static_cast<Scaler>(dsIdx);
            MarkDirty();
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Ratio OS");
        PunkWidgets::ItemTooltip("Factor de escala de salida (supersampling > 1.0× o downscaling < 1.0×).");
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::SetNextItemWidth(160.0f);
        ImGui::SliderFloat("##RatioOS", &g_pendingOsRatio, 0.5f, 2.0f, "%.2f×");
        ImGui::SameLine(0.0f, 8.0f);
        if (PunkWidgets::AccentButton("Aplicar OS"))
        {
            cfg->OutputScalingMultiplier = g_pendingOsRatio;
            state.newBackend = GetConfiguredUpscaler();
            MarkAllBackendsChanged();
            MarkDirty();
            PunkWidgets::ShowToast("Output Scaling aplicado");
        }
    }

    // --- Sección colapsable: Inputs y Cámara ---
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Inputs del escalador y Cámara"))
    {
        bool useFsrIn = cfg->FsrUseFsrInputValues.value_or_default();
        if (PunkWidgets::ToggleRow("Usar valores de entrada FSR del juego", &useFsrIn))
        {
            cfg->FsrUseFsrInputValues = useFsrIn;
            MarkDirty();
        }
        bool fsr2In = cfg->UseFsr2Inputs.value_or_default();
        if (PunkWidgets::ToggleRow("Inputs FSR 2", &fsr2In))
        {
            cfg->UseFsr2Inputs = fsr2In;
            MarkDirty();
        }
        bool fsr3In = cfg->UseFsr3Inputs.value_or_default();
        if (PunkWidgets::ToggleRow("Inputs FSR 3", &fsr3In))
        {
            cfg->UseFsr3Inputs = fsr3In;
            MarkDirty();
        }
        bool ffxIn = cfg->UseFfxInputs.value_or_default();
        if (PunkWidgets::ToggleRow("Inputs FFX API", &ffxIn))
        {
            cfg->UseFfxInputs = ffxIn;
            MarkDirty();
        }
        bool dlssIn = cfg->EnableDlssInputs.value_or_default();
        if (PunkWidgets::ToggleRow("Inputs DLSS (NGX)", &dlssIn, false, nullptr, true))
        {
            cfg->EnableDlssInputs = dlssIn;
            MarkDirty(true);
        }
        bool xessIn = cfg->EnableXeSSInputs.value_or_default();
        if (PunkWidgets::ToggleRow("Inputs XeSS", &xessIn, false, nullptr, true))
        {
            cfg->EnableXeSSInputs = xessIn;
            MarkDirty(true);
        }
    }

    PunkWidgets::PopDimIfCleanView();
}

// ============================================================================
// PESTAÑA 3: FRAME GEN (TODOS LOS MOTORES + MEDIDOR REAL POR SEGUNDOS)
// ============================================================================
void RenderTabFrameGen(const PunkHud::TelemetryFrame& tel, double nowMs)
{
    const auto& pal = PunkTheme::Current();
    auto* cfg = Config::Instance();
    auto& state = State::Instance();

    if (!g_customPluginsScanned)
        RefreshCustomFgPlugins();
    if (!g_diskCache.scanned)
        RefreshDiskAvailabilityCache();

    PunkWidgets::PushDimIfCleanView();

    // --- Motor de Frame Generation ---
    const FgUiStatus fgSt = ResolveFgUiStatus(tel);
    const ImVec4 fgChipCol = fgSt.isLive ? pal.statusOk : (fgSt.isWarn ? pal.statusWarn : pal.statusOff);
    PunkWidgets::SectionHeaderWithChip(
        "Motor de Frame Generation", fgSt.chipText.c_str(), fgChipCol, fgSt.isLive || fgSt.isWarn, fgSt.tooltip);

    bool fgEnabled = IsFgSwitchOn();
    if (PunkWidgets::ToggleRow("Activar Frame Generation", &fgEnabled, false,
                               "Activa o pausa el generador de fotogramas en vivo"))
    {
        ApplyFgSwitch(fgEnabled);
        MarkDirty();
    }
    ImGui::Spacing();

    if (cfg->ForceXeLL.value_or_default() || cfg->FGInput.value_or_default() == FGInput::ForceXeLL)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.statusWarn);
        ImGui::TextWrapped(
            "Forzar Intel XeLL está activo en Latencia: bloquea todo Frame Generation (NVNGX / DLSS-G) y desactiva SpoofHAGS.");
        ImGui::PopStyleColor();
        if (PunkWidgets::AccentButton("Desactivar ForceXeLL (restaurar FG)"))
        {
            cfg->ForceXeLL = false;
            if (cfg->FGInput.value_or_default() == FGInput::ForceXeLL)
                cfg->FGInput = FGInput::NvngxFG;
            if (cfg->FGInput.value_or_default() == FGInput::NvngxFG)
                cfg->FGOutput = FGOutput::NoFG;
            MarkDirty(true);
            PunkWidgets::ShowToast("ForceXeLL desactivado · Guarda y reinicia el juego", true);
        }
        ImGui::Spacing();
    }

    // --- Perfiles principales (3 motores de referencia + OpenFG sin DLSS-G) ---
    ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
    ImGui::TextUnformatted("Perfiles principales (1 clic · requieren guardar y reiniciar)");
    ImGui::PopStyleColor();

    const auto primaryGpuFg = IdentifyGpu::getPrimaryGpu();
    auto isCustomInstalledFg = [&](const char* name) -> bool
    {
        for (const auto& p : g_customFgPlugins)
            if (_stricmp(p.name.c_str(), name) == 0)
                return true;
        return false;
    };
    auto applyFgPreset = [&](FGInput in, FGOutput out, FGNvngxReplacement nvx, const char* customName, const char* toast)
    {
        if (in == FGInput::NvngxFG)
        {
            if (nvx == FGNvngxReplacement::Custom && !isCustomInstalledFg(customName))
            {
                PunkWidgets::ShowToast(std::string("No instalado en OptiScaler\\custom\\") + customName + "\\", true);
                return;
            }
            if (nvx == FGNvngxReplacement::OpenFG && !g_diskCache.openFgDll)
            {
                PunkWidgets::ShowToast("Falta OpenFgRuntime.dll junto a dxgi.dll", true);
                return;
            }
            if (nvx == FGNvngxReplacement::None && primaryGpuFg.vendorId != VendorId::Nvidia &&
                (!g_diskCache.neuralHubFgOnDisk || !g_diskCache.neuralHubGpuOk))
            {
                PunkWidgets::ShowToast("NeuralHub DLSS-FG no disponible en esta GPU/instalación", true);
                return;
            }
            if (nvx == FGNvngxReplacement::Arturs && !state.artursFgFileAvailable)
            {
                PunkWidgets::ShowToast("Falta dlss-enabler-headless.dll en OptiScaler\\", true);
                return;
            }
        }
        else if (out == FGOutput::OpenFG && !g_diskCache.openFgDll)
        {
            PunkWidgets::ShowToast("Falta OpenFgRuntime.dll junto a dxgi.dll", true);
            return;
        }

        cfg->ForceXeLL = false;
        cfg->FGInput = in;
        cfg->FGOutput = (in == FGInput::NvngxFG) ? FGOutput::NoFG : out;
        cfg->FGNvngxReplacement = nvx;
        cfg->FGNvngxCustomName = customName;
        if (in == FGInput::NvngxFG && nvx == FGNvngxReplacement::None && primaryGpuFg.vendorId != VendorId::Nvidia &&
            g_diskCache.neuralHubFgOnDisk)
        {
            cfg->HostComputeBackend = "D3D12";
        }
        if (out == FGOutput::XeFG)
        {
            cfg->FGXeFGUnlockEnabled = true;
            cfg->FGXeFGExtraPacing = true;
        }
        MarkDirty(true);
        PunkWidgets::ShowToast(toast, true);
    };

    struct FgQuickShortcut
    {
        const char* label;
        const char* tip;
        FGInput in;
        FGOutput out;
        FGNvngxReplacement nvx;
        const char* custom;
        const char* toast;
    };
    static constexpr FgQuickShortcut kPrimaryFgShortcuts[] = {
        { "DLSSG-XeFG", "Referencia principal: traduce DLSS-G vía NVNGX hacia Intel XeFG (FakeMichau Build 16 · libxess_fg 1.3.4.95 · WMMA/XMX, 2×–6×).",
          FGInput::NvngxFG, FGOutput::NoFG, FGNvngxReplacement::Custom, "DLSSG-XeFG",
          "NVNGX → DLSSG-XeFG (FakeMichau B16 · XeFG 1.3.4.95 · hasta 6×) · Guarda y reinicia" },
        { "SL → OpenFG", "Sustituye DLSS-G vía NVNGX por OpenFG 0.1.1 hasta 6× (Preset C Lite / A Full).",
          FGInput::NvngxFG, FGOutput::NoFG, FGNvngxReplacement::OpenFG, "",
          "NVNGX → OpenFG 0.1.1 (hasta 6×) · Guarda y reinicia" },
        { "SL → NeuralHub", "Ejecuta DLSS-G Real mediante NeuralHub 0.9.0 D3D12 (Preset C Lite, hasta 6× + DMFG).",
          FGInput::NvngxFG, FGOutput::NoFG, FGNvngxReplacement::None, "",
          "NVNGX → NeuralHub 0.9.0 DLSS-FG (D3D12 · hasta 6×) · Guarda y reinicia" },
        { "OptiFG → OpenFG", "Genera frames con OpenFG 0.1.1 desde el escalador (para juegos sin DLSS-G del juego).",
          FGInput::Upscaler, FGOutput::OpenFG, FGNvngxReplacement::None, "",
          "OptiFG → OpenFG 0.1.1 (hasta 6×) · Guarda y reinicia" },
    };
    static constexpr FgQuickShortcut kLegacyFgShortcuts[] = {
        { "DLSS Enabler", "Usa DLSS-G vía NVNGX reemplazado por DLSS Enabler 4.10.0.33 (FSR 3 MFG hasta 6× + Ghostbuster).",
          FGInput::NvngxFG, FGOutput::NoFG, FGNvngxReplacement::Arturs, "",
          "NVNGX → DLSS Enabler 4.10.0.33 (FSR 3 MFG hasta 6×) · Guarda y reinicia" },
        { "FSR 3/4 FFX", "Usa DLSS-G vía NVNGX reemplazado por AMD FFX FSR 3/4 FG 4.0.2 (2×, swapchain Streamline).",
          FGInput::NvngxFG, FGOutput::NoFG, FGNvngxReplacement::FFX, "",
          "NVNGX → FSR 3/4 FG 4.0.2 (FFX · 2×) · Guarda y reinicia" },
        { "XeMFG XMX", "Usa DLSS-G vía NVNGX reemplazado por XeMFG XMX (realdody Build 10 · libxess_fg 1.3.4.95, hasta 6×).",
          FGInput::NvngxFG, FGOutput::NoFG, FGNvngxReplacement::Custom, "XeMFG XMX",
          "NVNGX → XeMFG XMX (realdody B10 · XeFG 1.3.4.95 · hasta 6×) · Guarda y reinicia" },
        { "Apex FG", "Usa DLSS-G vía NVNGX reemplazado por Apex Neural Rendering FG (hasta 6× y DMFG).",
          FGInput::NvngxFG, FGOutput::NoFG, FGNvngxReplacement::Custom, "Apex Neural Rendering FG",
          "NVNGX → Apex NR FG (hasta 6× / DMFG) · Guarda y reinicia" },
        { "HelixSR-FG", "Usa DLSS-G vía NVNGX reemplazado por HelixSR-FG 3.2.0 (hasta 6×, DMFG y LatencyPacing).",
          FGInput::NvngxFG, FGOutput::NoFG, FGNvngxReplacement::Custom, "HelixSR-FG",
          "NVNGX → HelixSR-FG 3.2.0 (hasta 6× / DMFG) · Guarda y reinicia" },
        { "SL → FSR", "Intercepta inputs DLSS-G de Streamline y genera frames con OptiScaler FSR 3/4 FG 4.0.2 (2×).",
          FGInput::DLSSG, FGOutput::FSRFG, FGNvngxReplacement::None, "",
          "Streamline → OptiScaler FSR 3/4 FG 4.0.2 (2×) · Guarda y reinicia" },
        { "SL → XeFG", "Intercepta inputs DLSS-G de Streamline y genera frames con OptiScaler Intel XeFG 1.3.1.78 (hasta 8×).",
          FGInput::DLSSG, FGOutput::XeFG, FGNvngxReplacement::None, "",
          "Streamline → OptiScaler Intel XeFG 1.3.1.78 (hasta 8×) · Guarda y reinicia" },
        { "OptiFG → FSR", "Genera FG desde los inputs del escalador (ideal para juegos sin DLSS-G nativo).",
          FGInput::Upscaler, FGOutput::FSRFG, FGNvngxReplacement::None, "",
          "OptiFG (Escalador) → FSR 3/4 FG 4.0.2 (2×) · Guarda y reinicia" },
    };

    auto drawShortcutGrid = [&](const FgQuickShortcut* list, int count, int idBase)
    {
        const auto& fonts = PunkTheme::GetFonts();
        const float gap = 5.0f;
        const float avail = ImGui::GetContentRegionAvail().x;
        const float btnW = (std::max)(90.0f, (avail - gap * 3.0f) / 4.0f);
        const float btnH = ImGui::GetFrameHeight();
        const float s = std::clamp(ImGui::GetFontSize() / 14.0f, 0.75f, 2.0f);

        const bool xellBlocked =
            cfg->ForceXeLL.value_or_default() || cfg->FGInput.value_or_default() == FGInput::ForceXeLL;
        const FGInput cfgInCur = cfg->FGInput.value_or_default();
        const FGOutput cfgOutCur = (cfgInCur == FGInput::NvngxFG) ? FGOutput::NoFG : cfg->FGOutput.value_or_default();
        const FGNvngxReplacement cfgNvxCur = cfg->FGNvngxReplacement.value_or_default();
        const std::string cfgCustomCur = cfg->FGNvngxCustomName.value_or_default();

        auto matchesShortcut = [](FGInput in, FGOutput out, FGNvngxReplacement nvx, const char* customName,
                                  bool openFgActive, const FgQuickShortcut& sc) -> bool
        {
            const FGOutput scOut = (sc.in == FGInput::NvngxFG) ? FGOutput::NoFG : sc.out;
            if (scOut == FGOutput::OpenFG)
            {
                if (in != sc.in)
                    return false;
                return (out == FGOutput::OpenFG) || (openFgActive && out == FGOutput::FSRFG);
            }
            if (openFgActive && scOut == FGOutput::FSRFG)
                return false;
            if (in != sc.in || out != scOut)
                return false;
            if (sc.in == FGInput::NvngxFG || scOut == FGOutput::DLSSG)
            {
                if (nvx != sc.nvx)
                    return false;
                if (sc.nvx == FGNvngxReplacement::Custom)
                    return _stricmp(customName != nullptr ? customName : "", sc.custom) == 0;
            }
            return true;
        };

        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (int i = 0; i < count; ++i)
        {
            if (i % 4 != 0)
                ImGui::SameLine(0.0f, gap);

            const auto& sc = list[i];
            const bool isSelected = !xellBlocked && matchesShortcut(cfgInCur, cfgOutCur, cfgNvxCur, cfgCustomCur.c_str(), false, sc);
            const bool isRunning = matchesShortcut(state.activeFgInput, state.activeFgOutput, state.activeFgNvngx,
                                                   state.activeFgNvngxCustomName.c_str(), state.openFgActive, sc);

            ImGui::PushID(idBase + i);
            const ImVec2 bMin = ImGui::GetCursorScreenPos();
            const ImVec2 bMax(bMin.x + btnW, bMin.y + btnH);
            const bool clicked = ImGui::InvisibleButton("##fgSc", ImVec2(btnW, btnH));
            const bool hovered = ImGui::IsItemHovered();

            ImVec4 bgCol = hovered ? pal.surfaceHover : pal.surfaceAlpha;
            ImVec4 brdCol = hovered ? pal.borderStrong : pal.border;
            ImVec4 txtCol = hovered ? pal.text : pal.textSec;
            ImVec4 dotCol {};
            bool showDot = false;
            const char* stateNote = nullptr;

            if (isSelected && isRunning)
            {
                bgCol = hovered ? pal.surfaceHover : pal.accentSoft;
                brdCol = pal.accentBorder;
                txtCol = pal.text;
                dotCol = pal.statusOk;
                showDot = true;
                stateNote = "Estado: Activo en sesión.";
            }
            else if (isSelected)
            {
                bgCol = hovered ? pal.surfaceHover : pal.accentSoft;
                brdCol = ImVec4(pal.statusWarn.x, pal.statusWarn.y, pal.statusWarn.z, 0.70f);
                txtCol = pal.text;
                dotCol = pal.statusWarn;
                showDot = true;
                stateNote = "Estado: Seleccionado · Guarda y reinicia el juego para aplicar.";
            }
            else if (isRunning)
            {
                bgCol = hovered ? pal.surfaceHover : pal.surfaceElev;
                brdCol = ImVec4(pal.statusOk.x, pal.statusOk.y, pal.statusOk.z, 0.45f);
                txtCol = hovered ? pal.text : pal.textSec;
                dotCol = pal.statusOk;
                showDot = true;
                stateNote = "Estado: Activo en esta sesión (otro perfil pendiente de reinicio).";
            }

            dl->AddRectFilled(bMin, bMax, ImGui::GetColorU32(bgCol), 2.0f);
            dl->AddRect(bMin, bMax, ImGui::GetColorU32(brdCol), 2.0f);
            dl->AddLine(ImVec2(bMin.x + 2.0f, bMin.y + 1.0f), ImVec2(bMax.x - 2.0f, bMin.y + 1.0f),
                        ImGui::GetColorU32(pal.hairlineCtrl), 1.0f);

            ImFont* lblFont = (isSelected && fonts.medium != nullptr) ? fonts.medium : ImGui::GetFont();
            if (isSelected && fonts.medium != nullptr)
                ImGui::PushFont(fonts.medium);
            const ImVec2 lblSz = ImGui::CalcTextSize(sc.label);
            if (isSelected && fonts.medium != nullptr)
                ImGui::PopFont();

            const float dotSz = 5.5f * s;
            const float dotGap = 5.5f * s;
            const float contentW = lblSz.x + (showDot ? (dotSz + dotGap) : 0.0f);
            float curX = bMin.x + (std::max)(6.0f * s, (btnW - contentW) * 0.5f);

            if (showDot)
            {
                const float dotY = bMin.y + (btnH - dotSz) * 0.5f;
                dl->AddRectFilled(ImVec2(curX, dotY), ImVec2(curX + dotSz, dotY + dotSz), ImGui::GetColorU32(dotCol),
                                  1.0f);
                curX += dotSz + dotGap;
            }

            const float lblY = bMin.y + (btnH - lblSz.y) * 0.5f;
            dl->PushClipRect(ImVec2(curX, bMin.y), ImVec2(bMax.x - 4.0f, bMax.y), true);
            dl->AddText(lblFont, ImGui::GetFontSize(), ImVec2(curX, lblY), ImGui::GetColorU32(txtCol), sc.label);
            dl->PopClipRect();

            if (clicked)
                applyFgPreset(sc.in, sc.out, sc.nvx, sc.custom, sc.toast);

            if (stateNote != nullptr)
            {
                const std::string fullTip = std::string(sc.tip) + "\n\n" + stateNote;
                PunkWidgets::ItemTooltip(fullTip.c_str());
            }
            else
            {
                PunkWidgets::ItemTooltip(sc.tip);
            }
            ImGui::PopID();
        }
    };

    drawShortcutGrid(kPrimaryFgShortcuts, static_cast<int>(std::size(kPrimaryFgShortcuts)), 100);

    ImGui::Spacing();
    {
        PunkWidgets::Switch("##ShowLegacyFg", &g_showLegacyFg);
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
        ImGui::TextUnformatted("Mostrar motores legacy / avanzados");
        ImGui::PopStyleColor();
        PunkWidgets::ItemTooltip(
            "Muestra DLSS Enabler, Apex, HelixSR-FG, XeMFG XMX, FSR-FG y Nukem9 para probar DLLs actualizadas sin tocar el código.");

        const char* rescanLbl = "Reescanear plugins";
        const float rescanW = ImGui::CalcTextSize(rescanLbl).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        SameLineRight(rescanW);
        if (ImGui::Button(rescanLbl))
        {
            RefreshCustomFgPlugins();
            RefreshDiskAvailabilityCache();
            PunkWidgets::ShowToast("Plugins y DLLs reescaneados");
        }
        PunkWidgets::ItemTooltip("Vuelve a detectar DLLs de Frame Gen, Escalado y Neural en disco.");
    }

    if (g_showLegacyFg)
    {
        ImGui::Spacing();
        drawShortcutGrid(kLegacyFgShortcuts, static_cast<int>(std::size(kLegacyFgShortcuts)), 200);
    }

    ImGui::Spacing();

    // --- 1. Entrada FG (FGInput: RichComboRow con tooltips individuales por opción) ---
    struct FgInputItem
    {
        FGInput val;
        const char* label;
        const char* badge;
        const char* tip;
        bool disabled;
        const char* reason;
    };
    const bool isDx12 = (state.api == API::DX12 || state.swapchainApi == API::DX12);
    const bool isDx11 = (state.api == API::DX11 || state.swapchainApi == API::DX11);
    const bool isOpenGL = (state.api == API::OpenGL || state.swapchainApi == API::OpenGL);

    const std::array<FgInputItem, 7> kInputItems = {{
        { FGInput::NoFG, "Ninguno (Apagado)", nullptr,
          "Desactiva la interceptación y generación de fotogramas de OptiScaler.", false, "" },
        { FGInput::Upscaler, "OptiFG (desde Escalador)", "Escalador",
          "Extrae motion vectors y profundidad desde el escalador activo (funciona en juegos sin DLSS-G).",
          isOpenGL, "No soportado en OpenGL" },
        { FGInput::DLSSG, "DLSSG (Streamline del juego)", "Streamline",
          "Captura los recursos de NVIDIA Streamline DLSS-G del juego y los redirige a Salida FG.",
          isDx11, "Streamline FG requiere DX12 o Vulkan" },
        { FGInput::NvngxFG, "DLSSG vía NVNGX (Reemplazos directos)", "MFG",
          "Sustituye nvngx_dlssg.dll directamente por XeMFG XMX, DLSS Enabler, Apex FG o Nukem.",
          isDx11 || isOpenGL, "Requiere DX12 o Vulkan" },
        { FGInput::FSRFG, "FSR 3.1 FG (inputs del juego)", "DX12",
          "Intercepta el swapchain nativo de AMD FSR 3.1 Frame Generation del juego.",
          !isDx12, "Requiere DirectX 12" },
        { FGInput::FSRFG30, "FSR 3.0 FG (inputs del juego)", "DX12",
          "Intercepta juegos con integración nativa de AMD FSR 3.0 Frame Generation.",
          !isDx12, "Requiere DirectX 12" },
        { FGInput::XeFG, "Intel XeFG (inputs del juego)", "DX12",
          "Intercepta la ruta nativa Intel XeFG del juego permitiendo controlar multiplicador.",
          !isDx12, "Requiere DirectX 12" },
    }};

    const auto cfgIn = cfg->FGInput.value_or_default();
    int curInIdx = 0;
    std::array<PunkWidgets::RichComboItem, 7> inRich {};
    for (int i = 0; i < static_cast<int>(kInputItems.size()); ++i)
    {
        const auto& item = kInputItems[i];
        if (item.val == cfgIn)
            curInIdx = i;
        inRich[i] = { item.label, item.disabled ? "No disp." : item.badge, item.disabled ? item.reason : item.tip,
                      !item.disabled };
    }

    // --- 1 & 2. Pipeline horizontal: Entrada FG → Salida FG ---
    const bool usesNvngxInput = (cfg->FGInput.value_or_default() == FGInput::NvngxFG);

    const std::string fsrFgOutLabel = "FSR 3 / 4 FG " + g_diskCache.fsrFgVer + " (2×)";
    const std::string fsrFgOutTip =
        "Generador de cuadros AMD FidelityFX " + g_diskCache.fsrFgVer + " (2×) con buena calidad de bordes y bajo coste.";
    const std::string xefgOutLabel = "Intel XeFG " + g_diskCache.xefgRootVer + " (hasta 8×)";
    const std::string xefgOutTip = "Generador Intel XeSS Frame Generation (libxess_fg " + g_diskCache.xefgRootVer +
                                   " + XeFGUnlock/XeFGPacing) desbloqueado hasta 8× en DX12.";
    const std::string openFgOutLabel = "OpenFG " + g_diskCache.openFgVer + " (hasta 6×)";

    struct FgOutputItem
    {
        FGOutput val;
        const char* label;
        const char* badge;
        const char* tip;
        bool disabled;
        const char* reason;
    };
    const std::array<FgOutputItem, 7> kOutputItems = {{
        { FGOutput::NoFG, "Ninguno (Apagado)", nullptr,
          "No genera fotogramas intermedios (salvo passthrough nativo XeFG).", false, "" },
        { FGOutput::FSRFG, fsrFgOutLabel.c_str(), "2×", fsrFgOutTip.c_str(), isOpenGL, "No soportado en OpenGL" },
        { FGOutput::XeFG, xefgOutLabel.c_str(), "Hasta 8×", xefgOutTip.c_str(), isOpenGL, "No soportado en OpenGL" },
        { FGOutput::DLSSG, "DLSSG (Reemplazos NVNGX)", "MFG",
          "Enruta la salida hacia el proveedor Multi-Frame Gen seleccionado abajo.", isOpenGL || isDx11,
          "Requiere DX12 o Vulkan" },
        { FGOutput::FlipMeter, "AMD Flip Meter (RDNA 4 · hasta 6×)", "RDNA 4",
          "Swapchain AMD Flip Meter asistido por driver (DX12): presenta cualquier reemplazo NVNGX con pacing de hardware, >2× (vía .reg) y Constant FPS.",
          !isDx12, "Requiere DX12 + GPU AMD RDNA 4" },
        { FGOutput::Reprojection, "Reprojection FG (WIP · 2×)", "2×",
          "Interpolación por reproyección rápida de baja latencia (2×).", !isDx12,
          "Requiere DX12 + DLSSG Streamline" },
        { FGOutput::OpenFG, openFgOutLabel.c_str(), "Hasta 6×",
          "Reimplementación abierta de DLSS Frame Generation sobre AMD RDNA 4 (hasta 6× con pacer propio, EvenSpacing y EarlyStart).",
          isOpenGL || isDx11, "Requiere DX12 o Vulkan" },
    }};

    const auto cfgOut = cfg->FGOutput.value_or_default();
    int curOutIdx = 0;
    std::array<PunkWidgets::RichComboItem, 7> outRich {};
    for (int i = 0; i < static_cast<int>(kOutputItems.size()); ++i)
    {
        const auto& item = kOutputItems[i];
        if (item.val == cfgOut)
            curOutIdx = i;
        outRich[i] = { item.label, item.disabled ? "No disp." : item.badge,
                       item.disabled ? item.reason : item.tip, !item.disabled };
    }

    if (ImGui::BeginTable("##FgPipelineRow", 2, ImGuiTableFlags_SizingStretchSame))
    {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
        ImGui::TextUnformatted("Entrada FG (origen)");
        ImGui::PopStyleColor();
        if (PunkWidgets::RichComboInline("##FgInputCombo", &curInIdx, inRich.data(), 7, -1.0f, false,
                                         "Fuente de datos (vectores de movimiento, profundidad y HUD) que intercepta OptiScaler.",
                                         false))
        {
            const auto& picked = kInputItems[curInIdx];
            if (picked.val != FGInput::NoFG && cfg->ForceXeLL.value_or_default())
                cfg->ForceXeLL = false;
            cfg->FGInput = picked.val;
            if (picked.val == FGInput::NvngxFG)
                cfg->FGOutput = FGOutput::NoFG;
            MarkDirty(true);
            PunkWidgets::ShowToast(std::string("Entrada FG → ") + picked.label + " · Reiniciar", true);
        }

        ImGui::TableSetColumnIndex(1);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
        ImGui::TextUnformatted("Salida FG (motor)");
        ImGui::PopStyleColor();
        if (usesNvngxInput)
        {
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textMut);
            ImGui::TextUnformatted("Directo al reemplazo NVNGX");
            ImGui::PopStyleColor();
        }
        else if (PunkWidgets::RichComboInline("##FgOutputCombo", &curOutIdx, outRich.data(), 7, -1.0f, false,
                                              "Motor que genera los fotogramas interpolados a partir de la Entrada FG elegida.",
                                              false))
        {
            const auto& picked = kOutputItems[curOutIdx];
            cfg->FGOutput = picked.val;
            if (picked.val == FGOutput::XeFG)
            {
                cfg->FGXeFGUnlockEnabled = true;
                cfg->FGXeFGExtraPacing = true;
            }
            MarkDirty(true);
            PunkWidgets::ShowToast(std::string("Salida FG → ") + picked.label + " · Reiniciar", true);
        }

        ImGui::EndTable();
    }

    if (!usesNvngxInput && cfgIn == FGInput::XeFG && cfg->FGOutput.value_or_default() == FGOutput::XeFG)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.statusOk);
        ImGui::TextUnformatted("Passthrough Intel XeFG: usa el XeFG nativo del juego con control de multiplicador.");
        ImGui::PopStyleColor();
    }

    if (!usesNvngxInput && (cfgOut == FGOutput::FlipMeter || state.activeFgOutput == FGOutput::FlipMeter))
    {
        int fmCount = std::clamp(cfg->FGFlipMeterInterpolationCount.value_or_default(), 1, 5);
        static constexpr const char* kFmMultLabels[] = { "2×", "3×", "4×", "5×", "6×" };
        int fmIdx = fmCount - 1;
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
        ImGui::TextUnformatted("Multiplicador Flip Meter");
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 12.0f);
        if (PunkWidgets::Segmented("##FmMult", &fmIdx, kFmMultLabels, 5, false))
        {
            cfg->FGFlipMeterInterpolationCount = fmIdx + 1;
            MarkDirty();
        }
        PunkWidgets::ItemTooltip(
            "Cuadros generados con pacing de driver AMD. >2× requiere Gmx_DriverFramePacingMaxGenFrames (.reg) + reinicio de Windows.");

        float fmTarget = cfg->FGFlipMeterTargetFps.value_or_default();
        if (PunkWidgets::SliderFloatRow("Constant FPS (0 = Off)", &fmTarget, 0.0f, 360.0f, 0.0f,
                                        fmTarget <= 0.5f ? "Off" : "%.0f FPS", false,
                                        "Ratio fraccional constante en Flip Meter (óptimo con DLSS Enabler). 0 = usa el multiplicador fijo."))
        {
            cfg->FGFlipMeterTargetFps = (fmTarget < 20.0f) ? 0.0f : fmTarget;
            MarkDirty();
        }
    }

    // --- 3. Proveedor Multi-Frame Gen / Reemplazo NVNGX (RichComboRow con descripción con delay) ---
    const bool showNvngxSelector =
        usesNvngxInput || (cfg->FGOutput.value_or_default() == FGOutput::DLSSG) ||
        (cfg->FGOutput.value_or_default() == FGOutput::FlipMeter);
    if (showNvngxSelector)
    {
        auto isCustomInstalled = [&](const char* name) -> bool
        {
            for (const auto& p : g_customFgPlugins)
                if (_stricmp(p.name.c_str(), name) == 0)
                    return true;
            return false;
        };

        const auto primaryGpu = IdentifyGpu::getPrimaryGpu();
        const bool neuralHubOnDisk = g_diskCache.neuralHubFgOnDisk;
        const bool neuralHubGpuOk = g_diskCache.neuralHubGpuOk;
        const bool canUseRealDlssg =
            (primaryGpu.vendorId == VendorId::Nvidia) || (neuralHubOnDisk && neuralHubGpuOk);
        const bool isVulkanSwap = (state.swapchainApi == API::Vulkan);
        const bool ffxFgReady = FfxApiProxy::IsFGReady(false) && !isVulkanSwap;

        struct NvngxEntry
        {
            std::string title;
            std::string badge;
            std::string tip;
            FGNvngxReplacement nvngx;
            std::string customName;
            bool available;
            std::string reason;
        };
        std::vector<NvngxEntry> nvxEntries;
        const auto cfgNvxCheck = cfg->FGNvngxReplacement.value_or_default();
        const auto cfgCustomCheck = cfg->FGNvngxCustomName.value_or_default();
        auto includeLegacyEntry = [&](FGNvngxReplacement kind, const char* customName) -> bool
        {
            if (g_showLegacyFg)
                return true;
            if (cfgNvxCheck == kind &&
                (kind != FGNvngxReplacement::Custom || _stricmp(cfgCustomCheck.c_str(), customName) == 0))
                return true;
            if (state.activeFgNvngx == kind &&
                (kind != FGNvngxReplacement::Custom || _stricmp(state.activeFgNvngxCustomName.c_str(), customName) == 0))
                return true;
            return false;
        };

        // --- 3 proveedores principales primero ---
        nvxEntries.push_back({
            "DLSSG-XeFG — FakeMichau B16 (XeFG " + g_diskCache.fakeMichauXefgVer + ")",
            "Ref · Hasta 6×",
            "Referencia principal: traductor DLSS-G Streamline → Intel XeFG (FakeMichau Build 16 · libxess_fg " +
                g_diskCache.fakeMichauXefgVer + " · WMMA/XMX, 2× a 6×).",
            FGNvngxReplacement::Custom, "DLSSG-XeFG", isCustomInstalled("DLSSG-XeFG"),
            "No instalado en OptiScaler\\custom\\DLSSG-XeFG\\"
        });
        nvxEntries.push_back({
            "OpenFG " + g_diskCache.openFgVer + " — Nvngx DLSS-FG",
            "Hasta 6× · Preset C/A",
            "Reimplementación abierta de DLSS Frame Generation sobre AMD RDNA 4 (hasta 6× con pacer propio y Preset C Lite).",
            FGNvngxReplacement::OpenFG, "", g_diskCache.openFgDll && !isVulkanSwap,
            isVulkanSwap ? "No soportado vía NVNGX en Vulkan (usa Salida FG: OpenFG)"
                         : "No instalado: falta OpenFgRuntime.dll junto a dxgi.dll"
        });
        const bool nhIs090 = g_diskCache.neuralHubSupportsDmfg;
        const std::string nhVerStr = !g_diskCache.neuralHubBuildVer.empty() ? g_diskCache.neuralHubBuildVer : std::string("0.9.0");
        nvxEntries.push_back({
            primaryGpu.vendorId == VendorId::Nvidia ? "DLSS-G Real" : ("DLSS-G Real / NeuralHub " + nhVerStr),
            primaryGpu.vendorId == VendorId::Nvidia ? "Nativo" : (nhIs090 ? "Hasta 6× · DMFG" : "Hasta 4×"),
            primaryGpu.vendorId == VendorId::Nvidia
                ? ("Pasa las llamadas directamente a nvngx_dlssg.dll nativo de NVIDIA " + g_diskCache.dlssgVer + " (RTX 40/50).")
                : (nhIs090
                       ? ("Ejecuta nvngx_dlssg.dll nativo (" + g_diskCache.dlssgVer + ") mediante NeuralHub " + nhVerStr + " en AMD RDNA 3+ (100% D3D12, Preset C Lite, hasta 6× y DMFG; convive con danielblnc/Mochizuki/lmxxf NR).")
                       : ("Ejecuta nvngx_dlssg.dll nativo (" + g_diskCache.dlssgVer + ") mediante NeuralHub " + nhVerStr + " en AMD RDNA 3+ (host D3D12).")),
            FGNvngxReplacement::None, "", canUseRealDlssg,
            (neuralHubOnDisk && !neuralHubGpuOk)
                ? "No disponible: NeuralHub DLSS-FG requiere GPU AMD RDNA 3+ (RX 7000/9000)"
                : ("No disponible: requiere GPU NVIDIA RTX 40+ o NeuralHub " + nhVerStr + " + nvngx_dlssg.dll")
        });

        // --- Proveedores legacy / alternativos (visibles con toggle o si están activos en INI/sesión) ---
        if (includeLegacyEntry(FGNvngxReplacement::Arturs, ""))
        {
            nvxEntries.push_back({
                "DLSS Enabler " + g_diskCache.dlssEnablerVer + " — FSR 3 MFG",
                "Hasta 6×",
                "Emulador completo DLSS-G basado en FSR 3 (" + g_diskCache.dlssEnablerVer + ") con soporte Multi-Frame Gen hasta 6× y Ghostbuster.",
                FGNvngxReplacement::Arturs, "", state.artursFgFileAvailable,
                "No instalado: falta dlss-enabler-headless.dll en OptiScaler\\"
            });
        }
        if (includeLegacyEntry(FGNvngxReplacement::FFX, ""))
        {
            nvxEntries.push_back({
                "FSR 3 / 4 FG " + g_diskCache.fsrFgVer + " — Nvngx FFX",
                "2×",
                "Sustituye nvngx_dlssg.dll directamente por el runtime oficial AMD FidelityFX Frame Generation " + g_diskCache.fsrFgVer + " (2× fijo).",
                FGNvngxReplacement::FFX, "", ffxFgReady,
                isVulkanSwap ? "No soportado en Vulkan" : "No instalado: falta amd_fidelityfx_framegeneration_dx12.dll"
            });
        }
        if (includeLegacyEntry(FGNvngxReplacement::Combo, ""))
        {
            nvxEntries.push_back({
                "Combo — FFX 2× + DLSS Enabler MFG",
                "Hasta 6×",
                "Combina la estabilidad de flujo óptico de AMD FFX en 2× con interpolación múltiple hasta 6× de DLSS Enabler.",
                FGNvngxReplacement::Combo, "", ffxFgReady && state.artursFgFileAvailable,
                isVulkanSwap ? "No soportado en Vulkan" : "Requiere amd_fidelityfx_framegeneration_dx12.dll y dlss-enabler-headless.dll"
            });
        }
        if (includeLegacyEntry(FGNvngxReplacement::Nukems, ""))
        {
            nvxEntries.push_back({
                "Nukem9 / AMDNR — dlssg-to-fsr3",
                "2×",
                "Wrapper clásico dlssg-to-fsr3 de Nukem9 / AMDNR. Muy ligero y estable en 2× sobre swapchain Streamline.",
                FGNvngxReplacement::Nukems, "", state.nukemsFgFileAvailable,
                "No instalado: falta amdnr_dlssg_fsr3.dll o dlssg_to_fsr3_amd_is_better.dll"
            });
        }
        if (includeLegacyEntry(FGNvngxReplacement::Custom, "Apex Neural Rendering FG"))
        {
            nvxEntries.push_back({
                "Apex Neural Rendering FG",
                "6× · DMFG",
                "Runtime neuronal de generación múltiple de fotogramas hasta 6× con soporte para Dynamic MFG.",
                FGNvngxReplacement::Custom, "Apex Neural Rendering FG", isCustomInstalled("Apex Neural Rendering FG"),
                "No instalado en OptiScaler\\custom\\Apex Neural Rendering FG\\"
            });
        }
        if (includeLegacyEntry(FGNvngxReplacement::Custom, "HelixSR-FG"))
        {
            nvxEntries.push_back({
                "HelixSR-FG " + g_diskCache.helixSrFgVer,
                "6× · DMFG",
                "Generador de fotogramas HelixSR " + g_diskCache.helixSrFgVer + " (hasta 6× + Dynamic MFG, LatencyPacing y bajo ghosting).",
                FGNvngxReplacement::Custom, "HelixSR-FG", isCustomInstalled("HelixSR-FG"),
                "No instalado en OptiScaler\\custom\\HelixSR-FG\\"
            });
        }
        if (includeLegacyEntry(FGNvngxReplacement::Custom, "XeMFG XMX"))
        {
            nvxEntries.push_back({
                "XeMFG XMX — realdody B10 (XeFG " + g_diskCache.xemfgXefgVer + ")",
                "Hasta 6×",
                "Fork legado de realdody (Build 10, libxess_fg " + g_diskCache.xemfgXefgVer + ") adaptado a Streamline/NVNGX (2×–6×). En AMD RDNA 4 se recomienda FakeMichau.",
                FGNvngxReplacement::Custom, "XeMFG XMX", isCustomInstalled("XeMFG XMX"),
                "No instalado en OptiScaler\\custom\\XeMFG XMX\\"
            });
        }

        if (g_showLegacyFg)
        {
            for (const auto& p : g_customFgPlugins)
            {
                bool known = false;
                for (const auto& e : nvxEntries)
                {
                    if (e.nvngx == FGNvngxReplacement::Custom && _stricmp(e.customName.c_str(), p.name.c_str()) == 0)
                    {
                        known = true;
                        break;
                    }
                }
                if (!known)
                {
                    nvxEntries.push_back({
                        "Custom: " + p.name,
                        "Hasta " + std::to_string(p.maxFakeFrames + 1) + "×",
                        "Proveedor personalizado detectado en OptiScaler\\custom\\" + p.name + "\\.",
                        FGNvngxReplacement::Custom, p.name, true, ""
                    });
                }
            }
        }

        const auto cfgNvx = cfg->FGNvngxReplacement.value_or_default();
        const auto cfgCustom = cfg->FGNvngxCustomName.value_or_default();
        const bool canLiveHotSwapMode =
            (state.swapchainApi == DX12 && state.activeFgNvngx != FGNvngxReplacement::None);
        int curNvxIdx = 0;
        std::vector<std::string> nvxBadges;
        std::vector<std::string> nvxTips;
        std::vector<bool> nvxCanHotSwap;
        nvxBadges.reserve(nvxEntries.size());
        nvxTips.reserve(nvxEntries.size());
        nvxCanHotSwap.reserve(nvxEntries.size());
        std::vector<PunkWidgets::RichComboItem> nvxRich;
        nvxRich.reserve(nvxEntries.size());
        for (int i = 0; i < static_cast<int>(nvxEntries.size()); ++i)
        {
            const auto& e = nvxEntries[i];
            if (e.nvngx == FGNvngxReplacement::Custom && cfgNvx == FGNvngxReplacement::Custom &&
                _stricmp(e.customName.c_str(), cfgCustom.c_str()) == 0)
            {
                curNvxIdx = i;
            }
            else if (e.nvngx != FGNvngxReplacement::Custom && e.nvngx == cfgNvx)
            {
                curNvxIdx = i;
            }

            std::string hsReason;
            const bool isCurrent =
                (e.nvngx == state.activeFgNvngx) &&
                (e.nvngx != FGNvngxReplacement::Custom ||
                 _stricmp(e.customName.c_str(), state.activeFgNvngxCustomName.c_str()) == 0);
            const bool canHotSwap =
                e.available && (isCurrent || Nvngx_FG::CanHotSwapTo(e.nvngx, e.customName, &hsReason));
            nvxCanHotSwap.push_back(canHotSwap);

            if (!e.available)
            {
                nvxBadges.push_back("No instalado");
                nvxTips.push_back(e.reason);
            }
            else if (canHotSwap)
            {
                nvxBadges.push_back(canLiveHotSwapMode ? (e.badge + " · En vivo") : e.badge);
                nvxTips.push_back(e.tip);
            }
            else
            {
                nvxBadges.push_back(e.badge + " · Reiniciar");
                nvxTips.push_back(hsReason.empty() ? e.tip : (e.tip + "\n(" + hsReason + ")"));
            }

            nvxRich.push_back({ e.title.c_str(), nvxBadges.back().c_str(), nvxTips.back().c_str(), e.available });
        }

        if (PunkWidgets::RichComboRow(
                "Proveedor Multi-Frame (NVNGX)", &curNvxIdx, nvxRich.data(), static_cast<int>(nvxRich.size()), 310.0f,
                false,
                canLiveHotSwapMode
                    ? "Backend que sustituye a nvngx_dlssg.dll. Cambio en vivo (hot-swap) soportado en D3D12 salvo conflicto de DLL o modo Nativo."
                    : "Backend que sustituye a nvngx_dlssg.dll. Deja el cursor sobre cada opción del menú para ver su descripción.",
                !canLiveHotSwapMode, true))
        {
            const auto& entry = nvxEntries[curNvxIdx];
            cfg->FGNvngxReplacement = entry.nvngx;
            cfg->FGNvngxCustomName = entry.customName;

            bool switchedHostD3d12 = false;
            if (entry.nvngx == FGNvngxReplacement::None && primaryGpu.vendorId != VendorId::Nvidia && neuralHubOnDisk)
            {
                const auto hostBe = cfg->HostComputeBackend.value_or_default();
                if (_stricmp(hostBe.c_str(), "D3D12") != 0)
                {
                    cfg->HostComputeBackend = "D3D12";
                    switchedHostD3d12 = true;
                }
            }

            if (nvxCanHotSwap[curNvxIdx] && Nvngx_FG::RequestHotSwap(entry.nvngx, entry.customName))
            {
                MarkDirty(false);
                PunkWidgets::ShowToast("Proveedor FG → " + entry.title + " (aplicando en vivo…)", false);
            }
            else
            {
                MarkDirty(true);
                PunkWidgets::ShowToast(
                    switchedHostD3d12
                        ? ("Proveedor FG → " + entry.title + " (Host D3D12 activado) · Guarda y reinicia")
                        : ("Proveedor FG → " + entry.title + " · Reiniciar"),
                    true);
            }
        }

        if (primaryGpu.vendorId != VendorId::Nvidia && nhIs090 && cfgNvx == FGNvngxReplacement::None)
        {
            static constexpr const char* kFgPresetLabels[] = { "Auto (por defecto)", "C — Lite (+100% vel.)", "A", "B" };
            static constexpr const char* kFgPresetKeys[] = { "Auto", "C", "A", "B" };
            const auto curPreset = cfg->NeuralHubFgPreset.value_or_default();
            int presetIdx = 0;
            for (int k = 0; k < 4; ++k)
                if (_stricmp(curPreset.c_str(), kFgPresetKeys[k]) == 0)
                    presetIdx = k;
            if (PunkWidgets::ComboRow(
                    "Preset DLSS-FG (NeuralHub 0.9.0)", &presetIdx, kFgPresetLabels, 4, 220.0f, false,
                    "Preset C (Lite) duplica la velocidad de DLSS-FG en NeuralHub 0.9.0 (requiere nvngx_dlssg 310.9.16+). Guarda y reinicia.",
                    true))
            {
                cfg->NeuralHubFgPreset = kFgPresetKeys[presetIdx];
                MarkDirty(true);
                PunkWidgets::ShowToast(std::string("Preset DLSS-FG → ") + kFgPresetLabels[presetIdx] + " · Reiniciar",
                                       true);
            }
        }
    }

    // Recalculate pending pipeline restart notice live (legacy menu_common path does not run in PUNKScaler UI)
    {
        auto effectiveCfgIn = cfgIn;
        auto effectiveCfgOut = usesNvngxInput ? FGOutput::NoFG : cfg->FGOutput.value_or_default();
        bool configOpenFg = false;
        if (effectiveCfgOut == FGOutput::OpenFG)
        {
            configOpenFg = true;
            if (OpenFG::OnGameDlssg(effectiveCfgIn))
            {
                effectiveCfgIn = FGInput::NvngxFG;
                effectiveCfgOut = FGOutput::NoFG;
            }
            else
            {
                effectiveCfgOut = FGOutput::FSRFG;
            }
        }
        if (effectiveCfgIn == FGInput::XeFG && effectiveCfgOut == FGOutput::XeFG)
            effectiveCfgOut = FGOutput::NoFG;
        if (effectiveCfgIn == FGInput::NoFG && effectiveCfgOut == FGOutput::DLSSG && state.activeFgInput == FGInput::NoFG)
            effectiveCfgOut = FGOutput::NoFG;

        const bool wantOpenFgNvngx = (cfg->FGOutput.value_or_default() == FGOutput::OpenFG && OpenFG::OnGameDlssg(cfgIn));
        const bool nvxChanged =
            wantOpenFgNvngx
                ? (state.activeFgNvngx != FGNvngxReplacement::OpenFG)
                : (showNvngxSelector && !Nvngx_FG::IsHotSwapPending() &&
                   (state.activeFgNvngx != cfg->FGNvngxReplacement.value_or_default() ||
                    (cfg->FGNvngxReplacement.value_or_default() == FGNvngxReplacement::Custom &&
                     _stricmp(state.activeFgNvngxCustomName.c_str(), cfg->FGNvngxCustomName.value_or_default().c_str()) != 0)));
        state.fgSettingsChanged = (state.activeFgInput != effectiveCfgIn) || (state.activeFgOutput != effectiveCfgOut) ||
                                  (state.openFgActive != configOpenFg) || nvxChanged;
    }

    if (state.fgSettingsChanged)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.statusWarn);
        ImGui::TextUnformatted("Cambio de pipeline FG pendiente: pulsa Guardar arriba y reinicia el juego para aplicar.");
        ImGui::PopStyleColor();
    }

    // Multiplicador + DMFG
    PunkWidgets::SectionHeader("Multiplicador y Dynamic MFG");

    const bool nativeXePass = IsNativeXeFgPassthrough();
    const bool usesGameOverride = nativeXePass || UsesNvngxOrGameDlssg();
    const bool isOptiOpenFg = (!usesGameOverride && state.openFgActive && state.activeFgOutput == FGOutput::FSRFG);
    const bool isOptiXeFg = (!usesGameOverride && state.activeFgOutput == FGOutput::XeFG);
    const bool isOptiDlssg = (!usesGameOverride && state.activeFgOutput == FGOutput::DLSSG);
    const bool isXeFg = nativeXePass || isOptiXeFg;
    const int maxGen = GetActiveFgMaxGenerated();

    const bool gameDlssgInactive =
        !nativeXePass && (state.activeFgInput == FGInput::NvngxFG || state.gameDlssgNative) &&
        StreamlineHooks::GameRequestedInterpolationCount() <= 0 && state.dlssgLastSetMode == sl::DLSSGMode::eOff;
    if (gameDlssgInactive)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.statusWarn);
        ImGui::TextUnformatted("DLSS Frame Generation está apagado en el juego: actívalo en ajustes gráficos para aplicar el multiplicador.");
        ImGui::PopStyleColor();
    }

    if (maxGen <= 1)
    {
        PunkWidgets::KeyValueRow("Multiplicador soportado", "2× (fijo por motor)", &pal.textSec);
    }
    else if (usesGameOverride)
    {
        const int maxFixed = std::clamp(maxGen, 1, 7); // up to 8x
        static constexpr const char* kAutoMultLabels[] = { "Auto", "2×", "3×", "4×", "5×", "6×", "7×", "8×" };
        const int btnCount = maxFixed + 1;
        const bool isDmfg = !nativeXePass && cfg->FGDLSSGOverrideForceDMFG.value_or_default() &&
                            state.dlssgGameDMFGSupported;
        const bool hasOverride =
            nativeXePass ? (cfg->FGXeFGOverrideInterpolationCount.has_value() &&
                            cfg->FGXeFGOverrideInterpolationCount.value() > 0)
                         : (cfg->FGDLSSGOverrideInterpolationCount.has_value() &&
                            cfg->FGDLSSGOverrideInterpolationCount.value() > 0);
        int curIdx = isDmfg ? -1 : 0;
        if (!isDmfg && hasOverride)
        {
            const int ff = nativeXePass ? cfg->FGXeFGOverrideInterpolationCount.value()
                                        : cfg->FGDLSSGOverrideInterpolationCount.value();
            curIdx = std::clamp(ff, 1, maxFixed);
        }

        ImGui::AlignTextToFramePadding();
        if (isDmfg)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.accentText);
            ImGui::Text("Multiplicador (DMFG activo · máx. %d×)", maxFixed + 1);
            ImGui::PopStyleColor();
        }
        else
        {
            ImGui::Text("Multiplicador (máx. %d×)", maxFixed + 1);
        }
        PunkWidgets::ItemTooltip(
            isDmfg
                ? "Dynamic MFG controla el multiplicador. Haz clic en Auto o 2×–8× para desactivar DMFG y fijar modo."
                : "Auto deja que el juego controle el multiplicador; 2×–8× fuerza un valor fijo con reinicio limpio de cola.");
        SameLineRight(CalcSegmentedWidth(kAutoMultLabels, btnCount));
        if (PunkWidgets::Segmented("##FgMultAuto", &curIdx, kAutoMultLabels, btnCount, !fgEnabled))
        {
            if (curIdx == 0)
            {
                if (nativeXePass)
                {
                    g_savedXeFgOverride = -1;
                    cfg->FGXeFGOverrideInterpolationCount.reset();
                }
                else
                {
                    g_savedDlssgOverride = -1;
                    cfg->FGDLSSGOverrideInterpolationCount.reset();
                    cfg->FGDLSSGOverrideForceDMFG = false;
                    StreamlineHooks::updateDlssgOptions();
                }
            }
            else
            {
                const int ff = curIdx;
                if (nativeXePass)
                {
                    g_savedXeFgOverride = ff;
                    cfg->FGXeFGOverrideInterpolationCount = ff;
                    cfg->FGXeFGInterpolationCount = ff;
                }
                else
                {
                    g_savedDlssgOverride = ff;
                    cfg->FGDLSSGOverrideInterpolationCount = ff;
                    cfg->FGDLSSGOverrideForceDMFG = false;
                    StreamlineHooks::updateDlssgOptions();
                }
            }
            MarkDirty();
        }
    }
    else
    {
        const int multCount = std::clamp(maxGen, 1, 7); // 1=2x .. 7=8x (XeFGUnlock)
        const int curFakeFrames =
            isOptiOpenFg ? std::clamp(cfg->OpenFGMultiplier.value_or_default() - 1, 1, 5)
            : isOptiXeFg ? cfg->FGXeFGInterpolationCount.value_or_default()
                         : cfg->FGDLSSGInterpolationCount.value_or_default();
        int multIdx = std::clamp(curFakeFrames - 1, 0, multCount - 1);
        static constexpr const char* kMultLabels[] = { "2×", "3×", "4×", "5×", "6×", "7×", "8×" };

        ImGui::AlignTextToFramePadding();
        ImGui::Text("Multiplicador (máx. %d×)", multCount + 1);
        SameLineRight(CalcSegmentedWidth(kMultLabels, multCount));
        if (PunkWidgets::Segmented("##FgMult", &multIdx, kMultLabels, multCount, !fgEnabled))
        {
            const int ff = multIdx + 1;
            if (isOptiOpenFg)
            {
                cfg->OpenFGMultiplier = ff + 1;
                cfg->OpenFGEnabled = true;
                state.fgChanged = true;
            }
            else if (isOptiXeFg)
            {
                cfg->FGXeFGInterpolationCount = ff;
                cfg->FGEnabled = true;
                state.fgChanged = true;
            }
            else if (isOptiDlssg)
            {
                cfg->FGDLSSGInterpolationCount = ff;
                cfg->FGDLSSGForceDMFG = false;
                cfg->FGEnabled = true;
                state.fgChanged = true;
            }
            MarkDirty();
        }
        if (isOptiOpenFg && cfg->OpenFGMultiplier.value_or_default() >= 3 && !OpenFG::PacerFed() &&
            !OpenFG::VkMultiReady())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.statusWarn);
            ImGui::TextUnformatted("Guarda y reinicia para activar 3×–6× en OpenFG (swapchain/pacer).");
            ImGui::PopStyleColor();
        }
    }

    // --- Ajustes OpenFG 0.1.1 ---
    const bool showOpenFgSettings = state.openFgActive || cfg->FGOutput.value_or_default() == FGOutput::OpenFG ||
                                    cfg->FGNvngxReplacement.value_or_default() == FGNvngxReplacement::OpenFG;
    if (showOpenFgSettings)
    {
        PunkWidgets::SectionHeader("Ajustes OpenFG 0.1.1");

        static constexpr const char* kOfgPresets[] = { "C — Lite (Rápido)", "A — Full (Máx. calidad)" };
        int ofgPresetIdx = std::clamp(cfg->OpenFGPreset.value_or_default(), 0, 1);
        if (PunkWidgets::ComboRow("Preset OpenFG", &ofgPresetIdx, kOfgPresets, 2, 220.0f, false,
                                  "C Lite es el más rápido; A añade la segunda red para mayor calidad (~4× coste GPU por cuadro)."))
        {
            cfg->OpenFGPreset = ofgPresetIdx;
            MarkDirty();
        }

        bool ownPacing = cfg->OpenFGOwnPacing.value_or_default();
        if (PunkWidgets::ToggleRow("Pacer propio (4×–6×)", &ownPacing, false,
                                   "Presenta y espacia cuadros en un hilo propio sin bloquear la cola de Streamline."))
        {
            cfg->OpenFGOwnPacing = ownPacing;
            MarkDirty(true);
        }

        bool evenSpacing = cfg->OpenFGEvenSpacing.value_or_default();
        if (PunkWidgets::ToggleRow("Espaciado uniforme (EvenSpacing)", &evenSpacing, false,
                                   "4×+: mantiene el intervalo homogéneo entre cuadros generados y reales."))
        {
            cfg->OpenFGEvenSpacing = evenSpacing;
            MarkDirty();
        }
        if (evenSpacing)
        {
            float spacingRatio = cfg->OpenFGSpacingRatio.value_or_default();
            if (PunkWidgets::SliderFloatRow("Ratio de espaciado (SpacingRatio)", &spacingRatio, 1.0f, 2.0f, 1.0f,
                                            "%.1f", true, false,
                                            "1.0 = espaciado uniforme; mayor = muestra el frame real antes."))
            {
                cfg->OpenFGSpacingRatio = spacingRatio;
                MarkDirty();
            }
        }

        bool earlyStart = cfg->OpenFGEarlyStart.value_or_default();
        if (PunkWidgets::ToggleRow("Inicio temprano (EarlyStart)", &earlyStart, false,
                                   "4×+: presenta el primer cuadro generado apenas termina en GPU."))
        {
            cfg->OpenFGEarlyStart = earlyStart;
            MarkDirty();
        }

        bool uiRecompose = cfg->OpenFGUiRecompose.has_value() ? cfg->OpenFGUiRecompose.value()
                                                              : OpenFG::UiRecomposeActive();
        if (PunkWidgets::ToggleRow("Reconstrucción HUD (UiRecompose)", &uiRecompose, false,
                                   "Evita ghosting en la interfaz cuando el juego entrega hudless + UI."))
        {
            cfg->OpenFGUiRecompose = uiRecompose;
            MarkDirty();
        }

        bool sharpWarp = cfg->OpenFGSharpWarp.value_or_default();
        if (PunkWidgets::ToggleRow("Warp nítido (SharpWarp)", &sharpWarp, false,
                                   "Más nítido con FPS base altos; puede dejar estelas en movimiento rápido."))
        {
            cfg->OpenFGSharpWarp = sharpWarp;
            MarkDirty();
        }

        bool reflGuard = cfg->OpenFGReflectionGuard.value_or_default();
        if (PunkWidgets::ToggleRow("Protección de reflejos (ReflectionGuard)", &reflGuard, !sharpWarp,
                                   "Con SharpWarp activo: evita doble reflejo en agua, vidrio o espejos."))
        {
            cfg->OpenFGReflectionGuard = reflGuard;
            MarkDirty();
        }

        bool finalImg = cfg->OpenFGFinalImage.value_or_default();
        if (PunkWidgets::ToggleRow("Modo imagen final (FinalImage)", &finalImg, false,
                                   "Genera fotogramas sobre la imagen final si el juego no entrega inputs de FG."))
        {
            cfg->OpenFGFinalImage = finalImg;
            MarkDirty(true);
        }

        const std::string ofgStatus = OpenFG::Status();
        if (!ofgStatus.empty())
            PunkWidgets::KeyValueRow("Estado OpenFG", ofgStatus.c_str(), &pal.statusOk);

        float realMs = 0.0f, genMs = 0.0f;
        uint32_t genCount = 0;
        OpenFG::Timings(realMs, genMs, genCount);
        if (realMs > 0.0f)
        {
            char ofgBuf[128];
            std::snprintf(ofgBuf, sizeof(ofgBuf), "%.2f ms real + %.2f ms gen (%u×)", realMs, genMs, genCount + 1);
            PunkWidgets::KeyValueRow("Tiempo GPU OpenFG", ofgBuf, &pal.textSec);
        }
    }

    const bool cfgXeFg = (cfg->FGOutput.value_or_default() == FGOutput::XeFG);
    const bool dmfgSupported = isOptiXeFg || cfgXeFg || isOptiDlssg || (UsesNvngxOrGameDlssg() && state.dlssgGameDMFGSupported);
    bool dmfgOn = (isOptiXeFg || cfgXeFg)
                      ? cfg->FGXeFGDynamicMFG.value_or_default()
                      : (UsesNvngxOrGameDlssg() ? cfg->FGDLSSGOverrideForceDMFG.value_or_default()
                                                : cfg->FGDLSSGForceDMFG.value_or_default());
    if (PunkWidgets::ToggleRow("Forzar Dynamic MFG", &dmfgOn, maxGen <= 1 || !dmfgSupported || !fgEnabled,
                               "Ajusta dinámicamente el multiplicador según el FPS objetivo (al apagarlo vuelve a tu multiplicador previo con reinicio limpio)."))
    {
        if (isOptiXeFg || cfgXeFg)
        {
            cfg->FGXeFGDynamicMFG = dmfgOn;
            if (dmfgOn)
                cfg->FGEnabled = true;
            state.fgChanged = true;
        }
        else if (isOptiDlssg)
        {
            cfg->FGDLSSGForceDMFG = dmfgOn;
            if (dmfgOn)
                cfg->FGEnabled = true;
            state.fgChanged = true;
        }
        else
        {
            if (dmfgOn)
            {
                if (cfg->FGDLSSGOverrideInterpolationCount.has_value() &&
                    cfg->FGDLSSGOverrideInterpolationCount.value() > 0)
                {
                    g_savedDlssgOverride = cfg->FGDLSSGOverrideInterpolationCount.value();
                }
                cfg->FGDLSSGOverrideInterpolationCount.reset();
                cfg->FGDLSSGOverrideForceDMFG = true;
            }
            else
            {
                cfg->FGDLSSGOverrideForceDMFG = false;
                if (g_savedDlssgOverride > 0)
                    cfg->FGDLSSGOverrideInterpolationCount = g_savedDlssgOverride;
                else
                    cfg->FGDLSSGOverrideInterpolationCount.reset();
            }
            StreamlineHooks::updateDlssgOptions();
        }
        MarkDirty();
    }

    if (dmfgOn)
    {
        float targetFps = (isXeFg || cfgXeFg) ? cfg->FGXeFGFramerateTargetDMFG.value_or_default()
                                              : cfg->FGDLSSGFramerateTargetDMFG.value_or_default();
        PunkWidgets::PopDimIfCleanView();
        if (PunkWidgets::SliderFloatRow("FPS objetivo DMFG (0 = auto)", &targetFps, 0.0f, 360.0f, 0.0f, "%.0f FPS",
                                        false))
        {
            if (isXeFg || cfgXeFg)
            {
                cfg->FGXeFGFramerateTargetDMFG = targetFps;
            }
            else
            {
                cfg->FGDLSSGFramerateTargetDMFG = targetFps;
                if (isOptiDlssg)
                    state.fgChanged = true;
                else
                    StreamlineHooks::updateDlssgOptions();
            }
            MarkDirty();
        }

        // Techo de multiplicador máximo dinámico (2× a 6×)
        {
            static constexpr const char* kDmfgMaxLabels[] = { "2×", "3×", "4×", "5×", "6×" };
            const int maxChoices = std::clamp(maxGen, 1, 5);
            const int curMaxFf = (isXeFg || cfgXeFg)
                                     ? cfg->FGXeFGInterpolationCount.value_or_default()
                                     : cfg->FGDLSSGInterpolationCount.value_or_default();
            int dmfgMaxIdx = std::clamp(curMaxFf - 1, 0, maxChoices - 1);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Multiplicador máx. DMFG");
            PunkWidgets::ItemTooltip("Techo máximo de generación dinámica (2×–6×) al escalar hacia el FPS objetivo.");
            SameLineRight(CalcSegmentedWidth(kDmfgMaxLabels, maxChoices));
            if (PunkWidgets::Segmented("##DmfgMaxMult", &dmfgMaxIdx, kDmfgMaxLabels, maxChoices))
            {
                const int newFf = dmfgMaxIdx + 1;
                if (isXeFg || cfgXeFg)
                {
                    cfg->FGXeFGInterpolationCount = newFf;
                    state.fgChanged = true;
                }
                else if (isOptiDlssg)
                {
                    cfg->FGDLSSGInterpolationCount = newFf;
                    state.fgChanged = true;
                }
                else
                {
                    cfg->FGDLSSGOverrideInterpolationCount = newFf;
                    StreamlineHooks::updateDlssgOptions();
                }
                MarkDirty();
            }
        }

        // Aviso de conflicto si hay limitador de FPS activo en OptiScaler
        const float activeCap = cfg->FramerateLimit.value_or_default();
        if (activeCap >= 1.0f && (targetFps <= 0.0f || activeCap < targetFps - 1.0f))
        {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.statusWarn);
            ImGui::Text("Aviso: Tope FPS activo (%.0f) puede frenar Dynamic MFG.", activeCap);
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, 8.0f);
            if (ImGui::SmallButton("Quitar tope##DmfgCap"))
            {
                cfg->FramerateLimit = 0.0f;
                MarkDirty();
                PunkWidgets::ShowToast("Tope FPS desactivado para Dynamic MFG");
            }
        }
        PunkWidgets::PushDimIfCleanView();
    }

    // Opciones de HUD, pacing y compatibilidad FG (filtradas por motor activo salvo modo legacy)
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Opciones avanzadas de Frame Gen"))
    {
        if (usesNvngxInput || showNvngxSelector || g_showLegacyFg)
        {
            const auto gbVer = Nvngx_FG::extraVersion();
            const auto activeNvx = (state.activeFgNvngx != FGNvngxReplacement::None)
                                       ? state.activeFgNvngx
                                       : cfg->FGNvngxReplacement.value_or_default();
            const bool isDlssEnabler = (activeNvx == FGNvngxReplacement::Arturs ||
                                        activeNvx == FGNvngxReplacement::Combo || gbVer.major > 0 || gbVer.minor > 0);
            if (isDlssEnabler || g_showLegacyFg)
            {
                char gbBuf[64];
                if (gbVer.major > 0 || gbVer.minor > 0)
                    std::snprintf(gbBuf, sizeof(gbBuf), "Ghostbuster v%u.%u (activo)", gbVer.major, gbVer.minor);
                else
                    std::snprintf(gbBuf, sizeof(gbBuf), "Solo con DLSS Enabler");
                PunkWidgets::KeyValueRow("Anti-Ghosting", gbBuf, (gbVer.major > 0) ? &pal.statusOk : &pal.textMut);

                bool ignoreUi = (cfg->NvngxFGDispatchFlags.value_or_default() & 0x10000000u) != 0;
                if (PunkWidgets::ToggleRow(
                        "Ghostbuster: ignorar textura UI", &ignoreUi, !isDlssEnabler,
                        "Flag 0x10000000 para reducir ghosting en elementos de interfaz con DLSS Enabler."))
                {
                    uint32_t fl = cfg->NvngxFGDispatchFlags.value_or_default();
                    fl = ignoreUi ? (fl | 0x10000000u) : (fl & ~0x10000000u);
                    cfg->NvngxFGDispatchFlags = fl;
                    MarkDirty();
                }
            }

            bool skipHudFixup = cfg->NvngxFGSkipHudlessFixup.value_or_default();
            if (PunkWidgets::ToggleRow(
                    "Omitir HudCopy fixup (NvngxFG · opt. Cyberpunk)", &skipHudFixup, false,
                    "Evita el compute shader extra de HUDless en juegos con quirk (como Cyberpunk 2077) antes de "
                    "DLSSG-XeFG / OpenFG / NeuralHub. Actívalo para reducir coste GPU y comprueba visualmente tu HUD."))
            {
                cfg->NvngxFGSkipHudlessFixup = skipHudFixup;
                MarkDirty();
            }
            bool depthCopy = cfg->NvngxFGMakeDepthCopy.value_or_default();
            if (PunkWidgets::ToggleRow("Copia de profundidad (fix AMD NvngxFG)", &depthCopy))
            {
                cfg->NvngxFGMakeDepthCopy = depthCopy;
                MarkDirty();
            }
            bool disHudless = cfg->NvngxFGDisableHudless.value_or_default();
            if (PunkWidgets::ToggleRow("Desactivar HUDless (NvngxFG)", &disHudless))
            {
                cfg->NvngxFGDisableHudless = disHudless;
                MarkDirty();
            }
            bool disFlip = cfg->DisableFlipMetering.value_or_default();
            if (PunkWidgets::ToggleRow("Desactivar Flip Metering (NVAPI)", &disFlip, false,
                                       "Desactiva el medidor de pacing de presentación NVAPI en DLSS-G."))
            {
                cfg->DisableFlipMetering = disFlip;
                MarkDirty();
            }
        }

        bool disUi = cfg->FGDisableUI.value_or_default();
        if (PunkWidgets::ToggleRow("Desactivar textura UI (FG)", &disUi))
        {
            cfg->FGDisableUI = disUi;
            if (auto fgOut = state.CurrentFG())
                fgOut->UpdateTarget();
            MarkDirty();
        }
        bool disGenHudless = cfg->FGDisableHudless.value_or_default();
        if (PunkWidgets::ToggleRow("Desactivar HUDless (General)", &disGenHudless))
        {
            cfg->FGDisableHudless = disGenHudless;
            MarkDirty();
        }

        float hudCutoff = cfg->FGHudCutoff.value_or_default();
        PunkWidgets::PopDimIfCleanView();
        if (PunkWidgets::SliderFloatRow("Umbral HUD Cutoff (Nvngx/FSR)", &hudCutoff, 0.0f, 1.0f, 0.0f, "%.2f", false))
        {
            cfg->FGHudCutoff = hudCutoff;
            MarkDirty();
        }
        PunkWidgets::PushDimIfCleanView();

        const FGOutput cfgOutAdv = usesNvngxInput ? FGOutput::NoFG : cfg->FGOutput.value_or_default();
        const bool showFsrFgAdv = (cfgOutAdv == FGOutput::FSRFG || cfgIn == FGInput::FSRFG || g_showLegacyFg);
        const bool showXeFgAdv = (cfgOutAdv == FGOutput::XeFG || cfgIn == FGInput::XeFG || g_showLegacyFg);
        const bool showOptiFgAdv = (cfgIn == FGInput::Upscaler || g_showLegacyFg);

        if (showFsrFgAdv)
        {
            bool fgAsync = cfg->FGAsync.value_or_default();
            if (PunkWidgets::ToggleRow(
                    "Async Compute (FSR-FG)", &fgAsync, false,
                    "Permite ejecutar el pase de FSR 3/4 FG en cola asíncrona de cómputo en GPUs AMD RDNA 4.", true))
            {
                cfg->FGAsync = fgAsync;
                MarkDirty(true);
            }
            bool fptOn = cfg->FGFramePacingTuning.value_or_default();
            if (PunkWidgets::ToggleRow("Frame Pacing Tuning (FSR FG)", &fptOn))
            {
                cfg->FGFramePacingTuning = fptOn;
                MarkDirty();
            }
        }
        if (showOptiFgAdv)
        {
            bool hudFix = cfg->FGHUDFix.value_or_default();
            if (PunkWidgets::ToggleRow("OptiFG HUDFix", &hudFix))
            {
                cfg->FGHUDFix = hudFix;
                MarkDirty();
            }
        }
        if (showXeFgAdv)
        {
            bool xeUnlock = cfg->FGXeFGUnlockEnabled.value_or_default();
            if (PunkWidgets::ToggleRow("XeFGUnlock (2×–8× en libxess_fg)", &xeUnlock, false, nullptr, true))
            {
                cfg->FGXeFGUnlockEnabled = xeUnlock;
                MarkDirty(true);
            }
            bool xePace = cfg->FGXeFGExtraPacing.value_or_default();
            if (PunkWidgets::ToggleRow("Extra Pacing (XeSS FG)", &xePace))
            {
                cfg->FGXeFGExtraPacing = xePace;
                MarkDirty();
            }
        }
        if (!usesNvngxInput || g_showLegacyFg)
        {
            bool depthValidNow = cfg->FGDepthValidNow.value_or_default();
            if (PunkWidgets::ToggleRow("Depth as ValidNow", &depthValidNow))
            {
                cfg->FGDepthValidNow = depthValidNow;
                MarkDirty();
            }
            bool velValidNow = cfg->FGVelocityValidNow.value_or_default();
            if (PunkWidgets::ToggleRow("Velocity as ValidNow", &velValidNow))
            {
                cfg->FGVelocityValidNow = velValidNow;
                MarkDirty();
            }
            bool hudlessValidNow = cfg->FGHudlessValidNow.value_or_default();
            if (PunkWidgets::ToggleRow("HUDless as ValidNow", &hudlessValidNow))
            {
                cfg->FGHudlessValidNow = hudlessValidNow;
                MarkDirty();
            }
        }
    }

    // --- Benchmark SR / FG (colapsable cuando está vacío · 3/5/30/60/120 s + CSV) ---
    {
        const auto phase = PunkFgBench::Phase();
        const bool busy = (phase != PunkFgBench::CapturePhase::Idle);
        const bool hasCmp = PunkFgBench::HasComparison();
        const bool hasAnyRes = PunkFgBench::BaseResult().valid || PunkFgBench::FgResult().valid;
        const ImGuiTreeNodeFlags benchFlags = (busy || hasAnyRes) ? ImGuiTreeNodeFlags_DefaultOpen : 0;

        if (ImGui::CollapsingHeader("Benchmark SR / FG (avg, 1% / 0.1% Low y CSV)", benchFlags))
        {
            static constexpr int kDurValues[] = { 3, 5, 30, 60, 120 };
            static constexpr const char* kDurLabels[] = { "3 s", "5 s", "30 s", "60 s", "120 s" };
            int benchSec = cfg->PunkFgBenchSeconds.value_or_default();
            int durIdx = 0;
            for (int i = 0; i < 5; ++i)
                if (benchSec >= kDurValues[i])
                    durIdx = i;

            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            ImGui::TextUnformatted("Ventana");
            ImGui::PopStyleColor();
            ImGui::SameLine(0.0f, 8.0f);
            if (PunkWidgets::Segmented("##BenchDur", &durIdx, kDurLabels, 5))
            {
                benchSec = kDurValues[durIdx];
                cfg->PunkFgBenchSeconds = benchSec;
                MarkDirty();
            }

            ImGui::SameLine(0.0f, 12.0f);
            if (busy)
                ImGui::BeginDisabled();
            if (ImGui::Button("Capturar base (sin FG)"))
                PunkFgBench::StartBaseCapture(nowMs, benchSec);
            ImGui::SameLine(0.0f, 6.0f);
            if (PunkWidgets::AccentButton("Capturar con FG"))
                PunkFgBench::StartFgCapture(nowMs, benchSec);
            if (busy)
                ImGui::EndDisabled();

            if (busy)
            {
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::Button("Cancelar"))
                    PunkFgBench::Cancel();
            }
            else if (hasAnyRes)
            {
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::Button("Exportar CSV"))
                {
                    const std::string srName = state.currentFeature ? state.currentFeature->Name() : "N/A";
                    const std::string fgName = PunkFgBench::FgResult().valid ? PunkFgBench::FgResult().label : "Sin FG";
                    const std::string saved = PunkFgBench::ExportCsv(srName, fgName);
                    if (!saved.empty())
                        PunkWidgets::ShowToast("CSV guardado en OptiScaler\\benchmarks\\");
                    else
                        PunkWidgets::ShowToast("No se pudo exportar el CSV", true);
                }
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::Button("Limpiar"))
                    PunkFgBench::Clear();
            }

            if (busy)
            {
                const float prog = PunkFgBench::Progress(nowMs);
                const char* pLabel =
                    (phase == PunkFgBench::CapturePhase::CapturingBase) ? "Midiendo sin FG..." : "Midiendo con FG...";
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, pal.accentUi);
                ImGui::ProgressBar(prog, ImVec2(-1.0f, 16.0f), pLabel);
                ImGui::PopStyleColor();
            }

            const auto& bRes = PunkFgBench::BaseResult();
            const auto& fRes = PunkFgBench::FgResult();

            if (!bRes.valid && !fRes.valid && !busy)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
                ImGui::TextUnformatted("1. Captura la base con FG apagado  ·  2. Activa FG y captura de nuevo");
                ImGui::PopStyleColor();
            }

            if (ImGui::BeginTable("##FgBenchTbl", 4,
                                  ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH |
                                      ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("Métrica", ImGuiTableColumnFlags_WidthStretch, 1.35f);
                ImGui::TableSetupColumn("Sin FG", ImGuiTableColumnFlags_WidthStretch, 0.95f);
                ImGui::TableSetupColumn(
                    fRes.valid ? (std::string("Con FG (") + std::to_string(fRes.multiplier) + "×)").c_str() : "Con FG",
                    ImGuiTableColumnFlags_WidthStretch, 1.05f);
                ImGui::TableSetupColumn("Delta real", ImGuiTableColumnFlags_WidthStretch, 1.20f);
                ImGui::TableHeadersRow();

                auto row = [](const char* name, const std::string& c1, const std::string& c2, const std::string& c3,
                              const ImVec4* c3Col = nullptr)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(name);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(c1.c_str());
                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextUnformatted(c2.c_str());
                    ImGui::TableSetColumnIndex(3);
                    if (c3Col)
                        ImGui::PushStyleColor(ImGuiCol_Text, *c3Col);
                    ImGui::TextUnformatted(c3.c_str());
                    if (c3Col)
                        ImGui::PopStyleColor();
                };

                auto fmtFps = [](bool ok, double v) -> std::string
                {
                    if (!ok)
                        return "—";
                    char b[24];
                    std::snprintf(b, sizeof(b), "%.1f FPS", v);
                    return b;
                };
                auto fmtMs = [](bool ok, double v) -> std::string
                {
                    if (!ok)
                        return "—";
                    char b[24];
                    std::snprintf(b, sizeof(b), "%.2f ms", v);
                    return b;
                };

                std::string dBase = "—", dOut = "—", dMs = "—", dCost = "—";
                if (hasCmp)
                {
                    char buf[48];
                    std::snprintf(buf, sizeof(buf), "%+.1f FPS (%.1f%%)", PunkFgBench::BaseFpsDelta(),
                                  PunkFgBench::BaseFpsDeltaPct());
                    dBase = buf;
                    std::snprintf(buf, sizeof(buf), "%+.1f FPS", fRes.avgFps - bRes.avgFps);
                    dOut = buf;
                    std::snprintf(buf, sizeof(buf), "%+.2f ms", fRes.avgFrameMs - bRes.avgFrameMs);
                    dMs = buf;
                    std::snprintf(buf, sizeof(buf), "%+.2f ms/base", PunkFgBench::PassCostMs());
                    dCost = buf;
                }

                row("FPS base", fmtFps(bRes.valid, bRes.avgFps), fmtFps(fRes.valid, fRes.baseFpsEst), dBase,
                    hasCmp ? &pal.statusWarn : &pal.textMut);
                row("FPS salida", fmtFps(bRes.valid, bRes.avgFps), fmtFps(fRes.valid, fRes.avgFps), dOut,
                    hasCmp ? &pal.statusOk : &pal.textMut);
                row("1% Low", fmtFps(bRes.valid, bRes.onePercentLowFps), fmtFps(fRes.valid, fRes.onePercentLowFps),
                    "—", &pal.textMut);
                row("0.1% Low", fmtFps(bRes.valid, bRes.pointOnePercentLowFps),
                    fmtFps(fRes.valid, fRes.pointOnePercentLowFps), "—", &pal.textMut);
                row("Frametime medio", fmtMs(bRes.valid, bRes.avgFrameMs), fmtMs(fRes.valid, fRes.avgFrameMs), dMs,
                    &pal.textSec);
                row("Coste del pase FG", bRes.valid ? "0.00 ms" : "—", hasCmp ? dCost : "—", hasCmp ? dCost : "—",
                    hasCmp ? &pal.accentText : &pal.textMut);

                ImGui::EndTable();
            }
        }
    }

    PunkWidgets::PopDimIfCleanView();
}

// ============================================================================
// PESTAÑA 4: RAY RECONSTRUCTION (UNIFICADO, COMPILADO, CERO VENTANAS FLOTANTES)
// ============================================================================
void RenderTabRayRecon(const PunkHud::TelemetryFrame& tel)
{
    const auto& pal = PunkTheme::Current();
    auto* cfg = Config::Instance();
    auto& state = State::Instance();

    PunkWidgets::PushDimIfCleanView();

    PunkWidgets::SectionHeaderWithChip(
        "Motor de Ray Reconstruction", tel.rrActive ? tel.rrLabel.c_str() : "Inactivo",
        tel.rrActive ? pal.statusOk : pal.statusOff, tel.rrActive,
        tel.rrActive ? "Ray Reconstruction activo en tiempo real en esta sesión."
                     : "Ray Reconstruction inactivo: actívalo en los ajustes gráficos del juego.");

    static constexpr const char* kRrLabels[] = {
        "Automático",
        "OpenRR (DLSS-RR en AMD)",
        "AMDNR Ray Denoiser",
        "AMD FSR Ray Regeneration 1.2",
        "WrongGPU RR (Model F)",
        "DLSS-D Nativo",
    };
    static constexpr const char* kRrTips[] = {
        "Prioriza OpenRR (ACO/FP8) cuando los shaders están listos; de lo contrario usa FSR-RR 1.2 automáticamente.",
        "Reconstrucción neuronal OpenRR ejecutando pesos DLSS-D sobre Vulkan/D3D12 con 96 kernels ACO en RDNA 4.",
        "Denoiser de trazado de rayos AMDNR integrado sobre la interfaz FidelityFX.",
        "AMD FidelityFX Ray Regeneration 1.2.1 nativo DX12. Excelente estabilidad y bajo coste de GPU.",
        "Puente C-ABI WrongGPU RR (Model F) usando model.wgcm. Requiere reactivar RR o reiniciar el juego.",
        "Pasa las llamadas directamente a nvngx_dlssd.dll nativo sin traducción."
    };
    static constexpr const char* kRrKeys[] = { "auto", "openrr", "amdnr", "fsr-rr", "wronggpu", "dlss-d" };

    if (g_pendingRrEngineIdx < 0)
    {
        g_pendingRrEngineIdx = 0;
        const auto cur = cfg->PunkRrEngine.value_or_default();
        for (int i = 0; i < 6; ++i)
            if (_stricmp(cur.c_str(), kRrKeys[i]) == 0)
                g_pendingRrEngineIdx = i;
    }

    // Clean RichComboRow selector with immediate hot-swap when RR is active
    {
        std::array<PunkWidgets::RichComboItem, 6> rrItems {};
        for (int i = 0; i < 6; ++i)
        {
            const char* badge = (i == 4) ? "Reiniciar" : "Hot-swap";
            rrItems[i] = { kRrLabels[i], badge, kRrTips[i], true };
        }
        int selRr = g_pendingRrEngineIdx;
        if (PunkWidgets::RichComboRow("Motor RR", &selRr, rrItems.data(), 6, 300.0f, false,
                                      "Motor de Ray Reconstruction. Cambia en caliente cuando RR está activo en el juego (excepto WrongGPU).",
                                      g_pendingRrEngineIdx == 4, true))
        {
            g_pendingRrEngineIdx = selRr;
            cfg->PunkRrEngine = kRrKeys[selRr];
            const bool canHotSwapNow = tel.rrActive && selRr != 4;

            if (selRr == 0)
            {
                cfg->OpenNrRrEnabled = true;
                OpenNrRr::ClearBlock();
                if (canHotSwapNow)
                {
                    const LUID luid = state.currentD3D12Device ? state.currentD3D12Device->GetAdapterLuid() : LUID {};
                    if (state.currentD3D12Device != nullptr && OpenNrRr::Usable(luid))
                    {
                        state.newBackend = Upscaler::OpenNrRr;
                        state.activePunkRrEngine = PunkRrEngine::OpenRR;
                    }
                    else
                    {
                        state.newBackend = Upscaler::FSR_RR;
                        state.activePunkRrEngine = PunkRrEngine::FsrRR;
                    }
                    MarkAllBackendsChanged();
                }
            }
            else if (selRr == 1)
            {
                cfg->OpenNrRrEnabled = true;
                OpenNrRr::ClearBlock();
                if (canHotSwapNow)
                {
                    state.newBackend = Upscaler::OpenNrRr;
                    state.activePunkRrEngine = PunkRrEngine::OpenRR;
                    MarkAllBackendsChanged();
                }
            }
            else if (selRr == 2 || selRr == 3)
            {
                cfg->OpenNrRrEnabled = false;
                if (canHotSwapNow)
                {
                    state.newBackend = Upscaler::FSR_RR;
                    state.activePunkRrEngine = (selRr == 2) ? PunkRrEngine::AmdnrDenoiser : PunkRrEngine::FsrRR;
                    MarkAllBackendsChanged();
                }
            }
            else if (selRr == 4)
            {
                cfg->OpenNrRrEnabled = false;
                WrongGpuRrBridge::EnsureLoaded();
            }
            else if (selRr == 5)
            {
                cfg->OpenNrRrEnabled = false;
                if (canHotSwapNow)
                {
                    state.newBackend = Upscaler::DLSSD;
                    state.activePunkRrEngine = PunkRrEngine::DlssD;
                    MarkAllBackendsChanged();
                }
            }

            MarkDirty(selRr == 4);
            if (selRr == 4)
                PunkWidgets::ShowToast("WrongGPU RR guardado · Reactiva RR en el juego o reinicia", true);
            else if (canHotSwapNow)
                PunkWidgets::ShowToast(std::string("RR en caliente → ") + kRrLabels[selRr]);
            else
                PunkWidgets::ShowToast(std::string("RR configurado (") + kRrLabels[selRr] + ") · Activa RR en el juego");
        }
    }

    // --- Estado en vivo ---
    ImGui::Spacing();
    if (ImGui::BeginChild("##RrLiveBox", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY))
    {
        OnrRrInfo rrInfo {};
        const bool hasOpenRrInfo = OpenNrRr::Info(rrInfo);
        const std::string openRrReason = OpenNrRr::Reason();

        std::string stStr = tel.rrActive ? ("Activo · " + tel.rrLabel) : "Inactivo (activar RR en el juego)";
        const ImVec4* stCol = tel.rrActive ? &pal.statusOk : &pal.statusOff;
        const bool openRrIsLive = (state.currentFeature != nullptr &&
                                   state.currentFeature->GetUpscalerType() == Upscaler::OpenNrRr);
        const bool showOpenRrStatus = openRrIsLive || (!tel.rrActive && (g_pendingRrEngineIdx == 0 || g_pendingRrEngineIdx == 1));
        if (hasOpenRrInfo && showOpenRrStatus)
        {
            const auto var = OpenNrRr::LoadedVariant();
            if (rrInfo.state == ONR_RR_STATE_BUILDING)
            {
                stStr = "OpenRR (" + (var.empty() ? "runtime" : var) + ") · Compilando shaders...";
                stCol = &pal.statusWarn;
            }
            else if (rrInfo.state == ONR_RR_STATE_FAILED)
            {
                stStr = std::string("OpenRR · Error: ") +
                        (rrInfo.message[0] != '\0' ? rrInfo.message : "ver openrr-amd.log");
                stCol = &pal.statusWarn;
            }
            else if (rrInfo.state == ONR_RR_STATE_READY)
            {
                const char* bkName = (rrInfo.backend == ONR_RR_BACKEND_D3D12) ? "D3D12" : "Vulkan";
                char msBuf[64] {};
                if (rrInfo.gpu_ms_average > 0.0f)
                    std::snprintf(msBuf, sizeof(msBuf), " · %.2f ms GPU", rrInfo.gpu_ms_average);
                stStr = "OpenRR (" + (var.empty() ? "runtime" : var) + " · " + bkName + ") · Listo" + msBuf;
                stCol = &pal.statusOk;
            }
        }
        else if (!openRrReason.empty() && (g_pendingRrEngineIdx == 0 || g_pendingRrEngineIdx == 1))
        {
            stStr += " · OpenRR: " + openRrReason;
        }
        PunkWidgets::KeyValueRow("Estado", stStr.c_str(), stCol);

        char resBuf[64];
        if (tel.renderW > 0 && tel.displayW > 0)
            std::snprintf(resBuf, sizeof(resBuf), "%u×%u → %u×%u", tel.renderW, tel.renderH, tel.displayW, tel.displayH);
        else
            std::snprintf(resBuf, sizeof(resBuf), "—");
        PunkWidgets::KeyValueRow("Resolución RR", resBuf);

        const auto ffxRrVer = FfxApiProxy::VersionDx12_RR();
        char verBuf[96];
        if (ffxRrVer.major > 0)
            std::snprintf(verBuf, sizeof(verBuf), "FSR-RR %u.%u.%u · WrongGPU: %s", ffxRrVer.major, ffxRrVer.minor,
                          ffxRrVer.patch, WrongGpuRrBridge::StatusText().c_str());
        else
            std::snprintf(verBuf, sizeof(verBuf), "WrongGPU: %s", WrongGpuRrBridge::StatusText().c_str());
        PunkWidgets::KeyValueRow("Runtimes detectados", verBuf, &pal.textSec);
    }
    ImGui::EndChild();

    auto renderOpenRrControls = [&](bool withSectionHeader)
    {
        if (withSectionHeader)
            PunkWidgets::SectionHeader("OpenRR (D3D12 Direct / Vulkan)");

        static constexpr const char* kVarLabels[] = { "Auto (0.1.7plus si existe)", "0.1.7plus (D3D12 ACO)",
                                                      "Oficial OpenNR (449 KB)" };
        static constexpr const char* kVarKeys[] = { "auto", "0.1.7plus", "official" };
        int varIdx = 0;
        const auto curV = cfg->OpenNrRrRuntimeVariant.value_or_default();
        for (int i = 0; i < 3; ++i)
            if (_stricmp(curV.c_str(), kVarKeys[i]) == 0)
                varIdx = i;
        if (PunkWidgets::ComboRow("Runtime OpenRR", &varIdx, kVarLabels, 3, 240.0f, false,
                                  "0.1.7plus usa compilador ACO (96 kernels RDNA 4); Oficial usa el binario LLPC estándar. Requiere reiniciar.",
                                  true))
        {
            cfg->OpenNrRrRuntimeVariant = kVarKeys[varIdx];
            MarkDirty(true);
        }

        static constexpr const char* kModeLabels[] = { "Nuevo", "Rápido", "Legacy" };
        static constexpr const char* kModeKeys[] = { "new", "fast", "legacy" };
        int modeIdx = 0;
        const auto curM = cfg->OpenNrRrMode.value_or_default();
        for (int i = 0; i < 3; ++i)
            if (_stricmp(curM.c_str(), kModeKeys[i]) == 0)
                modeIdx = i;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Modo de red");
        PunkWidgets::ItemTooltip("Perfil de precisión y velocidad de inferencia de la red OpenRR.");
        SameLineRight(PunkWidgets::CalcSegmentedWidth(kModeLabels, 3));
        if (PunkWidgets::Segmented("##OpenRrMode", &modeIdx, kModeLabels, 3))
        {
            cfg->OpenNrRrMode = kModeKeys[modeIdx];
            MarkDirty();
        }

        bool fp8 = cfg->OpenNrRrFp8.value_or_default();
        if (PunkWidgets::ToggleRow("Inferencia FP8 (RDNA 4)", &fp8, false,
                                   "Activa kernels FP8 en RDNA 4 cuando están disponibles en el runtime seleccionado."))
        {
            cfg->OpenNrRrFp8 = fp8;
            MarkDirty();
        }

        static constexpr const char* kBkLabels[] = { "Auto", "D3D12 Direct", "Vulkan" };
        static constexpr const char* kBkKeys[] = { "auto", "d3d12", "vulkan" };
        int bkIdx = 0;
        const auto curBk = cfg->OpenNrRrBackend.value_or_default();
        for (int i = 0; i < 3; ++i)
            if (_stricmp(curBk.c_str(), kBkKeys[i]) == 0)
                bkIdx = i;
        if (PunkWidgets::ComboRow("Backend de ejecución", &bkIdx, kBkLabels, 3, 180.0f, false,
                                  "Interfaz gráfica usada por OpenRR para ejecutar los shaders de reconstrucción."))
        {
            cfg->OpenNrRrBackend = kBkKeys[bkIdx];
            if (state.currentFeature != nullptr && state.currentFeature->GetUpscalerType() == Upscaler::OpenNrRr)
            {
                state.newBackend = Upscaler::OpenNrRr;
                MarkAllBackendsChanged();
                PunkWidgets::ShowToast(std::string("OpenRR backend → ") + kBkLabels[bkIdx]);
            }
            MarkDirty();
        }

        if (ImGui::CollapsingHeader("Guías y máscaras OpenRR"))
        {
            bool mDis = cfg->OpenNrRrUseDisocclusionMask.value_or_default();
            if (PunkWidgets::ToggleRow("Máscara de desoclusión", &mDis))
            {
                cfg->OpenNrRrUseDisocclusionMask = mDis;
                MarkDirty();
            }
            bool mSss = cfg->OpenNrRrUseSssGuide.value_or_default();
            if (PunkWidgets::ToggleRow("Guía SSS (Subsurface)", &mSss))
            {
                cfg->OpenNrRrUseSssGuide = mSss;
                MarkDirty();
            }
            bool mResp = cfg->OpenNrRrUseResponsivityMask.value_or_default();
            if (PunkWidgets::ToggleRow("Máscara de responsividad", &mResp))
            {
                cfg->OpenNrRrUseResponsivityMask = mResp;
                MarkDirty();
            }
            bool mRefl = cfg->OpenNrRrUseReflectionMotionVectors.value_or_default();
            if (PunkWidgets::ToggleRow("Motion vectors de reflejos", &mRefl))
            {
                cfg->OpenNrRrUseReflectionMotionVectors = mRefl;
                MarkDirty();
            }
        }
    };

    auto renderFsrRrControls = [&](bool withSectionHeader)
    {
        if (withSectionHeader)
            PunkWidgets::SectionHeader("FSR Ray Regeneration 1.2 / Denoiser");

        PunkWidgets::PopDimIfCleanView();
        float disoc = cfg->FfxDenoiserDisocThreshold.value_or_default();
        if (PunkWidgets::SliderFloatRow("Umbral de desoclusión", &disoc, 0.001f, 0.5f, 0.10f, "%.3f", true))
        {
            cfg->FfxDenoiserDisocThreshold = disoc;
            MarkDirty();
        }
        float biasStr = cfg->FfxDenoiserBiasMaskStrength.value_or_default();
        if (PunkWidgets::SliderFloatRow("Fuerza de Bias Mask", &biasStr, 0.0f, 2.0f, 1.0f, "%.2f", true))
        {
            cfg->FfxDenoiserBiasMaskStrength = biasStr;
            MarkDirty();
        }
        float stabBias = cfg->FfxDenoiserStabilityBias.value_or_default();
        if (PunkWidgets::SliderFloatRow("Sesgo de estabilidad", &stabBias, 0.0f, 1.0f, 0.5f, "%.2f", true))
        {
            cfg->FfxDenoiserStabilityBias = stabBias;
            MarkDirty();
        }
        PunkWidgets::PushDimIfCleanView();

        bool amdDef = cfg->FfxDenoiserUseAmdDefaults.value_or_default();
        if (PunkWidgets::ToggleRow("Usar valores AMD por defecto", &amdDef))
        {
            cfg->FfxDenoiserUseAmdDefaults = amdDef;
            MarkDirty();
        }
        if (ImGui::Button("Restablecer valores FSR-RR"))
        {
            const bool needRebuild = cfg->ResetFfxDenoiserSettings();
            if (needRebuild)
                MarkAllBackendsChanged();
            MarkDirty();
            PunkWidgets::ShowToast("Valores FSR-RR restablecidos");
        }
    };

    // --- Controles contextuales: en Automático solo expande el motor primario ---
    if (g_pendingRrEngineIdx == 0)
    {
        const bool fsrRrIsLive = (state.currentFeature != nullptr &&
                                  state.currentFeature->GetUpscalerType() == Upscaler::FSR_RR);
        const bool openRrPrimary = !fsrRrIsLive && OpenNrRr::Reason().empty();
        if (openRrPrimary)
        {
            renderOpenRrControls(true);
            ImGui::Spacing();
            if (ImGui::CollapsingHeader("Respaldo automático: FSR Ray Regeneration 1.2"))
                renderFsrRrControls(false);
        }
        else
        {
            renderFsrRrControls(true);
            ImGui::Spacing();
            if (ImGui::CollapsingHeader("Respaldo automático: OpenRR (D3D12 / Vulkan)"))
                renderOpenRrControls(false);
        }
    }
    else if (g_pendingRrEngineIdx == 1)
    {
        renderOpenRrControls(true);
    }
    else if (g_pendingRrEngineIdx == 2 || g_pendingRrEngineIdx == 3)
    {
        renderFsrRrControls(true);
    }

    // --- Controles contextuales: WrongGPU RR (Model F) ---
    if (g_pendingRrEngineIdx == 4)
    {
        PunkWidgets::SectionHeader("WrongGPU RR (Model F · C-ABI sin ventana flotante)");
        const auto mp = WrongGpuRrBridge::ModelPath();
        PunkWidgets::KeyValueRow("Modelo (model.wgcm)", mp.empty() ? "Detección automática" : wstring_to_string(mp.wstring()).c_str(),
                                 &pal.textSec);
        if (ImGui::Button("Inicializar puente WrongGPU"))
        {
            const bool ok = WrongGpuRrBridge::EnsureLoaded();
            PunkWidgets::ShowToast(ok ? "WrongGPU RR listo (Model F)" : WrongGpuRrBridge::StatusText(), !ok);
        }
        // Render any plugin-provided WrongGPU settings inline inside this tab (never floating)
        PluginApi::DrawCustomCards(1.0f, nullptr);
    }

    // --- Controles contextuales: DLSS-D Nativo ---
    if (g_pendingRrEngineIdx == 5)
    {
        PunkWidgets::SectionHeader("DLSS-D Nativo (nvngx_dlssd.dll)");
        bool ovP = cfg->DLSSDRenderPresetOverride.value_or_default();
        if (PunkWidgets::ToggleRow("Sobrescribir preset DLSS-D", &ovP))
        {
            cfg->DLSSDRenderPresetOverride = ovP;
            MarkDirty();
        }
        if (ovP)
        {
            static constexpr const char* kPresets[] = { "Default", "A", "B", "C", "D", "E", "F" };
            int pIdx = std::clamp(static_cast<int>(cfg->DLSSDRenderPresetForAll.value_or_default()), 0, 6);
            if (PunkWidgets::ComboRow("Preset global DLSS-D", &pIdx, kPresets, 7, 160.0f, false,
                                      "Fuerza el perfil interno del modelo transformer/CNN en nvngx_dlssd.dll."))
            {
                cfg->DLSSDRenderPresetForAll = static_cast<uint32_t>(pIdx);
                MarkDirty();
            }
        }
    }

    PunkWidgets::PopDimIfCleanView();
}

// ============================================================================
// PESTAÑA 5: NEURAL (AMD NEURAL RENDERING)
// ============================================================================
void RenderTabNeural(float /*menuResScale*/)
{
    const auto& pal = PunkTheme::Current();
    auto* cfg = Config::Instance();
    auto& state = State::Instance();

    if (!g_diskCache.scanned)
        RefreshDiskAvailabilityCache();

    PunkWidgets::PushDimIfCleanView();

    const auto activeKind = DlssNr::Backend::ActiveKindFromConfig();
    const bool nrOn = cfg->DlssNrEnabled.value_or_default();
    const float nrMs = DlssNr::AmdBridge::NeuralMsLast();
    const bool danielRefusedD3d12 =
        (activeKind == DlssNr::Backend::Kind::Daniel) && AmdPreSr::NrRefusedOnHostD3d12();

    auto kindShortName = [](DlssNr::Backend::Kind k) -> const char*
    {
        switch (k)
        {
        case DlssNr::Backend::Kind::Lmxxf:
            return "lmxxf";
        case DlssNr::Backend::Kind::Mochizuki:
            return "Mochizuki";
        case DlssNr::Backend::Kind::Daniel:
            return "danielblnc";
        case DlssNr::Backend::Kind::Off:
        default:
            return "Apagado";
        }
    };

    char nrChip[80];
    ImVec4 nrDot = pal.statusOff;
    bool nrHighlight = false;
    if (activeKind == DlssNr::Backend::Kind::Off)
    {
        std::snprintf(nrChip, sizeof(nrChip), "Runtime apagado");
    }
    else if (danielRefusedD3d12)
    {
        std::snprintf(nrChip, sizeof(nrChip), "Bloqueado (D3D12 FG)");
        nrDot = pal.statusWarn;
        nrHighlight = true;
    }
    else if (!nrOn)
    {
        std::snprintf(nrChip, sizeof(nrChip), "Apagado · %s", kindShortName(activeKind));
    }
    else if (nrMs > 0.01f)
    {
        std::snprintf(nrChip, sizeof(nrChip), "ON · %s · %.2f ms", kindShortName(activeKind), nrMs);
        nrDot = pal.statusOk;
        nrHighlight = true;
    }
    else
    {
        std::snprintf(nrChip, sizeof(nrChip), "En espera · %s", kindShortName(activeKind));
        nrDot = pal.statusWarn;
    }
    PunkWidgets::SectionHeaderWithChip("AMD Neural Rendering", nrChip, nrDot, nrHighlight,
                                       "Estado real del motor Neural Rendering en esta sesión.");

    // Tarjeta de estado en vivo real (ruta efectiva + telemetría del runtime)
    const bool hasActiveFeature = (state.currentFeature != nullptr);
    const bool afterRrSelected = cfg->DlssNrApplyAfterRR.value_or_default();
    {
        std::string routeStr = "Inactivo";
        if (activeKind == DlssNr::Backend::Kind::Daniel)
        {
            if (!hasActiveFeature && cfg->DlssNrPresent.value_or_default())
                routeStr = "Final Image (Present · sin escalador)";
            else if (afterRrSelected)
                routeStr = "After-RR (después del escalador / OpenRR)";
            else
                routeStr = "Pre-SR (antes del escalador)";
        }
        else if (activeKind == DlssNr::Backend::Kind::Mochizuki)
        {
            const auto pl = DlssNr::Backend::MochizukiPlacementNow();
            routeStr = (pl == DlssNr::Backend::MochizukiPlace::AfterSr)   ? "After-SR (después del escalador)"
                       : (pl == DlssNr::Backend::MochizukiPlace::Present) ? "Present (cuadro terminado)"
                                                                          : "Pre-SR (antes del escalador)";
        }
        else if (activeKind == DlssNr::Backend::Kind::Lmxxf)
        {
            routeStr = "Pre-SR (antes del escalador · no corre con RR)";
        }

        if (ImGui::BeginChild("##NrLiveStatusBox", ImVec2(0.0f, 0.0f),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY))
        {
            PunkWidgets::KeyValueRow("Ruta efectiva", routeStr.c_str(), nrOn ? &pal.statusOk : &pal.textSec);
            const std::string stNote = DlssNr::AmdBridge::StandDownNote();
            const std::string rtSt = DlssNr::AmdBridge::Status();
            if (!stNote.empty())
                PunkWidgets::KeyValueRow("Watchdog NR", stNote.c_str(), &pal.statusWarn);
            else if (!rtSt.empty())
                PunkWidgets::KeyValueRow("Estado runtime", rtSt.c_str(), &pal.textSec);
            if (nrOn && nrMs > 0.01f)
            {
                char msBuf[64];
                std::snprintf(msBuf, sizeof(msBuf), "%.2f ms/cuadro (%.0f FPS teóricos solo NR)", nrMs, 1000.0f / nrMs);
                PunkWidgets::KeyValueRow("Coste GPU NR", msBuf, &pal.accentText);
            }
        }
        ImGui::EndChild();
        ImGui::Spacing();
    }

    bool nrToggle = nrOn;
    const bool lockEnableOn = (activeKind == DlssNr::Backend::Kind::Off) && !nrToggle;
    if (PunkWidgets::ToggleRow(
            "Activar Neural Rendering", &nrToggle, lockEnableOn,
            lockEnableOn
                ? "El runtime Neural está en Apagado en esta sesión. Elige un runtime abajo, guarda y reinicia."
                : "Activa o desactiva Neural Rendering al instante. Pulsa Guardar arriba para conservar el cambio al reiniciar."))
    {
        cfg->DlssNrEnabled = nrToggle;
        if (!nrToggle)
            DlssNr::AmdBridge::InvalidateHistory();
        MarkDirty();
        PunkWidgets::ShowToast(nrToggle ? "Neural Rendering activado" : "Neural Rendering desactivado · Pulsa Guardar");
    }

    const bool nh090 = g_diskCache.neuralHubSupportsNativeD3d12Nr;
    const std::string danielLabel =
        !g_diskCache.neuralHubBuildVer.empty() ? ("danielblnc " + g_diskCache.neuralHubBuildVer) : std::string("danielblnc 0.9.0");
    const std::string danielTip =
        nh090 ? "Runtime NeuralHub 0.9.0 (100% D3D12 en RX 9000): DLSS 5 NR (CC/HT, Fast/Reference) + convive con OpenRR y DLSS-FG."
              : "Runtime NeuralHub 0.8.0 (D3D12/HIP en RX 9000).";
    const char* kNrBackends[] = { "lmxxf (RDNA 4)", "Mochizuki 0.0.9", danielLabel.c_str(), "Apagado" };
    const char* kNrBadges[] = { "gfx1200", "ACO /MT", nh090 ? "D3D12 · 0.9.0" : "NeuralHub", nullptr };
    const char* kNrTips[] = {
        "Runtime lmxxf 0.4.6.2 optimizado para RDNA 4 (gfx1200). Solo Pre-SR (no corre sobre Ray Reconstruction).",
        "Runtime Mochizuki 0.0.9 estático (/MT) con shaders ACO gfx12 y ejecución Pre-SR, After-SR o Present.",
        danielTip.c_str(),
        "Desactiva todos los runtimes de Neural Rendering (apaga NR ahora y no carga runtime al reiniciar)."
    };
    static constexpr const char* kNrKeys[] = { "lmxxf", "mochizuki", "daniel", "off" };

    const auto curNr = cfg->NrBackend.value_or_default();
    const bool isAutoNr = curNr.empty() || _stricmp(curNr.c_str(), "auto") == 0;
    const auto selectedKind = isAutoNr ? activeKind : DlssNr::Backend::ParseKind(curNr);
    int nrIdx = 2;
    switch (selectedKind)
    {
    case DlssNr::Backend::Kind::Lmxxf:
        nrIdx = 0;
        break;
    case DlssNr::Backend::Kind::Mochizuki:
        nrIdx = 1;
        break;
    case DlssNr::Backend::Kind::Daniel:
        nrIdx = 2;
        break;
    case DlssNr::Backend::Kind::Off:
        nrIdx = 3;
        break;
    }

    {
        std::array<PunkWidgets::RichComboItem, 4> nrItems {};
        for (int i = 0; i < 4; ++i)
            nrItems[i] = { kNrBackends[i], kNrBadges[i], kNrTips[i], g_diskCache.nrRuntimes[i] };

        if (PunkWidgets::RichComboRow("Runtime Neural", &nrIdx, nrItems.data(), 4, 240.0f, false,
                                      "Motor de Neural Rendering a cargar. Requiere guardar y reiniciar.", true, true))
        {
            cfg->NrBackend = kNrKeys[nrIdx];
            if (nrIdx == 3)
            {
                cfg->DlssNrEnabled = false;
                DlssNr::AmdBridge::InvalidateHistory();
                MarkDirty(true);
                PunkWidgets::ShowToast("Neural Rendering apagado · Guarda y reinicia", true);
            }
            else
            {
                MarkDirty(true);
                PunkWidgets::ShowToast(std::string("Runtime Neural → ") + kNrBackends[nrIdx] + " · Guarda y reinicia",
                                       true);
            }
        }
    }

    if (selectedKind != activeKind)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.statusWarn);
        ImGui::TextWrapped("En esta sesión sigue cargado %s. Pulsa Guardar y reinicia el juego para cambiar a %s.",
                           kindShortName(activeKind), kNrBackends[nrIdx]);
        ImGui::PopStyleColor();
    }

    if (activeKind == DlssNr::Backend::Kind::Off)
    {
        PunkWidgets::PopDimIfCleanView();
        return;
    }

    // Helper: slider con commit al soltar para parámetros que reconstruyen el modelo / reinician historial.
    // Usa g_nrPendingSliders (limpiado en Revertir / presets / al perder foco) para no dejar estado huérfano.
    auto deferredFloatRow = [&](const char* label, CustomOptional<float>& opt, float lo, float hi, float defVal,
                                const char* fmt, const char* tip, float scaleMul = 1.0f) -> bool
    {
        const ImGuiID id = ImGui::GetID(label);
        auto it = g_nrPendingSliders.find(id);
        float val = (it != g_nrPendingSliders.end()) ? it->second : (opt.value_or_default() * scaleMul);
        const bool dragged = PunkWidgets::SliderFloatRow(label, &val, lo, hi, defVal, fmt, true, false, tip);
        const bool active = ImGui::IsItemActive();
        const bool deactivated = ImGui::IsItemDeactivatedAfterEdit();
        if (active)
        {
            if (dragged)
                g_nrPendingSliders[id] = val;
            return false;
        }
        const bool instantCommit = dragged && !active;
        if (deactivated || instantCommit)
        {
            auto c = g_nrPendingSliders.find(id);
            const float committed = (instantCommit || c == g_nrPendingSliders.end()) ? val : c->second;
            g_nrPendingSliders.erase(id);
            opt = std::clamp(committed, lo, hi) / scaleMul;
            MarkDirty();
            return true;
        }
        g_nrPendingSliders.erase(id);
        return false;
    };

    // ========================================================================
    // BACKEND 1: danielblnc 0.9.0 (NeuralHub D3D12 nrdx — 100% controles reales)
    // ========================================================================
    if (activeKind == DlssNr::Backend::Kind::Daniel)
    {
        if (danielRefusedD3d12)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.statusWarn);
            ImGui::TextWrapped("danielblnc NR está desactivado en este host antiguo (D3D12 FG). Con NeuralHub 0.9.0 "
                               "ambos conviven en D3D12.");
            ImGui::PopStyleColor();
        }

        PunkWidgets::SectionHeader("Modelo y rendimiento (danielblnc 0.9.0 nrdx)");

        if (nh090)
        {
            static constexpr const char* kNrModelLabels[] = { "CC (Rápido · 310.9.16+)", "HT (Clásico)" };
            static constexpr const char* kNrModelKeys[] = { "CC", "HT" };
            const auto curModel = cfg->DanielNrModel.value_or_default();
            int modelIdx = (_stricmp(curModel.c_str(), "HT") == 0) ? 1 : 0;
            if (PunkWidgets::ComboRow(
                    "Modelo DLSS-NR", &modelIdx, kNrModelLabels, 2, 240.0f, false,
                    "CC es 40–80% más rápido que HT (requiere nvngx_dlssnr.dll 310.9.16+; fallback automático a HT)."))
            {
                cfg->DanielNrModel = kNrModelKeys[modelIdx];
                DlssNr::AmdBridge::InvalidateHistory();
                MarkDirty();
                PunkWidgets::ShowToast(std::string("Modelo DLSS-NR → ") + kNrModelKeys[modelIdx]);
            }
        }

        // Modo aritmético nrdx (Fast=0 -> wantQuality=1 en AmdPreSr.cpp:2601; Reference=1 -> wantQuality=0)
        {
            static constexpr const char* kQualLabels[] = { "Fast (Rec. RDNA 4 · +13% vel.)", "Reference (NVIDIA)" };
            int qualIdx = std::clamp(cfg->AmdQuality.value_or_default(), 0, 1);
            if (PunkWidgets::ComboRow(
                    "Modo aritmético nrdx", &qualIdx, kQualLabels, 2, 240.0f, false,
                    "Fast usa aritmética optimizada para RX 9000 (~13% menos coste GPU con diferencia visual mínima). "
                    "Reconstruye nrdx al instante."))
            {
                cfg->AmdQuality = qualIdx;
                DlssNr::AmdBridge::InvalidateHistory();
                MarkDirty();
                PunkWidgets::ShowToast(qualIdx == 0 ? "nrdx → Fast (RDNA 4)" : "nrdx → Reference");
            }
        }

        {
            static constexpr const char* kPlaceLabels[] = { "Antes del escalado (Pre-SR)",
                                                            "Después del cuadro (After-RR)" };
            int placeIdx = afterRrSelected ? 1 : 0;
            if (PunkWidgets::ComboRow(
                    "Punto de ejecución", &placeIdx, kPlaceLabels, 2, 240.0f, false,
                    "Pre-SR corre a resolución interna antes del escalador. After-RR corre tras OpenRR/escalador "
                    "conservando el detalle reconstruido (usa la escala NR de abajo para bajar ms)."))
            {
                cfg->DlssNrApplyAfterRR = (placeIdx != 0);
                DlssNr::AmdBridge::InvalidateHistory();
                MarkDirty();
                PunkWidgets::ShowToast(placeIdx == 0 ? "NR → Pre-SR" : "NR → After-RR");
            }
        }

        // Escala NR activa (ligada a After-RR WorkingScale o Pre-SR AmdNrScale) + presets rápidos 75% / 85% / 100%
        {
            auto& activeScaleOpt = afterRrSelected ? cfg->DlssNrRRWorkingScale : cfg->AmdNrScale;
            const char* scaleLbl = afterRrSelected ? "Escala NR After-RR (% de salida)"
                                                   : "Escala NR Pre-SR (% de render)";
            const char* scaleTip =
                afterRrSelected
                    ? "Resolución a la que corre la red tras OpenRR/escalado. En 1080p, 75–85% recorta el coste "
                      "de NR notablemente manteniendo la base nítida de OpenRR. Aplica al soltar."
                    : "Resolución a la que corre la red antes del escalador. Aplica al soltar.";
            if (deferredFloatRow(scaleLbl, activeScaleOpt, 25.0f, 100.0f, 100.0f, "%.0f%%", scaleTip, 100.0f))
                DlssNr::AmdBridge::InvalidateHistory();

            const float curPct = activeScaleOpt.value_or_default() * 100.0f;
            static constexpr const char* kScalePresets[] = { "75% (Rápido)", "85% (Equil.)", "100% (Nativo)" };
            static constexpr float kScaleVals[] = { 0.75f, 0.85f, 1.00f };
            int spIdx = (std::fabs(curPct - 75.0f) < 1.5f)   ? 0
                        : (std::fabs(curPct - 85.0f) < 1.5f) ? 1
                        : (std::fabs(curPct - 100.0f) < 1.5f) ? 2
                                                              : -1;
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
            ImGui::TextUnformatted("Presets rápidos de escala NR");
            ImGui::PopStyleColor();
            SameLineRight(CalcSegmentedWidth(kScalePresets, 3));
            if (PunkWidgets::Segmented("##NrScalePresets", &spIdx, kScalePresets, 3))
            {
                g_nrPendingSliders.clear();
                activeScaleOpt = kScaleVals[spIdx];
                DlssNr::AmdBridge::InvalidateHistory();
                MarkDirty();
                PunkWidgets::ShowToast(std::string("Escala NR → ") + kScalePresets[spIdx]);
            }
        }

        // Modo Final Image: solo visible cuando NO hay escalador / RR activo
        if (!hasActiveFeature)
        {
            bool finalImg = cfg->DlssNrPresent.value_or_default();
            if (PunkWidgets::ToggleRow(
                    "Modo Final Image (en Present)", &finalImg, false,
                    "Ejecuta Neural Rendering directamente en Present cuando el juego no usa escalado. Requiere reiniciar.",
                    true))
            {
                cfg->DlssNrPresent = finalImg;
                MarkDirty(true);
            }
        }

        // --- Imagen y Estabilidad (controles reales que nrdx 0.9.0 lee en NrdxEvalDesc) ---
        PunkWidgets::SectionHeader("Imagen y estabilidad (danielblnc 0.9.0)");

        if (deferredFloatRow("Intensidad del efecto", cfg->AmdEffectStrength, 0.0f, 200.0f, 100.0f, "%.0f%%",
                             "Cuánto del resultado neuronal se aplica (100% = estándar). Commit al soltar.", 100.0f))
        {
            DlssNr::AmdBridge::InvalidateHistory();
        }

        {
            static constexpr const char* kStyles[] = { "Standard", "Natural", "Cinematic" };
            int styleIdx = std::clamp(cfg->AmdStyle.value_or_default(), 0, 2);
            if (PunkWidgets::ComboRow("Estilo", &styleIdx, kStyles, 3, 200.0f, false,
                                      "Perfil visual pedido a la red neuronal. Reinicia historial al cambiar."))
            {
                cfg->AmdStyle = styleIdx;
                DlssNr::AmdBridge::InvalidateHistory();
                MarkDirty();
            }
        }

        if (deferredFloatRow("Iluminación neural", cfg->AmdNeuralLightingStrength, 0.0f, 1.0f, 0.50f, "%.2f",
                             "Fuerza del ajuste de iluminación neural (ev.tone). Commit al soltar."))
            DlssNr::AmdBridge::InvalidateHistory();

        if (deferredFloatRow("Estructura local", cfg->DlssNrLocalStructure, 0.0f, 2.0f, 1.00f, "%.2f",
                             "Detalle estructural de escena y materiales (ev.structure). Commit al soltar."))
            DlssNr::AmdBridge::InvalidateHistory();

        // DlssNrSkinStructure: -1.0f (default) = sigue Estructura local; >= 0.0f = valor independiente
        {
            bool indepSkin = cfg->DlssNrSkinStructure.value_or_default() >= 0.0f;
            if (PunkWidgets::ToggleRow("Estructura de personajes independiente", &indepSkin, false,
                                       "Apagado (default -1): los personajes siguen Estructura local. Encendido: "
                                       "controla el detalle de piel/personajes por separado."))
            {
                cfg->DlssNrSkinStructure = indepSkin ? cfg->DlssNrLocalStructure.value_or_default() : -1.0f;
                g_nrPendingSliders.clear();
                DlssNr::AmdBridge::InvalidateHistory();
                MarkDirty();
            }
            if (indepSkin)
            {
                if (deferredFloatRow("Estructura personajes", cfg->DlssNrSkinStructure, 0.0f, 2.0f, 1.00f, "%.2f",
                                     "Detalle estructural aplicado a piel y personajes (ev.skin). Commit al soltar."))
                    DlssNr::AmdBridge::InvalidateHistory();
            }
        }

        {
            bool noTemporal = cfg->AmdEveryFrame.value_or_default();
            if (PunkWidgets::ToggleRow("Desactivar historial temporal", &noTemporal, false,
                                       "Apagado (rec.): acumula historial para evitar parpadeo. Encendido: evalúa cada "
                                       "cuadro solo (menos ghosting, más shimmer)."))
            {
                cfg->AmdEveryFrame = noTemporal;
                DlssNr::AmdBridge::InvalidateHistory();
                MarkDirty();
            }
        }

        {
            static constexpr const char* kEncLabels[] = { "Linear (predeterminado)", "sRGB", "Gamma 2.2" };
            const int storedEnc = cfg->AmdEncoding.value_or_default();
            int encIdx = (storedEnc == 0 ? 1 : std::clamp(storedEnc, 1, 3)) - 1;
            if (PunkWidgets::ComboRow("Codificación de entrada", &encIdx, kEncLabels, 3, 210.0f, false,
                                      "Linear entrega el cuadro tal cual. sRGB / Gamma 2.2 decodifican antes de la red."))
            {
                cfg->AmdEncoding = encIdx + 1;
                DlssNr::AmdBridge::InvalidateHistory();
                MarkDirty();
            }
        }

        // --- Controles solo Pre-SR (verificados en AmdBridge.cpp:1426, 1459: se saltan con After-RR) ---
        PunkWidgets::SectionHeader("Post-procesado Pre-SR",
                                   afterRrSelected ? "Inactivo en After-RR" : "Activo en Pre-SR");
        if (afterRrSelected)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textMut);
            ImGui::TextWrapped("Estabilizador residual y Composición RenoDX solo corren en modo Pre-SR "
                               "(AmdBridge los omite en After-RR para cero coste extra).");
            ImGui::PopStyleColor();
        }
        ImGui::BeginDisabled(afterRrSelected);
        {
            float stab = cfg->AmdStabilizerStrength.value_or_default();
            if (PunkWidgets::SliderFloatRow("Estabilizador residual", &stab, 0.0f, 1.0f, 0.0f, "%.2f", true, false,
                                            "Suaviza micro-parpadeo del efecto a lo largo de los motion vectors (0 = apagado, 0 ms)."))
            {
                cfg->AmdStabilizerStrength = stab;
                MarkDirty();
            }
            if (stab > 0.0f)
            {
                float stabThr = cfg->AmdStabilizerThreshold.value_or_default();
                if (PunkWidgets::SliderFloatRow("Umbral estabilizador", &stabThr, 0.5f, 8.0f, 2.0f, "%.1f / 255",
                                                true))
                {
                    cfg->AmdStabilizerThreshold = stabThr;
                    MarkDirty();
                }
            }
        }
        if (ImGui::CollapsingHeader("Composición RenoDX (solo Pre-SR)"))
        {
            bool renoOn = cfg->DlssNrRenoComposition.value_or_default();
            if (PunkWidgets::ToggleRow("Activar composición RenoDX", &renoOn, false,
                                       "Reaplica el cambio neuronal como ganancia acotada conservando luces HDR y negros."))
            {
                cfg->DlssNrRenoComposition = renoOn;
                MarkDirty();
            }
            ImGui::BeginDisabled(!renoOn);
            float guard = cfg->DlssNrRenoGuard.value_or_default();
            if (PunkWidgets::SliderFloatRow("Límite de altas luces", &guard, 1.0f, 8.0f, 2.0f, "%.1f×", true))
            {
                cfg->DlssNrRenoGuard = guard;
                MarkDirty();
            }
            float rCol = cfg->DlssNrRenoColour.value_or_default();
            if (PunkWidgets::SliderFloatRow("Color de composición", &rCol, 0.0f, 1.0f, 1.0f, "%.2f", true))
            {
                cfg->DlssNrRenoColour = rCol;
                MarkDirty();
            }
            float rClamp = cfg->DlssNrRenoChromaClamp.value_or_default();
            if (PunkWidgets::SliderFloatRow("Límite cromático", &rClamp, 0.25f, 2.0f, 1.0f, "%.2f stops", true))
            {
                cfg->DlssNrRenoChromaClamp = rClamp;
                MarkDirty();
            }
            bool ped = cfg->DlssNrRenoPedestal.value_or_default();
            if (PunkWidgets::ToggleRow("Eliminar elevación de negros", &ped))
            {
                cfg->DlssNrRenoPedestal = ped;
                MarkDirty();
            }
            ImGui::EndDisabled();
        }
        ImGui::EndDisabled();

        // --- Colapsables opcionales reales ---
        if (ImGui::CollapsingHeader("Filtro de apariencia y tonemap (opcional)"))
        {
            bool lookOn = cfg->AmdLookEnabled.value_or_default();
            if (PunkWidgets::ToggleRow("Activar filtro de apariencia", &lookOn, false,
                                       "Pase post-NR de detalle de materiales, piel y tonemap."))
            {
                cfg->AmdLookEnabled = lookOn;
                MarkDirty();
            }
            ImGui::BeginDisabled(!lookOn);
            auto lookSlider = [&](const char* lbl, CustomOptional<float>& opt, float lo, float hi, float def)
            {
                float v = opt.value_or_default();
                if (PunkWidgets::SliderFloatRow(lbl, &v, lo, hi, def, "%.2f", true))
                {
                    opt = v;
                    MarkDirty();
                }
            };
            lookSlider("Mezcla del filtro", cfg->AmdLookMix, 0.0f, 1.0f, 1.0f);
            lookSlider("Detalle de materiales", cfg->AmdLookMaterialDetail, 0.0f, 2.0f, 1.15f);
            lookSlider("Definición de formas", cfg->AmdLookShapeDefinition, 0.0f, 2.0f, 1.20f);
            lookSlider("Iluminación local", cfg->AmdLookLocalLighting, 0.0f, 2.0f, 1.15f);
            lookSlider("Microestructura de piel", cfg->AmdLookSkinDetail, 0.0f, 2.0f, 1.10f);
            lookSlider("Suavidad brillos en piel", cfg->AmdLookSkinSoftness, 0.0f, 1.0f, 0.49f);
            lookSlider("Reducción especular / plástico", cfg->AmdLookSpecularControl, 0.0f, 1.0f, 0.58f);
            lookSlider("Compresión altas luces", cfg->AmdLookHighlightRollOff, 0.0f, 1.0f, 0.90f);
            lookSlider("Separación de color", cfg->AmdLookColourSeparation, 0.0f, 1.0f, 0.0f);
            lookSlider("Sombras de contacto", cfg->AmdLookShadowDepth, 0.0f, 1.0f, 0.20f);
            lookSlider("Protección anti-halo", cfg->AmdLookAntiHalo, 0.0f, 1.0f, 0.90f);
            lookSlider("Protección áreas planas", cfg->AmdLookFlatAreaProtection, 0.0f, 1.0f, 0.0f);
            bool dSkin = cfg->AmdLookDetectSkin.value_or_default();
            if (PunkWidgets::ToggleRow("Máscara automática de piel", &dSkin))
            {
                cfg->AmdLookDetectSkin = dSkin;
                MarkDirty();
            }
            lookSlider("Fuerza tonemap", cfg->AmdLookTone, 0.0f, 1.0f, 0.0f);
            lookSlider("Exposición (EV)", cfg->AmdLookExposureEV, -3.0f, 3.0f, 0.0f);
            lookSlider("Contraste", cfg->AmdLookContrast, 0.5f, 1.5f, 1.0f);
            lookSlider("Saturación", cfg->AmdLookSaturation, 0.0f, 2.0f, 1.0f);
            lookSlider("Compresión de brillos", cfg->AmdLookHighlightCompression, 0.0f, 1.0f, 0.0f);
            static constexpr const char* kInspectLbls[] = { "Imagen final", "Máscara de piel", "Residual material",
                                                            "Iluminación local" };
            int inspIdx = std::clamp(static_cast<int>(cfg->AmdLookInspect.value_or_default()), 0, 3);
            if (PunkWidgets::ComboRow("Inspección visual", &inspIdx, kInspectLbls, 4, 200.0f))
            {
                cfg->AmdLookInspect = static_cast<uint32_t>(inspIdx);
                MarkDirty();
            }
            ImGui::EndDisabled();

            // Restablece SOLO los parámetros AmdLook* (corrigiendo el bug upstream que pisaba After-RR y Escala NR)
            if (ImGui::Button("Restablecer solo apariencia"))
            {
                cfg->AmdLookEnabled = false;
                cfg->AmdLookMix = 1.0f;
                cfg->AmdLookMaterialDetail = 1.15f;
                cfg->AmdLookShapeDefinition = 1.2f;
                cfg->AmdLookLocalLighting = 1.15f;
                cfg->AmdLookSkinDetail = 1.1f;
                cfg->AmdLookSkinSoftness = 0.486f;
                cfg->AmdLookDetectSkin = true;
                cfg->AmdLookSpecularControl = 0.58f;
                cfg->AmdLookHighlightRollOff = 0.9f;
                cfg->AmdLookColourSeparation = 0.0f;
                cfg->AmdLookShadowDepth = 0.2f;
                cfg->AmdLookAntiHalo = 0.901f;
                cfg->AmdLookFlatAreaProtection = 0.0f;
                cfg->AmdLookInspect = 0u;
                cfg->AmdLookTone = 0.0f;
                cfg->AmdLookExposureEV = 0.0f;
                cfg->AmdLookContrast = 1.0f;
                cfg->AmdLookSaturation = 1.0f;
                cfg->AmdLookHighlightCompression = 0.0f;
                MarkDirty();
                PunkWidgets::ShowToast("Filtro de apariencia restablecido (NR principal intacto)");
            }
        }

        if (ImGui::CollapsingHeader("Resolución dinámica NR (experimental)"))
        {
            bool dynOn = cfg->AmdDynamicScale.value_or_default();
            if (PunkWidgets::ToggleRow("Activar resolución dinámica NR", &dynOn, false,
                                       "Reduce la escala NR en pasos (85/70/55/40%) si los FPS caen bajo el objetivo "
                                       "(máx. 8 cambios por sesión para evitar crecimiento de VRAM)."))
            {
                cfg->AmdDynamicScale = dynOn;
                MarkDirty();
            }
            if (dynOn)
            {
                int targetFps = std::clamp(cfg->AmdDynamicTargetFps.value_or_default(), 30, 240);
                if (PunkWidgets::SliderIntRow("FPS base objetivo", &targetFps, 30, 240, 60, "%d FPS"))
                {
                    cfg->AmdDynamicTargetFps = targetFps;
                    MarkDirty();
                }
                const auto dynSt = DlssNr::AmdBridge::DynamicStatus();
                if (!dynSt.empty())
                    PunkWidgets::KeyValueRow("Estado dinámico", dynSt.c_str(), &pal.textSec);
            }
        }
    }
    // ========================================================================
    // BACKEND 2: Mochizuki 0.0.9-component (controles base reales + espejados en LmxxfBackend.cpp:154-162)
    // ========================================================================
    else if (activeKind == DlssNr::Backend::Kind::Mochizuki)
    {
        PunkWidgets::SectionHeader("Mochizuki 0.0.9-component (ACO /MT)");

        const auto curMzPl = cfg->MochizukiPlacement.value_or_default();
        const bool mzIsBeforeSr =
            (_stricmp(curMzPl.c_str(), "after") != 0 && _stricmp(curMzPl.c_str(), "present") != 0) &&
            (DlssNr::Backend::MochizukiPlacementNow() == DlssNr::Backend::MochizukiPlace::BeforeSr);

        {
            static constexpr const char* kMzPlaces[] = { "Antes del escalador (Pre-SR)", "Después del escalador",
                                                         "En Present (imagen final)" };
            static constexpr const char* kMzKeys[] = { "before", "after", "present" };
            int plIdx = (_stricmp(curMzPl.c_str(), "after") == 0)     ? 1
                        : (_stricmp(curMzPl.c_str(), "present") == 0) ? 2
                                                                      : 0;
            if (PunkWidgets::ComboRow("Punto de ejecución", &plIdx, kMzPlaces, 3, 240.0f, false,
                                      "Ubicación de Mochizuki en el pipeline D3D12. Requiere guardar y reiniciar.",
                                      true))
            {
                cfg->MochizukiPlacement = kMzKeys[plIdx];
                MarkDirty(true);
            }
        }

        // 6 controles primarios espejados a los campos base de MochizukiNrControls (LmxxfBackend.cpp:157-162)
        PunkWidgets::SectionHeader("Imagen y estilo (Mochizuki)");
        {
            float mzInt = cfg->MochizukiRenoIntensity.value_or_default();
            if (PunkWidgets::SliderFloatRow("Intensidad del efecto", &mzInt, 0.0f, 2.0f, 1.0f, "%.2f", true, false,
                                            "Peso del cambio neuronal aplicado por Mochizuki (c.intensity)."))
            {
                cfg->MochizukiRenoIntensity = mzInt;
                MarkDirty();
            }

            static constexpr const char* kMzStyles[] = { "Standard", "Natural", "Cinematic" };
            int mzStyle = std::clamp(static_cast<int>(cfg->MochizukiRenoStyle.value_or_default()), 0, 2);
            if (PunkWidgets::ComboRow("Estilo", &mzStyle, kMzStyles, 3, 200.0f, false,
                                      "Perfil visual de la red (c.style). Natural y Cinematic usan Gradación de estilo."))
            {
                cfg->MochizukiRenoStyle = static_cast<uint32_t>(mzStyle);
                MarkDirty();
            }

            bool styleGrade = cfg->MochizukiStyleGrade.value_or_default();
            if (PunkWidgets::ToggleRow("Gradación de estilo (Style grade)", &styleGrade, mzStyle == 0,
                                       "Diferencia Natural y Cinematic como la DLL de NVIDIA (sin efecto en Standard)."))
            {
                cfg->MochizukiStyleGrade = styleGrade;
                MarkDirty();
            }

            float mzTone = cfg->MochizukiRenoLocalTone.value_or_default();
            if (PunkWidgets::SliderFloatRow("Tono local (iluminación)", &mzTone, 0.0f, 1.0f, 0.50f, "%.2f", true))
            {
                cfg->MochizukiRenoLocalTone = mzTone;
                MarkDirty();
            }
            float mzStruct = cfg->MochizukiRenoLocalStructure.value_or_default();
            if (PunkWidgets::SliderFloatRow("Estructura local", &mzStruct, 0.0f, 2.0f, 1.00f, "%.2f", true))
            {
                cfg->MochizukiRenoLocalStructure = mzStruct;
                MarkDirty();
            }
            bool mzAutoMask = cfg->MochizukiRenoAutoMask.value_or_default();
            if (PunkWidgets::ToggleRow("Máscara automática de piel", &mzAutoMask))
            {
                cfg->MochizukiRenoAutoMask = mzAutoMask;
                MarkDirty();
            }
            if (mzAutoMask)
            {
                float mzSkin = cfg->MochizukiRenoSkinStructure.value_or_default();
                if (PunkWidgets::SliderFloatRow("Estructura de piel", &mzSkin, 0.0f, 2.0f, 1.00f, "%.2f", true))
                {
                    cfg->MochizukiRenoSkinStructure = mzSkin;
                    MarkDirty();
                }
            }
        }

        PunkWidgets::SectionHeader("Temporal y rendimiento (Mochizuki)");
        {
            static constexpr const char* kFovLbls[] = { "Apagado", "Ligero (~80%)", "Medio (~70%)", "Fuerte (~48%)",
                                                        "Personalizado (INI)" };
            int fov = std::clamp(cfg->NrFoveation.value_or_default(), 0, 4);
            if (PunkWidgets::ComboRow("Foveated NR", &fov, kFovLbls, 5, 220.0f, !mzIsBeforeSr,
                                      mzIsBeforeSr
                                          ? "Resolución completa al centro y menor en bordes para acelerar la red (reconstruye)."
                                          : "Solo aplica en modo Antes del escalador (Pre-SR)."))
            {
                cfg->NrFoveation = fov;
                MarkDirty();
            }
        }

        bool mzTemp = cfg->MochizukiTemporal.has_value() ? cfg->MochizukiTemporal.value()
                                                         : cfg->LmxxfTemporal.value_or_default();
        if (PunkWidgets::ToggleRow("Historial temporal", &mzTemp))
        {
            cfg->MochizukiTemporal = mzTemp;
            MarkDirty();
        }
        if (mzTemp)
        {
            float hStr = cfg->MochizukiHistoryStrength.value_or_default();
            if (PunkWidgets::SliderFloatRow("Fuerza de historial", &hStr, 0.0f, 1.0f, 1.00f, "%.2f", true))
            {
                cfg->MochizukiHistoryStrength = hStr;
                MarkDirty();
            }
            bool jHist = cfg->MochizukiJitterHistory.value_or_default();
            if (PunkWidgets::ToggleRow("Historial alineado con jitter", &jHist, !mzIsBeforeSr,
                                       mzIsBeforeSr ? "Compensa el jitter de cámara antes del escalador."
                                                    : "Solo aplica en modo Antes del escalador (Pre-SR)."))
            {
                cfg->MochizukiJitterHistory = jHist;
                MarkDirty();
            }
        }

        bool hist16 = cfg->MochizukiHistoryPrecision.value_or_default() != 32;
        if (PunkWidgets::ToggleRow("Historial 16-bit (RGBA16F)", &hist16, false,
                                   "Mitad de VRAM frente a 32-bit. Reconstruye la red."))
        {
            cfg->MochizukiHistoryPrecision = hist16 ? 16u : 32u;
            MarkDirty();
        }

        ImGui::BeginDisabled(!mzIsBeforeSr);
        float mzStab = cfg->MochizukiStabilizerStrength.value_or_default();
        if (PunkWidgets::SliderFloatRow("Estabilizador residual", &mzStab, 0.0f, 1.0f, 0.0f, "%.2f", true, false,
                                        "Solo Pre-SR: suaviza micro-parpadeo del efecto (0 = apagado, 0 ms)."))
        {
            cfg->MochizukiStabilizerStrength = mzStab;
            MarkDirty();
        }
        if (mzStab > 0.0f)
        {
            float mzStabThr = cfg->MochizukiStabilizerThreshold.value_or_default();
            if (PunkWidgets::SliderFloatRow("Umbral estabilizador", &mzStabThr, 0.5f, 8.0f, 2.0f, "%.1f / 255", true))
            {
                cfg->MochizukiStabilizerThreshold = mzStabThr;
                MarkDirty();
            }
        }
        ImGui::EndDisabled();

        bool aco = cfg->MochizukiAco.value_or_default();
        if (PunkWidgets::ToggleRow("Código máquina ACO (RDNA 4)", &aco, false,
                                   "~20% más rápido en RX 9000. Requiere guardar y reiniciar.", true))
        {
            cfg->MochizukiAco = aco;
            MarkDirty(true);
        }

        {
            static constexpr const char* kDrsLbls[] = { "Auto", "Exact", "Always" };
            static constexpr const char* kDrsKeys[] = { "auto", "exact", "always" };
            const auto curDrs = cfg->MochizukiDynamicResolution.value_or_default();
            int drsIdx = (_stricmp(curDrs.c_str(), "exact") == 0)    ? 1
                         : (_stricmp(curDrs.c_str(), "always") == 0) ? 2
                                                                     : 0;
            if (PunkWidgets::ComboRow("Resolución dinámica", &drsIdx, kDrsLbls, 3, 180.0f))
            {
                cfg->MochizukiDynamicResolution = kDrsKeys[drsIdx];
                MarkDirty();
            }
        }

        if (ImGui::CollapsingHeader("Preprocesado y benchmark (Mochizuki)"))
        {
            bool prep = cfg->MochizukiPreprocess.value_or_default();
            if (PunkWidgets::ToggleRow("Activar preprocesado", &prep, false,
                                       "Ajusta exposición/curva vista por la red y la revierte tras la inferencia."))
            {
                cfg->MochizukiPreprocess = prep;
                MarkDirty();
            }
            ImGui::BeginDisabled(!prep);
            static constexpr const char* kPrepExp[] = { "Apagado", "Auto", "Fijo (solo bias)" };
            int pExp = std::clamp(static_cast<int>(cfg->MochizukiPreprocessExposure.value_or_default()), 0, 2);
            if (PunkWidgets::ComboRow("Exposición", &pExp, kPrepExp, 3, 190.0f))
            {
                cfg->MochizukiPreprocessExposure = static_cast<uint32_t>(pExp);
                MarkDirty();
            }
            deferredFloatRow("Bias exposición (EV)", cfg->MochizukiPreprocessBias, -3.0f, 3.0f, 0.0f, "%+.2f",
                             "Sesgo de exposición visto por la red. Commit al soltar.");
            static constexpr const char* kPrepCurves[] = { "Ninguna", "Neutral", "Reinhard", "Filmic", "GT", "ACES",
                                                           "AgX" };
            int pCurve = std::clamp(static_cast<int>(cfg->MochizukiPreprocessCurve.value_or_default()), 0, 6);
            if (PunkWidgets::ComboRow("Curva", &pCurve, kPrepCurves, 7, 170.0f))
            {
                cfg->MochizukiPreprocessCurve = static_cast<uint32_t>(pCurve);
                MarkDirty();
            }
            deferredFloatRow("Contraste", cfg->MochizukiPreprocessContrast, 0.5f, 2.0f, 1.0f, "%.2f",
                             "Contraste de preprocesado. Commit al soltar.");
            deferredFloatRow("Saturación", cfg->MochizukiPreprocessSaturation, 0.05f, 2.0f, 1.0f, "%.2f",
                             "Saturación de preprocesado. Commit al soltar.");
            bool pInv = cfg->MochizukiPreprocessInverse.value_or_default();
            if (PunkWidgets::ToggleRow("Inversa acotada (HDR)", &pInv))
            {
                cfg->MochizukiPreprocessInverse = pInv;
                MarkDirty();
            }
            ImGui::EndDisabled();

            bool netOnly = !cfg->MochizukiApplyModel.value_or_default();
            if (PunkWidgets::ToggleRow("Solo red (sin aplicar efecto · benchmark)", &netOnly, false,
                                       "Mide el coste GPU de la red dejando el cuadro original visible."))
            {
                cfg->MochizukiApplyModel = !netOnly;
                MarkDirty();
            }
        }

        ImGui::PushStyleColor(ImGuiCol_Text, pal.textMut);
        ImGui::TextWrapped("Nota: MochizukiNrRuntime.dll 0.0.9-component usa controles base y espejados (campos "
                           "reno_* extendidos quedan como deuda técnica para Mochi 0.1.0).");
        ImGui::PopStyleColor();
    }
    // ========================================================================
    // BACKEND 3: lmxxf 0.4.6.2 (RDNA 4 gfx1200 — solo controles reales)
    // ========================================================================
    else if (activeKind == DlssNr::Backend::Kind::Lmxxf)
    {
        PunkWidgets::SectionHeader("lmxxf 0.4.6.2 (RDNA 4 · Pre-SR)");

        bool temporal = cfg->LmxxfTemporal.value_or_default();
        if (PunkWidgets::ToggleRow("Historial temporal", &temporal))
        {
            cfg->LmxxfTemporal = temporal;
            MarkDirty();
        }
        if (temporal)
        {
            float sm = cfg->LmxxfSmoothStrength.value_or_default();
            if (PunkWidgets::SliderFloatRow("Suavizado temporal", &sm, 0.0f, 1.0f, 0.80f, "%.2f", true))
            {
                cfg->LmxxfSmoothStrength = sm;
                MarkDirty();
            }
            float smT = cfg->LmxxfSmoothThreshold.value_or_default();
            if (PunkWidgets::SliderFloatRow("Umbral de suavizado", &smT, 1.0f, 32.0f, 10.0f, "%.0f / 255", true))
            {
                cfg->LmxxfSmoothThreshold = smT;
                MarkDirty();
            }
            bool smRes = cfg->LmxxfSmoothResidual.value_or_default();
            if (PunkWidgets::ToggleRow("Suavizar solo el efecto", &smRes))
            {
                cfg->LmxxfSmoothResidual = smRes;
                MarkDirty();
            }
        }

        bool origModel = cfg->LmxxfOriginalModel.value_or_default();
        if (PunkWidgets::ToggleRow("Modelo clásico (71 bloques)", &origModel))
        {
            cfg->LmxxfOriginalModel = origModel;
            MarkDirty();
        }
        int passes = std::clamp(static_cast<int>(cfg->DlssNrPasses.value_or_default()), 1, 3);
        {
            static constexpr const char* kPassLbls[] = { "1×", "2×", "3×" };
            int pIdx = passes - 1;
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Pasadas");
            PunkWidgets::ItemTooltip("Ejecuta la red varias veces seguidas (cada pasada suma coste GPU completo).");
            SameLineRight(CalcSegmentedWidth(kPassLbls, 3));
            if (PunkWidgets::Segmented("##LmxxfPasses", &pIdx, kPassLbls, 3))
            {
                passes = pIdx + 1;
                cfg->DlssNrPasses = static_cast<uint32_t>(passes);
                MarkDirty();
            }
        }
        if (passes == 3)
        {
            bool est = cfg->LmxxfPassEstimate.value_or_default();
            if (PunkWidgets::ToggleRow("Estimar pasada 3 (~33% menos coste)", &est))
            {
                cfg->LmxxfPassEstimate = est;
                MarkDirty();
            }
        }
        if (passes >= 2)
        {
            bool skinP = cfg->LmxxfSkinProtect.value_or_default();
            if (PunkWidgets::ToggleRow("Proteger piel en multipase", &skinP))
            {
                cfg->LmxxfSkinProtect = skinP;
                MarkDirty();
            }
        }

        static constexpr const char* kLmStyles[] = { "Standard", "Natural", "Cinematic" };
        int stIdx = std::clamp(static_cast<int>(cfg->LmxxfStyle.value_or_default()), 0, 2);
        if (PunkWidgets::ComboRow("Estilo", &stIdx, kLmStyles, 3, 200.0f))
        {
            cfg->LmxxfStyle = static_cast<uint32_t>(stIdx);
            MarkDirty();
        }
        bool autoExp = cfg->LmxxfAutoExposure.value_or_default();
        if (PunkWidgets::ToggleRow("Auto-exposición", &autoExp))
        {
            cfg->LmxxfAutoExposure = autoExp;
            MarkDirty();
        }
        float det = cfg->DlssNrTransferStrength.value_or_default();
        if (PunkWidgets::SliderFloatRow("Intensidad de detalle", &det, 0.0f, 2.0f, 1.0f, "%.2f", true))
        {
            cfg->DlssNrTransferStrength = det;
            MarkDirty();
        }
        float col = cfg->DlssNrColourStrength.value_or_default();
        if (PunkWidgets::SliderFloatRow("Intensidad de color", &col, 0.0f, 2.0f, 1.0f, "%.2f", true))
        {
            cfg->DlssNrColourStrength = col;
            MarkDirty();
        }
        bool vitReuse = cfg->LmxxfVitReuse.value_or_default();
        if (PunkWidgets::ToggleRow("Reutilizar en escenas estáticas", &vitReuse, passes > 1,
                                   passes > 1 ? "Solo aplica con 1 pasada."
                                              : "Reutiliza trabajo previo cuando la cámara está quieta."))
        {
            cfg->LmxxfVitReuse = vitReuse;
            MarkDirty();
        }
        bool compact = cfg->LmxxfCompact1080.value_or_default();
        if (PunkWidgets::ToggleRow("Compact 1080 (~4% más rápido)", &compact))
        {
            cfg->LmxxfCompact1080 = compact;
            MarkDirty();
        }

        if (ImGui::CollapsingHeader("Composición RenoDX y depuración (lmxxf)"))
        {
            bool renoOn = cfg->DlssNrRenoComposition.value_or_default();
            if (PunkWidgets::ToggleRow("Activar composición RenoDX", &renoOn))
            {
                cfg->DlssNrRenoComposition = renoOn;
                MarkDirty();
            }
            ImGui::BeginDisabled(!renoOn);
            float rInt = cfg->DlssNrRenoIntensity.value_or_default();
            if (PunkWidgets::SliderFloatRow("Intensidad composición", &rInt, 0.0f, 2.0f, 1.0f, "%.2f", true))
            {
                cfg->DlssNrRenoIntensity = rInt;
                MarkDirty();
            }
            float guard = cfg->DlssNrRenoGuard.value_or_default();
            if (PunkWidgets::SliderFloatRow("Límite de altas luces", &guard, 1.0f, 8.0f, 2.0f, "%.1f×", true))
            {
                cfg->DlssNrRenoGuard = guard;
                MarkDirty();
            }
            float rCol = cfg->DlssNrRenoColour.value_or_default();
            if (PunkWidgets::SliderFloatRow("Color de composición", &rCol, 0.0f, 1.0f, 1.0f, "%.2f", true))
            {
                cfg->DlssNrRenoColour = rCol;
                MarkDirty();
            }
            float rClamp = cfg->DlssNrRenoChromaClamp.value_or_default();
            if (PunkWidgets::SliderFloatRow("Límite cromático", &rClamp, 0.25f, 2.0f, 1.0f, "%.2f stops", true))
            {
                cfg->DlssNrRenoChromaClamp = rClamp;
                MarkDirty();
            }
            bool ped = cfg->DlssNrRenoPedestal.value_or_default();
            if (PunkWidgets::ToggleRow("Eliminar elevación de negros", &ped))
            {
                cfg->DlssNrRenoPedestal = ped;
                MarkDirty();
            }
            ImGui::EndDisabled();

            static constexpr const char* kDbgViews[] = { "Apagada", "Entrada de la red", "Salida de la red",
                                                         "Diferencia (×20)", "Tinte" };
            int dbgIdx = std::clamp(static_cast<int>(cfg->DlssNrDebugView.value_or_default()), 0, 4);
            if (PunkWidgets::ComboRow("Vista de depuración", &dbgIdx, kDbgViews, 5, 200.0f))
            {
                cfg->DlssNrDebugView = static_cast<uint32_t>(dbgIdx);
                MarkDirty();
            }
        }
    }

    PunkWidgets::PopDimIfCleanView();
}

// ============================================================================
// PESTAÑA 6: LATENCIA (+ LIMITADOR FPS / VRR + V-SYNC)
// ============================================================================
void RenderTabLatencia()
{
    auto* cfg = Config::Instance();

    PunkWidgets::PushDimIfCleanView();

    PunkWidgets::SectionHeader("Baja latencia (Reflex / Anti-Lag 2.0 / XeLL / LatencyFlex)");

    static constexpr const char* kLlInputs[] = { "Ninguno", "Auto", "Anti-Lag 2", "Reflex", "XeLL", "UE Low Latency",
                                                 "OptiScaler" };
    int inIdx = std::clamp(static_cast<int>(cfg->LowLatencyInput.value_or_default()), 0, 6);
    if (PunkWidgets::ComboRow("Entrada de latencia", &inIdx, kLlInputs, 7, 220.0f, false,
                              "Origen de marcadores de simulación/render interceptados desde el juego."))
    {
        cfg->LowLatencyInput = static_cast<LowLatencyInput>(inIdx);
        MarkDirty();
    }

    static constexpr const char* kLlOutputs[] = { "Ninguno", "Auto", "LatencyFlex", "FSR Anti-Lag 2.0", "XeLL",
                                                  "Anti-Lag Vk", "Reflex", "FPS Limiter" };
    int outIdx = std::clamp(static_cast<int>(cfg->LowLatencyOutput.value_or_default()), 0, 7);
    if (PunkWidgets::ComboRow("Salida de latencia", &outIdx, kLlOutputs, 8, 220.0f, false,
                              "Tecnología activa que controla el pacing de cola CPU→GPU (Anti-Lag 2, Reflex, XeLL o LatencyFlex)."))
    {
        cfg->LowLatencyOutput = static_cast<LowLatencyMode>(outIdx);
        MarkDirty();
    }

    static constexpr const char* kForceReflex[] = { "Del juego", "Forzar desactivado", "Forzar activado" };
    int refIdx = std::clamp(static_cast<int>(cfg->FN_ForceReflex.value_or_default()), 0, 2);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Estado Reflex");
    SameLineRight(PunkWidgets::CalcSegmentedWidth(kForceReflex, 3));
    if (PunkWidgets::Segmented("##ForceRef", &refIdx, kForceReflex, 3))
    {
        cfg->FN_ForceReflex = static_cast<ForceReflex>(refIdx);
        MarkDirty();
    }

    bool forceLfx = cfg->FN_ForceLatencyFlex.value_or_default();
    if (PunkWidgets::ToggleRow("Forzar LatencyFlex", &forceLfx))
    {
        cfg->FN_ForceLatencyFlex = forceLfx;
        MarkDirty();
    }
    if (forceLfx)
    {
        static constexpr const char* kLfxModes[] = { "Conservador", "Agresivo", "Reflex IDs" };
        int lfxIdx = std::clamp(static_cast<int>(cfg->FN_LatencyFlexMode.value_or_default()), 0, 2);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Modo LatencyFlex");
        SameLineRight(PunkWidgets::CalcSegmentedWidth(kLfxModes, 3));
        if (PunkWidgets::Segmented("##LfxMode", &lfxIdx, kLfxModes, 3))
        {
            cfg->FN_LatencyFlexMode = static_cast<LFXMode>(lfxIdx);
            MarkDirty();
        }
    }

    bool forceXell = cfg->ForceXeLL.value_or_default();
    if (PunkWidgets::ToggleRow(
            "Forzar Intel XeLL (sin FG)", &forceXell, false,
            "ATENCIÓN: Modo exclusivo para usar Intel XeLL sin Frame Generation. Al activarlo se desactiva todo FG (NVNGX / DLSS-G / OptiFG) y el spoofing HAGS.",
            true))
    {
        cfg->ForceXeLL = forceXell;
        MarkDirty(true);
        if (forceXell)
            PunkWidgets::ShowToast("ForceXeLL activado · Desactiva Frame Gen al reiniciar", true);
    }

    // --- Limitador de FPS + Calculadora VRR ---
    PunkWidgets::SectionHeader("Limitador de FPS y Calculadora VRR");

    float fpsLim = cfg->FramerateLimit.value_or_default();
    PunkWidgets::PopDimIfCleanView();
    if (PunkWidgets::SliderFloatRow("Límite de FPS (0 = apagado)", &fpsLim, 0.0f, 360.0f, 0.0f, "%.0f FPS", false))
    {
        cfg->FramerateLimit = fpsLim;
        MarkDirty();
    }
    PunkWidgets::PushDimIfCleanView();

    static int vrrHz = DetectDisplayRefreshHz();
    const float vrrCap = ComputeOptimalVrrCap(vrrHz);
    ImGui::SetNextItemWidth(110.0f);
    ImGui::InputInt("Refresco monitor (Hz)", &vrrHz, 1, 10);
    vrrHz = std::clamp(vrrHz, 48, 540);
    ImGui::SameLine(0.0f, 10.0f);
    char capBtn[64];
    std::snprintf(capBtn, sizeof(capBtn), "Aplicar tope VRR (%.0f FPS)", vrrCap);
    if (PunkWidgets::AccentButton(capBtn))
    {
        cfg->FramerateLimit = vrrCap;
        MarkDirty();
        PunkWidgets::ShowToast(std::string("Límite VRR aplicado: ") + std::to_string(static_cast<int>(vrrCap)) + " FPS");
    }

    RenderVsyncSection();

    PunkWidgets::PopDimIfCleanView();
}

// ============================================================================
// PESTAÑA 7: SISTEMA (TEMA 3 ESPACIOS, INTERFAZ, HUD + SENSORES HW, ATAJOS)
// ============================================================================
void RenderTabSistema(bool hasBgBlur)
{
    const auto& pal = PunkTheme::Current();
    auto* cfg = Config::Instance();

    if (!g_hexInit)
        SyncHexFromConfig();

    PunkWidgets::PushDimIfCleanView();

    // --- Tema (3 espacios: Grafito oscuro / Naranja #F97316 / Personalizado) ---
    PunkWidgets::SectionHeader("Tema y acento");

    static constexpr const char* kThemeSlots[] = { "Grafito oscuro", "Naranja (#F97316)", "Personalizado" };
    int slot = std::clamp(cfg->PunkThemeSlot.value_or_default(), 0, 2);
    if (PunkWidgets::Segmented("##ThemeSlot", &slot, kThemeSlots, 3))
    {
        cfg->PunkThemeSlot = slot;
        MenuCommon::ApplyThemeStyle();
        MarkDirty();
    }

    if (slot == 2)
    {
        ImGui::Spacing();
        const float s = std::clamp(ImGui::GetFontSize() / 14.0f, 0.75f, 2.0f);
        const float labelColW = (std::max)(120.0f * s, ImGui::CalcTextSize("Acentuación").x + 18.0f * s);
        const float hexW = 90.0f * s;

        auto colorRow = [&](const char* label, CustomOptional<std::string>& opt, char* hexBuf, size_t bufSz)
        {
            ImVec4 col {};
            if (!PunkTheme::ParseHex(opt.value_or_default(), col))
                col = ImVec4(0.1f, 0.1f, 0.1f, 1.0f);

            ImGui::PushID(label);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            ImGui::SameLine(labelColW);
            if (ImGui::ColorEdit3("##pick", &col.x,
                                  ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel |
                                      ImGuiColorEditFlags_PickerHueBar))
            {
                const std::string h = PunkTheme::FormatHex(col);
                opt = h;
                std::snprintf(hexBuf, bufSz, "%s", h.c_str());
                MenuCommon::ApplyThemeStyle();
                MarkDirty();
            }
            ImGui::SameLine(0.0f, 6.0f * s);
            ImGui::SetNextItemWidth(hexW);
            if (ImGui::InputText("##hex", hexBuf, bufSz, ImGuiInputTextFlags_CharsUppercase))
            {
                ImVec4 parsed {};
                if (PunkTheme::ParseHex(hexBuf, parsed))
                {
                    opt = PunkTheme::FormatHex(parsed);
                    MenuCommon::ApplyThemeStyle();
                    MarkDirty();
                }
            }
            if (std::strcmp(label, "Acentuación") == 0)
            {
                ImVec4 bgC {}, surfC {}, accC {};
                PunkTheme::GetActiveColors(bgC, surfC, accC);
                const float ratio = (std::min)(PunkTheme::ContrastRatio(accC, bgC),
                                               PunkTheme::ContrastRatio(accC, surfC));
                const bool low = ratio < 4.5f;
                ImGui::SameLine(0.0f, 8.0f * s);
                ImGui::PushStyleColor(ImGuiCol_Text, low ? pal.statusWarn : pal.textSec);
                ImGui::Text(low ? "%.1f:1 · auto" : "%.1f:1", ratio);
                ImGui::PopStyleColor();
                PunkWidgets::ItemTooltip(
                    low ? "Contraste bajo (< 4,5:1) respecto al fondo o superficie: textos e indicadores en acento se aclaran automáticamente."
                        : "Contraste WCAG suficiente frente al fondo y superficie.");
            }
            ImGui::PopID();
        };

        colorRow("Fondo", cfg->PunkCustomBg, g_hexBg, sizeof(g_hexBg));
        colorRow("Superficie", cfg->PunkCustomSurface, g_hexSurf, sizeof(g_hexSurf));
        colorRow("Acentuación", cfg->PunkCustomAccent, g_hexAcc, sizeof(g_hexAcc));
    }

    // --- Apariencia del overlay ---
    PunkWidgets::SectionHeader("Interfaz");

    static constexpr const char* kDockPos[] = { "Abajo", "Arriba" };
    int dockPos = std::clamp(cfg->PunkDockPosition.value_or_default(), 0, 1);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Anclaje por defecto (Resumen)");
    PunkWidgets::ItemTooltip("Puedes arrastrar y redimensionar Resumen libremente; este ajuste lo re-ancla arriba o abajo.");
    SameLineRight(PunkWidgets::CalcSegmentedWidth(kDockPos, 2));
    if (PunkWidgets::Segmented("##DockPos", &dockPos, kDockPos, 2))
    {
        cfg->PunkDockPosition = dockPos;
        ResetGeometryDefaults(true);
        MarkDirty();
    }

    if (ImGui::Button("Restablecer posición y tamaño de ventanas"))
    {
        ResetGeometryDefaults(false);
        MarkDirty();
        PunkWidgets::ShowToast("Posición y tamaño restablecidos (pulsa Guardar para persistir)");
    }
    PunkWidgets::ItemTooltip("Devuelve Resumen y las pestañas de configuración a su posición y tamaño de fábrica.");

    bool cv = cfg->PunkCleanView.value_or_default();
    if (PunkWidgets::ToggleRow("Vista limpia al arrastrar sliders", &cv, false,
                               "Atenúa el resto del menú mientras ajustas un slider visual"))
    {
        cfg->PunkCleanView = cv;
        MarkDirty();
    }

    if (hasBgBlur)
    {
        bool blurOn = cfg->MenuBlur.value_or_default();
        if (PunkWidgets::ToggleRow("Blur de fondo", &blurOn))
        {
            cfg->MenuBlur = blurOn;
            MarkDirty();
        }
        if (blurOn)
        {
            float blurStr = cfg->MenuBlurStrength.value_or_default();
            PunkWidgets::PopDimIfCleanView();
            if (PunkWidgets::SliderFloatRow("Intensidad de blur", &blurStr, 0.0f, 4.0f, 1.0f, "%.2f", true))
            {
                cfg->MenuBlurStrength = blurStr;
                MarkDirty();
            }
            PunkWidgets::PushDimIfCleanView();
        }
    }

    PunkWidgets::PopDimIfCleanView();

    int bgOp = cfg->PunkBgOpacity.value_or_default();
    if (PunkWidgets::SliderIntRow("Opacidad del menú", &bgOp, 65, 100, 96, "%d%%", true))
    {
        cfg->PunkBgOpacity = bgOp;
        MenuCommon::ApplyThemeStyle();
        MarkDirty();
    }

    int uiScale = cfg->PunkUiScale.value_or_default();
    if (PunkWidgets::SliderIntRow("Escala de interfaz", &uiScale, 80, 125, 100, "%d%%", false))
    {
        cfg->PunkUiScale = uiScale;
        MarkDirty();
    }

    PunkWidgets::PushDimIfCleanView();

    // --- HUD de esquina ---
    PunkWidgets::SectionHeader("HUD de FPS en esquina");

    bool hudOn = cfg->PunkHudEnabled.value_or_default();
    if (PunkWidgets::ToggleRow("Mostrar HUD de esquina", &hudOn))
    {
        cfg->PunkHudEnabled = hudOn;
        cfg->ShowFps = hudOn;
        MarkDirty();
    }

    static constexpr const char* kDens[] = { "Mínimo", "Compacto", "Completo" };
    int dens = std::clamp(cfg->PunkHudDensity.value_or_default(), 0, 2);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Densidad");
    PunkWidgets::ItemTooltip("Mínimo: 1 línea FPS · Compacto: FPS + gráfico frametime · Completo: añade resolución y sensores HW.");
    SameLineRight(PunkWidgets::CalcSegmentedWidth(kDens, 3));
    if (PunkWidgets::Segmented("##HudDens", &dens, kDens, 3, !hudOn))
    {
        cfg->PunkHudDensity = dens;
        MarkDirty();
    }

    static constexpr const char* kCorners[] = { "Superior izq.", "Superior der.", "Inferior izq.", "Inferior der." };
    int corner = std::clamp(cfg->PunkHudCorner.value_or_default(), 0, 3);
    if (PunkWidgets::ComboRow("Esquina del HUD", &corner, kCorners, 4, 190.0f, !hudOn,
                              "Esquina de la pantalla donde se ancla el HUD independiente."))
    {
        cfg->PunkHudCorner = corner;
        MarkDirty();
    }

    bool hwRow = cfg->PunkHudShowHwSensors.value_or_default();
    const auto hwSnap = PunkHwSensors::GetSnapshot();
    const std::string hwTip = "Muestra GPU (°C edge/hotspot, %, W, VRAM) vía AMD ADL2 + DXGI y CPU (% nativo" +
                              (hwSnap.cpuTempValid ? (", °C vía " + hwSnap.cpuTempSource) : ", °C si HWiNFO/Afterburner activo") +
                              ") en modo Completo.";
    if (PunkWidgets::ToggleRow("Sensores de hardware en HUD Completo", &hwRow, !hudOn || dens != 2, hwTip.c_str()))
    {
        cfg->PunkHudShowHwSensors = hwRow;
        MarkDirty();
    }

    PunkWidgets::PopDimIfCleanView();

    int hudOp = cfg->PunkHudOpacity.value_or_default();
    if (PunkWidgets::SliderIntRow("Opacidad del HUD", &hudOp, 40, 100, 88, "%d%%", true, !hudOn))
    {
        cfg->PunkHudOpacity = hudOp;
        PunkTheme::ApplyImGuiStyle();
        MarkDirty();
    }
    int hudOx = cfg->PunkHudOffsetX.value_or_default();
    if (PunkWidgets::SliderIntRow("Margen horizontal (X)", &hudOx, 0, 48, 16, "%d px", true, !hudOn))
    {
        cfg->PunkHudOffsetX = hudOx;
        MarkDirty();
    }
    int hudOy = cfg->PunkHudOffsetY.value_or_default();
    if (PunkWidgets::SliderIntRow("Margen vertical (Y)", &hudOy, 0, 48, 16, "%d px", true, !hudOn))
    {
        cfg->PunkHudOffsetY = hudOy;
        MarkDirty();
    }

    PunkWidgets::PushDimIfCleanView();

    // --- Atajos de teclado ---
    PunkWidgets::SectionHeader("Atajos de teclado");
    MenuCommon::RenderKeybind("Mostrar / ocultar menú", 101, cfg->ShortcutKey);
    MenuCommon::RenderKeybind("Alternar Neural Rendering", 102, cfg->DlssNrToggleKey);
    MenuCommon::RenderKeybind("Alternar Frame Gen", 103, cfg->FGShortcutKey);
    MenuCommon::RenderKeybind("Mostrar / ocultar HUD", 104, cfg->FpsShortcutKey);
    MenuCommon::RenderKeybind("Cambiar densidad HUD", 105, cfg->FpsCycleShortcutKey);

    PunkWidgets::PopDimIfCleanView();
}

// ============================================================================
// PESTAÑA 8: EXTRAS (COLAPSABLE · SIN GPU TUNING, COMUNIDAD NI RESHADE)
// ============================================================================
void RenderTabExtras(const PunkHud::TelemetryFrame& tel)
{
    const auto& pal = PunkTheme::Current();
    auto* cfg = Config::Instance();
    auto& state = State::Instance();

    PunkWidgets::PushDimIfCleanView();

    if (ImGui::CollapsingHeader("DRS (Dynamic Resolution Scaling)"))
    {
        bool drsMin = cfg->DrsMinOverrideEnabled.value_or_default();
        if (PunkWidgets::ToggleRow("Sobrescribir DRS mínimo", &drsMin))
        {
            cfg->DrsMinOverrideEnabled = drsMin;
            MarkDirty();
        }
        bool drsMax = cfg->DrsMaxOverrideEnabled.value_or_default();
        if (PunkWidgets::ToggleRow("Sobrescribir DRS máximo", &drsMax))
        {
            cfg->DrsMaxOverrideEnabled = drsMax;
            MarkDirty();
        }
    }

    if (ImGui::CollapsingHeader("Quirks activos"))
    {
        int activeCount = 0;
        for (const auto q : magic_enum::enum_values<GameQuirk>())
        {
            if (state.gameQuirks & q)
            {
                const auto name = magic_enum::enum_name(q);
                ImGui::BulletText("%.*s", static_cast<int>(name.size()), name.data());
                ++activeCount;
            }
        }
        if (activeCount == 0)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.textMut);
            ImGui::TextUnformatted("Ningún quirk activo para este juego.");
            ImGui::PopStyleColor();
        }
    }

    if (ImGui::CollapsingHeader("Init Flags y Root Signatures"))
    {
        bool extLim = cfg->ExtendedLimits.value_or_default();
        if (PunkWidgets::ToggleRow("Límites extendidos", &extLim))
        {
            cfg->ExtendedLimits = extLim;
            MarkDirty();
        }
        bool precomp = cfg->UsePrecompiledShaders.value_or_default();
        if (PunkWidgets::ToggleRow("Usar shaders precompilados", &precomp, false, nullptr, true))
        {
            cfg->UsePrecompiledShaders = precomp;
            MarkDirty(true);
        }
        bool rComp = cfg->RestoreComputeSignature.value_or_default();
        if (PunkWidgets::ToggleRow("Restaurar Compute Root Signature", &rComp))
        {
            cfg->RestoreComputeSignature = rComp;
            MarkDirty();
        }
        bool rGfx = cfg->RestoreGraphicSignature.value_or_default();
        if (PunkWidgets::ToggleRow("Restaurar Graphics Root Signature", &rGfx))
        {
            cfg->RestoreGraphicSignature = rGfx;
            MarkDirty();
        }
        bool extRest = cfg->ExtendedStateRestore.value_or_default();
        if (PunkWidgets::ToggleRow("Restauración extendida de estado D3D12", &extRest))
        {
            cfg->ExtendedStateRestore = extRest;
            MarkDirty();
        }

        auto triFlag = [&](const char* label, CustomOptional<bool, NoDefault>& opt)
        {
            static constexpr const char* kTri[] = { "Auto", "No", "Sí" };
            int idx = !opt.has_value() ? 0 : (opt.value() ? 2 : 1);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(label);
            SameLineRight(PunkWidgets::CalcSegmentedWidth(kTri, 3));
            if (PunkWidgets::Segmented(label, &idx, kTri, 3))
            {
                if (idx == 0)
                    opt.reset();
                else
                    opt = (idx == 2);
                MarkDirty();
            }
        };

        triFlag("AutoExposure", cfg->AutoExposure);
        triFlag("DepthInverted", cfg->DepthInverted);
        triFlag("HDR", cfg->HDR);
        triFlag("JitterCancellation", cfg->JitterCancellation);
        triFlag("DisableReactiveMask", cfg->DisableReactiveMask);
    }

    if (ImGui::CollapsingHeader("Barreras de recursos (D3D12)"))
    {
        auto barrierRow = [&](const char* label, CustomOptional<int32_t, NoDefault>& opt)
        {
            int val = opt.has_value() ? opt.value() : -1;
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::InputInt(label, &val))
            {
                if (val < 0)
                    opt.reset();
                else
                    opt = val;
                MarkDirty();
            }
        };
        barrierRow("Color Barrier (-1=Auto)", cfg->ColorResourceBarrier);
        barrierRow("Motion Vectors (-1=Auto)", cfg->MVResourceBarrier);
        barrierRow("Depth (-1=Auto)", cfg->DepthResourceBarrier);
        barrierRow("Exposure (-1=Auto)", cfg->ExposureResourceBarrier);
        barrierRow("Mask (-1=Auto)", cfg->MaskResourceBarrier);
        barrierRow("Output (-1=Auto)", cfg->OutputResourceBarrier);
    }

    if (ImGui::CollapsingHeader("Registro y Diagnóstico"))
    {
        bool logFile = cfg->LogToFile.value_or_default();
        if (PunkWidgets::ToggleRow("Guardar log en archivo", &logFile))
        {
            cfg->LogToFile = logFile;
            MarkDirty();
        }
        bool logCon = cfg->LogToConsole.value_or_default();
        if (PunkWidgets::ToggleRow("Log en consola", &logCon))
        {
            cfg->LogToConsole = logCon;
            MarkDirty();
        }
        static constexpr const char* kLevels[] = { "Trace", "Debug", "Info", "Warn", "Error", "Off" };
        int lvl = std::clamp(cfg->LogLevel.value_or_default(), 0, 5);
        if (PunkWidgets::ComboRow("Nivel de log", &lvl, kLevels, 6, 160.0f, false,
                                  "Verbosidad de registro en OptiScaler.log y consola."))
        {
            cfg->LogLevel = lvl;
            MarkDirty();
        }
        if (ImGui::Button("Copiar resumen de estado"))
        {
            const auto gpu = IdentifyGpu::getPrimaryGpu();
            char buf[512];
            std::snprintf(buf, sizeof(buf),
                          "PUNKScaler | %s | %s | %s | %ux%u -> %ux%u | Upscaler: %s | RR: %s | FG: %s (%dx) | %.1f FPS (%.1f ms)",
                          wstring_to_string(Util::ExePath().filename().wstring()).c_str(), ApiShortName(state.api).c_str(),
                          gpu.name.c_str(), tel.renderW, tel.renderH, tel.displayW, tel.displayH,
                          tel.upscalerLabel.c_str(), tel.rrActive ? tel.rrLabel.c_str() : "Off",
                          tel.fgActive ? tel.fgLabel.c_str() : "Off", tel.fgMultiplier, tel.fps, tel.frametimeMs);
            ImGui::SetClipboardText(buf);
            PunkWidgets::ShowToast("Resumen copiado al portapapeles");
        }
    }

    if (ImGui::CollapsingHeader("Créditos y Licencias (GPL-3.0)"))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.textSec);
        ImGui::TextWrapped(
            "PUNKScaler está construido sobre OpenNR-OptiScaler (v0.6.10-opennr, GPL-3.0) y OptiScaler (cnezdo), "
            "con integración limpia de componentes de código abierto y runtimes de terceros:");
        ImGui::Spacing();
        ImGui::BulletText("OptiScaler & MatheusFerreiraS / OpenNR-OptiScaler (GPL-3.0)");
        ImGui::BulletText("3zwr1 / AMD-NR---OptiScaler (GPL-3.0 · ver Licenses\\AMDNR_NOTICE.txt)");
        ImGui::BulletText("Neural Rendering: lmxxf (Kien, MIT), Mochizuki0323, Daniel Blanco (danielblnc), RenoDX");
        ImGui::BulletText("Frame Gen: Nukem9 (dlssg-to-fsr3), Artur (DLSS Enabler / Ghostbuster), Apex NR FG, "
                          "realdody (XeMFG XMX), FakeMichau (DLSSG-XeFG)");
        ImGui::BulletText("Upscalers / RR: AMD FidelityFX SDK 2.4, Intel XeSS / XeLL, HelixSR 3.4.1, OpenRR 0.1.7plus, WrongGPU 0.6.5");
        ImGui::BulletText("Tipografía: Inter 4.1 (SIL OFL 1.1)");
        ImGui::PopStyleColor();
    }

    PunkWidgets::PopDimIfCleanView();
}
} // namespace

namespace PunkMenu
{
PunkHud::TelemetryFrame BuildTelemetry(double fps, double frametimeMs)
{
    auto& state = State::Instance();
    PunkHud::TelemetryFrame t {};
    t.fps = (std::isfinite(fps) && fps > 0.0) ? fps : 0.0;
    t.frametimeMs = (std::isfinite(frametimeMs) && frametimeMs > 0.0) ? frametimeMs : 0.0;
    t.upscalerLabel = ActiveUpscalerShortName();
    t.rrActive = IsRayReconFeatureActive(&t.rrLabel);
    t.fgActive = IsFgActiveNow(&t.fgMultiplier, &t.fgLabel);

    // Measure actual real-frame cadence from NVNGX EvaluateFeature (MultiFrameIndex <= 1) so we never
    // mistake 1x rasterized Present rate for N× generated output rate (nor divide rasterized FPS by N).
    static uint64_t s_lastRealCnt = 0;
    static double s_lastRealMs = 0.0;
    static double s_nvngxRealFps = 0.0;
    static bool s_nvngxSampled = false;
    const double nowMs = Util::MillisecondsNow();
    const uint64_t curRealCnt = state.nvngxFgRealFrameCounter.load(std::memory_order_relaxed);
    if (s_lastRealMs <= 0.0 || curRealCnt < s_lastRealCnt)
    {
        s_lastRealCnt = curRealCnt;
        s_lastRealMs = nowMs;
        s_nvngxRealFps = 0.0;
        s_nvngxSampled = false;
    }
    else if (nowMs - s_lastRealMs >= 250.0)
    {
        const double dtSec = (nowMs - s_lastRealMs) / 1000.0;
        const uint64_t dFrames = curRealCnt - s_lastRealCnt;
        const double instFps = (dtSec > 0.0) ? (static_cast<double>(dFrames) / dtSec) : 0.0;
        s_nvngxRealFps = (dFrames == 0) ? 0.0 : ((s_nvngxRealFps > 0.0) ? (s_nvngxRealFps * 0.65 + instFps * 0.35) : instFps);
        s_lastRealCnt = curRealCnt;
        s_lastRealMs = nowMs;
        s_nvngxSampled = true;
    }

    t.baseFps = (t.fgActive && t.fgMultiplier > 1) ? (t.fps / static_cast<double>(t.fgMultiplier)) : t.fps;

    if (t.fgActive && t.fgMultiplier > 1 && UsesNvngxOrGameDlssg())
    {
        const double stateAgeMs = nowMs - state.dlssgActualPresentedAtMs.load(std::memory_order_relaxed);
        const int actualPresented =
            (stateAgeMs >= 0.0 && stateAgeMs < 1500.0) ? state.dlssgActualPresentedFrames.load(std::memory_order_relaxed) : 0;
        const bool nvngxIdle = (state.activeFgNvngx != FGNvngxReplacement::None) && s_nvngxSampled && (s_nvngxRealFps < 1.0);

        if (actualPresented == 1 || nvngxIdle)
        {
            // Streamline reports only 1 frame presented or NVNGX FG is idle (paused / menu / Reflex off): show true 1x FPS.
            t.fgActive = false;
            t.fgMultiplier = 1;
            t.baseFps = t.fps;
        }
        else
        {
            if (actualPresented > 1)
                t.fgMultiplier = std::clamp(actualPresented, 2, 8);

            if (s_nvngxRealFps > 5.0 && t.fps > 5.0)
            {
                const double ratio = t.fps / s_nvngxRealFps;
                if (ratio < 1.35)
                {
                    // WrappedIDXGISwapChain::Present is seeing 1x rasterized presents while Streamline presents
                    // generated frames directly: keep measured rasterized FPS as base and scale output by multiplier.
                    t.baseFps = t.fps;
                    t.fps = t.baseFps * static_cast<double>(t.fgMultiplier);
                    t.frametimeMs = (t.fps > 0.0) ? (1000.0 / t.fps) : t.frametimeMs;
                }
                else
                {
                    t.baseFps = t.fps / static_cast<double>(t.fgMultiplier);
                }
            }
            else
            {
                t.baseFps = t.fps / static_cast<double>(t.fgMultiplier);
            }
        }
    }

    if (auto* f = state.currentFeature; f != nullptr)
    {
        t.renderW = f->RenderWidth();
        t.renderH = f->RenderHeight();
        t.displayW = f->DisplayWidth();
        t.displayH = f->DisplayHeight();
    }
    return t;
}

void Render(const FrameInput& in)
{
    PunkWidgets::BeginFrame(in.nowMs);

    const auto tel = BuildTelemetry(in.fps, in.frametimeMs);
    const auto* cfg = Config::Instance();
    const auto& pal = PunkTheme::Current();
    const ImGuiIO& io = ImGui::GetIO();

    if (!g_geomLoaded)
        LoadGeometryFromConfig();

    static bool s_envTabChecked = false;
    if (!s_envTabChecked)
    {
        s_envTabChecked = true;
        char tabBuf[16] {};
        if (GetEnvironmentVariableA("PUNK_TEST_TAB", tabBuf, sizeof(tabBuf)) > 0)
        {
            const int envTab = std::atoi(tabBuf);
            if (envTab >= 0 && envTab < TabCount)
                g_activeTab = envTab;
        }
    }

    const bool isDock = (g_activeTab == TabResumen);
    const bool tabSwitched = (g_activeTab != g_prevTab);
    const bool modeSwitched = (g_prevTab == -1) || ((g_prevTab == TabResumen) != isDock);
    g_prevTab = g_activeTab;
    (void) tabSwitched;

    const float uiScale = std::clamp(cfg->PunkUiScale.value_or_default(), 80, 125) / 100.0f;
    const float vw = io.DisplaySize.x;
    const float vh = io.DisplaySize.y;

    const bool viewportChanged =
        (g_lastViewport.x > 0.0f && g_lastViewport.y > 0.0f) &&
        (std::fabs(vw - g_lastViewport.x) > 2.0f || std::fabs(vh - g_lastViewport.y) > 2.0f);
    g_lastViewport = ImVec2(vw, vh);

    const bool applyGeomNow = modeSwitched || g_forceApplyGeom || viewportChanged;
    g_forceApplyGeom = false;

    const float maxW = (std::max)(360.0f, vw - 16.0f);
    const float maxH = (std::max)(180.0f, vh - 16.0f);
    ImVec2 expectedPos {};
    ImVec2 expectedSize {};

    if (isDock)
    {
        const float minW = (std::min)(760.0f, maxW);
        const float minH = (std::min)(172.0f, maxH);
        expectedSize = ImVec2(g_dockSize.x * uiScale, g_dockSize.y * uiScale);
        expectedSize.x = std::clamp(expectedSize.x, minW, maxW);
        expectedSize.y = std::clamp(expectedSize.y, minH, maxH);

        const bool dockBottom = (cfg->PunkDockPosition.value_or_default() == 0);
        expectedPos = g_dockHasCustomPos
                          ? g_dockPos
                          : ImVec2((vw - expectedSize.x) * 0.5f, dockBottom ? (vh - expectedSize.y - 14.0f) : 14.0f);
        ClampRectToViewport(expectedPos, expectedSize, minW, minH, vw, vh);
        if (g_dockHasCustomPos)
            g_dockPos = expectedPos;

        if (applyGeomNow)
        {
            ImGui::SetNextWindowPos(expectedPos, ImGuiCond_Always);
            ImGui::SetNextWindowSize(expectedSize, ImGuiCond_Always);
        }
        ImGui::SetNextWindowSizeConstraints(ImVec2(minW, minH), ImVec2(maxW, maxH));
    }
    else
    {
        const float minW = (std::min)(640.0f, maxW);
        const float minH = (std::min)(380.0f, maxH);
        expectedSize = ImVec2(g_winSize.x * uiScale, g_winSize.y * uiScale);
        expectedSize.x = std::clamp(expectedSize.x, minW, maxW);
        expectedSize.y = std::clamp(expectedSize.y, minH, maxH);

        expectedPos = g_winHasCustomPos ? g_winPos : ImVec2((vw - expectedSize.x) * 0.5f, (vh - expectedSize.y) * 0.5f);
        ClampRectToViewport(expectedPos, expectedSize, minW, minH, vw, vh);
        if (g_winHasCustomPos)
            g_winPos = expectedPos;

        if (applyGeomNow)
        {
            ImGui::SetNextWindowPos(expectedPos, ImGuiCond_Always);
            ImGui::SetNextWindowSize(expectedSize, ImGuiCond_Always);
        }
        ImGui::SetNextWindowSizeConstraints(ImVec2(minW, minH), ImVec2(maxW, maxH));
    }

    const bool cleanView = PunkWidgets::IsCleanViewActive();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, cleanView ? ImVec4(0, 0, 0, 0) : pal.bgAlpha);
    ImGui::PushStyleColor(ImGuiCol_Border, cleanView ? ImVec4(0, 0, 0, 0) : pal.border);

    // Both Resumen and Configuration modes are freely movable and resizable in H & V.
    const ImGuiWindowFlags winFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar;

    if (ImGui::Begin("##PUNKScalerMain", nullptr, winFlags))
    {
        if (!cleanView)
        {
            const ImVec2 wMin = ImGui::GetWindowPos();
            const ImVec2 wMax(wMin.x + ImGui::GetWindowWidth(), wMin.y + ImGui::GetWindowHeight());
            PunkWidgets::DrawShellElevation(wMin, wMax, ImGui::GetStyle().WindowRounding);
        }

        ImGui::SetWindowFontScale(uiScale);

        // Background blur behind the matte overlay (drawn in BackgroundDrawList so WindowBg tints it cleanly)
        if (!cleanView && in.bgBlurTexture != ImTextureID_Invalid && cfg->MenuBlur.value_or_default() &&
            pal.bgAlpha.w < 0.995f && io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f)
        {
            const ImVec2 bMin = ImGui::GetWindowPos();
            const ImVec2 bMax(bMin.x + ImGui::GetWindowWidth(), bMin.y + ImGui::GetWindowHeight());
            const ImVec2 uvMul(in.bgBlurUVScale.x / io.DisplaySize.x, in.bgBlurUVScale.y / io.DisplaySize.y);
            if (ImDrawList* bgDl = ImGui::GetBackgroundDrawList())
            {
                bgDl->AddImageRounded(
                    in.bgBlurTexture, bMin, bMax, ImVec2(bMin.x * uvMul.x, bMin.y * uvMul.y),
                    ImVec2(bMax.x * uvMul.x, bMax.y * uvMul.y), IM_COL32_WHITE, ImGui::GetStyle().WindowRounding);
            }
            if (in.bgBlurUsedOut)
                *in.bgBlurUsedOut = true;
        }

        // Track user-moved / user-resized dimensions independently per mode (only on actual pointer drag,
        // never on passive viewport clamping or tab-switch pixel rounding)
        if (!applyGeomNow)
        {
            const bool pointerDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
            if (pointerDown)
            {
                const ImVec2 curPos = ImGui::GetWindowPos();
                const ImVec2 curSz = ImGui::GetWindowSize();
                const ImVec2 unscaledSz(curSz.x / uiScale, curSz.y / uiScale);
                const bool posMoved =
                    (std::fabs(curPos.x - expectedPos.x) > 2.0f || std::fabs(curPos.y - expectedPos.y) > 2.0f);
                const bool sizeChanged =
                    (std::fabs(curSz.x - expectedSize.x) > 2.0f || std::fabs(curSz.y - expectedSize.y) > 2.0f);

                if (isDock)
                {
                    if (posMoved)
                    {
                        g_dockPos = curPos;
                        g_dockHasCustomPos = true;
                        g_geomDragPendingDirty = true;
                    }
                    if (sizeChanged)
                    {
                        g_dockSize = unscaledSz;
                        g_geomDragPendingDirty = true;
                    }
                }
                else
                {
                    if (posMoved)
                    {
                        g_winPos = curPos;
                        g_winHasCustomPos = true;
                        g_geomDragPendingDirty = true;
                    }
                    if (sizeChanged)
                    {
                        g_winSize = unscaledSz;
                        g_geomDragPendingDirty = true;
                    }
                }
            }
            else if (g_geomDragPendingDirty)
            {
                g_geomDragPendingDirty = false;
                SyncGeometryToConfig();
                MarkDirty();
            }
        }

        PunkWidgets::PushDimIfCleanView();
        RenderHeader(tel, in.isVisible);
        RenderTabBar();
        PunkWidgets::PopDimIfCleanView();

        if (isDock)
        {
            if (ImGui::BeginChild("##PunkDockBody", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None))
                RenderTabResumen(tel);
            ImGui::EndChild();
        }
        else
        {
            if (ImGui::BeginChild("##PunkTabScroll", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                                  ImGuiWindowFlags_AlwaysVerticalScrollbar))
            {
                const float scrollAvailW = ImGui::GetContentRegionAvail().x;
                const float maxContentW = 760.0f * uiScale;
                const float contentW = (std::min)(scrollAvailW, maxContentW);
                const float leftPad = (scrollAvailW > contentW + 2.0f) ? std::floor((scrollAvailW - contentW) * 0.5f) : 0.0f;
                if (leftPad > 0.0f)
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + leftPad);

                if (ImGui::BeginChild("##PunkTabContent", ImVec2(contentW, 0.0f), ImGuiChildFlags_AutoResizeY,
                                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
                {
                    switch (g_activeTab)
                    {
                    case TabEscalado:
                        RenderTabEscalado(tel);
                        break;
                    case TabFrameGen:
                        RenderTabFrameGen(tel, in.nowMs);
                        break;
                    case TabRayRecon:
                        RenderTabRayRecon(tel);
                        break;
                    case TabNeural:
                        RenderTabNeural(in.menuResScale);
                        break;
                    case TabLatencia:
                        RenderTabLatencia();
                        break;
                    case TabSistema:
                        RenderTabSistema(in.bgBlurTexture != ImTextureID_Invalid);
                        break;
                    case TabExtras:
                        RenderTabExtras(tel);
                        break;
                    default:
                        break;
                    }
                }
                ImGui::EndChild();
            }
            ImGui::EndChild();
        }
    }
    ImGui::End();

    ImGui::PopStyleColor(2);

    PunkWidgets::RenderToast(in.nowMs);
}
} // namespace PunkMenu
