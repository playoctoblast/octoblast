#!/usr/bin/env python3
"""andsec_apk_check.py -- AND-SEC: static security checks of a built Octoblast APK (no device, nothing installed, nothing downloaded).

  andsec_apk_check.py APK [--channel live|test] [--json OUT]

Reads the APK with the installed SDK's aapt2 / apksigner and the NDK's llvm-readelf, and checks (live channel unless told otherwise):
  manifest   not debuggable; application id is com.octoblast.app (live) / com.octoblast.app.test[.suffix] (test); allowBackup=false;
             no usesCleartextTraffic=true; exactly one exported component, the main activity, whose only intent filter is MAIN + LAUNCHER;
             no service / receiver; the providers: TestPickProvider is not exported and grants no URI permissions, CalendarProvider (EVT-2) is not exported and has no grant-uri-permission (per-intent grants only); only listed permissions
  signature  v2 or v3 scheme verifies; the certificate class is printed (debug / other) -- never the fingerprint
  native     libmain.so / libSDL2.so: shared object (PIE), GNU_RELRO + BIND_NOW, non-executable stack, stack protector in use,
             no RPATH/RUNPATH, no text relocations, arm64
  strings    live: the TEST-only markers are absent from libmain.so (`octoblast_test_env.txt`, `automation: app port`) and the live line
             is present; known leftovers (desktop DebugPort code; Java test hooks behind TestGate) are reported as NOTE, not FAIL
Exit 0 = every FAIL-class check passed. The result is data for docs/v35/AND-SEC.md.
"""
import argparse
import glob
import json
import os
import re
import subprocess
import sys
import tempfile
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import android_station as AS   # noqa: E402

SDK = AS.SDK
ALLOWED_PERMISSIONS = {   # name -> why (docs/v35/AND-SEC.md section 3)
    "android.permission.INTERNET": "rooms: lobby TCP, relay UDP",
    "android.permission.VIBRATE": "touch tick (SDL haptic, ruling 161)",
    "android.permission.ACCESS_NETWORK_STATE": "AND-8: the LAN screen's Wi-Fi / Ethernet link callback (OctoblastActivity.startNet)",
    "android.permission.ACCESS_WIFI_STATE": "AND-8: the Wi-Fi low-latency lock in a room (WifiManager.createWifiLock)",
    "android.permission.CHANGE_WIFI_MULTICAST_STATE": "AND-8: the MulticastLock while the LAN list is open",
    "android.permission.WAKE_LOCK": "AND-8: WifiLock.acquire needs it (the room's low-latency lock)",
    "android.permission.RECORD_AUDIO": "AND-10: voice chat; the only runtime permission from Android 10 on, asked on first use (OctoblastActivity.voiceRequestPermission), never at start",
    "android.permission.WRITE_EXTERNAL_STORAGE": "[3.7 P-GALERI] Android 8 / 9 only (maxSdkVersion 28, checked below): a finished video in the gallery, asked when one is made (Gallery.java)",
}
NS = "http://schemas.android.com/apk/res/android:"


def tool(rel_glob):
    c = sorted(glob.glob(os.path.join(SDK, rel_glob)))
    return c[-1] if c else None


def sh(argv, timeout=120):
    return subprocess.run(argv, capture_output=True, text=True, timeout=timeout)


def parse_xmltree(text):
    """`aapt2 dump xmltree` -> a nested dict tree: {'tag', 'attrs', 'children'} (the manifest is small and regular)."""
    root = {"tag": "#root", "attrs": {}, "children": []}
    stack = [(-1, root)]
    for line in text.splitlines():
        m = re.match(r"^(\s*)E: (\S+)", line)
        if m:
            ind = len(m.group(1))
            node = {"tag": m.group(2), "attrs": {}, "children": []}
            while stack and stack[-1][0] >= ind:
                stack.pop()
            stack[-1][1]["children"].append(node)
            stack.append((ind, node))
            continue
        m = re.match(r"^(\s*)A: (\S+?)(?:\(0x[0-9a-f]+\))?=(.*)$", line)
        if m and len(stack) > 1:
            v = m.group(3)
            raw = re.search(r'\(Raw: "(.*)"\)\s*$', v)
            v = raw.group(1) if raw else v.strip().strip('"')
            stack[-1][1]["attrs"][m.group(2).replace(NS, "android:")] = v
    return root


