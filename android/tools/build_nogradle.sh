#!/usr/bin/env bash
# build_nogradle.sh OUT [test|live] -- AND-2: the app WITHOUT Gradle: NDK CMake + javac + d8 + aapt2 + zipalign + apksigner of
# the installed SDK (the AND-1 bench way). Same native build, same SDL, same Java classes as the Gradle project; for the
# fallback and for a quick desk build. Offline. Env:
#   OCTOBLAST_SDL_TARBALL  the approved SDL2-2.32.10.tar.gz (required)
#   ANDROID_HOME (default ~/Library/Android/sdk), JAVA_HOME (default: Temurin 17), JOBS (default 4, at most 4: the memory rule of 15 Nov 2026; run under nice -n 10)
#   OCTOBLAST_CMAKE_ARGS   extra -D options for the native configure (AND-ID)
#   OCTOBLAST_KEYSTORE / OCTOBLAST_KEYPASS / OCTOBLAST_KEYALIAS: the signing key (default: a throw-away debug key in OUT/key/)
#   [AND-14-HAZIRLIK] OCTOBLAST_UNSIGNED=1: stop after zipalign; the output is OUT/octoblast-CH-nogradle-unsigned.apk, no key is made or read
#                     (android/tools/release_set.sh signs it later, with the owner's key). OCTOBLAST_VERSION_NAME: the manifest versionName
#                     (default 3.7.0); OCTOBLAST_VERSION_CODE (default 3700, as release_set.sh). SOURCE_DATE_EPOCH (default 1700000000 in release_set.sh): fixed file times in the APK.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:?usage: build_nogradle.sh OUT [test|live]}"
CH="${2:-test}"
[ "$CH" = test ] || [ "$CH" = live ] || { echo "channel must be test or live" >&2; exit 2; }
TAR="${OCTOBLAST_SDL_TARBALL:?set OCTOBLAST_SDL_TARBALL to the approved SDL2-2.32.10.tar.gz}"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
NDK="${ANDROID_NDK:-$(ls -d "$SDK"/ndk/* | sort -V | tail -1)}"
BT="${BUILD_TOOLS:-$(ls -d "$SDK"/build-tools/* | sort -V | tail -1)}"
JAR="$(ls -d "$SDK"/platforms/android-*/android.jar | sort -V | tail -1)"
JH="${JAVA_HOME:-$(/usr/libexec/java_home -v 17)}"
JOBS="${JOBS:-4}"; [ "$JOBS" -le 4 ] || JOBS=4
CMAKE="${CMAKE:-$(ls -d "$SDK"/cmake/*/bin/cmake | sort -V | tail -1)}"
NINJA="$(dirname "$CMAKE")/ninja"
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
if [ "$CH" = test ]; then PKG=com.octoblast.app.test; NAME="Octoblast TEST"; else PKG=com.octoblast.app; NAME="Octoblast"; fi
# [AND-FIX1] OCTOBLAST_APP_ID (test channel only): another application id and name for a PARALLEL test install (own data folder), for the day the
# signing key of the installed TEST app is gone: install -r then fails with INSTALL_FAILED_UPDATE_INCOMPATIBLE and the only way to put the
# same id on the phone is to uninstall it (the owner's settings, saves and files with it). The default is unchanged.
if [ "$CH" = test ] && [ -n "${OCTOBLAST_APP_ID:-}" ]; then PKG="$OCTOBLAST_APP_ID"; NAME="Octoblast TEST (${PKG##*.})"; fi

# [AND-ID] OCTOBLAST_CMAKE_ARGS: extra -D options for the native configure, space separated (e.g. the TEST-only fm1 gate build:
# -DOCTO_ANDROID_FASTMEM_TEST=ON, see android/android_room_class.cmake). Empty by default.
read -r -a XCM <<< "${OCTOBLAST_CMAKE_ARGS:-}"
# [CLEAN-TAK-1] the WM layers A/C (BLT2_WM_LAYER old|clean; default: tools/pkg/wm_layer.sh, the packages' one switch)
. "$ROOT/tools/pkg/wm_layer.sh"
WM_LAYER=$(wm_layer_get "$ROOT") || exit 2
echo "build_nogradle: WM layers $WM_LAYER"
"$ROOT/android/tools/prepare_sdl.sh" "$TAR" "$OUT/sdl-src"
SDL="$OUT/sdl-src/SDL2-2.32.10"

# native
"$CMAKE" -S "$ROOT/android" -B "$OUT/native-$CH" -G Ninja -DCMAKE_MAKE_PROGRAM="$NINJA" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 \
  -DANDROID_STL=c++_static -DBLT2_CHANNEL="$CH" -DSDL2_SOURCE_DIR="$SDL" -DOCTO_JOBS="$JOBS" -DBLT2_WM_LAYER="$WM_LAYER" ${XCM[@]+"${XCM[@]}"} > "$OUT/native-$CH.cfg.log" 2>&1 || { tail -30 "$OUT/native-$CH.cfg.log"; exit 1; }
"$CMAKE" --build "$OUT/native-$CH" --target main SDL2 -j "$JOBS" > "$OUT/native-$CH.build.log" 2>&1 || { tail -40 "$OUT/native-$CH.build.log"; exit 1; }

