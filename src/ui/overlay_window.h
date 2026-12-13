#pragma once

#include "telemetry/telemetry_types.h"
#include "app_config.h"
#include "ui/d2d_helpers.h"
#include <d2d1.h>
#include <dwrite.h>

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

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    void ensureSurface(int width, int height);
    void releaseSurface();
    void renderFull(const TelemetrySnapshot& snap, const AppConfig& cfg, float w, float h);
    void renderCompact(const TelemetrySnapshot& snap, const AppConfig& cfg, float w, float h);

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
