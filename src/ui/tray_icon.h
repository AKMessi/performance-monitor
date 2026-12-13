#pragma once

#include <windows.h>
#include <shellapi.h>
#include <string>

namespace pm {

constexpr UINT WM_PULSEMON_TRAY = WM_APP + 101;

constexpr UINT IDM_TRAY_SHOW         = 4001;
constexpr UINT IDM_TRAY_OVERLAY      = 4002;
constexpr UINT IDM_TRAY_OVERLAY_POS  = 4003;
constexpr UINT IDM_TRAY_BENCHMARK    = 4004;
constexpr UINT IDM_TRAY_ELEVATE      = 4005;
constexpr UINT IDM_TRAY_EXIT         = 4006;

constexpr int kHotkeyToggleOverlay   = 1;
constexpr int kHotkeyCycleOverlay    = 2;
constexpr int kHotkeyToggleBenchmark = 3;

class TrayIcon {
public:
    TrayIcon() = default;
    ~TrayIcon();

    bool create(HWND ownerHwnd, HICON icon);
    void destroy();
    void updateTooltip(const std::wstring& tip);
    void showContextMenu(HWND ownerHwnd, bool overlayOn, bool benchOn, bool isAdmin);

    static bool relaunchElevated(HWND parentHwnd);

private:
    NOTIFYICONDATAW nid_{};
    bool created_ = false;
};

} // namespace pm