def find(node, tag):
    out = []
    for c in node["children"]:
        if c["tag"] == tag:
            out.append(c)
        out += find(c, tag)
    return out


def truthy(v):
    return v in ("true", "0xffffffff", "-1", "(type 0x12)0xffffffff")


def manifest_checks(tree, channel, badging, R):
    man = tree["children"][0] if tree["children"] else None
    if man is None or man["tag"] != "manifest":
        R("manifest", "manifest parsed", "FAIL", "no <manifest>")
        return
    app = (find(man, "application") or [None])[0]
    pkg_m = re.search(r"^package: name='([^']*)'", badging, re.M)
    pkg = pkg_m.group(1) if pkg_m else ""
    if channel == "live":
        R("manifest", "application id is the live id", "PASS" if pkg == "com.octoblast.app" else "FAIL", pkg)
    else:
        R("manifest", "application id is a TEST id (differs from live)", "PASS" if pkg.startswith("com.octoblast.app.test") else "FAIL", pkg)
    dbg = "application-debuggable" in badging or (app and truthy(app["attrs"].get("android:debuggable", "")))
    R("manifest", "debuggable " + ("on (TEST channel expects it)" if channel == "test" else "off"),
      ("PASS" if dbg else "FAIL") if channel == "test" else ("FAIL" if dbg else "PASS"), "application-debuggable " + ("present" if dbg else "absent"))
    ab = app["attrs"].get("android:allowBackup") if app else None
    R("manifest", "allowBackup=false", "PASS" if ab == "false" else "FAIL", "allowBackup=%s" % ab)
    R("manifest", "no dataExtractionRules / fullBackupContent needed with allowBackup=false", "PASS" if ab == "false" else "FAIL",
      "present: " + ",".join(k for k in ("android:dataExtractionRules", "android:fullBackupContent") if app and k in app["attrs"]) if app else "")
    ct = app["attrs"].get("android:usesCleartextTraffic") if app else None
    nsc = app["attrs"].get("android:networkSecurityConfig") if app else None
    R("manifest", "no usesCleartextTraffic=true; no networkSecurityConfig (state)", "PASS" if not truthy(ct or "") else "FAIL",
      "usesCleartextTraffic=%s networkSecurityConfig=%s (targetSdk default: cleartext off for the Java stack; the app's sockets are native)" % (ct, nsc))
    comps = []
    for kind in ("activity", "activity-alias", "service", "receiver", "provider"):
        for n in find(app, kind) if app else []:
            comps.append((kind, n))
    exported = [(k, n) for k, n in comps if n["attrs"].get("android:exported") == "true"]
    has_filter = [(k, n) for k, n in comps if find(n, "intent-filter")]
    names = ["%s %s" % (k, n["attrs"].get("android:name", "?")) for k, n in exported]
    R("manifest", "the only exported component is the main activity", "PASS" if len(exported) == 1 and exported[0][0] == "activity"
      and exported[0][1]["attrs"].get("android:name", "").endswith("OctoblastActivity") else "FAIL", "; ".join(names))
    bad = [k for k, _ in comps if k in ("service", "receiver", "activity-alias")]
    R("manifest", "no service / receiver / alias declared", "PASS" if not bad else "FAIL", ",".join(bad) or "none")
    filt_ok = True
    detail = []
    for k, n in has_filter:
        for f in find(n, "intent-filter"):
            acts = [a["attrs"].get("android:name") for a in find(f, "action")]
            cats = [a["attrs"].get("android:name") for a in find(f, "category")]
            datas = find(f, "data")
            detail.append("%s: %s %s%s" % (k, acts, cats, " +data" if datas else ""))
            if acts != ["android.intent.action.MAIN"] or cats != ["android.intent.category.LAUNCHER"] or datas:
                filt_ok = False
    R("manifest", "the only intent filter is MAIN + LAUNCHER (no VIEW / SEND / BROWSABLE / deep link)", "PASS" if filt_ok and len(detail) == 1 else "FAIL", "; ".join(detail))
    for k, n in comps:
        if k == "provider":
            if n["attrs"].get("android:name", "").endswith("CalendarProvider"):
                # [EVT-2] the calendar file hand-off:
                # per-intent grants only (FLAG_GRANT_READ_URI_PERMISSION on one intent): not exported,
                # grantUriPermissions=true (without it the system refuses the grant) and NO <grant-uri-permission> element (no standing grant)
                ok = n["attrs"].get("android:exported") != "true" and truthy(n["attrs"].get("android:grantUriPermissions", "")) and not find(n, "grant-uri-permission")
                R("manifest", "provider %s: not exported, per-intent grants only (no grant-uri-permission)" % n["attrs"].get("android:name", "?"), "PASS" if ok else "FAIL",
                  "exported=%s grantUriPermissions=%s" % (n["attrs"].get("android:exported"), n["attrs"].get("android:grantUriPermissions")))
                continue
            ok = n["attrs"].get("android:exported") != "true" and not truthy(n["attrs"].get("android:grantUriPermissions", "")) and not find(n, "grant-uri-permission")
            R("manifest", "provider %s: not exported, no URI grants" % n["attrs"].get("android:name", "?"), "PASS" if ok else "FAIL",
              "exported=%s grantUriPermissions=%s" % (n["attrs"].get("android:exported"), n["attrs"].get("android:grantUriPermissions")))
            if channel == "live":
                R("manifest", "NOTE the test provider is still declared in the live manifest (inert behind TestGate; ANDSEC-2)", "NOTE", n["attrs"].get("android:name", ""))
    perms = [p["attrs"].get("android:name") for p in find(man, "uses-permission")]
    extra = [p for p in perms if p not in ALLOWED_PERMISSIONS]
    R("manifest", "permissions are the listed ones only", "PASS" if not extra else "FAIL", "; ".join("%s (%s)" % (p, ALLOWED_PERMISSIONS.get(p, "NOT LISTED")) for p in perms))
    old = [p["attrs"].get("android:maxSdkVersion", "") for p in find(man, "uses-permission") if p["attrs"].get("android:name") == "android.permission.WRITE_EXTERNAL_STORAGE"]
    R("manifest", "WRITE_EXTERNAL_STORAGE only up to Android 9 (maxSdkVersion 28)", "PASS" if all(re.search(r"(\b28|0x1c)$", str(v)) for v in old) else "FAIL", ",".join(map(str, old)) or "not asked")
    dang = [p for p in perms if p.split(".")[-1] in ("READ_EXTERNAL_STORAGE", "MANAGE_EXTERNAL_STORAGE", "CAMERA",
            "ACCESS_FINE_LOCATION", "READ_PHONE_STATE", "BLUETOOTH_CONNECT", "BLUETOOTH_SCAN", "SYSTEM_ALERT_WINDOW", "REQUEST_INSTALL_PACKAGES")]
    R("manifest", "no storage / location / camera / overlay / install permission (allowed runtime permissions: RECORD_AUDIO, AND-10; WRITE_EXTERNAL_STORAGE up to Android 9, P-GALERI)", "PASS" if not dang else "FAIL", ",".join(dang) or "none")
    sdk = find(man, "uses-sdk")
    if sdk:
        R("manifest", "minSdk / targetSdk", "NOTE", "min %s target %s" % (sdk[0]["attrs"].get("android:minSdkVersion"), sdk[0]["attrs"].get("android:targetSdkVersion")))
        # [AND-8] targetSdk 37 brings Android 17's local network permission (a prompt before the LAN list works): stay at <= 36
        tgt = str(sdk[0]["attrs"].get("android:targetSdkVersion", ""))
        toks = re.findall(r"0x[0-9a-fA-F]+|\d+", tgt.split(")")[-1])   # "36" or "(type 0x10)0x24": the value is the last token
        tv = (int(toks[-1], 16) if toks[-1].lower().startswith("0x") else int(toks[-1])) if toks else 0
        R("manifest", "targetSdk <= 36 (no Android 17 local network prompt)", "PASS" if 0 < tv <= 36 else "FAIL", tgt)
    sid = man["attrs"].get("android:sharedUserId")
    R("manifest", "no sharedUserId", "PASS" if not sid else "FAIL", str(sid))


