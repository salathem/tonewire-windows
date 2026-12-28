// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// Network adapters of this PC.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace tw {

struct Adapter {
    unsigned long index = 0;
    uint32_t ip = 0, mask = 0, router = 0;  // network byte order. router: the gateway entered, 0: none
    std::wstring name, description, mac;  // mac: 12 hex digits, empty for the loopback adapter
    bool wifi = false, isVirtual = false, gateway = false, loopback = false;

    bool noCable() const {
        return isVirtual && !gateway;
    }  // only inside this PC, such as the one of WSL. With a gateway it may stand for a real one (Hyper-V)
};

std::vector<Adapter> adapters();  // only those that are up and have an IPv4 address, best first
// wanted: MAC address, IP address, name, or "auto" (best wired adapter, never a virtual one).
bool findAdapter(const std::wstring& wanted, Adapter& out);

constexpr uint32_t kLoopback = 0x0100007F;  // 127.0.0.1 in network byte order

// UDP socket on a shared port. For the loopback adapter it is bound to 127.0.0.1, so tests never trigger the
// firewall.
unsigned long long openShared(uint32_t adapterIp, int port, int receiveBuffer, int* error);
bool joinGroup(unsigned long long socket, uint32_t groupBe, unsigned long index, bool join);
// Connected socket that sends to a multicast group through one adapter. ttl is 0 on the loopback adapter.
unsigned long long openSender(uint32_t adapterIp, unsigned long index, int ttl, uint32_t groupBe, int port);
constexpr unsigned long long kNoSocket = ~0ull;

}  // namespace tw
