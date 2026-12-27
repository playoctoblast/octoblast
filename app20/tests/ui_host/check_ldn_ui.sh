#!/usr/bin/env bash
# check_ldn_ui.sh UI_HOST -- [v3.1 LDN-7] LAN'da Oyna's "Wi-Fi | Lokal oyun (yalnız Switch)" selector on the Switch by pad, at
# 1280x720 (docs/v31/w1_LDN7.md; the texts since LDN-7T, ruling 139: docs/v31/w1_LDN7T.md; "Kablosuz" / "wireless" in ids
# such as lan_wireless and can_wireless is the mode's code name). Run by check_states.sh (CTest "ui_host_states"; a script,
# not CTest entries, so app20/CMakeLists.txt, a room identity input, stays byte-identical). The state files set platform.can_wireless themselves
# (no --platform: its preset would clear the flag). ui_host's stand-in takes Navigate(Lan, 0/1) as the Switch host does
# (host/switch/ldn/ldn_ui.h; its logic is tested with the fake ldn:u in host/switch/tests/test_ldn.cpp, ldn_ui_*).
#   [DPAD-1] natural navigation: from the room list Left goes to the selector, the cards' close button is to the right of "Ayrıntı"; a room that cannot be joined is not a pad stop (D-14)
#   1 the selector by pad: Oda Kur -> up -> Wi-Fi -> right -> Lokal oyun -> A = Navigate(Lan, index 1); "Lokal Oyun Odası Kur"
#   2 back to Wi-Fi (index 0); 3 the selected cell does nothing; 4 joining an LDN room from the list; 5 a full room;
#   6 every Lokal oyun card closes by pad (its cross); 7 the desktop and a Switch without the flag draw no selector;
#   8 [LDN-7T] the owner's final screen texts are in the binary byte for byte, the replaced drafts are not
set -euo pipefail
host=${1:?usage: check_ldn_ui.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy

fail=0
n=0
# name | ui_host args | pad script | regexps (one per line) the output must each match ("-" = none)
run() {
  local name=$1 args=$2 script=$3 want=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless $args --size 1280x720 --pad "$script" 2>&1); then
    echo "check_ldn_ui: FAIL $name: $(echo "$out" | grep -v '^\[' | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ]; then
    local pat
    while IFS= read -r pat; do
      if ! grep -Eq "$pat" <<< "$out"; then
        echo "check_ldn_ui: FAIL $name: output lacks /$pat/" >&2
        fail=1
      fi
    done <<< "$want"
  fi
}

run selector_to_wireless "--state lan_switch_ldn_empty" \
  "expect lan,wait 3,expect_focus create_lan,up,wait 3,expect_focus lan_wifi,right,wait 3,expect_focus lan_wireless,a,wait 4,expect_action navigate=2,down,wait 3,expect_focus create_lan,a,wait 3,expect_action host_lan_room,expect room" \
  "\[action\] navigate text='' text2='' index=1 value=2"
run selector_to_wifi "--state lan_switch_ldn_wireless" \
  "expect lan,wait 3,expect_focus join_0,left,wait 3,expect_focus lan_wireless,left,wait 3,expect_focus lan_wifi,a,wait 4,expect_action navigate=2" \
  "\[action\] navigate text='' text2='' index=0 value=2"
run selected_cell_quiet "--state lan_switch_ldn_wireless" \
  "expect lan,wait 3,left,wait 3,expect_focus lan_wireless,a,wait 4,expect_no_action navigate,expect lan" -
run join_from_list "--state lan_switch_ldn_wireless" \
  "expect lan,wait 3,expect_focus join_0,a,wait 3,expect_action join_room,expect room" \
  "\[action\] join_room text='ODA-1' text2='169.254.10.1:26790'"
run full_room_blocked "--state lan_switch_ldn_wireless" \
  "expect lan,wait 3,expect_focus join_0,down,wait 3,expect_focus join_3,expect_no_action join_room,expect lan" -
for card in identity lost_host_closed lost_host_slept lost_signal_lost lost_this_console lost_other full join_failed \
            create_failed mitm; do
  run "card_$card" "--state lan_switch_ldn_card_$card" \
    "expect lan,wait 3,expect_focus detail,right,wait 3,expect_focus close,a,wait 3,expect_action problem_dismiss,expect lan" -
done
# [3.5 LDN-KART] the controller-limit card is three lines tall at 1280x720: its cross is not a D-pad stop from "Ayrıntı" then (the
# natural navigation finds the profile button first; [3.7 LK-N1] fixed: Right goes to the cross now, see the _cross cases below), B closes it
run card_controllers "--state lan_switch_ldn_card_controllers" \
  "expect lan,wait 3,expect_focus detail,b,wait 3,expect_action problem_dismiss,expect lan" -
