#!/usr/bin/env bash
# check_sey10.sh UI_HOST -- [3.5 SEY-10] the Switch's "İzle" (spectator) by pad alone: the Switch layout (no mouse, no keyboard) of the room list
# reaches "İzle" of a room in its lobby and of a room whose game runs with the d-pad, A on it asks to watch (the action the app answers with the
# waiting card: "Sonraki oyun bekleniyor." on a console, which has no `now`), and the way back to "Katıl" works. Run by check_states.sh.
# [3.7 T-CILA1 K-6] the waits are frame counts (the headless clock is fixed); a loaded Mac once failed running_row_izle (J-CILA-UI K-6, not
# reproduced in 60 parallel runs): the waits are wider now so a late first frame / late list cannot cost a step
set -euo pipefail
host=${1:?usage: check_sey10.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
run() {   # name | ui_host args | pad script | regexp the output must match
  local name=$1 args=$2 script=$3 want=$4 out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size 1280x720 --time 2 --pad "$script" 2>&1); then
    echo "check_sey10: FAIL $name: $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if ! grep -Eq "$want" <<< "$out"; then
    echo "check_sey10: FAIL $name: output lacks /$want/" >&2
    fail=1
  fi
}
# the lobby room (row 0): Katıl first, İzle by the pad, A on İzle, back to Katıl
run lobby_row_izle "--state internet_watch_switch" "wait 12,expect_focus join_0,seek watch_0,wait 8,expect_focus watch_0,a,wait 8,expect_action spectate_room" 'seek\] watch_0 ok'
run lobby_row_back "--state internet_watch_switch" "wait 12,seek watch_0,wait 8,seek join_0,wait 8,expect_focus join_0" 'seek\] join_0 ok'
# the running game (row 1): İzle is the default stop of that row
run running_row_izle "--state internet_watch_switch" "wait 12,seek watch_1,wait 8,expect_focus watch_1,a,wait 8,expect_action spectate_room" 'seek\] watch_1 ok'
# the same on a 1920x1080 docked picture and in English
run docked_1080 "--state internet_watch_switch --size 1920x1080" "wait 12,seek watch_0,wait 8,expect_focus watch_0" 'seek\] watch_0 ok'
if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_sey10: OK"
