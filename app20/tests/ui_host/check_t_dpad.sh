#!/usr/bin/env bash
# check_t_dpad.sh UI_HOST [SHOT_DIR] -- [3.7 T-DPAD] the floating d-pad option (rulings 358, 359; docs/v37/T-DPAD.md).
#   * the texts (PROPOSED, TR and EN) are in the binary;
#   * Kontroller > Dokunmatik tuşlar: the "Yön tuşu" segments emit set_touch_dpad=1 (Serbest) from Sabit and =0 (Sabit) from Serbest, by
#     finger and by the pad walk, on Android portrait / landscape / tablet and the iPhone; TR and EN;
#   * the layout check (48 dp targets, nothing outside its frame, labels inside their items) of the board in both states on every phone size;
#   * a match with the floating stick, idle (the faint home ring) and held (the pad under the pivot): the touch check (nothing of the UI in the
#     controller's rectangles) on every mobile layout;
#   * with SHOT_DIR: the pictures for the report (portrait, landscape, tablet; TR and EN; the row in both states, the ring idle and held).
set -euo pipefail
host=${1:?usage: check_t_dpad.sh path/to/ui_host [shot_dir]}
shots=${2:-}
export SDL_VIDEODRIVER=dummy
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
fail=0
n=0
bad() { echo "check_t_dpad: FAIL $*" >&2; fail=1; }

# (the shortest labels, «Sabit» / "Fixed" / "D-pad", may be built from immediates by the compiler: the board shots and the taps cover them)
for t in 'Yön tuşu' 'Serbest' 'Floating' 'Serbest: dokunduğun yer yön tuşunun merkezi olur.' \
         "Floating: where you touch becomes the d-pad's centre."; do
  n=$((n + 1))
  LC_ALL=C grep -aqF "$t" "$host" || bad "text not in $host: $t"
done

run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 o
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[sfx\]\|^\[sonan\]' | tail -2 | tr '\n' ' ')"
  fi
}
check() {   # name | size | ui_host args (a layout / touch check of one frame)
  local name=$1 size=$2 args=$3 o
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --quiet $args --frames 3 --shot "$out/x.png" --size "$size" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[sfx\]\|^\[sonan\]' | tail -3 | tr '\n' ' ')"
  fi
}

# the row: a finger on Serbest from Sabit, on Sabit from Serbest (the value, never a toggle)
for sz in 360x800 412x915 800x1280 800x360 915x412; do
  run tap_float_$sz "$sz" "--platform android --state controls" "wait 3,seek touch_dpad/seg1,wait 3,tap_item touch_dpad/seg1,wait 2,expect_action set_touch_dpad=1"
  run tap_fixed_$sz "$sz" "--platform android --state controls --touch-dpad 1" "wait 3,seek touch_dpad/seg0,wait 3,tap_item touch_dpad/seg0,wait 2,expect_action set_touch_dpad=0"
