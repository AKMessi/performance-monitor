#include "telemetry/storage_monitor.h"

#include <winioctl.h>
#if __has_include(<ntddstor.h>)
#include <ntddstor.h>
#endif
#include <pdhmsg.h>
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <map>

namespace pm {

namespace {

std::string busTypeToStr(STORAGE_BUS_TYPE t) {
    switch (t) {
        case BusTypeNvme:  return "NVMe";
        case BusTypeSata:  return "SATA";
        case BusTypeSas:   return "SAS";
        case BusTypeUsb:   return "USB";
        case BusTypeScsi:  return "SCSI";
        case BusTypeRAID:  return "RAID";
        case BusTypeSd:    return "SD";
        case BusTypeMmc:   return "eMMC";
        case BusTypeVirtual:
        case BusTypeFileBackedVirtual: return "Virtual";
        default:           return "Disk";
    }
}

// Parse leading disk index from PDH PhysicalDisk instance name, e.g., "0 C:" -> 0
bool parseDiskIndex(const wchar_t* name, uint32_t& outIdx, std::string& outLetters) {
    if (!name || !name[0] || name[0] == L'_') return false;
    wchar_t* end = nullptr;
    unsigned long idx = std::wcstoul(name, &end, 10);
    if (end == name) return false;
    outIdx = static_cast<uint32_t>(idx);
    if (*end == L' ') ++end;
    outLetters = trimCopy(wideToUtf8(end));
    return true;
}

} // namespace

StorageMonitor::StorageMonitor() = default;

StorageMonitor::~StorageMonitor() {
    if (pdhQuery_) {
        PdhCloseQuery(pdhQuery_);
        pdhQuery_ = nullptr;
    }
}

void StorageMonitor::init() {
    probePhysicalDisks();
    pollDiskTemperatures();

    if (PdhOpenQueryW(nullptr, 0, &pdhQuery_) == ERROR_SUCCESS) {
        bool ok1 = (PdhAddEnglishCounterW(pdhQuery_, L"\\PhysicalDisk(*)\\Disk Read Bytes/sec", 0, &cReadBps_) == ERROR_SUCCESS);
        bool ok2 = (PdhAddEnglishCounterW(pdhQuery_, L"\\PhysicalDisk(*)\\Disk Write Bytes/sec", 0, &cWriteBps_) == ERROR_SUCCESS);
        PdhAddEnglishCounterW(pdhQuery_, L"\\PhysicalDisk(*)\\% Disk Time", 0, &cActivePct_);
        PdhAddEnglishCounterW(pdhQuery_, L"\\PhysicalDisk(*)\\Disk Transfers/sec", 0, &cIops_);
        PdhAddEnglishCounterW(pdhQuery_, L"\\PhysicalDisk(*)\\Avg. Disk sec/Transfer", 0, &cLatency_);
        PdhAddEnglishCounterW(pdhQuery_, L"\\PhysicalDisk(*)\\Current Disk Queue Length", 0, &cQueue_);

        if (ok1 || ok2) {
            PdhCollectQueryData(pdhQuery_);
            pdhReady_ = true;
            pdhFirstCollect_ = false; // Initial baseline already collected above!
        } else {
            PdhCloseQuery(pdhQuery_);
            pdhQuery_ = nullptr;
        }
    }
}

void StorageMonitor::probePhysicalDisks() {
    disks_.clear();
    for (uint32_t i = 0; i < 16; ++i) {
        wchar_t path[64];
        std::swprintf(path, 64, L"\\\\.\\PhysicalDrive%u", i);
        // Zero-access handle works WITHOUT admin for IOCTL_STORAGE_QUERY_PROPERTY & IOCTL_DISK_GET_LENGTH_INFO!
        HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
        }

        DiskInfo d;
        d.diskIndex = i;
        d.model = "Disk " + std::to_string(i);
        d.busType = "Disk";

        // Query StorageDeviceProperty for exact model & bus type
        STORAGE_PROPERTY_QUERY q{};
        q.PropertyId = StorageDeviceProperty;
        q.QueryType = PropertyStandardQuery;
        std::vector<uint8_t> buf(4096, 0);
        DWORD bytesRet = 0;
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q),
                            buf.data(), static_cast<DWORD>(buf.size()), &bytesRet, nullptr) &&
            bytesRet >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
            auto* desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buf.data());
            d.busType = busTypeToStr(desc->BusType);
            std::string vendor, prod;
            if (desc->VendorIdOffset > 0 && desc->VendorIdOffset < bytesRet) {
                vendor = trimCopy(reinterpret_cast<const char*>(buf.data() + desc->VendorIdOffset));
            }
            if (desc->ProductIdOffset > 0 && desc->ProductIdOffset < bytesRet) {
                prod = trimCopy(reinterpret_cast<const char*>(buf.data() + desc->ProductIdOffset));
            }
            if (!prod.empty()) {
                d.model = (!vendor.empty() && prod.find(vendor) == std::string::npos) ? (vendor + " " + prod) : prod;
            }
        }

        // Capacity
        GET_LENGTH_INFORMATION lenInfo{};
        if (DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0,
                            &lenInfo, sizeof(lenInfo), &bytesRet, nullptr)) {
            d.capacityBytes = static_cast<uint64_t>(lenInfo.Length.QuadPart);
        }

        CloseHandle(h);
        disks_.push_back(std::move(d));
    }
}

