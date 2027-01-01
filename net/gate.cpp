// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "gate.h"
#include <algorithm>
#include <cstdio>
#include <share.h>

namespace tw {

constexpr int64_t kPermit = 3000;          // a permission is valid for so long, unless it is renewed
constexpr int64_t kGoodbye = 500;          // time to withdraw our own announcements after a no
constexpr int64_t kCableOut = 60000;       // back within this time with the same address: goes on at once
constexpr int64_t kNoRouter = 5000;        // no gateway for so long: a network without a router
constexpr int64_t kRouterSilent = 60000;   // a gateway is entered, but nobody answers there
constexpr int64_t kRouterRefresh = 10000;  // ask again so often if Windows itself has no reason to

static std::string dotted(uint32_t a) {
    char t[32];
    in_addr x{};
    x.s_addr = a;
    inet_ntop(AF_INET, &x, t, sizeof t);
    return t;
}

static std::string rangeOf(uint32_t ip, uint32_t mask) {
    int bits = 0;
    for (uint32_t m = ntohl(mask); m & 0x80000000u; m <<= 1) ++bits;
    return dotted(ip & mask) + "/" + std::to_string(bits);
}

void Judge::forget() {
    net_ = {};
    since_ = 0;
    ++round_;
}

Here Judge::verdict(const std::vector<KnownNetwork>& known, const std::string& range, bool ask) const {
    if (net_.id)
        for (const auto& k : known)
            if (k.id == net_.id && k.router == net_.router)
                return {k.send ? Verdict::Allowed : Verdict::Refused, k, true};
    // Without the question it sends at once. Only where a no could be meant it looks which network it is.
    const bool maybeNo = !net_.id && std::any_of(known.begin(), known.end(), [&](const KnownNetwork& k) {
        return !k.send && k.range == range;
    });
    if (!ask && !maybeNo) return {Verdict::Allowed, net_};
    return {net_.id ? Verdict::Ask : Verdict::Recognizing, net_};
}

Here Judge::step(const Facts& f, const std::vector<KnownNetwork>& known, int64_t now, bool ask) {
    if (last_ && now - last_ >= kPermit) forget();  // the PC was asleep, and may be somewhere else now
    last_ = now;
    if (!f.link) {
        if (!down_) down_ = now;
        return {Verdict::NoLink, {}};
    }
    if (down_) {
        if (now - down_ >= kCableOut) forget();
        down_ = 0;
        ++round_;
        if (!net_.id) since_ = 0;
    }
    if (f.ip != ip_ || f.mask != mask_) {
        forget();
        ip_ = f.ip;
        mask_ = f.mask;
    }
    if (!since_) since_ = now;
    const std::string range = rangeOf(f.ip, f.mask);
    if (f.round == round_) {  // older answers may still come from the network before
        if (!f.router.empty()) {
            // Virtual routers have the same address everywhere: there, our own address has to fit as well.
            const bool shared = !f.router.compare(0, 10, "00005e0001");
            net_.id = networkId("router " + f.router + " " + range + (shared ? " " + dotted(f.ip) : ""));
            net_.range = range;
            net_.router = true;
        } else if (!net_.id && now - since_ >= (f.gateway ? kRouterSilent : kNoRouter)) {
            net_.id = networkId("none " + dotted(f.ip) + " " + range);
            net_.range = range;
            net_.router = false;
        }
        // A router that is suddenly silent changes nothing, as long as the cable stays in.
    }
    Here h = verdict(known, range, ask);
    h.linkLocal = ntohl(f.ip) >> 16 == 0xA9FE;
    return h;
}

// ---------------------------------------------------------------- The gate itself

void Gate::start() {
    stop();
    file_ = envText(L"TONEWIRE_NETWORK");
    pretended_ = !file_.empty();
    told_ = {};
    open_ = false;
    quit_ = false;
    until_ = 0;
    ip_ = 0;
    index_ = 0;
    allowed_ = 0;
    here_ = {};
    judge_ = {};
    router_.clear();
    routerRound_ = 0;
    on_ = false;
    thread_ = std::thread([this] { look(); });
}

void Gate::stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    until_ = 0;
}

Here Gate::here() const {
    std::lock_guard<std::mutex> l(lock_);
    return here_;
}

void Gate::restart() {
    std::lock_guard<std::mutex> l(lock_);
    open_ = false;
    here_ = {};
}

