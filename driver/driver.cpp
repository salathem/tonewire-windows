// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// ASIO driver: a thin DLL for audio programs. It does no networking, it only reads and writes the shared
// memory. Its clock is the time line of the app. If the app or the console is missing, the clock goes on and
// there is silence. Several programs may use the driver at the same time; the sound of one of them is sent.
#include "../core/shared.h"
#include <unknwn.h>
#include <shellapi.h>
#include <shlobj.h>
#include <timeapi.h>
#include <cstdio>
#include <memory>
#include <mutex>
#include <new>
#include <vector>
extern "C" {
#include "cwASIOdriver.h"
}
#pragma comment(lib, "winmm")
#pragma comment(lib, "advapi32")
#pragma comment(lib, "ole32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "user32")

using namespace tw;
static HINSTANCE g_dll = nullptr;
// {C5E2A0D4-93B1-4E57-8F26-7D0E61B4A9F3}
static const GUID kClass = {0xc5e2a0d4, 0x93b1, 0x4e57, {0x8f, 0x26, 0x7d, 0x0e, 0x61, 0xb4, 0xa9, 0xf3}};
constexpr char kName[] = "Tonewire";
constexpr long kMinBuffer = 64, kMaxBuffer = 4096, kWishBuffer = 512;

static std::wstring dllFolder() {
    wchar_t p[MAX_PATH], full[MAX_PATH] = L"";
    GetModuleFileNameW(g_dll, p, MAX_PATH);
    GetFullPathNameW(p, MAX_PATH, full, nullptr);
    const std::wstring s(full);
    return s.substr(0, s.find_last_of(L"\\/") + 1);
}

// Size of the interface: from the running app, otherwise from its settings, so that it is right even if the
// audio program starts first.
static int interfaceSize(const Shared* s) {
    if (msNow() - s->heartbeat < 3000 && validSize((int)s->channels)) return (int)s->channels;
    std::wstring d = envText(L"TONEWIRE_DIR");
    if (d.empty()) {
        PWSTR p = nullptr;
        if (SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p) == S_OK)
            d = std::wstring(p) + L"\\Tonewire";
        CoTaskMemFree(p);
    }
    const int n = (int)GetPrivateProfileIntW(L"Interface", L"Channels", 0, (d + L"\\Tonewire.ini").c_str());
    return validSize(n) ? n : validSize((int)s->channels) ? (int)s->channels : 2;
}

// How far the inputs are behind. ASIO wants one number for all of them: the largest.
static long inputDelay(const Shared* s) {
    long most = 0;
    if (s)
        for (const auto& r : s->rx)
            if (r.channels) most = std::max(most, (long)bufferOf(r));
    return most ? most : s && s->buffer ? (long)s->buffer : 960;
}

struct Driver {
    cwASIODriver base;  // has to come first
    std::atomic<long> references{1};
    std::atomic<long> life{1};  // 1 for the program, 1 for the running audio thread. Freed at 0
    SharedMemory s;
    long channels = 2, buffer = 0;
    const char* error = "";
    cwASIOCallbacks call{};
    bool withTime = false;

    struct Channel {
        long number;
        std::vector<int32_t> tone;
    };  // two halves one after the other

    std::vector<Channel> in, out;
    std::atomic<bool> running{false};
    HANDLE thread = nullptr;
    DWORD threadId = 0;
    std::mutex positionLock;
    int64_t samples = 0, timeNs = 0;
    Client* place = nullptr;  // belongs to the audio thread while it runs

    ~Driver() {
        if (thread) CloseHandle(thread);
    }

    void letGo() {
        if (!--life) delete this;
    }

    void takePlace() {
        const uint32_t me = GetCurrentProcessId();
        const int64_t j = msNow();
        for (auto& h : s->client) {
            uint32_t p = h.pid.load();
            if (p && j - h.seen < 5000) continue;  // taken; dead places become free
            if (!h.pid.compare_exchange_strong(p, me)) continue;
            h.seen = j;
            h.calls = 0;
            h.emptyBlocks = 0;
            h.plays = 0;
            char e[MAX_PATH] = "";
            GetModuleFileNameA(nullptr, e, MAX_PATH);
            const char* k = strrchr(e, '\\');
            strncpy_s(h.name, k ? k + 1 : e, _TRUNCATE);
            place = &h;
            return;
        }
    }

