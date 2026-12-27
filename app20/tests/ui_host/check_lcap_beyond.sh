#!/usr/bin/env bash
# check_lcap_beyond.sh UI_HOST -- [3.6 B-ONAY-278, ruling 278] the owner's advice line when no ceiling is enough ("<limit> ms bile yetmez: en
# yükseğe çıkar" / "Even <limit> ms is not enough: set the highest"): the room's own limit (83 ms for a server bound of L 5, 150 ms for L 9), and
# the line is drawn WHOLE (not cut with "...") on every layout where the normal advice line ("Ping'e göre: 117 ms, tavan 50 ms: yükselt") is.
# The old long line ("... 150 ms bile yetmez, tavan 50 ms: yükselt") was cut in the wide room and on phones in English.
set -euo pipefail
host=${1:?usage: check_lcap_beyond.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
runs=0
both=0
configs="default:960x540 default:800x500 default:960x600 default:1280x720 default:1920x1080 switch:1280x720 switch:1920x1080 ps4:1920x1080 ps4:1280x720 ps4:960x540 android:360x800 android:412x915 android:800x1280 android:800x360 android:915x412 android:1280x800"
drawn() {   # STATE PLATFORM SIZE TEXT -> 0 when the text is drawn whole
  local st=$1 plat=$2 sz=$3 txt=$4 pa=(--platform "$2")
  [ "$plat" = default ] && pa=()
  "$host" --headless --quiet ${pa[@]+"${pa[@]}"} --size "$sz" --time 2 --state "$st" --pad "wait 6,expect_drawn_text $txt" >/dev/null 2>&1
}
for cfg in $configs; do
  plat=${cfg%%:*}; sz=${cfg##*:}
  for lang in "" "_en"; do
    if [ -z "$lang" ]; then normal="tavan 50 ms: yükselt"; limit_tr=1; else normal="ceiling 50 ms: raise it"; limit_tr=0; fi
    for tag in 150 83; do
      runs=$((runs + 1))
      if [ "$limit_tr" = 1 ]; then want="$tag ms bile yetmez: en yükseğe çıkar"; else want="Even $tag ms is not enough: set the highest"; fi
      if drawn "room_lcap_raise$lang" "$plat" "$sz" "$normal"; then
        both=$((both + 1))
        drawn "room_lcap_beyond_$tag$lang" "$plat" "$sz" "$want" || { echo "check_lcap_beyond: FAIL beyond line not whole: $plat $sz room_lcap_beyond_$tag$lang" >&2; fail=1; }
      fi
    done
  done
done
if [ "$fail" -ne 0 ]; then echo "check_lcap_beyond: FAIL ($runs runs)" >&2; exit 1; fi
echo "check_lcap_beyond: OK ($runs runs, the normal line whole in $both of them and the beyond line whole in each of those)"
