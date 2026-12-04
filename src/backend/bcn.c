/* CPU decoders for all DOOM 2016 .bimage formats (RGBA16F, RGBA8, Alpha8, L8A8, BC1, BC3, BC4, BC5,
 * BC6H UF16, BC7). Source fetches beyond src_len return zero; callers provide a padded RGBA8 output buffer.
 */

#include <math.h>
#include <string.h>
#include "bcn.h"

typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;
typedef unsigned long long u64;

static u8 clamp8(int v) { return (u8)(v < 0 ? 0 : (v > 255 ? 255 : v)); }

/* IEEE 754 binary16 -> float (NaN -> 0, +/-Inf clamped cleanly by callers). */
static float half_to_float(u16 h)
{
    unsigned sign = (h >> 15) & 1u;
    unsigned exp  = (h >> 10) & 31u;
    unsigned mant = h & 1023u;
    float v;
    if (exp == 0u) {
        if (mant == 0u) return 0.0f;
        v = ldexpf((float)mant, -24);
    } else if (exp == 31u) {
        if (mant != 0u) return 0.0f;      /* NaN -> 0 */
        v = 1e6f;                         /* Inf saturates tone-map to 1.0 */
    } else {
        v = ldexpf((float)(1024u + mant), (int)exp - 25);
    }
    return sign ? -v : v;
}

/* Linear HDR -> Reinhard tone-map -> sRGB 8-bit. */
static u8 hdr_to_srgb8(float v)
{
    if (!(v > 0.0f)) return 0u;
    float y = v / (1.0f + v);
    float s = (y <= 0.0031308f) ? (12.92f * y) : (1.055f * powf(y, 1.0f / 2.4f) - 0.055f);
    int q = (int)(s * 255.0f + 0.5f);
    return clamp8(q);
}

static u8 half_alpha8(u16 h)
{
    float v = half_to_float(h);
    if (!(v > 0.0f)) return 0u;
    if (v >= 1.0f) return 255u;
    return clamp8((int)(v * 255.0f + 0.5f));
}

/* Safe fetch: past the end of the source reads as 0 rather than faulting. */
static u8 at(const u8 *s, size_t len, size_t i) { return i < len ? s[i] : 0u; }

static void c565(unsigned v, u8 *out)
{
    unsigned r = (v >> 11) & 31u, g = (v >> 5) & 63u, b = v & 31u;
    out[0] = (u8)((r * 255u + 15u) / 31u);
    out[1] = (u8)((g * 255u + 31u) / 63u);
    out[2] = (u8)((b * 255u + 15u) / 31u);
}

/* Fills pal[4][3]. `opaque_only` forces the 4-colour (no punch-through) interpretation that BC3 uses. */
static void bc1_palette(const u8 *s, size_t len, size_t off, u8 pal[4][3], int *punch, int opaque_only)
{
    unsigned c0 = (unsigned)at(s, len, off) | ((unsigned)at(s, len, off + 1) << 8);
    unsigned c1 = (unsigned)at(s, len, off + 2) | ((unsigned)at(s, len, off + 3) << 8);
    c565(c0, pal[0]);
    c565(c1, pal[1]);
    if (c0 > c1 || opaque_only) {
        for (int i = 0; i < 3; ++i) {
            pal[2][i] = (u8)((2 * pal[0][i] + pal[1][i]) / 3);
            pal[3][i] = (u8)((pal[0][i] + 2 * pal[1][i]) / 3);
        }
        *punch = 0;
    } else {
        for (int i = 0; i < 3; ++i) pal[2][i] = (u8)((pal[0][i] + pal[1][i]) / 2);
        pal[3][0] = pal[3][1] = pal[3][2] = 0;
        *punch = 1;                      /* index 3 is transparent black */
    }
}

static void bc4_palette(const u8 *s, size_t len, size_t off, u8 pal[8])
{
    unsigned a0 = at(s, len, off), a1 = at(s, len, off + 1);
    pal[0] = (u8)a0; pal[1] = (u8)a1;
    if (a0 > a1) {
        for (int i = 0; i < 6; ++i) pal[2 + i] = (u8)(((6 - i) * a0 + (1 + i) * a1) / 7);
    } else {
        for (int i = 0; i < 4; ++i) pal[2 + i] = (u8)(((4 - i) * a0 + (1 + i) * a1) / 5);
        pal[6] = 0; pal[7] = 255;
    }
}

static int bcn_dimensions(unsigned w, unsigned h, unsigned *pw, unsigned *ph, size_t *rgba_size)
{
    unsigned x = BCN_PAD(w), y = BCN_PAD(h);
    if (!w || !h || !x || !y) return 0;
    if ((size_t)x > (size_t)-1 / (size_t)y) return 0;
    size_t pixels = (size_t)x * y;
    if (pixels > (size_t)-1 / 4u) return 0;
    if (pw) *pw = x;
    if (ph) *ph = y;
    if (rgba_size) *rgba_size = pixels * 4u;
    return 1;
}

size_t bcn_rgba_size(unsigned w, unsigned h)
{
    size_t size = 0;
    return bcn_dimensions(w, h, NULL, NULL, &size) ? size : 0;
}

int bcn_decode_bc1(const u8 *src, size_t src_len, unsigned w, unsigned h, u8 *dst)
{
    unsigned pw = 0, ph = 0;
    if (!src || !dst || !bcn_dimensions(w, h, &pw, &ph, NULL)) return 0;
    size_t bi = 0;
    for (unsigned by = 0; by < ph; by += 4) {
        for (unsigned bx = 0; bx < pw; bx += 4, bi += 8) {
            u8 pal[4][3]; int punch = 0;
            bc1_palette(src, src_len, bi, pal, &punch, 0);
            u32 idx = (u32)at(src, src_len, bi + 4)        | ((u32)at(src, src_len, bi + 5) << 8)
                    | ((u32)at(src, src_len, bi + 6) << 16) | ((u32)at(src, src_len, bi + 7) << 24);
            for (unsigned py = 0; py < 4; ++py)
                for (unsigned px = 0; px < 4; ++px) {
                    unsigned k = py * 4 + px, sel = (idx >> (2 * k)) & 3u;
                    u8 *o = dst + ((size_t)(by + py) * pw + (bx + px)) * 4;
                    o[0] = pal[sel][0]; o[1] = pal[sel][1]; o[2] = pal[sel][2];
                    o[3] = (punch && sel == 3) ? 0u : 255u;
                }
        }
    }
    return 1;
}

