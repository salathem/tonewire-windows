// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// The window: what comes in and goes out, the settings, and entering a stream by hand.
// Places and sizes are those of the common window of all Tonewire programs (salathem/tonewire, brand/window).
// They are points.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "app.h"
#include "draw.h"
#include "listen.h"
#include "version.h"
#include <functional>
#include <map>
#include <tuple>
#include "../net/adapter.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <objidl.h>
#include <shellapi.h>
#include <windowsx.h>
#pragma warning(push)
#pragma warning(disable : 4458)

namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus

#include <gdiplus.h>
#pragma warning(pop)
#pragma comment(lib, "gdiplus")
#pragma comment(lib, "comctl32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "version")

namespace tw {
namespace {

enum {
    ID_NAME = 105,
    ID_SIZE,
    ID_ADAPTER,
    ID_MORE,
    ID_TXON,
    ID_BUFFER,
    ID_TXMS,
    ID_ADDRESS,
    ID_DICE,
    ID_H_GROUP,
    ID_H_PORT,
    ID_H_CHANNELS,
    ID_H_FORMAT,
    ID_H_NAME,
    ID_OK_,
    ID_CANCEL_,
    ID_HEAR = 130,
    ID_LEVEL,
    ID_SETTINGS,
    ID_HEAD = 140 /* and 141 */,
    ID_D_MS = 150,
    ID_D_FIRST,
    ID_D_SECOND,
    ID_HERE = 160,
    ID_NOT_HERE,
    ID_NETWORKS,
    ID_WINDOWS,
    ID_LABEL = 200,
    ID_BAR = 1000
};

enum { M_SHOW = 201, M_LOG, M_QUIT, M_ABOUT, M_RESTART, M_ASK };

enum Page { MAIN, SETUP, BYHAND };
enum class Kind { Button, Small, Accent, Drop, Switch, Head, Bar, Label, Hint, Field };
constexpr double kEdge = 16, kPad = 12, kStep = 21, kPageWidth = 428;
constexpr double kZoom =
    1.28;  // a quarter larger than the common window, which looked too small on a large screen

Page g_page = MAIN;
bool g_more = false;
float g_dpi = 1;
HFONT g_font;
HBRUSH g_fieldBrush, g_popBrush;
UINT g_taskbar;
NOTIFYICONDATAW g_tray{sizeof g_tray};
HWND g_tip;

struct Item {
    HWND w;
    Page page;
    bool more;
    double x, y, b, h;
};

std::vector<Item> g_item;
std::map<HWND, Kind> g_kind;

struct Drop {
    std::vector<std::wstring> text;
    int at = -1;
};

std::map<int, Drop> g_drop;
std::vector<std::wstring> g_adapterId;
double g_shown[2][kMaxChannels];  // the level of each channel as it is drawn: falls slowly

struct Ear {
    int side = 0, channel = -1;
} g_ear;  // the headphones that are held down

Listener g_listener;
std::vector<Listener::Output> g_output;
bool g_canHear = false;  // canHear: the chosen output is there

struct Seen {
    uint64_t late = 0, lost = 0;
} g_seen[kMaxRx];

Sender::Counts g_seenTx{};  // what somebody has already looked at
bool g_played = false;      // a program has played into the card since Tonewire started
std::vector<Listener::Output> g_windows;  // what can be chosen at "Sound of Windows"
Question g_question = Question::None;  // what the buttons in the field for sending are about
uint64_t g_asked = 0;                  // and the network they mean
bool g_txShown = false;                // how the switch for sending stood when the settings were opened
int g_pick = -1;            // tests: which line of the next menu is chosen

int S(double x) { return (int)std::lround(x * g_dpi); }

HWND item(int id) { return GetDlgItem(g_app.window, id); }

std::wstring textOf(HWND w) {
    wchar_t b[256];
    GetWindowTextW(w, b, 256);
    std::wstring t = b;
    while (!t.empty() && t.back() == L' ') t.pop_back();
    while (!t.empty() && t[0] == L' ') t.erase(0, 1);
    return t;
}

std::wstring textOf(int id) { return textOf(item(id)); }

void setText(HWND w, const std::wstring& t) {
    if (textOf(w) != t) SetWindowTextW(w, t.c_str());
}

void say(const std::wstring& t) {
    MessageBoxW(g_app.window, t.c_str(), L"Tonewire", MB_OK | MB_ICONINFORMATION);
}

COLORREF colour(Light l) {
    return l == Light::Green    ? kGreen
           : l == Light::Yellow ? kYellow
           : l == Light::Orange ? kOrange
                                : RGB(150, 156, 164);
}

// ---------------------------------------------------------------- Where everything is
struct Geo {
    int n, cols, rows;
    double level, row, fieldW, fieldH, W, H;
};

Geo geo() {
    Geo g{};
    g.n = g_app.set.channels;
    g.cols = g.n > 8 ? 16 : 8;
    g.rows = std::max(1, g.n / 16);
    g.level = g.n > 8 ? 42 : 56;
    g.row = 18 + 4 + g.level + 3 + 11 + 3 + 17;
    g.fieldW = g.cols * kStep + 2 * kPad;
    g.fieldH = 70 + g.rows * g.row + (g.rows - 1) * 9 + kPad;
    g.W = 2 * kEdge + 2 * g.fieldW + 12;
    g.H = kEdge + g.fieldH + 82;
    return g;
}

double fieldX(const Geo& g, int side) { return side == SENT ? kEdge : kEdge + g.fieldW + 12; }

struct Spot {
    double x, y;
};  // top left corner of a channel, the bar of its stream included

Spot spot(const Geo& g, int side, int c) {
    return {fieldX(g, side) + kPad + (c % g.cols) * kStep, kEdge + 70 + (c / g.cols) * (g.row + 9)};
}

double setupHeight() {
    return g_page == BYHAND ? 210 : g_more ? 486 : 316;
}  // of the field on the pages for settings

void pageSize(double& w, double& h) {
    if (g_page == MAIN) {
        const Geo g = geo();
        w = g.W;
        h = g.H;
    } else {
        w = kPageWidth;
        h = 44 + setupHeight() + (g_page == SETUP && !g_app.set.ready ? 44 : 0) + 60;
    }
}

// Scale of the window: that of the screen and kZoom, but never so large that the window is larger than the
// screen. The step from channel to channel is always a whole number of pixels, so that all channels look
// exactly alike.
float scale(UINT dpi, HWND w) {
    MONITORINFO m{sizeof m};
    GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY), &m);
    double b, h;
    pageSize(b, h);
    const double want = dpi / 96.0 * kZoom,
                 room = std::min((m.rcWork.bottom - m.rcWork.top - 40 * dpi / 96.0) / h,
                                 (m.rcWork.right - m.rcWork.left - 16) / b);
    return (float)(std::max(16.0, std::min(std::round(want * kStep), std::floor(room * kStep))) / kStep);
}

// ---------------------------------------------------------------- Streams
bool ours(const std::string& group, int port) {
    for (int i = 0; g_app.set.tx.on && i < txStreams(g_app.set.channels); ++i)
        if (port == g_app.set.tx.port && group == nthGroup(g_app.set.tx.base, i)) return true;
    return false;
}

int latency(const RxConfig& c) { return c.bufferMs ? c.bufferMs : g_app.set.bufferMs; }

const RxSlot* slot(const RxConfig& c) {
    if (const Shared* s = g_app.shared())
        for (const auto& r : s->rx)
            if (r.channels && (int)r.first == c.first) return &r;
    return nullptr;
}

std::wstring rxState(const RxConfig& c) {
    const RxSlot* r = slot(c);
    if (!r) return tr(L"starting …");
    if (g_app.shared()->netState > NET_STARTING && g_app.shared()->netState < NET_OK)
        return tr(L"waiting for the network");
    const uint32_t z = r->state;
    const wchar_t* own = r->ownClock ? tr(L", with its own clock") : L"";
    return z == RX_PLAYING      ? std::wstring(tr(L"Sound arrives")) + own
           : z == RX_SILENT     ? std::wstring(tr(L"connected, but silent")) + own
           : z == RX_NO_PACKETS ? tr(L"no packets")
           : z == RX_BAD_FORMAT ? tr(L"wrong format")
                                : tr(L"starting …");
}

Light rxLight(const RxConfig& c) {
    Status z;
    if (g_app.network(z)) return z.light;
    const RxSlot* r = slot(c);
    return !r || r->state == RX_STARTING ? Light::Yellow
           : r->state >= RX_SILENT       ? Light::Green
                                         : Light::Orange;
}

struct Found {
    RxConfig cfg;
    bool usable;
    std::wstring note;
};

std::vector<Found> found() {  // announced in the network, but not received yet
    std::vector<Found> z;
    if (!g_app.engine) return z;
    for (const auto& a : g_app.engine->browser().list()) {
        if (ours(a.group, a.port)) continue;
        Found f{};
        f.cfg.group = a.group;
        f.cfg.port = a.port;
        bool known = false;
        for (const auto& c : g_app.set.rx)
            if (c.sameStream(f.cfg)) known = true;
        for (const auto& o : z)
            if (o.cfg.sameStream(f.cfg)) known = true;
        if (known) continue;
        f.cfg.name = a.name.empty() ? tr(L"(no name)") : a.name;
        f.cfg.channels = a.channels;
        f.cfg.format = a.format;
        f.cfg.payload = a.payload;
        f.usable = a.problem == Problem::None;
        const int64_t age = msNow() - a.seen;
        f.note = a.problem == Problem::Format     ? tr(L"does not work: format ") + wide(a.format)
                 : a.problem == Problem::Rate     ? format(tr(L"does not work: %d Hz"), a.rate)
                 : a.problem == Problem::Channels ? std::wstring(tr(L"does not work: more than 8 channels"))
                 : a.problem == Problem::PacketTime
                     ? format(tr(L"does not work: packets of %g ms"), a.ptime)
                     : (a.channels == 1 ? std::wstring(tr(L"1 channel"))
                                        : format(tr(L"%d channels"), a.channels)) +
                           (age > 60000 ? format(tr(L", last seen %lld min ago"), age / 60000) : L"");
        z.push_back(f);
    }
    return z;
}

void add(RxConfig c) {
    Settings s = g_app.set;
    c.first = s.freeInput(c.channels);
    if (s.rx.size() >= kMaxRx) {
        say(format(tr(L"More than %d streams do not work. Remove another one first."), kMaxRx));
        return;
    }
    if (c.first < 0) {
        say(format(tr(L"Not enough free inputs next to each other (needed: %d). Remove another stream, or "
                      L"take more channels under “Change settings …”."),
                   c.channels));
        return;
    }
    s.rx.push_back(c);
    if (g_app.update(s)) note(tr(L"Receiving: “") + c.name + tr(L"” ") + wide(c.group));
    tick();
}

void removeStream(const RxConfig& c) {
    Settings s = g_app.set;
    s.rx.erase(std::remove_if(s.rx.begin(), s.rx.end(), [&](const RxConfig& r) { return r.sameStream(c); }),
               s.rx.end());
    if (g_app.update(s)) note(tr(L"No longer receiving: “") + c.name + tr(L"”"));
    tick();
}

void send(bool on) {
    Settings s = g_app.set;
    if (s.tx.on == on) return;
    s.tx.on = on;
    if (on) g_app.agree(true);
    if (g_app.update(s)) note(on ? tr(L"Sending switched on") : tr(L"Sending switched off"));
    tick();
}

// ---------------------------------------------------------------- Menus of Windows
struct Line {
    std::wstring text;
    bool on = true, checked = false, bar = false;
};  // bar: a line above it

