#include "pch.h"
#include "punk_hw_sensors.h"

#include <dxgi1_4.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>

namespace
{
// --- Minimal flat C definitions for AMD ADL2 (atiadlxx.dll, verified live on Adrenalin 26.11.2 / RX 9060 XT) ---
constexpr int kAdlPmLogMaxSensors = 256;
constexpr int kAdlSensorGfxClk = 1;
constexpr int kAdlSensorEdgeTemp = 8;
constexpr int kAdlSensorGfxActivity = 19;
constexpr int kAdlSensorAsicPower = 23;
constexpr int kAdlSensorHotspotTemp = 27;
constexpr int kAdlSensorGfxPower = 30;
constexpr int kAdlSensorCpuTemp = 32;
constexpr int kAdlSensorBoardPower = 73; // Verified TBP (Watts) on RDNA4 RX 9060 XT (sensor 41 is PCIe bus lanes = 16)

struct AdlSingleSensorData
{
    int supported;
    int value;
};

struct AdlPmLogDataOutput
{
    int size;
    AdlSingleSensorData sensors[kAdlPmLogMaxSensors];
};

using PFN_ADL_Main_Memory_Alloc = void*(__cdecl*)(int iSize);
using PFN_ADL2_Main_Control_Create = int(__cdecl*)(PFN_ADL_Main_Memory_Alloc callback, int iEnumConnectedAdapters,
                                                   void** context);
using PFN_ADL2_Main_Control_Destroy = int(__cdecl*)(void* context);
using PFN_ADL2_Adapter_NumberOfAdapters_Get = int(__cdecl*)(void* context, int* numAdapters);
using PFN_ADL2_New_QueryPMLogData_Get = int(__cdecl*)(void* context, int adapterIndex, AdlPmLogDataOutput* data);

void* __cdecl AdlMalloc(int size) { return std::malloc(static_cast<size_t>(size)); }

// --- Documented HWiNFO64 Shared Memory v2 layout (Global\HWiNFO_SENS_SM2) ---
#pragma pack(push, 1)
struct HwInfoHeader
{
    uint32_t signature; // 'HWiS' (0x53695748)
    uint32_t version;
    uint32_t revision;
    int64_t pollTime;
    uint32_t offsetOfSensorSection;
    uint32_t sizeOfSensorElement;
    uint32_t numSensorElements;
    uint32_t offsetOfReadingSection;
    uint32_t sizeOfReadingElement;
    uint32_t numReadingElements;
};

struct HwInfoReading
{
    uint32_t readingType; // 1 = Temp, 5 = Power
    uint32_t sensorIndex;
    uint32_t readingId;
    char labelOrig[128];
    char labelUser[128];
    char unit[16];
    double value;
    double valueMin;
    double valueMax;
    double valueAvg;
};

// --- Documented MSI Afterburner Shared Memory layout (MAHMSharedMemory) ---
struct MahmHeader
{
    uint32_t signature; // 'MAHM' (0x4D41484D)
    uint32_t version;
    uint32_t headerSize;
    uint32_t numEntries;
    uint32_t entrySize;
    int32_t time;
};

struct MahmEntry
{
    char srcName[260];
    char srcUnits[260];
    char localizedSrcName[260];
    char localizedSrcUnits[260];
    char recommendedFormat[260];
    float data;
    float minLimit;
    float maxLimit;
    uint32_t flags;
    uint32_t gpu;
    uint32_t srcId;
};
#pragma pack(pop)

bool ContainsCaseInsensitive(const char* haystack, const char* needle)
{
    if (!haystack || !needle || !needle[0])
        return false;
    const size_t nlen = std::strlen(needle);
    for (const char* p = haystack; *p; ++p)
    {
        if (_strnicmp(p, needle, nlen) == 0)
            return true;
    }
    return false;
}

bool PollHwInfoCpu(PunkHwSensors::Snapshot& out)
{
    HANDLE hMap = OpenFileMappingA(FILE_MAP_READ, FALSE, "Global\\HWiNFO_SENS_SM2");
    if (hMap == nullptr)
        return false;

    const void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
    if (view == nullptr)
    {
        CloseHandle(hMap);
        return false;
    }

    bool foundTemp = false;
    const auto* hdr = static_cast<const HwInfoHeader*>(view);
    if (hdr->signature == 0x53695748u && hdr->sizeOfReadingElement >= sizeof(HwInfoReading) &&
        hdr->numReadingElements < 4096)
    {
        const auto* base = static_cast<const uint8_t*>(view) + hdr->offsetOfReadingSection;
        for (uint32_t i = 0; i < hdr->numReadingElements; ++i)
        {
            const auto* r = reinterpret_cast<const HwInfoReading*>(base + static_cast<size_t>(i) * hdr->sizeOfReadingElement);
            if (r->readingType == 1 && r->value > 5.0 && r->value < 125.0)
            {
                if (ContainsCaseInsensitive(r->labelOrig, "Tctl/Tdie") ||
                    ContainsCaseInsensitive(r->labelOrig, "CPU Package") ||
                    ContainsCaseInsensitive(r->labelOrig, "CPU (Tctl"))
                {
                    out.cpuTempValid = true;
                    out.cpuTempC = static_cast<float>(r->value);
                    out.cpuTempSource = "HWiNFO64";
                    foundTemp = true;
                }
            }
            else if (r->readingType == 5 && r->value > 1.0 && r->value < 450.0)
            {
                if (ContainsCaseInsensitive(r->labelOrig, "CPU Package Power"))
                {
                    out.cpuPowerValid = true;
                    out.cpuPowerW = static_cast<float>(r->value);
                }
            }
        }
    }

    UnmapViewOfFile(view);
    CloseHandle(hMap);
    return foundTemp;
}

bool PollAfterburnerCpu(PunkHwSensors::Snapshot& out)
{
    HANDLE hMap = OpenFileMappingA(FILE_MAP_READ, FALSE, "MAHMSharedMemory");
    if (hMap == nullptr)
        return false;

    const void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
    if (view == nullptr)
    {
        CloseHandle(hMap);
        return false;
    }

    bool foundTemp = false;
    const auto* hdr = static_cast<const MahmHeader*>(view);
    if (hdr->signature == 0x4D41484Du && hdr->entrySize >= sizeof(MahmEntry) && hdr->numEntries < 512)
    {
        const auto* base = static_cast<const uint8_t*>(view) + hdr->headerSize;
        for (uint32_t i = 0; i < hdr->numEntries; ++i)
        {
            const auto* e = reinterpret_cast<const MahmEntry*>(base + static_cast<size_t>(i) * hdr->entrySize);
            if (e->data > 5.0f && e->data < 125.0f && _stricmp(e->srcName, "CPU temperature") == 0)
            {
                out.cpuTempValid = true;
                out.cpuTempC = e->data;
                out.cpuTempSource = "Afterburner";
                foundTemp = true;
            }
            else if (e->data > 1.0f && e->data < 450.0f && _stricmp(e->srcName, "CPU power") == 0)
            {
                out.cpuPowerValid = true;
                out.cpuPowerW = e->data;
            }
        }
    }

    UnmapViewOfFile(view);
    CloseHandle(hMap);
    return foundTemp;
}

struct SensorWorker
{
    std::atomic<bool> running { false };
    std::atomic<bool> pollingActive { false };
    std::thread worker;
    std::mutex snapMutex;
    PunkHwSensors::Snapshot snapshot {};

