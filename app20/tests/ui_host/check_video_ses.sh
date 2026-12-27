#!/usr/bin/env bash
# check_video_ses.sh UI_HOST -- [3.5 VIDEO-SES] the "Videoya çevir" dialog's own "Müzik" / "Efektler" sliders (0..100, the exported
# video's sound only). Run by check_states.sh (CTest "ui_host_states").
#   geometry  every desktop window shape the dialog is checked at (960x540 dense layout, 1024x600, 1280x720, 1280x800, 1366x768,
#             1440x900, 1920x1080; TR and EN): both sliders are drawn, enabled, reached by the controller walk, inside the window,
#             wide enough, overlap no other item, and sit between "Çerçeve" and the buttons, in order; the buttons stay inside the window
#   pad       Başla -> Efektler -> Müzik -> Çerçeve -> Görüntü filtresi and back; left / right step 5 %; nothing is emitted until Başla
#             (the value carries 100 - music in bits 12.., 100 - effects in bits 19..: ui_input.h video_export_value);
#             100 / 100 = the VIDEO-CERCEVE value; 0 / 0; the dialog opens at 100 / 100 EVERY time (moved, İptal, reopened; also after
#             Başla and a second opening); no step past 0 / 100
#   mouse     a click on a slider sets it where it lay and nothing else is emitted
#   absent    the platforms without the export (Android, iOS, Switch): no dialog, no sliders
set -euo pipefail
host=${1:?usage: check_video_ses.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
fail=0
runs=0
bad() { echo "check_video_ses: FAIL $*" >&2; fail=1; }

# geom SIZE LANG: the focus map of the open dialog, then the rules above
geom() {
  local sz=$1 lang=$2
  runs=$((runs + 1))
  local tag="${sz}_${lang}"
  if ! "$host" --headless --quiet --lang "$lang" --state replays_video --size "$sz" --pad "expect replays,right,right,a,wait 2" \
        --focus-map "$out/$tag" >"$out/$tag.log" 2>&1; then
    bad "$tag: ui_host failed: $(grep -v '^\[sfx\]' "$out/$tag.log" | tail -2 | tr '\n' ' ')"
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
need = ("video_filter/seg0", "video_frame/seg0", "video_quality/seg0", "video_quality/seg1", "video_music", "video_effects", "rp_video_cancel", "rp_video_go")
for n in need:
    if n not in items:
        errs.append("no item " + n)
if errs:
    sys.exit("; ".join(errs))
mu, ef = items["video_music"], items["video_effects"]
for n in need:
    it = items[n]
    x0, y0, x1, y1 = it["rect"]
    if not it["enabled"]:
        errs.append(n + " disabled")
    if not it["reached"]:
        errs.append(n + " never reached by the d-pad walk")
    if x0 < 0 or x1 > w or y0 < 0 or y1 > h:
        errs.append("%s outside the window %s" % (n, it["rect"]))
for it in (mu, ef):
    x0, y0, x1, y1 = it["rect"]
    if x1 - x0 < 120:
        errs.append("%s too narrow %s" % (it["name"], it["rect"]))
    for o in d["items"]:
        if o is it or o["name"] == it["name"]:
            continue
        a0, b0, a1, b1 = o["rect"]
        if a0 < x1 - 1 and x0 + 1 < a1 and b0 < y1 - 1 and y0 + 1 < b1:
            errs.append("%s overlaps %s %s" % (it["name"], o["name"], o["rect"]))
fr = items["video_frame/seg0"]["rect"]
go = items["rp_video_go"]["rect"]
if not (fr[3] <= mu["rect"][1] + 1 and mu["rect"][3] <= ef["rect"][1] + 1 and ef["rect"][3] <= go[1] + 1):
    errs.append("order frame %s, music %s, effects %s, Başla %s" % (fr, mu["rect"], ef["rect"], go))
sys.exit("; ".join(errs) if errs else 0)
PY
}
for sz in 960x540 1024x600 1280x720 1280x800 1366x768 1440x900 1920x1080; do geom "$sz" tr; done
for sz in 960x540 1280x720; do geom "$sz" en; done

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
L4="left,left,left,left"            # -20 %
L10="left,left,left,left,left,left,left,left,left,left"
L20="$L10,$L10"
L22="$L20,left,left"
# padv NAME SIZE ARGS SCRIPT BASE MUSIC EFFECTS: the same, then the last emitted replay_export's value is decoded: the filter / frame
# bits must be BASE and the sliders MUSIC / EFFECTS, give or take ONE 5 % step each (ui_host's pad swallows the first d-pad step it
# sends to a slider it has just reached: N presses give N-1 steps in most walks, N in some; the sliders' own widget is the
# Ayarlar one, whose exact stepping check_ses_ayri.sh covers)
padv() {
  local name=$1 size=$2 args=$3 script=$4 base=$5 wm=$6 we=$7 o v
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')"
    return
  fi
  v=$(echo "$o" | sed -n 's/.*\[action\] replay_export .*value=\([0-9]*\).*/\1/p' | tail -1)
  if [ -z "$v" ]; then bad "$name ($size): no replay_export action"; return; fi
  local m=$((100 - ((v >> 12) & 127))) e=$((100 - ((v >> 19) & 127)))
  if [ $((v & 0xFFF)) -ne "$base" ] || [ "$m" -lt "$wm" ] || [ "$m" -gt $((wm + 5)) ] || [ "$e" -lt "$we" ] || [ "$e" -gt $((we + 5)) ]; then
    bad "$name ($size): value $v = filter/frame $((v & 0xFFF)) music $m effects $e, wanted $base / $wm / $we (+0..5)"
  fi
}
states="$(cd "$(dirname "$0")" && pwd)/states"
open="expect replays,right,right,a,wait 2"
# seek, then expect_focus before the first key: the harness's first key after a seek would otherwise be lost (as check_ses_ayri.sh)
SM="seek video_music,wait 3,expect_focus video_music"
SE="seek video_effects,wait 3,expect_focus video_effects"
# the default dialog: xBRZ (1) + framed (0x10) + the dialog flag (0x100) = 273 (the sliders ride above bit 12: ui_input.h)
for sz in 1280x720 960x540 1920x1080; do
  # the walk: Başla up to Efektler, Müzik, Çerçeve, Görüntü filtresi, and down again to Başla (the walk's own return memory)
  pad "walk_$sz" "$sz" "--state replays_video" "$open,up,expect_focus video_effects,up,expect_focus video_music,up,expect_focus video_quality/seg0,up,expect_focus video_frame/seg0,up,expect_focus video_filter/seg0,down,down,down,down,down,expect_focus rp_video_go"
  padv "values_$sz" "$sz" "--state replays_video" "$open,$SM,$L4,wait 1,$SE,$L10,wait 1,expect_no_action replay_export,seek rp_video_go,wait 1,a,wait 1" 273 80 50
  padv "zero_$sz" "$sz" "--state replays_video" "$open,$SM,$L22,wait 1,$SE,$L22,wait 1,seek rp_video_go,wait 1,a,wait 1" 273 0 0
  # moved, İptal, reopened: back to 100 / 100 (nothing of the moved values is kept)
  pad "reopen_$sz" "$sz" "--state replays_video" "$open,$SM,$L10,$SE,$L10,seek rp_video_cancel,wait 1,a,wait 2,expect_no_action replay_export,expect_focus rp_video_0,a,wait 2,seek rp_video_go,wait 1,a,expect_action replay_export=273"
  pad "reopen_b_$sz" "$sz" "--state replays_video" "$open,$SM,$L10,b,wait 2,expect_focus rp_video_0,a,wait 2,seek rp_video_go,wait 1,a,expect_action replay_export=273"
  # moved, Başla, opened a second time: 100 / 100 again
  padv "again_$sz" "$sz" "--state replays_video" "$open,$SM,$L10,seek rp_video_go,wait 1,a,wait 2,seek rp_video_0,wait 1,a,wait 2,seek rp_video_go,wait 1,a,wait 1" 273 100 100
done
# no step past the ends: 100 % and right stays 100; 0 % and left stays 0
padv ends 1280x720 "--state replays_video" "$open,$SM,right,wait 1,expect_no_action replay_export,$L22,left,left,wait 1,seek rp_video_go,wait 1,a,wait 1" 273 0 100
# a click: where it lay (the slider's own rule); no export until Başla
pad click 1920x1080 "--state replays_video" "wait 2,expect replays,tap_item rp_video_0,wait 2,tap_item video_effects,wait 1,expect_no_action replay_export,tap_item rp_video_go,wait 1,expect_action replay_export"
# the remembered filter / frame (CRT, none) still start the dialog; the sliders follow nothing: 100 / 100
padv remembered 1280x720 "--state $states/replays_video_prefs.json" "$open,$SM,$L4,wait 1,seek rp_video_go,wait 1,a,wait 1" 258 80 100
pad remembered_default 1280x720 "--state $states/replays_video_prefs.json" "$open,$SM,left,b,wait 2,a,wait 2,seek rp_video_go,wait 1,a,expect_action replay_export=258"
# the platforms without the export: no dialog (nothing to open, no slider item)
for spec in "switch 1280x720"; do   # [3.7 P-TELEFON] the phones have it now (ruling 419): check_p_telefon.sh
  set -- $spec
  runs=$((runs + 1))
  if ! "$host" --headless --quiet --platform "$1" --state replays_video --size "$2" --pad "wait 3,expect_no_bahis_text Videoya çevir" >"$out/abs.log" 2>&1; then
    bad "absent $1: $(grep -v '^\[sfx\]' "$out/abs.log" | tail -2 | tr '\n' ' ')"
  fi
  runs=$((runs + 1))
  "$host" --headless --quiet --platform "$1" --state replays_video --size "$2" --focus-map "$out/abs_$1" >"$out/abs.log" 2>&1 || true
  if [ -f "$out/abs_$1.json" ] && grep -q '"video_music"' "$out/abs_$1.json"; then bad "absent $1: a Müzik slider of the dialog is present"; fi
done

if [ "$fail" -ne 0 ]; then
  echo "check_video_ses: FAIL ($runs runs)" >&2
  exit 1
fi
echo "check_video_ses: OK ($runs runs: geometry on 7 desktop shapes, pad / click, remembered choice, absent platform)"