int popup(HWND under, const std::vector<Line>& lines) {  // under nullptr: at the icon next to the clock
    if (g_app.test && envText(L"TONEWIRE_MENU")
                          .empty()) {  // tests cannot use a menu: they say in advance which line they want
        const std::string f = utf8(settingsFolder() + L"menu.txt");
        std::string t;
        for (const auto& l : lines) t += (l.on ? "" : "- ") + utf8(l.text) + (l.checked ? " *" : "") + "\n";
        HANDLE d = CreateFileW((settingsFolder() + L"menu.txt").c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, 0, nullptr);
        DWORD n;
        if (d != INVALID_HANDLE_VALUE) {
            WriteFile(d, t.data(), (DWORD)t.size(), &n, nullptr);
            CloseHandle(d);
        }
        const int p = g_pick;
        g_pick = -1;
        return p >= 0 && p < (int)lines.size() && lines[(size_t)p].on ? p : -1;
    }
    HMENU m = CreatePopupMenu();
    int n = 0;
    for (const auto& l : lines) {
        std::wstring t;
        for (wchar_t c : l.text) {
            t += c;
            if (c == L'&') t += c;
        }
        if (l.bar) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING | (l.on ? 0 : MF_GRAYED) | (l.checked ? MF_CHECKED : 0), (UINT_PTR)++n,
                    t.c_str());
    }
    int c;
    if (under) {
        RECT r;
        GetWindowRect(under, &r);
        TPMPARAMS keep{sizeof keep, r};
        c = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_LEFTALIGN | TPM_TOPALIGN | TPM_VERTICAL,
                             r.left, r.bottom + S(2), g_app.window, &keep);
    } else {
        POINT p;
        GetCursorPos(&p);
        SetMenuDefaultItem(m, 0, TRUE);
        SetForegroundWindow(g_app.window);  // otherwise the menu stays when somebody clicks elsewhere
        c = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, p.x, p.y, g_app.window,
                             nullptr);
        PostMessageW(g_app.window, WM_NULL, 0, 0);
    }
    DestroyMenu(m);
    return c - 1;
}

void fillDrop(int id, std::vector<std::wstring> text, int at) {
    Drop& d = g_drop[id];
    d.text = std::move(text);
    d.at = at;
    setText(item(id), at >= 0 && at < (int)d.text.size() ? d.text[(size_t)at] : L"");
}

void chooseStream(HWND under) {
    std::vector<Line> l;
    const auto all = found();
    for (const auto& f : all) l.push_back({f.cfg.name + L"\t" + f.note, f.usable});
    if (all.empty()) l.push_back({tr(L"No stream found yet. This can take a minute."), false});
    l.push_back({tr(L"Enter by hand …"), true, false, true});
    const int i = popup(under, l);
    if (i == (int)l.size() - 1)
        PostMessageW(g_app.window, WM_APP + 5, BYHAND, 0);
    else if (i >= 0 && i < (int)all.size())
        add(all[(size_t)i].cfg);
}

// ---------------------------------------------------------------- Bars: one or more buttons for each stream,
// above its channels
struct Bar {
    int side = 0, stream = -1, first = 0, count = 0;
    std::wstring name, says;
    Light light = Light::Green;
    HWND w = nullptr;
};  // stream -1: dashed, to add something

std::vector<Bar> g_bar;
std::vector<HWND> g_barWindow;

std::vector<Bar> bars() {
    std::vector<Bar> z;
    const Settings& s = g_app.set;
    const Geo g = geo();
    auto put = [&](Bar b) {
        for (int c = b.first, end = b.first + b.count; c < end;) {
            Bar p = b;
            p.first = c;
            p.count = std::min(end, (c / g.cols + 1) * g.cols) - c;
            c += p.count;
            z.push_back(p);
        }
    };
    if (!s.tx.on) {
        Bar b;
        b.side = SENT;
        b.count = std::min(8, g.n);
        b.name = b.count > 6 ? tr(L"Turn on sending …") : b.count > 2 ? tr(L"Send …") : L"";
        b.says = tr(L"Turn on sending");
        put(b);
    }
    const Status out = g_app.sending();
    const int per = txStreamChannels(g.n);
    for (int i = 0; s.tx.on && i < txStreams(g.n); ++i) {
        Bar b;
        b.side = SENT;
        b.stream = i;
        b.first = i * per;
        b.count = per;
        b.name = txStreamName(s.name, g.n, i);
        b.light = out.question == Question::None ? out.light : Light::Grey;
        b.says = b.name + L": " + out.title;
        put(b);
    }
    for (int i = 0; i < (int)s.rx.size(); ++i) {
        const RxConfig& c = s.rx[(size_t)i];
        Bar b;
        b.side = RECEIVED;
        b.stream = i;
        b.first = c.first;
        b.count = std::min(c.channels, g.n - c.first);
        b.name = c.name;
        b.light = rxLight(c);
        b.says = c.name + L": " + rxState(c);
        if (b.count > 0) put(b);
    }
    if (const int c = s.freeInput(1); c >= 0) {
        int e = c;
        auto used = [&](int k) {
            for (const auto& r : s.rx)
                if (k >= r.first && k < r.first + r.channels) return true;
            return false;
        };
        while (e < std::min(g.n, (c / g.cols + 1) * g.cols) && !used(e)) ++e;
        Bar b;
        b.side = RECEIVED;
        b.first = c;
        b.count = e - c;
        b.name = b.count > 6 ? tr(L"Add a stream …") : b.count > 2 ? tr(L"Stream …") : L"";
        b.says = tr(L"Add a stream");
        put(b);
    }
    return z;
}

