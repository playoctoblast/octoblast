#!/usr/bin/env bash
# host_tests.sh [<out-dir>]: build and run the PS4 host unit tests that need no console, no ROM and no network (this Mac, any clang).
#   crash_test    ps4/src/ps4_crash.*     the crash record, the run marker + pick-up, the signal handlers      [3.5 PS4-9]
#   safe_io_test  ps4/src/ps4_safe_io.*   flush-before-rename, write timing, injected failures               [3.5 PS4-9]
#   pad_test      ps4/src/ps4_pad.h       the DualShock 4 mapping on virtual joysticks, the stylus, P1-only   [3.5 PS4-9]
#   ime_test      ps4/src/ps4_ime.*       the system keyboard                                                 [3.5 PS4-KLAVYE]
#   room_meter_test ps4/src/ps4_room_meter.h  the DUR-4 numbers of a room match on synthetic sessions          [3.5 PS4-10]
#   net_host_test ps4/src/ps4_net_host.*  hosting knobs (fake environment), the in-process LAN server object    [3.5 PS4-10]
#   voice_knobs_test ps4/src/ps4_voice_knobs.h  TEST-channel words, live defaults, controller labels            [3.5 PS4-11]
#   voice_dev_test   ps4/src/ps4_voice_dev.*    sceAudioIn / sceAudioOut adapters + the Switch's owners on a fake device [3.5 PS4-11]
#   mic_probe_test   ps4/src/ps4_voice_dev.*    the microphone probe matrix, its choice and the capture's use of it   [PS4-MIK-1]
#   port_keep_test   ps4/src/ps4_voice_dev.*, sdl_ps4_portkeep.c  12 games + 40 presses: each audio port opened once [3.5 PS4-SES-PORT]
#   menu_sfx_policy_test ps4/src/ps4_menu_sfx.h, sdl_ps4_portkeep.c  the menu sound device: when, its grain, one port with the games [3.7 Y-PS4IZLE]
#   pad_watch_test ps4/src/ps4_padwatch.h  away rules (in a game nothing is closed), login list places, microphone re-probe rule [3.5 PS4-KOL]
#   filter_pipe_test ps4/src/ps4_filter.*  the display filters: row bands = one thread, pipelined order (plain + TSan) [3.7 Y-PS4FILTRE2]
#   gpu_shaders_fresh ps4/probes/gpufilter/gen  the checked-in PS4 GPU programs still match the app's shaders (gen_shaders.py
#                 --compose-only --check: no glslc / psbc needed; a stale set fails here and in build_app.sh) [3.7 Y-PS4GPU2 GPF-5]
#   filter_host_test ps4/src/ps4_filter_host.h  a filter chosen in a game: no added load, the check waits for played frames [3.7 Y-OYUNFILTRE]
#   gpu_filter_test ps4/src/ps4_gpu_filter.*  the GPU present path on the GLSL twins in a GL 4.1 context: xBRZ / HQx 2x-4x
#                 bit-exact vs the CPU, CRT at the console's rects, re-use, fall-back, SDL's GL state restored [3.7 Y-PS4GPU2]
#   stdio_lock_test ps4/src/ps4_stdio_lock.c  the console's stdio locks on models of musl's unlocked FILE (ASan build)  [3.5 PS4-COKME-1]
#   libc_env_test ps4/src/libc_env.c  a variable read while another thread sets and clears some (ASan build)  [3.7 X-KONSOL]
#   pad_driver_test ps4/patches/sdl_ps4_joystick.c  the console's SDL joystick driver as patched, on a FAKE console (hot-plug, away, GUIDs) [3.5 PS4-KOL]
#                 (the last one needs the toolchains folder: PS4_TOOLCHAINS, default <repo>/../../toolchains; skipped with a note without it)
#                 only with the 2nd and 3rd arguments: a host desk check build dir (target ps4_net_host_test built) and a free
#                 port of the job's port block (the server binds 0.0.0.0:<port>): host_tests.sh <out> <host build> <port>
# CPU protocol (bomberman-lt2/tools/cpu/CPU_PROTOCOL.md): take a slot before running it; the builds run under nice -n 10.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"; REPO="$(cd "${HERE}/../.." && pwd)"
OUT="${1:-${TMPDIR:-/tmp}/ps4_host_tests}"; mkdir -p "${OUT}"
cd "${REPO}"
run() { echo "== $1"; shift; "$@"; }
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -Ips4/src ps4/tests/crash_test.cpp ps4/src/ps4_crash.cpp -o "${OUT}/crash_test"
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -DPS4IO_NO_REAL -Ips4/src ps4/tests/safe_io_test.cpp ps4/src/ps4_safe_io.cpp -o "${OUT}/safe_io_test"
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -Iapp20 -Ips4/src ps4/tests/pad_test.cpp app20/host/switch/docked_stylus.cpp \
  $(sdl2-config --cflags --libs) -o "${OUT}/pad_test"
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -Iapp20 -Iapp20/third_party/imgui -Ips4/src ps4/tests/ime_test.cpp ps4/src/ps4_ime.cpp \
  app20/host/switch/swkbd_bridge.cpp app20/third_party/imgui/imgui.cpp app20/third_party/imgui/imgui_draw.cpp \
  app20/third_party/imgui/imgui_tables.cpp app20/third_party/imgui/imgui_widgets.cpp -o "${OUT}/ime_test"
