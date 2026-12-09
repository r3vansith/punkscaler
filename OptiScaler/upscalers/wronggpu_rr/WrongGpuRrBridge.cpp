#include "pch.h"
#include "WrongGpuRrBridge.h"

#include <Config.h>
#include <State.h>
#include <Util.h>
#include <plugins/PluginApi.h>

#include <fstream>
#include <mutex>

namespace
{
std::mutex s_wgMutex;
bool s_loadAttempted = false;
HMODULE s_providerMod = nullptr;
std::filesystem::path s_providerPath;
std::filesystem::path s_modelPath;
std::string s_status = "No cargado";

std::filesystem::path FindProviderDll()
{
    const auto dllDir = Util::DllPath().parent_path();
    const std::filesystem::path candidates[] = {
        dllDir / L"wronggpu_rr_provider.dll",
        dllDir / L"OptiScaler" / L"wronggpu_rr_provider.dll",
        dllDir / L"OptiScaler" / L"wronggpu" / L"wronggpu_rr_provider.dll",
        dllDir / L"wronggpu" / L"wronggpu_rr_provider.dll",
    };

    std::error_code ec;
    for (const auto& p : candidates)
    {
        if (std::filesystem::exists(p, ec))
            return p;
    }
    return {};
}

std::filesystem::path ReadModelPathFromIni(const std::filesystem::path& dir)
{
    if (Config::Instance()->WrongGpuRrModelPath.has_value() && !Config::Instance()->WrongGpuRrModelPath.value().empty())
    {
        return std::filesystem::path(Config::Instance()->WrongGpuRrModelPath.value());
    }

    const auto iniPath = dir / L"wronggpu-rr.ini";
    std::error_code ec;
    if (!std::filesystem::exists(iniPath, ec))
        return {};

    std::ifstream f(iniPath);
    std::string line;
    while (std::getline(f, line))
    {
        auto hash = line.find_first_of(";#");
        if (hash != std::string::npos)
            line.erase(hash);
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
        if (_stricmp(key.c_str(), "rr_model") == 0 && !val.empty())
            return std::filesystem::path(string_to_wstring(val));
    }

    return {};
}
} // namespace

namespace WrongGpuRrBridge
{
bool RuntimeFilesPresent()
{
    std::lock_guard lock(s_wgMutex);
    const auto p = FindProviderDll();
    if (p.empty())
        return false;
    std::error_code ec;
    return std::filesystem::exists(p.parent_path() / L"wronggpu_runtime.dll", ec) ||
           std::filesystem::exists(Util::DllPath().parent_path() / L"wronggpu_runtime.dll", ec);
}

bool EnsureLoaded()
{
    std::lock_guard lock(s_wgMutex);
    if (State::Instance().wrongGpuRrBlocked)
    {
        s_status = "Bloqueado en esta sesión tras error";
        State::Instance().wrongGpuRrStatus = s_status;
        return false;
    }

    if (s_loadAttempted)
        return s_providerMod != nullptr && PluginApi::NgxRayReconstruction() != nullptr;

    s_loadAttempted = true;
    s_providerPath = FindProviderDll();
    if (s_providerPath.empty())
    {
        s_status = "Falta wronggpu_rr_provider.dll";
        State::Instance().wrongGpuRrStatus = s_status;
        LOG_INFO("WrongGPU RR: wronggpu_rr_provider.dll not found");
        return false;
    }

    s_modelPath = ReadModelPathFromIni(s_providerPath.parent_path());
    std::error_code ec;
    if (s_modelPath.empty())
    {
        // Fallback default path staged by AMDNR launcher
        wchar_t localAppData[MAX_PATH] {};
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH) > 0)
        {
            const auto defModel =
                std::filesystem::path(localAppData) / L"AMDNR" / L"wronggpu-models" / L"rr-f" / L"model.wgcm";
            if (std::filesystem::exists(defModel, ec))
                s_modelPath = defModel;
        }
    }

    if (!s_modelPath.empty() && !std::filesystem::exists(s_modelPath, ec))
    {
        s_status = "Falta model.wgcm (" + wstring_to_string(s_modelPath.wstring()) + ")";
        State::Instance().wrongGpuRrStatus = s_status;
        LOG_WARN("WrongGPU RR: model file missing at {}", wstring_to_string(s_modelPath.wstring()));
        return false;
    }

    // Load via LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR so wronggpu_runtime.dll resolves beside it.
    // NEVER invoke InitializeASI — only OptiPluginInit to register C-ABI Ray Reconstruction cleanly.
    s_providerMod = LoadLibraryExW(s_providerPath.c_str(), nullptr,
                                   LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (s_providerMod == nullptr)
        s_providerMod = LoadLibraryExW(s_providerPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);

    if (s_providerMod == nullptr)
    {
        s_status = "Error al cargar wronggpu_rr_provider.dll (" + std::to_string(GetLastError()) + ")";
        State::Instance().wrongGpuRrStatus = s_status;
        LOG_ERROR("WrongGPU RR: LoadLibrary failed ({})", GetLastError());
        return false;
    }

    auto initFn = reinterpret_cast<PFN_OptiPluginInit>(GetProcAddress(s_providerMod, OPTI_PLUGIN_INIT_NAME));
    if (initFn == nullptr)
    {
        s_status = "wronggpu_rr_provider.dll no exporta OptiPluginInit";
        State::Instance().wrongGpuRrStatus = s_status;
        LOG_ERROR("WrongGPU RR: missing OptiPluginInit export");
        return false;
    }

    PluginApi::InitPlugin(s_providerMod, initFn, s_providerPath);

    if (PluginApi::NgxRayReconstruction() != nullptr)
    {
        s_status = "Listo (Model F · sin ventana flotante)";
        State::Instance().wrongGpuRrStatus = s_status;
        LOG_INFO("WrongGPU RR: initialized via OptiPluginInit from {}", wstring_to_string(s_providerPath.wstring()));
        return true;
    }

    s_status = "Cargado, pero no registró proveedor RR (revisar wronggpu-rr.ini)";
    State::Instance().wrongGpuRrStatus = s_status;
    LOG_WARN("WrongGPU RR: OptiPluginInit returned without registering NGX RR provider");
    return false;
}

bool Available()
{
    if (State::Instance().wrongGpuRrBlocked)
        return false;
    return PluginApi::NgxRayReconstruction() != nullptr || RuntimeFilesPresent();
}

std::string StatusText()
{
    std::lock_guard lock(s_wgMutex);
    if (State::Instance().wrongGpuRrBlocked)
        return "Bloqueado en esta sesión tras error";
    if (!s_loadAttempted)
        return FindProviderDll().empty() ? "No instalado" : "Disponible (sin inicializar)";
    return s_status;
}

std::filesystem::path ModelPath()
{
    std::lock_guard lock(s_wgMutex);
    return s_modelPath;
}
} // namespace WrongGpuRrBridge
