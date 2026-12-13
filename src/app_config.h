#pragma once

#include <windows.h>
#include <shlobj.h>
#include <cstdint>
#include <string>
#include <fstream>
#include <sstream>

namespace pm {

enum class OverlayCorner : int {
    TopLeft = 0,
    TopRight = 1,
    BottomLeft = 2,
    BottomRight = 3
};

// Individual selectable HUD Overlay metrics bitmask
enum OverlayMetricFlag : uint32_t {
    HUD_FPS             = 1u << 0,   // Live FPS + Frametime ms
    HUD_FPS_LOWS        = 1u << 1,   // 1% Low / 0.1% Low FPS + P99
    HUD_FRAMETIME_GRAPH = 1u << 2,   // Live Frametime Oscilloscope
    HUD_GPU_LOAD_TEMP   = 1u << 3,   // GPU Usage % & Edge Temp
    HUD_GPU_HOTSPOT     = 1u << 4,   // GPU Junction / Hotspot Temp
    HUD_GPU_CLOCKS      = 1u << 5,   // GPU Core & Memory Clocks
    HUD_GPU_POWER_FAN   = 1u << 6,   // GPU Board Power (W), Voltage (mV), Fan RPM
    HUD_VRAM            = 1u << 7,   // Dedicated VRAM Used / Total GB
    HUD_CPU_LOAD_TEMP   = 1u << 8,   // CPU Usage % & Die/Package Temp
    HUD_CPU_CLOCKS      = 1u << 9,   // CPU Avg & Peak Boost Clock
    HUD_CPU_POWER       = 1u << 10,  // CPU Package Power (W)
    HUD_CPU_CORES       = 1u << 11,  // Mini Per-Core Live Bars
    HUD_RAM             = 1u << 12,  // System RAM Used / Total GB
    HUD_DISK            = 1u << 13,  // Storage Read / Write MB/s
    HUD_NETWORK         = 1u << 14,  // Network Mbps & Live Ping (ms)
    HUD_NPU             = 1u << 15,  // AI NPU Utilization & Memory (auto-shown if NPU present)

    HUD_PRESET_MINIMAL  = HUD_FPS | HUD_FPS_LOWS,
    HUD_PRESET_GAMING   = HUD_FPS | HUD_FPS_LOWS | HUD_FRAMETIME_GRAPH |
                          HUD_GPU_LOAD_TEMP | HUD_GPU_CLOCKS | HUD_VRAM |
                          HUD_CPU_LOAD_TEMP | HUD_CPU_CLOCKS | HUD_RAM | HUD_NPU,
    HUD_PRESET_THERMAL  = HUD_GPU_LOAD_TEMP | HUD_GPU_HOTSPOT | HUD_GPU_POWER_FAN |
                          HUD_CPU_LOAD_TEMP | HUD_CPU_POWER | HUD_CPU_CLOCKS,
    HUD_PRESET_ALL      = (1u << 16) - 1u
};

struct AppConfig {
    uint32_t pollIntervalMs = 500;
    bool useFahrenheit = false;
    bool overlayEnabled = false;
    int overlayCorner = 0;       // 0=TL, 1=TR, 2=BL, 3=BR
    bool overlayCompact = false;
    uint32_t overlayMetricsMask = HUD_PRESET_GAMING;
    uint8_t overlayAlpha = 238;  // 160..248 (crisp high contrast over bright game UI)
    bool overlayRtssSync = true; // Auto-sync to RTSS OSD if running (for legacy Exclusive Fullscreen)
    bool alwaysOnTop = false;
    bool minimizeToTray = true;
    int selectedGpu = -1;

    bool hasHudMetric(OverlayMetricFlag flag) const {
        return (overlayMetricsMask & static_cast<uint32_t>(flag)) != 0;
    }

    void toggleHudMetric(OverlayMetricFlag flag) {
        overlayMetricsMask ^= static_cast<uint32_t>(flag);
        // Never allow empty blank HUD; keep at least FPS if user unchecks everything
        if (overlayMetricsMask == 0) overlayMetricsMask = HUD_FPS;
    }

    static std::wstring getConfigPath() {
        wchar_t appData[MAX_PATH] = {};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appData))) {
            std::wstring dir = std::wstring(appData) + L"\\PulseMon";
            CreateDirectoryW(dir.c_str(), nullptr);
            return dir + L"\\config.ini";
        }
        return L"pulsemon.ini";
    }

    void load() {
        std::wstring path = getConfigPath();
        std::ifstream f(std::string(path.begin(), path.end()));
        if (!f.is_open()) return;
        std::string line;
        while (std::getline(f, line)) {
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            std::string v = line.substr(eq + 1);
            try {
                if (k == "pollIntervalMs") pollIntervalMs = static_cast<uint32_t>(std::stoul(v));
                else if (k == "useFahrenheit") useFahrenheit = (std::stoi(v) != 0);
                else if (k == "overlayEnabled") overlayEnabled = (std::stoi(v) != 0);
                else if (k == "overlayCorner") overlayCorner = std::stoi(v) & 3;
                else if (k == "overlayCompact") overlayCompact = (std::stoi(v) != 0);
                else if (k == "overlayMetricsMask") overlayMetricsMask = static_cast<uint32_t>(std::stoul(v)) & HUD_PRESET_ALL;
                else if (k == "overlayAlpha") overlayAlpha = static_cast<uint8_t>(std::stoi(v));
                else if (k == "overlayRtssSync") overlayRtssSync = (std::stoi(v) != 0);
                else if (k == "alwaysOnTop") alwaysOnTop = (std::stoi(v) != 0);
                else if (k == "minimizeToTray") minimizeToTray = (std::stoi(v) != 0);
                else if (k == "selectedGpu") selectedGpu = std::stoi(v);
            } catch (...) {}
        }
        if (pollIntervalMs < 200 || pollIntervalMs > 5000) pollIntervalMs = 500;
        if (overlayAlpha < 120) overlayAlpha = 238;
        if (overlayMetricsMask == 0) overlayMetricsMask = HUD_PRESET_GAMING;
    }

    void save() const {
        std::wstring path = getConfigPath();
        std::ofstream f(std::string(path.begin(), path.end()), std::ios::out | std::ios::trunc);
        if (!f.is_open()) return;
        f << "pollIntervalMs=" << pollIntervalMs << "\n"
          << "useFahrenheit=" << (useFahrenheit ? 1 : 0) << "\n"
          << "overlayEnabled=" << (overlayEnabled ? 1 : 0) << "\n"
          << "overlayCorner=" << overlayCorner << "\n"
          << "overlayCompact=" << (overlayCompact ? 1 : 0) << "\n"
          << "overlayMetricsMask=" << overlayMetricsMask << "\n"
          << "overlayAlpha=" << static_cast<int>(overlayAlpha) << "\n"
          << "overlayRtssSync=" << (overlayRtssSync ? 1 : 0) << "\n"
          << "alwaysOnTop=" << (alwaysOnTop ? 1 : 0) << "\n"
          << "minimizeToTray=" << (minimizeToTray ? 1 : 0) << "\n"
          << "selectedGpu=" << selectedGpu << "\n";
    }
};

} // namespace pm
