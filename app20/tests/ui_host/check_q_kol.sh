#!/usr/bin/env bash
# check_q_kol.sh UI_HOST -- [3.7 Q-KOL] H-474: every hint that names a pad button names the one that does it on the pad in hand: the right button
# confirms (the game's A), the bottom one goes back, the menu button is held. Off the consoles by the kind of pad (input.pad_ps / input.pad_family,
# host/common/input_kind.h pad_words), the Switch and the PS4 as they were. A symbol drawn as a shape counts as its character. Run by check_states.sh.
set -euo pipefail
host=${1:?usage: check_q_kol.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
dir="$(cd "$(dirname "$0")" && pwd)/states"
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0
n=0
# state | platform preset | "pad_ps": n, "pad_family": n  -> a copy of the state with that pad in the hand
make() {
  python3 -I - "$dir/$1.json" "$tmp/s.json" "$2" "$3" <<'PY'
import json, re, sys
src, out, preset, pad = sys.argv[1:]
text = re.sub(r"^\s*//.*$", "", open(src, encoding="utf-8").read(), flags=re.M)
d = json.loads(re.sub(r"\s//[^\"\n]*$", "", text, flags=re.M))
d["platform"] = {"preset": preset}
d.setdefault("input", {}).update({"last_device": "pad"}, **json.loads("{%s}" % pad))
json.dump(d, open(out, "w", encoding="utf-8"), ensure_ascii=False)
PY
}
run() {   # name | state | preset | pad | lang | pad script
  local out
  n=$((n + 1))
  make "$2" "$3" "$4"
  if ! out=$("$host" --headless --quiet --lang "$5" --state "$tmp/s.json" --size 1280x720 --time 2 --pad "device pad,wait 4,$6" 2>&1); then
    echo "check_q_kol: FAIL $1 ($5): $(echo "$out" | grep -v '^\[' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
# pad | preset | json | confirm | back | the menu button held | "Press it" in Turkish
pads() {
  local O=$'\xE2\x97\x8B' X=$'\xE2\x9C\x95' M=$'\xE2\x88\x92'
  local p
  for p in ios mac windows android; do
    one "xbox_$p" "$p" '"pad_family": 1' B A VIEW "B'ye"
    one "nintendo_$p" "$p" '"pad_family": 2' A B "$M" "A'ya"
    one "dualsense_$p" "$p" '"pad_ps": 5' "$O" "$X" CREATE "$O"
  done
  one xbox360 windows '"pad_family": 3' B A BACK "B'ye"
  one unknown mac '"pad_ps": 0' B A "Menü tuşu" "B'ye"   # [3.7 T-CILASON 3] KOL-3
  one unknown_ios ios '"pad_ps": 0' B A "Menü tuşu" "B'ye"
  one ds4 mac '"pad_ps": 4' "$O" "$X" SHARE "$O"
  one switch switch '"pad_ps": 0' A B "$M" "A'ya"
  one ps4 ps4 '"pad_ps": 0' "$O" "$X" "" "$O"
}
one() {
  local name=$1 pre=$2 pad=$3 ok=$4 back=$5 menu=$6 press=$7 wrong
  local shape=0; case "$ok" in A | B) ;; *) shape=1 ;; esac
  if [ "$shape" = 1 ]; then   # the shape and the words around it are drawn one by one
    run "${name}_menu" match_menu "$pre" "$pad" tr "expect_drawn_text $back,expect_drawn_text : devam,expect_no_drawn_text $ok"
    run "${name}_menu" match_menu "$pre" "$pad" en "expect_drawn_text $back,expect_drawn_text : resume,expect_no_drawn_text $ok"
    run "${name}_bets" match_bahis_open_menu "$pre" "$pad" tr "tap_item m_bahis,wait 3,device pad,wait 3,expect_drawn_text $ok,expect_drawn_text $back"
  else
    wrong=$ok
    run "${name}_menu" match_menu "$pre" "$pad" tr "expect_drawn_text $back: devam,expect_no_drawn_text $wrong: devam"
    run "${name}_menu" match_menu "$pre" "$pad" en "expect_drawn_text $back: resume,expect_no_drawn_text $wrong: resume"
    run "${name}_bets" match_bahis_open_menu "$pre" "$pad" tr "tap_item m_bahis,wait 3,device pad,wait 3,expect_drawn_text $ok: seç"
  fi
  run "${name}_note" match_bahis_open_pad "$pre" "$pad" tr "expect_bahis_text $ok ile onayla"
  run "${name}_note" match_bahis_open_pad "$pre" "$pad" en "expect_bahis_text confirm with $ok."
  run "${name}_ok" match_ok_reminder "$pre" "$pad" tr "expect_bahis_text ok_reminder:Devam etmek için $press"
  run "${name}_ok" match_ok_reminder "$pre" "$pad" en "expect_bahis_text ok_reminder:Press $ok to continue"
  [ -z "$menu" ] || run "${name}_pill" match "$pre" "$pad" tr "expect_drawn_text $menu,expect_drawn_text basılı tut: menü"
}
pads
[ "$fail" = 0 ] && echo "check_q_kol: OK ($n cases)" || exit 1
