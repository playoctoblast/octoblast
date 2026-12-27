#!/usr/bin/env bash
# check_sonan.sh UI_HOST [KEEP_DIR] -- [3.5 SONAN-35] the Son An board on a ROM-free stand-in battle (placeholder frames, never a game
# image; sonan_sim.h). Run by check_states.sh (CTest "ui_host_states"; a script, so app20/CMakeLists.txt stays untouched).
#   board     wide layouts (1920x1080, 1280x720): 8 tiles, K survivors with 1, 2 and 7 survivors: every survivor's clip has the same
#             length, ends 1 s after the round-ending frame (31 crops: the frame + 1 s) and carries the round-ending mark; the dead
#             keep their own window; TR and EN
#   default   no BLT2_SONAN in the environment: on (ruling 161)
#   off       the switch off (state match_sonan_off, settings.son_an false) and BLT2_SONAN=0: no "[sonan]" line at all
#   narrow    [3.5 SONAN-DAR] phones, portrait and narrow windows record and show the board like a wide one (ui/sonan/board_geom.h):
#             360x800, 412x915, 800x1280 (tablet portrait), 800x360 and 915x412 (phone landscape), 500x800 and 960x720 (narrow desktop
#             windows), 1, 2, 4, 7 and 8 clips, TR and EN, the same content rules (survivors one shared length, 31 crops from the
#             round-ending frame); off (switch, BLT2_SONAN=0): nothing at all there either
#   hide      the narrow board's corner button puts it away and brings it back (touch taps); the log says so
#   resize    the window turns round or changes size during the battle and during the board (portrait -> landscape, narrow -> wide,
#             wide -> narrow): the one board of the round, every clip kept, nothing deleted, no crash
#   party     [REV-1] a Party in a room (state match_sonan_party_room): every local seat's tile is framed, wide and narrow
#   names     [3.6 D-SAHIP-CEVAP] every tile wears the seat's NAME (the colour is the dot): room members, a COM "CPU n", a seat the app cannot map keeps
#             the colour word (that tile only); long names fitted
#   killers   [3.6 D-SAHIP-CEVAP K9] a death tile names its killer from the tracker's data (UiKarne::death_killer): a second line "Vuran: <ad>" /
#             "By <name>" ("Kendi bombası" / "Own bomb"; none without a player cause); a narrow tile carries it in the badge ("Öldü ← <ad>",
#             "Öldü ↺", "Öldü"); the log line "[sonan] killers [...]" is the multi-station gate's input; hide key (DAR-2): the shortcut hides and
#             shows the narrow board, the hint chip shows the key
#   trophy    [3.6 D-SONAN] the round winner's tile carries a trophy (the tracker's winners mask under the round's key), none on a draw / an
#             undecided round / a round with no result; the own tile wears the player's name (a Party: every local seat its own); long names cut
# KEEP_DIR (optional): the PNGs are copied there (placeholder pictures only) instead of being deleted.
set -euo pipefail
host=${1:?usage: check_sonan.sh path/to/ui_host [keep_dir]}
keep=${2:-}
export SDL_VIDEODRIVER=dummy
unset BLT2_SONAN
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
fail=0
bad() { echo "check_sonan: FAIL $*" >&2; fail=1; }

# run NAME K SIZE LANG [extra ui_host args]: the log goes to $out/NAME.log, the picture to $out/NAME.png
run() {
  local name=$1 k=$2 size=$3 lang=$4
  shift 4
  "$host" --headless --state match_countdown_14 --sonan-sim 600 --sonan-surv "$k" --frames 700 --size "$size" --lang "$lang" \
    --shot "$out/$name.png" "$@" >"$out/$name.log" 2>&1 || { bad "$name: ui_host failed: $(tail -2 "$out/$name.log" | tr '\n' ' ')"; return 1; }
}

# summary_ok NAME K [N]: the "[sonan] round" line: N (default 8) clips, K survivors with one length, 31 crops from the round-ending frame on
summary_ok() {
  local name=$1 k=$2 nn=${3:-8}
  python3 -I - "$out/$name.log" "$k" "$nn" <<'PY' || bad "$name: summary"
import re, sys
log, k, want_n = open(sys.argv[1], encoding="utf-8", errors="replace").read(), int(sys.argv[2]), int(sys.argv[3])
m = re.search(r"\] round \d+: .*?clips (\d+) \[([^\]]*)\].*?\d+ rec frames \(decided at (\d+), (\d+) since\)", log)
if not m:
    sys.exit("no round summary")
n, clips, dec, since = int(m.group(1)), m.group(2).split(), int(m.group(3)), int(m.group(4))
alive = [int(c.split(":a")[1]) for c in clips if ":a" in c]
dead = [c for c in clips if ":d" in c]
ok = n == want_n and len(alive) == k and len(dead) == want_n - k and len(set(alive)) == 1 and dec > 0 and since == 31
if "board shown: %d clips" % want_n not in log:
    ok = False
sys.exit(0 if ok else "n=%d alive=%s dead=%s decided=%d since=%d" % (n, alive, dead, dec, since))
PY
}

