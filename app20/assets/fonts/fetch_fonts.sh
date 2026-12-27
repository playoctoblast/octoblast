#!/usr/bin/env bash
# fetch_fonts.sh -- (re)build the four shipped UI fonts from their official repositories at pinned revisions and
# refresh their licence texts (LICENSES/fonts/; the "Hakkında" screen and the packages take them from there,
# tools/licences/licences.py generate). Owner: track B.
#
#   app20/assets/fonts/fetch_fonts.sh            # fetch, build, verify sha256, write the .ttf files + licence header
#   app20/assets/fonts/fetch_fonts.sh --check    # only verify the committed .ttf files against the pins below
#
# Needs git, python3 and fontTools 4.55.3 (pip install fonttools==4.55.3). Fetches over git only (sparse, blob-filtered
# shallow clones), so nothing but the four files and their licences is downloaded. The build is deterministic: the
# 'head.modified' timestamp is kept from the source (recalcTimestamp=False), so the sha256 values below must match.
#
#   face                        source (official repository, pinned)                                   build
#   Baloo2-ExtraBold.ttf        github.com/EkType/Baloo2       tag 1.640 = 3aa20453e9f8 TTX/Baloo2-ExtraBold.ttx   ttx compile
#   Nunito-Bold.ttf             github.com/googlefonts/nunito  main 8c6a9bb9732545 fonts/variable/Nunito[wght].ttf  instance wght=700
#   Nunito-Black.ttf            (same)                                                                         instance wght=900
#   LuckiestGuy-Regular.ttf     github.com/google/fonts        main 47d54ca1ebb14f apache/luckiestguy/              copied as is
#
# Nunito has no release tags and Luckiest Guy has no repository of its own (its only maintained distribution is
# google/fonts), so those two are pinned by commit. Baloo 2's tag holds sources only; the tag's TTX dump of the
# ExtraBold face is compiled here. Licences: Baloo 2 and Nunito SIL OFL 1.1 (no Reserved Font Name), Luckiest Guy
# Apache-2.0. The UI uses Luckiest Guy for the ASCII word mark only (it has no Turkish letters).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
app20="$(cd "$here/../.." && pwd)"

BALOO_REPO=https://github.com/EkType/Baloo2
BALOO_REV=3aa20453e9f86f3f21b17e9a585f9d89181b2c17   # tag 1.640
NUNITO_REPO=https://github.com/googlefonts/nunito
NUNITO_REV=8c6a9bb9732545b9ed53f29ec5e1ab0ff53c4e6f
GFONTS_REPO=https://github.com/google/fonts
GFONTS_REV=47d54ca1ebb14fd864695f1d39dc734f39017c33

# sha256 of the built files (a mismatch fails the script; recorded 2026-10-20, docs/U3_B_UI.md)
declare -A WANT=(
  [Baloo2-ExtraBold.ttf]=6f8459bd77e4a3b03671d99f14ea784dcf2a33bddf12eb3182111518a7db9362
  [Nunito-Bold.ttf]=e58604bf2de8d80f784e7727f559e8d0aab05e042a424d91ee58861678b319cf
  [Nunito-Black.ttf]=d9d9964cd6cb832dc572f8c3d1b7b8b893b8ffe9ffd2310e925aeae4eb6e7411
  [LuckiestGuy-Regular.ttf]=cfbdd68a039f92df51cf3721506af6242e64594c6325fe0bedbeff3fe385d980
)

sha() { if command -v sha256sum >/dev/null; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }

verify() {
  local dir=$1 bad=0
  for f in "${!WANT[@]}"; do
    local got
    got=$(sha "$dir/$f")
    if [ "$got" != "${WANT[$f]}" ]; then echo "fetch_fonts: sha256 mismatch $f: $got (want ${WANT[$f]})"; bad=1; fi
  done
  return $bad
}

if [ "${1:-}" = "--check" ]; then verify "$here" && echo "fetch_fonts: committed fonts match the pins"; exit; fi

work="$(mktemp -d)"
trap 'rm -rf "${work:?}"' EXIT

# $1 dir, $2 repo, $3 rev, $4.. paths
fetch() {
  local dir=$1 repo=$2 rev=$3; shift 3
  git init -q "$dir"
  git -C "$dir" remote add origin "$repo"
  git -C "$dir" fetch -q --depth 1 --filter=blob:none origin "$rev"
  git -C "$dir" sparse-checkout set --no-cone "$@"
  git -C "$dir" checkout -q FETCH_HEAD
  [ "$(git -C "$dir" rev-parse HEAD)" = "$rev" ] || { echo "fetch_fonts: $repo is not at $rev"; exit 1; }
}

fetch "$work/baloo2" "$BALOO_REPO" "$BALOO_REV" /TTX/Baloo2-ExtraBold.ttx /OFL.txt
fetch "$work/nunito" "$NUNITO_REPO" "$NUNITO_REV" "/fonts/variable/Nunito[[]wght].ttf" /OFL.txt
fetch "$work/gfonts" "$GFONTS_REPO" "$GFONTS_REV" /apache/luckiestguy/LuckiestGuy-Regular.ttf /apache/luckiestguy/LICENSE.txt

mkdir -p "$work/out"
python3 - "$work" <<'PY'
import sys
from fontTools import version
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer
assert version == "4.55.3", "fontTools 4.55.3 expected (pip install fonttools==4.55.3), got " + version
w = sys.argv[1]
f = TTFont(recalcTimestamp=False, recalcBBoxes=True)
f.importXML(w + "/baloo2/TTX/Baloo2-ExtraBold.ttx")
f.save(w + "/out/Baloo2-ExtraBold.ttf")
for weight, name in ((700, "Bold"), (900, "Black")):
    v = TTFont(w + "/nunito/fonts/variable/Nunito[wght].ttf", recalcTimestamp=False)
    s = instancer.instantiateVariableFont(v, {"wght": weight}, updateFontNames=False)
    s.save(w + "/out/Nunito-%s.ttf" % name)
PY
cp "$work/gfonts/apache/luckiestguy/LuckiestGuy-Regular.ttf" "$work/out/"

for f in "${!WANT[@]}"; do echo "fetch_fonts: $f $(sha "$work/out/$f")"; done
verify "$work/out"
cp "$work/out/"*.ttf "$here/"

# [3.7 V-LISANS] the licence texts: LICENSES/fonts/ (the private repository keeps LICENSES/ in tools/repo/public/overlay/)
lic="$app20/../tools/repo/public/overlay/LICENSES/fonts"
[ -d "$lic" ] || lic="$app20/../LICENSES/fonts"
python3 - "$work" "$lic" <<'PY'
import os, sys
w, out = sys.argv[1], sys.argv[2]
for src, dst in (("baloo2/OFL.txt", "Baloo2-OFL-1.1.txt"), ("nunito/OFL.txt", "Nunito-OFL-1.1.txt"),
                 ("gfonts/apache/luckiestguy/LICENSE.txt", "LuckiestGuy-Apache-2.0.txt")):
    t = open(os.path.join(w, src), encoding="utf-8-sig").read().replace("\r\n", "\n").strip("\n") + "\n"
    with open(os.path.join(out, dst), "w", encoding="utf-8") as f:
        f.write(t)
    print("fetch_fonts: wrote", dst)
PY
python3 -I "$app20/../tools/licences/licences.py" generate
echo "fetch_fonts: done"
