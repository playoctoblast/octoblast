#!/usr/bin/env bash
# check_yerel_ad.sh UI_HOST -- [3.5 YEREL-AD] the local guests' name action by controller / keyboard and the sheet, on the Parti board and the room
# screen, wide / narrow / portrait, Turkish and English; the PS4 (no text entry) draws no pencil. Run by check_states.sh (CTest "ui_host_states").
# The pencil of a guest card is an ordinary focus item ("party_name<i>" on the board, "local_name_<slot>" in the room); A on it emits
# guest_name_open (the app opens the sheet); the sheet's field "guest_name" has the focus; its Tamam commits (guest_name_commit) and Vazgeç /
# B cancels (guest_name_cancel).
set -euo pipefail
host=${1:?usage: check_yerel_ad.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
run() {   # name | size | ui_host args | pad script | optional regexp the output must match
  local name=$1 size=$2 args=$3 script=$4 want=${5:--} out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_yerel_ad: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ] && ! grep -Eq "$want" <<< "$out"; then
    echo "check_yerel_ad: FAIL $name ($size $args): output lacks /$want/" >&2
    fail=1
  fi
}
for sz in 1280x720 960x720 800x600 1920x1080; do
  # the board: the pencil of P2 is reachable with the d-pad and A asks for the sheet
  run board_pencil_$sz "$sz" "--state party_guest_names" "wait 4,seek party_name1,wait 3,expect_focus party_name1,a,wait 2,expect_action guest_name_open"
  run board_pencil_en_$sz "$sz" "--state party_guest_names --lang en" "wait 4,seek party_name2,wait 3,expect_focus party_name2,a,wait 2,expect_action guest_name_open"
  # the room: the pencil of the guest in slot 1 (this device's)
  run room_pencil_$sz "$sz" "--state room_guest_names" "wait 4,seek local_name_1,wait 3,expect_focus local_name_1,a,wait 2,expect_action guest_name_open"
  # the sheet: the field has the focus (typing starts at once on a desktop: the first B ends the typing, the second cancels)
  run sheet_cancel_$sz "$sz" "--state party_guest_entry" "wait 4,expect_focus guest_name,b,wait 3,b,wait 2,expect_action guest_name_cancel"
  run sheet_room_cancel_$sz "$sz" "--state room_guest_entry" "wait 4,expect_focus guest_name,b,wait 3,b,wait 2,expect_action guest_name_cancel"
done
# Tamam commits what the field holds (the text of the sheet's field after the typing)
run sheet_ok 1280x720 "--state party_guest_entry" "wait 4,sdltext Ece,wait 2,down,wait 3,right,wait 3,expect_focus ok,a,wait 2,expect_action guest_name_commit"
# a Switch-like pad-only window and a narrow portrait phone keep the pencil reachable too (layout checks: check_mobile_layout.sh draws every state)
# the PS4 has no text-entry path: no pencil on any card
run ps4_no_pencil 1280x720 "--state party_guest_names_ps4" "wait 4,expect_no_action guest_name_open" -
if "$host" --headless --quiet --state party_guest_names_ps4 --size 1280x720 --time 2 --pad "wait 4,seek party_name1" 2>&1 | grep 'seek\] party_name1 ok' >/dev/null; then
  echo "check_yerel_ad: FAIL ps4_no_pencil: the PS4's board has a rename pencil" >&2
  fail=1
fi
# [3.5 PS4-KLAVYE] the PS4 with its system keyboard: the pencil is there and reachable, A asks for the sheet; the sheet's field has the
# focus (the field's activation opens the system keyboard in the PS4 host, ps4/src/ps4_ime.h) and the guest's B / Vazgeç cancel
for sz in 1280x720 1920x1080; do
  run ps4kb_pencil_$sz "$sz" "--state party_guest_names_ps4_kb" "wait 4,seek party_name1,wait 3,expect_focus party_name1,a,wait 2,expect_action guest_name_open"
  run ps4kb_sheet_$sz "$sz" "--state party_guest_entry_ps4_kb" "wait 4,expect_focus guest_name,b,wait 3,b,wait 2,expect_action guest_name_cancel"
done
run ps4kb_sheet_ok 1280x720 "--state party_guest_entry_ps4_kb --lang en" "wait 4,sdltext Ece,wait 2,down,wait 3,right,wait 3,expect_focus ok,a,wait 2,expect_action guest_name_commit"
[ "$fail" = 0 ] && echo "check_yerel_ad: OK" || exit 1