void showBars() {
    std::vector<Bar> z = bars();
    const Geo g = geo();
    bool same = z.size() == g_bar.size();
    for (size_t i = 0; i < z.size(); ++i) {
        if (i >= g_barWindow.size()) {
            const HWND w = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_TABSTOP, 0, 0, 1, 1, g_app.window,
                                           (HMENU)(INT_PTR)(ID_BAR + (int)i), g_app.instance, nullptr);
            g_kind[w] = Kind::Bar;
            g_barWindow.push_back(w);
            SetWindowPos(w, i ? g_barWindow[i - 1] : item(ID_HEAD + RECEIVED), 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            TOOLINFOW t{sizeof t};
            t.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            t.hwnd = g_app.window;
            t.uId = (UINT_PTR)w;
            t.lpszText = LPSTR_TEXTCALLBACKW;
            SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&t);
        }
        z[i].w = g_barWindow[i];
        const bool moved = !same || z[i].side != g_bar[i].side || z[i].first != g_bar[i].first ||
                           z[i].count != g_bar[i].count;
        const bool other = moved || z[i].name != g_bar[i].name || z[i].light != g_bar[i].light ||
                           z[i].stream != g_bar[i].stream;
        if (moved) same = false;
        if (moved) {
            const Spot p = spot(g, z[i].side, z[i].first);
            SetWindowPos(z[i].w, nullptr, S(p.x + 1.5), S(p.y), S(z[i].count * kStep - 3), S(18),
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        setText(z[i].w, z[i].says);
        if (g_page == MAIN && !IsWindowVisible(z[i].w)) ShowWindow(z[i].w, SW_SHOWNA);
        if (other) InvalidateRect(z[i].w, nullptr, FALSE);
    }
    for (size_t i = z.size(); i < g_barWindow.size(); ++i) ShowWindow(g_barWindow[i], SW_HIDE);
    g_bar = std::move(z);
}

// ---------------------------------------------------------------- Listening to one channel, only while the
// button is held
RECT earBox(int side, int c) {
    const Geo g = geo();
    const Spot p = spot(g, side, c);
    const double y = p.y + 22 + g.level + 17;
    return {S(p.x + 1.5), S(y), S(p.x + 19.5), S(y + 17)};
}

Ear earAt(POINT p) {
    for (int side = 0; side < 2; ++side)
        for (int c = 0; c < g_app.set.channels; ++c) {
            const RECT r = earBox(side, c);
            if (PtInRect(&r, p)) return {side, c};
        }
    return {};
}

bool carries(int side, int c) {
    if (side == SENT) return g_app.set.tx.on;
    for (const auto& r : g_app.set.rx)
        if (c >= r.first && c < r.first + r.channels) return true;
    return false;
}

void quiet() {
    g_listener.release();
    if (g_ear.channel < 0) return;
    g_ear = {};
    KillTimer(g_app.window, 3);
    if (GetCapture() == g_app.window) ReleaseCapture();
    InvalidateRect(g_app.window, nullptr, FALSE);
}

void listen(Ear e) {
    // What is heard there would go out again, and around in circles until it whistles.
    if (g_app.set.tx.on && g_app.set.listen.output == g_app.set.tx.windows)
        return g_listener.refuse(tr(L"This output is being sent. Choose another one."));
    g_listener.press({g_app.set.listen.output, g_app.set.listen.outputName}, e.side, e.channel,
                     g_app.set.listen.db);
}

void press(POINT p) {
    const Ear e = earAt(p);
    if (e.channel < 0 || !carries(e.side, e.channel)) return;
    if (!g_canHear) {
        PostMessageW(g_app.window, WM_APP + 4, 0, 0);
        return;
    }
    g_ear = e;
    SetCapture(g_app.window);
    SetTimer(g_app.window, 3, 50, nullptr);
    listen(e);
    InvalidateRect(g_app.window, nullptr, FALSE);
}

// Every 50 ms: is the button really still down and the window in front? Tests have no real mouse.
void stillPressed() {
    if (g_ear.channel >= 0 && IsWindowVisible(g_app.window) && carries(g_ear.side, g_ear.channel) &&
        (g_app.test || (GetForegroundWindow() == g_app.window && GetKeyState(VK_LBUTTON) < 0))) {
        if (g_listener.ended() && g_listener.trouble().empty())
            listen(g_ear);
        else
            g_listener.alive();  // pressed just as the output was closing
    } else
        quiet();
}

void fillOutputs() {
    const ListenConfig& l = g_app.set.listen;
    g_output = Listener::outputs();
    g_canHear = false;
    std::vector<std::wstring> t{tr(L"(no output)")};
    int at = 0;
    for (const auto& o : g_output) {
        t.push_back(o.name);
        if (o.id == l.output) {
            at = (int)t.size() - 1;
            g_canHear = true;
        }
    }
    if (!l.output.empty() && !g_canHear) {
        t.push_back(l.outputName + tr(L" (missing)"));
        at = (int)t.size() - 1;
    }
    fillDrop(ID_HEAR, t, at);
    EnableWindow(item(ID_LEVEL), !l.output.empty());
    SendMessageW(item(ID_LEVEL), TBM_SETPOS, TRUE, l.db);
    InvalidateRect(g_app.window, nullptr, FALSE);
}

void takeOutput(int i) {
    if (i > (int)g_output.size()) return;
    Settings s = g_app.set;
    const std::wstring was = s.listen.output;
    s.listen = {};
    if (i > 0) {
        s.listen.output = g_output[(size_t)i - 1].id;
        s.listen.outputName = g_output[(size_t)i - 1].name;
    }
    if (s.listen.output == was) return;
    quiet();
    g_listener.close();  // another output always begins quietly
    if (g_app.update(s))
        note(s.listen.output.empty() ? tr(L"Listening: no output chosen")
                                     : tr(L"Listening over “") + s.listen.outputName + tr(L"”"));
    fillOutputs();
}

void takeLevel(bool save) {
    const int db = (int)SendMessageW(item(ID_LEVEL), TBM_GETPOS, 0, 0);
    g_listener.level(db);
    if (db == g_app.set.listen.db && !save) return;
    Settings s = g_app.set;
    s.listen.db = db;
    if (save)
        g_app.update(s);
    else
        g_app.set = s;
}

// ---------------------------------------------------------------- Details: a small window at a bar or at the
// light. Goes away by itself as soon as somebody clicks elsewhere
struct Detail {
    HWND w = nullptr;
    int side = 0, stream = -1;
    bool light = false;
    RxConfig rx;
    HWND at = nullptr;
    int64_t closed = 0;
    HWND closedAt = nullptr;
} g_detail;  // light: the sentence about the whole side

constexpr double kDetail = 292;

const RxConfig* detailStream() {
    for (const auto& c : g_app.set.rx)
        if (c.sameStream(g_detail.rx)) return &c;
    return nullptr;
}

void takeLatency() {
    HWND e = GetDlgItem(g_detail.w, ID_D_MS);
    if (!e || g_detail.light) return;
    int ms = _wtoi(textOf(e).c_str());
    Settings s = g_app.set;
    if (g_detail.side == SENT) {
        ms = ms ? std::min(std::max(ms, kMinTxMs), kMaxTxMs) : s.tx.bufferMs;
        if (ms != s.tx.bufferMs) {
            s.tx.bufferMs = ms;
            if (g_app.update(s)) note(format(tr(L"Latency of sending: %d ms"), ms));
        }
    } else
        for (auto& c : s.rx)
            if (c.sameStream(g_detail.rx)) {
                ms = ms ? std::min(std::max(ms, kMinRxMs), kMaxRxMs) : latency(c);
                if (ms == latency(c)) break;
                c.bufferMs = ms == s.bufferMs ? 0 : ms;
                const std::wstring n = c.name;
                if (g_app.update(s)) note(format(tr(L"Latency of “%ls”: %d ms"), n.c_str(), ms));
                break;
            }
    setText(e, std::to_wstring(ms));
}

void closeDetail() {
    HWND w = g_detail.w;
    if (!w) return;
    takeLatency();
    // Whoever has looked at the numbers does not need the warning any more.
    if (const Shared* s = g_app.shared(); s && !g_detail.light) {
        if (g_detail.side == SENT)
            g_seenTx = g_app.engine->sendCounts();
        else
            for (int i = 0; i < kMaxRx; ++i)
                if (s->rx[i].channels && (int)s->rx[i].first == g_detail.rx.first)
                    g_seen[i] = {s->rx[i].late, s->rx[i].lost};
    }
    g_detail.w = nullptr;
    g_detail.closed = msNow();
    g_detail.closedAt = g_detail.at;
    DestroyWindow(w);
    InvalidateRect(g_app.window, nullptr, FALSE);
}

std::wstring place(const char* what, int first, int n) {
    return n == 1 ? format(L"%hs %d", what, first + 1) : format(L"%d\u2013%d", first + 1, first + n);
}

// Draws it, or only measures it. Also puts the controls in their places.
double drawDetail(Canvas& c, bool draw) {
    const double x = 16, w = kDetail - 32;
    double y = 14;
    const Look& k = g_look;
    const Shared* s = g_app.shared();
    std::wstring title, text;
    COLORREF tone = k.quiet;

    struct Pair {
        std::wstring a, b;
        bool warn = false;
    };

    std::vector<Pair> rows;
    int ms = 0;
    bool field = true;
    auto put = [&](int id, double px, double py, double pw, double ph) {
        if (!draw)
            SetWindowPos(GetDlgItem(g_detail.w, id), nullptr, S(px), S(py), S(pw), S(ph),
                         SWP_NOZORDER | SWP_NOACTIVATE);
    };
    if (g_detail.light) {
        const Status z = g_detail.side == SENT ? g_app.sending() : g_app.receiving();
        title = z.title;
        text = z.text;
        field = false;
    } else if (g_detail.side == SENT) {
        const int n = g_app.set.channels, per = txStreamChannels(n);
        const Status z = g_app.sending();
        title = txStreamName(g_app.set.name, n, g_detail.stream);
        text = z.title + L". " + z.text;
        if (z.light == Light::Orange) tone = kOrange;
        ms = g_app.set.tx.bufferMs;
        const Sender::Counts q = g_app.engine ? g_app.engine->sendCounts() : Sender::Counts{};
        rows = {{tr(L"Outputs"), place("", g_detail.stream * per, per)},
                {tr(L"Address"), wide(nthGroup(g_app.set.tx.base, g_detail.stream)) + L":" +
                                     std::to_wstring(g_app.set.tx.port)},
                {tr(L"Stuck"), std::to_wstring(q.stuck), q.stuck > g_seenTx.stuck},
                {tr(L"Left out"), format(tr(L"%llu packets"), q.leftOut), q.leftOut > g_seenTx.leftOut}};
        const std::wstring p = g_app.programs();
        if (!p.empty()) text += tr(L" Programs: ") + p + L".";
    } else {
        const RxConfig* r = detailStream();
        if (!r) {
            PostMessageW(g_app.window, WM_APP + 6, 0, 0);
            return 60;
        }
        const RxSlot* q = slot(*r);
        title = r->name;
        text = rxState(*r);
        text[0] = (wchar_t)towupper(text[0]);
        if (rxLight(*r) == Light::Orange) {
            tone = kOrange;
            const Status z = g_app.receiving();
            if (z.tell && z.text.find(r->name) != std::wstring::npos) text = z.title + L". " + z.text;
        }
        ms = latency(*r);
        const int i = q ? (int)(q - s->rx) : 0;
        rows = {{tr(L"Inputs"), place("", r->first, r->channels)},
                {tr(L"Address"), wide(r->group) + L":" + std::to_wstring(r->port)},
                {tr(L"Smallest reserve"),
                 !q || q->leastUs >= kNoReserve ? L"\u2013" : format(L"%.1f ms", q->leastUs / 1000.0)},
                {tr(L"Late"), q ? std::to_wstring(q->late) : L"0", q && q->late > g_seen[i].late},
                {tr(L"Lost"), q ? std::to_wstring(q->lost) : L"0", q && q->lost > g_seen[i].lost}};
    }
    y += c.lines(x, y, w, title, 14, k.text, true, draw) + 2;
    y += c.lines(x, y, w, text, 12, tone, false, draw) + 8;
    if (field) {
        for (const auto& r : rows) {
            if (draw) {
                c.text(x, y, 110, 22, r.a, 12, k.quiet);
                c.text(x + 90, y, w - 90, 22, r.b, 12, r.warn ? kOrange : k.text, false, At::Right);
            }
            y += 22;
        }
        y += 2;
        if (draw) {
            c.text(x, y, 110, 26, tr(L"Latency"), 12, k.quiet);
            const bool here = GetFocus() == GetDlgItem(g_detail.w, ID_D_MS);
            c.box(x + w - 80, y, 56, 26, 4, k.control);
            c.frame(x + w - 80, y, 56, 26, 4, here ? k.link : k.line, false, here ? 1.5 : 1);
            c.text(x + w - 20, y, 20, 26, L"ms", 12, k.quiet, false, At::Right);
        }
        put(ID_D_MS, x + w - 74, y + 5, 44, 17);
        if (!draw && GetFocus() != GetDlgItem(g_detail.w, ID_D_MS))
            setText(GetDlgItem(g_detail.w, ID_D_MS), std::to_wstring(ms));
        y += 26 + 12;
        if (g_detail.side == SENT) {
            put(ID_D_FIRST, x, y, 134, 28);
            put(ID_D_SECOND, x + 140, y, w - 140, 28);
        } else
            put(ID_D_SECOND, x + w - 92, y, 92, 28);
        y += 28;
    }
    return y + 14;
}

RECT detailRect(double h) {  // below the bar, or above it if there is no room
    RECT a;
    GetWindowRect(g_detail.at, &a);
    MONITORINFO m{sizeof m};
    GetMonitorInfoW(MonitorFromRect(&a, MONITOR_DEFAULTTONEAREST), &m);
    const int b = S(kDetail), t = S(h);
    const int x = std::max(m.rcWork.left, std::min(a.left, m.rcWork.right - b));
    int y = a.bottom + S(4);
    if (y + t > m.rcWork.bottom) y = std::max(m.rcWork.top, a.top - S(4) - t);
    return {x, y, x + b, y + t};
}

void sizeDetail() {
    if (!g_detail.w) return;
    double h;
    {
        HDC d = GetDC(g_detail.w);
        RECT r{0, 0, 10, 10};
        Canvas c(d, r, g_dpi);
        h = drawDetail(c, false);
        ReleaseDC(g_detail.w, d);
    }
    const RECT q = detailRect(h);
    RECT o;
    GetWindowRect(g_detail.w, &o);
    if (!EqualRect(&o, &q))
        SetWindowPos(g_detail.w, nullptr, q.left, q.top, q.right - q.left, q.bottom - q.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(g_detail.w, nullptr, FALSE);
}

LRESULT CALLBACK detailProc(HWND w, UINT m, WPARAM a, LPARAM b);
void hideFocus(HWND w);

void openDetail(HWND at, int side, int stream, bool light) {
    if (g_detail.closedAt == at && msNow() - g_detail.closed < 500)
        return;  // the same click has just closed it
    closeDetail();
    Detail d;
    d.side = side;
    d.stream = stream;
    d.light = light;
    d.at = at;
    if (side == RECEIVED && !light) {
        if (stream >= (int)g_app.set.rx.size()) return;
        d.rx = g_app.set.rx[(size_t)stream];
    }
    g_detail = d;
    static const std::wstring cls = windowClass() + L"Details";
    static ATOM made = [] {
        WNDCLASSW k{};
        k.style = CS_DROPSHADOW;
        k.lpfnWndProc = detailProc;
        k.hInstance = g_app.instance;
        k.lpszClassName = cls.c_str();
        k.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        return RegisterClassW(&k);
    }();
    if (!made) return;
    const HWND w = g_detail.w = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, cls.c_str(),
                                                tr(L"Details"), WS_POPUP | WS_CLIPCHILDREN, 0, 0, 10, 10,
                                                g_app.window, nullptr, g_app.instance, nullptr);
    const DWORD round = 2;
    DwmSetWindowAttribute(w, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &round, sizeof round);
    frameLook(w);
    if (SendMessageW(g_app.window, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS) hideFocus(w);
    if (!light) {
        const HWND e =
            CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_RIGHT, 0, 0,
                            1, 1, w, (HMENU)ID_D_MS, g_app.instance, nullptr);
        SendMessageW(e, WM_SETFONT, (WPARAM)g_font, FALSE);
        SendMessageW(e, EM_LIMITTEXT, 3, 0);
        auto button = [&](int id, const wchar_t* t) {
            g_kind[CreateWindowExW(0, L"BUTTON", t, WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 1, 1, w,
                                   (HMENU)(INT_PTR)id, g_app.instance, nullptr)] = Kind::Button;
        };
        if (side == SENT) button(ID_D_FIRST, tr(L"Copy description"));
        button(ID_D_SECOND, side == SENT ? tr(L"Turn off sending") : tr(L"Remove"));
    }
    sizeDetail();
    ShowWindow(w, g_app.test ? SW_SHOWNA : SW_SHOW);
}

// ---------------------------------------------------------------- Pages for settings
void showPage(Page p);

std::wstring day(const std::string& t) {  // as Windows writes it
    SYSTEMTIME d{};
    wchar_t b[40] = L"";
    if (sscanf_s(t.c_str(), "%hu-%hu-%hu", &d.wYear, &d.wMonth, &d.wDay) != 3 ||
        !GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &d, nullptr, b, 40, nullptr))
        return wide(t);
    return b;
}

bool refusedHere() {
    const uint64_t here = g_app.here().net.id;
    for (const auto& k : g_app.set.networks)
        if (k.id == here) return !k.send;
    return false;
}

void fillNetworks() {
    const size_t n = g_app.set.networks.size();
    setText(item(ID_NETWORKS),
            n == 1 ? std::wstring(tr(L"1 network")) : format(tr(L"%d networks"), (int)n));
    const bool on = g_app.set.tx.on && !refusedHere();
    const HWND w = item(ID_TXON);
    if ((Button_GetCheck(w) == BST_CHECKED) == g_txShown)  // not yet touched
        Button_SetCheck(w, on ? BST_CHECKED : BST_UNCHECKED);
    g_txShown = on;
}

// The networks in which there was an answer, and one of them.
void chooseNetwork(HWND under) {
    const auto all = g_app.set.networks;
    const uint64_t here = g_app.here().net.id;
    std::vector<Line> l;
    for (const auto& k : all)
        l.push_back({wide(k.range) + (k.router ? L"" : tr(L", no router")) +
                         (k.id == here ? tr(L" (here)") : L"") + L"\t" +
                         (k.send ? tr(L"send") : tr(L"do not send")) + L", " + day(k.seen)});
    if (all.empty())
        l.push_back({g_app.set.tx.askFirst ? tr(L"No answer yet. Tonewire asks in each new network.")
                                           : tr(L"No answer yet. Tonewire sends without asking."),
                     false});
    const int i = popup(under, l);
    if (i < 0 || i >= (int)all.size()) return;
    const KnownNetwork& k = all[(size_t)i];
    l = {{tr(L"Send"), true, k.send}, {tr(L"Do not send"), true, !k.send}, {tr(L"Forget"), true, false, true}};
    if (!k.router)
        l.push_back({tr(L"Counts for all networks without a router in which this PC has the same address"),
                     false, false, true});
    const int what = popup(under, l);
    if (what == 2)
        g_app.forget(k);
    else if ((what == 0 && !k.send) || (what == 1 && k.send))
        g_app.decide(k, what == 0);
    fillNetworks();
}

