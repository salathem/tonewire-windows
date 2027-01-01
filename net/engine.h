// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Everything between network and driver in one place. The window and the test console use only this.
#pragma once
#include <string>
#include <thread>
#include <vector>
#include "../core/settings.h"
#include "gate.h"
#include "ptp.h"
#include "receiver.h"
#include "sap.h"
#include "sender.h"
#include "watcher.h"

namespace tw {

class Engine {
public:
    ~Engine() { stop(); }

    bool start(const Settings& set);  // false: the shared memory cannot be opened
    void stop();
    void apply(const Settings& set);  // takes over new settings without disturbing what stays the same

    Shared* shared() const { return memory_.get(); }

    const Browser& browser() const { return browser_; }

    std::string description(int stream) const { return sender_.description(stream); }

    Sender::Counts sendCounts() const { return sender_.counts(); }

    std::string sendPlace() const { return sender_.place(); }

    Here here() const { return gate_.here(); }  // the network, and whether to send in it

    Receiver::Hole takeHole(int stream) { return receiver_.takeHole(stream); }

    void reopen(Part p);  // begins again with this part, the rest goes on

    int64_t news() const { return news_; }  // when something last changed in the network, ms

    bool deaf() const { return deaf_; }  // the adapter passes on no multicast at all, see Hearing

    bool clockBlocked() const { return ptp_.blocked(); }

private:
    void watch();  // looks after the network adapter
    void hear(int64_t now);
    SharedMemory memory_;
    Gate gate_;
    Receiver receiver_;
    Sender sender_;
    PtpListener ptp_;
    Browser browser_;
    std::thread watch_;
    std::atomic<bool> quit_{false}, look_{false}, deaf_{false};
    std::atomic<int64_t> news_{0};
    Hearing hearing_;
    std::mutex lock_;
    Settings set_;
};

}  // namespace tw
