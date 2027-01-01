// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include <winsock2.h>
#include <ws2tcpip.h>
#include "settings.h"
#include <shlobj.h>
#include <algorithm>
#include <map>
#include <random>
#pragma comment(lib, "ws2_32")
#pragma comment(lib, "shell32")
#pragma comment(lib, "ole32")
#pragma comment(lib, "advapi32")

namespace tw {

std::string utf8(const std::wstring& t) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, t.data(), (int)t.size(), nullptr, 0, nullptr, nullptr);
    std::string r((size_t)n, 0);
    WideCharToMultiByte(CP_UTF8, 0, t.data(), (int)t.size(), r.data(), n, nullptr, nullptr);
    return r;
}

std::wstring wide(const std::string& t) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, t.data(), (int)t.size(), nullptr, 0);
    std::wstring r((size_t)n, 0);
    MultiByteToWideChar(CP_UTF8, 0, t.data(), (int)t.size(), r.data(), n);
    return r;
}

static uint32_t address(const std::string& t) {
    in_addr a{};
    return inet_pton(AF_INET, t.c_str(), &a) == 1 ? ntohl(a.s_addr) : 0;
}

static std::string addressText(uint32_t a) {
    char b[32];
    in_addr x{};
    x.s_addr = htonl(a);
    inet_ntop(AF_INET, &x, b, sizeof b);
    return b;
}

bool validGroup(const std::string& g) {
    const uint32_t a = address(g);
    return a >> 28 == 14 && a != 0xEFFFFFFF;
}

bool validTxBase(const std::string& base) {
    const uint32_t a = address(base), last = a & 255;
    if (a >> 24 != 239 || a >> 16 == 0xEFFF || last < 1 || last > 247) return false;  // 8 addresses in a row
    return a >> 16 != (239u << 8 | 200);  // mixing consoles from one maker send there by themselves
}

std::string randomTxBase() {
    std::random_device r;
    std::uniform_int_distribution<int> third(1, 254), last(1, 247);
    const int c = third(r), d = last(r);
    return addressText(239u << 24 | 69u << 16 | (uint32_t)c << 8 | (uint32_t)d);
}

uint32_t randomSession() {
    std::random_device r;
    return std::uniform_int_distribution<uint32_t>(1u << 20, 0xFFFFFFF0u)(r);
}

// This Windows, as a number that says nothing about it. Only written into the settings file, never sent.
static uint32_t thisMachine() {
    wchar_t g[64] = L"";
    DWORD n = sizeof g;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid",
                 RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, g, &n);
    uint32_t h = 2166136261u;
    for (const wchar_t* c = g; *c; ++c) h = (h ^ (uint32_t)*c) * 16777619u;
    return h ? h : 1;
}

uint64_t networkId(const std::string& facts) {
    static const uint32_t here = thisMachine();
    uint64_t h = 14695981039346656037ull;
    for (char c : std::to_string(here) + " " + facts) h = (h ^ (uint8_t)c) * 1099511628211ull;
    return h ? h : 1;
}

std::string today() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char b[16];
    sprintf_s(b, "%04d-%02d-%02d", t.wYear, t.wMonth, t.wDay);
    return b;
}

void Settings::answer(KnownNetwork net, bool send) {
    if (!net.id) return;
    net.send = send;
    net.seen = today();
    networks.erase(std::remove_if(networks.begin(), networks.end(),
                                  [&](const KnownNetwork& k) { return k.id == net.id; }),
                   networks.end());
    networks.insert(networks.begin(), net);
    if (networks.size() > kMaxNetworks) networks.resize(kMaxNetworks);
}

// Up to 2.0 the number was calculated like this. Whoever upgrades keeps it.
static uint32_t oldSession(const Settings& s) {
    const std::string t = s.tx.base + ":" + std::to_string(s.tx.port) + "/" +
                          std::to_string(txStreamChannels(s.channels)) + "/" +
                          utf8(txStreamName(s.name, s.channels, 0));
    uint32_t h = 2166136261u;
    for (char c : t) h = (h ^ (uint8_t)c) * 16777619u;
    return h ? h : 1;
}

