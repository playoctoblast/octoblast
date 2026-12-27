#!/usr/bin/env python3
"""mask.py -- IOS-0 (docs/v35/IOS-0.md): stdin -> stdout with device identifiers and personal data masked.

run_device.sh pipes every line of `xcrun devicectl` output through this before it reaches a log or the terminal.
MASK_WORDS (environment, one per line): extra words to mask, e.g. the device's own name; non-ASCII letters in them are
matched loosely because devicectl may print them as '?'.
"""
import os
import re
import sys

words = [w for w in os.environ.get("MASK_WORDS", "").split("\n") if len(w) >= 3]
names = [re.compile("".join(re.escape(c) if ord(c) < 128 else ".{1,3}" for c in w)) for w in words]
PATS = [
    (re.compile(r"(information for |for device |device ')[^:'\n]*"), r"\1<name>"),
    (re.compile(r"[0-9A-Fa-f]{8}-[0-9A-Fa-f]{16}"), "<udid>"),
    (re.compile(r"[0-9A-Fa-f]{8}-(?:[0-9A-Fa-f]{4}-){3}[0-9A-Fa-f]{12}"), "<uuid>"),
    (re.compile(r"\b[0-9a-f]{40}\b"), "<udid>"),
    (re.compile(r"\b0x[0-9A-Fa-f]{10,16}\b"), "<ecid>"),
    (re.compile(r"[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}"), "<email>"),
    (re.compile(r"\b(?:\d{1,3}\.){3}\d{1,3}\b"), "<ip>"),
    (re.compile(r"\bfe80:[0-9A-Za-z:%]*|\b[0-9a-f]{1,4}(?::[0-9a-f]{0,4})*::[0-9a-f:]*"), "<ip6>"),
    (re.compile(r"\b\d{13,20}\b"), "<ecid>"),
    (re.compile(r"\b(?=[A-Z0-9]*\d)(?=[A-Z0-9]*[A-Z])[A-Z0-9]{10,12}\b"), "<serial>"),
    (re.compile(r"\b[A-Za-z0-9-]+\.coredevice\.local\b"), "<dns>"),
]
for line in sys.stdin:
    for n in names:
        line = n.sub("<name>", line)
    for p, r in PATS:
        line = p.sub(r, line)
    sys.stdout.write(line)
    sys.stdout.flush()
