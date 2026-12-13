#include "telemetry/baremetal_sensors.h"

#include <setupapi.h>
#include <initguid.h>
#include <emi.h>
#include <pdhmsg.h>
#include <comdef.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cmath>

namespace pm {

namespace {

// HWiNFO Shared Memory v2 exact packed ABI
#pragma pack(push, 1)
struct HWiNFO_SHARED_MEM2 {
    DWORD   dwSignature;
    DWORD   dwVersion;
    DWORD   dwRevision;
    int64_t PollTime;
    DWORD   dwSensorOffset;
    DWORD   dwSensorSize;
    DWORD   dwSensorNum;
    DWORD   dwReadingOffset;
    DWORD   dwReadingSize;
    DWORD   dwReadingNum;
};

struct HWiNFO_SENSOR_ELEM {
    DWORD dwSensorID;
    DWORD dwSensorInst;
    char  szSensorNameOrig[128];
    char  szSensorNameUser[128];
};

struct HWiNFO_READING_ELEM {
    DWORD  tReading; // 1=Temp, 2=Volt, 3=Fan, 4=Curr, 5=Power, 6=Clock, 7=Usage
    DWORD  dwSensorIndex;
    DWORD  dwReadingID;
    char   szLabelOrig[128];
    char   szLabelUser[128];
    char   szUnit[16];
    double Value;
    double ValueMin;
    double ValueMax;
    double ValueAvg;
};
#pragma pack(pop)

std::string toLowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool containsCI(const std::string& hay, const char* needle) {
    return toLowerAscii(hay).find(toLowerAscii(needle)) != std::string::npos;
}

// Local GUID definition for EMI so both MinGW & MSVC link cleanly
static const GUID kGuidDeviceEnergyMeter = {
    0x45bd8344, 0x7ed6, 0x49cf, { 0xa4, 0x40, 0xc2, 0x76, 0xc9, 0x33, 0xb0, 0x53 }
};

} // namespace

BareMetalSensors::BareMetalSensors() = default;

BareMetalSensors::~BareMetalSensors() {
    for (auto& ch : emiChannels_) {
        if (ch.handle != INVALID_HANDLE_VALUE) {
            CloseHandle(ch.handle);
            ch.handle = INVALID_HANDLE_VALUE;
        }
    }
    if (acpiQuery_) {
        PdhCloseQuery(acpiQuery_);
        acpiQuery_ = nullptr;
    }
    if (lhmSvc_) {
        lhmSvc_->Release();
        lhmSvc_ = nullptr;
    }
    if (comInit_) {
        CoUninitialize();
        comInit_ = false;
    }
}

void BareMetalSensors::init(const HardwareIdentity& hw) {
    hw_ = hw;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) comInit_ = true;

    initEmi();
    initAcpiPdh();
    probePawnIo();
    tryConnectWmiLhm();
}

void BareMetalSensors::probePawnIo() {
    HANDLE h = CreateFileW(L"\\\\.\\PawnIO", GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        pawnIoDetected_ = true;
        CloseHandle(h);
    } else if (GetLastError() == ERROR_ACCESS_DENIED) {
        // Device exists in kernel namespace (needs admin to open)
        pawnIoDetected_ = true;
    }
}

