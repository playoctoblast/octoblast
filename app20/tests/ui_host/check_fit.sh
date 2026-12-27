#!/usr/bin/env bash
# check_fit.sh UI_HOST -- [3.5 PS4-ARAYUZ] PS4-TABEKSIK / ST-2: nothing of the in-game Tab menu leaves the window. For every window shape of the
# desktop (960x540, the window minimum since [3.7 T-CILA6] ruling 361, up), the Switch (handheld 1280x720, docked 1920x1080) and the PS4 (1920x1080, 1280x720, 960x720,
# 960x540) and every kind of game (single player, the room as a member / host / internet owner with every optional row on: "Kim kimi
# patlattı?", "Kim kazanır?", the voice page, "Oyuncu at", "Tekrarı kaydet"; Parti Modu with 2 and 8 players), the menu and its sub-pages are drawn
# and (1) every row, button and text lies inside the window (`expect_fit`), (2) the pad walks the whole list from the top to the end and the
# focused row is wholly visible every step (`expect_focus_visible`: a list that scrolls keeps it inside what the list shows). The footer hints
# are texts too: a footer below the window edge fails (1). Run by check_states.sh.
set -euo pipefail
host=${1:?usage: check_fit.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
runs=0
bad() { echo "check_fit: FAIL $*" >&2; fail=1; }
walk() {   # N: the whole list, top to bottom, one row per press
  local s="wait 6,expect_fit,expect_focus_visible" i
  for ((i = 0; i < $1; i++)); do s="$s,down,wait 3,expect_focus_visible,expect_fit"; done
  echo "$s"
}
pad() {   # NAME SIZE ARGS SCRIPT
  local name=$1 size=$2 args=$3 script=$4 o
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[' | tail -3 | tr '\n' ' ')"
  fi
}
w16=$(walk 16)
w10=$(walk 10)
states="match_menu match_menu_host match_menu_owner match_menu_lan_member_leaves match_menu_replay_keep fit_room_all fit_party_2 fit_party_8 match_bahis_open_menu"
pages="match_menu_filter_page match_menu_filter_failed match_menu_filter_party match_menu_voice_page match_menu_players fit_room_all_voice fit_room_all_players match_menu_voice_page_party"
# [3.7 T-CILA6] REV-TC6-D: no desktop window is smaller than 960x540 any more (640x400 and 800x500 are gone); 1024x540 is the widest
# window at the minimum height (the 8-point list tail that cut the focused row showed there too)
for sz in 960x540 1024x540 960x600 1024x768 1280x720 1280x800 1920x1080; do
  for st in $states $pages; do pad "desktop_$st" "$sz" "--state $st" "$w16"; done
  pad "desktop_matris_party" "$sz" "--state fit_party_8" "wait 4,matris,wait 8,expect_fit"
done
for sz in 1280x720 1920x1080; do
  for st in $states $pages; do pad "switch_$st" "$sz" "--platform switch --state $st" "$w16"; done
done
for sz in 1920x1080 1280x720 960x720 960x540; do
  for st in $states $pages; do pad "ps4_$st" "$sz" "--platform ps4 --state $st" "$w16"; done
  pad "ps4_matris_party" "$sz" "--platform ps4 --state fit_party_8" "wait 4,matris,wait 8,expect_fit"
done
if [ "$fail" -ne 0 ]; then
  echo "check_fit: FAIL ($runs runs)" >&2
  exit 1
fi
echo "check_fit: OK ($runs runs: desktop 960x540 up, Switch handheld and docked, PS4 four shapes; single, room, party 2 and 8, the sub-pages)"
