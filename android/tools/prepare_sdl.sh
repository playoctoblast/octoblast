#!/usr/bin/env bash
# prepare_sdl.sh TARBALL OUTDIR -- verify the approved SDL2 2.32.10 source archive and extract it to OUTDIR/SDL2-2.32.10.
# The archive is NOT in git and nothing is downloaded: the owner's copy is
# bomberman-lt2/third_party_src/sdl2-2.32.10/SDL2-2.32.10.tar.gz. Writes the stamp the CMake build checks.
set -euo pipefail
TAR="${1:?usage: prepare_sdl.sh TARBALL OUTDIR}"
OUT="${2:?usage: prepare_sdl.sh TARBALL OUTDIR}"
WANT=5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165
GOT="$(shasum -a 256 "$TAR" | cut -d' ' -f1)"
[ "$GOT" = "$WANT" ] || { echo "prepare_sdl: sha256 $GOT of $TAR is not the approved $WANT" >&2; exit 1; }
mkdir -p "$OUT"
if [ -f "$OUT/SDL2-2.32.10/.octoblast_sdl_sha256" ] && [ "$(cat "$OUT/SDL2-2.32.10/.octoblast_sdl_sha256")" = "$WANT" ]; then
  echo "prepare_sdl: $OUT/SDL2-2.32.10 already extracted"; exit 0
fi
tar -xzf "$TAR" -C "$OUT"
printf '%s\n' "$WANT" > "$OUT/SDL2-2.32.10/.octoblast_sdl_sha256"
echo "prepare_sdl: $OUT/SDL2-2.32.10"
