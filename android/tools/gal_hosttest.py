#!/usr/bin/env python3
"""gal_hosttest.py -- [3.7 P-GALERI2]: the Android gallery's memory (VideoBook.java) on the desk's JDK 17 with a fake gallery: no device, no Android
class, nothing downloaded. Exit 0 = PASS, 77 = skipped (no JDK), anything else = FAIL."""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from andsec_hosttest import find_jdk   # noqa: E402


def main():
    jh = find_jdk()
    if not jh:
        print("skip: no JDK 17 on this machine")
        return 77
    src = os.path.join(HERE, "..", "app", "src", "main", "java", "com", "octoblast", "app", "VideoBook.java")
    with tempfile.TemporaryDirectory(prefix="gal_hosttest_") as out:
        r = subprocess.run([os.path.join(jh, "bin", "javac"), "-Xlint:all", "--release", "11", "-d", os.path.join(out, "c"), src, os.path.join(HERE, "hosttest", "VideoBookTest.java")])
        if r.returncode != 0:
            return 1
        return subprocess.run([os.path.join(jh, "bin", "java"), "-cp", os.path.join(out, "c"), "com.octoblast.app.VideoBookTest", os.path.join(out, "t")], timeout=300).returncode


if __name__ == "__main__":
    sys.exit(main())
