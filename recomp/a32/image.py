"""Loader for the 32-bit NSO modules: segments through recomp/nso.py, then the ELF32 dynamic section.

A 32-bit module differs from the ARM64 ones in everything after the segments: .dynamic holds 8-byte entries, symbols
are Elf32_Sym, and relocations are Elf32_Rel, whose addend is the word in place.
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from nso import Nso  # noqa: E402

DT_PLTRELSZ, DT_HASH, DT_STRTAB, DT_SYMTAB, DT_INIT, DT_FINI = 2, 4, 5, 6, 12, 13
DT_REL, DT_RELSZ, DT_JMPREL, DT_INIT_ARRAY, DT_FINI_ARRAY, DT_INIT_ARRAYSZ, DT_FINI_ARRAYSZ = 17, 18, 23, 25, 26, 27, 28
R_ARM_ABS32, R_ARM_GLOB_DAT, R_ARM_JUMP_SLOT, R_ARM_RELATIVE = 2, 21, 22, 23
STT_FUNC = 2


class Nso32(Nso):
    """.syms: (name, value, size, type, defined); .relocs: (offset, kind, symbol index, addend). Module offsets."""

    def _parse_mod0(self):
        im = self.image
        mod0 = self.u32(4)
        if im[mod0:mod0 + 4] != b'MOD0':
            raise ValueError('no MOD0 header')
        off = mod0 + struct.unpack_from('<i', im, mod0 + 4)[0]
        dyn = {}
        while True:
            tag, val = struct.unpack_from('<II', im, off)
            off += 8
            if tag == 0:
                break
            dyn.setdefault(tag, val)
        self.dyn = dyn
        if DT_REL not in dyn or DT_HASH not in dyn:
            raise ValueError('no 32-bit dynamic section: not an AArch32 module')
        self.syms = []
        for i in range(self.u32(dyn[DT_HASH] + 4)):
            name, value, size, info, _, shndx = struct.unpack_from('<IIIBBH', im, dyn[DT_SYMTAB] + 16 * i)
            self.syms.append((self.cstr(dyn[DT_STRTAB] + name), value, size, info & 15, shndx != 0))
        self.relocs = []
        for base, size in ((DT_REL, DT_RELSZ), (DT_JMPREL, DT_PLTRELSZ)):
            for i in range(dyn.get(size, 0) // 8):
                where, info = struct.unpack_from('<II', im, dyn[base] + 8 * i)
                self.relocs.append((where, info & 0xFF, info >> 8, self.u32(where)))

    def in_text(self, a):
        return self.text[0] <= a < self.text[0] + self.text[1]

    def imports(self):
        return [s[0] for s in self.syms if s[0] and not s[4]]

    def exports(self):
        return {s[0]: s[1] for s in self.syms if s[0] and s[4]}

    def code_pointers(self):
        """Module offsets of code that data refers to: relocations, exported functions, the init and fini entries."""
        out = {a for _, kind, _, a in self.relocs if kind == R_ARM_RELATIVE}
        out |= {s[1] for s in self.syms if s[4] and s[3] == STT_FUNC}
        out |= {self.dyn[t] for t in (DT_INIT, DT_FINI) if t in self.dyn}
        return {a for a in out if a % 4 == 0 and self.in_text(a)}
