#include "pch.h"

#include <NVNGX_Parameter.h>
#include "Nvngx_FG.h"

#include "proxies/NVNGX_Proxy.h"
#include "proxies/Ntdll_Proxy.h"

#include "IFGNvngx.h"
#include "Nvngx_Nukems.h"
#include "Nvngx_Arturs.h"
#include "Nvngx_FFX.h"
#include "Nvngx_Combo.h"
#include "Nvngx_Custom.h"
#include "Nvngx_OpenFG.h"
#include <dlssnr/submission/CommandListProxy.h>
#include <dlssnr/submission/SubmissionHooks.h>
#include <dlssnr/submission/SubmissionTls.h>
#include <hooks/Reflex_Hooks.h>
#include <hooks/Streamline_Hooks.h>
#include <imgui/ImGuiNotify.hpp>
#include <nvsdk_ngx_vk.h>
#include <Util.h>

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace
{
ID3D12GraphicsCommandList* UnwrapFgCommandList(ID3D12GraphicsCommandList* cmdList)
{
    if (cmdList == nullptr || !DlssNr::Submission::Hooks::ProxyWrapEnabled())
        return cmdList;

    DlssNr::Submission::ILogicalCommandList* logical = nullptr;
    if (SUCCEEDED(cmdList->QueryInterface(__uuidof(DlssNr::Submission::ILogicalCommandList),
                                          reinterpret_cast<void**>(&logical))) &&
        logical != nullptr)
    {
        ID3D12CommandList* native = logical->UnsplitNativeList();
        logical->Release();
        if (native != nullptr)
        {
            ID3D12GraphicsCommandList* nativeGfx = nullptr;
            if (SUCCEEDED(native->QueryInterface(IID_PPV_ARGS(&nativeGfx))) && nativeGfx != nullptr)
            {
                nativeGfx->Release();
                return nativeGfx;
            }
            return static_cast<ID3D12GraphicsCommandList*>(native);
        }
    }

    return cmdList;
}

std::wstring CanonicalPathLower(const std::filesystem::path& p)
{
    std::error_code ec;
    auto norm = std::filesystem::weakly_canonical(p, ec);
    std::wstring s = ec ? p.lexically_normal().wstring() : norm.wstring();
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

std::filesystem::path FindCustomPluginDllPath(const std::string& customName)
{
    if (customName.empty())
        return {};
    const auto plugins = Nvngx_Custom::DiscoverPlugins();
    for (const auto& p : plugins)
    {
        if (_stricmp(p.name.c_str(), customName.c_str()) == 0)
            return p.dllPath;
    }
    return {};
}

void WaitForD3D12QueueIdle(ID3D12Device* device, ID3D12CommandQueue* queue)
{
    if (device == nullptr || queue == nullptr)
        return;

    ID3D12Fence* fence = nullptr;
    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) || fence == nullptr)
        return;

    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (ev != nullptr)
    {
        if (SUCCEEDED(queue->Signal(fence, 1)))
        {
            if (fence->GetCompletedValue() < 1)
            {
                if (SUCCEEDED(fence->SetEventOnCompletion(1, ev)))
                    WaitForSingleObject(ev, 1500);
            }
        }
        CloseHandle(ev);
    }

    fence->Release();
}
} // namespace

std::string Nvngx_FG::makeProviderKey(FGNvngxReplacement type, const std::string& customName)
{
    switch (type)
    {
    case FGNvngxReplacement::FFX:
        return "ffx";
    case FGNvngxReplacement::Nukems:
        return "nukems";
    case FGNvngxReplacement::Arturs:
        return "arturs";
    case FGNvngxReplacement::Combo:
        return "combo";
    case FGNvngxReplacement::Custom:
    {
        std::string lower = customName;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return "custom:" + lower;
    }
    case FGNvngxReplacement::OpenFG:
        return "openfg";
    case FGNvngxReplacement::None:
    default:
        return "none";
    }
}

std::string Nvngx_FG::formatProviderLabel(FGNvngxReplacement type, const std::string& customName)
{
    switch (type)
    {
    case FGNvngxReplacement::Arturs:
        return "DLSS Enabler (FSR3)";
    case FGNvngxReplacement::Nukems:
        return "Nukem9 FSR3";
    case FGNvngxReplacement::FFX:
        return "FSR 3/4 FG (FFX)";
    case FGNvngxReplacement::Combo:
        return "Combo FFX + Enabler";
    case FGNvngxReplacement::Custom:
        if (customName.empty())
            return "Custom FG";
        if (_stricmp(customName.c_str(), "Apex Neural Rendering FG") == 0)
            return "Apex NR FG";
        return customName;
    case FGNvngxReplacement::OpenFG:
        return "OpenFG";
    case FGNvngxReplacement::None:
    default:
        return "Ninguno";
    }
}

Nvngx_FG::CachedProvider* Nvngx_FG::getOrCreateCachedProviderLocked(FGNvngxReplacement type,
                                                                    const std::string& customName)
{
    if (type == FGNvngxReplacement::None)
        return nullptr;

    const std::string key = makeProviderKey(type, customName);
    if (auto it = _providerCache.find(key); it != _providerCache.end())
        return &it->second;

    std::unique_ptr<IFGNvngx> candidate;
    switch (type)
    {
    case FGNvngxReplacement::FFX:
        candidate = std::make_unique<Nvngx_FFX>();
        break;
    case FGNvngxReplacement::Nukems:
        candidate = std::make_unique<Nvngx_Nukems>();
        break;
    case FGNvngxReplacement::Arturs:
        candidate = std::make_unique<Nvngx_Arturs>();
        break;
    case FGNvngxReplacement::Combo:
        candidate = std::make_unique<Nvngx_Combo>();
        break;
    case FGNvngxReplacement::Custom:
        candidate = std::make_unique<Nvngx_Custom>(customName);
        break;
    case FGNvngxReplacement::OpenFG:
        candidate = std::make_unique<Nvngx_OpenFG>();
        break;
    case FGNvngxReplacement::None:
    default:
        return nullptr;
    }

    if (!candidate || (!candidate->isDx12Available() && !candidate->isVulkanAvailable()))
        return nullptr;

    CachedProvider entry {};
    entry.instance = std::move(candidate);
    entry.dx12Initialized = false;
    auto [insertedIt, _] = _providerCache.emplace(key, std::move(entry));
    return &insertedIt->second;
}

