#pragma once

#include "telemetry/telemetry_types.h"
#include "app_config.h"
#include "ui/d2d_helpers.h"
#include <d2d1_1.h>
#include <dwrite.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <string>

namespace pm {

class OverlayWindow {
public:
    OverlayWindow() = default;
    ~OverlayWindow();

    bool create(HINSTANCE hInst, ID2D1Factory* d2dFactory, IDWriteFactory* dwFactory);
    void destroy();

    void setVisible(bool visible);
    bool isVisible() const { return visible_; }
    bool isUsingDirectComposition() const { return useDComp_; }
    bool isRtssSynced() const { return rtssSynced_; }

    void update(const TelemetrySnapshot& snap, const AppConfig& cfg);
    void ensureTopmost();

    // Measure & render exact HUD into any Direct2D target (used both by real HUD and Dashboard live WYSIWYG preview!)
    static void measureSize(const TelemetrySnapshot& snap, const AppConfig& cfg, int& outW, int& outH);
    static void renderHud(ID2D1Factory* factory, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                          const d2d::FontPack& fonts, const TelemetrySnapshot& snap,
                          const AppConfig& cfg, float originX, float originY, float w, float h);

    // Capture exact rendered HUD overlay to PNG (for verification)
    bool captureToPng(const std::wstring& path, const TelemetrySnapshot& snap, const AppConfig& cfg);

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static void CALLBACK winEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd,
                                      LONG idObject, LONG idChild, DWORD dwEventThread, DWORD dwmsEventTime);
    static OverlayWindow* s_instance;

    bool initDirectComposition();
    void releaseDirectComposition();
    bool resizeDCompSurface(int physW, int physH, float dpi);

    bool initLayeredFallback();
    void releaseLayeredSurface();
    void ensureLayeredSurface(int physW, int physH);

    void computePlacement(int dipW, int dipH, int corner, int& outX, int& outY, int& outPhysW, int& outPhysH, float& outDpi);
    void syncRtssOsd(const TelemetrySnapshot& snap, const AppConfig& cfg, bool clearOnly);

    static void renderFull(ID2D1Factory* factory, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                           const d2d::FontPack& fonts, const TelemetrySnapshot& snap,
                           const AppConfig& cfg, float ox, float oy, float w, float h);
    static void renderCompact(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                              const d2d::FontPack& fonts, const TelemetrySnapshot& snap,
                              const AppConfig& cfg, float ox, float oy, float w, float h);

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    HWINEVENTHOOK fgHook_ = nullptr;
    bool visible_ = false;
    bool useDComp_ = false;
    bool needsRecreate_ = false;
    bool rtssSynced_ = false;

    ID2D1Factory* d2dFactory_ = nullptr;
    IDWriteFactory* dwFactory_ = nullptr;
    d2d::FontPack fonts_{};

    // Hardware DirectComposition + DXGI Flip-Model SwapChain (works over FSO / Independent Flip MPO & ARM64!)
    HMODULE dcompDll_ = nullptr;
    ID3D11Device* d3dDevice_ = nullptr;
    IDXGIDevice* dxgiDevice_ = nullptr;
    IDXGISwapChain1* swapChain_ = nullptr;
    ID2D1Factory1* d2dFactory1_ = nullptr;
    ID2D1Device* d2dDevice_ = nullptr;
    ID2D1DeviceContext* d2dCtx_ = nullptr;
    ID2D1Bitmap1* targetBmp_ = nullptr;
    ID2D1SolidColorBrush* dcompBrush_ = nullptr;
    IDCompositionDevice* dcompDevice_ = nullptr;
    IDCompositionTarget* dcompTarget_ = nullptr;
    IDCompositionVisual* dcompVisual_ = nullptr;

    // Fallback GDI/D2D Layered Surface
    ID2D1DCRenderTarget* dcRt_ = nullptr;
    ID2D1SolidColorBrush* dcBrush_ = nullptr;
    HDC memDc_ = nullptr;
    HBITMAP dibBmp_ = nullptr;
    HGDIOBJ oldBmp_ = nullptr;

    int surfW_ = 0;
    int surfH_ = 0;
    int lastX_ = -99999;
    int lastY_ = -99999;
    int lastW_ = 0;
    int lastH_ = 0;
};

} // namespace pm
