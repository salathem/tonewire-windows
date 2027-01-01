// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include "receiver.h"
#include "adapter.h"

namespace tw {

constexpr int64_t kSoon = 3000, kSeldom = 15000;  // join again so often as long as nothing comes,
constexpr int64_t kSoonFor = 60000;               // seldom after this time
constexpr int32_t kSilent = 839, kLoud = 26527;   // -80 and -50 dBFS of 24 bit

// ---------------------------------------------------------------- Start, stop, main loop
void Receiver::start(Shared* s, const PtpListener* ptp) {
    stop();
    s_ = s;
    ptp_ = ptp;
    quit_ = false;
    // If an audio program is already running, the clock of the previous run is still there: go on without a
    // seam.
    if (s->clockSeq & 1) {
        ++s->clockSeq;
        s->clockValid = 0;
    }  // the previous app died while writing it
    rate_ = kRate;
    if (readClock(s, clock_))
        rate_ = clock_.perTick * qpcFreq();
    else
        s->txOffsetValid = 0;
    if (!s->clockValid) clock_ = {qpcNow(), (double)(kFirstBlock * kBlock), rate_ / qpcFreq()};
    writeClock(s, clock_);
    for (auto& r : s->rx) {
        r.channels = 0;
        r.state = RX_STARTING;
        for (auto& b : r.block) b.store(0, std::memory_order_relaxed);
    }
    for (int i = 0; i < kMaxRx; ++i) {
        stream_[i] = {};
        stream_[i].index = (unsigned)i;
        stream_[i].out = &s->rx[i];
    }
    leader_ = -1;
    follow_ = CLOCK_PC;
    index_ = ip_ = 0;
    portsTried_ = 0;
    changed_ = true;
    event_ = WSACreateEvent();
    thread_ = std::thread([this] { run(); });
}

void Receiver::stop() {
    quit_ = true;
    if (event_) WSASetEvent((WSAEVENT)event_);
    if (thread_.joinable()) thread_.join();
    if (event_) WSACloseEvent((WSAEVENT)event_);
    event_ = nullptr;
}

void Receiver::configure(const std::vector<RxConfig>& streams) {
    std::lock_guard<std::mutex> l(lock_);
    wanted_ = streams;
    changed_ = true;
}

void Receiver::run() {
    audioPriority(L"Tonewire receiving");
    while (!quit_) {
        const int64_t now = msNow();
        if (changed_) reconfigure();
        network(now);
        source(now);
        publish(now);
        WSAWaitForMultipleEvents(1, (WSAEVENT*)&event_, FALSE, 20, FALSE);
        WSAResetEvent((WSAEVENT)event_);
        for (bool more = true;
             more && !quit_;) {  // fair to all ports, and back to the housekeeping now and then
            more = false;
            for (auto& p : ports_)
                if (p.socket != kNoSocket && receive(p.socket, p.port)) more = true;
            if (msNow() - now > 100) {
                WSASetEvent((WSAEVENT)event_);
                break;
            }
        }
    }
    closePorts();
}

// Latency of a stream. It can change at any time: the driver reads on from another place, with a fade.
void Receiver::setBuffer(Stream& r) {
    const uint32_t b = r.cfg.bufferMs ? (uint32_t)(r.cfg.bufferMs * kRate / 1000) : s_->buffer.load();
    if (b == r.out->buffer) return;
    r.out->buffer = b;
    r.margin = r.marginOld = r.least = 1e9;
    r.settled = msNow() + 500;
}

// Brings the running streams in line with what is wanted.
void Receiver::reconfigure() {
    std::vector<RxConfig> w;
    {
        std::lock_guard<std::mutex> l(lock_);
        w = wanted_;
        changed_ = false;
    }
    const int64_t now = msNow();
    for (auto& r : stream_) {
        if (!r.used || r.drainUntil) continue;
        const auto it = std::find_if(w.begin(), w.end(), [&](const RxConfig& c) { return c == r.cfg; });
        if (it != w.end()) {
            r.cfg.bufferMs = it->bufferMs;
            setBuffer(r);
            w.erase(it);
            continue;
        }
        if (r.joined) joinGroup(socketFor(r.cfg.port), r.group, index_, false);
        r.joined = r.running = false;
        if (leader_ == (int)r.index) leader_ = -1;
        clear(r, (int64_t)(at(clock_, qpcNow()) - bufferOf(*r.out)) / kBlock + 2);  // what is left fades out
        r.drainUntil = now + bufferOf(*r.out) * 1000 / kRate + 200;
    }
    bool again = false;
    for (auto& r : stream_)
        if (r.used && r.drainUntil) {
            if (now >= r.drainUntil) {
                r.used = false;
                r.drainUntil = 0;
                r.out->channels = 0;
            } else
                again = true;
        }
    for (const auto& c : w) {
        // Inputs of a stream that is still fading out, or its address, are free only afterwards.
        bool wait = false;
        for (const auto& r : stream_)
            if (r.used && ((c.first < r.cfg.first + r.cfg.channels && r.cfg.first < c.first + c.channels) ||
                           c.sameStream(r.cfg)))
                wait = true;
        Stream* f = nullptr;
        for (auto& r : stream_)
            if (!r.used) {
                f = &r;
                break;
            }
        if (wait || !f) {
            again = true;
            continue;
        }
        const unsigned i = f->index;
        RxSlot* out = f->out;
        *f = {};
        f->index = i;
        f->out = out;
        f->used = true;
        f->cfg = c;
        f->width = c.format == "L16" ? 2 : 3;
        f->bytes = kBlock * f->width * c.channels;
        f->started = now;
        in_addr a{};
        inet_pton(AF_INET, c.group.c_str(), &a);
        f->group = a.s_addr;
        for (auto* z : {&out->packets, &out->lost, &out->late, &out->duplicate, &out->foreign, &out->wrong,
                        &out->dropouts, &out->starts, &out->joins, &out->revived, &out->shifts})
            *z = 0;
        for (auto& b : out->block) b.store(0, std::memory_order_relaxed);
        for (auto& p : out->peak) p = 0;
        out->ownClock = 0;
        out->bytes = 0;
        out->sender = 0;
        out->ssrc = 0;
        out->payloadType = 0;
        out->marginUs = 0;
        out->leastUs = 0;
        out->buffer = 0;
        setBuffer(*f);
        out->since = 0;
        out->lastPacket = 0;
        out->state = RX_STARTING;
        out->first = (uint32_t)c.first;
        out->channels.store((uint32_t)c.channels, std::memory_order_release);
    }
    if (again) changed_ = true;
}

// ---------------------------------------------------------------- Network
unsigned long long Receiver::socketFor(int port) const {
    for (const auto& p : ports_)
        if (p.port == port) return p.socket;
    return kNoSocket;
}

void Receiver::closePorts() {
    for (auto& p : ports_)
        if (p.socket != kNoSocket) closesocket((SOCKET)p.socket);
    ports_.clear();
    for (auto& r : stream_) r.joined = false;
}

bool Receiver::join(Stream& r, bool again) {
    const auto s = socketFor(r.cfg.port);
    if (s == kNoSocket) return false;
    // On the same socket: what still waits in there is not lost.
    if (again) joinGroup(s, r.group, index_, false);
    r.joinedAt = msNow();
    r.quick = false;
    r.joined = joinGroup(s, r.group, index_, true);
    if (r.joined)
        ++r.out->joins;
    else
        s_->netError = (uint32_t)std::max(1, WSAGetLastError());
    return r.joined;
}

void Receiver::network(int64_t now) {
    const uint32_t i = s_->adapterIndex, ip = s_->adapterIp;
    if (i != index_ || ip != ip_ || reopen_.exchange(false)) {
        closePorts();
        index_ = i;
        ip_ = ip;
        portsTried_ = 0;
    }
    uint32_t state = NET_OK, error = 0;
    if (!index_)
        state = NET_NO_ADAPTER;
    else {
        if ((ntohl(ip_) >> 16) == 0xA9FE)
            state = NET_NO_ADDRESS;  // 169.254.x.x: no address from the router yet
        const bool retry = now - portsTried_ >= 500;
        if (retry) portsTried_ = now;
        for (auto& p : ports_) {  // ports nobody needs any more
            bool needed = false;
            for (const auto& r : stream_)
                if (r.used && !r.drainUntil && r.cfg.port == p.port) needed = true;
            if (!needed && p.socket != kNoSocket) {
                closesocket((SOCKET)p.socket);
                p.socket = kNoSocket;
                p.port = 0;
            }
        }
        ports_.erase(std::remove_if(ports_.begin(), ports_.end(), [](const Port& p) { return !p.port; }),
                     ports_.end());
        for (auto& r : stream_) {
            if (!r.used || r.drainUntil) continue;
            if (socketFor(r.cfg.port) == kNoSocket) {
                int e = 0;
                if (!retry) {
                    if (s_->netState == NET_PORT_BUSY) {
                        state = NET_PORT_BUSY;
                        error = s_->netError;
                    }
                    continue;
                }
                const auto s = openShared(ip_, r.cfg.port, 8 << 20, &e);
                if (s == kNoSocket) {
                    state = NET_PORT_BUSY;
                    error = (uint32_t)std::max(1, e);
                    s_->netError = error;
                    continue;
                }
                if (!recvmsg_) {
                    GUID g = WSAID_WSARECVMSG;
                    DWORD x = 0;
                    WSAIoctl((SOCKET)s, SIO_GET_EXTENSION_FUNCTION_POINTER, &g, sizeof g, &recvmsg_,
                             sizeof recvmsg_, &x, nullptr, nullptr);
                }
                WSAEventSelect((SOCKET)s, (WSAEVENT)event_, FD_READ);
                ports_.push_back({r.cfg.port, s});
            }
            const int64_t quiet = now - std::max({r.out->lastPacket.load(), r.lastWrong, r.joinedAt});
            // Join again: quickly once if a running stream breaks off, otherwise every 3 s as long as nothing
            // comes, and every 15 s after a minute. A switch without an "IGMP querier" forgets us after a few
            // minutes; leaving and joining registers us again.
            if (now - std::max(r.out->lastPacket.load(), r.lastWrong) < 1000)
                r.missingSince = 0;
            else if (!r.missingSince)
                r.missingSince = now;
            const bool seldom = r.missingSince && now - std::max(r.missingSince, news_.load()) > kSoonFor;
            if (!r.joined) {
                if (retry ? !join(r, false) : s_->netState == NET_JOIN_FAILED) {
                    state = NET_JOIN_FAILED;
                    error = s_->netError;
                }
            } else if (r.quick && quiet > 400) {
                if (join(r, true)) r.quickAt = now;
            } else if (quiet > (seldom ? kSeldom : kSoon))
                join(r, true);
        }
    }
    s_->netState = state;
    s_->netError = error;
}

// One packet. Returns false if there is none.
bool Receiver::receive(unsigned long long socket, int port) {
    alignas(8) uint8_t b[2048];
    alignas(8) char control[WSA_CMSG_SPACE(sizeof(IN_PKTINFO)) + 32];
    WSABUF wb{sizeof b, (char*)b};
    sockaddr_in from{};
    WSAMSG m{};
    m.name = (sockaddr*)&from;
    m.namelen = sizeof from;
    m.lpBuffers = &wb;
    m.dwBufferCount = 1;
    m.Control = {sizeof control, control};
    DWORD n = 0;
    if (((LPFN_WSARECVMSG)recvmsg_)((SOCKET)socket, &m, &n, nullptr, nullptr)) {
        const int e = WSAGetLastError();
        if (e == WSAEMSGSIZE || e == WSAECONNRESET) return true;
        if (e != WSAEWOULDBLOCK) {
            for (auto& p : ports_)
                if (p.socket == socket) {
                    closesocket((SOCKET)socket);
                    p.socket = kNoSocket;
                    p.port = 0;
                }
            for (auto& r : stream_)
                if (r.cfg.port == port) r.joined = false;
        }
        return false;
    }
    const int64_t t = qpcNow();
    uint32_t group = 0;
    for (auto* c = WSA_CMSG_FIRSTHDR(&m); c; c = WSA_CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_PKTINFO)
            group = ((IN_PKTINFO*)WSA_CMSG_DATA(c))->ipi_addr.s_addr;
    // Many streams share one port: the destination address decides.
    for (auto& r : stream_)
        if (r.used && !r.drainUntil && r.group == group && r.cfg.port == port) {
            packet(r, b, (int)n, from.sin_addr.s_addr, t);
            break;
        }
    return true;
}

// ---------------------------------------------------------------- Packets
void Receiver::packet(Stream& r, const uint8_t* p, int n, uint32_t from, int64_t t) {
    RxSlot* o = r.out;
    const int64_t now = msNow();
    auto wrong = [&](int bytes) {
        ++o->wrong;
        o->sender = from;
        o->bytes = (uint32_t)bytes;
        r.lastWrong = now;
    };
    if (n < 12 || p[0] >> 6 != 2) return wrong(n);
    int head = 12 + (p[0] & 15) * 4, end = n;
    if (p[0] & 0x10) {
        if (n < head + 4) return wrong(n);
        head += 4 + (p[head + 2] << 8 | p[head + 3]) * 4;
    }
    if (p[0] & 0x20) end -= p[n - 1];
    const int bytes = end - head;
    if (bytes != r.bytes) {
        o->payloadType = p[1] & 0x7F;
        return wrong(bytes);
    }  // exactly 1 ms per packet
    auto be32 = [&](int i) {
        return (uint32_t)p[i] << 24 | (uint32_t)p[i + 1] << 16 | (uint32_t)p[i + 2] << 8 | p[i + 3];
    };
    const uint32_t ts = be32(4), ssrc = be32(8);
    if (r.quickAt) {  // counts only if packets are missing: after a stall they are all there, then it was not
                      // the membership
        if (now - r.quickAt < 300 && r.running && ssrc == r.ssrc && (int32_t)(ts - r.lastTs) > 100 * kBlock)
            ++o->revived;
        r.quickAt = 0;
    }
    if (!r.quick && now - r.joinedAt > 5000)
        r.quick = true;  // has been running for a while: if it breaks off, join again at once

    // Another sender on the same address counts only after a pause of the current one.
    if (r.running ? ssrc != r.ssrc && now - o->lastPacket < 200
                  : ssrc != r.pSsrc && r.pTime && now - r.pTime < 200) {
        ++o->foreign;
        return;
    }
    o->payloadType = p[1] & 0x7F;
    o->sender = from;
    // From packet to packet the timestamp moves by a multiple of 48, also after losses, duplicates and
    // swapped packets. In other formats it is 12, 16 or 24. The sequence number is deliberately not used:
    // nobody has measured whether consoles count it correctly.
    const int32_t step = (int32_t)(ts - r.pTs);
    const bool pause = !r.pTime || now - r.pTime > 1000;
    if (pause) r.waiting = 0;
    if (ssrc != r.pSsrc || pause)
        r.fits = r.misfits = 0;
    else if (step % kBlock) {
        if (!r.misfits++) r.misfitFrom = r.lastPos / kBlock;
        r.fits = 0;
    }  // the packet before may already have the new format
    else if (step) {
        ++r.fits;
        r.misfits = 0;
    }
    r.pSsrc = ssrc;
    r.pTs = ts;
    r.pTime = now;
    if (r.misfits >= 3) {
        if (r.running) {
            r.running = false;
            clear(r, r.misfitFrom);
        }
        return wrong(bytes);
    }
    if (r.tooFast) {  // came at the wrong speed before (96 kHz): take it again only after half a second was
                      // right
        if (!r.trialSince) {
            r.trialSince = t;
            r.trialN = 0;
        }
        ++r.trialN;
        const double d = (double)(t - r.trialSince) / qpcFreq();
        if (d >= 0.5) {
            r.tooFast = r.trialN > d * 1400;
            r.trialSince = 0;
        }
        if (r.tooFast) return wrong(bytes);
    }
    // A stream is new only once three packets fit together, a hundred if the payload type is not the one
    // announced.
    const int need = r.cfg.payload >= 0 && r.cfg.payload != (p[1] & 0x7F) ? 100 : 2;
    if ((!r.running || ssrc != r.ssrc) && r.fits < need) {
        if (!r.waiting) r.waiting = now;
        if (now - r.waiting > 1000) wrong(bytes);  // never fits: say "wrong format", not "no packets"
        return;
    }
    r.waiting = 0;
    if (!r.running || r.reanchor || ssrc != r.ssrc) anchor(r, ssrc, ts, from, t);
    int64_t pos = r.lastPos + (int32_t)(ts - r.lastTs);
    double early = (double)(pos + kBlock) - at(clock_, t);
    // If it follows the last packet and is only very late, it is a stall and not a new beginning: its place
    // in the sound stays.
    const bool onlyLate = early < 0 && pos > r.lastPos && pos - r.lastPos <= 2 * (int64_t)kRate;
    if (pos % kBlock ||
        (std::fabs(early) > kRate / 2 && !onlyLate)) {  // timestamps jumped: the sender started again
        if (++r.odd < 3) return;
        anchor(r, ssrc, ts, from, t);
        pos = r.lastPos + (int32_t)(ts - r.lastTs);
        early = (double)(pos + kBlock) - at(clock_, t);
    }
    r.odd = 0;

    const int buffer = bufferOf(*o);
    const int64_t nr = pos / kBlock;
    auto& index = o->block[nr % kRing];
    const double reserve = early + buffer - kBlock;  // until its first sample is played
    if (reserve < 0) ++o->late;
    const bool newer = pos > r.lastPos, follows = pos == r.lastPos + kBlock;
    if (newer) {
        const int64_t missing = (pos - r.lastPos) / kBlock - 1;
        if (missing >= 1000)
            ++o->dropouts;
        else if (missing > 0)
            o->lost += (uint64_t)missing;
        r.lastPos = pos;
        r.lastTs = ts;
    } else if (o->packets && index != nr && o->lost)
        --o->lost;  // came after all, only swapped
    if (index.load(std::memory_order_relaxed) == nr)
        ++o->duplicate;
    else {
        index.store(0, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        const int channels = r.cfg.channels, w = r.width, stride = channels * w;
        int32_t most = 0;
        for (int c = 0; c < channels; ++c) {
            const uint8_t* q = p + head + c * w;
            int32_t* z = s_->in[r.cfg.first + c][nr % kRing];
            int32_t top = 0;
            for (int i = 0; i < kBlock; ++i, q += stride) {
                const int32_t v = (int32_t)((uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 |
                                            (w == 3 ? (uint32_t)q[2] << 8 : 0));
                z[i] = v;
                const int32_t a = v < 0 ? -(v >> 8) : v >> 8;
                if (a > top) top = a;
            }
            r.peak[c] = std::max(r.peak[c], top);
            most = std::max(most, top);
        }
        if (most > kSilent) r.lastLoud = now;
        if (!follows) {
            if (newer) r.silentFrom = 0;
        } else if (most > kSilent) {
            // Music and speech fade out. What breaks off all at once and comes back is missing at the sender.
            const int64_t ms = r.silentFrom ? (pos - r.silentFrom) / kBlock : 0;
            if (ms >= 10 && ms <= 5000) {
                std::lock_guard<std::mutex> l(holeLock_);
                Hole& h = hole_[r.index];
                ++h.count;
                h.at = (uint32_t)ms;
                h.longest = std::max(h.longest, h.at);
            }
            r.silentFrom = 0;
        } else if (!r.silentFrom && r.before > kLoud)
            r.silentFrom = pos;
        if (newer) r.before = most;
        index.store(nr, std::memory_order_release);
    }
    ++o->packets;
    o->lastPacket = now;
    o->bytes = (uint32_t)bytes;
    r.margin = std::min(r.margin, reserve);
    if (now >= r.settled) r.least = std::min(r.least, reserve);
    window(r, early, t);
}

Receiver::Hole Receiver::takeHole(int stream) {
    std::lock_guard<std::mutex> l(holeLock_);
    const Hole h = hole_[stream];
    hole_[stream] = {};
    return h;
}

void Receiver::clear(Stream& r, int64_t fromBlock) {
    for (auto& z : r.out->block)
        if (z.load(std::memory_order_relaxed) >= fromBlock) z.store(0, std::memory_order_release);
}

// Lines up a new stream with the time line. Audio programs notice only a fade.
void Receiver::anchor(Stream& r, uint32_t ssrc, uint32_t ts, uint32_t from, int64_t t) {
    if (r.out->lastPacket && msNow() - r.out->lastPacket >= 1000) ++r.out->dropouts;
    const double now = at(clock_, t);
    int64_t pos = (int64_t)std::ceil(now / kBlock) * kBlock - kBlock;  // where this packet goes
    // Streams of the same device share its clock: with the same timestamps they stay together to the sample.
    const double limit = std::min(240.0, bufferOf(*r.out) / 2.0);
    for (const auto& a : stream_) {
        if (&a == &r || !a.used || !a.running || a.source != from || msNow() - a.out->lastPacket > 200)
            continue;
        const int64_t q = a.lastPos + (int32_t)(ts - a.lastTs);
        const double early = (double)(q + kBlock) - now;
        if (q % kBlock == 0 && early > -limit && early < limit) {
            pos = q;
            break;
        }
    }
    r.lastPos = pos - kBlock;
    r.lastTs = ts - kBlock;
    r.ssrc = ssrc;
    r.source = from;
    r.running = true;
    r.reanchor = false;
    r.odd = 0;
    r.silentFrom = 0;
    clear(r, r.lastPos / kBlock);  // old sound in the coming blocks would mix with the new
    r.begin = 0;
    r.n = 0;
    r.max = -1e18;
    r.bad = 0;
    r.lateSince = 0;
    r.settled = msNow() + 1500;  // the first second only finds its place
    if (leader_ < 0 && follow_ != CLOCK_PTP) {
        leader_ = (int)r.index;
        r.fresh = 3;
    } else
        r.fresh = leader_ == (int)r.index ? 3 : 0;
    r.out->ssrc = ssrc;
    ++r.out->starts;
}

// How early the packets of a stream arrive. They never come too early, only too late: the most punctual of
// each window counts.
void Receiver::window(Stream& r, double early, int64_t t) {
    if (!r.n) r.begin = t;
    r.max = std::max(r.max, early);
    ++r.n;
    const double length = (double)(t - r.begin) / qpcFreq();
    if (length < (r.fresh ? 0.25 : 0.5)) return;
    const double max = r.max;
    const int n = r.n;
    r.n = 0;
    r.max = -1e18;
    const double buffer = (double)bufferOf(*r.out),
                 tooEarly = std::min(0.4 * kRate, (kRing - 100.0) * kBlock - buffer);
    // All the time far more than 1000 packets a second, and all too early: not a stall being made up for, but
    // another format (96 kHz).
    if (n > length * 1400 && max > 480) {
        if (++r.fastCount >= 3) {
            r.fastCount = 0;
            r.tooFast = true;
            r.trialSince = 0;
            r.running = false;
            clear(r, (int64_t)(at(clock_, t) - buffer) / kBlock + 2);
            return;
        }
    } else
        r.fastCount = 0;
    if (n < 50) return;  // gap in the window: learn nothing from it
    if (max > tooEarly) {
        if (++r.bad >= 2) r.reanchor = true;
        return;
    }
    r.bad = 0;
    const bool leads = leader_ == (int)r.index && follow_ == CLOCK_STREAM;
    // Stall: everything comes much too late. Mostly it passes, so the time line goes on unchanged and the
    // buffer bridges it.
    const double tooLate = leads ? 480 : std::min(480.0, buffer / 2);
    if (max < -tooLate) {
        if (!r.lateSince) r.lateSince = t;
        const double since = (double)(t - r.lateSince) / qpcFreq();
        // The buffer has not been enough for a while: grow with it instead of staying silent. Afterwards it
        // shrinks slowly.
        if (max < kBlock - buffer && since > 0.4) {
            r.reanchor = true;
            return;
        }
        if (since < 20) return;
        if (!leads) {
            r.reanchor = true;
            r.lateSince = 0;
            r.out->ownClock = 1;
            ++r.out->shifts;
            return;
        }
    } else
        r.lateSince = 0;
    if (!leads) {
        // Not in step with the time line: it has a clock of its own. Line it up again before the buffer grows
        // without end.
        if (max > 960) {
            if (++r.fresh > 4) {
                r.fresh = 0;
                r.reanchor = true;
                r.out->ownClock = 1;
                ++r.out->shifts;
            }
        } else
            r.fresh = 0;
        return;
    }
    double phase;
    if (std::fabs(max) > 480)
        phase = std::clamp(
            max, -24.0,
            24.0);  // far off: push slowly (1 ms per second, no click), learn nothing about the rate
    else if (r.fresh) {
        --r.fresh;
        phase = max;
    } else {
        const double k = std::clamp(max, -48.0, 48.0);
        phase = 0.1 * k;
        rate_ = std::clamp(rate_ + 0.005 * k, kRate * 0.999, kRate * 1.001);  // about 10 s, damping 1
    }
    setClock(t, at(clock_, t) + phase);
}

void Receiver::setClock(int64_t t, double pos) {
    clock_ = {t, pos, rate_ / qpcFreq()};
    writeClock(s_, clock_);
    s_->ppm100 = (int32_t)std::lround((rate_ / kRate - 1) * 1e8);
}

// Which clock does the time line follow?
void Receiver::source(int64_t now) {
    auto alive = [&](int i) {
        return i >= 0 && stream_[i].used && !stream_[i].drainUntil && stream_[i].running &&
               now - stream_[i].out->lastPacket < 1000;
    };
    if (!alive(leader_)) {
        const int old = leader_;
        leader_ = -1;
        for (int i = 0; i < kMaxRx; ++i)
            if (alive(i)) {
                leader_ = i;
                if (i != old) stream_[i].fresh = 0;
                break;
            }
    }
    const int64_t t = qpcNow();
    Clock p;
    const bool ptp = s_->txState != TX_OFF && ptp_ && ptp_->clock(p);
    const uint32_t f = ptp ? CLOCK_PTP : leader_ >= 0 ? CLOCK_STREAM : CLOCK_PC;
    if (f == CLOCK_PTP) {
        if (follow_ != CLOCK_PTP) {
            ptpAnchor_ = at(p, t) - at(clock_, t);
            ptpAt_ = now;
            // Back after a pause: aim for the same timestamps as before, so that the small difference is
            // steered away.
            const int32_t off = (int32_t)((uint32_t)(int64_t)std::llround(ptpAnchor_) - s_->txOffset.load());
            if (s_->txOffsetValid && std::abs(off) <= 2 * kBlock) ptpAnchor_ -= off;
        } else if (now - ptpAt_ >= 500) {
            ptpAt_ = now;
            const double e = at(p, t) - ptpAnchor_ - at(clock_, t);
            if (std::fabs(e) > 480) {
                ptpAnchor_ = at(p, t) - at(clock_, t);
            }  // the leader jumped: line up again, the sound goes on
            else {
                rate_ = p.perTick * qpcFreq();
                setClock(t, at(clock_, t) + 0.1 * e);
            }
        }
    }
    follow_ = f;
    s_->clockSource = f;
    s_->clockSlot = (uint32_t)std::max(0, leader_);
}

// ---------------------------------------------------------------- Display
void Receiver::publish(int64_t now) {
    s_->heartbeat = now;
    const bool peaks = now - peakAt_ >= 100, margins = now - marginAt_ >= 5000;
    if (peaks) peakAt_ = now;
    if (margins) marginAt_ = now;
    for (auto& r : stream_) {
        if (!r.used || r.drainUntil) continue;
        RxSlot* o = r.out;
        const int64_t last = o->lastPacket;
        if (peaks)
            for (int c = 0; c < kStreamChannels; ++c) {
                o->peak[c] = now - last < 300 ? r.peak[c] : 0;
                r.peak[c] = 0;
            }
        if (margins) {
            r.marginOld = r.margin;
            r.margin = 1e9;
        }
        o->marginUs = (int32_t)std::clamp(std::min(r.margin, r.marginOld) * 1e6 / kRate, -1e6, 1e6);
        o->leastUs = r.least > 1e8 ? kNoReserve : (int32_t)std::clamp(r.least * 1e6 / kRate, -1e6, 1e6);
        const uint32_t z = last && now - last < 1000
                               ? (r.lastLoud && now - r.lastLoud < 5000 ? RX_PLAYING : RX_SILENT)
                           : r.lastWrong && now - r.lastWrong < 1000 ? RX_BAD_FORMAT
                           : now - r.started < 1500                  ? RX_STARTING
                                                                     : RX_NO_PACKETS;
        if (z >= RX_SILENT && o->state < RX_SILENT) o->since = now;
        o->state = z;
    }
}

}  // namespace tw
