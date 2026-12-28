// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Tonewire: receives and sends AES67 streams for the ASIO driver of the same name. Sits next to the clock.
//   Tonewire.exe            shows the window (if it already runs, the existing one comes to the front)
//   Tonewire.exe --hidden   only the icon next to the clock (this is how it starts with Windows)
#include <winsock2.h>
#include <ws2tcpip.h>
#include "app.h"
#include "../net/adapter.h"
#include "../net/follow.h"
#include <iphlpapi.h>
#include <cstdarg>
#include <cstdio>
#include <share.h>
#pragma comment(lib, "user32")

namespace tw {

App g_app;

std::wstring format(const wchar_t* f, ...) {
    wchar_t b[1024];
    va_list a;
    va_start(a, f);
    _vsnwprintf_s(b, _TRUNCATE, f, a);
    va_end(a);
    return b;
}

std::wstring logFile() { return settingsFolder() + L"log.txt"; }

std::wstring windowClass() { return g_app.test ? L"TonewireTest" + instanceName() : L"TonewireWindow"; }

void note(const std::wstring& t) {
    const std::wstring f = logFile();
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &d) && d.nFileSizeLow > 1000000)
        MoveFileExW(f.c_str(), (settingsFolder() + L"log-old.txt").c_str(), MOVEFILE_REPLACE_EXISTING);
    SYSTEMTIME z;
    GetLocalTime(&z);
    FILE* h = _wfsopen(f.c_str(), L"a, ccs=UTF-8", _SH_DENYNO);
    if (!h) return;
    fwprintf(h, L"%04d-%02d-%02d %02d:%02d:%02d  %ls\n", z.wYear, z.wMonth, z.wDay, z.wHour, z.wMinute,
             z.wSecond, t.c_str());
    fclose(h);
}

static uint64_t changedAt(const std::wstring& f) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    return GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &d)
               ? (uint64_t)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime
               : 0;
}

static uint64_t g_stamp = 0;  // time of the settings file as we know it

bool App::update(Settings s, bool silent) {
    if (!s.tx.on) s.tx.lastUsed.clear();
    const bool saved = s.save(settingsFile());
    if (saved) g_stamp = changedAt(settingsFile());
    if (!saved && silent) {
        note(tr(L"The settings cannot be saved: ") + settingsFile());
        return false;
    }
    if (!saved) {
        MessageBoxW(window, (tr(L"The settings cannot be saved:\n") + settingsFile()).c_str(), L"Tonewire",
                    MB_OK | MB_ICONWARNING);
        return false;
    }
    set = s;
    if (engine) engine->apply(set);
    checkAdapter();
    return true;
}

void App::decide(const KnownNetwork& net, bool send) {
    Settings s = set;
    s.answer(net, send);
    s.tx.lastUsed.clear();  // listen first, wherever it sent before
    if (update(s))
        note((send ? tr(L"Sending allowed in this network: ") : tr(L"No sending in this network: ")) +
             wide(net.range));
}

void App::forget(const KnownNetwork& net) {
    Settings s = set;
    s.networks.erase(std::remove_if(s.networks.begin(), s.networks.end(),
                                    [&](const KnownNetwork& k) { return k.id == net.id; }),
                     s.networks.end());
    if (update(s)) note(tr(L"Network forgotten: ") + wide(net.range));
}

std::wstring App::programs() const {
    const Shared* s = shared();
    std::wstring t;
    if (!s) return t;
    const int64_t j = msNow();
    for (auto& c : s->client)
        if (c.pid && j - c.seen < 2000)
            t += (t.empty() ? L"" : L", ") + format(c.plays ? tr(L"%hs (playing)") : L"%hs", c.name);
    return t;
}

static std::wstring address(uint32_t a) {
    return format(L"%u.%u.%u.%u", a & 255, a >> 8 & 255, a >> 16 & 255, a >> 24);
}

void App::checkAdapter() {
    const std::wstring other = test ? envText(L"TONEWIRE_CHECK_ADAPTER") : L"";
    Adapter a, best;
    wrongAdapter.clear();
    if (!findAdapter(other.empty() ? set.adapter : other, a) || !a.noCable()) return;
    wrongAdapter = tr(L"“") + a.name + tr(L"” only exists inside this PC, no cable is plugged in there. ");
    wrongAdapter += findAdapter(L"auto", best)
                        ? tr(L"Under “Change settings …”, choose the network port “") + best.name + tr(L"”.")
                        : tr(L"Plug in a network cable, and choose its port under “Change settings …”.");
}

