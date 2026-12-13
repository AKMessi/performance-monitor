#include "telemetry/gpu_monitor.h"

#include <pdhmsg.h>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <cwchar>
#include <cctype>
#include <sstream>
#include <iomanip>
#include <set>
#include <tuple>
#include <algorithm>

namespace pm {

namespace {

std::string toLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string vendorNameFromIdOrName(uint32_t vid, const std::string& name) {
    switch (vid) {
        case 0x10DE: return "NVIDIA";
        case 0x1002:
        case 0x1022: return "AMD";
        case 0x8086: return "Intel";
        case 0x17CB:
        case 0x5143:
        case 0x4D4F:
        case 0x4351:
        case 0x4D4F4351:
        case 0x51434F4D: return "Qualcomm";
        case 0x106B: return "Apple";
        case 0x1414: return "Microsoft";
        default: break;
    }
    std::string l = toLower(name);
    if (l.find("qualcomm") != std::string::npos || l.find("adreno") != std::string::npos || l.find("snapdragon") != std::string::npos)
        return "Qualcomm";
    if (l.find("nvidia") != std::string::npos || l.find("geforce") != std::string::npos ||
        l.find("rtx") != std::string::npos || l.find("gtx") != std::string::npos || l.find("quadro") != std::string::npos)
        return "NVIDIA";
    if (l.find("amd") != std::string::npos || l.find("radeon") != std::string::npos)
        return "AMD";
    if (l.find("intel") != std::string::npos || l.find("iris") != std::string::npos ||
        l.find("uhd") != std::string::npos || l.find("arc") != std::string::npos)
        return "Intel";
    if (l.find("apple") != std::string::npos) return "Apple";
    if (l.find("microsoft") != std::string::npos) return "Microsoft";
    return "GPU";
}

bool parseHexAfter(const std::string& s, const char* prefix, uint32_t& outVal) {
    std::string ls = toLower(s);
    std::string lp = toLower(prefix);
    size_t pos = ls.find(lp);
    if (pos == std::string::npos) return false;
    pos += lp.size();
    char* end = nullptr;
    unsigned long val = std::strtoul(ls.c_str() + pos, &end, 16);
    if (end == ls.c_str() + pos) return false;
    outVal = static_cast<uint32_t>(val);
    return true;
}

// Parse PDH GPU instance LUID: "luid_0x00000000_0x00011d2f_..."
bool parsePdhLuid(const wchar_t* instance, uint64_t& outLuid) {
    if (!instance) return false;
    const wchar_t* p = std::wcsstr(instance, L"luid_0x");
    if (!p) return false;
    p += 7;
    wchar_t* end1 = nullptr;
    unsigned long hi = std::wcstoul(p, &end1, 16);
    if (!end1 || std::wcsncmp(end1, L"_0x", 3) != 0) return false;
    wchar_t* end2 = nullptr;
    unsigned long lo = std::wcstoul(end1 + 3, &end2, 16);
    if (end2 == end1 + 3) return false;
    outLuid = (static_cast<uint64_t>(hi) << 32) | static_cast<uint64_t>(lo);
    return true;
}

// Query driver version string from registry for display adapters
std::map<uint32_t, std::string> queryRegistryDriverVersions() {
    std::map<uint32_t, std::string> out; // key: (vendorId << 16) | deviceId
    HKEY hClass = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}",
                      0, KEY_READ, &hClass) != ERROR_SUCCESS) {
        return out;
    }
    for (DWORD i = 0; i < 16; ++i) {
        wchar_t sub[16];
        std::swprintf(sub, 16, L"%04lu", static_cast<unsigned long>(i));
        HKEY hSub = nullptr;
        if (RegOpenKeyExW(hClass, sub, 0, KEY_READ, &hSub) != ERROR_SUCCESS) continue;

        wchar_t matchId[256] = {};
        wchar_t drvVer[128] = {};
        DWORD sz1 = sizeof(matchId), sz2 = sizeof(drvVer);
        bool ok1 = (RegQueryValueExW(hSub, L"MatchingDeviceId", nullptr, nullptr, reinterpret_cast<LPBYTE>(matchId), &sz1) == ERROR_SUCCESS);
        bool ok2 = (RegQueryValueExW(hSub, L"DriverVersion", nullptr, nullptr, reinterpret_cast<LPBYTE>(drvVer), &sz2) == ERROR_SUCCESS);
        RegCloseKey(hSub);
        if (ok1 && ok2) {
            std::string mid = wideToUtf8(matchId);
            uint32_t ven = 0, dev = 0;
            if (parseHexAfter(mid, "ven_", ven) && parseHexAfter(mid, "dev_", dev)) {
                out[(ven << 16) | (dev & 0xFFFF)] = wideToUtf8(drvVer);
            }
        }
    }
    RegCloseKey(hClass);
    return out;
}

// ======================= NVML ABI =======================
struct NvmlUtilization {
    unsigned int gpu;
    unsigned int memory;
};
struct NvmlMemory {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
};
struct NvmlPciInfo {
    char busIdLegacy[16];
    unsigned int domain;
    unsigned int bus;
    unsigned int device;
    unsigned int pciDeviceId;
    unsigned int pciSubSystemId;
    char busId[32];
};

using NvmlDevice = void*;
using NvmlReturn = int;

// ======================= AMD ADL2 ABI =======================
constexpr int kAdlMaxPath = 256;
constexpr int kAdlPmLogMaxSensors = 256;

struct AdlAdapterInfo {
    int iSize;
    int iAdapterIndex;
    char strUDID[kAdlMaxPath];
    int iBusNumber;
    int iDeviceNumber;
    int iFunctionNumber;
    int iVendorID;
    char strAdapterName[kAdlMaxPath];
    char strDisplayName[kAdlMaxPath];
    int iPresent;
    int iExist;
    char strDriverPath[kAdlMaxPath];
    char strDriverPathExt[kAdlMaxPath];
    char strPNPString[kAdlMaxPath];
    int iOSDisplayIndex;
};

struct AdlSingleSensorData {
    int supported;
    int value;
};

struct AdlPmLogDataOutput {
    int size;
    AdlSingleSensorData sensors[kAdlPmLogMaxSensors];
};

struct AdlODNPerformanceStatus {
    int iCoreClock;
    int iMemoryClock;
    int iDCEFClock;
    int iGFXClock;
    int iUVDClock;
    int iVCEClock;
    int iGPUActivityPercent;
    int iCurrentCorePerformanceLevel;
    int iCurrentMemoryPerformanceLevel;
    int iCurrentDCEFPerformanceLevel;
    int iCurrentGFXPerformanceLevel;
    int iUVDPerformanceLevel;
    int iVCEPerformanceLevel;
    int iCurrentBusSpeed;
    int iCurrentBusLanes;
    int iMaximumBusLanes;
    int iVDDC;
    int iVDDCI;
};

