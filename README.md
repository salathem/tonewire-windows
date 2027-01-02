# Tonewire for Windows

A sound card for your network cable. Audio programs on a Windows PC can use sound that a mixing console or another computer sends over the network, and send their own.

![The window with eight channels: on the left what goes out, on the right what comes in](docs/8-channels-light.png)

**[Download the installer](https://github.com/salathem/tonewire-windows/releases/latest)** · [tonewire.org](https://tonewire.org) · [Tonewire for macOS](https://github.com/salathem/tonewire-macos) · [The rules behind it](https://github.com/salathem/tonewire)

- **An ASIO device with 2, 4, 8, 16, 32 or 64 inputs and outputs** for every audio program that knows ASIO.
- **Receives AES67 streams** (48 kHz, L24 or L16, 1 to 8 channels, packets of 1 ms) and finds announced ones by itself.
- **Sends** the outputs as streams of up to 8 channels. This is off until somebody turns it on.
- **Sends what other programs play in Windows**, if you want that, also from programs that do not know ASIO.
- **Runs by itself.** Set it up once. It starts with Windows, connects again after a pulled cable, follows a sender that moves or changes its channels, and opens again what is stuck.
- **Says what is wrong**, and what to do about it. English and German, as Windows itself.

## Is it ready?

**It is an early version.** It has been tested between one Mac and one PC, and it has received from one mixing console. Please try it yourself before you rely on it at an event.

| Measured | Result |
|---|---|
| Mac to PC and PC to Mac at the same time, 8 channels each way, 42 minutes, latency 20 ms | No packet lost, none late, no dropout |
| Mixing console to a PC with Windows 10, 2 channels, about an hour | 3.8 million packets, none lost. When the console started again, the sound came back by itself |
| The same PC after a fast start of Windows, seen once | Its USB network adapter passed on no stream at all, see [below](#good-to-know). Unplugged and plugged in again: sound after 4 seconds, 20 152 packets counted, none lost |
| 64 channels each way inside one PC | Every channel bit-exact |
| The sound of Windows, sent for 10 minutes inside one PC with Windows 11 | No gap. 36 ms from the program to the network, with 10 ms latency for sending |
| Cable out and in again | Sound back about 5 seconds after the port was ready |

Everything that was measured, also what went wrong: [IMPLEMENTATIONS](https://github.com/salathem/tonewire/blob/main/IMPLEMENTATIONS.md).

**Not tested:** Dante and RAVENNA devices, sending to a console, the sound of Windows on Windows 10, more than 8 channels over a real network, Windows on ARM. The question in new networks was tested with pretended networks and in one real one, not yet by carrying a PC to another place. Nobody has certified it, and it does not claim to conform to AES67.

## Install

You need Windows 10 (1809 or later) or Windows 11, 64 bit, and a network cable. Wi-Fi is not suitable.

1. Download `Tonewire-…-setup.exe` from the [latest release](https://github.com/salathem/tonewire-windows/releases/latest).
   Your browser may hold the file back and say that it is not commonly downloaded. That is true: Tonewire is new, and the file is [not signed yet](docs/code-signing-policy.md). Open the list of downloads, choose **Keep** in the menu of the file, and confirm.
2. Close your audio programs and open the file.
3. Windows says **"Windows protected your PC"** and names an unknown publisher, for the same reason. Choose **More info**, then **Run anyway**. If you would rather check the file first, see below.
4. Choose the number of channels and the network port with the cable.
5. On the right, choose **Add a stream …**. Announced streams appear by themselves, sometimes only after a minute.
6. In your audio program, choose **Tonewire** as the ASIO device.

If **Smart App Control** is on (Windows 11), it blocks every program without a signature, and there is no exception for single programs. Then Tonewire does not work on that PC. We do not advise turning it off for this.

**What the installer changes:** it copies the program to `C:\Program Files\Tonewire`, registers the ASIO driver, starts Tonewire with Windows (you can untick that), adds an entry to the start menu, and adds one firewall rule: only this program, only UDP ports 5004, 9875, 319 and 320, only from the local network, only incoming. Tonewire has no driver in the kernel, no account, no update service, and nothing is sent to us, see [privacy](docs/code-signing-policy.md#privacy).

**To remove it:** Windows Settings, Apps, Tonewire. Your settings stay in `%LOCALAPPDATA%\Tonewire` until you delete that folder.

### Check the file

The release shows the SHA-256 of the installer. In PowerShell:

```powershell
Get-FileHash .\Tonewire-2.8.1-setup.exe
```

The installer is built by GitHub from this source, not on somebody's PC, and installed, used and removed on two fresh Windows computers before it is published. With the [GitHub CLI](https://cli.github.com) you can check that it really comes from there:

```powershell
gh attestation verify .\Tonewire-2.8.1-setup.exe --repo salathem/tonewire-windows
```

## Good to know

**Latency.** The default for receiving is 50 ms. For a livestream take 200 ms, for hearing yourself as little as your PC allows (3 ms is the smallest). If the window counts *late* packets, take more. Against *lost* packets, a higher latency does not help: check the cable, the switch, and what else keeps the PC busy.

**Sending in somebody else's network.** Ask first. In each new network, Tonewire asks you whether to send there, and nothing goes out before you say yes. It listens before it sends, never uses an address that is taken, never sends over Wi-Fi, and never becomes the clock of the network. But your streams still use the bandwidth of others.

**Sound of Windows.** Some programs do not know ASIO, a browser for example. In the settings, choose at *Sound of Windows* the output where they play. Tonewire then sends that on outputs 1 and 2, and it still comes out there. A program that plays into the card itself goes first: until it ends, the sound of Windows is not sent.

- **Every sound on that output goes out**, also the one of a new mail. Turn such sounds off, or let them play on another output.
- As soon as a program plays into the ASIO card, only that one is sent. 2 seconds after it has become quiet, Windows comes again.
- You cannot listen over the output that is being sent, or the sound would go around in circles. If another program plays on that output what Tonewire receives, the same happens, so avoid that.
- If the sound card has a volume control of its own, as many headsets do, its volume does not change what is sent. Otherwise it does.

**A PC that never moves** does not need the question. Right-click the icon next to the clock and untick *Ask first in new networks*. Then Tonewire sends at once in every network, also before it knows which one it is. “Not here” still counts.

**Turn off fast startup** on a PC that has to work by itself. With it, “Shut down” does not really switch Windows off, and a network adapter may not survive that: on one PC, a USB adapter once passed on everything except the streams. After three full starts, it worked each time. Tonewire notices it and says so. What helps at once: unplug the adapter and plug it in again. What helps for good: in the power options of Windows, under “Choose what the power buttons do”, untick “Turn on fast startup”.

**Restart Tonewire** is in the same menu. Between two programs on one PC, the sound paused for 0.7 seconds. How long a mixing console takes has not been measured.

**Another port than 5004.** The firewall rule does not cover it. Add your own, in PowerShell as administrator:

```powershell
New-NetFirewallRule -DisplayName 'Tonewire 5006' -Direction Inbound -Action Allow -Protocol UDP -LocalPort 5006 -RemoteAddress LocalSubnet -Program 'C:\Program Files\Tonewire\Tonewire.exe'
```

**Something does not work?** The window says why; click on the title of a field for the whole sentence. The log is under *About Tonewire* in the menu of the icon next to the clock. Then open an [issue](https://github.com/salathem/tonewire-windows/issues), without private addresses and names.

## Build it yourself

You need Windows and Visual Studio 2022 or its Build Tools with C++. Nothing else has to be installed or downloaded.

```
build.cmd                              puts Tonewire.exe, Tonewire_asio.dll and the test programs into build\
iscc installer\tonewire.iss            the installer, with Inno Setup 6
```

[CONTRIBUTING](CONTRIBUTING.md) explains the tests. [docs/architecture](docs/architecture.md) explains how it works.

| Folder | What it is |
|---|---|
| `app` | The window, the icon next to the clock, listening to single channels, the sound of Windows |
| `net` | Finding, receiving and sending streams, following a clock |
| `core` | Settings, and the memory that the app shares with the driver |
| `driver` | The ASIO driver, as thin as possible |
| `installer` | The description of the installer |
| `tests` | Test programs and test cases, all inside one computer |
| `third_party` | [cwASIO](https://github.com/s13n/cwASIO) (MIT), unchanged |

## Code signing policy

The releases are not signed yet. [Code signing policy and privacy](docs/code-signing-policy.md) says what is planned, who decides, and what Tonewire sends into your network.

## Trademarks and license

ASIO is a registered trademark of Steinberg Media Technologies GmbH. Dante is a trademark of Audinate. Windows is a trademark of Microsoft. This project is not made, endorsed or certified by any of them or by the AES. The driver uses cwASIO and contains no file from Steinberg's SDK.

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE).
