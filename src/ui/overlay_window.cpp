#include "ui/overlay_window.h"

#include <cstdio>
#include <cwchar>
#include <cmath>
#include <algorithm>

namespace pm {

namespace {
const wchar_t* kOverlayClassName = L"PulseMonOverlayWindowClass";
}

OverlayWindow::~OverlayWindow() {
    destroy();
}

LRESULT CALLBACK OverlayWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool OverlayWindow::create(HINSTANCE hInst, ID2D1Factory* d2dFactory, IDWriteFactory* dwFactory) {
    d2dFactory_ = d2dFactory;
    dwFactory_ = dwFactory;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &OverlayWindow::wndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kOverlayClassName;
    RegisterClassExW(&wc);

    DWORD exStyle = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    hwnd_ = CreateWindowExW(exStyle, kOverlayClassName, L"PulseMon HUD",
                            WS_POPUP, 16, 16, 300, 220,
                            nullptr, nullptr, hInst, nullptr);
    if (!hwnd_) return false;

    fonts_.init(dwFactory_);

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f,
        D2D1_RENDER_TARGET_USAGE_NONE,
        D2D1_FEATURE_LEVEL_DEFAULT);

    if (FAILED(d2dFactory_->CreateDCRenderTarget(&props, &dcRt_)) || !dcRt_) {
        destroy();
        return false;
    }

    dcRt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    dcRt_->CreateSolidColorBrush(theme::kTextPrimary, &brush_);
    return true;
}

void OverlayWindow::destroy() {
    releaseSurface();
    if (brush_) { brush_->Release(); brush_ = nullptr; }
    if (dcRt_)  { dcRt_->Release(); dcRt_ = nullptr; }
    fonts_.release();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    visible_ = false;
}

