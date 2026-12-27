#!/bin/bash
# U3 (track D): automatic checks for the macOS TEST package
# (`dist-test-u3/Bomberman Land Touch! 2 TEST.app`, docs/U3_PLAN.md §5 track D,
# §8 R9; adapted from wp3/tools/package_checks.sh).
#
# Enforces:
#   - exact allowlist: Info.plist, MacOS/blt2, MacOS/blt2-server,
#     Frameworks/libSDL2-2.0.0.dylib, Resources/AppIcon.icns,
#     Resources/rom/<ROM>, Resources/assets/background.png, and the four
#     shipped OFL/Apache fonts under Resources/assets/fonts/*.ttf;
#     with BLT2_PKG_LICENCES=<product> (the v3 packages, 3.7 V-LISANS) also the licence folder Resources/LICENSES, exactly the
#     files tools/licences/licences.py lists and with their exact text;
#   - one executable per role (MacOS/blt2 is the single UI+game binary,
#     MacOS/blt2-server is the LAN server; no separate launcher or runner);
#   - no save (*.sav, *.dsv, saves/), settings (launcher_settings.json,
#     input_config.json), log (performance-*.jsonl, logs/, *.log), loose licence /
#     readme / markdown / text file (outside that folder), BIOS or firmware dump (bios/,
#     bios7*, bios9*, firmware*, *.bin, *.rom), or .DS_Store / AppleDouble;
#   - no server address: neither a generic <IPv4>:26700/26790 literal (RFC 5737
#     documentation addresses and loopback allowed) nor BLT2_VPS_ADDR (whole or
#     any 8-byte piece);
#   - universal slices (arm64 + x86_64) present in every Mach-O, and blt2 links
#     @executable_path/../Frameworks/libSDL2-2.0.0.dylib in both slices;
#   - valid ad-hoc code signature on every Mach-O and the bundle (--deep --strict).
#
# Can be sourced by build_app.sh / package_checks_selftest.sh or run directly:
#   BLT2_VPS_ADDR=<ip> app20/tools/macos/package_checks.sh [APP_PATH]
#   BLT2_VPS_ADDR=<ip> app20/tools/macos/package_checks.sh --selftest [SCRATCH_DIR]

ROM_NAME=${ROM_NAME:-"Bomberman Land Touch! 2 (Europe) (En,Fr,De,Es,It).nds"}
BUNDLE_ID=${BUNDLE_ID:-"com.bomberman.lt2.test"}

if ! declare -F fail >/dev/null 2>&1; then
  fail() { echo "package_checks: $*" >&2; exit 3; }
fi

# No server address: generic "<IPv4>:<live or TEST port>" form, and the live
# VPS address (whole and 8-byte pieces) when VPS_ADDR is provided.
no_generic_addr() {  # file
  # RFC 5737 documentation addresses (UI examples) and loopback are allowed
  # a here-string, not `| grep -q .`: under pipefail that pipe can say "none" although there is one (tools/check_pipe_race.py)
  if grep -q . <<< "$(LC_ALL=C grep -a -o -E '[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}:(26700|26790)' "$1" \
      | grep -v -E '^(192\.0\.2|198\.51\.100|203\.0\.113|127\.[0-9]+\.[0-9]+)\.' )"; then
    fail "an <IPv4>:26700/26790 literal is in $1"
  fi
}

