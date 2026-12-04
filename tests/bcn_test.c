/* bcn_test.c -- .bimage pixel format decode vectors (RGBA16F, RGBA8, Alpha8, L8A8, BC1, BC3,
 * BC4, BC5, BC6H, BC7), padding, truncation, and size guards. */
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "../src/backend/bcn.h"

static int failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

static void pixel_is(const unsigned char *p, unsigned r, unsigned g, unsigned b, unsigned a)
{
    CHECK(p[0] == r);
    CHECK(p[1] == g);
    CHECK(p[2] == b);
    CHECK(p[3] == a);
}

static void bput(unsigned char blk[16], unsigned pos, unsigned nbits, unsigned val)
{
    for (unsigned i = 0; i < nbits; ++i) {
        if ((val >> i) & 1u) {
            unsigned bit = pos + i;
            blk[bit >> 3] |= (unsigned char)(1u << (bit & 7u));
        }
    }
}

static void bput_rev(unsigned char blk[16], unsigned pos, unsigned nbits, unsigned val)
{
    for (unsigned i = 0; i < nbits; ++i) {
        if ((val >> (nbits - 1u - i)) & 1u) {
            unsigned bit = pos + i;
            blk[bit >> 3] |= (unsigned char)(1u << (bit & 7u));
        }
    }
}

static void test_uncompressed_and_bc4_bc5(void)
{
    /* RGBA8 (format 3): 3x2 -> padded to 4x4, stride 4 */
    static const unsigned char rgba8_src[3 * 2 * 4] = {
        10, 20, 30, 40,   50, 60, 70, 80,   90, 100, 110, 120,
        130, 140, 150, 160, 170, 180, 190, 200, 210, 220, 230, 240
    };
    unsigned char out[64];
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode(3, rgba8_src, sizeof rgba8_src, 3, 2, out) == 1);
    pixel_is(out + (0 * 4 + 0) * 4, 10, 20, 30, 40);
    pixel_is(out + (0 * 4 + 2) * 4, 90, 100, 110, 120);
    pixel_is(out + (1 * 4 + 0) * 4, 130, 140, 150, 160);
    pixel_is(out + (1 * 4 + 2) * 4, 210, 220, 230, 240);

    /* Alpha8 (format 5): RGB=255, A=src */
    static const unsigned char a8_src[6] = { 0, 64, 128, 192, 255, 42 };
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode(5, a8_src, sizeof a8_src, 3, 2, out) == 1);
    pixel_is(out + (0 * 4 + 0) * 4, 255, 255, 255, 0);
    pixel_is(out + (0 * 4 + 2) * 4, 255, 255, 255, 128);
    pixel_is(out + (1 * 4 + 2) * 4, 255, 255, 255, 42);

    /* L8A8 (format 6): R=G=B=L, A=A */
    static const unsigned char l8a8_src[12] = {
        11, 22,  33, 44,  55, 66,
        77, 88,  99, 111, 122, 233
    };
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode(6, l8a8_src, sizeof l8a8_src, 3, 2, out) == 1);
    pixel_is(out + (0 * 4 + 0) * 4, 11, 11, 11, 22);
    pixel_is(out + (0 * 4 + 2) * 4, 55, 55, 55, 66);
    pixel_is(out + (1 * 4 + 2) * 4, 122, 122, 122, 233);

    /* RGBA16F (format 2): 2x2 half-float pixels -> tone-mapped sRGB RGBA8 */
    /* Half encodings: 0.0=0x0000, 0.5=0x3800, 1.0=0x3C00, 2.0=0x4000, 4.0=0x4400, -1.0=0xBC00, +Inf=0x7C00, NaN=0x7E00 */
    static const unsigned char f16_src[4 * 8] = {
        /* (0,0): 0, 0, 0, 0 */
        0x00, 0x00,  0x00, 0x00,  0x00, 0x00,  0x00, 0x00,
        /* (1,0): 1.0, 0.0, 0.0, 1.0 */
        0x00, 0x3C,  0x00, 0x00,  0x00, 0x00,  0x00, 0x3C,
        /* (0,1): 4.0, 2.0, 0.5, 0.5 */
        0x00, 0x44,  0x00, 0x40,  0x00, 0x38,  0x00, 0x38,
        /* (1,1): -1.0, NaN, +Inf, 2.0 (clamped) */
        0x00, 0xBC,  0x00, 0x7E,  0x00, 0x7C,  0x00, 0x40
    };
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode(2, f16_src, sizeof f16_src, 2, 2, out) == 1);
    pixel_is(out + (0 * 4 + 0) * 4, 0, 0, 0, 0);
    {
        const unsigned char *p1 = out + (0 * 4 + 1) * 4;
        CHECK(p1[0] >= 180 && p1[0] <= 192 && p1[1] == 0 && p1[2] == 0 && p1[3] == 255);
        const unsigned char *p2 = out + (1 * 4 + 0) * 4;
        CHECK(p2[0] > p2[1] && p2[1] > p2[2] && p2[2] > 120 && p2[3] >= 126 && p2[3] <= 129);
        const unsigned char *p3 = out + (1 * 4 + 1) * 4;
        CHECK(p3[0] == 0 && p3[1] == 0 && p3[2] == 255 && p3[3] == 255);
    }

    /* BC4 (format 24): endpoints 200 and 40, pixel 0 idx=0 (200), pixel 1 idx=1 (40), pixel 2 idx=2 */
    static const unsigned char bc4[8] = {
        200, 40,
        (0u) | (1u << 3) | (2u << 6), 0, 0, 0, 0, 0
    };
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode(24, bc4, sizeof bc4, 4, 4, out) == 1);
    pixel_is(out + 0 * 4, 200, 200, 200, 255);
    pixel_is(out + 1 * 4, 40, 40, 40, 255);
    CHECK(out[2 * 4] > 150 && out[2 * 4] < 200 && out[2 * 4 + 3] == 255);

    /* BC5 (format 25): LA (transsortatlas): ch0 -> RGB luminance, ch1 -> A */
    static const unsigned char bc5[16] = {
        /* ch0: 220, 60; pix0=0 (220), pix1=1 (60), pix2=0 (220) */
        220, 60, (0u) | (1u << 3), 0, 0, 0, 0, 0,
        /* ch1: 180, 20; pix0=0 (180), pix1=1 (20), pix2=1 (20) */
        180, 20, (0u) | (1u << 3) | (1u << 6), 0, 0, 0, 0, 0
    };
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode(25, bc5, sizeof bc5, 4, 4, out) == 1);
    pixel_is(out + 0 * 4, 220, 220, 220, 180);
    pixel_is(out + 1 * 4, 60, 60, 60, 20);
    pixel_is(out + 2 * 4, 220, 220, 220, 20);
}

