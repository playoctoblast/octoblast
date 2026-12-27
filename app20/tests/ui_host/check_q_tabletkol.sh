#!/usr/bin/env bash
# check_q_tabletkol.sh UI_HOST [PICTURES_DIR] -- [3.7 Q-TABLETKOL] ruling 450: the Parti board of a tablet (iPad and Android, upright and sideways, TR and
# EN) says who plays P1 and what the add card does, whole words, nothing outside the window; a tap on the card asks for the player; where nobody can
# be added there is no card. A phone's board has none of it. Run by check_states.sh.
set -euo pipefail
host=${1:?usage: check_q_tabletkol.sh path/to/ui_host [pictures]}
pics=${2:-}
export SDL_VIDEODRIVER=dummy
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
run() {   # name | platform | size | lang | input json | party json | script
  local out shot=""
  n=$((n + 1))
  printf '{"base": "party", "platform": {"preset": "%s", "can_local_play": true, "online_party": true}, "input": {%s}, "party": {%s}}' "$2" "$5" "$6" > "$tmp/s.json"
  [ -z "$pics" ] || shot=",shot $pics/$1_$2_$3_$4.png"
  if ! out=$("$host" --headless --quiet --lang "$4" --state "$tmp/s.json" --size "$3" --time 2 --pad "wait 4,$7,expect_fit$shot" 2>&1); then
    echo "check_q_tabletkol: FAIL $1 ($2 $3 $4): $(echo "$out" | grep -v '^\[' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
P2='{"joined": true, "name": "Oyuncu 2", "device": "pad", "pad_number": %d, "device_name": "%s"}'
one='"count": 1, "join": 1, "slots": [{"joined": true, "name": "Deniz", "device": "keyboard_and_pad", "pad_number": 1}, {"joined": false}, {"joined": false}, {"joined": false}, {"joined": false}, {"joined": false}, {"joined": false}, {"joined": false}]'
none=$(echo "$one" | sed 's/"join": 1/"join": 2/')
wait=$(echo "$one" | sed 's/"join": 1/"join": 0/')
two() { local g; g=$(printf "$P2" "$2" "$3"); echo "$one" | sed "s/\"count\": 1, \"join\": 1/\"count\": 2, \"join\": $1/;s/{\"joined\": false}/$g/"; }
for plat in ios android; do
  for size in 820x1180 1180x820 800x1280 1280x800; do
    for lang in tr en; do
      if [ "$lang" = tr ]; then
        card="Dokunmatikle oyna" sub="Sen P1, kontrolcü P" press="Bir tuşa bas" l1="İlk kontrolcü P1'i oynatır, sonrakiler bir tuşa basınca katılır." lpad="1. kontrolcü P1'i oynatır."
        ltouch="Dokunmatik tuşlar P1'i oynatır. Her kontrolcü yeni bir oyuncu olarak katılır." touch="Dokunmatik" pad1="1. kontrolcü"
      else
        card="Play by touch" sub="You are P1, the pad is P" press="Press a button" l1="The first pad plays P1, the next ones join with a button press." lpad="The 1st pad plays P1."
        ltouch="The touch buttons play P1. Each pad joins as a new player." touch="Touch" pad1="1st pad"
      fi
      # the script's commas part its steps: a text is asked for up to its comma
      run 0_no_pad "$plat" "$size" "$lang" '"pads_connected": 0' "$none" "expect_drawn_text $touch,expect_no_drawn_text $press,expect_no_drawn_text $card"
      run 1_one_pad "$plat" "$size" "$lang" '"pads_connected": 1' "$one" "expect_drawn_text $pad1,expect_drawn_text $card,expect_drawn_text ${sub%%,*},expect_drawn_text ${l1%%,*},expect_no_drawn_text $press"
      run 1_one_pad_tap "$plat" "$size" "$lang" '"pads_connected": 1' "$one" "tap_item party_join,wait 3,expect_action party_add"
      # [3.7 Q-TELEFON2] REV-TK-3: that card is a finger's. The controller walks over the whole board and never reaches it
      sweep=""
      for d in right right right right down down up up left left left left down right down right up right down left; do sweep="$sweep,$d,wait 2,expect_not_focus party_join"; done
      run 1_one_pad_walk "$plat" "$size" "$lang" '"pads_connected": 1' "$one" "${sweep#,},expect_no_action party_add"
      run 1_one_pad_press "$plat" "$size" "$lang" '"pads_connected": 1' "$one" "drag_item party_join 0 400,wait 4,a,wait 3,expect_no_action party_add"   # a finger that slid off it leaves no focus there
      run 2_touch_pad "$plat" "$size" "$lang" '"pads_connected": 1, "touch_p1": true' "$(two 2 1 'Razer Kishi')" "expect_drawn_text $touch,expect_drawn_text $ltouch,expect_no_drawn_text $card,expect_no_drawn_text $press"
      run 3_two_pads "$plat" "$size" "$lang" '"pads_connected": 2' "$(two 1 2 DualSense)" "expect_drawn_text $pad1,expect_drawn_text $lpad,expect_drawn_text $card"
      run 4_waiting_pad_walk "$plat" "$size" "$lang" '"pads_connected": 2' "$wait" "seek party_join,expect_focus party_join,a,wait 3,expect_action party_add"
      run 4_waiting_pad "$plat" "$size" "$lang" '"pads_connected": 2' "$wait" "expect_drawn_text $press,expect_no_drawn_text $card"
    done
  done
  run phone "$plat" 390x844 tr '"pads_connected": 1' "$one" "expect_drawn_text 1. kontrolcü,expect_no_drawn_text Dokunmatikle oyna,expect_no_drawn_text Bir tuşa bas,expect_no_drawn_text İlk kontrolcü"
done
[ "$fail" = 0 ] && echo "check_q_tabletkol: OK ($n cases)" || exit 1