for k in 1 2 7; do
  n="board_k${k}_1920x1080"
  if run "$n" "$k" 1920x1080 tr; then summary_ok "$n" "$k"; fi
done
if run board_k2_1280x720 2 1280x720 tr; then summary_ok board_k2_1280x720 2; fi
if run board_k2_en_1920x1080 2 1920x1080 en; then summary_ok board_k2_en_1920x1080 2; fi

# off: the switch in Ayarlar (the state), then the test's hard off
"$host" --headless --state match_sonan_off --sonan-sim 600 --sonan-surv 2 --frames 700 --size 1920x1080 --shot "$out/off_switch.png" \
  >"$out/off_switch.log" 2>&1 || bad "off_switch: ui_host failed"
if grep -q '\[sonan\]' "$out/off_switch.log"; then bad "off_switch: a [sonan] line although the switch is off: $(grep '\[sonan\]' "$out/off_switch.log" | sed -n 1,2p)"; fi
BLT2_SONAN=0 "$host" --headless --state match_countdown_14 --sonan-sim 600 --sonan-surv 2 --frames 700 --size 1920x1080 \
  --shot "$out/off_env.png" >"$out/off_env.log" 2>&1 || bad "off_env: ui_host failed"
if grep -q '\[sonan\]' "$out/off_env.log"; then bad "off_env: a [sonan] line with BLT2_SONAN=0"; fi

# [SONAN-DAR] narrow layouts: a phone in portrait / landscape, a tablet in portrait, narrow desktop windows. run_n NAME N K SIZE LANG PLATFORM [extra]
pads_arg="--pads 0"   # the touch controller's layout (the reserved rectangle under the board), as on a phone without a pad
run_n() {
  local name=$1 n=$2 k=$3 size=$4 lang=$5 plat=$6
  shift 6
  "$host" --headless --state match_countdown_14 --sonan-sim 600 --sonan-surv "$k" --sonan-n "$n" --frames 700 --size "$size" --lang "$lang" \
    --platform "$plat" $pads_arg --shot "$out/$name.png" "$@" >"$out/$name.log" 2>&1 || { bad "$name: ui_host failed: $(tail -2 "$out/$name.log" | tr '\n' ' ')"; return 1; }
  summary_ok "$name" "$k" "$n"
  grep -q "board shown: $n clips (narrow," "$out/$name.log" || bad "$name: the narrow board was not shown for $n clips"
}
survivors_for() { case $1 in 1) echo 1 ;; 2) echo 1 ;; 4) echo 2 ;; 7) echo 3 ;; *) echo 2 ;; esac; }
for spec in "360x800 android" "800x360 android"; do   # the two phone orientations: every count
  set -- $spec
  for n in 1 2 4 7 8; do run_n "nb_${n}_$1" "$n" "$(survivors_for "$n")" "$1" tr "$2"; done
done
for spec in "412x915 android" "800x1280 android" "500x800 mac" "960x720 mac" "915x412 android"; do   # the other sizes: the smallest and the biggest board
  set -- $spec
  for n in 1 8; do run_n "nb_${n}_$1" "$n" "$(survivors_for "$n")" "$1" tr "$2"; done
done
run_n nb_8_360x800_en 8 2 360x800 en android
run_n nb_8_800x360_en 8 2 800x360 en android
# a pad plays P1 (no controller): the board takes the whole free area
"$host" --headless --state match_countdown_14 --sonan-sim 600 --sonan-surv 2 --frames 700 --size 360x800 --platform android --pads 1 \
  --shot "$out/nb_pad_360x800.png" >"$out/nb_pad_360x800.log" 2>&1 || bad "nb_pad: ui_host failed"
summary_ok nb_pad_360x800 2

