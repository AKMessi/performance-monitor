#include "ui/overlay_window.h"

#include <wincodec.h>
#include <cstdio>
#include <cwchar>
#include <cmath>
#include <algorithm>
#include <vector>

namespace pm {

namespace {

const wchar_t* kOverlayClassName = L"PulseMonOverlayWindowClass";

struct CompactSeg {
    const wchar_t* tag;
    std::wstring val;
    D2D1_COLOR_F col;
    float width;
};

std::vector<CompactSeg> buildCompactSegments(const TelemetrySnapshot& snap, const AppConfig& cfg) {
    std::vector<CompactSeg> segs;
    wchar_t buf[128];

    const bool hasGpu = (snap.primaryGpuIndex >= 0 && snap.primaryGpuIndex < static_cast<int>(snap.gpus.size()));

    if (cfg.hasHudMetric(HUD_FPS) || cfg.hasHudMetric(HUD_FPS_LOWS)) {
        if (snap.fps.active) {
            if (cfg.hasHudMetric(HUD_FPS) && cfg.hasHudMetric(HUD_FPS_LOWS)) {
                std::swprintf(buf, 128, L"%.0f (1%% %.0f) %.1fms", snap.fps.fps, snap.fps.fps1PctLow, snap.fps.frametimeMs);
                segs.push_back({ L"FPS", buf, theme::kAccentFps, 152.0f });
            } else if (cfg.hasHudMetric(HUD_FPS)) {
                std::swprintf(buf, 128, L"%.0f · %.1fms", snap.fps.fps, snap.fps.frametimeMs);
                segs.push_back({ L"FPS", buf, theme::kAccentFps, 108.0f });
            } else {
                std::swprintf(buf, 128, L"1%% %.0f / 0.1%% %.0f", snap.fps.fps1PctLow, snap.fps.fps01PctLow);
                segs.push_back({ L"LOW", buf, theme::kAccentFps, 128.0f });
            }
        } else {
            std::swprintf(buf, 128, L"-- (%.0fHz)", snap.fps.displayRefreshHz);
            segs.push_back({ L"FPS", buf, theme::kAccentFps, 102.0f });
        }
    }

    if (hasGpu && (cfg.hasHudMetric(HUD_GPU_LOAD_TEMP) || cfg.hasHudMetric(HUD_GPU_HOTSPOT) ||
                   cfg.hasHudMetric(HUD_GPU_CLOCKS) || cfg.hasHudMetric(HUD_GPU_POWER_FAN))) {
        const auto& g = snap.gpus[snap.primaryGpuIndex];
        std::wstring s;
        if (cfg.hasHudMetric(HUD_GPU_LOAD_TEMP)) {
            std::swprintf(buf, 128, L"%.0f%%", g.usagePct);
            s += buf;
            if (g.hasTempEdge) s += L" " + theme::fmtTemp(g.tempEdgeC, cfg.useFahrenheit);
        }
        if (cfg.hasHudMetric(HUD_GPU_HOTSPOT) && g.hasTempHotspot) {
            if (!s.empty()) s += L" ";
            s += L"HS " + theme::fmtTemp(g.tempHotspotC, cfg.useFahrenheit);
        }
        if (cfg.hasHudMetric(HUD_GPU_CLOCKS) && g.hasCoreClock) {
            if (!s.empty()) s += L" ";
            std::swprintf(buf, 128, L"%.0fMHz", g.coreClockMhz);
            s += buf;
        }
        if (cfg.hasHudMetric(HUD_GPU_POWER_FAN) && g.hasPower) {
            if (!s.empty()) s += L" ";
            std::swprintf(buf, 128, L"%.0fW", g.powerW);
            s += buf;
        }
        if (s.empty()) s = L"--";
        float w = 38.0f + static_cast<float>(s.size()) * 7.2f;
        segs.push_back({ L"GPU", s, theme::kAccentGpu, std::clamp(w, 90.0f, 220.0f) });
    }

    if (hasGpu && cfg.hasHudMetric(HUD_VRAM)) {
        const auto& g = snap.gpus[snap.primaryGpuIndex];
        std::swprintf(buf, 128, L"%.1f/%.1fG",
                      static_cast<double>(g.vramDedicatedUsed) / (1024.0 * 1024.0 * 1024.0),
                      static_cast<double>(g.vramDedicatedTotal) / (1024.0 * 1024.0 * 1024.0));
        segs.push_back({ L"VRM", buf, theme::rgba(0xC084FC), 102.0f });
    }

    if (cfg.hasHudMetric(HUD_CPU_LOAD_TEMP) || cfg.hasHudMetric(HUD_CPU_CLOCKS) || cfg.hasHudMetric(HUD_CPU_POWER)) {
        std::wstring s;
        if (cfg.hasHudMetric(HUD_CPU_LOAD_TEMP)) {
            std::swprintf(buf, 128, L"%.0f%%", snap.cpu.totalUsagePct);
            s += buf;
            if (snap.cpu.hasTemp) s += L" " + theme::fmtTemp(snap.cpu.tempC, cfg.useFahrenheit);
        }
        if (cfg.hasHudMetric(HUD_CPU_CLOCKS)) {
            if (!s.empty()) s += L" ";
            std::swprintf(buf, 128, L"%.2fGHz", snap.cpu.avgClockMhz / 1000.0);
            s += buf;
        }
        if (cfg.hasHudMetric(HUD_CPU_POWER) && snap.cpu.hasPower) {
            if (!s.empty()) s += L" ";
            std::swprintf(buf, 128, L"%.0fW", snap.cpu.packagePowerW);
            s += buf;
        }
        if (s.empty()) s = L"--";
        float w = 38.0f + static_cast<float>(s.size()) * 7.2f;
        segs.push_back({ L"CPU", s, theme::kAccentCpu, std::clamp(w, 90.0f, 210.0f) });
    }

    if (cfg.hasHudMetric(HUD_RAM)) {
        std::swprintf(buf, 128, L"%.1f/%.0fG",
                      static_cast<double>(snap.mem.usedPhysical) / (1024.0 * 1024.0 * 1024.0),
                      static_cast<double>(snap.mem.totalPhysical) / (1024.0 * 1024.0 * 1024.0));
        segs.push_back({ L"RAM", buf, theme::kAccentMem, 102.0f });
    }

    if (snap.npu.present && cfg.hasHudMetric(HUD_NPU)) {
        std::swprintf(buf, 128, L"%.0f%% %.0fM", snap.npu.usagePct,
                      static_cast<double>(snap.npu.memUsedBytes) / (1024.0 * 1024.0));
        segs.push_back({ L"NPU", buf, theme::kAccentNpu, 102.0f });
    }

    if (cfg.hasHudMetric(HUD_DISK)) {
        std::swprintf(buf, 128, L"%.0fMB/s", snap.storage.totalReadMBs + snap.storage.totalWriteMBs);
        segs.push_back({ L"DSK", buf, theme::kAccentStorage, 92.0f });
    }

    if (cfg.hasHudMetric(HUD_NETWORK)) {
        if (snap.net.hasPing) std::swprintf(buf, 128, L"%.0fms", snap.net.pingMs);
        else std::swprintf(buf, 128, L"↓%.1fM", snap.net.downloadMbps);
        segs.push_back({ L"NET", buf, theme::kAccentNet, 82.0f });
    }

    return segs;
}

} // namespace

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
                            WS_POPUP, 16, 16, 304, 220,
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
    bmi.bmiHeader.biHeight = -height;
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

void OverlayWindow::measureSize(const TelemetrySnapshot& snap, const AppConfig& cfg, int& outW, int& outH) {
    if (cfg.overlayCompact) {
        auto segs = buildCompactSegments(snap, cfg);
        float totalW = 16.0f;
        for (size_t i = 0; i < segs.size(); ++i) {
            totalW += segs[i].width;
            if (i + 1 < segs.size()) totalW += 10.0f;
        }
        outW = std::clamp(static_cast<int>(std::ceil(totalW)), 140, 1180);
        outH = 34;
        return;
    }

    // Full Card mode: compute exact tight height from ONLY enabled sections
    outW = 308;
    float h = 28.0f; // top padding + compact header strip

    if (cfg.hasHudMetric(HUD_FPS)) h += 28.0f;
    if (cfg.hasHudMetric(HUD_FPS_LOWS)) h += 18.0f;
    if (cfg.hasHudMetric(HUD_FRAMETIME_GRAPH)) h += 42.0f;

    const bool hasGpu = (snap.primaryGpuIndex >= 0 && snap.primaryGpuIndex < static_cast<int>(snap.gpus.size()));
    if (hasGpu) {
        if (cfg.hasHudMetric(HUD_GPU_LOAD_TEMP) || cfg.hasHudMetric(HUD_GPU_HOTSPOT)) h += 22.0f;
        if (cfg.hasHudMetric(HUD_GPU_CLOCKS)) h += 20.0f;
        if (cfg.hasHudMetric(HUD_GPU_POWER_FAN)) h += 20.0f;
        if (cfg.hasHudMetric(HUD_VRAM)) h += 22.0f;
    }

    if (cfg.hasHudMetric(HUD_CPU_LOAD_TEMP) || cfg.hasHudMetric(HUD_CPU_CLOCKS) || cfg.hasHudMetric(HUD_CPU_POWER)) {
        h += 22.0f;
        if (cfg.hasHudMetric(HUD_CPU_CLOCKS) && cfg.hasHudMetric(HUD_CPU_POWER)) h += 20.0f;
    }
    if (cfg.hasHudMetric(HUD_CPU_CORES)) h += 28.0f;
    if (snap.npu.present && cfg.hasHudMetric(HUD_NPU)) h += 22.0f;
    if (cfg.hasHudMetric(HUD_RAM)) h += 22.0f;
    if (cfg.hasHudMetric(HUD_DISK)) h += 22.0f;
    if (cfg.hasHudMetric(HUD_NETWORK)) h += 22.0f;

    h += 8.0f; // bottom padding
    outH = std::max(54, static_cast<int>(std::ceil(h)));
}

void OverlayWindow::renderCompact(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                                  const d2d::FontPack& fonts, const TelemetrySnapshot& snap,
                                  const AppConfig& cfg, float ox, float oy, float w, float h) {
    float bgAlpha = static_cast<float>(cfg.overlayAlpha) / 255.0f;
    D2D1_RECT_F card = D2D1::RectF(ox + 1.0f, oy + 1.0f, ox + w - 1.0f, oy + h - 1.0f);
    D2D1_COLOR_F bg = theme::rgba(0x090D14, bgAlpha * 0.92f);
    D2D1_COLOR_F brd = theme::rgba(0x2A3B54, bgAlpha);
    d2d::drawRoundedCard(rt, brush, card, 8.0f, bg, brd, &theme::kAccentFps);

    auto segs = buildCompactSegments(snap, cfg);
    float x = ox + 10.0f;
    for (size_t i = 0; i < segs.size(); ++i) {
        const auto& s = segs[i];
        d2d::drawText(rt, brush, fonts.tiny, s.tag, D2D1::RectF(x, oy + 4.0f, x + 32.0f, oy + h - 4.0f), s.col);
        d2d::drawText(rt, brush, fonts.monoSmall, s.val, D2D1::RectF(x + 31.0f, oy + 4.0f, x + s.width, oy + h - 4.0f), theme::kTextPrimary);
        x += s.width + 5.0f;
        if (i + 1 < segs.size()) {
            brush->SetColor(theme::rgba(0x28364A, 0.75f));
            rt->DrawLine(D2D1::Point2F(x, oy + 8.0f), D2D1::Point2F(x, oy + h - 8.0f), brush, 1.0f);
            x += 5.0f;
        }
    }
}

void OverlayWindow::renderFull(ID2D1Factory* factory, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                               const d2d::FontPack& fonts, const TelemetrySnapshot& snap,
                               const AppConfig& cfg, float ox, float oy, float w, float h) {
    float bgAlpha = static_cast<float>(cfg.overlayAlpha) / 255.0f;
    D2D1_RECT_F card = D2D1::RectF(ox + 1.0f, oy + 1.0f, ox + w - 1.0f, oy + h - 1.0f);
    D2D1_COLOR_F bg = theme::rgba(0x090D14, bgAlpha * 0.92f);
    D2D1_COLOR_F brd = theme::rgba(0x283850, bgAlpha);
    d2d::drawRoundedCard(rt, brush, card, 10.0f, bg, brd, &theme::kAccentFps);

    float y = oy + 8.0f;
    const float lx = ox + 12.0f;
    const float rx = ox + w - 12.0f;
    wchar_t buf[128];

    // Top compact HUD header
    d2d::drawText(rt, brush, fonts.tiny, L"PULSEMON HUD", D2D1::RectF(lx, y, lx + 110.0f, y + 14.0f), theme::kTextSecondary);
    if (snap.fps.benchmarkRecording) {
        std::swprintf(buf, 128, L"● REC %.0fs", snap.fps.benchmarkElapsedSec);
        d2d::drawText(rt, brush, fonts.tiny, buf, D2D1::RectF(lx + 110.0f, y, rx, y + 14.0f), theme::kAccentDanger, DWRITE_TEXT_ALIGNMENT_TRAILING);
    } else {
        std::wstring proc = utf8ToWide(snap.fps.active ? snap.fps.processName : snap.fps.source);
        d2d::drawText(rt, brush, fonts.tiny, proc, D2D1::RectF(lx + 100.0f, y, rx, y + 14.0f), theme::kTextMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    y += 18.0f;

    // 1. FPS Hero Row
    if (cfg.hasHudMetric(HUD_FPS)) {
        if (snap.fps.active) {
            std::swprintf(buf, 128, L"%.0f", snap.fps.fps);
            d2d::drawText(rt, brush, fonts.bigNum, buf, D2D1::RectF(lx, y, lx + 68.0f, y + 26.0f), theme::kAccentFps);
            d2d::drawText(rt, brush, fonts.tiny, L"FPS", D2D1::RectF(lx + 68.0f, y + 8.0f, lx + 98.0f, y + 24.0f), theme::kTextSecondary);
            std::swprintf(buf, 128, L"%.2f ms · %.0fHz", snap.fps.frametimeMs, snap.fps.displayRefreshHz);
            d2d::drawText(rt, brush, fonts.monoSmall, buf, D2D1::RectF(lx + 100.0f, y + 4.0f, rx, y + 24.0f), theme::kTextPrimary, DWRITE_TEXT_ALIGNMENT_TRAILING);
        } else {
            std::swprintf(buf, 128, L"%.0f Hz", snap.fps.displayRefreshHz);
            d2d::drawText(rt, brush, fonts.medNum, L"FPS --", D2D1::RectF(lx, y, lx + 90.0f, y + 24.0f), theme::kTextMuted);
            d2d::drawText(rt, brush, fonts.monoSmall, buf, D2D1::RectF(lx + 90.0f, y + 2.0f, rx, y + 22.0f), theme::kAccentFps, DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
        y += 28.0f;
    }

    // 2. 1% / 0.1% Lows Row
    if (cfg.hasHudMetric(HUD_FPS_LOWS)) {
        if (snap.fps.active) {
            std::swprintf(buf, 128, L"1%% %.0f  ·  0.1%% %.0f  ·  P99 %.1fms",
                          snap.fps.fps1PctLow, snap.fps.fps01PctLow, snap.fps.frametimeP99Ms);
        } else {
            std::swprintf(buf, 128, L"1%% --  ·  0.1%% --  ·  P99 --");
        }
        d2d::drawText(rt, brush, fonts.monoTiny, buf, D2D1::RectF(lx, y, rx, y + 16.0f), theme::kTextSecondary);
        y += 18.0f;
    }

    // 3. Live Frametime Oscilloscope
    if (cfg.hasHudMetric(HUD_FRAMETIME_GRAPH)) {
        D2D1_RECT_F gr = D2D1::RectF(lx, y, rx, y + 36.0f);
        if (snap.fps.active && snap.fps.recentFrametimesMs.size() >= 2) {
            float avgFt = static_cast<float>(std::max(4.0, snap.fps.frametimeAvgMs));
            float maxFt = std::max(33.3f, avgFt * 2.5f);
            d2d::drawSparkline(factory, rt, brush, gr,
                               snap.fps.recentFrametimesMs.data(), snap.fps.recentFrametimesMs.size(),
                               0.0f, maxFt, theme::kAccentFps, false, avgFt * 2.0f);
        } else {
            std::vector<float> tmp;
            tmp.reserve(snap.cpuUsageHistory.size());
            for (size_t i = 0; i < snap.cpuUsageHistory.size(); ++i) tmp.push_back(snap.cpuUsageHistory.at(i));
            d2d::drawSparkline(factory, rt, brush, gr,
                               tmp.empty() ? nullptr : tmp.data(), tmp.size(),
                               0.0f, 100.0f, theme::kAccentCpu, false, 90.0f);
        }
        y += 42.0f;
    }

    auto drawRow = [&](const wchar_t* tag, const D2D1_COLOR_F& accent, const std::wstring& col1, const std::wstring& col2, float rowH = 22.0f) {
        brush->SetColor(accent);
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(lx, y + 3.0f, lx + 3.0f, y + rowH - 5.0f), 1.5f, 1.5f), brush);
        d2d::drawText(rt, brush, fonts.labelBold, tag, D2D1::RectF(lx + 8.0f, y, lx + 46.0f, y + rowH - 2.0f), accent);
        d2d::drawText(rt, brush, fonts.monoSmall, col1, D2D1::RectF(lx + 48.0f, y, lx + 178.0f, y + rowH - 2.0f), theme::kTextPrimary);
        d2d::drawText(rt, brush, fonts.monoSmall, col2, D2D1::RectF(lx + 150.0f, y, rx, y + rowH - 2.0f), theme::kTextSecondary, DWRITE_TEXT_ALIGNMENT_TRAILING);
        y += rowH;
    };

    // 4. GPU Section
    if (snap.primaryGpuIndex >= 0 && snap.primaryGpuIndex < static_cast<int>(snap.gpus.size())) {
        const auto& g = snap.gpus[snap.primaryGpuIndex];

        if (cfg.hasHudMetric(HUD_GPU_LOAD_TEMP) || cfg.hasHudMetric(HUD_GPU_HOTSPOT)) {
            std::wstring c1;
            if (cfg.hasHudMetric(HUD_GPU_LOAD_TEMP)) {
                std::wstring gt = g.hasTempEdge ? theme::fmtTemp(g.tempEdgeC, cfg.useFahrenheit) : L"--";
                std::swprintf(buf, 128, L"%3.0f%%  %ls", g.usagePct, gt.c_str());
                c1 = buf;
            } else {
                c1 = g.hasTempEdge ? (L"Edge " + theme::fmtTemp(g.tempEdgeC, cfg.useFahrenheit)) : L"--";
            }
            std::wstring c2;
            if (cfg.hasHudMetric(HUD_GPU_HOTSPOT) && g.hasTempHotspot) {
                c2 = L"Hotspot " + theme::fmtTemp(g.tempHotspotC, cfg.useFahrenheit);
            } else if (g.hasCoreClock && !cfg.hasHudMetric(HUD_GPU_CLOCKS)) {
                std::swprintf(buf, 128, L"%.0f MHz", g.coreClockMhz);
                c2 = buf;
            } else {
                c2 = utf8ToWide(g.vendor);
            }
            drawRow(L"GPU", theme::kAccentGpu, c1, c2, 22.0f);
        }

        if (cfg.hasHudMetric(HUD_GPU_CLOCKS)) {
            std::wstring c1 = g.hasCoreClock ? (std::to_wstring(static_cast<int>(g.coreClockMhz)) + L" MHz Core") : L"--";
            std::wstring c2 = g.hasMemClock  ? (std::to_wstring(static_cast<int>(g.memClockMhz)) + L" MHz Mem") : L"--";
            drawRow(L"CLK", theme::rgba(0xC084FC), c1, c2, 20.0f);
        }

        if (cfg.hasHudMetric(HUD_GPU_POWER_FAN)) {
            std::wstring c1;
            if (g.hasPower && g.hasVoltage) {
                std::swprintf(buf, 128, L"%.0f W · %.0f mV", g.powerW, g.voltageMv);
                c1 = buf;
            } else if (g.hasPower) {
                std::swprintf(buf, 128, L"%.1f W", g.powerW);
                c1 = buf;
            } else if (g.hasVoltage) {
                std::swprintf(buf, 128, L"%.0f mV", g.voltageMv);
                c1 = buf;
            } else {
                c1 = L"--";
            }
            std::wstring c2;
            if (g.hasFanRpm) {
                std::swprintf(buf, 128, L"%.0f RPM", g.fanRpm);
                c2 = buf;
            } else if (g.hasFanPct) {
                std::swprintf(buf, 128, L"Fan %.0f%%", g.fanPct);
                c2 = buf;
            } else {
                c2 = L"Fan --";
            }
            drawRow(L"PWR", theme::rgba(0xE879F9), c1, c2, 20.0f);
        }

        if (cfg.hasHudMetric(HUD_VRAM)) {
            std::swprintf(buf, 128, L"%.2f / %.1f GB",
                          static_cast<double>(g.vramDedicatedUsed) / (1024.0 * 1024.0 * 1024.0),
                          static_cast<double>(g.vramDedicatedTotal) / (1024.0 * 1024.0 * 1024.0));
            wchar_t b2[32];
            std::swprintf(b2, 32, L"%.0f%%", g.vramUsedPct);
            drawRow(L"VRM", theme::rgba(0xA855F7), buf, b2, 22.0f);
        }
    }

    // 5. CPU Section
    if (cfg.hasHudMetric(HUD_CPU_LOAD_TEMP) || cfg.hasHudMetric(HUD_CPU_CLOCKS) || cfg.hasHudMetric(HUD_CPU_POWER)) {
        const bool showClk = cfg.hasHudMetric(HUD_CPU_CLOCKS);
        const bool showPwr = cfg.hasHudMetric(HUD_CPU_POWER);
        const bool showLT  = cfg.hasHudMetric(HUD_CPU_LOAD_TEMP);

        std::wstring c1, c2;
        if (showLT) {
            std::wstring ct = snap.cpu.hasTemp ? theme::fmtTemp(snap.cpu.tempC, cfg.useFahrenheit) : L"--";
            std::swprintf(buf, 128, L"%3.0f%%  %ls", snap.cpu.totalUsagePct, ct.c_str());
            c1 = buf;
            if (showClk && !showPwr) {
                std::swprintf(buf, 128, L"%.2f GHz", snap.cpu.avgClockMhz / 1000.0);
                c2 = buf;
            } else if (!showClk && showPwr) {
                c2 = snap.cpu.hasPower ? ([&]() { std::swprintf(buf, 128, L"%.1f W", snap.cpu.packagePowerW); return std::wstring(buf); })() : L"-- W";
            } else if (showClk && showPwr) {
                std::swprintf(buf, 128, L"%.2f GHz", snap.cpu.avgClockMhz / 1000.0);
                c2 = buf;
            } else {
                std::swprintf(buf, 128, L"DPC %.1f%%", snap.cpu.dpcPct);
                c2 = buf;
            }
            drawRow(L"CPU", theme::kAccentCpu, c1, c2, 22.0f);

            if (showClk && showPwr) {
                std::wstring p1 = snap.cpu.hasPower
                    ? ([&]() { std::swprintf(buf, 128, L"Pkg %.1f W", snap.cpu.packagePowerW); return std::wstring(buf); })()
                    : L"Pkg -- W";
                std::swprintf(buf, 128, L"Peak %.2f GHz", snap.cpu.maxClockMhz / 1000.0);
                drawRow(L"PWR", theme::rgba(0x7DD3FC), p1, buf, 20.0f);
            }
        } else {
            if (showClk) {
                std::swprintf(buf, 128, L"%.2f GHz (pk %.2f)", snap.cpu.avgClockMhz / 1000.0, snap.cpu.maxClockMhz / 1000.0);
                c1 = buf;
            }
            if (showPwr) {
                c2 = snap.cpu.hasPower ? ([&]() { std::swprintf(buf, 128, L"%.1f W", snap.cpu.packagePowerW); return std::wstring(buf); })() : L"-- W";
            }
            drawRow(L"CPU", theme::kAccentCpu, c1.empty() ? c2 : c1, c1.empty() ? L"" : c2, 22.0f);
        }
    }

    // 6. Mini Per-Core Live Bars (ultra-compact visual single-thread bottleneck detector!)
    if (cfg.hasHudMetric(HUD_CPU_CORES) && !snap.cpu.cores.empty()) {
        size_t n = std::min<size_t>(snap.cpu.cores.size(), 32);
        float availW = (rx - lx) - 48.0f;
        brush->SetColor(theme::kAccentCpu);
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(lx, y + 3.0f, lx + 3.0f, y + 21.0f), 1.5f, 1.5f), brush);
        d2d::drawText(rt, brush, fonts.tiny, L"CORES", D2D1::RectF(lx + 8.0f, y + 3.0f, lx + 46.0f, y + 21.0f), theme::kAccentCpu);
        float bx0 = lx + 48.0f;
        float barGap = (n <= 16) ? 2.5f : 1.5f;
        float barW = std::max(3.0f, (availW - barGap * static_cast<float>(n - 1)) / static_cast<float>(n));
        float barTop = y + 3.0f;
        float barH = 18.0f;
        for (size_t i = 0; i < n; ++i) {
            float x = bx0 + static_cast<float>(i) * (barW + barGap);
            brush->SetColor(theme::rgba(0x162030));
            rt->FillRectangle(D2D1::RectF(x, barTop, x + barW, barTop + barH), brush);
            float pct = static_cast<float>(std::clamp(snap.cpu.cores[i].usagePct, 0.0, 100.0) / 100.0);
            float fh = std::max(1.5f, barH * pct);
            brush->SetColor(theme::loadColor(snap.cpu.cores[i].usagePct, theme::kAccentCpu));
            rt->FillRectangle(D2D1::RectF(x, barTop + barH - fh, x + barW, barTop + barH), brush);
        }
        y += 28.0f;
    }

    // 6b. AI NPU Row (auto-shown whenever NPU hardware is detected and toggled ON)
    if (snap.npu.present && cfg.hasHudMetric(HUD_NPU)) {
        std::swprintf(buf, 128, L"%3.0f%%  %ls", snap.npu.usagePct, theme::fmtBytesGB(snap.npu.memUsedBytes).c_str());
        drawRow(L"NPU", theme::kAccentNpu, buf, utf8ToWide(snap.npu.vendor), 22.0f);
    }

    // 7. RAM Row
    if (cfg.hasHudMetric(HUD_RAM)) {
        std::swprintf(buf, 128, L"%.1f / %.0f GB",
                      static_cast<double>(snap.mem.usedPhysical) / (1024.0 * 1024.0 * 1024.0),
                      static_cast<double>(snap.mem.totalPhysical) / (1024.0 * 1024.0 * 1024.0));
        wchar_t b2[32];
        std::swprintf(b2, 32, L"%.0f%%", snap.mem.usedPct);
        drawRow(L"RAM", theme::kAccentMem, buf, b2, 22.0f);
    }

    // 8. Disk I/O Row
    if (cfg.hasHudMetric(HUD_DISK)) {
        std::swprintf(buf, 128, L"R %.1f / W %.1f MB/s", snap.storage.totalReadMBs, snap.storage.totalWriteMBs);
        wchar_t b2[32];
        std::swprintf(b2, 32, L"%.0f IOPS", snap.storage.totalIops);
        drawRow(L"DSK", theme::kAccentStorage, buf, b2, 22.0f);
    }

    // 9. Network & Ping Row
    if (cfg.hasHudMetric(HUD_NETWORK)) {
        std::swprintf(buf, 128, L"↓%.1f ↑%.1f Mbps", snap.net.downloadMbps, snap.net.uploadMbps);
        wchar_t b2[32];
        if (snap.net.hasPing) std::swprintf(b2, 32, L"%.0f ms", snap.net.pingMs);
        else std::swprintf(b2, 32, L"--");
        drawRow(L"NET", theme::kAccentNet, buf, b2, 22.0f);
    }
}

void OverlayWindow::renderHud(ID2D1Factory* factory, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                              const d2d::FontPack& fonts, const TelemetrySnapshot& snap,
                              const AppConfig& cfg, float originX, float originY, float w, float h) {
    if (cfg.overlayCompact) {
        renderCompact(rt, brush, fonts, snap, cfg, originX, originY, w, h);
    } else {
        renderFull(factory, rt, brush, fonts, snap, cfg, originX, originY, w, h);
    }
}

void OverlayWindow::update(const TelemetrySnapshot& snap, const AppConfig& cfg) {
    if (!hwnd_ || !dcRt_ || !brush_ || !visible_) return;

    int w = 308, h = 220;
    measureSize(snap, cfg, w, h);
    ensureSurface(w, h);
    if (!memDc_ || !dibBmp_) return;

    RECT rc{ 0, 0, w, h };
    if (FAILED(dcRt_->BindDC(memDc_, &rc))) return;

    dcRt_->BeginDraw();
    dcRt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    renderHud(d2dFactory_, dcRt_, brush_, fonts_, snap, cfg, 0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h));
    dcRt_->EndDraw();

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int margin = 14;
    int x = workArea.left + margin;
    int y = workArea.top + margin;
    switch (cfg.overlayCorner & 3) {
        case 0: x = workArea.left + margin;        y = workArea.top + margin; break;
        case 1: x = workArea.right - w - margin;   y = workArea.top + margin; break;
        case 2: x = workArea.left + margin;        y = workArea.bottom - h - margin; break;
        case 3: x = workArea.right - w - margin;   y = workArea.bottom - h - margin; break;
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

bool OverlayWindow::captureToPng(const std::wstring& path, const TelemetrySnapshot& snap, const AppConfig& cfg) {
    if (!d2dFactory_) return false;
    int w = 308, h = 220;
    measureSize(snap, cfg, w, h);

    bool saved = false;
    IWICImagingFactory* wic = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IWICImagingFactory, reinterpret_cast<void**>(&wic))) && wic) {
        IWICBitmap* wicBmp = nullptr;
        if (SUCCEEDED(wic->CreateBitmap(static_cast<UINT>(w), static_cast<UINT>(h),
                                        GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &wicBmp)) && wicBmp) {
            D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f, 96.0f);
            ID2D1RenderTarget* wicRt = nullptr;
            if (SUCCEEDED(d2dFactory_->CreateWicBitmapRenderTarget(wicBmp, props, &wicRt)) && wicRt) {
                ID2D1SolidColorBrush* wicBrush = nullptr;
                wicRt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                if (SUCCEEDED(wicRt->CreateSolidColorBrush(theme::kTextPrimary, &wicBrush)) && wicBrush) {
                    wicRt->BeginDraw();
                    wicRt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
                    renderHud(d2dFactory_, wicRt, wicBrush, fonts_, snap, cfg,
                              0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h));
                    wicRt->EndDraw();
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
                                            SUCCEEDED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)))) {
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

} // namespace pm
