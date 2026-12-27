#!/usr/bin/env python3
# gen_shaders.py -- 3.7 Y-PS4GPU (docs/v37/Y-PS4GPU.md): the PS4 GPU variants of the app's display-filter passes, made from
# the app's OWN shader bodies (one source of truth, no forked copy):
#
#   app20/present/filter_chain.cpp  kXbrzCommon, kFsPre, kFsDecide, kFsScale, kFsCrt, kFsPresent   (raw strings, parsed)
#   app20/present/hqx.cpp           kGlslCommon, kGlslPre, kGlslScale                               (raw strings, parsed)
#   app20/present/xbrz.cpp          xbrz_glsl_weights(k)  (run on the host through tools/xbrzw_dump.cpp)
#
# Each PS4 program is put together in the order FilterChain::program() uses, then a fixed list of textual rules turns the
# desktop interface (GL 3.3 / ES 3.0: sampler2DArray + layer uniform, gl_FragCoord, int uniforms) into the PS4 one (Vulkan
# GLSL 450 for glslc -> opengnm-psbc; GLES 2 runtime: one 2D texture per screen, NO uniforms -- per-draw values come in
# through the vertex attributes of PacBrew's default vertex shader):
#
#   R1 uniform sampler2DArray X;          -> layout(set = 0, binding = n) uniform sampler2D X;   (n = 0, 1, .. in order)
#   R2 uniform int uLayer;                -> (removed: the screen is the bound texture)
#   R3 texelFetch(T, ivec3(A, L), 0)      -> texelFetch(T, A, 0)          (L = uLayer or 0)
#      texelFetch(T, ivec3(X, Y, L), 0)   -> texelFetch(T, ivec2(X, Y), 0)
#   R4 texture(T, vec3(UV, float(uLayer))) -> texture(T, UV)
#   R5 gl_FragCoord                       -> PS4_FRAGCOORD = vec4(v_texCoord, 0.5, 1.0): the quad's texture coordinates are
#                                            the target's pixel coordinates (gl_FragCoord's own convention: centres at +0.5)
#   R6 uniform ivec4 uDst;                -> #define uDst ivec4(int(v_color.x), 0, int(v_color.z), int(v_color.w))
#      uniform int uFbH;                  -> #define uFbH int(v_color.y)
#                                            v_color = (rect x, framebuffer height - rect y, rect w, rect h): the shader only
#                                            uses uFbH - uDst.y, so (uFbH, uDst.y) -> (fb_h - y, 0) is the same number
#   R7 out vec4 X;                        -> layout(location = 0) out vec4 X;
#   R8 (crt only) float y0 = floor(s.y - 0.5);  -> the same number from integers (Y-PS4GPU2, console run T-59): at every odd
#                                            integer scale (3x: 768x576) s.y - 0.5 is exactly an integer on the middle TV row
#                                            of each DS row, and GCN computes p / scale as p * rcp(scale) with a reciprocal
#                                            1 ulp low, so floor() took the row above: 28478 pixels off by up to 78 on the
#                                            console (docs/v37/Y-PS4GPU2.md §2). s.y - 0.5 = ((2k + 1) * 192 - h) / (2h) with
#                                            k = int(p.y) (p.y = k + 0.5) and h = uDst.w, so its floor is an integer division
#                                            (numerator made positive by + 2h). Every other line of the body is unchanged;
#                                            at a non-tie the integer and the float floor agree (the gap to an integer is at
#                                            least 1 / (2h), far above float error), so only the ties change, to the exact
#                                            value the CPU reference (and an IEEE divide) gives.
#
# After the rules every program is checked: no sampler2DArray, uLayer, gl_FragCoord, uniform, ivec3 texel coordinate or
# version line may remain, and every rule must have matched somewhere in the set (a stale rule fails). So a change to the
# desktop bodies either goes through the same rules or stops this script; nothing is silently forked.
#
# Outputs (ps4/probes/gpufilter/gen/, checked in; the PS4 build needs no tool):
#   <name>.frag          the Vulkan GLSL 450 text glslc compiles
#   <name>.json          the interface for psbc_wrap.py (inputs, textures, descriptors)
#   gpuf_<name>.h        the Piglet envelope as a C array (glslc -> opengnm-psbc -4 -> psbc_wrap.py wrap)
#   gpuf_shaders.h       the program table (name, envelope, size, texture names) and the GLSL 4.10 host twins (desk check)
#   SHA256SUMS           of every generated file
#
# Usage (python3 -I): gen_shaders.py [--repo R] [--work W] [--psbc TOOL] [--glslc GLSLC] [--compose-only] [--check]
#   --repo defaults to the repository holding this file, --work to a fresh temporary folder removed at the end
#   ([3.7 Y-PS4GPU2 GPF-5]: ps4/tools/host_tests.sh and build_app.sh run `--compose-only --check` with no other argument)
#   --compose-only  write only the .frag/.json (no glslc/psbc), e.g. to look at the GLSL
#   --check         build everything into W and compare with the checked-in gen/ (exit 1 on any difference); writes nothing
#                   into gen/. With --compose-only: compares only the .frag/.json -- the quick guard that the checked-in
#                   PS4 programs still come from the app's current shader bodies (no glslc / psbc needed)
#                   into the repo. Run twice in a row, the outputs are byte-identical (no time stamps, no paths).
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', '..', 'psbc', 'tools'))
import psbc_wrap  # noqa: E402

