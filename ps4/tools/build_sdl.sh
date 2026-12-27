#!/usr/bin/env bash
# build_sdl.sh <toolchains-dir> <build-dir> <prefix>: PacBrew SDL 2.0.18 (commit bf797a5, with the ps4 video/audio/joystick
# drivers) built from the unpacked source zip for the PS4, static, into <prefix>/{include/SDL2,lib/libSDL2.a,lib/libSDL2main.a}.
# Offline. The only workaround is CCC_OVERRIDE_OPTIONS: the SDL CMake adds -Werror=declaration-after-statement, which
# clang 23 reports for the C99 code in src/joystick/ps4/SDL_sysjoystick.c; the option below turns that one error back
# into a warning without editing the source.
# PS4-8: the copy also gets the Piglet configuration "sample-1080" (ps4/probes/present/sdl_present_patch.py, the 1080p surface
# PS4-5 measured on the console) and the audio driver patch ps4/patches/sdl_ps4audio_patch.py; and the build maps its own
# folders out of every __FILE__ string (-ffile-prefix-map, through CCC_OVERRIDE_OPTIONS so the toolchain's flags stay as they
# are): the eboot then carries no path of this Mac (the PS4-6 review found one SDL_assert path with the user name).
# 3.7 Y-SDLGOLGE: the copy also gets our own shader binaries (ps4/patches/sdl_ps4_shaders_patch.py from ps4/sdl_shaders/gen) in
# place of PacBrew's precompiled ones, and the installed libSDL2.a is checked to carry none of PacBrew's (check_sdl_shaders.py).
set -euo pipefail
TC="${1:?toolchains dir}"; B="${2:?build dir}"; PFX="${3:?prefix}"
export PS4_SDK="${TC}/ps4-sdk" OPENORBIS="${TC}/ps4-sdk" OO_PS4_TOOLCHAIN="${TC}/ps4-sdk"
SRC0=$(ls -d "${TC}"/pacbrew-src/SDL-* | head -1)
# PS4-1b: build from a patched COPY (Piglet config variants, ps4/patches/sdl_piglet_config.py); PS4_SDL_UNPATCHED=1 builds the original
if [ "${PS4_SDL_UNPATCHED:-0}" = 1 ]; then SRC="${SRC0}"; else
  SRC="${B}-src"; rm -rf "${SRC:?}"; cp -Rp "${SRC0}" "${SRC}"
  python3 -I "$(dirname "$0")/../patches/sdl_piglet_config.py" "${SRC}"
  python3 -I "$(dirname "$0")/../probes/present/sdl_present_patch.py" "${SRC}"
  python3 -I "$(dirname "$0")/../patches/sdl_ps4audio_patch.py" "${SRC}"
  # PS4-8 r4: the precompiled TEXTURE_ABGR shader binary is the solid shader (K-FONT): ABGR8888 textures go through ARGB8888
  python3 -I "$(dirname "$0")/../patches/sdl_gles2_abgr_patch.py" "${SRC}"
  # 3.5 PS4-CIZIM: every vertex upload into fresh storage, a ring of 64 buffers, GL errors reported (hint SDL_PS4_GL_CHECK)
  python3 -I "$(dirname "$0")/../patches/sdl_gles2_vbo_patch.py" "${SRC}"
  # 3.5 PS4-KOL: the joystick driver with hot-plug (a controller switched on after the start), a pad table per login user, a neutral state
  # while a pad is away (ps4/patches/sdl_ps4_joystick.c)
  python3 -I "$(dirname "$0")/../patches/sdl_ps4pad_patch.py" "${SRC}"
  # 3.7 Y-SDLGOLGE (ruling 373): PacBrew's 10 precompiled Piglet shader binaries (most likely Sony-compiler output) are
  # replaced by our own builds of the same programs from SDL's GLES2 text (ps4/sdl_shaders/gen, no Sony tool); same symbols
  # (the checked-in GLSL must still follow from this SDL's text: gen_sdl_shaders.py --compose-only --check, no compiler needed)
  python3 -I "$(dirname "$0")/../sdl_shaders/tools/gen_sdl_shaders.py" --sdl "${SRC0}" --compose-only --check | tail -1
  python3 -I "$(dirname "$0")/../patches/sdl_ps4_shaders_patch.py" "${SRC}"
  # PS4-8 r5: no wrapper texture may reach the GLES2 driver (the 0105 crash) and every window textured draw must sample its
  # texture with alpha and vertex colour (the precompiled GCN binaries decoded); the pristine source must show both faults
  python3 -I "$(dirname "$0")/check_sdl_gles2.py" "${SRC0}" --expect-unpatched | tail -1
  python3 -I "$(dirname "$0")/check_sdl_gles2.py" "${SRC}"
fi
mkdir -p "${B}"; SRCA="$(cd "${SRC}" && pwd)"; BA="$(cd "${B}" && pwd)"; TCA="$(cd "${TC}" && pwd)"
case "${SRCA}${BA}${TCA}" in *" "*) echo "build_sdl: a path holds a space (CCC_OVERRIDE_OPTIONS splits on spaces)"; exit 1 ;; esac
export CCC_OVERRIDE_OPTIONS="+-Wno-error=declaration-after-statement +-ffile-prefix-map=${SRCA}/=sdl/ +-ffile-prefix-map=${BA}/=sdl-build/ +-ffile-prefix-map=${TCA}/=toolchains/"
cmake -S "${SRC}" -B "${B}" -G "Unix Makefiles" -DCMAKE_TOOLCHAIN_FILE="${PS4_SDK}/cmake/ps4.cmake" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST=OFF -DCMAKE_INSTALL_PREFIX="${PFX}" > "${B}.cfg.log" 2>&1
nice -n 10 cmake --build "${B}" --target SDL2-static SDL2main -j"${JOBS:-4}" 2>&1 | grep -vE '^###|^:|^\+-W' | tail -5
cmake --install "${B}" | tail -2
# 3.7 Y-SDLGOLGE: the installed libSDL2.a carries our 10 shader binaries and no byte of PacBrew's (envelope, PSSL binary or
# GCN code; ps4/tools/check_sdl_shaders.py against the pristine source); an unpatched build is the only exception
if [ "${PS4_SDL_UNPATCHED:-0}" != 1 ]; then
  python3 -I "$(dirname "$0")/check_sdl_shaders.py" "${SRC0}" "${PFX}/lib/libSDL2.a"
fi