// A light and a sentence. The worst thing first, always with what to do.
bool App::network(Status& z) const {
    auto stop = [&](const wchar_t* title, const std::wstring& text) {
        z = {Light::Orange, title, text, true};
        return true;
    };
    const Shared* s = shared();
    if (!failed.empty() || !s) return stop(tr(L"Tonewire is not running"), failed);
    if (set.ready && !wrongAdapter.empty()) return stop(tr(L"Wrong network port"), wrongAdapter);
    switch (s->netState) {
    case NET_STARTING: z = {Light::Yellow, tr(L"Starting …"), L"", true}; return true;
    case NET_NO_ADAPTER:
        return stop(tr(L"The network port is missing"),
                    s->adapter[0] ? format(tr(L"Is the cable plugged in at “%ls”? As soon as the port is "
                                              L"back, it goes on by itself."),
                                           s->adapter)
                                  : std::wstring(tr(L"Is a network cable plugged in? If so, choose the right "
                                                    L"port under “Change settings …”.")));
    case NET_NO_ADDRESS:
        return stop(tr(L"No address from the network"),
                    tr(L"This can take some minutes after switching on. Is the console or the router on?"));
    case NET_PORT_BUSY:
        return stop(tr(L"The network port number is taken"),
                    format(tr(L"Another audio program keeps it for itself (error %u). Close that program, "
                              L"then it goes on by itself."),
                           s->netError.load()));
    case NET_JOIN_FAILED:
        return stop(
            tr(L"Windows does not release the network"),
            format(tr(L"Error %u. Close other programs that use the network for audio, or restart the PC."),
                   s->netError.load()));
    }
    return false;
}

Status App::receiving() const {
    Status z;
    const Shared* s = shared();
    if ((!s || !set.rx.empty() || !wrongAdapter.empty()) && network(z)) return z;
    if (!removed.empty()) return {Light::Orange, tr(L"No longer connected"), removed, true};
    if (set.rx.empty())
        return {Light::Green, tr(L"Nothing connected yet"),
                tr(L"Choose a stream at “Add a stream …”. Streams announced in the network appear there by "
                   L"themselves, this can take a minute.")};
    int playing = 0, silent = 0, starting = 0;
    std::wstring missing, wrong;
    uint32_t bytes = 0;
    for (const auto& r : s->rx) {
        if (!r.channels) continue;
        const uint32_t n = r.state, f = r.first;
        std::wstring name;
        for (const auto& c : set.rx)
            if ((uint32_t)c.first == f) name = c.name;
        if (n == RX_PLAYING)
            ++playing;
        else if (n == RX_SILENT)
            ++silent;
        else if (n == RX_STARTING)
            ++starting;
        else if (n == RX_NO_PACKETS) {
            if (missing.empty()) missing = name;
        } else if (wrong.empty()) {
            wrong = name;
            bytes = r.bytes;
        }
    }
    if (!wrong.empty())
        return {Light::Orange, tr(L"Wrong format"),
                format(tr(L"“%ls” arrives in another way than announced (%u bytes per packet). Tonewire "
                          L"waits for the new announcement, and then connects by itself."),
                       wrong.c_str(), bytes),
                true};
    if (!missing.empty())
        return {Light::Orange, tr(L"No packets"),
                missing == elsewhereName ? elsewhere
                                         : tr(L"Nothing arrives from “") + missing +
                                               tr(L"”. Is the console on, and its stream switched on there? "
                                                  L"If so, check the cable and the switch."),
                true};
    if (!warning.empty()) return {Light::Orange, tr(L"The sound does not arrive clean"), warning};
    if (!playing && !silent) return {Light::Yellow, tr(L"Starting …"), L"", true};
    const std::wstring text =
        playing + silent == 1
            ? (silent ? tr(L"One stream is connected, but silent.") : tr(L"One stream arrives."))
            : format(tr(L"%d streams are connected%ls."), playing + silent,
                     silent ? format(tr(L", %d of them silent"), silent).c_str() : L"");
    if (!playing)
        return {Light::Green, tr(L"Connected, but silent"),
                text + tr(L" Is anything playing on this mix right now? If so, check at the console whether "
                          L"the stream has a source.")};
    return {Light::Green, tr(L"Sound arrives"), text + (starting ? tr(L" Start more.") : L"")};
}

