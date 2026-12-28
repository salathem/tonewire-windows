# How it works

```
 network                Tonewire.exe                 shared memory            audio program
─────────►  receiver ──► one common time line ──►  inputs, 1 s ring  ──►  Tonewire_asio.dll ──► inputs
◄─────────  sender  ◄──  the same time line   ◄──  outputs, 1 s ring ◄──  (one per program) ◄── outputs
```

**The app does everything that has to do with the network. The driver does nothing but copy.** So a network problem cannot stop an audio program, several programs can use the card at the same time, and the app can crash and come back while the program keeps running.

## The parts

- **`Tonewire.exe`** starts itself a second time (`--work`). The first process only watches the second one and starts it again if it crashes.
- **The shared memory** (`core/shared.h`) holds one second of sound for every input and output, in blocks of 1 ms, and next to each block which millisecond it is. Whoever reads sees whether the block is the one it wants. Nobody waits for anybody.
- **The driver** (`driver/driver.cpp`) reads as far behind the time line as the latency says, and calls the audio program. If the app is missing, the clock goes on and there is silence.
- **The receiver** (`net/receiver.cpp`) puts each packet where its timestamp belongs. Order does not matter, and a packet that comes twice changes nothing. A missing packet leaves a gap that is faded, not a click.
- **The sender** (`net/sender.cpp`) reads the outputs behind the time line, by its own latency, and sends one packet per stream and millisecond. If it was held up, it catches up in small groups. After more than 100 ms it jumps instead.
- **Announcements** (`net/sap.cpp`) are read with tolerance and written strictly. `net/follow.cpp` finds a stream again that has moved.
- **The window** (`app/ui.cpp`, `app/draw.cpp`) uses ordinary controls of Windows, so the keyboard and screen readers can find them, and draws them with Direct2D.

## The clock

There is one time line, and it never stops. It follows, in this order: the clock of the network (PTP) while Tonewire sends, the first stream that arrives, the clock of the PC. When the source changes, it never jumps by more than a millisecond. Audio programs run with it, so nothing is resampled and every sample arrives as it was sent.

Because there is only one time line, streams from devices without a common clock drift against each other. The one that Tonewire does not follow is shifted now and then, which can be heard as a short gap.

Tonewire only listens to PTP. It never sends any, not even a question, so it cannot become the clock of a network by surprise.

## What we learned about Windows

- **Do not register threads with MMCSS** ("Pro Audio"). As soon as one program does, Windows limits how many network packets it handles, for the whole PC (`NetworkThrottlingIndex`). In our measurement on 24 December 2026, that was the difference between lost packets and none. Tonewire uses `THREAD_PRIORITY_TIME_CRITICAL` instead. Other programs that play sound may still trigger the limit; more latency helps against what then comes late.
- **Share the port.** Several programs can receive on port 5004 if all of them ask for it (`SO_REUSEADDR`). One that keeps the port for itself locks out the others. Then the window says so.
- **Check the address, not only the port.** Windows delivers packets of every group that any program on the PC has joined. So every packet is checked for where it was sent to.

## Settings

One file per user, `%LOCALAPPDATA%\Tonewire\Tonewire.ini`. You can change it with an editor while Tonewire runs, and it takes the changes over. The log lies next to it.
