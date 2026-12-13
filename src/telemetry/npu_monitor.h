#pragma once

#include "telemetry/telemetry_types.h"
#include <pdh.h>
#include <vector>

namespace pm {

class NpuMonitor {
public:
    NpuMonitor();
    ~NpuMonitor();

    void init();
    void sample(NpuTelemetry& out, BareMetalStatus& status);

private:
    bool detectViaDxCore();
    bool detectViaSetupApi();
    void initPdhForLuid();
    bool sampleD3dkmt(NpuTelemetry& out, double dtSec);
    void samplePdhFallback(NpuTelemetry& out);

    NpuTelemetry baseInfo_{};
    LUID adapterLuid_{};
    bool hasLuid_ = false;

    std::vector<int64_t> prevNodeRunningTime_;
    int64_t prevQpc_ = 0;
    int64_t qpcFreq_ = 1;
    bool hasPrevSample_ = false;

    PDH_HQUERY pdhQuery_ = nullptr;
    PDH_HCOUNTER cGpuEngine_ = nullptr;
    PDH_HCOUNTER cMemShared_ = nullptr;
    PDH_HCOUNTER cMemDed_ = nullptr;
    bool pdhReady_ = false;
};

} // namespace pm
