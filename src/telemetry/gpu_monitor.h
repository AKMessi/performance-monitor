#pragma once

#include "telemetry/telemetry_types.h"
#include <dxgi1_6.h>
#include <pdh.h>
#include <vector>
#include <string>
#include <map>

namespace pm {

class GpuMonitor {
public:
    GpuMonitor();
    ~GpuMonitor();

    void init();
    void sample(std::vector<GpuTelemetry>& outGpus, int& primaryIndex, BareMetalStatus& status);

private:
    struct DxgiGpuEntry {
        IDXGIAdapter1* adapter1 = nullptr;
        IDXGIAdapter3* adapter3 = nullptr;
        GpuTelemetry baseInfo;
    };

    // Dynamic NVML (NVIDIA)
    struct NvmlBackend;
    // Dynamic ADL2 (AMD)
    struct AdlBackend;
    // Dynamic IGCL (Intel)
    struct IgclBackend;

    void initDxgi();
    void initWddmPdh();
    void sampleWddmPdh(std::vector<GpuTelemetry>& gpus);
    void initNvml();
    void sampleNvml(std::vector<GpuTelemetry>& gpus);
    void initAdl();
    void sampleAdl(std::vector<GpuTelemetry>& gpus);
    void initIgcl();
    void sampleIgcl(std::vector<GpuTelemetry>& gpus);

    std::vector<DxgiGpuEntry> dxgiGpus_;
    PDH_HQUERY pdhQuery_ = nullptr;
    PDH_HCOUNTER cGpuEngine_ = nullptr;
    PDH_HCOUNTER cVramDed_ = nullptr;
    PDH_HCOUNTER cVramShared_ = nullptr;
    bool pdhReady_ = false;
    bool pdhFirstCollect_ = true;

    NvmlBackend* nvml_ = nullptr;
    AdlBackend* adl_ = nullptr;
    IgclBackend* igcl_ = nullptr;
};

} // namespace pm