# hide / show: the corner button of the narrow board (a tap on a touch screen; 360x800: the hide button at (328,84), the show button at
# the panel's bottom right (328,592))
printf 'wait 660\ntap 328 84\nwait 6\ntap 328 592\nwait 6\n' >"$out/hide.pad"
"$host" --headless --state match_countdown_14 --sonan-sim 600 --sonan-surv 2 --frames 700 --size 360x800 --platform android --pads 0 \
  --pad-script "$out/hide.pad" >"$out/hide.log" 2>&1 || bad "hide: ui_host failed: $(tail -2 "$out/hide.log" | tr '\n' ' ')"
grep -q "narrow board put away" "$out/hide.log" || bad "hide: the board was not put away by the corner button"
grep -q "narrow board brought back" "$out/hide.log" || bad "hide: the board was not brought back by the corner button"
summary_ok hide 2 8

# [REV-DAR-A] the REAL input path (ui_host --real-input: the host's TouchPadInput / InputRouter in front of ImGui, with the board's input shield as
# the host sets it): while the board covers the picture, no finger and no click on its panel becomes a DS stylus tap (or a dead finger);
# the X puts it away, then only the eye is the UI's (a tap elsewhere on the picture is the game's stylus again), the eye brings it back,
# and the touch controller's bomb button (A / the round-end OK) keeps working.
#   real_case NAME SIZE PLATFORM FINGER(f|m) LOWER UPPER X EYE PICTURE BOMB
real_case() {
  local name=$1 size=$2 plat=$3 how=$4 lower=$5 upper=$6 xb=$7 eye=$8 pic=$9 bomb=${10}
  local r=rtouch
  [ "$how" = m ] && r=rclick
  {
    echo "wait 660"
    echo "expect_shield 1"
    echo "$r $lower"
    echo "expect_stylus 0"
    echo "$r $upper"
    echo "expect_stylus 0"
    echo "$r $xb"
    echo "wait 6"
    echo "expect_shield 1"
    echo "$r $pic"
    echo "expect_stylus 1"
    echo "$r $eye"
    echo "wait 6"
    echo "expect_shield 1"
    echo "$r $lower"
    echo "expect_stylus 0"
    if [ "$bomb" = 1 ]; then echo "rbomb"; echo "expect_apress 1"; fi
    echo "wait 3"
  } >"$out/$name.pad"
  "$host" --headless --state match_countdown_14 --sonan-sim 600 --sonan-surv 2 --frames 800 --size "$size" --platform "$plat" --pads 0 --real-input \
    --pad-script "$out/$name.pad" >"$out/$name.log" 2>&1 || { bad "$name: ui_host failed: $(grep 'ui_host:' "$out/$name.log" | sed -n 1,2p | tr '\n' ' ')"; return 1; }
  [ "$(grep -c 'narrow board put away' "$out/$name.log")" = 1 ] || bad "$name: the X did not put the board away exactly once"
  [ "$(grep -c 'narrow board brought back' "$out/$name.log")" = 1 ] || bad "$name: the eye did not bring the board back exactly once"
}
real_case real_360x800 360x800 android f "180 450" "180 200" "328 84" "328 592" "100 500" 1       # phone portrait: panel (0,56,360,624)
real_case real_800x360 800x360 android f "400 270" "400 100" "488 28" "488 328" "330 270" 1       # phone landscape: panel = the picture (280,0,520,360)
real_case real_640x800 640x800 mac m "300 600" "300 200" "462 28" "554 768" "300 600" 0           # a 640-wide desktop window (mouse): panel (53,0,586,800); the FPS badge moves the X left by 92

# resize / rotation during the round: one board, every clip kept, nothing deleted
rs() {   # NAME FROM AT_SPEC PLATFORM EXPECT_MODE (the layout the board starts in)
  local name=$1 from=$2 at=$3 plat=$4 mode=$5
  "$host" --headless --state match_countdown_14 --sonan-sim 600 --sonan-surv 2 --frames 700 --size "$from" --platform "$plat" --pads 0 \
    --resize-at "$at" --shot "$out/$name.png" >"$out/$name.log" 2>&1 || { bad "$name: ui_host failed: $(tail -2 "$out/$name.log" | tr '\n' ' ')"; return 1; }
  summary_ok "$name" 2 8
  [ "$(grep -c 'board shown' "$out/$name.log")" = 1 ] || bad "$name: not exactly one board in the round"
  grep -q "board shown: 8 clips ($mode," "$out/$name.log" || bad "$name: the board did not start in the $mode layout"
  if grep -E '\[sonan\] (off:|clips deleted|board closed)' "$out/$name.log" >/dev/null; then bad "$name: clips or board lost: $(grep -E '\[sonan\] (off:|clips deleted|board closed)' "$out/$name.log" | sed -n 1,2p)"; fi
}
rs rs_rot_battle 360x800 300:800x360 android narrow      # a rotation during the battle
rs rs_rot_board 360x800 640:800x360 android narrow       # ... and while the board shows
rs rs_wide_board 412x915 650:1920x1080 android narrow    # narrow board, then the window grows to a wide layout
rs rs_narrow_board 1920x1080 650:412x915 android wide    # wide board, then the window shrinks to a phone's
rs rs_desktop_board 1280x720 650:960x720 mac wide        # a desktop window made narrower
rs rs_wide_battle 1920x1080 300:360x800 android narrow   # recorded in a wide window, the board then shows narrow

