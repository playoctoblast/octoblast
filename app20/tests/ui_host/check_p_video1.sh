#!/usr/bin/env bash
# check_p_video1.sh UI_HOST -- [3.7 P-VIDEO1] one video of the marked «Öne çıkan anlar» moments (docs/v37/P-VIDEO1.md):
#   * every row has its mark at its end: a tap on it marks (and does not jump), a tap on the row still jumps (and does not mark); «★ İşaretle»,
#     «Temizle», how many and how long; the same with the pad; nothing of it without can_mark, a hint while the list is not complete
#   * «Video oluştur» opens the shared settings window with «Yazılar» (the remembered choice), pauses the replay; Başla sends the choice, İptal / B go
#     back to the list and let the replay go on
#   * the card on Tekrarlar says video, not clip
#   * every item >= 48 dp and inside the window on the phone sizes, both languages
set -euo pipefail
host=${1:?usage: check_p_video1.sh path/to/ui_host}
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
    echo "check_p_video1: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
unusable() {   # name | size | ui_host args | item: absent or disabled
  local name=$1 size=$2 args=$3 item=$4
  n=$((n + 1))
  # shellcheck disable=SC2086
  if "$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 3,tap_item rp_hl,wait 4,tap_item $item,wait 2" >/dev/null 2>&1; then
    echo "check_p_video1: FAIL $name: $item can be pressed" >&2
    fail=1
  fi
}
layout() {   # a layout check of a state on a phone window, with a window opened by taps
  local st=$1 sz=$2 out
  shift 2
  n=$((n + 1))
  if ! out=$("$host" --quiet --headless --platform android --layout-check "$@" --frames 3 --shot "$st" "$sz" "$tmp/x.png" 2>&1 >/dev/null); then
    echo "check_p_video1: FAIL layout $st $sz: $(echo "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}
desk="1280x720 960x720 800x600 960x540 1024x576 1920x1080"
phone="412x915 360x800 915x412 800x360"
for sz in $desk $phone; do
  pf=""
  case " $phone " in *" $sz "*) pf="--platform android" ;; esac
  m="$pf --state match_replay_video_marks"
  run "mark_$sz" "$sz" "$m" "wait 3,tap_item rp_hl,wait 4,expect_bahis_text hl:marked:5,tap_item hl_mark_0,wait 2,expect_action replay_mark=0,expect_no_action replay_highlight,expect_bahis_text hl:card:11"
  run "row_jumps_$sz" "$sz" "$m" "wait 3,tap_item rp_hl,wait 4,tap_item hl_row_1,wait 2,expect_action replay_highlight=1,expect_no_action replay_mark"
  run "tools_$sz" "$sz" "$m" "wait 3,tap_item rp_hl,wait 4,tap_item hl_mark_stars,wait 2,expect_action replay_mark_stars,tap_item hl_mark_clear,wait 2,expect_action replay_mark_clear"
  run "video_$sz" "$sz" "$m" "wait 3,tap_item rp_hl,wait 4,tap_item hl_video,expect_action replay_toggle_pause,wait 3,expect_bahis_text Video oluştur,expect_no_action replay_mark_video,tap_item video_captions/seg0,wait 1,tap_item video_captions/seg1,wait 1,tap_item video_filter/seg3,wait 1,tap_item video_frame/seg0,wait 1,tap_item hl_video_go,expect_action replay_mark_video=419,wait 3,expect_no_action replay_exit"
  run "no_captions_$sz" "$sz" "$m" "wait 3,tap_item rp_hl,wait 4,tap_item hl_video,wait 3,tap_item video_captions/seg0,wait 1,tap_item hl_video_go,expect_action replay_mark_video=401"
  run "cancel_$sz" "$sz" "$m" "wait 3,tap_item rp_hl,wait 4,tap_item hl_video,wait 3,tap_item hl_video_cancel,wait 4,expect_bahis_text hl:card:11,expect_no_action replay_mark_video,expect_no_action replay_exit,tap_item hl_close,wait 3,expect_no_action replay_exit"
  unusable "none_video_$sz" "$sz" "$pf --state match_replay_video_nomarks" hl_video
  unusable "none_clear_$sz" "$sz" "$pf --state match_replay_video_nomarks" hl_mark_clear
  unusable "off_$sz" "$sz" "$pf --state match_replay_highlights_star" hl_mark_0
