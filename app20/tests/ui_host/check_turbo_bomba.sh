#!/usr/bin/env bash
# check_turbo_bomba.sh UI_HOST -- [3.6 TURBO-BOMBA] the room's "Turbo bomba" and [3.6 TURBO-AYAR, ruling 292] the player's "Turbo bomba"
# setting (no separate turbo key). Run by check_states.sh (CTest "ui_host_states").
#   * the texts (PROPOSED, TR and EN) are in the binary; the removed key's texts are not;
#   * "Oda kur" (İnternet and LAN): the "Turbo bomba" switch emits set_room_turbo=2 from Kapalı and =0 from Açık, by finger / click and by
#     the pad walk, on the desktop shapes, the Switch, Android (portrait, landscape) and the iPhone; TR and EN;
#   * the room's strip: the owner's switch emits set_room_turbo (index 1) both ways; a member sees the choice as text (no switch item);
#   * [TURBO-AYAR] Ayarlar: the "Turbo bomba" switch (Kontroller panel) emits set_bomb_turbo=1 from Kapalı and =0 from Açık, by finger /
#     click and by the pad walk, on the desktop shapes, the Switch, the PS4, Android (portrait, landscape) and the iPhone; TR and EN;
#   * [TURBO-AYAR] Kontroller lists no turbo row any more (keyboard and pad pages); the touch controller has no Turbo button (a match with
#     the setting on draws the usual controls: the layout check's disc list has no "turbo");
#   * the layout checks (48 dp targets, nothing outside its frame, the touch controller's discs inside their rectangles and apart) on
#     every phone size for the states above;
#   * geometry (the focus map): the switches are enabled, inside the window and overlap no other item.
set -euo pipefail
host=${1:?usage: check_turbo_bomba.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
fail=0
n=0
bad() { echo "check_turbo_bomba: FAIL $*" >&2; fail=1; }

for t in 'Turbo bomba' 'Turbo bomb' 'Bomba tuşunu basılı tutunca art arda bırakır (oda izin verirse).' \
         'Hold the bomb key to drop again and again (if the room allows it).'; do
  n=$((n + 1))
  LC_ALL=C grep -aqF "$t" "$host" || bad "text not in $host: $t"
done
for t in 'Turbo bomba (basılı tut; oda izin verirse)' 'Turbo bomb (hold; if the room allows it)'; do   # [TURBO-AYAR] the removed key's row
  n=$((n + 1))
  if LC_ALL=C grep -aqF "$t" "$host"; then bad "the removed turbo key's text is still in $host: $t"; fi
done

run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 o
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! o=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    bad "$name ($size $args): $(echo "$o" | grep -v '^\[sfx\]\|^\[sonan\]' | tail -2 | tr '\n' ' ')"
  fi
}
# "Oda kur": a finger / click on the switch (the value, never a toggle of a stored setting: 2 from Kapalı, 0 from Açık)
for sz in 1920x1080 1280x720 1280x800 1024x576; do
  run tap_inet_off_$sz "$sz" "--state internet" "wait 3,tap_item turbo_inet,wait 2,expect_action set_room_turbo=2"
  run tap_inet_on_$sz "$sz" "--state internet_turbo_on" "wait 3,tap_item turbo_inet,wait 2,expect_action set_room_turbo=0"
  run tap_lan_on_$sz "$sz" "--state lan_turbo_on" "wait 3,tap_item turbo_lan,wait 2,expect_action set_room_turbo=0"
done
run tap_inet_en 1280x720 "--lang en --state internet" "wait 3,tap_item turbo_inet,wait 2,expect_action set_room_turbo=2"
run tap_lan_switch 1280x720 "--platform switch --state lan_turbo_on" "wait 3,tap_item turbo_lan,wait 2,expect_action set_room_turbo=0"
# phones (the fixtures' phone hosts LAN rooms; its İnternet page has no create rows, as for the ceiling): portrait in one list, landscape
# in the left column, which scrolls (the switch is under the fold: the wheel first)
for sz in 412x915 360x800; do
  run tap_lan_phone_off_$sz "$sz" "--platform android --state lan" "wait 3,tap_item turbo_lan,wait 2,expect_action set_room_turbo=2"
  run tap_lan_phone_on_$sz "$sz" "--platform android --state lan_turbo_on" "wait 3,tap_item turbo_lan,wait 2,expect_action set_room_turbo=0"
