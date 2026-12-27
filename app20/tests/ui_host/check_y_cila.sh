#!/usr/bin/env bash
# check_y_cila.sh UI_HOST -- [3.7 Y-CILA] the sprint Y polish (docs/v37/Y-CILA.md). Run by check_states.sh.
#   Y-MOB-4  an upright tablet shows The Result's card in ONE column when every row fits at its least step (two half-filled columns left an
#            empty half page); a short area that cannot hold them in one column keeps two (600x800); a phone held upright: one column
#            and its scroll, as before (TR and EN)
#   Y-MOB-5  an 800x360 phone in landscape with a two-line last-match line: the ceiling box takes its compact form, so "Turbo bomba" is in
#            sight without scrolling (owner; the member's shorter box is never scrolled either; TR and EN); 915x412 keeps the full form;
#            every control 48 dp (layout check); portrait keeps its own box (TR and EN)
# Base and new screenshots: the job folder's shots/base and shots/new (report §3).
set -euo pipefail
host=${1:?usage: check_y_cila.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
bad() {
  echo "check_y_cila: FAIL $1: $2" >&2
  fail=1
}
run() {
  local name=$1 args=$2 size=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size)" "$(echo "$out" | grep -v '^\[sonan' | tail -2 | tr '\n' ' ')"
  fi
}
layout() {
  local plat=$1 st=$2 sz=$3 lang=$4 out
  n=$((n + 1))
  if ! out=$("$host" --quiet --headless --platform "$plat" --lang "$lang" --layout-check --frames 3 --shot "$st" "$sz" "$tmp/x.png" 2>&1 >/dev/null); then
    bad "layout $plat $st $sz $lang" "$(echo "$out" | sed -n 1,3p | tr '\n' ' ')"
  fi
}

# ── Y-MOB-4 ──
for lang in tr en; do
  run "karne_tablet_one_col_$lang" "--platform android --lang $lang --state match_karne" 768x1024 "wait 3,expect_bahis_text karne:over:1,expect_no_bahis_text karne:over:1:scroll,expect_no_bahis_text karne:over:2,expect_fit"
done
run karne_tablet_kumarbaz "--platform android --state match_karne_kahin" 768x1024 "wait 3,expect_bahis_text karne:over:1,expect_no_bahis_text karne:over:1:scroll,expect_drawn_text Kumarbaz"
run karne_tablet_big "--platform android --state match_karne" 800x1280 "wait 3,expect_bahis_text karne:over:1,expect_no_bahis_text karne:over:1:scroll,expect_fit"
# a window wide enough for two columns but too short for one: two columns stay
run karne_wide_short_two_col "--platform android --state match_karne" 600x800 "wait 3,expect_bahis_text karne:over:2,expect_fit"
# a phone held upright: one column as before (it scrolls: 17 rows do not fit), TR and EN
for lang in tr en; do
  run "karne_phone_portrait_$lang" "--platform android --lang $lang --state match_karne" 412x915 "wait 3,expect_bahis_text karne:over:1,expect_no_bahis_text karne:over:2,expect_fit"
done

# ── Y-MOB-5 ──
for lang in tr en; do
  # [3.7 X-ODA H-242] with a live advice AND a last match the compact box keeps the cells and the switch in sight and scrolls to the second line
  run "lcap_compact_host_$lang" "--platform android --lang $lang --state y_mobil_room_lcap_host" 800x360 "wait 3,expect_bahis_text room_lcap:scroll"
  # the member's box has no cells to tap (the choices as text): it fits in either form, never scrolled
  run "lcap_member_$lang" "--platform android --lang $lang --state y_mobil_room_lcap_member" 800x360 "wait 3,expect_no_bahis_text room_lcap:scroll,expect_fit"
  layout android y_mobil_room_lcap_host 800x360 "$lang"
done
# [3.7 X-ODA] no "expect_clear chat_show" here: the last match's line is under "Turbo bomba" in the scroll area, clipped above the chat
# button, and the recorder of expect_clear does not know the clip (picture in docs/v37/X-ODA.md)
run lcap_compact_turbo "--platform android --state y_mobil_room_lcap_host" 800x360 "wait 3,expect_drawn_text Turbo bomba,expect_clear turbo_room"
run lcap_compact_chat "--platform android --state y_mobil_room_lcap_host" 800x360 "wait 3,tap_item chat_show,wait 3,expect_no_drawn_text Gecikme"
run lcap_full_big "--platform android --state y_mobil_room_lcap_host" 915x412 "wait 3,expect_bahis_text room_lcap:fit,expect_drawn_text Turbo bomba,expect_fit"
# portrait keeps its own box (the compact form is the landscape column's only), TR and EN
for lang in tr en; do
  run "lcap_portrait_$lang" "--platform android --lang $lang --state y_mobil_room_lcap_host" 412x915 "wait 3,expect_no_bahis_text room_lcap:compact,expect_no_bahis_text room_lcap:scroll,expect_fit"
done

if [ "$fail" -ne 0 ]; then
  echo "check_y_cila: FAILED ($n cases)" >&2
  exit 1
fi
echo "check_y_cila: ok ($n cases)"
