#include "telemetry/cpu_monitor.h"

#include <winternl.h>
#include <powrprof.h>
#include <psapi.h>
#include <pdhmsg.h>
#include <cstring>
#include <cmath>
#include <cwchar>

namespace pm {

namespace {

// Exact NT kernel structures matching Windows x64 ABI
struct PM_SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION {
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG InterruptCount;
    ULONG Reserved;
};

struct PM_SYSTEM_PERFORMANCE_INFORMATION {
    LARGE_INTEGER IdleProcessTime;
    LARGE_INTEGER IoReadTransferCount;
    LARGE_INTEGER IoWriteTransferCount;
    LARGE_INTEGER IoOtherTransferCount;
    ULONG IoReadOperationCount;
    ULONG IoWriteOperationCount;
    ULONG IoOtherOperationCount;
    ULONG AvailablePages;
    ULONG CommittedPages;
    ULONG CommitLimit;
    ULONG PeakCommitment;
    ULONG PageFaultCount;
    ULONG CopyOnWriteCount;
    ULONG TransitionCount;
    ULONG CacheTransitionCount;
    ULONG DemandZeroCount;
    ULONG PageReadCount;
    ULONG PageReadIoCount;
    ULONG CacheReadCount;
    ULONG CacheIoCount;
    ULONG DirtyPagesWriteCount;
    ULONG DirtyWriteIoCount;
    ULONG MappedPagesWriteCount;
    ULONG MappedWriteIoCount;
    ULONG PagedPoolPages;
    ULONG NonPagedPoolPages;
    ULONG PagedPoolAllocs;
    ULONG PagedPoolFrees;
    ULONG NonPagedPoolAllocs;
    ULONG NonPagedPoolFrees;
    ULONG FreeSystemPtes;
    ULONG ResidentSystemCodePage;
    ULONG TotalSystemDriverPages;
    ULONG TotalSystemCodePages;
    ULONG NonPagedPoolLookasideHits;
    ULONG PagedPoolLookasideHits;
    ULONG AvailablePagedPoolPages;
    ULONG ResidentSystemCachePage;
    ULONG ResidentPagedPoolPage;
    ULONG ResidentSystemDriverPage;
    ULONG CcFastReadNoWait;
    ULONG CcFastReadWait;
    ULONG CcFastReadResourceMiss;
    ULONG CcFastReadNotPossible;
    ULONG CcFastMdlReadNoWait;
    ULONG CcFastMdlReadWait;
    ULONG CcFastMdlReadResourceMiss;
    ULONG CcFastMdlReadNotPossible;
    ULONG CcMapDataNoWait;
    ULONG CcMapDataWait;
    ULONG CcMapDataNoWaitMiss;
    ULONG CcMapDataWaitMiss;
    ULONG CcPinMappedDataCount;
    ULONG CcPinReadNoWait;
    ULONG CcPinReadWait;
    ULONG CcPinReadNoWaitMiss;
    ULONG CcPinReadWaitMiss;
    ULONG CcCopyReadNoWait;
    ULONG CcCopyReadWait;
    ULONG CcCopyReadNoWaitMiss;
    ULONG CcCopyReadWaitMiss;
    ULONG CcMdlReadNoWait;
    ULONG CcMdlReadWait;
    ULONG CcMdlReadNoWaitMiss;
    ULONG CcMdlReadWaitMiss;
    ULONG CcReadAheadIos;
    ULONG CcLazyWriteIos;
    ULONG CcLazyWritePages;
    ULONG CcDataFlushes;
    ULONG CcDataPages;
    ULONG ContextSwitches;
    ULONG FirstLevelTbFills;
    ULONG SecondLevelTbFills;
    ULONG SystemCalls;
    ULONGLONG CcTotalDirtyPages;
    ULONGLONG CcDirtyPageThreshold;
    LONGLONG ResidentAvailablePages;
    ULONGLONG SharedCommittedPages;
};

struct PM_PROCESSOR_POWER_INFORMATION {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
};

using NtQuerySystemInformationFn = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
using NtQuerySystemInformationExFn = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PVOID, ULONG, PULONG);

NtQuerySystemInformationFn getNtQsi() {
    static auto fn = reinterpret_cast<NtQuerySystemInformationFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    return fn;
}

NtQuerySystemInformationExFn getNtQsiEx() {
    static auto fn = reinterpret_cast<NtQuerySystemInformationExFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformationEx"));
    return fn;
}

bool parseGroupCoreInstance(const wchar_t* name, uint32_t& group, uint32_t& core) {
    if (!name || !name[0]) return false;
    if (name[0] == L'_') return false; // "_Total"
    const wchar_t* comma = std::wcschr(name, L',');
    if (!comma) return false;
    if (comma[1] == L'_') return false; // "0,_Total"
    wchar_t* end1 = nullptr;
    wchar_t* end2 = nullptr;
    unsigned long g = std::wcstoul(name, &end1, 10);
    unsigned long c = std::wcstoul(comma + 1, &end2, 10);
    if (end1 != comma || end2 == comma + 1) return false;
    group = static_cast<uint32_t>(g);
    core = static_cast<uint32_t>(c);
    return true;
}

} // namespace

