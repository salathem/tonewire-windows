# Contributing

**Something does not work, or a device behaves differently?** Open an issue. Measurements help most. Remove private addresses and names first.

**The rules are not in this project.** They are in the [Tonewire specification](https://github.com/salathem/tonewire). If Tonewire should behave differently in the network, the rule comes first.

## Tests

Build first (`build.cmd`). All tests stay inside your computer, on 127.0.0.1, and do not disturb a Tonewire that is in use.

| Command | What it checks | Needs |
|---|---|---|
| `build\unit.exe` | Rules that need no network | – |
| `python tests\words.py` | Every text exists in both languages | Python |
| `python tests\run.py --all` | 96 cases: receiver, sender and driver against lost, late, swapped, wrong and foreign packets, drifting clocks, crashes, every order of starting. About 8 minutes | NumPy |
| `python tests\window.py` | Uses the window like a person would, and stops threads to see it recover. About five minutes | NumPy, Pillow |
| `python tests\windows.py` | Sends the sound of Windows, played at -90 dBFS, far below what can be heard. Nothing else should play meanwhile. About a minute | NumPy, a sound output |
| `python tests\usb.py` | Plays the part of Windows at the pretended USB card, also with nonsense. Half a minute | NumPy |
| `tests\installer.ps1` | Installs, updates and removes for real. **Only on a computer you can throw away** | GitHub runs it for you |

`run.py` measures in real time. Close programs that use much of the processor, or cases may fail for no reason.

## What a change needs

- **A test.** Then break the code on purpose and see the test fail. A test that never fails proves nothing.
- **Names and comments in English,** short sentences, the reason instead of the obvious. `clang-format` with the settings of this project.
- **Texts of the window** in English in the code, `tr(L"…")`, and in German in `app/german.cpp`.
- **The two lines about the license** at the top of every file.
- **Your sign-off** (`git commit -s`). By that you state, under the [Developer Certificate of Origin](https://developercertificate.org), that you may give the change under the Apache License 2.0.

No code under a copyleft license (GPL, AGPL), no file from Steinberg's SDK, and nothing taken from inside closed software.

## Rules that keep sound running

- The threads for sound take no lock, wait for nothing and allocate no memory.
- Everything from the network is untrusted. Damaged packets must never crash anything.
- Tonewire only listens to the clock of a network. It never sends a PTP message.
- Sending is off until somebody turns it on, and it listens before the first packet.
- Sound begins and ends with a fade. A wrong format stays silent.

## Publish a version

Change `app/version.h` and `CHANGELOG.md`, then push a tag like `v2.5.0`. GitHub builds it, tests the installer on fresh computers, and publishes exactly that file. Published versions are never changed.
