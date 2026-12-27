#!/usr/bin/env bash
# check_anahtar_karne.sh UI_HOST -- [ANAHTAR-KARNE] rulings 205 / 206 / 207 (docs/v35/ANAHTAR-KARNE.md). Run by check_states.sh (CTest
# "ui_host_states"; a script, not CTest entries, so app20/CMakeLists.txt, which is part of the network identity, stays byte-identical).
#   ANAHTAR-HUD   the key carrier of a key-rule round in the players list (design B3): the row's gold fill + the key at its right end
#                 (wide layouts: ui text "key:<seat>:row"), the dot's gold ring + key (narrow strip, phone landscape: "key:<seat>:dot";
#                 phone portrait strip: "key:<seat>:strip"). It moves in the same frame the carrier mask changes, nobody -> nothing,
#                 another rule / between rounds -> nothing. Every window shape, the Switch/PS4 pad layouts, the phones, a replay, a spectator.
#   KARNE-HIRSIZ  the card's "Uzman hırsız" row exists in key games only, led by the seat with the most, "—" for nobody
#   KARNE-CPU     a seat a present room member holds reads "CPU" in the RAM for a frame: the list, the tag and the card still name the
#                 member; a latched human name is never replaced; the real bots stay "CPU"; the one-line log text fires
# Negative control: with seat_is_cpu() back to the RAM kind alone every KARNE-CPU case fails; see docs/v35/ANAHTAR-KARNE.md.
set -euo pipefail
host=${1:?usage: check_anahtar_karne.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
bad() {
  echo "check_anahtar_karne: FAIL $1: $2" >&2
  fail=1
}
# name | ui_host args (state, platform) | size | pad script
run() {
  local name=$1 args=$2 size=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size)" "$(echo "$out" | grep -v '^\[sonan' | tail -2 | tr '\n' ' ')"
  fi
}
# the same script must FAIL (a check that has to catch something)
run_fails() {
  local name=$1 args=$2 size=$3 script=$4
  n=$((n + 1))
  # shellcheck disable=SC2086
  if "$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" >/dev/null 2>&1; then bad "$name ($size)" "the script passed; it must fail"; fi
}
layout() {   # a layout check (every item >= 48 dp, nothing outside the frame) of a state on a phone window
  local plat=$1 st=$2 sz=$3 out
  n=$((n + 1))
  if ! out=$("$host" --quiet --headless --platform "$plat" --layout-check --frames 3 --shot "$st" "$sz" "$tmp/x.png" 2>&1 >/dev/null); then
    bad "layout $plat $st $sz" "$(echo "$out" | sed -n 1,3p | tr '\n' ' ')"
  fi
}

# ── ANAHTAR-HUD, wide layouts (rows): Gökçe (seat 3) carries; one hand-over later it is Mert (seat 1); nobody; the same frame ──
walk="expect_bahis_text key:3:row,expect_no_bahis_text key:2:row,expect_no_bahis_text key:1:row,key_holders 2,expect_bahis_text key:1:row,expect_no_bahis_text key:3:row,key_holders 0,expect_no_bahis_text key:,key_holders 32,expect_bahis_text key:5:row,key_holders 8,expect_bahis_text key:3:row"
for sz in 1280x720 1920x1080 1024x576; do
  run hud_wide_walk "--state match_key_carrier" "$sz" "wait 3,$walk"
done
run hud_wide_switch "--platform switch --state match_key_carrier" 1280x720 "wait 3,$walk"
run hud_wide_mac_dpi2 "--platform mac --dpi 2 --state match_key_carrier" 2560x1440 "wait 3,$walk"
run hud_wide_windows "--platform windows --state match_key_carrier" 1366x768 "wait 3,$walk"
# the PS4's list is the same code at 1920x1080 on a pad-only platform (no mouse, no keyboard)
run hud_wide_ps4like "--platform switch --state match_key_carrier" 1920x1080 "wait 3,$walk"
# no carrier / another rule / between two rounds: nothing is drawn, whatever the mask says
for st in match_key_none match_key_plain match_key_between_rounds match; do
  run "hud_off_$st" "--state $st" 1280x720 "wait 3,expect_no_bahis_text key:"
