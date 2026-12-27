#!/usr/bin/env bash
# check_sec8.sh UI_HOST -- [3.5 SEC-8] private rooms and the host kick by controller / keyboard: the "Özel oda" toggle, the code card (typed field,
# and the six-cell picker where there is no text entry), the host's "At" with its question, the guest without it. Wide / narrow / portrait.
# Run by check_states.sh (CTest "ui_host_states"). Every control is an ordinary focus item: "private_lan" / "private_inet" (toggle), "kick_<slot>"
# ("At"; the question's buttons are "cancel" (default focus) and "kick"), "join_code" (the typed field), "up_<i>" / "down_<i>" (picker cells),
# "ok" / "cancel" on the code card, "copy_code" (the host's Kopyala).
set -euo pipefail
host=${1:?usage: check_sec8.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
run() {   # name | size | ui_host args | pad script | optional regexp the output must match
  local name=$1 size=$2 args=$3 script=$4 want=${5:--} out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_sec8: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ] && ! grep -Eq "$want" <<< "$out"; then
    echo "check_sec8: FAIL $name ($size $args): output lacks /$want/" >&2
    fail=1
  fi
}
for sz in 1280x720 960x720 800x600 1920x1080; do
  # the toggle: reachable by pad, A emits set_room_private
  run toggle_$sz "$sz" "--state lan_private_create" "wait 4,left,wait 3,down,wait 3,down,wait 3,expect_focus private_lan,a,wait 2,expect_action set_room_private"
  # the host's kick ([3.5 ODA-AT] ruling 253: from "Yönet"'s "Oyuncu at" list, no "At" on the seats): A opens the question (Vazgeç has the
  # focus); B closes it; A then A on "At" removes the seat
  run kick_cancel_$sz "$sz" "--state room_private_host" "wait 4,seek owner_manage,wait 3,a,wait 4,seek kick_2,wait 3,expect_focus kick_2,a,wait 3,expect_focus cancel,b,wait 3,expect_no_action kick_seat"
  run kick_ok_$sz "$sz" "--state room_private_host" "wait 4,seek owner_manage,wait 3,a,wait 4,seek kick_2,wait 3,a,wait 3,right,wait 3,expect_focus kick,a,wait 2,expect_action kick_seat"
  # the code card: the field has the focus; B ends the typing, the next B cancels
  run code_cancel_$sz "$sz" "--state join_code_card" "wait 4,expect_focus join_code,b,wait 3,b,wait 2,expect_action join_code_cancel"
  # no text entry (the PS4): the picker's first cell has the focus; up on a cell then Katıl sends a code
  run picker_$sz "$sz" "--state join_code_card_ps4" "wait 4,expect_focus up_0,a,wait 2,seek ok,wait 3,expect_focus ok,a,wait 2,expect_action join_code_submit"
  run picker_cancel_$sz "$sz" "--state join_code_card_ps4" "wait 4,expect_focus up_0,b,wait 2,expect_action join_code_cancel"
  # [3.5 PS4-KLAVYE] the PS4 with its system keyboard: the typed field again (no picker)
  run ps4kb_code_$sz "$sz" "--state join_code_card_ps4_kb" "wait 4,expect_focus join_code,b,wait 3,b,wait 2,expect_action join_code_cancel"
done
# [3.5 SEC-8B] ruling 192: the host's "At" in a running match. By pad / keyboard: the Tab menu's "Oyuncular" page ([3.5 ODA-AT]: "Oyuncu at";
# A on the row, the same question, B closes it, Geri). [3.5 ODA-AT] ruling 253: the players panel's chip is gone (check_oda_at.sh).
for sz in 1280x720 960x720 800x600 1920x1080; do
  run mpage_cancel_$sz "$sz" "--state match_menu_host" "wait 4,seek m_players,wait 3,a,wait 4,expect_focus p_kick_1,seek p_kick_2,wait 3,a,wait 3,expect_focus cancel,b,wait 3,expect_no_action kick_seat,expect_focus p_kick_1"
  run mpage_ok_$sz "$sz" "--state match_menu_host" "wait 4,seek m_players,wait 3,a,wait 4,seek p_kick_2,wait 3,a,wait 3,right,wait 3,expect_focus kick,a,wait 2,expect_action kick_seat"
  run mpage_back_$sz "$sz" "--state match_menu_host" "wait 4,seek m_players,wait 3,a,wait 4,b,wait 3,expect_focus m_resume"
done
# a guest's Tab menu (no can_kick) has no "Oyuncular" row, and a phone's match has no chip
for st in match_menu; do
  out=$("$host" --headless --quiet --state $st --size 1280x720 --time 2 --pad "wait 4,seek m_players" 2>&1 || true)
  if grep -q 'seek\] m_players ok' <<< "$out"; then
    echo "check_sec8: FAIL guest_no_players_page: a guest's Tab menu has Oyuncular" >&2
    fail=1
  fi
done
out=$("$host" --headless --quiet --platform android --state match_room_kick --size 915x412 --time 2 --pad "wait 4,seek kick_1" 2>&1 || true)
if grep -q 'seek\] kick_1 ok' <<< "$out"; then
  echo "check_sec8: FAIL phone_no_chip: a phone's players strip has a chip" >&2
  fail=1
fi
# a guest of a private room has no "At"; the PS4's room shows the code without Kopyala
out=$("$host" --headless --quiet --state room_private_guest --size 1280x720 --time 2 --pad "wait 4,seek kick_0" 2>&1 || true)
if grep -q 'seek\] kick_0 ok' <<< "$out"; then
  echo "check_sec8: FAIL guest_no_at: a guest's room has an At" >&2
  fail=1
fi
out=$("$host" --headless --quiet --state room_private_host_ps4 --size 1280x720 --time 2 --pad "wait 4,seek copy_code" 2>&1 || true)
if grep -q 'seek\] copy_code ok' <<< "$out"; then
  echo "check_sec8: FAIL ps4_no_copy: the PS4's room has Kopyala" >&2
  fail=1
fi
[ "$fail" = 0 ] && echo "check_sec8: OK" || exit 1
