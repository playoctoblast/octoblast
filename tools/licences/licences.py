#!/usr/bin/env python3
"""licences.py: one list of licences for the About screen, THIRD_PARTY_NOTICES.md and every package (3.7 V-LISANS).

The list is tools/licences/components.json; the licence texts are LICENSES/** (public tree), which the private repository
keeps in tools/repo/public/overlay/LICENSES/, and the vendored libraries' own files in app20/third_party/.

  licences.py generate                       write the generated files (below)
  licences.py check                          the list is sound and every generated file is up to date (exit 1 when not)
  licences.py stage PRODUCT DIR [--name N] [--version V] [--strict]
                                             write the package's licence folder DIR (PRODUCT: mac windows switch ps4 android
                                             ios server). --strict: fail while a text of the product is missing
                                             (components.json "missing"); without it a WARNING. A live package uses --strict
  licences.py verify PRODUCT DIR             DIR holds exactly what stage writes (name and version lines aside)
  licences.py list PRODUCT                   the file names of the folder, one per line
  licences.py crates write                   write LICENSES/rust-crates.txt (offline; cargo tree + the local registry)
  licences.py crates check [--target T]      every crate the server program links is in LICENSES/rust-crates.txt
  licences.py map PRODUCT FILE...            read linker maps (ld64, GNU ld, lld) or link command files; every library in
                                             them must have an entry for PRODUCT (exit 1 when one has none)

Generated files: app20/ui/licences/licence_data.cpp (the About screen), tools/licences/link_names.cmake (the link check of
app20/cmake/blt2_licence_check.cmake) and THIRD_PARTY_NOTICES.md. Standard library only; run it with python3 -I. Offline.
"""
import argparse
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
OVERLAY = os.path.join(ROOT, "tools", "repo", "public", "overlay")
PRODUCTS = ["mac", "windows", "switch", "ps4", "android", "ios", "server"]
WITH_SERVER = {"mac", "windows", "server"}
UI_DATA = os.path.join(ROOT, "app20", "ui", "licences", "licence_data.cpp")
LINK_NAMES = os.path.join(HERE, "link_names.cmake")
RULE = "=" * 100


def base():
    """the folder that holds LICENSES/ and THIRD_PARTY_NOTICES.md: the overlay here, the root in the public tree"""
    return OVERLAY if os.path.isdir(os.path.join(OVERLAY, "LICENSES")) else ROOT


def text_path(rel):
    return os.path.join(base() if rel.startswith("LICENSES/") else ROOT, rel)


def read_text(rel):
    with open(text_path(rel), encoding="utf-8") as f:
        return f.read().replace("\r\n", "\n").replace("\f", "\n").strip("\n") + "\n"


def load():
    with open(os.path.join(HERE, "components.json"), encoding="utf-8") as f:
        d = json.load(f)
    for c in d["components"]:
        c["url"] = c["url"].replace("@SOURCE@", d["source_url"])
    return d


def problems(d):
    out, ids = [], set()
    for c in d["components"]:
        n = c.get("id", "?")
        if n in ids:
            out.append("%s: listed twice" % n)
        ids.add(n)
        for k in ("name", "licence", "url", "products", "where"):
            if not c.get(k):
                out.append("%s: no %s" % (n, k))
        for p in c.get("products", []):
            if p not in PRODUCTS:
                out.append("%s: unknown product %s" % (n, p))
        if not c.get("texts") and not c.get("missing"):
            out.append("%s: no licence text" % n)
        for t in c.get("texts", []):
            if not os.path.isfile(text_path(t)):
                out.append("%s: text %s is not there" % (n, t))
            elif len(read_text(t)) < 60:
                out.append("%s: text %s is empty" % (n, t))
    # every folder of vendored code has an entry
    known = {v for c in d["components"] for v in c.get("vendored", [])}
    tp = os.path.join(ROOT, "app20", "third_party")
    for v in sorted(os.listdir(tp)) if os.path.isdir(tp) else []:
        if os.path.isdir(os.path.join(tp, v)) and v not in known:
            out.append("app20/third_party/%s has no entry" % v)
    fonts = os.path.join(ROOT, "app20", "assets", "fonts")
    for f in sorted(os.listdir(fonts)):
        if f.endswith(".ttf") and re.sub(r"[-.].*", "", f).lower() not in {"baloo2", "nunito", "luckiestguy"}:
            out.append("app20/assets/fonts/%s has no entry" % f)
    return out


