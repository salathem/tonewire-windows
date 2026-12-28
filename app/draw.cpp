// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include "draw.h"
#include "words.h"
#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include "../core/settings.h"
#pragma comment(lib, "d2d1")
#pragma comment(lib, "dwrite")
#pragma comment(lib, "dwmapi")

namespace tw {
Look g_look;

namespace {
ID2D1Factory* g_factory;
ID2D1DCRenderTarget* g_target;
ID2D1SolidColorBrush* g_brush;
ID2D1StrokeStyle* g_dashes;
IDWriteFactory* g_write;
std::wstring g_words = L"Segoe UI", g_signs = L"Segoe MDL2 Assets";
std::map<std::tuple<int, int, int>, IDWriteTextFormat*> g_format;

template <class T>
void drop(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

void factories() {
    if (g_factory) return;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_factory)) ||
        FAILED(
            DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_write)))
        return;
    const float dash[] = {3, 2.5f};
    g_factory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                                                             D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_ROUND, 10,
                                                             D2D1_DASH_STYLE_CUSTOM, 0),
                                 dash, 2, &g_dashes);
    // Windows 11 has newer fonts than Windows 10.
    IDWriteFontCollection* all = nullptr;
    if (FAILED(g_write->GetSystemFontCollection(&all))) return;
    UINT32 i;
    BOOL there = FALSE;
    if (SUCCEEDED(all->FindFamilyName(L"Segoe UI Variable Text", &i, &there)) && there)
        g_words = L"Segoe UI Variable Text";
    if (SUCCEEDED(all->FindFamilyName(L"Segoe Fluent Icons", &i, &there)) && there)
        g_signs = L"Segoe Fluent Icons";
    all->Release();
}

enum Weight { Normal, Bold, Sign };

IDWriteTextFormat* format(double size, Weight w, At at) {
    IDWriteTextFormat*& f = g_format[{(int)std::lround(size * 10), (int)w, (int)at}];
    if (f || !g_write) return f;
    if (FAILED(g_write->CreateTextFormat((w == Sign ? g_signs : g_words).c_str(), nullptr,
                                         w == Bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, (float)size,
                                         german() ? L"de-ch" : L"en-us", &f)))
        return nullptr;
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f->SetTextAlignment(at == At::Left    ? DWRITE_TEXT_ALIGNMENT_LEADING
                        : at == At::Right ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                          : DWRITE_TEXT_ALIGNMENT_CENTER);
    if (w != Sign) {
        IDWriteInlineObject* dots = nullptr;
        const DWRITE_TRIMMING cut{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        if (SUCCEEDED(g_write->CreateEllipsisTrimmingSign(f, &dots))) {
            f->SetTrimming(&cut, dots);
            dots->Release();
        }
    }
    return f;
}

IDWriteTextLayout* layout(const std::wstring& t, double size, bool bold, double w, bool several) {
    IDWriteTextFormat* f = format(size, bold ? Bold : Normal, At::Left);
    IDWriteTextLayout* l = nullptr;
    if (!f || FAILED(g_write->CreateTextLayout(t.c_str(), (UINT32)t.size(), f, (float)w, 10000, &l)))
        return nullptr;
    l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (several) {
        l->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        const DWRITE_TRIMMING none{};
        l->SetTrimming(&none, nullptr);
    }
    return l;
}

ID2D1SolidColorBrush* brush(COLORREF c, double alpha) {
    g_brush->SetColor(
        D2D1::ColorF(GetRValue(c) / 255.f, GetGValue(c) / 255.f, GetBValue(c) / 255.f, (float)alpha));
    return g_brush;
}
}  // namespace

void readLook() {
    DWORD light = 1, n = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &n);
    wchar_t t[4];
    if (GetEnvironmentVariableW(L"TONEWIRE_DARK", t, 4) == 1) light = t[0] == L'0';
    g_look = light ? Look{false,
                          RGB(255, 255, 255),
                          RGB(0xf8, 0xf8, 0xf8),
                          RGB(0xe8, 0xe8, 0xe8),
                          RGB(0xed, 0xed, 0xed),
                          RGB(0x73, 0x73, 0x73),
                          RGB(0x1b, 0x1b, 0x1b),
                          RGB(0xd6, 0xd6, 0xd6),
                          RGB(0xfd, 0xfd, 0xfd),
                          RGB(0xf4, 0xf4, 0xf4),
                          kBlue}
                   : Look{true,
                          RGB(0x1f, 0x1f, 0x1f),
                          RGB(0x29, 0x29, 0x29),
                          RGB(0x38, 0x38, 0x38),
                          RGB(0x3d, 0x3d, 0x3d),
                          RGB(0x9e, 0x9e, 0x9e),
                          RGB(255, 255, 255),
                          RGB(0x45, 0x45, 0x45),
                          RGB(0x37, 0x37, 0x37),
                          RGB(0x40, 0x40, 0x40),
                          RGB(0x4a, 0x9b, 0xff)};
    // The menus of Windows follow only if they are told so. Number 135 has no name, but has been there since
    // Windows 10 1903; without it they stay light.
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    using Allow = int(WINAPI*)(int);
    using Again = void(WINAPI*)();
    if (auto f = ux ? (Allow)(void*)GetProcAddress(ux, MAKEINTRESOURCEA(135)) : nullptr) {
        f(light ? 3 : 2);
        if (auto z = (Again)(void*)GetProcAddress(ux, MAKEINTRESOURCEA(136))) z();
    }
}

