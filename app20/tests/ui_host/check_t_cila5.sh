#!/usr/bin/env bash
# check_t_cila5.sh UI_HOST -- [3.7 T-CILA5] the owner-approved texts (docs/v37/T-CILA5.md):
#   346/347  the version line's network layer (Hakkında): "ağ v2" / "network v2" (current layer), "ağ v1" / "network v1" (old layer);
#            never "temiz ağ" / "clean network" / "eski ağ" / "old network" any more
#   333      Kontroller: the Son An key's English hint is «Hide / show the board» (keyboard and pad rows; Turkish unchanged)
#   V-EKRAN-1  the English Oyun Karnesi says "1 time" (not "1 times"), "1 item", "1 player", "1 bomb", "1 step", "1 round, 2 players"
#   P317-SLOT0 the Parti board's P1 named "Oyuncu 1" reads "Player 1" in the English UI (Turkish keeps "Oyuncu 1")
# Negative control: against the v37/int ui_host (688003c5) every group fails (the old names, the old hint, "1 times", "Oyuncu 1").
set -euo pipefail
host=${1:?usage: check_t_cila5.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
# the states by path: a ui_host built from another tree (the negative control) reads this tree's fixtures
S=$(cd "$(dirname "$0")/states" && pwd)
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_t_cila5: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}

old_tr="expect_no_drawn_text temiz ağ,expect_no_drawn_text eski ağ"
old_en="expect_no_drawn_text clean network,expect_no_drawn_text old network"
for sz in 1280x720 1024x576; do
  # ── 346/347: the layer's name on Hakkında ──
  run v2_test_tr_$sz "$sz" "--state $S/about_layer_v2_test.json" "wait 4,expect_drawn_text (TEST · ağ v2),$old_tr"
  run v2_test_en_$sz "$sz" "--state $S/about_layer_v2_test.json --lang en" "wait 4,expect_drawn_text (TEST · network v2),$old_en"
  run v1_tr_$sz "$sz" "--state $S/about_layer_v1.json" "wait 4,expect_drawn_text (ağ v1),expect_no_drawn_text TEST ·,$old_tr"
  run v1_en_$sz "$sz" "--state $S/about_layer_v1.json --lang en" "wait 4,expect_drawn_text (network v1),$old_en"
  run v1_test_tr_$sz "$sz" "--state $S/about_layer_v1_test.json" "wait 4,expect_drawn_text (TEST · ağ v1),$old_tr"
  run v1_test_en_$sz "$sz" "--state $S/about_layer_v1_test.json --lang en" "wait 4,expect_drawn_text (TEST · network v1),$old_en"
  # ── 333: the Son An hint in English ──
  run k1_en_$sz "$sz" "--state $S/controls_p1_keyboard.json --lang en" "wait 4,expect_drawn_text Hide / show the board,expect_no_drawn_text Last Moment"
  run k1_pad_en_$sz "$sz" "--state $S/controls_p1_pad.json --lang en" "wait 4,expect_drawn_text Hide / show the board,expect_no_drawn_text Last Moment"
  run k1_tr_$sz "$sz" "--state $S/controls_p1_keyboard.json" "wait 4,expect_drawn_text Panoyu gizle / göster"
  # ── V-EKRAN-1: the singular in the English game report ──
  run karne_en_$sz "$sz" "--state $S/match_karne_ones.json --lang en" \
    "wait 4,expect_drawn_text 1 round,expect_no_drawn_text 1 rounds,expect_drawn_text 1 time,expect_no_drawn_text 1 times,expect_drawn_text 1 item,expect_no_drawn_text 1 items,expect_drawn_text 1 player,expect_no_drawn_text 1 players,expect_drawn_text 1 bomb,expect_no_drawn_text 1 bombs,expect_drawn_text 1 step,expect_no_drawn_text 1 steps"
  run karne_tr_$sz "$sz" "--state $S/match_karne_ones.json" "wait 4,expect_drawn_text 1 tur,expect_drawn_text 1 kez,expect_drawn_text 1 eşya,expect_drawn_text 1 kişi,expect_drawn_text 1 bomba,expect_drawn_text 1 adım"
  # the 8-player card: "Shot from the grave" and "Throw combo" have 1 there (the V-EKRAN screenshot); the plural stays for more
  run karne8_en_$sz "$sz" "--state $S/match_karne.json --lang en" "wait 4,expect_drawn_text 1 time,expect_no_drawn_text 1 times,expect_drawn_text 3 times"
  # ── P317-SLOT0: P1's "Oyuncu 1" ──
  run slot0_en_$sz "$sz" "--state $S/party_host_default_name.json --lang en" "wait 4,expect_drawn_text Player 1,expect_no_drawn_text Oyuncu 1,expect_drawn_text Player 4"
  run slot0_tr_$sz "$sz" "--state $S/party_host_default_name.json" "wait 4,expect_drawn_text Oyuncu 1,expect_no_drawn_text Player 1"
done

if [ "$fail" != 0 ]; then
  exit 1
fi
echo "check_t_cila5: $n cases OK"