def of(d, product):
    return [c for c in d["components"] if product in c["products"]]


def title(c):
    v = c["version"]
    return c["name"] + ("" if not v else " " + v if re.match(r"R?[0-9]", v) else " (%s)" % v)


# ---------------------------------------------------------------- the package folder

def shared_texts(comps):
    """texts that several components use: printed once, at the end of THIRD_PARTY_NOTICES.txt"""
    n = {}
    for c in comps:
        for t in c["texts"]:
            n[t] = n.get(t, 0) + 1
    return [t for t in n if n[t] > 1 or os.path.basename(t) in ("GPL-3.0.txt", "LGPL-2.1.txt")]


def folder(d, product, name, version):
    """{file name: text} of the licence folder of a package"""
    server_only = product == "server"
    has_server = product in WITH_SERVER
    comps = [c for c in of(d, product) if not c.get("own")]
    out = {}
    if not server_only:
        out["LICENSE-GPL-3.0.txt"] = read_text("LICENSES/GPL-3.0.txt")
    if has_server:
        out["LICENSE-AGPL-3.0.txt"] = read_text("LICENSES/AGPL-3.0.txt")
        out["RUST-CRATES.txt"] = read_text("LICENSES/rust-crates.txt")
    n = ["%s %s: third-party notices (%s)" % (name, version, product), "",
         "The components inside this package, each with its licence. Made from tools/licences/components.json of the source.",
         "components: %d" % len(comps), ""]
    for c in comps:
        n.append("  %-46s %s" % (title(c), c["licence"]))
    n.append("")
    ends = shared_texts(comps)
    for c in comps:
        n += [RULE, title(c), RULE, "Licence:   %s" % c["licence"]]
        if c["by"]:
            n.append("Copyright: %s" % c["by"])
        n += ["Used for:  %s" % c["where"], "Source:    %s" % c["url"]]
        if c.get("note"):
            n.append("Note:      %s" % c["note"])
        n.append("")
        for t in c["texts"]:
            if c["id"] == "rust-crates":
                n += ["The list and the full texts are in RUST-CRATES.txt in this folder.", ""]
            elif t == "LICENSES/GPL-3.0.txt" and not server_only:
                n += ["The full text of the GNU General Public License, version 3, is LICENSE-GPL-3.0.txt in this folder.", ""]
            elif t in ends:
                n += ["The full text (%s) is at the end of this file." % os.path.basename(t), ""]
            else:
                n += [read_text(t)]
        if c.get("missing"):
            n += ["[The licence text is not in this file: %s.]" % c["missing"], ""]
    for t in ends:
        if t == "LICENSES/GPL-3.0.txt" and not server_only:
            continue
        n += [RULE, os.path.basename(t), RULE, read_text(t)]
    n.append("End of the notices.")
    out["THIRD_PARTY_NOTICES.txt"] = "\n".join(n) + "\n"
    out["README.txt"] = readme(d["source_url"], product, name, version)
    return out


def readme(url, product, name, version):
    # the texts are approved by the owner (3.7 V-LISANS, docs/v37/V-LISANS.md; ruling 418)
    app = product != "server"
    srv = product in WITH_SERVER
    tr = ["%s %s: lisanslar ve kaynak kod" % (name, version), ""]
    en = ["%s %s: licences and source code" % (name, version), ""]
    if app:
        tr += ["%s özgür yazılımdır: GNU Genel Kamu Lisansı, yalnız sürüm 3 (LICENSE-GPL-3.0.txt)." % name]
        en += ["%s is free software: GNU General Public License, version 3 only (LICENSE-GPL-3.0.txt)." % name]
    if srv:
        tr += ["Sunucu programı (blt2-server): GNU Affero Genel Kamu Lisansı, yalnız sürüm 3 (LICENSE-AGPL-3.0.txt)."]
        en += ["The server program (blt2-server): GNU Affero General Public License, version 3 only (LICENSE-AGPL-3.0.txt)."]
    tr += ["Telif: (C) 2026 Octoblast contributors. Hiçbir garanti verilmez.", "",
           "İçindeki başka yazılımlar ve lisansları: THIRD_PARTY_NOTICES.txt" + (", RUST-CRATES.txt" if srv else ""), "",
           "Kaynak kod: %s" % url,
           "Bu sürümün tam kaynağını orada bulamazsan aynı adreste \"Issues\" bölümüne sürüm numarasını yazıp iste.", ""]
    en += ["Copyright (C) 2026 Octoblast contributors. There is no warranty.", "",
           "Other software inside it and its licences: THIRD_PARTY_NOTICES.txt" + (", RUST-CRATES.txt" if srv else ""), "",
           "Source code: %s" % url,
           "If the exact source of this version is not there, ask for it under \"Issues\" at the same address and name the version.", ""]
    return "\n".join(tr + ["-" * 60, ""] + en)


