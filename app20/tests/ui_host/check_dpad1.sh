#!/usr/bin/env bash
# check_dpad1.sh UI_HOST -- [DPAD-1] controller navigation: the owner's natural-navigation rule (16 Nov 2026: left / right go from panel to
# panel directly, the opposite key comes back where you were) and one case for each of the 16 findings of DPAD-0 (docs/v35/DPAD-0.md,
# D-01 .. D-16), plus the owner's PAD-NIN layout (17 Nov: the right face button confirms, the bottom one goes back, on every pad type)
# and the other entries of the DPAD-1 acceptance (Q-1 hidden cursor, Q-2 stick, REV-CILAUI-2). Run by check_states.sh (CTest "ui_host_states";
# a script, not CTest entries). The finding cases use the plain d-pad verbs only: against the 3.5 base (v35/int 343017f) every one of them
# FAILS (the report lists which); the PAD-NIN cases need the new --virtual-pad / vbtn verbs.
# "expect_focus NAME" is the item with the nav focus ("fps/seg1" = cell 1 of the row "fps"); each press waits 4 frames, "wait 3" lets the
# focus (set one frame after the key) settle.
set -euo pipefail
host=${1:?usage: check_dpad1.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
runs=0
run() {   # name | size | ui_host args | pad script | optional regexp the output must match
  local name=$1 size=$2 args=$3 script=$4 want=${5:--} out
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_dpad1: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ] && ! grep -Eq "$want" <<< "$out"; then
    echo "check_dpad1: FAIL $name ($size $args): output lacks /$want/" >&2
    fail=1
  fi
}

# ── the rule itself: sideways between panels from any row, the opposite key comes back ──
for sz in 1280x720 1920x1080; do
  run lr_lan_$sz "$sz" "--state lan" "wait 4,expect_focus join_0,left,wait 3,expect_focus create_lan,right,wait 3,expect_focus join_0"
  run lr_internet_$sz "$sz" "--state internet" "wait 4,expect_focus join_0,left,wait 3,expect_focus create_inet,right,wait 3,expect_focus join_0"        # D-04
done
run lr_settings_name_row 1280x720 "--state settings" "wait 4,down,wait 3,expect_focus name,right,wait 3,expect_focus fps/seg0,left,wait 3,expect_focus name"
# a long walk comes back along the same way, key by key (the return stack): Settings from "Geri" down the middle column and back
run back_along_the_way 1280x720 "--state settings" "wait 4,right,right,down,down,down,down,wait 3,right,left,up,up,up,up,wait 3,expect_focus fullscreen/seg1,left,wait 3,expect_focus fullscreen/seg0,left,wait 3,expect_focus back"
# D-13: the opposite key comes back (Ana ekran: the pill above the third card, and down again is the card)
run d13_home_return 1280x720 "--state home" "wait 4,right x2,wait 3,expect_focus home_card2,up,wait 3,expect_focus top_settings,down,wait 3,expect_focus home_card2,left,wait 3,expect_focus home_card1,right,wait 3,expect_focus home_card2"
run d13_settings_return 1280x720 "--state settings" "wait 4,down,right,right,wait 3,expect_focus fps/seg1,down,wait 3,expect_focus display_filter/seg3,up,wait 3,expect_focus fps/seg1,left,wait 3,expect_focus fps/seg0,right,wait 3,expect_focus fps/seg1"
run d13_lan_return 1280x720 "--state lan" "wait 4,seek create_lan,wait 4,down,wait 4,expect_focus room_name_lan,up,wait 4,expect_focus create_lan,seek lcap_minus_lan,wait 4,right,wait 4,expect_focus lcap_plus_lan,left,wait 4,expect_focus lcap_minus_lan"
# D-16: the same key from the same item goes to the same place however the item was reached (here fps/seg1 from the left, from above)
run d16_route_a 1280x720 "--state settings" "wait 4,down,right,right,wait 3,expect_focus fps/seg1,down,wait 3,expect_focus display_filter/seg3"
# ... and the case the base failed: Right from the second microphone row went to the key button from one history and stayed from another
run d16_voice_direct 1280x720 "--state voice_board_v2" "wait 4,seek voice_mic_1,wait 3,right,wait 4,expect_focus voice_key" 'seek\] voice_mic_1 ok'
run d16_voice_after_a_long_walk 1280x720 "--state voice_board_v2" "wait 4,seek voice_agc,wait 3,seek voice_mic_1,wait 3,right,wait 4,expect_focus voice_key" 'seek\] voice_mic_1 ok'
run d16_route_b 1280x720 "--state settings" "wait 4,right,right,down,wait 3,expect_focus fps/seg1,down,wait 3,expect_focus display_filter/seg3"

# a text field being edited (a tap on it) keeps left / right for the cursor; up leaves it, down comes back
run field_edit_keeps_left_right 1280x720 "--state settings" "wait 4,tap 232 267,wait 4,expect_focus name,left,wait 3,right,wait 3,expect_focus name,up,wait 4,expect_focus back,down,wait 4,expect_focus name"

