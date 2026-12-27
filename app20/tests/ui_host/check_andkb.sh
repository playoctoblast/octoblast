#!/usr/bin/env bash
# check_andkb.sh UI_HOST -- [AND-KB] the phone keyboard in the app's text fields and [DPAD-STICK] the left stick as a menu D-pad.
# Run by check_states.sh (CTest "ui_host_states"; a script, not CTest entries). All on the headless dummy video driver.
#  1. the text-input gate's rule (ui_host --gate-selftest: one start per field, one stop, the keyboard the system hid closes the field
#     after 0.35 s, a hardware keyboard never does, a rotation does not);
#  2. every text field of the app, in layout A (360x800, keyboard 300 px) and C (800x360, keyboard 170 px): tapping it calls the sink's
#     start once with the field's own rectangle, the field ends above the keyboard and inside the window (also when it was scrolled
#     to the bottom of a list: the picture is lifted), Enter closes it: one stop;
#  3. the back key (Esc: host_loop.cpp maps Android's back to it) with a field open closes the field first and keeps the text, the next
#     one is the app's back; a keyboard the system hid (kbd 0) closes the field by itself and the next Back is a back;
#  4. the Switch's keyboard rule on a phone: a ready joiner is not ready while a room field is open and gets it back;
#  5. UTF-8: ç ğ ı İ ö ş ü and capitals arrive through SDL_TEXTINPUT (the real backend), backspace removes whole characters, composing
#     text (SDL_TEXTEDITING) is not inserted, the field's limit counts characters, not bytes;
#  6. the left stick: thresholds (0.55 on / 0.35 off), the same repeat as the D-pad, one step with the D-pad held too, nothing while a
#     match is played; desktop (Mac) and Android alike; the Switch's own host is not touched.
set -euo pipefail
host=${1:?usage: check_andkb.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
runs=0
bad() { echo "check_andkb: FAIL $1: $2" >&2; fail=1; }
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name" "($size $args) $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')"
  fi
}
runs=$((runs + 1))
"$host" --gate-selftest >/dev/null || bad gate_selftest "the gate rule"

# ── 2. every field, both layouts ──
field() {   # size keyboard state tap-item field [pre-steps]
  run "field_$3_$5_$1" "$1" "--platform android --state $3" \
    "wait 4,${6:-}tap_item $4,wait 3,expect_ime start $5,kbd $2,wait 3,expect_above $5,key_enter,wait 3,kbd 0,wait 3,expect_ime stop"
}
for c in "360x800 300" "800x360 170"; do
  set -- $c
  sz=$1 kb=$2
  field "$sz" "$kb" settings name name
  field "$sz" "$kb" advanced ip ip
  field "$sz" "$kb" internet_first server server
  field "$sz" "$kb" lan room_name_lan room_name
  field "$sz" "$kb" room chat chat
done
# the fields further down a list: scrolled to them first (A: the port, C: the server address and the port), then lifted over the keyboard
field 360x800 300 advanced lobby_port lobby_port "wheel 180 400 -5,wait 8,"
field 800x360 170 advanced server server "wheel 400 200 -3,wait 3,"
field 800x360 170 advanced lobby_port lobby_port "wheel 400 200 -7,wait 8,"
# a keyboard that is not up (height 0): nothing is lifted
run lift_none_without_keyboard 360x800 "--platform android --state settings" "wait 4,tap_item name,wait 3,expect_lift 0"
run lift_chat_portrait_own_layout 360x800 "--platform android --state room" "wait 4,tap_item chat,wait 3,kbd 300,wait 3,expect_lift 0,expect_above chat"
run lift_when_field_low 360x800 "--platform android --state advanced" "wait 4,wheel 180 400 -5,wait 8,tap_item lobby_port,wait 3,kbd 300,wait 3,expect_lift 20"

# ── 3. the back key: the keyboard first ──
for c in "360x800 300" "800x360 170"; do
  set -- $c
  run back_keyboard_first_$1 "$1" "--platform android --state settings" \
    "wait 4,tap_item name,wait 3,kbd $2,wait 3,type abc,wait 2,expect_ime start,esc,wait 3,expect_ime stop,expect_no_action back,expect_text name Ayşeabc,expect settings,esc,wait 3,expect_action back"
  run back_system_hid_$1 "$1" "--platform android --state settings" \
    "wait 4,tap_item name,wait 3,kbd $2,wait 3,type abc,wait 2,expect_ime start,kbd 0,wait 30,expect_ime stop,expect_text name Ayşeabc,expect_no_action back,esc,wait 3,expect_action back"
  # a rotation: the height is gone for 0.2 s and comes back: the field stays open (no stop)
  run rotation_keeps_field_$1 "$1" "--platform android --state settings" \
    "wait 4,tap_item name,wait 3,kbd $2,wait 3,expect_ime start,kbd 0,wait 12,kbd $2,wait 20,expect_ime none,type x,wait 2,expect_text name Ayşex"
  # a hardware keyboard (a field open, no keyboard height ever): typing works, nothing is closed
  run hardware_keyboard_$1 "$1" "--platform android --state settings" \
    "wait 4,tap_item name,wait 3,type Ayşe,wait 120,expect_ime start,expect_text name AyşeAyşe"
done
# desktop and the Switch: Esc keeps its old meaning (reverts the edit); no sink calls change what the field does
run desktop_esc_reverts 1280x720 "--state settings" "wait 4,tap_item name,wait 3,type zzz,wait 2,esc,wait 3,expect_text name Ayşe"

