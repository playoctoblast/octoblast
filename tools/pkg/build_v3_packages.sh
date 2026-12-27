#!/usr/bin/env bash
# build_v3_packages.sh: the public v3 ("Octoblast") package set, built and audited (docs/V3_PKG.md).
#
#   tools/pkg/build_v3_packages.sh [--channel test|live] [--out DIR] [--bios-dir DIR] [--rom FILE] [--skip-vm-tests] [STEP...]
#     STEP: mac | windows | switch | server | audit | sums | all (default: all = mac windows switch server audit sums)
#
# Output: <checkout>/out/v3-pkg/ (git-ignored; never dist/), or --out DIR (e.g. a separate folder per channel):
#   mac/          Octoblast[ TEST].app + "Octoblast[ TEST] (macOS).zip"       app20/tools/macos/build_app.sh --v3
#                 + KURULUM-INSTALL.txt ([v3 r-host] tools/pkg/mac_kurulum_v3.txt); version 3.0, the 3.0 icon
#   windows/      "Octoblast[ TEST] (Windows x64).zip"                         build_vm.sh (VM) + build_zip.sh (v3 mode)
#                 + KURULUM-INSTALL.txt ([v3 r-host] tools/pkg/windows_kurulum_v3.txt); blt2.exe: version 3.0, the icon
#                 blt2.exe links the Windows shims (BLT2_WIN_SHIMS=1: app20/tools/windows/shims/, docs/WIN_SHIMS.md;
#                 no identity input): the R3 guard, and UTF-8 paths on a legacy code page. build_vm.sh's gate 3b fails
#                 unless every shimmed import is gone. (Windows 7 is not supported since 3.5, ruling 179.)
#   switch/       "Octoblast (Switch).zip" = octoblast.nro alone, no folder;  app20/host/switch/package_v3.sh
#                 ([v3 r-host] ruling 85: TEST = "Octoblast TEST (Switch).zip" with octoblast_test.nro)
#                 KURULUM-INSTALL.txt (copy the one file into sdmc:/switch/octoblast/, TEST sdmc:/switch/octoblast_test/;
#                 ROM and BIOS only in sdmc:/switch/octoblast/; never a switch folder: PKG-8)
#   server-kit/   octoblast-server-kit/ + octoblast-server-kit.tar.gz          tools/pkg/build_server_kit.sh
#   audit/        AUDIT.txt, AUDIT.json (tools/pkg/v3_audit.py over the four package folders), the per-step reports
#   debug/        the Switch ELF (symbols for crash logs; never distributed, not audited)
#   SHA256SUMS    every file of the four package folders and debug/
# Build trees: <checkout>-target/ next to the worktree (wt/<name>-target), or BLT2_PKG_BUILD_ROOT.
#
# Rules: CPU protocol (bomberman-lt2/tools/cpu/CPU_PROTOCOL.md: one slot per step, -j4, nice 10 (no utility QoS since 10 Nov); waits
# while cpu.lock is taken); the Windows VM only through prlctl (build_vm.sh), suspended after the step; never
# /Applications, never dist/, never the owner's data folders; the x86_64 Mac slice is built, never run; no downloads
# (cargo --offline). The server address is never typed or stored: BLT2_VPS_ADDR, or the first IPv4 line of the local
# <git common dir>/info/forbidden (owner's Mac only), feeds the "not in the package" checks and is never printed.
set -euo pipefail

D=$(cd "$(dirname "$0")/../.." && pwd)
CHANNEL=test
BIOS_DIR=
ROM=
VM_TESTS=1
OUT_ARG=
STEPS=()
while [ $# -gt 0 ]; do
  case "$1" in
    --channel) shift; CHANNEL=${1:-}; [ "$CHANNEL" = test ] || [ "$CHANNEL" = live ] || { echo "--channel test|live" >&2; exit 2; } ;;
    --out) shift; OUT_ARG=${1:?--out DIR} ;;
    --bios-dir) shift; BIOS_DIR=${1:?--bios-dir DIR} ;;
    --rom) shift; ROM=${1:?--rom FILE} ;;
    --skip-vm-tests) VM_TESTS=0 ;;
    -h|--help) sed -n '2,25p' "$0"; exit 0 ;;
    mac|windows|switch|server|audit|sums) STEPS+=("$1") ;;
    all) STEPS+=(mac windows switch server audit sums) ;;
    *) echo "build_v3_packages: unknown argument '$1'" >&2; exit 2 ;;
  esac
  shift