    // Only one program at a time is sent. The first one that really plays keeps the place until it has been
    // quiet for 2 s.
    bool maySend(bool loud) {
        const uint32_t me = GetCurrentProcessId();
        const int64_t j = msNow();
        uint32_t p = s->txPid;
        if (p != me) {
            if (!loud || (p && j - s->txSeen < 2000)) return false;
            if (!s->txPid.compare_exchange_strong(p, me)) return false;
            quietSince = 0;
        }
        if (loud)
            quietSince = 0;
        else if (!quietSince)
            quietSince = j;
        if (quietSince && j - quietSince > 2000) {
            p = me;
            s->txPid.compare_exchange_strong(p, 0);
            return false;
        }
        s->txSeen = j;
        return true;
    }

    int64_t quietSince = 0;

    void run() {
        audioPriority(L"Tonewire driver");
        timeBeginPeriod(1);
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        const long n = buffer;
        const double B = n;
        const uint32_t size = (uint32_t)channels;

        struct Source {
            std::unique_ptr<Reader> reader;
            uint32_t channels = 0, first = 0;
            int buffer = 0;
        };

        std::vector<Source> source((size_t)kMaxRx);
        std::vector<int32_t*> target((size_t)kMaxChannels);
        std::vector<const int32_t*> played((size_t)kMaxChannels);
        std::vector<char> filled((size_t)kMaxChannels);
        Clock c{qpcNow(), (double)(kFirstBlock * kBlock), kRate / qpcFreq()};
        bool withApp = false, have = false;
        int64_t end = -1, counted = 0, outPos = -1;
        long half = 0;
        bool asked = false;
        long told = -1;
        Writer writer((int)size);  // output of the previous call: only now it is certainly finished
        while (running) {
            Clock now;
            if (readClock(s.get(), now)) {
                c = now;
                have = true;
            }                                    // if it fails once, the last clock goes on
            const double pos = at(c, qpcNow());  // end runs along the time line itself, each stream is read
                                                 // as far behind it as its latency says
            const bool jump = end < 0 || have != withApp || pos - end > 8 * B + kRate / 10 ||
                              end - pos > 8 * B + kRate / 10;
            if (jump) {  // beginning, app came, or the PC slept
                end = ((int64_t)pos / kBlock + 1) * kBlock + n;
                withApp = have;
                for (auto& x : source)
                    if (x.reader) x.reader->reset();
            }
            if (pos < (double)end) {
                LARGE_INTEGER w;
                const double d = std::min(((double)end - pos) / c.perTick / qpcFreq(), 0.05);
                w.QuadPart = -(LONGLONG)(d * 1e7) - 1;
                SetWaitableTimer(timer, &w, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, 100);
                continue;
            }
            if (outPos >= 0) {
                bool loud = false;
                for (auto& x : played) x = nullptr;
                for (auto& x : out) {
                    const int32_t* q = x.tone.data() + (half ^ 1) * n;
                    played[(size_t)x.number] = q;
                    for (long i = 0; i < n && !loud; ++i)
                        if (q[i] >> 8) loud = true;
                }
                if (place) place->plays = loud;
                if (maySend(loud))
                    writer.write(s.get(), outPos, (int)n, [&](int ch) { return played[(size_t)ch]; });
            }
            outPos = out.empty() ? -1 : end + n + s->txBuffer;

            for (auto& x : target) x = nullptr;
            for (auto& x : filled) x = 0;
            for (auto& x : in)
                if (!target[(size_t)x.number]) target[(size_t)x.number] = x.tone.data() + half * n;
            int empty = 0;
            for (int i = 0; i < kMaxRx; ++i) {
                const RxSlot& r = s->rx[i];
                Source& x = source[(size_t)i];
                const uint32_t k = r.channels.load(std::memory_order_acquire), f = r.first;
                if (!k || k > (uint32_t)kStreamChannels || f + k > (uint32_t)kMaxChannels) {
                    x.channels = 0;
                    continue;
                }
                const int late = bufferOf(r);
                if (x.channels != k || x.first != f || x.buffer != late) {
                    x.channels = k;
                    x.first = f;
                    x.buffer = late;
                    if (!x.reader) x.reader = std::make_unique<Reader>(kStreamChannels);
                    x.reader->reset();
                }
                empty = std::max(empty, x.reader->read(
                                            r.block, (int)k, end - n - late, (int)n,
                                            [&](int ch) { return s->in[f + ch]; },
                                            [&](int ch) { return target[f + ch]; }));
                for (uint32_t ch = 0; ch < k; ++ch) filled[f + ch] = 1;
            }
            for (auto& x : in) {  // inputs without a stream are silent; the same input asked for twice: copy
                int32_t* z = x.tone.data() + half * n;
                const int32_t* q = target[(size_t)x.number];
                if (!filled[(size_t)x.number])
                    memset(z, 0, (size_t)n * 4);
                else if (q != z)
                    memcpy(z, q, (size_t)n * 4);
            }
            const int64_t ns = (int64_t)timeGetTime() * 1000000;
            {
                std::lock_guard<std::mutex> l(positionLock);
                samples = counted;
                timeNs = ns;
            }
            if (place) {
                ++place->calls;
                if (withApp) place->emptyBlocks += (uint64_t)empty;
                place->seen = msNow();
            }
            if (!running) break;
            if (withTime) {
                cwASIOTime z{};
                z.timeInfo.speed = 1;
                z.timeInfo.sampleRate = kRate;
                z.timeInfo.flags = kSystemTimeValid | kSamplePositionValid | kSampleRateValid;
                z.timeInfo.samplePosition = {(unsigned long)((uint64_t)counted >> 32),
                                             (unsigned long)counted};
                z.timeInfo.systemTime = {(unsigned long)((uint64_t)ns >> 32), (unsigned long)ns};
                call.bufferSwitchTimeInfo(&z, half, ASIOTrue);
            } else
                call.bufferSwitch(half, ASIOTrue);
            half ^= 1;
            counted += n;
            end += n;
            // The size of the interface was changed in the window: ask the program to open the driver again.
            if (!asked && counted % (n * 64) == 0 && msNow() - s->heartbeat < 3000 &&
                validSize((int)s->channels) && s->channels != size && call.asioMessage) {
                asked = true;
                if (call.asioMessage(kAsioSelectorSupported, kAsioResetRequest, nullptr, nullptr) == 1)
                    call.asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
            }
            // The latency was changed in the window: recording programs shift what they record by it.
            if (counted % (n * 64) == 0 && call.asioMessage)
                if (const long l = inputDelay(s.get()) + (long)s->txBuffer * 100003; l != told) {
                    if (told >= 0 && call.asioMessage(kAsioSelectorSupported, kAsioLatenciesChanged, nullptr,
                                                      nullptr) == 1)
                        call.asioMessage(kAsioLatenciesChanged, 0, nullptr, nullptr);
                    told = l;
                }
        }
        uint32_t me = GetCurrentProcessId();
        if (!out.empty()) s->txPid.compare_exchange_strong(me, 0);
        if (place) {
            place->plays = 0;
            place->pid = 0;
            place = nullptr;
        }
        CloseHandle(timer);
        timeEndPeriod(1);
    }