static void test_bc6h(void)
{
    unsigned char blk[16], out[64];

    /* Mode 11 (00011): 1-subset 10-bit untransformed. ep0=(1023,0,0), ep1=(0,1023,0).
     * Anchor pixel 0 gets 3-bit index 0 (ep0 = bright red), pixel 1 gets 4-bit index 15 (ep1 = bright green). */
    memset(blk, 0, sizeof blk);
    bput(blk, 0, 5, 3u);
    bput(blk, 5, 10, 0x3FFu);
    bput(blk, 45, 10, 0x3FFu);
    bput(blk, 65, 3, 0u);
    bput(blk, 68, 4, 15u);
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode(22, blk, sizeof blk, 4, 4, out) == 1);
    CHECK(out[0] >= 250 && out[1] == 0 && out[2] == 0 && out[3] == 255);
    CHECK(out[4] == 0 && out[5] >= 250 && out[6] == 0 && out[7] == 255);

    /* Mode 12 (00111): 1-subset 11-bit transformed. rw=0x400 (mid-range), delta rx=+64 -> pixel 1 > pixel 0. */
    memset(blk, 0, sizeof blk);
    bput(blk, 0, 5, 7u);
    bput(blk, 44, 1, 1u);       /* rw[10] = 1 -> rw = 1024 -> h16 ~ 0.99 */
    bput(blk, 35, 9, 64u);      /* rx delta = +64 */
    bput(blk, 65, 3, 0u);
    bput(blk, 68, 4, 15u);
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode_bc6h(blk, sizeof blk, 4, 4, out) == 1);
    CHECK(out[0] > 160 && out[1] == 0 && out[2] == 0 && out[3] == 255);
    CHECK(out[4] > out[0] && out[5] == 0 && out[6] == 0 && out[7] == 255);

    /* Mode 13 (01011): 1-subset 12-bit transformed, bit-reversed high bits at [43..44] / [53..54] / [63..64].
     * rw = 0x800 (hi2 = 2 = 10b, reversed -> bit43=1, bit44=0), gw = 0x400 (hi2 = 1 = 01b, reversed -> bit53=0, bit54=1).
     * rw > gw must hold; if high bits were NOT reversed, rw and gw would swap! */
    memset(blk, 0, sizeof blk);
    bput(blk, 0, 5, 11u);
    bput_rev(blk, 43, 2, 2u);   /* rw = 0x800 (half max -> fp16 ~1.0) */
    bput_rev(blk, 53, 2, 1u);   /* gw = 0x400 (quarter max -> much darker than R) */
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode_bc6h(blk, sizeof blk, 4, 4, out) == 1);
    CHECK(out[0] > 160 && out[1] > 0 && out[0] > out[1] + 50 && out[2] == 0 && out[3] == 255);

    /* Mode 14 (01111): 1-subset 16-bit transformed, bit-reversed high 6 bits at [39..44] / [49..54] / [59..64].
     * Store rw = 31712 (0x7BE0 -> finish (31712*31)>>6 = 15360 = 0x3C00 = 1.0f -> sRGB ~186..188).
     * Store gw = 0x4000 (16384 -> finish 7936 = 0x1F00 ~ 0.004 -> dark). */
    memset(blk, 0, sizeof blk);
    bput(blk, 0, 5, 15u);
    bput(blk, 5, 10, 31712u & 0x3FFu);
    bput_rev(blk, 39, 6, 31712u >> 10);
    bput(blk, 15, 10, 0u);
    bput_rev(blk, 49, 6, 0x10u);
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode_bc6h(blk, sizeof blk, 4, 4, out) == 1);
    CHECK(out[0] >= 180 && out[0] <= 192 && out[1] < 50 && out[2] == 0 && out[3] == 255);

    /* Mode 1 (00): 2-subset 10-bit transformed, partition 0 (left half subset 0, right half subset 1).
     * ep0 = (512, 512, 0), ep2 delta = (0, -16, 0) -> subset 0 has higher green than subset 1. */
    memset(blk, 0, sizeof blk);
    bput(blk, 0, 2, 0u);
    bput(blk, 5, 10, 512u);     /* rw = 512 (fp16 ~1.0) */
    bput(blk, 15, 10, 512u);    /* gw = 512 (fp16 ~1.0) */
    bput(blk, 2, 1, 1u);        /* gy[4] = 1 -> 5-bit signed -16 */
    bput(blk, 77, 5, 0u);       /* partition 0: pixel 0 is sub 0, pixel 2 is sub 1 */
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode_bc6h(blk, sizeof blk, 4, 4, out) == 1);
    CHECK(out[0] > 160 && out[1] > 160 && out[3] == 255);
    CHECK(out[2 * 4 + 0] == out[0] && out[2 * 4 + 1] < out[1] && out[2 * 4 + 3] == 255);

    /* Mode 2 (01): 2-subset 7-bit transformed, partition 0.
     * ep0 = (64, 64, 0), ep2 delta = (0, -32, 0) -> subset 0 yellow, subset 1 much lower green. */
    memset(blk, 0, sizeof blk);
    bput(blk, 0, 2, 1u);
    bput(blk, 5, 7, 64u);
    bput(blk, 15, 7, 64u);
    bput(blk, 2, 1, 1u);        /* gy[5] = 1 -> 6-bit signed -32 */
    bput(blk, 77, 5, 0u);
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode_bc6h(blk, sizeof blk, 4, 4, out) == 1);
    CHECK(out[0] > 160 && out[1] > 160 && out[3] == 255);
    CHECK(out[2 * 4 + 0] == out[0] && out[2 * 4 + 1] + 50 < out[1] && out[2 * 4 + 3] == 255);

    /* Reserved mode (11111 = 31) decodes safely to opaque black. */
    memset(blk, 0xFF, sizeof blk);
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode_bc6h(blk, sizeof blk, 4, 4, out) == 1);
    for (int i = 0; i < 16; ++i) pixel_is(out + i * 4, 0, 0, 0, 255);

    /* Truncated input decodes safely without OOB reads. */
    memset(out, 0xCC, sizeof out);
    CHECK(bcn_decode_bc6h(blk, 3, 4, 4, out) == 1);
}