def elf_checks(apk, channel, R):
    rd = tool("ndk/*/toolchains/llvm/prebuilt/*/bin/llvm-readelf")
    nm = tool("ndk/*/toolchains/llvm/prebuilt/*/bin/llvm-nm")
    if not rd or not nm:
        R("native", "llvm-readelf / llvm-nm of the NDK found", "FAIL", "not installed (nothing is downloaded)")
        return None
    tmp = tempfile.mkdtemp(prefix="andsec_apk_")
    with zipfile.ZipFile(apk) as z:
        libs = [n for n in z.namelist() if n.startswith("lib/") and n.endswith(".so")]
        z.extractall(tmp, libs)
    R("native", "native libraries in the APK", "NOTE", ", ".join(sorted(libs)))
    R("native", "only arm64-v8a", "PASS" if libs and all(n.startswith("lib/arm64-v8a/") for n in libs) else "FAIL", "")
    for n in sorted(libs):
        p = os.path.join(tmp, n)
        base = os.path.basename(n)
        h = sh([rd, "-h", p]).stdout
        l = sh([rd, "-lW", p]).stdout
        d = sh([rd, "-dW", p]).stdout
        R("native", "%s: shared object, AArch64 (PIE; Android loads only position-independent code)" % base, "PASS" if "DYN" in h and "AArch64" in h else "FAIL", "")
        relro = "GNU_RELRO" in l
        now = "BIND_NOW" in d or "(FLAGS_1)" in d and " NOW" in d
        R("native", "%s: full RELRO (GNU_RELRO + BIND_NOW)" % base, "PASS" if relro and now else "FAIL", "relro=%s bind_now=%s" % (relro, now))
        st = re.search(r"GNU_STACK\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+(\S+)", l)
        R("native", "%s: non-executable stack" % base, "PASS" if st and "E" not in st.group(1) else "FAIL", "GNU_STACK flags %s" % (st.group(1) if st else "?"))
        R("native", "%s: no RPATH / RUNPATH, no text relocations" % base, "PASS" if not re.search(r"RPATH|RUNPATH|TEXTREL", d) else "FAIL", "")
        und = sh([nm, "-D", "--undefined-only", p]).stdout
        R("native", "%s: stack protector in use (__stack_chk_fail imported)" % base, "PASS" if "__stack_chk_fail" in und else "FAIL", "")
        ex = sh([nm, "-D", "--defined-only", p]).stdout.count("\n")
        R("native", "%s: exported dynamic symbols" % base, "NOTE", "%d (visibility not hidden; ANDSEC-6)" % ex)
        R("native", "%s: no BTI / PAC property note (arm64 hardening not enabled)" % base, "NOTE",
          "present" if re.search(r"BTI|PAC", sh([rd, "--notes", p]).stdout) else "absent (ANDSEC-6)")
    return tmp


