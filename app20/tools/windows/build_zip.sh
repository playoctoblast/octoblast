#!/bin/bash
# Canlı Windows x64 package (docs/RELEASE_2_0.md, docs/RELEASE_2_2_RC.md): assembles and checks BLT2-2.2-windows-x64.zip from the VM build
# (app20/tools/windows/build_vm.sh with BLT2_BUILD_APP=ON BLT2_CHANNEL=live BLT2_RELEASE_MODE=1 -> build-app20-win-live/bin/{blt2.exe,SDL2.dll})
# and the Windows relay (blt2-server.exe, cargo x86_64-pc-windows-gnu from net/blt2-net -> build-app20-win-live/bin/).
#
#   BLT2_VPS_ADDR=<server ip> app20/tools/windows/build_zip.sh [OUT_DIR]      (default OUT_DIR = build-app20-win-live/zip)
# Overrides (the 2.0.1 hotfix: other bin folder and zip name, same top folder and layout):
#   BLT2_ZIP_BIN_DIR=<dir with blt2.exe blt2-server.exe SDL2.dll>   (default build-app20-win-live/bin)
#   BLT2_ZIP_NAME=<zip file name>                                    (default BLT2-2.2-windows-x64.zip)
#   BLT2_ZIP_TOP=<top folder name>                                   (default "Bomberman Land Touch 2.2"; 2.0/2.0.1 used
#                                                                     "Bomberman Land Touch 2.0")
#
# Layout (top folder "Bomberman Land Touch 2.2"):
#   blt2.exe  blt2-server.exe  SDL2.dll  assets/{background.png,fonts/*.ttf}  rom/<ROM>
# and nothing else: no save, settings, log, licence/readme/markdown, bios/firmware, server address.
#
# [v3 pkg] BLT2_ZIP_V3=1: the public v3 ("Octoblast") package (docs/V3_PKG.md). The VM build is the v3 one
# (build_vm.sh with BLT2_V3_SETUP=ON); the package carries NO ROM (the player picks his own in the Kurulum), no BIOS,
# no save and no server address, and the v3 content audit (tools/pkg/v3_audit.py) must pass on the tree and the zip:
#   BLT2_ZIP_CHANNEL=test|live   (default test) names: top folder "Octoblast TEST" / "Octoblast", zip
#                                "Octoblast TEST (Windows x64).zip" / "Octoblast (Windows x64).zip"; blt2.exe's
#                                VERSIONINFO ProductName must be exactly that name
#   BLT2_V3_AUDIT_REPORT=<file>  the audit's report (default <OUT_DIR>/v3_audit_windows.txt)
#   Layout: blt2.exe  blt2-server.exe  SDL2.dll  assets/{background.png,fonts/*.ttf}  LICENSES/*.txt ([3.7 V-LISANS]
#   tools/licences/licences.py stage windows: GPL and AGPL texts, third-party notices, Rust crates, the source address)
#   [v3 r-host] next to the zip: KURULUM-INSTALL.txt, the install text (tools/pkg/windows_kurulum_v3.txt, Turkish then
#   English, names and version 3.7 filled in; UTF-8 with a BOM and CRLF line ends, so every Notepad shows the Turkish
#   letters and the line breaks); never inside the zip (the tree check refuses *.txt). It is audited and summed too.
# Without BLT2_ZIP_V3 the script is the 2.x one, unchanged (ROM inside, 2.2 names).
set -euo pipefail
D=$(cd "$(dirname "$0")/../../.." && pwd)
P=$(cd "$D/.." && pwd)
# release 2.2 RC: the project folder (bomberman-lt2, ROM and installed-app checks) sits next to the MAIN checkout; a linked
# worktree (wt/<name>) finds it through git's common dir. BLT2_PROJECT_PARENT overrides.
GC=$(git -C "$D" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
if [ -n "$GC" ] && [ -d "$GC/../../bomberman-lt2" ]; then P=$(cd "$GC/../.." && pwd); fi
P=${BLT2_PROJECT_PARENT:-$P}
IN=${BLT2_ZIP_BIN_DIR:-"$D/build-app20-win-live/bin"}
OUT=${1:-"$D/build-app20-win-live/zip"}
V3=${BLT2_ZIP_V3:-0}
if [ "$V3" = 1 ]; then   # [v3 pkg] the public v3 package: Octoblast names, no ROM
  case "${BLT2_ZIP_CHANNEL:-test}" in
    test) V3_NAME="Octoblast TEST" ;;
    live) V3_NAME="Octoblast" ;;
    *) echo "build_zip: BLT2_ZIP_CHANNEL wants test or live" >&2; exit 2 ;;
  esac
  TOP=${BLT2_ZIP_TOP:-"$V3_NAME"}
  ZIPN=${BLT2_ZIP_NAME:-"$V3_NAME (Windows x64).zip"}
