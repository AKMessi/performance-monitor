#pragma once

#include "telemetry/telemetry_types.h"
#include <pdh.h>
#include <wbemidl.h>
#include <vector>
#include <string>

namespace pm {

class BareMetalSensors {
public:
    BareMetalSensors();
    ~BareMetalSensors();

    void init(const HardwareIdentity& hw);
    void sample(CpuTelemetry& cpu, BareMetalStatus& status);

private:
    struct EmiChannelState {
        HANDLE handle = INVALID_HANDLE_VALUE;
        uint16_t version = 1;
        uint32_t channelCount = 1;
        int pkgChannelIndex = 0;
        std::string channelName;
        uint64_t prevEnergy = 0;
        uint64_t prevTime = 0;
        bool hasPrev = false;
    };

    void initEmi();
    bool sampleEmiPower(double& outWatts);

    bool sampleHWiNFO(CpuTelemetry& cpu);

    void tryConnectWmiLhm();
    bool sampleWmiLhm(CpuTelemetry& cpu);

    void initAcpiPdh();
    bool sampleAcpiTemp(double& outTempC);

    void probePawnIo();

    HardwareIdentity hw_{};
    std::vector<EmiChannelState> emiChannels_;

    bool comInit_ = false;
    IWbemServices* lhmSvc_ = nullptr;
    std::string lhmNamespace_;
    uint64_t lastLhmRetryMs_ = 0;

    PDH_HQUERY acpiQuery_ = nullptr;
    PDH_HCOUNTER acpiTempCounter_ = nullptr;
    double prevAcpiKelvin_ = 0.0;
    int acpiStaticTicks_ = 0;
    bool acpiDynamicVerified_ = false;

    bool pawnIoDetected_ = false;
};

} // namespace pm
