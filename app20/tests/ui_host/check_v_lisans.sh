#!/usr/bin/env bash
# check_v_lisans.sh UI_HOST -- [3.7 V-LISANS] Hakkında's licence list and texts, per platform and window: every component of the platform
# has its row (tools/licences/components.json is the source), and a text shows its holder, licence and first lines.
set -uo pipefail
host="${1:?usage: check_v_lisans.sh UI_HOST}"
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fail=0; n=0
bad() { echo "FAIL $*"; fail=1; }
py() { python3 -I - "$root/tools/licences/components.json" "$@"; }
rows() {   # the titles of a product's rows, as licences.py title() writes them
  py "$1" <<'PY'
import json, re, sys
d = json.load(open(sys.argv[1], encoding="utf-8"))
for c in d["components"]:
    if sys.argv[2] in c["products"]:
        print(c["id"])
PY
}
for spec in "mac:about_licences:--platform mac" "switch:about_licences_switch:--platform switch" "ps4:about_licences_ps4:--platform ps4"; do
  IFS=: read -r product state args <<< "$spec"
  for sz in 800x600; do   # one size: the focus map walks every row (about 40 s each)
    # every row is an item of the list: the focus map names them (rows below the fold as well)
    # shellcheck disable=SC2086
    "$host" --headless --quiet --state $state $args --size $sz --focus-map "$tmp/m" > "$tmp/log" 2>&1 || { bad "$product $sz: ui_host failed: $(tail -1 "$tmp/log")"; continue; }
    map=$(cat "$tmp"/m*.json)
    for id in $(rows "$product"); do
      n=$((n + 1))
      grep -qF "about_c_$id\"" <<< "$map" || bad "$product $sz: no row for $id"
    done
    have=$(grep -oE 'about_c_[a-z0-9_-]+' <<< "$map" | LC_ALL=C sort -u | wc -l | tr -d ' ')
    want=$(rows "$product" | wc -l | tr -d ' ')
    [ "$have" = "$want" ] || bad "$product $sz: $have rows, the list has $want"
  done
done
# the first lines of a text: name, licence, holder, source address, then the notice itself
draws() { local out; n=$((n + 1)); out=$("$host" --headless --quiet --state "$1" --size 1280x720 --time 2 --pad "wait 4,$2" 2>&1) || bad "$1: $(tail -1 <<< "$out")"; }
draws about_ndsrecomp "expect_drawn_text Matthew Stanley,expect_drawn_text recompiler/support/sha1,expect_drawn_text MIT License"
draws about_melonds "expect_drawn_text melonDS team,expect_drawn_text GPL-3.0-or-later"
draws about_rust "expect_drawn_text aead 0.5.2"
draws about_octoblast "expect_drawn_text github.com/playoctoblast/octoblast,expect_drawn_text Gemini,expect_drawn_text ChatGPT"
if [ "$fail" != 0 ]; then echo "check_v_lisans: FAIL"; exit 1; fi
echo "check_v_lisans: OK ($n checks)"