void BareMetalSensors::initEmi() {
    HDEVINFO devInfo = SetupDiGetClassDevsW(
        &kGuidDeviceEnergyMeter, nullptr, nullptr,
        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devInfo == INVALID_HANDLE_VALUE) return;

    SP_DEVICE_INTERFACE_DATA ifData{};
    ifData.cbSize = sizeof(ifData);

    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devInfo, nullptr, &kGuidDeviceEnergyMeter, idx, &ifData); ++idx) {
        DWORD reqSize = 0;
        SetupDiGetDeviceInterfaceDetailW(devInfo, &ifData, nullptr, 0, &reqSize, nullptr);
        if (reqSize == 0) continue;

        std::vector<uint8_t> detailBuf(reqSize);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detailBuf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        if (!SetupDiGetDeviceInterfaceDetailW(devInfo, &ifData, detail, reqSize, nullptr, nullptr)) continue;

        HANDLE hDev = CreateFileW(detail->DevicePath, GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hDev == INVALID_HANDLE_VALUE) continue;

        EMI_VERSION ver{};
        DWORD bytesRet = 0;
        if (!DeviceIoControl(hDev, IOCTL_EMI_GET_VERSION, nullptr, 0, &ver, sizeof(ver), &bytesRet, nullptr)) {
            CloseHandle(hDev);
            continue;
        }

        EMI_METADATA_SIZE metaSize{};
        if (!DeviceIoControl(hDev, IOCTL_EMI_GET_METADATA_SIZE, nullptr, 0, &metaSize, sizeof(metaSize), &bytesRet, nullptr) ||
            metaSize.MetadataSize == 0 || metaSize.MetadataSize > 1024 * 1024) {
            CloseHandle(hDev);
            continue;
        }

        std::vector<uint8_t> metaBuf(metaSize.MetadataSize);
        if (!DeviceIoControl(hDev, IOCTL_EMI_GET_METADATA, nullptr, 0, metaBuf.data(), metaSize.MetadataSize, &bytesRet, nullptr)) {
            CloseHandle(hDev);
            continue;
        }

        EmiChannelState state;
        state.handle = hDev;
        state.version = ver.EmiVersion;

        if (ver.EmiVersion == 1 && metaBuf.size() >= sizeof(EMI_METADATA_V1)) {
            auto* m1 = reinterpret_cast<const EMI_METADATA_V1*>(metaBuf.data());
            if (m1->MeasurementUnit == EmiMeasurementUnitPicowattHours) {
                state.channelCount = 1;
                state.pkgChannelIndex = 0;
                state.channelName = wideToUtf8(m1->HardwareOEM);
                emiChannels_.push_back(std::move(state));
                continue;
            }
        } else if (ver.EmiVersion >= 2 && metaBuf.size() >= sizeof(EMI_METADATA_V2)) {
            auto* m2 = reinterpret_cast<const EMI_METADATA_V2*>(metaBuf.data());
            state.channelCount = m2->ChannelCount;
            int bestIdx = -1;
            const uint8_t* ptr = reinterpret_cast<const uint8_t*>(m2->Channels);
            const uint8_t* end = metaBuf.data() + metaBuf.size();
            for (ULONG c = 0; c < m2->ChannelCount && ptr + sizeof(EMI_CHANNEL_V2) <= end; ++c) {
                auto* ch = reinterpret_cast<const EMI_CHANNEL_V2*>(ptr);
                std::wstring chWName;
                if (ch->ChannelNameSize > 0 && ptr + offsetof(EMI_CHANNEL_V2, ChannelName) + ch->ChannelNameSize <= end) {
                    size_t wlen = ch->ChannelNameSize / sizeof(wchar_t);
                    while (wlen > 0 && ch->ChannelName[wlen - 1] == L'\0') --wlen;
                    chWName.assign(ch->ChannelName, wlen);
                }
                std::string chName = wideToUtf8(chWName);
                if (ch->MeasurementUnit == EmiMeasurementUnitPicowattHours) {
                    if (containsCI(chName, "pkg") || containsCI(chName, "package") || containsCI(chName, "rapl")) {
                        bestIdx = static_cast<int>(c);
                        state.channelName = chName;
                        break;
                    }
                    if (bestIdx < 0) {
                        bestIdx = static_cast<int>(c);
                        state.channelName = chName;
                    }
                }
                size_t step = offsetof(EMI_CHANNEL_V2, ChannelName) + ch->ChannelNameSize;
                if (step == 0) break;
                ptr += step;
            }
            if (bestIdx >= 0) {
                state.pkgChannelIndex = bestIdx;
                emiChannels_.push_back(std::move(state));
                continue;
            }
        }

        CloseHandle(hDev);
    }

    SetupDiDestroyDeviceInfoList(devInfo);
}

bool BareMetalSensors::sampleEmiPower(double& outWatts) {
    for (auto& ch : emiChannels_) {
        if (ch.handle == INVALID_HANDLE_VALUE) continue;
        std::vector<EMI_MEASUREMENT_DATA_V2> data(std::max<uint32_t>(1, ch.channelCount));
        DWORD bytesRet = 0;
        if (!DeviceIoControl(ch.handle, IOCTL_EMI_GET_MEASUREMENT, nullptr, 0,
                             data.data(), static_cast<DWORD>(data.size() * sizeof(data[0])),
                             &bytesRet, nullptr)) {
            continue;
        }
        if (static_cast<size_t>(ch.pkgChannelIndex) >= data.size()) continue;
        const auto& m = data[ch.pkgChannelIndex].ChannelData[0];
        // Note: EMI_MEASUREMENT_DATA_V2 has ChannelData[1] array of EMI_CHANNEL_MEASUREMENT_DATA
        const auto* rawArr = reinterpret_cast<const EMI_CHANNEL_MEASUREMENT_DATA*>(data.data());
        const auto& cur = rawArr[ch.pkgChannelIndex];
        (void)m;

        if (ch.hasPrev && cur.AbsoluteTime > ch.prevTime && cur.AbsoluteEnergy >= ch.prevEnergy) {
            double dtSec = static_cast<double>(cur.AbsoluteTime - ch.prevTime) * 1e-7; // 100ns -> sec
            double dEnergyPwh = static_cast<double>(cur.AbsoluteEnergy - ch.prevEnergy);
            if (dtSec > 0.05) {
                double watts = (dEnergyPwh * 3.6e-9) / dtSec;
                ch.prevEnergy = cur.AbsoluteEnergy;
                ch.prevTime = cur.AbsoluteTime;
                if (watts >= 0.5 && watts < 600.0) {
                    outWatts = watts;
                    return true;
                }
            }
        } else {
            ch.prevEnergy = cur.AbsoluteEnergy;
            ch.prevTime = cur.AbsoluteTime;
            ch.hasPrev = true;
        }
    }
    return false;
}

