#!/bin/bash
# package_v3.sh SOFT_BUILD OUT [DEBUG_DIR] -- the public v3 ("Octoblast") Switch package (docs/V3_PKG.md).
#
#   OUT/Octoblast (Switch).zip          ONE file at the zip root and no folder ([v3 zipfix], the 2.2.1 lesson, ACIK_ISLER
#   OUT/Octoblast TEST (Switch).zip     PKG-2(b): a zip holding switch/... that is unzipped or dragged onto the SD card
#                                       makes a Mac's Finder offer "Replace", which deletes the card's whole /switch
#                                       folder: saves, BIOS, ROM, other homebrew). [v3 r-host] PLAN 8.1 ruling 85, the
#                                       TEST NRO never overwrites the friends' one:
#                                         live: octoblast.nro       -> sdmc:/switch/octoblast/       (saves, settings, logs)
#                                         test: octoblast_test.nro  -> sdmc:/switch/octoblast_test/  (its own ones)
#                                       (the app's data folder, main_switch.cpp BLT2_SW_DATA_DIR; hbmenu lists it there;
#                                       the NACP names them "Octoblast" / "Octoblast TEST"). The app does not need that
#                                       path, but argv[0] tokens of the file name are test knobs ("perf", "lanhost", ...;
#                                       "octoblast" and "test" are none). Both read the player's ROM ONLY from
#                                       sdmc:/switch/octoblast/blt2.nds (no BIOS file since E-FREEBIOS, ruling 283; app_api.h
#                                       kSwitch*Path): one copy on the card, never blt2_20/ or blt2/.
#   OUT/KURULUM-INSTALL.txt             the install text, Turkish + English (tools/pkg/switch_kurulum_v3.txt, names filled
#                                       in): create the folder if missing, copy the one file, never replace or merge the
#                                       card's switch folder, back up the saves first, the game file and BIOS into
#                                       /switch/octoblast/ (2.x players: 3.0 does not read the old folders)
#   OUT/LICENSES/                       [3.7 V-LISANS] the licence folder to read on a computer: the same files as romfs:/LICENSES
#                                       inside the NRO (the zip stays one file, see above). The NRO without them is refused.
#   OUT/SHA256SUMS.txt                  the zip, the text and the licence files
#   DEBUG_DIR/octoblast_switch.elf.xz   the ELF's symbols for crash.log / crash.txt (optional; never distributed)
#
# SOFT_BUILD: an app20/host/switch build with BLT2_V3_SETUP=ON, BLT2_RENDERER=soft (ruling 56), the real session, the
# B2 room class (configure: -DBLT2_V3_SETUP=ON -DBLT2_RENDERER=soft -DBLT2_SWITCH_FLAVOUR=o3 -DBLT2_SWITCH_SESSION_STUB=OFF;
# tools/pkg/build_v3_packages.sh switch does both). The NRO's NACP is "Octoblast" (TEST: "Octoblast TEST") / "Unofficial fan
# project", version 3.0, with the owner's 3.0 icon (app20/assets/icon/octoblast_switch_256.jpg; CMake, ruling 80): checked.
# The friends' 2.x package is not made here; nothing here touches it.
#
# The channel is the build's (CMake BLT2_CHANNEL, default test; [v3 pkg] finding PKG-2 in docs/V3_PKG.md: before it the
# Switch build always compiled app_api.h's TEST constants): test -> "Octoblast TEST (Switch).zip", lobby port 26790;
# live -> "Octoblast (Switch).zip", lobby port 26700. The ELF's strings must agree with the cached channel. No forwarder
# NSP: one made with console keys never goes into a public package (PLAN 8.1 rulings 47/57); the player builds his own.
# Refused: a gl build, a stub build, a 2.x (v3 OFF) build, a build that is not a room-class member, RomFS extras.
# Nothing from the ROM, a BIOS, a firmware, a save or a recording is ever packed; the v3 content audit
# (tools/pkg/v3_audit.py) runs on the zip before it is kept.
set -euo pipefail
SOFT="${1:?usage: package_v3.sh SOFT_BUILD OUT [DEBUG_DIR]}"
OUT="${2:?usage: package_v3.sh SOFT_BUILD OUT [DEBUG_DIR]}"
DBG="${3:-}"
HERE="$(cd "$(dirname "$0")" && pwd)"
D="$(cd "$HERE/../../.." && pwd)"
CACHE="$SOFT/CMakeCache.txt"
HDR="$SOFT/generated/blt2_static_identity.h"
CH=$(sed -n 's/^BLT2_CHANNEL:STRING=//p' "$SOFT/CMakeCache.txt" 2>/dev/null | head -1)
CH=${CH:-test}
# [H-DERLEME-KUCUK SW-NRO-AD] a measurement NRO carries a title suffix (BLT2_SWITCH_NACP_TITLE_SUFFIX): never packaged
SUF=$(sed -n 's/^BLT2_SWITCH_NACP_TITLE_SUFFIX:STRING=//p' "$SOFT/CMakeCache.txt" 2>/dev/null | head -1)
[ -z "$SUF" ] || { echo "package_v3: $SOFT has a NACP title suffix ('$SUF'): a package NRO is named exactly \"Octoblast[ TEST]\"; configure without BLT2_SWITCH_NACP_TITLE_SUFFIX" >&2; exit 1; }
case "$CH" in   # [v3 r-host] ruling 85: the TEST NRO has its own file name and folder
  test) NAME="Octoblast TEST"; NRO_NAME="octoblast_test.nro"; SD_DIR="octoblast_test"; NAME_ACC='"Octoblast TEST"i' ;;
  live) NAME="Octoblast"; NRO_NAME="octoblast.nro"; SD_DIR="octoblast"; NAME_ACC='"Octoblast"ı' ;;
  *) echo "package_v3: unknown BLT2_CHANNEL '$CH' in $SOFT" >&2; exit 1 ;;
