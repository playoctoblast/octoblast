#!/usr/bin/env bash
# check_p_cila2.sh UI_HOST -- [3.7 P-CILA2] Tekrarlar' Sunucu tab (docs/v37/P-CILA2.md):
#   * H-429: by pad (D-pad and stick) every card of the tab (empty, of another version, unavailable, old, failed, downloading, download
#     error) is reached from both pills and from "Geri" (desktop / consoles) and left again upwards; after «Yenile» the answer (the list,
#     an empty or a failed one) takes the focus; a cancelled download gives the row back its focus; every desktop shape, the Switch and
#     PS4 1280x720 and the phones (portrait and landscape)
#   * H-428: a server whose matches are all of another version says so (not "nothing on the server"); a list that leaves some out has a
#     line that says how many, in both languages, never cut
#   * H-442 4: «Öne çıkan anlar» names a computer bomber "CPU", as the side panel does (not "P7")
#   (640x400 is left out: below the desktop window minimum since T-CILA6, ruling 361; docs/v37/P-CILA2.md)
set -euo pipefail
host=${1:?usage: check_p_cila2.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_p_cila2: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
nocut() {   # name | size | ui_host args | texts...: none of them reported cut or clipped
  local name=$1 size=$2 args=$3 out t
  shift 3
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet --frames 3 $args --size "$size" --cut-report 2>&1); then
    echo "check_p_cila2: FAIL $name ($size $args): ui_host failed" >&2
    fail=1
    return
  fi
  for t in "$@"; do
    if echo "$out" | grep -a '^\[cut\]' | cut -f2 | grep -aF -- "$t" >/dev/null; then
      echo "check_p_cila2: FAIL $name ($size $args): cut: $t" >&2
      fail=1
    fi
  done
}
# the cards and their first button
cards="replays_server_empty:rp_srv_refresh replays_server_other:rp_srv_refresh replays_server_unavailable:rp_srv_refresh
       replays_server_old:rp_srv_refresh replays_server_offline:rp_srv_refresh replays_server_downloading:rp_srv_cancel
       replays_server_error:rp_srv_retry"
layouts="960x540: 960x720: 1280x720: 1920x1080: 1280x720:--platform_switch 1280x720:--platform_ps4
         412x915:--platform_android 915x412:--platform_android 390x844:--platform_ios"
