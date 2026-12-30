"""Function and code discovery for A32 modules.

.text mixes instructions with literal pools and switch tables, so a linear sweep would lift data. Code is what control
flow reaches from the module's code pointers. Reached code yields more starts: BL targets, function addresses built as
`ldr r, [pc, #lit]; add r, pc, r`, and branch targets in another function. A function is [start, next start).

Switches have one compiler idiom:
    cmp i, #n; bhi default; add t, pc, #k; ldr x, [t, i, lsl #2]; ...; add pc, t, x
with table entries relative to t. A table ends before the first code it points to, and at the cmp's bound when that is
found (the cmp may test one value only, `cmp i, #7; beq`, so the bound is an upper limit, not a count).

The division helpers enter an unrolled loop of 32 steps by the shift count, here with three instructions a step:
    add ip, pc, #k; sub ip, ip, n, lsl #2; sub ip, ip, n, lsl #3; ...; bx ip
"""
from bisect import bisect_right

PAD = 0xD4D4D4D4       # the linker's filler between PLT stubs
COND_AL = 14


def ror(v, n):
    n &= 31
    return ((v >> n) | (v << (32 - n))) & 0xFFFFFFFF if n else v


def imm12(w):
    return ror(w & 0xFF, (w >> 8 & 15) * 2)


def sext(v, bits):
    return v - (1 << bits) if v >> (bits - 1) & 1 else v


def branch_target(w, pc):
    return (pc + 8 + sext(w & 0xFFFFFF, 24) * 4) & 0xFFFFFFFF


def writes_pc(w):
    """How the word at hand changes the PC other than by B/BL: None or 'ret', 'bx', 'blx', 'alu', 'ldr', 'ldm', 'undef'.
    The divide, multiply and MSR/hint encodings keep 15 in the field that Rd has elsewhere."""
    if w >> 28 == 15:
        return None
    if w & 0x0FFFFFF0 == 0x012FFF10:
        return 'ret' if w & 15 == 14 else 'bx'
    if w & 0x0FFFFFF0 == 0x012FFF30:
        return 'blx'
    if w & 0x0FF000F0 == 0x07F000F0:
        return 'undef'
    if w & 0x0E108000 == 0x08108000:
        return 'ret' if w >> 16 & 15 == 13 else 'ldm'
    if w & 0x0FFFFFFF == 0x049DF004:            # pop {pc}
        return 'ret'
    if w & 0x0C50F000 == 0x0410F000 and not (w >> 25 & 1 and w >> 4 & 1):
        return 'ldr'
    if w & 0x0C00F000 == 0x0000F000:
        op = w >> 21 & 15
        if 8 <= op <= 11:                       # TST..CMN with S, or MOVW/MSR/hints/misc without
            return None
        if not w >> 25 & 1 and w & 0x90 == 0x90:   # multiplies and extra loads/stores
            return None
        return 'ret' if w & 0x0FFFFFFF == 0x01A0F00E else 'alu'
    return None


