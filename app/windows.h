// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Sends what other programs play on an ordinary output of Windows, without a driver. It still comes out
// there, too. Left and right go to outputs 1 and 2 of the card. A program that plays into the card itself goes
// first.
#pragma once
#include <atomic>
#include <string>
#include <thread>
#include "../core/shared.h"

namespace tw {

class WindowsSound {
public:
    enum State : int {
        Off,
        Starting,
        Runs,
        Gone,   // the output is not there
        Failed  // tries again by itself, as if it was gone
    };

    ~WindowsSound() { stop(); }

    void take(const std::wstring& output);  // its id, empty: nothing. May be called again with the same

    State state() const { return (State)state_.load(); }

    HRESULT why() const { return why_; }  // if it failed

    struct Counts {
        uint64_t packets, jumps;  // jumps: it came too late or far too early and had to begin anew
        double ppm;               // how far the clock of the output is off
    };

    Counts counts() const { return {packets_, jumps_, ppm_}; }

private:
    void stop();
    void run();
    HRESULT session(Shared* s);
    std::wstring output_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<int> state_{Off};
    std::atomic<HRESULT> why_{S_OK};
    std::atomic<uint64_t> packets_{0}, jumps_{0};
    std::atomic<double> ppm_{0};
};

}  // namespace tw
