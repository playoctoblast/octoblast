#!/usr/bin/env bash
# check_p_anlar.sh UI_HOST -- [3.7 P-ANLAR] (docs/v37/P-ANLAR.md):
#   * «Paylaş»: the settings window over the replay (the same one as «Videoya çevir»): it pauses the replay and emits no clip before Başla;
#     the choice goes into replay_clip's value; it starts at the last choice; İptal / B close it and let the replay go on; a paused replay
#     stays paused; a stored server replay has it too; every control is there on the desktop sizes and >= 48 dp on the phone sizes
#   * the "Sunucu" tab: «Kaydet» on a row that is downloaded or not, the Kalıcı mark (no button) on a kept one, the download's own text
#   * "Bu cihazda": a kept server replay plays, is analysed, becomes a video and is deleted by its path, and has no Kalıcıdan çıkar
set -euo pipefail
host=${1:?usage: check_p_anlar.sh path/to/ui_host}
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
    echo "check_p_anlar: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
absent() {   # name | size | ui_host args | item that must not be reachable
  local name=$1 size=$2 args=$3 item=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 4,seek $item" 2>&1 || true)
  if grep -q "seek\] $item ok" <<< "$out"; then
    echo "check_p_anlar: FAIL $name: $item is reachable" >&2
    fail=1
  fi
}
layout() {   # a layout check of a state on a phone window
  local st=$1 sz=$2 out
  shift 2
  n=$((n + 1))
  if ! out=$("$host" --quiet --headless --platform android --layout-check "$@" --frames 3 --shot "$st" "$sz" "$tmp/x.png" 2>&1 >/dev/null); then
    echo "check_p_anlar: FAIL layout $st $sz: $(echo "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}
desk="1280x720 960x720 800x600 960x540 1024x576 1920x1080"
phone="412x915 360x800 915x412 800x360"

# «Paylaş»
for sz in $desk $phone; do
  pf=""
  case " $phone " in *" $sz "*) pf="--platform android" ;; esac
  run "open_$sz" "$sz" "$pf --state match_replay_clip" "wait 3,tap_item rp_clip,expect_action replay_toggle_pause,wait 3,expect_bahis_text Paylaş,expect_no_action replay_clip,tap_item video_filter/seg3,wait 1,tap_item video_frame/seg0,wait 1,tap_item rp_clip_go,expect_action replay_clip=259,wait 3,expect_no_action replay_exit"
  run "server_$sz" "$sz" "$pf --state match_replay_clip_server" "wait 3,tap_item rp_clip,wait 3,expect_bahis_text Paylaş,tap_item rp_clip_go,expect_action replay_clip=258"
  run "cancel_$sz" "$sz" "$pf --state match_replay_clip" "wait 3,tap_item rp_clip,wait 3,tap_item rp_clip_cancel,wait 3,expect_no_action replay_clip,expect_no_action replay_exit,tap_item rp_exit,wait 2,expect_action replay_exit"
done
run b_closes 1280x720 "--state match_replay_clip" "wait 3,tap_item rp_clip,wait 3,b,wait 3,expect_no_action replay_exit,expect_no_action replay_clip,b,wait 2,expect_action replay_exit"
run paused_stays 1280x720 "--state match_replay_server_paused" "wait 3,expect_no_action replay_toggle_pause"
run english 1280x720 "--lang en --state match_replay_clip" "wait 3,tap_item rp_clip,wait 3,expect_bahis_text Share"
run hl_still_opens 1280x720 "--state match_replay_clip_server" "wait 3,tap_item rp_hl,wait 4,expect_bahis_text hl:card:2"

