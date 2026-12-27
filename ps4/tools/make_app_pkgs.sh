#!/usr/bin/env bash
# make_app_pkgs.sh <toolchains-dir> <test-app.elf> <live-app.elf> <out-dir>: the TEST and the live real-app packages (PS4-6), each
# built twice and compared byte for byte (REPRO_CHECK=1), plus SHA256SUMS. The two ELFs come from two build directories
# (ps4/tools/build_app.sh <toolchains> <build-root> test|live): the channel is a compile definition of the eboot.
set -euo pipefail
TC="${1:?toolchains dir}"; ET="${2:?test elf}"; EL="${3:?live elf}"; OUT="${4:?out dir}"
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "${OUT}"
REPRO_CHECK="${REPRO_CHECK:-1}" bash "${HERE}/make_app_pkg.sh" test "${TC}" "${ET}" "${OUT}"
REPRO_CHECK="${REPRO_CHECK:-1}" bash "${HERE}/make_app_pkg.sh" live "${TC}" "${EL}" "${OUT}"
(cd "${OUT}" && cat test.sha256 live.sha256 > SHA256SUMS && cat SHA256SUMS)