done
for sz in 915x412 800x360; do
  run tap_lan_phone_on_$sz "$sz" "--platform android --state lan_turbo_on" "wait 3,wheel create_lan -6,wait 3,tap_item turbo_lan,wait 2,expect_action set_room_turbo=0"
done
run tap_lan_ios 393x852 "--platform ios --state lan_turbo_on" "wait 3,tap_item turbo_lan,wait 2,expect_action set_room_turbo=0"
# the pad walk reaches the switch from where the screen opens (A = the same action)
for sz in 1280x720 1920x1080; do
  run walk_inet_$sz "$sz" "--state internet" "wait 3,seek turbo_inet,a,wait 2,expect_action set_room_turbo=2"
  run walk_lan_$sz "$sz" "--state lan_turbo_on" "wait 3,seek turbo_lan,a,wait 2,expect_action set_room_turbo=0"
done
run walk_switch 1280x720 "--platform switch --state internet" "wait 3,seek turbo_inet,a,wait 2,expect_action set_room_turbo=2"
run walk_phone 412x915 "--platform android --state lan_turbo_on" "wait 3,seek turbo_lan,a,wait 2,expect_action set_room_turbo=0"
# the room's strip: the owner's switch (index 1), desktop and phone; the member has no switch
for sz in 1280x720 1920x1080; do
  run room_host_$sz "$sz" "--state room_turbo_host" "wait 3,tap_item turbo_room,wait 2,expect_action set_room_turbo=0"
done
run room_host_walk 1280x720 "--state room_turbo_host" "wait 3,seek turbo_room,a,wait 2,expect_action set_room_turbo=0"
for sz in 412x915 360x800; do   # (a phone in landscape shows no ceiling strip in the room: Oda kur only, as for the ceiling)
  run room_host_phone_$sz "$sz" "--platform android --state room_turbo_host" "wait 3,tap_item turbo_room,wait 2,expect_action set_room_turbo=0"
done
n=$((n + 1))
if "$host" --headless --quiet --state room_turbo_member_en --size 1280x720 --time 2 --pad "wait 3,tap_item turbo_room" >/dev/null 2>&1; then
  bad "a member's room has a turbo switch item"
fi
# [TURBO-AYAR] Ayarlar "Turbo bomba": a finger / click on the other cell, desktop shapes, consoles, phones (the phone's board scrolls: the
# pad walk brings the row into view), TR and EN
for sz in 1920x1080 1280x720 1280x800 1024x576 960x720; do
  run set_off_$sz "$sz" "--state settings" "wait 3,tap_item bomb_turbo/seg1,wait 2,expect_action set_bomb_turbo=1"
  run set_on_$sz "$sz" "--state settings_turbo_on" "wait 3,tap_item bomb_turbo/seg0,wait 2,expect_action set_bomb_turbo=0"
done
run set_en 1280x720 "--lang en --state settings" "wait 3,tap_item bomb_turbo/seg1,wait 2,expect_action set_bomb_turbo=1"
run set_on_en 1280x720 "--state settings_turbo_on_en" "wait 3,tap_item bomb_turbo/seg0,wait 2,expect_action set_bomb_turbo=0"
run set_switch 1280x720 "--platform switch --state settings" "wait 3,tap_item bomb_turbo/seg1,wait 2,expect_action set_bomb_turbo=1"
run set_ps4 1920x1080 "--platform ps4 --state settings" "wait 3,tap_item bomb_turbo/seg1,wait 2,expect_action set_bomb_turbo=1"
for sz in 1280x720 1920x1080; do   # the pad walk reaches it (A on the other cell)
  run set_walk_$sz "$sz" "--state settings" "wait 3,seek bomb_turbo/seg1,a,wait 2,expect_action set_bomb_turbo=1"
