#!/usr/bin/env bash
# check_analiz.sh UI_HOST -- [3.7 P-ANALIZ] «Analiz» in Tekrarlar and the starred «Öne çıkan anlar» (docs/v37/P-ANALIZ.md):
#   * the button is on the rows that can be analysed (device: a multiplayer replay of this version; Sunucu: a downloaded one), by tap and
#     pad; an analysed row shows the mark and has no button; a host without the job shows none;
#   * the card: percent and round, İptal; leaving the board keeps the job; done: the moments and stars, «Oynat» opens the replay, Tamam
#     closes; failed: the fixed text, Tamam; TR and EN; a server replay's «Oynat» opens the server replay;
#   * the player's list: every kind of moment in the match's order, the star before the starred rows, "Konuşanlar" after the names, the talk
#     icon only with a lot of talk (3 or more players);
#   * the phone layouts (portrait and landscape: every item >= 48 dp, nothing outside the window) of every state.
set -euo pipefail
host=${1:?usage: check_analiz.sh path/to/ui_host}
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
    echo "check_analiz: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
absent() {   # name | size | ui_host args | item that must not be reachable
  local name=$1 size=$2 args=$3 item=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 4,seek $item" 2>&1 || true)
  if grep -q "seek\] $item ok" <<< "$out"; then
    echo "check_analiz: FAIL $name: $item is reachable" >&2
    fail=1
  fi
}
layout() {
  local st=$1 sz=$2 out
  n=$((n + 1))
  if ! out=$("$host" --quiet --headless --platform android --layout-check --frames 3 --shot "$st" "$sz" "$tmp/x.png" 2>&1 >/dev/null); then
    echo "check_analiz: FAIL layout $st $sz: $(echo "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}

for sz in 1280x720 960x720 800x600 1920x1080 1024x576; do
  run tap_$sz "$sz" "--state replays_analiz" "wait 3,tap_item rp_ana_0,wait 3,expect_action replay_analyse,expect_no_action replay_play"
  run srv_tap_$sz "$sz" "--state replays_server_analiz" "wait 3,tap_item rp_srv_ana_1,wait 3,expect_action replay_analyse=1,expect_no_action server_replay_open"
  run running_$sz "$sz" "--state replays_analiz_running" "wait 3,expect_bahis_text Analiz ediliyor,expect_bahis_text 42%  ·  Tur 3 / 5,tap_item rp_ana_cancel,wait 3,expect_action replay_analyse_cancel"
  run done_$sz "$sz" "--state replays_analiz_done" "wait 3,expect_bahis_text Analiz bitti,expect_bahis_text 34 öne çıkan an  ·  6 yıldızlı,tap_item rp_ana_play,wait 3,expect_action replay_play"
  run done_ok_$sz "$sz" "--state replays_analiz_done" "wait 3,tap_item rp_ana_close,wait 3,expect_action replay_analyse_close,expect_no_action replay_play"
  run failed_$sz "$sz" "--state replays_analiz_failed" "wait 3,expect_bahis_text Analiz yapılamadı,expect_bahis_text Tekrar analiz edilemedi.,tap_item rp_ana_close,wait 3,expect_action replay_analyse_close"
done
run pad 1280x720 "--state replays_analiz" "wait 3,seek rp_ana_0,wait 2,a,wait 3,expect_action replay_analyse"
# ([P-ANLAR] «Kaydet» is beside it: the keys themselves, and the focus they end on)
run srv_pad 1280x720 "--state replays_server_analiz" "wait 3,expect_focus rp_srv_play_0,down,wait 3,expect_focus rp_srv_play_1,left,wait 3,expect_focus rp_srv_ana_1,a,wait 3,expect_action replay_analyse=1"
run srv_pad_keep 1280x720 "--state replays_server_analiz" "wait 3,down,wait 3,left,wait 3,left,wait 3,expect_focus rp_srv_keep_1,a,wait 3,expect_action server_replay_keep,expect_no_action replay_analyse"
run running_focus 1280x720 "--state replays_analiz_running" "wait 4,a,wait 3,expect_action replay_analyse_cancel"
run running_b 1280x720 "--state replays_analiz_running" "wait 4,b,wait 3,expect_no_action replay_analyse_cancel,expect_action back"
run done_focus 1280x720 "--state replays_analiz_done" "wait 4,a,wait 3,expect_action replay_play"
run start 1280x720 "--state replays_analiz_start" "wait 3,expect_bahis_text 0%,expect_no_bahis_text Tur"
run en_running 1280x720 "--state replays_analiz_running --lang en" "wait 3,expect_bahis_text Analysing,expect_bahis_text 42%  ·  Round 3 of 5"
run en_done 1280x720 "--state replays_analiz_done --lang en" "wait 3,expect_bahis_text Analysis done,expect_bahis_text 34 highlights  ·  6 starred"
run en_failed 1280x720 "--state replays_analiz_failed --lang en" "wait 3,expect_bahis_text The analysis failed,expect_bahis_text The replay could not be analysed."
absent analysed 1280x720 "--state replays_analiz" rp_ana_1
absent other_version 1280x720 "--state replays_analiz" rp_ana_2
absent srv_not_downloaded 1280x720 "--state replays_server_analiz" rp_srv_ana_0
absent srv_analysed 1280x720 "--state replays_server_analiz" rp_srv_ana_2
absent no_host 1280x720 "--state replays" rp_ana_0
absent no_host_srv 1280x720 "--state replays_server" rp_srv_ana_1

