"""One A32 instruction to C statements over Cpu32 (runtime/a32/cpu32.h).

lift(word, pc) returns the statements of the instruction without its condition; cond(word) gives the condition as a C
expression, or None for always. Control flow is the caller's (recomp/a32/gen.py): an instruction that loads or computes
the PC stores it to c->r[15] and nothing more. Unsupported is raised for encodings not handled.
"""
from discover import imm12


class Unsupported(Exception):
    pass


CONDS = ('c->Z', '!c->Z', 'c->C', '!c->C', 'c->N', '!c->N', 'c->V', '!c->V', '(c->C && !c->Z)', '(!c->C || c->Z)',
         '(c->N == c->V)', '(c->N != c->V)', '(!c->Z && c->N == c->V)', '(c->Z || c->N != c->V)')
SHIFTS = ('lsl', 'lsr', 'asr', 'ror')


def cond(w):
    k = w >> 28
    return CONDS[k] if k < 14 else None


def hx(v):
    return f'{v & 0xFFFFFFFF:#x}u'


def F(w, lo, n=1):
    return w >> lo & (1 << n) - 1


def no(why):
    raise Unsupported(why)


def fp_imm(i8, dbl):
    """VFPExpandImm: sign, exponent NOT(b6):b6...b6:i8<5:4>, fraction i8<3:0>."""
    sign, b6, low = i8 >> 7, i8 >> 6 & 1, i8 & 63
    if dbl:
        return sign << 63 | ((1 - b6) << 10 | b6 * 0xFF << 2) << 52 | low << 48
    return sign << 31 | ((1 - b6) << 7 | b6 * 0x1F << 2) << 23 | low << 19