void fillSetup() {
    const Settings& s = g_app.set;
    SetWindowTextW(item(ID_NAME), s.name.c_str());
    std::vector<std::wstring> t;
    int at = 0;
    for (int n = 2; n <= kMaxChannels; n *= 2) {
        t.push_back(format(tr(L"%d inputs and %d outputs"), n, n));
        if (n == s.channels) at = (int)t.size() - 1;
    }
    fillDrop(ID_SIZE, t, at);
    t.clear();
    g_adapterId.clear();
    at = -1;
    Adapter now;
    const bool has = findAdapter(s.adapter, now);
    for (const auto& x : adapters()) {
        if ((x.loopback && !g_app.test) || (x.noCable() && !(s.ready && has && now.index == x.index)))
            continue;
        wchar_t ip[32] = L"";
        in_addr q{};
        q.s_addr = x.ip;
        InetNtopW(AF_INET, &q, ip, 32);
        t.push_back(format(L"%ls  (%ls%ls)", x.name.c_str(), ip,
                           x.wifi        ? tr(L", Wi-Fi: not suitable")
                           : x.noCable() ? tr(L", no cable")
                                         : L""));
        g_adapterId.push_back(x.mac.size() == 12 ? x.mac : ip);
        if (has && now.index == x.index) at = (int)t.size() - 1;
    }
    if (at < 0 && s.ready) {
        t.push_back(tr(L"(the one so far, missing right now)"));
        g_adapterId.push_back(s.adapter);
        at = (int)t.size() - 1;
    }
    fillDrop(ID_ADAPTER, t, std::max(0, at));
    g_txShown = Button_GetCheck(item(ID_TXON)) == BST_CHECKED;
    fillNetworks();
    t = {tr(L"(do not send)")};
    at = 0;
    g_windows = {{}};
    if (!WindowsSound::driver().empty() || s.tx.windows == kOwnOutput) {
        t.push_back(tr(L"“Tonewire” as an output of its own"));
        g_windows.push_back({kOwnOutput, L"Tonewire"});
        if (s.tx.windows == kOwnOutput) at = 1;
    }
    for (const auto& o : Listener::outputs()) {
        t.push_back(o.name);
        g_windows.push_back(o);
        if (o.id == s.tx.windows) at = (int)t.size() - 1;
    }
    if (!s.tx.windows.empty() && !at) {
        t.push_back(s.tx.windowsName + tr(L" (missing)"));
        g_windows.push_back({s.tx.windows, s.tx.windowsName});
        at = (int)t.size() - 1;
    }
    fillDrop(ID_WINDOWS, t, at);
    SetWindowTextW(item(ID_BUFFER), std::to_wstring(s.bufferMs).c_str());
    SetWindowTextW(item(ID_TXMS), std::to_wstring(s.tx.bufferMs).c_str());
    SetWindowTextW(item(ID_ADDRESS), wide(s.tx.base).c_str());
}

// A question of Windows with one button to go on. It may come while the window is hidden.
bool confirm(const std::wstring& question, const std::wstring& text, const wchar_t* yes, bool careful) {
    static bool open = false;
    if (open) return false;  // one at a time, the menu next to the clock could bring a second one
    const TASKDIALOG_BUTTON button[] = {{IDOK, yes}, {IDCANCEL, tr(L"Cancel")}};
    TASKDIALOGCONFIG d{sizeof d};
    d.hwndParent = IsWindowVisible(g_app.window) ? g_app.window : nullptr;
    d.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    d.pszWindowTitle = L"Tonewire";
    d.pszMainIcon = TD_WARNING_ICON;
    d.pszMainInstruction = question.c_str();
    d.pszContent = text.c_str();
    d.cButtons = 2;
    d.pButtons = button;
    d.nDefaultButton = careful ? IDCANCEL : IDOK;
    int chosen = IDCANCEL;
    open = true;
    const bool asked = SUCCEEDED(TaskDialogIndirect(&d, &chosen, nullptr, nullptr));
    open = false;
    return asked && chosen == IDOK;
}

// Asks only if the change really interrupts sound that is running now. false: the user would rather not
bool askPause(const Settings& next, const std::wstring& before) {
    const Shared* sh = g_app.shared();
    bool receiving = false;
    if (sh)
        for (const auto& r : sh->rx)
            if (r.channels && r.state >= RX_SILENT) receiving = true;
    const uint32_t tx = sh ? sh->txState.load() : (uint32_t)TX_OFF;
    const bool sending = sendsNow(tx);
    Adapter a, b;
    const bool same =
        next.adapter == g_app.set.adapter ||
        (findAdapter(g_app.set.adapter, a) && findAdapter(next.adapter, b) && a.index == b.index);
    const Pause p = Sender::pauseFor(g_app.set, next, sending, receiving, same);
    if (p == Pause::None && before.empty()) return true;
    const std::wstring pause = p == Pause::None ? L""
                               : p == Pause::Moment
                                   ? tr(L"With this change, the sound pauses for a moment.")
                                   : tr(L"With this change, the sound pauses for about 15 seconds.");
    return confirm(before.empty() ? tr(L"The sound will pause") : tr(L"Not all streams have room"),
                   before + (before.empty() || pause.empty() ? L"" : L"\n\n") + pause, tr(L"Change"), true);
}

void takeSetup(bool asked = false) {
    Settings s = g_app.set;
    const bool first = !s.ready;
    const std::wstring n = textOf(ID_NAME);
    if (n.empty()) {
        say(tr(L"Please enter a name."));
        SetFocus(item(ID_NAME));
        return;
    }
    s.name = n.substr(0, 40);
    s.channels = 2 << std::max(0, g_drop[ID_SIZE].at);
    if (const int a = g_drop[ID_ADAPTER].at; a >= 0 && a < (int)g_adapterId.size())
        s.adapter = g_adapterId[(size_t)a];
    // In a network where the answer was no, the switch is off. Leaving it there changes nothing elsewhere.
    const bool on = Button_GetCheck(item(ID_TXON)) == BST_CHECKED, turned = on != g_txShown;
    if (turned) s.tx.on = on;
    if (const int a = g_drop[ID_WINDOWS].at; a >= 0 && a < (int)g_windows.size()) {
        s.tx.windows = g_windows[(size_t)a].id;
        s.tx.windowsName = g_windows[(size_t)a].name;
    }
    s.bufferMs = _wtoi(textOf(ID_BUFFER).c_str());
    s.tx.bufferMs = _wtoi(textOf(ID_TXMS).c_str());
    s.tx.base = utf8(textOf(ID_ADDRESS));
    if (s.bufferMs < kMinRxMs || s.bufferMs > kMaxRxMs || s.tx.bufferMs < kMinTxMs ||
        s.tx.bufferMs > kMaxTxMs) {
        g_more = true;
        showPage(SETUP);
        say(format(tr(L"The latency can be %d to %d ms for receiving, and %d to %d ms for sending."),
                   kMinRxMs, kMaxRxMs, kMinTxMs, kMaxTxMs));
        return;
    }
    for (auto& r : s.rx)
        if (r.bufferMs == s.bufferMs) r.bufferMs = 0;
    if (!validTxBase(s.tx.base)) {
        g_more = true;
        showPage(SETUP);
        say(tr(L"The sending address must begin with 239 and end with a number from 1 to 247. Addresses with "
               L"239.200 and 239.255 are taken. Tip: “New address”."));
        return;
    }
    std::wstring gone;
    for (const auto& r : s.rx)
        if (r.first + r.channels > s.channels) gone += L"\n\u2022 " + r.name;
    s.rx.erase(std::remove_if(s.rx.begin(), s.rx.end(),
                              [&](const RxConfig& r) { return r.first + r.channels > s.channels; }),
               s.rx.end());
    if (!first && !asked) {  // while the question was open a stream may have moved: take the entries again,
                             // on top of what holds now
        if (askPause(
                s,
                gone.empty()
                    ? L""
                    : tr(L"With fewer channels, these streams have no room any more and are disconnected:") +
                          gone))
            takeSetup(true);
        return;
    }
    const bool resized = s.channels != g_app.set.channels, sends = s.tx.on != g_app.set.tx.on,
               moved = s.adapter != g_app.set.adapter, other = s.tx.windows != g_app.set.tx.windows;
    s.ready = true;
    if (!g_app.update(s)) return;
    if (on && (turned || moved)) g_app.agree(turned);
    if (sends) note(s.tx.on ? tr(L"Sending switched on") : tr(L"Sending switched off"));
    note(format(tr(L"Settings: %d channels, latency of receiving %d ms, sending %d ms, port %ls, sending "
                   L"address %hs"),
                s.channels, s.bufferMs, s.tx.bufferMs, s.adapter.c_str(), s.tx.base.c_str()));
    if (other) {
        g_listener.close();
        note(s.tx.windows.empty() ? tr(L"Sound of Windows: not sent")
                                  : tr(L"Sound of Windows: “") + s.tx.windowsName + tr(L"”"));
    }
    showPage(MAIN);
    if (resized && !first && !g_app.programs().empty())
        say(tr(L"The card has another size now. Please restart your audio program, so that it sees all "
               L"channels."));
}

void takeByHand() {
    RxConfig c;
    c.name = textOf(ID_H_NAME);
    c.group = utf8(textOf(ID_H_GROUP));
    c.port = _wtoi(textOf(ID_H_PORT).c_str());
    c.channels = g_drop[ID_H_CHANNELS].at + 1;
    c.format = g_drop[ID_H_FORMAT].at == 1 ? "L16" : "L24";
    if (!validGroup(c.group)) {
        say(tr(L"The address must be between 224.0.0.0 and 239.255.255.254, for example 239.69.10.1."));
        SetFocus(item(ID_H_GROUP));
        return;
    }
    if (c.port < 1 || c.port > 65535) {
        say(tr(L"The port must be between 1 and 65535, usually 5004."));
        SetFocus(item(ID_H_PORT));
        return;
    }
    if (c.name.empty()) c.name = wide(c.group);
    for (const auto& r : g_app.set.rx)
        if (r.sameStream(c)) {
            say(tr(L"You already receive this stream."));
            return;
        }
    const size_t was = g_app.set.rx.size();
    add(c);
    if (g_app.set.rx.size() == was) return;
    showPage(MAIN);
    if (c.port != 5004)
        say(tr(
            L"The firewall only lets port 5004 through to Tonewire. Another port needs a rule of its own."));
}

// ---------------------------------------------------------------- Layout
// The slider. The wheel must not change the volume unnoticed. Windows only draws again where its own knob
// was, and that is smaller than the one that is drawn here: then parts of the old one stay.
LRESULT CALLBACK levelProc(HWND w, UINT m, WPARAM a, LPARAM b, UINT_PTR, DWORD_PTR) {
    if (m == WM_MOUSEWHEEL) return 0;
    if (m == WM_PAINT) InvalidateRect(w, nullptr, FALSE);
    return DefSubclassProc(w, m, a, b);
}

void hideFocus(HWND w) {
    SendMessageW(w, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0);
}  // the frame around the control in use appears with the first Tab key

void look() {
    readLook();
    for (HBRUSH* b : {&g_fieldBrush, &g_popBrush})
        if (*b) DeleteObject(*b);
    g_fieldBrush = CreateSolidBrush(g_look.control);
    g_popBrush = CreateSolidBrush(g_look.control);
    frameLook(g_app.window);
    InvalidateRect(g_app.window, nullptr, TRUE);
    for (auto& k : g_kind) InvalidateRect(k.first, nullptr, FALSE);
}

UINT dpiOf(HWND w) {
    const std::wstring big = g_app.test ? envText(L"TONEWIRE_SCALE") : L"";
    return big.empty() ? GetDpiForWindow(w) : (UINT)_wtoi(big.c_str());
}

// With a question below it, the button with the light is shorter.
double headHeight(int side) { return side == SENT && g_question != Question::None ? 36 : 59; }

