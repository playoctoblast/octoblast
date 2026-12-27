#!/usr/bin/env python3
"""v3_audit.py: content audit of the public v3 ("Octoblast") packages (docs/V3_PKG.md).

v3 is the public line: a package must hold no ROM, no BIOS or firmware, no save or other per-user file, no key
material and no server address, and its user-visible metadata must not carry Nintendo or Konami names. This script
checks a package (a folder, an .app bundle, a .zip, a .tar.gz or a single file; archives and the Switch NRO's RomFS are
opened recursively) and exits 1 when any rule fails. The packaging scripts run it before they publish a v3 package;
`tools/pkg/build_v3_packages.sh audit` runs it over the whole output folder.

  python3 -I tools/pkg/v3_audit.py [options] PATH...
  python3 -I tools/pkg/v3_audit.py --selftest SCRATCH_DIR

Rules (FAIL = exit 1):
  ROM-NAME      a ROM file type (.nds .srl .dsi .ids)
  ROM-HEADER    an NDS cartridge header anywhere inside any file (logo CRC 0xCF56 + valid header CRC-16)
  ROM-SHA1      a file whose SHA-1 is the game ROM's
  ROM-SIZE      a file of the ROM's size (full or trimmed), a power-of-two size >= 8 MiB, or an unknown type >= 4 MiB
  ROM-EMBED     (with --rom) a slice of the ROM inside any file
  BIOS-NAME     bios7*/bios9*/biosdsi*/firmware*/nand* dump names, or any .bin/.rom file
  BIOS-SHA1     a file whose SHA-1 is bios7, bios9 or the owner's firmware
  BIOS-SIZE     an unknown binary of a BIOS, firmware or DS save size (4/16/64/128/256/512 KiB)
  BIOS-EMBED    (with --bios-dir) a slice of a real BIOS or firmware inside any file
  SAVE          save, savestate and replay files (.sav .dsv .state .mln .blt2rep ...), saves/ folders
  USERFILE      per-user files: settings, key maps, logs, performance logs, crash logs, session markers
  KEY-NAME      key files by name (prod.keys, title.keys, *.pem, *.key, id_rsa*, id_ed25519*, *.p12, ...)
  KEY-TEXT      key material by content (PEM/OpenSSH private keys, SSH public keys, Switch key-file lines, tokens)
  NSP           installable console content (.nsp .nsz .xci .nca .tik): a forwarder made with console keys never ships
  ADDR          a server address (BLT2_VPS_ADDR, --addr, or the local forbidden list) whole, ASCII or UTF-16LE
  ADDR-PIECE    an 8-byte piece of a server IPv4 address (x86_64 may store literals as immediates)
  ADDR-PORT     any "<IPv4>:26700" / ":26790" literal (RFC 5737 documentation ranges and loopback allowed)
  ADDR-SOURCE   no server address to check against (pass --no-addr to accept that explicitly)
  BRAND-META    Nintendo/Konami names in user-visible metadata: Info.plist strings, the NRO's NACP, the exe's
                VERSIONINFO and manifest
  BRAND-PATH    Nintendo/Konami names in a file or folder name of the package
  BRAND-EXPECT  (with --expect-brand) the metadata does not carry the expected public name
  DOC-INTERNAL  internal documents (any .md except --allow-doc names, docs/ folders)
  OS-JUNK       __MACOSX, ._*, .DS_Store, Thumbs.db, desktop.ini, VCS folders
  SYMLINK       a symbolic link that is absolute or leaves the package
  SD-REPLACE    a layout that makes the player copy a FOLDER onto the SD card: a Switch NRO below the top of the package
                (in a folder of a zip/tar, or in a subfolder of an audited folder) or an archive with a top-level SD-card
                folder (switch/, atmosphere/, bootloader/, config/, emummc/, nintendo/). Unzipped or dragged onto the card,
                a Mac's Finder offers "Replace" and deletes the card's folder of that name (saves, BIOS, ROM, homebrew;
                the 2.2.1 lesson, ACIK_ISLER PKG-2(b)). A Switch package is one file at the zip root.
  LICENCE       [3.7 V-LISANS] a program of ours without its complete licence folder LICENSES (README.txt with the source address,
                the GPL text, THIRD_PARTY_NOTICES.txt; with the server program also the AGPL text and RUST-CRATES.txt). Where:
                Mac .app Contents/Resources/LICENSES, iOS .app LICENSES, Windows beside blt2.exe, the Switch NRO's
                romfs:/LICENSES, Android assets/LICENSES, the server kit's top folder, a PS4 .pkg (its body cannot be opened)
                the folder beside it. With tools/licences/licences.py next to this script the texts must equal the list's.
                A component whose text is still missing is a FAIL for the live set, a WARN otherwise.
  PARSE         a zip, tar, NRO, plist or PE resource table that cannot be read
  BUILD-PATH    [SEC-7, SEC1-18] the build machine's user name inside a binary: /Users/<name>/, /home/<name>/ or
                C:\\Users\\<name>\\ (a build path such as /Users/<name>/.../teakra/src/x.cpp or ~/.cargo/registry). A FAIL
                for the LIVE package set (--expect-brand Octoblast --expect-exact) and with --build-path fail; a WARN
                otherwise (TEST packages, --build-path warn). Third-party prebuilt libraries are never counted: the CI
                account "runner" (the SDL2 dylib) and the devkitPro maintainer "davem" (newlib and SDL2 inside every NRO).
                The cure is in the build: -ffile-prefix-map, cargo --remap-path-prefix (docs/v35/SEC-7.md).
  APK-*         [AND-14-HAZIRLIK] for an Android APK (a zip with AndroidManifest.xml + classes.dex; --apk-channel live|test,
                --apk-signature any|required|absent, --expect-room-static HEX, --expect-room-policy WORD, --apk-abi, --require-apk):
                APK-ID (application id of the channel), APK-CHANNEL (manifest channel), APK-DEBUGGABLE (live: no; TEST: yes),
                APK-BACKUP (allowBackup false), APK-CLEARTEXT, APK-PERMISSION (the documented list of AND-SEC only, no dangerous
                one; WRITE_EXTERNAL_STORAGE only with maxSdkVersion <= 28), APK-COMPONENT (one exported activity, no
                service/receiver/alias, no exported provider), APK-SDK (minSdk 26, targetSdk <= 36), APK-ABI (arm64-v8a only, libmain + libSDL2), APK-ENTRY (only manifest, dex, resources, lib, the
                fonts and background), APK-ROOM (libmain.so carries the desktop room static and policy), APK-TESTMARK (no TEST-only
                strings in the live libmain.so), APK-LABEL (app name), APK-SIGNATURE (required / absent), APK-DEBUGKEY (live signed
                with a debug / throw-away key), APK-NONE. ROM/BIOS/save/key/address/build-path rules run on every member.
Warnings (reported, never fail): BRAND-TEXT (names in text files), BRAND-BIN (names inside binaries), ABBR ("blt2"
in user-visible names), EMAIL (personal mail domains); BUILD-PATH where it is not a FAIL (see above).

The script never prints a server address or a local forbidden string; findings name them by number.
Standard library only; run it with `python3 -I`.
"""

import argparse
import hashlib
import io
import json
import os
import plistlib
import random
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import zipfile

# ---------------------------------------------------------------------------------------------------------------------
# Constants (hashes and sizes only; never the content of a ROM, BIOS or firmware)

BIOS_SHA1 = {
    "24f67bdea115a2c847c8813a262502ee1607b7df": "DS ARM7 BIOS (bios7.bin)",
    "bfaac75f101c135e32e2aaf541de6b1be4c8c62d": "DS ARM9 BIOS (bios9.bin)",
    "1cf9e67c2c703bb9961bbcdd39cd2c7e319a803b": "the owner's DS firmware (firmware.bin)",
}
ROM_SHA1 = {
    "a6818fae967e9b9651e52d2a3ffa71d048f8a0e1": "the game ROM (Europe, full)",
}
ROM_SIZES = {67108864: "full", 42635656: "trimmed"}
BIOS_SIZES = {4096: "bios9", 16384: "bios7", 65536: "DSi bios7/9 or a save", 131072: "firmware or a save",
              262144: "firmware or a save", 524288: "firmware or a save"}
NDS_LOGO_CRC = 0xCF56
# Regions of a real BIOS that melonDS's open-source FreeBIOS (melonDS src/FreeBIOS_Data.h, BSD licence, embedded in
# every build of the app) carries too: the ARM7 BIOS's sound tables (SWI GetPitchTable/GetVolumeTable data). 19 of the
# real bios7's high-entropy 64-byte windows in 0x3480-0x3D40 equal FreeBIOS bytes (docs/V3_PKG.md, PKG-6), so the
# embedded search does not probe there; it would flag every package.
BIOS_SHARED_WITH_FREEBIOS = {"24f67bdea115a2c847c8813a262502ee1607b7df": [(0x3400, 0x3E00)]}

BRAND_RE = re.compile(r"nintendo|konami|hudson|bomber\s*man|bomberland|land\s*touch|任天堂|コナミ|ボンバーマン",
                      re.IGNORECASE)
BRAND_RE_B = re.compile(rb"(?i)nintendo|konami|hudson|bomber ?man|bomberland|land ?touch")
ABBR_RE = re.compile(r"blt2", re.IGNORECASE)

ROM_EXT = (".nds", ".srl", ".dsi", ".ids")
NSP_EXT = (".nsp", ".nsz", ".xci", ".xcz", ".nca", ".tik")
SAVE_EXT = (".sav", ".dsv", ".srm", ".state", ".mln", ".blt2rep", ".sav.bak", ".bak", ".trace", ".dump", ".ramdump")
SAVE_RE = re.compile(r"\.ml[0-9]$|\.ds[0-9]$|^blt2_slot\d", re.IGNORECASE)
USER_FILES = {"launcher_settings.json", "input_config.json", "keys.txt", "stderr.txt", "stdout.txt",
              "blt2-session.marker", "generated-identity.bin", "app20.log", "crash.log", "crash.txt",
              "settings.json", "voice_settings.json"}
USER_RE = re.compile(r"^performance-.*\.jsonl$|-coverage-.*\.json$|\.log$|\.jsonl$", re.IGNORECASE)
# [E-FREEBIOS] ruling 283: the only DS BIOS in a package is melonDS's open-source FreeBIOS (melonDS src/FreeBIOS_Data.h,
# made from melonDS freebios/: Copyright (c) 2013, Gilead Kutnick (Exophase, the DraStic BIOS); BSD 2-Clause licence, see
# melonDS freebios/drastic_bios_readme.txt). The audit names it: probes of the NTR arm9/arm7 arrays are looked up in every
# executable and reported as FREEBIOS lines (info, never a failure); a real BIOS still fails BIOS-SHA1 / BIOS-EMBED.
FREEBIOS_LICENSE = "melonDS FreeBIOS (DraStic BIOS by Gilead Kutnick, (c) 2013), BSD 2-Clause"
FREEBIOS_DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "melonDS-2.0", "src", "FreeBIOS_Data.h")


def freebios_arrays(path):
    """{name: bytes} of the NTR arrays of melonDS's FreeBIOS_Data.h (a C source of hex literals; open-source data)"""
    out = {}
    try:
        txt = open(path, encoding="utf-8", errors="replace").read()
    except OSError:
        return out
    for name in ("bios_ntr_arm9", "bios_ntr_arm7"):
        m = re.search(r"unsigned char %s\[\] = \{([^}]*)\}" % name, txt)
        if m:
            out[name] = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", m.group(1)))
    return out


USER_DIRS = {"saves", "logs", "replays", "recordings", "bios", "screenshots"}
BIOS_NAME_RE = re.compile(r"^(bios7|bios9|biosdsi|biosnds|bios_?arm[79]|firmware|nand)[^/]*$|\.(bin|rom)$",
                          re.IGNORECASE)
KEY_NAME_RE = re.compile(r"^(prod|title|dev|console)\.keys$|\.(pem|key|p12|pfx|jks|keystore|ppk|asc|gpg)$|"
                         r"^id_(rsa|dsa|ecdsa|ed25519)(\.pub)?$|^(authorized_keys|known_hosts|\.netrc|\.env)$",
                         re.IGNORECASE)
JUNK_NAMES = {".ds_store", "thumbs.db", "desktop.ini", "__macosx", ".git", ".svn", ".hg", ".gitignore"}
INTERNAL_DOCS = {"claude.md", "plan.md", "acik_isler.md", "devir_notu.md", "memory.md", "v3_is_listesi.md",
                 "agents.md", "repo_manifest.md"}
DEFAULT_ALLOW_DOC = {"sunucu_kurulum.md"}
# [v3 zipfix] SD-card root folders (SD-REPLACE): an archive holding one makes the player put a folder onto the card
SD_ROOT_DIRS = {"switch", "atmosphere", "bootloader", "config", "emummc", "nintendo"}
# key material by content; written so that tools/repo/check_clean.sh does not match this file itself
KEY_TEXT = [
    ("PEM or PGP private key", re.compile(rb"-----BEGIN [A-Z0-9 ]{0,40}PRIVATE KEY(?: BLOCK)?-----")),
    ("SSH public key", re.compile(rb"ssh-(?:ed25519|rsa|dss|ecdsa-sha2-nistp[0-9]{3}) AAAA[0-9A-Za-z+/]{20,}")),
    ("Switch key-file line", re.compile(
        rb"(?m)^[ \t]*(?:header_key|master_key_[0-9a-f]{2}|key_area_key_(?:application|ocean|system)_[0-9a-f]{2}|"
        rb"titlekek_[0-9a-f]{2}|package2_key_[0-9a-f]{2}|eticket_rsa_kek[a-z_]*|tsec_root_key_[0-9a-f]{2})"
        rb"[ \t]*=[ \t]*[0-9a-fA-F]{32,}")),
    ("AWS access key id", re.compile(rb"(?<![A-Z0-9])AKIA[0-9A-Z]{16}(?![A-Z0-9])")),
    ("GitHub token", re.compile(rb"\bgh[pousr]_[A-Za-z0-9]{36,}|\bgithub_pat_[A-Za-z0-9_]{40,}")),
    ("Slack token", re.compile(rb"\bxox[abprs]-[A-Za-z0-9-]{10,}")),
    ("DigitalOcean token", re.compile(rb"\bdo[opr]_v1_[a-f0-9]{64}")),
]
ADDR_PORT_RE = re.compile(rb"(?<![0-9.])([0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}):(?:26700|26790)(?![0-9])")
DOC_ADDR_RE = re.compile(rb"^(?:192\.0\.2|198\.51\.100|203\.0\.113|127\.[0-9]+\.[0-9]+)\.")
IPV4_RE = re.compile(r"^[0-9]{1,3}(?:\.[0-9]{1,3}){3}$")
# [SEC-7] the user name behind a build path: /Users/<name>/ (macOS), /home/<name>/ (Linux), C:\Users\<name>\ (Windows, either slash)
BUILD_PATH_RE = re.compile(rb"(?:/Users/|/home/|[A-Za-z]:[\\/]Users[\\/])([A-Za-z0-9._-]{1,32})[\\/]")
# never counted: not our build machine. "runner" = GitHub's hosted CI account (the prebuilt SDL2 dylib), "davem" = the devkitPro
# maintainer whose prebuilt newlib/SDL2 packages end up in every Switch NRO (/home/davem/...), plus generic profile names
BUILD_PATH_GENERIC = {"runner", "davem", "shared", "public", "default", "all users"}
LIVE_BRAND = "Octoblast"
EMAIL_RE = re.compile(rb"[A-Za-z0-9._%+-]{1,64}@(?:gmail|googlemail|icloud|me|hotmail|outlook|live|yahoo|yandex|proton)"
                      rb"\.(?:com|me)\b")

TEXT_MAX = 4 << 20

# ---------------------------------------------------------------------------------------------------------------------
# Small binary helpers


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


