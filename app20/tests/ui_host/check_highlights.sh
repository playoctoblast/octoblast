#!/usr/bin/env bash
# check_highlights.sh UI_HOST -- [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar» over a replay (docs/v36/G-ONE-CIKAN-2.md):
#   * the playback bar's button ("rp_hl") is there whenever the replay has a list (complete or growing), on the desktop sizes and the
#     phone's portrait and landscape; never in a single-player replay (no list: hl_state 0);
#   * touch / mouse: a tap on it opens the card; a tap on a row emits replay_highlight=<row> and closes the card;
#   * pad: the bar's button by the d-pad, A opens, the first row has the focus, down + A picks the second row; B closes the card and
#     does NOT leave the replay (a second B leaves it);
#   * keyboard: Tab opens the card, Tab / Esc closes it;
#   * what a row says (test texts): round and time, the kinds joined by " + ", the seat names, the talk mark and the star; TR and EN; a growing list says "Liste oluşturuluyor…" and, with no row yet, nothing to pick;
#   * the phone layout check (every item >= 48 dp, nothing outside the window) of the bar with the button, both list states.
set -euo pipefail
host=${1:?usage: check_highlights.sh path/to/ui_host}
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
    echo "check_highlights: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
absent() {   # name | size | ui_host args | item that must not be reachable
  local name=$1 size=$2 args=$3 item=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 4,seek $item" 2>&1 || true)
  if grep -q "seek\] $item ok" <<< "$out"; then
    echo "check_highlights: FAIL $name: $item is reachable" >&2
    fail=1
  fi
}
layout() {   # a layout check of a state on a phone window (the playback bar with the button; the check reads a frame with no script)
  local st=$1 sz=$2 out
  n=$((n + 1))
  if ! out=$("$host" --quiet --headless --platform android --layout-check --frames 3 --shot "$st" "$sz" "$tmp/x.png" 2>&1 >/dev/null); then
    echo "check_highlights: FAIL layout $st $sz: $(echo "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}

st="--state match_replay_highlights"
# (the base state's roster: Ayşe, Mert, Şule, Gökçe, İlker, Çağrı and two seats without a name that the game's RAM reads as computer
# bombers, shown "CPU" as the side panel does ([3.7 P-CILA2 H-442 4]; "P7" / "P8" before it); a comma splits pad
# steps, so a row with two or more names is checked in parts: "…:Ayşe" then " Şule:talk")
rows="expect_bahis_text hl:card:6:2,expect_bahis_text hl:row:0:Tur 1 · 0:03:Çift ölüm:CPU,expect_bahis_text  CPU"
rows="$rows,expect_bahis_text hl:row:1:Tur 2 · 0:41:Çoklu öldürme + Tekmeyle öldürme:Ayşe,expect_bahis_text  Şule:talk:star"
rows="$rows,expect_bahis_text hl:row:2:Tur 3 · 0:12:Çalıp çıkış:Mert,expect_bahis_text hl:row:3:Tur 4 · 1:15:Anahtar kapışması:Ayşe"
rows="$rows,expect_bahis_text  Mert,expect_bahis_text  Gökçe:talk:star"
rows="$rows,expect_bahis_text hl:row:4:Tur 5 · 2:10:Öldürme serisi:Gökçe,expect_no_bahis_text hl:row:4:Tur 5 · 2:10:Öldürme serisi:Gökçe:talk"
rows="$rows,expect_bahis_text hl:row:5:Tur 5 · 2:21:Son anda çalıp çıkış + Fırlatmayla öldürme:Gökçe,expect_bahis_text  Çağrı:star"

for sz in 1280x720 960x720 800x600 1920x1080 1024x576; do
  run tap_$sz "$sz" "$st" "wait 3,tap_item rp_hl,wait 4,$rows,tap_item hl_row_1,wait 3,expect_action replay_highlight=1,expect_no_bahis_text hl:card"
  run tab_$sz "$sz" "$st" "wait 3,tab,wait 4,expect_bahis_text hl:card:6:2,expect_focus hl_row_0,tab,wait 3,expect_no_bahis_text hl:card,expect_no_action replay_exit"
done
run pad 1280x720 "$st" "wait 3,seek rp_hl,wait 2,a,wait 4,expect_focus hl_row_0,down,wait 2,a,wait 3,expect_action replay_highlight=1"
run pad_back 1280x720 "$st" "wait 3,seek rp_hl,wait 2,a,wait 4,expect_bahis_text hl:card:6,b,wait 3,expect_no_bahis_text hl:card,expect_no_action replay_exit,b,wait 3,expect_action replay_exit"
run esc 1280x720 "$st" "wait 3,tab,wait 4,expect_bahis_text hl:card:6,esc,wait 3,expect_no_bahis_text hl:card,expect_no_action replay_exit"
run english 1280x720 "$st --lang en" "wait 3,tab,wait 4,expect_bahis_text hl:row:1:Round 2 · 0:41:Multi-kill + Kick kill:Ayşe,expect_bahis_text hl:row:3:Round 4 · 1:15:Key scramble:Ayşe,expect_bahis_text hl:row:5:Round 5 · 2:21:Last-second steal and exit + Throw kill:Gökçe"
run building 1280x720 "--state match_replay_highlights_building" "wait 3,tap_item rp_hl,wait 4,expect_bahis_text hl:building,expect_bahis_text hl:empty:building,expect_bahis_text hl:card:0:1,expect_focus hl_close,a,wait 3,expect_no_bahis_text hl:card,expect_no_action replay_highlight"
absent single 1280x720 "--state match_replay" rp_hl
run single_tab 1280x720 "--state match_replay" "wait 3,tab,wait 4,expect_no_bahis_text hl:card"

for sz in 412x915 360x800 915x412 800x360; do
  run phone_tap_$sz "$sz" "--platform android $st" "wait 3,tap_item rp_hl,wait 4,$rows,tap_item hl_row_2,wait 3,expect_action replay_highlight=2"
  layout match_replay_highlights "$sz"
  layout match_replay_highlights_building "$sz"
  run phone_back_$sz "$sz" "--platform android $st" "wait 3,tap_item rp_hl,wait 4,expect_bahis_text hl:card:6,esc,wait 3,expect_no_bahis_text hl:card,expect_no_action replay_exit"
done

echo "check_highlights: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
