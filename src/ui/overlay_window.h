#pragma once

#include "telemetry/telemetry_types.h"
#include "app_config.h"
#include "ui/d2d_helpers.h"
#include <d2d1.h>
#include <dwrite.h>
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

    void update(const TelemetrySnapshot& snap, const AppConfig& cfg);

    // Measure & render exact HUD into any Direct2D target (used both by real HUD and Dashboard live WYSIWYG preview!)
    static void measureSize(const TelemetrySnapshot& snap, const AppConfig& cfg, int& outW, int& outH);
    static void renderHud(ID2D1Factory* factory, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                          const d2d::FontPack& fonts, const TelemetrySnapshot& snap,
                          const AppConfig& cfg, float originX, float originY, float w, float h);

    // Capture exact rendered HUD overlay to PNG (for verification)
    bool captureToPng(const std::wstring& path, const TelemetrySnapshot& snap, const AppConfig& cfg);

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    void ensureSurface(int width, int height);
    void releaseSurface();

    static void renderFull(ID2D1Factory* factory, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                           const d2d::FontPack& fonts, const TelemetrySnapshot& snap,
                           const AppConfig& cfg, float ox, float oy, float w, float h);
    static void renderCompact(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                              const d2d::FontPack& fonts, const TelemetrySnapshot& snap,
                              const AppConfig& cfg, float ox, float oy, float w, float h);

    HWND hwnd_ = nullptr;
    bool visible_ = false;

    ID2D1Factory* d2dFactory_ = nullptr;
    IDWriteFactory* dwFactory_ = nullptr;
    ID2D1DCRenderTarget* dcRt_ = nullptr;
    ID2D1SolidColorBrush* brush_ = nullptr;
    d2d::FontPack fonts_{};

    HDC memDc_ = nullptr;
    HBITMAP dibBmp_ = nullptr;
    HGDIOBJ oldBmp_ = nullptr;
    int surfW_ = 0;
    int surfH_ = 0;
};

} // namespace pm
