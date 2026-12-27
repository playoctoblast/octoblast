#!/usr/bin/env bash
# check_p_ozet.sh UI_HOST -- [3.7 P-OZET] «Maç özeti» in Tekrarlar and in the replay's highlights card (docs/v37/P-OZET.md):
#   * the device rows: «Özet hazır · N» with the star, «Öne çıkan an yok», «Analiz ediliyor» (no button while the job runs by itself), «Analiz»
#     on a row not analysed; the column's button is «Maç özeti» on a row with a summary, by tap and pad;
#   * its window is the videos' settings window (the same remembered choices, «Yazılar» included): Başla sends replay_summary with the
#     choice (0x100 window, 0x10 framed, 0x20 captions, 0x40 Yüksek, the filter), İptal and B send nothing;
#   * the Sunucu rows: the mark after the player count, «Maç özeti» in the «Analiz» column;
#   * the highlights card: «Maç özeti» beside «Video oluştur», its window, Başla;
#   * TR and EN; desktop sizes, phone portrait and landscape (every item >= 48 dp, nothing outside the window).
set -euo pipefail
host=${1:?usage: check_p_ozet.sh path/to/ui_host}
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
    echo "check_p_ozet: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
absent() {   # name | size | ui_host args | item that must not be reachable
  local name=$1 size=$2 args=$3 item=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 4,seek $item" 2>&1 || true)
  if grep -q "seek\] $item ok" <<< "$out"; then
    echo "check_p_ozet: FAIL $name: $item is reachable" >&2
    fail=1
  fi
}
fits() {   # name | size | ui_host args | pad script: every enabled item >= 48 dp and inside the frame
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless $args --size "$size" --time 2 --pad "$script,layout_now" 2>&1 || true)
  if ! grep -q "layout-check" <<< "$out" || grep -q "layout-check.*\(under 48 dp\|: outside the frame\)" <<< "$out"; then
    echo "check_p_ozet: FAIL $name ($size): $(grep "under 48 dp\|: outside" <<< "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}