esac
ZIPN="$NAME (Switch).zip"           # its only entry NRO_NAME, at the root (no folder): copied into sdmc:/switch/$SD_DIR/
VERSION="3.7"                       # the NACP version (ruling 78, 3.7 by VERS-37; host/switch/CMakeLists.txt)
ICON_SRC="$D/app20/assets/icon/octoblast_switch_256.jpg"   # the NRO icon (ruling 80; tools/pkg/make_icons.sh)
TXT_NAME="KURULUM-INSTALL.txt"
TXT_SRC="$D/tools/pkg/switch_kurulum_v3.txt"
AUD_REPORT=${BLT2_V3_AUDIT_REPORT:-"$OUT/v3_audit_switch.txt"}

die() { echo "package_v3: $*" >&2; exit 1; }
[ -f "$SOFT/blt2_app20_switch.elf" ] && [ -d "$SOFT/romfs" ] && [ -f "$SOFT/blt2_app20_switch.nro" ] ||
  die "$SOFT has no blt2_app20_switch.elf / .nro / romfs"
[ -f "$TXT_SRC" ] || die "the install text $TXT_SRC is missing"
grep -q '^BLT2_RENDERER:STRING=soft$' "$CACHE" || die "$SOFT is not a BLT2_RENDERER=soft build (ruling 56: soft only)"
grep -q '^BLT2_SWITCH_SESSION_STUB:BOOL=ON$' "$CACHE" && die "$SOFT is a STUB build (no emulator): never for the console"
grep -q '^BLT2_V3_SETUP:BOOL=ON$' "$CACHE" || die "$SOFT is not a v3 build (configure with -DBLT2_V3_SETUP=ON)"
grep -q '^#define BLT2_ENGINE_POLICY_NAME "lockstep"$' "$HDR" && grep -q '^#define BLT2_SWITCH_ROOM_CLASS "room-class member' "$HDR" ||
  die "$SOFT is not a B2 room-class build (see $HDR): it would be refused in every desktop room"