void arrange(const RECT* at = nullptr) {  // at: where Windows wants the window after a change of the scale
    const HWND w = g_app.window;
    double b, h;
    pageSize(b, h);
    g_dpi = scale(dpiOf(w), w);
    if (g_font) DeleteObject(g_font);
    g_font = controlFont(12, g_dpi);
    RECT n{0, 0, S(b), S(h)}, o;
    AdjustWindowRectExForDpi(&n, (DWORD)GetWindowLongW(w, GWL_STYLE), FALSE, WS_EX_CONTROLPARENT,
                             GetDpiForWindow(w));
    GetWindowRect(w, &o);
    if (at) o = *at;
    const int nb = n.right - n.left, nh = n.bottom - n.top;
    MONITORINFO m{sizeof m};
    GetMonitorInfoW(MonitorFromRect(&o, MONITOR_DEFAULTTONEAREST), &m);
    const int x = std::max((int)m.rcWork.left, std::min((int)o.left, (int)m.rcWork.right - nb)),
              y = std::max((int)m.rcWork.top, std::min((int)o.top, (int)m.rcWork.bottom - nh));
    SetWindowPos(w, nullptr, x, y, nb, nh, SWP_NOZORDER | SWP_NOACTIVATE);
    const Geo g = geo();
    const double below = kEdge + g.fieldH;
    for (auto& i : g_item) {
        const int id = GetDlgCtrlID(i.w);
        if (id == ID_HEAD || id == ID_HEAD + 1) {
            i.x = fieldX(g, id - ID_HEAD) + 6;
            i.y = kEdge + 7;
            i.b = g.fieldW - 12;
            i.h = headHeight(id - ID_HEAD);
        }
        if (id == ID_HERE || id == ID_NOT_HERE) {
            i.x = kEdge + kPad + (id == ID_HERE ? 0 : 86);
            i.y = kEdge + 47;
            i.b = 82;
            i.h = 20;
        }
        if (id == ID_HEAR) {
            i.x = 105;
            i.y = below + 12;
            i.b = g.n > 8 ? 192 : 119;
            i.h = 21;
        }
        if (id == ID_LEVEL) {
            i.x = g.n > 8 ? 311 : 238;
            i.y = below + 13;
            i.b = 80;
            i.h = 20;
        }
        if (id == ID_SETTINGS) {
            i.x = g.W - kEdge - 150;
            i.y = below + 45;
            i.b = 150;
            i.h = 21;
        }
        if (id == ID_OK_ || id == ID_CANCEL_) {
            i.x = id == ID_OK_ ? kPageWidth - kEdge - 104 : kPageWidth - kEdge - 216;
            i.y = h - 44;
            i.b = 104;
            i.h = 28;
        }
        const bool in = g_kind[i.w] == Kind::Field;
        if (in) {
            SendMessageW(i.w, WM_SETFONT, (WPARAM)g_font, FALSE);
            SendMessageW(i.w, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
        }
        SetWindowPos(i.w, nullptr, S(in ? i.x + 9 : i.x), S(in ? i.y + (i.h - 17) / 2 : i.y),
                     S(in ? i.b - 18 : i.b), S(in ? 17 : i.h), SWP_NOZORDER | SWP_NOACTIVATE);
    }
    g_bar.clear();
    showBars();
    InvalidateRect(w, nullptr, TRUE);
}

void showPage(Page p) {
    if (p == SETUP && g_page != SETUP) {
        fillSetup();
        g_more = false;
    }
    if (p == BYHAND && g_page != BYHAND) {
        SetWindowTextW(item(ID_H_NAME), L"");
        SetWindowTextW(item(ID_H_GROUP), L"");
        SetWindowTextW(item(ID_H_PORT), L"5004");
        std::vector<std::wstring> t;
        for (int k = 1; k <= kStreamChannels; ++k) t.push_back(std::to_wstring(k));
        fillDrop(ID_H_CHANNELS, t, 1);
        fillDrop(ID_H_FORMAT, {tr(L"L24 (24 bit, usual)"), tr(L"L16 (16 bit)")}, 0);
    }
    closeDetail();
    quiet();
    g_page = p;
    if (p != MAIN)
        for (HWND b : g_barWindow) ShowWindow(b, SW_HIDE);
    for (auto& i : g_item) {
        const int id = GetDlgCtrlID(i.w);
        bool on = i.page == p && (!i.more || g_more);
        if (id == ID_HERE) on = p == MAIN && g_question != Question::None;
        if (id == ID_NOT_HERE) on = p == MAIN && g_question == Question::New;
        if (id == ID_OK_ || id == ID_CANCEL_) on = p != MAIN && (id == ID_OK_ || g_app.set.ready);
        ShowWindow(i.w, on ? SW_SHOW : SW_HIDE);
    }
    SetWindowTextW(item(ID_OK_), p == BYHAND ? tr(L"Receive") : tr(L"Done"));
    SetWindowTextW(item(ID_MORE), g_more ? tr(L"Less") : tr(L"More …"));
    arrange();
    if (p == MAIN) {
        fillOutputs();
        SetFocus(item(ID_SETTINGS));
    } else
        SetFocus(item(p == SETUP ? ID_NAME : ID_H_GROUP));
    tick();
}

// "Send here?" with its buttons, in the place of the second line of numbers.
void showQuestion() {
    const Status z = g_app.sending();
    const uint64_t net = z.question == Question::None ? 0 : g_app.here().net.id;
    if (z.question == g_question && net == g_asked) return;
    g_question = z.question;
    g_asked = net;
    const HWND yes = item(ID_HERE), no = item(ID_NOT_HERE), head = item(ID_HEAD + SENT);
    if ((g_question == Question::None && GetFocus() == yes) ||
        (g_question != Question::New && GetFocus() == no))
        SetFocus(head);
    SetWindowTextW(yes, g_question == Question::Refused ? tr(L"Send here …") : tr(L"Send here"));
    ShowWindow(yes, g_question != Question::None ? SW_SHOWNA : SW_HIDE);
    ShowWindow(no, g_question == Question::New ? SW_SHOWNA : SW_HIDE);
    SetWindowPos(head, nullptr, 0, 0, S(geo().fieldW - 12), S(headHeight(SENT)),
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    for (HWND h : {yes, no}) InvalidateRect(h, nullptr, FALSE);
}

void build() {
    HWND w = g_app.window;
    int label = ID_LABEL;
    auto add = [&](Kind kind, const wchar_t* text, int id, Page p, bool more, double x, double y, double b,
                   double h, DWORD style = 0) {
        const bool still = kind == Kind::Label || kind == Kind::Hint;
        const wchar_t* cls = still ? L"STATIC" : kind == Kind::Field ? L"EDIT" : L"BUTTON";
        style |= still ? SS_OWNERDRAW : WS_TABSTOP;
        if (kind == Kind::Switch) style |= BS_AUTOCHECKBOX;
        if (kind == Kind::Accent) style |= BS_DEFPUSHBUTTON;
        if (kind == Kind::Field) style |= ES_AUTOHSCROLL;
        const HWND c = CreateWindowExW(0, cls, text, WS_CHILD | style, 0, 0, 10, 10, w,
                                       (HMENU)(INT_PTR)(still ? label++ : id), g_app.instance, nullptr);
        g_item.push_back({c, p, more, x, y, b, h});
        g_kind[c] = kind;
        return c;
    };
    g_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                            0, 0, 0, 0, w, nullptr, g_app.instance, nullptr);
    // What comes in and goes out. The bars follow in showBars.
    add(Kind::Head, L"", ID_HEAD + RECEIVED, MAIN, false, 0, 0, 1, 1);
    add(Kind::Head, L"", ID_HEAD + SENT, MAIN, false, 0, 0, 1, 1);
    SetWindowPos(item(ID_HEAD + SENT), HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    HWND last = item(ID_HEAD + SENT);
    for (HWND h : {add(Kind::Small, tr(L"Send here"), ID_HERE, MAIN, false, 0, 0, 1, 1),
                   add(Kind::Small, tr(L"Not here"), ID_NOT_HERE, MAIN, false, 0, 0, 1, 1)}) {
        SetWindowPos(h, last, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        last = h;
    }
    add(Kind::Drop, L"", ID_HEAR, MAIN, false, 0, 0, 1, 1);
    const HWND v =
        CreateWindowExW(0, TRACKBAR_CLASSW, tr(L"Volume for listening"),
                        WS_CHILD | WS_TABSTOP | TBS_HORZ | TBS_NOTICKS | TBS_TOOLTIPS | TBS_FIXEDLENGTH, 0, 0,
                        10, 10, w, (HMENU)ID_LEVEL, g_app.instance, nullptr);
    g_item.push_back({v, MAIN, false, 0, 0, 1, 1});
    g_kind[v] = Kind::Button;
    SetWindowSubclass(v, levelProc, 1, 0);
    SendMessageW(v, TBM_SETRANGEMIN, FALSE, kMinListenDb);
    SendMessageW(v, TBM_SETRANGEMAX, FALSE, kMaxListenDb);
    SendMessageW(v, TBM_SETPAGESIZE, 0, 5);
    add(Kind::Button, tr(L"Change settings …"), ID_SETTINGS, MAIN, false, 0, 0, 1, 1);
    // Settings
    const double l = 28, x = 140, b = 260;
    auto row = [&](const wchar_t* name, double y, bool more = false, Page p = SETUP) {
        add(Kind::Label, name, 0, p, more, l, y, x - l - 4, 26);
    };
    auto hint = [&](const std::wstring& t, double hx, double y, double hb, bool more = false) {
        add(Kind::Hint, t.c_str(), 0, SETUP, more, hx, y, hb, 18);
    };
    row(L"Name", 56);
    add(Kind::Field, L"", ID_NAME, SETUP, false, x, 56, b, 26);
    SendMessageW(item(ID_NAME), EM_LIMITTEXT, 40, 0);
    hint(tr(L"This is what others see in the network."), x, 83, b);
    row(tr(L"Channels"), 110);
    add(Kind::Drop, L"", ID_SIZE, SETUP, false, x, 110, b, 26);
    row(tr(L"Network port"), 146);
    add(Kind::Drop, L"", ID_ADAPTER, SETUP, false, x, 146, b, 26);
    hint(tr(L"The cable to the console."), x, 173, b);
    row(tr(L"Sending"), 200);
    add(Kind::Switch, tr(L"Send the outputs into the network"), ID_TXON, SETUP, false, x, 200, b, 26);
    add(Kind::Button, tr(L"More …"), ID_MORE, SETUP, false, l, 318, 92, 28);
    hint(tr(L"Off: Tonewire only receives."), x, 227, b);
    row(tr(L"Sound of Windows"), 254);
    add(Kind::Drop, L"", ID_WINDOWS, SETUP, false, x, 254, b, 26);
    hint(tr(L"Also sends what other programs play there."), x, 281, b);
    auto ms = [&](const wchar_t* name, int id, double y, const std::wstring& t) {
        row(name, y, true);
        add(Kind::Field, L"", id, SETUP, true, x, y, 52, 26, ES_NUMBER | ES_RIGHT);
        SendMessageW(item(id), EM_LIMITTEXT, 3, 0);
        add(Kind::Label, L"ms", 0, SETUP, true, x + 58, y, 20, 26);
        add(Kind::Hint, t.c_str(), 0, SETUP, true, x + 84, y, b - 84, 26);
    };
    ms(tr(L"Latency receiving"), ID_BUFFER, 360,
       format(tr(L"%d to %d, for all without their own"), kMinRxMs, kMaxRxMs));
    ms(tr(L"Latency sending"), ID_TXMS, 396, format(tr(L"%d to %d"), kMinTxMs, kMaxTxMs));
    row(tr(L"Sending address"), 432, true);
    add(Kind::Field, L"", ID_ADDRESS, SETUP, true, x, 432, 150, 26);
    add(Kind::Button, tr(L"New address"), ID_DICE, SETUP, true, x + 158, 431, 102, 28);
    hint(tr(L"One stream for 8 channels, each with the next address."), x, 463, b, true);
    row(tr(L"Known networks"), 490, true);
    add(Kind::Drop, L"", ID_NETWORKS, SETUP, true, x, 490, 150, 26);
    // By hand
    row(tr(L"Address"), 60, false, BYHAND);
    add(Kind::Field, L"", ID_H_GROUP, BYHAND, false, x, 60, 180, 26);
    row(L"Port", 98, false, BYHAND);
    add(Kind::Field, L"5004", ID_H_PORT, BYHAND, false, x, 98, 90, 26, ES_NUMBER);
    row(tr(L"Channels"), 136, false, BYHAND);
    add(Kind::Drop, L"", ID_H_CHANNELS, BYHAND, false, x, 136, 90, 26);
    row(tr(L"Format"), 174, false, BYHAND);
    add(Kind::Drop, L"", ID_H_FORMAT, BYHAND, false, x, 174, 180, 26);
    row(tr(L"Name (optional)"), 212, false, BYHAND);
    add(Kind::Field, L"", ID_H_NAME, BYHAND, false, x, 212, b, 26);
    SendMessageW(item(ID_H_NAME), EM_LIMITTEXT, 60, 0);
    add(Kind::Button, tr(L"Cancel"), ID_CANCEL_, SETUP, false, 0, 0, 1, 1);
    add(Kind::Accent, tr(L"Done"), ID_OK_, SETUP, false, 0, 0, 1, 1);
}

// ---------------------------------------------------------------- Painting
struct Piece {
    std::wstring t;
    COLORREF c;
};

void pieces(Canvas& c, double x, double y, double w, double h, const std::vector<Piece>& all, double size,
            double alpha) {
    const double end = x + w;
    for (const auto& p : all) {
        if (x >= end) break;
        c.text(x, y, end - x, h, p.t, size, p.c, false, At::Left, alpha);
        x += c.width(p.t, size);
    }
}

// Light, title and two lines of numbers. x, y: corner of the button that carries them.
void drawHead(Canvas& c, int side, bool hot) {
    const Look& k = g_look;
    const Geo g = geo();
    const Status z = side == SENT ? g_app.sending() : g_app.receiving();
    const Shared* s = g_app.shared();
    const double w = g.fieldW - 24, x = 6, pale = z.light == Light::Grey ? 0.35 : 1;
    std::vector<Piece> one, two;
    if (hot) c.box(0, 0, g.fieldW - 12, 59, 6, k.dark ? RGB(0x30, 0x30, 0x30) : RGB(0xf1, 0xf1, 0xf1));
    c.dot(x + 4.5, 14, 4.5, colour(z.light), pale);
    c.text(x + 15, 4, w - 15, 20, side == SENT ? tr(L"Sending") : tr(L"Receiving"), 14, k.text, true,
           At::Left, pale);
    auto count = [&](const wchar_t* name, uint64_t v, bool fresh, const wchar_t* behind) {
        return Piece{format(L"%ls %llu%ls", name, v, behind), fresh ? kOrange : k.quiet};
    };
    if (side == SENT) {
        const Sender::Counts q = g_app.engine ? g_app.engine->sendCounts() : Sender::Counts{};
        one = {{format(tr(L"Latency %d ms"), g_app.set.tx.bufferMs), k.quiet}};
        two = {count(tr(L"Stuck"), q.stuck, q.stuck > g_seenTx.stuck, L""),
               {L" \u00B7 ", k.quiet},
               count(tr(L"left out"), q.leftOut, q.leftOut > g_seenTx.leftOut, L"")};
        if (!g_played && g_app.set.tx.windows.empty()) two = {{tr(L"Choose “Tonewire” as output"), k.quiet}};
    } else {
        int from = 1000, to = 0, least = kNoReserve;
        uint64_t late = 0, lost = 0;
        bool newLate = false, newLost = false;
        for (const auto& r : g_app.set.rx) {
            from = std::min(from, latency(r));
            to = std::max(to, latency(r));
        }
        if (!to) from = to = g_app.set.bufferMs;
        if (s)
            for (int i = 0; i < kMaxRx; ++i)
                if (const auto& r = s->rx[i]; r.channels) {
                    const uint64_t a = r.late, b = r.lost;
                    if (a < g_seen[i].late || b < g_seen[i].lost) g_seen[i] = {};
                    late += a;
                    lost += b;
                    newLate |= a > g_seen[i].late;
                    newLost |= b > g_seen[i].lost;
                    least = std::min(least, r.leastUs.load());
                }
        one = {{(from == to ? format(tr(L"Latency %d ms"), to)
                            : format(tr(L"Latency %d\u2013%d ms"), from, to)) +
                    (least >= kNoReserve ? L"" : format(tr(L" \u00B7 reserve %.1f ms"), least / 1000.0)),
                k.quiet}};
        two = {count(tr(L"Late"), late, newLate, L""),
               {L" \u00B7 ", k.quiet},
               count(tr(L"lost"), lost, newLost, L"")};
    }
    if (side == SENT && g_question != Question::None) {
        c.text(x, 23, w, 16, z.title, 10.5, g_question == Question::New ? kOrange : k.quiet);
        return;
    }
    pieces(c, x, 24, w, 16, one, 10.5, pale);
    if (z.tell)
        c.text(x, 39, w, 16, z.light == Light::Orange && !z.text.empty() ? z.title + L". " + z.text : z.title,
               10.5, z.light == Light::Orange ? kOrange : k.quiet);
    else
        pieces(c, x, 39, w, 16, two, 10.5, pale);
}

void drawBar(Canvas& c, const Bar& b, bool hot) {
    const Look& k = g_look;
    const double w = b.count * kStep - 3;
    const bool bad = b.light == Light::Orange;
    const double pale = b.light == Light::Grey ? 0.35 : 1;
    if (b.stream < 0) {
        if (hot) c.box(0, 0, w, 18, 5, k.bar);
        c.frame(0, 0, w, 18, 5, k.link, true);
        const double t = b.name.empty() ? 0 : std::min(c.width(b.name, 10.5) + 1, w - 26),
                     x = (w - 12 - (t ? t + 3 : 0)) / 2;
        c.sign(x, 0, 12, 18, symbol::Plus, 9, k.link);
        if (t) c.text(x + 15, 0, t, 18, b.name, 10.5, k.link);
        return;
    }
    c.box(0, 0, w, 18, 5,
          bad   ? kOrange
          : hot ? (k.dark ? RGB(0x48, 0x48, 0x48) : RGB(0xe3, 0xe3, 0xe3))
                : k.bar,
          bad ? (hot ? 0.38 : 0.25) : hot ? 1 : pale);
    double x = b.count == 1 ? w / 2 : 11;
    if (b.count > 1 && b.count < 4)
        x -= std::min(
            4.0, std::max(0.0, c.width(b.name, 9.5, true) + 1 -
                                   (w - 19)));  // a short name is worth more than the space in front of it
    if (bad)
        c.sign(x - 6, 0, 12, 18, symbol::Warning, 10.5, kOrange);
    else if (b.count < 4)
        c.dot(x, 9, 3, colour(b.light), pale);
    else {
        c.dot(x, 9, 5, colour(b.light), pale);
        if (b.light == Light::Green) c.sign(x - 5, 0, 10, 18, symbol::Tick, 6.5, k.field);
    }
    if (b.count == 1) return;
    x += b.count < 4 && !bad ? 6 : 9;
    const double end = b.count > 5 ? w - 21 : w - 2;
    c.text(x, 0, end - x, 18, b.name, b.count < 4 ? 9.5 : 10.5, k.text, true, At::Left, pale);
    if (b.count > 5) c.sign(w - 20, 0, 14, 18, symbol::More, 10, k.quiet, pale);
}

void drawChannels(Canvas& c, int side) {
    const Look& k = g_look;
    const Geo g = geo();
    const Shared* s = g_app.shared();
    float level[kMaxChannels];
    for (auto& v : level) v = -90;
    auto db = [](int p) { return p > 0 ? (float)(20 * std::log10(p / 8388608.0)) : -90.f; };
    if (s && side == SENT)
        for (int i = 0; i < g.n; ++i) level[i] = db(s->txPeak[i]);
    if (s && side == RECEIVED)
        for (const auto& r : s->rx)
            for (uint32_t i = 0; i < r.channels && r.first + i < (uint32_t)g.n; ++i)
                level[r.first + i] = db(r.peak[i]);
    for (int i = 0; i < g.n; ++i) {
        const Spot p = spot(g, side, i);
        const double y = p.y + 22, x = p.x + 6;
        const bool on = carries(side, i), down = g_ear.channel == i && g_ear.side == side;
        const double pale = on ? 1 : 0.35;
        double& v = g_shown[side][i];
        v = on ? std::max((double)level[i], v - 3) : -90;
        c.box(x, y, 9, g.level, 2.5, k.empty, pale);
        auto at = [&](double q) { return g.level * std::min(1.0, std::max(0.0, (q + 60) / 60)); };
        if (v > -59.5) {
            const double top = at(v);
            const double green = std::min(top, at(-12)), bottom = y + g.level;
            c.box(x, bottom - green, 9, green, 2.5, kGreen);
            if (v > -12) {
                c.box(x, bottom - top, 9, top - green + 3, 2.5, v > -3 ? kRed : kYellow);
                if (v > -3) c.box(x, bottom - at(-3), 9, at(-3) - green, 0, kYellow);
                c.box(x, bottom - green, 9, 5, 0, kGreen);
            }
        }
        c.text(p.x - 2, y + g.level + 2, kStep + 4, 13, std::to_wstring(i + 1), 9, k.quiet, false, At::Middle,
               pale);
        c.box(p.x + 1.5, y + g.level + 17, 18, 17, 4, down ? kBlue : k.bar, pale);
        c.headphones(p.x + 10.5, y + g.level + 25.5, 10, down ? RGB(255, 255, 255) : k.quiet, pale);
    }
}

void paint(Canvas& c) {
    const Look& k = g_look;
    const Settings& set = g_app.set;
    c.fill(k.window);
    if (g_page != MAIN) {
        c.text(kEdge, 14, 390, 20,
               g_page == BYHAND ? tr(L"Enter a stream by hand")
               : set.ready      ? tr(L"Settings")
                                : tr(L"Welcome to Tonewire"),
               14, k.text, true);
        c.box(kEdge, 44, kPageWidth - 32, setupHeight(), 10, k.field);
        for (const auto& i : g_item)
            if (g_kind[i.w] == Kind::Field && IsWindowVisible(i.w)) {
                const bool here = GetFocus() == i.w;
                c.box(i.x, i.y, i.b, i.h, 4, k.control);
                c.frame(i.x, i.y, i.b, i.h, 4, here ? k.link : k.line, false, here ? 1.5 : 1);
            }
        if (g_page == SETUP && !set.ready)
            c.lines(kEdge, 44 + setupHeight() + 10, kPageWidth - 32,
                    tr(L"After that, the card “Tonewire” appears under ASIO in your audio programs."), 12,
                    k.quiet);
        return;
    }
    const Geo g = geo();
    for (int side : {SENT, RECEIVED}) {
        c.box(fieldX(g, side), kEdge, g.fieldW, g.fieldH, 10, k.field);
        drawChannels(c, side);
    }
    const double y = kEdge + g.fieldH, w = g.W - kEdge - 150 - 8;
    c.text(20, y + 12, 82, 21, tr(L"Listen over"), 12, k.quiet);
    const std::wstring trouble = g_listener.trouble();
    const Shared* s = g_app.shared();
    if (g_ear.channel >= 0) {
        c.headphones(27.5, y + 55.5, 14, k.link);
        c.text(41, y + 45, w - 41, 21,
               format(g_ear.side == SENT ? tr(L"You hear channel %d (sending)")
                                         : tr(L"You hear channel %d (receiving)"),
                      g_ear.channel + 1),
               12, k.link);
    } else if (!trouble.empty())
        c.text(20, y + 45, w - 20, 21, trouble, 12, kOrange);
    else
        c.text(20, y + 45, w - 20, 21,
               !s                               ? L""
               : s->clockSource == CLOCK_PTP    ? tr(L"Clock: network (PTP)")
               : s->clockSource == CLOCK_STREAM ? tr(L"Clock: from receiving")
                                                : tr(L"Clock: its own"),
               12, k.quiet);
}

COLORREF behind(HWND w) {
    return GetParent(w) == g_detail.w ? g_look.control
           : g_page == MAIN
               ? (g_kind[w] == Kind::Head || g_kind[w] == Kind::Bar || g_kind[w] == Kind::Small
                      ? g_look.field
                      : g_look.window)
           : GetDlgCtrlID(w) == ID_OK_ || GetDlgCtrlID(w) == ID_CANCEL_ ? g_look.window
                                                                        : g_look.field;
}

std::wstring caption(HWND w) {
    wchar_t b[256];
    GetWindowTextW(w, b, 256);
    return b;
}

// The controls are those of Windows, only their looks are drawn here.
void drawControl(HWND w, HDC d, UINT state) {
    RECT r;
    GetClientRect(w, &r);
    Canvas c(d, r, g_dpi);
    const Look& k = g_look;
    const Kind kind = g_kind[w];
    const double b = r.right / (double)g_dpi, h = r.bottom / (double)g_dpi;
    const bool hot = state & CDIS_HOT, down = state & CDIS_SELECTED,
               off = (state & CDIS_DISABLED) || !IsWindowEnabled(w);
    const double pale = off ? 0.4 : 1;
    c.fill(behind(w));
    const std::wstring t = caption(w);
    const int id = GetDlgCtrlID(w);
    if (id == ID_LEVEL) {
        const double lo = kMinListenDb, hi = kMaxListenDb,
                     x = 8 + (b - 16) * ((double)SendMessageW(w, TBM_GETPOS, 0, 0) - lo) / (hi - lo),
                     y = h / 2;
        c.box(0, y - 2, b, 4, 2, k.dark ? RGB(0x9a, 0x9a, 0x9a) : RGB(0x8a, 0x8a, 0x8a), 0.55 * pale);
        c.box(0, y - 2, x, 4, 2, kBlue, pale);
        c.dot(x, y, 8, k.line);
        c.dot(x, y, 7.2, k.dark ? RGB(0x45, 0x45, 0x45) : RGB(255, 255, 255));
        c.dot(x, y, 4, kBlue, pale);
    } else if (kind == Kind::Head)
        drawHead(c, id - ID_HEAD, hot);
    else if (kind == Kind::Bar) {
        if (const size_t i = (size_t)(id - ID_BAR); i < g_bar.size()) drawBar(c, g_bar[i], hot);
    } else if (kind == Kind::Label)
        c.text(0, 0, b, h, t, 12, k.text);
    else if (kind == Kind::Hint)
        c.text(0, 0, b, h, t, 10.5, k.quiet);
    else if (kind == Kind::Switch) {
        const bool on = Button_GetCheck(w) == BST_CHECKED;
        const double y = h / 2;
        if (on)
            c.box(0, y - 10, 40, 20, 10, kBlue);
        else
            c.frame(0, y - 10, 40, 20, 10, k.quiet);
        c.dot(on ? 30 : 10, y, hot ? 7 : 6, on ? RGB(255, 255, 255) : k.quiet);
        c.text(50, 0, b - 50, h, t, 12, k.text);
    } else if (kind == Kind::Accent) {
        c.box(0, 0, b, h, 4, kBlue, down ? 0.8 : hot ? 0.9 : 1);
        c.text(4, 0, b - 8, h, t, 12, RGB(255, 255, 255), false, At::Middle);
    } else {
        c.box(0, 0, b, h, 4, hot || down ? k.hover : k.control);
        c.frame(0, 0, b, h, 4, k.line);
        const bool drop = kind == Kind::Drop;
        c.text(drop ? 9 : 4, 0, b - (drop ? 32 : 8), h, t, kind == Kind::Small ? 11 : 12,
               down ? k.quiet : k.text, false, drop ? At::Left : At::Middle, pale);
        if (drop) c.sign(b - 22, 0, 16, h, symbol::Down, 8, k.quiet);
    }
    if ((state & CDIS_FOCUS) && !(SendMessageW(w, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
        c.frame(0, 0, b, h, kind == Kind::Head ? 6 : 4, k.text, false, 1.5);
}

HICON lightIcon(COLORREF c, int n) {
    Gdiplus::Bitmap b(n, n, PixelFormat32bppARGB);
    Gdiplus::Graphics g(&b);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.Clear(Gdiplus::Color(0, 0, 0, 0));
    Gdiplus::SolidBrush f(Gdiplus::Color(GetRValue(c), GetGValue(c), GetBValue(c)));
    g.FillEllipse(&f, 0.5f, 0.5f, n - 1.5f, n - 1.5f);
    HICON i = nullptr;
    b.GetHICON(&i);
    return i;
}

// The icon of the program, for title bar and taskbar. The light with the state is the one next to the clock.
void windowIcon() {
    const UINT d = GetDpiForWindow(g_app.window);
    for (auto [kind, w, h] :
         {std::tuple{ICON_SMALL, SM_CXSMICON, SM_CYSMICON}, std::tuple{ICON_BIG, SM_CXICON, SM_CYICON}}) {
        HICON i = nullptr;
        if (FAILED(LoadIconWithScaleDown(g_app.instance, MAKEINTRESOURCEW(1), GetSystemMetricsForDpi(w, d),
                                         GetSystemMetricsForDpi(h, d), &i)))
            continue;
        if (HICON old = (HICON)SendMessageW(g_app.window, WM_SETICON, (WPARAM)kind, (LPARAM)i))
            DestroyIcon(old);
    }
}

void copyText(const std::wstring& t) {
    if (!OpenClipboard(g_app.window)) return;
    EmptyClipboard();
    if (HGLOBAL m = GlobalAlloc(GMEM_MOVEABLE, (t.size() + 1) * 2)) {
        memcpy(GlobalLock(m), t.c_str(), (t.size() + 1) * 2);
        GlobalUnlock(m);
        if (!SetClipboardData(CF_UNICODETEXT, m)) GlobalFree(m);
    }
    CloseClipboard();
}

void command(int id);

void trayMenu() {
    const int i = popup(nullptr, {{tr(L"Show window")},
                                  {tr(L"Ask first in new networks"), true, g_app.set.tx.askFirst, true},
                                  {tr(L"About Tonewire"), true, false, true},
                                  {tr(L"Restart Tonewire")},
                                  {tr(L"Quit (then no more sound comes)")}});
    constexpr int id[] = {M_SHOW, M_ASK, M_ABOUT, M_RESTART, M_QUIT};
    if (i >= 0) command(id[i]);
}

// Version of the driver that audio programs load, empty: there is none.
std::wstring driverVersion() {
    wchar_t f[MAX_PATH] = L"";
    DWORD n = sizeof f;
    if (g_app.test)
        wcscpy_s(f, (g_app.folder + L"Tonewire_asio.dll").c_str());
    else if (RegGetValueW(HKEY_LOCAL_MACHINE,
                          L"SOFTWARE\\Classes\\CLSID\\{C5E2A0D4-93B1-4E57-8F26-7D0E61B4A9F3}\\InprocServer32",
                          nullptr, RRF_RT_REG_SZ, nullptr, f, &n))
        return L"";
    std::vector<BYTE> b(GetFileVersionInfoSizeW(f, nullptr));
    VS_FIXEDFILEINFO* v = nullptr;
    UINT size = 0;
    if (b.empty() || !GetFileVersionInfoW(f, 0, (DWORD)b.size(), b.data()) ||
        !VerQueryValueW(b.data(), L"\\", (void**)&v, &size))
        return L"";
    return format(L"%u.%u.%u", HIWORD(v->dwFileVersionMS), LOWORD(v->dwFileVersionMS),
                  HIWORD(v->dwFileVersionLS));
}

void showLog() {
    ShellExecuteW(g_app.window, L"open", logFile().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

HWND g_about;

HRESULT CALLBACK aboutCall(HWND w, UINT m, WPARAM, LPARAM b, LONG_PTR) {
    if (m == TDN_CREATED) g_about = w;
    if (m == TDN_DESTROYED) g_about = nullptr;
    if (m == TDN_HYPERLINK_CLICKED) {
        if (const auto* link = (const wchar_t*)b; !wcscmp(link, L"log"))
            showLog();
        else
            ShellExecuteW(w, L"open", link, nullptr, nullptr, SW_SHOWNORMAL);
    }
    return S_OK;
}

void about() {
    if (g_about) {
        SetForegroundWindow(g_about);
        return;
    }
    const std::wstring driver = driverVersion();
    const std::wstring text =
        std::wstring(tr(L"Connects the sound of this PC with the network.")) + L"\n\n" +
        format(tr(L"Version %hs (build %hs)"), TONEWIRE_VERSION_TEXT, TONEWIRE_BUILD) + L"\n" +
        (driver.empty() ? std::wstring(tr(L"Sound card: not there"))
                        : format(tr(L"Sound card: version %ls"), driver.c_str())) +
        L"\n\n<a href=\"https://tonewire.org\">tonewire.org</a>\n"
        L"<a href=\"https://github.com/salathem/tonewire-windows\">" +
        tr(L"Source code on GitHub") + L"</a>\n\nCopyright 2026 The Tonewire authors\n" +
        tr(L"Apache License 2.0");
    const std::wstring log = std::wstring(L"<a href=\"log\">") + tr(L"Show the log") + L"</a>";
    HICON icon = nullptr;
    LoadIconWithScaleDown(g_app.instance, MAKEINTRESOURCEW(1), S(40), S(40), &icon);
    TASKDIALOGCONFIG d{sizeof d};
    d.hwndParent = IsWindowVisible(g_app.window) ? g_app.window : nullptr;
    d.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_ENABLE_HYPERLINKS | TDF_USE_HICON_MAIN |
                TDF_POSITION_RELATIVE_TO_WINDOW;
    d.pszWindowTitle = tr(L"About Tonewire");
    d.hMainIcon = icon;
    d.pszMainInstruction = L"Tonewire";
    d.pszContent = text.c_str();
    d.pszFooter = log.c_str();
    const TASKDIALOG_BUTTON close{IDCANCEL, tr(L"Close")};
    d.cButtons = 1;
    d.pButtons = &close;
    d.pfCallback = aboutCall;
    TaskDialogIndirect(&d, nullptr, nullptr, nullptr);
    if (icon) DestroyIcon(icon);
}

void askRestart() {
    if (g_app.running() &&
        !confirm(tr(L"Restart Tonewire?"), tr(L"The sound will pause for a few seconds."), tr(L"Restart"),
                 false))
        return;
    note(tr(L"Somebody restarts Tonewire"));
    g_app.restart();
}

// The question "Send here?" in new networks, on or off.
void askNetworks(bool on) {
    if (!on && !confirm(tr(L"Stop asking?"),
                        tr(L"This PC will then send in every network at once, also in those of others. Meant "
                           L"for PCs that never move."),
                        tr(L"Turn off"), true))
        return;
    Settings s = g_app.set;
    // Where it already sends is not a new network.
    if (const Here h = g_app.here(); on && h.net.id && !h.answered && sendsNow(g_app.shared()->txState))
        s.answer(h.net, true);
    s.tx.askFirst = on;
    if (g_app.update(s))
        note(on ? tr(L"Asks first in new networks") : tr(L"Sends in every network at once, without asking"));
    tick();
}

void copyDescription(int stream) {
    const std::string t = g_app.engine ? g_app.engine->description(stream) : "";
    if (t.empty()) return;
    copyText(wide(t));
    SetWindowTextW(GetDlgItem(g_detail.w, ID_D_FIRST), tr(L"Copied"));
}

void dropped(int id, HWND w) {
    if (id == ID_HEAR) fillOutputs();
    Drop& d = g_drop[id];
    std::vector<Line> l;
    for (int i = 0; i < (int)d.text.size(); ++i) l.push_back({d.text[(size_t)i], true, i == d.at});
    const int i = popup(w, l);
    if (i < 0) return;
    if (id == ID_HEAR)
        takeOutput(i);
    else {
        d.at = i;
        SetWindowTextW(w, d.text[(size_t)i].c_str());
    }
}

void command(int id) {
    if (id >= ID_BAR && id - ID_BAR < (int)g_bar.size()) {
        const Bar b = g_bar[(size_t)(id - ID_BAR)];
        if (b.stream >= 0)
            openDetail(b.w, b.side, b.stream, false);
        else if (b.side == SENT)
            send(true);
        else
            chooseStream(b.w);
        return;
    }
    if (id == ID_HERE || id == ID_NOT_HERE) {
        // Only for the network the question was about: it may have changed since.
        if (const Here h = g_app.here(); h.net.id && h.net.id == g_asked) g_app.decide(h.net, id == ID_HERE);
        tick();
        return;
    }
    if (id == ID_NETWORKS) {
        chooseNetwork(item(id));
        return;
    }
    if (g_drop.count(id)) {
        dropped(id, item(id));
        return;
    }
    switch (id) {
    case M_SHOW: showWindow(); break;
    case M_LOG: showLog(); break;
    case M_ABOUT: about(); break;
    case M_RESTART: askRestart(); break;
    case M_ASK: askNetworks(!g_app.set.tx.askFirst); break;
    case M_QUIT: DestroyWindow(g_app.window); break;
    case ID_HEAD:
    case ID_HEAD + 1: openDetail(item(id), id - ID_HEAD, -1, true); break;
    case ID_SETTINGS: showPage(SETUP); break;
    case ID_MORE:
        g_more = !g_more;
        showPage(SETUP);
        break;
    case ID_DICE: SetWindowTextW(item(ID_ADDRESS), wide(randomTxBase()).c_str()); break;
    case ID_OK_:
    case IDOK:
        if (g_page == SETUP)
            takeSetup();
        else if (g_page == BYHAND)
            takeByHand();
        break;
    case ID_CANCEL_:
        if (g_app.set.ready) showPage(MAIN);
        break;
    case IDCANCEL:
        if (g_detail.w)
            closeDetail();
        else if (g_page != MAIN && g_app.set.ready)
            showPage(MAIN);
        else
            ShowWindow(g_app.window, SW_HIDE);
        break;
    }
}

// What both windows have in common. true: z is the answer
bool shared(HWND w, UINT m, WPARAM a, LPARAM b, LRESULT& z) {
    if (m == WM_NOTIFY) {
        auto* n = (NMHDR*)b;
        if (n->code == NM_CUSTOMDRAW && g_kind.count(n->hwndFrom)) {
            auto* d = (NMCUSTOMDRAW*)b;
            if (d->dwDrawStage != CDDS_PREPAINT) {
                z = CDRF_DODEFAULT;
                return d->dwDrawStage == CDDS_PREERASE;
            }
            drawControl(n->hwndFrom, d->hdc, d->uItemState | (GetFocus() == n->hwndFrom ? CDIS_FOCUS : 0));
            z = CDRF_SKIPDEFAULT;
            return true;
        }
        if (n->code == TTN_GETDISPINFOW) {
            auto* t = (NMTTDISPINFOW*)b;
            static std::wstring keep;
            for (const auto& q : g_bar)
                if ((UINT_PTR)q.w == n->idFrom) {
                    keep = q.says;
                    t->lpszText = keep.data();
                    z = 0;
                    return true;
                }
        }
    }
    if (m == WM_DRAWITEM) {
        auto* d = (DRAWITEMSTRUCT*)b;
        drawControl(d->hwndItem, d->hDC, 0);
        z = TRUE;
        return true;
    }
    if (m == WM_CTLCOLOREDIT) {
        SetBkColor((HDC)a, g_look.control);
        SetTextColor((HDC)a, g_look.text);
        z = (LRESULT)g_fieldBrush;
        return true;
    }
    if (m == WM_ERASEBKGND) {
        z = 1;
        return true;
    }
    if (m == WM_COMMAND && (HIWORD(a) == EN_SETFOCUS || HIWORD(a) == EN_KILLFOCUS) && b) {
        if (HIWORD(a) == EN_KILLFOCUS && w == g_detail.w) takeLatency();
        InvalidateRect(w, nullptr, FALSE);
        z = 0;
        return true;
    }
    return false;
}

void paintWindow(HWND w, const std::function<void(Canvas&)>& draw) {
    PAINTSTRUCT p;
    HDC d = BeginPaint(w, &p);
    RECT r;
    GetClientRect(w, &r);
    {
        Canvas c(d, r, g_dpi);
        draw(c);
    }
    EndPaint(w, &p);
}

LRESULT CALLBACK detailProc(HWND w, UINT m, WPARAM a, LPARAM b) {
    LRESULT z;
    if (shared(w, m, a, b, z)) return z;
    switch (m) {
    case WM_PAINT:
        paintWindow(w, [](Canvas& c) {
            c.fill(g_look.control);
            drawDetail(c, true);
        });
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(a) == WA_INACTIVE && w == g_detail.w) PostMessageW(g_app.window, WM_APP + 6, 0, 0);
        break;
    case WM_COMMAND: {
        const RxConfig rx = g_detail.rx;
        const int stream = g_detail.stream, side = g_detail.side;
        if (HIWORD(a) != BN_CLICKED) return 0;
        if (LOWORD(a) == IDOK) {
            takeLatency();
            sizeDetail();
        } else if (LOWORD(a) == IDCANCEL) {
            closeDetail();
            SetFocus(g_app.window);
        } else if (LOWORD(a) == ID_D_FIRST)
            copyDescription(stream);
        else if (LOWORD(a) == ID_D_SECOND) {
            closeDetail();
            if (side == SENT)
                send(false);
            else
                removeStream(rx);
        }
        return 0;
    }
    case WM_DESTROY:
        for (int id : {ID_D_FIRST, ID_D_SECOND}) g_kind.erase(GetDlgItem(w, id));
        return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == g_taskbar && m) {
        trayIcon(true);
        return 0;
    }  // Explorer was started again
    LRESULT z;
    if (shared(w, m, a, b, z)) return z;
    switch (m) {
    case WM_PAINT: paintWindow(w, paint); return 0;
    case WM_NCACTIVATE:
        if (!a && g_detail.w) a = TRUE;
        break;  // the small window belongs to this one: stay as if in front
    case WM_SETTINGCHANGE:
        if (b && !wcscmp((const wchar_t*)b, L"ImmersiveColorSet")) look();
        break;
    case WM_DPICHANGED:
        windowIcon();
        closeDetail();
        arrange((RECT*)b);
        return 0;
    case WM_APP + 4:
        say(g_app.set.listen.output.empty()
                ? tr(L"First choose an output at “Listen over”, for example your headphones.")
                : tr(L"“") + g_app.set.listen.outputName +
                      tr(L"” is missing. Plug it in, or choose another output at “Listen over”."));
        return 0;
    case WM_APP + 5: showPage((Page)a); return 0;
    case WM_APP + 6: closeDetail(); return 0;
    case WM_APP + 7:
        if (g_app.test) g_pick = (int)a;
        return 0;
    case WM_LBUTTONDOWN: {
        const POINT p{GET_X_LPARAM(b), GET_Y_LPARAM(b)};
        if (g_page == MAIN)
            press(p);
        else
            for (const auto& i : g_item)
                if (g_kind[i.w] == Kind::Field && IsWindowVisible(i.w)) {
                    const RECT r{S(i.x), S(i.y), S(i.x + i.b), S(i.y + i.h)};
                    if (PtInRect(&r, p)) SetFocus(i.w);
                }
        return 0;
    }
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED: quiet(); return 0;
    case WM_ACTIVATE:
        if (LOWORD(a) == WA_INACTIVE) quiet();
        break;
    case WM_SHOWWINDOW:
        if (!a) {
            quiet();
            closeDetail();
        }
        break;
    case WM_SETCURSOR:
        if ((HWND)a == w && LOWORD(b) == HTCLIENT && g_page == MAIN) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(w, &p);
            if (const Ear e = earAt(p); e.channel >= 0 && carries(e.side, e.channel)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        break;
    case WM_DEVICECHANGE: SetTimer(w, 4, 700, nullptr); return TRUE;  // outputs come and go in several steps
    case WM_HSCROLL:
        if ((HWND)b == item(ID_LEVEL)) takeLevel(LOWORD(a) == TB_ENDTRACK);
        return 0;
    case WM_TIMER:
        if (a == 3) stillPressed();
        if (a == 4) {
            KillTimer(w, 4);
            fillOutputs();
        }
        return 0;
    case WM_TRAY:
        if (LOWORD(b) == WM_LBUTTONUP)
            showWindow();
        else if (LOWORD(b) == WM_RBUTTONUP)
            trayMenu();
        return 0;
    case WM_SHOW: showWindow(); return 0;
    case WM_COMMAND:
        if (HIWORD(a) == BN_CLICKED) command(LOWORD(a));
        return 0;
    case WM_CLOSE: ShowWindow(w, SW_HIDE); return 0;  // the cross only hides, the sound goes on
    case WM_ENDSESSION:
        if (a && (b & ENDSESSION_CLOSEAPP)) {
            note(tr(L"An installer closes Tonewire"));
            DestroyWindow(w);
        } else if (a) {
            note(tr(L"Windows is shutting down"));
            g_listener.close();
            g_app.engine.reset();
        }
        return 0;
    case WM_DESTROY:
        g_listener.close();
        Shell_NotifyIconW(NIM_DELETE, &g_tray);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

}  // namespace

bool dialogMessage(MSG* m) {
    return (g_detail.w && IsDialogMessageW(g_detail.w, m)) || IsDialogMessageW(g_app.window, m);
}

bool createWindow() {
    static ULONG_PTR token;
    Gdiplus::GdiplusStartupInput in;
    Gdiplus::GdiplusStartup(&token, &in, nullptr);
    INITCOMMONCONTROLSEX x{sizeof x, ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&x);
    readLook();
    static const std::wstring cls = windowClass();
    WNDCLASSW k{};
    k.lpfnWndProc = proc;
    k.hInstance = g_app.instance;
    k.lpszClassName = cls.c_str();
    k.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&k);
    g_taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    for (auto& s : g_shown)
        for (auto& v : s) v = -90;
    g_app.window =
        CreateWindowExW(WS_EX_CONTROLPARENT, cls.c_str(), L"Tonewire",
                        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                        CW_USEDEFAULT, CW_USEDEFAULT, 460, 340, nullptr, nullptr, g_app.instance, nullptr);
    if (!g_app.window) return false;
    windowIcon();
    build();
    hideFocus(g_app.window);
    look();
    showPage(g_app.set.ready ? MAIN : SETUP);
    return true;
}

void vanish() {
    g_listener.close();
    Shell_NotifyIconW(NIM_DELETE, &g_tray);
}

void showWindow() {
    if (IsIconic(g_app.window)) ShowWindow(g_app.window, SW_RESTORE);
    ShowWindow(g_app.window, SW_SHOWNORMAL);
    SetForegroundWindow(g_app.window);
    InvalidateRect(g_app.window, nullptr, FALSE);
}

void tick() {
    if (const Shared* s = g_app.shared())
        for (const auto& c : s->client)
            if (c.pid && c.plays && msNow() - c.seen < 2000) g_played = true;
    if (!IsWindowVisible(g_app.window) || IsIconic(g_app.window) || g_page != MAIN) return;
    showQuestion();
    showBars();
    for (int side : {RECEIVED, SENT}) {
        const HWND h = item(ID_HEAD + side);
        const Status s = side == SENT ? g_app.sending() : g_app.receiving();
        setText(h, (side == SENT ? tr(L"Sending: ") : tr(L"Receiving: ")) + s.title);
        InvalidateRect(h, nullptr, FALSE);
    }
    if (g_detail.w) sizeDetail();
    InvalidateRect(g_app.window, nullptr, FALSE);
}

void trayIcon(bool again) {
    static bool there = false;
    static std::wstring was;
    static Light light = Light::Grey;
    const Status s = g_app.status();
    if (!again && there && s.title == was && s.light == light) return;
    was = s.title;
    light = s.light;
    HICON old = g_tray.hIcon;
    g_tray.hWnd = g_app.window;
    g_tray.uID = 1;
    g_tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_tray.uCallbackMessage = WM_TRAY;
    g_tray.hIcon = lightIcon(colour(s.light), GetSystemMetrics(SM_CXSMICON));
    wcsncpy_s(g_tray.szTip, (L"Tonewire: " + s.title).c_str(), _TRUNCATE);
    if (again || !there) {
        Shell_NotifyIconW(NIM_DELETE, &g_tray);
        there = Shell_NotifyIconW(NIM_ADD, &g_tray);
    } else
        Shell_NotifyIconW(NIM_MODIFY, &g_tray);
    if (old) DestroyIcon(old);
}

}  // namespace tw