CpuMonitor::CpuMonitor() {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpcFreq_ = (freq.QuadPart > 0) ? freq.QuadPart : 10000000LL;
}

CpuMonitor::~CpuMonitor() {
    if (pdhQuery_) {
        PdhCloseQuery(pdhQuery_);
        pdhQuery_ = nullptr;
    }
}

void CpuMonitor::init(const HardwareIdentity& hw) {
    hw_ = hw;
    logicalCores_ = (hw.logicalCores > 0) ? hw.logicalCores : 1;

    uint32_t groups = (hw.processorGroups > 0) ? hw.processorGroups : 1;
    groupOffsets_.assign(groups, 0);
    uint32_t acc = 0;
    for (WORD g = 0; g < groups; ++g) {
        groupOffsets_[g] = acc;
        acc += GetActiveProcessorCount(g);
    }

    // Seed initial NTAPI snapshot
    if (queryNtPerCoreTimes(prevCoreTimes_)) {
        hasPrevCoreTimes_ = true;
    }

    initPdhCounters();
}

void CpuMonitor::initPdhCounters() {
    if (PdhOpenQueryW(nullptr, 0, &pdhQuery_) != ERROR_SUCCESS) {
        pdhQuery_ = nullptr;
        return;
    }

    // Use English non-localized counters so PulseMon works on EVERY Windows OS language worldwide
    bool ok1 = (PdhAddEnglishCounterW(pdhQuery_, L"\\Processor Information(*)\\Processor Frequency", 0, &cFreq_) == ERROR_SUCCESS);
    bool ok2 = (PdhAddEnglishCounterW(pdhQuery_, L"\\Processor Information(*)\\% Processor Performance", 0, &cPerfPct_) == ERROR_SUCCESS);
    PdhAddEnglishCounterW(pdhQuery_, L"\\Processor Information(*)\\% Processor Utility", 0, &cUtilPct_);
    PdhAddEnglishCounterW(pdhQuery_, L"\\Processor Information(*)\\% Performance Limit", 0, &cPerfLimit_);

    if (ok1 && ok2) {
        PdhCollectQueryData(pdhQuery_);
        pdhReady_ = true;
        pdhFirstCollect_ = false; // Initial baseline already collected above!
    } else {
        PdhCloseQuery(pdhQuery_);
        pdhQuery_ = nullptr;
    }
}

bool CpuMonitor::queryNtPerCoreTimes(std::vector<RawCoreTimes>& out) {
    auto fnEx = getNtQsiEx();
    auto fn = getNtQsi();
    if (!fn) return false;

    out.clear();
    out.reserve(logicalCores_);

    uint32_t groups = static_cast<uint32_t>(groupOffsets_.size());
    if (groups > 1 && fnEx) {
        for (USHORT g = 0; g < groups; ++g) {
            DWORD count = GetActiveProcessorCount(g);
            if (count == 0) continue;
            std::vector<PM_SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION> buf(count);
            ULONG retLen = 0;
            NTSTATUS st = fnEx(8 /*SystemProcessorPerformanceInformation*/,
                               &g, sizeof(g),
                               buf.data(), static_cast<ULONG>(buf.size() * sizeof(buf[0])),
                               &retLen);
            if (st != 0) return false;
            size_t got = retLen / sizeof(buf[0]);
            for (size_t i = 0; i < got; ++i) {
                RawCoreTimes t;
                t.idle = buf[i].IdleTime.QuadPart;
                t.kernel = buf[i].KernelTime.QuadPart;
                t.user = buf[i].UserTime.QuadPart;
                t.dpc = buf[i].DpcTime.QuadPart;
                t.interrupt = buf[i].InterruptTime.QuadPart;
                t.interruptCount = buf[i].InterruptCount;
                out.push_back(t);
            }
        }
        return !out.empty();
    }

    std::vector<PM_SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION> buf(logicalCores_);
    ULONG retLen = 0;
    NTSTATUS st = fn(8 /*SystemProcessorPerformanceInformation*/,
                     buf.data(), static_cast<ULONG>(buf.size() * sizeof(buf[0])),
                     &retLen);
    if (st != 0) return false;

    size_t got = retLen / sizeof(buf[0]);
    for (size_t i = 0; i < got; ++i) {
        RawCoreTimes t;
        t.idle = buf[i].IdleTime.QuadPart;
        t.kernel = buf[i].KernelTime.QuadPart;
        t.user = buf[i].UserTime.QuadPart;
        t.dpc = buf[i].DpcTime.QuadPart;
        t.interrupt = buf[i].InterruptTime.QuadPart;
        t.interruptCount = buf[i].InterruptCount;
        out.push_back(t);
    }
    return !out.empty();
}