SCALES_XBRZ = (2, 3, 4)
R8_FROM = '  float y0 = floor(s.y - 0.5);\n'
R8_TO = ('  float y0 = float(((2 * int(p.y) + 1) * 192 + uDst.w) / (2 * uDst.w) - 1);   '
         '// [PS4 R8] floor(s.y - 0.5) from integers (exact at the 3x ties)\n')
SCALES_HQX = (2, 3, 4)


def raw_strings(path):
    t = open(path, encoding='utf-8').read()
    out = {}
    for m in re.finditer(r'const char\* const (k\w+) =\s*R"\((.*?)\)";', t, re.S):
        out[m.group(1)] = m.group(2)
    return out


def xbrz_weights(repo, work):
    exe = os.path.join(work, 'xbrzw_dump')
    src = os.path.join(HERE, 'xbrzw_dump.cpp')
    cxx = os.environ.get('CXX', 'c++')
    subprocess.run([cxx, '-std=c++20', '-O1', '-I', os.path.join(repo, 'app20'), src,
                    os.path.join(repo, 'app20', 'present', 'xbrz.cpp'), '-o', exe], check=True)
    text = subprocess.run([exe], check=True, capture_output=True, text=True).stdout
    out = {}
    for blk in text.split('@@ ')[1:]:
        k, body = blk.split('\n', 1)
        out[int(k)] = body
    return out


def programs(repo, work):
    fc = raw_strings(os.path.join(repo, 'app20', 'present', 'filter_chain.cpp'))
    hq = raw_strings(os.path.join(repo, 'app20', 'present', 'hqx.cpp'))
    w = xbrz_weights(repo, work)
    need = ['kXbrzCommon', 'kFsPre', 'kFsDecide', 'kFsScale', 'kFsCrt', 'kFsPresent']
    for n in need:
        if n not in fc:
            raise SystemExit('gen_shaders: %s not found in filter_chain.cpp' % n)
    for n in ('kGlslCommon', 'kGlslPre', 'kGlslScale'):
        if n not in hq:
            raise SystemExit('gen_shaders: %s not found in hqx.cpp' % n)
    # the part order of FilterChain::program() (filter_chain.cpp)
    p = [('xbrz_pre', [fc['kXbrzCommon'], fc['kFsPre']]),
         ('xbrz_decide', [fc['kXbrzCommon'], fc['kFsDecide']])]
    for k in SCALES_XBRZ:
        p.append(('xbrz_scale%d' % k, ['#define XBRZ_SCALE %d\n' % k, fc['kXbrzCommon'], w[k], fc['kFsScale']]))
    p.append(('hqx_pre', [hq['kGlslCommon'], hq['kGlslPre']]))
    for k in SCALES_HQX:
        p.append(('hqx_scale%d' % k, ['#define HQX_SCALE %d\n' % k, hq['kGlslCommon'], hq['kGlslScale']]))
    p.append(('crt', [fc['kFsCrt']]))
    p.append(('present', [fc['kFsPresent']]))
    return [(n, ''.join(parts)) for n, parts in p]


