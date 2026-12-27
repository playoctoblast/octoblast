#!/usr/bin/env bash
# check_x_oda.sh UI_HOST -- [3.7 X-ODA] the room, list and event-line faults (docs/v37/X-ODA.md):
#  * H-242/H-220: in a narrow window and on a phone the room's advice and the last match's line are both drawn whole;
#  * H-228: a problem card in a short window does not lie over the seats;
#  * H-173: a tablet held sideways says "Wi-Fi bağlı değil".
#  * H-121: the FPS badge draws at most 59.8 (a guard; the count of pictures shown is app_tests x_oda_shown_fps_counts_pictures).
# Run by check_states.sh (CTest "ui_host_states").
set -euo pipefail
host=${1:?usage: check_x_oda.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_x_oda: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}
for cfg in "default:960x540" "default:800x600" "default:960x600" "android:412x915" "android:915x412"; do
  plat=${cfg%%:*}; sz=${cfg##*:}; pa=""; [ "$plat" = default ] || pa="--platform $plat"
  run lcap_live_$cfg "$sz" "$pa --state x_oda_lcap_both" "wait 4,expect_drawn_text Ping'e göre"
  run lcap_last_$cfg "$sz" "$pa --state x_oda_lcap_both" "wait 4,expect_drawn_text Öneri: 67 ms"
done
for sz in 960x540 800x600; do
  run mismatch_$sz "$sz" "--state room_build_mismatch" "wait 4,expect_fit,expect_apart,expect_drawn_text sürümler farklı"
done
run nolink_tablet 1280x800 "--platform android --state x_oda_lan_nolink" "wait 4,expect_drawn_text Wi-Fi bağlı değil"
run fps_catch_up 1280x720 "--lang en --state x_oda_fps" "wait 4,expect_drawn_text 59.8 FPS,expect_no_drawn_text 72.0 FPS"
[ "$fail" = 0 ] && echo "check_x_oda: OK ($n)" || exit 1
