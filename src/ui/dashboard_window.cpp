#include "ui/dashboard_window.h"

#include <dwmapi.h>
#include <wincodec.h>
#include <shlobj.h>
#include <windowsx.h>
#include <cstdio>
#include <cmath>
#include <ctime>
#include <algorithm>
#include <sstream>
#include <iomanip>

namespace pm {

namespace {

const wchar_t* kDashboardClassName = L"PulseMonDashboardWindowClass";
constexpr UINT_PTR kUiTimerId = 1;
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;

template <size_t N>
std::vector<float> ringToVec(const RingBuffer<float, N>& rb) {
    std::vector<float> v;
    v.reserve(rb.size());
    for (size_t i = 0; i < rb.size(); ++i) v.push_back(rb.at(i));
    return v;
}

std::wstring fmtPct(double p) {
    wchar_t b[32];
    std::swprintf(b, 32, L"%.1f%%", p);
    return b;
}

std::wstring fmtPct0(double p) {
    wchar_t b[32];
    std::swprintf(b, 32, L"%.0f%%", p);
    return b;
}

std::string getDocsPath() {
    wchar_t p[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, p))) {
        return wideToUtf8(p);
    }
    return ".";
}

} // namespace

DashboardWindow::DashboardWindow(TelemetryEngine& engine, AppConfig& config)
    : engine_(engine), config_(config) {}

DashboardWindow::~DashboardWindow() {
    unregisterHotkeys();
    tray_.destroy();
    overlay_.destroy();
    discardDeviceResources();
    fonts_.release();
    if (roundStroke_) { roundStroke_->Release(); roundStroke_ = nullptr; }
    if (dwFactory_)   { dwFactory_->Release(); dwFactory_ = nullptr; }
    if (d2dFactory_)  { d2dFactory_->Release(); d2dFactory_ = nullptr; }
}

bool DashboardWindow::create(HINSTANCE hInst, int nCmdShow) {
    hInst_ = hInst;

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory_))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&dwFactory_)))) return false;

    D2D1_STROKE_STYLE_PROPERTIES ssp = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_SOLID, 0.0f);
    d2dFactory_->CreateStrokeStyle(ssp, nullptr, 0, &roundStroke_);
    fonts_.init(dwFactory_);

    appIcon_ = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    if (!appIcon_) appIcon_ = LoadIconW(nullptr, IDI_APPLICATION);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &DashboardWindow::wndProc;
    wc.hInstance = hInst;
    wc.hIcon = appIcon_;
    wc.hIconSm = appIcon_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(9, 12, 18));
    wc.lpszClassName = kDashboardClassName;
    RegisterClassExW(&wc);

    // Center window nicely at 1260x780 logical DIPs scaled by primary DPI
    HDC screenDc = GetDC(nullptr);
    int dpi = GetDeviceCaps(screenDc, LOGPIXELSX);
    ReleaseDC(nullptr, screenDc);
    dpiScale_ = (dpi > 0) ? (static_cast<float>(dpi) / 96.0f) : 1.0f;

    int winW = static_cast<int>(1260.0f * dpiScale_);
    int winH = static_cast<int>(790.0f * dpiScale_);
    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);
    if (winW > scrW - 40) winW = scrW - 40;
    if (winH > scrH - 60) winH = scrH - 60;
    int posX = std::max(10, (scrW - winW) / 2);
    int posY = std::max(10, (scrH - winH) / 2);

    hwnd_ = CreateWindowExW(
        0, kDashboardClassName, L"PulseMon — Bare-Metal Performance Monitor",
        WS_OVERLAPPEDWINDOW,
        posX, posY, winW, winH,
        nullptr, nullptr, hInst, this);
    if (!hwnd_) return false;

    // Native Windows 10 (1809+) / Windows 11 Dark Titlebar
    BOOL dark = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd_, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark)))) {
        DwmSetWindowAttribute(hwnd_, 19 /*Win10 1809-1909 fallback*/, &dark, sizeof(dark));
    }

    createDeviceResources();
    overlay_.create(hInst, d2dFactory_, dwFactory_);
    tray_.create(hwnd_, appIcon_);
    registerHotkeys();
    applyOverlayState();
    applyAlwaysOnTop();

    engine_.setSelectedGpu(config_.selectedGpu);
    latestSnap_ = engine_.getSnapshot();

    SetTimer(hwnd_, kUiTimerId, 250, nullptr);
    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);
    return true;
}

bool DashboardWindow::createDeviceResources() {
    if (hwndRt_) return true;
    if (!hwnd_ || !d2dFactory_) return false;

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    D2D1_SIZE_U sz = D2D1::SizeU(
        std::max<UINT32>(1, static_cast<UINT32>(rc.right - rc.left)),
        std::max<UINT32>(1, static_cast<UINT32>(rc.bottom - rc.top)));

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
    D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(hwnd_, sz);
    HRESULT hr = d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &hwndRt_);
    if (FAILED(hr) || !hwndRt_) return false;

    rt_ = hwndRt_;
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    rt_->CreateSolidColorBrush(theme::kTextPrimary, &brush_);
    return true;
}

void DashboardWindow::discardDeviceResources() {
    if (brush_)  { brush_->Release(); brush_ = nullptr; }
    if (hwndRt_) { hwndRt_->Release(); hwndRt_ = nullptr; }
    rt_ = nullptr;
}

void DashboardWindow::registerHotkeys() {
    if (!hwnd_) return;
    RegisterHotKey(hwnd_, kHotkeyToggleOverlay,   MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'O');
    RegisterHotKey(hwnd_, kHotkeyCycleOverlay,    MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'P');
    RegisterHotKey(hwnd_, kHotkeyToggleBenchmark, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, 'R');
}

void DashboardWindow::unregisterHotkeys() {
    if (!hwnd_) return;
    UnregisterHotKey(hwnd_, kHotkeyToggleOverlay);
    UnregisterHotKey(hwnd_, kHotkeyCycleOverlay);
    UnregisterHotKey(hwnd_, kHotkeyToggleBenchmark);
}

void DashboardWindow::applyOverlayState() {
    overlay_.setVisible(config_.overlayEnabled);
    if (config_.overlayEnabled) {
        overlay_.update(latestSnap_, config_);
    }
}