def strings_checks(tmp, apk, channel, R):
    if not tmp:
        return
    p = os.path.join(tmp, "lib", "arm64-v8a", "libmain.so")
    if not os.path.isfile(p):
        R("strings", "libmain.so present", "FAIL", "")
        return
    data = open(p, "rb").read()
    has = lambda s: s.encode() in data   # noqa: E731
    if channel == "live":
        R("strings", "libmain.so has no test-environment reader (`octoblast_test_env.txt`)", "PASS" if not has("octoblast_test_env.txt") else "FAIL", "")
        R("strings", "libmain.so has no TEST automation announcement (`automation: app port`)", "PASS" if not has("automation: app port") else "FAIL", "")
        R("strings", "libmain.so has the live line (`live channel: no automation`)", "PASS" if has("live channel: no automation") else "FAIL", "")
        n = data.count(b"BLT2_APP_DEBUG_PORT")
        R("strings", "NOTE desktop automation code (DebugPort, BLT2_* switches) is still compiled in; inert in the live app (env cleared at start; ANDSEC-1)",
          "NOTE", "BLT2_APP_DEBUG_PORT x%d, DebugPort symbols %s" % (n, "present" if has("DebugPort") else "absent"))
    else:
        R("strings", "TEST libmain.so has the test-environment reader", "PASS" if has("octoblast_test_env.txt") else "FAIL", "")
    with zipfile.ZipFile(apk) as z:
        dex = z.read("classes.dex")
    jt = sum(dex.count(s.encode()) for s in ("octoblast_test", "octoblast_fps", "octoblast_text_hex", "octoblast_show_when_locked", "test_pick_src"))
    R("strings", "classes.dex: Java test-hook strings (behind TestGate)", "NOTE", "%d markers (%s; ANDSEC-2)" % (jt, "expected in TEST" if channel == "test" else "inert in live"))


