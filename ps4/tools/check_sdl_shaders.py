#!/usr/bin/env python3
# check_sdl_shaders.py <pristine-SDL-source> <binary>... [--allow-pacbrew]: 3.7 Y-SDLGOLGE (docs/v37/Y-SDLGOLGE.md).
#
# Proves which PS4 shader binaries a built file carries (libSDL2.a, the app ELF, a probe ELF):
#   * none of PacBrew's 10 precompiled blobs (read from the PRISTINE source, src/video/ps4/shaders/*.c): neither the whole
#     envelope, nor its PSSL binary, nor its GCN code region (the part that came out of the compiler) may appear anywhere in
#     the file. One hit = FAIL;
#   * each of our 10 programs (ps4/sdl_shaders/gen/ps4_shader_*.c) appears in it as a whole envelope.
# --allow-pacbrew: the comparison probe (ps4/probes/sdlshaders) carries PacBrew's blobs ON PURPOSE as its reference; then
# only our 10 are required and the PacBrew hits are listed, not failed. Never for libSDL2.a or the app.
import glob
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
GEN = os.path.join(HERE, '..', 'sdl_shaders', 'gen')
sys.path.insert(0, os.path.join(HERE, '..', 'probes', 'psbc', 'tools'))
import psbc_wrap  # noqa: E402


def arrays(path):
    t = open(path, encoding='latin-1').read()
    m = re.search(r'const char (PS4_SHADER_\w+)\[(\d+)\]\s*=\s*\{(.*?)\};', t, re.S)
    if not m:
        sys.exit('check_sdl_shaders: no shader array in %s' % path)
    b = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', m.group(3)))
    if len(b) != int(m.group(2)):
        sys.exit('check_sdl_shaders: %s: %d bytes, declared %s' % (path, len(b), m.group(2)))
    return m.group(1), b


def parts(env):
    """(whole envelope, PSSL binary, GCN code region) of an envelope"""
    e = psbc_wrap.Envelope.parse(env)
    sb = psbc_wrap.Sb.parse(e.sb)
    return env, e.sb, sb.gnm.code


def main(argv):
    allow = '--allow-pacbrew' in argv
    argv = [a for a in argv if a != '--allow-pacbrew']
    if len(argv) < 3:
        sys.exit('usage: check_sdl_shaders.py <pristine-SDL-source> <binary>... [--allow-pacbrew]')
    pac = {}
    for p in sorted(glob.glob(os.path.join(argv[1], 'src', 'video', 'ps4', 'shaders', 'ps4_shader_*.c'))):
        s, b = arrays(p)
        if 'Y-SDLGOLGE' in open(p, encoding='latin-1').read():
            sys.exit('check_sdl_shaders: %s is ours: give the PRISTINE PacBrew source' % p)
        pac[s] = parts(b)
    ours = {}
    for p in sorted(glob.glob(os.path.join(GEN, 'ps4_shader_*.c'))):
        s, b = arrays(p)
        ours[s] = b
    if len(pac) != 10 or sorted(pac) != sorted(ours):
        sys.exit('check_sdl_shaders: FAIL: PacBrew has %s, ours %s' % (sorted(pac), sorted(ours)))
    bad = 0
    for f in argv[2:]:
        data = open(f, 'rb').read()
        hits = []
        for s, (env, sb, code) in sorted(pac.items()):
            for what, x in (('envelope', env), ('PSSL binary', sb), ('GCN code', code)):
                if x in data:
                    hits.append('%s %s' % (s, what))
                    break
        missing = [s for s, b in sorted(ours.items()) if data.count(b) < 1]
        if missing or (hits and not allow):
            bad += 1
        print('check_sdl_shaders: %s: %s: PacBrew blobs %s; ours %s' % (
            'FAIL' if (missing or (hits and not allow)) else 'OK', os.path.basename(f),
            ('found (' + ', '.join(hits) + ')' + (' [allowed: comparison probe]' if allow else '')) if hits else 'none',
            ('MISSING ' + ', '.join(missing)) if missing else 'all %d present' % len(ours)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
