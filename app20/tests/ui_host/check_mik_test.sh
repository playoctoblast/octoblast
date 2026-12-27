#!/usr/bin/env bash
# check_mik_test.sh UI_HOST -- [3.6 MIK-TEST] Ayarlar > Sesli sohbet's microphone test. Run by check_states.sh (CTest "ui_host_states").
#   * the texts (PROPOSED, TR and EN) are in the binary;
#   * the test's button emits voice_mic_test=1 when off and =0 while it runs, by finger / click and by the pad walk, on the desktop
#     shapes, the Switch, the PS4 and Android (portrait, landscape); TR and EN;
#   * "Kendimi duyayım" emits voice_mic_test_listen (on while the test runs: =1; on with no test: the test first, then the box);
#   * in a room and with voice off the button is greyed: no action;
#   * the layout checks (48 dp targets, nothing outside its frame) on every phone size for the test's states;
#   * geometry (the focus map) on the desktop shapes and the consoles: the button and the box are inside the window, overlap no other
#     item and are reached by the d-pad walk.
set -euo pipefail
host=${1:?usage: check_mik_test.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
fail=0
n=0
bad() { echo "check_mik_test: FAIL $*" >&2; fail=1; }

for t in 'Mikrofonu dene' 'Test the microphone' 'Denemeyi bitir' 'Stop the test' 'Kendimi duyayım (kulaklıkla)' 'Hear myself (with headphones)' \
         'Konuş: çubuk oynamalı. Ses kimseye gitmez.' 'Speak: the bar should move. Nothing is sent to anyone.' \
         'Sesin geliyor: mikrofon çalışıyor.' 'Your voice comes through: the microphone works.' \
         'Mikrofon açılamadı. Takılı ve izinli olduğuna bak, sonra yeniden dene.' \
         "Couldn't access the microphone. Check that it is connected and allowed, then try again."; do
  n=$((n + 1))
  LC_ALL=C grep -aqF "$t" "$host" || bad "text not in $host: $t"
done

# [3.6 S-HAZIRLIK, Y-027] the owner's wording (14 Dec 2026): the old English line is gone
n=$((n + 1))
if LC_ALL=C grep -aqF 'The microphone could not be opened. Check that it is connected' "$host"; then bad "the old English open-failed text is still in $host"; fi

run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 o
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[sfx\]\|^\[sonan\]' | tail -2 | tr '\n' ' ')"
  fi
}
# a finger / click on the button: start from the plain board, stop while it runs; the box
for sz in 1920x1080 1280x720 1280x800 1024x576 960x720; do
  run start_$sz "$sz" "--state voice_board_v2" "wait 3,tap_item voice_mic_test,wait 2,expect_action voice_mic_test=1"
  run stop_$sz "$sz" "--state voice_board_mictest" "wait 3,tap_item voice_mic_test,wait 2,expect_action voice_mic_test=0"
  run listen_$sz "$sz" "--state voice_board_mictest" "wait 3,tap_item voice_mic_test_listen,wait 2,expect_action voice_mic_test_listen=1"
