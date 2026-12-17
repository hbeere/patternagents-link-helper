# PatternAgents Link Helper

A small free app that lets [PatternAgents](https://www.halimbeere.com/patternagents/) play in time with
Ableton Live, and with any other app that has [Ableton Link](https://www.ableton.com/en/link/). Web pages
cannot use Link by themselves, so this app sits in your menu bar or system tray and passes the tempo,
the beat and start/stop between them.

**Download:**
[Mac](https://github.com/hbeere/patternagents-link-helper/releases/latest/download/PatternAgents-Link-Helper-mac.zip)
(macOS 11 or later, Apple silicon and Intel) ·
[Windows](https://github.com/hbeere/patternagents-link-helper/releases/latest/download/PatternAgents-Link-Helper-windows.zip)
(64-bit Windows 10 or 11)

## First time

The app is not registered with Apple or Microsoft, which costs money every year, so your computer warns
you before opening it. Only continue if you downloaded it from this page.

### Mac

1. Double-click the zip, then drag **PatternAgents Link Helper** into your Applications folder.
2. Double-click the app. macOS says it could not verify it. Click **Done**, not *Move to Trash*.
3. Open **System Settings > Privacy & Security** and scroll down to the message about PatternAgents Link
   Helper. Click **Open Anyway** and confirm with your password. The button is there for about an hour
   after step 2. On macOS 14 or earlier you can instead Control-click the app and choose **Open**.
4. A message says the Link helper is running. Its chain-link icon is in the menu bar, at the top right.

### Windows

1. Right-click the zip, choose **Extract All**, and open the new folder.
2. Double-click **PatternAgents Link Helper**. If Windows says *Windows protected your PC*, click
   **More info**, then **Run anyway**.
3. A message says the Link helper is running. Its chain-link icon is at the bottom right of the screen,
   perhaps behind the small **^** arrow.

Some new Windows 11 computers have **Smart App Control** turned on. It blocks this app and offers no
*Run anyway*. We don't suggest turning it off for this. Use *MIDI clock* in PatternAgents instead.

## Play with Live

1. Open the Link helper and leave it running. It does not start by itself when you log in.
2. In Live, click **Link** near the tempo so it lights up. If there is no Link button, turn on
   *Show Link Toggle* in Live's settings under *Link, Tempo & MIDI*.
3. Open [PatternAgents](https://www.halimbeere.com/patternagents/) in Chrome **on the same computer** and
   click **Connect to Link helper**.
4. Click **Allow** if you are asked about:
   - *apps on this device* or *local network* (Chrome)
   - *devices on your local network* (macOS)
   - *public and private networks* (Windows Firewall)

Click the chain-link icon to see whether PatternAgents is connected and how many Link apps were found.
To start and stop together as well, turn on *Start Stop Sync* in Live's Link settings and *Sync start/stop*
in PatternAgents. To quit, click the icon and choose **Quit Link Helper**.

## If something is wrong

| What you see | What to do |
|---|---|
| PatternAgents cannot reach the helper | Check that the chain-link icon is there. Use Chrome or Edge. If you once clicked *Block*, click the icon to the left of the page address, allow *Apps on device* (or *local network access*), and connect again. |
| "Another tab is using the Link helper" | One tab can use it at a time. Close the other one. |
| 0 Link peers, or "No other Link apps found" | Turn on Link in Live. Wait a few seconds. Then check the next two rows. VPN software can also get in the way. |
| 0 peers on a Mac | Open **System Settings > Privacy & Security > Local Network** (macOS 15 or later), turn on PatternAgents Link Helper and Live, then quit and reopen the helper. |
| 0 peers on Windows | Open **Windows Security > Firewall & network protection > Allow an app through firewall** and allow PatternAgents Link Helper and Live. |
| "Another program is using port 20808" | Another copy is probably running, perhaps in a different user account. Quit it or restart the computer. |
| No icon on a Mac | It may be hidden behind the notch or other icons. Open the app again: it offers to quit. |

**Browsers.** Chrome and Edge work. Safari usually blocks a secure web page from talking to an app on the
same computer, so *Open PatternAgents* uses Chrome when Safari is your default browser and Chrome is
installed. Firefox has not been tested.

**Privacy.** The helper only accepts PatternAgents pages on this computer. It has no account, sends nothing
to the internet and saves nothing except your choice to hide the welcome message. Link itself talks to
other Link apps on your local network.

---

# For developers

| File | Role |
|---|---|
| `src/protocol.*` | WebSocket handshake, frames, origins and JSON. Pure functions |
| `src/server.*` | Sockets (the Asio bundled with Link), the Link session, command-line options |
| `src/main.cpp` | Terminal version |
| `src/app_mac.mm`, `src/app_win.cpp`, `src/app_text.hpp` | Menu bar app, tray app, and the words they share |
| `LINK_COMMIT`, `VERSION` | The pinned Link SDK (tag Link-4.1.1) and this app's version |

## Build and test

macOS needs the Xcode Command Line Tools. Windows needs Git and Visual Studio or its Build Tools with
*Desktop development with C++*. Both scripts fetch the pinned SDK into `build/`; nothing else is installed.

```sh
./build.sh                       # macOS
pwsh ./build.ps1                 # Windows
node smoke.mjs                   # protocol and abuse tests, Node 22+, never joins Link
node smoke.mjs --link            # also pairs two helpers over real Link
node smoke.mjs --binary PATH     # the same tests on a desktop app's executable
powershell ./smoke-tray.ps1      # Windows: tray app dialogs and Quit
```

`build/` gets `link-helper`, a terminal version for tests, and the desktop app. `dist/` gets the zip.
`--link` stops without changing anything if it finds other Link peers on the network, such as Live.

To change the SDK version, edit `LINK_COMMIT`, then recheck the compile definitions in both build scripts
and `PlayingLink` in `src/server.cpp`.

| Option | Effect |
|---|---|
| `--port N` | Listen on another loopback port (default 20808) |
| `--allow-origin ORIGIN` | Also accept this exact origin; repeatable |
| `--offline` | Serve the protocol without joining Link |
| `--no-notice` | Desktop app: skip the welcome message |

On a Mac: `open -n "build/PatternAgents Link Helper.app" --args --port 21000`.

**Releases.** GitHub Actions builds and tests Windows on every push. Macs are built on a manual run or a
version tag. Pushing a tag such as `v1.0.0` (matching `VERSION`) creates a *draft* release with both zips.
The zip names are fixed: PatternAgents links to them.

## Protocol

JSON text messages on `ws://127.0.0.1:20808`.

| Browser sends | Effect |
|---|---|
| `{type:'sample', id:number}` | Immediate reply, below. Intended every 100 ms |
| `{type:'tempo', bpm:number}` | Sets the session tempo. 20 to 999; anything else is ignored |
| `{type:'sync', enabled:boolean}` | Link start/stop sync. Off for every new connection |
| `{type:'playing', playing:boolean}` | Publishes play/stop now. Ignored while sync is off |

```
{type:'state', id:number, bpm:number, beat:number, playing:boolean, peers:number}
{type:'changed'}
```

`changed` is unprompted: the tempo, play state or peer count moved, so sample now. Browsers slow the
timers of a hidden tab to as little as one per minute, and the tab is hidden whenever the DAW covers it.
Replies to samples are not affected by that.

- `beat` is read when the helper handles the sample, with a 4-beat quantum. Only its position within
  the 4 beats is shared between peers; the whole number is private to this connection. It can be
  negative, so use `((beat % 4) + 4) % 4`. It can also jump when peers join.
- `playing` is always `false` while sync is off.
- Link may schedule a start slightly in the future; `playing` turns true when the request arrives.
- Invalid messages are logged to stderr and ignored. There is no error reply.

**Connections.** One client at a time; a second is closed with code **4000**. Each connection gets a
fresh Link instance at 120 bpm, which adopts the session tempo when it finds peers. Disconnecting
leaves the Link session without stopping the other peers.

**Joining a session that is already playing.** `playing` turns true as soon as the join completes
(about 0.6 s in testing), or at once if `sync` is sent later. Link alone does not do this: it drops a
peer's play state that arrives before the join and never repeats it, and sync enabled later waits up to
30 s for the next timing update. `PlayingLink` in `src/server.cpp` re-reads the peers' states through
protected SDK members, so recheck it when changing `LINK_COMMIT`. `smoke.mjs --link` covers both cases.
A peer whose last partner has left founds a new session and stops advertising that it is playing until
its transport changes again. The helper cannot detect that.

**Origins.** Accepted: `https://www.halimbeere.com` and `https://halimbeere.com` exactly, and `http` or
`https` pages on `localhost` or `127.0.0.1`, any port. A missing, `null`, repeated or other origin gets
HTTP 403, which browsers report as code 1006. The origin check stops web pages, not other programs on the
same machine, which can send any origin.

**Limits.** The helper listens on 127.0.0.1 only. The handshake must finish within 5 seconds and 64 KiB.

| Client | Closed with |
|---|---|
| Message over 4096 bytes, fragments included | 1009 |
| Broken framing | 1002 |
| Text that is not UTF-8 | 1007 |
| More than 64 KiB of unread replies | Disconnected |
| No answer to pings for about 15 seconds | Disconnected |

## License

Copyright (C) 2026 hbeere. GPL v2 or later (`SPDX-License-Identifier: GPL-2.0-or-later`), without warranty;
text in [LICENSE.md](LICENSE.md). It is built from Ableton's Link SDK, which is GPL v2 or later and bundles
Asio (Boost Software License 1.0). See [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).

Anyone who receives the built app must also be able to get its source: this repository, plus the SDK commit
in `LINK_COMMIT`. A closed license would need Ableton's commercial one (link-devs@ableton.com).
