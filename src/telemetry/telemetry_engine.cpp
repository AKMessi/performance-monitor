#include "telemetry/telemetry_engine.h"

#include <psapi.h>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <algorithm>
#include <cctype>

namespace pm {

namespace {

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) >= 0x20) out.push_back(c);
                break;
        }
    }
    return out;
}

bool isAmdApuBrand(const std::string& brand) {
    std::string l = brand;
    for (char& c : l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return (l.find("radeon") != std::string::npos || l.find("apu") != std::string::npos);
}

} // namespace

TelemetryEngine::TelemetryEngine() {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    qpcFreq_ = (f.QuadPart > 0) ? f.QuadPart : 10000000LL;
}

TelemetryEngine::~TelemetryEngine() {
    stop();
}

void TelemetryEngine::start(uint32_t pollIntervalMs) {
    pollIntervalMs_.store(std::clamp(pollIntervalMs, 200u, 5000u));
    if (running_.exchange(true)) return;

    // One-time hardware identity probe (fast, <25ms)
    HardwareIdentity hw = HardwareIdProbe::probe();
    {
        std::lock_guard<std::mutex> lock(snapMutex_);
        snapshot_.hw = hw;
        snapshot_.status.isAdmin = hw.isAdmin;
        snapshot_.status.cpuidOk = !hw.cpuBrand.empty();
        snapshot_.status.smbiosOk = (!hw.motherboardModel.empty() || !hw.dimms.empty() || !hw.biosVersion.empty());
    }

    worker_ = std::thread(&TelemetryEngine::workerMain, this);
}

void TelemetryEngine::stop() {
    if (!running_.exchange(false)) return;
    if (worker_.joinable()) {
        worker_.join();
    }
}

void TelemetryEngine::setPollIntervalMs(uint32_t ms) {
    pollIntervalMs_.store(std::clamp(ms, 200u, 5000u));
}

void TelemetryEngine::setSelectedGpu(int gpuIdx) {
    selectedGpu_.store(gpuIdx);
}

bool TelemetryEngine::toggleBenchmarkRecording() {
    return fpsMon_.toggleBenchmarkRecording();
}

TelemetrySnapshot TelemetryEngine::getSnapshot() const {
    std::lock_guard<std::mutex> lock(snapMutex_);
    return snapshot_;
}

void TelemetryEngine::updateSelfOverhead(TelemetrySnapshot& snap) {
    FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    if (GetProcessTimes(GetCurrentProcess(), &ftCreate, &ftExit, &ftKernel, &ftUser)) {
        ULARGE_INTEGER k{}, u{};
        k.LowPart = ftKernel.dwLowDateTime; k.HighPart = ftKernel.dwHighDateTime;
        u.LowPart = ftUser.dwLowDateTime;   u.HighPart = ftUser.dwHighDateTime;
        uint64_t total = k.QuadPart + u.QuadPart;
        if (hasPrevSelf_) {
            double dtSec = static_cast<double>(now.QuadPart - prevSelfQpc_) / static_cast<double>(qpcFreq_);
            uint32_t cores = std::max<uint32_t>(1, snap.hw.logicalCores);
            if (dtSec > 0.05 && total >= prevSelfCpu100ns_) {
                double pct = 100.0 * static_cast<double>(total - prevSelfCpu100ns_) / (dtSec * 1e7 * cores);
                snap.selfCpuPct = std::clamp(pct, 0.0, 100.0);
            }
        }
        prevSelfCpu100ns_ = total;
        prevSelfQpc_ = now.QuadPart;
        hasPrevSelf_ = true;
    }

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        snap.selfWorkingSetBytes = static_cast<uint64_t>(pmc.WorkingSetSize);
    }
}