void DashboardWindow::applyAlwaysOnTop() {
    if (!hwnd_) return;
    SetWindowPos(hwnd_, config_.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST,
                 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void DashboardWindow::showToast(const std::wstring& msg) {
    toastMsg_ = msg;
    toastUntilMs_ = GetTickCount64() + 3200;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void DashboardWindow::switchTab(DashboardTab tab) {
    activeTab_ = tab;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void DashboardWindow::addHit(const D2D1_RECT_F& r, const std::string& id, std::function<void()> fn) {
    hitTargets_.push_back({ r, id, std::move(fn) });
}

LRESULT CALLBACK DashboardWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    DashboardWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = reinterpret_cast<DashboardWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<DashboardWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->handleMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT DashboardWindow::handleMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE: {
            if (hwndRt_) {
                UINT w = std::max<UINT>(1, LOWORD(lp));
                UINT h = std::max<UINT>(1, HIWORD(lp));
                hwndRt_->Resize(D2D1::SizeU(w, h));
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            mmi->ptMinTrackSize.x = static_cast<LONG>(940.0f * dpiScale_);
            mmi->ptMinTrackSize.y = static_cast<LONG>(620.0f * dpiScale_);
            return 0;
        }
        case WM_DPICHANGED: {
            UINT newDpi = HIWORD(wp);
            if (newDpi > 0) dpiScale_ = static_cast<float>(newDpi) / 96.0f;
            auto* suggested = reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_TIMER: {
            if (wp == kUiTimerId) onTimer();
            return 0;
        }
        case WM_PAINT: {
            onPaint();
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            float dipX = static_cast<float>(GET_X_LPARAM(lp)) / dpiScale_;
            float dipY = static_cast<float>(GET_Y_LPARAM(lp)) / dpiScale_;
            onMouseMove(dipX, dipY);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            float dipX = static_cast<float>(GET_X_LPARAM(lp)) / dpiScale_;
            float dipY = static_cast<float>(GET_Y_LPARAM(lp)) / dpiScale_;
            onClick(dipX, dipY);
            return 0;
        }
        case WM_HOTKEY: {
            if (wp == kHotkeyToggleOverlay) {
                config_.overlayEnabled = !config_.overlayEnabled;
                config_.save();
                applyOverlayState();
                showToast(config_.overlayEnabled ? L"In-Game HUD Overlay Enabled" : L"In-Game HUD Overlay Hidden");
            } else if (wp == kHotkeyCycleOverlay) {
                if (!config_.overlayCompact) {
                    config_.overlayCorner = (config_.overlayCorner + 1) & 3;
                    if (config_.overlayCorner == 0) config_.overlayCompact = true;
                } else {
                    config_.overlayCompact = false;
                    config_.overlayCorner = 0;
                }
                config_.save();
                applyOverlayState();
                showToast(config_.overlayCompact ? L"HUD Mode: Compact Strip" : L"HUD Corner Updated");
            } else if (wp == kHotkeyToggleBenchmark) {
                bool rec = engine_.toggleBenchmarkRecording();
                showToast(rec ? L"Benchmark CSV Recording Started" : L"Benchmark CSV Saved to Documents");
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        case WM_PULSEMON_TRAY: {
            if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
                ShowWindow(hwnd_, SW_RESTORE);
                SetForegroundWindow(hwnd_);
            } else if (lp == WM_RBUTTONUP) {
                tray_.showContextMenu(hwnd_, config_.overlayEnabled,
                                      latestSnap_.fps.benchmarkRecording, latestSnap_.hw.isAdmin);
            }
            return 0;
        }
        case WM_COMMAND: {
            switch (LOWORD(wp)) {
                case IDM_TRAY_SHOW:
                    ShowWindow(hwnd_, SW_RESTORE);
                    SetForegroundWindow(hwnd_);
                    break;
                case IDM_TRAY_OVERLAY:
                    config_.overlayEnabled = !config_.overlayEnabled;
                    config_.save();
                    applyOverlayState();
                    break;
                case IDM_TRAY_OVERLAY_POS:
                    config_.overlayCorner = (config_.overlayCorner + 1) & 3;
                    config_.save();
                    applyOverlayState();
                    break;
                case IDM_TRAY_BENCHMARK: {
                    bool rec = engine_.toggleBenchmarkRecording();
                    showToast(rec ? L"Benchmark CSV Recording Started" : L"Benchmark CSV Saved");
                    break;
                }
                case IDM_TRAY_ELEVATE:
                    if (TrayIcon::relaunchElevated(hwnd_)) {
                        exiting_ = true;
                        DestroyWindow(hwnd_);
                    }
                    break;
                case IDM_TRAY_EXIT:
                    exiting_ = true;
                    DestroyWindow(hwnd_);
                    break;
            }
            return 0;
        }
        case WM_CLOSE: {
            if (config_.minimizeToTray && !exiting_) {
                ShowWindow(hwnd_, SW_HIDE);
                return 0;
            }
            DestroyWindow(hwnd_);
            return 0;
        }
        case WM_DESTROY: {
            KillTimer(hwnd_, kUiTimerId);
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

void DashboardWindow::onTimer() {
    latestSnap_ = engine_.getSnapshot();

    // Update overlay if visible
    if (config_.overlayEnabled) {
        overlay_.update(latestSnap_, config_);
    }

    // Update tray tooltip
    wchar_t tip[128];
    double gpuPct = (latestSnap_.primaryGpuIndex >= 0 &&
                     latestSnap_.primaryGpuIndex < static_cast<int>(latestSnap_.gpus.size()))
                        ? latestSnap_.gpus[latestSnap_.primaryGpuIndex].usagePct
                        : 0.0;
    std::swprintf(tip, 128, L"PulseMon | CPU %.0f%% | GPU %.0f%% | RAM %.0f%%",
                  latestSnap_.cpu.totalUsagePct, gpuPct, latestSnap_.mem.usedPct);
    tray_.updateTooltip(tip);

    if (IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void DashboardWindow::onMouseMove(float x, float y) {
    mouseX_ = x;
    mouseY_ = y;
    std::string nextHover;
    for (const auto& ht : hitTargets_) {
        if (d2d::ptInRect(ht.rect, x, y)) {
            nextHover = ht.id;
            break;
        }
    }
    SetCursor(LoadCursorW(nullptr, nextHover.empty() ? IDC_ARROW : IDC_HAND));
    if (nextHover != hoveredId_) {
        hoveredId_ = nextHover;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void DashboardWindow::onClick(float x, float y) {
    for (const auto& ht : hitTargets_) {
        if (d2d::ptInRect(ht.rect, x, y)) {
            if (ht.action) ht.action();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }
}

void DashboardWindow::onPaint() {
    PAINTSTRUCT ps{};
    BeginPaint(hwnd_, &ps);

    if (!createDeviceResources()) {
        EndPaint(hwnd_, &ps);
        return;
    }

    D2D1_SIZE_F sz = rt_->GetSize();
    float w = sz.width;
    float h = sz.height;
    hitTargets_.clear();

    rt_->BeginDraw();
    rt_->Clear(theme::kBgCanvas);

    drawHeader(w, latestSnap_);

    switch (activeTab_) {
        case DashboardTab::Overview:     drawOverviewTab(w, h, latestSnap_); break;
        case DashboardTab::CpuCores:     drawCpuCoresTab(w, h, latestSnap_); break;
        case DashboardTab::GpusHardware: drawGpusHardwareTab(w, h, latestSnap_); break;
        case DashboardTab::Processes:    drawProcessesTab(w, h, latestSnap_); break;
        case DashboardTab::HudOverlay:   drawHudOverlayTab(w, h, latestSnap_); break;
        case DashboardTab::Settings:     drawSettingsTab(w, h, latestSnap_); break;
    }

    drawToast(w, h);

    HRESULT hr = rt_->EndDraw();
    if (hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        discardDeviceResources();
    }

    EndPaint(hwnd_, &ps);
}

void DashboardWindow::drawHeader(float w, const TelemetrySnapshot& s) {
    // Top bar background
    brush_->SetColor(theme::kBgHeader);
    rt_->FillRectangle(D2D1::RectF(0, 0, w, 54.0f), brush_);
    brush_->SetColor(theme::kBorder);
    rt_->DrawLine(D2D1::Point2F(0, 54.0f), D2D1::Point2F(w, 54.0f), brush_, 1.0f);

    // Brand mark + live pulse dot
    brush_->SetColor(theme::kAccentFps);
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(22.0f, 27.0f), 4.5f, 4.5f), brush_);
    D2D1_COLOR_F glow = theme::kAccentFps; glow.a = 0.25f;
    brush_->SetColor(glow);
    rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(22.0f, 27.0f), 8.5f, 8.5f), brush_);

    d2d::drawText(rt_, brush_, fonts_.brand, L"PULSEMON", D2D1::RectF(36.0f, 10.0f, 140.0f, 34.0f), theme::kTextPrimary);

    wchar_t selfBuf[64];
    std::swprintf(selfBuf, 64, L"v%hs · %.1f%% · %.0fMB", PULSEMON_VERSION_STR,
                  s.selfCpuPct, static_cast<double>(s.selfWorkingSetBytes) / (1024.0 * 1024.0));
    d2d::drawText(rt_, brush_, fonts_.monoTiny, selfBuf, D2D1::RectF(36.0f, 32.0f, 185.0f, 48.0f), theme::kTextMuted);

    // Navigation Tabs
    struct TabSpec { DashboardTab tab; const wchar_t* label; const char* id; float width; };
    const TabSpec tabs[] = {
        { DashboardTab::Overview,     L"Overview",        "tab_ov",   82.0f },
        { DashboardTab::CpuCores,     L"CPU & Cores",     "tab_cpu",  98.0f },
        { DashboardTab::GpusHardware, L"GPUs & HW",       "tab_gpu",  92.0f },
        { DashboardTab::Processes,    L"Processes",       "tab_prc",  86.0f },
        { DashboardTab::HudOverlay,   L"HUD Overlay",     "tab_hud", 104.0f },
        { DashboardTab::Settings,     L"Settings",        "tab_set",  78.0f }
    };

    float tx = 198.0f;
    for (const auto& t : tabs) {
        D2D1_RECT_F tr = D2D1::RectF(tx, 11.0f, tx + t.width, 43.0f);
        bool active = (activeTab_ == t.tab);
        bool hov = isHovered(t.id);
        D2D1_COLOR_F bg = active ? theme::rgba(0x182538) : (hov ? theme::kBgChipHover : theme::rgba(0x0D121B, 0.0f));
        D2D1_COLOR_F fg = active ? theme::kTextPrimary : (hov ? theme::kTextPrimary : theme::kTextSecondary);
        D2D1_COLOR_F bd = active ? theme::kAccentCpu : theme::rgba(0x000000, 0.0f);
        d2d::drawChip(rt_, brush_, fonts_.labelBold, tr, t.label, bg, fg, bd);
        if (active) {
            brush_->SetColor(theme::kAccentCpu);
            rt_->FillRectangle(D2D1::RectF(tr.left + 14.0f, 51.5f, tr.right - 14.0f, 54.0f), brush_);
        }
        DashboardTab targetTab = t.tab;
        addHit(tr, t.id, [this, targetTab]() { activeTab_ = targetTab; });
        tx += t.width + 6.0f;
    }

    // Right Action Chips
    float rx = w - 16.0f;

    // 1. HUD Overlay Toggle
    {
        float cw = 110.0f;
        D2D1_RECT_F cr = D2D1::RectF(rx - cw, 13.0f, rx, 41.0f);
        bool on = config_.overlayEnabled;
        D2D1_COLOR_F bg = on ? theme::rgba(0x0B3829) : (isHovered("btn_hud") ? theme::kBgChipHover : theme::kBgChip);
        D2D1_COLOR_F fg = on ? theme::kAccentFps : theme::kTextSecondary;
        D2D1_COLOR_F bd = on ? theme::kAccentFps : theme::kBorderBright;
        d2d::drawChip(rt_, brush_, fonts_.smallTxt, cr, on ? L"● HUD ON" : L"○ HUD OFF", bg, fg, bd);
        addHit(cr, "btn_hud", [this]() {
            config_.overlayEnabled = !config_.overlayEnabled;
            config_.save();
            applyOverlayState();
            showToast(config_.overlayEnabled ? L"In-Game HUD Overlay Enabled (Ctrl+Shift+O)" : L"In-Game HUD Overlay Hidden");
        });
        rx -= (cw + 8.0f);
    }

    // 2. Benchmark CSV Record Toggle
    {
        float cw = 112.0f;
        D2D1_RECT_F cr = D2D1::RectF(rx - cw, 13.0f, rx, 41.0f);
        bool rec = s.fps.benchmarkRecording;
        wchar_t lbl[32];
        if (rec) std::swprintf(lbl, 32, L"■ REC %.0fs", s.fps.benchmarkElapsedSec);
        else std::swprintf(lbl, 32, L"● Bench CSV");
        D2D1_COLOR_F bg = rec ? theme::rgba(0x45121A) : (isHovered("btn_bench") ? theme::kBgChipHover : theme::kBgChip);
        D2D1_COLOR_F fg = rec ? theme::kAccentDanger : theme::kTextSecondary;
        D2D1_COLOR_F bd = rec ? theme::kAccentDanger : theme::kBorderBright;
        d2d::drawChip(rt_, brush_, fonts_.smallTxt, cr, lbl, bg, fg, bd);
        addHit(cr, "btn_bench", [this]() {
            bool started = engine_.toggleBenchmarkRecording();
            showToast(started ? L"Benchmark CSV Logging Active..." : L"Benchmark CSV Saved to Documents");
        });
        rx -= (cw + 8.0f);
    }

    // 3. Elevate Button (only shown when ETW isn't active & not admin)
    if (!s.hw.isAdmin && !s.status.etwFpsOk && rx > tx + 115.0f) {
        float cw = 118.0f;
        D2D1_RECT_F cr = D2D1::RectF(rx - cw, 13.0f, rx, 41.0f);
        D2D1_COLOR_F bg = isHovered("btn_elev") ? theme::rgba(0x3B2B0E) : theme::rgba(0x281D0A);
        d2d::drawChip(rt_, brush_, fonts_.smallTxt, cr, L"⚡ Elevate ETW", bg, theme::kAccentWarn, theme::kAccentWarn);
        addHit(cr, "btn_elev", [this]() {
            if (TrayIcon::relaunchElevated(hwnd_)) {
                exiting_ = true;
                DestroyWindow(hwnd_);
            }
        });
    } else if ((s.hw.isAdmin || s.status.etwFpsOk) && rx > tx + 100.0f) {
        float cw = 104.0f;
        D2D1_RECT_F cr = D2D1::RectF(rx - cw, 13.0f, rx, 41.0f);
        d2d::drawChip(rt_, brush_, fonts_.tiny, cr,
                      s.hw.isAdmin ? L"★ BARE-METAL" : L"★ ETW ACTIVE",
                      theme::rgba(0x0D2C26), theme::kAccentFps, theme::rgba(0x10E88A, 0.5f));
    }
}

void DashboardWindow::drawOverviewTab(float w, float h, const TelemetrySnapshot& s) {
    const float pad = 16.0f;
    const float gap = 14.0f;
    float y = 64.0f;

    // Hardware Identity Banner Strip
    {
        D2D1_RECT_F br = D2D1::RectF(pad, y, w - pad, y + 32.0f);
        d2d::drawRoundedCard(rt_, brush_, br, 7.0f, theme::kBgCard, theme::kBorder);

        std::string gpuStr = (!s.gpus.empty() && s.primaryGpuIndex < static_cast<int>(s.gpus.size()))
            ? s.gpus[s.primaryGpuIndex].name : "No GPU";
        std::string banner = s.hw.cpuBrand + "   ·   " + gpuStr;
        if (s.npu.present) banner += "   ·   " + s.npu.name;
        if (!s.hw.ramSummary.empty()) banner += "   ·   " + s.hw.ramSummary;
        banner += "   ·   " + s.hw.osName + " (" + s.hw.osBuild + ")";

        d2d::drawText(rt_, brush_, fonts_.smallTxt, utf8ToWide(banner),
                      D2D1::RectF(br.left + 12.0f, br.top, br.right - 165.0f, br.bottom), theme::kTextSecondary);

        std::wstring planW = L"⚡ " + utf8ToWide(s.power.powerPlanName);
        d2d::drawText(rt_, brush_, fonts_.tiny, planW,
                      D2D1::RectF(br.right - 160.0f, br.top, br.right - 12.0f, br.bottom), theme::kAccentCpu, DWRITE_TEXT_ALIGNMENT_TRAILING);
        y += 42.0f;
    }

    float availH = std::max(400.0f, h - y - pad);
    float row1H = availH * 0.57f;
    float row2H = availH - row1H - gap;
    float colW = (w - pad * 2.0f - gap * 2.0f) / 3.0f;

    // ==================== ROW 1, COL 1: GAME FPS & FRAME PACING ====================
    {
        D2D1_RECT_F r = D2D1::RectF(pad, y, pad + colW, y + row1H);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentFps);

        d2d::drawText(rt_, brush_, fonts_.title, L"GAME FPS & FRAME PACING",
                      D2D1::RectF(r.left + 14.0f, r.top + 10.0f, r.right - 110.0f, r.top + 30.0f), theme::kTextPrimary);

        D2D1_RECT_F badgeR = D2D1::RectF(r.right - 120.0f, r.top + 10.0f, r.right - 12.0f, r.top + 28.0f);
        D2D1_COLOR_F bCol = s.fps.active ? theme::kAccentFps : (s.fps.etwRunning ? theme::kAccentCpu : theme::kAccentWarn);
        d2d::drawChip(rt_, brush_, fonts_.tiny, badgeR,
                      s.fps.active ? L"LIVE ETW" : (s.fps.etwRunning ? L"ETW READY" : L"NEEDS ADMIN"),
                      theme::rgba(0x111E2B), bCol, bCol);

        float cy = r.top + 38.0f;
        wchar_t buf[128];

        // Big Hero FPS Display
        if (s.fps.active) {
            std::swprintf(buf, 128, L"%.0f", s.fps.fps);
            d2d::drawText(rt_, brush_, fonts_.heroNum, buf, D2D1::RectF(r.left + 14.0f, cy, r.left + 102.0f, cy + 44.0f), theme::kAccentFps);
            d2d::drawText(rt_, brush_, fonts_.labelBold, L"FPS", D2D1::RectF(r.left + 98.0f, cy + 16.0f, r.left + 132.0f, cy + 38.0f), theme::kTextSecondary);

            std::swprintf(buf, 128, L"%.2f ms", s.fps.frametimeMs);
            d2d::drawText(rt_, brush_, fonts_.medNum, buf, D2D1::RectF(r.left + 132.0f, cy + 2.0f, r.right - 14.0f, cy + 24.0f), theme::kTextPrimary, DWRITE_TEXT_ALIGNMENT_TRAILING);
            d2d::drawText(rt_, brush_, fonts_.smallTxt, utf8ToWide(s.fps.processName),
                          D2D1::RectF(r.left + 132.0f, cy + 24.0f, r.right - 14.0f, cy + 42.0f), theme::kAccentFps, DWRITE_TEXT_ALIGNMENT_TRAILING);
        } else {
            d2d::drawText(rt_, brush_, fonts_.heroNum, L"--", D2D1::RectF(r.left + 14.0f, cy, r.left + 84.0f, cy + 44.0f), theme::kTextMuted);
            d2d::drawText(rt_, brush_, fonts_.labelBold, L"FPS", D2D1::RectF(r.left + 84.0f, cy + 16.0f, r.left + 120.0f, cy + 38.0f), theme::kTextMuted);
            std::swprintf(buf, 128, L"%.0f Hz Display", s.fps.displayRefreshHz);
            d2d::drawText(rt_, brush_, fonts_.medNum, buf, D2D1::RectF(r.left + 122.0f, cy + 2.0f, r.right - 14.0f, cy + 24.0f), theme::kTextPrimary, DWRITE_TEXT_ALIGNMENT_TRAILING);
            d2d::drawText(rt_, brush_, fonts_.smallTxt, utf8ToWide(s.fps.source),
                          D2D1::RectF(r.left + 122.0f, cy + 24.0f, r.right - 14.0f, cy + 42.0f), theme::kTextSecondary, DWRITE_TEXT_ALIGNMENT_TRAILING);
        }

        // 4 Stat Sub-Tiles (1% Low, 0.1% Low, P99 ms, Jitter/Stutters)
        cy += 54.0f;
        float tileW = (colW - 28.0f - 18.0f) / 4.0f;
        auto drawMiniStat = [&](int idx, const wchar_t* lbl, const std::wstring& val, const D2D1_COLOR_F& col) {
            float tx = r.left + 14.0f + idx * (tileW + 6.0f);
            D2D1_RECT_F tr = D2D1::RectF(tx, cy, tx + tileW, cy + 44.0f);
            d2d::drawRoundedCard(rt_, brush_, tr, 6.0f, theme::kBgCardAlt, theme::kBorder);
            d2d::drawText(rt_, brush_, fonts_.tiny, lbl, D2D1::RectF(tr.left + 6.0f, tr.top + 4.0f, tr.right - 4.0f, tr.top + 18.0f), theme::kTextMuted);
            d2d::drawText(rt_, brush_, fonts_.monoSmall, val, D2D1::RectF(tr.left + 6.0f, tr.top + 20.0f, tr.right - 4.0f, tr.bottom - 4.0f), col);
        };

        wchar_t s1[32], s2[32], s3[32], s4[32];
        if (s.fps.active) {
            std::swprintf(s1, 32, L"%.0f", s.fps.fps1PctLow);
            std::swprintf(s2, 32, L"%.0f", s.fps.fps01PctLow);
            std::swprintf(s3, 32, L"%.1fms", s.fps.frametimeP99Ms);
            std::swprintf(s4, 32, L"%u", s.fps.stutterCount);
        } else {
            std::swprintf(s1, 32, L"--");
            std::swprintf(s2, 32, L"--");
            std::swprintf(s3, 32, L"--");
            std::swprintf(s4, 32, L"0");
        }
        drawMiniStat(0, L"1% LOW", s1, theme::kAccentFps);
        drawMiniStat(1, L"0.1% LOW", s2, theme::kAccentCpu);
        drawMiniStat(2, L"P99 FT", s3, theme::kAccentMem);
        drawMiniStat(3, L"STUTTERS", s4, s.fps.stutterCount > 3 ? theme::kAccentDanger : theme::kTextPrimary);

        // Frametime Oscilloscope Graph
        cy += 54.0f;
        d2d::drawText(rt_, brush_, fonts_.tiny, L"LIVE FRAMETIME OSCILLOSCOPE (ms)",
                      D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 16.0f), theme::kTextMuted);
        D2D1_RECT_F gr = D2D1::RectF(r.left + 14.0f, cy + 18.0f, r.right - 14.0f, r.bottom - 14.0f);
        if (s.fps.active && s.fps.recentFrametimesMs.size() >= 2) {
            float avg = static_cast<float>(std::max(4.0, s.fps.frametimeAvgMs));
            d2d::drawSparkline(d2dFactory_, rt_, brush_, gr,
                               s.fps.recentFrametimesMs.data(), s.fps.recentFrametimesMs.size(),
                               0.0f, std::max(33.3f, avg * 2.5f), theme::kAccentFps, true, avg * 2.0f);
        } else {
            d2d::drawSparkline(d2dFactory_, rt_, brush_, gr, nullptr, 0, 0.0f, 33.3f, theme::kAccentFps, true);
            std::wstring hint = s.fps.etwRunning
                ? L"Launch any DirectX / Vulkan / OpenGL game to stream live frametimes"
                : L"Click '⚡ Elevate ETW' above for kernel-level DX9/11/12/Vulkan/GL FPS";
            d2d::drawText(rt_, brush_, fonts_.smallTxt, hint, gr, theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }

    // ==================== ROW 1, COL 2: CPU BARE-METAL ====================
    {
        float x = pad + colW + gap;
        D2D1_RECT_F r = D2D1::RectF(x, y, x + colW, y + row1H);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentCpu);

        d2d::drawText(rt_, brush_, fonts_.title, L"CPU TELEMETRY",
                      D2D1::RectF(r.left + 14.0f, r.top + 10.0f, r.right - 135.0f, r.top + 30.0f), theme::kTextPrimary);
        d2d::drawText(rt_, brush_, fonts_.tiny, utf8ToWide(s.cpu.clockSource),
                      D2D1::RectF(r.right - 145.0f, r.top + 10.0f, r.right - 14.0f, r.top + 28.0f), theme::kAccentCpu, DWRITE_TEXT_ALIGNMENT_TRAILING);

        // Arc Gauge on left + Key Metrics on right
        float gcx = r.left + 64.0f;
        float gcy = r.top + 86.0f;
        D2D1_COLOR_F cpuCol = theme::loadColor(s.cpu.totalUsagePct, theme::kAccentCpu);
        d2d::drawArcGauge(d2dFactory_, rt_, brush_, roundStroke_, gcx, gcy, 40.0f, 7.5f,
                          s.cpu.totalUsagePct, cpuCol, theme::rgba(0x1E2A3D));
        d2d::drawText(rt_, brush_, fonts_.bigNum, fmtPct0(s.cpu.totalUsagePct),
                      D2D1::RectF(gcx - 36.0f, gcy - 18.0f, gcx + 36.0f, gcy + 12.0f), theme::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        d2d::drawText(rt_, brush_, fonts_.tiny, L"LOAD",
                      D2D1::RectF(gcx - 30.0f, gcy + 12.0f, gcx + 30.0f, gcy + 28.0f), theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);

        float mx = r.left + 122.0f;
        float my = r.top + 40.0f;
        wchar_t buf[128];

        auto kv = [&](const wchar_t* k, const std::wstring& v, const D2D1_COLOR_F& vc) {
            d2d::drawText(rt_, brush_, fonts_.smallTxt, k, D2D1::RectF(mx, my, mx + 76.0f, my + 20.0f), theme::kTextSecondary);
            d2d::drawText(rt_, brush_, fonts_.monoSmall, v, D2D1::RectF(mx + 70.0f, my, r.right - 14.0f, my + 20.0f), vc, DWRITE_TEXT_ALIGNMENT_TRAILING);
            my += 21.0f;
        };

        std::swprintf(buf, 128, L"%.2f GHz (pk %.2f)", s.cpu.avgClockMhz / 1000.0, s.cpu.maxClockMhz / 1000.0);
        kv(L"Clock", buf, theme::kAccentCpu);

        if (s.cpu.hasTemp) {
            std::wstring tTxt = theme::fmtTemp(s.cpu.tempC, config_.useFahrenheit) + L" (" + utf8ToWide(s.cpu.tempSource) + L")";
            kv(L"Temp", tTxt, theme::thermalColor(s.cpu.tempC));
        } else {
            kv(L"Temp", L"N/A (Run HWiNFO/LHM)", theme::kTextMuted);
        }

        if (s.cpu.hasPower) {
            std::swprintf(buf, 128, L"%.1f W", s.cpu.packagePowerW);
            kv(L"Package", buf, theme::kAccentMem);
        } else {
            std::swprintf(buf, 128, L"%.1f%% (K %.1f%%)", s.cpu.utilityPct, s.cpu.kernelPct);
            kv(L"Utility", buf, theme::kTextPrimary);
        }

        std::swprintf(buf, 128, L"%uC / %uT · DPC %.1f%%", s.hw.physicalCores, s.hw.logicalCores, s.cpu.dpcPct);
        kv(L"Topology", buf, theme::kTextSecondary);

        // Mini Per-Core Live Heatmap (clicking opens CPU & Cores tab!)
        float hy = r.top + 138.0f;
        d2d::drawText(rt_, brush_, fonts_.tiny, L"PER-CORE LIVE USAGE & CLOCK (CLICK TO EXPAND)",
                      D2D1::RectF(r.left + 14.0f, hy, r.right - 14.0f, hy + 16.0f), theme::kTextMuted);
        hy += 18.0f;

        size_t nCores = s.cpu.cores.size();
        size_t showCores = std::min<size_t>(nCores, 16);
        int cols = (showCores <= 4) ? static_cast<int>(showCores) : (showCores <= 8 ? 4 : 8);
        int rows = (cols > 0) ? static_cast<int>((showCores + cols - 1) / cols) : 1;
        float cellGap = 5.0f;
        float cellW = (colW - 28.0f - cellGap * (cols - 1)) / std::max(1, cols);
        float cellH = (rows == 1) ? 46.0f : 32.0f;

        D2D1_RECT_F heatArea = D2D1::RectF(r.left + 14.0f, hy, r.right - 14.0f, hy + rows * cellH + (rows - 1) * cellGap);
        for (size_t i = 0; i < showCores; ++i) {
            int cc = static_cast<int>(i) % cols;
            int rr = static_cast<int>(i) / cols;
            float cx = r.left + 14.0f + cc * (cellW + cellGap);
            float cy2 = hy + rr * (cellH + cellGap);
            D2D1_RECT_F cr = D2D1::RectF(cx, cy2, cx + cellW, cy2 + cellH);
            const auto& core = s.cpu.cores[i];
            d2d::drawRoundedCard(rt_, brush_, cr, 5.0f, theme::kBgCardAlt, theme::kBorder);

            std::swprintf(buf, 128, L"C%u", core.logicalIndex);
            d2d::drawText(rt_, brush_, fonts_.monoTiny, buf, D2D1::RectF(cr.left + 5.0f, cr.top + 2.0f, cr.left + 32.0f, cr.top + 16.0f), theme::kTextMuted);
            std::swprintf(buf, 128, L"%.0f%%", core.usagePct);
            d2d::drawText(rt_, brush_, fonts_.monoTiny, buf, D2D1::RectF(cr.left + 24.0f, cr.top + 2.0f, cr.right - 4.0f, cr.top + 16.0f), theme::kTextPrimary, DWRITE_TEXT_ALIGNMENT_TRAILING);

            d2d::drawProgressBar(rt_, brush_, D2D1::RectF(cr.left + 5.0f, cr.top + 18.0f, cr.right - 5.0f, cr.top + 24.0f),
                                 core.usagePct, theme::loadColor(core.usagePct, theme::kAccentCpu), theme::rgba(0x0B1018));

            if (cellH >= 40.0f) {
                std::swprintf(buf, 128, L"%.0f MHz", core.clockMhz);
                d2d::drawText(rt_, brush_, fonts_.monoTiny, buf, D2D1::RectF(cr.left + 4.0f, cr.top + 27.0f, cr.right - 4.0f, cr.bottom - 2.0f),
                              theme::kAccentCpu, DWRITE_TEXT_ALIGNMENT_CENTER);
            }
        }
        addHit(heatArea, "heat_cores", [this]() { activeTab_ = DashboardTab::CpuCores; });

        // CPU Usage Sparkline
        float sy = heatArea.bottom + 10.0f;
        if (r.bottom - sy > 42.0f) {
            auto hist = ringToVec(s.cpuUsageHistory);
            d2d::drawSparkline(d2dFactory_, rt_, brush_,
                               D2D1::RectF(r.left + 14.0f, sy, r.right - 14.0f, r.bottom - 14.0f),
                               hist.empty() ? nullptr : hist.data(), hist.size(),
                               0.0f, 100.0f, theme::kAccentCpu, true, 90.0f);
        }
    }

    // ==================== ROW 1, COL 3: GPU & VRAM BARE-METAL ====================
    {
        float x = pad + (colW + gap) * 2.0f;
        D2D1_RECT_F r = D2D1::RectF(x, y, x + colW, y + row1H);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentGpu);

        d2d::drawText(rt_, brush_, fonts_.title, s.npu.present ? L"GPU, VRAM & AI NPU" : L"GPU & VRAM",
                      D2D1::RectF(r.left + 14.0f, r.top + 10.0f, r.left + 175.0f, r.top + 30.0f), theme::kTextPrimary);

        // GPU Switcher Pills if multiple GPUs detected (e.g., RX 6400 + Vega 8!)
        if (s.gpus.size() > 1) {
            float px = r.right - 14.0f;
            for (int gi = static_cast<int>(s.gpus.size()) - 1; gi >= 0; --gi) {
                wchar_t glbl[24];
                std::swprintf(glbl, 24, L"GPU %d", gi);
                float pw = 52.0f;
                D2D1_RECT_F pr = D2D1::RectF(px - pw, r.top + 9.0f, px, r.top + 29.0f);
                bool sel = (gi == s.primaryGpuIndex);
                std::string hid = "gpu_sel_" + std::to_string(gi);
                d2d::drawChip(rt_, brush_, fonts_.tiny, pr, glbl,
                              sel ? theme::rgba(0x2D1B46) : (isHovered(hid) ? theme::kBgChipHover : theme::kBgChip),
                              sel ? theme::kAccentGpu : theme::kTextSecondary,
                              sel ? theme::kAccentGpu : theme::kBorder);
                addHit(pr, hid, [this, gi]() {
                    config_.selectedGpu = gi;
                    config_.save();
                    engine_.setSelectedGpu(gi);
                });
                px -= (pw + 5.0f);
            }
        }

        if (s.primaryGpuIndex >= 0 && s.primaryGpuIndex < static_cast<int>(s.gpus.size())) {
            const auto& g = s.gpus[s.primaryGpuIndex];

            // Adapter name + backend badge
            std::wstring gName = utf8ToWide(g.name + "  [" + g.backendName + "]");
            d2d::drawText(rt_, brush_, fonts_.tiny, gName,
                          D2D1::RectF(r.left + 14.0f, r.top + 31.0f, r.right - 14.0f, r.top + 46.0f), theme::kAccentGpu);

            float gcx = r.left + 64.0f;
            float gcy = r.top + 96.0f;
            d2d::drawArcGauge(d2dFactory_, rt_, brush_, roundStroke_, gcx, gcy, 38.0f, 7.5f,
                              g.usagePct, theme::loadColor(g.usagePct, theme::kAccentGpu), theme::rgba(0x1E2A3D));
            d2d::drawText(rt_, brush_, fonts_.bigNum, fmtPct0(g.usagePct),
                          D2D1::RectF(gcx - 36.0f, gcy - 18.0f, gcx + 36.0f, gcy + 12.0f), theme::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
            d2d::drawText(rt_, brush_, fonts_.tiny, L"3D LOAD",
                          D2D1::RectF(gcx - 34.0f, gcy + 12.0f, gcx + 34.0f, gcy + 28.0f), theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_CENTER);

            float mx = r.left + 118.0f;
            float my = r.top + 52.0f;
            wchar_t buf[128];
            auto kv = [&](const wchar_t* k, const std::wstring& v, const D2D1_COLOR_F& vc) {
                d2d::drawText(rt_, brush_, fonts_.smallTxt, k, D2D1::RectF(mx, my, mx + 62.0f, my + 20.0f), theme::kTextSecondary);
                d2d::drawText(rt_, brush_, fonts_.monoSmall, v, D2D1::RectF(mx + 60.0f, my, r.right - 14.0f, my + 20.0f), vc, DWRITE_TEXT_ALIGNMENT_TRAILING);
                my += 20.0f;
            };

            // Temps (Edge + Hotspot)
            if (g.hasTempEdge) {
                std::wstring tv = theme::fmtTemp(g.tempEdgeC, config_.useFahrenheit);
                if (g.hasTempHotspot) tv += L" / HS " + theme::fmtTemp(g.tempHotspotC, config_.useFahrenheit);
                kv(L"Temp", tv, theme::thermalColor(g.tempEdgeC));
            } else {
                kv(L"Temp", L"--", theme::kTextMuted);
            }

            // Clocks (Core / Mem)
            if (g.hasCoreClock) {
                if (g.hasMemClock) std::swprintf(buf, 128, L"%.0f / %.0f MHz", g.coreClockMhz, g.memClockMhz);
                else std::swprintf(buf, 128, L"%.0f MHz", g.coreClockMhz);
                kv(L"Clocks", buf, theme::kAccentCpu);
            } else {
                kv(L"Clocks", L"--", theme::kTextMuted);
            }

            // Power & Voltage
            if (g.hasPower) {
                if (g.hasVoltage) std::swprintf(buf, 128, L"%.0f W · %.0f mV", g.powerW, g.voltageMv);
                else std::swprintf(buf, 128, L"%.1f W", g.powerW);
                kv(L"Power", buf, theme::kAccentMem);
            } else if (g.hasVoltage) {
                std::swprintf(buf, 128, L"%.0f mV", g.voltageMv);
                kv(L"Voltage", buf, theme::kAccentMem);
            } else {
                kv(L"Engines", L"3D " + fmtPct0(g.engine3dPct) + L" · Vid " + fmtPct0(g.engineDecodePct), theme::kTextSecondary);
            }

            // Fan
            if (g.hasFanRpm && g.hasFanPct) {
                std::swprintf(buf, 128, L"%.0f RPM (%.0f%%)", g.fanRpm, g.fanPct);
                kv(L"Fan", buf, theme::kAccentStorage);
            } else if (g.hasFanRpm) {
                std::swprintf(buf, 128, L"%.0f RPM", g.fanRpm);
                kv(L"Fan", buf, theme::kAccentStorage);
            } else if (g.hasFanPct) {
                std::swprintf(buf, 128, L"%.0f%%", g.fanPct);
                kv(L"Fan", buf, theme::kAccentStorage);
            } else {
                kv(L"Driver", utf8ToWide(g.driverVersion.empty() ? g.vendor : g.driverVersion), theme::kTextSecondary);
            }

            // Dedicated VRAM / Unified GPU Memory Progress Bar
            float vy = r.top + 148.0f;
            std::wstring vramLabel = g.isUnifiedMemory ? L"GPU Mem  " : L"VRAM  ";
            std::wstring vramStr = vramLabel + theme::fmtBytesGB(g.effectiveVramUsed()) + L" / " + theme::fmtBytesGB(g.effectiveVramTotal());
            d2d::drawText(rt_, brush_, fonts_.smallTxt, vramStr, D2D1::RectF(r.left + 14.0f, vy, r.right - 95.0f, vy + 18.0f), theme::kTextPrimary);
            d2d::drawText(rt_, brush_, fonts_.monoSmall, fmtPct(g.vramUsedPct), D2D1::RectF(r.right - 90.0f, vy, r.right - 14.0f, vy + 18.0f),
                          theme::kAccentGpu, DWRITE_TEXT_ALIGNMENT_TRAILING);
            d2d::drawProgressBar(rt_, brush_, D2D1::RectF(r.left + 14.0f, vy + 21.0f, r.right - 14.0f, vy + 31.0f),
                                 g.vramUsedPct, theme::loadColor(g.vramUsedPct, theme::kAccentGpu), theme::rgba(0x0B1018));

            std::wstring sharedStr = (g.isUnifiedMemory
                ? L"Unified Memory (UMA)"
                : (L"Shared GPU Mem: " + theme::fmtBytesGB(g.vramSharedUsed))) +
                                     L"  ·  3D " + fmtPct0(g.engine3dPct) +
                                     L"  Copy " + fmtPct0(g.engineCopyPct) +
                                     L"  Dec " + fmtPct0(g.engineDecodePct);
            d2d::drawText(rt_, brush_, fonts_.monoTiny, sharedStr,
                          D2D1::RectF(r.left + 14.0f, vy + 34.0f, r.right - 14.0f, vy + 50.0f), theme::kTextMuted);

            // Auto-detected AI NPU live bar (only shown on NPU-equipped systems like Snapdragon X / Core Ultra / Ryzen AI!)
            float sy = vy + 54.0f;
            if (s.npu.present) {
                D2D1_RECT_F npuR = D2D1::RectF(r.left + 14.0f, sy, r.right - 14.0f, sy + 28.0f);
                d2d::drawRoundedCard(rt_, brush_, npuR, 6.0f, theme::rgba(0x1B1325), theme::rgba(0xEC4899, 0.55f));
                d2d::drawText(rt_, brush_, fonts_.tiny, L"NPU", D2D1::RectF(npuR.left + 8.0f, npuR.top, npuR.left + 38.0f, npuR.bottom), theme::kAccentNpu);
                d2d::drawText(rt_, brush_, fonts_.smallTxt, utf8ToWide(s.npu.name),
                              D2D1::RectF(npuR.left + 38.0f, npuR.top, npuR.right - 120.0f, npuR.bottom), theme::kTextPrimary);
                wchar_t nbuf[64];
                std::swprintf(nbuf, 64, L"%.0f%% · %ls", s.npu.usagePct, theme::fmtBytesGB(s.npu.memUsedBytes).c_str());
                d2d::drawText(rt_, brush_, fonts_.monoSmall, nbuf,
                              D2D1::RectF(npuR.right - 125.0f, npuR.top, npuR.right - 8.0f, npuR.bottom),
                              theme::kAccentNpu, DWRITE_TEXT_ALIGNMENT_TRAILING);
                addHit(npuR, "ov_npu", [this]() { activeTab_ = DashboardTab::GpusHardware; });
                sy += 34.0f;
            }

            // GPU Sparkline
            if (r.bottom - sy > 36.0f) {
                auto hist = ringToVec(s.gpuUsageHistory);
                d2d::drawSparkline(d2dFactory_, rt_, brush_,
                                   D2D1::RectF(r.left + 14.0f, sy, r.right - 14.0f, r.bottom - 14.0f),
                                   hist.empty() ? nullptr : hist.data(), hist.size(),
                                   0.0f, 100.0f, theme::kAccentGpu, true, 95.0f);
            }
        }
    }

    // ==================== ROW 2: MEMORY, STORAGE, NETWORK ====================
    float y2 = y + row1H + gap;

    // ROW 2, COL 1: MEMORY & PAGING
    {
        D2D1_RECT_F r = D2D1::RectF(pad, y2, pad + colW, y2 + row2H);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentMem);

        d2d::drawText(rt_, brush_, fonts_.title, L"MEMORY & PAGING",
                      D2D1::RectF(r.left + 14.0f, r.top + 10.0f, r.left + 180.0f, r.top + 28.0f), theme::kTextPrimary);
        d2d::drawText(rt_, brush_, fonts_.monoSmall, fmtPct(s.mem.usedPct),
                      D2D1::RectF(r.right - 80.0f, r.top + 10.0f, r.right - 14.0f, r.top + 28.0f),
                      theme::loadColor(s.mem.usedPct, theme::kAccentMem), DWRITE_TEXT_ALIGNMENT_TRAILING);

        float cy = r.top + 36.0f;
        std::wstring usedStr = theme::fmtBytesGB(s.mem.usedPhysical) + L" / " + theme::fmtBytesGB(s.mem.totalPhysical);
        d2d::drawText(rt_, brush_, fonts_.medNum, usedStr, D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 22.0f), theme::kTextPrimary);
        cy += 26.0f;

        d2d::drawProgressBar(rt_, brush_, D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 10.0f),
                             s.mem.usedPct, theme::loadColor(s.mem.usedPct, theme::kAccentMem), theme::rgba(0x0B1018));
        cy += 16.0f;

        wchar_t buf[128];
        std::swprintf(buf, 128, L"Commit: %ls / %ls (%.0f%%)",
                      theme::fmtBytesGB(s.mem.commitTotal).c_str(),
                      theme::fmtBytesGB(s.mem.commitLimit).c_str(), s.mem.commitPct);
        d2d::drawText(rt_, brush_, fonts_.monoSmall, buf, D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 18.0f), theme::kTextSecondary);
        cy += 19.0f;

        std::swprintf(buf, 128, L"Cache: %ls · Paged %ls · NonPaged %ls",
                      theme::fmtBytesGB(s.mem.standbyCached).c_str(),
                      theme::fmtBytesGB(s.mem.kernelPagedPool).c_str(),
                      theme::fmtBytesGB(s.mem.kernelNonPagedPool).c_str());
        d2d::drawText(rt_, brush_, fonts_.monoTiny, buf, D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 16.0f), theme::kTextMuted);
        cy += 18.0f;

        std::swprintf(buf, 128, L"Page Faults: %ls  ·  Hard Faults: %.0f/s",
                      theme::fmtCountK(s.mem.pageFaultsPerSec).c_str(), s.mem.hardFaultsPerSec);
        d2d::drawText(rt_, brush_, fonts_.monoTiny, buf, D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 16.0f), theme::kTextMuted);
        cy += 20.0f;

        if (r.bottom - cy > 34.0f) {
            auto hist = ringToVec(s.memUsedPctHistory);
            d2d::drawSparkline(d2dFactory_, rt_, brush_,
                               D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, r.bottom - 12.0f),
                               hist.empty() ? nullptr : hist.data(), hist.size(),
                               0.0f, 100.0f, theme::kAccentMem, true, 90.0f);
        }
    }

    // ROW 2, COL 2: STORAGE & SMART DRIVES
    {
        float x = pad + colW + gap;
        D2D1_RECT_F r = D2D1::RectF(x, y2, x + colW, y2 + row2H);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentStorage);

        d2d::drawText(rt_, brush_, fonts_.title, L"STORAGE I/O & DRIVES",
                      D2D1::RectF(r.left + 14.0f, r.top + 10.0f, r.left + 200.0f, r.top + 28.0f), theme::kTextPrimary);
        wchar_t buf[128];
        std::swprintf(buf, 128, L"%.0f IOPS · %.1fms", s.storage.totalIops, s.storage.avgLatencyMs);
        d2d::drawText(rt_, brush_, fonts_.monoTiny, buf,
                      D2D1::RectF(r.right - 150.0f, r.top + 10.0f, r.right - 14.0f, r.top + 28.0f), theme::kAccentStorage, DWRITE_TEXT_ALIGNMENT_TRAILING);

        float cy = r.top + 36.0f;
        std::swprintf(buf, 128, L"R %.1f MB/s   W %.1f MB/s", s.storage.totalReadMBs, s.storage.totalWriteMBs);
        d2d::drawText(rt_, brush_, fonts_.medNum, buf, D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 22.0f), theme::kTextPrimary);
        cy += 26.0f;

        size_t maxShow = std::min<size_t>(s.storage.disks.size(), 3);
        for (size_t i = 0; i < maxShow; ++i) {
            const auto& d = s.storage.disks[i];
            std::string label = (d.letters.empty() ? ("#" + std::to_string(d.diskIndex)) : d.letters) + " " + d.model;
            d2d::drawText(rt_, brush_, fonts_.smallTxt, utf8ToWide(label),
                          D2D1::RectF(r.left + 14.0f, cy, r.right - 140.0f, cy + 18.0f), theme::kTextSecondary);

            std::wstring dStat;
            std::swprintf(buf, 128, L"%.0f%% %.1fMB/s", d.activePct, d.readMBs + d.writeMBs);
            dStat = buf;
            if (d.hasTemp) dStat += L" " + theme::fmtTemp(d.tempC, config_.useFahrenheit);
            d2d::drawText(rt_, brush_, fonts_.monoTiny, dStat,
                          D2D1::RectF(r.right - 148.0f, cy, r.right - 14.0f, cy + 18.0f),
                          d.hasTemp ? theme::thermalColor(d.tempC) : theme::kAccentStorage, DWRITE_TEXT_ALIGNMENT_TRAILING);
            cy += 20.0f;
        }

        cy += 4.0f;
        if (r.bottom - cy > 34.0f) {
            auto hist = ringToVec(s.diskThroughputHistory);
            float maxV = 50.0f;
            for (float v : hist) if (v > maxV) maxV = v * 1.2f;
            d2d::drawSparkline(d2dFactory_, rt_, brush_,
                               D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, r.bottom - 12.0f),
                               hist.empty() ? nullptr : hist.data(), hist.size(),
                               0.0f, maxV, theme::kAccentStorage, true);
        }
    }

    // ROW 2, COL 3: NETWORK & SYSTEM HEALTH
    {
        float x = pad + (colW + gap) * 2.0f;
        D2D1_RECT_F r = D2D1::RectF(x, y2, x + colW, y2 + row2H);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentNet);

        d2d::drawText(rt_, brush_, fonts_.title, L"NETWORK & SYSTEM",
                      D2D1::RectF(r.left + 14.0f, r.top + 10.0f, r.left + 190.0f, r.top + 28.0f), theme::kTextPrimary);
        wchar_t buf[128];
        if (s.net.hasPing) {
            std::swprintf(buf, 128, L"PING %.0f ms", s.net.pingMs);
            d2d::drawText(rt_, brush_, fonts_.monoSmall, buf,
                          D2D1::RectF(r.right - 120.0f, r.top + 10.0f, r.right - 14.0f, r.top + 28.0f),
                          s.net.pingMs < 40.0 ? theme::kAccentFps : (s.net.pingMs < 100.0 ? theme::kAccentWarn : theme::kAccentDanger),
                          DWRITE_TEXT_ALIGNMENT_TRAILING);
        }

        float cy = r.top + 36.0f;
        std::swprintf(buf, 128, L"↓ %.2f Mbps   ↑ %.2f Mbps", s.net.downloadMbps, s.net.uploadMbps);
        d2d::drawText(rt_, brush_, fonts_.medNum, buf, D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 22.0f), theme::kTextPrimary);
        cy += 24.0f;

        std::string adpLine = s.net.adapterName;
        if (s.net.linkSpeedBps > 0) {
            double gbps = static_cast<double>(s.net.linkSpeedBps) / 1e9;
            char lb[32];
            if (gbps >= 1.0) std::snprintf(lb, 32, " (%.1f Gbps)", gbps);
            else std::snprintf(lb, 32, " (%.0f Mbps)", static_cast<double>(s.net.linkSpeedBps) / 1e6);
            adpLine += lb;
        }
        d2d::drawText(rt_, brush_, fonts_.smallTxt, utf8ToWide(adpLine), D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 18.0f), theme::kTextSecondary);
        cy += 20.0f;

        std::swprintf(buf, 128, L"Procs %u · Threads %u · Handles %u", s.cpu.processCount, s.cpu.threadCount, s.cpu.handleCount);
        d2d::drawText(rt_, brush_, fonts_.monoTiny, buf, D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 16.0f), theme::kTextMuted);
        cy += 17.0f;

        std::wstring upLine = L"Uptime: " + theme::fmtUptime(s.uptimeSec);
        if (s.power.hasBattery) {
            std::swprintf(buf, 128, L"  ·  Bat %d%%", s.power.batteryPct);
            upLine += buf;
            if (s.power.hasBatteryRate) {
                std::swprintf(buf, 128, L" (%.1fW)", s.power.batteryRateW);
                upLine += buf;
            }
        }
        d2d::drawText(rt_, brush_, fonts_.monoTiny, upLine, D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 16.0f), theme::kTextMuted);
        cy += 20.0f;

        if (r.bottom - cy > 34.0f) {
            auto hist = ringToVec(s.netDownHistory);
            float maxV = 10.0f;
            for (float v : hist) if (v > maxV) maxV = v * 1.25f;
            d2d::drawSparkline(d2dFactory_, rt_, brush_,
                               D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, r.bottom - 12.0f),
                               hist.empty() ? nullptr : hist.data(), hist.size(),
                               0.0f, maxV, theme::kAccentNet, true);
        }
    }
}