for lay in $layouts; do
  sz=${lay%%:*}
  pf=${lay#*:}
  pf=${pf//_/ }
  phone=0
  case "$pf" in *android* | *ios*) phone=1 ;; esac
  for lang in tr en; do
    for cb in $cards; do
      st=${cb%%:*}
      b=${cb#*:}
      tag="${st}_${sz}_${lang}"
      # the card's button has the focus; up -> the Sunucu pill; down -> back on it; left pill, down -> the button again; A acts
      run "pills_$tag" "$sz" "$pf --lang $lang --state $st" \
        "wait 4,expect_focus $b,up,wait 2,expect_focus rp_srv_tabs/seg1,down,wait 2,expect_focus $b,up,wait 2,left,wait 2,expect_focus rp_srv_tabs/seg0,down,wait 2,expect_focus $b,expect_focus_visible"
      # the same with the stick (the hosts' stick-as-D-pad mapping)
      run "stick_$tag" "$sz" "$pf --lang $lang --state $st" \
        "wait 4,stick up 8,wait 3,expect_focus rp_srv_tabs/seg1,stick down 8,wait 3,expect_focus $b"
      if [ $phone = 0 ]; then
        # "Geri": down reaches the card's button, up goes back to "Geri"
        run "back_$tag" "$sz" "$pf --lang $lang --state $st" "wait 4,seek back,wait 3,expect_focus back,down,wait 2,expect_focus $b,up,wait 2,expect_focus back"
      fi
    done
    # Yenile -> loading -> the answer: the list (its first Oynat), an empty one, a failed one (Yenile again)
    run "answer_list_${sz}_$lang" "$sz" "$pf --lang $lang --state replays_server_empty" \
      "wait 4,expect_focus rp_srv_refresh,a,wait 2,expect_action server_replay_refresh,srv_from replays_server_loading,wait 3,srv_from replays_server,wait 3,expect_focus rp_srv_play_0,expect_focus_visible"
    run "answer_empty_${sz}_$lang" "$sz" "$pf --lang $lang --state replays_server_offline" \
      "wait 4,up,wait 2,down,wait 2,expect_focus rp_srv_refresh,a,wait 2,srv_from replays_server_loading,wait 3,srv_from replays_server_empty,wait 3,expect_focus rp_srv_refresh,a,wait 2,expect_action server_replay_refresh"
    run "answer_failed_${sz}_$lang" "$sz" "$pf --lang $lang --state replays_server" \
      "wait 4,seek rp_srv_tabs/seg1,wait 3,a,wait 2,srv_from replays_server_loading,wait 3,srv_from replays_server_offline,wait 3,expect_focus rp_srv_tabs/seg1,down,wait 2,expect_focus rp_srv_refresh"
    run "answer_other_${sz}_$lang" "$sz" "$pf --lang $lang --state replays_server_empty" \
      "wait 4,a,wait 2,srv_from replays_server_loading,wait 3,srv_from replays_server_other,wait 3,expect_focus rp_srv_refresh"
    # a download from the second row, cancelled: the card's Vazgeç has the focus, then the second row again
    run "download_back_${sz}_$lang" "$sz" "$pf --lang $lang --state replays_server" \
      "wait 4,expect_focus rp_srv_play_0,down,wait 2,expect_focus rp_srv_play_1,srv_from replays_server_downloading,wait 3,expect_focus rp_srv_cancel,srv_from replays_server,wait 3,expect_focus rp_srv_play_1"
    # a download that failed: Tekrar dene has the focus
    run "download_error_${sz}_$lang" "$sz" "$pf --lang $lang --state replays_server" \
      "wait 4,srv_from replays_server_downloading,wait 3,srv_from replays_server_error,wait 3,expect_focus rp_srv_retry"
  done
  # H-428: the texts
  run "other_tr_$sz" "$sz" "$pf --state replays_server_other" \
    "wait 4,expect_bahis_text Bu sürümle açılan oyun yok,expect_bahis_text Sunucuda başka bir sürümle oynanmış 3 oyun var; bu sürüm onları açamıyor.,expect_no_bahis_text Sunucuda henüz kayıtlı oyun yok,expect_fit"
  run "other_en_$sz" "$sz" "$pf --lang en --state replays_server_other" \
    "wait 4,expect_bahis_text No games this version can open,expect_bahis_text The server has 3 games played with another version; this version cannot open them.,expect_fit"
  run "other_one_en_$sz" "$sz" "$pf --lang en --state replays_server_other_one_en" \
    "wait 4,expect_bahis_text The server has 1 game played with another version; this version cannot open it.,expect_fit"
  run "empty_tr_$sz" "$sz" "$pf --state replays_server_empty" "wait 4,expect_bahis_text Sunucuda henüz kayıtlı oyun yok,expect_no_bahis_text başka bir sürüm"
  run "hidden_tr_$sz" "$sz" "$pf --state replays_server_hidden" "wait 4,expect_drawn_text Başka sürümden 4 oyun gösterilmiyor,expect_focus rp_srv_play_0,expect_fit"
  run "hidden_en_$sz" "$sz" "$pf --lang en --state replays_server_hidden" "wait 4,expect_drawn_text 4 games of another version are not shown,expect_fit"
  run "nohidden_$sz" "$sz" "$pf --state replays_server" "wait 4,expect_no_drawn_text sürümden"
  nocut "cut_tr_$sz" "$sz" "$pf --state replays_server_other" "Bu sürümle açılan oyun yok" "bu sürüm onları açamıyor"
  nocut "cut_en_$sz" "$sz" "$pf --lang en --state replays_server_other" "No games this version can open" "this version cannot open them"
done
# the line over the list is never cut (beside the title where it fits whole, else over the rows)
for spec in "960x540 " "960x720 " "1280x720 " "1920x1080 " "412x915 --platform android" "915x412 --platform android" "390x844 --platform ios"; do
  set -- $spec
  sz=$1
  shift
  nocut "cut_hidden_tr_$sz" "$sz" "$* --state replays_server_hidden" "Başka sürümden 4 oyun gösterilmiyor"
  nocut "cut_hidden_en_$sz" "$sz" "$* --lang en --state replays_server_hidden" "4 games of another version are not shown"
done
# H-442 4: the base match's seats 7 and 8 have no room member and the game's RAM reads them as computer bombers (the side panel says
# "CPU"): the row of seats 7 + 8 names them "CPU" (both: a comma splits pad steps, so the row is checked in parts); with seat 7 read as
# a human it starts "P7"
for sz in 1280x720 412x915; do
  pf=""
  [ "$sz" = 412x915 ] && pf="--platform android"
  run "cpu_row_$sz" "$sz" "$pf --state match_replay_highlights" "wait 3,tap_item rp_hl,wait 4,expect_bahis_text hl:row:0:Tur 1 · 0:03:Çift ölüm:CPU,expect_bahis_text  CPU,expect_no_bahis_text Çift ölüm:P7"
  run "human_row_$sz" "$sz" "$pf --state match_replay_highlights" "ram_kind 6 human,wait 3,tap_item rp_hl,wait 4,expect_bahis_text hl:row:0:Tur 1 · 0:03:Çift ölüm:P7,expect_no_bahis_text Çift ölüm:CPU"
done
if [ $fail != 0 ]; then
  echo "check_p_cila2: FAIL ($n runs)" >&2
  exit 1
fi
echo "check_p_cila2: OK ($n runs)"
