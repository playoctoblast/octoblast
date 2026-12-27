# assets/ (owner: track B)

* `background.png` -- made with Google's Gemini (the project's owner, 17 Dec 2026; the original file carries Google's signed C2PA
  record), copied from `launcher/assets/background.png`, 2000x1250. Not ROM art, not hand-made.
* `fonts/` -- Baloo 2 ExtraBold, Nunito Bold/Black (SIL OFL) and Luckiest Guy (Apache-2.0), pinned tags, to be added
  by track B (PLAN 8.1 ruling 37). `tools/repo/check_clean.sh` and `.gitignore` already allow `assets/fonts/*.ttf`.
* `shadow9.png` -- the 9-slice soft shadow (also allowed).
The Switch gets the same folder as romfs. The licence texts are on the Hakkında screen and in every package's `LICENSES` folder;
both come from `tools/licences/components.json` (3.7 V-LISANS).
* `icon/` -- the Octoblast icon (PLAN 8.1 rulings 80, 383, 384): `octoblast_icon_source_1024.png`,
  an octopus whose body is a bomb, chosen on 17 Dec 2026 (3.7 V-IKON; it replaced the 3.0 to 3.6 icon), was made with OpenAI's
  ChatGPT (the project's owner, 17 Dec 2026): not hand-made. No game art. Committed without its Exif chunk (same pixels).
  `octoblast.icns` (Mac), `octoblast.ico` (Windows, `cmake/windows/blt2.rc`) and `octoblast_switch_256.jpg` (Switch NRO,
  `host/switch/CMakeLists.txt`, and the HOME menu forwarder) are made from it by `tools/pkg/make_icons.sh` (close-up crop for
  <= 32 px, the whole picture for >= 48 px; the Mac's on a plate with round corners), the Android launcher icon by
  `android/tools/make_icon.sh`, the iPhone / iPad icon (`ios/app/Assets.xcassets`) by `tools/pkg/make_icons.sh` too, the PS4's `icon0.png` by `ps4/tools/make_app_pkg.sh`. Not part of the Switch romfs; the network
  identity does not hash `assets/` (option R).
