#include "pch.h"
#include "Nvngx_Custom.h"

#include <Config.h>
#include <Util.h>
#include <plugins/PluginApi.h>
#include <proxies/Ntdll_Proxy.h>
#include <proxies/XeFG_Proxy.h>
#include <proxies/XeLL_Proxy.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <sstream>

namespace
{
std::atomic<HMODULE> g_bundledXeFGModule { nullptr };
int ParseCustomMaxGenerated(const std::filesystem::path& dlssgDir)
{
    std::error_code ec;
    struct IniRule
    {
        const wchar_t* filename;
        const char* keyName;
    };
    static constexpr IniRule kRules[] = {
        { L"nr_fg.ini", "max_generated" },
        { L"helixsr.ini", "MaxGeneratedFrames" },
    };

    for (const auto& rule : kRules)
    {
        const auto iniPath = dlssgDir / rule.filename;
        if (!std::filesystem::exists(iniPath, ec))
            continue;

        std::ifstream f(iniPath);
        std::string line;
        while (std::getline(f, line))
        {
            auto pos = line.find_first_of(";#");
            if (pos != std::string::npos)
                line.erase(pos);
            auto eq = line.find('=');
            if (eq == std::string::npos)
                continue;
            std::string key = line.substr(0, eq);
            std::string val = line.substr(eq + 1);
            auto trim = [](std::string& s)
            {
                const auto first = s.find_first_not_of(" \t\r\n");
                const auto last = s.find_last_not_of(" \t\r\n");
                s = (first == std::string::npos) ? "" : s.substr(first, last - first + 1);
            };
            trim(key);
            trim(val);
            if (_stricmp(key.c_str(), rule.keyName) == 0)
            {
                try
                {
                    const int parsed = std::stoi(val);
                    return std::clamp(parsed, 1, 5);
                }
                catch (...)
                {
                }
            }
        }
    }
    return 3;
}

std::filesystem::path FindDlssgDllInDir(const std::filesystem::path& dlssgDir)
{
    std::error_code ec;
    static constexpr const wchar_t* kCandidates[] = {
        L"nvngx_dlssg.dll",
        L"dlssg_to_xefg_intel_is_better.dll",
        L"dlssg_to_fsr3_amd_is_better.dll",
        L"amdnr_dlssg_fsr3.dll",
    };

    for (const wchar_t* name : kCandidates)
    {
        const auto p = dlssgDir / name;
        if (std::filesystem::exists(p, ec))
            return p;
    }

    return {};
}
} // namespace

std::vector<CustomNvngxFgPlugin> Nvngx_Custom::DiscoverPlugins()
{
    std::vector<CustomNvngxFgPlugin> found;
    const auto dllDir = Util::DllPath().parent_path();

    std::vector<std::filesystem::path> roots = {
        dllDir / L"OptiScaler" / L"custom",
        dllDir / L"custom",
    };

    if (Config::Instance()->MainDllPath.has_value())
    {
        const auto configured = std::filesystem::path(Config::Instance()->MainDllPath.value()) / L"custom";
        roots.insert(roots.begin(), configured);
    }

    std::error_code ec;
    for (const auto& root : roots)
    {
        if (!std::filesystem::exists(root, ec) || !std::filesystem::is_directory(root, ec))
            continue;

        for (const auto& entry : std::filesystem::directory_iterator(root, ec))
        {
            if (!entry.is_directory(ec))
                continue;

            const auto name = wstring_to_string(entry.path().filename().wstring());
            if (name.empty())
                continue;

            bool alreadySeen = false;
            for (const auto& existing : found)
            {
                if (_stricmp(existing.name.c_str(), name.c_str()) == 0)
                {
                    alreadySeen = true;
                    break;
                }
            }
            if (alreadySeen)
                continue;

            const auto dlssgDir = entry.path() / L"dlssg";
            std::filesystem::path target = FindDlssgDllInDir(dlssgDir);
            if (target.empty())
                target = FindDlssgDllInDir(entry.path());
            if (target.empty())
                continue;

            CustomNvngxFgPlugin plugin;
            plugin.name = name;
            plugin.dllPath = target;
            plugin.maxFakeFrames = ParseCustomMaxGenerated(target.parent_path());
            // XeMFG XMX / DLSSG-XeFG / Apex / HelixSR-FG custom providers can target MFG up to 6x (5 generated frames)
            if (std::filesystem::exists(target.parent_path() / L"xefg_mfg_programs", ec) ||
                _stricmp(name.c_str(), "XeMFG XMX") == 0 || _stricmp(name.c_str(), "DLSSG-XeFG") == 0 ||
                _stricmp(name.c_str(), "HelixSR-FG") == 0)
            {
                plugin.maxFakeFrames = (std::max)(plugin.maxFakeFrames, 5);
            }
            found.push_back(std::move(plugin));
        }
    }

    std::sort(found.begin(), found.end(),
              [](const CustomNvngxFgPlugin& a, const CustomNvngxFgPlugin& b)
              { return _stricmp(a.name.c_str(), b.name.c_str()) < 0; });
    return found;
}

