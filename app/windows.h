// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Sends what other programs play in Windows, either on an ordinary output, where it still comes out, too, or
// on an output "Tonewire" of its own (usbcard.h), which needs a driver of somebody else and is only there in
// tests so far. Left and right go to outputs 1 and 2 of the card. A program that plays into the card itself
// goes first.
#pragma once
#include <atomic>
#include <string>
#include <thread>
#include "../core/shared.h"

namespace tw {

constexpr wchar_t kOwnOutput[] = L"own";  // instead of the id of an output

class WindowsSound {
public:
    enum State : int {
        Off,
        Starting,
        Runs,
        Gone,   // the output is not there, or the driver for the own one
        Failed  // tries again by itself, as if it was gone
    };

    ~WindowsSound() { stop(); }

    void take(const std::wstring& output);  // its id, empty: nothing. May be called again with the same

    State state() const { return (State)state_.load(); }

    HRESULT why() const { return why_; }  // if it failed

    struct Counts {
        uint64_t packets, jumps;  // jumps: it came too late or far too early and had to begin anew
        double ppm;               // how far the clock of the output is off
        double ahead;             // ms: so long before its time the own output gets the sound, at least
        double late;              // ms: so much too late it asked for more, at worst
    };

    // Somebody plays into the card itself. That goes first, and the sound of Windows is not sent meanwhile.
    static bool waits(const Shared* s);

    static std::wstring driver();  // the program that plugs the own output in, empty: there is none

    int port() const { return port_; }  // where the own output listens, for tests

    Counts counts() const { return {packets_, jumps_, ppm_, ahead_, late_}; }

private:
    void stop();
    void run();
    HRESULT session(Shared* s);
    HRESULT ownSession(Shared* s);
    bool mine(Shared* s, bool loud);  // may this be sent now?
    std::wstring output_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    std::atomic<int> state_{Off};
    std::atomic<HRESULT> why_{S_OK};
    std::atomic<int> port_{0};
    std::atomic<uint64_t> packets_{0}, jumps_{0};
    std::atomic<double> ppm_{0}, ahead_{0}, late_{0};
    Turn turn_;
};

}  // namespace tw
