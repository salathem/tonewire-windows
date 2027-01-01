# Code signing policy

**The releases are not signed yet.** Browsers and Windows therefore warn about the installer. We are preparing to use the free signatures of the SignPath Foundation for open source projects. We have not applied yet, and they may say no.

From the first signed release on, this applies: Free code signing provided by [SignPath.io](https://signpath.io), certificate by [SignPath Foundation](https://signpath.org). Windows will then name the SignPath Foundation as the publisher.

## What will be signed

Only `Tonewire.exe`, `Tonewire_asio.dll` and the installer, and only as GitHub Actions built them from this source, see [build.yml](../.github/workflows/build.yml). Never a file from somebody's PC, and never a file of another project.

## Who decides

| Role | Who |
|---|---|
| Authors: may change the source | [salathem](https://github.com/salathem) |
| Reviewers: check every change that comes from others | [salathem](https://github.com/salathem) |
| Approvers: allow each single release to be signed, by hand | [salathem](https://github.com/salathem) |

## Privacy

This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it.

In detail:

- **There is no account, no statistics and no search for updates.** Tonewire does not contact its makers.
- **While sending is off,** which is how it comes, Tonewire only listens. Windows tells the network which streams it wants to have, as with every receiver.
- **While sending is on,** the sound of the outputs goes into the networks where you allowed it, and what other programs play in Windows, if you chose that, and with it an announcement, so that others can find it. The announcement contains the name that you gave, the network address of the PC, the addresses and channels of the streams, and which clock they follow. Without a clock in the network, that is the hardware address (MAC) of the network port.
- **To recognize a network,** Tonewire asks its router for its hardware address, as Windows does all the time, but only while sending is on. It remembers a check number made from it, the address range, your answer and the day, never the hardware address itself.
- **Settings and the log** stay on your PC, in `%LOCALAPPDATA%\Tonewire`.

GitHub, where you download Tonewire, has [its own privacy statement](https://docs.github.com/site-policy/privacy-policies/github-privacy-statement).

## What it changes on your PC

The installer lists its changes before it starts, and so does the [README](../README.md#install). Windows Settings, Apps, Tonewire removes them again.

## Something is wrong with a file?

Compare it with the SHA-256 of the release, then tell us as described in [SECURITY](../SECURITY.md).