void DashboardWindow::drawCpuCoresTab(float w, float h, const TelemetrySnapshot& s) {
    const float pad = 16.0f;
    float y = 66.0f;

    // Top CPU Architecture & Kernel Telemetry Summary Card
    {
        D2D1_RECT_F r = D2D1::RectF(pad, y, w - pad, y + 106.0f);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentCpu);

        d2d::drawText(rt_, brush_, fonts_.brand, utf8ToWide(s.hw.cpuBrand),
                      D2D1::RectF(r.left + 16.0f, r.top + 10.0f, r.right - 220.0f, r.top + 34.0f), theme::kTextPrimary);
        wchar_t topStat[128];
        std::swprintf(topStat, 128, L"%.1f%% Load · %.2f GHz Avg · %.2f GHz Peak",
                      s.cpu.totalUsagePct, s.cpu.avgClockMhz / 1000.0, s.cpu.maxClockMhz / 1000.0);
        d2d::drawText(rt_, brush_, fonts_.medNum, topStat,
                      D2D1::RectF(r.left + 16.0f, r.top + 10.0f, r.right - 16.0f, r.top + 34.0f), theme::kAccentCpu, DWRITE_TEXT_ALIGNMENT_TRAILING);

        wchar_t row1[256];
        std::swprintf(row1, 256, L"Vendor: %hs  ·  Family 0x%X / Model 0x%X / Step %u  ·  %u Physical / %u Logical Cores  ·  NUMA: %u  ·  Socket: %hs",
                      s.hw.cpuVendor.c_str(), s.hw.cpuFamily, s.hw.cpuModel, s.hw.cpuStepping,
                      s.hw.physicalCores, s.hw.logicalCores, s.hw.numaNodes,
                      s.hw.cpuSocket.empty() ? "N/A" : s.hw.cpuSocket.c_str());
        d2d::drawText(rt_, brush_, fonts_.smallTxt, row1, D2D1::RectF(r.left + 16.0f, r.top + 38.0f, r.right - 16.0f, r.top + 56.0f), theme::kTextSecondary);

        wchar_t row2[256];
        std::swprintf(row2, 256, L"Caches: L1i %u KB · L1d %u KB · L2 %.1f MB · L3 %.1f MB    |    ISA: %hs",
                      s.hw.l1iCacheKB, s.hw.l1dCacheKB,
                      static_cast<double>(s.hw.l2CacheKB) / 1024.0,
                      static_cast<double>(s.hw.l3CacheKB) / 1024.0,
                      s.hw.isaFlags.c_str());
        d2d::drawText(rt_, brush_, fonts_.monoSmall, row2, D2D1::RectF(r.left + 16.0f, r.top + 58.0f, r.right - 16.0f, r.top + 76.0f), theme::kTextMuted);

        wchar_t row3[256];
        std::swprintf(row3, 256, L"User %.1f%% · Kernel %.1f%% · DPC %.2f%% · ISR %.2f%%   |   IRQs %ls · CtxSw %ls · SysCalls %ls   |   Clock Source: %hs",
                      s.cpu.userPct, s.cpu.kernelPct, s.cpu.dpcPct, s.cpu.interruptPct,
                      theme::fmtCountK(s.cpu.interruptsPerSec).c_str(),
                      theme::fmtCountK(s.cpu.contextSwitchesPerSec).c_str(),
                      theme::fmtCountK(s.cpu.sysCallsPerSec).c_str(),
                      s.cpu.clockSource.c_str());
        d2d::drawText(rt_, brush_, fonts_.monoTiny, row3, D2D1::RectF(r.left + 16.0f, r.top + 80.0f, r.right - 16.0f, r.top + 98.0f), theme::kAccentFps);
        y += 118.0f;
    }

    // Per-Core Live Grid (auto-sized cleanly to core rows so bottom graphs fill remaining space!)
    size_t n = s.cpu.cores.size();
    int cols = (n <= 4) ? static_cast<int>(n) : (n <= 8 ? 4 : (n <= 16 ? 4 : (n <= 32 ? 8 : 12)));
    cols = std::max(1, cols);
    int rows = std::max(1, static_cast<int>((n + cols - 1) / cols));
    float availBottomH = std::max(320.0f, h - y - pad);
    float desiredGridH = 54.0f + rows * 114.0f + (rows - 1) * 8.0f;
    float gridH = std::clamp(desiredGridH, 168.0f, availBottomH - 160.0f);
    {
        D2D1_RECT_F gr = D2D1::RectF(pad, y, w - pad, y + gridH);
        d2d::drawRoundedCard(rt_, brush_, gr, 10.0f, theme::kBgCard, theme::kBorder);
        d2d::drawText(rt_, brush_, fonts_.title, L"PER-CORE LIVE UTILIZATION & EFFECTIVE FREQUENCY (APERF/MPERF)",
                      D2D1::RectF(gr.left + 14.0f, gr.top + 10.0f, gr.right - 14.0f, gr.top + 28.0f), theme::kTextPrimary);

        float cgap = 8.0f;
        float innerX = gr.left + 14.0f;
        float innerY = gr.top + 36.0f;
        float innerW = (gr.right - gr.left) - 28.0f;
        float innerH = (gr.bottom - innerY) - 14.0f;
        float cw = (innerW - cgap * (cols - 1)) / cols;
        float ch = std::min(116.0f, (innerH - cgap * (rows - 1)) / rows);

        wchar_t buf[96];
        for (size_t i = 0; i < n; ++i) {
            const auto& c = s.cpu.cores[i];
            int cc = static_cast<int>(i) % cols;
            int rr = static_cast<int>(i) / cols;
            float cx = innerX + cc * (cw + cgap);
            float cy = innerY + rr * (ch + cgap);
            D2D1_RECT_F tile = D2D1::RectF(cx, cy, cx + cw, cy + ch);
            d2d::drawRoundedCard(rt_, brush_, tile, 7.0f, theme::kBgCardAlt, theme::kBorder);

            std::wstring label = L"Core " + std::to_wstring(c.logicalIndex);
            if (s.hw.isHybrid) label += (c.efficiencyClass > 0) ? L" [P]" : L" [E]";
            d2d::drawText(rt_, brush_, fonts_.labelBold, label, D2D1::RectF(tile.left + 10.0f, tile.top + 6.0f, tile.right - 65.0f, tile.top + 24.0f), theme::kTextPrimary);

            D2D1_COLOR_F uc = theme::loadColor(c.usagePct, theme::kAccentCpu);
            d2d::drawText(rt_, brush_, fonts_.medNum, fmtPct(c.usagePct), D2D1::RectF(tile.right - 72.0f, tile.top + 4.0f, tile.right - 10.0f, tile.top + 26.0f),
                          uc, DWRITE_TEXT_ALIGNMENT_TRAILING);

            d2d::drawProgressBar(rt_, brush_, D2D1::RectF(tile.left + 10.0f, tile.top + 30.0f, tile.right - 10.0f, tile.top + 39.0f),
                                 c.usagePct, uc, theme::rgba(0x090D14));

            if (ch >= 64.0f) {
                std::swprintf(buf, 96, L"%.0f MHz", c.clockMhz);
                d2d::drawText(rt_, brush_, fonts_.monoSmall, buf,
                              D2D1::RectF(tile.left + 10.0f, tile.top + 44.0f, tile.left + cw * 0.55f, tile.top + 62.0f), theme::kAccentFps);
                std::swprintf(buf, 96, L"K %.0f%% · U %.0f%%", c.kernelPct, c.userPct);
                d2d::drawText(rt_, brush_, fonts_.monoTiny, buf,
                              D2D1::RectF(tile.left + cw * 0.45f, tile.top + 44.0f, tile.right - 10.0f, tile.top + 62.0f),
                              theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
            }
            if (ch >= 88.0f) {
                std::swprintf(buf, 96, L"Utility: %.1f%%  ·  Base: %.0f MHz", c.utilityPct, c.baseMhz);
                d2d::drawText(rt_, brush_, fonts_.monoTiny, buf,
                              D2D1::RectF(tile.left + 10.0f, tile.bottom - 22.0f, tile.right - 10.0f, tile.bottom - 6.0f), theme::kTextSecondary);
            }
        }
    }

    // Bottom Dual Graphs: CPU Usage & Effective Clock History
    float gy = y + gridH + 14.0f;
    float gw = (w - pad * 2.0f - 14.0f) * 0.5f;
    {
        D2D1_RECT_F r1 = D2D1::RectF(pad, gy, pad + gw, h - pad);
        d2d::drawRoundedCard(rt_, brush_, r1, 10.0f, theme::kBgCard, theme::kBorder);
        d2d::drawText(rt_, brush_, fonts_.tiny, L"TOTAL CPU UTILIZATION HISTORY (%)",
                      D2D1::RectF(r1.left + 12.0f, r1.top + 8.0f, r1.right - 12.0f, r1.top + 24.0f), theme::kTextSecondary);
        auto h1 = ringToVec(s.cpuUsageHistory);
        d2d::drawSparkline(d2dFactory_, rt_, brush_, D2D1::RectF(r1.left + 12.0f, r1.top + 26.0f, r1.right - 12.0f, r1.bottom - 10.0f),
                           h1.empty() ? nullptr : h1.data(), h1.size(), 0.0f, 100.0f, theme::kAccentCpu, true, 90.0f);

        D2D1_RECT_F r2 = D2D1::RectF(pad + gw + 14.0f, gy, w - pad, h - pad);
        d2d::drawRoundedCard(rt_, brush_, r2, 10.0f, theme::kBgCard, theme::kBorder);
        d2d::drawText(rt_, brush_, fonts_.tiny, L"AVERAGE EFFECTIVE CLOCK HISTORY (MHz)",
                      D2D1::RectF(r2.left + 12.0f, r2.top + 8.0f, r2.right - 12.0f, r2.top + 24.0f), theme::kTextSecondary);
        auto h2 = ringToVec(s.cpuClockHistory);
        float maxClk = std::max(4000.0f, static_cast<float>(s.cpu.baseClockMhz) * 1.4f);
        for (float v : h2) if (v > maxClk) maxClk = v * 1.1f;
        d2d::drawSparkline(d2dFactory_, rt_, brush_, D2D1::RectF(r2.left + 12.0f, r2.top + 26.0f, r2.right - 12.0f, r2.bottom - 10.0f),
                           h2.empty() ? nullptr : h2.data(), h2.size(), 0.0f, maxClk, theme::kAccentFps, true);
    }
}

