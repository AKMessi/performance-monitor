#include "telemetry/power_monitor.h"

#include <winioctl.h>
#include <powrprof.h>
#include <setupapi.h>
#include <batclass.h>
#include <devguid.h>
#include <vector>

namespace pm {

namespace {

static const GUID kGuidDeviceBattery = {
    0x72631e54, 0x78a4, 0x11d0, { 0xbc, 0xf7, 0x00, 0xaa, 0x00, 0xb7, 0xb3, 0x2a }
};

} // namespace

std::string PowerMonitor::queryActivePowerPlan() {
    GUID* activeGuid = nullptr;
    if (PowerGetActiveScheme(nullptr, &activeGuid) != ERROR_SUCCESS || !activeGuid) {
        return "Standard";
    }
    DWORD bufSize = 0;
    PowerReadFriendlyName(nullptr, activeGuid, nullptr, nullptr, nullptr, &bufSize);
    std::string name = "Balanced";
    if (bufSize > 0 && bufSize < 1024) {
        std::vector<uint8_t> buf(bufSize, 0);
        if (PowerReadFriendlyName(nullptr, activeGuid, nullptr, nullptr, buf.data(), &bufSize) == ERROR_SUCCESS) {
            name = trimCopy(wideToUtf8(reinterpret_cast<const wchar_t*>(buf.data())));
        }
    }
    LocalFree(activeGuid);
    return name;
}

void PowerMonitor::queryBatteryDetails(PowerTelemetry& out) {
    HDEVINFO hDevInfo = SetupDiGetClassDevsW(&kGuidDeviceBattery, nullptr, nullptr,
                                             DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hDevInfo == INVALID_HANDLE_VALUE) return;

    SP_DEVICE_INTERFACE_DATA did{};
    did.cbSize = sizeof(did);
    if (SetupDiEnumDeviceInterfaces(hDevInfo, nullptr, &kGuidDeviceBattery, 0, &did)) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailW(hDevInfo, &did, nullptr, 0, &req, nullptr);
        if (req > 0) {
            std::vector<uint8_t> buf(req);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (SetupDiGetDeviceInterfaceDetailW(hDevInfo, &did, detail, req, nullptr, nullptr)) {
                HANDLE hBat = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (hBat != INVALID_HANDLE_VALUE) {
                    ULONG tag = 0, wait = 0, bytes = 0;
                    if (DeviceIoControl(hBat, IOCTL_BATTERY_QUERY_TAG, &wait, sizeof(wait),
                                        &tag, sizeof(tag), &bytes, nullptr) && tag != 0) {
                        BATTERY_QUERY_INFORMATION bqi{};
                        bqi.BatteryTag = tag;
                        bqi.InformationLevel = BatteryInformation;
                        BATTERY_INFORMATION bi{};
                        if (DeviceIoControl(hBat, IOCTL_BATTERY_QUERY_INFORMATION, &bqi, sizeof(bqi),
                                            &bi, sizeof(bi), &bytes, nullptr)) {
                            if (bi.DesignedCapacity > 0 && bi.FullChargedCapacity > 0 &&
                                bi.FullChargedCapacity <= bi.DesignedCapacity) {
                                out.batteryWearPct = 100.0 * (1.0 - static_cast<double>(bi.FullChargedCapacity) /
                                                                    static_cast<double>(bi.DesignedCapacity));
                                out.hasBatteryWear = true;
                            }
                        }

                        BATTERY_WAIT_STATUS bws{};
                        bws.BatteryTag = tag;
                        BATTERY_STATUS bs{};
                        if (DeviceIoControl(hBat, IOCTL_BATTERY_QUERY_STATUS, &bws, sizeof(bws),
                                            &bs, sizeof(bs), &bytes, nullptr)) {
                            if (bs.Rate != static_cast<LONG>(BATTERY_UNKNOWN_RATE)) {
                                out.batteryRateW = static_cast<double>(bs.Rate) / 1000.0; // mW -> W
                                out.hasBatteryRate = true;
                            }
                        }
                    }
                    CloseHandle(hBat);
                }
            }
        }
    }
    SetupDiDestroyDeviceInfoList(hDevInfo);
}

void PowerMonitor::sample(PowerTelemetry& out) {
    uint64_t now = GetTickCount64();
    if (cachedPlan_.empty() || (now - lastPlanPollMs_) >= 3000) {
        cachedPlan_ = queryActivePowerPlan();
        lastPlanPollMs_ = now;
    }
    out.powerPlanName = cachedPlan_;

    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps)) {
        out.onAC = (sps.ACLineStatus != 0);
        out.hasBattery = (sps.BatteryFlag != 128 && sps.BatteryFlag != 255);
        out.batteryPct = (sps.BatteryLifePercent <= 100) ? sps.BatteryLifePercent : 100;
        out.batteryLifeSec = (sps.BatteryLifeTime != static_cast<DWORD>(-1)) ? static_cast<int>(sps.BatteryLifeTime) : -1;
        out.batterySaver = (sps.SystemStatusFlag != 0);
    }

    if (out.hasBattery) {
        queryBatteryDetails(out);
    }
}

} // namespace pm
