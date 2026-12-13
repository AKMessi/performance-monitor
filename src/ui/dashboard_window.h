#pragma once

#include "telemetry/telemetry_engine.h"
#include "app_config.h"
#include "ui/d2d_helpers.h"
#include "ui/overlay_window.h"
#include "ui/tray_icon.h"

#include <d2d1.h>
#include <dwrite.h>
#include <functional>
#include <vector>
#include <string>

namespace pm {

enum class DashboardTab : int {
    Overview = 0,
    CpuCores = 1,
    GpusHardware = 2,
    Processes = 3,
    HudOverlay = 4,
    Settings = 5
};

class DashboardWindow {
public:
    DashboardWindow(TelemetryEngine& engine, AppConfig& config);
    ~DashboardWindow();

    bool create(HINSTANCE hInst, int nCmdShow);
    int runMessageLoop();
    void switchTab(DashboardTab tab);
    bool captureToPng(const std::wstring& path);
    bool captureOverlayToPng(const std::wstring& path, const AppConfig& overrideCfg);

private:
    struct HitTarget {
        D2D1_RECT_F rect{};
        std::string id;
        std::function<void()> action;
    };

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handleMessage(UINT msg, WPARAM wp, LPARAM lp);

    bool createDeviceResources();
    void discardDeviceResources();

    void onPaint();
    void onTimer();
    void onClick(float x, float y);
    void onMouseMove(float x, float y);

    void drawHeader(float w, const TelemetrySnapshot& s);
    void drawOverviewTab(float w, float h, const TelemetrySnapshot& s);
    void drawCpuCoresTab(float w, float h, const TelemetrySnapshot& s);
    void drawGpusHardwareTab(float w, float h, const TelemetrySnapshot& s);
    void drawProcessesTab(float w, float h, const TelemetrySnapshot& s);
    void drawHudOverlayTab(float w, float h, const TelemetrySnapshot& s);
    void drawSettingsTab(float w, float h, const TelemetrySnapshot& s);
    void drawToast(float w, float h);

    void addHit(const D2D1_RECT_F& r, const std::string& id, std::function<void()> fn);
    bool isHovered(const std::string& id) const { return hoveredId_ == id; }
    void showToast(const std::wstring& msg);
    void applyOverlayState();
    void applyAlwaysOnTop();
    void registerHotkeys();
    void unregisterHotkeys();

    TelemetryEngine& engine_;
    AppConfig& config_;

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    HICON appIcon_ = nullptr;

    ID2D1Factory* d2dFactory_ = nullptr;
    IDWriteFactory* dwFactory_ = nullptr;
    ID2D1HwndRenderTarget* hwndRt_ = nullptr;
    ID2D1RenderTarget* rt_ = nullptr; // active render target (hwndRt_ or WIC for PNG capture)
    ID2D1SolidColorBrush* brush_ = nullptr;
    ID2D1StrokeStyle* roundStroke_ = nullptr;
    d2d::FontPack fonts_{};

    OverlayWindow overlay_;
    TrayIcon tray_;

    DashboardTab activeTab_ = DashboardTab::Overview;
    int procSortCol_ = 0; // 0=CPU, 1=RAM, 2=I/O
    TelemetrySnapshot latestSnap_{};

    std::vector<HitTarget> hitTargets_;
    std::string hoveredId_;
    float mouseX_ = -1.0f;
    float mouseY_ = -1.0f;

    std::wstring toastMsg_;
    uint64_t toastUntilMs_ = 0;
    float dpiScale_ = 1.0f;
    bool exiting_ = false;
};

} // namespace pm
