#!/usr/bin/env bash
# check_y_mobil.sh UI_HOST -- [3.7 Y-MOBIL] the phone / pad-icon parity job (docs/v37/Y-MOBIL.md). Run by check_states.sh (CTest
# "ui_host_states"; a script, not CTest entries, so app20/CMakeLists.txt, which is part of the network identity, stays byte-identical).
#   KARNE-TELEFON-DAR (H-138)     The Result's card on a phone held upright (a full-width page, scrolled), a phone in landscape (over the
#                                 picture), a tablet held upright (one column since 3.7 Y-CILA Y-MOB-4), a narrow desktop window; TR and EN; the Kâhin row; the X
#                                 puts it away and the "Oyun karnesi" pill brings it back; the panel is the UI's (input shield); a replay too
#   TELEFON-YATAY-ODA-AYAR (H-404) a phone in landscape shows Gecikme tavanı, Yetişme payı and Turbo bomba in the room (owner and member)
#   TELEFON-ODA-TEKRARLAR (H-406)  a long room name: the round "Tekrarlar" button keeps its place in a phone's header
#   TELEFON-IZLE-LOBI (H-405)      a phone's room list shows "İzle" for a watchable room in the lobby (open and full) as the desktop row does
#   PS-SIMGE-MASAUSTU (H-407)      a DualShock / DualSense pressed last on a Mac / Windows: PlayStation names in Kontroller and the menu pill
#   ANDROID-FIZIKSEL-KLAVYE (H-408) has_keyboard on Android (the host's latch): the keyboard page of Kontroller
#   KONSOL-LAN-KAPAT (H-409)       Gelişmiş on the Switch / PS4 hosting a device room: "LAN sunucusunu kapat"
# Negative control: each case was seen to FAIL on the base (f5d402e2) build where the job's report says so (docs/v37/Y-MOBIL.md).
set -euo pipefail
host=${1:?usage: check_y_mobil.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
bad() {
  echo "check_y_mobil: FAIL $1: $2" >&2
  fail=1
}
# name | ui_host args (state, platform, lang) | size | pad script (commas split steps)
run() {
  local name=$1 args=$2 size=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size)" "$(echo "$out" | grep -v '^\[sonan' | tail -2 | tr '\n' ' ')"
  fi
}
layout() {   # every item >= 48 dp and inside the frame, on a phone
  local plat=$1 st=$2 sz=$3 out
  n=$((n + 1))
  if ! out=$("$host" --quiet --headless --platform "$plat" --layout-check --frames 3 --shot "$st" "$sz" "$tmp/x.png" 2>&1 >/dev/null); then
    bad "layout $plat $st $sz" "$(echo "$out" | sed -n 1,3p | tr '\n' ' ')"
  fi
}

# ── KARNE-TELEFON-DAR ──
for lang in tr en; do
  title="Oyun Karnesi"; [ "$lang" = en ] && title="Game report"
  run "karne_portrait_$lang" "--platform android --lang $lang --state match_karne" 360x800 "wait 3,expect_bahis_text karne:over:1,expect_drawn_text $title,expect_fit"
  run "karne_portrait_big_$lang" "--platform android --lang $lang --state match_karne" 412x915 "wait 3,expect_bahis_text karne:over:1,expect_drawn_text $title,expect_fit"
  run "karne_landscape_$lang" "--platform android --lang $lang --state match_karne" 800x360 "wait 3,expect_bahis_text karne:over:1:scroll,expect_drawn_text $title,expect_fit"
  run "karne_landscape_big_$lang" "--platform android --lang $lang --state match_karne" 915x412 "wait 3,expect_bahis_text karne:over:1,expect_drawn_text $title,expect_fit"
  run "karne_tablet_$lang" "--platform android --lang $lang --state match_karne" 768x1024 "wait 3,expect_bahis_text karne:over:1,expect_drawn_text $title,expect_fit"
  run "karne_narrow_desk_$lang" "--platform mac --lang $lang --state match_karne" 640x800 "wait 3,expect_bahis_text karne:over:,expect_drawn_text $title,expect_fit"
done
# the Kumarbaz row (was Kâhin) is there (the tablet shows every row without a scroll)
run karne_kahin_tablet "--platform android --state match_karne_kahin" 768x1024 "wait 3,expect_bahis_text karne:over:1,expect_drawn_text Kumarbaz"
run karne_kahin_tablet_en "--platform android --lang en --state match_karne_kahin" 768x1024 "wait 3,expect_bahis_text karne:over:1,expect_drawn_text Gambler"
# the wide layouts keep their two side panels (no Over card)
run karne_wide_desk "--platform mac --state match_karne" 1280x720 "wait 3,expect_no_bahis_text karne:over"
run karne_wide_tablet "--platform android --state match_karne" 1280x800 "wait 3,expect_no_bahis_text karne:over"
# put away and brought back; the players view shows the pill only
run karne_hide_show "--platform android --state match_karne" 360x800 "wait 3,expect_bahis_text karne:over:1,tap_item karne_hide,wait 3,expect_bahis_text karne:over:away,expect_no_bahis_text karne:over:1,tap_item karne_toggle,wait 3,expect_bahis_text karne:over:1"
run karne_hide_show_land "--platform android --state match_karne" 800x360 "wait 3,tap_item karne_hide,wait 3,expect_bahis_text karne:over:away,expect_fit,tap_item karne_toggle,wait 3,expect_bahis_text karne:over:1"
# the card goes with The Result
run karne_off "--platform android --state match_karne" 360x800 "wait 3,expect_bahis_text karne:over,karne_show off,wait 3,expect_no_bahis_text karne:over"
# the panel is the UI's: while it shows the host's shield holds it; put away, only the pill
run karne_shield "--platform android --state match_karne --pads 0" 360x800 "wait 3,expect_shield 1,tap_item karne_hide,wait 3,expect_shield 1,karne_show off,wait 3,expect_shield 0"
# a replay's The Result on a phone
run karne_replay_phone "--platform android --state y_mobil_match_replay_karne" 360x800 "wait 3,expect_bahis_text karne:over:1"
run karne_replay_land "--platform android --state y_mobil_match_replay_karne" 800x360 "wait 3,expect_bahis_text karne:over:1"
for sz in 360x800 800x360 768x1024; do
  "$host" --headless --quiet --platform android --state match_karne --size "$sz" --time 2 --frames 4 --shot "$tmp/k.png" >/dev/null 2>&1 || bad "karne shot $sz" "ui_host failed"