_CRC_TAB = []
for _i in range(256):
    _c = _i
    for _ in range(8):
        _c = (_c >> 1) ^ 0xA001 if _c & 1 else _c >> 1
    _CRC_TAB.append(_c)


def crc16(data, crc=0xFFFF):
    """CRC-16 of the NDS cartridge header (poly 0xA001 reflected, init 0xFFFF)."""
    tab = _CRC_TAB
    for b in data:
        crc = (crc >> 8) ^ tab[(crc ^ b) & 0xFF]
    return crc


def nds_headers(data):
    """Offsets of every NDS cartridge header inside data (logo CRC field 0xCF56, the logo's CRC-16 equals it, and the
    header CRC-16 at 0x15E is valid)."""
    out = []
    pat = struct.pack("<H", NDS_LOGO_CRC)
    i = data.find(pat, 0x15C)
    while i != -1:
        h = i - 0x15C
        if h + 0x160 <= len(data) and crc16(data[h + 0xC0:h + 0x15C]) == NDS_LOGO_CRC \
                and crc16(data[h:h + 0x15E]) == u16(data, h + 0x15E):
            out.append(h)
        i = data.find(pat, i + 1)
    return out


PS4_PKG_ID_RE = re.compile(rb"^[A-Z]{2}[0-9]{4}-[A-Z0-9]{9}_[0-9]{2}-[A-Z0-9]{16}$")


def ps4_pkg_content_id(data):
    """[3.7 U-ARAC, A-139 (2)] the content id of a PS4 .pkg (magic 7F 'CNT' at 0, the 36-character id at 0x40, the header's
    big-endian total size field at 0x2C...: only the magic and the id are required), or None when data is not one.
    The container's body is encrypted and cannot be opened; the audit therefore applies every rule that works on raw bytes
    (ROM header, hashes, probes, key text, addresses) and only skips the ROM-SIZE guesses (see audit_blob)."""
    if len(data) < 0x70 or data[:4] != b"\x7fCNT":
        return None
    cid = data[0x40:0x64]
    return cid.decode("ascii") if PS4_PKG_ID_RE.match(cid) else None


def kind_of(data):
    """A coarse file type from the magic bytes."""
    head = data[:16]
    if head[:4] in (b"\xfe\xed\xfa\xce", b"\xfe\xed\xfa\xcf", b"\xce\xfa\xed\xfe", b"\xcf\xfa\xed\xfe",
                    b"\xca\xfe\xba\xbe", b"\xbe\xba\xfe\xca"):
        return "macho"
    if head[:2] == b"MZ":
        return "pe"
    if head[:4] == b"\x7fELF":
        return "elf"
    if ps4_pkg_content_id(data) is not None:   # [3.7 U-ARAC, A-139 (2)] a PS4 .pkg container
        return "ps4pkg"
    if len(data) >= 0x14 and data[0x10:0x14] == b"NRO0":
        return "nro"
    if head[:4] == b"PK\x03\x04" or head[:4] == b"PK\x05\x06":
        return "zip"
    if head[:2] == b"\x1f\x8b":
        return "gzip"
    if head[:8] == b"\x89PNG\r\n\x1a\n":
        return "png"
    if head[:4] in (b"\x00\x01\x00\x00", b"OTTO", b"true", b"ttcf"):
        return "font"
    if head[:6] == b"bplist":
        return "plist"
    if head[:3] == b"\xff\xd8\xff":
        return "jpeg"
    # [v3 r-host] a Mac icon (Contents/Resources/AppIcon.icns of the v3 bundle, PLAN 8.1 ruling 80): "icns" + its own length
    if head[:4] == b"icns" and len(data) >= 8 and struct.unpack(">I", data[4:8])[0] == len(data):
        return "icns"
    if b"\x00" not in data[:8000] and len(data) <= TEXT_MAX:
        return "text"
    return "unknown"


# ---------------------------------------------------------------------------------------------------------------------
# Metadata parsers: PE resources (VERSIONINFO, manifest), NRO assets (NACP, RomFS), plists


def pe_resources(data):
    """[(path, blob)] of the PE resource tree (path = [type, name, lang]); None when data is not a PE."""
    if len(data) < 0x40 or data[:2] != b"MZ":
        return None
    e = u32(data, 0x3C)
    if e + 24 > len(data) or data[e:e + 4] != b"PE\0\0":
        return None
    coff = e + 4
    nsec, optsz = u16(data, coff + 2), u16(data, coff + 16)
    opt = coff + 20
    magic = u16(data, opt)
    if magic == 0x20B:
        dd = opt + 112
    elif magic == 0x10B:
        dd = opt + 96
    else:
        return None
    if u32(data, dd - 4) < 3:
        return []
    rsrc_rva, rsrc_size = u32(data, dd + 16), u32(data, dd + 20)
    if rsrc_rva == 0 or rsrc_size == 0:
        return []
    secs = []
    for k in range(nsec):
        s = opt + optsz + 40 * k
        vsize, va, rawsize, rawptr = struct.unpack_from("<IIII", data, s + 8)
        secs.append((va, max(vsize, rawsize), rawptr, rawsize))

    def rva2off(rva):
        for va, sz, rp, rs in secs:
            if va <= rva < va + sz and rva - va < rs:
                return rp + (rva - va)
        return None

    base = rva2off(rsrc_rva)
    if base is None:
        return []
    out, seen = [], set()

    def walk(off, level, path):
        if off in seen or level > 3 or base + off + 16 > len(data):
            return
        seen.add(off)
        named, ids = struct.unpack_from("<HH", data, base + off + 12)
        for k in range(named + ids):
            name, ptr = struct.unpack_from("<II", data, base + off + 16 + 8 * k)
            key = name if not name & 0x80000000 else "name@%x" % (name & 0x7FFFFFFF)
            if ptr & 0x80000000:
                walk(ptr & 0x7FFFFFFF, level + 1, path + [key])
            else:
                drva, dsize = struct.unpack_from("<II", data, base + ptr)
                doff = rva2off(drva)
                if doff is not None:
                    out.append((path + [key], data[doff:doff + dsize]))

    walk(0, 0, [])
    return out


def vs_strings(blob):
    """{key: value} of every String in a VS_VERSIONINFO blob (all StringTables)."""
    out = {}

    def node(off, end_limit, depth):
        if depth > 6 or off + 6 > min(len(blob), end_limit):
            return off + 6
        wlen, wvlen, wtype = struct.unpack_from("<HHH", blob, off)
        if wlen < 6:
            return off + 6
        end = min(off + wlen, len(blob))
        p = off + 6
        k = p
        while k + 1 < end and blob[k:k + 2] != b"\0\0":
            k += 2
        key = blob[p:k].decode("utf-16le", "replace")
        p = (k + 2 + 3) & ~3
        if key in ("VS_VERSION_INFO", "StringFileInfo", "VarFileInfo") or (depth == 2 and len(key) == 8):
            if key == "VS_VERSION_INFO":
                p = (p + wvlen + 3) & ~3          # the binary VS_FIXEDFILEINFO
            while p + 6 <= end:
                q = node(p, end, depth + 1)
                p = (q + 3) & ~3
        elif wtype == 1 and wvlen and key != "Translation":
            out[key] = blob[p:end].decode("utf-16le", "replace").split("\0")[0]
        return end

    node(0, len(blob), 0)
    return out


def nro_assets(data):
    """(nacp bytes or None, romfs bytes or None) of a homebrew NRO."""
    if len(data) < 0x80 or data[0x10:0x14] != b"NRO0":
        return None, None
    a = u32(data, 0x18)
    if a + 0x38 > len(data) or data[a:a + 4] != b"ASET":
        return None, None
    _io, _isz, n_off, n_sz, r_off, r_sz = struct.unpack_from("<QQQQQQ", data, a + 8)
    nacp = data[a + n_off:a + n_off + n_sz] if n_sz else None
    romfs = data[a + r_off:a + r_off + r_sz] if r_sz else None
    return nacp, romfs


def nacp_fields(nacp):
    """[(language index, name, author)] of the non-empty NACP title entries, and the display version."""
    titles = []
    for k in range(16):
        e = nacp[k * 0x300:(k + 1) * 0x300]
        if len(e) < 0x300:
            break
        name = e[:0x200].split(b"\0")[0].decode("utf-8", "replace")
        author = e[0x200:0x300].split(b"\0")[0].decode("utf-8", "replace")
        if name or author:
            titles.append((k, name, author))
    ver = nacp[0x3060:0x3070].split(b"\0")[0].decode("utf-8", "replace") if len(nacp) >= 0x3070 else ""
    return titles, ver


def romfs_files(rom):
    """[(path, data)] of a RomFS image (the NRO's)."""
    if len(rom) < 0x50:
        raise ValueError("RomFS header too short")
    (hsize, _dho, _dhs, dt_off, dt_sz, _fho, _fhs, ft_off, ft_sz, data_off) = struct.unpack_from("<10Q", rom, 0)
    if hsize != 0x50 or dt_off + dt_sz > len(rom) or ft_off + ft_sz > len(rom):
        raise ValueError("bad RomFS header")
    dirs = {}
    p = 0
    while p + 0x18 <= dt_sz:
        parent, _sib, _cd, _cf, _hn, nlen = struct.unpack_from("<IIIIII", rom, dt_off + p)
        dirs[p] = (parent, rom[dt_off + p + 0x18:dt_off + p + 0x18 + nlen].decode("utf-8", "replace"))
        p += 0x18 + ((nlen + 3) & ~3)

    def dpath(off):
        parts, guard = [], 0
        while off in dirs and off != 0 and guard < 64:
            parent, name = dirs[off]
            parts.append(name)
            off, guard = parent, guard + 1
        return "/".join(reversed(parts))

    out = []
    p = 0
    while p + 0x20 <= ft_sz:
        parent, _sib, foff, fsz, _hn, nlen = struct.unpack_from("<IIQQII", rom, ft_off + p)
        name = rom[ft_off + p + 0x20:ft_off + p + 0x20 + nlen].decode("utf-8", "replace")
        d = dpath(parent)
        out.append(((d + "/" if d else "") + name, rom[data_off + foff:data_off + foff + fsz]))
        p += 0x20 + ((nlen + 3) & ~3)
    return out


def plist_strings(obj, path=""):
    """[(key path, string)] of every string in a parsed plist."""
    out = []
    if isinstance(obj, dict):
        for k, v in obj.items():
            out += plist_strings(v, path + "/" + str(k))
    elif isinstance(obj, (list, tuple)):
        for k, v in enumerate(obj):
            out += plist_strings(v, "%s[%d]" % (path, k))
    elif isinstance(obj, str):
        out.append((path, obj))
    return out


# ---------------------------------------------------------------------------------------------------------------------
# [AND-14-HAZIRLIK] Android APK rule (APK-*): the binary manifest (AXML) reader and the constants; standard library only, no SDK

# the permissions the live app may ask for (docs/v35/AND-SEC.md section 3). The list lives in android/tools/andsec_apk_check.py
# (ALLOWED_PERMISSIONS); this copy is the fallback when that file is not next to this checkout, and the self-test fails if the two differ.
APK_PERMISSIONS = {
    "android.permission.INTERNET", "android.permission.VIBRATE", "android.permission.ACCESS_NETWORK_STATE",
    "android.permission.ACCESS_WIFI_STATE", "android.permission.CHANGE_WIFI_MULTICAST_STATE",
    "android.permission.WAKE_LOCK", "android.permission.RECORD_AUDIO", "android.permission.WRITE_EXTERNAL_STORAGE",
}
# [3.7 S-PAKET] the one dangerous permission an APK may ask for, and only with android:maxSdkVersion at most this: on Android 8 / 9 a finished
# video needs it for the gallery (P-GALERI); from Android 10 on the system then never grants or shows it. Without the limit it is a FAIL.
APK_DANGEROUS_UP_TO = {"android.permission.WRITE_EXTERNAL_STORAGE": 28}
APK_LIVE_ID = "com.octoblast.app"
APK_TEST_ID_PREFIX = "com.octoblast.app.test"
APK_MAX_TARGET_SDK = 36   # Android 17 (targetSdk 37) adds the local-network prompt (AND-8)
# the only things an Octoblast APK holds (name rules; the generic ROM/BIOS/save/key/address rules run on every member as well)
APK_ENTRY_RE = re.compile(r"^(AndroidManifest\.xml|classes[0-9]*\.dex|resources\.arsc|res/[^/]+/[^/]+|"
                          r"lib/[a-z0-9_-]+/lib[A-Za-z0-9_+.-]+\.so|assets/octoblast_assets\.txt|assets/LICENSES/[A-Za-z0-9_.-]+\.txt|"
                          r"assets/assets/(fonts/[A-Za-z0-9_.-]+\.ttf|background\.png)|META-INF/[A-Za-z0-9_.-]+)$")
APK_TEST_MARKS = (b"octoblast_test_env.txt", b"automation: app port")   # TEST-only strings of libmain.so (AND-SEC)
APK_DEBUG_CERT_MARKS = (b"throwaway debug key", b"Android Debug")
APK_DANGEROUS = ("READ_EXTERNAL_STORAGE", "WRITE_EXTERNAL_STORAGE", "MANAGE_EXTERNAL_STORAGE", "CAMERA", "ACCESS_FINE_LOCATION",
                 "ACCESS_COARSE_LOCATION", "READ_PHONE_STATE", "READ_CONTACTS", "SYSTEM_ALERT_WINDOW", "REQUEST_INSTALL_PACKAGES",
                 "BLUETOOTH_CONNECT", "BLUETOOTH_SCAN")


def apk_permissions_from_andsec():
    """The permission list of android/tools/andsec_apk_check.py (read as text, never imported), or None if the file is absent."""
    here = os.path.dirname(os.path.abspath(__file__))
    p = os.path.join(here, "..", "..", "android", "tools", "andsec_apk_check.py")
    try:
        import ast
        tree = ast.parse(open(p, encoding="utf-8").read())
    except (OSError, SyntaxError):
        return None
    for node in tree.body:
        if isinstance(node, ast.Assign) and any(getattr(t, "id", "") == "ALLOWED_PERMISSIONS" for t in node.targets):
            try:
                return set(ast.literal_eval(node.value).keys())
            except (ValueError, AttributeError):
                return None
    return None


def _axml_string_pool(b, o):
    """One RES_STRING_POOL chunk at offset o -> list of str."""
    _t, hs, size, n, _ns, flags, sstart, _ystart = struct.unpack_from("<HHIIIIII", b, o)
    utf8 = bool(flags & 0x100)
    offs = struct.unpack_from("<%dI" % n, b, o + hs)
    base = o + sstart
    out = []
    for so in offs:
        p = base + so
        if utf8:
            ln = b[p]
            p += 1
            if ln & 0x80:
                p += 1
            bl = b[p]
            p += 1
            if bl & 0x80:
                bl = ((bl & 0x7F) << 8) | b[p]
                p += 1
            out.append(b[p:p + bl].decode("utf-8", "replace"))
        else:
            ln = struct.unpack_from("<H", b, p)[0]
            p += 2
            if ln & 0x8000:
                ln = ((ln & 0x7FFF) << 16) | struct.unpack_from("<H", b, p)[0]
                p += 2
            out.append(b[p:p + 2 * ln].decode("utf-16le", "replace"))
    return out