int bcn_decode_bc3(const u8 *src, size_t src_len, unsigned w, unsigned h, u8 *dst)
{
    unsigned pw = 0, ph = 0;
    if (!src || !dst || !bcn_dimensions(w, h, &pw, &ph, NULL)) return 0;
    size_t bi = 0;
    for (unsigned by = 0; by < ph; by += 4) {
        for (unsigned bx = 0; bx < pw; bx += 4, bi += 16) {
            u8 apal[8]; bc4_palette(src, src_len, bi, apal);
            u64 abits = 0;
            for (int i = 0; i < 6; ++i) abits |= (u64)at(src, src_len, bi + 2 + i) << (8 * i);
            u8 pal[4][3]; int punch = 0;
            bc1_palette(src, src_len, bi + 8, pal, &punch, 1);   /* BC3 colour is always 4-colour */
            u32 idx = (u32)at(src, src_len, bi + 12)        | ((u32)at(src, src_len, bi + 13) << 8)
                    | ((u32)at(src, src_len, bi + 14) << 16) | ((u32)at(src, src_len, bi + 15) << 24);
            for (unsigned py = 0; py < 4; ++py)
                for (unsigned px = 0; px < 4; ++px) {
                    unsigned k = py * 4 + px, sel = (idx >> (2 * k)) & 3u;
                    u8 *o = dst + ((size_t)(by + py) * pw + (bx + px)) * 4;
                    o[0] = pal[sel][0]; o[1] = pal[sel][1]; o[2] = pal[sel][2];
                    o[3] = apal[(abits >> (3 * k)) & 7u];
                }
        }
    }
    return 1;
}

/* BC4 (unsigned): one 8-byte block per 4x4 pixels, the BC3 alpha block layout. A single-channel image (every
 * lightatlas projection is one) decodes to opaque grey: R = G = B = the value, A = 255. */
int bcn_decode_bc4(const u8 *src, size_t src_len, unsigned w, unsigned h, u8 *dst)
{
    unsigned pw = 0, ph = 0;
    if (!src || !dst || !bcn_dimensions(w, h, &pw, &ph, NULL)) return 0;
    size_t bi = 0;
    for (unsigned by = 0; by < ph; by += 4) {
        for (unsigned bx = 0; bx < pw; bx += 4, bi += 8) {
            u8 pal[8]; bc4_palette(src, src_len, bi, pal);
            u64 bits = 0;
            for (int i = 0; i < 6; ++i) bits |= (u64)at(src, src_len, bi + 2 + i) << (8 * i);
            for (unsigned py = 0; py < 4; ++py)
                for (unsigned px = 0; px < 4; ++px) {
                    unsigned k = py * 4 + px;
                    u8 v = pal[(bits >> (3 * k)) & 7u];
                    u8 *o = dst + ((size_t)(by + py) * pw + (bx + px)) * 4;
                    o[0] = o[1] = o[2] = v;
                    o[3] = 255u;
                }
        }
    }
    return 1;
}

/* BC7: eight modes over a 128-bit block. The partition and anchor tables below are the format's own, verbatim
 * from the specification. */

static const u8 P2[64][16] = {
{0,0,1,1,0,0,1,1,0,0,1,1,0,0,1,1},{0,0,0,1,0,0,0,1,0,0,0,1,0,0,0,1},
{0,1,1,1,0,1,1,1,0,1,1,1,0,1,1,1},{0,0,0,1,0,0,1,1,0,0,1,1,0,1,1,1},
{0,0,0,0,0,0,0,1,0,0,0,1,0,0,1,1},{0,0,1,1,0,1,1,1,0,1,1,1,1,1,1,1},
{0,0,0,1,0,0,1,1,0,1,1,1,1,1,1,1},{0,0,0,0,0,0,0,1,0,0,1,1,0,1,1,1},
{0,0,0,0,0,0,0,0,0,0,0,1,0,0,1,1},{0,0,1,1,0,1,1,1,1,1,1,1,1,1,1,1},
{0,0,0,0,0,0,0,1,0,1,1,1,1,1,1,1},{0,0,0,0,0,0,0,0,0,0,0,1,0,1,1,1},
{0,0,0,1,0,1,1,1,1,1,1,1,1,1,1,1},{0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1},
{0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1},{0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1},
{0,0,0,0,1,0,0,0,1,1,1,0,1,1,1,1},{0,1,1,1,0,0,0,1,0,0,0,0,0,0,0,0},
{0,0,0,0,0,0,0,0,1,0,0,0,1,1,1,0},{0,1,1,1,0,0,1,1,0,0,0,1,0,0,0,0},
{0,0,1,1,0,0,0,1,0,0,0,0,0,0,0,0},{0,0,0,0,1,0,0,0,1,1,0,0,1,1,1,0},
{0,0,0,0,0,0,0,0,1,0,0,0,1,1,0,0},{0,1,1,1,0,0,1,1,0,0,1,1,0,0,0,1},
{0,0,1,1,0,0,0,1,0,0,0,1,0,0,0,0},{0,0,0,0,1,0,0,0,1,0,0,0,1,1,0,0},
{0,1,1,0,0,1,1,0,0,1,1,0,0,1,1,0},{0,0,1,1,0,1,1,0,0,1,1,0,1,1,0,0},
{0,0,0,1,0,1,1,1,1,1,1,0,1,0,0,0},{0,0,0,0,1,1,1,1,1,1,1,1,0,0,0,0},
{0,1,1,1,0,0,0,1,1,0,0,0,1,1,1,0},{0,0,1,1,1,0,0,1,1,0,0,1,1,1,0,0},
{0,1,0,1,0,1,0,1,0,1,0,1,0,1,0,1},{0,0,0,0,1,1,1,1,0,0,0,0,1,1,1,1},
{0,1,0,1,1,0,1,0,0,1,0,1,1,0,1,0},{0,0,1,1,0,0,1,1,1,1,0,0,1,1,0,0},
{0,0,1,1,1,1,0,0,0,0,1,1,1,1,0,0},{0,1,0,1,0,1,0,1,1,0,1,0,1,0,1,0},
{0,1,1,0,1,0,0,1,0,1,1,0,1,0,0,1},{0,1,0,1,1,0,1,0,1,0,1,0,0,1,0,1},
{0,1,1,1,0,0,1,1,1,1,0,0,1,1,1,0},{0,0,0,1,0,0,1,1,1,1,0,0,1,0,0,0},
{0,0,1,1,0,0,1,0,0,1,0,0,1,1,0,0},{0,0,1,1,1,0,1,1,1,1,0,1,1,1,0,0},
{0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0},{0,0,1,1,1,1,0,0,1,1,0,0,0,0,1,1},
{0,1,1,0,0,1,1,0,1,0,0,1,1,0,0,1},{0,0,0,0,0,1,1,0,0,1,1,0,0,0,0,0},
{0,1,0,0,1,1,1,0,0,1,0,0,0,0,0,0},{0,0,1,0,0,1,1,1,0,0,1,0,0,0,0,0},
{0,0,0,0,0,0,1,0,0,1,1,1,0,0,1,0},{0,0,0,0,0,1,0,0,1,1,1,0,0,1,0,0},
{0,1,1,0,1,1,0,0,1,0,0,1,0,0,1,1},{0,0,1,1,0,1,1,0,1,1,0,0,1,0,0,1},
{0,1,1,0,0,0,1,1,1,0,0,1,1,1,0,0},{0,0,1,1,1,0,0,1,1,1,0,0,0,1,1,0},
{0,1,1,0,1,1,0,0,1,1,0,0,1,0,0,1},{0,1,1,0,0,0,1,1,0,0,1,1,1,0,0,1},
{0,1,1,1,1,1,1,0,1,0,0,0,0,0,0,1},{0,0,0,1,1,0,0,0,1,1,1,0,0,1,1,1},
{0,0,0,0,1,1,1,1,0,0,1,1,0,0,1,1},{0,0,1,1,0,0,1,1,1,1,1,1,0,0,0,0},
{0,0,1,0,0,0,1,0,1,1,1,0,1,1,1,0},{0,1,0,0,0,1,0,0,0,1,1,1,0,1,1,1}
};