static void* __stdcall adlMainMalloc(int size) {
    return std::malloc(static_cast<size_t>(size));
}

// ======================= Intel IGCL Minimal ABI =======================
struct CtlAppUid {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
};

struct CtlInitArgs {
    uint32_t Size;
    uint8_t  Version;
    uint32_t AppVersion;
    uint32_t flags;
    uint32_t SupportedVersion;
    CtlAppUid ApplicationUID;
};

struct CtlTelemetryItem {
    uint8_t  bSupported;
    int32_t  units;
    int32_t  type; // 0=int8.. 5=double, etc.
    union {
        int8_t   data8;
        uint8_t  datau8;
        int16_t  data16;
        uint16_t datau16;
        int32_t  data32;
        uint32_t datau32;
        int64_t  data64;
        uint64_t datau64;
        float    datafloat;
        double   datadouble;
    } value;
};

double ctlReadItem(const CtlTelemetryItem& it) {
    if (!it.bSupported) return 0.0;
    switch (it.type) {
        case 4:  return static_cast<double>(it.value.data32);
        case 5:  return static_cast<double>(it.value.datau32);
        case 6:  return static_cast<double>(it.value.data64);
        case 7:  return static_cast<double>(it.value.datau64);
        case 8:  return static_cast<double>(it.value.datafloat);
        case 9:  return it.value.datadouble;
        default: return it.value.datadouble;
    }
}

struct CtlPowerTelemetry {
    uint32_t Size;
    uint8_t  Version;
    CtlTelemetryItem timeStamp;
    CtlTelemetryItem gpuEnergyCounter;
    CtlTelemetryItem gpuVoltage;
    CtlTelemetryItem gpuCurrentClockFrequency;
    CtlTelemetryItem gpuCurrentTemperature;
    CtlTelemetryItem globalActivityCounter;
    CtlTelemetryItem renderComputeActivityCounter;
    CtlTelemetryItem mediaActivityCounter;
    uint8_t gpuPowerLimited;
    uint8_t gpuTemperatureLimited;
    uint8_t gpuCurrentLimited;
    uint8_t gpuVoltageLimited;
    uint8_t gpuUtilizationLimited;
    CtlTelemetryItem vramEnergyCounter;
    CtlTelemetryItem vramVoltage;
    CtlTelemetryItem vramCurrentClockFrequency;
    CtlTelemetryItem vramCurrentEffectiveFrequency;
    CtlTelemetryItem vramReadBandwidthCounter;
    CtlTelemetryItem vramWriteBandwidthCounter;
    CtlTelemetryItem vramCurrentTemperature;
    uint8_t vramPowerLimited;
    uint8_t vramTemperatureLimited;
    uint8_t vramCurrentLimited;
    uint8_t vramVoltageLimited;
    uint8_t vramUtilizationLimited;
    CtlTelemetryItem totalCardEnergyCounter;
    CtlTelemetryItem psu[5];
    CtlTelemetryItem fanSpeed[5];
};

} // namespace

// ======================= Backend Structs =======================
struct GpuMonitor::NvmlBackend {
    HMODULE dll = nullptr;
    bool initialized = false;
    NvmlReturn (*init_v2)() = nullptr;
    NvmlReturn (*shutdown)() = nullptr;
    NvmlReturn (*getCount)(unsigned int*) = nullptr;
    NvmlReturn (*getHandle)(unsigned int, NvmlDevice*) = nullptr;
    NvmlReturn (*getName)(NvmlDevice, char*, unsigned int) = nullptr;
    NvmlReturn (*getPciInfo)(NvmlDevice, NvmlPciInfo*) = nullptr;
    NvmlReturn (*getUtil)(NvmlDevice, NvmlUtilization*) = nullptr;
    NvmlReturn (*getTemp)(NvmlDevice, int, unsigned int*) = nullptr;
    NvmlReturn (*getClock)(NvmlDevice, int, unsigned int*) = nullptr;
    NvmlReturn (*getMem)(NvmlDevice, NvmlMemory*) = nullptr;
    NvmlReturn (*getPower)(NvmlDevice, unsigned int*) = nullptr;
    NvmlReturn (*getPowerLimit)(NvmlDevice, unsigned int*) = nullptr;
    NvmlReturn (*getFan)(NvmlDevice, unsigned int*) = nullptr;
    NvmlReturn (*getThrottle)(NvmlDevice, unsigned long long*) = nullptr;
    NvmlReturn (*getPcieGen)(NvmlDevice, unsigned int*) = nullptr;
    NvmlReturn (*getPcieWidth)(NvmlDevice, unsigned int*) = nullptr;
    NvmlReturn (*getPState)(NvmlDevice, int*) = nullptr;
    NvmlReturn (*getEncUtil)(NvmlDevice, unsigned int*, unsigned int*) = nullptr;
    NvmlReturn (*getDecUtil)(NvmlDevice, unsigned int*, unsigned int*) = nullptr;

    struct DeviceEntry {
        NvmlDevice handle = nullptr;
        std::string name;
        uint32_t pciDeviceId = 0;
        int pciBus = -1;
        int pciDevice = -1;
    };
    std::vector<DeviceEntry> devices;
};

struct GpuMonitor::AdlBackend {
    HMODULE dll = nullptr;
    void* context = nullptr;

    using MainCreateFn = int(*)(void*(__stdcall*)(int), int, void**);
    using MainDestroyFn = int(*)(void*);
    using NumAdaptersFn = int(*)(void*, int*);
    using AdapterInfoFn = int(*)(void*, AdlAdapterInfo*, int);
    using PmLogGetFn = int(*)(void*, int, AdlPmLogDataOutput*);
    using OdnTempGetFn = int(*)(void*, int, int, int*);
    using OdnPerfGetFn = int(*)(void*, int, AdlODNPerformanceStatus*);
    using DedVramGetFn = int(*)(void*, int, int*);

    MainCreateFn  mainCreate = nullptr;
    MainDestroyFn mainDestroy = nullptr;
    NumAdaptersFn numAdapters = nullptr;
    AdapterInfoFn adapterInfo = nullptr;
    PmLogGetFn    pmLogGet = nullptr;
    OdnTempGetFn  odnTempGet = nullptr;
    OdnPerfGetFn  odnPerfGet = nullptr;
    DedVramGetFn  dedVramGet = nullptr;