# off: the switch and the hard off record nothing in narrow layouts either
for spec in "360x800 android" "960x720 mac"; do
  set -- $spec
  "$host" --headless --state match_sonan_off --sonan-sim 600 --sonan-surv 2 --frames 700 --size "$1" --platform "$2" $pads_arg \
    --shot "$out/noff_$1.png" >"$out/noff_$1.log" 2>&1 || bad "narrow off $1: ui_host failed"
  if grep -q '\[sonan\]' "$out/noff_$1.log"; then bad "narrow off $1: a [sonan] line although the switch is off"; fi
  BLT2_SONAN=0 "$host" --headless --state match_countdown_14 --sonan-sim 600 --sonan-surv 2 --frames 700 --size "$1" --platform "$2" $pads_arg \
    --shot "$out/noffe_$1.png" >"$out/noffe_$1.log" 2>&1 || bad "narrow env-off $1: ui_host failed"
  if grep -q '\[sonan\]' "$out/noffe_$1.log"; then bad "narrow env-off $1: a [sonan] line with BLT2_SONAN=0"; fi
done

# [REV-1] a Party in a room: every local seat is framed (the owner's seat 0 and the guests' 1 and 3), wide and narrow; a plain match only the own seat
grep -q 'framed seats \[0\]' "$out/board_k2_1280x720.log" || bad "a plain match frames only the own seat"
for spec in "1920x1080 mac" "412x915 android"; do
  set -- $spec
  "$host" --headless --state match_sonan_party_room --sonan-sim 600 --sonan-surv 2 --frames 700 --size "$1" --platform "$2" $pads_arg \
    --shot "$out/party_$1.png" >"$out/party_$1.log" 2>&1 || bad "party $1: ui_host failed"
  grep -q 'framed seats \[0,1,3\]' "$out/party_$1.log" || bad "party $1: the local seats 0,1,3 are not all framed: $(grep 'board shown' "$out/party_$1.log")"
done