void OverlayWindow::setVisible(bool visible) {
    visible_ = visible;
    if (hwnd_) {
        ShowWindow(hwnd_, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
    }
}

void OverlayWindow::ensureSurface(int width, int height) {
    if (surfW_ == width && surfH_ == height && memDc_ && dibBmp_) return;
    releaseSurface();

    HDC screenDc = GetDC(nullptr);
    memDc_ = CreateCompatibleDC(screenDc);
    ReleaseDC(nullptr, screenDc);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    dibBmp_ = CreateDIBSection(memDc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dibBmp_) {
        oldBmp_ = SelectObject(memDc_, dibBmp_);
        surfW_ = width;
        surfH_ = height;
    }
}

void OverlayWindow::releaseSurface() {
    if (memDc_ && oldBmp_) {
        SelectObject(memDc_, oldBmp_);
        oldBmp_ = nullptr;
    }
    if (dibBmp_) { DeleteObject(dibBmp_); dibBmp_ = nullptr; }
    if (memDc_)  { DeleteDC(memDc_); memDc_ = nullptr; }
    surfW_ = surfH_ = 0;
}

void OverlayWindow::renderCompact(const TelemetrySnapshot& snap, const AppConfig& cfg, float w, float h) {
    float bgAlpha = static_cast<float>(cfg.overlayAlpha) / 255.0f;
    D2D1_RECT_F card = D2D1::RectF(1.0f, 1.0f, w - 1.0f, h - 1.0f);
    D2D1_COLOR_F bg = theme::rgba(0x090D14, bgAlpha * 0.90f);
    D2D1_COLOR_F brd = theme::rgba(0x2A3B54, bgAlpha);
    d2d::drawRoundedCard(dcRt_, brush_, card, 8.0f, bg, brd, &theme::kAccentFps);

    wchar_t buf[128];
    float x = 12.0f;

    auto drawSeg = [&](const wchar_t* tag, const std::wstring& val, const D2D1_COLOR_F& col, float segW) {
        d2d::drawText(dcRt_, brush_, fonts_.tiny, tag, D2D1::RectF(x, 4.0f, x + 32.0f, h - 4.0f), col);
        d2d::drawText(dcRt_, brush_, fonts_.monoSmall, val, D2D1::RectF(x + 31.0f, 4.0f, x + segW, h - 4.0f), theme::kTextPrimary);
        x += segW + 6.0f;
        if (x < w - 20.0f) {
            brush_->SetColor(theme::rgba(0x28364A, 0.7f));
            dcRt_->DrawLine(D2D1::Point2F(x - 4.0f, 8.0f), D2D1::Point2F(x - 4.0f, h - 8.0f), brush_, 1.0f);
        }
    };

    // FPS
    if (snap.fps.active) {
        std::swprintf(buf, 128, L"%.0f (1%% %.0f) %.1fms", snap.fps.fps, snap.fps.fps1PctLow, snap.fps.frametimeMs);
    } else {
        std::swprintf(buf, 128, L"-- (%.0fHz)", snap.fps.displayRefreshHz);
    }
    drawSeg(L"FPS", buf, theme::kAccentFps, 152.0f);

    // GPU
    if (snap.primaryGpuIndex >= 0 && snap.primaryGpuIndex < static_cast<int>(snap.gpus.size())) {
        const auto& g = snap.gpus[snap.primaryGpuIndex];
        std::wstring tStr = g.hasTempEdge ? theme::fmtTemp(g.tempEdgeC, cfg.useFahrenheit) : L"--";
        std::swprintf(buf, 128, L"%.0f%% %ls %.1fG", g.usagePct, tStr.c_str(),
                      static_cast<double>(g.vramDedicatedUsed) / (1024.0 * 1024.0 * 1024.0));
        drawSeg(L"GPU", buf, theme::kAccentGpu, 146.0f);
    }

    // CPU
    std::wstring ct = snap.cpu.hasTemp ? theme::fmtTemp(snap.cpu.tempC, cfg.useFahrenheit) : L"--";
    std::swprintf(buf, 128, L"%.0f%% %ls %.2fGHz", snap.cpu.totalUsagePct, ct.c_str(), snap.cpu.avgClockMhz / 1000.0);
    drawSeg(L"CPU", buf, theme::kAccentCpu, 160.0f);

    // RAM
    std::swprintf(buf, 128, L"%.1f/%.0fG",
                  static_cast<double>(snap.mem.usedPhysical) / (1024.0 * 1024.0 * 1024.0),
                  static_cast<double>(snap.mem.totalPhysical) / (1024.0 * 1024.0 * 1024.0));
    drawSeg(L"RAM", buf, theme::kAccentMem, 108.0f);

    // Ping
    if (snap.net.hasPing) {
        std::swprintf(buf, 128, L"%.0fms", snap.net.pingMs);
    } else {
        std::swprintf(buf, 128, L"--");
    }
    d2d::drawText(dcRt_, brush_, fonts_.tiny, L"NET", D2D1::RectF(x, 4.0f, x + 30.0f, h - 4.0f), theme::kAccentNet);
    d2d::drawText(dcRt_, brush_, fonts_.monoSmall, buf, D2D1::RectF(x + 30.0f, 4.0f, w - 8.0f, h - 4.0f), theme::kTextPrimary);
}

void OverlayWindow::renderFull(const TelemetrySnapshot& snap, const AppConfig& cfg, float w, float h) {
    float bgAlpha = static_cast<float>(cfg.overlayAlpha) / 255.0f;
    D2D1_RECT_F card = D2D1::RectF(1.0f, 1.0f, w - 1.0f, h - 1.0f);
    D2D1_COLOR_F bg = theme::rgba(0x090D14, bgAlpha * 0.91f);
    D2D1_COLOR_F brd = theme::rgba(0x283850, bgAlpha);
    d2d::drawRoundedCard(dcRt_, brush_, card, 10.0f, bg, brd, &theme::kAccentFps);

    float y = 10.0f;
    const float lx = 12.0f;
    const float rx = w - 12.0f;
    wchar_t buf[128];

    // Header row: PULSEMON + FPS / Bench Indicator
    d2d::drawText(dcRt_, brush_, fonts_.tiny, L"PULSEMON HUD", D2D1::RectF(lx, y, lx + 110.0f, y + 14.0f), theme::kTextSecondary);
    if (snap.fps.benchmarkRecording) {
        std::swprintf(buf, 128, L"● REC %.0fs", snap.fps.benchmarkElapsedSec);
        d2d::drawText(dcRt_, brush_, fonts_.tiny, buf, D2D1::RectF(lx + 110.0f, y, rx, y + 14.0f), theme::kAccentDanger, DWRITE_TEXT_ALIGNMENT_TRAILING);
    } else {
        std::wstring proc = utf8ToWide(snap.fps.active ? snap.fps.processName : snap.fps.source);
        d2d::drawText(dcRt_, brush_, fonts_.tiny, proc, D2D1::RectF(lx + 100.0f, y, rx, y + 14.0f), theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    y += 18.0f;

    // FPS Hero Row
    if (snap.fps.active) {
        std::swprintf(buf, 128, L"%.0f", snap.fps.fps);
        d2d::drawText(dcRt_, brush_, fonts_.bigNum, buf, D2D1::RectF(lx, y, lx + 74.0f, y + 26.0f), theme::kAccentFps);
        d2d::drawText(dcRt_, brush_, fonts_.tiny, L"FPS", D2D1::RectF(lx + 72.0f, y + 8.0f, lx + 102.0f, y + 24.0f), theme::kTextSecondary);
        std::swprintf(buf, 128, L"1%% %.0f · %.1fms", snap.fps.fps1PctLow, snap.fps.frametimeMs);
        d2d::drawText(dcRt_, brush_, fonts_.monoSmall, buf, D2D1::RectF(lx + 104.0f, y + 4.0f, rx, y + 24.0f), theme::kTextPrimary, DWRITE_TEXT_ALIGNMENT_TRAILING);
    } else {
        std::swprintf(buf, 128, L"%.0f Hz", snap.fps.displayRefreshHz);
        d2d::drawText(dcRt_, brush_, fonts_.medNum, L"FPS --", D2D1::RectF(lx, y, lx + 90.0f, y + 24.0f), theme::kTextMuted);
        d2d::drawText(dcRt_, brush_, fonts_.monoSmall, buf, D2D1::RectF(lx + 90.0f, y + 2.0f, rx, y + 22.0f), theme::kAccentFps, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    y += 28.0f;

    // Live Frametime Graph inside HUD
    if (cfg.overlayShowGraph) {
        D2D1_RECT_F gr = D2D1::RectF(lx, y, rx, y + 36.0f);
        if (snap.fps.active && snap.fps.recentFrametimesMs.size() >= 2) {
            float avgFt = static_cast<float>(std::max(4.0, snap.fps.frametimeAvgMs));
            float maxFt = std::max(33.3f, avgFt * 2.5f);
            d2d::drawSparkline(d2dFactory_, dcRt_, brush_, gr,
                               snap.fps.recentFrametimesMs.data(), snap.fps.recentFrametimesMs.size(),
                               0.0f, maxFt, theme::kAccentFps, false, avgFt * 2.0f);
        } else {
            // Show CPU usage sparkline when no game is active
            std::vector<float> tmp;
            tmp.reserve(snap.cpuUsageHistory.size());
            for (size_t i = 0; i < snap.cpuUsageHistory.size(); ++i) tmp.push_back(snap.cpuUsageHistory.at(i));
            d2d::drawSparkline(d2dFactory_, dcRt_, brush_, gr,
                               tmp.empty() ? nullptr : tmp.data(), tmp.size(),
                               0.0f, 100.0f, theme::kAccentCpu, false, 90.0f);
        }
        y += 42.0f;
    }

    auto drawRow = [&](const wchar_t* tag, const D2D1_COLOR_F& accent, const std::wstring& col1, const std::wstring& col2) {
        brush_->SetColor(accent);
        dcRt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(lx, y + 3.0f, lx + 3.0f, y + 17.0f), 1.5f, 1.5f), brush_);
        d2d::drawText(dcRt_, brush_, fonts_.labelBold, tag, D2D1::RectF(lx + 8.0f, y, lx + 46.0f, y + 20.0f), accent);
        d2d::drawText(dcRt_, brush_, fonts_.monoSmall, col1, D2D1::RectF(lx + 48.0f, y, lx + 160.0f, y + 20.0f), theme::kTextPrimary);
        d2d::drawText(dcRt_, brush_, fonts_.monoSmall, col2, D2D1::RectF(lx + 150.0f, y, rx, y + 20.0f), theme::kTextSecondary, DWRITE_TEXT_ALIGNMENT_TRAILING);
        y += 22.0f;
    };

    // GPU Row 1 & Row 2
    if (snap.primaryGpuIndex >= 0 && snap.primaryGpuIndex < static_cast<int>(snap.gpus.size())) {
        const auto& g = snap.gpus[snap.primaryGpuIndex];
        std::wstring gt = g.hasTempEdge ? theme::fmtTemp(g.tempEdgeC, cfg.useFahrenheit) : L"--";
        std::swprintf(buf, 128, L"%3.0f%%  %ls", g.usagePct, gt.c_str());
        std::wstring c2;
        if (g.hasCoreClock && g.hasPower) {
            wchar_t b2[64];
            std::swprintf(b2, 64, L"%.0fMHz · %.0fW", g.coreClockMhz, g.powerW);
            c2 = b2;
        } else if (g.hasCoreClock) {
            wchar_t b2[64];
            std::swprintf(b2, 64, L"%.0f MHz", g.coreClockMhz);
            c2 = b2;
        } else {
            c2 = utf8ToWide(g.vendor);
        }
        drawRow(L"GPU", theme::kAccentGpu, buf, c2);

        // VRAM Row
        std::swprintf(buf, 128, L"%.2f / %.1f GB",
                      static_cast<double>(g.vramDedicatedUsed) / (1024.0 * 1024.0 * 1024.0),
                      static_cast<double>(g.vramDedicatedTotal) / (1024.0 * 1024.0 * 1024.0));
        wchar_t b2[64];
        if (g.hasTempHotspot) {
            std::wstring hs = theme::fmtTemp(g.tempHotspotC, cfg.useFahrenheit);
            std::swprintf(b2, 64, L"HS %ls", hs.c_str());
        } else {
            std::swprintf(b2, 64, L"%.0f%%", g.vramUsedPct);
        }
        drawRow(L"VRM", theme::rgba(0xC084FC), buf, b2);
    }

    // CPU Row
    {
        std::wstring ct = snap.cpu.hasTemp ? theme::fmtTemp(snap.cpu.tempC, cfg.useFahrenheit) : L"--";
        std::swprintf(buf, 128, L"%3.0f%%  %ls", snap.cpu.totalUsagePct, ct.c_str());
        wchar_t b2[64];
        if (snap.cpu.hasPower) {
            std::swprintf(b2, 64, L"%.2fGHz · %.0fW", snap.cpu.avgClockMhz / 1000.0, snap.cpu.packagePowerW);
        } else {
            std::swprintf(b2, 64, L"%.2f GHz", snap.cpu.avgClockMhz / 1000.0);
        }
        drawRow(L"CPU", theme::kAccentCpu, buf, b2);
    }

    // RAM Row
    {
        std::swprintf(buf, 128, L"%.1f / %.0f GB",
                      static_cast<double>(snap.mem.usedPhysical) / (1024.0 * 1024.0 * 1024.0),
                      static_cast<double>(snap.mem.totalPhysical) / (1024.0 * 1024.0 * 1024.0));
        wchar_t b2[64];
        std::swprintf(b2, 64, L"%.0f%%", snap.mem.usedPct);
        drawRow(L"RAM", theme::kAccentMem, buf, b2);
    }

    // NET Row
    {
        std::swprintf(buf, 128, L"↓%.1f ↑%.1f Mbps", snap.net.downloadMbps, snap.net.uploadMbps);
        wchar_t b2[64];
        if (snap.net.hasPing) std::swprintf(b2, 64, L"%.0f ms", snap.net.pingMs);
        else std::swprintf(b2, 64, L"--");
        drawRow(L"NET", theme::kAccentNet, buf, b2);
    }
}

void OverlayWindow::update(const TelemetrySnapshot& snap, const AppConfig& cfg) {
    if (!hwnd_ || !dcRt_ || !brush_ || !visible_) return;

    int w = cfg.overlayCompact ? 680 : 300;
    int h = cfg.overlayCompact ? 34 : (cfg.overlayShowGraph ? 222 : 178);
    ensureSurface(w, h);
    if (!memDc_ || !dibBmp_) return;

    RECT rc{ 0, 0, w, h };
    if (FAILED(dcRt_->BindDC(memDc_, &rc))) return;

    dcRt_->BeginDraw();
    dcRt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    if (cfg.overlayCompact) {
        renderCompact(snap, cfg, static_cast<float>(w), static_cast<float>(h));
    } else {
        renderFull(snap, cfg, static_cast<float>(w), static_cast<float>(h));
    }

    dcRt_->EndDraw();

    // Position on primary monitor work area according to corner setting
    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int margin = 14;
    int x = workArea.left + margin;
    int y = workArea.top + margin;
    switch (cfg.overlayCorner & 3) {
        case 0: // Top-Left
            x = workArea.left + margin;
            y = workArea.top + margin;
            break;
        case 1: // Top-Right
            x = workArea.right - w - margin;
            y = workArea.top + margin;
            break;
        case 2: // Bottom-Left
            x = workArea.left + margin;
            y = workArea.bottom - h - margin;
            break;
        case 3: // Bottom-Right
            x = workArea.right - w - margin;
            y = workArea.bottom - h - margin;
            break;
    }

    POINT ptDst{ x, y };
    SIZE szWnd{ w, h };
    POINT ptSrc{ 0, 0 };
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;

    UpdateLayeredWindow(hwnd_, nullptr, &ptDst, &szWnd, memDc_, &ptSrc, 0, &bf, ULW_ALPHA);
}

} // namespace pm