done
# the list and the settings window as a phone shows them. --layout-check runs on the frame the script stands on; its label findings are left
# out here: it pairs the texts of the board under the card, and the footer's with rows scrolled away below it
fits() {   # name | size | ui_host args | pad script: every enabled item >= 48 dp and inside the frame
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless $args --size "$size" --time 2 --pad "$script,layout_now" 2>&1 || true)
  if ! grep -q "layout-check" <<< "$out" || grep -q "layout-check.*\(under 48 dp\|: outside the frame\)" <<< "$out"; then
    echo "check_p_video1: FAIL $name ($size): $(echo "$out" | grep "under 48 dp\|: outside" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}
for sz in $phone; do
  for lang in "" "--lang en"; do
    p="--platform android --layout-check $lang"
    fits "list_$sz$lang" "$sz" "$p --state match_replay_video_marks" "wait 3,tap_item rp_hl,wait 5"
    fits "none_$sz$lang" "$sz" "$p --state match_replay_video_nomarks" "wait 3,tap_item rp_hl,wait 5"
    fits "building_$sz$lang" "$sz" "$p --state match_replay_video_building" "wait 3,tap_item rp_hl,wait 5"
    fits "window_$sz$lang" "$sz" "$p --state match_replay_video_marks" "wait 3,tap_item rp_hl,wait 4,tap_item hl_video,wait 5"
    fits "clip_window_$sz$lang" "$sz" "$p --state match_replay_clip" "wait 3,tap_item rp_clip,wait 5"
  done
done
# the pad: the marks are right of the rows
run pad_mark 1280x720 "--state match_replay_video_marks" "wait 3,tap_item rp_hl,wait 4,seek hl_row_2,wait 2,right,wait 2,expect_focus hl_mark_2,a,wait 2,expect_action replay_mark=2,down,wait 2,expect_focus hl_mark_3,left,wait 2,expect_focus hl_row_3,a,wait 2,expect_action replay_highlight=3"
run pad_video 1280x720 "--state match_replay_video_marks" "wait 3,tap_item rp_hl,wait 4,seek hl_mark_2,wait 2,right,wait 2,expect_focus hl_video,left,wait 2,expect_focus hl_mark_2,right,wait 2,a,wait 3,expect_bahis_text Video oluştur,b,wait 4,expect_bahis_text hl:card:11,expect_no_action replay_exit"
run english 1280x720 "--lang en --state match_replay_video_marks" "wait 3,tap_item rp_hl,wait 4,expect_bahis_text 5 moments marked,tap_item hl_video,wait 3,expect_bahis_text Make a video"
run hint 1280x720 "--state match_replay_video_building" "wait 3,tap_item rp_hl,wait 4,expect_bahis_text hl:analyse_first"
# the card
run card_running 1280x720 "--state replays_moments_running" "wait 3,expect_bahis_text Video hazırlanıyor,expect_no_bahis_text Klip"
run card_done 1280x720 "--state replays_moments_done" "wait 3,expect_bahis_text Video hazır,expect_no_bahis_text Klip,tap_item rp_clip_resume,wait 2,expect_action replay_clip_resume"
run card_failed 1280x720 "--state replays_moments_failed" "wait 3,expect_no_bahis_text Klip"
run card_phone 412x915 "--platform android --state replays_moments_done_phone" "wait 3,expect_no_bahis_text Klip,tap_item rp_clip_share,wait 2,expect_action replay_clip_share"
for sz in $phone; do
  for st in match_replay_video_marks match_replay_video_nomarks match_replay_video_building replays_moments_done_phone replays_moments_running; do
    layout "$st" "$sz"
    layout "$st" "$sz" --lang en
  done
done

echo "check_p_video1: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
