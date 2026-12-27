#!/usr/bin/env bash
# check_p_klip.sh UI_HOST -- [3.7 P-KLIP] the replay player's «Paylaş» (a short clip of the moment, docs/v37/P-KLIP.md):
#   * the bar's button ("rp_clip") is there when the device can make clips (can_clip), on the desktop sizes (side panel: a row of its
#     own, else an icon at the end of «Öne çıkan anlar»'s row, or half of Çık's row; the strip: an icon) and the phone's portrait (beside «Öne çıkan anlar», or a row of its
#     own) and landscape (beside Çık); a tap opens its settings window ([3.7 P-ANLAR]: check_p_anlar.sh), whose Başla emits replay_clip; never drawn without can_clip; drawn but dead while seeking;
#   * the clip card on Tekrarlar: running (İptal), done on a desktop («Klasörü aç» = replay_clip_share, «Tekrara dön» =
#     replay_clip_resume, Tamam), done on a phone («Paylaş»), failed («Tekrara dön», Tamam); TR and EN texts; B / Esc = İptal while
#     it runs, Tamam afterwards;
#   * the phone layout check (every item >= 48 dp, nothing outside the window) of the bar and the cards.
set -euo pipefail
host=${1:?usage: check_p_klip.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_p_klip: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
absent() {   # name | size | ui_host args | item that must not be reachable
  local name=$1 size=$2 args=$3 item=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 4,seek $item" 2>&1 || true)
  if grep -q "seek\] $item ok" <<< "$out"; then
    echo "check_p_klip: FAIL $name: $item is reachable" >&2
    fail=1
  fi
}
disabled() {   # name | size | ui_host args | item: drawn but not pressable (ui_host refuses tap_item on a disabled item)
  local name=$1 size=$2 args=$3 item=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 3,tap_item $item,wait 3" 2>&1 || true)
  if ! grep -q "tap_item $item: item disabled" <<< "$out"; then
    echo "check_p_klip: FAIL $name: $item is not a disabled item: $(echo "$out" | grep -v '^\[sfx\]' | tail -1)" >&2
    fail=1
  fi
}
layout() {   # a layout check of a state on a phone window
  local st=$1 sz=$2 out
  n=$((n + 1))
  if ! out=$("$host" --quiet --headless --platform android --layout-check --frames 3 --shot "$st" "$sz" "$tmp/x.png" 2>&1 >/dev/null); then
    echo "check_p_klip: FAIL layout $st $sz: $(echo "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}

# the bar
for st in match_replay_clip match_replay_clip_only; do
  for sz in 1280x720 960x720 800x600 1920x1080 1024x576; do
    run "tap_${st}_$sz" "$sz" "--state $st" "wait 3,tap_item rp_clip,wait 3,expect_bahis_text Paylaş,expect_no_action replay_clip,tap_item rp_clip_go,wait 3,expect_action replay_clip=273,expect_no_action replay_exit"
  done
  for sz in 412x915 360x800 915x412 800x360; do
    run "phone_${st}_$sz" "$sz" "--platform android --state $st" "wait 3,tap_item rp_clip,wait 3,expect_bahis_text Paylaş,tap_item rp_clip_go,wait 3,expect_action replay_clip=273"
    layout "$st" "$sz"
  done
done
# the other bar buttons still answer on the tightest bar (Çık beside «Paylaş», «Öne çıkan anlar» beside its icon on a phone)
run exit_720 1280x720 "--state match_replay_clip" "wait 3,tap_item rp_exit,wait 3,expect_action replay_exit"
run hl_phone 412x915 "--platform android --state match_replay_clip" "wait 3,tap_item rp_hl,wait 4,expect_bahis_text hl:card:2"
run exit_landscape 915x412 "--platform android --state match_replay_clip" "wait 3,tap_item rp_exit,wait 3,expect_action replay_exit"
run pad 1280x720 "--state match_replay_clip" "wait 3,seek rp_clip,wait 2,a,wait 3,expect_focus rp_clip_go,a,wait 3,expect_action replay_clip=273"
absent no_clip 1280x720 "--state match_replay_highlights" rp_clip
absent no_clip_phone 412x915 "--platform android --state match_replay_highlights" rp_clip
disabled seeking 1280x720 "--state match_replay_clip_seeking" rp_clip
disabled seeking_phone 412x915 "--platform android --state match_replay_clip_seeking" rp_clip

# the card
for sz in 1280x720 800x600 1920x1080; do
  run "running_$sz" "$sz" "--state replays_clip_running" "wait 3,expect_bahis_text Klip hazırlanıyor,tap_item rp_export_cancel,wait 3,expect_action replay_export_cancel"
  run "done_$sz" "$sz" "--state replays_clip_done" "wait 3,expect_bahis_text Klip hazır,tap_item rp_clip_share,wait 3,expect_action replay_clip_share"
  run "resume_$sz" "$sz" "--state replays_clip_done" "wait 3,tap_item rp_clip_resume,wait 3,expect_action replay_clip_resume"
  run "close_$sz" "$sz" "--state replays_clip_done" "wait 3,tap_item rp_export_close,wait 3,expect_action replay_export_close"
  run "failed_$sz" "$sz" "--state replays_clip_failed" "wait 3,expect_bahis_text Klip yapılamadı,tap_item rp_clip_resume,wait 3,expect_action replay_clip_resume"
done
run done_focus 1280x720 "--state replays_clip_done" "wait 3,expect_focus rp_clip_share,a,wait 3,expect_action replay_clip_share"
run failed_focus 1280x720 "--state replays_clip_failed" "wait 3,expect_focus rp_clip_resume"
absent failed_no_share 1280x720 "--state replays_clip_failed" rp_clip_share
run running_b 1280x720 "--state replays_clip_running" "wait 3,b,wait 3,expect_action replay_export_cancel,expect_no_action back"
run done_b 1280x720 "--state replays_clip_done" "wait 3,b,wait 3,expect_action replay_export_close"
run english 1280x720 "--state replays_clip_done --lang en" "wait 3,expect_bahis_text Clip ready"
for sz in 412x915 360x800 915x412 800x360; do
  run "phone_done_$sz" "$sz" "--platform android --state replays_clip_done_phone" "wait 3,tap_item rp_clip_share,wait 3,expect_action replay_clip_share"
  for st in replays_clip_running replays_clip_done_phone replays_clip_failed; do layout "$st" "$sz"; done
done

echo "check_p_klip: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
