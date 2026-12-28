// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Rules that need no network: when does the app go with a stream that moved, and do the settings survive
// saving?
#include "../net/follow.h"
#include "../app/listen.h"
#include "../net/gate.h"
#include "../net/sender.h"
#include <cmath>
#include <cstdio>
#include <memory>
using namespace tw;
static int g_bad = 0;

static void check(bool ok, const char* what) {
    printf("%s  %s\n", ok ? "GOOD" : "BAD ", what);
    if (!ok) ++g_bad;
}

// A computer that is carried from network to network. Time passes in steps of 50 ms.
struct Trip {
    Judge judge;
    Settings s;
    Facts f;
    int64_t now = 5000000;
    bool answers = true;  // the router has been asked since the last change
    Here here;

    static constexpr uint32_t ip(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
        return a | b << 8 | c << 16 | d << 24;
    }

    void plug(uint32_t own, uint32_t gateway, const char* router) {
        f.link = true;
        f.ip = own;
        f.mask = ip(255, 255, 255, 0);
        f.gateway = gateway;
        f.router = router;
    }

    Verdict pass(int64_t ms) {
        for (const int64_t end = now + ms; now < end;) {
            now += 50;
            if (answers) f.round = judge.round();
            here = judge.step(f, s.networks, now);
        }
        return here.verdict;
    }

    void answer(bool send) { s.answer(here.net, send); }

    void pull() { f.link = false; }

    void restart() { judge = {}; }
};

