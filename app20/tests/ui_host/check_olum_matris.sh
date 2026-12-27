#!/usr/bin/env bash
# check_olum_matris.sh UI_HOST -- [3.5 OLUM-MATRIS] (ruling 225, docs/v35/OLUM-MATRIS.md) "Kim kimi patlattı?" by touch / mouse, pad and keyboard:
#   * the button ("matris_btn") is there while the own bomber is dead, between rounds, once the round is decided, for a spectator and in a
#     replay; never while the own bomber is alive in a running round, never when no battle game is tracked;
#   * a tap / click on it opens the card as a page of the Tab menu (MenuOpen), B / Esc / Geri closes the card AND the menu (MenuClose);
#   * [KUCUK-2, ruling 239] the shortcut (L3 on a pad, the key K; the host takes it and hands the UI input.matris_shortcut) opens it the same way in
#     every kind of game (room, single, party, spectator, replay) while it is offered, and does nothing while the own bomber is alive or no game is
#     tracked; DS Select reaches only the game (it opens nothing any more); the button's name is "Patlatma skorları" / "Blast scores", its hint
#     "L3" on a pad, "K" on a keyboard / mouse, none for a finger (the Tab menu's hint where the player bound the shortcut away);
#   * a card still open when a new round starts closes by itself (a watcher or a replay keeps it);
#   * the Tab menu's row "m_matris" (keyboard Tab, pad) opens the card, Geri / B goes back to the menu (no MenuClose);
#   * a replay: the card over the replay, B closes it and does NOT leave the replay;
#   * what the card shows (test texts of ui/overlay/olum_matris.cpp): cells, row and column totals, the "diğer" row, the crown (a single leader),
#     "sen", the dropped mark, the round pill, the three awards (the dash without data), TR and EN.
# Desktop sizes and the Android phone sizes (portrait / landscape), 2, 4 and 8 players, long names. Run by check_states.sh (CTest
# "ui_host_states"). The app has one colour theme (ui/theme.h); both languages are checked.
set -euo pipefail
host=${1:?usage: check_olum_matris.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_olum_matris: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
absent() {   # name | size | ui_host args | item that must not be reachable
  local name=$1 size=$2 args=$3 item=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 4,seek $item" 2>&1 || true)
  if grep -q "seek\] $item ok" <<< "$out"; then
    echo "check_olum_matris: FAIL $name: $item is reachable" >&2
    fail=1
  fi
}
layout() {   # a layout check (every item >= 48 dp, nothing outside the frame) of a state on a phone window
  local st=$1 sz=$2 out
  n=$((n + 1))
  if ! out=$("$host" --quiet --headless --platform android --layout-check --frames 3 --shot "$st" "$sz" "$tmp/x.png" 2>&1 >/dev/null); then
    echo "check_olum_matris: FAIL layout $st $sz: $(echo "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}

# what the 8-player card says (seat 0 Ayşe = sen, dead; 5 Çağrı dropped; Mert leads with 5; Mert -> Gökçe 3 times; Şule 2 own bombs; Gökçe and
# Çağrı each once with no player cause)
facts="expect_bahis_text matris:card:8:other,expect_bahis_text matris:cell:1:3:3,expect_bahis_text matris:cell:2:2:2,expect_bahis_text matris:cell:0:1:2"
facts="$facts,expect_bahis_text matris:kills:1:5,expect_bahis_text matris:kills:2:1,expect_bahis_text matris:died:3:4,expect_bahis_text matris:died:2:4"
facts="$facts,expect_bahis_text matris:other:3:1,expect_bahis_text matris:other:5:1,expect_bahis_text matris:other:0:0,expect_bahis_text matris:crown:1"
facts="$facts,expect_no_bahis_text matris:crown:0,expect_bahis_text matris:you:0,expect_no_bahis_text matris:you:1,expect_bahis_text matris:gone:5:koptu"
facts="$facts,expect_bahis_text matris:award:0:1:-1:5:0,expect_bahis_text matris:award:1:1:3:3:0,expect_bahis_text matris:award:2:2:-1:2:0,expect_bahis_text matris:round:Tur 3"

for sz in 1280x720 960x720 800x600 1920x1080 1024x576; do
  # touch / mouse: the button opens the card over the Tab menu; B closes both
  run tap_$sz "$sz" "--state match_matris_dead" "wait 3,expect_bahis_text matris:chip:,tap_item matris_btn,wait 2,expect_action menu_open,wait 4,$facts,expect_focus matris_back,b,wait 2,expect_action menu_close"
  # the shortcut (L3 / the key) while dead: the card opens as a Tab-menu page; Esc closes both
  run shortcut_$sz "$sz" "--state match_matris_dead" "wait 3,matris,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:8,esc,wait 2,expect_action menu_close"
  # the Tab menu's row: Geri goes back to the menu, then B closes the menu
  run tabrow_$sz "$sz" "--state match_matris_dead" "wait 3,tab,wait 2,expect_action menu_open,wait 4,seek m_matris,wait 2,a,wait 4,expect_bahis_text matris:card:8,a,wait 4,expect_no_action menu_close,expect_focus m_resume,b,wait 2,expect_action menu_close"
done
# Select reaches only the game: with the old short Select a dead player's tap opened the card, now it opens nothing (any mix of keys)
run select_nothing 1280x720 "--state match_matris_dead" "wait 3,clock 1.0,ds 0 select 3,wait 3,expect_no_action menu_open,clock 1.0,dshold 0 select,wait 2,clock 1.0,dshold 0 none,wait 3,expect_no_action menu_open"
# alive in a running round: no button, no row, the shortcut is ignored (and so is Select)
run alive_nothing 1280x720 "--state match_matris_alive" "wait 3,expect_no_bahis_text matris:chip,matris,wait 3,expect_bahis_text matris:shortcut:ignored,expect_no_action menu_open,clock 1.0,ds 0 select 3,wait 3,expect_no_action menu_open"
run alive_nothing_phone 412x915 "--platform android --state match_matris_alive" "wait 3,matris,wait 3,expect_bahis_text matris:shortcut:ignored,expect_no_action menu_open"
run none_shortcut 1280x720 "--state match_matris_none" "wait 3,matris,wait 3,expect_bahis_text matris:shortcut:ignored,expect_no_action menu_open"
# the button's name and its hint per device (the label is the ruling-236 name; TR and EN)
run name_tr 1280x720 "--state match_matris_dead" "wait 3,expect_bahis_text matris:label:Patlatma skorları,expect_bahis_text matris:chip:L3"
run name_en 1280x720 "--lang en --state match_matris_dead" "wait 3,expect_bahis_text matris:label:Blast scores,expect_bahis_text matris:chip:L3"
run hint_key 1280x720 "--state match_matris_dead" "device keyboard,wait 3,expect_bahis_text matris:chip:K"
run hint_mouse 1280x720 "--state match_matris_dead" "device mouse,wait 3,expect_bahis_text matris:chip:K"
run hint_touch 1280x720 "--state match_matris_dead" "device touch,wait 3,expect_bahis_text matris:chip:,expect_no_bahis_text matris:chip:L3,expect_no_bahis_text matris:chip:K"
run hint_switch 1280x720 "--platform switch --state match_matris_dead" "wait 3,expect_bahis_text matris:chip:L3"
# a player who bound L3 / the key to a DS key or to push-to-talk: the shortcut is off on his device and the hint falls back to the Tab menu's
# [3.7 T-CILASON 3] KOL-3: a pad of an unknown make has no "−"; its longer hint has no room on the button and is left out there; the pill right under it says it
run hint_l3_bound 1280x720 "--state match_matris_dead_nopad" "wait 3,expect_drawn_text Menü tuşunu basılı tut: menü,expect_no_bahis_text matris:chip:L3,expect_fit,expect_apart"
run hint_l3_bound_switch 1280x720 "--platform switch --state match_matris_dead_nopad" "wait 3,expect_bahis_text matris:chip:− basılı tut,expect_no_bahis_text matris:chip:L3"
run hint_k_bound 1280x720 "--state match_matris_dead_nokey" "device keyboard,wait 3,expect_bahis_text matris:chip:Tab,expect_no_bahis_text matris:chip:K"
# the card closes by itself when a new round starts (the round key moves on; a dead-flagged player stays dead-flagged); a watcher keeps it
run autoclose 1280x720 "--state match_matris_dead" "wait 3,matris,wait 3,expect_action menu_open,wait 4,expect_bahis_text matris:card:8,round_next,wait 3,expect_bahis_text matris:autoclosed:1,expect_action menu_close"
run autoclose_menu_route 1280x720 "--state match_matris_dead" "wait 3,tab,wait 2,expect_action menu_open,wait 4,seek m_matris,wait 2,a,wait 4,expect_bahis_text matris:card:8,round_next,wait 3,expect_bahis_text matris:autoclosed:1,expect_no_action menu_close"
run autoclose_spect_keeps 1280x720 "--state match_matris_spect" "wait 3,matris,wait 3,expect_action menu_open,wait 4,expect_bahis_text matris:card:8,round_next,wait 3,expect_no_bahis_text matris:autoclosed,expect_bahis_text matris:card:8"
absent alive_btn 1280x720 "--state match_matris_alive" matris_btn
absent alive_row 1280x720 "--state match_matris_alive" m_matris
absent none_btn 1280x720 "--state match_matris_none" matris_btn
run none_text 1280x720 "--state match_matris_none" "wait 3,expect_no_bahis_text matris:chip"
# breaks: between rounds and once the round is decided, whoever is alive
for st in match_matris_break match_matris_decided; do
  run "$st" 1280x720 "--state $st" "wait 3,expect_bahis_text matris:chip:,tap_item matris_btn,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:8"
  run "${st}_shortcut" 1280x720 "--state $st" "wait 3,matris,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:8"
done
# the narrow strips (a 4:3 window too small for the panels) and the round button
run narrow_640 640x480 "--state match_matris_dead" "wait 3,expect_bahis_text matris:chip:round,tap_item matris_btn,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:8"
# a spectator: always while the game runs; a replay: the card over the replay, B closes it and the replay stays
run spect 1280x720 "--state match_matris_spect" "wait 3,expect_bahis_text matris:chip:,tap_item matris_btn,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:8"
run spect_shortcut 1280x720 "--state match_matris_spect" "wait 3,matris,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:8"
run replay_shortcut 1280x720 "--state match_matris_replay" "wait 3,matris,wait 4,expect_no_action menu_open,expect_bahis_text matris:card:8,b,wait 3,expect_no_action replay_exit,expect_no_bahis_text matris:card"
run replay 1280x720 "--state match_matris_replay" "wait 3,expect_bahis_text matris:chip:,tap_item matris_btn,wait 4,expect_no_action menu_open,expect_bahis_text matris:card:8,b,wait 3,expect_no_action replay_exit,expect_no_bahis_text matris:card"
run replay_exit_after 1280x720 "--state match_matris_replay" "wait 3,tap_item matris_btn,wait 4,b,wait 3,b,wait 2,expect_action replay_exit"
# single player against CPUs: the button and the row
run single_shortcut 1280x720 "--state match_matris_single" "wait 3,matris,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:4:other"
run party_shortcut 1280x720 "--state match_matris_party" "wait 3,matris,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:"
run single 1280x720 "--state match_matris_single" "wait 3,tap_item matris_btn,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:4:other,expect_bahis_text matris:name:1:CPU"
# 2 / 4 players, long names, nobody blown up yet, English
run p2 1280x720 "--state match_matris_2" "wait 3,tap_item matris_btn,wait 6,expect_bahis_text matris:card:2,expect_bahis_text matris:cell:1:0:2,expect_bahis_text matris:died:0:3"
run p4 1280x720 "--state match_matris_4" "wait 3,tap_item matris_btn,wait 6,expect_bahis_text matris:card:4,expect_bahis_text matris:crown:1,expect_bahis_text matris:cell:3:1:3"
run long8 1280x720 "--state match_matris_long_8" "wait 3,tap_item matris_btn,wait 6,expect_bahis_text matris:name:3:Gökçe-Nur Yıldırım,expect_bahis_text matris:name:6:Deniz Ali Yılmazoğlu"
run empty 1280x720 "--state match_matris_empty" "wait 3,tap_item matris_btn,wait 6,expect_bahis_text matris:award:0:none,expect_bahis_text matris:award:1:none,expect_bahis_text matris:award:2:none,expect_no_bahis_text matris:crown,expect_bahis_text matris:round:Tur 1"
run english 1280x720 "--lang en --state match_matris_dead" "wait 3,tap_item matris_btn,wait 6,expect_bahis_text matris:round:Round 3,expect_bahis_text matris:gone:5:dropped"
# platforms: the Switch's pad layout (the hint is "−"), the PS4-like pad-only 1920x1080
run switch 1280x720 "--platform switch --state match_matris_dead" "wait 3,expect_bahis_text matris:chip:"
# phones (Android): portrait strip / landscape strip, the round button is a 48 dp target; the card opens and B closes it
for sz in 412x915 915x412 360x800 800x360; do
  run phone_$sz "$sz" "--platform android --state match_matris_dead" "wait 3,expect_bahis_text matris:chip:round,tap_item matris_btn,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:8,expect_bahis_text matris:cell:1:3:3,esc,wait 2,expect_action menu_close"
  run phone_shortcut_$sz "$sz" "--platform android --state match_matris_dead" "wait 3,matris,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:8,esc,wait 2,expect_action menu_close"
  run phone_long_$sz "$sz" "--platform android --state match_matris_long_8" "wait 3,tap_item matris_btn,wait 6,expect_bahis_text matris:card:8"
  run phone_p2_$sz "$sz" "--platform android --state match_matris_2" "wait 3,tap_item matris_btn,wait 6,expect_bahis_text matris:card:2"
  layout match_matris_dead "$sz"
done
run phone_replay_412x915 412x915 "--platform android --state match_matris_replay" "wait 3,tap_item matris_btn,wait 4,expect_bahis_text matris:card:8,esc,wait 3,expect_no_action replay_exit"
# [3.5 UI-KUCUK] REV-OLM-A: the round-end break with Son An on (the default): the board is up (it replaced the players panel and the room panel on a
# wide window; a panel over the picture on a narrow one) and "Kim kimi?" is still there and opens the card. match_matris_break_okwait = the break +
# ok_wait.active; --sonan-sim 600 plays the stand-in battle whose clips make the board show ("[sonan] board shown" must be in the log).
sonan() {   # name | size | extra ui_host args
  local name=$1 size=$2 extra=${3:-} out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet --state match_matris_break_okwait --sonan-sim 600 --sonan-surv 2 --size "$size" $extra --time 2 \
      --pad "wait 700,expect_bahis_text matris:chip:,tap_item matris_btn,wait 2,expect_action menu_open,wait 4,expect_bahis_text matris:card:8,b,wait 2,expect_action menu_close" 2>&1); then
    echo "check_olum_matris: FAIL $name ($size $extra): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  elif ! grep -q "board shown: 8 clips" <<< "$out"; then
    echo "check_olum_matris: FAIL $name ($size $extra): Son An's board never showed (the check proves nothing)" >&2
    fail=1
  fi
}
for sz in 1280x720 1920x1080 1024x576; do sonan sonan_$sz "$sz"; done
sonan sonan_en 1280x720 "--lang en"
sonan sonan_switch 1280x720 "--platform switch"
for sz in 960x720 800x600 640x480; do sonan sonan_narrow_$sz "$sz"; done
for sz in 412x915 915x412; do sonan sonan_phone_$sz "$sz" "--platform android"; done
[ "$fail" = 0 ] && echo "check_olum_matris: OK ($n)" || exit 1
