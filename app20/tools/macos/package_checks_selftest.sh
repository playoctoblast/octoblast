#!/bin/bash
# U3 (track D): self-test wrapper for app20/tools/macos/package_checks.sh
# (mirrors wp3/tools/package_checks_selftest.sh).
#   [BLT2_VPS_ADDR=<live server ip>] app20/tools/macos/package_checks_selftest.sh [SCRATCH_DIR]
set -uo pipefail
D=$(cd "$(dirname "$0")/../../.." && pwd)
SCRATCH=${1:-"$D/build-app20-pkg-selftest"}
exec "$D/app20/tools/macos/package_checks.sh" --selftest "$SCRATCH" "${2:-$D/dist-test-u3/Bomberman Land Touch! 2 TEST.app}"
