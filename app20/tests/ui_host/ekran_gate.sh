#!/usr/bin/env bash
# ekran_gate.sh BASE_UI_HOST BRANCH_UI_HOST OUT_DIR [JOBS] -- [3.6 I-EKRAN] the UI PNG gate of a refactor that must not move a pixel:
# every state file is rendered by both binaries (headless, fixed UI time 2 s) on the desktop, Switch, PS4, phone and tablet layouts and
# the PNGs are compared by SHA-256 (a shot is ~3 MB uncompressed, so only the hashes are kept; the PNG pairs of the differing shots stay
# in OUT_DIR/diff/). Prints one line per differing shot ("DIFF platform size state") and a summary; exit 0 always (the caller reads the
# list: an accidental desktop/phone difference that disappears is an expected, listed change).
# Both binaries read the same state files and assets (this checkout's), passed with --states / --assets.
set -uo pipefail
base=${1:?usage: ekran_gate.sh BASE_UI_HOST BRANCH_UI_HOST OUT_DIR [JOBS]}
br=${2:?usage: ekran_gate.sh BASE_UI_HOST BRANCH_UI_HOST OUT_DIR [JOBS]}
out=${3:?usage: ekran_gate.sh BASE_UI_HOST BRANCH_UI_HOST OUT_DIR [JOBS]}
jobs=${4:-8}
states_dir="$(cd "$(dirname "$0")" && pwd)/states"
assets="$(cd "$(dirname "$0")/../../assets" && pwd)"
mkdir -p "$out/h" "$out/diff"
configs=${EKRAN_CONFIGS:-"default:1280x720 default:1920x1080 default:960x600 switch:1280x720 ps4:1920x1080 android:360x800 android:412x915 android:800x1280 android:800x360 android:915x412 android:1280x800 ios:393x852"}
list="$out/jobs.txt"
: >"$list"
for f in "$states_dir"/*.json; do
  st=$(basename "$f" .json)
  [ -n "${EKRAN_STATES:-}" ] && ! [[ "$st" =~ $EKRAN_STATES ]] && continue   # optional: only the states matching this regex
  for cfg in $configs; do echo "$st ${cfg%%:*} ${cfg##*:}" >>"$list"; done
done
shot() {   # host state platform size file
  local host=$1 st=$2 plat=$3 sz=$4 file=$5
  local pa=()
  [ "$plat" != default ] && pa=(--platform "$plat")
  SDL_VIDEODRIVER=dummy "$host" --headless --quiet --time 2 --states "$states_dir" --assets "$assets" "${pa[@]}" \
    --shot "$st" "$sz" "$file" >/dev/null 2>&1
}
pair() {   # state platform size: both shots, their hashes, the PNGs kept only when they differ
  local st=$1 plat=$2 sz=$3 k="${2}_${3}_${1}"
  local a="$out/diff/${k}_base.png" b="$out/diff/${k}_branch.png" ha hb
  shot "$base" "$st" "$plat" "$sz" "$a" || { echo "FAILED base $plat $sz $st"; return; }
  shot "$br" "$st" "$plat" "$sz" "$b" || { echo "FAILED branch $plat $sz $st"; return; }
  ha=$(shasum -a 256 "$a" | cut -c1-64)
  hb=$(shasum -a 256 "$b" | cut -c1-64)
  if [ "$ha" = "$hb" ]; then
    rm -f "${a:?}" "${b:?}"
  else
    echo "DIFF $plat $sz $st"
  fi
}
export -f shot pair
export out states_dir assets base br
xargs -P "$jobs" -L 1 bash -c 'pair "$0" "$1" "$2"' <"$list" | sort >"$out/result.txt"
cat "$out/result.txt"
echo "ekran_gate: $(wc -l <"$list" | tr -d ' ') shots, $(grep -c '^DIFF' "$out/result.txt") differ, $(grep -c '^FAILED' "$out/result.txt") failed"