# java -> dex
S="$OUT/stage-$CH"; rm -rf "${S:?}"; mkdir -p "$S/classes" "$S/apk/lib/arm64-v8a" "$S/res/values"
"$JH/bin/javac" --release 8 -nowarn -classpath "$JAR" -d "$S/classes" "$SDL"/android-project/app/src/main/java/org/libsdl/app/*.java \
  "$ROOT"/android/app/src/main/java/com/octoblast/app/*.java 2> "$OUT/javac-$CH.log" || { cat "$OUT/javac-$CH.log"; exit 1; }
( cd "$S/classes" && find . -name '*.class' | sed 's|^\./||' > "$S/classes.txt" )
"$BT/d8" --release --min-api 26 --lib "$JAR" --output "$S" $(cd "$S/classes" && find . -name '*.class' | sed "s|^\./|$S/classes/|")
# resources + manifest
cat > "$S/res/values/strings.xml" <<XML
<?xml version="1.0" encoding="utf-8"?><resources><string name="app_name">$NAME</string></resources>
XML
cp -R "$ROOT"/android/app/src/main/res/mipmap-* "$S/res/"   # AND-3: the launcher icon
"$BT/aapt2" compile -o "$S/res.zip" --dir "$S/res"
sed -e "s|<manifest |<manifest package=\"com.octoblast.app\" android:versionCode=\"${OCTOBLAST_VERSION_CODE:-3700}\" android:versionName=\"${OCTOBLAST_VERSION_NAME:-3.7.0}\" |" \
  -e "s|\${appName}|$NAME|g" -e "s|\${applicationId}|$PKG|g" -e "s|\${channel}|$CH|g" "$ROOT/android/app/src/main/AndroidManifest.xml" > "$S/AndroidManifest.xml"
# assets: the same list as the Gradle task
mkdir -p "$S/assets/assets/fonts"
cp "$ROOT"/app20/assets/fonts/*.ttf "$S/assets/assets/fonts/"; cp "$ROOT/app20/assets/background.png" "$S/assets/assets/"
( cd "$S/assets" && find assets -type f | LC_ALL=C sort > octoblast_assets.txt )
# [3.7 V-LISANS] assets/LICENSES: the GPL text, the third-party notices, the source address (not on the list above: nothing copies them out)
python3 -I "$ROOT/tools/licences/licences.py" check
python3 -I "$ROOT/tools/licences/licences.py" stage android "$S/assets/LICENSES" --name "$NAME" --version "${OCTOBLAST_VERSION_NAME:-3.7.0}" --strict
DBG=(); [ "$CH" = test ] && DBG=(--debug-mode)   # the TEST app is debuggable (run-as), like the Gradle debug variant
"$BT/aapt2" link ${DBG[@]+"${DBG[@]}"} -I "$JAR" --manifest "$S/AndroidManifest.xml" --min-sdk-version 26 --target-sdk-version 36 \
  --rename-manifest-package "$PKG" -A "$S/assets" -o "$S/base.apk" "$S/res.zip"
STRIP="$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-strip"
"$STRIP" --strip-unneeded -o "$S/apk/lib/arm64-v8a/libmain.so" "$OUT/native-$CH/libmain.so"
"$STRIP" --strip-unneeded -o "$S/apk/lib/arm64-v8a/libSDL2.so" "$OUT/native-$CH/sdl2/libSDL2.so"
cp "$S/classes.dex" "$S/apk/classes.dex"
# [AND-14-HAZIRLIK] fixed file times (zip stores the mtime of what it adds): the same inputs give the same APK bytes
if [ -n "${SOURCE_DATE_EPOCH:-}" ]; then
  TS="$(date -u -r "$SOURCE_DATE_EPOCH" +%Y%m%d%H%M.%S 2>/dev/null || date -u -d "@$SOURCE_DATE_EPOCH" +%Y%m%d%H%M.%S)"
  find "$S/apk" -exec touch -h -t "$TS" {} +
fi
( cd "$S/apk" && find lib -type f | LC_ALL=C sort | zip -q -0 -X -@ "$S/base.apk" && zip -q -9 -X "$S/base.apk" classes.dex )
"$BT/zipalign" -f -P 16 4 "$S/base.apk" "$S/aligned.apk"
if [ "${OCTOBLAST_UNSIGNED:-0}" = 1 ]; then
  APK="$OUT/octoblast-$CH-nogradle-unsigned.apk"; cp "$S/aligned.apk" "$APK"
  echo "build_nogradle: $APK ($PKG, $NAME, UNSIGNED: not installable until signed)"; exit 0
fi
KS="${OCTOBLAST_KEYSTORE:-$OUT/key/debug.keystore}"; KP="${OCTOBLAST_KEYPASS:-android}"; KA="${OCTOBLAST_KEYALIAS:-octoblast}"
if [ ! -f "$KS" ]; then
  mkdir -p "$(dirname "$KS")"
  "$JH/bin/keytool" -genkeypair -keystore "$KS" -storepass "$KP" -keypass "$KP" -alias "$KA" -keyalg RSA -keysize 2048 \
    -validity 3650 -dname "CN=Octoblast throwaway debug key" > /dev/null 2>&1
fi
APK="$OUT/octoblast-$CH-nogradle.apk"
JAVA_HOME="$JH" PATH="$JH/bin:$PATH" "$BT/apksigner" sign --ks "$KS" --ks-pass "pass:$KP" --key-pass "pass:$KP" --ks-key-alias "$KA" \
  --out "$APK" "$S/aligned.apk"
JAVA_HOME="$JH" PATH="$JH/bin:$PATH" "$BT/apksigner" verify "$APK"
rm -f "$APK.idsig"
echo "build_nogradle: $APK ($PKG, $NAME)"