# the "Sunucu" tab
for sz in 1280x720 960x720 800x600 1920x1080 $phone; do
  pf=""
  case " $phone " in *" $sz "*) pf="--platform android" ;; esac
  run "keep_new_$sz" "$sz" "$pf --state replays_server_keep" "wait 3,seek rp_srv_keep_0,wait 6,tap_item rp_srv_keep_0,wait 3,expect_action server_replay_keep,expect_no_action server_replay_open"
  run "keep_cached_$sz" "$sz" "$pf --state replays_server_keep" "wait 3,seek rp_srv_keep_1,wait 6,tap_item rp_srv_keep_1,wait 3,expect_action server_replay_keep"
  run "play_$sz" "$sz" "$pf --state replays_server_keep" "wait 3,seek rp_srv_play_1,wait 6,tap_item rp_srv_play_1,wait 3,expect_action server_replay_open,expect_no_action server_replay_keep"
  run "analyse_$sz" "$sz" "$pf --state replays_server_keep" "wait 3,seek rp_srv_ana_1,wait 6,tap_item rp_srv_ana_1,wait 3,expect_action replay_analyse=1"
  absent "kept_$sz" "$sz" "$pf --state replays_server_keep" rp_srv_keep_2
done
run cancel_keeping 1280x720 "--state replays_server_keeping" "wait 3,expect_bahis_text Oyun indiriliyor,tap_item rp_srv_cancel,wait 3,expect_action server_replay_cancel"

# "Bu cihazda"
for sz in 1280x720 960x720 1920x1080; do
  run "kept_play_$sz" "$sz" "--state replays_kept" "wait 3,seek rp_play_1,wait 6,tap_item rp_play_1,wait 3,expect_action replay_play"
  run "kept_ana_$sz" "$sz" "--state replays_kept" "wait 3,seek rp_ana_1,wait 6,tap_item rp_ana_1,wait 3,expect_action replay_analyse=0"
  run "kept_video_$sz" "$sz" "--state replays_kept" "wait 3,seek rp_video_1,wait 6,tap_item rp_video_1,wait 3,expect_bahis_text Videoya çevir,tap_item rp_video_go,wait 3,expect_action replay_export=273"
  run "kept_del_$sz" "$sz" "--state replays_kept" "wait 3,seek rp_del_1,wait 6,tap_item rp_del_1,wait 3,tap_item rp_del_yes_1,wait 3,expect_action replay_delete"
  absent "kept_nokeep_$sz" "$sz" "--state replays_kept" rp_keep_1
done
for sz in $phone; do
  # the pad on a phone ([3.7 P-TELEFON] "Videoya çevir" stands beside «Analiz» now): Oynat is left of Sil, «Analiz» above Oynat; sideways
  # "Videoya çevir" is the first stop of the card when coming from the card above and «Analiz» is left of it
  if [ "${sz%x*}" -lt "${sz#*x}" ]; then
    run "phone_kept_$sz" "$sz" "--platform android --state replays_kept" "wait 3,seek rp_del_1,wait 3,left,wait 6,expect_focus rp_play_1,up,wait 6,expect_focus rp_ana_1,down,wait 6,expect_focus rp_play_1,a,wait 3,expect_action replay_play"
  else
    run "phone_kept_$sz" "$sz" "--platform android --state replays_kept" "wait 3,seek rp_del_1,wait 3,left,wait 6,expect_focus rp_play_1,a,wait 3,expect_action replay_play"
  fi
  first="expect_focus rp_ana_1"
  [ "${sz%x*}" -lt "${sz#*x}" ] || first="expect_focus rp_video_1,left,wait 6,expect_focus rp_ana_1"
  run "phone_kept_ana_$sz" "$sz" "--platform android --state replays_kept" "wait 4,expect_focus rp_play_0,down,wait 6,$first,a,wait 3,expect_action replay_analyse=0"
  absent "phone_kept_nokeep_$sz" "$sz" "--platform android --state replays_kept" rp_keep_1
  for st in replays_kept replays_server_keep replays_server_keeping match_replay_clip_server; do
    layout "$st" "$sz"
    layout "$st" "$sz" --lang en
  done
done

echo "check_p_anlar: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
