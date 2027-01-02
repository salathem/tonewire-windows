# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 The Tonewire authors

"""Uses the window of Tonewire like a person would, and checks what it shows and saves.

    python tests/window.py [case ...]       all cases, or only these
    python tests/window.py pictures         draws the pictures in docs/

Everything stays inside this computer (127.0.0.1). The tests have their own settings, so a Tonewire that is
in use is not disturbed. Needs Pillow and NumPy, and a screen with 100 % scaling.
"""

import atexit
import ctypes as c
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time
from ctypes import wintypes as w

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from channels import measure  # noqa: E402

ROOT = os.path.dirname(HERE)
BUILD = os.path.join(ROOT, os.environ.get("OUT", "build"))
STEP = 27 / 21  # pixels per point at 100 %, see scale() in app/ui.cpp

# The numbers of the controls, from app/ui.cpp.
NAME, SIZE, ADAPTER, MORE, SEND, LATENCY = 105, 106, 107, 108, 109, 110
DONE, CANCEL, HEAR, LEVEL, SETTINGS = 119, 120, 130, 131, 132
HEAD_RECEIVING, HEAD_SENDING, DETAIL_LATENCY, DETAIL_SECOND, BAR = 140, 141, 150, 152, 1000
SEND_HERE, NOT_HERE, NETWORKS, WINDOWS = 160, 161, 162, 163
SHOW, QUIT, ABOUT, RESTART, ASK = 201, 203, 204, 205, 206
WM_COMMAND, WM_GETTEXT, WM_SETTEXT, WM_PAGE, WM_PICK, WM_TRAY = 0x111, 0x0D, 0x0C, 0x8005, 0x8007, 0x8001
BY_HAND = 2

user, gdi = c.WinDLL("user32"), c.WinDLL("gdi32")
user.SetProcessDpiAwarenessContext(c.c_void_p(-4))
for function in (user.FindWindowW, user.GetDlgItem, user.GetWindowDC, user.FindWindowExW):
    function.restype = w.HWND
user.GetDlgItem.argtypes = [w.HWND, c.c_int]
user.IsWindowVisible.argtypes = [w.HWND]
user.PrintWindow.argtypes = [w.HWND, c.c_void_p, w.UINT]
user.ReleaseDC.argtypes = [w.HWND, c.c_void_p]
user.RedrawWindow.argtypes = [w.HWND, c.c_void_p, c.c_void_p, w.UINT]
user.GetDC.restype, user.GetDC.argtypes = w.HWND, [w.HWND]
gdi.BitBlt.argtypes = [c.c_void_p, *[c.c_int] * 4, c.c_void_p, c.c_int, c.c_int, w.DWORD]
user.SendMessageW.argtypes = user.PostMessageW.argtypes = [w.HWND, w.UINT, c.c_size_t, c.c_ssize_t]
user.SendMessageW.restype = c.c_ssize_t
for function in (gdi.CreateCompatibleDC, gdi.CreateCompatibleBitmap, gdi.SelectObject):
    function.restype = c.c_void_p
gdi.CreateCompatibleDC.argtypes = gdi.DeleteDC.argtypes = gdi.DeleteObject.argtypes = [c.c_void_p]
gdi.CreateCompatibleBitmap.argtypes = [c.c_void_p, c.c_int, c.c_int]
gdi.SelectObject.argtypes = [c.c_void_p, c.c_void_p]
gdi.GetDIBits.argtypes = [c.c_void_p, c.c_void_p, w.UINT, w.UINT, c.c_void_p, c.c_void_p, w.UINT]

results = []


def check(good, what, seen=""):
    results.append(bool(good))
    print("PASS " if good else "FAIL ", what, "" if good else seen)


def start(program, *arguments, env=None):
    path = os.path.join(BUILD, program)
    process = subprocess.Popen([path, *map(str, arguments)], env=env, stdout=subprocess.DEVNULL)
    atexit.register(process.kill)
    return process


def talker(group, port, channels, level=-20, seconds=60):
    return start("source.exe", "--iface", "127.0.0.1", "--group", group, "--port", port,
                 "--channels", channels, "--level", level, "--seconds", seconds)


def settings(channels, streams=(), sending=True, name="Studio PC", base="239.78.220.1", ptp=8940):
    """Streams: (name, group, port, channels, first input)."""
    text = f"[Interface]\nReady=1\nName={name}\nAdapter=127.0.0.1\nChannels={channels}\nBufferMs=20\n"
    for number, (title, group, port, count, first) in enumerate(streams, 1):
        text += f"[Receive{number}]\nName={title}\nGroup={group}\nPort={port}\n"
        text += f"Channels={count}\nFirst={first}\n"
    return text + f"[Send]\nOn={int(sending)}\nAddress={base}\nPort=5920\nCheckSeconds=2\nPtpPort={ptp}\n"


