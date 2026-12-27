#!/usr/bin/env bash
# check_lancast.sh UI_HOST -- [3.7 P-LANCAST] (owner ruling 354) watching a LAN room over the internet. Run by check_states.sh
# (CTest "ui_host_states").
#   * the texts (TR and EN; docs/v37/P-LANCAST.md, ruling 429) are in the binary;
#   * the room: the owner's switch "İnternetten izlenebilsin" emits set_room_cast=1 from off and =0 from on, by finger / click and by the
#     pad walk, on the desktop shapes, the Switch, the PS4, Android (portrait) and the iPhone; a member has no switch item, the badge is drawn;
#   * İnternetten Oyna: a cast row's only button is "İzle" (spectate_room); its join button's place shows "Yerel oda" and is no pad stop
#     (the join button never emits); desktop shapes, the Switch, Android, TR and EN;
#   * the layout checks (48 dp targets, nothing outside its frame) on every phone size for the states above;
#   * geometry (the focus map): the switch is enabled, reached by the pad, inside the window and overlaps no other item.
set -euo pipefail
host=${1:?usage: check_lancast.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
fail=0
n=0
bad() { echo "check_lancast: FAIL $*" >&2; fail=1; }

for t in 'İnternetten izlenebilsin' 'Allow watching over the internet' 'Bu oda internetten izlenebilir' \
         'This room can be watched over the internet' 'Yerel oda' 'LAN room'; do
  n=$((n + 1))
  LC_ALL=C grep -aqF "$t" "$host" || bad "text not in $host: $t"
done

run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 o
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[sfx\]\|^\[sonan\]' | tail -2 | tr '\n' ' ')"
  fi
}
must_fail() {   # name | size | ui_host args | pad script: the script must NOT pass (an item that must not exist, an action that must not come)
  local name=$1 size=$2 args=$3 script=$4
  n=$((n + 1))
  # shellcheck disable=SC2086
  if "$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" >/dev/null 2>&1; then bad "$name ($size $args): passed"; fi
}

# the room: the owner's switch, both ways
for sz in 1920x1080 1280x720 1280x800 1024x576 960x720; do
  run room_off_$sz "$sz" "--state room_cast_owner" "wait 3,tap_item cast_room,wait 2,expect_action set_room_cast=1"
  run room_on_$sz "$sz" "--state room_cast_owner_on" "wait 3,tap_item cast_room,wait 2,expect_action set_room_cast=0"
done
run room_on_en 1280x720 "--state room_cast_owner_on_en" "wait 3,tap_item cast_room,wait 2,expect_action set_room_cast=0"
run room_switch 1280x720 "--platform switch --state room_cast_owner" "wait 3,tap_item cast_room,wait 2,expect_action set_room_cast=1"
run room_ps4 1920x1080 "--platform ps4 --state room_cast_owner" "wait 3,tap_item cast_room,wait 2,expect_action set_room_cast=1"
for sz in 412x915 360x800; do
  run room_phone_$sz "$sz" "--platform android --state room_cast_owner" "wait 3,tap_item cast_room,wait 2,expect_action set_room_cast=1"
done
run room_ios 393x852 "--platform ios --state room_cast_owner_on" "wait 3,tap_item cast_room,wait 2,expect_action set_room_cast=0"
# the pad walk reaches it (A = the same action)
for sz in 1280x720 1920x1080; do
  run room_walk_$sz "$sz" "--state room_cast_owner" "wait 3,seek cast_room,a,wait 2,expect_action set_room_cast=1"
done
run room_walk_switch 1280x720 "--platform switch --state room_cast_owner_on" "wait 3,seek cast_room,a,wait 2,expect_action set_room_cast=0"
run room_walk_phone 412x915 "--platform android --state room_cast_owner" "wait 3,seek cast_room,a,wait 2,expect_action set_room_cast=1"
# a member: the badge, no switch
must_fail member_switch 1280x720 "--state room_cast_member" "wait 3,tap_item cast_room"
must_fail member_switch_phone 412x915 "--platform android --state room_cast_member_en" "wait 3,tap_item cast_room"
# [3.7 P-CILA H-412] a Switch local-play (LDN) room has no internet: neither the owner's switch nor the badge (the Wi-Fi Switch room above has both)
run ldn_no_cast 1280x720 "--state room_switch_ldn_cast" \
  "wait 3,expect_drawn_text Lokal Oyun,expect_no_drawn_text İnternetten izlenebilsin,expect_no_drawn_text Bu oda internetten izlenebilir"
