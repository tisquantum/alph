"""Translate every shader of Pikmin 3 Deluxe and build it in the graphics driver, once, before play.

Reads the compiled shaders of the dump: models (.bfres), shader archives (.bfsha), effects (.ptcl), layouts (.bnsh),
agl's packages (.sharcb) and the modules, through the Yaz0 archives that hold them. It writes them next to alph.exe as
the seed files of tools/prepare_shaders.py and runs `alph.exe --prepare-shaders`, which translates them into the shader
cache and builds each one once, so the driver's own cache holds it. The pipelines, which combine shaders with the
state of a draw, are recorded in play and built before the next start.

A shader's translation depends on what is bound to it: the kind of texture in each slot, the types of the vertex inputs
and colour outputs. Every shader is prepared for the usual case (2D textures, float types), and the vertex shaders of
models also for the bone numbers of a skinned mesh, which are integers. What play asks for beyond that is translated
then and kept.

    .venv\\Scripts\\python tools\\alph_shaders.py --romfs <dump>\\romfs --exefs <dump>\\exefs [--out build\\pikmin3] [--no-run]

All output is game data and stays in the build folder.
"""
import argparse
import re
import subprocess
import sys
import time
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import oead

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import prepare_shaders  # noqa: E402
from shader_census import bnsh_shaders, nso_image, sharcb_shaders  # noqa: E402

FILES = re.compile(r'\.(szs|sarc|arc|bfres|bfsha|bnsh|sharcb|ptcl|bin)$')
# 0: shared by the whole game, wanted first; 1: a level's models; 2: the rest
PRIORITY = ((re.compile(r'CMCmn/(system|nw_shader|lyt|player|pikmin|map)/'), 0), (re.compile(r'CMCmn/(course_arc|enemy|object)/'), 1))


SKINNED = {**prepare_shaders.DEFAULT, 'attr': {'5': 'uint'}}   # the model shaders read bone numbers from input 5


def shaders_in(data, found):
    if data[:4] == b'Yaz0':
        data = bytes(oead.yaz0.decompress(data))
    if data[:4] == b'SARC':
        for member in oead.Sarc(data).get_files():
            shaders_in(bytes(member.data), found)
        return
    if data[:4] == b'BAHS':
        for key, stage, control, code in sharcb_shaders(data, [0], (0x7d1,)):
            found[key] = stage, bytes(control), bytes(code), False
        return
    pos, model = 0, b'FSHA' in data
    while (pos := data.find(b'BNSH\0\0\0\0', pos)) >= 0:
        size = int.from_bytes(data[pos + 28:pos + 32], 'little')
        for key, stage, control, code in bnsh_shaders(data[pos:pos + size], short=True):
            found[key] = stage, bytes(control), bytes(code), model
        pos += max(size, 8)


def read_file(path):
    found = {}
    try:
        shaders_in(Path(path).read_bytes(), found)
    except (ValueError, RuntimeError) as e:
        return found, str(e)
    return found, None


def inventory(romfs, exefs):
    files = sorted(p for p in romfs.rglob('*') if FILES.search(p.name))
    if not files:
        sys.exit(f'no game files in {romfs}')
    shaders = {}

    def add(found, priority):
        for key, (stage, control, code, model) in found.items():
            s = shaders.setdefault(key, dict(stage=stage, control=control, code=code, model=model, priority=priority))
            s['priority'] = min(s['priority'], priority)

    with ProcessPoolExecutor() as pool:
        for path, (found, error) in zip(files, pool.map(read_file, map(str, files), chunksize=8)):
            name = path.relative_to(romfs).as_posix()
            if error:
                print(f'{name}: {error}')
            add(found, next((p for pattern, p in PRIORITY if pattern.search(name)), 2))
    for module in ('main', 'sdk'):
        found = {}
        shaders_in(nso_image(exefs / module), found)
        add(found, 0)
    return shaders


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--romfs', type=Path, required=True)
    ap.add_argument('--exefs', type=Path, required=True)
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'pikmin3', help='folder of alph.exe')
    ap.add_argument('--no-run', action='store_true', help='write the seed files only')
    a = ap.parse_args()
    start = time.monotonic()
    shaders = inventory(a.romfs, a.exefs)
    print(f'{len(shaders)} shaders ({dict(Counter(s["stage"] for s in shaders.values()))}) read in '
          f'{time.monotonic() - start:.0f} s', flush=True)
    out = a.out.resolve()
    variants = [(key, prepare_shaders.DEFAULT) for key in sorted(shaders)]
    variants += [(key, SKINNED) for key in sorted(shaders) if shaders[key]['model'] and shaders[key]['stage'] == 'vs']
    count = prepare_shaders.write_seed(out, shaders, variants, {k: s['priority'] for k, s in shaders.items()})
    print(f'{count} shader variants to prepare', flush=True)
    if a.no_run:
        return 0
    code = prepare_shaders.run(out, 'alph')
    print(f'alph.exe --prepare-shaders: rc={code}; total {time.monotonic() - start:.0f} s')
    return code


if __name__ == '__main__':
    sys.exit(main())
