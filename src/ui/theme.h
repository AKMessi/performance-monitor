#pragma once

#include <d2d1.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>

namespace pm::theme {

constexpr D2D1_COLOR_F rgba(uint32_t hex, float a = 1.0f) {
    return D2D1_COLOR_F{
        static_cast<float>((hex >> 16) & 0xFF) / 255.0f,
        static_cast<float>((hex >> 8) & 0xFF) / 255.0f,
        static_cast<float>(hex & 0xFF) / 255.0f,
        a
    };
}

// Precision Carbon-Obsidian Telemetry Palette
constexpr D2D1_COLOR_F kBgCanvas      = rgba(0x090C12);
constexpr D2D1_COLOR_F kBgHeader      = rgba(0x0D121B);
constexpr D2D1_COLOR_F kBgCard        = rgba(0x111722);
constexpr D2D1_COLOR_F kBgCardAlt     = rgba(0x161E2D);
constexpr D2D1_COLOR_F kBgChip        = rgba(0x192334);
constexpr D2D1_COLOR_F kBgChipHover   = rgba(0x233148);
constexpr D2D1_COLOR_F kBorder        = rgba(0x1E2A3D);
constexpr D2D1_COLOR_F kBorderBright  = rgba(0x2D3E59);

constexpr D2D1_COLOR_F kTextPrimary   = rgba(0xF1F5F9);
constexpr D2D1_COLOR_F kTextSecondary = rgba(0x94A3B8);
constexpr D2D1_COLOR_F kTextMuted     = rgba(0x64748B);

// Semantic Telemetry Accents
constexpr D2D1_COLOR_F kAccentFps     = rgba(0x10E88A); // Electric Emerald
constexpr D2D1_COLOR_F kAccentCpu     = rgba(0x38BDF8); // Cyber Cyan
constexpr D2D1_COLOR_F kAccentGpu     = rgba(0xA855F7); // Vivid Violet
constexpr D2D1_COLOR_F kAccentNpu     = rgba(0xEC4899); // Electric AI Rose
constexpr D2D1_COLOR_F kAccentMem     = rgba(0xF59E0B); // Warm Amber
constexpr D2D1_COLOR_F kAccentStorage = rgba(0x14B8A6); // Teal
constexpr D2D1_COLOR_F kAccentNet     = rgba(0x818CF8); // Indigo
constexpr D2D1_COLOR_F kAccentWarn    = rgba(0xF59E0B);
constexpr D2D1_COLOR_F kAccentDanger  = rgba(0xEF4444);
constexpr D2D1_COLOR_F kAccentGood    = rgba(0x22C55E);

inline D2D1_COLOR_F lerpColor(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return D2D1_COLOR_F{
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t
    };
}

inline D2D1_COLOR_F thermalColor(double tempC) {
    if (tempC <= 45.0) return kAccentCpu;
    if (tempC <= 65.0) return lerpColor(kAccentCpu, kAccentGood, static_cast<float>((tempC - 45.0) / 20.0));
    if (tempC <= 78.0) return lerpColor(kAccentGood, kAccentWarn, static_cast<float>((tempC - 65.0) / 13.0));
    if (tempC <= 90.0) return lerpColor(kAccentWarn, kAccentDanger, static_cast<float>((tempC - 78.0) / 12.0));
    return kAccentDanger;
}

inline D2D1_COLOR_F loadColor(double pct, const D2D1_COLOR_F& base) {
    if (pct >= 90.0) return kAccentDanger;
    if (pct >= 75.0) return kAccentWarn;
    return base;
}

inline std::wstring fmtTemp(double c, bool fahrenheit) {
    wchar_t buf[32];
    if (fahrenheit) {
        std::swprintf(buf, 32, L"%.0f°F", c * 9.0 / 5.0 + 32.0);
    } else {
        std::swprintf(buf, 32, L"%.0f°C", c);
    }
    return buf;
}

inline std::wstring fmtBytesGB(uint64_t bytes) {
    wchar_t buf[32];
    double gb = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    if (gb >= 10.0) std::swprintf(buf, 32, L"%.1f GB", gb);
    else if (gb >= 1.0) std::swprintf(buf, 32, L"%.2f GB", gb);
    else std::swprintf(buf, 32, L"%.0f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    return buf;
}

inline std::wstring fmtClockGHz(double mhz) {
    wchar_t buf[32];
    if (mhz >= 1000.0) std::swprintf(buf, 32, L"%.2f GHz", mhz / 1000.0);
    else std::swprintf(buf, 32, L"%.0f MHz", mhz);
    return buf;
}

inline std::wstring fmtUptime(uint64_t sec) {
    uint64_t d = sec / 86400;
    uint64_t h = (sec % 86400) / 3600;
    uint64_t m = (sec % 3600) / 60;
    uint64_t s = sec % 60;
    wchar_t buf[48];
    if (d > 0) std::swprintf(buf, 48, L"%llud %02lluh %02llum", d, h, m);
    else std::swprintf(buf, 48, L"%02lluh %02llum %02llus", h, m, s);
    return buf;
}

inline std::wstring fmtCountK(double v) {
    wchar_t buf[32];
    if (v >= 1e6) std::swprintf(buf, 32, L"%.2fM/s", v / 1e6);
    else if (v >= 1e3) std::swprintf(buf, 32, L"%.1fK/s", v / 1e3);
    else std::swprintf(buf, 32, L"%.0f/s", v);
    return buf;
}

} // namespace pm::theme
