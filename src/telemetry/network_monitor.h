#pragma once

#include "telemetry/telemetry_types.h"
#include <pdh.h>
#include <atomic>
#include <thread>
#include <map>
#include <string>

namespace pm {

class NetworkMonitor {
public:
    NetworkMonitor();
    ~NetworkMonitor();

    void init();
    void stop();
    void sample(NetworkTelemetry& out);

private:
    void pingWorker();
    void initPdh();
    void samplePdh(double& outRxBps, double& outTxBps, uint64_t& outBandwidthBps, std::string& outAdapterName);

    struct PrevAdapter {
        uint64_t normalIn = 0;
        uint64_t normalOut = 0;
        uint64_t rawIn = 0;
        uint64_t rawOut = 0;
        bool hasNormal = false;
        bool hasRaw = false;
    };

    std::map<uint64_t, PrevAdapter> prevAdapters_;
    int64_t prevQpc_ = 0;
    int64_t qpcFreq_ = 1;
    bool hasPrev_ = false;

    // PDH cross-verification counters (Task Manager / NDIS-TCPIP engine)
    PDH_HQUERY pdhQuery_ = nullptr;
    PDH_HCOUNTER cIfRx_ = nullptr;
    PDH_HCOUNTER cIfTx_ = nullptr;
    PDH_HCOUNTER cIfBw_ = nullptr;
    PDH_HCOUNTER cAdpRx_ = nullptr;
    PDH_HCOUNTER cAdpTx_ = nullptr;
    bool pdhReady_ = false;

    std::atomic<bool> pingRunning_{false};
    std::atomic<double> lastPingMs_{-1.0};
    std::thread pingThread_;
};

} // namespace pm
