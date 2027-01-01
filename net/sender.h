// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Sends the outputs of the interface as AES67 streams of up to 8 channels. Off until the user turns it on.
// Never acts as the clock of the network: it only listens to that one.
#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../core/settings.h"
#include "gate.h"
#include "ptp.h"
#include "sap.h"

namespace tw {

// What a change of the settings does to the sound that is running.
enum class Pause {
    None,
    Moment,
    Listening
};  // Listening: the sender first listens again whether its addresses are free

class Sender {
public:
    static Pause pauseFor(const Settings& now, const Settings& next, bool sending, bool receiving,
                          bool sameAdapter);

    ~Sender() { stop(); }

    void start(Shared* s, const PtpListener* ptp, const Browser* browser, const Gate* gate);  // starts idle
    void stop();
    void configure(const Settings& set);  // any time; restarts sending only if something changed that matters
    void reopen();  // begins again with new sockets, without taking back the announcements
    std::string description(int stream) const;  // SDP of a running stream, empty if there is none

    struct Counts {
        uint64_t stuck, leftOut;
    };  // stuck: how often it was 5 ms late or more. leftOut: packets that were never sent because of it

    Counts counts() const { return {stuck_, leftOut_}; }

    std::string
    place() const;  // where it sends or sent last: addresses, port, adapter. Empty: off or not yet
private:
    struct Plan {
        bool on = false;
        std::wstring name;
        int channels = 2, streams = 1;
        TxConfig tx;

        bool operator==(const Plan& o) const {
            return on == o.on && name == o.name && channels == o.channels && tx.base == o.tx.base &&
                   tx.port == o.tx.port && tx.bufferMs == o.tx.bufferMs && tx.session == o.tx.session &&
                   tx.payload == o.tx.payload && tx.ptpDomain == o.tx.ptpDomain && tx.ptpPort == o.tx.ptpPort;
        }
    };

    static Plan planOf(const Settings& set);
    void care();  // slow part: adapter, free address, announcements
    void run(Plan plan, std::vector<unsigned long long> sockets, uint32_t ip);
    void meter(Reader& reader, int64_t& n, int channels);  // levels as long as nothing is sent
    uint32_t occupied(const Plan& p, uint32_t ip);
    bool pause(int ms);  // false: stop or new plan
    void announce(const Plan& p, uint32_t ip, unsigned long index, bool end);

    Shared* s_ = nullptr;
    const PtpListener* ptp_ = nullptr;
    const Browser* browser_ = nullptr;
    const Gate* gate_ = nullptr;
    std::thread careThread_, runThread_;
    std::atomic<bool> quit_{false}, runQuit_{false};
    std::atomic<uint64_t> stuck_{0}, leftOut_{0};
    mutable std::mutex lock_;
    Plan plan_;
    std::atomic<bool> changed_{false}, quietly_{false};
    std::vector<std::string> sdp_;
    std::vector<uint32_t> version_;
    std::wstring mac_;
    std::string used_;
    std::vector<std::pair<uint32_t, int64_t>> oldIp_;
    bool sayPtp_ = false;
    uint64_t ptpId_ = 0;
};

}  // namespace tw
