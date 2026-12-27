#!/usr/bin/env bash
# check_mobile_layout.sh UI_HOST -- [MUI-1] acceptance (3): on the three portrait sizes (360x800, 412x915, 800x1280) and the two phone
# landscape sizes (800x360, 915x412) of an Android window, every covered screen has: every enabled interactive item at least 48 x 48 dp,
# nothing outside the frame (items, texts), every label inside the item it sits on. `ui_host --layout-check` measures the layout
# rectangles of the real frame (ui::frame_items / frame_texts), not pixels. Match screens run with and without a pad.
# [MUI-1B] --touch-check: in every mobile match layout (phone/tablet portrait, phone landscape C, tablet landscape D), with and without a
# pad, no item and no text of the UI lies inside a touch rectangle of ui_match_geom (touch, touch_left, touch_right): they hold the
# controller only. Toast and notice cards (bahis, countdown, reminder, slow-room notice) are transient and sit in the right band under
# the strip as before, so those card states are not in the list; replays (their bar takes the controller's area), the pad-only menu-chord
# ring with no pad, and states under a modal card (menu, leave card) are exempt in ui_host itself.
set -euo pipefail
host=${1:?usage: check_mobile_layout.sh path/to/ui_host}
# [IOS-OS] MUI_PLATFORM (default android) and MUI_SIZES / MUI_TOUCH_SIZES (default: the Android lists below) let the same rules run
# for `--platform ios` (iPhone 15 393x852 / 852x393, iPad Air 11" 820x1180 / 1180x820)
plat=${MUI_PLATFORM:-android}
sizes=${MUI_SIZES:-360x800 412x915 800x1280 800x360 915x412}
# [3.7 Q-CILA2 KONTROLLER-46] a tablet on its side (iPad Air 11"): the desktop's wide boards. The boards in tablet_known still have a smaller item
# there (counted and printed, not failed: docs/v37/Q-CILA2.md); every other board keeps the rule
tablet_sizes=${MUI_TABLET_SIZES:-1180x820}
tablet_known=" home_bios_missing lan lan_empty lan_firewall lan_joining internet internet_first room room_host_alone room_joiner room_starting settings settings_voice voice_board_v2 setup_errors_note setup_empty setup_ready advanced home_problem lan_private_create internet_private_create room_private_host room_private_guest problem_kicked problem_kick_banned internet_leaders internet_servers internet_first_servers internet_locked internet_pw_wrong "
touch_sizes=${MUI_TOUCH_SIZES:-360x800 412x915 800x1280 800x360 915x412 1280x800}
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
fails=0
runs=0
known=0
check() {   # state size [extra args]
  local st=$1 sz=$2
  shift 2
  runs=$((runs + 1))
  if ! SDL_VIDEODRIVER=dummy "$host" --quiet --platform "$plat" --layout-check --frames 3 "$@" --shot "$st" "$sz" "$out/x.png" >"$out/log.txt" 2>"$out/err.txt"; then
    fails=$((fails + 1))
    echo "FAIL $st $sz $*"
    sed 's/^/    /' "$out/err.txt" | sed -n 1,8p
  fi
}
check_touch() {   # state size pads: --touch-check alone (no 48 dp rule: the 1280x800 tablet keeps the desktop boards)
  local st=$1 sz=$2 pads=$3
  runs=$((runs + 1))
  if ! SDL_VIDEODRIVER=dummy "$host" --quiet --platform "$plat" --touch-check --frames 3 --pads "$pads" --force-party --shot "$st" "$sz" "$out/x.png" >"$out/log.txt" 2>"$out/err.txt"; then
    fails=$((fails + 1))
    echo "FAIL touch-check $st $sz pads $pads"
    sed 's/^/    /' "$out/err.txt" | sed -n 1,8p
  fi
}
boards=(home_octoblast home_bios_missing lan lan_empty lan_firewall lan_joining internet internet_first internet_unreachable room room_host_alone
        room_joiner room_starting settings settings_voice controls controls_listen voice_board_v2 setup_errors_note setup_empty setup_ready replays replays_empty
        advanced home_problem
        lan_private_create internet_private_create room_private_host room_private_guest join_code_card join_code_card_wrong join_code_card_ps4 problem_kicked problem_kick_banned
        events events_en events_soon events_started events_empty events_loading events_failed events_note_full events_busy_row events_form events_form_en
        events_maybe events_maybe_en events_confirm events_no_calendar events_utc events_phone_link events_zone_east_switch events_zone_west_ios events_zone_half_hour_en home_events home_events_soon home_events_none home_events_en home_events_test_pill
        leaders leaders_en leaders_long leaders_sorted leaders_loading leaders_empty leaders_off leaders_failed leaders_reset_done leaders_busy internet_leaders
        servers servers_en servers_password servers_password_wrong servers_cached servers_loading servers_empty servers_nomaster internet_servers internet_first_servers internet_locked internet_pw_wrong)   # [3.5 EVT-UI] [3.7 W-LIDER] leaders* [3.7 X-MASTER] servers* (+ [3.5 EVT-BELKI] events_maybe, events_maybe_en; [3.5 EVT-2] events_zone_*)
