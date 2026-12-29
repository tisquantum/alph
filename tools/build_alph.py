"""Compile the C that recomp/a32/gen.py generated, with the 32-bit runtime, into build/pikmin3/alph.exe.

The compiler is clang from the ziglang wheel in .venv, or --cc. An object is rebuilt when its source, a header of
runtime/a32 or the command line changed.

Usage: build_alph.py [--gen generated/pikmin3] [--out build/pikmin3] [--jobs N] [--cc CLANG]
"""
import argparse
import hashlib
import os
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / 'runtime' / 'a32'
SHARED = [ROOT / 'runtime' / f for f in ('nvn_tex.c', 'platform/common.c', 'platform/win32.c')]   # of the 64-bit runtime
LIBS = ['-lbcrypt', '-lole32', '-lpsapi', '-lshell32', '-luser32', '-luuid', '-lwinmm', '-lgdi32']
CFLAGS = ['-O2', '-g0', '-std=gnu11', '-ffp-contract=off', '-fno-strict-aliasing', '-fwrapv', '-fno-sanitize=all',
          '-fno-asynchronous-unwind-tables', '-Wno-unused-label', '-Wno-unused-variable']


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--gen', type=Path, default=ROOT / 'generated' / 'pikmin3')
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'pikmin3')
    ap.add_argument('--jobs', type=int, default=os.cpu_count())
    ap.add_argument('--cc', help='a clang to use instead of the ziglang wheel')
    args = ap.parse_args()
    cc = [args.cc, '-march=x86-64-v3'] if args.cc else [sys.executable, '-m', 'ziglang', 'cc', '-march=x86_64_v3']
    base = [*cc, *CFLAGS, f'-I{RUNTIME}', f'-I{RUNTIME.parent}', f'-I{args.gen}']
    obj = args.out / 'obj'
    obj.mkdir(parents=True, exist_ok=True)
    sources = sorted(args.gen.glob('*.c')) + sorted(RUNTIME.glob('*.c')) + SHARED
    if len(sources) < 4:
        sys.exit(f'no generated code in {args.gen}: run recomp/a32/gen.py first')
    common = hashlib.sha256('\0'.join(base).encode())
    for h in sorted(RUNTIME.glob('*.h')) + sorted(SHARED[1].parent.glob('*.h')):
        common.update(h.read_bytes())

    def build(src):
        o, key_file = obj / (src.stem + '.o'), obj / (src.stem + '.key')
        key = common.copy()
        key.update(src.read_bytes())
        if src.parent == RUNTIME:
            key.update((args.gen / 'layout.h').read_bytes())
        key = key.hexdigest()
        if o.exists() and key_file.exists() and key_file.read_text() == key:
            return src, o, 0, ''
        key_file.unlink(missing_ok=True)
        warn = ['-Wall'] if src.parent == RUNTIME else ['-w']
        r = subprocess.run([*base, *warn, '-c', str(src), '-o', str(o)], capture_output=True, text=True)
        if r.returncode == 0:
            key_file.write_text(key)
        return src, o, r.returncode or -1, r.stderr

    t0, objects, built, failed = time.time(), [], 0, 0
    with ThreadPoolExecutor(args.jobs) as pool:
        for src, o, code, err in pool.map(build, sources):
            objects.append(o)
            built += code != 0
            if code > 0:
                failed += 1
            if err and (code > 0 or src.parent == RUNTIME):
                print(f'{src.name}:\n{err[:3000]}', file=sys.stderr)
    print(f'{built} of {len(sources)} files compiled in {time.time() - t0:.0f} s, {failed} failed', flush=True)
    if failed:
        sys.exit(1)
    rsp = args.out / 'link.rsp'
    rsp.write_text('\n'.join(f'"{o.as_posix()}"' for o in objects))
    exe = args.out / 'alph.exe'
    r = subprocess.run([*cc, '-O2', '-g0', f'@{rsp}', *LIBS, '-o', str(exe)], capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stderr[:4000])
    print(f'{exe}: {exe.stat().st_size / 1e6:.0f} MB')


if __name__ == '__main__':
    main()
