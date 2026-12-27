#!/bin/bash
# U3 (track D): macOS universal package builder for the single-program U3 app
# (docs/U3_PLAN.md §2.1, §5 track D, §8 R9; adapted from wp3/tools/build_test_app.sh and
# wp3/tools/build_runner_universal.sh). Two release channels (CMake BLT2_CHANNEL, docs/RELEASE_2_0.md):
#   test (default)  `dist-test-u3/Bomberman Land Touch! 2 TEST.app`, bundle id com.bomberman.lt2.test, port 26790
#   live            `dist-live20/Bomberman Land Touch! 2.app` (Canlı 2.0), bundle id com.bomberman.lt2.launcher,
#                   data folder "Bomberman Land Touch 2" and port 26700 (= the Canlı 1.0 app's), no TEST marks
# [v3 polish 1] --v3: the public v3 channel (CMake BLT2_V3_SETUP=ON, PLAN 8.1 ruling 61 (2)): the name "Octoblast"
#   test            `dist-v3-test/Octoblast TEST.app`, bundle id com.octoblast.test, data folder "Octoblast TEST", port 26790
#   live            `dist-v3/Octoblast.app`, bundle id com.octoblast.app, data folder "Octoblast", port 26700
#                   No ROM in the bundle (the player points to their own in Kurulum) and no BIOS, as before.
#                   [v3 r-host] Version 3.0 (PLAN 8.1 ruling 78) and the owner's 3.0 icon (ruling 80):
#                   app20/assets/icon/octoblast.icns (tools/pkg/make_icons.sh) as Resources/AppIcon.icns
#                   (CFBundleIconFile AppIcon), TEST and live alike; never wp3/assets/*.icns (the 2.x ROM banner icon,
#                   ROM-derived, docs/REPO_MANIFEST.md). With --zip the install text tools/pkg/mac_kurulum_v3.txt goes
#                   next to the zip as KURULUM-INSTALL.txt (never into the bundle: package_checks.sh refuses *.txt).
#
# Usage:
#   [BLT2_VPS_ADDR=<live server ip>] app20/tools/macos/build_app.sh [--channel live|test] [--v3] [--real-session] [--zip] [--skip-rust] [--out DIR]
#     (default)       build `blt2` with the stub session (-DBLT2_SESSION_STUB=ON -DBLT2_BUILD_APP=OFF)
#     --channel C     release channel test (default) | live
#     --v3            the public v3 channel: Octoblast names, the Kurulum, no ROM in the bundle
#     --real-session  build `blt2` with the real session (-DBLT2_SESSION_STUB=OFF -DBLT2_BUILD_APP=ON)
#     --zip           also produce the .zip (+ `SHA256SUMS.txt`) next to the app
#     --skip-rust     reuse the last universal `blt2-server` in `build-app20-pkg-cargo/univ/blt2-server`
#     --out DIR       output folder (default dist-test-u3 / dist-live20, inside blt2-2.0)
#   BLT2_PKG_BUILD_ROOT=<dir>  [v3 pkg] where the build trees go (default: this checkout, as before); the v3 package
#                   driver (tools/pkg/build_v3_packages.sh) puts them next to the worktree (wt/<name>-target)
#   BLT2_V3_AUDIT_REPORT=<file> [v3 pkg] where --v3 writes the content audit's report (default <out>/v3_audit.txt)
#   BLT2_WM_LAYER=old|clean [CLEAN-TAK-1] the WM layers A/C of --real-session (CMake BLT2_WM_LAYER): old = the derived files
#                   (wp2/net_src/wm_hle.*, wm_ds_hle.cpp, owner's Mac only), clean = wp2/net_src_clean (no derived file needed).
#                   Unset: BLT2_WM_LAYER_DEFAULT in tools/pkg/wm_layer.sh (the package scripts' single switch). A clean
#                   build's trees get the suffix -clean (build-app20-pkg-real-v3-clean-arm64 ...), so old and clean never share one.
#
# Rules enforced:
#   - Never installs into /Applications, never touches installed apps or their data folders.
#   - Never executes the x86_64 slice on this Mac (compiles + lipos + inspects only).
#   - Uses at most -j4 for make/ninja/cargo.
#   - [3.7 V-LISANS] --v3 puts the licence folder into the bundle (Contents/Resources/LICENSES, tools/licences/licences.py stage
#     mac): GPL and AGPL texts, the third-party notices, the Rust crates, the source address. A live build stops while a text is missing.
#   - Runs package_checks.sh (allowlist, no saves/settings/logs/readme/bios/firmware/server addr,
#     one executable per role, universal slices, valid ad-hoc codesign).
#   - [v3 pkg] --v3 also runs the v3 content audit (tools/pkg/v3_audit.py: no ROM, BIOS, save, key material or server
#     address, the Octoblast names in Info.plist) on the bundle and the zip; a failed audit fails the build.
set -euo pipefail

