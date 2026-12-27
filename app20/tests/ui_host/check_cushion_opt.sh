#!/usr/bin/env bash
# check_cushion_opt.sh UI_HOST -- [3.5 KUCUK-2, ruling 243] Gelişmiş > "Yetişme payı" (2 kare = default | 4 kare): the highest level of the late-fill
# catch-up's cushion on this device. Run by check_states.sh (CTest "ui_host_states").
# [3.5 KUCUK-3] four choices in one row: cell 0..3 = 0 (kapalı) | 1 kare | 2 kare (önerilen) | 4 kare; every cell on every shape below emits its own
# value (0, 1, 4, 2: never a toggle), from the states with 0, 1, 2 and 4 stored.
#   * the cells ("cushion/seg0".."seg3") are reached by the controller walk from Geri on every window shape (the desktop's
#     three-column layout from 1280x720 up with the row in its own panel under "İnternet sunucusu", the one-column scrolling layout where the
#     three panels do not fit; a problem card above the panels leaves the row out for as long as it is up), the Switch, Android and the iPhone sizes; an A press emits
#     set_late_cushion_max=4 / =2 (the value, never a toggle); TR and EN;
#   * geometry (the focus map): both cells enabled, inside the window (or in the scroll area), overlapping no other item, 48 dp on phones
#     (--layout-check on every Android size), the panel under "İnternet sunucusu" ends above the strip of the save location;
#   * a settings file with 4 draws "4 kare" selected (the state advanced_cushion4).
set -euo pipefail
host=${1:?usage: check_cushion_opt.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
fail=0
n=0
bad() { echo "check_cushion_opt: FAIL $*" >&2; fail=1; }

# [3.5 KUCUK-4, ruling 259] the helper line is exactly the owner's sentence (TR and EN) and the three sentences it replaced are gone
# (the texts are compiled into the binary as they are drawn; LC_ALL=C: byte match of the UTF-8)
help_tr='Yetişme payı kötü bağlantıda takılmaları azaltır, tuş gecikmesi ekler.'
help_en='Catch-up margin reduces stutter on a bad connection and adds key delay.'
n=$((n + 1))
LC_ALL=C grep -aqF "$help_tr" "$host" || bad "helper TR not in $host: $help_tr"
n=$((n + 1))
LC_ALL=C grep -aqF "$help_en" "$host" || bad "helper EN not in $host: $help_en"
n=$((n + 1))
if LC_ALL=C grep -aqF "Kötü bağlantıda takılma azalır" "$host" || LC_ALL=C grep -aqF "Fewer stutters on a bad connection" "$host"; then
  bad "the old helper line (KUCUK-2 / KUCUK-3) is still in $host"
fi

run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 o
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[sfx\]\|^\[sonan\]' | tail -2 | tr '\n' ' ')"
  fi
}
# the pad walk (seek presses the d-pad towards the item from Geri; A confirms): where the greedy walk finds its way (the common shapes, the Switch, the
# phones); the robot of the geometry check below presses the d-pad from EVERY item on every shape and says whether the cells were reached
# [KUCUK-3] into the row at its right end, then cell by cell to the left: 4, 2, 1, 0, and back to 2 (the greedy seek from Geri does not always find
# a cell in the middle of a row first; from the next cell it is one press)
walk="wait 3,seek cushion/seg3,a,wait 2,expect_action set_late_cushion_max=4,seek cushion/seg2,a,wait 2,expect_action set_late_cushion_max=2,seek cushion/seg1,a,wait 2,expect_action set_late_cushion_max=1,seek cushion/seg0,a,wait 2,expect_action set_late_cushion_max=0,seek cushion/seg1,seek cushion/seg2,a,wait 2,expect_action set_late_cushion_max=2"
for sz in 1280x720 1280x800 1024x768 960x720 1024x576 800x600 640x480; do
  run walk_$sz "$sz" "--state advanced" "$walk"
done
run walk_en_1280x720 1280x720 "--lang en --state advanced" "$walk"
run walk_en_800x600 800x600 "--lang en --state advanced" "$walk"
# (with a problem card above the panels the three-column layout stays and leaves the row out: the card is transient, check_cila2_ui keeps the version line on screen)
run walk_switch 1280x720 "--platform switch --state advanced" "$walk"
for sz in 412x915 915x412 360x800 800x360; do
  run walk_phone_$sz "$sz" "--platform android --state advanced" "$walk"
done
run walk_ios 393x852 "--platform ios --state advanced" "$walk"
# a tap / click on a cell emits the value (never a toggle) in the three-column layout (the one-column one scrolls: the pad walk above covers it);
# the same state with 4 stored: a tap on the other cell gives 2
tap="wait 3,tap_item cushion/seg3,wait 2,expect_action set_late_cushion_max=4,tap_item cushion/seg0,wait 2,expect_action set_late_cushion_max=0,tap_item cushion/seg1,wait 2,expect_action set_late_cushion_max=1,tap_item cushion/seg2,wait 2,expect_action set_late_cushion_max=2"
for sz in 1920x1080 1280x720 1280x800 1440x900; do
  run tap_$sz "$sz" "--state advanced" "$tap"
  run tap_en_$sz "$sz" "--lang en --state advanced" "$tap"
