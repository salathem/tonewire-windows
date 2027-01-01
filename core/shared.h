// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Shared memory between the Tonewire app (network side) and the ASIO driver (one per audio program).
// Everything in here may start as zero: whoever comes first creates it, nothing needs initialising.
#pragma once
#include <windows.h>
#include <sddl.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace tw {

constexpr int kRate = 48000;
constexpr int kBlock = 48;          // samples per packet: 1 ms
constexpr int kRing = 1024;         // about one second
constexpr int kMaxChannels = 64;    // inputs and outputs of the interface
constexpr int kStreamChannels = 8;  // 8 channels of L24 is what fits into one packet
constexpr int kMaxRx = 32;          // 64 inputs as stereo streams
constexpr int kMaxTx = kMaxChannels / kStreamChannels;
constexpr int32_t kNoReserve = 2000000;   // RxSlot::leastUs: nothing measured yet
constexpr int64_t kFirstBlock = 1000000;  // 0 means "empty", so start far away from it

inline bool validSize(int n) { return n == 2 || n == 4 || n == 8 || n == 16 || n == 32 || n == 64; }

// Deliberately not MMCSS ("Pro Audio"): as soon as one thread registers there, Windows throttles network
// reception. Measured 24 Dec 2026, one minute each in turn: with MMCSS 97 of 1000 packets came more than
// 10 ms late and all losses happened, without it none.
inline void audioPriority(const wchar_t* name) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    SetThreadDescription(GetCurrentThread(), name);  // for debuggers and tests/window.py
}

inline int64_t qpcNow() {
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    return q.QuadPart;
}

inline double qpcFreq() {
    static const double f = [] {
        LARGE_INTEGER q;
        QueryPerformanceFrequency(&q);
        return (double)q.QuadPart;
    }();
    return f;
}

inline int64_t msNow() { return (int64_t)GetTickCount64(); }

// Position on the common time line = pos + (now - qpc) * perTick, in samples.
struct Clock {
    int64_t qpc;
    double pos;
    double perTick;
};

inline double at(const Clock& c, int64_t t) { return c.pos + (double)(t - c.qpc) * c.perTick; }

enum RxState : uint32_t { RX_STARTING = 0, RX_NO_PACKETS, RX_BAD_FORMAT, RX_SILENT, RX_PLAYING };

enum NetState : uint32_t {
    NET_STARTING = 0,
    NET_NO_ADAPTER,
    NET_NO_ADDRESS,
    NET_PORT_BUSY,
    NET_JOIN_FAILED,
    NET_OK
};

enum TxState : uint32_t {
    TX_OFF = 0,
    TX_NO_ADAPTER,
    TX_WIFI,
    TX_CHECKING,
    TX_ADDRESS_TAKEN,
    TX_WAIT_CLOCK,
    TX_OWN_CLOCK,
    TX_IN_SYNC,
    TX_RECOGNIZING,  // which network is this?
    TX_ASK,          // a new one: the user has to say whether to send here
    TX_REFUSED       // the user said not to send here
};

inline bool sendsNow(uint32_t tx) { return tx >= TX_WAIT_CLOCK && tx <= TX_IN_SYNC; }

enum ClockSource : uint32_t { CLOCK_PC = 0, CLOCK_STREAM, CLOCK_PTP };

struct RxSlot {
    std::atomic<uint32_t> channels, first;  // channels = 0: slot is free. first: first interface input
    std::atomic<uint32_t> buffer;  // latency in samples: how far behind the time line the driver reads
    std::atomic<uint32_t> state, payloadType, ssrc, sender, bytes, ownClock;
    std::atomic<uint64_t> packets, lost, late, duplicate, foreign, wrong, dropouts, starts, joins, revived,
        shifts;
    std::atomic<int32_t> peak[kStreamChannels];  // 0..8388607, last 100 ms
    std::atomic<int32_t> marginUs,
        leastUs;  // smallest reserve of the last 5 to 10 s, and since it was connected
    std::atomic<int64_t> since, lastPacket;  // ms
    std::atomic<int64_t> block[kRing];       // which millisecond lies here, 0 = empty or in work
};

struct Client {  // an audio program that has the driver open
    std::atomic<uint32_t> pid, plays;
    std::atomic<int64_t> seen;
    std::atomic<uint64_t> calls, emptyBlocks;
    char name[40];
};

struct Shared {
    std::atomic<uint32_t> clockSeq;
    uint32_t clockValid;
    Clock clock;
    std::atomic<int64_t> heartbeat;                  // ms, of the app
    std::atomic<uint32_t> appPid, channels, buffer;  // buffer in samples
    std::atomic<uint32_t> netState, netError, adapterIndex, adapterIp;
    std::atomic<uint32_t> clockSource, clockSlot;
    std::atomic<int32_t> ppm100;
    wchar_t adapter[96];
    Client client[8];
    RxSlot rx[kMaxRx];
    // ---- Sending
    std::atomic<uint32_t> txState, txStreams, txBuffer;  // buffer in samples
    std::atomic<uint32_t> txPid;
    std::atomic<int64_t> txSeen;  // the one program whose sound is sent
    std::atomic<uint64_t> txPackets, txErrors, txEmpty, txJumps;
    std::atomic<uint32_t> txOffset, txOffsetValid;  // RTP timestamp minus position; survives a crash
    std::atomic<uint32_t> txForeign;                // who else uses our address (IPv4)
    std::atomic<uint32_t> ptpHeard, ptpLocked;
    std::atomic<uint64_t> ptpId;
    std::atomic<int32_t> txPeak[kMaxChannels];
    std::atomic<int64_t> outBlock[kRing];
    // ---- Audio, 24 bit left-aligned in 32 bit
    int32_t in[kMaxChannels][kRing][kBlock];
    int32_t out[kMaxChannels][kRing][kBlock];
};