static void networks() {
    constexpr uint32_t me = Trip::ip(192, 168, 1, 20), gate = Trip::ip(192, 168, 1, 1);
    const char *home = "a0b0c0d0e0f0", *away = "a0b0c0d0e0f1", *shared = "00005e000107";
    using V = Verdict;
    {
        Trip t;
        t.plug(me, gate, home);
        const bool asks = t.pass(100) == V::Ask && t.here.net.router && t.here.net.range == "192.168.1.0/24";
        t.answer(true);
        const bool sends = t.pass(50) == V::Allowed;
        t.restart();
        const bool again = t.pass(100) == V::Allowed;
        t.restart();
        t.plug(me, gate, away);
        const bool other = t.pass(100) == V::Ask;
        t.answer(false);
        const bool refused = t.pass(50) == V::Refused;
        t.plug(me, gate, home);
        check(asks && sends && again && other && refused && t.pass(50) == V::Allowed,
              "network: asks once in each, the same addresses with another router are another network");
    }
    {
        Trip t;
        t.plug(me, gate, "");
        const bool waits = t.pass(59900) == V::Recognizing;
        check(waits && t.pass(200) == V::Ask && !t.here.net.router,
              "network: the router does not answer: wait, and after a minute it counts as none");
    }
    {
        Trip t;
        t.plug(me, 0, "");
        const bool waits = t.pass(4900) == V::Recognizing, asks = t.pass(200) == V::Ask;
        t.answer(true);
        const bool sends = t.pass(50) == V::Allowed;
        t.plug(me, gate, "");
        const bool stays = t.pass(500) == V::Allowed;
        t.plug(me, gate, away);
        const bool stops = t.pass(50) == V::Ask;
        t.restart();
        check(waits && asks && sends && stays && stops && t.pass(100) == V::Ask,
              "network: a yes without a router says nothing about one with a router");
    }
    {
        Trip t;
        t.plug(me, gate, home);
        t.pass(100);
        t.answer(true);
        t.pass(100);
        t.pull();
        const bool out = t.pass(59000) == V::NoLink;
        t.answers = false;  // the router has not been asked yet
        t.plug(me, gate, home);
        const bool atOnce = t.pass(50) == V::Allowed;
        t.answers = true;
        const bool goesOn = t.pass(1000) == V::Allowed;
        t.pull();
        t.pass(5000);
        t.answers = false;
        t.plug(me, gate, away);
        t.pass(1000);
        t.answers = true;
        check(out && atOnce && goesOn && t.pass(50) == V::Ask,
              "network: cable out for a moment: goes on, and stops as soon as another router answers");
        t.plug(me, gate, home);
        t.pass(1000);
        t.pull();
        t.pass(61000);
        t.answers = false;
        t.plug(me, gate, home);
        const bool first = t.pass(3000) == V::Recognizing;
        t.answers = true;
        check(first && t.pass(50) == V::Allowed, "network: cable out for longer: recognize first, then send");
        t.answers = false;
        t.now += 10000;
        const bool slept = t.pass(3000) == V::Recognizing;
        t.answers = true;
        check(slept && t.pass(50) == V::Allowed, "network: after sleeping: recognize first, then send");
        t.plug(me + (1u << 24), gate, home);
        t.answers = false;
        const bool moved = t.pass(1000) == V::Recognizing;
        t.answers = true;
        check(moved && t.pass(50) == V::Allowed, "network: another address of our own: recognize again");
    }
    {
        Trip t;
        t.plug(me, gate, home);
        t.pass(100);
        t.answer(true);
        t.plug(me, gate, "");
        const bool silent = t.pass(200000) == V::Allowed;
        t.restart();
        const bool waits = t.pass(50000) == V::Recognizing, asks = t.pass(11000) == V::Ask;
        t.plug(me, gate, home);
        check(silent && waits && asks && t.pass(50) == V::Allowed,
              "network: the router fails: goes on, but not after a restart. Back again: no question");
    }
    {
        Trip t;
        t.plug(me, gate, shared);
        t.pass(100);
        t.answer(true);
        const bool sends = t.pass(50) == V::Allowed;
        t.restart();
        t.plug(me + (1u << 24), gate, shared);
        check(sends && t.pass(100) == V::Ask,
              "network: virtual routers look alike: our own address counts, too");
    }
    {
        Settings a;
        a.ready = true;
        a.tx.base = "239.69.1.1";
        a.tx.session = 77;
        for (uint64_t i = 1; i <= kMaxNetworks + 1; ++i)
            a.answer({0xF000000000000000ull + i, "10.0.0.0/24", "", i % 2 == 0, false}, i % 3 == 0);
        a.answer({0xF000000000000000ull + 5, "10.0.0.0/24", "", false, false}, true);
        const std::wstring f =
            envText(L"TEMP") + L"\\tonewire_net_" + std::to_wstring(GetCurrentProcessId()) + L".ini";
        Settings b, c;
        bool ok = a.save(f) && b.load(f) && b.networks.size() == kMaxNetworks &&
                  b.networks[0].id == 0xF000000000000005ull && b.networks[0].send &&
                  b.networks[1].id == 0xF000000000000000ull + kMaxNetworks + 1 &&
                  b.networks[0].seen == today();
        for (size_t i = 0; ok && i < b.networks.size(); ++i)
            ok = a.networks[i].id == b.networks[i].id && a.networks[i].send == b.networks[i].send &&
                 a.networks[i].router == b.networks[i].router && b.networks[i].range == "10.0.0.0/24" &&
                 b.networks[i].id != 0xF000000000000001ull;
        check(ok, "network: the answers survive saving, the one not seen for longest makes room");
        FILE* h = nullptr;
        _wfopen_s(&h, f.c_str(), L"wb");
        fputs("[Send]\nAddress=239.69.7.7\nMachine=12345\n[Network1]\nId=f1\nSend=1\n", h);
        fclose(h);
        check(c.load(f) && c.networks.empty(), "network: settings copied from another PC allow nothing here");
        DeleteFileW(f.c_str());
    }
}

struct Scene {
    std::unique_ptr<Shared> m{new Shared()};
    Settings s;
    Follower f;
    std::vector<Announcement> list;
    std::vector<FollowEvent> events;
    int64_t now = 1000000;
    bool changed = false;

    static Announcement ann(const char* group, const char* origin, uint32_t from = 7) {
        Announcement a;
        a.name = L"Mix";
        a.group = group;
        a.port = 5004;
        a.channels = 2;
        a.format = "L24";
        a.rate = kRate;
        a.payload = 98;
        a.origin = origin;
        a.from = from;
        return a;
    }

    Scene() {
        RxConfig c;
        c.name = L"Mix";
        c.group = "239.69.1.1";
        s.rx.push_back(c);
        m->netState = NET_OK;
        auto& r = m->rx[0];
        r.channels = 2;
        r.first = 0;
        r.sender = 7;
        r.state = RX_PLAYING;
        list.push_back(ann("239.69.1.1", "- 55 1 IN IP4 10.0.0.7"));
        hear(0);
        run(2);
    }

