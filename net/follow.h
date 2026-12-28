// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Finds a stream again that has moved to another address, by who it is and not by where it is.
//
// Who it is: session number and address from the "o=" line (its version does not count) and the name. That is
// learned only from the announcement of the device whose packets really arrive. Announcements are not
// authenticated, so the rules are strict:
//   - never while packets still come, or while the old address is still announced
//   - all three the same: go with it
//   - only the name or only the address is new (renamed, or another IP address): go with it only if this
//   announcement turned up
//     about when the packets stopped. If it was there before, it is a second device of the same kind.
//   - never if there are two possible places
//
// Another number of channels or another format: goes with it, too, if the device we know announces it and, at
// the same address, the packets have exactly the size that fits. If that is impossible (not enough inputs
// free, a format we cannot take), the stream is taken off the list, so that nothing looks connected that is
// not. It comes back by itself as soon as it fits.
#pragma once
#include <map>
#include <string>
#include <vector>
#include "../core/settings.h"
#include "sap.h"

namespace tw {

std::string identity(const std::string& origin);  // "user session IN IP4 address", empty: not usable

enum class Did {
    Moved,
    Changed,
    Removed,
    Back,
    Found
};  // Changed: other channels or format at the same address. Found: maybe elsewhere, not sure enough

struct FollowEvent {
    Did did;
    RxConfig was, is;
    Announcement now;
};  // is: received from now on. Removed: what it would need

class Follower {
public:
    // Call it about once a second. true: s.rx has changed.
    bool step(Settings& s, const Shared& m, const std::vector<Announcement>& list, int64_t now,
              std::vector<FollowEvent>& events);

    bool waiting() const {
        return !waiting_.empty();
    }  // for a stream that was removed. Forgotten when the user changes the list
private:
    struct Waiting {
        RxConfig cfg;
        uint32_t from;
    };

    bool comeBack(Settings& s, const std::vector<Announcement>& list, std::vector<FollowEvent>& events);
    std::vector<Waiting> waiting_;
    std::vector<RxConfig> before_;  // before_: the list as the last step left it

    struct Place {
        std::string group;
        int port = 0;
        int64_t quiet = 0, learned = 0, played = 0, last = 0, odd = 0;
        uint32_t from = 0;
        bool said = false;  // odd: wrong packets since
        std::wstring name;  // as announced. Only then the name is ours to change, otherwise the user typed it
        std::map<std::string, int64_t>
            alike;  // announcements that could be it, and when they were heard first
    };

    std::map<int, Place> place_;  // by first input
};

}  // namespace tw
