// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Plays a test tone on an ordinary output of Windows, like any other program, or records from an input.
//   player [--to part of the name] [--hz 997] [--db -90] [--seconds 5] [--wait 0]
//   player --list
// Left is the tone, right the same one octave higher. It begins with a sharp edge, and the time of that edge
// (of the clock that time.perf_counter() in Python reads, too) is printed.
#include <windows.h>
#include <audioclient.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#pragma comment(lib, "ole32")

static std::wstring nameOf(IMMDevice* d) {
    IPropertyStore* p = nullptr;
    PROPVARIANT v{};
    std::wstring t;
    if (!d->OpenPropertyStore(STGM_READ, &p) && !p->GetValue(PKEY_Device_FriendlyName, &v) && v.pwszVal)
        t = v.pwszVal;
    PropVariantClear(&v);
    if (p) p->Release();
    return t;
}

static int fail(const char* what, HRESULT h) {
    printf("%s failed: 0x%08lx\n", what, (unsigned long)h);
    return 1;
}

int main(int n, char** v) {
    auto text = [&](const char* name, const char* other) {
        for (int i = 1; i + 1 < n; ++i)
            if (!strcmp(v[i], name)) return (const char*)v[i + 1];
        return other;
    };
    const double hz = atof(text("--hz", "997")), db = atof(text("--db", "-90")),
                 seconds = atof(text("--seconds", "5")), wait = atof(text("--wait", "0")),
                 ahead = atof(text("--buffer", "0"));  // ms, 0: as little as Windows allows
    const std::string to = text("--to", "");
    const bool list = n > 1 && !strcmp(v[1], "--list");
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* e = nullptr;
    HRESULT h = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                 __uuidof(IMMDeviceEnumerator), (void**)&e);
    if (h) return fail("Sound of Windows", h);
    IMMDevice* d = nullptr;
    if (list || !to.empty()) {
        for (const EDataFlow way : {eRender, eCapture}) {
            IMMDeviceCollection* all = nullptr;
            UINT count = 0;
            if (!e->EnumAudioEndpoints(way, DEVICE_STATE_ACTIVE, &all)) all->GetCount(&count);
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* x = nullptr;
                if (all->Item(i, &x)) continue;
                const std::wstring name = nameOf(x);
                LPWSTR id = nullptr;
                if (list && !x->GetId(&id))
                    printf("%s: %ls\t%ls\n", way == eRender ? "output" : "input", name.c_str(), id);
                CoTaskMemFree(id);
                if (way == eRender && !to.empty() && !d &&
                    name.find(std::wstring(to.begin(), to.end())) != std::wstring::npos)
                    d = x;
                else
                    x->Release();
            }
        }
        LPWSTR id = nullptr;
        if (list && !e->GetDefaultAudioEndpoint(eRender, eConsole, &d) && !d->GetId(&id))
            printf("usual: %ls\t%ls\n", nameOf(d).c_str(), id);
        if (list) return 0;
    } else
        e->GetDefaultAudioEndpoint(eRender, eConsole, &d);
    if (!d) return fail("Finding the output", E_NOTFOUND);
    IAudioClient* c = nullptr;
    IAudioRenderClient* r = nullptr;
    WAVEFORMATEXTENSIBLE f{};
    f.Format = {WAVE_FORMAT_EXTENSIBLE, 2, 48000, 48000 * 8, 8, 32, 22};
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = 3;
    f.SubFormat = {3, 0, 0x10, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
    const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT32 size = 0;
    REFERENCE_TIME late = 0;
    h = d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&c);
    if (h) return fail("Activate", h);
    if ((h = c->Initialize(AUDCLNT_SHAREMODE_SHARED,
                           AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                               AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                           (REFERENCE_TIME)(ahead * 10000), 0, &f.Format, nullptr)))
        return fail("Initialize", h);
    c->SetEventHandle(event);
    c->GetBufferSize(&size);
    c->GetStreamLatency(&late);
    if ((h = c->GetService(__uuidof(IAudioRenderClient), (void**)&r))) return fail("GetService", h);
    LARGE_INTEGER q, begin, rate;
    QueryPerformanceFrequency(&rate);
    printf("plays on %ls, buffer %u, pid %lu\n", nameOf(d).c_str(), size, GetCurrentProcessId());
    fflush(stdout);
    const double level = std::pow(10, db / 20), turn = 6.283185307179586 * hz / 48000;
    long long done = -(long long)(wait * 48000);  // silence first
    BYTE* p = nullptr;
    if (!r->GetBuffer(size, &p)) r->ReleaseBuffer(size, AUDCLNT_BUFFERFLAGS_SILENT);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    int dry = 0;
    if ((h = c->Start())) return fail("Start", h);
    QueryPerformanceCounter(&begin);
    while (done < (long long)(seconds * 48000)) {
        if (WaitForSingleObject(event, 2000)) return fail("Playing", E_FAIL);
        UINT32 full = 0;
        if ((h = c->GetCurrentPadding(&full))) return fail("Playing", h);
        dry += !full;
        const UINT32 m = size - full;
        if (!m || r->GetBuffer(m, &p)) continue;
        QueryPerformanceCounter(&q);
        for (UINT32 i = 0; i < m; ++i, ++done) {
            float* z = (float*)p + 2 * i;
            z[0] = z[1] = 0;
            if (done < 0 || done >= (long long)(seconds * 48000)) continue;
            z[0] = (float)(level * std::cos(turn * done));
            z[1] = (float)(level * std::cos(2 * turn * done));
            if (!done) {
                printf("begins %.6f padding %u\n", (double)q.QuadPart / rate.QuadPart, full + i);
                fflush(stdout);
            }
        }
        r->ReleaseBuffer(m, 0);
    }
    Sleep(200);
    c->Stop();
    printf("was too late %d times\n", dry);
    return 0;
}
