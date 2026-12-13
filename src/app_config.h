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

struct AppConfig {
    uint32_t pollIntervalMs = 500;
    bool useFahrenheit = false;
    bool overlayEnabled = false;
    int overlayCorner = 0;       // 0=TL, 1=TR, 2=BL, 3=BR
    bool overlayCompact = false;
    bool overlayShowGraph = true;
    uint8_t overlayAlpha = 225;
    bool alwaysOnTop = false;
    bool minimizeToTray = true;
    int selectedGpu = -1;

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
                else if (k == "overlayShowGraph") overlayShowGraph = (std::stoi(v) != 0);
                else if (k == "overlayAlpha") overlayAlpha = static_cast<uint8_t>(std::stoi(v));
                else if (k == "alwaysOnTop") alwaysOnTop = (std::stoi(v) != 0);
                else if (k == "minimizeToTray") minimizeToTray = (std::stoi(v) != 0);
                else if (k == "selectedGpu") selectedGpu = std::stoi(v);
            } catch (...) {}
        }
        if (pollIntervalMs < 200 || pollIntervalMs > 5000) pollIntervalMs = 500;
        if (overlayAlpha < 100) overlayAlpha = 225;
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
          << "overlayShowGraph=" << (overlayShowGraph ? 1 : 0) << "\n"
          << "overlayAlpha=" << static_cast<int>(overlayAlpha) << "\n"
          << "alwaysOnTop=" << (alwaysOnTop ? 1 : 0) << "\n"
          << "minimizeToTray=" << (minimizeToTray ? 1 : 0) << "\n"
          << "selectedGpu=" << selectedGpu << "\n";
    }
};

} // namespace pm
