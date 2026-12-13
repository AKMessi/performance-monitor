#include "telemetry/hardware_id.h"

#include <cstring>
#include <cmath>
#include <sstream>
#include <iomanip>
#include <set>
#include <map>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
#define PULSEMON_ARCH_X86 1
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#else
#define PULSEMON_ARCH_X86 0
#endif

namespace pm {

namespace {

#if PULSEMON_ARCH_X86
inline void cpuidEx(int out[4], int leaf, int subleaf = 0) {
#if defined(_MSC_VER)
    __cpuidex(out, leaf, subleaf);
#else
    unsigned int a = 0, b = 0, c = 0, d = 0;
    __cpuid_count(static_cast<unsigned int>(leaf), static_cast<unsigned int>(subleaf), a, b, c, d);
    out[0] = static_cast<int>(a);
    out[1] = static_cast<int>(b);
    out[2] = static_cast<int>(c);
    out[3] = static_cast<int>(d);
#endif
}
#endif

std::string readRegistryCpuString(const wchar_t* valueName) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                      0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return {};
    }
    wchar_t buf[256] = {};
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    std::string out;
    if (RegQueryValueExW(hKey, valueName, nullptr, nullptr, reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS) {
        out = trimCopy(wideToUtf8(buf));
    }
    RegCloseKey(hKey);
    return out;
}

std::string collapseSpaces(const std::string& raw) {
    std::string clean;
    bool prevSpace = false;
    for (char ch : raw) {
        if (ch == ' ' || ch == '\t') {
            if (!prevSpace) clean.push_back(' ');
            prevSpace = true;
        } else {
            clean.push_back(ch);
            prevSpace = false;
        }
    }
    return trimCopy(clean);
}

struct RawSmbiosHeader {
    BYTE used20CallingMethod;
    BYTE smbiosMajorVersion;
    BYTE smbiosMinorVersion;
    BYTE dmiRevision;
    DWORD length;
};

std::string getSmbiosString(const uint8_t* strArea, const uint8_t* end, uint8_t index) {
    if (index == 0 || strArea >= end) return {};
    const uint8_t* cur = strArea;
    uint8_t currentIdx = 1;
    while (cur < end && *cur != 0) {
        const char* start = reinterpret_cast<const char*>(cur);
        size_t len = 0;
        while (cur < end && *cur != 0) {
            ++cur;
            ++len;
        }
        if (currentIdx == index) {
            return trimCopy(std::string(start, len));
        }
        ++cur; // skip null terminator
        ++currentIdx;
    }
    return {};
}

uint16_t readU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string smbiosMemTypeToStr(uint8_t code) {
    switch (code) {
        case 0x12: return "DDR";
        case 0x13: return "DDR2";
        case 0x14: return "DDR2 FB-DIMM";
        case 0x18: return "DDR3";
        case 0x1A: return "DDR4";
        case 0x1B: return "LPDDR";
        case 0x1C: return "LPDDR2";
        case 0x1D: return "LPDDR3";
        case 0x1E: return "LPDDR4";
        case 0x22: return "DDR5";
        case 0x23: return "LPDDR5";
        default:   return "DRAM";
    }
}

void probeCpuid(HardwareIdentity& hw) {
#if PULSEMON_ARCH_X86
    int regs[4] = {};
    cpuidEx(regs, 0, 0);
    int maxBasicLeaf = regs[0];

    char vendor[13] = {};
    std::memcpy(vendor + 0, &regs[1], 4);
    std::memcpy(vendor + 4, &regs[3], 4);
    std::memcpy(vendor + 8, &regs[2], 4);
    hw.cpuVendor = vendor;

    std::vector<std::string> isa;
    if (maxBasicLeaf >= 1) {
        cpuidEx(regs, 1, 0);
        uint32_t eax = static_cast<uint32_t>(regs[0]);
        uint32_t ecx = static_cast<uint32_t>(regs[2]);
        uint32_t edx = static_cast<uint32_t>(regs[3]);

        uint32_t stepping = eax & 0xF;
        uint32_t model = (eax >> 4) & 0xF;
        uint32_t family = (eax >> 8) & 0xF;
        uint32_t extModel = (eax >> 16) & 0xF;
        uint32_t extFamily = (eax >> 20) & 0xFF;

        if (family == 0xF) family += extFamily;
        if (family == 0x6 || family == 0xF) model += (extModel << 4);

        hw.cpuFamily = family;
        hw.cpuModel = model;
        hw.cpuStepping = stepping;

        if (edx & (1u << 26)) isa.push_back("SSE2");
        if (ecx & (1u << 19)) isa.push_back("SSE4.1");
        if (ecx & (1u << 20)) isa.push_back("SSE4.2");
        if (ecx & (1u << 25)) isa.push_back("AES-NI");
        if (ecx & (1u << 28)) isa.push_back("AVX");
        if (ecx & (1u << 12)) isa.push_back("FMA3");
    }

    if (maxBasicLeaf >= 7) {
        cpuidEx(regs, 7, 0);
        uint32_t ebx = static_cast<uint32_t>(regs[1]);
        if (ebx & (1u << 5))  isa.push_back("AVX2");
        if (ebx & (1u << 16)) isa.push_back("AVX-512F");
        if (ebx & (1u << 29)) isa.push_back("SHA");
    }

    // Intel Processor Frequency Information (leaf 0x16)
    if (maxBasicLeaf >= 0x16 && hw.cpuVendor == "GenuineIntel") {
        cpuidEx(regs, 0x16, 0);
        uint32_t baseMhz = static_cast<uint32_t>(regs[0]) & 0xFFFF;
        uint32_t maxMhz  = static_cast<uint32_t>(regs[1]) & 0xFFFF;
        if (baseMhz > 400 && baseMhz < 10000) hw.baseClockMhz = baseMhz;
        if (maxMhz  > 400 && maxMhz  < 10000) hw.maxClockMhz = maxMhz;
    }

    // Extended brand string
    cpuidEx(regs, static_cast<int>(0x80000000), 0);
    uint32_t maxExtLeaf = static_cast<uint32_t>(regs[0]);
    if (maxExtLeaf >= 0x80000004) {
        char brand[49] = {};
        for (int i = 0; i < 3; ++i) {
            cpuidEx(regs, static_cast<int>(0x80000002 + i), 0);
            std::memcpy(brand + i * 16, regs, 16);
        }
        hw.cpuBrand = collapseSpaces(brand);
    }
    if (hw.cpuBrand.empty()) {
        hw.cpuBrand = collapseSpaces(readRegistryCpuString(L"ProcessorNameString"));
    }

    std::ostringstream oss;
    for (size_t i = 0; i < isa.size(); ++i) {
        if (i) oss << " / ";
        oss << isa[i];
    }
    hw.isaFlags = oss.str();
#else
    // Native Windows on ARM64 (Snapdragon X / Surface ARM / Apple Silicon VM / Ampere)
    hw.cpuVendor = readRegistryCpuString(L"VendorIdentifier");
    if (hw.cpuVendor.empty()) hw.cpuVendor = "ARM64";

    hw.cpuBrand = collapseSpaces(readRegistryCpuString(L"ProcessorNameString"));
    if (hw.cpuBrand.empty()) hw.cpuBrand = "ARM64 Processor";

    std::vector<std::string> isa;
    isa.push_back("ARM64");
    if (IsProcessorFeaturePresent(29 /*PF_ARM_V8_INSTRUCTIONS_AVAILABLE*/))        isa.push_back("ARMv8");
    if (IsProcessorFeaturePresent(19 /*PF_ARM_NEON_INSTRUCTIONS_AVAILABLE*/))      isa.push_back("NEON");
    if (IsProcessorFeaturePresent(30 /*PF_ARM_V8_CRYPTO_INSTRUCTIONS_AVAILABLE*/)) isa.push_back("AES/SHA");
    if (IsProcessorFeaturePresent(31 /*PF_ARM_V8_CRC32_INSTRUCTIONS_AVAILABLE*/))  isa.push_back("CRC32");
    if (IsProcessorFeaturePresent(34 /*PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE*/))isa.push_back("LSE");
    if (IsProcessorFeaturePresent(43 /*PF_ARM_V82_DP_INSTRUCTIONS_AVAILABLE*/))    isa.push_back("DotProd");
    if (IsProcessorFeaturePresent(46 /*PF_ARM_SVE_INSTRUCTIONS_AVAILABLE*/))       isa.push_back("SVE");

    std::ostringstream oss;
    for (size_t i = 0; i < isa.size(); ++i) {
        if (i) oss << " / ";
        oss << isa[i];
    }
    hw.isaFlags = oss.str();
#endif
}

void probeTopology(HardwareIdentity& hw) {
    hw.processorGroups = GetActiveProcessorGroupCount();
    if (hw.processorGroups == 0) hw.processorGroups = 1;

    uint32_t totalLogical = 0;
    std::vector<uint32_t> groupBaseOffset(hw.processorGroups, 0);
    for (WORD g = 0; g < hw.processorGroups; ++g) {
        groupBaseOffset[g] = totalLogical;
        totalLogical += GetActiveProcessorCount(g);
    }
    if (totalLogical == 0) {
        SYSTEM_INFO si{};
        GetNativeSystemInfo(&si);
        totalLogical = si.dwNumberOfProcessors;
    }
    hw.logicalCores = totalLogical;
    hw.coreEfficiencyClass.assign(totalLogical, 0);
    hw.logicalToPhysicalCore.assign(totalLogical, 0);

    DWORD bufLen = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &bufLen);
    if (bufLen == 0) {
        hw.physicalCores = totalLogical;
        for (uint32_t i = 0; i < totalLogical; ++i) hw.logicalToPhysicalCore[i] = static_cast<uint16_t>(i);
        return;
    }