    struct PhysicalGpu {
        int adapterIndex = -1;
        int bus = -1;
        int device = -1;
        int function = -1;
        uint32_t vendorId = 0;
        uint32_t deviceId = 0;
        std::string name;
    };
    std::vector<PhysicalGpu> gpus;
};

struct GpuMonitor::IgclBackend {
    HMODULE dll = nullptr;
    void* apiHandle = nullptr;
    using InitFn = int(*)(CtlInitArgs*, void**);
    using CloseFn = int(*)(void*);
    using EnumFn = int(*)(void*, uint32_t*, void**);
    using TelFn = int(*)(void*, CtlPowerTelemetry*);

    InitFn  ctlInit = nullptr;
    CloseFn ctlClose = nullptr;
    EnumFn  ctlEnum = nullptr;
    TelFn   ctlTelemetry = nullptr;

    struct DevState {
        void* handle = nullptr;
        double prevTime = 0.0;
        double prevEnergy = 0.0;
        double prevActivity = 0.0;
        bool hasPrev = false;
    };
    std::vector<DevState> devices;
};

// ======================= GpuMonitor Implementation =======================

GpuMonitor::GpuMonitor() = default;

GpuMonitor::~GpuMonitor() {
    for (auto& g : dxgiGpus_) {
        if (g.adapter3) g.adapter3->Release();
        if (g.adapter1) g.adapter1->Release();
    }
    dxgiGpus_.clear();

    if (pdhQuery_) {
        PdhCloseQuery(pdhQuery_);
        pdhQuery_ = nullptr;
    }

    if (nvml_) {
        if (nvml_->initialized && nvml_->shutdown) nvml_->shutdown();
        if (nvml_->dll) FreeLibrary(nvml_->dll);
        delete nvml_;
        nvml_ = nullptr;
    }

    if (adl_) {
        if (adl_->context && adl_->mainDestroy) adl_->mainDestroy(adl_->context);
        if (adl_->dll) FreeLibrary(adl_->dll);
        delete adl_;
        adl_ = nullptr;
    }

    if (igcl_) {
        if (igcl_->apiHandle && igcl_->ctlClose) igcl_->ctlClose(igcl_->apiHandle);
        if (igcl_->dll) FreeLibrary(igcl_->dll);
        delete igcl_;
        igcl_ = nullptr;
    }
}

void GpuMonitor::init() {
    initDxgi();
    initWddmPdh();
    initNvml();
    initAdl();
    initIgcl();
}

void GpuMonitor::initDxgi() {
    auto drvMap = queryRegistryDriverVersions();

    IDXGIFactory6* factory6 = nullptr;
    IDXGIFactory1* factory1 = nullptr;

    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory6), reinterpret_cast<void**>(&factory6));
    if (FAILED(hr) || !factory6) {
        CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory1));
    }

    auto addAdapter = [&](IDXGIAdapter1* adp) {
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adp->GetDesc1(&desc))) {
            adp->Release();
            return;
        }
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            adp->Release();
            return;
        }
        uint64_t luid = (static_cast<uint64_t>(static_cast<uint32_t>(desc.AdapterLuid.HighPart)) << 32) |
                         static_cast<uint64_t>(desc.AdapterLuid.LowPart);
        for (const auto& existing : dxgiGpus_) {
            if (existing.baseInfo.luid == luid) {
                adp->Release();
                return;
            }
        }

        DxgiGpuEntry entry;
        entry.adapter1 = adp;
        adp->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&entry.adapter3));

        GpuTelemetry& info = entry.baseInfo;
        info.index = static_cast<uint32_t>(dxgiGpus_.size());
        info.name = trimCopy(wideToUtf8(desc.Description));
        info.vendorId = desc.VendorId;
        info.deviceId = desc.DeviceId;
        info.vendor = vendorNameFromIdOrName(desc.VendorId, info.name);
        info.luid = luid;
        info.vramDedicatedTotal = desc.DedicatedVideoMemory;
        info.vramSharedTotal = desc.SharedSystemMemory;
        std::string lName = toLower(info.name);
        bool isQualcomm = (info.vendor == "Qualcomm");
        info.isDiscrete = (desc.DedicatedVideoMemory >= 1536ULL * 1024ULL * 1024ULL) &&
                          !isQualcomm &&
                          (lName.find("adreno") == std::string::npos) &&
                          (lName.find("vega") == std::string::npos || desc.DedicatedVideoMemory >= 3500ULL * 1024ULL * 1024ULL) &&
                          (lName.find("uhd") == std::string::npos) &&
                          (lName.find("iris") == std::string::npos);
        // True Unified Memory (UMA) iGPUs (Qualcomm Adreno, Intel UHD/Iris/Arc iGPU) have a tiny <=512 MB carveout
        // and allocate real game textures/buffers in SharedSystemMemory.
        info.isUnifiedMemory = (!info.isDiscrete &&
                                desc.DedicatedVideoMemory <= 512ULL * 1024ULL * 1024ULL &&
                                desc.SharedSystemMemory >= 1024ULL * 1024ULL * 1024ULL);
        info.backendName = "WDDM/DXGI";

        uint32_t key = (desc.VendorId << 16) | (desc.DeviceId & 0xFFFF);
        auto it = drvMap.find(key);
        if (it != drvMap.end()) info.driverVersion = it->second;

        dxgiGpus_.push_back(entry);
    };

    if (factory6) {
        for (UINT i = 0; ; ++i) {
            IDXGIAdapter1* adp = nullptr;
            if (factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                     __uuidof(IDXGIAdapter1), reinterpret_cast<void**>(&adp)) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            if (adp) addAdapter(adp);
        }
        factory6->Release();
    } else if (factory1) {
        for (UINT i = 0; ; ++i) {
            IDXGIAdapter1* adp = nullptr;
            if (factory1->EnumAdapters1(i, &adp) == DXGI_ERROR_NOT_FOUND) break;
            if (adp) addAdapter(adp);
        }
        factory1->Release();
    }

    if (!dxgiGpus_.empty()) {
        dxgiGpus_[0].baseInfo.isPrimary = true;
    }
}

