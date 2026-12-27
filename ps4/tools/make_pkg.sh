#!/usr/bin/env bash
# make_pkg.sh <stage-dir> <content-id> <title-id> <title> [elf]: eboot.bin + sce_sys/param.sfo + the fake-signed TEST .pkg.
# <stage-dir> holds sce_sys/icon0.png (python3 -I make_icon.py) and, when [elf] is not given, eboot.bin. Env: PS4_TC
# (toolchains dir), OUT (output dir), PS4_PKG_ROUTE (rosetta, default | vm).
# Stub modules: the toolchain's own OpenOrbis builds of 4-line dummy sources (src/modules/{libc,libSceFios2}; CHANGELOG
# v0.5: "should be placed in sce_module/ in your homebrew's package file") are staged into <stage-dir>/sce_module/ and
# added to pkg.gp4 here. right.sprx (IDC logo for the info screen) is not used.
# TITLE_IDs: TEST = OCTT0000n (data /data/octoblast_test); live will be OCTB0000n (data /data/octoblast).
#
# ROUTE rosetta (default, owner ruling 117): the toolchain's macOS tools create-fself-macos, create-gp4 and PkgTool.Core
#   (bin/macos, x86_64 Mach-O only) run under Rosetta, each through `arch -x86_64`. Nothing else is ever run that way.
#   [elf] (a linked OpenOrbis ELF, e.g. probe_hello.elf) is converted to <stage-dir>/eboot.bin by create-fself-macos
#   (OO_PS4_TOOLCHAIN = the toolchain root, so it finds lib/*.so) and pkg.gp4 is written by create-gp4. No VM, no .NET.
# ROUTE vm (documented fallback; needs no Rosetta): PkgTool.Core.dll (bin/windows) on the arm64 .NET 8 runtime
#   (<TC>/dotnet-rt, roll-forward) and create-fself.exe / create-gp4.exe in the Windows 11 VM (PS4-1 route). The VM steps
#   are NOT run by this script: stage eboot.bin and pkg.gp4 first by hand:
#     create-fself -in=app.elf -out=app.oelf --eboot eboot.bin --paid 0x3800000000000011    (OO_PS4_TOOLCHAIN set)
#     create-gp4 -out pkg.gp4 --content-id=<id> --files "eboot.bin sce_sys/icon0.png sce_sys/param.sfo"
#   then run this script with PS4_PKG_ROUTE=vm and no [elf].
#
# PROFILES (PS4-1c): PKG_PROFILE=plain (default; the PS4-1/1b TEST packages: CATEGORY gd, PAID 0x3800000000000011, no
# authinfo, SYSTEM_VER 0) or PKG_PROFILE=pacbrew (what PacBrew's ps4.cmake add_self/add_pkg and OpenOrbis' samples/piglet
# build, and what the console showed Piglet to need: CATEGORY gde = MINI_APP, FORMAT obs, SYSTEM_VER 1020, PAID
# 0x3800000000000035 and the system AUTHINFO below). Single parts can be overridden: PKG_CATEGORY, PKG_PAID, PKG_AUTHINFO,
# PKG_FORMAT, PKG_SYSVER (e.g. PKG_PROFILE=pacbrew PKG_CATEGORY=gd = "same authority, BIG_APP").
set -euo pipefail
PKG_PROFILE="${PKG_PROFILE:-plain}"
PB_AUTHINFO="000000000000000000000000001C004000FF000000000080000000000000000000000000000000000000008000400040000000000000008000000000000000080040FFFF000000F000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"   # exactly the 272 hex chars (0x88 bytes) of PacBrew ps4.cmake add_self / OpenOrbis samples/piglet
case "${PKG_PROFILE}" in
  plain)   P_CAT=gd;  P_PAID=0x3800000000000011; P_AUTH="";             P_FMT="";    P_SYSVER=0 ;;
  pacbrew) P_CAT=gde; P_PAID=0x3800000000000035; P_AUTH="${PB_AUTHINFO}"; P_FMT=obs; P_SYSVER=1020 ;;
  *) echo "make_pkg: PKG_PROFILE must be plain or pacbrew"; exit 1 ;;
esac
CATEGORY="${PKG_CATEGORY:-${P_CAT}}"; PAID="${PKG_PAID:-${P_PAID}}"; AUTHINFO="${PKG_AUTHINFO-${P_AUTH}}"
# create-fself ignores the hex decode error of an odd/short string and stores a wrong-size auth record (PS4-1c r1: 9 extra
# zeros gave 0x8c instead of 0x88, which the HEN/GoldHEN fake-SELF loader then ignores): require exactly 272 hex chars.
if [ -n "${AUTHINFO}" ]; then
  [ "${#AUTHINFO}" -eq 272 ] && [[ "${AUTHINFO}" =~ ^[0-9A-Fa-f]+$ ]] || { echo "make_pkg: AUTHINFO must be exactly 272 hex characters (0x88 bytes), got ${#AUTHINFO}"; exit 1; }
