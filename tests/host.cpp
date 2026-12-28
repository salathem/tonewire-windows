// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// ASIO test program: loads an ASIO driver straight from the DLL (no installation), as a recording program
// would, and checks what arrives. Makes no sound.
//   host <dll> <{CLSID}> [--seconds 10] [--buffer 0] [--wav file] [--pattern] [--report 0]
#include <windows.h>
#include <objbase.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "cwASIO.h"
#pragma comment(lib, "ole32")
#pragma comment(lib, "user32")

static const char* opt(int c, char** v, const char* n, const char* s) {
    for (int i = 1; i + 1 < c; ++i)
        if (!strcmp(v[i], n)) return v[i + 1];
    return s;
}

static bool has(int c, char** v, const char* n) {
    for (int i = 1; i < c; ++i)
        if (!strcmp(v[i], n)) return true;
    return false;
}

static long g_n = 0;
static cwASIOBufferInfo g_b[4];
static long g_outs = 0;
static int g_outMode = 0;
static uint32_t g_outN = 0;
static double g_ph[2] = {0, 0};  // 1 pattern, 2 sine, 3 pass the input through

static void writeOutputs(long idx) {
    for (long i = 0; i < g_n; ++i) {
        int32_t a = 0, b = 0;
        if (g_outMode == 1) {
            b = (int32_t)(g_outN << 8);
            a = (int32_t)((g_outN * 2654435761u) & 0xFFFFFF00u);
            ++g_outN;
        } else if (g_outMode == 2) {
            a = (int32_t)(sin(g_ph[0]) * 214748364.0);
            b = (int32_t)(sin(g_ph[1]) * 214748364.0);
            g_ph[0] += 6.283185307179586 * 440 / 48000;
            g_ph[1] += 6.283185307179586 * 554 / 48000;
            if (g_ph[0] > 6.283185307179586) g_ph[0] -= 6.283185307179586;
            if (g_ph[1] > 6.283185307179586) g_ph[1] -= 6.283185307179586;
        } else if (g_outMode == 3) {
            a = ((int32_t*)g_b[0].buffers[idx])[i];
            b = ((int32_t*)g_b[1].buffers[idx])[i];
        }
        ((int32_t*)g_b[2].buffers[idx])[i] = a;
        if (g_outs > 1) ((int32_t*)g_b[3].buffers[idx])[i] = b;
    }
}

static cwASIOChannelInfo g_info[2];
static bool g_pattern = false;
static LONGLONG g_freq, g_t0 = 0, g_tl = 0;
static volatile LONGLONG g_calls = 0;
static double g_maxInterval = 0, g_minInterval = 1e9;
static std::vector<int32_t> g_audio;
static size_t g_pos = 0;
static int g_peak[2] = {0, 0};
static int64_t g_zero = 0, g_gaps = 0, g_gapFrames = 0, g_wrong = 0, g_good = 0, g_last = -1, g_since = 0,
               g_candidate = -1, g_run = 0;
static long g_rateCalls = 0, g_msgCalls = 0;
static double g_rateValue = 0;
static bool g_ti = false;

static int32_t sample(const void* p, long type, long i) {
    const uint32_t x = ((const uint32_t*)p)[i];
    switch (type) {
    case ASIOSTInt32LSB: return (int32_t)x;
    case ASIOSTInt32MSB: return (int32_t)_byteswap_ulong(x);  // as a real program reads it
    case ASIOSTFloat32LSB: {
        float f = ((const float*)p)[i];
        return (int32_t)(f * 2147483520.0f);
    }
    default: return 0;
    }
}

static int g_hang = 0;
static double g_freezeAt = -1, g_freezeMs = 0;
static HANDLE g_entered = nullptr;
static cwASIODriver* g_d = nullptr;
static bool g_maxStepOn = false;
static int32_t g_prev = 0;
static double g_maxStep = 0;