Status App::sending() const {
    if (!set.tx.on)
        return {Light::Grey, tr(L"Sending is off"),
                tr(L"Nothing goes into the network. “Turn on sending” sends the outputs of the card as "
                   L"streams. In a network with other people's devices, ask them first."),
                true};
    Status z;
    if (network(z)) return z;
    const Shared* s = shared();
    const uint32_t tx = s->txState;
    if (tx == TX_WIFI)
        return {Light::Orange, tr(L"Tonewire does not send over Wi-Fi"),
                tr(L"The sound would fill the whole Wi-Fi. Choose a port with a cable under “Change settings "
                   L"…”."),
                true};
    if (tx == TX_ADDRESS_TAKEN)
        return {Light::Orange, tr(L"The sending address is taken"),
                tr(L"Already sending there: ") + address(s->txForeign) +
                    tr(L". Tonewire checks again every 30 seconds. Or take a new address under “Change "
                       L"settings …”, “More …”."),
                true};
    if (s->txForeign && sendsNow(tx))
        return {Light::Orange, tr(L"Someone else uses the address"),
                tr(L"The device ") + address(s->txForeign) +
                    tr(L" announces our sending address, too. Take a new address under “Change settings …”, "
                       L"“More …”."),
                true};
    if (tx == TX_RECOGNIZING)
        return {Light::Yellow, tr(L"Recognizing the network"),
                tr(L"Tonewire only sends in networks where it was allowed to."), true};
    if (tx == TX_ASK) {
        const KnownNetwork net = here().net;
        return {Light::Orange, tr(L"New network: send here?"),
                format(tr(L"Nothing goes out before the answer. In a network with other people's devices, "
                          L"ask them first. Tonewire remembers the answer for this network (%hs)."),
                       net.range.c_str()) +
                    (net.router ? L"" : tr(L" It counts for all networks without a router in which this PC "
                                           L"has the same address.")),
                true, Question::New};
    }
    if (tx == TX_REFUSED)
        return {Light::Grey, tr(L"Off in this network"),
                tr(L"Nothing goes out here, because the answer was “Not here”. Receiving goes on."), true,
                Question::Refused};
    const std::wstring idle =
        programs().empty() ? tr(L" No program uses the card yet, so silence is sent.") : L"";
    if (tx == TX_IN_SYNC)
        return {Light::Green, tr(L"Sending with the clock of the network"),
                tr(L"The network sets the clock (PTP).") + idle};
    if (tx == TX_OWN_CLOCK)
        return {Light::Green, tr(L"Sending with its own clock"),
                tr(L"No clock (PTP) can be heard in the network. Some consoles then do not list the stream "
                   L"by themselves, and the latency can grow.") +
                    idle};
    if (tx == TX_CHECKING)
        return {Light::Yellow, tr(L"Checking the sending address"),
                format(tr(L"Tonewire listens for %d seconds whether it is free. Then sending begins."),
                       set.tx.checkSeconds),
                true};
    return {Light::Yellow, tr(L"Sending starts …"), tr(L"It waits a moment for the clock in the network."),
            true};
}

Status App::status() const {
    Status z;
    if ((!shared() || !wrongAdapter.empty() || set.tx.on || !set.rx.empty()) && network(z)) return z;
    const Status in = receiving(), out = sending();
    if (out.light == Light::Orange) return out;
    if (in.light == Light::Orange) return in;
    if (!set.tx.on) return set.rx.empty() ? Status{Light::Grey, in.title, in.text} : in;
    if (out.question == Question::Refused) return set.rx.empty() ? out : in;
    if (set.rx.empty() || out.light == Light::Yellow) return out;
    if (in.light == Light::Yellow) return in;
    return {Light::Green,
            shared()->txState == TX_IN_SYNC ? tr(L"Receiving and sending")
                                            : tr(L"Receiving and sending with its own clock"),
            in.text + L" " + out.text};
}

// ---------------------------------------------------------------- Log: only when something changes, and once
// a minute if something went wrong
struct Counts {
    uint64_t lost = 0, late = 0, dropouts = 0, revived = 0, discards = 0;
};

static Counts counts(const Shared* s) {
    Counts c;
    for (auto& r : s->rx)
        if (r.channels) {
            c.lost += r.lost;
            c.late += r.late;
            c.dropouts += r.dropouts;
            c.revived += r.revived;
        }
    MIB_IF_ROW2 z{};
    z.InterfaceIndex = s->adapterIndex;
    if (z.InterfaceIndex && !GetIfEntry2(&z)) c.discards = z.InDiscards;
    return c;
}