IFGNvngx* Nvngx_FG::getProvider()
{
    std::lock_guard<std::recursive_mutex> providerLock(_providerMutex);

    if (_activeProviderEntry && _activeProviderEntry->instance)
        return _activeProviderEntry->instance.get();

    const auto selectedProvider = State::Instance().activeFgNvngx;
    const auto selectedCustom = State::Instance().activeFgNvngxCustomName;

    if (selectedProvider == FGNvngxReplacement::None)
        return nullptr;

    _activeProviderEntry = getOrCreateCachedProviderLocked(selectedProvider, selectedCustom);

    if (!_activeProviderEntry)
    {
        // The selected provider cannot be used, try the remaining providers as fallback, try in order
        // FGNvngxReplacement::Combo doesn't make sense to try as it's Arturs + FFX
        const FGNvngxReplacement fallbacks[] = {
            FGNvngxReplacement::Arturs,
            FGNvngxReplacement::FFX,
            FGNvngxReplacement::Nukems,
        };

        auto formatProvider = [&](FGNvngxReplacement provider)
        {
            switch (provider)
            {
            case FGNvngxReplacement::Arturs:
                return std::string("Enabler");
            case FGNvngxReplacement::FFX:
                return std::string("Nvngx FFX");
            case FGNvngxReplacement::Nukems:
                return std::string("Nukems");
            case FGNvngxReplacement::Combo:
                return std::string("Combo");
            case FGNvngxReplacement::Custom:
                return selectedCustom.empty() ? std::string("Custom") : selectedCustom;
            case FGNvngxReplacement::None:
            default:
                return std::string("???");
            }
        };

        for (const auto fallback : fallbacks)
        {
            if (fallback == selectedProvider)
                continue;

            auto* candidate = getOrCreateCachedProviderLocked(fallback, "");
            if (!candidate)
                continue;

            _activeProviderEntry = candidate;
            _fastActiveProvider.store(_activeProviderEntry->instance.get(), std::memory_order_release);

            Config::Instance()->FGNvngxReplacement.set_volatile_value(fallback);
            State::Instance().activeFgNvngx = fallback;
            State::Instance().activeFgNvngxCustomName.clear();

            const auto from = formatProvider(selectedProvider);
            const auto to = formatProvider(fallback);
            LOG_WARN("Nvngx FG provider {} is not available, falling back to {}", from, to);

            ImGui::InsertNotification({ ImGuiToastType::Warning, 20000,
                                        std::vformat(MenuLocale::Text("{} is not available.\nFalling back to {}."),
                                                     std::make_format_args(from, to))
                                            .c_str() });

            return _activeProviderEntry->instance.get();
        }

        const auto missing = formatProvider(selectedProvider);
        LOG_ERROR("Nvngx FG provider {} is not available and can't fallback", missing);
        ImGui::InsertNotification({ ImGuiToastType::Error, 20000,
                                    std::vformat(MenuLocale::Text("{} is not available and can't fallback"),
                                                 std::make_format_args(missing))
                                        .c_str() });

        Config::Instance()->FGNvngxReplacement.set_volatile_value(FGNvngxReplacement::None);
        State::Instance().activeFgNvngx = FGNvngxReplacement::None;
        State::Instance().activeFgNvngxCustomName.clear();

        _activeProviderEntry = nullptr;
        _fastActiveProvider.store(nullptr, std::memory_order_release);
        return nullptr;
    }

    _fastActiveProvider.store(_activeProviderEntry->instance.get(), std::memory_order_release);
    return _activeProviderEntry->instance.get();
}

int Nvngx_FG::getMaxFakeFramesCount()
{
    auto* provider = _fastActiveProvider.load(std::memory_order_acquire);
    if (!provider)
        provider = getProvider();

    if (!provider)
        return 0;

    return provider->getMaxFakeFramesCount();
}

bool Nvngx_FG::isDx12Available()
{
    auto* provider = getProvider();

    if (!provider)
        return false;

    return provider->isDx12Available();
}

bool Nvngx_FG::isVulkanAvailable()
{
    auto* provider = getProvider();

    if (!provider)
        return false;

    return provider->isVulkanAvailable();
}

feature_version Nvngx_FG::version()
{
    auto* provider = getProvider();

    if (!provider)
        return {};

    return provider->version();
}

feature_version Nvngx_FG::extraVersion()
{
    auto* provider = getProvider();

    if (!provider)
        return {};

    return provider->extraVersion();
}

std::string Nvngx_FG::activeProviderName()
{
    switch (State::Instance().activeFgNvngx)
    {
    case FGNvngxReplacement::Arturs:
        return "DLSS Enabler (FSR3)";
    case FGNvngxReplacement::Nukems:
        return "Nukem9 FSR3";
    case FGNvngxReplacement::FFX:
        return "FSR 3/4 FG (FFX)";
    case FGNvngxReplacement::Combo:
        return "Combo FFX + Enabler";
    case FGNvngxReplacement::Custom:
    {
        const auto& name = State::Instance().activeFgNvngxCustomName;
        if (name.empty())
            return "Custom FG";
        if (_stricmp(name.c_str(), "Apex Neural Rendering FG") == 0)
            return "Apex NR FG";
        return name;
    }
    case FGNvngxReplacement::OpenFG:
        return "OpenFG";
    case FGNvngxReplacement::None:
    default:
        return "Ninguno";
    }
}

void Nvngx_FG::setDebugView(bool enabled)
{
    auto* provider = getProvider();

    if (!provider)
        return;

    if (provider->getType() == FGNvngxReplacement::Nukems)
    {
        auto* nukemsProvider = static_cast<Nvngx_Nukems*>(provider);
        nukemsProvider->setDebugView(enabled);
    }
}

void Nvngx_FG::setInterpolatedOnly(bool enabled)
{
    auto* provider = getProvider();

    if (!provider)
        return;

    if (provider->getType() == FGNvngxReplacement::Nukems)
    {
        auto* nukemsProvider = static_cast<Nvngx_Nukems*>(provider);
        nukemsProvider->setInterpolatedOnly(enabled);
    }
}

