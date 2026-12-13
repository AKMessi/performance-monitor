#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <pdhmsg.h>
#include "telemetry/network_monitor.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <vector>

namespace pm {

namespace {

constexpr uint64_t kMaxValidLinkSpeed = 100000000000000ULL; // 100 Tbps sanity cap (rejects ~0ULL unknown)

std::string toLowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool isPseudoOrIgnoredName(const std::string& name) {
    std::string l = toLowerAscii(name);
    if (l.empty()) return true;
    static const char* kSkip[] = {
        "loopback", "isatap", "teredo", "6to4", "ip-https", "iphttps",
        "kernel debug", "wan miniport", "qos packet scheduler", "wfp ",
        "lightweight filter", "npcap", "virtual filter", "bluetooth device (personal area"
    };
    for (const char* s : kSkip) {
        if (l.find(s) != std::string::npos) return true;
    }
    return false;
}

bool isValidLinkSpeed(uint64_t bps) {
    return bps >= 100000ULL && bps < kMaxValidLinkSpeed;
}

} // namespace

NetworkMonitor::NetworkMonitor() {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    qpcFreq_ = (f.QuadPart > 0) ? f.QuadPart : 10000000LL;
}

NetworkMonitor::~NetworkMonitor() {
    stop();
    if (pdhQuery_) {
        PdhCloseQuery(pdhQuery_);
        pdhQuery_ = nullptr;
    }
}

void NetworkMonitor::init() {
    initPdh();
    pingRunning_.store(true);
    pingThread_ = std::thread(&NetworkMonitor::pingWorker, this);
}

void NetworkMonitor::stop() {
    pingRunning_.store(false);
    if (pingThread_.joinable()) {
        pingThread_.join();
    }
}

void NetworkMonitor::initPdh() {
    if (PdhOpenQueryW(nullptr, 0, &pdhQuery_) != ERROR_SUCCESS) {
        pdhQuery_ = nullptr;
        return;
    }

    // English non-localized counters used by Windows Task Manager / Resource Monitor.
    // Works reliably on Windows ARM64 (Qualcomm FastConnect WDI / NetAdapterCx / Parallels / Hyper-V / VPN)
    // even when NDIS LWF stacks cause GetIfTable2(MibIfTableNormal) counters to stall!
    bool ok1 = (PdhAddEnglishCounterW(pdhQuery_, L"\\Network Interface(*)\\Bytes Received/sec", 0, &cIfRx_) == ERROR_SUCCESS);
    bool ok2 = (PdhAddEnglishCounterW(pdhQuery_, L"\\Network Interface(*)\\Bytes Sent/sec", 0, &cIfTx_) == ERROR_SUCCESS);
    PdhAddEnglishCounterW(pdhQuery_, L"\\Network Interface(*)\\Current Bandwidth", 0, &cIfBw_);

    bool ok3 = (PdhAddEnglishCounterW(pdhQuery_, L"\\Network Adapter(*)\\Bytes Received/sec", 0, &cAdpRx_) == ERROR_SUCCESS);
    bool ok4 = (PdhAddEnglishCounterW(pdhQuery_, L"\\Network Adapter(*)\\Bytes Sent/sec", 0, &cAdpTx_) == ERROR_SUCCESS);

    if (ok1 || ok2 || ok3 || ok4) {
        PdhCollectQueryData(pdhQuery_);
        pdhReady_ = true;
    } else {
        PdhCloseQuery(pdhQuery_);
        pdhQuery_ = nullptr;
    }
}

void NetworkMonitor::samplePdh(double& outRxBps, double& outTxBps, uint64_t& outBandwidthBps, std::string& outAdapterName) {
    outRxBps = 0.0;
    outTxBps = 0.0;
    outBandwidthBps = 0;
    outAdapterName.clear();

    if (!pdhReady_ || !pdhQuery_) return;
    if (PdhCollectQueryData(pdhQuery_) != ERROR_SUCCESS) return;

    struct PdhNic {
        double rxBps = 0.0;
        double txBps = 0.0;
        uint64_t bwBps = 0;
    };

    auto readCounterMap = [](PDH_HCOUNTER counter, std::map<std::string, PdhNic>& map, int field) {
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
            std::string name = trimCopy(wideToUtf8(items[i].szName));
            if (isPseudoOrIgnoredName(name)) continue;
            double v = std::max(0.0, items[i].FmtValue.doubleValue);
            auto& entry = map[name];
            if (field == 0) entry.rxBps = std::max(entry.rxBps, v);
            else if (field == 1) entry.txBps = std::max(entry.txBps, v);
            else if (field == 2) {
                uint64_t bw = static_cast<uint64_t>(v);
                if (isValidLinkSpeed(bw)) entry.bwBps = std::max(entry.bwBps, bw);
            }
        }
    };