static_assert(std::atomic<int64_t>::is_always_lock_free && std::atomic<uint64_t>::is_always_lock_free);

inline std::wstring envText(const wchar_t* name) {
    wchar_t b[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(name, b, MAX_PATH);
    return n && n < MAX_PATH ? std::wstring(b) : std::wstring();
}

// Tests set TONEWIRE_NAME so that several runs do not meet each other.
inline std::wstring instanceName() {
    const std::wstring n = envText(L"TONEWIRE_NAME");
    return n.empty() ? L"Tonewire" : n;
}

class SharedMemory {
public:
    SharedMemory() = default;
    SharedMemory(const SharedMemory&) = delete;
    SharedMemory& operator=(const SharedMemory&) = delete;

    ~SharedMemory() { close(); }

    bool open() {
        if (p_) return true;
        // The size is part of the name: an old driver never reads a new layout.
        const std::wstring name = L"Local\\" + instanceName() + L".1." + std::to_wstring(sizeof(Shared));
        // Both must get in even if the audio program runs as administrator and the app does not.
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
        ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;IU)(A;;GA;;;SY)(A;;GA;;;BA)S:(ML;;NW;;;ME)", SDDL_REVISION_1,
            &sa.lpSecurityDescriptor, nullptr);
        h_ = CreateFileMappingW(INVALID_HANDLE_VALUE, sa.lpSecurityDescriptor ? &sa : nullptr, PAGE_READWRITE,
                                0, sizeof(Shared), name.c_str());
        if (sa.lpSecurityDescriptor) LocalFree(sa.lpSecurityDescriptor);
        if (!h_) return false;
        p_ = (Shared*)MapViewOfFile(h_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Shared));
        if (!p_) {
            CloseHandle(h_);
            h_ = nullptr;
        }
        return p_ != nullptr;
    }

    void close() {
        if (p_) UnmapViewOfFile(p_);
        if (h_) CloseHandle(h_);
        p_ = nullptr;
        h_ = nullptr;
    }

    Shared* operator->() const { return p_; }

    Shared* get() const { return p_; }

private:
    HANDLE h_ = nullptr;
    Shared* p_ = nullptr;
};

inline void writeClock(Shared* s, const Clock& c) {
    s->clockSeq.fetch_add(1, std::memory_order_acq_rel);
    std::atomic_thread_fence(std::memory_order_release);
    s->clock = c;
    s->clockValid = 1;
    std::atomic_thread_fence(std::memory_order_release);
    s->clockSeq.fetch_add(1, std::memory_order_release);
}

inline bool readClock(const Shared* s, Clock& c) {
    for (int i = 0; i < 100; ++i) {
        const uint32_t a = s->clockSeq.load(std::memory_order_acquire);
        if (a & 1) {
            YieldProcessor();
            continue;
        }
        const uint32_t valid = s->clockValid;
        const Clock t = s->clock;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (s->clockSeq.load(std::memory_order_relaxed) != a) continue;
        // Never believe nonsense.
        if (!valid || !(std::fabs(t.perTick * qpcFreq() / kRate - 1) < 0.01) ||
            !(t.pos > kRate && t.pos < 1e15))
            return false;
        c = t;
        return true;
    }
    return false;
}

// Latency of a stream as the driver uses it, whatever stands there.
inline int bufferOf(const RxSlot& r) {
    const uint32_t b = r.buffer;
    return b && b <= (uint32_t)kRate / 2 ? (int)b : 960;
}

// Reads a run of channels that share one block index. If a block is missing the last value rings out and the
// sound fades back in (1 ms each), it never clicks. It does not look ahead for the next block: that would
// cost 1 ms of the latency. Without gaps every sample comes out bit for bit.
class Reader {
public:
    // At most this many channels. If reading starts in the middle of a block, the sound begins with the next
    // one.
    explicit Reader(int maxChannels)
        : tone_((size_t)maxChannels * kBlock), last_((size_t)maxChannels), end_((size_t)maxChannels) {}

    void reset() {
        block_ = 0;
        have_ = false;
        tail_ = true;
    }

