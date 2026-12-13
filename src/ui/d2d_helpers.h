#pragma once

#include "ui/theme.h"
#include <d2d1.h>
#include <dwrite.h>
#include <cmath>
#include <vector>
#include <string>
#include <algorithm>

namespace pm::d2d {

struct FontPack {
    IDWriteTextFormat* brand = nullptr;
    IDWriteTextFormat* title = nullptr;
    IDWriteTextFormat* label = nullptr;
    IDWriteTextFormat* labelBold = nullptr;
    IDWriteTextFormat* smallTxt = nullptr;
    IDWriteTextFormat* tiny = nullptr;
    IDWriteTextFormat* heroNum = nullptr;
    IDWriteTextFormat* bigNum = nullptr;
    IDWriteTextFormat* medNum = nullptr;
    IDWriteTextFormat* monoSmall = nullptr;
    IDWriteTextFormat* monoTiny = nullptr;

    void release() {
        auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
        rel(brand); rel(title); rel(label); rel(labelBold); rel(smallTxt); rel(tiny);
        rel(heroNum); rel(bigNum); rel(medNum); rel(monoSmall); rel(monoTiny);
    }

    bool init(IDWriteFactory* dw) {
        if (!dw) return false;
        auto mk = [&](const wchar_t* face, DWRITE_FONT_WEIGHT w, float sz, IDWriteTextFormat** out,
                      DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
            HRESULT hr = dw->CreateTextFormat(face, nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                              DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", out);
            if (SUCCEEDED(hr) && *out) {
                (*out)->SetTextAlignment(align);
                (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
                (*out)->SetTrimming(&trim, nullptr);
            }
            return SUCCEEDED(hr);
        };

        mk(L"Segoe UI", DWRITE_FONT_WEIGHT_BOLD,      16.0f, &brand);
        mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.0f, &title);
        mk(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,    12.0f, &label);
        mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.0f, &labelBold);
        mk(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL,    11.0f, &smallTxt);
        mk(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 10.0f, &tiny);

        mk(L"Consolas", DWRITE_FONT_WEIGHT_BOLD,      34.0f, &heroNum);
        mk(L"Consolas", DWRITE_FONT_WEIGHT_BOLD,      22.0f, &bigNum);
        mk(L"Consolas", DWRITE_FONT_WEIGHT_SEMI_BOLD, 14.5f, &medNum);
        mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL,    11.5f, &monoSmall);
        mk(L"Consolas", DWRITE_FONT_WEIGHT_NORMAL,    10.0f, &monoTiny);
        return true;
    }
};

inline void drawText(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                     IDWriteTextFormat* fmt, const std::wstring& text,
                     const D2D1_RECT_F& rect, const D2D1_COLOR_F& color,
                     DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
    if (!rt || !brush || !fmt || text.empty()) return;
    brush->SetColor(color);
    fmt->SetTextAlignment(align);
    rt->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), fmt, rect, brush,
                  D2D1_DRAW_TEXT_OPTIONS_CLIP);
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}

inline void drawRoundedCard(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                            const D2D1_RECT_F& r, float radius,
                            const D2D1_COLOR_F& bg, const D2D1_COLOR_F& border,
                            const D2D1_COLOR_F* topAccent = nullptr) {
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
    brush->SetColor(bg);
    rt->FillRoundedRectangle(rr, brush);

    if (topAccent) {
        D2D1_RECT_F accentRect = D2D1::RectF(r.left + radius, r.top, r.right - radius, r.top + 2.0f);
        if (accentRect.right > accentRect.left) {
            D2D1_COLOR_F ac = *topAccent;
            ac.a *= 0.85f;
            brush->SetColor(ac);
            rt->FillRectangle(accentRect, brush);
        }
    }

    brush->SetColor(border);
    rt->DrawRoundedRectangle(rr, brush, 1.0f);
}

inline void drawProgressBar(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                            const D2D1_RECT_F& r, double pct,
                            const D2D1_COLOR_F& fillCol, const D2D1_COLOR_F& trackCol) {
    float h = r.bottom - r.top;
    float rad = h * 0.5f;
    brush->SetColor(trackCol);
    rt->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush);

    float clamped = static_cast<float>(std::clamp(pct, 0.0, 100.0) / 100.0);
    float fw = (r.right - r.left) * clamped;
    if (fw > 1.5f) {
        D2D1_RECT_F fr = D2D1::RectF(r.left, r.top, r.left + std::max(fw, h), r.bottom);
        if (fr.right > r.right) fr.right = r.right;
        brush->SetColor(fillCol);
        rt->FillRoundedRectangle(D2D1::RoundedRect(fr, rad, rad), brush);
    }
}