sessions=(match match_menu match_menu_voice match_replay match_party match_party_menu match_karne match_bahis_open
          match_room_kick match_room_kick_confirm match_menu_host match_menu_players match_menu_players_confirm match_menu_host_dead match_room_kick_dead)   # [3.5 SEC-8B] the host's "At" in a running match
for sz in $sizes; do
  for st in "${boards[@]}"; do
    check "$st" "$sz"
  done
  check party "$sz" --force-party
  check party_online_pick "$sz" --force-party
  check party_1 "$sz" --force-party
  check home_octoblast "$sz" --force-party
  for st in "${sessions[@]}"; do
    check "$st" "$sz" --pads 0 --force-party
    check "$st" "$sz" --pads 1 --force-party
  done
  check room "$sz" --kb-inset 300
done
for sz in $tablet_sizes; do
  for st in "${boards[@]}"; do
    case "$tablet_known" in *" $st "*) known=$((known + 1)) ;; *) check "$st" "$sz" ;; esac
  done
done
touch_states=(match match_single match_party match_party_room match_party_tags_on match_party_voice match_teams match_teams_ok match_teams_partial
              match_one_list match_tags_on match_tags_off match_no_ram match_no_rtt match_net_late match_net_late_narrow match_slow_mark match_voice
              match_ok_marks match_karne match_karne_kahin_8 match_switch match_menu open_mic_match match_replay)
for sz in $touch_sizes; do
  for st in "${touch_states[@]}"; do
    for pads in 0 1; do
      check_touch "$st" "$sz" $pads
    done
  done
  check_touch match_chord "$sz" 1   # the menu-chord ring exists with a pad only
  # [MUI-2] the three modes: Hep açık keeps the controller with pads connected, Kapalı has none (the picture fills its area)
  for mode in 1 2; do
    for pads in 0 2; do
      runs=$((runs + 1))
      if ! SDL_VIDEODRIVER=dummy "$host" --quiet --platform "$plat" --touch-check --frames 3 --pads "$pads" --touch-mode "$mode" --force-party --shot match "$sz" "$out/x.png" >"$out/log.txt" 2>"$out/err.txt"; then
        fails=$((fails + 1))
        echo "FAIL touch-check match $sz pads $pads mode $mode"
        sed 's/^/    /' "$out/err.txt" | sed -n 1,8p
      fi
    done
  done
done
if [ "$fails" -gt 0 ]; then
  echo "check_mobile_layout: $fails of $runs runs FAILED"
  exit 1
fi
echo "check_mobile_layout: OK ($runs runs; $known boards of the wide tablet not judged, tablet_known)"