LE_R="-D__wrap_getenv=t_getenv -D__wrap_setenv=t_setenv -D__wrap_unsetenv=t_unsetenv -D__wrap_putenv=t_putenv"   # [3.7 X-KONSOL]
nice -n 10 cc -g -Wall -Wextra -fsanitize=address ${LE_R} -c ps4/src/libc_env.c -o "${OUT}/libc_env.o"
nice -n 10 c++ -std=c++20 -g -Wall -Wextra -fsanitize=address -pthread ps4/tests/libc_env_test.cpp "${OUT}/libc_env.o" -o "${OUT}/libc_env_test"
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -Ips4/src ps4/tests/room_meter_test.cpp -o "${OUT}/room_meter_test"
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -Ips4/src ps4/tests/voice_knobs_test.cpp -o "${OUT}/voice_knobs_test"   # [3.5 PS4-11]
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -pthread -Iapp20 -Ips4/src ps4/tests/voice_dev_test.cpp ps4/src/ps4_voice_dev.cpp \
  ps4/src/ps4_voice_fake.cpp app20/host/switch/voice_capture_owner.cpp app20/host/switch/voice_out_owner.cpp \
  app20/host/switch/voice_pcm.cpp -o "${OUT}/voice_dev_test"   # [3.5 PS4-11]
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -pthread -Iapp20 -Ips4/src ps4/tests/mic_probe_test.cpp ps4/src/ps4_voice_dev.cpp \
  -o "${OUT}/mic_probe_test"   # [PS4-MIK-1]
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -Wno-unused-function -pthread -Iapp20 -Ips4/src ps4/tests/port_keep_test.cpp ps4/src/ps4_voice_dev.cpp \
  ps4/src/ps4_voice_fake.cpp app20/host/switch/voice_capture_owner.cpp app20/host/switch/voice_out_owner.cpp \
  app20/host/switch/voice_pcm.cpp -o "${OUT}/port_keep_test"   # [3.5 PS4-SES-PORT]
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -Ips4/src ps4/tests/pad_watch_test.cpp -o "${OUT}/pad_watch_test"   # [3.5 PS4-KOL]
nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -Wno-unused-function -Ips4/src ps4/tests/menu_sfx_policy_test.cpp -o "${OUT}/menu_sfx_policy_test"   # [3.7 Y-PS4IZLE]
# [3.7 Y-PS4FILTRE2] the display-filter pipeline: plain and under ThreadSanitizer (its workers, the hand-over, the destructor)
FPT_SRC="ps4/tests/filter_pipe_test.cpp ps4/src/ps4_filter.cpp app20/present/xbrz.cpp app20/present/hqx.cpp"
nice -n 10 c++ -std=c++20 -O2 -Wall -Wextra -pthread -Iapp20 -Ips4/src ${FPT_SRC} -o "${OUT}/filter_pipe_test"
nice -n 10 c++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=thread -pthread -Iapp20 -Ips4/src ${FPT_SRC} -o "${OUT}/filter_pipe_test_tsan"
# [3.7 Y-PS4GPU2] the GPU present path (ps4_gpu_filter.*) on the GLSL twins: a hidden SDL window with a GL 4.1 core context
GFT_SRC="ps4/tests/gpu_filter_test.cpp ps4/src/ps4_gpu_filter.cpp app20/present/xbrz.cpp app20/present/hqx.cpp"
nice -n 10 c++ -std=c++20 -O2 -Wall -Wextra -Iapp20 -Ips4/src -Ips4/probes/gpufilter ${GFT_SRC} $(sdl2-config --cflags --libs) \
  -framework OpenGL -o "${OUT}/gpu_filter_test"