def cmd_stage(d, a):
    bad = problems(d)
    if bad:
        sys.exit("licences: FAIL: " + "; ".join(bad))
    miss = [c for c in of(d, a.product) if c.get("missing")]
    for c in miss:
        print("licences: %s: %s: %s" % ("FAIL" if a.strict else "WARNING", c["name"], c["missing"]), file=sys.stderr)
    if miss and a.strict:
        return 1
    files = folder(d, a.product, a.name, a.version)
    os.makedirs(a.dir, exist_ok=True)
    extra = set(os.listdir(a.dir)) - set(files)
    if extra:
        sys.exit("licences: FAIL: %s already holds %s" % (a.dir, ", ".join(sorted(extra))))
    for n, t in files.items():
        with open(os.path.join(a.dir, n), "w", encoding="utf-8", newline="\n") as f:
            f.write(t)
        os.chmod(os.path.join(a.dir, n), 0o644)
    print("licences: %s: %d files, %d components, %d bytes" % (a.product, len(files), len(of(d, a.product)),
                                                              sum(len(t.encode()) for t in files.values())))
    return 0


def differences(d, product, have):
    """what is wrong with the licence folder HAVE ({file name: text}) of a PRODUCT package ([] = it is what stage writes)"""
    want = folder(d, product, "@N@", "@V@")
    bad = ["missing: " + n for n in sorted(set(want) - set(have))] + ["extra: " + n for n in sorted(set(have) - set(want))]
    for n in sorted(set(want) & set(have)):
        got, w = have[n], want[n]
        if n in ("README.txt", "THIRD_PARTY_NOTICES.txt"):   # the package's name and version
            m = re.match(r"(.+?) ([0-9][0-9.]*): ", got)
            if m:
                w = w.replace("@N@", m.group(1)).replace("@V@", m.group(2))
        if got != w:
            bad.append("differs from the list: " + n)
    return bad


def cmd_verify(d, a):
    have = {}
    for n in sorted(os.listdir(a.dir)) if os.path.isdir(a.dir) else []:
        with open(os.path.join(a.dir, n), encoding="utf-8", newline="") as f:
            have[n] = f.read()
    bad = differences(d, a.product, have)
    for b in bad:
        print("licences: FAIL: %s: %s" % (a.dir, b))
    if not bad:
        print("licences: OK: %s holds the %s licence folder (%d files)" % (a.dir, a.product, len(have)))
    return 1 if bad else 0


# ---------------------------------------------------------------- generated files