bool BareMetalSensors::sampleHWiNFO(CpuTelemetry& cpu) {
    HANDLE hMap = OpenFileMappingA(FILE_MAP_READ, FALSE, "Global\\HWiNFO_SENS_SM2");
    if (!hMap) return false;

    const void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
    if (!view) {
        CloseHandle(hMap);
        return false;
    }

    HANDLE hMutex = OpenMutexA(SYNCHRONIZE, FALSE, "Global\\HWiNFO_SM2_MUTEX");
    if (hMutex) WaitForSingleObject(hMutex, 50);

    bool foundAny = false;
    const auto* base = reinterpret_cast<const uint8_t*>(view);
    const auto* hdr = reinterpret_cast<const HWiNFO_SHARED_MEM2*>(base);

    // Signature 'HWiS' = 0x53695748
    if (hdr->dwSignature == 0x53695748 && hdr->dwReadingNum > 0 && hdr->dwReadingNum < 10000 &&
        hdr->dwReadingSize >= sizeof(HWiNFO_READING_ELEM)) {
        foundAny = true;
        int bestTempPrio = 0;
        double bestTemp = 0.0;

        for (DWORD i = 0; i < hdr->dwReadingNum; ++i) {
            const auto* r = reinterpret_cast<const HWiNFO_READING_ELEM*>(
                base + hdr->dwReadingOffset + static_cast<size_t>(i) * hdr->dwReadingSize);

            std::string sensorName;
            if (r->dwSensorIndex < hdr->dwSensorNum && hdr->dwSensorSize >= sizeof(HWiNFO_SENSOR_ELEM)) {
                const auto* s = reinterpret_cast<const HWiNFO_SENSOR_ELEM*>(
                    base + hdr->dwSensorOffset + static_cast<size_t>(r->dwSensorIndex) * hdr->dwSensorSize);
                sensorName.assign(s->szSensorNameOrig, strnlen(s->szSensorNameOrig, 128));
            }
            if (!containsCI(sensorName, "cpu") && !containsCI(sensorName, "ryzen") && !containsCI(sensorName, "intel")) {
                continue;
            }

            std::string label(r->szLabelOrig, strnlen(r->szLabelOrig, 128));
            if (r->tReading == 1 && r->Value > 5.0 && r->Value < 125.0) { // Temp
                int prio = 0;
                if (containsCI(label, "tctl/tdie") || containsCI(label, "cpu package")) prio = 100;
                else if (containsCI(label, "tdie") || containsCI(label, "core max")) prio = 90;
                else if (containsCI(label, "cpu (tctl") || containsCI(label, "core average")) prio = 80;
                else if (containsCI(label, "cpu")) prio = 50;
                if (prio > bestTempPrio) {
                    bestTempPrio = prio;
                    bestTemp = r->Value;
                }
            } else if (r->tReading == 5 && !cpu.hasPower && r->Value > 0.1 && r->Value < 600.0) { // Power
                if (containsCI(label, "cpu package power") || containsCI(label, "package power")) {
                    cpu.packagePowerW = r->Value;
                    cpu.hasPower = true;
                    cpu.powerSource = "HWiNFO SHM";
                }
            } else if (r->tReading == 2 && !cpu.hasVoltage && r->Value > 0.3 && r->Value < 2.2) { // Voltage
                if (containsCI(label, "vcore") || containsCI(label, "core vid") || containsCI(label, "svi2 tfn")) {
                    cpu.coreVoltageV = r->Value;
                    cpu.hasVoltage = true;
                }
            }
        }

        if (bestTempPrio > 0) {
            cpu.tempC = bestTemp;
            cpu.hasTemp = true;
            cpu.tempSource = "HWiNFO SHM";
        }
    }

    if (hMutex) {
        ReleaseMutex(hMutex);
        CloseHandle(hMutex);
    }
    UnmapViewOfFile(view);
    CloseHandle(hMap);
    return foundAny;
}