void CpuMonitor::samplePowerProfClocks(CpuTelemetry& out) {
    std::vector<PM_PROCESSOR_POWER_INFORMATION> ppi(out.cores.size());
    if (CallNtPowerInformation(ProcessorInformation, nullptr, 0,
                               ppi.data(), static_cast<ULONG>(ppi.size() * sizeof(ppi[0]))) == 0) {
        double sum = 0.0, maxC = 0.0, minC = 1e9;
        for (size_t i = 0; i < out.cores.size(); ++i) {
            double mhz = static_cast<double>(ppi[i].CurrentMhz);
            if (mhz <= 0.0) mhz = static_cast<double>(ppi[i].MaxMhz);
            out.cores[i].clockMhz = mhz;
            out.cores[i].baseMhz = static_cast<double>(ppi[i].MaxMhz);
            sum += mhz;
            if (mhz > maxC) maxC = mhz;
            if (mhz < minC) minC = mhz;
        }
        if (!out.cores.empty()) {
            out.avgClockMhz = sum / static_cast<double>(out.cores.size());
            out.maxClockMhz = maxC;
            out.minClockMhz = (minC < 1e8) ? minC : maxC;
            out.baseClockMhz = out.cores[0].baseMhz;
            out.clockSource = "PowerProf";
        }
    }
}

