// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include <winsock2.h>
#include <ws2tcpip.h>
#include "sap.h"
#include "adapter.h"
#include "../core/settings.h"
#include <cstdio>
#include <shlwapi.h>
#pragma comment(lib, "shlwapi")

namespace tw {

bool parseSdp(const std::string& t, Announcement& a) {
    std::string session, media, sessionClock;
    bool inMedia = false;
    for (size_t i = 0; i < t.size();) {
        size_t e = t.find('\n', i);
        if (e == std::string::npos) e = t.size();
        std::string z = t.substr(i, e - i);
        i = e + 1;
        while (!z.empty() && (z.back() == '\r' || z.back() == 0)) z.pop_back();
        if (z.size() < 3 || z[1] != '=') continue;
        const std::string w = z.substr(2);
        if (z[0] == 'm') {
            if (inMedia) break;  // only the first audio stream counts
            int p = 0, k = -1;
            if (sscanf_s(w.c_str(), "audio %d%*[^ ] RTP/AVP %d", &p, &k) == 2 ||
                sscanf_s(w.c_str(), "audio %d RTP/AVP %d", &p, &k) == 2) {
                inMedia = true;
                a.port = p;
                a.payload = k;
            }
        } else if (z[0] == 'c' && w.compare(0, 7, "IN IP4 ") == 0) {
            const size_t s = w.find('/', 7);
            (inMedia ? media : session) = w.substr(7, s == std::string::npos ? s : s - 7);
        } else if (z[0] == 's' && !inMedia) {
            a.name = wide(w.substr(0, 200));
            for (auto& c : a.name)
                if (c < 32) c = L' ';
            if (a.name.size() > 60) a.name.resize(60);
        } else if (z[0] == 'o' && !inMedia)
            a.origin = w.substr(0, 200);
        else if (z[0] == 'a') {
            if (!w.compare(0, 10, "ts-refclk:")) (inMedia ? a.clock : sessionClock) = w.substr(10, 80);
            if (!inMedia) continue;
            int k = -1, r = 0, c = 1;
            char f[16] = "";
            if (sscanf_s(w.c_str(), "rtpmap:%d %15[^/]/%d/%d", &k, f, (unsigned)sizeof f, &r, &c) >= 3 &&
                k == a.payload) {
                a.format = f;
                a.rate = r;
                a.channels = c;
            }
            double p = 0;
            if (sscanf_s(w.c_str(), "ptime:%lf", &p) == 1) a.ptime = p;
        }
    }
    a.group = media.empty() ? session : media;
    if (a.clock.empty()) a.clock = sessionClock;
    // 239.255.255.255 is the address of the announcements themselves, seen as a placeholder without audio
    if (!inMedia || !validGroup(a.group) || a.port < 1 || a.port > 65535) return false;
    a.problem = a.format != "L24" && a.format != "L16"           ? Problem::Format
                : a.rate != kRate                                ? Problem::Rate
                : a.channels < 1 || a.channels > kStreamChannels ? Problem::Channels
                : std::fabs(a.ptime - 1) > 0.05                  ? Problem::PacketTime
                                                                 : Problem::None;
    return true;
}

int parseSap(const uint8_t* b, int n, uint32_t from, Announcement& a) {
    if (n < 8 || b[0] >> 5 != 1 || b[0] & 3) return 0;  // version 1, not encrypted, not compressed
    const int start = 4 + (b[0] & 0x10 ? 16 : 4) + b[1] * 4;
    if (start >= n) return 0;
    std::string t((const char*)b + start, (size_t)(n - start));
    if (t.compare(0, 2, "v=") &&
        t.compare(0, 2, "o=")) {  // usually "application/sdp" and a zero; others use CR LF, LF or nothing
        size_t z = 0;
        if (!t.compare(0, 15, "application/sdp"))
            z = 15;
        else {
            z = t.find_first_of(std::string("\0\r\n", 3));
            if (z == std::string::npos) return 0;
        }
        while (z < t.size() && (t[z] == 0 || t[z] == '\r' || t[z] == '\n' || t[z] == ' ')) ++z;
        t.erase(0, z);
    }
    a.from = from;
    a.hash = (uint16_t)(b[2] << 8 | b[3]);
    const bool ok = parseSdp(t, a);
    if (!(b[0] & 4)) return ok ? 1 : 0;
    if (a.origin.empty() && !t.compare(0, 2, "o=")) {
        const size_t e = t.find_first_of("\r\n");
        a.origin = t.substr(2, e == std::string::npos ? e : e - 2);
    }
    return -1;
}

static uint32_t hashOf(const std::string& t) {
    uint32_t h = 2166136261u;
    for (char c : t) h = (h ^ (uint8_t)c) * 16777619u;
    return h;
}

static std::string ipText(uint32_t ip) {
    char b[32];
    in_addr x{};
    x.s_addr = ip;
    inet_ntop(AF_INET, &x, b, sizeof b);
    return b;
}

std::string buildSdp(const Description& d, uint32_t ip, uint32_t version) {
    const std::string name = utf8(d.name), n = std::to_string(d.channels), p = std::to_string(d.payload);
    std::string clock;
    if (d.ptpId) {
        for (int i = 7; i >= 0; --i) {
            char h[4];
            snprintf(h, 4, i ? "%02X-" : "%02X", (unsigned)(d.ptpId >> (i * 8) & 255));
            clock += h;
        }
        clock = "a=ts-refclk:ptp=IEEE1588-2008:" + clock + ":" + std::to_string(d.ptpDomain) +
                "\r\na=mediaclk:direct=0\r\n";
    } else {
        std::string m;
        for (size_t i = 0; i + 1 < d.mac.size(); i += 2) {
            if (i) m += '-';
            m += (char)toupper(d.mac[i]);
            m += (char)toupper(d.mac[i + 1]);
        }
        clock = (m.empty() ? std::string("a=ts-refclk:local") : "a=ts-refclk:localmac=" + m) +
                "\r\na=mediaclk:sender\r\n";
    }
    return "v=0\r\no=- " + std::to_string(d.session) + " " + std::to_string(version) + " IN IP4 " +
           ipText(ip) + "\r\ns=" + name + "\r\nc=IN IP4 " + d.group + "/" +
           std::to_string(std::max(1, d.ttl)) + "\r\nt=0 0\r\nm=audio " + std::to_string(d.port) +
           " RTP/AVP " + p + "\r\na=rtpmap:" + p + " L24/48000/" + n + "\r\na=ptime:1\r\n" + clock +
           "a=recvonly\r\n";
}

std::vector<char> buildSap(const std::string& sdp, uint32_t ip, bool deletion) {
    uint16_t id = (uint16_t)hashOf(sdp);
    if (!id) id = 1;
    std::vector<char> p{(char)(deletion ? 0x24 : 0x20), 0, (char)(id >> 8), (char)id};
    p.insert(p.end(), (char*)&ip, (char*)&ip + 4);
    const char type[] = "application/sdp";
    p.insert(p.end(), type, type + sizeof type);
    p.insert(p.end(), sdp.begin(), sdp.end());
    return p;
}

void Browser::start(Shared* s) {
    stop();
    s_ = s;
    quit_ = false;
    thread_ = std::thread([this] { run(); });
}

void Browser::stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
}

