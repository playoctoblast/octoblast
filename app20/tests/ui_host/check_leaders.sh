#!/usr/bin/env bash
# check_leaders.sh UI_HOST -- [3.7 W-LIDER] the "Liderlik Tablosu" board and its entry on İnternetten Oyna, by controller, keyboard and
# finger: the switch ("İstatistiklere gir"), Yenile, the column titles that sort ([3.7 X-LIDERLIK] they replace the 18 chips), a row that
# opens, "İstatistiklerimi sıfırla" (below the table) with its question (Vazgeç / Sıfırla / B), Back; every window shape of the desktop (960x540 up: [3.7 T-CILA6] ruling 361), the Switch / PS4 1280x720 and the phones (portrait and landscape).
# Each case also asks `expect_fit` (nothing leaves the window) and the cut report names no text of the board as cut. Run by check_states.sh.
set -euo pipefail
host=${1:?usage: check_leaders.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
runs=0
bad() { echo "check_leaders: FAIL $*" >&2; fail=1; }
run() {   # NAME SIZE ARGS SCRIPT
  local name=$1 size=$2 args=$3 script=$4 o
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')"
  fi
}
nocut() {   # NAME SIZE ARGS TEXT...: none of the texts may be reported cut or clipped
  local name=$1 size=$2 args=$3 o t
  shift 3
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet --frames 3 $args --size "$size" --cut-report 2>&1); then
    bad "$name ($size $args): ui_host failed"
    return
  fi
  for t in "$@"; do
    if echo "$o" | grep -a '^\[cut\]' | cut -f2 | grep -aF -- "$t" >/dev/null; then bad "$name ($size $args): cut: $t"; fi
  done
}
board() {   # SIZE ARGS: the whole board by pad / keyboard
  local sz=$1 args=$2 tag go="wait 4,down,wait 3"   # from Geri down to the switch; [3.7 T-CILASON 7] XL-3: in the widest window too
  tag=$(echo "$sz $args" | tr ' -' '__')
  run "refresh_$tag" "$sz" "$args --state leaders" "wait 4,expect_fit,seek lb_refresh,wait 3,a,wait 2,expect_action stats_refresh"
  run "toggle_$tag" "$sz" "$args --state leaders" "$go,expect_focus lb_on,a,wait 2,expect_action stats_toggle=0"
  run "toggle_on_$tag" "$sz" "$args --state leaders_sorted" "$go,expect_focus lb_on,a,wait 2,expect_action stats_toggle=1"
  # every title sorts by its own column; the sorted one is quiet; "wins" is the default order (an empty key)
  local k i=0 ks="kills deaths kd" titles="$go,down,wait 3" bottom="$go,down x26,wait 3,expect_focus lb_reset"
  case "$sz" in 412x915 | 360x800 | 390x844) ;; *) ks="$ks rate streak games" ;; esac
  for k in $ks; do
    i=$((i + 1))
    run "sort_${k}_$tag" "$sz" "$args --state leaders" "$titles,expect_no_action stats_sort,right x$i,wait 3,expect_focus sort_$k,expect_focus_visible,expect_fit,a,wait 2,expect_action stats_sort:$k"
  done
  run "sort_same_$tag" "$sz" "$args --state leaders" "$titles,expect_focus sort_wins,a,wait 2,expect_no_action stats_sort"
  run "sort_wins_$tag" "$sz" "$args --state leaders_en" "$titles,expect_focus sort_kd,expect_no_action stats_sort,left x3,wait 3,expect_focus sort_wins,a,wait 2,expect_action stats_sort:"
  # a remembered order without a column (Kumarbaz) asks for wins by itself
  run "sort_fall_$tag" "$sz" "$args --state leaders_sorted" "wait 6,expect_action stats_sort:"
  # the pad's way down and back: the switch, the titles, the first row (opens to all numbers, stays in view, closes with B)
  run "walk_$tag" "$sz" "$args --state leaders" "$titles,expect_focus sort_wins,right,wait 3,expect_focus sort_kills,down,wait 3,expect_focus row,expect_focus_visible,up,wait 3,expect_focus sort_kills,left,wait 3,up,wait 3,expect_focus lb_on"
  run "walk_up_$tag" "$sz" "$args --state leaders" "$go,right,wait 2,expect_focus lb_refresh,down,wait 3,down,wait 3,expect_focus row,down x3,up x4,wait 3,expect_no_drawn_text Mezardan,up,wait 3,expect_focus lb_refresh"
  run "open_$tag" "$sz" "$args --state leaders" "$titles,down,wait 3,expect_focus row,a,wait 4,expect_drawn_text Mezardan,expect_focus_visible,expect_focus row,expect_fit,b,wait 4,expect_no_drawn_text Mezardan,expect_no_action back,expect_focus row,b,wait 2,expect_action back"
  run "reset_yes_$tag" "$sz" "$args --state leaders" "$bottom,expect_focus_visible,a,wait 4,expect_no_action stats_reset,expect_focus lb_reset_no,expect_focus_visible,left,wait 3,expect_focus lb_reset_yes,expect_fit,expect_focus_visible,a,wait 2,expect_action stats_reset,wait 3,expect_focus lb_reset"
  run "reset_no_$tag" "$sz" "$args --state leaders" "$bottom,a,wait 4,expect_focus lb_reset_no,a,wait 4,expect_no_action stats_reset,expect_focus lb_reset"
  run "reset_b_$tag" "$sz" "$args --state leaders" "$bottom,a,wait 4,b,wait 4,expect_no_action back,expect_focus lb_reset,b,wait 2,expect_action back"
  run "back_$tag" "$sz" "$args --state leaders" "wait 4,b,wait 2,expect_action back"
  run "busy_$tag" "$sz" "$args --state leaders_busy" "wait 4,expect_fit"
  for st in leaders_en leaders_loading leaders_empty leaders_off leaders_failed leaders_reset_done leaders_long; do
    run "${st}_$tag" "$sz" "$args --state $st" "wait 4,expect_fit"
  done
  run "entry_$tag" "$sz" "$args --state internet_leaders" "wait 4,seek leaders_open,wait 3,a,wait 2,expect_action navigate=15"
}
for sz in 960x540 960x720 1280x720 1920x1080; do board "$sz" ""; done
board 1280x720 "--platform switch"
board 1280x720 "--platform ps4"
for sz in 360x800 412x915 915x412; do board "$sz" "--platform android"; done
board 390x844 "--platform ios"
board 800x1280 "--platform android"
# a finger: the entry, a row, the switch
for sz in 412x915 915x412; do
  run "tap_entry_$sz" "$sz" "--platform android --state internet_leaders" "wait 4,seek leaders_open,wait 3,tap_item leaders_open,wait 3,expect_action navigate=15"
  run "tap_on_$sz" "$sz" "--platform android --state leaders" "wait 4,tap_item lb_on,wait 3,expect_action stats_toggle=0"
  run "tap_sort_$sz" "$sz" "--platform android --state leaders" "wait 4,tap_item sort_deaths,wait 3,expect_action stats_sort:deaths"
  run "tap_row_$sz" "$sz" "--platform android --state leaders" "wait 4,tap_item row,wait 4,expect_drawn_text Mezardan,expect_fit"