    // 1. Primary: \Network Interface(*)
    std::map<std::string, PdhNic> ifMap;
    readCounterMap(cIfRx_, ifMap, 0);
    readCounterMap(cIfTx_, ifMap, 1);
    readCounterMap(cIfBw_, ifMap, 2);

    // 2. Fallback/supplement: \Network Adapter(*) (catches ARM64 NetAdapterCx / WDI / virtual adapters)
    std::map<std::string, PdhNic> adpMap;
    readCounterMap(cAdpRx_, adpMap, 0);
    readCounterMap(cAdpTx_, adpMap, 1);

    // Pick single highest-throughput active interface across both PDH providers (prevents double-counting VPN+Wi-Fi)
    double bestTotal = -1.0;
    auto pickBest = [&](const std::map<std::string, PdhNic>& m) {
        for (const auto& kv : m) {
            double tot = kv.second.rxBps + kv.second.txBps;
            double score = tot * 1000.0 + static_cast<double>(kv.second.bwBps) * 1e-6;
            if (score > bestTotal) {
                bestTotal = score;
                outRxBps = kv.second.rxBps;
                outTxBps = kv.second.txBps;
                if (kv.second.bwBps > 0) outBandwidthBps = kv.second.bwBps;
                outAdapterName = kv.first;
            }
        }
    };
    pickBest(ifMap);
    pickBest(adpMap);
}

void NetworkMonitor::pingWorker() {
    HANDLE hIcmp = IcmpCreateFile();
    if (hIcmp == INVALID_HANDLE_VALUE) return;

    // 1.1.1.1 in network byte order (0x01010101)
    IPAddr target = 0x01010101;
    char sendData[16] = "PulseMonPing";
    uint8_t replyBuf[sizeof(ICMP_ECHO_REPLY) + 64] = {};

    while (pingRunning_.load()) {
        DWORD ret = IcmpSendEcho(hIcmp, target, sendData, sizeof(sendData), nullptr,
                                 replyBuf, sizeof(replyBuf), 1000);
        if (ret > 0) {
            auto* reply = reinterpret_cast<const ICMP_ECHO_REPLY*>(replyBuf);
            if (reply->Status == IP_SUCCESS) {
                lastPingMs_.store(static_cast<double>(reply->RoundTripTime));
            } else {
                lastPingMs_.store(-1.0);
            }
        } else {
            lastPingMs_.store(-1.0);
        }

        // Sleep 2.5 seconds in small chunks for fast clean shutdown
        for (int i = 0; i < 25 && pingRunning_.load(); ++i) {
            Sleep(100);
        }
    }

    IcmpCloseHandle(hIcmp);
}