run card_controllers_en "--state lan_switch_ldn_card_controllers_en" \
  "expect lan,wait 3,expect_focus detail,b,wait 3,expect_action problem_dismiss,expect lan" -
# [3.5 LDN-KART] the card that waits on Ana ekran after a local-play room ended: B closes it
# [3.7 LK-N1] the pad's Right from the last button of a tall card goes to its cross (nav_link in problem_card; Up stays D-12's header); A closes it
run card_controllers_cross "--state lan_switch_ldn_card_controllers" \
  "expect lan,wait 3,expect_focus detail,right,wait 3,expect_focus close,a,wait 3,expect_action problem_dismiss,expect lan" -
run card_controllers_en_cross "--state lan_switch_ldn_card_controllers_en" \
  "expect lan,wait 3,expect_focus detail,right,wait 3,expect_focus close,a,wait 3,expect_action problem_dismiss,expect lan" -
run card_home_lost "--state home_switch_ldn_card_lost_host_closed" \
  "expect home,b,wait 3,expect_action problem_dismiss" -
# [3.5 CILA-SWNET L7-6] the room board of a local-play room (and a Wi-Fi one on the same Switch) draws; the tag words are in the binary
for st in room_switch_ldn room_switch_ldn_en room_switch_wifi; do
  run "room_board_$st" "--state $st" "expect room,wait 3" -
done
# 7: no selector without the flag (the desktops; a "noldn" NRO): up from Oda Kur goes to "Ana menü" as before
run desktop_no_selector "--state lan_empty" \
  "expect lan,wait 3,expect_focus create_lan,up,wait 3,expect_focus back" -
run switch_no_flag "--state lan_switch_ldn_empty --platform switch" \
  "expect lan,wait 3,expect_focus create_lan,up,wait 3,expect_focus back" -

# [3.5 LDN-KART] the last six TEXTS lines are PROPOSED titles (the owner's approval is pending; docs/v35/LDN-KART.md)
# 8 [v3.1 LDN-7T] ruling 139: the owner's final screen texts (docs/release/ldn_metin_onay/final_metinler.json t01..t12, both
#   languages; ui/screens/lan.cpp and common.cpp draw them) are in this binary byte for byte, and the LDN-7 drafts they
#   replaced are not. t13 ("Wi-Fi'a dönülüyor…") comes from host/switch/ldn/ldn_ui.cpp (here from the state file; test_ldn
#   ldn_ui_selector_* sees it), the cards (t14..t29) are checked by key in test_ldn ldn_ui_ruling139_*; the screenshots of
#   docs/v31/w1_LDN7T.md show where each one is drawn and that it fits.
n=$((n + 1))
while IFS= read -r s; do
  [ -n "$s" ] || continue
  if ! LC_ALL=C grep -a -q -F -- "$s" "$host"; then
    echo "check_ldn_ui: FAIL texts: \"$s\" is not in $host" >&2
    fail=1
  fi
done <<'TEXTS'
Wi-Fi
Tüm platformlar
All platforms
Lokal oyun
Local play
(yalnız Switch)
(Switch only)
Yalnızca yakınınızdaki Switch konsollarına bağlanır.
Connects only to nearby Switch consoles.
Yakındaki Switch'lerin lokal oyun odaları kendiliğinden görünür.
Local play rooms of nearby Switches show up by themselves.
Yakındaki Switch'ler odanı bu listede görür ve tek tıkla katılır.
Switches nearby see your room in this list and join with one click.
Lokal Oyun Odası Kur
Create Local Play Room
Lokal Oyun
Local Play
Konsollar birbirine yakın olsun.
Keep the consoles close to each other.
Herkes Octoblast'ı ana menü simgesinden açmalı.
Everyone should start Octoblast from its HOME menu icon.
Diğer platformlarla da oynamak için Wi-Fi'ı seçin.
To play with other platforms, pick Wi-Fi.
Odayı kuran konsol ayrıldı
The console that created the room left
Bu konsol oyundan düştü
This console dropped from the game
Lokal oyun için çok fazla kablosuz kumanda var
Too many wireless controllers for local play
TEXTS
while IFS= read -r s; do
  [ -n "$s" ] || continue
  if LC_ALL=C grep -a -q -F -- "$s" "$host"; then
    echo "check_ldn_ui: FAIL texts: the replaced \"$s\" is still in $host" >&2
    fail=1
  fi
done <<'OLD'
Kablosuz Oda Kur
Create Wireless Room
Mac, PC, Switch
Bu modda internet kapanır
The internet goes off in this mode
kablosuz odaları
Wireless rooms of Switches
Mac ya da Windows'la oynamak
To play with a Mac or Windows
Kablosuz bağlantı koptu
Kablosuz kullanılamıyor
Local wireless
wireless room
wireless network
Kablosuz oda
kablosuz ağ
OLD

if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_ldn_ui: OK ($n cases)"