def parse_axml(b):
    """Android binary XML -> a tree {'tag', 'attrs': {name: value}, 'children': []} (the root's child is <manifest>).
    Attribute names are the plain names (namespaces dropped): booleans are True/False, integers ints, strings str."""
    if len(b) < 8 or struct.unpack_from("<H", b, 0)[0] != 0x0003:
        raise ValueError("not a binary XML document")
    total = min(struct.unpack_from("<I", b, 4)[0], len(b))
    pool = []
    root = {"tag": "#root", "attrs": {}, "children": []}
    stack = [root]
    o = 8
    while o + 8 <= total:
        t, hs, size = struct.unpack_from("<HHI", b, o)
        if size < 8 or o + size > len(b):
            raise ValueError("chunk at 0x%x runs past the file" % o)
        if t == 0x0001:
            pool = _axml_string_pool(b, o)
        elif t == 0x0102:
            ns, name, _as, asz, cnt = struct.unpack_from("<IIHHH", b, o + 16)
            node = {"tag": pool[name], "attrs": {}, "children": []}
            ao = o + 16 + _as
            for i in range(cnt):
                _ans, an, raw, _vs, _r0, dt, data = struct.unpack_from("<IIIHBBI", b, ao + i * asz)
                if dt == 0x03:
                    v = pool[data] if data < len(pool) else ""
                elif dt == 0x12:
                    v = data != 0
                elif dt in (0x10, 0x11):
                    v = data
                elif dt == 0x01:
                    v = "@0x%08x" % data
                else:
                    v = "(type 0x%x)0x%08x" % (dt, data)
                node["attrs"][pool[an]] = v
            stack[-1]["children"].append(node)
            stack.append(node)
        elif t == 0x0103:
            if len(stack) > 1:
                stack.pop()
        o += size
    return root


def axml_find(node, tag):
    out = []
    for c in node["children"]:
        if c["tag"] == tag:
            out.append(c)
        out += axml_find(c, tag)
    return out


# ---------------------------------------------------------------------------------------------------------------------
# The audit


LICENSES = "LICENSES"
SERVER_ELF_RE = re.compile(r"^(octoblast|blt2)-server\.x86_64-linux-musl$")


def licences_module():
    """tools/licences/licences.py (None in a signing kit, which carries this script alone)"""
    p = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "licences", "licences.py")
    if not os.path.isfile(p):
        return None
    import importlib.util
    spec = importlib.util.spec_from_file_location("octoblast_licences", p)
    m = importlib.util.module_from_spec(spec)
    keep, sys.dont_write_bytecode = sys.dont_write_bytecode, True
    try:
        spec.loader.exec_module(m)
    finally:
        sys.dont_write_bytecode = keep
    return m


def licence_problems(files, product, module=None):
    """(problems, components without a text) of a licence folder {name: bytes}. Works without the list (MODULE None)."""
    server = product in ("mac", "windows", "server")
    need = ["README.txt", "THIRD_PARTY_NOTICES.txt"] + ([] if product == "server" else ["LICENSE-GPL-3.0.txt"]) + (
        ["LICENSE-AGPL-3.0.txt", "RUST-CRATES.txt"] if server else [])
    bad = ["no %s" % n for n in need if n not in files]
    t = {n: b.decode("utf-8", "replace") for n, b in files.items()}
    for n, head in (("LICENSE-GPL-3.0.txt", "GNU GENERAL PUBLIC LICENSE"), ("LICENSE-AGPL-3.0.txt", "GNU AFFERO GENERAL PUBLIC LICENSE")):
        if n in t and n in need and not (head in t[n][:200] and "END OF TERMS AND CONDITIONS" in t[n] and len(t[n]) > 30000):
            bad.append("%s is not the full licence text" % n)
    notices = t.get("THIRD_PARTY_NOTICES.txt", "")
    if notices:
        m = re.search(r"(?m)^components: ([0-9]+)$", notices)
        n = len(re.findall(r"(?m)^Licence:   \S", notices))
        if "(%s)" % product not in notices.split("\n", 1)[0]:
            bad.append("THIRD_PARTY_NOTICES.txt is not the %s one" % product)
        if not m or int(m.group(1)) != n or n < 2 or not notices.endswith("End of the notices.\n"):
            bad.append("THIRD_PARTY_NOTICES.txt is cut or incomplete")
    if "README.txt" in t and not re.search(r"(?m)^Source code: https://\S+$", t["README.txt"]):
        bad.append("README.txt does not say where the source code is")
    if module is not None and not bad:
        bad += module.differences(module.load(), product, t)
    return bad, re.findall(r"\[The licence text is not in this file: (.*)\.\]", notices)