st="--state match_replay_highlights_star"
# [3.7 P-ANLAR] every kind of moment (docs/v37/P-ANLAR.md); names with a comma are checked in parts. [3.7 P-CILA2 H-442 4] seat 7 (no
# member, a computer bomber in the base match's RAM) is "CPU", as the side panel says
rows="expect_bahis_text hl:card:11:2,expect_bahis_text hl:row:0:Tur 1 · 0:03:Çift ölüm:CPU,expect_bahis_text hl:row:1:Tur 1 · 0:50:Tekme düellosu (3'lü):Ayşe"
rows="$rows,expect_bahis_text hl:row:2:Tur 2 · 0:41:Çoklu öldürme + Tekmeyle öldürme:Ayşe,expect_bahis_text  Şule:talk:star"
rows="$rows,expect_bahis_text hl:row:3:Tur 2 · 1:10:Çalıp çıkış:Mert,expect_no_bahis_text hl:row:3:Tur 2 · 1:10:Çalıp çıkış:Mert:talk,expect_no_bahis_text hl:row:3:Tur 2 · 1:10:Çalıp çıkış:Mert:star"
rows="$rows,expect_bahis_text hl:row:4:Tur 3 · 0:09:Çift ölüm:Şule,expect_bahis_text  Gökçe:talk:star,expect_bahis_text hl:row:5:Tur 3 · 0:30:Anahtar kapışması:Gökçe"
rows="$rows,expect_no_bahis_text Konuşma:"
more="wait 2,expect_bahis_text hl:row:6:Tur 4 · 0:12:Hırsızı vurma + Karşılıklı öldürme:Mert,expect_bahis_text hl:row:7:Tur 4 · 1:15:Karışık kombo + Beraberinde götürme:Gökçe"
more="$more,expect_bahis_text hl:row:8:Tur 5 · 2:10:Öldürme serisi + Fırlatmayla öldürme + Üçlü ölüm:Gökçe:star,expect_bahis_text hl:row:9:Tur 5 · 2:21:Son anda çalıp çıkış:Gökçe"
more="$more,expect_bahis_text hl:row:10:Tur 5 · 2:40:Son kalan:Ayşe,expect_no_bahis_text hl:row:10:Tur 5 · 2:40:Son kalan:Ayşe:star"
en="expect_bahis_text hl:row:0:Round 1 · 0:03:Double death,expect_bahis_text hl:row:1:Round 1 · 0:50:Kick duel (3 kicks):Ayşe,expect_bahis_text :Multi-kill + Kick kill:"
en="$en,expect_bahis_text :Steal and exit:,expect_bahis_text :Key scramble:,expect_bahis_text :Thief killed + Mutual kill:,expect_bahis_text :Mixed combo + Took one along:"
en="$en,expect_bahis_text :Kill streak + Throw kill + Triple death:,expect_bahis_text :Last-second steal and exit:,expect_bahis_text :Last one standing:"
for sz in 1280x720 800x600 1920x1080; do
  run star_$sz "$sz" "$st" "wait 3,tap_item rp_hl,wait 4,$rows,tap_item hl_row_0,wait 3,expect_action replay_highlight=0"
done
run star_en 1280x720 "$st --lang en" "wait 3,tab,wait 4,$en"
run star_more 1280x720 "$st" "wait 3,tab,wait 4,$more"

for sz in 412x915 360x800 915x412 800x360; do
  run phone_tap_$sz "$sz" "--platform android --state replays_analiz" "wait 3,tap_item rp_ana_0,wait 3,expect_action replay_analyse"
  run phone_srv_$sz "$sz" "--platform android --state replays_server_analiz" "wait 3,seek rp_srv_ana_1,wait 6,tap_item rp_srv_ana_1,wait 3,expect_action replay_analyse=1"
  run phone_star_$sz "$sz" "--platform android $st" "wait 3,tap_item rp_hl,wait 4,$rows"
  for s in replays_analiz replays_server_analiz replays_analiz_running replays_analiz_start replays_analiz_done replays_analiz_failed match_replay_highlights_star; do
    layout "$s" "$sz"
  done
done

echo "check_analiz: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
