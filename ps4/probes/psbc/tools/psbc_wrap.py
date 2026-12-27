#!/usr/bin/env python3
# psbc_wrap.py -- 3.7 Y-PSBC (docs/v37/Y-PSBC.md): wrap an opengnm-psbc shader binary (.sb) in the envelope that the PS4
# system GLES driver (Piglet) takes through glShaderBinary(format 0). Our own code; it reads and writes three layers:
#
#   1. Piglet envelope (learned from the header layout of the PacBrew SDL 2.0.18 blobs, src/video/ps4/shaders/*.c; no blob
#      bytes are copied into anything we produce):
#        u32 magic 0xE891BC71 | u32 GLSL version (100 = "#version 100") | u32 1 (meaning unknown) | u32 n | n bytes GLSL
#        source text (not NUL-terminated) | u32 m | m bytes PSSL shader binary
#   2. PSSL shader binary (field names: opengnm-psbc include/pssl_types.h, MIT):
#        PsslBinaryHeader (0x24) | code block (codesize bytes: GnmShaderFileHeader "Shdr", the stage header, input usage
#        slots, semantics, GCN code, GnmShaderBinaryInfo "OrbShdr") | PsslBinaryParamInfo + tables + value table + strings
#   3. GCN (Sea Islands, gfx7) code: a decoder of every gfx7 encoding that names its SGPR fields, used to move the fragment
#      shader's texture and sampler descriptors from opengnm-psbc's descriptor table (PTR_INDIRECTRESOURCETABLE, which
#      Piglet does not fill) to where Piglet puts them for its own shaders: texture 0 and sampler 0 in user SGPRs
#      (IMM_RESOURCE / IMM_SAMPLER), textures 1.. and samplers 1.. through the extended user-data pointer s[2:3]
#      (PTR_EXTENDEDUSERDATA, Piglet's own multi-texture layout, learned from the PacBrew NV12 / YUV blobs). Every SGPR of
#      the code moves up, branches are relocated, and an independent read-back check compares old and new code side by side.
#      [3.7 Y-PS4GPU] generalised (PSBC-3): several textures, branches and loops, every encoding, the tail words of PacBrew's
#      texture shaders (REV-PSBC-A: spec "tail": "pacbrew"; the default "minimal" is Y-PSBC's console-proven layout).
#      Not handled (refused loudly, never guessed): uniform/constant buffers (the PS4 programs take per-draw values through
#      the vertex attributes instead), PC-relative code, M0-relative SGPR indexing, scratch, vertex shaders (the PS4
#      programs always use PacBrew's default VS).
#
# Commands (python3 -I psbc_wrap.py <cmd> ...):
#   dump <file>...                     print every field (envelope, .sb or a C file: every array in it)
#   roundtrip <file>...                parse to fields and write back from the fields; byte-identical = OK
#   crc <file>...                      recompute the OrbShdr CRC with opengnm-psbc's algorithm and compare
#   verify [--no-crc] <file>...        roundtrip + crc + the whole code decodes (fragment shaders: no refused opcode);
#                                      --no-crc for Sony-compiled blobs (their CRC is not psbc's algorithm, Y-PSBC 4.3)
#   chunk <file>...                    [3.7 Y-SDLGOLGE2] the usage chunk read backwards as Piglet's own blobs lay it out
#                                      (slot copy ending at the chunk base = header slots; extended usage length in range)
#   wrap --sb X.sb --spec S.json --glsl T.glsl --out O.bin [--c O.h --sym NAME]   (spec: see ps4/probes/psbc/shaders/*.json;
#                                      optional keys "tail": "minimal" | "pacbrew", "shift": SGPR shift, default 20)
#   selftest                           unit tests that need no outside files (synthetic envelope, param tables, every
#                                      encoding, SGPR moves, branch relocation, the read-back check, Piglet's layout)
import json
import struct
import sys

ENV_MAGIC = 0xE891BC71
SHDR = 0x72646853
ORBSHDR = b'OrbShdr'

# --------------------------------------------------------------------------------------------------------------------
# CRC of GnmShaderBinaryInfo (opengnm-psbc cmd/psbc/crc32_sb.c: CRC-32/IEEE table with a non-standard index step)
_T = []
for _i in range(256):
    _c = _i
    for _ in range(8):
        _c = (_c >> 1) ^ 0xEDB88320 if _c & 1 else _c >> 1
    _T.append(_c)


