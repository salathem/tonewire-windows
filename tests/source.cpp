// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Test sender: makes the AES67 stream of a mixing console, with tighter timing than a script could.
// By default it stays inside this computer (127.0.0.1, TTL 0).
// Only for your own test network. Never next to a real console or a live event.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <timeapi.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "../core/shared.h"
#pragma comment(lib, "ws2_32")
#pragma comment(lib, "advapi32")
#pragma comment(lib, "winmm")

static const char* opt(int c, char** v, const char* n, const char* fallback) {
    for (int i = 1; i + 1 < c; ++i)
        if (!strcmp(v[i], n)) return v[i + 1];
    return fallback;
}

static bool has(int c, char** v, const char* n) {
    for (int i = 1; i < c; ++i)
        if (!strcmp(v[i], n)) return true;
    return false;
}

static volatile bool g_stop = false;

static BOOL WINAPI onKey(DWORD) {
    g_stop = true;
    return TRUE;
}

static int g_ptpPort = 319;
static bool g_twoStep = false;

// PTP master (PTPv2, domain 0, one- or two-step). For a test setup only: on a live network a PC must never be
// the clock.
static void ptpMaster(in_addr ia, DWORD ttl, LONGLONG q0, LONGLONG freq, uint64_t base, double ppm) {
    static const uint8_t ID[8] = {0x00, 0x50, 0xc2, 0xff, 0xfe, 0x00, 0x00, 0x01};  // made-up identity
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (char*)&ia, sizeof ia);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (char*)&ttl, sizeof ttl);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    inet_pton(AF_INET, "224.0.1.129", &to.sin_addr);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    auto header = [&](uint8_t* p, uint8_t type, uint16_t len, uint16_t seq, uint8_t control,
                      int8_t interval) {
        memset(p, 0, 64);
        p[0] = type;
        p[1] = 2;
        p[2] = len >> 8;
        p[3] = (uint8_t)len;
        memcpy(p + 20, ID, 8);
        p[29] = 1;
        p[30] = seq >> 8;
        p[31] = (uint8_t)seq;
        p[32] = control;
        p[33] = (uint8_t)interval;
    };
    uint8_t p[64];
    for (uint32_t n = 0; !g_stop; ++n) {
        if (n % 8 == 0) {
            header(p, 0xB, 64, (uint16_t)(n / 8), 5, 0);
            p[7] = 0x3C;
            p[45] = 37;
            p[47] = 128;
            p[48] = 248;
            p[49] = 0xFE;
            p[50] = p[51] = 0xFF;
            p[52] = 128;
            memcpy(p + 53, ID, 8);
            p[63] = 0xA0;
            to.sin_port = htons((u_short)(g_ptpPort + 1));
            sendto(s, (char*)p, 64, 0, (sockaddr*)&to, sizeof to);
        }
        header(p, 0x0, 44, (uint16_t)n, 0, -3);
        to.sin_port = htons((u_short)g_ptpPort);
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        const double t = double(q.QuadPart - q0) / freq * (1 + ppm / 1e6);
        const uint64_t sec = base + (uint64_t)t;
        const uint32_t ns = (uint32_t)((t - floor(t)) * 1e9);
        for (int i = 0; i < 6; ++i) p[34 + i] = uint8_t(sec >> (40 - 8 * i));
        for (int i = 0; i < 4; ++i) p[40 + i] = uint8_t(ns >> (24 - 8 * i));
        if (g_twoStep) {  // Sync without the precise time, which follows in the Follow_Up
            uint8_t precise[10];
            memcpy(precise, p + 34, 10);
            memset(p + 34, 0, 10);
            p[6] = 2;
            sendto(s, (char*)p, 44, 0, (sockaddr*)&to, sizeof to);
            header(p, 0x8, 44, (uint16_t)n, 2, -3);
            memcpy(p + 34, precise, 10);
            to.sin_port = htons((u_short)(g_ptpPort + 1));
        }
        sendto(s, (char*)p, 44, 0, (sockaddr*)&to, sizeof to);
        Sleep(125);
    }
    closesocket(s);
}