void NetworkMonitor::sample(NetworkTelemetry& out) {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    double dt = hasPrev_ ? static_cast<double>(now.QuadPart - prevQpc_) / static_cast<double>(qpcFreq_) : 0.5;
    if (dt < 0.05) dt = 0.05;

    // 1. Ask Windows IP routing table directly for the active internet-facing interface index
    DWORD bestRouteIfIndex = 0;
    bool hasBestRoute = (GetBestInterface(0x01010101 /*1.1.1.1*/, &bestRouteIfIndex) == NO_ERROR && bestRouteIfIndex != 0);

    // 2. Query BOTH MibIfTableNormal (top of stack) AND MibIfTableRaw (miniport hardware level).
    // On Windows ARM64 Qualcomm FastConnect / NetAdapterCx Wi-Fi, NDIS LWF stacks can stall Normal
    // counters while Raw miniport counters and PDH reflect full live throughput!
    struct MergedIf {
        uint64_t luid = 0;
        ULONG ifIndex = 0;
        ULONG type = 0;
        bool isHardware = false;
        bool isBestRoute = false;
        std::string name;
        uint64_t linkSpeed = 0;
        uint64_t normalIn = 0, normalOut = 0;
        uint64_t rawIn = 0, rawOut = 0;
        bool hasNormal = false, hasRaw = false;
        uint64_t errors = 0;
    };

    std::map<uint64_t, MergedIf> activeIfs;

    auto ingestTable = [&](MIB_IF_TABLE_LEVEL level, bool isRaw) {
        PMIB_IF_TABLE2 table = nullptr;
        if (GetIfTable2Ex(level, &table) != NO_ERROR || !table) return;

        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const MIB_IF_ROW2& row = table->Table[i];
            if (row.InterfaceAndOperStatusFlags.FilterInterface) continue;
            if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            if (row.OperStatus != IfOperStatusUp) continue;

            const bool isRoute = (hasBestRoute && row.InterfaceIndex == bestRouteIfIndex);
            // Skip disconnected adapters or idle pseudo-tunnels unless it is the active default internet route
            if (!isRoute) {
                if (row.MediaConnectState == MediaConnectStateDisconnected) continue;
                if (row.Type == IF_TYPE_TUNNEL) continue;
            }

            std::string desc = trimCopy(wideToUtf8(row.Description));
            if (!isRoute && isPseudoOrIgnoredName(desc)) continue;

            uint64_t luid = row.InterfaceLuid.Value;
            auto& m = activeIfs[luid];
            m.luid = luid;
            m.ifIndex = row.InterfaceIndex;
            m.type = row.Type;
            m.isHardware = m.isHardware || (row.InterfaceAndOperStatusFlags.HardwareInterface != 0);
            m.isBestRoute = m.isBestRoute || isRoute;
            if (m.name.empty() || !desc.empty()) m.name = desc;

            uint64_t rxLink = isValidLinkSpeed(row.ReceiveLinkSpeed) ? row.ReceiveLinkSpeed : 0;
            uint64_t txLink = isValidLinkSpeed(row.TransmitLinkSpeed) ? row.TransmitLinkSpeed : 0;
            uint64_t link = std::max(rxLink, txLink);
            if (link > m.linkSpeed) m.linkSpeed = link;

            if (isRaw) {
                m.rawIn = row.InOctets;
                m.rawOut = row.OutOctets;
                m.hasRaw = true;
            } else {
                m.normalIn = row.InOctets;
                m.normalOut = row.OutOctets;
                m.hasNormal = true;
            }
            m.errors = std::max(m.errors, row.InErrors + row.OutErrors + row.InDiscards + row.OutDiscards);
        }

        FreeMibTable(table);
    };

    ingestTable(MibIfTableNormal, false);
    ingestTable(MibIfTableRaw, true);

    double bestMibRxBps = 0.0;
    double bestMibTxBps = 0.0;
    double bestScore = -1.0;
    std::string bestName;
    std::string bestMedia;
    uint64_t bestLink = 0;
    uint64_t totalRxBytes = 0;
    uint64_t totalTxBytes = 0;
    uint64_t totalErrors = 0;
    bool anyConnected = !activeIfs.empty();

    for (const auto& kv : activeIfs) {
        const auto& m = kv.second;
        auto& prev = prevAdapters_[m.luid];

        double normRxBps = 0.0, normTxBps = 0.0;
        double rawRxBps = 0.0, rawTxBps = 0.0;

        if (hasPrev_) {
            if (m.hasNormal && prev.hasNormal) {
                if (m.normalIn >= prev.normalIn)   normRxBps = static_cast<double>(m.normalIn - prev.normalIn) / dt;
                if (m.normalOut >= prev.normalOut) normTxBps = static_cast<double>(m.normalOut - prev.normalOut) / dt;
            }
            if (m.hasRaw && prev.hasRaw) {
                if (m.rawIn >= prev.rawIn)   rawRxBps = static_cast<double>(m.rawIn - prev.rawIn) / dt;
                if (m.rawOut >= prev.rawOut) rawTxBps = static_cast<double>(m.rawOut - prev.rawOut) / dt;
            }
        }

        if (m.hasNormal) { prev.normalIn = m.normalIn; prev.normalOut = m.normalOut; prev.hasNormal = true; }
        if (m.hasRaw)    { prev.rawIn = m.rawIn;       prev.rawOut = m.rawOut;       prev.hasRaw = true; }

        double ifRxBps = std::max(normRxBps, rawRxBps);
        double ifTxBps = std::max(normTxBps, rawTxBps);

        totalRxBytes += std::max(m.normalIn, m.rawIn);
        totalTxBytes += std::max(m.normalOut, m.rawOut);
        totalErrors  += m.errors;

        // Rank adapters: live active throughput first, strong preference for default internet route & real Wi-Fi/Eth
        double score = (ifRxBps + ifTxBps) * 1000.0 +
                       (m.isBestRoute ? 50000.0 : 0.0) +
                       (m.isHardware ? 1000.0 : 0.0) +
                       static_cast<double>(m.linkSpeed) * 1e-6;
        if (score > bestScore) {
            bestScore = score;
            bestMibRxBps = ifRxBps;
            bestMibTxBps = ifTxBps;
            bestName = m.name;
            bestLink = m.linkSpeed;
            bestMedia = (m.type == IF_TYPE_IEEE80211) ? "Wi-Fi" : "Ethernet";
        }
    }

    // 3. Cross-verify with PDH (\Network Interface & \Network Adapter — exact Task Manager counters!)
    double pdhRxBps = 0.0, pdhTxBps = 0.0;
    uint64_t pdhBwBps = 0;
    std::string pdhName;
    samplePdh(pdhRxBps, pdhTxBps, pdhBwBps, pdhName);

    // Fuse MIB + PDH without double-counting: take the higher accurate counter!
    double finalRxBps = std::max(bestMibRxBps, pdhRxBps);
    double finalTxBps = std::max(bestMibTxBps, pdhTxBps);

    if (bestLink == 0 && pdhBwBps > 0) bestLink = pdhBwBps;
    if ((bestName.empty() || (bestMibRxBps + bestMibTxBps < 2048.0 && pdhRxBps + pdhTxBps > 32768.0)) && !pdhName.empty()) {
        bestName = pdhName;
        anyConnected = true;
    }

    out.connected    = anyConnected;
    out.adapterName  = bestName.empty() ? "No Active Adapter" : bestName;
    out.mediaType    = bestMedia.empty() ? "Network" : bestMedia;
    out.linkSpeedBps = bestLink;
    out.downloadMBs  = finalRxBps / (1024.0 * 1024.0);
    out.uploadMBs    = finalTxBps / (1024.0 * 1024.0);
    out.downloadMbps = (finalRxBps * 8.0) / 1e6;
    out.uploadMbps   = (finalTxBps * 8.0) / 1e6;
    out.totalRxBytes = totalRxBytes;
    out.totalTxBytes = totalTxBytes;
    out.packetErrors = totalErrors;

    double ping = lastPingMs_.load();
    if (ping >= 0.0) {
        out.pingMs = ping;
        out.hasPing = true;
    } else {
        out.hasPing = false;
    }

    prevQpc_ = now.QuadPart;
    hasPrev_ = true;
}

} // namespace pm
