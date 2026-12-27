#!/usr/bin/env python3
"""audit_imports.py <sdk-root> <allow-list> <linked.elf> [--write-new FILE]: the PS4 import audit (PS4-8 round 1).

Run as `python3 -I audit_imports.py ...` (ps4/tools/build_app.sh runs it after every app build). Background: the 0101
package crashed at its first network call (15 Nov 2026 klog: PRX_NOT_RESOLVED_FUNCTION, "Required Module Name: libSceNet",
NID 0x3657AFECB83C9370 = sceNetInit): the console starts a process with libkernel, libkernel_sys, libSceLibcInternal and
libSceSysmodule only, and a call into any other module that was not loaded first traps. Nothing on the Mac caught it.

What it checks, on the linked ELF (before create-fself):
  1. every dynamic import (llvm-nm -D --undefined-only) is found in the stub of a library of the ELF's NEEDED list
     (<sdk>/lib/<lib>.so); an import no stub exports FAILS (it can never resolve);
  2. every import is listed in the allow-list with its library; an import that is not listed FAILS: it is new, and
     nothing says it resolves on firmware 9.00. Add it only with evidence (a console run that called it, or a reason);
  3. the library of every import has a "module" line saying how it gets loaded before its first call (auto = loaded by
     the system at start; otherwise who loads it); a library without one FAILS.
Allow-list lines (ps4/audit/imports_fw900.txt; '#' starts a comment):
  module <library> <auto|sdl|main_ps4|...> <note...>
  <symbol> <library> <evidence...>
Listed imports the ELF no longer has are printed as "gone" (information only). Exit 0 = OK, 1 = FAIL, 2 = usage/tool error.
--write-new FILE writes the lines an allow-list would need for the unknown imports (evidence "TODO"), for review only.
"""
import os
import subprocess
import sys


def run(cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if r.returncode != 0:
        sys.stderr.write("audit_imports: %s failed: %s\n" % (" ".join(cmd), r.stderr.strip()))
        sys.exit(2)
    return r.stdout


def needed(readelf, elf):
    out = []
    for ln in run([readelf, "-d", elf]).splitlines():
        if "(NEEDED)" in ln and "[" in ln:
            out.append(ln.split("[", 1)[1].split("]", 1)[0])
    return out


def stub_exports(nm, path):
    syms = set()
    for ln in run([nm, "-D", "--defined-only", path]).splitlines():
        p = ln.split()
        if p:
            syms.add(p[-1])
    return syms


def load_allow(path):
    modules, allow = {}, {}
    for n, raw in enumerate(open(path, encoding="utf-8"), 1):
        ln = raw.split("#", 1)[0].strip()
        if not ln:
            continue
        p = ln.split()
        if p[0] == "module":
            if len(p) < 3:
                sys.exit("audit_imports: %s:%d: module <library> <how> <note>" % (path, n))
            modules[p[1]] = " ".join(p[2:])
        else:
            if len(p) < 3:
                sys.exit("audit_imports: %s:%d: <symbol> <library> <evidence>" % (path, n))
            allow[p[0]] = (p[1], " ".join(p[2:]))
    return modules, allow


def main(argv):
    args = [a for a in argv if not a.startswith("--write-new")]
    write_new = None
    if "--write-new" in argv:
        i = argv.index("--write-new")
        write_new = argv[i + 1]
        args = argv[:i] + argv[i + 2:]
    if len(args) != 3:
        sys.stderr.write(__doc__)
        return 2
    sdk, allow_path, elf = args
    nm, readelf = os.path.join(sdk, "bin", "llvm-nm"), os.path.join(sdk, "bin", "llvm-readelf")
    modules, allow = load_allow(allow_path)
    libs = [l[:-3] if l.endswith(".so") else l for l in needed(readelf, elf)]
    exports = {}
    for lib in libs:
        so = os.path.join(sdk, "lib", lib + ".so")
        if not os.path.isfile(so):
            print("FAIL: NEEDED %s has no stub %s" % (lib, so))
            return 1
        exports[lib] = stub_exports(nm, so)
    imports = sorted({ln.split()[-1] for ln in run([nm, "-D", "--undefined-only", elf]).splitlines() if ln.split()})
    fails, unknown, per_lib = [], [], {}
    for s in imports:
        prov = [l for l in libs if s in exports[l]]
        if not prov:
            fails.append("%s: no NEEDED stub exports it (can never resolve)" % s)
            continue
        if s not in allow:
            unknown.append((s, prov[0]))
            fails.append("%s (%s): NEW import, not in the allow-list (no evidence it resolves on 9.00)" % (s, "/".join(prov)))
            continue
        lib = allow[s][0]
        if lib not in prov:
            fails.append("%s: allow-list says %s, the stubs say %s" % (s, lib, "/".join(prov)))
            continue
        if lib not in modules:
            fails.append("%s (%s): no 'module %s' line (who loads it before the first call?)" % (s, lib, lib))
            continue
        per_lib[lib] = per_lib.get(lib, 0) + 1
    gone = sorted(set(allow) - set(imports))
    print("import audit: %s: %d imports from %d libraries (NEEDED: %s)" % (os.path.basename(elf), len(imports), len(per_lib),
                                                                           " ".join(libs)))
    for lib in sorted(per_lib):
        print("  %-22s %4d  loaded: %s" % (lib, per_lib[lib], modules[lib]))
    if gone:
        print("  gone (listed, no longer imported): %s" % " ".join(gone))
    if write_new and unknown:
        with open(write_new, "w", encoding="utf-8") as f:
            for s, lib in unknown:
                f.write("%s %s TODO\n" % (s, lib))
    if fails:
        for f in fails:
            print("FAIL: " + f)
        print("import audit: FAIL (%d)" % len(fails))
        return 1
    print("import audit: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