int main(int c, char** v) {
    if (has(c, v, "--help")) {
        puts("source [--iface 127.0.0.1] [--group 239.77.0.1] [--port 5004] [--pt 99] [--channels 2]\n"
             "       [--seconds 0] [--ppm 0] [--loss %] [--reorder %] [--level -20] [--silence] [--pattern]\n"
             "       [--ptp] (PTP master, test setups only) [--ptp-port 319] [--ptp-two-step] [--offset "
             "SAMPLES]\n"
             "       [--pause AT:DURATION] (stream gone from second AT for DURATION) [--restart] (new SSRC "
             "afterwards)\n"
             "       [--same-ssrc] (with --restart: only the time jumps)  [--timestamp n] (first timestamp)\n"
             "       [--group2 ADDRESS] (second stream on the same clock, channel numbers go on)\n"
             "       [--stall AT:DURATION] (stream stalls, then the backlog comes in a burst) [--seed 1]\n"
             "       [--trace file] (one line per packet: delay in ms, -1 = lost)\n"
             "--delay at:duration:ms  congestion: from that second all is ms late, then the rest arrives at "
             "once\n"
             "--trickle at:duration:n  congestion, then the rest trickles in at n packets per ms\n"
             "--querier s: acts as a switch without IGMP querier: nothing arrives s seconds after each join "
             "of the receiver\n"
             "--latency at:ms: changes the latency while running\n"
             "--break-clock: leaves the clock as if the receiver was killed while writing it (does only "
             "that, then exits)\n"
             "--streams n: n streams on consecutive addresses   --first-channel n   --code: every channel "
             "its own value\n"
             "--mute at:ms: silence in the middle of the sound, with every packet there\n"
             "--l16: 16 bit   --constant: a constant value, to find clicks\n"
             "--pattern: right carries a counter, left a fixed calculation from it (for a bit-exact check)");
        return 0;
    }
    if (has(c, v, "--break-clock")) {
        tw::SharedMemory m;
        if (!m.open()) return 1;
        if (!(m->clockSeq & 1)) ++m->clockSeq;
        Sleep(3000);
        return 0;
    }
    const double querier = atof(opt(c, v, "--querier", "0"));
    double latencyAt = -1, latencyMs = 0;
    sscanf_s(opt(c, v, "--latency", "-1:0"), "%lf:%lf", &latencyAt, &latencyMs);
    const bool constant = has(c, v, "--constant");
    tw::SharedMemory shm;
    if ((querier > 0 || latencyAt >= 0) && !shm.open()) return 1;
    uint64_t joins = 0;
    double openUntil = 0;
    const std::string iface = opt(c, v, "--iface", "127.0.0.1");
    const std::string group = opt(c, v, "--group", "239.77.0.1");
    const int port = atoi(opt(c, v, "--port", "5004")), pt = atoi(opt(c, v, "--pt", "99"));
    const int channels = atoi(opt(c, v, "--channels", "2"));
    const double seconds = atof(opt(c, v, "--seconds", "0")), ppm = atof(opt(c, v, "--ppm", "0"));
    const double loss = atof(opt(c, v, "--loss", "0")), reorder = atof(opt(c, v, "--reorder", "0"));
    const double level = atof(opt(c, v, "--level", "-20"));
    const bool silence = has(c, v, "--silence"), pattern = has(c, v, "--pattern"),
               restart = has(c, v, "--restart");
    double pauseAt = -1, pauseFor = 0, stallAt = -1, stallFor = 0;
    sscanf_s(opt(c, v, "--pause", "-1:0"), "%lf:%lf", &pauseAt, &pauseFor);
    sscanf_s(opt(c, v, "--stall", "-1:0"), "%lf:%lf", &stallAt, &stallFor);
    std::vector<float>
        trace;  // --trace file: per line the delay of one packet in ms, -1 = lost (recorded on a real cable)
    if (const char* d = opt(c, v, "--trace", nullptr))
        if (FILE* h = fopen(d, "r")) {
            float x;
            while (fscanf(h, "%f", &x) == 1) trace.push_back(x);
            fclose(h);
            printf("trace: %zu packets\n", trace.size());
        }
    double delayAt = -1, delayFor = 0, delayMs = 0;
    sscanf_s(opt(c, v, "--delay", "-1:0:0"), "%lf:%lf:%lf", &delayAt, &delayFor, &delayMs);
    double trickleAt = -1, trickleFor = 0, trickleRate = 1;
    sscanf_s(opt(c, v, "--trickle", "-1:0:1"), "%lf:%lf:%lf", &trickleAt, &trickleFor,
             &trickleRate);  // congestion at:duration, then the rest at this many packets per ms
    std::mt19937 rng((unsigned)atoi(opt(c, v, "--seed", "1")));
    std::uniform_real_distribution<double> percent(0, 100);

    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    in_addr ia{};
    inet_pton(AF_INET, iface.c_str(), &ia);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (char*)&ia, sizeof ia);
    DWORD ttl = iface == "127.0.0.1" ? 0 : 1;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (char*)&ttl, sizeof ttl);
    if (ttl)
        printf("WARNING: sending into the real network over %s. Only for your own test network.\nNever next "
               "to a real console or a live event.\n",
               iface.c_str());
    sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_port = htons((u_short)port);
    inet_pton(AF_INET, group.c_str(), &dest.sin_addr);
    SetConsoleCtrlHandler(onKey, TRUE);

    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(),
                      THREAD_PRIORITY_TIME_CRITICAL);  // no MMCSS, it slows down the PC's network receive
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
    LARGE_INTEGER f, q0, q;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&q0);
    auto elapsed = [&] {
        QueryPerformanceCounter(&q);
        return double(q.QuadPart - q0.QuadPart) / f.QuadPart;
    };

    uint16_t seq = (uint16_t)rng();
    uint32_t ts0 = rng(), ssrc = rng();
    if (const char* first = opt(c, v, "--timestamp", nullptr)) ts0 = (uint32_t)strtoul(first, nullptr, 10);
    g_ptpPort = atoi(opt(c, v, "--ptp-port", "319"));
    g_twoStep = has(c, v, "--ptp-two-step");
    if (has(c, v, "--ptp")) {  // timestamps follow the PTP master's clock, except for --offset
        const uint64_t base = (uint64_t)time(nullptr) + 37;
        ts0 = (uint32_t)(base * 48000 + (int64_t)atoll(opt(c, v, "--offset", "0")));
        std::thread(ptpMaster, ia, ttl, q0.QuadPart, f.QuadPart, base, ppm).detach();
    }
    const double amp = silence ? 0 : pow(10, level / 20) * 8388607.0, pi2 = 6.283185307179586;
    sockaddr_in dest2 = dest;
    const char* group2 = opt(c, v, "--group2", nullptr);
    if (group2) inet_pton(AF_INET, group2, &dest2.sin_addr);
    const int firstChannel = atoi(opt(c, v, "--first-channel", "0"));
    const int streams = atoi(opt(c, v, "--streams", "1"));
    const bool code = has(c, v, "--code"), l16 = has(c, v, "--l16");
    const int width = l16 ? 2 : 3;
    std::vector<sockaddr_in> dests((size_t)streams, dest);
    for (int i = 0; i < streams; ++i)
        dests[(size_t)i].sin_addr.s_addr = htonl(ntohl(dest.sin_addr.s_addr) + (uint32_t)i);
    std::vector<uint8_t> packet(12 + 48 * width * channels), held, second;
    printf("sending to %s:%d, payload type %d, %d channels%s%s, %.1f ppm, %.2f %% loss\n", group.c_str(),
           port, pt, channels, pattern ? ", pattern" : "", silence ? ", SILENCE" : "", ppm, loss);
    fflush(stdout);
    int64_t n = 0, sent = 0, dropped = 0, errors = 0;
    double muteAt = -1, muteMs = 0;
    sscanf_s(opt(c, v, "--mute", "-1:0"), "%lf:%lf", &muteAt, &muteMs);
    double late = 0;
    bool inPause = false;
    const double period = 0.001 / (1 + ppm / 1e6);
    while (!g_stop && (seconds <= 0 || n * period < seconds)) {
        double nominal = n * period;
        double due = nominal;
        if (stallAt >= 0 && nominal >= stallAt && nominal < stallAt + stallFor)
            due = stallAt + stallFor;  // stall: everything comes at once afterwards
        if (delayAt >= 0 && nominal >= delayAt && nominal < delayAt + delayFor)
            due = nominal + delayMs / 1000;  // congestion: for a while everything is equally late
        if (trickleAt >= 0 && nominal >= trickleAt)
            due = std::max(nominal, trickleAt + trickleFor + (nominal - trickleAt) / trickleRate);
        const float tr = n < (int64_t)trace.size() ? trace[(size_t)n] : 0;
        if (tr > 0) due = nominal + tr / 1000;
        double rest = due - elapsed();
        if (rest > 0) {
            LARGE_INTEGER d;
            d.QuadPart = -(LONGLONG)(rest * 1e7);
            if (d.QuadPart < 0) {
                SetWaitableTimer(timer, &d, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, 100);
            }
            continue;
        }
        if (n > 100 && due == nominal && -rest > late) late = -rest;
        bool pause = pauseAt >= 0 && nominal >= pauseAt && nominal < pauseAt + pauseFor;
        if (querier > 0) {
            const uint64_t b = shm->rx[0].joins;
            if (b != joins) {
                joins = b;
                openUntil = nominal + querier;
            }
            if (nominal > openUntil) pause = true;
        }
        if (latencyAt >= 0 && nominal >= latencyAt) {
            latencyAt = -1;
            shm->buffer = (uint32_t)(latencyMs * 48);
        }
        if (inPause && !pause && restart) {
            if (!has(c, v, "--same-ssrc")) ssrc = rng();
            ts0 = rng();
            seq = (uint16_t)rng();
        }
        inPause = pause;
        const uint32_t ts = ts0 + (uint32_t)(n * 48);
        uint8_t* p = packet.data();
        p[0] = 0x80;
        p[1] = (uint8_t)pt;
        p[2] = seq >> 8;
        p[3] = (uint8_t)seq;
        for (int i = 0; i < 4; ++i) {
            p[4 + i] = uint8_t(ts >> (24 - 8 * i));
            p[8 + i] = uint8_t(ssrc >> (24 - 8 * i));
        }
        auto fill = [&](uint8_t* d, int from) {
            for (int i = 0; i < 48; ++i) {
                const int64_t k = n * 48 + i;
                for (int ch = from; ch < from + channels; ++ch) {
                    int32_t x;
                    if (code)
                        x = ch % channels ? (int32_t)((((uint32_t)(k & 0xFFFFFF) * 2654435761u) ^
                                                       ((uint32_t)(ch + firstChannel) * 0x9E3779B1u)) &
                                                      0xFFFFFF00u) >>
                                                8
                                          : (int32_t)(k & 0xFFFFFF);
                    else if (pattern)
                        x = ch & 1 ? int32_t(k & 0xFFFFFF) : int32_t((uint32_t(k) * 2654435761u) >> 8);
                    else if (constant)
                        x = (int32_t)amp;
                    else
                        x = (int32_t)lrint(
                            amp * sin(pi2 * fmod((440.0 + 114.0 * ch) * (double)(k % 48000) / 48000.0, 1.0)));
                    *d++ = uint8_t(x >> 16);
                    *d++ = uint8_t(x >> 8);
                    if (!l16) *d++ = uint8_t(x);
                }
            }
        };
        fill(p + 12, 0);
        if (muteAt >= 0 && nominal >= muteAt && nominal < muteAt + muteMs / 1000)
            std::fill(packet.begin() + 12, packet.end(), (uint8_t)0);
        if (group2) {
            second = packet;
            second[11] ^= 1;
            fill(second.data() + 12, channels);
        }
        auto emit = [&](const std::vector<uint8_t>& b) {
            if (sendto(s, (const char*)b.data(), (int)b.size(), 0, (sockaddr*)&dest, sizeof dest) < 0)
                ++errors;
            else
                ++sent;
        };
        if (group2 && !pause &&
            sendto(s, (const char*)second.data(), (int)second.size(), 0, (sockaddr*)&dest2, sizeof dest2) < 0)
            ++errors;
        if (!pause) {
            if (tr < 0 || percent(rng) < loss)
                ++dropped;
            else if (held.empty() && percent(rng) < reorder)
                held = packet;
            else {
                emit(packet);
                if (!held.empty()) {
                    emit(held);
                    held.clear();
                }
            }
        }
        for (int i = 1; i < streams && !pause; ++i) {
            second = packet;
            second[11] ^= (uint8_t)i;
            fill(second.data() + 12, channels * i);
            if (sendto(s, (const char*)second.data(), (int)second.size(), 0, (sockaddr*)&dests[(size_t)i],
                       sizeof dest) < 0)
                ++errors;
        }
        ++seq;
        ++n;
    }
    printf("done: %lld packets sent, %lld dropped on purpose, %lld send errors, at most %.1f ms late\n",
           (long long)sent, (long long)dropped, (long long)errors, late * 1000);
    return errors ? 1 : 0;
}