done
run hud_key_mode_toggle "--state match_key_none" 1280x720 "wait 3,expect_no_bahis_text key:,key_holders 4,expect_bahis_text key:2:row"
# a team battle (grouped list), the combined states, a replay and a spectator
run hud_teams "--state match_key_teams" 1280x720 "wait 3,expect_bahis_text key:2:row,expect_no_bahis_text key:3"
run hud_combo_slow_voice "--state match_key_combo_slow_voice" 1280x720 "wait 3,expect_bahis_text key:2:row,expect_bahis_text status:2:140 ms"
run hud_combo_gone "--state match_key_combo_gone" 1280x720 "wait 3,expect_bahis_text key:5:row,expect_bahis_text status:5:koptu"
run hud_combo_ok "--state match_key_combo_ok" 1280x720 "wait 3,expect_bahis_text key:1:row"
run hud_combo_bets "--state match_key_combo_bets" 1280x720 "wait 3,expect_bahis_text key:3:row"
run hud_replay "--state match_key_replay" 1280x720 "wait 3,expect_bahis_text key:3:row,key_holders 2,expect_bahis_text key:1:row"
run hud_spectator "--state match_key_spectator" 1280x720 "wait 3,expect_bahis_text key:3:row"
# ── narrow (4:3) strips: the dot's ring + key ──
for sz in 960x720 720x540; do run hud_narrow_walk "--state match_key_carrier" "$sz" "wait 3,expect_bahis_text key:3:dot,key_holders 2,expect_bahis_text key:1:dot,expect_no_bahis_text key:3,key_holders 0,expect_no_bahis_text key:"; done
run hud_replay_4x3 "--state match_key_replay" 960x720 "wait 3,expect_bahis_text key:3:row"   # a replay keeps its panels down to a 4:3 window
run hud_narrow_replay "--state match_key_replay" 600x720 "wait 3,expect_bahis_text key:3:dot"
run hud_narrow_off "--state match_key_plain" 960x720 "wait 3,expect_no_bahis_text key:"
# ── phones and tablets: portrait strip (ring + key under the dot), landscape dots row ──
for plat in android ios; do
  for sz in 360x800 412x915 393x852 800x1280; do
    run "hud_${plat}_portrait" "--platform $plat --state match_key_carrier" "$sz" "wait 3,expect_bahis_text key:3:strip,key_holders 2,expect_bahis_text key:1:strip,expect_no_bahis_text key:3,key_holders 0,expect_no_bahis_text key:"
  done
  for sz in 800x360 915x412 852x393; do
    run "hud_${plat}_landscape" "--platform $plat --state match_key_carrier" "$sz" "wait 3,expect_bahis_text key:3:dot,key_holders 2,expect_bahis_text key:1:dot,expect_no_bahis_text key:3,key_holders 0,expect_no_bahis_text key:"
  done
  run "hud_${plat}_portrait_off" "--platform $plat --state match_key_plain" 412x915 "wait 3,expect_no_bahis_text key:"
done
run hud_android_replay "--platform android --state match_key_replay" 412x915 "wait 3,expect_bahis_text key:3:strip"
run hud_tablet_landscape "--platform android --state match_key_carrier" 1280x800 "wait 3,expect_bahis_text key:3:row"
for plat in android ios; do
  for sz in 360x800 412x915 800x1280 800x360 915x412; do
    for st in match_key_carrier match_key_combo_slow_voice match_key_replay; do layout "$plat" "$st" "$sz"; done
  done
done

