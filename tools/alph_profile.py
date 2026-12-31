"""Report a profile written by alph.exe --profile FILE: which thread is busy and in which functions.

The names come from a linker map, made here by repeating the link of tools/build_alph.py, so profile and program have to
be of the same build. Usage: alph_profile.py PROFILE [--out build/pikmin3] [--top N]
"""
import argparse
import bisect
import os
import re
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path

import build_alph

ROOT = Path(__file__).resolve().parents[1]


def link_map(out):
    path, exe = out / 'alph.map', out / 'alph.exe'
    if path.exists() and path.stat().st_mtime > exe.stat().st_mtime:
        return path
    scratch = out / 'map'
    scratch.mkdir(exist_ok=True)
    zig = [sys.executable, '-m', 'ziglang']
    r = subprocess.run([*zig, 'c++', '-march=x86_64_v3', '-O2', '-g0', f'@{out / "link.rsp"}', str(out / 'libvulkan-1.a'), str(build_alph.sdl3() / 'lib' / 'libSDL3.dll.a'),
                        *build_alph.LIBS, '-o', str(scratch / 'alph.exe')],
                       capture_output=True, text=True, env={**os.environ, 'ZIG_VERBOSE_LINK': '1'})
    command = next((x for x in (r.stdout + r.stderr).splitlines() if x.lstrip().startswith('lld-link')), None)
    if not command:
        sys.exit(f'no link command from zig: {r.stderr[:2000]}')
    rsp = scratch / 'map.rsp'
    rsp.write_text(command.split('lld-link', 1)[1].replace('\\', '/') + f' -MAP:{path.as_posix()}')
    subprocess.run([*zig, 'lld-link', f'@{rsp}'], check=True)
    return path


def symbols(path):
    base, found = 0, {}
    for x in path.open(errors='replace'):
        if m := re.search(r'Preferred load address is ([0-9a-f]+)', x):
            base = int(m[1], 16)
        elif m := re.match(r'\s*[0-9a-f]{4}:[0-9a-f]{8}\s+(\S+)\s+([0-9a-f]{16})\s', x):
            found.setdefault(int(m[2], 16) - base, m[1])
    return sorted(found), found


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('profile', type=Path)
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'pikmin3')
    ap.add_argument('--top', type=int, default=14)
    args = ap.parse_args()
    starts, names = symbols(link_map(args.out))
    own, away, threads, rounds = defaultdict(Counter), defaultdict(Counter), {}, 1
    for x in args.profile.open(errors='replace'):
        p = x.split()
        if p[0] == 'rounds':
            rounds = int(p[1]) or 1
        elif p[0] == 'thread':
            threads[p[1]] = (int(p[3]), ' '.join(p[4:]))
        else:
            i = bisect.bisect_right(starts, int(p[2], 16)) - 1
            name = names[starts[i]] if int(p[2], 16) and i >= 0 else '(system)'
            if p[3] == '-':
                own[p[0]][name] += int(p[1])
            else:
                away[p[0]][f'{name}>{p[3].removesuffix(".dll")}'] += int(p[1])
    print(f'{rounds} samples of each thread; % of the time')
    for t, (cpu, name) in sorted(threads.items(), key=lambda x: -sum(own[x[0]].values())):
        busy = 100 * sum(own[t].values()) / rounds
        print(f'\nthread {t} {name}: {busy:.0f} % in the program, {cpu} ms of CPU')
        for kind, c in (('own code', own[t]), ('in system code called from', away[t])):
            rows = [(n, k) for n, k in c.most_common(args.top if busy >= 5 or kind != 'own code' else 3) if 100 * k / rounds >= 1]
            if rows:
                print(f'  {kind}: ' + ', '.join(f'{n} {100 * k / rounds:.1f}' for n, k in rows))


if __name__ == '__main__':
    main()