def crc32_sb(data, crc):
    for byte in data:
        idx = (byte ^ crc) & 0xff
        if idx < 0xe0:
            idx = idx + ((((idx - idx // 7) >> 1) + idx // 7) >> 2) * -6
        else:
            idx = 0
        crc = _T[idx] ^ (crc >> 8)
    return crc


def bininfo_crc(code, bininfo28):
    """psbc hashsb(): code bytes, zero pad to 8 (from the info's length field), the info without its crc field."""
    length = struct.unpack_from('<I', bininfo28, 8)[0] >> 8
    pad = (8 - (length & 7)) & 7
    h = crc32_sb(code, 0xffffffff)
    h = crc32_sb(b'\0' * pad, h)
    h = crc32_sb(bininfo28[:24], h)
    return h ^ 0xffffffff


# --------------------------------------------------------------------------------------------------------------------
# layer 1: envelope

class Envelope:
    def __init__(self, glsl=b'', sb=b'', version=100, unknown=1, magic=ENV_MAGIC):
        self.magic, self.version, self.unknown, self.glsl, self.sb = magic, version, unknown, glsl, sb

    @staticmethod
    def parse(b):
        if len(b) < 20:
            raise ValueError('envelope: too short')
        magic, ver, unk, n = struct.unpack_from('<4I', b, 0)
        if magic != ENV_MAGIC:
            raise ValueError('envelope: magic %08x' % magic)
        if 16 + n + 4 > len(b):
            raise ValueError('envelope: GLSL length %d past the end' % n)
        glsl = b[16:16 + n]
        m = struct.unpack_from('<I', b, 16 + n)[0]
        if 20 + n + m != len(b):
            raise ValueError('envelope: binary length %d does not end the file (%d)' % (m, len(b)))
        return Envelope(glsl, b[20 + n:], ver, unk, magic)

    def write(self):
        return struct.pack('<4I', self.magic, self.version, self.unknown, len(self.glsl)) + self.glsl + \
            struct.pack('<I', len(self.sb)) + self.sb


# --------------------------------------------------------------------------------------------------------------------
# layer 2: PSSL binary

HDR_FMT = '<BBHIIBBBBI'        # PsslBinaryHeader without the 16 bytes of stage/system attributes
PARAM_FMT = '<IIIIBBBBII'      # PsslBinaryParamInfo
BUF_FMT, BUF_SZ = '<IIBBBBIII', 24
CONST_FMT, CONST_SZ = '<IIBBBB4II', 32
VAR_FMT, VAR_SZ = '<BBBBIIIIIIII', 36
SAMP_FMT, SAMP_SZ = '<QII', 16
ATTR_FMT, ATTR_SZ = '<BBBBBBHII', 16
GNM_VS, GNM_PS = 1, 2
STAGE_SZ = {GNM_VS: 0x28, GNM_PS: 0x3c}


class Gnm:
    """The code block: GnmShaderFileHeader + stage header + slots + semantics + code + GnmShaderBinaryInfo."""

    @staticmethod
    def parse(g):
        o = Gnm()
        (magic, o.vermajor, o.verminor, o.type, o.hdrdw, o.aux, o.tgm, o.fh_unused) = struct.unpack_from('<IHHBBBBI', g, 0)
        if magic != SHDR:
            raise ValueError('gnm: no Shdr magic')
        if o.type not in STAGE_SZ:
            raise ValueError('gnm: stage type %d not handled (only VS 1 and PS 2)' % o.type)
        cd = struct.unpack_from('<I', g, 16)[0]
        o.shadersize, o.isusingsrt, nslots = cd & 0x7fffff, (cd >> 23) & 1, cd >> 24
        o.ecb, o.scratch = struct.unpack_from('<HH', g, 20)
        if o.type == GNM_VS:
            o.regs = list(struct.unpack_from('<7I', g, 24))
            nin, nexp, o.gsmode, o.fetch = struct.unpack_from('<4B', g, 52)
            o.ps_unused = None
        else:
            o.regs = list(struct.unpack_from('<12I', g, 24))
            nin, nexp = g[72], 0
            o.ps_unused = g[73:76]
        p = 16 + STAGE_SZ[o.type]
        o.slots = [tuple(g[p + 4 * i:p + 4 * i + 4]) for i in range(nslots)]
        p += 4 * nslots
        if o.type == GNM_VS:
            o.insem = [tuple(g[p + 4 * i:p + 4 * i + 4]) for i in range(nin)]
            p += 4 * nin
            o.expsem = [tuple(g[p + 2 * i:p + 2 * i + 2]) for i in range(nexp)]
            p += 2 * nexp
        else:
            o.insem = [struct.unpack_from('<H', g, p + 2 * i)[0] for i in range(nin)]
            p += 2 * nin
            o.expsem = []
        code0 = 16 + o.regs[0]             # spishaderpgmlo holds the code offset from the stage header in the file
        if code0 < p or code0 > len(g) - 28:
            raise ValueError('gnm: code offset %d outside the block' % code0)
        o.pad = g[p:code0]
        bi = len(g) - 28
        o.code = g[code0:bi]               # GCN code plus whatever the compiler put before the info (tail, usage chunks)
        info = g[bi:]
        if info[:7] != ORBSHDR:
            raise ValueError('gnm: no OrbShdr info at the end of the block')
        o.info_version = info[7]
        w = struct.unpack_from('<I', info, 8)[0]
        o.info_word = w
        o.chunkoff, o.info_nslots, o.info_flags, o.info_unused = info[12], info[13], info[14], info[15]
        o.hash0, o.hash1, o.crc = struct.unpack_from('<3I', info, 16)
        if o.shadersize != len(o.code) + 28:
            raise ValueError('gnm: shadersize %d != code %d + 28' % (o.shadersize, len(o.code)))
        return o

    @property
    def code_length(self):
        return self.info_word >> 8

    def info_bytes(self, crc=None):
        b = ORBSHDR + bytes([self.info_version]) + struct.pack('<I', self.info_word) + \
            bytes([self.chunkoff, self.info_nslots, self.info_flags, self.info_unused]) + \
            struct.pack('<3I', self.hash0, self.hash1, self.crc if crc is None else crc)
        return b

    def computed_crc(self):
        return bininfo_crc(self.code[:self.code_length], self.info_bytes())

    def write(self):
        b = struct.pack('<IHHBBBBI', SHDR, self.vermajor, self.verminor, self.type, self.hdrdw, self.aux, self.tgm,
                        self.fh_unused)
        cd = (self.shadersize & 0x7fffff) | (self.isusingsrt << 23) | (len(self.slots) << 24)
        b += struct.pack('<IHH', cd, self.ecb, self.scratch)
        if self.type == GNM_VS:
            b += struct.pack('<7I', *self.regs) + struct.pack('<4B', len(self.insem), len(self.expsem), self.gsmode,
                                                              self.fetch)
        else:
            b += struct.pack('<12I', *self.regs) + bytes([len(self.insem)]) + bytes(self.ps_unused)
        for s in self.slots:
            b += bytes(s)
        if self.type == GNM_VS:
            for s in self.insem:
                b += bytes(s)
            for s in self.expsem:
                b += bytes(s)
        else:
            for s in self.insem:
                b += struct.pack('<H', s)
        b += self.pad
        if len(b) != 16 + self.regs[0]:
            raise ValueError('gnm write: header %d bytes, code offset says %d' % (len(b), 16 + self.regs[0]))
        return b + self.code + self.info_bytes()


class Params:
    """PsslBinaryParamInfo and its tables. Strings are kept as Python strings; offsets are rebuilt on write."""

    @staticmethod
    def parse(pi):
        o = Params()
        nb, nc, nv, ns, nia, noa, o.nso, o.unused, vts, sts = struct.unpack_from(PARAM_FMT, pi, 0)
        q = 28

        def s(fieldpos, off):
            if off == 0:
                return None
            a = fieldpos + off
            e = pi.index(b'\0', a)
            return pi[a:e].decode('latin-1')
        o.buffers, o.constants, o.variables, o.samplers, o.inattrs, o.outattrs = [], [], [], [], [], []
        for _ in range(nb):
            r = list(struct.unpack_from(BUF_FMT, pi, q))
            o.buffers.append(r[:8] + [s(q + 20, r[8])])
            q += BUF_SZ
        for _ in range(nc):
            r = list(struct.unpack_from(CONST_FMT, pi, q))
            o.constants.append(r[:10] + [s(q + 28, r[10])])
            q += CONST_SZ
        for _ in range(nv):
            r = list(struct.unpack_from(VAR_FMT, pi, q))
            o.variables.append(r[:10] + [s(q + 28, r[10]), s(q + 32, r[11])])
            q += VAR_SZ
        for _ in range(ns):
            r = list(struct.unpack_from(SAMP_FMT, pi, q))
            o.samplers.append(r[:2] + [s(q + 12, r[2])])
            q += SAMP_SZ
        for lst, n in ((o.inattrs, nia), (o.outattrs, noa)):
            for _ in range(n):
                r = list(struct.unpack_from(ATTR_FMT, pi, q))
                lst.append(r[:7] + [s(q + 8, r[7]), s(q + 12, r[8])])
                q += ATTR_SZ
        o.valuetable = pi[q:q + vts]
        o.strtab = pi[q + vts:q + vts + sts]
        if q + vts + sts != len(pi):
            raise ValueError('params: %d bytes after the string table' % (len(pi) - q - vts - sts))
        return o

    def write(self):
        names = []

        def want(x):
            if x is not None and x not in names:
                names.append(x)
        for r in self.buffers:
            want(r[8])
        for r in self.constants:
            want(r[10])
        for r in self.variables:
            want(r[10])
            want(r[11])
        for r in self.samplers:
            want(r[2])
        for r in self.inattrs + self.outattrs:
            want(r[7])
            want(r[8])
        strtab = b''
        where = {}
        for n in names:
            where[n] = len(strtab)
            strtab += n.encode('latin-1') + b'\0'
        strtab += b'\0' * ((-len(strtab)) % 4)        # PacBrew blobs pad the string table to 4 bytes
        tables = (BUF_SZ * len(self.buffers) + CONST_SZ * len(self.constants) + VAR_SZ * len(self.variables) +
                  SAMP_SZ * len(self.samplers) + ATTR_SZ * (len(self.inattrs) + len(self.outattrs)))
        sbase = 28 + tables + len(self.valuetable)

        def off(fieldpos, x):
            return 0 if x is None else sbase + where[x] - fieldpos
        b = bytearray(struct.pack(PARAM_FMT, len(self.buffers), len(self.constants), len(self.variables),
                                  len(self.samplers), len(self.inattrs), len(self.outattrs), self.nso, self.unused,
                                  len(self.valuetable), len(strtab)))
        for r in self.buffers:
            b += struct.pack(BUF_FMT, *r[:8], off(len(b) + 20, r[8]))
        for r in self.constants:
            b += struct.pack(CONST_FMT, *r[:10], off(len(b) + 28, r[10]))
        for r in self.variables:
            q = len(b)
            b += struct.pack(VAR_FMT, *r[:10], off(q + 28, r[10]), off(q + 32, r[11]))
        for r in self.samplers:
            b += struct.pack(SAMP_FMT, *r[:2], off(len(b) + 12, r[2]))
        for r in self.inattrs + self.outattrs:
            q = len(b)
            b += struct.pack(ATTR_FMT, *r[:7], off(q + 8, r[7]), off(q + 12, r[8]))
        b += self.valuetable
        return bytes(b) + strtab


class Sb:
    @staticmethod
    def parse(sb):
        o = Sb()
        (o.vermajor, o.verminor, o.comprev, o.ahash0, o.ahash1, o.shtype, o.codetype, o.uses_srt, o.compiler,
         codesize) = struct.unpack_from(HDR_FMT, sb, 0)
        o.stageattrs = sb[20:36]
        if 36 + codesize > len(sb):
            raise ValueError('sb: codesize %d past the end' % codesize)
        o.gnm = Gnm.parse(sb[36:36 + codesize])
        o.params = Params.parse(sb[36 + codesize:])
        return o

    def write(self):
        g = self.gnm.write()
        return struct.pack(HDR_FMT, self.vermajor, self.verminor, self.comprev, self.ahash0, self.ahash1, self.shtype,
                           self.codetype, self.uses_srt, self.compiler, len(g)) + self.stageattrs + g + \
            self.params.write()


# --------------------------------------------------------------------------------------------------------------------
# layer 3: GCN (gfx7, Sea Islands ISA) decoder. Every instruction: dict {off, size, kind, w0, [w1], fields...}. It knows every
# encoding a gfx7 pixel shader can contain and, per encoding, every field that names a scalar register (SGPR), so the
# rewrite below can move them all. An unknown encoding raises GcnError; opcodes the rewrite cannot move safely (PC-relative
# code, M0-relative SGPR indexing, fork/join) decode with ins['refuse'] set and make the rewrite fail (never a guess).
# [3.7 Y-PS4GPU] generalised from Y-PSBC's straight-line subset: all encodings, branch relocation, several textures.

class GcnError(Exception):
    pass


SGPR_MAX = 103          # s0..s103; 104/105 flat_scratch, 106/107 vcc, 124 m0, 126/127 exec, 128+ constants (not moved)
LIT = 255

# SOP1 / SOP2 opcodes (gfx7) whose SGPR operands are 64-bit pairs: (dst pair, src pair)
SOP1_W = {4: (2, 2), 6: (2, 2), 8: (2, 2), 0xa: (2, 2), 0xc: (2, 2), 0xe: (1, 2), 0x10: (1, 2), 0x12: (1, 2),
          0x14: (1, 2), 0x16: (1, 2), 0x18: (1, 2), 0x1c: (2, 1), 0x1e: (2, 1), 0x24: (2, 2), 0x25: (2, 2), 0x26: (2, 2),
          0x27: (2, 2), 0x28: (2, 2), 0x29: (2, 2), 0x2a: (2, 2), 0x2b: (2, 2), 0x2d: (2, 2)}
SOP1_REFUSE = {0x1f: 's_getpc_b64', 0x20: 's_setpc_b64', 0x21: 's_swappc_b64', 0x22: 's_rfe_b64', 0x2e: 's_movrels_b32',
               0x2f: 's_movrels_b64', 0x30: 's_movreld_b32', 0x31: 's_movreld_b64', 0x32: 's_cbranch_join'}
# SOP2: (dst, src0, src1) widths
SOP2_W = {0xb: (2, 2, 2), 0xf: (2, 2, 2), 0x11: (2, 2, 2), 0x13: (2, 2, 2), 0x15: (2, 2, 2), 0x17: (2, 2, 2),
          0x19: (2, 2, 2), 0x1b: (2, 2, 2), 0x1d: (2, 2, 2), 0x1f: (2, 2, 1), 0x21: (2, 2, 1), 0x23: (2, 2, 1),
          0x25: (2, 1, 1), 0x29: (2, 2, 1), 0x2a: (2, 2, 1)}
SOP2_REFUSE = {0x2b: 's_cbranch_g_fork'}
SOPK_REFUSE = {0x11: 's_cbranch_i_fork'}
SOPK_SETREG_IMM32 = 0x15          # s_setreg_imm32_b32: a literal dword follows, no SGPR
SOPC_W = {}                       # gfx7 SOPC compares are all 32-bit
# SOPP: 2 s_branch, 4/5 scc0/1, 6/7 vccz/nz, 8/9 execz/nz; 0x17..0x1a the debugger branches (refused)
SOPP_BRANCH = {2, 4, 5, 6, 7, 8, 9}
SOPP_REFUSE = {0x17: 's_cbranch_cdbgsys', 0x18: 's_cbranch_cdbguser', 0x19: 's_cbranch_cdbgsys_or_user',
               0x1a: 's_cbranch_cdbgsys_and_user'}
SMRD_DWORDS = {0: 1, 1: 2, 2: 4, 3: 8, 4: 16, 8: 1, 9: 2, 10: 4, 11: 8, 12: 16, 0x1e: 2}
SMRD_BUFFER = {8, 9, 10, 11, 12}
VOP3B = {0x125, 0x126, 0x127, 0x128, 0x129, 0x12a, 0x16d, 0x16e, 0x176, 0x177}   # sdst in bits 14:8 (a pair)
VOP3_SGPR_DST = {0x101: 1, 0x182: 1}      # v_readlane_b32, v_readfirstlane_b32 (VOP3 forms): vdst is an SGPR
VOP3_SRC2_PAIR = {0x100, 0x128, 0x129, 0x12a}   # v_cndmask_b32, v_addc/subb/subbrev_u32: src2 is a carry/mask pair
VOP2_LITERAL = {0x20, 0x21}               # v_madmk_f32, v_madak_f32


def _lit(v):
    return v == LIT


def decode(code, length):
    """Every instruction of code[:length]. Fields named s_<role> hold SGPR operand numbers with their widths in sw_<role>."""
    out, o = [], 0
    while o < length:
        if o + 4 > len(code):
            raise GcnError('code ends inside an instruction at byte %d' % o)
        w0 = struct.unpack_from('<I', code, o)[0]
        ins = {'off': o, 'w0': w0, 'sg': []}      # sg: list of (role, value, width) SGPR-capable operand fields
        if (w0 >> 23) == 0x17d:                                   # SOP1
            op = (w0 >> 8) & 0xff
            if op in SOP1_REFUSE:
                ins['refuse'] = SOP1_REFUSE[op]
            dw, sw = SOP1_W.get(op, (1, 1))
            ins.update(kind='SOP1', op=op, sdst=(w0 >> 16) & 0x7f, ssrc0=w0 & 0xff)
            ins['sg'] = [('sdst', ins['sdst'], dw), ('ssrc0', ins['ssrc0'], sw)]
            ins['size'] = 8 if _lit(ins['ssrc0']) else 4
        elif (w0 >> 23) == 0x17e:                                 # SOPC
            ins.update(kind='SOPC', op=(w0 >> 16) & 0x7f, ssrc0=w0 & 0xff, ssrc1=(w0 >> 8) & 0xff)
            ins['sg'] = [('ssrc0', ins['ssrc0'], 1), ('ssrc1', ins['ssrc1'], 1)]
            ins['size'] = 8 if (_lit(ins['ssrc0']) or _lit(ins['ssrc1'])) else 4
        elif (w0 >> 23) == 0x17f:                                 # SOPP
            op = (w0 >> 16) & 0x7f
            if op in SOPP_REFUSE:
                ins['refuse'] = SOPP_REFUSE[op]
            ins.update(kind='SOPP', op=op, simm16=w0 & 0xffff, size=4)
        elif (w0 >> 28) == 0xb:                                   # SOPK
            op = (w0 >> 23) & 0x1f
            if op in SOPK_REFUSE:
                ins['refuse'] = SOPK_REFUSE[op]
            ins.update(kind='SOPK', op=op, sdst=(w0 >> 16) & 0x7f, size=4)
            if op == SOPK_SETREG_IMM32:
                ins['size'] = 8
            else:
                ins['sg'] = [('sdst', ins['sdst'], 1)]
        elif (w0 >> 30) == 0x2:                                   # SOP2
            op = (w0 >> 23) & 0x7f
            if op in SOP2_REFUSE:
                ins['refuse'] = SOP2_REFUSE[op]
            dw, s0w, s1w = SOP2_W.get(op, (1, 1, 1))
            ins.update(kind='SOP2', op=op, sdst=(w0 >> 16) & 0x7f, ssrc0=w0 & 0xff, ssrc1=(w0 >> 8) & 0xff)
            ins['sg'] = [('sdst', ins['sdst'], dw), ('ssrc0', ins['ssrc0'], s0w), ('ssrc1', ins['ssrc1'], s1w)]
            ins['size'] = 8 if (_lit(ins['ssrc0']) or _lit(ins['ssrc1'])) else 4
        elif (w0 >> 27) == 0x18:                                  # SMRD
            op = (w0 >> 22) & 0x1f
            if op not in SMRD_DWORDS and op not in (0x1d, 0x1f):
                raise GcnError('SMRD op %d at byte %d is not handled' % (op, o))
            ins.update(kind='SMRD', op=op, sdst=(w0 >> 15) & 0x7f, sbase=((w0 >> 9) & 0x3f) * 2,
                       imm=(w0 >> 8) & 1, offset=w0 & 0xff)
            n = SMRD_DWORDS.get(op, 0)
            ins['size'] = 8 if (ins['imm'] == 0 and ins['offset'] == LIT) else 4
            if n:
                ins['sg'] = [('sdst', ins['sdst'], n)]
                if op != 0x1e:                                    # s_memtime has no base
                    ins['sg'].append(('sbase', ins['sbase'], 4 if op in SMRD_BUFFER else 2))
                if ins['imm'] == 0 and ins['offset'] != LIT:
                    ins['sg'].append(('soff', ins['offset'], 1))
        elif (w0 >> 25) == 0x3f:                                  # VOP1
            op = (w0 >> 9) & 0xff
            ins.update(kind='VOP1', op=op, src0=w0 & 0x1ff, vdst=(w0 >> 17) & 0xff)
            ins['size'] = 8 if ins['src0'] == LIT else 4
            ins['sg'] = [('src0', ins['src0'], 1)]
            if op == 2:                                           # v_readfirstlane_b32: vdst is an SGPR
                ins['sg'].append(('vdst', ins['vdst'], 1))
        elif (w0 >> 25) == 0x3e:                                  # VOPC
            ins.update(kind='VOPC', op=(w0 >> 17) & 0xff, src0=w0 & 0x1ff)
            ins['size'] = 8 if ins['src0'] == LIT else 4
            ins['sg'] = [('src0', ins['src0'], 1)]
        elif (w0 >> 31) == 0:                                     # VOP2 (after VOP1 / VOPC: those are VOP2 op 0x3f / 0x3e)
            op = (w0 >> 25) & 0x3f
            ins.update(kind='VOP2', op=op, src0=w0 & 0x1ff, vsrc1=(w0 >> 9) & 0xff, vdst=(w0 >> 17) & 0xff)
            ins['size'] = 8 if (ins['src0'] == LIT or op in VOP2_LITERAL) else 4
            ins['sg'] = [('src0', ins['src0'], 1)]
            if op == 1:                                           # v_readlane_b32: vdst is an SGPR, vsrc1 the lane SGPR
                ins['sg'] += [('vdst', ins['vdst'], 1), ('vsrc1', ins['vsrc1'], 1)]
            elif op == 2:                                         # v_writelane_b32: vsrc1 is the lane SGPR
                ins['sg'] += [('vsrc1', ins['vsrc1'], 1)]
        elif (w0 >> 26) == 0x32:                                  # VINTRP (VGPRs, attribute, m0 implicit)
            ins.update(kind='VINTRP', size=4)
        elif (w0 >> 26) == 0x34:                                  # VOP3 (a and b)
            w1 = struct.unpack_from('<I', code, o + 4)[0]
            op = (w0 >> 17) & 0x1ff
            ins.update(kind='VOP3', op=op, w1=w1, src0=w1 & 0x1ff, src1=(w1 >> 9) & 0x1ff, src2=(w1 >> 18) & 0x1ff,
                       size=8, vop3b=op in VOP3B, vopc=op < 0x100)
            ins['sg'] = [('src0', ins['src0'], 1), ('src1', ins['src1'], 1),
                         ('src2', ins['src2'], 2 if op in VOP3_SRC2_PAIR else 1)]
            if op < 0x100:                                        # VOPC as VOP3: sdst in bits 7:0 (a pair)
                ins['sg'].append(('vdst8', w0 & 0xff, 2))
            elif op in VOP3_SGPR_DST:
                ins['sg'].append(('vdst8', w0 & 0xff, 1))
            if op in VOP3B:
                ins['sg'].append(('sdst7', (w0 >> 8) & 0x7f, 2))
        elif (w0 >> 26) == 0x3c:                                  # MIMG
            w1 = struct.unpack_from('<I', code, o + 4)[0]
            ins.update(kind='MIMG', w1=w1, op=(w0 >> 18) & 0x7f, srsrc=((w1 >> 16) & 0x1f) * 4,
                       ssamp=((w1 >> 21) & 0x1f) * 4, size=8)
            ins['sg'] = [('srsrc', ins['srsrc'], 8 if not ((w0 >> 15) & 1) else 4), ('ssamp', ins['ssamp'], 4)]
        elif (w0 >> 26) in (0x38, 0x3a):                          # MUBUF / MTBUF
            w1 = struct.unpack_from('<I', code, o + 4)[0]
            ins.update(kind='MUBUF' if (w0 >> 26) == 0x38 else 'MTBUF', w1=w1, srsrc=((w1 >> 16) & 0x1f) * 4,
                       soffset=(w1 >> 24) & 0xff, size=8)
            ins['sg'] = [('srsrc', ins['srsrc'], 4), ('soffset', ins['soffset'], 1)]
        elif (w0 >> 26) == 0x36:                                  # DS (VGPRs, m0 implicit)
            ins.update(kind='DS', w1=struct.unpack_from('<I', code, o + 4)[0], size=8)
        elif (w0 >> 26) == 0x3e:                                  # EXP
            ins.update(kind='EXP', w1=struct.unpack_from('<I', code, o + 4)[0], size=8)
        else:
            raise GcnError('unhandled encoding %08x at byte %d' % (w0, o))
        if ins['size'] == 8 and 'w1' not in ins:
            if o + 8 > len(code):
                raise GcnError('code ends inside an instruction at byte %d' % o)
            ins['w1'] = struct.unpack_from('<I', code, o + 4)[0]
        out.append(ins)
        o += ins['size']
    if o != length:
        raise GcnError('decode ran past the code length')
    return out


def branch_target(ins):
    """Byte offset a SOPP branch jumps to (simm16 is a signed dword count from the next instruction)."""
    s = ins['simm16']
    if s & 0x8000:
        s -= 0x10000
    return ins['off'] + 4 + 4 * s


def sgpr_used(insts):
    """1 + the highest SGPR number any operand names (vcc, m0, exec and constants are not counted). A vector-ALU source
    is counted as a pair (it may be a 64-bit operand; the decoder does not track operand widths of VALU opcodes)."""
    used = 0
    for ins in insts:
        valu = ins['kind'] in ('VOP1', 'VOP2', 'VOPC', 'VOP3')
        for role, v, w in ins['sg']:
            if v <= SGPR_MAX:
                if valu and role in ('src0', 'src1', 'src2'):
                    w = max(w, 2)
                used = max(used, v + w)
    return used


def _put(ins, role, new):
    """Write SGPR operand `role` of `ins` (w0/w1 updated in place)."""
    w0 = ins['w0']
    k = ins['kind']
    if role == 'sdst':
        if k == 'SMRD':
            ins['w0'] = (w0 & ~(0x7f << 15)) | (new << 15)
        else:
            ins['w0'] = (w0 & ~(0x7f << 16)) | (new << 16)
    elif role == 'ssrc0':
        ins['w0'] = (w0 & ~0xff) | new
    elif role == 'ssrc1':
        ins['w0'] = (w0 & ~(0xff << 8)) | (new << 8)
    elif role == 'sbase':
        if new % 2:
            raise GcnError('SMRD base s%d is odd after the move' % new)
        ins['w0'] = (w0 & ~(0x3f << 9)) | ((new // 2) << 9)
    elif role == 'soff':
        ins['w0'] = (w0 & ~0xff) | new
    elif role == 'src0':
        if k == 'VOP3':
            ins['w1'] = (ins['w1'] & ~0x1ff) | new
        else:
            ins['w0'] = (w0 & ~0x1ff) | new
    elif role == 'src1':
        ins['w1'] = (ins['w1'] & ~(0x1ff << 9)) | (new << 9)
    elif role == 'src2':
        ins['w1'] = (ins['w1'] & ~(0x1ff << 18)) | (new << 18)
    elif role == 'vdst':                                          # VOP1 / VOP2 vdst used as an SGPR
        ins['w0'] = (w0 & ~(0xff << 17)) | (new << 17)
    elif role == 'vsrc1':
        ins['w0'] = (w0 & ~(0xff << 9)) | (new << 9)
    elif role == 'vdst8':
        ins['w0'] = (w0 & ~0xff) | new
    elif role == 'sdst7':
        ins['w0'] = (w0 & ~(0x7f << 8)) | (new << 8)
    elif role in ('srsrc', 'ssamp'):
        if new % 4:
            raise GcnError('%s s%d is not 4-aligned after the move' % (role, new))
        sh = 16 if role == 'srsrc' else 21
        ins['w1'] = (ins['w1'] & ~(0x1f << sh)) | ((new // 4) << sh)
    elif role == 'soffset':
        ins['w1'] = (ins['w1'] & ~(0xff << 24)) | (new << 24)
    else:
        raise GcnError('internal: role %s' % role)


def encode(ins, code):
    raw = code[ins['off']:ins['off'] + ins['size']]
    b = struct.pack('<I', ins['w0'])
    if ins['size'] == 8:
        b += struct.pack('<I', ins['w1']) if 'w1' in ins and ins['kind'] in (
            'VOP3', 'MIMG', 'MUBUF', 'MTBUF', 'DS', 'EXP') else raw[4:8]
    return b


def s_mov_b32(dst, src):
    return struct.pack('<I', (0x17d << 23) | (dst << 16) | (3 << 8) | src)


def s_mov_b64(dst, src):
    return struct.pack('<I', (0x17d << 23) | (dst << 16) | (4 << 8) | src)


def s_load(dwords, dst, base, off_dw):
    op = {1: 0, 2: 1, 4: 2, 8: 3, 16: 4}[dwords]
    if off_dw > 255 or base % 2:
        raise GcnError('s_load offset %d / base s%d out of range' % (off_dw, base))
    return struct.pack('<I', (0x18 << 27) | (op << 22) | (dst << 15) | ((base // 2) << 9) | (1 << 8) | off_dw)


TABLE_STRIDE = 64        # opengnm-psbc psbc_compile.c: descriptor-set binding N starts at byte N * 64
TABLE_SAMPLER = 32       # combined image sampler: T# at +0, S# at +32


def rewrite_ps(code, length, table_sgpr, sources, old_user, new_user, shift, prim=True):
    """Move a psbc fragment shader from its descriptor table to Piglet's user-SGPR layout.

    table_sgpr: the 32-bit table pointer (psbc's PTR_INDIRECTRESOURCETABLE slot). sources: {(binding, 'T'|'S'): (how, reg,
    dword)} with how 'mov' (the descriptor is already in s[reg..], e.g. IMM_RESOURCE s[4:11]) or 'load' (it is at dword
    `dword` of the buffer the 64-bit pointer s[reg:reg+1] points at, e.g. Piglet's extended user data s[2:3]).
    old_user / new_user: USER_SGPR before and after; the hardware puts the PS prim mask right after the user SGPRs.
    shift (a multiple of 4, so 4-aligned descriptor groups stay aligned): every SGPR the ACO code names moves up by this
    many registers, clear of the new user SGPRs and the prim mask; a first instruction copies the prim mask from
    s[new_user] to s[old_user + shift], where the shifted code reads it.
    Branches (s_branch, s_cbranch_*) are relocated: every target is mapped to the new place of the same instruction.
    [3.7 Y-SDLGOLGE] prim=False (vertex shaders: no prim mask, nothing prepended); a source (binding, 'C') is a uniform
    buffer V# (4 dwords at +0 of the binding: radv's UNIFORM_BUFFER descriptor), e.g. Piglet's IMM_CONSTBUFFER s[8:11].
    Returns (new code bytes, new length, notes)."""
    if shift % 4 or old_user + shift <= new_user:
        raise GcnError('shift %d must be a multiple of 4 and clear s[%d]' % (shift, new_user))
    insts = decode(code, length)
    for ins in insts:
        if 'refuse' in ins:
            raise GcnError('%s at byte %d: the rewrite does not handle it' % (ins['refuse'], ins['off']))
    if sgpr_used(insts) + shift > SGPR_MAX + 1 - 2:
        raise GcnError('%d SGPRs + shift %d does not fit gfx7 (vcc needs the last two)' % (sgpr_used(insts), shift))
    starts = {i['off'] for i in insts} | {length}
    if prim:
        pre = s_mov_b32(old_user + shift, new_user)
        notes = ['prepended s_mov_b32 s%d, s%d (prim mask from its new place to where the shifted code reads it)' % (
            old_user + shift, new_user)]
    else:
        pre, notes = b'', []
    pieces = []          # (old offset, bytes or None for a branch, ins)
    loads = 0
    for ins in insts:
        k = ins['kind']
        if k == 'SOPP' and ins['op'] in SOPP_BRANCH:
            t = branch_target(ins)
            if t not in starts:
                raise GcnError('branch at byte %d jumps to byte %d, not an instruction' % (ins['off'], t))
            pieces.append((ins['off'], None, ins))
            continue
        if k == 'SMRD' and ins['op'] in SMRD_DWORDS and ins['sbase'] == table_sgpr:
            n = SMRD_DWORDS[ins['op']]
            if ins['imm'] != 1 or ins['op'] in SMRD_BUFFER:
                raise GcnError('table access at byte %d is not an immediate-offset s_load' % ins['off'])
            byteoff = ins['offset'] * 4
            b, part = divmod(byteoff, TABLE_STRIDE)
            what = table_kind(n, part, b, sources)
            if what is None or (b, what) not in sources:
                raise GcnError('table load of %d dwords at byte %d (binding %d +%d) is not a declared texture T#/S#' % (
                    n, byteoff, b, part))
            how, reg, dw = sources[(b, what)]
            dst = ins['sdst'] + shift
            if how == 'mov':
                out = b''.join(s_mov_b64(dst + j, reg + j) for j in range(0, n, 2))
                notes.append('byte %d: binding %d %s# s_load_dwordx%d s[%d:%d] -> %d x s_mov_b64 from s[%d:%d]' % (
                    ins['off'], b, what, n, ins['sdst'], ins['sdst'] + n - 1, n // 2, reg, reg + n - 1))
            else:
                out = s_load(n, dst, reg, dw)
                notes.append('byte %d: binding %d %s# s_load_dwordx%d from the table -> from s[%d:%d] dword %d' % (
                    ins['off'], b, what, n, reg, reg + 1, dw))
            loads += 1
            pieces.append((ins['off'], out, ins))
            continue
        for role, v, w in ins['sg']:
            if role == 'sbase' and v == table_sgpr:
                raise GcnError('unexpected table access at byte %d' % ins['off'])
            if v <= SGPR_MAX:
                _put(ins, role, v + shift)
        pieces.append((ins['off'], encode(ins, code), ins))
    if loads == 0:
        raise GcnError('no descriptor table load found')
    # new offsets (branches keep their 4 bytes)
    newoff, o = {}, len(pre)
    for off, b, ins in pieces:
        newoff[off] = o
        o += 4 if b is None else len(b)
    newoff[length] = o
    out = pre
    nb = 0
    for off, b, ins in pieces:
        if b is None:
            t = newoff[branch_target(ins)]
            d = (t - (newoff[off] + 4)) // 4
            if not -0x8000 <= d <= 0x7fff:
                raise GcnError('branch at byte %d out of range after the move' % off)
            b = struct.pack('<I', (ins['w0'] & ~0xffff) | (d & 0xffff))
            nb += 1
        out += b
    if nb:
        notes.append('%d branches relocated' % nb)
    return out, len(out), notes


def table_kind(n, part, binding, sources):
    """What a table load of n dwords at byte `part` of `binding` is: 'T' (T#), 'S' (S#) or 'C' (uniform buffer V#; only
    when the sources declare one for that binding, so a fragment shader's 4-dword load at +0 is never taken for one)."""
    if (n, part) == (4, 0) and (binding, 'C') in sources:
        return 'C'
    return {(8, 0): 'T', (4, TABLE_SAMPLER): 'S'}.get((n, part))


def check_rewrite(old, old_len, new, new_len, table_sgpr, shift, sources, prim=True):
    """Independent read-back of a rewrite (wrap() runs it on every shader): decodes both programs and walks them side by
    side. Every old instruction must reappear with only its SGPR fields moved by `shift` (all other bits equal), every
    table load must be replaced by the declared copy/load, every branch must land on the new place of its old target."""
    a = decode(old, old_len)
    b = decode(new, new_len)
    j = 1 if prim else 0                            # b[0] is the prim-mask copy (fragment shaders)
    where = {}
    pend = []
    for ins in a:
        where[ins['off']] = b[j]['off'] if j < len(b) else new_len
        if ins['kind'] == 'SMRD' and ins['op'] in SMRD_DWORDS and ins['sbase'] == table_sgpr:
            n = SMRD_DWORDS[ins['op']]
            bnd, part = divmod(ins['offset'] * 4, TABLE_STRIDE)
            how, reg, dw = sources[(bnd, table_kind(n, part, bnd, sources))]
            if how == 'mov':
                for q in range(0, n, 2):
                    x = b[j]
                    if not (x['kind'] == 'SOP1' and x['op'] == 4 and x['sdst'] == ins['sdst'] + shift + q and
                            x['ssrc0'] == reg + q):
                        raise GcnError('check: byte %d: descriptor copy %d wrong' % (ins['off'], q))
                    j += 1
            else:
                x = b[j]
                if not (x['kind'] == 'SMRD' and x['op'] == ins['op'] and x['sdst'] == ins['sdst'] + shift and
                        x['sbase'] == reg and x['imm'] == 1 and x['offset'] == dw):
                    raise GcnError('check: byte %d: descriptor load wrong' % ins['off'])
                j += 1
            continue
        x = b[j]
        j += 1
        if x['kind'] != ins['kind'] or x.get('op') != ins.get('op') or x['size'] != ins['size']:
            raise GcnError('check: byte %d: instruction changed kind/op/size' % ins['off'])
        if ins['kind'] == 'SOPP' and ins['op'] in SOPP_BRANCH:
            if (x['w0'] & ~0xffff) != (ins['w0'] & ~0xffff):
                raise GcnError('check: byte %d: branch bits changed' % ins['off'])
            pend.append((ins, x))
            continue
        if len(x['sg']) != len(ins['sg']):
            raise GcnError('check: byte %d: operand list changed' % ins['off'])
        for (r1, v1, w1), (r2, v2, w2) in zip(ins['sg'], x['sg']):
            want = v1 + shift if v1 <= SGPR_MAX else v1
            if r1 != r2 or v2 != want:
                raise GcnError('check: byte %d: %s s%d -> s%d (want s%d)' % (ins['off'], r1, v1, v2, want))
        # bits outside the SGPR fields must be equal: compare after putting the old values back into the new words
        y = dict(x)
        for (r2, v2, w2), (r1, v1, w1) in zip(x['sg'], ins['sg']):
            _put(y, r2, v1)
        if y['w0'] != ins['w0'] or (ins['size'] == 8 and y.get('w1') != ins.get('w1')):
            raise GcnError('check: byte %d: bits outside the SGPR fields changed' % ins['off'])
    if j != len(b):
        raise GcnError('check: %d extra instructions at the end' % (len(b) - j))
    where[old_len] = new_len
    for ins, x in pend:
        if branch_target(x) != where[branch_target(ins)]:
            raise GcnError('check: branch at byte %d lands at %d, want %d' % (ins['off'], branch_target(x),
                                                                              where[branch_target(ins)]))
    if sgpr_used(b) > SGPR_MAX + 1 - 2:
        raise GcnError('check: SGPR range too high')
    return len(pend)


# --------------------------------------------------------------------------------------------------------------------
# building the binaries

TYPES = {'float1': 0, 'float2': 1, 'float3': 2, 'float4': 3, 'float4x4': 35}
SEM_USERDEFINED, SEM_SPOSITION, SEM_SPOINTSIZE, SEM_STARGETOUTPUT = 36, 46, 20, 56
CHUNK_TAIL = struct.pack('<II', 1, 0xbeef)     # the last two dwords before OrbShdr in every PacBrew blob (meaning unknown)
USAGE_EXT, USAGE_T, USAGE_S, USAGE_PTR_EXT = 0x00, 0x51, 0x41, 0x1b
EXT_HEADER = (0x4a, 0x08, 0x00)                # first three bytes of the extended usage info when extended user data is used


def piglet_layout(n):
    """Piglet's user-SGPR layout for n combined textures, as PacBrew's 1-, 2- and 3-texture blobs show it: T#0 in s[4:11],
    S#0 in s[12:15]; textures 1.. live in extended user data (pointer s[2:3], PTR_EXTENDEDUSERDATA api slot 1), virtual
    register r >= 16 at dword r - 16: first the T#s of textures 1..n-1 (8 dwords each), then their S#s (4 each).
    Returns (slots, sources for rewrite_ps, extended dwords)."""
    if n == 0:
        return [], {}, 0
    slots = []
    if n >= 2:
        slots.append((USAGE_PTR_EXT, 1, 2, 0x00))
    slots += [(0x00, 0, 4, 0x03), (0x01, 0, 12, 0x00)]
    src = {(0, 'T'): ('mov', 4, 0), (0, 'S'): ('mov', 12, 0)}
    r = 16
    for i in range(1, n):
        slots.append((0x00, i, r, 0x03))
        src[(i, 'T')] = ('load', 2, r - 16)
        r += 8
    for i in range(1, n):
        slots.append((0x01, i, r, 0x00))
        src[(i, 'S')] = ('load', 2, r - 16)
        r += 4
    return slots, src, r - 16


def ext_usage_info(n, ext_dw):
    """[REV-PSBC-A] the words PacBrew's texture shaders carry between the code and the slot copy (GnmShaderBinaryInfo
    flag 0x04 'hasextendedusageinfo'). Read from the 1-texture (argb/bgr/rgb), 2-texture (nv12) and 3-texture (yuv) blobs:
    [only with extended user data: 4a 08 00 <extended dwords>] [one byte per user-SGPR slot: ptr 00, T# 51, S# 41; then 00]
    [only with extended user data: one byte per extended slot, T#s then S#s; then 00], zero-padded to 4 bytes, then a
    dword with the byte length of all that. Meaning of the byte values unknown; reproduced, not interpreted."""
    if n == 0:
        return b''
    b = bytes(EXT_HEADER + (ext_dw,)) if n >= 2 else b''
    b += bytes(([USAGE_EXT] if n >= 2 else []) + [USAGE_T, USAGE_S, 0])
    if n >= 2:
        b += bytes([USAGE_T] * (n - 1) + [USAGE_S] * (n - 1) + [0])
    b += b'\0' * ((-len(b)) % 4)
    return b + struct.pack('<I', len(b))


def build_params(spec):
    """Param tables in the PacBrew/Sony style (the field values our spec describes; see shaders/*.json)."""
    p = Params()
    p.nso, p.unused, p.valuetable = 0, 0, b''
    p.buffers, p.constants, p.variables, p.samplers = [], [], [], []
    for u in spec.get('uniforms', []):
        # [3.7 Y-SDLGOLGE] vertex-shader uniforms, as the PacBrew default VS lists u_projection (field values are layout
        # facts read from its header tables, not interpreted): one constant buffer __GLOBAL_CB__ (resource 0, 64 bytes),
        # one constant entry per matrix column (byte offset, index), one variable entry. Only a single mat4 is handled.
        if u['type'] != 'float4x4' or len(spec['uniforms']) != 1:
            raise ValueError('build_params: only one mat4 uniform is handled (got %r)' % (spec['uniforms'],))
        p.buffers.append([0, 64, 22, 4, 106, 0, 1, 0, '__GLOBAL_CB__'])
        for k in range(4):
            p.constants.append([16 * k, k, 0, 3, 22, 0, 0, 0, 0, 0, '%s[%d]' % (u['name'], k)])
        p.variables.append([35, 1, 0, 3, 0, 64, 0, 0xffffffff, 0, 0, u['name'], '(no_name)'])
    for t in spec.get('textures', []):
        # resourceidx, stridesize, buffertype TEXTURE2D 2, internal TEXTURE_SAMPLER 5, type FLOAT4 3, 0, numelems,
        # elementoff, name
        p.buffers.append([t['resource'], 0, 2, 5, 3, 0, 0, 0, t['name']])
    p.inattrs, p.outattrs = [], []
    for i, a in enumerate(spec.get('inputs', [])):
        p.inattrs.append([TYPES[a['type']], SEM_USERDEFINED, 0, i, 0, 0, 0, a['name'], a['name'].upper()])
    for i, a in enumerate(spec.get('outputs', [])):
        sem = {'gl_FragColor': SEM_STARGETOUTPUT, 'gl_Position': SEM_SPOSITION,
               'gl_PointSize': SEM_SPOINTSIZE}.get(a['name'], SEM_USERDEFINED)
        semname = '(no_name)' if a['name'].startswith('gl_') else a['name'].upper()
        p.outattrs.append([TYPES[a['type']], sem, 0, i, 0, 0, 0, a['name'], semname])
    return p


def wrap(sb_bytes, spec, glsl):
    """psbc .sb + spec -> (envelope bytes, notes). spec keys: stage ('fragment'), inputs, outputs, textures (in binding
    order; resource = api slot), descriptors ('none' | 'imm'), tail ('minimal' = Y-PSBC's console-proven layout: code,
    zero fill, slot copy, [1, 0xbeef]; 'pacbrew' = PacBrew's: code, extended usage info, slot copy, zero fill, [1, 0xbeef];
    default minimal), marker (bool, default true: prepend the s_mov_b32 vcc_hi marker every PacBrew blob has), hash (64-bit
    int; default: FNV-1a of the final code region, so different shaders never share a hash), shift (default 20)."""
    sb = Sb.parse(sb_bytes)
    g = sb.gnm
    notes = []
    if g.type != GNM_PS:
        raise ValueError('wrap: only fragment shaders are wrapped (Gnm type %d)' % g.type)
    length = g.code_length
    code = g.code
    if length > len(code):
        raise ValueError('wrap: info length %d > code %d' % (length, len(code)))
    insts = decode(code, length)                 # fails on anything outside gfx7
    ends = [i for i in insts if i['kind'] == 'SOPP' and i['op'] == 1]
    if not ends:
        raise ValueError('wrap: no s_endpgm in the code')
    slots = list(g.slots)
    rsrc2 = g.regs[3]
    user_sgpr = (rsrc2 >> 1) & 0x1f
    mode = spec.get('descriptors', 'none')
    tail_kind = spec.get('tail', 'minimal')
    if (rsrc2 & 1) or (rsrc2 >> 7) & 0x3f:
        raise ValueError('wrap: scratch or other system SGPRs enabled in rsrc2 %08x; only the prim mask is handled' % rsrc2)
    # psbc pads after the last s_endpgm with s_code_end (a gfx10 opcode, never executed); PacBrew code ends at s_endpgm.
    # Only padding after the LAST s_endpgm goes (a branchy program can have several s_endpgm).
    last = ends[-1]
    if last['off'] + 4 < length:
        rest = decode(code[last['off'] + 4:length], length - last['off'] - 4)
        if any(not (r['kind'] == 'SOPP' and r['op'] in (0, 31)) for r in rest):   # s_nop / s_code_end only
            raise ValueError('wrap: instructions after the last s_endpgm')
        notes.append('dropped %d bytes of padding after s_endpgm' % (length - last['off'] - 4))
        length = last['off'] + 4
    for i in decode(code, length):
        if i['kind'] == 'SOPP' and i['op'] in SOPP_BRANCH and branch_target(i) > length:
            raise ValueError('wrap: a branch jumps past s_endpgm')
    texs = spec.get('textures', [])
    if [t['resource'] for t in texs] != list(range(len(texs))):
        raise ValueError('wrap: texture resources must be 0..n-1 in binding order')
    ext_dw = 0
    if mode == 'none':
        if slots:
            raise ValueError('wrap: spec says no resources but psbc wrote %d input usage slots' % len(slots))
        if texs:
            raise ValueError('wrap: textures listed with descriptors none')
    elif mode == 'imm':
        if len(slots) != 1 or slots[0][0] != 0x1c:
            raise ValueError('wrap: expected one PTR_INDIRECTRESOURCETABLE slot, got %r' % (slots,))
        if not texs:
            raise ValueError('wrap: descriptors imm needs at least one texture')
        table = slots[0][2]
        new_user, shift = 16, spec.get('shift', 20)
        newslots, sources, ext_dw = piglet_layout(len(texs))
        old_code, old_len = code, length
        code, length, n = rewrite_ps(code, length, table, sources, user_sgpr, new_user, shift)
        nbr = check_rewrite(old_code, old_len, code, length, table, shift, sources)
        notes += n
        notes.append('USER_SGPR %d -> %d; every SGPR of the ACO code moves up by %d; read-back check OK (%d branches)' % (
            user_sgpr, new_user, shift, nbr))
        rsrc2 = (rsrc2 & ~(0x1f << 1)) | (new_user << 1)
        slots = newslots
    else:
        raise ValueError('wrap: descriptors must be none or imm')
    # SGPR count: rsrc1 SGPRS field [9:6] = granules of 8 minus one; grow it to cover the shifted range + VCC
    rsrc1 = g.regs[2]
    used = max(((rsrc2 >> 1) & 0x1f) + 1, sgpr_used(decode(code, length)))   # prim mask right after the user SGPRs
    need = (used + 2 + 7) // 8 - 1
    field = (rsrc1 >> 6) & 0xf
    if need > field:
        notes.append('rsrc1 SGPRS field %d -> %d (%d SGPRs used + VCC)' % (field, need, used))
        rsrc1 = (rsrc1 & ~(0xf << 6)) | (need << 6)
    if need > 12:
        raise ValueError('wrap: %d SGPRs is past the gfx7 limit' % used)
    marker = spec.get('marker', True)
    body = code[:length]
    pre = 8 if marker else 0
    slotb = b''.join(bytes(x) for x in slots)
    if tail_kind == 'minimal':
        # Y-PSBC (console run T-56 passed with this): [code][zero fill][slot copy][1, 0xbeef]
        pad = (-(pre + len(body))) % 4
        fill = 0
        while (pre + len(body) + pad + fill + len(slotb) + len(CHUNK_TAIL)) % 8:
            fill += 4
        mid, chunk = b'\0' * (pad + fill) + slotb, CHUNK_TAIL
    elif tail_kind == 'pacbrew':
        # PacBrew: [code][extended usage info][slot copy][zero fill][1, 0xbeef]; the chunk offset covers the fill
        mid = ext_usage_info(len(texs), ext_dw) + slotb
        fill = 0
        while (pre + len(body) + len(mid) + fill + len(CHUNK_TAIL)) % 8:
            fill += 4
        chunk = b'\0' * fill + CHUNK_TAIL
    else:
        raise ValueError('wrap: tail must be minimal or pacbrew')
    region_dw = (pre + len(body) + len(mid) + len(chunk)) // 4
    if marker:
        # s_mov_b32 vcc_hi, lit: every PacBrew blob starts with it and (lit + 1) * 2 is the dword offset of the
        # OrbShdr info from the start of the code (true for all ten blobs); the system can find the info from the code
        lit = region_dw // 2 - 1
        body = struct.pack('<II', 0xbeeb03ff, lit) + body
        notes.append('prepended s_mov_b32 vcc_hi, %d (OrbShdr info at dword %d)' % (lit, region_dw))
    length = len(body)
    code = body + mid + chunk
    assert len(code) == region_dw * 4 and len(code) % 8 == 0
    decode(code, length)                                  # the final program must decode as a whole
    g.code = code
    g.slots = slots
    g.regs[2], g.regs[3] = rsrc1, rsrc2
    hdr = 16 + STAGE_SZ[GNM_PS] + 4 * len(slots) + 2 * len(g.insem)
    g.pad = b'\0' * ((-hdr) % 4)
    g.regs[0] = STAGE_SZ[GNM_PS] + 4 * len(slots) + 2 * len(g.insem) + len(g.pad)
    g.hdrdw = g.regs[0] // 4
    g.shadersize = len(code) + 28
    g.info_word = (g.info_word & 0xff) | (length << 8)
    g.chunkoff = len(chunk) // 4
    g.tgm = spec.get('target_gpu_mode', 0)              # PacBrew: 0 (unspecified); psbc writes 1 (base)
    g.info_nslots = len(slots)
    g.info_flags = 0x08 | (0x04 if slots else 0)       # as PacBrew: 0x0c with slots, 0x08 without (meaning unknown)
    h = spec.get('hash')
    if h is None:
        h = 0xcbf29ce484222325
        for x in code:
            h = ((h ^ x) * 0x100000001b3) & 0xffffffffffffffff
    g.hash0, g.hash1 = h & 0xffffffff, (h >> 32) & 0xffffffff
    g.crc = g.computed_crc()
    sb.ahash0, sb.ahash1 = g.hash0, g.hash1
    sb.compiler = spec.get('compiler_type', 2)          # 2 = ORBIS_ESSLC (PacBrew); psbc writes 0 (unspecified)
    sb.comprev = spec.get('compiler_revision', 0xbeef)
    sb.params = build_params(spec)
    if len(sb.params.inattrs) != len(g.insem):
        raise ValueError('wrap: spec has %d inputs, shader reads %d' % (len(sb.params.inattrs), len(g.insem)))
    out = sb.write()
    Sb.parse(out)                                       # must parse back
    return Envelope(glsl, out).write(), notes


# --------------------------------------------------------------------------------------------------------------------
# [3.7 Y-SDLGOLGE] the vertex shader

FETCH_CALL = 0xbe802100      # s_swappc_b64 s[0:1], s[0:1]: psbc's call of the fetch shader (psbc_vs_fetch.patch)
USAGE_FETCH, USAGE_VBTABLE, USAGE_IMM_CB, USAGE_TABLE = 0x12, 0x17, 0x02, 0x1c
VS_USER_SGPR = 12
# Piglet's VS user-SGPR layout, as the PacBrew default VS header lists it: fetch shader address s[0:1] (SUBPTR_FETCHSHADER),
# vertex buffer table s[2:3] (PTR_VERTEXBUFFERTABLE; last byte 0x10 as in the header), constant buffer V# s[8:11]
# (IMM_CONSTBUFFER api slot 0); USER_SGPR 12
VS_SLOTS = [(USAGE_FETCH, 0, 0, 0x00), (USAGE_VBTABLE, 0, 2, 0x10), (USAGE_IMM_CB, 0, 8, 0x00)]
VS_SOURCES = {(0, 'C'): ('mov', 8, 0)}
COMPONENTS = {'float1': 1, 'float2': 2, 'float3': 3, 'float4': 4}


def wrap_vs(sb_bytes, spec, glsl):
    """psbc vertex shader (compiled with the fetch-shader prolog) + spec -> (envelope bytes, notes).

    psbc's VS: [s_swappc_b64 s[0:1], s[0:1]] then the ACO code, which reads its attributes from the VGPRs the fetch shader
    filled (input semantics: vgpr, size) and its uniform buffer V# from psbc's descriptor table. Piglet passes the fetch
    shader address in s[0:1], the vertex buffer table in s[2:3] and the constant buffer V# in s[8:11] (USER_SGPR 12). So:
    the call stays first and untouched, every SGPR of the ACO code moves up by `shift` (default 12, a multiple of 4 clear of
    s[0:11]), the table load of the uniform buffer V# becomes two s_mov_b64 from s[8:11] (read-back checked), and the code
    may not read any other user SGPR of psbc's layout (refused). spec: stage 'vertex', descriptors 'cb', uniforms (one
    mat4), inputs (attributes in location order), outputs (varyings in location order, then gl_Position, gl_PointSize),
    tail: 'pacbrew' (default: the PacBrew VS layout [code][slot copy][fill][attribute mask, 0][1, 0xbeef], chunk offset at
    the mask) or 'minimal' ([code][fill][slot copy][1, 0xbeef], Y-PSBC's fragment layout)."""
    sb = Sb.parse(sb_bytes)
    g = sb.gnm
    notes = []
    if g.type != GNM_VS:
        raise ValueError('wrap_vs: not a vertex shader (Gnm type %d)' % g.type)
    unis = spec.get('uniforms', [])
    if spec.get('descriptors') != 'cb' or len(unis) != 1:
        raise ValueError('wrap_vs: descriptors must be cb with exactly one uniform')
    length, code = g.code_length, g.code
    if length < 8 or struct.unpack_from('<I', code, 0)[0] != FETCH_CALL:
        raise ValueError('wrap_vs: psbc code does not start with s_swappc_b64 s[0:1], s[0:1] (psbc without '
                         'ps4/probes/psbc/tools/psbc_vs_fetch.patch? its attributes would read as constants)')
    kinds = {}
    for s in g.slots:
        kinds.setdefault(s[0], []).append(s)
    if sorted(kinds) != sorted([USAGE_FETCH, USAGE_VBTABLE, USAGE_TABLE]) or any(len(v) != 1 for v in kinds.values()):
        raise ValueError('wrap_vs: unexpected psbc input usage slots %r' % (g.slots,))
    # psbc's slot names radv's prolog argument (s[2:3]) while the call it prepends uses s[0:1]; the Piglet layout below puts
    # the fetch shader address at s[0:1], where the call reads it. psbc's own registers are refused below if the ACO code
    # reads them, so the slot's old position does not matter.
    notes.append('psbc slots %r -> Piglet slots %r' % (g.slots, VS_SLOTS))
    table = kinds[USAGE_TABLE][0][2]
    rsrc2 = g.regs[3]
    old_user = (rsrc2 >> 1) & 0x1f
    if rsrc2 & ~0x3e:
        raise ValueError('wrap_vs: rsrc2 %08x enables scratch, LDS or streamout; not handled' % rsrc2)
    body, blen = code[4:length], length - 4
    insts = decode(body, blen)
    ends = [i for i in insts if i['kind'] == 'SOPP' and i['op'] == 1]
    if not ends:
        raise ValueError('wrap_vs: no s_endpgm in the code')
    last = ends[-1]
    if last['off'] + 4 < blen:
        rest = decode(body[last['off'] + 4:blen], blen - last['off'] - 4)
        if any(not (r['kind'] == 'SOPP' and r['op'] in (0, 31)) for r in rest):
            raise ValueError('wrap_vs: instructions after the last s_endpgm')
        notes.append('dropped %d bytes of padding after s_endpgm' % (blen - last['off'] - 4))
        blen = last['off'] + 4
        insts = decode(body, blen)
    # the ACO code may name psbc's user SGPRs only to reach the table: the pointer as the base of the V# load, and the
    # high half it forms (s_mov_b32 s[table+1], 0: psbc's address32_hi is 0). Anything else (fetch address, vertex buffer
    # table, base vertex, draw id, start instance) has no meaning after the move: refused.
    # (program order; a write makes the register a temporary, which the move keeps consistent; the VS has no branch)
    if any(i['kind'] == 'SOPP' and i['op'] in SOPP_BRANCH for i in insts):
        raise ValueError('wrap_vs: branches in the vertex shader are not handled')
    written = set()
    for ins in insts:
        is_table_load = ins['kind'] == 'SMRD' and ins['sbase'] == table
        hi_zero = ins['kind'] == 'SOP1' and ins['op'] == 3 and ins['sdst'] == table + 1 and ins['ssrc0'] == 0x80
        writes = []
        for role, v, w in ins['sg']:
            if v > SGPR_MAX:
                continue
            wr = (role == 'sdst' and (ins['kind'] in ('SMRD', 'SOP1', 'SOP2') or (ins['kind'] == 'SOPK' and
                                                                                 ins['op'] == 0))) or \
                role in ('vdst', 'vdst8', 'sdst7')
            if wr:
                writes += range(v, v + w)
                continue
            for r in range(v, v + w):
                if r < old_user and r not in written and not ((is_table_load and role == 'sbase') or hi_zero):
                    raise ValueError('wrap_vs: byte %d reads user SGPR s%d of psbc\'s layout (%s); not handled' % (
                        ins['off'] + 4, r, role))
        written.update(writes)
    shift = spec.get('shift', VS_USER_SGPR)
    if shift % 4 or shift < VS_USER_SGPR:
        raise ValueError('wrap_vs: shift %d must be a multiple of 4 and at least %d' % (shift, VS_USER_SGPR))
    new, nlen, n = rewrite_ps(body, blen, table, VS_SOURCES, old_user, VS_USER_SGPR, shift, prim=False)
    check_rewrite(body, blen, new, nlen, table, shift, VS_SOURCES, prim=False)
    notes += n
    notes.append('USER_SGPR %d -> %d; the fetch-shader call stays first; every SGPR of the ACO code moves up by %d; '
                 'read-back check OK' % (old_user, VS_USER_SGPR, shift))
    body = struct.pack('<I', FETCH_CALL) + new
    rsrc2 = (rsrc2 & ~(0x1f << 1)) | (VS_USER_SGPR << 1)
    rsrc1 = g.regs[2]
    used = max(VS_USER_SGPR, sgpr_used(decode(body[4:], len(body) - 4)))
    need = (used + 2 + 7) // 8 - 1
    field = (rsrc1 >> 6) & 0xf
    if need > field:
        notes.append('rsrc1 SGPRS field %d -> %d (%d SGPRs used + VCC)' % (field, need, used))
        rsrc1 = (rsrc1 & ~(0xf << 6)) | (need << 6)
    if need > 12:
        raise ValueError('wrap_vs: %d SGPRs is past the gfx7 limit' % used)
    # input semantics: psbc's (semantic i, vgpr, size 4 per attribute); size = the attribute's components, as the PacBrew
    # VS lists them (a vec2 attribute: 2)
    ins_spec = spec.get('inputs', [])
    if len(g.insem) != len(ins_spec):
        raise ValueError('wrap_vs: spec has %d attributes, psbc %d input semantics' % (len(ins_spec), len(g.insem)))
    insem = []
    for i, (s, a) in enumerate(zip(g.insem, ins_spec)):
        if s[0] != i:
            raise ValueError('wrap_vs: input semantic %r out of order' % (s,))
        insem.append((s[0], s[1], COMPONENTS[a['type']], s[3]))
    # export semantics: one per varying (semantic 15 + i -> parameter i); psbc also counts gl_PointSize, which is a
    # position export (pos1), not a parameter. Checked against the code's parameter exports.
    user = [o for o in spec.get('outputs', []) if not o['name'].startswith('gl_')]
    params = sorted({((i['w0'] >> 4) & 0x3f) - 32 for i in decode(body, len(body)) if i['kind'] == 'EXP' and
                     32 <= ((i['w0'] >> 4) & 0x3f) < 64})
    if params != list(range(len(user))):
        raise ValueError('wrap_vs: the code exports parameters %r, the spec has %d varyings' % (params, len(user)))
    expsem = [(15 + i, i) for i in range(len(user))]
    if [tuple(x) for x in g.expsem[:len(user)]] != expsem:
        raise ValueError('wrap_vs: psbc export semantics %r do not start with %r' % (g.expsem, expsem))
    slots = list(VS_SLOTS)
    slotb = b''.join(bytes(x) for x in slots)
    pre = 8 if spec.get('marker', True) else 0
    tail_kind = spec.get('tail', 'pacbrew')
    # [3.7 Y-SDLGOLGE2] every PacBrew blob (and every fragment program of ours) ends its slot copy exactly at the usage-chunk
    # base (chunkoff dwords before OrbShdr), preceded by the byte length of the extended usage info (flag 0x04): the chunk is
    # read backwards from there (usage_chunk_problems). Y-SDLGOLGE's 'pacbrew' VS tail put its zero fill between the slot copy
    # and the attribute mask, so read that way its slots were (0x17 @s2, 0x02 @s8, 0x00 @s0) and the length 0x12 (the fetch
    # slot's first byte, pointing into the code); on the console (T-61) that VS lost 512 px with PacBrew's fragment programs
    # while tail 'minimal' (slots at the base, length dword 0) was exact. Now the fill goes BEFORE the slot copy and is at
    # least one dword, so the length reads 0 (no extended usage words: tail 'minimal' passed with that). 'v0100' rebuilds the
    # faulty layout byte for byte, for the probe's pin case only (ps4/probes/sdlshaders, case VS0); never for SDL or the app.
    if tail_kind == 'pacbrew':
        mask = struct.pack('<II', (1 << len(ins_spec)) - 1, 0)
        fill = 4
        while (pre + len(body) + fill + len(slotb) + len(mask) + len(CHUNK_TAIL)) % 8:
            fill += 4
        mid, chunk = b'\0' * fill + slotb, mask + CHUNK_TAIL
    elif tail_kind == 'v0100':
        mask = struct.pack('<II', (1 << len(ins_spec)) - 1, 0)
        fill = 0
        while (pre + len(body) + len(slotb) + fill + len(mask) + len(CHUNK_TAIL)) % 8:
            fill += 4
        mid, chunk = slotb + b'\0' * fill, mask + CHUNK_TAIL
    elif tail_kind == 'minimal':
        fill = 4
        while (pre + len(body) + fill + len(slotb) + len(CHUNK_TAIL)) % 8:
            fill += 4
        mid, chunk = b'\0' * fill + slotb, CHUNK_TAIL
    else:
        raise ValueError('wrap_vs: tail must be pacbrew, minimal or v0100')
    region_dw = (pre + len(body) + len(mid) + len(chunk)) // 4
    if pre:
        lit = region_dw // 2 - 1
        body = struct.pack('<II', 0xbeeb03ff, lit) + body
        notes.append('prepended s_mov_b32 vcc_hi, %d (OrbShdr info at dword %d)' % (lit, region_dw))
    length = len(body)
    code = body + mid + chunk
    assert len(code) == region_dw * 4 and len(code) % 8 == 0
    decode(code, length)
    g.code, g.slots, g.insem, g.expsem = code, slots, insem, expsem
    g.regs[2], g.regs[3] = rsrc1, rsrc2
    hdr = 16 + STAGE_SZ[GNM_VS] + 4 * len(slots) + 4 * len(insem) + 2 * len(expsem)
    g.pad = b'\0' * ((-hdr) % 4)
    g.regs[0] = hdr - 16 + len(g.pad)
    g.hdrdw = g.regs[0] // 4
    g.shadersize = len(code) + 28
    g.info_word = (g.info_word & 0xff) | (length << 8)
    g.chunkoff = len(chunk) // 4
    g.tgm = spec.get('target_gpu_mode', 0)
    g.info_nslots = len(slots)
    g.info_flags = 0x0c                                 # as the PacBrew VS
    h = spec.get('hash')
    if h is None:
        h = 0xcbf29ce484222325
        for x in code:
            h = ((h ^ x) * 0x100000001b3) & 0xffffffffffffffff
    g.hash0, g.hash1 = h & 0xffffffff, (h >> 32) & 0xffffffff
    g.crc = g.computed_crc()
    sb.ahash0, sb.ahash1 = g.hash0, g.hash1
    sb.compiler = spec.get('compiler_type', 2)
    sb.comprev = spec.get('compiler_revision', 0xbeef)
    sb.params = build_params(spec)
    out = sb.write()
    probs = usage_chunk_problems(Sb.parse(out).gnm)
    if tail_kind != 'v0100' and probs:
        raise ValueError('wrap_vs: usage chunk not in PacBrew\'s layout: ' + '; '.join(probs))
    notes.append('usage chunk: %s' % ('; '.join(probs) if probs else 'slot copy at the chunk base, extended usage length '
                                      'in range (PacBrew\'s layout)'))
    return Envelope(glsl, out).write(), notes


def usage_chunk_problems(g):
    """[3.7 Y-SDLGOLGE2] read the usage chunk backwards, as every PacBrew blob lays it out: chunk base = chunkoff dwords
    before OrbShdr; the slot copy (nslots dwords) ends there and must equal the header's slots; with flag 0x04 (extended usage
    info) the dword before the slot copy is the byte length of those words, which must lie after the code (info length).
    Returns the problems ([] = PacBrew's layout)."""
    code, n = g.code, len(g.slots)
    base = len(code) - 4 * g.chunkoff
    p = []
    if base - 4 * n < g.code_length:
        return ['slot copy would overlap the code (chunk base %d, %d slots, code %d bytes)' % (base, n, g.code_length)]
    tail = [tuple(code[base - 4 * (n - k): base - 4 * (n - k) + 4]) for k in range(n)]
    if tail != [tuple(s) for s in g.slots]:
        p.append('slots read back from the chunk base %r != header slots %r' % (tail, [tuple(s) for s in g.slots]))
    if g.info_flags & 0x04:
        lp = base - 4 * n - 4
        ln = struct.unpack_from('<I', code, lp)[0] if lp >= 0 else None
        if ln is None or ln % 4 or lp - ln < g.code_length:
            p.append('extended usage length %r at byte %d reaches into the code (code %d bytes)' % (ln, lp, g.code_length))
    return p


def cmd_chunk(paths):
    bad = 0
    for p, b in each(paths):
        try:
            probs = usage_chunk_problems(Sb.parse(split(b)[1]).gnm)
        except (ValueError, struct.error) as ex:
            probs = [str(ex)]
        bad += bool(probs)
        print('%s: %s%s' % ('BAD ' if probs else 'OK  ', p, (': ' + '; '.join(probs)) if probs else ''))
    return 1 if bad else 0


# --------------------------------------------------------------------------------------------------------------------
# commands

def load_all(path):
    """[(label, bytes)]: a binary file is one entry; a C file gives one entry per byte array in it"""
    b = open(path, 'rb').read()
    if not (path.endswith('.c') or path.endswith('.h')):
        return [(path, b)]
    import re
    t = b.decode('latin-1')
    out = []
    for m in re.finditer(r'(\w+)\s*\[[^\]]*\]\s*=\s*\{([^}]*)\}', t):
        data = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', m.group(2)))
        if data:
            out.append(('%s:%s' % (path, m.group(1)), data))
    return out


def load_any(path):
    return load_all(path)[0][1]


def each(paths):
    for p in paths:
        for item in load_all(p):
            yield item


def split(b):
    if struct.unpack_from('<I', b, 0)[0] == ENV_MAGIC:
        e = Envelope.parse(b)
        return e, e.sb
    return None, b


def cmd_dump(paths):
    for p, b in each(paths):
        e, sbb = split(b)
        print('==', p)
        if e:
            print('envelope: version %d, unknown %d, GLSL %d bytes, binary %d bytes' % (e.version, e.unknown,
                                                                                         len(e.glsl), len(e.sb)))
        sb = Sb.parse(sbb)
        g = sb.gnm
        print('pssl: ver %d.%d rev %04x hash %08x %08x shader %d code %d srt %d compiler %d' % (
            sb.vermajor, sb.verminor, sb.comprev, sb.ahash0, sb.ahash1, sb.shtype, sb.codetype, sb.uses_srt,
            sb.compiler))
        print('gnm: ver %d.%d type %d hdrdw %d tgm %d shadersize %d slots %r' % (g.vermajor, g.verminor, g.type,
                                                                                 g.hdrdw, g.tgm, g.shadersize, g.slots))
        print('  regs', ' '.join('%08x' % r for r in g.regs))
        print('  in', g.insem, 'exp', g.expsem)
        print('  info ver %d word %08x (length %d) chunkoff %d nslots %d flags %02x hash %08x %08x crc %08x '
              '(computed %08x)' % (g.info_version, g.info_word, g.code_length, g.chunkoff, g.info_nslots, g.info_flags,
                                   g.hash0, g.hash1, g.crc, g.computed_crc()))
        try:
            for ins in decode(g.code, g.code_length):
                print('    %4d %-6s %s%s' % (ins['off'], ins['kind'], g.code[ins['off']:ins['off'] + ins['size']].hex(),
                                         ('  (' + ins['refuse'] + ')') if 'refuse' in ins else ''))
        except GcnError as ex:
            print('    (decode stopped: %s)' % ex)
        print('  after the code:', g.code[g.code_length:].hex())
        pr = sb.params
        for r in pr.buffers:
            print('  buffer', r)
        for r in pr.constants:
            print('  constant', r)
        for r in pr.variables:
            print('  variable', r)
        for r in pr.samplers:
            print('  sampler', r)
        for r in pr.inattrs:
            print('  in ', r)
        for r in pr.outattrs:
            print('  out', r)


def cmd_roundtrip(paths):
    bad = 0
    for p, b in each(paths):
        e, sbb = split(b)
        sb2 = Sb.parse(sbb).write()
        b2 = Envelope(e.glsl, sb2, e.version, e.unknown).write() if e else sb2
        ok = b2 == b
        bad += not ok
        print('%s: %s (%d bytes)' % ('OK  ' if ok else 'DIFF', p, len(b)))
    return 1 if bad else 0


def cmd_crc(paths):
    bad = 0
    for p, b in each(paths):
        _, sbb = split(b)
        g = Sb.parse(sbb).gnm
        c = g.computed_crc()
        bad += c != g.crc
        print('%s: %s stored %08x computed %08x' % ('OK  ' if c == g.crc else 'DIFF', p, g.crc, c))
    return 1 if bad else 0


def cmd_verify(paths):
    check_crc = '--no-crc' not in paths       # --no-crc: Sony-compiled blobs (their CRC is not psbc's algorithm: Y-PSBC 4.3)
    paths = [p for p in paths if p != '--no-crc']
    bad = 0
    for p, b in each(paths):
        why = []
        try:
            e, sbb = split(b)
            sb = Sb.parse(sbb)
            b2 = sb.write()
            if (Envelope(e.glsl, b2, e.version, e.unknown).write() if e else b2) != b:
                why.append('roundtrip differs')
            g = sb.gnm
            if check_crc and g.computed_crc() != g.crc:
                why.append('crc %08x, computed %08x' % (g.crc, g.computed_crc()))
            ins = decode(g.code, g.code_length)
            ref = [i for i in ins if 'refuse' in i]
            if ref and sb.shtype == 1:      # fragment: nothing the rewrite refuses may be in it
                why.append('%s at byte %d' % (ref[0]['refuse'], ref[0]['off']))
            n = len(ins)
        except (ValueError, GcnError, struct.error) as ex:
            why.append(str(ex))
            n = 0
        bad += bool(why)
        print('%s: %s (%d bytes, %d instructions)%s' % ('DIFF' if why else 'OK  ', p, len(b), n,
                                                         (': ' + '; '.join(why)) if why else ''))
    return 1 if bad else 0


def c_array(sym, data, by='ps4/probes/psbc/tools/psbc_wrap.py (3.7 Y-PSBC)'):
    lines = ['// generated by %s; do not edit' % by,
             'static const unsigned char %s[%d] = {' % (sym, len(data))]
    for i in range(0, len(data), 16):
        lines.append('    ' + ' '.join('0x%02x,' % x for x in data[i:i + 16]))
    lines.append('};')
    return '\n'.join(lines) + '\n'


def cmd_wrap(args):
    a = dict(zip(args[::2], args[1::2]))
    spec = json.load(open(a['--spec']))
    env, notes = wrap(open(a['--sb'], 'rb').read(), spec, open(a['--glsl'], 'rb').read())
    open(a['--out'], 'wb').write(env)
    if '--c' in a:
        open(a['--c'], 'w').write(c_array(a['--sym'], env))
    for n in notes:
        print('wrap:', n)
    print('wrap: %s %d bytes' % (a['--out'], len(env)))
    return 0


def _sop1(op, dst, src):
    return struct.pack('<I', (0x17d << 23) | (dst << 16) | (op << 8) | src)


def _smrd(op, dst, base, off, imm=1):
    return struct.pack('<I', (0x18 << 27) | (op << 22) | (dst << 15) | ((base // 2) << 9) | (imm << 8) | off)


def _sopp(op, simm=0):
    return struct.pack('<I', (0x17f << 23) | (op << 16) | (simm & 0xffff))


def _mimg(op, vdata, vaddr, srsrc, ssamp):
    return struct.pack('<II', (0x3c << 26) | (op << 18) | (0xf << 8), vaddr | (vdata << 8) | ((srsrc // 4) << 16) |
                       ((ssamp // 4) << 21))


def selftest():
    # envelope round trip and error paths
    e = Envelope(b'void main(){}', b'\x01\x02\x03')
    b = e.write()
    assert Envelope.parse(b).write() == b
    for bad in (b[:10], b[:-1], b'\0' * 4 + b[4:]):
        try:
            Envelope.parse(bad)
            raise AssertionError('accepted a bad envelope')
        except ValueError:
            pass
    # param tables: write -> parse -> write is stable, strings shared, offsets self-relative
    spec = {'inputs': [{'name': 'v_color', 'type': 'float4'}, {'name': 'v_texCoord', 'type': 'float2'}],
            'outputs': [{'name': 'gl_FragColor', 'type': 'float4'}], 'textures': [{'name': 'u_texture', 'resource': 0}]}
    p = build_params(spec)
    pb = p.write()
    q = Params.parse(pb)
    assert q.write() == pb
    assert q.inattrs[0][7] == 'v_color' and q.inattrs[0][8] == 'V_COLOR' and q.outattrs[0][8] == '(no_name)'
    assert q.buffers[0][8] == 'u_texture'
    assert pb.count(b'(no_name)') == 1
    assert crc32_sb(b'', 0xffffffff) == 0xffffffff
    # [3.7 Y-SDLGOLGE] the vertex shader's tables: the PacBrew default VS's __GLOBAL_CB__, u_projection[0..3], u_projection
    vspec = {'uniforms': [{'name': 'u_projection', 'type': 'float4x4'}],
             'inputs': [{'name': 'a_position', 'type': 'float2'}, {'name': 'a_color', 'type': 'float4'}],
             'outputs': [{'name': 'v_color', 'type': 'float4'}, {'name': 'gl_Position', 'type': 'float4'},
                         {'name': 'gl_PointSize', 'type': 'float1'}]}
    vb = build_params(vspec).write()
    vq = Params.parse(vb)
    assert vq.write() == vb
    assert vq.buffers == [[0, 64, 22, 4, 106, 0, 1, 0, '__GLOBAL_CB__']]
    assert [c[10] for c in vq.constants] == ['u_projection[%d]' % k for k in range(4)] and vq.constants[3][0] == 48
    assert vq.variables[0][10] == 'u_projection' and vq.variables[0][5] == 64
    assert [o[1] for o in vq.outattrs] == [SEM_USERDEFINED, SEM_SPOSITION, SEM_SPOINTSIZE]

    # decoder: one instruction of every encoding, sizes and the SGPR fields it reports
    prog = b''.join([
        _sop1(4, 0, 4),                                                     # s_mov_b64 s[0:1], s[4:5]
        struct.pack('<II', (0xb << 28) | (0x15 << 23) | 0x0801, 7),         # s_setreg_imm32_b32 (literal)
        struct.pack('<I', (0xb << 28) | (0x12 << 23) | (9 << 16) | 0x0801),  # s_getreg_b32 s9
        struct.pack('<I', (0x17e << 23) | (5 << 16) | (3 << 8) | 2),       # s_cmp s2, s3
        struct.pack('<I', (2 << 30) | (0xf << 23) | (10 << 16) | (6 << 8) | 126),  # s_and_b64 s[10:11], exec, s[6:7]
        _smrd(2, 12, 6, 4),                                                 # s_load_dwordx4 s[12:15], s[6:7], 4
        struct.pack('<I', (0x3f << 25) | (13 << 17) | (2 << 9) | 257),     # v_readfirstlane_b32 s13, v1
        struct.pack('<II', (0x20 << 25) | (1 << 17) | (2 << 9) | 3, 0x3f800000),   # v_madmk_f32 (literal)
        struct.pack('<I', (1 << 25) | (14 << 17) | (15 << 9) | 258),       # v_readlane_b32 s14, v2, s15
        struct.pack('<I', (0x3e << 25) | (0x1 << 17) | (2 << 9) | 16),     # v_cmp_* vcc, s16, v2
        struct.pack('<II', (0x34 << 26) | (0x125 << 17) | (18 << 8) | 4, 257 | (258 << 9)),   # v_add_i32 v4, s[18:19]
        struct.pack('<II', (0x34 << 26) | (0x100 << 17) | 5, 257 | (258 << 9) | (20 << 18)),  # v_cndmask v5, .., s[20:21]
        struct.pack('<II', (0x34 << 26) | (0x01 << 17) | 22, 257 | (17 << 9)),               # v_cmp (VOP3) s[22:23]
        struct.pack('<I', (0x32 << 26) | (6 << 18) | 1),                   # v_interp_p1_f32
        _mimg(0, 1, 2, 24, 32),                                             # image_load v1, v2, s[24:31]
        struct.pack('<II', (0x38 << 26) | (0xc << 18), 3 | (4 << 8) | ((36 // 4) << 16) | (40 << 24)),   # buffer_load
        struct.pack('<II', (0x36 << 26) | (0xd << 18), 0),                 # ds_*
        struct.pack('<II', (0x3e << 26) | 0x80f, 0),                       # exp
        _sopp(1)])                                                          # s_endpgm
    ins = decode(prog, len(prog))
    assert [i['kind'] for i in ins] == ['SOP1', 'SOPK', 'SOPK', 'SOPC', 'SOP2', 'SMRD', 'VOP1', 'VOP2', 'VOP2', 'VOPC',
                                        'VOP3', 'VOP3', 'VOP3', 'VINTRP', 'MIMG', 'MUBUF', 'DS', 'EXP', 'SOPP'], ins
    assert [i['size'] for i in ins] == [4, 8, 4, 4, 4, 4, 4, 8, 4, 4, 8, 8, 8, 4, 8, 8, 8, 8, 4]
    sg = [(r, v) for i in ins for r, v, w in i['sg'] if v <= SGPR_MAX]
    # (an unused VOP3 src2 field reads s0 and moves with the rest: the hardware ignores it, the check compares it)
    want = [('sdst', 0), ('ssrc0', 4), ('sdst', 9), ('ssrc0', 2), ('ssrc1', 3), ('sdst', 10), ('ssrc1', 6), ('sdst', 12),
            ('sbase', 6), ('vdst', 13), ('src0', 3), ('vdst', 14), ('vsrc1', 15), ('src0', 16), ('src2', 0), ('sdst7', 18),
            ('src2', 20), ('src1', 17), ('src2', 0), ('vdst8', 22), ('srsrc', 24), ('ssamp', 32), ('srsrc', 36),
            ('soffset', 40)]
    assert sorted(sg) == sorted(want), (sorted(sg), sorted(want))
    # moving every SGPR field and reading it back
    for i in ins:
        for r, v, w in i['sg']:
            if v <= SGPR_MAX:
                _put(i, r, v + 20)
    moved = b''.join(encode(i, prog) for i in ins)
    ins2 = decode(moved, len(moved))
    sg2 = [(r, v) for i in ins2 for r, v, w in i['sg'] if v <= SGPR_MAX]
    assert sorted(sg2) == sorted((r, v + 20) for r, v in want), sorted(sg2)
    for bad in (_sop1(0x1f, 0, 0), _sop1(0x20, 0, 0), _sopp(0x17),
                struct.pack('<I', (0xb << 28) | (0x11 << 23)), struct.pack('<I', (2 << 30) | (0x2b << 23))):
        try:
            rewrite_ps(_smrd(3, 8, 0, 0) + bad + _sopp(1), 12, 0, {(0, 'T'): ('mov', 4, 0)}, 1, 16, 20)
            raise AssertionError('rewrote a refused opcode %s' % bad.hex())
        except GcnError:
            pass

    # the rewrite: two textures, a forward and a backward branch, binding 0 copied, binding 1 loaded from extended data
    slots, src, ext_dw = piglet_layout(2)
    body = [
        _sop1(4, 3, 126),                    # 0  s_mov_b64 s[3:4], exec
        _sopp(8, 6),                         # 4  s_cbranch_execz -> byte 32 (L)
        _smrd(3, 8, 0, 0),                   # 8  table T#0 -> 4 x s_mov_b64 from s[4:11]
        _smrd(2, 16, 0, 8),                  # 12 table S#0 -> 2 x s_mov_b64 from s[12:15]
        _smrd(3, 20, 0, 16),                 # 16 table T#1 -> s_load_dwordx8 from s[2:3] dword 0
        _smrd(2, 28, 0, 24),                 # 20 table S#1 -> s_load_dwordx4 from s[2:3] dword 8
        _mimg(0x20, 1, 2, 8, 16),            # 24 image_sample with s[8:15], s[16:19]
        struct.pack('<I', (0x3f << 25) | (5 << 17) | (2 << 9) | 257),   # 32 L: v_readfirstlane_b32 s5, v1
        _sopp(2, (0 - 40) // 4 & 0xffff),    # 36 s_branch -> byte 0
        _sopp(1)]                            # 40 s_endpgm
    prog = b''.join(body)
    new, n, notes = rewrite_ps(prog, len(prog), 0, src, 1, 16, 20)
    assert check_rewrite(prog, len(prog), new, n, 0, 20, src) == 2
    k = decode(new, n)
    kinds = [(i['kind'], i.get('op')) for i in k]
    assert kinds == [('SOP1', 3), ('SOP1', 4), ('SOPP', 8)] + [('SOP1', 4)] * 6 + [('SMRD', 3), ('SMRD', 2), ('MIMG', 0x20),
                                                                                  ('VOP1', 2), ('SOPP', 2), ('SOPP', 1)], kinds
    assert k[0]['sdst'] == 21 and k[0]['ssrc0'] == 16                  # prim mask s16 -> s(1 + 20)
    assert k[1]['sdst'] == 23 and k[1]['ssrc0'] == 126                 # s[3:4] moved, exec not
    assert branch_target(k[2]) == k[12]['off']                          # execz lands on the moved L
    assert [(i['sdst'], i['ssrc0']) for i in k[3:9]] == [(28, 4), (30, 6), (32, 8), (34, 10), (36, 12), (38, 14)]
    assert (k[9]['sdst'], k[9]['sbase'], k[9]['offset']) == (40, 2, 0)   # T#1 from extended data dword 0
    assert (k[10]['sdst'], k[10]['sbase'], k[10]['offset']) == (48, 2, 8)  # S#1 at dword 8 (s24 - 16)
    assert k[11]['srsrc'] == 28 and k[11]['ssamp'] == 36
    assert k[12]['sg'][1][1] == 25                                      # readfirstlane's SGPR destination moved
    assert branch_target(k[13]) == k[1]['off']                          # the backward branch lands on the moved start
    # the read-back check catches a wrong register, a wrong branch and a wrong descriptor source
    for at, patch in ((k[11]['off'] + 4, None), (k[13]['off'], None), (k[9]['off'], None)):
        bad = bytearray(new)
        if at == k[11]['off'] + 4:
            bad[at + 2] ^= 0x01                                         # srsrc s28 -> s32
        elif at == k[13]['off']:
            bad[at] ^= 0x01                                             # branch offset by one dword
        else:
            bad[at] ^= 0x01                                             # extended-data dword 0 -> 1
        try:
            check_rewrite(prog, len(prog), bytes(bad), n, 0, 20, src)
            raise AssertionError('check_rewrite missed a patch at %d' % at)
        except GcnError:
            pass
    for args in ((1, 16, 18), (1, 16, 12)):                             # not a multiple of 4 / does not clear s16
        try:
            rewrite_ps(prog, len(prog), 0, src, *args)
            raise AssertionError('accepted shift %r' % (args,))
        except GcnError:
            pass
    for badload in (_smrd(3, 8, 0, 32), _smrd(2, 8, 0, 0), _smrd(10, 8, 0, 0)):   # binding 2 / x4 at the T# / buffer load
        try:
            rewrite_ps(badload + _sopp(1), 8, 0, src, 1, 16, 20)
            raise AssertionError('accepted table access %s' % badload.hex())
        except GcnError:
            pass
    try:                                                                # a branch into the middle of an instruction
        rewrite_ps(_sopp(2, 0) + struct.pack('<II', 0xbe8003ff, 0) + _sopp(1), 16, 0, src, 1, 16, 20)
        raise AssertionError('accepted a branch into an instruction')
    except GcnError:
        pass

    # Piglet's layout and the extended usage words, against the PacBrew blobs' own header fields (rgb 1, nv12 2, yuv 3)
    assert piglet_layout(1)[0] == [(0, 0, 4, 3), (1, 0, 12, 0)]
    assert piglet_layout(2)[0] == [(27, 1, 2, 0), (0, 0, 4, 3), (1, 0, 12, 0), (0, 1, 16, 3), (1, 1, 24, 0)]
    assert piglet_layout(3)[0] == [(27, 1, 2, 0), (0, 0, 4, 3), (1, 0, 12, 0), (0, 1, 16, 3), (0, 2, 24, 3),
                                   (1, 1, 32, 0), (1, 2, 36, 0)]
    assert piglet_layout(3)[2] == 24 and piglet_layout(2)[2] == 12
    assert ext_usage_info(1, 0).hex() == '5141000004000000'
    assert ext_usage_info(2, 12).hex() == '4a08000c00514100514100000c000000'
    assert ext_usage_info(3, 24).hex() == '4a080018005141005151414100000000' + '10000000'

    # [3.7 Y-SDLGOLGE2] the usage chunk read backwards: the PacBrew VS layout, the fixed 'pacbrew' VS tail, tail 'minimal'
    # pass; Y-SDLGOLGE's VS tail (fill between the slot copy and the attribute mask, console T-61: 512 px lost) is caught
    class _G:
        def __init__(self, code, code_length, slots, chunkoff, flags):
            self.code, self.code_length, self.slots, self.chunkoff, self.info_flags = code, code_length, slots, chunkoff, flags
    cl = 16
    code0 = b'\xaa' * cl
    sl = [(0x12, 0, 0, 0), (0x17, 0, 2, 0x10), (0x02, 0, 8, 0)]
    slb = b''.join(bytes(x) for x in sl)
    mask = struct.pack('<II', 7, 0)
    ext = bytes(range(1, 21))
    good = [(code0 + ext + struct.pack('<I', 20) + slb + mask + CHUNK_TAIL, 4),     # PacBrew VS
            (code0 + b'\0' * 4 + slb + mask + CHUNK_TAIL, 4),                      # ours, fixed 'pacbrew'
            (code0 + b'\0' * 4 + slb + CHUNK_TAIL, 2)]                             # ours, 'minimal'
    for c, co in good:
        assert usage_chunk_problems(_G(c, cl, sl, co, 0x0c)) == [], c.hex()
    old = code0 + slb + b'\0' * 4 + mask + CHUNK_TAIL                              # Y-SDLGOLGE 01.00 'pacbrew'
    pr = usage_chunk_problems(_G(old, cl, sl, 4, 0x0c))
    assert len(pr) == 2 and 'header slots' in pr[0] and 'into the code' in pr[1], pr
    assert usage_chunk_problems(_G(code0 + slb + CHUNK_TAIL, cl, sl, 2, 0x0c))       # no length dword: reaches the code
    print('selftest: OK (envelope, param tables, decoder of every gfx7 encoding, SGPR moves, branch relocation, '
          'descriptor copies and extended-data loads, read-back check, refusals, Piglet layout, extended usage words, '
          'usage chunk layout)')
    return 0


def main(argv):
    if len(argv) < 2:
        print(__doc__ or 'usage: see the header comment')
        return 2
    c, rest = argv[1], argv[2:]
    if c == 'dump':
        cmd_dump(rest)
        return 0
    if c == 'roundtrip':
        return cmd_roundtrip(rest)
    if c == 'crc':
        return cmd_crc(rest)
    if c == 'verify':
        return cmd_verify(rest)
    if c == 'chunk':
        return cmd_chunk(rest)
    if c == 'wrap':
        return cmd_wrap(rest)
    if c == 'selftest':
        return selftest()
    print('unknown command', c)
    return 2


if __name__ == '__main__':
    sys.exit(main(sys.argv))