    std::vector<uint8_t> buf(bufLen);
    if (!GetLogicalProcessorInformationEx(
            RelationAll,
            reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buf.data()),
            &bufLen)) {
        hw.physicalCores = totalLogical;
        return;
    }

    uint32_t physCores = 0;
    uint32_t numaCount = 0;
    std::set<uint8_t> effClasses;
    uint32_t l1iTotal = 0, l1dTotal = 0, l2Total = 0, l3Total = 0;

    size_t offset = 0;
    while (offset < bufLen) {
        auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data() + offset);
        if (info->Size == 0) break;

        if (info->Relationship == RelationProcessorCore) {
            uint8_t effClass = info->Processor.EfficiencyClass;
            effClasses.insert(effClass);

            for (WORD gIdx = 0; gIdx < info->Processor.GroupCount; ++gIdx) {
                const GROUP_AFFINITY& ga = info->Processor.GroupMask[gIdx];
                if (ga.Group >= hw.processorGroups) continue;
                KAFFINITY mask = ga.Mask;
                for (uint32_t bit = 0; bit < 64; ++bit) {
                    if (mask & (static_cast<KAFFINITY>(1) << bit)) {
                        uint32_t logIdx = groupBaseOffset[ga.Group] + bit;
                        if (logIdx < totalLogical) {
                            hw.logicalToPhysicalCore[logIdx] = static_cast<uint16_t>(physCores);
                            hw.coreEfficiencyClass[logIdx] = effClass;
                        }
                    }
                }
            }
            ++physCores;
        } else if (info->Relationship == RelationNumaNode) {
            ++numaCount;
        } else if (info->Relationship == RelationCache) {
            const CACHE_RELATIONSHIP& c = info->Cache;
            uint32_t kb = static_cast<uint32_t>(c.CacheSize / 1024);
            if (c.Level == 1) {
                if (c.Type == CacheInstruction) l1iTotal += kb;
                else if (c.Type == CacheData || c.Type == CacheUnified) l1dTotal += kb;
            } else if (c.Level == 2) {
                l2Total += kb;
            } else if (c.Level == 3) {
                l3Total += kb;
            }
        }
        offset += info->Size;
    }

    hw.physicalCores = (physCores > 0) ? physCores : totalLogical;
    hw.numaNodes = (numaCount > 0) ? numaCount : 1;
    hw.l1iCacheKB = l1iTotal;
    hw.l1dCacheKB = l1dTotal;
    hw.l2CacheKB = l2Total;
    hw.l3CacheKB = l3Total;

    if (effClasses.size() > 1) {
        hw.isHybrid = true;
        uint8_t maxEff = *effClasses.rbegin();
        std::set<uint16_t> pCores, eCores;
        for (uint32_t i = 0; i < totalLogical; ++i) {
            if (hw.coreEfficiencyClass[i] == maxEff) {
                pCores.insert(hw.logicalToPhysicalCore[i]);
            } else {
                eCores.insert(hw.logicalToPhysicalCore[i]);
            }
        }
        hw.pCoreCount = static_cast<uint32_t>(pCores.size());
        hw.eCoreCount = static_cast<uint32_t>(eCores.size());
    }
}