void CpuMonitor::samplePdhClocksAndUtility(CpuTelemetry& out, BareMetalStatus& status) {
    if (!pdhReady_ || !pdhQuery_) {
        samplePowerProfClocks(out);
        return;
    }

    if (PdhCollectQueryData(pdhQuery_) != ERROR_SUCCESS) {
        samplePowerProfClocks(out);
        return;
    }

    if (pdhFirstCollect_) {
        pdhFirstCollect_ = false;
        samplePowerProfClocks(out);
        return;
    }

    auto readArray = [](PDH_HCOUNTER counter, std::vector<uint8_t>& buf, DWORD& itemCount) -> PDH_FMT_COUNTERVALUE_ITEM_W* {
        if (!counter) return nullptr;
        DWORD bufSize = 0;
        itemCount = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bufSize, &itemCount, nullptr);
        if (st != static_cast<PDH_STATUS>(PDH_MORE_DATA) || bufSize == 0) return nullptr;
        buf.resize(bufSize);
        st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &bufSize, &itemCount,
                                          reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data()));
        if (st != ERROR_SUCCESS) return nullptr;
        return reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
    };

    std::vector<uint8_t> freqBuf, perfBuf, utilBuf, limitBuf;
    DWORD freqCount = 0, perfCount = 0, utilCount = 0, limitCount = 0;

    auto* freqItems  = readArray(cFreq_, freqBuf, freqCount);
    auto* perfItems  = readArray(cPerfPct_, perfBuf, perfCount);
    auto* utilItems  = readArray(cUtilPct_, utilBuf, utilCount);
    auto* limitItems = readArray(cPerfLimit_, limitBuf, limitCount);

    std::vector<double> baseMhz(out.cores.size(), static_cast<double>(hw_.baseClockMhz));
    std::vector<double> perfPct(out.cores.size(), 0.0);
    std::vector<bool> hasPerf(out.cores.size(), false);
    double totalBase = static_cast<double>(hw_.baseClockMhz);

    if (freqItems) {
        for (DWORD i = 0; i < freqCount; ++i) {
            if (freqItems[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                freqItems[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            double v = freqItems[i].FmtValue.doubleValue;
            if (v <= 0.0) continue;
            if (std::wcscmp(freqItems[i].szName, L"_Total") == 0) {
                totalBase = v;
                continue;
            }
            uint32_t g = 0, c = 0;
            if (parseGroupCoreInstance(freqItems[i].szName, g, c) && g < groupOffsets_.size()) {
                uint32_t idx = groupOffsets_[g] + c;
                if (idx < baseMhz.size()) baseMhz[idx] = v;
            }
        }
    }

    if (perfItems) {
        for (DWORD i = 0; i < perfCount; ++i) {
            if (perfItems[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                perfItems[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            double v = perfItems[i].FmtValue.doubleValue;
            if (v <= 0.0 || v > 500.0) continue;
            uint32_t g = 0, c = 0;
            if (parseGroupCoreInstance(perfItems[i].szName, g, c) && g < groupOffsets_.size()) {
                uint32_t idx = groupOffsets_[g] + c;
                if (idx < perfPct.size()) {
                    perfPct[idx] = v;
                    hasPerf[idx] = true;
                }
            }
        }
    }

    if (utilItems) {
        for (DWORD i = 0; i < utilCount; ++i) {
            if (utilItems[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                utilItems[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            double v = std::clamp(utilItems[i].FmtValue.doubleValue, 0.0, 100.0);
            if (std::wcscmp(utilItems[i].szName, L"_Total") == 0) {
                out.utilityPct = v;
                continue;
            }
            uint32_t g = 0, c = 0;
            if (parseGroupCoreInstance(utilItems[i].szName, g, c) && g < groupOffsets_.size()) {
                uint32_t idx = groupOffsets_[g] + c;
                if (idx < out.cores.size()) out.cores[idx].utilityPct = v;
            }
        }
    }

    if (limitItems) {
        for (DWORD i = 0; i < limitCount; ++i) {
            if (limitItems[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                limitItems[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            if (std::wcscmp(limitItems[i].szName, L"_Total") == 0) {
                out.perfLimitPct = limitItems[i].FmtValue.doubleValue;
                out.isThrottling = (out.perfLimitPct > 0.0 && out.perfLimitPct < 95.0);
            }
        }
    }

    double sumClk = 0.0, maxClk = 0.0, minClk = 1e9;
    size_t validCount = 0;
    for (size_t i = 0; i < out.cores.size(); ++i) {
        double b = (baseMhz[i] > 100.0) ? baseMhz[i] : totalBase;
        out.cores[i].baseMhz = b;
        if (hasPerf[i] && b > 100.0) {
            double actual = b * (perfPct[i] / 100.0);
            out.cores[i].clockMhz = actual;
            sumClk += actual;
            if (actual > maxClk) maxClk = actual;
            if (actual < minClk) minClk = actual;
            ++validCount;
        }
    }

    if (validCount > 0) {
        out.avgClockMhz = sumClk / static_cast<double>(validCount);
        out.maxClockMhz = maxClk;
        out.minClockMhz = (minClk < 1e8) ? minClk : maxClk;
        out.baseClockMhz = totalBase;
        out.clockSource = "APERF/MPERF Kernel";
        status.aperfMperfOk = true;
    } else {
        samplePowerProfClocks(out);
    }
}

void CpuMonitor::sample(CpuTelemetry& out, BareMetalStatus& status) {
    LARGE_INTEGER nowQpc{};
    QueryPerformanceCounter(&nowQpc);
    double dtSec = hasPrevSysPerf_
        ? static_cast<double>(nowQpc.QuadPart - prevSampleQpc_) / static_cast<double>(qpcFreq_)
        : 0.5;
    if (dtSec < 0.01) dtSec = 0.01;

    std::vector<RawCoreTimes> cur;
    bool ntOk = queryNtPerCoreTimes(cur);
    status.ntapiOk = ntOk;

    out.cores.resize(logicalCores_);
    for (uint32_t i = 0; i < logicalCores_; ++i) {
        out.cores[i].logicalIndex = i;
        out.cores[i].physicalCore = (i < hw_.logicalToPhysicalCore.size()) ? hw_.logicalToPhysicalCore[i] : i;
        out.cores[i].efficiencyClass = (i < hw_.coreEfficiencyClass.size()) ? hw_.coreEfficiencyClass[i] : 0;
    }

    if (ntOk && hasPrevCoreTimes_ && cur.size() == prevCoreTimes_.size()) {
        double sumUsage = 0.0, sumUser = 0.0, sumKernel = 0.0, sumDpc = 0.0, sumIrq = 0.0;
        uint64_t sumIrqCount = 0;

        size_t n = std::min(cur.size(), out.cores.size());
        for (size_t i = 0; i < n; ++i) {
            int64_t dIdle   = cur[i].idle - prevCoreTimes_[i].idle;
            int64_t dKernel = cur[i].kernel - prevCoreTimes_[i].kernel; // includes idle!
            int64_t dUser   = cur[i].user - prevCoreTimes_[i].user;
            int64_t dDpc    = cur[i].dpc - prevCoreTimes_[i].dpc;
            int64_t dIrq    = cur[i].interrupt - prevCoreTimes_[i].interrupt;

            int64_t total = dKernel + dUser;
            if (total > 0) {
                int64_t kernelActive = std::max<int64_t>(0, dKernel - dIdle);
                int64_t busy = kernelActive + dUser;
                double inv = 100.0 / static_cast<double>(total);

                out.cores[i].usagePct  = std::clamp(static_cast<double>(busy) * inv, 0.0, 100.0);
                out.cores[i].userPct   = std::clamp(static_cast<double>(dUser) * inv, 0.0, 100.0);
                out.cores[i].kernelPct = std::clamp(static_cast<double>(kernelActive) * inv, 0.0, 100.0);
                out.cores[i].dpcPct    = std::clamp(static_cast<double>(dDpc) * inv, 0.0, 100.0);

                sumUsage  += out.cores[i].usagePct;
                sumUser   += out.cores[i].userPct;
                sumKernel += out.cores[i].kernelPct;
                sumDpc    += out.cores[i].dpcPct;
                sumIrq    += std::clamp(static_cast<double>(dIrq) * inv, 0.0, 100.0);
            }
            sumIrqCount += static_cast<uint32_t>(cur[i].interruptCount - prevCoreTimes_[i].interruptCount);
        }
        if (n > 0) {
            double invN = 1.0 / static_cast<double>(n);
            out.totalUsagePct = sumUsage * invN;
            out.userPct       = sumUser * invN;
            out.kernelPct     = sumKernel * invN;
            out.dpcPct        = sumDpc * invN;
            out.interruptPct  = sumIrq * invN;
            out.interruptsPerSec = static_cast<double>(sumIrqCount) / dtSec;
        }
    }
    if (ntOk) {
        prevCoreTimes_ = std::move(cur);
        hasPrevCoreTimes_ = true;
    }

    // System-wide kernel performance counters (Context switches, Syscalls)
    if (auto fn = getNtQsi()) {
        PM_SYSTEM_PERFORMANCE_INFORMATION spi{};
        ULONG retLen = 0;
        if (fn(2 /*SystemPerformanceInformation*/, &spi, sizeof(spi), &retLen) == 0) {
            if (hasPrevSysPerf_) {
                uint32_t dCtx = static_cast<uint32_t>(spi.ContextSwitches - static_cast<uint32_t>(prevContextSwitches_));
                uint32_t dSys = static_cast<uint32_t>(spi.SystemCalls - static_cast<uint32_t>(prevSysCalls_));
                out.contextSwitchesPerSec = static_cast<double>(dCtx) / dtSec;
                out.sysCallsPerSec        = static_cast<double>(dSys) / dtSec;
            }
            prevContextSwitches_ = spi.ContextSwitches;
            prevSysCalls_        = spi.SystemCalls;
        }
    }

    // Process / Thread / Handle counts
    PERFORMANCE_INFORMATION pi{};
    pi.cb = sizeof(pi);
    if (GetPerformanceInfo(&pi, sizeof(pi))) {
        out.processCount = pi.ProcessCount;
        out.threadCount  = pi.ThreadCount;
        out.handleCount  = pi.HandleCount;
    }

    // Live per-core APERF/MPERF clocks + % Processor Utility
    samplePdhClocksAndUtility(out, status);

    prevSampleQpc_ = nowQpc.QuadPart;
    hasPrevSysPerf_ = true;
}

} // namespace pm
