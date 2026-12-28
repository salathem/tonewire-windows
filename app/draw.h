// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Drawing in the style of Windows 11, light and dark. All measures are points: 1/96 inch, whatever the scale
// of the screen is.
#pragma once
#include <windows.h>
#include <string>

namespace tw {

struct Look {
    bool dark = false;
    COLORREF window, field, empty, bar, quiet, text, line, control, hover, link;
};

extern Look g_look;
void readLook();         // takes over light or dark from Windows. Tests set TONEWIRE_DARK
void frameLook(HWND w);  // title bar in the same look
constexpr COLORREF kGreen = RGB(0x40, 0xbf, 0x61), kYellow = RGB(0xff, 0xcc, 0x33),
                   kRed = RGB(0xf2, 0x4d, 0x40), kOrange = RGB(0xf5, 0x8f, 0x1f),
                   kBlue = RGB(0x0a, 0x73, 0xf2);

namespace symbol {
constexpr wchar_t Tick = 0xE73E, Warning = 0xE7BA, Plus = 0xE710, More = 0xE712, Down = 0xE70D;
}
enum class At { Left, Middle, Right };

// Draws on a device context until it is destroyed. Only one at a time.
class Canvas {
public:
    Canvas(HDC d, const RECT& pixels, float scale);
    ~Canvas();
    void fill(COLORREF c);
    void box(double x, double y, double w, double h, double corner, COLORREF c, double alpha = 1);
    void frame(double x, double y, double w, double h, double corner, COLORREF c, bool dashed = false,
               double thick = 1, double alpha = 1);
    void dot(double x, double y, double radius, COLORREF c, double alpha = 1);  // x, y: centre
    void text(double x, double y, double w, double h, const std::wstring& t, double size, COLORREF c,
              bool bold = false, At at = At::Left, double alpha = 1);  // one line, shortened
    double lines(double x, double y, double w, const std::wstring& t, double size, COLORREF c,
                 bool bold = false, bool draw = true);  // several lines. Returns their height
    void sign(double x, double y, double w, double h, wchar_t s, double size, COLORREF c, double alpha = 1);
    void
    headphones(double x, double y, double size, COLORREF c,
               double alpha = 1);  // x, y: centre. The one in the font of Windows is too fine for this size
    double width(const std::wstring& t, double size, bool bold = false);

private:
    double snap(double v) const;  // to whole pixels, so that all levels look the same
    float scale_;
    bool ok_ = false;
};

HFONT controlFont(double points, float scale);  // the same font for the fields to type in

}  // namespace tw