# [3.6 D-SONAN] the trophy (SONAN-KAZANAN-KUPA O-036) and the own tile's name (SONAN-VURGU O-017). The stand-in tracker (--sonan-win MASK) closes the
# round with the winners mask; the board draws the trophy on the seats of that mask ONLY (the log line "trophy seats [..]" and the tile texts
# "sonan_tile:<seat>:own=<0|1>:trophy=<0|1>:label=<text>"): none on a draw (0), on an undecided round (--sonan-undecided) or when the ring has no
# result for the round (-2: a station that came in after it); a team win marks every seat of the team. The own tile's label is the player's NAME.
#   trophy NAME SIZE PLATFORM WIN SEATS_REGEX EXTRA_ARGS... -- SCRIPT   (the board must show in the layout the platform gives)
trophy() {
  local name=$1 size=$2 plat=$3 win=$4 seats=$5
  shift 5
  local extra=()
  while [ "$1" != "--" ]; do extra+=("$1"); shift; done
  shift
  local script=$1 state=${2:-match_countdown_14}
  local pa=()
  [ "$plat" != default ] && pa=(--platform "$plat" --pads 0)
  "$host" --headless --quiet --state "$state" --sonan-sim 600 --sonan-surv 2 --sonan-win "$win" ${extra[@]+"${extra[@]}"} --size "$size" ${pa[@]+"${pa[@]}"} --pad "$script" \
    >"$out/$name.log" 2>&1 || { bad "$name: ui_host failed: $(tail -2 "$out/$name.log" | tr '\n' ' ')"; return 1; }
  grep -q "\[sonan\] trophy seats \[$seats\]" "$out/$name.log" || bad "$name: the trophy seats are not [$seats]: $(grep 'trophy seats' "$out/$name.log" | sed -n 1,2p | tr '\n' ' ')"
  [ "$(grep -c 'trophy seats' "$out/$name.log")" = 1 ] || bad "$name: the trophy decision moved during the board"
}
for spec in "1920x1080 default" "1280x720 default" "960x720 mac" "360x800 android" "800x360 android" "412x915 android"; do
  set -- $spec
  sz=$1 pl=$2
  # a win by seat 2 (mask 4): its tile only; the own tile (seat 0) wears the name, every other tile its colour word
  trophy "tw_$sz" "$sz" "$pl" 4 "2" -- "wait 660,expect_bahis_text sonan_tile:2:own=0:trophy=1:label=Şule,expect_bahis_text sonan_tile:0:own=1:trophy=0:label=Ayşe,expect_bahis_text sonan_tile:1:own=0:trophy=0:label=Mert,expect_no_bahis_text trophy=1:label=Mert,expect_no_bahis_text own=1:trophy=0:label=Beyaz"
  # the own seat wins (mask 1): the trophy and the name on the same tile
  trophy "to_$sz" "$sz" "$pl" 1 "0" -- "wait 660,expect_bahis_text sonan_tile:0:own=1:trophy=1:label=Ayşe"
  # a team win (mask 5 = seats 0 and 2): a trophy on each
  trophy "tt_$sz" "$sz" "$pl" 5 "0,2" -- "wait 660,expect_bahis_text sonan_tile:0:own=1:trophy=1,expect_bahis_text sonan_tile:2:own=0:trophy=1,expect_bahis_text sonan_tile:1:own=0:trophy=0"
  # a draw, an undecided round, no result in the ring: no trophy
  trophy "td_$sz" "$sz" "$pl" 0 "" -- "wait 660,expect_no_bahis_text trophy=1,expect_bahis_text sonan_tile:0:own=1:trophy=0:label=Ayşe"
  trophy "tu_$sz" "$sz" "$pl" 2 "" --sonan-undecided -- "wait 660,expect_no_bahis_text trophy=1"
  trophy "tn_$sz" "$sz" "$pl" -2 "" -- "wait 660,expect_no_bahis_text trophy=1"
