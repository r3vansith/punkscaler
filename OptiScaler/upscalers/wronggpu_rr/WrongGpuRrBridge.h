#pragma once

#include <filesystem>
#include <string>

namespace WrongGpuRrBridge
{
// Loads wronggpu_rr_provider.dll via OptiPluginInit ONLY (never InitializeASI, never floating windows).
bool EnsureLoaded();

// True when wronggpu_rr_provider.dll is loaded, OptiPluginInit registered an NGX RR provider,
// model.wgcm is present, and WrongGPU RR has not failed/blocked in this session.
bool Available();

// Human-readable status in Spanish for the Ray Reconstruction tab.
std::string StatusText();

// Resolved model.wgcm path (empty if not configured/found).
std::filesystem::path ModelPath();

// Checks whether wronggpu_rr_provider.dll + wronggpu_runtime.dll exist on disk (without loading yet).
bool RuntimeFilesPresent();
} // namespace WrongGpuRrBridge
