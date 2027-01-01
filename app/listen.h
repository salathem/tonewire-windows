// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Listening to one channel on an ordinary output of Windows, to find faults. Only while a button is held.
// It reads from the shared memory like a driver does and never writes there, so it cannot disturb receiving
// or sending.
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../core/shared.h"

namespace tw {

enum Side { RECEIVED = 0, SENT = 1 };  // inputs of the interface, or its outputs

// The sound itself, without a device: one channel on both ears, 20 ms fade in and out, never louder than -6
// dBFS.
class Tap {
public:
    explicit Tap(const Shared* s) : s_(s) {}

    void want(int side, int channel, double db);  // channel -1: fade out
    void render(float* stereo, int n,
                int64_t now);  // now: time (qpc) at which the last of these samples is due

    bool silent() const { return fade_ == 0; }

private:
    void read(int32_t* z, int n, int64_t end);
    const Shared* s_;
    Reader reader_{1};
    int64_t pos_ = 0;
    int side_ = 0, channel_ = -1, wantSide_ = 0, wantChannel_ = -1;
    float fade_ = 0, gain_ = 0, wantGain_ = 0, limit_ = 1;
};

// The output. It is open only while someone listens and a few seconds after.
class Listener {
public:
    struct Output {
        std::wstring id, name;
    };

    static std::vector<Output> outputs();

    ~Listener() { close(); }

    void press(const Output& o, int side, int channel, double db);

    void alive() { alive_ = msNow(); }  // needed at least every 0.5 s, otherwise it goes silent by itself

    void level(double db) { db_ = db; }

    void release() { channel_ = -1; }

    bool ended() const { return !running_; }  // closed by itself, or it failed

    void close();
    void refuse(const std::wstring& why);  // shown like a trouble until the next try
    std::wstring trouble();  // why nothing can be heard. Empty: nothing went wrong
private:
    void run(Output o);
    std::thread thread_;
    std::atomic<bool> quit_{false}, running_{false};
    std::atomic<int> side_{0}, channel_{-1};
    std::atomic<double> db_{-20};
    std::atomic<int64_t> alive_{0};
    std::mutex lock_;
    std::wstring trouble_;
    std::wstring open_;
};

}  // namespace tw