done
run listen_off 1280x720 "--state voice_board_mictest_listen_en" "wait 3,tap_item voice_mic_test_listen,wait 2,expect_action voice_mic_test_listen=0"
run listen_first 1920x1080 "--state voice_board" "wait 3,tap_item voice_mic_test_listen,wait 2,expect_action voice_mic_test_listen=1"
run start_en 1280x720 "--lang en --state voice_board_v2" "wait 3,tap_item voice_mic_test,wait 2,expect_action voice_mic_test=1"
run start_switch 1280x720 "--platform switch --state switch_voice_board_mictest" "wait 3,tap_item voice_mic_test,wait 2,expect_action voice_mic_test=0"
run start_ps4 1920x1080 "--platform ps4 --state ps4_voice_board_mictest" "wait 3,tap_item voice_mic_test,wait 2,expect_action voice_mic_test=0"
# greyed: in a room, voice off (the item is there and disabled: a finger does nothing)
grey() {   # name | state
  local o
  n=$((n + 1))
  o=$("$host" --headless --quiet --state "$2" --size 1280x720 --time 2 --pad "wait 3,tap_item voice_mic_test" 2>&1) || true
  grep -q "tap_item voice_mic_test: item disabled" <<< "$o" || bad "$1: the button is not greyed: $(echo "$o" | tail -2 | tr '\n' ' ')"
}
grey room_grey voice_board_mictest_room
grey off_grey voice_board_mictest_off
# the pad walk reaches the button and the box (A = the same action): up from "Senin sesin" (the d-pad's own order: the list, the
# button, the box, the slider)
# explicit paths (the seek helper runs out of presses on this board): Sesli sohbet's "Açık", down to "Bas-konuş / Hep açık", right
# into the next column (1024x576: "Açık" right into the list's one row)
walk0="wait 3,right,wait 2,down,wait 2,right,wait 2"
run walk_listen_1280x720 1280x720 "--state voice_board_mictest" "$walk0,expect_focus voice_mic_1,down,wait 2,down,wait 2,expect_focus voice_mic_test,down,wait 2,expect_focus voice_mic_test_listen,a,wait 2,expect_action voice_mic_test_listen=1"
run walk_listen_1920x1080 1920x1080 "--state voice_board_mictest" "$walk0,expect_focus voice_mic_1,down,wait 2,down,wait 2,down,wait 2,expect_focus voice_mic_test,down,wait 2,expect_focus voice_mic_test_listen,a,wait 2,expect_action voice_mic_test_listen=1"
run walk_listen_1024x576 1024x576 "--state voice_board_mictest" "wait 3,right,wait 2,right,wait 2,expect_focus voice_on/seg1,right,wait 2,down,wait 2,expect_focus voice_mic_test,down,wait 2,expect_focus voice_mic_test_listen,down,wait 2,expect_focus voice_mic_gain,up,wait 2,expect_focus voice_mic_test_listen,a,wait 2,expect_action voice_mic_test_listen=1"
# a roomy column (three microphones at 1920x1080): the box, then the button above it; from the list down to the button
run walk_roomy 1920x1080 "--state voice_board" "$walk0,expect_focus voice_mic_1,down,wait 2,expect_focus voice_mic_2,down,wait 2,expect_focus voice_mic_test,down,wait 2,expect_focus voice_mic_test_listen,down,wait 2,expect_focus voice_mic_gain,up,wait 2,expect_focus voice_mic_test_listen,up,wait 2,expect_focus voice_mic_test,a,wait 2,expect_action voice_mic_test=1"
# short columns (four microphones would lose a row to the box's line; a short window): with no test running there is no box,
# the button (right of the bar) is right above the slider
run walk_short_1280x720 1280x720 "--state voice_board_v2" "$walk0,expect_focus voice_mic_1,down,wait 2,down,wait 2,expect_focus voice_mic_test,down,wait 2,expect_focus voice_mic_gain,up,wait 2,expect_focus voice_mic_test,a,wait 2,expect_action voice_mic_test=1"
run walk_short_1920x1080 1920x1080 "--state voice_board_v2" "$walk0,expect_focus voice_mic_1,down,wait 2,down,wait 2,down,wait 2,expect_focus voice_mic_test,a,wait 2,expect_action voice_mic_test=1"
run walk_short_1024x576 1024x576 "--state voice_board_v2" "wait 3,right,wait 2,right,wait 2,expect_focus voice_on/seg1,right,wait 2,expect_focus voice_mic_2,down,wait 2,expect_focus voice_mic_test,down,wait 2,expect_focus voice_mic_gain,up,wait 2,expect_focus voice_mic_test,a,wait 2,expect_action voice_mic_test=1"
# the consoles (no microphone list): from the push-to-talk button of the third column down to the test's button and box
run walk_switch 1280x720 "--platform switch --state switch_voice_board_mictest" "wait 3,right,wait 2,right,wait 2,right,wait 2,expect_focus voice_pad,down,wait 2,expect_focus voice_mic_test,a,wait 2,expect_action voice_mic_test=0"
run walk_ps4 1920x1080 "--platform ps4 --state ps4_voice_board_mictest" "wait 3,right,wait 2,right,wait 2,right,wait 2,expect_focus voice_pad,down,wait 2,down,wait 2,expect_focus voice_mic_test_listen,a,wait 2,expect_action voice_mic_test_listen=0"
# [T-CILA2 MT-5] Up from "Yankıyı engelle" on the console boards: after the walk down through the test's box and "Senin sesin" it
# retraces to "Senin sesin" (the pad's own order); when the focus came from the first column's volume slider (Down from it reaches
# "Yankıyı engelle"), Up goes back there by design (the walk's crumbs, DPAD-1 D-1): that is not a bug
aec_up="wait 3,right,wait 2,right,wait 2,right,wait 2,down,wait 2,down,wait 2,down,wait 2,down,wait 2,expect_focus voice_aec,up,wait 2,expect_focus voice_mic_gain"
run aec_up_switch 1280x720 "--platform switch --state switch_voice_board_mictest" "$aec_up"
run aec_up_ps4 1920x1080 "--platform ps4 --state ps4_voice_board_mictest" "$aec_up"
run aec_from_volume_switch 1280x720 "--platform switch --state switch_voice_board" "wait 3,down,wait 2,down,wait 2,expect_focus voice_volume,down,wait 2,expect_focus voice_aec,up,wait 2,expect_focus voice_volume"
# phones: the panel scrolls (the pad walk brings the rows into view; a finger after it)
for sz in 412x915 360x800 915x412 800x360; do
  run walk_phone_$sz "$sz" "--platform android --state voice_board_v2" "wait 3,seek voice_mic_test,a,wait 2,expect_action voice_mic_test=1"
  run tap_phone_$sz "$sz" "--platform android --state voice_board_mictest" "wait 3,seek voice_mic_test_listen,wait 3,tap_item voice_mic_test_listen,wait 2,expect_action voice_mic_test_listen=1"