# ── KARNE-HIRSIZ: the "Uzman hırsız" row (kind 21) ──
run hirsiz_row_leader "--state match_karne_key_expert" 1280x720 "wait 3,expect_bahis_text ktitle:21:Expert thief,expect_bahis_text k2:21:1:2 times,expect_bahis_text ktitle:10:Key thief,expect_bahis_text ktitle:9:Goal reacher"
run hirsiz_row_tr "--lang tr --state match_karne_key_expert" 1280x720 "wait 3,expect_bahis_text ktitle:21:Uzman hırsız,expect_bahis_text ktitle:10:Anahtar hırsızı"
run hirsiz_row_nobody "--state match_karne_key" 1280x720 "wait 3,expect_bahis_text ktitle:21:Expert thief,expect_no_bahis_text k2:21:"
run hirsiz_row_not_in_plain_games "--state match_karne" 1280x720 "wait 3,expect_no_bahis_text ktitle:21:,expect_no_bahis_text ktitle:10:"
for sz in 1024x576 1920x1080 960x600; do
  run hirsiz_row_sizes "--state match_karne_key_expert" "$sz" "wait 3,expect_bahis_text ktitle:21:Expert thief"
done
layout android match_karne_key_expert 800x1280

# ── KARNE-CPU ──
# first sight: The Result is already up when seat 0 reads "computer": the card names Ayşe, never "CPU"; the real bots stay "CPU"
run cpu_first_sight "--state match_karne_cpu0" 1280x720 "wait 3,expect_bahis_text :0:Ayşe,expect_no_bahis_text :0:CPU,expect_bahis_text :6:CPU"
# the live flip: the game runs, seat 0 reads "computer" for 3 frames, then The Result comes up: the latched name stays
run cpu_flip_then_card "--state match_cpu_flip" 1280x720 "wait 3,ram_kind 0 cpu,wait 3,expect_no_bahis_text :0:CPU,expect_bahis_text dot:0:0:Ayşe,expect_no_bahis_text status:0:CPU,ram_kind 0 human,wait 1,karne_show on,wait 3,expect_bahis_text :0:Ayşe,expect_no_bahis_text :0:CPU"
# ... and the flip lands on the card's own first frame
run cpu_flip_on_the_card "--state match_cpu_flip" 1280x720 "wait 3,ram_kind 0 cpu,karne_show on,wait 3,expect_bahis_text :0:Ayşe,expect_no_bahis_text :0:CPU"
# the K1 statue (the lobby dropped the member): the latched name wins over "CPU" in the card, the log text fires once per frame it would have flipped
run cpu_latched_name_kept "--state match_cpu_flip" 1280x720 "wait 3,roster_drop 5,ram_kind 5 cpu,wait 3,expect_bahis_text latchkeep:5,karne_show on,wait 3,expect_bahis_text :5:Çağrı,expect_no_bahis_text :5:CPU"
# a real bot seat (no member) never had a name: it reads "CPU" in the list and on the card
run cpu_real_bot "--state match_karne" 1280x720 "wait 3,expect_bahis_text :6:CPU"
run cpu_real_bot_list "--state match_cpu_flip" 1280x720 "wait 3,expect_bahis_text dot:6:6:CPU,expect_bahis_text status:6:CPU"
# party: P1 is the local player, never a computer bomber
run cpu_party_p1 "--state match_party" 1280x720 "wait 3,ram_kind 0 cpu,wait 2,expect_no_bahis_text dot:0:0:CPU"
# the same on the narrow strip and a phone (the initials stay the member's, never "C")
run cpu_narrow "--state match_cpu_flip" 960x720 "wait 3,expect_bahis_text ini:0:Ay,ram_kind 0 cpu,wait 3,expect_bahis_text ini:0:Ay,expect_no_bahis_text ini:0:C,expect_bahis_text ini:6:C"
run cpu_phone_landscape "--platform android --state match_cpu_flip" 915x412 "wait 3,ram_kind 0 cpu,wait 3,expect_bahis_text ini:0:Ay,expect_no_bahis_text ini:0:C,expect_bahis_text ini:6:C"
# the control: the checks do catch the symptom (an unfixed overlay shows "CPU" for the seat) -- a script that expects it must fail
run_fails cpu_control_expects_cpu "--state match_karne_cpu0" 1280x720 "wait 3,expect_bahis_text :0:CPU"

if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_anahtar_karne: OK ($n runs)"
