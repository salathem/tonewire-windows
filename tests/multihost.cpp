// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// ASIO test program for all channels at once: loads the driver straight from the DLL, plays a code on every
// output and checks every input to the last bit.   multihost <dll> [--seconds 10] [--buffer 512] [--play]
// [--width 8] [--streams 0] Code: the first channel of each stream carries a counter, the others a value made
// of counter and channel number. So a wrong channel, a lost sample and a shift between two streams are all
// noticed.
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

static int32_t code(uint32_t counter, uint32_t ch, uint32_t width) {
    return ch % width ? (int32_t)((((counter & 0xFFFFFF) * 2654435761u) ^ (ch * 0x9E3779B1u)) & 0xFFFFFF00u)
                      : (int32_t)(counter << 8);
}

static std::vector<cwASIOBufferInfo> g_b;
static long g_n, g_channels, g_width, g_streams;
static bool g_play;
static uint32_t g_out = 0;
static volatile int64_t g_calls = 0;

struct Check {
    uint32_t last = 0;
    int run = 0;
    bool locked = false;
    int64_t good = 0, breaks = 0, bad = 0;
    uint32_t skew = 0;
};

static std::vector<Check> g_c;
static int64_t g_skewed = 0, g_together = 0;
static bool g_resetAsked = false;
static int g_latency = 0;

// --tones: 350, 450 ... Hz with -30 dBFS on the outputs.  --dump file: everything from the inputs, int32,
// channel by channel in turn
static std::vector<int32_t> g_tone, g_rec;
static size_t g_recAt = 0;
static long g_toneAt = 0;

static void block(long half) {
    ++g_calls;
    if (!g_tone.empty())
        for (long i = 0; i < g_n; ++i, g_toneAt = (g_toneAt + 1) % 960)
            for (long c = 0; c < g_channels; ++c)
                ((int32_t*)g_b[(size_t)(g_channels + c)].buffers[half])[i] =
                    g_tone[(size_t)(g_toneAt * g_channels + c)];
    if (g_recAt + (size_t)(g_n * g_channels) <= g_rec.size()) {
        for (long i = 0; i < g_n; ++i)
            for (long c = 0; c < g_channels; ++c)
                g_rec[g_recAt++] = ((int32_t*)g_b[(size_t)c].buffers[half])[i];
    }
    if (g_play && g_tone.empty()) {
        for (long c = 0; c < g_channels; ++c) {
            int32_t* samples = (int32_t*)g_b[(size_t)(g_channels + c)].buffers[half];
            for (long i = 0; i < g_n; ++i)
                samples[i] = code(g_out + (uint32_t)i, (uint32_t)c, (uint32_t)g_width);
        }
        g_out += (uint32_t)g_n;
    }
    for (long i = 0; i < g_n; ++i) {
        bool all = true;
        for (long s = 0; s < g_streams; ++s) {
            Check& k = g_c[(size_t)s];
            const long f = s * g_width;
            const uint32_t n = (uint32_t)((int32_t*)g_b[(size_t)f].buffers[half])[i] >> 8;
            bool ok = n == ((k.last + 1) & 0xFFFFFF);
            for (long c = 1; c < g_width && ok; ++c)
                ok = ((int32_t*)g_b[(size_t)(f + c)].buffers[half])[i] ==
                     code(n, (uint32_t)(f + c), (uint32_t)g_width);
            k.last = n;
            if (ok) {
                ++k.run;
                if (k.locked)
                    ++k.good;
                else if (k.run >= 64) {
                    k.locked = true;
                    k.good += 64;
                }
            } else {
                if (k.locked) {
                    k.locked = false;
                    ++k.breaks;
                }
                k.run = 0;
                if (k.good) ++k.bad;
            }
            if (!k.locked) all = false;
        }
        if (all) {
            ++g_together;
            for (long s = 1; s < g_streams; ++s)
                if (g_c[(size_t)s].last != g_c[0].last) {
                    ++g_skewed;
                    g_c[(size_t)s].skew = (g_c[(size_t)s].last - g_c[0].last) & 0xFFFFFF;
                    break;
                }
        }
    }
}

static void bufferSwitch(long i, cwASIOBool) { block(i); }

static void rate(cwASIOSampleRate) {}

