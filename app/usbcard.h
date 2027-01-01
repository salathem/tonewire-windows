// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Plays the part of a USB sound card with one stereo output, so that "Tonewire" can be chosen as an output in
// Windows. Windows uses its own driver for USB sound cards. What is needed besides is a driver that plugs in
// devices from the network (USB/IP), here from this computer: usbip-win2, which is not part of Tonewire.
// The card has no clock of its own. It runs exactly as fast as the time line given to it.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace tw {

constexpr wchar_t kUsbCard[] = L"VID_1209&PID_0001";  // as Windows calls it

class UsbCard {
public:
    using Now = std::function<double()>;  // the time line in samples
    // Stereo, 24 bit left-aligned in 32. It is to be heard from this sample on, which is still to come.
    using Play = std::function<void(int64_t from, const int32_t* x, int n)>;

    UsbCard(Now now, Play play) : now_(std::move(now)), play_(std::move(play)) {}

    ~UsbCard() { stop(); }

    int start();  // begins to listen on this computer only. The port, 0: it did not work
    void stop();  // also pulls it out

    bool plugged() const { return plugged_; }
    double late() const { return late_; }  // ms: so much too late a confirmation went out, at worst

private:
    // So many packets (125 µs each) that Windows has sent ahead. They are confirmed when their time is over,
    // and that sets the pace.
    struct Waiting {
        uint32_t number, frame;
        int64_t end;
        std::vector<uint8_t> packets;  // their list, as it came
    };

    void listen();
    void serve(uintptr_t socket);
    bool submit(uintptr_t socket, const uint8_t* head);
    bool unlink(uintptr_t socket, const uint8_t* head);
    void take(uint32_t number, uint32_t frame, const std::vector<uint8_t>& data,
              std::vector<uint8_t> packets);
    void confirm(uintptr_t socket);
    bool send(uintptr_t socket, const std::vector<uint8_t>& data);
    Now now_;
    Play play_;
    std::thread thread_;
    std::atomic<uintptr_t> listener_{~(uintptr_t)0}, client_{~(uintptr_t)0};
    std::atomic<bool> quit_{false}, plugged_{false};
    std::atomic<double> late_{0};
    std::mutex lock_, sending_;
    std::condition_variable changed_;
    std::deque<Waiting> waiting_;
    bool over_ = false;
    int64_t next_ = -1;
    uint8_t configuration_ = 0, streaming_ = 0;
};

}  // namespace tw
