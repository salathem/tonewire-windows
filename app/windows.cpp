// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include "windows.h"
#include "../core/glide.h"
#include "usbcard.h"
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

// May this be sent now? Not while somebody plays into the card itself.
bool WindowsSound::mine(Shared* s, bool loud) {
    const uint32_t me = GetCurrentProcessId();
    const int64_t j = msNow();
    for (const auto& c : s->client)
        if (c.pid && c.pid != me && c.plays && j - c.seen < 2000) {
            Turn::give(s);
            return false;
        }
    return turn_.mine(s, loud);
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
        const HRESULT h = !memory.open()           ? E_OUTOFMEMORY
                          : output_ == kOwnOutput ? ownSession(memory.get())
                                                  : session(memory.get());
        if (memory.get()) Turn::give(memory.get());
        if (quit_) break;
        why_ = h;
        state_ = outputGone(h) || h == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ? Gone : Failed;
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
            if (mine(s, loud))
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

std::wstring WindowsSound::driver() {
    wchar_t b[MAX_PATH];
    // The card has no product number of its own yet, so this output only exists in tests.
    if (!GetEnvironmentVariableW(L"TONEWIRE_NAME", b, MAX_PATH)) return L"";
    if (const DWORD n = GetEnvironmentVariableW(L"TONEWIRE_USBIP", b, MAX_PATH); n && n < MAX_PATH) return b;
    const DWORD n = GetEnvironmentVariableW(L"ProgramFiles", b, MAX_PATH);
    if (!n || n >= MAX_PATH) return L"";
    const std::wstring file = std::wstring(b) + L"\\USBip\\usbip.exe";
    return GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES ? L"" : file;
}

// Plugs the card in. In the usual way of receiving, version 0.9.8.1 of the driver has crashed Windows
// (https://github.com/vadimgrn/usbip-win2/issues/209), not in this one.
static HRESULT plugIn(const std::wstring& driver, int port, const std::atomic<bool>& quit) {
    std::wstring line = L"\"" + driver + L"\" --tcp-port " + std::to_wstring(port) +
                        L" attach --remote 127.0.0.1 --bus-id 1-1 --once --terse --receive-mode low-latency";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION p{};
    if (!CreateProcessW(driver.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &si, &p))
        return HRESULT_FROM_WIN32(GetLastError());
    DWORD code = STILL_ACTIVE;
    for (int i = 0; i < 200 && !quit && WaitForSingleObject(p.hProcess, 100); ++i) {}
    GetExitCodeProcess(p.hProcess, &code);
    if (code == STILL_ACTIVE) TerminateProcess(p.hProcess, 1);
    CloseHandle(p.hThread);
    CloseHandle(p.hProcess);
    return code ? E_FAIL : S_OK;
}

HRESULT WindowsSound::ownSession(Shared* s) {
    const std::wstring file = driver();
    if (file.empty()) return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    // Without a time line (right after the start) the card runs by the clock of this PC.
    auto now = [s] {
        Clock c;
        const int64_t t = qpcNow();
        return readClock(s, c) ? at(c, t) : (double)t / qpcFreq() * kRate;
    };
    Writer writer(kSides);
    std::vector<int32_t> tone[kSides];
    int64_t next = -1;
    UsbCard card(now, [&](int64_t from, const int32_t* x, int n) {
        packets_ += (uint64_t)n / (kRate / 8000);
        if (next >= 0 && from != next) ++jumps_;
        next = from + n;
        const double lead = ((double)from - now()) * 1000 / kRate;
        ahead_ = lead < ahead_ || !(packets_ % 8000) ? lead : ahead_.load();
        bool loud = false;
        for (int k = 0; k < kSides; ++k) {
            tone[k].resize((size_t)n);
            for (int i = 0; i < n; ++i) {
                tone[k][(size_t)i] = x[i * kSides + k];
                loud = loud || x[i * kSides + k] >> 8;
            }
        }
        if (mine(s, loud))
            writer.write(s, from + s->txBuffer, n, [&](int ch) { return tone[ch].data(); });
    });
    const int port = card.start();
    if (!port) return HRESULT_FROM_WIN32(WSAGetLastError());
    port_ = port;
    for (int64_t gone = 0; !quit_;) {
        late_ = card.late();
        if (card.plugged()) {
            state_ = Runs;
            gone = 0;
        } else if (!gone || msNow() - gone > 5000) {  // pulled out by somebody else: once more
            const HRESULT h = plugIn(file, port, quit_);
            if (h && !card.plugged()) return h;
            gone = msNow();
        }
        Sleep(50);
    }
    return S_OK;
}

}  // namespace tw
