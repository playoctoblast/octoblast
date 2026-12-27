#!/usr/bin/env bash
# build_app.sh <toolchains-dir> <build-root> <test|live> [cmake args...]: configure and build the real-app ELF of one channel (PS4-6)
# into <build-root>/<channel>/blt2_app20_ps4.elf. Offline; needs the PS4 SDK root (tools/setup_sdk.sh), the PS4 SDL prefix
# (<build-root>/sdl-prefix or PS4_SDL_PREFIX; tools/build_sdl.sh) and the PS4 core (tools/prepare_jit_core.sh). CPU protocol:
# take ONE slot (tools/cpu/CPU_PROTOCOL.md) before running it; it runs under nice -n 10 with -j4 by default (JOBS; CPU protocol of 15 Nov 2026: at most -j4 per slot).
# The frozen-input gates (NET_SRC_SHA256, core guard) run at configure time and stop the build on a mismatch.
set -euo pipefail
TC="${1:?toolchains dir}"; ROOT="${2:?build root}"; CH="${3:?test|live}"; shift 3
HERE="$(cd "$(dirname "$0")" && pwd)"; REPO="$(cd "${HERE}/../.." && pwd)"
export PS4_SDK="${TC}/ps4-sdk"
SDL="${PS4_SDL_PREFIX:-${ROOT}/sdl-prefix}"
[ -f "${SDL}/lib/libSDL2.a" ] || { echo "build_app: ${SDL}/lib/libSDL2.a missing (ps4/tools/build_sdl.sh ${TC} <build> ${SDL})"; exit 1; }
B="${ROOT}/${CH}"
# [CLEAN-TAK-1] the WM layers A/C (BLT2_WM_LAYER old|clean; default: tools/pkg/wm_layer.sh, the packages' one switch)
. "${REPO}/tools/pkg/wm_layer.sh"
WM_LAYER=$(wm_layer_get "${REPO}") || exit 2
echo "build_app: WM layers ${WM_LAYER}"
# [3.7 Y-PS4GPU2 GPF-5] the app links the checked-in PS4 GPU programs (ps4/probes/gpufilter/gen): stop when they no longer match
# the app's filter shaders (app20/present/filter_chain.cpp, hqx.cpp) or the generator's rules; regenerate with gen_shaders.py
python3 -I "${REPO}/ps4/probes/gpufilter/tools/gen_shaders.py" --compose-only --check \
  || { echo "build_app: FAIL: ps4/probes/gpufilter/gen is stale (python3 ps4/probes/gpufilter/tools/gen_shaders.py)"; exit 1; }
nice -n 10 cmake -S "${REPO}/ps4" -B "${B}" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="${REPO}/ps4/cmake/ps4_toolchain.cmake" -DPS4_BUILD_APP=ON -DPS4_BUILD_PROBES=OFF -DPS4_BUILD_AUDIT=OFF \
  -DPS4_SDL_PREFIX="${SDL}" -DPS4_CHANNEL="${CH}" -DBLT2_WM_LAYER="${WM_LAYER}" "$@"
nice -n 10 cmake --build "${B}" --target blt2_app20_ps4 -j"${JOBS:-4}"
ls -l "${B}/blt2_app20_ps4.elf"
# [3.7 Y-SDLGOLGE] the ELF carries our own SDL shader binaries (ps4/sdl_shaders/gen) and no byte of PacBrew's precompiled ones
# (envelope, PSSL binary or GCN code, read from the pristine source): an SDL prefix built before Y-SDLGOLGE fails here
python3 -I "${HERE}/check_sdl_shaders.py" "$(ls -d "${TC}"/pacbrew-src/SDL-* | sed -n 1p)" "${B}/blt2_app20_ps4.elf" \
  || { echo "build_app: FAIL: PacBrew shader blobs in the ELF (rebuild the prefix: ps4/tools/build_sdl.sh ${TC} <build> ${SDL})"; exit 1; }
# PS4-8 round 1: the import audit. Every dynamic import must be in ps4/audit/imports_fw900.txt (evidence that it resolves on
# firmware 9.00, and which module loads it before the first call); a new unknown import fails the build here, on the Mac,
# instead of as PRX_NOT_RESOLVED_FUNCTION on the console (the 0101 crash). PS4_IMPORT_AUDIT=0 skips it (never for a package).
if [ "${PS4_IMPORT_AUDIT:-1}" != "0" ]; then
  python3 -I "${HERE}/audit_imports.py" "${PS4_SDK}" "${REPO}/ps4/audit/imports_fw900.txt" "${B}/blt2_app20_ps4.elf"
