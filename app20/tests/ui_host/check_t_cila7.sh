#!/usr/bin/env bash
# check_t_cila7.sh UI_HOST -- [3.7 T-CILA7] small leftovers of sprint T (docs/v37/T-CILA7.md):
#   K1-960  Kontroller at the 960-point desktop window (960x540 minimum, 960x600): the Son An hint «Panoyu gizle / göster» /
#           "Hide / show the board" is drawn whole (every row of a narrow column gets the same slimmer «Değiştir» button);
#           1280x720 keeps the wide button (the hint whole as before)
#   T3-CIK  the replay side panel at the short desktop windows (960x540, 1024x540, 960x600; 800x600 of T-CILA3's record is below
#           the ruling 361 minimum): every button, «Çık» / "Exit" included, lies inside the window, nothing overlaps, with the FPS
#           counter on and off; «Önceki tur» and «Sonraki tur» share one row only where the closed-up stack still does not fit
# Negative control: the v37/int ui_host (ee43629e) fails 36 of the 84 cases (every K1-960 case at 960 points, the T3-CIK expect_fit
# cases of the prev / highlights / clip states at 960x540, 1024x540 and 960x600); the pair and the unchanged-size cases pass on both.
set -euo pipefail
host=${1:?usage: check_t_cila7.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_t_cila7: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}
# a text cut with "…" shows in --cut-report as "[cut] fit <text> <cut>"; the hint must not be one of them
uncut() {   # name | size | ui_host args | text
  local name=$1 size=$2 args=$3 text=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --frames 6 --cut-report 2>&1 || true)
  if echo "$out" | grep -F "[cut] fit	$text	" >/dev/null; then
    echo "check_t_cila7: FAIL $name ($size $args): \"$text\" is cut: $(echo "$out" | grep -F "[cut] fit	$text	" | sed -n 1p)" >&2
    fail=1
  fi
}

# ── K1-960: the Son An hint whole in the 960-point window ──
for sz in 960x540 960x600 1024x576 1280x720; do
  for st in controls_p1_keyboard controls_p1_pad controls_listen_key; do
    uncut k1_${st}_tr_$sz "$sz" "--state $st" "Panoyu gizle / göster"
    uncut k1_${st}_en_$sz "$sz" "--state $st --lang en" "Hide / show the board"
  done
  run k1_drawn_tr_$sz "$sz" "--state controls_p1_keyboard" "wait 4,expect_drawn_text Panoyu gizle / göster,expect_drawn_text Değiştir,expect_apart"
  run k1_drawn_en_$sz "$sz" "--state controls_p1_keyboard --lang en" "wait 4,expect_drawn_text Hide / show the board,expect_drawn_text Change,expect_apart"
done

# ── T3-CIK: the replay side panel inside the short windows ──
for sz in 960x540 1024x540 960x600; do
  for st in match_replay match_replay_prev match_replay_highlights match_replay_clip match_replay_server; do
    run cik_${st}_$sz "$sz" "--state $st" "wait 4,expect_fit,expect_apart,expect_drawn_text Çık"
    run cik_${st}_fps_$sz "$sz" "--state $st --fps-counter" "wait 4,expect_fit,expect_apart,expect_drawn_text Çık"
  done
  run cik_prev_en_$sz "$sz" "--state match_replay_prev_en" "wait 4,expect_fit,expect_apart,expect_drawn_text Exit"
  run cik_prev_en_fps_$sz "$sz" "--state match_replay_prev_en --fps-counter" "wait 4,expect_fit,expect_apart,expect_drawn_text Exit"
  run cik_prev_both_$sz "$sz" "--state match_replay_prev" "wait 4,expect_drawn_text Önceki tur,expect_drawn_text Sonraki tur"
  # the shared row (pair) keeps both labels whole: it is split by the labels' widths ("Previous round" is the long one)
  for st in match_replay_highlights match_replay_clip; do
    uncut cik_pair_en_${st}_$sz "$sz" "--state $st --lang en --fps-counter" "Previous round"
    uncut cik_pair_tr_${st}_$sz "$sz" "--state $st --fps-counter" "Önceki tur"
  done
done
# a window that already fitted is unchanged: the full-size stack (both round buttons on their own rows) at 1280x720
run cik_prev_1280x720 1280x720 "--state match_replay_prev" "wait 4,expect_fit,expect_apart,expect_drawn_text Önceki tur,expect_drawn_text Sonraki tur,expect_drawn_text Çık"

if [ "$fail" -ne 0 ]; then
  echo "check_t_cila7: FAILED ($n cases)" >&2
  exit 1
fi
echo "check_t_cila7: OK ($n cases)"