void BareMetalSensors::tryConnectWmiLhm() {
    if (lhmSvc_) return;
    uint64_t now = GetTickCount64();
    if (lastLhmRetryMs_ != 0 && (now - lastLhmRetryMs_) < 15000) return;
    lastLhmRetryMs_ = now;

    IWbemLocator* locator = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IWbemLocator, reinterpret_cast<void**>(&locator));
    if (FAILED(hr) || !locator) return;

    const wchar_t* namespaces[] = { L"ROOT\\LibreHardwareMonitor", L"ROOT\\OpenHardwareMonitor" };
    const char* names[] = { "LHM WMI", "OHM WMI" };

    for (int i = 0; i < 2; ++i) {
        BSTR ns = SysAllocString(namespaces[i]);
        IWbemServices* svc = nullptr;
        hr = locator->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc);
        SysFreeString(ns);
        if (SUCCEEDED(hr) && svc) {
            CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                              RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
            lhmSvc_ = svc;
            lhmNamespace_ = names[i];
            break;
        }
    }
    locator->Release();
}

bool BareMetalSensors::sampleWmiLhm(CpuTelemetry& cpu) {
    if (!lhmSvc_) tryConnectWmiLhm();
    if (!lhmSvc_) return false;

    BSTR lang = SysAllocString(L"WQL");
    BSTR query = SysAllocString(
        L"SELECT Name, SensorType, Value, Identifier FROM Sensor "
        L"WHERE SensorType='Temperature' OR SensorType='Power' OR SensorType='Voltage'");
    IEnumWbemClassObject* enumerator = nullptr;
    HRESULT hr = lhmSvc_->ExecQuery(lang, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                    nullptr, &enumerator);
    SysFreeString(lang);
    SysFreeString(query);

    if (FAILED(hr) || !enumerator) {
        lhmSvc_->Release();
        lhmSvc_ = nullptr;
        return false;
    }

    int bestTempPrio = 0;
    double bestTemp = 0.0;
    bool anyCpuSensor = false;

    IWbemClassObject* obj = nullptr;
    ULONG returned = 0;
    while (enumerator->Next(100, 1, &obj, &returned) == S_OK && returned > 0) {
        VARIANT vId, vName, vType, vVal;
        VariantInit(&vId); VariantInit(&vName); VariantInit(&vType); VariantInit(&vVal);
        obj->Get(L"Identifier", 0, &vId, nullptr, nullptr);
        obj->Get(L"Name", 0, &vName, nullptr, nullptr);
        obj->Get(L"SensorType", 0, &vType, nullptr, nullptr);
        obj->Get(L"Value", 0, &vVal, nullptr, nullptr);

        std::string id   = (vId.vt == VT_BSTR && vId.bstrVal) ? wideToUtf8(vId.bstrVal) : "";
        std::string name = (vName.vt == VT_BSTR && vName.bstrVal) ? wideToUtf8(vName.bstrVal) : "";
        std::string type = (vType.vt == VT_BSTR && vType.bstrVal) ? wideToUtf8(vType.bstrVal) : "";
        double val = 0.0;
        if (vVal.vt == VT_R4) val = vVal.fltVal;
        else if (vVal.vt == VT_R8) val = vVal.dblVal;

        if (containsCI(id, "cpu")) {
            anyCpuSensor = true;
            if (type == "Temperature" && val > 5.0 && val < 125.0) {
                int prio = 0;
                if (containsCI(name, "package") || containsCI(name, "tctl/tdie")) prio = 100;
                else if (containsCI(name, "core (tctl") || containsCI(name, "core max")) prio = 90;
                else if (containsCI(name, "core average")) prio = 80;
                else prio = 40;
                if (prio > bestTempPrio) {
                    bestTempPrio = prio;
                    bestTemp = val;
                }
            } else if (type == "Power" && !cpu.hasPower && val > 0.1 && val < 600.0) {
                if (containsCI(name, "package")) {
                    cpu.packagePowerW = val;
                    cpu.hasPower = true;
                    cpu.powerSource = lhmNamespace_;
                }
            } else if (type == "Voltage" && !cpu.hasVoltage && val > 0.3 && val < 2.2) {
                if (containsCI(name, "core")) {
                    cpu.coreVoltageV = val;
                    cpu.hasVoltage = true;
                }
            }
        }

        VariantClear(&vId); VariantClear(&vName); VariantClear(&vType); VariantClear(&vVal);
        obj->Release();
    }
    enumerator->Release();

    if (bestTempPrio > 0 && !cpu.hasTemp) {
        cpu.tempC = bestTemp;
        cpu.hasTemp = true;
        cpu.tempSource = lhmNamespace_;
    }
    return anyCpuSensor;
}

