#!/bin/bash
# make_icons.sh [--check] -- the Octoblast icons from the owner's picture (PLAN 8.1 rulings 80, 383, 384; docs/V3_R_HOST.md,
# docs/v37/V-IKON.md).
#
# Source: app20/assets/icon/octoblast_icon_source_1024.png (1024x1024): the octopus whose body is a bomb, chosen by the owner
# (ruling 384, "spark-print"); the owner's file without its one metadata chunk (icon_tool.py png-strip: same pixels). The crop
# rule, chosen by looking at every size (3.7 V-IKON):
#   pixel sizes <= 32  -> B, the close-up (cap, face, the arms' roots): the 560x560 square at x=212, y=150 of the source
#                         (sips --cropToHeightWidth 560 560 --cropOffset 150 212); at 16 to 32 px the whole figure's face is
#                         a few pixels
#   pixel sizes >= 48  -> A, the whole picture: there the arms and the fuse read, and they are what makes the figure
# The rule goes by the PIXEL size of each entry: in the Mac iconset icon_16x16@2x (32 px) is B, icon_32x32@2x (64 px) is A.
# The Mac icon has the Mac's own shape: an 824 px plate with round corners (radius 185.4) on a transparent 1024 px canvas. The
# arms and the spark come to 10 px from the picture's edge, so A goes onto the plate with more of its own blue around it
# (1140 px, icon_tool.py extend): nothing touches the corners. Windows, the Switch and the PS4 show the square as it is.
#
# Writes into app20/assets/icon/, the last one into ios/app/ (committed; regenerate only when the source changes):
#   octoblast.icns            Mac: iconutil from an .iconset of 10 entries (16..1024 px); build_app.sh --v3 copies it to
#                             Contents/Resources/AppIcon.icns (CFBundleIconFile AppIcon), TEST and live channel alike
#   octoblast.ico             Windows: 16/24/32 (B) and 48/64 (A) as 32-bit DIBs + 256 (A, PNG entry), packed by icon_tool.py
#                             (stdlib); cmake/windows/blt2.rc makes it icon group 1 of blt2.exe (Explorer, taskbar,
#                             and SDL2's window class icon: SDL takes the module's first icon)
#   octoblast_switch_256.jpg  Switch: 256x256 baseline JPEG of A, no Exif/XMP; host/switch/CMakeLists.txt passes it to
#                             nx_create_nro (elf2nro --icon) so hbmenu shows it; the HOME menu forwarder takes it too
#   Assets.xcassets/AppIcon.appiconset/AppIcon.png   [3.7 Q-IOSIKON] iPhone and iPad: 1024 px, opaque (Apple refuses alpha), A with more of its
#                             own blue around it (1140 px, as on the Mac's plate). iOS rounds the corners itself and makes the small sizes and
#                             the dark and tinted looks; ios/app/CMakeLists.txt gives the catalogue to Xcode, ios/app/icon_check.py checks the app
# Then runs the checks (also alone with --check): iconutil round trip (10 entries, each its pixel size, entries up to
# 256 px nearer to their crop than to the other one, with the plate's transparent corners), the .ico directory and DIB headers
# (sizes 16,24,32,48,64,256, PNG only for 256, crops), the JPEG (SOF0 baseline, 256x256 via sips -g and the SOF header, crop A,
# JFIF only), the iOS picture (1024 px, no alpha, the wide A, the whole figure inside the inscribed circle), no metadata chunk in the source or in any embedded PNG, sizes under the repo's 4 MB limit. Mac only (sips,
# iconutil, python3 standard library); nothing is downloaded.
set -euo pipefail
D=$(cd "$(dirname "$0")/../.." && pwd)
I="$D/app20/assets/icon"
SRC="$I/octoblast_icon_source_1024.png"
ICNS="$I/octoblast.icns"
ICO="$I/octoblast.ico"
SWJ="$I/octoblast_switch_256.jpg"
IOS="$D/ios/app/Assets.xcassets/AppIcon.appiconset/AppIcon.png"
TOOL=(python3 -I "$D/tools/pkg/icon_tool.py")
CHECK_ONLY=0
case "${1:-}" in
  --check) CHECK_ONLY=1 ;;
  "") ;;
  *) echo "usage: $0 [--check]" >&2; exit 2 ;;
esac
die() { echo "make_icons: $*" >&2; exit 1; }
[ "$(uname -s)" = Darwin ] || die "Mac only (sips, iconutil)"
command -v iconutil >/dev/null && command -v sips >/dev/null || die "sips and iconutil are needed"
[ -f "$SRC" ] || die "source picture missing: $SRC"
W=$(mktemp -d "${TMPDIR:-/tmp}/octoblast_icons.XXXXXX")
trap 'rm -rf "${W:?}"' EXIT

