#include "telemetry/process_monitor.h"

#include <winternl.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace pm {

namespace {

// Exact x64 Windows SYSTEM_PROCESS_INFORMATION header up through IO transfer counts
struct PM_SYSTEM_PROCESS_INFORMATION {
    ULONG NextEntryOffset;
    ULONG NumberOfThreads;
    LARGE_INTEGER WorkingSetPrivateSize;
    ULONG HardFaultCount;
    ULONG NumberOfThreadsHighWatermark;
    ULONGLONG CycleTime;
    LARGE_INTEGER CreateTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
    UNICODE_STRING ImageName;
    LONG BasePriority;
    HANDLE UniqueProcessId;
    HANDLE InheritedFromUniqueProcessId;
    ULONG HandleCount;
    ULONG SessionId;
    ULONG_PTR UniqueProcessKey;
    SIZE_T PeakVirtualSize;
    SIZE_T VirtualSize;
    ULONG PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
    SIZE_T PrivatePageCount;
    LARGE_INTEGER ReadOperationCount;
    LARGE_INTEGER WriteOperationCount;
    LARGE_INTEGER OtherOperationCount;
    LARGE_INTEGER ReadTransferCount;
    LARGE_INTEGER WriteTransferCount;
    LARGE_INTEGER OtherTransferCount;
};

using NtQsiFn = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PULONG);

} // namespace

ProcessMonitor::ProcessMonitor() {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    qpcFreq_ = (f.QuadPart > 0) ? f.QuadPart : 10000000LL;
    buffer_.resize(512 * 1024);
}

void ProcessMonitor::init(uint32_t logicalCores) {
    logicalCores_ = std::max<uint32_t>(1, logicalCores);
}

void ProcessMonitor::sample(std::vector<ProcessEntry>& outTop, uint32_t maxCount) {
    static auto ntQsi = reinterpret_cast<NtQsiFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
    if (!ntQsi) return;

    ULONG retLen = 0;
    NTSTATUS st = 0;
    for (int attempt = 0; attempt < 5; ++attempt) {
        st = ntQsi(5 /*SystemProcessInformation*/, buffer_.data(),
                   static_cast<ULONG>(buffer_.size()), &retLen);
        if (st == static_cast<NTSTATUS>(0xC0000004L) /*STATUS_INFO_LENGTH_MISMATCH*/) {
            buffer_.resize(std::max<size_t>(buffer_.size() * 2, static_cast<size_t>(retLen) + 65536));
        } else {
            break;
        }
    }
    if (st != 0) return;

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    double dtSec = hasPrev_ ? static_cast<double>(now.QuadPart - prevQpc_) / static_cast<double>(qpcFreq_) : 0.5;
    if (dtSec < 0.05) dtSec = 0.05;
    const double dt100ns = dtSec * 1e7 * static_cast<double>(logicalCores_);

    std::unordered_map<uint32_t, PrevProc> nextMap;
    nextMap.reserve(prevProcs_.size() + 64);

    std::vector<ProcessEntry> entries;
    entries.reserve(256);

    size_t offset = 0;
    while (offset + sizeof(PM_SYSTEM_PROCESS_INFORMATION) <= buffer_.size()) {
        const auto* pi = reinterpret_cast<const PM_SYSTEM_PROCESS_INFORMATION*>(buffer_.data() + offset);
        uint32_t pid = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pi->UniqueProcessId));

        if (pid != 0) { // Skip System Idle Process (PID 0)
            int64_t totalCpu = pi->KernelTime.QuadPart + pi->UserTime.QuadPart;
            uint64_t ioBytes = static_cast<uint64_t>(std::max<int64_t>(0, pi->ReadTransferCount.QuadPart)) +
                               static_cast<uint64_t>(std::max<int64_t>(0, pi->WriteTransferCount.QuadPart));
            uint64_t ctime = static_cast<uint64_t>(pi->CreateTime.QuadPart);

            double cpuPct = 0.0;
            double ioMBs = 0.0;
            auto it = prevProcs_.find(pid);
            if (it != prevProcs_.end() && it->second.createTime == ctime && hasPrev_) {
                int64_t dCpu = totalCpu - it->second.cpuTime100ns;
                if (dCpu > 0 && dt100ns > 0.0) {
                    cpuPct = std::clamp(100.0 * static_cast<double>(dCpu) / dt100ns, 0.0, 100.0);
                }
                if (ioBytes >= it->second.ioBytes) {
                    ioMBs = static_cast<double>(ioBytes - it->second.ioBytes) / (dtSec * 1024.0 * 1024.0);
                }
            }

            nextMap[pid] = { totalCpu, ioBytes, ctime };

            ProcessEntry e;
            e.pid = pid;
            if (pi->ImageName.Buffer && pi->ImageName.Length > 0) {
                std::wstring wname(pi->ImageName.Buffer, pi->ImageName.Length / sizeof(wchar_t));
                e.name = wideToUtf8(wname);
            } else {
                e.name = (pid == 4) ? "System" : ("PID " + std::to_string(pid));
            }
            e.cpuPct = cpuPct;
            e.workingSetBytes = static_cast<uint64_t>(pi->WorkingSetSize);
            e.privateBytes = static_cast<uint64_t>(pi->PrivatePageCount);
            e.threadCount = pi->NumberOfThreads;
            e.ioMBs = ioMBs;
            entries.push_back(std::move(e));
        }

        if (pi->NextEntryOffset == 0) break;
        offset += pi->NextEntryOffset;
    }

    prevProcs_ = std::move(nextMap);
    prevQpc_ = now.QuadPart;
    hasPrev_ = true;

    // Sort by CPU descending, then Working Set descending
    std::sort(entries.begin(), entries.end(), [](const ProcessEntry& a, const ProcessEntry& b) {
        if (std::abs(a.cpuPct - b.cpuPct) > 0.05) return a.cpuPct > b.cpuPct;
        return a.workingSetBytes > b.workingSetBytes;
    });

    if (entries.size() > maxCount) entries.resize(maxCount);
    outTop = std::move(entries);
}

} // namespace pm
