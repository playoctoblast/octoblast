#!/usr/bin/env bash
# check_ses_ayri.sh UI_HOST -- [3.5 SES-AYRI-1] Ayarlar > Ses "Müzik" / "Efektler" (the game's music and its effects, 0..100 %).
# Run by check_states.sh (CTest "ui_host_states"; a script, so app20/CMakeLists.txt stays untouched).
#   geometry  the desktop window shapes that decide the panel's rhythm (1920x1080, 1280x800 and 1280x720 with the TEST channel's "Ses
#             seti" row), the Switch (1280x720, with and without that row), Android (412x915, 800x360) and the iPhone 15
#             (393x852): both sliders are drawn, enabled, reached by the controller walk, inside the window (or in the phone board's
#             scroll area), overlap no other item, and sit in order under "Ses seviyesi" (desktop / Switch: above "Menü sesleri");
#             every Android size (360x800, 412x915, 800x360, 915x412, 800x1280) and the iPhone pass --layout-check (48 dp targets,
#             every text inside the frame and inside its item); TR and EN, sound off. The other desktop sizes (1440x900, 1024x768,
#             960x720, 960x600) by the pad walk (960x600 cuts the board's lower panels in the stock layout as well: no fit rule there)
#   pad       the d-pad (the keyboard's arrows take the same path: widgets.cpp claim_left_right) walks volume -> Müzik -> Efektler and
#             back, right / left step 5 % and emit set_music_volume / set_effects_volume at once (the session applies it while the
#             slider moves, as the game volume's)
#   touch     a sideways finger drag on a phone sets the value, a vertical one scrolls and does not; a tap sets it where the finger lay
set -euo pipefail
host=${1:?usage: check_ses_ayri.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
fail=0
runs=0
bad() { echo "check_ses_ayri: FAIL $*" >&2; fail=1; }

# geom STATE SIZE PLATFORM [extra]: the focus map of the board, then the rules above
geom() {
  local st=$1 sz=$2 plat=$3
  shift 3
  runs=$((runs + 1))
  local tag="${st}_${sz}_${plat}"
  if ! "$host" --headless --quiet --platform "$plat" --state "$st" --size "$sz" --focus-map "$out/$tag" "$@" >"$out/$tag.log" 2>&1; then
    bad "$tag: ui_host failed: $(tail -2 "$out/$tag.log" | tr '\n' ' ')"
    return
  fi
  python3 -I - "$out/$tag.json" "$plat" <<'PY' || bad "$tag: geometry"
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
plat = sys.argv[2]
w, h = d["size"]
items = {}
for it in d["items"]:
    items.setdefault(it["name"], it)
errs = []
for n in ("volume", "music_volume", "effects_volume"):
    if n not in items:
        errs.append("no item " + n)
if errs:
    sys.exit("; ".join(errs))
mu, ef, vo = items["music_volume"], items["effects_volume"], items["volume"]
for it in (mu, ef):
    x0, y0, x1, y1 = it["rect"]
    if not it["enabled"]:
        errs.append(it["name"] + " disabled")
    if not it["reached"]:
        errs.append(it["name"] + " never reached by the d-pad walk")
    if x0 < 0 or x1 > w or (not it["scrolled"] and (y0 < 0 or y1 > h)):
        errs.append("%s outside the window %s" % (it["name"], it["rect"]))
    if x1 - x0 < 120:
        errs.append("%s too narrow %s" % (it["name"], it["rect"]))
    for o in d["items"]:
        if o is it or o["name"] in (it["name"],) or o["scrolled"] != it["scrolled"]:
            continue
        a0, b0, a1, b1 = o["rect"]
        if a0 < x1 - 1 and x0 + 1 < a1 and b0 < y1 - 1 and y0 + 1 < b1 and not (a0 <= x0 and b0 <= y0 and a1 >= x1 and b1 >= y1):
            errs.append("%s overlaps %s %s" % (it["name"], o["name"], o["rect"]))
if not (vo["rect"][3] <= mu["rect"][1] + 1 and mu["rect"][3] <= ef["rect"][1] + 1):
    errs.append("order volume %s, music %s, effects %s" % (vo["rect"], mu["rect"], ef["rect"]))
ms = [it for it in d["items"] if it["name"].startswith("menu_sounds")]
if ms and not ms[0]["scrolled"] and min(m["rect"][1] for m in ms) < ef["rect"][3] - 1:
    errs.append("menu_sounds %s above the effects row %s" % (ms[0]["rect"], ef["rect"]))
sys.exit("; ".join(errs) if errs else 0)
PY
}

# the focus-map walk explores the whole board (~20 s a run): the window shapes that decide the layout (roomy, the tight 1280x720 and
# 1280x800 TEST rhythm, the narrowest desktop), the rest of the desktop sizes by the pad walk below
geom settings_mix 1920x1080 mac
geom settings_mix_test 1280x800 mac
for st in settings_mix settings_mix_off_en settings_mix_test; do geom "$st" 1280x720 mac; done
for st in settings_mix settings_mix_test; do geom "$st" 1280x720 switch; done
for sz in 412x915 800x360; do geom settings_mix "$sz" android; done
geom settings_mix 393x852 ios
for sz in 360x800 412x915 800x360 915x412 800x1280; do
  for st in settings_mix settings_mix_off_en; do
    runs=$((runs + 1))
    "$host" --quiet --platform android --layout-check --frames 3 --shot "$st" "$sz" "$out/lc.png" >"$out/lc.log" 2>"$out/lc.err" ||
      bad "layout-check $st $sz android: $(head -3 "$out/lc.err" | tr '\n' ' ')"
  done
done
runs=$((runs + 1))
"$host" --quiet --platform ios --layout-check --frames 3 --shot settings_mix 393x852 "$out/lc.png" >"$out/lc.log" 2>"$out/lc.err" ||
  bad "layout-check settings_mix 393x852 ios: $(head -3 "$out/lc.err" | tr '\n' ' ')"

# pad NAME SIZE ARGS SCRIPT [regexp]: a scripted run; the output must match the regexp (default: nothing more than exit 0)
pad() {
  local name=$1 size=$2 args=$3 script=$4 want=${5:--} o
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')"
    return
  fi
  if [ "$want" != "-" ] && ! grep -Eq "$want" <<< "$o"; then bad "$name ($size $args): output lacks /$want/"; fi
}

walk="wait 4,seek music_volume,wait 3,expect_focus music_volume,right,wait 3,expect_action set_music_volume=45,left,wait 3,expect_action set_music_volume=40,down,wait 3,expect_focus effects_volume,right,wait 3,expect_action set_effects_volume=5,up,wait 3,expect_focus music_volume,up,wait 3,expect_focus volume,down,down,wait 3,expect_focus effects_volume"
for sz in 1920x1080 1440x900 1280x800 1280x720 1024x768 960x720 960x600; do pad "walk_$sz" "$sz" "--state settings_mix_test" "$walk"; done
pad walk_switch 1280x720 "--platform switch --state settings_mix" "$walk"
pad walk_android 412x915 "--platform android --state settings_mix" "$walk"
# no step past the ends: 0 % and left stays 0 (no action), 100 % and right stays 100
pad ends 1280x720 "--state settings_mix" "wait 4,seek effects_volume,wait 3,left,wait 3,expect_no_action set_effects_volume,seek volume,wait 3,down,down,wait 3,expect_focus effects_volume"
pad ends_full 1280x720 "--state settings" "wait 4,seek music_volume,wait 3,right,wait 3,expect_no_action set_music_volume"
# touch: sideways drag sets, vertical drag scrolls (phone), a tap sets where the finger lay (every platform)
pad touch_hdrag 360x800 "--platform android --state settings_mix" "wait 4,drag_item music_volume 60 0,wait 4,expect_action set_music_volume"
pad touch_vdrag 360x800 "--platform android --state settings_mix" "wait 4,drag_item effects_volume 0 -120,wait 4,expect_no_action set_effects_volume"
pad touch_tap_desktop 1280x720 "--state settings_mix" "wait 4,tap_item effects_volume,wait 4,expect_action set_effects_volume"
pad touch_tap_switch 1280x720 "--platform switch --state settings_mix" "wait 4,tap_item effects_volume,wait 4,expect_action set_effects_volume"

if [ "$fail" -ne 0 ]; then
  echo "check_ses_ayri: FAIL ($runs runs)" >&2
  exit 1
fi
echo "check_ses_ayri: OK ($runs runs: geometry on desktop, Switch, Android, iOS; pad / keys / touch)"
