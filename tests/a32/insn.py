"""Differential test of the A32 lifter: the game's own instructions as lifted C against Unicorn, one at a time.

Takes the instruction words that control flow reaches in the 32-bit ExeFS modules, samples distinct words per instruction form,
runs each from random state on both sides and compares R0-R14, NZCVQ, GE, FPSCR, D0-D31 and memory. Instructions that
change the PC, SVC, UDF and the counter are left out: a single step cannot compare them (tests/a32/boot.py runs the
game's start-up). --coverage lifts every distinct word and lists what the lifter rejects.

The game's instruction words go only to build/, which git ignores.

Usage: insn.py --exefs DIR [--words N] [--cases K] [--seed S] [--only MNEMONIC[,..]]
       insn.py --exefs DIR --coverage
"""
import argparse
import ctypes
import random
import struct
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path

import capstone
import unicorn as uc
from unicorn import arm_const as ac

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / 'recomp' / 'a32'), str(ROOT / 'recomp'), str(ROOT / 'tools')]
from check_content import GENERATED_MARKER  # noqa: E402
from discover import Code, writes_pc  # noqa: E402
from image import Nso32  # noqa: E402
from lift import Unsupported, cond, lift  # noqa: E402

BUF, SIZE = 0x20000000, 0x8000
CODE = BUF + SIZE // 2                 # literal loads read the random bytes around it
MODULES = ('main', 'subsdk0', 'sdk')
CFLAGS = ['-O2', '-std=gnu11', '-march=x86_64_v3', '-ffp-contract=off', '-fno-strict-aliasing', '-Wno-everything']


class Cpu32(ctypes.Structure):
    _fields_ = [('r', ctypes.c_uint32 * 16), ('N', ctypes.c_uint32), ('Z', ctypes.c_uint32), ('C', ctypes.c_uint32),
                ('V', ctypes.c_uint32), ('Q', ctypes.c_uint32), ('GE', ctypes.c_uint32), ('F', ctypes.c_uint32 * 4),
                ('fpscr', ctypes.c_uint32), ('tls_ro', ctypes.c_uint32), ('tls_rw', ctypes.c_uint32),
                ('ex_addr', ctypes.c_uint32), ('ex_size', ctypes.c_uint32), ('pad', ctypes.c_uint32),
                ('ex_val', ctypes.c_uint64), ('thread', ctypes.c_uint64), ('d', ctypes.c_uint64 * 32)]


HARNESS = '''
#define A32_KEEP(a) ((void)0)
#include "cpu32.h"
#include <immintrin.h>
_Static_assert(offsetof(Cpu32, u8) == %d, "Cpu32 mirror in insn.py");
void rt32_dispatch(Cpu32 *c) { (void)c; }
void rt32_svc(Cpu32 *c, uint32_t n) { (void)c; (void)n; }
void rt32_trap(Cpu32 *c, uint32_t pc, uint32_t w) { (void)c; (void)pc; (void)w; }
uint64_t rt32_counter(void) { return 0; }
void rt32_fpscr_write(Cpu32 *c, uint32_t v) {
    c->FN = v >> 31; c->FZ = v >> 30 & 1; c->FC = v >> 29 & 1; c->FV = v >> 28 & 1; c->fpscr = v & 0x07FFFFFF;
}
'''


def mnemonics():
    md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM | capstone.CS_MODE_V8)

    def name(w):
        x = next(md.disasm_lite((w if w >> 28 == 15 else w & 0x0FFFFFFF | 0xE0000000).to_bytes(4, 'little'), 0), None)
        return x[2] if x else '?'

    def text(w):
        x = next(md.disasm_lite(w.to_bytes(4, 'little'), 0), None)
        return f'{x[2]} {x[3]}' if x else '?'
    return name, text


def game_words(exefs):
    out = Counter()
    for m in MODULES:
        if (Path(exefs) / m).exists():
            code = Code(Nso32(str(Path(exefs) / m)))
            out.update(code.words[i] for i in range(code.n) if code.reached[i])
    return out