int main(void)
{
    static const unsigned char bc1[8] = {
        0x00, 0xF8, 0xE0, 0x07, 0xE4, 0xE4, 0xE4, 0xE4
    };
    static const unsigned char bc1_punch[8] = {
        0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };
    static const unsigned char bc3[16] = {
        0xFF, 0x00, 0, 0, 0, 0, 0, 0,
        0x00, 0xF8, 0xE0, 0x07, 0, 0, 0, 0
    };
    /* BC7 mode 6, identical near-red endpoints, all indices zero. The shared endpoint p-bit
     * makes zero-valued green and blue channels expand to 1. */
    static const unsigned char bc7_red[16] = {
        0xC0, 0xFF, 0x1F, 0x00, 0x00, 0x00, 0xFE, 0xFF,
        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const unsigned char bc7_invalid[16] = {0};
    unsigned char out[64];

    CHECK(BCN_PAD(1) == 4);
    CHECK(BCN_PAD(4) == 4);
    CHECK(BCN_PAD(5) == 8);
    CHECK(BCN_PAD(UINT_MAX) == 0);
    CHECK(bcn_rgba_size(1, 1) == sizeof out);
    CHECK(bcn_rgba_size(0, 1) == 0);
    CHECK(bcn_rgba_size(UINT_MAX, 1) == 0);
    CHECK(bcn_rgba_size(UINT_MAX - 3u, UINT_MAX - 3u) == 0);

    memset(out, 0xCD, sizeof out);
    CHECK(bcn_decode_bc1(bc1, sizeof bc1, 4, 4, out) == 1);
    pixel_is(out + 0 * 4, 255, 0, 0, 255);
    pixel_is(out + 1 * 4, 0, 255, 0, 255);
    pixel_is(out + 2 * 4, 170, 85, 0, 255);
    pixel_is(out + 3 * 4, 85, 170, 0, 255);
    pixel_is(out + 15 * 4, 85, 170, 0, 255);

    memset(out, 0xCD, sizeof out);
    CHECK(bcn_decode_bc1(bc1_punch, sizeof bc1_punch, 1, 1, out) == 1);
    for (int i = 0; i < 16; ++i) pixel_is(out + i * 4, 0, 0, 0, 0);

    memset(out, 0xCD, sizeof out);
    CHECK(bcn_decode_bc1(bc1, 4, 1, 1, out) == 1);
    for (int i = 0; i < 16; ++i) pixel_is(out + i * 4, 255, 0, 0, 255);

    memset(out, 0xCD, sizeof out);
    CHECK(bcn_decode_bc3(bc3, sizeof bc3, 4, 4, out) == 1);
    pixel_is(out, 255, 0, 0, 255);
    pixel_is(out + 15 * 4, 255, 0, 0, 255);

    memset(out, 0xCD, sizeof out);
    CHECK(bcn_decode_bc7(bc7_red, sizeof bc7_red, 4, 4, out) == 1);
    for (int i = 0; i < 16; ++i) pixel_is(out + i * 4, 255, 1, 1, 255);

    memset(out, 0xCD, sizeof out);
    CHECK(bcn_decode_bc7(bc7_invalid, sizeof bc7_invalid, 4, 4, out) == 1);
    for (int i = 0; i < 16; ++i) pixel_is(out + i * 4, 0, 0, 0, 0);

    test_uncompressed_and_bc4_bc5();
    test_bc6h();

    CHECK(bcn_decode(10, bc1, sizeof bc1, 4, 4, out) == 1);
    CHECK(bcn_decode(11, bc3, sizeof bc3, 4, 4, out) == 1);
    CHECK(bcn_decode(23, bc7_red, sizeof bc7_red, 4, 4, out) == 1);
    CHECK(bcn_decode(99, bc1, sizeof bc1, 4, 4, out) == 0);
    CHECK(bcn_decode_bc1(NULL, 0, 4, 4, out) == 0);
    CHECK(bcn_decode_bc1(bc1, sizeof bc1, 4, 4, NULL) == 0);
    CHECK(bcn_decode_bc1(bc1, sizeof bc1, UINT_MAX, 1, out) == 0);

    if (failures) {
        fprintf(stderr, "%d BCn test(s) failed\n", failures);
        return 1;
    }
    puts("BCn decoder tests passed");
    return 0;
}
