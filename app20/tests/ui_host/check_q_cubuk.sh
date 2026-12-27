#!/usr/bin/env bash
# check_q_cubuk.sh UI_HOST [PICTURES_DIR] -- [3.7 Q-CUBUK] ruling 460: the touch controller on eight real screen sizes with their millimetres (iPads, an iPad mini,
# iPhones, Android phones and tablets), upright and sideways, «Sabit», «Serbest» (8 and 14 mm) and the trial variant «kaydırma», idle, held and past the start place: the touch check (every disc inside its
# rectangle, no two touching, hit zones of 48 dp, nothing of the UI in the controller's rectangles). With PICTURES_DIR: the pictures of the report.
set -euo pipefail
host=${1:?usage: check_q_cubuk.sh path/to/ui_host [pictures]}
pics=${2:-}
export SDL_VIDEODRIVER=dummy
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
# (in the pictures) name | platform | WxH upright | points per millimetre
while read -r name plat w h mm; do
  for size in "${w}x${h}" "${h}x${w}"; do
    for look in "sabit_idle:--touch-dpad 0" "sabit_held:--touch-dpad 0 --touch-stick 0.55,0" "serbest_idle:--touch-dpad 1" "serbest_down:--touch-dpad 1 --touch-stick 0,0 --touch-pivot 0.5,-0.3" \
                "serbest_right:--touch-dpad 1 --touch-stick 0.8,0 --touch-pivot 0.5,-0.3" "serbest_corner:--touch-dpad 1 --touch-stick -0.6,0.65 --touch-pivot 0.5,-0.3" "serbest14_right:--touch-tune r=14 --touch-dpad 1 --touch-stick 0.8,0 --touch-pivot 0.3,-0.2" \
                "kaydirma_idle:--touch-tune mode=drag --touch-dpad 1" "kaydirma_right:--touch-tune mode=drag --touch-dpad 1 --touch-stick 0.8,0 --touch-pivot 0.5,-0.3"; do
      n=$((n + 1))
      out="$tmp/x.png"
      [ -z "$pics" ] || { mkdir -p "$pics"; out="$pics/${name}_${size}_${look%%:*}.png"; }
      # shellcheck disable=SC2086
      if ! o=$("$host" --quiet --platform "$plat" --touch-check --pads 0 --force-party --state match --pt-per-mm "$mm" ${look#*:} --frames 3 --shot "$out" --size "$size" 2>&1); then
        echo "check_q_cubuk: FAIL $name $size ${look%%:*}: $(echo "$o" | grep -v '^\[sfx\]\|^\[sonan\]' | tail -3 | tr '\n' ' ')" >&2
        fail=1
      fi
    done
  done
done <<'EOL'
ipad11 ios 820 1136 5.197
ipad13 ios 1032 1332 5.197
ipadmini ios 744 1089 6.417
iphone17 ios 402 778 6.037
iphonese ios 375 647 6.417
androidtablet10 android 800 1280 5.9
androidtablet7 android 600 1024 6.3
redmia5 android 423 925 6.299
EOL
[ "$fail" = 0 ] || exit 1
echo "check_q_cubuk: OK ($n cases)"
