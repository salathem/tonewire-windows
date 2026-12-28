// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include "follow.h"
#include <algorithm>

namespace tw {

constexpr int64_t kQuiet = 5000;  // so long nothing may have arrived at the old address
constexpr int64_t kStillThere =
    20000;  // announcements come every 7 to 13 s: heard within this time means it still is there
constexpr int64_t kKnow = 60000;  // so long the stream must have played before we can say what is new
constexpr int64_t kBefore = 5000,
                  kAfter = 300000;  // new: turned up at most so long before or after the packets stopped
constexpr int64_t
    kChanged = 2000,
    kGiveUp = 10000;  // wrong packets for so long: take over the new format, or take the stream off the list

std::string identity(const std::string& origin) {
    std::vector<std::string> w;
    std::string x;
    for (char c : origin + " ") {
        if ((unsigned char)c < 32 || (unsigned char)c > 126) c = ' ';
        if (c != ' ')
            x += c;
        else if (!x.empty()) {
            w.push_back(x);
            x.clear();
        }
    }
    return w.size() == 6 ? w[0] + " " + w[1] + " " + w[3] + " " + w[4] + " " + w[5] : std::string();
}

static std::string session(const std::string& id) {
    const size_t i = id.find(' ');
    return i == std::string::npos ? std::string() : id.substr(0, id.find(' ', i + 1));
}

// First input for n channels: where the stream is now, otherwise wherever there is room. -1: nowhere
static int roomFor(const Settings& s, const RxConfig& c, int n) {
    Settings o;
    o.channels = s.channels;
    bool here = c.first + n <= s.channels;
    for (const auto& r : s.rx)
        if (!r.sameStream(c)) {
            o.rx.push_back(r);
            if (c.first < r.first + r.channels && r.first < c.first + n) here = false;
        }
    return here ? c.first : o.freeInput(n);
}

static bool listed(const std::vector<RxConfig>& l, const RxConfig& c) {
    for (const auto& r : l)
        if (r.sameStream(c)) return true;
    return false;
}

static RxConfig taken(RxConfig c, const Announcement& a, int first) {
    c.group = a.group;
    c.port = a.port;
    c.channels = a.channels;
    c.format = a.format;
    c.payload = a.payload;
    c.first = first;
    return c;
}

bool Follower::comeBack(Settings& s, const std::vector<Announcement>& list,
                        std::vector<FollowEvent>& events) {
    bool touched = s.rx.size() != before_.size(), changed = false;
    for (const auto& r : s.rx)
        if (!listed(before_, r)) touched = true;
    for (size_t i = 0; i < waiting_.size();) {
        const Waiting w = waiting_[i];
        bool done = listed(s.rx, w.cfg);
        for (const auto& a : list) {
            if (done || a.group != w.cfg.group || a.port != w.cfg.port || a.from != w.from ||
                a.problem != Problem::None || s.rx.size() >= (size_t)kMaxRx)
                continue;
            const int f = roomFor(s, w.cfg, a.channels);
            if (f < 0) continue;
            s.rx.push_back(taken(w.cfg, a, f));
            events.push_back({Did::Back, w.cfg, s.rx.back(), a});
            done = changed = true;
        }
        if (done || touched)
            waiting_.erase(waiting_.begin() + (ptrdiff_t)i);
        else
            ++i;
    }
    return changed;
}

bool Follower::step(Settings& s, const Shared& m, const std::vector<Announcement>& list, int64_t now,
                    std::vector<FollowEvent>& events) {
    bool changed = comeBack(s, list, events);
    std::vector<RxConfig> gone;
    auto remove = [&](const RxConfig& c, const Announcement& a) {
        gone.push_back(c);
        RxConfig n = taken(c, a, c.first);
        waiting_.push_back({n, a.from});
        events.push_back({Did::Removed, c, n, a});
    };
    for (auto& c : s.rx) {
        const RxSlot* r = nullptr;
        for (const auto& x : m.rx)
            if (x.channels && (int)x.first == c.first) r = &x;
        Place& p = place_[c.first];
        if (p.group != c.group || p.port != c.port) {
            p = {};
            p.group = c.group;
            p.port = c.port;
        }  // another stream in this place
        const int64_t step = p.last ? std::min<int64_t>(now - p.last, 2000) : 0;
        p.last = now;

        struct Hit {
            const Announcement* a;
            bool all;
            std::string key;
        };

        std::vector<Hit> hits;
        bool still = false;
        if (!c.origin.empty())
            for (const auto& a : list) {
                const std::string id = identity(a.origin);
                const bool sameOrigin = id == c.origin, sameName = !a.name.empty() && a.name == c.name;
                if (a.group == c.group && a.port == c.port) {
                    if (sameOrigin && now - a.seen < kStillThere) still = true;
                    continue;
                }
                if (!sameOrigin && !(sameName && session(id) == session(c.origin))) continue;
                hits.push_back(
                    {&a, sameOrigin && sameName, a.group + ":" + std::to_string(a.port) + " " + id});
                if (p.alike.size() < 100) p.alike.emplace(hits.back().key, a.seen);
            }
        if (!r || m.netState != NET_OK) {
            p.quiet = p.odd = 0;
            continue;
        }  // our own cable: says nothing about the stream
        const uint32_t z = r->state;
        if (z != RX_NO_PACKETS) {
            p.quiet = 0;
            p.said = false;
            if (z != RX_BAD_FORMAT) p.odd = 0;
            if (z == RX_BAD_FORMAT) {
                if (!p.odd) p.odd = now;
                for (const auto& a : list) {
                    if (now - p.odd < kChanged || a.group != c.group || a.port != c.port ||
                        a.from != r->sender)
                        continue;
                    if (p.from ? p.from != a.from : !c.origin.empty() && identity(a.origin) != c.origin)
                        break;  // not the device we had
                    if (a.problem == Problem::None) {
                        if ((uint32_t)(a.channels * kBlock * (a.format == "L16" ? 2 : 3)) != r->bytes ||
                            (a.channels == c.channels && a.format == c.format))
                            break;
                        const int f = roomFor(s, c, a.channels);
                        if (f >= 0) {
                            const RxConfig n = taken(c, a, f);
                            events.push_back({Did::Changed, c, n, a});
                            c = n;
                            changed = true;
                            break;
                        }
                    } else if (a.seen < p.odd - kBefore)
                        break;
                    if (now - p.odd >= kGiveUp) remove(c, a);
                    break;
                }
            }
            if (z < RX_SILENT) continue;
            p.played += step;
            p.from = r->sender;
            if (now >= p.learned)
                for (const auto& a : list) {
                    if (a.group != c.group || a.port != c.port || a.from != r->sender) continue;
                    const std::string id = identity(a.origin);
                    if (id.empty()) break;
                    if (id != c.origin) {
                        c.origin = id;
                        p.alike.clear();
                        p.played = 0;
                        p.learned = now + 60000;
                        changed = true;
                    }
                    if (a.name == c.name)
                        p.name = a.name;
                    else if (!a.name.empty() && p.name == c.name) {
                        c.name = p.name = a.name;
                        p.learned = now + 60000;
                        changed = true;
                    }  // renamed at the source
                    break;
                }
            continue;
        }
        p.odd = 0;
        if (!p.quiet) p.quiet = now;
        if (now - p.quiet < kQuiet) continue;
        const Announcement* hit = nullptr;
        bool several = false, sure = false;
        for (const auto& h : hits) {
            if (h.a->seen <= p.quiet) continue;  // heard only after the old address fell silent
            if (!h.all) {
                const auto f = p.alike.find(h.key);
                if (p.played < kKnow || f == p.alike.end() || f->second < p.quiet - kBefore ||
                    f->second > p.quiet + kAfter)
                    continue;
            }
            if (hit && (hit->group != h.a->group || hit->port != h.a->port)) several = true;
            hit = h.a;
            sure = h.all;
        }
        if (!hit || several || still) continue;
        RxConfig n = taken(c, *hit, c.first);
        n.origin = identity(hit->origin);
        if (!hit->name.empty() && p.name == c.name) n.name = hit->name;
        if (listed(s.rx, n)) continue;
        if (hit->problem != Problem::None || n.channels != c.channels || n.format != c.format) {
            if (!sure) {
                if (!p.said) {
                    p.said = true;
                    events.push_back({Did::Found, c, c, *hit});
                }
                continue;
            }
            if (hit->problem != Problem::None || (n.first = roomFor(s, c, n.channels)) < 0) {
                remove(c, *hit);
                continue;
            }
        }
        events.push_back({Did::Moved, c, n, *hit});
        c = n;
        changed = true;
    }
    if (!gone.empty()) {
        s.rx.erase(
            std::remove_if(s.rx.begin(), s.rx.end(), [&](const RxConfig& c) { return listed(gone, c); }),
            s.rx.end());
        changed = true;
    }
    before_ = s.rx;
    return changed;
}

}  // namespace tw