px() { sips -g "$2" "$1" | awk -v k="$2:" '$1 == k {print $2}'; }
[ "$(px "$SRC" pixelWidth)x$(px "$SRC" pixelHeight)" = "1024x1024" ] || die "the source is not 1024x1024"

# the two masters: A = the whole picture, B = the close-up crop; MA / MB = the same two on the Mac's plate
sips -s format png "$SRC" --out "$W/A.png" >/dev/null
sips -s format png --cropToHeightWidth 560 560 --cropOffset 150 212 "$SRC" --out "$W/B.png" >/dev/null
[ "$(px "$W/B.png" pixelWidth)x$(px "$W/B.png" pixelHeight)" = "560x560" ] || die "crop B is not 560x560"
"${TOOL[@]}" extend "$SRC" "$W/A_wide.png" 1140
for m in "A_wide MA" "B MB"; do
  sips -s format png -z 824 824 "$W/${m% *}.png" --out "$W/plate_in.png" >/dev/null
  "${TOOL[@]}" plate "$W/plate_in.png" "$W/${m#* }.png" 1024 185.4
done
crop_of() { if [ "$1" -le 32 ]; then echo B; else echo A; fi; }
render() {  # SIZE OUT [MASTER]: the crop the rule picks for SIZE (or MASTER), resampled to SIZE x SIZE, PNG
  local s=$1 out=$2 c=${3:-$(crop_of "$1")}
  sips -s format png -z "$s" "$s" "$W/$c.png" --out "$out" >/dev/null
}
ICONSET="16:16x16 32:16x16@2x 32:32x32 64:32x32@2x 128:128x128 256:128x128@2x 256:256x256 512:256x256@2x 512:512x512 1024:512x512@2x"
ICO_SIZES="16 24 32 48 64 256"

if [ "$CHECK_ONLY" = 0 ]; then
  mkdir -p "$W/octoblast.iconset"
  for e in $ICONSET; do
    render "${e%%:*}" "$W/octoblast.iconset/icon_${e#*:}.png" "M$(crop_of "${e%%:*}")"
  done
  # no metadata of the source (sips copies its Exif/XMP into eXIf/iTXt chunks) goes into a package
  "${TOOL[@]}" png-strip "$W/octoblast.iconset/"*.png
  iconutil -c icns "$W/octoblast.iconset" -o "$W/octoblast.icns"
  specs=()
  for s in $ICO_SIZES; do
    render "$s" "$W/ico_$s.png"
    specs+=("$s:$W/ico_$s.png")
  done
  "${TOOL[@]}" ico "$W/octoblast.ico" "${specs[@]}"
  render 256 "$W/sw_256.png" A
  sips -s format jpeg -s formatOptions 92 "$W/sw_256.png" --out "$W/sw_raw.jpg" >/dev/null
  "${TOOL[@]}" jpeg-strip "$W/sw_raw.jpg" "$W/octoblast_switch_256.jpg"
  render 1024 "$W/ios.png" A_wide
  "${TOOL[@]}" png-strip "$W/ios.png"
  cp "$W/ios.png" "$IOS"
  cp "$W/octoblast.icns" "$ICNS"
  cp "$W/octoblast.ico" "$ICO"
  cp "$W/octoblast_switch_256.jpg" "$SWJ"
  chmod 644 "$ICNS" "$ICO" "$SWJ" "$IOS"
  echo "make_icons: wrote $(basename "$ICNS") ($(wc -c < "$ICNS" | tr -d ' ') B), $(basename "$ICO") ($(wc -c < "$ICO" | tr -d ' ') B), $(basename "$SWJ") ($(wc -c < "$SWJ" | tr -d ' ') B), iOS $(basename "$IOS") ($(wc -c < "$IOS" | tr -d ' ') B)"
fi

# ── checks ──────────────────────────────────────────────────────────────────────────────────────────────────────────
fails=0
bad() { echo "make_icons: FAIL $*"; fails=$((fails + 1)); }
for f in "$ICNS" "$ICO" "$SWJ" "$IOS"; do
  [ -f "$f" ] || { bad "missing $f"; continue; }
  n=$(wc -c < "$f" | tr -d ' ')
  [ "$n" -lt 4000000 ] || bad "$(basename "$f") is $n bytes (repo limit 4 MB)"
