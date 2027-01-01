# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 The Tonewire authors

"""Tests the output "Tonewire" of Windows without Windows: this takes the place of the USB driver and talks to
the pretended sound card. Nothing is plugged in, and nothing leaves this computer.

    python tests/usb.py     OUT is the build folder (build)
"""
import os
import re
import socket
import struct
import sys
import threading
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import run
from run import Run, text
from windows import Listener

results = []
STALL, RESET = -32, -104


def check(good, what, seen=""):
    results.append(bool(good))
    print(f"{'PASS' if good else 'FAIL'}  {what}" + (f"   {seen}" if seen != "" else ""), flush=True)


class Usb:
    """One connection, as the driver has it."""

    def __init__(self, port, name=b"1-1"):
        self.socket = socket.create_connection(("127.0.0.1", port), 5)
        self.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.socket.sendall(struct.pack(">HHI32s", 0x111, 0x8003, 0, name))
        version, code, self.status = struct.unpack(">HHI", self.get(8))
        self.device = self.get(312) if not self.status else b""
        self.number, self.answers, self.change = 0, {}, threading.Condition()
        self.kind, self.ended = {}, False
        if not self.status:
            threading.Thread(target=self.listen, daemon=True).start()

    def get(self, n):
        data = b""
        while len(data) < n:
            part = self.socket.recv(n - len(data))
            if not part:
                raise ConnectionError
            data += part
        return data

    def listen(self):
        try:
            while True:
                head = struct.unpack(">IIIIIiIII12x", self.get(48))
                now = time.perf_counter()
                number, status, length, packets = head[1], head[5], head[6], head[8]
                more = b""
                if head[0] == 3:
                    more = self.get(length) if self.kind[number] == "in" else \
                        self.get(16 * packets) if self.kind[number] == "sound" and not status else b""
                with self.change:
                    self.answers[number] = (now, status, length, more)
                    self.change.notify_all()
        except OSError:
            pass
        with self.change:
            self.ended = True
            self.change.notify_all()

    def submit(self, kind, endpoint, data=b"", length=0, packets=(), setup=bytes(8)):
        self.number += 1
        self.kind[self.number] = kind
        size = length if kind == "in" else length or len(data)
        head = struct.pack(">IIIIIIIIII8s", 1, self.number, 1 << 16 | 1, kind == "in", endpoint, 0, size, 0,
                           len(packets) if kind == "sound" else 0, 1, setup)
        rows, at = b"", 0
        for n in packets:
            rows += struct.pack(">IIII", at, n, 0, 0)
            at += n
        self.socket.sendall(head + data + rows)
        return self.number

    def answer(self, number, seconds=3):
        with self.change:
            if not self.change.wait_for(lambda: number in self.answers or self.ended, seconds):
                return None
            return self.answers.get(number)

    def ask(self, kind, request, value=0, index=0, length=255, data=b""):
        """A question to the card: its answer, or the number of the error."""
        setup = struct.pack("<BBHHH", kind, request, value, index, length if kind & 128 else len(data))
        way = "in" if kind & 128 else "out"
        found = self.answer(self.submit(way, 0, data, length if way == "in" else 0, setup=setup))
        return None if not found else found[1] if found[1] else found[3] if way == "in" else found[2]

    def unlink(self, number):
        self.number += 1
        self.kind[self.number] = "unlink"
        self.socket.sendall(struct.pack(">IIIIII24x", 2, self.number, 1 << 16 | 1, 0, 0, number))
        return self.answer(self.number)[1]


def descriptors(data):
    found = []
    while data:
        found.append(data[:data[0]])
        data = data[data[0]:]
    return found


def port_of(app, console):
    for _ in range(100):
        if found := re.findall(r"own output: port (\d+)", text(console)):
            return int(found[-1])
        time.sleep(0.1)
    raise TimeoutError("no port")


def sound(n, start):
    """Stereo, 24 bit in 32, every sample another value."""
    k = np.arange(start, start + n, dtype=np.int64)
    both = np.stack([(k * 2 + 1) % (1 << 20) + 1, -((k * 2 + 2) % (1 << 20)) - 1], 1)
    return both.astype(np.int32)


