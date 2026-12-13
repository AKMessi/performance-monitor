#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include <array>
#include <deque>
#include <algorithm>
#include <cmath>

#ifndef PULSEMON_VERSION_STR
#define PULSEMON_VERSION_STR "1.0.5"
#endif

namespace pm {

constexpr size_t kHistoryLength = 120;      // 120 samples for sparklines (60s @ 500ms)
constexpr size_t kFrametimeGraphLen = 180;  // 180 recent frames for oscilloscope

template <typename T, size_t N>
struct RingBuffer {
    std::array<T, N> data{};
    size_t head = 0;
    size_t count = 0;

    void push(T val) {
        data[head] = val;
        head = (head + 1) % N;
        if (count < N) ++count;
    }

    void clear() {
        head = 0;
        count = 0;
    }

    size_t size() const { return count; }

    // Index 0 = oldest, count-1 = newest
    T at(size_t idx) const {
        if (count == 0 || idx >= count) return T{};
        size_t start = (count < N) ? 0 : head;
        return data[(start + idx) % N];
    }

    T latest() const {
        if (count == 0) return T{};
        return data[(head + N - 1) % N];
    }
};

struct MemoryDimmInfo {
    std::string deviceLocator;
    std::string manufacturer;
    std::string partNumber;
    std::string typeStr;        // DDR4, DDR5, LPDDR5, etc.
    uint64_t sizeBytes = 0;
    uint32_t speedMTs = 0;      // Configured speed in MT/s (e.g. 3200)
    uint32_t maxSpeedMTs = 0;   // Rated speed in MT/s
};

struct DisplayInfo {
    std::string name;
    uint32_t width = 0;
    uint32_t height = 0;
    double refreshHz = 60.0;
    uint32_t bitsPerPixel = 32;
    bool isPrimary = false;
};

struct HardwareIdentity {
    // CPUID + Topology
    std::string cpuVendor;          // AuthenticAMD / GenuineIntel
    std::string cpuBrand;           // Clean trimmed CPU model name
    uint32_t cpuFamily = 0;
    uint32_t cpuModel = 0;
    uint32_t cpuStepping = 0;
    uint32_t physicalCores = 0;
    uint32_t logicalCores = 0;
    uint32_t pCoreCount = 0;
    uint32_t eCoreCount = 0;
    bool isHybrid = false;
    uint32_t numaNodes = 1;
    uint32_t processorGroups = 1;
    uint32_t baseClockMhz = 0;
    uint32_t maxClockMhz = 0;
    uint32_t l1iCacheKB = 0;
    uint32_t l1dCacheKB = 0;
    uint32_t l2CacheKB = 0;
    uint32_t l3CacheKB = 0;
    std::string isaFlags;           // SSE4.2, AVX, AVX2, FMA3, AES-NI, AVX-512, SHA
    std::vector<uint8_t> coreEfficiencyClass; // per logical core (1=P-core on hybrid, 0=E-core)
    std::vector<uint16_t> logicalToPhysicalCore;

    // SMBIOS Firmware Table (RSMB)
    std::string biosVendor;
    std::string biosVersion;
    std::string biosDate;
    std::string motherboardVendor;
    std::string motherboardModel;
    std::string cpuSocket;
    std::vector<MemoryDimmInfo> dimms;
    std::string ramSummary;         // e.g., "16 GB DDR4 @ 3200 MT/s (2x8 GB)"

    // OS & Displays
    std::string osName;
    std::string osBuild;
    std::vector<DisplayInfo> displays;
    double primaryRefreshHz = 60.0;

    bool isAdmin = false;
};

struct CoreTelemetry {
    uint32_t logicalIndex = 0;
    uint32_t physicalCore = 0;
    uint8_t efficiencyClass = 0; // >0 = P-core on hybrid Intel
    double usagePct = 0.0;       // 0..100 active %
    double utilityPct = 0.0;     // Frequency-scaled % Processor Utility
    double kernelPct = 0.0;
    double userPct = 0.0;
    double dpcPct = 0.0;
    double clockMhz = 0.0;       // True live APERF/MPERF MHz
    double baseMhz = 0.0;
    double tempC = 0.0;          // Per-core temp if available
    bool hasTemp = false;
};

struct CpuTelemetry {
    double totalUsagePct = 0.0;
    double utilityPct = 0.0;     // Task Manager frequency-scaled utilization
    double userPct = 0.0;
    double kernelPct = 0.0;
    double dpcPct = 0.0;
    double interruptPct = 0.0;

    double avgClockMhz = 0.0;
    double maxClockMhz = 0.0;
    double minClockMhz = 0.0;
    double baseClockMhz = 0.0;
    double perfLimitPct = 100.0;
    bool isThrottling = false;
    std::string clockSource;     // "APERF/MPERF Kernel" / "PowerProf"

    double tempC = 0.0;
    bool hasTemp = false;
    std::string tempSource;      // "HWiNFO SHM" / "LHM WMI" / "APU Die (ADLX/ADL)" / "ACPI" / "Unavailable"