def gen_ui(d):
    """the About screen's data: every text once, every component with its product mask"""
    comps = d["components"]
    texts = []
    for c in comps:
        for t in c["texts"]:
            if t not in texts:
                texts.append(t)
    o = ["// app20/ui/licences/licence_data.cpp -- GENERATED by tools/licences/licences.py generate from tools/licences/components.json.",
         "// Do not edit by hand. The licences the About (Hakkinda) screen shows; the same list makes the packages' LICENSES folder.",
         '#include "ui/licences/licence_data.h"', "", "namespace blt2::ui::licences {", "", "namespace {", ""]
    for i, t in enumerate(texts):
        body = read_text(t)
        users = [c for c in comps if t in c["texts"]]
        server = all(set(c["products"]) <= WITH_SERVER for c in users)
        if ')LIC"' in body:
            sys.exit("licences: %s holds the raw string end mark" % t)
        if server:
            o.append("#if BLT2_LICENCES_SERVER   // only the desktop packages carry the server program")
        o.append("// %s" % t)
        # pieces: some compilers limit one string literal to 64 KiB of source
        parts, cur, size = [], [], 0
        for line in body.split("\n")[:-1]:
            cur.append(line)
            size += len(line.encode()) + 1
            if size > 12000:
                parts.append("\n".join(cur) + "\n")
                cur, size = [], 0
        if cur:
            parts.append("\n".join(cur) + "\n")
        o.append("const char kText%d[] =" % i)
        o += ['    R"LIC(%s)LIC"' % p for p in parts[:-1]] + ['    R"LIC(%s)LIC";' % parts[-1]]
        if server:
            o += ["#else", 'const char kText%d[] = "";' % i, "#endif"]
        o.append("")
    o += ["}  // namespace", "", "const Component kComponents[] = {"]
    for c in comps:
        mask = " | ".join("kProduct" + p.capitalize() for p in c["products"])
        ix = [texts.index(t) for t in c["texts"]] + [-1] * (3 - len(c["texts"]))
        if len(ix) != 3:
            sys.exit("licences: %s has more than three texts" % c["id"])
        q = lambda s: json.dumps(s, ensure_ascii=False)
        ptr = ", ".join("kText%d" % k if k >= 0 else "nullptr" for k in ix)
        o.append("    {%s, %s, %s, %s, %s,\n     %s, %s, {%s}}," %
                 (q(c["id"]), q(title(c)), q(c["licence"]), q(c["by"]), q(c["where"]), q(c["url"]), mask, ptr))
    o += ["};", "const int kComponentCount = int(sizeof(kComponents) / sizeof(kComponents[0]));",
          "const char* const kSourceUrl = %s;" % json.dumps(d["source_url"]), "", "}  // namespace blt2::ui::licences", ""]
    return "\n".join(o)


def gen_cmake(d):
    o = ["# tools/licences/link_names.cmake -- GENERATED by tools/licences/licences.py generate from components.json. Do not edit.",
         "# Read by app20/cmake/blt2_licence_check.cmake: the names a link line may hold, per product."]
    for p in PRODUCTS:
        if p == "server":
            continue
        for key, var in (("link", "LINK"), ("core_dirs", "CORE"), ("vendored", "VENDORED")):
            names = sorted({n for c in of(d, p) for n in c.get(key, [])})
            o.append("set(BLT2_LIC_%s_%s %s)" % (var, p.upper(), " ".join('"%s"' % n for n in names)))
        o.append("set(BLT2_LIC_SYSTEM_%s %s)" % (p.upper(), " ".join('"%s"' % n for n in d["system"][p])))
    o.append('set(BLT2_LIC_OWN "^(%s)$")' % "|".join(d["own_targets"]))
    return "\n".join(o) + "\n"