bool Nvngx_FG::CanHotSwapTo(FGNvngxReplacement target, const std::string& customName, std::string* outReason)
{
    auto fail = [&](const char* reason) -> bool
    {
        if (outReason != nullptr)
            *outReason = reason;
        return false;
    };

    if (State::Instance().swapchainApi != DX12)
        return fail("Hot-swap NVNGX solo disponible en D3D12");

    if (State::Instance().activeFgNvngx == FGNvngxReplacement::None)
        return fail("Requiere reiniciar al salir de DLSS-G nativo");

    if (target == FGNvngxReplacement::None)
        return fail("Requiere reiniciar para usar DLSS-G nativo / NeuralHub");

    if (target == FGNvngxReplacement::OpenFG || State::Instance().activeFgNvngx == FGNvngxReplacement::OpenFG)
        return fail("OpenFG requiere reiniciar para inicializar su swapchain/pacer");

    {
        std::lock_guard<std::recursive_mutex> providerLock(_providerMutex);
        if (!_cachedD3D12Init.valid)
            return fail("NVNGX D3D12 aún no inicializado");

        const std::string key = makeProviderKey(target, customName);
        if (_providerCache.find(key) != _providerCache.end())
            return true;
    }

    if (target == FGNvngxReplacement::Custom)
    {
        const auto dllPath = FindCustomPluginDllPath(customName);
        if (dllPath.empty())
            return fail("Plugin personalizado no instalado");

        const auto dllFilename = dllPath.filename().wstring();
        if (HMODULE existing = GetModuleHandleW(dllFilename.c_str()); existing != nullptr)
        {
            wchar_t loadedBuf[MAX_PATH] {};
            if (GetModuleFileNameW(existing, loadedBuf, MAX_PATH) > 0)
            {
                if (CanonicalPathLower(std::filesystem::path(loadedBuf)) != CanonicalPathLower(dllPath))
                {
                    if (outReason != nullptr)
                    {
                        *outReason = "Conflicto de DLL ya cargada (" + wstring_to_string(dllFilename) +
                                     ") — requiere reiniciar";
                    }
                    return false;
                }
            }
        }

        // If this custom plugin ships its own libxess_fg.dll (e.g. XeMFG XMX v1.3.4.95) and another
        // libxess_fg.dll is already loaded in the process from a different directory, Windows Loader
        // would bind the wrong version until restart.
        std::error_code ec;
        const auto localXessFg = dllPath.parent_path() / L"libxess_fg.dll";
        if (std::filesystem::exists(localXessFg, ec))
        {
            if (HMODULE loadedXessFg = GetModuleHandleW(L"libxess_fg.dll"); loadedXessFg != nullptr)
            {
                wchar_t loadedBuf[MAX_PATH] {};
                if (GetModuleFileNameW(loadedXessFg, loadedBuf, MAX_PATH) > 0 &&
                    CanonicalPathLower(std::filesystem::path(loadedBuf)) != CanonicalPathLower(localXessFg))
                {
                    return fail("Otra versión de libxess_fg.dll ya está cargada — requiere reiniciar");
                }
            }
        }
    }

    return true;
}

bool Nvngx_FG::RequestHotSwap(FGNvngxReplacement target, const std::string& customName)
{
    const auto curType = State::Instance().activeFgNvngx;
    const auto curCustom = State::Instance().activeFgNvngxCustomName;
    const bool sameTarget = (target == curType) &&
                            (target != FGNvngxReplacement::Custom ||
                             _stricmp(customName.c_str(), curCustom.c_str()) == 0);

    if (sameTarget)
    {
        std::lock_guard<std::mutex> lock(_pendingMutex);
        _swapPending.store(false, std::memory_order_release);
        return true;
    }

    std::string reason;
    if (!CanHotSwapTo(target, customName, &reason))
    {
        LOG_WARN("Nvngx_FG hot-swap rejected ('{}' -> '{}'): {}", activeProviderName(),
                 formatProviderLabel(target, customName), reason);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(_pendingMutex);
        _pendingType = target;
        _pendingCustomName = (target == FGNvngxReplacement::Custom) ? customName : "";
        _pendingRequestedAtMs = Util::MillisecondsNow();
        _pendingPresentTicks = 0;
        _swapPending.store(true, std::memory_order_release);
    }

    LOG_INFO("Nvngx_FG hot-swap requested: '{}' -> '{}'", activeProviderName(),
             formatProviderLabel(target, customName));
    StreamlineHooks::requestDlssgHotSwapFlush();
    return true;
}

bool Nvngx_FG::IsHotSwapPending() { return _swapPending.load(std::memory_order_acquire); }