class Lift:
    def __init__(self, pc):
        self.pc = pc

    def r(self, n):
        return hx(self.pc + 8) if n == 15 else f'c->r[{n}]'

    @staticmethod
    def setr(rd, e):
        return f'c->r[{rd}] = {e};'

    # ---- operand 2 ----
    def shift_imm(self, w):
        """(value, carry-out expression or None) of Rm with an immediate shift."""
        rm, ty, n = self.r(w & 15), F(w, 5, 2), F(w, 7, 5)
        if ty == 0:
            return (rm, None) if n == 0 else (f'({rm} << {n})', f'({rm} >> {32 - n} & 1)')
        if ty == 1:
            return ('0u', f'({rm} >> 31)') if n == 0 else (f'({rm} >> {n})', f'({rm} >> {n - 1} & 1)')
        if ty == 2:
            n = n or 32
            return f'(uint32_t)((int32_t){rm} >> {min(n, 31)})', f'({rm} >> {n - 1} & 1)'
        if n == 0:                                               # RRX
            return f'(c->C << 31 | {rm} >> 1)', f'({rm} & 1)'
        return f'ror32({rm}, {n})', f'({rm} >> {n - 1} & 1)'

    def op2(self, w, carry):
        """(prelude, value, carry-out or None)."""
        if F(w, 25):
            v = imm12(w)
            return '', hx(v), f'{v >> 31}u' if carry and F(w, 8, 4) else None
        if not F(w, 4):
            v, co = self.shift_imm(w)
            return '', v, co if carry else None
        rm, rs, ty = self.r(w & 15), self.r(F(w, 8, 4)), SHIFTS[F(w, 5, 2)]
        if carry:
            return f'uint32_t co = c->C, o = {ty}_rc({rm}, {rs}, &co); ', 'o', 'co'
        return '', f'ror32({rm}, {rs})' if ty == 'ror' else f'{ty}_r({rm}, {rs})', None

    # ---- entry ----
    def lift(self, w):
        if w >> 28 == 15:
            return self.uncond(w)
        k = F(w, 25, 3)
        if k in (0, 1):
            return self.dp_misc(w)
        if k == 2 or k == 3 and not F(w, 4):
            return self.ldst(w)
        if k == 3:
            return self.media(w)
        if k == 4:
            return self.ldm(w)
        if k == 6 or k == 7 and not F(w, 24):
            return self.coproc(w)
        if k == 7:
            return f'rt32_svc(c, {hx(w & 0xFFFFFF)});'
        raise Unsupported('branch')

    def dp_misc(self, w):
        op, S = F(w, 21, 4), F(w, 20)
        if not F(w, 25):
            if F(w, 4) and F(w, 7):
                if F(w, 5, 2):
                    return self.ldst_extra(w)
                return self.excl(w) if F(w, 24) else self.mul(w)
            if 8 <= op <= 11 and not S:
                return self.misc(w)
        elif 8 <= op <= 11 and not S:
            rd = F(w, 12, 4)
            if op == 8:                                          # MOVW
                return self.setr(rd, hx(F(w, 16, 4) << 12 | w & 0xFFF))
            if op == 10:                                         # MOVT
                return f'c->r[{rd}] = (c->r[{rd}] & 0xffffu) | {hx((F(w, 16, 4) << 12 | w & 0xFFF) << 16)};'
            if op == 9 and F(w, 16, 4) == 0:
                return ';'                                       # NOP, YIELD, WFE, WFI, SEV
            if op == 9 and rd == 15 and F(w, 16, 4) & 8:
                return self.msr(hx(imm12(w)))
            raise Unsupported('msr imm')
        rd, a = F(w, 12, 4), self.r(F(w, 16, 4))
        logical = op in (0, 1, 8, 9, 12, 13, 14, 15)
        pre, b, co = self.op2(w, S and logical)
        if S and rd == 15 and not 8 <= op <= 11:
            raise Unsupported('exception return')
        if logical:
            e = {0: f'{a} & {b}', 8: f'{a} & {b}', 1: f'{a} ^ {b}', 9: f'{a} ^ {b}', 12: f'{a} | {b}', 13: b,
                 14: f'{a} & ~{b}', 15: f'~{b}'}[op]
            if not S:
                return self.setr(rd, e)
            # Everything is read before anything is written: rd may be an operand, and C the shift's carry in.
            s = f'{pre}uint32_t v = {e}' + (f', k = {co}' if co else '') + ';'
            s += '' if op in (8, 9) else f' c->r[{rd}] = v;'
            return f'{{ {s} c->N = v >> 31; c->Z = !v;' + (' c->C = k;' if co else '') + ' }'
        if S:
            x, y, ci = {2: (a, f'~{b}', '1u'), 10: (a, f'~{b}', '1u'), 3: (b, f'~{a}', '1u'), 4: (a, b, '0u'),
                        11: (a, b, '0u'), 5: (a, b, 'c->C'), 6: (a, f'~{b}', 'c->C'), 7: (b, f'~{a}', 'c->C')}[op]
            call = f'addc(c, {x}, {y}, {ci})'
            return f'{call};' if op in (10, 11) else self.setr(rd, call)
        return self.setr(rd, {2: f'{a} - {b}', 3: f'{b} - {a}', 4: f'{a} + {b}', 5: f'{a} + {b} + c->C',
                              6: f'{a} - {b} - !c->C', 7: f'{b} - {a} - !c->C'}[op])

    @staticmethod
    def msr(v):
        return f'{{ uint32_t v = {v}; c->N = v >> 31; c->Z = v >> 30 & 1; c->C = v >> 29 & 1; c->V = v >> 28 & 1; ' \
               'c->Q = v >> 27 & 1; }'

    def misc(self, w):
        op, op2 = F(w, 21, 2), F(w, 4, 4)
        rd, rn, rm, rs = F(w, 12, 4), F(w, 16, 4), self.r(w & 15), F(w, 8, 4)
        if op2 == 0 and F(w, 9) == 0:
            if op == 0:                                          # MRS
                return self.setr(rd, 'c->N << 31 | c->Z << 30 | c->C << 29 | c->V << 28 | c->Q << 27 | c->GE << 16 | 0x10u')
            if op == 1 and F(w, 18, 2) == 2:
                return self.msr(rm)
        if op2 == 4 and rs in (0, 2) and op < 3:                 # CRC32, CRC32C
            poly = '0x82F63B78u' if rs else '0xEDB88320u'
            v = (f'({rm} & 0xffu)', f'({rm} & 0xffffu)', rm)[op]
            return self.setr(rd, f'crc32_step({self.r(rn)}, {v}, {1 << op}, {poly})')
        if op2 == 1 and op == 3:
            return self.setr(rd, f'clz32({rm})')
        if op2 in (1, 3) and op == 1:
            return self.setr(15, rm)                             # BX, BLX: the caller adds LR and the jump
        if op2 == 5:                                             # QADD, QSUB, QDADD, QDSUB
            a, b = f'(int64_t)(int32_t){rm}', f'(int64_t)(int32_t){self.r(rn)}'
            if op & 2:
                b = f'(int64_t)(int32_t)ssatq(c, 2 * {b}, 32)'
            return self.setr(rd, f'ssatq(c, {a} {"-" if op & 1 else "+"} {b}, 32)')
        if op2 & 9 == 8:                                         # halfword multiplies: Rd is bits 19:16, Ra 15:12
            def half(v, top):
                return f'(int32_t)(int16_t)({v} >> 16)' if top else f'(int32_t)(int16_t){v}'
            m, d, acc = half(self.r(rs), F(w, 6)), rn, rd
            if op == 1:                                          # SMLAWy, SMULWy
                p = f'(uint32_t)((int64_t)(int32_t){rm} * {m} >> 16)'
                return self.setr(d, p if F(w, 5) else f'addq(c, {p}, {self.r(acc)})')
            p = f'(uint32_t)({half(rm, F(w, 5))} * {m})'
            if op == 0:
                return self.setr(d, f'addq(c, {p}, {self.r(acc)})')
            if op == 3:
                return self.setr(d, p)
            return f'{{ uint64_t v = ((uint64_t)c->r[{d}] << 32 | c->r[{acc}]) + (uint64_t)(int64_t)(int32_t){p}; ' \
                   f'c->r[{acc}] = (uint32_t)v; c->r[{d}] = (uint32_t)(v >> 32); }}'
        raise Unsupported('misc')

    def mul(self, w):
        if 15 in (F(w, 16, 4), F(w, 8, 4), F(w, 0, 4)) or F(w, 21, 3) and F(w, 12, 4) == 15:
            raise Unsupported('multiply with PC')                 # unpredictable: only literal data looks like it
        op, S = F(w, 21, 3), F(w, 20)
        d, a, s, m = F(w, 16, 4), F(w, 12, 4), self.r(F(w, 8, 4)), self.r(w & 15)
        split = f'c->r[{a}] = (uint32_t)v; c->r[{d}] = (uint32_t)(v >> 32);'
        if op == 2:                                              # UMAAL
            return f'{{ uint64_t v = (uint64_t){m} * {s} + {self.r(a)} + {self.r(d)}; {split} }}'
        if op < 4:
            e = {0: f'{m} * {s}', 1: f'{m} * {s} + {self.r(a)}', 3: f'{self.r(a)} - {m} * {s}'}[op]
            return self.setr(d, e) if not S else f'{{ uint32_t v = {e}; c->r[{d}] = v; c->N = v >> 31; c->Z = !v; }}'
        e = f'(uint64_t)((int64_t)(int32_t){m} * (int32_t){s})' if op & 2 else f'(uint64_t){m} * {s}'
        if op & 1:
            e += f' + ((uint64_t)c->r[{d}] << 32 | c->r[{a}])'
        return f'{{ uint64_t v = {e}; {split}{" c->N = (uint32_t)(v >> 63); c->Z = !v;" if S else ""} }}'

    # ---- loads and stores ----
    def address(self, w, off):
        """(prelude, address, writeback) for the P/U/W addressing of a load or store at Rn."""
        rn, up, pre, wb = F(w, 16, 4), F(w, 23), F(w, 24), F(w, 21)
        moved = self.r(rn) if off == '0x0u' else f'{self.r(rn)} {"+" if up else "-"} {off}'
        if pre and not wb:
            return '', moved, ''
        if rn == 15:
            raise Unsupported('pc writeback')
        if pre:
            return f'uint32_t a = {moved}; ', 'a', f' c->r[{rn}] = a;'
        return f'uint32_t a = c->r[{rn}], n = {moved}; ', 'a', f' c->r[{rn}] = n;'

    @staticmethod
    def load(pre, wb, rt, e):
        """The base is written back first, so that Rt wins when it is also Rn."""
        return f'{{ {pre}uint32_t v = {e};{wb} c->r[{rt}] = v; }}' if wb else f'c->r[{rt}] = {e};'

    @staticmethod
    def store(pre, wb, e):
        return f'{{ {pre}{e};{wb} }}' if wb else f'{e};'

    def ldst(self, w):
        if F(w, 24) == 0 and F(w, 21):
            raise Unsupported('unprivileged access')
        pre, a, wb = self.address(w, self.shift_imm(w)[0] if F(w, 25) else hx(w & 0xFFF))
        rt, byte = F(w, 12, 4), F(w, 22)
        t = 'u8' if byte else 'u32'
        if F(w, 20):
            return self.load(pre, wb, rt, f'ld_{t}({a})')
        return self.store(pre, wb, f'st_{t}({a}, {"(uint8_t)" if byte else ""}{self.r(rt)})')

    def ldst_extra(self, w):
        if F(w, 24) == 0 and F(w, 21):
            raise Unsupported('unprivileged access')
        pre, a, wb = self.address(w, hx(F(w, 8, 4) << 4 | w & 15) if F(w, 22) else self.r(w & 15))
        rt, op = F(w, 12, 4), F(w, 5, 2)
        if F(w, 20):
            return self.load(pre, wb, rt, {1: f'ld_u16({a})', 2: f'(uint32_t)(int32_t)ld_s8({a})',
                                           3: f'(uint32_t)(int32_t)ld_s16({a})'}[op])
        if op == 1:
            return self.store(pre, wb, f'st_u16({a}, (uint16_t){self.r(rt)})')
        if rt & 1 or rt == 14:
            raise Unsupported('ldrd/strd register')
        if op == 3:
            return self.store(pre, wb, f'st_u64({a}, (uint64_t){self.r(rt + 1)} << 32 | {self.r(rt)})')
        return f'{{ {pre}uint64_t v = ld_u64({a});{wb} c->r[{rt}] = (uint32_t)v; c->r[{rt + 1}] = (uint32_t)(v >> 32); }}'

    def excl(self, w):
        """LDREX, STREX, LDAEX, STLEX, LDA, STL and their sizes. All are sequentially consistent here."""
        t = ('u32', 'u64', 'u8', 'u16')[F(w, 21, 2)]
        ct = f'uint{t[1:]}_t'
        mode, load = F(w, 8, 2), F(w, 20)
        a, rt, rd = self.r(F(w, 16, 4)), w & 15, F(w, 12, 4)
        if not F(w, 23):
            raise Unsupported('swp')
        if t == 'u64' and (rd if load else rt) & 1:
            raise Unsupported('exclusive register pair')
        if mode == 0:                                            # LDA, STL: no monitor
            if t == 'u64':
                raise Unsupported('lda size')
            p = f'({ct} *)(uintptr_t){a}'
            if load:
                return self.setr(rd, f'__atomic_load_n({p}, __ATOMIC_SEQ_CST)')
            return f'A32_KEEP({a}); __atomic_store_n({p}, ({ct}){self.r(rt)}, __ATOMIC_SEQ_CST);'
        if load:
            if t == 'u64':
                return f'{{ uint64_t v = ldex_u64(c, {a}); c->r[{rd}] = (uint32_t)v; ' \
                       f'c->r[{rd + 1}] = (uint32_t)(v >> 32); }}'
            return self.setr(rd, f'ldex_{t}(c, {a})')
        v = f'(uint64_t){self.r(rt + 1)} << 32 | {self.r(rt)}' if t == 'u64' else f'({ct}){self.r(rt)}'
        return self.setr(rd, f'stex_{t}(c, {a}, {v})')

    def ldm(self, w):
        rn, regs, load = F(w, 16, 4), [i for i in range(16) if w >> i & 1], F(w, 20)
        if F(w, 22) or not regs or rn == 15:
            raise Unsupported('ldm')
        size, up, before = 4 * len(regs), F(w, 23), F(w, 24)
        low = (4 if before else 0) if up else (-size if before else 4 - size)
        s = f'uint32_t a = c->r[{rn}]{f" + {hx(low)}" if low else ""};'
        wb = f' c->r[{rn}] {"+" if up else "-"}= {size}u;' if F(w, 21) else ''
        if load:
            s += wb + ''.join(f' c->r[{i}] = ld_u32(a + {4 * k}u);' for k, i in enumerate(regs))
        else:
            s += ''.join(f' st_u32(a + {4 * k}u, {self.r(i)});' for k, i in enumerate(regs)) + wb
        return f'{{ {s} }}'

    # ---- media ----
    def media(self, w):
        op1, op2 = F(w, 20, 5), F(w, 5, 3)
        rd, rn, rm = F(w, 12, 4), F(w, 16, 4), self.r(w & 15)
        if op1 >> 3 == 0:
            return self.parallel(w)
        if op1 >> 3 == 1:
            return self.pack_extend(w, op1 & 7, op2)
        if op1 >> 3 == 2:                                        # Rd is bits 19:16, Ra 15:12
            s, ra = self.r(F(w, 8, 4)), rd
            if op1 in (17, 19) and op2 == 0:
                return self.setr(rn, f'{"udiv32" if op1 == 19 else "sdiv32"}({rm}, {s})')
            if op1 == 21 and op2 in (0, 1, 6, 7):                # SMMUL, SMMLA, SMMLS, with rounding in bit 5
                p = f'(uint64_t)((int64_t)(int32_t){rm} * (int32_t){s})'
                acc = '' if ra == 15 else f'((uint64_t){self.r(ra)} << 32) {"-" if op2 & 6 else "+"} '
                return self.setr(rn, f'(uint32_t)(({acc}{p}{" + 0x80000000u" if op2 & 1 else ""}) >> 32)')
            raise Unsupported('media multiply')
        lsb = F(w, 7, 5)
        if op1 >> 1 in (13, 15) and op2 & 3 == 2:                # SBFX, UBFX
            width = F(w, 16, 5) + 1
            if lsb + width > 32:
                raise Unsupported('bitfield')
            if op1 >> 1 == 15:
                return self.setr(rd, f'{rm} >> {lsb} & {hx((1 << width) - 1)}')
            return self.setr(rd, f'(uint32_t)((int32_t)({rm} << {32 - lsb - width}) >> {32 - width})')
        if op1 >> 1 == 14 and op2 & 3 == 0:                      # BFC, BFI
            msb = F(w, 16, 5)
            if msb < lsb:
                raise Unsupported('bitfield')
            m = ((1 << (msb - lsb + 1)) - 1) << lsb
            ins = '' if w & 15 == 15 else f' | ({rm} << {lsb} & {hx(m)})'
            return self.setr(rd, f'(c->r[{rd}] & {hx(~m)}){ins}')
        raise Unsupported('media')

    def pack_extend(self, w, k, op2):
        rd, rn, rm = F(w, 12, 4), F(w, 16, 4), self.r(w & 15)
        if op2 & 1 == 0 and k == 0:                              # PKHBT, PKHTB
            v = self.shift_imm(w)[0]
            a, b = (self.r(rn), v) if F(w, 6) else (v, self.r(rn))
            return self.setr(rd, f'({a} & 0xffff0000u) | ({b} & 0xffffu)')
        if op2 & 1 == 0 and k & 2:                               # SSAT, USAT
            v = f'(int64_t)(int32_t){self.shift_imm(w)[0]}'
            n = F(w, 16, 5)
            return self.setr(rd, f'usatq(c, {v}, {n})' if k & 4 else f'ssatq(c, {v}, {n + 1})')
        if op2 == 3 and k & 3 != 1:                              # extend, rotated, plain or added to Rn
            v = f'ror32({rm}, {F(w, 10, 2) * 8})' if F(w, 10, 2) else rm
            if k & 3 == 0:                                       # two halves
                e = f'({v} & 0x00ff00ffu)' if k & 4 else \
                    f'(((uint32_t)(int8_t){v} & 0xffffu) | (uint32_t)(int8_t)({v} >> 16) << 16)'
                if rn == 15:
                    return self.setr(rd, e)
                return f'{{ uint32_t v = {e}, n = {self.r(rn)}; c->r[{rd}] = ((v + n) & 0xffffu) | ' \
                       f'((v & 0xffff0000u) + (n & 0xffff0000u)); }}'
            t = f'{"u" if k & 4 else ""}int{8 if k & 3 == 2 else 16}_t'
            return self.setr(rd, f'{"" if rn == 15 else self.r(rn) + " + "}(uint32_t)({t}){v}')
        if op2 == 1 and k & 3 == 3:
            return self.setr(rd, f'__builtin_bit{"reverse32" if k & 4 else ""}({rm})' if k & 4 else f'__builtin_bswap32({rm})')
        if op2 == 5 and k & 3 == 3:
            return self.setr(rd, f'(uint32_t)(int16_t)__builtin_bswap16((uint16_t){rm})' if k & 4 else f'rev16({rm})')
        if op2 == 5 and k == 0:                                  # SEL
            return f'{{ uint32_t m = (c->GE & 1) * 0xffu | (c->GE >> 1 & 1) * 0xff00u | (c->GE >> 2 & 1) * 0xff0000u ' \
                   f'| (c->GE >> 3 & 1) * 0xff000000u; c->r[{rd}] = ({self.r(rn)} & m) | ({rm} & ~m); }}'
        raise Unsupported('media')

    def parallel(self, w):
        """UADD8 and USUB8 with the GE flags, for string routines."""
        kind, op, rd, n, m = F(w, 20, 3), F(w, 5, 3), F(w, 12, 4), self.r(F(w, 16, 4)), self.r(w & 15)
        if kind != 5 or op not in (4, 7):
            raise Unsupported('parallel add')
        e, ge = ('x + y', 't >> 8 & 1') if op == 4 else ('x - y', '!(t >> 8 & 1)')
        return f'{{ uint32_t p = {n}, q = {m}, o = 0, g = 0; for (int i = 0; i < 4; i++) {{ uint32_t x = p >> ' \
               f'8 * i & 255, y = q >> 8 * i & 255, t = {e}; o |= (t & 255) << 8 * i; g |= (uint32_t)({ge}) << i; ' \
               f'}} c->r[{rd}] = o; c->GE = g; }}'

    # ---- coprocessor space: CP15, VFP ----
    def coproc(self, w):
        cp = F(w, 8, 4)
        if cp == 15:
            return self.cp15(w)
        if cp not in (10, 11):
            raise Unsupported('coprocessor')
        dbl = cp == 11
        if F(w, 25, 3) == 6:
            return self.mov_core64(w, dbl) if F(w, 21, 4) == 2 else self.vldst(w, dbl)
        return self.mov_core(w, dbl) if F(w, 4) else self.vfp_dp(w, dbl)

    def cp15(self, w):
        if F(w, 20, 8) == 0b11000101 and w & 15 == 14:           # MRRC c14: CNTPCT, CNTVCT
            return f'{{ uint64_t v = rt32_counter(); c->r[{F(w, 12, 4)}] = (uint32_t)v; ' \
                   f'c->r[{F(w, 16, 4)}] = (uint32_t)(v >> 32); }}'
        if F(w, 24, 4) == 14 and F(w, 4):
            key, rt, read = (F(w, 16, 4), F(w, 21, 3), w & 15, F(w, 5, 3)), F(w, 12, 4), F(w, 20)
            if key == (13, 0, 0, 3) and read:
                return self.setr(rt, 'c->tls_ro')
            if key == (13, 0, 0, 2):
                return self.setr(rt, 'c->tls_rw') if read else f'c->tls_rw = {self.r(rt)};'
            if key[0] == 7 and key[2] in (5, 10) and not read:   # the ARMv6 barriers
                return 'A32_FENCE();'
        raise Unsupported('cp15')

    @staticmethod
    def S(w, hi, lo):
        return F(w, hi, 4) << 1 | F(w, lo)

    @staticmethod
    def D(w, hi, lo):
        return F(w, lo) << 4 | F(w, hi, 4)

    def vldst(self, w, dbl):
        rn, load, up, n = F(w, 16, 4), F(w, 20), F(w, 23), w & 0xFF
        v = self.D(w, 12, 22) if dbl else self.S(w, 12, 22)
        f, step = ('u64', 8) if dbl else ('u32', 4)
        if F(w, 24) and not F(w, 21):                            # VLDR, VSTR
            a = self.r(rn) + (f' {"+" if up else "-"} {n * 4}u' if n else '')
            return f'c->{f}[{v}] = ld_{f}({a});' if load else f'st_{f}({a}, c->{f}[{v}]);'
        count = n // 2 if dbl else n
        if F(w, 24) == up or not count or v + count > 32 or rn == 15:
            raise Unsupported('vldm')
        s = f'uint32_t a = c->r[{rn}]{"" if up else f" - {n * 4}u"};'
        if F(w, 21):
            s += f' c->r[{rn}] = a{f" + {n * 4}u" if up else ""};'
        for i in range(count):
            s += f' c->{f}[{v + i}] = ld_{f}(a + {i * step}u);' if load else f' st_{f}(a + {i * step}u, c->{f}[{v + i}]);'
        return f'{{ {s} }}'

    def mov_core64(self, w, dbl):
        rt, rt2 = F(w, 12, 4), F(w, 16, 4)
        a = 2 * self.D(w, 0, 5) if dbl else self.S(w, 0, 5)
        if a > 62 or not dbl and a > 30 or F(w, 6, 2) or not F(w, 4):
            raise Unsupported('vmov pair')
        if F(w, 20):
            return f'c->r[{rt}] = c->u32[{a}]; c->r[{rt2}] = c->u32[{a + 1}];'
        return f'c->u32[{a}] = {self.r(rt)}; c->u32[{a + 1}] = {self.r(rt2)};'

    def mov_core(self, w, dbl):
        rt, op, load = F(w, 12, 4), F(w, 21, 3), F(w, 20)
        if not dbl:
            if op == 0:
                s = self.S(w, 16, 7)
                return f'c->r[{rt}] = c->u32[{s}];' if load else f'c->u32[{s}] = {self.r(rt)};'
            if op == 7 and F(w, 16, 4) == 1:                     # FPSCR
                if not load:
                    return f'rt32_fpscr_write(c, {self.r(rt)});'
                if rt == 15:
                    return 'c->N = c->FN; c->Z = c->FZ; c->C = c->FC; c->V = c->FV;'
                return self.setr(rt, 'c->FN << 31 | c->FZ << 30 | c->FC << 29 | c->FV << 28 | c->fpscr')
            raise Unsupported('vmrs')
        d, o = self.D(w, 16, 7), F(w, 21, 2) << 2 | F(w, 5, 2)
        if not load and F(w, 23):                                # VDUP from a core register
            size = {0: 4, 1: 2, 2: 1}.get(F(w, 22) << 1 | F(w, 5)) or no('vdup')
            if F(w, 6) or F(w, 21) and d & 1:
                raise Unsupported('vdup')
            lanes = (16 if F(w, 21) else 8) // size
            return f'{{ uint32_t v = {self.r(rt)}; for (int i = 0; i < {lanes}; i++) ' \
                   f'c->u{size * 8}[{d * 8 // size} + i] = (uint{size * 8}_t)v; }}'
        if o & 8:
            b, i = 8, d * 8 + (o & 7)
        elif o & 1:
            b, i = 16, d * 4 + (o >> 1 & 3)
        elif o & 3 == 0:
            b, i = 32, d * 2 + (o >> 2 & 1)
        else:
            raise Unsupported('vmov lane')
        if not load:
            return f'c->u{b}[{i}] = (uint{b}_t){self.r(rt)};'
        return self.setr(rt, f'c->u{b}[{i}]' if b == 32 or F(w, 23) else f'(uint32_t)c->s{b}[{i}]')

    def vfp_dp(self, w, dbl):
        o1, o2, neg, top = F(w, 23) << 2 | F(w, 20, 2), F(w, 16, 4), F(w, 6), F(w, 7)
        reg = self.D if dbl else self.S
        d, n, m = reg(w, 12, 22), reg(w, 16, 7), reg(w, 0, 5)
        a, u, s, suf = ('f64', 'u64', 'd', '') if dbl else ('f32', 'u32', 'f', 'f')
        D, N, M = f'c->{a}[{d}]', f'c->{a}[{n}]', f'c->{a}[{m}]'
        mul = f'fmul_{s}(c, {N}, {M})'
        if neg and o1 < 3:
            mul = f'fneg_{s}({mul})'
        if o1 == 0:                                              # VMLA, VMLS
            return f'{D} = fadd_{s}(c, {D}, {mul});'
        if o1 == 1:                                              # VNMLS, VNMLA
            return f'{D} = fadd_{s}(c, fneg_{s}({D}), {mul});'
        if o1 == 2:                                              # VMUL, VNMUL
            return f'{D} = {mul};'
        if o1 == 3:
            return f'{D} = {"fsub" if neg else "fadd"}_{s}(c, {N}, {M});'
        if o1 == 4 and not neg:
            return f'{D} = fdiv_{s}(c, {N}, {M});'
        if o1 in (5, 6):                                         # VFNMS, VFNMA; VFMA, VFMS
            return f'{D} = fma_{s}(c, {D if o1 == 6 else f"fneg_{s}({D})"}, {f"fneg_{s}({N})" if neg else N}, {M});'
        if o1 != 7:
            raise Unsupported('vfp')
        if not neg:                                              # VMOV immediate
            return f'c->{u}[{d}] = {fp_imm(o2 << 4 | w & 15, dbl):#x}{"ull" if dbl else "u"};'
        if o2 == 0:
            return f'{D} = fabs_{s}({M});' if top else f'c->{u}[{d}] = c->{u}[{m}];'
        if o2 == 1:
            return f'{D} = fsqrt_{s}(c, {M});' if top else f'{D} = fneg_{s}({M});'
        if o2 in (4, 5):
            return f'fcmp_{s}(c, {D}, {M if o2 == 4 else "0"});'
        if o2 == 6 or o2 == 7 and not top:                       # VRINTR, VRINTZ, VRINTX
            return f'{D} = rnd_{s}(c, {M}, __builtin_{"trunc" if o2 == 6 and top else "rint"}{suf}({M}));'
        if o2 == 7:                                              # VCVT between single and double
            return f'c->f32[{self.S(w, 12, 22)}] = d2f(c, {M});' if dbl else f'c->f64[{self.D(w, 12, 22)}] = f2d(c, {M});'
        if o2 == 8:                                              # integer to float
            return f'{D} = ({"double" if dbl else "float"})c->{"s32" if top else "u32"}[{self.S(w, 0, 5)}];'
        if o2 in (12, 13):                                       # float to integer; bit 7 rounds towards zero
            v = M if top else f'__builtin_rint({M})'
            return f'c->u32[{self.S(w, 12, 22)}] = {"to_s32" if o2 == 13 else "to_u32"}({v});'
        if o2 in (10, 11, 14, 15) and top:                       # fixed point with 32 bits
            frac, ty, i = 32 - (F(w, 0, 4) << 1 | F(w, 5)), 'u32' if F(w, 16) else 's32', 2 * d if dbl else d
            if frac < 0:
                raise Unsupported('fixed')
            if o2 < 14:
                return f'{D} = ({"double" if dbl else "float"})(c->{ty}[{i}] * 0x1p-{frac});'
            s = f'c->u32[{i}] = to_{ty}((double){D} * 0x1p{frac});'
            if dbl:
                s += f' c->u32[{i + 1}] = {f"0u - (c->u32[{i}] >> 31)" if ty == "s32" else "0u"};'
            return s
        raise Unsupported('vfp')

    # ---- unconditional space ----
    def uncond(self, w):
        if w & 0xFE000000 == 0xF2000000:
            return self.neon_dp(w)
        if w & 0xFF100000 == 0xF4000000:
            return self.neon_ldst(w)
        if w & 0xFD70F000 in (0xF550F000, 0xF510F000, 0xF450F000):
            return ';'                                           # PLD, PLDW, PLI
        if w & 0xFFFFFF00 == 0xF57FF000:                         # CLREX, DSB, DMB, ISB
            return {1: 'c->ex_size = 0;', 4: 'A32_FENCE();', 5: 'A32_FENCE();', 6: ';'}.get(F(w, 4, 4)) or no('barrier')
        if w & 0xFF000E10 == 0xFE000A00:
            return self.vfp_v8(w, F(w, 8))
        raise Unsupported('unconditional')

    def vfp_v8(self, w, dbl):
        reg = self.D if dbl else self.S
        d, n, m = reg(w, 12, 22), reg(w, 16, 7), reg(w, 0, 5)
        a, s, u, suf = ('f64', 'd', 'u64', '') if dbl else ('f32', 'f', 'u32', 'f')
        M = f'c->{a}[{m}]'
        if not F(w, 23):                                         # VSEL
            if F(w, 6):
                raise Unsupported('vsel')
            k = (CONDS[0], CONDS[6], CONDS[10], CONDS[12])[F(w, 20, 2)]
            return f'c->{u}[{d}] = {k} ? c->{u}[{n}] : c->{u}[{m}];'
        if F(w, 20, 2) == 0:
            return f'c->{a}[{d}] = {"fminnm" if F(w, 6) else "fmaxnm"}_{s}(c, c->{a}[{n}], {M});'
        if F(w, 20, 2) == 3 and F(w, 6) and F(w, 19):
            fn = '__builtin_' + ('round', 'rint', 'ceil', 'floor')[F(w, 16, 2)]
            if F(w, 18):                                         # VCVTA, VCVTN, VCVTP, VCVTM
                return f'c->u32[{self.S(w, 12, 22)}] = {"to_s32" if F(w, 7) else "to_u32"}({fn}({M}));'
            if not F(w, 7):
                return f'c->{a}[{d}] = rnd_{s}(c, {M}, {fn}{suf}({M}));'
        raise Unsupported('vfp v8')

    # ---- NEON ----
    def neon_ldst(self, w):
        rn, rm, load, d = F(w, 16, 4), w & 15, F(w, 21), self.D(w, 12, 22)

        def move(size, reg, lane, off):
            i, t = reg * 8 // size + lane, f'u{size * 8}'
            return f' c->{t}[{i}] = ld_{t}(a + {off}u);' if load else f' st_{t}(a + {off}u, c->{t}[{i}]);'

        def finish(s, total):
            if rm == 13:
                s += f' c->r[{rn}] = a + {total}u;'
            elif rm != 15:
                s += f' c->r[{rn}] = a + {self.r(rm)};'
            return f'{{ uint32_t a = {self.r(rn)};{s} }}'

        if not F(w, 23):                                         # multiple structures
            # type field: (structure size, registers per element, spacing)
            n, regs, inc = {7: (1, 1, 1), 10: (1, 2, 1), 6: (1, 3, 1), 2: (1, 4, 1), 8: (2, 1, 1), 9: (2, 1, 2),
                            3: (2, 2, 2), 4: (3, 1, 1), 5: (3, 1, 2), 0: (4, 1, 1), 1: (4, 1, 2)}.get(F(w, 8, 4)) or no('vld')
            size = 1 << F(w, 6, 2)
            if d + inc * (n - 1) + regs > 32 or n > 1 and size == 8:
                raise Unsupported('vld registers')
            if n == 1:                                           # consecutive registers, no interleave
                return finish(''.join(move(8, d + r, 0, 8 * r) for r in range(regs)), 8 * regs)
            s, off = '', 0
            for r in range(regs):
                for e in range(8 // size):
                    for x in range(n):
                        s += move(size, d + r + x * inc, e, off)
                        off += size
            return finish(s, off)
        n = F(w, 8, 2) + 1
        if F(w, 10, 2) == 3:                                     # one structure to all lanes
            size, two = 1 << F(w, 6, 2), F(w, 5)
            inc, copies = (two + 1, 1) if n > 1 else (1, two + 1)
            if not load or size == 8 or d + inc * (n - 1) + copies > 32:
                raise Unsupported('vld dup')
            s, t = '', f'u{size * 8}'
            for x in range(n):
                s += f' {{ uint{size * 8}_t v = ld_{t}(a + {x * size}u); for (int i = 0; i < {copies * 8 // size}; i++) ' \
                     f'c->{t}[{(d + x * inc) * 8 // size} + i] = v; }}'
            return finish(s, n * size)
        size, ia = 1 << F(w, 10, 2), F(w, 4, 4)                  # one structure to one lane
        lane = ia >> {1: 1, 2: 2, 4: 3}[size]
        inc = 1 if size == 1 else (ia >> {2: 1, 4: 2}[size] & 1) + 1
        if d + inc * (n - 1) > 31:
            raise Unsupported('vld registers')
        return finish(''.join(move(size, d + x * inc, lane, x * size) for x in range(n)), n * size)

    def neon_dp(self, w):
        d, n, m = self.D(w, 12, 22), self.D(w, 16, 7), self.D(w, 0, 5)
        U, size, q = F(w, 24), F(w, 20, 2), F(w, 6)
        if not F(w, 23):
            return self.neon_same(w, d, n, m, U, size, q)
        if F(w, 4):
            if F(w, 19, 3) == 0 and not F(w, 7):
                return self.neon_imm(w, d, q)
            return self.neon_shift(w, d, m, U, q)
        if size != 3:
            return self.neon_scalar(w, d, n, U, size) if q else self.neon_long(w, d, n, m, U, size)
        if not U:                                                # VEXT
            L = 16 if q else 8
            if F(w, 8, 4) >= L or q and (d | n | m) & 1:
                raise Unsupported('vext')
            return f'NEXT({d * 8}, {n * 8}, {m * 8}, {L}, {F(w, 8, 4)});'
        if not F(w, 11):
            return self.neon_misc(w, d, m, q)
        if not F(w, 10):                                         # VTBL, VTBX
            count = F(w, 8, 2) + 1
            if n + count > 32:
                raise Unsupported('vtbl')
            return f'NTBL({d * 8}, {n * 8}, {count}, {m * 8}, {q});'
        if F(w, 7, 5) == 0b11000 and not (q and d & 1):          # VDUP from a lane
            i4 = F(w, 16, 4)
            k = 0 if i4 & 1 else 1 if i4 & 2 else 2 if i4 & 4 else no('vdup')
            b, lanes = 8 << k, self.lanes(k, q)
            return f'{{ uint{b}_t v = c->u{b}[{(m << 3 - k) + (i4 >> k + 1)}]; ' \
                   f'for (int i = 0; i < {lanes}; i++) c->u{b}[{d << 3 - k} + i] = v; }}'
        raise Unsupported('neon')

    @staticmethod
    def lanes(size, q):
        return (16 if q else 8) >> size

    @staticmethod
    def ty(size, signed):
        """(C type, Cpu32 array) of a lane of 8 << size bits."""
        b = 8 << size
        return f'{"" if signed else "u"}int{b}_t', f'{"s" if signed else "u"}{b}'

    def n3(self, size, signed, d, n, m, L, e, macro='N3'):
        T, f = self.ty(size, signed)
        s = 3 - size
        return f'{macro}({T}, {f}, {d << s}, {n << s}, {m << s}, {L}, {e});'

    @staticmethod
    def nf(d, n, m, L, e, macro='N3'):
        return f'{macro}(float, f32, {2 * d}, {2 * n}, {2 * m}, {L}, {e});'

    def ncmp(self, size, T, f, d, n, m, L, e):
        U, uf = self.ty(size, False)
        s = 3 - size
        return f'NCMP({T}, {f}, {U}, {uf}, {d << s}, {n << s}, {m << s}, {L}, {e});'

    def neon_same(self, w, d, n, m, U, size, q):
        A, B = F(w, 8, 4), F(w, 4)
        if q and (d | n | m) & 1:
            raise Unsupported('odd Q register')
        L, bits, sg = self.lanes(size, q), 8 << size, 'u' if U else 's'
        T, f = self.ty(size, not U)
        wide = 'uint64_t' if U else 'int64_t'

        def i3(e):
            return self.n3(size, not U, d, n, m, L, e)

        if A in (0, 2) and B:                                    # VQADD, VQSUB
            if size == 3:
                return i3(f'{"u" if U else ""}q{"sub" if A else "add"}64(a, b)')
            return i3(f'sat_{sg}((int64_t)a {"-" if A else "+"} b, {bits})')
        if A == 1 and B:
            e = (('a & b', 'a & ~b', 'a | b', 'a | ~b'),
                 ('a ^ b', '(a & d) | (b & ~d)', '(a & b) | (d & ~b)', '(a & ~b) | (d & b)'))[U][size]
            return self.n3(3, False, d, n, m, 2 if q else 1, e)
        if A < 3 and size < 3:                                   # VHADD, VRHADD, VHSUB
            return i3((f'(({wide})a + b) >> 1', f'(({wide})a + b + 1) >> 1', '((int64_t)a - b) >> 1')[A])
        if A == 3 and size < 3:
            return self.ncmp(size, T, f, d, n, m, L, 'a >= b' if B else 'a > b')
        if A in (4, 5) and not B:                                # VSHL, VRSHL: Vm shifted by Vn
            return i3(f'nshl_{sg}(b, (int8_t)a, {bits}, {A & 1})')
        if A == 6 and size < 3:
            return i3('a < b ? a : b' if B else 'a > b ? a : b')
        if A == 7 and size < 3:                                  # VABD, VABA
            return i3('d + ' * B + '(a > b ? a - b : b - a)')
        if A == 8:
            if not B:
                return self.n3(size, False, d, n, m, L, 'a - b' if U else 'a + b')
            if size < 3:                                         # VTST, VCEQ
                return self.ncmp(size, *self.ty(size, False), d, n, m, L, 'a == b' if U else '(a & b) != 0')
        if A == 9 and size < 3 and not (B and U):                # VMLA, VMLS, VMUL
            p = '(uint64_t)a * b'
            return self.n3(size, False, d, n, m, L, p if B else f'd {"-" if U else "+"} {p}')
        if A == 10 and size < 3 and not q:
            return self.n3(size, not U, d, n, m, L, 'a < b ? a : b' if B else 'a > b ? a : b', 'NPAIR')
        if A == 11 and B and not U and size < 3 and not q:
            return self.n3(size, False, d, n, m, L, 'a + b', 'NPAIR')
        if A >= 12 and not size & 1:
            e = self.neon_same_float(A, B, U, size >> 1, q)
            L = 4 if q else 2
            if e:
                kind, e = e
                if kind == 'cmp':
                    return self.ncmp(2, 'float', 'f32', d, n, m, L, e)
                return self.nf(d, n, m, L, e, kind)
        raise Unsupported('neon 3-same')

    @staticmethod
    def neon_same_float(A, B, U, hi, q):
        """(macro or 'cmp', expression) of the single-precision group."""
        if A == 12 and B and not U:
            return 'N3', 'nfma(d, fneg_f(a), b)' if hi else 'nfma(d, a, b)'
        if A == 13 and not B:
            if not U:
                return 'N3', 'nsub(a, b)' if hi else 'nadd(a, b)'
            if hi:
                return 'N3', 'fabs_f(nsub(a, b))'
            return None if q else ('NPAIR', 'nadd(a, b)')
        if A == 13 and U:
            return None if hi else ('N3', 'nmul(a, b)')
        if A == 13:
            return 'N3', 'nsub(d, nmul(a, b))' if hi else 'nadd(d, nmul(a, b))'
        if A == 14 and not U:
            return None if B or hi else ('cmp', 'fz(a) == fz(b)')
        if A == 14:
            x, y = ('fabs_f(fz(a))', 'fabs_f(fz(b))') if B else ('fz(a)', 'fz(b)')
            return 'cmp', f'{x} {">" if hi else ">="} {y}'
        if A == 15 and not B and not (U and q):
            return 'NPAIR' if U else 'N3', 'nmin(a, b)' if hi else 'nmax(a, b)'
        if A == 15 and B and not U:
            return 'N3', 'nrsqrts(a, b)' if hi else 'nrecps(a, b)'
        return None

    def neon_long(self, w, d, n, m, U, size):
        A, L, s = F(w, 8, 4), 8 >> size, 3 - size
        T, f = self.ty(size, not U)
        W, wf = self.ty(size + 1, not U)
        if d & 1:
            raise Unsupported('odd Q register')
        head = f'NCV({T}, {f}, {W}, {wf}, {d << s - 1}, {n << s}, {m << s}, {L}, '
        X = 'uint64_t' if U else 'int64_t'
        if A in (0, 2):                                          # VADDL, VSUBL
            return f'{head}({X})a {"-" if A else "+"} b);'
        if A in (5, 7):                                          # VABAL, VABDL
            return f'{head}{"(uint64_t)d + (uint64_t)" if A == 5 else ""}(a > b ? ({X})a - b : ({X})b - a));'
        if A in (8, 10, 12):                                     # VMLAL, VMLSL, VMULL
            p = f'(uint64_t)(({X})a * b)'
            acc = {8: '(uint64_t)d + ', 10: '(uint64_t)d - ', 12: ''}[A]
            return f'{head}{acc}{p});'
        if A in (1, 3) and not n & 1:                            # VADDW, VSUBW
            return f'{{ {W} r_[{L}]; for (int i = 0; i < {L}; i++) r_[i] = ({W})(c->{wf}[{n << s - 1} + i] ' \
                   f'{"-" if A == 3 else "+"} c->{f}[{m << s} + i]); memcpy(&c->{wf}[{d << s - 1}], r_, sizeof r_); }}'
        raise Unsupported('neon long')

    def neon_scalar(self, w, d, n, U, size):
        A = F(w, 8, 4)
        if size == 1:
            k, x = (w & 7) * 4 + (F(w, 5) << 1 | F(w, 3)), 16
        elif size == 2:
            k, x = (w & 15) * 2 + F(w, 5), 32
        else:
            raise Unsupported('neon scalar')
        L = self.lanes(size, U)
        if A in (0, 1, 4, 5, 8, 9) and U and (d | n) & 1:
            raise Unsupported('odd Q register')
        if A in (1, 5, 9) and size == 2:                         # VMLA, VMLS, VMUL by a float scalar
            e = {1: 'nadd(d, nmul(a, k))', 5: 'nsub(d, nmul(a, k))', 9: 'nmul(a, k)'}[A]
            return f'{{ float k = c->f32[{k}]; {self.nf(d, n, n, L, e)} }}'
        if A in (0, 4, 8):
            e = {0: 'd + (uint64_t)a * k', 4: 'd - (uint64_t)a * k', 8: '(uint64_t)a * k'}[A]
            return f'{{ uint{x}_t k = c->u{x}[{k}]; {self.n3(size, False, d, n, n, L, e)} }}'
        if A in (2, 6, 10) and not d & 1:                        # VMLAL, VMLSL, VMULL
            T, f = self.ty(size, not U)
            W, wf = self.ty(size + 1, not U)
            s = 3 - size
            p = f'(uint64_t)(({"uint64_t" if U else "int64_t"})a * k)'
            e = {2: f'(uint64_t)d + {p}', 6: f'(uint64_t)d - {p}', 10: p}[A]
            return f'{{ {T} k = c->{f}[{k}]; NCV({T}, {f}, {W}, {wf}, {d << s - 1}, {n << s}, {n << s}, {8 >> size}, {e}); }}'
        raise Unsupported('neon scalar')

    def neon_imm(self, w, d, q):
        i8, cm, op = F(w, 24) << 7 | F(w, 16, 3) << 4 | w & 15, F(w, 8, 4), F(w, 5)
        if q and d & 1 or cm == 15 and op:
            raise Unsupported('neon imm')
        if cm < 8:
            v = i8 << 8 * (cm >> 1)
        elif cm < 12:
            v = (i8 << 8 * (cm >> 1 & 1)) * 0x00010001
        elif cm < 14:
            v = i8 << 8 | 0xFF if cm == 12 else i8 << 16 | 0xFFFF
        elif cm == 14:
            v = i8 * 0x01010101
        else:
            v = fp_imm(i8, False)
        v |= v << 32
        if cm == 14 and op:
            v = sum(0xFF << 8 * i for i in range(8) if i8 >> i & 1)
        inv = op and cm < 14
        out = []
        for r in range(d, d + q + 1):
            if cm & 1 and cm < 12:                               # VORR, VBIC
                out.append(f'c->u64[{r}] {"&= ~" if inv else "|= "}{v:#x}ull;')
            else:
                out.append(f'c->u64[{r}] = {v ^ (inv and (1 << 64) - 1):#x}ull;')
        return ' '.join(out)

    def neon_shift(self, w, d, m, U, q):
        A, B, i6 = F(w, 8, 4), F(w, 6), F(w, 16, 6)
        size = 3 if F(w, 7) else 2 if i6 & 32 else 1 if i6 & 16 else 0
        bits, s, sg = 8 << size, 3 - size, 'u' if U else 's'
        right, left = (64 - i6, i6) if size == 3 else (2 * bits - i6, i6 - bits)
        L = self.lanes(size, q)
        if (A < 8 or A > 13) and q and (d | m) & 1:
            raise Unsupported('odd Q register')
        if A < 4:                                                # VSHR, VSRA, VRSHR, VRSRA
            acc = '(uint64_t)d + (uint64_t)' if A & 1 else ''
            return self.n3(size, not U, d, m, m, L, f'{acc}nshl_{sg}(b, -{right}, {bits}, {A >> 1})')
        if A == 4 and U:                                         # VSRI
            keep = ((1 << bits) - 1) ^ ((1 << bits) - 1) >> right
            return self.n3(size, False, d, m, m, L, f'(d & {keep:#x}ull)' + (f' | (uint64_t)b >> {right}' if right < bits else ''))
        if A == 5:                                               # VSHL, VSLI
            ins = f' | (d & {(1 << left) - 1:#x}ull)' if U else ''
            return self.n3(size, False, d, m, m, L, f'(uint64_t)b << {left}{ins}')
        if A in (8, 9) and size < 3 and not m & 1:               # narrowing: size is the result's
            src_s = A == 9 and not U or A == 8 and U
            W, wf = self.ty(size + 1, src_s)
            R, rf = self.ty(size, A == 9 and not U)
            v = f'nshl_{"s" if src_s else "u"}(b, -{right}, {2 * bits}, {B})'
            if A == 9 and U:
                top = f'{(1 << bits) - 1:#x}ull'
                v = f'({v} > {top} ? {top} : {v})'
            elif A == 9 or U:
                v = f'sat_{"u" if U else "s"}({v}, {bits})'
            return self.narrow(W, wf, R, rf, d << s, m << s - 1, 8 >> size, v)
        if A == 10 and not B and size < 3 and not d & 1:         # VSHLL, VMOVL
            T, f = self.ty(size, not U)
            W, wf = self.ty(size + 1, not U)
            return f'NCV({T}, {f}, {W}, {wf}, {d << s - 1}, {m << s}, {m << s}, {8 >> size}, (uint64_t)({W})b << {left});'
        if A in (14, 15) and size == 2:                          # VCVT with fixed point
            if A == 14:
                T, f = self.ty(2, not U)
                return f'NCV({T}, {f}, float, f32, {2 * d}, {2 * m}, {2 * m}, {L}, (float)(b * 0x1p-{right}));'
            return f'NCV(float, f32, uint32_t, u32, {2 * d}, {2 * m}, {2 * m}, {L}, to_{sg}32((double)fz(b) * 0x1p{right}));'
        raise Unsupported('neon shift')

    @staticmethod
    def narrow(W, wf, R, rf, D, M, L, e):
        """L wide lanes b at M to narrow lanes at D."""
        return f'{{ {R} r_[{L}]; for (int i = 0; i < {L}; i++) {{ {W} b = c->{wf}[{M} + i]; r_[i] = ({R})({e}); }} ' \
               f'memcpy(&c->{rf}[{D}], r_, sizeof r_); }}'

    def neon_misc(self, w, d, m, q):
        size, A, B = F(w, 18, 2), F(w, 16, 2), F(w, 7, 4)
        L, bits, s = self.lanes(size, q), 8 << size, 3 - size
        if A == 2 and B in (4, 5) and size < 3 and not m & 1:    # VMOVN, VQMOVUN, VQMOVN; q picks the variant
            top = f'{(1 << bits) - 1:#x}ull'
            src_s, dst_s, e = {(4, 0): (0, 0, 'b'), (4, 1): (1, 0, f'sat_u(b, {bits})'), (5, 0): (1, 1, f'sat_s(b, {bits})'),
                               (5, 1): (0, 0, f'b > {top} ? {top} : b')}[B, q]
            return self.narrow(*self.ty(size + 1, src_s), *self.ty(size, dst_s), d << s, m << s - 1, 8 >> size, e)
        if A == 2 and B == 6 and not q and size < 3 and not d & 1:          # VSHLL by the element size
            return f'NCV({", ".join(self.ty(size, 0) + self.ty(size + 1, 0))}, {d << s - 1}, {m << s}, {m << s}, ' \
                   f'{8 >> size}, (uint64_t)b << {bits});'
        if q and (d | m) & 1:
            raise Unsupported('odd Q register')
        if A == 0:
            if B < 3 and size < 3 - B:                           # VREV64, VREV32, VREV16
                g = (8 >> B >> size) - 1
                return f'{{ uint{bits}_t r_[{L}]; for (int i = 0; i < {L}; i++) r_[i] = c->u{bits}[{m << s} + (i ^ {g})]; ' \
                       f'memcpy(&c->u{bits}[{d << s}], r_, sizeof r_); }}'
            if B in (4, 5, 12, 13) and size < 3:                 # VPADDL, VPADAL
                T, f = self.ty(size, not B & 1)
                W, wf = self.ty(size + 1, not B & 1)
                acc = f'c->{wf}[{d << s - 1} + i] + ' if B & 8 else ''
                return f'{{ {W} r_[{L // 2}]; for (int i = 0; i < {L // 2}; i++) r_[i] = ({W})({acc}({W})c->{f}[{m << s} + 2 * i]' \
                       f' + c->{f}[{m << s} + 2 * i + 1]); memcpy(&c->{wf}[{d << s - 1}], r_, sizeof r_); }}'
            if B == 9 and size < 3:
                return self.n3(size, False, d, m, m, L, f'b ? __builtin_clz((uint32_t)b) - {32 - bits} : {bits}')
            if B == 10 and size == 0:
                return self.n3(0, False, d, m, m, L, '__builtin_popcount(b)')
            if B == 11 and size == 0:
                return self.n3(3, False, d, m, m, 2 if q else 1, '~b')
        if A == 1:
            op, fl = B & 7, B >> 3
            if fl and size != 2 or size == 3:
                raise Unsupported('neon misc')
            if op < 5:                                           # comparisons with zero
                rel = ('>', '>=', '==', '<=', '<')[op]
                if fl:
                    return self.ncmp(2, 'float', 'f32', d, m, m, L, f'fz(b) {rel} 0')
                return self.ncmp(size, *self.ty(size, True), d, m, m, L, f'b {rel} 0')
            if op == 6:
                return self.nf(d, m, m, L, 'fabs_f(b)') if fl else \
                    self.n3(size, True, d, m, m, L, 'b < 0 ? 0u - (uint32_t)b : (uint32_t)b')
            if op == 7:
                return self.nf(d, m, m, L, 'fneg_f(b)') if fl else self.n3(size, False, d, m, m, L, '0u - b')
        if A == 2 and d != m:
            if B == 0 and size == 0:                             # VSWP
                return ' '.join(f'{{ uint64_t t = c->u64[{d + i}]; c->u64[{d + i}] = c->u64[{m + i}]; c->u64[{m + i}] = t; }}'
                                for i in range(q + 1))
            if B in (1, 2, 3) and size < 3 and (B == 1 or q or size < 2):
                T, f = self.ty(size, False)
                return f'{(None, "NTRN", "NUZP", "NZIP")[B]}({T}, {f}, {d << s}, {m << s}, {L});'
        if A == 3 and size == 2:
            def cv(T, f, R, g, e):
                return f'NCV({T}, {f}, {R}, {g}, {2 * d}, {2 * m}, {2 * m}, {L}, {e});'
            if B < 8:                                            # VCVTA, VCVTN, VCVTP, VCVTM
                fn = ('round', 'rint', 'ceil', 'floor')[B >> 1]
                return cv('float', 'f32', 'uint32_t', 'u32', f'to_{"u" if B & 1 else "s"}32(__builtin_{fn}(fz(b)))')
            if B in (10, 11):
                return self.nf(d, m, m, L, 'nrsqrte(b)' if B == 11 else 'nrecpe(b)')
            if B in (12, 13):
                return cv(*self.ty(2, B == 12), 'float', 'f32', '(float)b')
            if B in (14, 15):
                return cv('float', 'f32', 'uint32_t', 'u32', f'to_{"u" if B & 1 else "s"}32(fz(b))')
        raise Unsupported('neon misc')


def lift(w, pc):
    return Lift(pc).lift(w)
