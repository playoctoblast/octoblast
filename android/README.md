# android/ -- the Octoblast Android app (AND-2 skeleton)

Report: `docs/v35/AND-2.md`. Native part: `CMakeLists.txt` (NDK, arm64-v8a, API 26+, 16 KB page size). Gradle project:
`settings.gradle`, `build.gradle`, `app/` (AGP 9.2.1, Gradle 9.4.1, JDK 17, compileSdk 37, targetSdk 36). `bench/` is the
AND-1 speed bench (a separate, headless build).

Identities (flavors): `octoTest` = "Octoblast TEST", `com.octoblast.app.test`, `BLT2_CHANNEL=test` (lobby port 26790);
`octoLive` = "Octoblast", `com.octoblast.app`, `BLT2_CHANNEL=live` (26700). Private data folders are separate by package id.

Inputs that are not in git: the approved SDL2 2.32.10 source archive (sha256 `5f5993c5...a5165`, checked by
`tools/prepare_sdl.sh` / the Gradle task `prepareSdl` and by `cmake/octoblast_checks.cmake`) and the melonDS core
(`tools/repo/fetch_core.sh`). The build checks `wp2/NET_SRC_SHA256.txt`.

Gradle build (offline only: `--offline`; nothing is downloaded; JDK 17 and the SDK are passed explicitly, `ANDROID_HOME` is not set
globally; AGP 9.2.1 is applied with `buildscript { classpath }` because the offline cache has the plugin jar but not the
plugin-marker artifact of the `plugins {}` block):

    export JAVA_HOME=$(/usr/libexec/java_home -v 17)
    export ANDROID_HOME=$HOME/Library/Android/sdk
    GR=$(ls -d ~/.gradle/wrapper/dists/gradle-9.4.1-bin/*/gradle-9.4.1/bin/gradle)
    cd android
    nice -n 10 $GR --offline --no-daemon -Psdl.tarball=<SDL2-2.32.10.tar.gz> \
        -Pblt2.keystore=<key> -Pblt2.keystorePassword=... -Pblt2.keyAlias=... -Pblt2.keyPassword=... \
        assembleOctoTestDebug        # also assembleOctoLiveDebug, assembleOctoTestRelease, assembleOctoLiveRelease

(`local.properties` with `sdk.dir=` is local only and ignored by git.) The ninja jobs are capped at 8 by a job pool in
`CMakeLists.txt`. Without Gradle: `tools/build_nogradle.sh OUT test|live` with `OCTOBLAST_SDL_TARBALL` set (NDK CMake + javac +
d8 + aapt2 + zipalign + apksigner; same native build, same SDL Java classes).

## AND-3: the real app (docs/v35/AND-3.md)

`libmain.so` is app20's real app: `android/CMakeLists.txt` adds `app20/` as a subdirectory with the real session
(`BLT2_BUILD_APP=ON`, `BLT2_SESSION_STUB=OFF`, soft renderer, lockstep policy, voice off until AND-10) and links
`host/desktop/main_desktop.cpp` (renamed `blt2_desktop_main`) behind `src/android_main.cpp`. Extra local input for the native build:
the melonDS core tree `melonDS-2.0/` (`tools/repo/fetch_core.sh`), as for the desktop real app. The room identity is app20's
static identity, the same number as a desktop build of the same commit.

The app's files folder (`/data/user/0/<package>/files`) is its base and data folder: settings, saves, replays, `octoblast.log`
(the last start's stdout/stderr; also in logcat, tag `octoblast`). TEST channel only: `files/octoblast_test_env.txt` (KEY=VALUE,
`BLT2_*` / `NDS_*` / `SDL_*` names) is read into the environment at start, so the desktop automation works on the phone
(`BLT2_APP_DEBUG_PORT` + `adb forward`, ...). Debuggable builds also take `am start ... --es octoblast_test npe|stack` (Java
exceptions from fault signals while the JIT runs) and `--ez octoblast_show_when_locked true` (the activity over a locked phone).

Launcher icon: `tools/make_icon.sh` (sips, Mac) writes the adaptive icon (`app/src/main/res/mipmap-anydpi-v26/ic_launcher.xml`,
`mipmap-*/ic_launcher_foreground.png`) and the plain `mipmap-*/ic_launcher.png` from `app20/assets/icon/octoblast_icon_source_1024.png`. Phone gate: `tools/and3_phone_gate.py` (docstring).

## AND-7: files, saves, display rate (docs/v35/AND-7.md)

Kurulum's "Dosya seç" opens the system document picker (`OctoblastActivity.pickSetupFiles`, ACTION_OPEN_DOCUMENT, several files, no
storage permission). `SetupFiles.java` copies the chosen files into `files/setup/`; `src/android_file_dialog.cpp` hands the copies
to the shared Kurulum code as dropped files (`SDL_DROPFILE`), which checks them with app/setup.cpp (no second verifier). Saves,
settings and replays stay in `files/` (`saves/`, `launcher_settings.json`, `replays/`). The app asks for a 60 Hz-compatible display rate
(`Surface.setFrameRate(60, DEFAULT)`). TEST builds: `am start ... --es octoblast_test_pick a,b,c` feeds files of
`files/test_pick_src/` (served by `TestPickProvider` as content:// URIs) through the same copy code without the picker;
`--es octoblast_fps none|surface60|mode60|mode120` changes the rate request. Phone gate: `tools/and7_phone_gate.py` (docstring).