    void hear(size_t i) { list[i].seen = now; }

    void run(int seconds, std::vector<size_t> heard = {}) {
        for (int i = 0; i < seconds; ++i) {
            now += 1000;
            for (size_t k : heard) hear(k);
            if (f.step(s, *m, list, now, events)) changed = true;
        }
    }

    void quiet() { m->rx[0].state = RX_NO_PACKETS; }

    std::string at() const { return s.rx[0].group; }
};

// Sound in the shared memory, and a clock we turn ourselves: listening without a device and without a
// network.
struct Ear {
    std::unique_ptr<Shared> m{new Shared()};
    Tap tap{m.get()};
    int64_t ms = 100000;
    std::vector<float> got;
    double amp[2][kMaxChannels] = {};

    static double hz(int side, int c) { return 200 + 50 * c + 25 * side; }

    Ear() {
        m->channels = 64;
        auto& r = m->rx[0];
        r.channels = 8;
        r.first = 8;
        r.buffer = 960;
        writeClock(m.get(), {qpc(), (double)ms * kBlock, (double)kRate / (double)qpcFreq()});
        for (auto& a : amp)
            for (auto& v : a) v = 1;
    }

    int64_t qpc() const { return (int64_t)(ms * qpcFreq() / 1000); }

    void put(int64_t seq) {
        for (int side = 0; side < 2; ++side)
            for (int c = 0; c < 64; ++c)
                for (int i = 0; i < kBlock; ++i)
                    (side ? m->out : m->in)[c][seq % kRing][i] =
                        (int32_t)(amp[side][c] * 2147483000.0 *
                                  std::sin(2 * 3.14159265358979 * hz(side, c) * (double)(seq * kBlock + i) /
                                           kRate));
        m->rx[0].block[seq % kRing] = seq;
        m->outBlock[seq % kRing] = seq;
    }

    std::vector<float> play(int time, int step = 10) {
        std::vector<float> all;
        for (int t = 0; t < time; t += step) {
            for (int i = 0; i < step; ++i) put(ms + i);
            ms += step;
            std::vector<float> x((size_t)step * 96);
            tap.render(x.data(), step * 48, qpc());
            for (size_t i = 0; i < x.size(); i += 2) {
                if (x[i] != x[i + 1]) return {};
                all.push_back(x[i]);
            }
        }
        return all;
    }
};

static float top(const std::vector<float>& x, size_t from = 0, size_t to = (size_t)-1) {
    float t = 0;
    for (size_t i = from; i < std::min(to, x.size()); ++i) t = std::max(t, std::fabs(x[i]));
    return t;
}

static double part(const std::vector<float>& x, double hz) {
    double s = 0, c = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        const double w = 2 * 3.14159265358979 * hz * (double)i / kRate;
        s += x[i] * std::sin(w);
        c += x[i] * std::cos(w);
    }
    return 2 * std::sqrt(s * s + c * c) / (double)x.size();
}

// A sine follows from its two last values. How far off that is at the worst place: a click, but also a gap
// with a soft edge (0.002 at this level).
static double kink(const std::vector<float>& x, double hz) {
    double t = 0;
    const double k = 2 * std::cos(2 * 3.14159265358979 * hz / kRate);
    for (size_t i = 2; i < x.size(); ++i) t = std::max(t, std::fabs(x[i] - k * x[i - 1] + x[i - 2]));
    return t;
}

constexpr double kClean = 2e-4;