done
[ ${#STEPS[@]} -gt 0 ] || STEPS=(mac windows switch server audit sums)

# [3.7 U-SURUM, VERS-37] never a package set with two versions in it
python3 -I "$D/tools/pkg/version_check.py" || { echo "build_v3_packages: the version is not the same everywhere" >&2; exit 3; }
OUT=${OUT_ARG:-"$D/out/v3-pkg"}
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd -P)
case "$OUT" in */dist|*/dist/*|*/dist-*|/Applications|/Applications/*) echo "build_v3_packages: --out must not be dist/ or /Applications" >&2; exit 2 ;; esac
BR=${BLT2_PKG_BUILD_ROOT:-"$(dirname "$D")/$(basename "$D")-target"}
LOGS="$BR/logs"
mkdir -p "$OUT/audit" "$LOGS"
if [ "$CHANNEL" = live ]; then NAME="Octoblast"; else NAME="Octoblast TEST"; fi
GC=$(git -C "$D" rev-parse --path-format=absolute --git-common-dir)
CPU_DIR=${BLT2_CPU_DIR:-"$(cd "$GC/.." && pwd)/../bomberman-lt2/tools/cpu"}
# [SEC-7, SEC1-18] the compilers rewrite the checkout and the build root in __FILE__/assert/log paths: no build machine user name or
# folder layout in the shipped NRO (the Mac app's build_app.sh does the same; compiler flags only, no identity input)
PATHMAP="-ffile-prefix-map=$D/=/src/;-ffile-prefix-map=$BR/=/build/"   # a CMake list: added by tools/pkg/cmake/path_map_flags.cmake
# [CLEAN-TAK-1] the WM layers A/C of every package (BLT2_WM_LAYER old|clean; default: tools/pkg/wm_layer.sh, the one switch).
# The Mac step (build_app.sh) and the Windows step (build_vm.sh) read it themselves; the Switch step passes it to CMake here.
. "$D/tools/pkg/wm_layer.sh"
WM_LAYER=$(wm_layer_get "$D") || exit 2
export BLT2_WM_LAYER=$WM_LAYER
N=(nice -n 10)   # [v3.1] CPU protocol of 10 Nov 2026: nice only, never taskpolicy -c utility (it kept the work on the E-cores)
export PATH="$HOME/.cargo/bin:$PATH" DEVKITPRO=${DEVKITPRO:-/opt/devkitpro}

say() { printf '[v3-pkg] %s\n' "$*"; }
die() { printf '[v3-pkg] ERROR: %s\n' "$*" >&2; exit 3; }
# [3.6 H-IZ-GUNLUK, CLEAN-TAK-1 R-3] a TEST package of the OLD layer carries the same name, bundle id and data folder as the clean TEST
# package (the channel decides them): installed over each other, the later one wins and both read the same settings and saves.
# 3.5+ TEST packages are clean by default; an old-layer one is a deliberate comparison build. The running app shows its layer in the
# version line ("TEST · ağ v1" / "TEST · ağ v2"; until 3.6 "eski ağ" / "temiz ağ") and in its log; say so here, so a package round does not mix them up by accident.
if [ "$CHANNEL" = test ] && [ "$WM_LAYER" = old ]; then
  say "NOTICE: BLT2_WM_LAYER=old on the TEST channel: this package has the SAME app name, bundle id and data folder as the clean TEST package. Install it only where no clean TEST app is wanted, and note its layer in the test record (the version line says 'ağ v1')."
fi

# the server address for the "not in the package" checks (never echoed)
if [ -z "${BLT2_VPS_ADDR:-}" ] && [ -f "$GC/info/forbidden" ]; then
  BLT2_VPS_ADDR=$(grep -E -m1 '^[0-9]{1,3}(\.[0-9]{1,3}){3}$' "$GC/info/forbidden" || true)
fi
. "$D/tools/pkg/audit_addr.sh"
audit_addr_args "$D" build_v3_packages   # the public source has none and goes on with a note
if [ -n "${BLT2_VPS_ADDR:-}" ]; then export BLT2_VPS_ADDR
else [ ${#AUD_ADDR[@]} -gt 0 ] || die "no server address for the package checks: set BLT2_VPS_ADDR (it is never stored or printed)"; fi

# ── CPU protocol: one slot per step ─────────────────────────────────────────────────────────────────────────────────
SLOT=
release_slot() {
  if [ -n "$SLOT" ] && [ "$(awk '{print $1; exit}' "$SLOT" 2>/dev/null)" = "$TAG" ]; then printf 'free\n' > "$SLOT"; fi
  SLOT=
}
take_slot() {  # TAG
  TAG=$1
  [ -d "$CPU_DIR/cpu.slots" ] || die "CPU protocol folder not found: $CPU_DIR (set BLT2_CPU_DIR)"
  while :; do
    if [ "$(tr -d '\r\n ' < "$CPU_DIR/cpu.lock")" = free ]; then
      for s in "$CPU_DIR"/cpu.slots/slot1 "$CPU_DIR"/cpu.slots/slot2; do
        if [ "$(tr -d '\r\n ' < "$s")" = free ]; then
          printf '%s %s\n' "$TAG" "$(date +%H:%M:%S)" > "$s"; SLOT=$s
          say "took $(basename "$s") ($TAG)"; return 0
        fi
      done
    fi
    sleep 30
  done
}
VM_UP=0
on_exit() {
  local rc=$?
  set +e
  if [ "$VM_UP" = 1 ]; then prlctl suspend "Windows 11" >/dev/null 2>&1; say "VM suspended"; fi
  release_slot
  exit $rc
}
trap on_exit EXIT INT TERM

# ── steps ───────────────────────────────────────────────────────────────────────────────────────────────────────────
step_mac() {
  take_slot "V3-PKG-MAC"
  rm -rf "${OUT:?}/mac"
  BLT2_PKG_BUILD_ROOT="$BR" BLT2_V3_AUDIT_REPORT="$OUT/audit/mac.txt" "${N[@]}" \
    "$D/app20/tools/macos/build_app.sh" --v3 --channel "$CHANNEL" --real-session --zip --out "$OUT/mac" \
    > "$LOGS/pkg-mac.log" 2>&1 || { tail -30 "$LOGS/pkg-mac.log" >&2; die "Mac package failed ($LOGS/pkg-mac.log)"; }
  tail -8 "$LOGS/pkg-mac.log"
  release_slot
}

step_windows() {
  local W="$BR/win-v3" STAGE="$HOME/Downloads/blt2_20_stage"
  take_slot "V3-PKG-WIN"
  rm -rf "${W:?}"
  say "Windows: blt2.exe in the VM (build_vm.sh, real session, v3 $CHANNEL; suspends the VM when done)"
  BLT2_BUILD_APP=ON BLT2_CHANNEL="$CHANNEL" BLT2_V3_SETUP=ON BLT2_RELEASE_MODE=1 BLT2_WIN_SHIMS=1 BLT2_CPU_HELD=1 \
    BLT2_MAC_OUT_DIR="$W" "$D/app20/tools/windows/build_vm.sh" > "$LOGS/win-build.log" 2>&1 \
    || { tail -40 "$LOGS/win-build.log" >&2; die "VM build failed ($LOGS/win-build.log)"; }
  # gate 3b ran and passed (every shimmed slot the shims')
  grep -q "^link shims: no AddVectoredExceptionHandler" "$LOGS/win-build.log" || die "the link shim gate (3b) did not run ($LOGS/win-build.log)"
  grep -E "build_seconds|warnings_total|identity=|static" "$W/logs/build_summary.txt" "$W/logs/identity_interp.txt" 2>/dev/null | sed -n 1,8p
  say "Windows: blt2-server.exe in the VM (vm_server_build.sh, cargo --offline --locked)"
  rm -rf "${STAGE:?}/net_src" "${STAGE:?}/out_net"
  mkdir -p "$STAGE/net_src/blt2-net" "$STAGE/out_net" "$STAGE/cmd"
  rsync -a --delete --exclude target --exclude 'target-*' --exclude '.DS_Store' "$D/net/blt2-net/" "$STAGE/net_src/blt2-net/"
  # [WIN-PKG-1] the VM's cargo cache is the 1.0 one and lacks newer crates (chacha20poly1305, ...; the same fix as VM-2 in
  # v3win_stage.sh): the Mac's offline registry cache is vendored next to the crate (cargo vendor --offline --locked, no network)
  rm -rf "${STAGE:?}/net_src/vendor"
  ( cd "$D/net/blt2-net" && cargo vendor --offline --locked "$STAGE/net_src/vendor" >/dev/null ) || die "cargo vendor --offline failed"
  mkdir -p "$STAGE/net_src/blt2-net/.cargo"
  printf '[source.crates-io]\nreplace-with = "vendored-sources"\n\n[source.vendored-sources]\ndirectory = "../vendor"\n' > "$STAGE/net_src/blt2-net/.cargo/config.toml"
  cp -f "$D/app20/tools/windows/vm_server_build.sh" "$D/app20/tools/windows/vm_tests_and_start.sh" "$STAGE/cmd/"
  [ "$(tr -d '\r\n ' < "$CPU_DIR/cpu.lock")" = free ] || die "cpu.lock was taken: a timing run started; the VM must not run now"
  prlctl resume "Windows 11" >/dev/null 2>&1 || prlctl start "Windows 11" >/dev/null 2>&1 || true
  VM_UP=1
  for _ in $(seq 1 30); do prlctl exec "Windows 11" cmd /c "echo VM_READY" >/dev/null 2>&1 && break; sleep 2; done
  prlctl exec "Windows 11" 'C:\msys64\usr\bin\env.exe' MSYSTEM=MINGW64 'C:\msys64\usr\bin\bash.exe' -lc \
    'bash //Mac/Home/Downloads/blt2_20_stage/cmd/vm_server_build.sh' > "$LOGS/win-server.log" 2>&1 \
    || { tail -30 "$LOGS/win-server.log" >&2; die "VM server build failed ($LOGS/win-server.log)"; }
  tail -4 "$LOGS/win-server.log"
  if [ "$VM_TESTS" = 1 ]; then
    say "Windows: app_tests, voice_tests, present_tests and two headless starts of blt2.exe (vm_tests_and_start.sh)"
    prlctl exec "Windows 11" 'C:\msys64\usr\bin\env.exe' MSYSTEM=MINGW64 "BLT2_CHANNEL=$CHANNEL" BLT2_V3_SETUP=ON \
      'C:\msys64\usr\bin\bash.exe' -lc 'bash //Mac/Home/Downloads/blt2_20_stage/cmd/vm_tests_and_start.sh' \
      > "$LOGS/win-tests.log" 2>&1 || true
    grep -E "rc=|tests passed|PASS|FAIL|failed" "$LOGS/win-tests.log" | sed -n 1,20p
    # [3.5 CILA-WIN, W3-5] vm_tests_and_start.sh ends with "VM_TESTS_RESULT failures=N": a failed test no longer goes by unseen
    if ! grep -q "^VM_TESTS_RESULT failures=0\$" "$LOGS/win-tests.log"; then
      if [ "${BLT2_PKG_VM_TESTS_ADVISORY:-0}" = 1 ]; then
        say "WARNING: the Windows VM tests did not all pass ($(grep '^VM_TESTS_RESULT' "$LOGS/win-tests.log" | tail -1)); advisory by BLT2_PKG_VM_TESTS_ADVISORY=1"
      else
        die "the Windows VM tests did not all pass ($(grep '^VM_TESTS_RESULT' "$LOGS/win-tests.log" | tail -1 || true)); see $LOGS/win-tests.log (BLT2_PKG_VM_TESTS_ADVISORY=1 only warns)"
      fi
    fi
    mkdir -p "$W/logs-tests"
    cp -f "$STAGE/out_app20/logs/"* "$W/logs-tests/" 2>/dev/null || true
  fi
  prlctl suspend "Windows 11" >/dev/null 2>&1 || true
  VM_UP=0
  say "VM suspended"
  cp -f "$STAGE/out_net/blt2-server.exe" "$W/bin/blt2-server.exe"
  rm -rf "${OUT:?}/windows"
  BLT2_ZIP_V3=1 BLT2_ZIP_CHANNEL="$CHANNEL" BLT2_ZIP_BIN_DIR="$W/bin" BLT2_V3_AUDIT_REPORT="$OUT/audit/windows.txt" \
    "${N[@]}" "$D/app20/tools/windows/build_zip.sh" "$OUT/windows" > "$LOGS/pkg-win.log" 2>&1 \
    || { tail -30 "$LOGS/pkg-win.log" >&2; die "Windows zip failed ($LOGS/pkg-win.log)"; }
  tail -6 "$LOGS/pkg-win.log"
  # the VM stage held copies of the sources, including the layer A/C files (Nintendo-derived): not kept
  rm -rf "${STAGE:?}"
  release_slot
}

step_switch() {
  local S="$BR/sw-v3" tag=sw-v3
  [ "$CHANNEL" = live ] && { S="$BR/sw-v3-live"; tag=sw-v3-live; }
  [ "$WM_LAYER" = clean ] && { S="$S-clean"; tag="$tag-clean"; }   # [CLEAN-TAK-1] own tree for the clean layers
  take_slot "V3-PKG-SW"
  # [v3 stage 4] -U: the hosting knobs always take the source default (BLT2_SWITCH_INET_HOST ON since stage 4), never a
  # value cached by an earlier configure of the reused tree (it said OFF before stage 4)
  # [v3.1 XR-CACHE] the same for every product knob of app20/host/switch/CMakeLists.txt that this line does not set
  # (a cached BLT2_SWITCH_GPU_BOOST=OFF of a test configure must not reach a release NRO: ruling 127 wants ON)
  local knob pat line knobs=(BLT2_SWITCH_INET_HOST BLT2_SWITCH_LAN_HOST BLT2_SWITCH_ONLINE_PARTY BLT2_SWITCH_GL_STANDARD
                             BLT2_SWITCH_GPU_BOOST BLT2_SWITCH_LDN BLT2_SWITCH_VOICE) uargs=()
  for knob in "${knobs[@]}"; do uargs+=("-U$knob"); done
  "${N[@]}" cmake -S "$D/app20/host/switch" -B "$S" -DCMAKE_TOOLCHAIN_FILE="$D/app20/cmake/switch.cmake" \
    "${uargs[@]}" \
    -UCMAKE_C_FLAGS -UCMAKE_CXX_FLAGS -DCMAKE_PROJECT_INCLUDE="$D/tools/pkg/cmake/path_map_flags.cmake" -DBLT2_PATH_MAP_FLAGS="$PATHMAP" \
    -DCMAKE_BUILD_TYPE=Release -DBLT2_RENDERER=soft -DBLT2_SWITCH_FLAVOUR=o3 -DBLT2_SWITCH_SESSION_STUB=OFF \
    -DBLT2_V3_SETUP=ON -DBLT2_CHANNEL="$CHANNEL" -DBLT2_WM_LAYER="$WM_LAYER" > "$LOGS/$tag.cfg" 2>&1 || { tail -30 "$LOGS/$tag.cfg" >&2; die "Switch configure failed"; }
  say "$(grep -o 'hosting knobs .*' "$LOGS/$tag.cfg" || echo 'hosting knobs: not in the configure log')"
  # the effective values of the other knobs, as the configure printed them (the CMakeLists.txt message lines)
  line=
  for knob in "${knobs[@]:2}"; do
    pat="$knob=[A-Za-z0-9]*"
    [ "$knob" = BLT2_SWITCH_VOICE ] && pat="voice chat [A-Za-z0-9]* ($pat)"   # the effective value and the cached choice
    line="$line $(grep -o -m1 "$pat" "$LOGS/$tag.cfg" || echo "$knob=?")"
  done
  say "product knobs$line"
  "${N[@]}" cmake --build "$S" -j4 > "$LOGS/$tag.build" 2>&1 || { grep -E "error" "$LOGS/$tag.build" | head >&2 || true; die "Switch build failed"; }   # [CILA-TOOLS PKG-RC] no "error" line: grep rc 1 must not end the script before die prints
  say "Switch NRO built ($(grep -c 'warning:' "$LOGS/$tag.build" || true) warnings)"
  rm -rf "${OUT:?}/switch"
  BLT2_V3_AUDIT_REPORT="$OUT/audit/switch.txt" "$D/app20/host/switch/package_v3.sh" "$S" "$OUT/switch" "$OUT/debug" \
    > "$LOGS/pkg-switch.log" 2>&1 || { tail -30 "$LOGS/pkg-switch.log" >&2; die "Switch package failed"; }
  tail -6 "$LOGS/pkg-switch.log"
  release_slot
}

step_server() {
  take_slot "V3-PKG-SRV"
  rm -rf "${OUT:?}/server-kit"
  BLT2_PKG_BUILD_ROOT="$BR" BLT2_V3_AUDIT_REPORT="$OUT/audit/server-kit.txt" "${N[@]}" \
    "$D/tools/pkg/build_server_kit.sh" --channel "$CHANNEL" "$OUT/server-kit" > "$LOGS/pkg-server.log" 2>&1 \
    || { tail -30 "$LOGS/pkg-server.log" >&2; die "server kit failed ($LOGS/pkg-server.log)"; }
  tail -6 "$LOGS/pkg-server.log"
  release_slot
}

step_audit() {
  local args=(--expect-brand Octoblast --json "$OUT/audit/AUDIT.json")
  [ "$CHANNEL" = live ] && args+=(--build-path fail)   # [SEC-7, SEC1-18] a live package never carries the build machine's user name
  [ -n "$BIOS_DIR" ] && args+=(--bios-dir "$BIOS_DIR")
  [ -n "$ROM" ] && args+=(--rom "$ROM")
  local dirs=()
  for p in mac windows switch server-kit; do [ -d "$OUT/$p" ] && dirs+=("$OUT/$p"); done
  [ ${#dirs[@]} -gt 0 ] || die "nothing to audit in $OUT"
  take_slot "V3-PKG-AUDIT"
  if "${N[@]}" python3 -I "$D/tools/pkg/v3_audit.py" ${AUD_ADDR[@]+"${AUD_ADDR[@]}"} "${args[@]}" "${dirs[@]}" > "$OUT/audit/AUDIT.txt" 2>&1; then
    say "audit: $(tail -1 "$OUT/audit/AUDIT.txt") ($(head -1 "$OUT/audit/AUDIT.txt"))"
  else
    grep -E '^(FAIL|v3_audit)' "$OUT/audit/AUDIT.txt" >&2
    die "audit FAILED: $OUT/audit/AUDIT.txt"
  fi
  release_slot
}

step_sums() {
  # [v3.1 MRG2-1] only the folders this run (or an earlier one) made: find on a missing one exits 1, and under
  # set -euo pipefail that ended the run with rc 1 although SHA256SUMS was complete
  local dirs=() p
  for p in mac windows switch server-kit debug; do [ -d "$OUT/$p" ] && dirs+=("$p"); done
  [ ${#dirs[@]} -gt 0 ] || die "nothing to checksum in $OUT"
  (cd "$OUT" && find "${dirs[@]}" -type f ! -name '.DS_Store' | LC_ALL=C sort \
     | while IFS= read -r f; do shasum -a 256 "$f"; done) > "$OUT/SHA256SUMS"
  say "SHA256SUMS: $(wc -l < "$OUT/SHA256SUMS" | tr -d ' ') files"
}

main() {
  say "channel $CHANNEL ($NAME), steps: ${STEPS[*]}; out $OUT; build trees $BR"
  for s in "${STEPS[@]}"; do
    "step_$s"
  done
  say "done"
}
# one line, parsed before it runs: an edit of this file during a long run cannot change what the run executes next
main; exit
