"""The game's start-up as lifted C against the original ARM code in Unicorn.

Runs nn::init::Start with every module's static constructors on both sides, up to the first OS service the guest asks
for, and compares the modules' memory. tests/a32/insn.py checks single instructions; this checks what it cannot: control
flow, calls, switch tables, linking and the image layout.

The SVC answers below repeat runtime/a32/kernel32.c (one thread). Words that hold time or a host function's address may differ; they
are listed, and the test fails when more than --allow words do.

Usage: boot.py [--gen generated/pikmin3] [--exe build/pikmin3/alph.exe]
"""
import argparse
import re
import struct
import subprocess
import sys
from pathlib import Path

import unicorn as uc
from unicorn import arm_const as ac

ROOT = Path(__file__).resolve().parents[2]
STUB, TLS, STACK, STACK_SIZE, HEAP = 0x01000000, 0x01800000, 0x01C00000, 0x200000, 0x80000000
R = [getattr(ac, f'UC_ARM_REG_R{i}') for i in range(13)] + [ac.UC_ARM_REG_SP, ac.UC_ARM_REG_LR, ac.UC_ARM_REG_PC]


def layout(gen):
    text = (gen / 'layout.h').read_text()
    start = int(re.search(r'SYM_START (0x[0-9a-f]+)', text)[1], 16)
    rows = re.findall(r'X\((\w+), ([^)]*)\)', text)
    mods = [(n, *(int(v.strip().rstrip('u'), 16) for v in rest.split(','))) for n, rest in rows if ',' in rest]
    return start, mods


