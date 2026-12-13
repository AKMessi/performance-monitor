#pragma once

#include "telemetry/telemetry_types.h"

namespace pm {

class PowerMonitor {
public:
    void sample(PowerTelemetry& out);

private:
    std::string queryActivePowerPlan();
    void queryBatteryDetails(PowerTelemetry& out);

    uint64_t lastPlanPollMs_ = 0;
    std::string cachedPlan_;
};

} // namespace pm