if grep -q . <<< "$(find "$SOFT/romfs" -type f | grep -v -E '/(background|shadow9)\.png$|/fonts/[A-Za-z0-9_.-]+\.ttf$|/romfs/LICENSES/[A-Za-z0-9_.-]+\.txt$')"; then
  die "$SOFT/romfs holds files other than the app's assets"
fi
# [3.7 V-LISANS] the licence folder of the NRO is the list's (a stale one of an earlier configure is refused)
LIC="$D/tools/licences/licences.py"
python3 -I "$LIC" check || die "the licence list needs attention (tools/licences/components.json)"
python3 -I "$LIC" verify switch "$SOFT/romfs/LICENSES" || die "$SOFT/romfs/LICENSES is missing or old: configure and build again"
# [v3.1 SW-WRAP] every operator new / new[] form the ELF links goes through session_zero_alloc.cpp: CMakeLists.txt wraps
# exactly these five (-Wl,--wrap=...; the RC 2.2 console fix). A form outside the list (an aligned new[], an aligned
# nothrow new, ...) would hand the session construct a block that is never zero-filled; one of the five without its
# __wrap_ twin in the ELF means its wrap is gone. Placement new (_ZnwmPv / _ZnamPv) allocates nothing.
WRAPPED_NEW="_Znwm _Znam _ZnwmRKSt9nothrow_t _ZnamRKSt9nothrow_t _ZnwmSt11align_val_t"
NM="${DEVKITPRO:-/opt/devkitpro}/devkitA64/bin/aarch64-none-elf-nm"
[ -x "$NM" ] || die "the devkitA64 nm ($NM) is missing: cannot check the operator new wraps"
SYMS=$("$NM" "$SOFT/blt2_app20_switch.elf" | awk '{print $NF}') || die "nm failed on $SOFT/blt2_app20_switch.elf"
[ -n "$SYMS" ] || die "nm lists no symbols in $SOFT/blt2_app20_switch.elf (stripped?): cannot check the operator new wraps"
NEW_FORMS=$(printf '%s\n' "$SYMS" | sed -n -E 's/^(__wrap_|__real_)?(_Zn[wa][A-Za-z0-9_]*)$/\2/p' | LC_ALL=C sort -u)
for f in $NEW_FORMS; do
  case "$f" in _ZnwmPv|_ZnamPv) continue ;; esac
  case " $WRAPPED_NEW " in
    *" $f "*) grep -q -x -F "__wrap_$f" <<< "$SYMS" ||   # (no pipe: grep -q's early exit + pipefail = a false miss)
                die "the ELF links operator new form $f without its wrapper __wrap_$f (CMakeLists.txt --wrap list)" ;;
    *) die "the ELF links operator new form $f ($("${NM%nm}c++filt" "$f" 2>/dev/null || echo "?")), which is not one of the five wrapped forms ($WRAPPED_NEW): its blocks would not be zero-filled (session_zero_alloc.cpp; add it to the --wrap list in app20/host/switch/CMakeLists.txt and to session_zero_alloc.cpp)" ;;
  esac
done
echo "operator new forms in the ELF: $(echo $NEW_FORMS) (all wrapped)"
# the NRO must be newer than its ELF (a stale NRO from another configuration is refused)
# the channel's constants in the ELF (app_api.h kAppTitle): the TEST name only in a test build
if LC_ALL=C grep -q -a -F "Octoblast TEST" "$SOFT/blt2_app20_switch.elf"; then has_test=1; else has_test=0; fi
if [ "$CH" = test ] && [ "$has_test" = 0 ]; then die "test channel cached, but the ELF has no TEST constants"; fi
if [ "$CH" = live ] && [ "$has_test" = 1 ]; then die "live channel cached, but the ELF still has the TEST constants"; fi
if [ "$SOFT/blt2_app20_switch.elf" -nt "$SOFT/blt2_app20_switch.nro" ]; then
  die "$SOFT/blt2_app20_switch.nro is older than its ELF: rebuild"