void frameLook(HWND w) {
    const BOOL dark = g_look.dark;
    DwmSetWindowAttribute(w, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
}

Canvas::Canvas(HDC d, const RECT& r, float scale) : scale_(scale) {
    factories();
    if (!g_factory) return;
    if (!g_target) {
        const auto p = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        if (FAILED(g_factory->CreateDCRenderTarget(&p, &g_target)) ||
            FAILED(g_target->CreateSolidColorBrush(D2D1::ColorF(0), &g_brush))) {
            drop(g_target);
            return;
        }
    }
    if (FAILED(g_target->BindDC(d, &r))) return;
    g_target->SetDpi(96 * scale, 96 * scale);
    g_target->BeginDraw();
    ok_ = true;
}

Canvas::~Canvas() {
    if (ok_ && FAILED(g_target->EndDraw())) {
        drop(g_brush);
        drop(g_target);
    }
}

double Canvas::snap(double v) const { return std::round(v * scale_) / scale_; }

void Canvas::fill(COLORREF c) {
    if (ok_) g_target->Clear(D2D1::ColorF(GetRValue(c) / 255.f, GetGValue(c) / 255.f, GetBValue(c) / 255.f));
}

void Canvas::box(double x, double y, double w, double h, double r, COLORREF c, double alpha) {
    if (!ok_ || h <= 0) return;
    x = snap(x);
    y = snap(y);
    w = std::max(snap(w), 1.0 / scale_);
    h = std::max(snap(h), 1.0 / scale_);
    const D2D1_RECT_F q = D2D1::RectF((float)x, (float)y, (float)(x + w), (float)(y + h));
    if (r > 0)
        g_target->FillRoundedRectangle(D2D1::RoundedRect(q, (float)r, (float)r), brush(c, alpha));
    else
        g_target->FillRectangle(q, brush(c, alpha));
}

void Canvas::frame(double x, double y, double w, double h, double r, COLORREF c, bool dashed, double thick,
                   double alpha) {
    if (!ok_) return;
    const double t = std::max(1.0, std::round(thick * scale_)) / scale_, m = t / 2;
    x = snap(x) + m;
    y = snap(y) + m;
    w = snap(w) - t;
    h = snap(h) - t;
    g_target->DrawRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF((float)x, (float)y, (float)(x + w), (float)(y + h)), (float)(r - m),
                          (float)(r - m)),
        brush(c, alpha), (float)t, dashed ? g_dashes : nullptr);
}

void Canvas::dot(double x, double y, double r, COLORREF c, double alpha) {
    if (ok_)
        g_target->FillEllipse(D2D1::Ellipse(D2D1::Point2F((float)x, (float)y), (float)r, (float)r),
                              brush(c, alpha));
}

void Canvas::text(double x, double y, double w, double h, const std::wstring& t, double size, COLORREF c,
                  bool bold, At at, double alpha) {
    if (IDWriteTextFormat* f = ok_ ? format(size, bold ? Bold : Normal, at) : nullptr)
        g_target->DrawText(t.c_str(), (UINT32)t.size(), f,
                           D2D1::RectF((float)x, (float)y, (float)(x + w), (float)(y + h)), brush(c, alpha));
}

void Canvas::sign(double x, double y, double w, double h, wchar_t s, double size, COLORREF c, double alpha) {
    if (IDWriteTextFormat* f = ok_ ? format(size, Sign, At::Middle) : nullptr)
        g_target->DrawText(&s, 1, f, D2D1::RectF((float)x, (float)y, (float)(x + w), (float)(y + h)),
                           brush(c, alpha));
}

void Canvas::headphones(double x, double y, double z, COLORREF c, double alpha) {
    ID2D1PathGeometry* g = nullptr;
    if (!ok_ || FAILED(g_factory->CreatePathGeometry(&g))) return;
    ID2D1GeometrySink* s = nullptr;
    const float r = (float)(z * 0.43), px = (float)x, py = (float)(y + z * 0.04);
    if (SUCCEEDED(g->Open(&s))) {
        s->BeginFigure(D2D1::Point2F(px - r, py + r * 0.6f), D2D1_FIGURE_BEGIN_HOLLOW);
        s->AddLine(D2D1::Point2F(px - r, py));
        s->AddArc(D2D1::ArcSegment(D2D1::Point2F(px + r, py), D2D1::SizeF(r, r), 0,
                                   D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
        s->AddLine(D2D1::Point2F(px + r, py + r * 0.6f));
        s->EndFigure(D2D1_FIGURE_END_OPEN);
        s->Close();
        s->Release();
        brush(c, alpha);
        g_target->DrawGeometry(g, g_brush, (float)(z * 0.13));
        const float b = (float)(z * 0.24), h = (float)(z * 0.42), o = (float)(z * 0.06),
                    k = (float)(z * 0.09);
        for (float l : {px - r - o, px + r + o - b})
            g_target->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(l, py + k, l + b, py + k + h), k, k),
                                           g_brush);
    }
    g->Release();
}

double Canvas::lines(double x, double y, double w, const std::wstring& t, double size, COLORREF c, bool bold,
                     bool draw) {
    IDWriteTextLayout* l = t.empty() ? nullptr : layout(t, size, bold, w, true);
    if (!l) return 0;
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    if (draw && ok_) g_target->DrawTextLayout(D2D1::Point2F((float)x, (float)y), l, brush(c, 1));
    l->Release();
    return std::ceil(m.height);
}

double Canvas::width(const std::wstring& t, double size, bool bold) {
    IDWriteTextLayout* l = layout(t, size, bold, 10000, false);
    if (!l) return 0;
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    l->Release();
    return m.widthIncludingTrailingWhitespace;
}

HFONT controlFont(double pt, float scale) {
    factories();
    return CreateFontW(-(int)std::lround(pt * scale), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                       CLEARTYPE_QUALITY, 0, g_words.c_str());
}

}  // namespace tw
