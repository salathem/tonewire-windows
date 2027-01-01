// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// The engine without a window, for tests and for having a look.
//   tonewire_console [--seconds n] [--every s]   settings from TONEWIRE_DIR (or the user's), read again when
//   the file changes tonewire_console --look                      one line about the running app
#include <winsock2.h>
#include <ws2tcpip.h>
#include "../app/windows.h"
#include "../net/engine.h"
#include "../net/follow.h"
#include <cstdio>
#include <cstdlib>
using namespace tw;

static volatile bool g_quit = false;

static BOOL WINAPI onKey(DWORD) {
    g_quit = true;
    return TRUE;
}

static double db(int v) { return v ? 20 * std::log10(v / 8388608.0) : -144; }

static const char* rxText(uint32_t state) {
    const char* t[] = {"Starting", "No packets", "Wrong format", "Silent", "Playing"};
    return state < 5 ? t[state] : "?";
}

static const char* netText(uint32_t state) {
    const char* t[] = {"starting", "no adapter", "no address", "port busy", "join failed", "ok"};
    return state < 6 ? t[state] : "?";
}

static const char* txText(uint32_t state) {
    const char* t[] = {"off",           "no adapter",        "wifi",      "checking",
                       "address taken", "waiting for clock", "own clock", "in sync",
                       "recognizing",   "new network",       "not here"};
    return state < 11 ? t[state] : "?";
}

static void line(const Shared* s, int i) {
    const RxSlot& r = s->rx[i];
    SYSTEMTIME t;
    GetLocalTime(&t);
    const uint32_t a = r.sender;
    const int64_t ms = msNow();
    printf("%02d:%02d:%02d #%d %s | %.1f %.1f dBFS | packets %llu lost %llu late %llu double %llu foreign "
           "%llu wrong %llu dropouts %llu starts %llu joins %llu revived %llu shifts %llu",
           t.wHour, t.wMinute, t.wSecond, i + 1,
           ms - s->heartbeat < 2000 ? rxText(r.state) : "App is not running", db(r.peak[0]), db(r.peak[1]),
           r.packets.load(), r.lost.load(), r.late.load(), r.duplicate.load(), r.foreign.load(),
           r.wrong.load(), r.dropouts.load(), r.starts.load(), r.joins.load(), r.revived.load(),
           r.shifts.load());
    printf(" | latency %.0f ms, least reserve %.1f ms", bufferOf(r) / 48.0, r.leastUs / 1000.0);
    printf(" | type %u from %u.%u.%u.%u in %u-%u | margin %.1f ms, clock %+.1f ppm, net %s %u, follows %s",
           r.payloadType.load(), a & 255, a >> 8 & 255, a >> 16 & 255, a >> 24, r.first + 1,
           r.first + r.channels, r.marginUs / 1000.0, s->ppm100 / 100.0, netText(s->netState),
           s->netError.load(),
           s->clockSource == CLOCK_PTP      ? "PTP"
           : s->clockSource == CLOCK_STREAM ? "stream"
                                            : "PC");
    for (auto& h : s->client)
        if (h.pid && ms - h.seen < 2000)
            printf(" | client %s: %llu calls, %llu empty ms", h.name, h.calls.load(), h.emptyBlocks.load());
    if (s->txStreams)
        printf(" | send %s: %llu packets, errors %llu, gaps %llu ms, jumps %llu, foreign %08x",
               txText(s->txState), s->txPackets.load(), s->txErrors.load(), s->txEmpty.load(),
               s->txJumps.load(), s->txForeign.load());
    printf("\n");
    fflush(stdout);
}

static uint64_t changedAt(const std::wstring& f) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    return GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &d)
               ? (uint64_t)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime
               : 0;
}