class Window:
    def __init__(self, name, ini, dark=False, scale=None, language="en", **more):
        self.name = name
        self.folder = os.path.join(BUILD, "probe", "window_" + name)
        os.makedirs(self.folder, exist_ok=True)
        for file in os.listdir(self.folder):
            os.remove(os.path.join(self.folder, file))
        self.ini = os.path.join(self.folder, "Tonewire.ini")
        with open(self.ini, "w", encoding="utf-16", newline="\r\n") as file:
            file.write(ini)
        self.env = dict(os.environ, TONEWIRE_NAME=name, TONEWIRE_DIR=self.folder + "\\",
                        TONEWIRE_LANGUAGE=language, TONEWIRE_DARK=str(int(dark)), **more)
        if scale:
            self.env["TONEWIRE_SCALE"] = str(scale)
        self.process = start("Tonewire.exe", "--hidden", env=self.env)
        self.handle = self.wait_for(lambda: user.FindWindowW("TonewireTest" + name, None))
        owner = w.DWORD()
        user.GetWindowThreadProcessId(w.HWND(self.handle), c.byref(owner))
        atexit.register(self.stop, owner.value)
        user.ShowWindow(self.handle, 4)
        time.sleep(0.4)

    def stop(self, owner):
        """Only the two processes that belong to this test."""
        if self.process.poll() is None:
            command = ["taskkill", "/F", "/PID", str(self.process.pid), "/PID", str(owner)]
            subprocess.run(command, capture_output=True)

    @staticmethod
    def wait_for(what, seconds=10):
        end = time.time() + seconds
        while time.time() < end:
            if found := what():
                return found
            time.sleep(0.05)
        return None

    def press(self, number, where=None):
        user.PostMessageW(where or self.handle, WM_COMMAND, number, 0)
        time.sleep(0.5)

    def read(self, number, where=None):
        buffer = c.create_unicode_buffer(300)
        user.SendMessageW(user.GetDlgItem(where or self.handle, number), WM_GETTEXT, 300, c.addressof(buffer))
        return buffer.value

    def write(self, number, text, where=None):
        buffer = c.create_unicode_buffer(str(text))
        user.SendMessageW(user.GetDlgItem(where or self.handle, number), WM_SETTEXT, 0, c.addressof(buffer))

    def menu(self, number, line=-1):
        """Opens the menu of a control, takes this line, and returns all lines.

        "*" at the end: chosen. "- " at the beginning: not possible.
        """
        user.PostMessageW(self.handle, WM_PICK, line & (1 << 64) - 1, 0)
        self.press(number)
        with open(os.path.join(self.folder, "menu.txt"), encoding="utf-8") as file:
            return file.read().splitlines()

    def tray(self):
        """All lines of the menu of the icon next to the clock."""
        user.PostMessageW(self.handle, WM_PICK, (1 << 64) - 1, 0)
        user.PostMessageW(self.handle, WM_TRAY, 1, 0x205)
        time.sleep(0.5)
        with open(os.path.join(self.folder, "menu.txt"), encoding="utf-8") as file:
            return file.read().splitlines()

    def log(self):
        with open(os.path.join(self.folder, "log.txt"), encoding="utf-8-sig") as file:
            return file.read()

    def owner(self):
        number = w.DWORD()
        user.GetWindowThreadProcessId(w.HWND(self.handle), c.byref(number))
        return number.value

    def begins_again(self, seconds):
        """Waits until another process has the window. How long that took, None: it did not happen."""
        before, began = self.owner(), time.time()
        name = "TonewireTest" + self.name

        def other():
            handle, number = user.FindWindowW(name, None), w.DWORD()
            user.GetWindowThreadProcessId(w.HWND(handle), c.byref(number))
            return handle if handle and number.value != before else None

        handle = self.wait_for(other, seconds)
        if not handle:
            return None
        self.handle = handle
        atexit.register(self.stop, self.owner())
        return time.time() - began

    def details(self):
        return user.FindWindowW("TonewireTest" + self.name + "Details", None)

    def dialog(self):
        """The window of a question or a hint of this process."""
        found = []

        @c.WINFUNCTYPE(c.c_bool, c.c_void_p, c.c_void_p)
        def look(handle, _):
            owner, ours = w.DWORD(), w.DWORD()
            user.GetWindowThreadProcessId(w.HWND(handle), c.byref(owner))
            user.GetWindowThreadProcessId(w.HWND(self.handle), c.byref(ours))
            kind = c.create_unicode_buffer(40)
            user.GetClassNameW(w.HWND(handle), kind, 40)
            if owner.value == ours.value and kind.value == "#32770" and user.IsWindowVisible(handle):
                found.append(handle)
            return True

        user.EnumWindows(look, 0)
        return found[0] if found else None

    def answer(self, button):
        """Presses a button of the question that opens: 1 yes, 2 no."""
        user.PostMessageW(self.wait_for(self.dialog), 0x466, button, 0)
        time.sleep(0.8)

    def bars(self):
        shown = [n for n in range(BAR, BAR + 80) if user.IsWindowVisible(user.GetDlgItem(self.handle, n))]
        return [self.read(n) for n in shown]

    def saved(self):
        with open(self.ini, encoding="utf-16") as file:
            return file.read()

    def size(self):
        area = w.RECT()
        user.GetClientRect(w.HWND(self.handle), c.byref(area))
        return area.right, area.bottom

    def picture(self, handle=None):
        handle = handle or self.handle
        area, seen = w.RECT(), w.RECT()
        user.GetWindowRect(w.HWND(handle), c.byref(area))
        c.windll.dwmapi.DwmGetWindowAttribute(w.HWND(handle), 9, c.byref(seen), 16)
        width, height = area.right - area.left, area.bottom - area.top
        screen = user.GetWindowDC(w.HWND(handle))
        memory = gdi.CreateCompatibleDC(screen)
        bitmap = gdi.CreateCompatibleBitmap(screen, width, height)
        before = gdi.SelectObject(memory, bitmap)
        user.PrintWindow(handle, memory, 2)
        gdi.SelectObject(memory, before)
        head = struct.pack("<IiiHHIIiiII", 40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0)
        data = c.create_string_buffer(width * height * 4)
        gdi.GetDIBits(memory, bitmap, 0, height, data, c.c_char_p(head), 0)
        gdi.DeleteObject(bitmap)
        gdi.DeleteDC(memory)
        user.ReleaseDC(handle, screen)
        image = Image.frombuffer("RGB", (width, height), data, "raw", "BGRX", 0, 1)
        left, top = seen.left - area.left, seen.top - area.top
        return image.crop((left, top, left + seen.right - seen.left, top + seen.bottom - seen.top))

    def headphones(self, received, channel, columns=8, level=56):
        """The place of the headphones of a channel, counted from 0, as in app/ui.cpp."""
        left = 16 + (12 + columns * 21 + 24 if received else 0) + 12 + channel % columns * 21
        top = 86 + channel // columns * (56 + level + 9)
        return int((top + 22 + level + 25.5) * STEP) << 16 | int((left + 10.5) * STEP)

    def end(self):
        user.PostMessageW(self.handle, WM_COMMAND, QUIT, 0)
        try:
            return self.process.wait(10) == 0
        except subprocess.TimeoutExpired:
            return False