std::string nthGroup(const std::string& base, int n) { return addressText(address(base) + (uint32_t)n); }

int txStreams(int channels) { return std::max(1, channels / kStreamChannels); }

int txStreamChannels(int channels) { return std::min(channels, kStreamChannels); }

std::wstring txStreamName(const std::wstring& name, int channels, int stream) {
    if (channels <= kStreamChannels) return name;
    return name + L" " + std::to_wstring(stream * kStreamChannels + 1) + L"\u2013" +
           std::to_wstring((stream + 1) * kStreamChannels);
}

std::wstring settingsFolder() {
    std::wstring d = envText(L"TONEWIRE_DIR");
    if (d.empty()) {
        PWSTR p = nullptr;
        if (SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p) == S_OK)
            d = std::wstring(p) + L"\\Tonewire";
        CoTaskMemFree(p);
    }
    if (!d.empty() && d.back() != L'\\') d += L'\\';
    return d;
}

static std::wstring clean(std::wstring t, size_t most) {
    for (auto& c : t)
        if (c < 32 || c == 127) c = L' ';
    while (!t.empty() && t.front() == L' ') t.erase(0, 1);
    if (t.size() > most) t.resize(most);
    while (!t.empty() && t.back() == L' ') t.pop_back();
    return t;
}

// The whole file in one go, so nobody can change it halfway. UTF-16, UTF-8 or the old Windows encoding,
// however it was edited.
static bool readFile(const std::wstring& file, std::wstring& t) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::string b(1 << 18, 0);
    DWORD n = 0;
    const BOOL ok = ReadFile(h, b.data(), (DWORD)b.size(), &n, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    b.resize(n);
    if (n >= 2 && (uint8_t)b[0] == 0xFF && (uint8_t)b[1] == 0xFE) {
        t.assign((const wchar_t*)(b.data() + 2), (n - 2) / 2);
        return true;
    }
    if (n >= 3 && b.compare(0, 3, "\xEF\xBB\xBF") == 0) b.erase(0, 3);
    if (b.empty()) {
        t.clear();
        return true;
    }
    UINT code = CP_UTF8;
    int k = MultiByteToWideChar(code, MB_ERR_INVALID_CHARS, b.data(), (int)b.size(), nullptr, 0);
    if (!k) {
        code = CP_ACP;
        k = MultiByteToWideChar(code, 0, b.data(), (int)b.size(), nullptr, 0);
    }
    t.assign((size_t)k, 0);
    MultiByteToWideChar(code, 0, b.data(), (int)b.size(), t.data(), k);
    return true;
}

