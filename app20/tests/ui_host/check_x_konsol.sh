#!/usr/bin/env bash
# check_x_konsol.sh UI_HOST -- [3.7 X-KONSOL] the consoles' small faults that the UI draws (docs/v37/X-KONSOL.md):
#  * H-268, XO-1, XO-4: the room in a short narrow window (960x540, 960x600, 800x600), Turkish and English: every text and button inside the
#    window, no text on another, "Catch-up margin" / "Yetişme payı" whole;
#  * H-128: the opening screen of a game without a room says "Açılıyor…" and has a way out (B points at it, one press takes it);
#  * H-031: a console guest's own confirm button makes its name field active; what the keyboard types is the name.
# Run by check_states.sh (CTest "ui_host_states").
set -euo pipefail
host=${1:?usage: check_x_konsol.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_x_konsol: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
for sz in 960x540 960x600 800x600; do
  for lang in tr en; do
    for st in x_oda_lcap_both room_lcap_host room_lcap_raise room_lcap_joiner room_lcap_oldserver room_cush_host4 room_cush_joiner0 room \
              room_joiner room_joiner_ready room_host_alone room_party_voice room_guest_names room_cast_owner room_cast_owner_on room_cast_member \
              room_private_host room_private_guest room_local_add room_owner_inet booting; do
      run "short_${st}" "$sz" "--lang $lang --state $st" "wait 4,expect_fit,expect_apart"
    done
    lbl="Yetişme payı"; [ "$lang" = en ] && lbl="Catch-up margin"
    run cush_label "$sz" "--lang $lang --state x_oda_lcap_both" "wait 4,expect_drawn_text $lbl"
  done
done
for sz in 1280x720 1920x1080 960x540; do
  for plat in switch ps4; do
    run boot_text "$sz" "--platform $plat --state x_konsol_boot_single" "wait 4,expect_drawn_text Açılıyor,expect_no_drawn_text Odaya bağlanılıyor,expect_fit"
    run boot_out "$sz" "--platform $plat --state x_konsol_boot_single" "wait 4,b,expect_focus boot_cancel,expect_no_action leave_room,a,expect_action leave_room"
  done
done
for plat in switch ps4; do
  run guest_types 1280x720 "--platform $plat --state party_guest_entry" "wait 4,guest_type,wait 3,key_enter,expect_action guest_name_commit:Şebnem"
  run guest_waits 1280x720 "--platform $plat --state party_guest_entry" "wait 8,key_enter,expect_no_action guest_name_commit"
done
[ "$fail" = 0 ] && echo "check_x_konsol: OK ($n)" || exit 1