D=$(cd "$(dirname "$0")/../../.." && pwd)
P=$(cd "$D/.." && pwd)
# release 2.2 RC: the project folder (bomberman-lt2, ROM and installed-app checks) sits next to the MAIN checkout; a linked
# worktree (wt/<name>) finds it through git's common dir. BLT2_PROJECT_PARENT overrides.
GC=$(git -C "$D" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)
if [ -n "$GC" ] && [ -d "$GC/../../bomberman-lt2" ]; then P=$(cd "$GC/../.." && pwd); fi
P=${BLT2_PROJECT_PARENT:-$P}
CHANNEL=test
OUT_ARG=
LIVE_APPS=("/Applications/Bomberman Land Touch! 2.app" "$P/bomberman-lt2/Bomberman Land Touch! 2.app")
ROM_NAME="Bomberman Land Touch! 2 (Europe) (En,Fr,De,Es,It).nds"
ROM="$P/bomberman-lt2/rom/$ROM_NAME"
ROM_SHA1=a6818fae967e9b9651e52d2a3ffa71d048f8a0e1
# [3.7 V-SABIT, VEKSIK-4] the universal SDL2 is not part of the source: BLT2_SDL2_UNIVERSAL_DIR names your own copy
SDL_DIR=${BLT2_SDL2_UNIVERSAL_DIR:-"$D/wp3/third_party/sdl2-universal"}
SDL="$SDL_DIR/lib/libSDL2-2.0.0.dylib"
PLIST_IN="$D/app20/host/macos/Info.plist.in"
ASSETS_DIR="$D/app20/assets"
BR=${BLT2_PKG_BUILD_ROOT:-$D}        # [v3 pkg] build-tree root (default: this checkout, unchanged for 2.x)
CT="$BR/build-app20-pkg-cargo"
UNIV_DIR="$BR/build-app20-pkg-univ"   # (live: ...-univ-live, set below)
VER="2.2.0"                            # the 2.x line; [v3 r-host] --v3 sets 3.0 below (ruling 78)
POLICY=${BLT2_ENGINE_POLICY:-lockstep}
# [CLEAN-TAK-1] the WM layers (BLT2_WM_LAYER; default: tools/pkg/wm_layer.sh, the one place the package default lives)
. "$D/tools/pkg/wm_layer.sh"
WM_LAYER=$(wm_layer_get "$D") || exit 2
CORE="$D/melonDS-2.0"
FREEBIOS9=e10e164e7d82c83cbf763388d0c3c8fb33e48451c39cbe3a052e589aa645de74
FREEBIOS7=a067b0e483fc16fbcb9294d6b7a1ac86f7dc41a4407654ec3bc554d0809ae76a

REAL_SESSION=0
ZIP=0
SKIP_RUST=0
V3=0
while [ $# -gt 0 ]; do
  case "$1" in
    --real-session) REAL_SESSION=1 ;;
    --zip) ZIP=1 ;;
    --v3) V3=1 ;;
    --skip-rust) SKIP_RUST=1 ;;
    --channel) shift; CHANNEL=${1:-}; [ "$CHANNEL" = live ] || [ "$CHANNEL" = test ] \
                 || { echo "build_app: --channel wants live or test" >&2; exit 2; } ;;
    --out) shift; OUT_ARG=${1:-}; [ -n "$OUT_ARG" ] || { echo "build_app: --out wants a folder" >&2; exit 2; } ;;
    -h|--help)
      echo "usage: [BLT2_VPS_ADDR=<ip>] $0 [--channel live|test] [--v3] [--real-session] [--zip] [--skip-rust] [--out DIR]"
      exit 0
      ;;
    *) echo "build_app: unknown argument '$1'" >&2; exit 2 ;;
  esac
  shift
done

# per-channel names (the Info.plist, the zip, the build dirs, the safety checks)
if [ "$V3" = 1 ] && [ "$CHANNEL" = live ]; then   # [v3 polish 1] the public v3 channel (app/app_api.h kPublicBrand)
  APP_NAME="Octoblast"
  BUNDLE_ID="com.octoblast.app"
  ICON="$D/app20/assets/icon/octoblast.icns"   # [v3 r-host] the owner's picture (ruling 80); never the 2.x ROM banner icon
  OUT="${OUT_ARG:-$D/dist-v3}"
  ZIP_NAME="Octoblast (macOS).zip"
  CH_SUFFIX="-v3live"
  WANT_PORT=26700
  WANT_DIR="Octoblast"
elif [ "$V3" = 1 ]; then
  APP_NAME="Octoblast TEST"
  BUNDLE_ID="com.octoblast.test"
  ICON="$D/app20/assets/icon/octoblast.icns"
  OUT="${OUT_ARG:-$D/dist-v3-test}"
  ZIP_NAME="Octoblast TEST (macOS).zip"
  CH_SUFFIX="-v3"
  WANT_PORT=26790
  WANT_DIR="Octoblast TEST"
elif [ "$CHANNEL" = live ]; then
  APP_NAME="Bomberman Land Touch! 2"
  BUNDLE_ID="com.bomberman.lt2.launcher"
  ICON="$D/wp3/assets/AppIcon.icns"
  OUT="${OUT_ARG:-$D/dist-live20}"
  ZIP_NAME="Bomberman Land Touch 2 (macOS).zip"
  CH_SUFFIX="-live"
  WANT_PORT=26700
  WANT_DIR="Bomberman Land Touch 2"
