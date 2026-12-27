#!/usr/bin/env bash
# app20/host/switch/tools/check_room_identity.sh -- Switch B2 gate: the Switch app's ROOM identity equals the desktop
# app's for the same BIOS class (docs/SWITCH_B2.md; finding F14). Exit 0 = equal everywhere, 1 = a difference, 2 = usage.
#
#   check_room_identity.sh --desktop-bin _b2/desk/blt2 --switch-bin _b2/host-session/blt2_switch_session_host \
#       [--desktop-build _b2/desk] [--nro-build _b2/sw-b2 ...] [--bios-dir "$TMPDIR/b2-bios"]
#
# Computes both sides and compares them:
#   1. `--print-identity --engine jit` and `--engine interp` of the desktop app and of the Switch session built for the desk
#      (app20/host/switch/tests/host_session: the NRO's session code, core tree and generated identity header), with the
#      built-in FreeBIOS + generated firmware, and with --bios-dir (BLT2_BIOS_DIR, e.g. the owner's real BIOS) when given:
#      the whole canonical text and the 64-hex identity must be equal;
#   2. for every --nro-build (a Switch NRO build directory): its generated blt2_static_identity.h must carry the desktop's
#      static identity and policy, and its room_identity/identity_files.txt must equal the desktop build's
#      identity_files.txt (--desktop-build), so the NRO that goes to the console uses the same room static.
#   3. [AND-12] --apk APK [--apk-build ANDROID_NATIVE_BUILD]: the Android app's room identity equals the desktop's. The desktop
#      static identity (`static=` of --print-identity) and the engine policy must be inside the APK's libmain.so (its
#      constants are string data, found with a binary search of the unzipped library), and the same must NOT be missing from
#      it; with --apk-build (the native build folder of build_nogradle.sh / Gradle: native-test, app20/) the generated
#      blt2_static_identity.h must carry the desktop's static and policy and room_identity/identity_files.txt must equal the
#      desktop's. The Switch session is not needed when only --apk is given (--switch-bin may be left out then). An APK whose
#      identity differs is the identity the desktop rooms refuse (build_mismatch): the check says FAIL, never "close enough".
#   4. [PS4-7] --ps4-build PS4_APP_BUILD (a ps4/ build with -DPS4_BUILD_APP=ON, console or host desk check): its generated
#      ps4_app_generated/blt2_static_identity.h must carry the desktop's static and policy, and room_identity/identity_files.txt
#      must equal the desktop build's identity_files.txt (--desktop-build). --ps4-log PS4_HOST_LOG (ps4_host.log of a launch of
#      that build: the console's, or the host desk check's): its "identity text:" lines (the canonical text of the FreeBIOS +
#      generated firmware class, ps4/src/main_ps4.cpp) must equal the desktop's `--print-identity --engine jit` text, so the
#      64-hex identity is equal and the engine line reads engine=class:lockstep-1. Only --desktop-bin is needed with these.
#   5. [AND-ID] --apk-log OCTOBLAST_LOG (octoblast.log or logcat of a launch of the Android app, pulled from the phone): its
#      "[blt2] identity v3 <id> (...): <canonical text>" line(s) must equal the desktop's `--print-identity` text (--engine jit or interp) and
#      identity for the same BIOS class (FreeBIOS, or --bios-dir when the phone runs the same BIOS files), so the 64-hex room
#      identity of the phone is the desktop's and its engine line reads engine=class:lockstep-1. --expect-reject turns the check
#      round: every logged identity must DIFFER from the desktop's (an fm1 / strict APK: the room refuses it, REJECT 4).
# Contacts nothing; reads the BIOS folder only when given (never copies it).
set -u
die() { echo "check_room_identity: $*" >&2; exit 2; }
DESK=""; SW=""; DESK_BUILD=""; BIOS=""; NROS=(); APKS=(); APK_BUILDS=(); PS4_BUILDS=(); PS4_LOGS=(); APK_LOGS=(); EXPECT_REJECT=0
while [ $# -gt 0 ]; do
  case "$1" in
    --desktop-bin) DESK="$2"; shift 2 ;;
    --switch-bin) SW="$2"; shift 2 ;;
    --desktop-build) DESK_BUILD="$2"; shift 2 ;;
    --nro-build) NROS+=("$2"); shift 2 ;;
    --bios-dir) BIOS="$2"; shift 2 ;;
    --apk) APKS+=("$2"); shift 2 ;;
    --apk-build) APK_BUILDS+=("$2"); shift 2 ;;
    --ps4-build) PS4_BUILDS+=("$2"); shift 2 ;;
    --ps4-log) PS4_LOGS+=("$2"); shift 2 ;;
    --apk-log) APK_LOGS+=("$2"); shift 2 ;;
    --expect-reject) EXPECT_REJECT=1; shift ;;
    *) die "unknown argument $1" ;;
  esac