class Audit:
    def __init__(self, cfg):
        self.lic = {}            # [3.7 V-LISANS] licence folder -> {file name: bytes}
        self.lic_need = {}       # licence folder -> (product, the program that needs it)
        self.cfg = cfg
        self.findings = []     # (level, rule, where, detail)
        self._seen = set()
        self.top = []          # (path, size, sha256, kind)
        self.meta = []         # (where, what, value) for the report
        self.brand_seen = {"plist": [], "nacp": [], "pe": []}
        self.nfiles = 0
        self.addr_ip, self.addr_other = [], []
        self.bios_probes, self.rom_probes = [], []
        self.ref_sha1 = {}
        self.probes_skipped = 0
        self.apk_seen = 0
        self.apk_perms = apk_permissions_from_andsec() or set(APK_PERMISSIONS)
        self.freebios = {}       # [E-FREEBIOS] name -> (bytes, probes)
        self.freebios_seen = []  # (where, {name: (found, total)})
        self.pkgs = []           # [3.7 U-ARAC] (where, content id, size) of every PS4 .pkg

    # -- reporting
    def add(self, level, rule, where, detail):
        f = (level, rule, where, detail)
        if f not in self._seen:
            self._seen.add(f)
            self.findings.append(f)

    def fail(self, rule, where, detail):
        self.add("FAIL", rule, where, detail)

    def warn(self, rule, where, detail):
        self.add("WARN", rule, where, detail)

    # -- address list
    def load_addresses(self):
        cfg = self.cfg
        items = []   # (label, value)
        for k, a in enumerate(cfg.addr or [], 1):
            items.append(("--addr #%d" % k, a))
        env = os.environ.get("BLT2_VPS_ADDR", "").strip()
        if env:
            items.append(("BLT2_VPS_ADDR", env))
        if not cfg.no_local_rules:
            for path in local_forbidden_files():
                try:
                    lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
                except OSError:
                    continue
                for k, line in enumerate(lines, 1):
                    line = line.strip()
                    if line and not line.startswith("#"):
                        items.append(("local forbidden #%d" % k, line))
        for label, v in items:
            host = v
            if IPV4_RE.match(v.split(":")[0]):
                host = v.split(":")[0]
                if host not in [x[1] for x in self.addr_ip]:
                    self.addr_ip.append((label, host))
            elif len(v) >= 6 and v not in [x[1] for x in self.addr_other]:
                self.addr_other.append((label, v))
        if not self.addr_ip and not cfg.no_addr:
            self.fail("ADDR-SOURCE", "-", "no server IPv4 address to check against: set BLT2_VPS_ADDR, pass --addr, "
                      "or run on the owner's Mac (<git common dir>/info/forbidden); --no-addr accepts the gap")
        elif not self.addr_ip:
            self.warn("ADDR-SOURCE", "-", "server address NOT checked (--no-addr)")

    # -- embedded-content probes (local reference files; never stored, never printed)
    @staticmethod
    def probes(data, spacing, end=None, n=64):
        """One 64-byte window per `spacing` bytes of data[:end], the first with >= 40 distinct byte values in each
        interval (skips padding and tables). Any embedded run of about 2 * spacing bytes contains a whole window."""
        out = []
        end = len(data) if end is None else min(end, len(data))
        for o in range(0, end, spacing):
            for q in range(o, min(o + spacing, end - n + 1), 64):
                w = data[q:q + n]
                if len(set(w)) >= 40:
                    out.append((q, w))
                    break
        return out

    def load_probes(self):
        cfg = self.cfg
        for name, d in freebios_arrays(cfg.freebios_data).items():   # [E-FREEBIOS]
            self.freebios[name] = (d, self.probes(d, 256))
        if cfg.bios_dir:
            for name in sorted(os.listdir(cfg.bios_dir)):
                p = os.path.join(cfg.bios_dir, name)
                if not os.path.isfile(p):
                    continue
                d = open(p, "rb").read()
                if len(d) < 1024:
                    continue
                spacing = 512 if len(d) <= 4096 else (1024 if len(d) <= 65536 else 4096)
                shared = BIOS_SHARED_WITH_FREEBIOS.get(hashlib.sha1(d).hexdigest(), [])
                for o, w in self.probes(d, spacing):
                    if any(lo <= o + len(w) and o < hi for lo, hi in shared):
                        self.probes_skipped += 1
                        continue
                    self.bios_probes.append((name, o, w))
                self.ref_sha1[hashlib.sha1(d).hexdigest()] = ("BIOS-SHA1", "the --bios-dir file " + name)
        if cfg.rom:
            d = open(cfg.rom, "rb").read()
            used = u32(d, 0x80) if len(d) > 0x84 else len(d)
            if not 0x20000 <= used <= len(d):
                used = len(d)
            for o, w in self.probes(d, 256 << 10, used):
                self.rom_probes.append(("ROM", o, w))
            self.ref_sha1[hashlib.sha1(d).hexdigest()] = ("ROM-SHA1", "the --rom file")
            self.ref_sha1[hashlib.sha1(d[:used]).hexdigest()] = ("ROM-SHA1", "the --rom file, trimmed")
            del d

    # -- walking
    def run(self, paths):
        self.load_addresses()
        self.load_probes()
        for p in paths:
            p = os.path.abspath(p)
            if not os.path.exists(p):
                self.fail("PARSE", p, "path does not exist")
                continue
            if os.path.isdir(p):
                self.audit_dir(p)
            else:
                data = open(p, "rb").read()
                self.top.append((p, len(data), hashlib.sha256(data).hexdigest(), kind_of(data)))
                self.audit_blob(os.path.basename(p), [os.path.basename(p)], data, 0)
                side = os.path.join(os.path.dirname(p), LICENSES)
                if kind_of(data) == "ps4pkg" and os.path.isdir(side):   # the folder that travels beside a .pkg
                    for fn in sorted(os.listdir(side)):
                        if os.path.isfile(os.path.join(side, fn)):
                            self.audit_blob("%s/%s" % (LICENSES, fn), [fn], open(os.path.join(side, fn), "rb").read(), 0)
        if self.cfg.require_apk and not self.apk_seen:
            self.fail("APK-NONE", "-", "--require-apk: no APK found in the paths")
        self.check_licences()
        self.expect_brand()

    # -- [3.7 V-LISANS] LICENCE
    def need_licences(self, where, product, sub=""):
        """the program at WHERE needs a licence folder: SUB/LICENSES under the folder it lies in"""
        folder = where[:where.rfind("/") + 1] + sub + LICENSES
        self.lic_need.setdefault(os.path.normpath(folder) if "!" not in folder else folder, (product, where))

    def note_program(self, where, name, kind, data):
        low = name.lower()
        if "/%s/" % LICENSES in "/" + where:
            f = where[:("/" + where).rindex("/%s/" % LICENSES)] + LICENSES
            self.lic.setdefault(f, {})[where[len(f) + 1:]] = data
        elif kind == "macho":
            m = re.search(r"^(.*\.app)/Contents/MacOS/[^/]+$", where)
            if m:
                self.lic_need.setdefault(m.group(1) + "/Contents/Resources/" + LICENSES, ("mac", where))
            elif re.search(r"\.app/[^/]+$", where):
                self.need_licences(where, "ios")
        elif kind == "pe" and (low == "blt2.exe" or b"P\0r\0o\0d\0u\0c\0t\0N\0a\0m\0e\0\0\0" in data and
                               "Octoblast".encode("utf-16le") in data):
            self.need_licences(where, "windows")
        elif kind == "nro":
            self.lic_need.setdefault(where + "!romfs:/" + LICENSES, ("switch", where))
        elif kind == "elf" and SERVER_ELF_RE.match(name) and "/geri_al/" not in where:   # the way back of a kit is an older program
            folder = where[:where.rfind("/")]
            self.lic_need.setdefault(folder[:folder.rfind("/") + 1] + LICENSES, ("server", where))
        elif kind == "ps4pkg":
            self.need_licences(where, "ps4")

    def check_licences(self):
        mod = licences_module()
        for folder, (product, prog) in sorted(self.lic_need.items()):
            files = self.lic.get(folder)
            if not files:
                self.fail("LICENCE", prog, "no licence folder (%s): the GPL text, the notices and the source address must travel "
                          "with the program (tools/licences/licences.py stage %s)" % (folder, product))
                continue
            bad, missing = licence_problems(files, product, mod)
            for b in bad:
                self.fail("LICENCE", folder, b)
            for m in missing:
                (self.fail if self.cfg.build_path_fail else self.warn)("LICENCE", folder, "a component without its licence text: " + m)
            if not bad:
                self.meta.append((folder, "licence folder", "%s, %d files%s" % (product, len(files), "" if mod else " (texts not compared with the list)")))

    def audit_dir(self, root):
        rootname = os.path.basename(root.rstrip("/"))
        is_bundle = rootname.endswith(".app")
        if is_bundle:
            self.check_names(rootname, [rootname], is_dir=True)
        for dp, dns, fns in os.walk(root, followlinks=False):
            rel_dir = os.path.relpath(dp, root)
            top_level = rel_dir == "."
            for dn in sorted(dns):
                full = os.path.join(dp, dn)
                where = os.path.normpath(os.path.join(rootname, rel_dir, dn))
                if os.path.islink(full):
                    self.check_link(where, full, root)
                    continue
                self.check_names(where, [dn], is_dir=True)
            dns[:] = [dn for dn in sorted(dns) if not os.path.islink(os.path.join(dp, dn))]
            for fn in sorted(fns):
                full = os.path.join(dp, fn)
                where = os.path.normpath(os.path.join(rootname, rel_dir, fn))
                if os.path.islink(full):
                    self.check_link(where, full, root)
                    continue
                data = open(full, "rb").read()
                if top_level:
                    self.top.append((full, len(data), hashlib.sha256(data).hexdigest(), kind_of(data)))
                elif fn.lower().endswith(".nro") or kind_of(data) == "nro":
                    self.fail("SD-REPLACE", where, "a Switch NRO in a subfolder of the package: the player would copy that "
                              "folder onto the SD card; ship the one file at the top (a zip root)")
                self.audit_blob(where, [fn], data, 0)

    def check_link(self, where, full, root):
        t = os.readlink(full)
        res = os.path.realpath(full)
        if os.path.isabs(t) or not (res + os.sep).startswith(os.path.realpath(root) + os.sep):
            self.fail("SYMLINK", where, "symbolic link to outside the package")
        else:
            self.warn("SYMLINK", where, "symbolic link inside the package (not followed)")

    # -- name rules (the path components this entry adds; the last one is the file itself unless is_dir)
    def check_names(self, where, parts, is_dir=False):
        for comp in parts:
            low = comp.lower()
            if low in JUNK_NAMES or low.startswith("._"):
                self.fail("OS-JUNK", where, "'%s'" % comp)
            if BRAND_RE.search(comp):
                self.fail("BRAND-PATH", where, "'%s' carries a Nintendo/Konami name" % comp)
            elif ABBR_RE.search(comp):
                self.add("WARN", "ABBR", where, "'%s' carries the abbreviation 'blt2'" % comp)
            if low in USER_DIRS:
                rule = "SAVE" if low in ("saves", "replays", "recordings") else ("BIOS-NAME" if low == "bios" else
                                                                                 "USERFILE")
                self.fail(rule, where, "per-user folder '%s'" % comp)
            if low == "docs":
                self.fail("DOC-INTERNAL", where, "docs/ folder")
        if is_dir:
            return
        name = parts[-1]
        low = name.lower()
        if low.endswith(ROM_EXT):
            self.fail("ROM-NAME", where, "ROM file type")
        if low.endswith(NSP_EXT):
            self.fail("NSP", where, "installable console content (keys-made)")
        if low.endswith(SAVE_EXT) or SAVE_RE.search(name):
            self.fail("SAVE", where, "save/state/replay file type")
        if low in USER_FILES or USER_RE.search(name):
            self.fail("USERFILE", where, "per-user file")
        if BIOS_NAME_RE.search(name):
            self.fail("BIOS-NAME", where, "BIOS/firmware dump name or a .bin/.rom file")
        if KEY_NAME_RE.search(name):
            self.fail("KEY-NAME", where, "key file name")
        if low.endswith(".md") and low not in self.cfg.allow_doc:
            self.fail("DOC-INTERNAL", where, "a Markdown document (internal docs never ship; --allow-doc to allow)")
        if low in INTERNAL_DOCS:
            self.fail("DOC-INTERNAL", where, "internal document")

    # -- content rules
    def audit_blob(self, where, parts, data, depth):
        self.nfiles += 1
        self.check_names(where, parts)
        size = len(data)
        kind = kind_of(data)
        self.note_program(where, parts[-1], kind, data)   # [3.7 V-LISANS]
        sha1 = hashlib.sha1(data).hexdigest()
        if sha1 in BIOS_SHA1:
            self.fail("BIOS-SHA1", where, BIOS_SHA1[sha1])
        if sha1 in ROM_SHA1:
            self.fail("ROM-SHA1", where, ROM_SHA1[sha1])
        elif sha1 in self.ref_sha1:
            self.fail(self.ref_sha1[sha1][0], where, self.ref_sha1[sha1][1])
        if sha1 in self.cfg.extra_sha1:
            self.fail("BIOS-SHA1", where, "a --extra-sha1 file")
        if kind == "ps4pkg":
            # [3.7 U-ARAC, A-139 (2)] a recognised PS4 .pkg (magic + content id) is a container of its own size; the size guesses
            # below would flag every package of 4 MiB or more (3.6: 20 MiB). The ROM header, hash and probe rules still run on it.
            self.pkgs.append((where, ps4_pkg_content_id(data), size))
        elif size in ROM_SIZES:
            self.fail("ROM-SIZE", where, "%d bytes = the ROM's %s size" % (size, ROM_SIZES[size]))
        elif size >= (8 << 20) and size & (size - 1) == 0:
            self.fail("ROM-SIZE", where, "power-of-two size %d (ROM-sized)" % size)
        elif kind == "unknown" and size >= (4 << 20):
            self.fail("ROM-SIZE", where, "unknown binary of %d bytes (ROM-sized)" % size)
        if kind == "unknown" and size in BIOS_SIZES:
            self.fail("BIOS-SIZE", where, "unknown binary of %d bytes (%s size)" % (size, BIOS_SIZES[size]))
        for h in nds_headers(data):
            self.fail("ROM-HEADER", where, "NDS cartridge header at offset 0x%x" % h)
        for name, o, w in self.bios_probes:
            at = data.find(w)
            if at != -1:
                self.fail("BIOS-EMBED", where, "64 bytes of %s (offset 0x%x) at 0x%x" % (name, o, at))
        for name, o, w in self.rom_probes:
            at = data.find(w)
            if at != -1:
                self.fail("ROM-EMBED", where, "64 bytes of the ROM (offset 0x%x) at 0x%x" % (o, at))
        for label, rx in KEY_TEXT:
            m = rx.search(data)
            if m:
                self.fail("KEY-TEXT", where, "%s at offset 0x%x" % (label, m.start()))
        self.check_addr(where, data)
        if kind in ("macho", "pe", "elf", "nro"):
            self.check_binary_strings(where, data)
            self.check_freebios(where, data)
        elif kind == "text":
            self.check_text(where, data)
        m = EMAIL_RE.search(data)
        if m:
            self.warn("EMAIL", where, "a personal mail address at offset 0x%x" % m.start())
        # metadata and containers
        low = parts[-1].lower()
        if low == "info.plist" or kind == "plist" or (kind == "text" and data.lstrip()[:5] == b"<?xml"
                                                      and b"<plist" in data[:400]):
            self.check_plist(where, data)
        if kind == "pe":
            self.check_pe(where, data)
        if kind == "nro":
            self.check_nro(where, parts, data, depth)
        if depth < 4 and kind == "zip":
            self.open_zip(where, parts, data, depth)
        if depth < 4 and kind == "gzip":
            self.open_tar(where, parts, data, depth)

    def check_freebios(self, where, data):
        """[E-FREEBIOS] which share of FreeBIOS's NTR arm9 / arm7 probes this executable carries (whole array: 'whole')"""
        got = {}
        for name, (d, pr) in self.freebios.items():
            whole = data.find(d) != -1
            found = sum(1 for _o, w in pr if data.find(w) != -1)
            got[name] = ("whole" if whole else "%d/%d" % (found, len(pr)))
        if any(v == "whole" or not v.startswith("0/") for v in got.values()):
            self.freebios_seen.append((where, got))

    def check_addr(self, where, data):
        for k, (label, ip) in enumerate(self.addr_ip):
            a = ip.encode()
            for enc, b in (("ASCII", a), ("UTF-16LE", ip.encode("utf-16le"))):
                at = data.find(b)
                if at != -1:
                    self.fail("ADDR", where, "server address (%s) whole, %s, at 0x%x" % (label, enc, at))
            n = len(a)
            for i in range(0, n - 8 + 1, 4):
                at = data.find(a[i:i + 8])
                if at != -1:
                    self.fail("ADDR-PIECE", where, "8-byte piece %d of the server address (%s) at 0x%x" % (i, label, at))
        for label, s in self.addr_other:
            for enc, b in (("ASCII", s.encode()), ("UTF-16LE", s.encode("utf-16le"))):
                at = data.find(b)
                if at != -1:
                    self.fail("ADDR", where, "%s, %s, at 0x%x" % (label, enc, at))
        for m in ADDR_PORT_RE.finditer(data):
            if not DOC_ADDR_RE.match(m.group(1)):
                self.fail("ADDR-PORT", where, "an <IPv4>:26700/26790 literal at 0x%x" % m.start())
                break

    def check_binary_strings(self, where, data):
        hits = {}
        for m in BRAND_RE_B.finditer(data):
            k = m.group(0).decode("ascii", "replace").lower().replace(" ", "")
            hits[k] = hits.get(k, 0) + 1
        if hits:
            self.warn("BRAND-BIN", where, "names inside the binary (not metadata): " +
                      ", ".join("%s x%d" % (k, v) for k, v in sorted(hits.items())))
        users = {}
        for m in BUILD_PATH_RE.finditer(data):
            u = m.group(1).decode("ascii", "replace")
            if u.lower() not in BUILD_PATH_GENERIC:
                users[u] = users.get(u, 0) + 1
        if users:
            msg = "%d build-machine paths under /Users/<name>/ (%d user name%s)" % (
                sum(users.values()), len(users), "" if len(users) == 1 else "s")
            if self.cfg.build_path_fail:   # [SEC-7] a live package never carries the build machine's user name
                self.fail("BUILD-PATH", where, msg + ": build with -ffile-prefix-map and cargo --remap-path-prefix")
            else:
                self.warn("BUILD-PATH", where, msg)

    def check_text(self, where, data):
        text = data.decode("utf-8", "replace")
        n = 0
        for ln, line in enumerate(text.splitlines(), 1):
            m = BRAND_RE.search(line)
            if m:
                n += 1
                if n <= 3:
                    self.warn("BRAND-TEXT", where, "line %d names '%s'" % (ln, m.group(0)))
        if n > 3:
            self.warn("BRAND-TEXT", where, "%d more lines with names" % (n - 3))

    def check_plist(self, where, data):
        try:
            obj = plistlib.loads(data)
        except Exception as e:  # noqa: BLE001 (any parse error is a finding)
            self.fail("PARSE", where, "plist does not parse: %s" % e)
            return
        if isinstance(obj, dict) and "CFBundleIdentifier" in obj:
            self.brand_seen["plist"].append((where, obj.get("CFBundleName", ""), obj.get("CFBundleDisplayName", "")))
            for k in ("CFBundleName", "CFBundleDisplayName", "CFBundleIdentifier", "CFBundleShortVersionString",
                      "CFBundleExecutable"):
                if k in obj:
                    self.meta.append((where, k, str(obj[k])))
        for kp, s in plist_strings(obj):
            m = BRAND_RE.search(s)
            if m:
                self.fail("BRAND-META", where, "%s names '%s'" % (kp, m.group(0)))

    def check_pe(self, where, data):
        try:
            res = pe_resources(data)
        except (struct.error, IndexError) as e:
            self.fail("PARSE", where, "PE resources do not parse: %s" % e)
            return
        if not res:
            return
        for path, blob in res:
            if path and path[0] == 16:   # RT_VERSION
                strings = vs_strings(blob)
                self.brand_seen["pe"].append((where, strings.get("ProductName", ""),
                                              strings.get("FileDescription", "")))
                for k, v in sorted(strings.items()):
                    self.meta.append((where, "VERSIONINFO " + k, v))
                    m = BRAND_RE.search(v)
                    if m:
                        self.fail("BRAND-META", where, "VERSIONINFO %s names '%s'" % (k, m.group(0)))
                    elif ABBR_RE.search(v):
                        self.add("WARN", "ABBR", where, "VERSIONINFO %s = '%s'" % (k, v))
            elif path and path[0] == 24:  # RT_MANIFEST
                txt = blob.decode("utf-8", "replace")
                m = re.search(r'assemblyIdentity[^>]*name="([^"]*)"', txt)
                if m:
                    self.meta.append((where, "manifest assemblyIdentity name", m.group(1)))
                m = BRAND_RE.search(txt)
                if m:
                    self.fail("BRAND-META", where, "the application manifest names '%s'" % m.group(0))

    def check_nro(self, where, parts, data, depth):
        try:
            nacp, romfs = nro_assets(data)
        except struct.error as e:
            self.fail("PARSE", where, "NRO assets do not parse: %s" % e)
            return
        if nacp is None:
            self.warn("BRAND-EXPECT", where, "NRO without a NACP")
        else:
            titles, ver = nacp_fields(nacp)
            self.brand_seen["nacp"].append((where, titles))
            seen = set()
            for k, name, author in titles:
                if (name, author) not in seen:
                    seen.add((name, author))
                    self.meta.append((where, "NACP title", "%s / %s" % (name, author)))
                for label, s in (("name", name), ("author", author)):
                    m = BRAND_RE.search(s)
                    if m:
                        self.fail("BRAND-META", where, "NACP language %d %s names '%s'" % (k, label, m.group(0)))
                    elif ABBR_RE.search(s):
                        self.add("WARN", "ABBR", where, "NACP language %d %s = '%s'" % (k, label, s))
            self.meta.append((where, "NACP version", ver))
        if romfs:
            try:
                files = romfs_files(romfs)
            except (ValueError, struct.error) as e:
                self.fail("PARSE", where, "RomFS does not parse: %s" % e)
                return
            seen = set()
            for path, blob in files:
                sub = [p for p in path.split("/") if p]
                w = where + "!romfs:/" + path
                for k in range(1, len(sub)):
                    pre = "/".join(sub[:k])
                    if pre not in seen:
                        seen.add(pre)
                        self.check_names(where + "!romfs:/" + pre + "/", [sub[k - 1]], is_dir=True)
                self.audit_blob(w, sub[-1:], blob, depth + 1)

    def member_names(self, where, sub, is_dir, seen):
        """Name rules for an archive member: each directory prefix once per archive, then the entry itself."""
        for k in range(1, len(sub)):
            pre = "/".join(sub[:k])
            if pre not in seen:
                seen.add(pre)
                self.check_names(where.rsplit("!/", 1)[0] + "!/" + pre + "/", [sub[k - 1]], is_dir=True)
        if is_dir:
            pre = "/".join(sub)
            if pre not in seen:
                seen.add(pre)
                self.check_names(where, [sub[-1]], is_dir=True)

    def sd_layout(self, where, sub, is_dir, blob, seen):
        """[v3 zipfix] SD-REPLACE for one archive member: a top-level SD-card folder, or an NRO below the archive root."""
        top = sub[0].lower()
        if top in SD_ROOT_DIRS and (is_dir or len(sub) > 1) and top not in seen:
            seen.add(top)
            self.fail("SD-REPLACE", where.rsplit("!/", 1)[0] + "!/" + sub[0] + "/",
                      "a top-level '%s/' folder: unzipped or dragged onto the SD card, Finder's \"Replace\" deletes the "
                      "card's own %s folder (saves, BIOS, ROM, other homebrew); ship one file at the zip root"
                      % (sub[0], sub[0]))
        if not is_dir and len(sub) > 1 and (sub[-1].lower().endswith(".nro") or (blob is not None and
                                                                                kind_of(blob) == "nro")):
            self.fail("SD-REPLACE", where, "a Switch NRO below the archive root: the player would copy its folder onto "
                      "the SD card; a Switch package is one file at the zip root")

    def open_zip(self, where, parts, data, depth):
        try:
            z = zipfile.ZipFile(io.BytesIO(data))
            infos = z.infolist()
        except (zipfile.BadZipFile, OSError) as e:
            self.fail("PARSE", where, "zip does not open: %s" % e)
            return
        seen = set()
        sd_seen = set()
        if any(zi.filename == "AndroidManifest.xml" for zi in infos) and any(
                zi.filename.startswith("classes") and zi.filename.endswith(".dex") for zi in infos):
            self.check_apk(where, z, infos, data)   # [AND-14-HAZIRLIK]
        elif parts and parts[-1].lower().endswith(".apk"):
            self.fail("APK-ENTRY", where, "an .apk without AndroidManifest.xml / classes.dex")
        for zi in infos:
            name = zi.filename
            sub = [p for p in name.split("/") if p]
            if not sub:
                continue
            w = where + "!/" + name
            mode = (zi.external_attr >> 16) & 0o170000
            if name.startswith("/") or ".." in sub:
                self.fail("SYMLINK", w, "zip entry leaves the package")
                continue
            if mode == 0o120000:
                tgt = z.read(zi).decode("utf-8", "replace")
                if tgt.startswith("/") or ".." in tgt.split("/"):
                    self.fail("SYMLINK", w, "zip symlink to outside the package")
                else:
                    self.warn("SYMLINK", w, "zip symlink inside the package")
                continue
            self.member_names(w, sub, zi.is_dir(), seen)
            if zi.is_dir():
                self.sd_layout(w, sub, True, None, sd_seen)
                continue
            try:
                blob = z.read(zi)
            except Exception as e:  # noqa: BLE001
                self.fail("PARSE", w, "zip member does not read: %s" % e)
                continue
            self.sd_layout(w, sub, False, blob, sd_seen)
            self.audit_blob(w, sub[-1:], blob, depth + 1)

    # -- [AND-14-HAZIRLIK] the Android APK rule (APK-*): runs when a zip holds AndroidManifest.xml and a classes*.dex
    def check_apk(self, where, z, infos, data):
        cfg = self.cfg
        chan = cfg.apk_channel
        names = [zi.filename for zi in infos if not zi.is_dir()]
        self.apk_seen += 1
        self.lic_need.setdefault(where + "!/assets/" + LICENSES, ("android", where))   # [3.7 V-LISANS]
        self.meta.append((where, "APK channel expected", chan))
        # APK-ENTRY: nothing but the known kinds of member (a ROM / BIOS / dump / key / log is caught by the generic rules too)
        for n in names:
            if not APK_ENTRY_RE.match(n):
                self.fail("APK-ENTRY", where + "!/" + n, "a member an Octoblast APK does not hold (manifest, dex, resources, "
                          "lib/<abi>/*.so, the fonts and background, LICENSES, META-INF only)")
        # APK-ABI: native libraries for the expected ABIs only, and both libraries in each
        abis = {n.split("/")[1] for n in names if n.startswith("lib/") and n.count("/") >= 2}
        extra = sorted(abis - set(cfg.apk_abi))
        if extra:
            self.fail("APK-ABI", where, "native libraries for ABI(s) %s; expected only %s" % (", ".join(extra), ", ".join(cfg.apk_abi)))
        for abi in cfg.apk_abi:
            for lib in ("libmain.so", "libSDL2.so"):
                if "lib/%s/%s" % (abi, lib) not in names:
                    self.fail("APK-ABI", where, "lib/%s/%s is missing" % (abi, lib))
        if any(n.endswith(".so") and not n.startswith("lib/") for n in names):
            self.fail("APK-ABI", where, "a .so outside lib/")
        # the binary manifest
        try:
            tree = parse_axml(z.read("AndroidManifest.xml"))
            man = tree["children"][0]
            if man["tag"] != "manifest":
                raise ValueError("first element is <%s>" % man["tag"])
        except (KeyError, ValueError, struct.error, IndexError) as e:
            self.fail("PARSE", where + "!/AndroidManifest.xml", "binary manifest does not parse: %s" % e)
            return
        app = (axml_find(man, "application") or [{"attrs": {}, "children": []}])[0]
        pkg = str(man["attrs"].get("package", ""))
        self.meta.append((where, "APK package / versionName / versionCode", "%s / %s / %s" % (
            pkg, man["attrs"].get("versionName", "?"), man["attrs"].get("versionCode", "?"))))
        if chan == "live":
            if pkg != APK_LIVE_ID:
                self.fail("APK-ID", where, "application id '%s' is not the live id '%s'" % (pkg, APK_LIVE_ID))
        elif not (pkg.startswith(APK_TEST_ID_PREFIX) and pkg != APK_LIVE_ID):
            self.fail("APK-ID", where, "application id '%s' is not a TEST id (%s...)" % (pkg, APK_TEST_ID_PREFIX))
        got = None
        for md in axml_find(app, "meta-data"):
            if md["attrs"].get("name") == "octoblast.channel":
                got = md["attrs"].get("value")
        if got != chan:
            self.fail("APK-CHANNEL", where, "release channel in the manifest is %r, expected %r" % (got, chan))
        dbg = app["attrs"].get("debuggable") is True
        if chan == "live" and dbg:
            self.fail("APK-DEBUGGABLE", where, "the live APK is debuggable (run-as, adb backup of its data)")
        if chan == "test" and not dbg:
            self.fail("APK-DEBUGGABLE", where, "the TEST APK is expected to be debuggable (the test gates use run-as)")
        if app["attrs"].get("allowBackup") is not False:
            self.fail("APK-BACKUP", where, "allowBackup is not false (the app's data would go to cloud/adb backups)")
        if app["attrs"].get("usesCleartextTraffic") is True:
            self.fail("APK-CLEARTEXT", where, "usesCleartextTraffic=true")
        if "networkSecurityConfig" in app["attrs"]:
            self.fail("APK-CLEARTEXT", where, "a networkSecurityConfig is set (none is documented)")
        asked = [(p["attrs"].get("name", ""), p["attrs"].get("maxSdkVersion")) for t in ("uses-permission", "uses-permission-sdk-23")
                 for p in axml_find(man, t)]
        perms = [p for p, _ in asked]
        for p, top in asked:
            if p not in self.apk_perms:
                self.fail("APK-PERMISSION", where, "permission %s is not on the documented list (docs/v35/AND-SEC.md section 3)" % p)
            elif p in APK_DANGEROUS_UP_TO:
                if type(top) is not int or not 0 < top <= APK_DANGEROUS_UP_TO[p]:
                    self.fail("APK-PERMISSION", where, "permission %s is a dangerous one: allowed only with maxSdkVersion %d or lower (it has %s)"
                              % (p, APK_DANGEROUS_UP_TO[p], "none" if top is None else top))
            elif p.split(".")[-1] in APK_DANGEROUS:
                self.fail("APK-PERMISSION", where, "permission %s is a dangerous one" % p)
        self.meta.append((where, "APK permissions", ", ".join(p.split(".")[-1] + ("" if top is None else " (up to SDK %s)" % top)
                                                               for p, top in asked) or "none"))
        comps = []
        for kind in ("activity", "activity-alias", "service", "receiver", "provider"):
            for n in axml_find(app, kind):
                comps.append((kind, n))
        for kind, n in comps:
            nm = str(n["attrs"].get("name", "?"))
            if kind in ("service", "receiver", "activity-alias"):
                self.fail("APK-COMPONENT", where, "%s %s declared (the app has none)" % (kind, nm))
            elif kind == "provider" and (n["attrs"].get("exported") is True):
                self.fail("APK-COMPONENT", where, "provider %s is exported" % nm)
            elif kind == "activity" and n["attrs"].get("exported") is True and not nm.endswith("OctoblastActivity"):
                self.fail("APK-COMPONENT", where, "activity %s is exported (only the main activity may be)" % nm)
        sdk = (axml_find(man, "uses-sdk") or [{"attrs": {}}])[0]["attrs"]
        tgt = sdk.get("targetSdkVersion")
        if not isinstance(tgt, int) or not 0 < tgt <= APK_MAX_TARGET_SDK:
            self.fail("APK-SDK", where, "targetSdkVersion %r (must be 1..%d: Android 17's local-network prompt)" % (tgt, APK_MAX_TARGET_SDK))
        if sdk.get("minSdkVersion") != 26:
            self.fail("APK-SDK", where, "minSdkVersion %r (expected 26)" % (sdk.get("minSdkVersion"),))
        # native library: the room identity, and the channel's strings
        abi0 = cfg.apk_abi[0]
        try:
            libmain = z.read("lib/%s/libmain.so" % abi0)
        except KeyError:
            libmain = None
        if libmain is not None:
            if cfg.expect_room_static:
                if cfg.expect_room_static.encode() not in libmain:
                    self.fail("APK-ROOM", where, "libmain.so does not carry the desktop room static identity %s (the APK would not "
                              "join desktop rooms)" % cfg.expect_room_static)
                else:
                    self.meta.append((where, "APK room static identity = desktop's", cfg.expect_room_static))
                if cfg.expect_room_policy and cfg.expect_room_policy.encode() not in libmain:
                    self.fail("APK-ROOM", where, "libmain.so does not carry the engine policy '%s'" % cfg.expect_room_policy)
            else:
                self.warn("APK-ROOM", where, "room identity NOT checked (no --expect-room-static)")
            if chan == "live":
                for m in APK_TEST_MARKS:
                    if m in libmain:
                        self.fail("APK-TESTMARK", where, "libmain.so of the live APK carries the TEST-only string %r" % m.decode())
                if b"live channel: no automation" not in libmain:
                    self.fail("APK-TESTMARK", where, "libmain.so lacks the live-channel line: not a live build?")
            else:
                if APK_TEST_MARKS[0] not in libmain:
                    self.fail("APK-TESTMARK", where, "the TEST APK's libmain.so has no test-environment reader: not a TEST build?")
        # the app name (a resource): live is "Octoblast", TEST is "Octoblast TEST..."
        try:
            arsc = z.read("resources.arsc")
        except KeyError:
            arsc = b""
        def has(s):
            return s.encode("utf-8") in arsc or s.encode("utf-16le") in arsc
        if not has("Octoblast"):
            self.fail("APK-LABEL", where, "resources.arsc has no 'Octoblast' app name")
        elif chan == "live" and has("Octoblast TEST"):
            self.fail("APK-LABEL", where, "the live APK's app name is the TEST name")
        elif chan == "test" and not has("Octoblast TEST"):
            self.fail("APK-LABEL", where, "the TEST APK's app name does not say TEST")
        # the signature (v2/v3 block in the file, or a v1 META-INF signature); a debug / throw-away certificate is no release key
        blk = data.rfind(b"APK Sig Block 42")
        signed = blk != -1 or any(n.startswith("META-INF/") and n.endswith((".RSA", ".DSA", ".EC")) for n in names)
        self.meta.append((where, "APK signature", "present" if signed else "none (unsigned)"))
        if cfg.apk_signature == "required" and not signed:
            self.fail("APK-SIGNATURE", where, "the APK is not signed")
        if cfg.apk_signature == "absent" and signed:
            self.fail("APK-SIGNATURE", where, "the APK is signed but this set must still be unsigned")
        if signed and chan == "live":
            region = data[max(0, blk - (1 << 20)):blk + 16] if blk != -1 else b"".join(z.read(n) for n in names if n.startswith("META-INF/"))
            if any(m in region for m in APK_DEBUG_CERT_MARKS):
                self.fail("APK-DEBUGKEY", where, "the live APK is signed with a debug / throw-away key (friends could never update it "
                          "with the real key)")

    def open_tar(self, where, parts, data, depth):
        try:
            t = tarfile.open(fileobj=io.BytesIO(data), mode="r:*")
            members = t.getmembers()
        except (tarfile.TarError, OSError, EOFError):
            # a plain .gz of one file
            import gzip
            try:
                blob = gzip.decompress(data)
            except OSError as e:
                self.fail("PARSE", where, "gzip does not open: %s" % e)
                return
            self.audit_blob(where + "!gunzip", [parts[-1][:-3] or "data"], blob, depth + 1)
            return
        seen = set()
        sd_seen = set()
        for m in members:
            sub = [p for p in m.name.split("/") if p and p != "."]
            if not sub:
                continue
            w = where + "!/" + m.name
            if m.name.startswith("/") or ".." in sub:
                self.fail("SYMLINK", w, "tar entry leaves the package")
                continue
            if m.issym() or m.islnk():
                if m.linkname.startswith("/") or ".." in m.linkname.split("/"):
                    self.fail("SYMLINK", w, "tar link to outside the package")
                else:
                    self.warn("SYMLINK", w, "tar link inside the package")
                continue
            self.member_names(w, sub, m.isdir(), seen)
            if m.isdir():
                self.sd_layout(w, sub, True, None, sd_seen)
                continue
            if not m.isfile():
                self.fail("PARSE", w, "tar entry is not a regular file")
                continue
            blob = t.extractfile(m).read()
            self.sd_layout(w, sub, False, blob, sd_seen)
            self.audit_blob(w, sub[-1:], blob, depth + 1)

    def expect_brand(self):
        b = self.cfg.expect_brand
        if not b:
            return

        def ok(v):
            return v == b if self.cfg.expect_exact else str(v).startswith(b)

        what = "exactly" if self.cfg.expect_exact else "starting with"
        any_meta = False
        for where, name, disp in self.brand_seen["plist"]:
            any_meta = True
            for k, v in (("CFBundleName", name), ("CFBundleDisplayName", disp)):
                if not ok(v):
                    self.fail("BRAND-EXPECT", where, "%s '%s' is not %s the public name '%s'" % (k, v, what, b))
        for where, titles in self.brand_seen["nacp"]:
            any_meta = True
            if not titles:
                self.fail("BRAND-EXPECT", where, "NACP has no title")
            wrong = sorted({name for _k, name, _a in titles if not ok(name)})
            if wrong:
                self.fail("BRAND-EXPECT", where, "NACP title(s) %s not %s '%s'" %
                          (", ".join(repr(x) for x in wrong), what, b))
        pes = self.brand_seen["pe"]
        if pes:
            any_meta = True
            if not any(ok(p) for _w, p, _d in pes):
                self.fail("BRAND-EXPECT", ", ".join(w for w, _p, _d in pes),
                          "no executable's VERSIONINFO ProductName is %s '%s'" % (what, b))
        if not any_meta:
            self.warn("BRAND-EXPECT", "-", "no bundle, NACP or VERSIONINFO metadata found to check for '%s'" % b)

    # -- output
    def report(self, out=sys.stdout):
        fails = [f for f in self.findings if f[0] == "FAIL"]
        warns = [f for f in self.findings if f[0] == "WARN"]
        print("v3_audit: %d files checked (archives and RomFS opened), %d FAIL, %d WARN" %
              (self.nfiles, len(fails), len(warns)), file=out)
        print("  server addresses checked: %d IPv4 (whole, UTF-16, 8-byte pieces) + %d other strings%s" %
              (len(self.addr_ip), len(self.addr_other), "" if self.addr_ip else " (NONE)"), file=out)
        if self.apk_seen:
            print("  APK rule (APK-*, channel %s): %d APK(s) checked" % (self.cfg.apk_channel, self.apk_seen), file=out)
        print("  embedded probes: %d BIOS/firmware (%d skipped: shared with FreeBIOS), %d ROM%s" %
              (len(self.bios_probes), self.probes_skipped, len(self.rom_probes),
               "" if (self.bios_probes or self.rom_probes) else " (no --bios-dir/--rom: whole-file SHA-1, header and "
               "size rules only)"), file=out)
        if self.freebios:   # [E-FREEBIOS]
            print("  FreeBIOS: %s; reference %s (arm9 %d B, arm7 %d B)" % (
                FREEBIOS_LICENSE, os.path.relpath(self.cfg.freebios_data), len(self.freebios.get("bios_ntr_arm9", (b"",))[0]),
                len(self.freebios.get("bios_ntr_arm7", (b"",))[0])), file=out)
            for where, got in self.freebios_seen:
                print("  FREEBIOS %s: %s" % (where, ", ".join("%s %s" % kv for kv in sorted(got.items()))), file=out)
            if not self.freebios_seen:
                print("  FREEBIOS: no executable carries FreeBIOS (a package with no app binary, or a stripped copy)", file=out)
        else:
            print("  FreeBIOS: reference %s not found (melonDS not fetched): not identified" % self.cfg.freebios_data, file=out)
        for where, cid, size in self.pkgs:
            print("  PS4PKG %s: content id %s, %d B; container body is encrypted (not opened); ROM-SIZE guesses not applied, "
                  "ROM header / hash / probe / key / address rules ran on the raw bytes" % (where, cid, size), file=out)
        for p, size, sha, kind in self.top:
            print("  file %s  %d B  sha256 %s  (%s)" % (p, size, sha, kind), file=out)
        for where, what, value in self.meta:
            print("  meta %s: %s = %s" % (where, what, value), file=out)
        for level, rule, where, detail in self.findings:
            print("%s %-12s %s: %s" % (level, rule, where, detail), file=out)
        print("v3_audit: %s" % ("FAIL" if fails else "PASS"), file=out)
        return not fails

    def to_json(self):
        return {"files_checked": self.nfiles,
                "top": [{"path": p, "size": s, "sha256": h, "kind": k} for p, s, h, k in self.top],
                "meta": [{"where": w, "what": k, "value": v} for w, k, v in self.meta],
                "freebios": {"license": FREEBIOS_LICENSE, "found": [{"where": w, "arrays": g} for w, g in self.freebios_seen]},
                "findings": [{"level": l, "rule": r, "where": w, "detail": d} for l, r, w, d in self.findings],
                "result": "FAIL" if any(f[0] == "FAIL" for f in self.findings) else "PASS"}


