# How it works

```
 network                Tonewire.exe                 shared memory            audio program
─────────►  receiver ──► one common time line ──►  inputs, 1 s ring  ──►  Tonewire_asio.dll ──► inputs
◄─────────  sender  ◄──  the same time line   ◄──  outputs, 1 s ring ◄──  (one per program) ◄── outputs
```

**The app does everything that has to do with the network. The driver does nothing but copy.** So a network problem cannot stop an audio program, several programs can use the card at the same time, and the app can crash and come back while the program keeps running.

## The parts

- **`Tonewire.exe`** starts itself a second time (`--work`). The first process only watches the second one and starts it again if it crashes, or if it asks for it. If it crashes again and again, the pauses get longer.
- **The shared memory** (`core/shared.h`) holds one second of sound for every input and output, in blocks of 1 ms, and next to each block which millisecond it is. Whoever reads sees whether the block is the one it wants. Nobody waits for anybody.
- **The driver** (`driver/driver.cpp`) reads as far behind the time line as the latency says, and calls the audio program. If the app is missing, the clock goes on and there is silence.
- **The receiver** (`net/receiver.cpp`) puts each packet where its timestamp belongs. Order does not matter, and a packet that comes twice changes nothing. A missing packet leaves a gap that is faded, not a click.
- **The sender** (`net/sender.cpp`) reads the outputs behind the time line, by its own latency, and sends one packet per stream and millisecond. If it was held up, it catches up in small groups. After more than 100 ms it jumps instead.
- **The gate** (`net/gate.cpp`) decides whether to send in this network, see [below](#in-which-networks-it-sends).
- **The watcher** (`net/watcher.cpp`) opens again what is stuck, see [below](#when-something-is-stuck).
- **Announcements** (`net/sap.cpp`) are read with tolerance and written strictly. `net/follow.cpp` finds a stream again that has moved.
- **The window** (`app/ui.cpp`, `app/draw.cpp`) uses ordinary controls of Windows, so the keyboard and screen readers can find them, and draws them with Direct2D.

## The clock

There is one time line, and it never stops. It follows, in this order: the clock of the network (PTP) while Tonewire sends, the first stream that arrives, the clock of the PC. When the source changes, it never jumps by more than a millisecond. Audio programs run with it, so nothing is resampled and every sample arrives as it was sent.

Because there is only one time line, streams from devices without a common clock drift against each other. The one that Tonewire does not follow is shifted now and then, which can be heard as a short gap.

Tonewire only listens to PTP. It never sends any, not even a question, so it cannot become the clock of a network by surprise.

## The sound of Windows

Programs that do not know ASIO play on an output of Windows. Tonewire can send that, too (`app/windows.cpp`), if the user chooses an output. Nothing else changes: it counts as one more program at the card, and only one of them is sent at a time.

- **An ordinary output** is listened to where its programs are already mixed. That output has a clock of its own, so the sound is made faster or slower by a few millionths (`core/glide.cpp`), and no sample is left out or repeated. What else that adds to the sound is 107 dB below it or less.
- **“Tonewire” as an output of its own** (`app/usbcard.cpp`) is being tried, and only there in tests. The installed program does not offer it. Tonewire pretends to be a USB sound card, and says so in the language in which USB devices are passed through a network (USB/IP), only inside this PC. The driver of [usbip-win2](https://github.com/vadimgrn/usbip-win2) plugs it in, and Windows uses its own driver for USB sound cards. This card runs on the time line, so nothing is converted and every sample arrives as it was played. Tonewire contains no part of that driver and does not install it. Before this can be released, the card needs a product number of its own; the one it has now is only for tests. And on Windows Server 2022, 10 ms of sound came twice in some runs, within a second after the first program began to play; we do not know why yet. We looked at how [usbip-audio](https://github.com/network-audio/usbip-audio) does it, and use none of its code.
- **Never in circles:** one cannot listen over the output that is sent, and our own output is not in that list at all.

## In which networks it sends

A laptop that sends at home must not do so by itself in the next theatre. So the user answers once in each network.

- **What a network is:** the hardware address of the router and the address range, kept as a check number. Without a router, it is the address of the PC itself, and such an answer never counts in a network with a router. Virtual routers have the same hardware address everywhere, so there the address of the PC has to fit as well.
- **The lock sits at the exit.** The sender asks the gate before every packet. A permission runs out after 3 seconds and is renewed every 50 ms. So nothing goes out if the PC was asleep, or if the part that decides hangs.
- **A cable that was out for less than a minute** with the same address afterwards goes on at once, because a loose plug must not cost sound. If another router answers, it stops then.
- **A router that fails** while the cable stays in changes nothing. After a restart without it, Tonewire asks.
- **Leaving:** if the user says no, the streams are withdrawn first. In a network without an answer, not even that goes out.

- **Without the question:** the user can switch it off for a PC that never moves. Then every network is fine, also one that is not recognized yet. Only where somebody has said no in the same address range does it look first which network it is.
- **The router comes last:** if the PC is on before the router, Windows gives itself an address (169.254.x.x). Nobody is asked about that one, and as soon as the known router answers, Tonewire sends where it did before, without listening again.

127.0.0.1 needs no answer, because it never leaves the PC. Tests describe a network in a file (`TONEWIRE_NETWORK`).

## When something is stuck

Most things repair themselves where they happen: a missing stream is joined again every 3 seconds, after a minute every 15, and the clock of the network every 5. The watcher is for the rest, for what should not happen. It looks once a second, only reads, and follows a plain rule that can be tested without a network:

| What | Patience |
|---|---|
| Recognizing the network, with an address | 90 s |
| Listening whether the address is free | 18 s longer than it should take |
| Waiting for the first clock | 30 s |
| Sending, but no packet goes out | 5 s |
| Sending with errors | 10 s |
| Windows does not let us join | 15 s |
| The engine gives no sign of life | 10 s |

First it opens only that part again. If that did not help, the program ends and the guard starts it again: that gets rid of everything that hangs, and the shared memory with the sound stays. It waits 30 seconds, 2 minutes, and then always 10 minutes. If something changes in the network, it tries earlier.

It never touches what runs, and it keeps off where a person has to act: an open question, “Not here”, no cable, no address, an address in use, Wi-Fi. If some other sound still runs, it does not start the program again. No stream is withdrawn before a restart, so that receivers keep it.

## What we learned about Windows

- **Fast startup can make a network adapter deaf.** Seen on 31 December 2026 with a USB adapter: the port was up, Windows had joined the groups, broadcasts arrived, and the counter for multicast did not move at all. Tonewire 2.6.0 joined again every 3 seconds meanwhile, which did not help; unplugging the adapter did. It was seen once, and three full starts went well; nobody has repeated the fast start yet. So Tonewire compares the two counters while a stream is missing.
- **Windows drops its own address late.** If the router comes up long after the PC, it can take minutes until Windows asks it for an address. Receiving works before that, because Tonewire joins on the port and not on the address.

- **Do not register threads with MMCSS** ("Pro Audio"). As soon as one program does, Windows limits how many network packets it handles, for the whole PC (`NetworkThrottlingIndex`). In our measurement on 24 December 2026, that was the difference between lost packets and none. Tonewire uses `THREAD_PRIORITY_TIME_CRITICAL` instead. Other programs that play sound may still trigger the limit; more latency helps against what then comes late.
- **Share the port.** Several programs can receive on port 5004 if all of them ask for it (`SO_REUSEADDR`). One that keeps the port for itself locks out the others. Then the window says so.
- **Check the address, not only the port.** Windows delivers packets of every group that any program on the PC has joined. So every packet is checked for where it was sent to.

- **Taking the sound of all programs at once has holes.** Windows has a newer way for that (process loopback). In our measurement on 1 January 2027 with Windows 11, it added 45 ms, and whenever another program began or ended, the sound of all others was gone for about 30 ms. Listening to an output (WASAPI loopback) had no hole and added 12 ms.

## Settings

One file per user, `%LOCALAPPDATA%\Tonewire\Tonewire.ini`. You can change it with an editor while Tonewire runs, and it takes the changes over. The log lies next to it, `log.txt`, at most 1 MB and one older file. It names versions, address ranges and reasons, never a hardware address.
