#!/usr/bin/env python3
# gen_sdl_shaders.py -- 3.7 Y-SDLGOLGE (docs/v37/Y-SDLGOLGE.md): our own builds of the precompiled PS4 shader binaries that
# PacBrew SDL 2.0.18 links into libSDL2.a (src/video/ps4/shaders/*.c, 10 Piglet glShaderBinary envelopes), made without any
# Sony tool from SDL's OWN GLES2 shader sources:
#
#   SDL (zlib)  src/render/opengles2/SDL_shaders_gles2.c   the GLES2 text of every program (C string literals and macros,
#                                                          parsed here; the text goes into each envelope byte for byte, as
#                                                          PacBrew's envelopes carry it)
#   PacBrew     src/video/ps4/SDL_ps4opengles_shaders.c    the table: which GLES2_ShaderType goes with which symbol
#               src/video/ps4/shaders/                     the file names (ps4_shader_<symbol>.c/.h) our files must match
#
# Chain per program: GLES2 text -> fixed textual rules -> Vulkan GLSL 450 -> glslc (Android NDK) -> opengnm-psbc -4 (MIT,
# Mesa ACO; vertex shaders need psbc's fetch-shader prolog: ps4/probes/psbc/tools/psbc_vs_fetch.patch) ->
# ps4/probes/psbc/tools/psbc_wrap.py (wrap: fragment shaders, PacBrew's tail layout; wrap_vs: the vertex shader) -> C files
# with PacBrew's exact symbol names and file names (`const char PS4_SHADER_X[N]`, header `const int PS4_SHADER_X_LENGTH = N`).
#
# Rules (vertex):   uniform mat4 X;          -> layout(set = 0, binding = 0) uniform PS4_Uniforms { mat4 X; };
#                   attribute T x;           -> layout(location = i) in T x;      (i = 0, 1, .. in declaration order)
#                   varying T x;             -> layout(location = i) out T x;
# Rules (fragment): precision mediump float; -> (removed)
#                   uniform sampler2D x;     -> layout(set = 0, binding = n) uniform sampler2D x;   (n in declaration order)
#                   a sampler the program never reads -> (removed: SDL's NV12 text declares u_texture_v from the YUV prologue;
#                                               PacBrew's binary lists only the two it samples, and so do we)
#                   varying T x;             -> layout(location = i) in T x;
#                   gl_FragColor             -> PS4_FragColor  (layout(location = 0) out vec4 PS4_FragColor;)
#                   texture2D(               -> texture(
# Both:             lowp / mediump / highp   -> (removed: GLSL 450 would turn them into RelaxedPrecision)
# After the rules nothing GLES-only may remain (attribute, varying, gl_FragColor, texture2D, precision, #extension), and every
# rule must have matched somewhere in the set (a stale rule stops the script).
#
# Outputs (ps4/sdl_shaders/gen/, checked in; the PS4 build needs no tool):
#   <prog>.vert / <prog>.frag   the Vulkan GLSL 450 text glslc compiles
#   <prog>.json                 the interface for psbc_wrap.py
#   ps4_shader_<x>.c / .h       PacBrew's file names and symbols; ps4/patches/sdl_ps4_shaders_patch.py copies them over
#                               PacBrew's files in build_sdl.sh's COPY of the SDL source
#   sdlsh_probe.h               for the probe ps4/probes/sdlshaders only (never linked into SDL or the app): the vertex shader
#                               in its fall-back tail (SDLSH_VERTEX_DEFAULT_B), in Y-SDLGOLGE's faulty 01.00 layout
#                               (SDLSH_VERTEX_DEFAULT_V0100, the probe's pin case; Y-SDLGOLGE2) and the GLSL 4.10 twin of
#                               every program (SDLSH_TWIN_<prog>, the probe's host desk run)
#   SHA256SUMS                  of every generated file
#
# Usage (python3 -I): gen_sdl_shaders.py [--sdl SDL-SOURCE] [--psbc TOOL] [--glslc GLSLC] [--work W] [--compose-only] [--check]
#   --sdl defaults to <toolchains>/pacbrew-src/SDL-* (toolchains = the first parent of this repo holding toolchains/pacbrew-src)
#   --work defaults to a fresh temporary folder removed at the end
#   --compose-only  write only the .vert/.frag/.json (no glslc / psbc)
#   --check         build everything into W and compare with the checked-in gen/ (exit 1 on any difference); writes nothing
#                   into gen/. With --compose-only: compares only the GLSL and interfaces (no glslc / psbc needed).
#   Run twice in a row, the outputs are byte-identical (no time stamps, no paths).
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..'))
sys.path.insert(0, os.path.join(REPO, 'ps4', 'probes', 'psbc', 'tools'))
import psbc_wrap  # noqa: E402