static void keepLog() {
    const Shared* s = g_app.shared();
    if (!s) return;
    const int64_t j = msNow();
    static std::wstring title, clients;
    static uint32_t source = 99, state[kMaxRx], tx = 0;
    static uint64_t gaps = 0, jumps = 0, errors = 0;
    static Counts before;
    static int64_t minute = 0;
    const Status now = g_app.status();
    if (now.title != title) {
        title = now.title;
        note(title + (now.light == Light::Orange ? L": " + now.text : L""));
    }
    const wchar_t* names[] = {tr(L"starting"), tr(L"no packets"), tr(L"wrong format"),
                              tr(L"connected, but silent"), tr(L"Sound arrives")};
    for (int i = 0; i < kMaxRx; ++i) {
        const RxSlot& r = s->rx[i];
        const uint32_t z = r.channels ? r.state + 1 : 0;
        if (z == state[i]) continue;
        state[i] = z;
        if (z > 1) {
            std::wstring n;
            for (const auto& c : g_app.set.rx)
                if ((uint32_t)c.first == r.first) n = c.name;
            note(format(tr(L"Stream “%ls” (input %u to %u): %ls, payload type %u, start no. %llu"), n.c_str(),
                        r.first + 1, r.first + r.channels, names[std::min(z - 1, 4u)], r.payloadType.load(),
                        r.starts.load()));
        }
    }
    if (tx != s->txState) {
        tx = s->txState;
        if (tx == TX_IN_SYNC)
            note(tr(L"Sending: with the clock of the network"));
        else if (tx == TX_OWN_CLOCK)
            note(tr(L"Sending: with its own clock, no PTP"));
        else if (tx == TX_OFF)
            note(tr(L"Sending: off"));
    }
    if (source != s->clockSource) {
        source = s->clockSource;
        note(source == CLOCK_PTP      ? tr(L"Clock: from the network (PTP)")
             : source == CLOCK_STREAM ? tr(L"Clock: from a received stream")
                                      : tr(L"Clock: from this PC"));
    }
    if (const std::wstring p = g_app.programs(); p != clients) {
        clients = p;
        note(p.empty() ? tr(L"No program uses the card") : tr(L"Programs: ") + p);
    }
    if (j - minute < 60000) return;
    const bool first = !minute;
    minute = j;
    const Counts c = counts(s);
    auto more = [](uint64_t n, uint64_t b) { return n > b ? n - b : 0; };
    const uint64_t lost = more(c.lost, before.lost), late = more(c.late, before.late),
                   out = more(c.dropouts, before.dropouts), rev = more(c.revived, before.revived),
                   card = before.discards ? more(c.discards, before.discards) : 0;
    before = c;
    if (first) return;
    g_app.warning =
        out ? format(tr(L"In the last minute, a stream was gone for more than a second (%llu times). Check "
                        L"the cable, the switch and the console."),
                     out)
        : lost >= 5 ? format(tr(L"In the last minute, %llu packets were lost. Check the cable and the "
                                L"switch. If they are fine, a higher latency does not help: something in the "
                                L"network or in this PC is too busy."),
                             lost)
        : late >= 5
            ? format(
                  tr(L"In the last minute, %llu packets came too late. A higher latency helps against that."),
                  late)
            : L"";
    if (lost || late || out)
        note(format(tr(L"Last minute: %llu packets lost, %llu late, %llu dropouts. The network adapter "
                       L"discarded %llu."),
                    lost, late, out, card));
    if (rev)
        note(format(tr(L"A stream broke off and came back at once after joining again (%llu times). If that "
                       L"happens every few minutes, the network probably lacks an “IGMP querier”."),
                    rev));
    const uint64_t g = more(s->txEmpty, gaps), k = more(s->txJumps, jumps), e = more(s->txErrors, errors);
    gaps = s->txEmpty;
    jumps = s->txJumps;
    errors = s->txErrors;
    if (g || k || e)
        note(format(tr(L"Sending, last minute: %llu ms left out, %llu jumps in time, %llu errors"), g, k, e));
}