done
# Mac: magic, iconutil round trip, every entry's pixel size, the crop of the entries up to 256 px
[ "$(head -c 4 "$ICNS")" = icns ] || bad "octoblast.icns has no icns magic"
if iconutil -c iconset "$ICNS" -o "$W/rt.iconset" 2>"$W/rt.err"; then
  want=$(for e in $ICONSET; do echo "icon_${e#*:}.png"; done | LC_ALL=C sort)
  have=$(cd "$W/rt.iconset" && ls | LC_ALL=C sort)
  [ "$have" = "$want" ] || bad "icns round trip entries: $(echo $have)"
  for e in $ICONSET; do
    s=${e%%:*}; f="$W/rt.iconset/icon_${e#*:}.png"
    [ -f "$f" ] || continue
    [ "$(px "$f" pixelWidth)x$(px "$f" pixelHeight)" = "${s}x${s}" ] || bad "icns icon_${e#*:} is not ${s}x${s}"
    if [ "$s" -le 256 ]; then
      [ -f "$W/refMA_$s.png" ] || { render "$s" "$W/refMA_$s.png" MA; render "$s" "$W/refMB_$s.png" MB; }
      "${TOOL[@]}" closer "$f" "$W/refMA_$s.png" "$W/refMB_$s.png" "$(crop_of "$s")" | sed "s|$W/rt.iconset/||" \
        || bad "icns icon_${e#*:} has the wrong crop"
    fi
  done
  echo "make_icons: icns round trip: $(echo "$have" | wc -l | tr -d ' ') entries, sizes and crops checked"
else
  bad "iconutil could not read octoblast.icns: $(cat "$W/rt.err")"
fi
# no metadata in the source itself, none in any embedded PNG (eXIf, iTXt XMP, tEXt, iCCP, tIME) nor in the JPEG (APP1+, checked below)
"${TOOL[@]}" png-meta "$SRC" "$ICNS" "$ICO" "$IOS" || bad "the source or a PNG inside the icons carries metadata"
# Windows: the directory, the DIB headers, the crops
"${TOOL[@]}" ico-check "$ICO" "${ICO_SIZES// /,}" || bad "octoblast.ico directory"
for s in $ICO_SIZES; do
  [ -f "$W/refA_$s.png" ] || { render "$s" "$W/refA_$s.png" A; render "$s" "$W/refB_$s.png" B; }
  "${TOOL[@]}" closer "ico:$ICO:$s" "$W/refA_$s.png" "$W/refB_$s.png" "$(crop_of "$s")" | sed "s|$I/||" \
    || bad "octoblast.ico $s px has the wrong crop"
done
# Switch: baseline 256x256 JPEG of A
"${TOOL[@]}" jpeg-check "$SWJ" 256 256 | tee "$W/jpeg_check.txt" || bad "octoblast_switch_256.jpg"
grep -q "segments APP0)" "$W/jpeg_check.txt" || bad "octoblast_switch_256.jpg carries more than its JFIF segment"
[ "$(px "$SWJ" format) $(px "$SWJ" pixelWidth)x$(px "$SWJ" pixelHeight)" = "jpeg 256x256" ] \
  || bad "sips -g: octoblast_switch_256.jpg is not a 256x256 jpeg"
[ "$(wc -c < "$SWJ" | tr -d ' ')" -le 131072 ] || bad "octoblast_switch_256.jpg is over 128 KiB"
sips -s format png "$SWJ" --out "$W/sw_check.png" >/dev/null
[ -f "$W/refA_256.png" ] || { render 256 "$W/refA_256.png" A; render 256 "$W/refB_256.png" B; }
"${TOOL[@]}" closer "$W/sw_check.png" "$W/refA_256.png" "$W/refB_256.png" A | sed "s|$W/sw_check.png|octoblast_switch_256.jpg|" \
  || bad "octoblast_switch_256.jpg has the wrong crop"
# iPhone / iPad: 1024 px without alpha, the wide picture (not the bare one, whose arms the round corners would touch), nothing cut
[ "$(px "$IOS" format) $(px "$IOS" pixelWidth)x$(px "$IOS" pixelHeight) $(px "$IOS" hasAlpha)" = "png 1024x1024 no" ] \
  || bad "the iOS AppIcon.png is not a 1024x1024 PNG without alpha"
render 1024 "$W/refW.png" A_wide
"${TOOL[@]}" closer "$IOS" "$W/refW.png" "$W/A.png" A | sed "s|$IOS|iOS AppIcon.png (A = with more blue, B = bare)|" \
  || bad "the iOS AppIcon.png is not the source picture with more blue around it"
"${TOOL[@]}" circle "$IOS" 1024 | sed "s|$IOS|iOS AppIcon.png|" || bad "iOS AppIcon.png: the round corners could cut the figure"
if [ "$fails" -ne 0 ]; then
  echo "make_icons: $fails check(s) FAILED"
  exit 1
fi
echo "make_icons: checks OK (icns $(wc -c < "$ICNS" | tr -d ' ') B, ico $(wc -c < "$ICO" | tr -d ' ') B, switch jpeg $(wc -c < "$SWJ" | tr -d ' ') B, iOS png $(wc -c < "$IOS" | tr -d ' ') B)"
