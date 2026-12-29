"""Compiles AMD's FSR 3.1.4 GLSL passes to SPIR-V and writes the tables the SDK's Vulkan backend includes (what AMD's
Windows-only FidelityFX_SC.exe does). SPDX-License-Identifier: GPL-3.0-or-later
usage: shaders.py FFX_SDK_DIR OUT_DIR"""
import hashlib, itertools, os, re, struct, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
sdk, out = sys.argv[1:3]
GPU = f'{sdk}/sdk/include/FidelityFX/gpu'
SH = f'{sdk}/sdk/src/backends/vk/shaders'
U, F, O = 'FFX_FSR3UPSCALER_OPTION_', 'FFX_FRAMEINTERPOLATION_OPTION_', 'FFX_OPTICALFLOW_OPTION_'
half = lambda p: [f'{p}UPSAMPLE_SAMPLERS_USE_DATA_HALF=0', f'{p}ACCUMULATE_SAMPLERS_USE_DATA_HALF=0', f'{p}REPROJECT_SAMPLERS_USE_DATA_HALF=1',
                  f'{p}POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0', f'{p}UPSAMPLE_USE_LANCZOS_TYPE=2']
EFFECTS = {
    'fsr3upscaler': (half(U), [U + x for x in ('REPROJECT_USE_LANCZOS_TYPE', 'HDR_COLOR_INPUT', 'LOW_RESOLUTION_MOTION_VECTORS', 'JITTERED_MOTION_VECTORS', 'INVERTED_DEPTH', 'APPLY_SHARPENING')]),
    'opticalflow': ([], [O + 'HDR_COLOR_INPUT']),
    'frameinterpolation': (half(F), [F + x for x in ('LOW_RES_MOTION_VECTORS', 'JITTER_MOTION_VECTORS', 'INVERTED_DEPTH')]),
}
KINDS = ['CBV', 'TextureSRV', 'TextureUAV', 'BufferSRV', 'BufferUAV', 'Sampler', 'RTAccelerationStructure']
FIELDS = [('ConstantBuffers', 'constantBuffer'), ('SRVTextures', 'srvTexture'), ('UAVTextures', 'uavTexture'), ('SRVBuffers', 'srvBuffer'),
          ('UAVBuffers', 'uavBuffer'), ('Samplers', 'sampler'), ('RTAccelerationStructures', 'rtAccelerationStructure')]


def reflect(b):
    w = struct.unpack(f'<{len(b) // 4}I', b)
    names, dec, mdec, ty, const, var, i = {}, {}, {}, {}, {}, [], 5
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xffff
        a = w[i + 1:i + n]
        if op == 5:
            names[a[0]] = struct.pack(f'<{len(a) - 1}I', *a[1:]).split(b'\0')[0].decode()
        elif op == 71:
            dec.setdefault(a[0], {})[a[1]] = a[2:] or (1,)
        elif op == 72:
            mdec.setdefault(a[0], set()).add((a[1], a[2]))
        elif op == 43:
            const[a[1]] = a[2]
        elif 19 <= op <= 39 or op == 5341:
            ty[a[0]] = (op, a[1:])
        elif op == 59:
            var.append((a[0], a[1], a[2]))
        i += n
    res = {k: [] for k in KINDS}
    for ptr, v, sc in var:
        if sc not in (0, 2, 12) or 33 not in dec.get(v, {}):
            continue
        t, count = ty[ptr][1][1], 1
        while ty[t][0] == 28:
            count *= const[ty[t][1][1]]
            t = ty[t][1][0]
        op, a = ty[t]
        if op == 25:
            kind = 'TextureUAV' if a[5] == 2 else 'TextureSRV'
        elif op == 26:
            kind = 'Sampler'
        elif op == 30:
            if sc == 12 or 3 in dec.get(t, {}):
                members = {m for m, d in mdec.get(t, ()) if d == 24}
                kind = 'BufferSRV' if len(members) == len(a) else 'BufferUAV'
            else:
                kind = 'CBV'
        else:
            raise SystemExit(f'resource type {op} not handled')
        res[kind].append((dec[v].get(34, (0,))[0], dec[v][33][0], names.get(v) or names.get(t, ''), count))
    for k in res:
        res[k].sort()
    return res


def used_names(path, dirs, seen=None):
    seen = {} if seen is None else seen
    if path in seen:
        return seen
    t = seen[path] = open(path, encoding='utf-8', errors='replace').read()
    for inc in re.findall(r'^\s*#include\s*[<"]([^>"]+)', t, re.M):
        for d in dirs:
            if os.path.isfile(f'{d}/{inc}'):
                used_names(os.path.realpath(f'{d}/{inc}'), dirs, seen)
                break
    return seen