void Browser::run() {
    unsigned long long s = kNoSocket;
    uint32_t index = 0, ip = 0;
    int64_t next = 0, heard = 0;
    uint8_t b[4096];
    in_addr group{};
    inet_pton(AF_INET, "239.255.255.255", &group);
    while (!quit_) {
        const int64_t j = msNow();
        const uint32_t i = s_->adapterIndex, a = s_->adapterIp;
        if (i != index || a != ip || (s == kNoSocket && j >= next)) {
            if (s != kNoSocket) closesocket((SOCKET)s);
            s = kNoSocket;
            index = i;
            ip = a;
            next = j + 5000;
            heard = j;
            if (i && (s = openShared(ip, 9875, 1 << 18, nullptr)) != kNoSocket &&
                !joinGroup(s, group.s_addr, index, true)) {
                closesocket((SOCKET)s);
                s = kNoSocket;
            }
        }
        {  // an hour without a word: gone
            std::lock_guard<std::mutex> l(lock_);
            const size_t n = list_.size();
            list_.erase(std::remove_if(list_.begin(), list_.end(),
                                       [&](const Announcement& x) { return j - x.seen > 3600000; }),
                        list_.end());
            if (list_.size() != n) ++version_;
        }
        if (s == kNoSocket) {
            Sleep(100);
            continue;
        }
        // Nothing from others for a while: some switches forget who wants to listen, so join again.
        if (j - heard > 30000) {
            heard = j;
            joinGroup(s, group.s_addr, index, false);
            joinGroup(s, group.s_addr, index, true);
        }
        fd_set f;
        FD_ZERO(&f);
        FD_SET((SOCKET)s, &f);
        timeval w{0, 200000};
        if (select(0, &f, nullptr, nullptr, &w) <= 0) continue;
        sockaddr_in from{};
        int fl = sizeof from;
        const int n = recvfrom((SOCKET)s, (char*)b, sizeof b, 0, (sockaddr*)&from, &fl);
        if (n <= 0) continue;
        if (from.sin_addr.s_addr != ip) heard = j;
        Announcement x;
        const int kind = parseSap(b, n, from.sin_addr.s_addr, x);
        if (!kind) continue;
        x.seen = msNow();
        std::lock_guard<std::mutex> l(lock_);
        if (kind < 0) {
            const size_t n0 = list_.size();
            list_.erase(std::remove_if(list_.begin(), list_.end(),
                                       [&](const Announcement& y) {
                                           return y.from == x.from &&
                                                  ((y.hash == x.hash && x.origin.empty()) ||
                                                   (!x.origin.empty() && y.origin == x.origin));
                                       }),
                        list_.end());
            if (n0 != list_.size()) ++version_;
            continue;
        }
        auto y = std::find_if(list_.begin(), list_.end(), [&](const Announcement& q) {
            return q.from == x.from && q.group == x.group && q.port == x.port;
        });
        if (y == list_.end()) {
            if (list_.size() >= 200) continue;
            list_.push_back(x);
            ++version_;
        } else {
            if (y->name != x.name || y->problem != x.problem || y->channels != x.channels ||
                y->clock != x.clock || y->format != x.format)
                ++version_;
            *y = x;
        }
        // By name, numbers as numbers: 9–16 comes before 17–24.
        std::stable_sort(list_.begin(), list_.end(), [](const Announcement& p, const Announcement& q) {
            return (p.problem == Problem::None) != (q.problem == Problem::None)
                       ? p.problem == Problem::None
                       : StrCmpLogicalW(p.name.c_str(), q.name.c_str()) < 0;
        });
    }
    if (s != kNoSocket) closesocket((SOCKET)s);
}

}  // namespace tw