    // ADL2
    HMODULE adlDll = nullptr;
    void* adlCtx = nullptr;
    int adlAdapterIndex = 0;
    PFN_ADL2_Main_Control_Destroy adlDestroy = nullptr;
    PFN_ADL2_New_QueryPMLogData_Get adlQueryPmLog = nullptr;

    // DXGI VRAM
    Microsoft::WRL::ComPtr<IDXGIAdapter3> dxgiAdapter3;
    std::string cachedGpuName;
    std::string cachedCpuName;

    // Win32 CPU %
    uint64_t prevIdle = 0;
    uint64_t prevKernel = 0;
    uint64_t prevUser = 0;
    bool hasCpuPrev = false;

    void InitBackends()
    {
        // 1. AMD ADL2 (zero external dependencies — already in System32 with Adrenalin)
        adlDll = LoadLibraryW(L"atiadlxx.dll");
        if (adlDll != nullptr)
        {
            auto createFn = reinterpret_cast<PFN_ADL2_Main_Control_Create>(GetProcAddress(adlDll, "ADL2_Main_Control_Create"));
            adlDestroy = reinterpret_cast<PFN_ADL2_Main_Control_Destroy>(GetProcAddress(adlDll, "ADL2_Main_Control_Destroy"));
            auto numFn = reinterpret_cast<PFN_ADL2_Adapter_NumberOfAdapters_Get>(
                GetProcAddress(adlDll, "ADL2_Adapter_NumberOfAdapters_Get"));
            adlQueryPmLog = reinterpret_cast<PFN_ADL2_New_QueryPMLogData_Get>(
                GetProcAddress(adlDll, "ADL2_New_QueryPMLogData_Get"));

            if (createFn && adlDestroy && numFn && adlQueryPmLog && createFn(AdlMalloc, 1, &adlCtx) == 0 && adlCtx)
            {
                int count = 0;
                if (numFn(adlCtx, &count) == 0 && count > 0)
                {
                    adlAdapterIndex = 0;
                }
                else
                {
                    adlDestroy(adlCtx);
                    adlCtx = nullptr;
                }
            }
        }

        // 2. DXGI Adapter3 for live VRAM usage / budget
        Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter1;
            SIZE_T bestVram = 0;
            for (UINT i = 0; factory->EnumAdapters1(i, &adapter1) != DXGI_ERROR_NOT_FOUND; ++i)
            {
                DXGI_ADAPTER_DESC1 desc {};
                if (SUCCEEDED(adapter1->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0)
                {
                    if (desc.DedicatedVideoMemory > bestVram)
                    {
                        Microsoft::WRL::ComPtr<IDXGIAdapter3> a3;
                        if (SUCCEEDED(adapter1.As(&a3)))
                        {
                            bestVram = desc.DedicatedVideoMemory;
                            dxgiAdapter3 = a3;
                            int len = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nullptr, 0, nullptr, nullptr);
                            if (len > 1)
                            {
                                std::string gname(static_cast<size_t>(len - 1), '\0');
                                WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, gname.data(), len, nullptr, nullptr);
                                for (const char* pfx : { "AMD Radeon ", "NVIDIA GeForce ", "Intel(R) Arc(TM) " })
                                {
                                    const size_t plen = std::strlen(pfx);
                                    if (gname.rfind(pfx, 0) == 0)
                                    {
                                        gname.erase(0, plen);
                                        break;
                                    }
                                }
                                const std::string gsfx = " Graphics";
                                if (gname.size() > gsfx.size() && gname.compare(gname.size() - gsfx.size(), gsfx.size(), gsfx) == 0)
                                    gname.erase(gname.size() - gsfx.size());
                                cachedGpuName = gname;
                            }
                        }
                    }
                }
                adapter1.Reset();
            }
        }