std::filesystem::path Nvngx_Custom::FindBundledXeFGPath(const std::string& pluginName)
{
    if (pluginName.empty())
        return {};

    std::error_code ec;
    const auto plugins = DiscoverPlugins();
    for (const auto& p : plugins)
    {
        if (_stricmp(p.name.c_str(), pluginName.c_str()) == 0)
        {
            const auto candidate = p.dllPath.parent_path() / L"libxess_fg.dll";
            if (std::filesystem::exists(candidate, ec))
                return candidate;
            return {};
        }
    }
    return {};
}

HMODULE Nvngx_Custom::BundledXeFGModule() { return g_bundledXeFGModule.load(std::memory_order_acquire); }

HMODULE Nvngx_Custom::EnsureBundledXeFGLoaded(const std::string& pluginName)
{
    if (HMODULE cached = g_bundledXeFGModule.load(std::memory_order_acquire); cached != nullptr)
        return cached;

    const auto bundledPath = FindBundledXeFGPath(pluginName);
    if (bundledPath.empty())
        return nullptr;

    HMODULE mod = NtdllProxy::LoadLibraryExW_Ldr(bundledPath.c_str(), nullptr, 0);
    if (mod == nullptr)
        mod = LoadLibraryExW(bundledPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);

    if (mod != nullptr)
    {
        XeLLProxy::InitXeLL();
        XeFGProxy::PointXeLLLookupAtOurs(mod);
        g_bundledXeFGModule.store(mod, std::memory_order_release);
        version_t ver {};
        Util::GetFileVersion(bundledPath.c_str(), &ver);
        LOG_INFO("Custom NVNGX FG plugin '{}': loaded bundled libxess_fg.dll v{}.{}.{}.{} from {}", pluginName,
                 ver.major, ver.minor, ver.patch, ver.reserved, wstring_to_string(bundledPath.wstring()));
    }
    else
    {
        LOG_WARN("Custom NVNGX FG plugin '{}': failed to load bundled libxess_fg.dll from {} (err {})", pluginName,
                 wstring_to_string(bundledPath.wstring()), GetLastError());
    }

    return mod;
}

Nvngx_Custom::Nvngx_Custom(std::string pluginName) : _pluginName(std::move(pluginName)) { LoadLibraries(); }