void TelemetryEngine::workerMain() {
    HardwareIdentity hw;
    {
        std::lock_guard<std::mutex> lock(snapMutex_);
        hw = snapshot_.hw;
    }

    // Initialize all bare-metal subsystems on the worker thread (keeps COM MTA apartment clean)
    cpuMon_.init(hw);
    sensors_.init(hw);
    gpuMon_.init();
    npuMon_.init();
    storageMon_.init();
    netMon_.init();
    procMon_.init(hw.logicalCores);
    fpsMon_.start(hw.primaryRefreshHz);

    // Warm-up tick so rate/delta counters are immediately accurate
    Sleep(200);

    bool isAmdApu = isAmdApuBrand(hw.cpuBrand);

    // Local persistent histories
    RingBuffer<float, kHistoryLength> cpuUsageHist;
    RingBuffer<float, kHistoryLength> cpuClockHist;
    RingBuffer<float, kHistoryLength> cpuTempHist;
    RingBuffer<float, kHistoryLength> gpuUsageHist;
    RingBuffer<float, kHistoryLength> gpuTempHist;
    RingBuffer<float, kHistoryLength> vramUsedHist;
    RingBuffer<float, kHistoryLength> npuUsageHist;
    RingBuffer<float, kHistoryLength> memUsedHist;
    RingBuffer<float, kHistoryLength> fpsHist;
    RingBuffer<float, kHistoryLength> diskHist;
    RingBuffer<float, kHistoryLength> netDownHist;
    RingBuffer<float, kHistoryLength> netUpHist;

    int tickCounter = 0;
    std::vector<ProcessEntry> cachedProcesses;

    while (running_.load()) {
        uint64_t tickStart = GetTickCount64();

        TelemetrySnapshot next;
        next.timestampMs = tickStart;
        next.uptimeSec = tickStart / 1000ULL;
        next.hw = hw;
        next.status.isAdmin = hw.isAdmin;
        next.status.cpuidOk = !hw.cpuBrand.empty();
        next.status.smbiosOk = (!hw.motherboardModel.empty() || !hw.dimms.empty() || !hw.biosVersion.empty());

        // Sample all subsystems
        cpuMon_.sample(next.cpu, next.status);
        sensors_.sample(next.cpu, next.status);
        memMon_.sample(next.mem);

        int autoPrimaryGpu = 0;
        gpuMon_.sample(next.gpus, autoPrimaryGpu, next.status);
        npuMon_.sample(next.npu, next.status);

        // AMD APU monolithic silicon bridge:
        // On AMD APUs (e.g., Ryzen 3200G/5600G/8700G), the integrated Radeon GPU sits on the exact same
        // CPU silicon die. If no Ring-0 MSR/HWiNFO/LHM temp exists, surface the iGPU die temp clearly tagged!
        if (!next.cpu.hasTemp && isAmdApu) {
            for (const auto& g : next.gpus) {
                if (g.vendorId == 0x1002 && !g.isDiscrete && g.hasTempEdge) {
                    next.cpu.tempC = g.tempEdgeC;
                    next.cpu.hasTemp = true;
                    next.cpu.tempSource = "APU Die (ADL)";
                    break;
                }
            }
        }
        if (!next.cpu.hasTemp) {
            next.cpu.tempSource = "Needs MSR / HWiNFO";
        }

        int selGpu = selectedGpu_.load();
        if (selGpu >= 0 && selGpu < static_cast<int>(next.gpus.size())) {
            next.primaryGpuIndex = selGpu;
        } else {
            next.primaryGpuIndex = autoPrimaryGpu;
        }

        fpsMon_.sample(next.fps, next.status);
        storageMon_.sample(next.storage);
        netMon_.sample(next.net);
        powerMon_.sample(next.power);

        // Process snapshot every 2nd tick (1s default) to keep overhead ultra-low
        if ((tickCounter % 2) == 0 || cachedProcesses.empty()) {
            procMon_.sample(cachedProcesses, 24);
        }
        next.topProcesses = cachedProcesses;

        updateSelfOverhead(next);

        // Push histories
        cpuUsageHist.push(static_cast<float>(next.cpu.totalUsagePct));
        cpuClockHist.push(static_cast<float>(next.cpu.avgClockMhz));
        cpuTempHist.push(next.cpu.hasTemp ? static_cast<float>(next.cpu.tempC) : 0.0f);
        if (next.primaryGpuIndex >= 0 && next.primaryGpuIndex < static_cast<int>(next.gpus.size())) {
            const auto& g = next.gpus[next.primaryGpuIndex];
            gpuUsageHist.push(static_cast<float>(g.usagePct));
            gpuTempHist.push(g.hasTempEdge ? static_cast<float>(g.tempEdgeC) : 0.0f);
            vramUsedHist.push(static_cast<float>(g.vramUsedPct));
        } else {
            gpuUsageHist.push(0.0f);
            gpuTempHist.push(0.0f);
            vramUsedHist.push(0.0f);
        }
        npuUsageHist.push(next.npu.present ? static_cast<float>(next.npu.usagePct) : 0.0f);
        memUsedHist.push(static_cast<float>(next.mem.usedPct));
        fpsHist.push(static_cast<float>(next.fps.fps));
        diskHist.push(static_cast<float>(next.storage.totalReadMBs + next.storage.totalWriteMBs));
        netDownHist.push(static_cast<float>(next.net.downloadMbps));
        netUpHist.push(static_cast<float>(next.net.uploadMbps));

        next.cpuUsageHistory = cpuUsageHist;
        next.cpuClockHistory = cpuClockHist;
        next.cpuTempHistory = cpuTempHist;
        next.gpuUsageHistory = gpuUsageHist;
        next.gpuTempHistory = gpuTempHist;
        next.vramUsedPctHistory = vramUsedHist;
        next.npuUsageHistory = npuUsageHist;
        next.memUsedPctHistory = memUsedHist;
        next.fpsHistory = fpsHist;
        next.diskThroughputHistory = diskHist;
        next.netDownHistory = netDownHist;
        next.netUpHistory = netUpHist;

        {
            std::lock_guard<std::mutex> lock(snapMutex_);
            snapshot_ = std::move(next);
        }

        ++tickCounter;

        // Sleep remaining interval in responsive slices
        uint32_t targetMs = pollIntervalMs_.load();
        uint64_t elapsed = GetTickCount64() - tickStart;
        uint32_t remain = (elapsed < targetMs) ? static_cast<uint32_t>(targetMs - elapsed) : 20u;
        while (remain > 0 && running_.load()) {
            uint32_t chunk = std::min<uint32_t>(remain, 50u);
            Sleep(chunk);
            remain -= chunk;
        }
    }

    fpsMon_.stop();
    netMon_.stop();
}

