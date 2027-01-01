// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include "listen.h"
#include "usbcard.h"
#include "words.h"
#include <cmath>
#include <cstdio>
#include <initguid.h>
#include "wasapi.h"
#include <functiondiscoverykeys_devpkey.h>
#include <share.h>

namespace tw {

constexpr float kCeiling = 0.501f;      // -6 dBFS
constexpr int kFade = kRate / 50;       // 20 ms
constexpr int kSlack = kRate / 25;      // so far the output may drift from our clock before we jump: 40 ms
constexpr int kTxMargin = kRate / 100;  // what programs play lies there ahead of time, read it 10 ms late

void Tap::want(int side, int channel, double db) {
    if (channel >= 0) {
        wantSide_ = side;
        wantGain_ = (float)std::pow(10.0, std::min(db, 0.0) / 20);
    }
    wantChannel_ = channel >= 0 && channel < kMaxChannels ? channel : -1;
}

void Tap::read(int32_t* z, int n, int64_t end) {
    const RxSlot* slot = nullptr;
    int late = kTxMargin;
    if (side_ == RECEIVED) {
        for (const auto& r : s_->rx) {
            const uint32_t k = r.channels.load(std::memory_order_acquire), f = r.first;
            if (k && k <= (uint32_t)kStreamChannels && (uint32_t)channel_ >= f && (uint32_t)channel_ < f + k)
                slot = &r;
        }
        if (!slot) {
            memset(z, 0, (size_t)n * 4);
            pos_ = 0;
            return;
        }
        late = bufferOf(*slot);
    }
    const int64_t from = end - late - n;
    if (!pos_ || std::llabs(pos_ - from) > kSlack) {
        reader_.reset();
        pos_ = from / kBlock * kBlock;
    }
    reader_.read(
        slot ? slot->block : s_->outBlock, 1, pos_, n,
        [&](int) { return slot ? s_->in[channel_] : s_->out[channel_]; }, [&](int) { return z; });
    pos_ += n;
}

void Tap::render(float* o, int n, int64_t now) {
    Clock c;
    const bool ok = readClock(s_, c);
    const int64_t end = ok ? (int64_t)at(c, now) : 0;
    int32_t z[kBlock];
    for (int i = 0; i < n;) {
        const int m = std::min(kBlock, n - i);
        const bool same = wantChannel_ == channel_ && (wantSide_ == side_ || channel_ < 0);
        if (!same && fade_ == 0) {
            side_ = wantSide_;
            channel_ = wantChannel_;
            reader_ = Reader(1);
            pos_ = 0;
            limit_ = 1;
            gain_ = wantGain_;
            continue;
        }
        const float target = same && channel_ >= 0 && ok ? 1.f : 0.f;
        if (channel_ >= 0 && ok)
            read(z, m, end - (n - i - m));
        else
            memset(z, 0, sizeof z);
        for (int k = 0; k < m; ++k) {
            fade_ = target > fade_ ? std::min(target, fade_ + 1.f / kFade)
                                   : std::max(target, fade_ - 1.f / kFade);
            gain_ += (wantGain_ - gain_) * 0.004f;
            float x = (float)(z[k] / 2147483648.0) * gain_ * fade_;
            const float a = std::fabs(x);
            limit_ += (1 - limit_) * 0.0005f;
            if (a * limit_ > kCeiling) limit_ = kCeiling / a;  // down at once, back within about 50 ms
            x *= limit_;
            o[2 * (i + k)] = o[2 * (i + k) + 1] = x;
        }
        i += m;
    }
}

// Which device an output belongs to, as in the device manager.
static const PROPERTYKEY kDevice = {
    {0xb3f8fa53, 0x0004, 0x438e, {0x90, 0x03, 0x51, 0xa4, 0x6e, 0x13, 0x9b, 0xfc}}, 2};

std::vector<Listener::Output> Listener::outputs() {
    Com com;
    std::vector<Output> l;
    Ptr<IMMDeviceEnumerator> e;
    Ptr<IMMDeviceCollection> c;
    UINT n = 0;
    if (CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                         (void**)&e) ||
        e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &c) || c->GetCount(&n))
        return l;
    for (UINT i = 0; i < n; ++i) {
        Ptr<IMMDevice> d;
        Ptr<IPropertyStore> p;
        LPWSTR id = nullptr;
        if (c->Item(i, &d) || d->GetId(&id)) continue;
        Output o;
        o.id = id;
        CoTaskMemFree(id);
        PROPVARIANT v;
        PropVariantInit(&v);
        const bool open = !d->OpenPropertyStore(STGM_READ, &p);
        if (open && !p->GetValue(PKEY_Device_FriendlyName, &v) && v.vt == VT_LPWSTR) o.name = v.pwszVal;
        PropVariantClear(&v);
        // Never our own one: what is heard there would go out again, and around in circles.
        const bool ours =
            open && !p->GetValue(kDevice, &v) && v.vt == VT_LPWSTR && wcsstr(v.pwszVal, kUsbCard);
        PropVariantClear(&v);
        if (ours) continue;
        if (o.name.empty()) o.name = tr(L"(no name)");
        l.push_back(o);
    }
    return l;
}