static void block(long idx) {
    if (g_hang && g_calls == 5) {
        ++g_calls;
        if (g_hang == 2) g_d->lpVtbl->stop(g_d);
        SetEvent(g_entered);
        Sleep(g_hang == 1 ? 6000 : g_hang == 2 ? 500 : 3500);
        return;
    }
    if (g_freezeAt >= 0 && g_t0 && (g_tl - g_t0) / (double)g_freq > g_freezeAt) {
        g_freezeAt = -1;
        Sleep((DWORD)g_freezeMs);
    }
    if (g_outMode) writeOutputs(idx);
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    if (!g_t0)
        g_t0 = q.QuadPart;
    else {
        double ms = (q.QuadPart - g_tl) * 1000.0 / g_freq;
        if (ms > g_maxInterval) g_maxInterval = ms;
        if (ms < g_minInterval) g_minInterval = ms;
    }
    g_tl = q.QuadPart;
    ++g_calls;
    for (long i = 0; i < g_n; ++i) {
        const int32_t a = sample(g_b[0].buffers[idx], g_info[0].type, i),
                      b = sample(g_b[1].buffers[idx], g_info[1].type, i);
        const int sa = abs(a >> 8), sb = abs(b >> 8);
        if (sa > g_peak[0]) g_peak[0] = sa;
        if (sb > g_peak[1]) g_peak[1] = sb;
        if (!a && !b) ++g_zero;
        if (g_maxStepOn) {
            const double s = fabs((double)a - g_prev);
            if (s > g_maxStep) g_maxStep = s;
            g_prev = a;
        }
        if (g_pos + 1 < g_audio.size()) {
            g_audio[g_pos++] = a;
            g_audio[g_pos++] = b;
        }
        if (g_pattern) {
            const uint32_t cnt = ((uint32_t)b + 128u) >> 8,
                           calc = ((uint32_t)a + 128u) >> 8;  // counter (24 bit), calculation
            // The calculation on the left uses 32 bits of the counter; only the low 24 are known, so try all
            // high bits
            bool fits = false;
            for (uint32_t h = 0; h < 256 && !fits; ++h)
                fits = (((cnt | (h << 24)) * 2654435761u) >> 8) == (calc & 0xFFFFFF);
            // Position = counter minus our own sample number. A new position counts only after 64 samples in
            // a row: inside a crossfade (48 samples) the pattern fits by chance, because both sides get
            // quieter alike.
            const int64_t n = (g_calls - 1) * g_n + i;
            const int64_t pos = (int64_t)(uint32_t)((cnt - (uint32_t)n) & 0xFFFFFF);
            if (fits && (a || b) && pos == g_last) {
                ++g_good;
                if (g_since) {
                    ++g_gaps;
                    g_gapFrames += g_since;
                    g_since = 0;
                }
                g_candidate = -1;
            } else {
                if (g_last >= 0) ++g_since;
                if (!fits || !(a || b))
                    g_candidate = -1;
                else if (pos != g_candidate) {
                    g_candidate = pos;
                    g_run = 1;
                } else if (++g_run >= 64) {
                    if (g_last >= 0 && ++g_wrong <= 5)
                        printf("  wrong position from sample %lld: shifted by %lld samples, after %lld "
                               "samples of gap or crossfade\n",
                               n - 63, ((pos - g_last + 0x800000) & 0xFFFFFF) - 0x800000, g_since - 64);
                    g_last = pos;
                    g_since = 0;
                    g_candidate = -1;
                    g_good += 64;
                }
            }
        }
    }
}

static void bufferSwitch(long i, cwASIOBool) { block(i); }

static void rate(cwASIOSampleRate r) {
    ++g_rateCalls;
    g_rateValue = r;
}

static long message(long sel, long val, void*, double*) {
    ++g_msgCalls;
    if (sel == kAsioSelectorSupported)
        return val == kAsioEngineVersion || val == kAsioSupportsTimeInfo || val == kAsioResetRequest;
    if (sel == kAsioEngineVersion) return 2;
    if (sel == kAsioSupportsTimeInfo) return g_ti ? 1 : 0;
    return 0;
}

static cwASIOTime* timeInfo(cwASIOTime* t, long i, cwASIOBool) {
    block(i);
    return t;
}

static double db(int s) { return s ? 20 * log10(s / 8388608.0) : -999; }