static const u8 P3[64][16] = {
{0,0,1,1,0,0,1,1,0,2,2,1,2,2,2,2},{0,0,0,1,0,0,1,1,2,2,1,1,2,2,2,1},
{0,0,0,0,2,0,0,1,2,2,1,1,2,2,1,1},{0,2,2,2,0,0,2,2,0,0,1,1,0,1,1,1},
{0,0,0,0,0,0,0,0,1,1,2,2,1,1,2,2},{0,0,1,1,0,0,1,1,0,0,2,2,0,0,2,2},
{0,0,2,2,0,0,2,2,1,1,1,1,1,1,1,1},{0,0,1,1,0,0,1,1,2,2,1,1,2,2,1,1},
{0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2},{0,0,0,0,1,1,1,1,1,1,1,1,2,2,2,2},
{0,0,0,0,1,1,1,1,2,2,2,2,2,2,2,2},{0,0,1,2,0,0,1,2,0,0,1,2,0,0,1,2},
{0,1,1,2,0,1,1,2,0,1,1,2,0,1,1,2},{0,1,2,2,0,1,2,2,0,1,2,2,0,1,2,2},
{0,0,1,1,0,1,1,2,1,1,2,2,1,2,2,2},{0,0,1,1,2,0,0,1,2,2,0,0,2,2,2,0},
{0,0,0,1,0,0,1,1,0,1,1,2,1,1,2,2},{0,1,1,1,0,0,1,1,2,0,0,1,2,2,0,0},
{0,0,0,0,1,1,2,2,1,1,2,2,1,1,2,2},{0,0,2,2,0,0,2,2,0,0,2,2,1,1,1,1},
{0,1,1,1,0,1,1,1,0,2,2,2,0,2,2,2},{0,0,0,1,0,0,0,1,2,2,2,1,2,2,2,1},
{0,0,0,0,0,0,1,1,0,1,2,2,0,1,2,2},{0,0,0,0,1,1,0,0,2,2,1,0,2,2,1,0},
{0,1,2,2,0,1,2,2,0,0,1,1,0,0,0,0},{0,0,1,2,0,0,1,2,1,1,2,2,2,2,2,2},
{0,1,1,0,1,2,2,1,1,2,2,1,0,1,1,0},{0,0,0,0,0,1,1,0,1,2,2,1,1,2,2,1},
{0,0,2,2,1,1,0,2,1,1,0,2,0,0,2,2},{0,1,1,0,0,1,1,0,2,0,0,2,2,2,2,2},
{0,0,1,1,0,1,2,2,0,1,2,2,0,0,1,1},{0,0,0,0,2,0,0,0,2,2,1,1,2,2,2,1},
{0,0,0,0,0,0,0,2,1,1,2,2,1,2,2,2},{0,2,2,2,0,0,2,2,0,0,1,2,0,0,1,1},
{0,0,1,1,0,0,1,2,0,0,2,2,0,2,2,2},{0,1,2,0,0,1,2,0,0,1,2,0,0,1,2,0},
{0,0,0,0,1,1,1,1,2,2,2,2,0,0,0,0},{0,1,2,0,1,2,0,1,2,0,1,2,0,1,2,0},
{0,1,2,0,2,0,1,2,1,2,0,1,0,1,2,0},{0,0,1,1,2,2,0,0,1,1,2,2,0,0,1,1},
{0,0,1,1,1,1,2,2,2,2,0,0,0,0,1,1},{0,1,0,1,0,1,0,1,2,2,2,2,2,2,2,2},
{0,0,0,0,0,0,0,0,2,1,2,1,2,1,2,1},{0,0,2,2,1,1,2,2,0,0,2,2,1,1,2,2},
{0,0,2,2,0,0,1,1,0,0,2,2,0,0,1,1},{0,2,2,0,1,2,2,1,0,2,2,0,1,2,2,1},
{0,1,0,1,2,2,2,2,2,2,2,2,0,1,0,1},{0,0,0,0,2,1,2,1,2,1,2,1,2,1,2,1},
{0,1,0,1,0,1,0,1,0,1,0,1,2,2,2,2},{0,2,2,2,0,1,1,1,0,2,2,2,0,1,1,1},
{0,0,0,2,1,1,1,2,0,0,0,2,1,1,1,2},{0,0,0,0,2,1,1,2,2,1,1,2,2,1,1,2},
{0,2,2,2,0,1,1,1,0,1,1,1,0,2,2,2},{0,0,0,2,1,1,1,2,1,1,1,2,0,0,0,2},
{0,1,1,0,0,1,1,0,0,1,1,0,2,2,2,2},{0,0,0,0,0,0,0,0,2,1,1,2,2,1,1,2},
{0,1,1,0,0,1,1,0,2,2,2,2,2,2,2,2},{0,0,2,2,0,0,1,1,0,0,1,1,0,0,2,2},
{0,0,2,2,1,1,2,2,1,1,2,2,0,0,2,2},{0,0,0,0,0,0,0,0,0,0,0,0,2,1,1,2},
{0,0,0,2,0,0,0,1,0,0,0,2,0,0,0,1},{0,2,2,2,1,2,2,2,0,2,2,2,1,2,2,2},
{0,1,0,1,2,2,2,2,2,2,2,2,2,2,2,2},{0,1,1,1,2,0,1,1,2,2,0,1,2,2,2,0}
};

static const u8 A2[64] = {
15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,
15, 2, 8, 2, 2, 8, 8,15, 2, 8, 2, 2, 8, 8, 2, 2,
15,15, 6, 8, 2, 8,15,15, 2, 8, 2, 2, 2,15,15, 6,
 6, 2, 6, 8,15,15, 2, 2,15,15,15,15,15, 2, 2,15 };
static const u8 A3a[64] = {
 3, 3,15,15, 8, 3,15,15, 8, 8, 6, 6, 6, 5, 3, 3,
 3, 3, 8,15, 3, 3, 6,10, 5, 8, 8, 6, 8, 5,15,15,
 8,15, 3, 5, 6,10, 8,15,15, 3,15, 5,15,15,15,15,
 3,15, 5, 5, 5, 8, 5,10, 5,10, 8,13,15,12, 3, 3 };