void Nvngx_Custom::LoadLibraries()
{
    const auto plugins = DiscoverPlugins();
    for (const auto& p : plugins)
    {
        if (_stricmp(p.name.c_str(), _pluginName.c_str()) == 0)
        {
            _loadedPath = p.dllPath;
            _maxFakeFrames = p.maxFakeFrames;
            break;
        }
    }

    if (_loadedPath.empty())
    {
        LOG_WARN("Custom NVNGX FG plugin '{}' not found under OptiScaler\\custom\\*\\dlssg\\", _pluginName);
        return;
    }

    // Ensure bundled libxess_fg.dll (e.g. v1.3.4.95 for DLSSG-XeFG / XeMFG XMX) is loaded by full path
    // before loading the plugin so it never binds to root 1.3.1.78 or the game's older 1.1.x copy.
    EnsureBundledXeFGLoaded(_pluginName);

    // Use LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR so XeMFG XMX resolves its own libxess_fg.dll v1.3.4.95
    // and Apex Neural Rendering FG resolves anr-vkloader.dll from the same folder.
    dll = LoadLibraryExW(_loadedPath.c_str(), nullptr,
                         LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (dll == nullptr)
        dll = LoadLibraryExW(_loadedPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);

    if (dll == nullptr)
    {
        LOG_ERROR("Custom NVNGX FG plugin '{}' failed to load ({}, error {})", _pluginName,
                  wstring_to_string(_loadedPath.wstring()), GetLastError());
        return;
    }

    version_t fileVer {};
    if (Util::GetFileVersion(_loadedPath.c_str(), &fileVer))
        _version = fileVer;

    // Invoke OptiPluginInit when exported (e.g. XeMFG XMX registers [Plugin.XeMFG XMX], DLSSG-XeFG)
    if (auto pluginInit = reinterpret_cast<PFN_OptiPluginInit>(GetProcAddress(dll, OPTI_PLUGIN_INIT_NAME));
        pluginInit != nullptr)
    {
        LOG_INFO("Custom NVNGX FG plugin '{}': invoking OptiPluginInit", _pluginName);
        PluginApi::InitPlugin(dll, pluginInit, _loadedPath);
    }

    _DLSSG_D3D12_Init = (PFN_D3D12_Init) GetProcAddress(dll, "NVSDK_NGX_D3D12_Init");
    _DLSSG_D3D12_Init_Ext = (PFN_D3D12_Init_Ext) GetProcAddress(dll, "NVSDK_NGX_D3D12_Init_Ext");
    _DLSSG_D3D12_Shutdown = (PFN_D3D12_Shutdown) GetProcAddress(dll, "NVSDK_NGX_D3D12_Shutdown");
    _DLSSG_D3D12_Shutdown1 = (PFN_D3D12_Shutdown1) GetProcAddress(dll, "NVSDK_NGX_D3D12_Shutdown1");
    _DLSSG_D3D12_GetScratchBufferSize =
        (PFN_D3D12_GetScratchBufferSize) GetProcAddress(dll, "NVSDK_NGX_D3D12_GetScratchBufferSize");
    _DLSSG_D3D12_CreateFeature = (PFN_D3D12_CreateFeature) GetProcAddress(dll, "NVSDK_NGX_D3D12_CreateFeature");
    _DLSSG_D3D12_ReleaseFeature = (PFN_D3D12_ReleaseFeature) GetProcAddress(dll, "NVSDK_NGX_D3D12_ReleaseFeature");
    _DLSSG_D3D12_GetFeatureRequirements =
        (PFN_D3D12_GetFeatureRequirements) GetProcAddress(dll, "NVSDK_NGX_D3D12_GetFeatureRequirements");
    _DLSSG_D3D12_EvaluateFeature = (PFN_D3D12_EvaluateFeature) GetProcAddress(dll, "NVSDK_NGX_D3D12_EvaluateFeature");
    _DLSSG_D3D12_PopulateParameters_Impl =
        (PFN_D3D12_PopulateParameters_Impl) GetProcAddress(dll, "NVSDK_NGX_D3D12_PopulateParameters_Impl");

    _DLSSG_VULKAN_Init = (PFN_VULKAN_Init) GetProcAddress(dll, "NVSDK_NGX_VULKAN_Init");
    _DLSSG_VULKAN_Init_Ext = (PFN_VULKAN_Init_Ext) GetProcAddress(dll, "NVSDK_NGX_VULKAN_Init_Ext");
    _DLSSG_VULKAN_Init_Ext2 = (PFN_VULKAN_Init_Ext2) GetProcAddress(dll, "NVSDK_NGX_VULKAN_Init_Ext2");
    _DLSSG_VULKAN_Shutdown = (PFN_VULKAN_Shutdown) GetProcAddress(dll, "NVSDK_NGX_VULKAN_Shutdown");
    _DLSSG_VULKAN_Shutdown1 = (PFN_VULKAN_Shutdown1) GetProcAddress(dll, "NVSDK_NGX_VULKAN_Shutdown1");
    _DLSSG_VULKAN_GetScratchBufferSize =
        (PFN_VULKAN_GetScratchBufferSize) GetProcAddress(dll, "NVSDK_NGX_VULKAN_GetScratchBufferSize");
    _DLSSG_VULKAN_CreateFeature = (PFN_VULKAN_CreateFeature) GetProcAddress(dll, "NVSDK_NGX_VULKAN_CreateFeature");
    _DLSSG_VULKAN_CreateFeature1 = (PFN_VULKAN_CreateFeature1) GetProcAddress(dll, "NVSDK_NGX_VULKAN_CreateFeature1");
    _DLSSG_VULKAN_ReleaseFeature = (PFN_VULKAN_ReleaseFeature) GetProcAddress(dll, "NVSDK_NGX_VULKAN_ReleaseFeature");
    _DLSSG_VULKAN_GetFeatureRequirements =
        (PFN_VULKAN_GetFeatureRequirements) GetProcAddress(dll, "NVSDK_NGX_VULKAN_GetFeatureRequirements");
    _DLSSG_VULKAN_EvaluateFeature =
        (PFN_VULKAN_EvaluateFeature) GetProcAddress(dll, "NVSDK_NGX_VULKAN_EvaluateFeature");
    _DLSSG_VULKAN_PopulateParameters_Impl =
        (PFN_VULKAN_PopulateParameters_Impl) GetProcAddress(dll, "NVSDK_NGX_VULKAN_PopulateParameters_Impl");

    LOG_INFO("Custom NVNGX FG plugin '{}' loaded from {} (dx12={}, vk={}, maxFakeFrames={})", _pluginName,
             wstring_to_string(_loadedPath.wstring()), isDx12Available(), isVulkanAvailable(), _maxFakeFrames);
}