void GpuMonitor::initWddmPdh() {
    if (PdhOpenQueryW(nullptr, 0, &pdhQuery_) != ERROR_SUCCESS) {
        pdhQuery_ = nullptr;
        return;
    }

    bool ok1 = (PdhAddEnglishCounterW(pdhQuery_, L"\\GPU Engine(*)\\Utilization Percentage", 0, &cGpuEngine_) == ERROR_SUCCESS);
    bool ok2 = (PdhAddEnglishCounterW(pdhQuery_, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &cVramDed_) == ERROR_SUCCESS);
    PdhAddEnglishCounterW(pdhQuery_, L"\\GPU Adapter Memory(*)\\Shared Usage", 0, &cVramShared_);

    if (ok1 || ok2) {
        PdhCollectQueryData(pdhQuery_);
        pdhReady_ = true;
        pdhFirstCollect_ = false; // Initial baseline already collected above!
    } else {
        PdhCloseQuery(pdhQuery_);
        pdhQuery_ = nullptr;
    }
}

void GpuMonitor::sampleWddmPdh(std::vector<GpuTelemetry>& gpus) {
    if (!pdhReady_ || !pdhQuery_) return;
    if (PdhCollectQueryData(pdhQuery_) != ERROR_SUCCESS) return;
    if (pdhFirstCollect_) {
        pdhFirstCollect_ = false;
        return;
    }

    auto findByLuid = [&](uint64_t luid) -> GpuTelemetry* {
        for (auto& g : gpus) {
            if (g.luid == luid) return &g;
        }
        return nullptr;
    };

    auto readArray = [](PDH_HCOUNTER counter, std::vector<uint8_t>& buf, DWORD& count) -> PDH_FMT_COUNTERVALUE_ITEM_W* {
        if (!counter) return nullptr;
        DWORD sz = 0;
        count = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &sz, &count, nullptr);
        if (st != static_cast<PDH_STATUS>(PDH_MORE_DATA) || sz == 0) return nullptr;
        buf.resize(sz);
        st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &sz, &count,
                                          reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data()));
        if (st != ERROR_SUCCESS) return nullptr;
        return reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
    };

    // 1. System-wide Dedicated & Shared VRAM per adapter LUID
    std::vector<uint8_t> dedBuf, shdBuf, engBuf;
    DWORD dedCount = 0, shdCount = 0, engCount = 0;

    if (auto* items = readArray(cVramDed_, dedBuf, dedCount)) {
        for (DWORD i = 0; i < dedCount; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            uint64_t luid = 0;
            if (parsePdhLuid(items[i].szName, luid)) {
                if (auto* g = findByLuid(luid)) {
                    uint64_t used = static_cast<uint64_t>(std::max(0.0, items[i].FmtValue.doubleValue));
                    g->vramDedicatedUsed = used;
                }
            }
        }
    }

    if (auto* items = readArray(cVramShared_, shdBuf, shdCount)) {
        for (DWORD i = 0; i < shdCount; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            uint64_t luid = 0;
            if (parsePdhLuid(items[i].szName, luid)) {
                if (auto* g = findByLuid(luid)) {
                    g->vramSharedUsed = static_cast<uint64_t>(std::max(0.0, items[i].FmtValue.doubleValue));
                }
            }
        }
    }

    // 2. Per-Engine GPU Utilization (summed across processes per engine type, clamped 0..100)
    if (auto* items = readArray(cGpuEngine_, engBuf, engCount)) {
        for (DWORD i = 0; i < engCount; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            double v = items[i].FmtValue.doubleValue;
            if (v <= 0.001) continue;
            uint64_t luid = 0;
            if (!parsePdhLuid(items[i].szName, luid)) continue;
            auto* g = findByLuid(luid);
            if (!g) continue;

            const wchar_t* name = items[i].szName;
            if (std::wcsstr(name, L"engtype_3D")) {
                g->engine3dPct += v;
            } else if (std::wcsstr(name, L"engtype_Copy")) {
                g->engineCopyPct += v;
            } else if (std::wcsstr(name, L"engtype_VideoDecode") || std::wcsstr(name, L"engtype_VideoCodec")) {
                g->engineDecodePct += v;
            } else if (std::wcsstr(name, L"engtype_VideoEncode")) {
                g->engineEncodePct += v;
            } else if (std::wcsstr(name, L"engtype_Compute")) {
                g->engineComputePct += v;
            }
        }
        for (auto& g : gpus) {
            g.engine3dPct      = std::clamp(g.engine3dPct, 0.0, 100.0);
            g.engineCopyPct    = std::clamp(g.engineCopyPct, 0.0, 100.0);
            g.engineDecodePct  = std::clamp(g.engineDecodePct, 0.0, 100.0);
            g.engineEncodePct  = std::clamp(g.engineEncodePct, 0.0, 100.0);
            g.engineComputePct = std::clamp(g.engineComputePct, 0.0, 100.0);
            g.usagePct = std::max({ g.engine3dPct, g.engineCopyPct, g.engineDecodePct, g.engineEncodePct, g.engineComputePct });
        }
    }
}

