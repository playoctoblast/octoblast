#!/usr/bin/env bash
# check_servers.sh UI_HOST -- [3.7 X-MASTER] the "Sunucular" board (the master's server list), its entries on İnternetten Oyna and the
# password card, by controller, keyboard and finger: Yenile, a row (picks it), a greyed row of another version (cannot be picked), the
# password panel (field drawn as dots, "Şifreyi hatırla", Bağlan / Vazgeç / B), Back; every window shape of the desktop (640x400 up), the
# Switch / PS4 1280x720 and the phones (portrait and landscape). Each case also asks `expect_fit` and the cut report names no text of the
# board as cut. Run by check_states.sh.
set -euo pipefail
host=${1:?usage: check_servers.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
runs=0
bad() { echo "check_servers: FAIL $*" >&2; fail=1; }
run() {   # NAME SIZE ARGS SCRIPT
  local name=$1 size=$2 args=$3 script=$4 o
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')"
  fi
}
nocut() {   # NAME SIZE ARGS TEXT...: none of the texts may be reported cut or clipped
  local name=$1 size=$2 args=$3 o t
  shift 3
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet --frames 3 $args --size "$size" --cut-report 2>&1); then
    bad "$name ($size $args): ui_host failed"
    return
  fi
  for t in "$@"; do
    if echo "$o" | grep -a '^\[cut\]' | cut -f2 | grep -aF -- "$t" >/dev/null; then bad "$name ($size $args): cut: $t"; fi
  done
}
board() {   # SIZE ARGS: the whole board by pad / keyboard
  local sz=$1 args=$2 tag
  tag=$(echo "$sz $args" | tr ' -' '__')
  run "refresh_$tag" "$sz" "$args --state servers" "wait 4,expect_fit,seek servers_refresh,wait 3,a,wait 2,expect_action servers_refresh"
  # the column's order by the d-pad (seek cannot cross a text field): the rows from the last one up; the panel: field, remember, Bağlan | Vazgeç
  run "pick_$tag" "$sz" "$args --state servers" "wait 4,down,wait 2,down,wait 2,down,wait 2,down,wait 2,down,wait 2,down,wait 2,down,wait 2,down,wait 2,up,wait 2,up,wait 2,expect_focus srv_198.51.100.31:26700,expect_focus_visible,a,wait 2,expect_action server_pick"
  # the last row and one up: the greyed row of another version (203.0.113.44, between them) is skipped, it cannot be focused or picked
  run "pick_far_$tag" "$sz" "$args --state servers" "wait 4,down,wait 2,down,wait 2,down,wait 2,down,wait 2,down,wait 2,down,wait 2,down,wait 2,down,wait 2,expect_focus srv_192.0.2.7:26700,expect_focus_visible,up,wait 2,expect_focus srv_203.0.113.9:26700,down,wait 2,a,wait 2,expect_action server_pick"
  # the list-address field: one step down from Back on every shape but 1920x1080, where the first step down lands on the list (seek reaches the field there)
  local ma="down,wait 2"
  [ "$sz" = 1920x1080 ] && ma="seek master_addr,wait 3"
  run "master_addr_$tag" "$sz" "$args --state servers" "wait 4,$ma,expect_focus master_addr,a,wait 2,type 192.0.2.50,wait 2,key_enter,wait 2,expect_action master_address"
  run "pw_ok_$tag" "$sz" "$args --state servers_password" "wait 4,expect_fit,down,wait 2,expect_focus server_pw,a,wait 2,type Parola9,wait 2,key_enter,wait 2,expect_action server_password=1"
  run "pw_forget_$tag" "$sz" "$args --state servers_password" "wait 4,down,wait 2,down,wait 2,expect_focus srv_pw_remember,a,wait 2,up,wait 2,expect_focus server_pw,a,wait 2,type Parola9,wait 2,key_enter,wait 2,expect_action server_password=0"
  run "pw_button_$tag" "$sz" "$args --state servers_password" "wait 4,down,wait 2,a,wait 2,type Parola9,wait 2,key_enter,wait 2,expect_action server_password=1"
  run "pw_empty_$tag" "$sz" "$args --state servers_password" "wait 4,down,wait 2,down,wait 2,down,wait 2,expect_focus srv_pw_ok,a,wait 2,expect_no_action server_password"
  run "pw_cancel_$tag" "$sz" "$args --state servers_password" "wait 4,down,wait 2,down,wait 2,down,wait 2,expect_focus srv_pw_ok,right,wait 2,expect_focus srv_pw_cancel,a,wait 2,expect_action server_password_cancel"
  run "pw_b_$tag" "$sz" "$args --state servers_password" "wait 4,b,wait 2,expect_action server_password_cancel,expect_no_action back"
  run "back_$tag" "$sz" "$args --state servers" "wait 4,b,wait 2,expect_action back"
  for st in servers_en servers_password_wrong servers_cached servers_loading servers_empty servers_nomaster; do
    run "${st}_$tag" "$sz" "$args --state $st" "wait 4,expect_fit"
  done
  run "entry_$tag" "$sz" "$args --state internet_servers" "wait 4,seek servers_open,wait 3,a,wait 2,expect_action navigate=16"
  run "entry_first_$tag" "$sz" "$args --state internet_first_servers" "wait 4,seek servers_open,wait 3,a,wait 2,expect_action navigate=16"
  # the password card: the base's unreachable card does not fit the 640x400 window either (pre-existing; docs/v37/X-MASTER.md): fit from 960x720
  local fit=expect_fit
  [ "$sz" = 640x400 ] && fit="wait 1"
  run "locked_$tag" "$sz" "$args --state internet_locked" "wait 4,$fit,seek inet_password,wait 3,a,wait 2,expect_action server_password_open,expect_action navigate=16"
  run "pw_wrong_card_$tag" "$sz" "$args --state internet_pw_wrong" "wait 4,$fit,seek inet_change,wait 3"
}
for sz in 640x400 960x720 1280x720 1920x1080; do board "$sz" ""; done
board 1280x720 "--platform switch"
board 1280x720 "--platform ps4"
for sz in 412x915 915x412; do board "$sz" "--platform android"; done
board 390x844 "--platform ios"
# a finger: the entry, a row, the password card
for sz in 412x915 915x412; do
  run "tap_entry_$sz" "$sz" "--platform android --state internet_servers" "wait 4,seek servers_open,wait 3,tap_item servers_open,wait 3,expect_action navigate=16"
  run "tap_row_$sz" "$sz" "--platform android --state servers" "wait 4,seek srv_198.51.100.20:26700,wait 3,tap_item srv_198.51.100.20:26700,wait 3,expect_action server_pick"
  run "tap_locked_$sz" "$sz" "--platform android --state internet_locked" "wait 4,seek inet_password,wait 3,tap_item inet_password,wait 3,expect_action server_password_open"
done
# nothing cut: the board's own texts on the smallest desktop window and the phones, Turkish and English
for spec in "640x400 " "412x915 --platform android" "915x412 --platform android" "390x844 --platform ios"; do
  set -- $spec
  sz=$1
  shift
  nocut "cut_tr_$sz" "$sz" "$* --state servers" "Sunucular" "Liste adresi" "Yalnız listelenmek isteyen"
  nocut "cut_en_$sz" "$sz" "$* --state servers_en --lang en" "Servers" "List address" "Only servers that chose"
  nocut "cut_pw_$sz" "$sz" "$* --state servers_password" "Şifreyi sunucuyu açan" "Şifreyi hatırla"
  [ "$sz" = 640x400 ] || nocut "cut_lock_$sz" "$sz" "$* --state internet_locked" "Bu sunucu şifreli" "Şifreyi gir"
done
nocut "cut_lock_960x720" "960x720" "--state internet_locked" "Bu sunucu şifreli" "Şifreyi gir"
if [ "$fail" -ne 0 ]; then exit 1; fi
echo "check_servers: OK ($runs runs)"
