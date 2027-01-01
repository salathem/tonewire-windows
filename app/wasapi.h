// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Small helpers for the sound outputs of Windows.
#pragma once
#include <audioclient.h>
#include <mmdeviceapi.h>
#include "../core/shared.h"
#pragma comment(lib, "ole32")

namespace tw {

struct Com {
    HRESULT h = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    ~Com() {
        if (SUCCEEDED(h)) CoUninitialize();
    }
};

template <class T>
struct Ptr {
    T* p = nullptr;

    ~Ptr() {
        if (p) p->Release();
    }

    T** operator&() { return &p; }

    T* operator->() const { return p; }
};

struct Event {
    HANDLE h = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    ~Event() { CloseHandle(h); }
};

// Opens exactly this output, never another one: stereo, 48 kHz, 32 bit float, whatever the output itself runs
// at.
inline HRESULT openOutput(const std::wstring& id, DWORD flags, REFERENCE_TIME buffer,
                          Ptr<IAudioClient>& client) {
    Ptr<IMMDeviceEnumerator> e;
    Ptr<IMMDevice> d;
    HRESULT h = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                 __uuidof(IMMDeviceEnumerator), (void**)&e);
    DWORD state = 0;
    if (!h) h = e->GetDevice(id.c_str(), &d);
    if (!h) h = d->GetState(&state);
    if (!h && state != DEVICE_STATE_ACTIVE) h = AUDCLNT_E_DEVICE_INVALIDATED;
    if (!h) h = d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client);
    WAVEFORMATEXTENSIBLE f{};
    f.Format = {WAVE_FORMAT_EXTENSIBLE, 2, kRate, kRate * 8, 8, 32, 22};
    f.Samples.wValidBitsPerSample = 32;
    f.dwChannelMask = 3;
    f.SubFormat = {3, 0, 0x10, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};  // float
    if (!h)
        h = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                               flags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                   AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                   AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                               buffer, 0, &f.Format, nullptr);
    return h;
}

inline bool outputGone(HRESULT h) { return h == AUDCLNT_E_DEVICE_INVALIDATED || h == E_NOTFOUND; }

}  // namespace tw
