#!/usr/bin/env bash
# check_p_cila4.sh UI_HOST -- [3.7 P-CILA4] small things of replays and videos (docs/v37/P-CILA4.md):
#   * the list's card of a replay not analysed has «Analiz» beside «Kapat» (tap and pad), a complete list has none, nor a device that cannot
#   * a run to a known moment says its percent, in every placement of the bar
#   * a seat nobody of the recorded room held is "CPU" in the list also before the battle is read (K-4)
#   * Sunucu rows at 800x600: no text lies on another one (CILA3-3); a phone's row says the summary's stars (OZET-MOBSRV)
#   * a tablet held sideways: the videos' windows have every item at 48 points or more (TEL-7)
#   * 1024x576: Çık is inside the window with every other button there (KLIP K-5)
set -euo pipefail
host=${1:?usage: check_p_cila4.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
st=$(cd "$(dirname "$0")" && pwd)/states
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_p_cila4: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
fits() {   # name | size | ui_host args | pad script: every enabled item >= 48 dp and inside the frame
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --layout-check $args --size "$size" --time 2 --pad "$script,layout_now" 2>&1 || true)
  if ! grep -q "layout-check" <<< "$out" || grep -q "layout-check.*\(under 48 dp\|: outside the frame\)" <<< "$out"; then
    echo "check_p_cila4: FAIL $name ($size): $(grep "under 48 dp\|: outside" <<< "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}
sed 's/"can_analyse": true, *$/"can_analyse": false,/; s/"can_analyse": true,/"can_analyse": false,/' "$st/match_replay_analyse.json" > "$tmp/cannot.json"
sed 's/"match": { "kind": "replay" }/"match": { "kind": "replay", "spect": { "replay": true } }/' "$st/match_replay_highlights.json" > "$tmp/seats.json"
sed 's/"tab": true/"tab": true/; s/"ozet_stars": 2/"ozet_stars": 2, "kept": true/' "$st/replays_server_ozet.json" > "$tmp/kept.json"
hl="wait 3,tap_item rp_hl,wait 4"
for spec in ": 1280x720" ": 960x720" ": 800x600" ": 960x540" ": 1024x576" "android 412x915" "android 360x800" "android 915x412" "ios 852x393" "ios 1180x820" "ios 820x1180"; do
  set -- $spec
  pf="--platform $1"; sz=$2
  [ "$1" = ":" ] && pf=""
  for lang in "" "--lang en"; do
    run "analyse_$sz$lang" "$sz" "$pf $lang --state $st/match_replay_analyse.json" "$hl,expect_bahis_text hl:button:analyse,tap_item hl_analyse,expect_action replay_analyse=2"
    text="İleri sarılıyor… 42%"
    [ -n "$lang" ] && text="Fast-forwarding… 42%"
    # (the strip over the picture and a small phone's header may cut the words: the side panel and the wide phones say it whole)
    case $sz in 1280x720|1024x576|960x540|412x915) run "pct_$sz$lang" "$sz" "$pf $lang --state $st/match_replay_seek_pct.json" "wait 4,expect_drawn_text $text" ;; esac
  done
  run "cannot_$sz" "$sz" "$pf --state $tmp/cannot.json" "$hl,expect_no_bahis_text hl:button:analyse"
  run "complete_$sz" "$sz" "$pf --state $st/match_replay_highlights.json" "$hl,expect_no_bahis_text hl:button:analyse"
  case $pf in "") ;; *) fits "fit_analyse_$sz" "$sz" "$pf --state $st/match_replay_analyse.json" "$hl" ;; esac
done
for sz in 412x915 360x800; do   # an upright phone: the hint over the buttons, not beside them in three lines
  for lang in "" "--lang en"; do run "hint_$sz$lang" "$sz" "--platform android $lang --state $st/match_replay_analyse.json" "$hl,expect_bahis_text hl:first:over"; done
done
run hint_side 1280x720 "--state $st/match_replay_analyse.json" "$hl,expect_bahis_text hl:analyse_first,expect_no_bahis_text hl:first:over"
run pad_analyse 1280x720 "--state $st/match_replay_analyse.json" "$hl,seek hl_analyse,a,expect_action replay_analyse=2"
# K-4: seat 7 and 8 are in the first row; the RAM says nothing of them yet
run cpu_before 1280x720 "--state $tmp/seats.json" "ram_kind 6 human,ram_kind 7 human,$hl,expect_bahis_text hl:row:0:Tur 1 · 0:03:Çift ölüm:CPU,expect_no_bahis_text Çift ölüm:P7"
# CILA3-3
for s in replays_server_ozet replays_server_analiz replays_server_keep replays_server; do
  for lang in "" "--lang en"; do
    for sz in 800x600 960x720 1024x576; do run "rows_$s$lang" "$sz" "$lang --state $st/$s.json" "wait 3,expect_apart"; done
  done
done
# [3.7 Q-TELEFON3] REV-CILA4-1: the row of a replay that is analysed by itself says so, apart from everything else, and keeps «Analiz» (it shows the job)
for lang in "" "--lang en"; do
  say="Analiz ediliyor"; [ -n "$lang" ] && say="Analysing"
  for sz in 1280x720 800x600 960x720 1024x576 960x540; do
    run "auto_$sz$lang" "$sz" "$lang --state $st/replays_server_auto.json" "wait 3,expect_apart,expect_drawn_text $say,tap_item rp_srv_ana_1,expect_action replay_analyse=1"
  done
  for sz in 412x915 360x800; do run "auto_mob_$sz$lang" "$sz" "--platform android $lang --state $st/replays_server_auto.json" "wait 3,expect_apart,expect_bahis_text $say"; done
done
run auto_none 1280x720 "--state $st/replays_server_analiz.json" "wait 3,expect_no_drawn_text Analiz ediliyor"
# OZET-MOBSRV: whole on every phone width where it fits; on a narrow phone in the place of the file's size; a row that is also kept has no room there
for sz in 412x915 393x852 360x800 915x412; do
  run "mob_stars_$sz" "$sz" "--platform ios --state $st/replays_server_ozet.json" "wait 3,expect_bahis_text Özet hazır · 2,expect_apart"
  run "mob_stars_en_$sz" "$sz" "--platform ios --lang en --state $st/replays_server_ozet.json" "wait 3,expect_bahis_text Summary ready"
done
run mob_kept 412x915 "--platform ios --state $tmp/kept.json" "wait 3,expect_bahis_text Özet hazır,expect_apart"
# TEL-7
for spec in "ios 1180x820" "android 1280x800" "ios 1024x768" "ios 1366x1024" "ios 820x1180"; do
  set -- $spec
  for lang in "" "--lang en"; do
    a="--platform $1 $lang"
    fits "tab_video_$2$lang" "$2" "$a --state $st/replays_video_phone.json" "wait 3,tap_item rp_video_0,wait 3"
    fits "tab_ozet_$2$lang" "$2" "$a --state $st/match_replay_ozet.json" "$hl,tap_item hl_ozet,wait 3"
    fits "tab_clip_$2$lang" "$2" "$a --state $st/match_replay_clip.json" "wait 3,tap_item rp_clip,wait 3"
  done
done
# KLIP K-5
for s in match_replay_clip match_replay_clip_server match_replay_highlights match_replay_analyse; do
  for lang in "" "--lang en"; do run "exit_$s$lang" 1024x576 "$lang --state $st/$s.json" "wait 3,expect_fit,expect_clear rp_exit"; done
done
echo "check_p_cila4: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