    // If the program hangs in its callback, the audio thread goes on after stop. Until it ends nobody touches
    // its buffers.
    bool hangs = false;

    bool finished(bool again = false) {  // waits 3 s at most once, except at the next start
        if (!thread) return true;
        if (GetCurrentThreadId() == threadId) return false;
        if (WaitForSingleObject(thread, hangs && !again ? 0 : 3000) != WAIT_OBJECT_0) {
            hangs = true;
            return false;
        }
        CloseHandle(thread);
        thread = nullptr;
        hangs = false;
        return true;
    }

    long halt() {
        running = false;
        finished();
        return ASE_OK;
    }
};

#define ME(d) (reinterpret_cast<Driver*>(d))
typedef cwASIODriver D;

static long CWASIO_METHOD fQuery(D* d, cwASIOGUID const* g, void** p) {
    if (!p) return E_POINTER;
    if (IsEqualGUID(*g, kClass) || IsEqualGUID(*g, IID_IUnknown)) {
        *p = d;
        ++ME(d)->references;
        return S_OK;
    }
    *p = nullptr;
    return E_NOINTERFACE;
}

static unsigned long CWASIO_METHOD fAddRef(D* d) { return (unsigned long)++ME(d)->references; }

static unsigned long CWASIO_METHOD fRelease(D* d) {
    const long n = --ME(d)->references;
    if (!n) {
        ME(d)->halt();
        ME(d)->letGo();
    }
    return (unsigned long)n;
}