bool Settings::load(const std::wstring& file) {
    std::wstring all;
    if (!readFile(file, all)) return false;
    *this = {};
    auto lower = [](std::wstring t) {
        for (auto& c : t)
            if (c >= L'A' && c <= L'Z') c += 32;
        return t;
    };
    auto trim = [](const std::wstring& t) {
        const size_t a = t.find_first_not_of(L" \t"), b = t.find_last_not_of(L" \t");
        return a == t.npos ? std::wstring() : t.substr(a, b - a + 1);
    };
    std::map<std::wstring, std::wstring> found;
    std::wstring section;
    for (size_t i = 0; i < all.size();) {
        size_t e = all.find_first_of(L"\r\n", i);
        if (e == all.npos) e = all.size();
        const std::wstring l = trim(all.substr(i, e - i));
        i = e + 1;
        if (l.empty() || l[0] == L';') continue;
        if (l[0] == L'[') {
            section = lower(trim(l.substr(1, l.find(L']') - 1))) + L"/";
            continue;
        }
        if (const size_t g = l.find(L'='); g != l.npos)
            found.emplace(section + lower(trim(l.substr(0, g))),
                          trim(l.substr(g + 1)));  // the first one counts
    }
    auto text = [&](const wchar_t* s, const wchar_t* k) {
        const auto x = found.find(lower(s) + L"/" + lower(k));
        return x == found.end() ? std::wstring() : x->second;
    };
    auto number = [&](const wchar_t* s, const wchar_t* k, int other, int lo, int hi) {
        const std::wstring t = text(s, k);
        if (t.empty()) return other;
        const int v = _wtoi(t.c_str());
        return v < lo || v > hi ? other : v;
    };
    const wchar_t* I = L"Interface";
    ready = number(I, L"Ready", 0, 0, 1) == 1;
    if (const auto n = clean(text(I, L"Name"), 40); !n.empty()) name = n;
    if (const auto a = clean(text(I, L"Adapter"), 90); !a.empty()) adapter = a;
    channels = number(I, L"Channels", 2, 2, kMaxChannels);
    if (!validSize(channels)) channels = 2;
    bufferMs = number(I, L"BufferMs", 50, kMinRxMs, kMaxRxMs);
    for (int i = 1; i <= kMaxRx; ++i) {
        const std::wstring s = L"Receive" + std::to_wstring(i);
        RxConfig r;
        r.group = utf8(text(s.c_str(), L"Group"));
        if (!validGroup(r.group)) continue;
        r.name = clean(text(s.c_str(), L"Name"), 60);
        r.port = number(s.c_str(), L"Port", 5004, 1, 65535);
        r.channels = number(s.c_str(), L"Channels", 2, 1, kStreamChannels);
        r.first = number(s.c_str(), L"First", 1, 1, kMaxChannels) - 1;
        r.payload = number(s.c_str(), L"Payload", -1, 0, 127);
        r.bufferMs = number(s.c_str(), L"BufferMs", 0, kMinRxMs, kMaxRxMs);
        r.origin = utf8(clean(text(s.c_str(), L"Origin"), 200));
        r.format = text(s.c_str(), L"Format") == L"L16" ? "L16" : "L24";
        bool fits = r.first + r.channels <= channels;
        for (const auto& o : rx) {
            if (o.sameStream(r)) fits = false;
            if (r.first < o.first + o.channels && o.first < r.first + r.channels) fits = false;
        }
        if (fits) rx.push_back(r);
    }
    const wchar_t* L = L"Listen";
    listen.output = clean(text(L, L"Output"), 200);
    if (!listen.output.empty()) {
        listen.outputName = clean(text(L, L"OutputName"), 100);
        listen.db = number(L, L"Level", -20, kMinListenDb, kMaxListenDb);
    }
    const wchar_t* S = L"Send";
    tx.base = utf8(text(S, L"Address"));
    if (!validTxBase(tx.base)) tx.base.clear();
    tx.on = number(S, L"On", 0, 0, 1) == 1 && !tx.base.empty();
    tx.askFirst = number(S, L"AskFirst", 1, 0, 1) == 1;
    tx.windows = clean(text(S, L"Windows"), 200);
    if (!tx.windows.empty()) tx.windowsName = clean(text(S, L"WindowsName"), 100);
    tx.lastUsed = utf8(text(S, L"LastUsed"));
    tx.port = number(S, L"Port", 5004, 1024, 65534);
    tx.bufferMs = number(S, L"BufferMs", 10, kMinTxMs, kMaxTxMs);
    tx.payload = number(S, L"Payload", 98, 96, 127);
    tx.hops = number(S, L"Hops", 1, 1, 64);
    tx.ptpDomain = number(S, L"PtpDomain", 0, 0, 127);
    tx.ptpPort = number(S, L"PtpPort", 319, 1, 65534);
    tx.checkSeconds = number(S, L"CheckSeconds", 12, 1, 60);
    if (!tx.on) tx.lastUsed.clear();
    tx.session = (uint32_t)wcstoul(text(S, L"Session").c_str(), nullptr, 10);
    if (!tx.session && !tx.base.empty()) tx.session = oldSession(*this);
    // Settings copied from another PC: two devices must never have the same number. 0: the app makes a new
    // one.
    const std::wstring machine = text(S, L"Machine");
    const bool ourFile = machine.empty() || machine == std::to_wstring(thisMachine());
    if (!ourFile) tx.session = 0;
    for (size_t i = 1; ourFile && i <= kMaxNetworks; ++i) {
        const std::wstring s = L"Network" + std::to_wstring(i);
        KnownNetwork k;
        k.id = wcstoull(text(s.c_str(), L"Id").c_str(), nullptr, 16);
        if (!k.id) continue;
        k.range = utf8(clean(text(s.c_str(), L"Range"), 20));
        k.seen = utf8(clean(text(s.c_str(), L"Seen"), 10));
        k.router = number(s.c_str(), L"Router", 0, 0, 1) == 1;
        k.send = number(s.c_str(), L"Send", 0, 0, 1) == 1;
        networks.push_back(k);
    }
    return true;
}

