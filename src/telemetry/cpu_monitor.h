#pragma once

#include "telemetry/telemetry_types.h"
#include <pdh.h>
#include <vector>

namespace pm {

class CpuMonitor {
public:
    CpuMonitor();
    ~CpuMonitor();

    void init(const HardwareIdentity& hw);
    void sample(CpuTelemetry& out, BareMetalStatus& status);

private:
    struct RawCoreTimes {
        int64_t idle = 0;
        int64_t kernel = 0;
        int64_t user = 0;
        int64_t dpc = 0;
        int64_t interrupt = 0;
        uint32_t interruptCount = 0;
    };

    bool queryNtPerCoreTimes(std::vector<RawCoreTimes>& out);
    void initPdhCounters();
    void samplePdhClocksAndUtility(CpuTelemetry& out, BareMetalStatus& status);
    void samplePowerProfClocks(CpuTelemetry& out);

    HardwareIdentity hw_{};
    uint32_t logicalCores_ = 1;
    std::vector<RawCoreTimes> prevCoreTimes_;
    bool hasPrevCoreTimes_ = false;

    uint64_t prevContextSwitches_ = 0;
    uint64_t prevSysCalls_ = 0;
    uint64_t prevSampleQpc_ = 0;
    int64_t qpcFreq_ = 1;
    bool hasPrevSysPerf_ = false;

    PDH_HQUERY pdhQuery_ = nullptr;
    PDH_HCOUNTER cFreq_ = nullptr;
    PDH_HCOUNTER cPerfPct_ = nullptr;
    PDH_HCOUNTER cUtilPct_ = nullptr;
    PDH_HCOUNTER cPerfLimit_ = nullptr;
    bool pdhReady_ = false;
    bool pdhFirstCollect_ = true;

    std::vector<uint32_t> groupOffsets_;
};

} // namespace pm