done
run tap_switch_1080 1920x1080 "--platform switch --state advanced" "$tap"
run tap_from4 1280x720 "--state advanced_cushion4" "wait 3,tap_item cushion/seg2,wait 2,expect_action set_late_cushion_max=2"
run tap_from4_en 1280x720 "--state advanced_cushion4_en" "wait 3,tap_item cushion/seg2,wait 2,expect_action set_late_cushion_max=2"
# [KUCUK-3] from a stored 0 / 1: the other cells give their values (a pad A on the chosen cell emits nothing: it is already set)
for v in 0 1; do
  for st in advanced_cushion$v advanced_cushion${v}_en; do
    run tap_from_$st 1280x720 "--state $st" "wait 3,tap_item cushion/seg3,wait 2,expect_action set_late_cushion_max=4,tap_item cushion/seg2,wait 2,expect_action set_late_cushion_max=2"
    run walk_from_$st 412x915 "--platform android --state $st" "wait 3,seek cushion/seg3,a,wait 2,expect_action set_late_cushion_max=4,seek cushion/seg2,seek cushion/seg1,seek cushion/seg0,a,wait 2,expect_action set_late_cushion_max=0,seek cushion/seg1,a,wait 2,expect_action set_late_cushion_max=1"
  done
done
# the layout checks (48 dp targets, nothing outside its frame) on every phone size
for sz in 360x800 412x915 800x360 915x412; do
  for st in advanced_cushion4 advanced_cushion0 advanced_cushion1_en; do   # [KUCUK-3] the chosen name beside the label or on its own line
    n=$((n + 1))
    if ! "$host" --quiet --headless --platform android --layout-check --frames 3 --shot "$st" "$sz" "$out/x.png" >/dev/null 2>"$out/lc.log"; then
      bad "layout $st $sz: $(head -3 "$out/lc.log" | tr '\n' ' ')"
    fi
  done
done
# geometry on the desktop window shapes: the cells are enabled, inside the window, and overlap no other item
geom() {
  local st=$1 sz=$2 plat=$3 tag="g_${1}_${2}_${3}"
  n=$((n + 1))
  if ! "$host" --headless --quiet --platform "$plat" --state "$st" --size "$sz" --focus-map "$out/$tag" >"$out/$tag.log" 2>&1; then
    bad "$tag: ui_host failed: $(tail -2 "$out/$tag.log" | tr '\n' ' ')"
    return
  fi
  python3 -I - "$out/$tag.json" <<'PY' || bad "$tag: geometry"
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
w, h = d["size"]
items = {}
for it in d["items"]:
    items.setdefault(it["name"], it)
errs = []
cells = [items.get("cushion/seg%d" % i) for i in range(4)]   # [KUCUK-3] four
if None in cells:
    sys.exit("no cushion cells")
for it in cells:
    x0, y0, x1, y1 = it["rect"]
    if not it["enabled"]:
        errs.append(it["name"] + " disabled")
    if not it["reached"]:
        errs.append(it["name"] + " never reached by the d-pad walk")
    if x0 < 0 or x1 > w or (not it["scrolled"] and (y0 < 0 or y1 > h)):
        errs.append("%s outside the window %s" % (it["name"], it["rect"]))
    if x1 - x0 < 60 or y1 - y0 < 28:   # [KUCUK-3] four cells share the row (bare numbers where the names do not fit)
        errs.append("%s too small %s" % (it["name"], it["rect"]))
    for o in d["items"]:
        if o is it or o["scrolled"] != it["scrolled"] or o["name"].startswith("cushion/"):
            continue
        a0, b0, a1, b1 = o["rect"]
        if min(x1, a1) - max(x0, a0) > 1 and min(y1, b1) - max(y0, b0) > 1:
            errs.append("%s overlaps %s" % (it["name"], o["name"]))
for a, b in zip(cells, cells[1:]):   # one row, left to right in the order 0 1 2 4
    c0, c1 = a["rect"], b["rect"]
    if abs(c0[1] - c1[1]) > 1 or c1[0] < c0[2] - 1:
        errs.append("the cells are not side by side in one row %s %s" % (c0, c1))
if errs:
    sys.exit("; ".join(errs))
PY
}
for sz in 1920x1080 1280x720 1280x800 1440x900 1024x576 960x720; do geom advanced "$sz" mac; done
geom advanced 1920x1080 switch
geom advanced 1280x720 switch
geom advanced 800x600 mac
for sz in 412x915 915x412; do geom advanced "$sz" android; done
# [KUCUK-3] English, the other stored values, the heights where the three-column layout starts, the narrowest phone
for sz in 1280x720 1280x704 1280x712 1366x768 960x720; do geom advanced_cushion1_en "$sz" mac; geom advanced_cushion0 "$sz" mac; done
geom advanced_cushion4_en 1280x720 switch
for sz in 360x800 800x360; do geom advanced_cushion1_en "$sz" android; done
[ "$fail" = 0 ] && echo "check_cushion_opt: OK ($n)" || exit 1