int main() {
    networks();
    {  // does a change interrupt the sound?
        Settings a;
        a.name = L"A";
        a.channels = 8;
        a.bufferMs = 20;
        a.tx.on = true;
        a.tx.base = "239.69.1.1";
        a.adapter = L"1";
        RxConfig r;
        r.group = "239.69.9.9";
        r.channels = 8;
        a.rx.push_back(r);
        auto p = [&](auto change, bool sends = true, bool receives = true, bool same = true) {
            Settings b = a;
            change(b);
            return Sender::pauseFor(a, b, sends, receives, same);
        };
        check(p([](Settings&) {}) == Pause::None && p([](Settings& b) {
                                                        b.listen.db = -3;
                                                        b.tx.lastUsed = "x";
                                                    }) == Pause::None,
              "nothing changed: no question");
        check(p([](Settings& b) { b.name = L"B"; }) == Pause::Moment &&
                  p([](Settings& b) { b.tx.bufferMs += 5; }) == Pause::Moment &&
                  p([](Settings& b) { b.channels = 4; }) == Pause::Moment,
              "name, latency, fewer channels: a moment");
        check(p([](Settings& b) { b.tx.base = "239.69.1.2"; }) == Pause::Listening &&
                  p([](Settings& b) { b.channels = 16; }) == Pause::Listening &&
                  p([](Settings&) {}, true, false, false) == Pause::Listening,
              "address, more streams, adapter: listens first");
        check(p(
                  [](Settings& b) {
                      b.name = L"B";
                      b.channels = 16;
                      b.tx.base = "239.69.1.2";
                  },
                  false) == Pause::None,
              "not sending: nothing to interrupt");
        check(p([](Settings& b) { b.tx.on = false; }) == Pause::None && p([](Settings& b) {
                                                                            b.tx.on = false;
                                                                            b.bufferMs = 30;
                                                                        }) == Pause::Moment,
              "sending switched off: no question about it");
        check(p([](Settings& b) { b.bufferMs = 30; }) == Pause::Moment &&
                  p([](Settings& b) { b.bufferMs = 30; }, true, false) == Pause::None &&
                  p([](Settings& b) {
                      b.bufferMs = 30;
                      b.rx[0].bufferMs = 20;
                  }) == Pause::None &&
                  p([](Settings&) {}, false, true, false) == Pause::Moment,
              "receiving: latency of a stream or the adapter");
    }
    {  // listening
        {
            Ear e;
            e.play(200);
            check(top(e.play(300)) == 0 && e.tap.silent(), "nobody presses: silence");
        }
        {
            Ear e;
            e.play(200);
            e.tap.want(RECEIVED, 10, -20);
            const auto a = e.play(200), b = e.play(1000);
            check(top(a, 0, 48) < 0.012f && std::fabs(top(b) - 0.1f) < 0.001f &&
                      std::fabs(part(b, Ear::hz(0, 10)) - 0.1) < 0.001,
                  "input 11 with -20 dB: the right pitch and level, faded in");
            check(kink(a, Ear::hz(0, 10)) < kClean && kink(b, Ear::hz(0, 10)) < kClean,
                  "no click at the beginning, no gap");
        }
        {
            Ear e;
            e.play(200);
            e.tap.want(SENT, 60, -40);
            e.play(200);
            const auto b = e.play(1000);
            check(std::fabs(part(b, Ear::hz(1, 60)) - 0.01) < 0.0001, "output 61 with -40 dB");
        }
        {
            Ear e;
            e.play(200);
            e.tap.want(RECEIVED, 10, 0);
            const auto a = e.play(2000);
            check(top(a) <= 0.50101f && top(a) > 0.49f, "full level and 0 dB: never above -6 dBFS");
        }
        {
            Ear e;
            e.play(200);
            e.tap.want(RECEIVED, 10, 12);
            check(top(e.play(500)) <= 0.50101f, "more than 0 dB does not exist");
        }
        {
            Ear e;
            e.play(200);
            e.tap.want(RECEIVED, 10, -20);
            e.play(300);
            e.tap.want(0, -1, 0);
            const auto a = e.play(60);
            check(top(a, 0, 480) > 0.05f && top(a, 960 + 48) == 0 && e.tap.silent() &&
                      kink(a, Ear::hz(0, 10)) < kClean,
                  "let go: silent after 20 ms, without a click");
        }
        {
            Ear e;
            e.play(200);
            e.tap.want(RECEIVED, 10, -20);
            e.play(300);
            e.tap.want(RECEIVED, 11, -20);
            const auto a = e.play(100), b = e.play(500);
            check(top(a, 960 - 48, 960 + 96) < 0.01f && kink(b, Ear::hz(0, 11)) < kClean &&
                      part(b, Ear::hz(0, 10)) < 0.001 && std::fabs(part(b, Ear::hz(0, 11)) - 0.1) < 0.001,
                  "another channel: only that one, without a click");
        }
        {
            Ear e;
            e.play(200);
            e.tap.want(RECEIVED, 3, 0);
            check(top(e.play(300)) == 0, "input without a stream: silence");
            e.tap.want(RECEIVED, 10, -20);
            check(top(e.play(300)) > 0.09f, "and then one with a stream");
            e.m->rx[0].channels = 0;
            e.play(20);
            check(top(e.play(200)) == 0, "the stream is taken away while listening: silence");
        }
        {
            Ear e;
            e.play(200);
            e.tap.want(RECEIVED, 10, -20);
            e.play(300);
            e.m->rx[0].buffer = 24000;
            e.play(200);
            const auto b = e.play(500);
            check(std::fabs(part(b, Ear::hz(0, 10)) - 0.1) < 0.001 && kink(b, Ear::hz(0, 10)) < kClean,
                  "latency 500 ms: goes on");
        }
        {
            Ear e;
            e.tap.want(RECEIVED, 64, 0);
            check(top(e.play(100)) == 0, "a channel that does not exist: silence");
        }
        {
            Ear e;
            e.play(200);
            e.tap.want(RECEIVED, 10, -20);
            e.play(200);
            std::vector<float> a;
            for (int i = 0; i < 50; ++i) {
                const auto x = e.play(i % 2 ? 13 : 7, i % 2 ? 13 : 7);
                a.insert(a.end(), x.begin(), x.end());
            }
            check(kink(a, Ear::hz(0, 10)) < kClean && std::fabs(part(a, Ear::hz(0, 10)) - 0.1) < 0.002,
                  "an output that asks irregularly: no gap");
        }
        {
            Ear e;
            e.play(200);
            e.tap.want(RECEIVED, 10, -20);
            e.play(200);
            e.m->rx[0].block[(e.ms - 5) % kRing] = 0;
            const auto a = e.play(100);
            check(kink(a, Ear::hz(0, 10)) > 5 * kClean, "one missing packet: this test would notice a gap");
        }
    }
    check(identity("- 55 1 IN IP4 10.0.0.7") == "- 55 IN IP4 10.0.0.7", "the version does not count");
    check(identity("- 55") == "" && identity("") == "", "half an origin is none");
    {
        Scene x;
        check(x.s.rx[0].origin == "- 55 IN IP4 10.0.0.7", "learns who it is");
    }
    {
        Scene x;
        x.list[0].origin = "- 66 1 IN IP4 10.0.0.9";
        x.list[0].from = 9;
        x.run(90, {0});
        check(x.s.rx[0].origin == "- 55 IN IP4 10.0.0.7",
              "does not learn from a device that sends no packets");
    }
    {
        Scene x;
        x.list.push_back(Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7"));
        x.run(60, {1});
        check(x.at() == "239.69.1.1", "never while packets come");
    }
    {
        Scene x;
        x.list.push_back(Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7"));
        x.list.erase(x.list.begin());
        x.quiet();
        x.run(5, {0});
        const bool before = x.at() == "239.69.1.1";
        x.run(2, {0});
        check(before && x.at() == "239.69.2.2" && x.events.size() == 1 && x.events[0].did == Did::Moved &&
                  x.s.rx[0].origin == "- 55 IN IP4 10.0.0.7",
              "goes with it after 5 s of silence");
    }
    {
        Scene x;
        x.list.push_back(Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7"));
        x.quiet();
        x.run(12, {1});
        const bool before = x.at() == "239.69.1.1";
        x.run(12, {1});
        check(before && x.at() == "239.69.2.2",
              "without a deletion it waits until the old announcement stays away");
    }
    {
        Scene x;
        x.list.push_back(Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7"));
        x.quiet();
        x.run(60, {0, 1});
        check(x.at() == "239.69.1.1", "not if the old address is still announced");
    }
    {
        Scene x;
        x.list.erase(x.list.begin());
        x.list.push_back(Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7"));
        x.list.push_back(Scene::ann("239.69.3.3", "- 55 2 IN IP4 10.0.0.7"));
        x.quiet();
        x.run(60, {0, 1});
        check(x.at() == "239.69.1.1", "not if there are two places");
    }
    {
        Scene x;
        x.list.erase(x.list.begin());
        x.list.push_back(Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7"));
        x.hear(0);
        x.run(3);
        x.quiet();
        x.run(60);
        check(x.at() == "239.69.1.1", "not to an announcement from before the silence");
    }
    {
        Scene x;
        x.list[0] = Scene::ann("239.69.2.2", "- 56 2 IN IP4 10.0.0.7");
        x.quiet();
        x.run(60, {0});
        check(x.at() == "239.69.1.1", "not to another session");
    }
    // only the name or only the address of the sender is new
    auto alike = [](const char* origin, const wchar_t* name, int played, int twin,
                    int late) {  // twin: heard so many seconds before the end, late: so many after
        Scene x;
        x.run(played - twin, {0});
        auto a = Scene::ann("239.69.2.2", origin, 9);
        a.name = name;
        if (twin) {
            x.list.push_back(a);
            x.run(twin, {0, 1});
        }
        x.quiet();
        x.list.erase(x.list.begin());
        if (!twin) {
            x.run(late);
            x.list.push_back(a);
        }
        x.run(60, {0});
        return x;
    };
    const char* same = "- 55 2 IN IP4 10.0.0.7";
    const char* newIp = "- 55 2 IN IP4 10.0.0.9";
    {
        const Scene x = alike(same, L"Other", 90, 0, 3);
        check(x.at() == "239.69.2.2" && x.s.rx[0].name == L"Other",
              "renamed and moved: goes with it and takes the name");
    }
    {
        const Scene x = alike(newIp, L"Mix", 90, 0, 3);
        check(x.at() == "239.69.2.2" && x.s.rx[0].origin == "- 55 IN IP4 10.0.0.9",
              "new IP address and moved: goes with it");
    }
    {
        const Scene x = alike(newIp, L"Mix", 90, 2, 0);
        check(x.at() == "239.69.2.2", "announced 2 s before the end: still counts as new");
    }
    {
        const Scene x = alike(newIp, L"Mix", 90, 30, 0);
        check(x.at() == "239.69.1.1", "was there before: a second device of the same kind");
    }
    {
        const Scene x = alike(same, L"Other", 90, 30, 0);
        check(x.at() == "239.69.1.1",
              "was there before: another stream of a device that numbers them all the same");
    }
    {
        const Scene x = alike(newIp, L"Mix", 20, 0, 3);
        check(x.at() == "239.69.1.1", "listened too short to know what is new");
    }
    {
        const Scene x = alike(newIp, L"Mix", 90, 0, 400);
        check(x.at() == "239.69.1.1", "turned up long after: another device");
    }
    {
        const Scene x = alike(newIp, L"Other", 90, 0, 3);
        check(x.at() == "239.69.1.1", "name and address new: not");
    }
    {
        const Scene x = alike("- 56 2 IN IP4 10.0.0.7", L"Mix", 90, 0, 3);
        check(x.at() == "239.69.1.1", "session new: not");
    }
    {
        Scene x;
        x.run(90, {0});
        x.list.push_back(Scene::ann("239.69.1.1", newIp, 9));
        x.m->rx[0].sender = 9;
        x.run(3, {1});
        check(x.s.rx[0].origin == "- 55 IN IP4 10.0.0.9" && x.at() == "239.69.1.1",
              "new IP address at the same place: learned, stays");
    }
    {
        Scene x;
        x.list[0].name = L"Other";
        x.run(70, {0});
        check(x.s.rx[0].name == L"Other", "renamed at the same place: takes the name");
    }
    {
        Scene x;
        x.f = Follower();
        x.s.rx[0].name = L"Typed";
        x.run(130, {0});
        check(x.s.rx[0].name == L"Typed", "a name typed by the user stays");
    }
    {  // another number of channels or another format
        auto turn = [](int size, int channels, uint32_t bytes) {
            Scene x;
            x.s.channels = size;
            x.run(10, {0});
            x.list[0].channels = channels;
            x.m->rx[0].state = RX_BAD_FORMAT;
            x.m->rx[0].bytes = bytes;
            return x;
        };
        {
            Scene x = turn(8, 8, 1152);
            x.run(1, {0});
            const bool before = x.events.empty();
            x.run(3, {0});
            check(before && x.events.size() == 1 && x.events[0].did == Did::Changed && x.s.rx.size() == 1 &&
                      x.s.rx[0].channels == 8 && x.s.rx[0].first == 0 && x.at() == "239.69.1.1",
                  "2 become 8 channels: connects again after 2 s");
        }
        {
            Scene x = turn(8, 8, 576);
            x.run(60, {0});
            check(x.events.empty() && x.s.rx[0].channels == 2,
                  "announced and arriving do not match: nothing happens");
        }
        {
            Scene x = turn(8, 8, 1152);
            x.m->rx[0].sender = 9;
            x.list[0].from = 9;
            x.run(60, {0});
            check(x.events.empty() && x.s.rx[0].channels == 2,
                  "wrong packets from another device: nothing happens");
        }
        {
            Scene x = turn(8, 8, 1152);
            x.list[0].from = 9;
            x.run(60, {0});
            check(x.events.empty() && x.s.rx[0].channels == 2,
                  "announced by another device: nothing happens");
        }
        {
            Scene x = turn(8, 2, 1152);
            x.run(60, {0});
            check(x.events.empty() && x.s.rx.size() == 1, "no new announcement: waits, stays on the list");
        }
        {
            Scene x = turn(2, 8, 1152);
            x.run(9, {0});
            const bool before = x.events.empty() && x.s.rx.size() == 1;
            x.run(3, {0});
            const bool off =
                x.s.rx.empty() && x.events.size() == 1 && x.events[0].did == Did::Removed && x.f.waiting();
            x.m->rx[0].channels = 0;
            x.run(20, {0});
            const bool stays = x.s.rx.empty();
            x.s.channels = 8;
            x.run(1, {0});
            check(before && off && stays && x.s.rx.size() == 1 && x.s.rx[0].channels == 8 &&
                      x.events.back().did == Did::Back && !x.f.waiting(),
                  "no room: off the list after 10 s, back when the interface grows");
        }
        {
            Scene x = turn(2, 8, 1152);
            x.run(12, {0});
            x.m->rx[0].channels = 0;
            x.list[0].channels = 2;
            x.run(1, {0});
            check(x.s.rx.size() == 1 && x.s.rx[0].channels == 2 && !x.f.waiting(),
                  "no room, then 2 channels again: back");
        }
        {
            Scene x = turn(2, 8, 1152);
            x.run(12, {0});
            x.m->rx[0].channels = 0;
            RxConfig o;
            o.name = L"Two";
            o.group = "239.69.3.3";
            x.s.rx.push_back(o);
            x.run(1, {0});
            x.s.rx.clear();
            x.s.channels = 8;
            x.run(5, {0});
            check(x.s.rx.empty() && !x.f.waiting(),
                  "the user chose another stream: does not come back by itself");
        }
        {
            Scene x;
            x.s.channels = 16;
            RxConfig o;
            o.name = L"Two";
            o.group = "239.69.3.3";
            o.first = 2;
            x.s.rx.push_back(o);
            x.run(10, {0});
            x.list[0].channels = 8;
            x.m->rx[0].state = RX_BAD_FORMAT;
            x.m->rx[0].bytes = 1152;
            x.run(5, {0});
            check(x.s.rx.size() == 2 && x.s.rx[0].first == 4 && x.s.rx[0].channels == 8 &&
                      x.s.rx[1].first == 2,
                  "another stream in the way: moves to free inputs, the other one stays");
        }
        {
            Scene x = turn(8, 2, 576);
            x.list[0].problem = Problem::Rate;
            x.run(12, {0});
            const bool off = x.s.rx.empty() && x.f.waiting();
            x.m->rx[0].channels = 0;
            x.run(5, {0});
            const bool stays = x.s.rx.empty();
            x.list[0].problem = Problem::None;
            x.run(1, {0});
            check(off && stays && x.s.rx.size() == 1, "96 kHz: off the list, back when it is 48 kHz again");
        }
        {
            Scene x = turn(8, 2, 192);
            x.list[0].format = "L16";
            x.run(5, {0});
            check(x.s.rx[0].format == "L16" && x.events.size() == 1, "L24 becomes L16: connects again");
        }
        {
            Scene x = turn(8, 8, 1152);
            x.f = Follower();
            x.s.rx[0].channels = 2;
            x.run(5, {0});
            const bool known = x.s.rx[0].channels == 8;
            Scene y = turn(8, 8, 1152);
            y.f = Follower();
            y.s.rx[0].origin = "- 99 IN IP4 10.0.0.1";
            y.run(30, {0});
            check(known && y.s.rx[0].channels == 2,
                  "changed while the app was closed: only if the announcement is the known one");
        }
        {
            Scene x;
            x.s.channels = 8;
            x.list[0] = Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7");
            x.list[0].channels = 8;
            x.quiet();
            x.run(60, {0});
            check(x.at() == "239.69.2.2" && x.s.rx[0].channels == 8 && x.events.size() == 1 &&
                      x.events[0].did == Did::Moved,
                  "new address and 8 channels: goes with it");
        }
        {
            Scene x;
            x.list[0] = Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7");
            x.list[0].channels = 8;
            x.quiet();
            x.run(60, {0});
            check(x.s.rx.empty() && x.events.size() == 1 && x.events[0].did == Did::Removed && x.f.waiting(),
                  "new address and 8 channels, no room: off the list");
        }
    }
    {
        Scene x;
        x.list[0] = Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7");
        x.quiet();
        x.m->netState = NET_NO_ADAPTER;
        x.run(60, {0});
        check(x.at() == "239.69.1.1", "not while our own cable is out");
    }
    {
        Scene x;
        x.list[0] = Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7");
        RxConfig o;
        o.name = L"Two";
        o.group = "239.69.2.2";
        o.first = 2;
        x.s.rx.push_back(o);
        x.quiet();
        x.run(60, {0});
        check(x.at() == "239.69.1.1", "not onto a stream we already receive");
    }
    {
        Scene x;
        x.s.rx[0].origin.clear();
        x.list[0] = Scene::ann("239.69.2.2", "- 55 2 IN IP4 10.0.0.7");
        x.quiet();
        x.run(60, {0});
        check(x.at() == "239.69.1.1", "entered by hand: stays where it is");
    }
    {  // settings
        Settings a;
        a.ready = true;
        a.channels = 8;
        a.bufferMs = 3;
        a.tx.base = "239.69.9.9";
        a.tx.session = 4000000000u;
        a.tx.bufferMs = 100;
        RxConfig c;
        c.name = L"Stage 1–2 äöü";
        c.group = "239.69.1.1";
        c.bufferMs = 500;
        c.origin = "- 55 IN IP4 10.0.0.7";
        a.rx.push_back(c);
        a.listen.output = L"{0.0.0.00000000}.{12345678-aaaa-bbbb-cccc-1234567890ab}";
        a.listen.outputName = L"Headphones äöü (Test; [1])";
        a.listen.db = -33;
        wchar_t d[MAX_PATH];
        GetTempPathW(MAX_PATH, d);
        const std::wstring f =
            std::wstring(d) + L"tonewire_unit_" + std::to_wstring(GetCurrentProcessId()) + L".ini";
        Settings b;
        const bool ok = a.save(f) && b.load(f);
        check(ok && b.bufferMs == 3 && b.tx.bufferMs == 100 && b.tx.session == 4000000000u &&
                  b.rx.size() == 1 && b.rx[0].bufferMs == 500 && b.rx[0].origin == c.origin &&
                  b.rx[0].name == c.name && b.listen.output == a.listen.output &&
                  b.listen.outputName == a.listen.outputName && b.listen.db == -33 &&
                  Settings().listen.output.empty() && Settings().listen.db == -20,
              "settings survive saving");
        FILE* h = nullptr;
        _wfopen_s(&h, f.c_str(), L"wb");
        fputs("[Interface]\nReady=1\nName=Tonewire\nChannels=2\nBufferMs=2\n[Send]\nAddress=239.69.7.7\nPort="
              "5004\nBufferMs=101\n",
              h);
        fclose(h);
        Settings o;
        o.load(f);
        Settings n = o;
        n.tx.base = "239.69.8.8";
        n.save(f);
        Settings r;
        r.load(f);
        check(o.tx.session && r.tx.session == o.tx.session,
              "file of 2.0: the number stays, also with a new address");
        {
            FILE* q = nullptr;
            _wfopen_s(&q, f.c_str(), L"wb");
            fputs("[Send]\nAddress=239.69.7.7\nSession=4711\nMachine=12345\n", q);
            fclose(q);
            Settings u;
            u.load(f);
            check(!u.tx.session, "settings copied from another PC: the number does not come along");
        }
        check(o.bufferMs == 50 && o.tx.bufferMs == 10, "latency out of range: the default");
        printf("      session of the old file: %u\n", o.tx.session);
        DeleteFileW(f.c_str());
    }
    printf(g_bad ? "%d BAD\n" : "all good\n", g_bad);
    return g_bad != 0;
}
