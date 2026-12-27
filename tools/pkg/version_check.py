#!/usr/bin/env python3
"""version_check.py -- [3.7 U-SURUM, VERS-37] does every place that carries the release's version say the same one?

  python3 -I tools/pkg/version_check.py [--root DIR]     exit 0 = all agree, 1 = a place disagrees or is not found
  python3 -I tools/pkg/version_check.py --selftest       the negative control: every place, one by one, set to another version (and
                                                         removed) in a scratch copy, must make the check fail and name the file

The one that counts is app20/app/app_api.h (`version`, what the main screen shows). The others cannot read it (a resource script, a
plist, Gradle, param.sfo, Cargo, the notes), so they are compared with it here: a new version is written into app_api.h, and this
script lists what is left. It runs as the ctest `version_places` and at the start of the package builds (tools/pkg/build_v3_packages.sh,
android/tools/release_set.sh, tools/pkg/server-kit-37/build.sh), so no package set is built with two versions in it.
3.6 found seven places by hand, one release late (A-127). Places under PRIVATE are not in the public tree and may be absent there.
"""
import argparse
import os
import re
import shutil
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SOURCE = ("app20/app/app_api.h", r'std::string version = kV3Setup \? "(\d+\.\d+(?:\.\d+)?)"')
PRIVATE = ("tools/pkg/server-kit-37/", "switch20/forwarder/", "tools/repo/public/", "docs/")

V = r"([0-9]+(?:\.[0-9]+)+)"
# file, pattern (group 1 = the version text), form, how many times it is there
PLACES = [
    ("app20/app/app_state.cpp", r'"u3-app-([0-9.]+)" : "u3-app-2', "short", 3),
    ("app20/app/lobby_client.cpp", r'"u3-app-([0-9.]+)" : "u3-app-2', "short", 1),
    ("app20/tools/macos/build_app.sh", r'^  VER="([^"]*)"', "short", 1),
    ("app20/host/macos/README.md", r"\(Octoblast " + V + ",|" + r"`com\.octoblast\.test`\), version `" + V + "`", "short", 2),
    ("app20/cmake/windows/blt2.rc", r"^(?:FILE|PRODUCT)VERSION ([0-9,]+)", "comma", 2),
    ("app20/cmake/windows/blt2.rc", r'VALUE "(?:File|Product)Version", "([^"]*)"', "short", 2),
    ("app20/cmake/windows/blt2.manifest", r'name="Blt2\.App" version="([^"]*)"', "quad", 1),
    ("app20/tools/windows/build_zip.sh", r"--version ([0-9.]+) |@VERSION@\|([0-9.]+)\||names and version ([0-9.]+) filled", "short", 3),
    ("app20/host/switch/CMakeLists.txt", r'BLT2_SWITCH_NACP_VERSION "(3[0-9.]*)"', "short", 1),
    ("app20/host/switch/package_v3.sh", r'^VERSION="([^"]*)"', "short", 1),
    ("app20/host/switch/crash_exit.cpp", r'"=== Octoblast ([0-9.]+) Switch', "short", 2),
    ("switch20/forwarder/forwarder-octoblast.conf", r"^FWD_VERSION=(\S+)", "short", 1),
    ("switch20/forwarder/forwarder-octoblast-test.conf", r"^FWD_VERSION=(\S+)", "test", 1),
    ("switch20/forwarder/KURULUM-INSTALL-octoblast.txt",
     r"Octoblast " + V + "|^" + V + r" simgesi, 3\.0|" + V + r" zip'indeki|^The " + V + " icon also|the " + V + " zip", "short", 6),
    ("android/app/build.gradle", r"versionName '([^']*)'|'--version', '([^']*)'", "long", 2),
    ("android/app/build.gradle", r"versionCode\(\(findProperty\('blt2\.versionCode'\) \?: '([0-9]+)'\)", "code", 1),
    ("android/tools/build_nogradle.sh", r"\$\{OCTOBLAST_VERSION_NAME:-([^}]*)\}|\(default (3\.[0-9.]+)\)", "long", 3),
    ("android/tools/build_nogradle.sh", r"\$\{OCTOBLAST_VERSION_CODE:-([^}]*)\}|OCTOBLAST_VERSION_CODE \(default ([0-9]+)", "code", 2),
    ("android/tools/release_set.sh", r"\$\{OCTOBLAST_VERSION:-([^}]+)\}|OCTOBLAST_VERSION \(default ([0-9.]+)\)", "long", 2),
    ("android/tools/release_set.sh", r"\$\{OCTOBLAST_VERSION_CODE:-([^}]*)\}|OCTOBLAST_VERSION_CODE \(default ([0-9]+)", "code", 2),
    ("ios/app/CMakeLists.txt", r'set\(OCTO_VERSION "([^"]*)"', "long", 1),
    ("ios/app/CMakeLists.txt", r'set\(OCTO_BUILD "([^"]*)"', "code", 1),
    ("ps4/pkg/channels.txt", r"^PKG_VER=(\S+)", "ps4", 1),
    ("ps4/src/main_ps4.cpp", r'"Octoblast ([0-9.]+) PS4 "', "short", 1),   # the crash log's banner: still said 3.5 in 3.6
    ("net/blt2-net/Cargo.toml", r'^version = "([^"]*)"', "long", 1),
    ("net/blt2-net/Cargo.lock", r'name = "blt2-net"\nversion = "([^"]*)"', "long", 1),
    ("net/blt2-net/fuzz/Cargo.lock", r'name = "blt2-net"\nversion = "([^"]*)"', "long", 1),
    ("app20/lansrv/vectors/gen/Cargo.lock", r'name = "blt2-net"\nversion = "([^"]*)"', "long", 1),
    ("tools/pkg/mac_kurulum_v3.txt", r"^- " + V + r", 2\.x|; " + V + " onlara|^- " + V + " does not|; " + V + " does not", "short", 4),
    ("tools/pkg/windows_kurulum_v3.txt", r"^- " + V + r", 2\.x|; " + V + " onlara|^- " + V + " does not|; " + V + " does not", "short", 4),
    ("docs/v35/ps4/KURULUM_PS4.md", r"^# Octoblast " + V + r" – PS4|yazısı \*\*\"" + V + r"\"\*\*|sürümde mi \(" + V + r"\)|Hepsi " + V + "'"
     + r"|start with \*\*\"" + V + r"\"\*\*|same version \(" + V + r"\)|move to " + V + ";", "short", 8),
    ("tools/pkg/server-kit-37/blt2-server.service", r"^Description=BLT2 dedicated server ([0-9.]+) ", "short", 1),
    ("tools/pkg/server-kit-37/blt2-server-test.service", r"^Description=BLT2 TEST server ([0-9.]+),", "short", 1),
] + [("tools/repo/public/screenshots/states/%s.json" % n, r'"(?:version|build)": "([^"]*)"', "long", 2)   # the README pictures are drawn from these
     for n in ("blast", "home", "online", "report", "room", "settings")]


