#!/usr/bin/env bash
# check_speed.sh UI_HOST -- [3.5 HIZ-KAPI] the speed-test card by controller / keyboard, and Gelişmiş's entry: every stage, wide / narrow / small / full HD.
# Controls: "b1" (the first button, default focus), "b2" (the second one); Gelişmiş: "speed". Actions: speed_start, speed_cancel, speed_close, speed_ask.
set -euo pipefail
host=${1:?usage: check_speed.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_speed: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
for sz in 1280x720 960x720 800x600 1920x1080; do
  run offer_start_$sz "$sz" "--state speed_offer" "wait 4,expect_focus b1,a,wait 2,expect_action speed_start"
  run offer_later_$sz "$sz" "--state speed_offer" "wait 4,right,wait 3,expect_focus b2,a,wait 2,expect_action speed_close"
  run offer_back_$sz "$sz" "--state speed_offer_server" "wait 4,b,wait 2,expect_action speed_close"
  run offer_failed_$sz "$sz" "--state speed_offer_failed" "wait 4,expect_focus b1,a,wait 2,expect_action speed_start"
  run running_cancel_$sz "$sz" "--state speed_running" "wait 4,expect_focus b1,a,wait 2,expect_action speed_cancel"
  run running_back_$sz "$sz" "--state speed_running_measuring" "wait 4,b,wait 2,expect_action speed_cancel"
  run pass_ok_$sz "$sz" "--state speed_pass" "wait 4,expect_focus b1,a,wait 2,expect_action speed_close"
  run fail_again_$sz "$sz" "--state speed_fail" "wait 4,expect_focus b1,a,wait 2,expect_action speed_start"
  run fail_close_$sz "$sz" "--state speed_fail" "wait 4,right,wait 3,a,wait 2,expect_action speed_close"
  run error_again_$sz "$sz" "--state speed_error" "wait 4,expect_focus b1,a,wait 2,expect_action speed_start"
  run entry_$sz "$sz" "--state advanced_speed" "wait 4,seek speed,wait 3,expect_focus speed,a,wait 2,expect_action speed_ask"
  run entry_never_$sz "$sz" "--state advanced_speed_never" "wait 4,seek speed,wait 3,expect_focus speed,a,wait 2,expect_action speed_ask"
done
# phones: portrait and landscape (the mobile layouts of Gelişmiş and the same card)
for spec in "android 412x915" "android 915x412" "ios 390x844"; do
  set -- $spec
  run m_offer_$1_$2 "$2" "--platform $1 --state speed_offer" "wait 4,expect_focus b1,a,wait 2,expect_action speed_start"
  run m_fail_$1_$2 "$2" "--platform $1 --state speed_fail" "wait 4,right,wait 3,a,wait 2,expect_action speed_close"
  run m_entry_$1_$2 "$2" "--platform $1 --state advanced_speed" "wait 4,seek speed,wait 3,expect_focus speed,a,wait 2,expect_action speed_ask"
done
# the Switch and the PS4 are exempt: no entry in Gelişmiş (the state has no "available")
for plat in switch ps4; do
  out=$("$host" --headless --quiet --platform $plat --state advanced --size 1280x720 --time 2 --pad "wait 4,seek speed" 2>&1 || true)
  if grep -q 'seek\] speed ok' <<< "$out"; then
    echo "check_speed: FAIL ${plat}_no_entry: the exempt platform shows the speed test" >&2
    fail=1
  fi
done
if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_speed: OK"
