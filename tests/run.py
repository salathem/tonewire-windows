# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 The Tonewire authors

"""Tests the receiver and the ASIO driver against faults, all on this computer (127.0.0.1).

Every case has its own group, port and shared memory, so cases can run at the same time.

    python tests/run.py [case ...]   the named cases, or all; PARALLEL sets how many at once (10)
    python tests/run.py --all        everything, the timing-sensitive cases last and 2 at a time
    python tests/run.py --list       the case names

LATENCY sets the default latency in ms (20), OUT the build folder (build).
One line per case; logs are in <OUT>/runs/<case>/.
"""
import ctypes
import os
import re
import select
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from channels import measure

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, os.environ.get("OUT", "build"))
CLSID = "{C5E2A0D4-93B1-4E57-8F26-7D0E61B4A9F3}"
# These need processor time or a quiet computer, so --all runs them apart.
SENSITIVE = ["card_16x16", "card_32x32", "card_64x64", "streams_32", "latency_3ms", "latency_send_3ms"]
STREAM_LINE = r"stream \d: good (\d+), breaks (\d+)"


class Run:
    """One app setup: settings file, shared memory and the processes started in it."""

    def __init__(self, name, num, channels=2, send=None, listen=None, latency=None):
        # send: number of the send address. listen: receive what the run with that number sends.
        self.dir = os.path.join(BUILD, "runs", name)
        shutil.rmtree(self.dir, ignore_errors=True)
        os.makedirs(self.dir)
        self.group = f"239.77.1.{num}"
        self.port = 5200 + 2 * num
        self.channels = channels
        if listen:
            self.group = f"239.77.2.{listen}"
            self.port = 5600 + 2 * listen
        self.ptp = 5700 + 2 * num
        streams = []
        if channels:
            streams = [dict(g=self.group, p=self.port, k=channels, f=1)]
        self.settings = dict(size=max(2, channels),
                             latency=latency or int(os.environ.get("LATENCY", "20")),
                             rx=streams,
                             tx=None)
        if send:
            self.settings["tx"] = dict(g=f"239.77.2.{send}", p=5600 + 2 * send, ptp=5700 + 2 * send)
        self.save()
        self.dll = os.path.join(BUILD, "Tonewire_asio.dll")
        self.env = dict(os.environ, TONEWIRE_NAME=f"test_{name}_{os.getpid()}", TONEWIRE_DIR=self.dir)
        self.processes = []

    def save(self):
        """Writes Tonewire.ini. rx entries: g group, p port, k channels, f first input."""
        cfg = self.settings
        lines = ["[Interface]", "Ready=1", f"Name={cfg.get('name', 'Test')}", f"Channels={cfg['size']}",
                 f"Adapter={cfg.get('adapter', '127.0.0.1')}", f"BufferMs={cfg['latency']}"]
        for i, s in enumerate(cfg["rx"], 1):
            lines += [f"[Receive{i}]", f"Name={s.get('name', f'S{i}')}", f"Group={s['g']}", f"Port={s['p']}",
                      f"Channels={s['k']}", f"First={s['f']}", f"Format={s.get('format', 'L24')}"]
            if "pt" in s:
                lines.append(f"Payload={s['pt']}")
            if "ms" in s:
                lines.append(f"BufferMs={s['ms']}")
        x = cfg["tx"]
        if x:
            last = ""
            if x.get("resume", 1):
                place = "#%d" % x["id"] if "id" in x else ""
                last = "%s:%d@/127.0.0.1%s %d" % (x["g"], x["p"], place, max(1, cfg["size"] // 8))
            lines += ["[Send]", "On=1", f"Address={x['g']}", f"Port={x['p']}", f"LastUsed={last}",
                      f"PtpPort={x['ptp']}", f"CheckSeconds={x.get('check', 3)}",
                      f"AskFirst={x.get('ask', 1)}"]
            if "windows" in x:
                lines.append(f"Windows={x['windows']}")
            if "session" in x:
                lines.append(f"Session={x['session']}")
            if "ms" in x:
                lines.append(f"BufferMs={x['ms']}")
        for i, (key, (area, router, on)) in enumerate(cfg.get("nets", {}).items(), 1):
            lines += [f"[Network{i}]", f"Id={key}", f"Range={area}", f"Router={router}", f"Send={on}"]
        new = os.path.join(self.dir, "new.ini")
        with open(new, "w") as f:
            f.write("\n".join(lines) + "\n")
        # Replaced in one step, so the app never reads half a file.
        os.replace(new, os.path.join(self.dir, "Tonewire.ini"))

    def start(self, log, *args):
        f = open(os.path.join(self.dir, log + ".txt"), "w")
        p = subprocess.Popen([str(x) for x in args], stdout=f, stderr=f, env=self.env, cwd=self.dir)
        p.log = f.name
        self.processes.append(p)
        return p

    def source(self, *args, log="source", channels=None):
        exe = os.path.join(BUILD, "source.exe")
        return self.start(log, exe, "--iface", "127.0.0.1", "--group", self.group, "--port", self.port,
                          "--channels", channels or self.channels, *args)

    def console(self, seconds, log="receiver"):
        exe = os.path.join(BUILD, "tonewire_console.exe")
        return self.start(log, exe, "--seconds", seconds, "--every", 1)

    def receiver(self, seconds, log="receiver"):
        # The spare minute is never used: finish() ends the receiver.
        return self.console(seconds + 60, log)

    def host(self, seconds, *args, log="host"):
        return self.start(log, os.path.join(BUILD, "host.exe"), self.dll, CLSID, "--seconds", seconds,
                          "--pattern", *args)

    def multi(self, seconds, *args, log="multi"):
        return self.start(log, os.path.join(BUILD, "multihost.exe"), self.dll, "--seconds", seconds, *args)

    def wait(self, p, what=":", at_most=20):
        """Until the process reports `what`. Fixed pauses fail on a busy computer."""
        t = time.time()
        while what not in text(p):
            if time.time() - t > at_most:
                raise TimeoutError(f"'{what}' did not appear")
            time.sleep(0.1)

    def finish(self):
        # Receivers last, so they have counted everything.
        for p in self.processes:
            if not os.path.basename(p.log).startswith("receiver"):
                p.wait(120)
        time.sleep(1.5)
        for p in self.processes:
            p.terminate()
            p.wait(10)


def text(p):
    with open(p.log, encoding="cp850", errors="replace") as f:
        return f.read()


def results(host):
    """What host.exe measured."""
    t = text(host)
    m = re.search(r"Pattern: (\d+) samples bit-exact in a row, (\d+) gaps with (\d+) samples, "
                  r"(\d+) times wrong position", t)
    r = re.search(r"rate against PC clock ([\d.]+) Hz, interval ([\d.]+) to ([\d.]+)", t)
    if not (m and r):
        return dict(good=0, gaps=-1, gap_samples=-1, wrong=-1, rate=0, max=0)
    res = dict(zip(("good", "gaps", "gap_samples", "wrong"), map(int, m.groups())))
    res.update(rate=float(r[1]), max=float(r[3]))
    return res


def counter(p, name):
    """The last value of a counter in the receiver's lines, -1 if there is none."""
    m = re.findall(name + r" (\d+)", text(p))
    return int(m[-1]) if m else -1


def states(p):
    """The states of stream 1, one for each change."""
    lines = [res for res in text(p).splitlines() if re.match(r"\[[\d.]+ s\] \S+ #1 ", res)]
    found = [re.sub(r"^\[[\d.]+ s\] \S+ #1 ", "", res).split(" |")[0].strip() for res in lines]
    return [res for res in found if not res.startswith(("Starting", "App"))]


def console_ppm(p, back=2):
    return re.findall(r"clock ([+-][\d.]+)", text(p))[-back]


def number(p, pattern):
    return float(re.search(pattern, text(p))[1])


def udp():
    return socket.socket(socket.AF_INET, socket.SOCK_DGRAM)


def sender_socket():
    """Sends to multicast groups without leaving this computer."""
    s = udp()
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton("127.0.0.1"))
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 0)
    return s


def join_socket(group, port):
    s = udp()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port))
    s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                 socket.inet_aton(group) + socket.inet_aton("127.0.0.1"))
    return s


# ---------------------------------------------------------------- Receiving

def normal(n, num, pt, buffer, *extra, seconds=20):
    app = Run(n, num)
    rx = app.receiver(seconds + 6)
    app.wait(rx)
    app.source("--pt", pt, "--pattern", "--seconds", seconds + 4)
    app.wait(rx, "Playing")
    host = app.host(seconds, "--buffer", buffer, *extra)
    app.finish()
    res = results(host)
    ok = (res["gaps"] == 0 and res["wrong"] == 0 and res["good"] > (seconds - 0.5) * 48000
          and counter(rx, "lost") == 0)
    return ok, res


