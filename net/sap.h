// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Announcements (SAP, RFC 2974, with an SDP description inside): read them tolerantly, write them strictly.
#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../core/shared.h"

namespace tw {

enum class Problem { None, Format, Rate, Channels, PacketTime };

struct Announcement {
    std::wstring name;
    std::string group, format, origin, clock;  // clock: text after ts-refclk
    int port = 0, channels = 0, payload = -1, rate = 0;
    double ptime = 1;
    uint32_t from = 0;
    uint16_t hash = 0;
    int64_t seen = 0;
    Problem problem = Problem::None;
};

// Everything in there comes from the network: believe nothing, never read past the end.
bool parseSdp(const std::string& text, Announcement& a);
int parseSap(const uint8_t* b, int n, uint32_t from,
             Announcement& a);  // 1 announcement, -1 deletion, 0 useless

struct Description {  // of a stream we send
    std::wstring name;
    std::string group;
    int port = 5004, channels = 2, payload = 98, ttl = 1;
    uint32_t session = 1;
    std::wstring mac;
    uint64_t ptpId = 0;
    int ptpDomain = 0;  // ptpId 0: own clock
};

// The number after "o=-" never changes, not even with the address. So others find the stream again.
std::string buildSdp(const Description& d, uint32_t ip, uint32_t version);
std::vector<char> buildSap(const std::string& sdp, uint32_t ip, bool deletion);

class Browser {  // collects the streams announced in the network
public:
    ~Browser() { stop(); }

    void start(Shared* s);
    void stop();

    std::vector<Announcement> list() const {
        std::lock_guard<std::mutex> l(lock_);
        return list_;
    }

    uint32_t version() const { return version_; }  // changes with the list
private:
    void run();
    Shared* s_ = nullptr;
    std::thread thread_;
    std::atomic<bool> quit_{false};
    mutable std::mutex lock_;
    std::vector<Announcement> list_;
    std::atomic<uint32_t> version_{0};
};

}  // namespace tw
