#!/usr/bin/env bash
# check_p_telefon.sh UI_HOST -- [3.7 P-TELEFON] «Videoya çevir» on phones and tablets (ruling 419; docs/v37/P-TELEFON.md):
#   * the button is on every playable row (upright, sideways, tablet), beside «Maç özeti» / «Analiz» or alone; a replay of another version has none
#   * the window: the time from this device's speed, the size, "the app must stay in front"; Yüksek changes both; a device whose files end at 4 GB
#     gets the smaller size; Başla sends the choice, İptal and B send nothing. No desktop says the time
#   * the running card says minutes; the finished one has «Paylaş» and Tamam
#   * every item >= 48 dp and inside the frame on the phones, TR and EN; the texts are whole
set -euo pipefail
host=${1:?usage: check_p_telefon.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_p_telefon: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
absent() {   # name | size | ui_host args | item that must not be there
  local name=$1 size=$2 args=$3 item=$4
  n=$((n + 1))
  # shellcheck disable=SC2086
  if "$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 3,tap_item $item" >/dev/null 2>&1; then
    echo "check_p_telefon: FAIL $name ($size): $item is there" >&2
    fail=1
  fi
}
fits() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless $args --size "$size" --time 2 --pad "$script,layout_now" 2>&1 || true)
  if ! grep -q "layout-check" <<< "$out" || grep -q "layout-check.*\(under 48 dp\|: outside the frame\)" <<< "$out"; then
    echo "check_p_telefon: FAIL $name ($size): $(grep "under 48 dp\|: outside" <<< "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}
sed 's/"can_export": true/"can_export": true, "video_max_mb": 3400/' "$(dirname "$0")/states/replays_video_phone.json" > "$tmp/max.json"
grep -q video_max_mb "$tmp/max.json"
stay="Bitene kadar uygulama açık ve önde kalmalı."
stay_en="Keep the app open and in front until it is done."
open0="wait 3,tap_item rp_video_0,wait 3"
for spec in "android 412x915" "android 360x800" "ios 393x852" "ios 852x393" "android 800x360" "android 915x412" "ios 1180x820" "ios 820x1180" "android 1280x800"; do
  set -- $spec
  pf="--platform $1"; sz=$2
  s="$pf --state replays_video_phone"
  # 1780 s x 2.1 = 62.3 min; 10.2 and 25.2 Mbit/s = 2.3 and 5.6 GB (a script text takes no comma: the first figure)
  run "go_$1" "$sz" "$s" "$open0,expect_bahis_text video:before:Yaklaşık 63 dk sürer. $stay,expect_bahis_text video:size:yaklaşık 2,tap_item rp_video_go,expect_action replay_export=273"
  run "high_$1" "$sz" "$s" "$open0,tap_item video_quality/seg1,wait 2,expect_bahis_text video:size:yaklaşık 5,tap_item rp_video_go,expect_action replay_export=337"
  run "max_$1" "$sz" "$pf --state $tmp/max.json" "$open0,tap_item video_quality/seg1,wait 2,expect_bahis_text video:size:yaklaşık 3"
  run "short_$1" "$sz" "$pf --lang en --state replays_video_phone" "wait 3,seek rp_video_1,wait 1,a,wait 3,expect_bahis_text video:before:Takes about 2 min. $stay_en"
  run "cancel_$1" "$sz" "$s" "$open0,tap_item rp_video_cancel,wait 2,expect_no_action replay_export,b,wait 1,expect_no_action replay_export"
  run "back_$1" "$sz" "$s" "$open0,b,wait 2,expect_no_action replay_export,expect replays"
  absent "other_version_$1" "$sz" "$s" "rp_video_3"
  run "running_$1" "$sz" "$pf --state replays_video_phone_running" "wait 3,expect_bahis_text 31%  ·  yaklaşık 43 dk kaldı,tap_item rp_export_cancel,expect_action replay_export_cancel"
  run "share_$1" "$sz" "$pf --state replays_video_phone_done" "wait 3,expect_bahis_text Video hazır,tap_item rp_clip_share,expect_action replay_clip_share"
  run "close_$1" "$sz" "$pf --lang en --state replays_video_phone_done" "wait 3,expect_bahis_text Video ready,tap_item rp_export_close,expect_action replay_export_close"
done
for sz in 412x915 360x800 852x393 800x360; do
  for lang in "" "--lang en"; do
    a="--platform ios --layout-check $lang"
    fits "rows_$sz$lang" "$sz" "$a --state replays_video_phone" "wait 3"
    fits "window_$sz$lang" "$sz" "$a --state replays_video_phone" "$open0"
    fits "running_$sz$lang" "$sz" "$a --state replays_video_phone_running" "wait 3"
    fits "done_$sz$lang" "$sz" "$a --state replays_video_phone_done" "wait 3"
  done
done
# a desktop's window as before: no time, no warning
for sz in 1280x720 960x540; do
  n=$((n + 1))
  if "$host" --headless --quiet --state replays_video --size "$sz" --time 2 --pad "$open0,expect_bahis_text video:before:" >/dev/null 2>&1; then
    echo "check_p_telefon: FAIL desktop_$sz: the window says the time" >&2
    fail=1
  fi
done
echo "check_p_telefon: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
