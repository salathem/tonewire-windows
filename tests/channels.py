# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 The Tonewire authors

# Which tone arrives on which input? Reads all inputs of the installed ASIO driver the way Audacity 4 does
# (through its PortAudio) and reports pitch, level and breaks for each channel. Changes nothing.
# With "play" it also puts its own tones on the outputs (350, 450 ... Hz, -30 dBFS). They go into the
# network only if sending is turned on in Tonewire.
#   python tests/channels.py [seconds=10] [first pitch=300] [step=100] [play]
#   python tests/channels.py selftest
#   python tests/channels.py wait <seconds> <patience>
#       plays, waits for the tones of the other side and measures 10 s at a time
import ctypes as c
import os
import sys
import time

import numpy as np

RATE = 48000


def measure(x):
    """Pitch in Hz, level in dBFS (peak of the sine), number of breaks.

    A sine follows from its two last values, a break does not.
    """
    n = len(x)
    peak = float(np.max(np.abs(x)))
    if peak < 1e-5:
        return 0.0, -120.0, 0
    s = np.abs(np.fft.rfft(x * np.hanning(n)))
    k = int(np.argmax(s[1:-1])) + 1
    a, b, d = np.log(s[k - 1:k + 2] + 1e-30)
    f = (k + 0.5 * (a - d) / (a - 2 * b + d)) * RATE / n
    amp = np.sqrt(2 * np.mean(x ** 2))
    r = np.abs(x[2:] - 2 * np.cos(2 * np.pi * f / RATE) * x[1:-1] + x[:-2])
    at = np.flatnonzero(r > amp * 0.02)
    breaks = int(np.sum(np.diff(at) > 480) + 1) if len(at) else 0
    return f, 20 * np.log10(amp), breaks


def report(x, first, step):
    good = 0
    for ch in range(x.shape[1]):
        f, level, breaks = measure(x[:, ch])
        want = first + ch * step
        ok = abs(f - want) < 1 and breaks == 0
        good += ok
        print(f"  Input {ch + 1}: {f:7.1f} Hz (expected {want:.0f}), {level:6.1f} dBFS, "
              f"{breaks} breaks  {'good' if ok else 'DIFFERENT'}")
    print(f"{good} of {x.shape[1]} channels good")
    return good == x.shape[1]


class Card:
    """All inputs and outputs of the installed driver. Chunks of the input come out of take()."""

    def __init__(self, play=False, name="Tonewire"):
        folder = r"C:\Program Files\Audacity 4\bin"
        os.add_dll_directory(folder)
        self.p = p = c.CDLL(os.path.join(folder, "portaudio_x64.dll"))

        class Dev(c.Structure):
            _fields_ = [("v", c.c_int), ("name", c.c_char_p), ("api", c.c_int), ("inputs", c.c_int),
                        ("outputs", c.c_int), ("li", c.c_double), ("lo", c.c_double), ("hi", c.c_double),
                        ("ho", c.c_double), ("rate", c.c_double)]

        class Api(c.Structure):
            _fields_ = [("v", c.c_int), ("type", c.c_int), ("name", c.c_char_p), ("n", c.c_int),
                        ("di", c.c_int), ("do", c.c_int)]

        class Par(c.Structure):
            _fields_ = [("dev", c.c_int), ("channels", c.c_int), ("fmt", c.c_ulong), ("lat", c.c_double),
                        ("extra", c.c_void_p)]

        p.Pa_GetDeviceInfo.restype = c.POINTER(Dev)
        p.Pa_GetHostApiInfo.restype = c.POINTER(Api)
        p.Pa_GetErrorText.restype = c.c_char_p
        p.Pa_OpenStream.argtypes = [c.POINTER(c.c_void_p), c.POINTER(Par), c.POINTER(Par), c.c_double,
                                    c.c_ulong, c.c_ulong, c.c_void_p, c.c_void_p]
        for f in ("Pa_StartStream", "Pa_StopStream", "Pa_CloseStream"):
            getattr(p, f).argtypes = [c.c_void_p]
        p.Pa_Initialize()

        def info(i):
            return p.Pa_GetDeviceInfo(i).contents

        dev = [i for i in range(p.Pa_GetDeviceCount())
               if p.Pa_GetHostApiInfo(info(i).api).contents.name == b"ASIO" and info(i).name == name.encode()]
        if not dev:
            p.Pa_Terminate()
            sys.exit(f"ASIO device {name} not found")
        # This PortAudio does not open ASIO devices when it lists them
        # and says 2 channels until somebody asks for the sample rate.
        listed = info(dev[0]).inputs
        hz = c.c_double()
        p.PaAsio_GetDeviceCurrentSampleRate.argtypes = [c.c_int, c.POINTER(c.c_double)]
        p.PaAsio_GetDeviceCurrentSampleRate(dev[0], c.byref(hz))
        self.n = n = info(dev[0]).inputs
        print(f"listed with {listed} inputs, asked: {n} inputs, {hz.value:.0f} Hz")
        self.flags = 0
        self.parts = parts = []
        par_in, par_out = Par(dev[0], n, 1, 0.1, None), Par(dev[0], n, 1, 0.1, None)
        # All pitches are multiples of 50 Hz, so 960 samples repeat without a seam.
        k = np.arange(960 * 12) / RATE
        tones = [10 ** (-30 / 20) * np.sin(2 * np.pi * (350 + 100 * i) * k) for i in range(n)]
        raw = np.stack(tones, 1).astype(np.float32).tobytes()
        at = [0]
        frame = n * 4

        @c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p, c.c_ulong, c.c_void_p, c.c_ulong, c.c_void_p)
        def cb(data_in, data_out, count, when, flags, user):
            parts.append(c.string_at(data_in, count * frame))
            self.flags |= flags
            if data_out:
                c.memmove(data_out, raw[at[0] * frame:(at[0] + count) * frame], count * frame)
                at[0] = (at[0] + count) % 960
            return 0

        self.cb = cb
        self.s = c.c_void_p()
        r = p.Pa_OpenStream(c.byref(self.s), c.byref(par_in), c.byref(par_out) if play else None, RATE, 0, 0,
                            cb, None)
        if r:
            e = p.Pa_GetErrorText(r).decode()
            p.Pa_Terminate()
            sys.exit(e)
        p.Pa_StartStream(self.s)

    def take(self, seconds):
        time.sleep(seconds)
        k = len(self.parts)
        x = b"".join(self.parts[:k])
        del self.parts[:k]
        return np.frombuffer(x, np.float32).reshape(-1, self.n).astype(float)

    def close(self):
        self.p.Pa_StopStream(self.s)
        self.p.Pa_CloseStream(self.s)
        self.p.Pa_Terminate()


