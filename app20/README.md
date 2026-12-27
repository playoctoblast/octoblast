# app20 -- the U3 single-program app (skeleton, box U3-1 step A-0)

One window, one UI code base, Dear ImGui inside the game program (`docs/U3_PLAN.md`, PLAN 8.1 rulings 35 and 37).
This tree is the skeleton the tracks build against; `wp2/`, `launcher/`, `net/`, `switch20/`, `u3/` stay frozen.
The two seam headers are the contract; everything else is replaceable.

```
app20/
  CMakeLists.txt  cmake/                    build, identity-scope hook, BLT2_BUILD_APP stub
  ui/        ui_input.h  ui.h  screens/  overlay/      track B   UI only: ImGui + ImDrawList, no SDL / libnx / emulator
  app/       app_api.h  app_state.cpp                  track C   services + AppMachine, no UI, no emulator
  session/   session_api.h                             track A   EngineSession, ram_view
  host/      README.md                                 track A (main_switch.cpp: track D)   per-platform glue
  present/   filter_chain.*  filter_guard.*  xbrz.*    [v3-upscale] display filters: GPU passes over finished frames
  assets/    background.png (fonts/ later)             track B
  third_party/imgui/                                   Dear ImGui v1.92.9b, pinned (PIN.txt), licence kept
  tests/app_tests/  tests/ui_host/                     track C / track B
  tools/check_layers.sh                                the include rules below, run by CTest and the build
```

## Seam headers (owner: A; B and C ask A for changes, additive ones may be made by the layer owner)

| Header | Contents |
|---|---|
| `ui/ui_input.h` | `UiFrameInput` (immutable per-frame snapshot) and `UiAction` (what the UI emits), plus `AppState`, `UiText`, `default_ds_rect`, `to_string` helpers. Plain C++17, std only. |
| `app/app_api.h` | the services track C implements: storage F10, settings store, lobby wire + `LobbyClient` + `LobbyService`, LAN discovery V2, relay child, input config `blt2-input/1`, problems/strings, automation, and the state machine `AppMachine` (`apply(UiAction)`, `snapshot() -> UiFrameInput`, `take_requests()`). |
| `session/session_api.h` | `SessionConfig`, `EngineSession` (create/step/after_present/stats/main_ram), `ram_view::read` -> `UiRamSnapshot`. Header only; A implements it. |

Data flow per frame (host loop, today's `wp2` loop with one step inserted):
`poll_events -> app.on_raw_input / ImGui events -> session.step -> upload DS textures -> ram_view::read ->
in = app.snapshot() + host fields -> ImGui NewFrame -> ui::draw(in, actions) -> Render -> present ->
app.apply(actions) -> req = app.take_requests() -> session.after_present`.

**Who fills what** (`UiFrameInput`): app/ -> state, settings, identity, platform, lan, internet, advanced, party, controls,
room, boot, match.kind + match.roster, problem, toasts, text_overrides, debug_cmds. host/ -> timing, window, input,
match.ds_rect/fps/emu_ms/input_delay_L/own_rtt_ms/paused/ram, room.input_delay_L. session/ -> `match.ram` via `ram_view::read`.

## Layer rules (`tools/check_layers.sh`, CTest `layers`, build target `blt2_check_layers`)

| Layer | May include | Must not include |
|---|---|---|
| `ui/` | std, ImGui core (`imgui.h`, `imgui_internal.h`), `ui/**` | `app/`, `session/`, `host/`, SDL, libnx, emulator, ImGui backends |
| `ui/ui_input.h` | std only | any project header |
| `app/` | std, `ui/ui_input.h`, `session/session_api.h`, `app/**` | other `ui/` headers, `host/`, SDL, ImGui, libnx, emulator |
| `session/session_api.h` | std, `ui/ui_input.h` | SDL (it forward-declares `union SDL_Event`), ImGui, libnx, emulator |
| `present/` ([v3-upscale]) | std, SDL, `ui/ui_input.h`, `session/gl_api.h`, `session/gl_consts.h`, `present/**` | `app/`, `host/`, ImGui, libnx, emulator |
| `host/`, `session/*`, `tests/` | anything | -- |

`blt2_ui` and `blt2_app` are also built with include directories that contain no SDL/libnx/emulator path, so such an
include does not even compile; the script catches what would still resolve by path.

## Owners (U3_PLAN 5; ownership is by directory and does not overlap)

A: `host/`, `session/`, CMake, identity, the two seam headers. B: `ui/`, `assets/`, `tests/ui_host`. C: `app/`,
`tests/app_tests`, the optional additive per-member RTT field in `net/blt2-net`. D: `host/main_switch.cpp`, Windows
build, packaging, Switch package. A change inside another owner's directory goes through that owner (or a commit
that says so in its message).