    // ring[c] points to the ring of channel c, target(c) to n samples or nullptr. Returns the number of empty
    // blocks.
    template <class Source, class Target>
    int read(const std::atomic<int64_t>* index, int channels, int64_t from, int n, Source&& ring,
             Target&& target) {
        int empty = 0;
        for (int i = 0; i < n;) {
            const int64_t nr = (from + i) / kBlock;
            const int o = (int)((from + i) % kBlock), m = std::min(kBlock - o, n - i);
            if (nr != block_) {
                const bool follows = nr == block_ + 1, middle = !follows && o;
                had_ = follows && have_;
                if (had_)
                    for (int c = 0; c < channels; ++c)
                        end_[(size_t)c] = tone_[(size_t)c * kBlock + kBlock - 1];
                block_ = nr;
                have_ = !middle && fetch(index, channels, nr, ring);
                if (!have_) empty += !middle;
            }
            for (int c = 0; c < channels; ++c) {
                int32_t* z = target(c);
                if (!z) continue;
                z += i;
                const int32_t* t = tone_.data() + (size_t)c * kBlock + o;
                if (have_ && had_)
                    memcpy(z, t, (size_t)m * 4);
                else if (have_)
                    for (int j = 0; j < m; ++j) z[j] = (int32_t)(t[j] * (double)(o + j + 1) / kBlock);
                else if (had_)
                    for (int j = 0; j < m; ++j)
                        z[j] = (int32_t)(end_[(size_t)c] * (double)(kBlock - 1 - o - j) / kBlock);
                else
                    memset(z, 0, (size_t)m * 4);
            }
            i += m;
        }
        for (int c = 0; c < channels; ++c) {  // after a jump let the last value ring out over 1 ms
            int32_t* z = target(c);
            if (!z) continue;
            if (tail_)
                for (int j = 0; j < std::min(n, kBlock); ++j)
                    z[j] += (int32_t)(last_[c] * (double)(kBlock - 1 - j) / kBlock);
            last_[c] = z[n - 1];
        }
        tail_ = false;
        return empty;
    }

private:
    template <class Source>
    bool fetch(const std::atomic<int64_t>* index, int channels, int64_t nr, Source&& ring) {
        const auto& i = index[nr % kRing];
        if (i.load(std::memory_order_acquire) != nr) return false;
        for (int c = 0; c < channels; ++c)
            memcpy(tone_.data() + (size_t)c * kBlock, ring(c)[nr % kRing], kBlock * 4);
        std::atomic_thread_fence(std::memory_order_acquire);
        return i.load(std::memory_order_relaxed) == nr;
    }

    int64_t block_ = 0;
    bool have_ = false, had_ = false, tail_ = false;  // this block is there, the one before was
    std::vector<int32_t> tone_, last_, end_;
};

// Puts sound of any length into the output ring. After a jump it goes on at the next full block.
class Writer {
public:
    explicit Writer(int channels) : channels_(channels), tone_((size_t)channels * kBlock) {}

    template <class Source>
    void write(Shared* s, int64_t from, int n, Source&& source) {
        if (from != next_) full_ = false;
        next_ = from + n;
        for (int i = 0; i < n;) {
            const int64_t nr = (from + i) / kBlock;
            const int o = (int)((from + i) % kBlock), m = std::min(kBlock - o, n - i);
            if (!o) full_ = true;
            if (full_) {
                for (int c = 0; c < channels_; ++c) {
                    int32_t* t = tone_.data() + (size_t)c * kBlock + o;
                    if (const int32_t* q = source(c))
                        memcpy(t, q + i, (size_t)m * 4);
                    else
                        memset(t, 0, (size_t)m * 4);
                }
                if (o + m == kBlock) {
                    auto& z = s->outBlock[nr % kRing];
                    z.store(0, std::memory_order_relaxed);
                    std::atomic_thread_fence(std::memory_order_release);
                    for (int c = 0; c < channels_; ++c)
                        memcpy(s->out[c][nr % kRing], tone_.data() + (size_t)c * kBlock, kBlock * 4);
                    for (int c = channels_; c < kMaxChannels; ++c)
                        memset(s->out[c][nr % kRing], 0,
                               kBlock * 4);  // channels this program does not know: silent, not old
                    z.store(nr, std::memory_order_release);
                }
            }
            i += m;
        }
    }

private:
    int channels_;
    int64_t next_ = -1;
    bool full_ = false;
    std::vector<int32_t> tone_;
};

// Only one program at a time is sent. The first one that really plays keeps the place until it has been quiet
// for 2 s.
class Turn {
public:
    bool mine(Shared* s, bool loud) {
        const uint32_t me = GetCurrentProcessId();
        const int64_t j = msNow();
        uint32_t p = s->txPid;
        if (p != me) {
            if (!loud || (p && j - s->txSeen < 2000)) return false;
            if (!s->txPid.compare_exchange_strong(p, me)) return false;
            quietSince_ = 0;
        }
        if (loud)
            quietSince_ = 0;
        else if (!quietSince_)
            quietSince_ = j;
        if (quietSince_ && j - quietSince_ > 2000) {
            give(s);
            return false;
        }
        s->txSeen = j;
        return true;
    }

    static void give(Shared* s) {  // lets the next one have the place at once
        uint32_t me = GetCurrentProcessId();
        s->txPid.compare_exchange_strong(me, 0);
    }

private:
    int64_t quietSince_ = 0;
};

}  // namespace tw
