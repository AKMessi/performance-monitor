#pragma once

#include "telemetry/telemetry_types.h"
#include <pdh.h>
#include <vector>

namespace pm {

class StorageMonitor {
public:
    StorageMonitor();
    ~StorageMonitor();

    void init();
    void sample(StorageTelemetry& out);

private:
    void probePhysicalDisks();
    void pollDiskTemperatures();

    std::vector<DiskInfo> disks_;
    PDH_HQUERY pdhQuery_ = nullptr;
    PDH_HCOUNTER cReadBps_ = nullptr;
    PDH_HCOUNTER cWriteBps_ = nullptr;
    PDH_HCOUNTER cActivePct_ = nullptr;
    PDH_HCOUNTER cIops_ = nullptr;
    PDH_HCOUNTER cLatency_ = nullptr;
    PDH_HCOUNTER cQueue_ = nullptr;
    bool pdhReady_ = false;
    bool pdhFirstCollect_ = true;
    uint64_t lastTempPollMs_ = 0;
};

} // namespace pm