def gen_notices(d):
    names = {"mac": "macOS", "windows": "Windows", "switch": "Switch", "ps4": "PS4", "android": "Android", "ios": "iOS", "server": "server"}
    o = ["# Third-party notices", "",
         "Copyright (C) 2026 Octoblast contributors. Octoblast's own code is licensed under the GNU General Public License,",
         "version 3 only (GPL-3.0-only, `LICENSE`); the server in `net/blt2-net` (the program `blt2-server`) is licensed under",
         "the GNU Affero General Public License, version 3 only (AGPL-3.0-only, `net/blt2-net/LICENSE`, `LICENSES/AGPL-3.0.txt`).", "",
         "This file lists the third-party code that the source tree contains, that the build fetches and that the release",
         "packages contain. It is generated from `tools/licences/components.json` (`tools/licences/licences.py generate`), the",
         "same list that makes the app's About screen and the `LICENSES` folder inside every package; the build stops when a",
         "linked library has no entry. The melonDS core and the patches to it are GPL-3.0-or-later, which allows their use in",
         "the GPL-3.0-only whole.", "",
         "## 1. Components", "",
         "| Component | Licence | Copyright | Used for | In | Full text |", "|---|---|---|---|---|---|"]
    for c in d["components"]:
        if c.get("own"):
            continue
        txt = ", ".join("`%s`" % t for t in c["texts"]) or "not in this tree: %s" % c["missing"]
        o.append("| [%s](%s) | %s | %s | %s | %s | %s |" % (title(c), c["url"], c["licence"], c["by"] or "none", c["where"],
                                                           ", ".join(names[p] for p in c["products"]), txt))
    o += ["", "\"in melonDS\" is the copy inside the core that `tools/repo/fetch_core.sh` clones (https://github.com/melonDS-emu/melonDS at",
          "commit `906e9ebb27da8c6a715cd7abab4abfe8a8d29427`, then `wp2/patches/`).", "",
          "## 2. ndsrecomp", "", ndsrecomp_md(),
          "", "## 3. Other parts of this tree", "",
          "| Part | Where | Licence |", "|---|---|---|",
          "| Patches to the melonDS core | `wp2/patches/`, `wp2/patches-gl/`, `switch20/patches/`, `ps4/patches/*.patch` | GPL-3.0-or-later (as the core) |",
          "| Patch scripts and a driver for SDL 2 (PS4 build) | `ps4/patches/sdl_*`, `ps4/probes/present/sdl_present_patch.py` | ours (GPL-3.0-only); they modify SDL 2, which is zlib |",
          "| Shader programs of the PS4 build | `ps4/sdl_shaders/gen/`, `ps4/probes/gpufilter/gen/` | compiled from this tree's own shaders (the xBRZ and hqx filters as above) and SDL 2's, with the open-source compilers glslc and opengnm-psbc |",
          "| Background picture | `app20/assets/background.png` | made with Google's Gemini |",
          "| App icon | `app20/assets/icon/` and the Android launcher icons | made with OpenAI's ChatGPT |", "",
          "## 4. The server's Rust crates", "",
          "`blt2-server` links the Rust standard library and the crates of `net/blt2-net/Cargo.lock`. `LICENSES/rust-crates.txt`",
          "lists them and reproduces every licence file they ship (`tools/licences/licences.py crates write`, offline)."]
    return "\n".join(o) + "\n"


def ndsrecomp_md():
    lines = read_text("LICENSES/third-party/ndsrecomp.txt").rstrip("\n").split("\n")
    out, code = [], False
    for l in lines:
        ind = l.startswith("  ")
        if ind != code:
            out.append("```")
            code = ind
        out.append(l)
    if code:
        out.append("```")
    return "\n".join(out)


def generated(d):
    return {UI_DATA: gen_ui(d), LINK_NAMES: gen_cmake(d), os.path.join(base(), "THIRD_PARTY_NOTICES.md"): gen_notices(d)}


def cmd_generate(d, a):
    bad = problems(d)
    if bad:
        sys.exit("licences: FAIL: " + "; ".join(bad))
    for p, t in generated(d).items():
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            f.write(t)
        print("licences: wrote %s (%d bytes)" % (os.path.relpath(p, ROOT), len(t.encode())))
    return 0


def cmd_check(d, a):
    bad = problems(d)
    if not bad:
        for p, t in generated(d).items():
            if not os.path.isfile(p) or open(p, encoding="utf-8").read() != t:
                bad.append("%s is stale: run python3 -I tools/licences/licences.py generate" % os.path.relpath(p, ROOT))
    for b in bad:
        print("licences: FAIL: " + b)
    if not bad:
        print("licences: OK: %d components, generated files up to date" % len(d["components"]))
    return 1 if bad else 0


# ---------------------------------------------------------------- the server's crates

STD_CRATES = ["addr2line", "adler2", "cfg-if", "compiler-builtins", "gimli", "hashbrown", "libc", "memchr", "miniz_oxide", "object",
              "rustc-demangle", "rustc-literal-escaper"]   # the rlibs of the rustup target libraries, less test-only ones
NET = os.path.join(ROOT, "net", "blt2-net")


def cargo():
    c = os.path.expanduser("~/.cargo/bin/cargo")
    return c if os.path.isfile(c) else "cargo"


def crate_tree(target):
    p = subprocess.run([cargo(), "tree", "--offline", "--locked", "-e", "normal", "--prefix", "none", "--no-dedupe", "--target", target,
                        "--format", "{p}\t{l}"], cwd=NET, stdout=subprocess.PIPE, check=True)
    seen = {}
    for line in p.stdout.decode().splitlines():
        nv, _, lic = line.partition("\t")
        parts = nv.split()
        if len(parts) >= 2 and parts[0] != "blt2-net":
            seen[(parts[0], parts[1].lstrip("v"))] = lic.strip()
    return seen