int main(int c, char** v) {
    auto opt = [&](const char* n, double d) {
        for (int i = 1; i + 1 < c; ++i)
            if (!strcmp(v[i], n)) return atof(v[i + 1]);
        return d;
    };
    if (c > 1 && !strcmp(v[1], "--look")) {
        SharedMemory m;
        if (!m.open()) return 1;
        for (int i = 0; i < kMaxRx; ++i)
            if (!i || m->rx[i].channels) line(m.get(), i);
        return 0;
    }
    const std::wstring file = settingsFile();
    Settings set;
    set.load(file);
    uint64_t stamp = changedAt(file);
    Engine e;
    if (!e.start(set)) {
        puts("no shared memory");
        return 1;
    }
    WindowsSound windows;
    windows.take(set.tx.on ? set.tx.windows : L"");
    int sound = 0, port = 0;
    SetConsoleCtrlHandler(onKey, TRUE);
    const double seconds = opt("--seconds", 0), every = opt("--every", 0);
    const ULONGLONG t0 = GetTickCount64();
    double next = every;
    uint32_t was[kMaxRx];
    for (auto& x : was) x = 99;
    uint32_t tx = 0;
    uint64_t network = 0;
    std::string sdp;
    Follower follower;
    int64_t looked = 0;
    while (!g_quit && (seconds <= 0 || GetTickCount64() - t0 < seconds * 1000)) {
        Sleep(20);
        Shared* s = e.shared();
        const double now = (GetTickCount64() - t0) / 1000.0;
        for (int i = 0; i < kMaxRx; ++i) {
            const uint32_t state = s->rx[i].channels ? s->rx[i].state.load() : 99;
            if (state != was[i]) {
                was[i] = state;
                if (state != 99) {
                    printf("[%.1f s] ", now);
                    line(s, i);
                }
            }
        }
        if (const Here h = e.here(); h.net.id != network) {
            network = h.net.id;
            printf("[%.1f s] network: %016llx %s %s\n", now, (unsigned long long)network,
                   h.net.range.c_str(), h.net.router ? "router" : "no router");
            fflush(stdout);
        }
        for (int i = 0; i < kMaxRx; ++i)
            if (const auto h = e.takeHole(i); h.count) {
                printf("[%.1f s] #%d broke off %llu times, at most %u ms\n", now, i + 1, h.count, h.longest);
                fflush(stdout);
            }
        if (s->txState != tx) {
            tx = s->txState;
            printf("[%.1f s] sending: %s\n", now, txText(tx));
            fflush(stdout);
        }
        if (const std::string d = e.description(0); d != sdp) {
            sdp = d;
            printf("[%.1f s] description:\n%s", now, d.c_str());
            fflush(stdout);
        }
        if (windows.state() != sound) {
            sound = windows.state();
            printf("[%.1f s] sound of Windows: %s (0x%08lx)\n", now,
                   std::vector<const char*>{"off", "starting", "runs", "gone", "failed"}[(size_t)sound],
                   (unsigned long)windows.why());
            fflush(stdout);
        }
        if (windows.port() != port) {
            port = windows.port();
            printf("[%.1f s] own output: port %d\n", now, port);
            fflush(stdout);
        }
        if (every > 0 && now >= next) {
            next += every;
            if (!set.tx.windows.empty()) {
                const auto q = windows.counts();
                printf("[%.1f s] sound of Windows: %llu packets, %llu jumps, %+.1f ppm, %.1f ms ahead, "
                       "at most %.1f ms late\n",
                       now, q.packets, q.jumps, q.ppm, q.ahead, q.late);
            }
            for (int i = 0; i < kMaxRx; ++i)
                if (!i || s->rx[i].channels) line(s, i);
        }
        if (const int64_t ms = msNow(); ms - looked >= 1000) {
            looked = ms;
            std::vector<FollowEvent> events;
            if (follower.step(set, *s, e.browser().list(), ms, events)) e.apply(set);
            for (const auto& x : events) {
                printf("[%.1f s] %s: %s -> %s, %d channels\n", now,
                       std::vector<const char*>{"followed", "changed", "removed", "back",
                                                "not followed"}[(size_t)x.did],
                       x.was.group.c_str(), x.now.group.c_str(), x.now.channels);
                fflush(stdout);
            }
        }
        if (const uint64_t x = changedAt(file); x && x != stamp) {
            stamp = x;
            set.load(file);
            e.apply(set);
            windows.take(set.tx.on ? set.tx.windows : L"");
            printf("[%.1f s] settings read again, %zu streams\n", now, set.rx.size());
            fflush(stdout);
        }
    }
    FILETIME a, b, k, u;
    GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
    auto sec = [](FILETIME f) { return ((uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime) / 1e7; };
    printf("End: ");
    line(e.shared(), 0);
    printf("CPU %.1f %% of one core\n", (sec(k) + sec(u)) / ((GetTickCount64() - t0) / 1000.0) * 100);
    return 0;
}
