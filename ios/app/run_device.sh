#!/usr/bin/env bash
# run_device.sh BUILD OUT [DEVICE] -- IOS-1 (docs/v35/IOS-1.md): install the signed Octoblast TEST app on ONE paired iPad/iPhone, start it, take
# the app's own screenshot (its automation verb `shot`, written into the app's Documents and pulled with devicectl; nothing is sent to any
# Mac app), pull the app's log, and LEAVE the app installed and running.
#
#   BUILD  = the folder of ios/app/build.sh (ios/Release-iphoneos/octoblast.app, signed: `OCTO_DEVICES=... build.sh BUILD ios`)
#   OUT    = a new local folder on this Mac for the results (never inside the git tree)
#   DEVICE = the device's marketing name or product type as `xcrun devicectl list devices` shows them (default "iPad Air 11-inch (M3)")
# Touches nothing on the device but the TEST app org.octoblast.app.test and that app's own data container. No game file is copied.
# Device identifiers (UDID, ECID, serial), the device's own name and the team id never reach OUT: devicectl's output is masked, its JSON
# files are read and deleted at once, the pulled log is masked too.
# Env: TRUST_WAIT_MIN (default 60): the first install of a free-team app says "Untrusted Developer" until the owner taps
#      Settings > General > VPN & Device Management > 'Apple Development: ...' > Trust; the script retries a launch every 2 min for at most
#      that many minutes and leaves the app installed. SHOTS: space-separated automation commands run one by one after the start
#      (default "shot setup"). MEASURE=<seconds, 1 to 60>: instead of SHOTS, every display filter is measured with the eight-player load
#      (app20/host/desktop/filter_measure.h), silently and without a touch; OUT/filter_measure.jsonl is the result, printed as a table
#      (docs/v37/Q-IOS5.md). The app must have its game file. The device must stay unlocked with the app in front (about 90 s + 10 x MEASURE).
#      ENCODE=<a .blt2rep on this Mac> [3.7 Q-IOS4]: instead of SHOTS, the recording is copied into the app's Documents/replays, analysed,
#      and made into «Maç özeti» at Normal and then at «Yüksek» (framed, captions), silently and without a touch. The recording is taken by its name in the
#      app's own list, never by its place [A-143]; a refused analysis or video ends the run with the app's reason and rc 1. The times, frame counts and
#      the encoder's line are printed (OUT/encode.txt). The share sheet the app opens after each video is closed by the app itself after 3 s
#      (BLT2_SHARE_SHEET_AUTOCLOSE). The videos stay in the app's Documents/clips (the Files app shows them). Up to about 40 minutes.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
BUILD="${1:?usage: run_device.sh BUILD OUT [DEVICE]}"
OUT="${2:?usage: run_device.sh BUILD OUT [DEVICE]}"
DEVICE="${3:-iPad Air 11-inch (M3)}"
BUILD="$(cd "$BUILD" && pwd)"
BID=org.octoblast.app.test
APP="$BUILD/ios/Release-iphoneos/octoblast.app"
case "$OUT" in "$REPO"/*) echo "run_device: OUT must be outside the git tree" >&2; exit 2 ;; esac
[ ! -e "$OUT" ] || { echo "run_device: $OUT exists; give a new folder" >&2; exit 2; }
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
LOG="$OUT/run_device.log"
say() { echo "[run_device $(date +%H:%M:%S)] $*" | tee -a "$LOG"; }
die() { say "STOP: $*"; exit 1; }

MASK_WORDS=""
mask() { MASK_WORDS="$MASK_WORDS" python3 -I "$REPO/ios/bench/mask.py"; }
DC() { xcrun devicectl "$@" 2>&1 | mask; }

J="$OUT/.dev.json"
xcrun devicectl list devices --json-output "$J" > /dev/null 2>&1 || true
pick="$(DEVICE="$DEVICE" python3 -I -c '
import json, os, sys
d = json.load(open(sys.argv[1]))
want = os.environ["DEVICE"]
m = [x for x in d.get("result", {}).get("devices", [])
     if want in (x.get("hardwareProperties", {}).get("marketingName"), x.get("hardwareProperties", {}).get("productType"))]
if len(m) != 1:
    print("ERR", len(m)); sys.exit(0)
x = m[0]; hp = x.get("hardwareProperties", {}); dp = x.get("deviceProperties", {}); cp = x.get("connectionProperties", {})
print("ID", x.get("identifier", ""))
print("NAME", dp.get("name", ""))
print("STATE", hp.get("marketingName"), "|", hp.get("productType"), "| iOS", dp.get("osVersionNumber"), "| developer mode",
      dp.get("developerModeStatus"), "| pairing", cp.get("pairingState"), "| tunnel", cp.get("tunnelState"), "| transport",
      cp.get("transportType"), "| boot", dp.get("bootState"), "| ddi", dp.get("ddiServicesAvailable"))
' "$J")"
rm -f "${J:?}"
DEV_ID="$(printf '%s\n' "$pick" | sed -n 's/^ID //p')"
MASK_WORDS="$(printf '%s\n' "$pick" | sed -n 's/^NAME //p')"
say "device: $(printf '%s\n' "$pick" | sed -n 's/^STATE //p')"
[ -n "$DEV_ID" ] || die "need exactly one paired '$DEVICE' in 'xcrun devicectl list devices' ($(printf '%s\n' "$pick" | head -1))"
D=(--device "$DEV_ID")
CONT=(--domain-type appDataContainer --domain-identifier "$BID")

lock_state() {
  local j="$OUT/.lock.json"
  xcrun devicectl device info lockState "${D[@]}" --json-output "$j" > /dev/null 2>&1 || true
  python3 -I -c '
import json, sys
try:
    r = json.load(open(sys.argv[1])).get("result", {})
    print("locked" if r.get("passcodeRequired") else "unlocked")
except Exception:
    print("unknown")' "$j"
  rm -f "${j:?}"
}
[ -d "$APP" ] || die "missing $APP (OCTO_DEVICES=... ios/app/build.sh BUILD ios)"
codesign --verify --strict "$APP" 2>/dev/null || die "$APP is not signed (OCTO_DEVICES=... ios/app/build.sh BUILD ios)"
say "lock state: $(lock_state)"

pull_file() {   # device path (in the container) -> local path; quiet when missing
  mkdir -p "$(dirname "$2")"
  xcrun devicectl device copy from "${D[@]}" "${CONT[@]}" --source "$1" --destination "$2" > /dev/null 2>&1
}
push_text() {   # text, device path
  local f="$OUT/.push.txt"
  printf '%s\n' "$1" > "$f"
  xcrun devicectl device copy to "${D[@]}" "${CONT[@]}" --source "$f" --destination "$2" 2>&1 | mask >> "$LOG"
  local rc=${PIPESTATUS[0]}
  rm -f "${f:?}"
  return "$rc"
}
# [3.7 Q-CILA2 A-143] an automation command. devicectl looks at the file again after copying it; the app may have taken (read and deleted) it by
# then, and devicectl answers error 7000 "Failed to retrieve the file node": the command has arrived. Any other error is one.
push_cmd() {   # text
  local from
  from=$(wc -l < "$LOG")
  push_text "$1" Documents/octoblast_cmd.txt && return 0
  if tail -n "+$((from + 1))" "$LOG" | grep -q 'file node for Documents/octoblast_cmd.txt.*error 7000 '; then
    say "command '${1%% *}': the app took it at once"
    return 0
  fi
  say "WARNING: could not send '${1%% *}'"
  return 1
}
# [A-143] the app has read its test environment: its own log of THIS start names the entry $RUN_KEY ("[ios] test env ..."), written before anything
# else runs. The setting that starts the measurement is taken away only then; a fixed wait removed it too early on a slower start.
wait_env_read() {
  local i
  for ((i = 0; i < 40; i++)); do
    pull_file Documents/octoblast.log "$OUT/.env.log" && grep -q "\\[ios\\] test env $RUN_KEY\$" "$OUT/.env.log" && { rm -f "${OUT:?}/.env.log"; return 0; }
    sleep 3
  done
  rm -f "${OUT:?}/.env.log"
  return 1
}

say "installing the TEST app"
DC device install app "${D[@]}" "$APP" >> "$LOG" || die "install failed (see $LOG; a trust or profile problem needs the owner)"
# the TEST channel's test environment (ios/app/src/ios_main.mm): the automation command file and the screenshot folder, in the app's Documents
TEST_ENV="BLT2_AUTO_CMD=@DOCS/octoblast_cmd.txt
BLT2_AUTO_STATUS=@DOCS/octoblast_status.txt
BLT2_UI_SHOT_DIR=@DOCS/shots"
RUN_KEY="BLT2_RUN_DEVICE_$(date +%s)_$$"   # one name per run: an older start's log cannot be taken for this one's
MENV=""
if [ -n "${ENCODE:-}" ]; then
  [ -f "$ENCODE" ] || die "ENCODE: no such recording"
  case "$ENCODE" in *.blt2rep) ;; *) die "ENCODE wants a .blt2rep" ;; esac
  MENV="
BLT2_SHARE_SHEET_AUTOCLOSE=3"
  REC="q4enc-$(date +%Y%m%d).blt2rep"
  xcrun devicectl device copy to "${D[@]}" "${CONT[@]}" --source "$ENCODE" --destination "Documents/replays/$REC" 2>&1 | mask >> "$LOG" \
    || die "copy of the recording into the container failed"
  push_text "" Documents/octoblast_status.txt || true
fi
if [ -n "${MEASURE:-}" ]; then
  case "$MEASURE" in *[!0-9]*) die "MEASURE is whole seconds" ;; esac
  MENV="
BLT2_FILTER_MEASURE=$MEASURE"
  push_text "" Documents/filter_measure.jsonl || die "the old result could not be cleared"
fi
push_text "$TEST_ENV
$RUN_KEY=1$MENV" Documents/octoblast_test_env.txt || die "copy of the test environment into the container failed"
launch() {
  xcrun devicectl device process launch "${D[@]}" --terminate-existing "$BID" 2>&1 | mask >> "$LOG"
  return "${PIPESTATUS[0]}"
}
tw_end=$(( $(date +%s) + ${TRUST_WAIT_MIN:-60} * 60 ))
until launch; do
  if grep -q 'explicitly trusted' "$LOG" && [ "$(date +%s)" -lt "$tw_end" ]; then
    say "waiting for 'Trust' on the device (Settings > General > VPN & Device Management > 'Apple Development: ...' > Trust); next try in 2 min"
    sleep 120
    printf '[trust retry]\n' >> "$LOG"
  else
    die "the app did not start (see $LOG). The app stays installed. If the device says 'Untrusted Developer': Settings > General > VPN & Device Management > the 'Apple Development' entry > Trust; then run this script again"
  fi
done
if [ -n "${MEASURE:-}${ENCODE:-}" ]; then
  wait_env_read || { push_text "$TEST_ENV" Documents/octoblast_test_env.txt || true; die "the app's log does not show that it read its test settings (2 min): nothing was measured"; }
fi
if [ -n "${MEASURE:-}" ]; then
  push_text "$TEST_ENV" Documents/octoblast_test_env.txt || say "WARNING: the next start of the app measures again: delete octoblast_test_env.txt"
  say "launched; measuring (do not touch the device)"
  end=$(( $(date +%s) + 440 + 10 * MEASURE ))
  until grep -q '"done"' "$OUT/filter_measure.jsonl" 2>/dev/null; do
    [ "$(date +%s)" -lt "$end" ] || { say "WARNING: no complete result in time"; break; }
    sleep 10
    pull_file Documents/filter_measure.jsonl "$OUT/filter_measure.jsonl" || true
  done
  python3 -I "$REPO/ios/tools/filter_table.py" "$OUT/filter_measure.jsonl" | tee -a "$LOG" || true
  SHOTS="shot after_measure"
fi
if [ -n "${ENCODE:-}" ]; then
  push_text "$TEST_ENV" Documents/octoblast_test_env.txt || say "WARNING: delete octoblast_test_env.txt (the share sheet closes by itself)"
  say "launched; encoding (do not touch the device)"
  sleep 15
  ST="$REPO/ios/tools/run_device_status.py"
  # [A-143] ask the status until the question of run_device_status.py is answered: 0 = done, else the reason in $WHY (a failure ends the wait at once)
  ask() {   # seconds, question...
    local n=$(( ($1 + 9) / 10 )) i rc; shift
    WHY="no answer in time"
    for ((i = 0; i < n; i++)); do
      sleep 10
      pull_file Documents/octoblast_status.txt "$OUT/.st" || continue
      rc=0; ANSWER="$(python3 -I "$ST" "$1" "$OUT/.st" "${@:2}")" || rc=$?
      [ "$rc" = 0 ] && return 0
      [ "$rc" = 2 ] && { WHY="$(printf '%s\n' "$ANSWER" | mask)"; return 1; }
    done
    return 1
  }
  encode_all() {
    local n=0 q path
    push_cmd "replays" || true
    sleep 6
    push_cmd "replay_list" || true
    ask 60 row "$REC" || { say "STOP: the recording that was copied cannot be used: $WHY"; return 1; }
    path="$ANSWER"
    push_cmd "replay_analyse $path" || true
    ask 900 job analysis "$path" 1 || { say "STOP: the analysis failed: $WHY"; return 1; }
    for q in "" "high "; do
      n=$((n + 1))
      push_cmd "replay_export_close" || true
      sleep 6
      push_cmd "replay_summary $path ${q}standard framed captions" || true
      ask 1200 job summary "$path" "$n" || { say "STOP: «Maç özeti» ${q:-normal }failed: $WHY"; return 1; }
    done
  }
  ENC_RC=0
  encode_all || ENC_RC=1
  pull_file Documents/octoblast_status.txt "$OUT/.st" || true
  pull_file Documents/octoblast.log "$OUT/.raw.log" || true
  [ -f "$OUT/.st" ] || : > "$OUT/.st"
  { grep -h '"replay_analysis_end"\|"replay_summary"\|"replay_clip_end"' "$OUT/.st" | python3 -I -c '
import json, sys
for ln in sys.stdin:
    try:
        e = json.loads(ln)
    except ValueError:
        continue
    d = e.get("detail", e)
    ev = e.get("event", "?")
    keep = {k: d.get(k) for k in ("state", "elapsed_s", "frames", "video_s", "moments", "stars", "total_ms", "lowered", "hidden", "error") if k in d}
    print(ev, json.dumps(keep))'
    grep -h '\[clip\] H.264 encoder\|\[ozet\] planned\|video_writer\|\[ios\] video' "$OUT/.raw.log" 2>/dev/null | head -20; } | mask | tee "$OUT/encode.txt" | tee -a "$LOG" || true   # no such line after a failure
  rm -f "${OUT:?}/.st"
  SHOTS="shot after_encode"
fi
say "launched; waiting 15 s for the first frames"
sleep 15
i=0
IFS=';' read -r -a cmds <<< "${SHOTS:-shot setup}"
for c in "${cmds[@]}"; do
  i=$((i + 1))
  push_cmd "$c" || true
  sleep 6
  name="${c#shot }"
  if [ "${c%% *}" = shot ]; then
    pull_file "Documents/shots/$name.png" "$OUT/$name.png" && say "screenshot $name.png pulled ($(wc -c < "$OUT/$name.png" | tr -d ' ') bytes)" || say "WARNING: screenshot $name not found"
  fi
done
pull_file Documents/octoblast.log "$OUT/.raw.log" && mask < "$OUT/.raw.log" > "$OUT/octoblast.log"; rm -f "${OUT:?}/.raw.log"
pull_file Documents/octoblast_status.txt "$OUT/.raw.st" && mask < "$OUT/.raw.st" > "$OUT/status.txt"; rm -f "${OUT:?}/.raw.st"
say "app log pulled: $(grep -c . "$OUT/octoblast.log" 2>/dev/null || echo 0) lines"
say "the TEST app stays installed and running on the device"
[ "${ENC_RC:-0}" = 0 ] || die "no complete encoding measurement (the reason is above)"
