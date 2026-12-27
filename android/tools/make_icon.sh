#!/bin/bash
# make_icon.sh [--check] -- AND-3, 3.7 V-IKON: the Android launcher icon from the owner's Octoblast picture
# (app20/assets/icon/octoblast_icon_source_1024.png, see tools/pkg/make_icons.sh). No new art.
#
# Launchers cut the icon to their own shape, a circle on many phones, and the octopus's arms and spark come to 10 px from the
# picture's edge. So the picture is set in the middle of a larger square of its own blue (icon_tool.py extend: the picture's
# edge does not show), large enough that the whole figure lies inside the circle no launcher cuts.
#
# Writes into android/app/src/main/res/ (committed; regenerate only when the source changes), metadata chunks stripped:
#   mipmap-*/ic_launcher_foreground.png  108 dp (108/162/216/324/432 px): the adaptive icon's picture. A launcher shows the
#                                        middle 72 dp in its shape and never cuts the middle circle of 66 dp
#   mipmap-anydpi-v26/ic_launcher.xml    the adaptive icon: that picture over the same plain blue. Android 8 and later use it,
#                                        which is every Android the app runs on (minSdk 26)
#   mipmap-*/ic_launcher.png             48 dp (48/72/96/144/192 px): the middle 72 dp of the same picture as a plain square, for
#                                        launchers that ask for a bitmap
# Then checks (also alone with --check): the sizes, no metadata, the figure inside the 66 dp circle at every density, the
# colour in the XML equal to the picture's background. Mac only (sips).
set -euo pipefail
D=$(cd "$(dirname "$0")/../.." && pwd)
SRC="$D/app20/assets/icon/octoblast_icon_source_1024.png"
RES="$D/android/app/src/main/res"
TOOL=(python3 -I "$D/tools/pkg/icon_tool.py")
DENSITIES="mdpi:48:108 hdpi:72:162 xhdpi:96:216 xxhdpi:144:324 xxxhdpi:192:432"
WIDE=1870    # the canvas of 108 dp in pixels of the source: the figure reaches 568 px from the middle, 66 dp are 571 px
CHECK_ONLY=0
case "${1:-}" in
  --check) CHECK_ONLY=1 ;;
  "") ;;
  *) echo "usage: $0 [--check]" >&2; exit 2 ;;
esac
[ "$(uname -s)" = Darwin ] || { echo "make_icon: Mac only (sips)" >&2; exit 1; }
[ -f "$SRC" ] || { echo "make_icon: $SRC missing" >&2; exit 1; }
px() { sips -g "$2" "$1" | awk -v k="$2:" '$1 == k {print $2}'; }
if [ "$CHECK_ONLY" = 0 ]; then
  W=$(mktemp -d "${TMPDIR:-/tmp}/octoblast_android_icon.XXXXXX")
  trap 'rm -rf "${W:?}"' EXIT
  "${TOOL[@]}" extend "$SRC" "$W/full.png" "$WIDE"
  MID=$((WIDE * 72 / 108 / 2 * 2))
  sips -s format png --cropToHeightWidth "$MID" "$MID" "$W/full.png" --out "$W/mid.png" >/dev/null   # the middle 72 dp
  for e in $DENSITIES; do
    IFS=: read -r d s f <<<"$e"
    mkdir -p "$RES/mipmap-$d"
    sips -s format png -z "$s" "$s" "$W/mid.png" --out "$RES/mipmap-$d/ic_launcher.png" >/dev/null
    sips -s format png -z "$f" "$f" "$W/full.png" --out "$RES/mipmap-$d/ic_launcher_foreground.png" >/dev/null
    "${TOOL[@]}" png-strip "$RES/mipmap-$d/ic_launcher.png" "$RES/mipmap-$d/ic_launcher_foreground.png" >/dev/null
    chmod 644 "$RES/mipmap-$d/"*.png
    echo "make_icon: mipmap-$d: ic_launcher.png ${s}x${s}, ic_launcher_foreground.png ${f}x${f}"
  done
  mkdir -p "$RES/mipmap-anydpi-v26"
  cat > "$RES/mipmap-anydpi-v26/ic_launcher.xml" <<XML
<?xml version="1.0" encoding="utf-8"?>
<!-- made by android/tools/make_icon.sh: the picture over its own plain blue -->
<adaptive-icon xmlns:android="http://schemas.android.com/apk/res/android">
    <background><color android:color="$("${TOOL[@]}" background "$W/full.png")" /></background>
    <foreground android:drawable="@mipmap/ic_launcher_foreground" />
</adaptive-icon>
XML
fi

# ── checks ──
fails=0
bad() { echo "make_icon: FAIL $*"; fails=$((fails + 1)); }
XML_COLOR=$(sed -n 's/.*<color android:color="\(#[0-9A-F]*\)".*/\1/p' "$RES/mipmap-anydpi-v26/ic_launcher.xml")
for e in $DENSITIES; do
  IFS=: read -r d s f <<<"$e"
  for pair in "ic_launcher:$s:$((s * 66 / 72))" "ic_launcher_foreground:$f:$((f * 66 / 108))"; do
    IFS=: read -r n want circle <<<"$pair"
    p="$RES/mipmap-$d/$n.png"
    [ -f "$p" ] || { bad "$p missing"; continue; }
    [ "$(px "$p" pixelWidth)x$(px "$p" pixelHeight)" = "${want}x${want}" ] || bad "mipmap-$d/$n.png is not ${want}x${want}"
    "${TOOL[@]}" circle "$p" "$circle" | sed "s|$RES/||" || bad "mipmap-$d/$n.png: a round mask cuts the figure"
    "${TOOL[@]}" png-meta "$p" >/dev/null || bad "mipmap-$d/$n.png carries metadata"
  done
  bg=$("${TOOL[@]}" background "$RES/mipmap-$d/ic_launcher_foreground.png")
  [ "$bg" = "$XML_COLOR" ] || bad "mipmap-$d: the picture's background $bg is not the XML's $XML_COLOR"
done
[ "$fails" -eq 0 ] || { echo "make_icon: $fails check(s) FAILED"; exit 1; }
echo "make_icon: checks OK (background $XML_COLOR)"
