#!/usr/bin/env bash
# check_oda_at.sh UI_HOST -- [3.5 ODA-AT] (rulings 253, 254; CO-4, CO-8) the room host's kick without the seats' "At":
#   * the room screen: "Yönet" on the host's own seat (in the state chip's place, CO-8) opens the "Oyuncu at" list (a LAN room: straight away;
#     an internet room with the owner powers: the choices' "Oyuncu at" button); a pick ("kick_<slot>") asks "{isim} odadan atılsın mı?"
#     (Vazgeç has the focus, "At" emits kick_seat); Vazgeç / B goes back to the list, B again closes it;
#   * a running game: the Tab menu's "Oyuncu at" row ("m_players") and its page ("p_kick_<slot>"), the same question, alive and dead;
#   * no "At" beside the players any more (seats, the players panel: neither the pad nor a click finds one); none of it for a guest.
# By pad on 4 desktop window shapes and the Switch (1280x720), the PS4's state preset, by touch (tap_item) on the Android phone shapes.
# Run by check_states.sh (CTest "ui_host_states").
set -euo pipefail
host=${1:?usage: check_oda_at.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_oda_at: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
absent() {   # name | size | ui_host args | item that must not be reachable by the pad
  local name=$1 size=$2 args=$3 item=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 4,seek $item" 2>&1 || true)
  if grep -q "seek\] $item ok" <<< "$out"; then
    echo "check_oda_at: FAIL $name: $item is reachable" >&2
    fail=1
  fi
}
for shape in "1280x720|" "960x720|" "800x600|" "1920x1080|" "1280x720|--platform switch"; do
  sz=${shape%%|*}
  pl=${shape#*|}
  tag=${sz}${pl:+_switch}
  # a LAN room's host: "Yönet" is the kick list; pick, Vazgeç back to the list, B closes it; pick, "At"
  run lan_kick_$tag "$sz" "$pl --state room_private_host" "wait 4,seek owner_manage,wait 3,a,wait 4,expect_focus kick_1,seek kick_2,wait 3,a,wait 4,expect_focus cancel,right,wait 3,expect_focus kick,a,wait 2,expect_action kick_seat"
  run lan_kick_back_$tag "$sz" "$pl --state room_private_host" "wait 4,seek owner_manage,wait 3,a,wait 4,a,wait 4,expect_focus cancel,b,wait 4,expect_focus kick_1,b,wait 4,expect_no_action kick_seat,seek owner_manage"
  # an internet room's owner: the choices' "Oyuncu at", then the same list
  run inet_kick_$tag "$sz" "$pl --state room_owner_inet" "wait 4,seek owner_manage,wait 3,a,wait 4,seek kick_list,wait 3,a,wait 4,expect_focus kick_1,a,wait 4,expect_focus cancel,right,wait 3,a,wait 2,expect_action kick_seat"
  run inet_kick_back_$tag "$sz" "$pl --state room_owner_inet" "wait 4,seek owner_manage,wait 3,a,wait 4,seek kick_list,wait 3,a,wait 4,b,wait 4,expect_focus own_1,b,wait 3,expect_no_action kick_seat,expect_no_action close_room"
  # the Tab menu of a running game: alive, and with the own bomber dead
  for st in match_menu_host match_menu_host_dead; do
    run tab_${st}_$tag "$sz" "$pl --state $st" "wait 4,seek m_players,wait 3,a,wait 4,expect_focus p_kick_1,a,wait 3,expect_focus cancel,right,wait 3,expect_focus kick,a,wait 2,expect_action kick_seat"
  done
  run tab_back_$tag "$sz" "$pl --state match_menu_host_dead" "wait 4,seek m_players,wait 3,a,wait 4,a,wait 3,expect_focus cancel,b,wait 3,expect_focus p_kick_1,b,wait 3,expect_focus m_resume,expect_no_action kick_seat"
  # no "At" beside a player: not on the seats, not in the game's players panel (alive or dead)
  absent seat_at_$tag "$sz" "$pl --state room_private_host" kick_2
  absent panel_at_$tag "$sz" "$pl --state match_room_kick" kick_1
  absent panel_at_dead_$tag "$sz" "$pl --state match_room_kick_dead" kick_1
  # a guest (not the room's creator): no "Yönet", no "Oyuncu at" row, alive or dead
  absent guest_room_$tag "$sz" "$pl --state room_private_guest" owner_manage
  absent guest_tab_$tag "$sz" "$pl --state match_menu" m_players
  absent guest_tab_dead_$tag "$sz" "$pl --state match_bahis_open_menu" m_players
done
# the old chip's place in the players panel (1920x1080): a click there opens nothing any more
run panel_click_1920 1920x1080 "--state match_room_kick" "wait 4,tap 527 187,wait 6,expect_no_action menu_open,expect_no_action kick_seat"
# the PS4 (pad only, its state preset)
run ps4_lan_kick 1280x720 "--state room_private_host_ps4" "wait 4,seek owner_manage,wait 3,a,wait 4,a,wait 4,expect_focus cancel,right,wait 3,a,wait 2,expect_action kick_seat"
# phones by touch: the own seat, a pick, the question's "At"; the Tab menu's sheet (dead)
for sz in 412x915 915x412; do
  run phone_lan_kick_$sz "$sz" "--platform android --state room_private_host" "wait 4,tap_item owner_manage,wait 6,tap_item kick_2,wait 6,tap_item kick,wait 3,expect_action kick_seat"
  run phone_inet_kick_$sz "$sz" "--platform android --state room_owner_inet" "wait 4,tap_item owner_manage,wait 6,tap_item kick_list,wait 6,tap_item kick_1,wait 6,tap_item kick,wait 3,expect_action kick_seat"
  run phone_tab_dead_$sz "$sz" "--platform android --state match_menu_host_dead" "wait 4,seek m_players,wait 3,tap_item m_players,wait 6,tap_item p_kick_2,wait 6,tap_item kick,wait 3,expect_action kick_seat"
  absent phone_seat_at_$sz "$sz" "--platform android --state room_private_host" kick_2
done
[ "$fail" = 0 ] && echo "check_oda_at: OK ($n runs)" || exit 1
