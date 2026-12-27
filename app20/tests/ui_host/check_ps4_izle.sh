#!/usr/bin/env bash
# check_ps4_izle.sh UI_HOST -- [3.7 Y-PS4IZLE] the PS4 watches, takes a seat, returns and plays the server's recordings by pad alone (circle
# confirms; the PS4 layout has no mouse, no keyboard, no touch screen). The states are the PS4 copies (platform preset "ps4", can_spectate /
# can_take: what ps4/src/main_ps4.cpp gives the app since its spectator link) of the SEY-9 / SEY-10, GEC-1, B5 and DONUS-DUGME states:
#   İnternetten Oyna: the pad reaches "İzle" of a room in its lobby and of a running game and "Katıl" of a running game with free seats, the
#   confirm press asks to watch / to take a seat, the way back works; the waiting card; the viewer's screen and its menu's "İzlemeyi bırak";
#   Tekrarlar > Sunucu: a recording's play button; the recording's player: pause, "Sonraki tur" and "Çık"; the red "Oyuna dön" on the lists.
# Written in 3.5 (branch w35/ps4-izle, parked by ruling 272); the waits are frame counts widened as check_sey10.sh's (T-CILA1 K-6).
# check_ps4_hints.sh draws ps4_* states for foreign words. Run by check_states.sh.
set -euo pipefail
host=${1:?usage: check_ps4_izle.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | state | pad script | regexp the output must match
  local name=$1 size=$2 state=$3 script=$4 want=$5 out
  n=$((n + 1))
  if ! out=$("$host" --headless --quiet --state "$state" --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_ps4_izle: FAIL $name ($size $state): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if ! grep -Eq "$want" <<< "$out"; then
    echo "check_ps4_izle: FAIL $name ($size $state): output lacks /$want/" >&2
    fail=1
  fi
}
for sz in 1920x1080 1280x720 960x720; do
  # the room list: Katıl is the lobby row's first stop, İzle by the pad, confirm on İzle asks to watch; back to Katıl
  run lobby_izle "$sz" ps4_internet_watch "wait 12,expect_focus join_0,seek watch_0,wait 8,expect_focus watch_0,a,wait 8,expect_action spectate_room" 'seek\] watch_0 ok'
  run lobby_back "$sz" ps4_internet_watch "wait 12,seek watch_0,wait 8,seek join_0,wait 8,expect_focus join_0" 'seek\] join_0 ok'
  run running_izle "$sz" ps4_internet_watch "wait 12,seek watch_1,wait 8,expect_focus watch_1,a,wait 8,expect_action spectate_room" 'seek\] watch_1 ok'
  # a running game with free seats: "Katıl" (take) and "İzle" on the same row, both reached and pressed by the pad
  run take_row "$sz" ps4_internet_take "wait 12,seek take_0,wait 8,expect_focus take_0,a,wait 8,expect_action take_seat" 'seek\] take_0 ok'
  run take_row_watch "$sz" ps4_internet_take "wait 12,seek watch_1,wait 8,expect_focus watch_1,a,wait 8,expect_action spectate_room" 'seek\] watch_1 ok'
  # the waiting card (a console has no `now`): drawn, with its Vazgeç
  run wait_card "$sz" ps4_internet_watch_wait "wait 12,expect_drawn_text Sonraki oyun bekleniyor.,expect_drawn_text Vazgeç" 'script passed'
  # the viewer at the live edge, and its menu's "İzlemeyi bırak"
  run live "$sz" ps4_match_watch_live "wait 12,expect_fit" 'script passed'
  run stop "$sz" ps4_match_watch_menu "wait 12,expect_drawn_text İzlemeyi bırak,seek m_leave,wait 8,a,wait 8,expect_action leave_room" 'seek\] m_leave ok'
  # Tekrarlar > Sunucu: a recording's play button (download, then play)
  run srv_open "$sz" ps4_replays_server "wait 12,seek rp_srv_play_0,wait 8,a,wait 8,expect_action server_replay_open" 'seek\] rp_srv_play_0 ok'
  # the recording's player: pause first, then Sonraki tur and Çık
  run srv_player "$sz" ps4_match_replay_server "wait 12,expect_focus rp_pause,a,wait 8,expect_action replay_toggle_pause,seek rp_next,wait 8,a,wait 8,expect_action replay_next_round,seek rp_exit,wait 8,a,wait 8,expect_action replay_exit" 'seek\] rp_exit ok'
  run srv_paused "$sz" ps4_match_replay_server_paused "wait 12,expect_drawn_text Devam,expect_fit" 'script passed'
  # the red "Oyuna dön" on the lists (the room screen's is checked by check_rejoin_button.sh): in the header beside the top buttons when the
  # window has room there (up to the top row, then left past the name: ui_host's `seek` heuristic does not find that turn), else at the bottom
  case $sz in 960x720) way="seek rejoin_go,wait 8" ;; *) way="up,wait 6,left,wait 6,left,wait 6,expect_focus rejoin_go" ;; esac
  for st in ps4_internet_rejoin ps4_lan_rejoin; do
    run rejoin_$st "$sz" $st "wait 12,expect_fit,expect_clear rejoin_go items,expect_drawn_text Oyuna dön,$way,a,wait 6,expect_action rejoin_match" 'script passed'
  done
done
[ "$fail" = 0 ] && echo "check_ps4_izle: OK ($n runs)" || exit 1