def main():
    app = Run("usb", 207, channels=0, send=207, latency=20)
    app.settings["size"] = 2
    app.settings["tx"].update(windows="own", ms=5)
    app.save()
    app.env["TONEWIRE_USBIP"] = os.path.join(run.BUILD, "plug.exe")
    console = app.receiver(60)
    app.wait(console, "sending: own clock")
    port = port_of(app, console)
    time.sleep(0.5)
    with open(os.path.join(app.dir, "plug.txt")) as file:
        line = file.readline().strip()
    check(line == f"--tcp-port {port} attach --remote 127.0.0.1 --bus-id 1-1 --once --terse --receive-mode "
          "low-latency", "asks the driver to plug it in", line)
    check(Usb(port, b"9-9").status == 1, "another device does not exist here")

    usb = Usb(port)
    check(usb.status == 0 and struct.unpack(">I", usb.device[296:300])[0] == 3, "plugged in, high speed")
    device, head = usb.ask(128, 6, 0x100, length=18), usb.ask(128, 6, 0x200, length=9)
    whole = usb.ask(128, 6, 0x200, length=struct.unpack("<H", head[2:4])[0])
    rows = descriptors(whole)
    kinds = [r[1] for r in rows]
    check(len(device) == 18 and len(whole) == struct.unpack("<H", whole[2:4])[0] and
          kinds == [2, 11, 4, 36, 36, 36, 36, 4, 4, 36, 36, 5, 37], "describes itself", kinds)
    sizes = sum(len(r) for r in rows[3:7])
    check(struct.unpack("<H", rows[3][6:8])[0] == sizes, "the lengths are right")
    names = [usb.ask(128, 6, 0x300 + i) for i in (1, 2, 3, 4)]
    check(names[1][2:].decode("utf-16-le") == "Tonewire", "has the name Tonewire")
    check(usb.ask(0, 9, 1) == 0 and usb.ask(128, 8, length=1) == b"\1", "can be switched on")
    rates = struct.unpack("<HIII", usb.ask(0xA1, 2, 0x100, 0x100, 14))
    check(rates == (1, 48000, 48000, 0) and usb.ask(0xA1, 1, 0x100, 0x100, 4) == struct.pack("<I", 48000) and
          usb.ask(0xA1, 1, 0x200, 0x100, 1) == b"\1", "48 kHz and nothing else", rates)
    other = [usb.ask(0x21, 1, 0x100, 0x100, data=struct.pack("<I", 44100)), usb.ask(128, 6, 0x0F00),
             usb.ask(0xC0, 0x20)]
    check(other == [STALL] * 3, "says no to what it does not know", other)

    ears = Listener(app)
    usb.ask(1, 11, 1, 1)
    sent, queue, late = 0, [], []
    begin = time.perf_counter()
    for k in range(800):  # 10 ms each, always 3 ahead, as Windows does it
        x = sound(480, sent)
        queue.append((usb.submit("sound", 1, (x << 8).tobytes(), packets=[48] * 80), sent))
        sent += 480
        if len(queue) == 3:
            number, _ = queue.pop(0)
            when, status, length, _ = usb.answer(number)
            late.append(when - begin - k * 0.01)
            if status or length != 3840:
                check(False, "every packet is confirmed", (status, length))
    pace = np.polyfit(np.arange(len(late)), late, 1)[0] / 0.01 * 1e6
    spread = np.ptp(late) * 1000
    check(abs(pace) < 60 and spread < 30, "sets the pace", f"{pace:+.1f} ppm, {spread:.1f} ms")
    last = queue[-1][0]
    check(usb.unlink(last) == RESET and usb.unlink(last) == 0, "can be called back")
    usb.ask(1, 11, 0, 1)
    time.sleep(0.7)
    usb.ask(1, 11, 1, 1)
    for k in range(40):
        usb.answer(usb.submit("sound", 1, (sound(480, 0) << 8).tobytes(), packets=[48] * 80))
    time.sleep(0.3)
    heard, came, holes = ears.sound()
    x = np.round(heard * 8388608).astype(np.int64)
    at = np.nonzero(x[:, 0])[0][0] + 48  # the first millisecond is faded in
    begun = (x[at, 0] - 2) // 2
    good = sound(sent - 480 - begun, begun)
    check(0 < begun <= 96 and np.array_equal(x[at:at + len(good)], good), "every sample arrives, bit for bit",
          f"{len(good)} samples, {begun} left out at the beginning")
    after = x[at + len(good) + 24000:]  # the one that was called back may have been played
    check(np.any(after) and holes == 0, "after a pause it goes on", f"{holes} packets missing")

    usb.socket.sendall(struct.pack(">IIIIIIIIII8x", 1, 9999, 1, 0, 1, 0, 1 << 30, 0, 80, 1))
    check(usb.answer(9999) is None and usb.ended, "nonsense ends the connection")
    again = Usb(port)
    check(again.ask(128, 6, 0x100, length=18) == device, "and it can be plugged in again")
    again.socket.close()
    app.settings["tx"]["windows"] = ""
    app.save()
    app.wait(console, "sound of Windows: off", 10)
    try:
        socket.create_connection(("127.0.0.1", port), 1)
        check(False, "switched off, nobody listens any more")
    except OSError:
        check(True, "switched off, nobody listens any more")
    app.finish()
    print(f"{results.count(True)} passed, {results.count(False)} failed")
    sys.exit(0 if all(results) else 1)


if __name__ == "__main__":
    main()