        // 3. CPU model name from Windows Registry
        {
            wchar_t cpuBuf[256] {};
            DWORD cb = sizeof(cpuBuf);
            if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                             L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, cpuBuf, &cb) == ERROR_SUCCESS)
            {
                int len = WideCharToMultiByte(CP_UTF8, 0, cpuBuf, -1, nullptr, 0, nullptr, nullptr);
                if (len > 1)
                {
                    std::string cname(static_cast<size_t>(len - 1), '\0');
                    WideCharToMultiByte(CP_UTF8, 0, cpuBuf, -1, cname.data(), len, nullptr, nullptr);
                    while (!cname.empty() && (cname.back() == ' ' || cname.back() == '\0'))
                        cname.pop_back();
                    for (const char* pfx : { "AMD ", "Intel(R) Core(TM) " })
                    {
                        const size_t plen = std::strlen(pfx);
                        if (cname.rfind(pfx, 0) == 0)
                        {
                            cname.erase(0, plen);
                            break;
                        }
                    }
                    const auto corePos = cname.find("-Core Processor");
                    if (corePos != std::string::npos)
                    {
                        auto sp = cname.rfind(' ', corePos);
                        if (sp != std::string::npos)
                            cname.erase(sp);
                    }
                    cachedCpuName = cname;
                }
            }
        }
    }

    void ShutdownBackends()
    {
        dxgiAdapter3.Reset();
        if (adlCtx && adlDestroy)
        {
            adlDestroy(adlCtx);
            adlCtx = nullptr;
        }
        if (adlDll)
        {
            FreeLibrary(adlDll);
            adlDll = nullptr;
        }
    }

    void PollOnce()
    {
        PunkHwSensors::Snapshot s {};
        s.gpuName = cachedGpuName;
        s.cpuName = cachedCpuName;

        // 1. AMD ADL2 live GPU metrics (edge, hotspot, activity %, TBP W, gfx clock MHz)
        if (adlCtx && adlQueryPmLog)
        {
            AdlPmLogDataOutput out {};
            out.size = sizeof(out);
            if (adlQueryPmLog(adlCtx, adlAdapterIndex, &out) == 0)
            {
                if (out.sensors[kAdlSensorEdgeTemp].supported && out.sensors[kAdlSensorEdgeTemp].value > 0)
                {
                    s.gpuTempValid = true;
                    s.gpuEdgeC = static_cast<float>(out.sensors[kAdlSensorEdgeTemp].value);
                }
                if (out.sensors[kAdlSensorHotspotTemp].supported && out.sensors[kAdlSensorHotspotTemp].value > 0)
                {
                    s.gpuHotspotValid = true;
                    s.gpuHotspotC = static_cast<float>(out.sensors[kAdlSensorHotspotTemp].value);
                }
                if (out.sensors[kAdlSensorGfxActivity].supported)
                {
                    s.gpuUsageValid = true;
                    s.gpuUsagePct = static_cast<float>(out.sensors[kAdlSensorGfxActivity].value);
                }
                if (out.sensors[kAdlSensorBoardPower].supported && out.sensors[kAdlSensorBoardPower].value > 0)
                {
                    s.gpuPowerValid = true;
                    s.gpuPowerW = static_cast<float>(out.sensors[kAdlSensorBoardPower].value);
                }
                else if (out.sensors[kAdlSensorAsicPower].supported && out.sensors[kAdlSensorAsicPower].value > 0)
                {
                    s.gpuPowerValid = true;
                    s.gpuPowerW = static_cast<float>(out.sensors[kAdlSensorAsicPower].value);
                }
                else if (out.sensors[kAdlSensorGfxPower].supported && out.sensors[kAdlSensorGfxPower].value > 0)
                {
                    s.gpuPowerValid = true;
                    s.gpuPowerW = static_cast<float>(out.sensors[kAdlSensorGfxPower].value);
                }
                if (out.sensors[kAdlSensorGfxClk].supported && out.sensors[kAdlSensorGfxClk].value > 0)
                {
                    s.gpuClockValid = true;
                    s.gpuClockMhz = out.sensors[kAdlSensorGfxClk].value;
                }
                if (out.sensors[kAdlSensorCpuTemp].supported && out.sensors[kAdlSensorCpuTemp].value > 5)
                {
                    s.cpuTempValid = true;
                    s.cpuTempC = static_cast<float>(out.sensors[kAdlSensorCpuTemp].value);
                    s.cpuTempSource = "AMD ADL";
                }
            }
        }

        // 2. DXGI VRAM
        if (dxgiAdapter3)
        {
            DXGI_QUERY_VIDEO_MEMORY_INFO memInfo {};
            if (SUCCEEDED(dxgiAdapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memInfo)))
            {
                s.vramValid = true;
                s.vramUsedGb = static_cast<float>(memInfo.CurrentUsage) / (1024.0f * 1024.0f * 1024.0f);
                s.vramBudgetGb = static_cast<float>(memInfo.Budget) / (1024.0f * 1024.0f * 1024.0f);
            }
        }

        // 3. Win32 CPU % and RAM
        FILETIME ftIdle {}, ftKernel {}, ftUser {};
        if (GetSystemTimes(&ftIdle, &ftKernel, &ftUser))
        {
            auto toU64 = [](const FILETIME& ft) -> uint64_t
            { return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime; };
            const uint64_t idle = toU64(ftIdle);
            const uint64_t kernel = toU64(ftKernel);
            const uint64_t user = toU64(ftUser);
            if (hasCpuPrev)
            {
                const uint64_t dIdle = idle - prevIdle;
                const uint64_t dTotal = (kernel - prevKernel) + (user - prevUser);
                if (dTotal > 0)
                {
                    s.cpuUsageValid = true;
                    s.cpuUsagePct =
                        std::clamp(static_cast<float>((dTotal - dIdle) * 100.0 / static_cast<double>(dTotal)), 0.0f, 100.0f);
                }
            }
            prevIdle = idle;
            prevKernel = kernel;
            prevUser = user;
            hasCpuPrev = true;
        }

        MEMORYSTATUSEX mem {};
        mem.dwLength = sizeof(mem);
        if (GlobalMemoryStatusEx(&mem))
        {
            s.ramValid = true;
            s.ramTotalGb = static_cast<float>(mem.ullTotalPhys) / (1024.0f * 1024.0f * 1024.0f);
            s.ramUsedGb = static_cast<float>(mem.ullTotalPhys - mem.ullAvailPhys) / (1024.0f * 1024.0f * 1024.0f);
        }

        // 4. CPU Temp / Power cascade (HWiNFO64 -> MSI Afterburner shared memory)
        if (!s.cpuTempValid)
        {
            if (!PollHwInfoCpu(s))
                PollAfterburnerCpu(s);
        }

        std::lock_guard lock(snapMutex);
        snapshot = std::move(s);
    }

    void RunLoop()
    {
        InitBackends();
        while (running.load(std::memory_order_acquire))
        {
            if (pollingActive.load(std::memory_order_acquire))
                PollOnce();
            std::this_thread::sleep_for(std::chrono::milliseconds(900));
        }
        ShutdownBackends();
    }
};

SensorWorker g_worker;
} // namespace

namespace PunkHwSensors
{
void Start()
{
    bool expected = false;
    if (!g_worker.running.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
        return;
    g_worker.worker = std::thread([] { g_worker.RunLoop(); });
}

void Stop()
{
    if (!g_worker.running.exchange(false, std::memory_order_acq_rel))
        return;
    if (g_worker.worker.joinable())
        g_worker.worker.join();
}

void SetPollingActive(bool active) { g_worker.pollingActive.store(active, std::memory_order_release); }

Snapshot GetSnapshot()
{
    std::lock_guard lock(g_worker.snapMutex);
    return g_worker.snapshot;
}
} // namespace PunkHwSensors