BY = 'ps4/sdl_shaders/tools/gen_sdl_shaders.py (3.7 Y-SDLGOLGE)'
GLSL_TYPES = {'float': 'float1', 'vec2': 'float2', 'vec3': 'float3', 'vec4': 'float4', 'mat4': 'float4x4'}
RULES = ('V-uniform', 'V-attribute', 'V-varying', 'F-precision', 'F-sampler', 'F-unused-sampler', 'F-varying',
         'F-fragcolor', 'F-texture2D', 'precision-qualifier')


def default_sdl():
    d = REPO
    while True:
        c = sorted(glob.glob(os.path.join(d, 'toolchains', 'pacbrew-src', 'SDL-*')))
        if c:
            return c[0]
        p = os.path.dirname(d)
        if p == d:
            raise SystemExit('gen_sdl_shaders: no toolchains/pacbrew-src/SDL-* above the repo; give --sdl')
        d = p


# ---------------------------------------------------------------------------------------------------------------------
# C source parsing: string literals (translation phase 2: backslash-newline removed), #define macros of literals, arrays

def c_literals(text):
    """Concatenated value of the C string literals and macro names in `text` (macros resolved by the caller)."""
    out, i, n = [], 0, len(text)
    toks = []
    while i < n:
        c = text[i]
        if c == '"':
            j, s = i + 1, ''
            while text[j] != '"':
                if text[j] == '\\':
                    e = text[j + 1]
                    s += {'n': '\n', 't': '\t', '\\': '\\', '"': '"', "'": "'"}.get(e)
                    if e not in 'nt\\"\'':
                        raise SystemExit('gen_sdl_shaders: escape \\%s not handled' % e)
                    j += 2
                else:
                    s += text[j]
                    j += 1
            toks.append(('s', s))
            i = j + 1
        elif c.isalpha() or c == '_':
            j = i
            while j < n and (text[j].isalnum() or text[j] == '_'):
                j += 1
            toks.append(('m', text[i:j]))
            i = j
        elif c.isspace():
            i += 1
        elif text.startswith('/*', i):
            i = text.index('*/', i) + 2
        else:
            raise SystemExit('gen_sdl_shaders: unexpected %r in a string expression' % c)
    return toks


def sdl_sources(sdl):
    t = open(os.path.join(sdl, 'src', 'render', 'opengles2', 'SDL_shaders_gles2.c'), encoding='latin-1').read()
    t = t.replace('\\\n', '')                           # translation phase 2, as the C compiler sees the file
    macros = {}
    for m in re.finditer(r'^#define (\w+)[ \t]+(".*)$', t, re.M):
        macros[m.group(1)] = m.group(2)

    def value(expr, depth=0):
        if depth > 8:
            raise SystemExit('gen_sdl_shaders: macro nesting too deep')
        s = ''
        for kind, v in c_literals(expr):
            if kind == 's':
                s += v
            elif v in macros:
                s += value(macros[v], depth + 1)
            else:
                raise SystemExit('gen_sdl_shaders: unknown name %s in a shader string' % v)
        return s
    arrays = {}
    for m in re.finditer(r'static const Uint8 (GLES2_\w+)\[\] =', t):
        j, instr = m.end(), False                       # the initializer ends at the first ';' outside a literal
        while instr or t[j] != ';':
            if t[j] == '\\' and instr:
                j += 1
            elif t[j] == '"':
                instr = not instr
            j += 1
        arrays[m.group(1)] = value(t[m.end():j])
    sel = re.search(r'GLES2_GetShader\(GLES2_ShaderType type\)\s*\{(.*?)\n\}', t, re.S).group(1)
    by_type = {}
    for m in re.finditer(r'case (GLES2_SHADER_\w+):\s*return (GLES2_\w+);', sel):
        by_type[m.group(1)] = (m.group(2), arrays[m.group(2)])
    return by_type


def pacbrew_table(sdl):
    t = open(os.path.join(sdl, 'src', 'video', 'ps4', 'SDL_ps4opengles_shaders.c'), encoding='latin-1').read()
    t = re.sub(r'/\*.*?\*/', '', t, flags=re.S)
    tab = re.findall(r'case (GLES2_SHADER_\w+):\s*\*size = (PS4_SHADER_\w+)_LENGTH;\s*return \(Uint8 \*\) \2;', t)
    if len(tab) < 2:
        raise SystemExit('gen_sdl_shaders: PacBrew table not found in SDL_ps4opengles_shaders.c')
    files = sorted(os.path.basename(x) for x in glob.glob(os.path.join(sdl, 'src', 'video', 'ps4', 'shaders', '*')))
    want = sorted(['%s.%s' % (file_of(sym), e) for _, sym in tab for e in ('c', 'h')])
    if files != want:
        raise SystemExit('gen_sdl_shaders: PacBrew shaders/ holds %s, the table says %s' % (files, want))
    return tab