done
# the layout checks on every phone size
for sz in 360x800 412x915 800x360 915x412; do
  for st in voice_board_mictest voice_board_mictest_listen_en voice_board_mictest_nomic voice_board_mictest_room voice_board_mictest_off; do
    n=$((n + 1))
    if ! "$host" --quiet --headless --platform android --layout-check --frames 3 --shot "$st" "$sz" "$out/x.png" >/dev/null 2>"$out/lc.log"; then
      bad "layout $st $sz: $(head -3 "$out/lc.log" | tr '\n' ' ')"
    fi
  done
done
# geometry: the button and the box inside the window, apart from every other item, reached by the d-pad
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
for name in ("voice_mic_test", "voice_mic_test_listen"):
    it = items.get(name)
    if it is None:
        errs.append("no " + name)
        continue
    x0, y0, x1, y1 = it["rect"]
    if not it["reached"]:
        errs.append(name + " never reached by the d-pad walk")
    if x0 < 0 or x1 > w or (not it["scrolled"] and (y0 < 0 or y1 > h)):
        errs.append("%s outside the window %s" % (name, it["rect"]))
    if y1 - y0 < 28:
        errs.append("%s too small %s" % (name, it["rect"]))
    for o in d["items"]:
        if o is it or o["scrolled"] != it["scrolled"]:
            continue
        a0, b0, a1, b1 = o["rect"]
        if min(x1, a1) - max(x0, a0) > 1 and min(y1, b1) - max(y0, b0) > 1:
            errs.append("%s overlaps %s" % (name, o["name"]))
if errs:
    sys.exit("; ".join(errs))
PY
}
for sz in 1920x1080 1280x720 1280x800 1440x900 1024x576 960x720 800x600; do
  geom voice_board_mictest "$sz" mac
  geom voice_board_mictest_listen_en "$sz" mac
  geom voice_board_mictest_quiet "$sz" mac
done
geom switch_voice_board_mictest 1280x720 switch
geom switch_voice_board_mictest_nomic 1920x1080 switch
geom ps4_voice_board_mictest 1920x1080 ps4
geom ps4_voice_board_mictest 1280x720 ps4
for sz in 412x915 915x412; do geom voice_board_mictest "$sz" android; done

if [ "$fail" != 0 ]; then
  echo "check_mik_test: FAIL ($n checks)" >&2
  exit 1
fi
echo "check_mik_test: OK ($n checks)"