static long message(long sel, long val, void*, double*) {
    if (sel == kAsioSelectorSupported)
        return val == kAsioEngineVersion || val == kAsioResetRequest || val == kAsioLatenciesChanged;
    if (sel == kAsioResetRequest) {
        g_resetAsked = true;
        return 1;
    }
    if (sel == kAsioLatenciesChanged) {
        ++g_latency;
        return 1;
    }
    return sel == kAsioEngineVersion ? 2 : 0;
}

int main(int c, char** v) {
    if (c < 2) return 2;
    const double sec = atof(opt(c, v, "--seconds", "10"));
    g_play = has(c, v, "--play") || has(c, v, "--tones");
    g_n = atol(opt(c, v, "--buffer", "512"));
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    char full[MAX_PATH] = "";
    GetFullPathNameA(v[1], MAX_PATH, full, nullptr);
    HMODULE m = LoadLibraryExA(full, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) {
        printf("DLL error %lu\n", GetLastError());
        return 2;
    }
    CLSID id;
    CLSIDFromString(L"{C5E2A0D4-93B1-4E57-8F26-7D0E61B4A9F3}", &id);
    auto get = (HRESULT(__stdcall*)(REFCLSID, REFIID, void**))GetProcAddress(m, "DllGetClassObject");
    IClassFactory* f = nullptr;
    cwASIODriver* d = nullptr;
    if (!get || get(id, IID_IClassFactory, (void**)&f) || f->CreateInstance(nullptr, id, (void**)&d) || !d) {
        puts("no driver");
        return 2;
    }
    const auto* T = d->lpVtbl;
    char text[256] = "";
    if (T->init(d, GetDesktopWindow()) != ASIOTrue) {
        T->getErrorMessage(d, text);
        puts(text);
        return 3;
    }
    long in = 0, out = 0;
    T->getChannels(d, &in, &out);
    g_channels = in;
    g_width = atol(opt(c, v, "--width", "8"));
    if (g_width > in) g_width = in;
    g_streams = atol(opt(c, v, "--streams", "0"));
    if (!g_streams) g_streams = in / g_width;
    g_c.resize((size_t)g_streams);
    printf("%ld in, %ld out, %ld streams of %ld\n", in, out, g_streams, g_width);
    fflush(stdout);
    for (long i = 0; i < in; ++i) g_b.push_back({ASIOTrue, i, {nullptr, nullptr}});
    if (g_play)
        for (long i = 0; i < out; ++i) g_b.push_back({ASIOFalse, i, {nullptr, nullptr}});
    cwASIOCallbacks cb{};
    cb.bufferSwitch = bufferSwitch;
    cb.sampleRateDidChange = rate;
    cb.asioMessage = message;
    if (has(c, v, "--tones"))
        for (int i = 0; i < 960; ++i)
            for (long k = 0; k < g_channels; ++k)
                g_tone.push_back((int32_t)(std::pow(10.0, -1.5) * 2147483647 *
                                           std::sin(2 * 3.14159265358979 * (350 + 100 * k) * i / 48000)));
    const char* dump = opt(c, v, "--dump", nullptr);
    if (dump) g_rec.resize((size_t)(sec * 48000) * (size_t)g_channels);
    if (long e = T->createBuffers(d, g_b.data(), (long)g_b.size(), g_n, &cb)) {
        T->getErrorMessage(d, text);
        printf("createBuffers %ld %s\n", e, text);
        return 3;
    }
    if (long e = T->start(d)) {
        printf("start %ld\n", e);
        return 3;
    }
    Sleep((DWORD)(sec * 1000));
    T->stop(d);
    int64_t good = INT64_MAX, breaks = 0, bad = 0;
    uint32_t skew = 0;
    for (long s = 0; s < g_streams; ++s) {
        const Check& k = g_c[(size_t)s];
        good = k.good < good ? k.good : good;
        breaks += k.breaks;
        bad += k.bad;
        if (k.skew) skew = k.skew;
        if (g_streams <= 8 || k.breaks || !k.good)
            printf("  stream %ld: good %lld, breaks %lld, bad %lld, skew %u\n", s + 1, k.good, k.breaks,
                   k.bad, k.skew);
    }
    if (dump)
        if (FILE* h = fopen(dump, "wb")) {
            fwrite(g_rec.data(), 4, g_recAt, h);
            fclose(h);
        }
    printf("calls %lld, good %lld, breaks %lld, bad %lld, together %lld, skewed %lld (%u), latency told %d, "
           "reset asked %d\n",
           g_calls, good, breaks, bad, g_together, g_skewed, skew, g_latency, g_resetAsked);
    T->disposeBuffers(d);
    T->release(d);
    return 0;
}
