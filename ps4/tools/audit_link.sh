#!/usr/bin/env bash
# audit_link.sh <ps4-build-dir> <out-dir> [extra ld.lld libs...]: PS4-1 link audit. Links the objects of the ps4_audit
# target (shared code: app20/session, app20/app, app20/ui, ImGui, zstd, wp2/net_src) against the toolchain libs and
# libSDL2.a, lists EVERY unresolved symbol (--error-limit=0: lld stops at 20 errors by default, which truncated the
# first audit) and splits them into "melonDS core" (expected: the core is not part of the audit) and "other" (must be
# empty, or covered by ps4/). Env: PS4_SDK (SDK root of setup_sdk.sh), PS4_SDL_PREFIX (libSDL2.a prefix).
# Without extra libs the result is 34 symbols: main + 31 core + __cxa_thread_atexit_impl + sceNetGetDnsInfo.
# With "-lSceNet" sceNetGetDnsInfo disappears (it is the resolver's DNS lookup of libc.a, provided by libSceNet.so).
set -uo pipefail
B="${1:?ps4 build dir}"; O="${2:?out dir}"; shift 2
SDK="${PS4_SDK:?}"; SDL="${PS4_SDL_PREFIX:?}"
mkdir -p "${O}"
find "${B}/CMakeFiles" -path '*ps4a_*.dir*' -name '*.obj' | sort > "${O}/objs.txt"
"${SDK}/bin/ld.lld" --error-limit=0 --unresolved-symbols=report-all -o "${O}/probe.elf" -m elf_x86_64 -pie --eh-frame-hdr \
  --script "${SDK}/link.x" -L"${SDK}/lib" -L"${SDK}/usr/lib" --start-group "${SDK}/lib/crt1.o" "${SDK}/lib/crti.o" \
  $(cat "${O}/objs.txt") "${SDL}/lib/libSDL2.a" -lc++ -lc++abi -lpthread -lm -lSceSystemService -lSceSysUtil -lSceSysmodule \
  -lSceUserService -lSceAudioOut -lScePad -lScePigletv2VSH -lkernel -lc -lclang_rt.builtins-x86_64 -lSceLibcInternal "$@" \
  "${SDK}/lib/crtn.o" --end-group > "${O}/link.log" 2>&1
grep -c ': error:' "${O}/link.log" | sed 's/^/errors: /'
grep -o 'undefined symbol: .*' "${O}/link.log" | sed 's/^undefined symbol: //' | sort -u > "${O}/undef.txt"
echo "undefined symbols: $(wc -l < "${O}/undef.txt")"
grep -v '^melonDS::' "${O}/undef.txt" | grep -v '^main$' | sed 's/^/other: /'
echo "melonDS core symbols: $(grep -c '^melonDS::' "${O}/undef.txt")"
grep -q 'too many errors' "${O}/link.log" && echo "WARNING: log truncated"
exit 0