void GpuMonitor::initNvml() {
    HMODULE dll = LoadLibraryW(L"nvml.dll");
    if (!dll) {
        wchar_t pf[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH)) {
            std::wstring alt = std::wstring(pf) + L"\\NVIDIA Corporation\\NVSMI\\nvml.dll";
            dll = LoadLibraryW(alt.c_str());
        }
    }
    if (!dll) return;

    auto* nv = new NvmlBackend();
    nv->dll = dll;
    nv->init_v2      = reinterpret_cast<decltype(nv->init_v2)>(GetProcAddress(dll, "nvmlInit_v2"));
    nv->shutdown     = reinterpret_cast<decltype(nv->shutdown)>(GetProcAddress(dll, "nvmlShutdown"));
    nv->getCount     = reinterpret_cast<decltype(nv->getCount)>(GetProcAddress(dll, "nvmlDeviceGetCount_v2"));
    nv->getHandle    = reinterpret_cast<decltype(nv->getHandle)>(GetProcAddress(dll, "nvmlDeviceGetHandleByIndex_v2"));
    nv->getName      = reinterpret_cast<decltype(nv->getName)>(GetProcAddress(dll, "nvmlDeviceGetName"));
    nv->getPciInfo   = reinterpret_cast<decltype(nv->getPciInfo)>(GetProcAddress(dll, "nvmlDeviceGetPciInfo_v3"));
    nv->getUtil      = reinterpret_cast<decltype(nv->getUtil)>(GetProcAddress(dll, "nvmlDeviceGetUtilizationRates"));
    nv->getTemp      = reinterpret_cast<decltype(nv->getTemp)>(GetProcAddress(dll, "nvmlDeviceGetTemperature"));
    nv->getClock     = reinterpret_cast<decltype(nv->getClock)>(GetProcAddress(dll, "nvmlDeviceGetClockInfo"));
    nv->getMem       = reinterpret_cast<decltype(nv->getMem)>(GetProcAddress(dll, "nvmlDeviceGetMemoryInfo"));
    nv->getPower     = reinterpret_cast<decltype(nv->getPower)>(GetProcAddress(dll, "nvmlDeviceGetPowerUsage"));
    nv->getPowerLimit= reinterpret_cast<decltype(nv->getPowerLimit)>(GetProcAddress(dll, "nvmlDeviceGetEnforcedPowerLimit"));
    nv->getFan       = reinterpret_cast<decltype(nv->getFan)>(GetProcAddress(dll, "nvmlDeviceGetFanSpeed"));
    nv->getThrottle  = reinterpret_cast<decltype(nv->getThrottle)>(GetProcAddress(dll, "nvmlDeviceGetCurrentClocksThrottleReasons"));
    nv->getPcieGen   = reinterpret_cast<decltype(nv->getPcieGen)>(GetProcAddress(dll, "nvmlDeviceGetCurrPcieLinkGeneration"));
    nv->getPcieWidth = reinterpret_cast<decltype(nv->getPcieWidth)>(GetProcAddress(dll, "nvmlDeviceGetCurrPcieLinkWidth"));
    nv->getPState    = reinterpret_cast<decltype(nv->getPState)>(GetProcAddress(dll, "nvmlDeviceGetPerformanceState"));
    nv->getEncUtil   = reinterpret_cast<decltype(nv->getEncUtil)>(GetProcAddress(dll, "nvmlDeviceGetEncoderUtilization"));
    nv->getDecUtil   = reinterpret_cast<decltype(nv->getDecUtil)>(GetProcAddress(dll, "nvmlDeviceGetDecoderUtilization"));

    if (!nv->init_v2 || !nv->getCount || !nv->getHandle || nv->init_v2() != 0) {
        FreeLibrary(dll);
        delete nv;
        return;
    }
    nv->initialized = true;

    unsigned int count = 0;
    if (nv->getCount(&count) == 0) {
        for (unsigned int i = 0; i < count; ++i) {
            NvmlDevice dev = nullptr;
            if (nv->getHandle(i, &dev) == 0 && dev) {
                NvmlBackend::DeviceEntry de;
                de.handle = dev;
                char nameBuf[128] = {};
                if (nv->getName && nv->getName(dev, nameBuf, sizeof(nameBuf)) == 0) {
                    de.name = trimCopy(nameBuf);
                }
                NvmlPciInfo pci{};
                if (nv->getPciInfo && nv->getPciInfo(dev, &pci) == 0) {
                    de.pciDeviceId = (pci.pciDeviceId >> 16) & 0xFFFF;
                    de.pciBus = static_cast<int>(pci.bus);
                    de.pciDevice = static_cast<int>(pci.device);
                }
                nv->devices.push_back(std::move(de));
            }
        }
    }
    nvml_ = nv;
}

void GpuMonitor::sampleNvml(std::vector<GpuTelemetry>& gpus) {
    if (!nvml_ || !nvml_->initialized) return;

    for (const auto& de : nvml_->devices) {
        GpuTelemetry* target = nullptr;
        for (auto& g : gpus) {
            if (g.vendorId != 0x10DE) continue;
            if (de.pciDeviceId != 0 && g.deviceId == de.pciDeviceId) {
                target = &g;
                break;
            }
            if (!de.name.empty() && toLower(g.name).find(toLower(de.name)) != std::string::npos) {
                target = &g;
                break;
            }
        }
        if (!target) {
            for (auto& g : gpus) {
                if (g.vendorId == 0x10DE && g.backendName == "WDDM/DXGI") {
                    target = &g;
                    break;
                }
            }
        }
        if (!target) continue;

        target->backendName = "NVIDIA NVML";
        target->pciBus = de.pciBus;
        target->pciDevice = de.pciDevice;

        NvmlUtilization util{};
        if (nvml_->getUtil && nvml_->getUtil(de.handle, &util) == 0) {
            target->usagePct = static_cast<double>(util.gpu);
            target->memControllerPct = static_cast<double>(util.memory);
        }
        unsigned int temp = 0;
        if (nvml_->getTemp && nvml_->getTemp(de.handle, 0, &temp) == 0 && temp < 130) {
            target->tempEdgeC = static_cast<double>(temp);
            target->hasTempEdge = true;
        }
        unsigned int clk = 0;
        if (nvml_->getClock && nvml_->getClock(de.handle, 0 /*GRAPHICS*/, &clk) == 0) {
            target->coreClockMhz = static_cast<double>(clk);
            target->hasCoreClock = true;
        }
        if (nvml_->getClock && nvml_->getClock(de.handle, 2 /*MEM*/, &clk) == 0) {
            target->memClockMhz = static_cast<double>(clk);
            target->hasMemClock = true;
        }
        NvmlMemory mem{};
        if (nvml_->getMem && nvml_->getMem(de.handle, &mem) == 0 && mem.total > 0) {
            target->vramDedicatedTotal = mem.total;
            target->vramDedicatedUsed = mem.used;
        }
        unsigned int mw = 0;
        if (nvml_->getPower && nvml_->getPower(de.handle, &mw) == 0) {
            target->powerW = static_cast<double>(mw) / 1000.0;
            target->hasPower = true;
        }
        if (nvml_->getPowerLimit && nvml_->getPowerLimit(de.handle, &mw) == 0) {
            target->powerLimitW = static_cast<double>(mw) / 1000.0;
        }
        unsigned int fan = 0;
        if (nvml_->getFan && nvml_->getFan(de.handle, &fan) == 0) {
            target->fanPct = static_cast<double>(fan);
            target->hasFanPct = true;
        }
        unsigned int gen = 0, width = 0;
        if (nvml_->getPcieGen && nvml_->getPcieGen(de.handle, &gen) == 0) target->pcieGen = gen;
        if (nvml_->getPcieWidth && nvml_->getPcieWidth(de.handle, &width) == 0) target->pcieWidth = width;

        int ps = 0;
        if (nvml_->getPState && nvml_->getPState(de.handle, &ps) == 0 && ps >= 0 && ps <= 15) {
            target->pState = "P" + std::to_string(ps);
        }
        unsigned int enc = 0, dec = 0, sp = 0;
        if (nvml_->getEncUtil && nvml_->getEncUtil(de.handle, &enc, &sp) == 0) target->engineEncodePct = static_cast<double>(enc);
        if (nvml_->getDecUtil && nvml_->getDecUtil(de.handle, &dec, &sp) == 0) target->engineDecodePct = static_cast<double>(dec);

        unsigned long long reasons = 0;
        if (nvml_->getThrottle && nvml_->getThrottle(de.handle, &reasons) == 0) {
            std::vector<std::string> flags;
            if (reasons & 0x0000000000000004ULL) flags.push_back("Power");
            if (reasons & 0x0000000000000008ULL) flags.push_back("HW Thermal");
            if (reasons & 0x0000000000000020ULL) flags.push_back("SW Thermal");
            if (reasons & 0x0000000000000040ULL) flags.push_back("HW Power");
            if (flags.empty()) {
                target->throttleReason = "None";
            } else {
                std::ostringstream oss;
                for (size_t i = 0; i < flags.size(); ++i) {
                    if (i) oss << ", ";
                    oss << flags[i];
                }
                target->throttleReason = oss.str();
            }
        }
    }
}

