#!/usr/bin/env python3
"""hqx_rules_gen.py HQX_SRC_DIR OUT_H -- the rule tables of app20's HQx port (present/hqx.*) from the hqx reference.

Reads src/hq2x.c, src/hq3x.c and src/hq4x.c of the hqx reference (Maxim Stepin's algorithm in Cameron Zemek's 32-bit C
version, https://github.com/grom358/hqx, LGPL-2.1-or-later; docs/V3_UPSCALE.md has the commit and the file hashes),
parses each file's PIXELrc_* macros and its 256-case `switch (pattern)`, and writes them as C++ tables:

  kHq<k>xOps[pos][n]    the macros of output position pos (row * k + column): {interp, a, b, c} = InterpN(w[a], w[b],
                        w[c]) (interp 0 = the copy `= w[a]`; b, c = 0 when unused)
  kHq<k>xBlockOf[256]   the switch body (block) each pattern runs
  kHq<k>xRules[b][pos]  per block and position: edge | t << 3 | f << 8. edge 0 = macro t always; edge 1..4 = macro t when
                        the edge test holds, else f. The edge tests are the only conditions inside the cases:
                        1 Diff(w[2], w[6]), 2 Diff(w[6], w[8]), 3 Diff(w[8], w[4]), 4 Diff(w[4], w[2]).

The parse is strict: any token it does not know, a position written twice on one path or left unwritten on a path,
or a position that depends on more than one edge test, is an error. HQX_SRC_DIR is the repository root (or its src/).
The output is deterministic; the reference itself is never copied into the tree (only these tables, which are a
derivative and carry its LGPL notice). Run with `python3 -I`.
"""
import hashlib
import os
import re
import sys

EDGES = {(2, 6): 1, (6, 8): 2, (8, 4): 3, (4, 2): 4}
TOKEN = re.compile(r"""
    (?P<case>case\s+(?P<num>\d+)\s*:)
  | (?P<lb>\{)
  | (?P<rb>\})
  | (?P<if>if\s*\(\s*Diff\(\s*w\[(?P<e1>\d)\]\s*,\s*w\[(?P<e2>\d)\]\s*\)\s*\))
  | (?P<else>else)
  | (?P<brk>break\s*;)
  | (?P<macro>PIXEL\w+)
  | (?P<ws>\s+)
  | (?P<comment>//[^\n]*)
  | (?P<bad>.)
""", re.X | re.S)
INTERP = re.compile(r"Interp(\d+)\((dp[^,]*),\s*w\[(\d)\],\s*w\[(\d)\](?:,\s*w\[(\d)\])?\);")
COPY = re.compile(r"\*\s*\(?\s*(dp[^)=]*?)\s*\)?\s*=\s*w\[(\d)\];")
ARGS = {1: 2, 2: 3, 3: 2, 4: 3, 5: 2, 6: 3, 7: 3, 8: 2, 9: 3, 10: 3}   # common.h: arguments after the destination


def fail(msg):
    sys.exit("hqx_rules_gen: " + msg)


def position(expr, k):
    terms = [t.strip() for t in expr.split("+")]
    if terms[0] != "dp":
        fail("destination %r" % expr)
    row = sum(1 for t in terms[1:] if t == "dpL")
    col = sum(int(t) for t in terms[1:] if t.isdigit())
    if any(t != "dpL" and not t.isdigit() for t in terms[1:]) or row >= k or col >= k:
        fail("destination %r" % expr)
    return row * k + col


def parse_macros(text, k):
    macros = {}
    for m in re.finditer(r"^#define\s+(PIXEL\w+)\s+(.*?)\s*$", text, re.M):
        name, body = m.group(1), m.group(2)
        im = INTERP.fullmatch(body)
        cm = COPY.fullmatch(body)
        if im:
            n = int(im.group(1))
            args = [int(a) for a in im.group(3, 4, 5) if a is not None]
            if ARGS.get(n) != len(args):
                fail("%s: Interp%d with %d arguments" % (name, n, len(args)))
            op = (n, args[0], args[1], args[2] if len(args) > 2 else 0)
            pos = position(im.group(2), k)
        elif cm:
            op = (0, int(cm.group(2)), 0, 0)
            pos = position(cm.group(1), k)
        else:
            fail("macro %s: unknown body %r" % (name, body))
        digits = re.match(r"PIXEL(\d)(\d)", name)
        if not digits or int(digits.group(1)) * k + int(digits.group(2)) != pos:
            fail("macro %s writes position %d" % (name, pos))
        macros[name] = (pos, op)
    return macros


