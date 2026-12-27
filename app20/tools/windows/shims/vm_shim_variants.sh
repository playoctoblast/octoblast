#!/usr/bin/env bash
# app20/tools/windows/shims/vm_shim_variants.sh -- TEST-ONLY link variants of blt2.exe (docs/WIN_SHIMS.md).
# Runs inside the VM (MSYS2 MINGW64) after `BLT2_WIN_SHIMS=1 BLT2_BUILD_APP=ON ... build_vm.sh` left its build dir:
#   prlctl exec "Windows 11" 'C:\msys64\usr\bin\env.exe' MSYSTEM=MINGW64 'C:\msys64\usr\bin\bash.exe' -lc \
#     'bash //Mac/Home/Downloads/blt2_20_stage/cmd/vm_shim_variants.sh'
# Relinks the same objects with other link-only objects (re-configure of CMAKE_EXE_LINKER_FLAGS, `ninja blt2`: nothing is
# recompiled) and keeps each result as C:\blt2_20\shims\variants\<name>\blt2_<name>.exe. These executables are NEVER packaged
# (they carry the marker build_vm.sh refuses). At the end the release flags are restored and the release blt2.exe is put
# back byte for byte.
#   probe         the release shims + probe_test.o: the guard, and the foreign-thread access-violation probe hook
#   noguard       acp_utf8_shim + probe_test.o, no veh_guard: melonDS's handler alone, to show audit R3
#   acp_noshim    veh_guard + probe_test.o (no acp_utf8_shim), manifest activeCodePage turned into a comment
#                 (test/patch_manifest_acp.py): the process runs in this Windows' real legacy ANSI code page with the
#                 plain getenv / fopen, to show RV-1
set -euo pipefail
export MSYSTEM=MINGW64
export PATH="/mingw64/bin:/usr/bin:$PATH"
S=/c/blt2_20/app20src
BD=/c/blt2_20/build-app20-win
SH=/c/blt2_20/shims
T=$SH/test
V=$SH/variants
OUT=//Mac/Home/Downloads/blt2_20_stage/shimt/variants
R=C:/blt2_20/shims/release
TT=C:/blt2_20/shims/test
[ -f "$BD/blt2.exe" ] && [ -f "$SH/release/veh_guard.o" ] && [ -f "$SH/release/acp_utf8_shim.o" ] \
  || { echo "vm_shim_variants: run build_vm.sh with BLT2_WIN_SHIMS=1 first" >&2; exit 1; }
rm -rf "${T:?}" "${V:?}"
mkdir -p "$T" "$V"
cp -f "$BD/blt2.exe" "$V/blt2_release_saved.exe"
sha256sum "$V/blt2_release_saved.exe" | tee "$V/release_before.sha256"

SHSRC=$S/app20/tools/windows/shims
gcc -O2 -Wall -Wextra -Werror -c "$SHSRC/test/probe_test.c" -o "$T/probe_test.o"
nm "$T"/*.o > "$V/test_objects_nm.txt"

relink() {
  local name=$1 objs=$2
  echo "=== variant $name: $objs ==="
  cmake "$BD" "-DCMAKE_EXE_LINKER_FLAGS=-static -static-libgcc -static-libstdc++ $objs" > "$V/$name.cmake.log" 2>&1
  local t0; t0=$(date +%s)
  ninja -C "$BD" blt2 > "$V/$name.ninja.log" 2>&1 || { tail -30 "$V/$name.ninja.log"; exit 1; }
  echo "$name: ninja $(( $(date +%s) - t0 )) s, $(grep -c '^\[' "$V/$name.ninja.log" || true) steps"
  mkdir -p "$V/$name"
  cp -f "$BD/blt2.exe" "$V/$name/blt2_$name.exe"
  cp -f "$BD/SDL2.dll" "$V/$name/"
  objdump -p "$V/$name/blt2_$name.exe" > "$V/$name/objdump_p.txt"
  { nm "$V/$name/blt2_$name.exe" | grep -E "AddVectoredExceptionHandler|__imp_(getenv|fopen|_stat64|CreateFileA)\$" || true; } > "$V/$name/nm.txt"
  grep -qaF "BLT2-SHIMTEST-NOT-FOR-PACKAGES" "$V/$name/blt2_$name.exe" || { echo "$name lacks the test marker" >&2; exit 1; }
  sha256sum "$V/$name/blt2_$name.exe" | tee "$V/$name/sha256.txt"
}
relink probe "$R/veh_guard.o $R/acp_utf8_shim.o $TT/probe_test.o"
relink noguard "$R/acp_utf8_shim.o $TT/probe_test.o"
relink acp_noshim "$R/veh_guard.o $TT/probe_test.o"
# the legacy-code-page variant: the manifest element that makes the ANSI code page UTF-8 becomes a comment
python3 "$(cygpath -w "$SHSRC/test/patch_manifest_acp.py")" "$(cygpath -w "$V/acp_noshim/blt2_acp_noshim.exe")" \
  > "$V/acp_noshim/patch.log" 2>&1 || { cat "$V/acp_noshim/patch.log"; exit 1; }
cat "$V/acp_noshim/patch.log"
objdump -p "$V/acp_noshim/blt2_acp_noshim.exe" > "$V/acp_noshim/objdump_p.txt"
sha256sum "$V/acp_noshim/blt2_acp_noshim.exe" | tee "$V/acp_noshim/sha256.txt"

echo "=== restore the release link flags; the release blt2.exe goes back byte for byte ==="
cmake "$BD" "-DCMAKE_EXE_LINKER_FLAGS=-static -static-libgcc -static-libstdc++ $R/veh_guard.o $R/acp_utf8_shim.o" \
  > "$V/restore.cmake.log" 2>&1
ninja -C "$BD" blt2 > "$V/restore.ninja.log" 2>&1
cp -f "$V/blt2_release_saved.exe" "$BD/blt2.exe"
sha256sum "$BD/blt2.exe" | tee "$V/release_after.sha256"
[ "$(cut -d' ' -f1 "$V/release_before.sha256")" = "$(cut -d' ' -f1 "$V/release_after.sha256")" ] || { echo "release exe changed" >&2; exit 1; }

# F6: no mkdir -p on a //Mac/ path; the Mac side creates shimt/variants/<name> beforehand
for n in probe noguard acp_noshim; do
  [ -d "$OUT/$n" ] || mkdir "$OUT/$n"
  cp -f "$V/$n/objdump_p.txt" "$V/$n/nm.txt" "$V/$n/sha256.txt" "$OUT/$n/"
done
cp -f "$V"/*.log "$V"/*.sha256 "$V/test_objects_nm.txt" "$OUT/"
echo "VARIANTS_OK"
