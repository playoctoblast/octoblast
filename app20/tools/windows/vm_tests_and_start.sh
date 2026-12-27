#!/usr/bin/env bash
# Run inside the VM (MSYS2 MINGW64) after build_vm.sh (BLT2_BUILD_APP=ON BLT2_CHANNEL=live BLT2_RELEASE_MODE=1) built blt2.exe:
#   prlctl exec "Windows 11" C:\msys64\usr\bin\env.exe MSYSTEM=MINGW64 C:\msys64\usr\bin\bash.exe -lc "bash //Mac/Home/Downloads/blt2_20_stage/cmd/vm_tests_and_start.sh"
# Builds app_tests (live channel) in its own configuration, runs it, then one headless start of blt2.exe (scratch data dir).
# [v3 integration 2] BLT2_CHANNEL (default live) and BLT2_V3_SETUP (default OFF) pick the tests' configuration, as build_vm.sh's
# (pass them through env.exe: ... env.exe MSYSTEM=MINGW64 BLT2_CHANNEL=test BLT2_V3_SETUP=ON ... bash.exe -lc ...). The same
# configuration also builds and runs voice_tests (unit: crypto vectors, the Rust golden vectors, jitter buffer, Opus) and
# present_tests (the filters' pure tests: the 59.5 check and watchdog, xBRZ, HQx incl. its YUV fingerprint, HQX-4). A second
# headless start with BLT2_DISPLAY_FILTER=xbrz walks the GL present mode's window rebuild (the dummy driver has no GL: the
# path's fallback is what runs).
# 3.5 CILA-WIN (WIN-1, W3-5, W3-8): ninja under MSYS2 bash can exit with a code whose low byte is 0 (the layer check returned
# 2816 = 0xB00, which `$?` reads as 0), so a failed build looked fine. ninja_ok decides by the log ("FAILED:") and by the
# files that must exist. The script ends with `VM_TESTS_RESULT failures=N` and exits with N != 0 when any step failed, so the
# package script can no longer overlook an `app_tests rc=3`.
# [3.7 Y-WINDOWS] a job with its own folders passes BLT2_VM_STAGE (the stage as the VM sees it, //Mac/Home/Downloads/...), BLT2_VM_WORK_DIR,
# BLT2_VM_SRC_DIR and BLT2_VM_BUILD_DIR (as build_vm.sh's), so it does not touch another job's; the defaults are the old folders.
set -uo pipefail
FAILS=0
ninja_ok() {   # LOG FILE... : the ninja call that wrote LOG is fine when it printed no "FAILED:" and every FILE exists
  local log=$1; shift
  grep -q '^FAILED:' "$log" && return 1
  local f; for f in "$@"; do [ -f "$f" ] || return 1; done
  return 0
}
# [3.7 Y-WINDOWS] build_vm.sh's rule VM-1 here too: the layer check starts bash.exe, which sometimes dies at its start under the emulated MSYS2;
# when that check is the ONLY failure, ninja runs again (at most 3 attempts), a failure of any other step is never retried
ninja_run() {   # LOG TARGET...
  local log=$1 n; shift
  : > "$log.all"
  for n in 1 2 3; do
    ninja -C $W/build-tests -j4 "$@" > "$log" 2>&1
    cat "$log" >> "$log.all"
    grep -q '^FAILED:' "$log" || return 0
    [ "$(grep '^FAILED:' "$log" | grep -vc 'blt2_check_layers')" = 0 ] || return 0
    echo "only blt2_check_layers failed (bash start flake), attempt $n"
  done
}
CH=${BLT2_CHANNEL:-live}
V3=${BLT2_V3_SETUP:-OFF}
export MSYSTEM=MINGW64
export BLT2_TEST_NO_PADS=1   # [3.7 X-ARAC, A-005] test apps open no game controller
export PATH="/mingw64/bin:/c/blt2/rust/cargo/bin:/usr/bin:$PATH"
M=${BLT2_VM_STAGE:-//Mac/Home/Downloads/blt2_20_stage}
W=${BLT2_VM_WORK_DIR:-/c/blt2_20}
OUT=$M/out_app20
S=${BLT2_VM_SRC_DIR:-$W/app20src}
L=$W/logs_app20
mkdir -p $L
BD=${BLT2_VM_BUILD_DIR:-$W/build-app20-win}
echo "=== app_tests ($CH channel, v3 $V3, stub session build of the tests only) ==="
rm -rf "${W:?}/build-tests"
# test-only link helper: the tests reference EngineSession::read_ram (inline virtual) which needs session/ram_view.cpp; the GNU PE linker cannot ignore it.
# Release 2.2 RC: ram_view.cpp now calls v22::read_teams (session/v22_ram.cpp), and a bare object in CMAKE_EXE_LINKER_FLAGS also broke CMake's
# compiler check (try_compile links it too). Both go into a static archive appended after the objects (CMAKE_CXX_STANDARD_LIBRARIES): members are
# pulled only where referenced.
rm -f $W/ram_view_test.o $W/v22_ram_test.o $W/libramview_test.a
g++ -std=c++17 -O2 -I$S/app20 -c $S/app20/session/ram_view.cpp -o $W/ram_view_test.o || exit 1
g++ -std=c++17 -O2 -I$S/app20 -c $S/app20/session/v22_ram.cpp -o $W/v22_ram_test.o || exit 1
ar rcs $W/libramview_test.a $W/ram_view_test.o $W/v22_ram_test.o || exit 1
cmake -S $S/app20 -B $W/build-tests -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=$S/app20/cmake/windows.cmake \
  -DCMAKE_EXE_LINKER_FLAGS="-static -static-libgcc -static-libstdc++" -DCMAKE_CXX_STANDARD_LIBRARIES="$(cygpath -m "$W/libramview_test.a")" \
  -DBLT2_CHANNEL=$CH -DBLT2_V3_SETUP=$V3 -DBLT2_BUILD_APP=OFF -DBLT2_BUILD_HOST=OFF -DBLT2_BUILD_UI_HOST=OFF > $L/tests_cmake.log 2>&1 || { tail -20 $L/tests_cmake.log; exit 1; }
ninja_run $L/tests_build.log app_tests
ninja_ok $L/tests_build.log $W/build-tests/app_tests.exe || { tail -30 $L/tests_build.log; echo "VM_TESTS_RESULT failures=1 (app_tests build)"; exit 1; }
$W/build-tests/app_tests.exe > $L/app_tests.log 2>&1; rc=$?; echo "app_tests rc=$rc"; [ $rc = 0 ] || FAILS=$((FAILS + 1)); tail -4 $L/app_tests.log
cp -f $L/app_tests.log $L/tests_build.log $OUT/logs/
echo "=== voice_tests unit, present_tests (same configuration) ==="
ninja_run $L/tests_build2.log voice_tests present_tests
ninja_ok $L/tests_build2.log $W/build-tests/voice_tests.exe $W/build-tests/present_tests.exe; rc=$?
echo "voice/present build rc=$rc"; [ $rc = 0 ] || FAILS=$((FAILS + 1)); grep -c "warning:" $L/tests_build2.log.all
cp -f /mingw64/bin/SDL2.dll $W/build-tests/ 2>/dev/null
G=$S/net/blt2-net/tests/golden/b2v1_vectors.txt
$W/build-tests/voice_tests.exe unit $G > $L/voice_tests.log 2>&1; rc=$?; echo "voice_tests unit rc=$rc"; [ $rc = 0 ] || FAILS=$((FAILS + 1)); tail -4 $L/voice_tests.log
$W/build-tests/present_tests.exe > $L/present_tests.log 2>&1; rc=$?; echo "present_tests rc=$rc"; [ $rc = 0 ] || FAILS=$((FAILS + 1)); tail -6 $L/present_tests.log
cp -f $L/tests_build2.log $L/voice_tests.log $L/present_tests.log $OUT/logs/
echo "=== headless start of blt2.exe (UI mode, scratch data dir) ==="
mkdir -p $L/start/cfg $L/start/shots
rm -rf $L/start/cfg/* 
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy BLT2_NO_EXTERNAL_OPEN=1 BLT2_CONFIG_DIR=$L/start/cfg BLT2_UI_SHOT_DIR=$L/start/shots \
  $BD/blt2.exe --headless --size 1280x720 --frames 120 --shot $L/start/shots/start.png > $L/start/out.log 2>&1; rc=$?; echo "start rc=$rc"; [ $rc = 0 ] || FAILS=$((FAILS + 1))
tail -5 $L/start/out.log
ls -l $L/start/shots; find $L/start/cfg -type f | head
cp -f $L/start/shots/start.png $OUT/logs/win_start.png 2>/dev/null
cp -f $L/start/out.log $OUT/logs/win_start.log
echo "=== headless start with BLT2_DISPLAY_FILTER=xbrz (the GL present mode's window rebuild; dummy driver) ==="
mkdir -p $L/start_gl/cfg $L/start_gl/shots
rm -rf $L/start_gl/cfg/*
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy BLT2_NO_EXTERNAL_OPEN=1 BLT2_CONFIG_DIR=$L/start_gl/cfg BLT2_UI_SHOT_DIR=$L/start_gl/shots \
  BLT2_DISPLAY_FILTER=xbrz $BD/blt2.exe --headless --size 1280x720 --frames 120 --shot $L/start_gl/shots/start.png > $L/start_gl/out.log 2>&1; rc=$?; echo "start (xbrz) rc=$rc"; [ $rc = 0 ] || FAILS=$((FAILS + 1))
tail -8 $L/start_gl/out.log
cp -f $L/start_gl/shots/start.png $OUT/logs/win_start_xbrz.png 2>/dev/null
cp -f $L/start_gl/out.log $OUT/logs/win_start_xbrz.log
echo "VM_TESTS_RESULT failures=$FAILS"
[ "$FAILS" = 0 ]
