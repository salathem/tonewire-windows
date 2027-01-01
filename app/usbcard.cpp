// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// USB/IP: https://docs.kernel.org/usb/usbip_protocol.html. The descriptions follow "Universal Serial Bus
// Device Class Definition for Audio Devices", release 2.0.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "../core/shared.h"
#include "usbcard.h"

namespace tw {
namespace {

using Bytes = std::vector<uint8_t>;
constexpr int kPerPacket = kRate / 8000, kPacketBytes = kPerPacket * 8;
constexpr uint32_t kMostBytes = 1 << 20, kMostPackets = 1024;
constexpr int32_t kStall = -32, kReset = -104;  // the numbers of Linux
constexpr uint8_t kClock = 1, kFromPc = 2, kToNetwork = 3, kEndpoint = 1;
constexpr uint16_t kVendor = 0x1209, kProduct = 0x0001;  // pid.codes: for tests only

uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

uint32_t be32(const uint8_t* p) { return (uint32_t)be16(p) << 16 | be16(p + 2); }

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[1] << 8 | p[0]); }

void add(Bytes& b, std::initializer_list<int> x) {
    for (int i : x) b.push_back((uint8_t)i);
}

void add32(Bytes& b, std::initializer_list<uint32_t> x) {  // the network's order
    for (uint32_t i : x) add(b, {(int)(i >> 24), (int)(i >> 16 & 255), (int)(i >> 8 & 255), (int)(i & 255)});
}

void name(Bytes& b, const char* text, size_t width) {
    const size_t end = b.size() + width;
    b.insert(b.end(), text, text + strlen(text));
    b.resize(end);
}

Bytes device() {
    Bytes b;
    add(b, {18, 1, 0, 2, 0xEF, 2, 1, 64});  // USB 2.0, several interfaces belong together
    add(b, {kVendor & 255, kVendor >> 8, kProduct & 255, kProduct >> 8, 0, 1, 1, 2, 3, 1});
    return b;
}

Bytes configuration() {
    Bytes b{9, 2, 0, 0, 2, 1, 0, 0x80, 50};
    add(b, {8, 11, 0, 2, 1, 0, 0x20, 2});  // two interfaces are one sound card, version 2.0
    add(b, {9, 4, 0, 0, 0, 1, 1, 0x20, 0});
    add(b, {9, 0x24, 1, 0, 2, 8, 9 + 8 + 17 + 12, 0, 0});
    add(b, {8, 0x24, 10, kClock, 1, 5, 0, 0});  // a fixed clock inside
    add(b, {17, 0x24, 2, kFromPc, 1, 1, 0, kClock, 2, 3, 0, 0, 0, 0, 0, 0, 0});
    add(b, {12, 0x24, 3, kToNetwork, 1, 3, 0, kFromPc, kClock, 0, 0, 0});
    add(b, {9, 4, 1, 0, 0, 1, 2, 0x20, 0});                            // not playing
    add(b, {9, 4, 1, 1, 1, 1, 2, 0x20, 0});                            // playing
    add(b, {16, 0x24, 1, kFromPc, 0, 1, 1, 0, 0, 0, 2, 3, 0, 0, 0, 0});  // PCM, left and right
    add(b, {6, 0x24, 2, 1, 4, 24});
    // Synchronous: this needs no packets that tell Windows the pace, it follows from the confirmations.
    add(b, {7, 5, kEndpoint, 13, kPacketBytes, 0, 1});
    add(b, {8, 0x25, 1, 0, 0, 0, 0, 0});
    b[2] = (uint8_t)b.size();
    b[3] = (uint8_t)(b.size() >> 8);
    return b;
}

Bytes text(int number) {
    if (!number) return {4, 3, 9, 4};
    const wchar_t* t[] = {L"Tonewire", L"Tonewire", L"1"};  // maker, name, serial number
    if (number > 3) return {};
    Bytes b{0, 3};
    for (const wchar_t* p = t[number - 1]; *p; ++p) add(b, {*p & 255, *p >> 8});
    b[0] = (uint8_t)b.size();
    return b;
}

Bytes little32(uint32_t x) { return {(uint8_t)x, (uint8_t)(x >> 8), (uint8_t)(x >> 16), (uint8_t)(x >> 24)}; }

bool get(uintptr_t socket, void* to, size_t n) {
    for (char* p = (char*)to; n;) {
        const int m = recv((SOCKET)socket, p, (int)std::min<size_t>(n, 1 << 16), 0);
        if (m <= 0) return false;
        p += m;
        n -= (size_t)m;
    }
    return true;
}

Bytes answer(uint32_t number, int32_t status, uint32_t length, uint32_t frame, uint32_t packets) {
    Bytes b;
    add32(b, {3, number, 0, 0, 0, (uint32_t)status, length, frame, packets, 0, 0, 0});
    return b;
}

