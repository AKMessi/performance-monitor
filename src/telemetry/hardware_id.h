#pragma once

#include "telemetry/telemetry_types.h"

namespace pm {

class HardwareIdProbe {
public:
    static HardwareIdentity probe();
    static bool checkIsAdmin();
};

} // namespace pm
