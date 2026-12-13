#pragma once

#include "telemetry/telemetry_types.h"
#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <deque>
#include <fstream>

namespace pm {

class FpsMonitor {
public:
    FpsMonitor();
    ~FpsMonitor();

    void start(double primaryRefreshHz);
    void stop();
    void sample(FpsTelemetry& out, BareMetalStatus& status);

    bool toggleBenchmarkRecording();
    bool isBenchmarkRecording() const { return benchmarkActive_.load(); }

private:
    struct PidStream {
        uint32_t pid = 0;
        std::string name;
        std::string api;
        int64_t lastDxgiQpc = 0;
        int64_t lastD3d9Qpc = 0;
        int64_t lastDxgkPresentQpc = 0;
        int64_t lastDxgkHistQpc = 0;
        int64_t lastPresentQpc = 0;
        uint64_t totalFrames = 0;
        std::deque<std::pair<int64_t, float>> frames; // (qpcTimestamp, frametimeMs)
    };

    void etwThreadMain();
    void onPresentEvent(uint32_t pid, int64_t qpcTimestamp, int apiKind); // 1=DXGI, 2=D3D9, 3=DxgKrnl
    bool readRtssSharedMemory(FpsTelemetry& out);
    double queryDwmRefreshHz() const;
    std::string resolveProcessName(uint32_t pid);

    static void WINAPI etwEventCallback(void* eventRecord);
    static FpsMonitor* s_instance;

    std::atomic<bool> running_{false};
    std::atomic<bool> etwActive_{false};
    std::atomic<bool> etwDenied_{false};
    uint64_t sessionHandle_ = 0;
    uint64_t traceHandle_ = 0;
    std::thread etwThread_;

    mutable std::mutex mutex_;
    std::unordered_map<uint32_t, PidStream> streams_;
    std::unordered_map<uint32_t, std::string> procNameCache_;
    uint32_t selfPid_ = 0;
    int64_t qpcFreq_ = 1;
    double primaryRefreshHz_ = 60.0;

    // Benchmark CSV recorder
    std::atomic<bool> benchmarkActive_{false};
    std::ofstream benchFile_;
    int64_t benchStartQpc_ = 0;
    uint64_t benchFrameCount_ = 0;
    std::vector<float> benchFrametimes_;
    std::string benchPath_;
    std::string lastBenchPath_;
    uint32_t activeTrackedPid_ = 0;
};

} // namespace pm