inline void drawArcGauge(ID2D1Factory* factory, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                         ID2D1StrokeStyle* roundStroke,
                         float cx, float cy, float radius, float strokeW,
                         double pct, const D2D1_COLOR_F& accentCol, const D2D1_COLOR_F& trackCol) {
    if (!factory || !rt || !brush) return;
    constexpr float kStartDeg = 135.0f;
    constexpr float kSweepDeg = 270.0f;
    constexpr float kPi = 3.14159265358979323846f;

    auto drawArc = [&](float sweepDeg, const D2D1_COLOR_F& col) {
        if (sweepDeg <= 0.5f) return;
        float a0 = kStartDeg * kPi / 180.0f;
        float a1 = (kStartDeg + sweepDeg) * kPi / 180.0f;
        D2D1_POINT_2F p0 = D2D1::Point2F(cx + std::cos(a0) * radius, cy + std::sin(a0) * radius);
        D2D1_POINT_2F p1 = D2D1::Point2F(cx + std::cos(a1) * radius, cy + std::sin(a1) * radius);

        ID2D1PathGeometry* geo = nullptr;
        if (FAILED(factory->CreatePathGeometry(&geo)) || !geo) return;
        ID2D1GeometrySink* sink = nullptr;
        if (SUCCEEDED(geo->Open(&sink)) && sink) {
            sink->BeginFigure(p0, D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddArc(D2D1::ArcSegment(
                p1,
                D2D1::SizeF(radius, radius),
                0.0f,
                D2D1_SWEEP_DIRECTION_CLOCKWISE,
                (sweepDeg > 180.0f) ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            sink->Release();

            brush->SetColor(col);
            rt->DrawGeometry(geo, brush, strokeW, roundStroke);
        }
        geo->Release();
    };

    drawArc(kSweepDeg, trackCol);
    float activeSweep = static_cast<float>(std::clamp(pct, 0.0, 100.0) / 100.0) * kSweepDeg;
    drawArc(activeSweep, accentCol);
}

inline void drawSparkline(ID2D1Factory* factory, ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                          const D2D1_RECT_F& r, const float* values, size_t count,
                          float minVal, float maxVal, const D2D1_COLOR_F& lineCol,
                          bool showGrid = true, float spikeThreshold = 0.0f) {
    if (!factory || !rt || !brush) return;
    float w = r.right - r.left;
    float h = r.bottom - r.top;
    if (w < 8.0f || h < 8.0f) return;

    // Subtle dark graph well
    brush->SetColor(theme::rgba(0x0B1018, 0.9f));
    rt->FillRoundedRectangle(D2D1::RoundedRect(r, 5.0f, 5.0f), brush);

    if (showGrid) {
        brush->SetColor(theme::rgba(0x1E2A3D, 0.55f));
        for (int i = 1; i <= 3; ++i) {
            float gy = r.top + h * (static_cast<float>(i) / 4.0f);
            rt->DrawLine(D2D1::Point2F(r.left + 2, gy), D2D1::Point2F(r.right - 2, gy), brush, 0.75f);
        }
    }

    if (count < 2 || !values) {
        brush->SetColor(theme::kBorder);
        rt->DrawRoundedRectangle(D2D1::RoundedRect(r, 5.0f, 5.0f), brush, 0.75f);
        return;
    }

    float range = maxVal - minVal;
    if (range < 0.001f) range = 1.0f;
    float pad = 3.0f;
    float innerW = w - pad * 2.0f;
    float innerH = h - pad * 2.0f;

    auto ptAt = [&](size_t i) -> D2D1_POINT_2F {
        float x = r.left + pad + (static_cast<float>(i) / static_cast<float>(count - 1)) * innerW;
        float norm = std::clamp((values[i] - minVal) / range, 0.0f, 1.0f);
        float y = r.bottom - pad - norm * innerH;
        return D2D1::Point2F(x, y);
    };

    // Area fill under polyline
    ID2D1PathGeometry* fillGeo = nullptr;
    if (SUCCEEDED(factory->CreatePathGeometry(&fillGeo)) && fillGeo) {
        ID2D1GeometrySink* sink = nullptr;
        if (SUCCEEDED(fillGeo->Open(&sink)) && sink) {
            D2D1_POINT_2F firstPt = ptAt(0);
            sink->BeginFigure(D2D1::Point2F(firstPt.x, r.bottom - pad), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(firstPt);
            for (size_t i = 1; i < count; ++i) sink->AddLine(ptAt(i));
            D2D1_POINT_2F lastPt = ptAt(count - 1);
            sink->AddLine(D2D1::Point2F(lastPt.x, r.bottom - pad));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            sink->Release();

            D2D1_COLOR_F fillC = lineCol;
            fillC.a = 0.16f;
            brush->SetColor(fillC);
            rt->FillGeometry(fillGeo, brush);
        }
        fillGeo->Release();
    }

    // Crisp vector curve
    for (size_t i = 1; i < count; ++i) {
        D2D1_POINT_2F p0 = ptAt(i - 1);
        D2D1_POINT_2F p1 = ptAt(i);
        D2D1_COLOR_F segCol = lineCol;
        if (spikeThreshold > 0.0f && (values[i] > spikeThreshold || values[i - 1] > spikeThreshold)) {
            segCol = theme::kAccentDanger;
        }
        brush->SetColor(segCol);
        rt->DrawLine(p0, p1, brush, 1.6f);
    }

    // Glowing live tail dot
    D2D1_POINT_2F tail = ptAt(count - 1);
    D2D1_COLOR_F glow = lineCol; glow.a = 0.35f;
    brush->SetColor(glow);
    rt->FillEllipse(D2D1::Ellipse(tail, 4.5f, 4.5f), brush);
    brush->SetColor(lineCol);
    rt->FillEllipse(D2D1::Ellipse(tail, 2.2f, 2.2f), brush);

    brush->SetColor(theme::kBorder);
    rt->DrawRoundedRectangle(D2D1::RoundedRect(r, 5.0f, 5.0f), brush, 0.75f);
}

inline void drawChip(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush,
                     IDWriteTextFormat* fmt, const D2D1_RECT_F& r,
                     const std::wstring& text, const D2D1_COLOR_F& bg,
                     const D2D1_COLOR_F& fg, const D2D1_COLOR_F& border) {
    float rad = (r.bottom - r.top) * 0.38f;
    brush->SetColor(bg);
    rt->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush);
    brush->SetColor(border);
    rt->DrawRoundedRectangle(D2D1::RoundedRect(r, rad, rad), brush, 1.0f);
    drawText(rt, brush, fmt, text, r, fg, DWRITE_TEXT_ALIGNMENT_CENTER);
}

inline bool ptInRect(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

} // namespace pm::d2d