void BareMetalSensors::initAcpiPdh() {
    if (PdhOpenQueryW(nullptr, 0, &acpiQuery_) != ERROR_SUCCESS) {
        acpiQuery_ = nullptr;
        return;
    }
    if (PdhAddEnglishCounterW(acpiQuery_, L"\\Thermal Zone Information(*)\\Temperature", 0, &acpiTempCounter_) == ERROR_SUCCESS) {
        PdhCollectQueryData(acpiQuery_);
    } else {
        PdhCloseQuery(acpiQuery_);
        acpiQuery_ = nullptr;
    }
}

bool BareMetalSensors::sampleAcpiTemp(double& outTempC) {
    if (!acpiQuery_ || !acpiTempCounter_) return false;
    if (PdhCollectQueryData(acpiQuery_) != ERROR_SUCCESS) return false;

    DWORD bufSize = 0, itemCount = 0;
    PDH_STATUS st = PdhGetFormattedCounterArrayW(acpiTempCounter_, PDH_FMT_DOUBLE, &bufSize, &itemCount, nullptr);
    if (st != static_cast<PDH_STATUS>(PDH_MORE_DATA) || bufSize == 0) return false;

    std::vector<uint8_t> buf(bufSize);
    st = PdhGetFormattedCounterArrayW(acpiTempCounter_, PDH_FMT_DOUBLE, &bufSize, &itemCount,
                                      reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data()));
    if (st != ERROR_SUCCESS) return false;

    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
    double bestKelvin = 0.0;
    for (DWORD i = 0; i < itemCount; ++i) {
        if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
            items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
        double k = items[i].FmtValue.doubleValue;
        double c = k - 273.15;
        // Reject impossible/dummy hardcoded desktop BIOS ACPI zones (e.g. 290K = 16.85C)
        if (c < 23.0 || c > 120.0) continue;
        if (k > bestKelvin) bestKelvin = k;
    }

    if (bestKelvin <= 0.0) return false;

    // Detect hardcoded static ACPI dummy zones like 27.85C (301K) or 300K that never move
    if (prevAcpiKelvin_ > 0.0 && std::abs(bestKelvin - prevAcpiKelvin_) > 0.01) {
        acpiDynamicVerified_ = true;
        acpiStaticTicks_ = 0;
    } else {
        ++acpiStaticTicks_;
    }
    prevAcpiKelvin_ = bestKelvin;

    double c = bestKelvin - 273.15;
    // Accept immediately if above 32C (clearly real thermal reading) or dynamically varying
    if (c >= 32.0 || acpiDynamicVerified_ || acpiStaticTicks_ < 6) {
        outTempC = c;
        return true;
    }
    return false;
}

void BareMetalSensors::sample(CpuTelemetry& cpu, BareMetalStatus& status) {
    status.pawnIoDetected = pawnIoDetected_;

    // 1. HWiNFO Shared Memory v2 (richest bare-metal MSR/SMU sensors if active)
    bool hwinfoOk = sampleHWiNFO(cpu);
    status.hwinfoShmFound = hwinfoOk;

    // 2. LibreHardwareMonitor / OpenHardwareMonitor WMI (if running)
    bool lhmOk = sampleWmiLhm(cpu);
    status.lhmWmiFound = lhmOk;

    // 3. Windows Native EMI RAPL (zero-driver hardware CPU package power)
    if (!cpu.hasPower) {
        double emiW = 0.0;
        if (sampleEmiPower(emiW)) {
            cpu.packagePowerW = emiW;
            cpu.hasPower = true;
            cpu.powerSource = "EMI RAPL";
            status.emiRaplOk = true;
        }
    }

    // 4. Smart dummy-filtered ACPI Thermal Zone fallback (works natively on laptops & supported boards)
    if (!cpu.hasTemp) {
        double acpiC = 0.0;
        if (sampleAcpiTemp(acpiC)) {
            cpu.tempC = acpiC;
            cpu.hasTemp = true;
            cpu.tempSource = "ACPI Thermal";
        }
    }
}

} // namespace pm