def now():
    return time.strftime("%H:%M:%S")


def wait(seconds, patience):
    """Plays from now on. Once a tone is on every input: skip 2 s,
    then judge 10 s at a time until the time is up or the tones end."""
    k = Card(True)
    print(now(), f"{k.n} channels, plays 350 Hz and higher", flush=True)
    end = time.time() + patience
    good = bad = 0

    def there(x):
        return len(x) and min(measure(x[:, i])[1] for i in range(k.n)) > -40

    while time.time() < end and not there(k.take(1)):
        pass
    if time.time() >= end:
        k.close()
        sys.exit("no tones came")
    print(now(), "tones are here", flush=True)
    k.take(2)
    begin = time.time()
    while time.time() - begin < seconds:
        x = k.take(10)
        if not there(x[-RATE:]):
            print(now(), "tones are gone")
            break
        m = [measure(x[:, i]) for i in range(k.n)]
        ok = all(abs(f - 300 - 100 * i) < 1 and not b for i, (f, level, b) in enumerate(m))
        good += ok
        bad += not ok
        if not ok or good == 1:
            print(now(), "good     " if ok else "DIFFERENT",
                  " ".join(f"{f:.1f}Hz/{level:.1f}dB/{b}" for f, level, b in m), flush=True)
    print(now(), f"{good} 10 s blocks good, {bad} different, status flags {k.flags}", flush=True)
    time.sleep(20)
    k.close()
    return bad == 0 and good > 0


def selftest():
    t = np.arange(5 * RATE) / RATE
    x = np.stack([10 ** (-30 / 20) * np.sin(2 * np.pi * (300 + 100 * i) * t) for i in range(8)], 1)
    x = np.round(x * 2 ** 23) / 2 ** 23
    good = report(x, 300, 100)
    y = x.copy()
    y[:, [2, 5]] = y[:, [5, 2]]
    y[100000:100096, 7] = 0
    swapped = [measure(y[:, i]) for i in range(8)]
    ok = (good and abs(swapped[2][0] - 800) < 1 and abs(swapped[5][0] - 500) < 1 and swapped[7][2] >= 1
          and swapped[0][2] == 0)
    print("selftest", "passed" if ok else "FAILED")
    return ok


def main(a):
    if a[:1] == ["selftest"]:
        sys.exit(not selftest())
    if a[:1] == ["file"]:
        x = np.fromfile(a[1], np.int32).reshape(-1, int(a[2])) / 2.0 ** 31
        x = x[RATE // 2:]
        print(f"{len(x) / RATE:.1f} s, {x.shape[1]} inputs")
        sys.exit(not report(x, 300, 100))
    if a[:1] == ["wait"]:
        sys.exit(not wait(float(a[1]), float(a[2])))
    play = "play" in a
    a = [x for x in a if x != "play"]
    k = Card(play)
    k.take(0.5)
    x = k.take(float(a[0]) if a else 10)
    k.close()
    print(now(), f"{len(x) / RATE:.1f} s, {x.shape[1]} inputs")
    first = float(a[1]) if len(a) > 1 else 300
    step = float(a[2]) if len(a) > 2 else 100
    sys.exit(not report(x, first, step))


if __name__ == "__main__":
    main(sys.argv[1:])