def switch_body(text):
    i = text.find("switch (pattern)")
    if i < 0 or text.find("switch (pattern)", i + 1) >= 0:
        fail("expected exactly one `switch (pattern)`")
    j = text.index("{", i)
    depth = 0
    for e in range(j, len(text)):
        if text[e] == "{":
            depth += 1
        elif text[e] == "}":
            depth -= 1
            if depth == 0:
                return text[j + 1:e]
    fail("unterminated switch")


def tokens(body):
    out = []
    for m in TOKEN.finditer(body):
        kind = m.lastgroup
        if kind in ("ws", "comment"):
            continue
        if kind == "bad":
            fail("unexpected text near %r" % body[max(0, m.start() - 30):m.start() + 30])
        if kind == "case":
            out.append(("case", int(m.group("num"))))
        elif kind == "if":
            key = (int(m.group("e1")), int(m.group("e2")))
            if key not in EDGES:
                fail("condition Diff(w[%d], w[%d])" % key)
            out.append(("if", EDGES[key]))
        elif kind == "macro":
            out.append(("macro", m.group("macro")))
        else:
            out.append((kind, None))
    return out


class Parser:
    def __init__(self, toks):
        self.t = toks
        self.i = 0

    def peek(self):
        return self.t[self.i][0] if self.i < len(self.t) else None

    def take(self, kind):
        if self.peek() != kind:
            fail("expected %s at token %d, got %r" % (kind, self.i, self.t[self.i] if self.i < len(self.t) else None))
        tok = self.t[self.i]
        self.i += 1
        return tok[1]

    def stmts(self):
        out = []
        while self.peek() in ("macro", "if"):
            if self.peek() == "macro":
                out.append(("m", self.take("macro")))
            else:
                edge = self.take("if")
                self.take("lb")
                then = self.stmts()
                self.take("rb")
                other = []
                if self.peek() == "else":
                    self.take("else")
                    self.take("lb")
                    other = self.stmts()
                    self.take("rb")
                out.append(("if", edge, then, other))
        return out

    def groups(self):
        groups = []
        while self.i < len(self.t):
            labels = []
            while self.peek() == "case":
                labels.append(self.take("case"))
            if not labels:
                fail("expected case at token %d" % self.i)
            self.take("lb")
            body = self.stmts()
            self.take("brk")
            self.take("rb")
            groups.append((labels, body))
        return groups


def run(stmts, edges, macros, k, out, nested=0):
    for s in stmts:
        if s[0] == "m":
            pos, _ = macros[s[1]] if s[1] in macros else fail("unknown macro " + s[1])
            if out[pos] is not None:
                fail("position %d written twice (%s)" % (pos, s[1]))
            out[pos] = s[1]
        else:
            if nested:
                fail("nested edge tests are not supported")
            run(s[2] if (edges >> (s[1] - 1)) & 1 else s[3], edges, macros, k, out, nested + 1)


def scale_tables(path, k):
    text = open(path, encoding="utf-8").read()
    macros = parse_macros(text, k)
    groups = Parser(tokens(switch_body(text))).groups()
    block_of = [None] * 256
    blocks = []   # per block: per position (edge, t name, f name)
    for labels, body in groups:
        per_edges = []
        for edges in range(16):
            out = [None] * (k * k)
            run(body, edges, macros, k, out)
            if any(o is None for o in out):
                fail("cases %s: position %d not written" % (labels, out.index(None)))
            per_edges.append(out)
        rules = []
        for pos in range(k * k):
            names = [per_edges[e][pos] for e in range(16)]
            if len(set(names)) == 1:
                rules.append((0, names[0], names[0]))
                continue
            found = None
            for bit in range(4):
                t = {names[e] for e in range(16) if (e >> bit) & 1}
                f = {names[e] for e in range(16) if not (e >> bit) & 1}
                if len(t) == 1 and len(f) == 1:
                    found = (bit + 1, t.pop(), f.pop())
            if found is None:
                fail("cases %s position %d depends on more than one edge test" % (labels, pos))
            rules.append(found)
        bi = len(blocks)
        blocks.append((labels, rules))
        for p in labels:
            if not 0 <= p < 256 or block_of[p] is not None:
                fail("case %d twice or out of range" % p)
            block_of[p] = bi
    if None in block_of:
        fail("pattern %d has no case" % block_of.index(None))
    # macro index per position, in the order of the #defines
    per_pos = [[] for _ in range(k * k)]
    for name, (pos, op) in macros.items():
        per_pos[pos].append(name)
    if max(len(v) for v in per_pos) > 31:
        fail("more than 31 macros at one position")
    return macros, per_pos, block_of, blocks, text