def local_forbidden_files():
    """<git common dir>/info/forbidden of the checkout this script lives in (owner's Mac only; never committed)."""
    here = os.path.dirname(os.path.abspath(__file__))
    try:
        gc = subprocess.run(["git", "-C", here, "rev-parse", "--path-format=absolute", "--git-common-dir"],
                            capture_output=True, text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return []
    p = os.path.join(gc, "info", "forbidden") if gc else ""
    return [p] if p and os.path.isfile(p) else []


# ---------------------------------------------------------------------------------------------------------------------
# Self-test: synthetic packages, one planted problem each (no ROM, BIOS or real address involved)


def _vs_node(key, value=None, children=()):
    k = key.encode("utf-16le") + b"\0\0"
    v = b"" if value is None else value.encode("utf-16le") + b"\0\0"
    head = 6 + len(k)
    body = k + b"\0" * ((-head) % 4) + v
    ch = b""
    for c in children:
        ch += c + b"\0" * ((-len(c)) % 4)
    pad = b"\0" * ((-(6 + len(body))) % 4) if children else b""
    total = 6 + len(body) + len(pad) + len(ch)
    return struct.pack("<HHH", total, len(v) // 2, 1) + body + pad + ch


def _synth_pe_tables(rs, va, imports=None, delay=None, exports=None):
    """Appends import / delay-load / export tables ({dll: [function, ...]}, {dll: [...]}, [name, ...]) to the
    section image rs (RVA = va + offset); returns {data-directory index: (rva, size)}."""
    dirs = {}

    def put(b, align=8):
        while len(rs) % align:
            rs.append(0)
        at = len(rs)
        rs.extend(b)
        return va + at

    def cstr(t):
        return put(t.encode() + b"\0", 2)

    def table(kind, mods):
        descs = []
        for dll, names in mods.items():
            hn = [put(struct.pack("<H", 0) + n.encode() + b"\0", 2) for n in names]
            thunk = b"".join(struct.pack("<Q", r) for r in hn) + b"\0" * 8
            descs.append((cstr(dll), put(thunk), put(thunk)))
        if kind == 1:
            blob = b"".join(struct.pack("<IIIII", lt, 0, 0, nm, at) for nm, lt, at in descs) + b"\0" * 20
        else:
            blob = b"".join(struct.pack("<8I", 1, nm, 0, at, lt, 0, 0, 0) for nm, lt, at in descs) + b"\0" * 32
        dirs[kind] = (put(blob, 4), len(blob))

    if imports:
        table(1, imports)
    if delay:
        table(13, delay)
    if exports:
        names = sorted(exports)
        nrvas = [cstr(n) for n in names]
        fun = put(b"".join(struct.pack("<I", va) for _n in names), 4)
        npt = put(b"".join(struct.pack("<I", r) for r in nrvas), 4)
        ords = put(b"".join(struct.pack("<H", k) for k in range(len(names))), 2)
        d = struct.pack("<IIHHIIIIIII", 0, 0, 0, 0, cstr("SDL2.dll"), 1, len(names), len(names), fun, npt, ords)
        dirs[0] = (put(d, 4), len(d))
    return dirs


def synth_pe(strings, manifest=None, imports=None, delay=None, exports=None, subsystem=None):
    """A minimal PE32+ with a VERSIONINFO resource (and optionally a manifest, import / delay-load / export tables and a
    subsystem version)."""
    fixed = struct.pack("<13I", 0xFEEF04BD, 0x10000, 0, 0, 0, 0, 0x3F, 0, 0x40004, 1, 0, 0, 0)
    strs = [_vs_node(k, v) for k, v in strings.items()]
    table = _vs_node("040904B0", None, strs)
    sfi = _vs_node("StringFileInfo", None, [table])
    k = "VS_VERSION_INFO".encode("utf-16le") + b"\0\0"
    head = 6 + len(k)
    body = k + b"\0" * ((-head) % 4) + fixed
    body += b"\0" * ((-(6 + len(body))) % 4)
    vs = struct.pack("<HHH", 6 + len(body) + len(sfi), len(fixed), 0) + body + sfi
    leaves = [(16, vs)] + ([(24, manifest.encode())] if manifest else [])
    # resource tree: root -> type -> id 1 -> lang 0x409 -> data entry
    rs = bytearray()
    n = len(leaves)
    root = struct.pack("<IIHHHH", 0, 0, 0, 0, 0, n)
    rs += root + b"\0" * (8 * n)
    entries = []
    for t, blob in leaves:
        d2 = len(rs)
        rs += struct.pack("<IIHHHH", 0, 0, 0, 0, 0, 1) + b"\0" * 8
        d3 = len(rs)
        rs += struct.pack("<IIHHHH", 0, 0, 0, 0, 0, 1) + b"\0" * 8
        de = len(rs)
        rs += b"\0" * 16
        entries.append((t, d2, d3, de, blob))
    blobs_at = []
    for t, d2, d3, de, blob in entries:
        while len(rs) % 8:
            rs += b"\0"
        blobs_at.append(len(rs))
        rs += blob
    va = 0x1000
    for k2, (t, d2, d3, de, blob) in enumerate(entries):
        struct.pack_into("<II", rs, 16 + 8 * k2, t, 0x80000000 | d2)
        struct.pack_into("<II", rs, d2 + 16, 1, 0x80000000 | d3)
        struct.pack_into("<II", rs, d3 + 16, 0x409, de)
        struct.pack_into("<IIII", rs, de, va + blobs_at[k2], len(blob), 0, 0)
    rsrc_size = len(rs)
    tables = _synth_pe_tables(rs, va, imports, delay, exports)
    while len(rs) % 0x200:
        rs += b"\0"
    dos = bytearray(0x40)
    dos[0:2] = b"MZ"
    struct.pack_into("<I", dos, 0x3C, 0x40)
    coff = struct.pack("<HHIIIHH", 0x8664, 1, 0, 0, 0, 240, 0x22)
    opt = bytearray(240)
    struct.pack_into("<H", opt, 0, 0x20B)
    struct.pack_into("<I", opt, 108, 16)
    struct.pack_into("<II", opt, 112 + 16, va, rsrc_size)
    for k3, (rva, size) in tables.items():
        struct.pack_into("<II", opt, 112 + 8 * k3, rva, size)
    if subsystem:
        struct.pack_into("<HH", opt, 48, *subsystem)
    sec = struct.pack("<8sIIIIIIHHI", b".rsrc", len(rs), va, len(rs), 0x200, 0, 0, 0, 0, 0x40000040)
    hdr = bytes(dos) + b"PE\0\0" + coff + bytes(opt) + sec
    return hdr + b"\0" * (0x200 - len(hdr)) + bytes(rs)


def synth_romfs(files):
    """A RomFS image with the given {name: data} in its root directory."""
    dt = bytearray(struct.pack("<IIIIII", 0, 0xFFFFFFFF, 0xFFFFFFFF, 0, 0xFFFFFFFF, 0))
    ft = bytearray()
    data = bytearray()
    names = list(files.items())
    for k, (name, blob) in enumerate(names):
        nb = name.encode()
        while len(data) % 16:
            data += b"\0"
        off = len(data)
        data += blob
        sib = 0xFFFFFFFF
        cur = len(ft)
        nxt = cur + 0x20 + ((len(nb) + 3) & ~3)
        if k + 1 < len(names):
            sib = nxt
        ft += struct.pack("<IIQQII", 0, sib, off, len(blob), 0xFFFFFFFF, len(nb)) + nb + b"\0" * ((-len(nb)) % 4)
    dh = struct.pack("<I", 0)
    fh = struct.pack("<I", 0)
    hdr_size = 0x50
    dh_off = hdr_size
    dt_off = dh_off + len(dh)
    fh_off = dt_off + len(dt)
    ft_off = fh_off + len(fh)
    data_off = (ft_off + len(ft) + 15) & ~15
    hdr = struct.pack("<10Q", hdr_size, dh_off, len(dh), dt_off, len(dt), fh_off, len(fh), ft_off, len(ft), data_off)
    img = hdr + dh + bytes(dt) + fh + bytes(ft)
    return img + b"\0" * (data_off - len(img)) + bytes(data)


def synth_nro(name, author, romfs_files_=None):
    code = os.urandom(0x400)
    size = 0x80 + len(code)
    head = bytearray(0x80)
    head[0x10:0x14] = b"NRO0"
    struct.pack_into("<I", head, 0x18, size)
    nacp = bytearray(0x4000)
    for k in range(16):
        nacp[k * 0x300:k * 0x300 + len(name.encode())] = name.encode()
        nacp[k * 0x300 + 0x200:k * 0x300 + 0x200 + len(author.encode())] = author.encode()
    nacp[0x3060:0x3065] = b"9.9.9"
    romfs = synth_romfs(romfs_files_ or {"background.png": b"\x89PNG\r\n\x1a\n" + os.urandom(64)})
    aset_hdr = 0x38
    icon = b"\xff\xd8\xff" + os.urandom(32)
    icon_off = aset_hdr
    nacp_off = icon_off + len(icon)
    romfs_off = nacp_off + len(nacp)
    aset = b"ASET" + struct.pack("<I", 0) + struct.pack("<QQQQQQ", icon_off, len(icon), nacp_off, len(nacp),
                                                        romfs_off, len(romfs))
    return bytes(head) + code + aset + icon + bytes(nacp) + romfs


def synth_nds_header():
    """Random bytes shaped like an NDS cartridge header: the logo region is random but forced to CRC 0xCF56 with its
    last two bytes, and the header CRC is valid. Contains nothing of a real cartridge."""
    h = bytearray(os.urandom(0x200))
    crc = crc16(h[0xC0:0x15A])
    for x in range(65536):
        if crc16(bytes((x & 0xFF, x >> 8)), crc) == NDS_LOGO_CRC:
            h[0x15A], h[0x15B] = x & 0xFF, x >> 8
            break
    struct.pack_into("<H", h, 0x15C, NDS_LOGO_CRC)
    struct.pack_into("<H", h, 0x15E, crc16(h[:0x15E]))
    return bytes(h)


def selftest(scratch):
    """Builds a clean synthetic package and one bad copy per rule; every bad copy must FAIL with its rule, the clean
    one must PASS."""
    if os.path.exists(scratch):
        shutil.rmtree(scratch)
    os.makedirs(scratch)
    test_addr = "198.18.200.42"    # RFC 2544 benchmark range: never a real server
    rnd = random.Random(1234)

    def rbytes(n):
        return bytes(rnd.getrandbits(8) for _ in range(n))

    good_plist = plistlib.dumps({"CFBundleName": "Octoblast TEST", "CFBundleDisplayName": "Octoblast TEST",
                                 "CFBundleIdentifier": "com.octoblast.test", "CFBundleExecutable": "blt2"})
    good_pe = synth_pe({"CompanyName": "Unofficial fan project", "ProductName": "Octoblast TEST",
                        "FileDescription": "Octoblast TEST"}, '<assemblyIdentity type="win32" name="App"/>')
    lic_mod = licences_module()
    if lic_mod is None:
        print("selftest: tools/licences/licences.py is not next to this script")
        return False

    def lic(product):   # [3.7 V-LISANS] {name: bytes} of a package's licence folder
        return {n: t.encode() for n, t in lic_mod.folder(lic_mod.load(), product, "Octoblast TEST", "3.7").items()}

    def lic_nro(files=None, name="Octoblast", author="Unofficial fan project"):
        f = {LICENSES + "/" + n: b for n, b in lic("switch").items()}
        f.update(files or {})
        return synth_nro(name, author, f)
    good_nro = lic_nro()

    def put_lic(folder, product):
        os.makedirs(folder)
        for n, b in lic(product).items():
            open(os.path.join(folder, n), "wb").write(b)

    def base(d):
        os.makedirs(os.path.join(d, "Octoblast TEST.app/Contents/MacOS"))
        open(os.path.join(d, "Octoblast TEST.app/Contents/Info.plist"), "wb").write(good_plist)
        open(os.path.join(d, "Octoblast TEST.app/Contents/MacOS/game"), "wb").write(
            b"\xcf\xfa\xed\xfe" + rbytes(5000) + b"connect 203.0.113.7:26700 example")
        open(os.path.join(d, "Octoblast.exe"), "wb").write(good_pe)
        open(os.path.join(d, "octoblast.nro"), "wb").write(good_nro)   # [v3 zipfix] one file at the top, no folder
        open(os.path.join(d, "KURULUM.txt"), "w").write("Octoblast kurulum notu.\n")
        put_lic(os.path.join(d, "Octoblast TEST.app/Contents/Resources", LICENSES), "mac")
        put_lic(os.path.join(d, LICENSES), "windows")

    sha_extra = hashlib.sha1(b"synthetic-bios-stand-in").hexdigest()
    pem = "-----BEGIN " + "OPENSSH PRIVATE" + " KEY-----\nAAAA\n"
    sshpub = "ssh-" + "ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl x\n"
    keyline = "master_key_00 = " + "0123456789abcdef" * 2 + "\n"
    nds = synth_nds_header()

    def ps4_pkg_stand_in(size, inner=b""):
        """[3.7 U-ARAC] a synthetic PS4 .pkg: the container magic, the 3.6 content id, then zero bytes (and `inner` at 0x1000)"""
        head = b"\x7fCNT" + b"\0" * 0x3C + b"IV0000-OCTB00001_00-OCTOBLASTLIVE001".ljust(0x30, b"\0")
        body = head.ljust(0x1000, b"\0") + inner
        return body + b"\0" * (size - len(body))
    # stand-ins for the embedded-content search (random bytes, never a real ROM or BIOS)
    fake_rom = rbytes(0x100000)
    fake_bios = rbytes(16384)
    ref = os.path.join(scratch, "ref")
    os.makedirs(os.path.join(ref, "bios"))
    open(os.path.join(ref, "rom.dat"), "wb").write(fake_rom)
    open(os.path.join(ref, "bios", "b7.dat"), "wb").write(fake_bios)

    def w(path, data):
        def f(d):
            p = os.path.join(d, path)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            open(p, "wb").write(data if isinstance(data, bytes) else data.encode())
        return f

    def with_ps4(path, data):   # [3.7 V-LISANS] a .pkg with its licence folder beside it
        def f(d):
            w(path, data)(d)
            put_lic(os.path.join(d, os.path.dirname(path), LICENSES), "ps4")
        return f

    def zipped(member, data, junk=False):
        def f(d):
            bio = io.BytesIO()
            with zipfile.ZipFile(bio, "w") as z:
                z.writestr("Octoblast/ok.txt", "ok")
                z.writestr(member, data)
                if junk:
                    z.writestr("__MACOSX/._ok.txt", "x")
            open(os.path.join(d, "inner.zip"), "wb").write(bio.getvalue())
        return f

    def zip_exact(*members):   # [v3 zipfix] a zip holding exactly these (path, data) members
        def f(d):
            bio = io.BytesIO()
            with zipfile.ZipFile(bio, "w") as z:
                for name, data in members:
                    z.writestr(name, data)
            open(os.path.join(d, "Octoblast TEST (Switch).zip"), "wb").write(bio.getvalue())
        return f

    def lic_del(rel):   # [3.7 V-LISANS]
        def f(d):
            p = os.path.join(d, rel)
            shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)
        return f

    def lic_edit(rel, change):
        def f(d):
            p = os.path.join(d, rel)
            b = open(p, "rb").read()
            n = change(b)
            assert n != b, rel
            open(p, "wb").write(n)
        return f

    def tarred(member, data, more=None):
        def f(d):
            bio = io.BytesIO()
            with tarfile.open(fileobj=bio, mode="w:gz") as t:
                for name, body in [(member, data)] + sorted((more or {}).items()):
                    ti = tarfile.TarInfo(name)
                    raw = body if isinstance(body, bytes) else body.encode()
                    ti.size = len(raw)
                    t.addfile(ti, io.BytesIO(raw))
            open(os.path.join(d, "kit.tar.gz"), "wb").write(bio.getvalue())
        return f

    def link(target):
        def f(d):
            os.symlink(target, os.path.join(d, "lnk"))
        return f

    cases = [
        ("clean", None, None),
        ("rom by name", "ROM-NAME", w("game.nds", rbytes(100))),
        ("NDS header inside a binary", "ROM-HEADER", w("Octoblast TEST.app/Contents/MacOS/game",
                                                       b"\xcf\xfa\xed\xfe" + rbytes(1234) + nds + rbytes(99))),
        ("NDS header inside a zip member", "ROM-HEADER", zipped("Octoblast/data.dat", rbytes(300) + nds)),
        ("ROM-sized unknown file", "ROM-SIZE", w("data/blob.dat", b"\x01" + rbytes(10) + b"\0" * ((4 << 20) + 5))),
        ("power-of-two 8 MiB file", "ROM-SIZE", w("data/blob2.dat", b"\0" * (8 << 20))),
        ("PS4 .pkg container of 20 MiB", None, with_ps4("ps4/OCTB-test.pkg", ps4_pkg_stand_in(20 << 20))),
        ("PS4 .pkg of a power-of-two size", None, with_ps4("ps4/OCTB-test2.pkg", ps4_pkg_stand_in(16 << 20))),
        ("PS4 .pkg without LICENSES beside it", "LICENCE", w("ps4/OCTB-test4.pkg", ps4_pkg_stand_in(16 << 20))),
        ("PS4 .pkg with an NDS header inside", "ROM-HEADER", w("OCTB-test3.pkg", ps4_pkg_stand_in(5 << 20, nds))),
        ("file named .pkg without the container header", "ROM-SIZE", w("data/fake.pkg", b"\x01" + rbytes(10) + b"\0" * ((4 << 20) + 5))),
        ("bios7.bin by name", "BIOS-NAME", w("bios/bios7.bin", rbytes(16))),
        ("a .bin file", "BIOS-NAME", w("assets/x.bin", rbytes(16))),
        ("BIOS-sized unknown file", "BIOS-SIZE", w("assets/blob", b"\0\1" + rbytes(16382))),
        ("BIOS SHA-1 (extra hash)", "BIOS-SHA1", w("assets/stand-in.dat", b"synthetic-bios-stand-in")),
        ("save file", "SAVE", w("blt2_slot0.sav", rbytes(10))),
        ("replay file", "SAVE", w("x.blt2rep", rbytes(10))),
        ("saves folder", "SAVE", w("saves/notes.txt", "x")),
        ("settings file", "USERFILE", w("launcher_settings.json", "{}")),
        ("performance log", "USERFILE", w("performance-1.jsonl", "{}")),
        ("prod.keys by name", "KEY-NAME", w("prod.keys", "x")),
        ("private key text", "KEY-TEXT", w("notes.txt", pem)),
        ("ssh public key text", "KEY-TEXT", w("authorized.txt", sshpub)),
        ("Switch key-file line", "KEY-TEXT", w("keys_dump.txt", keyline)),
        ("forwarder NSP", "NSP", w("switch/forwarder.nsp", rbytes(10))),
        ("server address in a binary", "ADDR", w("Octoblast TEST.app/Contents/MacOS/game",
                                                 b"\xcf\xfa\xed\xfe" + rbytes(10) + test_addr.encode())),
        ("server address UTF-16 in the exe", "ADDR", w("Octoblast.exe", good_pe + test_addr.encode("utf-16le"))),
        ("8-byte piece of the address", "ADDR-PIECE", w("Octoblast TEST.app/Contents/MacOS/game",
                                                        b"\xcf\xfa\xed\xfe" + rbytes(10) + test_addr[4:12].encode())),
        ("server address in a tar.gz kit", "ADDR", tarred("kit/notes.txt", "host " + test_addr)),
        ("IPv4:26790 literal", "ADDR-PORT", w("readme.txt", "connect 10.1.2.3:26790")),
        ("brand in Info.plist", "BRAND-META", w("Octoblast TEST.app/Contents/Info.plist", plistlib.dumps(
            {"CFBundleName": "Bomberman Land Touch 2", "CFBundleDisplayName": "Octoblast TEST",
             "CFBundleIdentifier": "com.octoblast.test"}))),
        ("brand in NACP", "BRAND-META", w("octoblast.nro", synth_nro("Octoblast", "Nintendo fan"))),
        ("brand in VERSIONINFO", "BRAND-META", w("Octoblast.exe", synth_pe(
            {"CompanyName": "Konami", "ProductName": "Octoblast TEST", "FileDescription": "Octoblast TEST"}))),
        ("brand in a folder name", "BRAND-PATH", w("Bomberman Land Touch 2.2/x.txt", "x")),
        ("expected brand missing (NACP)", "BRAND-EXPECT", w("octoblast.nro", synth_nro("BLT2 2.2 Switch", "BLT2 Team"))),
        ("internal doc", "DOC-INTERNAL", w("PLAN.md", "x")),
        ("docs folder", "DOC-INTERNAL", w("docs/notes.txt", "x")),
        (".DS_Store", "OS-JUNK", w(".DS_Store", "x")),
        ("__MACOSX in a zip", "OS-JUNK", zipped("Octoblast/fine.txt", "x", junk=True)),
        ("bios7.bin inside the NRO RomFS", "BIOS-NAME", w("octoblast.nro", synth_nro(
            "Octoblast", "Unofficial fan project", {"background.png": b"\x89PNG\r\n\x1a\n", "bios7.bin": rbytes(64)}))),
        # [3.7 V-LISANS] LICENCE: every kind of package without its folder, or with a changed one, fails
        ("Mac app without LICENSES", "LICENCE", lic_del("Octoblast TEST.app/Contents/Resources/LICENSES")),
        ("Mac app without the AGPL text", "LICENCE", lic_del("Octoblast TEST.app/Contents/Resources/LICENSES/LICENSE-AGPL-3.0.txt")),
        ("Windows folder without LICENSES", "LICENCE", lic_del("LICENSES")),
        ("notices cut short", "LICENCE", lic_edit("LICENSES/THIRD_PARTY_NOTICES.txt", lambda b: b[:len(b) // 2])),
        ("notices with one component taken out", "LICENCE", lic_edit("LICENSES/THIRD_PARTY_NOTICES.txt", lambda b: b.replace(b"Licence:   ", b"Lic: ", 1))),
        ("one word of a licence changed", "LICENCE", lic_edit("LICENSES/LICENSE-GPL-3.0.txt", lambda b: b.replace(b"freedom", b"freedoms", 1))),
        ("README without the source address", "LICENCE", lic_edit("LICENSES/README.txt", lambda b: b.replace(b"https://", b""))),
        ("NRO without LICENSES in its RomFS", "LICENCE", w("octoblast.nro", synth_nro("Octoblast", "Unofficial fan project", {"background.png": b"\x89PNG\r\n\x1a\n"}))),
        ("Windows zip without LICENSES", "LICENCE", zipped("Octoblast/blt2.exe", good_pe)),
        ("server kit without LICENSES", "LICENCE", tarred("kitx/kit/blt2-server.x86_64-linux-musl", b"\x7fELF" + rbytes(200))),
        ("server kit with LICENSES", None, tarred("kitx/kit/blt2-server.x86_64-linux-musl", b"\x7fELF" + rbytes(200),
                                                  {"kitx/LICENSES/" + n: b for n, b in lic("server").items()})),
        ("the older program of a kit's way back", None, tarred("kitx/kit/geri_al/blt2-server.x86_64-linux-musl", b"\x7fELF" + rbytes(200))),
        ("absolute symlink", "SYMLINK", link("/etc/hosts")),
        ("ROM inside a nested zip", "ROM-NAME", zipped("Octoblast/rom/game.nds", rbytes(64))),
        ("Switch zip: one NRO at its root", None, zip_exact(("octoblast.nro", good_nro))),
        ("Switch zip with a switch/ folder", "SD-REPLACE", zip_exact(("switch/octoblast/octoblast.nro", good_nro))),
        ("Switch zip: NRO inside a folder", "SD-REPLACE", zip_exact(("octoblast/octoblast.nro", good_nro))),
        ("zip: a bare switch/ folder entry", "SD-REPLACE", zip_exact(("switch/", b""), ("octoblast.nro", good_nro))),
        ("tar.gz with an atmosphere/ folder", "SD-REPLACE", tarred("atmosphere/contents/notes.txt", "x")),
        ("folder: an NRO in a subfolder", "SD-REPLACE", w("switch/octoblast/octoblast.nro", good_nro)),
        ("--rom: a slice of it in a binary", "ROM-EMBED", w("Octoblast TEST.app/Contents/MacOS/game",
                                                          b"\xcf\xfa\xed\xfe" + rbytes(77) + fake_rom[0x7F000:0x81000])),
        ("--rom: the whole file renamed", "ROM-SHA1", w("assets/fonts.dat", fake_rom)),
        ("--bios-dir: a slice in the exe", "BIOS-EMBED", w("Octoblast.exe", good_pe + fake_bios[0x1000:0x1400])),
        ("--bios-dir: the whole file renamed", "BIOS-SHA1", w("assets/fonts/x.ttf", fake_bios)),
    ]
    ok = bad = 0
    for name, rule, plant in cases:
        d = os.path.join(scratch, "case")
        if os.path.exists(d):
            shutil.rmtree(d)
        os.makedirs(d)
        base(d)
        if plant:
            plant(d)
        cfg = parse_args(["--addr", test_addr, "--no-local-rules", "--expect-brand", "Octoblast",
                          "--extra-sha1", sha_extra, "--rom", os.path.join(ref, "rom.dat"),
                          "--bios-dir", os.path.join(ref, "bios"), d])
        a = Audit(cfg)
        a.run(cfg.paths)
        fails = sorted({f[1] for f in a.findings if f[0] == "FAIL"})
        if rule is None:
            good = not fails
        elif rule.startswith("warn:"):   # no FAIL, and this rule among the warnings
            good = not fails and rule[5:] in {f[1] for f in a.findings if f[0] == "WARN"}
        else:
            good = rule in fails
        ok, bad = (ok + 1, bad) if good else (ok, bad + 1)
        print("%-34s want %-12s got %-40s %s" % (name, rule or "PASS", ",".join(fails) or "PASS",
                                                 "OK" if good else "WRONG"))
    # [SEC-7, SEC1-18] BUILD-PATH: a FAIL for the live set and with --build-path fail, a WARN otherwise; CI "runner" never counts
    def bp_case(name, payload, extra, want):   # want: "FAIL" | "WARN" | None
        nonlocal ok, bad
        d = os.path.join(scratch, "case")
        if os.path.exists(d):
            shutil.rmtree(d)
        os.makedirs(d)
        base(d)
        open(os.path.join(d, "Octoblast TEST.app/Contents/MacOS/game"), "wb").write(b"\xcf\xfa\xed\xfe" + rbytes(300) + payload)
        cfg = parse_args(["--addr", test_addr, "--no-local-rules", "--expect-brand", "Octoblast"] + extra + [d])
        a = Audit(cfg)
        a.run(cfg.paths)
        got = {f[0] for f in a.findings if f[1] == "BUILD-PATH"}
        good = (want is None and not got) or (want is not None and got == {want})
        ok, bad = (ok + 1, bad) if good else (ok, bad + 1)
        print("%-34s want %-12s got %-40s %s" % (name, "BUILD-PATH " + str(want), ",".join(sorted(got)) or "-",
                                                 "OK" if good else "WRONG"))
    mac_path = b"x /Users/alice/work/proj/src/a.cpp y"
    bp_case("build path: default = warn", mac_path, [], "WARN")
    bp_case("build path: --build-path fail", mac_path, ["--build-path", "fail"], "FAIL")
    bp_case("build path: live set (exact) = FAIL", mac_path, ["--expect-exact"], "FAIL")
    bp_case("build path: --build-path warn wins", mac_path, ["--expect-exact", "--build-path", "warn"], "WARN")
    bp_case("build path: /home/<name>/ (fail)", b"x /home/bob/.cargo/registry/src/y", ["--build-path", "fail"], "FAIL")
    bp_case("build path: C:\\Users\\<name>\\ (fail)", b"x C:\\Users\\carol\\src\\a.rs y", ["--build-path", "fail"], "FAIL")
    bp_case("build path: CI runner is not a person", b"x /Users/runner/work/SDL/SDL/a.c y", ["--build-path", "fail"], None)
    bp_case("build path: remapped paths are clean", b"x /src/melonDS-2.0/src/a.cpp /cargo/registry/src/b.rs y", ["--build-path", "fail"], None)
    shutil.rmtree(scratch)
    print("selftest: %d OK, %d WRONG" % (ok, bad))
    return bad == 0


# ---------------------------------------------------------------------------------------------------------------------
# [AND-14-HAZIRLIK] Self-test of the APK rule: a synthetic good APK (binary manifest made here, no SDK) and one bad copy per rule

def axml_encode(root, utf8=False):
    """root = (tag, [(attr, value)], [children]) -> Android binary XML (a minimal writer for the self-test; values: str, bool, int)."""
    strings = []

    def sid(x):
        if x not in strings:
            strings.append(x)
        return strings.index(x)

    def walk(n):
        sid(n[0])
        for a, v in n[1]:
            sid(a)
            if isinstance(v, str):
                sid(v)
        for c in n[2]:
            walk(c)
    walk(root)
    enc = []
    for x in strings:
        if utf8:
            u = x.encode("utf-8")
            enc.append(bytes([len(x)]) + bytes([len(u)]) + u + b"\0")
        else:
            enc.append(struct.pack("<H", len(x)) + x.encode("utf-16le") + b"\0\0")
    offs, blob = [], b""
    for e in enc:
        offs.append(len(blob))
        blob += e
    blob += b"\0" * (-len(blob) % 4)
    hdr = 28
    pool = struct.pack("<HHIIIIII", 0x0001, hdr, hdr + 4 * len(strings) + len(blob), len(strings), 0, 0x100 if utf8 else 0,
                       hdr + 4 * len(strings), 0) + b"".join(struct.pack("<I", x) for x in offs) + blob
    body = []

    def emit(n):
        attrs = b""
        for a, v in n[1]:
            if isinstance(v, bool):
                dt, data, raw = 0x12, 0xFFFFFFFF if v else 0, 0xFFFFFFFF
            elif isinstance(v, int):
                dt, data, raw = 0x10, v, 0xFFFFFFFF
            else:
                dt, data, raw = 0x03, sid(v), sid(v)
            attrs += struct.pack("<IIIHBBI", 0xFFFFFFFF, sid(a), raw, 8, 0, dt, data)
        size = 36 + len(attrs)
        body.append(struct.pack("<HHIII", 0x0102, 16, size, 1, 0xFFFFFFFF) + struct.pack("<IIHHHHHH", 0xFFFFFFFF, sid(n[0]), 20, 20,
                                                                                      len(n[1]), 0, 0, 0) + attrs)
        for c in n[2]:
            emit(c)
        body.append(struct.pack("<HHIII", 0x0103, 16, 24, 1, 0xFFFFFFFF) + struct.pack("<II", 0xFFFFFFFF, sid(n[0])))
    emit(root)
    chunks = pool + b"".join(body)
    return struct.pack("<HHI", 0x0003, 8, 8 + len(chunks)) + chunks


def synth_apk(rnd, room_static, channel="live", pkg=None, debuggable=None, backup=False, cleartext=None, nsc=False,
              perms=("INTERNET", "ACCESS_NETWORK_STATE", "RECORD_AUDIO"), extra_components=(), target_sdk=36, min_sdk=26,
              abis=("arm64-v8a",), extra_members=(), label=None, signed=None, test_marks=False, live_line=True,
              exported_provider=False, utf8=False, channel_meta=None, licences=True, perm_tag="uses-permission"):
    """A synthetic Octoblast APK as bytes (random bytes stand in for code; never a real build)."""
    pkg = pkg or (APK_LIVE_ID if channel == "live" else APK_TEST_ID_PREFIX)
    dbg = (channel == "test") if debuggable is None else debuggable
    app_attrs = [("label", "@x"), ("allowBackup", backup)]
    if dbg:
        app_attrs.append(("debuggable", True))
    if cleartext is not None:
        app_attrs.append(("usesCleartextTraffic", cleartext))
    if nsc:
        app_attrs.append(("networkSecurityConfig", 0x7F100000))
    act = ("activity", [("name", "com.octoblast.app.OctoblastActivity"), ("exported", True)],
           [("intent-filter", [], [("action", [("name", "android.intent.action.MAIN")], []),
                                   ("category", [("name", "android.intent.category.LAUNCHER")], [])])])
    prov = ("provider", [("name", "com.octoblast.app.CalendarProvider"), ("exported", exported_provider), ("grantUriPermissions", True)], [])
    kids = [act, prov, ("meta-data", [("name", "octoblast.channel"), ("value", channel_meta or channel)], [])] + list(extra_components)
    man = ("manifest", [("package", pkg), ("versionCode", 3700), ("versionName", "3.7.0")],
           [("uses-sdk", [("minSdkVersion", min_sdk), ("targetSdkVersion", target_sdk)], [])] +
           [(perm_tag, [("name", "android.permission." + p)] if isinstance(p, str) else   # ("NAME", maxSdkVersion)
             [("name", "android.permission." + p[0]), ("maxSdkVersion", p[1])], []) for p in perms] +
           [("application", app_attrs, kids)])
    libmain = b"\x7fELF" + bytes(rnd.getrandbits(8) for _ in range(300)) + room_static.encode() + b"\0lockstep\0"
    if live_line:
        libmain += b"\0live channel: no automation\0"
    if channel == "test" or test_marks:
        libmain += b"\0octoblast_test_env.txt\0automation: app port\0"
    lab = label or ("Octoblast" if channel == "live" else "Octoblast TEST")
    members = [("AndroidManifest.xml", axml_encode(man, utf8)), ("classes.dex", b"dex\n035\0" + bytes(rnd.getrandbits(8) for _ in range(500))),
               ("resources.arsc", b"\x02\x00\x0c\x00" + lab.encode("utf-16le") + b"\0\0"),
               ("res/mipmap-hdpi-v4/ic_launcher.png", b"\x89PNG\r\n\x1a\n" + b"\0" * 20),
               ("assets/octoblast_assets.txt", b"assets/assets/background.png\n"),
               ("assets/assets/background.png", b"\x89PNG\r\n\x1a\n" + b"\0" * 20)]
    for a in abis:
        members += [("lib/%s/libmain.so" % a, libmain), ("lib/%s/libSDL2.so" % a, b"\x7fELF" + b"\0" * 64)]
    mod = licences_module()
    if licences and mod is not None:   # [3.7 V-LISANS]
        members += [("assets/LICENSES/" + n, t) for n, t in mod.folder(mod.load(), "android", lab, "3.7.0").items()]
    merged = dict(members)
    merged.update(dict(extra_members))   # an extra member replaces a member of the same name
    bio = io.BytesIO()
    with zipfile.ZipFile(bio, "w", zipfile.ZIP_STORED) as z:
        for n, d in merged.items():
            z.writestr(n, d)
    raw = bio.getvalue()
    if signed:
        eocd = raw.rfind(b"PK\x05\x06")
        cd_off = struct.unpack_from("<I", raw, eocd + 16)[0]
        cert = b"CN=Octoblast release" if signed == "good" else b"CN=Octoblast throwaway debug key"
        blkb = b"\0" * 8 + cert + b"\0" * 8 + b"APK Sig Block 42"
        raw = raw[:cd_off] + blkb + raw[cd_off:eocd] + raw[eocd:eocd + 16] + struct.pack("<I", cd_off + len(blkb)) + raw[eocd + 20:]
    return raw


def selftest_apk(scratch):
    """Good synthetic APKs must pass and every planted problem must fail with its own rule."""
    if os.path.exists(scratch):
        shutil.rmtree(scratch)
    os.makedirs(scratch)
    rnd = random.Random(777)
    static = "ab" * 32     # a made-up 64-hex "desktop static"
    other = "cd" * 32
    ok = bad = 0
    # the permission list of this file equals the one of android/tools/andsec_apk_check.py (when that file is next to this one)
    lst = apk_permissions_from_andsec()
    good = lst is None or lst == APK_PERMISSIONS
    ok, bad = (ok + 1, bad) if good else (ok, bad + 1)
    print("%-44s want %-14s got %-40s %s" % ("permission list = andsec_apk_check.py", "equal", "equal" if good else "DIFFERENT", "OK" if good else "WRONG"))
    fake_rom = bytes(rnd.getrandbits(8) for _ in range(200))

    def case(name, rule, apk, argv=(), warn=None):
        nonlocal ok, bad
        d = os.path.join(scratch, "case")
        if os.path.exists(d):
            shutil.rmtree(d)
        os.makedirs(d)
        open(os.path.join(d, "Octoblast-test.apk"), "wb").write(apk)
        cfg = parse_args(["--addr", "198.18.200.42", "--no-local-rules", "--expect-room-static", static, "--expect-room-policy", "lockstep",
                          "--require-apk"] + list(argv) + [d])
        a = Audit(cfg)
        a.run(cfg.paths)
        fails = sorted({f[1] for f in a.findings if f[0] == "FAIL"})
        if rule is None:
            good = not fails
        else:
            good = rule in fails
        ok, bad = (ok + 1, bad) if good else (ok, bad + 1)
        print("%-44s want %-14s got %-40s %s" % (name, rule or "PASS", ",".join(fails) or "PASS", "OK" if good else "WRONG"))

    G = lambda **k: synth_apk(rnd, static, **k)   # noqa: E731
    case("good live APK, unsigned", None, G(), ["--apk-signature", "absent"])
    case("good live APK, signed with a release key", None, G(signed="good"), ["--apk-signature", "required"])
    case("good live APK, UTF-8 string pool", None, G(utf8=True))
    case("good TEST APK", None, G(channel="test"), ["--apk-channel", "test"])
    case("TEST APK in a live set", "APK-ID", G(channel="test"))
    case("live APK in a TEST set", "APK-ID", G(), ["--apk-channel", "test"])
    case("wrong application id", "APK-ID", G(pkg="com.example.other"))
    case("channel meta-data says test", "APK-CHANNEL", G(channel_meta="test"))
    case("live APK is debuggable", "APK-DEBUGGABLE", G(debuggable=True))
    case("TEST APK is not debuggable", "APK-DEBUGGABLE", G(channel="test", debuggable=False), ["--apk-channel", "test"])
    case("allowBackup true", "APK-BACKUP", G(backup=True))
    case("cleartext traffic allowed", "APK-CLEARTEXT", G(cleartext=True))
    case("a networkSecurityConfig", "APK-CLEARTEXT", G(nsc=True))
    case("permission not on the list (CAMERA)", "APK-PERMISSION", G(perms=("INTERNET", "CAMERA")))
    case("permission not on the list (READ_SMS)", "APK-PERMISSION", G(perms=("INTERNET", "READ_SMS")))
    wes = "WRITE_EXTERNAL_STORAGE"   # [3.7 S-PAKET]
    case("WRITE_EXTERNAL_STORAGE up to SDK 28", None, G(perms=("INTERNET", (wes, 28))))
    case("WRITE_EXTERNAL_STORAGE up to SDK 26", None, G(perms=("INTERNET", (wes, 26))))
    case("WRITE_EXTERNAL_STORAGE without a limit", "APK-PERMISSION", G(perms=("INTERNET", wes)))
    case("WRITE_EXTERNAL_STORAGE up to SDK 29", "APK-PERMISSION", G(perms=("INTERNET", (wes, 29))))
    case("WRITE_EXTERNAL_STORAGE, limit as text", "APK-PERMISSION", G(perms=("INTERNET", (wes, "28"))))
    case("WRITE_EXTERNAL_STORAGE twice, once unlimited", "APK-PERMISSION", G(perms=((wes, 28), wes)))
    case("the same through uses-permission-sdk-23", "APK-PERMISSION", G(perms=(wes,), perm_tag="uses-permission-sdk-23"))
    case("READ_EXTERNAL_STORAGE up to SDK 28", "APK-PERMISSION", G(perms=("INTERNET", ("READ_EXTERNAL_STORAGE", 28))))
    case("a service component", "APK-COMPONENT", G(extra_components=[("service", [("name", "x.S"), ("exported", False)], [])]))
    case("a receiver component", "APK-COMPONENT", G(extra_components=[("receiver", [("name", "x.R")], [])]))
    case("a second exported activity", "APK-COMPONENT", G(extra_components=[("activity", [("name", "x.Other"), ("exported", True)], [])]))
    case("an exported provider", "APK-COMPONENT", G(exported_provider=True))
    case("targetSdk 37", "APK-SDK", G(target_sdk=37))
    case("minSdk 21", "APK-SDK", G(min_sdk=21))
    case("an x86_64 library", "APK-ABI", G(abis=("arm64-v8a", "x86_64")))
    case("no arm64-v8a library", "APK-ABI", G(abis=("armeabi-v7a",)))
    case("a ROM inside (by name)", "ROM-NAME", G(extra_members=[("assets/assets/game.nds", fake_rom)]))
    case("a ROM inside (by name) is also an entry", "APK-ENTRY", G(extra_members=[("assets/assets/game.nds", fake_rom)]))
    case("bios7.bin inside", "BIOS-NAME", G(extra_members=[("assets/assets/bios7.bin", fake_rom)]))
    case("a save file inside", "SAVE", G(extra_members=[("assets/assets/blt2_slot1.sav", fake_rom)]))
    case("a settings file inside", "USERFILE", G(extra_members=[("assets/assets/launcher_settings.json", b"{}")]))
    case("a keystore inside", "KEY-NAME", G(extra_members=[("assets/assets/release.keystore", b"x")]))
    case("an unknown member (notes.txt)", "APK-ENTRY", G(extra_members=[("notes.txt", b"x")]))
    case("private address in a text asset", "ADDR", G(extra_members=[("assets/octoblast_assets.txt", b"198.18.200.42\n")]))
    case("private address in libmain.so", "ADDR", G(extra_members=[("lib/arm64-v8a/libmain.so", b"\x7fELF" + b"198.18.200.42" + static.encode() + b"lockstep live channel: no automation")]))
    case("build machine path in libmain.so (live)", "BUILD-PATH", G(extra_members=[("lib/arm64-v8a/libmain.so", b"\x7fELF" + b"/Users/alice/work/a.cpp\0" + static.encode() + b"lockstep live channel: no automation")]),
         ["--build-path", "fail"])
    case("room static of another build", "APK-ROOM", synth_apk(rnd, other))
    case("TEST strings in the live libmain.so", "APK-TESTMARK", G(test_marks=True))
    case("live libmain.so without the live line", "APK-TESTMARK", G(live_line=False))
    case("live app named TEST", "APK-LABEL", G(label="Octoblast TEST"))
    case("app name missing", "APK-LABEL", G(label="Something"))
    case("unsigned but signature required", "APK-SIGNATURE", G(), ["--apk-signature", "required"])
    case("signed but must be unsigned", "APK-SIGNATURE", G(signed="good"), ["--apk-signature", "absent"])
    case("live APK signed with the throw-away key", "APK-DEBUGKEY", G(signed="debug"))
    case("an APK without assets/LICENSES", "LICENCE", G(licences=False))   # [3.7 V-LISANS]
    case("an APK with a cut GPL text", "LICENCE", G(extra_members=[("assets/LICENSES/LICENSE-GPL-3.0.txt", b"GNU GENERAL PUBLIC LICENSE\n")]))
    case("an .apk that is not an APK", "APK-ENTRY", b"PK\x05\x06" + b"\0" * 18)
    # the TEST APK is allowed to carry the throw-away key
    case("TEST APK signed with a throw-away key", None, G(channel="test", signed="debug"), ["--apk-channel", "test"])
    # no APK at all with --require-apk
    d = os.path.join(scratch, "empty")
    os.makedirs(d)
    open(os.path.join(d, "KURULUM-INSTALL.txt"), "w").write("x\n")
    cfg = parse_args(["--addr", "198.18.200.42", "--no-local-rules", "--require-apk", d])
    a = Audit(cfg)
    a.run(cfg.paths)
    good = "APK-NONE" in {f[1] for f in a.findings if f[0] == "FAIL"}
    ok, bad = (ok + 1, bad) if good else (ok, bad + 1)
    print("%-44s want %-14s got %-40s %s" % ("--require-apk with no APK", "APK-NONE", "APK-NONE" if good else "-", "OK" if good else "WRONG"))
    shutil.rmtree(scratch)
    print("selftest_apk: %d OK, %d WRONG" % (ok, bad))
    return bad == 0


def parse_args(argv):
    ap = argparse.ArgumentParser(description="Content audit of the public v3 packages (docs/V3_PKG.md).")
    ap.add_argument("paths", nargs="*", help="folders, .app bundles, .zip/.tar.gz files or single files")
    ap.add_argument("--addr", action="append", help="a server address that must not appear (repeatable; "
                    "BLT2_VPS_ADDR and the local forbidden list are read as well)")
    ap.add_argument("--no-addr", action="store_true", help="accept that no server address is known")
    ap.add_argument("--no-local-rules", action="store_true", help="do not read <git common dir>/info/forbidden")
    ap.add_argument("--bios-dir", help="real BIOS/firmware files (a scratch copy) for the embedded-content search")
    ap.add_argument("--rom", help="the ROM, for the embedded-content search")
    ap.add_argument("--freebios-data", default=FREEBIOS_DATA,
                    help="[E-FREEBIOS] melonDS src/FreeBIOS_Data.h: names the embedded open-source BIOS in each executable")
    ap.add_argument("--expect-brand", help="the public name the metadata must carry (e.g. Octoblast): bundle names, "
                    "NACP titles and one exe's VERSIONINFO ProductName start with it")
    ap.add_argument("--expect-exact", action="store_true", help="... and equal it (per-channel package checks)")
    ap.add_argument("--allow-doc", action="append", default=[], help="a Markdown file name allowed in the package")
    ap.add_argument("--extra-sha1", action="append", default=[], help=argparse.SUPPRESS)
    ap.add_argument("--json", help="also write the report as JSON to this file")
    ap.add_argument("--build-path", choices=("fail", "warn", "auto"), default="auto",
                    help="[SEC-7] BUILD-PATH (the build machine's user name inside a binary): fail, warn, or auto "
                    "(default: fail for the live set = --expect-brand Octoblast --expect-exact, warn otherwise)")
    ap.add_argument("--apk-channel", choices=("live", "test"), default="live",
                    help="[AND-14] the channel an APK in the paths must be (default live: id com.octoblast.app, not debuggable)")
    ap.add_argument("--apk-signature", choices=("any", "required", "absent"), default="any",
                    help="[AND-14] APK must be signed (required), unsigned (absent: the set before the owner's signing step) or either")
    ap.add_argument("--apk-abi", action="append", help="[AND-14] the native ABI folder(s) an APK may hold (default arm64-v8a)")
    ap.add_argument("--expect-room-static", help="[AND-14] 64 hex: the desktop room static identity (blt2 --print-identity, static=) "
                    "that libmain.so of the APK must carry")
    ap.add_argument("--expect-room-policy", help="[AND-14] the engine policy word (policy= of --print-identity) libmain.so must carry")
    ap.add_argument("--require-apk", action="store_true", help="[AND-14] FAIL when no APK is found in the paths")
    ap.add_argument("--selftest", metavar="SCRATCH", help="run the self-test in SCRATCH (deleted afterwards)")
    cfg = ap.parse_args(argv)
    cfg.build_path_fail = cfg.build_path == "fail" or (
        cfg.build_path == "auto" and bool(cfg.expect_exact) and (cfg.expect_brand or "") == LIVE_BRAND)
    cfg.allow_doc = {x.lower() for x in cfg.allow_doc} | DEFAULT_ALLOW_DOC
    cfg.extra_sha1 = {x.lower() for x in cfg.extra_sha1}
    cfg.apk_abi = cfg.apk_abi or ["arm64-v8a"]
    if cfg.expect_room_static and not re.fullmatch(r"[0-9a-f]{64}", cfg.expect_room_static):
        ap.error("--expect-room-static must be 64 lower-case hex digits")
    return cfg


def main(argv):
    cfg = parse_args(argv)
    if cfg.selftest:
        good = selftest(cfg.selftest)
        good = selftest_apk(cfg.selftest.rstrip("/") + "-apk") and good   # [AND-14-HAZIRLIK]
        return 0 if good else 1
    if not cfg.paths:
        print("v3_audit: no path given", file=sys.stderr)
        return 2
    a = Audit(cfg)
    a.run(cfg.paths)
    good = a.report()
    if cfg.json:
        with open(cfg.json, "w") as f:
            json.dump(a.to_json(), f, indent=1, ensure_ascii=False)
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