def file_of(sym):
    return 'ps4_shader_' + sym[len('PS4_SHADER_'):].lower()


def prog_of(sym):
    return sym[len('PS4_SHADER_'):].lower()


# ---------------------------------------------------------------------------------------------------------------------
# GLES2 -> Vulkan GLSL 450

def to_vk(name, stage, src, hits):
    t = src
    t, n = re.subn(r'\b(lowp|mediump|highp)\s+(?!float\s*;)', '', t)
    hits['precision-qualifier'] += n
    spec = {'stage': stage}
    if stage == 'vertex':
        unis = []

        def ru(m):
            unis.append((m.group(1), m.group(2)))
            return ''
        t, n = re.subn(r'uniform (mat4) (\w+);', ru, t)
        hits['V-uniform'] += n
        if len(unis) != 1:
            raise SystemExit('gen_sdl_shaders: %s: %d uniforms (want exactly the projection matrix)' % (name, len(unis)))
        ins, outs = [], []

        def ra(m):
            ins.append((m.group(1), m.group(2)))
            return 'layout(location = %d) in %s %s;' % (len(ins) - 1, m.group(1), m.group(2))
        t, n = re.subn(r'attribute (\w+) (\w+);', ra, t)
        hits['V-attribute'] += n

        def rv(m):
            outs.append((m.group(1), m.group(2)))
            return 'layout(location = %d) out %s %s;' % (len(outs) - 1, m.group(1), m.group(2))
        t, n = re.subn(r'varying (\w+) (\w+);', rv, t)
        hits['V-varying'] += n
        head = 'layout(set = 0, binding = 0) uniform PS4_Uniforms { %s %s; };\n' % unis[0]
        spec['uniforms'] = [{'name': unis[0][1], 'type': GLSL_TYPES[unis[0][0]]}]
        spec['inputs'] = [{'name': x, 'type': GLSL_TYPES[ty]} for ty, x in ins]
        spec['outputs'] = [{'name': x, 'type': GLSL_TYPES[ty]} for ty, x in outs]
        for b in ('gl_Position', 'gl_PointSize'):
            if b not in t:
                raise SystemExit('gen_sdl_shaders: %s: %s not written' % (name, b))
        spec['outputs'] += [{'name': 'gl_Position', 'type': 'float4'}, {'name': 'gl_PointSize', 'type': 'float1'}]
        spec['descriptors'] = 'cb'
    else:
        t, n = re.subn(r'precision mediump float;', '', t)
        hits['F-precision'] += n
        texs, ins = [], []

        def rs(m):
            if len(re.findall(r'\b%s\b' % m.group(1), t)) < 2:
                hits['F-unused-sampler'] += 1
                return ''
            texs.append(m.group(1))
            return 'layout(set = 0, binding = %d) uniform sampler2D %s;' % (len(texs) - 1, m.group(1))
        t, n = re.subn(r'uniform sampler2D (\w+);', rs, t)
        hits['F-sampler'] += n

        def rv(m):
            ins.append((m.group(1), m.group(2)))
            return 'layout(location = %d) in %s %s;' % (len(ins) - 1, m.group(1), m.group(2))
        t, n = re.subn(r'varying (\w+) (\w+);', rv, t)
        hits['F-varying'] += n
        t, n = re.subn(r'\bgl_FragColor\b', 'PS4_FragColor', t)
        hits['F-fragcolor'] += n
        if not n:
            raise SystemExit('gen_sdl_shaders: %s: gl_FragColor never written' % name)
        t, n = re.subn(r'\btexture2D\(', 'texture(', t)
        hits['F-texture2D'] += n
        head = 'layout(location = 0) out vec4 PS4_FragColor;\n'
        spec['descriptors'] = 'imm' if texs else 'none'
        spec['inputs'] = [{'name': x, 'type': GLSL_TYPES[ty]} for ty, x in ins]
        spec['outputs'] = [{'name': 'gl_FragColor', 'type': 'float4'}]
        spec['textures'] = [{'name': x, 'resource': i} for i, x in enumerate(texs)]
        spec['tail'] = 'pacbrew'
    for bad in ('attribute ', 'varying ', 'gl_FragColor', 'texture2D', 'precision ', '#extension', 'samplerExternal',
                'lowp', 'mediump', 'highp'):
        if bad in t:
            raise SystemExit('gen_sdl_shaders: %s: %r left after the rules' % (name, bad))
    if stage == 'fragment' and re.search(r'\buniform\b(?! sampler2D)', t.replace('layout(set = 0, binding', '')):
        raise SystemExit('gen_sdl_shaders: %s: a non-sampler uniform in a fragment shader' % name)
    out = '#version 450\n// %s: generated by %s from SDL\'s GLES2 text (SDL_shaders_gles2.c, zlib); do not edit\n' % (
        name, BY) + head + t.strip() + '\n'
    return out, spec


