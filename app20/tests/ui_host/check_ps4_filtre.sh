#!/usr/bin/env bash
# check_ps4_filtre.sh UI_HOST -- [3.7 Y-PS4FILTRE2] the PS4's Ayarlar > Ekran "Görüntü filtresi" row shows exactly what the PS4 offers
# (ps4/src/ps4_filter_host.h: Standart, xBRZ, CRT; no HQx cell until the console measures it), Turkish and English, by pad alone:
#   * the row's label, its three cells and the hint under it are drawn, HQx and the "do not work on this device" note are not;
#   * the d-pad reaches xBRZ and CRT and the confirm press asks for that filter (set_display_filter=1 / =2), left of xBRZ is Standart (=0);
#     there is no fourth cell (no display_filter/seg3 item);
#   * the check ("Deneniyor…") and a passed CRT's note are drawn; every row and text lies inside the window.
# The states are PS4 copies of the settings_filter_* family (platform preset "ps4", display.offered = 7). Run by check_states.sh.
# [3.7 Y-PS4GPU2] the states above are the CPU route (the GPU programs did not load). With the GPU path up the PS4 offers HQx too
# (ruling 372; ps4_filter.h offered_bits(true) = 15): ps4_settings_filter_gpu* show the fourth cell HQx, TR and EN, the d-pad
# reaches it and asks for it (set_display_filter=3), and a passed HQx's note is drawn.
set -euo pipefail
host=${1:?usage: check_ps4_filtre.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script | regexp the output must match ("-" = none)
  local name=$1 size=$2 args=$3 script=$4 want=$5 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_ps4_filtre: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ] && ! grep -Eq "$want" <<< "$out"; then
    echo "check_ps4_filtre: FAIL $name ($size $args): output lacks /$want/" >&2
    fail=1
  fi
}
for sz in 1920x1080 1280x720 960x720; do
  run row_tr "$sz" "--state ps4_settings_filter" \
    "wait 12,expect_fit,expect_drawn_text Görüntü filtresi,expect_drawn_text Standart,expect_drawn_text xBRZ,expect_drawn_text CRT,expect_no_drawn_text HQx,expect_no_drawn_text bu cihazda çalışmıyor,expect_drawn_text Piksel sanatını yumuşatır" -
  run row_en "$sz" "--lang en --state ps4_settings_filter" \
    "wait 12,expect_fit,expect_drawn_text Display filter,expect_drawn_text Standard,expect_drawn_text xBRZ,expect_drawn_text CRT,expect_no_drawn_text HQx,expect_no_drawn_text do not work on this device,expect_drawn_text Smooths the pixel art" -
  run pad_xbrz "$sz" "--state ps4_settings_filter" "wait 12,seek display_filter/seg1,wait 8,expect_focus display_filter/seg1,a,wait 8,expect_action set_display_filter=1" 'seek\] display_filter/seg1 ok'
  run pad_crt "$sz" "--state ps4_settings_filter" "wait 12,seek display_filter/seg2,wait 8,expect_focus display_filter/seg2,a,wait 8,expect_action set_display_filter=2" 'seek\] display_filter/seg2 ok'
  run pad_std "$sz" "--state ps4_settings_filter_crt" "wait 12,seek display_filter/seg1,wait 8,left,wait 8,expect_focus display_filter/seg0,a,wait 8,expect_action set_display_filter=0" 'seek\] display_filter/seg1 ok'
  run no_hqx_cell "$sz" "--state ps4_settings_filter" "wait 12,seek display_filter/seg3,wait 8,expect_no_action set_display_filter" '\[seek\] display_filter/seg3 FAILED'
  run checking_tr "$sz" "--state ps4_settings_filter_checking" "wait 12,expect_fit,expect_drawn_text Deneniyor,expect_no_drawn_text HQx" -
  run checking_en "$sz" "--lang en --state ps4_settings_filter_checking" "wait 12,expect_fit,expect_drawn_text Testing" -
  run crt_on_tr "$sz" "--state ps4_settings_filter_crt" "wait 12,expect_fit,expect_drawn_text CRT açık (ölçülen 60,expect_no_drawn_text HQx" -
  run crt_on_en "$sz" "--lang en --state ps4_settings_filter_crt" "wait 12,expect_fit,expect_drawn_text CRT is on (measured 60.0 FPS)." -
  # four cells: at 960x720 (a desk size only; the PS4 always draws 1920x1080) "Standart" is shortened to "Stan…" as on the desktop
  # (settings_filter_hqx), so the full word is required from 1280x720 up
  std_tr=""; std_en=""
  [ "$sz" = 960x720 ] || { std_tr="expect_drawn_text Standart,"; std_en="expect_drawn_text Standard,"; }
  run gpu_row_tr "$sz" "--state ps4_settings_filter_gpu" \
    "wait 12,expect_fit,expect_drawn_text Görüntü filtresi,${std_tr}expect_drawn_text xBRZ,expect_drawn_text CRT,expect_drawn_text HQx,expect_no_drawn_text bu cihazda çalışmıyor" -
  run gpu_row_en "$sz" "--lang en --state ps4_settings_filter_gpu" \
    "wait 12,expect_fit,expect_drawn_text Display filter,${std_en}expect_drawn_text HQx,expect_no_drawn_text do not work on this device" -
  run gpu_pad_hqx "$sz" "--state ps4_settings_filter_gpu" "wait 12,seek display_filter/seg3,wait 8,expect_focus display_filter/seg3,a,wait 8,expect_action set_display_filter=3" 'seek\] display_filter/seg3 ok'
  run gpu_pad_crt "$sz" "--state ps4_settings_filter_gpu" "wait 12,seek display_filter/seg2,wait 8,expect_focus display_filter/seg2,a,wait 8,expect_action set_display_filter=2" 'seek\] display_filter/seg2 ok'
  run gpu_hqx_on_tr "$sz" "--state ps4_settings_filter_gpu_hqx" "wait 12,expect_fit,expect_drawn_text HQx açık (ölçülen 60" -
  run gpu_hqx_on_en "$sz" "--lang en --state ps4_settings_filter_gpu_hqx" "wait 12,expect_fit,expect_drawn_text HQx is on (measured 60.0 FPS)." -
done
[ "$fail" = 0 ] && echo "check_ps4_filtre: OK ($n runs)" || exit 1