bool Settings::save(const std::wstring& file) const {
    std::wstring t = L"\uFEFF";
    auto line = [&](const wchar_t* k, const std::wstring& v) {
        t += k;
        t += L"=";
        t += v;
        t += L"\r\n";
    };
    auto num = [&](const wchar_t* k, int v) { line(k, std::to_wstring(v)); };
    t += L"[Interface]\r\n";
    num(L"Ready", ready);
    line(L"Name", name);
    num(L"Channels", channels);
    line(L"Adapter", adapter);
    num(L"BufferMs", bufferMs);
    int i = 0;
    for (const auto& r : rx) {
        t += L"\r\n[Receive" + std::to_wstring(++i) + L"]\r\n";
        line(L"Name", r.name);
        line(L"Group", wide(r.group));
        num(L"Port", r.port);
        num(L"Channels", r.channels);
        line(L"Format", wide(r.format));
        num(L"First", r.first + 1);
        if (r.payload >= 0) num(L"Payload", r.payload);
        if (r.bufferMs) num(L"BufferMs", r.bufferMs);
        if (!r.origin.empty()) line(L"Origin", wide(r.origin));
    }
    t += L"\r\n[Send]\r\n";
    num(L"On", tx.on);
    num(L"AskFirst", tx.askFirst);
    if (!tx.windows.empty()) {
        line(L"Windows", tx.windows);
        line(L"WindowsName", tx.windowsName);
    }
    line(L"Address", wide(tx.base));
    num(L"Port", tx.port);
    line(L"LastUsed", tx.on ? wide(tx.lastUsed) : L"");
    num(L"BufferMs", tx.bufferMs);
    num(L"Payload", tx.payload);
    num(L"Hops", tx.hops);
    num(L"PtpDomain", tx.ptpDomain);
    num(L"PtpPort", tx.ptpPort);
    num(L"CheckSeconds", tx.checkSeconds);
    line(L"Session", std::to_wstring(tx.session));
    line(L"Machine", std::to_wstring(thisMachine()));
    i = 0;
    for (const auto& k : networks) {
        wchar_t id[20];
        swprintf_s(id, L"%016llx", (unsigned long long)k.id);
        t += L"\r\n[Network" + std::to_wstring(++i) + L"]\r\n";
        line(L"Id", id);
        line(L"Range", wide(k.range));
        num(L"Router", k.router);
        num(L"Send", k.send);
        line(L"Seen", wide(k.seen));
    }
    if (!listen.output.empty()) {
        t += L"\r\n[Listen]\r\n";
        line(L"Output", listen.output);
        line(L"OutputName", listen.outputName);
        num(L"Level", listen.db);
    }
    // Write a copy first, then swap: a crash never leaves half a file.
    const std::wstring copy = file + L".new";
    CreateDirectoryW(file.substr(0, file.find_last_of(L'\\')).c_str(), nullptr);
    HANDLE h = CreateFileW(copy.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    const DWORD bytes = (DWORD)(t.size() * 2);
    const bool ok = WriteFile(h, t.data(), bytes, &n, nullptr) && n == bytes && FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok || !MoveFileExW(copy.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(copy.c_str());
        return false;
    }
    return true;
}

int Settings::freeInput(int n) const {
    const int step = n > 1 ? 2 : 1;  // stereo starts on an odd input: 1-2, 3-4 ...
    for (int f = 0; f + n <= channels; f += step) {
        bool ok = true;
        for (const auto& r : rx)
            if (f < r.first + r.channels && r.first < f + n) ok = false;
        if (ok) return f;
    }
    return -1;
}

}  // namespace tw
