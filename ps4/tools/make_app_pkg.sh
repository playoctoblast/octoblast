#!/usr/bin/env bash
# make_app_pkg.sh <test|live> <toolchains-dir> <linked-app.elf> <out-dir>: the REAL-APP package of one channel (PS4-6).
#   -> <out-dir>/IV0000-<TITLE_ID>_00-<LABEL>.pkg  (+ <out-dir>/<channel>.sha256 with the package's SHA-256)
# One title per channel (ps4/pkg/channels.txt): TEST = "Octoblast TEST", OCTT00030, data /data/octoblast_test; live = "Octoblast",
# OCTB00001, data /data/octoblast. The data folder is compiled into the ELF (the eboot's channel header), the package only carries
# the title id and name; install both side by side. The pkg is fake-signed (GoldHEN's Package Installer), like every probe package.
#
# CONTENT: eboot.bin, sce_sys/{icon0.png,param.sfo}, sce_module/{libc,libSceFios2}.prx (the toolchain's own 4-line stub modules, as
# make_pkg.sh), assets/{background.png,shadow9.png,fonts/*.ttf} of app20/assets (what the Switch NRO carries as romfs; the app reads
# them from /app0/assets), LICENSES/*.txt ([3.7 V-LISANS] tools/licences/licences.py stage ps4: the GPL text, the third-party
# notices, the source address; the same folder is written beside the package, <out-dir>/LICENSES, to read on a computer and for
# tools/pkg/v3_audit.py, which cannot open a .pkg). NEVER the ROM, a BIOS, a firmware, a save file or any other ROM-derived file: the file list is fixed here,
# and the finished package is extracted and refused if it holds anything else.
#
# REPRODUCIBLE: the same ELF, the same repository files and the same toolchain give the same package BYTES on any day, any run.
#   * create-fself-macos (Rosetta, owner ruling 117) is deterministic (checked, PS4-1b/PS4-6), given the ELF's bare file name;
#   * PkgTool.Core writes the build DATE into param.sfo (PUBTOOLINFO c_date) and nothing else varies, so the clock of that one process
#     is pinned to PKG_FIXED_EPOCH of channels.txt (or SOURCE_DATE_EPOCH) by ps4/tools/clock_pin.c (a dylib loaded into PkgTool.Core
#     only; PS4_PKG_PIN_CLOCK=0 turns it off, then the bytes depend on the calendar day);
#   * the staged files get one fixed mtime (UTC; it lands in the package's file-system image: a different stamp gives different bytes, so it is a constant here); the gp4's <volume_ts> (set to the fixed instant by the script, see below), the work directory and the output path do not matter (tested).
# REPRO_CHECK=1 builds the package a second time from a fresh stage (another work directory, a later wall clock) and compares byte by byte (exit 1 on a difference).
#
# Rosetta runs exactly create-fself-macos, create-gp4 and PkgTool.Core (ruling 117, the 9 Nov 2026 exception) and nothing else.
# No download, no network, no console. Env: PS4_PKG_PIN_CLOCK (1), REPRO_CHECK (0), PKG_VER (channels.txt), KEEP_WORK (0).
set -euo pipefail
CH="${1:?channel: test | live}"; TC="${2:?toolchains dir}"; ELF="${3:?linked app elf}"; OUT="${4:?out dir}"
HERE="$(cd "$(dirname "$0")" && pwd)"; REPO="$(cd "${HERE}/../.." && pwd)"
case "${CH}" in test|live) ;; *) echo "make_app_pkg: channel must be test or live"; exit 1 ;; esac
[ -f "${ELF}" ] || { echo "make_app_pkg: ${ELF} not found"; exit 1; }
[ "$(uname -s)" = Darwin ] || { echo "make_app_pkg: macOS only (Rosetta route of ruling 117)"; exit 1; }