def pages():
    talker("239.78.221.1", 6030, 2, -14)
    talker("239.78.221.2", 6031, 4, -27)
    window = Window("pages", settings(8, [("Laptop", "239.78.221.1", 6030, 2, 1),
                                          ("Console", "239.78.221.2", 6031, 4, 3),
                                          ("Click", "239.78.221.9", 6039, 1, 7)]))
    time.sleep(2.5)
    bars = window.bars()
    check("Laptop: Sound arrives" in bars, "the bar says that sound arrives", bars)
    check("Click: no packets" in bars, "the bar says that nothing arrives", bars)

    window.press(BAR)
    details = window.details()
    check(window.read(DETAIL_LATENCY, details) == "10", "details of sending show the latency")
    window.write(DETAIL_LATENCY, 14, details)
    window.press(1, details)
    check("BufferMs=14" in window.saved(), "latency of sending is saved")

    window.press(BAR + 2)
    details = window.details()
    window.write(DETAIL_LATENCY, 1, details)
    window.press(1, details)
    check(window.read(DETAIL_LATENCY, details) == "3", "1 ms becomes the smallest possible latency")
    window.write(DETAIL_LATENCY, 30, details)
    window.press(HEAD_RECEIVING)
    check("BufferMs=30" in window.saved(), "latency of a stream is saved when the details close")

    window.press(BAR + 3)
    window.press(DETAIL_SECOND, window.details())
    check("Click" not in window.saved() and not window.details(), "a stream can be removed")

    window.press(SETTINGS)
    lines = window.menu(SIZE, 3)
    check(len(lines) == 6 and window.read(SIZE).startswith("16"), "2 to 64 channels can be chosen", lines)
    window.press(CANCEL)
    check("Channels=8" in window.saved(), "cancel changes nothing")
    check(window.end(), "ends clean")


def questions():
    streams = [("Far back", "239.78.206.9", 5949, 2, 7)]
    window = Window("questions", settings(8, streams, base="239.78.206.1"))
    time.sleep(4)

    def done():
        window.press(DONE)
        time.sleep(0.5)
        return window.dialog()

    def answer(dialog, button):
        user.PostMessageW(dialog, 0x466, button, 0)
        time.sleep(0.8)

    def on_settings():
        return bool(user.IsWindowVisible(user.GetDlgItem(window.handle, NAME)))

    window.press(SETTINGS)
    check(not done() and not on_settings(), "nothing changed: no question")
    window.press(SETTINGS)
    window.write(NAME, "Another name")
    dialog = done()
    check(dialog, "a new name interrupts the sound: question")
    answer(dialog, 2)
    kept = on_settings() and window.read(NAME) == "Another name" and "Name=Studio PC" in window.saved()
    check(kept, "no: the page stays, nothing is saved")
    answer(done(), 1)
    check("Name=Another name" in window.saved() and not on_settings(), "yes: saved")
    window.press(SETTINGS)
    window.menu(SIZE, 0)
    dialog = done()
    check(dialog, "too few channels for a stream: question")
    answer(dialog, 1)
    check("Channels=2" in window.saved() and "Far back" not in window.saved(), "yes: the stream is gone")
    check(window.end(), "ends clean")


def keys():
    window = Window("keys", settings(8, [("Laptop", "239.78.221.1", 6030, 2, 1)]))
    time.sleep(1)

    class State(c.Structure):
        _fields_ = [("size", w.DWORD), ("flags", w.DWORD), ("active", w.HWND), ("focus", w.HWND),
                    ("capture", w.HWND), ("menu", w.HWND), ("move", w.HWND), ("caret", w.HWND),
                    ("area", w.RECT)]

    def focus():
        state = State(c.sizeof(State))
        user.GetGUIThreadInfo(user.GetWindowThreadProcessId(w.HWND(window.handle), None), c.byref(state))
        return state.focus

    def key(code):
        target = focus()
        user.PostMessageW(target, 0x100, code, 1)
        user.PostMessageW(target, 0x101, code, 0xC0000001 - (1 << 32))
        time.sleep(0.25)

    way = []
    for _ in range(9):
        key(9)
        way.append(user.GetDlgCtrlID(w.HWND(focus())))
    everything = [HEAR, SETTINGS, HEAD_RECEIVING, HEAD_SENDING, BAR, BAR + 1, BAR + 2]
    check(sorted(set(way)) == everything, "Tab reaches everything", way)
    for _ in range(9):
        if user.GetDlgCtrlID(w.HWND(focus())) == BAR + 1:
            break
        key(9)
    key(32)
    check(window.details(), "Space opens the details")
    key(27)
    check(not window.details() and user.IsWindowVisible(window.handle), "Esc closes only the details")
    check(window.end(), "ends clean")


