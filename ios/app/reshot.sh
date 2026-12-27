#!/usr/bin/env bash
# reshot.sh OUT [DEVICE] -- IOS-1: take the app's own screenshot again on a device where the TEST app is already installed (run_device.sh made a
# black one because the screen was locked: the app does not draw then). Waits (retry every 2 min, at most WAIT_MIN = 60 min) until the device
# is unlocked, relaunches the app, sends the automation command `shot <name>`, pulls the PNG and checks that it is not black.
#   OUT = a new local folder (outside the git tree). NAME env (default "setup"), DEVICE default "iPad Air 11-inch (M3)".
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
OUT="${1:?usage: reshot.sh OUT [DEVICE]}"; DEVICE="${2:-iPad Air 11-inch (M3)}"; NAME="${NAME:-setup}"
BID=org.octoblast.app.test
case "$OUT" in "$REPO"/*) echo "reshot: OUT must be outside the git tree" >&2; exit 2 ;; esac
[ ! -e "$OUT" ] || { echo "reshot: $OUT exists" >&2; exit 2; }
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
say() { echo "[reshot $(date +%H:%M:%S)] $*"; }
J="$OUT/.dev.json"
xcrun devicectl list devices --json-output "$J" > /dev/null 2>&1 || true
DEV_ID="$(DEVICE="$DEVICE" python3 -I -c '
import json, os, sys
m = [x for x in json.load(open(sys.argv[1])).get("result", {}).get("devices", [])
     if os.environ["DEVICE"] in (x.get("hardwareProperties", {}).get("marketingName"), x.get("hardwareProperties", {}).get("productType"))]
print(m[0].get("identifier", "") if len(m) == 1 else "")' "$J")"
rm -f "${J:?}"
[ -n "$DEV_ID" ] || { echo "reshot: need exactly one '$DEVICE'" >&2; exit 1; }
D=(--device "$DEV_ID"); CONT=(--domain-type appDataContainer --domain-identifier "$BID")
mask() { python3 -I "$REPO/ios/bench/mask.py"; }
locked() {
  local j="$OUT/.lock.json"
  xcrun devicectl device info lockState "${D[@]}" --json-output "$j" > /dev/null 2>&1 || true
  python3 -I -c '
import json, sys
try: print("locked" if json.load(open(sys.argv[1])).get("result", {}).get("passcodeRequired") else "unlocked")
except Exception: print("unknown")' "$j"
  rm -f "${j:?}"
}
end=$(( $(date +%s) + ${WAIT_MIN:-60} * 60 ))
while [ "$(date +%s)" -lt "$end" ]; do
  if [ "$(locked)" = unlocked ]; then
    xcrun devicectl device process launch "${D[@]}" --terminate-existing "$BID" 2>&1 | mask > "$OUT/launch.log" || true
    sleep 7
    printf 'shot %s\n' "$NAME" > "$OUT/.cmd"
    xcrun devicectl device copy to "${D[@]}" "${CONT[@]}" --source "$OUT/.cmd" --destination Documents/octoblast_cmd.txt > /dev/null 2>&1 || true
    rm -f "${OUT:?}/.cmd"; sleep 4
    rm -f "$OUT/$NAME.png"
    if xcrun devicectl device copy from "${D[@]}" "${CONT[@]}" --source "Documents/shots/$NAME.png" --destination "$OUT/$NAME.png" > /dev/null 2>&1; then
      v="$(python3 -I "$REPO/ios/app/nonblack.py" "$OUT/$NAME.png")"; say "screenshot: $v"
      case "$v" in NONBLACK*) xcrun devicectl device copy from "${D[@]}" "${CONT[@]}" --source Documents/octoblast.log --destination "$OUT/.raw.log" > /dev/null 2>&1 && mask < "$OUT/.raw.log" > "$OUT/octoblast.log"; rm -f "${OUT:?}/.raw.log"; exit 0 ;; esac
    fi
  else
    say "device not unlocked; next try in 2 min"
  fi
  sleep 120
done
say "gave up"; exit 1
