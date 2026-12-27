# app20/host/macos -- macOS bundle metadata for the U3 single-program TEST app (track D)

`Info.plist.in` is the template used by `app20/tools/macos/build_app.sh` to assemble
`dist-test-u3/Bomberman Land Touch! 2 TEST.app`:

- **Main executable (`CFBundleExecutable`):** `blt2` (`Contents/MacOS/blt2`, universal `arm64 + x86_64`)
- **LAN server child:** `Contents/MacOS/blt2-server` (universal `arm64 + x86_64`)
- **Frameworks:** `Contents/Frameworks/libSDL2-2.0.0.dylib` (universal SDL2 2.32.10, install name
  `@executable_path/../Frameworks/libSDL2-2.0.0.dylib`, re-signed ad hoc)
- **Resources:**
  - `Contents/Resources/AppIcon.icns` (from `wp3/assets/AppIcon-TEST.icns`)
  - `Contents/Resources/rom/Bomberman Land Touch! 2 (Europe) (En,Fr,De,Es,It).nds`
  - `Contents/Resources/assets/background.png`
  - `Contents/Resources/assets/fonts/{Baloo2-ExtraBold,LuckiestGuy-Regular,Nunito-Black,Nunito-Bold}.ttf`
- **Identity / storage:** bundle id `com.bomberman.lt2.test` (live channel `com.bomberman.lt2.launcher`), version `2.2.0`, `LSMinimumSystemVersion` `11.0`,
  data folder `~/Library/Application Support/Bomberman Land Touch 2 TEST/`, default port `26790`.

**v3 (Octoblast 3.7, `build_app.sh --v3`; docs/V3_POLISH_1.md, docs/V3_R_HOST.md):** `Octoblast.app` (live,
`com.octoblast.app`) / `Octoblast TEST.app` (`com.octoblast.test`), version `3.7` (`CFBundleShortVersionString` and
`CFBundleVersion`, PLAN 8.1 ruling 78), no ROM, `Contents/Resources/AppIcon.icns` from `app20/assets/icon/octoblast.icns`
(the owner's 3.0 icon, ruling 80; `tools/pkg/make_icons.sh`), data folder `~/Library/Application Support/Octoblast[ TEST]/`,
and `KURULUM-INSTALL.txt` (`tools/pkg/mac_kurulum_v3.txt`) next to the zip.