# ---------------------------------------------------------------------------------------------------------------------
# output files

def c_file(sym, data, prog):
    lines = ['// %s.c: generated by %s; do not edit.' % (file_of(sym), BY),
             '// Replaces PacBrew SDL\'s precompiled Piglet binary of the same name (most likely Sony-compiler output). Made with',
             '// no Sony tool: SDL\'s own GLES2 text (zlib) -> glslc -> opengnm-psbc -4 (MIT, Mesa ACO, MIT) -> psbc_wrap.py.',
             '// Source of the program: ps4/sdl_shaders/gen/%s.%s' % (prog, 'vert' if 'VERTEX' in sym else 'frag'),
             '',
             'const char %s[%d] = {' % (sym, len(data))]
    for i in range(0, len(data), 16):
        lines.append('    ' + ' '.join('0x%02x,' % x for x in data[i:i + 16]))
    lines.append('};')
    return '\n'.join(lines) + '\n'


def h_file(sym, n):
    g = 'SDL2_%s_H' % sym
    return ('// %s.h: generated by %s; do not edit (same declarations as PacBrew\'s header)\n\n'
            '#ifndef %s\n#define %s\n\nextern const char %s[];\nconst int %s_LENGTH = %d;\n\n#endif //%s\n'
            % (file_of(sym), BY, g, g, sym, sym, n, g))


def host_twin(vk):
    """GLSL 4.10 twin of the Vulkan text for the probe's host desk run (GL 4.1 has no binding= / location= on these, and
    the probe sets uniforms by name: the uniform block becomes a plain uniform)."""
    t = vk.replace('#version 450', '#version 410', 1)
    t = re.sub(r'uniform PS4_Uniforms \{ (\w+) (\w+); \};', r'uniform \1 \2;', t)
    t = re.sub(r'layout\([^)]*\)\s*', '', t)
    return t


def c_string(sym, text):
    lines = ['static const char %s[] =' % sym]
    for ln in text.split('\n')[:-1] if text.endswith('\n') else text.split('\n'):
        lines.append('    "%s\\n"' % ln.replace('\\', '\\\\').replace('"', '\\"'))
    lines[-1] += ';'
    return '\n'.join(lines) + '\n'


def main(argv):
    a = {'--psbc': None, '--glslc': None, '--sdl': None, '--work': None}
    flags = set()
    i = 1
    while i < len(argv):
        if argv[i] in ('--compose-only', '--check'):
            flags.add(argv[i])
            i += 1
        else:
            if argv[i] not in a or i + 1 >= len(argv):
                raise SystemExit('gen_sdl_shaders: unknown or incomplete argument %s (see the usage at the top)' % argv[i])
            a[argv[i]] = argv[i + 1]
            i += 2
    if a['--sdl'] is None:
        a['--sdl'] = default_sdl()
    if a['--work'] is None:
        tmp = tempfile.mkdtemp(prefix='gen_sdl_shaders_')
        try:
            a['--work'] = tmp
            return run(a, flags)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
    return run(a, flags)


