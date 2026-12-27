#!/usr/bin/env bash
# check_p_galeri.sh UI_HOST -- [3.7 P-GALERI] the cards of a phone's finished video (ruling 435; docs/v37/P-GALERI.md): where it is (gallery, Photos,
# Files), «Paylaş» where the app still has something to share, no video because the gallery was refused, the speed below 1x with a decimal; every
# item >= 48 dp and inside the frame on the phones. The desktop's finished card is as before (its folder, no such sentence).
set -euo pipefail
host=${1:?usage: check_p_galeri.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
one() {   # name | expected (0 = the script passes, 1 = it must not) | size | ui_host args | pad script
  local out rc=0
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $4 --size "$3" --time 2 --pad "$5" 2>&1) || rc=1
  [ "$rc" = "$2" ] && return
  echo "check_p_galeri: FAIL $1 ($3 $4): $(tail -2 <<< "$out" | tr '\n' ' ')" >&2
  fail=1
}
for spec in "android 412x915" "android 360x800" "ios 393x852" "ios 852x393" "android 800x360" "ios 1180x820" "ios 820x1180"; do
  set -- $spec
  a="--platform $1 --state"; sz=$2
  one gallery 0 "$sz" "$a replays_video_place" "wait 3,expect_bahis_text Galeriye kaydedildi.,tap_item rp_clip_share,expect_action replay_clip_share"
  one photos 0 "$sz" "$a replays_video_place_photos" "wait 3,expect_bahis_text Fotoğraflar'a kaydedildi.,tap_item rp_export_close,expect_action replay_export_close"
  one photos_pad 0 "$sz" "$a replays_video_place_photos" "wait 3,a,expect_action replay_export_close"
  one photos_no_share 1 "$sz" "$a replays_video_place_photos" "wait 3,tap_item rp_clip_share"
  one files 0 "$sz" "$a replays_video_place_files" "wait 3,expect_bahis_text Dosyalar uygulamasında: Octoblast TEST › clips,tap_item rp_clip_share,expect_action replay_clip_share"
  one refused 0 "$sz" "$a replays_video_refused" "wait 3,expect_bahis_text Galeriye kaydetme izni verilmedi,tap_item rp_export_close,expect_action replay_export_close"
  one slow 0 "$sz" "--platform $1 --lang en --state replays_video_slow" "wait 3,expect_bahis_text 0.4x speed"
  one slow_tr 0 "$sz" "$a replays_video_slow" "wait 3,expect_bahis_text × hız"
done
for sz in 412x915 360x800 852x393 800x360; do
  for st in place place_photos place_files refused; do
    n=$((n + 1))
    out=$("$host" --headless --platform ios --layout-check --state "replays_video_$st" --size "$sz" --time 2 --pad "wait 3,layout_now" 2>&1 || true)
    if ! grep -q "layout-check" <<< "$out" || grep -q "layout-check.*\(under 48 dp\|: outside the frame\)" <<< "$out"; then
      echo "check_p_galeri: FAIL layout $st $sz: $(grep "under 48 dp\|: outside" <<< "$out" | sed -n 1,2p | tr '\n' ' ')" >&2
      fail=1
    fi
  done
done
echo "check_p_galeri: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
