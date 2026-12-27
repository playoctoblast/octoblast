#!/usr/bin/env bash
# check_update_card.sh UI_HOST -- [3.5 SURUM-BILDIRIM] the "Yeni sürüm var" card (ruling 265; docs/v35/SURUM-BILDIRIM.md) on every platform
# shape: desktop (Mac, Windows), the Switch (handheld 1280x720), the PS4 (1920x1080, pad only), Android and iOS phones (portrait and
# landscape) and a tablet. Run by check_states.sh (a script, not CTest entries, so app20/CMakeLists.txt stays byte-identical).
#
#   * a newer release (the state's build 99999 > the fixture's own 1234) brings the card up; the pad's A, the pad's B, Esc (a keyboard, or
#     Android's Back key), Enter and a finger on "Tamam" each close it; B / Esc on the card does not also go back from the board;
#   * once per start: after it was closed it never comes back (30 more frames), and it came up exactly once;
#   * an equal or older build: no card, no mark;
#   * the version refusal's Sorun card (BuildMismatch) carries the "Yeni sürüm var" sentence with the download line only while a newer
#     release is known;
#   * Ana ekran: after the card, the small "Yeni sürüm var" mark beside the version label (the label check still passes: no overlap);
#   * the English card.
set -euo pipefail
host=${1:?usage: check_update_card.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
runs=0
# name | platform size state | pad script | regexps the output must match (newline separated, "-" = none) | regexp it must NOT match ("-" = none)
run() {
  local name=$1 plat=$2 sz=$3 st=$4 script=$5 want=$6 nowant=$7 out
  shift 7
  runs=$((runs + 1))
  if ! out=$("$host" --headless --quiet --platform "$plat" --state "$st" --size "$sz" --pad "$script" "$@" 2>&1); then
    echo "check_update_card: FAIL $name ($plat $sz $st): $(echo "$out" | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ]; then
    local pat
    while IFS= read -r pat; do
      if ! grep -Eq "$pat" <<< "$out"; then
        echo "check_update_card: FAIL $name ($plat $sz $st): output lacks /$pat/: $(echo "$out" | tail -3 | tr '\n' ' ')" >&2
        fail=1
      fi
    done <<< "$want"
  fi
  if [ "$nowant" != "-" ] && grep -Eq "$nowant" <<< "$out"; then
    echo "check_update_card: FAIL $name ($plat $sz $st): output has /$nowant/" >&2
    fail=1
  fi
  if [ "$(grep -c 'update: card shown' <<< "$out" || true)" -gt 1 ]; then
    echo "check_update_card: FAIL $name ($plat $sz $st): the card came up more than once" >&2
    fail=1
  fi
}

shown='update: card shown \(version 3\.6, build 99999, own build 1234'
closed='update: card closed'
both="$shown
$closed"
gone="wait 30,expect_no_drawn_text Yeni sürüm var"
# six shapes keep ui_host_states inside CTest's 1500 s under load; SURUMB_ALL=1 adds Windows 1920x1080, a 960x720 window, an Android
# tablet and an iPhone in landscape (140 runs; all passed in the job's own run, docs/v35/SURUM-BILDIRIM.md)
shapes="mac:1280x720 switch:1280x720 ps4:1920x1080 android:412x915 android:915x412 ios:393x852"
if [ "${SURUMB_ALL:-0}" = 1 ]; then shapes="$shapes mac:960x720 windows:1920x1080 android:800x1280 ios:852x393"; fi
for shape in $shapes; do
  plat=${shape%%:*}
  sz=${shape#*:}
  run up "$plat" "$sz" internet_update "wait 4,expect_drawn_text Yeni sürüm var,expect_drawn_text octoblast,expect_drawn_text edinmelisin:,expect_no_drawn_text sunucusundan,expect_drawn_text Tamam" "$shown" -
  run pad_a "$plat" "$sz" internet_update "wait 4,hold a 6,wait 4,$gone" "$both" -
  run pad_b "$plat" "$sz" internet_update "wait 4,hold b 6,wait 4,expect_no_action back,$gone" "$both" -
  run esc "$plat" "$sz" internet_update "wait 4,esc,wait 4,expect_no_action back,$gone" "$both" -
  run enter "$plat" "$sz" internet_update "wait 4,key_enter,wait 4,$gone" "$both" -
  run finger "$plat" "$sz" internet_update "wait 4,tap_item update_ok,wait 4,$gone" "$both" -
  run nodl "$plat" "$sz" internet_update_nodl "wait 4,expect_drawn_text Yeni sürüm var,expect_no_drawn_text octoblast,expect_drawn_text edinmelisin.,expect_no_drawn_text sunucusundan,expect_no_drawn_text gönderen,hold a 6,wait 4,$gone" "$both" -
  run long "$plat" "$sz" internet_update_long "wait 4,expect_drawn_text Yeni sürüm var,expect_drawn_text 3.6.10-test+2,tap_item update_ok,wait 4" "$closed" -
  run same "$plat" "$sz" internet_update_same "wait 6,expect_no_drawn_text Yeni sürüm var" - 'update: card shown'
  run older "$plat" "$sz" internet_update_older "wait 6,expect_no_drawn_text Yeni sürüm var" - 'update: card shown'
  run en "$plat" "$sz" internet_update_en "wait 4,expect_drawn_text New version available,expect_drawn_text OK,expect_drawn_text need,expect_no_drawn_text comes,hold a 6,wait 4,expect_no_drawn_text New version available" "$both" -
  # the version refusal's card: the sentence (with the download line) only while a newer release is known (the card itself is closed first;
  # ImGui wraps a long line at its dots, so the checks look for short parts)
  run refusal "$plat" "$sz" internet_update_mismatch "wait 4,hold a 6,wait 6,expect_drawn_text Yeni sürüm var" "$both" -
  run refusal_same "$plat" "$sz" internet_update_mismatch_same "wait 6,expect_no_drawn_text octoblast,expect_no_drawn_text Yeni sürüm var" - 'update: card shown'
  # Ana ekran: the mark beside the version label after the card (the label check: no overlap)
  run home_mark "$plat" "$sz" home_update "wait 4,hold a 6,wait 6,expect_drawn_text Yeni sürüm var" "$both" - --label-check
done

if [ "$fail" -ne 0 ]; then echo "check_update_card: FAILED ($runs runs)" >&2; exit 1; fi
echo "check_update_card: OK ($runs runs)"
