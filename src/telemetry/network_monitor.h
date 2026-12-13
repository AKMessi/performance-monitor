#pragma once

#include "telemetry/telemetry_types.h"
#include <atomic>
#include <thread>
#include <map>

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

    struct PrevAdapter {
        uint64_t inOctets = 0;
        uint64_t outOctets = 0;
    };

    std::map<uint64_t, PrevAdapter> prevAdapters_;
    int64_t prevQpc_ = 0;
    int64_t qpcFreq_ = 1;
    bool hasPrev_ = false;

    std::atomic<bool> pingRunning_{false};
    std::atomic<double> lastPingMs_{-1.0};
    std::thread pingThread_;
};

} // namespace pm
