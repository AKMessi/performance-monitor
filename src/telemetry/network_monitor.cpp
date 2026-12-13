#include "telemetry/network_monitor.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <algorithm>
#include <cstring>

namespace pm {

NetworkMonitor::NetworkMonitor() {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    qpcFreq_ = (f.QuadPart > 0) ? f.QuadPart : 10000000LL;
}

NetworkMonitor::~NetworkMonitor() {
    stop();
}

void NetworkMonitor::init() {
    pingRunning_.store(true);
    pingThread_ = std::thread(&NetworkMonitor::pingWorker, this);
}

void NetworkMonitor::stop() {
    pingRunning_.store(false);
    if (pingThread_.joinable()) {
        pingThread_.join();
    }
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

    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR || !table) return;

    double totalRxBps = 0.0;
    double totalTxBps = 0.0;
    uint64_t totalRxBytes = 0;
    uint64_t totalTxBytes = 0;
    uint64_t totalErrors = 0;

    double bestScore = -1.0;
    std::string bestName;
    std::string bestMedia;
    uint64_t bestLink = 0;
    bool anyConnected = false;

    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& row = table->Table[i];
        if (row.InterfaceAndOperStatusFlags.FilterInterface) continue;
        if (!row.InterfaceAndOperStatusFlags.HardwareInterface) continue;
        if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK || row.Type == IF_TYPE_TUNNEL) continue;
        if (row.OperStatus != IfOperStatusUp) continue;

        anyConnected = true;
        uint64_t luid = row.InterfaceLuid.Value;
        uint64_t rx = row.InOctets;
        uint64_t tx = row.OutOctets;
        totalRxBytes += rx;
        totalTxBytes += tx;
        totalErrors += row.InErrors + row.OutErrors + row.InDiscards + row.OutDiscards;

        double adapterRxBps = 0.0;
        double adapterTxBps = 0.0;
        auto it = prevAdapters_.find(luid);
        if (it != prevAdapters_.end() && hasPrev_) {
            if (rx >= it->second.inOctets)  adapterRxBps = static_cast<double>(rx - it->second.inOctets) / dt;
            if (tx >= it->second.outOctets) adapterTxBps = static_cast<double>(tx - it->second.outOctets) / dt;
        }
        prevAdapters_[luid] = { rx, tx };

        totalRxBps += adapterRxBps;
        totalTxBps += adapterTxBps;

        // Pick primary active adapter (prefer one with traffic, else highest link speed)
        double score = (adapterRxBps + adapterTxBps) * 1000.0 + static_cast<double>(row.ReceiveLinkSpeed) * 1e-6;
        if (score > bestScore) {
            bestScore = score;
            bestName = trimCopy(wideToUtf8(row.Description));
            bestLink = std::max(row.ReceiveLinkSpeed, row.TransmitLinkSpeed);
            bestMedia = (row.Type == IF_TYPE_IEEE80211) ? "Wi-Fi" : "Ethernet";
        }
    }

    FreeMibTable(table);

    out.connected    = anyConnected;
    out.adapterName  = bestName.empty() ? "No Active Adapter" : bestName;
    out.mediaType    = bestMedia;
    out.linkSpeedBps = bestLink;
    out.downloadMBs  = totalRxBps / (1024.0 * 1024.0);
    out.uploadMBs    = totalTxBps / (1024.0 * 1024.0);
    out.downloadMbps = (totalRxBps * 8.0) / 1e6;
    out.uploadMbps   = (totalTxBps * 8.0) / 1e6;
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