void Listener::press(const Output& o, int side, int channel, double db) {
    alive();
    db_ = db;
    if (!running_ || open_ != o.id) close();
    {
        std::lock_guard<std::mutex> l(lock_);
        trouble_.clear();
    }
    side_ = side;
    channel_ = channel;
    if (!thread_.joinable()) {
        quit_ = false;
        running_ = true;
        open_ = o.id;
        thread_ = std::thread([this, o] {
            run(o);
            running_ = false;
        });
    }
}

void Listener::close() {
    channel_ = -1;
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    running_ = false;
    std::lock_guard<std::mutex> l(lock_);
    trouble_.clear();
}

void Listener::refuse(const std::wstring& why) {
    close();
    std::lock_guard<std::mutex> l(lock_);
    trouble_ = why;
}

std::wstring Listener::trouble() {
    std::lock_guard<std::mutex> l(lock_);
    return trouble_;
}

void Listener::run(Output o) {
    Com com;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    auto fail = [&](HRESULT h) {
        wchar_t code[24];
        swprintf_s(code, L" (0x%08lx)", (unsigned long)h);
        std::lock_guard<std::mutex> l(lock_);
        trouble_ = h == AUDCLNT_E_DEVICE_IN_USE || h == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED
                       ? std::wstring(tr(L"Another program uses the output for itself."))
                   : outputGone(h)
                       ? std::wstring(tr(L"The output is gone."))
                       : tr(L"The output cannot be opened") + std::wstring(code) + L".";
    };
    Ptr<IAudioClient> k;
    Ptr<IAudioRenderClient> r;
    SharedMemory memory;
    if (!memory.open()) return fail(E_OUTOFMEMORY);
    HRESULT h = openOutput(o.id, 0, 400000, k);
    UINT32 size = 0;
    Event event;
    BYTE* p = nullptr;
    if (!h) h = k->SetEventHandle(event.h);
    if (!h) h = k->GetBufferSize(&size);
    if (!h) h = k->GetService(__uuidof(IAudioRenderClient), (void**)&r);
    if (!h && !(h = r->GetBuffer(size, &p))) h = r->ReleaseBuffer(size, AUDCLNT_BUFFERFLAGS_SILENT);
    if (!h) h = k->Start();
    // Tests look at the sound in a file, nobody hears it.
    FILE* file = nullptr;
    if (const std::wstring t = envText(L"TONEWIRE_LISTEN_FILE"); !t.empty() && instanceName() != L"Tonewire")
        file = _wfsopen(t.c_str(), L"ab", _SH_DENYNO);
    Tap tap(memory.get());
    int64_t used = msNow();
    while (!h && !(quit_ && tap.silent()) && msNow() - used < 5000) {
        if (WaitForSingleObject(event.h, 1000)) {
            h = AUDCLNT_E_DEVICE_INVALIDATED;
            break;
        }
        const int64_t now = msNow();
        const int channel = now - alive_ < 500 ? channel_.load() : -1;
        if (channel >= 0) used = now;
        tap.want(side_, channel, db_);
        UINT32 full = 0;
        if ((h = k->GetCurrentPadding(&full))) break;
        const UINT32 n = size - full;
        if (!n) continue;
        if ((h = r->GetBuffer(n, &p))) break;
        tap.render((float*)p, (int)n, qpcNow());
        if (file) {
            fwrite(p, 8, n, file);
            fflush(file);
            memset(p, 0, n * 8);
        }
        h = r->ReleaseBuffer(n, 0);
    }
    if (k.p) k->Stop();
    if (file) fclose(file);
    if (h) fail(h);
}

}  // namespace tw