# [3.7 Y-OYUNFILTRE] the filter host (check, watchdog, load) on SDL's software renderer: a check beside a game adds no load, waits while it is paused
nice -n 10 c++ -std=c++20 -O2 -Wall -Wextra -pthread -Iapp20 -Ips4/src -Ips4/probes/gpufilter ps4/tests/filter_host_test.cpp ps4/src/ps4_filter.cpp \
  ps4/src/ps4_gpu_filter.cpp app20/present/xbrz.cpp app20/present/hqx.cpp app20/present/filter_guard.cpp app20/present/filter_offer.cpp \
  app20/host/switch/filter_check.cpp app20/host/switch/sw2d_perf.cpp $(sdl2-config --cflags --libs) -framework OpenGL -o "${OUT}/filter_host_test"
# [3.5 PS4-COKME-1] the stdio locks, under ASan + UBSan (the models race on purpose when the lock is missing)
nice -n 10 cc -std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -Ips4/src -c ps4/src/ps4_stdio_lock.c -o "${OUT}/stdio_lock.o"
nice -n 10 c++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=address,undefined -pthread -Ips4/src ps4/tests/stdio_lock_test.cpp \
  "${OUT}/stdio_lock.o" -o "${OUT}/stdio_lock_test"
# [3.5 PS4-KOL] the patched console joystick driver in a copy of the SDL tree (symlinks; the stock file replaced by the patch script), the fake console
TC="${PS4_TOOLCHAINS:-$(cd "${REPO}/../.." 2>/dev/null && pwd)/toolchains}"
SDLSRC="$(ls -d "${TC}"/pacbrew-src/SDL-* 2>/dev/null | head -1 || true)"
OOINC="${TC}/openorbis/OpenOrbis/PS4Toolchain/include"
DRV=0
if [ -n "${SDLSRC}" ] && [ -d "${OOINC}" ]; then
  DT="${OUT}/sdl_tree"; rm -rf "${DT:?}"; mkdir -p "${DT}/src/joystick/ps4"
  ln -s "${SDLSRC}/include" "${DT}/include"
  for f in "${SDLSRC}"/src/*; do [ "$(basename "$f")" = joystick ] || ln -s "$f" "${DT}/src/"; done
  for f in "${SDLSRC}"/src/joystick/*; do [ "$(basename "$f")" = ps4 ] || ln -s "$f" "${DT}/src/joystick/"; done
  cp "${SDLSRC}/src/joystick/ps4/SDL_sysjoystick.c" "${DT}/src/joystick/ps4/SDL_sysjoystick.c"
  python3 -I ps4/patches/sdl_ps4pad_patch.py "${DT}"
  cp ps4/tests/pad_driver_shim.c "${DT}/src/joystick/ps4/pad_driver_shim.c"
  OOI="${OUT}/orbis_inc"; rm -rf "${OOI:?}"; mkdir -p "${OOI}"; ln -s "${OOINC}/orbis" "${OOI}/orbis"   # only the console's headers, not its libc
  CF="-std=gnu11 -O1 -Wall -D__PS4__ -include ps4/tests/pad_driver_compat.h -DSDL_JOYSTICK_PS4=1 -Wno-unused-function -I${DT}/src -I${DT}/include -I${OOI}"
  nice -n 10 cc ${CF} -c "${DT}/src/joystick/ps4/SDL_sysjoystick.c" -o "${OUT}/pad_drv.o"
  nice -n 10 cc ${CF} -c "${DT}/src/joystick/ps4/pad_driver_shim.c" -o "${OUT}/pad_shim.o"
  nice -n 10 c++ -std=c++20 -O1 -Wall -Wextra -I"${OOI}" ps4/tests/pad_driver_test.cpp "${OUT}/pad_drv.o" "${OUT}/pad_shim.o" -o "${OUT}/pad_driver_test"
  DRV=1
fi
run crash_test "${OUT}/crash_test"
run safe_io_test "${OUT}/safe_io_test"
run pad_test env SDL_VIDEODRIVER=dummy "${OUT}/pad_test"
run pad_watch_test "${OUT}/pad_watch_test"   # [3.5 PS4-KOL]
run stdio_lock_test "${OUT}/stdio_lock_test" --rounds 3   # [3.5 PS4-COKME-1]
if [ "${DRV}" = 1 ]; then run pad_driver_test "${OUT}/pad_driver_test"; else echo "== pad_driver_test SKIPPED: no toolchains folder (PS4_TOOLCHAINS)"; fi   # [3.5 PS4-KOL]
run libc_env_test "${OUT}/libc_env_test"   # [3.7 X-KONSOL]
run ime_test "${OUT}/ime_test"
run room_meter_test "${OUT}/room_meter_test"
run voice_knobs_test "${OUT}/voice_knobs_test"   # [3.5 PS4-11]
run voice_dev_test "${OUT}/voice_dev_test"       # [3.5 PS4-11] about 45 s (real-time fake devices)
run voice_dev_test_portreopen "${OUT}/voice_dev_test" --portreopen   # [3.5 PS4-SES-PORT] the same with the 03.61 open / close per use
run port_keep_test "${OUT}/port_keep_test"       # [3.5 PS4-SES-PORT] about 60 s
run mic_probe_test "${OUT}/mic_probe_test"       # [PS4-MIK-1] the microphone probe matrix on fake tables (about 15 s)
run menu_sfx_policy_test "${OUT}/menu_sfx_policy_test"   # [3.7 Y-PS4IZLE] (from the repository root: it reads session/sdl_io.cpp)
run filter_pipe_test "${OUT}/filter_pipe_test"             # [3.7 Y-PS4FILTRE2]
run filter_pipe_test_tsan env TSAN_OPTIONS=halt_on_error=1 "${OUT}/filter_pipe_test_tsan"   # [3.7 Y-PS4FILTRE2]
run gpu_shaders_fresh python3 -I ps4/probes/gpufilter/tools/gen_shaders.py --compose-only --check   # [3.7 Y-PS4GPU2 GPF-5]
run gpu_filter_test "${OUT}/gpu_filter_test"               # [3.7 Y-PS4GPU2]
run filter_host_test "${OUT}/filter_host_test"             # [3.7 Y-OYUNFILTRE]
if [ -n "${2:-}" ]; then
  run net_host_test "${2}/ps4_net_host_test" "${3:?a free port of the job port block}" "${OUT}"
  echo "host_tests: all eighteen (nineteen with the driver test) passed"
else
  echo "host_tests: all eighteen passed (net_host_test not run: no host build dir given)"
fi