def drift(n, num, ppm):
    app = Run(n, num)
    rx = app.receiver(66)
    app.wait(rx)
    app.source("--ppm", ppm, "--pattern", "--seconds", 64)
    app.wait(rx, "Playing")
    host = app.host(58)
    app.finish()
    res = results(host)
    res["console_ppm"] = console_ppm(rx)
    return res["gaps"] == 0 and res["wrong"] == 0 and abs(float(res["console_ppm"]) - ppm) < 15, res


def loss(n, num):
    app = Run(n, num)
    rx = app.receiver(26)
    app.wait(rx)
    s = app.source("--loss", 1, "--reorder", 1, "--pattern", "--seconds", 24)
    app.wait(rx, "Playing")
    host = app.host(20)
    app.finish()
    res = results(host)
    dropped = int(re.search(r"(\d+) dropped on purpose", text(s))[1])
    res.update(dropped=dropped, lost=counter(rx, "lost"))
    ok = (res["wrong"] == 0 and res["gaps"] > 0 and abs(res["lost"] - dropped) <= 2
          and res["gap_samples"] <= dropped * 48 * 3)
    return ok, res


def pause(n, num, *extra, duration=6):
    app = Run(n, num)
    rx = app.receiver(34)
    app.wait(rx)
    app.source("--pattern", "--seconds", 32, "--pause", f"8:{duration}", *extra)
    app.wait(rx, "Playing")
    host = app.host(26)
    app.finish()
    res = results(host)
    found = states(rx)
    res["states"] = found[found.index("Playing"):]
    res["dropouts"] = counter(rx, "dropouts")
    if duration < 1:
        ok = (res["wrong"] <= 1 and res["good"] > 24 * 48000
              and res["states"][:2] in (["Playing"], ["Playing", "No packets"]))
        return ok, res
    restart = "--restart" in extra
    ok = (res["states"][:3] == ["Playing", "No packets", "Playing"] and res["dropouts"] == 1
          and res["wrong"] <= (1 if restart else 0) and abs(res["rate"] - 48000) < 5
          and res["good"] > (26 - duration - 1.5) * 48000)
    return ok, res


def wrap(n, num):
    """The 32-bit timestamp starts at 0 again after 24.8 hours; here after 10 s."""
    app = Run(n, num)
    rx = app.receiver(26)
    app.wait(rx)
    app.source("--pattern", "--seconds", 24, "--timestamp", 2**32 - 480000 - 17)
    app.wait(rx, "Playing")
    host = app.host(20)
    app.finish()
    res = results(host)
    res["streams"] = counter(rx, "starts")
    ok = res["gaps"] == 0 and res["wrong"] == 0 and res["good"] > 19.5 * 48000 and res["streams"] == 1
    return ok, res


def stall(n, num, duration, gaps):
    app = Run(n, num)
    rx = app.receiver(26)
    app.wait(rx)
    app.source("--pattern", "--seconds", 24, "--stall", f"8:{duration}")
    app.wait(rx, "Playing")
    host = app.host(20)
    app.finish()
    res = results(host)
    res["late"] = counter(rx, "late")
    return res["wrong"] == 0 and res["gaps"] <= gaps, res


def congestion(n, num, option, value, gaps, at_most, streams=1, seconds=20):
    """For a while everything arrives too late (seen on a real cable). Latency as shipped."""
    app = Run(n, num, latency=100)
    rx = app.receiver(seconds + 6)
    app.wait(rx)
    app.source("--pattern", "--seconds", seconds + 4, option, value)
    app.wait(rx, "Playing")
    host = app.host(seconds)
    app.finish()
    res = results(host)
    res.update(streams=counter(rx, "starts"), late=counter(rx, "late"), console_ppm=console_ppm(rx))
    ok = (res["wrong"] <= streams - 1 and 0 <= res["gaps"] <= gaps
          and res["good"] > (seconds - 0.5 - at_most) * 48000 and res["streams"] <= streams
          and abs(float(res["console_ppm"])) < 20)
    return ok, res


def wrong_format(n, num):
    app = Run(n, num)
    rx = app.receiver(10)
    app.wait(rx)
    app.source("--seconds", 8, channels=1)
    app.host(6)
    app.finish()
    found = states(rx)
    return "Wrong format" in found and "Playing" not in found, dict(states=found)


def silence(n, num):
    app = Run(n, num)
    rx = app.receiver(12)
    app.wait(rx)
    app.source("--silence", "--seconds", 10)
    app.finish()
    found = states(rx)
    return "Silent" in found and "Playing" not in found, dict(states=found)


def receiver_crash(n, num):
    app = Run(n, num)
    rx = app.receiver(40)
    app.wait(rx)
    app.source("--pattern", "--seconds", 30)
    app.wait(rx, "Playing")
    host = app.host(24)
    time.sleep(8)
    rx.kill()
    time.sleep(3)
    rx2 = app.receiver(16, "receiver2")
    app.finish()
    res = results(host)
    res["states2"] = states(rx2)
    return res["good"] > 18 * 48000 and res["wrong"] <= 1 and abs(res["rate"] - 48000) < 5, res


def reverse_start(n, num):
    """The audio program first, then the receiver, then the console."""
    app = Run(n, num)
    host = app.host(24)
    time.sleep(3)
    app.receiver(24)
    time.sleep(5)
    app.source("--pattern", "--seconds", 18)
    app.finish()
    res = results(host)
    return res["gaps"] == 0 and res["wrong"] == 0 and res["good"] > 14 * 48000, res


def two_clients(n, num):
    app = Run(n, num)
    rx = app.receiver(26)
    app.wait(rx)
    app.source("--pattern", "--seconds", 24)
    app.wait(rx, "Playing")
    host = app.host(18)
    host2 = app.host(18, "--buffer", 128, log="host2")
    app.finish()
    a, b = results(host), results(host2)
    ok = all(res["gaps"] == 0 and res["wrong"] == 0 and res["good"] > 17 * 48000 for res in (a, b))
    return ok, dict(a=a, b=b)


def foreign(n, num):
    """A second sender on the same address must not disturb."""
    app = Run(n, num)
    rx = app.receiver(26)
    app.wait(rx)
    app.source("--pattern", "--seconds", 24)
    app.wait(rx, "Playing")
    host = app.host(20)
    time.sleep(3)
    app.source("--seconds", 8, "--seed", 77, log="source2")
    app.finish()
    res = results(host)
    res["foreign"] = counter(rx, "foreign")
    return res["gaps"] == 0 and res["wrong"] == 0 and res["foreign"] > 7000, res


class Switcher(threading.Thread):
    """Sends a stream whose format changes, as when someone reconfigures the console.

    parts: (seconds, channels, samples per packet, packets per second, level
    [, jump of the sequence number at the start]). The SSRC stays; sequence number and time run on.
    """

    def __init__(self, app, parts, step=1):
        super().__init__(daemon=True)
        self.app, self.parts, self.step = app, parts, step
        self.start()

    def run(self):
        s = sender_socket()
        seq, ts, t0 = 1, 1000, time.perf_counter()
        for seconds, channels, frames, rate, level, *jump in self.parts:
            seq += jump[0] if jump else 0
            payload = int(level * 8388607).to_bytes(3, "big", signed=True) * (channels * frames)
            n = 0
            while n < seconds * rate:
                while n < min(seconds * rate, (time.perf_counter() - t0) * rate):
                    head = struct.pack("!BBHII", 0x80, 99, seq & 65535, ts & 0xFFFFFFFF, 7)
                    s.sendto(head + payload, (self.app.group, self.app.port))
                    seq += self.step
                    ts += frames
                    n += 1
                time.sleep(0.001)
            t0 += seconds


def reformat(n, num, channels, frames, rate, good_first=True):
    """Other formats have 288 bytes too. The wrong sound is louder and must never come out."""
    app = Run(n, num, latency=200)
    rx = app.receiver(24)
    app.wait(rx)
    parts = [(6, 2, 48, 1000, 0.1)] if good_first else []
    parts += [(6, channels, frames, rate, 0.9), (6, 2, 48, 1000, 0.1, -14000)]
    a = Switcher(app, parts)
    host = app.host(17, "--wav", "audio.wav")
    a.join()
    app.finish()
    found = states(rx)
    wav = os.path.join(app.dir, "audio.wav")
    with open(wav, "rb") as f:
        b = np.frombuffer(f.read()[44:], np.uint8).reshape(-1, 6)
    loud = float((np.abs(b[:, 2].astype(np.int8).astype(int)) > 40).sum()) / 48000
    os.remove(wav)
    res = dict(states=found,
             peak=number(host, r"Peak: left (-?[\d.]+)"),
             silent=int(re.search(r"silent samples: (\d+)", text(host))[1]) / 48000,
             wrong_audible_s=loud)
    # At 96 kHz (rate 2000) the packets look almost right, so a little of it may be heard.
    looks_right = rate == 2000
    ok = (res["silent"] < 7.5 + (0 if good_first else 6)
          and (loud == 0 or looks_right and loud < 1.5)
          and "Wrong format" in found
          and found[-2 if found[-1] == "No packets" else -1] == "Playing"
          and (res["peak"] < -19 or looks_right)
          and res["silent"] > (4 if looks_right else 5))
    return ok, res