void DashboardWindow::drawGpusHardwareTab(float w, float h, const TelemetrySnapshot& s) {
    const float pad = 16.0f;
    float y = 66.0f;

    // Top Row: All Detected GPUs + Auto-Detected NPU side-by-side
    float gpuH = 260.0f;
    size_t nCards = std::max<size_t>(1, s.gpus.size() + (s.npu.present ? 1 : 0));
    float gw = (w - pad * 2.0f - 14.0f * (nCards - 1)) / static_cast<float>(nCards);

    for (size_t i = 0; i < s.gpus.size(); ++i) {
        const auto& g = s.gpus[i];
        float gx = pad + static_cast<float>(i) * (gw + 14.0f);
        D2D1_RECT_F r = D2D1::RectF(gx, y, gx + gw, y + gpuH);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentGpu);

        wchar_t hdr[128];
        std::swprintf(hdr, 128, L"GPU %zu — %hs", i, g.name.c_str());
        d2d::drawText(rt_, brush_, fonts_.title, hdr, D2D1::RectF(r.left + 14.0f, r.top + 10.0f, r.right - 130.0f, r.top + 30.0f), theme::kTextPrimary);
        d2d::drawChip(rt_, brush_, fonts_.tiny, D2D1::RectF(r.right - 125.0f, r.top + 10.0f, r.right - 12.0f, r.top + 28.0f),
                      utf8ToWide(g.backendName), theme::rgba(0x231636), theme::kAccentGpu, theme::kAccentGpu);

        float cy = r.top + 38.0f;
        wchar_t buf[128];
        auto line = [&](const wchar_t* k, const std::wstring& v, const D2D1_COLOR_F& vc) {
            d2d::drawText(rt_, brush_, fonts_.smallTxt, k, D2D1::RectF(r.left + 14.0f, cy, r.left + 150.0f, cy + 20.0f), theme::kTextSecondary);
            d2d::drawText(rt_, brush_, fonts_.monoSmall, v, D2D1::RectF(r.left + 145.0f, cy, r.right - 14.0f, cy + 20.0f), vc, DWRITE_TEXT_ALIGNMENT_TRAILING);
            cy += 21.0f;
        };

        std::swprintf(buf, 128, L"%.1f%% (3D %.0f%% · Copy %.0f%% · Dec %.0f%% · Enc %.0f%%)",
                      g.usagePct, g.engine3dPct, g.engineCopyPct, g.engineDecodePct, g.engineEncodePct);
        line(L"Utilization", buf, theme::kAccentGpu);

        if (g.isUnifiedMemory) {
            std::wstring vram = theme::fmtBytesGB(g.effectiveVramUsed()) + L" / " + theme::fmtBytesGB(g.effectiveVramTotal()) +
                                L" (" + fmtPct(g.vramUsedPct) + L")  [Unified UMA]";
            line(L"GPU Memory", vram, theme::kTextPrimary);
        } else {
            std::wstring vram = theme::fmtBytesGB(g.vramDedicatedUsed) + L" / " + theme::fmtBytesGB(g.vramDedicatedTotal) +
                                L" (" + fmtPct(g.vramUsedPct) + L")  |  Shared " + theme::fmtBytesGB(g.vramSharedUsed);
            line(L"Video Memory", vram, theme::kTextPrimary);
        }

        if (g.hasCoreClock || g.hasMemClock) {
            std::swprintf(buf, 128, L"Core %.0f MHz  ·  Memory %.0f MHz",
                          g.hasCoreClock ? g.coreClockMhz : 0.0, g.hasMemClock ? g.memClockMhz : 0.0);
            line(L"Clocks", buf, theme::kAccentCpu);
        } else {
            line(L"Clocks", L"Not exposed by WDDM", theme::kTextMuted);
        }

        if (g.hasTempEdge) {
            std::wstring ts = L"Edge " + theme::fmtTemp(g.tempEdgeC, config_.useFahrenheit);
            if (g.hasTempHotspot) ts += L"  ·  Hotspot " + theme::fmtTemp(g.tempHotspotC, config_.useFahrenheit);
            if (g.hasTempMem) ts += L"  ·  VRAM " + theme::fmtTemp(g.tempMemC, config_.useFahrenheit);
            line(L"Temperatures", ts, theme::thermalColor(g.tempEdgeC));
        } else {
            line(L"Temperatures", L"--", theme::kTextMuted);
        }

        if (g.hasPower && g.hasVoltage) {
            std::swprintf(buf, 128, L"%.1f W  ·  %.0f mV", g.powerW, g.voltageMv);
            line(L"Power / Voltage", buf, theme::kAccentMem);
        } else if (g.hasPower) {
            std::swprintf(buf, 128, L"%.1f W", g.powerW);
            line(L"Power / Voltage", buf, theme::kAccentMem);
        } else if (g.hasVoltage) {
            std::swprintf(buf, 128, L"%.0f mV", g.voltageMv);
            line(L"Power / Voltage", buf, theme::kAccentMem);
        } else {
            line(L"Power / Voltage", L"--", theme::kTextMuted);
        }

        if (g.hasFanRpm || g.hasFanPct) {
            std::swprintf(buf, 128, L"%.0f RPM  (%.0f%%)", g.hasFanRpm ? g.fanRpm : 0.0, g.hasFanPct ? g.fanPct : 0.0);
            line(L"Cooling Fan", buf, theme::kAccentStorage);
        } else {
            line(L"Cooling Fan", g.isDiscrete ? L"0 RPM / Zero-Fan" : L"Integrated / Passive", theme::kTextMuted);
        }

        std::swprintf(buf, 128, L"VEN_%04X DEV_%04X · Driver %hs", g.vendorId, g.deviceId,
                      g.driverVersion.empty() ? "WDDM" : g.driverVersion.c_str());
        line(L"Hardware ID", buf, theme::kTextMuted);

        if (!g.throttleReason.empty()) {
            line(L"Throttle State", utf8ToWide(g.throttleReason),
                 g.throttleReason == "None" ? theme::kAccentFps : theme::kAccentDanger);
        }
    }

    // Auto-detected NPU Card (Qualcomm Hexagon / Intel AI Boost / AMD Ryzen AI)
    if (s.npu.present) {
        float nx = pad + static_cast<float>(s.gpus.size()) * (gw + 14.0f);
        D2D1_RECT_F r = D2D1::RectF(nx, y, nx + gw, y + gpuH);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentNpu);

        std::wstring hdr = L"AI NPU — " + utf8ToWide(s.npu.name);
        d2d::drawText(rt_, brush_, fonts_.title, hdr, D2D1::RectF(r.left + 14.0f, r.top + 10.0f, r.right - 125.0f, r.top + 30.0f), theme::kTextPrimary);
        d2d::drawChip(rt_, brush_, fonts_.tiny, D2D1::RectF(r.right - 120.0f, r.top + 10.0f, r.right - 12.0f, r.top + 28.0f),
                      utf8ToWide(s.npu.backendName), theme::rgba(0x2D1225), theme::kAccentNpu, theme::kAccentNpu);

        float cy = r.top + 38.0f;
        wchar_t buf[128];
        auto nline = [&](const wchar_t* k, const std::wstring& v, const D2D1_COLOR_F& vc) {
            d2d::drawText(rt_, brush_, fonts_.smallTxt, k, D2D1::RectF(r.left + 14.0f, cy, r.left + 130.0f, cy + 20.0f), theme::kTextSecondary);
            d2d::drawText(rt_, brush_, fonts_.monoSmall, v, D2D1::RectF(r.left + 125.0f, cy, r.right - 14.0f, cy + 20.0f), vc, DWRITE_TEXT_ALIGNMENT_TRAILING);
            cy += 21.0f;
        };

        std::swprintf(buf, 128, L"%.1f%%", s.npu.usagePct);
        nline(L"NPU Utilization", buf, theme::kAccentNpu);

        std::wstring nmem = theme::fmtBytesGB(s.npu.memUsedBytes);
        if (s.npu.memTotalBytes > 0) nmem += L" / " + theme::fmtBytesGB(s.npu.memTotalBytes);
        nline(L"NPU Memory", nmem, theme::kTextPrimary);

        std::swprintf(buf, 128, L"%u Nodes · %u Segments", s.npu.nodeCount, s.npu.segmentCount);
        nline(L"MCDM Topology", buf, theme::kAccentCpu);

        std::swprintf(buf, 128, L"VEN_%04X DEV_%04X · %hs", s.npu.vendorId, s.npu.deviceId,
                      s.npu.driverVersion.empty() ? s.npu.vendor.c_str() : s.npu.driverVersion.c_str());
        nline(L"Hardware / Driver", buf, theme::kTextMuted);

        cy += 6.0f;
        if (r.bottom - cy > 44.0f) {
            auto nhist = ringToVec(s.npuUsageHistory);
            d2d::drawSparkline(d2dFactory_, rt_, brush_,
                               D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, r.bottom - 12.0f),
                               nhist.empty() ? nullptr : nhist.data(), nhist.size(),
                               0.0f, 100.0f, theme::kAccentNpu, true, 90.0f);
        }
    }

    // Bottom Row: SMBIOS Motherboard / RAM DIMMs + Physical Drives & Displays
    float y2 = y + gpuH + 14.0f;
    float bw = (w - pad * 2.0f - 14.0f) * 0.5f;
    float bh = std::max(180.0f, h - y2 - pad);

    // Left: SMBIOS Firmware, Motherboard & Physical RAM DIMMs
    {
        D2D1_RECT_F r = D2D1::RectF(pad, y2, pad + bw, y2 + bh);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentMem);
        d2d::drawText(rt_, brush_, fonts_.title, L"MOTHERBOARD & SMBIOS MEMORY DIMMs",
                      D2D1::RectF(r.left + 14.0f, r.top + 10.0f, r.right - 14.0f, r.top + 28.0f), theme::kTextPrimary);

        float cy = r.top + 36.0f;
        std::string mb = s.hw.motherboardVendor + " " + s.hw.motherboardModel;
        d2d::drawText(rt_, brush_, fonts_.smallTxt, L"Board: " + utf8ToWide(mb.empty() ? "Unknown" : mb),
                      D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 20.0f), theme::kTextPrimary);
        cy += 21.0f;
        std::string bios = s.hw.biosVendor + " " + s.hw.biosVersion + " (" + s.hw.biosDate + ")";
        d2d::drawText(rt_, brush_, fonts_.smallTxt, L"BIOS: " + utf8ToWide(bios),
                      D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 20.0f), theme::kTextSecondary);
        cy += 26.0f;

        d2d::drawText(rt_, brush_, fonts_.tiny, L"INSTALLED DIMM SLOTS (DIRECT SMBIOS TYPE 17)",
                      D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 16.0f), theme::kAccentMem);
        cy += 20.0f;

        for (const auto& d : s.hw.dimms) {
            if (cy + 20.0f > r.bottom - 10.0f) break;
            std::string mfg = (d.manufacturer.empty() || d.manufacturer == "Unknown") ? "" : (d.manufacturer + " ");
            wchar_t dbuf[192];
            std::swprintf(dbuf, 192, L"%-14hs  %ls  %hs @ %u MT/s   %hs%hs",
                          d.deviceLocator.c_str(),
                          theme::fmtBytesGB(d.sizeBytes).c_str(),
                          d.typeStr.c_str(), d.speedMTs,
                          mfg.c_str(), d.partNumber.c_str());
            d2d::drawText(rt_, brush_, fonts_.monoSmall, dbuf,
                          D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 20.0f), theme::kTextPrimary);
            cy += 22.0f;
        }
    }

    // Right: Physical Drives & Display Topology
    {
        D2D1_RECT_F r = D2D1::RectF(pad + bw + 14.0f, y2, w - pad, y2 + bh);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentStorage);
        d2d::drawText(rt_, brush_, fonts_.title, L"PHYSICAL DRIVES & DISPLAYS",
                      D2D1::RectF(r.left + 14.0f, r.top + 10.0f, r.right - 14.0f, r.top + 28.0f), theme::kTextPrimary);

        float cy = r.top + 36.0f;
        for (const auto& d : s.storage.disks) {
            if (cy + 22.0f > r.bottom - 65.0f) break;
            wchar_t dbuf[192];
            std::wstring capS = (d.capacityBytes > 0) ? theme::fmtBytesGB(d.capacityBytes) : L"--";
            std::wstring tempS = d.hasTemp ? theme::fmtTemp(d.tempC, config_.useFahrenheit) : L"--";
            std::swprintf(dbuf, 192, L"[%hs] %-22hs %8ls  ·  R %.1f / W %.1f MB/s  ·  %ls",
                          d.busType.c_str(), d.model.substr(0, 22).c_str(),
                          capS.c_str(),
                          d.readMBs, d.writeMBs, tempS.c_str());
            d2d::drawText(rt_, brush_, fonts_.monoSmall, dbuf,
                          D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 20.0f), theme::kTextPrimary);
            cy += 22.0f;
        }

        cy += 8.0f;
        d2d::drawText(rt_, brush_, fonts_.tiny, L"ACTIVE DISPLAYS",
                      D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 16.0f), theme::kAccentCpu);
        cy += 18.0f;
        for (const auto& disp : s.hw.displays) {
            if (cy + 18.0f > r.bottom - 8.0f) break;
            wchar_t dbuf[128];
            std::swprintf(dbuf, 128, L"%hs  —  %u x %u @ %.0f Hz (%u-bit)%ls",
                          disp.name.c_str(), disp.width, disp.height, disp.refreshHz,
                          disp.bitsPerPixel, disp.isPrimary ? L" [PRIMARY]" : L"");
            d2d::drawText(rt_, brush_, fonts_.monoSmall, dbuf,
                          D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 18.0f), theme::kTextSecondary);
            cy += 20.0f;
        }
    }
}

