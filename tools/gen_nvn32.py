"""Write the adapters that let a 32-bit guest call the NVN front end (runtime/nvn_api_*.c): build/pikmin3/nvn32_calls.inc.

The front end reads AAPCS64 registers. Each adapter takes one call's arguments by the 32-bit ABI (r0-r3 and the stack,
64-bit values in an even register pair, floats in s0-s15), translates them and fills those registers. The signatures come
from the prototypes in runtime/nvn.h, and from EXTRA for the calls it does not declare. runtime/a32/nvn32.c has the
helpers the adapters use and says how NVN objects are kept.

Usage: gen_nvn32.py [--out FILE]
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FRONT_END = ('nvn_api_core.c', 'nvn_api_obj.c', 'nvn_api_cmd.c', 'nvn_ext.c')

# Objects that live in host memory (nvn32.c); the others are small bit fields the game may copy, kept in place.
OBJECTS = ('device deviceBuilder queue queueBuilder memoryPool memoryPoolBuilder texturePool samplerPool buffer '
           'bufferBuilder texture textureBuilder sampler samplerBuilder program sync event eventBuilder window '
           'windowBuilder commandBuffer').split()
WIDE = {'NVNtextureHandle', 'NVNimageHandle', 'NVNcommandHandle', 'NVNbufferAddress', 'NVNtextureAddress', 'uint64_t',
        'int64_t', 'NVNseparateTextureHandle', 'NVNseparateSamplerHandle'}

EXTRA = '''
void nvnCommandBufferSetCommandMemoryCallbackEnabled(NVNcommandBuffer *cmd, NVNboolean enabled);
void nvnCommandBufferSetControlMemoryCallbackEnabled(NVNcommandBuffer *cmd, NVNboolean enabled);
void nvnCommandBufferSetColorReductionEnable(NVNcommandBuffer *cmd, NVNboolean enabled);
void nvnCommandBufferSetColorReductionThresholds(NVNcommandBuffer *cmd, int storage_class, const int *thresholds);
int nvnTextureGetRawStorageClass(const NVNtexture *texture);
NVNboolean nvnProgramSetShadersExt(NVNprogram *program, int count, const NVNshaderDataExt *stages);
void nvnWindowBuilderSetNumActiveTextures(NVNwindowBuilder *builder, int count);
int nvnWindowBuilderGetNumActiveTextures(const NVNwindowBuilder *builder);
void nvnWindowSetNumActiveTextures(NVNwindow *window, int count);
int nvnWindowGetNumActiveTextures(const NVNwindow *window);
NVNdevice *nvnTextureBuilderGetDevice(const NVNtextureBuilder *builder);
NVNdevice *nvnWindowBuilderGetDevice(const NVNwindowBuilder *builder);
int nvnWindowBuilderGetNumTextures(const NVNwindowBuilder *builder);
NVNtexture *nvnWindowBuilderGetTexture(const NVNwindowBuilder *builder, int index);
int nvnWindowGetNumTextures(const NVNwindow *window);
NVNdevice *nvnSamplerBuilderGetDevice(const NVNsamplerBuilder *builder);
'''


def signatures():
    """name in lower case -> (result type, [argument types])"""
    out = {}
    text = re.sub(r'//[^\n]*|/\*.*?\*/', '', (ROOT / 'runtime' / 'nvn.h').read_text(encoding='utf-8'), flags=re.S)
    found = [(m[2][3:-4].lower(), m[1], m[3]) for m in
             re.finditer(r'typedef\s+([\w \*]+?)\s*\(\s*\*\s*(PFN\w+PROC)\s*\)\s*\(([^;]*?)\)\s*;', text, re.S)]
    found += [(m[2].lower(), m[1], m[3]) for m in re.finditer(r'([\w \*]+?)\b(nvn\w+)\(([^;]*?)\);', EXTRA)]
    for name, result, args in found:
        types = []
        for a in re.sub(r'\s+', ' ', args).split(','):
            a = a.strip()
            if a in ('void', ''):
                continue
            array = a.endswith(']')
            a = re.sub(r'\[\w*\]$', '', a)
            m = re.fullmatch(r'((?:const )?(?:unsigned )?\w+(?: ?\*| const ?\*)*) ?(\w+)?', a)
            if not m:
                sys.exit(f'{name}: cannot read the argument "{a}"')
            types.append(re.sub(r' ?\* ?', '*', m[1]) + ('*' if array else ''))
        out[name] = (re.sub(r' ?\* ?', '*', result.strip()), types)
    return out


def object_kind(t):
    m = re.fullmatch(r'(?:const )?NVN(\w+)\*', t)
    return m[1] if m and m[1] in OBJECTS else None


# Calls that see or change what submitted commands work on. The submissions held back so far go to the front end before
# them (nvn32.c submit), so both reach it in the game's order.
ORDERED = re.compile(r'nvn(Queue(?!Get|SubmitCommands)|Sync|Window|Event(?!Builder)|Device(Finalize|Set)|TexturePool|SamplerPool|Program|'
                     r'MemoryPool(Initialize|Finalize|Invalidate)|Texture(Initialize|Finalize|Read|Write|Flush|Invalidate))')


def adapter(name, result, args):
    """The C statements of one adapter, or None for a call whose arguments have no translation here."""
    reg, stack, x, s, before, after, count = 0, 0, 0, 0, [], [], None
    fresh = re.search(r'(Initialize|SetDefaults|SetDevice)$', name)
    if ORDERED.match(name):
        before.append('SUBMIT_HELD();')
    for i, t in enumerate(args):
        if t == 'float':
            before.append(f'IN_FLOAT({s});')
            s += 1
            continue
        if t in WIDE:
            reg += reg & 1 if reg < 4 else 0
            if reg <= 2:
                value, reg = f'PAIR({reg})', reg + 2
            else:
                reg, stack = 4, stack + (stack & 1)
                value, stack = f'STACK_PAIR({stack})', stack + 2
        elif reg < 4:
            value, reg = f'c->r[{reg}]', reg + 1
        else:
            value, stack = f'arg_stack(c, {stack})', stack + 1
        kind = object_kind(t)
        if kind:
            value = f'{"FRESH" if fresh and i == 0 else "OBJECT"}({kind}, {value})'
        elif t in ('const NVNtexture*const*', 'NVNtexture*const*'):
            value = f'OBJECTS(texture, {value}, {count})'
        elif t == 'const NVNtextureView*const*':
            value = f'POINTERS({value}, {count})'
        elif t == 'const NVNbufferRange*':
            value = f'RANGES({value}, {count})'
        elif t in ('const NVNshaderData*', 'const NVNshaderDataExt*'):
            value = f'SHADERS({value}, {count}, {24 if "Ext" in t else 16})'
        elif t == 'ptrdiff_t':
            value = f'(uint64_t)(int64_t)(int32_t){value}'
        elif t == 'ptrdiff_t*':
            before.append(f'int64_t wide{i} = 0; uint32_t out{i} = {value};')
            after.append(f'if (out{i}) st_u32(out{i}, (uint32_t)wide{i});')
            value = f'out{i} ? (uint64_t)(uintptr_t)&wide{i} : 0'
        elif t.endswith('*') and re.search(r'mappingRequest|\w\*.*\*', t):
            return None
        if t == 'int':
            before.append(f'uint32_t n{i} = {value};')
            value = count = f'n{i}'
        before.append(f'IN({x}, {value});')
        x += 1
    if result == 'float':
        after.append('OUT_FLOAT();')
    elif result.startswith('NVNseparate'):
        return None                                                          # returned through a pointer: nvn32.c
    elif object_kind(result):
        after.append('OUT_OBJECT();')
    elif result in WIDE:
        after.append('OUT_WIDE();')
    elif result != 'void':
        after.append('OUT();')
    if name.endswith('Finalize') and object_kind(args[0]):
        kind = object_kind(args[0])
        return f'if (!IS({kind}, c->r[0])) return; ' + ' '.join([*before, f'FINALIZE({kind}, {name}, c->r[0]);'])
    return ' '.join([*before, f'CALL({name});', *after])


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'pikmin3' / 'nvn32_calls.inc')
    out = ap.parse_args().out
    source = ''.join((ROOT / 'runtime' / f).read_text(encoding='utf-8') for f in FRONT_END)
    known = signatures()
    lines, skipped = ['// Written by tools/gen_nvn32.py.'], []
    for name in sorted(set(re.findall(r'^NVN_API\((\w+)\)', source, re.M))):
        body = adapter(name, *known[name.lower()]) if name.lower() in known else None
        if body:
            lines.append(f'ADAPTER({name}, {body})')
        else:
            skipped.append(name)
    text = '\n'.join(lines) + '\n'
    out.parent.mkdir(parents=True, exist_ok=True)
    if not out.exists() or out.read_text() != text:
        out.write_text(text)
    print(f'{len(lines) - 1} NVN adapters, {len(skipped)} calls without one: {", ".join(skipped)}')


if __name__ == '__main__':
    main()