done
run set_walk_switch 1280x720 "--platform switch --state settings_turbo_on" "wait 3,seek bomb_turbo/seg0,a,wait 2,expect_action set_bomb_turbo=0"
for sz in 412x915 360x800 915x412 800x360; do
  run set_phone_$sz "$sz" "--platform android --state settings" "wait 3,seek bomb_turbo/seg1,a,wait 2,expect_action set_bomb_turbo=1"
done
run set_phone_on 412x915 "--platform android --state settings_turbo_on" "wait 3,seek bomb_turbo/seg0,a,wait 2,expect_action set_bomb_turbo=0"
run set_ios 393x852 "--platform ios --state settings" "wait 3,seek bomb_turbo/seg1,a,wait 2,expect_action set_bomb_turbo=1"
# [TURBO-AYAR] Kontroller has no turbo row (P1's keyboard page, P1's pad page; desktop and phone): no TURBO_* item in the focus map
noturbo() {
  local st=$1 sz=$2 plat=$3 tag="nt_${1}_${2}_${3}"
  n=$((n + 1))
  if ! "$host" --headless --quiet --platform "$plat" --state "$st" --size "$sz" --focus-map "$out/$tag" >"$out/$tag.log" 2>&1; then
    bad "$tag: ui_host failed: $(tail -2 "$out/$tag.log" | tr '\n' ' ')"
    return
  fi
  python3 -I - "$out/$tag.json" <<'PY' || bad "$tag: a turbo row on Kontroller"
import json, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
names = [x["name"] for x in d["items"]]
if not any(n.startswith("bind_0_") for n in names):
    sys.exit("no binding rows at all (wrong page?)")
t = [n for n in names if "TURBO" in n.upper()]
if t:
    sys.exit("turbo items: %s" % t)
PY
}
noturbo controls_p1_keyboard 1280x720 mac
noturbo controls_p1_pad 1280x720 mac
noturbo controls_p1_pad 1280x720 switch
noturbo controls_p1_keyboard 412x915 android
# the layout checks on every phone size
for sz in 360x800 412x915 800x360 915x412; do
  for st in lan_turbo_on room_turbo_host room_turbo_member_en match_touch_turbo_on settings settings_turbo_on controls_p1_keyboard; do
    n=$((n + 1))
    if ! "$host" --quiet --headless --platform android --layout-check --frames 3 --shot "$st" "$sz" "$out/x.png" >/dev/null 2>"$out/lc.log"; then
      bad "layout $st $sz: $(head -3 "$out/lc.log" | tr '\n' ' ')"
    fi
  done
done
n=$((n + 1))
if ! "$host" --quiet --headless --platform ios --layout-check --frames 3 --shot match_touch_turbo_on 393x852 "$out/x.png" >/dev/null 2>"$out/lc.log"; then
  bad "layout match_touch_turbo_on ios: $(head -3 "$out/lc.log" | tr '\n' ' ')"
fi
# geometry on the desktop window shapes: the switch is enabled, inside the window, overlaps no other item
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
  geom internet "$sz" mac turbo_inet
  geom lan_turbo_on "$sz" mac turbo_lan
  geom room_turbo_host "$sz" mac turbo_room
done
geom internet 1280x720 switch turbo_inet
for sz in 1920x1080 1280x720 1280x800 1024x576 960x720; do   # [TURBO-AYAR] Ayarlar' switch (both cells)
  geom settings "$sz" mac bomb_turbo/seg0
  geom settings "$sz" mac bomb_turbo/seg1
done
geom settings 1280x720 switch bomb_turbo/seg1
geom settings 1920x1080 ps4 bomb_turbo/seg1
geom settings 412x915 android bomb_turbo/seg1
geom lan_turbo_on 412x915 android turbo_lan
geom room_turbo_host 412x915 android turbo_room
[ "$fail" = 0 ] && echo "check_turbo_bomba: OK ($n)" || exit 1
