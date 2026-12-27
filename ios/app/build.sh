#!/usr/bin/env bash
# build.sh OUT [what ...] -- IOS-1 (docs/v35/IOS-1.md): build the Octoblast iPad/iPhone app (the real app, interpreter only, no JIT).
#
#   what (default: ios-nosign):
#     ios-nosign  OUT/ios/Release-iphoneos/octoblast.app, compiled for iOS arm64 (minimum iOS 16.0), NOT signed (compile + link check)
#     ios         the same, signed for development with the Personal Team that is signed in to Xcode (automatic signing,
#                 `xcodebuild -allowProvisioningUpdates`; Xcode makes/refreshes the team profile for the bundle id)
#     sim         [Q-IOS1] OUT/sim/Release-iphonesimulator/octoblast.app: the same app for the iOS simulator of this Mac (arm64, never signed for a
#                 device); ios/tools/sim_gate.py runs it
# Needs (nothing is downloaded; the checks in android/cmake/octoblast_checks.cmake stop the configure with the reason):
#   <repo>/melonDS-2.0 (tools/repo/fetch_core.sh), wp2/net_src/{wm_hle.h,wm_hle.cpp,wm_ds_hle.cpp} (cp -p from the main checkout; never
#   committed), the approved SDL2-2.32.10.tar.gz (OCTOBLAST_SDL_TARBALL; default: the owner's copy next to bomberman-lt2/), Xcode with the
#   iPhoneOS SDK.
# Env: CHANNEL (test | live; default test: org.octoblast.app.test "Octoblast TEST", lobby port 26790), JOBS (default 8; CPU protocol: at most 8,
#      run the whole script under nice -n 10), IOS_MIN (16.0),
#      OCTO_TEAM (the 10-character team id; default: read from the one "Apple Development" certificate in the login keychain; masked in
#      every log), OCTO_DEVICES: device marketing names or product types separated by '|' (e.g. "iPad Air 11-inch (M3)|iPhone 15"): the
#      signed build then runs once per device as `xcodebuild -scheme octoblast -destination id=<udid>` (the bench's method, IOS-0D), so the
#      profile holds every device that is already registered to the team. This script never passes a device-registration flag: a device
#      that is not registered yet fails the build, and registering it is the owner's decision. The UDIDs are read from devicectl at
#      run time, never printed or kept (its JSON is deleted at once; logs go through ios/bench/mask.py and a mask).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:?usage: build.sh OUT [ios-nosign ios sim]}"
shift || true
WHAT=("$@")
[ ${#WHAT[@]} -gt 0 ] || WHAT=(ios-nosign)
JOBS="${JOBS:-8}"
[ "$JOBS" -le 8 ] || JOBS=8
IOS_MIN="${IOS_MIN:-16.0}"
CHANNEL="${CHANNEL:-test}"
[ "$CHANNEL" = test ] || [ "$CHANNEL" = live ] || { echo "build.sh: CHANNEL must be test or live" >&2; exit 2; }
TAR="${OCTOBLAST_SDL_TARBALL:-$ROOT/../../bomberman-lt2/third_party_src/sdl2-2.32.10/SDL2-2.32.10.tar.gz}"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
case "$OUT" in "$ROOT"/*) echo "build.sh: OUT must be outside the git tree" >&2; exit 2 ;; esac
if [ "$CHANNEL" = test ]; then BID=org.octoblast.app.test; else BID=org.octoblast.app; fi
# the build folder, the SDK and the platform name of the target being built (ios | sim)
BD="$OUT/ios" SDK=iphoneos PLAT=IOS
APP="$BD/Release-iphoneos/octoblast.app"

team_id() {
  if [ -n "${OCTO_TEAM:-}" ]; then echo "$OCTO_TEAM"; return; fi
  local pem n
  pem="$(security find-certificate -a -c "Apple Development" -p 2>/dev/null)" || true
  n="$(printf '%s\n' "$pem" | grep -c 'BEGIN CERTIFICATE' || true)"
  [ "$n" = 1 ] || { echo "build.sh: want exactly one 'Apple Development' certificate in the keychain, found $n" >&2; exit 1; }
  printf '%s\n' "$pem" | openssl x509 -noout -subject -nameopt multiline 2>/dev/null |
    sed -n 's/^ *organizationalUnitName *= *//p' | sed -n 1p
}
# masks the team id, the certificate's common name (Apple ID name or e-mail), e-mail addresses and device ids in logs
mask() {
  local t="${1:-NOTEAM}"
  sed -E -e "s/${t}/<TEAM>/g" -e 's/(Apple Development|iPhone Developer)(: )[^")]*( \([^)]*\))?/\1\2<masked>/g' \
         -e 's/[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}/<email>/g' \
         -e 's/[0-9A-Fa-f]{8}-[0-9A-Fa-f]{16}/<udid>/g' \
         -e 's/[0-9A-Fa-f]{8}-([0-9A-Fa-f]{4}-){3}[0-9A-Fa-f]{12}/<uuid>/g' -e 's/[0-9a-f]{40}/<hex40>/g'
}

# [CLEAN-TAK-1] the WM layers A/C (BLT2_WM_LAYER old|clean; default: tools/pkg/wm_layer.sh, the packages' one switch)
. "$ROOT/tools/pkg/wm_layer.sh"
WM_LAYER=$(wm_layer_get "$ROOT") || exit 2

ios_conf() {   # team
  "$ROOT/android/tools/prepare_sdl.sh" "$TAR" "$OUT/sdl-src" > "$OUT/sdl.log" 2>&1 || { cat "$OUT/sdl.log"; exit 1; }
  cmake -S "$ROOT/ios/app" -B "$BD" -G Xcode -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_SYSROOT="$SDK" -DCMAKE_OSX_DEPLOYMENT_TARGET="$IOS_MIN" \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO \
    -DCMAKE_XCODE_GENERATE_SCHEME=ON -DSDL2_SOURCE_DIR="$OUT/sdl-src/SDL2-2.32.10" -DBLT2_CHANNEL="$CHANNEL" \
    -DBLT2_WM_LAYER="$WM_LAYER" -DOCTO_TEAM="$1" 2>&1 | mask "${1:-NOTEAM}" > "$BD.cfg.log" || { tail -30 "$BD.cfg.log"; exit 1; }
  grep -q "Generating done" "$BD.cfg.log" || { tail -30 "$BD.cfg.log"; exit 1; }
}

ios_build() {   # sign(0/1)
  local t="NOTEAM" extra=()
  if [ "$1" = 1 ]; then
    t="$(team_id)"
    [ -n "$t" ] || { echo "build.sh: no team id" >&2; exit 1; }
    extra=(-allowProvisioningUpdates "DEVELOPMENT_TEAM=$t" CODE_SIGN_STYLE=Automatic CODE_SIGNING_ALLOWED=YES
           "CODE_SIGN_IDENTITY=Apple Development")
  else
    extra=(CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO)
  fi
  ios_conf "$t"
  local log="$BD.build${1}.log" rc=0
  if [ "$1" = 1 ] && [ -n "${OCTO_DEVICES:-}" ]; then
    # one signed build per device, each with that device as the destination (see OCTO_DEVICES above)
    local j="$OUT/.dev.json" lines k=0 udid nm
    xcrun devicectl list devices --json-output "$j" > /dev/null 2>&1 || true
    lines="$(OCTO_DEVICES="$OCTO_DEVICES" python3 -I -c '
import json, os, sys
d = json.load(open(sys.argv[1])).get("result", {}).get("devices", [])
for want in [w for w in os.environ["OCTO_DEVICES"].split("|") if w]:
    m = [x for x in d if want in (x.get("hardwareProperties", {}).get("marketingName"),
                                  x.get("hardwareProperties", {}).get("productType"))]
    u = m[0].get("hardwareProperties", {}).get("udid", "") if len(m) == 1 else ""
    print(u or "-", m[0].get("deviceProperties", {}).get("name", "") if len(m) == 1 else "", sep="\t")
' "$j")"
    rm -f "${j:?}"
    local words; words="$(printf '%s\n' "$lines" | cut -f2)"
    while IFS=$'\t' read -r udid nm; do
      k=$((k + 1)); log="$OUT/ios.build1.dev$k.log"
      [ "$udid" != - ] || { echo "build.sh: device $k of OCTO_DEVICES is not exactly one paired device" >&2; exit 1; }
      echo "build.sh: signed build $k with the device as destination (log $log)"
      # IOS-0D: start each signed build from an empty bundle, or the second build keeps the first one's seal over an older profile
      [ ! -d "$APP" ] || rm -rf "${APP:?}"
      rc=0
      xcodebuild -project "$OUT/ios/octoblast_ios.xcodeproj" -scheme octoblast -configuration Release \
        -destination "id=$udid" -derivedDataPath "$OUT/ios/dd" -jobs "$JOBS" "${extra[@]}" build 2>&1 |
        MASK_WORDS="$words" python3 -I "$ROOT/ios/bench/mask.py" | mask "$t" > "$log" || rc=$?
      grep -q '\*\* BUILD SUCCEEDED \*\*' "$log" || { grep -E 'error:|warning: .*provision|BUILD FAILED' "$log" | tail -20; tail -15 "$log"; exit 1; }
    done <<< "$lines"
  else
    xcodebuild -project "$BD/octoblast_ios.xcodeproj" -target octoblast -configuration Release -sdk "$SDK" \
      -arch arm64 -jobs "$JOBS" "${extra[@]}" build 2>&1 | mask "$t" > "$log" || rc=$?
    grep -q '\*\* BUILD SUCCEEDED \*\*' "$log" || { grep -E 'error:|BUILD FAILED' "$log" | tail -20; tail -15 "$log"; exit 1; }
  fi
  [ -d "$APP" ] || APP="$(find "$BD" -name octoblast.app -type d -path "*Release-$SDK*" | sed -n 1p)"
  [ -d "$APP" ] || { echo "build.sh: no octoblast.app" >&2; exit 1; }
  checks "$1" "$t"
  echo "build.sh: $APP (signed=$1, channel=$CHANNEL, bundle id $BID)"
}

checks() {   # sign(0/1) team
  local sign="$1" t="$2"
  if [ "$sign" = 1 ]; then
    codesign --verify --strict "$APP" || { echo "build.sh: codesign --verify failed" >&2; exit 1; }
    codesign -dvv "$APP" 2>&1 | mask "$t" | grep -E '^(Identifier|Format|Authority|TeamIdentifier|Signature)' || true
    local nd want=0
    nd="$(security cms -D -i "$APP/embedded.mobileprovision" 2>/dev/null | python3 -I -c '
import plistlib, sys; print(len(plistlib.loads(sys.stdin.buffer.read()).get("ProvisionedDevices", [])))')" || nd=0
    [ -z "${OCTO_DEVICES:-}" ] || want="$(printf '%s\n' "$OCTO_DEVICES" | tr '|' '\n' | grep -c . || true)"
    echo "build.sh: embedded profile lists $nd device(s)"
    [ "$nd" -ge "$want" ] || { echo "build.sh: the profile lists $nd device(s), OCTO_DEVICES names $want" >&2; exit 1; }
    # the entitlements: get-task-allow only (+ the app id the team's profile carries); nothing for executable memory or multicast
    if grep -q -E 'dynamic-codesigning|allow-jit|allow-unsigned-executable-memory|multicast' <<< "$(codesign -d --entitlements - "$APP" 2>/dev/null)"; then
      echo "build.sh: unexpected JIT / multicast entitlement" >&2; exit 1
    fi
  fi
  local exe="$APP/octoblast"
  [ -f "$exe" ] || { echo "build.sh: no $exe" >&2; exit 1; }
  # no JIT symbols in the binary (the core was configured with ENABLE_JIT=OFF)
  # (a here-string, not a pipe: under pipefail an early end of grep would make nm's broken pipe look like "not found")
  if grep -q -E 'ARMJIT|Compiler10Compile|JITCompiler' <<< "$(nm -U "$exe" 2>/dev/null)"; then
    echo "build.sh: JIT symbols in the iOS binary" >&2; exit 1
  fi
  # Q-IOS1: SDL's virtual controller is in (the touch buttons press through it)
  grep -q 'SDL_VIRTUAL_JoystickDriver' <<< "$(nm -U "$exe" 2>/dev/null)" || {
    echo "build.sh: SDL without its virtual joystick driver: the touch buttons would press nothing" >&2; exit 1; }
  # the configure of the kabul: lockstep engine policy, soft renderer, no JIT in the core, the 143-file static identity of app20
  grep -q '^BLT2_ENGINE_POLICY:STRING=lockstep$' "$BD/CMakeCache.txt" && grep -q '^BLT2_RENDERER:STRING=soft$' "$BD/CMakeCache.txt" &&
    grep -q '^ENABLE_JIT:BOOL=OFF$' "$BD/CMakeCache.txt" || { echo "build.sh: policy / renderer / JIT switches are not lockstep / soft / OFF" >&2; exit 1; }
  grep -q '"lockstep"' "$BD/identity/blt2_static_identity.h" || { echo "build.sh: the static identity header does not say lockstep" >&2; exit 1; }
  echo "build.sh: static identity $(sed -n 's/^#define BLT2_STATIC_IDENTITY "\(.*\)"/\1/p' "$BD/identity/blt2_static_identity.h") ($(sed -n 's/^#define BLT2_STATIC_IDENTITY_FILES //p' "$BD/identity/blt2_static_identity.h") files)"
  # arm64, iOS platform, minimum iOS $IOS_MIN
  local bv; bv="$(vtool -show-build "$exe" 2>/dev/null | tr -s ' \n' ' ')"
  case "$bv" in *"platform $PLAT "*"minos $IOS_MIN"*) ;; *) echo "build.sh: unexpected build version: $bv" >&2; exit 1 ;; esac
  grep -qx arm64 <<< "$(lipo -archs "$exe")" || { echo "build.sh: not a plain arm64 binary" >&2; exit 1; }
  # Info.plist keys of the kabul
  local pl="$APP/Info.plist" k
  [ "$(plutil -extract CFBundleIdentifier raw "$pl")" = "$BID" ] || { echo "build.sh: bundle id is not $BID" >&2; exit 1; }
  for k in UIRequiresFullScreen UIFileSharingEnabled LSSupportsOpeningDocumentsInPlace; do
    [ "$(plutil -extract "$k" raw "$pl")" = true ] || { echo "build.sh: Info.plist $k is not true" >&2; exit 1; }
  done
  for k in NSLocalNetworkUsageDescription NSMicrophoneUsageDescription NSPhotoLibraryAddUsageDescription; do   # Q-IOS4: Save Video in the share sheet
    plutil -extract "$k" raw "$pl" > /dev/null || { echo "build.sh: no $k" >&2; exit 1; }   # iOS ends an app that opens a microphone without the text
  done
  # Q-IOS3: the simulator's app holds no microphone code: its input would be this Mac's microphone
  if [ "$PLAT" = IOSSIMULATOR ] && [ "$(nm -u "$exe" 2>/dev/null | grep -c -E '_AudioOutputUnitStart|_AudioUnitRender$|_AVCaptureDevice' || true)" != 0 ]; then
    echo "build.sh: the simulator's app holds microphone code" >&2; exit 1
  fi
  [ "$(plutil -extract MinimumOSVersion raw "$pl")" = "$IOS_MIN" ] || { echo "build.sh: MinimumOSVersion is not $IOS_MIN" >&2; exit 1; }
  [ -f "$APP/assets/fonts/Nunito-Bold.ttf" ] && [ -f "$APP/assets/background.png" ] || { echo "build.sh: UI assets missing in the bundle" >&2; exit 1; }
  python3 -I "$ROOT/ios/app/icon_check.py" "$APP" || { echo "build.sh: the app has no complete icon" >&2; exit 1; }   # Q-IOSIKON
  echo "build.sh: checks ok (arm64, minos $IOS_MIN, no JIT symbols, Info.plist keys, assets, icon, $(nm -U "$exe" 2>/dev/null | wc -l | tr -d ' ') symbols)"
}

for w in "${WHAT[@]}"; do
  case "$w" in
    ios-nosign) ios_build 0 ;;
    ios) ios_build 1 ;;
    sim)
      BD="$OUT/sim" SDK=iphonesimulator PLAT=IOSSIMULATOR
      APP="$BD/Release-iphonesimulator/octoblast.app"
      ios_build 0
      BD="$OUT/ios" SDK=iphoneos PLAT=IOS
      APP="$BD/Release-iphoneos/octoblast.app"
      ;;
    *) echo "build.sh: unknown target $w" >&2; exit 2 ;;
  esac
done