class Guest:
    def __init__(self, gen):
        self.start, self.mods = layout(gen)
        u = self.u = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_ARM)
        u.ctl_set_cpu_model(ac.UC_CPU_ARM_MAX)
        for name, base, size, *_ in self.mods:
            u.mem_map(base, size)
            u.mem_write(base, (gen / f'{name}.img').read_bytes())
        u.mem_map(STUB, 0x1000)
        u.mem_map(TLS, 0x20000)
        u.mem_map(STACK, STACK_SIZE)
        u.reg_write(ac.UC_ARM_REG_C1_C0_2, u.reg_read(ac.UC_ARM_REG_C1_C0_2) | 0xF << 20)
        u.reg_write(ac.UC_ARM_REG_FPEXC, 1 << 30)
        u.reg_write(ac.UC_ARM_REG_CPSR, 0x1F)
        u.reg_write(ac.UC_ARM_REG_C13_C0_3, TLS)
        # run_inits: str lr, [pc, #...]; ldr ip, =init; blx ip; ... ; ldr pc, saved lr. No guest stack is used.
        inits, words = [m[6] for m in self.mods], []
        pool = 8 + 2 * len(inits)
        words.append(0xE58FE000 | pool * 4 - 8)
        for i in range(len(inits)):
            at = 4 * len(words)
            words += [0xE59FC000 | (pool + 1 + i) * 4 - at - 8, 0xE12FFF3C]
        words.append(0xE59FF000 | pool * 4 - 4 * len(words) - 8)
        words += [0] * (pool + 1 - len(words)) + inits
        u.mem_write(STUB, struct.pack(f'<{len(words)}I', *words))
        u.hook_add(uc.UC_HOOK_INTR, self.svc)
        self.count, self.stop, self.heap, self.event = 0, None, 0, 0x8002

    def query(self, a):
        r = []
        for _, base, size, text, ro, data, *_ in self.mods:
            r += [(base, base + (text + 0xFFF & ~0xFFF), 3, 5), (base + ro, base + data, 3, 1), (base + data, base + size, 4, 3)]
        r += [(TLS, TLS + 0x20000, 12, 3), (STACK, STACK + STACK_SIZE, 11, 3)]
        if self.heap:
            r.append((HEAP, HEAP + self.heap, 5, 3))
        for s, e, state, perm in r:
            if s <= a < e:
                return struct.pack('<QQ6I', s, e - s, state, 0, perm, 0, 0, 0)
        lo = max([e for _, e, *_ in r if e <= a] + [0])
        hi = min([s for s, *_ in r if s > a] + [1 << 32])
        return struct.pack('<QQ6I', lo, hi - lo, 0, 0, 0, 0, 0, 0)

    def svc(self, u, intno, _):
        r = [u.reg_read(x) for x in R]
        n = struct.unpack('<I', u.mem_read(r[15] - 4, 4))[0] & 0xFFFFFF
        if intno != 2:
            self.stop = f'exception {intno} at {r[15]:#x}'
            return u.emu_stop()
        self.count += 1
        out = {0: 0}
        if n == 0x01:
            u.mem_map(HEAP, r[1])
            self.heap, out[1] = r[1], HEAP
        elif n == 0x06:
            u.mem_write(r[0], self.query(r[2]))
            out[1] = 0
        elif n == 0x0C:
            out[1] = 44
        elif n == 0x0E:
            out.update({1: 0, 2: 7, 3: 0})
        elif n in (0x1B, 0x1D):
            u.mem_write(r[0], bytes(4))
            out = {0: 0} if n == 0x1B else {}
        elif n == 0x25:
            out.update({1: 1, 2: 0})
        elif n == 0x29:
            sub = r[3] << 32 | r[0]
            v = {0: 7, 1: 0xFFFFFFF000000000, 2: 0, 3: 0, 4: HEAP, 5: 0x70000000, 6: 0x76000000, 21: 0x76000000,
                 7: 0x06000000 + self.heap, 22: 0x06000000 + self.heap, 8: 0, 11: 0x9E3779B97F4A7C15 * (sub + 1) % (1 << 64),
                 12: 0x200000, 13: 0xFFE00000, 14: 0x40000000, 15: 0x20000000, 16: 0, 17: 0, 18: 0x0100F4C009322000}.get(r[1])
            out = {0: 0xF001, 1: 0, 2: 0} if v is None else {0: 0, 1: v & 0xFFFFFFFF, 2: v >> 32}
        elif n == 0x45:
            out.update({1: self.event, 2: self.event + 1})
            self.event += 2
        elif n not in (0x02, 0x03, 0x0B, 0x0D, 0x0F, 0x10, 0x11, 0x12, 0x16, 0x1A):
            self.stop = f'SVC {n:#x}'
            return u.emu_stop()
        for i, v in out.items():
            u.reg_write(R[i], v)

    def run(self):
        u = self.u
        for i, v in {0: 0x8001, 1: 0, 2: STUB, 3: STUB + 0x800, 13: STACK + STACK_SIZE, 14: STUB + 0xFFC}.items():
            u.reg_write(R[i], v)
        try:
            u.emu_start(self.start, STUB + 0xFFC)
        except uc.UcError as e:
            self.stop = f'{e} at {u.reg_read(ac.UC_ARM_REG_PC):#x}'


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--gen', type=Path, default=ROOT / 'generated' / 'pikmin3')
    ap.add_argument('--exe', type=Path, default=ROOT / 'build' / 'pikmin3' / 'alph.exe')
    ap.add_argument('--allow', type=int, default=8, help='differing words accepted (default 8)')
    args = ap.parse_args()
    out = ROOT / 'build' / 'a32-test'
    out.mkdir(parents=True, exist_ok=True)
    for old in out.glob('*.mem'):
        old.unlink()
    r = subprocess.run([str(args.exe), str(args.gen), '--bare', '--dump', str(out)], capture_output=True, text=True, timeout=300)
    native = re.search(r'STOP: (.*)', r.stderr)
    count = int(re.search(r'(\d+) SVCs\n?\s*$', r.stderr)[1])
    g = Guest(args.gen)
    g.run()
    print(f'lifted:  {count} SVCs, stopped at {native[1] if native else "?"}')
    print(f'Unicorn: {g.count} SVCs, stopped at {g.stop}')
    differ, written = [], 0
    for name, base, size, *_ in g.mods:
        a, b = (out / f'{name}.mem').read_bytes(), bytes(g.u.mem_read(base, size))
        image = (args.gen / f'{name}.img').read_bytes()
        wa, wb, wi = (memoryview(x).cast('I') for x in (a, b, image))
        written += sum(1 for x, y in zip(wb, wi) if x != y)
        if a != b:
            differ += [(name, 4 * i, x, y) for i, (x, y) in enumerate(zip(wa, wb)) if x != y]
    print(f'{written} words written by start-up; {len(differ)} differ')
    for name, off, x, y in differ[:20]:
        print(f'  {name}+{off:#x}: lifted {x:#010x}, Unicorn {y:#010x}')
    ok = len(differ) <= args.allow and written > 1000 and count == g.count
    print('OK' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
