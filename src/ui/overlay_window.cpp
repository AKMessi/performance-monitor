#include "ui/overlay_window.h"

#include <wincodec.h>
#include <cstdio>
#include <cwchar>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <sstream>
#include <iomanip>
#include <vector>

namespace pm {

OverlayWindow* OverlayWindow::s_instance = nullptr;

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
            if (snap.fps.etwAccessDenied) {
                segs.push_back({ L"FPS", L"Admin Req", theme::kAccentWarn, 108.0f });
            } else {
                std::swprintf(buf, 128, L"-- (%.0fHz)", snap.fps.displayRefreshHz);
                segs.push_back({ L"FPS", buf, theme::kAccentFps, 102.0f });
            }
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
                      static_cast<double>(g.effectiveVramUsed()) / (1024.0 * 1024.0 * 1024.0),
                      static_cast<double>(g.effectiveVramTotal()) / (1024.0 * 1024.0 * 1024.0));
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

// Shared visibility predicates so measureSize() and renderFull() always stay 100% in sync
// (automatically hiding empty "--" rows when a sensor is not exposed by the hardware driver).
bool hudShowGpuLoadRow(const AppConfig& cfg) {
    return cfg.hasHudMetric(HUD_GPU_LOAD_TEMP) || cfg.hasHudMetric(HUD_GPU_HOTSPOT);
}
bool hudShowGpuClockRow(const AppConfig& cfg, const GpuTelemetry& g) {
    return cfg.hasHudMetric(HUD_GPU_CLOCKS) && (g.hasCoreClock || g.hasMemClock);
}
bool hudShowGpuPowerRow(const AppConfig& cfg, const GpuTelemetry& g) {
    return cfg.hasHudMetric(HUD_GPU_POWER_FAN) && (g.hasPower || g.hasVoltage || g.hasFanRpm || g.hasFanPct);
}
bool hudShowCpuMainRow(const AppConfig& cfg, const CpuTelemetry& c) {
    return cfg.hasHudMetric(HUD_CPU_LOAD_TEMP) || cfg.hasHudMetric(HUD_CPU_CLOCKS) ||
           (cfg.hasHudMetric(HUD_CPU_POWER) && c.hasPower);
}
bool hudShowCpuPowerSubRow(const AppConfig& cfg, const CpuTelemetry& c) {
    return cfg.hasHudMetric(HUD_CPU_LOAD_TEMP) && cfg.hasHudMetric(HUD_CPU_CLOCKS) &&
           cfg.hasHudMetric(HUD_CPU_POWER) && c.hasPower;
}

float queryMonitorDpi(HMONITOR hMon) {
    if (hMon) {
        static HMODULE shcore = LoadLibraryW(L"shcore.dll");
        if (shcore) {
            using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
            static auto fn = reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(shcore, "GetDpiForMonitor"));
            if (fn) {
                UINT dpiX = 96, dpiY = 96;
                if (SUCCEEDED(fn(hMon, 0 /*MDT_EFFECTIVE_DPI*/, &dpiX, &dpiY)) && dpiX >= 72 && dpiX <= 480) {
                    return static_cast<float>(dpiX);
                }
            }
        }
    }
    HDC dc = GetDC(nullptr);
    int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(nullptr, dc);
    return (dpi >= 72 && dpi <= 480) ? static_cast<float>(dpi) : 96.0f;
}

// Minimal RTSS Shared Memory v2 layout for optional Exclusive-Fullscreen OSD sync
#pragma pack(push, 4)
struct RtssOsdEntry {
    char szOSD[256];
    char szOSDOwner[32];
};
struct RtssSharedMemHeader {
    DWORD dwSignature;
    DWORD dwVersion;
    DWORD dwAppEntrySize;
    DWORD dwAppArrOffset;
    DWORD dwAppArrSize;
    DWORD dwOSDEntrySize;
    DWORD dwOSDArrOffset;
    DWORD dwOSDArrSize;
    DWORD dwOSDFrame;
};
#pragma pack(pop)

} // namespace

OverlayWindow::~OverlayWindow() {
    destroy();
}