# ── 4. not ready while typing in a room ──
run unready_while_typing 360x800 "--platform android --state room_joiner_ready" \
  "wait 4,tap_item chat,wait 3,expect_action set_ready=0,key_enter,wait 4,kbd 0,wait 5,expect_action set_ready=1"
run host_stays_ready 360x800 "--platform android --state room" "wait 4,tap_item chat,wait 3,expect_no_action set_ready"

# ── 5. UTF-8 ──
tr7='çğıİöşü'
tr5='ÇĞÖŞÜ'
run turkish_sdltext 360x800 "--platform android --state settings" "wait 4,tap_item name,wait 3,backspace x12,wait 3,sdltext $tr7,wait 3,expect_text name $tr7"
run turkish_capitals 360x800 "--platform android --state settings" "wait 4,tap_item name,wait 3,backspace x12,wait 3,sdltext $tr5,wait 3,expect_text name $tr5"
run backspace_whole_chars 360x800 "--platform android --state settings" "wait 4,tap_item name,wait 3,backspace x12,wait 3,sdltext $tr7,wait 3,backspace,wait 3,expect_text name çğıİöş,backspace x2,wait 3,expect_text name çğıİ"
run composing_not_inserted 360x800 "--platform android --state settings" "wait 4,tap_item name,wait 3,backspace x12,wait 3,sdledit ş,wait 3,expect_text name <empty>,sdltext ş,wait 3,expect_text name ş"
# the name field takes 10 characters: 12 two-byte letters are 24 bytes, the first 10 stay (never cut inside a character)
run limit_counts_characters 360x800 "--platform android --state settings" "wait 4,tap_item name,wait 3,backspace x12,wait 3,sdltext çğıİöşüÇĞÖŞÜ,wait 3,expect_text name çğıİöşüÇĞÖ"

# ── 6. the left stick (needs the virtual pad: the real SDL2 backend reads the stick) ──
vp="--virtual-pad xbox"
# thresholds: 0.3 and 0.5 (below the 0.55 start) move nothing, 0.6 moves one step
run stick_below_threshold 1280x720 "--state home $vp" "wait 4,expect_focus home_card0,vaxis lx 0.3 6,wait 4,expect_focus home_card0,vaxis lx 0.5 6,wait 4,expect_focus home_card0"
run stick_moves_focus 1280x720 "--state home $vp" "wait 4,expect_focus home_card0,vaxis lx 0.8 3,wait 6,expect_focus home_card1,vaxis lx -0.8 3,wait 6,expect_focus home_card0"
run stick_down_up 1280x720 "--state settings $vp" "wait 4,vaxis ly 0.9 3,wait 6,vaxis ly -0.9 3,wait 6,expect_focus back"
# hysteresis: pushed to 0.8, eased to 0.4 (above the 0.35 end): still the same direction, not a new press
run stick_hysteresis 1280x720 "--state home $vp" "wait 4,vaxis lx 0.8 3,wait 4,expect_focus home_card1,vaxis lx 0.45 30,wait 4,expect_focus home_card1"
# the same repeat as the D-pad: held 50 frames, the stick and the D-pad button walk to the same place
dp=$("$host" --headless --quiet --state home $vp --size 1280x720 --time 2 --pad "wait 4,vbtn right 50,wait 4,focus" 2>&1 | grep '^\[focus\]' || true)
st=$("$host" --headless --quiet --state home $vp --size 1280x720 --time 2 --pad "wait 4,vaxis lx 0.9 50,wait 4,focus" 2>&1 | grep '^\[focus\]' || true)
runs=$((runs + 1))
[ -n "$dp" ] && [ "$dp" = "$st" ] || bad stick_repeat_equals_dpad "D-pad '$dp' stick '$st'"
# one step with both: the D-pad button and the stick pushed right together walk exactly like the D-pad alone
both=$("$host" --headless --quiet --state home $vp --size 1280x720 --time 2 --pad "wait 4,vaxis lx+right 0.9 50,wait 4,focus" 2>&1 | grep '^\[focus\]' || true)
runs=$((runs + 1))
[ -n "$dp" ] && [ "$dp" = "$both" ] || bad stick_no_double_step "D-pad '$dp' both '$both'"
run stick_keys_one_direction 1280x720 "--state home $vp" "wait 4,vaxis lx+right 0.9 6h,wait 2,expect_key dpadright down,expect_key lstickright down"
run stick_alone_is_dpad_key 1280x720 "--state home $vp" "wait 4,expect_key dpadright up,vaxis lx 0.9 6h,wait 2,expect_key dpadright down,expect_key lstickright down"
# a match: the switch is off, the stick does not become a D-pad key (the game reads the stick through SDL events, unchanged)
run stick_off_in_match 1280x720 "--state match_single $vp" "wait 4,expect_stick off,vaxis lx 0.9 6,expect_key dpadright up,wait 6,expect_no_action navigate"
run stick_on_in_menu 1280x720 "--state match_menu $vp" "wait 4,expect_stick on"
run stick_on_android 360x800 "--platform android --state home $vp" "wait 4,expect_stick on"
# the Switch's and the PS4's hosts feed the keys themselves: the backend's switch stays off there
run stick_off_switch 1280x720 "--platform switch --state home $vp" "wait 4,expect_stick off"

if [ "$fail" -ne 0 ]; then
  echo "check_andkb: FAILED ($runs cases)" >&2
  exit 1
fi
echo "check_andkb: $runs cases OK"
