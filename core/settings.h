// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Settings of the app. One file per user, so that changing them needs no administrator.
#pragma once
#include <string>
#include <vector>
#include "shared.h"

namespace tw {

std::string utf8(const std::wstring& t);
std::wstring wide(const std::string& t);

struct RxConfig {
    std::wstring name;
    std::string group, format = "L24";  // L24 or L16
    int port = 5004, channels = 2, first = 0,
        payload = -1;    // first: interface input, from 0. payload -1: not known
    int bufferMs = 0;    // latency of this stream, 0: that of the interface
    std::string origin;  // who it is, to find it again at another address (net/follow.h)

    bool sameStream(const RxConfig& o) const { return group == o.group && port == o.port; }

    bool
    operator==(const RxConfig& o) const {  // the latency can change while it runs, so it does not count here
        return sameStream(o) && channels == o.channels && first == o.first && format == o.format &&
               payload == o.payload;
    }
};

struct TxConfig {
    bool on = false;
    bool askFirst = true;  // in a new network. false: for a PC that never moves
    std::wstring windows, windowsName;  // id and name of the Windows output that is sent, too (app/windows.h)
    std::string base;  // first multicast address, each further block of 8 uses the next one
    std::string
        lastUsed;  // where the last run sent (Sender::place): may go on exactly there without listening first
    uint32_t session = 0;  // number in our "o=" line. Stays for ever, each further stream has the next one
    int port = 5004, bufferMs = 10, payload = 98, hops = 1, ptpDomain = 0, ptpPort = 319, checkSeconds = 12;
};

// A network in which the user has decided whether to send. Recognized by a check number, never by its real
// data.
struct KnownNetwork {
    uint64_t id = 0;
    std::string range, seen;  // 192.168.1.0/24 and 2027-01-31: only to show them
    bool router = false, send = false;
};

constexpr size_t kMaxNetworks = 40;
uint64_t networkId(const std::string& facts);  // different on every PC

struct ListenConfig {                 // listening to single channels (app/listen.h)
    std::wstring output, outputName;  // id and name of the Windows output, empty: none chosen
    int db = -20;
};

struct Settings {
    bool ready = false;                                  // false: first start, nothing chosen yet
    std::wstring name = L"Tonewire", adapter = L"auto";  // adapter: MAC address, IP address, name or "auto"
    int channels = 2, bufferMs = 50;
    std::vector<RxConfig> rx;
    TxConfig tx;
    ListenConfig listen;
    std::vector<KnownNetwork> networks;  // the last seen first

    bool load(
        const std::wstring& file);  // what makes no sense is left out. false: cannot be read, nothing changed
    bool save(const std::wstring& file) const;
    void answer(KnownNetwork net, bool send);  // remembers the answer for this network
    int freeInput(int streamChannels) const;  // first of enough free inputs next to each other, -1: none
};

constexpr int kMinRxMs = 3, kMaxRxMs = 500, kMinTxMs = 3, kMaxTxMs = 100;  // what can be chosen as latency
constexpr int kMinListenDb = -60, kMaxListenDb = 0;
std::wstring settingsFolder();  // with a backslash at the end; tests set TONEWIRE_DIR

inline std::wstring settingsFile() { return settingsFolder() + L"Tonewire.ini"; }

bool validGroup(const std::string& group);  // IPv4 multicast, but not the address of the announcements
bool validTxBase(const std::string&
                     base);  // 239.x.x.x, away from announcements and from 239.200, where some consoles send
std::string randomTxBase();
std::string nthGroup(const std::string& base, int n);
std::string today();
int txStreams(int channels);
int txStreamChannels(int channels);
uint32_t randomSession();
std::wstring txStreamName(const std::wstring& name, int channels, int stream);

}  // namespace tw
