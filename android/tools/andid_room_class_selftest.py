#!/usr/bin/env python3
"""andid_room_class_selftest.py -- AND-ID (docs/v35/AND-ID.md): the decision of android/android_room_class.cmake, case by case.

A throw-away CMake project in a temporary folder includes android/android_room_class.cmake over a COPY of the repo's
wp2/patches (nothing in the tree is touched) and prints OCTO_ROOM_MEMBER / OCTO_ROOM_POLICY. Expected:
  the tree as it is (soft, arm64-v8a, the pinned series)           member, lockstep
  one byte appended to the last core patch                         not a member, strict
  an extra core patch (wp2/patches/0099-*.patch)                   not a member, strict
  an Android-only core patch folder (android/patches)              not a member, strict
  BLT2_RENDERER=gl                                                 not a member, strict
  ANDROID_ABI=x86_64                                               not a member, strict
  ENABLE_JIT=OFF                                                   not a member, strict
  OCTO_ANDROID_FASTMEM_TEST=ON (the fm1 gate build)                not a member, strict
  -DBLT2_ANDROID_FASTMEM_TEST in CMAKE_CXX_FLAGS                   not a member, strict
  OCTO_ROOM_CLASS=OFF                                              not a member, strict
  a core tree other than <repo>/melonDS-2.0                        not a member, strict
  OCTO_ANDROID_FASTMEM_TEST=ON on the live channel                 configure error
Exit 0 = every case as expected. Needs cmake on PATH (skipped with exit 0 and a note when it is missing). No device, no network.
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
ROOM = os.path.join(REPO, "android", "android_room_class.cmake")

PROJECT = """cmake_minimum_required(VERSION 3.16)
project(andid_selftest NONE)
set(OCTO_REPO "%(repo)s")
set(BLT2_CHANNEL "${CH}")
set(ANDROID_ABI "${ABI}")
set(BLT2_RENDERER "${REN}")
include("%(room)s")
message(STATUS "RESULT member=${OCTO_ROOM_MEMBER} policy=${OCTO_ROOM_POLICY}")
"""


def run_case(tmp, name, repo, defs, expect):
    src = os.path.join(tmp, "src_" + name)
    os.makedirs(src, exist_ok=True)
    with open(os.path.join(src, "CMakeLists.txt"), "w") as f:
        f.write(PROJECT % {"repo": repo, "room": ROOM})
    base = {"CH": "test", "ABI": "arm64-v8a", "REN": "soft"}
    base.update(defs)
    args = ["cmake", "-S", src, "-B", os.path.join(tmp, "b_" + name)] + ["-D%s=%s" % kv for kv in base.items()]
    r = subprocess.run(args, capture_output=True, text=True, timeout=120)
    out = r.stdout + r.stderr
    got = "error" if r.returncode != 0 else next((ln.split("RESULT ", 1)[1].strip() for ln in out.splitlines() if "RESULT " in ln), "?")
    ok = got == expect
    print("%-4s %-34s got %-32s want %s" % ("ok" if ok else "FAIL", name, got, expect))
    if not ok:
        print("\n".join("      " + ln for ln in out.splitlines()[-12:]))
    return ok


def main():
    if shutil.which("cmake") is None:
        print("andid_room_class_selftest: cmake not on PATH: skipped")
        return 0
    tmp = tempfile.mkdtemp(prefix="andid_room_selftest.")
    try:
        def repo_copy(name):
            r = os.path.join(tmp, "repo_" + name)
            shutil.copytree(os.path.join(REPO, "wp2", "patches"), os.path.join(r, "wp2", "patches"))
            os.makedirs(os.path.join(r, "android"), exist_ok=True)
            return r
        member, strict = "member=ON policy=lockstep", "member=OFF policy=strict"
        ok = True
        same = repo_copy("same")
        ok &= run_case(tmp, "same_tree", same, {}, member)
        byte = repo_copy("byte")
        last = sorted(p for p in os.listdir(os.path.join(byte, "wp2", "patches")) if p.endswith(".patch"))[-1]
        with open(os.path.join(byte, "wp2", "patches", last), "ab") as f:
            f.write(b"\n")
        ok &= run_case(tmp, "one_byte_in_" + last[:4], byte, {}, strict)
        extra = repo_copy("extra")
        with open(os.path.join(extra, "wp2", "patches", "0099-extra.patch"), "w") as f:
            f.write("diff --git a/src/x b/src/x\n")
        ok &= run_case(tmp, "extra_patch", extra, {}, strict)
        andp = repo_copy("andpatches")
        os.makedirs(os.path.join(andp, "android", "patches"))
        ok &= run_case(tmp, "android_patches_folder", andp, {}, strict)
        ok &= run_case(tmp, "renderer_gl", same, {"REN": "gl"}, strict)
        ok &= run_case(tmp, "abi_x86_64", same, {"ABI": "x86_64"}, strict)
        ok &= run_case(tmp, "jit_off", same, {"ENABLE_JIT": "OFF"}, strict)
        ok &= run_case(tmp, "fastmem_test_option", same, {"OCTO_ANDROID_FASTMEM_TEST": "ON"}, strict)
        ok &= run_case(tmp, "fastmem_macro_in_flags", same, {"CMAKE_CXX_FLAGS": "-DBLT2_ANDROID_FASTMEM_TEST=1"}, strict)
        ok &= run_case(tmp, "switched_off", same, {"OCTO_ROOM_CLASS": "OFF"}, strict)
        ok &= run_case(tmp, "other_core_tree", same, {"BLT2_MELONDS_DIR": "/elsewhere/melonDS-2.0"}, strict)
        ok &= run_case(tmp, "core_tree_default", same, {"BLT2_MELONDS_DIR": same + "/melonDS-2.0"}, member)
        ok &= run_case(tmp, "fastmem_test_on_live", same, {"CH": "live", "OCTO_ANDROID_FASTMEM_TEST": "ON"}, "error")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("andid_room_class_selftest: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
