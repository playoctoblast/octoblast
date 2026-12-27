#!/usr/bin/env python3
"""Tests of licences.py and of the CMake link check (3.7 V-LISANS). Run: python3 -I tools/licences/test_licences.py
No network, no compiler run beyond CMake's own probe; everything is written to a temporary folder."""
import copy
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import warnings

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.dont_write_bytecode = True
warnings.simplefilter("ignore", ResourceWarning)
_spec = importlib.util.spec_from_file_location("licences", os.path.join(HERE, "licences.py"))
lic = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(lic)


class List(unittest.TestCase):
    def setUp(self):
        self.d = lic.load()

    def test_list_is_sound(self):
        self.assertEqual(lic.problems(self.d), [])

    def test_generated_files_are_fresh(self):
        for p, t in lic.generated(self.d).items():
            with open(p, encoding="utf-8") as f:
                self.assertEqual(f.read(), t, p)

    def test_a_missing_text_licence_or_duplicate_is_a_problem(self):
        for change in (lambda c: c.update(texts=["LICENSES/third-party/none.txt"]), lambda c: c.update(texts=[]),
                       lambda c: c.update(licence=""), lambda c: c.update(products=["amiga"]), lambda c: c.update(id="melonds")):
            d = copy.deepcopy(self.d)
            change(next(c for c in d["components"] if c["id"] == "opus"))
            self.assertTrue(lic.problems(d))

    def test_vendored_code_without_an_entry_is_a_problem(self):
        d = copy.deepcopy(self.d)
        d["components"] = [c for c in d["components"] if c["id"] != "zstd"]
        self.assertIn("app20/third_party/zstd has no entry", lic.problems(d))


class Folder(unittest.TestCase):
    def setUp(self):
        self.d = lic.load()
        self.tmp = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_every_product(self):
        for p in lic.PRODUCTS:
            f = lic.folder(self.d, p, "Octoblast", "3.7")
            self.assertEqual("LICENSE-GPL-3.0.txt" in f, p != "server")
            self.assertEqual("LICENSE-AGPL-3.0.txt" in f, p in ("mac", "windows", "server"))
            self.assertEqual("RUST-CRATES.txt" in f, p in ("mac", "windows", "server"))
            n = f["THIRD_PARTY_NOTICES.txt"]
            for c in lic.of(self.d, p):
                if not c.get("own"):
                    self.assertIn("\n%s\n" % lic.title(c), n)
            for c in self.d["components"]:   # and nothing of the other products
                if p not in c["products"] and lic.title(c) not in {lic.title(x) for x in lic.of(self.d, p)}:
                    self.assertNotIn("\n%s\n" % lic.title(c), n)
            self.assertIn(self.d["source_url"], f["README.txt"])
            self.assertIn("GNU LESSER GENERAL PUBLIC LICENSE" if p != "server" else "Rich Felker", n)

    def test_stage_verify_and_mutations(self):
        o = os.path.join(self.tmp, "L")
        run = lambda *a: subprocess.run([sys.executable, "-I", os.path.join(HERE, "licences.py"), *a], stdout=subprocess.DEVNULL,
                                        stderr=subprocess.DEVNULL).returncode
        self.assertEqual(run("stage", "switch", o, "--name", "Octoblast TEST", "--version", "3.7", "--strict"), 0)
        self.assertEqual(run("verify", "switch", o), 0)
        self.assertNotEqual(run("verify", "ps4", o), 0)
        p = os.path.join(o, "THIRD_PARTY_NOTICES.txt")
        good = open(p, encoding="utf-8").read()
        for bad in (good.replace("Mesa", "Mensa"), good[:-30], good + "x"):
            open(p, "w", encoding="utf-8").write(bad)
            self.assertNotEqual(run("verify", "switch", o), 0)
        open(p, "w", encoding="utf-8").write(good)
        os.remove(os.path.join(o, "README.txt"))
        self.assertNotEqual(run("verify", "switch", o), 0)

    def test_a_missing_text_stops_a_strict_stage_only(self):
        d = copy.deepcopy(self.d)
        c = next(c for c in d["components"] if c["id"] == "mesa")
        c.update(texts=[], missing="not here")
        a = type("A", (), dict(product="switch", dir=os.path.join(self.tmp, "a"), name="N", version="1", strict=True))
        err, sys.stderr = sys.stderr, open(os.devnull, "w")
        out, sys.stdout = sys.stdout, sys.stderr
        try:
            self.assertEqual(lic.cmd_stage(d, a), 1)
            a.strict = False
            self.assertEqual(lic.cmd_stage(d, a), 0)
        finally:
            sys.stderr.close()
            sys.stderr, sys.stdout = err, out
        self.assertIn("[The licence text is not in this file: not here.]", open(os.path.join(a.dir, "THIRD_PARTY_NOTICES.txt")).read())