    double packagePowerW = 0.0;
    bool hasPower = false;
    std::string powerSource;     // "EMI RAPL" / "HWiNFO SHM" / "LHM WMI"

    double coreVoltageV = 0.0;
    bool hasVoltage = false;

    double interruptsPerSec = 0.0;
    double contextSwitchesPerSec = 0.0;
    double sysCallsPerSec = 0.0;
    uint32_t processCount = 0;
    uint32_t threadCount = 0;
    uint32_t handleCount = 0;

    std::vector<CoreTelemetry> cores;
};

struct GpuTelemetry {
    uint32_t index = 0;
    std::string name;
    std::string vendor;          // "AMD", "NVIDIA", "Intel", "Unknown"
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint64_t luid = 0;
    int pciBus = -1;
    int pciDevice = -1;
    int pciFunction = -1;
    bool isDiscrete = false;
    bool isUnifiedMemory = false; // UMA iGPU (e.g. Snapdragon Adreno, Intel UHD/Iris) using shared system RAM
    bool isPrimary = false;
    std::string driverVersion;
    std::string backendName;     // "NVML", "AMD ADL2 PMLog", "Intel IGCL", "WDDM/DXGI"

    double usagePct = 0.0;       // Overall / 3D Graphics utilization
    double engine3dPct = 0.0;
    double engineCopyPct = 0.0;
    double engineDecodePct = 0.0;
    double engineEncodePct = 0.0;
    double engineComputePct = 0.0;
    double memControllerPct = 0.0;

    uint64_t vramDedicatedTotal = 0;
    uint64_t vramDedicatedUsed = 0;
    uint64_t vramDedicatedBudget = 0;
    uint64_t vramSharedTotal = 0;
    uint64_t vramSharedUsed = 0;
    double vramUsedPct = 0.0;

    uint64_t effectiveVramUsed() const {
        return isUnifiedMemory ? (vramDedicatedUsed + vramSharedUsed) : vramDedicatedUsed;
    }
    uint64_t effectiveVramTotal() const {
        return isUnifiedMemory ? (vramDedicatedTotal + vramSharedTotal) : vramDedicatedTotal;
    }

    double coreClockMhz = 0.0;
    bool hasCoreClock = false;
    double memClockMhz = 0.0;
    bool hasMemClock = false;

    double tempEdgeC = 0.0;
    bool hasTempEdge = false;
    double tempHotspotC = 0.0;
    bool hasTempHotspot = false;
    double tempMemC = 0.0;
    bool hasTempMem = false;

    double powerW = 0.0;
    double powerLimitW = 0.0;
    bool hasPower = false;

    double voltageMv = 0.0;
    bool hasVoltage = false;

    double fanRpm = 0.0;
    bool hasFanRpm = false;
    double fanPct = 0.0;
    bool hasFanPct = false;

    uint32_t pcieGen = 0;
    uint32_t pcieWidth = 0;
    std::string pState;
    std::string throttleReason;  // "None", "Thermal", "Power", "Voltage"
};

struct NpuTelemetry {
    bool present = false;
    std::string name;            // e.g. "Qualcomm(R) Hexagon(TM) NPU", "Intel(R) AI Boost", "AMD IPU"
    std::string vendor;          // "Qualcomm", "Intel", "AMD", etc.
    uint32_t vendorId = 0;
    uint32_t deviceId = 0;
    uint64_t luid = 0;
    std::string driverVersion;
    std::string backendName;     // "DXCore MCDM", "ComputeAccelerator"
    uint32_t nodeCount = 0;
    uint32_t segmentCount = 0;
    double usagePct = 0.0;       // 0..100% live NPU utilization
    uint64_t memUsedBytes = 0;   // Live NPU resident/shared memory used
    uint64_t memTotalBytes = 0;  // NPU memory budget
    double memUsedPct = 0.0;
};

struct FpsTelemetry {
    bool active = false;
    bool etwRunning = false;
    bool etwAccessDenied = false;
    std::string source;          // "ETW DxgKrnl/DXGI", "RTSS SHM", "DWM (Elevate for Game FPS)"
    std::string processName;     // Active tracked game / 3D app
    uint32_t processId = 0;
    std::string graphicsApi;     // "DXGI / D3D11-12", "D3D9", "DxgKrnl (VK/GL/DX)", "RTSS"

    double fps = 0.0;
    double fpsInstant = 0.0;
    double frametimeMs = 0.0;
    double frametimeAvgMs = 0.0;
    double fps1PctLow = 0.0;
    double fps01PctLow = 0.0;
    double frametimeP99Ms = 0.0;
    double frametimeJitterMs = 0.0;
    uint32_t stutterCount = 0;
    uint64_t totalFrames = 0;
    double displayRefreshHz = 60.0;

