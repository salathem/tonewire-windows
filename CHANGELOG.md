# Changelog

## 2.8.1

- **The volume slider for listening is drawn cleanly.** While it moved, parts of the old knob and of the blue bar stayed.
- While a program plays into the card, the window now says that the sound of Windows does not go out. It said the opposite.
- When a program that plays ends, or makes room for another one, the log does not call that a gap in sending any more.
- The log does not blame the sender for every sudden pause any more, as the pause can be part of the music.

## 2.8.0

- **Sends what other programs play in Windows**, for example a browser or a player that does not know ASIO. Choose the output at “Sound of Windows” in the settings. It still comes out there, too. Nothing is sent unless you choose it. Every sound on that output goes out then, also the one of a new mail.

“Tonewire” as an output of its own in Windows is not in this version. It is being tried.

## 2.7.0

The same new things as in Tonewire for macOS 0.3.3.

**If this PC has to work by itself, turn off “fast startup” in the power options of Windows.** After a fast start, we once saw a USB network adapter that passed on no streams any more. Unplugging it and plugging it in again helped at once.

- **About Tonewire** in the menu of the icon next to the clock: version, driver, links, license, and the log.
- **Restart Tonewire** in the same menu. It asks first if sound is running. Receivers keep the streams meanwhile.
- **Ask first in new networks** can be switched off there, for a PC that never moves. Then it sends at once in every network. “Not here” still counts.
- **Opens again what is stuck.** First only that part, then everything, with longer and longer pauses. It never touches what runs.
- **Says when the network adapter passes on no streams,** although other data arrives, and what helps.
- **If the PC is on before the console or the router,** it goes on sending as soon as the router answers, without listening for 12 seconds again.
- Announces its streams every 9 to 11 seconds. Before, it was 7 to 13. Some consoles drop a stream after 40 seconds without an announcement.
- Looks for a missing stream every 3 seconds in the first minute, and then every 15, so the network has less to do.
- Says when another program blocks the clock of the network.
- The log names the version, the port, the network, the clock and the reasons. It also tells when a stream broke off although every packet arrived: then the cause is at the sender.

## 2.6.0

- **Asks in each new network before it sends.** Until you answer, neither sound nor announcements go out, and receiving goes on. Tonewire remembers the answer. After this update it asks once, also at home.
- The settings list the known networks under "More …". Each answer can be changed or forgotten there.
- After the PC was asleep, and after the cable was out for more than a minute, Tonewire recognizes the network first and sends only then.
- The ports for the clock (319 and 320) are only open in networks where Tonewire sends.
- The installer says what it changes on the computer before it starts.

## 2.5.0

First public version.

- An installer instead of a script. It also updates earlier versions and keeps their settings.
- English and German. Windows decides which one.
- The log is now called `log.txt`.
- Clearer advice when packets are lost or late.

## Before

Versions 1.0 to 2.4 were private. They brought receiving, the ASIO driver, sending, up to 64 channels, following a sender that moves, and the window that Tonewire has on macOS, too.
