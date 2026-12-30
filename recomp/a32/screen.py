"""Where Pikmin 3 Deluxe's main module holds the size and shape of its picture.

The game composes everything, 3D and layouts alike, for a picture of 1280x720. For another aspect ratio the picture
itself becomes wider or taller, so each place below reads the size the runtime chose (runtime/a32/screen32.c) instead of
the constant. gen.py makes the instructions of CODE read rt32_screen, and lists the literals of LITERALS, which the
lifted code loads from the module's memory, for the runtime to rewrite there.

Addresses are offsets in the main module of version 1.1.1. Left out: the 854x480 of the Wii U GamePad, 640, 360, 320
and 180 where they are structure offsets or angles, the 320x180 and 1280x720 of photos, and the touch panel's size.
"""
KINDS = ('w', 'h', 'w2', 'h2', '-w', '-h', '-w2', '-h2', 'a', 'iw', 'ih', 'iw2', 'ih2', 'w-h', 'pool0', 'pool1', 'block')
VALUES = (1280.0, 720.0, 640.0, 360.0, -1280.0, -720.0, -640.0, -360.0, 16 / 9, 1280, 720, 640, 360, None, 0x2F80000, 0x2400000, 0x3000000)

# Functions of screen32.c and sync32.c called before the instruction at an address, with that instruction's word for check().
HOOKS = {
    0xfd3d50: ('screen32_layout', 0xe92d4ff0),   # nn::ui2d::Layout builds its panes: r3 is the .bflyt file
    0xfd4e44: ('screen32_place', 0xe24dd020),    # nn::ui2d::Layout::Calculate: r0 is the layout
    0xfdbfb8: ('screen32_pane', 0xe5d80040),     # nn::ui2d::Pane has its global matrix anew: r8 is the pane
    0x10e98f4: ('sync32_random', 0xe8901002),    # sead::Random::getU32
    # The map of the ground explored so far, which the GPU draws and the game reads back: fog32.c
    0xce1828: ('fog32_brush', 0xe92d47f0),       # one is cleared at a captain: r0 is the map, r2 the place {x, z}
    0xce1c3c: ('fog32_buffer', 0xe0807006),      # a saved one goes into the buffer at r0 + r6: r8 is the map
    0xce1c7c: ('fog32_loaded', 0xe3a01001),      # and is there
    0xce3e60: ('fog32_read_r5', 0xe0800005),     # the buffer at r0 + r5 is read: r4 holds the map at +0x130
    0xce1a1c: ('fog32_read_r6', 0xe0800006),     # the buffer at r0 + r6: r4 is the map
    0xce1d8c: ('fog32_save', 0xe0805005),        # the buffer at r0 + r5: r6 is the map
    # sead::PerspectiveProjection has half its vertical angle, before it takes that angle's sine, cosine and tangent
    0x10e6c94: ('screen32_fov_r0', 0xeeb00a48),
    0x10e6d58: ('screen32_fov_r4', 0xeeb00a48),
    0x10e6dd0: ('screen32_fov_new', 0xeeb00a49),
    0xe7a324: ('screen32_movie', 0xe1a00007),    # a movie's picture is drawn: r8 is its sead::LogicalFrameBuffer
}
CODE = {}
LITERALS = {}


def _put(table, kind, addresses):
    for a in addresses.split():
        assert int(a, 16) not in table
        table[int(a, 16)] = kind


_put(CODE, 'w', '''23734 2a5b4 89b1cc 8f5624 8fb030 8fb03c 90410c 91019c 917d9c d621d4 e2a9b8 e55eb8 e72c80''')
_put(CODE, 'h', '''2373c 2a5c4 898a40 899f24 89ae10 89b0c8 8f563c 905438 904124 9101a4 917da4 d62184 d621e0 e2a9c8 e55ec0
        e72c88''')
