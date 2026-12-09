#pragma once
#include "Nvngx_DllProxy.h"

#include <filesystem>
#include <string>
#include <vector>

struct CustomNvngxFgPlugin
{
    std::string name;
    std::filesystem::path dllPath;
    int maxFakeFrames = 3; // 3 = up to 4x, 5 = up to 6x
};

class Nvngx_Custom : public Nvngx_DllProxy
{
    std::string _pluginName;
    std::filesystem::path _loadedPath;
    feature_version _version {};
    int _maxFakeFrames = 3;

  protected:
    void LoadLibraries() override final;

  public:
    explicit Nvngx_Custom(std::string pluginName);

    static std::vector<CustomNvngxFgPlugin> DiscoverPlugins();
    static std::filesystem::path FindBundledXeFGPath(const std::string& pluginName);
    static HMODULE EnsureBundledXeFGLoaded(const std::string& pluginName);
    static HMODULE BundledXeFGModule();

    int getMaxFakeFramesCount() override { return _maxFakeFrames; }
    feature_version version() override { return _version; }
    FGNvngxReplacement getType() override { return FGNvngxReplacement::Custom; }
    const std::string& pluginName() const { return _pluginName; }
};