def one(effect, file, suffix, fp16):
    base, opts = EFFECTS[effect]
    name = file[:-5] + suffix
    src = f'{SH}/{effect}/{file}'
    dirs = [GPU, f'{GPU}/{effect}']
    text = '\n'.join(used_names(src, dirs).values())
    found = [o for o in opts if o in text]
    order = found + [o for o in opts if o not in found]
    blobs, index, table = [], {}, []
    for key in range(1 << len(order)):
        real = key & ((1 << len(found)) - 1)
        if real != key:
            table.append(table[real])
            continue
        with tempfile.TemporaryDirectory() as d:
            cmd = ['glslangValidator', '-e', 'CS', '--target-env', 'vulkan1.2', '-S', 'comp', '-DFFX_GLSL=1', '-DFFX_GPU=1', f'-DFFX_HALF={fp16}']
            cmd += [f'-D{x}' for x in base] + [f'-D{o}={key >> n & 1}' for n, o in enumerate(order)] + [f'-I{x}' for x in dirs] + ['-o', f'{d}/a.spv', src]
            r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if r.returncode:
                raise SystemExit(f'{name} {key}: {r.stdout}')
            res = reflect(open(f'{d}/a.spv', 'rb').read())      # before the optimiser: it keeps every name
            subprocess.run(['spirv-opt', '--target-env=vulkan1.2', '-Os', '--remove-unused-interface-variables', '--eliminate-dead-variables', f'{d}/a.spv', '-o', f'{d}/b.spv'], check=True)
            b = open(f'{d}/b.spv', 'rb').read()
            live = reflect(b)
            for k in res:       # only what the optimised shader still declares
                keep = {(x[0], x[1]) for x in live[k]}
                res[k] = [x for x in res[k] if (x[0], x[1]) in keep]
        h = hashlib.md5(b).hexdigest()
        if h not in index:
            index[h] = len(blobs)
            blobs.append((h, b, res))
        table.append(index[h])
    L = []
    for h, b, res in blobs:
        g = f'g_{name}_{h}'
        for k in KINDS:
            if res[k]:
                L.append(f'static const char* {g}_{k}ResourceNames[] = {{ ' + ', '.join(f'"{x[2]}"' for x in res[k]) + ' };')
                for what, n in (('Bindings', 1), ('Counts', 3), ('Sets', 0)):
                    L.append(f'static const uint32_t {g}_{k}Resource{what}[] = {{ ' + ', '.join(str(x[n]) for x in res[k]) + ' };')
        L.append(f'static const uint32_t {g}_size = {len(b)};')
        w = struct.unpack(f'<{len(b) // 4}I', b)
        L.append(f'static const uint32_t {g}_data[] = {{')
        L += [','.join(f'0x{x:x}' for x in w[i:i + 16]) + ',' for i in range(0, len(w), 16)]
        L.append('};')
    L.append(f'typedef union {name}_PermutationKey {{\n    struct {{')
    L += [f'        uint32_t {o} : 1;' for o in order]
    L.append(f'    }};\n    uint32_t index;\n}} {name}_PermutationKey;')
    L.append(f'typedef struct {name}_PermutationInfo {{\n    const uint32_t blobSize;\n    const unsigned char* blobData;')
    for n, f in FIELDS:
        L.append(f'    const uint32_t num{n}; const char** {f}Names; const uint32_t* {f}Bindings; const uint32_t* {f}Counts; const uint32_t* {f}Spaces;')
    L.append(f'}} {name}_PermutationInfo;')
    L.append(f'static const uint32_t g_{name}_IndirectionTable[] = {{ ' + ', '.join(map(str, table)) + ' };')
    L.append(f'static const {name}_PermutationInfo g_{name}_PermutationInfo[] = {{')
    for h, b, res in blobs:
        g = f'g_{name}_{h}'
        row = [f'{g}_size', f'(const unsigned char*){g}_data']
        for k in KINDS:
            row += [str(len(res[k]))] + [f'{g}_{k}Resource{x}' for x in ('Names', 'Bindings', 'Counts', 'Sets')] if res[k] else ['0'] * 5
        L.append('    { ' + ', '.join(row) + ' },')
    L.append('};')
    open(f'{out}/{name}_permutations.h', 'w').write('\n'.join(L) + '\n')
    wave = file[:-5] + '_wave64' + suffix      # the same code; the pipeline asks for the other wave size
    open(f'{out}/{wave}_permutations.h', 'w').write(''.join(f'#define g_{wave}_{x} g_{name}_{x}\n' for x in ('IndirectionTable', 'PermutationInfo')))
    return name, len(blobs), len(table)


os.makedirs(out, exist_ok=True)
jobs = [(e, f, s, h) for e in EFFECTS for f in sorted(os.listdir(f'{SH}/{e}')) if f.endswith('.glsl') for s, h in (('', 0), ('_16bit', 1))]
with ThreadPoolExecutor(os.cpu_count()) as ex:
    for r in ex.map(lambda j: one(*j), jobs):
        print(*r)