// Streams that moved to another address: go with them.
static void followStreams() {
    static Follower follower;
    if (!g_app.engine) return;
    Settings k = g_app.set;
    std::vector<FollowEvent> events;
    // If it cannot be saved, the sound still has to go on.
    if (follower.step(k, *g_app.shared(), g_app.engine->browser().list(), msNow(), events) &&
        !g_app.update(k, true)) {
        g_app.set = k;
        g_app.engine->apply(k);
    }
    bool missing = false;
    for (const auto& r : g_app.shared()->rx)
        if (r.channels && r.state == RX_NO_PACKETS) missing = true;
    if (!missing) g_app.elsewhereName.clear();
    if (!follower.waiting()) g_app.removed.clear();
    auto inputs = [](const RxConfig& c) {
        return c.channels == 1 ? format(tr(L"input %d"), c.first + 1)
                               : format(tr(L"inputs %d to %d"), c.first + 1, c.first + c.channels);
    };
    for (const auto& e : events) {
        std::wstring t;
        const wchar_t* name = e.was.name.c_str();
        const bool same = e.is.channels == e.was.channels && e.is.format == e.was.format;
        switch (e.did) {
        case Did::Moved:
            t = format(tr(L"Moved: “%ls” from %hs, port %d, to %hs, port %d. Tonewire follows"), name,
                       e.was.group.c_str(), e.was.port, e.now.group.c_str(), e.now.port) +
                (same ? std::wstring(L".")
                      : format(tr(L", now with %d channels (%hs) on "), e.is.channels, e.is.format.c_str()) +
                            inputs(e.is) + L".");
            break;
        case Did::Changed:
            t = format(tr(L"Changed: “%ls” now sends %d channels (%hs), before that %d (%hs). Connected "
                          L"again on "),
                       name, e.is.channels, e.is.format.c_str(), e.was.channels, e.was.format.c_str()) +
                inputs(e.is) +
                (e.is.first == e.was.first ? L"." : tr(L", before that ") + inputs(e.was) + L".");
            break;
        case Did::Back:
            t = format(tr(L"Connected again: “%ls” with %d channels (%hs) on "), name, e.is.channels,
                       e.is.format.c_str()) +
                inputs(e.is) + L".";
            break;
        case Did::Removed:
            g_app.removed =
                (e.now.problem == Problem::None
                     ? format(tr(L"“%ls” now has %d channels, and there are not enough free inputs. Take "
                                 L"more channels under “Change settings …”, or remove another stream. Then "
                                 L"it connects by itself."),
                              name, e.now.channels)
                     : format(tr(L"“%ls” now sends a format that Tonewire cannot play (%d channels, %hs, %d "
                                 L"Hz). As soon as it fits again, it connects by itself."),
                              name, e.now.channels, e.now.format.c_str(), e.now.rate));
            t = tr(L"Removed: ") + g_app.removed;
            break;
        case Did::Found:
            g_app.elsewhereName = e.was.name;
            t = g_app.elsewhere =
                format(tr(L"“%ls” is now announced at %hs with %d channels in %hs. It was connected with %d "
                          L"channels in %hs. If it is the same one, remove this one and add the new one."),
                       name, e.now.group.c_str(), e.now.channels, e.now.format.c_str(), e.was.channels,
                       e.was.format.c_str());
        }
        note(t);
    }
}

// Which network this is, and what the user has already said about it.
static void followNetwork() {
    static int64_t again = 0;
    App& a = g_app;
    const Here h = a.here();
    if (a.agreed) {
        if (h.net.id) {
            a.agreed = 0;
            if (h.verdict == Verdict::Ask || (h.verdict == Verdict::Refused && a.agreedAgain))
                a.decide(h.net, true);
            return;
        }
        // Not for a network that comes later.
        if (h.verdict != Verdict::Recognizing || !a.set.tx.on || msNow() - a.agreed > 90000) a.agreed = 0;
    }
    if (h.net.id && h.verdict != Verdict::Ask && h.net.seen != today() && msNow() >= again) {
        Settings k = a.set;
        k.answer(h.net, h.net.send);
        if (!a.update(k, true)) again = msNow() + 60000;
    }
}

