#!/usr/bin/env bash
# check_open_mic.sh UI_HOST -- [v3-voice2] review fix RV2-P1 / RV2-P6 / RV2-P9 (PLAN 8.1 ruling 75: a clear mark while the
# microphone is open; docs/V3_VOICE2.md 5). In a room with "Hep açık" in effect the "Mikrofon açık" mark is drawn on
# every screen and window shape, inside the window and off the DS picture when the band beside it has room
# (ui_host --expect-mic-mark yes); push-to-talk and a listen-only device draw none (no). V3R-2: a Switch whose open
# microphone is silent or whose jack looked empty still shows it (the capture sends the next sound). Run by
# check_states.sh (CTest "ui_host_states"). The PNGs go to a temp folder and are deleted.
# The heartbeat gate (voice/ui_heartbeat.h): ui::last_open_mic_mark() is also what both hosts report to the voice
# engine after every frame ("Hep açık" sends only while frames with the mark come), so "yes" here is the gate open on
# that screen and "no" the gate shut for "Hep açık"; the party device's match, its narrow strips and its Tab page too.
set -euo pipefail
host=${1:?usage: check_open_mic.sh path/to/ui_host}
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
# state  size  expect
cases="
open_mic_replays 1280x720 yes
open_mic_replays 960x720 yes
open_mic_replays 960x540 yes
open_mic_settings 1280x720 yes
open_mic_advanced 1280x720 yes
open_mic_controls 1280x720 yes
voice_board_v2_session 1280x720 yes
open_mic_match_replay 1280x720 yes
open_mic_match_replay 1024x768 yes
open_mic_match_replay 960x720 yes
open_mic_match_replay 700x600 yes
open_mic_match 1280x720 yes
open_mic_match 1024x768 yes
open_mic_match 960x720 yes
open_mic_match 720x720 yes
open_mic_match 960x540 yes
match_menu_voice_session 1280x720 yes
match_menu_voice_session 960x720 yes
room_party_voice 1280x720 yes
room_party_voice_gesture 1280x720 yes
match_party_voice 1280x720 yes
match_party_voice 960x720 yes
match_party_voice 1024x768 yes
match_menu_voice_page_party 1280x720 yes
match_menu_voice_page_party 960x720 yes
open_mic_switch_replays 1280x720 yes
switch_match_voice 1280x720 yes
open_mic_switch_silent 1280x720 yes
open_mic_switch_silent 960x720 yes
open_mic_switch_jack_match 1280x720 yes
open_mic_switch_jack_match 960x720 yes
open_mic_switch_listen 1280x720 no
switch_room_voice_listen 1280x720 no
room_voice 1280x720 no
match_voice 960x720 no
voice_board_v2_binding 1280x720 no
"
n=0
fails=0
while read -r state size expect; do
  [ -z "$state" ] && continue
  if ! SDL_VIDEODRIVER=dummy "$host" --quiet --frames 2 --shot "$state" "$size" "$out/$state-$size.png" --expect-mic-mark "$expect" >/dev/null; then
    fails=$((fails + 1))
  fi
  n=$((n + 1))
done <<< "$cases"
if [ "$fails" -ne 0 ]; then
  echo "check_open_mic: $fails of $n cases FAILED"
  exit 1
fi
echo "check_open_mic: OK ($n cases)"
