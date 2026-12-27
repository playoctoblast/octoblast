#!/usr/bin/env bash
# check_ses_tab.sh UI_HOST -- [3.5 SES-TAB] ruling 256: the in-game Tab menu's "Müzik" / "Efektler" sliders (the settings board's two values).
# Run by check_states.sh. Every window shape and platform of the match menu: the rows are drawn (TR and EN), the pad walks
# Ses -> Müzik -> Efektler (left / right step 5 % and emit set_music_volume / set_effects_volume at once), no step past the ends, a tap or a
# sideways finger drag sets the value, a vertical finger drag scrolls the phone's list and does not; the longest menus (the owner's:
# kick + close + quit rows) keep every row inside a 1280x720 window.
set -euo pipefail
host=${1:?usage: check_ses_tab.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
runs=0
bad() { echo "check_ses_tab: FAIL $*" >&2; fail=1; }
pad() {   # NAME SIZE ARGS SCRIPT
  local name=$1 size=$2 args=$3 script=$4 o
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[' | tail -2 | tr '\n' ' ')"
  fi
}
walk="wait 4,seek m_sound,wait 3,down,wait 3,expect_focus m_music,left,wait 3,expect_action set_music_volume=95,right,wait 3,expect_action set_music_volume=100,down,wait 3,expect_focus m_effects,left,wait 3,expect_action set_effects_volume=95,up,wait 3,expect_focus m_music,up,wait 3,expect_focus m_sound,down,down,wait 3,expect_focus m_effects"
for sz in 1920x1080 1280x800 1280x720 1024x768 960x720; do
  pad "walk_$sz" "$sz" "--state match_menu" "$walk"
  pad "walk_owner_$sz" "$sz" "--state match_menu_owner" "$walk"
done
pad walk_switch 1280x720 "--platform switch --state match_menu_switch" "$walk"
pad walk_ps4 1920x1080 "--state ps4_match_menu" "$walk,expect_drawn_text : devam,expect_no_drawn_text Tab:"
pad walk_android 412x915 "--platform android --state match_menu" "$walk"
pad walk_ios 393x852 "--platform ios --state match_menu" "$walk"
# the rows' words, both languages, sound on and off
for sz in 1920x1080 1280x720; do
  pad words_tr "$sz" "--state match_menu" "wait 4,expect_drawn_text Müzik,expect_drawn_text Efektler"
  pad words_en "$sz" "--lang en --state match_menu" "wait 4,expect_drawn_text Music,expect_drawn_text Effects"
  pad words_off_en "$sz" "--state match_menu_sound_off_en" "wait 4,expect_drawn_text Music,expect_drawn_text Effects"
done
pad words_phone 360x800 "--platform android --state match_menu" "wait 4,expect_drawn_text Müzik,expect_drawn_text Efektler"
pad words_phone_land 800x360 "--platform android --state match_menu" "wait 4,expect_drawn_text Müzik"
# no step past the ends
pad end_100 1280x720 "--state match_menu" "wait 4,seek m_music,wait 3,right,wait 3,expect_no_action set_music_volume"
# touch: a sideways drag sets (phone), a vertical one scrolls and does not, a tap sets where the finger lay (desktop / Switch window too)
pad touch_hdrag 360x800 "--platform android --state match_menu" "wait 4,drag_item m_music -60 0,wait 4,expect_action set_music_volume"
pad touch_hdrag_fx 412x915 "--platform android --state match_menu" "wait 4,drag_item m_effects -60 0,wait 4,expect_action set_effects_volume"
pad touch_vdrag 360x800 "--platform android --state match_menu" "wait 4,drag_item m_effects 0 -120,wait 4,expect_no_action set_effects_volume,expect_no_action set_music_volume"
pad touch_land 800x360 "--platform android --state match_menu" "wait 4,seek m_effects,wait 4,drag_item m_effects -60 0,wait 4,expect_action set_effects_volume"
pad touch_ios 393x852 "--platform ios --state match_menu" "wait 4,drag_item m_music -60 0,wait 4,expect_action set_music_volume"
pad tap_desktop 1280x720 "--state match_menu" "wait 4,tap_item m_music,wait 4,expect_action set_music_volume"
pad tap_switch 1280x720 "--platform switch --state match_menu_switch" "wait 4,tap_item m_effects,wait 4,expect_action set_effects_volume"
# the mouse: a click on the bar of a row only sets it (the row's own click is the bar's)
pad click_music 1280x720 "--state match_menu" "wait 4,tap_item m_music,wait 4,expect_no_action set_sound"
if [ "$fail" -ne 0 ]; then
  echo "check_ses_tab: FAIL ($runs runs)" >&2
  exit 1
fi
echo "check_ses_tab: OK ($runs runs: pad walk on desktop, Switch, PS4, Android, iOS; touch; words)"
