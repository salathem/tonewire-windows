// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Receives up to 32 AES67 streams and puts them on one common time line. Sends nothing.
//
// The time line (Shared::clock) runs all the time. It follows, in this order: the network clock while we
// send, the first running stream (the "leader"), this PC. It never jumps by more than a millisecond, so audio
// programs notice nothing when the source changes.
#pragma once
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "../core/settings.h"
#include "ptp.h"

namespace tw {

class Receiver {
public:
    ~Receiver() { stop(); }

    void start(Shared* s, const PtpListener* ptp);
    void stop();
    void configure(
        const std::vector<RxConfig>& streams);  // any time, any thread; unchanged streams are not disturbed

    void reopen() { reopen_ = true; }  // new ports, as after a start

    void news() { news_ = msNow(); }  // something changed in the network: look for missing streams at once

    // A stream was silent for a moment in the middle of its sound, with every packet there: that comes from
    // the sender.
    struct Hole {
        uint64_t count = 0;
        uint32_t longest = 0, at = 0;  // ms. at: length of the last one
    };

    Hole takeHole(int stream);  // since the last call
private:
    struct Stream {
        bool used = false;
        int64_t drainUntil = 0;
        RxConfig cfg;
        uint32_t group = 0;
        int bytes = 0, width = 3;
        unsigned index = 0;
        RxSlot* out = nullptr;
        // Stream
        bool running = false, reanchor = false;
        uint32_t ssrc = 0, lastTs = 0, source = 0;
        int64_t lastPos = 0;
        int odd = 0;
        // Do the timestamps go in steps of 1 ms? Other formats can have the same size by chance (8 channels
        // with 0.25 ms, 96 kHz).
        uint32_t pSsrc = 0, pTs = 0;
        int fits = 0, misfits = 0;
        int64_t pTime = 0, misfitFrom = 0, waiting = 0;
        bool tooFast = false;
        int fastCount = 0, trialN = 0;
        int64_t trialSince = 0;
        // Membership
        bool joined = false, quick = false;
        int64_t joinedAt = 0, quickAt = 0, missingSince = 0;
        // Arrival: the most punctual packet of each window counts
        int64_t begin = 0;
        double max = -1e18;
        int n = 0, fresh = 0, bad = 0;
        int64_t lateSince = 0;
        // Display
        int64_t started = 0, lastLoud = 0, lastWrong = 0;
        int32_t peak[kStreamChannels] = {};
        double margin = 1e9, marginOld = 1e9, least = 1e9;
        int64_t settled = 0;  // settled: from here on the reserve counts
        int64_t silentFrom = 0;  // the sound broke off here, 0: it did not
        int32_t before = 0;      // peak of the packet before
    };

    struct Port {
        int port = 0;
        unsigned long long socket = ~0ull;
    };

    void run();
    void reconfigure();
    void network(int64_t now);
    void closePorts();
    void setBuffer(Stream& r);
    bool join(Stream& r, bool again);
    unsigned long long socketFor(int port) const;
    bool receive(unsigned long long socket, int port);
    void packet(Stream& r, const uint8_t* p, int n, uint32_t from, int64_t t);
    void anchor(Stream& r, uint32_t ssrc, uint32_t ts, uint32_t from, int64_t t);
    void window(Stream& r, double early, int64_t t);
    void clear(Stream& r, int64_t fromBlock);
    void source(int64_t now);
    void setClock(int64_t t, double pos);
    void publish(int64_t now);

    Shared* s_ = nullptr;
    const PtpListener* ptp_ = nullptr;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::mutex lock_;
    std::vector<RxConfig> wanted_;
    std::atomic<bool> changed_{false}, reopen_{false};
    std::atomic<int64_t> news_{0};
    std::mutex holeLock_;
    Hole hole_[kMaxRx];
    Stream stream_[kMaxRx];
    std::vector<Port> ports_;
    void* event_ = nullptr;
    void* recvmsg_ = nullptr;
    uint32_t index_ = 0, ip_ = 0;
    int64_t portsTried_ = 0;
    Clock clock_{};
    double rate_ = kRate;
    int leader_ = -1;
    uint32_t follow_ = CLOCK_PC;
    double ptpAnchor_ = 0;
    int64_t ptpAt_ = 0;
    int64_t peakAt_ = 0, marginAt_ = 0;
};

}  // namespace tw