def forms(ver):
    p = [int(x) for x in ver.split(".")]
    a, b, c = (p + [0, 0])[:3]
    if not (0 < a < 100 and b < 10 and c < 10):
        raise SystemExit("version_check: %r does not fit the Android code (3700) and the PS4 form (03.70)" % ver)
    return {"short": ver, "long": "%d.%d.%d" % (a, b, c), "quad": "%d.%d.%d.0" % (a, b, c), "comma": "%d,%d,%d,0" % (a, b, c),
            "code": "%d" % (a * 1000 + b * 100 + c), "ps4": "%02d.%d%d" % (a, b, c), "test": ver + "-test"}


def read(root, path):
    try:
        with open(os.path.join(root, path), encoding="utf-8") as f:
            return f.read()
    except FileNotFoundError:
        return None


def group_span(m):
    """the one group of an alternation that matched"""
    return next(m.span(i) for i in range(1, m.re.groups + 1) if m.group(i) is not None)


def check(root):
    text = read(root, SOURCE[0]) or ""
    found = re.findall(SOURCE[1], text)
    if len(found) != 1:
        return None, ["%s: the version was not found (%d matches)" % (SOURCE[0], len(found))], 0
    want, bad, n = forms(found[0]), [], 0
    for path, pat, form, count in PLACES:
        s = read(root, path)
        if s is None:
            if not path.startswith(PRIVATE):
                bad.append("%s: no such file" % path)
            continue
        got = [(s.count("\n", 0, group_span(m)[0]) + 1, s[slice(*group_span(m))]) for m in re.finditer(pat, s, re.M)]
        if len(got) != count:
            bad.append("%s: %d places of the %s form, %d expected (moved? change PLACES in tools/pkg/version_check.py)" % (path, len(got), form, count))
        for line, v in got:
            n += 1
            if v != want[form]:
                bad.append("%s:%d: %s, expected %s" % (path, line, v, want[form]))
    return found[0], bad, n


def selftest():
    ver, bad, n = check(ROOT)
    if bad:
        print("\n".join(bad))
        return 1
    a, b = ver.split(".")[:2]
    other = forms("%s.%d" % (a, (int(b) + 1) % 10))
    wrong = tried = 0
    with tempfile.TemporaryDirectory() as t:
        for path in {SOURCE[0]} | {p[0] for p in PLACES}:
            if read(ROOT, path) is not None:
                os.makedirs(os.path.dirname(os.path.join(t, path)), exist_ok=True)
                shutil.copyfile(os.path.join(ROOT, path), os.path.join(t, path))
        if check(t) != (ver, [], n):
            print("WRONG: the unchanged copy does not pass")
            wrong += 1
        for path, pat, form, _ in PLACES:
            s = read(t, path)
            if s is None:
                continue
            for m in re.finditer(pat, s, re.M):
                x, y = group_span(m)
                for new in (other[form], ""):
                    with open(os.path.join(t, path), "w", encoding="utf-8") as f:
                        f.write(s[:x] + new + s[y:])
                    tried += 1
                    if not any(e.startswith(path) for e in check(t)[1]):
                        wrong += 1
                        print("WRONG: %s at %d set to %r was not noticed" % (path, s.count("\n", 0, x) + 1, new))
            with open(os.path.join(t, path), "w", encoding="utf-8") as f:
                f.write(s)
        s = read(t, SOURCE[0])
        with open(os.path.join(t, SOURCE[0]), "w", encoding="utf-8") as f:
            f.write(s.replace('kV3Setup ? "%s"' % ver, 'kV3Setup ? "%s"' % other["short"]))
        tried += 1
        got = len([e for e in check(t)[1] if "expected" in e])
        if got != n:   # app_api.h alone moved on: every other place is listed
            wrong += 1
            print("WRONG: a new version in app_api.h lists %d places, not %d" % (got, n))
    print("version_check selftest: %d cases, %d WRONG" % (tried, wrong))
    return 1 if wrong else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=ROOT)
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    ver, bad, n = check(a.root)
    for e in bad:
        print("version_check: " + e)
    print("version_check: %s: %s, %d places" % ("FAIL" if bad else "OK", ver, n))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