def sequence(n, num, step):
    """The sound must come even if the console counts the sequence number wrongly or not at all."""
    app = Run(n, num, latency=200)
    rx = app.receiver(14)
    app.wait(rx)
    a = Switcher(app, [(10, 2, 48, 1000, 0.1)], step)
    app.host(8)
    a.join()
    app.finish()
    found = states(rx)
    ok = found[0] == "Playing" and counter(rx, "lost") == 0 and "Wrong format" not in found
    return ok, dict(states=found, packets=counter(rx, "packets"))


def congestion_smooth(n, num, ms):
    """3 s far too late, then all at once: the sine must not jump anywhere.

    Per sample: 440 Hz alone steps 5.8 % of the peak, crossfades add 2.1 %.
    """
    app = Run(n, num, latency=200)
    rx = app.receiver(24)
    app.wait(rx)
    app.source("--seconds", 22, "--delay", f"8:3:{ms}")
    app.wait(rx, "Playing")
    host = app.host(18, "--max-step")
    app.finish()
    s = number(host, r"largest step: ([\d.]+)")
    return 5 < s < 10, dict(step=s, streams=counter(rx, "starts"), revived=counter(rx, "revived"))


def congestion_trickle(n, num):
    """After the congestion the rest trickles in. That is not 96 kHz."""
    app = Run(n, num, latency=200)
    rx = app.receiver(24)
    app.wait(rx)
    app.source("--pattern", "--seconds", 22, "--trickle", "8:1:1.7")
    app.wait(rx, "Playing")
    host = app.host(18)
    app.finish()
    res = results(host)
    res["states"] = states(rx)
    return "Wrong format" not in res["states"] and res["good"] > 15 * 48000, res


def timestamp_stuck(n, num):
    """Right size but the timestamp stands still: a wrong format, not 'No packets'."""
    app = Run(n, num)
    rx = app.receiver(8)
    app.wait(rx)
    sock = sender_socket()
    for i in range(1500):
        sock.sendto(struct.pack("!BBHII", 0x80, 99, i, 4800, 77) + bytes(288), (app.group, app.port))
        time.sleep(0.002)
    app.finish()
    found = states(rx)
    return "Wrong format" in found and counter(rx, "packets") == 0, dict(states=found)


def port_busy(n, num):
    app = Run(n, num)
    s = udp()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
    s.bind(("127.0.0.1", app.port))
    rx = app.receiver(16)
    app.wait(rx, "net port busy")
    s.close()
    app.source("--seconds", 6)
    app.wait(rx, "Playing")
    app.finish()
    t = text(rx)
    return "net port busy 100" in t, dict(states=states(rx), hint=re.findall(r"net \S+ \S+ \d+", t)[:1])


def no_querier(n, num):
    """A switch without an IGMP querier forgets us 6 s after each join."""
    app = Run(n, num, latency=200)
    rx = app.receiver(30)
    app.wait(rx)
    app.source("--pattern", "--seconds", 28, "--querier", 6)
    app.wait(rx, "Playing")
    host = app.host(24)
    app.finish()
    res = results(host)
    res.update(revived=counter(rx, "revived"), ms_per_gap=res["gap_samples"] / 48 / max(1, res["gaps"]))
    return res["revived"] >= 3 and res["wrong"] == 0 and 0 < res["ms_per_gap"] < 600, res


def hang(n, num, kind):
    """The audio program is stuck in the callback while it stops. kind: see host.cpp, --hang."""
    app = Run(n, num)
    rx = app.receiver(20)
    app.wait(rx)
    host = app.host(5, "--hang", kind)
    app.finish()
    t = text(host).splitlines()[-1]
    r = re.search(r"restarted: (-?\d+), ([\d.]+)", t)
    if kind == 3:
        ok = r and r[1] == "0" and abs(float(r[2]) - 93.75) < 5
    else:
        ok = "then 0 calls, survived" in t
    return ok, dict(last_line=t, code=host.returncode)


def latency_change(n, num, buffer):
    app = Run(n, num, latency=200)
    rx = app.receiver(20)
    app.wait(rx)
    app.source("--constant", "--seconds", 18, "--latency", "8:300")
    app.wait(rx, "Playing")
    host = app.host(14, "--buffer", buffer, "--max-step")
    app.finish()
    m = number(host, r"interval [\d.]+ to ([\d.]+) ms")
    s = number(host, r"largest step: ([\d.]+)")
    return m < 2 * buffer / 48 + 15 and s < 2.3, dict(interval=m, step=s)


def thread_freeze(n, num):
    """The audio thread stands still for 250 ms."""
    app = Run(n, num)
    rx = app.receiver(16)
    app.wait(rx)
    app.source("--constant", "--seconds", 14)
    app.wait(rx, "Playing")
    host = app.host(10, "--freeze", "5:250", "--max-step")
    app.finish()
    s = number(host, r"largest step: ([\d.]+)")
    return 0 < s < 2.3, dict(step=s)


def clock_broken(n, num):
    """The receiver dies while writing the clock; the audio program stays open."""
    app = Run(n, num)
    rx = app.receiver(40)
    app.wait(rx)
    app.source("--pattern", "--seconds", 30)
    app.wait(rx, "Playing")
    host = app.host(24)
    time.sleep(6)
    rx.kill()
    app.source("--break-clock", log="clock")
    time.sleep(3)
    app.receiver(18, "receiver2")
    app.finish()
    res = results(host)
    return res["good"] > 16 * 48000 and res["wrong"] <= 1, res


def congestion_loss(n, num):
    """3 s 450 ms too late plus 2 % loss: old and new sound must not mix."""
    app = Run(n, num, latency=200)
    rx = app.receiver(26)
    app.wait(rx)
    app.source("--pattern", "--seconds", 24, "--delay", "8:3:450", "--loss", 2)
    app.wait(rx, "Playing")
    host = app.host(20)
    app.finish()
    res = results(host)
    res["streams"] = counter(rx, "starts")
    return res["wrong"] <= res["streams"] - 1, res


# ---------------------------------------------------------------- Sending: A sends from the driver, B listens

