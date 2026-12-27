#!/usr/bin/env python3
"""icon_check.py [--selftest] APP -- [3.7 Q-IOSIKON] exit 1 unless the built iPhone / iPad app (a .app folder) carries its icon.

iOS takes the home screen icon from three places, and an app that lacks them installs without a word and shows a blank square:
  Info.plist   CFBundleIcons and CFBundleIcons~ipad, each with CFBundlePrimaryIcon: CFBundleIconName AppIcon and the CFBundleIconFiles list
  Assets.car   the compiled ios/app/Assets.xcassets: an opaque AppIcon for the iPhone and for the iPad (read with `xcrun assetutil`)
  loose PNGs   the files CFBundleIconFiles names: AppIcon60x60@2x.png (120 px), AppIcon76x76@2x~ipad.png (152 px)
Xcode writes all of them (CMakeLists.txt: ASSETCATALOG_COMPILER_APPICON_NAME). Called by ios/app/build.sh for every build (signed, unsigned,
simulator) and by ios/tools/make_ipa.sh for what is inside the .ipa.

--selftest: first the check on APP itself, then on copies of it without one of the parts each; every such copy must fail.
"""
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile

NAME = "AppIcon"
# plist key, idiom in Assets.car, suffix of the loose file
FAMILIES = (("CFBundleIcons", "phone", "@2x.png"), ("CFBundleIcons~ipad", "pad", "@2x~ipad.png"))


def png_size(path):
    """(width, height) of a PNG, also of Xcode's iPhone form (a CgBI chunk before IHDR); None when it is not one."""
    with open(path, "rb") as f:
        data = f.read(64)
    i = data.find(b"IHDR")
    if data[:8] != b"\x89PNG\r\n\x1a\n" or i < 0 or len(data) < i + 12:
        return None
    return struct.unpack(">II", data[i + 4:i + 12])


def check(app):
    """the list of problems (empty: the icon is complete)"""
    bad = []
    try:
        with open(os.path.join(app, "Info.plist"), "rb") as f:
            plist = plistlib.load(f)
    except (OSError, plistlib.InvalidFileException) as e:
        return ["Info.plist: %s" % e]
    loose = []
    for key, _idiom, suffix in FAMILIES:
        prim = plist.get(key, {}).get("CFBundlePrimaryIcon", {})
        if prim.get("CFBundleIconName") != NAME:
            bad.append("Info.plist: %s has no CFBundleIconName %s" % (key, NAME))
        files = prim.get("CFBundleIconFiles", [])
        if not files:
            bad.append("Info.plist: %s names no icon file" % key)
        loose += [(n + suffix, n) for n in files if suffix == "@2x.png" or "%s60x60" % NAME != n]
    if not any(n.endswith("~ipad.png") for n, _ in loose):
        bad.append("Info.plist: CFBundleIcons~ipad names no icon of the iPad's own")
    for name, base in loose:
        p = os.path.join(app, name)
        m = re.search(r"(\d+)x\1$", base)
        want = (2 * int(m.group(1)),) * 2 if m else None
        if not os.path.isfile(p):
            bad.append("%s is missing" % name)
        elif want is None or png_size(p) != want:
            bad.append("%s is not a PNG of the size its name says" % name)
    car = os.path.join(app, "Assets.car")
    if not os.path.isfile(car):
        bad.append("Assets.car is missing")
        return bad
    r = subprocess.run(["xcrun", "assetutil", "--info", car], capture_output=True)
    try:
        ents = [e for e in json.loads(r.stdout) if e.get("Name") == NAME and e.get("AssetType") == "Icon Image"]
    except ValueError:
        return bad + ["Assets.car: assetutil cannot read it"]
    for _key, idiom, _suffix in FAMILIES:
        mine = [e for e in ents if e.get("Idiom") in (idiom, "universal")]
        if not mine:
            bad.append("Assets.car: no %s for the %s" % (NAME, idiom))
        elif not all(e.get("Opaque") for e in mine):
            bad.append("Assets.car: the %s's %s is not opaque" % (idiom, NAME))
    return bad


def selftest(app):
    def edit(copy, fn):
        p = os.path.join(copy, "Info.plist")
        with open(p, "rb") as f:
            d = plistlib.load(f)
        fn(d)
        with open(p, "wb") as f:
            plistlib.dump(d, f)

    def drop(*names):
        return lambda c: [os.remove(os.path.join(c, n)) for n in names]
    cases = [("an app without any icon", lambda c: (drop("Assets.car", "AppIcon60x60@2x.png", "AppIcon76x76@2x~ipad.png")(c),
                                                    edit(c, lambda d: (d.pop("CFBundleIcons"), d.pop("CFBundleIcons~ipad"))))),
             ("no Assets.car", drop("Assets.car")),
             ("no iPhone PNG", drop("AppIcon60x60@2x.png")),
             ("no iPad PNG", drop("AppIcon76x76@2x~ipad.png")),
             ("no CFBundleIcons", lambda c: edit(c, lambda d: d.pop("CFBundleIcons"))),
             ("no CFBundleIcons~ipad", lambda c: edit(c, lambda d: d.pop("CFBundleIcons~ipad"))),
             ("no CFBundleIconName", lambda c: edit(c, lambda d: d["CFBundleIcons"]["CFBundlePrimaryIcon"].pop("CFBundleIconName")))]
    wrong = 0
    with tempfile.TemporaryDirectory() as tmp:
        for n, (what, fn) in enumerate(cases):
            copy = os.path.join(tmp, "%d.app" % n)
            os.mkdir(copy)
            for f in os.listdir(app):   # the icon's parts only, not the whole app
                if f in ("Info.plist", "Assets.car") or f.startswith(NAME):
                    shutil.copy(os.path.join(app, f), copy)
            fn(copy)
            found = check(copy)
            wrong += not found
            print("icon_check selftest: %s: %s" % (what, "refused (%s)" % "; ".join(found) if found else "NOT NOTICED"))
    return wrong


def main(argv):
    self_t = argv[:1] == ["--selftest"]
    argv = argv[self_t:]
    if len(argv) != 1:
        sys.stderr.write(__doc__)
        return 2
    bad = check(argv[0])
    for b in bad:
        print("icon_check: FAIL %s" % b)
    if bad:
        return 1
    print("icon_check: OK (Assets.car, the icon keys of iPhone and iPad, the loose PNGs)")
    return 1 if self_t and selftest(argv[0]) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