fi
# [v3 r-host] the channel's data folder in the ELF (main_switch.cpp BLT2_SW_DATA_DIR, crash_exit.cpp) and the ROM/BIOS
# folder of ruling 85; no 2.x folder as a ROM or BIOS place
LC_ALL=C grep -q -a -F "sdmc:/switch/$SD_DIR/app20.log" "$SOFT/blt2_app20_switch.elf" \
  || die "the ELF does not write to sdmc:/switch/$SD_DIR/ (channel $CH)"
# [H-DERLEME-KUCUK] E-FREEBIOS (ruling 283): no BIOS file is read any more (FreeBIOS is built in), so the ROM is the only file of the
# ROM folder; this line used to demand sdmc:/switch/octoblast/bios/bios7.bin and refused every 3.6 build
LC_ALL=C grep -q -a -F "sdmc:/switch/octoblast/blt2.nds" "$SOFT/blt2_app20_switch.elf" \
  || die "the ELF does not read the ROM from sdmc:/switch/octoblast/blt2.nds (ruling 85)"
if LC_ALL=C grep -q -a -E "sdmc:/switch/blt2(_20)?/(bios/|blt2\.nds)" "$SOFT/blt2_app20_switch.elf"; then
  die "the ELF still names a 2.x ROM/BIOS place (sdmc:/switch/blt2_20/ or blt2/): ruling 85"
fi
# the NACP (title, version) and the icon the NRO carries (the NRO's asset section: icon, NACP, RomFS)
python3 -I - "$SOFT/blt2_app20_switch.nro" "$ICON_SRC" "$NAME" "$VERSION" <<'PYEOF' || die "the NRO's icon or NACP is not the v3 one"
import hashlib, struct, sys
nro, icon_src, want_name, want_ver = sys.argv[1:5]
d = open(nro, "rb").read()
size = struct.unpack_from("<I", d, 0x18)[0]               # the NRO header's total size; the assets follow
a = d[size:]
assert a[:4] == b"ASET", "no ASET section after the NRO"
icon_off, icon_len, nacp_off, nacp_len = struct.unpack_from("<QQQQ", a, 8)
icon = a[icon_off:icon_off + icon_len]
nacp = a[nacp_off:nacp_off + nacp_len]
want = open(icon_src, "rb").read()
name = nacp[0:0x200].split(b"\0", 1)[0].decode("utf-8")
ver = nacp[0x3060:0x3070].split(b"\0", 1)[0].decode("utf-8")
ok_icon = icon == want
print("nro icon: %d bytes, sha256 %s (%s the v3 icon)" % (len(icon), hashlib.sha256(icon).hexdigest()[:16],
                                                          "=" if ok_icon else "NOT"))
print("nro nacp: title %r, version %r" % (name, ver))
sys.exit(0 if ok_icon and name == want_name and ver == want_ver else 1)
PYEOF

rm -rf "${OUT:?}/zipstage" "${OUT:?}/$ZIPN" "${OUT:?}/SHA256SUMS.txt" "${OUT:?}/$TXT_NAME" "${OUT:?}/LICENSES"
mkdir -p "$OUT/zipstage"
cp "$SOFT/blt2_app20_switch.nro" "$OUT/zipstage/$NRO_NAME"
xattr -c "$OUT/zipstage/$NRO_NAME" 2>/dev/null || true
(cd "$OUT/zipstage" && zip -X -q "../$ZIPN" "$NRO_NAME")
rm -rf "${OUT:?}/zipstage"
unzip -tq "$OUT/$ZIPN" >/dev/null || die "zip test failed"
# exactly one entry, the NRO, at the zip root: no folder entry and no path (2.2.1 PKG-2(b); the audit's SD-REPLACE too)
[ "$(unzip -Z1 "$OUT/$ZIPN")" = "$NRO_NAME" ] || die "the zip must hold exactly one file at its root ($NRO_NAME), no folder"
# the install text next to the zip (never inside it: the zip stays one file)
sed -e "s|@NAME@|$NAME|g" -e "s|@ZIP@|$ZIPN|g" -e "s|@NRO@|$NRO_NAME|g" -e "s|@DIR@|$SD_DIR|g" -e "s|@VERSION@|$VERSION|g" \
  -e "s|@NAMEACC@|$NAME_ACC|g" "$TXT_SRC" > "$OUT/$TXT_NAME"   # @NAMEACC@: the name with its Turkish accusative suffix