LRESULT CALLBACK OverlayWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_DISPLAYCHANGE || msg == WM_DPICHANGED) {
        if (s_instance) {
            s_instance->needsRecreate_ = true;
            s_instance->lastX_ = -99999;
            s_instance->ensureTopmost();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void CALLBACK OverlayWindow::winEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd,
                                          LONG, LONG, DWORD, DWORD) {
    if (event == EVENT_SYSTEM_FOREGROUND && s_instance && s_instance->visible_ && hwnd != s_instance->hwnd_) {
        // Re-assert overlay above any newly focused Borderless / Fullscreen Optimizations game window!
        s_instance->ensureTopmost();
    }
}

bool OverlayWindow::initDirectComposition() {
    dcompDll_ = LoadLibraryW(L"dcomp.dll");
    if (!dcompDll_) return false;

    using DCompCreateFn = HRESULT(WINAPI*)(IDXGIDevice*, REFIID, void**);
    auto dcompCreate = reinterpret_cast<DCompCreateFn>(GetProcAddress(dcompDll_, "DCompositionCreateDevice"));
    if (!dcompCreate) {
        FreeLibrary(dcompDll_);
        dcompDll_ = nullptr;
        return false;
    }

    D3D_FEATURE_LEVEL flOut{};
    const D3D_FEATURE_LEVEL fls[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
    };
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   fls, ARRAYSIZE(fls), D3D11_SDK_VERSION,
                                   &d3dDevice_, &flOut, nullptr);
    if (FAILED(hr) || !d3dDevice_) {
        releaseDirectComposition();
        return false;
    }

    hr = d3dDevice_->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void**>(&dxgiDevice_));
    if (FAILED(hr) || !dxgiDevice_) {
        releaseDirectComposition();
        return false;
    }

    hr = d2dFactory_->QueryInterface(__uuidof(ID2D1Factory1), reinterpret_cast<void**>(&d2dFactory1_));
    if (FAILED(hr) || !d2dFactory1_) {
        releaseDirectComposition();
        return false;
    }

    hr = d2dFactory1_->CreateDevice(dxgiDevice_, &d2dDevice_);
    if (FAILED(hr) || !d2dDevice_) {
        releaseDirectComposition();
        return false;
    }

    hr = d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2dCtx_);
    if (FAILED(hr) || !d2dCtx_) {
        releaseDirectComposition();
        return false;
    }
    d2dCtx_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    d2dCtx_->CreateSolidColorBrush(theme::kTextPrimary, &dcompBrush_);

    IDXGIAdapter* dxgiAdp = nullptr;
    IDXGIFactory2* dxgiFac2 = nullptr;
    if (SUCCEEDED(dxgiDevice_->GetAdapter(&dxgiAdp)) && dxgiAdp) {
        dxgiAdp->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&dxgiFac2));
        dxgiAdp->Release();
    }
    if (!dxgiFac2) {
        releaseDirectComposition();
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = 320;
    scDesc.Height = 220;
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.Stereo = FALSE;
    scDesc.SampleDesc.Count = 1;
    scDesc.SampleDesc.Quality = 0;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    hr = dxgiFac2->CreateSwapChainForComposition(dxgiDevice_, &scDesc, nullptr, &swapChain_);
    dxgiFac2->Release();
    if (FAILED(hr) || !swapChain_) {
        releaseDirectComposition();
        return false;
    }

    hr = dcompCreate(dxgiDevice_, __uuidof(IDCompositionDevice), reinterpret_cast<void**>(&dcompDevice_));
    if (FAILED(hr) || !dcompDevice_) {
        releaseDirectComposition();
        return false;
    }

    hr = dcompDevice_->CreateTargetForHwnd(hwnd_, TRUE /*topmost visual*/, &dcompTarget_);
    if (FAILED(hr) || !dcompTarget_) {
        releaseDirectComposition();
        return false;
    }

    hr = dcompDevice_->CreateVisual(&dcompVisual_);
    if (FAILED(hr) || !dcompVisual_) {
        releaseDirectComposition();
        return false;
    }

    dcompVisual_->SetContent(swapChain_);
    dcompTarget_->SetRoot(dcompVisual_);
    dcompDevice_->Commit();

    surfW_ = 0;
    surfH_ = 0;
    useDComp_ = true;
    return true;
}

void OverlayWindow::releaseDirectComposition() {
    if (d2dCtx_) d2dCtx_->SetTarget(nullptr);
    auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
    rel(targetBmp_);
    rel(dcompBrush_);
    rel(dcompVisual_);
    rel(dcompTarget_);
    rel(dcompDevice_);
    rel(swapChain_);
    rel(d2dCtx_);
    rel(d2dDevice_);
    rel(d2dFactory1_);
    rel(dxgiDevice_);
    rel(d3dDevice_);
    if (dcompDll_) { FreeLibrary(dcompDll_); dcompDll_ = nullptr; }
    useDComp_ = false;
    surfW_ = 0;
    surfH_ = 0;
}