void probeSmbios(HardwareIdentity& hw) {
    const DWORD sig = 0x52534D42; // 'RSMB'
    UINT sz = GetSystemFirmwareTable(sig, 0, nullptr, 0);
    if (sz < sizeof(RawSmbiosHeader)) return;

    std::vector<uint8_t> raw(sz);
    if (GetSystemFirmwareTable(sig, 0, raw.data(), sz) != sz) return;

    const auto* hdr = reinterpret_cast<const RawSmbiosHeader*>(raw.data());
    const uint8_t* ptr = raw.data() + sizeof(RawSmbiosHeader);
    const uint8_t* end = raw.data() + std::min<size_t>(sz, sizeof(RawSmbiosHeader) + hdr->length);

    while (ptr + 4 <= end) {
        uint8_t type = ptr[0];
        uint8_t len = ptr[1];
        if (len < 4 || ptr + len > end) break;

        const uint8_t* strStart = ptr + len;
        const uint8_t* next = strStart;
        while (next + 1 < end && !(next[0] == 0 && next[1] == 0)) {
            ++next;
        }
        const uint8_t* strEnd = (next + 1 < end) ? (next + 2) : end;

        if (type == 0 && len >= 0x12) {
            hw.biosVendor  = getSmbiosString(strStart, strEnd, ptr[4]);
            hw.biosVersion = getSmbiosString(strStart, strEnd, ptr[5]);
            hw.biosDate    = getSmbiosString(strStart, strEnd, ptr[8]);
        } else if (type == 2 && len >= 0x08) {
            hw.motherboardVendor = getSmbiosString(strStart, strEnd, ptr[4]);
            hw.motherboardModel  = getSmbiosString(strStart, strEnd, ptr[5]);
        } else if (type == 4 && len >= 0x18) {
            std::string sock = getSmbiosString(strStart, strEnd, ptr[4]);
            if (!sock.empty() && hw.cpuSocket.empty()) hw.cpuSocket = sock;
            std::string smbiosCpuVer = getSmbiosString(strStart, strEnd, ptr[0x10]);
            if (!smbiosCpuVer.empty() && (hw.cpuBrand.empty() || hw.cpuBrand == "ARM64 Processor")) {
                hw.cpuBrand = collapseSpaces(smbiosCpuVer);
            }
            std::string smbiosCpuMfg = getSmbiosString(strStart, strEnd, ptr[0x07]);
            if (!smbiosCpuMfg.empty() && (hw.cpuVendor.empty() || hw.cpuVendor == "ARM64")) {
                hw.cpuVendor = smbiosCpuMfg;
            }
            uint16_t maxSpd = readU16(ptr + 0x14);
            uint16_t curSpd = readU16(ptr + 0x16);
            if (hw.baseClockMhz == 0 && curSpd > 400 && curSpd < 10000) hw.baseClockMhz = curSpd;
            if (hw.maxClockMhz  == 0 && maxSpd > 400 && maxSpd < 10000) hw.maxClockMhz  = maxSpd;
        } else if (type == 17 && len >= 0x15) {
            uint16_t sizeField = readU16(ptr + 0x0C);
            if (sizeField != 0 && sizeField != 0xFFFF) {
                MemoryDimmInfo dimm;
                if (sizeField == 0x7FFF && len >= 0x20) {
                    uint32_t extMb = readU32(ptr + 0x1C) & 0x7FFFFFFF;
                    dimm.sizeBytes = static_cast<uint64_t>(extMb) * 1024ULL * 1024ULL;
                } else if (sizeField & 0x8000) {
                    dimm.sizeBytes = static_cast<uint64_t>(sizeField & 0x7FFF) * 1024ULL;
                } else {
                    dimm.sizeBytes = static_cast<uint64_t>(sizeField) * 1024ULL * 1024ULL;
                }
                dimm.deviceLocator = getSmbiosString(strStart, strEnd, ptr[0x10]);
                std::string bankLoc = (len >= 0x12) ? getSmbiosString(strStart, strEnd, ptr[0x11]) : "";
                if (!bankLoc.empty() && bankLoc != "Unknown" && bankLoc != "None" && bankLoc != dimm.deviceLocator) {
                    // Compact e.g. "P0 CHANNEL A" -> "CH-A / DIMM 1"
                    size_t chPos = bankLoc.find("CHANNEL");
                    if (chPos != std::string::npos && chPos + 8 < bankLoc.size()) {
                        dimm.deviceLocator = "CH-" + trimCopy(bankLoc.substr(chPos + 7)) + " " + dimm.deviceLocator;
                    } else if (bankLoc.size() <= 14) {
                        dimm.deviceLocator = bankLoc + " " + dimm.deviceLocator;
                    }
                }
                dimm.typeStr = smbiosMemTypeToStr(ptr[0x12]);
                if (len >= 0x17) dimm.maxSpeedMTs = readU16(ptr + 0x15);
                if (len >= 0x18) dimm.manufacturer = getSmbiosString(strStart, strEnd, ptr[0x17]);
                if (len >= 0x1B) dimm.partNumber = getSmbiosString(strStart, strEnd, ptr[0x1A]);
                if (len >= 0x22) {
                    uint16_t cfgSpd = readU16(ptr + 0x20);
                    if (cfgSpd > 0 && cfgSpd < 0xFFFF) {
                        dimm.speedMTs = cfgSpd;
                    } else if (cfgSpd == 0xFFFF && len >= 0x5C) {
                        dimm.speedMTs = readU32(ptr + 0x58);
                    }
                }
                if (dimm.speedMTs == 0) dimm.speedMTs = dimm.maxSpeedMTs;
                if (dimm.sizeBytes >= 64ULL * 1024ULL * 1024ULL) {
                    hw.dimms.push_back(std::move(dimm));
                }
            }
        } else if (type == 127) {
            break;
        }

        ptr = strEnd;
    }

    // Build clean RAM summary string
    if (!hw.dimms.empty()) {
        uint64_t totalBytes = 0;
        uint32_t speed = 0;
        std::string memType;
        for (const auto& d : hw.dimms) {
            totalBytes += d.sizeBytes;
            if (d.speedMTs > speed) speed = d.speedMTs;
            if (memType.empty() || memType == "DRAM") memType = d.typeStr;
        }
        double totalGB = static_cast<double>(totalBytes) / (1024.0 * 1024.0 * 1024.0);
        std::ostringstream oss;
        if (std::abs(totalGB - std::round(totalGB)) < 0.05) {
            oss << static_cast<uint64_t>(std::round(totalGB)) << " GB ";
        } else {
            oss << std::fixed << std::setprecision(1) << totalGB << " GB ";
        }
        oss << memType;
        if (speed > 0) oss << " @ " << speed << " MT/s";
        oss << " (" << hw.dimms.size() << "x DIMM)";
        hw.ramSummary = oss.str();
    }
}