static const u8 A3b[64] = {
15, 8, 8, 3,15,15, 3, 8,15,15,15,15,15,15,15, 8,
15, 8,15, 3,15, 8,15, 8, 3,15, 6,10,15,15,10, 8,
15, 3,15,10,10, 8, 9,10, 6,15, 8,15, 3, 6, 6, 8,
15, 3,15,15,15,15,15,15,15,15,15,15, 3,15,15, 8 };

static const int W2[4]  = {0,21,43,64};
static const int W3[8]  = {0,9,18,27,37,46,55,64};
static const int W4[16] = {0,4,9,13,17,21,26,30,34,38,43,47,51,55,60,64};

/* mode: subsets, partition bits, rotation bits, index-select bits, colour bits, alpha bits,
 *       p-bit kind (0 none / 1 shared per subset / 2 per endpoint), index bits, index2 bits */
static const struct { u8 ns, pb, rb, isb, cb, ab, pk, ib, ib2; } MODE[8] = {
    {3,4,0,0,4,0,2,3,0}, {2,6,0,0,6,0,1,3,0}, {3,6,0,0,5,0,0,2,0}, {2,6,0,0,7,0,2,2,0},
    {1,0,2,1,5,6,0,2,3}, {1,0,2,0,7,8,0,2,2}, {1,0,0,0,7,7,2,4,0}, {2,6,0,0,5,5,2,2,0}
};

typedef struct { const u8 *b; size_t len; unsigned pos; } bits_t;

static u32 bget(bits_t *s, unsigned n)
{
    u32 v = 0;
    for (unsigned i = 0; i < n; ++i) {
        unsigned bit = s->pos + i;
        u8 byte = at(s->b, s->len, bit >> 3);
        v |= (u32)((byte >> (bit & 7)) & 1u) << i;
    }
    s->pos += n;
    return v;
}

/* Expands a `bits`-wide value to 8 bits by replicating the high bits. */
static u8 unq(u32 v, unsigned bits)
{
    if (bits >= 8) return (u8)v;
    v <<= (8 - bits);
    return (u8)(v | (v >> bits));
}

static int interp(int a, int b, int wt) { return (a * (64 - wt) + b * wt + 32) >> 6; }

int bcn_decode_bc7(const u8 *src, size_t src_len, unsigned w, unsigned h, u8 *dst)
{
    unsigned pw = 0, ph = 0;
    if (!src || !dst || !bcn_dimensions(w, h, &pw, &ph, NULL)) return 0;

    for (unsigned by = 0; by < ph; by += 4) {
        for (unsigned bx = 0; bx < pw; bx += 4) {
            size_t bi = ((size_t)(by >> 2) * (pw >> 2) + (bx >> 2)) * 16u;
            bits_t s = { src + (bi <= src_len ? bi : src_len),
                         bi <= src_len ? src_len - bi : 0u, 0u };

            unsigned mode = 8u;
            for (unsigned m = 0; m < 8u; ++m) if (bget(&s, 1)) { mode = m; break; }
            if (mode == 8u) {                       /* invalid block -> transparent black */
                for (unsigned py = 0; py < 4; ++py)
                    for (unsigned px = 0; px < 4; ++px)
                        memset(dst + ((size_t)(by + py) * pw + (bx + px)) * 4, 0, 4);
                continue;
            }

            const u8 ns = MODE[mode].ns, cb = MODE[mode].cb, ab = MODE[mode].ab;
            const u8 ib = MODE[mode].ib, ib2 = MODE[mode].ib2, pk = MODE[mode].pk;

            u32 part = MODE[mode].pb ? bget(&s, MODE[mode].pb) : 0u;
            u32 rot  = MODE[mode].rb ? bget(&s, MODE[mode].rb) : 0u;
            u32 isel = MODE[mode].isb ? bget(&s, MODE[mode].isb) : 0u;

            u32 ep[6][4];                            /* [endpoint][RGBA], still quantised */
            unsigned nep = (unsigned)ns * 2u;
            for (unsigned c = 0; c < 3; ++c) for (unsigned e = 0; e < nep; ++e) ep[e][c] = bget(&s, cb);
            if (ab) for (unsigned e = 0; e < nep; ++e) ep[e][3] = bget(&s, ab);
            else    for (unsigned e = 0; e < nep; ++e) ep[e][3] = 255u;

            u32 pbit[6] = {0,0,0,0,0,0};
            if (pk == 1) { for (unsigned i = 0; i < ns; ++i) { u32 p = bget(&s, 1); pbit[i*2] = pbit[i*2+1] = p; } }
            else if (pk == 2) { for (unsigned e = 0; e < nep; ++e) pbit[e] = bget(&s, 1); }

            /* Unquantise endpoints; the p-bit becomes the new LSB. */
            u8 col[6][4];
            for (unsigned e = 0; e < nep; ++e) {
                unsigned cbits = cb + (pk ? 1u : 0u), abits = ab ? ab + (pk ? 1u : 0u) : 0u;
                for (unsigned c = 0; c < 3; ++c) {
                    u32 v = pk ? ((ep[e][c] << 1) | pbit[e]) : ep[e][c];
                    col[e][c] = unq(v, cbits);
                }
                if (ab) {
                    u32 v = pk ? ((ep[e][3] << 1) | pbit[e]) : ep[e][3];
                    col[e][3] = unq(v, abits);
                } else col[e][3] = 255u;
            }

            /* Index bits. The anchor pixel of each subset stores one bit fewer. */
            const u8 *ptab = (ns == 2) ? P2[part] : (ns == 3 ? P3[part] : NULL);
            unsigned anchor[3] = {0,0,0};
            if (ns == 2) anchor[1] = A2[part];
            else if (ns == 3) { anchor[1] = A3a[part]; anchor[2] = A3b[part]; }

            u32 idx1[16], idx2[16];
            for (unsigned k = 0; k < 16; ++k) {
                unsigned sub = ptab ? ptab[k] : 0u;
                unsigned n = ib - ((k == anchor[sub]) ? 1u : 0u);
                idx1[k] = bget(&s, n);
            }
            if (ib2) for (unsigned k = 0; k < 16; ++k) idx2[k] = bget(&s, ib2 - (k == 0 ? 1u : 0u));

            const int *wc = (ib == 2) ? W2 : (ib == 3 ? W3 : W4);
            const int *wa = ib2 ? ((ib2 == 2) ? W2 : W3) : wc;

            for (unsigned k = 0; k < 16; ++k) {
                unsigned sub = ptab ? ptab[k] : 0u;
                const u8 *e0 = col[sub * 2], *e1 = col[sub * 2 + 1];
                /* Mode 4's index-select bit swaps which index set drives colour vs alpha. */
                u32 ci = idx1[k], ai = ib2 ? idx2[k] : idx1[k];
                if (ib2 && isel) { u32 t = ci; ci = ai; ai = t; }
                int cw = (ib2 && isel) ? wa[ci] : wc[ci];
                int aw = ib2 ? ((ib2 && isel) ? wc[ai] : wa[ai]) : wc[ai];

                u8 out[4];
                for (unsigned c = 0; c < 3; ++c) out[c] = clamp8(interp(e0[c], e1[c], cw));
                out[3] = clamp8(interp(e0[3], e1[3], aw));

                /* Rotation moves the alpha channel into one of R/G/B (modes 4 and 5). */
                if (rot == 1) { u8 t = out[0]; out[0] = out[3]; out[3] = t; }
                else if (rot == 2) { u8 t = out[1]; out[1] = out[3]; out[3] = t; }
                else if (rot == 3) { u8 t = out[2]; out[2] = out[3]; out[3] = t; }

                unsigned px = k & 3u, py = k >> 2;
                memcpy(dst + ((size_t)(by + py) * pw + (bx + px)) * 4, out, 4);
            }
        }
    }
    return 1;
}