// Tests: "link=1 ip=10.0.0.5/24 gateway=10.0.0.1 router=001122334455"
static bool pretend(const std::wstring& file, Facts& f) {
    FILE* h = _wfsopen(file.c_str(), L"rb", _SH_DENYNO);
    if (!h) return false;
    char b[256];
    const size_t n = fread(b, 1, sizeof b - 1, h);
    fclose(h);
    b[n] = 0;
    int link = 0, bits = 24;
    char ip[32] = "", gateway[32] = "", router[32] = "";
    if (sscanf_s(b, "link=%d ip=%31[0-9.]/%d", &link, ip, (unsigned)sizeof ip, &bits) < 3) return false;
    if (const char* g = strstr(b, "gateway=")) sscanf_s(g + 8, "%31[0-9.]", gateway, (unsigned)sizeof gateway);
    if (const char* r = strstr(b, "router=")) sscanf_s(r + 7, "%31[0-9a-f]", router, (unsigned)sizeof router);
    in_addr a{};
    f.link = link == 1;
    f.ip = inet_pton(AF_INET, ip, &a) == 1 ? a.s_addr : 0;
    f.mask = htonl(bits ? ~0u << (32 - bits) : 0);
    f.gateway = inet_pton(AF_INET, gateway, &a) == 1 ? a.s_addr : 0;
    f.router = router;
    return true;
}

void Gate::step(const Adapter* a, bool on, bool ask, const std::vector<KnownNetwork>& known) {
    const bool moved = changed_.exchange(false);
    if (again_.exchange(false)) judge_.forget();
    Facts f;
    const bool inside = a && a->ip == kLoopback && !pretended_;  // never leaves this PC
    if (!on || inside || (a && a->wifi)) {  // nothing to decide, and nothing to ask the network
        judge_.forget();
        std::lock_guard<std::mutex> l(lock_);
        on_ = false;
        open_ = on && inside;
        settled_ = true;
        here_ = {inside ? Verdict::Allowed : Verdict::Recognizing, {}};
        return;  // a permission runs out by itself, which leaves time to say goodbye
    }
    if (moved) judge_.changed();
    if (a) {
        f.link = true;
        f.ip = a->ip;
        f.mask = a->mask;
        f.gateway = a->router;
    }
    if (pretended_) {
        pretend(file_, told_);
        f = told_;
        f.link = f.link && a;
        f.round = judge_.round();
    } else {
        std::lock_guard<std::mutex> l(lock_);
        on_ = true;
        askIndex_ = a ? (uint32_t)a->index : 0;
        askGateway_ = f.gateway;
        askRound_ = judge_.round();
        f.round = routerOf_ == askIndex_ ? routerRound_ : 0;
        f.router = f.gateway ? router_ : "";
    }
    const int64_t now = msNow();
    const Here h = judge_.step(f, known, now, ask);
    if (h.verdict == Verdict::Allowed) {
        index_ = (uint32_t)a->index;
        allowed_ = h.net.id;
        if (ip_ != a->ip) until_ = 0;
        ip_ = a->ip;
        until_ = now + kPermit;
    } else if ((h.net.id && h.net.id == allowed_) || (a && a->index != index_)) {
        // The user said no in this same network, or took another port: a moment to say goodbye.
        until_ = std::min<int64_t>(until_, now + kGoodbye);
    } else
        until_ = 0;
    std::lock_guard<std::mutex> l(lock_);
    open_ = h.verdict == Verdict::Allowed;
    settled_ = h.net.id && (open_ || h.verdict == Verdict::Refused);
    here_ = h;
}

void Gate::look() {
    uint32_t index = 0, gateway = 0, round = 0;
    int64_t asked = 0, read = 0, began = 0;
    bool ok = false;
    while (!quit_) {
        Sleep(50);
        uint32_t i, g, r;
        {
            std::lock_guard<std::mutex> l(lock_);
            if (!on_ || pretended_ || !askIndex_) continue;
            i = askIndex_;
            g = askGateway_;
            r = askRound_;
        }
        const int64_t j = msNow();
        const bool fresh = i != index || g != gateway || r != round;
        if (!fresh && j - read < 1000) continue;
        read = j;
        if (fresh) began = j;
        std::string mac;
        if (g) {
            MIB_IPNET_ROW2 row{};
            row.InterfaceIndex = i;
            row.Address.Ipv4.sin_family = AF_INET;
            row.Address.Ipv4.sin_addr.s_addr = g;
            const MIB_IPNET_ROW2 empty = row;
            auto known = [&] { return row.PhysicalAddressLength == 6 && row.State > NlnsIncomplete; };
            ok = !fresh && !GetIpNetEntry2(&row) && known();
            // Windows only remembers it. Ask the network after every change, and now and then if there is
            // no other traffic to the router.
            const bool sure = ok && (row.State == NlnsReachable || row.State == NlnsPermanent);
            if (fresh || (!sure && j - asked >= (j - began < 10000 ? 1000 : kRouterRefresh))) {
                asked = j;
                row = empty;
                ok = !ResolveIpNetEntry2(&row, nullptr) && known();
            }
            if (ok)
                for (int k = 0; k < 6; ++k) {
                    char h[4];
                    sprintf_s(h, "%02x", row.PhysicalAddress[k]);
                    mac += h;
                }
        }
        index = i;
        gateway = g;
        round = r;
        std::lock_guard<std::mutex> l(lock_);
        router_ = mac;
        routerRound_ = r;
        routerOf_ = i;
    }
}

}  // namespace tw