void probeOsVersion(HardwareIdentity& hw) {
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    RTL_OSVERSIONINFOW osvi{};
    osvi.dwOSVersionInfoSize = sizeof(osvi);
    if (ntdll) {
        auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion"));
        if (fn && fn(&osvi) == 0) {
            bool isWin11 = (osvi.dwMajorVersion == 10 && osvi.dwBuildNumber >= 22000);
            hw.osName = isWin11 ? "Windows 11" : ("Windows " + std::to_string(osvi.dwMajorVersion));
            hw.osBuild = std::to_string(osvi.dwMajorVersion) + "." +
                         std::to_string(osvi.dwMinorVersion) + "." +
                         std::to_string(osvi.dwBuildNumber);
            return;
        }
    }
    hw.osName = "Windows";
    hw.osBuild = "10.0";
}

void probeDisplays(HardwareIdentity& hw) {
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &dd, 0); ++i) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsExW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm, 0)) {
            DisplayInfo di;
            di.name = wideToUtf8(dd.DeviceName);
            di.width = dm.dmPelsWidth;
            di.height = dm.dmPelsHeight;
            di.refreshHz = (dm.dmDisplayFrequency > 1) ? static_cast<double>(dm.dmDisplayFrequency) : 60.0;
            di.bitsPerPixel = dm.dmBitsPerPel;
            di.isPrimary = (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
            if (di.isPrimary) hw.primaryRefreshHz = di.refreshHz;
            hw.displays.push_back(std::move(di));
        }
    }
}

} // namespace

bool HardwareIdProbe::checkIsAdmin() {
    BOOL isMember = FALSE;
    SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
    PSID adminGroup = nullptr;
    if (AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminGroup)) {
        CheckTokenMembership(nullptr, adminGroup, &isMember);
        FreeSid(adminGroup);
    }
    return isMember != FALSE;
}

HardwareIdentity HardwareIdProbe::probe() {
    HardwareIdentity hw;
    hw.isAdmin = checkIsAdmin();
    probeCpuid(hw);
    probeTopology(hw);
    probeSmbios(hw);
    probeOsVersion(hw);
    probeDisplays(hw);

    // Fallback base clock from registry if CPUID 0x16 & SMBIOS didn't populate
    if (hw.baseClockMhz == 0) {
        HKEY hKey = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                          L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                          0, KEY_READ, &hKey) == ERROR_SUCCESS) {
            DWORD mhz = 0;
            DWORD cb = sizeof(mhz);
            if (RegQueryValueExW(hKey, L"~MHz", nullptr, nullptr, reinterpret_cast<LPBYTE>(&mhz), &cb) == ERROR_SUCCESS) {
                hw.baseClockMhz = mhz;
            }
            RegCloseKey(hKey);
        }
    }
    return hw;
}

} // namespace pm
