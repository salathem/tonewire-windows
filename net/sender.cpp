// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include <winsock2.h>
#include <ws2tcpip.h>
#include "sender.h"
#include "adapter.h"
#include <ctime>
#include <random>

namespace tw {

void Sender::start(Shared* s, const PtpListener* ptp, const Browser* browser, const Gate* gate) {
    stop();
    s_ = s;
    ptp_ = ptp;
    browser_ = browser;
    gate_ = gate;
    quit_ = false;
    plan_ = {};
    used_.clear();
    oldIp_.clear();
    s->txState = TX_OFF;
    s->txStreams = 0;
    s->txPackets = 0;
    s->txErrors = 0;
    s->txEmpty = 0;
    s->txJumps = 0;
    s->txForeign = 0;
    changed_ = true;
    careThread_ = std::thread([this] { care(); });
}

void Sender::stop() {
    quit_ = true;
    if (careThread_.joinable()) careThread_.join();
}

Sender::Plan Sender::planOf(const Settings& set) {
    Plan p;
    p.on = set.tx.on && validTxBase(set.tx.base);
    p.name = set.name;
    p.channels = set.channels;
    p.streams = tw::txStreams(set.channels);
    p.tx = set.tx;
    return p;
}

Pause Sender::pauseFor(const Settings& now, const Settings& next, bool sending, bool receiving,
                       bool sameAdapter) {
    const Plan a = planOf(now), b = planOf(next);
    if (!b.on) sending = false;  // switched off on purpose: nothing to ask
    if (sending && a.on &&
        (!sameAdapter ||
         (b.on && (a.tx.base != b.tx.base || a.tx.port != b.tx.port || b.streams > a.streams))))
        return Pause::Listening;
    if (sending && a.on && !(a == b)) return Pause::Moment;
    if (receiving && !sameAdapter) return Pause::Moment;
    if (receiving)
        for (const auto& r : now.rx)
            for (const auto& n : next.rx)
                if (n.sameStream(r) &&
                    (n.bufferMs ? n.bufferMs : next.bufferMs) != (r.bufferMs ? r.bufferMs : now.bufferMs))
                    return Pause::Moment;
    return Pause::None;
}

void Sender::configure(const Settings& set) {
    const Plan p = planOf(set);
    std::lock_guard<std::mutex> l(lock_);
    if (p == plan_) return;
    if (!p.on)
        used_.clear();
    else if (used_.empty())
        used_ = set.tx.lastUsed;  // turned off: next time it listens again
    plan_ = p;
    changed_ = true;
}

void Sender::reopen() {
    quietly_ = true;
    changed_ = true;
}

std::string Sender::description(int i) const {
    std::lock_guard<std::mutex> l(lock_);
    return i >= 0 && i < (int)sdp_.size() ? sdp_[(size_t)i] : std::string();
}

bool Sender::pause(int ms) {
    for (int k = 0; k < ms; k += 50) {
        if (quit_ || changed_) return false;
        Sleep(50);
    }
    return !quit_ && !changed_;
}

std::string Sender::place() const {
    std::lock_guard<std::mutex> l(lock_);
    return used_;
}

// It may only go on without listening where it was itself: same first address, port, adapter and IP address,
// and not more streams.
static bool covers(const std::string& used, const std::string& where, int streams) {
    return used.size() > where.size() && !used.compare(0, where.size(), where) &&
           atoi(used.c_str() + where.size()) >= streams;
}

// Does someone else announce one of our addresses? Our own announcements from before a change of the IP
// address do not count.
uint32_t Sender::occupied(const Plan& p, uint32_t ip) {
    const int64_t j = msNow();
    oldIp_.erase(std::remove_if(oldIp_.begin(), oldIp_.end(), [&](const auto& o) { return o.second < j; }),
                 oldIp_.end());
    for (const auto& a : browser_->list()) {
        if (a.port != p.tx.port || a.from == ip || j - a.seen > 60000) continue;
        if (std::any_of(oldIp_.begin(), oldIp_.end(), [&](const auto& o) { return o.first == a.from; }))
            continue;
        for (int i = 0; i < p.streams; ++i)
            if (a.group == nthGroup(p.tx.base, i)) return a.from;
    }
    return 0;
}

void Sender::care() {
    while (!quit_) {
        Plan p;
        {
            std::lock_guard<std::mutex> l(lock_);
            p = plan_;
            changed_ = false;
            sdp_.clear();
            quietly_ = false;
        }
        s_->txForeign = 0;
        if (!p.on) {
            s_->txState = TX_OFF;
            s_->txStreams = 0;
            while (pause(200)) {}
            continue;
        }
        s_->txBuffer = (uint32_t)(p.tx.bufferMs * kRate / 1000);
        s_->txStreams = (uint32_t)p.streams;
        const uint32_t index = s_->adapterIndex, ip = s_->adapterIp;
        Adapter a;
        if (!index || !findAdapter(
                          [&] {
                              wchar_t t[32] = L"";
                              in_addr x{};
                              x.s_addr = ip;
                              InetNtopW(AF_INET, &x, t, 32);
                              return std::wstring(t);
                          }(),
                          a)) {
            s_->txState = TX_NO_ADAPTER;
            pause(500);
            continue;
        }
        if (a.wifi) {
            s_->txState = TX_WIFI;
            pause(1000);
            continue;
        }  // multicast over Wi-Fi floods the whole network
        if (!gate_->open(ip)) {  // a new network: wait for the answer of the user
            Reader reader(p.channels);
            int64_t n = 0;
            s_->ptpHeard = 0;
            s_->ptpLocked = 0;
            uint64_t asked = 0;
            do {
                const Here h = gate_->here();
                const Verdict v = h.verdict;
                s_->txState = v == Verdict::Ask       ? TX_ASK
                              : v == Verdict::Refused ? TX_REFUSED
                                                      : TX_RECOGNIZING;
                if (v == Verdict::Ask || v == Verdict::Refused) asked = h.net.id;
                meter(reader, n, p.channels);
            } while (pause(100) && !gate_->open(ip) && s_->adapterIndex == index && s_->adapterIp == ip);
            for (auto& x : s_->txPeak) x = 0;
            if (asked && asked == gate_->here().net.id) {
                std::lock_guard<std::mutex> l(lock_);
                used_.clear();  // after a yes it listens first, wherever it sent before
            }
            continue;
        }
        mac_ = a.mac;
        std::vector<uint32_t> group;
        for (int i = 0; i < p.streams; ++i) {
            in_addr g{};
            inet_pton(AF_INET, nthGroup(p.tx.base, i).c_str(), &g);
            group.push_back(g.s_addr);
        }

        // Listen first whether the addresses are free. Not needed to go on where the last run stopped.
        char t[32];
        in_addr own{};
        own.s_addr = ip;
        inet_ntop(AF_INET, &own, t, sizeof t);
        std::string where = p.tx.base + ":" + std::to_string(p.tx.port) + "@" + utf8(mac_) + "/" + t;
        const Here here = gate_->here();
        if (here.answered) where += "#" + std::to_string(here.net.id);
        where += " ";
        const bool resume = covers(place(), where, p.streams) && !occupied(p, ip);
        if (!resume) {
            s_->txState = TX_CHECKING;
            uint32_t foreign = occupied(p, ip);
            const int64_t begin = msNow();
            const auto s = openShared(ip, p.tx.port, 1 << 20, nullptr);
            for (uint32_t g : group)
                if (s != kNoSocket) joinGroup(s, g, index, true);
            while (!foreign && msNow() - begin < p.tx.checkSeconds * 1000 && !quit_ && !changed_ &&
                   gate_->open(ip)) {
                if (s == kNoSocket) {
                    Sleep(50);
                    foreign = occupied(p, ip);
                    continue;
                }
                fd_set f;
                FD_ZERO(&f);
                FD_SET((SOCKET)s, &f);
                timeval w{0, 100000};
                if (select(0, &f, nullptr, nullptr, &w) > 0) {
                    // Windows hands a socket only the groups it joined itself, so whatever comes is meant for
                    // one of ours.
                    char b[2048];
                    sockaddr_in from{};
                    int fl = sizeof from;
                    if (recvfrom((SOCKET)s, b, sizeof b, 0, (sockaddr*)&from, &fl) > 0)
                        foreign = from.sin_addr.s_addr;
                } else
                    foreign = occupied(p, ip);
            }
            if (s != kNoSocket) closesocket((SOCKET)s);
            if (quit_ || changed_ || !gate_->open(ip)) continue;
            if (foreign) {
                s_->txForeign = foreign;
                s_->txState = TX_ADDRESS_TAKEN;
                pause(30000);
                continue;
            }
        }

        std::vector<unsigned long long> sockets;
        bool ok = true;
        for (uint32_t g : group) {
            sockets.push_back(openSender(ip, index, p.tx.hops, g, p.tx.port));
            ok = ok && sockets.back() != kNoSocket;
        }
        if (ok) {
            s_->txState = TX_WAIT_CLOCK;
            runQuit_ = false;
            runThread_ = std::thread([=] { run(p, sockets, ip); });
            {
                std::lock_guard<std::mutex> l(lock_);
                // Not with the address that Windows gives itself while the router is off: as soon as the right
                // one is back, it goes on where it was.
                if (plan_ == p && !here.linkLocal) used_ = where + std::to_string(p.streams);
            }
            std::mt19937 random(std::random_device{}());
            const int64_t began = msNow();
            int64_t next = 0, locked = 0, unlocked = 0;
            sayPtp_ = false;
            ptpId_ = 0;
            while (pause(100)) {
                if (s_->adapterIndex != index || s_->adapterIp != ip || !gate_->open(ip)) break;
                const int64_t j = msNow();
                Clock c;
                const bool has = ptp_->clock(c);
                s_->ptpHeard = ptp_->heard();
                s_->ptpLocked = has;
                s_->ptpId = ptp_->id();
                if (!s_->txOffsetValid) continue;
                // Name the clock 2 s after we follow it, take it back 10 s after it is gone. Never name one
                // we do not follow.
                if (has) {
                    unlocked = 0;
                    if (!locked) locked = j;
                } else {
                    locked = 0;
                    if (!unlocked) unlocked = j;
                }
                const uint64_t id = ptp_->id();
                bool say = sayPtp_;
                if (has && id && j - locked >= 2000) say = true;
                if (!has && j - unlocked >= 10000) say = false;
                if (say != sayPtp_ || (say && has && id != ptpId_)) {
                    sayPtp_ = say;
                    ptpId_ = say ? id : 0;
                    next = 0;
                }
                s_->txState = sayPtp_ ? TX_IN_SYNC : TX_OWN_CLOCK;
                s_->txForeign = occupied(p, ip);
                if (j >= next &&
                    (sayPtp_ || !ptp_->heard() || next ||
                     j - began > 10000)) {  // clock heard but not ready: wait a moment with the first one
                    announce(p, ip, index, false);
                    // Some consoles drop a stream after 40 s without an announcement: three may get lost.
                    next = j + std::uniform_int_distribution<int>(9000, 11000)(random);
                }
            }
            for (int k = 0; k < 3 && !quietly_; ++k) {
                announce(p, ip, index, true);
                Sleep(20);
            }
            runQuit_ = true;
            runThread_.join();
            oldIp_.push_back({ip, msNow() + 60000});
        }
        for (auto k : sockets)
            if (k != kNoSocket) closesocket((SOCKET)k);
        if (!ok) pause(500);
    }
    s_->txState = TX_OFF;
    s_->txStreams = 0;
}

void Sender::announce(const Plan& p, uint32_t ip, unsigned long index, bool end) {
    std::vector<std::string> now;
    {
        std::lock_guard<std::mutex> l(lock_);
        if (end && sdp_.empty()) return;
        sdp_.resize((size_t)p.streams);
        version_.resize((size_t)kMaxTx);
        for (int i = 0; i < p.streams; ++i) {
            Description d;
            d.name = txStreamName(p.name, p.channels, i);
            d.group = nthGroup(p.tx.base, i);
            d.port = p.tx.port;
            d.channels = txStreamChannels(p.channels);
            d.session = p.tx.session + (uint32_t)i;
            d.payload = p.tx.payload;
            d.ttl = p.tx.hops;
            d.mac = mac_;
            d.ptpId = sayPtp_ ? ptpId_ : 0;
            d.ptpDomain = p.tx.ptpDomain;
            // Something changed: higher version, also across restarts. A deletion names the last one.
            auto& v = version_[(size_t)i];
            auto& t = sdp_[(size_t)i];
            if (!end && buildSdp(d, ip, v) != t) {
                v = std::max(v + 1, (uint32_t)((uint64_t)time(nullptr) + 2208988800ull));
                t = buildSdp(d, ip, v);
            }
        }
        now = sdp_;
    }
    in_addr g{};
    inet_pton(AF_INET, "239.255.255.255", &g);
    const auto k = openSender(ip, index, 255, g.s_addr, 9875);
    if (k == kNoSocket) return;
    for (const auto& t : now) {
        const auto b = buildSap(t, ip, end);
        if (gate_->allows(ip)) send((SOCKET)k, b.data(), (int)b.size(), 0);
    }
    closesocket((SOCKET)k);
}

void Sender::meter(Reader& reader, int64_t& n, int channels) {
    std::vector<int32_t> tone((size_t)kBlock * channels), peak((size_t)channels);
    if (Clock c; readClock(s_, c)) {
        const int64_t to = (int64_t)at(c, qpcNow()) / kBlock;
        if (n > to || to - n > 300) {
            n = to - 100;
            reader.reset();
        }
        for (; n < to; ++n) {
            reader.read(
                s_->outBlock, channels, n * kBlock, kBlock, [&](int ch) { return s_->out[ch]; },
                [&](int ch) { return tone.data() + (size_t)ch * kBlock; });
            for (size_t i = 0; i < tone.size(); ++i)
                peak[i / kBlock] = std::max(peak[i / kBlock], std::abs(tone[i] >> 8));
        }
    }
    for (int ch = 0; ch < channels; ++ch) s_->txPeak[ch] = peak[(size_t)ch];
}

constexpr int kGroup = 4;               // packets per stream in a row when catching up
constexpr int kStuck = 5;               // late by so many ms counts as stuck
constexpr double kGroupEvery = 0.0006;  // seconds from group to group: made up for in less than a fifth of
                                        // the stall (allowed: a quarter)

// The fast part: one packet per stream and millisecond.
void Sender::run(Plan plan, std::vector<unsigned long long> sockets, uint32_t ip) {
    audioPriority(L"Tonewire sending");
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    const int all = plan.channels, per = txStreamChannels(all), streams = plan.streams;
    std::random_device random;
    std::vector<uint32_t> ssrc;
    std::vector<uint16_t> seq;
    for (int i = 0; i < streams; ++i) {
        ssrc.push_back(random());
        seq.push_back((uint16_t)random());
    }
    std::vector<uint8_t> p(12 + (size_t)kBlock * 3 * per);
    std::vector<int32_t> tone((size_t)kBlock * all);
    std::vector<int32_t> peak((size_t)all);
    Reader reader(all);
    // After a crash it goes on with the same timestamps.
    int64_t n = -1;
    uint32_t offset = s_->txOffset;
    bool valid = s_->txOffsetValid != 0, had = false;
    uint32_t player = 0;   // whose sound is sent,
    int64_t since = 0;     // since when,
    uint64_t missing = 0;  // and how much of it did not come in time
    int64_t offSince = 0, checked = 0, peaked = 0;
    const int64_t begin = msNow();
    int inRow = 0;
    int64_t groupAt = 0;
    bool behind = false;
    while (!runQuit_) {
        Clock c;
        if (!readClock(s_, c)) {
            Sleep(10);
            continue;
        }
        const int64_t t = qpcNow();
        const double now = at(c, t);
        if (n >= 0 && !behind && now >= (double)((n + 1 + kStuck) * kBlock)) {
            behind = true;
            ++stuck_;
        }
        if (n < 0 || std::fabs(now - (double)(n * kBlock)) > kRate / 10) {
            const int64_t next = (int64_t)now / kBlock;
            if (n >= 0) {
                ++s_->txJumps;
                if (next > n && next - n < 10000) leftOut_ += (uint64_t)(next - n) * (uint64_t)streams;
            }  // longer: the PC was asleep
            n = next;
            reader.reset();
        }
        // Behind after a stall: what was missed goes out in small groups, the oldest first, so that no switch
        // or receiver is flooded. The timers of Windows need a whole millisecond, so this short pause is
        // waited out awake: at most 18 ms in all.
        if (now >= (double)((n + 1) * kBlock) && inRow >= kGroup) {
            while (qpcNow() - groupAt < kGroupEvery * qpcFreq()) YieldProcessor();
            inRow = 0;
            continue;
        }
        if (now < (double)((n + 1) * kBlock)) {
            inRow = 0;
            behind = false;
            LARGE_INTEGER w;
            w.QuadPart =
                -(LONGLONG)(std::min(((double)((n + 1) * kBlock) - now) / c.perTick / qpcFreq(), 0.05) *
                            1e7) -
                1;
            SetWaitableTimer(timer, &w, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 100);
            continue;
        }
        const int64_t j = msNow();
        if (j - checked >= 100) {  // timestamps follow the network clock, otherwise they just go on
            checked = j;
            Clock g;
            const bool has = ptp_->clock(g);
            const uint32_t should = has ? (uint32_t)(int64_t)std::llround(at(g, t) - now) : offset;
            // Wait for the clock at the beginning, otherwise the timestamps jump right after the start.
            if (!valid && !has && j - begin < (ptp_->heard() ? 8000 : 2500)) {
                n = -1;
                checked = 0;
                Sleep(20);
                continue;
            }
            if (!valid) {
                offset = has ? should : random();
                valid = true;
            } else if (std::abs((int32_t)(should - offset)) <= kBlock)
                offSince = 0;
            else if (!offSince)
                offSince = j;
            else if (j - offSince > 500) {
                offset = should;
                offSince = 0;
                ++s_->txJumps;
            }
            s_->txOffset = offset;
            s_->txOffsetValid = 1;
        }
        const int empty = reader.read(
            s_->outBlock, all, n * kBlock, kBlock, [&](int ch) { return s_->out[ch]; },
            [&](int ch) { return tone.data() + (size_t)ch * kBlock; });
        // A gap: the program delivers, but too late. So it only counts once the same program goes on. One
        // that ends leaves none, nor does one that begins, while what was there before it runs out.
        if (const uint32_t who = s_->txPid; who != player) {
            player = who;
            since = j;
            missing = 0;
            had = false;
        }
        if (!player || j - s_->txSeen >= 200)
            had = false;
        else if (!empty) {
            s_->txEmpty += missing;
            missing = 0;
            had = true;
        } else if (had && j - since >= 200)
            missing += (uint64_t)empty;
        const uint32_t ts = (uint32_t)(n * kBlock) + offset;
        ++n;
        if (!inRow++) groupAt = t;
        for (int k = 0; k < streams; ++k) {
            const uint16_t q = seq[(size_t)k]++;
            const uint32_t id = ssrc[(size_t)k];
            p[0] = 0x80;
            p[1] = (uint8_t)plan.tx.payload;
            p[2] = (uint8_t)(q >> 8);
            p[3] = (uint8_t)q;
            for (int i = 0; i < 4; ++i) {
                p[4 + i] = (uint8_t)(ts >> (24 - 8 * i));
                p[8 + i] = (uint8_t)(id >> (24 - 8 * i));
            }
            for (int ch = 0; ch < per; ++ch) {
                const int32_t* v = tone.data() + (size_t)(k * per + ch) * kBlock;
                uint8_t* z = p.data() + 12 + ch * 3;
                int32_t top = peak[(size_t)(k * per + ch)];
                for (int i = 0; i < kBlock; ++i, z += per * 3) {
                    const int32_t x = v[i];
                    z[0] = (uint8_t)(x >> 24);
                    z[1] = (uint8_t)(x >> 16);
                    z[2] = (uint8_t)(x >> 8);
                    const int32_t m = x < 0 ? -(x >> 8) : x >> 8;
                    if (m > top) top = m;
                }
                peak[(size_t)(k * per + ch)] = top;
            }
            if (!gate_->allows(ip)) continue;
            if (send((SOCKET)sockets[(size_t)k], (const char*)p.data(), (int)p.size(), 0) == (int)p.size())
                ++s_->txPackets;
            else
                ++s_->txErrors;
        }
        if (j - peaked >= 100) {
            peaked = j;
            for (int ch = 0; ch < all; ++ch) {
                s_->txPeak[ch] = peak[(size_t)ch];
                peak[(size_t)ch] = 0;
            }
        }
    }
    for (auto& x : s_->txPeak) x = 0;
    CloseHandle(timer);
}

}  // namespace tw
