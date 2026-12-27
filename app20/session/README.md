# session/ -- the engine side (owner: track A)

`EngineSession` (create / step / after_present / destroy), `ram_view`, and the CLI mode of the `blt2` binary.
Report: `docs/U3_A1_SESSION.md`. Needs the frozen wp2 inputs referenced in place (`../wp2/net_src`, `../wp2/shim`,
`../wp2/patches`, `../melonDS-2.0`). The UI harness and its tests do not build it: they use `session_stub.cpp`.

| File | What |
|---|---|
| `session_api.h` | the contract (A1 additions are marked) |
| `emu_session.cpp` | `wp2/src/main.cpp` split: verbatim helpers + `core_prepare/start/step/after_present/finish/teardown`, `EngineSession`, `cli_main` |
| `ram_view.cpp` | U3_RAM 5a read with every U3_PLAN 2.2 guard; [v22-s1] plus the team bytes (UiRamSnapshot::teams) |
| `v22_ram.*` | [v22-s1] std-only v2.2 reads (`docs/U3_RAM_V22.md`): V21-OK (`read_ok`, `OkTracker`), V22-BGUARD (`read_guard`), V22-TEAMS (`read_teams`), U3I-5 1b (`ProfileNamer`, `save_name_patch`, `backup_save_once`); used by `emu_session.cpp`, the stub and the tests (`docs/V22_S1.md`) |
| `adapter.* party.* save_file.* frame_logs.* debug_net.* sdl_io.* net_identity.* platform_runner.cpp wm_net_identity.h` | copies of `wp2/src/*`, unchanged except the "U3 A1" reset functions (R1) |

Build: `cmake -S app20 -B build-app20-a1-mac -DBLT2_BUILD_APP=ON && cmake --build build-app20-a1-mac --target blt2`.
