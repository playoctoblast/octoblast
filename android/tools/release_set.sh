#!/usr/bin/env bash
# release_set.sh [--sign-only | --notes-only] [--no-test] OUTDIR -- AND-14-HAZIRLIK: the Android release set in one folder.
#
#   OUTDIR/Octoblast-<ver>-UNSIGNED.apk   the LIVE APK (id com.octoblast.app, live channel), not yet signed
#   OUTDIR/Octoblast-<ver>.apk            the same APK signed with the OWNER's key (after the signing step; the UNSIGNED file is then gone)
#   OUTDIR/test/Octoblast-TEST-<ver>.apk  the separately named TEST APK (com.octoblast.app.test; the kept TEST debug key, or a throw-away one)
#   OUTDIR/test/BU_KLASOR_ARKADASLARA_VERILMEZ.txt
#   OUTDIR/KURULUM-INSTALL.txt            Turkish, then English, for friends (from tools/pkg/android_kurulum_v3.txt); it names the file
#                                         handed out, Octoblast-<ver>-Android-DATE.apk: rename the signed APK so and write its date in the note
#   OUTDIR/SHA256SUMS                     of every file above (paths relative to OUTDIR)
#
# Two commands (the second one is the OWNER's step; nothing in this script reads a key unless the owner points it at one):
#   1. build:      android/tools/release_set.sh OUTDIR
#                  builds, writes the notes and SHA256SUMS, audits with tools/pkg/v3_audit.py (APK rule) and andsec_apk_check.py.
#                  If OCTOBLAST_KEYSTORE, OCTOBLAST_KEYALIAS and OCTOBLAST_KEYPASS are all set, it signs in the same run.
#   2. sign only:  OCTOBLAST_KEYSTORE=<file> OCTOBLAST_KEYALIAS=<alias> android/tools/release_set.sh --sign-only OUTDIR
#                  asks for the key password on the terminal (not shown, not stored, never on a command line), signs the UNSIGNED APK
#                  with apksigner (v2 + v3), verifies it, refuses a debug / throw-away certificate, rewrites SHA256SUMS and audits again.
#
# [3.7 U-ARAC, A-138] The build also writes the signing step INTO OUTDIR: OUTDIR/imza/ (a copy of this script, andsec_apk_check.py,
#   android_station.py, v3_audit.py and the install-note template, the room identity, imza.sh) and OUTDIR/IMZA_KOMUTU.txt. Copy OUTDIR into the
#   release folder as it is (the file names may be changed: dated names are found by the "-UNSIGNED.apk" ending); the owner then signs IN the
#   release folder with the printed one-liner (only the keystore path and the alias are his): nothing refers to a job's worktree or build folder.
#   Inside OUTDIR/imza/ this script runs in "kit mode" (the file imza/IMZA_KIT exists): --sign-only is then allowed inside dist/, the audit work
#   folder is a temporary one and SHA256SUMS is refreshed only if the folder has one (the release's own list is the main session's).
# Env (build): OCTOBLAST_SDL_TARBALL (required: the approved SDL2-2.32.10.tar.gz), OCTOBLAST_VERSION (default 3.7.0),
#   OCTOBLAST_VERSION_CODE (default 3700; must grow with every release), OCTOBLAST_WORK (build folders; default OUTDIR-work),
#   ANDROID_HOME, JAVA_HOME, JOBS (at most 4; run under nice -n 10 and a CPU slot, CPU_PROTOCOL.md),
#   OCTOBLAST_TEST_KEYSTORE / OCTOBLAST_TEST_KEYPASS / OCTOBLAST_TEST_KEYALIAS: the TEST APK's key (default: a throw-away debug key in the
#   work folder: it can NOT update an installed TEST app signed with another key),
#   room identity of the desktop of the SAME commit (one of): OCTOBLAST_DESKTOP_BIN=<real blt2> (its --print-identity is read) or
#   OCTOBLAST_ROOM_STATIC=<64 hex> [OCTOBLAST_ROOM_POLICY=lockstep]; --no-identity skips the check (the audit then warns).
# The script never reads anything under ~/.blt2-keys, never prints a password or a key, and refuses an OUTDIR inside dist/.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SIGN_ONLY=0; NOTES_ONLY=0; NO_TEST=0; NO_IDENT=0; OUT=""
while [ $# -gt 0 ]; do
  case "$1" in
    --sign-only) SIGN_ONLY=1 ;;
    --notes-only) NOTES_ONLY=1 ;;
    --no-test) NO_TEST=1 ;;
    --no-identity) NO_IDENT=1 ;;
    -h|--help) sed -n '2,30p' "$0"; exit 0 ;;
    -*) echo "release_set: unknown option $1" >&2; exit 2 ;;
    *) [ -z "$OUT" ] || { echo "release_set: one OUTDIR only" >&2; exit 2; }; OUT="$1" ;;
  esac
  shift