bool OverlayWindow::resizeDCompSurface(int physW, int physH, float dpi) {
    if (!swapChain_ || !d2dCtx_) return false;
    if (surfW_ == physW && surfH_ == physH && targetBmp_) {
        d2dCtx_->SetDpi(dpi, dpi);
        return true;
    }

    d2dCtx_->SetTarget(nullptr);
    if (targetBmp_) { targetBmp_->Release(); targetBmp_ = nullptr; }

    HRESULT hr = swapChain_->ResizeBuffers(0, static_cast<UINT>(physW), static_cast<UINT>(physH),
                                           DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    if (FAILED(hr)) {
        needsRecreate_ = true;
        return false;
    }

    IDXGISurface* surface = nullptr;
    hr = swapChain_->GetBuffer(0, __uuidof(IDXGISurface), reinterpret_cast<void**>(&surface));
    if (FAILED(hr) || !surface) {
        needsRecreate_ = true;
        return false;
    }

    D2D1_BITMAP_PROPERTIES1 bp{};
    bp.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bp.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    bp.dpiX = dpi;
    bp.dpiY = dpi;
    bp.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    hr = d2dCtx_->CreateBitmapFromDxgiSurface(surface, &bp, &targetBmp_);
    surface->Release();
    if (FAILED(hr) || !targetBmp_) {
        needsRecreate_ = true;
        return false;
    }

    d2dCtx_->SetTarget(targetBmp_);
    d2dCtx_->SetDpi(dpi, dpi);
    surfW_ = physW;
    surfH_ = physH;
    return true;
}

bool OverlayWindow::initLayeredFallback() {
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f,
        D2D1_RENDER_TARGET_USAGE_NONE,
        D2D1_FEATURE_LEVEL_DEFAULT);

    if (FAILED(d2dFactory_->CreateDCRenderTarget(&props, &dcRt_)) || !dcRt_) {
        return false;
    }
    dcRt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    dcRt_->CreateSolidColorBrush(theme::kTextPrimary, &dcBrush_);
    return true;
}

bool OverlayWindow::create(HINSTANCE hInst, ID2D1Factory* d2dFactory, IDWriteFactory* dwFactory) {
    hInst_ = hInst;
    d2dFactory_ = d2dFactory;
    dwFactory_ = dwFactory;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &OverlayWindow::wndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kOverlayClassName;
    RegisterClassExW(&wc);

    fonts_.init(dwFactory_);
    s_instance = this;

    // 1. Try Hardware DirectComposition window first (WS_EX_NOREDIRECTIONBITMAP -> DWM hardware MPO plane!)
    DWORD dcompExStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    hwnd_ = CreateWindowExW(dcompExStyle, kOverlayClassName, L"PulseMon HUD",
                            WS_POPUP, 16, 16, 308, 220,
                            nullptr, nullptr, hInst, nullptr);
    if (hwnd_ && initDirectComposition()) {
        fgHook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                                  nullptr, &OverlayWindow::winEventProc, 0, 0,
                                  WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        return true;
    }

    // 2. Clean fallback to WS_EX_LAYERED GDI/D2D window if DirectComposition unavailable
    if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
    DWORD layeredExStyle = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    hwnd_ = CreateWindowExW(layeredExStyle, kOverlayClassName, L"PulseMon HUD",
                            WS_POPUP, 16, 16, 308, 220,
                            nullptr, nullptr, hInst, nullptr);
    if (!hwnd_ || !initLayeredFallback()) {
        destroy();
        return false;
    }

    fgHook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                              nullptr, &OverlayWindow::winEventProc, 0, 0,
                              WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    return true;
}

void OverlayWindow::destroy() {
    if (rtssSynced_) {
        TelemetrySnapshot emptySnap{};
        AppConfig emptyCfg{};
        syncRtssOsd(emptySnap, emptyCfg, true);
    }
    if (fgHook_) {
        UnhookWinEvent(fgHook_);
        fgHook_ = nullptr;
    }
    if (s_instance == this) s_instance = nullptr;
    releaseDirectComposition();
    releaseLayeredSurface();
    if (dcBrush_) { dcBrush_->Release(); dcBrush_ = nullptr; }
    if (dcRt_)    { dcRt_->Release(); dcRt_ = nullptr; }
    fonts_.release();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    visible_ = false;
}

