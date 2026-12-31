/* Yaz0 decompression for tools/alph_shaders.py, which compiles this and calls it through ctypes: Python alone takes
   minutes for the game's archives. A file is a 16-byte header ("Yaz0", the size big-endian) and groups of a flag byte
   and eight items, from its top bit down: 1 a literal byte, 0 a copy of earlier output. Returns the bytes written. */
#include <stddef.h>
#include <stdint.h>

__declspec(dllexport) size_t yaz0(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size) {
    size_t i = 16, o = 0;
    while (o < out_size && i < in_size) {
        unsigned flags = in[i++];
        for (int bit = 0; bit < 8 && o < out_size; bit++, flags <<= 1) {
            if (flags & 0x80) {
                if (i >= in_size) return o;
                out[o++] = in[i++];
                continue;
            }
            if (i + 2 > in_size) return o;
            size_t back = ((in[i] & 15u) << 8 | in[i + 1]) + 1u, n = in[i] >> 4;
            i += 2;
            if (n) n += 2;
            else if (i < in_size) n = in[i++] + 0x12u;
            else return o;
            if (back > o) return o;
            for (; n && o < out_size; n--, o++) out[o] = out[o - back];
        }
    }
    return o;
}
