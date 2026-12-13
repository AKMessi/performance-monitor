#pragma once

#include "telemetry/telemetry_types.h"
#include "telemetry/hardware_id.h"
#include "telemetry/cpu_monitor.h"
#include "telemetry/baremetal_sensors.h"
#include "telemetry/memory_monitor.h"
#include "telemetry/gpu_monitor.h"
#include "telemetry/npu_monitor.h"
#include "telemetry/fps_monitor.h"
#include "telemetry/storage_monitor.h"
#include "telemetry/network_monitor.h"
#include "telemetry/power_monitor.h"
#include "telemetry/process_monitor.h"

#include <atomic>
#include <mutex>
#include <thread>
#include <string>

namespace pm {

class TelemetryEngine {
public:
    TelemetryEngine();
    ~TelemetryEngine();

    void start(uint32_t pollIntervalMs = 500);
    void stop();

    void setPollIntervalMs(uint32_t ms);
    uint32_t getPollIntervalMs() const { return pollIntervalMs_.load(); }

    void setSelectedGpu(int gpuIdx);
    int getSelectedGpu() const { return selectedGpu_.load(); }

    bool toggleBenchmarkRecording();
    bool exportSnapshotJson(const std::string& filePath) const;

    TelemetrySnapshot getSnapshot() const;

private:
    void workerMain();
    void updateSelfOverhead(TelemetrySnapshot& snap);

    std::atomic<bool> running_{false};
    std::atomic<uint32_t> pollIntervalMs_{500};
    std::atomic<int> selectedGpu_{-1}; // -1 = auto primary discrete GPU
    std::thread worker_;

    mutable std::mutex snapMutex_;
    TelemetrySnapshot snapshot_;

    CpuMonitor cpuMon_;
    BareMetalSensors sensors_;
    MemoryMonitor memMon_;
    GpuMonitor gpuMon_;
    NpuMonitor npuMon_;
    FpsMonitor fpsMon_;
    StorageMonitor storageMon_;
    NetworkMonitor netMon_;
    PowerMonitor powerMon_;
    ProcessMonitor procMon_;

    // Self overhead tracking
    uint64_t prevSelfCpu100ns_ = 0;
    int64_t prevSelfQpc_ = 0;
    int64_t qpcFreq_ = 1;
    bool hasPrevSelf_ = false;
};

} // namespace pm
