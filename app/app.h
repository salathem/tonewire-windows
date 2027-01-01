// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The Tonewire authors

// What the window and the rest of the app share.
#pragma once
#include <memory>
#include <string>
#include "../net/engine.h"
#include "windows.h"
#include "words.h"

namespace tw {

enum class Light {
    Grey,
    Green,
    Yellow,
    Orange
};  // off, it runs, it starts or searches, somebody has to do something

enum class Question { None, New, Refused };  // may we send in this network?

struct Status {
    Light light = Light::Grey;
    std::wstring title, text;
    bool tell = false;
    Question question = Question::None;
};  // tell: the title is more important than the numbers

struct App {
    HINSTANCE instance = nullptr;
    HWND window = nullptr;
    std::wstring exe, folder;
    bool test = false;
    Settings set;
    std::unique_ptr<Engine> engine;
    WindowsSound windows;       // what other programs play on a Windows output, if the user wants it sent
    void takeWindows();         // starts or ends that, as the settings say
    std::wstring failed;        // failed: why the engine does not run
    std::wstring wrongAdapter;  // the chosen adapter has no cable: what to do
    void checkAdapter();
    std::wstring elsewhere, elsewhereName;  // this stream was found at another address, but in another format
    std::wstring removed;                   // a stream was taken off the list: which one, why, and what helps
    std::wstring warning;                   // sound arrives, but not clean
    Watcher watcher;                        // begins again by itself with what is stuck

    bool running() const;  // sound goes out or comes in right now
    // Ends this program at once, and the guard starts it again. No stream is taken back, so that receivers
    // keep them. tries: what the watcher has to remember, 0: a person wanted it
    void restart(Part p = Part::Engine, int tries = 0);

    int64_t agreed = 0;       // when the user switched sending on: that is also the answer for this network
    bool agreedAgain = false;  // even if the answer was no before

    void agree(bool again) {
        agreed = msNow();
        agreedAgain = again;
    }

    void decide(const KnownNetwork& net, bool send);  // the answer of the user for a network
    void forget(const KnownNetwork& net);

    Here here() const { return engine && set.tx.on ? engine->here() : Here{}; }

    const Shared* shared() const { return engine ? engine->shared() : nullptr; }

    bool update(Settings s,
                bool silent =
                    false);  // save and take over; false: could not be saved (told the user, or only the log)
    Status receiving() const, sending() const;  // for the two fields of the window
    Status status() const;                      // both in one, for the icon next to the clock and the log
    bool network(Status& z) const;              // true: something that stops both
    bool again(Part p, Status& z) const;        // true: this part was stuck and begins again
    std::wstring programs() const;              // which audio programs use the driver
};

extern App g_app;

std::wstring format(const wchar_t* f, ...);
void note(const std::wstring& t);  // line in the log
std::wstring logFile();
std::wstring windowClass();

// ui.cpp
bool createWindow();
void showWindow();
void tick();                 // every 200 ms
void vanish();               // before the program ends without a goodbye
bool dialogMessage(MSG* m);  // keys for moving between the controls
void trayIcon(bool again = false);
constexpr UINT WM_TRAY = WM_APP + 1, WM_SHOW = WM_APP + 2;

}  // namespace tw
