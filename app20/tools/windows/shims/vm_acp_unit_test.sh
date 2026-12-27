#!/usr/bin/env bash
# app20/tools/windows/shims/vm_acp_unit_test.sh -- unit test of acp_utf8_shim.o (RV-1, docs/WIN_SHIMS.md), inside the VM
# (MSYS2 MINGW64) after build_vm.sh with BLT2_WIN_SHIMS=1 (the objects are in C:\blt2_20\shims\release):
#   prlctl exec "Windows 11" 'C:\msys64\usr\bin\env.exe' MSYSTEM=MINGW64 'C:\msys64\usr\bin\bash.exe' -lc \
#     'bash //Mac/Home/Downloads/blt2_20_stage/cmd/vm_acp_unit_test.sh'
# Builds test/acp_shim_test.c twice: with no manifest (the legacy ANSI code page of this Windows) and with the app's UTF-8
# manifest (cmake/windows/blt2.rc), runs both with Turkish-letter paths and prints the `ACPT` summary lines. The test
# executables carry the test marker and are never packaged. Results -> the Mac stage folder shimt/out (the Mac side
# creates it); the VM work folder C:\blt2_20\shims\acp_unit is deleted at the end.
set -uo pipefail
export MSYSTEM=MINGW64
export PATH="/mingw64/bin:/usr/bin:$PATH"
export LC_ALL=C.UTF-8
M=//Mac/Home/Downloads/blt2_20_stage/shimt
OUT=$M/out
SRC=/c/blt2_20/app20src
SHSRC=$SRC/app20/tools/windows/shims
R=/c/blt2_20/shims/release
U=/c/blt2_20/shims/acp_unit
[ -f "$R/acp_utf8_shim.o" ] || { echo "vm_acp_unit_test: run build_vm.sh with BLT2_WIN_SHIMS=1 first" >&2; exit 1; }
[ -d "$OUT" ] || { echo "vm_acp_unit_test: the Mac side must create $OUT" >&2; exit 1; }
rm -rf "${U:?}"
mkdir -p "$U/work"
o=$'\xc3\xb6'; i=$'\xc4\xb1'; Sc=$'\xc5\x9e'
GK="G${o}khan Y${i}lmaz"
SU="${Sc}ule"
echo "ANSI code page of this Windows (registry, read only):"
reg query 'HKLM\SYSTEM\CurrentControlSet\Control\Nls\CodePage' //v ACP 2>&1 | tr -d '\r' | grep -E "ACP" | tee "$OUT/acp_unit_system_acp.txt"
gcc -O2 -Wall -Wextra -Werror -static "$SHSRC/test/acp_shim_test.c" "$R/acp_utf8_shim.o" -o "$U/acpt.exe" > "$OUT/acp_unit_build.log" 2>&1 \
  || { cat "$OUT/acp_unit_build.log"; exit 1; }
( cd "$SRC/app20/cmake/windows" && windres --input=blt2.rc --output="$(cygpath -w "$U/manifest_rc.o")" --output-format=coff ) \
  >> "$OUT/acp_unit_build.log" 2>&1 || { cat "$OUT/acp_unit_build.log"; exit 1; }
gcc -O2 -Wall -Wextra -Werror -static "$SHSRC/test/acp_shim_test.c" "$R/acp_utf8_shim.o" "$U/manifest_rc.o" -o "$U/acpt_utf8.exe" \
  >> "$OUT/acp_unit_build.log" 2>&1 || { cat "$OUT/acp_unit_build.log"; exit 1; }
rc_all=0
for m in legacy utf8; do
  exe=$U/acpt.exe; [ "$m" = utf8 ] && exe=$U/acpt_utf8.exe
  env BLT2_ACPT_GK="C:\\Users\\$GK" BLT2_ACPT_SU="$SU" BLT2_ACPT_ASCII=plain BLT2_WINSHIM_TRACE=1 \
    "$exe" "$m" "$(cygpath -w "$U/work")" > "$OUT/acp_unit_$m.log" 2>&1
  rc=$?
  echo "rc=$rc" >> "$OUT/acp_unit_$m.log"
  [ "$rc" = 0 ] || rc_all=1
  echo "unit $m: $(grep -E '^ACPT ' "$OUT/acp_unit_$m.log" | tail -1) rc=$rc"
done
rm -rf "${U:?}"
[ "$rc_all" = 0 ] && echo "ACP_UNIT_OK"
exit $rc_all