done

# ── TELEFON-YATAY-ODA-AYAR ──
for sz in 800x360 915x412 360x800 412x915; do
  run "lcap_host_$sz" "--platform android --state y_mobil_room_lcap_host" "$sz" "wait 3,expect_drawn_text Gecikme,expect_drawn_text tavanı,expect_drawn_text Yetişme payı,expect_drawn_text Turbo bomba,expect_fit"
  run "lcap_member_$sz" "--platform android --state y_mobil_room_lcap_member" "$sz" "wait 3,expect_drawn_text Gecikme,expect_drawn_text tavanı,expect_drawn_text Yetişme payı,expect_drawn_text Turbo bomba,expect_fit"
done
run lcap_host_land_en "--platform android --lang en --state y_mobil_room_lcap_host" 800x360 "wait 3,expect_drawn_text Delay,expect_drawn_text ceiling,expect_fit"
# the chat is one button under the box; it opens over it and folds back
run lcap_land_chat "--platform android --state y_mobil_room_lcap_host" 800x360 "wait 3,tap_item chat_show,wait 3,expect_no_drawn_text Gecikme"
layout android y_mobil_room_lcap_host 800x360
layout android y_mobil_room_lcap_host 915x412

# ── TELEFON-ODA-TEKRARLAR ──
for sz in 360x800 412x915; do   # a phone held upright: the round button (nothing over it)
  run "replays_long_$sz" "--platform android --state y_mobil_room_long_name" "$sz" "wait 3,expect_bahis_text top_replays:round,expect_clear top_replays"
done
# landscape: the 140 pt pill still fits beside the name (the chat's scrolled-out lines are clipped texts, so no expect_clear there)
run replays_long_land "--platform android --state y_mobil_room_long_name" 800x360 "wait 3,expect_no_bahis_text top_replays:round,expect_drawn_text Tekrarlar"
run replays_long_en "--platform android --lang en --state y_mobil_room_long_name" 360x800 "wait 3,expect_bahis_text top_replays:round,expect_clear top_replays"

# ── TELEFON-IZLE-LOBI ──
for sz in 360x800 412x915 800x360; do
  run "watch_lobby_$sz" "--state y_mobil_internet_lobby_watch" "$sz" "wait 3,expect_clear watch_0,expect_clear watch_1,expect_fit"
done
run watch_lobby_en "--lang en --state y_mobil_internet_lobby_watch" 360x800 "wait 3,expect_drawn_text Watch,expect_clear watch_0"
# a phone that cannot watch (no spectator link): no İzle
run watch_lobby_none "--platform android --state internet" 360x800 "wait 3,expect_no_drawn_text İzle"
layout android y_mobil_internet_lobby_watch 360x800

# ── PS-SIMGE-MASAUSTU ──
run ps_controls_ds4 "--state y_mobil_controls_ps_pad" 1280x720 "device pad,wait 3,expect_drawn_text OPTIONS,expect_drawn_text SHARE"
run ps_match_ds5 "--state y_mobil_match_ps_pad" 1280x720 "device pad,wait 3,expect_drawn_text CREATE"
# an Xbox pad: the SDL names stay
run ps_controls_xbox "--state controls_p1_pad --platform mac" 1280x720 "device pad,wait 3,expect_no_drawn_text OPTIONS"

# ── ANDROID-FIZIKSEL-KLAVYE ──
run android_kb "--state y_mobil_controls_android_kb" 768x1024 "wait 3,expect_drawn_text P1 · Klavye,expect_drawn_text Kontrolcüyü ayarla"
run android_kb_phone "--state y_mobil_controls_android_kb" 360x800 "wait 3,expect_drawn_text P1 · Klavye"
run android_no_kb "--state controls --platform android" 768x1024 "wait 3,expect_no_drawn_text P1 · Klavye"

# ── KONSOL-LAN-KAPAT ──
run lan_stop_ps4 "--state y_mobil_advanced_ps4" 1920x1080 "wait 3,expect_clear stop_lan"
run lan_stop_switch "--state advanced_switch --platform switch" 1280x720 "wait 3,expect_drawn_text LAN sunucusunu kapat"

if [ "$fail" -ne 0 ]; then
  echo "check_y_mobil: FAILED ($n cases)" >&2
  exit 1
fi
echo "check_y_mobil: ok ($n cases)"
