#!/usr/bin/env bash
# build_ref.sh HQX_DIR OUT_DIR -- TEST ONLY, never shipped: builds the hqx reference as OUT_DIR/libhqx_ref.dylib (.so on
# Linux) for tests/present_tests (BLT2_HQX_REF_LIB=OUT_DIR/libhqx_ref.dylib ctest -R present).
#
# HQX_DIR is a checkout of https://github.com/grom358/hqx (LGPL-2.1-or-later), kept OUTSIDE the repository; the files
# must be the ones app20/present/hqx_rules.h was generated from (checked below). The reference's init.c, hq2x.c,
# hq3x.c and hq4x.c are compiled unmodified, with -ffp-contract=off (init.c's YUV table is double arithmetic: no fused
# multiply-add, as an x86-64 build has none), next to hqx_ref_shim.cpp (see there). hqx.c (the DevIL command-line
# tool) is not needed.
set -euo pipefail
src=${1:?usage: build_ref.sh HQX_DIR OUT_DIR}
out=${2:?usage: build_ref.sh HQX_DIR OUT_DIR}
[ -d "$src/src" ] && src="$src/src"
here=$(cd "$(dirname "$0")" && pwd)
check() {
  local f=$1 want=$2 got
  got=$(shasum -a 256 "$src/$f" | cut -d' ' -f1)
  if [ "$got" != "$want" ]; then echo "build_ref.sh: $f has sha256 $got, expected $want (not the reference the port was made from)" >&2; exit 1; fi
}
check common.h 982ab5df2b878ea69c76fc33ebe7dc8bcd03985b944b0bc3d9bd5e4c930d1f8d
check hq2x.c 1a1bd74d9b72a0ee24774f981c94a270287702964b68d32f2ab59425256c4ade
check hq3x.c 82ed67ccc4f9c98092d39ec9cc84fb5b01a646278d30a396670dc55a147cb39c
check hq4x.c 8be03d6f0b910eabd95b420c3cae14b4c2b471a75c6ffdfb54a77d110446b0ef
check hqx.h 88e57f90efcd7136b42d807568925d0898ce9d579cfe5a9a3e97c24309e92d4e
check init.c 98c59c1b868069313465a600ab53a3445974ecf04168db9fceca2a2ce10e3c19
mkdir -p "$out/obj"
CC=${CC:-cc}
CXX=${CXX:-c++}
flags="-O2 -ffp-contract=off -fPIC -w"
for f in init hq2x hq3x hq4x; do
  "$CC" $flags -I"$src" -c "$src/$f.c" -o "$out/obj/$f.o"
done
"$CXX" $flags -std=c++17 -I"$src" -c "$here/hqx_ref_shim.cpp" -o "$out/obj/hqx_ref_shim.o"
case "$(uname -s)" in
  Darwin) lib="$out/libhqx_ref.dylib" ;;
  *) lib="$out/libhqx_ref.so" ;;
esac
"$CXX" -shared -o "$lib" "$out"/obj/*.o
echo "build_ref.sh: $lib"
