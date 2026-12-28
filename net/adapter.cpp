// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <iphlpapi.h>
#include "adapter.h"
#include <algorithm>
#include <cwctype>
#pragma comment(lib, "ws2_32")
#pragma comment(lib, "iphlpapi")

namespace tw {

static std::wstring lower(std::wstring t) {
    for (auto& c : t) c = (wchar_t)towlower(c);
    return t;
}

std::vector<Adapter> adapters() {
    std::vector<Adapter> r;
    ULONG n = 32768, e = 0;
    std::vector<BYTE> b;
    do {
        b.resize(n);
        e = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                 (IP_ADAPTER_ADDRESSES*)b.data(), &n);
    } while (e == ERROR_BUFFER_OVERFLOW);
    if (e) return r;
    for (auto* a = (IP_ADAPTER_ADDRESSES*)b.data(); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->FirstUnicastAddress) continue;
        Adapter x;
        x.index = a->IfIndex;
        x.name = a->FriendlyName;
        x.description = a->Description;
        x.ip = ((sockaddr_in*)a->FirstUnicastAddress->Address.lpSockaddr)->sin_addr.s_addr;
        for (ULONG i = 0; i < a->PhysicalAddressLength && i < 6; ++i) {
            wchar_t h[4];
            swprintf_s(h, L"%02x", a->PhysicalAddress[i]);
            x.mac += h;
        }
        x.wifi = a->IfType == IF_TYPE_IEEE80211;
        x.loopback = a->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
        x.gateway = a->FirstGatewayAddress != nullptr;
        ConvertLengthToIpv4Mask(a->FirstUnicastAddress->OnLinkPrefixLength, (PULONG)&x.mask);
        for (auto* g = a->FirstGatewayAddress; g; g = g->Next) {  // the lowest one, whatever their order is
            const uint32_t v = ((sockaddr_in*)g->Address.lpSockaddr)->sin_addr.s_addr;
            if (v && (!x.router || ntohl(v) < ntohl(x.router))) x.router = v;
        }
        const std::wstring d = lower(x.description);
        for (const wchar_t* w : {L"virtual", L"hyper-v", L"vpn", L"tap", L"wintun", L"bluetooth"})
            if (d.find(w) != std::wstring::npos) x.isVirtual = true;
        if (!x.loopback && a->IfType != IF_TYPE_ETHERNET_CSMACD && !x.wifi) x.isVirtual = true;
        r.push_back(x);
    }
    auto rank = [](const Adapter& a) {
        return a.loopback ? 9 : (a.isVirtual ? 4 : 0) + (a.wifi ? 2 : 0) + (a.gateway ? 0 : 1);
    };
    std::stable_sort(r.begin(), r.end(),
                     [&](const Adapter& x, const Adapter& y) { return rank(x) < rank(y); });
    return r;
}

bool findAdapter(const std::wstring& wanted, Adapter& out) {
    const std::wstring w = lower(wanted);
    std::wstring mac;
    for (wchar_t c : w)
        if (iswxdigit(c)) mac += c;
    for (const auto& a : adapters()) {
        wchar_t ip[32] = L"";
        in_addr x{};
        x.s_addr = a.ip;
        InetNtopW(AF_INET, &x, ip, 32);
        if (w.empty() || w == L"auto" ? !a.loopback && !a.isVirtual && !a.wifi
                                      : w == ip || w == lower(a.name) || w == lower(a.description) ||
                                            (mac.size() == 12 && mac == a.mac)) {
            out = a;
            return true;
        }
    }
    return false;
}

unsigned long long openShared(uint32_t ip, int port, int buffer, int* error) {
    const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        if (error) *error = WSAGetLastError();
        return kNoSocket;
    }
    BOOL yes = TRUE, no = FALSE;
    DWORD x = 0;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char*)&yes, sizeof yes);
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, (char*)&buffer, sizeof buffer);
    setsockopt(s, IPPROTO_IP, IP_PKTINFO, (char*)&yes, sizeof yes);
    WSAIoctl(s, SIO_UDP_CONNRESET, &no, sizeof no, nullptr, 0, &x, nullptr, nullptr);
    sockaddr_in here{};
    here.sin_family = AF_INET;
    here.sin_port = htons((u_short)port);
    if (ip == kLoopback) here.sin_addr.s_addr = kLoopback;
    if (bind(s, (sockaddr*)&here, sizeof here)) {
        if (error) *error = WSAGetLastError();
        closesocket(s);
        return kNoSocket;
    }
    if (error) *error = 0;
    return (unsigned long long)s;
}

bool joinGroup(unsigned long long s, uint32_t group, unsigned long index, bool join) {
    ip_mreq m{};
    m.imr_multiaddr.s_addr = group;
    m.imr_interface.s_addr = htonl(index);  // index, not address: survives a change of address
    return !setsockopt((SOCKET)s, IPPROTO_IP, join ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP, (char*)&m,
                       sizeof m);
}

unsigned long long openSender(uint32_t ip, unsigned long index, int ttl, uint32_t group, int port) {
    const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return kNoSocket;
    const DWORD via = htonl(index);
    if (ip == kLoopback) ttl = 0;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (char*)&via, sizeof via);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, (char*)&ttl, sizeof ttl);
    int buffer = 1 << 20;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, (char*)&buffer, sizeof buffer);
    sockaddr_in here{}, there{};
    here.sin_family = there.sin_family = AF_INET;
    here.sin_addr.s_addr = ip;
    there.sin_port = htons((u_short)port);
    there.sin_addr.s_addr = group;
    if (bind(s, (sockaddr*)&here, sizeof here) || connect(s, (sockaddr*)&there, sizeof there)) {
        closesocket(s);
        return kNoSocket;
    }
    return (unsigned long long)s;
}

}  // namespace tw