void DashboardWindow::drawProcessesTab(float w, float h, const TelemetrySnapshot& s) {
    const float pad = 16.0f;
    D2D1_RECT_F r = D2D1::RectF(pad, 66.0f, w - pad, h - pad);
    d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentCpu);

    d2d::drawText(rt_, brush_, fonts_.title, L"LIVE PROCESS MONITOR (DIRECT NTAPI KERNEL SNAPSHOT)",
                  D2D1::RectF(r.left + 16.0f, r.top + 12.0f, r.right - 340.0f, r.top + 32.0f), theme::kTextPrimary);

    // Sort selector chips
    const wchar_t* sortLabels[] = { L"Sort: CPU %", L"Sort: RAM", L"Sort: Disk I/O" };
    float sx = r.right - 16.0f;
    for (int i = 2; i >= 0; --i) {
        float cw = 98.0f;
        D2D1_RECT_F sr = D2D1::RectF(sx - cw, r.top + 10.0f, sx, r.top + 34.0f);
        bool sel = (procSortCol_ == i);
        std::string hid = "psort_" + std::to_string(i);
        d2d::drawChip(rt_, brush_, fonts_.tiny, sr, sortLabels[i],
                      sel ? theme::rgba(0x172A40) : (isHovered(hid) ? theme::kBgChipHover : theme::kBgChip),
                      sel ? theme::kAccentCpu : theme::kTextSecondary,
                      sel ? theme::kAccentCpu : theme::kBorder);
        addHit(sr, hid, [this, i]() { procSortCol_ = i; });
        sx -= (cw + 6.0f);
    }

    // Copy & sort
    std::vector<ProcessEntry> procs = s.topProcesses;
    std::sort(procs.begin(), procs.end(), [this](const ProcessEntry& a, const ProcessEntry& b) {
        if (procSortCol_ == 1) return a.workingSetBytes > b.workingSetBytes;
        if (procSortCol_ == 2) return a.ioMBs > b.ioMBs;
        if (std::abs(a.cpuPct - b.cpuPct) > 0.05) return a.cpuPct > b.cpuPct;
        return a.workingSetBytes > b.workingSetBytes;
    });

    // Column Header
    float hy = r.top + 46.0f;
    brush_->SetColor(theme::kBgCardAlt);
    rt_->FillRectangle(D2D1::RectF(r.left + 12.0f, hy, r.right - 12.0f, hy + 26.0f), brush_);

    float innerW = (r.right - r.left) - 24.0f;
    float cPid = r.left + 20.0f;
    float cName = r.left + 90.0f;
    float cCpu = r.left + innerW * 0.48f;
    float cWs = r.left + innerW * 0.65f;
    float cPriv = r.left + innerW * 0.77f;
    float cThr = r.left + innerW * 0.87f;
    float cIo = r.left + innerW * 0.93f;

    d2d::drawText(rt_, brush_, fonts_.tiny, L"PID",      D2D1::RectF(cPid,  hy, cName, hy + 26.0f), theme::kTextMuted);
    d2d::drawText(rt_, brush_, fonts_.tiny, L"PROCESS",  D2D1::RectF(cName, hy, cCpu,  hy + 26.0f), theme::kTextMuted);
    d2d::drawText(rt_, brush_, fonts_.tiny, L"CPU %",    D2D1::RectF(cCpu,  hy, cWs,   hy + 26.0f), theme::kAccentCpu);
    d2d::drawText(rt_, brush_, fonts_.tiny, L"RAM (WS)", D2D1::RectF(cWs,   hy, cPriv, hy + 26.0f), theme::kAccentMem);
    d2d::drawText(rt_, brush_, fonts_.tiny, L"PRIVATE",  D2D1::RectF(cPriv, hy, cThr,  hy + 26.0f), theme::kTextMuted);
    d2d::drawText(rt_, brush_, fonts_.tiny, L"THREADS",  D2D1::RectF(cThr,  hy, cIo,   hy + 26.0f), theme::kTextMuted);
    d2d::drawText(rt_, brush_, fonts_.tiny, L"I/O MB/s", D2D1::RectF(cIo,   hy, r.right - 16.0f, hy + 26.0f), theme::kAccentStorage, DWRITE_TEXT_ALIGNMENT_TRAILING);

    float ry = hy + 30.0f;
    float rowH = 26.0f;
    wchar_t buf[64];

    for (size_t i = 0; i < procs.size() && ry + rowH < r.bottom - 10.0f; ++i) {
        const auto& p = procs[i];
        if (i % 2 == 1) {
            brush_->SetColor(theme::rgba(0x141C2A, 0.55f));
            rt_->FillRectangle(D2D1::RectF(r.left + 12.0f, ry, r.right - 12.0f, ry + rowH), brush_);
        }

        std::swprintf(buf, 64, L"%u", p.pid);
        d2d::drawText(rt_, brush_, fonts_.monoSmall, buf, D2D1::RectF(cPid, ry, cName, ry + rowH), theme::kTextMuted);
        d2d::drawText(rt_, brush_, fonts_.label, utf8ToWide(p.name), D2D1::RectF(cName, ry, cCpu - 8.0f, ry + rowH), theme::kTextPrimary);

        // CPU bar + %
        d2d::drawProgressBar(rt_, brush_, D2D1::RectF(cCpu, ry + 9.0f, cCpu + 70.0f, ry + 17.0f),
                             p.cpuPct, theme::loadColor(p.cpuPct, theme::kAccentCpu), theme::rgba(0x0B1018));
        std::swprintf(buf, 64, L"%.1f%%", p.cpuPct);
        d2d::drawText(rt_, brush_, fonts_.monoSmall, buf, D2D1::RectF(cCpu + 76.0f, ry, cWs - 6.0f, ry + rowH),
                      p.cpuPct > 25.0 ? theme::kAccentWarn : theme::kTextPrimary);

        std::swprintf(buf, 64, L"%.1f MB", static_cast<double>(p.workingSetBytes) / (1024.0 * 1024.0));
        d2d::drawText(rt_, brush_, fonts_.monoSmall, buf, D2D1::RectF(cWs, ry, cPriv - 6.0f, ry + rowH), theme::kTextPrimary);

        std::swprintf(buf, 64, L"%.1f MB", static_cast<double>(p.privateBytes) / (1024.0 * 1024.0));
        d2d::drawText(rt_, brush_, fonts_.monoSmall, buf, D2D1::RectF(cPriv, ry, cThr - 6.0f, ry + rowH), theme::kTextSecondary);

        std::swprintf(buf, 64, L"%u", p.threadCount);
        d2d::drawText(rt_, brush_, fonts_.monoSmall, buf, D2D1::RectF(cThr, ry, cIo - 6.0f, ry + rowH), theme::kTextSecondary);

        std::swprintf(buf, 64, L"%.2f", p.ioMBs);
        d2d::drawText(rt_, brush_, fonts_.monoSmall, buf, D2D1::RectF(cIo, ry, r.right - 16.0f, ry + rowH),
                      p.ioMBs > 1.0 ? theme::kAccentStorage : theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

        ry += rowH;
    }
}

