#!/usr/bin/env bash
# check_t_cila3.sh UI_HOST -- [3.7 T-CILA3] the polish round 3 (docs/v37/T-CILA3.md):
#   KI-10  Tekrarlar with the "Sunucuya gönder" column: the rows take two lines (the buttons under the info) instead of squeezing the
#          room column: no two texts overlap, the room name and "Gönderildi" are drawn whole, the share button still sends
#   K-4    the smallest home page with the event line: everything inside the window ([3.7 T-CILA6] ruling 361: the desktop minimum is
#          960x540 now and the question line stays: check_t_cila6.sh checks it too)
#   K-5    a 4:3 replay window too short for the 34-point move: the TEKRAR pill and the FPS badge do not overlap (texts apart)
#   REV-1  the short Party card: the pad's name joins the device line
#   MT-3   the short microphone column while the test runs: the running note is drawn under the list when it has the room
# Negative control: against the v37/int ui_host (cd2001fa) the groups KI-10, K-4, REV-1 and MT-3 fail (the report lists how).
set -euo pipefail
host=${1:?usage: check_t_cila3.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_t_cila3: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}

# ── KI-10: Tekrarlar with the share column ──
for sz in 1280x720 1024x576 960x600; do
  run ki10_tr_$sz "$sz" "--state replays_share" "expect replays,wait 4,expect_apart,expect_drawn_text Ayşe'nin odası,expect_drawn_text Gönderildi,expect_drawn_text Süre"
  run ki10_en_$sz "$sz" "--state replays_share --lang en" "expect replays,wait 4,expect_apart,expect_drawn_text Ayşe'nin odası,expect_drawn_text Sent"
  run ki10_send_$sz "$sz" "--state replays_share" "expect replays,wait 4,tap_item rp_share_0,wait 2,expect_action replay_share"
done
# the same board without the column is the one-line row it was (the room name is cut there at 960 px, as before)
run ki10_noshare_1280x720 1280x720 "--state replays_video" "expect replays,wait 4,expect_apart"

# ── K-4: the smallest (960x540, T-CILA6) home page with the event line ──
for st in home_events home_events_soon; do
  run k4_$st 960x540 "--state $st" "wait 6,expect_fit"
  run k4_${st}_en 960x540 "--state $st --lang en" "wait 6,expect_fit"
done

# ── K-5: a short 4:3 replay window with the FPS counter on ──
for st in match_replay_highlights match_replay_prev; do
  run k5_$st 800x600 "--state $st --fps-counter" "wait 4,expect_apart"
done

# ── REV-1: the short Party card names the pad ──
for sz in 1024x576 960x600; do
  run rev1_$sz "$sz" "--state party" "wait 4,expect_apart,expect_drawn_text 2. kontrolcü · Xbox"
done

# ── MT-3: the running note in the short microphone column ──
for sz in 1024x576 960x600; do
  run mt3_$sz "$sz" "--state voice_board_mictest" "wait 4,expect_apart,expect_drawn_text Sesin geliyor"
done

if [ "$fail" != 0 ]; then
  exit 1
fi
echo "check_t_cila3: $n cases OK"