def split_args(s):
    """Top-level comma split of the text between a call's parentheses."""
    out, depth, cur = [], 0, ''
    for ch in s:
        if ch == '(':
            depth += 1
        elif ch == ')':
            depth -= 1
        if ch == ',' and depth == 0:
            out.append(cur.strip())
            cur = ''
        else:
            cur += ch
    out.append(cur.strip())
    return out


def call_end(t, i):
    """t[i] == '(': index of the matching ')'."""
    depth = 0
    for j in range(i, len(t)):
        if t[j] == '(':
            depth += 1
        elif t[j] == ')':
            depth -= 1
            if depth == 0:
                return j
    raise ValueError('unbalanced parentheses')


def rewrite_calls(t, fname, fn):
    """Replace every fname(...) call by fn(list of args) (None = keep)."""
    out, i, n = '', 0, 0
    pat = re.compile(r'\b%s\(' % fname)
    while True:
        m = pat.search(t, i)
        if not m:
            return out + t[i:], n
        a = m.end() - 1
        e = call_end(t, a)
        new = fn(split_args(t[a + 1:e]))
        if new is None:
            out += t[i:e + 1]
        else:
            out += t[i:m.start()] + new
            n += 1
        i = e + 1


def to_ps4(name, src, hits):
    t = src
    # R1: textures, bindings in order of declaration
    texs = []

    def r1(m):
        texs.append(m.group(1))
        return 'layout(set = 0, binding = %d) uniform sampler2D %s;' % (len(texs) - 1, m.group(1))
    t, n = re.subn(r'uniform sampler2DArray (\w+);', r1, t)
    hits['R1'] += n
    # R2
    t, n = re.subn(r'uniform int uLayer;\n', '', t)
    hits['R2'] += n

    # R3
    def r3(args):
        if len(args) != 3 or args[2] != '0' or not args[1].startswith('ivec3('):
            return None
        inner = args[1]
        a = split_args(inner[len('ivec3('):-1])
        if a[-1] not in ('uLayer', '0'):
            raise SystemExit('gen_shaders: %s: texelFetch layer %r' % (name, a[-1]))
        if len(a) == 2:
            coord = a[0]
        elif len(a) == 3:
            coord = 'ivec2(%s, %s)' % (a[0], a[1])
        else:
            raise SystemExit('gen_shaders: %s: texelFetch coordinate %r' % (name, inner))
        return 'texelFetch(%s, %s, 0)' % (args[0], coord)
    t, n = rewrite_calls(t, 'texelFetch', r3)
    hits['R3'] += n

    # R4
    def r4(args):
        if len(args) != 2 or not args[1].startswith('vec3('):
            return None
        a = split_args(args[1][len('vec3('):-1])
        if len(a) != 2 or a[1] != 'float(uLayer)':
            raise SystemExit('gen_shaders: %s: texture() layer %r' % (name, args[1]))
        return 'texture(%s, %s)' % (args[0], a[0])
    t, n = rewrite_calls(t, 'texture', r4)
    hits['R4'] += n
    # R5
    t, n = re.subn(r'\bgl_FragCoord\b', 'PS4_FRAGCOORD', t)
    hits['R5'] += n
    # R6
    t, n1 = re.subn(r'uniform ivec4 uDst;[^\n]*\n',
                    '#define uDst ivec4(int(v_color.x), 0, int(v_color.z), int(v_color.w))\n', t)
    t, n2 = re.subn(r'uniform int uFbH;\n', '#define uFbH int(v_color.y)\n', t)
    hits['R6'] += n1 + n2
    # R7
    t, n = re.subn(r'^out vec4 (\w+);', r'layout(location = 0) out vec4 \1;', t, flags=re.M)
    hits['R7'] += n
    if n != 1:
        raise SystemExit('gen_shaders: %s: %d outputs (want 1)' % (name, n))
    # R8 (crt only)
    if name == 'crt':
        t, n = re.subn(re.escape(R8_FROM), R8_TO, t)
        hits['R8'] += n
        if n != 1:
            raise SystemExit('gen_shaders: crt: R8 matched %d times (want 1; the app\'s CRT body changed?)' % n)
    # what must not remain
    for bad in ('sampler2DArray', 'uLayer', 'gl_FragCoord', 'uniform int', 'uniform ivec', 'uniform vec', 'uniform float',
                '#version', 'uRect'):
        if bad in t:
            raise SystemExit('gen_shaders: %s: %r left after the rules' % (name, bad))
    if re.search(r'texelFetch\(\w+, ivec3', t):
        raise SystemExit('gen_shaders: %s: a 3D texel coordinate is left' % name)
    uses_color = 'v_color' in t
    head = '#version 450\n// %s: generated by ps4/probes/gpufilter/tools/gen_shaders.py from the app\'s shader bodies; ' \
           'do not edit\n' % name
    if uses_color:
        head += 'layout(location = 0) in vec4 v_color;\n'
    head += 'layout(location = 1) in vec2 v_texCoord;\n#define PS4_FRAGCOORD vec4(v_texCoord, 0.5, 1.0)\n'
    return head + t, texs, uses_color