no_vps_addr() {  # file
  local f=$1 n=${#VPS_ADDR} i
  [ "$n" -gt 0 ] || return 0
  LC_ALL=C grep -q -a -F "$VPS_ADDR" "$f" && fail "the server address is in $f"
  for ((i = 0; i + 8 <= n; i += 4)); do
    LC_ALL=C grep -q -a -F "${VPS_ADDR:i:8}" "$f" && fail "a piece of the server address is in $f"
  done
  return 0
}

ALLOWED="Contents/Frameworks/libSDL2-2.0.0.dylib
Contents/Info.plist
Contents/MacOS/blt2
Contents/MacOS/blt2-server
Contents/Resources/AppIcon.icns
Contents/Resources/assets/background.png
Contents/Resources/assets/fonts/Baloo2-ExtraBold.ttf
Contents/Resources/assets/fonts/LuckiestGuy-Regular.ttf
Contents/Resources/assets/fonts/Nunito-Black.ttf
Contents/Resources/assets/fonts/Nunito-Bold.ttf"
# [v3 polish 1] BLT2_PKG_NO_ROM=1 (build_app.sh --v3): the public v3 bundle ships no ROM, so none is allowed in it;
# BLT2_PKG_NO_ICON=1: no Resources/AppIcon.icns ([v3 r-host] no longer set by build_app.sh: the v3 bundle carries the 3.0
# icon made from the owner's picture, app20/assets/icon/octoblast.icns, never the 2.x ROM banner icon wp3/assets/*.icns)
[ "${BLT2_PKG_NO_ROM:-0}" = 1 ] || ALLOWED=$(printf '%s\n%s' "$ALLOWED" "Contents/Resources/rom/$ROM_NAME")
if [ "${BLT2_PKG_NO_ICON:-0}" = 1 ]; then
  ALLOWED=$(printf '%s\n' "$ALLOWED" | grep -v '^Contents/Resources/AppIcon.icns$')
fi

# [3.7 V-LISANS] the licence folder of a v3 package
LICENCE_TOOL="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)/tools/licences/licences.py"
if [ -n "${BLT2_PKG_LICENCES:-}" ]; then
  ALLOWED=$(printf '%s\n%s' "$ALLOWED" "$(python3 -I "$LICENCE_TOOL" list mac | sed 's|^|Contents/Resources/LICENSES/|')")
fi

MACHOS=(
  "Contents/Frameworks/libSDL2-2.0.0.dylib"
  "Contents/MacOS/blt2-server"
  "Contents/MacOS/blt2"
)

check_bundle() {  # app dir, "signed" when _CodeSignature is expected, "scan" to grep every file
  local a=$1 mode=${2:-unsigned} scan=${3:-} want=$ALLOWED have
  [ -d "$a" ] || fail "bundle directory missing: $a"
  [ "$mode" = signed ] && want=$(printf '%s\n%s' "$ALLOWED" "Contents/_CodeSignature/CodeResources")

  # 1. Belt-and-braces check for forbidden file/folder names first (clear reason before allowlist diff)
  if find "$a" \( -iname '*.sav' -o -iname '*.dsv' -o -name 'launcher_settings.json' -o -name 'input_config.json' \
        -o -name 'blt2-session.marker' -o -name 'performance-*.jsonl' -o -name '*-coverage-*.json' \
        -o -iname '*.log' -o -iname 'licen[cs]e*' -o -iname 'copying*' -o -iname 'readme*' \
        -o -iname '*.md' -o -iname '*.txt' -o -iname 'saves' -o -iname 'bios' -o -iname 'logs' \
        -o -name '.DS_Store' -o -name '._*' -o -iname '*.bin' -o -iname 'bios7*' -o -iname 'bios9*' \
        -o -iname 'firmware*' -o -iname '*.rom' \) | { [ -n "${BLT2_PKG_LICENCES:-}" ] && grep -v -E '/Contents/Resources/LICENSES(/[^/]+)?$' || cat; } | grep .; then
    fail "a save, settings, log, licence, readme, bios or firmware entry is inside the bundle (above)"
  fi

  # 2. One executable per role: no separate launcher or runner binary anywhere in the bundle
  if find "$a" \( -name 'bomberman-lt2-launcher' -o -name 'blt2_runner' -o -name 'nds_runner' -o -name 'ui_host' \) | grep .; then
    fail "more than one executable per role (legacy launcher/runner or test binary found in bundle)"
  fi
  local macos_bins
  macos_bins=$(cd "$a/Contents/MacOS" 2>/dev/null && find . -maxdepth 1 \( -type f -o -type l \) | sed 's|^\./||' | LC_ALL=C sort | tr '\n' ' ')
  [ "$macos_bins" = "blt2 blt2-server " ] || fail "Contents/MacOS must hold only 'blt2' and 'blt2-server' (got: $macos_bins)"

  # 3. Exact allowlist check (fonts under Contents/Resources/assets/fonts/*.ttf and background.png allowed)
  have=$(cd "$a" && find . \( -type f -o -type l \) | sed 's|^\./||' | LC_ALL=C sort)
  if [ "$have" != "$(printf '%s\n' "$want" | LC_ALL=C sort)" ]; then
    diff <(printf '%s\n' "$want" | LC_ALL=C sort) <(printf '%s\n' "$have") >&2 || true
    fail "the bundle holds other files than the allowlist (diff above: < missing, > extra)"
  fi

  if [ -n "${BLT2_PKG_LICENCES:-}" ]; then   # [3.7 V-LISANS]
    python3 -I "$LICENCE_TOOL" verify mac "$a/Contents/Resources/LICENSES" >&2 || fail "the licence folder is not the list's"
  fi

  # 4. Info.plist metadata check
  plutil -lint "$a/Contents/Info.plist" >/dev/null || fail "Info.plist lint failed"
  [ "$(plutil -extract CFBundleExecutable raw "$a/Contents/Info.plist" 2>/dev/null)" = "blt2" ] \
    || fail "CFBundleExecutable is not blt2"
  [ "$(plutil -extract CFBundleIdentifier raw "$a/Contents/Info.plist" 2>/dev/null)" = "$BUNDLE_ID" ] \
    || fail "CFBundleIdentifier is not $BUNDLE_ID"

  # 5. Universal slices (arm64 + x86_64) and SDL2 link path check (never runs x86_64)
  local m arch
  for m in "${MACHOS[@]}"; do
    grep -q Mach-O <<< "$(file -b "$a/$m")" || fail "$m is not a Mach-O file"
    [ "$(lipo -archs "$a/$m" | tr ' ' '\n' | LC_ALL=C sort | tr '\n' ' ')" = "arm64 x86_64 " ] \
      || fail "$m is not universal (arm64 + x86_64): $(lipo -archs "$a/$m" 2>/dev/null || echo none)"
  done
  for arch in arm64 x86_64; do
    grep -q '@executable_path/../Frameworks/libSDL2-2.0.0.dylib' <<< "$(otool -arch "$arch" -L "$a/Contents/MacOS/blt2")" \
      || fail "blt2 ($arch) does not reference @executable_path/../Frameworks/libSDL2-2.0.0.dylib"
    grep -q '@executable_path/../Frameworks/libSDL2-2.0.0.dylib' <<< "$(otool -arch "$arch" -D "$a/Contents/Frameworks/libSDL2-2.0.0.dylib")" \
      || fail "libSDL2-2.0.0.dylib ($arch) install_name id is not @executable_path/../Frameworks/libSDL2-2.0.0.dylib"
  done

  # 6. Full file scan for server addresses (run before codesign check so planted literals report address failure)
  if [ "$scan" = scan ]; then
    local f
    while IFS= read -r f; do
      no_vps_addr "$a/$f"
      no_generic_addr "$a/$f"
    done <<< "$have"
  fi

  # 7. Signature verification when signed
  if [ "$mode" = signed ]; then
    for m in "${MACHOS[@]}"; do
      codesign --verify --strict "$a/$m" >/dev/null 2>&1 || fail "codesign verification failed on $m"
    done
    codesign --verify --deep --strict "$a" >/dev/null 2>&1 || fail "codesign --verify --deep --strict failed on bundle"
  fi
}

run_package_checks_selftest() {  # scratch_dir [app_path]
  local W=${1:?scratch dir required}
  local D
  D=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
  local APP=${2:-"$D/dist-test-u3/Bomberman Land Touch! 2 TEST.app"}
  [ -d "$APP" ] || fail "built app missing for selftest: $APP"
  # Use BLT2_VPS_ADDR if set in env, otherwise a synthetic non-RFC5737 test IPv4
  # so the selftest verifies the 8-byte substring and full-address checks without
  # storing any real server address in scripts.
  local VPS_ADDR=${BLT2_VPS_ADDR:-198.18.200.42}
  VPS_ADDR=${VPS_ADDR%%:*}
  mkdir -p "$W"
  local R=Contents/Resources
  local cases=(
    "clean|"
    "save in saves/|mkdir -p \"\$A/$R/saves\" && printf SAVE > \"\$A/$R/saves/blt2_slot0.sav\""
    "save next to the ROM|mkdir -p \"\$A/$R/rom\" && printf SAVE > \"\$A/$R/rom/blt2_slot0.sav\""
    "settings file|printf '{}' > \"\$A/$R/launcher_settings.json\""
    "input_config.json|printf '{}' > \"\$A/$R/input_config.json\""
    "performance log|printf '{}' > \"\$A/$R/performance-1.jsonl\""
    "logs folder|mkdir -p \"\$A/$R/logs\" && printf x > \"\$A/$R/logs/runner_slot0.log\""
    "bios/ with bios7.bin|mkdir -p \"\$A/$R/bios\" && head -c 16384 /dev/zero > \"\$A/$R/bios/bios7.bin\""
    "bios9.bin loose|head -c 4096 /dev/zero > \"\$A/$R/bios9.bin\""
    "firmware.bin loose|head -c 262144 /dev/zero > \"\$A/$R/firmware.bin\""
    "readme|printf x > \"\$A/$R/README.txt\""
    "markdown note|printf x > \"\$A/$R/NOTES.md\""
    "licence|printf x > \"\$A/$R/LICENSE\""
    ".DS_Store|printf x > \"\$A/$R/.DS_Store\""
    ${BLT2_PKG_LICENCES:+"licence folder without the GPL text|rm -f \"\$A/$R/LICENSES/LICENSE-GPL-3.0.txt\""}
    ${BLT2_PKG_LICENCES:+"no licence folder|rm -rf \"\$A/$R/LICENSES\""}
    ${BLT2_PKG_LICENCES:+"changed notices|printf x >> \"\$A/$R/LICENSES/THIRD_PARTY_NOTICES.txt\""}
    "extra launcher exe in MacOS/|cp \"\$A/Contents/MacOS/blt2\" \"\$A/Contents/MacOS/bomberman-lt2-launcher\""
    "separate blt2_runner in Resources/|cp \"\$A/Contents/MacOS/blt2\" \"\$A/$R/blt2_runner\""
    "single-arch Mach-O slice (arm64 only)|lipo -thin arm64 -output \"\$A/Contents/MacOS/blt2.thin\" \"\$A/Contents/MacOS/blt2\" && mv \"\$A/Contents/MacOS/blt2.thin\" \"\$A/Contents/MacOS/blt2\""
    "unsigned/corrupted SDL2 dylib in Frameworks/|printf x >> \"\$A/Contents/Frameworks/libSDL2-2.0.0.dylib\""
    "server address inside an allowed file|printf '%s' \"\$VPS_ADDR\" >> \"\$A/$R/AppIcon.icns\" && codesign --force -s - \"\$A\" 2>/dev/null"
    "piece of the server address|printf '%s' \"\${VPS_ADDR:0:8}\" >> \"\$A/$R/AppIcon.icns\" && codesign --force -s - \"\$A\" 2>/dev/null"
    "generic IPv4:26790 literal in blt2|printf '10.1.2.3:26790' >> \"\$A/Contents/MacOS/blt2\" && codesign --force -s - \"\$A/Contents/MacOS/blt2\" 2>/dev/null && codesign --force -s - \"\$A\" 2>/dev/null"
    "generic IPv4:26700 literal in blt2-server|printf '10.1.2.3:26700' >> \"\$A/Contents/MacOS/blt2-server\" && codesign --force -s - \"\$A/Contents/MacOS/blt2-server\" 2>/dev/null && codesign --force -s - \"\$A\" 2>/dev/null"
  )
  local pass=0 bad=0 c name plant A out rc want verdict
  for c in "${cases[@]}"; do
    name=${c%%|*}; plant=${c#*|}
    A="$W/case.app"
    rm -rf "${A:?}"
    cp -cR "$APP" "$A"
    [ -n "$plant" ] && eval "$plant"
    out=$( ( fail() { echo "  check: $*" >&2; exit 3; }; check_bundle "$A" signed scan ) 2>&1 ); rc=$?
    if [ "$name" = clean ]; then want=0; else want=3; fi
    if [ "$rc" = "$want" ]; then verdict=OK; pass=$((pass + 1)); else verdict=WRONG; bad=$((bad + 1)); fi
    printf '%-45s rc=%s want=%s %s  %s\n' "$name" "$rc" "$want" "$verdict" \
      "$(echo "$out" | tail -1 | sed "s|$W/case.app/||g; s|$VPS_ADDR|<VPS>|g")"
  done
  rm -rf "${W:?}/case.app"
  echo "selftest: $pass OK, $bad WRONG"
  [ "$bad" = 0 ]
}

if [[ "${BASH_SOURCE[0]}" == "$0" ]]; then
  set -uo pipefail
  D=$(cd "$(dirname "$0")/../../.." && pwd)
  if [ "${1:-}" = "--selftest" ]; then
    shift
    SCRATCH=${1:-"$D/build-app20-pkg-selftest"}
    run_package_checks_selftest "$SCRATCH" "${2:-$D/dist-test-u3/Bomberman Land Touch! 2 TEST.app}"
  else
    APP_ARG=${1:-"$D/dist-test-u3/Bomberman Land Touch! 2 TEST.app"}
    VPS_ADDR=${BLT2_VPS_ADDR:-}
    VPS_ADDR=${VPS_ADDR%%:*}
    check_bundle "$APP_ARG" signed scan
    echo "package_checks: OK ($APP_ARG)"
  fi
fi