int bcn_decode_rgba16f(const u8 *src, size_t src_len, unsigned w, unsigned h, u8 *dst)
{
    unsigned pw = 0, ph = 0;
    size_t rgba_sz = 0;
    if (!src || !dst || !bcn_dimensions(w, h, &pw, &ph, &rgba_sz)) return 0;
    if (pw != w || ph != h) memset(dst, 0, rgba_sz);
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            size_t si = ((size_t)y * w + x) * 8u;
            u16 hr = (u16)((unsigned)at(src, src_len, si + 0) | ((unsigned)at(src, src_len, si + 1) << 8));
            u16 hg = (u16)((unsigned)at(src, src_len, si + 2) | ((unsigned)at(src, src_len, si + 3) << 8));
            u16 hb = (u16)((unsigned)at(src, src_len, si + 4) | ((unsigned)at(src, src_len, si + 5) << 8));
            u16 ha = (u16)((unsigned)at(src, src_len, si + 6) | ((unsigned)at(src, src_len, si + 7) << 8));
            u8 *o = dst + ((size_t)y * pw + x) * 4u;
            o[0] = hdr_to_srgb8(half_to_float(hr));
            o[1] = hdr_to_srgb8(half_to_float(hg));
            o[2] = hdr_to_srgb8(half_to_float(hb));
            o[3] = half_alpha8(ha);
        }
    }
    return 1;
}

int bcn_decode_rgba8(const u8 *src, size_t src_len, unsigned w, unsigned h, u8 *dst)
{
    unsigned pw = 0, ph = 0;
    size_t rgba_sz = 0;
    if (!src || !dst || !bcn_dimensions(w, h, &pw, &ph, &rgba_sz)) return 0;
    if (pw != w || ph != h) memset(dst, 0, rgba_sz);
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            size_t si = ((size_t)y * w + x) * 4u;
            u8 *o = dst + ((size_t)y * pw + x) * 4u;
            o[0] = at(src, src_len, si + 0);
            o[1] = at(src, src_len, si + 1);
            o[2] = at(src, src_len, si + 2);
            o[3] = at(src, src_len, si + 3);
        }
    }
    return 1;
}

int bcn_decode_alpha8(const u8 *src, size_t src_len, unsigned w, unsigned h, u8 *dst)
{
    unsigned pw = 0, ph = 0;
    size_t rgba_sz = 0;
    if (!src || !dst || !bcn_dimensions(w, h, &pw, &ph, &rgba_sz)) return 0;
    if (pw != w || ph != h) memset(dst, 0, rgba_sz);
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            size_t si = (size_t)y * w + x;
            u8 *o = dst + ((size_t)y * pw + x) * 4u;
            o[0] = o[1] = o[2] = 255u;
            o[3] = at(src, src_len, si);
        }
    }
    return 1;
}

int bcn_decode_l8a8(const u8 *src, size_t src_len, unsigned w, unsigned h, u8 *dst)
{
    unsigned pw = 0, ph = 0;
    size_t rgba_sz = 0;
    if (!src || !dst || !bcn_dimensions(w, h, &pw, &ph, &rgba_sz)) return 0;
    if (pw != w || ph != h) memset(dst, 0, rgba_sz);
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            size_t si = ((size_t)y * w + x) * 2u;
            u8 lum = at(src, src_len, si);
            u8 alp = at(src, src_len, si + 1);
            u8 *o = dst + ((size_t)y * pw + x) * 4u;
            o[0] = o[1] = o[2] = lum;
            o[3] = alp;
        }
    }
    return 1;
}

/* BC5 (unsigned): two 8-byte BC4 blocks per 4x4 pixels (16 bytes). In DOOM 2016 archives,
 * format 25 is exclusively transsortatlas two-channel particle images storing luminance in
 * block 0 and opacity in block 1 (compressed L8A8: R = G = B = ch0, A = ch1). */
int bcn_decode_bc5(const u8 *src, size_t src_len, unsigned w, unsigned h, u8 *dst)
{
    unsigned pw = 0, ph = 0;
    if (!src || !dst || !bcn_dimensions(w, h, &pw, &ph, NULL)) return 0;
    size_t bi = 0;
    for (unsigned by = 0; by < ph; by += 4) {
        for (unsigned bx = 0; bx < pw; bx += 4, bi += 16) {
            u8 p0[8], p1[8];
            bc4_palette(src, src_len, bi, p0);
            bc4_palette(src, src_len, bi + 8, p1);
            u64 b0 = 0, b1 = 0;
            for (int i = 0; i < 6; ++i) {
                b0 |= (u64)at(src, src_len, bi + 2 + i) << (8 * i);
                b1 |= (u64)at(src, src_len, bi + 10 + i) << (8 * i);
            }
            for (unsigned py = 0; py < 4; ++py)
                for (unsigned px = 0; px < 4; ++px) {
                    unsigned k = py * 4 + px;
                    u8 l = p0[(b0 >> (3 * k)) & 7u];
                    u8 a = p1[(b1 >> (3 * k)) & 7u];
                    u8 *o = dst + ((size_t)(by + py) * pw + (bx + px)) * 4u;
                    o[0] = o[1] = o[2] = l;
                    o[3] = a;
                }
        }
    }
    return 1;
}

/* BC6H (UF16): 14 modes over a 128-bit block, decoding unsigned IEEE binary16 RGB via
 * Direct3D 11 / Khronos unquantization and Reinhard + sRGB tone-mapping to RGBA8 (A = 255).
 * Two-subset partitions and anchors reuse the first 32 entries of BC7's P2 and A2 tables. */
static u32 bget_at(const u8 *b, size_t len, unsigned pos, unsigned n)
{
    u32 v = 0;
    for (unsigned i = 0; i < n; ++i) {
        unsigned bit = pos + i;
        u8 byte = at(b, len, bit >> 3);
        v |= (u32)((byte >> (bit & 7)) & 1u) << i;
    }
    return v;
}

