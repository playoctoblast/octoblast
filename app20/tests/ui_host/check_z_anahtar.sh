#!/usr/bin/env bash
# check_z_anahtar.sh UI_HOST [PICTURES_DIR] -- [3.7 Z-ANAHTAR] the player's own Claude key (docs/v37/Z-ANAHTAR.md):
#   * Ayarlar has the row "Spiker" and it opens the page; a console and a build without the feature have neither;
#   * the page: «Yapıştır», typing + «Kaydet», «Dene», «Sil» with its question, B closes the question first, the sentences on the cost and on where the key is;
#   * TR and EN, the desktop sizes down to 800x600, phones upright and sideways, tablets: every control inside the window, 48 dp on touch;
#   * a typed key is never printed.
# With PICTURES_DIR it also writes a picture of every window and size.
set -euo pipefail
host=${1:?usage: check_z_anahtar.sh path/to/ui_host [pictures dir]}
pics=${2:-}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
bad() { echo "check_z_anahtar: FAIL $1" >&2; fail=1; }
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1) || bad "$name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')"
}
fits() {   # `only`: Ayarlar's other rows have their own checks (check_mobile_layout.sh, check_fit.sh); here the row and its neighbours
  local name=$1 size=$2 args=$3 script=$4 only=${5:-} out what="outside the frame"
  n=$((n + 1))
  case " $args " in *" --platform "*) what="under 48 dp\|outside the frame" ;; esac
  # shellcheck disable=SC2086
  out=$("$host" --headless $args --layout-check --size "$size" --time 2 --pad "$script,layout_now" 2>&1 || true)
  if ! grep -q "layout-check" <<< "$out"; then bad "$name ($size $args): no layout check"; fi
  if [ -n "$only" ]; then out=$(grep -E ": ($only) " <<< "$out" || true); fi
  if grep "layout-check" <<< "$out" | grep -q "$what"; then bad "$name ($size $args): $(grep "$what" <<< "$out" | sed -n 1,3p | tr '\n' ' ')"; fi
}
st=$(dirname "$0")/states
desk="1280x720 960x720 800x600 960x540 1024x576 1920x1080"
phone="412x915 360x800 915x412 800x360"
tablet="1180x820 820x1180 1024x768"
for sz in $desk $phone $tablet; do
  pf=""
  case " $phone $tablet " in *" $sz "*) pf="--platform android" ;; esac
  # by the d-pad; the long list of a phone held sideways is more than `seek` walks: its rows one by one
  go="seek to_own_key,a,wait 3"
  case "$sz" in 915x412|800x360) go="$(printf 'down,wait 2,%.0s' {1..15})a,wait 3" ;; esac
  for lang in "" "--lang en"; do
    if [ -z "$lang" ]; then pays="own_key:Ücretini kendi Claude hesabın öder."; safe="bizim sunucumuza gönderilmez."
    else pays="own_key:Your own Claude account pays."; safe="it is never sent to our server."; fi
    run "open_$sz$lang" "$sz" "$pf $lang --state $st/settings_own_key.json" "wait 3,$go,expect_action navigate=17"
    run "paste_$sz$lang" "$sz" "$pf $lang --state $st/own_key.json" "wait 3,expect_bahis_text $pays,expect_bahis_text $safe,tap_item own_key_paste,expect_action own_key_paste"
    run "try_$sz$lang" "$sz" "$pf $lang --state $st/own_key_here.json" "wait 3,tap_item own_key_check,expect_action own_key_check"
    run "erase_$sz$lang" "$sz" "$pf $lang --state $st/own_key_here.json" "wait 3,tap_item own_key_erase,wait 2,tap_item own_key_erase_yes,expect_action own_key_erase"
    for s in own_key own_key_here own_key_checking own_key_locked settings_own_key; do
      only=""
      [ $s = settings_own_key ] && only="to_own_key|to_voice|to_adv|quit_app"
      fits "fit_$s" "$sz" "$pf $lang --state $st/$s.json" "wait 3" "$only"
      if [ -n "$pics" ]; then
        mkdir -p "$pics"
        l=${lang#--lang }
        # shellcheck disable=SC2086
        "$host" --headless --quiet $pf $lang --state "$st/$s.json" --size "$sz" --time 2 --pad "wait 3,shot $pics/${s}_${sz}_${l:-tr}.png" > /dev/null 2>&1 || true
      fi
    done
  done
done
run keep 1280x720 "--state $st/own_key_here.json" "wait 3,seek own_key_erase,a,wait 2,b,wait 2,seek own_key_check,a,expect_action own_key_check"
for sw in "--platform switch" "--platform ps4"; do
  n=$((n + 1))
  # shellcheck disable=SC2086
  if "$host" --headless --quiet $sw --state "$st/settings.json" --size 1280x720 --time 2 --pad "wait 3,tap_item to_own_key" > /dev/null 2>&1; then bad "the row is there on a console ($sw)"; fi
done
echo "check_z_anahtar: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
