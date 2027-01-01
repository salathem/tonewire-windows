// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include "windows.h"
#include "../core/glide.h"
#include "wasapi.h"

// Why not the newer way of Windows to take the sound of all programs, whatever output it goes to (process
// loopback)? Measured on 1 Jan 2027, Windows 11: it adds 45 ms, and whenever another program begins or ends,
// the sound of all others is gone for about 30 ms. The way used here had no such hole, and added 12 ms.

namespace tw {

constexpr int kSides = 2;
constexpr double kTooMuch = kRate / 50;  // so far from its place (20 ms) it begins anew
constexpr double kEarly = kRate / 200;   // the first packet comes up to 5 ms too early, measured 4.3
constexpr DWORD kQuiet = 25;             // ms without a packet: nothing plays any more, usual are 10

static int32_t left24(float x) {  // 24 bit, left-aligned in 32
    return (int32_t)std::lround(std::clamp((double)x, -1.0, 8388607.0 / 8388608.0) * 8388608.0) * 256;
}

// Somebody plays into the card itself.
static bool cardPlays(const Shared* s) {
    const uint32_t me = GetCurrentProcessId();
    const int64_t j = msNow();
    for (const auto& c : s->client)
        if (c.pid && c.pid != me && c.plays && j - c.seen < 2000) return true;
    return false;
}

void WindowsSound::take(const std::wstring& output) {
    if (output == output_) return;
    stop();
    output_ = output;
    if (output_.empty()) return;
    quit_ = false;
    packets_ = 0;
    jumps_ = 0;
    state_ = Starting;
    thread_ = std::thread([this] { run(); });
}

void WindowsSound::stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    output_.clear();
    state_ = Off;
}

void WindowsSound::run() {
    Com com;
    audioPriority(L"Tonewire Windows sound");
    SharedMemory memory;
    while (!quit_) {
        const HRESULT h = memory.open() ? session(memory.get()) : E_OUTOFMEMORY;
        if (memory.get()) Turn::give(memory.get());
        if (quit_) break;
        why_ = h;
        state_ = outputGone(h) ? Gone : Failed;
        for (int i = 0; i < 20 && !quit_; ++i) Sleep(50);
    }
}

HRESULT WindowsSound::session(Shared* s) {
    Ptr<IAudioClient> client;
    Ptr<IAudioCaptureClient> capture;
    Event event;
    HRESULT h = openOutput(output_, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, client);
    if (!h) h = client->SetEventHandle(event.h);
    if (!h) h = client->GetService(__uuidof(IAudioCaptureClient), (void**)&capture);
    if (!h) h = client->Start();
    if (h) return h;
    state_ = Runs;
    Glide glide(kSides);
    Turn turn;
    Writer writer(kSides);
    std::vector<float> in, out;
    std::vector<int32_t> tone[kSides];
    int64_t next = -1, before = 0, checked = msNow();
    bool plays = false;
    while (!quit_) {
        // While nothing plays, Windows sends nothing at all.
        if (WaitForSingleObject(event.h, plays ? kQuiet : 200)) {
            if (plays) Turn::give(s);
            plays = false;
            next = -1;
        }
        UINT32 n = 0;
        while (!(h = capture->GetNextPacketSize(&n)) && n) {
            BYTE* p = nullptr;
            DWORD flags = 0;
            if ((h = capture->GetBuffer(&p, &n, &flags, nullptr, nullptr))) break;
            const int64_t t = qpcNow();
            in.assign((size_t)n * kSides, 0.f);
            const bool empty = flags & AUDCLNT_BUFFERFLAGS_SILENT;
            if (!empty) memcpy(in.data(), p, in.size() * sizeof(float));
            capture->ReleaseBuffer(n);
            if (empty && next < 0) continue;  // Windows makes these up when asked while nothing plays
            ++packets_;
            plays = true;
            Clock c;
            if (!readClock(s, c)) {
                next = -1;
                continue;
            }
            // It has to lie there before the sender takes it. By how much is the latency of sending.
            const double now = at(c, t), aim = std::max<double>(s->txBuffer, kBlock * 3);
            const double ahead = (double)next - now;
            if (next < 0 || ahead < kBlock || ahead > aim + kTooMuch) {
                if (next >= 0) ++jumps_;
                next = ((int64_t)(now + aim + kEarly) / kBlock + 1) * kBlock;
                glide.reset();
            } else
                glide.aim((ahead - aim) / kRate, (double)(t - before) / qpcFreq());
            before = t;
            ppm_ = glide.ppm();
            out.clear();
            glide.run(in.data(), (int)n, out);
            const int m = (int)(out.size() / kSides);
            if (!m) continue;
            bool loud = false;
            for (int k = 0; k < kSides; ++k) {
                tone[k].resize((size_t)m);
                for (int i = 0; i < m; ++i) {
                    const int32_t x = left24(out[(size_t)i * kSides + k]);
                    tone[k][(size_t)i] = x;
                    loud = loud || x;
                }
            }
            if (cardPlays(s))
                Turn::give(s);
            else if (turn.mine(s, loud))
                writer.write(s, next, m, [&](int ch) { return tone[ch].data(); });
            next += m;
        }
        if (h) break;
        if (const int64_t j = msNow(); j - checked > 1000) {
            checked = j;  // silence looks the same as an output that is gone
            UINT32 size = 0;
            if ((h = client->GetCurrentPadding(&size))) break;
        }
    }
    client->Stop();
    return h;
}

}  // namespace tw