void Nvngx_FG::TickHotSwap(ID3D12Device* device, ID3D12CommandQueue* queue)
{
    // Optional automated test harness trigger: PUNKSCALER_TEST_NVNGX_HOTSWAP="Apex Neural Rendering FG,FFX,..."
    static const std::vector<std::pair<FGNvngxReplacement, std::string>> kTestSchedule = []()
    {
        std::vector<std::pair<FGNvngxReplacement, std::string>> out;
        char buf[1024] {};
        const DWORD len = GetEnvironmentVariableA("PUNKSCALER_TEST_NVNGX_HOTSWAP", buf, sizeof(buf));
        if (len == 0 || len >= sizeof(buf))
            return out;

        std::string raw(buf, len);
        size_t pos = 0;
        while (pos < raw.size())
        {
            size_t comma = raw.find(',', pos);
            std::string tok = (comma == std::string::npos) ? raw.substr(pos) : raw.substr(pos, comma - pos);
            pos = (comma == std::string::npos) ? raw.size() : comma + 1;
            const auto first = tok.find_first_not_of(" \t\r\n");
            const auto last = tok.find_last_not_of(" \t\r\n");
            if (first == std::string::npos)
                continue;
            tok = tok.substr(first, last - first + 1);

            if (_stricmp(tok.c_str(), "None") == 0)
                out.emplace_back(FGNvngxReplacement::None, "");
            else if (_stricmp(tok.c_str(), "FFX") == 0)
                out.emplace_back(FGNvngxReplacement::FFX, "");
            else if (_stricmp(tok.c_str(), "Combo") == 0)
                out.emplace_back(FGNvngxReplacement::Combo, "");
            else if (_stricmp(tok.c_str(), "Nukems") == 0)
                out.emplace_back(FGNvngxReplacement::Nukems, "");
            else if (_stricmp(tok.c_str(), "Arturs") == 0)
                out.emplace_back(FGNvngxReplacement::Arturs, "");
            else
                out.emplace_back(FGNvngxReplacement::Custom, tok);
        }
        return out;
    }();

    if (!kTestSchedule.empty() && !_swapPending.load(std::memory_order_acquire))
    {
        static uint64_t s_testPresentCount = 0;
        static size_t s_testStep = 0;
        ++s_testPresentCount;
        if (s_testStep < kTestSchedule.size() && s_testPresentCount >= 50 && (s_testPresentCount % 50) == 0)
        {
            const auto& [tType, tCustom] = kTestSchedule[s_testStep++];
            std::string reason;
            const bool can = CanHotSwapTo(tType, tCustom, &reason);
            LOG_INFO("Nvngx_FG hot-swap test step {}: target='{}' canHotSwap={} reason='{}'", s_testStep,
                     formatProviderLabel(tType, tCustom), can, reason);
            if (can)
            {
                Config::Instance()->FGNvngxReplacement = tType;
                Config::Instance()->FGNvngxCustomName = tCustom;
                RequestHotSwap(tType, tCustom);
            }
        }
    }

    if (!_swapPending.load(std::memory_order_acquire))
        return;

    FGNvngxReplacement targetType = FGNvngxReplacement::None;
    std::string targetCustomName;
    bool readyToSwap = false;

    {
        std::lock_guard<std::mutex> lock(_pendingMutex);
        if (!_swapPending.load(std::memory_order_acquire))
            return;

        ++_pendingPresentTicks;
        const double elapsedMs = Util::MillisecondsNow() - _pendingRequestedAtMs;
        const bool dlssgPaused = (State::Instance().dlssgLastSetMode == sl::DLSSGMode::eOff);

        // Wait BOTH >=4 Present ticks AND >=100 ms in eOff so Streamline finishes any in-flight 4x/6x
        // multi-frame burst and flushes its async present queue before releasing the old provider.
        // (At 4x ~240 FPS, 2 Present ticks is only ~8 ms — mid-burst!)
        if (_pendingPresentTicks >= 4 && elapsedMs >= 100.0 && (dlssgPaused || elapsedMs >= 180.0))
        {
            targetType = _pendingType;
            targetCustomName = _pendingCustomName;
            readyToSwap = true;
        }
    }

    if (!readyToSwap)
        return;

    // Drain D3D12 command queue before releasing old provider feature handles so no GPU work
    // references old provider textures/buffers/PSOs.
    ID3D12Device* drainDevice = device ? device : _cachedD3D12Init.device;
    WaitForD3D12QueueIdle(drainDevice, queue);

    bool swapped = false;
    std::string oldName;
    std::string newName;
    int newMaxFakeFrames = 1;
    size_t pendingHandles = 0;

    {
        std::unique_lock<std::shared_mutex> swapLock(_swapMutex);
        std::lock_guard<std::recursive_mutex> providerLock(_providerMutex);

        if (!_swapPending.load(std::memory_order_acquire))
            return;

        oldName = activeProviderName();
        newName = formatProviderLabel(targetType, targetCustomName);

        auto rollback = [&](const char* reason)
        {
            LOG_ERROR("Nvngx_FG hot-swap failed ('{}' -> '{}'): {}. Rolling back.", oldName, newName, reason);
            Config::Instance()->FGNvngxReplacement = State::Instance().activeFgNvngx;
            Config::Instance()->FGNvngxCustomName = State::Instance().activeFgNvngxCustomName;
            _swapPending.store(false, std::memory_order_release);
            ImGui::InsertNotification({ ImGuiToastType::Error, 8000,
                                        std::format("Hot-swap FG falló ({}): restaurado {}", newName, oldName).c_str() });
        };

        CachedProvider* newEntry = getOrCreateCachedProviderLocked(targetType, targetCustomName);
        if (newEntry == nullptr || !newEntry->instance || !newEntry->instance->isDx12Available())
        {
            rollback("proveedor no disponible en D3D12");
        }
        else
        {
            bool initOk = true;
            if (!newEntry->dx12Initialized && _cachedD3D12Init.valid)
            {
                NVSDK_NGX_FeatureCommonInfo localInfo = _cachedD3D12Init.featureInfo;
                if (_cachedD3D12Init.hasFeatureInfo)
                {
                    localInfo.PathListInfo.Path = _cachedD3D12Init.featurePathsPtrs.empty()
                                                      ? nullptr
                                                      : _cachedD3D12Init.featurePathsPtrs.data();
                    localInfo.PathListInfo.Length =
                        static_cast<unsigned int>(_cachedD3D12Init.featurePathsPtrs.size());
                }
                const NVSDK_NGX_FeatureCommonInfo* infoPtr = _cachedD3D12Init.hasFeatureInfo ? &localInfo : nullptr;
                const wchar_t* dataPathPtr = _cachedD3D12Init.appDataPath.c_str();

                DlssNr::Submission::SuppressProxyWrap suppressProxyWrap {};
                NVSDK_NGX_Result initRes = NVSDK_NGX_Result_Fail;
                if (_cachedD3D12Init.usedExt)
                {
                    initRes = newEntry->instance->D3D12_Init_Ext(_cachedD3D12Init.appId, dataPathPtr,
                                                                 _cachedD3D12Init.device, _cachedD3D12Init.sdkVersion,
                                                                 infoPtr);
                }
                else
                {
                    initRes = newEntry->instance->D3D12_Init(_cachedD3D12Init.appId, dataPathPtr,
                                                             _cachedD3D12Init.device, infoPtr,
                                                             _cachedD3D12Init.sdkVersion);
                }

                if (initRes != NVSDK_NGX_Result_Success)
                {
                    LOG_ERROR("Nvngx_FG hot-swap: D3D12_Init for '{}' returned 0x{:X}", newName,
                              static_cast<unsigned>(initRes));
                    initOk = false;
                }
                else
                {
                    newEntry->dx12Initialized = true;
                    NVNGX_Parameters warmupParams(DX12, false);
                    newEntry->instance->D3D12_PopulateParameters_Impl(&warmupParams);
                }
            }

            if (!initOk)
            {
                rollback("error en D3D12_Init");
            }
            else
            {
                IFGNvngx* oldInstance = _activeProviderEntry ? _activeProviderEntry->instance.get() : nullptr;

                {
                    DlssNr::Submission::SuppressProxyWrap suppressProxyWrap {};
                    for (Nvngx_FG_Handle* h : _activeHandles)
                    {
                        if (!h)
                            continue;
                        std::unique_lock<std::shared_mutex> hLock(h->handleMutex);
                        if (oldInstance && h->nativeHandle != nullptr)
                        {
                            oldInstance->D3D12_ReleaseFeature(h->nativeHandle);
                            h->nativeHandle = nullptr;
                        }
                        h->needsRecreate.store(true, std::memory_order_release);
                        h->forceResetFrames.store(2, std::memory_order_release);
                    }
                }

                _activeProviderEntry = newEntry;
                _fastActiveProvider.store(newEntry->instance.get(), std::memory_order_release);
                State::Instance().activeFgNvngx = targetType;
                State::Instance().activeFgNvngxCustomName =
                    (targetType == FGNvngxReplacement::Custom) ? targetCustomName : "";

                newMaxFakeFrames = newEntry->instance->getMaxFakeFramesCount();
                if (newMaxFakeFrames > 0 && newMaxFakeFrames < 8)
                {
                    State::Instance().dlssgMfgMax = newMaxFakeFrames;
                }

                State::Instance().dlssgDetectedInterpolationCount = 0;
                ReflexHooks::setDlssgFrameCount(0);

                pendingHandles = _activeHandles.size();
                _swapPending.store(false, std::memory_order_release);
                swapped = true;

                LOG_INFO("Nvngx_FG hot-swap completed: '{}' -> '{}' (maxFakeFrames={}, activeHandles={})", oldName,
                         newName, newMaxFakeFrames, pendingHandles);
            }
        }
    }

    // Resume Streamline DLSS-G cleanly AFTER releasing _swapMutex/_providerMutex.
    StreamlineHooks::onDlssgHotSwapCompleted();

    if (swapped)
    {
        ImGui::InsertNotification({ ImGuiToastType::Success, 4000,
                                    std::format("Proveedor FG → {} ({}× máx. · En vivo)", newName,
                                                (std::max)(newMaxFakeFrames, 1) + 1)
                                        .c_str() });
    }
}