void GpuMonitor::initAdl() {
    HMODULE dll = LoadLibraryW(L"atiadlxx.dll");
    if (!dll) return;

    auto* adl = new AdlBackend();
    adl->dll = dll;
    adl->mainCreate  = reinterpret_cast<AdlBackend::MainCreateFn>(GetProcAddress(dll, "ADL2_Main_Control_Create"));
    adl->mainDestroy = reinterpret_cast<AdlBackend::MainDestroyFn>(GetProcAddress(dll, "ADL2_Main_Control_Destroy"));
    adl->numAdapters = reinterpret_cast<AdlBackend::NumAdaptersFn>(GetProcAddress(dll, "ADL2_Adapter_NumberOfAdapters_Get"));
    adl->adapterInfo = reinterpret_cast<AdlBackend::AdapterInfoFn>(GetProcAddress(dll, "ADL2_Adapter_AdapterInfo_Get"));
    adl->pmLogGet    = reinterpret_cast<AdlBackend::PmLogGetFn>(GetProcAddress(dll, "ADL2_New_QueryPMLogData_Get"));
    adl->odnTempGet  = reinterpret_cast<AdlBackend::OdnTempGetFn>(GetProcAddress(dll, "ADL2_OverdriveN_Temperature_Get"));
    adl->odnPerfGet  = reinterpret_cast<AdlBackend::OdnPerfGetFn>(GetProcAddress(dll, "ADL2_OverdriveN_PerformanceStatus_Get"));
    adl->dedVramGet  = reinterpret_cast<AdlBackend::DedVramGetFn>(GetProcAddress(dll, "ADL2_Adapter_DedicatedVRAMUsage_Get"));

    if (!adl->mainCreate || !adl->numAdapters || !adl->adapterInfo) {
        FreeLibrary(dll);
        delete adl;
        return;
    }

    if (adl->mainCreate(adlMainMalloc, 1, &adl->context) != 0 || !adl->context) {
        FreeLibrary(dll);
        delete adl;
        return;
    }

    int count = 0;
    if (adl->numAdapters(adl->context, &count) == 0 && count > 0 && count < 256) {
        std::vector<AdlAdapterInfo> infos(static_cast<size_t>(count));
        std::memset(infos.data(), 0, infos.size() * sizeof(AdlAdapterInfo));
        if (adl->adapterInfo(adl->context, infos.data(), static_cast<int>(infos.size() * sizeof(AdlAdapterInfo))) == 0) {
            std::set<std::tuple<int, int, int>> seenBdf;
            for (const auto& info : infos) {
                if (info.iVendorID != 0x1002 && info.iVendorID != 1002) continue;
                auto bdf = std::make_tuple(info.iBusNumber, info.iDeviceNumber, info.iFunctionNumber);
                if (seenBdf.count(bdf)) continue;
                seenBdf.insert(bdf);

                AdlBackend::PhysicalGpu pg;
                pg.adapterIndex = info.iAdapterIndex;
                pg.bus = info.iBusNumber;
                pg.device = info.iDeviceNumber;
                pg.function = info.iFunctionNumber;
                pg.vendorId = 0x1002;
                pg.name = trimCopy(info.strAdapterName);

                uint32_t devId = 0;
                if (parseHexAfter(info.strPNPString, "dev_", devId) || parseHexAfter(info.strUDID, "dev_", devId)) {
                    pg.deviceId = devId;
                }
                adl->gpus.push_back(std::move(pg));
            }
        }
    }

    if (adl->gpus.empty()) {
        if (adl->mainDestroy) adl->mainDestroy(adl->context);
        FreeLibrary(dll);
        delete adl;
        return;
    }

    adl_ = adl;
}

