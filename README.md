# Octoblast

Octoblast is an emulator customized for one game only: Bomberman Land Touch! 2. It is based on melonDS, and up to 8
players play together over a LAN or over the internet. It contains no game file and no BIOS.

[Türkçe](README.tr.md)

**Download:** the package for each platform and its install note are on the [Releases page](https://github.com/playoctoblast/octoblast/releases).

Octoblast is an unofficial fan project. It is not affiliated with, endorsed or sponsored by Nintendo, Konami or any
other rights holder. All trademarks belong to their owners.

## Screenshots

The app's own screens (English UI, made-up player names). No game picture is shown: on the match screens the game area
is left empty.

| | |
|---|---|
| ![Main screen](docs/screenshots/home.png)<br>Main screen: Party Mode, LAN or online | ![Play Online](docs/screenshots/online.png)<br>Play Online: the rooms on a server |
| ![A full room](docs/screenshots/room.png)<br>A full room: 8 players, voice chat and text chat | ![Game report](docs/screenshots/report.png)<br>The game report after a match |
| ![Who blew up whom?](docs/screenshots/blast.png)<br>Who blew up whom? | ![Settings](docs/screenshots/settings.png)<br>Settings: display filters, sound, controls |
| ![Match summary](docs/screenshots/summary.png)<br>Match summary: the best moments as a video, with a commentator | ![Leaderboard](docs/screenshots/leaders.png)<br>The leaderboard of the internet server |

## New in 3.7

- **Videos of a match:** share a moment as a short clip, or let the app make a "Match summary" of the best moments
  (macOS, Windows, Android, iPhone and iPad).
- **A match commentator** in those videos: one joke per scene, written by Claude. See
  [The match commentator](#the-match-commentator).
- **Leaderboard** on the internet server, off until you join it; a list of servers and servers with a password.
- **A LAN room can be watched over the internet**, and a LAN match can be sent to the server as a replay.
- **iPhone and iPad** (experimental). Internet rooms can also be created on Android.
- **Picture filters** on the PS4's graphics chip, and in the menu during a match on every platform.
- **Fixes:** coming back to a match, players left out at the start of a match, steadier picture and sound; 28 security
  holes in the emulated console are closed.

Everybody has to update: 3.6 and 3.7 cannot play in the same room.

## What it does

- **Rooms for up to 8 players** on the same Wi-Fi (one device hosts, the others join) and on an internet server
  (lobby, room list, private rooms with a code, chat, kick and ban, hand over a room, host migration).
- **Its own network layer** in place of the DS local wireless link: one packet per frame per player, automatic input
  delay chosen per room from the network (33 ms on a good network, more on a bad one; the room owner can set a cap of
  33-150 ms), late-join filling, a player who drops stays in place while the others play on.
- **Rejoin, take over a computer player's seat, watch a running match** (also from the internet into a LAN room).
- **Replays** of every match on the device and on the server, highlights, short clips and a summary video.
- **Leaderboard** of the internet server, only for players who join it.
- **Encrypted voice chat** (push-to-talk or always on, up to 7 speakers at once, echo cancelling and noise reduction).
- **Display filters** (xBRZ, HQx, CRT) on the graphics card, touch controls on phones and tablets, controller
  mapping for up to 8 local players on one device (party mode).
- **Encrypted lobby and game traffic**; the apps pin the public key of known servers and trust a new server on first
  use.
- **Public server:** `46.101.235.227`. The project runs it on the default port, so you type only this IP on the
  "Play Online" screen. Its address may change, or it may go offline. Anyone can also run their own server: see
  [Running your own server](#running-your-own-server).

## Supported game

Octoblast currently supports one game: **Bomberman Land Touch! 2**, European release (game code YB2P). You need your
own copy of the game file (ROM), made from a cartridge you own; we do not give one. The app checks it by SHA-1 on first start (the
"Setup" screen) and turns away any other file with a reason.

## What is not included, and why

- **No game file (ROM).** It is copyrighted by its owners. Bring your own.
- **No BIOS or firmware dump.** None is needed: the app boots melonDS's built-in, open-source FreeBIOS and generates
  the firmware itself, the same on every device (so every device in a room runs the same machine).

## Platforms

| Platform | Package | Notes |
|---|---|---|
| macOS 11 or newer (Apple Silicon and Intel) | `Octoblast.app` in a zip | not notarised: open it once with "Open Anyway" |
| Windows 10 / 11 (x64) | zip with `blt2.exe` | 3.7 was tried in a virtual machine only so far, not on a real PC |
| Android 8 or newer (arm64) | APK | |
| iPhone / iPad, iOS 16 or newer | unsigned `.ipa` | **experimental**: you sign it with your own Apple account; with a free account it runs for 7 days, then it has to be signed again |
| Nintendo Switch | homebrew `.nro` | needs a console that runs homebrew; no videos |
| PlayStation 4 | homebrew `.pkg` | needs a console that runs homebrew; no videos |

## The match commentator

The videos "Match summary" and "Make a video" can carry a commentator: a small bomb with one short joke per scene, in
Turkish or English. The jokes are written by Claude, a model of the company Anthropic. It needs a Claude key:

- **the server's key:** the person who runs the internet server enters one; then the players do nothing. A match is
  written once and everybody sees the same lines;
- **or your own key:** Settings > "Commentator". It is used only when the server cannot write. Your own Claude account
  pays, one request per match, when you make the video. The key stays in your system's safe store and is never sent to
  our server.

**What is sent to Anthropic:** the player names and the events of the match (who, what, in which round). No voice, no
chat, no picture, no address. Anthropic keeps the requests for this model for 30 days. Without a key, or with the
"Commentator" switch off in the video window, nothing is sent and the video is made without the jokes. Whoever makes the
video decides for everyone whose name is in it.

## Privacy

- **On an internet server** the person who runs it can see your player name and your network address, as with every
  server. Its own event file notes player names and connection events, no addresses, no chat and no room names.
- **The public server keeps the matches played on it** as replays: player names, buttons pressed, and when somebody was
  talking, but not what was said. Everybody can watch them under "Replays" > "Server". They are deleted after 90 days,
  or earlier when the space is full. This also holds for private rooms.
- **Voice chat** goes through the server, encrypted on the way; the server passes it on and does not store it.
- **The leaderboard** stores your name, your device (on a phone also the model) and your numbers only while "Join the
  statistics" is on (it is off at first). Switching it off hides your rows; "Reset my statistics" deletes them.
- **"Send to server"** (Settings > Advanced > "Show log") sends the app's log to the server's owner. Before that the app
  removes home folder paths, account and device names, network addresses, MAC addresses and keys. Your player name and
  names typed in the chat can stay in it.
- The app talks only to the server you type in (and to a server list, if you use one) and, with your own Claude key, to
  Anthropic. There is no advertising and no tracking, and the app never downloads an update by itself.

## Reporting a problem

Open an issue on GitHub and fill in the form. Useful: the version (Settings > Advanced > "About and licences"), the device, the kind of
room (LAN, internet, party), what you did, what you saw, and the time.

If the app still opens, use Settings > Advanced > "Show log" > "Send to server" and write the **code** it shows into the
issue. Do not attach the log file itself: names and addresses are removed only when the app sends it.

**Never attach** a game file (ROM), a BIOS, a save file or a replay, and no pictures of the game with other people's
names.

## Building from source (macOS, desktop app)

You need Xcode's command line tools, CMake 3.16 or newer, Ninja, SDL2 (the releases use 2.32.10; for example
`brew install cmake ninja sdl2`), Python 3 and Rust (stable, 1.88 or newer) for the server. The melonDS core is
not in this repository: step 1 fetches it at one exact commit and applies the patches of this repository.

```sh
# 1. the melonDS core, pinned to commit 906e9eb, with this tree's patch series (wp2/patches)
tools/repo/fetch_core.sh                 # clones https://github.com/melonDS-emu/melonDS into melonDS-2.0/

# 2. the server (also embedded into the app for LAN rooms and voice chat)
(cd net/blt2-net && cargo build --release --locked)

# 3. the app
cmake -S app20 -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DBLT2_BUILD_APP=ON -DBLT2_SESSION_STUB=OFF \
  -DBLT2_V3_SETUP=ON -DBLT2_CHANNEL=live -DBLT2_ENGINE_POLICY=lockstep -DBLT2_RENDERER=soft \
  -DENABLE_JIT=ON -DBLT2_BUILD_UI_HOST=OFF \
  -DBLT2_VOICE_SERVER_BIN="$PWD/net/blt2-net/target/release/blt2-server"
cmake --build build -j8
./build/blt2                              # first start: point the Setup screen at your ROM
```

`-DBLT2_CHANNEL=live` builds "Octoblast" (data folder `Octoblast`, default port 26700); the default `test` builds
"Octoblast TEST" (its own data folder, default port 26790). `build/blt2 --print-identity` prints the room identity:
builds of the same source join each other's rooms; a build that changes the simulated machine (the session, the
network layer, the core) gets another identity and cannot.

Tests: `cmake ... -DBLT2_BUILD_TESTS=ON`, then `./build/app_tests` and `ctest --test-dir build`. Server tests:
`cd net/blt2-net && cargo test --release`.

The packaging scripts used for the releases are in `app20/tools/macos/` (macOS app), `app20/tools/windows/` (Windows,
MSYS2 / MinGW-w64), `android/tools/` (Android, NDK and Gradle), `switch20/` and `app20/host/switch/` (Switch,
devkitPro), `ps4/` (PS4, OpenOrbis toolchain), `ios/app/` and `ios/tools/make_ipa.sh` (iPhone and iPad). They were written for the maintainer's machines and
may need small changes elsewhere.

## Running your own server

The server is `blt2-server` from `net/blt2-net` (Rust). One program serves the lobby (TCP) and the game and voice
traffic (UDP) on the same port (default 26700).

- **Quick start (any OS):** make the lobby key once, then run the server; open the port for TCP and UDP.
  Keep `lobby.key` private and keep using the same file: the apps remember the server's key, so a new key would make
  them refuse the server. `blt2-server --help` lists every option.

  ```sh
  blt2-server --gen-lobby-key lobby.key
  blt2-server --mode dedicated --port 26700 --lobby-key lobby.key --party on --voice on
  ```
  Off until you switch them on: replays (`--replays on --replay-dir DIR`), the leaderboard (`--stats on --stats-dir DIR`),
  logs from players (`--logs on --log-dir DIR`), taking over a computer player's seat (`--takeover on`), a password for the
  whole server (`--server-password-file FILE`) and a place in somebody's server list (`--list-on HOST --list-name NAME`).
  If you switch on replays or logs, tell your players.
- **The commentator (optional):** a second small program beside the server, `net/spiker/blt2_spiker.py` (Python 3.9 or
  newer, nothing to install). It alone holds the Claude key, and it stops at the limits you set, in dollars. Every match
  costs money at Anthropic: with an earlier text a trial match of 14 scenes cost about 8 cents; today's was not measured.

  ```sh
  mkdir -m 700 creds state
  openssl rand -hex 32 > creds/token          # shared by the two programs
  (umask 077; cat > creds/anahtar)            # paste your Claude key, press Enter, then Ctrl-D
  echo '{"acik": true, "aylik_dolar": 20, "gunluk_dolar": 2}' > ayar.json    # on; limits per month and per day (UTC)
  python3 net/spiker/blt2_spiker.py serve --listen 127.0.0.1:26702 --state-dir state --settings ayar.json --creds creds
  # and start the server with:
  #   --replays on --replay-dir replays --spiker 127.0.0.1:26702 --spiker-token creds/token
  ```
- **A Linux server (Ubuntu LTS, x64):** the kit in `tools/pkg/server-kit/` sets up a fresh server over SSH with a
  hardened systemd unit, a firewall and automatic security updates (`kur.sh`, status `durum.sh`, update
  `guncelle.sh`; its guide `SUNUCU_KURULUM.md` is in Turkish). Build the kit with `tools/pkg/build_server_kit.sh`.
  The release also has the kit ready made, on the [Releases page](https://github.com/playoctoblast/octoblast/releases):
  `octoblast-server-kit-3.7-linux-x86_64-DATE.tar.gz` (`DATE` stands for a date).
  In the kit (and on the server) the same program is named `octoblast-server`. The kit makes the lobby key once on the
  server (`/opt/octoblast/lobby.key`) and keeps it across updates.
  Limits of the public kit today:
  - the hardened unit (sandbox settings) has been reviewed and self-tested, but not yet started on a real machine;
    `/snap` and `PrivateIPC` behaviour was not checked on distributions other than Ubuntu;
  - `durum.sh` does not show the unit's sandbox settings, and there is no separate unit-sandbox check;
  - replays, the leaderboard, logs and the commentator are not switched on by the kit: add the options above to the unit;
  - abuse protection (per-address rate limits, temporary bans, connection limits) is on with the program's defaults.
- A self-hosted server is used the same way as the public one: players type its `IP` (default port) or `IP:port` on
  the "Play Online" screen. A new server is trusted on first use; the app remembers its key.

## Licence

Copyright (C) 2026 Octoblast contributors.

- **The app:** GNU General Public License, version 3 only (**GPL-3.0-only**). Text: `LICENSE`.
- **The server** (`net/blt2-net`, the program `blt2-server`): GNU Affero General Public License, version 3 only
  (**AGPL-3.0-only**). Text: `net/blt2-net/LICENSE`. If you offer a modified version of the server to other people
  over a network, you must offer them the source code of that version too.
- **Third-party code** keeps its own licence; the full texts are in `THIRD_PARTY_NOTICES.md` and `LICENSES/`. The
  melonDS core is GPL-3.0-or-later (compatible with the GPL-3.0-only whole); the xBRZ display filter port is GPL-3.0;
  the HQx display filter port is LGPL-2.1-or-later.

## Contributing

Issues and pull requests are welcome; the maintainer looks at every pull request before it goes in. See
[CONTRIBUTING.md](CONTRIBUTING.md). Please never attach a ROM, a BIOS or firmware dump, a save file, a savestate, a replay
of someone else's match or a log with other players' names.