NVSDK_NGX_Result Nvngx_FG::D3D12_Init(unsigned long long InApplicationId, const wchar_t* InApplicationDataPath,
                                      ID3D12Device* InDevice, const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo,
                                      NVSDK_NGX_Version InSDKVersion)
{
    std::lock_guard<std::recursive_mutex> providerLock(_providerMutex);
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    if (_activeProviderEntry && _activeProviderEntry->dx12Initialized && _cachedD3D12Init.valid &&
        _cachedD3D12Init.device == InDevice)
    {
        return NVSDK_NGX_Result_Success;
    }

    _cachedD3D12Init.valid = (InDevice != nullptr);
    _cachedD3D12Init.usedExt = false;
    _cachedD3D12Init.appId = InApplicationId;
    _cachedD3D12Init.appDataPath = InApplicationDataPath ? std::wstring(InApplicationDataPath) : std::wstring();
    _cachedD3D12Init.device = InDevice;
    _cachedD3D12Init.sdkVersion = InSDKVersion;
    _cachedD3D12Init.hasFeatureInfo = (InFeatureInfo != nullptr);
    _cachedD3D12Init.featurePathsStorage.clear();
    _cachedD3D12Init.featurePathsPtrs.clear();
    if (InFeatureInfo != nullptr)
    {
        _cachedD3D12Init.featureInfo = *InFeatureInfo;
        for (unsigned int i = 0; i < InFeatureInfo->PathListInfo.Length; ++i)
        {
            if (InFeatureInfo->PathListInfo.Path && InFeatureInfo->PathListInfo.Path[i])
                _cachedD3D12Init.featurePathsStorage.emplace_back(InFeatureInfo->PathListInfo.Path[i]);
        }
        for (const auto& s : _cachedD3D12Init.featurePathsStorage)
            _cachedD3D12Init.featurePathsPtrs.push_back(s.c_str());
    }

    DlssNr::Submission::SuppressProxyWrap suppressProxyWrap {};
    auto res = provider->D3D12_Init(InApplicationId, InApplicationDataPath, InDevice, InFeatureInfo, InSDKVersion);
    if (res == NVSDK_NGX_Result_Success && _activeProviderEntry)
        _activeProviderEntry->dx12Initialized = true;
    else if (res != NVSDK_NGX_Result_Success)
        _cachedD3D12Init.valid = false;
    return res;
}

NVSDK_NGX_Result Nvngx_FG::D3D12_Init_Ext(unsigned long long InApplicationId, const wchar_t* InApplicationDataPath,
                                          ID3D12Device* InDevice, NVSDK_NGX_Version InSDKVersion,
                                          const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo)
{
    std::lock_guard<std::recursive_mutex> providerLock(_providerMutex);
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    if (_activeProviderEntry && _activeProviderEntry->dx12Initialized && _cachedD3D12Init.valid &&
        _cachedD3D12Init.device == InDevice)
    {
        return NVSDK_NGX_Result_Success;
    }

    _cachedD3D12Init.valid = (InDevice != nullptr);
    _cachedD3D12Init.usedExt = true;
    _cachedD3D12Init.appId = InApplicationId;
    _cachedD3D12Init.appDataPath = InApplicationDataPath ? std::wstring(InApplicationDataPath) : std::wstring();
    _cachedD3D12Init.device = InDevice;
    _cachedD3D12Init.sdkVersion = InSDKVersion;
    _cachedD3D12Init.hasFeatureInfo = (InFeatureInfo != nullptr);
    _cachedD3D12Init.featurePathsStorage.clear();
    _cachedD3D12Init.featurePathsPtrs.clear();
    if (InFeatureInfo != nullptr)
    {
        _cachedD3D12Init.featureInfo = *InFeatureInfo;
        for (unsigned int i = 0; i < InFeatureInfo->PathListInfo.Length; ++i)
        {
            if (InFeatureInfo->PathListInfo.Path && InFeatureInfo->PathListInfo.Path[i])
                _cachedD3D12Init.featurePathsStorage.emplace_back(InFeatureInfo->PathListInfo.Path[i]);
        }
        for (const auto& s : _cachedD3D12Init.featurePathsStorage)
            _cachedD3D12Init.featurePathsPtrs.push_back(s.c_str());
    }

    DlssNr::Submission::SuppressProxyWrap suppressProxyWrap {};
    auto res = provider->D3D12_Init_Ext(InApplicationId, InApplicationDataPath, InDevice, InSDKVersion, InFeatureInfo);
    if (res == NVSDK_NGX_Result_Success && _activeProviderEntry)
        _activeProviderEntry->dx12Initialized = true;
    else if (res != NVSDK_NGX_Result_Success)
        _cachedD3D12Init.valid = false;
    return res;
}

NVSDK_NGX_Result Nvngx_FG::D3D12_Shutdown()
{
    std::unique_lock<std::shared_mutex> swapLock(_swapMutex);
    std::lock_guard<std::recursive_mutex> providerLock(_providerMutex);

    _swapPending.store(false, std::memory_order_release);
    _cachedD3D12Init.valid = false;

    if (!_activeProviderEntry && _providerCache.empty())
        return NVSDK_NGX_Result_Fail;

    DlssNr::Submission::SuppressProxyWrap suppressProxyWrap {};
    NVSDK_NGX_Result lastRes = NVSDK_NGX_Result_Success;
    for (auto& [key, entry] : _providerCache)
    {
        if (entry.instance && entry.dx12Initialized)
        {
            lastRes = entry.instance->D3D12_Shutdown();
            entry.dx12Initialized = false;
        }
    }
    return lastRes;
}

NVSDK_NGX_Result Nvngx_FG::D3D12_Shutdown1(ID3D12Device* InDevice)
{
    std::unique_lock<std::shared_mutex> swapLock(_swapMutex);
    std::lock_guard<std::recursive_mutex> providerLock(_providerMutex);

    _swapPending.store(false, std::memory_order_release);
    _cachedD3D12Init.valid = false;

    if (!_activeProviderEntry && _providerCache.empty())
        return NVSDK_NGX_Result_Fail;

    DlssNr::Submission::SuppressProxyWrap suppressProxyWrap {};
    NVSDK_NGX_Result lastRes = NVSDK_NGX_Result_Success;
    for (auto& [key, entry] : _providerCache)
    {
        if (entry.instance && entry.dx12Initialized)
        {
            lastRes = entry.instance->D3D12_Shutdown1(InDevice);
            entry.dx12Initialized = false;
        }
    }
    return lastRes;
}