grep -q '@[A-Z]*@' "$OUT/$TXT_NAME" && die "$TXT_NAME has an unfilled placeholder"
grep -q -F "/switch/$SD_DIR/$NRO_NAME" "$OUT/$TXT_NAME" || die "$TXT_NAME does not name /switch/$SD_DIR/$NRO_NAME"
grep -q -F "/switch/octoblast/blt2.nds" "$OUT/$TXT_NAME" || die "$TXT_NAME does not name the game file /switch/octoblast/blt2.nds"   # [H-DERLEME-KUCUK] was the BIOS folder (E-FREEBIOS)
if grep -q -E "/switch/blt2(_20)?/(blt2\.nds|bios)" "$OUT/$TXT_NAME"; then
  die "$TXT_NAME still names a 2.x ROM/BIOS place as a place to copy to"
fi

# [3.7 V-LISANS] the same licence files beside the zip
mkdir -p "$OUT/LICENSES"
cp "$SOFT/romfs/LICENSES/"*.txt "$OUT/LICENSES/"
python3 -I "$LIC" verify switch "$OUT/LICENSES" >/dev/null || die "the licence folder beside the zip is not the list's"

# the v3 content audit (the NACP must be exactly the channel's name; the zip is opened, the NRO's RomFS too)
. "$D/tools/pkg/audit_addr.sh"
audit_addr_args "$D" package_v3   # the public source has no server address to look for
if ! python3 -I "$D/tools/pkg/v3_audit.py" ${AUD_ADDR[@]+"${AUD_ADDR[@]}"} --expect-brand "$NAME" --expect-exact "$OUT/$ZIPN" "$OUT/$TXT_NAME" \
     > "$AUD_REPORT" 2>&1; then
  grep -E '^(FAIL|v3_audit)' "$AUD_REPORT" >&2 || tail -20 "$AUD_REPORT" >&2
  rm -f "${OUT:?}/$ZIPN" "${OUT:?}/$TXT_NAME"
  die "v3 content audit failed (report: $AUD_REPORT)"
fi
tail -1 "$AUD_REPORT"

if [ -n "$DBG" ]; then
  mkdir -p "$DBG"
  xz -T2 -6 -c "$SOFT/blt2_app20_switch.elf" > "$DBG/octoblast_switch.elf.xz"
  grep -E '^#define BLT2_(STATIC_IDENTITY|STATIC_IDENTITY_FILES|ENGINE_POLICY_NAME|CORE_VERIFIED|SWITCH_BUILD_IDENTITY|SWITCH_ROOM_CLASS) ' "$HDR" \
    > "$DBG/octoblast_switch_identity.txt"
fi
sum() { if command -v sha256sum >/dev/null; then sha256sum "$@"; else shasum -a 256 "$@"; fi; }
(cd "$OUT" && sum "$ZIPN" "$TXT_NAME" LICENSES/*.txt > SHA256SUMS.txt)
cat "$OUT/SHA256SUMS.txt"
echo "nro sha256: $(sum "$SOFT/blt2_app20_switch.nro" | cut -d' ' -f1)"
du -sh "$OUT/$ZIPN"