void DashboardWindow::drawHudOverlayTab(float w, float h, const TelemetrySnapshot& s) {
    const float pad = 16.0f;
    float leftW = std::min(680.0f, (w - pad * 2.0f - 14.0f) * 0.56f);
    float rightW = (w - pad * 2.0f - 14.0f) - leftW;
    float cardH = h - 66.0f - pad;

    // ==================== LEFT CARD: SELECTABLE METRICS, PRESETS & LAYOUT ====================
    {
        D2D1_RECT_F r = D2D1::RectF(pad, 66.0f, pad + leftW, 66.0f + cardH);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentFps);

        d2d::drawText(rt_, brush_, fonts_.title, L"CUSTOMIZE IN-GAME HUD OVERLAY",
                      D2D1::RectF(r.left + 16.0f, r.top + 12.0f, r.right - 250.0f, r.top + 32.0f), theme::kTextPrimary);

        // Quick master toggle + HUD-only mode buttons in card header
        {
            D2D1_RECT_F b2 = D2D1::RectF(r.right - 134.0f, r.top + 10.0f, r.right - 14.0f, r.top + 34.0f);
            d2d::drawChip(rt_, brush_, fonts_.tiny, b2, L"Hide Window → HUD",
                          isHovered("hud_only") ? theme::rgba(0x14382B) : theme::kBgChip,
                          theme::kAccentFps, theme::kAccentFps);
            addHit(b2, "hud_only", [this]() {
                config_.overlayEnabled = true;
                config_.save();
                applyOverlayState();
                ShowWindow(hwnd_, SW_HIDE);
            });

            D2D1_RECT_F b1 = D2D1::RectF(r.right - 236.0f, r.top + 10.0f, r.right - 140.0f, r.top + 34.0f);
            bool on = config_.overlayEnabled;
            d2d::drawChip(rt_, brush_, fonts_.tiny, b1, on ? L"● OVERLAY ON" : L"○ OVERLAY OFF",
                          on ? theme::rgba(0x0D3326) : (isHovered("hud_tog2") ? theme::kBgChipHover : theme::kBgChip),
                          on ? theme::kAccentFps : theme::kTextSecondary,
                          on ? theme::kAccentFps : theme::kBorderBright);
            addHit(b1, "hud_tog2", [this]() {
                config_.overlayEnabled = !config_.overlayEnabled;
                config_.save();
                applyOverlayState();
                showToast(config_.overlayEnabled ? L"HUD Overlay Enabled (Ctrl+Shift+O)" : L"HUD Overlay Hidden");
            });
        }

        float cy = r.top + 46.0f;

        // 1. One-Click Presets
        d2d::drawText(rt_, brush_, fonts_.tiny, L"QUICK PRESETS",
                      D2D1::RectF(r.left + 16.0f, cy, r.right - 16.0f, cy + 16.0f), theme::kTextMuted);
        cy += 20.0f;
        {
            struct PresetSpec { const wchar_t* name; uint32_t mask; const char* id; };
            const PresetSpec presets[] = {
                { L"Minimal FPS",     HUD_PRESET_MINIMAL, "pre_min" },
                { L"Gaming Pro",      HUD_PRESET_GAMING,  "pre_gam" },
                { L"Thermal & Power", HUD_PRESET_THERMAL, "pre_thm" },
                { L"Full Bare-Metal", HUD_PRESET_ALL,     "pre_all" }
            };
            float pw = (leftW - 32.0f - 24.0f) / 4.0f;
            for (int i = 0; i < 4; ++i) {
                float px = r.left + 16.0f + i * (pw + 8.0f);
                D2D1_RECT_F pr = D2D1::RectF(px, cy, px + pw, cy + 30.0f);
                bool active = (config_.overlayMetricsMask == presets[i].mask);
                d2d::drawChip(rt_, brush_, fonts_.smallTxt, pr, presets[i].name,
                              active ? theme::rgba(0x113328) : (isHovered(presets[i].id) ? theme::kBgChipHover : theme::kBgChip),
                              active ? theme::kAccentFps : theme::kTextPrimary,
                              active ? theme::kAccentFps : theme::kBorderBright);
                uint32_t targetMask = presets[i].mask;
                addHit(pr, presets[i].id, [this, targetMask]() {
                    config_.overlayMetricsMask = targetMask;
                    config_.save();
                    applyOverlayState();
                });
            }
            cy += 42.0f;
        }

        // 2. Selectable Metrics Grid (15 independent toggles!)
        d2d::drawText(rt_, brush_, fonts_.tiny, L"SELECTABLE METRICS (CLICK TO TOGGLE LIVE IN OVERLAY)",
                      D2D1::RectF(r.left + 16.0f, cy, r.right - 16.0f, cy + 16.0f), theme::kAccentCpu);
        cy += 22.0f;

        struct MetricToggle {
            OverlayMetricFlag flag;
            const wchar_t* label;
            const char* id;
            D2D1_COLOR_F accent;
        };
        const MetricToggle metrics[] = {
            { HUD_FPS,             L"Game FPS & Frametime",  "m_fps",   theme::kAccentFps },
            { HUD_FPS_LOWS,        L"1% / 0.1% Lows & P99",  "m_lows",  theme::kAccentFps },
            { HUD_FRAMETIME_GRAPH, L"Frametime Oscilloscope","m_graph", theme::kAccentFps },
            { HUD_GPU_LOAD_TEMP,   L"GPU Load % & Temp",     "m_gpu",   theme::kAccentGpu },
            { HUD_GPU_HOTSPOT,     L"GPU Hotspot Temp",      "m_ghs",   theme::kAccentGpu },
            { HUD_GPU_CLOCKS,      L"GPU Core & Mem Clocks", "m_gclk",  theme::kAccentGpu },
            { HUD_GPU_POWER_FAN,   L"GPU Power, mV & Fan",   "m_gpwr",  theme::kAccentGpu },
            { HUD_VRAM,            L"Dedicated VRAM Usage",  "m_vram",  theme::kAccentGpu },
            { HUD_CPU_LOAD_TEMP,   L"CPU Load % & Temp",     "m_cpu",   theme::kAccentCpu },
            { HUD_CPU_CLOCKS,      L"CPU Boost Clocks",      "m_cclk",  theme::kAccentCpu },
            { HUD_CPU_POWER,       L"CPU Package Power (W)", "m_cpwr",  theme::kAccentCpu },
            { HUD_CPU_CORES,       L"Per-Core Mini Bars",    "m_cores", theme::kAccentCpu },
            { HUD_RAM,             L"System RAM Usage",      "m_ram",   theme::kAccentMem },
            { HUD_DISK,            L"Disk Read / Write I/O", "m_disk",  theme::kAccentStorage },
            { HUD_NETWORK,         L"Network Speed & Ping",  "m_net",   theme::kAccentNet },
            { HUD_NPU,             L"AI NPU Load (Auto)",    "m_npu",   theme::kAccentNpu }
        };

        const int cols = 3;
        const float mgap = 8.0f;
        const float mw = (leftW - 32.0f - mgap * (cols - 1)) / cols;
        const float mh = 34.0f;

        for (size_t i = 0; i < ARRAYSIZE(metrics); ++i) {
            int cc = static_cast<int>(i) % cols;
            int rr = static_cast<int>(i) / cols;
            float mx = r.left + 16.0f + cc * (mw + mgap);
            float my = cy + rr * (mh + mgap);
            D2D1_RECT_F mr = D2D1::RectF(mx, my, mx + mw, my + mh);

            bool on = config_.hasHudMetric(metrics[i].flag);
            bool hov = isHovered(metrics[i].id);
            D2D1_COLOR_F accent = metrics[i].accent;
            D2D1_COLOR_F bg = on ? D2D1_COLOR_F{ accent.r * 0.14f + 0.06f, accent.g * 0.14f + 0.08f, accent.b * 0.14f + 0.11f, 1.0f }
                                 : (hov ? theme::kBgChipHover : theme::kBgCardAlt);
            D2D1_COLOR_F bd = on ? accent : theme::kBorder;

            d2d::drawRoundedCard(rt_, brush_, mr, 7.0f, bg, bd);

            // Status check badge on left
            D2D1_RECT_F chk = D2D1::RectF(mr.left + 8.0f, mr.top + 9.0f, mr.left + 24.0f, mr.top + 25.0f);
            brush_->SetColor(on ? accent : theme::rgba(0x1E2A3D));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(chk, 4.0f, 4.0f), brush_);
            if (on) {
                d2d::drawText(rt_, brush_, fonts_.tiny, L"✓", chk, theme::rgba(0x090C12), DWRITE_TEXT_ALIGNMENT_CENTER);
            }

            d2d::drawText(rt_, brush_, fonts_.smallTxt, metrics[i].label,
                          D2D1::RectF(mr.left + 30.0f, mr.top, mr.right - 6.0f, mr.bottom),
                          on ? theme::kTextPrimary : theme::kTextMuted);

            OverlayMetricFlag fl = metrics[i].flag;
            addHit(mr, metrics[i].id, [this, fl]() {
                config_.toggleHudMetric(fl);
                config_.save();
                applyOverlayState();
            });
        }

        cy += ((ARRAYSIZE(metrics) + cols - 1) / cols) * (mh + mgap) + 14.0f;

        // 3. Layout, Position & Opacity Controls
        d2d::drawText(rt_, brush_, fonts_.tiny, L"LAYOUT, POSITION & TRANSPARENCY",
                      D2D1::RectF(r.left + 16.0f, cy, r.right - 16.0f, cy + 16.0f), theme::kTextMuted);
        cy += 22.0f;

        auto pillBtn = [&](float x, float y, float bw, const wchar_t* lbl, bool active, const std::string& id, std::function<void()> fn) {
            D2D1_RECT_F br = D2D1::RectF(x, y, x + bw, y + 28.0f);
            d2d::drawChip(rt_, brush_, fonts_.smallTxt, br, lbl,
                          active ? theme::rgba(0x162C42) : (isHovered(id) ? theme::kBgChipHover : theme::kBgChip),
                          active ? theme::kAccentCpu : theme::kTextSecondary,
                          active ? theme::kAccentCpu : theme::kBorder);
            addHit(br, id, std::move(fn));
        };

        // Row A: Style + Corner
        d2d::drawText(rt_, brush_, fonts_.smallTxt, L"Style", D2D1::RectF(r.left + 16.0f, cy, r.left + 72.0f, cy + 28.0f), theme::kTextSecondary);
        pillBtn(r.left + 76.0f,  cy, 88.0f, L"Full Card",   !config_.overlayCompact, "h_full", [this]() { config_.overlayCompact = false; config_.save(); applyOverlayState(); });
        pillBtn(r.left + 170.0f, cy, 98.0f, L"Compact Bar",  config_.overlayCompact, "h_comp", [this]() { config_.overlayCompact = true;  config_.save(); applyOverlayState(); });

        d2d::drawText(rt_, brush_, fonts_.smallTxt, L"Corner", D2D1::RectF(r.left + 292.0f, cy, r.left + 348.0f, cy + 28.0f), theme::kTextSecondary);
        const wchar_t* corners[] = { L"TL", L"TR", L"BL", L"BR" };
        for (int i = 0; i < 4; ++i) {
            pillBtn(r.left + 350.0f + i * 48.0f, cy, 42.0f, corners[i], config_.overlayCorner == i, "h_c_" + std::to_string(i), [this, i]() {
                config_.overlayCorner = i; config_.save(); applyOverlayState();
            });
        }
        cy += 38.0f;

        // Row B: Opacity + RTSS Exclusive-Fullscreen Sync
        d2d::drawText(rt_, brush_, fonts_.smallTxt, L"Opacity", D2D1::RectF(r.left + 16.0f, cy, r.left + 72.0f, cy + 28.0f), theme::kTextSecondary);
        const uint8_t alphas[] = { 175, 210, 238, 250 };
        const wchar_t* aLbls[] = { L"68%", L"82%", L"93%", L"98%" };
        int closestAlphaIdx = 2;
        int closestAlphaDiff = 999;
        for (int i = 0; i < 4; ++i) {
            int diff = std::abs(static_cast<int>(config_.overlayAlpha) - static_cast<int>(alphas[i]));
            if (diff < closestAlphaDiff) { closestAlphaDiff = diff; closestAlphaIdx = i; }
        }
        for (int i = 0; i < 4; ++i) {
            uint8_t a = alphas[i];
            bool act = (i == closestAlphaIdx);
            pillBtn(r.left + 76.0f + i * 58.0f, cy, 52.0f, aLbls[i], act, "h_a_" + std::to_string(i), [this, a]() {
                config_.overlayAlpha = a; config_.save(); applyOverlayState();
            });
        }
        pillBtn(r.left + 324.0f, cy, 134.0f, config_.overlayRtssSync ? L"RTSS FSE: Auto" : L"RTSS FSE: OFF",
                config_.overlayRtssSync, "h_rtss", [this]() {
            config_.overlayRtssSync = !config_.overlayRtssSync; config_.save(); applyOverlayState();
        });

        std::wstring engTip = overlay_.isUsingDirectComposition()
            ? L"Engine: DirectComposition MPO (Borderless & Fullscreen Optimizations) · Ctrl+Shift+O / P"
            : L"Engine: Layered Fallback · Hotkeys: Ctrl+Shift+O (Toggle) · Ctrl+Shift+P (Corner/Bar)";
        d2d::drawText(rt_, brush_, fonts_.monoTiny, engTip,
                      D2D1::RectF(r.left + 16.0f, r.bottom - 26.0f, r.right - 16.0f, r.bottom - 8.0f), theme::kTextMuted);
    }

    // ==================== RIGHT CARD: LIVE WYSIWYG HUD PREVIEW ====================
    {
        float rx0 = pad + leftW + 14.0f;
        D2D1_RECT_F r = D2D1::RectF(rx0, 66.0f, rx0 + rightW, 66.0f + cardH);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentCpu);

        d2d::drawText(rt_, brush_, fonts_.title, L"LIVE OVERLAY PREVIEW (1:1 SCALE)",
                      D2D1::RectF(r.left + 16.0f, r.top + 12.0f, r.right - 16.0f, r.top + 32.0f), theme::kTextPrimary);

        // Simulated game viewport canvas
        D2D1_RECT_F stage = D2D1::RectF(r.left + 16.0f, r.top + 42.0f, r.right - 16.0f, r.bottom - 56.0f);
        d2d::drawRoundedCard(rt_, brush_, stage, 8.0f, theme::rgba(0x06090F), theme::kBorder);

        // Subtle viewport grid lines so transparency/opacity is visually obvious!
        brush_->SetColor(theme::rgba(0x1A2538, 0.35f));
        for (float gx = stage.left + 28.0f; gx < stage.right; gx += 28.0f) {
            rt_->DrawLine(D2D1::Point2F(gx, stage.top + 2.0f), D2D1::Point2F(gx, stage.bottom - 2.0f), brush_, 1.0f);
        }
        for (float gy = stage.top + 28.0f; gy < stage.bottom; gy += 28.0f) {
            rt_->DrawLine(D2D1::Point2F(stage.left + 2.0f, gy), D2D1::Point2F(stage.right - 2.0f, gy), brush_, 1.0f);
        }

        // Measure & render exact live HUD centered inside stage (clamped if compact strip exceeds stage width)
        int hudW = 308, hudH = 220;
        OverlayWindow::measureSize(s, config_, hudW, hudH);
        float stageW = stage.right - stage.left;
        float stageH = stage.bottom - stage.top;
        float drawW = static_cast<float>(hudW);
        float drawH = static_cast<float>(hudH);
        float scale = 1.0f;
        if (drawW > stageW - 24.0f) scale = std::min(scale, (stageW - 24.0f) / drawW);
        if (drawH > stageH - 24.0f) scale = std::min(scale, (stageH - 24.0f) / drawH);

        float ox = stage.left + (stageW - drawW * scale) * 0.5f;
        float oy = stage.top + (stageH - drawH * scale) * 0.5f;

        D2D1_MATRIX_3X2_F prevXf;
        rt_->GetTransform(&prevXf);
        if (scale < 0.999f) {
            rt_->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale, D2D1::Point2F(ox, oy)) * prevXf);
        }
        OverlayWindow::renderHud(d2dFactory_, rt_, brush_, fonts_, s, config_, ox, oy, drawW, drawH);
        rt_->SetTransform(prevXf);

        // Footer metadata pill
        int enabledCount = 0;
        for (int b = 0; b < 16; ++b) if (config_.overlayMetricsMask & (1u << b)) ++enabledCount;
        wchar_t meta[128];
        std::swprintf(meta, 128, L"Size: %d × %d px  ·  %d / 16 Metrics  ·  %ls",
                      hudW, hudH, enabledCount,
                      overlay_.isUsingDirectComposition() ? L"DComp MPO · Topmost" : L"Layered · Topmost");
        d2d::drawText(rt_, brush_, fonts_.monoSmall, meta,
                      D2D1::RectF(r.left + 16.0f, r.bottom - 44.0f, r.right - 16.0f, r.bottom - 14.0f),
                      theme::kAccentFps, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
}