NVSDK_NGX_Result Nvngx_FG::D3D12_GetScratchBufferSize(NVSDK_NGX_Feature InFeatureId,
                                                      const NVSDK_NGX_Parameter* InParameters, size_t* OutSizeInBytes)
{
    std::shared_lock<std::shared_mutex> swapLock(_swapMutex);
    auto* provider = _fastActiveProvider.load(std::memory_order_acquire);
    if (!provider)
        provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    return provider->D3D12_GetScratchBufferSize(InFeatureId, InParameters, OutSizeInBytes);
}

NVSDK_NGX_Result Nvngx_FG::D3D12_CreateFeature(ID3D12GraphicsCommandList* InCmdList, NVSDK_NGX_Feature InFeatureID,
                                               NVSDK_NGX_Parameter* InParameters, NVSDK_NGX_Handle** OutHandle)
{
    std::unique_lock<std::shared_mutex> swapLock(_swapMutex);
    std::lock_guard<std::recursive_mutex> providerLock(_providerMutex);

    if (!OutHandle)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;

    // A failed create leaves no handle, its callers can check it
    *OutHandle = nullptr;
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    auto proxyHandle = new Nvngx_FG_Handle(lastIdCreated++ + NVNGX_PROVIDER_ID_OFFSET);
    proxyHandle->featureId = InFeatureID;
    proxyHandle->createParams = CloneNGXParameters(InParameters, DX12);

    NVSDK_NGX_Result result = NVSDK_NGX_Result_Fail;
    {
        std::scoped_lock lock(proxyHandle->handleMutex);
        DlssNr::Submission::SuppressProxyWrap suppressProxyWrap {};
        auto* nativeCmdList = UnwrapFgCommandList(InCmdList);

        result = provider->D3D12_CreateFeature(nativeCmdList, InFeatureID, InParameters, &proxyHandle->nativeHandle);
    }

    if (result == NVSDK_NGX_Result_Success)
    {
        _activeHandles.push_back(proxyHandle);
        *OutHandle = (NVSDK_NGX_Handle*) proxyHandle;
    }
    else
    {
        *OutHandle = nullptr;
        delete proxyHandle;
    }

    return result;
}

NVSDK_NGX_Result Nvngx_FG::D3D12_ReleaseFeature(NVSDK_NGX_Handle* InHandle)
{
    std::unique_lock<std::shared_mutex> swapLock(_swapMutex);
    std::lock_guard<std::recursive_mutex> providerLock(_providerMutex);
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    if (!InHandle)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;

    if (InHandle->Id < NVNGX_PROVIDER_ID_OFFSET)
        return NVSDK_NGX_Result_FAIL_FeatureNotFound;

    auto* ourHandle = (Nvngx_FG_Handle*) InHandle;
    _activeHandles.erase(std::remove(_activeHandles.begin(), _activeHandles.end(), ourHandle), _activeHandles.end());

    NVSDK_NGX_Result result = NVSDK_NGX_Result_Success;
    {
        std::scoped_lock lock(ourHandle->handleMutex);
        if (ourHandle->nativeHandle != nullptr)
        {
            DlssNr::Submission::SuppressProxyWrap suppressProxyWrap {};
            result = provider->D3D12_ReleaseFeature(ourHandle->nativeHandle);
            ourHandle->nativeHandle = nullptr;
        }
    }

    delete ourHandle;

    return result;
}

NVSDK_NGX_Result Nvngx_FG::D3D12_GetFeatureRequirements(IDXGIAdapter* Adapter,
                                                        const NVSDK_NGX_FeatureDiscoveryInfo* FeatureDiscoveryInfo,
                                                        NVSDK_NGX_FeatureRequirement* OutSupported)
{
    std::shared_lock<std::shared_mutex> swapLock(_swapMutex);
    auto* provider = _fastActiveProvider.load(std::memory_order_acquire);
    if (!provider)
        provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    DlssNr::Submission::SuppressProxyWrap suppressProxyWrap {};
    return provider->D3D12_GetFeatureRequirements(Adapter, FeatureDiscoveryInfo, OutSupported);
}

