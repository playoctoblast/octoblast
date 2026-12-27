#!/usr/bin/env bash
# check_z_film.sh UI_HOST [PICTURES_DIR] -- [3.7 Z-FILM] «Spiker» in the video window (docs/v37/Z-FILM.md, ruling 457):
#   * «Maç özeti» (Tekrarlar, Sunucu, the player's card) and «Video oluştur»: the switch is there, on at first, its sentence stands whole under it, the
#     choice goes with Başla (0x80) and a remembered "off" comes back; «Paylaş» and «Videoya çevir» have no such switch;
#   * TR and EN; the desktop sizes down to 800x600 and 960x540, 1024x576, phones upright and sideways, tablets: every control inside the window, 48 dp on
#     touch, nothing over the sentence;
#   * the card while the film waits for the commentator.
# With PICTURES_DIR it also writes a picture of every window and size.
set -euo pipefail
host=${1:?usage: check_z_film.sh path/to/ui_host [pictures dir]}
pics=${2:-}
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
    echo "check_z_film: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
fits() {   # every enabled item inside the frame (and >= 48 dp on touch)
  local name=$1 size=$2 args=$3 script=$4 out bad="outside the frame"
  n=$((n + 1))
  case " $args " in *" --platform "*) bad="under 48 dp\|outside the frame" ;; esac
  # shellcheck disable=SC2086
  out=$("$host" --headless $args --layout-check --size "$size" --time 2 --pad "$script,layout_now" 2>&1 || true)
  if ! grep -q "layout-check" <<< "$out" || grep "layout-check" <<< "$out" | grep -q "$bad"; then
    echo "check_z_film: FAIL $name ($size $args): $(grep "$bad" <<< "$out" | sed -n 1,3p | tr '\n' ' ')" >&2
    fail=1
  fi
}
st=$(dirname "$0")/states
sed 's/"can_export": true,/"can_export": true, "video_spiker": false,/' "$st/replays_ozet.json" > "$tmp/off.json"
grep -q '"video_spiker": false' "$tmp/off.json"
sed 's/"export": {/"export": { "spiker": true,/' "$st/replays_clip_running.json" > "$tmp/writing.json"
grep -q '"spiker": true' "$tmp/writing.json"
desk="1280x720 960x720 800x600 960x540 1024x576 1920x1080"
phone="412x915 360x800 915x412 800x360"
tablet="1180x820 820x1180 1024x768"
hl="wait 3,tap_item rp_hl,wait 4"
for sz in $desk $phone $tablet; do
  pf=""
  case " $phone $tablet " in *" $sz "*) pf="--platform android" ;; esac
  for lang in "" "--lang en"; do
    if [ -z "$lang" ]; then says="video:spiker:Spiker: Oyuncu adları ve maçtaki olaylar"; end="şakaları yazması için Claude'a (Anthropic) gönderilir."; wait="Spiker yazıyor"
    else says="video:spiker:Commentator: player names and match events are sent to Claude (Anthropic) to write the jokes."; end="write the jokes."; wait="The commentator is writing"; fi
    list="$pf $lang --state $st/replays_ozet.json"
    open="wait 3,tap_item rp_ana_0,wait 3"
    run "says_$sz$lang" "$sz" "$list" "$open,expect_bahis_text $says,expect_bahis_text $end,tap_item rp_ozet_go,expect_action replay_summary=433"
    run "off_$sz$lang" "$sz" "$list" "$open,tap_item video_spiker/seg0,wait 2,tap_item rp_ozet_go,expect_action replay_summary=305"
    fits "fit_$sz$lang" "$sz" "$list" "$open"
    run "marks_$sz$lang" "$sz" "$pf $lang --state $st/match_replay_video_marks.json" "$hl,tap_item hl_video,wait 3,expect_bahis_text $says,expect_bahis_text $end,tap_item video_spiker/seg0,wait 1,tap_item video_spiker/seg1,wait 1,tap_item hl_video_go,expect_action replay_mark_video"
    fits "fit_marks_$sz$lang" "$sz" "$pf $lang --state $st/match_replay_video_marks.json" "$hl,tap_item hl_video,wait 3"
    run "card_$sz$lang" "$sz" "$pf $lang --state $tmp/writing.json" "wait 3,expect_bahis_text $wait"
    if [ -n "$pics" ]; then
      mkdir -p "$pics"
      l=${lang#--lang }
      # shellcheck disable=SC2086
      "$host" --headless --quiet $list --size "$sz" --time 2 --pad "$open,shot $pics/pencere_${sz}_${l:-tr}.png" > /dev/null 2>&1 || true
      # shellcheck disable=SC2086
      "$host" --headless --quiet $pf $lang --state "$tmp/writing.json" --size "$sz" --time 2 --pad "wait 3,shot $pics/kart_${sz}_${l:-tr}.png" > /dev/null 2>&1 || true
    fi
  done
  run "remembered_$sz" "$sz" "$pf --state $tmp/off.json" "wait 3,tap_item rp_ana_0,wait 3,tap_item rp_ozet_go,expect_action replay_summary=305"
done
run pad 1280x720 "--state $st/replays_ozet.json" "wait 3,seek rp_ana_0,wait 2,a,wait 3,seek video_spiker/seg0,a,wait 2,seek rp_ozet_go,a,expect_action replay_summary=305"
run srv 1280x720 "--state $st/replays_server_ozet.json" "wait 3,seek rp_srv_ana_1,a,wait 3,seek video_spiker/seg0,a,wait 2,seek rp_ozet_go,a,expect_action replay_summary=305"

echo "check_z_film: $n runs, $([ $fail = 0 ] && echo OK || echo FAIL)"
exit $fail