void StorageMonitor::pollDiskTemperatures() {
    lastTempPollMs_ = GetTickCount64();
    for (auto& d : disks_) {
        wchar_t path[64];
        std::swprintf(path, 64, L"\\\\.\\PhysicalDrive%u", d.diskIndex);
        HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;
        }

        STORAGE_PROPERTY_QUERY q{};
        q.PropertyId = StorageDeviceTemperatureProperty;
        q.QueryType = PropertyStandardQuery;
        std::vector<uint8_t> buf(1024, 0);
        DWORD bytesRet = 0;
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q),
                            buf.data(), static_cast<DWORD>(buf.size()), &bytesRet, nullptr) &&
            bytesRet >= sizeof(STORAGE_TEMPERATURE_DATA_DESCRIPTOR)) {
            auto* td = reinterpret_cast<const STORAGE_TEMPERATURE_DATA_DESCRIPTOR*>(buf.data());
            if (td->InfoCount > 0) {
                int16_t tempC = td->TemperatureInfo[0].Temperature;
                if (tempC > 0 && tempC < 120) {
                    d.tempC = static_cast<double>(tempC);
                    d.hasTemp = true;
                }
            }
        }
        CloseHandle(h);
    }
}

void StorageMonitor::sample(StorageTelemetry& out) {
    uint64_t now = GetTickCount64();
    if (now - lastTempPollMs_ >= 5000) {
        pollDiskTemperatures();
    }

    out.disks = disks_;
    for (auto& d : out.disks) {
        d.readMBs = 0.0;
        d.writeMBs = 0.0;
        d.activePct = 0.0;
        d.iops = 0.0;
        d.latencyMs = 0.0;
        d.queueDepth = 0.0;
    }

    if (!pdhReady_ || !pdhQuery_) return;
    if (PdhCollectQueryData(pdhQuery_) != ERROR_SUCCESS) return;
    if (pdhFirstCollect_) {
        pdhFirstCollect_ = false;
        return;
    }

    auto findDisk = [&](uint32_t idx, const std::string& letters) -> DiskInfo* {
        for (auto& d : out.disks) {
            if (d.diskIndex == idx) {
                if (!letters.empty() && d.letters.empty()) d.letters = letters;
                return &d;
            }
        }
        // Dynamically add if not probed (e.g., hot-plugged USB or non-admin disk)
        DiskInfo nd;
        nd.diskIndex = idx;
        nd.model = "PhysicalDisk " + std::to_string(idx);
        nd.letters = letters;
        nd.busType = "Disk";
        out.disks.push_back(std::move(nd));
        return &out.disks.back();
    };

    auto applyCounter = [&](PDH_HCOUNTER counter, auto fn) {
        if (!counter) return;
        DWORD sz = 0, cnt = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &sz, &cnt, nullptr);
        if (st != static_cast<PDH_STATUS>(PDH_MORE_DATA) || sz == 0) return;
        std::vector<uint8_t> buf(sz);
        st = PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &sz, &cnt,
                                          reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data()));
        if (st != ERROR_SUCCESS) return;
        auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
        for (DWORD i = 0; i < cnt; ++i) {
            if (items[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
            uint32_t idx = 0;
            std::string letters;
            if (parseDiskIndex(items[i].szName, idx, letters)) {
                if (auto* d = findDisk(idx, letters)) {
                    fn(*d, items[i].FmtValue.doubleValue);
                }
            }
        }
    };

    applyCounter(cReadBps_,   [](DiskInfo& d, double v) { d.readMBs    = std::max(0.0, v) / (1024.0 * 1024.0); });
    applyCounter(cWriteBps_,  [](DiskInfo& d, double v) { d.writeMBs   = std::max(0.0, v) / (1024.0 * 1024.0); });
    applyCounter(cActivePct_, [](DiskInfo& d, double v) { d.activePct  = std::clamp(v, 0.0, 100.0); });
    applyCounter(cIops_,      [](DiskInfo& d, double v) { d.iops       = std::max(0.0, v); });
    applyCounter(cLatency_,   [](DiskInfo& d, double v) { d.latencyMs  = std::max(0.0, v * 1000.0); });
    applyCounter(cQueue_,     [](DiskInfo& d, double v) { d.queueDepth = std::max(0.0, v); });

    double sumR = 0.0, sumW = 0.0, sumIops = 0.0, maxAct = 0.0, latSum = 0.0;
    int latCnt = 0;
    for (auto& d : out.disks) {
        // Non-admin fallback for physical drive capacity: sum mounted volume sizes from drive letters
        if (d.capacityBytes == 0 && !d.letters.empty()) {
            uint64_t volSum = 0;
            size_t pos = 0;
            while (pos < d.letters.size()) {
                size_t col = d.letters.find(':', pos);
                if (col == std::string::npos || col == 0) break;
                char drv = d.letters[col - 1];
                if ((drv >= 'A' && drv <= 'Z') || (drv >= 'a' && drv <= 'z')) {
                    wchar_t root[4] = { static_cast<wchar_t>(drv), L':', L'\\', L'\0' };
                    ULARGE_INTEGER totalBytes{};
                    if (GetDiskFreeSpaceExW(root, nullptr, &totalBytes, nullptr)) {
                        volSum += totalBytes.QuadPart;
                    }
                }
                pos = col + 1;
            }
            if (volSum > 0) d.capacityBytes = volSum;
        }
        sumR += d.readMBs;
        sumW += d.writeMBs;
        sumIops += d.iops;
        if (d.activePct > maxAct) maxAct = d.activePct;
        if (d.latencyMs > 0.0) { latSum += d.latencyMs; ++latCnt; }
    }
    out.totalReadMBs = sumR;
    out.totalWriteMBs = sumW;
    out.totalIops = sumIops;
    out.maxActivePct = maxAct;
    out.avgLatencyMs = (latCnt > 0) ? (latSum / latCnt) : 0.0;
}

} // namespace pm