_put(CODE, 'w2', '''89b0c0 d62194''')
_put(CODE, 'a', '''1d4760 a31888 acc6f0''')
_put(CODE, 'iw', '''5e0 852c 8f9e6c 91e594 91e63c''')
_put(CODE, 'ih', '''60c 8524 8f9e74 91e598 91e640''')
_put(CODE, 'iw2', '''908f54 e2aa50''')
_put(CODE, 'ih2', '''908f58 e2aa30''')
# The two pools agl takes render textures from, and the largest block its GPU memory comes in: they grow with the picture.
_put(CODE, 'pool0', '4a70')
_put(CODE, 'pool1', '4a78')
_put(CODE, 'block', '101eca8')
_put(CODE, 'w-h', '''8fb048 90543c''')

_put(LITERALS, 'w', '''229c0 26e08 272ec 2805c 2873c 29cc4 2a310 2ae28 2bd08 2c1f8 2e7b8 32358 334e4 34c68 36ea4 38d04
        3de84 3edf0 412ac 898ce8 89a0f0 89b038 8f51b4 8f6244 8f9d90 8fa044 8fa53c 8fb6c0 902a90
        910a30 91b968 a31c7c a3391c b7b0a8 b7bc30 ca0520 ca47ac ce8f30 e51be8 e51ee8 e52f58''')
_put(LITERALS, 'h', '''229c4 26e0c 272f0 28060 28740 29cc8 2a314 2aed4 2bd0c 2c1fc 2e7bc 3235c 334e8 34c6c 36ea8 38d08
        3de88 3edf4 412b0 8f51b8 8f6238 8f9d98 8fa048 8fa540 8fb6c4 902aa0 910a28 91b96c a31c80
        b7b0ac b7bc38 ca47b0 ce8f38 e51bf0 e51ef0 e52f60''')
_put(LITERALS, 'w2', '''23a18 8f486c 8f51d0 9042d8 c50f04 c5f180 c5f200 c9ff30 cc36f0 d622c8 e51bec e51eec e52f5c''')
_put(LITERALS, 'h2', '''23a0c 8f4860 8f51c4 8f623c 9042cc c50f08 c5f184 c5f204 c9ff34''')
_put(LITERALS, '-w', '''910a34 b67a4c''')
_put(LITERALS, '-h', '''902a98 a33920 b67a50''')
_put(LITERALS, '-w2', '''23a14 8f4868 8f51cc 9042d4 cc36ec''')
_put(LITERALS, '-h2', '''23a10 8f4864 8f51c8 8f6240 9042d0 cc36f4''')
_put(LITERALS, 'a', '''2a894 8f51e0 a0661c adc554 b5697c ca3068''')


def check(code):
    """Every site still holds the 1280x720 value, so the list belongs to this version of the game."""
    import struct
    want = {k: v if isinstance(v, int) else struct.unpack('<I', struct.pack('<f', v))[0]
            for k, v in zip(KINDS, VALUES) if v is not None}
    if any(code.word(a) != w for a, (_, w) in HOOKS.items()):
        return False
    for a, k in LITERALS.items():
        if abs((code.literal(a) or 0) - want[k]) > 1:
            return False
    for a, k in CODE.items():
        w = code.word(a)
        if w & 0x0FF00000 == 0x03400000:
            ok = (w >> 4 & 0xF000 | w & 0xFFF) == want[k] >> 16
        elif k == 'w-h':
            ok = w & 0x0FF00FFF in (0x0240071B, 0x0280071B)
        else:
            r = (w >> 8 & 15) * 2
            ok = w & 0x0FEF0000 == 0x03A00000 and ((w & 255) >> r | (w & 255) << 32 - r) & 0xFFFFFFFF == want[k]
        if not ok:
            return False
    return True


def lift(a, w):
    """C of the instruction at one of CODE's addresses."""
    rd, v = w >> 12 & 15, f'rt32_screen[{KINDS.index(CODE[a])}]'
    if CODE[a] == 'w-h':                                         # one's bits from the other's
        return f'c->r[{rd}] = c->r[{w >> 16 & 15}] {"+" if w >> 23 & 1 else "-"} {v};'
    if w & 0x0FF00000 == 0x03400000:                             # the lower half came from a MOVW before it
        return f'c->r[{rd}] = (c->r[{rd}] & 0xffffu) | ({v} & 0xffff0000u);'
    return f'c->r[{rd}] = {v};'