def signature_checks(apk, R):
    asg = tool("build-tools/*/apksigner")
    if not asg:
        R("signature", "apksigner found", "FAIL", "")
        return
    jh = AS.os.environ.get("JAVA_HOME") or ""
    env = dict(os.environ)
    if not jh:
        try:
            jh = sh(["/usr/libexec/java_home", "-v", "17"]).stdout.strip()
        except OSError:
            jh = ""
    if jh:
        env["JAVA_HOME"] = jh
        env["PATH"] = os.path.join(jh, "bin") + os.pathsep + env.get("PATH", "")
    r = subprocess.run([asg, "verify", "-v", "--print-certs", "--min-sdk-version", "26", apk], capture_output=True, text=True, env=env, timeout=120)
    out = r.stdout + r.stderr
    v2 = "v2 scheme (APK Signature Scheme v2): true" in out
    v3 = "v3 scheme (APK Signature Scheme v3): true" in out
    R("signature", "APK verifies (apksigner, minSdk 26)", "PASS" if r.returncode == 0 and (v2 or v3) else "FAIL", "v2=%s v3=%s" % (v2, v3))
    dn = re.search(r"certificate DN: (.*)", out)
    dn = dn.group(1).strip() if dn else ""
    cls = "debug (throwaway key made by build_nogradle.sh)" if "throwaway debug key" in dn or "Android Debug" in dn else "other (release key class; DN not printed)"
    R("signature", "certificate class (fingerprint never printed)", "NOTE", cls)
    R("signature", "one signer", "PASS" if "Number of signers: 1" in out else "FAIL", "")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("apk")
    ap.add_argument("--channel", choices=("live", "test"), default="live")
    ap.add_argument("--json")
    a = ap.parse_args()
    apk = os.path.abspath(a.apk)
    rows = []

    def R(area, what, verdict, detail=""):
        rows.append({"area": area, "check": what, "verdict": verdict, "detail": detail})
        print("%-5s %-9s %s%s" % (verdict, area, what, ("  [" + detail + "]") if detail else ""))

    aapt = AS.aapt2_path()
    if not aapt or not os.path.isfile(apk):
        print("need the SDK's aapt2 and an existing APK")
        return 2
    badging = sh([aapt, "dump", "badging", apk]).stdout
    tree = parse_xmltree(sh([aapt, "dump", "xmltree", "--file", "AndroidManifest.xml", apk]).stdout)
    manifest_checks(tree, a.channel, badging, R)
    signature_checks(apk, R)
    tmp = elf_checks(apk, a.channel, R)
    strings_checks(tmp, apk, a.channel, R)
    if tmp:
        import shutil
        shutil.rmtree(tmp, ignore_errors=True)
    fails = [r for r in rows if r["verdict"] == "FAIL"]
    print("andsec_apk_check: %s (%d checks, %d FAIL)" % ("FAIL" if fails else "PASS", len(rows), len(fails)))
    if a.json:
        with open(a.json, "w") as f:
            json.dump(rows, f, indent=1)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
