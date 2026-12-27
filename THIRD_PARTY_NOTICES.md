# Third-party notices

Copyright (C) 2026 Octoblast contributors. Octoblast's own code is licensed under the GNU General Public License,
version 3 only (GPL-3.0-only, `LICENSE`); the server in `net/blt2-net` (the program `blt2-server`) is licensed under
the GNU Affero General Public License, version 3 only (AGPL-3.0-only, `net/blt2-net/LICENSE`, `LICENSES/AGPL-3.0.txt`).

This file lists the third-party code that the source tree contains, that the build fetches and that the release
packages contain. It is generated from `tools/licences/components.json` (`tools/licences/licences.py generate`), the
same list that makes the app's About screen and the `LICENSES` folder inside every package; the build stops when a
linked library has no entry. The melonDS core and the patches to it are GPL-3.0-or-later, which allows their use in
the GPL-3.0-only whole.

## 1. Components

| Component | Licence | Copyright | Used for | In | Full text |
|---|---|---|---|---|---|
| [melonDS (commit 906e9eb + patches)](https://github.com/melonDS-emu/melonDS) | GPL-3.0-or-later | 2016-2026 melonDS team, 2020 PoroCYon | the emulator core that runs the game | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/melonds.txt`, `LICENSES/GPL-3.0.txt` |
| [libntr (headers, commit 1555d91)](https://github.com/cybervisi0n/libntr) | MIT | 2026 cybervisi0n | layout of the sound driver's tables (Music / Effects volume) | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/libntr.txt` |
| [FreeBIOS (in melonDS)](https://github.com/melonDS-emu/melonDS) | BSD-2-Clause | 2013 Gilead Kutnick | the BIOS inside the app | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/freebios.txt` |
| [Teakra (in melonDS)](https://github.com/wwylele/teakra) | MIT | 2018 Weiyi Wang | melonDS's sound processor (DSP) part | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/teakra.txt` |
| [FatFs R0.14b](http://elm-chan.org/fsw/ff/) | FatFs licence (BSD-1-Clause style) | 2021 ChaN | in melonDS | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/fatfs.txt` |
| [blip_buf (in melonDS)](https://github.com/melonDS-emu/melonDS) | LGPL-2.1-or-later | 2003-2009 Shay Green | in melonDS (sound) | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/blip_buf.txt`, `LICENSES/LGPL-2.1.txt` |
| [Dolphin code emitters (in melonDS)](https://github.com/dolphin-emu/dolphin) | GPL-2.0-or-later | 2008-2017 Dolphin Emulator Project | in melonDS (JIT) | macOS, Windows, Switch, PS4, Android | `LICENSES/third-party/dolphin.txt`, `LICENSES/GPL-3.0.txt` |
| [xxHash (in melonDS)](https://github.com/Cyan4973/xxHash) | BSD-2-Clause | 2012-2023 Yann Collet | in melonDS | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/xxhash.txt` |
| [tiny-AES-c (in melonDS)](https://github.com/kokke/tiny-AES-c) | Unlicense (public domain) | none | in melonDS | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/tiny-aes-c.txt` |
| [SHA-1 in C (in melonDS)](https://github.com/melonDS-emu/melonDS) | public domain | Steve Reid | in melonDS | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/sha1-reid.txt` |
| [ndsrecomp (parts, commit 3a57236)](https://github.com/RetroPortingToolKit/ndsrecomp) | MIT; GPL-3.0-or-later (runner/src/frontend.cpp) | 2026 Matthew Stanley | parts of the session code (save files, sound queue and window, the core's platform calls, SHA-1) | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/ndsrecomp.txt`, `LICENSES/third-party/ndsrecomp-MIT.txt`, `LICENSES/GPL-3.0.txt` |
| [Dear ImGui 1.92.9b](https://github.com/ocornut/imgui) | MIT | 2014-2026 Omar Cornut | the menus | macOS, Windows, Switch, PS4, Android, iOS | `app20/third_party/imgui/LICENSE.txt`, `LICENSES/third-party/imgui-parts.txt` |
| [stb_image 2.30](https://github.com/nothings/stb) | MIT or public domain | 2017 Sean Barrett | pictures of the menus | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/stb_image.txt` |
| [Zstandard 1.5.7](https://github.com/facebook/zstd) | BSD-3-Clause | Meta Platforms, Inc. and affiliates | replays | macOS, Windows, Switch, PS4, Android, iOS | `app20/third_party/zstd/LICENSE` |
| [Monocypher 4.0.2](https://monocypher.org) | BSD-2-Clause or CC0-1.0 | 2017-2023 Loup Vaillant, 2017-2019 Michael Savage, 2017-2023 Fabio Scotoni | encryption | macOS, Windows, Switch, PS4, Android, iOS | `app20/third_party/monocypher/LICENCE.md` |
| [libopus 1.6.1](https://opus-codec.org) | BSD-3-Clause | 2001-2023 Xiph.Org, Skype Limited, Octasic, Jean-Marc Valin and others | voice chat | macOS, Windows, Switch, PS4, Android, iOS | `app20/third_party/opus/COPYING` |
| [SpeexDSP 1.2.1](https://www.speex.org) | BSD-3-Clause | 2002-2008 Xiph.org Foundation, Jean-Marc Valin and others | voice chat | macOS, Windows, Switch, PS4, Android, iOS | `app20/third_party/speexdsp/COPYING` |
| [xBRZ](https://sourceforge.net/projects/xbrz/) | GPL-3.0 | Zenju | display filter (ported to the graphics card) | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/xbrz.txt`, `LICENSES/GPL-3.0.txt` |
| [hqx](https://github.com/grom358/hqx) | LGPL-2.1-or-later | 2003 Maxim Stepin, 2010 Cameron Zemek, 2011 Francois Gannaz | display filter (ported to the graphics card) | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/third-party/hqx.txt`, `LICENSES/LGPL-2.1.txt` |
| [glad 0.1.36](https://github.com/Dav1dde/glad) | public domain / WTFPL / CC0-1.0; khrplatform.h: MIT style | 2008-2018 The Khronos Group Inc. (khrplatform.h) | OpenGL loader | Switch | `LICENSES/third-party/glad.txt` |
| [SDL 2 2.32.10](https://libsdl.org) | zlib | 1997-2025 Sam Lantinga | window, sound, controllers | macOS, Windows, Android, iOS | `LICENSES/third-party/sdl2.txt`, `LICENSES/third-party/sdl2-parts.txt` |
| [SDL 2 (Switch port) 2.28.5-4](https://libsdl.org) | zlib | 1997-2023 Sam Lantinga | window, sound, controllers | Switch | `LICENSES/third-party/sdl2-switch.txt`, `LICENSES/third-party/sdl2-parts.txt` |
| [SDL 2 (PS4 port) 2.0.18, PacBrew bf797a5](https://github.com/PacBrew/SDL) | zlib | 1997-2021 Sam Lantinga | window, sound, controllers | PS4 | `LICENSES/third-party/sdl2-ps4.txt`, `LICENSES/third-party/sdl2-parts.txt` |
| [Mesa 20.1.0-5](https://mesa3d.org) | MIT | 1999-2006 Brian Paul, 2008-2009 VMware, Inc. and others | graphics driver | Switch | `LICENSES/third-party/mesa.txt` |
| [libdrm_nouveau 1.0.1-2](https://github.com/devkitPro/libdrm_nouveau) | MIT | 2005 Stephane Marchesin and others | graphics driver | Switch | `LICENSES/third-party/libdrm_nouveau.txt` |
| [libnx 4.12.0](https://github.com/switchbrew/libnx) | ISC; BSD (network headers) | 2017 libnx Authors | the console's system library | Switch | `LICENSES/third-party/libnx.txt` |
| [newlib 4.6.0](https://sourceware.org/newlib/) | BSD style, several | Red Hat, Incorporated; The Regents of the University of California and others | C library | Switch | `LICENSES/third-party/newlib.txt` |
| [GCC runtime libraries 16](https://gcc.gnu.org) | GPL-3.0-or-later WITH GCC-exception-3.1 | Free Software Foundation, Inc. | C++ library | Switch, Windows | `LICENSES/third-party/GCC-exception-3.1.txt`, `LICENSES/GPL-3.0.txt` |
| [MinGW-w64 runtime and winpthreads 14.0.0.r426.g4564ee4b5](https://www.mingw-w64.org) | ZPL-2.1; MIT and BSD-3-Clause (winpthreads); parts BSD style or public domain | 2009-2013 mingw-w64 project; 2010 Lockless Inc. and others | C runtime and threads | Windows | `LICENSES/third-party/mingw-w64.txt` |
| [musl (OpenOrbis port)](https://github.com/OpenOrbis/musl) | MIT | 2005-2020 Rich Felker, et al. | C library | PS4 | `LICENSES/third-party/musl.txt` |
| [musl](https://musl.libc.org) | MIT | 2005-2020 Rich Felker, et al. | C library of the server program | server | `LICENSES/third-party/musl.txt` |
| [LLVM libc++, libc++abi, libunwind, compiler-rt](https://llvm.org) | Apache-2.0 WITH LLVM-exception | the LLVM Project | C++ library, stack unwinder | PS4, Android, server | `LICENSES/third-party/llvm.txt` |
| [OpenOrbis PS4 toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain) | GPL-3.0 | the OpenOrbis contributors | start-up code, link stubs, the two small modules of sce_module/ | PS4 | `LICENSES/GPL-3.0.txt` |
| [Rust standard library and crates](https://crates.io) | MIT, Apache-2.0, BSD-3-Clause, Unicode-3.0, Unlicense | The Rust Project Developers and the authors of each crate | the server program | macOS, Windows, server | `LICENSES/rust-crates.txt` |
| [Baloo 2 (font) 1.640](https://github.com/EkType/Baloo2) | OFL-1.1 | 2019 Ek Type | assets/fonts | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/fonts/Baloo2-OFL-1.1.txt` |
| [Nunito (font)](https://github.com/googlefonts/nunito) | OFL-1.1 | The Nunito Project Authors | assets/fonts | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/fonts/Nunito-OFL-1.1.txt` |
| [Luckiest Guy (font)](https://github.com/google/fonts) | Apache-2.0 | Astigmatic | assets/fonts | macOS, Windows, Switch, PS4, Android, iOS | `LICENSES/fonts/LuckiestGuy-Apache-2.0.txt` |

"in melonDS" is the copy inside the core that `tools/repo/fetch_core.sh` clones (https://github.com/melonDS-emu/melonDS at
commit `906e9ebb27da8c6a715cd7abab4abfe8a8d29427`, then `wp2/patches/`).

## 2. ndsrecomp

Octoblast grew out of a build on ndsrecomp by Matthew Stanley. Parts of these files still come from it, changed for
Octoblast between October and December 2026:

From ndsrecomp's MIT-licensed folders (recompiler/support, recompiler/armv4t, runner/src, oracle/shim):
```
  wp2/net_src/sha1.cpp, sha1.h                    recompiler/support/sha1.*
  app20/session/save_file.cpp                     runner/src/battery_save.cpp
  app20/session/switch/save_file_switch.cpp       runner/src/battery_save.cpp
  app20/session/adapter.cpp                       runner/src/bus.cpp; runner/src/hle_vector_math.h (the return from a
                                                  replaced routine, e6_h1_finish)
  app20/session/emu_session.cpp                   runner/src/main.cpp (the check of a MAC address, parse_mac)
  app20/session/platform_runner.cpp               oracle/shim/platform_oracle.cpp
  wp2/shim/io.h, state.h, savestate.h             runner/src/ (the same names)
  wp2/shim/runtime_arm.h                          recompiler/armv4t/runtime_arm.h
```

From ndsrecomp's runner/src/frontend.cpp, which is GPL-3.0-or-later (a work based on melonDS):
```
  app20/session/sdl_io.cpp, sdl_io.h, app20/session/switch/sdl_io_switch.cpp and other parts of app20/session/emu_session.cpp
```

No file of ndsrecomp's other folders (PolyForm Noncommercial licence) is used.

## 3. Other parts of this tree

| Part | Where | Licence |
|---|---|---|
| Patches to the melonDS core | `wp2/patches/`, `wp2/patches-gl/`, `switch20/patches/`, `ps4/patches/*.patch` | GPL-3.0-or-later (as the core) |
| Patch scripts and a driver for SDL 2 (PS4 build) | `ps4/patches/sdl_*`, `ps4/probes/present/sdl_present_patch.py` | ours (GPL-3.0-only); they modify SDL 2, which is zlib |
| Shader programs of the PS4 build | `ps4/sdl_shaders/gen/`, `ps4/probes/gpufilter/gen/` | compiled from this tree's own shaders (the xBRZ and hqx filters as above) and SDL 2's, with the open-source compilers glslc and opengnm-psbc |
| Background picture | `app20/assets/background.png` | made with Google's Gemini |
| App icon | `app20/assets/icon/` and the Android launcher icons | made with OpenAI's ChatGPT |

## 4. The server's Rust crates

`blt2-server` links the Rust standard library and the crates of `net/blt2-net/Cargo.lock`. `LICENSES/rust-crates.txt`
lists them and reproduces every licence file they ship (`tools/licences/licences.py crates write`, offline).