## Build and test

macOS (Homebrew `sdl2`, `cmake`) and Linux/cloud (Ubuntu 24.04: `apt-get install -y build-essential cmake
libsdl2-dev`; `xvfb` is not needed, the tests use SDL's dummy video driver):

```sh
cmake -S app20 -B build-app20-mac -DCMAKE_BUILD_TYPE=Release          # build-app20-linux in the cloud
cmake --build build-app20-mac -j8 --target ui_host app_tests
ctest --test-dir build-app20-mac --output-on-failure                  # app_tests, layers, identity_scope, ui_host_shot
./build-app20-mac/ui_host --state home --size 1280x720                 # a window; Ctrl/Cmd+Q quits
./build-app20-mac/ui_host --headless --state match --shot /tmp/m.png   # PNG (uncompressed, large) for review
./build-app20-mac/ui_host --state match --stats --frames 300           # UI cost per frame (gate: <= 0.3 ms p99 at 2560x1440)
```

`ui_host` flags: `--state NAME` (an `AppState` name), `--size WxH`, `--lang tr|en`, `--ds | --ds-over | --no-ds`,
`--fps-counter`, `--shot FILE.png`, `--frames N`, `--click X,Y` (framebuffer pixels), `--headless`, `--stats`. It prints
every emitted `UiAction` as `[action] ...` and applies navigation locally, so boards can be clicked through before
`AppMachine` is wired in. Fixtures live in `tests/ui_host/fixtures.cpp` (B grows them; every board must be
screenshotted from fixtures).

No SDL2 found: `ui_host` is skipped, `blt2_ui`, `blt2_app` and `app_tests` still build. Windows (mingw) and the
Switch (devkitA64, portlibs SDL2 2.28.5) are added by track D with a toolchain file; the targets have no
platform branches except SDL2 discovery (`SDL2::SDL2main` on WIN32).

**SW-2D S2, the GL renderer (`-DBLT2_RENDERER=gl`, default `soft` until S5):** the same targets with the GL 2D core
renderer (`tools/repo/fetch_core.sh --gl` makes `melonDS-2.0-gl`), an SDL OpenGL 3.3 core window and
`imgui_impl_opengl3`; `renderer=gl` is in the network identity, so a soft and a gl build never share a room. The same
CTest runs in both modes; GL tests need a real video driver (a test's `SDL_VIDEODRIVER=dummy` becomes a hidden 1x
window that never takes the focus). `tests/ui_host/compare_shots.py` compares the screenshot matrix of a gl build with a
soft one (tolerance documented there); `tools/sw2d_s2_gate.py` compares the DS frames of real sessions (owner's Mac).

**[v3-upscale] display filters (docs/V3_UPSCALE.md):** Ayarlar > Ekran "Görüntü filtresi" = Standart / xBRZ / CRT. Every
desktop build with SDL2 compiles the GL presenter (`BLT2_PRESENT_GL`): a soft build stays on the SDL_Renderer for
Standart (byte-identical to before) and rebuilds its window into a GL 3.3 core present mode only while a filter is on or
being checked (`host/desktop/sdl_host.h`). `present/` holds the passes (xBRZ: a GPU port of Zenju's GPL-3 algorithm;
CRT: our own), the 3 s / 59.5 FPS check and the 10 s watchdog. `present/` is not in the network identity (presentation
only, like `ui/` under option R). Tests: `present_tests`, `present_gl` (GLSL == the CPU port byte for byte; a real video
driver), `tools/v3_upscale_gate.py` on the real app. Test knobs: `BLT2_DISPLAY_FILTER=xbrz|crt[:scale]`,
`BLT2_FILTER_SCALE`, `BLT2_FILTER_WATCHDOG=1`, `BLT2_FILTER_TEST_LOAD_MS`, `BLT2_SHOT_AT_FRAMES`, the port verb `filter`.

**The real app `blt2`** (`-DBLT2_BUILD_APP=ON`: `session/`, `host/desktop/`) also needs `melonDS-2.0/`
(`tools/repo/fetch_core.sh`). `ui_host` and `app_tests` build without it.

## Identity (option R)

`BLT2_IDENTITY_UI` (default OFF) decides whether `ui/`, `assets/` and `third_party/imgui` are part of the network
identity. OFF = option R (ruling 37): a cosmetic UI change does not force every player to update. The configure step
writes `build/identity_manifest.txt` (sha256 per file of `host/ session/ app/` + CMake) and CTest `identity_scope`
checks the scope. `cmake/blt2_identity_scope.cmake` has a marked `IDENTITY HOOK` for track A to wire the real identity
(wp2 references, core commit, `--print-identity`) -- do not edit it elsewhere.

## Things B and C must know

* **Rendering unit:** the UI draws in framebuffer pixels (`UiWindow.fb_w/fb_h`); `dpi_scale` is only for the widescreen
  rule (`W = fb_w / dpi_scale`). The host sets `io.DisplaySize = fb`, `DisplayFramebufferScale = 1` and scales mouse
  events by dpi. **Gotcha** (handled in `ui_host`, host must copy it): `imgui_impl_sdl2` re-queues the cursor position
  in window points every frame while focused, so queue the dpi-scaled position again after the backend's `NewFrame`.
* **Frame bracket** belongs to the host: `ui::draw` runs between `ImGui::NewFrame()` and `ImGui::Render()` and never calls
  them. `ui::init` creates the ImGui context; the host initialises the backends afterwards.
* **Text fields** are owned by the UI (ImGui buffers). The UI emits the new text when it matters (`SetPlayerName`,
  `SendChat`, `SaveServerAddress`, `ConnectByIp`, `SetRoomName`); the app feeds values back through
  `settings.*` and, for automation, `text_overrides` (field ids `name server ip room_name chat`).
* **Rebinding** (`Kontroller`): while `controls.listening.active` the host routes raw key / pad presses to
  `AppMachine::on_raw_input` instead of ImGui; the app commits the binding. `UiAction::ControlsCommitBinding` exists
  only for synthetic input.
* **Strings:** static board labels (TR/EN) belong to `ui/` (B's own table). Texts the app composes from state (problem
  cards, toasts, chat system lines) arrive as bilingual `UiText` from `app/` (`make_problem`, `chat_system_text`), kept
  verbatim from `launcher/src/ui.rs`. Player-visible text never contains a server address in source.
* **Defaults to keep:** TEST lobby port 26790 (never 26700), 3 s lobby timeouts, 2.5 s internet poll, 10 s LAN empty
  state, quality words <= 50 ms Iyi / <= 150 Orta / else Zayif, name <= 10 characters (game name = ASCII form).
* **Switch:** `platform.can_host_lan == false` -> draw "Oda kur" (LAN) greyed out with a short note and never emit
  `HostLanRoom`; joining LAN and internet rooms works. Tab menu on pad: hold Select/- 0.6 s (`input.menu_chord_progress`).
* **Naming:** the state-machine class is `app::AppMachine` (the enum is `blt2::AppState`, so the class could not share
  the name). `AppMachine` in `app/app_state.cpp` is a working skeleton (navigation, back stack, settings actions,
  `ui`/`shot`/`quit`/`ui_size` verbs); `TRACK C` comments mark what is missing.
* **Fonts / images:** B vendors `stb_image.h` (pinned release tag) under `third_party/stb/` and the OFL/Apache fonts under
  `assets/fonts/*.ttf`; `.gitignore` and `tools/repo/check_clean.sh` already allow `.h`, `assets/fonts/*.ttf`,
  `assets/shadow9.png`. The default ImGui font has no Turkish glyphs (s-cedilla, dotted I, g-breve): until the fonts land,
  fixtures use ASCII.
