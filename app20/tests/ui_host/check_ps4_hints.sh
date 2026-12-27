#!/usr/bin/env bash
# check_ps4_hints.sh UI_HOST -- [3.5 PS4-12] the PS4's screens name the PlayStation buttons and show no keyboard, mouse, Xbox or Switch
# words. Every tests/ui_host/states/ps4_*.json (platform preset "ps4") is drawn in three window shapes and checked for words that
# belong to other devices; the screens that carry a hint are checked for the hint (the symbols are drawn as shapes by paint_hint,
# so the text before / after them is what the frame's text list holds). Run by check_states.sh (CTest "ui_host_states").
set -euo pipefail
host=${1:?usage: check_ps4_hints.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
dir="$(cd "$(dirname "$0")" && pwd)/states"
fail=0
n=0
run() {   # name | size | state | pad script
  local name=$1 size=$2 state=$3 script=$4 out
  n=$((n + 1))
  if ! out=$("$host" --headless --quiet --state "$state" --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_ps4_hints: FAIL $name ($size $state): $(echo "$out" | grep -v '^\[' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
for f in "$dir"/ps4_*.json; do
  st=$(basename "$f" .json)
  for sz in 1920x1080 1280x720 960x720; do
    # words of other devices (the PS4 has no keyboard, mouse or touch screen; Xbox / Switch button names are not its own; the pad's
    # product name "Xbox Wireless Controller" in the fixtures is data, not a hint)
    run nowords "$sz" "$st" "wait 4,expect_no_drawn_text Tab:,expect_no_drawn_text Esc,expect_no_drawn_text Klavye,expect_no_drawn_text Keyboard,expect_no_drawn_text Fare,expect_no_drawn_text mouse,expect_no_drawn_text / PS,expect_no_drawn_text ZL,expect_no_drawn_text ZR,expect_no_drawn_text Tam ekran"
  done
done
for sz in 1920x1080 1280x720; do
  run menu_back "$sz" ps4_match_menu "wait 4,expect_drawn_text : devam"
  run menu_pill "$sz" ps4_match "wait 4,expect_drawn_text basılı tut: menü,expect_no_drawn_text Tab:"
  run controls_chips "$sz" ps4_controls "wait 4,expect_drawn_text L1,expect_drawn_text R1,expect_drawn_text OPTIONS,expect_drawn_text R2,expect_no_drawn_text / PS"
  run party_online "$sz" ps4_party_online_on "wait 4,expect_drawn_text Odaya katıl"
  run bahis_hint "$sz" ps4_match_bahis_open_pad "wait 4,expect_drawn_text ile onayla,expect_no_drawn_text A ile,expect_no_drawn_text Tıkla"
done
# [E-FREEBIOS-YAZI] the one-row Kurulum has no BIOS path any more (E-FREEBIOS merge): the old bios9 line is now "not drawn"
# [3.5 PS4-KURULUMYOL] Kurulum says the PS4's truth (FTP, /data/octoblast/ paths, no SD card, no Switch); the Switch's board keeps its words
for sz in 1920x1080 1280x720 960x720; do
  run setup_ps4 "$sz" ps4_setup_missing "wait 4,expect_drawn_text FTP ile PS4'e kopyala,expect_drawn_text /data/octoblast/blt2.nds,expect_no_drawn_text bios9,expect_drawn_text PS4'te bu adla bu yolda olmal,expect_no_drawn_text SD kart,expect_no_drawn_text Switch,expect_no_drawn_text /switch/"
  run setup_ps4_en "$sz" ps4_setup_missing_en "wait 4,expect_drawn_text over FTP,expect_drawn_text on the PS4 under this name,expect_no_drawn_text SD card,expect_no_drawn_text Switch"
  run setup_ps4_ready "$sz" ps4_setup_ready "wait 4,expect_drawn_text FTP ile PS4'e,expect_no_drawn_text SD kart,expect_no_drawn_text Switch"
  run setup_switch_kept "$sz" setup_switch_missing "wait 4,expect_drawn_text SD karta koy,expect_drawn_text SD kartta bu adla,expect_no_drawn_text FTP"
done
# [3.7 Y-MOBIL] H-409: the PS4 hosts device rooms (can_host_lan), so «LAN sunucusunu kapat» is there now; the fullscreen row is not
run advanced_rows 1920x1080 ps4_advanced "wait 4,expect_drawn_text LAN sunucusunu kapat,expect_no_drawn_text çözünürlüğü"
[ "$fail" = 0 ] && echo "check_ps4_hints: OK ($n runs)" || exit 1