class Stamps(threading.Thread):
    """Compares the timestamps of two streams: out minus in, in samples."""

    def __init__(self, stream_in, stream_out, seconds):
        super().__init__()
        self.seconds = seconds
        self.values = []
        self.sockets = [join_socket(group, port) for group, port in (stream_in, stream_out)]
        self.start()

    def run(self):
        end, last, last_at = time.time() + self.seconds, None, 0
        while time.time() < end:
            for s in select.select(self.sockets, [], [], 0.2)[0]:
                d = s.recv(2048)
                t = time.perf_counter()
                ts = struct.unpack("!I", d[4:8])[0]
                if s is self.sockets[0]:
                    last, last_at = ts, t
                elif last is not None and t - last_at < 0.0015:
                    self.values.append((ts - last + 2**31) % 2**32 - 2**31)

    def middle(self, expected=0):
        """Median and 95th percentile of the distance from expected."""
        self.join()
        off = sorted(abs(x - expected) for x in self.values)
        return (off[len(off) // 2], off[int(len(off) * 0.95)]) if off else (-1, -1)


def pair(n, num):
    return Run(n + "_A", num, send=num), Run(n + "_B", num, listen=num)


def finish(*runs):
    for x in runs:
        x.finish()


def send(n, num, buffer, *extra, ms=10):
    a, b = pair(n, num)
    a.settings["tx"]["ms"] = ms
    a.save()
    rx = a.receiver(30)
    a.wait(rx)
    a.host(26, "--out-pattern", "--buffer", buffer, *extra)
    rx_b = b.receiver(30)
    b.wait(rx_b, "Playing")
    host = b.host(18)
    finish(b, a)
    res = results(host)
    res["send_gaps"] = counter(rx, "gaps")
    ok = res["gaps"] == 0 and res["wrong"] == 0 and res["good"] > 17.5 * 48000 and res["send_gaps"] == 0
    return ok, res


def passthrough(n, num, ppm, *extra):
    """Console -> input -> program -> output -> network, on the console's clock and timestamps."""
    a, b = pair(n, num)
    rx = a.receiver(50)
    a.wait(rx)
    a.source("--ppm", ppm, "--pattern", "--seconds", 40, *extra)
    a.wait(rx, "Playing")
    a.host(34, "--passthrough")
    rx_b = b.receiver(40)
    b.wait(rx_b, "Playing")
    time.sleep(4)
    st = Stamps((a.group, a.port), (b.group, b.port), 20)
    host = b.host(22)
    finish(b, a)
    res = results(host)
    res["stamps"] = st.middle()
    res["send_gaps"] = counter(rx, "gaps")
    ok = res["gaps"] == 0 and res["wrong"] == 0 and res["good"] > 21.5 * 48000 and res["send_gaps"] == 0
    return ok, res


def ptp(n, num, with_stream, expected, *extra):
    """Timestamps follow the PTP master, also if the console's stream is off or missing."""
    a, b = pair(n, num)
    master = Run(n + "_T", num + 100)
    rx = a.receiver(74)
    a.wait(rx)
    t = a if with_stream else master
    t.source("--ptp", "--ptp-port", a.ptp, "--ppm", 60, "--pattern", "--seconds", 64, *extra)
    a.wait(rx, "follows PTP")
    a.host(58, "--out-pattern")
    rx_b = b.receiver(64)
    b.wait(rx_b, "Playing")
    time.sleep(8)
    st = Stamps((t.group, t.port), (b.group, b.port), 42)
    host = b.host(44)
    finish(b, a, master)
    res = results(host)
    res["stamps"] = st.middle(expected)
    res["ppm_B"] = console_ppm(rx_b, 3)
    ok = (res["gaps"] == 0 and res["wrong"] == 0 and res["good"] > 43.5 * 48000
          and 0 <= res["stamps"][0] <= 96 and abs(float(res["ppm_B"]) - 60) < 20)
    return ok, res


def send_stream_lost(n, num):
    """The console drops out for 5 s: our own sound must go on without a gap."""
    a, b = pair(n, num)
    rx = a.receiver(50)
    a.wait(rx)
    a.source("--ppm", 40, "--seconds", 36, "--pause", "12:5")
    a.wait(rx, "Playing")
    a.host(32, "--out-pattern")
    rx_b = b.receiver(40)
    b.wait(rx_b, "Playing")
    host = b.host(24)
    finish(b, a)
    res = results(host)
    res["states_A"] = states(rx)
    ok = (res["gaps"] == 0 and res["wrong"] == 0 and res["good"] > 23.5 * 48000
          and "No packets" in res["states_A"])
    return ok, res


def send_two_clients(n, num):
    """Only one program may send; the second one does not disturb."""
    a, b = pair(n, num)
    rx = a.receiver(40)
    a.wait(rx)
    a.host(28, "--out-pattern")
    rx_b = b.receiver(40)
    b.wait(rx_b, "Playing")
    host = b.host(18)
    time.sleep(3)
    a.host(8, "--out-sine", log="host2")
    finish(b, a)
    res = results(host)
    return res["gaps"] == 0 and res["wrong"] == 0 and res["good"] > 17.5 * 48000, res


def send_crash(n, num):
    """The receiver program crashes while sending and starts again."""
    a, b = pair(n, num)
    rx = a.receiver(40)
    a.wait(rx)
    a.host(30, "--out-pattern")
    rx_b = b.receiver(40)
    b.wait(rx_b, "Playing")
    host = b.host(22)
    time.sleep(7)
    rx.kill()
    time.sleep(3)
    a.receiver(30, "receiver2")
    finish(b, a)
    res = results(host)
    found = states(rx_b)
    res["states_B"] = found[found.index("Playing"):]
    ok = (res["good"] > 16 * 48000 and res["wrong"] <= 1
          and res["states_B"][:3] == ["Playing", "No packets", "Playing"])
    return ok, res


# ---------------------------------------------------------------- Many channels, many streams

def multi_results(host):
    """The last line of multihost.exe."""
    t = text(host).strip()
    m = None
    if t:
        m = re.search(r"good (\d+), breaks (\d+), bad (\d+), together (\d+), skewed (\d+)",
                      t.splitlines()[-1])
    if not m:
        return dict(good=0, breaks=-1, bad=-1, together=0, skewed=-1)
    return dict(zip(("good", "breaks", "bad", "together", "skewed"), map(int, m.groups())))


def per_stream(host, pattern=STREAM_LINE):
    return [tuple(map(int, x)) for x in re.findall(pattern, text(host))]


def cpu(rx):
    m = re.search(r"CPU ([\d.]+)", text(rx))
    return float(m[1]) if m else None


def card(n, num, k, seconds=20):
    """A plays on all outputs and sends; B receives everything.

    Every channel bit-exact, all streams aligned to the sample.
    """
    a = Run(n + "_A", num, channels=0, send=num)
    b = Run(n + "_B", num, channels=0)
    width = min(k, 8)
    count = max(1, k // 8)
    a.settings.update(size=k, rx=[])
    a.settings["tx"]["g"] = f"239.77.{100 + num}.1"
    a.save()
    b.settings.update(size=k, rx=[dict(g=f"239.77.{100 + num}.{1 + i}", p=a.settings["tx"]["p"], k=width,
                                       f=1 + i * width) for i in range(count)])
    b.save()
    rx = a.console(seconds + 14)
    a.wait(rx)
    a.multi(seconds + 10, "--play")
    rx_b = b.console(seconds + 8)
    b.wait(rx_b, f"#{count} Playing")
    time.sleep(1)
    host = b.multi(seconds)
    host.wait(60)
    rx_b.wait(60)
    rx.wait(60)
    finish(b, a)
    res = multi_results(host)
    res.update(cpu_send=cpu(rx), cpu_receive=cpu(rx_b), send_gaps=counter(rx, "gaps"))
    ok = (res["breaks"] == 0 and res["bad"] == 0 and res["skewed"] == 0
          and res["good"] > (seconds - 1) * 48000 and res["send_gaps"] == 0)
    return ok, res


def many_streams(n, num, count=32, k=2, seconds=20):
    """32 stereo streams at once."""
    app = Run(n, num, channels=0)
    g = f"239.77.{100 + num}."
    app.settings.update(size=count * k,
                      rx=[dict(g=g + str(1 + i), p=app.port, k=k, f=1 + i * k) for i in range(count)])
    app.save()
    app.group = g + "1"
    rx = app.console(seconds + 10)
    app.wait(rx)
    # Four senders with a quarter each: one alone cannot keep up over 127.0.0.1.
    for i in range(4):
        app.group = g + str(1 + i * count // 4)
        app.source("--streams", count // 4, "--first-channel", i * count // 4 * k, "--seed", i + 1, "--code",
                 "--seconds", seconds + 5, log=f"source{i}", channels=k)
    for i in range(count):
        app.wait(rx, f"#{i + 1} Playing")
    time.sleep(1)
    host = app.multi(seconds, "--width", k)
    host.wait(60)
    rx.wait(30)
    app.finish()
    res = multi_results(host)
    late = []
    for i in range(4):
        with open(os.path.join(app.dir, f"source{i}.txt")) as f:
            late.append(float(re.search(r"at most ([\d.]+)", f.read())[1]))
    res["late"] = max(late)
    res["cpu"] = cpu(rx)
    return res["breaks"] == 0 and res["good"] > (seconds - 1) * 48000, res


def stereo(app, g, i, first, **more):
    return dict(g=g + str(i), p=app.port, k=2, f=first, **more)


def reselect(n, num):
    """Streams come and go; the first one (later the leading one) must not notice."""
    app = Run(n, num, channels=0)
    g = f"239.77.{100 + num}."

    def s(i, first):
        return stereo(app, g, i, first)

    app.settings.update(size=8, rx=[s(1, 1), s(2, 3)])
    app.save()
    app.group = g + "1"
    rx = app.receiver(40)
    app.wait(rx)
    app.source("--streams", 4, "--code", "--seconds", 34, channels=2)
    app.wait(rx, "#2 Playing")
    time.sleep(1)
    host = app.multi(24, "--width", 2)
    for rx in ([s(1, 1), s(2, 3), s(3, 5)],
               [s(1, 1), s(3, 5)],
               [s(1, 1), s(4, 3), s(3, 5)],
               [s(1, 1)],
               [s(1, 1), s(3, 5), s(4, 7)]):
        time.sleep(3)
        app.settings["rx"] = rx
        app.save()
    app.finish()
    t = per_stream(host)
    ok = (t[0][1] == 0 and t[0][0] > 23 * 48000 and t[1][1] >= 1 and t[2][0] > 6 * 48000
          and t[3][0] > 4 * 48000)
    return ok, dict(per_stream=t)


def leader_removed(n, num):
    """The stream that sets the clock is removed: the other one goes on without a gap."""
    app = Run(n, num, channels=0)
    g = f"239.77.{100 + num}."
    app.settings.update(size=4, rx=[stereo(app, g, 1, 1), stereo(app, g, 2, 3)])
    app.save()
    app.group = g + "1"
    rx = app.receiver(40)
    app.wait(rx)
    app.source("--streams", 2, "--code", "--ppm", 80, "--seconds", 34, channels=2)
    app.wait(rx, "#2 Playing")
    time.sleep(1)
    host = app.multi(24, "--width", 2)
    time.sleep(8)
    app.settings["rx"] = [stereo(app, g, 2, 3)]
    app.save()
    app.finish()
    t = per_stream(host)
    return t[1][1] == 0 and t[1][0] > 23 * 48000, dict(per_stream=t)


def own_clock(n, num):
    """The second stream has its own clock (900 ppm off).

    It is realigned now and then; the first one does not notice.
    """
    app = Run(n, num, channels=0)
    g = f"239.77.{100 + num}."
    app.settings.update(size=4, rx=[stereo(app, g, 1, 1), stereo(app, g, 9, 3)])
    app.save()
    rx = app.receiver(64)
    app.wait(rx)
    app.group = g + "1"
    app.source("--code", "--seconds", 60, channels=2)
    app.wait(rx, "#1 Playing")
    app.group = g + "9"
    app.source("--code", "--first-channel", 2, "--ppm", 900, "--seconds", 58, log="source2", channels=2)
    app.wait(rx, "#2 Playing")
    host = app.multi(54, "--width", 2)
    app.finish()
    t = per_stream(host)
    shifts = int(re.findall(r"#2 .*shifts (\d+)", text(rx))[-1])
    ok = t[0][1] == 0 and 1 <= t[1][1] <= 4 and shifts == t[1][1] and t[1][0] > 53 * 48000
    return ok, dict(per_stream=t, realigned=shifts)


def l16(n, num):
    app = Run(n, num)
    app.settings["rx"][0]["format"] = "L16"
    app.save()
    rx = app.receiver(14)
    app.wait(rx)
    app.source("--l16", "--seconds", 12)
    app.wait(rx, "Playing")
    host = app.host(8, "--max-step")
    app.finish()
    s = number(host, r"largest step: ([\d.]+)")
    p = number(host, r"Peak: left (-?[\d.]+)")
    return 5 < s < 7 and -20.2 < p < -19.8 and counter(rx, "lost") == 0, dict(step=s, peak=p)


def payload_type(n, num):
    """The console announces payload type 96 and sends 99."""
    app = Run(n, num)
    app.settings["rx"][0]["pt"] = 96
    app.save()
    rx = app.receiver(12)
    app.wait(rx)
    app.source("--pattern", "--pt", 99, "--seconds", 10)
    app.wait(rx, "Playing")
    host = app.host(6)
    app.finish()
    res = results(host)
    return res["gaps"] == 0 and res["wrong"] == 0 and res["good"] > 5.5 * 48000, res


def address_taken(n, num):
    """Someone already sends on our send address: never send over them."""
    app = Run(n, num, channels=0, send=num)
    app.settings["tx"]["resume"] = 0
    app.save()
    x = app.settings["tx"]
    app.group, app.port = x["g"], x["p"]
    app.source("--seconds", 8, channels=2)
    rx = app.receiver(44)
    app.wait(rx, "sending: address taken")
    waited = "sending: own clock" not in text(rx)
    app.wait(rx, "sending: own clock", 50)
    app.finish()
    t = text(rx)
    ok = waited and t.index("address taken") < t.index("own clock") and "m=audio" in t
    return ok, dict(states=re.findall(r"sending: (.*)", t))


def card_grows(n, num):
    """8 channels become 16 and someone sends on the second address: listen first, never send over them."""
    app = Run(n, num, channels=0, send=num)
    app.settings.update(size=8)
    app.save()
    x = app.settings["tx"]
    rx = app.receiver(40)
    app.wait(rx, "sending: own clock")
    app.group, app.port = f"239.77.2.{num + 1}", x["p"]
    app.source("--seconds", 14, channels=2)
    time.sleep(2)
    app.settings.update(size=16)
    x["resume"] = 0
    app.save()
    time.sleep(8)
    found = re.findall(r"sending: (.*)", text(rx))
    app.finish()
    return found[-1] == "address taken" and found.count("own clock") == 1, dict(states=found)


def off_on(n, num):
    """Sending off and on again: someone may have taken the address meanwhile, so listen again."""
    app = Run(n, num, channels=0, send=num)
    rx = app.receiver(40)
    app.wait(rx, "sending: own clock")
    x = app.settings["tx"]
    app.settings["tx"] = None
    app.save()
    time.sleep(2)
    x["resume"] = 0
    app.settings["tx"] = x
    app.save()
    time.sleep(9)
    found = re.findall(r"sending: (.*)", text(rx))
    app.finish()
    return found[-1] == "own clock" and "checking" in found[found.index("off"):], dict(states=found)


class Lan:
    """A pretended network (net/gate.cpp) and a watcher that counts what really goes out.

    The app still uses 127.0.0.1, but believes it is in the network that the file describes.
    """

    HOME, AWAY = "a0b0c0d0e0f0", "a0b0c0d0e0f1"

    def __init__(self, app):
        self.app = app
        self.file = os.path.join(app.dir, "network.txt")
        app.env["TONEWIRE_NETWORK"] = self.file
        app.settings["tx"]["resume"] = 0
        app.settings["name"] = os.path.basename(app.dir)
        app.save()
        x = app.settings["tx"]
        self.sockets = [join_socket(x["g"], x["p"]), join_socket("239.255.255.255", 9875)]
        self.name = app.settings["name"].encode()
        self.sound, self.words, self.goodbyes = [], [], []
        self.quit = False
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def run(self):
        while not self.quit:
            for s in select.select(self.sockets, [], [], 0.05)[0]:
                d, now = s.recv(4096), time.time()
                if s is self.sockets[0]:
                    self.sound.append(now)
                elif self.name in d:
                    (self.goodbyes if d[0] & 4 else self.words).append(now)

    def set(self, router="", gateway="10.9.8.1", link=1, ip="10.9.8.7"):
        with open(self.file, "w") as f:
            f.write(f"link={link} ip={ip}/24 gateway={gateway if router else ''} router={router}")
        return time.time()

    def answer(self, console, send):
        """As a click on "Send here" or "Not here": writes the answer for the network the app is in."""
        found = re.findall(r"network: ([0-9a-f]{16}) (\S+) (no )?router", text(console))[-1]
        self.app.settings.setdefault("nets", {})[found[0]] = (found[1], int(not found[2]), int(send))
        self.app.save()
        return time.time()

    def ptp_open(self):
        """Has the app opened the ports for the clock?"""
        with udp() as s:
            try:
                s.bind(("127.0.0.1", self.app.settings["tx"]["ptp"]))
                return False
            except OSError:
                return True

    def after(self, t):
        """What went out after this moment: packets, and how long the last one took."""
        late = [x - t for x in self.sound + self.words + self.goodbyes if x > t]
        return len(late), round(max(late, default=0), 2)

    def stop(self):
        self.quit = True
        self.thread.join()


def last_state(p):
    return re.findall(r"sending: (.*)", text(p))[-1]


def network_ask(n, num):
    """A new network: nothing goes out before the yes. Another router: nothing goes out any more."""
    app = Run(n, num, channels=0, send=num)
    lan = Lan(app)
    lan.set(Lan.HOME)
    rx = app.receiver(60)
    app.wait(rx, "sending: new network")
    time.sleep(3)
    before, closed = lan.after(0)[0], not lan.ptp_open()
    lan.answer(rx, True)
    app.wait(rx, "sending: own clock")
    time.sleep(2)
    listened = "checking" in text(rx)
    sent, opened, words = len(lan.sound), lan.ptp_open(), len(lan.words)
    t = lan.set(Lan.AWAY)
    time.sleep(4)
    rest, state, shut = lan.after(t), last_state(rx), not lan.ptp_open()
    t = lan.answer(rx, False)
    time.sleep(3)
    refused = lan.after(t)[0] == 0 and last_state(rx) == "not here" and not lan.ptp_open()
    lan.set(Lan.HOME)
    time.sleep(1)
    t = time.time()
    time.sleep(4.5)
    back = lan.after(t)[0]
    app.finish()
    lan.stop()
    ok = (before == 0 and closed and listened and sent > 1500 and opened and words and rest[1] < 0.25
          and not lan.goodbyes and state == "new network" and shut and refused and back > 1000)
    return ok, dict(before=before, sent=sent, after_change=rest, state=state, refused=refused, back=back)


def network_no(n, num):
    """The user says no while it sends: it says goodbye to the network, and then nothing more."""
    app = Run(n, num, channels=0, send=num)
    lan = Lan(app)
    lan.set("")  # a cable from computer to computer
    rx = app.receiver(60)
    app.wait(rx, "sending: new network")
    lan.answer(rx, True)
    app.wait(rx, "sending: own clock")
    time.sleep(2)
    t = lan.answer(rx, False)
    time.sleep(4)
    count, last = lan.after(t)
    app.finish()
    lan.stop()
    return (len(lan.goodbyes) >= 3 and last < 0.8 and last_state(rx) == "not here",
            dict(goodbyes=len(lan.goodbyes), packets=count, last=last))


def network_cable(n, num):
    """Cable out for a moment, then in again: goes on at once. In a new place: not one packet."""
    app = Run(n, num, channels=0, send=num)
    lan = Lan(app)
    lan.set(Lan.HOME)
    rx = app.receiver(60)
    app.wait(rx, "sending: new network")
    lan.answer(rx, True)
    app.wait(rx, "sending: own clock")
    time.sleep(2)
    t = lan.set(Lan.HOME, link=0)
    time.sleep(3)
    out = lan.after(t)
    t = lan.set(Lan.HOME)
    time.sleep(4)
    again = min((x - t for x in lan.sound if x > t), default=99)
    lan.set(Lan.HOME, link=0)
    time.sleep(1)
    t = lan.set(Lan.AWAY, ip="10.9.8.9")
    time.sleep(4)
    new = lan.after(t)
    app.finish()
    lan.stop()
    return (out[1] < 0.25 and again < 1 and new[0] == 0 and last_state(rx) == "new network",
            dict(after_pull=out, again=round(again, 2), elsewhere=new[0]))


def network_sleep(n, num):
    """The computer sleeps and wakes up elsewhere: the first packet must already be held back."""
    app = Run(n, num, channels=0, send=num)
    lan = Lan(app)
    lan.set(Lan.HOME)
    rx = app.receiver(60)
    app.wait(rx, "sending: new network")
    lan.answer(rx, True)
    app.wait(rx, "sending: own clock")
    time.sleep(2)
    h = ctypes.windll.kernel32.OpenProcess(0x800, False, rx.pid)
    ctypes.windll.ntdll.NtSuspendProcess(ctypes.c_void_p(h))
    time.sleep(4)
    lan.set(Lan.AWAY)
    t = time.time()
    ctypes.windll.ntdll.NtResumeProcess(ctypes.c_void_p(h))
    ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(h))
    time.sleep(4)
    new = lan.after(t)
    app.finish()
    lan.stop()
    return new[0] == 0 and last_state(rx) == "new network", dict(after_waking=new, sent=len(lan.sound))


def question_off(n, num):
    """The question is switched off, for a PC that never moves: it sends at once in every network.

    Cable in, an address of its own, a router, a clock: the sound goes on through all of it. A no counts.
    """
    app = Run(n, num, channels=0, send=num)
    lan = Lan(app)
    app.settings["tx"].update(ask=0, resume=1)
    app.save()
    lan.set(link=0)
    rx = app.receiver(60)
    app.wait(rx)
    time.sleep(2)
    nothing = lan.after(0)[0]
    t = lan.set("", ip="169.254.7.7")
    app.wait(rx, "sending: own clock")
    first = min((x - t for x in lan.sound), default=99)
    time.sleep(2)
    with open(lan.file, "w") as f:  # an address, and the router does not answer yet
        f.write("link=1 ip=10.9.8.7/24 gateway=10.9.8.1 router=")
    time.sleep(2)
    lan.set(Lan.HOME)
    time.sleep(1)
    app.source("--ptp", "--ptp-port", app.settings["tx"]["ptp"], "--seconds", 12, channels=2)
    app.wait(rx, "sending: in sync")
    sound = list(lan.sound)
    gap = max(b - a for a, b in zip(sound, sound[1:]))
    states = re.findall(r"sending: (.*)", text(rx))
    lan.answer(rx, False)
    time.sleep(1.5)
    t = time.time()
    time.sleep(2)
    refused = lan.after(t)[0] == 0 and last_state(rx) == "not here"
    rx.kill()
    t = time.time()
    rx2 = app.receiver(30, "receiver2")
    app.wait(rx2, "sending: not here")
    again = lan.after(t)[0]
    app.finish()
    lan.stop()
    # Without a clock in the network it waits 2.5 s for one, in every network.
    ok = (nothing == 0 and first < 3.2 and gap < 0.25 and refused and again == 0
          and not any(s in ("new network", "checking") for s in states))
    return ok, dict(first=round(first, 2), longest_gap=round(gap, 3), states=states, refused=refused,
                    after_restart=again)


def start_before_router(n, num):
    """The PC is on long before the console, which is also the router and the clock. This network is known.

    No cable, an address of its own, the real one with a silent router, the router, and the clock last.
    """
    app = Run(n, num, channels=0, send=num)
    lan = Lan(app)
    lan.set(Lan.HOME)
    rx = app.receiver(60)
    app.wait(rx, "sending: new network")
    found = re.findall(r"network: ([0-9a-f]{16}) ", text(rx))[-1]
    lan.answer(rx, True)
    app.wait(rx, "sending: own clock")
    rx.kill()
    app.settings["tx"].update(resume=1, id=int(found, 16))
    app.save()
    lan.set(link=0)
    time.sleep(0.5)
    t = time.time()
    rx = app.receiver(60, "receiver2")
    app.wait(rx)
    time.sleep(2)
    lan.set("", ip="169.254.7.7")
    time.sleep(8)  # longer than it takes to decide that there is no router
    with open(lan.file, "w") as f:
        f.write("link=1 ip=10.9.8.7/24 gateway=10.9.8.1 router=")
    time.sleep(3)
    early = lan.after(t)[0]
    t = lan.set(Lan.HOME)
    app.wait(rx, "sending: own clock")
    time.sleep(0.5)
    first = min((x - t for x in lan.sound if x > t), default=99)
    app.source("--ptp", "--ptp-port", app.settings["tx"]["ptp"], "--seconds", 12, channels=2)
    app.wait(rx, "sending: in sync")
    time.sleep(1)
    named = "ts-refclk:ptp=" in text(rx)
    states = re.findall(r"sending: (.*)", text(rx))
    app.finish()
    lan.stop()
    # Without a clock it waits 2.5 s for one, but does not listen for other senders again.
    return (early == 0 and first < 3.2 and named and "checking" not in states,
            dict(before_router=early, sound_after_router=round(first, 2), states=states))


def adapter_last(n, num):
    """Receiving starts without any network port. It appears later, and the stream last of all."""
    app = Run(n, num)
    app.settings["adapter"] = "10.255.255.254"
    app.save()
    rx = app.receiver(40)
    app.wait(rx, "net no adapter")
    time.sleep(3)
    app.settings["adapter"] = "127.0.0.1"
    app.save()
    app.wait(rx, "net ok")
    time.sleep(6)
    t = time.time()
    app.source("--pattern", "--seconds", 16)
    app.wait(rx, "Playing")
    took = time.time() - t
    host = app.host(8)
    app.finish()
    res = results(host)
    res["seconds"] = round(took, 1)
    return took < 4 and res["wrong"] == 0 and res["good"] > 7 * 48000, res


def broken_off(n, num):
    """Silence in the middle of the sound with every packet there is named, a pause of the packets is not."""
    app = Run(n, num)
    rx = app.receiver(20)
    app.wait(rx)
    app.source("--mute", "5:300", "--pause", "8:0.3", "--seconds", 12)
    app.wait(rx, "Playing")
    app.finish()
    found = re.findall(r"broke off (\d+) times, at most (\d+) ms", text(rx))
    return len(found) == 1 and found[0][0] == "1" and abs(int(found[0][1]) - 300) <= 1, dict(found=found)


def rejoins(n, num):
    """A missing stream: joins again every 3 s in the first minute, then every 15 s. Comes back at once."""
    app = Run(n, num)
    rx = app.receiver(130)
    app.wait(rx)
    time.sleep(60)
    early = counter(rx, "joins")
    time.sleep(45)
    late = counter(rx, "joins") - early
    t = time.time()
    app.source("--pattern", "--seconds", 8)
    app.wait(rx, "Playing")
    took = time.time() - t
    app.finish()
    return 17 <= early <= 22 and 2 <= late <= 5 and took < 3, dict(first_minute=early, next_45_s=late,
                                                                    back=round(took, 1))


def stale_audio(n, num):
    """A program with 16 channels dies, one with 8 goes on, the card has 16 again.

    Nothing old may go out on channels 9 to 16.
    """
    app = Run(n, num, channels=0, send=num)
    x = app.settings["tx"]
    app.settings.update(size=16, rx=[dict(g=f"239.77.2.{num + 1}", p=x["p"], k=8, f=1)])
    app.save()
    rx = app.receiver(40)
    app.wait(rx, "sending: own clock")
    host = app.multi(9, "--play")
    time.sleep(5)
    host.kill()
    app.settings["size"] = 8
    app.save()
    time.sleep(1.5)
    app.multi(20, "--play", "--width", 8)
    time.sleep(2)
    x["resume"] = 0
    app.settings["size"] = 16
    app.save()
    app.wait(rx, "sending: own clock", 20)
    time.sleep(5)
    res = re.findall(r"#1 (\w+) \| +(-?[\d.]+)", text(rx))
    app.finish()
    return res[-1][0] == "Silent" and any(a == "Playing" for a, _ in res), dict(at_end=res[-3:])


def announce(n, num, with_ptp):
    """The SAP announcements: names, clock, addresses, and their removal."""
    s = join_socket("239.255.255.255", 9875)
    s.settimeout(0.5)
    app = Run(n, num, channels=0, send=num)
    app.settings.update(size=16, name=n)
    app.settings["tx"]["g"] = f"239.77.{100 + num}.1"
    app.save()
    rx = app.receiver(40)
    app.wait(rx)
    master = Run(n + "_T", num + 100)
    if with_ptp:
        master.source("--ptp", "--ptp-port", app.settings["tx"]["ptp"], "--seconds", 14)
    seen, clocks, deletions, off, times = {}, [], 0, False, []
    end = time.time() + (38 if with_ptp else 12)
    while time.time() < end:
        if time.time() > end - 3 and not off:
            off = True
            app.settings["tx"] = None  # switched off: it has to be withdrawn
            app.save()
        try:
            d = s.recv(4096)
        except socket.timeout:
            continue
        if n.encode() not in d:
            continue
        if d[0] & 4:
            deletions += 1
            continue
        x = d[24:].decode()
        name = re.search(r"s=(.*)\r", x)[1]
        seen[name] = x
        if name == n + " 1\u20138":
            times.append(time.time())
        if "ts-refclk:ptp=IEEE1588-2008:00-50-C2-FF-FE-00-00-01:0\r\na=mediaclk:direct=0" in x:
            clock = "ptp"
        elif "mediaclk:sender" in x:
            clock = "own"
        else:
            clock = "?"
        if not clocks or clocks[-1] != clock:
            clocks.append(clock)
    app.finish()
    master.finish()
    gaps = [round(b - a, 1) for a, b in zip(times, times[1:])]  # a change is announced at once
    ordered = sorted(seen, key=lambda name: int(re.search(r" (\d+)\u2013", name)[1]))
    ok = (set(seen) == {n + " 1\u20138", n + " 9\u201316"}
          and clocks == (["ptp", "own"] if with_ptp else ["own"])
          and deletions >= 6 and max(gaps, default=0) < 11.3 and (not with_ptp or any(x > 8.9 for x in gaps))
          and all("239.77.%d.%d/1" % (100 + num, i + 1) in seen[name] for i, name in enumerate(ordered)))
    return ok, dict(names=sorted(seen), clocks=clocks, deletions=deletions, gaps=gaps)


def new_size(n, num):
    """The card size changes while a program runs: it is asked to open the driver again."""
    app = Run(n, num)
    rx = app.receiver(14)
    app.wait(rx)
    host = app.multi(8, "--width", 2)
    time.sleep(3)
    app.settings["size"] = 16
    app.save()
    app.finish()
    return "reset asked 1" in text(host), dict(end=text(host).splitlines()[-1][-20:])


def latency(n, num, ms, seconds=20):
    """The set latency at both ends, and the display must be right.

    No gap without a counted packet. The reserve is latency minus 1 ms of packet minus the lateness
    of the source, plus at most 1 ms from us.
    """
    app = Run(n, num, latency=ms)
    rx = app.receiver(seconds + 6)
    app.wait(rx)
    source = app.source("--pattern", "--seconds", seconds + 4)
    app.wait(rx, "Playing")
    time.sleep(ms / 1000)
    host = app.host(seconds, "--buffer", 64)
    source.wait(40)
    app.finish()
    res = results(host)
    res.update(reserve=float(re.findall(r"least reserve (-?[\d.]+)", text(rx))[-1]),
             late=counter(rx, "late"),
             source_late=number(source, r"at most ([\d.]+)"))
    res["from_us"] = round(ms - 1 - res["source_late"] - res["reserve"], 1)
    ok = (f"latency {ms} ms" in text(rx) and res["gaps"] <= res["late"] and res["wrong"] == 0
          and res["good"] > (seconds - 0.5) * 48000 and res["from_us"] < 1 and res["reserve"] < ms)
    return ok, res


def latency_per_stream(n, num, change_from=None):
    """Two streams of one device, 10 and 60 ms: exactly 50 ms apart.

    change_from: the second one starts with this value and is changed while running; the first
    one does not notice.
    """
    app = Run(n, num, channels=0)
    g = f"239.77.{100 + num}."
    app.settings.update(size=4, rx=[stereo(app, g, 1, 1, ms=10), stereo(app, g, 2, 3, ms=change_from or 60)])
    app.save()
    app.group = g + "1"
    rx = app.receiver(24)
    app.wait(rx)
    app.source("--streams", 2, "--code", "--seconds", 22, channels=2)
    app.wait(rx, "#2 Playing")
    time.sleep(1.5)
    host = app.multi(16, "--width", 2)
    if change_from:
        time.sleep(6)
        app.settings["rx"][1]["ms"] = 60
        app.save()
    app.finish()
    t = per_stream(host, STREAM_LINE + r", bad \d+, skew (\d+)")
    offset = t[1][2] - 2**24 if t[1][2] > 2**23 else t[1][2]
    told = int(re.search(r"latency told (\d+)", text(host))[1])
    changed = 1 if change_from else 0
    ok = (t[0][1] == 0 and t[0][0] > 15 * 48000 and t[1][1] == changed and offset == -2400
          and told == changed)
    return ok, dict(per_stream=t, offset_samples=offset, told=told)


def stream_moves(n, num):
    """The sender gets a new address: B follows by itself, the session number stays."""
    a = Run(n + "_A", num, channels=0, send=num)
    b = Run(n + "_B", num, channels=0)
    x = a.settings["tx"]
    x["session"] = 770000 + num
    a.settings["name"] = n
    a.save()
    old, new = x["g"], f"239.77.3.{num}"
    b.settings["rx"] = [dict(g=old, p=x["p"], k=2, f=1, name=n)]
    b.save()
    rx_b = b.receiver(64)
    b.wait(rx_b)
    rx = a.receiver(60)
    a.wait(rx, "sending: own clock")
    a.host(56, "--out-pattern")
    b.wait(rx_b, "Playing")
    time.sleep(4)
    x.update(g=new, resume=0)
    a.save()
    t = time.time()
    b.wait(rx_b, "followed", 40)
    took = time.time() - t
    time.sleep(4)
    found = states(rx_b)
    finish(b, a)
    s = set(re.findall(r"o=- (\d+) \d+", text(rx)))
    ok = f"followed: {old} -> {new}" in text(rx_b) and found[-1] == "Playing" and s == {str(770000 + num)}
    return ok, dict(seconds=round(took, 1), sessions=len(s), states=found[-3:])


def stream_stays(n, num):
    """While packets come, a false announcement redirects nothing; later only the right one is followed."""
    app = Run(n, num)
    app.settings["rx"][0]["name"] = n
    app.save()
    rx = app.receiver(50)
    app.wait(rx)
    sock = sender_socket()

    def say(group, version):
        sdp = (f"v=0\r\no=- 77{num} {version} IN IP4 127.0.0.1\r\ns={n}\r\nc=IN IP4 {group}/1\r\n"
               f"t=0 0\r\nm=audio {app.port} RTP/AVP 98\r\na=rtpmap:98 L24/48000/2\r\na=ptime:1\r\n")
        head = bytes([0x20, 0, 1, version]) + socket.inet_aton("127.0.0.1") + b"application/sdp\0"
        sock.sendto(head + sdp.encode(), ("239.255.255.255", 9875))

    app.source("--pt", 98, "--seconds", 18)
    app.wait(rx, "Playing")
    old, new = app.group, f"239.77.4.{num}"
    for _ in range(3):
        say(old, 1)
        time.sleep(1)
    for _ in range(10):
        say(new, 2)
        time.sleep(1)
    stayed = "followed" not in text(rx)
    t = time.time()
    while time.time() - t < 34 and "followed" not in text(rx):
        say(new, 2)
        time.sleep(1)
    app.finish()
    ok = stayed and f"followed: {old} -> {new}" in text(rx)
    return ok, dict(stayed_while_packets=stayed, after=re.findall(r"(followed.*)", text(rx)))


def channel_change(n, num, k0, k1, size=8):
    """The sender gets another channel count; address and session stay.

    B connects again by itself and hears all channels.
    """
    a = Run(n + "_A", num, channels=0, send=num)
    b = Run(n + "_B", num, channels=0)
    x = a.settings["tx"]
    x["session"] = 780000 + num
    a.settings.update(name=n, size=k0)
    a.save()
    b.settings.update(size=size, rx=[dict(g=x["g"], p=x["p"], k=k0, f=1, name=n)])
    b.save()
    rx_b = b.receiver(70)
    b.wait(rx_b)
    rx = a.receiver(66)
    a.wait(rx, "sending: own clock")
    host = a.multi(9, "--tones")
    b.wait(rx_b, "Playing")
    time.sleep(3)
    host.terminate()
    host.wait(10)
    a.settings["size"] = k1
    x["resume"] = 1
    a.save()
    time.sleep(1)
    a.multi(40, "--tones", log="tones")
    t = time.time()
    fits = k1 <= size
    b.wait(rx_b, "changed" if fits else "removed", 40)
    took = time.time() - t
    removed = False
    if not fits:
        time.sleep(3)
        removed = " in 1-0 " in text(rx_b)[text(rx_b).index("removed"):]
        b.settings.update(size=k1, rx=[])
        b.save()
        b.wait(rx_b, "back", 20)
    b.wait(rx_b, f"in 1-{k1} ", 10)
    time.sleep(1)
    b.multi(6, "--dump", "audio.raw", log="listen").wait(30)
    found = states(rx_b)
    finish(b, a)
    raw = np.fromfile(os.path.join(b.dir, "audio.raw"), np.int32).reshape(-1, max(size, k1))
    raw = raw[24000:, :k1] / 2.0**31
    m = [measure(raw[:, i]) for i in range(k1)]
    tones = all(abs(q[0] - 350 - 100 * i) < 1 and abs(q[1] + 30) < 0.1 and q[2] == 0
                for i, q in enumerate(m))
    ok = found[-1] == "Playing" and (fits or removed) and tones
    return ok, dict(seconds=round(took, 1), tones=[round(q[0]) for q in m], states=found[-4:])


# The position in this list gives each case its addresses and ports.
CASES = {
    "pt99_512": lambda n, i: normal(n, i, 99, 512),
    "pt96_64_time_info": lambda n, i: normal(n, i, 96, 64, "--time-info"),
    "buffer_2048": lambda n, i: normal(n, i, 99, 2048),
    "buffer_480": lambda n, i: normal(n, i, 99, 480),
    "drift_plus100": lambda n, i: drift(n, i, 100),
    "drift_minus100": lambda n, i: drift(n, i, -100),
    "loss_reorder": loss,
    "cable_6s": pause,
    "cable_16s": lambda n, i: pause(n, i, duration=16),
    "sender_restart": lambda n, i: pause(n, i, "--restart"),
    "time_jump": lambda n, i: pause(n, i, "--restart", "--same-ssrc", duration=0.02),
    "timestamp_wrap": wrap,
    "stall_15ms": lambda n, i: stall(n, i, 0.015, 0),
    "stall_100ms": lambda n, i: stall(n, i, 0.1, 1),
    "congestion_60ms": lambda n, i: congestion(n, i, "--delay", "8:3:60", 0, 0),
    "congestion_300ms": lambda n, i: congestion(n, i, "--delay", "8:1.5:300", 1, 1.9, streams=2),
    "congestion_long": lambda n, i: congestion(n, i, "--delay", "8:6:250", 1, 1.9, streams=2),
    # 2 gaps are allowed on purpose.
    "congestion_burst": lambda n, i: congestion(n, i, "--stall", "8:0.7", 2, 0.8),
    "congestion_stays_60ms": lambda n, i: congestion(n, i, "--delay", "8:1000:60", 0, 0, seconds=45),
    "congestion_stays_250ms":
        lambda n, i: congestion(n, i, "--delay", "8:1000:250", 2, 2, streams=2, seconds=30),
    "wrong_format": wrong_format,
    "silence": silence,
    "receiver_crash": receiver_crash,
    "reverse_start_order": reverse_start,
    "two_clients": two_clients,
    "foreign_sender": foreign,
    "send_512": lambda n, i: send(n, i, 512),
    "send_64_time_info": lambda n, i: send(n, i, 64, "--time-info"),
    "send_480": lambda n, i: send(n, i, 480),
    "passthrough_plus80": lambda n, i: passthrough(n, i, 80),
    "passthrough_minus80": lambda n, i: passthrough(n, i, -80),
    "ptp_alone": lambda n, i: ptp(n, i, False, 0),
    "ptp_two_step": lambda n, i: ptp(n, i, False, 0, "--ptp-two-step"),
    "ptp_stream_offset": lambda n, i: ptp(n, i, True, -1000000, "--offset", 1000000),
    "send_stream_lost": send_stream_lost,
    "send_two_clients": send_two_clients,
    "send_crash": send_crash,
    "reformat_8ch": lambda n, i: reformat(n, i, 8, 12, 4000),
    "reformat_6ch": lambda n, i: reformat(n, i, 6, 16, 3000),
    "reformat_4ch": lambda n, i: reformat(n, i, 4, 24, 2000.1),
    "reformat_96khz": lambda n, i: reformat(n, i, 2, 48, 2000),
    "starts_with_8ch": lambda n, i: reformat(n, i, 8, 12, 4000, False),
    "sequence_stuck": lambda n, i: sequence(n, i, 0),
    "sequence_by_2": lambda n, i: sequence(n, i, 2),
    "congestion_smooth_450": lambda n, i: congestion_smooth(n, i, 450),
    "congestion_smooth_700": lambda n, i: congestion_smooth(n, i, 700),
    "congestion_trickle": congestion_trickle,
    "timestamp_stuck": timestamp_stuck,
    "port_busy": port_busy,
    "no_querier": no_querier,
    "callback_hangs": lambda n, i: hang(n, i, 1),
    "stop_in_callback": lambda n, i: hang(n, i, 2),
    "hang_and_restart": lambda n, i: hang(n, i, 3),
    "card_2x2": lambda n, i: card(n, i, 2),
    "card_4x4": lambda n, i: card(n, i, 4),
    "card_8x8": lambda n, i: card(n, i, 8),
    "card_16x16": lambda n, i: card(n, i, 16),
    "card_32x32": lambda n, i: card(n, i, 32),
    "card_64x64": lambda n, i: card(n, i, 64),
    "streams_32": many_streams,
    "reselect": reselect,
    "leader_removed": leader_removed,
    "own_clock": own_clock,
    "l16": l16,
    "payload_type_differs": payload_type,
    "address_taken": address_taken,
    "announce_ptp": lambda n, i: announce(n, i, True),
    "announce_no_ptp": lambda n, i: announce(n, i, False),
    "new_size": new_size,
    "card_grows": card_grows,
    "off_on": off_on,
    "stale_audio": stale_audio,
    "latency_change_512": lambda n, i: latency_change(n, i, 512),
    "latency_change_2048": lambda n, i: latency_change(n, i, 2048),
    "thread_freeze": thread_freeze,
    "clock_broken": clock_broken,
    "congestion_with_loss": congestion_loss,
    "channels_2_8": lambda n, i: channel_change(n, i, 2, 8),
    "channels_8_2": lambda n, i: channel_change(n, i, 8, 2),
    "channels_no_room": lambda n, i: channel_change(n, i, 2, 8, 2),
    "latency_3ms": lambda n, i: latency(n, i, 3),
    "latency_send_3ms": lambda n, i: send(n, i, 480, ms=3),
    "latency_500ms": lambda n, i: latency(n, i, 500),
    "latency_per_stream": latency_per_stream,
    "latency_live_change": lambda n, i: latency_per_stream(n, i, 25),
    "stream_moves": stream_moves,
    "stream_stays": stream_stays,
    "network_ask": network_ask,
    "network_no": network_no,
    "network_cable": network_cable,
    "network_sleep": network_sleep,
    "question_off": question_off,
    "start_before_router": start_before_router,
    "adapter_last": adapter_last,
    "broken_off": broken_off,
    "rejoins": rejoins,
}


def run_cases(names, parallel):
    """Runs the cases, prints one line each, returns how many failed."""
    num = {n: i + 1 for i, n in enumerate(CASES)}
    failed = 0
    with ThreadPoolExecutor(parallel) as ex:
        for n, f in [(n, ex.submit(CASES[n], n, num[n])) for n in names]:
            try:
                ok, res = f.result()
            except Exception as x:
                ok, res = False, repr(x)
            failed += not ok
            print(f"{'PASS' if ok else 'FAIL'} {n} {res}", flush=True)
    return failed


def main(args):
    sys.stdout.reconfigure(encoding="utf-8")
    if args == ["--list"]:
        print("\n".join(CASES))
        return 0
    everything = args == ["--all"]
    names = list(CASES) if everything or not args else args
    unknown = [n for n in names if n not in CASES]
    if unknown:
        print("unknown case:", " ".join(unknown))
        return 2
    print(time.strftime("%Y-%m-%d %H:%M:%S"), len(names), "cases", flush=True)
    if everything:
        failed = run_cases([n for n in names if n not in SENSITIVE], 12)
        failed += run_cases(SENSITIVE, 2)
    else:
        failed = run_cases(names, int(os.environ.get("PARALLEL", "10")))
    print(time.strftime("%H:%M:%S"), f"{len(names) - failed} of {len(names)} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