void DashboardWindow::drawSettingsTab(float w, float h, const TelemetrySnapshot& s) {
    const float pad = 16.0f;
    float colW = (w - pad * 2.0f - 14.0f) * 0.5f;
    float cardH = h - 66.0f - pad;

    // Left Card: Interactive Preferences & Actions
    {
        D2D1_RECT_F r = D2D1::RectF(pad, 66.0f, pad + colW, 66.0f + cardH);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentCpu);
        d2d::drawText(rt_, brush_, fonts_.title, L"PREFERENCES, HUD OVERLAY & EXPORT",
                      D2D1::RectF(r.left + 16.0f, r.top + 12.0f, r.right - 16.0f, r.top + 32.0f), theme::kTextPrimary);

        float cy = r.top + 48.0f;
        auto drawOptRow = [&](const wchar_t* label, auto drawControls) {
            d2d::drawText(rt_, brush_, fonts_.label, label, D2D1::RectF(r.left + 16.0f, cy, r.left + 210.0f, cy + 30.0f), theme::kTextSecondary);
            drawControls(r.left + 215.0f, cy);
            cy += 42.0f;
        };

        auto optBtn = [&](float x, float y, float bw, const wchar_t* lbl, bool active, const std::string& id, std::function<void()> fn) {
            D2D1_RECT_F br = D2D1::RectF(x, y, x + bw, y + 28.0f);
            d2d::drawChip(rt_, brush_, fonts_.smallTxt, br, lbl,
                          active ? theme::rgba(0x162C42) : (isHovered(id) ? theme::kBgChipHover : theme::kBgChip),
                          active ? theme::kAccentCpu : theme::kTextSecondary,
                          active ? theme::kAccentCpu : theme::kBorder);
            addHit(br, id, std::move(fn));
        };

        // Polling Rate
        drawOptRow(L"Sensor Polling Rate", [&](float x, float y) {
            const uint32_t rates[] = { 250, 500, 1000 };
            const wchar_t* labels[] = { L"250 ms", L"500 ms", L"1000 ms" };
            for (int i = 0; i < 3; ++i) {
                uint32_t ms = rates[i];
                optBtn(x + i * 82.0f, y, 76.0f, labels[i], config_.pollIntervalMs == ms, "poll_" + std::to_string(ms), [this, ms]() {
                    config_.pollIntervalMs = ms;
                    config_.save();
                    engine_.setPollIntervalMs(ms);
                    showToast(L"Polling rate updated");
                });
            }
        });

        // Temperature Unit
        drawOptRow(L"Temperature Unit", [&](float x, float y) {
            optBtn(x, y, 92.0f, L"Celsius (°C)", !config_.useFahrenheit, "unit_c", [this]() {
                config_.useFahrenheit = false; config_.save();
            });
            optBtn(x + 98.0f, y, 108.0f, L"Fahrenheit (°F)", config_.useFahrenheit, "unit_f", [this]() {
                config_.useFahrenheit = true; config_.save();
            });
        });

        // HUD Overlay Toggle
        drawOptRow(L"In-Game HUD Overlay", [&](float x, float y) {
            optBtn(x, y, 88.0f, L"Enabled", config_.overlayEnabled, "hud_on", [this]() {
                config_.overlayEnabled = true; config_.save(); applyOverlayState();
            });
            optBtn(x + 94.0f, y, 88.0f, L"Hidden", !config_.overlayEnabled, "hud_off", [this]() {
                config_.overlayEnabled = false; config_.save(); applyOverlayState();
            });
        });

        // HUD Corner
        drawOptRow(L"HUD Screen Corner", [&](float x, float y) {
            const wchar_t* corners[] = { L"Top-L", L"Top-R", L"Bot-L", L"Bot-R" };
            for (int i = 0; i < 4; ++i) {
                optBtn(x + i * 64.0f, y, 58.0f, corners[i], config_.overlayCorner == i, "hc_" + std::to_string(i), [this, i]() {
                    config_.overlayCorner = i; config_.save(); applyOverlayState();
                });
            }
        });

        // HUD Layout Mode
        drawOptRow(L"HUD Layout Style", [&](float x, float y) {
            optBtn(x, y, 96.0f, L"Full Card", !config_.overlayCompact, "hl_full", [this]() {
                config_.overlayCompact = false; config_.save(); applyOverlayState();
            });
            optBtn(x + 102.0f, y, 106.0f, L"Compact Bar", config_.overlayCompact, "hl_comp", [this]() {
                config_.overlayCompact = true; config_.save(); applyOverlayState();
            });
        });

        // Window Behavior
        drawOptRow(L"Window Behavior", [&](float x, float y) {
            optBtn(x, y, 114.0f, config_.alwaysOnTop ? L"On Top: ON" : L"On Top: OFF", config_.alwaysOnTop, "w_top", [this]() {
                config_.alwaysOnTop = !config_.alwaysOnTop; config_.save(); applyAlwaysOnTop();
            });
            optBtn(x + 120.0f, y, 128.0f, config_.minimizeToTray ? L"Close→Tray: ON" : L"Close→Tray: OFF", config_.minimizeToTray, "w_tray", [this]() {
                config_.minimizeToTray = !config_.minimizeToTray; config_.save();
            });
        });

        // Actions
        cy += 8.0f;
        D2D1_RECT_F expBtn = D2D1::RectF(r.left + 16.0f, cy, r.left + 216.0f, cy + 34.0f);
        d2d::drawChip(rt_, brush_, fonts_.labelBold, expBtn, L"Export JSON Telemetry",
                      isHovered("act_json") ? theme::rgba(0x12382D) : theme::rgba(0x0D2821),
                      theme::kAccentFps, theme::kAccentFps);
        addHit(expBtn, "act_json", [this]() {
            std::time_t t = std::time(nullptr);
            std::tm tmBuf{};
            localtime_s(&tmBuf, &t);
            std::ostringstream oss;
            oss << getDocsPath() << "\\PulseMon_Snapshot_" << std::put_time(&tmBuf, "%Y%m%d_%H%M%S") << ".json";
            if (engine_.exportSnapshotJson(oss.str())) {
                showToast(L"Exported JSON Snapshot to Documents!");
            } else {
                showToast(L"Failed to export JSON snapshot");
            }
        });

        D2D1_RECT_F benchBtn = D2D1::RectF(r.left + 228.0f, cy, r.left + 448.0f, cy + 34.0f);
        bool rec = s.fps.benchmarkRecording;
        d2d::drawChip(rt_, brush_, fonts_.labelBold, benchBtn,
                      rec ? L"■ Stop Benchmark CSV" : L"● Start Frametime CSV",
                      rec ? theme::rgba(0x45121A) : theme::kBgChip,
                      rec ? theme::kAccentDanger : theme::kTextPrimary,
                      rec ? theme::kAccentDanger : theme::kBorderBright);
        addHit(benchBtn, "act_bench2", [this]() {
            bool on = engine_.toggleBenchmarkRecording();
            showToast(on ? L"Recording frametimes to Documents CSV..." : L"Benchmark CSV saved!");
        });

        cy += 52.0f;
        d2d::drawText(rt_, brush_, fonts_.tiny, L"GLOBAL HOTKEYS (WORK IN-GAME)",
                      D2D1::RectF(r.left + 16.0f, cy, r.right - 16.0f, cy + 16.0f), theme::kAccentCpu);
        cy += 20.0f;
        d2d::drawText(rt_, brush_, fonts_.monoSmall, L"Ctrl + Shift + O   Toggle Click-Through HUD Overlay",
                      D2D1::RectF(r.left + 16.0f, cy, r.right - 16.0f, cy + 18.0f), theme::kTextSecondary);
        cy += 20.0f;
        d2d::drawText(rt_, brush_, fonts_.monoSmall, L"Ctrl + Shift + P   Cycle HUD Screen Corner / Compact Bar",
                      D2D1::RectF(r.left + 16.0f, cy, r.right - 16.0f, cy + 18.0f), theme::kTextSecondary);
        cy += 20.0f;
        d2d::drawText(rt_, brush_, fonts_.monoSmall, L"Ctrl + Shift + R   Start / Stop Frametime Benchmark CSV",
                      D2D1::RectF(r.left + 16.0f, cy, r.right - 16.0f, cy + 18.0f), theme::kTextSecondary);
    }

    // Right Card: Bare-Metal Telemetry Provider Matrix
    {
        D2D1_RECT_F r = D2D1::RectF(pad + colW + 14.0f, 66.0f, w - pad, 66.0f + cardH);
        d2d::drawRoundedCard(rt_, brush_, r, 10.0f, theme::kBgCard, theme::kBorder, &theme::kAccentFps);
        d2d::drawText(rt_, brush_, fonts_.title, L"BARE-METAL TELEMETRY DIAGNOSTICS",
                      D2D1::RectF(r.left + 16.0f, r.top + 12.0f, r.right - 16.0f, r.top + 32.0f), theme::kTextPrimary);

        float cy = r.top + 48.0f;
        auto diagRow = [&](const wchar_t* name, bool ok, const std::wstring& detail) {
            D2D1_RECT_F rowR = D2D1::RectF(r.left + 14.0f, cy, r.right - 14.0f, cy + 32.0f);
            d2d::drawRoundedCard(rt_, brush_, rowR, 6.0f, theme::kBgCardAlt, theme::kBorder);
            brush_->SetColor(ok ? theme::kAccentFps : theme::kAccentWarn);
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rowR.left + 14.0f, cy + 16.0f), 4.0f, 4.0f), brush_);
            d2d::drawText(rt_, brush_, fonts_.labelBold, name, D2D1::RectF(rowR.left + 26.0f, cy, rowR.left + 215.0f, cy + 32.0f), theme::kTextPrimary);
            d2d::drawText(rt_, brush_, fonts_.monoSmall, detail, D2D1::RectF(rowR.left + 215.0f, cy, rowR.right - 12.0f, cy + 32.0f),
                          ok ? theme::kAccentFps : theme::kTextSecondary, DWRITE_TEXT_ALIGNMENT_TRAILING);
            cy += 38.0f;
        };

        diagRow(L"CPUID Bare-Metal",     s.status.cpuidOk,      s.status.cpuidOk ? L"ACTIVE" : L"FAILED");
        diagRow(L"SMBIOS Firmware Table",s.status.smbiosOk,     s.status.smbiosOk ? L"ACTIVE (RSMB)" : L"LIMITED");
        diagRow(L"NTAPI Kernel Timers",  s.status.ntapiOk,      s.status.ntapiOk ? L"ACTIVE (ntdll)" : L"FALLBACK");
        diagRow(L"Hardware APERF/MPERF", s.status.aperfMperfOk, s.status.aperfMperfOk ? L"ACTIVE (Boost MHz)" : L"PowerProf");
        diagRow(L"GPU Bare-Metal",       !s.gpus.empty(),       utf8ToWide(s.status.gpuBackends));
        diagRow(L"AI NPU Accelerator",   s.npu.present,         s.npu.present ? utf8ToWide(s.npu.name) : L"Not Present on System");
        diagRow(L"Kernel ETW Game FPS",  s.status.etwFpsOk,     s.status.etwFpsOk ? L"ACTIVE (DX/VK/GL)" : L"Run Admin to Enable");
        diagRow(L"RTSS Shared Memory",   s.status.rtssShmFound, s.status.rtssShmFound ? L"CONNECTED" : L"Not Running");
        diagRow(L"Windows EMI RAPL",     s.status.emiRaplOk,    s.status.emiRaplOk ? L"ACTIVE (Watts)" : L"Not Exposed by CPU");
        diagRow(L"HWiNFO / LHM Bridge",  s.status.hwinfoShmFound || s.status.lhmWmiFound,
                s.status.hwinfoShmFound ? L"HWiNFO SHM2" : (s.status.lhmWmiFound ? L"LHM WMI" : L"Standby (Auto-Detect)"));
        diagRow(L"PawnIO Signed Driver", s.status.pawnIoDetected, s.status.pawnIoDetected ? L"DETECTED" : L"Not Installed");

        if (!s.hw.isAdmin && cy + 40.0f < r.bottom - 10.0f) {
            D2D1_RECT_F er = D2D1::RectF(r.left + 14.0f, cy + 6.0f, r.right - 14.0f, cy + 40.0f);
            d2d::drawChip(rt_, brush_, fonts_.labelBold, er,
                          L"⚡ Restart PulseMon as Administrator for Full Kernel ETW FPS",
                          isHovered("diag_elev") ? theme::rgba(0x45310E) : theme::rgba(0x2B1F0A),
                          theme::kAccentWarn, theme::kAccentWarn);
            addHit(er, "diag_elev", [this]() {
                if (TrayIcon::relaunchElevated(hwnd_)) {
                    exiting_ = true;
                    DestroyWindow(hwnd_);
                }
            });
        }
    }
}

