#!/usr/bin/env bash
# check_t_cila4.sh UI_HOST -- [3.7 T-CILA4] the owner-approved texts (docs/v37/T-CILA4.md):
#   310  Kontroller: the Son An key's hint is «Panoyu gizle / göster», whole at 1280x720 and 1024x576 (P1's keyboard and pad rows;
#        960x600 cut it until T-CILA7 fixed K1-960: check_t_cila7.sh)
#   312  İnternetten Oyna: the 3.1 server's row reads "Eski sürüm sunucu" / "Old version server", no version number (the row itself is
#        made by the app: app_tests t_cila4_*; these are the drawn fixtures)
#   317  English UI: a guest the servers name "Oyuncu N" reads "Player N" on the room's seat cards, the Parti board, the match's
#        player rows and the rename card's empty field; the Turkish UI keeps "Oyuncu N"
# Negative control: against the v37/int ui_host (9b7e395c) the groups 310 (the old long hint) and 317 fail.
set -euo pipefail
host=${1:?usage: check_t_cila4.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_t_cila4: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}

# ── 310: the short Son An hint ──
for sz in 1280x720 1024x576; do
  run k1_$sz "$sz" "--state controls_p1_keyboard" "wait 4,expect_drawn_text Panoyu gizle / göster,expect_no_drawn_text Son An panosunu"
  run k1_pad_$sz "$sz" "--state controls_p1_pad" "wait 4,expect_drawn_text Panoyu gizle / göster,expect_no_drawn_text Son An panosunu"
done

# ── 312: the old server's row ──
for sz in 1280x720 1024x576; do
  run old_tr_$sz "$sz" "--state internet_old_server" "wait 4,expect_drawn_text Eski sürüm sunucu,expect_no_drawn_text (3.1),expect_apart"
  run old_en_$sz "$sz" "--state internet_old_server_en" "wait 4,expect_drawn_text Old version server,expect_no_drawn_text Eski sürüm,expect_apart"
done

# ── 317: "Player N" in English ──
for sz in 1280x720 1024x576; do
  run p317_room_en_$sz "$sz" "--state room_guest_names_en" "wait 4,expect_drawn_text Player 3,expect_no_drawn_text Oyuncu 3"
  run p317_room_tr_$sz "$sz" "--state room_guest_names" "wait 4,expect_drawn_text Oyuncu 3,expect_no_drawn_text Player 3"
  run p317_party_en_$sz "$sz" "--state party_guest_names --lang en" "wait 4,expect_drawn_text Player 4,expect_no_drawn_text Oyuncu 4"
  run p317_party_tr_$sz "$sz" "--state party_guest_names" "wait 4,expect_drawn_text Oyuncu 4"
  run p317_match_en_$sz "$sz" "--state match_party_room --lang en" "wait 4,expect_drawn_text Player 2,expect_no_drawn_text Oyuncu 2"
  run p317_match_tr_$sz "$sz" "--state match_party_room" "wait 4,expect_drawn_text Oyuncu 2"
done
run p317_entry_en 1280x720 "--state party_guest_entry_en" "wait 4,expect_no_drawn_text Oyuncu"

if [ "$fail" != 0 ]; then
  exit 1
fi
echo "check_t_cila4: $n cases OK"