# ── the 16 findings ──
# D-01: a room with nobody else (and "AÇILIYOR…") opens with a visible focus; a room whose start button works still starts on it
for st in room_host_alone room_starting; do
  for sz in 1280x720 800x600; do run d01_${st}_$sz "$sz" "--state $st" "wait 4,expect_cursor visible,expect_focus chat_send"; done
done
run d01_room_rehome 1280x720 "--state room_rehome" "wait 4,expect_cursor visible,expect_focus chat_send"
run d01_room_rehome_me 1280x720 "--state room_rehome_me" "wait 4,expect_cursor visible,expect_focus chat_send"
run d01_start_button_keeps_it 1280x720 "--state room" "wait 4,expect_cursor visible,expect_focus room_go"
# D-02: the Y and SELECT binding buttons of Kontroller are reachable (desktop and Switch layout)
for pl in "" "--platform switch"; do
  run d02_y_select "1280x720" "--state controls $pl" "wait 4,down x6,wait 3,expect_focus ctrl_p7,right,wait 3,expect_focus bind_1_Y_1,right,wait 3,expect_focus bind_1_SELECT_1,left,wait 3,expect_focus bind_1_Y_1"
done
# D-03 / CILA2UI-2: right from a player row leaves the list, left comes back (1280x720, 1920x1080: the movement row; 800x600: the pad button)
run d03_controls_1280 1280x720 "--state controls" "wait 4,expect_focus ctrl_p1,right,wait 3,expect_focus move/seg0,left,wait 3,expect_focus ctrl_p1"
run d03_controls_1920 1920x1080 "--state controls" "wait 4,expect_focus ctrl_p1,right,wait 3,expect_focus move/seg0,left,wait 3,expect_focus ctrl_p1"
run d03_controls_800 800x600 "--state controls" "wait 4,expect_focus ctrl_p1,right,wait 3,expect_focus ctrl_other,left,wait 3,expect_focus ctrl_p1"
# D-05: the narrow LAN window: "Oda Kur", the room name and both latency buttons are reachable
run d05_lan_800 800x600 "--state lan" "wait 4,left,wait 3,expect_focus create_lan,down,wait 3,expect_focus room_name_lan,down,wait 3,expect_focus private_lan,down,wait 3,expect_focus lcap_minus_lan,right,wait 3,expect_focus lcap_plus_lan"   # [3.5 SEC-8] the "Özel oda" toggle is one more stop between the room name and the stepper
# D-06: the narrow room: the chat field and its send button are reachable
run d06_room_800 800x600 "--state room" "wait 4,right,wait 3,expect_focus chat,right,wait 3,expect_focus chat_send"
# D-07: Parti Modu: right from the last player's x is the join card, left comes back
run d07_party 1280x720 "--state party" "wait 4,up,wait 3,expect_focus party_join,left,wait 3,expect_focus party_name2,down,wait 3,expect_focus party_rm2,up,wait 3,expect_focus party_name2,right,wait 3,expect_focus party_join"   # [3.5 YEREL-AD] the guest card has a pencil in its top-right corner: left from the join card reaches it first
# D-08: Gelişmiş: left / right between the two columns on the rows that were dead
run d08_advanced 1280x720 "--state advanced" "wait 4,down,right,down,right,wait 3,expect_focus inet_test,right,wait 3,expect_focus logs,left,wait 3,expect_focus inet_test"   # [3.6 A-ODA-EKRAN] H-099: the desktop has no "Doku yumuşatma" row any more, the column starts one row higher: the nearest item to the right of inet_test is "logs" (was cb_auto)
# D-09: the push-to-talk key button is reached from the first microphone row
run d09_voice_key 1280x720 "--state voice_board_v2" "wait 4,seek voice_mic_0,wait 3,right,wait 3,expect_focus voice_key,left,wait 3,expect_focus voice_mic_0" 'seek\] voice_mic_0 ok'
# D-10: the About text is a pad stop (it scrolls with up / down); at 800x600 too
# [3.7 V-LISANS] Hakkında has two tabs now (Uygulama, Lisanslar): down from "Kapat" is the tab strip, then the text
for sz in 1280x720 800x600; do
  run d10_about_$sz $sz "--state about_octoblast" "wait 4,expect_focus about_close,down,wait 3,expect_focus about_tabs/seg1,down,wait 3,expect_focus about_text,up,wait 3,expect_focus about_tabs/seg1"
  # the licence list: every row is a stop; A opens the text on its "Geri", B or "Geri" comes back to the same row
  run d10_licences_$sz $sz "--state about_licences" "wait 4,down x2,wait 3,expect_focus about_c_octoblast,down x5,wait 3,expect_focus about_c_teakra,a,wait 4,expect_focus about_back,b,wait 6,expect_focus about_c_teakra,down,wait 3,expect_focus about_c_fatfs,a,wait 4,expect_focus about_back,a,wait 6,expect_focus about_c_fatfs"
  # [E-FREEBIOS-YAZI] ruling 286: a licence text is reached by pad and scrolls (down stays on it)
  run d10_about_freebios_$sz $sz "--state about_freebios" "wait 4,expect_focus about_back,down,wait 3,expect_focus about_text,up,wait 3,expect_focus about_back"
  run d10_about_rust_$sz $sz "--state about_rust" "wait 4,down,wait 3,expect_focus about_text,down x12,wait 3,expect_focus about_text,up x2,wait 3,expect_focus about_text"