def test_programs():
    """The probe's check shaders (not from the app): Y-PSBC's console-proven inv_tex (one texture) and t_tex3 (three
    textures, the extended-user-data path), each wrapped with both tails like the filter passes."""
    out = []
    for name, path in (('t_inv_tex', os.path.join(HERE, '..', '..', 'psbc', 'shaders', 'inv_tex.frag')),
                       ('t_tex3', os.path.join(HERE, '..', 'shaders', 't_tex3.frag'))):
        t = open(path).read()
        texs = [m.group(2) for m in sorted(re.finditer(r'layout\(set = 0, binding = (\d+)\) uniform sampler2D (\w+);', t),
                                           key=lambda m: int(m.group(1)))]
        out.append((name, t, texs, 'v_color' in t.split('void main', 1)[1]))
    return out


def es_interface(name, texs, uses_color):
    """The GLSL ES 1.00 text stored in the envelope (Piglet does not compile it on a retail console; PacBrew's blobs carry
    their source there). Ours declares the same interface and a trivial body: the real program is the GCN code."""
    s = 'precision mediump float;\n'
    for x in texs:
        s += 'uniform sampler2D %s;\n' % x
    if uses_color:
        s += 'varying vec4 v_color;\n'
    s += 'varying vec2 v_texCoord;\n'
    s += '// %s: interface only (generated by ps4/probes/gpufilter/tools/gen_shaders.py)\n' % name
    s += 'void main()\n{\n    vec4 c = vec4(0.0);\n'
    for x in texs:
        s += '    c += texture2D(%s, v_texCoord);\n' % x
    if uses_color:
        s += '    c *= v_color;\n'
    s += '    gl_FragColor = c;\n}\n'
    return s


def host_twin(src):
    """GLSL 4.10 twin of the PS4 text for the probe's desk run on the Mac (no layout qualifiers: GL 4.1 has no binding=;
    the probe sets the texture units with glUniform1i and links the inputs by name)."""
    t = src.replace('#version 450', '#version 410', 1)
    t = re.sub(r'layout\([^)]*\)\s*', '', t)
    return t