fi
# PS4-8 round 2: ps4/src/ps4_threads.c maps libkernel's ETIMEDOUT (60) to the 110 that the prebuilt libc++.a expects. Code
# compiled against the toolchain headers expects 60, so the wrap may only be called by libc++'s __libcpp_condvar_timedwait.
if [ "${PS4_IMPORT_AUDIT:-1}" != "0" ]; then
  OD="${PS4_OBJDUMP:-$(command -v llvm-objdump || echo /opt/homebrew/opt/llvm/bin/llvm-objdump)}"
  callers="$(nice -n 10 "${OD}" -d --no-show-raw-insn "${B}/blt2_app20_ps4.elf" | awk '/^[0-9a-f]+ </{fn=$2} /call.*<(__wrap_pthread_cond_timedwait|pthread_cond_timedwait@plt)>/{print fn}' | sort -u)"
  want="<_ZNSt3__126__libcpp_condvar_timedwaitEP14pthread_cond_tP15pthread_mutex_tP8timespec>:"
  want2="<__wrap_pthread_cond_timedwait>:"
  bad="$(printf '%s\n' "${callers}" | grep -vxF -e "${want}" -e "${want2}" || true)"
  if [ -n "${bad}" ] || ! grep -qxF "${want}" <<< "${callers}"; then
    echo "build_app: FAIL: pthread_cond_timedwait callers other than libc++ (they expect FreeBSD ETIMEDOUT 60):"; printf '%s\n' "${callers}"; exit 1
  fi
  echo "timed-wait check: only libc++ calls the ETIMEDOUT wrap: OK"
  # PS4-8 round 4: musl's 4-byte pthread_*attr_t vs libkernel's 8-byte pointer (ps4/src/ps4_threads.c; the 0104 capture
  # thread). Only the wraps may call libkernel's mutex-attribute functions and pthread_mutex_init, and no other attribute
  # family (condattr, rwlockattr, barrierattr: the same mismatch, no wrap yet) may be imported at all.
  dis="$(nice -n 10 "${OD}" -d --no-show-raw-insn "${B}/blt2_app20_ps4.elf")"
  mbad="$(printf '%s\n' "${dis}" | awk '/^[0-9a-f]+ </{fn=$2} /(call|jmp).*<pthread_(mutexattr_init|mutexattr_settype|mutexattr_destroy|mutex_init)@plt>/{print fn}' \
    | sort -u | grep -vxE '<__wrap_pthread_(mutexattr_init|mutexattr_settype|mutexattr_destroy|mutex_init)>:' || true)"
  abad="$(printf '%s\n' "${dis}" | grep -oE '<pthread_(condattr|rwlockattr|barrierattr)_[a-z_]+@plt>' | sort -u || true)"
  if [ -n "${mbad}" ] || [ -n "${abad}" ]; then
    echo "build_app: FAIL: libkernel attribute calls outside the ps4_threads.c wraps (musl 4-byte attr vs 8-byte pointer):"
    printf '%s\n' "${mbad}" "${abad}"; exit 1
  fi
  echo "mutex-attribute check: only the ps4_threads.c wraps reach libkernel's attribute functions: OK"
  # PS4-8 round 5: the 0105 crash (GLES2_SetTextureScaleMode on a wrapper texture without driverdata) must not be linked again
  printf '%s\n' "${dis}" | python3 -I "${REPO}/ps4/tools/check_elf_nulltex.py" || { echo "build_app: FAIL: NULL-driverdata path"; exit 1; }
  # [3.5 PS4-COKME-1] musl's stdio is unlocked on the console (the 03.58 SIGBUS in vfprintf): every writing / opening / closing
  # stdio call must reach the locks of ps4/src/ps4_stdio_lock.c; only the wraps and the libc itself may call the real functions
  NM="${PS4_NM:-$(command -v llvm-nm || echo /opt/homebrew/opt/llvm/bin/llvm-nm)}"
  LIBC_SYMS="${B}/libc_defined_syms.txt"
  "${NM}" --defined-only "${PS4_SDK}/lib/libc.a" 2>/dev/null > "${LIBC_SYMS}"
  printf '%s\n' "${dis}" | python3 -I "${REPO}/ps4/tools/check_stdio_lock.py" "${LIBC_SYMS}" || { echo "build_app: FAIL: stdio lock"; exit 1; }
fi