void DashboardWindow::drawToast(float w, float h) {
    if (toastMsg_.empty() || GetTickCount64() > toastUntilMs_) return;
    float tw = 340.0f;
    float th = 36.0f;
    D2D1_RECT_F tr = D2D1::RectF(w - tw - 20.0f, h - th - 20.0f, w - 20.0f, h - 20.0f);
    d2d::drawRoundedCard(rt_, brush_, tr, 8.0f, theme::rgba(0x112536, 0.96f), theme::kAccentCpu);
    d2d::drawText(rt_, brush_, fonts_.labelBold, toastMsg_, tr, theme::kTextPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
}

int DashboardWindow::runMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

bool DashboardWindow::captureToPng(const std::wstring& path) {
    if (!d2dFactory_) return false;
    latestSnap_ = engine_.getSnapshot();

    const UINT w = 1280;
    const UINT h = 800;
    bool saved = false;

    IWICImagingFactory* wic = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IWICImagingFactory, reinterpret_cast<void**>(&wic))) && wic) {
        IWICBitmap* wicBmp = nullptr;
        if (SUCCEEDED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &wicBmp)) && wicBmp) {
            D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f, 96.0f);
            ID2D1RenderTarget* wicRt = nullptr;
            if (SUCCEEDED(d2dFactory_->CreateWicBitmapRenderTarget(wicBmp, props, &wicRt)) && wicRt) {
                ID2D1SolidColorBrush* wicBrush = nullptr;
                wicRt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                if (SUCCEEDED(wicRt->CreateSolidColorBrush(theme::kTextPrimary, &wicBrush)) && wicBrush) {
                    ID2D1RenderTarget* prevRt = rt_;
                    ID2D1SolidColorBrush* prevBrush = brush_;
                    rt_ = wicRt;
                    brush_ = wicBrush;

                    hitTargets_.clear();
                    rt_->BeginDraw();
                    rt_->Clear(theme::kBgCanvas);
                    drawHeader(static_cast<float>(w), latestSnap_);
                    switch (activeTab_) {
                        case DashboardTab::Overview:     drawOverviewTab(static_cast<float>(w), static_cast<float>(h), latestSnap_); break;
                        case DashboardTab::CpuCores:     drawCpuCoresTab(static_cast<float>(w), static_cast<float>(h), latestSnap_); break;
                        case DashboardTab::GpusHardware: drawGpusHardwareTab(static_cast<float>(w), static_cast<float>(h), latestSnap_); break;
                        case DashboardTab::Processes:    drawProcessesTab(static_cast<float>(w), static_cast<float>(h), latestSnap_); break;
                        case DashboardTab::HudOverlay:   drawHudOverlayTab(static_cast<float>(w), static_cast<float>(h), latestSnap_); break;
                        case DashboardTab::Settings:     drawSettingsTab(static_cast<float>(w), static_cast<float>(h), latestSnap_); break;
                    }
                    rt_->EndDraw();

                    rt_ = prevRt;
                    brush_ = prevBrush;
                    wicBrush->Release();

                    IWICStream* stream = nullptr;
                    if (SUCCEEDED(wic->CreateStream(&stream)) && stream) {
                        if (SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) {
                            IWICBitmapEncoder* enc = nullptr;
                            if (SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && enc) {
                                if (SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache))) {
                                    IWICBitmapFrameEncode* frame = nullptr;
                                    if (SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && frame) {
                                        if (SUCCEEDED(frame->Initialize(nullptr)) &&
                                            SUCCEEDED(frame->SetSize(w, h))) {
                                            WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
                                            frame->SetPixelFormat(&fmt);
                                            if (SUCCEEDED(frame->WriteSource(wicBmp, nullptr)) &&
                                                SUCCEEDED(frame->Commit()) &&
                                                SUCCEEDED(enc->Commit())) {
                                                saved = true;
                                            }
                                        }
                                        frame->Release();
                                    }
                                }
                                enc->Release();
                            }
                        }
                        stream->Release();
                    }
                }
                wicRt->Release();
            }
            wicBmp->Release();
        }
        wic->Release();
    }
    return saved;
}

bool DashboardWindow::captureOverlayToPng(const std::wstring& path, const AppConfig& overrideCfg) {
    latestSnap_ = engine_.getSnapshot();
    return overlay_.captureToPng(path, latestSnap_, overrideCfg);
}

} // namespace pm
