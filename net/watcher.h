// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Notices that something is stuck, and says when to begin again with what. Never touches what runs, and keeps
// off where a person has to act (no cable, an open question, an address in use). Pure logic: no Windows and
// no waiting in here, the time comes from outside.
#pragma once
#include <cstdint>
#include "../core/settings.h"

namespace tw {

enum class Part { Network, Sending, Receiving, Engine };  // Engine: the heart itself has stopped
constexpr int kParts = 4;

struct Health {
    enum State { Idle, Well, Ill } state = Idle;  // Idle: not wanted, or not ours to solve
    int patience = 0;                             // ms. Ill for so long before anybody does something
};

// Reads the health of the parts from what the engine says about itself. Once a second.
class Signs {
public:
    void read(const Shared& s, const Settings& set, int64_t now, Health (&h)[kParts]);

    bool sound() const { return sound_; }  // some of it comes in or goes out

private:
    uint64_t packets_ = 0, errors_ = 0;
    bool sound_ = false;
};

class Watcher {
public:
    enum class Cure { None, Part, All };  // open this part again, or begin with everything

    struct Step {
        Cure cure = Cure::None;
        Part part = Part::Network;
    };

    enum class Mood { Calm, Again, GaveUp };  // GaveUp: it still tries, but somebody should have a look

    // At most one thing at a time. sound: something still runs, so never begin with everything.
    Step step(const Health (&h)[kParts], bool sound, int64_t now);
    void news(int64_t now);  // an address, a router, a clock, or the PC woke up: worth another try soon
    void resume(Part p, int tries, int64_t now);  // this program has just begun again because of this part

    int tries(Part p) const { return part_[(int)p].tries; }

    Mood mood(Part p, int64_t now) const;

    static constexpr int64_t pauseAfter(int tries) {  // ms
        return tries <= 1 ? 30000 : tries == 2 ? 120000 : 600000;
    }

private:
    struct State {
        int tries = 0, patience = 0;
        bool ill = false;
        int64_t since = 0, well = 0, last = 0;
    };

    State part_[kParts];
    int64_t news_ = 0;
};

// Since a fast start of Windows, some USB network adapters pass on no multicast at all, although Windows has
// joined. Everything else arrives. Seen on 31 Dec 2026: joining again every 3 s did not help, pulling the
// adapter out and putting it in did.
class Hearing {
public:
    enum class Say { Fine, TryAgain, Deaf };

    // Once a second. missing: a stream is wanted and nothing of it comes. The two counters of the adapter, in
    // bytes.
    Say step(bool missing, uint32_t adapter, uint64_t multicast, uint64_t broadcast, int64_t now);

private:
    uint32_t adapter_ = 0;
    uint64_t multicast_ = 0, broadcast_ = 0;
    int others_ = 0;  // how often something else came in
    int64_t since_ = 0;
    bool tried_ = false, deaf_ = false, running_ = false;
};

}  // namespace tw
