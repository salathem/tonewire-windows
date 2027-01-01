// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include <winsock2.h>
#include <ws2tcpip.h>
#include "ptp.h"
#include "adapter.h"
#include "gate.h"

namespace tw {

void PtpListener::start(Shared* s, const Gate* gate, int domain, int port) {
    stop();
    s_ = s;
    gate_ = gate;
    domain_ = domain;
    port_ = port;
    quit_ = false;
    {
        std::lock_guard<std::mutex> l(lock_);
        good_ = calm_ = bad_ = n_ = 0;
        begin_ = 0;
    }
    lastSync_ = 0;
    id_ = 0;
    hasSource_ = false;
    waitSeq_ = -1;
    blocked_ = false;
    on_ = true;
    thread_ = std::thread([this] { run(); });
}

void PtpListener::stop() {
    quit_ = true;
    on_ = false;
    if (thread_.joinable()) thread_.join();
}

bool PtpListener::clock(Clock& c) const {
    if (!running() || !heard()) return false;
    std::lock_guard<std::mutex> l(lock_);
    if (good_ < 3) return false;
    c = clock_;
    return true;
}

void PtpListener::run() {
    audioPriority(L"Tonewire clock");
    unsigned long long s[2] = {kNoSocket, kNoSocket};
    int64_t tried = -100000;
    uint32_t index = 0, ip = 0;
    uint8_t b[512];
    in_addr group{};
    inet_pton(AF_INET, "224.0.1.129", &group);
    auto close = [&] {
        for (auto& k : s) {
            if (k != kNoSocket) closesocket((SOCKET)k);
            k = kNoSocket;
        }
    };
    while (!quit_) {
        const int64_t j = msNow();
        const uint32_t a = s_->adapterIp, i = gate_->allows(a) ? s_->adapterIndex.load() : 0;
        if (i != index || a != ip ||
            (j - tried > 5000 && j - lastSync_ > 3000)) {  // (re)join as long as nothing comes
            close();
            index = i;
            ip = a;
            tried = j;
            bool blocked = false;
            for (int k = 0; k < 2 && i; ++k) {
                s[k] = openShared(ip, port_ + k, 1 << 16, nullptr);
                blocked |= s[k] == kNoSocket;
                if (s[k] != kNoSocket && !joinGroup(s[k], group.s_addr, index, true)) {
                    closesocket((SOCKET)s[k]);
                    s[k] = kNoSocket;
                }
            }
            blocked_ = blocked;
        }
        fd_set f;
        FD_ZERO(&f);
        int n = 0;
        for (auto k : s)
            if (k != kNoSocket) {
                FD_SET((SOCKET)k, &f);
                ++n;
            }
        if (!n) {
            Sleep(100);
            continue;
        }
        timeval w{0, 200000};
        if (select(0, &f, nullptr, nullptr, &w) <= 0) continue;
        for (auto k : s)
            if (k != kNoSocket && FD_ISSET((SOCKET)k, &f)) {
                const int m = recv((SOCKET)k, (char*)b, sizeof b, 0);
                const int64_t t = qpcNow();
                if (m >= 34) message(b, m, t);
            }
    }
    close();
}

void PtpListener::message(const uint8_t* p, int n, int64_t t) {
    if ((p[1] & 15) != 2 || p[4] != domain_) return;
    const int type = p[0] & 15;
    const int64_t j = msNow();
    if (type != 0 && type != 8 && type != 11) return;
    if (!hasSource_ || j - sourceSeen_ > 3000) {
        if (!hasSource_ || memcmp(source_, p + 20, 10)) {
            std::lock_guard<std::mutex> l(lock_);
            good_ = 0;
            begin_ = 0;
            id_ = 0;
        }
        memcpy(source_, p + 20, 10);
        hasSource_ = true;
    }
    if (memcmp(source_, p + 20, 10)) return;  // a second leader: stay with the first as long as it is there
    sourceSeen_ = j;
    if (type == 11) {
        if (n >= 61) {
            uint64_t k = 0;
            for (int i = 53; i < 61; ++i) k = k << 8 | p[i];
            id_ = k;
        }
        return;
    }
    if (n < 44) return;
    int64_t c = 0;
    for (int i = 8; i < 16; ++i) c = c << 8 | p[i];
    const double correction = (double)c / 65536;
    const int seq = p[30] << 8 | p[31];
    int64_t sec = 0;
    for (int i = 34; i < 40; ++i) sec = sec << 8 | p[i];
    const uint32_t ns = (uint32_t)p[40] << 24 | (uint32_t)p[41] << 16 | (uint32_t)p[42] << 8 | p[43];
    auto samples = [&](double k) { return (double)(sec * kRate) + ((double)ns + k) * kRate / 1e9; };
    if (type == 0 && (p[6] & 2)) {
        waitSeq_ = seq;
        waitAt_ = t;
        waitCorrection_ = correction;
    }  // two steps: exact time follows
    else if (type == 0)
        measure(samples(correction), t);
    else if (waitSeq_ == seq) {
        waitSeq_ = -1;
        measure(samples(correction + waitCorrection_), waitAt_);
    }
}

// Messages never come too early, only too late. In each window the most punctual one counts.
void PtpListener::measure(double m, int64_t t) {
    std::lock_guard<std::mutex> l(lock_);
    lastSync_ = msNow();
    if (!begin_) {
        clock_ = {t, m, rate_ / qpcFreq()};
        begin_ = t;
        max_ = 0;
        n_ = 1;
        good_ = 0;
        bad_ = 0;
        return;
    }
    max_ = std::max(max_, m - at(clock_, t));
    ++n_;
    if ((double)(t - begin_) / qpcFreq() < (good_ < 3 ? 1.0 : 2.0) || n_ < 3) return;
    const double e = max_;
    max_ = -1e18;
    n_ = 0;
    begin_ = t;
    if (std::fabs(e) > 480) {
        if (++bad_ >= 2) {
            good_ = 0;
            begin_ = 0;
        }
        return;
    }
    bad_ = 0;
    double phase = e;
    if (good_ < 3) {
        ++good_;
        calm_ = 0;
    } else {  // settle faster during the first 30 s
        const bool fast = ++calm_ < 15;
        const double k = std::clamp(e, -48.0, 48.0);
        phase = (fast ? 0.3 : 0.1) * k;
        rate_ = std::clamp(rate_ + (fast ? 0.011 : 0.00125) * k, kRate * 0.999, kRate * 1.001);
    }
    clock_ = {t, at(clock_, t) + phase, rate_ / qpcFreq()};
}

}  // namespace tw