class Map(unittest.TestCase):
    def test_an_unknown_library_fails(self):
        d = lic.load()
        with tempfile.TemporaryDirectory() as t:
            f = os.path.join(t, "m")
            a = type("A", (), dict(product="switch", files=[f]))
            out, sys.stdout = sys.stdout, open(os.devnull, "w")
            try:
                open(f, "w").write("/x/libEGL.a(egl.o)\n/x/libnx.a(a.o) libblt2_ui.a(b.o) -lstdc++\n")
                self.assertEqual(lic.cmd_map(d, a), 0)
                open(f, "a").write("/x/libfoobar.a(z.o)\n")
                self.assertEqual(lic.cmd_map(d, a), 1)
                a.product = "windows"   # GNU ld on Windows: the last separator is a backslash
                open(f, "w").write("C:/m/lib/gcc/16.2.0\\libgcc_eh.a(unwind-seh.o)\n                C:/m/lib\\libws2_32.a(x.o)\n")
                self.assertEqual(lic.cmd_map(d, a), 0)
                open(f, "a").write("C:/m/lib\\libodd.a(y.o)\n")
                self.assertEqual(lic.cmd_map(d, a), 1)
            finally:
                sys.stdout.close()
                sys.stdout = out


@unittest.skipUnless(shutil.which("cmake"), "no cmake")
class LinkCheck(unittest.TestCase):
    """app20/cmake/blt2_licence_check.cmake on a small project that looks like the desktop build"""

    def configure(self, extra="", names=None, sub=False):
        with tempfile.TemporaryDirectory() as t:
            r = os.path.join(t, "r")
            os.makedirs(os.path.join(r, "app20", "cmake"))
            os.makedirs(os.path.join(r, "app20", "third_party", "zstd"))
            os.makedirs(os.path.join(r, "app20", "third_party", "newlib_x"))
            os.makedirs(os.path.join(r, "tools", "licences"))
            os.makedirs(os.path.join(r, "teakra"))
            shutil.copy(os.path.join(ROOT, "app20", "cmake", "blt2_licence_check.cmake"), os.path.join(r, "app20", "cmake"))
            if names != "none":
                shutil.copy(lic.LINK_NAMES, os.path.join(r, "tools", "licences"))
            for f in ("a.c", "app20/third_party/zstd/z.c", "app20/third_party/newlib_x/n.c", "teakra/t.c"):
                open(os.path.join(r, f), "w").write("int x_%s;\n" % re.sub(r"\W", "_", f))
            open(os.path.join(r, "CMakeLists.txt"), "w").write(
                "cmake_minimum_required(VERSION 3.19)\nproject(p C)\ninclude(app20/cmake/blt2_licence_check.cmake)\n"
                "add_library(blt2_zstd STATIC app20/third_party/zstd/z.c)\nadd_library(core STATIC a.c teakra/t.c)\n"
                "add_library(blt2_ui STATIC a.c)\ntarget_link_libraries(blt2_ui PUBLIC blt2_zstd PRIVATE core)\n"
                "add_executable(blt2 a.c)\ntarget_link_libraries(blt2 PRIVATE blt2_ui \"-framework AppKit\" /usr/lib/libm.tbd)\n" + extra)
            if sub:   # app20 below another top folder, as android/ and ios/app/ add it
                top = os.path.join(t, "top")
                os.makedirs(top)
                open(os.path.join(top, "CMakeLists.txt"), "w").write(
                    "cmake_minimum_required(VERSION 3.19)\nproject(q C)\nadd_subdirectory(../r r)\n")
                r = top
            p = subprocess.run(["cmake", "-S", r, "-B", os.path.join(t, "b")], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            return p.returncode, p.stdout.decode()

    @unittest.skipUnless(sys.platform == "darwin", "the desktop list")
    def test_link_check(self):
        rc, out = self.configure()
        self.assertEqual(rc, 0, out)
        self.assertIn("licences: every linked library has an entry (MAC", out)
        cases = {   # a line that adds something without an entry -> its name in the message
            "target_link_libraries(blt2 PRIVATE foobar)\n": "foobar",
            "target_link_libraries(blt2_zstd PUBLIC /opt/x/libquux.a)\n": "quux",
            "target_link_libraries(core PRIVATE -lbaz)\n": "baz",
            "add_library(strange STATIC a.c)\ntarget_link_libraries(core PRIVATE strange)\n": "strange",
            "target_sources(blt2_ui PRIVATE app20/third_party/newlib_x/n.c)\n": "app20/third_party/newlib_x",
            "file(MAKE_DIRECTORY ${CMAKE_SOURCE_DIR}/newdsp)\nfile(WRITE ${CMAKE_SOURCE_DIR}/newdsp/d.c \"int d;\")\n"
            "target_sources(core PRIVATE newdsp/d.c)\n": "newdsp",
            # PRIVATE to a static library: CMake itself writes $<LINK_ONLY:-lhidden> into the link interface
            "add_library(blt2_x STATIC IMPORTED GLOBAL)\nset_target_properties(blt2_x PROPERTIES IMPORTED_LOCATION /x/libblt2_x.a "
            "INTERFACE_LINK_LIBRARIES \"\\$<LINK_ONLY:hidden>\")\ntarget_link_libraries(blt2 PRIVATE blt2_x)\n": "hidden",
            "target_link_libraries(blt2 PRIVATE \"$<$<PLATFORM_ID:Darwin>:m;macextra>\")\n": "macextra",
            "target_link_libraries(blt2 PRIVATE \"$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:-Wl,--undefined=WinMain;-linside>\")\n": "inside",
            "target_link_libraries(blt2 PRIVATE \"$<LOWER_CASE:Odd>\")\n": "$<LOWER_CASE:Odd>",
            "target_link_libraries(blt2 PRIVATE \"-framework Notapple\")\n": "Notapple.framework",
            "target_link_libraries(blt2 PRIVATE /Library/Frameworks/Other.framework)\n": "Other.framework",
        }
        for extra, name in cases.items():
            rc, out = self.configure(extra)
            self.assertNotEqual(rc, 0, extra)
            self.assertIn("without an entry", out)
            self.assertIn(name, out)
        for extra in ("target_link_libraries(blt2 PRIVATE \"$<$<PLATFORM_ID:Windows>:ws2_32;bcrypt>\")\n",
                      "target_link_libraries(blt2 PRIVATE \"$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:-Wl,-dead_strip>\")\n"):
            rc, out = self.configure(extra)
            self.assertEqual(rc, 0, out)
        rc, out = self.configure(sub=True)
        self.assertEqual(rc, 0, out)
        self.assertIn("licences: every linked library has an entry (MAC", out)
        self.assertNotEqual(self.configure("target_link_libraries(blt2 PRIVATE foobar)\n", sub=True)[0], 0)
        rc, out = self.configure(names="none")
        self.assertNotEqual(rc, 0)


@unittest.skipUnless(shutil.which("cmake"), "no cmake")
class Unwrap(unittest.TestCase):
    """the functions of blt2_licence_check.cmake that read generator expressions, run with cmake -P"""

    CASES = [   # link item as CMake's property holds it; system name -> the names found, or None: must be reported as unreadable
        ("foo", "Windows", ["foo"]),
        ("$<LINK_ONLY:foo>", "Darwin", ["foo"]),
        ("$<LINK_ONLY:-lpthread>", "Generic", ["pthread"]),
        ("$<LINK_ONLY:>", "Generic", []),
        ("$<LINK_ONLY:SDL2::SDL2main>", "Windows", ["SDL2::SDL2main"]),
        ("$<BUILD_INTERFACE:/x/libfoo.a>", "Darwin", ["foo"]),
        ("$<$<PLATFORM_ID:Windows>:ws2_32>", "Windows", ["ws2_32"]),
        ("$<$<PLATFORM_ID:Windows>:ws2_32>", "Darwin", []),
        ("$<$<PLATFORM_ID:Windows,Linux>:a;b>;c", "Linux", ["c", "a", "b"]),
        ("$<$<NOT:$<PLATFORM_ID:Windows>>:dl>", "Darwin", ["dl"]),
        ("$<$<NOT:$<PLATFORM_ID:Windows>>:dl>", "Windows", []),
        ("$<$<AND:$<CONFIG:Debug>,$<PLATFORM_ID:Windows>>:x>", "Windows", ["x"]),
        ("$<$<AND:$<CONFIG:Debug>,$<PLATFORM_ID:Windows>>:x>", "Darwin", []),
        ("$<$<OR:$<PLATFORM_ID:Darwin>,$<PLATFORM_ID:iOS>>:-lobjc>", "iOS", ["objc"]),
        ("$<$<CONFIG:Debug>:dbg>", "Darwin", ["dbg"]),   # undecided here: counts as linked
        ("$<LINK_ONLY:$<$<PLATFORM_ID:Windows>:$<LINK_ONLY:deep>>>", "Windows", ["deep"]),
        ("$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:-Wl,--undefined=WinMain>", "Windows", []),
        ("$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:-Wl,--undefined=WinMain;SDL2main>", "Windows", ["SDL2main"]),
        ("$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:-Wl,--whole-archive,-lfoo,/x/libbar.a>", "Windows", ["foo", "bar"]),
        # [3.7 U-SURUM, REV4-VLISANS-1] a versioned shared library, inside -Wl, and as a file; the output's own soname is not one
        ("-Wl,--no-as-needed,/x/libfoo.so.6,libbar.so.1.2.3,/x/libbaz.so", "Linux", ["foo", "bar", "baz"]),
        ("-Wl,-soname,libmain.so.1", "Android", []),
        ("/usr/lib/libqux.so.2.0", "Linux", ["qux"]),
        ("$<IF:$<CONFIG:Debug>,food,foo>", "Darwin", ["food", "foo"]),
        ("$<IF:$<PLATFORM_ID:Windows>,,foo>", "Darwin", ["foo"]),
        ("$<LINK_LIBRARY:WHOLE_ARCHIVE,foo,bar>", "Android", ["foo", "bar"]),
        ("$<LINK_ONLY:$<LINK_LIBRARY:WEAK_FRAMEWORK,CoreHaptics>>", "iOS", []),   # -framework CoreHaptics
        ("$<INSTALL_INTERFACE:foo>", "Darwin", []),
        ("$<SOMETHING_NEW:foo>", "Darwin", None),
        ("$<LINK_ONLY:$<SOMETHING_NEW:foo>>", "Darwin", None),
        ("$<LINK_ONLY:foo>$<LINK_ONLY:bar>", "Darwin", None),
        ("-Wl,$<TARGET_FILE:foo>", "Darwin", None),
        ("$<LINK_ONLY:foo", "Darwin", None),
        ("$<ANGLE-R>", "Darwin", None),
    ]

    def test_unwrap(self):
        with tempfile.TemporaryDirectory() as t:
            f = os.path.join(t, "u.cmake")
            s = ["cmake_minimum_required(VERSION 3.19)", 'include("%s")' % os.path.join(ROOT, "app20/cmake/blt2_licence_check.cmake"),
                 "get_property(_sep GLOBAL PROPERTY BLT2_LIC_SEP)", "function(walk nr)", '  _blt2_lic_join(IN "${_sep}" _queue)', '  set(_r "")',
                 "  while(NOT _queue STREQUAL \"\")", "    list(GET _queue 0 item)", "    list(REMOVE_AT _queue 0)",
                 '    if(item MATCHES "\\\\$<")', '      _blt2_lic_unwrap("${item}" _in _st)', '      if(_st STREQUAL "unknown")',
                 '        string(APPEND _r " UNKNOWN")', '      elseif(_st STREQUAL "open")', "        list(APPEND _queue ${_in})", "      endif()",
                 "    else()", '      _blt2_lic_name("${item}" _ns _k)', "      foreach(n IN LISTS _ns)", '        string(APPEND _r " ${n}")',
                 "      endforeach()", "    endif()", "  endwhile()", '  message("R${nr}:${_r}")', "endfunction()"]
            for i, (item, system, _) in enumerate(self.CASES):
                s += ["set(CMAKE_SYSTEM_NAME %s)" % system, "set(IN [==[%s]==])" % item, "walk(%d)" % i]
            open(f, "w").write("\n".join(s) + "\n")
            p = subprocess.run(["cmake", "-P", f], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            out = p.stdout.decode()
            self.assertEqual(p.returncode, 0, out)
            got = dict(re.findall(r"^R(\d+):(.*)$", out, re.M))
            for i, (item, system, want) in enumerate(self.CASES):
                self.assertEqual(got[str(i)].split(), ["UNKNOWN"] if want is None else want, (item, system))


if __name__ == "__main__":
    unittest.main(warnings="ignore")