else
  APP_NAME="Bomberman Land Touch! 2 TEST"
  BUNDLE_ID="com.bomberman.lt2.test"
  ICON="$D/wp3/assets/AppIcon-TEST.icns"
  OUT="${OUT_ARG:-$D/dist-test-u3}"
  ZIP_NAME="Bomberman Land Touch 2 TEST (macOS).zip"
  CH_SUFFIX=""
  WANT_PORT=26790
  WANT_DIR="Bomberman Land Touch 2 TEST"
fi
[ "$WM_LAYER" = clean ] && CH_SUFFIX="${CH_SUFFIX}-clean"   # [CLEAN-TAK-1] own build trees for the clean layers
NAME="$APP_NAME.app"
APP="$OUT/$NAME"
STAGE="$OUT/staging"
SAPP="$STAGE/$NAME"
export BUNDLE_ID   # package_checks.sh
if [ "$V3" = 1 ]; then
  export BLT2_PKG_NO_ROM=1    # package_checks.sh: the v3 bundle has no Resources/rom/
  export BLT2_PKG_LICENCES=mac   # [3.7 V-LISANS] ... and holds Resources/LICENSES/
  V3_FLAG=ON
  VER="3.7"                   # [v3 r-host] ruling 78: Octoblast; 3.7 [VERS-37] (Info.plist CFBundleShortVersionString/CFBundleVersion)
  NOTE_SRC="$D/tools/pkg/mac_kurulum_v3.txt"   # the install text next to the zip
else
  V3_FLAG=OFF
fi

JOBS=${BLT2_JOBS:-4}
[ "$JOBS" -le 4 ] 2>/dev/null || JOBS=4
VPS_ADDR=${BLT2_VPS_ADDR:-}
VPS_ADDR=${VPS_ADDR%%:*}
export PATH="$HOME/.cargo/bin:$PATH"
export MACOSX_DEPLOYMENT_TARGET=11.0
# [SEC-7, SEC1-18] no build machine user name or folder layout inside the shipped binaries: the compilers rewrite the checkout
# and the build root (__FILE__, assert and log paths, teakra); cargo rewrites the checkout, the cargo and rustup homes; the
# macOS debug map (N_OSO object paths) is cut with -C strip=debuginfo; the developer assets-dir definition is dropped by tools/pkg/cmake/strip_build_paths.cmake. Compiler flags and a hook in tools/:
# no hashed source, so the network identity is unchanged (docs/v35/SEC-7.md). v3_audit.py fails a live package that still has one.
PATHMAP="-ffile-prefix-map=$D/=/src/ -ffile-prefix-map=$BR/=/build/"
STRIP_HOOK="$D/tools/pkg/cmake/strip_build_paths.cmake"
RUST_PATHMAP="--remap-path-prefix=$D=/src --remap-path-prefix=${CARGO_HOME:-$HOME/.cargo}=/cargo --remap-path-prefix=${RUSTUP_HOME:-$HOME/.rustup}=/rustup --remap-path-prefix=$BR=/build -C strip=debuginfo"

fail() { echo "build_app: $*" >&2; exit 3; }

# ── 1. Input & safety checks ────────────────────────────────────────────────
UNIV_DIR="$BR/build-app20-pkg-univ$CH_SUFFIX"
mkdir -p "$OUT"
for a in "${LIVE_APPS[@]}"; do
  [ "$(cd "$OUT" 2>/dev/null && pwd -P)/$NAME" != "$(cd "$(dirname "$a")" 2>/dev/null && pwd -P)/$(basename "$a")" ] \
    || fail "output would overwrite a live app: $a"