run ldn_no_cast_en 1280x720 "--state room_switch_ldn_cast --lang en" \
  "wait 3,expect_drawn_text Local Play,expect_no_drawn_text Allow watching over the internet,expect_no_drawn_text This room can be watched"
must_fail ldn_no_switch_item 1280x720 "--state room_switch_ldn_cast" "wait 3,tap_item cast_room"
# İnternetten Oyna: the cast row (index 2) watches, never joins
for sz in 1920x1080 1280x720 1024x576; do
  run list_watch_$sz "$sz" "--state internet_cast" "wait 3,tap_item watch_2,wait 2,expect_action spectate_room"
  must_fail list_join_$sz "$sz" "--state internet_cast" "wait 3,tap_item join_2,wait 2,expect_action join_room"
done
run list_watch_en 1280x720 "--state internet_cast_en" "wait 3,tap_item watch_2,wait 2,expect_action spectate_room"
run list_watch_lobby 1280x720 "--state internet_cast_lobby" "wait 3,tap_item watch_2,wait 2,expect_action spectate_room"
run list_watch_switch 1280x720 "--state internet_cast_switch" "wait 3,tap_item watch_2,wait 2,expect_action spectate_room"
run list_walk_switch 1280x720 "--state internet_cast_switch" "wait 12,seek watch_2,wait 8,expect_focus watch_2,a,wait 8,expect_action spectate_room"
for sz in 412x915 360x800; do
  run list_watch_phone_$sz "$sz" "--state internet_cast_phone" "wait 3,tap_item watch_2,wait 2,expect_action spectate_room"
  run list_watch_phone_lobby_$sz "$sz" "--state internet_cast_lobby_phone" "wait 3,tap_item watch_2,wait 2,expect_action spectate_room"
done
# the layout checks on every phone size
for sz in 360x800 412x915 800x360 915x412; do
  for st in room_cast_owner room_cast_owner_on room_cast_member_en internet_cast_phone internet_cast_lobby_phone; do
    n=$((n + 1))
    if ! "$host" --quiet --headless --platform android --layout-check --frames 3 --shot "$st" "$sz" "$out/x.png" >/dev/null 2>"$out/lc.log"; then
      bad "layout $st $sz: $(head -3 "$out/lc.log" | tr '\n' ' ')"
    fi
  done
done
# geometry on the desktop window shapes and the consoles
geom() {
  local st=$1 sz=$2 plat=$3 item=$4 tag="g_${1}_${2}_${3}"
  n=$((n + 1))
  if ! "$host" --headless --quiet --platform "$plat" --state "$st" --size "$sz" --focus-map "$out/$tag" >"$out/$tag.log" 2>&1; then
    bad "$tag: ui_host failed: $(tail -2 "$out/$tag.log" | tr '\n' ' ')"
    return
  fi
  python3 -I - "$out/$tag.json" "$item" <<'PY' || bad "$tag: geometry"
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
w, h = d["size"]
it = next((x for x in d["items"] if x["name"] == sys.argv[2]), None)
if it is None:
    sys.exit("no item " + sys.argv[2])
errs = []
x0, y0, x1, y1 = it["rect"]
if not it["enabled"]:
    errs.append("disabled")
if not it["reached"]:
    errs.append("never reached by the d-pad walk")
if x0 < 0 or x1 > w or (not it["scrolled"] and (y0 < 0 or y1 > h)):
    errs.append("outside the window %s" % it["rect"])
if y1 - y0 < 30:
    errs.append("too small %s" % it["rect"])
for o in d["items"]:
    if o is it or o["scrolled"] != it["scrolled"]:
        continue
    a0, b0, a1, b1 = o["rect"]
    if min(x1, a1) - max(x0, a0) > 1 and min(y1, b1) - max(y0, b0) > 1:
        errs.append("overlaps %s" % o["name"])
if errs:
    sys.exit(sys.argv[2] + ": " + "; ".join(errs))
PY
}
for sz in 1920x1080 1280x720 1280x800 1024x576 960x720; do
  geom room_cast_owner "$sz" mac cast_room
  geom room_cast_owner_on "$sz" mac cast_room
done
geom room_cast_owner 1280x720 switch cast_room
geom room_cast_owner 1920x1080 ps4 cast_room
if [ "$fail" -ne 0 ]; then
  echo "check_lancast: FAILED" >&2
  exit 1
fi
echo "check_lancast: OK ($n checks)"