class Code:
    """starts: sorted function starts; reached: set-like bytearray per word; tables: {add pc address: [targets]}."""

    def __init__(self, nso):
        self.nso = nso
        self.lo, size = nso.text
        self.n = size // 4
        self.words = memoryview(bytes(nso.image[self.lo:self.lo + self.n * 4])).cast('I')
        self.reached = bytearray(self.n)
        self.tables = {}
        self.odd = []               # (address, kind): indirect flow no idiom explains
        self.bad_targets = []       # (from, to): direct branches out of .text or into filler
        self._run()

    def word(self, a):
        return self.words[(a - self.lo) >> 2]

    def literal(self, a):
        return self.nso.u32(a) if a + 4 <= self.nso.size else None

    def _run(self):
        starts = set(self.nso.code_pointers())
        work = sorted(starts, reverse=True)
        jumps = []
        while work:
            self._walk(work.pop(), starts, work, jumps)
        # A direct branch into another function makes its target a start, until none crosses.
        while True:
            order = sorted(starts)
            new = set()
            for a, t in jumps:
                if t not in starts and bisect_right(order, a) != bisect_right(order, t):
                    new.add(t)
            if not new:
                break
            starts |= new
        self.starts = [s for s in order if self.reached[(s - self.lo) >> 2]]

    def _walk(self, start, starts, work, jumps):
        reached, words, lo = self.reached, self.words, self.lo
        stack = [start]

        def call(t, a):
            if not self.nso.in_text(t) or self.word(t) == PAD:
                self.bad_targets.append((a, t))
            elif t not in starts:
                starts.add(t)
                work.append(t)

        while stack:
            a = stack.pop()
            while True:
                i = (a - lo) >> 2
                if not 0 <= i < self.n or reached[i]:
                    break
                w = words[i]
                if w == PAD:
                    self.bad_targets.append((a, a))
                    break
                reached[i] = 1
                cond = w >> 28
                if cond != 15 and w >> 25 & 7 == 5:
                    t = branch_target(w, a)
                    if w >> 24 & 1:
                        call(t, a)
                    elif not self.nso.in_text(t) or self.word(t) == PAD:
                        self.bad_targets.append((a, t))
                    else:
                        jumps.append((a, t))
                        stack.append(t)
                        if cond == COND_AL:
                            break
                    a += 4
                    continue
                if w & 0x0FFF0FF0 == 0x008F0000 and cond == COND_AL:      # add rd, pc, rm
                    t = self._pc_relative(a, w & 15)
                    if t is not None and t % 4 == 0 and self.nso.in_text(t) and t not in starts \
                            and self._looks_like_code(t):
                        call(t, a)
                kind = writes_pc(w)
                if kind == 'alu':
                    targets = self._switch(a, w, jumps)
                    if targets is None:
                        self.odd.append((a, kind))
                    else:
                        self.tables[a] = targets
                        for t in set(targets):
                            jumps.append((a, t))
                            stack.append(t)
                elif kind == 'bx':
                    ladder = self._ladder(a, w & 15)
                    if ladder:
                        self.tables[a] = ladder
                        for t in ladder:
                            jumps.append((a, t))
                            stack.append(t)
                    elif ladder is not None:
                        self.odd.append((a, kind))
                elif kind in ('ldm', 'ldr') and not self._plt(a):
                    self.odd.append((a, kind))
                if kind and kind != 'blx' and cond == COND_AL:
                    break
                a += 4

    def _plt(self, a):
        """The `ldr pc, [ip, #slot]!` of a PLT stub, or of the PLT header (lr)."""
        w = self.word(a)
        return w & 0xFFFFF000 in (0xE5BCF000, 0xE5BEF000)

    def _looks_like_code(self, t):
        w = self.word(t)
        return w != PAD and w >> 28 in (14, 15) and w >> 24 != 0xFF

    def _pc_relative(self, a, reg):
        """Value of `add rd, pc, reg` at a, when reg is a literal loaded shortly before."""
        for b in range(a - 4, max(a - 4 * 24, self.lo) - 1, -4):
            w = self.word(b)
            if w & 0xFF7F0000 == 0xE51F0000 and w >> 12 & 15 == reg:
                v = self.literal(b + 8 + (w & 0xFFF if w >> 23 & 1 else -(w & 0xFFF)))
                return None if v is None else (a + 8 + v) & 0xFFFFFFFF
        return None

    def _ladder(self, a, reg):
        """Entries of the unrolled loop that `bx reg` at a jumps into; [] when reg is made from the PC in another way,
        None when it is not made from the PC."""
        step = 0
        for b in range(a - 4, max(a - 4 * 8, self.lo) - 1, -4):
            w = self.word(b)
            if w & 0xFFFFF000 == 0xE28F0000 | reg << 12:            # add reg, pc, #k
                top = b + 8 + imm12(w)
                if not step or step % 4:
                    return []
                out = [top - step * n for n in range(32)]
                return out if all(self.nso.in_text(t) for t in out) else []
            if w & 0xFFFFF070 == 0xE0400000 | reg << 16 | reg << 12:   # sub reg, reg, n, lsl #s
                step += 1 << (w >> 7 & 31)
        return None

    def _switch(self, a, w, jumps):
        if w & 0x0FE00FF0 != 0x00800000:           # add pc, rn, rm without shift
            return None
        pair = {w >> 16 & 15, w & 15}
        load = None
        for b in range(a - 4, max(a - 4 * 40, self.lo) - 1, -4):
            v = self.word(b)
            if v & 0x0FF00FF0 == 0x07900100 and {v >> 16 & 15, v >> 12 & 15} == pair:
                load = (b, v >> 16 & 15, v & 15)
                break
        if not load:
            return None
        base = None
        for b in range(load[0] - 4, max(load[0] - 4 * 40, self.lo) - 1, -4):
            v = self.word(b)
            if v & 0xFFFFF000 == 0xE28F0000 | load[1] << 12:
                base = b + 8 + imm12(v)
                break
            if v & 0xFFFFF000 == 0xE24F0000 | load[1] << 12:
                base = b + 8 - imm12(v)
                break
        if base is None:
            return None
        bound = None
        b = load[0]
        for _ in range(40):
            v = self.word(b - 4) if b > self.lo else PAD
            if v == PAD or v >> 28 == COND_AL and (v & 0x0F000000 == 0x0A000000 or writes_pc(v) not in (None, 'blx')):
                b = next((x for x, t in reversed(jumps) if t == b), None)   # not reached from above, but from here
                if b is None:
                    break
                continue
            b -= 4
            if v & 0x0FFFF000 == 0x03500000 | load[2] << 16:
                bound = imm12(v) + 1
                break
            if v >> 28 != 15 and v & 0x0C00F000 == load[2] << 12 and not 8 <= v >> 21 & 15 <= 11:
                break                               # the index was computed here: a cmp above is on another value
        out, end = [], self.lo + 4 * self.n
        p = base
        while p < end and (bound is None or len(out) < bound):
            t = (base + self.literal(p)) & 0xFFFFFFFF
            if t % 4 or not self.nso.in_text(t):
                break
            if t > base:
                end = min(end, t)
            out.append(t)
            p += 4
        return out or None

    def function_end(self, i):
        return self.starts[i + 1] if i + 1 < len(self.starts) else self.lo + 4 * self.n


if __name__ == '__main__':
    import sys
    import time
    from collections import Counter
    from image import Nso32
    for p in sys.argv[1:]:
        t0 = time.time()
        c = Code(Nso32(p))
        print(f'{p}: {len(c.starts)} functions, {sum(c.reached)} of {c.n} words are code, {len(c.tables)} switches, '
              f'unexplained {dict(Counter(k for _, k in c.odd))}, bad targets {len(c.bad_targets)}, '
              f'{time.time() - t0:.1f} s')
        print('  ', [(hex(a), k) for a, k in c.odd[:12]], [(hex(a), hex(b)) for a, b in c.bad_targets[:8]])