void OverlayWindow::ensureTopmost() {
    if (!hwnd_ || !visible_) return;
    // Only call SetWindowPos if we've been pushed down in Z-order behind a fullscreen / topmost game window
    if (GetWindow(hwnd_, GW_HWNDPREV) != nullptr || !IsWindowVisible(hwnd_)) {
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
}

void OverlayWindow::setVisible(bool visible) {
    visible_ = visible;
    if (hwnd_) {
        if (visible) {
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else {
            ShowWindow(hwnd_, SW_HIDE);
            if (rtssSynced_) {
                TelemetrySnapshot emptySnap{};
                AppConfig emptyCfg{};
                syncRtssOsd(emptySnap, emptyCfg, true);
            }
        }
    }
}

void OverlayWindow::ensureLayeredSurface(int physW, int physH) {
    if (surfW_ == physW && surfH_ == physH && memDc_ && dibBmp_) return;
    releaseLayeredSurface();

    HDC screenDc = GetDC(nullptr);
    memDc_ = CreateCompatibleDC(screenDc);
    ReleaseDC(nullptr, screenDc);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = physW;
    bmi.bmiHeader.biHeight = -physH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    dibBmp_ = CreateDIBSection(memDc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dibBmp_) {
        oldBmp_ = SelectObject(memDc_, dibBmp_);
        surfW_ = physW;
        surfH_ = physH;
    }
}

void OverlayWindow::releaseLayeredSurface() {
    if (memDc_ && oldBmp_) {
        SelectObject(memDc_, oldBmp_);
        oldBmp_ = nullptr;
    }
    if (dibBmp_) { DeleteObject(dibBmp_); dibBmp_ = nullptr; }
    if (memDc_)  { DeleteDC(memDc_); memDc_ = nullptr; }
    surfW_ = surfH_ = 0;
}

void OverlayWindow::computePlacement(int dipW, int dipH, int corner,
                                     int& outX, int& outY, int& outPhysW, int& outPhysH, float& outDpi) {
    // Follow the active foreground game's monitor (critical for multi-monitor & fullscreen!)
    HWND fg = GetForegroundWindow();
    HMONITOR hMon = nullptr;
    if (fg && fg != hwnd_) {
        hMon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    }
    if (!hMon) {
        POINT pt{ 0, 0 };
        hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    }

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    RECT area{};
    bool isFullscreenFg = false;

    if (hMon && GetMonitorInfoW(hMon, &mi)) {
        if (fg && fg != hwnd_) {
            RECT fgRect{};
            if (GetWindowRect(fg, &fgRect)) {
                int monW = mi.rcMonitor.right - mi.rcMonitor.left;
                int monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
                int fgW = fgRect.right - fgRect.left;
                int fgH = fgRect.bottom - fgRect.top;
                // Foreground window covers full monitor -> use full rcMonitor (no taskbar gap!)
                if (fgW >= monW - 4 && fgH >= monH - 4) {
                    isFullscreenFg = true;
                }
            }
        }
        area = isFullscreenFg ? mi.rcMonitor : mi.rcWork;
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    }

    outDpi = queryMonitorDpi(hMon);
    float scale = outDpi / 96.0f;
    outPhysW = std::max(64, static_cast<int>(std::round(static_cast<float>(dipW) * scale)));
    outPhysH = std::max(28, static_cast<int>(std::round(static_cast<float>(dipH) * scale)));
    int margin = std::max(10, static_cast<int>(std::round(14.0f * scale)));

    switch (corner & 3) {
        case 0: outX = area.left + margin;                 outY = area.top + margin; break;
        case 1: outX = area.right - outPhysW - margin;     outY = area.top + margin; break;
        case 2: outX = area.left + margin;                 outY = area.bottom - outPhysH - margin; break;
        case 3: outX = area.right - outPhysW - margin;     outY = area.bottom - outPhysH - margin; break;
        default: outX = area.left + margin;                outY = area.top + margin; break;
    }
}

void OverlayWindow::syncRtssOsd(const TelemetrySnapshot& snap, const AppConfig& cfg, bool clearOnly) {
    HANDLE hMap = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, "RTSSSharedMemoryV2");
    if (!hMap) {
        rtssSynced_ = false;
        return;
    }
    void* view = MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!view) {
        CloseHandle(hMap);
        rtssSynced_ = false;
        return;
    }

    auto* base = reinterpret_cast<uint8_t*>(view);
    auto* hdr = reinterpret_cast<RtssSharedMemHeader*>(base);
    if ((hdr->dwSignature == 0x52545353 || hdr->dwSignature == 0x53535452) &&
        hdr->dwOSDEntrySize >= sizeof(RtssOsdEntry) && hdr->dwOSDArrSize > 1 && hdr->dwOSDArrSize <= 64) {

        std::string text;
        if (!clearOnly) {
            std::ostringstream oss;
            oss << std::fixed;
            if (cfg.hasHudMetric(HUD_FPS) && snap.fps.active) {
                oss << "FPS " << std::setprecision(0) << snap.fps.fps << " (" << std::setprecision(1) << snap.fps.frametimeMs << "ms)";
                if (cfg.hasHudMetric(HUD_FPS_LOWS)) oss << " 1% " << std::setprecision(0) << snap.fps.fps1PctLow;
                oss << "\n";
            }
            if (snap.primaryGpuIndex >= 0 && snap.primaryGpuIndex < static_cast<int>(snap.gpus.size())) {
                const auto& g = snap.gpus[snap.primaryGpuIndex];
                if (cfg.hasHudMetric(HUD_GPU_LOAD_TEMP) || cfg.hasHudMetric(HUD_VRAM)) {
                    oss << "GPU " << std::setprecision(0) << g.usagePct << "%";
                    if (g.hasTempEdge) oss << " " << (cfg.useFahrenheit ? (g.tempEdgeC * 9.0 / 5.0 + 32.0) : g.tempEdgeC) << (cfg.useFahrenheit ? "F" : "C");
                    if (cfg.hasHudMetric(HUD_GPU_POWER_FAN) && g.hasPower) oss << " " << g.powerW << "W";
                    if (cfg.hasHudMetric(HUD_VRAM)) oss << " VRAM " << std::setprecision(1) << (g.effectiveVramUsed() / (1024.0 * 1024.0 * 1024.0)) << "G";
                    oss << "\n";
                }
            }
            if (cfg.hasHudMetric(HUD_CPU_LOAD_TEMP) || cfg.hasHudMetric(HUD_CPU_CLOCKS)) {
                oss << "CPU " << std::setprecision(0) << snap.cpu.totalUsagePct << "%";
                if (snap.cpu.hasTemp) oss << " " << (cfg.useFahrenheit ? (snap.cpu.tempC * 9.0 / 5.0 + 32.0) : snap.cpu.tempC) << (cfg.useFahrenheit ? "F" : "C");
                if (cfg.hasHudMetric(HUD_CPU_CLOCKS)) oss << " " << std::setprecision(2) << (snap.cpu.avgClockMhz / 1000.0) << "GHz";
                oss << "\n";
            }
            if (snap.npu.present && cfg.hasHudMetric(HUD_NPU)) {
                oss << "NPU " << std::setprecision(0) << snap.npu.usagePct << "%\n";
            }
            if (cfg.hasHudMetric(HUD_RAM)) {
                oss << "RAM " << std::setprecision(1) << (snap.mem.usedPhysical / (1024.0 * 1024.0 * 1024.0)) << " GB";
            }
            text = oss.str();
        }

        const char* kOwner = "PulseMon";
        const size_t ownerLen = std::strlen(kOwner);
        for (DWORD i = 1; i < hdr->dwOSDArrSize; ++i) {
            auto* entry = reinterpret_cast<RtssOsdEntry*>(
                base + hdr->dwOSDArrOffset + static_cast<size_t>(i) * hdr->dwOSDEntrySize);
            bool ours = (std::strncmp(entry->szOSDOwner, kOwner, sizeof(entry->szOSDOwner)) == 0);
            if (!ours && !clearOnly && entry->szOSDOwner[0] == '\0') {
                std::memset(entry->szOSDOwner, 0, sizeof(entry->szOSDOwner));
                std::memcpy(entry->szOSDOwner, kOwner, std::min(ownerLen, sizeof(entry->szOSDOwner) - 1));
                ours = true;
            }
            if (ours) {
                if (clearOnly) {
                    std::memset(entry->szOSD, 0, sizeof(entry->szOSD));
                    std::memset(entry->szOSDOwner, 0, sizeof(entry->szOSDOwner));
                    rtssSynced_ = false;
                } else {
                    std::memset(entry->szOSD, 0, sizeof(entry->szOSD));
                    std::memcpy(entry->szOSD, text.data(), std::min(text.size(), sizeof(entry->szOSD) - 1));
                    rtssSynced_ = true;
                }
                ++hdr->dwOSDFrame;
                break;
            }
        }
    }

    UnmapViewOfFile(view);
    CloseHandle(hMap);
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
        const auto& g = snap.gpus[snap.primaryGpuIndex];
        if (hudShowGpuLoadRow(cfg)) h += 22.0f;
        if (hudShowGpuClockRow(cfg, g)) h += 20.0f;
        if (hudShowGpuPowerRow(cfg, g)) h += 20.0f;
        if (cfg.hasHudMetric(HUD_VRAM)) h += 22.0f;
    }

    if (hudShowCpuMainRow(cfg, snap.cpu)) {
        h += 22.0f;
        if (hudShowCpuPowerSubRow(cfg, snap.cpu)) h += 20.0f;
    }
    if (cfg.hasHudMetric(HUD_CPU_CORES) && !snap.cpu.cores.empty()) h += 28.0f;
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
    D2D1_COLOR_F bg = theme::rgba(0x060A10, std::clamp(bgAlpha * 0.96f, 0.55f, 0.98f));
    D2D1_COLOR_F brd = theme::rgba(0x324663, bgAlpha);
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
    D2D1_COLOR_F bg = theme::rgba(0x060A10, std::clamp(bgAlpha * 0.96f, 0.55f, 0.98f));
    D2D1_COLOR_F brd = theme::rgba(0x324663, bgAlpha);
    d2d::drawRoundedCard(rt, brush, card, 10.0f, bg, brd, &theme::kAccentFps);

    const D2D1_COLOR_F kHudSubText = theme::rgba(0xCBD5E1);
    float y = oy + 8.0f;
    const float lx = ox + 12.0f;
    const float rx = ox + w - 12.0f;
    wchar_t buf[128];

    // Top compact HUD header
    d2d::drawText(rt, brush, fonts.tiny, L"PULSEMON HUD", D2D1::RectF(lx, y, lx + 110.0f, y + 14.0f), kHudSubText);
    if (snap.fps.benchmarkRecording) {
        std::swprintf(buf, 128, L"● REC %.0fs", snap.fps.benchmarkElapsedSec);
        d2d::drawText(rt, brush, fonts.tiny, buf, D2D1::RectF(lx + 110.0f, y, rx, y + 14.0f), theme::kAccentDanger, DWRITE_TEXT_ALIGNMENT_TRAILING);
    } else {
        std::wstring proc = utf8ToWide(snap.fps.active ? snap.fps.processName : snap.fps.source);
        D2D1_COLOR_F stCol = snap.fps.active ? theme::kAccentFps : (snap.fps.etwAccessDenied ? theme::kAccentWarn : kHudSubText);
        d2d::drawText(rt, brush, fonts.tiny, proc, D2D1::RectF(lx + 100.0f, y, rx, y + 14.0f), stCol, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    y += 18.0f;

    // 1. FPS Hero Row
    if (cfg.hasHudMetric(HUD_FPS)) {
        if (snap.fps.active) {
            std::swprintf(buf, 128, L"%.0f", snap.fps.fps);
            d2d::drawText(rt, brush, fonts.bigNum, buf, D2D1::RectF(lx, y, lx + 68.0f, y + 26.0f), theme::kAccentFps);
            d2d::drawText(rt, brush, fonts.tiny, L"FPS", D2D1::RectF(lx + 68.0f, y + 8.0f, lx + 98.0f, y + 24.0f), kHudSubText);
            std::swprintf(buf, 128, L"%.2f ms · %.0fHz", snap.fps.frametimeMs, snap.fps.displayRefreshHz);
            d2d::drawText(rt, brush, fonts.monoSmall, buf, D2D1::RectF(lx + 100.0f, y + 4.0f, rx, y + 24.0f), theme::kTextPrimary, DWRITE_TEXT_ALIGNMENT_TRAILING);
        } else {
            std::swprintf(buf, 128, L"%.0f Hz", snap.fps.displayRefreshHz);
            d2d::drawText(rt, brush, fonts.medNum, L"FPS --", D2D1::RectF(lx, y, lx + 90.0f, y + 24.0f), kHudSubText);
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
        d2d::drawText(rt, brush, fonts.monoTiny, buf, D2D1::RectF(lx, y, rx, y + 16.0f),
                      snap.fps.active ? theme::kTextPrimary : kHudSubText);
        y += 18.0f;
    }

    // 3. Live Frametime Oscilloscope (ONLY real game frametimes — never misleading CPU history!)
    if (cfg.hasHudMetric(HUD_FRAMETIME_GRAPH)) {
        D2D1_RECT_F gr = D2D1::RectF(lx, y, rx, y + 36.0f);
        if (snap.fps.active && snap.fps.recentFrametimesMs.size() >= 2) {
            float avgFt = static_cast<float>(std::max(4.0, snap.fps.frametimeAvgMs));
            float maxFt = std::max(33.3f, avgFt * 2.5f);
            d2d::drawSparkline(factory, rt, brush, gr,
                               snap.fps.recentFrametimesMs.data(), snap.fps.recentFrametimesMs.size(),
                               0.0f, maxFt, theme::kAccentFps, false, avgFt * 2.0f);
        } else {
            d2d::drawSparkline(factory, rt, brush, gr, nullptr, 0, 0.0f, 33.3f, theme::kAccentFps, false);
            std::wstring hint = snap.fps.etwRunning
                ? L"Waiting for 3D game frames..."
                : (snap.fps.etwAccessDenied ? L"Run as Admin for Kernel ETW FPS" : L"No active 3D frame stream");
            D2D1_COLOR_F hCol = snap.fps.etwAccessDenied ? theme::kAccentWarn : kHudSubText;
            d2d::drawText(rt, brush, fonts.tiny, hint, gr, hCol, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        y += 42.0f;
    }

    auto drawRow = [&](const wchar_t* tag, const D2D1_COLOR_F& accent, const std::wstring& col1, const std::wstring& col2, float rowH = 22.0f) {
        brush->SetColor(accent);
        rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(lx, y + 3.0f, lx + 3.0f, y + rowH - 5.0f), 1.5f, 1.5f), brush);
        d2d::drawText(rt, brush, fonts.labelBold, tag, D2D1::RectF(lx + 8.0f, y, lx + 46.0f, y + rowH - 2.0f), accent);
        d2d::drawText(rt, brush, fonts.monoSmall, col1, D2D1::RectF(lx + 48.0f, y, lx + 178.0f, y + rowH - 2.0f), theme::kTextPrimary);
        d2d::drawText(rt, brush, fonts.monoSmall, col2, D2D1::RectF(lx + 150.0f, y, rx, y + rowH - 2.0f), kHudSubText, DWRITE_TEXT_ALIGNMENT_TRAILING);
        y += rowH;
    };

    // 4. GPU Section
    if (snap.primaryGpuIndex >= 0 && snap.primaryGpuIndex < static_cast<int>(snap.gpus.size())) {
        const auto& g = snap.gpus[snap.primaryGpuIndex];

        if (hudShowGpuLoadRow(cfg)) {
            std::wstring c1;
            if (cfg.hasHudMetric(HUD_GPU_LOAD_TEMP)) {
                if (g.hasTempEdge) {
                    std::wstring gt = theme::fmtTemp(g.tempEdgeC, cfg.useFahrenheit);
                    std::swprintf(buf, 128, L"%3.0f%%  %ls", g.usagePct, gt.c_str());
                } else {
                    std::swprintf(buf, 128, L"%3.0f%%", g.usagePct);
                }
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

        if (hudShowGpuClockRow(cfg, g)) {
            std::wstring c1, c2;
            if (g.hasCoreClock && g.hasMemClock) {
                c1 = std::to_wstring(static_cast<int>(g.coreClockMhz)) + L" MHz Core";
                c2 = std::to_wstring(static_cast<int>(g.memClockMhz)) + L" MHz Mem";
            } else if (g.hasCoreClock) {
                c1 = std::to_wstring(static_cast<int>(g.coreClockMhz)) + L" MHz Core";
            } else {
                c1 = std::to_wstring(static_cast<int>(g.memClockMhz)) + L" MHz Mem";
            }
            drawRow(L"CLK", theme::rgba(0xC084FC), c1, c2, 20.0f);
        }

        if (hudShowGpuPowerRow(cfg, g)) {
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
            }
            std::wstring c2;
            if (g.hasFanRpm) {
                std::swprintf(buf, 128, L"%.0f RPM", g.fanRpm);
                c2 = buf;
            } else if (g.hasFanPct) {
                std::swprintf(buf, 128, L"Fan %.0f%%", g.fanPct);
                c2 = buf;
            }
            if (c1.empty()) { c1 = c2; c2.clear(); }
            drawRow(L"PWR", theme::rgba(0xE879F9), c1, c2, 20.0f);
        }

        if (cfg.hasHudMetric(HUD_VRAM)) {
            std::swprintf(buf, 128, L"%.2f / %.1f GB",
                          static_cast<double>(g.effectiveVramUsed()) / (1024.0 * 1024.0 * 1024.0),
                          static_cast<double>(g.effectiveVramTotal()) / (1024.0 * 1024.0 * 1024.0));
            wchar_t b2[32];
            std::swprintf(b2, 32, L"%.0f%%", g.vramUsedPct);
            drawRow(L"VRM", theme::rgba(0xA855F7), buf, b2, 22.0f);
        }
    }

    // 5. CPU Section
    if (hudShowCpuMainRow(cfg, snap.cpu)) {
        const bool showClk = cfg.hasHudMetric(HUD_CPU_CLOCKS);
        const bool showPwr = cfg.hasHudMetric(HUD_CPU_POWER) && snap.cpu.hasPower;
        const bool showLT  = cfg.hasHudMetric(HUD_CPU_LOAD_TEMP);

        std::wstring c1, c2;
        if (showLT) {
            if (snap.cpu.hasTemp) {
                std::wstring ct = theme::fmtTemp(snap.cpu.tempC, cfg.useFahrenheit);
                std::swprintf(buf, 128, L"%3.0f%%  %ls", snap.cpu.totalUsagePct, ct.c_str());
            } else {
                std::swprintf(buf, 128, L"%3.0f%%", snap.cpu.totalUsagePct);
            }
            c1 = buf;
            if (showClk) {
                std::swprintf(buf, 128, L"%.2f GHz", snap.cpu.avgClockMhz / 1000.0);
                c2 = buf;
            } else if (showPwr) {
                std::swprintf(buf, 128, L"%.1f W", snap.cpu.packagePowerW);
                c2 = buf;
            } else {
                std::swprintf(buf, 128, L"DPC %.1f%%", snap.cpu.dpcPct);
                c2 = buf;
            }
            drawRow(L"CPU", theme::kAccentCpu, c1, c2, 22.0f);

            if (hudShowCpuPowerSubRow(cfg, snap.cpu)) {
                std::swprintf(buf, 128, L"Pkg %.1f W", snap.cpu.packagePowerW);
                std::wstring p1 = buf;
                std::swprintf(buf, 128, L"Peak %.2f GHz", snap.cpu.maxClockMhz / 1000.0);
                drawRow(L"PWR", theme::rgba(0x7DD3FC), p1, buf, 20.0f);
            }
        } else {
            if (showClk) {
                std::swprintf(buf, 128, L"%.2f GHz (pk %.2f)", snap.cpu.avgClockMhz / 1000.0, snap.cpu.maxClockMhz / 1000.0);
                c1 = buf;
            }
            if (showPwr) {
                std::swprintf(buf, 128, L"%.1f W", snap.cpu.packagePowerW);
                c2 = buf;
            }
            drawRow(L"CPU", theme::kAccentCpu, c1.empty() ? c2 : c1, c1.empty() ? L"" : c2, 22.0f);
        }
    }

    // 6. Mini Per-Core Live Bars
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

    // 6b. AI NPU Row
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
    if (!hwnd_ || !visible_) return;

    // Auto-recover after fullscreen resolution / HDR / display mode switch
    if (needsRecreate_) {
        needsRecreate_ = false;
        if (useDComp_) {
            releaseDirectComposition();
            initDirectComposition();
        } else {
            if (dcBrush_) { dcBrush_->Release(); dcBrush_ = nullptr; }
            if (dcRt_)    { dcRt_->Release(); dcRt_ = nullptr; }
            initLayeredFallback();
        }
    }

    int dipW = 308, dipH = 220;
    measureSize(snap, cfg, dipW, dipH);

    int x = 14, y = 14, physW = dipW, physH = dipH;
    float dpi = 96.0f;
    computePlacement(dipW, dipH, cfg.overlayCorner, x, y, physW, physH, dpi);

    if (useDComp_ && d2dCtx_ && dcompBrush_ && swapChain_) {
        if (!resizeDCompSurface(physW, physH, dpi)) return;

        // Always keep window sized & positioned on the active game monitor AND at the very top of Z-order!
        bool needBounds = (x != lastX_ || y != lastY_ || physW != lastW_ || physH != lastH_);
        bool needZ      = (GetWindow(hwnd_, GW_HWNDPREV) != nullptr || !IsWindowVisible(hwnd_));
        if (needBounds || needZ) {
            UINT swpFlags = SWP_NOACTIVATE | SWP_SHOWWINDOW | (needBounds ? 0u : (SWP_NOMOVE | SWP_NOSIZE));
            SetWindowPos(hwnd_, HWND_TOPMOST, x, y, physW, physH, swpFlags);
            lastX_ = x;
            lastY_ = y;
            lastW_ = physW;
            lastH_ = physH;
        }

        d2dCtx_->BeginDraw();
        d2dCtx_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        renderHud(d2dFactory_, d2dCtx_, dcompBrush_, fonts_, snap, cfg,
                  0.0f, 0.0f, static_cast<float>(dipW), static_cast<float>(dipH));
        HRESULT hr = d2dCtx_->EndDraw();
        if (hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET) || FAILED(hr)) {
            needsRecreate_ = true;
            return;
        }
        hr = swapChain_->Present(0, 0);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            needsRecreate_ = true;
            return;
        }
        if (dcompDevice_) dcompDevice_->Commit();
    } else if (dcRt_ && dcBrush_) {
        ensureLayeredSurface(physW, physH);
        if (!memDc_ || !dibBmp_) return;

        RECT rc{ 0, 0, physW, physH };
        if (FAILED(dcRt_->BindDC(memDc_, &rc))) return;
        dcRt_->SetDpi(dpi, dpi);

        dcRt_->BeginDraw();
        dcRt_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        renderHud(d2dFactory_, dcRt_, dcBrush_, fonts_, snap, cfg,
                  0.0f, 0.0f, static_cast<float>(dipW), static_cast<float>(dipH));
        HRESULT hr = dcRt_->EndDraw();
        if (hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
            needsRecreate_ = true;
            return;
        }

        POINT ptDst{ x, y };
        SIZE szWnd{ physW, physH };
        POINT ptSrc{ 0, 0 };
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;
        UpdateLayeredWindow(hwnd_, nullptr, &ptDst, &szWnd, memDc_, &ptSrc, 0, &bf, ULW_ALPHA);
        ensureTopmost();
    }

    // Optional RTSS Exclusive-Fullscreen OSD sync (activates automatically if RTSS is running & enabled)
    if (cfg.overlayRtssSync) {
        syncRtssOsd(snap, cfg, false);
    } else if (rtssSynced_) {
        syncRtssOsd(snap, cfg, true);
    }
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
