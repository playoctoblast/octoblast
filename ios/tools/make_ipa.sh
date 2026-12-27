#!/usr/bin/env bash
# make_ipa.sh OUT [test] [live] -- [3.7 Q-IOS4] the UNSIGNED .ipa of the iPhone / iPad app for a friend who sideloads it with his own Apple ID
# (AltStore or SideStore re-sign it on his side and refresh it every 7 days; docs/v35/IOS-PLAN.md A.3 route (2), question C2: the owner decides
# whether it is shipped; the friends' note is ios/ARKADAS_NOTU.md). Nothing is signed, nothing contacts Apple, nothing is downloaded.
#
#   for each channel asked (default both): build.sh <OUT>/<channel> ios-nosign (unless the .app is there already, or FROM_<CHANNEL>=<build
#   folder of ios/app/build.sh> names one), then Payload/octoblast.app zipped into
#     <OUT>/octoblast-<channel>-<version>-unsigned-<YYYYMMDD>.ipa
#   and checked:
#     - the zip holds Payload/octoblast.app/... only, and unzip -t passes;
#     - no signature and no profile inside (no _CodeSignature/, no embedded.mobileprovision): the friend's tool signs it;
#     - no entitlement for executable memory (JIT) or multicast anywhere in the bundle, and no JIT symbols in the binary;
#     - the binary is plain arm64 for iOS (not the simulator), minimum iOS as Info.plist says;
#     - Info.plist: the channel's bundle id, the executable, the display name, the usage texts (local network, microphone, photos),
#       file sharing on (the save in the Files app);
#     - [Q-IOSIKON] the app icon: Assets.car, the icon keys of Info.plist and the loose PNGs (ios/app/icon_check.py);
#     - [S-PAKET] LICENSES/ is the folder tools/licences/licences.py writes for iOS;
#     - [S-PAKET] the release audit, tools/pkg/v3_audit.py, on the .ipa: 0 FAIL, on both channels a build machine path is a FAIL.
#       Its report is <OUT>/audit-<channel>.txt. Without a server address to look for (the public source) its ADDR rule is skipped
#       with a note (tools/pkg/audit_addr.sh).
# An .ipa that any check refuses is renamed to <name>.FAILED, so nobody hands it out.
# OUT must be outside the git tree (the .ipa never enters git). Env: JOBS (default 8), FROM_TEST, FROM_LIVE.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/tools/pkg/audit_addr.sh"
OUT="${1:?usage: make_ipa.sh OUT [test] [live]}"
shift
CHANS=("$@")
[ ${#CHANS[@]} -gt 0 ] || CHANS=(test live)
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
case "$OUT/" in "$ROOT"/*) echo "make_ipa.sh: OUT must be outside the git tree" >&2; exit 2 ;; esac
JOBS="${JOBS:-8}"
DAY="$(date +%Y%m%d)"
IPA=""
fail() {   # [S-PAKET] a refused .ipa does not keep its name
  if [ -n "$IPA" ] && [ -f "$IPA" ]; then mv -f "$IPA" "$IPA.FAILED"; fi
  echo "make_ipa.sh: $*" >&2; exit 1
}

for ch in "${CHANS[@]}"; do
  IPA=""
  case "$ch" in test) BID=org.octoblast.app.test NAME="Octoblast TEST" ;; live) BID=org.octoblast.app NAME="Octoblast" ;; *) fail "unknown channel $ch" ;; esac
  from_var="FROM_$(echo "$ch" | tr '[:lower:]' '[:upper:]')"
  B="${!from_var:-$OUT/$ch}"
  APP="$B/ios/Release-iphoneos/octoblast.app"
  if [ ! -d "$APP" ]; then
    echo "make_ipa.sh: building the $ch channel (unsigned) in $B"
    CHANNEL="$ch" JOBS="$JOBS" "$ROOT/ios/app/build.sh" "$B" ios-nosign > "$OUT/build-$ch.log" 2>&1 || { tail -20 "$OUT/build-$ch.log"; fail "the $ch build failed"; }
  fi
  PL="$APP/Info.plist"
  [ "$(plutil -extract CFBundleIdentifier raw "$PL")" = "$BID" ] || fail "$ch: the .app's bundle id is not $BID (wrong build folder?)"
  VER="$(plutil -extract CFBundleShortVersionString raw "$PL")"
  IPA="$OUT/octoblast-$ch-$VER-unsigned-$DAY.ipa"
  STAGE="$OUT/.stage-$ch"
  rm -rf "${STAGE:?}" "${IPA:?}" "${IPA:?}.FAILED"
  mkdir -p "$STAGE/Payload"
  ditto "$APP" "$STAGE/Payload/octoblast.app"
  (cd "$STAGE" && COPYFILE_DISABLE=1 zip -qr -X -y "$IPA" Payload)
  rm -rf "${STAGE:?}"

  # ---- the checks, on the .ipa itself (unzipped again into a fresh folder) ----
  CK="$OUT/.check-$ch"
  rm -rf "${CK:?}"
  mkdir -p "$CK"
  unzip -tq "$IPA" > /dev/null || fail "$ch: unzip -t failed"
  [ "$(unzip -Z1 "$IPA" | grep -v -c '^Payload/octoblast\.app/' || true)" = 1 ] || fail "$ch: the zip holds more than Payload/octoblast.app"   # the Payload/ folder entry itself
  unzip -q "$IPA" -d "$CK"
  A="$CK/Payload/octoblast.app"
  P="$A/Info.plist"
  [ ! -e "$A/_CodeSignature" ] || fail "$ch: the .app is signed (_CodeSignature)"
  [ ! -e "$A/embedded.mobileprovision" ] || fail "$ch: a provisioning profile is inside"
  if codesign -d "$A" > /dev/null 2>&1; then fail "$ch: codesign sees a signature"; fi
  if grep -r -l -a -E 'dynamic-codesigning|allow-jit|allow-unsigned-executable-memory|com\.apple\.developer\.networking\.multicast' "$A" > /dev/null 2>&1; then
    fail "$ch: a JIT or multicast entitlement is in the bundle"
  fi
  EXE="$A/$(plutil -extract CFBundleExecutable raw "$P")"
  [ -f "$EXE" ] || fail "$ch: no executable"
  [ "$(lipo -archs "$EXE")" = arm64 ] || fail "$ch: not a plain arm64 binary ($(lipo -archs "$EXE"))"
  [ "$(nm -U "$EXE" 2>/dev/null | grep -c -E 'ARMJIT|Compiler10Compile|JITCompiler' || true)" = 0 ] || fail "$ch: JIT symbols in the binary"
  MIN="$(plutil -extract MinimumOSVersion raw "$P")"
  BV="$(vtool -show-build "$EXE" 2>/dev/null | tr -s ' \n' ' ')"
  case "$BV" in *"platform IOS "*"minos $MIN"*) ;; *) fail "$ch: not an iOS device binary for iOS $MIN ($BV)" ;; esac
  [ "$(plutil -extract CFBundleIdentifier raw "$P")" = "$BID" ] || fail "$ch: bundle id"
  [ "$(plutil -extract CFBundleDisplayName raw "$P")" = "$NAME" ] || fail "$ch: display name"
  for k in NSLocalNetworkUsageDescription NSMicrophoneUsageDescription NSPhotoLibraryAddUsageDescription; do
    plutil -extract "$k" raw "$P" > /dev/null || fail "$ch: no $k"
  done
  for k in UIFileSharingEnabled LSSupportsOpeningDocumentsInPlace UIRequiresFullScreen; do
    [ "$(plutil -extract "$k" raw "$P")" = true ] || fail "$ch: $k is not true"
  done
  [ -f "$A/assets/fonts/Nunito-Bold.ttf" ] || fail "$ch: the UI's fonts are missing"
  python3 -I "$ROOT/ios/app/icon_check.py" "$A" || fail "$ch: the app has no complete icon (the home screen would show a blank square)"
  python3 -I "$ROOT/tools/licences/licences.py" verify ios "$A/LICENSES" || fail "$ch: the licence folder is missing or old"
  rm -rf "${CK:?}"
  AUD="$OUT/audit-$ch.txt"
  audit_addr_args "$ROOT" make_ipa.sh
  if ! python3 -I "$ROOT/tools/pkg/v3_audit.py" --expect-brand "$NAME" --expect-exact --build-path fail ${AUD_ADDR[@]+"${AUD_ADDR[@]}"} "$IPA" > "$AUD" 2>&1; then
    grep -E '^(FAIL|v3_audit)' "$AUD" >&2 || tail -20 "$AUD" >&2
    fail "$ch: the release audit failed (report: $AUD)"
  fi
  sed -n 1p "$AUD"
  echo "make_ipa.sh: $IPA ($(du -h "$IPA" | cut -f1 | tr -d ' '), $ch channel, $BID, version $VER, iOS $MIN+, arm64, unsigned, no JIT): checks ok"
  shasum -a 256 "$IPA" | sed "s|$OUT/||"
done
