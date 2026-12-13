#pragma once

#include "telemetry/telemetry_types.h"

namespace pm {

class MemoryMonitor {
public:
    MemoryMonitor();
    void sample(MemoryTelemetry& out);

private:
    uint64_t prevPageFaults_ = 0;
    uint64_t prevHardFaults_ = 0;
    int64_t prevQpc_ = 0;
    int64_t qpcFreq_ = 1;
    bool hasPrev_ = false;
};

} // namespace pm