static u32 bget_rev(const u8 *b, size_t len, unsigned pos, unsigned n)
{
    u32 v = 0;
    for (unsigned i = 0; i < n; ++i) {
        unsigned bit = pos + i;
        u8 byte = at(b, len, bit >> 3);
        v |= (u32)((byte >> (bit & 7)) & 1u) << (n - 1u - i);
    }
    return v;
}

static int bc6h_sext(u32 v, unsigned bits)
{
    u32 m = 1u << (bits - 1u);
    return (int)((v ^ m) - m);
}

static int bc6h_unq_uf16(int comp, unsigned bits)
{
    if (bits >= 15u) return comp;
    if (comp == 0) return 0;
    if (comp == (1 << bits) - 1) return 0xFFFF;
    return ((comp << 16) + 0x8000) >> bits;
}

static void bc6h_decode_block(const u8 *blk, size_t len, u8 out16[16][4])
{
    u32 m2 = bget_at(blk, len, 0, 2);
    u32 m5 = bget_at(blk, len, 0, 5);
    u32 rw = 0, gw = 0, bw = 0, rx = 0, gx = 0, bx = 0;
    u32 ry = 0, gy = 0, by = 0, rz = 0, gz = 0, bz = 0;
    unsigned prec = 0, db[3] = {0, 0, 0};
    int transformed = 1, two_sub = 1;

    if (m2 == 0u) {
        /* Mode 1 (00): 10.5.5.5, 2 subsets */
        prec = 10; db[0] = 5; db[1] = 5; db[2] = 5;
        rw = bget_at(blk, len, 5, 10);
        gw = bget_at(blk, len, 15, 10);
        bw = bget_at(blk, len, 25, 10);
        rx = bget_at(blk, len, 35, 5);
        gx = bget_at(blk, len, 45, 5);
        bx = bget_at(blk, len, 55, 5);
        ry = bget_at(blk, len, 65, 5);
        gy = bget_at(blk, len, 41, 4) | (bget_at(blk, len, 2, 1) << 4);
        by = bget_at(blk, len, 61, 4) | (bget_at(blk, len, 3, 1) << 4);
        rz = bget_at(blk, len, 71, 5);
        gz = bget_at(blk, len, 51, 4) | (bget_at(blk, len, 40, 1) << 4);
        bz = bget_at(blk, len, 50, 1) | (bget_at(blk, len, 60, 1) << 1) |
             (bget_at(blk, len, 70, 1) << 2) | (bget_at(blk, len, 76, 1) << 3) |
             (bget_at(blk, len, 4, 1) << 4);
    } else if (m2 == 1u) {
        /* Mode 2 (01): 7.6.6.6, 2 subsets */
        prec = 7; db[0] = 6; db[1] = 6; db[2] = 6;
        rw = bget_at(blk, len, 5, 7);
        gw = bget_at(blk, len, 15, 7);
        bw = bget_at(blk, len, 25, 7);
        rx = bget_at(blk, len, 35, 6);
        gx = bget_at(blk, len, 45, 6);
        bx = bget_at(blk, len, 55, 6);
        ry = bget_at(blk, len, 65, 6);
        gy = bget_at(blk, len, 41, 4) | (bget_at(blk, len, 24, 1) << 4) | (bget_at(blk, len, 2, 1) << 5);
        by = bget_at(blk, len, 61, 4) | (bget_at(blk, len, 14, 1) << 4) | (bget_at(blk, len, 22, 1) << 5);
        rz = bget_at(blk, len, 71, 6);
        gz = bget_at(blk, len, 51, 4) | (bget_at(blk, len, 3, 1) << 4) | (bget_at(blk, len, 4, 1) << 5);
        bz = bget_at(blk, len, 12, 1) | (bget_at(blk, len, 13, 1) << 1) |
             (bget_at(blk, len, 23, 1) << 2) | (bget_at(blk, len, 32, 1) << 3) |
             (bget_at(blk, len, 34, 1) << 4) | (bget_at(blk, len, 33, 1) << 5);
    } else {
        switch (m5) {
        case 2u: /* Mode 3 (00010): 11.5.4.4, 2 subsets */
            prec = 11; db[0] = 5; db[1] = 4; db[2] = 4;
            rw = bget_at(blk, len, 5, 10)  | (bget_at(blk, len, 40, 1) << 10);
            gw = bget_at(blk, len, 15, 10) | (bget_at(blk, len, 49, 1) << 10);
            bw = bget_at(blk, len, 25, 10) | (bget_at(blk, len, 59, 1) << 10);
            rx = bget_at(blk, len, 35, 5);
            gx = bget_at(blk, len, 45, 4);
            bx = bget_at(blk, len, 55, 4);
            ry = bget_at(blk, len, 65, 5);
            gy = bget_at(blk, len, 41, 4);
            by = bget_at(blk, len, 61, 4);
            rz = bget_at(blk, len, 71, 5);
            gz = bget_at(blk, len, 51, 4);
            bz = bget_at(blk, len, 50, 1) | (bget_at(blk, len, 60, 1) << 1) |
                 (bget_at(blk, len, 70, 1) << 2) | (bget_at(blk, len, 76, 1) << 3);
            break;
        case 6u: /* Mode 4 (00110): 11.4.5.4, 2 subsets */
            prec = 11; db[0] = 4; db[1] = 5; db[2] = 4;
            rw = bget_at(blk, len, 5, 10)  | (bget_at(blk, len, 39, 1) << 10);
            gw = bget_at(blk, len, 15, 10) | (bget_at(blk, len, 50, 1) << 10);
            bw = bget_at(blk, len, 25, 10) | (bget_at(blk, len, 59, 1) << 10);
            rx = bget_at(blk, len, 35, 4);
            gx = bget_at(blk, len, 45, 5);
            bx = bget_at(blk, len, 55, 4);
            ry = bget_at(blk, len, 65, 4);
            gy = bget_at(blk, len, 41, 4) | (bget_at(blk, len, 75, 1) << 4);
            by = bget_at(blk, len, 61, 4);
            rz = bget_at(blk, len, 71, 4);
            gz = bget_at(blk, len, 51, 4) | (bget_at(blk, len, 40, 1) << 4);
            bz = bget_at(blk, len, 69, 1) | (bget_at(blk, len, 60, 1) << 1) |
                 (bget_at(blk, len, 70, 1) << 2) | (bget_at(blk, len, 76, 1) << 3);
            break;
        case 10u: /* Mode 5 (01010): 11.4.4.5, 2 subsets */
            prec = 11; db[0] = 4; db[1] = 4; db[2] = 5;
            rw = bget_at(blk, len, 5, 10)  | (bget_at(blk, len, 39, 1) << 10);
            gw = bget_at(blk, len, 15, 10) | (bget_at(blk, len, 49, 1) << 10);
            bw = bget_at(blk, len, 25, 10) | (bget_at(blk, len, 60, 1) << 10);
            rx = bget_at(blk, len, 35, 4);
            gx = bget_at(blk, len, 45, 4);
            bx = bget_at(blk, len, 55, 5);
            ry = bget_at(blk, len, 65, 4);
            gy = bget_at(blk, len, 41, 4);
            by = bget_at(blk, len, 61, 4) | (bget_at(blk, len, 40, 1) << 4);
            rz = bget_at(blk, len, 71, 4);
            gz = bget_at(blk, len, 51, 4);
            bz = bget_at(blk, len, 50, 1) | (bget_at(blk, len, 69, 1) << 1) |
                 (bget_at(blk, len, 70, 1) << 2) | (bget_at(blk, len, 76, 1) << 3) |
                 (bget_at(blk, len, 75, 1) << 4);
            break;
        case 14u: /* Mode 6 (01110): 9.5.5.5, 2 subsets */
            prec = 9; db[0] = 5; db[1] = 5; db[2] = 5;
            rw = bget_at(blk, len, 5, 9);
            gw = bget_at(blk, len, 15, 9);
            bw = bget_at(blk, len, 25, 9);
            rx = bget_at(blk, len, 35, 5);
            gx = bget_at(blk, len, 45, 5);
            bx = bget_at(blk, len, 55, 5);
            ry = bget_at(blk, len, 65, 5);
            gy = bget_at(blk, len, 41, 4) | (bget_at(blk, len, 24, 1) << 4);
            by = bget_at(blk, len, 61, 4) | (bget_at(blk, len, 14, 1) << 4);
            rz = bget_at(blk, len, 71, 5);
            gz = bget_at(blk, len, 51, 4) | (bget_at(blk, len, 40, 1) << 4);
            bz = bget_at(blk, len, 50, 1) | (bget_at(blk, len, 60, 1) << 1) |
                 (bget_at(blk, len, 70, 1) << 2) | (bget_at(blk, len, 76, 1) << 3) |
                 (bget_at(blk, len, 34, 1) << 4);
            break;
        case 18u: /* Mode 7 (10010): 8.6.5.5, 2 subsets */
            prec = 8; db[0] = 6; db[1] = 5; db[2] = 5;
            rw = bget_at(blk, len, 5, 8);
            gw = bget_at(blk, len, 15, 8);
            bw = bget_at(blk, len, 25, 8);
            rx = bget_at(blk, len, 35, 6);
            gx = bget_at(blk, len, 45, 5);
            bx = bget_at(blk, len, 55, 5);
            ry = bget_at(blk, len, 65, 6);
            gy = bget_at(blk, len, 41, 4) | (bget_at(blk, len, 24, 1) << 4);
            by = bget_at(blk, len, 61, 4) | (bget_at(blk, len, 14, 1) << 4);
            rz = bget_at(blk, len, 71, 6);
            gz = bget_at(blk, len, 51, 4) | (bget_at(blk, len, 13, 1) << 4);
            bz = bget_at(blk, len, 50, 1) | (bget_at(blk, len, 60, 1) << 1) |
                 (bget_at(blk, len, 23, 1) << 2) | (bget_at(blk, len, 33, 1) << 3) |
                 (bget_at(blk, len, 34, 1) << 4);
            break;
        case 22u: /* Mode 8 (10110): 8.5.6.5, 2 subsets */
            prec = 8; db[0] = 5; db[1] = 6; db[2] = 5;
            rw = bget_at(blk, len, 5, 8);
            gw = bget_at(blk, len, 15, 8);
            bw = bget_at(blk, len, 25, 8);
            rx = bget_at(blk, len, 35, 5);
            gx = bget_at(blk, len, 45, 6);
            bx = bget_at(blk, len, 55, 5);
            ry = bget_at(blk, len, 65, 5);
            gy = bget_at(blk, len, 41, 4) | (bget_at(blk, len, 24, 1) << 4) | (bget_at(blk, len, 23, 1) << 5);
            by = bget_at(blk, len, 61, 4) | (bget_at(blk, len, 14, 1) << 4);
            rz = bget_at(blk, len, 71, 5);
            gz = bget_at(blk, len, 51, 4) | (bget_at(blk, len, 40, 1) << 4) | (bget_at(blk, len, 33, 1) << 5);
            bz = bget_at(blk, len, 13, 1) | (bget_at(blk, len, 60, 1) << 1) |
                 (bget_at(blk, len, 70, 1) << 2) | (bget_at(blk, len, 76, 1) << 3) |
                 (bget_at(blk, len, 34, 1) << 4);
            break;
        case 26u: /* Mode 9 (11010): 8.5.5.6, 2 subsets */
            prec = 8; db[0] = 5; db[1] = 5; db[2] = 6;
            rw = bget_at(blk, len, 5, 8);
            gw = bget_at(blk, len, 15, 8);
            bw = bget_at(blk, len, 25, 8);
            rx = bget_at(blk, len, 35, 5);
            gx = bget_at(blk, len, 45, 5);
            bx = bget_at(blk, len, 55, 6);
            ry = bget_at(blk, len, 65, 5);
            gy = bget_at(blk, len, 41, 4) | (bget_at(blk, len, 24, 1) << 4);
            by = bget_at(blk, len, 61, 4) | (bget_at(blk, len, 14, 1) << 4) | (bget_at(blk, len, 23, 1) << 5);
            rz = bget_at(blk, len, 71, 5);
            gz = bget_at(blk, len, 51, 4) | (bget_at(blk, len, 40, 1) << 4);
            bz = bget_at(blk, len, 50, 1) | (bget_at(blk, len, 13, 1) << 1) |
                 (bget_at(blk, len, 70, 1) << 2) | (bget_at(blk, len, 76, 1) << 3) |
                 (bget_at(blk, len, 34, 1) << 4) | (bget_at(blk, len, 33, 1) << 5);
            break;
        case 30u: /* Mode 10 (11110): 6.6.6.6 direct (untransformed), 2 subsets */
            prec = 6; transformed = 0;
            rw = bget_at(blk, len, 5, 6);
            gw = bget_at(blk, len, 15, 6);
            bw = bget_at(blk, len, 25, 6);
            rx = bget_at(blk, len, 35, 6);
            gx = bget_at(blk, len, 45, 6);
            bx = bget_at(blk, len, 55, 6);
            ry = bget_at(blk, len, 65, 6);
            gy = bget_at(blk, len, 41, 4) | (bget_at(blk, len, 24, 1) << 4) | (bget_at(blk, len, 21, 1) << 5);
            by = bget_at(blk, len, 61, 4) | (bget_at(blk, len, 14, 1) << 4) | (bget_at(blk, len, 22, 1) << 5);
            rz = bget_at(blk, len, 71, 6);
            gz = bget_at(blk, len, 51, 4) | (bget_at(blk, len, 11, 1) << 4) | (bget_at(blk, len, 31, 1) << 5);
            bz = bget_at(blk, len, 12, 1) | (bget_at(blk, len, 13, 1) << 1) |
                 (bget_at(blk, len, 23, 1) << 2) | (bget_at(blk, len, 32, 1) << 3) |
                 (bget_at(blk, len, 34, 1) << 4) | (bget_at(blk, len, 33, 1) << 5);
            break;
        case 3u: /* Mode 11 (00011): 10.10 direct, 1 subset */
            prec = 10; transformed = 0; two_sub = 0;
            rw = bget_at(blk, len, 5, 10);
            gw = bget_at(blk, len, 15, 10);
            bw = bget_at(blk, len, 25, 10);
            rx = bget_at(blk, len, 35, 10);
            gx = bget_at(blk, len, 45, 10);
            bx = bget_at(blk, len, 55, 10);
            break;
        case 7u: /* Mode 12 (00111): 11.9, 1 subset */
            prec = 11; db[0] = 9; db[1] = 9; db[2] = 9; two_sub = 0;
            rw = bget_at(blk, len, 5, 10)  | (bget_at(blk, len, 44, 1) << 10);
            gw = bget_at(blk, len, 15, 10) | (bget_at(blk, len, 54, 1) << 10);
            bw = bget_at(blk, len, 25, 10) | (bget_at(blk, len, 64, 1) << 10);
            rx = bget_at(blk, len, 35, 9);
            gx = bget_at(blk, len, 45, 9);
            bx = bget_at(blk, len, 55, 9);
            break;
        case 11u: /* Mode 13 (01011): 12.8, 1 subset (high bits bit-reversed per spec) */
            prec = 12; db[0] = 8; db[1] = 8; db[2] = 8; two_sub = 0;
            rw = bget_at(blk, len, 5, 10)  | (bget_rev(blk, len, 43, 2) << 10);
            gw = bget_at(blk, len, 15, 10) | (bget_rev(blk, len, 53, 2) << 10);
            bw = bget_at(blk, len, 25, 10) | (bget_rev(blk, len, 63, 2) << 10);
            rx = bget_at(blk, len, 35, 8);
            gx = bget_at(blk, len, 45, 8);
            bx = bget_at(blk, len, 55, 8);
            break;
        case 15u: /* Mode 14 (01111): 16.4, 1 subset (high bits bit-reversed per spec) */
            prec = 16; db[0] = 4; db[1] = 4; db[2] = 4; two_sub = 0;
            rw = bget_at(blk, len, 5, 10)  | (bget_rev(blk, len, 39, 6) << 10);
            gw = bget_at(blk, len, 15, 10) | (bget_rev(blk, len, 49, 6) << 10);
            bw = bget_at(blk, len, 25, 10) | (bget_rev(blk, len, 59, 6) << 10);
            rx = bget_at(blk, len, 35, 4);
            gx = bget_at(blk, len, 45, 4);
            bx = bget_at(blk, len, 55, 4);
            break;
        default:
            /* Reserved modes (19, 23, 27, 31) decode to opaque black. */
            for (unsigned k = 0; k < 16u; ++k) {
                out16[k][0] = out16[k][1] = out16[k][2] = 0u;
                out16[k][3] = 255u;
            }
            return;
        }
    }

    int ep[4][3];
    ep[0][0] = (int)rw; ep[0][1] = (int)gw; ep[0][2] = (int)bw;
    ep[1][0] = (int)rx; ep[1][1] = (int)gx; ep[1][2] = (int)bx;
    ep[2][0] = (int)ry; ep[2][1] = (int)gy; ep[2][2] = (int)by;
    ep[3][0] = (int)rz; ep[3][1] = (int)gz; ep[3][2] = (int)bz;

    unsigned nep = two_sub ? 4u : 2u;
    int mask = (1 << prec) - 1;
    if (transformed) {
        for (unsigned e = 1; e < nep; ++e)
            for (unsigned c = 0; c < 3; ++c)
                ep[e][c] = (ep[0][c] + bc6h_sext((u32)ep[e][c], db[c])) & mask;
    }
    for (unsigned e = 0; e < nep; ++e)
        for (unsigned c = 0; c < 3; ++c)
            ep[e][c] = bc6h_unq_uf16(ep[e][c], prec);

    unsigned part = two_sub ? bget_at(blk, len, 77, 5) : 0u;
    unsigned anchor1 = two_sub ? A2[part] : 0u;
    bits_t s = { blk, len, two_sub ? 82u : 65u };
    unsigned ib = two_sub ? 3u : 4u;
    const int *wt = two_sub ? W3 : W4;

    for (unsigned k = 0; k < 16u; ++k) {
        unsigned sub = two_sub ? P2[part][k] : 0u;
        unsigned is_anchor = (k == 0u) || (two_sub && k == anchor1);
        u32 idx = bget(&s, ib - (is_anchor ? 1u : 0u));
        int w = wt[idx];
        const int *e0 = ep[sub * 2u], *e1 = ep[sub * 2u + 1u];
        for (unsigned c = 0; c < 3u; ++c) {
            int val = interp(e0[c], e1[c], w);
            u16 h16 = (u16)((val * 31) >> 6);
            out16[k][c] = hdr_to_srgb8(half_to_float(h16));
        }
        out16[k][3] = 255u;
    }
}

