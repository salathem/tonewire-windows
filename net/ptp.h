// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Listens to the clock in the network (PTPv2: Sync, Follow_Up, Announce). Sends nothing, not even a delay
// request. The travel time in the network (well below 0.1 ms per switch) therefore stays in as a small error.
#pragma once
#include <atomic>
#include <mutex>
#include <thread>
#include "../core/shared.h"

namespace tw {

class Gate;

class PtpListener {
public:
    ~PtpListener() { stop(); }

    // Uses the adapter named in the shared memory, and only as long as the gate is open there.
    void start(Shared* s, const Gate* gate, int domain, int port);
    void stop();

    bool running() const { return on_; }

    bool clock(Clock& c) const;  // clock of the leader in samples since its epoch. false: no usable leader

    bool heard() const {
        return lastSync_ != 0 && msNow() - lastSync_ < 5000;
    }  // there is one, maybe still settling

    uint64_t id() const { return id_; }  // 0: name not heard yet

    bool blocked() const { return running() && blocked_; }  // another program keeps the ports for itself
private:
    void run();
    void message(const uint8_t* p, int n, int64_t t);
    void measure(double samples, int64_t t);
    Shared* s_ = nullptr;
    const Gate* gate_ = nullptr;
    int domain_ = 0, port_ = 319;
    std::thread thread_;
    std::atomic<bool> quit_{false}, on_{false}, blocked_{false};
    mutable std::mutex lock_;
    Clock clock_{};
    std::atomic<int64_t> lastSync_{0};
    std::atomic<uint64_t> id_{0};
    int good_ = 0, calm_ = 0, bad_ = 0, n_ = 0;
    int64_t begin_ = 0;
    double max_ = -1e18, rate_ = kRate;
    uint8_t source_[10] = {};
    bool hasSource_ = false;
    int64_t sourceSeen_ = 0;
    int waitSeq_ = -1;
    int64_t waitAt_ = 0;
    double waitCorrection_ = 0;
};

}  // namespace tw