def finding():
    talking = Window("finding_a", settings(16, name="Stage", base="239.78.207.1", ptp=8993))
    window = Window("finding_b", settings(8, sending=False, base="239.78.207.9", ptp=8995))
    lines = []

    def look():
        time.sleep(1)
        lines[:] = window.menu(BAR + 1)
        return len(lines) > 2

    window.wait_for(look, 35)
    first = any(line.startswith("Stage 1–8\t8 channels") for line in lines)
    check(first, "announced streams are in the menu", lines)
    second = [number for number, line in enumerate(lines) if "Stage 9" in line]
    if second:
        window.menu(BAR + 1, second[0])
        time.sleep(2.5)
    bars = window.bars()
    arrives = any(bar.startswith("Stage 9–16: ") and "no packets" not in bar for bar in bars)
    check(arrives, "chosen, and arrives", bars)
    check(talking.end() and window.end(), "ends clean")


def hearing():
    """What the headphones of a channel would play goes into a file instead of an output of Windows."""
    talker("239.78.209.1", 6050, 2, -20)
    file = os.path.join(BUILD, "probe", "heard.f32")
    if os.path.exists(file):
        os.remove(file)
    streams = [("Laptop", "239.78.209.1", 6050, 2, 1)]
    window = Window("hearing", settings(8, streams, base="239.78.209.9"), TONEWIRE_LISTEN_FILE=file)
    time.sleep(2.5)
    place = window.headphones(True, 0)
    user.PostMessageW(window.handle, 0x201, 1, place)
    time.sleep(0.6)
    hint = window.dialog()
    check(hint, "without an output, a hint says what to do")
    if hint:
        user.PostMessageW(hint, WM_COMMAND, 1, 0)
        time.sleep(0.4)
    lines = window.menu(HEAR, 1)
    if len(lines) < 2:
        print("SKIP  this computer has no output for sound")
        return
    user.PostMessageW(window.handle, 0x201, 1, place)
    time.sleep(1.3)
    user.PostMessageW(window.handle, 0x202, 0, 0)
    time.sleep(0.4)
    sound = np.fromfile(file, np.float32).reshape(-1, 2)[:, 0].astype(float)
    at = np.flatnonzero(np.abs(sound) > 1e-6)
    pitch, level, breaks = measure(sound[at[0] + 2400:at[-1] - 2400]) if len(at) > 9600 else (0, 0, 0)
    good = abs(pitch - 440) < 1 and abs(level + 40) < 1.5 and breaks == 0
    check(good, "input 1 can be heard, 20 dB quieter, without a break", (pitch, level, breaks))
    check(window.end(), "ends clean")


def on_screen(handle):
    """What really is on the screen. For a picture, the window would draw itself again, and hide leftovers."""
    area = w.RECT()
    user.GetClientRect(w.HWND(handle), c.byref(area))
    screen = user.GetDC(handle)
    memory = gdi.CreateCompatibleDC(screen)
    bitmap = gdi.CreateCompatibleBitmap(screen, area.right, area.bottom)
    before = gdi.SelectObject(memory, bitmap)
    gdi.BitBlt(memory, 0, 0, area.right, area.bottom, screen, 0, 0, 0xCC0020)
    gdi.SelectObject(memory, before)
    head = struct.pack("<IiiHHIIiiII", 40, area.right, -area.bottom, 1, 32, 0, 0, 0, 0, 0, 0)
    data = c.create_string_buffer(area.right * area.bottom * 4)
    gdi.GetDIBits(memory, bitmap, 0, area.bottom, data, c.c_char_p(head), 0)
    gdi.DeleteObject(bitmap)
    gdi.DeleteDC(memory)
    user.ReleaseDC(handle, screen)
    return np.frombuffer(data, np.uint8).reshape(area.bottom, area.right, 4)[:, :, :3].astype(int)


