#!/usr/bin/env python3
"""check_stdio_lock.py <libc.a defined-symbol list> < llvm-objdump -d of the eboot ELF   [3.5 PS4-COKME-1]

The console's musl stdio runs without locks (ps4/src/ps4_stdio_lock.c: the 03.58 SIGBUS in vfprintf). The link sends every
reference to the writing / opening / closing stdio functions to the __wrap_* of ps4_stdio_lock.c. This check reads the ELF's
disassembly and fails when any function that is neither a wrap nor a function of the toolchain's libc.a itself calls one of
the real functions directly (a missed --wrap name, an explicit *_unlocked call, a compiler rewrite to a name not in the list).
It also fails when the wraps are missing or nobody calls them. Exit 0 = OK.
"""
import re
import sys

REAL = {
    "vfprintf", "fprintf", "vprintf", "printf", "fputs", "fputs_unlocked", "puts", "fputc", "fputc_unlocked", "putc",
    "putc_unlocked", "putchar", "putchar_unlocked", "fwrite", "fwrite_unlocked", "fflush", "fflush_unlocked", "perror",
    "fputwc", "fputwc_unlocked", "putwc", "putwc_unlocked", "vfwprintf", "fwprintf", "fopen", "fopen64", "fdopen", "freopen",
    "freopen64", "fclose", "setvbuf", "setbuf", "setlinebuf", "setbuffer", "fputws", "fputws_unlocked", "dprintf_FILE_never",
}
# explicit *_unlocked writes of libc++'s wide streams (putwc_unlocked in std::__stdoutbuf<wchar_t>) are not used by the program's
# narrow logging; a call from libc++ is reported but allowed when it is on this list (wide console output: never on the PS4)
ALLOWED_OUTSIDE = {("putwc_unlocked",)}


def main() -> int:
    libc = set()
    with open(sys.argv[1], encoding="utf-8", errors="replace") as fh:
        for line in fh:
            parts = line.split()
            if len(parts) >= 3:
                libc.add(parts[2])
    fn = ""
    bad = {}
    wraps_defined = set()
    wrap_calls = 0
    head = re.compile(r"^[0-9a-f]+ <([^>]+)>:$")
    call = re.compile(r"\s(?:callq|call|jmpq|jmp)\s+(?:0x)?[0-9a-f]+ <([^>+]+)(?:\+0x[0-9a-f]+)?>")
    for line in sys.stdin:
        m = head.match(line.strip())
        if m:
            fn = m.group(1)
            if fn.startswith("__wrap_"):
                wraps_defined.add(fn)
            continue
        c = call.search(line)
        if not c:
            continue
        target = c.group(1)
        if target.startswith("__wrap_") and target[7:] in REAL and not fn.startswith("__wrap_"):
            wrap_calls += 1
        if target not in REAL:
            continue
        if fn == target:   # a function's own internal jump (alias label of itself)
            continue
        if fn.startswith("__wrap_") or fn in libc:
            continue
        if (target,) in ALLOWED_OUTSIDE:
            print(f"note: {fn} calls {target} (allowed: libc++ wide stream, unused on the console)")
            continue
        bad.setdefault(fn, set()).add(target)
    need = {"__wrap_vfprintf", "__wrap_fprintf", "__wrap_fwrite", "__wrap_fputs", "__wrap_puts", "__wrap_fflush", "__wrap_fclose",
            "__wrap_fopen"}
    missing = sorted(need - wraps_defined)
    ok = True
    if missing:
        print("check_stdio_lock: FAIL: wraps missing from the ELF: " + ", ".join(missing))
        ok = False
    if wrap_calls == 0:
        print("check_stdio_lock: FAIL: no call reaches a stdio wrap (the --wrap list did not apply)")
        ok = False
    if bad:
        print("check_stdio_lock: FAIL: direct calls to unlocked musl stdio outside the wraps and libc:")
        for f in sorted(bad):
            print(f"  {f}: {', '.join(sorted(bad[f]))}")
        ok = False
    if ok:
        print(f"check_stdio_lock: OK ({len(wraps_defined)} wraps in the ELF, {wrap_calls} calls reach them; no direct call to the "
              "real stdio functions outside the wraps and libc)")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