static cwASIOBool CWASIO_METHOD fInit(D* d, void*) {
    Driver* t = ME(d);
    if (!t->s.open()) {
        t->error = "The shared memory of Tonewire cannot be opened.";
        return ASIOFalse;
    }
    t->channels = interfaceSize(t->s.get());
    t->error = "";
    return ASIOTrue;
}

static void CWASIO_METHOD fName(D*, char n[32]) { strcpy_s(n, 32, kName); }

static long CWASIO_METHOD fVersion(D*) { return 2; }

static void CWASIO_METHOD fError(D* d, char n[124]) { strcpy_s(n, 124, ME(d)->error); }

static DWORD WINAPI threadStart(void* p) {
    ((Driver*)p)->run();
    ((Driver*)p)->letGo();
    return 0;
}

static cwASIOError CWASIO_METHOD fStart(D* d) {
    Driver* t = ME(d);
    if (!t->buffer) {
        t->error = "Started without buffers.";
        return ASE_InvalidMode;
    }
    if (t->running) return ASE_OK;
    if (!t->finished(true)) {
        t->error = "The previous audio thread still hangs in the program.";
        return ASE_HWMalfunction;
    }
    for (auto* v : {&t->in, &t->out})
        for (auto& k : *v) std::fill(k.tone.begin(), k.tone.end(), 0);
    HMODULE me = nullptr;  // never unload while a callback could hang
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                       (LPCWSTR)&g_dll, &me);
    t->takePlace();
    t->running = true;
    ++t->life;
    t->thread = CreateThread(nullptr, 0, threadStart, t, 0, &t->threadId);
    if (!t->thread) {
        t->running = false;
        --t->life;
        if (t->place) {
            t->place->pid = 0;
            t->place = nullptr;
        }
        t->error = "The audio thread does not start.";
        return ASE_HWMalfunction;
    }
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fStop(D* d) { return ME(d)->halt(); }