def spec_of(texs, uses_color):
    s = {'stage': 'fragment', 'descriptors': 'imm' if texs else 'none',
         'inputs': ([{'name': 'v_color', 'type': 'float4'}] if uses_color else []) +
         [{'name': 'v_texCoord', 'type': 'float2'}],
         'outputs': [{'name': 'gl_FragColor', 'type': 'float4'}],
         'textures': [{'name': x, 'resource': i} for i, x in enumerate(texs)]}
    return s


def c_string(sym, text):
    lines = ['static const char %s[] =' % sym]
    for ln in text.split('\n')[:-1] if text.endswith('\n') else text.split('\n'):
        lines.append('    "%s\\n"' % ln.replace('\\', '\\\\').replace('"', '\\"'))
    lines[-1] += ';'
    return '\n'.join(lines) + '\n'


def main(argv):
    a = {'--psbc': None, '--glslc': None, '--repo': os.path.join(HERE, '..', '..', '..', '..'), '--work': None}
    flags = set()
    i = 1
    while i < len(argv):
        if argv[i] in ('--compose-only', '--check'):
            flags.add(argv[i])
            i += 1
        else:
            if argv[i] not in a or i + 1 >= len(argv):
                raise SystemExit('gen_shaders: unknown or incomplete argument %s (see the usage at the top)' % argv[i])
            a[argv[i]] = argv[i + 1]
            i += 2
    if a['--work'] is None:
        tmp = tempfile.mkdtemp(prefix='gen_shaders_')
        try:
            a['--work'] = tmp
            return run(a, flags)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
    return run(a, flags)


