#pragma once

#include "telemetry/telemetry_types.h"
#include <unordered_map>

namespace pm {

class ProcessMonitor {
public:
    ProcessMonitor();
    void init(uint32_t logicalCores);
    void sample(std::vector<ProcessEntry>& outTop, uint32_t maxCount = 24);

private:
    struct PrevProc {
        int64_t cpuTime100ns = 0;
        uint64_t ioBytes = 0;
        uint64_t createTime = 0;
    };

    uint32_t logicalCores_ = 1;
    std::unordered_map<uint32_t, PrevProc> prevProcs_;
    int64_t prevQpc_ = 0;
    int64_t qpcFreq_ = 1;
    bool hasPrev_ = false;
    std::vector<uint8_t> buffer_;
};

} // namespace pm