done
# English: the same rule, the names are the players' own (no colour word anywhere)
trophy tw_en 1920x1080 default 8 "3" --lang en -- "wait 660,expect_bahis_text sonan_tile:3:own=0:trophy=1:label=Gökçe,expect_bahis_text sonan_tile:0:own=1:trophy=0:label=Ayşe,expect_bahis_text sonan_tile:1:own=0:trophy=0:label=Mert"
# a Party in a room: every local seat's tile wears that player's own name (Ayşe 0, Mert 1, Gökçe 3), the guest who won (Gökçe) has the trophy
trophy party_name 1920x1080 default 8 "3" -- "wait 660,expect_bahis_text sonan_tile:0:own=1:trophy=0:label=Ayşe,expect_bahis_text sonan_tile:1:own=1:trophy=0:label=Mert,expect_bahis_text sonan_tile:3:own=1:trophy=1:label=Gökçe,expect_bahis_text sonan_tile:2:own=0:trophy=0:label=Şule" match_sonan_party_room
trophy party_name_narrow 412x915 android 8 "3" -- "wait 660,expect_bahis_text sonan_tile:1:own=1:trophy=0:label=Mert,expect_bahis_text sonan_tile:3:own=1:trophy=1:label=Gökçe" match_sonan_party_room
# [3.6 D-KUCUK H-333] a tile too narrow for the badge and the trophy side by side (320x568: ~60 pt) drops the trophy under the badge; a wide tile keeps it
# in the corner next to it
trophy h333_narrow 320x568 android 15 "0,1,2,3" -- "wait 660,expect_bahis_text sonan_trophy:0:low=1,expect_bahis_text sonan_trophy:3:low=1,expect_no_bahis_text low=0"
trophy h333_wide 1920x1080 default 15 "0,1,2,3" -- "wait 660,expect_bahis_text sonan_trophy:0:low=0,expect_bahis_text sonan_trophy:3:low=0,expect_no_bahis_text low=1"
# the single player's own name (a single-player match): the tile wears it, no trophy on a draw
trophy single_name 1920x1080 default 0 "" -- "wait 660,expect_bahis_text sonan_tile:0:own=1:trophy=0:label=" match_single
# a long name is cut to the tile (the label never grows past the picture): the text is the full name, the paint is fitted
trophy long_name 1920x1080 default 1 "0" -- "wait 660,expect_bahis_text sonan_tile:0:own=1:trophy=1:label=Şükrü Çağlayan-Öztürk İğdırlıoğlu" match_sonan_name_long
# [3.6 D-SAHIP-CEVAP K9 + names] the killer on the death tile. The stand-in tracker (--sonan-killers N) writes death_killer: mode 1 = the dead seats in
# their order: killed by seat 0 (Ayşe), by their own bomb, by no player, again (seats 2..7 with 2 survivors: 2<-0, 3<-3, 4 none, 5<-0, 6<-6, 7 none)
#   killers NAME SIZE PLATFORM SURV N MODE EXTRA_ARGS... -- SCRIPT [STATE]
killers() {
  local name=$1 size=$2 plat=$3 surv=$4 nn=$5 mode=$6
  shift 6
  local extra=()
  while [ "$1" != "--" ]; do extra+=("$1"); shift; done
  shift
  local script=$1 state=${2:-match_countdown_14}
  local pa=()
  [ "$plat" != default ] && pa=(--platform "$plat" --pads 0)
  "$host" --headless --quiet --state "$state" --sonan-sim 600 --sonan-surv "$surv" --sonan-n "$nn" --sonan-win "${KWIN:-4}" --sonan-killers "$mode" ${extra[@]+"${extra[@]}"} --size "$size" ${pa[@]+"${pa[@]}"} --pad "$script" \
    >"$out/$name.log" 2>&1 || { bad "$name: ui_host failed: $(tail -2 "$out/$name.log" | tr '\n' ' ')"; return 1; }
  [ "$(grep -c '\[sonan\] killers' "$out/$name.log")" = 1 ] || bad "$name: the killers line is not said exactly once: $(grep -c 'killers' "$out/$name.log")"
}
# wide: a second line under the label; TR and EN; every tile by name, no colour word, no "CPU" label of the old kind
for spec in "1920x1080 default" "1280x720 default"; do
  set -- $spec
  KWIN=1 killers "kw_$1" "$1" "$2" 2 8 1 -- "wait 660,expect_bahis_text sonan_tile:2:own=0:trophy=0:label=Şule:killer=Vuran: Ayşe,expect_bahis_text sonan_tile:3:own=0:trophy=0:label=Gökçe:killer=Kendi bombası,expect_bahis_text sonan_tile:5:own=0:trophy=0:label=Çağrı:killer=Vuran: Ayşe,expect_bahis_text sonan_tile:6:own=0:trophy=0:label=CPU 7:killer=Kendi bombası,expect_no_bahis_text label=İlker:killer,expect_no_bahis_text label=CPU 8:killer,expect_no_bahis_text label=Mert:killer,expect_no_bahis_text label=Siyah,expect_no_bahis_text label=Kırmızı"
  grep -q 'killers \[2<-0,3<-3,4<--,5<-0,6<-6,7<--\]' "$out/kw_$1.log" || bad "kw_$1: the killers line is not the expected one: $(grep 'killers' "$out/kw_$1.log" | sed -n 1p)"