def run(a, flags):
    repo = os.path.abspath(a['--repo'])
    work = os.path.abspath(a['--work'])
    os.makedirs(work, exist_ok=True)
    gen = os.path.join(HERE, '..', 'gen')
    out = os.path.join(work, 'gen') if '--check' in flags else gen
    os.makedirs(out, exist_ok=True)
    hits = {r: 0 for r in ('R1', 'R2', 'R3', 'R4', 'R5', 'R6', 'R7', 'R8')}
    progs = []
    for name, src in programs(repo, work):
        ps4, texs, col = to_ps4(name, src, hits)
        progs.append((name, ps4, texs, col))
    progs += test_programs()
    for r, n in hits.items():
        if n == 0:
            raise SystemExit('gen_shaders: rule %s matched nothing (stale rule: the app bodies changed?)' % r)
    files = {}
    for name, ps4, texs, col in progs:
        files[name + '.frag'] = ps4.encode()
        files[name + '.json'] = (json.dumps(spec_of(texs, col), indent=1, sort_keys=True) + '\n').encode()
    if '--compose-only' not in flags:
        psbc = a['--psbc']
        glslc = a['--glslc']
        if not psbc or not glslc:
            raise SystemExit('gen_shaders: --psbc and --glslc are needed (or --compose-only)')
        for name, ps4, texs, col in progs:
            f = os.path.join(work, name + '.frag')
            open(f, 'w').write(ps4)
            spv = os.path.join(work, name + '.spv')
            sb = os.path.join(work, name + '.sb')
            subprocess.run([glslc, '--target-env=vulkan1.0', '-fshader-stage=frag', f, '-o', spv], check=True)
            if os.path.exists(sb):
                os.remove(sb)
            r = subprocess.run([psbc, '-s', 'fragment', '-f', spv, '-o', sb, '-4'], capture_output=True, text=True)
            msg = '\n'.join(x for x in (r.stdout + r.stderr).splitlines()
                            if 'Unsupported SPIR-V capability Shader' not in x and not x.startswith('psbc: set 0 binding'))
            if r.returncode != 0 or not os.path.exists(sb):
                raise SystemExit('gen_shaders: psbc failed on %s: %s' % (name, msg))
            hdr = ''
            for variant, tail in (('', 'pacbrew'), ('_B', 'minimal')):
                spec = spec_of(texs, col)
                spec['tail'] = tail
                env, notes = psbc_wrap.wrap(open(sb, 'rb').read(), spec, es_interface(name, texs, col).encode())
                open(os.path.join(work, name + variant + '.bin'), 'wb').write(env)
                open(os.path.join(work, name + variant + '.notes'), 'w').write('\n'.join(notes) + '\n')
                c = psbc_wrap.c_array('GPUF_%s%s' % (name, variant), env, 'ps4/probes/gpufilter/tools/gen_shaders.py '
                                      '(tail %s)' % tail)
                hdr += c if not hdr else c.split('\n', 1)[1]
            files['gpuf_%s.h' % name] = hdr.encode()
        # the program table and the host twins
        h = ['// generated by ps4/probes/gpufilter/tools/gen_shaders.py (3.7 Y-PS4GPU); do not edit', '#pragma once', '']
        for name, ps4, texs, col in progs:
            h.append('#include "gen/gpuf_%s.h"' % name)
        h.append('')
        for name, ps4, texs, col in progs:
            h.append(c_string('GPUF_TWIN_%s' % name, host_twin(ps4)).rstrip('\n'))
        h.append('')
        h.append('struct GpufProgram {')
        h.append('    const char* name;')
        h.append('    const unsigned char* bin;     // tail "pacbrew" (PacBrew\'s layout, REV-PSBC-A words): tried first')
        h.append('    int bin_size;')
        h.append('    const unsigned char* bin_b;   // tail "minimal" (Y-PSBC\'s console-proven layout): the fall-back')
        h.append('    int bin_b_size;')
        h.append('    const char* twin;     // GLSL 4.10 twin of the same text (host desk run only)')
        h.append('    int ntex;')
        h.append('    const char* tex[3];   // sampler names in binding order (= resource / api slot)')
        h.append('    bool uses_color;      // reads v_color (per-draw values)')
        h.append('};')
        h.append('static const GpufProgram kGpufPrograms[] = {')
        for name, ps4, texs, col in progs:
            tl = ', '.join('"%s"' % x for x in texs) or 'nullptr'
            h.append('    {"%s", GPUF_%s, int(sizeof GPUF_%s), GPUF_%s_B, int(sizeof GPUF_%s_B), GPUF_TWIN_%s, %d, {%s}, %s},'
                     % (name, name, name, name, name, name, len(texs), tl, 'true' if col else 'false'))
        h.append('};')
        files['gpuf_shaders.h'] = ('\n'.join(h) + '\n').encode()
    compose = '--compose-only' in flags
    if not compose:   # (--compose-only makes only the GLSL and interfaces: no SHA256SUMS of a partial set)
        sums = ''.join('%s  %s\n' % (hashlib.sha256(files[k]).hexdigest(), k) for k in sorted(files))
        files['SHA256SUMS'] = sums.encode()
    for k, v in files.items():
        open(os.path.join(out, k), 'wb').write(v)
    if '--check' in flags:
        bad = 0
        names = set(os.listdir(gen)) | set(files)
        for k in sorted(names):
            if k not in files and compose and not k.endswith('.frag') and not k.endswith('.json'):
                continue      # --compose-only --check: the GLSL and interfaces only (needs no glslc / psbc)
            if k not in files:
                print('check: %s is in gen/ but not generated' % k)
                bad += 1
                continue
            p = os.path.join(gen, k)
            if not os.path.exists(p) or open(p, 'rb').read() != files[k]:
                print('check: %s differs' % k)
                bad += 1
        print('check: %s (%d files)' % ('OK' if not bad else 'DIFF', len(files)))
        return 1 if bad else 0
    print('gen_shaders: %d programs, %d files into %s' % (len(progs), len(files), out))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