int bcn_decode_bc6h(const u8 *src, size_t src_len, unsigned w, unsigned h, u8 *dst)
{
    unsigned pw = 0, ph = 0;
    if (!src || !dst || !bcn_dimensions(w, h, &pw, &ph, NULL)) return 0;
    for (unsigned by = 0; by < ph; by += 4) {
        for (unsigned bx = 0; bx < pw; bx += 4) {
            size_t bi = ((size_t)(by >> 2) * (pw >> 2) + (bx >> 2)) * 16u;
            const u8 *blk = src + (bi <= src_len ? bi : src_len);
            size_t rem = bi <= src_len ? src_len - bi : 0u;
            u8 out16[16][4];
            bc6h_decode_block(blk, rem, out16);
            for (unsigned k = 0; k < 16u; ++k) {
                unsigned px = k & 3u, py = k >> 2;
                memcpy(dst + ((size_t)(by + py) * pw + (bx + px)) * 4u, out16[k], 4);
            }
        }
    }
    return 1;
}

int bcn_decode(unsigned format_code, const u8 *src, size_t src_len,
               unsigned w, unsigned h, u8 *dst)
{
    switch (format_code) {
        case 2u:  return bcn_decode_rgba16f(src, src_len, w, h, dst);
        case 3u:  return bcn_decode_rgba8(src, src_len, w, h, dst);
        case 5u:  return bcn_decode_alpha8(src, src_len, w, h, dst);
        case 6u:  return bcn_decode_l8a8(src, src_len, w, h, dst);
        case 10u: return bcn_decode_bc1(src, src_len, w, h, dst);
        case 11u: return bcn_decode_bc3(src, src_len, w, h, dst);
        case 22u: return bcn_decode_bc6h(src, src_len, w, h, dst);
        case 23u: return bcn_decode_bc7(src, src_len, w, h, dst);
        case 24u: return bcn_decode_bc4(src, src_len, w, h, dst);
        case 25u: return bcn_decode_bc5(src, src_len, w, h, dst);
        default:  return 0;
    }
}
