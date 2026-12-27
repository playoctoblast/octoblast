#!/usr/bin/env bash
# setup_sdk.sh <toolchains-dir>: build the PS4 SDK root that ps4/cmake/ps4_toolchain.cmake expects, as symlinks over
#   * the extracted OpenOrbis PS4 Toolchain v0.5.4 (toolchain-llvm-18.tar.gz): <toolchains-dir>/openorbis/OpenOrbis/PS4Toolchain
#   * PacBrew's ps4-openorbis (vars/ps4.cmake):      <toolchains-dir>/pacbrew-ps4/ps4-openorbis-*/
#   * Homebrew LLVM + lld (brew install lld):         /opt/homebrew/opt/{llvm,lld}
# Offline: it only creates links and copies one small CMake file. The downloaded folders are never modified.
# Result: <toolchains-dir>/ps4-sdk  (export PS4_SDK=<that>)
set -euo pipefail
TC="${1:?usage: setup_sdk.sh <toolchains-dir>}"
OO="${TC}/openorbis/OpenOrbis/PS4Toolchain"
SDK="${TC}/ps4-sdk"
LLVM="${LLVM_PREFIX:-/opt/homebrew/opt/llvm}"
LLD="${LLD_PREFIX:-/opt/homebrew/opt/lld}"
[ -d "${OO}/lib" ] || { echo "setup_sdk: ${OO} not found (extract toolchain-llvm-18.tar.gz into ${TC}/openorbis)"; exit 1; }
PACB=$(ls -d "${TC}"/pacbrew-ps4/ps4-openorbis-* 2>/dev/null | head -1)
[ -f "${PACB}/vars/ps4.cmake" ] || { echo "setup_sdk: PacBrew vars/ps4.cmake not found under ${TC}/pacbrew-ps4"; exit 1; }
mkdir -p "${SDK:?}/bin" "${SDK:?}/cmake"
for d in include lib link.x samples; do [ -e "${SDK}/${d}" ] || ln -s "${OO}/${d}" "${SDK}/${d}"; done
for t in clang clang++ llvm-ar llvm-ranlib llvm-nm llvm-objcopy llvm-strip llvm-readelf llvm-objdump; do
  ln -sf "${LLVM}/bin/${t}" "${SDK}/bin/${t}"
done
ln -sf "${LLD}/bin/ld.lld" "${SDK}/bin/ld.lld"
cp "${PACB}/vars/ps4.cmake" "${SDK}/cmake/ps4.cmake"
echo "setup_sdk: ${SDK} ready: $("${SDK}/bin/clang" --version | head -1), $("${SDK}/bin/ld.lld" --version)"