st=$(dirname "$0")/states
sed 's/"can_export": true,/"can_export": true, "video_captions": false, "video_high": true,/' "$st/replays_ozet.json" > "$tmp/remembered.json"
grep -q '"video_captions": false' "$tmp/remembered.json"
desk="1280x720 960x720 800x600 960x540 1024x576 1920x1080"
phone="412x915 360x800 915x412 800x360"
hl="wait 3,tap_item rp_hl,wait 4"
for sz in $desk $phone; do
  pf=""
  case " $phone " in *" $sz "*) pf="--platform android" ;; esac
  for lang in "" "--lang en"; do
    if [ -z "$lang" ]; then ready="Özet hazır · 3*"; none="Öne çıkan an yok"; busy="Analiz ediliyor"; srv="Özet hazır"; else ready="Summary ready · 3*"; none="No highlights"; busy="Analysing"; srv="Summary ready"; fi
    run "rows_$sz$lang" "$sz" "$pf $lang --state $st/replays_ozet.json" "wait 3,expect_bahis_text rp:badge:$ready,expect_bahis_text rp:badge:$none,expect_bahis_text rp:badge:$busy"
    run "go_$sz$lang" "$sz" "$pf $lang --state $st/replays_ozet.json" "wait 3,tap_item rp_ana_0,wait 3,expect_no_action replay_analyse,tap_item rp_ozet_go,expect_action replay_summary=433"
    run "srv_$sz$lang" "$sz" "$pf $lang --state $st/replays_server_ozet.json" "wait 3,seek rp_srv_ana_1,a,wait 3,expect_no_action replay_analyse,tap_item rp_ozet_go,expect_action replay_summary=433"
    run "player_$sz$lang" "$sz" "$pf $lang --state $st/match_replay_ozet.json" "$hl,tap_item hl_ozet,wait 3,tap_item hl_ozet_go,expect_action replay_summary=433,expect_no_action replay_mark_video"
    if [ -n "$pf" ]; then
      fits "fit_rows_$sz$lang" "$sz" "$pf --layout-check $lang --state $st/replays_ozet.json" "wait 3"
      fits "fit_window_$sz$lang" "$sz" "$pf --layout-check $lang --state $st/replays_ozet.json" "wait 3,tap_item rp_ana_0,wait 3"
      fits "fit_srv_$sz$lang" "$sz" "$pf --layout-check $lang --state $st/replays_server_ozet.json" "wait 3"
      fits "fit_player_$sz$lang" "$sz" "$pf --layout-check $lang --state $st/match_replay_ozet.json" "$hl"
      fits "fit_player_window_$sz$lang" "$sz" "$pf --layout-check $lang --state $st/match_replay_ozet.json" "$hl,tap_item hl_ozet,wait 3"
    else
      # [3.7 P-CILA3] whole at 800x600 too (a third line under the date; it was cut to «Özet h…»)
      count=" · 2"
      [ "$sz$lang" = "800x600--lang en" ] && count=""   # (the longer words, without the count, as on a phone)
      run "srv_mark_$sz$lang" "$sz" "$lang --state $st/replays_server_ozet.json" "wait 3,expect_bahis_text srv:mark:$srv$count,expect_bahis_text srv:mark:$none"
    fi
  done
  run "analyse_$sz" "$sz" "$pf --state $st/replays_ozet.json" "wait 3,seek rp_play_3,wait 2,tap_item rp_ana_3,wait 3,expect_action replay_analyse,expect_no_action replay_summary"
  run "cancel_$sz" "$sz" "$pf --state $st/replays_ozet.json" "wait 3,tap_item rp_ana_0,wait 3,tap_item rp_ozet_cancel,wait 2,expect_no_action replay_summary"
  run "high_$sz" "$sz" "$pf --state $st/replays_ozet.json" "wait 3,tap_item rp_ana_0,wait 3,tap_item video_quality/seg1,wait 2,tap_item rp_ozet_go,expect_action replay_summary=497"
  run "plain_$sz" "$sz" "$pf --state $st/replays_ozet.json" "wait 3,tap_item rp_ana_0,wait 3,tap_item video_captions/seg0,wait 2,tap_item rp_ozet_go,expect_action replay_summary=401"
  # the window starts with the remembered choices (Yazılar off, Yüksek on)
  run "remembered_$sz" "$sz" "$pf --state $tmp/remembered.json" "wait 3,tap_item rp_ana_0,wait 3,tap_item rp_ozet_go,expect_action replay_summary=465"
  absent "none_$sz" "$sz" "$pf --state $st/replays_ozet.json" rp_ana_1
  absent "busy_$sz" "$sz" "$pf --state $st/replays_ozet.json" rp_ana_2
  absent "srv_none_$sz" "$sz" "$pf --state $st/replays_server_ozet.json" rp_srv_ana_2
done
for sz in 1280x720 960x540 1920x1080; do
  run "player_text_$sz" "$sz" "--state $st/match_replay_ozet.json" "$hl,expect_bahis_text hl:ozet:6:4:footer"
  run "player_cancel_$sz" "$sz" "--state $st/match_replay_ozet.json" "$hl,tap_item hl_ozet,wait 3,tap_item hl_ozet_cancel,wait 2,expect_no_action replay_summary"
  absent "player_none_$sz" "$sz" "--state $st/match_replay_video_marks.json" hl_ozet
done
# the pad: a row not analysed below the one being analysed (no button there): Oynat, right, right
run pad_analyse 1920x1080 "--state $st/replays_ozet.json" "wait 3,seek rp_play_3,right,wait 2,expect_focus rp_keep_3,right,wait 2,expect_focus rp_ana_3,a,wait 2,expect_action replay_analyse"
# the pad: down the column to «Maç özeti», A, Başla; B closes the window and sends nothing
run pad 1280x720 "--state $st/replays_ozet.json" "wait 3,seek rp_ana_0,wait 2,a,wait 3,seek rp_ozet_go,a,expect_action replay_summary=433"
run pad_b 1280x720 "--state $st/replays_ozet.json" "wait 3,seek rp_ana_0,wait 2,a,wait 3,b,wait 3,expect_no_action replay_summary,expect_no_action back"
run pad_srv 1280x720 "--state $st/replays_server_ozet.json" "wait 3,seek rp_srv_ana_1,wait 2,a,wait 3,seek rp_ozet_go,a,expect_action replay_summary=433"
run pad_player 1280x720 "--state $st/match_replay_ozet.json" "$hl,seek hl_ozet,a,wait 3,seek hl_ozet_go,a,expect_action replay_summary=433"

echo "check_p_ozet: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