void GpuMonitor::sampleAdl(std::vector<GpuTelemetry>& gpus) {
    if (!adl_ || !adl_->context) return;

    std::set<size_t> matchedIndices;

    for (const auto& pg : adl_->gpus) {
        size_t matchIdx = static_cast<size_t>(-1);
        // 1. Exact DeviceId match
        for (size_t i = 0; i < gpus.size(); ++i) {
            if (matchedIndices.count(i) || gpus[i].vendorId != 0x1002) continue;
            if (pg.deviceId != 0 && gpus[i].deviceId == pg.deviceId) {
                matchIdx = i;
                break;
            }
        }
        // 2. Name substring match
        if (matchIdx == static_cast<size_t>(-1) && !pg.name.empty()) {
            std::string lp = toLower(pg.name);
            for (size_t i = 0; i < gpus.size(); ++i) {
                if (matchedIndices.count(i) || gpus[i].vendorId != 0x1002) continue;
                std::string lg = toLower(gpus[i].name);
                if (lg.find(lp) != std::string::npos || lp.find(lg) != std::string::npos) {
                    matchIdx = i;
                    break;
                }
            }
        }
        if (matchIdx == static_cast<size_t>(-1)) continue;
        matchedIndices.insert(matchIdx);

        GpuTelemetry& g = gpus[matchIdx];
        g.pciBus = pg.bus;
        g.pciDevice = pg.device;
        g.pciFunction = pg.function;

        bool pmOk = false;
        if (adl_->pmLogGet) {
            AdlPmLogDataOutput pm{};
            std::memset(&pm, 0, sizeof(pm));
            pm.size = sizeof(pm);
            if (adl_->pmLogGet(adl_->context, pg.adapterIndex, &pm) == 0) {
                auto readSensor = [&](int id, double& dst, bool& flag) -> bool {
                    if (id >= 0 && id < kAdlPmLogMaxSensors && pm.sensors[id].supported) {
                        dst = static_cast<double>(pm.sensors[id].value);
                        flag = true;
                        return true;
                    }
                    return false;
                };

                double tmp = 0.0;
                bool ok = false;
                if (readSensor(1 /*GFXCLK*/, tmp, ok) && tmp >= 0 && tmp < 5000) {
                    g.coreClockMhz = tmp; g.hasCoreClock = true; pmOk = true;
                }
                if (readSensor(2 /*MEMCLK*/, tmp, ok) && tmp >= 0 && tmp < 6000) {
                    g.memClockMhz = tmp; g.hasMemClock = true; pmOk = true;
                }
                if (readSensor(8 /*TEMP_EDGE*/, tmp, ok) && tmp > 0 && tmp < 130) {
                    g.tempEdgeC = tmp; g.hasTempEdge = true; pmOk = true;
                }
                if (readSensor(27 /*TEMP_HOTSPOT*/, tmp, ok) && tmp > 0 && tmp < 135) {
                    g.tempHotspotC = tmp; g.hasTempHotspot = true; pmOk = true;
                }
                if (readSensor(9 /*TEMP_MEM*/, tmp, ok) && tmp > 0 && tmp < 130) {
                    g.tempMemC = tmp; g.hasTempMem = true; pmOk = true;
                }
                if (readSensor(14 /*FAN_RPM*/, tmp, ok) && tmp >= 0 && tmp < 10000) {
                    g.fanRpm = tmp; g.hasFanRpm = true; pmOk = true;
                }
                if (readSensor(15 /*FAN_PCT*/, tmp, ok) && tmp >= 0 && tmp <= 100) {
                    g.fanPct = tmp; g.hasFanPct = true; pmOk = true;
                }
                if (readSensor(19 /*ACTIVITY_GFX*/, tmp, ok) && tmp >= 0 && tmp <= 100) {
                    g.usagePct = tmp; pmOk = true;
                }
                if (readSensor(20 /*ACTIVITY_MEM*/, tmp, ok) && tmp >= 0 && tmp <= 100) {
                    g.memControllerPct = tmp;
                }
                if (readSensor(21 /*GFX_VOLTAGE*/, tmp, ok) && tmp > 100 && tmp < 2500) {
                    g.voltageMv = tmp; g.hasVoltage = true; pmOk = true;
                }
                if (readSensor(73 /*BOARD_POWER*/, tmp, ok) && tmp > 0 && tmp < 1000) {
                    g.powerW = tmp; g.hasPower = true; pmOk = true;
                } else if (readSensor(23 /*ASIC_POWER*/, tmp, ok) && tmp > 0 && tmp < 1000) {
                    g.powerW = tmp; g.hasPower = true; pmOk = true;
                } else if (readSensor(17 /*SOC_POWER*/, tmp, ok) && tmp > 0 && tmp < 1000) {
                    g.powerW = tmp; g.hasPower = true; pmOk = true;
                }

                // Throttle telemetry
                std::vector<std::string> thr;
                if (pm.sensors[52].supported && pm.sensors[52].value > 0) thr.push_back("Thermal");
                if (pm.sensors[55].supported && pm.sensors[55].value > 0) thr.push_back("Power");
                if (pm.sensors[56].supported && pm.sensors[56].value > 0) thr.push_back("TDC");
                if (!thr.empty()) {
                    std::ostringstream oss;
                    for (size_t i = 0; i < thr.size(); ++i) { if (i) oss << ", "; oss << thr[i]; }
                    g.throttleReason = oss.str();
                } else if (pmOk) {
                    g.throttleReason = "None";
                }
            }
        }

        // Legacy OverdriveN fallback (for Vega APUs / Polaris cards where PMLog may not report all fields)
        if (adl_->odnTempGet) {
            if (!g.hasTempEdge) {
                int millideg = 0;
                if (adl_->odnTempGet(adl_->context, pg.adapterIndex, 1 /*EDGE*/, &millideg) == 0 && millideg > 1000 && millideg < 130000) {
                    g.tempEdgeC = static_cast<double>(millideg) / 1000.0;
                    g.hasTempEdge = true;
                    pmOk = true;
                }
            }
            if (!g.hasTempHotspot) {
                int millideg = 0;
                if (adl_->odnTempGet(adl_->context, pg.adapterIndex, 2 /*HOTSPOT*/, &millideg) == 0 && millideg > 1000 && millideg < 135000) {
                    g.tempHotspotC = static_cast<double>(millideg) / 1000.0;
                    g.hasTempHotspot = true;
                }
            }
        }

        if (adl_->odnPerfGet && (!g.hasCoreClock || !g.hasVoltage)) {
            AdlODNPerformanceStatus ps{};
            if (adl_->odnPerfGet(adl_->context, pg.adapterIndex, &ps) == 0) {
                if (!g.hasCoreClock && ps.iCoreClock > 0) {
                    g.coreClockMhz = static_cast<double>(ps.iCoreClock) / 100.0; // ADL ODN is in 10kHz units
                    g.hasCoreClock = true;
                    pmOk = true;
                }
                if (!g.hasMemClock && ps.iMemoryClock > 0) {
                    g.memClockMhz = static_cast<double>(ps.iMemoryClock) / 100.0;
                    g.hasMemClock = true;
                }
                if (!g.hasVoltage && ps.iVDDC > 100 && ps.iVDDC < 2500) {
                    g.voltageMv = static_cast<double>(ps.iVDDC);
                    g.hasVoltage = true;
                }
                if (ps.iCurrentBusSpeed > 0) g.pcieGen = static_cast<uint32_t>(ps.iCurrentBusSpeed);
                if (ps.iCurrentBusLanes > 0) g.pcieWidth = static_cast<uint32_t>(ps.iCurrentBusLanes);
            }
        }

        if (adl_->dedVramGet && g.vramDedicatedUsed == 0) {
            int vramMb = 0;
            if (adl_->dedVramGet(adl_->context, pg.adapterIndex, &vramMb) == 0 && vramMb > 0) {
                g.vramDedicatedUsed = static_cast<uint64_t>(vramMb) * 1024ULL * 1024ULL;
            }
        }

        if (pmOk) {
            g.backendName = "AMD ADL2 PMLog";
        }
    }
}

