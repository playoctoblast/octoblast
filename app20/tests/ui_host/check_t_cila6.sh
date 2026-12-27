#!/usr/bin/env bash
# check_t_cila6.sh UI_HOST -- [3.7 T-CILA6] the polish round 6 (docs/v37/T-CILA6.md):
#   361      the desktop window's minimum is 960x540 (was 640x400): home (with and without the event line: the question line is back),
#            Tekrarlar (local, share column, Sunucu tab), Parti, Sesli sohbet, the room and the room list fit at 960x540, TR and EN
#   355      an upload finished on another screen: the toast «Tekrar sunucuya gönderildi.» / «The replay was sent to the server.»
#   PLURAL   the English replay lists say "1 round" / "1 player" (never "1 rounds" / "1 players"), the bets "1 pt" (never "1 pts")
#   356      İzle on the room list of every platform that watches; the watcher's waiting card (the next round's state) fits on each
# Negative control (expected, not run in T-CILA6: no base ui_host was built): against the v37/int ui_host (611f658c) the home cases
# with the event line (no question line), the plural cases and the waiting card's new line would fail.
set -euo pipefail
host=${1:?usage: check_t_cila6.sh path/to/ui_host}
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
    echo "check_t_cila6: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}

# ── 361: the 960x540 minimum ──
for st in home home_events home_events_soon; do
  run min_${st}_tr 960x540 "--state $st" "wait 6,expect_fit,expect_apart,expect_drawn_text Nasıl oynamak istersin?"
  run min_${st}_en 960x540 "--state $st --lang en" "wait 6,expect_fit,expect_apart,expect_drawn_text How do you want to play?"
done
for st in replays replays_share replays_server party party_8 voice_board voice_board_v2 room room_internet internet internet_watch; do
  run min_${st}_tr 960x540 "--state $st" "wait 6,expect_fit"
  run min_${st}_en 960x540 "--state $st --lang en" "wait 6,expect_fit"
done

# ── 355: the upload toast ──
for sz in 1280x720 960x540; do
  run toast_tr_$sz "$sz" "--state $S/t_cila6_home_upload_toast.json" "wait 4,expect_drawn_text Tekrar sunucuya gönderildi."
  run toast_en_$sz "$sz" "--state $S/t_cila6_home_upload_toast.json --lang en" "wait 4,expect_drawn_text The replay was sent to the server."
done

# ── PLURAL: the replay lists and the bets ──
for sz in 1280x720 960x540; do
  run round1_en_$sz "$sz" "--state $S/t_cila6_replays_one_round.json --lang en" "expect replays,wait 4,expect_drawn_text 1 round,expect_no_drawn_text 1 rounds,expect_drawn_text 3 rounds"
  run round1_tr_$sz "$sz" "--state $S/t_cila6_replays_one_round.json" "expect replays,wait 4,expect_drawn_text 1 tur,expect_drawn_text 3 tur"
  run player1_en_$sz "$sz" "--state $S/t_cila6_replays_server_one_player.json --lang en" "expect replays,wait 4,expect_drawn_text 1 player,expect_no_drawn_text 1 players,expect_drawn_text 2 players"
  run player1_tr_$sz "$sz" "--state $S/t_cila6_replays_server_one_player.json" "expect replays,wait 4,expect_drawn_text 1 oyuncu,expect_drawn_text 2 oyuncu"
done
run pt1_en "1280x720" "--state $S/t_cila6_bahis_one_pt.json --lang en" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,ds 0 right 3,wait 2,expect_bahis_text Your pick: Şule · 1 pt,expect_no_bahis_text 1 pts"
run pt1_tr "1280x720" "--state $S/t_cila6_bahis_one_pt.json" "expect match,wait 3,clock 1.0,wait 2,ds 0 right 3,ds 0 right 3,wait 2,expect_bahis_text Seçimin: Şule · 1 puan"

# ── 356: İzle on every platform that watches, and the waiting card of a watcher of a running match (the card's line wraps in the
# right panel: its first words are checked, and the old line's words are gone) ──
run izle_desktop 960x540 "--state internet_watch" "wait 8,expect_drawn_text İzle,expect_fit"
run izle_switch 1280x720 "--state internet_watch_switch" "wait 8,expect_drawn_text İzle,expect_fit"
run izle_android_l 915x412 "--state $S/t_cila6_internet_watch_running_android.json" "wait 8,expect_drawn_text İzle,expect_fit"
run izle_android_p 412x915 "--state $S/t_cila6_internet_watch_running_android.json" "wait 8,expect_drawn_text İzle,expect_fit"
run izle_ios_p 390x844 "--state $S/t_cila6_internet_watch_running_ios.json" "wait 8,expect_drawn_text İzle,expect_fit"
for spec in "960x540 " "1280x720 --platform switch" "915x412 --platform android" "412x915 --platform android" "390x844 --platform ios"; do
  sz=${spec%% *}
  pa=${spec#* }
  tag=$(echo "$sz$pa" | tr -c 'a-zA-Z0-9' '_')
  run wait_tr_$tag "$sz" "--state $S/t_cila6_watch_round_wait.json $pa" "wait 6,expect_drawn_text Sonraki tur,expect_no_drawn_text baştan hızla"
  run wait_en_$tag "$sz" "--state $S/t_cila6_watch_round_wait.json --lang en $pa" "wait 6,expect_drawn_text You start watching,expect_no_drawn_text replayed fast"
done

if [ "$fail" != 0 ]; then
  exit 1
fi
echo "check_t_cila6: $n cases OK"
