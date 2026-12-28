// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

#include <winsock2.h>
#include <ws2tcpip.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include "engine.h"
#include "adapter.h"

namespace tw {

static void WINAPI networkChanged(void* look, MIB_IPINTERFACE_ROW*, MIB_NOTIFICATION_TYPE) {
    *(std::atomic<bool>*)look = true;
}

bool Engine::start(const Settings& set) {
    if (!memory_.open()) return false;
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    Shared* s = memory_.get();
    s->appPid = GetCurrentProcessId();
    s->adapterIndex = 0;
    s->adapterIp = 0;
    s->netState = NET_STARTING;
    s->netError = 0;
    s->ptpHeard = 0;
    s->ptpLocked = 0;
    s->ptpId = 0;
    s->adapter[0] = 0;
    set_ = set;
    s->channels = (uint32_t)set.channels;
    s->buffer = (uint32_t)(set.bufferMs * kRate / 1000);
    s->heartbeat = msNow();
    quit_ = false;
    look_ = true;
    receiver_.start(s, &ptp_);
    browser_.start(s);
    sender_.start(s, &ptp_, &browser_);
    watch_ = std::thread([this] { watch(); });
    apply(set);
    return true;
}

void Engine::stop() {
    if (!memory_.get()) return;
    sender_.stop();
    browser_.stop();
    ptp_.stop();
    receiver_.stop();
    quit_ = true;
    if (watch_.joinable()) watch_.join();
    Shared* s = memory_.get();
    s->heartbeat = 0;
    s->appPid = 0;
    s->adapterIndex = 0;
    memory_.close();
}

void Engine::apply(const Settings& set) {
    Shared* s = memory_.get();
    bool ptpNew;
    {
        std::lock_guard<std::mutex> l(lock_);
        ptpNew = set.tx.on != ptp_.running() || set.tx.ptpDomain != set_.tx.ptpDomain ||
                 set.tx.ptpPort != set_.tx.ptpPort;
        if (set.adapter != set_.adapter) look_ = true;
        set_ = set;
    }
    s->channels = (uint32_t)set.channels;
    s->buffer = (uint32_t)(set.bufferMs * kRate / 1000);
    if (!set.tx.on) {
        sender_.configure(set);
        if (ptp_.running()) ptp_.stop();
        s->ptpHeard = 0;
        s->ptpLocked = 0;
    } else {
        if (ptpNew) ptp_.start(s, set.tx.ptpDomain, set.tx.ptpPort);
        sender_.configure(set);
    }
    receiver_.configure(set.rx);
}

// Always the adapter the user chose, never another one. If it is gone, the window says so.
void Engine::watch() {
    HANDLE note = nullptr;
    NotifyIpInterfaceChange(AF_INET, networkChanged, &look_, FALSE, &note);
    int64_t next = 0;
    while (!quit_) {
        const int64_t j = msNow();
        Shared* s = memory_.get();
        if (look_.exchange(false) || j >= next) {
            std::wstring wanted;
            {
                std::lock_guard<std::mutex> l(lock_);
                wanted = set_.adapter;
            }
            Adapter a;
            const bool ok = findAdapter(wanted, a);
            if (ok) wcsncpy_s(s->adapter, a.name.c_str(), _TRUNCATE);
            s->adapterIp = ok ? a.ip : 0;
            s->adapterIndex = ok ? (uint32_t)a.index : 0;
            next = j + (ok ? 5000 : 500);
        }
        Sleep(50);
    }
    if (note) CancelMibChangeNotify2(note);
}

}  // namespace tw