void GpuMonitor::initIgcl() {
    HMODULE dll = LoadLibraryW(L"ControlLib.dll");
    if (!dll) return;

    auto* ig = new IgclBackend();
    ig->dll = dll;
    ig->ctlInit      = reinterpret_cast<IgclBackend::InitFn>(GetProcAddress(dll, "ctlInit"));
    ig->ctlClose     = reinterpret_cast<IgclBackend::CloseFn>(GetProcAddress(dll, "ctlClose"));
    ig->ctlEnum      = reinterpret_cast<IgclBackend::EnumFn>(GetProcAddress(dll, "ctlEnumerateDevices"));
    ig->ctlTelemetry = reinterpret_cast<IgclBackend::TelFn>(GetProcAddress(dll, "ctlPowerTelemetryGet"));

    if (!ig->ctlInit || !ig->ctlEnum || !ig->ctlTelemetry) {
        FreeLibrary(dll);
        delete ig;
        return;
    }

    CtlInitArgs args{};
    args.Size = sizeof(args);
    args.Version = 0;
    args.AppVersion = (1u << 16); // IGCL 1.0
    if (ig->ctlInit(&args, &ig->apiHandle) != 0 || !ig->apiHandle) {
        FreeLibrary(dll);
        delete ig;
        return;
    }

    uint32_t count = 0;
    if (ig->ctlEnum(ig->apiHandle, &count, nullptr) == 0 && count > 0 && count < 16) {
        std::vector<void*> handles(count, nullptr);
        if (ig->ctlEnum(ig->apiHandle, &count, handles.data()) == 0) {
            for (void* h : handles) {
                if (h) ig->devices.push_back({ h, 0.0, 0.0, 0.0, false });
            }
        }
    }

    if (ig->devices.empty()) {
        if (ig->ctlClose) ig->ctlClose(ig->apiHandle);
        FreeLibrary(dll);
        delete ig;
        return;
    }
    igcl_ = ig;
}

void GpuMonitor::sampleIgcl(std::vector<GpuTelemetry>& gpus) {
    if (!igcl_) return;
    size_t igIdx = 0;
    for (auto& g : gpus) {
        if (g.vendorId != 0x8086 || igIdx >= igcl_->devices.size()) continue;
        auto& st = igcl_->devices[igIdx++];

        CtlPowerTelemetry tel{};
        tel.Size = sizeof(tel);
        tel.Version = 1;
        if (igcl_->ctlTelemetry(st.handle, &tel) != 0) continue;

        g.backendName = "Intel IGCL";
        if (tel.gpuCurrentTemperature.bSupported) {
            double c = ctlReadItem(tel.gpuCurrentTemperature);
            if (c > 0.0 && c < 130.0) { g.tempEdgeC = c; g.hasTempEdge = true; }
        }
        if (tel.vramCurrentTemperature.bSupported) {
            double c = ctlReadItem(tel.vramCurrentTemperature);
            if (c > 0.0 && c < 130.0) { g.tempMemC = c; g.hasTempMem = true; }
        }
        if (tel.gpuCurrentClockFrequency.bSupported) {
            double mhz = ctlReadItem(tel.gpuCurrentClockFrequency);
            if (mhz > 0.0 && mhz < 6000.0) { g.coreClockMhz = mhz; g.hasCoreClock = true; }
        }
        if (tel.vramCurrentClockFrequency.bSupported) {
            double mhz = ctlReadItem(tel.vramCurrentClockFrequency);
            if (mhz > 0.0 && mhz < 10000.0) { g.memClockMhz = mhz; g.hasMemClock = true; }
        }
        if (tel.gpuVoltage.bSupported) {
            double v = ctlReadItem(tel.gpuVoltage);
            if (v > 0.0 && v < 5.0) { g.voltageMv = v * 1000.0; g.hasVoltage = true; }
        }
        if (tel.fanSpeed[0].bSupported) {
            double rpm = ctlReadItem(tel.fanSpeed[0]);
            if (rpm >= 0.0 && rpm < 10000.0) { g.fanRpm = rpm; g.hasFanRpm = true; }
        }

        double curT = ctlReadItem(tel.timeStamp);
        double curE = tel.totalCardEnergyCounter.bSupported ? ctlReadItem(tel.totalCardEnergyCounter)
                                                            : ctlReadItem(tel.gpuEnergyCounter);
        if (st.hasPrev && curT > st.prevTime && curE >= st.prevEnergy) {
            double dt = curT - st.prevTime;
            if (dt > 0.05) {
                double w = (curE - st.prevEnergy) / dt;
                if (w >= 0.0 && w < 800.0) { g.powerW = w; g.hasPower = true; }
            }
        }
        st.prevTime = curT;
        st.prevEnergy = curE;
        st.hasPrev = true;
    }
}

void GpuMonitor::sample(std::vector<GpuTelemetry>& outGpus, int& primaryIndex, BareMetalStatus& status) {
    outGpus.clear();
    outGpus.reserve(dxgiGpus_.size());

    for (const auto& entry : dxgiGpus_) {
        GpuTelemetry g = entry.baseInfo;

        if (entry.adapter3) {
            DXGI_QUERY_VIDEO_MEMORY_INFO localInfo{};
            if (SUCCEEDED(entry.adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &localInfo))) {
                g.vramDedicatedBudget = localInfo.Budget;
                if (g.vramDedicatedUsed == 0) g.vramDedicatedUsed = localInfo.CurrentUsage;
            }
            if (g.isUnifiedMemory) {
                DXGI_QUERY_VIDEO_MEMORY_INFO nonLocalInfo{};
                if (SUCCEEDED(entry.adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &nonLocalInfo))) {
                    if (g.vramSharedUsed == 0) g.vramSharedUsed = nonLocalInfo.CurrentUsage;
                }
            }
        }
        outGpus.push_back(std::move(g));
    }

    // 1. Universal WDDM PDH (all GPUs, system-wide VRAM + per-engine breakdown)
    sampleWddmPdh(outGpus);

    // 2. Vendor bare-metal telemetry overlays
    sampleNvml(outGpus);
    sampleAdl(outGpus);
    sampleIgcl(outGpus);

    // Finalize VRAM percentage & backend summary (using unified GPU memory for UMA adapters!)
    std::set<std::string> backends;
    for (auto& g : outGpus) {
        uint64_t effUsed  = g.effectiveVramUsed();
        uint64_t effTotal = g.effectiveVramTotal();
        if (effTotal > 0) {
            g.vramUsedPct = std::clamp(
                100.0 * static_cast<double>(effUsed) / static_cast<double>(effTotal),
                0.0, 100.0);
        }
        backends.insert(g.backendName);
    }

    std::ostringstream bss;
    bool first = true;
    for (const auto& b : backends) {
        if (!first) bss << " + ";
        bss << b;
        first = false;
    }
    status.gpuBackends = bss.str();

    primaryIndex = 0;
    for (size_t i = 0; i < outGpus.size(); ++i) {
        if (outGpus[i].isDiscrete) {
            primaryIndex = static_cast<int>(i);
            break;
        }
    }
}

} // namespace pm
