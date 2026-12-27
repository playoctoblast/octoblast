# ps4/ (PS4 port, outside every identity input)

PS4-1 state: see `docs/v31/w1_PS4-1.md`. Plan: `bomberman-lt2/docs/release/V31_PS4_PLAN.md`.

- `tools/setup_sdk.sh`, `tools/build_sdl.sh`: SDK root and PacBrew SDL 2.0.18 from the downloaded sources (offline).
- `cmake/ps4_toolchain.cmake`, `CMakeLists.txt`: probes and the compile audit.
- `probes/hello`, `probes/sdl`: TEST probe programs (TITLE_ID OCTT00001 / OCTT00002, data `/data/octoblast_test`).
- `tools/make_pkg.sh`, `tools/make_icon.py`: TEST package (default route: toolchain macOS tools under Rosetta; `PS4_PKG_ROUTE=vm` fallback; `PKG_VER`, default 01.01; `PKG_PROFILE=plain|pacbrew` and `PKG_CATEGORY/PAID/AUTHINFO/FORMAT/SYSVER`: the pacbrew profile = category gde, FORMAT obs, SYSTEM_VER 1020, PAID 0x35 + system authinfo, which Piglet needs, see `docs/v31/w1_PS41C.md`).
- `tools/make_probe_pkgs.sh` (default version 01.05; probe_sdl 01.05 = audio-first walk: every sceAudioOut function through sceKernelDlsym, guarded state queries, user-id open table, `docs/v31/w1_PS41F.md`; 01.04 = present path with swap interval 0 + own pacing, `docs/v31/w1_PS41E.md`; 01.03 was the loop variant walk, `docs/v31/w1_PS41D.md`): the three PS4-1c console probe packages (hello, sdl, sdl_gd) in one go.
- `patches/sdl_piglet_config.py`: Piglet config variants for PacBrew SDL (applied to a copy by `build_sdl.sh`); see `docs/v31/w1_PS41B.md`.
- `tools/audit_link.sh`: link audit (all undefined symbols of the shared code, `--error-limit=0`).
- `src/clock_shim.c` + `src/clock_map.h` (`ps4_shims`, link with `ps4_use_clock_shim()` = `--wrap=clock_gettime --wrap=clock_getres`): Linux clock ids of the toolchain's `<time.h>` -> FreeBSD ids of libkernel (steady_clock did not advance while sleeping); host test `tests/clock_map_test.cpp`.
- `src/cxa_thread_atexit.cpp` (`ps4_shims`), `tests/`: `__cxa_thread_atexit_impl` for the toolchain; link the PS4 executable with `-lSceNet` too.
- PS4-2i (`docs/v31/w1_PS42I.md`, ruling 134, no JIT and no executable memory anywhere): `probes/sys` (`probe_sys`,
  OCTT00005: CPU/affinity/clock, clocks and sleeps, runtime, file rename, WC memory bandwidth, network, entropy),
  `probes/bench` + `cmake/ps4_bench.cmake` (`ps4bench`, OCTT00006..OCTT00011: the interpreter speed run and the rec8
  replay, one run per TEST title; `-DPS4_BUILD_BENCH=ON`, core `switch20/melonDS-sw` with the JIT off; without the PS4
  toolchain file the same CMake builds both for the host), `src/thread_place.{c,h}` (`--wrap=pthread_create`: places
  the core's soft-2D workers), `tools/make_ps42_pkgs.sh`, `tools/probe_echo.py` (the Mac side of the network steps),
  `tools/bench_report.py` (Mac-side read-back: statistics, digests, verdict).
- 3.7 Y-PS4FILTRE (`docs/v37/Y-PS4FILTRE.md`): `probes/filter` (`ps4filter`, OCTT00040 "Octoblast TEST filtre hiz", data
  `/data/octoblast_test/filtre`): the display-filter speed trial (CPU xBRZ / HQx / CRT and a GPU multiply-overlay CRT under a
  busy model of the game's threads); `probes/filter/build.sh` (SDL + ELF + the PS4 audits), `make_filter_pkg.sh` (dated TEST pkg).
- 3.7 Y-PSBC (`docs/v37/Y-PSBC.md`): `probes/psbc` (`ps4psbc`, OCTT00041 "Octoblast TEST psbc", data `/data/octoblast_test/psbc`):
  do fragment shaders compiled by the open-source opengnm-psbc (MIT, Mesa ACO) load through Piglet's `glShaderBinary`, draw the
  right colours and cost nothing? `tools/psbc_wrap.py` (the Piglet envelope converter, self test), `tools/build_psbc_tool.sh`
  (builds psbc outside the repo), `build_shaders.sh` (GLSL -> SPIR-V -> GCN -> `gen/psbc_*.h`), `build.sh`, `make_psbc_pkg.sh`.
  [3.7 Y-PS4GPU] `psbc_wrap.py` generalised: several textures (Piglet's extended user-data layout), branches and loops,
  every gfx7 encoding, the PacBrew tail words ("tail": "pacbrew"), a read-back check, `verify`.
- 3.7 Y-PS4GPU (`docs/v37/Y-PS4GPU.md`): `probes/gpufilter` (`ps4gpufilter`, OCTT00042 "Octoblast TEST gpufilter", data
  `/data/octoblast_test/gpufilter`): the app's own xBRZ 2x-4x, HQx 2x-4x and CRT shader passes as PS4 GPU programs (no Sony
  tool: glslc -> opengnm-psbc -> `psbc_wrap.py`), checked against the app's CPU references on the console and timed under the
  Y-PS4FILTRE game-load model. `tools/gen_shaders.py` (makes `gen/gpuf_*.h` from `app20/present`; `--check` re-builds and
  compares), `refs.h` (synthetic frame, CPU CRT), `build.sh`, `make_gpufilter_pkg.sh`.
- 3.7 Y-SDLGOLGE (`docs/v37/Y-SDLGOLGE.md`): SDL's 10 PS4 shader programs are ours, not PacBrew's precompiled binaries.
  `sdl_shaders/tools/gen_sdl_shaders.py` turns SDL's own GLES2 text (`SDL_shaders_gles2.c`) into Vulkan GLSL, compiles it with
  glslc and opengnm-psbc (with `probes/psbc/tools/psbc_vs_fetch.patch`: vertex inputs through a fetch shader) and wraps it with
  `psbc_wrap.py` into `sdl_shaders/gen/ps4_shader_*.c/.h` (the same symbols, sizes table and header names as PacBrew's;
  `--check` re-builds and compares byte for byte). `build_sdl.sh` copies them over the SDL copy (`patches/sdl_ps4_shaders_patch.py`)
  and `tools/check_sdl_shaders.py` fails the SDL build and `build_app.sh` if any PacBrew blob is still in libSDL2.a or the ELF.
  `probes/sdlshaders` (`ps4sdlshaders`, OCTT00043 "Octoblast TEST sdlgolge", data `/data/octoblast_test/sdlgolge`): ours vs
  PacBrew's per program on the console, read back and compared; `build.sh`, `make_ref.py`, `make_sdlshaders_pkg.sh`.
- 3.7 Y-SDLGOLGE2 (`docs/v37/Y-SDLGOLGE2.md`): the probe's 01.00 run said HATA (the VS lost 512 px). Fix: the VS's usage chunk
  (`psbc_wrap.py wrap_vs`, tail "pacbrew": slot copy at the chunk base, as every PacBrew blob; `psbc_wrap.py chunk` checks it).
  Probe 01.01 adds the pin case VS0 (the faulty 01.00 VS) and runs every case with tail B and the 01.00 VS as well.