done
# D-11 / REV-CILAUI-1: up from "Kontrolcüleri ve tuşları ayarla" is "Geri" (and down comes back); at 800x600 the second Ses seti choice is reachable
run d11_settings_up_is_back 1280x720 "--state settings" "wait 4,seek to_controls,wait 3,up,wait 3,expect_focus back,down,wait 3,expect_focus to_controls"
run d11_ses_seti_2_800 800x600 "--state settings" "wait 4,down,right,down,down,down,down,down,down,wait 3,expect_focus menu_sounds/seg0,down,wait 3,expect_focus menu_sound_set/seg0,right,wait 3,expect_focus menu_sound_set/seg1"
# D-12: the BIOS notice on the LAN list: Katıl / Tekrar kontrol et by left / right, up comes back to the header
run d12_bios_notice 1280x720 "--state lan_bios_missing" "wait 4,expect_focus fix,right,wait 3,expect_focus recheck,left,wait 3,expect_focus fix,up,wait 3,expect_focus back,down,wait 3,expect_focus fix"
# D-14: a room that cannot be joined ("Dolu", "Oyun sürüyor", "Farklı sürüm") is not a pad stop: down from the open room stays on it
run d14_blocked_rows 1280x720 "--state lan" "wait 4,expect_focus join_0,down x4,wait 3,expect_focus join_0,a,wait 3,expect_action join_room"
run d14_blocked_rows_internet 1280x720 "--state internet" "wait 4,expect_focus join_0,down x4,wait 3,expect_focus join_0"
# D-15: B on a card standing on the list closes the card and stays on the list
run d15_lan_card_full 1280x720 "--state lan_switch_ldn_card_full" "wait 4,b,wait 4,expect_action problem_dismiss,expect lan"
run d15_lan_card_mitm 1280x720 "--state lan_switch_ldn_card_mitm" "wait 4,b,wait 4,expect_action problem_dismiss,expect lan"

# ── Q-1: a touch hides the cursor, the first A shows it again (and does nothing else); more boards and cards than check_cila_ui.sh ──
for st in room room_host_alone about_octoblast lan_switch_ldn_card_full match_menu home_problem; do
  run q1_$st 1280x720 "--state $st" "wait 4,tap 640 8,wait 3,expect_cursor hidden,hold a 6,wait 4,expect_cursor visible,expect_no_action leave_room,expect_no_action quit,expect_no_action start_match"
done
# ── Q-2: the left stick crosses panels like the d-pad (Switch mapping, ui/stick_nav.h) ──
run q2_stick_cross_lan 1280x720 "--platform switch --state lan_switch" "wait 4,stick left 8,wait 3,expect_focus create_lan,stick right 8,wait 3,expect_focus join_0"

# ── AND-FIX1-LAND: a finger on the phone's Ayarlar volume slider: sideways moves it, up / down scrolls the board and leaves the volume alone ──
run land_settings_vdrag_keeps_volume 360x800 "--platform android --state settings" "wait 4,drag_item volume 0 -120,wait 4,expect_no_action set_volume"
run land_settings_hdrag_sets_volume 360x800 "--platform android --state settings" "wait 4,drag_item volume 60 0,wait 4,expect_action set_volume"

# ── PAD-NIN: the right face button confirms, the bottom one goes back, on every pad type (a virtual SDL controller read by ImGui's own SDL2
#    backend; --virtual-pad switches the host's face swap on). south = SDL A, east = SDL B. ──
for t in xbox ps nintendo; do
  run padnin_confirm_back_$t 1280x720 "--virtual-pad $t --state home" "wait 4,expect_focus home_card0,vbtn east 4,wait 3,expect party,vbtn south 4,wait 3,expect home,vbtn right 3,wait 3,expect_focus home_card1,vbtn east 4,wait 3,expect lan,vbtn south 4,wait 3,expect home"
  # south on Ana ekran asks to quit (B / back), east then answers the card's Vazgeç; neither quits
  run padnin_quit_card_$t 1280x720 "--virtual-pad $t --state home" "wait 4,vbtn south 4,wait 3,expect_no_action quit,vbtn east 4,wait 3,expect_no_action quit,expect_focus home_card0"
  # a held confirm is one press (the face swap keeps the key records of the SDL2 backend straight: no stuck key, no second activation)
  run padnin_hold_$t 1280x720 "--virtual-pad $t --state lan" "wait 4,vbtn east 20,wait 6,expect_action join_room,vbtn south 3,wait 4"
done
# without the face swap (every other host: the Switch feeds ImGui by position, the PS4 keeps Cross; the harness's own a / b) a = confirm, b = back
run padnin_swap_off 1280x720 "--state home" "wait 4,a,wait 3,expect party,b,wait 3,expect home"

if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_dpad1: OK ($runs cases)"