bool TelemetryEngine::exportSnapshotJson(const std::string& filePath) const {
    TelemetrySnapshot s = getSnapshot();
    std::ofstream f(filePath, std::ios::out | std::ios::trunc);
    if (!f.is_open()) return false;

    f << std::fixed << std::setprecision(2);
    f << "{\n";
    f << "  \"app\": \"PulseMon\",\n";
    f << "  \"version\": \"" << PULSEMON_VERSION_STR << "\",\n";
    f << "  \"uptime_sec\": " << s.uptimeSec << ",\n";
    f << "  \"self_cpu_pct\": " << s.selfCpuPct << ",\n";
    f << "  \"self_ram_mb\": " << (static_cast<double>(s.selfWorkingSetBytes) / (1024.0 * 1024.0)) << ",\n";
    f << "  \"hardware\": {\n";
    f << "    \"cpu_brand\": \"" << jsonEscape(s.hw.cpuBrand) << "\",\n";
    f << "    \"cpu_vendor\": \"" << jsonEscape(s.hw.cpuVendor) << "\",\n";
    f << "    \"physical_cores\": " << s.hw.physicalCores << ",\n";
    f << "    \"logical_cores\": " << s.hw.logicalCores << ",\n";
    f << "    \"motherboard\": \"" << jsonEscape(s.hw.motherboardVendor + " " + s.hw.motherboardModel) << "\",\n";
    f << "    \"bios\": \"" << jsonEscape(s.hw.biosVersion) << "\",\n";
    f << "    \"ram_summary\": \"" << jsonEscape(s.hw.ramSummary) << "\",\n";
    f << "    \"os\": \"" << jsonEscape(s.hw.osName + " " + s.hw.osBuild) << "\",\n";
    f << "    \"is_admin\": " << (s.hw.isAdmin ? "true" : "false") << "\n";
    f << "  },\n";
    f << "  \"cpu\": {\n";
    f << "    \"usage_pct\": " << s.cpu.totalUsagePct << ",\n";
    f << "    \"utility_pct\": " << s.cpu.utilityPct << ",\n";
    f << "    \"avg_clock_mhz\": " << s.cpu.avgClockMhz << ",\n";
    f << "    \"max_clock_mhz\": " << s.cpu.maxClockMhz << ",\n";
    f << "    \"clock_source\": \"" << jsonEscape(s.cpu.clockSource) << "\",\n";
    f << "    \"temp_c\": " << (s.cpu.hasTemp ? s.cpu.tempC : -1.0) << ",\n";
    f << "    \"temp_source\": \"" << jsonEscape(s.cpu.tempSource) << "\",\n";
    f << "    \"package_power_w\": " << (s.cpu.hasPower ? s.cpu.packagePowerW : -1.0) << ",\n";
    f << "    \"cores\": [";
    for (size_t i = 0; i < s.cpu.cores.size(); ++i) {
        if (i) f << ", ";
        f << "{\"id\":" << s.cpu.cores[i].logicalIndex
          << ",\"usage\":" << s.cpu.cores[i].usagePct
          << ",\"mhz\":" << s.cpu.cores[i].clockMhz << "}";
    }
    f << "]\n  },\n";
    f << "  \"gpus\": [\n";
    for (size_t i = 0; i < s.gpus.size(); ++i) {
        const auto& g = s.gpus[i];
        f << "    {\"name\":\"" << jsonEscape(g.name)
          << "\",\"vendor\":\"" << jsonEscape(g.vendor)
          << "\",\"backend\":\"" << jsonEscape(g.backendName)
          << "\",\"is_unified_memory\":" << (g.isUnifiedMemory ? "true" : "false")
          << ",\"usage_pct\":" << g.usagePct
          << ",\"vram_used_mb\":" << (static_cast<double>(g.effectiveVramUsed()) / (1024.0 * 1024.0))
          << ",\"vram_total_mb\":" << (static_cast<double>(g.effectiveVramTotal()) / (1024.0 * 1024.0))
          << ",\"vram_shared_used_mb\":" << (static_cast<double>(g.vramSharedUsed) / (1024.0 * 1024.0))
          << ",\"core_mhz\":" << (g.hasCoreClock ? g.coreClockMhz : -1.0)
          << ",\"mem_mhz\":" << (g.hasMemClock ? g.memClockMhz : -1.0)
          << ",\"temp_edge_c\":" << (g.hasTempEdge ? g.tempEdgeC : -1.0)
          << ",\"temp_hotspot_c\":" << (g.hasTempHotspot ? g.tempHotspotC : -1.0)
          << ",\"power_w\":" << (g.hasPower ? g.powerW : -1.0)
          << ",\"fan_rpm\":" << (g.hasFanRpm ? g.fanRpm : -1.0)
          << "}" << (i + 1 < s.gpus.size() ? "," : "") << "\n";
    }
    f << "  ],\n";
    f << "  \"npu\": {\n";
    f << "    \"present\": " << (s.npu.present ? "true" : "false") << ",\n";
    f << "    \"name\": \"" << jsonEscape(s.npu.name) << "\",\n";
    f << "    \"vendor\": \"" << jsonEscape(s.npu.vendor) << "\",\n";
    f << "    \"backend\": \"" << jsonEscape(s.npu.backendName) << "\",\n";
    f << "    \"usage_pct\": " << s.npu.usagePct << ",\n";
    f << "    \"mem_used_mb\": " << (static_cast<double>(s.npu.memUsedBytes) / (1024.0 * 1024.0)) << ",\n";
    f << "    \"nodes\": " << s.npu.nodeCount << "\n";
    f << "  },\n";
    f << "  \"memory\": {\n";
    f << "    \"used_gb\": " << (static_cast<double>(s.mem.usedPhysical) / (1024.0 * 1024.0 * 1024.0)) << ",\n";
    f << "    \"total_gb\": " << (static_cast<double>(s.mem.totalPhysical) / (1024.0 * 1024.0 * 1024.0)) << ",\n";
    f << "    \"used_pct\": " << s.mem.usedPct << "\n";
    f << "  },\n";
    f << "  \"network\": {\n";
    f << "    \"adapter\": \"" << jsonEscape(s.net.adapterName) << "\",\n";
    f << "    \"download_mbps\": " << s.net.downloadMbps << ",\n";
    f << "    \"upload_mbps\": " << s.net.uploadMbps << ",\n";
    f << "    \"link_speed_mbps\": " << (static_cast<double>(s.net.linkSpeedBps) / 1e6) << ",\n";
    f << "    \"ping_ms\": " << (s.net.hasPing ? s.net.pingMs : -1.0) << "\n";
    f << "  },\n";
    f << "  \"fps\": {\n";
    f << "    \"active\": " << (s.fps.active ? "true" : "false") << ",\n";
    f << "    \"source\": \"" << jsonEscape(s.fps.source) << "\",\n";
    f << "    \"process\": \"" << jsonEscape(s.fps.processName) << "\",\n";
    f << "    \"fps\": " << s.fps.fps << ",\n";
    f << "    \"fps_1pct_low\": " << s.fps.fps1PctLow << ",\n";
    f << "    \"fps_01pct_low\": " << s.fps.fps01PctLow << ",\n";
    f << "    \"frametime_ms\": " << s.fps.frametimeMs << ",\n";
    f << "    \"refresh_hz\": " << s.fps.displayRefreshHz << "\n";
    f << "  }\n";
    f << "}\n";
    return true;
}

} // namespace pm