def single_step(w):
    """False for what one step cannot compare."""
    if w >> 28 != 15 and w >> 25 & 7 == 5 or writes_pc(w) or w >> 28 != 15 and w >> 24 & 15 == 15:
        return False
    if w & 0x0FF00FFF in (0x0C500F0E, 0x0C500F1E, 0x0C500F9E):          # the counter
        return False
    return w & 0x0FFF0FF0 != 0x01000000                                  # MRS sees the CPU mode


def form(w):
    """What tells encodings of one mnemonic apart: scalar VFP or NEON with its Q bit, the operand 2 and addressing form."""
    if w >> 28 == 15:
        return 'neon', w >> 23 & 1, w >> 6 & 1, w >> 4 & 1
    if w >> 26 & 3 == 3:
        return 'vfp', w >> 8 & 1
    if w >> 26 & 3 == 0 and not w >> 25 & 1:
        return 'reg', w >> 4 & 1, w >> 5 & 3 if not w >> 7 & 1 or not w >> 4 & 1 else 0, w >> 21 & 1 if w & 0x90 == 0x90 else 0
    return 'imm', w >> 25 & 1, w >> 24 & 1 and w >> 21 & 1


def is_mem(w):
    if w >> 28 == 15:
        return w >> 24 & 15 == 4
    k = w >> 25 & 7
    if k == 0:
        return w & 0x90 == 0x90 and (w >> 5 & 3 != 0 or w >> 24 & 1)
    return k == 2 or k == 3 and not w >> 4 & 1 or k == 4 or k == 6 and w >> 21 & 15 != 2


def rand_word(rng):
    return rng.choice((rng.getrandbits(32), rng.getrandbits(32), rng.getrandbits(8), 0, 1, 0xFFFFFFFF, 0x80000000,
                       0x7FFFFFFF, (1 << rng.randrange(32)) - 1))


SPECIAL_F = (0, 0x80000000, 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000, 0x7FC00000, 0x7FA12345, 0xFFC54321, 0x00000001,
             0x807FFFFF, 0x00800000, 0x7F7FFFFF, 0x4F000000, 0xCF000000, 0x3F000000, 0x3FC00000, 0xC0200000)


def rand_d(rng):
    k = rng.randrange(6)
    if k == 0:
        return rng.getrandbits(64)
    if k == 1:
        return rng.choice(SPECIAL_F) << 32 | rng.choice(SPECIAL_F)
    if k == 2:
        return struct.unpack('<Q', struct.pack('<d', rng.uniform(-1e5, 1e5)))[0]
    if k == 3:
        return rng.choice((0, 1 << 63, 0x7FF0000000000000, 0x7FF8000000000000, 0xFFF4000000000001, 1, 0x3FE0000000000000,
                           0xC1E0000000000000, 0x41EFFFFFFFE00000))
    if k == 4:                                                            # small lanes: counts, indices
        return int.from_bytes(bytes(rng.choice((0, 1, 7, 8, 31, 255, 248, 127, 128)) for _ in range(8)), 'little')
    return struct.unpack('<Q', struct.pack('<ff', rng.uniform(-300, 300), rng.uniform(-2, 2)))[0]