void close(std::atomic<uintptr_t>& socket) {
    const uintptr_t s = socket.exchange(~(uintptr_t)0);
    if (s == ~(uintptr_t)0) return;
    shutdown((SOCKET)s, SD_BOTH);
    closesocket((SOCKET)s);
}

}  // namespace

int UsbCard::start() {
    stop();
    const SOCKET s = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int n = sizeof a;
    if (s == INVALID_SOCKET || bind(s, (sockaddr*)&a, n) || ::listen(s, 1) ||
        getsockname(s, (sockaddr*)&a, &n)) {
        if (s != INVALID_SOCKET) closesocket(s);
        return 0;
    }
    listener_ = s;
    quit_ = false;
    thread_ = std::thread([this] { listen(); });
    return ntohs(a.sin_port);
}

void UsbCard::stop() {
    quit_ = true;
    close(listener_);
    if (const uintptr_t c = client_; c != ~(uintptr_t)0) shutdown((SOCKET)c, SD_BOTH);
    if (thread_.joinable()) thread_.join();
}

void UsbCard::listen() {
    audioPriority(L"Tonewire USB card");
    while (!quit_) {
        const SOCKET c = accept((SOCKET)listener_.load(), nullptr, nullptr);
        if (c == INVALID_SOCKET) {
            Sleep(20);
            continue;
        }
        const BOOL yes = TRUE;
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char*)&yes, sizeof yes);
        client_ = c;
        if (!quit_) serve(c);
        close(client_);
    }
}

// From plugging in to pulling out. One at a time, others wait.
void UsbCard::serve(uintptr_t socket) {
    const DWORD patience = 2000;
    setsockopt((SOCKET)socket, SOL_SOCKET, SO_RCVTIMEO, (const char*)&patience, sizeof patience);
    uint8_t ask[40];
    if (!get(socket, ask, sizeof ask) || be16(ask) != 0x0111 || be16(ask + 2) != 0x8003) return;
    const bool right = !strncmp((const char*)ask + 8, "1-1", 32);
    Bytes b;
    add(b, {1, 0x11, 0, 3, 0, 0, 0, right ? 0 : 1});
    if (right) {
        name(b, "/tonewire/1-1", 256);
        name(b, "1-1", 32);
        add32(b, {1, 1, 3});  // high speed
        add(b, {kVendor >> 8, kVendor & 255, kProduct >> 8, kProduct & 255, 1, 0, 0xEF, 2, 1, 1, 1, 2});
    }
    if (!send(socket, b) || !right) return;
    const DWORD forever = 0;
    setsockopt((SOCKET)socket, SOL_SOCKET, SO_RCVTIMEO, (const char*)&forever, sizeof forever);
    waiting_.clear();
    over_ = false;
    next_ = -1;
    configuration_ = streaming_ = 0;
    plugged_ = true;
    std::thread pace([this, socket] { confirm(socket); });
    for (uint8_t head[48]; !quit_ && get(socket, head, sizeof head);)
        if (be32(head) == 1 ? !submit(socket, head) : be32(head) != 2 || !unlink(socket, head)) break;
    plugged_ = false;
    {
        std::lock_guard<std::mutex> l(lock_);
        over_ = true;
    }
    changed_.notify_all();
    pace.join();
}

bool UsbCard::send(uintptr_t socket, const Bytes& data) {
    std::lock_guard<std::mutex> l(sending_);
    return ::send((SOCKET)socket, (const char*)data.data(), (int)data.size(), 0) == (int)data.size();
}