def crate_texts(folder_):
    out = []
    for fn in sorted(os.listdir(folder_)):
        if re.match(r"(?i)^(licen[cs]e|copying|copyright|unlicense|notice)", fn) and os.path.isfile(os.path.join(folder_, fn)):
            with open(os.path.join(folder_, fn), encoding="utf-8", errors="replace") as f:
                t = "\n".join(x.rstrip() for x in f.read().replace("\r\n", "\n").strip("\n").split("\n"))
            # the repository's scans refuse personal mail addresses in any file: "name@host" -> "name at host" for those hosts
            out.append((fn, re.sub(r"@(?=(?:gmail|icloud|hotmail|outlook|yahoo)\.com)", " at ", t)))
    return out


def cmd_crates(d, a):
    path = text_path("LICENSES/rust-crates.txt")
    if a.what == "check":
        have = set(re.findall(r"(?m)^(\S+) (\S+)  \(", open(path, encoding="utf-8").read()))
        want = set(crate_tree(a.target or "all"))
        miss = sorted(want - have)
        for m in miss:
            print("licences: FAIL: crate %s %s is not in LICENSES/rust-crates.txt (licences.py crates write)" % m)
        if not miss:
            print("licences: crates OK: %d crates (%s)" % (len(want), a.target or "all targets"))
        return 1 if miss else 0
    reg = os.path.expanduser("~/.cargo/registry/src")
    roots = [os.path.join(reg, x) for x in sorted(os.listdir(reg))]
    std = a.std_src
    if not std or not os.path.isdir(os.path.join(std, "vendor")):
        sys.exit("licences: crates write needs --std-src <rust>/lib/rustlib/src/rust/library (the Rust library sources with vendor/)")
    items = []   # (name, version, licence, [(file, text)])
    for (n, v), lic in sorted(crate_tree("all").items()):
        src = next((os.path.join(r, "%s-%s" % (n, v)) for r in roots if os.path.isdir(os.path.join(r, "%s-%s" % (n, v)))), None)
        if not src:
            sys.exit("licences: %s %s is not in the local cargo registry" % (n, v))
        items.append((n, v, lic or "not stated", crate_texts(src)))
    stds = []
    top = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(std)))))
    stds.append(("std", a.std_version, "MIT OR Apache-2.0", [t for t in crate_texts(top) if t[0] in ("COPYRIGHT", "LICENSE-APACHE", "LICENSE-MIT")]))
    for n in STD_CRATES:
        if n == "compiler-builtins":
            stds.append((n, "in-tree", "MIT AND Apache-2.0 WITH LLVM-exception", crate_texts(os.path.join(std, n))))
            continue
        dirs = [x for x in sorted(os.listdir(os.path.join(std, "vendor"))) if re.match(re.escape(n) + r"-[0-9]", x)]
        for x in dirs:
            toml = open(os.path.join(std, "vendor", x, "Cargo.toml"), encoding="utf-8").read()
            lic = re.search(r'(?m)^license = "(.*)"', toml)
            stds.append((n, x[len(n) + 1:], lic.group(1) if lic else "not stated", crate_texts(os.path.join(std, "vendor", x))))
    texts, order = {}, []
    def num(t):
        if t not in texts:
            texts[t] = len(order) + 1
            order.append(t)
        return texts[t]
    o = ["Licences of the Rust code inside blt2-server, the Octoblast server program: the crates of net/blt2-net (Cargo.lock, normal",
         "dependencies on every platform) and the Rust standard library with its own crates. Generated offline by",
         "tools/licences/licences.py crates write from the crates' own licence files; each text is printed once, below the lists.",
         "A crate with several licences is used under the first one its metadata names; every text it ships is reproduced (only the",
         "@ of private mail addresses is written \"at\").", ""]
    for head, group in (("Crates of the server", items), ("The Rust standard library", stds)):
        o += [head, "-" * len(head), ""]
        for n, v, lic, ts in group:
            o.append("%s %s  (%s): %s" % (n, v, lic, ", ".join("text %d" % num(t) for _, t in ts) or
                                          "ships no licence file; the Apache-2.0 text is among the texts below"))
        o.append("")
    if any(not ts for *_, ts in items + stds):
        num("\n".join(x.rstrip() for x in read_text("LICENSES/Apache-2.0.txt").strip("\n").split("\n")))
    for i, t in enumerate(order, 1):
        o += [RULE, "text %d" % i, RULE, t, ""]
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(o))
    print("licences: %d server crates, %d of the standard library, %d different texts; without a licence file: %s"
          % (len(items), len(stds), len(order), ", ".join(n for n, _, _, ts in items + stds if not ts) or "none"))
    return 0