done
[ -x "$DESK" ] || die "--desktop-bin: not an executable: $DESK"
[ -n "$SW" ] || [ ${#APKS[@]} -gt 0 ] || [ ${#PS4_BUILDS[@]} -gt 0 ] || [ ${#PS4_LOGS[@]} -gt 0 ] || [ ${#APK_LOGS[@]} -gt 0 ] ||
  die "--switch-bin (or --apk, --apk-log, --ps4-build, --ps4-log) is needed"
[ -z "$SW" ] || [ -x "$SW" ] || die "--switch-bin: not an executable: $SW"
[ -z "$BIOS" ] || [ -d "$BIOS" ] || die "--bios-dir: not a folder: $BIOS"

fail=0
ok() { echo "  ok    $*"; }
bad() { echo "  FAIL  $*"; fail=1; }

# the canonical text + identity line of --print-identity (the lines after identity= are build facts, not identity)
ident() {  # bin engine biosdir
  local out
  if [ -n "$3" ]; then out=$(env BLT2_BIOS_DIR="$3" "$1" --print-identity --engine "$2" 2>/dev/null)
  else out=$(env -u BLT2_BIOS_DIR "$1" --print-identity --engine "$2" 2>/dev/null); fi
  printf '%s\n' "$out" | sed -n '1,/^identity=/p'
}

classes=("freebios|")
[ -n "$BIOS" ] && classes+=("bios-dir|$BIOS")
desk_static=""
for cls in "${classes[@]}"; do
  name="${cls%%|*}"; dir="${cls#*|}"
  for eng in jit interp; do
    d=$(ident "$DESK" "$eng" "$dir")
    if [ -z "$SW" ]; then   # [AND-12] APK-only run: only the desktop side is computed (it is the reference of the APK check below)
      [ -z "$desk_static" ] && desk_static=$(printf '%s\n' "$d" | sed -n 's/^static=//p')
      continue
    fi
    s=$(ident "$SW" "$eng" "$dir")
    did=$(printf '%s\n' "$d" | sed -n 's/^identity=//p'); sid=$(printf '%s\n' "$s" | sed -n 's/^identity=//p')
    [ -n "$did" ] || { bad "$name/$eng: the desktop printed no identity"; continue; }
    [ -n "$sid" ] || { bad "$name/$eng: the Switch session printed no identity"; continue; }
    [ -z "$desk_static" ] && desk_static=$(printf '%s\n' "$d" | sed -n 's/^static=//p')
    if [ "$d" = "$s" ]; then
      ok "$name/$eng: identity $did ($(printf '%s\n' "$d" | sed -n 's/^engine=//p'), bios9 $(printf '%s\n' "$d" | sed -n 's/^bios9=\(........\).*/\1/p'))"
    else
      bad "$name/$eng: desktop $did, Switch $sid"
      diff <(printf '%s\n' "$d") <(printf '%s\n' "$s") | sed 's/^/        /'
    fi
  done
done

desk_policy=$(ident "$DESK" jit "" | sed -n 's/^policy=//p')
for b in ${NROS[@]+"${NROS[@]}"}; do
  h="$b/generated/blt2_static_identity.h"
  if [ ! -f "$h" ]; then bad "$b: no generated/blt2_static_identity.h"; continue; fi
  ns=$(sed -n 's/^#define BLT2_STATIC_IDENTITY "\([0-9a-f]*\)"$/\1/p' "$h")
  np=$(sed -n 's/^#define BLT2_ENGINE_POLICY_NAME "\(.*\)"$/\1/p' "$h")
  if [ "$ns" = "$desk_static" ] && [ "$np" = "$desk_policy" ]; then ok "$b: NRO room static $ns, policy $np"
  else bad "$b: NRO room static $ns policy $np, desktop static $desk_static policy $desk_policy"; fi
  if [ -n "$DESK_BUILD" ]; then
    if diff -q <(grep -v '^#' "$DESK_BUILD/identity_files.txt") <(grep -v '^#' "$b/room_identity/identity_files.txt") >/dev/null 2>&1; then
      ok "$b: room identity file list = $DESK_BUILD/identity_files.txt ($(grep -vc '^#' "$DESK_BUILD/identity_files.txt") files)"
    else
      bad "$b: room identity file list differs from $DESK_BUILD/identity_files.txt"
    fi
  fi
done

# [AND-12] the Android app (APK): the desktop's static identity and policy are constants of libmain.so
for apk in ${APKS[@]+"${APKS[@]}"}; do
  [ -f "$apk" ] || { bad "$apk: not a file"; continue; }
  tmp=$(mktemp -d "${TMPDIR:-/tmp}/and12-apk.XXXXXX")
  if ! unzip -q -o -j "$apk" 'lib/arm64-v8a/libmain.so' -d "$tmp" 2>/dev/null; then bad "$apk: no lib/arm64-v8a/libmain.so"; rm -rf "${tmp:?}"; continue; fi
  if [ -n "$desk_static" ] && grep -a -q "$desk_static" "$tmp/libmain.so"; then ok "$apk: libmain.so carries the desktop static identity $desk_static"
  else
    bad "$apk: libmain.so does NOT carry the desktop static identity ${desk_static:-<none>}"
    echo "        the 64-hex constants it does carry: $(strings -a "$tmp/libmain.so" | grep -E '^[0-9a-f]{64}$' | sort -u | tr '\n' ' ')"
  fi
  if [ -n "$desk_policy" ] && grep -a -q "$desk_policy" "$tmp/libmain.so"; then ok "$apk: libmain.so carries the engine policy $desk_policy"
  else bad "$apk: libmain.so does NOT carry the engine policy ${desk_policy:-<none>}"; fi
  rm -rf "${tmp:?}"
done
for b in ${APK_BUILDS[@]+"${APK_BUILDS[@]}"}; do
  h=$(ls "$b"/identity/blt2_static_identity.h "$b"/app20/identity/blt2_static_identity.h "$b"/generated/blt2_static_identity.h 2>/dev/null | head -1)
  if [ -z "$h" ]; then bad "$b: no generated/blt2_static_identity.h"; continue; fi
  ns=$(sed -n 's/^#define BLT2_STATIC_IDENTITY "\([0-9a-f]*\)"$/\1/p' "$h")
  np=$(sed -n 's/^#define BLT2_ENGINE_POLICY_NAME "\(.*\)"$/\1/p' "$h")
  if [ "$ns" = "$desk_static" ] && [ "$np" = "$desk_policy" ]; then ok "$b: Android room static $ns, policy $np"
  else bad "$b: Android room static $ns policy $np, desktop static $desk_static policy $desk_policy"; fi
  il=$(ls "$b"/identity_files.txt "$b"/app20/identity_files.txt "$b"/room_identity/identity_files.txt 2>/dev/null | head -1)
  if [ -n "$DESK_BUILD" ] && [ -n "$il" ]; then
    if diff -q <(grep -v '^#' "$DESK_BUILD/identity_files.txt") <(grep -v '^#' "$il") >/dev/null 2>&1; then
      ok "$b: room identity file list = $DESK_BUILD/identity_files.txt ($(grep -vc '^#' "$DESK_BUILD/identity_files.txt") files)"
    else bad "$b: room identity file list differs from $DESK_BUILD/identity_files.txt"; fi
  fi
done

# [PS4-7] the PS4 app: generated header + file list (--ps4-build), and the canonical text a launch logged (--ps4-log)
for b in ${PS4_BUILDS[@]+"${PS4_BUILDS[@]}"}; do
  h="$b/ps4_app_generated/blt2_static_identity.h"
  if [ ! -f "$h" ]; then bad "$b: no ps4_app_generated/blt2_static_identity.h"; continue; fi
  ns=$(sed -n 's/^#define BLT2_STATIC_IDENTITY "\([0-9a-f]*\)"$/\1/p' "$h")
  np=$(sed -n 's/^#define BLT2_ENGINE_POLICY_NAME "\(.*\)"$/\1/p' "$h")
  if [ "$ns" = "$desk_static" ] && [ "$np" = "$desk_policy" ]; then ok "$b: PS4 room static $ns, policy $np"
  else bad "$b: PS4 room static $ns policy $np, desktop static $desk_static policy $desk_policy"; fi
  if [ -n "$DESK_BUILD" ]; then
    if diff -q <(grep -v '^#' "$DESK_BUILD/identity_files.txt") <(grep -v '^#' "$b/room_identity/identity_files.txt") >/dev/null 2>&1; then
      ok "$b: room identity file list = $DESK_BUILD/identity_files.txt ($(grep -vc '^#' "$DESK_BUILD/identity_files.txt") files)"
    else
      bad "$b: room identity file list differs from $DESK_BUILD/identity_files.txt"
    fi
  fi
done
if [ ${#PS4_LOGS[@]} -gt 0 ]; then
  dj=$(ident "$DESK" jit "")
  for l in "${PS4_LOGS[@]}"; do
    [ -f "$l" ] || { bad "$l: not a file"; continue; }
    p=$(sed -n 's/^[0-9.]* identity text: //p' "$l" | sed -n '1,/^identity=/p')
    pid=$(printf '%s\n' "$p" | sed -n 's/^identity=//p')
    [ -n "$pid" ] || { bad "$l: no identity text logged"; continue; }
    if [ "$p" = "$dj" ]; then
      ok "$l: identity $pid ($(printf '%s\n' "$p" | sed -n 's/^engine=//p')) = desktop freebios/jit"
    else
      bad "$l: PS4 $pid, desktop freebios/jit $(printf '%s\n' "$dj" | sed -n 's/^identity=//p')"
      diff <(printf '%s\n' "$dj") <(printf '%s\n' "$p") | sed 's/^/        /'
    fi
  done
fi

# [AND-ID] the Android app's logged identity (octoblast.log / logcat): the canonical text and the 64 hex = the desktop's, same BIOS class
if [ ${#APK_LOGS[@]} -gt 0 ]; then
  dcls=("freebios|")
  [ -n "$BIOS" ] && dcls+=("bios-dir|$BIOS")
  for l in "${APK_LOGS[@]}"; do
    [ -f "$l" ] || { bad "$l: not a file"; continue; }
    lines=$(grep -a -o '\[blt2\] identity v3 [0-9a-f]\{64\} (.*' "$l" | sort -u)
    [ -n "$lines" ] || { bad "$l: no '[blt2] identity v3' line"; continue; }
    while IFS= read -r line; do
      aid=$(printf '%s\n' "$line" | sed -n 's/^\[blt2\] identity v3 \([0-9a-f]\{64\}\) .*/\1/p')
      atext=$(printf '%s\n' "$line" | sed -n 's/^.*): \(blt2-2\.0 network identity v3 \)/\1/p' | sed 's/ *$//')   # the text starts with its header line
      hit=""; near=""
      for cls in "${dcls[@]}"; do
       for deng in jit interp; do   # a room probe runs the JIT on a class member, the interpreter otherwise (emu_session.cpp)
        name="${cls%%|*}/$deng"; dir="${cls#*|}"
        d=$(ident "$DESK" "$deng" "$dir")
        did=$(printf '%s\n' "$d" | sed -n 's/^identity=//p')
        dtext=$(printf '%s\n' "$d" | grep -v '^identity=' | tr '\n' ' ' | sed 's/ $//')
        [ -z "$near" ] && near="$name|$did|$dtext"
        if [ -z "$hit" ] && [ "$aid" = "$did" ] && [ "$atext" = "$dtext" ]; then hit="$name"; fi
        [ "$(printf '%s\n' "$atext" | grep -o 'bios9=[^ ]*')" = "$(printf '%s\n' "$dtext" | grep -o 'bios9=[^ ]*')" ] && near="$name|$did|$dtext"
       done
      done
      eng=$(printf '%s\n' "$atext" | grep -o 'engine=[^ ]*')
      if [ "$EXPECT_REJECT" = 0 ]; then
        if [ -n "$hit" ]; then ok "$l: Android identity $aid ($eng) = desktop $hit, canonical text equal"
        else
          bad "$l: Android identity $aid ($eng) equals no desktop class; nearest desktop ${near%%|*}: $(printf '%s' "$near" | cut -d'|' -f2)"
          diff <(printf '%s\n' "$(printf '%s' "$near" | cut -d'|' -f3-)" | tr ' ' '\n') <(printf '%s\n' "$atext" | tr ' ' '\n') | sed 's/^/        /'
        fi
      else
        if [ -z "$hit" ]; then ok "$l: Android identity $aid ($eng) differs from every desktop class (expected: REJECT 4)"
        else bad "$l: Android identity $aid ($eng) EQUALS desktop $hit, but --expect-reject was given"; fi
      fi
    done <<< "$lines"
  done
fi

if [ "$fail" = 0 ]; then echo "check_room_identity: PASS"; exit 0; fi
echo "check_room_identity: FAIL"; exit 1