    bool benchmarkRecording = false;
    double benchmarkElapsedSec = 0.0;
    uint64_t benchmarkFrames = 0;
    std::string lastBenchmarkPath;

    std::vector<float> recentFrametimesMs; // up to kFrametimeGraphLen
};

struct MemoryTelemetry {
    uint64_t totalPhysical = 0;
    uint64_t usedPhysical = 0;
    uint64_t availablePhysical = 0;
    double usedPct = 0.0;

    uint64_t commitTotal = 0;
    uint64_t commitLimit = 0;
    double commitPct = 0.0;

    uint64_t standbyCached = 0;
    uint64_t kernelPagedPool = 0;
    uint64_t kernelNonPagedPool = 0;

    double pageFaultsPerSec = 0.0;
    double hardFaultsPerSec = 0.0;
};

struct DiskInfo {
    uint32_t diskIndex = 0;
    std::string model;
    std::string busType;         // "NVMe", "SATA", "USB", "SAS"
    std::string letters;         // e.g. "C:"
    uint64_t capacityBytes = 0;
    double readMBs = 0.0;
    double writeMBs = 0.0;
    double activePct = 0.0;
    double iops = 0.0;
    double latencyMs = 0.0;
    double queueDepth = 0.0;
    double tempC = 0.0;
    bool hasTemp = false;
};

struct StorageTelemetry {
    double totalReadMBs = 0.0;
    double totalWriteMBs = 0.0;
    double totalIops = 0.0;
    double maxActivePct = 0.0;
    double avgLatencyMs = 0.0;
    std::vector<DiskInfo> disks;
};

struct NetworkTelemetry {
    std::string adapterName;
    std::string mediaType;       // "Ethernet", "Wi-Fi"
    uint64_t linkSpeedBps = 0;
    double downloadMbps = 0.0;
    double uploadMbps = 0.0;
    double downloadMBs = 0.0;
    double uploadMBs = 0.0;
    uint64_t totalRxBytes = 0;
    uint64_t totalTxBytes = 0;
    uint64_t packetErrors = 0;
    double pingMs = 0.0;
    bool hasPing = false;
    bool connected = false;
};

struct PowerTelemetry {
    std::string powerPlanName;
    bool onAC = true;
    bool hasBattery = false;
    int batteryPct = 100;
    int batteryLifeSec = -1;
    bool batterySaver = false;
    double batteryRateW = 0.0;   // Negative = discharging, Positive = charging
    bool hasBatteryRate = false;
    double batteryWearPct = 0.0;
    bool hasBatteryWear = false;
};

struct ProcessEntry {
    uint32_t pid = 0;
    std::string name;
    double cpuPct = 0.0;
    uint64_t workingSetBytes = 0;
    uint64_t privateBytes = 0;
    uint32_t threadCount = 0;
    double ioMBs = 0.0;
};

struct BareMetalStatus {
    bool isAdmin = false;
    bool cpuidOk = false;
    bool smbiosOk = false;
    bool ntapiOk = false;
    bool aperfMperfOk = false;
    bool etwFpsOk = false;
    bool rtssShmFound = false;
    bool emiRaplOk = false;
    bool hwinfoShmFound = false;
    bool lhmWmiFound = false;
    bool pawnIoDetected = false;
    bool npuDetected = false;
    std::string gpuBackends;
};

struct TelemetrySnapshot {
    uint64_t timestampMs = 0;
    uint64_t uptimeSec = 0;
    double selfCpuPct = 0.0;
    uint64_t selfWorkingSetBytes = 0;

    HardwareIdentity hw;
    BareMetalStatus status;
    CpuTelemetry cpu;
    std::vector<GpuTelemetry> gpus;
    int primaryGpuIndex = 0;
    NpuTelemetry npu;
    FpsTelemetry fps;
    MemoryTelemetry mem;
    StorageTelemetry storage;
    NetworkTelemetry net;
    PowerTelemetry power;
    std::vector<ProcessEntry> topProcesses;

    // Historical series for smooth graphs
    RingBuffer<float, kHistoryLength> cpuUsageHistory;
    RingBuffer<float, kHistoryLength> cpuClockHistory;
    RingBuffer<float, kHistoryLength> cpuTempHistory;
    RingBuffer<float, kHistoryLength> gpuUsageHistory;
    RingBuffer<float, kHistoryLength> gpuTempHistory;
    RingBuffer<float, kHistoryLength> vramUsedPctHistory;
    RingBuffer<float, kHistoryLength> npuUsageHistory;
    RingBuffer<float, kHistoryLength> memUsedPctHistory;
    RingBuffer<float, kHistoryLength> fpsHistory;
    RingBuffer<float, kHistoryLength> diskThroughputHistory;
    RingBuffer<float, kHistoryLength> netDownHistory;
    RingBuffer<float, kHistoryLength> netUpHistory;
};

inline std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

inline std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

inline std::string trimCopy(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) ++start;
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) --end;
    return s.substr(start, end - start);
}

} // namespace pm
