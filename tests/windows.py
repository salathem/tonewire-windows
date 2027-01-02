# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 The Tonewire authors

"""Tests sending the sound of Windows. Needs a PC with a sound output; everything stays on this computer.

The test tone is played at -90 dBFS, far below what can be heard. Nothing else should play meanwhile.

    python tests/windows.py [case ...]     OUT is the build folder (build), LEVEL the level of the tone,
                                           TO part of the name of the output
    python tests/windows.py own ...        The output "Tonewire" itself: own, own_short, own_long, own_again.
                                           Only with usbip-win2, see .github/workflows/windows-output.yml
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
    return None


def appears(there, seconds=40):
    """Waits until the output is there, or gone. How long that took, None: it did not happen."""
    begin = time.time()
    while time.time() - begin < seconds:
        if bool(output()) == there:
            return time.time() - begin
        time.sleep(0.25)
    return None


def player(app, *args, log="player", hz=HZ):
    to = ["--to", os.environ["TO"]] if "TO" in os.environ else []
    return app.start(log, PLAYER, "--db", LEVEL, "--hz", hz, *to, *args)


def sending(name, num, ms=10, to=None, state="runs", seconds=90):
    app = Run(name, num, channels=0, send=num, latency=20)
    app.settings["size"] = 2
    app.settings["tx"].update(ms=ms, windows=to or OUTPUT[1])
    app.save()
    console = app.receiver(seconds)
    app.wait(console, "sound of Windows: " + state, 60)
    app.wait(console, "sending: own clock")
    return app, console


def jumps(console):
    found = re.findall(r"(\d+) jumps", text(console))
    return int(found[-1]) if found else 0


def plays(ms, num, seconds=14):
    measure(*sending(f"windows_{ms}", num, ms), seconds)


def measure(app, console, seconds, own=False):
    """One program plays all the time, a second one begins and ends again and again."""
    before = jumps(console)
    ears = Listener(app)
    # Much in its buffer, because here the program itself must not be late.
    p = player(app, "--wait", 1, "--seconds", seconds, "--buffer", 100 if own else 0)
    app.wait(p, "begins")
    time.sleep(2.2)
    began = jumps(console)
    end = time.time() + seconds - 5
    while time.time() < end:
        time.sleep(1.1)
        q = player(app, "--seconds", 0.6, log="second", hz=3000)
        q.wait(20)
    p.wait(30)
    time.sleep(0.5)
    sound, came, holes = ears.sound()
    time.sleep(1.1)
    jumped = jumps(console) - began
    gaps = run.counter(console, "gaps")
    check(own or gaps == 0, "a program that ends is no gap in sending", f"{gaps} ms")
    if not own:
        app.finish()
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
    if left[1] >= 3:
        find(app, sound[a:b, 0], text(p))
    check(holes == 0, "no packet is missing", holes)
    check(began - before <= 1 and jumped == 0, "never too late",
          f"{began - before} jumps at the start, {jumped} after")
    late, buffered = (came[loud[0]] - float(begin[1])) * 1000, int(begin[2]) / 48
    print(f"      pitch {left[2]:+.1f} ppm; from the program to the network {late:.1f} ms, "
          f"of these {buffered:.1f} ms in the buffer of the program", flush=True)


def find(app, sound, said):
    """What went wrong, and when. Two seconds of it go into fault.f32."""
    n = len(sound) // 480
    parts = (sound * np.exp(-2j * np.pi * HZ * np.arange(len(sound)) / 48000))[:n * 480].reshape(-1, 480)
    steps = np.degrees(np.angle(np.sum(parts[1:], 1) * np.conj(np.sum(parts[:-1], 1))))
    at = np.nonzero(np.abs(steps) > 3)[0]
    quiet = np.convolve(np.abs(sound) < 1e-7, np.ones(24), "valid") == 24
    what = [f"{i / 100:.2f} s {steps[i]:+.1f}" for i in at[:10]]
    print(f"      degrees: {what}, {int(np.sum(quiet))} samples of silence; the program {said.splitlines()[-1]}",
          flush=True)
    if len(at):
        sound[max(0, at[0] * 480 - 24000):at[0] * 480 + 72000].astype(np.float32).tofile(
            os.path.join(app.dir, "fault.f32"))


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
    time.sleep(1.1)
    gaps = run.counter(console, "gaps")
    check(gaps == 0, "making room for another program is no gap in sending", f"{gaps} ms")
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
    missing = "{0.0.0.00000000}.{00000000-0000-0000-0000-000000000000}"
    app, console = sending("windows_gone", 205, to=missing, state="gone")
    app.settings["tx"]["windows"] = OUTPUT[1]
    app.save()
    app.wait(console, "sound of Windows: runs", 10)
    app.settings["tx"]["windows"] = ""
    app.save()
    app.wait(console, "sound of Windows: off", 10)
    app.finish()
    check(True, "gone, there again, switched off")


def own(name, num, ms, seconds):
    """Programs play into "Tonewire", chosen like any other output. It is there as long as the app runs."""
    check(appears(False, 20) is not None, "not there before")
    app, console = sending(name, num, ms, to="own", seconds=seconds + 60)
    took = appears(True)
    check(took is not None, "Windows shows the output", output() and f"{output()[0]}, after {took:.1f} s")
    time.sleep(1)
    measure(app, console, seconds, own=True)
    app.finish()
    check(appears(False, 20) is not None, "gone when the app ends")


def own_again():
    """Off and on in the settings, and a program that is playing meanwhile."""
    app, console = sending("own_again", 224, to="own")
    check(appears(True) is not None, "there")
    time.sleep(1)
    player(app, "--seconds", 30)
    time.sleep(2)
    app.settings["tx"]["windows"] = ""
    app.save()
    check(appears(False) is not None, "switched off while a program plays: gone")
    app.settings["tx"]["windows"] = "own"
    app.save()
    check(appears(True) is not None, "switched on: there again")
    time.sleep(1)
    measure(app, console, 8, own=True)
    for p in app.processes:
        p.kill()
    check(appears(False, 20) is not None, "the app is killed: gone")


def hold():
    """Only offers the output, until it is killed."""
    sending("hold", 225, to="own", seconds=900)
    time.sleep(600)


PLAYER = os.path.join(run.BUILD, "player.exe")
CASES = dict(short=lambda: plays(3, 201), usual=lambda: plays(10, 202), first=first, gone=gone)
OWN = dict(own=lambda: own("own", 221, 10, 14), own_short=lambda: own("own_short", 222, 3, 14),
           own_long=lambda: own("own_long", 223, 5, 180), own_again=own_again, hold=hold)

if __name__ == "__main__":
    names = sys.argv[1:] or list(CASES)
    if names[0] in OWN:
        os.environ["TO"] = "(Tonewire)"
    elif OUTPUT := output():
        print("sound output:", OUTPUT[0], flush=True)
    else:
        sys.exit("There is no such sound output.")
    for name in names:
        print(name, flush=True)
        (CASES | OWN)[name]()
    print(f"{results.count(True)} passed, {results.count(False)} failed")
    sys.exit(0 if results and all(results) else 1)