static void CALLBACK timer(HWND, UINT, UINT_PTR, DWORD) {
    static int n = 0;
    static uint64_t before = 0;
    static int64_t again = 0;
    if (++n % 5 == 0) {
        if (n % 25 == 0) g_app.checkAdapter();
        followStreams();
        keepLog();
        trayIcon();
        // Someone changed the file by hand: take it over instead of writing over it later. Only once it is
        // quiet and complete.
        const uint64_t x = changedAt(settingsFile());
        if (Settings s; x && x != g_stamp && x == before && s.load(settingsFile()) && s.ready) {
            g_stamp = x;
            if (s.tx.base.empty()) s.tx.base = g_app.set.tx.base;
            if (!s.tx.session) s.tx.session = g_app.set.tx.session;
            note(tr(L"Settings changed by hand, taken over"));
            g_app.set = s;
            if (g_app.engine) g_app.engine->apply(s);
        }
        before = x;
        // Remember where we send: after a restart it goes on there without waiting.
        const std::string place = g_app.engine ? g_app.engine->sendPlace() : std::string();
        if (g_app.set.tx.on && !place.empty() && place != g_app.set.tx.lastUsed && msNow() >= again) {
            Settings k = g_app.set;
            k.tx.lastUsed = place;
            if (!g_app.update(k, true)) again = msNow() + 60000;
        }
    }
    followNetwork();
    tick();
}

// The guard: starts the actual program and starts it again if it crashes.
static int guard(const wchar_t* line) {
    for (;;) {
        std::wstring c = L"\"" + g_app.exe + L"\" --work " + line;
        STARTUPINFOW s{sizeof s};
        PROCESS_INFORMATION p{};
        if (!CreateProcessW(nullptr, c.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &s, &p))
            return 1;
        AllowSetForegroundWindow(p.dwProcessId);
        WaitForSingleObject(p.hProcess, INFINITE);
        DWORD e = 0;
        GetExitCodeProcess(p.hProcess, &e);
        CloseHandle(p.hProcess);
        CloseHandle(p.hThread);
        if (e == 0) return 0;
        note(format(tr(L"Ended unexpectedly (0x%08X), starting again"), e));
        line = L"--hidden";
        Sleep(1000);
    }
}

static int run(HINSTANCE h, const wchar_t* line) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    App& a = g_app;
    a.instance = h;
    a.exe = p;
    a.folder = a.exe.substr(0, a.exe.find_last_of(L'\\') + 1);
    a.test = !envText(L"TONEWIRE_NAME").empty();
    CreateDirectoryW(settingsFolder().c_str(), nullptr);
    const bool hidden = wcsstr(line, L"--hidden") != nullptr, work = wcsstr(line, L"--work") != nullptr;
    if (!work) {
        if (HWND w = FindWindowW(windowClass().c_str(), nullptr)) {
            if (!hidden) {
                DWORD id;
                GetWindowThreadProcessId(w, &id);
                AllowSetForegroundWindow(id);
                PostMessageW(w, WM_SHOW, 0, 0);
            }
            return 0;
        }
        return guard(line);
    }
    HANDLE once = CreateMutexW(nullptr, TRUE, (L"Local\\" + windowClass() + L".once").c_str());
    if (!once || GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    PROCESS_POWER_THROTTLING_STATE ps{
        PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &ps, sizeof ps);
    // A backup or virus scanner may hold the file for a moment: wait instead of starting with nothing.
    for (int i = 0; !a.set.load(settingsFile()) && changedAt(settingsFile()) && i < 100; ++i) Sleep(100);
    g_stamp = changedAt(settingsFile());
    if (a.set.tx.base.empty()) a.set.tx.base = randomTxBase();
    if (!a.set.tx.session) {
        a.set.tx.session = randomSession();
        if (a.set.ready && a.set.save(settingsFile())) g_stamp = changedAt(settingsFile());
    }
    a.engine = std::make_unique<Engine>();
    if (!a.engine->start(a.set)) {
        a.engine.reset();
        a.failed = tr(L"Windows does not release the shared memory. Restart the PC.");
    }
    a.checkAdapter();
    if (!createWindow()) return 1;
    if (!a.test)
        RegisterApplicationRestart(L"--hidden", RESTART_NO_CRASH | RESTART_NO_HANG | RESTART_NO_REBOOT);
    note(format(tr(L"Started. Channels: %d, streams: %zu, sending: %ls"), a.set.channels, a.set.rx.size(),
                a.set.tx.on ? tr(L"on") : tr(L"off")));
    trayIcon(true);
    SetTimer(a.window, 1, 200, timer);
    tick();
    if (!hidden || !a.set.ready) showWindow();
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (dialogMessage(&m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    a.engine.reset();
    note(tr(L"Ended"));
    return 0;
}

}  // namespace tw

int WINAPI wWinMain(HINSTANCE h, HINSTANCE, LPWSTR line, int) { return tw::run(h, line); }