def emit(src_dir, out_path):
    srcs = {k: os.path.join(src_dir, "hq%dx.c" % k) for k in (2, 3, 4)}
    common = os.path.join(src_dir, "common.h")
    lines = []
    shas = {}
    for p in list(srcs.values()) + [common]:
        shas[os.path.basename(p)] = hashlib.sha256(open(p, "rb").read()).hexdigest()
    lines += [
        "// app20/present/hqx_rules.h -- GENERATED by app20/tools/hqx_rules_gen.py from the hqx reference; do not edit.",
        "// Not a standalone header: present/hqx.cpp includes it inside its anonymous namespace. The rule tables of hq2x,",
        "// hq3x and hq4x: the PIXELrc_* macros and the 256-case switch of the reference's hq2x.c, hq3x.c and hq4x.c, as",
        "// data (format: the generator's docstring).",
        "//",
        "// Derived from hqx (https://github.com/grom358/hqx, commit a1c7d415f4bb7b947c4c2e47faf220b0148f4bac):",
    ]
    for name in sorted(shas):
        lines.append("//   src/%-8s sha256 %s" % (name, shas[name]))
    lines += [
        "//",
        "// Copyright (C) 2003 Maxim Stepin",
        "// Copyright (C) 2010 Cameron Zemek",
        "// Copyright (C) 2011 Francois Gannaz",
        "// This table form: Copyright (C) 2026 the blt2 project.",
        "// (The authors' contact addresses are in the reference's source files; this repository keeps no e-mail addresses.)",
        "//",
        "// This program is free software; you can redistribute it and/or modify it under the terms of the GNU Lesser",
        "// General Public License as published by the Free Software Foundation; either version 2.1 of the License, or (at",
        "// your option) any later version.",
        "//",
        "// This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the",
        "// implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public",
        "// License for more details.",
        "//",
        "// You should have received a copy of the GNU Lesser General Public License along with this program; if not,",
        "// write to the Free Software Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307 USA",
        "// (today: https://www.gnu.org/licenses/old-licenses/lgpl-2.1.html).",
        "",
    ]
    summary = []
    for k in (2, 3, 4):
        macros, per_pos, block_of, blocks, _ = scale_tables(srcs[k], k)
        width = max(len(v) for v in per_pos)
        lines.append("// ---- hq%dx: %d macros, %d blocks ----" % (k, len(macros), len(blocks)))
        lines.append("inline constexpr int kHq%dxOpsPerPos = %d;" % (k, width))
        lines.append("inline constexpr HqxOp kHq%dxOps[%d][%d] = {" % (k, k * k, width))
        for pos in range(k * k):
            ops = []
            for name in per_pos[pos]:
                _, (n, a, b, c) = macros[name]
                ops.append("{%d, %d, %d, %d}" % (n, a, b, c))
            ops += ["{0, 5, 0, 0}"] * (width - len(per_pos[pos]))
            lines.append("    {%s},  // %s" % (", ".join(ops), " ".join(per_pos[pos])))
        lines.append("};")
        lines.append("inline constexpr uint8_t kHq%dxBlockOf[256] = {" % k)
        for row in range(0, 256, 32):
            lines.append("    " + ", ".join("%d" % b for b in block_of[row:row + 32]) + ",")
        lines.append("};")
        lines.append("inline constexpr uint16_t kHq%dxRules[%d][%d] = {" % (k, len(blocks), k * k))
        for labels, rules in blocks:
            cells = []
            for pos, (edge, t, f) in enumerate(rules):
                ti, fi = per_pos[pos].index(t), per_pos[pos].index(f)
                cells.append("0x%04x" % (edge | ti << 3 | fi << 8))
            lines.append("    {%s},  // %s" % (", ".join(cells), " ".join(str(p) for p in labels)))
        lines.append("};")
        lines.append("")
        summary.append("hq%dx: %d macros (max %d per position), %d blocks" % (k, len(macros), width, len(blocks)))
    data = "\n".join(lines)
    with open(out_path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(data)
    print("\n".join(summary))
    print("wrote %s (%d bytes, sha256 %s)" % (out_path, len(data.encode()), hashlib.sha256(data.encode()).hexdigest()))


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src = sys.argv[1]
    if os.path.isdir(os.path.join(src, "src")):
        src = os.path.join(src, "src")
    emit(src, sys.argv[2])


if __name__ == "__main__":
    main()