def slider():
    """Nothing of the old knob may stay when the volume for listening changes."""
    window = Window("slider", settings(8, sending=False))
    if len(window.menu(HEAR, 1)) < 2:
        print("SKIP  this computer has no output for sound")
        return
    level = user.GetDlgItem(window.handle, LEVEL)
    wrong = {}

    def look(what):
        time.sleep(0.1)
        seen = on_screen(level)
        user.RedrawWindow(level, None, None, 0x105)  # all of it, now
        wrong[what] = int((np.abs(seen - on_screen(level)).max(2) > 8).sum())

    for place in (-50, -10, 0, -60, -30):
        user.SendMessageW(level, 0x405, 1, place)
        look(f"set to {place}")
    height, width = on_screen(level).shape[:2]
    x = int(width * 0.5)
    user.PostMessageW(level, 0x201, 1, height // 2 << 16 | x)
    for x in [*range(x, width - 4, 9), *range(width - 4, 4, -9)]:
        user.PostMessageW(level, 0x200, 1, height // 2 << 16 | x)
        look(f"dragged to {x}")
    user.PostMessageW(level, 0x202, 0, height // 2 << 16 | x)
    time.sleep(0.2)
    check(not any(wrong.values()), "the slider leaves nothing behind", wrong)
    lowest = user.SendMessageW(level, 0x400, 0, 0)
    check(lowest < -50 and f"Level={lowest}" in window.saved(), "its place is saved", window.saved())
    check(window.end(), "ends clean")


def windows():
    """The sound of Windows is sent, too, and never what is heard over the same output."""
    file = os.path.join(BUILD, "probe", "circle.f32")
    if os.path.exists(file):
        os.remove(file)
    window = Window("windows", settings(8, base="239.78.212.1"), TONEWIRE_LISTEN_FILE=file)
    window.press(SETTINGS)
    check(window.read(WINDOWS) == "(do not send)", "the sound of Windows is not sent unless chosen")
    lines = window.menu(WINDOWS, 1)
    window.press(DONE)
    if len(lines) < 2:
        check("Windows=" not in window.saved(), "no output: nothing to choose")
        window.end()
        print("SKIP  this computer has no output for sound")
        return
    chosen = re.search(r"Windows=(.+)\nWindowsName=(.+)", window.saved())
    check(chosen and chosen[2] == lines[1].strip("*"), "an output can be chosen", window.saved())
    check("Sound of Windows: “" + chosen[2] in window.log(), "and is in the log")

    def heard(line):
        window.menu(HEAR, line)
        user.PostMessageW(window.handle, 0x201, 1, window.headphones(False, 0))
        time.sleep(0.8)
        user.PostMessageW(window.handle, 0x202, 0, 0)
        time.sleep(0.4)
        return os.path.exists(file)

    time.sleep(3)
    check(not heard(1), "listening over the same output: refused")
    if len(lines) > 2:
        check(heard(2), "listening over another one: works")
    missing = "{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}"
    text = window.saved().replace(chosen[1], missing)
    with open(window.ini, "w", encoding="utf-16", newline="\r\n") as out:
        out.write(text)
    title = "The sound of Windows is missing"
    told = window.wait_for(lambda: title in window.read(HEAD_SENDING))
    check(told, "an output that is gone: the light says so", window.read(HEAD_SENDING))
    window.press(SETTINGS)
    check(window.read(WINDOWS) == chosen[2] + " (missing)", "the settings say so, too", window.read(WINDOWS))
    window.menu(WINDOWS, 0)
    window.press(DONE)
    check("Windows=" not in window.saved() and title not in window.read(HEAD_SENDING), "switched off again")
    check(window.end(), "ends clean")


def own_output():
    """An output of its own in Windows: only if there is a driver for it. Here another program stands in."""
    file = os.path.join(BUILD, "plug.exe")
    window = Window("own", settings(2, base="239.78.213.1"), TONEWIRE_USBIP=file)
    window.press(SETTINGS)
    lines = window.menu(WINDOWS, 1)
    window.press(DONE)
    check("Tonewire" in lines[1] and "Windows=own\n" in window.saved(), "can be chosen", lines)
    asked = os.path.join(window.folder, "plug.txt")
    check(window.wait_for(lambda: os.path.exists(asked)), "asks for the driver")
    check(window.end(), "ends clean")
    window = Window("own", settings(2, base="239.78.213.1") + "Windows=own\nWindowsName=Tonewire\n",
                    ProgramFiles="C:\\nothing")
    title = "The sound of Windows is missing"
    told = window.wait_for(lambda: title in window.read(HEAD_SENDING))
    check(told, "without the driver: the light says so", window.read(HEAD_SENDING))
    check(window.end(), "ends clean")


def network_file(name, router="a0b0c0d0e0f0", ip="10.9.8.7"):
    """The app believes it is in this network (net/gate.cpp). Without a router: a cable from PC to PC."""
    path = os.path.join(BUILD, "probe", f"network_{name}.txt")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as file:
        file.write(f"link=1 ip={ip}/24 gateway={'10.9.8.1' if router else ''} router={router}")
    return path


def networks():
    """New networks: the question, its answers, and the list of them in the settings."""
    file = network_file("networks")
    streams = [("Laptop", "239.78.229.9", 6070, 2, 1)]
    window = Window("networks", settings(8, streams, base="239.78.229.1", ptp=8960), TONEWIRE_NETWORK=file)

    def head(text, seconds=6):
        return bool(window.wait_for(lambda: text in window.read(HEAD_SENDING), seconds))

    def buttons():
        return [bool(user.IsWindowVisible(user.GetDlgItem(window.handle, n))) for n in (SEND_HERE, NOT_HERE)]

    def switch():
        return user.SendMessageW(user.GetDlgItem(window.handle, SEND), 0xF0, 0, 0) == 1

    def flip():
        user.SendMessageW(user.GetDlgItem(window.handle, SEND), 0xF5, 0, 0)

    def known():
        window.press(SETTINGS)
        window.press(MORE)

    asks, off, runs = "New network: send here?", "Off in this network", "own clock"
    check(head(asks) and buttons() == [True, True], "a new network: the question with two buttons",
          (window.read(HEAD_SENDING), buttons()))
    time.sleep(0.5)
    size = window.size()
    window.picture().save(os.path.join(window.folder, "asks.png"))
    window.press(HEAD_SENDING)
    details = window.details()
    window.picture(details).save(os.path.join(window.folder, "asks_details.png"))
    window.press(2, details)
    check("[Network" not in window.saved(), "nothing is remembered before the answer")

    window.press(SETTINGS)
    window.press(MORE)
    window.write(LATENCY, 33)
    window.press(DONE)
    check("BufferMs=33" in window.saved() and head(asks), "other settings are no answer")

    window.press(SEND_HERE)
    check(buttons() == [False, False] and head(runs, 9), "Send here: the buttons go, it sends",
          window.read(HEAD_SENDING))
    check(window.size() == size, "nothing has moved")
    saved = window.saved()
    check("[Network1]" in saved and "Send=1" in saved and "Range=10.9.8.0/24" in saved
          and "a0b0c0" not in saved, "the answer is saved, without the address of the router")

    network_file("networks", "a0b0c0d0e0f1")
    check(head(asks), "another router: asks again")
    window.press(NOT_HERE)
    check(head(off) and buttons() == [True, False] and window.read(SEND_HERE) == "Send here \u2026",
          "Not here: off, with one button to change that", (window.read(HEAD_SENDING), buttons()))
    window.picture().save(os.path.join(window.folder, "off.png"))
    check("Laptop: no packets" in window.bars(), "receiving goes on", window.bars())

    window.press(SETTINGS)
    check(not switch(), "in the settings, sending is off here")
    window.press(DONE)
    time.sleep(0.5)
    check("On=1" in window.saved() and head(off), "leaving it off changes nothing elsewhere")
    network_file("networks")
    check(head(runs, 9), "back in the first network: sends without a question", window.read(HEAD_SENDING))
    network_file("networks", "a0b0c0d0e0f1")
    head(off)
    window.press(SETTINGS)
    flip()
    window.press(DONE)
    check(head(runs, 9), "switched on in the settings: that is a yes for this network",
          window.read(HEAD_SENDING))

    network_file("networks", "")
    network_file("networks", "", "10.9.8.8")
    check(head(asks, 9), "no router: asks", window.read(HEAD_SENDING))
    window.press(NOT_HERE)
    head(off)
    known()
    check(window.read(NETWORKS) == "3 networks", "the settings count them", window.read(NETWORKS))
    window.picture().save(os.path.join(window.folder, "settings.png"))
    # The second menu opens right after the first, so tests can only choose in the first one.
    lines = window.menu(NETWORKS)
    check(len(lines) == 3 and lines[0].startswith("10.9.8.0/24, no router (here)\tdo not send, ")
          and all("\tsend, " in line for line in lines[1:]), "and list them, the last one first", lines)
    lines = window.menu(NETWORKS, 1)
    check(lines[:3] == ["Send *", "Do not send", "Forget"] and len(lines) == 3,
          "each can be changed or forgotten", lines)
    check(not switch(), "the switch stands for the network we are in")
    lines = window.menu(NETWORKS, 0)
    check(lines[:2] == ["Send", "Do not send *"] and lines[3].startswith("- Counts for all"),
          "without a router, it says what the answer counts for", lines)
    window.press(CANCEL)
    ini = window.saved()
    check(window.end(), "ends clean")

    window = Window("networks2", ini, TONEWIRE_NETWORK=file)
    check(head(off, 9), "after a restart: no question again", window.read(HEAD_SENDING))
    check(window.end(), "ends clean")

    file = network_file("networks3")
    window = Window("networks3", settings(8, sending=False, base="239.78.230.1", ptp=8964),
                    TONEWIRE_NETWORK=file)
    time.sleep(1)
    check(head("Sending is off") and buttons() == [False, False], "sending off: no question")
    window.press(BAR)
    seen = []
    window.wait_for(lambda: seen.append(window.read(HEAD_SENDING)) or runs in seen[-1], 9)
    check(runs in seen[-1] and not any(asks in t for t in seen), "Turn on sending: that is the answer",
          sorted(set(seen)))
    check(window.end(), "ends clean")


class Ears(threading.Thread):
    """Hears one stream and the announcements, as another device in the network would."""

    def __init__(self, group, port, name):
        super().__init__(daemon=True)
        self.name_, self.at, self.goodbyes, self.quit = name.encode(), [], 0, False
        self.sockets = []
        for address, number in ((group, port), ("239.255.255.255", 9875)):
            one = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            one.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            one.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
            one.bind(("127.0.0.1", number))
            member = socket.inet_aton(address) + socket.inet_aton("127.0.0.1")
            one.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, member)
            one.settimeout(0.5)
            self.sockets.append(one)
        threading.Thread(target=self.words, daemon=True).start()
        self.start()

    def run(self):
        while not self.quit:
            try:
                data = self.sockets[0].recv(4096)
                self.at.append((time.time(), struct.unpack(">I", data[4:8])[0]))
            except socket.timeout:
                pass

    def words(self):
        while not self.quit:
            try:
                data = self.sockets[1].recv(4096)
                self.goodbyes += self.name_ in data and bool(data[0] & 4)
            except socket.timeout:
                pass

    def pause(self):
        """The longest pause, and how far the time in the packets was off behind it, in ms."""
        rows = list(self.at)
        gaps = [(b[0] - a[0], ((b[1] - a[1]) % (1 << 32)) / 48000) for a, b in zip(rows, rows[1:])]
        longest = max(gaps, default=(99, 0))
        return longest[0], abs(longest[1] - longest[0]) * 1000


def freeze(window, name):
    """Stops one thread of the app, as if it was stuck."""
    kernel = c.WinDLL("kernel32")
    kernel.CreateToolhelp32Snapshot.restype = kernel.OpenThread.restype = w.HANDLE
    kernel.GetThreadDescription.argtypes = [w.HANDLE, c.POINTER(c.c_wchar_p)]
    for call in (kernel.SuspendThread, kernel.CloseHandle):
        call.argtypes = [w.HANDLE]
    kernel.Thread32First.argtypes = kernel.Thread32Next.argtypes = [w.HANDLE, c.c_void_p]
    entry = (w.DWORD * 7)(28)
    shot, frozen = kernel.CreateToolhelp32Snapshot(4, 0), 0
    more = kernel.Thread32First(shot, entry)
    while more:
        if entry[3] == window.owner():
            thread, text = kernel.OpenThread(0x0802, False, entry[2]), c.c_wchar_p()
            if thread:
                kernel.GetThreadDescription(thread, c.byref(text))
                if text.value == name:
                    frozen += kernel.SuspendThread(thread) == 0
                kernel.CloseHandle(thread)
        more = kernel.Thread32Next(shot, entry)
    kernel.CloseHandle(shot)
    return frozen == 1


def menu():
    """The menu of the icon next to the clock: about, restart, and the question in new networks."""
    window = Window("menu", settings(2, name="MenuPC", base="239.78.240.1", ptp=8980),
                    TONEWIRE_NETWORK=network_file("menu"))
    lines = window.tray()
    check(lines == ["Show window", "Ask first in new networks *", "About Tonewire", "Restart Tonewire",
                    "Quit (then no more sound comes)"], "the menu, with the question switched on", lines)

    window.press(ABOUT)
    about = window.wait_for(window.dialog)
    check(about, "About Tonewire opens")
    time.sleep(0.5)
    window.picture(about).save(os.path.join(window.folder, "about.png"))
    window.press(ABOUT)
    user.PostMessageW(about, 0x10, 0, 0)
    time.sleep(0.5)
    check(not window.dialog(), "and closes, there is only one of it")

    def head():
        return window.read(HEAD_SENDING)

    check(window.wait_for(lambda: "New network" in head()), "a new network: asks", head())
    window.press(ASK)
    window.answer(2)
    check("AskFirst=0" not in window.saved(), "switching the question off can be cancelled")
    window.press(ASK)
    asks = window.wait_for(window.dialog)
    window.picture(asks).save(os.path.join(window.folder, "stop_asking.png"))
    window.answer(1)
    check("AskFirst=0" in window.saved() and window.tray()[1] == "Ask first in new networks",
          "switched off after one question")
    check(window.wait_for(lambda: "own clock" in head()), "then it sends at once", head())
    check("[Network" not in window.saved(), "without noting an answer")
    window.press(ASK)
    check("AskFirst=1" in window.saved() and "Send=1" in window.saved() and not window.dialog(),
          "on again, without a question: where it sends is not a new network")
    time.sleep(1.5)
    check("own clock" in head(), "and the sound goes on", head())
    network_file("menu", "a0b0c0d0e0f9")
    check(window.wait_for(lambda: "New network" in head()), "the next network: asks again", head())
    log = window.log()
    window.press(ABOUT)
    check("by itself" in log and "nobody has answered yet" in log and "a0b0c0" not in log,
          "the log names version, network and reason, but no hardware address", log)
    check(window.end(), "ends clean, also with a window open")


def restart():
    """Restart Tonewire, and the watcher: a thread stands still, and it goes on by itself."""
    ears = Ears("239.78.241.1", 5920, "RestartPC")
    window = Window("restart", settings(2, name="RestartPC", base="239.78.241.1", ptp=8982))
    driver = os.path.join(BUILD, "Tonewire_asio.dll")
    start("multihost.exe", driver, "--seconds", 110, "--tones", env=window.env)

    def sends():
        return window.wait_for(lambda: "own clock" in window.read(HEAD_SENDING), 12)

    sends()
    time.sleep(3)
    ears.at.clear()
    window.press(RESTART)
    asks = window.wait_for(window.dialog)
    window.picture(asks).save(os.path.join(window.folder, "restart.png"))
    window.answer(2)
    check(not window.dialog() and "Somebody" not in window.log(), "Restart: can be cancelled")
    window.press(RESTART)
    user.PostMessageW(window.wait_for(window.dialog), 0x466, 1, 0)
    took = window.begins_again(10)
    check(took and sends() and user.IsWindowVisible(window.handle),
          "starts again, the window comes back", took)
    time.sleep(3)
    pause, off = ears.pause()
    check(pause < 4 and off < 50, f"the sound paused for {pause:.1f} s, its time goes on", (pause, off))
    check(ears.goodbyes == 0, "no stream was taken back", ears.goodbyes)

    ears.at.clear()
    check(freeze(window, "Tonewire receiving"), "the heart of the engine stands still")
    took = window.begins_again(25)
    log = window.log()
    check(took and "Stuck: the engine. Tonewire starts again (attempt 1)" in log,
          f"it starts again by itself after {took or 0:.0f} s", log)
    sends()
    time.sleep(3)
    pause, off = ears.pause()
    check(pause < 4 and off < 50, f"the sound paused for {pause:.1f} s", (pause, off))

    check(freeze(window, "Tonewire sending"), "sending stands still")
    seen = window.wait_for(lambda: "Reconnecting" in window.read(HEAD_SENDING), 12)
    check(seen, "the window says that it reconnects", window.read(HEAD_SENDING))
    window.picture().save(os.path.join(window.folder, "reconnecting.png"))
    took = window.begins_again(45)
    log = window.log()
    check(took and "Stuck: sending. Opened again (attempt 1)" in log
          and "Stuck: sending. Tonewire starts again (attempt 2)" in log,
          "first this part, then everything", log)
    check(sends(), "and sends again", window.read(HEAD_SENDING))
    check(re.search(r"starts again\. Windows 10", log), "the log says so", log)
    subprocess.run(["taskkill", "/F", "/PID", str(window.owner())], capture_output=True)
    took = window.begins_again(10)
    window.press(SHOW)  # it comes back in the background
    check(took and sends(), "after a crash: starts again, too", window.read(HEAD_SENDING))
    ears.quit = True
    check(window.end(), "ends clean")


def deaf():
    """The network adapter passes on no multicast: after one more try, the window says what helps."""
    window = Window("deaf", settings(2, [("Console", "239.78.242.1", 6090, 2, 1)], sending=False),
                    TONEWIRE_DEAF="1")
    check(window.wait_for(lambda: "No packets" in window.read(HEAD_RECEIVING)), "nothing arrives: says so")
    title = "The network adapter passes on no streams"
    seen = window.wait_for(lambda: title in window.read(HEAD_RECEIVING), 60)
    check(seen, "other things arrive: it is the adapter", window.read(HEAD_RECEIVING))
    window.press(HEAD_RECEIVING)
    window.picture(window.details()).save(os.path.join(window.folder, "deaf.png"))
    seen = window.wait_for(lambda: "passes on no multicast at all" in window.log())  # written once a second
    check(seen, "the log says so", window.log())
    talker("239.78.242.1", 6090, 2, seconds=5)
    check(window.wait_for(lambda: "Sound arrives" in window.read(HEAD_RECEIVING)), "goes on by itself")
    check(window.end(), "ends clean")


def sizes():
    area = w.RECT()
    user.SystemParametersInfoW(48, 0, c.byref(area), 0)
    for number, channels in enumerate((2, 8, 16, 64)):
        for scale in (96, 192):
            window = Window(f"sizes_{channels}_{scale}",
                            settings(channels, base=f"239.78.23{number}.1", ptp=8950 + 2 * number),
                            scale=scale)
            width, height = window.size()
            fits = width <= area.right - area.left and height <= area.bottom - area.top
            what = f"{channels} channels at {scale} dpi fit on the screen"
            check(width > 300 and fits, what, (width, height))
            check(window.end(), "ends clean")


def languages():
    for language, title in (("en", "Sending is off"), ("de", "Senden ist aus")):
        window = Window("language_" + language, settings(2, sending=False), language=language)
        time.sleep(1)
        head = window.read(HEAD_SENDING)
        check(title in head, f"speaks {language}", head)
        check(window.end(), "ends clean")


def pictures():
    folder = os.path.join(ROOT, "docs")
    os.makedirs(folder, exist_ok=True)
    many = [("Laptop 1–8", 11, 8, 1, -20), ("Laptop 9–16", 12, 8, 9, -10), ("Console", 13, 8, 17, -31),
            ("Speech", 14, 2, 25, -26), ("Click", 15, 1, 27, -6)]
    few = [("Laptop", 1, 2, 1, -9), ("Console", 2, 4, 3, -24)]
    for _, number, channels, _, level in few + many:
        talker(f"239.78.225.{number}", 6100 + number, channels, level)
    windows = []
    for number, (channels, streams, dark, name) in enumerate((
            (8, few, False, "8-channels-light"), (64, many, True, "64-channels-dark"))):
        rows = [(title, f"239.78.225.{n}", 6100 + n, count, first) for title, n, count, first, _ in streams]
        window = Window(f"picture{number}", settings(channels, rows, base=f"239.78.226.{number * 20 + 1}",
                                                     ptp=9000 + 2 * number), dark=dark)
        driver = os.path.join(BUILD, "Tonewire_asio.dll")
        start("multihost.exe", driver, "--seconds", 30, "--tones", env=window.env)
        time.sleep(5)
        window.picture().save(os.path.join(folder, name + ".png"), optimize=True)
        windows.append(window)
    window = windows[0]
    window.press(BAR + 2)
    window.picture(window.details()).save(os.path.join(folder, "details.png"), optimize=True)
    window.press(SETTINGS)
    window.press(MORE)
    window.picture().save(os.path.join(folder, "settings.png"), optimize=True)
    check(all(window.end() for window in windows), "ends clean")


CASES = [pages, questions, keys, finding, hearing, slider, windows, own_output, networks,
         menu, restart, deaf, sizes, languages]

if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    names = {case.__name__: case for case in CASES + [pictures]}
    for case in [names[name] for name in sys.argv[1:]] or CASES:
        print(case.__name__)
        case()
    print(f"{sum(results)} of {len(results)} passed")
    sys.exit(0 if results and all(results) else 1)