int main(int c, char** v) {
    if (c < 3) {
        puts("host <dll> <{CLSID}> [--seconds 10] [--buffer 0] [--wav file] [--pattern] [--time-info] "
             "[--report s]");
        return 2;
    }
    const double seconds = atof(opt(c, v, "--seconds", "10")), report = atof(opt(c, v, "--report", "0"));
    const char* wav = opt(c, v, "--wav", nullptr);
    g_pattern = has(c, v, "--pattern");
    g_outMode = has(c, v, "--out-pattern")   ? 1
                : has(c, v, "--out-sine")    ? 2
                : has(c, v, "--passthrough") ? 3
                                             : 0;
    g_ti = has(c, v, "--time-info");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    char full[MAX_PATH] = "";
    GetFullPathNameA(v[1], MAX_PATH, full,
                     nullptr);  // Windows also always loads registered drivers with the full path
    HMODULE m = LoadLibraryExA(full, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) {
        printf("DLL does not load: error %lu\n", GetLastError());
        return 2;
    }
    wchar_t ws[64];
    MultiByteToWideChar(CP_UTF8, 0, v[2], -1, ws, 64);
    CLSID id;
    if (CLSIDFromString(ws, &id)) {
        puts("invalid CLSID");
        return 2;
    }
    auto get = (HRESULT(__stdcall*)(REFCLSID, REFIID, void**))GetProcAddress(m, "DllGetClassObject");
    IClassFactory* factory = nullptr;
    HRESULT hr = get ? get(id, IID_IClassFactory, (void**)&factory) : E_FAIL;
    cwASIODriver* d = nullptr;
    if (!hr) hr = factory->CreateInstance(nullptr, id, (void**)&d);
    if (hr || !d) {
        printf("cannot create the driver: 0x%08lx\n", hr);
        return 2;
    }
    char text[256] = "";
    const auto* T = d->lpVtbl;
    if (T->init(d, GetDesktopWindow()) != ASIOTrue) {
        T->getErrorMessage(d, text);
        printf("init refused: %s\n", text);
        T->release(d);
        return 3;
    }
    T->getDriverName(d, text);
    long in = 0, out = 0;
    T->getChannels(d, &in, &out);
    long mi = 0, ma = 0, pr = 0, gr = 0;
    T->getBufferSize(d, &mi, &ma, &pr, &gr);
    double r = 0;
    T->getSampleRate(d, &r);
    g_n = atol(opt(c, v, "--buffer", "0"));
    if (!g_n) g_n = pr;
    for (long i = 0; i < 2; ++i) {
        g_b[i] = {ASIOTrue, i, {nullptr, nullptr}};
        g_info[i] = {};
        g_info[i].channel = i;
        g_info[i].isInput = ASIOTrue;
        T->getChannelInfo(d, &g_info[i]);
    }
    printf("Driver \"%s\": %ld inputs, %ld outputs, %.0f Hz, buffer %ld..%ld (preferred %ld), channel 1 "
           "\"%s\" sample type %ld%s\n",
           text, in, out, r, mi, ma, pr, g_info[0].name, g_info[0].type,
           g_info[0].type == ASIOSTInt32LSB   ? " (Int32LSB, correct)"
           : g_info[0].type == ASIOSTInt32MSB ? " (Int32MSB: bytes the wrong way round!)"
                                              : "");
    cwASIOCallbacks cb{};
    cb.bufferSwitch = bufferSwitch;
    cb.sampleRateDidChange = rate;
    cb.asioMessage = message;
    cb.bufferSwitchTimeInfo = timeInfo;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g_freq = f.QuadPart;
    if (wav) g_audio.assign((size_t)((seconds + 1) * 48000) * 2, 0);
    if (g_outMode && !out) {
        puts("no outputs: sending is off in the settings");
        return 3;
    }
    g_outs = g_outMode ? (out > 1 ? 2 : 1) : 0;
    for (long i = 0; i < g_outs; ++i) g_b[2 + i] = {ASIOFalse, i, {nullptr, nullptr}};
    long e = T->createBuffers(d, g_b, 2 + g_outs, g_n, &cb);
    if (e) {
        T->getErrorMessage(d, text);
        printf("createBuffers error %ld %s\n", e, text);
        return 3;
    }
    long li = 0, lo = 0;
    T->getLatencies(d, &li, &lo);
    if (g_outs) printf("sending on %ld outputs, output latency reported by the driver %ld\n", g_outs, lo);
    // --hang 1: the callback hangs 6 s, meanwhile stop and release. 2: stop from the callback, release from
    // outside. 3: hangs 3.5 s, meanwhile stop and start again.
    g_hang = atoi(opt(c, v, "--hang", "0"));
    g_maxStepOn = has(c, v, "--max-step");
    sscanf_s(opt(c, v, "--freeze", "-1:0"), "%lf:%lf", &g_freezeAt, &g_freezeMs);
    g_d = d;
    g_entered = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    e = T->start(d);
    if (e) {
        T->getErrorMessage(d, text);
        printf("start error %ld %s\n", e, text);
        return 3;
    }
    if (g_hang) {
        WaitForSingleObject(g_entered, 5000);
        g_hang = -g_hang;
        const ULONGLONG a = GetTickCount64();
        if (g_hang != -2) T->stop(d);
        if (g_hang == -3) {
            const long e2 = T->start(d);
            const LONGLONG r0 = g_calls;
            const ULONGLONG a2 = GetTickCount64();
            Sleep(3000);
            printf("restarted: %ld, %.1f calls per second (expected %.1f)\n", e2,
                   (g_calls - r0) * 1000.0 / (GetTickCount64() - a2), 48000.0 / g_n);
            T->stop(d);
            T->disposeBuffers(d);
            T->release(d);
            factory->Release();
            return 0;
        }
        const long e2 = T->disposeBuffers(d);
        T->release(d);
        const LONGLONG r0 = g_calls;
        printf("released after %llu ms, buffers gone: %ld\n", GetTickCount64() - a, e2);
        fflush(stdout);
        Sleep(5000);
        printf("then %lld calls, survived\n", g_calls - r0);
        return 0;
    }
    const ULONGLONG t0 = GetTickCount64();
    double next = report;
    while (GetTickCount64() - t0 < seconds * 1000) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
        MSG msg;
        while (PeekMessage(&msg, 0, 0, 0, PM_REMOVE)) DispatchMessage(&msg);
        const double now = (GetTickCount64() - t0) / 1000.0;
        static int64_t oldGaps = 0, oldWrong = 0;
        static double oldMax =
            0;  // every fault with its time of day, an interval only from twice the nominal one
        if (report > 0 && (g_gaps != oldGaps || g_wrong != oldWrong ||
                           (g_maxInterval > oldMax + 5 && g_maxInterval > 2000.0 * g_n / 48000))) {
            oldGaps = g_gaps;
            oldWrong = g_wrong;
            oldMax = g_maxInterval;
            SYSTEMTIME tod;
            GetLocalTime(&tod);
            printf("%02d:%02d:%02d fault: gaps %lld (%lld samples), wrong position %lld, largest interval "
                   "%.1f ms\n",
                   tod.wHour, tod.wMinute, tod.wSecond, g_gaps, g_gapFrames, g_wrong, g_maxInterval);
            fflush(stdout);
        }
        if (report > 0 && now >= next) {
            next += report;
            SYSTEMTIME tod;
            GetLocalTime(&tod);
            printf("%02d:%02d:%02d after %.0f s: good %lld, gaps %lld (%lld samples), wrong position %lld, "
                   "largest interval %.1f ms\n",
                   tod.wHour, tod.wMinute, tod.wSecond, now, g_good, g_gaps, g_gapFrames, g_wrong,
                   g_maxInterval);
            fflush(stdout);
        }
    }
    T->stop(d);
    const LONGLONG calls = g_calls;
    T->disposeBuffers(d);
    T->release(d);
    factory->Release();
    const double duration = g_t0 ? (g_tl - g_t0) / (double)g_freq : 0;
    printf("Calls: %lld of %ld samples, rate against PC clock %.2f Hz, interval %.2f to %.2f ms (target "
           "%.2f), driver latency %ld\n",
           calls, g_n, duration > 0 ? (calls - 1) * (double)g_n / duration : 0, g_minInterval, g_maxInterval,
           g_n / 48.0, li);
    printf("Peak: left %.1f dBFS, right %.1f dBFS; silent samples: %lld of %lld\n", db(g_peak[0]),
           db(g_peak[1]), g_zero, calls * g_n);
    if (g_maxStepOn)
        printf("largest step: %.2f %% of peak\n", g_maxStep / 256 / (g_peak[0] ? g_peak[0] : 1) * 100);
    if (g_rateCalls)
        printf("Note: sampleRateDidChange called %ld times, last value %g\n", g_rateCalls, g_rateValue);
    if (g_pattern)
        printf("Pattern: %lld samples bit-exact in a row, %lld gaps with %lld samples, %lld times wrong "
               "position, open %lld\n",
               g_good, g_gaps, g_gapFrames, g_wrong, g_since);
    if (wav) {
        FILE* o = nullptr;
        fopen_s(&o, wav, "wb");
        const uint32_t bytes = (uint32_t)(g_pos / 2 * 6);
        uint32_t u;
        uint16_t k;
        auto w32 = [&](uint32_t x) {
            u = x;
            fwrite(&u, 4, 1, o);
        };
        auto w16 = [&](uint16_t x) {
            k = x;
            fwrite(&k, 2, 1, o);
        };
        fwrite("RIFF", 4, 1, o);
        w32(36 + bytes);
        fwrite("WAVEfmt ", 8, 1, o);
        w32(16);
        w16(1);
        w16(2);
        w32(48000);
        w32(288000);
        w16(6);
        w16(24);
        fwrite("data", 4, 1, o);
        w32(bytes);
        for (size_t i = 0; i < g_pos; ++i) fwrite((char*)&g_audio[i] + 1, 3, 1, o);
        fclose(o);
        printf("written: %s\n", wav);
    }
    return 0;
}