class Emu:
    REGS = [getattr(ac, f'UC_ARM_REG_R{i}') for i in range(13)] + [ac.UC_ARM_REG_SP, ac.UC_ARM_REG_LR]
    D = [getattr(ac, f'UC_ARM_REG_D{i}') for i in range(32)]

    def __init__(self):
        u = self.u = uc.Uc(uc.UC_ARCH_ARM, uc.UC_MODE_ARM)
        u.ctl_set_cpu_model(ac.UC_CPU_ARM_MAX)
        u.mem_map(BUF, SIZE)
        u.reg_write(ac.UC_ARM_REG_C1_C0_2, u.reg_read(ac.UC_ARM_REG_C1_C0_2) | 0xF << 20)
        u.reg_write(ac.UC_ARM_REG_FPEXC, 1 << 30)

    def run(self, mem, w, st):
        u = self.u
        u.mem_write(BUF, mem)
        u.mem_write(CODE, struct.pack('<I', w))
        u.ctl_remove_cache(CODE, CODE + 4)
        for reg, v in zip(self.REGS, st['r']):
            u.reg_write(reg, v)
        for reg, v in zip(self.D, st['d']):
            u.reg_write(reg, v)
        u.reg_write(ac.UC_ARM_REG_CPSR, st['cpsr'] | 0x1F)                # System mode
        for reg, v in zip(self.REGS[13:], st['r'][13:]):                  # SP and LR are banked: again in this mode
            u.reg_write(reg, v)
        u.reg_write(ac.UC_ARM_REG_FPSCR, st['fpscr'])
        u.reg_write(ac.UC_ARM_REG_C13_C0_3, st['tls'])
        u.emu_start(CODE, CODE + 4, count=1)
        cpsr, fpscr = u.reg_read(ac.UC_ARM_REG_CPSR), u.reg_read(ac.UC_ARM_REG_FPSCR)
        return {'r': [u.reg_read(x) for x in self.REGS], 'nzcvq': cpsr >> 27, 'ge': cpsr >> 16 & 15,
                'fpscr': fpscr & 0xFFF00000 & ~(1 << 27), 'd': [u.reg_read(x) for x in self.D],
                'mem': bytes(u.mem_read(BUF, SIZE))}


def build(words, out):
    out.mkdir(parents=True, exist_ok=True)
    src = [f'// {GENERATED_MARKER}: instruction tests from game code. Do not edit or commit.', '#include <stddef.h>',
           HARNESS % Cpu32.d.offset]
    for i, w in enumerate(words):
        k = cond(w)
        body = lift(w, CODE)
        src.append(f'static void t{i}(Cpu32 *c) {{ {f"if ({k}) {{ {body} }}" if k else body} }}')
    src.append(f'static const Fn32 fns[] = {{ {", ".join(f"t{i}" for i in range(len(words)))} }};')
    src.append('__declspec(dllexport) void run_one(int i, Cpu32 *c) { unsigned m = _mm_getcsr();\n'
               '    _mm_setcsr(0x1F80 | (c->fpscr >> 24 & 1 ? 0x8040 : 0)); fns[i](c); _mm_setcsr(m); }')
    (out / 'insn.c').write_text('\n'.join(src))
    cmd = [sys.executable, '-m', 'ziglang', 'cc', *CFLAGS, '-shared', '-I', str(ROOT / 'runtime' / 'a32'),
           str(out / 'insn.c'), '-o', str(out / 'insn.dll')]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stderr[:4000])
    return ctypes.CDLL(str(out / 'insn.dll'))