done
# nothing cut: the board's own texts on the smallest desktop window and the phones, Turkish and English
for spec in "960x540 " "412x915 --platform android" "360x800 --platform android" "915x412 --platform android" "800x360 --platform android" "800x1280 --platform android" "390x844 --platform ios" \
  "1280x720 --platform switch" "1280x720 --platform ps4"; do
  set -- $spec
  sz=$1
  shift
  nocut "cut_tr_$sz" "$sz" "$* --state leaders" "Liderlik Tablosu" "İstatistiklere gir" "İstatistiklerimi sıfırla" "Açıkken bu cihazda" "Senin satırların" "Oyuncu" "Galib" "Patlatma" "Ölüm" "P/Ö" "Oran" "Seri" "Oyun"
  nocut "cut_en_$sz" "$sz" "$* --state leaders_en --lang en" "Leaderboard" "Join the statistics" "Reset my statistics" "While on, internet" "Your rows" "Player" "Wins" "Kills" "Deaths" "K/D" "Win rate" "Best streak" "Games"
  # the longest names and 5-digit numbers: a name may end in an ellipsis; a number never
  nocut "cut_long_$sz" "$sz" "$* --state leaders_long" "99999" "88888" "12345" "45678" "34567" "54321" "1.32" "100%" "Oyuncu" "Galib" "Patlatma" "Ölüm" "P/Ö"
  nocut "cut_inet_$sz" "$sz" "$* --state internet_leaders" "Liderlik"
done
if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_leaders: OK ($runs runs)"
