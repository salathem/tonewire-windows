# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 The Tonewire authors

# Opens the ASIO driver the way Audacity 4 does: through its own PortAudio library.
# Reads the inputs, sends nothing, changes nothing.
#   python tests/portaudio.py [name=Tonewire] [seconds=5] [samplerate=48000] [format=float|int32|int24|int16]
import ctypes as c
import math
import os
import sys
import time


class Dev(c.Structure):
    _fields_ = [("v", c.c_int), ("name", c.c_char_p), ("api", c.c_int), ("inputs", c.c_int),
                ("outputs", c.c_int), ("li", c.c_double), ("lo", c.c_double), ("hi", c.c_double),
                ("ho", c.c_double), ("rate", c.c_double)]


class Api(c.Structure):
    _fields_ = [("v", c.c_int), ("type", c.c_int), ("name", c.c_char_p), ("n", c.c_int), ("di", c.c_int),
                ("do", c.c_int)]


class Par(c.Structure):
    _fields_ = [("dev", c.c_int), ("channels", c.c_int), ("fmt", c.c_ulong), ("lat", c.c_double),
                ("extra", c.c_void_p)]


name = sys.argv[1] if len(sys.argv) > 1 else "Tonewire"
seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 5
rate = float(sys.argv[3]) if len(sys.argv) > 3 else 48000
fmt = sys.argv[4] if len(sys.argv) > 4 else "float"

folder = r"C:\Program Files\Audacity 4\bin"
os.add_dll_directory(folder)
p = c.CDLL(os.path.join(folder, "portaudio_x64.dll"))
p.Pa_GetDeviceInfo.restype = c.POINTER(Dev)
p.Pa_GetHostApiInfo.restype = c.POINTER(Api)
p.Pa_GetErrorText.restype = c.c_char_p
p.Pa_OpenStream.argtypes = [c.POINTER(c.c_void_p), c.POINTER(Par), c.POINTER(Par), c.c_double, c.c_ulong,
                            c.c_ulong, c.c_void_p, c.c_void_p]
for f in ("Pa_StartStream", "Pa_StopStream", "Pa_CloseStream"):
    getattr(p, f).argtypes = [c.c_void_p]
p.Pa_IsFormatSupported.argtypes = [c.POINTER(Par), c.POINTER(Par), c.c_double]


def text(e):
    return p.Pa_GetErrorText(e).decode()


e = p.Pa_Initialize()
print("init", e, text(e))
choice = None
for i in range(p.Pa_GetDeviceCount()):
    d = p.Pa_GetDeviceInfo(i).contents
    if p.Pa_GetHostApiInfo(d.api).contents.name.decode() == "ASIO":
        device = d.name.decode(errors="replace")
        print(f"  {i}: {device} in {d.inputs} out {d.outputs} {d.rate:.0f} Hz")
        if device == name:
            choice = i
if choice is None:
    print("NOT IN THE LIST:", name)
    p.Pa_Terminate()
    sys.exit(1)

d = p.Pa_GetDeviceInfo(choice).contents
sample_format = {"float": 1, "int32": 2, "int24": 4, "int16": 8}[fmt]
channels = min(d.inputs, 2)
par = Par(choice, channels, sample_format, 0.1, None)
r = p.Pa_IsFormatSupported(c.byref(par), None, rate)
print("format", fmt, rate, r, text(r))

calls = [0]
peak = [0.0]
status = [0]


@c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p, c.c_ulong, c.c_void_p, c.c_ulong, c.c_void_p)
def cb(data_in, data_out, n, when, flags, user):
    calls[0] += 1
    status[0] |= flags
    if fmt == "float":
        samples = (c.c_float * (n * channels)).from_address(data_in)
        peak[0] = max(peak[0], max(map(abs, samples)))
    if fmt == "int16":
        samples = (c.c_int16 * (n * channels)).from_address(data_in)
        peak[0] = max(peak[0], max(map(abs, samples)) / 32768)
    return 0


s = c.c_void_p()
r = p.Pa_OpenStream(c.byref(s), c.byref(par), None, rate, 0, 0, cb, None)
print("open", r, text(r))
if r == 0:
    r = p.Pa_StartStream(s)
    print("start", r, text(r))
    time.sleep(seconds)
    p.Pa_StopStream(s)
    p.Pa_CloseStream(s)
    level = 20 * math.log10(peak[0]) if peak[0] else -200
    print(f"calls {calls[0]}, peak {level:.1f} dBFS, status flags {status[0]}")
p.Pa_Terminate()
