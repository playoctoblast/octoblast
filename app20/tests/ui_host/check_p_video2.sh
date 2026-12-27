#!/usr/bin/env bash
# check_p_video2.sh UI_HOST -- [3.7 P-VIDEO2] «Kalite: Normal / Yüksek» in the videos' shared settings window (docs/v37/P-VIDEO2.md):
#   * «Paylaş», «Video oluştur» and «Videoya çevir» all ask for it, by touch / mouse and by pad; the choice is bit 0x40 of the action
#   * the file's size follows the quality, the frame and the captions, and is never cut off, in both languages
#   * where the encoder does not take the picture Yüksek is greyed, Normal is sent and the window says why; the other frame may still have it
#   * every item >= 48 dp and inside the window on the phone sizes
set -euo pipefail
host=${1:?usage: check_p_video2.sh path/to/ui_host}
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
    echo "check_p_video2: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
refused() {   # name | size | ui_host args | pad script that must stop at "item disabled"
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1 || true)
  if ! grep -q "item disabled" <<< "$out"; then
    echo "check_p_video2: FAIL $name ($size): not greyed: $(echo "$out" | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
fits() {   # name | size | ui_host args | pad script: every enabled item >= 48 dp and inside the frame
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless $args --size "$size" --time 2 --pad "$script,layout_now" 2>&1 || true)
  if ! grep -q "layout-check" <<< "$out" || grep -q "layout-check.*\(under 48 dp\|: outside the frame\)" <<< "$out"; then
    echo "check_p_video2: FAIL $name ($size): $(grep "under 48 dp\|: outside" <<< "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}
state() {   # file | a state of the states folder | its switch the fields go after | fields
  sed "s/\"$3\": true/\"$3\": true, $4/" "$(dirname "$0")/states/$2.json" > "$tmp/$1.json"
  grep -qF "$4" "$tmp/$1.json"
}
state clip_high match_replay_clip can_clip '"video_high": true'
state clip_none match_replay_clip can_clip '"video_high": true, "video_high_ok": 0'
state clip_bare match_replay_clip can_clip '"video_high": true, "video_high_ok": 2'
state list_high replays_video can_export '"video_high": true'
state list_none replays_video can_export '"video_high": true, "video_high_ok": 0'
desk="1280x720 960x720 800x600 960x540 1024x576 1920x1080"
phone="412x915 360x800 915x412 800x360"
clip="wait 3,tap_item rp_clip,wait 3"
marks="wait 3,tap_item rp_hl,wait 4,tap_item hl_video,wait 3"
for sz in $desk $phone; do
  pf=""
  case " $phone " in *" $sz "*) pf="--platform android" ;; esac
  # 15 s at 10 and 25 Mbit/s; 72 s of marked moments ("yaklaşık" stands before the length: ruling 429)
  run "clip_$sz" "$sz" "$pf --state match_replay_clip" "$clip,expect_bahis_text video:size:yaklaşık 19 MB,tap_item video_quality/seg1,wait 2,expect_bahis_text video:size:yaklaşık 47 MB,tap_item rp_clip_go,expect_action replay_clip=337"
  run "clip_back_$sz" "$sz" "$pf --state $tmp/clip_high.json" "$clip,expect_bahis_text video:size:yaklaşık 47 MB,tap_item video_quality/seg0,wait 1,tap_item rp_clip_go,expect_action replay_clip=273"
  run "marks_$sz" "$sz" "$pf --state match_replay_video_marks" "$marks,expect_bahis_text video:size:91 MB,tap_item video_quality/seg1,wait 2,expect_bahis_text video:size:226 MB,tap_item hl_video_go,expect_action replay_mark_video=497"
  # [3.7 P-CILA2 H-443 7] the action carries the player's «Yüksek» (337: the app keeps it and makes Normal here, test_p_video1.cpp
  # p_video2_quality_the_device_cannot); the size shown is Normal's
  run "none_$sz" "$sz" "$pf --state $tmp/clip_none.json" "$clip,expect_bahis_text video:size:yaklaşık 19 MB,tap_item rp_clip_go,expect_action replay_clip=337"
  refused "none_grey_$sz" "$sz" "$pf --state $tmp/clip_none.json" "$clip,tap_item video_quality/seg1"
  run "bare_only_$sz" "$sz" "$pf --state $tmp/clip_bare.json" "$clip,tap_item video_frame/seg0,wait 2,tap_item rp_clip_go,expect_action replay_clip=321"
done
for sz in 1280x720 960x540 1920x1080; do
  run "whole_$sz" "$sz" "--state $tmp/list_high.json" "wait 3,tap_item rp_video_0,wait 3,expect_bahis_text video:size:yaklaşık 1,tap_item rp_video_go,expect_action replay_export=337"
  run "whole_en_$sz" "$sz" "--lang en --state replays_video" "wait 3,tap_item rp_video_0,wait 3,expect_bahis_text video:size:about 652 MB"
  refused "whole_none_$sz" "$sz" "--state $tmp/list_none.json" "wait 3,tap_item rp_video_0,wait 3,tap_item video_quality/seg1"
done
for sz in $phone; do
  for lang in "" "--lang en"; do
    fits "window_$sz$lang" "$sz" "--platform android --layout-check $lang --state match_replay_video_marks" "$marks"
    fits "clip_$sz$lang" "$sz" "--platform android --layout-check $lang --state $tmp/clip_none.json" "$clip"
  done
done
# the pad: Müzik, up to Kalite, right to Yüksek
run pad 1280x720 "--state match_replay_clip" "$clip,seek video_music,wait 2,up,expect_focus video_quality/seg0,right,expect_focus video_quality/seg1,a,wait 2,expect_bahis_text video:size:yaklaşık 47 MB,up,wait 2,expect_focus video_frame/seg1,seek rp_clip_go,a,expect_action replay_clip=337"

echo "check_p_video2: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