// false: nonsense, the connection ends.
bool UsbCard::submit(uintptr_t socket, const uint8_t* head) {
    const uint32_t number = be32(head + 4), in = be32(head + 12), endpoint = be32(head + 16),
                   length = be32(head + 24), frame = be32(head + 28), count = be32(head + 32);
    const uint32_t packets = count == ~0u ? 0 : count;
    if (length > kMostBytes || packets > kMostPackets || in > 1) return false;
    Bytes data(in ? 0 : length), list(packets * 16);
    if (!get(socket, data.data(), data.size()) || !get(socket, list.data(), list.size())) return false;
    if (endpoint == kEndpoint && !in && packets) {
        take(number, frame, data, std::move(list));
        return true;
    }
    if (endpoint) return send(socket, answer(number, kStall, 0, frame, count));
    // A question to the card itself
    const uint8_t* s = head + 40;
    const int what = s[0] << 8 | s[1], value = le16(s + 2), index = le16(s + 4);
    Bytes b;
    bool good = true;
    switch (what) {
    case 0x8006:
        b = value >> 8 == 1   ? device()
            : value >> 8 == 2 ? configuration()
            : value >> 8 == 3 ? text(value & 255)
            : value >> 8 == 6 ? Bytes{10, 6, 0, 2, 0xEF, 2, 1, 64, 1, 0}
                              : Bytes{};
        good = !b.empty();
        break;
    case 0x0005:                                                               // the address
    case 0x0201: break;                                                        // goes on after an error
    case 0x0009: configuration_ = (uint8_t)value; break;
    case 0x8008: b = {configuration_}; break;
    case 0x810A: b = {index == 1 ? streaming_ : (uint8_t)0}; break;
    case 0x010B:
        good = index == 1 ? value <= 1 : !value;
        if (good && index == 1) {
            std::lock_guard<std::mutex> l(lock_);
            streaming_ = (uint8_t)value;
            next_ = -1;
        }
        break;
    case 0x8000:
    case 0x8100:
    case 0x8200: b = {0, 0}; break;
    case 0xA101:  // the clock: how fast, and does it run?
        good = index == kClock << 8 && (value == 0x100 || value == 0x200);
        b = value == 0x100 ? little32(kRate) : Bytes{1};
        break;
    case 0xA102:  // the clock: from, to, step
        good = index == kClock << 8 && value == 0x100;
        b = {1, 0};
        for (uint32_t x : {(uint32_t)kRate, (uint32_t)kRate, 0u})
            for (uint8_t y : little32(x)) b.push_back(y);
        break;
    case 0x2101: good = index == kClock << 8 && value == 0x100 && data == little32(kRate); break;
    default: good = false;
    }
    if (!good || !in) b.clear();
    b.resize(std::min<size_t>(b.size(), length));
    Bytes r = answer(number, good ? 0 : kStall, good ? in ? (uint32_t)b.size() : length : 0, 0, count);
    r.insert(r.end(), b.begin(), b.end());
    return send(socket, r);
}

void UsbCard::take(uint32_t number, uint32_t frame, const Bytes& data, Bytes packets) {
    const int count = (int)packets.size() / 16, n = count * kPerPacket;
    std::vector<int32_t> x((size_t)n * 2);
    size_t have = 0;
    for (int i = 0; i < count; ++i) {
        const size_t from = be32(&packets[(size_t)i * 16]), m = be32(&packets[(size_t)i * 16 + 4]);
        if (from > data.size() || m > data.size() - from) continue;
        const size_t some = std::min(m / 8 * 2, x.size() - have);
        memcpy(x.data() + have, data.data() + from, some * 4);
        have += some;
    }
    const double now = now_();
    int64_t from;
    {
        std::lock_guard<std::mutex> l(lock_);
        // It goes on where the last one ended, except after a pause or when the time line has jumped.
        if (next_ < 0 || next_ < now - kRate / 50 || next_ > now + kRate / 2) next_ = (int64_t)now + 1;
        from = next_;
        next_ += n;
        waiting_.push_back({number, frame, next_, std::move(packets)});
    }
    changed_.notify_all();
    play_(from, x.data(), n);
}

bool UsbCard::unlink(uintptr_t socket, const uint8_t* head) {
    bool found = false;
    {
        std::lock_guard<std::mutex> l(lock_);
        for (auto i = waiting_.begin(); i != waiting_.end() && !found; ++i)
            if (i->number == be32(head + 20)) {
                waiting_.erase(i);
                found = true;
                break;
            }
    }
    Bytes b;
    add32(b, {4, be32(head + 4), 0, 0, 0, (uint32_t)(found ? kReset : 0), 0, 0, 0, 0, 0, 0});
    return send(socket, b);
}

// Confirms what has been played.
void UsbCard::confirm(uintptr_t socket) {
    audioPriority(L"Tonewire USB card pace");
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    for (;;) {
        Waiting w;
        {
            std::unique_lock<std::mutex> l(lock_);
            changed_.wait(l, [&] { return over_ || !waiting_.empty(); });
            if (over_) break;
            const double rest = ((double)waiting_.front().end - now_()) / kRate;
            if (rest > 0 && rest < 0.6) {  // longer: the time line has jumped
                l.unlock();
                LARGE_INTEGER t;
                t.QuadPart = -(LONGLONG)(std::min(rest, 0.01) * 1e7) - 1;
                SetWaitableTimer(timer, &t, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, 100);
                continue;
            }
            w = std::move(waiting_.front());
            waiting_.pop_front();
        }
        uint32_t all = 0;
        for (size_t i = 0; i < w.packets.size(); i += 16) {
            all += be32(&w.packets[i + 4]);
            memcpy(&w.packets[i + 8], &w.packets[i + 4], 4);  // everything arrived
            memset(&w.packets[i + 12], 0, 4);
        }
        Bytes b = answer(w.number, 0, all, w.frame, (uint32_t)w.packets.size() / 16);
        b.insert(b.end(), w.packets.begin(), w.packets.end());
        if (!send(socket, b)) break;
        late_ = std::max<double>(late_, (now_() - (double)w.end) * 1000 / kRate);
    }
    CloseHandle(timer);
}

}  // namespace tw