def coverage(words, name, text):
    bad = defaultdict(list)
    for w, n in words.items():
        if w >> 28 != 15 and w >> 25 & 7 == 5:
            continue
        try:
            lift(w, CODE)
        except Unsupported as e:
            bad[name(w), str(e), w >> 28 < 14].append((w, n))
    total = sum(words.values())
    sites = sum(n for v in bad.values() for _, n in v)
    print(f'{len(words)} distinct words, {total} sites; rejected: {sites} sites ({100 * sites / total:.4f} %)')
    for (m, why, conditional), v in sorted(bad.items(), key=lambda x: -sum(n for _, n in x[1])):
        print(f'  {sum(n for _, n in v):5} {m:14} {"conditional " if conditional else "":12} {why:24} e.g. {v[0][0]:08x} {text(v[0][0])}')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--exefs', required=True)
    ap.add_argument('--words', type=int, default=16, help='distinct words per instruction form')
    ap.add_argument('--cases', type=int, default=12, help='random states per word')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--only', default='')
    ap.add_argument('--coverage', action='store_true')
    args = ap.parse_args()
    name, text = mnemonics()
    words = game_words(args.exefs)
    if args.coverage:
        return coverage(words, name, text)

    rng = random.Random(args.seed)
    groups = defaultdict(list)
    for w in sorted(words):
        if single_step(w):
            groups[name(w), form(w)].append(w)
    pick, rejected = [], 0
    only = set(filter(None, args.only.split(',')))
    for (m, _), ws in sorted(groups.items()):
        if only and m not in only:
            continue
        for w in rng.sample(ws, min(args.words, len(ws))):
            try:
                lift(w, CODE)
                pick.append(w)
            except Unsupported:
                rejected += 1

    k32 = ctypes.windll.kernel32
    k32.VirtualAlloc.restype = ctypes.c_void_p
    k32.VirtualAlloc.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_uint32]
    if k32.VirtualAlloc(BUF, SIZE, 0x3000, 4) != BUF:
        sys.exit(f'cannot map {BUF:#x}')
    lib = build(pick, ROOT / 'build' / 'a32-test')
    emu = Emu()
    ran, faults, fails, shown = 0, 0, Counter(), Counter()
    for i, w in enumerate(pick):
        mem_op = is_mem(w)
        for _ in range(args.cases):
            st = {'r': [rand_word(rng) for _ in range(15)], 'd': [rand_d(rng) for _ in range(32)],
                  'cpsr': rng.getrandbits(5) << 27 | rng.getrandbits(4) << 16,
                  'fpscr': rng.choice((0, 0, 0, 0x03000000)) | rng.getrandbits(4) << 28, 'tls': rng.getrandbits(32)}
            if mem_op:
                if w & 15 != 15 and w >> 25 & 7 != 4:
                    st['r'][w & 15 if w & 15 < 15 else 0] = rng.randrange(0, 64)
                if w >> 16 & 15 != 15:
                    st['r'][w >> 16 & 15] = BUF + SIZE // 2 + rng.randrange(-256, 256) * 16
            mem = rng.randbytes(SIZE)
            c = Cpu32()
            c.r[:15] = st['r']
            c.d[:] = st['d']
            c.N, c.Z, c.C, c.V, c.Q = (st['cpsr'] >> b & 1 for b in (31, 30, 29, 28, 27))
            c.GE = st['cpsr'] >> 16 & 15
            c.F[:] = [st['fpscr'] >> b & 1 for b in (31, 30, 29, 28)]
            c.fpscr, c.tls_ro = st['fpscr'] & 0x0FFFFFFF, st['tls']
            try:
                want = emu.run(mem, w, st)
            except uc.UcError:                                            # an index out of the buffer
                faults += 1
                continue
            ctypes.memmove(BUF, mem, SIZE)
            ctypes.memmove(CODE, struct.pack('<I', w), 4)
            try:
                lib.run_one(i, ctypes.byref(c))
            except OSError as e:
                fails[name(w)] += 1
                print(f'{w:08x} {text(w)}: {e}')
                continue
            ran += 1
            got = {'r': list(c.r[:15]), 'nzcvq': c.N << 4 | c.Z << 3 | c.C << 2 | c.V << 1 | c.Q, 'ge': c.GE,
                   'fpscr': (c.F[0] << 31 | c.F[1] << 30 | c.F[2] << 29 | c.F[3] << 28 | c.fpscr) & 0xFFF00000 & ~(1 << 27),
                   'd': list(c.d), 'mem': ctypes.string_at(BUF, SIZE)}
            if got != want:
                m = name(w)
                fails[m] += 1
                shown[m] += 1
                if shown[m] <= 2:
                    diff = []
                    for key in ('r', 'd'):
                        diff += [f'{key}{j} {a:#x} want {b:#x}' for j, (a, b) in enumerate(zip(got[key], want[key])) if a != b]
                    diff += [f'{key} {got[key]:#x} want {want[key]:#x}' for key in ('nzcvq', 'ge', 'fpscr') if got[key] != want[key]]
                    if got['mem'] != want['mem']:
                        diff.append('memory')
                    print(f'{w:08x} {text(w)}: {"; ".join(diff[:4])}\n    fpscr {st["fpscr"]:#x} '
                          f'n {st["d"][(w >> 7 & 1) << 4 | w >> 16 & 15]:#x} m {st["d"][(w >> 5 & 1) << 4 | w & 15]:#x}')
    print(f'{len(pick)} words of {len(groups)} instruction forms, {ran} cases ran, {faults} faulted in Unicorn, {rejected} words '
          f'rejected by the lifter; {sum(fails.values())} failures {dict(fails)}')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