done
run tap_float_en 412x915 "--platform android --lang en --state controls" "wait 3,seek touch_dpad/seg1,wait 3,tap_item touch_dpad/seg1,wait 2,expect_action set_touch_dpad=1"
run tap_float_ios 393x852 "--platform ios --state controls" "wait 3,seek touch_dpad/seg1,wait 3,tap_item touch_dpad/seg1,wait 2,expect_action set_touch_dpad=1"
# the pad walk reaches the segments (A = the same action)
run walk_float 412x915 "--platform android --state controls" "wait 3,seek touch_dpad/seg1,wait 3,expect_focus touch_dpad/seg1,a,wait 2,expect_action set_touch_dpad=1"
run walk_fixed 800x360 "--platform android --state controls --touch-dpad 1" "wait 3,seek touch_dpad/seg0,wait 3,expect_focus touch_dpad/seg0,a,wait 2,expect_action set_touch_dpad=0"
# [3.7 Q-IOS5] a tablet held sideways has the wide board: its ninth row "Dokunmatik tuşlar" opens the same rows, by finger and by pad;
# no vibration row on a device without a motor; no such row on the other platforms
for pl in ios android; do
  for sz in 1180x820 1024x768 1280x800; do
    run wide_tap "$sz" "--platform $pl --state controls" "wait 3,tap_item ctrl_touch,wait 5,tap_item touch_dpad/seg1,wait 3,expect_action set_touch_dpad=1,tap_item touch_mode/seg2,wait 3,expect_action set_touch_mode=2"
    run wide_back "$sz" "--platform $pl --state controls --touch-dpad 1" "wait 3,tap_item ctrl_touch,wait 5,tap_item touch_dpad/seg0,wait 3,expect_action set_touch_dpad=0,tap_item ctrl_p2,wait 4,tap_item ctrl_default"
    run wide_walk "$sz" "--platform $pl --pads 1 --state controls" "wait 3,seek ctrl_touch,wait 3,a,wait 5,seek touch_dpad/seg1,wait 3,expect_focus touch_dpad/seg1,a,wait 3,expect_action set_touch_dpad=1,up,wait 3,expect_focus touch_mode/seg2,a,wait 3,expect_action set_touch_mode=2"
  done
done
for pl in mac windows switch; do
  n=$((n + 1))
  "$host" --headless --quiet --platform $pl --size 1280x800 --state controls --pad "wait 3,tap_item ctrl_touch" >/dev/null 2>&1 && bad "the touch row exists on $pl"
done
# the layout check of the board, both states, TR and EN
for sz in 360x800 412x915 800x1280 800x360 915x412; do
  for d in 0 1; do
    check layout_${d}_$sz "$sz" "--platform android --layout-check --state controls --touch-dpad $d"
    check layout_en_${d}_$sz "$sz" "--platform android --layout-check --lang en --state controls --touch-dpad $d"
  done
done
check layout_ios 393x852 "--platform ios --layout-check --state controls --touch-dpad 1"
# a match with the floating stick: idle and held, the touch check on every mobile layout
for sz in 360x800 412x915 800x1280 800x360 915x412 1280x800; do
  check touch_idle_$sz "$sz" "--platform android --touch-check --pads 0 --force-party --state match --touch-dpad 1"
  check touch_held_$sz "$sz" "--platform android --touch-check --pads 0 --force-party --state match --touch-dpad 1 --touch-stick 0.55,0 --touch-pivot 0.6,-0.4"
done

if [ -n "$shots" ]; then
  mkdir -p "$shots"
  shot() {   # file | size | args
    local f=$1 size=$2 args=$3
    n=$((n + 1))
    # shellcheck disable=SC2086
    "$host" --quiet $args --frames 3 --shot "$shots/$f.png" --size "$size" >/dev/null 2>&1 || bad "shot $f"
  }
  for lang in tr en; do
    for sz in 412x915 915x412 800x1280; do
      shot controls_sabit_${lang}_$sz "$sz" "--platform android --lang $lang --state controls --touch-dpad 0"
      shot controls_serbest_${lang}_$sz "$sz" "--platform android --lang $lang --state controls --touch-dpad 1"
      shot match_serbest_idle_${lang}_$sz "$sz" "--platform android --lang $lang --pads 0 --state match --touch-dpad 1"
      shot match_serbest_held_${lang}_$sz "$sz" "--platform android --lang $lang --pads 0 --state match --touch-dpad 1 --touch-stick 0.55,-0.1 --touch-pivot 0.7,-0.5"
      shot match_sabit_held_${lang}_$sz "$sz" "--platform android --lang $lang --pads 0 --state match --touch-dpad 0 --touch-stick 0.55,-0.1"
    done
  done
fi

if [ "$fail" -ne 0 ]; then
  echo "check_t_dpad: FAIL ($n checks)"
  exit 1
fi
echo "check_t_dpad: OK ($n checks)"
