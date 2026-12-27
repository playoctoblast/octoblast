#!/usr/bin/env bash
# Create a PS4-only core from the pinned upstream commit and the two patch series.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
ROOT="$(cd "${HERE}/.." && pwd)"
BASE="${ROOT}/melonDS-2.0"
CORE="${HERE}/melonDS-ps4"
COMMIT=906e9ebb27da8c6a715cd7abab4abfe8a8d29427

if [ -e "${CORE}" ] || [ -L "${CORE}" ]; then
  echo "prepare_jit_core: ${CORE} already exists. Move it aside before preparing a new core." >&2
  exit 1
fi
if [ ! -d "${BASE}/.git" ] || [ "$(git -C "${BASE}" rev-parse HEAD)" != "${COMMIT}" ]; then
  echo "prepare_jit_core: run tools/repo/fetch_core.sh to fetch ${COMMIT} first." >&2
  exit 1
fi

mkdir "${CORE}"
trap 'rm -rf "${CORE:?}"' EXIT
git -c advice.detachedHead=false clone -q --no-hardlinks -- "${BASE}" "${CORE}"
git -C "${CORE}" -c advice.detachedHead=false checkout -q "${COMMIT}"
for patch in "${ROOT}"/wp2/patches/*.patch "${HERE}"/patches/*.patch; do
  git -C "${CORE}" apply "${patch}"
  echo "prepare_jit_core: applied $(basename "${patch}")"
done
trap - EXIT