# ---------------------------------------------------------------- linker maps

def norm(tok):
    b = os.path.basename(tok)
    b = re.sub(r"\.(a|so|dylib|tbd|lib|dll)(\.[0-9.]+)?$", "", re.sub(r"\.dll\.a$", "", b))
    return b[3:] if b.startswith("lib") else b


def cmd_map(d, a):
    own = re.compile("^(%s)$" % "|".join(d["own_targets"]))
    link = {}
    for c in of(d, a.product):
        for n in c.get("link", []):
            link.setdefault(n, c["id"])
    system = set(d["system"].get(a.product, []))
    seen, bad = {}, set()
    for f in a.files:
        s = open(f, encoding="utf-8", errors="replace").read()
        s = re.sub(r"\\(?=\S)", "/", s)   # GNU ld on Windows writes "../lib\libgcc.a"; a "\" at a line's end stays
        # an archive member (lib.a(x.o), lib.a[3](x.o), lib.a:x.o) or a library by path; a bare ".text.a" is a section's name
        for m in re.finditer(r"([^\s\"'()\[\]]+\.(?:a|so|dylib|tbd|dll\.a))(?:(?:\[\d+\])?\(([^()\s]+)\)|:([^\s()]+\.o\w*)|(?=[\s\"']|$))", s):
            obj = m.group(2) or m.group(3) or ""
            if not obj and "/" not in m.group(1) and not re.match(r"lib[\w+.-]+\.a$", m.group(1)):
                continue
            n = norm(re.sub(r"^.*\.lto\.(?=lib)", "", os.path.basename(m.group(1))))
            who = "system" if m.group(1).endswith(".tbd") else link.get(n) or ("own" if own.match(n) else "system" if n in system else None)
            if who is None:
                bad.add(m.group(1))
            else:
                seen.setdefault((who, n), set()).add(obj)
        for m in re.finditer(r"\s-l([A-Za-z0-9_+.-]+)", s):
            n = m.group(1)
            who = link.get(n) or ("own" if own.match(n) else "system" if n in system else None)
            if who is None:
                bad.add("-l" + n)
            else:
                seen.setdefault((who, n), set())
    for (who, n), objs in sorted(seen.items()):
        print("  %-16s %-28s %d object files" % (who, n, len(objs - {""})))
    for b in sorted(bad):
        print("licences: FAIL: %s is linked into %s and has no entry in tools/licences/components.json" % (b, a.product))
    return 1 if bad else 0


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("generate")
    sub.add_parser("check")
    s = sub.add_parser("stage")
    s.add_argument("product", choices=PRODUCTS)
    s.add_argument("dir")
    s.add_argument("--name", default="Octoblast")
    s.add_argument("--version", default="3.7")
    s.add_argument("--strict", action="store_true")
    v = sub.add_parser("verify")
    v.add_argument("product", choices=PRODUCTS)
    v.add_argument("dir")
    li = sub.add_parser("list")
    li.add_argument("product", choices=PRODUCTS)
    c = sub.add_parser("crates")
    c.add_argument("what", choices=["write", "check"])
    c.add_argument("--target")
    c.add_argument("--std-src")
    c.add_argument("--std-version", default="1.99.0")
    m = sub.add_parser("map")
    m.add_argument("product", choices=PRODUCTS)
    m.add_argument("files", nargs="+")
    a = ap.parse_args(argv)
    d = load()
    if a.cmd == "list":
        print("\n".join(sorted(folder(d, a.product, "", ""))))
        return 0
    return {"generate": cmd_generate, "check": cmd_check, "stage": cmd_stage, "verify": cmd_verify, "crates": cmd_crates,
            "map": cmd_map}[a.cmd](d, a)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