else
  TOP=${BLT2_ZIP_TOP:-"Bomberman Land Touch 2.2"}
  ZIPN=${BLT2_ZIP_NAME:-BLT2-2.2-windows-x64.zip}
fi
ROM_NAME="Bomberman Land Touch! 2 (Europe) (En,Fr,De,Es,It).nds"
ROM="$P/bomberman-lt2/rom/$ROM_NAME"
ROM_SHA1=a6818fae967e9b9651e52d2a3ffa71d048f8a0e1
ASSETS="$D/app20/assets"
# only a checkout without a local list (the public source) may go on without an address (tools/pkg/audit_addr.sh prints the note)
. "$D/tools/pkg/audit_addr.sh"
audit_addr_args "$D" build_zip
[ ${#AUD_ADDR[@]} -gt 0 ] || : "${BLT2_VPS_ADDR:?set BLT2_VPS_ADDR=<server ip> so the package can be checked for the server address}"
fail() { echo "build_zip: $*" >&2; exit 3; }
# shellcheck source=../macos/package_checks.sh
source "$D/app20/tools/macos/package_checks.sh"
VPS_ADDR=${BLT2_VPS_ADDR:-}
VPS_ADDR=${VPS_ADDR%%:*}

for f in "$IN/blt2.exe" "$IN/blt2-server.exe" "$IN/SDL2.dll" "$ASSETS/background.png" "$ASSETS/fonts/Baloo2-ExtraBold.ttf" \
         "$ASSETS/fonts/LuckiestGuy-Regular.ttf" "$ASSETS/fonts/Nunito-Black.ttf" "$ASSETS/fonts/Nunito-Bold.ttf"; do
  [ -f "$f" ] || fail "input missing: $f"
done
if [ "$V3" != 1 ]; then   # the 2.x package carries the ROM; the v3 one never does
  [ -f "$ROM" ] || fail "input missing: $ROM"
  [ "$(shasum -a 1 "$ROM" | cut -d' ' -f1)" = "$ROM_SHA1" ] || fail "ROM SHA-1 mismatch"
fi
for e in blt2.exe blt2-server.exe SDL2.dll; do
  file -b "$IN/$e" | grep -q 'PE32+ executable.*x86-64' || fail "$e is not a PE32+ x86-64 file"
done

ST="$OUT/staging/$TOP"
rm -rf "${OUT:?}/staging"
mkdir -p "$ST/assets/fonts"
[ "$V3" = 1 ] || mkdir -p "$ST/rom"
cp "$IN/blt2.exe" "$IN/blt2-server.exe" "$IN/SDL2.dll" "$ST/"
cp "$ASSETS/background.png" "$ST/assets/"
cp "$ASSETS"/fonts/{Baloo2-ExtraBold,LuckiestGuy-Regular,Nunito-Black,Nunito-Bold}.ttf "$ST/assets/fonts/"
[ "$V3" = 1 ] || cp "$ROM" "$ST/rom/$ROM_NAME"
LICENCE_FILES=
if [ "$V3" = 1 ]; then   # [3.7 V-LISANS] the version is the one of the install text below
  LIC="$D/tools/licences/licences.py"
  python3 -I "$LIC" check || fail "the licence list needs attention (tools/licences/components.json)"
  python3 -I "$LIC" crates check --target x86_64-pc-windows-gnu || fail "a Rust crate of blt2-server has no licence entry"
  LIC_STRICT=(); [ "${BLT2_ZIP_CHANNEL:-test}" = live ] && LIC_STRICT=(--strict)
  python3 -I "$LIC" stage windows "$ST/LICENSES" --name "$V3_NAME" --version 3.7 ${LIC_STRICT[@]+"${LIC_STRICT[@]}"} \
    || fail "the licence folder could not be made"
  LICENCE_FILES=$(python3 -I "$LIC" list windows | sed 's|^|LICENSES/|')
fi
xattr -cr "$OUT/staging" 2>/dev/null || true

WANT="assets/background.png
assets/fonts/Baloo2-ExtraBold.ttf
assets/fonts/LuckiestGuy-Regular.ttf
assets/fonts/Nunito-Black.ttf
assets/fonts/Nunito-Bold.ttf
blt2-server.exe
blt2.exe
rom/$ROM_NAME
SDL2.dll"
[ "$V3" = 1 ] && WANT=$(printf '%s\n%s\n' "$WANT" "$LICENCE_FILES" | grep -v '^rom/')
check_win_tree() {  # folder (the top folder)
  local t=$1 have
  have=$(cd "$t" && find . -type f | sed 's|^\./||' | LC_ALL=C sort)
  [ "$have" = "$(printf '%s\n' "$WANT" | LC_ALL=C sort)" ] || { diff <(printf '%s\n' "$WANT" | LC_ALL=C sort) <(printf '%s\n' "$have") >&2 || true; fail "the package holds other files than the allowlist"; }
  if find "$t" \( -iname '*.sav' -o -iname '*.dsv' -o -name 'launcher_settings.json' -o -name 'input_config.json' -o -name 'performance-*.jsonl' \
        -o -iname '*.log' -o -iname 'licen[cs]e*' -o -iname 'readme*' -o -iname '*.md' -o -iname '*.txt' -o -iname saves -o -iname bios -o -iname logs \
        -o -name '.DS_Store' -o -name '._*' -o -iname '*.bin' -o -iname 'bios7*' -o -iname 'bios9*' -o -iname 'firmware*' -o -iname '*.rom' \) | { [ "$V3" = 1 ] && grep -v -E '/LICENSES(/[^/]+)?$' || cat; } | grep .; then
    fail "a save, settings, log, licence, readme, bios or firmware entry is inside the package (above)"
  fi
  local f
  while IFS= read -r f; do
    no_vps_addr "$t/$f"
    no_generic_addr "$t/$f"
  done <<< "$have"
}
check_win_tree "$ST"
echo "tree checks: OK (allowlist, forbidden files, no server address)"

rm -f "${OUT:?}/$ZIPN"
(cd "$OUT/staging" && zip -X -r -q "../$ZIPN" "$TOP")
unzip -tq "$OUT/$ZIPN" >/dev/null || fail "zip test failed"
unzip -Z1 "$OUT/$ZIPN" | grep -E '(^|/)__MACOSX/|(^|/)\._|\.DS_Store' && fail "zip holds Mac metadata"
# the zip itself, extracted: same checks
X="$OUT/verify"
rm -rf "${X:?}"; mkdir -p "$X"
unzip -q "$OUT/$ZIPN" -d "$X"
check_win_tree "$X/$TOP"
CMP_LIST=(blt2.exe blt2-server.exe SDL2.dll)
[ "$V3" = 1 ] || CMP_LIST+=("rom/$ROM_NAME")
for e in "${CMP_LIST[@]}"; do
  cmp "$ST/$e" "$X/$TOP/$e" || fail "$e differs after unzip"
done
rm -rf "${X:?}"
if [ "$V3" = 1 ]; then   # [v3 r-host] the install text next to the zip (names and version filled in; BOM + CRLF)
  NOTE_SRC="$D/tools/pkg/windows_kurulum_v3.txt"
  NOTE="$OUT/KURULUM-INSTALL.txt"
  [ -f "$NOTE_SRC" ] || fail "install text missing: $NOTE_SRC"
  { printf '\xef\xbb\xbf'
    sed -e "s|@NAME@|$V3_NAME|g" -e "s|@ZIP@|$ZIPN|g" -e "s|@TOP@|$TOP|g" -e "s|@VERSION@|3.7|g" -e 's/$/\r/' "$NOTE_SRC"
  } > "$NOTE"
  grep -q '@[A-Z]*@' "$NOTE" && fail "KURULUM-INSTALL.txt has an unfilled placeholder"
fi
if [ "$V3" = 1 ]; then   # [v3 pkg] the content audit on the staged tree and the zip (VERSIONINFO ProductName = TOP)
  AUD_REPORT=${BLT2_V3_AUDIT_REPORT:-"$OUT/v3_audit_windows.txt"}
  if ! python3 -I "$D/tools/pkg/v3_audit.py" ${AUD_ADDR[@]+"${AUD_ADDR[@]}"} --expect-brand "$TOP" --expect-exact "$ST" "$OUT/$ZIPN" "$NOTE" > "$AUD_REPORT" 2>&1; then
    grep -E '^(FAIL|v3_audit)' "$AUD_REPORT" >&2 || tail -20 "$AUD_REPORT" >&2
    rm -f "${OUT:?}/$ZIPN" "${NOTE:?}"
    fail "v3 content audit failed (report: $AUD_REPORT)"
  fi
  echo "v3 content audit: $(tail -1 "$AUD_REPORT")"
fi
(cd "$OUT" && shasum -a 256 "$ZIPN" > SHA256SUMS.txt && (cd staging && find "$TOP" -type f -print0 | sort -z | xargs -0 shasum -a 256) >> SHA256SUMS.txt)
if [ "$V3" = 1 ]; then (cd "$OUT" && shasum -a 256 KURULUM-INSTALL.txt >> SHA256SUMS.txt); fi
echo "zip: $OUT/$ZIPN ($(du -h "$OUT/$ZIPN" | cut -f1))"
cat "$OUT/SHA256SUMS.txt"