NVSDK_NGX_Result Nvngx_FG::D3D12_EvaluateFeature(ID3D12GraphicsCommandList* InCmdList,
                                                 const NVSDK_NGX_Handle* InFeatureHandle,
                                                 NVSDK_NGX_Parameter* InParameters,
                                                 PFN_NVSDK_NGX_ProgressCallback InCallback)
{
    std::shared_lock<std::shared_mutex> swapLock(_swapMutex);
    auto* provider = _fastActiveProvider.load(std::memory_order_acquire);
    if (!provider)
        provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    if (!InFeatureHandle)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;

    if (InFeatureHandle->Id < NVNGX_PROVIDER_ID_OFFSET)
        return NVSDK_NGX_Result_FAIL_FeatureNotFound;

    auto* ourHandle = (Nvngx_FG_Handle*) InFeatureHandle;
    DlssNr::Submission::SuppressProxyWrap suppressProxyWrap {};
    auto* nativeCmdList = UnwrapFgCommandList(InCmdList);

    uint32_t frameIndex = 1;
    InParameters->Get("DLSSG.MultiFrameIndex", &frameIndex);

    if (ourHandle->needsRecreate.load(std::memory_order_acquire))
    {
        // Never recreate mid-MFG burst (e.g. index 2 of 3): wait cleanly for index 1 of the next real frame
        // so the new provider starts with valid history + DLSSG.Reset = 1.
        if (frameIndex > 1)
            return NVSDK_NGX_Result_Success;

        std::unique_lock<std::shared_mutex> recreateLock(ourHandle->handleMutex);
        if (ourHandle->needsRecreate.load(std::memory_order_acquire))
        {
            // Pass a fresh clone so provider mutations during CreateFeature never pollute future hot-swaps.
            auto freshCreateParams = ourHandle->createParams
                                         ? CloneNGXParameters(ourHandle->createParams.get(), DX12)
                                         : CloneNGXParameters(InParameters, DX12);
            auto createRes = provider->D3D12_CreateFeature(nativeCmdList, ourHandle->featureId,
                                                           freshCreateParams.get(), &ourHandle->nativeHandle);
            ourHandle->needsRecreate.store(false, std::memory_order_release);
            if (createRes != NVSDK_NGX_Result_Success || ourHandle->nativeHandle == nullptr)
            {
                LOG_ERROR("Nvngx_FG hot-swap recreate D3D12_CreateFeature failed for '{}' (res=0x{:X})",
                          activeProviderName(), static_cast<unsigned>(createRes));
                ourHandle->nativeHandle = nullptr;
                return (createRes != NVSDK_NGX_Result_Success) ? createRes : NVSDK_NGX_Result_Fail;
            }
            LOG_INFO("Nvngx_FG hot-swap recreated feature handle {} on '{}'", ourHandle->id, activeProviderName());
        }
    }

    std::shared_lock<std::shared_mutex> lock(ourHandle->handleMutex);
    if (ourHandle->nativeHandle == nullptr)
        return NVSDK_NGX_Result_Fail;

    // Protect 2x-only providers (FFX / Nukem9) if Streamline sends a stale MultiFrameCount/Index > 1 during swap.
    const int providerMaxFakeFrames = provider->getMaxFakeFramesCount();
    if (providerMaxFakeFrames > 0)
    {
        if (frameIndex > static_cast<uint32_t>(providerMaxFakeFrames))
            return NVSDK_NGX_Result_Success;

        int mfCount = 1;
        if (InParameters->Get("DLSSG.MultiFrameCount", &mfCount) == NVSDK_NGX_Result_Success &&
            mfCount > providerMaxFakeFrames)
        {
            InParameters->Set("DLSSG.MultiFrameCount", providerMaxFakeFrames);
        }
    }

    // Apply temporal reset only at the start of a real frame (MultiFrameIndex <= 1), never mid-MFG sub-frame.
    if (frameIndex <= 1)
    {
        int prevReset = ourHandle->forceResetFrames.load(std::memory_order_acquire);
        while (prevReset > 0 &&
               !ourHandle->forceResetFrames.compare_exchange_weak(prevReset, prevReset - 1, std::memory_order_acq_rel))
        {
        }
        if (prevReset > 0)
            InParameters->Set("DLSSG.Reset", 1);
    }

    const bool quirkFixup = (State::Instance().gameQuirks & GameQuirk::FSRFGHudlessMismatchFixup) &&
                            !Config::Instance()->NvngxFGSkipHudlessFixup.value_or_default();
    bool applyHudCutoff = Config::Instance()->FGHudCutoff.value_or_default() > 0.0f || quirkFixup;

    if (applyHudCutoff && frameIndex == 1)
    {
        ID3D12Resource* presentWithHud = nullptr;
        InParameters->Get("DLSSG.Backbuffer", &presentWithHud);
        auto presentWithHudState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

        ID3D12Resource* hudlessResource = nullptr;
        InParameters->Get("DLSSG.HUDLess", &hudlessResource);
        auto hudlessState = D3D12_RESOURCE_STATE_COPY_DEST;

        auto device = State::Instance().currentD3D12Device;

        if (presentWithHud && hudlessResource && device)
        {
            if (_hudCopyDx12.get() == nullptr)
                _hudCopyDx12 = std::make_unique<HudCopy_Dx12>("HudCopy", device);

            if (auto hudCopy = _hudCopyDx12.get(); hudCopy && hudCopy->IsInit())
            {
                // In Cyberprank - DLSSG has noise issues, FSR FG has noise + vignetting
                // In Death Stranding 2 - DLSSG has wrong colormapping it seems, FSR FG is fine
                const bool isCyberpunk = State::Instance().gameQuirks[GameQuirk::CyberpunkHudlessState];
                float hudDetectionThreshold = 0.03f;

                if (isCyberpunk && State::Instance().activeFgInput != FGInput::FSRFG)
                    hudDetectionThreshold = 0.01f;

                if (Config::Instance()->FGHudCutoff.value_or_default() > 0.0f)
                    hudDetectionThreshold = Config::Instance()->FGHudCutoff.value_or_default() / 10.0f;

                hudCopy->Dispatch(nativeCmdList, hudlessResource, presentWithHud, hudlessState, presentWithHudState,
                                  hudDetectionThreshold);
            }
        }
        else
        {
            LOG_WARN("Couldn't run hudless fixup");
        }
    }

    if (Config::Instance()->NvngxFGDisableHudless.value_or_default())
        InParameters->Set("DLSSG.HUDLess", (void*) nullptr);

    const auto evalRes = provider->D3D12_EvaluateFeature(nativeCmdList, ourHandle->nativeHandle, InParameters, InCallback);
    if (evalRes == NVSDK_NGX_Result_Success && frameIndex <= 1)
        State::Instance().nvngxFgRealFrameCounter.fetch_add(1, std::memory_order_relaxed);
    return evalRes;
}

