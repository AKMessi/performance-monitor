#include "telemetry/telemetry_engine.h"
#include "app_config.h"
#include "ui/dashboard_window.h"

#include <shellapi.h>
#include <objbase.h>
#include <cstdio>
#include <iostream>
#include <string>

namespace {

void attachConsoleIfAvailable() {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* fOut = nullptr;
        FILE* fErr = nullptr;
        freopen_s(&fOut, "CONOUT$", "w", stdout);
        freopen_s(&fErr, "CONOUT$", "w", stderr);
    }
}

int runSelfTestAndDump(bool verboseDump, const std::string& dumpJsonPath) {
    attachConsoleIfAvailable();

    pm::TelemetryEngine engine;
    engine.start(250);

    // Wait 2.4s so multiple delta/rate & PDH counter samples settle accurately
    Sleep(2400);
    pm::TelemetrySnapshot s = engine.getSnapshot();

    bool ok = true;
    if (s.hw.cpuBrand.empty() || s.hw.logicalCores == 0) ok = false;
    if (s.mem.totalPhysical == 0) ok = false;

    if (!dumpJsonPath.empty()) {
        if (!engine.exportSnapshotJson(dumpJsonPath)) {
            std::fprintf(stderr, "[PulseMon] Failed writing JSON dump to %s\n", dumpJsonPath.c_str());
            ok = false;
        }
    }

    if (verboseDump) {
        std::printf("=== PulseMon v%s Bare-Metal Telemetry Dump ===\n", PULSEMON_VERSION_STR);
        std::printf("OS:          %s (%s) | Admin: %s\n", s.hw.osName.c_str(), s.hw.osBuild.c_str(), s.hw.isAdmin ? "Yes" : "No");
        std::printf("CPU:         %s (%uC/%uT)\n", s.hw.cpuBrand.c_str(), s.hw.physicalCores, s.hw.logicalCores);
        std::printf("Motherboard: %s %s | BIOS: %s\n", s.hw.motherboardVendor.c_str(), s.hw.motherboardModel.c_str(), s.hw.biosVersion.c_str());
        std::printf("RAM Spec:    %s\n", s.hw.ramSummary.empty() ? "Unknown" : s.hw.ramSummary.c_str());
        std::printf("CPU Live:    Load=%.1f%% Utility=%.1f%% AvgClk=%.0fMHz MaxClk=%.0fMHz [%s]\n",
                    s.cpu.totalUsagePct, s.cpu.utilityPct, s.cpu.avgClockMhz, s.cpu.maxClockMhz, s.cpu.clockSource.c_str());
        std::printf("CPU Thermal: Temp=%s [%s] | Power=%s [%s]\n",
                    s.cpu.hasTemp ? (std::to_string(static_cast<int>(s.cpu.tempC)) + "C").c_str() : "N/A",
                    s.cpu.tempSource.c_str(),
                    s.cpu.hasPower ? (std::to_string(s.cpu.packagePowerW) + "W").c_str() : "N/A",
                    s.cpu.powerSource.c_str());
        for (const auto& c : s.cpu.cores) {
            std::printf("  Core %2u:   %5.1f%%  @ %4.0f MHz (K %.1f%% U %.1f%%)\n",
                        c.logicalIndex, c.usagePct, c.clockMhz, c.kernelPct, c.userPct);
        }
        std::printf("GPUs (%zu):\n", s.gpus.size());
        for (size_t i = 0; i < s.gpus.size(); ++i) {
            const auto& g = s.gpus[i];
            std::printf("  GPU %zu: %s [%s] | Load=%.1f%% | VRAM=%.0f/%.0fMB | Core=%.0fMHz Mem=%.0fMHz | Edge=%.0fC HS=%.0fC | Pwr=%.1fW | Fan=%.0fRPM\n",
                        i, g.name.c_str(), g.backendName.c_str(), g.usagePct,
                        static_cast<double>(g.vramDedicatedUsed) / (1024.0 * 1024.0),
                        static_cast<double>(g.vramDedicatedTotal) / (1024.0 * 1024.0),
                        g.hasCoreClock ? g.coreClockMhz : 0.0,
                        g.hasMemClock ? g.memClockMhz : 0.0,
                        g.hasTempEdge ? g.tempEdgeC : 0.0,
                        g.hasTempHotspot ? g.tempHotspotC : 0.0,
                        g.hasPower ? g.powerW : 0.0,
                        g.hasFanRpm ? g.fanRpm : 0.0);
        }
        if (s.npu.present) {
            std::printf("NPU:         %s [%s] | Load=%.1f%% | Mem=%.1fMB | Nodes=%u\n",
                        s.npu.name.c_str(), s.npu.backendName.c_str(), s.npu.usagePct,
                        static_cast<double>(s.npu.memUsedBytes) / (1024.0 * 1024.0), s.npu.nodeCount);
        } else {
            std::printf("NPU:         Not Present\n");
        }
        std::printf("Memory:      %.2f / %.2f GB (%.1f%%) | Commit %.2f / %.2f GB\n",
                    static_cast<double>(s.mem.usedPhysical) / (1024.0 * 1024.0 * 1024.0),
                    static_cast<double>(s.mem.totalPhysical) / (1024.0 * 1024.0 * 1024.0),
                    s.mem.usedPct,
                    static_cast<double>(s.mem.commitTotal) / (1024.0 * 1024.0 * 1024.0),
                    static_cast<double>(s.mem.commitLimit) / (1024.0 * 1024.0 * 1024.0));
        std::printf("Storage:     R=%.2f MB/s W=%.2f MB/s IOPS=%.0f | Disks=%zu\n",
                    s.storage.totalReadMBs, s.storage.totalWriteMBs, s.storage.totalIops, s.storage.disks.size());
        for (const auto& d : s.storage.disks) {
            std::printf("  Disk %u (%s %s): %s | Temp=%s\n",
                        d.diskIndex, d.busType.c_str(), d.letters.c_str(), d.model.c_str(),
                        d.hasTemp ? (std::to_string(static_cast<int>(d.tempC)) + "C").c_str() : "N/A");
        }
        std::printf("Network:     %s | Down=%.2fMbps Up=%.2fMbps | Ping=%s\n",
                    s.net.adapterName.c_str(), s.net.downloadMbps, s.net.uploadMbps,
                    s.net.hasPing ? (std::to_string(static_cast<int>(s.net.pingMs)) + "ms").c_str() : "N/A");
        std::printf("FPS Engine:  Source=%s | ETW=%s | Refresh=%.0fHz\n",
                    s.fps.source.c_str(), s.fps.etwRunning ? "ON" : "OFF", s.fps.displayRefreshHz);
        std::printf("Self Cost:   CPU=%.2f%% | RAM=%.1f MB\n",
                    s.selfCpuPct, static_cast<double>(s.selfWorkingSetBytes) / (1024.0 * 1024.0));
        std::fflush(stdout);
    }

    engine.stop();
    return ok ? 0 : 1;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    // Dynamically resolve PerMonitorV2 DPI awareness so PulseMon also runs on older Win10 1507/1607 & Server 2016
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        if (auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"))) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        } else {
            SetProcessDPIAware();
        }
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool selfTest = false;
    bool dumpText = false;
    bool elevatedLaunch = false;
    bool overlayOnly = false;
    std::string dumpJsonPath;
    std::wstring screenshotPrefix;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--self-test") {
            selfTest = true;
        } else if (arg == L"--dump") {
            selfTest = true;
            dumpText = true;
        } else if (arg == L"--dump-json" && i + 1 < argc) {
            selfTest = true;
            dumpJsonPath = pm::wideToUtf8(argv[++i]);
        } else if (arg == L"--screenshot" && i + 1 < argc) {
            screenshotPrefix = argv[++i];
        } else if (arg == L"--overlay") {
            overlayOnly = true;
        } else if (arg == L"--elevated") {
            elevatedLaunch = true;
        }
    }
    if (argv) LocalFree(argv);

    if (selfTest) {
        int rc = runSelfTestAndDump(dumpText, dumpJsonPath);
        CoUninitialize();
        return rc;
    }

    // Single-instance guard (skip briefly if relaunching elevated so old instance can close)
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\AKMessi_PulseMon_SingleInstance");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS && !elevatedLaunch && screenshotPrefix.empty()) {
        if (HWND existing = FindWindowW(L"PulseMonDashboardWindowClass", nullptr)) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        CloseHandle(hMutex);
        CoUninitialize();
        return 0;
    }

    pm::AppConfig config;
    config.load();
    if (overlayOnly) {
        config.overlayEnabled = true;
    }

    pm::TelemetryEngine engine;
    engine.start(config.pollIntervalMs);

    pm::DashboardWindow dashboard(engine, config);
    if (!dashboard.create(hInst, overlayOnly ? SW_HIDE : nCmdShow)) {
        engine.stop();
        if (hMutex) CloseHandle(hMutex);
        CoUninitialize();
        return 1;
    }

    int exitCode = 0;
    if (!screenshotPrefix.empty()) {
        // Automated visual verification mode: let telemetry settle, capture all main tabs, then exit
        auto pumpMs = [](DWORD ms) {
            uint64_t end = GetTickCount64() + ms;
            MSG m{};
            while (GetTickCount64() < end) {
                while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&m);
                    DispatchMessageW(&m);
                }
                Sleep(15);
            }
        };
        pumpMs(4500);
        dashboard.switchTab(pm::DashboardTab::Overview);
        pumpMs(150);
        dashboard.captureToPng(screenshotPrefix + L"_overview.png");

        dashboard.switchTab(pm::DashboardTab::CpuCores);
        pumpMs(100);
        dashboard.captureToPng(screenshotPrefix + L"_cpucores.png");

        dashboard.switchTab(pm::DashboardTab::GpusHardware);
        pumpMs(100);
        dashboard.captureToPng(screenshotPrefix + L"_gpus.png");

        dashboard.switchTab(pm::DashboardTab::Processes);
        pumpMs(100);
        dashboard.captureToPng(screenshotPrefix + L"_processes.png");

        dashboard.switchTab(pm::DashboardTab::HudOverlay);
        pumpMs(100);
        dashboard.captureToPng(screenshotPrefix + L"_hudtab.png");

        dashboard.switchTab(pm::DashboardTab::Settings);
        pumpMs(100);
        dashboard.captureToPng(screenshotPrefix + L"_settings.png");

        // Also capture actual standalone per-pixel alpha HUD overlay modes!
        pm::AppConfig hudFullCfg = config;
        hudFullCfg.overlayCompact = false;
        hudFullCfg.overlayMetricsMask = pm::HUD_PRESET_ALL;
        dashboard.captureOverlayToPng(screenshotPrefix + L"_hud_full.png", hudFullCfg);

        pm::AppConfig hudCompactCfg = config;
        hudCompactCfg.overlayCompact = true;
        hudCompactCfg.overlayMetricsMask = pm::HUD_PRESET_GAMING;
        dashboard.captureOverlayToPng(screenshotPrefix + L"_hud_compact.png", hudCompactCfg);
    } else {
        exitCode = dashboard.runMessageLoop();
    }

    engine.stop();
    if (hMutex) CloseHandle(hMutex);
    CoUninitialize();
    return exitCode;
}
