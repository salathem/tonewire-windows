// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include "watcher.h"

namespace tw {

void Signs::read(const Shared& s, const Settings& set, int64_t now, Health (&h)[kParts]) {
    for (auto& x : h) x = {};
    Health &network = h[(int)Part::Network], &sending = h[(int)Part::Sending],
           &receiving = h[(int)Part::Receiving], &engine = h[(int)Part::Engine];
    const uint32_t tx = s.txState, net = s.netState;
    const uint64_t packets = s.txPackets, errors = s.txErrors;
    const bool go = packets != packets_, fail = errors != errors_;
    packets_ = packets;
    errors_ = errors;
    sound_ = go;
    for (const auto& r : s.rx)
        if (r.channels && now - r.lastPacket < 2000) sound_ = true;

    engine = now - s.heartbeat > 2000 ? Health{Health::Ill, 8000} : Health{Health::Well};
    if (!set.rx.empty()) {
        if (net == NET_JOIN_FAILED) receiving = {Health::Ill, 15000};
        if (net == NET_OK) receiving = {Health::Well};
    }
    if (!set.tx.on || !s.adapterIndex || net == NET_NO_ADAPTER) return;
    if (tx == TX_RECOGNIZING) {
        if (net != NET_NO_ADDRESS) network = {Health::Ill, 90000};
    } else if (tx == TX_ASK || tx == TX_REFUSED || tx == TX_CHECKING || sendsNow(tx))
        network = {Health::Well};
    if (tx == TX_CHECKING)
        sending = {Health::Ill, set.tx.checkSeconds * 1000 + 18000};
    else if (tx == TX_WAIT_CLOCK)
        sending = {Health::Ill, 30000};
    else if (sendsNow(tx))
        sending = !go    ? Health{Health::Ill, 5000}
                  : fail ? Health{Health::Ill, 10000}
                         : Health{Health::Well};
}

Watcher::Step Watcher::step(const Health (&h)[kParts], bool sound, int64_t now) {
    Step todo;
    for (int i = kParts - 1; i >= 0; --i) {
        State& p = part_[i];
        if (h[i].state != Health::Ill) {
            p.ill = false;
            if (h[i].state == Health::Idle)
                p.well = 0;
            else if (!p.well)
                p.well = now;
            else if (now - p.well >= 60000)
                p.tries = 0;
            continue;
        }
        p.well = 0;
        if (!p.ill || p.patience != h[i].patience) p.since = now;  // something else is wrong now
        p.ill = true;
        p.patience = h[i].patience;
        if (todo.cure != Cure::None || now - p.since < p.patience) continue;
        const bool heart = i == (int)Part::Engine,
                   due = !p.tries || now - p.last >= pauseAfter(p.tries),
                   early = !heart && news_ > p.last && now - news_ >= 2000 && now - p.last >= 10000;
        if (!due && !early) continue;
        if (due) ++p.tries;
        p.last = now;
        todo.part = (Part)i;
        todo.cure = heart || (due && p.tries > 1 && !sound) ? Cure::All : Cure::Part;
    }
    return todo;
}

void Watcher::news(int64_t now) { news_ = now; }

void Watcher::resume(Part p, int tries, int64_t now) {
    part_[(int)p].tries = tries;
    part_[(int)p].last = now;
}

Watcher::Mood Watcher::mood(Part p, int64_t now) const {
    const State& x = part_[(int)p];
    if (!x.ill || !x.tries) return Mood::Calm;
    return x.tries > 2 || (x.tries == 2 && now - x.last >= 60000) ? Mood::GaveUp : Mood::Again;
}

Hearing::Say Hearing::step(bool missing, uint32_t adapter, uint64_t multicast, uint64_t broadcast,
                           int64_t now) {
    const bool others = broadcast != broadcast_;
    if (!missing || !running_ || adapter != adapter_ || multicast != multicast_) {
        running_ = missing;
        adapter_ = adapter;
        multicast_ = multicast;
        since_ = now;
        others_ = 0;
        tried_ = deaf_ = false;
    } else if (others && !others_++)
        since_ = now;  // before, the whole network was quiet
    broadcast_ = broadcast;
    // Only if other things arrive meanwhile: otherwise the network is just quiet.
    if (!deaf_ && (now - since_ < 20000 || others_ < 3)) return Say::Fine;
    if (tried_) {
        deaf_ = true;
        return Say::Deaf;
    }
    tried_ = true;
    since_ = now;
    others_ = 0;
    return Say::TryAgain;
}

}  // namespace tw