done
KWIN=1 killers kw_en 1920x1080 default 2 8 1 --lang en -- "wait 660,expect_bahis_text sonan_tile:2:own=0:trophy=0:label=Şule:killer=By Ayşe,expect_bahis_text sonan_tile:3:own=0:trophy=0:label=Gökçe:killer=Own bomb,expect_no_bahis_text label=Black"
# the killer is a COM: named "CPU 8" (it also died by its own bomb: seat 7 says "Kendi bombası")
KWIN=1 killers kw_cpu 1920x1080 default 3 8 2 -- "wait 660,expect_bahis_text sonan_tile:3:own=0:trophy=0:label=Gökçe:killer=Vuran: CPU 8,expect_bahis_text sonan_tile:7:own=0:trophy=0:label=CPU 8:killer=Kendi bombası"
# every death by the own bomb (mode 3): "Kendi bombası" on every dead tile, the survivors none
KWIN=1 killers kw_self 1920x1080 default 2 8 3 -- "wait 660,expect_bahis_text sonan_tile:4:own=0:trophy=0:label=İlker:killer=Kendi bombası,expect_no_bahis_text sonan_tile:1:own=0:trophy=0:label=Mert:killer,expect_no_bahis_text Vuran"
# the tracker said nothing (mode 0: no killers recorded): no line, no badge form; the board as before
KWIN=1 killers kw_none 1920x1080 default 2 8 0 -- "wait 660,expect_no_bahis_text killer=,expect_no_bahis_text badge="
# phones and narrow windows: a tile of >= 110 pt keeps the line (6 clips), a smaller one carries the killer in the red badge
killers kn_6 412x915 android 5 6 1 -- "wait 660,expect_bahis_text sonan_tile:5:own=0:trophy=0:label=Çağrı:killer=Vuran: Ayşe,expect_no_bahis_text badge="
killers kn_8 412x915 android 2 8 1 -- "wait 660,expect_bahis_text sonan_tile:2:own=0:trophy=1:label=Şule:badge=Öldü ← Ayşe,expect_bahis_text sonan_tile:3:own=0:trophy=0:label=Gökçe:badge=Öldü ↺,expect_bahis_text sonan_tile:4:own=0:trophy=0:label=İlker:badge=Öldü,expect_no_bahis_text killer="
killers kn_8en 412x915 android 2 8 1 --lang en -- "wait 660,expect_bahis_text sonan_tile:2:own=0:trophy=1:label=Şule:badge=Out ← Ayşe,expect_bahis_text sonan_tile:3:own=0:trophy=0:label=Gökçe:badge=Out ↺"
killers kn_tiny 320x568 android 2 8 1 -- "wait 660,expect_bahis_text sonan_tile:4:own=0:trophy=0:label=İlker:badge=Öldü"
killers kn_land 800x360 android 2 8 1 -- "wait 660,expect_bahis_text sonan_tile:0:own=1:trophy=0:label=Ayşe"
killers kn_desk 960x720 mac 2 8 1 -- "wait 660,expect_bahis_text sonan_tile:0:own=1:trophy=0:label=Ayşe"
# a Party in a room: the killer of a guest's tile by name; the owner's own name
KWIN=1 killers kp_party 1920x1080 default 2 8 1 -- "wait 660,expect_bahis_text sonan_tile:2:own=0:trophy=0:label=Şule:killer=Vuran: Ayşe,expect_bahis_text sonan_tile:3:own=1:trophy=0:label=Gökçe:killer=Kendi bombası" match_sonan_party_room
# NAME-SEAT: a seat with no roster entry keeps the colour word (that tile only); its killer line says the colour word too
killers kf_seat0 1920x1080 default 2 8 2 -- "wait 660,expect_bahis_text sonan_tile:0:own=1:trophy=0:label=Beyaz:fallback=1,expect_bahis_text sonan_tile:1:own=0:trophy=0:label=Mert,expect_no_bahis_text label=Mert:fallback" match_sonan_noroster
# a single player's own name, a COM "CPU n"
killers ks_single 1920x1080 default 0 3 1 -- "wait 660,expect_bahis_text sonan_tile:0:own=1:trophy=0:label=,expect_bahis_text label=CPU 2,expect_bahis_text label=CPU 3" match_single
# long names are fitted, never grown (the full name is the test text; the paint is cut by p.fit)
killers kl_long 1920x1080 default 1 8 2 -- "wait 660,expect_bahis_text sonan_tile:0:own=1:trophy=0:label=Şükrü Çağlayan-Öztürk İğdırlıoğlu" match_sonan_name_long
# the same on two runs: the killers line is a function of the tracker's data alone (the multi-station gate's check)
for m in 1 2 3; do
  "$host" --headless --quiet --state match_countdown_14 --sonan-sim 600 --sonan-surv 2 --sonan-killers "$m" --frames 700 --size 1280x720 >"$out/krep_$m.a" 2>&1 || bad "krep $m a"
  "$host" --headless --quiet --state match_countdown_14 --sonan-sim 600 --sonan-surv 2 --sonan-killers "$m" --frames 700 --size 1280x720 >"$out/krep_$m.b" 2>&1 || bad "krep $m b"
  [ "$(grep 'killers \[' "$out/krep_$m.a")" = "$(grep 'killers \[' "$out/krep_$m.b")" ] || bad "krep $m: the killers differ between two runs"
  [ -n "$(grep 'killers \[' "$out/krep_$m.a")" ] || bad "krep $m: no killers line"
done
# the switch off: no killers line
"$host" --headless --state match_sonan_off --sonan-sim 600 --sonan-surv 2 --sonan-win 4 --sonan-killers 1 --frames 700 --size 1920x1080 >"$out/killers_off.log" 2>&1 || bad "killers_off: ui_host failed"
if grep -q 'killers' "$out/killers_off.log"; then bad "killers_off: a killers line although the switch is off"; fi