done
[ -n "$OUT" ] || { echo "usage: release_set.sh [--sign-only | --notes-only] [--no-test] [--no-identity] OUTDIR" >&2; exit 2; }
KITMODE=0; [ -f "$ROOT/IMZA_KIT" ] && KITMODE=1   # [3.7 U-ARAC] running from OUTDIR/imza/ (the signing kit inside a release folder)
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd -P)"
if ! { [ "$KITMODE" = 1 ] && [ "$SIGN_ONLY" = 1 ]; }; then
  case "$OUT" in */dist|*/dist/*|*/dist-*|/Applications|/Applications/*) echo "release_set: OUTDIR must not be inside dist/ or /Applications (a release folder needs the owner's go)" >&2; exit 2 ;; esac
fi
if [ "$KITMODE" = 0 ]; then   # [3.7 U-SURUM, VERS-37] the version is the same in every place (the signing kit has no source tree to check)
  python3 -I "$ROOT/tools/pkg/version_check.py" || { echo "release_set: the version is not the same everywhere (tools/pkg/version_check.py)" >&2; exit 3; }
fi
OWNER_KS="${OCTOBLAST_KEYSTORE:-}"; OWNER_KA="${OCTOBLAST_KEYALIAS:-}"; OWNER_KP="${OCTOBLAST_KEYPASS:-}"   # the owner's key, only if he set it
VER="${OCTOBLAST_VERSION:-3.7.0}"
[ "$KITMODE" = 1 ] && [ -z "${OCTOBLAST_VERSION:-}" ] && [ -f "$ROOT/version.txt" ] && VER="$(head -1 "$ROOT/version.txt")"
VCODE="${OCTOBLAST_VERSION_CODE:-3700}"
KIT_TMPWORK=""
if [ "$KITMODE" = 1 ] && [ -z "${OCTOBLAST_WORK:-}" ]; then KIT_TMPWORK="$(mktemp -d "${TMPDIR:-/tmp}/octoblast-imza.XXXXXX")"; WORK="$KIT_TMPWORK"; else WORK="${OCTOBLAST_WORK:-$OUT-work}"; fi
UNS="$OUT/Octoblast-$VER-UNSIGNED.apk"; LIVE="$OUT/Octoblast-$VER.apk"; TST="$OUT/test/Octoblast-TEST-$VER.apk"
TMP=""
cleanup() { [ -z "$TMP" ] || rm -f "${TMP:?}" "${TMP:?}.idsig"; [ -z "$KIT_TMPWORK" ] || rm -rf "${KIT_TMPWORK:?}"; }
trap cleanup EXIT
say() { printf '[release_set] %s\n' "$*"; }
die() { printf '[release_set] ERROR: %s\n' "$*" >&2; exit 3; }
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
BT="${BUILD_TOOLS:-$(ls -d "$SDK"/build-tools/* 2>/dev/null | sort -V | tail -1)}"
JH="${JAVA_HOME:-$(/usr/libexec/java_home -v 17)}"
[ -x "$BT/apksigner" ] || die "no apksigner in the SDK build-tools ($BT); nothing is downloaded"

# ---- the desktop room identity of this commit (for the audit's APK-ROOM rule) -------------------------------------------------
AUD_ID=()
if [ "$NO_IDENT" = 0 ] && [ "$NOTES_ONLY" = 0 ]; then
  ST="${OCTOBLAST_ROOM_STATIC:-}"; PO="${OCTOBLAST_ROOM_POLICY:-lockstep}"
  if [ -z "$ST" ] && [ "$KITMODE" = 1 ] && [ -f "$ROOT/room_static.txt" ]; then ST="$(head -1 "$ROOT/room_static.txt")"; PO="$(head -1 "$ROOT/room_policy.txt" 2>/dev/null || echo lockstep)"; fi
  if [ -z "$ST" ] && [ -n "${OCTOBLAST_DESKTOP_BIN:-}" ]; then
    d=$(env -u BLT2_BIOS_DIR "$OCTOBLAST_DESKTOP_BIN" --print-identity --engine jit 2>/dev/null) || die "$OCTOBLAST_DESKTOP_BIN --print-identity failed"
    ST=$(printf '%s\n' "$d" | sed -n 's/^static=//p' | sed -n 1p); PO=$(printf '%s\n' "$d" | sed -n 's/^policy=//p' | sed -n 1p)
  fi
  [ -n "$ST" ] || die "no desktop room identity: set OCTOBLAST_DESKTOP_BIN (the real desktop build of this commit) or OCTOBLAST_ROOM_STATIC, or pass --no-identity"
  AUD_ID=(--expect-room-static "$ST" --expect-room-policy "$PO")
  say "desktop room static ${ST:0:16}... policy $PO"
fi

# ---- the audit ---------------------------------------------------------------------------------------------------------------
audit() {   # $1: the live APK's signature state: absent (before the owner's step) | required (after it)
  local sigmode="$1" rc=0 live NOTE="$OUT/KURULUM-INSTALL.txt"
  if [ ! -f "$NOTE" ]; then   # [3.7 U-ARAC] a release folder may have renamed the note (KURULUM-INSTALL-Android.txt)
    local n; for n in "$OUT"/KURULUM-INSTALL*.txt; do [ -f "$n" ] && NOTE="$n" && break; done
  fi
  mkdir -p "$WORK"
  live="$UNS"; [ -f "$LIVE" ] && live="$LIVE"
  say "audit (v3_audit.py APK rule): live APK, signature $sigmode, and the install note"
  # [3.7 U-ARAC] in a release folder there is no git checkout, so no address list: the address check ran on the unsigned APK at build time
  # and signing changes only the signature block, so kit mode accepts the gap (--no-addr) unless BLT2_VPS_ADDR is set.
  # [S-PAKET] a build in the public source has no address to look for either: tools/pkg/audit_addr.sh (the owner's checkout keeps the check).
  local AUD_ADDR=()
  if [ "$KITMODE" = 1 ]; then
    [ -n "${BLT2_VPS_ADDR:-}" ] || AUD_ADDR=(--no-addr)
  else
    . "$ROOT/tools/pkg/audit_addr.sh"; audit_addr_args "$ROOT" release_set
  fi
  python3 -I "$ROOT/tools/pkg/v3_audit.py" --apk-channel live --apk-signature "$sigmode" --require-apk --expect-exact --expect-brand Octoblast \
    ${AUD_ADDR[@]+"${AUD_ADDR[@]}"} ${AUD_ID[@]+"${AUD_ID[@]}"} "$live" "$NOTE" > "$WORK/audit-live.log" 2>&1 || rc=1
  grep -E '^(v3_audit:|FAIL|WARN|  APK|  meta)' "$WORK/audit-live.log" | sed 's/^/  /' || true
  if [ -f "$TST" ]; then
    say "audit (v3_audit.py APK rule): TEST APK"
    python3 -I "$ROOT/tools/pkg/v3_audit.py" --apk-channel test --apk-signature required --require-apk ${AUD_ADDR[@]+"${AUD_ADDR[@]}"} ${AUD_ID[@]+"${AUD_ID[@]}"} \
      "$TST" "$OUT/test/BU_KLASOR_ARKADASLARA_VERILMEZ.txt" > "$WORK/audit-test.log" 2>&1 || rc=1
    grep -E '^(v3_audit:|FAIL|WARN|  APK|  meta)' "$WORK/audit-test.log" | sed 's/^/  /' || true
  fi
  # andsec_apk_check.py (AND-SEC): manifest, signature and native hardening with the SDK's own tools. Before signing, its signature
  # checks must fail (the file is unsigned); every other FAIL counts.
  say "andsec_apk_check.py: live APK"
  python3 -I "$ROOT/android/tools/andsec_apk_check.py" "$live" --channel live > "$WORK/andsec-live.log" 2>&1 || true
  if grep -q . <<< "$(grep '^FAIL' "$WORK/andsec-live.log" | { [ "$sigmode" = absent ] && grep -v '^FAIL  signature' || cat; })"; then
    grep '^FAIL' "$WORK/andsec-live.log" | sed 's/^/  /'; rc=1
  fi
  tail -1 "$WORK/andsec-live.log" | sed 's/^/  /'
  if [ -f "$TST" ]; then
    python3 -I "$ROOT/android/tools/andsec_apk_check.py" "$TST" --channel test > "$WORK/andsec-test.log" 2>&1 || { grep '^FAIL' "$WORK/andsec-test.log" | sed 's/^/  /'; rc=1; }
    tail -1 "$WORK/andsec-test.log" | sed 's/^/  /'
  fi
  return $rc
}

sums() {
  if [ "$KITMODE" = 1 ] && [ ! -f "$OUT/SHA256SUMS" ]; then say "SHA256SUMS: this folder has none (the release folder's own list is refreshed by the main session)"; return 0; fi
  ( cd "$OUT" && find . -type f ! -name SHA256SUMS ! -name '.*' | sed 's|^\./||' | LC_ALL=C sort | while IFS= read -r f; do shasum -a 256 "$f"; done > SHA256SUMS )
  say "SHA256SUMS: $(wc -l < "$OUT/SHA256SUMS" | tr -d ' ') files"
}

note() {   # the install note: the template of tools/pkg/android_kurulum_v3.txt with the name, version and APK file name filled in
  # [3.7 S-METIN] the name is the one of the file handed out (RELEASE_NOTES_3.7.md), not OUTDIR's; the release folder step writes the date for DATE
  LC_ALL=C sed -e "s|@NAME@|Octoblast|g" -e "s|@VERSION@|${VER%.0}|g" -e "s|@APK@|Octoblast-${VER%.0}-Android-DATE.apk|g" "$ROOT/tools/pkg/android_kurulum_v3.txt" > "$OUT/KURULUM-INSTALL.txt"
}

# [3.7 U-ARAC, A-138] the signing step travels WITH the unsigned APK: OUT/imza/ and OUT/IMZA_KOMUTU.txt. Everything the owner's one-liner needs
# is a copy inside the release folder (this script, the audit, the SDK-tool wrapper, the note template, the room identity); the only outside
# inputs are his keystore, its alias and the SDK's apksigner (nothing is downloaded). No job folder, worktree or build folder is named.
make_sign_kit() {
  local K="$OUT/imza"
  rm -rf "${K:?}"; mkdir -p "$K/android/tools" "$K/tools/pkg"
  install -m 0755 "$ROOT/android/tools/release_set.sh" "$K/android/tools/release_set.sh"
  install -m 0644 "$ROOT/android/tools/andsec_apk_check.py" "$K/android/tools/andsec_apk_check.py"
  install -m 0644 "$ROOT/android/tools/android_station.py" "$K/android/tools/android_station.py"
  install -m 0644 "$ROOT/tools/pkg/v3_audit.py" "$K/tools/pkg/v3_audit.py"
  install -m 0644 "$ROOT/tools/pkg/android_kurulum_v3.txt" "$K/tools/pkg/android_kurulum_v3.txt"
  printf 'Octoblast signing kit (A-138): marks release_set.sh as running inside a release folder.\n' > "$K/IMZA_KIT"
  printf '%s\n' "$VER" > "$K/version.txt"
  if [ "${#AUD_ID[@]}" -gt 0 ]; then
    printf '%s\n' "$ST" > "$K/room_static.txt"; printf '%s\n' "$PO" > "$K/room_policy.txt"
  fi
  cat > "$K/imza.sh" <<'KIT'
#!/usr/bin/env bash
# imza.sh: the OWNER's signing step, run inside the release folder's android/ folder (the folder this imza/ folder sits in).
#   OCTOBLAST_KEYSTORE=<key file> OCTOBLAST_KEYALIAS=<alias> ./imza/imza.sh
# The key password is asked on the terminal (hidden, never stored). Nothing here reads any other key.
set -euo pipefail
H="$(cd "$(dirname "$0")" && pwd -P)"
OUTDIR="$(cd "$H/.." && pwd -P)"
NI=()
if [ -f "$H/room_static.txt" ]; then
  export OCTOBLAST_ROOM_STATIC="${OCTOBLAST_ROOM_STATIC:-$(head -1 "$H/room_static.txt")}"
else
  NI=(--no-identity)
fi
exec "$H/android/tools/release_set.sh" --sign-only ${NI[@]+"${NI[@]}"} "$OUTDIR"
KIT
  chmod 0755 "$K/imza.sh"
  cat > "$OUT/IMZA_KOMUTU.txt" <<EOF
Octoblast ${VER%.0} Android: imza adımı (yalnız sahip çalıştırır)

Bu klasördeki Octoblast-$VER-UNSIGNED.apk imzasızdır; telefona kurulmaz. İmzayı sahip kendi anahtarıyla atar.
İmza için gereken her şey bu klasörün içindeki imza/ klasöründedir; yayın klasörü nereye taşınırsa taşınsın çalışır.

Tek satır (bu dosyanın bulunduğu klasörde; <...> yerine kendi değerlerin; şifre ekranda gizli sorulur, hiçbir yere yazılmaz):

cd <bu dosyanın bulunduğu klasör> && OCTOBLAST_KEYSTORE=<anahtar dosyasının yolu> OCTOBLAST_KEYALIAS=<anahtar adı> ./imza/imza.sh

Betik ne yapar: imzasız APK'yı v2 + v3 ile imzalar, doğrular, hata ayıklama anahtarını reddeder, imzasız dosyayı siler,
imzalı APK'yı aynı adla (sondaki -UNSIGNED olmadan) yazar ve denetimi imza zorunlu olarak yeniden koşar.
Anahtar dosyası bu klasörün içinde olmamalıdır.

Anahtar uyarısı: önceki sürümlerle AYNI anahtar kullanılmalı (imzacı sertifikası SHA-256 e819733c...ef94). Başka anahtarla
imzalanan APK, telefondaki uygulamanın üzerine kurulmaz.

İmzadan sonra ana oturum imza/ klasörünü ve bu dosyayı kaldırır (arkadaşlara verilmez) ve yayın klasörünün SHA256SUMS'unu yeniler.
EOF
  say "signing kit written: imza/ + IMZA_KOMUTU.txt (paths inside this folder only)"
}

# ---- notes only: rewrite the install note and SHA256SUMS (no build, no key)
if [ "$NOTES_ONLY" = 1 ]; then note; sums; exit 0; fi

# ---- sign only: the owner's step --------------------------------------------------------------------------------------------
if [ "$SIGN_ONLY" = 1 ]; then
  if [ ! -f "$UNS" ]; then   # [3.7 U-ARAC] a release folder may carry a dated name (Octoblast-3.7-Android-DATE-UNSIGNED.apk): exactly one *-UNSIGNED.apk
    cands=(); for f in "$OUT"/*-UNSIGNED.apk; do [ -f "$f" ] && cands+=("$f"); done
    if [ "${#cands[@]}" = 1 ]; then UNS="${cands[0]}"; LIVE="${UNS%-UNSIGNED.apk}.apk"; fi
  fi
  [ -f "$UNS" ] || die "no unsigned APK (*-UNSIGNED.apk) in $OUT: run the build first (android/tools/release_set.sh OUTDIR)"
  KS="${OCTOBLAST_KEYSTORE:-}"; KA="${OCTOBLAST_KEYALIAS:-}"
  [ -n "$KS" ] && [ -f "$KS" ] || die "OCTOBLAST_KEYSTORE must name your release keystore file"
  [ -n "$KA" ] || die "OCTOBLAST_KEYALIAS must name the key alias"
  case "$KS" in "$OUT"/*|"$WORK"/*) die "the release keystore must not live inside the release set or the work folder" ;; esac
  if [ -z "${OCTOBLAST_KEYPASS:-}" ]; then
    [ -t 0 ] || die "no terminal to ask the key password on (set OCTOBLAST_KEYPASS in your own shell, not in a file)"
    printf 'Key password for %s (typing is hidden, nothing is stored): ' "$(basename "$KS")" >&2
    IFS= read -rs OCTOBLAST_KEYPASS; printf '\n' >&2
  fi
  [ -n "$OCTOBLAST_KEYPASS" ] || die "empty password"
  export OCTOBLAST_KEYPASS
  TMP="$OUT/.signing.$$.apk"
  JAVA_HOME="$JH" PATH="$JH/bin:$PATH" "$BT/apksigner" sign --ks "$KS" --ks-pass env:OCTOBLAST_KEYPASS --key-pass env:OCTOBLAST_KEYPASS \
    --ks-key-alias "$KA" --v1-signing-enabled false --v2-signing-enabled true --v3-signing-enabled true --min-sdk-version 26 --out "$TMP" "$UNS" \
    || die "apksigner failed (wrong password, alias or keystore type?)"
  unset OCTOBLAST_KEYPASS
  out=$(JAVA_HOME="$JH" PATH="$JH/bin:$PATH" "$BT/apksigner" verify -v --print-certs --min-sdk-version 26 "$TMP" 2>&1) || die "the signed APK does not verify"
  if grep -qE 'throwaway debug key|Android Debug' <<< "$out"; then die "that key is a debug / throw-away key: refusing"; fi
  printf '%s\n' "$out" | grep -E 'Verifies|scheme \(APK Signature Scheme v[23]\)|Number of signers|certificate SHA-256 digest' | sed 's/^/  /' >&2
  mv "$TMP" "$LIVE"; rm -f "$TMP.idsig" "$LIVE.idsig"; TMP=""
  rm -f "$UNS"
  say "signed: $LIVE (note the certificate SHA-256 above: every later release must be signed with the same key)"
  say "KEY WARNING: keep the keystore file and its password safe. Every later APK must be signed with this same key; if it is lost, the next"
  say "APK cannot update the installed app: every friend has to uninstall it first and loses the saves (ruling 161: no backup is required)."
  sums
  mkdir -p "$WORK"
  audit required || die "the audit FAILED after signing (see above)"
  # [3.7 U-ARAC, A-139 (5)] the folder is named from the version (3.7.0 -> release-3.7), not hard-coded
  if [ "$KITMODE" = 1 ]; then
    say "DONE: the Android set is signed in place: $(basename "$LIVE") in $OUT. The folder imza/ and IMZA_KOMUTU.txt are no longer needed there (the main session removes them and refreshes the release SHA256SUMS)."
  else
    say "DONE: the Android set is signed. Copy $OUT into the release folder (dist/release-${VER%.0}/android/)."
  fi
  exit 0
fi

# ---- build ---------------------------------------------------------------------------------------------------------------------
TAR="${OCTOBLAST_SDL_TARBALL:?set OCTOBLAST_SDL_TARBALL to the approved SDL2-2.32.10.tar.gz}"
[ -f "$TAR" ] || die "$TAR is not a file"
mkdir -p "$WORK" "$OUT/test"
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-1700000000}"
export OCTOBLAST_SDL_TARBALL="$TAR" OCTOBLAST_VERSION_NAME="$VER" OCTOBLAST_VERSION_CODE="$VCODE" JOBS="${JOBS:-4}"
NDK="${ANDROID_NDK:-$(ls -d "$SDK"/ndk/* | sort -V | tail -1)}"
# build machine paths out of the binaries (SEC-7 / SEC1-18: the live set must not carry the user name of the build Mac)
pm() { printf -- '-ffile-prefix-map=%s/=/src/;-ffile-prefix-map=%s/=/build/;-ffile-prefix-map=%s/=/ndk/;-ffile-prefix-map=%s/=/sdk/' "$ROOT" "$WORK" "$NDK" "$SDK"; }
export OCTOBLAST_CMAKE_ARGS="-DCMAKE_PROJECT_INCLUDE=$ROOT/android/cmake/octoblast_path_map.cmake -DBLT2_PATH_MAP_FLAGS=$(pm)"
BUILD=(nice -n 10 "$ROOT/android/tools/build_nogradle.sh")

say "build 1/2: live channel, unsigned (version $VER, versionCode $VCODE)"
OCTOBLAST_UNSIGNED=1 "${BUILD[@]}" "$WORK/live" live > "$WORK/build-live.log" 2>&1 || { tail -30 "$WORK/build-live.log"; die "live build failed (log: $WORK/build-live.log)"; }
rm -f "$LIVE"; cp "$WORK/live/octoblast-live-nogradle-unsigned.apk" "$UNS"
if [ "$NO_TEST" = 0 ]; then
  say "build 2/2: TEST channel (own application id com.octoblast.app.test)"
  if [ -n "${OCTOBLAST_TEST_KEYSTORE:-}" ]; then
    export OCTOBLAST_KEYSTORE="$OCTOBLAST_TEST_KEYSTORE" OCTOBLAST_KEYPASS="${OCTOBLAST_TEST_KEYPASS:-android}" OCTOBLAST_KEYALIAS="${OCTOBLAST_TEST_KEYALIAS:-octoblast}"
  else
    unset OCTOBLAST_KEYSTORE OCTOBLAST_KEYPASS OCTOBLAST_KEYALIAS
  fi
  "${BUILD[@]}" "$WORK/test" test > "$WORK/build-test.log" 2>&1 || { tail -30 "$WORK/build-test.log"; die "TEST build failed (log: $WORK/build-test.log)"; }
  cp "$WORK/test/octoblast-test-nogradle.apk" "$TST"
  cat > "$OUT/test/BU_KLASOR_ARKADASLARA_VERILMEZ.txt" <<EOF
Octoblast $VER - Android TEST APK (ARKADASLARA VERILMEZ)
=====================================================

Bu klasördeki APK yalnız deneme içindir. Arkadaşlara KURULUM-INSTALL.txt ile gelen canlı APK gider.

- Adı "Octoblast TEST", uygulama kimliği com.octoblast.app.test: canlı uygulamanın yanına ayrı bir uygulama olarak kurulur,
  kayıtlarını ayrı tutar, canlı uygulamaya dokunmaz. Test sunucusunu kullanır; canlı odalar onda görünmez.
- Hata ayıklamaya açıktır (debuggable). Test anahtarıyla imzalıdır; canlı anahtarla ilgisi yoktur.
- Oda kimliği canlı APK ile aynıdır.
EOF
fi
note
make_sign_kit
rm -f "$OUT"/*.idsig "$OUT"/test/*.idsig
sums
RC=0
audit absent || RC=1
for f in "$UNS" "$TST"; do [ -f "$f" ] && say "sha256 $(shasum -a 256 "$f" | cut -d' ' -f1)  $(basename "$f")"; done
[ "$RC" = 0 ] || die "the audit FAILED (see above and the logs in $WORK)"
if [ -n "$OWNER_KS" ] && [ -n "$OWNER_KA" ] && [ -n "$OWNER_KP" ]; then
  say "the owner's key variables are set: signing in the same run"
  export OCTOBLAST_KEYSTORE="$OWNER_KS" OCTOBLAST_KEYALIAS="$OWNER_KA" OCTOBLAST_KEYPASS="$OWNER_KP"
  NI=(); [ "$NO_IDENT" = 1 ] && NI=(--no-identity)
  exec "$0" --sign-only ${NI[@]+"${NI[@]}"} "$OUT"
fi
say "BUILD DONE: the live APK is UNSIGNED. The owner's signing step is the last one (see the header of this script)."