fi
FORMAT="${PKG_FORMAT-${P_FMT}}"; SYSVER="${PKG_SYSVER:-${P_SYSVER}}"
D="${1:?stage dir}"; CID="${2:?content id}"; TID="${3:?title id}"; TITLE="${4:?title}"; ELF="${5:-}"
TC="${PS4_TC:?toolchains dir}"; OUT="${OUT:?output dir}"; ROUTE="${PS4_PKG_ROUTE:-rosetta}"; PKG_VER="${PKG_VER:-01.01}"   # APP_VER and VERSION of param.sfo
OO="${TC}/openorbis/OpenOrbis/PS4Toolchain"
case "${ROUTE}" in
  rosetta)
    # Rosetta (owner ruling 117) is allowed for exactly these three binaries and nothing else on this project.
    MAC="${OO}/bin/macos"
    [ "$(uname -s)" = Darwin ] || { echo "make_pkg: route rosetta is for macOS (Linux x86_64: run bin/linux tools directly)"; exit 1; }
    pt() { arch -x86_64 "${MAC}/PkgTool.Core" "$@"; }
    fself() { OO_PS4_TOOLCHAIN="${OO}" arch -x86_64 "${MAC}/create-fself-macos" "$@"; }
    gp4() { arch -x86_64 "${MAC}/create-gp4" "$@"; }
    ;;
  vm)
    export DOTNET_ROLL_FORWARD=Major DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
    pt() { "${TC}/dotnet-rt/dotnet" "${OO}/bin/windows/PkgTool.Core.dll" "$@"; }
    [ -z "${ELF}" ] || { echo "make_pkg: route vm takes no [elf] (eboot.bin and pkg.gp4 come from the VM, see the header)"; exit 1; }
    ;;
  *) echo "make_pkg: PS4_PKG_ROUTE must be rosetta or vm"; exit 1 ;;
esac
[ -f "${D}/sce_sys/icon0.png" ] || { echo "make_pkg: ${D}/sce_sys/icon0.png missing (python3 -I make_icon.py)"; exit 1; }
S="${D}/sce_sys/param.sfo"
pt sfo_new "${S}" > /dev/null
pt sfo_setentry "${S}" APP_TYPE --type Integer --maxsize 4 --value 1
pt sfo_setentry "${S}" APP_VER --type Utf8 --maxsize 8 --value "${PKG_VER}"
pt sfo_setentry "${S}" ATTRIBUTE --type Integer --maxsize 4 --value 0
pt sfo_setentry "${S}" CATEGORY --type Utf8 --maxsize 4 --value "${CATEGORY}"
[ -z "${FORMAT}" ] || pt sfo_setentry "${S}" FORMAT --type Utf8 --maxsize 4 --value "${FORMAT}"
pt sfo_setentry "${S}" CONTENT_ID --type Utf8 --maxsize 48 --value "${CID}"
pt sfo_setentry "${S}" DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
pt sfo_setentry "${S}" SYSTEM_VER --type Integer --maxsize 4 --value "${SYSVER}"
pt sfo_setentry "${S}" TITLE --type Utf8 --maxsize 128 --value "${TITLE}"
pt sfo_setentry "${S}" TITLE_ID --type Utf8 --maxsize 12 --value "${TID}"
pt sfo_setentry "${S}" VERSION --type Utf8 --maxsize 8 --value "${PKG_VER}"
MODSRC="${OO}/src/modules"
mkdir -p "${D}/sce_module"
for m in libc libSceFios2; do cp -p "${MODSRC}/${m}.prx" "${D}/sce_module/${m}.prx"; done
if [ "${ROUTE}" = rosetta ]; then
  [ -n "${ELF}" ] && [ -f "${ELF}" ] || { echo "make_pkg: route rosetta needs the linked ELF as 5th argument"; exit 1; }
  ELF="$(cd "$(dirname "${ELF}")" && pwd)/$(basename "${ELF}")"
  python3 -I "$(dirname "$0")/check_elf.py" "${ELF}"   # PT_TLS align >= 32 (PS4-1c), else the eboot's TLS offsets are wrong
  rm -f "${D:?}/eboot.bin" "${D:?}/pkg.gp4"
  # create-fself stores the -in string as the module name (DT_SONAME): pass the bare file name from the ELF's own folder,
  # as the OpenOrbis Makefiles do; an absolute path would make eboot.bin depend on where it was built (+80 bytes seen).
  FT="$(mktemp -d)"
  AI=(); [ -z "${AUTHINFO}" ] || AI=(--authinfo "${AUTHINFO}")
  (cd "$(dirname "${ELF}")" && fself -in="$(basename "${ELF}")" -out="${FT}/app.oelf" --eboot "${D}/eboot.bin" --paid "${PAID}" ${AI[@]+"${AI[@]}"} > /dev/null)
  rm -rf "${FT:?}"
  [ -z "${AUTHINFO}" ] || python3 -I "$(dirname "$0")/check_elf.py" --fself-authinfo "${D}/eboot.bin"   # fake-auth-info record must be 0x88
  (cd "${D}" && gp4 -out pkg.gp4 --content-id="${CID}" --files "eboot.bin sce_sys/icon0.png sce_sys/param.sfo" > /dev/null)
fi
[ -f "${D}/pkg.gp4" ] || { echo "make_pkg: ${D}/pkg.gp4 missing (run create-gp4, see the header)"; exit 1; }
python3 -I - "${D}/pkg.gp4" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
add = "".join('\t<file targ_path="sce_module/%s.prx" orig_path="sce_module/%s.prx" />\n' % (m, m)
              for m in ("libc", "libSceFios2") if "sce_module/%s.prx" % m not in s)
if add:
    s = s.replace("</files>", add + "\t</files>", 1)
    open(p, "w").write(s)
PY
mkdir -p "${OUT}"
(cd "${D}" && pt pkg_build pkg.gp4 "${OUT}")
pt pkg_validate "${OUT}/${CID}.pkg" | tail -4
