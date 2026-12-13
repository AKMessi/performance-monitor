#include "telemetry/memory_monitor.h"

#include <psapi.h>
#include <winternl.h>
#include <algorithm>

namespace pm {

namespace {

struct PM_MEM_SYS_PERF_INFO {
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
    ULONG Padding[64];
};

using NtQsiFn = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PULONG);

} // namespace

MemoryMonitor::MemoryMonitor() {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    qpcFreq_ = (f.QuadPart > 0) ? f.QuadPart : 10000000LL;
}

void MemoryMonitor::sample(MemoryTelemetry& out) {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        out.totalPhysical     = ms.ullTotalPhys;
        out.availablePhysical = ms.ullAvailPhys;
        out.usedPhysical      = (ms.ullTotalPhys > ms.ullAvailPhys) ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;
        out.usedPct           = (ms.ullTotalPhys > 0)
            ? (100.0 * static_cast<double>(out.usedPhysical) / static_cast<double>(ms.ullTotalPhys))
            : 0.0;
    }

    PERFORMANCE_INFORMATION pi{};
    pi.cb = sizeof(pi);
    if (GetPerformanceInfo(&pi, sizeof(pi))) {
        const uint64_t ps = static_cast<uint64_t>(pi.PageSize);
        out.commitTotal        = static_cast<uint64_t>(pi.CommitTotal) * ps;
        out.commitLimit        = static_cast<uint64_t>(pi.CommitLimit) * ps;
        out.commitPct          = (out.commitLimit > 0)
            ? (100.0 * static_cast<double>(out.commitTotal) / static_cast<double>(out.commitLimit))
            : 0.0;
        out.standbyCached      = static_cast<uint64_t>(pi.SystemCache) * ps;
        out.kernelPagedPool    = static_cast<uint64_t>(pi.KernelPaged) * ps;
        out.kernelNonPagedPool = static_cast<uint64_t>(pi.KernelNonpaged) * ps;
    }

    static auto ntQsi = reinterpret_cast<NtQsiFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (ntQsi) {
        PM_MEM_SYS_PERF_INFO spi{};
        ULONG retLen = 0;
        if (ntQsi(2 /*SystemPerformanceInformation*/, &spi, sizeof(spi), &retLen) == 0) {
            if (hasPrev_) {
                double dt = static_cast<double>(now.QuadPart - prevQpc_) / static_cast<double>(qpcFreq_);
                if (dt > 0.01) {
                    uint32_t dFaults = static_cast<uint32_t>(spi.PageFaultCount - static_cast<uint32_t>(prevPageFaults_));
                    uint32_t dHard   = static_cast<uint32_t>(spi.PageReadIoCount - static_cast<uint32_t>(prevHardFaults_));
                    out.pageFaultsPerSec = static_cast<double>(dFaults) / dt;
                    out.hardFaultsPerSec = static_cast<double>(dHard) / dt;
                }
            }
            prevPageFaults_ = spi.PageFaultCount;
            prevHardFaults_ = spi.PageReadIoCount;
            prevQpc_ = now.QuadPart;
            hasPrev_ = true;
        }
    }
}

} // namespace pm
