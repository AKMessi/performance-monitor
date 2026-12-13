#include "ui/tray_icon.h"
#include <cstring>
#include <cwchar>

namespace pm {

TrayIcon::~TrayIcon() {
    destroy();
}

bool TrayIcon::create(HWND ownerHwnd, HICON icon) {
    if (created_) return true;
    std::memset(&nid_, 0, sizeof(nid_));
    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = ownerHwnd;
    nid_.uID = 1;
    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid_.uCallbackMessage = WM_PULSEMON_TRAY;
    nid_.hIcon = icon;
    std::wcsncpy(nid_.szTip, L"PulseMon — Bare-Metal Performance Monitor", ARRAYSIZE(nid_.szTip) - 1);

    created_ = (Shell_NotifyIconW(NIM_ADD, &nid_) != FALSE);
    return created_;
}

void TrayIcon::destroy() {
    if (!created_) return;
    Shell_NotifyIconW(NIM_DELETE, &nid_);
    created_ = false;
}

void TrayIcon::updateTooltip(const std::wstring& tip) {
    if (!created_) return;
    nid_.uFlags = NIF_TIP;
    std::wcsncpy(nid_.szTip, tip.c_str(), ARRAYSIZE(nid_.szTip) - 1);
    nid_.szTip[ARRAYSIZE(nid_.szTip) - 1] = L'\0';
    Shell_NotifyIconW(NIM_MODIFY, &nid_);
}

void TrayIcon::showContextMenu(HWND ownerHwnd, bool overlayOn, bool benchOn, bool isAdmin) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, IDM_TRAY_SHOW, L"Open PulseMon Dashboard");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (overlayOn ? MF_CHECKED : 0), IDM_TRAY_OVERLAY,
                L"In-Game HUD Overlay\tCtrl+Shift+O");
    AppendMenuW(menu, MF_STRING, IDM_TRAY_OVERLAY_POS,
                L"Cycle HUD Corner / Mode\tCtrl+Shift+P");
    AppendMenuW(menu, MF_STRING | (benchOn ? MF_CHECKED : 0), IDM_TRAY_BENCHMARK,
                benchOn ? L"Stop Benchmark CSV\tCtrl+Shift+R" : L"Start Benchmark CSV\tCtrl+Shift+R");
    if (!isAdmin) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_TRAY_ELEVATE, L"Restart as Administrator (Full ETW FPS)");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"Exit PulseMon");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(ownerHwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, ownerHwnd, nullptr);
    PostMessageW(ownerHwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

bool TrayIcon::relaunchElevated(HWND parentHwnd) {
    wchar_t exePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) return false;

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.hwnd = parentHwnd;
    sei.lpVerb = L"runas";
    sei.lpFile = exePath;
    sei.lpParameters = L"--elevated";
    sei.nShow = SW_SHOWNORMAL;

    return ShellExecuteExW(&sei) != FALSE;
}

} // namespace pm
