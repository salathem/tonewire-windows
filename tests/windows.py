# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 The Tonewire authors

"""Tests sending the sound of Windows. Needs a PC with a sound output; everything stays on this computer.

The test tone is played at -90 dBFS, far below what can be heard. Nothing else should play meanwhile.

    python tests/windows.py [case ...]     OUT is the build folder (build), LEVEL the level of the tone,
                                           TO part of the name of the output
"""
import os
import re
import select
import subprocess
import sys
import threading
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import run
from run import Run, join_socket, text

LEVEL = float(os.environ.get("LEVEL", "-90"))
HZ = 997
results = []


def check(good, what, seen=""):
    results.append(bool(good))
    print(f"{'PASS' if good else 'FAIL'}  {what}" + (f"   {seen}" if seen != "" else ""), flush=True)


class Listener(threading.Thread):
    """Takes the first stream apart: samples by their timestamp, and when each packet came."""

    def __init__(self, app, channels=2):
        super().__init__(daemon=True)
        self.socket = join_socket(app.settings["tx"]["g"], app.settings["tx"]["p"])
        self.channels, self.going = channels, True
        self.packets, self.came = {}, {}
        self.start()

    def run(self):
        while self.going:
            if not select.select([self.socket], [], [], 0.2)[0]:
                continue
            data = self.socket.recv(2048)
            now = time.perf_counter()
            stamp = int.from_bytes(data[4:8], "big")
            self.packets[stamp] = data[12:]
            self.came[stamp] = now

    def sound(self):
        """Samples as -1..1, one column per channel, and the time at which the packet of each row came."""
        self.going = False
        self.join()
        stamps = sorted(self.packets)
        raw = np.frombuffer(b"".join(self.packets[s] for s in stamps), np.uint8).reshape(-1, 3)
        raw = raw.astype(np.int32)
        value = (raw[:, 0] << 24 | raw[:, 1] << 16 | raw[:, 2] << 8) >> 8
        holes = int(np.sum(np.diff(np.array(stamps)) != 48))
        came = np.repeat([self.came[s] for s in stamps], 48)
        return value.reshape(-1, self.channels) / 8388608, came, holes


