#!/usr/bin/env bash
# check_cila_ui.sh UI_HOST -- [W5-CILAUI] the UI polish round 1 by pad, at 1280x720 (the Switch screen). Run by check_states.sh
# (CTest "ui_host_states"; a script, not CTest entries, so app20/CMakeLists.txt, which is part of the network identity, stays
# byte-identical).
#   SET-NAME-NAV  Ayarlar: the D-pad reaches every control in a natural order (ImGui's own scoring could not leave "Geri" for the
#                 name field, nor go left from the Ekran column)
#   Q-1           a touch on empty space hides ImGui's nav cursor; the first A shows it again (it used to do nothing)
#   Q-2           the left stick moves the focus like the D-pad (dead zone 0.55, one direction, ImGui's key repeat) and a slider
#                 still takes one step per push
#   SFX-OVERFLOW  Ses panel fits (the layout check is in the screenshots; here: the last row is reachable and on screen)
# Every case runs a pad script; "expect_focus NAME" names the item that holds the nav focus ("fps/seg1" = cell 1 of the row "fps").
set -euo pipefail
host=${1:?usage: check_cila_ui.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy

fail=0
run() {   # name | ui_host args | pad script | optional regexp the output must match
  local name=$1 args=$2 script=$3 want=${4:--} out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size 1280x720 --time 2 --pad "$script" 2>&1); then
    echo "check_cila_ui: FAIL $name: $(echo "$out" | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ] && ! grep -Eq "$want" <<< "$out"; then
    echo "check_cila_ui: FAIL $name: output lacks /$want/: $(echo "$out" | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}

sw="--platform switch --state settings"        # the TEST channel's Switch Ayarlar (Ses seti row, no Tam ekran row)
dt="--state settings"                          # the desktop's (Tam ekran row)
live="--state settings_live"                   # the live channel's desktop Ayarlar

# SET-NAME-NAV 1: column 0 top to bottom and back ("Geri", name, Dil, Oyunları kaydet, [3.5 SONAN-35] Son An); the bottom stays
# [DPAD-1] natural navigation (ui/widgets.cpp nav_frame_end): the same walks, now by position for every board (the owner's rule: left /
# right cross from panel to panel directly, the opposite key comes back to where you were)
run name_col0_down "$sw" "wait 3,expect_focus back,down,expect_focus name,down,expect_focus lang/seg0,down,expect_focus replay_record/seg0,down,expect_focus son_an/seg0,down,expect_focus son_an/seg0,up,expect_focus replay_record/seg0,up,expect_focus lang/seg0,up,expect_focus name,up,expect_focus back,up,expect_focus back"
# 2: along the Dil row and the recording row (down from "English" enters the row on the cell under it), then over to the Ses column: the row
# beside it ([3.5 SES-AYRI-1] the Efektler slider since the Ses panel took its two rows; it was Menü sesleri)
run name_rows "$sw" "wait 3,down,down,right,expect_focus lang/seg1,down,expect_focus replay_record/seg1,left,expect_focus replay_record/seg0,right,expect_focus replay_record/seg1,right,expect_focus effects_volume"
# 3: the name field and the Ekran column: right from the name field = the Ekran row beside it; left from that row's first cell = the name field
run name_right_left "$sw" "wait 3,down,expect_focus name,right,expect_focus display_filter/seg0,left,expect_focus name"
run dt_name_right_left "$dt" "wait 3,down,expect_focus name,right,expect_focus fps/seg0,left,expect_focus name"
# 4: the Ekran column down and up (Switch: Standart, then [3.5 SES-AYRI-1] the Ses switch, the Ses seviyesi, Müzik and Efektler sliders, Menü sesleri, Ses seti: the last stays); each up
# comes back along the way, up from the first cell is FPS sayacı, then "Geri"
run ekran_col_down "$sw" "wait 3,down,right,expect_focus display_filter/seg0,down,expect_focus sound/seg0,down,expect_focus volume,down,expect_focus music_volume,down,expect_focus effects_volume,down,expect_focus menu_sounds/seg0,down,expect_focus menu_sound_set/seg0,down,expect_focus menu_sound_set/seg0,up,up,up,up,up,up,expect_focus display_filter/seg0,up,expect_focus fps/seg0,up,expect_focus back,up,expect_focus back"
# 5: the third column and across: Kontrolcüler, [3.6 TURBO-AYAR] Turbo bomba, Gelişmiş, Uygulamayı kapat; left from "Uygulamayı kapat" = the Ses row beside it
# (the Kontroller panel grew by the Turbo bomba row: now Ses seti, [3.5 SES-AYRI-1] then up Menü sesleri, Efektler); up from there = Müzik, the volume
run col3 "$sw" "wait 3,down,right,up,right,right,expect_focus to_controls,down,expect_focus bomb_turbo/seg0,down,expect_focus to_adv,down,expect_focus quit_app,left,expect_focus menu_sound_set/seg2,up,expect_focus menu_sounds/seg1,up,expect_focus effects_volume,up,expect_focus music_volume,up,expect_focus volume,right,expect_focus volume"
# 6: the desktop: Tam ekran is the first row; the live channel has no Ses seti row (the last is Menü sesleri)
run dt_col2 "$dt" "wait 3,down,right,up,expect_focus fullscreen/seg0,down,expect_focus fps/seg0,down,expect_focus display_filter/seg2,up,up,up,expect_focus back"
run live_col2_end "$live" "wait 3,down,right,up,down,down,down,down,down,down,down,expect_focus menu_sounds/seg0,down,expect_focus menu_sounds/seg0"
# 7: the volume slider keeps left / right (one step of 5 each, never leaves); up leaves it (back to where it was entered from)
run slider_dpad "$sw" "wait 3,down,right,down,down,expect_focus volume,left,expect_action set_volume=95,left,expect_action set_volume=90,right,expect_action set_volume=95,expect_focus volume,up,expect_focus sound/seg0"

# Q-2: the left stick walks the focus like the D-pad; first push = one move, a held stick repeats (ImGui's key repeat)
run stick_moves "$sw" "wait 3,expect_focus back,stick down 8,wait 3,expect_focus name,stick down 8,wait 3,expect_focus lang/seg0,stick up 8,wait 3,expect_focus name"
# a held stick repeats: down the whole of column 0 (3 moves) in 40 frames, then stays at the bottom
run stick_repeat "$sw" "wait 3,expect_focus back,stick down 40,wait 3,expect_focus son_an/seg0"
# the dead zone: 0.5 of the throw moves nothing, 0.6 does
run stick_dead_zone "$sw" "wait 3,stick down 10 0.5,wait 3,expect_focus back,stick down 10 0.3,wait 3,expect_focus back,stick down 8 0.6,wait 3,expect_focus name"
# left / right on the stick work like the D-pad too (Ana ekran's cards)
run stick_home "--platform switch --state home_switch" "expect_focus home_card0,stick right 8,wait 3,expect_focus home_card1,stick left 8,wait 3,expect_focus home_card0"
# a slider takes one step per push of the stick (not a step for the stick and one for the D-pad key it also sends) and keeps the focus
run stick_slider "$sw" "wait 3,down,right,down,down,expect_focus volume,stick left 8,wait 3,expect_action set_volume=95,expect_no_action set_volume=90,stick right 8,wait 3,expect_action set_volume=100,expect_focus volume,stick up 8,wait 3,expect_focus sound/seg0"

# Q-1: a touch on empty space hides the nav cursor; the first A shows it again (and does nothing else), the next A acts
gap="tap 436 300,wait 3,expect_cursor hidden"
run q1_settings "$sw" "$gap,hold a 6,wait 4,expect_cursor visible,expect_no_action back,hold a 6,wait 4,expect_action back"
for st in home_switch lan_switch internet_switch party advanced controls replays; do
  run "q1_$st" "--platform switch --state $st" "tap 640 30,wait 3,expect_cursor hidden,hold a 6,wait 4,expect_cursor visible,expect_no_action navigate"
done
# the A of a match is the game's: the nav cursor stays hidden there (a pad A in Match is not a menu press)
run q1_match "--state match" "expect_cursor hidden,hold a 6,wait 4,expect_cursor hidden"
# the quit card keeps its own rule (W1-QUIT: A closes it like Vazgeç); check_quit_card.sh covers it in detail
run q1_quit_card "--platform switch --state quit_confirm_switch_menu" "expect match_menu,tap 640 330,wait 3,hold a 6,wait 6,expect_no_action quit,hold b 6,expect_action menu_close"

if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_cila_ui: OK"