done
case "$(cd "$OUT" && pwd -P)" in /Applications|/Applications/*) fail "output folder is inside /Applications" ;; esac

# the channel constants of app/app_api.h (a compile definition picks the live set; see BLT2_CHANNEL in app20/CMakeLists.txt)
grep -q "kDefaultLobbyPort = $WANT_PORT;" "$D/app20/app/app_api.h" \
  || fail "app20/app/app_api.h has no kDefaultLobbyPort = $WANT_PORT for channel $CHANNEL"
grep -q "kAppDirName = \"$WANT_DIR\"" "$D/app20/app/app_api.h" \
  || fail "app20/app/app_api.h has no kAppDirName \"$WANT_DIR\" for channel $CHANNEL"
[ -f "$ICON" ] || fail "icon missing: $ICON"
if [ "$V3" = 1 ]; then   # [v3 r-host] the 3.0 icon, never the ROM-derived 2.x one; the install text
  [ "$(head -c 4 "$ICON")" = icns ] || fail "$ICON is not an .icns file"
  case "$ICON" in */wp3/assets/*) fail "the v3 bundle must not carry the 2.x (ROM banner) icon" ;; esac
  [ -f "$NOTE_SRC" ] || fail "install text missing: $NOTE_SRC"
fi

if [ "$V3" = 0 ]; then   # the v3 bundle ships no ROM
  [ -f "$ROM" ] || fail "ROM missing: $ROM"
  [ "$(shasum -a 1 "$ROM" | cut -d' ' -f1)" = "$ROM_SHA1" ] || fail "ROM SHA-1 mismatch (expected $ROM_SHA1)"
fi
if [ ! -f "$SDL" ] || [ ! -f "$SDL_DIR/SDL2Config.cmake" ]; then
  # [3.7 V-SABIT, VEKSIK-4] say exactly what to supply (the public source has no SDL2 binary)
  fail "universal SDL2 missing in $SDL_DIR. This packager makes an arm64 + x86_64 app and needs a universal SDL2 2.x
  build there (or in the folder BLT2_SDL2_UNIVERSAL_DIR names): lib/libSDL2-2.0.0.dylib with both slices (lipo -archs:
  arm64 x86_64) and install name @executable_path/libSDL2-2.0.0.dylib, and an SDL2Config.cmake beside lib/ that defines
  the imported target SDL2::SDL2 (IMPORTED_LOCATION that dylib, INTERFACE_INCLUDE_DIRECTORIES the SDL2 headers).
  For a build for this Mac only, use the plain cmake build of the README with the system SDL2 instead (no app bundle)."
fi
for f in ${ICON:+"$ICON"} "$PLIST_IN" "$SDL" "$ASSETS_DIR/background.png" \
         "$ASSETS_DIR/fonts/Baloo2-ExtraBold.ttf" \
         "$ASSETS_DIR/fonts/LuckiestGuy-Regular.ttf" \
         "$ASSETS_DIR/fonts/Nunito-Black.ttf" \
         "$ASSETS_DIR/fonts/Nunito-Bold.ttf"; do
  [ -f "$f" ] || fail "required input file missing: $f"
done

if [ "$V3" = 1 ]; then   # [3.7 V-LISANS] the licence list is sound, its generated files are fresh, every crate of the server is in it
  python3 -I "$D/tools/licences/licences.py" check || fail "the licence list needs attention (tools/licences/components.json)"
  for t in aarch64-apple-darwin x86_64-apple-darwin; do
    python3 -I "$D/tools/licences/licences.py" crates check --target "$t" || fail "a Rust crate of blt2-server has no licence entry"
  done
fi

# ── 2. Configure & build `blt2` for arm64 and x86_64 (universal) ────────────
if [ "$REAL_SESSION" = 1 ]; then
  MODE_TAG="real"
  echo "=== Building blt2 (REAL SESSION: -DBLT2_SESSION_STUB=OFF -DBLT2_BUILD_APP=ON, -j$JOBS) ==="
  echo "=== WM layers A/C: $WM_LAYER (BLT2_WM_LAYER) ==="
  if [ "$WM_LAYER" = clean ]; then   # [CLEAN-TAK-1] the clean layers need none of the derived files
    WM_REQ=("$D/wp2/net_src_clean/clean_layers.h" "$D/wp2/net_src_clean/station.cpp" "$D/wp2/net_src_clean/share.cpp")
  else
    WM_REQ=("$D/wp2/net_src/wm_hle.cpp" "$D/wp2/net_src/wm_hle.h" "$D/wp2/net_src/wm_ds_hle.cpp")
  fi
  for req in "${WM_REQ[@]}" \
             "$D/app20/cmake/blt2_app.cmake" "$CORE/CMakeLists.txt"; do
    if [ ! -f "$req" ]; then
      fail "--real-session cannot build yet: missing required input '$req' (real session requires Track A's session/ + wp2 inputs + melonDS-2.0)"
    fi
  done
  if grep -rnE '^[^/]*SetThreaded[[:space:]]*\(' "$D/app20/session" >/dev/null 2>&1; then
    fail "app20/session calls SetThreaded: the soft 3D renderer must stay unthreaded (ruling 30)"
  fi
else
  MODE_TAG="stub"
  echo "=== Building blt2 (STUB SESSION: -DBLT2_SESSION_STUB=ON -DBLT2_BUILD_APP=OFF, -j$JOBS) ==="
fi

for arch in arm64 x86_64; do
  B="$BR/build-app20-pkg-${MODE_TAG}${CH_SUFFIX}-${arch}"
  if [ "$REAL_SESSION" = 1 ]; then
    if ! cmake -S "$D/app20" -B "$B" \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_OSX_ARCHITECTURES="$arch" \
      -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
      -DSDL2_DIR="$SDL_DIR" \
      -DBLT2_CHANNEL="$CHANNEL" \
      -DBLT2_V3_SETUP="$V3_FLAG" \
      -DBLT2_SESSION_STUB=OFF \
      -DBLT2_BUILD_APP=ON \
      -DBLT2_BUILD_UI_HOST=OFF \
      -DBLT2_BUILD_TESTS=OFF \
      -DENABLE_JIT=ON \
      -DMELONDS_MACOS_X64_JIT=ON \
      -DBLT2_ENGINE_POLICY="$POLICY" \
      -DBLT2_WM_LAYER="$WM_LAYER" \
      -DCMAKE_C_FLAGS="$PATHMAP" -DCMAKE_CXX_FLAGS="$PATHMAP" -DCMAKE_PROJECT_blt2_app20_INCLUDE="$STRIP_HOOK" \
      -DBLT2_MELONDS_DIR="$CORE" >"$B.cmake.log" 2>&1; then
      echo "--- CMake configure log ($arch, --real-session) ---" >&2
      tail -40 "$B.cmake.log" >&2 || true
      fail "--real-session CMake configure failed for $arch (-DBLT2_SESSION_STUB=OFF -DBLT2_BUILD_APP=ON). See $B.cmake.log."
    fi
  else
    if ! cmake -S "$D/app20" -B "$B" \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_OSX_ARCHITECTURES="$arch" \
      -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
      -DSDL2_DIR="$SDL_DIR" \
      -DBLT2_CHANNEL="$CHANNEL" \
      -DBLT2_V3_SETUP="$V3_FLAG" \
      -DBLT2_SESSION_STUB=ON \
      -DBLT2_BUILD_APP=OFF \
      -DBLT2_BUILD_UI_HOST=OFF \
      -DCMAKE_C_FLAGS="$PATHMAP" -DCMAKE_CXX_FLAGS="$PATHMAP" -DCMAKE_PROJECT_blt2_app20_INCLUDE="$STRIP_HOOK" \
      -DBLT2_BUILD_TESTS=OFF >"$B.cmake.log" 2>&1; then
      echo "--- CMake configure log ($arch, stub session) ---" >&2
      tail -40 "$B.cmake.log" >&2 || true
      fail "stub-session CMake configure failed for $arch. See $B.cmake.log."
    fi
  fi

  if ! cmake --build "$B" -j"$JOBS" --target blt2 >"$B.build.log" 2>&1; then
    echo "--- Build log ($arch, mode=$MODE_TAG) ---" >&2
    grep -E "error:|Error " "$B.build.log" | sed -n 1,40p >&2 || tail -40 "$B.build.log" >&2 || true
    if [ "$REAL_SESSION" = 1 ]; then
      fail "--real-session build failed for $arch (-DBLT2_SESSION_STUB=OFF -DBLT2_BUILD_APP=ON). Ensure Track A's real session in app20/session/ and app20/cmake/blt2_app.cmake is complete. Full log: $B.build.log"
    else
      fail "stub-session build failed for $arch. Full log: $B.build.log"
    fi
  fi

  [ -f "$B/blt2" ] || fail "$B/blt2 was not produced"
  [ "$(lipo -archs "$B/blt2")" = "$arch" ] || fail "$B/blt2 architecture is $(lipo -archs "$B/blt2"), expected $arch"
  warns=$(grep -c -i ' warning:' "$B.build.log" || true)
  echo "  blt2 ($arch): built OK ($warns compiler warnings)"

  if [ "$REAL_SESSION" = 1 ]; then
    grep -q "^ENABLE_JIT:BOOL=ON" "$B/CMakeCache.txt" || fail "$arch: ENABLE_JIT is not ON"
    grep -q "^BLT2_CHANNEL:STRING=$CHANNEL" "$B/CMakeCache.txt" || fail "$arch: BLT2_CHANNEL is not $CHANNEL"
    grep -q "^BLT2_V3_SETUP:BOOL=$V3_FLAG" "$B/CMakeCache.txt" || fail "$arch: BLT2_V3_SETUP is not $V3_FLAG"
    grep -q "BLT2_ENGINE_POLICY_NAME \"$POLICY\"" "$B/identity/blt2_static_identity.h" || fail "$arch: policy is not $POLICY"
    grep -q 'BLT2_CORE_VERIFIED "yes' "$B/identity/blt2_static_identity.h" || fail "$arch: core not verified"
    nm "$B/blt2" > "$B.nm" 2>/dev/null || true
    n_jit=$(grep -c ARMJIT "$B.nm" || true)
    rm -f "$B.nm"
    [ "$n_jit" -gt 0 ] || fail "$arch: no ARMJIT symbols in real-session slice"
    echo "  blt2 ($arch): $n_jit ARMJIT symbols, core verified"
  fi
done

if [ "$REAL_SESSION" = 1 ]; then
  cmp "$BR/build-app20-pkg-real${CH_SUFFIX}-arm64/identity/blt2_static_identity.h" \
      "$BR/build-app20-pkg-real${CH_SUFFIX}-x86_64/identity/blt2_static_identity.h" \
    || fail "static identity header differs between arm64 and x86_64 slices"
fi

mkdir -p "$UNIV_DIR"
lipo -create -output "$UNIV_DIR/blt2" \
  "$BR/build-app20-pkg-${MODE_TAG}${CH_SUFFIX}-arm64/blt2" \
  "$BR/build-app20-pkg-${MODE_TAG}${CH_SUFFIX}-x86_64/blt2"
[ "$(lipo -archs "$UNIV_DIR/blt2" | tr ' ' '\n' | LC_ALL=C sort | tr '\n' ' ')" = "arm64 x86_64 " ] \
  || fail "universal blt2 does not have both arm64 and x86_64 slices"
echo "  blt2 (universal): $(lipo -archs "$UNIV_DIR/blt2") — sha256 $(shasum -a 256 "$UNIV_DIR/blt2" | cut -d' ' -f1)"

# ── 3. Build universal `blt2-server` (Rust, from net/blt2-net) ──────────────
if [ "$SKIP_RUST" = 0 ]; then
  echo "=== Building blt2-server (Rust universal: aarch64 + x86_64, -j$JOBS) ==="
  if [ ! -d "$CT/net" ] && [ -d "$D/build-wp3-cargo/net" ]; then
    mkdir -p "$CT"
    cp -cR "$D/build-wp3-cargo/net" "$CT/net"
  fi
  for t in aarch64-apple-darwin x86_64-apple-darwin; do
    (cd "$D/net/blt2-net" && CARGO_TARGET_DIR="$CT/net" RUSTFLAGS="$RUST_PATHMAP" cargo build --release --offline -j "$JOBS" --target "$t" --bin blt2-server)
  done
  mkdir -p "$CT/univ"
  lipo -create -output "$CT/univ/blt2-server" \
    "$CT/net/aarch64-apple-darwin/release/blt2-server" \
    "$CT/net/x86_64-apple-darwin/release/blt2-server"
fi
[ -f "$CT/univ/blt2-server" ] || fail "$CT/univ/blt2-server missing (run without --skip-rust)"
[ "$(lipo -archs "$CT/univ/blt2-server" | tr ' ' '\n' | LC_ALL=C sort | tr '\n' ' ')" = "arm64 x86_64 " ] \
  || fail "blt2-server is not universal"
echo "  blt2-server (universal): $(lipo -archs "$CT/univ/blt2-server") — sha256 $(shasum -a 256 "$CT/univ/blt2-server" | cut -d' ' -f1)"

# ── 4. Pre-check binaries for server addresses ──────────────────────────────
# shellcheck source=package_checks.sh
source "$D/app20/tools/macos/package_checks.sh"
for f in "$UNIV_DIR/blt2" "$CT/univ/blt2-server"; do
  no_generic_addr "$f"
  no_vps_addr "$f"
done

# ── 5. Assemble clean staging bundle (allowlist only) ───────────────────────
echo "=== Assembling staging bundle ==="
rm -rf "${STAGE:?}"
mkdir -p "$SAPP/Contents/MacOS" \
         "$SAPP/Contents/Frameworks" \
         "$SAPP/Contents/Resources/assets/fonts"
[ "$V3" = 1 ] || mkdir -p "$SAPP/Contents/Resources/rom"

sed -e "s/@VERSION@/$VER/g" -e "s/@APP_NAME@/$APP_NAME/g" -e "s/@BUNDLE_ID@/$BUNDLE_ID/g" "$PLIST_IN" > "$SAPP/Contents/Info.plist"
if [ "$V3" = 0 ]; then   # [v3 app polish, VI-6] a 2.x build has no voice chat (BLT2_VOICE=auto): no microphone usage string, as in 2.2
  plutil -remove NSMicrophoneUsageDescription "$SAPP/Contents/Info.plist"
fi
plutil -lint "$SAPP/Contents/Info.plist" >/dev/null
grep -q '@[A-Z_]*@' "$SAPP/Contents/Info.plist" && fail "Info.plist still has a placeholder"
[ "$(plutil -extract CFBundleIdentifier raw "$SAPP/Contents/Info.plist")" = "$BUNDLE_ID" ] \
  || fail "bundle id is not $BUNDLE_ID"
[ "$(plutil -extract CFBundleName raw "$SAPP/Contents/Info.plist")" = "$APP_NAME" ] \
  || fail "bundle name is not $APP_NAME"
[ "$(plutil -extract CFBundleShortVersionString raw "$SAPP/Contents/Info.plist")" = "$VER" ] \
  && [ "$(plutil -extract CFBundleVersion raw "$SAPP/Contents/Info.plist")" = "$VER" ] || fail "bundle version is not $VER"
[ "$(plutil -extract CFBundleIconFile raw "$SAPP/Contents/Info.plist")" = "AppIcon" ] || fail "CFBundleIconFile is not AppIcon"
if [ "$CHANNEL" = test ]; then   # the TEST app must sit next to the installed live app: another bundle id
  for a in "${LIVE_APPS[@]}"; do
    if [ -f "$a/Contents/Info.plist" ]; then
      [ "$(plutil -extract CFBundleIdentifier raw "$a/Contents/Info.plist")" != "$BUNDLE_ID" ] \
        || fail "bundle id equals the live app's ($a)"
    fi
  done
fi

cp "$UNIV_DIR/blt2" "$SAPP/Contents/MacOS/blt2"
cp "$CT/univ/blt2-server" "$SAPP/Contents/MacOS/blt2-server"
cp "$SDL" "$SAPP/Contents/Frameworks/libSDL2-2.0.0.dylib"
cp "$ICON" "$SAPP/Contents/Resources/AppIcon.icns"
[ "$V3" = 1 ] || cp "$ROM" "$SAPP/Contents/Resources/rom/$ROM_NAME"
cp "$ASSETS_DIR/background.png" "$SAPP/Contents/Resources/assets/background.png"
for ttf in Baloo2-ExtraBold.ttf LuckiestGuy-Regular.ttf Nunito-Black.ttf Nunito-Bold.ttf; do
  cp "$ASSETS_DIR/fonts/$ttf" "$SAPP/Contents/Resources/assets/fonts/$ttf"
done

if [ "$V3" = 1 ]; then   # [3.7 V-LISANS]
  LIC_STRICT=(); [ "$CHANNEL" = live ] && LIC_STRICT=(--strict)
  python3 -I "$D/tools/licences/licences.py" stage mac "$SAPP/Contents/Resources/LICENSES" --name "$APP_NAME" --version "$VER" \
    ${LIC_STRICT[@]+"${LIC_STRICT[@]}"} || fail "the licence folder could not be made"
fi

# Point blt2 and libSDL2-2.0.0.dylib at Contents/Frameworks/libSDL2-2.0.0.dylib
install_name_tool -id "@executable_path/../Frameworks/libSDL2-2.0.0.dylib" \
  "$SAPP/Contents/Frameworks/libSDL2-2.0.0.dylib"
install_name_tool -change "@executable_path/libSDL2-2.0.0.dylib" \
  "@executable_path/../Frameworks/libSDL2-2.0.0.dylib" \
  "$SAPP/Contents/MacOS/blt2"

chmod 755 "$SAPP/Contents/MacOS/blt2" "$SAPP/Contents/MacOS/blt2-server" \
          "$SAPP/Contents/Frameworks/libSDL2-2.0.0.dylib"
chmod 644 "$SAPP/Contents/Info.plist" \
          "$SAPP/Contents/Resources/AppIcon.icns" \
          "$SAPP/Contents/Resources/assets/background.png" \
          "$SAPP/Contents/Resources/assets/fonts/"*.ttf
[ "$V3" = 1 ] || chmod 644 "$SAPP/Contents/Resources/rom/$ROM_NAME"
xattr -cr "$SAPP"

check_bundle "$SAPP" unsigned scan

# ── 6. Ad-hoc codesign (inner Mach-Os first, including SDL2 W4-1 re-sign, then --deep bundle) ──
echo "=== Signing bundle (ad-hoc) ==="
for f in "${MACHOS[@]}"; do
  codesign --force -s - "$SAPP/$f"
done
codesign --force --deep -s - "$SAPP"
codesign --verify --deep --strict --verbose=1 "$SAPP"
check_bundle "$SAPP" signed

# ── 7. Verify arm64 slice identity when built with --real-session ───────────
if [ "$REAL_SESSION" = 1 ]; then
  BIN="$SAPP/Contents/MacOS/blt2"
  TMP_CFG="$UNIV_DIR/id_check_cfg"
  rm -rf "${TMP_CFG:?}"
  mkdir -p "$TMP_CFG"
  ID_I=$(BLT2_CONFIG_DIR="$TMP_CFG" arch -arm64 "$BIN" --print-identity --engine interp) \
    || fail "blt2 --print-identity --engine interp failed"
  ID_J=$(BLT2_CONFIG_DIR="$TMP_CFG" arch -arm64 "$BIN" --print-identity --engine jit) \
    || fail "blt2 --print-identity --engine jit failed"
  rm -rf "${TMP_CFG:?}"
  grep -qx "bios9=$FREEBIOS9" <<< "$ID_I" || fail "blt2 BIOS9 is not FreeBIOS"
  grep -qx "bios7=$FREEBIOS7" <<< "$ID_I" || fail "blt2 BIOS7 is not FreeBIOS"
  grep -qx "policy=$POLICY" <<< "$ID_I" || fail "blt2 policy is not $POLICY"
  if [ "$WM_LAYER" = clean ]; then   # [CLEAN-TAK-1] the clean layers' identity line; an old build has none
    grep -qx "wm=clean" <<< "$ID_I" || fail "blt2 was asked for the clean WM layers but its identity has no wm=clean"
  else
    grep -q "^wm=" <<< "$ID_I" && fail "blt2 was asked for the old WM layers but its identity has a wm= line"
  fi
  if [ "$POLICY" = strict ]; then
    grep -qx "engine=jit-a64" <<< "$ID_J" || fail "arm64 JIT identity missing"
  else
    grep -qx "engine=class:lockstep-1" <<< "$ID_I" || fail "interpreter is not in lockstep-1"
    grep -qx "engine=class:lockstep-1" <<< "$ID_J" || fail "A64 JIT is not in lockstep-1"
    [ "$(echo "$ID_I" | sed -n 's/^identity=//p')" = "$(echo "$ID_J" | sed -n 's/^identity=//p')" ] \
      || fail "lockstep: interpreter and A64 JIT identities differ"
  fi
  echo "  room identity (interp): $(echo "$ID_I" | sed -n 's/^identity=//p')"
  echo "  single identity (JIT):  $(echo "$ID_J" | sed -n 's/^identity=//p')"
  check_bundle "$SAPP" signed
fi

# ── 8. Publish to dist-test-u3/ ─────────────────────────────────────────────
rm -rf "${APP:?}"
mv "$SAPP" "$APP"
rmdir "$STAGE"
codesign --verify --deep --strict "$APP" && echo "codesign verify OK"
check_bundle "$APP" signed scan
echo "package_checks: OK (allowlist, fonts, no forbidden files, no server addr, universal slices, codesign)"

if [ "$ZIP" = 1 ]; then
  ZIPF="$OUT/$ZIP_NAME"
  SUMF="$OUT/SHA256SUMS.txt"
  rm -f "${ZIPF:?}" "${SUMF:?}"
  (cd "$OUT" && ditto -c -k --norsrc --noextattr --noacl --keepParent "$NAME" "$ZIPF")
  unzip -l "$ZIPF" | grep -v '/Contents/Resources/LICENSES/' | grep -i -E '\.sav|launcher_settings|input_config|performance-|licen|readme|/bios/|\.bin$' \
    && fail "zip holds a forbidden file"
  unzip -Z1 "$ZIPF" | grep -E '(^|/)__MACOSX/|(^|/)\._|\.DS_Store' \
    && fail "zip holds __MACOSX/._* or .DS_Store entries"
  zfiles=$(unzip -Z1 "$ZIPF" | grep -v '/$' | sed "s|^$NAME/||" | LC_ALL=C sort)
  [ "$zfiles" = "$(printf '%s\n%s' "$ALLOWED" "Contents/_CodeSignature/CodeResources" | LC_ALL=C sort)" ] \
    || fail "zip files differ from the allowlist"
  (
    cd "$OUT"
    shasum -a 256 "$ZIP_NAME" \
      "$NAME/Contents/MacOS/blt2" \
      "$NAME/Contents/MacOS/blt2-server" \
      "$NAME/Contents/Frameworks/libSDL2-2.0.0.dylib" \
      "$NAME/Contents/Info.plist" \
      "$NAME/Contents/Resources/AppIcon.icns" \
      "$NAME/Contents/Resources/assets/background.png" \
      "$NAME/Contents/Resources/assets/fonts/Baloo2-ExtraBold.ttf" \
      "$NAME/Contents/Resources/assets/fonts/LuckiestGuy-Regular.ttf" \
      "$NAME/Contents/Resources/assets/fonts/Nunito-Black.ttf" \
      "$NAME/Contents/Resources/assets/fonts/Nunito-Bold.ttf" \
      $([ "$V3" = 1 ] || printf '%q' "$NAME/Contents/Resources/rom/$ROM_NAME") \
      "$NAME/Contents/_CodeSignature/CodeResources" > "$SUMF"
  )
  if [ "$V3" = 1 ]; then   # [v3 r-host] the install text next to the zip (Turkish, then English), names filled in
    NOTE="$OUT/KURULUM-INSTALL.txt"
    sed -e "s|@NAME@|$APP_NAME|g" -e "s|@ZIP@|$ZIP_NAME|g" -e "s|@APP@|$NAME|g" -e "s|@VERSION@|$VER|g" "$NOTE_SRC" > "$NOTE"
    grep -q '@[A-Z]*@' "$NOTE" && fail "KURULUM-INSTALL.txt has an unfilled placeholder"
    (cd "$OUT" && shasum -a 256 KURULUM-INSTALL.txt "$NAME/Contents/Resources/LICENSES/"*.txt >> "$SUMF")
    echo "install text: $NOTE"
  fi
  echo "zip: $ZIPF ($(du -h "$ZIPF" | cut -f1))"
  echo "sha256sums: $SUMF"
fi

# ── 9. [v3 pkg] the v3 content audit (docs/V3_PKG.md): the bundle and the zip ─────────────────────────────
if [ "$V3" = 1 ]; then
  AUD_REPORT=${BLT2_V3_AUDIT_REPORT:-"$OUT/v3_audit.txt"}
  AUD_IN=("$APP")
  [ "$ZIP" = 1 ] && AUD_IN+=("$ZIPF" "$OUT/KURULUM-INSTALL.txt")
  echo "=== v3 content audit (tools/pkg/v3_audit.py) ==="
  . "$D/tools/pkg/audit_addr.sh"
  audit_addr_args "$D" build_app   # the public source has no server address to look for
  if ! python3 -I "$D/tools/pkg/v3_audit.py" ${AUD_ADDR[@]+"${AUD_ADDR[@]}"} --expect-brand "$APP_NAME" --expect-exact "${AUD_IN[@]}" > "$AUD_REPORT" 2>&1; then
    grep -E '^(FAIL|v3_audit)' "$AUD_REPORT" >&2 || tail -20 "$AUD_REPORT" >&2
    fail "v3 content audit failed (report: $AUD_REPORT)"
  fi
  tail -1 "$AUD_REPORT"
fi

echo "U3 app, channel $CHANNEL$([ "$V3" = 1 ] && echo " (v3, Octoblast)") ($MODE_TAG session): $APP ($(du -sh "$APP" | cut -f1)), bundle id $BUNDLE_ID, version $VER"
for f in "${MACHOS[@]}"; do
  echo "  $f: $(lipo -archs "$APP/$f")"
done