def tone(sound, hz):
    """Level (dBFS), largest jump of the phase within 10 ms (degrees), how far the pitch is off (ppm)."""
    wave = np.exp(-2j * np.pi * hz * np.arange(len(sound)) / 48000)
    window = np.hanning(480)
    parts = (sound * wave)[:len(sound) // 480 * 480].reshape(-1, 480) @ window * 2 / np.sum(window)
    phase = np.unwrap(np.angle(parts))
    jump = np.degrees(np.max(np.abs(np.diff(phase) - np.median(np.diff(phase)))))
    drift = np.median(np.diff(phase)) / (2 * np.pi) / 0.01 / hz * 1e6
    return 20 * np.log10(np.median(np.abs(parts)) + 1e-12), jump, drift


def output():
    """Name and id of the output for the tests: the usual one of Windows, or the one named in TO."""
    found = subprocess.run([PLAYER, "--list"], capture_output=True).stdout.decode("cp850", "replace")
    for line in found.splitlines():
        way, name = line.split(": ", 1)
        name, number = name.split("\t")
        if way == "usual" if "TO" not in os.environ else way == "output" and os.environ["TO"] in name:
            return name, number
    sys.exit("There is no such sound output.")


def player(app, *args, log="player", hz=HZ):
    to = ["--to", os.environ["TO"]] if "TO" in os.environ else []
    return app.start(log, PLAYER, "--db", LEVEL, "--hz", hz, *to, *args)


def sending(name, num, ms=10, to=None):
    app = Run(name, num, channels=0, send=num, latency=20)
    app.settings["size"] = 2
    app.settings["tx"].update(ms=ms, windows=to or OUTPUT[1])
    app.save()
    console = app.receiver(90)
    app.wait(console, "sound of Windows: " + ("gone" if to else "runs"))
    app.wait(console, "sending: own clock")
    return app, console


def jumps(console):
    return int(re.findall(r"(\d+) jumps", text(console))[-1])


def plays(ms, num, seconds=14):
    """One program plays all the time, a second one begins and ends again and again."""
    app, console = sending(f"windows_{ms}", num, ms)
    ears = Listener(app)
    p = player(app, "--wait", 1, "--seconds", seconds)
    app.wait(p, "begins")
    while p.poll() is None:
        time.sleep(1.1)
        q = player(app, "--seconds", 0.6, log="second", hz=3000)
        q.wait(20)
    time.sleep(0.5)
    app.finish()
    sound, came, holes = ears.sound()
    begin = re.search(r"begins ([\d.]+) padding (\d+)", text(p))
    loud = np.nonzero(np.abs(sound[:, 0]) > 10 ** (LEVEL / 20) / 2)[0]
    check(len(loud) and begin, "the sound arrives")
    if not len(loud) or not begin:
        return
    a, b = loud[0] + 4800, loud[0] + int((seconds - 0.1) * 48000)
    left, right = tone(sound[a:b, 0], HZ), tone(sound[a:b, 1], 2 * HZ)
    check(abs(left[0] - LEVEL) < 0.3 and abs(right[0] - LEVEL) < 0.3, "level, left and right",
          f"{left[0]:.2f} and {right[0]:.2f} dBFS")
    check(left[1] < 3, "nothing is missing or twice", f"largest jump of the phase {left[1]:.2f} degrees")
    check(holes == 0, "no packet is missing", holes)
    check(jumps(console) == 0, "never too late", f"{jumps(console)} jumps")
    late, buffered = (came[loud[0]] - float(begin[1])) * 1000, int(begin[2]) / 48
    print(f"      pitch {left[2]:+.1f} ppm; from the program to the network {late:.1f} ms, "
          f"of these {buffered:.1f} ms in the buffer of the program", flush=True)


def first():
    """A program that plays into the card goes before Windows, and Windows comes back after it."""
    app, console = sending("windows_first", 204)
    ears = Listener(app)
    p = player(app, "--seconds", 16)
    app.wait(p, "begins")
    time.sleep(3)
    app.host(6, "--out-sine").wait(30)
    time.sleep(4)
    p.wait(30)
    app.finish()
    sound, came, holes = ears.sound()
    parts = np.array_split(sound[:, 0], len(sound) // 9600)
    level = [tone(x, HZ)[0] for x in parts]
    other = [20 * np.log10(np.max(np.abs(x)) + 1e-12) for x in parts]
    who = "".join("." if o < LEVEL - 20 else "w" if abs(x - LEVEL) < 1 and o < LEVEL + 3 else "c"
                  for x, o in zip(level, other))
    good = re.fullmatch(r"\.*.?w{8,}.{0,2}c{20,}.{0,12}w{10,}.?\.*", who)
    check(good, "the card first, then Windows again", who)
    check(holes == 0, "no packet is missing", holes)


def gone():
    """The output is not there. Chosen again, it goes on at once."""
    app, console = sending("windows_gone", 205, to="{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}")
    app.settings["tx"]["windows"] = OUTPUT[1]
    app.save()
    app.wait(console, "sound of Windows: runs", 10)
    app.settings["tx"]["windows"] = ""
    app.save()
    app.wait(console, "sound of Windows: off", 10)
    app.finish()
    check(True, "gone, there again, switched off")


PLAYER = os.path.join(run.BUILD, "player.exe")
CASES = dict(short=lambda: plays(3, 201), usual=lambda: plays(10, 202), first=first, gone=gone)

if __name__ == "__main__":
    OUTPUT = output()
    print("sound output:", OUTPUT[0], flush=True)
    for name in sys.argv[1:] or CASES:
        print(name, flush=True)
        CASES[name]()
    print(f"{results.count(True)} passed, {results.count(False)} failed")
    sys.exit(0 if results and all(results) else 1)
