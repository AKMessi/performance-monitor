#include "telemetry/npu_monitor.h"

#include <unknwn.h>
#include <setupapi.h>
#include <pdhmsg.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

namespace pm {

namespace {

// Exact Microsoft DXCore COM IIDs & Attribute GUIDs (dxcore_interface.h)
static const GUID kIID_IDXCoreAdapterFactory = { 0x78ee5945, 0xc36e, 0x4b13, { 0xa6, 0x69, 0x00, 0x5d, 0xd1, 0x1c, 0x0f, 0x06 } };
static const GUID kIID_IDXCoreAdapterList    = { 0x526c7776, 0x40e9, 0x459b, { 0xb7, 0x11, 0xf3, 0x2a, 0xd7, 0x6d, 0xfc, 0x28 } };
static const GUID kIID_IDXCoreAdapter        = { 0xf0db4c7f, 0xfe5a, 0x42a2, { 0xbd, 0x62, 0xf2, 0xa6, 0xcf, 0x6f, 0xc8, 0x3e } };

static const GUID kAttrD3D12Graphics         = { 0x0c9ece4d, 0x2f6e, 0x4f01, { 0x8c, 0x96, 0xe8, 0x9e, 0x33, 0x1b, 0x47, 0xb1 } };
static const GUID kAttrD3D12CoreCompute      = { 0x248e2800, 0xa793, 0x4724, { 0xab, 0xaa, 0x23, 0xa6, 0xde, 0x1b, 0xe0, 0x90 } };
static const GUID kAttrD3D12GenericMl        = { 0xb71b0d41, 0x1088, 0x422f, { 0xa2, 0x7c, 0x02, 0x50, 0xb7, 0xd3, 0xa9, 0x88 } };
static const GUID kAttrHardwareTypeNpu       = { 0xd46140c4, 0xadd7, 0x451b, { 0x9e, 0x56, 0x06, 0xfe, 0x8c, 0x3b, 0x58, 0xed } };

// Windows 11 Device Manager "Neural processors" / "Compute accelerators" class GUID
static const GUID kGuidDevClassComputeAccel  = { 0xf01a9d53, 0x3ff6, 0x48d2, { 0x9f, 0x97, 0xc8, 0xa7, 0x00, 0x4b, 0xe1, 0x0c } };

struct PM_DXCoreHardwareID {
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t subSysID;
    uint32_t revision;
};

// Pure C-style COM vtables (exact Microsoft dxcore_interface.h ABI; 100% immune to C++ -O3 devirtualization!)
struct PM_DXCoreAdapter;
struct PM_DXCoreAdapterList;
struct PM_DXCoreAdapterFactory;

struct PM_DXCoreAdapterVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(PM_DXCoreAdapter*, REFIID, void**);
    ULONG   (STDMETHODCALLTYPE *AddRef)(PM_DXCoreAdapter*);
    ULONG   (STDMETHODCALLTYPE *Release)(PM_DXCoreAdapter*);
    bool    (STDMETHODCALLTYPE *IsValid)(PM_DXCoreAdapter*);
    bool    (STDMETHODCALLTYPE *IsAttributeSupported)(PM_DXCoreAdapter*, REFGUID);
    bool    (STDMETHODCALLTYPE *IsPropertySupported)(PM_DXCoreAdapter*, uint32_t);
    HRESULT (STDMETHODCALLTYPE *GetProperty)(PM_DXCoreAdapter*, uint32_t, size_t, void*);
    HRESULT (STDMETHODCALLTYPE *GetPropertySize)(PM_DXCoreAdapter*, uint32_t, size_t*);
};
struct PM_DXCoreAdapter {
    const PM_DXCoreAdapterVtbl* lpVtbl;
};

struct PM_DXCoreAdapterListVtbl {
    HRESULT  (STDMETHODCALLTYPE *QueryInterface)(PM_DXCoreAdapterList*, REFIID, void**);
    ULONG    (STDMETHODCALLTYPE *AddRef)(PM_DXCoreAdapterList*);
    ULONG    (STDMETHODCALLTYPE *Release)(PM_DXCoreAdapterList*);
    HRESULT  (STDMETHODCALLTYPE *GetAdapter)(PM_DXCoreAdapterList*, uint32_t, REFIID, void**);
    uint32_t (STDMETHODCALLTYPE *GetAdapterCount)(PM_DXCoreAdapterList*);
};
struct PM_DXCoreAdapterList {
    const PM_DXCoreAdapterListVtbl* lpVtbl;
};

struct PM_DXCoreAdapterFactoryVtbl {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(PM_DXCoreAdapterFactory*, REFIID, void**);
    ULONG   (STDMETHODCALLTYPE *AddRef)(PM_DXCoreAdapterFactory*);
    ULONG   (STDMETHODCALLTYPE *Release)(PM_DXCoreAdapterFactory*);
    HRESULT (STDMETHODCALLTYPE *CreateAdapterList)(PM_DXCoreAdapterFactory*, uint32_t, const GUID*, REFIID, void**);
};
struct PM_DXCoreAdapterFactory {
    const PM_DXCoreAdapterFactoryVtbl* lpVtbl;
};

// Exact Windows 64-bit (x64 & ARM64) D3DKMTQueryStatistics ABI verified against Windows 11 dxgkrnl
struct PM_D3DKMT_QUERYSTATISTICS {
    uint32_t Type;          // 0=ADAPTER, 3=SEGMENT, 5=NODE
    LUID     AdapterLuid;
    HANDLE   hProcess;
    uint8_t  QueryResult[776];
    union {
        struct { uint32_t SegmentId; } QuerySegment;
        struct { uint32_t NodeId; }    QueryNode;
        uint8_t Pad[32];
    };
};

using D3DKMTQueryStatisticsFn = LONG(WINAPI*)(PM_D3DKMT_QUERYSTATISTICS*);

D3DKMTQueryStatisticsFn getD3dkmtQueryStats() {
    static auto fn = reinterpret_cast<D3DKMTQueryStatisticsFn>(
        GetProcAddress(GetModuleHandleW(L"gdi32.dll"), "D3DKMTQueryStatistics"));
    return fn;
}

std::string toLowerCopy(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string vendorFromIdOrName(uint32_t vid, const std::string& name) {
    switch (vid) {
        case 0x17CB:
        case 0x5143:
        case 0x4D4F:
        case 0x4351:
        case 0x4D4F4351:
        case 0x51434F4D: return "Qualcomm";
        case 0x8086: return "Intel";
        case 0x1002:
        case 0x1022: return "AMD";
        case 0x10DE: return "NVIDIA";
        case 0x106B: return "Apple";
        default: break;
    }
    std::string l = toLowerCopy(name);
    if (l.find("qualcomm") != std::string::npos || l.find("hexagon") != std::string::npos || l.find("snapdragon") != std::string::npos)
        return "Qualcomm";
    if (l.find("intel") != std::string::npos) return "Intel";
    if (l.find("amd") != std::string::npos || l.find("ryzen") != std::string::npos || l.find("xdna") != std::string::npos)
        return "AMD";
    if (l.find("apple") != std::string::npos) return "Apple";
    return "NPU";
}

bool looksLikeNpuName(const std::string& name) {
    std::string l = toLowerCopy(name);
    return (l.find("npu") != std::string::npos ||
            l.find("hexagon") != std::string::npos ||
            l.find("neural") != std::string::npos ||
            l.find("ai boost") != std::string::npos ||
            l.find("ipu") != std::string::npos ||
            l.find("xdna") != std::string::npos ||
            l.find("ryzen ai") != std::string::npos ||
            l.find("tensor") != std::string::npos);
}

std::string formatDriverVersion(uint64_t ver) {
    if (ver == 0) return {};
    uint16_t a = static_cast<uint16_t>((ver >> 48) & 0xFFFF);
    uint16_t b = static_cast<uint16_t>((ver >> 32) & 0xFFFF);
    uint16_t c = static_cast<uint16_t>((ver >> 16) & 0xFFFF);
    uint16_t d = static_cast<uint16_t>(ver & 0xFFFF);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", a, b, c, d);
    return buf;
}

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

} // namespace

NpuMonitor::NpuMonitor() {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    qpcFreq_ = (f.QuadPart > 0) ? f.QuadPart : 10000000LL;
}

NpuMonitor::~NpuMonitor() {
    if (pdhQuery_) {
        PdhCloseQuery(pdhQuery_);
        pdhQuery_ = nullptr;
    }
}

void NpuMonitor::init() {
    if (!detectViaDxCore()) {
        detectViaSetupApi();
    }

    if (baseInfo_.present && hasLuid_) {
        // Query initial D3DKMT node/segment topology and seed baseline ticks
        if (auto qs = getD3dkmtQueryStats()) {
            PM_D3DKMT_QUERYSTATISTICS adp{};
            adp.Type = 0; // D3DKMT_QUERYSTATISTICS_ADAPTER
            adp.AdapterLuid = adapterLuid_;
            if (qs(&adp) == 0) {
                uint32_t nbSeg = 0, nodeCnt = 0;
                std::memcpy(&nbSeg, adp.QueryResult + 0, 4);
                std::memcpy(&nodeCnt, adp.QueryResult + 4, 4);
                baseInfo_.segmentCount = std::min<uint32_t>(nbSeg, 64);
                baseInfo_.nodeCount = std::min<uint32_t>(nodeCnt, 64);

                prevNodeRunningTime_.assign(baseInfo_.nodeCount, 0);
                for (uint32_t n = 0; n < baseInfo_.nodeCount; ++n) {
                    PM_D3DKMT_QUERYSTATISTICS ns{};
                    ns.Type = 5; // D3DKMT_QUERYSTATISTICS_NODE
                    ns.AdapterLuid = adapterLuid_;
                    ns.QueryNode.NodeId = n;
                    if (qs(&ns) == 0) {
                        std::memcpy(&prevNodeRunningTime_[n], ns.QueryResult, 8);
                    }
                }
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                prevQpc_ = now.QuadPart;
                hasPrevSample_ = true;
            }
        }
        initPdhForLuid();
    }
}

bool NpuMonitor::detectViaDxCore() {
    HMODULE dx = LoadLibraryW(L"dxcore.dll");
    if (!dx) return false;

    using CreateFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
    auto createFactory = reinterpret_cast<CreateFactoryFn>(GetProcAddress(dx, "DXCoreCreateAdapterFactory"));
    if (!createFactory) {
        FreeLibrary(dx);
        return false;
    }

    PM_DXCoreAdapterFactory* factory = nullptr;
    if (FAILED(createFactory(kIID_IDXCoreAdapterFactory, reinterpret_cast<void**>(&factory))) || !factory) {
        FreeLibrary(dx);
        return false;
    }

    bool found = false;

    auto scanAttribute = [&](const GUID& attr, bool requireNonGraphics, bool requireNpuName) {
        if (found) return;
        PM_DXCoreAdapterList* list = nullptr;
        if (FAILED(factory->lpVtbl->CreateAdapterList(factory, 1, &attr, kIID_IDXCoreAdapterList,
                                                      reinterpret_cast<void**>(&list))) || !list) {
            return;
        }
        uint32_t count = list->lpVtbl->GetAdapterCount(list);
        for (uint32_t i = 0; i < count; ++i) {
            PM_DXCoreAdapter* adp = nullptr;
            if (FAILED(list->lpVtbl->GetAdapter(list, i, kIID_IDXCoreAdapter,
                                                reinterpret_cast<void**>(&adp))) || !adp) continue;

            bool isHw = false;
            if (adp->lpVtbl->IsPropertySupported(adp, 11 /*IsHardware*/)) {
                adp->lpVtbl->GetProperty(adp, 11, sizeof(isHw), &isHw);
            }
            bool isGfx = adp->lpVtbl->IsAttributeSupported(adp, kAttrD3D12Graphics);

            char descBuf[256] = {};
            if (adp->lpVtbl->IsPropertySupported(adp, 2 /*DriverDescription*/)) {
                adp->lpVtbl->GetProperty(adp, 2, sizeof(descBuf) - 1, descBuf);
            }
            std::string desc = trimCopy(descBuf);

            bool accept = isHw && (!requireNonGraphics || !isGfx) && (!requireNpuName || looksLikeNpuName(desc));
            if (accept) {
                LUID luid{};
                uint64_t drvVer = 0, dedMem = 0, shdMem = 0;
                PM_DXCoreHardwareID hwId{};

                if (adp->lpVtbl->IsPropertySupported(adp, 0)) adp->lpVtbl->GetProperty(adp, 0, sizeof(luid), &luid);
                if (adp->lpVtbl->IsPropertySupported(adp, 1)) adp->lpVtbl->GetProperty(adp, 1, sizeof(drvVer), &drvVer);
                if (adp->lpVtbl->IsPropertySupported(adp, 3)) adp->lpVtbl->GetProperty(adp, 3, sizeof(hwId), &hwId);
                if (adp->lpVtbl->IsPropertySupported(adp, 7)) adp->lpVtbl->GetProperty(adp, 7, sizeof(dedMem), &dedMem);
                if (adp->lpVtbl->IsPropertySupported(adp, 9)) adp->lpVtbl->GetProperty(adp, 9, sizeof(shdMem), &shdMem);

                baseInfo_.present = true;
                baseInfo_.name = desc.empty() ? "Neural Processing Unit (NPU)" : desc;
                baseInfo_.vendorId = hwId.vendorID;
                baseInfo_.deviceId = hwId.deviceID;
                baseInfo_.vendor = vendorFromIdOrName(hwId.vendorID, baseInfo_.name);
                baseInfo_.driverVersion = formatDriverVersion(drvVer);
                baseInfo_.luid = (static_cast<uint64_t>(static_cast<uint32_t>(luid.HighPart)) << 32) |
                                 static_cast<uint64_t>(luid.LowPart);
                baseInfo_.memTotalBytes = (dedMem > 0) ? dedMem : shdMem;
                baseInfo_.backendName = "DXCore MCDM";

                adapterLuid_ = luid;
                hasLuid_ = (baseInfo_.luid != 0);
                found = true;
                adp->lpVtbl->Release(adp);
                break;
            }
            adp->lpVtbl->Release(adp);
        }
        list->lpVtbl->Release(list);
    };

    // Priority 1: Explicit Windows 11 NPU hardware type attribute (Hexagon / AI Boost / Ryzen AI)
    scanAttribute(kAttrHardwareTypeNpu, false, false);
    // Priority 2: Generic ML compute-only MCDM adapter (Windows 11 22H2/23H2 NPUs)
    scanAttribute(kAttrD3D12GenericMl, true, false);
    // Priority 3: Core Compute non-graphics MCDM adapter matching NPU/Hexagon/AI/IPU/XDNA
    scanAttribute(kAttrD3D12CoreCompute, true, true);
    // Priority 4: Any Core Compute non-graphics hardware MCDM accelerator
    scanAttribute(kAttrD3D12CoreCompute, true, false);

    factory->lpVtbl->Release(factory);
    FreeLibrary(dx);
    return found;
}

bool NpuMonitor::detectViaSetupApi() {
    HDEVINFO devs = SetupDiGetClassDevsW(&kGuidDevClassComputeAccel, nullptr, nullptr, DIGCF_PRESENT);
    if (devs == INVALID_HANDLE_VALUE) return false;

    SP_DEVINFO_DATA data{};
    data.cbSize = sizeof(data);
    bool found = false;

    for (DWORD i = 0; SetupDiEnumDeviceInfo(devs, i, &data); ++i) {
        wchar_t nameBuf[256] = {};
        if (!SetupDiGetDeviceRegistryPropertyW(devs, &data, SPDRP_FRIENDLYNAME, nullptr,
                                               reinterpret_cast<PBYTE>(nameBuf), sizeof(nameBuf) - 2, nullptr)) {
            SetupDiGetDeviceRegistryPropertyW(devs, &data, SPDRP_DEVICEDESC, nullptr,
                                              reinterpret_cast<PBYTE>(nameBuf), sizeof(nameBuf) - 2, nullptr);
        }
        std::string name = trimCopy(wideToUtf8(nameBuf));
        if (!name.empty()) {
            baseInfo_.present = true;
            baseInfo_.name = name;
            baseInfo_.vendor = vendorFromIdOrName(0, name);
            baseInfo_.backendName = "ComputeAccelerator";
            found = true;
            break;
        }
    }

    SetupDiDestroyDeviceInfoList(devs);
    return found;
}

void NpuMonitor::initPdhForLuid() {
    if (PdhOpenQueryW(nullptr, 0, &pdhQuery_) != ERROR_SUCCESS) {
        pdhQuery_ = nullptr;
        return;
    }
    bool ok1 = (PdhAddEnglishCounterW(pdhQuery_, L"\\GPU Engine(*)\\Utilization Percentage", 0, &cGpuEngine_) == ERROR_SUCCESS);
    PdhAddEnglishCounterW(pdhQuery_, L"\\GPU Adapter Memory(*)\\Shared Usage", 0, &cMemShared_);
    PdhAddEnglishCounterW(pdhQuery_, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &cMemDed_);

    if (ok1) {
        PdhCollectQueryData(pdhQuery_);
        pdhReady_ = true;
    } else {
        PdhCloseQuery(pdhQuery_);
        pdhQuery_ = nullptr;
    }
}

bool NpuMonitor::sampleD3dkmt(NpuTelemetry& out, double dtSec) {
    if (!hasLuid_) return false;
    auto qs = getD3dkmtQueryStats();
    if (!qs) return false;

    bool anyOk = false;

    // 1. Live NPU Utilization % from dxgkrnl node RunningTime deltas (100ns ticks)
    if (out.nodeCount > 0 && prevNodeRunningTime_.size() == out.nodeCount) {
        double maxNodePct = 0.0;
        const double dt100ns = dtSec * 1e7;
        for (uint32_t n = 0; n < out.nodeCount; ++n) {
            PM_D3DKMT_QUERYSTATISTICS ns{};
            ns.Type = 5; // D3DKMT_QUERYSTATISTICS_NODE
            ns.AdapterLuid = adapterLuid_;
            ns.QueryNode.NodeId = n;
            if (qs(&ns) == 0) {
                anyOk = true;
                int64_t curRun = 0;
                std::memcpy(&curRun, ns.QueryResult, 8);
                if (hasPrevSample_ && curRun >= prevNodeRunningTime_[n] && dt100ns > 1.0) {
                    double pct = 100.0 * static_cast<double>(curRun - prevNodeRunningTime_[n]) / dt100ns;
                    if (pct > maxNodePct) maxNodePct = pct;
                }
                prevNodeRunningTime_[n] = curRun;
            }
        }
        if (anyOk) {
            out.usagePct = std::clamp(maxNodePct, 0.0, 100.0);
        }
    }

    // 2. Live NPU Resident Memory across segments
    if (out.segmentCount > 0) {
        uint64_t totalResident = 0;
        bool segOk = false;
        for (uint32_t s = 0; s < out.segmentCount; ++s) {
            PM_D3DKMT_QUERYSTATISTICS sg{};
            sg.Type = 3; // D3DKMT_QUERYSTATISTICS_SEGMENT
            sg.AdapterLuid = adapterLuid_;
            sg.QuerySegment.SegmentId = s;
            if (qs(&sg) == 0) {
                uint64_t bytesResident = 0;
                std::memcpy(&bytesResident, sg.QueryResult + 16, 8);
                totalResident += bytesResident;
                segOk = true;
            }
        }
        if (segOk) {
            out.memUsedBytes = totalResident;
        }
    }

    return anyOk;
}

void NpuMonitor::samplePdhFallback(NpuTelemetry& out) {
    if (!pdhReady_ || !pdhQuery_ || !hasLuid_) return;
    if (PdhCollectQueryData(pdhQuery_) != ERROR_SUCCESS) return;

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

    std::vector<uint8_t> engBuf, shdBuf, dedBuf;
    DWORD engCnt = 0, shdCnt = 0, dedCnt = 0;

    if (auto* items = readArray(cGpuEngine_, engBuf, engCnt)) {
        double sumUtil = 0.0;
        for (DWORD i = 0; i < engCnt; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            uint64_t luid = 0;
            if (parsePdhLuid(items[i].szName, luid) && luid == baseInfo_.luid) {
                sumUtil += std::max(0.0, items[i].FmtValue.doubleValue);
            }
        }
        out.usagePct = std::max(out.usagePct, std::clamp(sumUtil, 0.0, 100.0));
    }

    uint64_t pdhMem = 0;
    if (auto* items = readArray(cMemDed_, dedBuf, dedCnt)) {
        for (DWORD i = 0; i < dedCnt; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            uint64_t luid = 0;
            if (parsePdhLuid(items[i].szName, luid) && luid == baseInfo_.luid) {
                pdhMem += static_cast<uint64_t>(std::max(0.0, items[i].FmtValue.doubleValue));
            }
        }
    }
    if (auto* items = readArray(cMemShared_, shdBuf, shdCnt)) {
        for (DWORD i = 0; i < shdCnt; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            uint64_t luid = 0;
            if (parsePdhLuid(items[i].szName, luid) && luid == baseInfo_.luid) {
                pdhMem += static_cast<uint64_t>(std::max(0.0, items[i].FmtValue.doubleValue));
            }
        }
    }
    if (pdhMem > out.memUsedBytes) out.memUsedBytes = pdhMem;
}

void NpuMonitor::sample(NpuTelemetry& out, BareMetalStatus& status) {
    out = baseInfo_;
    status.npuDetected = baseInfo_.present;
    if (!baseInfo_.present) return;

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    double dtSec = hasPrevSample_ ? static_cast<double>(now.QuadPart - prevQpc_) / static_cast<double>(qpcFreq_) : 0.5;
    if (dtSec < 0.05) dtSec = 0.05;

    sampleD3dkmt(out, dtSec);
    samplePdhFallback(out);

    if (out.memTotalBytes > 0) {
        out.memUsedPct = std::clamp(
            100.0 * static_cast<double>(out.memUsedBytes) / static_cast<double>(out.memTotalBytes),
            0.0, 100.0);
    }

    prevQpc_ = now.QuadPart;
    hasPrevSample_ = true;
}

} // namespace pm