# ---- the channel table (parsed, not sourced: values hold spaces) ----
chan() { local k="$1" v; v="$(sed -n "s/^$k=//p" "${REPO}/ps4/pkg/channels.txt" | sed -n 1p)"; [ -n "${v}" ] || { echo "make_app_pkg: channels.txt lacks ${k}" >&2; exit 1; }; printf '%s' "${v}"; }
U="$(printf '%s' "${CH}" | tr a-z A-Z)"
TID="$(chan "${U}_TITLE_ID")"; LABEL="$(chan "${U}_LABEL")"; TITLE="$(chan "${U}_TITLE")"
PKG_VER="${PKG_VER:-$(chan PKG_VER)}"; EPOCH="${SOURCE_DATE_EPOCH:-$(chan PKG_FIXED_EPOCH)}"
CID="IV0000-${TID}_00-${LABEL}"
[ "${#TID}" -eq 9 ] && [ "${#CID}" -eq 36 ] || { echo "make_app_pkg: bad title/content id ${TID} / ${CID}"; exit 1; }

OO="${TC}/openorbis/OpenOrbis/PS4Toolchain"; MAC="${OO}/bin/macos"
for t in create-fself-macos create-gp4 PkgTool.Core; do [ -x "${MAC}/${t}" ] || { echo "make_app_pkg: ${MAC}/${t} missing"; exit 1; }; done
# make_pkg.sh's profile "pacbrew" (CATEGORY gde, FORMAT obs, SYSTEM_VER 1020, PAID 0x35 + the system authinfo that Piglet needs)
AUTHINFO="$(sed -n 's/^PB_AUTHINFO="\([0-9A-Fa-f]*\)".*/\1/p' "${HERE}/make_pkg.sh" | sed -n 1p)"
[ "${#AUTHINFO}" -eq 272 ] || { echo "make_app_pkg: could not read the 272-char PB_AUTHINFO of make_pkg.sh"; exit 1; }

# [3.7 V-LISANS] the licence folder: made once, the same for both channels
LIC="${REPO}/tools/licences/licences.py"
python3 -I "${LIC}" check || { echo "make_app_pkg: the licence list needs attention (tools/licences/components.json)"; exit 1; }
LIC_VER="$(printf '%s' "${PKG_VER}" | sed -E 's/^0?([0-9]+)\.([0-9])0$/\1.\2/; s/^0([0-9])/\1/')"   # "03.60" -> "3.6"

mkdir -p "${OUT}"; OUT="$(cd "${OUT}" && pwd)"
ELF="$(cd "$(dirname "${ELF}")" && pwd)/$(basename "${ELF}")"
WORK="${OUT}/work-${CH}"
export DOTNET_BUNDLE_EXTRACT_BASE_DIR="${OUT}/dotnet-extract" DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
mkdir -p "${DOTNET_BUNDLE_EXTRACT_BASE_DIR}"

# the clock pin: an x86_64 dylib built here from clock_pin.c (host clang; nothing downloaded)
PIN=()
if [ "${PS4_PKG_PIN_CLOCK:-1}" = 1 ]; then
  CC="$(command -v /usr/bin/clang || command -v clang)"
  "${CC}" -arch x86_64 -dynamiclib -O1 -o "${OUT}/clock_pin.dylib" "${HERE}/clock_pin.c"
  PIN=(-e "PS4_FIXED_EPOCH=${EPOCH}" -e "TZ=UTC" -e "DYLD_INSERT_LIBRARIES=${OUT}/clock_pin.dylib")
fi
pt() { arch -x86_64 "${MAC}/PkgTool.Core" "$@"; }
pt_pinned() { arch -x86_64 ${PIN[@]+"${PIN[@]}"} "${MAC}/PkgTool.Core" "$@"; }

build_one() {   # build_one <work dir> <mtime stamp CCYYMMDDhhmm> -> <work>/<CID>.pkg
  local W="$1" STAMP="$2" D="$1/stage" FT
  rm -rf "${W:?}"; mkdir -p "${D}/sce_sys" "${D}/sce_module" "${D}/assets/fonts"
  # icon: the owner's Octoblast icon for the live title, a plain orange placeholder for TEST (never mistaken for the live one)
  if [ "${CH}" = live ]; then
    command -v sips > /dev/null || { echo "make_app_pkg: sips (macOS) is needed to make icon0.png from the Octoblast icon"; exit 1; }
    sips -s format png -z 512 512 "${REPO}/app20/assets/icon/octoblast_icon_source_1024.png" --out "${D}/sce_sys/icon0.png" > /dev/null
    python3 -I "${REPO}/tools/pkg/icon_tool.py" png-strip "${D}/sce_sys/icon0.png" > /dev/null   # no metadata chunks
  else
    python3 -I "${HERE}/make_icon.py" "${D}/sce_sys/icon0.png" 200 110 40
  fi
  # assets (public app assets, as the Switch romfs: background, shadow9, the four TTFs)
  local A="${REPO}/app20/assets" FILES="eboot.bin sce_sys/icon0.png sce_sys/param.sfo" f
  for f in background.png shadow9.png; do
    [ -f "${A}/${f}" ] && { cp "${A}/${f}" "${D}/assets/${f}"; FILES="${FILES} assets/${f}"; }
  done
  for f in "${A}"/fonts/*.ttf; do cp "${f}" "${D}/assets/fonts/"; FILES="${FILES} assets/fonts/$(basename "${f}")"; done
  [ -f "${D}/assets/background.png" ] && [ -f "${D}/assets/fonts/Nunito-Bold.ttf" ] || { echo "make_app_pkg: app20/assets lacks background.png or the fonts"; exit 1; }
  python3 -I "${LIC}" stage ps4 "${D}/LICENSES" --name Octoblast --version "${LIC_VER}" --strict > /dev/null || exit 1   # [3.7 V-LISANS]
  for f in "${D}"/LICENSES/*.txt; do FILES="${FILES} LICENSES/$(basename "${f}")"; done
  # param.sfo (the same entries as make_pkg.sh, profile pacbrew)
  local S="${D}/sce_sys/param.sfo"
  pt sfo_new "${S}" > /dev/null
  pt sfo_setentry "${S}" APP_TYPE --type Integer --maxsize 4 --value 1 > /dev/null
  pt sfo_setentry "${S}" APP_VER --type Utf8 --maxsize 8 --value "${PKG_VER}" > /dev/null
  pt sfo_setentry "${S}" ATTRIBUTE --type Integer --maxsize 4 --value 0 > /dev/null
  pt sfo_setentry "${S}" CATEGORY --type Utf8 --maxsize 4 --value gde > /dev/null
  pt sfo_setentry "${S}" FORMAT --type Utf8 --maxsize 4 --value obs > /dev/null
  pt sfo_setentry "${S}" CONTENT_ID --type Utf8 --maxsize 48 --value "${CID}" > /dev/null
  pt sfo_setentry "${S}" DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0 > /dev/null
  pt sfo_setentry "${S}" SYSTEM_VER --type Integer --maxsize 4 --value 1020 > /dev/null
  pt sfo_setentry "${S}" TITLE --type Utf8 --maxsize 128 --value "${TITLE}" > /dev/null
  pt sfo_setentry "${S}" TITLE_ID --type Utf8 --maxsize 12 --value "${TID}" > /dev/null
  pt sfo_setentry "${S}" VERSION --type Utf8 --maxsize 8 --value "${PKG_VER}" > /dev/null
  for m in libc libSceFios2; do cp "${OO}/src/modules/${m}.prx" "${D}/sce_module/${m}.prx"; done
  python3 -I "${HERE}/check_elf.py" "${ELF}"   # PT_TLS align >= 32 (PS4-1c)
  # eboot.bin: create-fself stores the -in string as the module name, so run it from the ELF's folder with the bare name
  FT="$(mktemp -d)"
  (cd "$(dirname "${ELF}")" && OO_PS4_TOOLCHAIN="${OO}" arch -x86_64 "${MAC}/create-fself-macos" -in="$(basename "${ELF}")" \
      -out="${FT}/app.oelf" --eboot "${D}/eboot.bin" --paid 0x3800000000000035 --authinfo "${AUTHINFO}" > /dev/null)
  rm -rf "${FT:?}"
  python3 -I "${HERE}/check_elf.py" --fself-authinfo "${D}/eboot.bin"
  (cd "${D}" && arch -x86_64 "${MAC}/create-gp4" -out pkg.gp4 --content-id="${CID}" --files "${FILES}" > /dev/null)
  # create-gp4 writes the current time into <volume_ts>, and PkgTool.Core turns it into the package's file-system timestamps (checked
  # PS4-6: with the stage identical, only this field made two packages differ), so it is set to the fixed instant of this channel table
  python3 -I - "${D}/pkg.gp4" "${EPOCH}" <<'PY'
import re, sys, time
p = sys.argv[1]
s = open(p).read()
s = re.sub(r"<volume_ts>[^<]*</volume_ts>", "<volume_ts>%s</volume_ts>" % time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime(int(sys.argv[2]))), s, count=1)
add = "".join('\t<file targ_path="sce_module/%s.prx" orig_path="sce_module/%s.prx" />\n' % (m, m)
              for m in ("libc", "libSceFios2") if "sce_module/%s.prx" % m not in s)
if add:
    s = s.replace("</files>", add + "\t</files>", 1)
# [3.7 V-LISANS] create-gp4 writes a fixed folder list; PkgTool.Core aborts on a file whose folder is not in it
if '<dir targ_name="LICENSES"' not in s:
    if s.count("</rootdir>") != 1:
        sys.exit("make_app_pkg: the gp4 has no <rootdir> to add LICENSES to")
    s = s.replace("</rootdir>", '\t<dir targ_name="LICENSES" />\n\t</rootdir>', 1)
open(p, "w").write(s)
PY
  find "${D}" -exec env TZ=UTC touch -t "${STAMP}" {} +
  mkdir -p "${W}/out"
  (cd "${D}" && pt_pinned pkg_build pkg.gp4 "${W}/out" > /dev/null)
  [ -f "${W}/out/${CID}.pkg" ] || { echo "make_app_pkg: pkg_build produced no ${CID}.pkg"; exit 1; }
}

verify_one() {   # verify_one <work dir>: validate, extract, allow-list the content, check ids
  local W="$1" P="$1/out/${CID}.pkg" X="$1/extract" n
  local val nok other
  val="$(pt pkg_validate "${P}")"
  nok="$(printf '%s\n' "${val}" | grep -c '^\[OK\]' || true)"
  other="$(printf '%s\n' "${val}" | grep '^\[' | grep -vc '^\[OK\]' || true)"
  echo "make_app_pkg: pkg_validate ${nok} [OK], ${other} other"
  [ "${nok}" -gt 0 ] && [ "${other}" -eq 0 ] || { printf '%s\n' "${val}" | grep -v '^\[OK\]' | sed -n 1,10p; echo "make_app_pkg: pkg_validate failed"; exit 1; }
  rm -rf "${X:?}"; mkdir -p "${X}"
  pt pkg_extract "${P}" "${X}" > /dev/null
  # the allow-list: every file of the package's file system, and every package entry, must be one of these (so a ROM, BIOS,
  # firmware or save cannot be inside, whatever the file list above said)
  local bad
  bad="$(cd "${X}" && find . -type f | sed 's|^\./||' | grep -v -E '^uroot/(eboot\.bin|sce_sys/keystone|sce_module/(libc|libSceFios2)\.prx|assets/(background|shadow9)\.png|assets/fonts/[A-Za-z0-9_-]+\.ttf|LICENSES/[A-Za-z0-9_.-]+\.txt)$' || true)"
  if [ -n "${bad}" ]; then echo "make_app_pkg: the package holds files outside the allow-list:"; echo "${bad}"; exit 1; fi
  bad="$(pt pkg_listentries "${P}" | awk 'NR>1 {print $NF}' | grep -v -x -E 'DIGESTS|ENTRY_KEYS|IMAGE_KEY|GENERAL_DIGESTS|METAS|ENTRY_NAMES|LICENSE_DAT|LICENSE_INFO|PSRESERVED_DAT|PARAM_SFO|PLAYGO_CHUNK_DAT|PLAYGO_CHUNK_SHA|PLAYGO_MANIFEST_XML|ICON0_PNG' || true)"
  if [ -n "${bad}" ]; then echo "make_app_pkg: unexpected package entries: ${bad}"; exit 1; fi
  if grep -q . <<< "$(find "${X}" -type f \( -iname '*.nds' -o -iname 'bios*' -o -iname '*.sav' -o -iname 'firmware*' -o -iname '*.srm' \))"; then
    echo "make_app_pkg: a ROM/BIOS/save-like file is in the package"; exit 1; fi
  python3 -I "${LIC}" verify ps4 "${X}/uroot/LICENSES" || { echo "make_app_pkg: the package's licence folder is missing or not the list's"; exit 1; }
  local eb; eb="$(find "${X}" -name eboot.bin | head -1)"
  [ -n "${eb}" ] && cmp -s "${eb}" "${W}/stage/eboot.bin" || { echo "make_app_pkg: eboot.bin in the package differs from the staged one"; exit 1; }
  pt pkg_extractentry "${P}" 9 "${W}/param.sfo.out" > /dev/null
  local sfo; sfo="$(pt sfo_listentries "${W}/param.sfo.out")"
  for n in "TITLE_ID : Utf8(10/12) = ${TID}" "CATEGORY : Utf8(4/4) = gde" "CONTENT_ID : Utf8(37/48) = ${CID}"; do
    grep -qF "${n}" <<< "${sfo}" || { echo "make_app_pkg: param.sfo lacks '${n}'"; exit 1; }
  done
}

build_one "${WORK}" 202611150000
verify_one "${WORK}"
PKG="${OUT}/${CID}.pkg"
cp -p "${WORK}/out/${CID}.pkg" "${PKG}"
rm -rf "${OUT:?}/LICENSES"; mkdir -p "${OUT}/LICENSES"; cp "${WORK}/stage/LICENSES/"*.txt "${OUT}/LICENSES/"   # [3.7 V-LISANS] beside the package
SHA="$(shasum -a 256 "${PKG}" | cut -d' ' -f1)"
printf '%s  %s\n' "${SHA}" "$(basename "${PKG}")" > "${OUT}/${CH}.sha256"
if [ "${REPRO_CHECK:-0}" = 1 ]; then
  sleep 2
  build_one "${WORK}-2" 202611150000   # a fresh stage, another work directory, a later wall clock (the stage mtimes are fixed by the script)
  if cmp -s "${WORK}/out/${CID}.pkg" "${WORK}-2/out/${CID}.pkg"; then
    echo "make_app_pkg: REPRO OK (${CH}): two builds are byte-identical, sha256 ${SHA}"
  else
    echo "make_app_pkg: REPRO FAIL (${CH}): $(cmp -l "${WORK}/out/${CID}.pkg" "${WORK}-2/out/${CID}.pkg" | wc -l) bytes differ"; exit 1
  fi
  [ "${KEEP_WORK:-0}" = 1 ] || rm -rf "${WORK:?}-2"
fi
[ "${KEEP_WORK:-0}" = 1 ] || rm -rf "${WORK:?}"
echo "make_app_pkg: ${CH}: ${PKG} ($(stat -f %z "${PKG}") bytes) sha256 ${SHA}"