# [3.6 D-SAHIP-CEVAP DAR-2] the hide / show key (the host's one-frame pulse, the `sonan_hide` verb of --pad scripts): hides the narrow board and brings it
# back, the hint chip says the key on a keyboard / mouse and the pad button when a pad plays, nothing on a finger; a wide board has no hide (no effect);
# a key the player bound elsewhere (state input.sonan_hide_key "") shows no chip and does nothing
hide_run() {
  local name=$1 size=$2 plat=$3 script=$4
  shift 4
  "$host" --headless --quiet --state "${HSTATE:-match_countdown_14}" --sonan-sim 600 --sonan-surv 2 --sonan-win 4 --sonan-killers 1 --size "$size" --platform "$plat" --pads 0 "$@" --pad "$script" \
    >"$out/$name.log" 2>&1 || bad "$name: ui_host failed: $(tail -2 "$out/$name.log" | tr '\n' ' ')"
}
hide_run hk_narrow 412x915 android "device keyboard,wait 660,expect_bahis_text sonan_hide_hint:H,sonan_hide,wait 20,expect_no_bahis_text sonan_tile:,expect_bahis_text sonan_hide_hint:H,sonan_hide,wait 20,expect_bahis_text sonan_tile:0"
grep -q 'narrow board put away (key)' "$out/hk_narrow.log" && grep -q 'narrow board brought back (key)' "$out/hk_narrow.log" || bad "hk_narrow: the key did not hide and show the board: $(grep 'narrow board' "$out/hk_narrow.log" | tr '\n' ' ')"
hide_run hk_pad 412x915 android "device pad,wait 660,expect_bahis_text sonan_hide_hint:R3,sonan_hide,wait 20,expect_no_bahis_text sonan_tile:,expect_bahis_text sonan_hide_hint:R3"
hide_run hk_touch 412x915 android "device touch,wait 660,expect_no_bahis_text sonan_hide_hint,sonan_hide,wait 20,expect_no_bahis_text sonan_tile:"
hide_run hk_ps4 1920x1080 ps4 "device pad,wait 660,sonan_hide,wait 20,expect_bahis_text sonan_tile:0"   # a wide layout: no hide, the board stays
hide_run hk_ps4n 412x915 ps4 "device pad,wait 660,expect_bahis_text sonan_hide_hint:{R3}"
HSTATE=match_sonan_hide_off hide_run hk_off 412x915 android "device keyboard,wait 660,expect_no_bahis_text sonan_hide_hint,expect_bahis_text sonan_tile:0"   # the player bound the key elsewhere: no chip
hide_run hk_wide 1920x1080 default "wait 660,sonan_hide,wait 20,expect_bahis_text sonan_tile:0"
if grep -q 'narrow board' "$out/hk_wide.log" "$out/hk_ps4.log"; then bad "hk_wide: the wide board has no hide, yet the key acted"; fi

# every station: the trophy decision is a function of the winners mask alone (the same on two runs; ruling 133's digests are the gates')
for w in 0 1 2 4 8 5 255; do
  "$host" --headless --quiet --state match_countdown_14 --sonan-sim 600 --sonan-surv 2 --sonan-win "$w" --frames 700 --size 1280x720 >"$out/rep_$w.a" 2>&1 || bad "repeat $w a"
  "$host" --headless --quiet --state match_countdown_14 --sonan-sim 600 --sonan-surv 2 --sonan-win "$w" --frames 700 --size 1280x720 >"$out/rep_$w.b" 2>&1 || bad "repeat $w b"
  [ "$(grep 'trophy seats' "$out/rep_$w.a")" = "$(grep 'trophy seats' "$out/rep_$w.b")" ] || bad "repeat $w: the trophy seats differ between two runs"
done
# the switch off: no trophy (nothing is drawn, nothing logged)
"$host" --headless --state match_sonan_off --sonan-sim 600 --sonan-surv 2 --sonan-win 4 --frames 700 --size 1920x1080 >"$out/trophy_off.log" 2>&1 || bad "trophy_off: ui_host failed"
if grep -q 'trophy' "$out/trophy_off.log"; then bad "trophy_off: a trophy line although the switch is off"; fi

if [ -n "$keep" ]; then mkdir -p "$keep"; cp "$out"/*.png "$keep"/; fi
if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_sonan: OK"
