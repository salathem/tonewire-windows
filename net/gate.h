// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// May this app send in the network it is in right now? Only where the user said so once. Everything that
// sends asks the gate before each packet. The permission runs out by itself, so nothing goes out after the
// PC was asleep or if this code hangs.
#pragma once
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "../core/settings.h"
#include "adapter.h"

namespace tw {

// What Windows knows about the network at the chosen port.
struct Facts {
    bool link = false;                       // cable in, and there is an address
    uint32_t ip = 0, mask = 0, gateway = 0;  // network byte order. gateway 0: none entered
    std::string router;                      // hardware address of the gateway, 12 hex digits. Empty: unknown
    uint32_t round = 0;                      // the round of the judge in which the router was asked
};

enum class Verdict { NoLink, Recognizing, Ask, Refused, Allowed };

struct Here {
    Verdict verdict = Verdict::Recognizing;
    KnownNetwork net;        // id 0: not recognized yet
    bool answered = false;   // the verdict comes from the user, for this network
    bool linkLocal = false;  // only an address that Windows gave itself (169.254), nobody hands out others
};

// Recognizes the network and looks up the answer. Pure logic, no Windows in here.
class Judge {
public:
    // ask false: a new network needs no answer, only a no still counts.
    Here step(const Facts& f, const std::vector<KnownNetwork>& known, int64_t now, bool ask = true);
    void forget();  // as after a start

    void changed() { ++round_; }  // something moved: ask the router again

    uint32_t round() const { return round_; }

private:
    KnownNetwork net_;
    uint32_t ip_ = 0, mask_ = 0, round_ = 1;
    int64_t last_ = 0, since_ = 0, down_ = 0;

    Here verdict(const std::vector<KnownNetwork>& known, const std::string& range, bool ask) const;
};

class Gate {
public:
    ~Gate() { stop(); }

    void start();
    void stop();

    bool allows(uint32_t adapterIp) const {  // before every packet
        return (adapterIp == kLoopback && !pretended_) || (ip_ == adapterIp && msNow() < until_);
    }

    bool open(uint32_t adapterIp) const { return open_ && allows(adapterIp); }  // may start, or go on

    bool settled() const { return settled_; }  // recognized and answered: no need to look often

    Here here() const;

    // Called every 50 ms by the engine, always from the same thread. on: the user wants to send at all.
    void step(const Adapter* a, bool on, bool ask, const std::vector<KnownNetwork>& known);
    void restart();  // another adapter was chosen: the last verdict says nothing any more

    void changed() { changed_ = true; }

    void again() { again_ = true; }  // recognize it from the beginning, as after a start

private:
    void look();  // asks Windows for the router, may take seconds
    Judge judge_;
    std::thread thread_;
    std::atomic<bool> quit_{false}, changed_{false}, again_{false}, open_{false}, on_{false}, settled_{true};
    std::atomic<uint32_t> ip_{0};
    std::atomic<int64_t> until_{0};
    uint32_t index_ = 0;
    uint64_t allowed_ = 0;
    mutable std::mutex lock_;
    Here here_;
    uint32_t askIndex_ = 0, askGateway_ = 0, askRound_ = 0;
    std::string router_;
    uint32_t routerRound_ = 0, routerOf_ = 0;
    std::wstring file_;
    Facts told_;
    bool pretended_ = false;  // tests describe a network in a file (TONEWIRE_NETWORK)
};

}  // namespace tw
