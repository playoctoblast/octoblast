#!/usr/bin/env bash
# check_quit_card.sh UI_HOST -- [W1-QUIT] SW-QUIT-CANCEL: the "Uygulama kapatılsın mı?" card by pad on the Switch, at 1280x720.
# Run by check_states.sh (CTest "ui_host_states"; a script, not CTest entries, so app20/CMakeLists.txt, which is part of the
# network identity, stays byte-identical).
#
# The 6 Nov report: on the console "Vazgeç" did not answer the controller. The cause reproduced here: a touch on the card's
# empty space hides ImGui's navigation cursor, and while it is hidden a pad's A activates nothing (only a D-pad press shows
# the cursor again; the left stick never moves ImGui's focus). B kept working. A now closes the card like Vazgeç then.
#   hold KEY N   the key stays down N frames (a real thumb)        tap X Y   a finger on the screen (the mouse stays after it)
#   minus_hold   the Switch host's - hold (0.6 s -> one-frame input.quit_chord)
# Cases 3 and 4 FAIL without the fix in ui/screens/quit.cpp (a_hidden); the rest pass either way (guards).
set -euo pipefail
host=${1:?usage: check_quit_card.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy

fail=0
# name | ui_host args | pad script | regexps (one per line, newline-separated) the output must each match ("-" = none)
run() {
  local name=$1 args=$2 script=$3 want=$4 out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size 1280x720 --pad "$script" 2>&1); then
    echo "check_quit_card: FAIL $name: $(echo "$out" | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ]; then
    local pat
    while IFS= read -r pat; do
      if ! grep -Eq "$pat" <<< "$out"; then
        echo "check_quit_card: FAIL $name: output lacks /$pat/: $(echo "$out" | tail -3 | tr '\n' ' ')" >&2
        fail=1
      fi
    done <<< "$want"
  fi
}

home="--platform switch --state home"
menu="--state quit_confirm_switch_menu"
# 1/2: A held 6 frames closes the card (Ana ekran: A then reaches the board; Tab menu: B then closes the menu, so the card is gone)
run held_home "$home" "expect home,minus_hold,wait 4,hold a 6,wait 6,expect_no_action quit,hold a 6,wait 6,expect_action navigate" -
run held_menu "$menu" "expect match_menu,hold a 6,wait 6,expect_no_action quit,hold b 6,expect_action menu_close" -
# 3/4: the touch case (the regression): A does not wait for a D-pad press
run touch_home "$home" "expect home,minus_hold,wait 3,tap 640 360,wait 3,hold a 6,wait 6,expect_no_action quit,hold a 6,wait 6,expect_action navigate" -
run touch_menu "$menu" "expect match_menu,tap 640 330,wait 3,hold a 6,wait 6,expect_no_action quit,hold b 6,expect_action menu_close" -
# 5: after the touch a D-pad press shows the cursor; A then acts on the focus as ever (right = Kapat quits)
run touch_dpad_kapat "$home" "expect home,minus_hold,wait 3,tap 640 360,wait 3,hold right 3,wait 3,hold a 6,expect_action quit" -
# 6: without a touch right + A = Kapat quits with a held A too
run held_kapat "$home" "expect home,minus_hold,wait 4,hold right 6,wait 3,hold a 6,expect_action quit" -
# 7/8: the card's log record (ui::last_quit_card; the Switch host writes the same as [blt2][switch][quitcard] lines)
run log_touch "$home" "expect home,minus_hold,wait 3,tap 640 360,wait 3,hold a 6,wait 6" '\[quitcard\] open #1 cursor=1 focus=1
\[quitcard\] closed by pad_a_hidden \(#1\)'
run log_pad "$home" "expect home,minus_hold,wait 3,hold a 6,wait 6" '\[quitcard\] open #1 cursor=1 focus=1
\[quitcard\] closed by vazgec \(#1\)'

if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_quit_card: OK (8 cases)"