def run(a, flags):
    sdl = os.path.abspath(a['--sdl'])
    work = os.path.abspath(a['--work'])
    os.makedirs(work, exist_ok=True)
    gen = os.path.join(HERE, '..', 'gen')
    out = os.path.join(work, 'gen') if '--check' in flags else gen
    os.makedirs(out, exist_ok=True)
    src = sdl_sources(sdl)
    tab = pacbrew_table(sdl)
    hits = {r: 0 for r in RULES}
    progs = []
    for typ, sym in tab:
        if typ not in src:
            raise SystemExit('gen_sdl_shaders: %s has no source in SDL_shaders_gles2.c' % typ)
        stage = 'vertex' if typ.startswith('GLES2_SHADER_VERTEX') else 'fragment'
        vk, spec = to_vk(prog_of(sym), stage, src[typ][1], hits)
        progs.append((prog_of(sym), sym, typ, stage, src[typ][1], vk, spec))
    for r, n in hits.items():
        if n == 0:
            raise SystemExit('gen_sdl_shaders: rule %s matched nothing (stale rule: SDL\'s text changed?)' % r)
    files = {}
    for name, sym, typ, stage, gles, vk, spec in progs:
        files[name + ('.vert' if stage == 'vertex' else '.frag')] = vk.encode()
        files[name + '.json'] = (json.dumps(spec, indent=1, sort_keys=True) + '\n').encode()
    compose = '--compose-only' in flags
    if not compose:
        psbc, glslc = a['--psbc'], a['--glslc']
        if not psbc or not glslc:
            raise SystemExit('gen_sdl_shaders: --psbc and --glslc are needed (or --compose-only)')
        variants = ['// generated by %s; do not edit' % BY,
                    '// For the probe ps4/probes/sdlshaders only (never linked into SDL or the app).', '#pragma once', '']
        for name, sym, typ, stage, gles, vk, spec in progs:
            ext = 'vert' if stage == 'vertex' else 'frag'
            f = os.path.join(work, name + '.' + ext)
            open(f, 'w').write(vk)
            spv = os.path.join(work, name + '.spv')
            sb = os.path.join(work, name + '.sb')
            subprocess.run([glslc, '--target-env=vulkan1.0', '-fshader-stage=' + ext, f, '-o', spv], check=True)
            if os.path.exists(sb):
                os.remove(sb)
            r = subprocess.run([psbc, '-s', stage, '-f', spv, '-o', sb, '-4'], capture_output=True, text=True)
            msg = '\n'.join(x for x in (r.stdout + r.stderr).splitlines()
                            if 'Unsupported SPIR-V capability' not in x and not x.startswith('psbc: set 0'))
            if r.returncode != 0 or not os.path.exists(sb):
                raise SystemExit('gen_sdl_shaders: psbc failed on %s: %s' % (name, msg))
            sbb = open(sb, 'rb').read()
            if stage == 'vertex':
                env, notes = psbc_wrap.wrap_vs(sbb, spec, gles.encode('latin-1'))
                spec_b = dict(spec)
                spec_b['tail'] = 'minimal'
                env_b, notes_b = psbc_wrap.wrap_vs(sbb, spec_b, gles.encode('latin-1'))
                open(os.path.join(work, name + '_B.bin'), 'wb').write(env_b)
                open(os.path.join(work, name + '_B.notes'), 'w').write('\n'.join(notes_b) + '\n')
                variants.append(psbc_wrap.c_array('SDLSH_%s_B' % name.upper(), env_b, BY + ' (vertex tail minimal)')
                                .split('\n', 1)[1].rstrip('\n'))
                # [3.7 Y-SDLGOLGE2] the 01.00 layout that lost 512 px on the console (T-61), for the probe's pin case VS0
                spec_o = dict(spec)
                spec_o['tail'] = 'v0100'
                env_o, notes_o = psbc_wrap.wrap_vs(sbb, spec_o, gles.encode('latin-1'))
                open(os.path.join(work, name + '_V0100.notes'), 'w').write('\n'.join(notes_o) + '\n')
                variants.append(psbc_wrap.c_array('SDLSH_%s_V0100' % name.upper(), env_o,
                                                  BY + ' (vertex tail v0100: the faulty 01.00 layout, probe pin case only)')
                                .split('\n', 1)[1].rstrip('\n'))
            else:
                env, notes = psbc_wrap.wrap(sbb, spec, gles.encode('latin-1'))
            open(os.path.join(work, name + '.bin'), 'wb').write(env)
            open(os.path.join(work, name + '.notes'), 'w').write('\n'.join(notes) + '\n')
            files[file_of(sym) + '.c'] = c_file(sym, env, name).encode()
            files[file_of(sym) + '.h'] = h_file(sym, len(env)).encode()
        for name, sym, typ, stage, gles, vk, spec in progs:
            variants.append(c_string('SDLSH_TWIN_%s' % name, host_twin(vk)).rstrip('\n'))
        files['sdlsh_probe.h'] = ('\n'.join(variants) + '\n').encode()
        sums = ''.join('%s  %s\n' % (hashlib.sha256(files[k]).hexdigest(), k) for k in sorted(files))
        files['SHA256SUMS'] = sums.encode()
    for k, v in files.items():
        open(os.path.join(out, k), 'wb').write(v)
    if '--check' in flags:
        bad = 0
        names = set(os.listdir(gen)) | set(files)
        for k in sorted(names):
            if k not in files and compose and not k.endswith(('.vert', '.frag', '.json')):
                continue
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
    print('gen_sdl_shaders: %d programs, %d files into %s' % (len(progs), len(files), out))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