NVSDK_NGX_Result Nvngx_FG::D3D12_PopulateParameters_Impl(NVSDK_NGX_Parameter* InParameters)
{
    std::shared_lock<std::shared_mutex> swapLock(_swapMutex);
    auto* provider = _fastActiveProvider.load(std::memory_order_acquire);
    if (!provider)
        provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    return provider->D3D12_PopulateParameters_Impl(InParameters);
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_Init(unsigned long long InApplicationId, const wchar_t* InApplicationDataPath,
                                       VkInstance InInstance, VkPhysicalDevice InPD, VkDevice InDevice,
                                       PFN_vkGetInstanceProcAddr InGIPA, PFN_vkGetDeviceProcAddr InGDPA,
                                       const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo, NVSDK_NGX_Version InSDKVersion)
{
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    if (!_hudCopyVk)
        _hudCopyVk = std::make_unique<HudCopy_Vk>("HudCopy", InDevice, InPD);

    return provider->VULKAN_Init(InApplicationId, InApplicationDataPath, InInstance, InPD, InDevice, InGIPA, InGDPA,
                                 InFeatureInfo, InSDKVersion);
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_Init_Ext(unsigned long long InApplicationId, const wchar_t* InApplicationDataPath,
                                           VkInstance InInstance, VkPhysicalDevice InPD, VkDevice InDevice,
                                           NVSDK_NGX_Version InSDKVersion,
                                           const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo)
{
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    if (!_hudCopyVk)
        _hudCopyVk = std::make_unique<HudCopy_Vk>("HudCopy", InDevice, InPD);

    return provider->VULKAN_Init_Ext(InApplicationId, InApplicationDataPath, InInstance, InPD, InDevice, InSDKVersion,
                                     InFeatureInfo);
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_Init_Ext2(unsigned long long InApplicationId, const wchar_t* InApplicationDataPath,
                                            VkInstance InInstance, VkPhysicalDevice InPD, VkDevice InDevice,
                                            PFN_vkGetInstanceProcAddr InGIPA, PFN_vkGetDeviceProcAddr InGDPA,
                                            NVSDK_NGX_Version InSDKVersion,
                                            const NVSDK_NGX_FeatureCommonInfo* InFeatureInfo)
{
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    if (!_hudCopyVk)
        _hudCopyVk = std::make_unique<HudCopy_Vk>("HudCopy", InDevice, InPD);

    return provider->VULKAN_Init_Ext2(InApplicationId, InApplicationDataPath, InInstance, InPD, InDevice, InGIPA,
                                      InGDPA, InSDKVersion, InFeatureInfo);
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_Shutdown()
{
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    return provider->VULKAN_Shutdown();
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_Shutdown1(VkDevice InDevice)
{
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    return provider->VULKAN_Shutdown1(InDevice);
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_GetScratchBufferSize(NVSDK_NGX_Feature InFeatureId,
                                                       const NVSDK_NGX_Parameter* InParameters, size_t* OutSizeInBytes)
{
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    return provider->VULKAN_GetScratchBufferSize(InFeatureId, InParameters, OutSizeInBytes);
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_CreateFeature(VkCommandBuffer InCmdBuffer, NVSDK_NGX_Feature InFeatureID,
                                                NVSDK_NGX_Parameter* InParameters, NVSDK_NGX_Handle** OutHandle)
{
    if (!OutHandle)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;

    // A failed create leaves no handle, its callers can check it
    *OutHandle = nullptr;

    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    auto proxyHandle = new Nvngx_FG_Handle(lastIdCreated++ + NVNGX_PROVIDER_ID_OFFSET);
    auto result = provider->VULKAN_CreateFeature(InCmdBuffer, InFeatureID, InParameters, &proxyHandle->nativeHandle);

    if (result == NVSDK_NGX_Result_Success)
    {
        *OutHandle = (NVSDK_NGX_Handle*) proxyHandle;
    }
    else
    {
        *OutHandle = nullptr;
        delete proxyHandle;
    }

    return result;
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_CreateFeature1(VkDevice InDevice, VkCommandBuffer InCmdList,
                                                 NVSDK_NGX_Feature InFeatureID, NVSDK_NGX_Parameter* InParameters,
                                                 NVSDK_NGX_Handle** OutHandle)
{
    if (!OutHandle)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;

    // A failed create leaves no handle, its callers can check it
    *OutHandle = nullptr;

    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    auto proxyHandle = new Nvngx_FG_Handle(lastIdCreated++ + NVNGX_PROVIDER_ID_OFFSET);
    auto result =
        provider->VULKAN_CreateFeature1(InDevice, InCmdList, InFeatureID, InParameters, &proxyHandle->nativeHandle);

    if (result == NVSDK_NGX_Result_Success)
    {
        *OutHandle = (NVSDK_NGX_Handle*) proxyHandle;
    }
    else
    {
        *OutHandle = nullptr;
        delete proxyHandle;
    }

    return result;
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_ReleaseFeature(NVSDK_NGX_Handle* InHandle)
{
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    if (!InHandle)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;

    if (InHandle->Id < NVNGX_PROVIDER_ID_OFFSET)
        return NVSDK_NGX_Result_FAIL_FeatureNotFound;

    auto* ourHandle = (Nvngx_FG_Handle*) InHandle;
    NVSDK_NGX_Result result = NVSDK_NGX_Result_Success;
    {
        std::scoped_lock lock(ourHandle->handleMutex);
        if (ourHandle->nativeHandle != nullptr)
        {
            result = provider->VULKAN_ReleaseFeature(ourHandle->nativeHandle);
            ourHandle->nativeHandle = nullptr;
        }
    }

    delete ourHandle;

    return result;
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_GetFeatureRequirements(const VkInstance Instance,
                                                         const VkPhysicalDevice PhysicalDevice,
                                                         const NVSDK_NGX_FeatureDiscoveryInfo* FeatureDiscoveryInfo,
                                                         NVSDK_NGX_FeatureRequirement* OutSupported)
{
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    return provider->VULKAN_GetFeatureRequirements(Instance, PhysicalDevice, FeatureDiscoveryInfo, OutSupported);
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_EvaluateFeature(VkCommandBuffer InCmdList, const NVSDK_NGX_Handle* InFeatureHandle,
                                                  NVSDK_NGX_Parameter* InParameters,
                                                  PFN_NVSDK_NGX_ProgressCallback InCallback)
{
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    if (!InFeatureHandle)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;

    if (InFeatureHandle->Id < NVNGX_PROVIDER_ID_OFFSET)
        return NVSDK_NGX_Result_FAIL_FeatureNotFound;

    Nvngx_FG_Handle* ourHandle = (Nvngx_FG_Handle*) InFeatureHandle;
    std::shared_lock lock(ourHandle->handleMutex);

    const bool quirkFixup = (State::Instance().gameQuirks & GameQuirk::FSRFGHudlessMismatchFixup) &&
                            !Config::Instance()->NvngxFGSkipHudlessFixup.value_or_default();
    bool applyHudCutoff = Config::Instance()->FGHudCutoff.value_or_default() > 0.0f || quirkFixup;

    uint32_t frameIndex = 1;
    InParameters->Get("DLSSG.MultiFrameIndex", &frameIndex);

    if (applyHudCutoff && frameIndex == 1)
    {
        NVSDK_NGX_Resource_VK* presentWithHud = nullptr;
        InParameters->Get("DLSSG.Backbuffer", (void**) &presentWithHud);
        VkImageLayout presentWithHudLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        NVSDK_NGX_Resource_VK* hudlessResource = nullptr;
        InParameters->Get("DLSSG.HUDLess", (void**) &hudlessResource);
        VkImageLayout hudlessLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

        if (presentWithHud && hudlessResource)
        {
            if (auto hudCopy = _hudCopyVk.get(); hudCopy && hudCopy->IsInit())
            {
                float hudDetectionThreshold = 0.03f;

                if (Config::Instance()->FGHudCutoff.value_or_default() > 0.0f)
                    hudDetectionThreshold = Config::Instance()->FGHudCutoff.value_or_default() / 10.0f;

                VkImageInfo presentWithHudInfo = *(VkImageInfo*) &presentWithHud->Resource.ImageViewInfo;
                VkImageInfo hudlessResourceInfo = *(VkImageInfo*) &hudlessResource->Resource.ImageViewInfo;

                hudCopy->Dispatch(InCmdList, hudlessResourceInfo, hudlessLayout, presentWithHudInfo,
                                  presentWithHudLayout, hudDetectionThreshold);
            }
        }
        else
        {
            LOG_WARN("Couldn't run hudless fixup");
        }
    }

    if (Config::Instance()->NvngxFGDisableHudless.value_or_default())
        InParameters->Set("DLSSG.HUDLess", (void*) nullptr);

    // LOG_TRACE("Handle received from the game: {:X}", (uint64_t) InFeatureHandle);

    const auto evalRes = provider->VULKAN_EvaluateFeature(InCmdList, ourHandle->nativeHandle, InParameters, InCallback);
    if (evalRes == NVSDK_NGX_Result_Success && frameIndex <= 1)
        State::Instance().nvngxFgRealFrameCounter.fetch_add(1, std::memory_order_relaxed);
    return evalRes;
}

NVSDK_NGX_Result Nvngx_FG::VULKAN_PopulateParameters_Impl(NVSDK_NGX_Parameter* InParameters)
{
    auto* provider = getProvider();

    if (!provider)
        return NVSDK_NGX_Result_Fail;

    return provider->VULKAN_PopulateParameters_Impl(InParameters);
}