static cwASIOError CWASIO_METHOD fChannels(D* d, long* i, long* o) {
    if (!i || !o) return ASE_InvalidParameter;
    *i = *o = ME(d)->channels;
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fLatencies(D* d, long* i, long* o) {
    if (!i || !o) return ASE_InvalidParameter;
    Driver* t = ME(d);
    const long n = t->buffer ? t->buffer : kWishBuffer;
    const Shared* s = t->s.get();
    *i = n + inputDelay(s);
    *o = n + (s ? (long)s->txBuffer : 0) + kBlock;
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fBufferSize(D*, long* mi, long* ma, long* w, long* g) {
    if (!mi || !ma || !w || !g) return ASE_InvalidParameter;
    *mi = kMinBuffer;
    *ma = kMaxBuffer;
    *w = kWishBuffer;
    *g = -1;
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fCanRate(D*, double r) { return r == kRate ? ASE_OK : ASE_NoClock; }

static cwASIOError CWASIO_METHOD fGetRate(D*, double* r) {
    if (!r) return ASE_InvalidParameter;
    *r = kRate;
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fSetRate(D*, double r) {
    return r == kRate || r == 0 ? ASE_OK : ASE_NoClock;
}

static cwASIOError CWASIO_METHOD fClocks(D*, cwASIOClockSource* c, long* n) {
    if (!c || !n || *n < 1) return ASE_InvalidParameter;
    *c = {};
    c->associatedChannel = c->associatedGroup = -1;
    c->isCurrentSource = ASIOTrue;
    strcpy_s(c->name, "Network");
    *n = 1;
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fSetClock(D*, long i) { return i ? ASE_InvalidParameter : ASE_OK; }

static cwASIOError CWASIO_METHOD fPosition(D* d, cwASIOSamples* p, cwASIOTimeStamp* z) {
    Driver* t = ME(d);
    if (!p || !z) return ASE_InvalidParameter;
    if (!t->running) return ASE_SPNotAdvancing;
    std::lock_guard<std::mutex> l(t->positionLock);
    *p = {(unsigned long)((uint64_t)t->samples >> 32), (unsigned long)t->samples};
    *z = {(unsigned long)((uint64_t)t->timeNs >> 32), (unsigned long)t->timeNs};
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fChannelInfo(D* d, cwASIOChannelInfo* i) {
    Driver* t = ME(d);
    if (!i || i->channel < 0 || i->channel >= t->channels) return ASE_InvalidParameter;
    i->isActive = ASIOFalse;
    for (const auto& k : i->isInput ? t->in : t->out)
        if (k.number == i->channel) i->isActive = ASIOTrue;
    i->channelGroup = 0;
    i->type = ASIOSTInt32LSB;
    snprintf(i->name, 32, "%s %ld", i->isInput ? "In" : "Out", i->channel + 1);
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fDispose(D* d) {
    Driver* t = ME(d);
    t->halt();
    if (t->thread && GetCurrentThreadId() != t->threadId) {
        t->error = "The audio thread still hangs in the program.";
        return ASE_HWMalfunction;
    }  // leave the buffers alone
    t->in.clear();
    t->out.clear();
    t->buffer = 0;
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fCreate(D* d, cwASIOBufferInfo* b, long n, long size,
                                         cwASIOCallbacks const* c) {
    Driver* t = ME(d);
    if (!b || !c || !c->bufferSwitch || n < 1 || size < kMinBuffer || size > kMaxBuffer) {
        t->error = "Buffer size not possible (64 to 4096).";
        return ASE_InvalidParameter;
    }
    for (long i = 0; i < n; ++i)
        if (b[i].channelNum < 0 || b[i].channelNum >= t->channels) {
            t->error = "There is no such channel.";
            return ASE_InvalidParameter;
        }
    if (const cwASIOError e = fDispose(d)) return e;
    try {
        for (long i = 0; i < n; ++i) {
            auto& v = b[i].isInput ? t->in : t->out;
            v.push_back({b[i].channelNum, std::vector<int32_t>((size_t)size * 2, 0)});
            b[i].buffers[0] = v.back().tone.data();
            b[i].buffers[1] = v.back().tone.data() + size;
        }
    } catch (...) {
        fDispose(d);
        return ASE_NoMemory;
    }
    t->buffer = size;
    t->call = *c;
    t->withTime = c->asioMessage && c->bufferSwitchTimeInfo &&
                  c->asioMessage(kAsioSelectorSupported, kAsioSupportsTimeInfo, nullptr, nullptr) == 1 &&
                  c->asioMessage(kAsioSupportsTimeInfo, 0, nullptr, nullptr) == 1;
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fPanel(D*) {  // "ASIO settings" in the program: show the window of the app
    if (HWND w = FindWindowW(L"TonewireWindow", nullptr)) {
        DWORD id;
        GetWindowThreadProcessId(w, &id);
        AllowSetForegroundWindow(id);
        PostMessageW(w, WM_APP + 2, 0, 0);
        return ASE_OK;
    }
    const std::wstring e = dllFolder() + L"Tonewire.exe";
    if (GetFileAttributesW(e.c_str()) == INVALID_FILE_ATTRIBUTES) return ASE_NotPresent;
    ShellExecuteW(nullptr, L"open", e.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return ASE_OK;
}

static cwASIOError CWASIO_METHOD fFuture(D*, long s, void*) {
    return s == kAsioCanTimeInfo ? ASE_SUCCESS : ASE_NotPresent;
}

static cwASIOError CWASIO_METHOD fReady(D*) { return ASE_NotPresent; }

static cwASIODriverVtbl const kTable = {fQuery,       fAddRef,  fRelease, fInit,     fName,      fVersion,
                                        fError,       fStart,   fStop,    fChannels, fLatencies, fBufferSize,
                                        fCanRate,     fGetRate, fSetRate, fClocks,   fSetClock,  fPosition,
                                        fChannelInfo, fCreate,  fDispose, fPanel,    fFuture,    fReady};

extern "C" cwASIODriver* makeAsioDriver() {
    auto* t = new (std::nothrow) Driver;
    if (t) t->base.lpVtbl = &kTable;
    return t ? &t->base : nullptr;
}

extern "C" BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID) {
    if (why == DLL_PROCESS_ATTACH) g_dll = h;
    return TRUE;
}
