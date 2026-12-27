#!/usr/bin/env python3
"""andsec_hosttest.py -- AND-SEC: host tests of the Android Java import code (no device, no Android runtime).

Compiles android/app/src/main/java/com/octoblast/app/{SetupFiles,TestGate}.java and hosttest/SetupFilesNameTest.java against the SDK's
android.jar (stubs only: SetupFiles.safeName / target use no Android API) and runs the test on the host JDK 17. Needs the installed SDK
and JDK; nothing is downloaded. Exit 0 = PASS, 77 = skipped (no JDK / android.jar), anything else = FAIL."""
import glob
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
SDK = os.environ.get("ANDROID_HOME") or os.path.expanduser("~/Library/Android/sdk")


def find_jdk():
    jh = os.environ.get("JAVA_HOME")
    if not jh:
        try:
            jh = subprocess.run(["/usr/libexec/java_home", "-v", "17"], capture_output=True, text=True, timeout=20).stdout.strip()
        except (OSError, subprocess.SubprocessError):
            jh = ""
    return jh if jh and os.path.isfile(os.path.join(jh, "bin", "javac")) else None


def main():
    jar = sorted(glob.glob(os.path.join(SDK, "platforms", "android-*", "android.jar")))
    jh = find_jdk()
    if not jar or not jh:
        print("skip: no android.jar or no JDK 17 on this machine")
        return 77
    src = os.path.join(ROOT, "android", "app", "src", "main", "java", "com", "octoblast", "app")
    files = [os.path.join(src, "SetupFiles.java"), os.path.join(src, "TestGate.java"), os.path.join(HERE, "hosttest", "SetupFilesNameTest.java")]
    out = tempfile.mkdtemp(prefix="andsec_hosttest_")
    try:
        r = subprocess.run([os.path.join(jh, "bin", "javac"), "-nowarn", "--release", "17", "-cp", jar[-1], "-d", out] + files, capture_output=True, text=True)
        if r.returncode != 0:
            print(r.stdout + r.stderr)
            return 1
        r = subprocess.run([os.path.join(jh, "bin", "java"), "-cp", out + os.pathsep + jar[-1], "com.octoblast.app.SetupFilesNameTest"], capture_output=True, text=True, timeout=300)
        sys.stdout.write(r.stdout)
        sys.stderr.write(r.stderr[-2000:])
        return r.returncode
    finally:
        shutil.rmtree(out, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
