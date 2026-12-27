#!/usr/bin/env bash
# shots.sh UI_HOST OUT_DIR [STATE...] -- the screenshot matrix of the U3-1 / U3-2 B gates (owner: track B): every state
# file (or the named ones) at 1280x720, 1920x1080, 2560x1440 + 1280x800, 960x720, 1366x690, headless, PNG.
# The owner's Mac regenerates these; they are never committed (CLAUDE.md rule 3).
set -euo pipefail
host=${1:?usage: shots.sh path/to/ui_host OUT_DIR [STATE...]}
out=${2:?usage: shots.sh path/to/ui_host OUT_DIR [STATE...]}
shift 2
dir="$(cd "$(dirname "$0")" && pwd)/states"
mkdir -p "$out"
states=("$@")
if [ ${#states[@]} -eq 0 ]; then for f in "$dir"/*.json; do states+=("$(basename "$f" .json)"); done; fi
for s in "${states[@]}"; do
  for size in 1280x720 1920x1080 2560x1440 1280x800 960x720 1366x690; do
    SDL_VIDEODRIVER=dummy "$host" --quiet --shot "$s" "$size" "$out/${s}_${size}.png" >/dev/null
  done
done
echo "shots: $(ls "$out"/*.png | wc -l) PNGs in $out"
