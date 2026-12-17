/* Asset Workbench stage "media" (Track 6): HUD icons, Toybox tile images and weapon reticles, DOOM fonts,
 * cooked Flash movies (.bswf) and loose Bink videos. Every action reads the installed archives (or, for a video,
 * the loose file's header) and touches no engine state.
 *
 *   icon      snapCustomIcon / snapTileImage / weaponReticle: the decl's fields, each icon material resolved to
 *             its image (decoded to a PNG data URI when the image is a file; "vt" when it lives only in the
 *             virtual texture, which the page's material preview draws), and the reticle style.
 *   font      a font record (idf+ or idf*): header, every glyph's metrics and atlas rectangle, and the
 *             distance-field atlas fonts/<name>/<size>_df.tga as a grayscale PNG.
 *   swf       a .bswf movie: header, dictionary census, edit-text defaults, fonts, images, instance names and
 *             frame labels; with {"draw":1} also every character's geometry (shapes, morphs, static/edit text,
 *             fonts, images) and every sprite's placements including PlaceObject3 filters and morph ratios.
 *   swfatlas  the movie's atlas generated/swf/<stem>.bimage as a PNG.
 *   video     a base/video .bik/.bk2 header (Bink 1 or Bink 2), paired materials, and an initial decoded poster
 *             frame when bink2w64.dll is available.
 *   video_frame decodes a requested frame (0..frames-1) of a .bik/.bk2 via bink2w64.dll to an RGBA PNG data URI.
 *
 * Formats, from the installed 13954591 archives and the native readers:
 *   font   "idf+" (14-byte header: big-endian s16 pointSize, ascender, descender, alignment word, glyph count)
 *          or older "idf*" (12-byte header: pointSize, ascender, descender, glyph count); count * 10 glyph bytes
 *          (u8 width, u8 height, s8 top, s8 left, u8 xSkip, pad, u16le s, u16le t) and count * 4 character codes
 *          (u32le). The SWF text renderer places a glyph at pen + left and baseline - top, and advances by xSkip
 *          (Vulkan 0x14161cf00; loader 0x1417c42e0).
 *   bswf   "BSW" + version, u32 timestamp, f32 frame width and height, u16 frame rate (8.8), u32 atlas width and
 *          height; the root sprite, then u32 dictionary count and records of kind 0 empty, 1 image, 2 shape,
 *          3 morph, 4 sprite, 5 font, 6 text, 7 edit text (big-endian; strings are u32le length + bytes).
 *          Sprite commands are SWF tags (PlaceObject2/3, RemoveObject2, DoAction); shapes are triangle lists.
 *   bik    "BIK"/"KB2" + revision, u32le size - 8, frames, largest frame, frames, width, height, fps numerator,
 *          denominator, flags, audio tracks. */

#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset_inspect.h"
#include "asset_export.h"
#include "bcn.h"
#include "host_image.h"

/* ---------------------------------------------------------------- JSON helpers */

static void j_key(sh_text_buf *out, const char *k, int comma) { sh_asset_json_key(out, k, comma); }

static void j_int(sh_text_buf *out, long long v)
{
    char n[32];
    _snprintf_s(n, sizeof n, _TRUNCATE, "%lld", v);
    sh_text_append_str(out, n);
}

static void j_num(sh_text_buf *out, double v)
{
    char n[48];
    if (!(v == v) || v > 1e15 || v < -1e15) v = 0;
    _snprintf_s(n, sizeof n, _TRUNCATE, "%.4f", v);
    /* Trim trailing zeros and a bare point so 1.0000 reads 1. */
    size_t l = strlen(n);
    if (strchr(n, '.')) {
        while (l > 0 && n[l - 1] == '0') n[--l] = 0;
        if (l > 0 && n[l - 1] == '.') n[--l] = 0;
    }
    if (strcmp(n, "-0") == 0) strcpy_s(n, sizeof n, "0");
    sh_text_append_str(out, n);
}

static void j_bool(sh_text_buf *out, int v) { sh_text_append_str(out, v ? "true" : "false"); }

static int utf8_valid(const unsigned char *p, size_t n)
{
    for (size_t i = 0; i < n; ) {
        unsigned c = p[i];
        if (c < 0x80) { i++; continue; }
        size_t k;
        if (c >= 0xC2 && c <= 0xDF) k = 1;
        else if (c >= 0xE0 && c <= 0xEF) k = 2;
        else if (c >= 0xF0 && c <= 0xF4) k = 3;
        else return 0;
        if (n - i <= k) return 0;
        for (size_t j = 1; j <= k; j++) if ((p[i + j] & 0xC0) != 0x80) return 0;
        i += k + 1;
    }
    return 1;
}

/* A quoted JSON string from bytes that are UTF-8 or, failing that, Latin-1. */
static void j_text(sh_text_buf *out, const unsigned char *s, size_t n)
{
    if (utf8_valid(s, n)) { sh_json_append_quoted(out, (const char *)s, n); return; }
    char *u = (char *)malloc(n * 2u + 1u);
    if (!u) { out->oom = 1; return; }
    size_t w = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < 0x80) u[w++] = (char)s[i];
        else { u[w++] = (char)(0xC0 | (s[i] >> 6)); u[w++] = (char)(0x80 | (s[i] & 0x3F)); }
    }
    sh_json_append_quoted(out, u, w);
    free(u);
}

static void j_str(sh_text_buf *out, const char *s) { sh_asset_json_string(out, s); }

/* ---------------------------------------------------------------- PNG encoder (fixed-Huffman DEFLATE) */

typedef struct { unsigned char *p; size_t n, cap; int oom; unsigned long long bits; int nbits; } bitbuf;

static void bb_byte(bitbuf *b, unsigned char v)
{
    if (b->oom) return;
    if (b->n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 65536;
        unsigned char *p = (unsigned char *)realloc(b->p, cap);
        if (!p) { b->oom = 1; return; }
        b->p = p; b->cap = cap;
    }
    b->p[b->n++] = v;
}

/* Writes `n` bits of `v`, least significant first (DEFLATE order). */
static void bb_put(bitbuf *b, unsigned v, int n)
{
    b->bits |= (unsigned long long)v << b->nbits;
    b->nbits += n;
    while (b->nbits >= 8) { bb_byte(b, (unsigned char)b->bits); b->bits >>= 8; b->nbits -= 8; }
}

static void bb_flush(bitbuf *b) { if (b->nbits > 0) bb_byte(b, (unsigned char)b->bits); b->bits = 0; b->nbits = 0; }

static unsigned rev_bits(unsigned v, int n)
{
    unsigned r = 0;
    for (int i = 0; i < n; i++) { r = (r << 1) | (v & 1u); v >>= 1; }
    return r;
}

/* The fixed literal/length code for symbol 0..287, written most significant bit first. */
static void put_litlen(bitbuf *b, unsigned sym)
{
    if (sym < 144) bb_put(b, rev_bits(0x30 + sym, 8), 8);
    else if (sym < 256) bb_put(b, rev_bits(0x190 + sym - 144, 9), 9);
    else if (sym < 280) bb_put(b, rev_bits(sym - 256, 7), 7);
    else bb_put(b, rev_bits(0xC0 + sym - 280, 8), 8);
}

static const unsigned short LEN_BASE[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const unsigned char  LEN_EXTRA[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const unsigned short DIST_BASE[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const unsigned char  DIST_EXTRA[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

static void put_match(bitbuf *b, unsigned len, unsigned dist)
{
    int li = 28;
    while (li > 0 && LEN_BASE[li] > len) li--;
    put_litlen(b, 257u + (unsigned)li);
    if (LEN_EXTRA[li]) bb_put(b, len - LEN_BASE[li], LEN_EXTRA[li]);
    int di = 29;
    while (di > 0 && DIST_BASE[di] > dist) di--;
    bb_put(b, rev_bits((unsigned)di, 5), 5);
    if (DIST_EXTRA[di]) bb_put(b, dist - DIST_BASE[di], DIST_EXTRA[di]);
}

#define LZ_WINDOW  32768u
#define LZ_HASH    (1u << 15)
#define LZ_CHAIN   24

/* One final fixed-Huffman block over the whole input, LZ77 with hash chains. */
static int deflate_fixed(const unsigned char *in, size_t n, bitbuf *b)
{
    int *head = (int *)malloc(LZ_HASH * sizeof(int));
    int *prev = (int *)malloc(LZ_WINDOW * sizeof(int));
    if (!head || !prev) { free(head); free(prev); return 0; }
    for (unsigned i = 0; i < LZ_HASH; i++) head[i] = -1;
    bb_put(b, 1, 1);       /* BFINAL */
    bb_put(b, 1, 2);       /* BTYPE 01: fixed codes */
    size_t i = 0;
    while (i < n && !b->oom) {
        unsigned best = 0, bestd = 0;
        if (i + 3 <= n) {
            unsigned h = ((unsigned)in[i] << 10 ^ (unsigned)in[i + 1] << 5 ^ in[i + 2]) & (LZ_HASH - 1);
            int cand = head[h];
            size_t maxlen = n - i < 258 ? n - i : 258;
            for (int chain = 0; cand >= 0 && chain < LZ_CHAIN; chain++) {
                size_t dist = i - (size_t)cand;
                if (dist == 0 || dist > LZ_WINDOW - 1) break;
                if (in[cand + best] == in[i + best]) {
                    unsigned l = 0;
                    while (l < maxlen && in[cand + l] == in[i + l]) l++;
                    if (l > best) { best = l; bestd = (unsigned)dist; if (l == maxlen) break; }
                }
                int p = prev[(size_t)cand & (LZ_WINDOW - 1)];
                if (p >= cand) break;
                cand = p;
            }
            prev[i & (LZ_WINDOW - 1)] = head[h];
            head[h] = (int)i;
        }
        if (best >= 3) {
            put_match(b, best, bestd);
            /* Index the skipped positions so later matches can find them. */
            for (size_t k = i + 1; k < i + best && k + 3 <= n; k++) {
                unsigned h2 = ((unsigned)in[k] << 10 ^ (unsigned)in[k + 1] << 5 ^ in[k + 2]) & (LZ_HASH - 1);
                prev[k & (LZ_WINDOW - 1)] = head[h2];
                head[h2] = (int)k;
            }
            i += best;
        } else {
            put_litlen(b, in[i]);
            i++;
        }
    }
    put_litlen(b, 256);
    bb_flush(b);
    free(head);
    free(prev);
    return !b->oom;
}

static unsigned g_crc[256];
static INIT_ONCE g_crc_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK crc_init(PINIT_ONCE once, PVOID p, PVOID *ctx)
{
    (void)once; (void)p; (void)ctx;
    for (unsigned i = 0; i < 256; i++) {
        unsigned c = i;
        for (int k = 0; k < 8; k++) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_crc[i] = c;
    }
    return TRUE;
}

static unsigned crc32_of(const unsigned char *p, size_t n)
{
    unsigned c = 0xFFFFFFFFu;
    InitOnceExecuteOnce(&g_crc_once, crc_init, NULL, NULL);
    for (size_t i = 0; i < n; i++) c = g_crc[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static void put_be32(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }

static unsigned char paeth(unsigned char a, unsigned char b, unsigned char c)
{
    int p = (int)a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return (unsigned char)((pa <= pb && pa <= pc) ? a : pb <= pc ? b : c);
}

/* Encodes w x h pixels of `channels` bytes (1 gray, 4 RGBA) as a PNG whose filtered rows stay within max_raw
 * bytes. Returns malloc'd bytes or NULL. */
#define PNG_MAX_RAW (96u * 1024u * 1024u)
static unsigned char *png_encode_max(const unsigned char *px, unsigned w, unsigned h, int channels, size_t max_raw,
                                     size_t *out_len)
{
    *out_len = 0;
    if (!px || !w || !h || (channels != 1 && channels != 4)) return NULL;
    size_t stride = (size_t)w * (size_t)channels;
    if (stride + 1 > max_raw / h) return NULL;
    size_t raw_len = (stride + 1) * h;
    unsigned char *raw = (unsigned char *)malloc(raw_len);
    unsigned char *cand = (unsigned char *)malloc(stride * 4);
    if (!raw || !cand) { free(raw); free(cand); return NULL; }
    /* Per row: the filter (None, Sub, Up, Paeth) with the smallest sum of absolute signed residuals. */
    for (unsigned y = 0; y < h; y++) {
        const unsigned char *row = px + (size_t)y * stride, *up = y ? row - stride : NULL;
        unsigned long long score[4] = {0, 0, 0, 0};
        for (size_t x = 0; x < stride; x++) {
            unsigned char a = x >= (size_t)channels ? row[x - channels] : 0;
            unsigned char b = up ? up[x] : 0;
            unsigned char c = (up && x >= (size_t)channels) ? up[x - channels] : 0;
            unsigned char v[4] = { row[x], (unsigned char)(row[x] - a), (unsigned char)(row[x] - b),
                                   (unsigned char)(row[x] - paeth(a, b, c)) };
            for (int f = 0; f < 4; f++) {
                cand[(size_t)f * stride + x] = v[f];
                score[f] += (unsigned)abs((signed char)v[f]);
            }
        }
        int best = 0;
        for (int f = 1; f < 4; f++) if (score[f] < score[best]) best = f;
        static const unsigned char TYPE[4] = { 0, 1, 2, 4 };
        raw[(size_t)y * (stride + 1)] = TYPE[best];
        memcpy(raw + (size_t)y * (stride + 1) + 1, cand + (size_t)best * stride, stride);
    }
    free(cand);

    bitbuf z = {0};
    bb_byte(&z, 0x78); bb_byte(&z, 0x01);
    int ok = deflate_fixed(raw, raw_len, &z);
    unsigned a1 = 1, a2 = 0;
    for (size_t i = 0; i < raw_len; i++) { a1 = (a1 + raw[i]) % 65521u; a2 = (a2 + a1) % 65521u; }
    free(raw);
    unsigned adler = (a2 << 16) | a1;
    bb_byte(&z, (unsigned char)(adler >> 24)); bb_byte(&z, (unsigned char)(adler >> 16));
    bb_byte(&z, (unsigned char)(adler >> 8)); bb_byte(&z, (unsigned char)adler);
    if (!ok || z.oom || z.n > 0x7FFFFFFFu) { free(z.p); return NULL; }

    size_t total = 8 + 25 + 12 + z.n + 12;
    unsigned char *png = (unsigned char *)malloc(total);
    if (!png) { free(z.p); return NULL; }
    static const unsigned char SIG[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    size_t o = 0;
    memcpy(png, SIG, 8); o = 8;
    put_be32(png + o, 13); memcpy(png + o + 4, "IHDR", 4);
    put_be32(png + o + 8, w); put_be32(png + o + 12, h);
    png[o + 16] = 8; png[o + 17] = channels == 4 ? 6 : 0; png[o + 18] = 0; png[o + 19] = 0; png[o + 20] = 0;
    put_be32(png + o + 21, crc32_of(png + o + 4, 17)); o += 25;
    put_be32(png + o, (unsigned)z.n); memcpy(png + o + 4, "IDAT", 4); memcpy(png + o + 8, z.p, z.n);
    put_be32(png + o + 8 + z.n, crc32_of(png + o + 4, z.n + 4)); o += 12 + z.n;
    put_be32(png + o, 0); memcpy(png + o + 4, "IEND", 4); put_be32(png + o + 8, crc32_of(png + o + 4, 4)); o += 12;
    free(z.p);
    *out_len = o;
    return png;
}

static unsigned char *png_encode(const unsigned char *px, unsigned w, unsigned h, int channels, size_t *out_len)
{
    return png_encode_max(px, w, h, channels, PNG_MAX_RAW, out_len);
}

/* The Workbench's one compressing PNG writer, shared with asset_export.c (full-resolution files, larger cap). */
unsigned char *sh_asset_png_encode(const unsigned char *px, unsigned w, unsigned h, int channels, size_t *out_len)
{
    return png_encode_max(px, w, h, channels, SH_ASSET_PNG_MAX_RAW, out_len);
}

/* Appends "data:image/png;base64,..." as a JSON string. */
static void j_png_uri(sh_text_buf *out, const unsigned char *png, size_t n)
{
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char chunk[4096];
    size_t c = 0;
    sh_text_append_str(out, "\"data:image/png;base64,");
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned)png[i] << 16 | (i + 1 < n ? (unsigned)png[i + 1] << 8 : 0) | (i + 2 < n ? png[i + 2] : 0);
        chunk[c++] = B64[(v >> 18) & 63];
        chunk[c++] = B64[(v >> 12) & 63];
        chunk[c++] = i + 1 < n ? B64[(v >> 6) & 63] : '=';
        chunk[c++] = i + 2 < n ? B64[v & 63] : '=';
        if (c + 4 > sizeof chunk) { sh_text_append(out, chunk, c); c = 0; }
    }
    if (c) sh_text_append(out, chunk, c);
    sh_text_append(out, "\"", 1);
}

/* Encodes and appends; returns 0 (nothing appended) when encoding failed. */
static int j_pixels(sh_text_buf *out, const unsigned char *px, unsigned w, unsigned h, int channels)
{
    size_t n = 0;
    unsigned char *png = png_encode(px, w, h, channels, &n);
    if (!png) return 0;
    j_png_uri(out, png, n);
    free(png);
    return 1;
}

/* ---------------------------------------------------------------- .bimage decoding */

static unsigned rd_be32(const unsigned char *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }
static unsigned rd_le32(const unsigned char *p) { return (unsigned)p[3] << 24 | (unsigned)p[2] << 16 | (unsigned)p[1] << 8 | p[0]; }
static unsigned rd_be16(const unsigned char *p) { return (unsigned)p[0] << 8 | p[1]; }
static unsigned rd_le16(const unsigned char *p) { return (unsigned)p[1] << 8 | p[0]; }
static float rd_bef(const unsigned char *p) { unsigned v = rd_be32(p); float f; memcpy(&f, &v, 4); return f; }
static float rd_lef(const unsigned char *p) { unsigned v = rd_le32(p); float f; memcpy(&f, &v, 4); return f; }

#define BIM_FIRST   0x2Au
#define BIM_HEAD    0x14u
#define BIM_MAXSIDE 16384u

typedef struct {
    unsigned char *px;   /* w * h * channels */
    unsigned w, h, full_w, full_h, fmt, mips;
    int channels;        /* 1 gray (single-channel formats), 4 RGBA */
} bim_image;

/* Decodes face 0 of the largest mip whose longer side is at most max_side (the smallest mip when none is). */
static int bim_decode(const unsigned char *b, size_t n, unsigned max_side, bim_image *img, char *why, size_t why_cap)
{
    memset(img, 0, sizeof *img);
    if (n < BIM_FIRST + BIM_HEAD || memcmp(b + 4, "\x07MIB", 4) != 0)
        return sh_asset_fail(why, why_cap, "This image could not be read.");
    unsigned fmt = rd_le32(b + 0x20);
    size_t at = BIM_FIRST, pick = 0, last = 0;
    unsigned pw = 0, ph = 0, psize = 0, lw = 0, lh = 0, lsize = 0, mips = 0;
    int have = 0;
    /* Mips are listed largest first, level-major (a cube map lists its faces per level). */
    while (at + BIM_HEAD <= n) {
        unsigned face = rd_be32(b + at + 4), w = rd_be32(b + at + 8), h = rd_be32(b + at + 12), size = rd_be32(b + at + 16);
        if (!w || !h || w > BIM_MAXSIDE || h > BIM_MAXSIDE || size > n - at - BIM_HEAD) break;
        if (face == 0) {
            if (!mips) { img->full_w = w; img->full_h = h; }
            mips++;
            last = at + BIM_HEAD; lw = w; lh = h; lsize = size;
            if (!have && (w > h ? w : h) <= max_side) { pick = last; pw = w; ph = h; psize = size; have = 1; }
        }
        at += BIM_HEAD + size;
    }
    if (!mips) return sh_asset_fail(why, why_cap, "This image could not be read.");
    if (!have) { pick = last; pw = lw; ph = lh; psize = lsize; }
    img->fmt = fmt; img->w = pw; img->h = ph; img->mips = mips;
    const unsigned char *src = b + pick;
    size_t pixels = (size_t)pw * ph;
    /* Single-channel uncompressed images (font distance fields, L8/A8) stay 1-channel grayscale. */
    if ((fmt == 4 || fmt == 5 || fmt == 7) && psize == pixels) {
        img->channels = 1;
        img->px = (unsigned char *)malloc(psize);
        if (!img->px) return sh_asset_fail(why, why_cap, "There was not enough memory to show this image.");
        memcpy(img->px, src, psize);
        return 1;
    }
    /* Four-channel uncompressed RGBA8. */
    if ((fmt == 0 || fmt == 3) && psize == pixels * 4) {
        img->channels = 4;
        img->px = (unsigned char *)malloc(psize);
        if (!img->px) return sh_asset_fail(why, why_cap, "There was not enough memory to show this image.");
        memcpy(img->px, src, psize);
        return 1;
    }
    /* Two-channel uncompressed luminance + alpha (FMT_LUM8_ALPHA8 = 6): expand (L, A) -> (L, L, L, A). */
    if (fmt == 6 && psize == pixels * 2) {
        img->px = (unsigned char *)malloc(pixels * 4);
        if (!img->px) return sh_asset_fail(why, why_cap, "There was not enough memory to show this image.");
        for (size_t p = 0; p < pixels; p++) {
            unsigned char l = src[p * 2], a = src[p * 2 + 1];
            img->px[p * 4] = img->px[p * 4 + 1] = img->px[p * 4 + 2] = l;
            img->px[p * 4 + 3] = a;
        }
        img->channels = 4;
        return 1;
    }
    /* Route BCn (BC1=10, BC3=11, BC7=23, BC4=24) and any other format supported by bcn_decode(). */
    {
        size_t need = bcn_rgba_size(pw, ph);
        unsigned char *pad = need ? (unsigned char *)malloc(need) : NULL;
        if (pad && bcn_decode(fmt, src, psize, pw, ph, pad)) {
            img->px = (unsigned char *)malloc(pixels * 4);
            if (!img->px) { free(pad); return sh_asset_fail(why, why_cap, "There was not enough memory to show this image."); }
            unsigned padw = BCN_PAD(pw);
            for (unsigned y = 0; y < ph; y++) memcpy(img->px + (size_t)y * pw * 4, pad + ((size_t)y * padw) * 4, (size_t)pw * 4);
            free(pad);
            img->channels = 4;
            return 1;
        }
        free(pad);
    }
    /* Fallback for raw single-channel or four-channel payloads whose format code is unlisted. */
    if (psize == pixels || psize == pixels * 4) {
        img->channels = psize == pixels ? 1 : 4;
        img->px = (unsigned char *)malloc(psize);
        if (!img->px) return sh_asset_fail(why, why_cap, "There was not enough memory to show this image.");
        memcpy(img->px, src, psize);
        return 1;
    }
    return sh_asset_fail(why, why_cap, "This image uses a format the Workbench cannot show yet.");
}

/* Box-filters by an integer factor in place of a new buffer; returns 0 on memory failure. */
static int bim_shrink(bim_image *img, unsigned factor)
{
    if (factor <= 1) return 1;
    unsigned dw = (img->w + factor - 1) / factor, dh = (img->h + factor - 1) / factor;
    int ch = img->channels;
    unsigned char *d = (unsigned char *)malloc((size_t)dw * dh * ch);
    if (!d) return 0;
    for (unsigned y = 0; y < dh; y++)
        for (unsigned x = 0; x < dw; x++)
            for (int c = 0; c < ch; c++) {
                unsigned acc = 0, cnt = 0;
                for (unsigned yy = y * factor; yy < (y + 1) * factor && yy < img->h; yy++)
                    for (unsigned xx = x * factor; xx < (x + 1) * factor && xx < img->w; xx++) {
                        acc += img->px[((size_t)yy * img->w + xx) * ch + c]; cnt++;
                    }
                d[((size_t)y * dw + x) * ch + c] = (unsigned char)(cnt ? acc / cnt : 0);
            }
    free(img->px);
    img->px = d; img->w = dw; img->h = dh;
    return 1;
}

/* The request's SnapMap/Campaign preference, applied to a related row of another kind. */
static int related_kind(const sh_asset_request *req, int kind)
{
    return kind | (req->kind & ~SH_ASSET_KIND_MASK);
}

/* Reads an image row by name (sampler suffixes allowed) and decodes it. */
static int read_image(const sh_asset_request *req, const char *name, unsigned max_side, bim_image *img,
                      sh_imgpreview_record *rec, char *why, size_t why_cap)
{
    unsigned char *bytes = NULL;
    size_t len = 0;
    int r = sh_imgpreview_read_record(related_kind(req, SH_ASSET_IMAGE), name, SH_ASSETS_READ_MAX, rec, &bytes, &len);
    if (r != SH_IMGPREVIEW_READ_OK) {
        free(bytes);
        return sh_asset_fail(why, why_cap, r == SH_IMGPREVIEW_READ_TOO_LARGE ? "This image is too large to show here."
                                                                              : "This image is not in the game's files.");
    }
    int ok = bim_decode(bytes, len, max_side, img, why, why_cap);
    free(bytes);
    return ok;
}

/* ---------------------------------------------------------------- decl fields (icons and reticles) */

typedef struct { char key[96]; char value[256]; } decl_field;

static size_t skip_space(const char *t, size_t n, size_t i)
{
    for (;;) {
        while (i < n && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n' || t[i] == '\f')) i++;
        if (i + 1 < n && t[i] == '/' && t[i + 1] == '/') { while (i < n && t[i] != '\n') i++; continue; }
        if (i + 1 < n && t[i] == '/' && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(t[i] == '*' && t[i + 1] == '/')) i++;
            i = i + 2 <= n ? i + 2 : n;
            continue;
        }
        return i;
    }
}

/* One token: a quoted string (without quotes), or a run of non-separator characters. */
static size_t take_token(const char *t, size_t n, size_t i, char *out, size_t cap, int *quoted)
{
    size_t w = 0;
    *quoted = 0;
    if (i < n && t[i] == '"') {
        *quoted = 1;
        i++;
        while (i < n && t[i] != '"') { if (w + 1 < cap) out[w++] = t[i]; i++; }
        if (i < n) i++;
    } else {
        while (i < n && !strchr(" \t\r\n\f={};\"", t[i])) { if (w + 1 < cap) out[w++] = t[i]; i++; }
    }
    out[w] = 0;
    return i;
}

/* Flattens `key = value;` pairs, nested blocks joined with '.', and drops the outer "edit." prefix. */
static int decl_fields(const char *t, size_t n, decl_field *f, int max)
{
    char path[8][96];
    int depth = 0, count = 0;
    size_t i = 0;
    while (i < n && count < max) {
        i = skip_space(t, n, i);
        if (i >= n) break;
        if (t[i] == '{') { i++; continue; }        /* the outer brace, or an anonymous block */
        if (t[i] == '}') { if (depth > 0) depth--; i++; continue; }
        if (t[i] == ';' || t[i] == '=') { i++; continue; }
        char key[96]; int q;
        size_t after = take_token(t, n, i, key, sizeof key, &q);
        if (after == i) { i++; continue; }
        i = skip_space(t, n, after);
        if (i >= n || t[i] != '=') continue;
        i = skip_space(t, n, i + 1);
        if (i < n && t[i] == '{') {
            if (depth < 8) strncpy_s(path[depth], sizeof path[depth], key, _TRUNCATE);
            depth++;
            i++;
            continue;
        }
        char value[256];
        after = take_token(t, n, i, value, sizeof value, &q);
        i = after > i ? after : i + 1;
        char full[96] = "";
        for (int d = 0; d < depth && d < 8; d++) {
            if (d == 0 && strcmp(path[0], "edit") == 0) continue;
            strncat_s(full, sizeof full, path[d], _TRUNCATE);
            strncat_s(full, sizeof full, ".", _TRUNCATE);
        }
        strncat_s(full, sizeof full, key, _TRUNCATE);
        strncpy_s(f[count].key, sizeof f[count].key, full, _TRUNCATE);
        strncpy_s(f[count].value, sizeof f[count].value, value, _TRUNCATE);
        count++;
    }
    return count;
}

/* The image a material decl draws: the best-ranked *map field (as the material preview ranks them), else its
 * virtual texture source. */
static const char *const MAP_PREF[] = { "texturemap", "transmap", "transsortmap", "transatlasmap",
    "virtualtransmap", "basecolormap", "albedomap", "diffusemap", "colormap", "sparediffusemap", NULL };

static int material_image(const char *t, size_t n, char *out, size_t cap, int *vt)
{
    char best[256] = "", vtname[256] = "";
    int best_rank = 9999;
    size_t i = 0;
    *vt = 0;
    while (i < n) {
        while (i < n && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n')) i++;
        size_t ks = i;
        while (i < n && t[i] >= 'a' && t[i] <= 'z') i++;
        size_t kl = i - ks;
        if (kl >= 4 && kl < 64 && memcmp(t + i - 3, "map", 3) == 0) {
            char key[64];
            memcpy(key, t + ks, kl); key[kl] = 0;
            while (i < n && (t[i] == ' ' || t[i] == '\t')) i++;
            size_t vs = i;
            if (i < n && t[i] == '"') { vs = ++i; while (i < n && t[i] != '"') i++; }
            else while (i < n && !strchr(" \t\r\n", t[i])) i++;
            size_t vl = i - vs;
            if (vl && vl < 250 && t[vs] != '_' && t[vs] != '{') {
                if (strcmp(key, "virtualtexturemap") == 0) { memcpy(vtname, t + vs, vl); vtname[vl] = 0; }
                else {
                    int rank = 500;
                    for (int p = 0; MAP_PREF[p]; p++) if (strcmp(key, MAP_PREF[p]) == 0) { rank = p; break; }
                    if (rank < 500 && rank < best_rank) { best_rank = rank; memcpy(best, t + vs, vl); best[vl] = 0; }
                }
            }
        }
        while (i < n && t[i] != '\n') i++;
    }
    if (best[0]) { strncpy_s(out, cap, best, _TRUNCATE); return 1; }
    if (vtname[0]) { strncpy_s(out, cap, vtname, _TRUNCATE); *vt = 1; return 1; }
    return 0;
}

/* An image row for `name`, also trying it without a .tga extension. */
static int find_image_name(const sh_asset_request *req, const char *name, char *out, size_t cap)
{
    sh_imgpreview_record rec;
    if (sh_imgpreview_lookup(related_kind(req, SH_ASSET_IMAGE), name, &rec)) {
        strncpy_s(out, cap, rec.name ? rec.name : "", _TRUNCATE);
        return 1;
    }
    size_t l = strlen(name);
    if (l > 4 && _stricmp(name + l - 4, ".tga") == 0 && l - 4 < cap) {
        char stem[256];
        if (l - 4 >= sizeof stem) return 0;
        memcpy(stem, name, l - 4); stem[l - 4] = 0;
        if (sh_imgpreview_lookup(related_kind(req, SH_ASSET_IMAGE), stem, &rec)) {
            strncpy_s(out, cap, rec.name ? rec.name : "", _TRUNCATE);
            return 1;
        }
    }
    return 0;
}

#define ICON_MAX_SIDE 1024u
#define ICON_FIELDS   128

/* args: {"role": "paletteIcon" | "modelIcon" | "image"} picks which material to decode (default the first). */
static int media_icon(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    unsigned char *bytes = NULL;
    size_t len = 0;
    if ((req->kind & SH_ASSET_KIND_MASK) != SH_ASSET_ICON)
        return sh_asset_fail(why, why_cap, "This asset is not an icon.");
    if (!sh_asset_read(req, 256u * 1024u, &rec, &bytes, &len, why, why_cap)) return 0;
    decl_field *f = (decl_field *)calloc(ICON_FIELDS, sizeof *f);
    if (!f) { free(bytes); return sh_asset_fail(why, why_cap, "There was not enough memory to show this asset."); }
    int nf = decl_fields((const char *)bytes, len, f, ICON_FIELDS);
    free(bytes);
    char want[32] = "";
    sh_asset_arg_string(req, "role", want, sizeof want);

    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    j_key(out, "fields", 1);
    sh_text_append(out, "[", 1);
    for (int i = 0; i < nf; i++) {
        if (i) sh_text_append(out, ",", 1);
        sh_text_append(out, "[", 1);
        j_text(out, (const unsigned char *)f[i].key, strlen(f[i].key));
        sh_text_append(out, ",", 1);
        j_text(out, (const unsigned char *)f[i].value, strlen(f[i].value));
        sh_text_append(out, "]", 1);
    }
    sh_text_append(out, "]", 1);

    /* Each material-valued field, resolved; the requested (or first) one with a file image is decoded. */
    static const char *const ROLES[] = { "paletteIcon", "modelIcon", "image", NULL };
    int decoded = 0, listed = 0;
    j_key(out, "images", 1);
    sh_text_append(out, "[", 1);
    for (int r = 0; ROLES[r]; r++) {
        const char *material = NULL;
        for (int i = 0; i < nf; i++) if (strcmp(f[i].key, ROLES[r]) == 0) material = f[i].value;
        if (!material || !material[0]) continue;
        char image[256] = "";
        int vt = 0, has_material = 0, has_image = 0;
        unsigned char *mb = NULL;
        size_t ml = 0;
        sh_imgpreview_record mrec;
        if (sh_imgpreview_read_record(related_kind(req, SH_ASSET_MATERIAL), material, 256u * 1024u, &mrec, &mb, &ml)
                == SH_IMGPREVIEW_READ_OK) {
            char src[256];
            has_material = 1;
            if (material_image((const char *)mb, ml, src, sizeof src, &vt)) has_image = find_image_name(req, src, image, sizeof image);
        }
        free(mb);
        if (!has_material) has_image = find_image_name(req, material, image, sizeof image);
        if (listed++) sh_text_append(out, ",", 1);
        sh_text_append(out, "{", 1);
        j_key(out, "role", 0); j_str(out, ROLES[r]);
        j_key(out, "material", 1); j_text(out, (const unsigned char *)material, strlen(material));
        j_key(out, "hasMaterial", 1); j_bool(out, has_material);
        j_key(out, "image", 1);
        if (has_image) j_text(out, (const unsigned char *)image, strlen(image)); else sh_text_append_str(out, "null");
        j_key(out, "vt", 1); j_bool(out, !has_image && has_material);
        int pick = !decoded && has_image && (!want[0] || strcmp(want, ROLES[r]) == 0);
        if (pick) {
            bim_image img;
            sh_imgpreview_record irec;
            char iwhy[SH_ASSETS_WHY_MAX];
            if (read_image(req, image, ICON_MAX_SIDE, &img, &irec, iwhy, sizeof iwhy)) {
                unsigned char *rgba = img.px;
                if (img.channels == 1) {
                    rgba = (unsigned char *)malloc((size_t)img.w * img.h * 4);
                    if (rgba) for (size_t p = 0; p < (size_t)img.w * img.h; p++) {
                        rgba[p * 4] = rgba[p * 4 + 1] = rgba[p * 4 + 2] = 255; rgba[p * 4 + 3] = img.px[p];
                    }
                }
                j_key(out, "w", 1); j_int(out, img.w);
                j_key(out, "h", 1); j_int(out, img.h);
                j_key(out, "fullW", 1); j_int(out, img.full_w);
                j_key(out, "fullH", 1); j_int(out, img.full_h);
                j_key(out, "format", 1); j_int(out, img.fmt);
                j_key(out, "mips", 1); j_int(out, img.mips);
                if (rgba) {
                    size_t mark = out->n;
                    j_key(out, "uri", 1);
                    if (!j_pixels(out, rgba, img.w, img.h, 4)) { out->n = mark; if (out->p) out->p[mark] = 0; }
                    else decoded = 1;
                }
                if (rgba != img.px) free(rgba);
                free(img.px);
            } else {
                j_key(out, "why", 1); j_str(out, iwhy);
            }
        }
        sh_text_append(out, "}", 1);
    }
    sh_text_append(out, "]", 1);

    /* A reticle draws through the HUD reticle movie: name the movie its folder uses. */
    if (rec.type && strcmp(rec.type, "weaponReticle") == 0) {
        const char *style = "";
        for (int i = 0; i < nf; i++) if (strcmp(f[i].key, "style") == 0) style = f[i].value;
        j_key(out, "reticle", 1);
        sh_text_append(out, "{", 1);
        j_key(out, "style", 0); j_text(out, (const unsigned char *)style, strlen(style));
        j_key(out, "movie", 1);
        j_str(out, _strnicmp(rec.name, "weaponreticle/mp/", 17) == 0 ? "swf/mp_reticle.swf" : "swf/reticle.swf");
        sh_text_append(out, "}", 1);
    }
    sh_text_append(out, "}", 1);
    free(f);
    return 1;
}

/* ---------------------------------------------------------------- font */

#define FONT_HEAD_OLD  12u
#define FONT_HEAD      14u
#define FONT_GLYPH     10u
#define FONT_ATLAS_MAX 2048u

static int media_font(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    unsigned char *b = NULL;
    size_t n = 0;
    if (!sh_asset_read(req, 4u * 1024u * 1024u, &rec, &b, &n, why, why_cap)) return 0;
    if (n < FONT_HEAD_OLD || memcmp(b, "idf", 3) != 0) { free(b); return sh_asset_fail(why, why_cap, "This font could not be read."); }
    if (b[3] != '+' && b[3] != '*') { free(b); return sh_asset_fail(why, why_cap, "This font uses an older format the game no longer reads."); }
    int is_plus = (b[3] == '+');
    size_t head = is_plus ? FONT_HEAD : FONT_HEAD_OLD;
    if (n < head) { free(b); return sh_asset_fail(why, why_cap, "This font could not be read."); }
    int point = (short)rd_be16(b + 4), asc = (short)rd_be16(b + 6), desc = (short)rd_be16(b + 8);
    int extra = is_plus ? (short)rd_be16(b + 10) : 0;
    int count = (short)rd_be16(b + (is_plus ? 12 : 10));
    if (count < 0 || (size_t)count * 14u > n - head) { free(b); return sh_asset_fail(why, why_cap, "This font could not be read."); }
    const unsigned char *gl = b + head, *codes = gl + (size_t)count * FONT_GLYPH;

    /* The loader's file stem: the font name with spaces and hyphens as underscores. */
    char stem[160];
    strncpy_s(stem, sizeof stem, rec.name ? rec.name : (req->name ? req->name : ""), _TRUNCATE);
    for (char *c = stem; *c; c++) if (*c == ' ' || *c == '-') *c = '_';
    char atlas[256] = "", tried[256];
    static const char *const FORMS[] = { "fonts/%s/%d_df.tga", "fonts/%s/%d.tga", NULL };
    for (int k = 0; FORMS[k] && !atlas[0]; k++) {
        _snprintf_s(tried, sizeof tried, _TRUNCATE, FORMS[k], stem, point);
        find_image_name(req, tried, atlas, sizeof atlas);
    }

    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    j_key(out, "pointSize", 1); j_int(out, point);
    j_key(out, "ascender", 1); j_int(out, asc);
    j_key(out, "descender", 1); j_int(out, desc);
    j_key(out, "alignWord", 1); j_int(out, extra);
    j_key(out, "glyphCount", 1); j_int(out, count);
    j_key(out, "distanceField", 1); j_bool(out, atlas[0] && strstr(atlas, "_df.tga") != NULL);
    j_key(out, "glyphs", 1);
    sh_text_append(out, "[", 1);
    for (int i = 0; i < count; i++) {
        const unsigned char *g = gl + (size_t)i * FONT_GLYPH;
        if (i) sh_text_append(out, ",", 1);
        sh_text_append(out, "[", 1);
        j_int(out, rd_le32(codes + (size_t)i * 4)); sh_text_append(out, ",", 1);
        j_int(out, g[0]); sh_text_append(out, ",", 1);
        j_int(out, g[1]); sh_text_append(out, ",", 1);
        j_int(out, (signed char)g[2]); sh_text_append(out, ",", 1);
        j_int(out, (signed char)g[3]); sh_text_append(out, ",", 1);
        j_int(out, g[4]); sh_text_append(out, ",", 1);
        j_int(out, rd_le16(g + 6)); sh_text_append(out, ",", 1);
        j_int(out, rd_le16(g + 8));
        sh_text_append(out, "]", 1);
    }
    sh_text_append(out, "]", 1);
    free(b);

    /* The materials the loader requests by name: the glyph material and the optional SnapMap ones. */
    char mname[256];
    sh_imgpreview_record mrec;
    j_key(out, "materials", 1);
    sh_text_append(out, "[", 1);
    static const char *const MATS[] = { "fonts/%s/%d_df.tga", "snapmap/%s_worldText", "snapmap/%s_snapLabel", NULL };
    for (int k = 0; MATS[k]; k++) {
        if (k == 0) _snprintf_s(mname, sizeof mname, _TRUNCATE, MATS[k], stem, point);
        else _snprintf_s(mname, sizeof mname, _TRUNCATE, MATS[k], stem);
        if (k) sh_text_append(out, ",", 1);
        sh_text_append(out, "{", 1);
        j_key(out, "name", 0); j_str(out, mname);
        j_key(out, "present", 1); j_bool(out, sh_imgpreview_lookup(related_kind(req, SH_ASSET_MATERIAL), mname, &mrec));
        sh_text_append(out, "}", 1);
    }
    sh_text_append(out, "]", 1);

    j_key(out, "atlas", 1);
    if (!atlas[0]) {
        sh_text_append_str(out, "null");
        j_key(out, "atlasWhy", 1); j_str(out, "This font's glyph image is not in the game's files.");
    } else {
        bim_image img;
        sh_imgpreview_record irec;
        char iwhy[SH_ASSETS_WHY_MAX];
        if (!read_image(req, atlas, BIM_MAXSIDE, &img, &irec, iwhy, sizeof iwhy)) {
            sh_text_append_str(out, "null");
            j_key(out, "atlasWhy", 1); j_str(out, iwhy);
        } else {
            unsigned full = img.w > img.h ? img.w : img.h, factor = 1;
            while (full / factor > FONT_ATLAS_MAX) factor++;
            unsigned fw = img.w, fh = img.h;
            /* A single-channel distance field stays gray; an RGBA atlas keeps its alpha as the coverage. */
            if (img.channels == 4) {
                unsigned char *g1 = (unsigned char *)malloc((size_t)img.w * img.h);
                if (g1) { for (size_t p = 0; p < (size_t)img.w * img.h; p++) g1[p] = img.px[p * 4 + 3]; free(img.px); img.px = g1; img.channels = 1; }
            }
            if (img.channels != 1 || !bim_shrink(&img, factor)) {
                free(img.px);
                sh_text_append_str(out, "null");
                j_key(out, "atlasWhy", 1); j_str(out, "There was not enough memory to show this font's glyph image.");
            } else {
                sh_text_append(out, "{", 1);
                j_key(out, "image", 0); j_text(out, (const unsigned char *)atlas, strlen(atlas));
                j_key(out, "w", 1); j_int(out, fw);
                j_key(out, "h", 1); j_int(out, fh);
                j_key(out, "scale", 1); j_int(out, factor);
                j_key(out, "format", 1); j_int(out, img.fmt);
                size_t mark = out->n;
                j_key(out, "uri", 1);
                if (!j_pixels(out, img.px, img.w, img.h, 1)) { out->n = mark; if (out->p) out->p[mark] = 0; }
                sh_text_append(out, "}", 1);
                free(img.px);
            }
        }
    }
    sh_text_append(out, "}", 1);
    return 1;
}

/* ---------------------------------------------------------------- .bswf movies */

typedef struct { const unsigned char *b; size_t n, at; int bad; } rd_t;

static int need(rd_t *r, size_t k) { if (r->bad || k > r->n - r->at) { r->bad = 1; return 0; } return 1; }
static unsigned r_u8(rd_t *r) { if (!need(r, 1)) return 0; return r->b[r->at++]; }
static unsigned r_u16(rd_t *r) { if (!need(r, 2)) return 0; unsigned v = rd_be16(r->b + r->at); r->at += 2; return v; }
static unsigned r_u32(rd_t *r) { if (!need(r, 4)) return 0; unsigned v = rd_be32(r->b + r->at); r->at += 4; return v; }
static float r_f32(rd_t *r) { if (!need(r, 4)) return 0; float v = rd_bef(r->b + r->at); r->at += 4; return v; }
static const unsigned char *r_take(rd_t *r, size_t k) { if (!need(r, k)) return NULL; const unsigned char *p = r->b + r->at; r->at += k; return p; }
/* A u32le-prefixed string. */
static const unsigned char *r_str(rd_t *r, unsigned *len)
{
    if (!need(r, 4)) { *len = 0; return NULL; }
    unsigned l = rd_le32(r->b + r->at); r->at += 4;
    *len = l;
    return r_take(r, l);
}
/* A u32 count of `stride`-byte elements. */
static const unsigned char *r_array(rd_t *r, size_t stride, unsigned *count)
{
    unsigned c = r_u32(r);
    if (r->bad || (stride && c > (r->n - r->at) / stride)) { r->bad = 1; *count = 0; return NULL; }
    *count = c;
    return r_take(r, (size_t)c * stride);
}

typedef struct { unsigned tag, len; const unsigned char *data; } swf_cmd;
typedef struct {
    unsigned frames;
    const unsigned char *offsets;   /* frames + 1 big-endian u32 command indices */
    unsigned nlabels;
    const unsigned char *labels;    /* start of the label records */
    unsigned ncmds;
    swf_cmd *cmds;
    unsigned ninit;
} swf_sprite;

typedef struct {
    unsigned kind;
    const unsigned char *rec;       /* the record body, after its kind */
    size_t len;
    swf_sprite sprite;              /* kind 4 */
} swf_entry;

typedef struct {
    const unsigned char *b; size_t n;
    unsigned version, timestamp, rate, atlas_w, atlas_h;
    float width, height;
    swf_sprite root;
    unsigned count;
    swf_entry *dict;
} swf_movie;

#define SWF_MAX_DICT  200000u
#define SWF_MAX_CMDS  4000000u

static int read_sprite(rd_t *r, swf_sprite *s)
{
    memset(s, 0, sizeof *s);
    s->frames = r_u16(r);
    unsigned count = r_u32(r);
    if (r->bad || count != s->frames + 1) { r->bad = 1; return 0; }
    s->offsets = r_take(r, (size_t)count * 4);
    s->nlabels = r_u32(r);
    s->labels = r->b + r->at;
    for (unsigned i = 0; i < s->nlabels && !r->bad; i++) { unsigned l; r_u32(r); r_str(r, &l); }
    s->ncmds = r_u32(r);
    if (r->bad || s->ncmds > SWF_MAX_CMDS || s->ncmds > (r->n - r->at) / 8) { r->bad = 1; return 0; }
    if (rd_be32(s->offsets + (size_t)s->frames * 4) != s->ncmds) { r->bad = 1; return 0; }
    if (s->ncmds) {
        s->cmds = (swf_cmd *)malloc((size_t)s->ncmds * sizeof *s->cmds);
        if (!s->cmds) { r->bad = 1; return 0; }
    }
    for (unsigned i = 0; i < s->ncmds && !r->bad; i++) {
        s->cmds[i].tag = r_u32(r);
        s->cmds[i].len = r_u32(r);
        s->cmds[i].data = r_take(r, s->cmds[i].len);
    }
    s->ninit = r_u32(r);
    for (unsigned i = 0; i < s->ninit && !r->bad; i++) { unsigned l = r_u32(r); r_take(r, l); }
    return !r->bad;
}

static void skip_record(rd_t *r, unsigned kind)
{
    unsigned c, l;
    switch (kind) {
    case 0: return;
    case 1: r_str(r, &l); r_take(r, 32); return;
    case 2: case 3: {
        r_take(r, 32);
        unsigned fills = r_u32(r);
        for (unsigned i = 0; i < fills && !r->bad; i++) {
            r_take(r, 58);
            unsigned g = r_u8(r);
            r_take(r, (size_t)g * 10 + 6);
            r_array(r, 8, &c); r_array(r, 8, &c); r_array(r, 2, &c);
        }
        unsigned lines = r_u32(r);
        for (unsigned i = 0; i < lines && !r->bad; i++) { r_take(r, 12); r_array(r, 8, &c); r_array(r, 8, &c); r_array(r, 2, &c); }
        return;
    }
    case 5: {
        r_str(r, &l); r_take(r, 6);
        unsigned glyphs = r_u32(r);
        for (unsigned i = 0; i < glyphs && !r->bad; i++) { r_take(r, 4); r_array(r, 8, &c); r_array(r, 2, &c); }
        return;
    }
    case 6: r_take(r, 40); r_array(r, 15, &c); r_array(r, 8, &c); return;
    case 7: r_take(r, 42); r_str(r, &l); r_str(r, &l); return;
    default: r->bad = 1; return;
    }
}

static void swf_free(swf_movie *m)
{
    free(m->root.cmds);
    if (m->dict) for (unsigned i = 0; i < m->count; i++) free(m->dict[i].sprite.cmds);
    free(m->dict);
    memset(m, 0, sizeof *m);
}

static int swf_parse(const unsigned char *b, size_t n, swf_movie *m)
{
    memset(m, 0, sizeof *m);
    m->b = b; m->n = n;
    if (n < 26 || memcmp(b, "BSW", 3) != 0) return 0;
    m->version = b[3];
    m->timestamp = rd_be32(b + 4);
    m->width = rd_bef(b + 8);
    m->height = rd_bef(b + 12);
    m->rate = rd_be16(b + 16);
    m->atlas_w = rd_be32(b + 18);
    m->atlas_h = rd_be32(b + 22);
    rd_t r = { b, n, 26, 0 };
    if (!read_sprite(&r, &m->root)) { swf_free(m); return 0; }
    m->count = r_u32(&r);
    if (r.bad || m->count > SWF_MAX_DICT || m->count > n - r.at) { swf_free(m); return 0; }
    if (m->count) {
        m->dict = (swf_entry *)calloc(m->count, sizeof *m->dict);
        if (!m->dict) { swf_free(m); return 0; }
    }
    for (unsigned i = 0; i < m->count && !r.bad; i++) {
        swf_entry *e = &m->dict[i];
        e->kind = r_u32(&r);
        size_t start = r.at;
        if (e->kind == 4) read_sprite(&r, &e->sprite);
        else skip_record(&r, e->kind);
        e->rec = b + start;
        e->len = r.at - start;
    }
    if (r.bad || r.at != n) { swf_free(m); return 0; }
    return 1;
}

/* ---- SWF tag decoding (PlaceObject2/3, RemoveObject2, DoAction) ---- */

typedef struct { const unsigned char *b; size_t n, pos; int bad; } bits_t;   /* pos in bits */

static unsigned b_u(bits_t *s, int k)
{
    unsigned v = 0;
    for (int i = 0; i < k; i++) {
        if ((s->pos >> 3) >= s->n) { s->bad = 1; return 0; }
        v = (v << 1) | ((s->b[s->pos >> 3] >> (7 - (s->pos & 7))) & 1u);
        s->pos++;
    }
    return v;
}
static int b_s(bits_t *s, int k) { if (!k) return 0; unsigned v = b_u(s, k); if (k < 32 && (v & (1u << (k - 1)))) v |= ~0u << k; return (int)v; }
static size_t b_align(bits_t *s) { s->pos = (s->pos + 7) & ~(size_t)7; return s->pos >> 3; }

#define SWF_MAX_FILTERS 16u

typedef struct {
    unsigned id;
    unsigned char c[4], hc[4];
    double bx, by, an, ds, st, dv, bi;
    unsigned flags, mx, my;
    float cm[20];
} swf_filter;

typedef struct {
    int remove, move, has_char, has_matrix, has_cx, has_ratio, has_name, has_clip;
    unsigned depth, ch, ratio, clip_depth, blend, nfilters;
    double m[6];          /* a, b, c, d, tx, ty in pixels: x' = a x + c y + tx, y' = b x + d y + ty */
    int cx[8];            /* multiply r g b a (256 = 1), add r g b a */
    const unsigned char *name; size_t name_len;
    swf_filter filters[SWF_MAX_FILTERS];
} swf_place;

static size_t c_string(const unsigned char *d, size_t n, size_t at, const unsigned char **s, size_t *l)
{
    size_t e = at;
    while (e < n && d[e]) e++;
    if (e >= n) return (size_t)-1;
    *s = d + at; *l = e - at;
    return e + 1;
}

/* Parses a PlaceObject3 filter list into p->filters; returns the offset after it or (size_t)-1. */
static size_t parse_filters(const unsigned char *d, size_t n, size_t at, swf_place *p)
{
    if (at >= n) return (size_t)-1;
    unsigned count = d[at++];
    for (unsigned f = 0; f < count; f++) {
        if (at >= n) return (size_t)-1;
        unsigned id = d[at++];
        size_t k;
        swf_filter flt;
        memset(&flt, 0, sizeof flt);
        flt.id = id;
        switch (id) {
        case 0: {                 /* drop shadow (23 bytes) */
            k = 23;
            if (k > n - at) return (size_t)-1;
            memcpy(flt.c, d + at, 4);
            flt.bx = (double)(int)rd_le32(d + at + 4) / 65536.0;
            flt.by = (double)(int)rd_le32(d + at + 8) / 65536.0;
            flt.an = (double)(int)rd_le32(d + at + 12) / 65536.0;
            flt.ds = (double)(int)rd_le32(d + at + 16) / 65536.0;
            flt.st = (double)(short)rd_le16(d + at + 20) / 256.0;
            flt.flags = d[at + 22];
            break;
        }
        case 1: {                 /* blur (9 bytes) */
            k = 9;
            if (k > n - at) return (size_t)-1;
            flt.bx = (double)(int)rd_le32(d + at) / 65536.0;
            flt.by = (double)(int)rd_le32(d + at + 4) / 65536.0;
            flt.flags = d[at + 8] >> 3;
            break;
        }
        case 2: {                 /* glow (15 bytes) */
            k = 15;
            if (k > n - at) return (size_t)-1;
            memcpy(flt.c, d + at, 4);
            flt.bx = (double)(int)rd_le32(d + at + 4) / 65536.0;
            flt.by = (double)(int)rd_le32(d + at + 8) / 65536.0;
            flt.st = (double)(short)rd_le16(d + at + 12) / 256.0;
            flt.flags = d[at + 14];
            break;
        }
        case 3: {                 /* bevel (27 bytes) */
            k = 27;
            if (k > n - at) return (size_t)-1;
            memcpy(flt.c, d + at, 4);
            memcpy(flt.hc, d + at + 4, 4);
            flt.bx = (double)(int)rd_le32(d + at + 8) / 65536.0;
            flt.by = (double)(int)rd_le32(d + at + 12) / 65536.0;
            flt.an = (double)(int)rd_le32(d + at + 16) / 65536.0;
            flt.ds = (double)(int)rd_le32(d + at + 20) / 65536.0;
            flt.st = (double)(short)rd_le16(d + at + 24) / 256.0;
            flt.flags = d[at + 26];
            break;
        }
        case 4: case 7: {         /* gradient glow / bevel */
            if (at >= n) return (size_t)-1;
            unsigned colors = d[at++];
            k = (size_t)colors * 5 + 19;
            if (k > n - at) return (size_t)-1;
            /* Keep the strongest-alpha stop as the representative color for 2D canvas preview. */
            unsigned best_a = 0;
            for (unsigned ci = 0; ci < colors; ci++) {
                const unsigned char *col = d + at + (size_t)ci * 4;
                if (ci == 0 || col[3] >= best_a) { memcpy(flt.c, col, 4); best_a = col[3]; }
            }
            size_t tail = at + (size_t)colors * 5;
            flt.bx = (double)(int)rd_le32(d + tail) / 65536.0;
            flt.by = (double)(int)rd_le32(d + tail + 4) / 65536.0;
            flt.an = (double)(int)rd_le32(d + tail + 8) / 65536.0;
            flt.ds = (double)(int)rd_le32(d + tail + 12) / 65536.0;
            flt.st = (double)(short)rd_le16(d + tail + 16) / 256.0;
            flt.flags = d[tail + 18];
            break;
        }
        case 5: {                 /* convolution */
            if (at + 2 > n) return (size_t)-1;
            flt.mx = d[at]; flt.my = d[at + 1];
            k = 2 + 8 + (size_t)flt.mx * flt.my * 4 + 4 + 1;
            if (k > n - at) return (size_t)-1;
            flt.dv = rd_lef(d + at + 2);
            flt.bi = rd_lef(d + at + 6);
            break;
        }
        case 6: {                 /* color matrix (20 little-endian floats) */
            k = 80;
            if (k > n - at) return (size_t)-1;
            for (int ci = 0; ci < 20; ci++) flt.cm[ci] = rd_lef(d + at + (size_t)ci * 4);
            break;
        }
        default: return (size_t)-1;
        }
        at += k;
        if (p->nfilters < SWF_MAX_FILTERS) p->filters[p->nfilters++] = flt;
    }
    return at;
}

static int decode_place(unsigned tag, const unsigned char *d, size_t n, swf_place *p)
{
    memset(p, 0, sizeof *p);
    p->m[0] = p->m[3] = 1.0;
    p->cx[0] = p->cx[1] = p->cx[2] = p->cx[3] = 256;
    if (tag == 28) {                                   /* RemoveObject2 */
        if (n < 2) return 0;
        p->remove = 1; p->depth = rd_le16(d);
        return 1;
    }
    if (tag != 26 && tag != 70) return 0;
    size_t at = 0;
    if (n < 3) return 0;
    unsigned f1 = d[at++], f2 = 0;
    if (tag == 70) f2 = d[at++];
    if (at + 2 > n) return 0;
    p->depth = rd_le16(d + at); at += 2;
    p->move = (f1 & 0x01) != 0;
    if (tag == 70 && ((f2 & 0x08) || ((f2 & 0x10) && (f1 & 0x02)))) {
        const unsigned char *s; size_t l;
        at = c_string(d, n, at, &s, &l);
        if (at == (size_t)-1) return 0;
    }
    if (f1 & 0x02) { if (at + 2 > n) return 0; p->has_char = 1; p->ch = rd_le16(d + at); at += 2; }
    if (f1 & 0x04) {
        bits_t s = { d, n, at * 8, 0 };
        double a = 1, dd = 1, b = 0, c = 0;
        if (b_u(&s, 1)) { int k = (int)b_u(&s, 5); a = b_s(&s, k) / 65536.0; dd = b_s(&s, k) / 65536.0; }
        if (b_u(&s, 1)) { int k = (int)b_u(&s, 5); b = b_s(&s, k) / 65536.0; c = b_s(&s, k) / 65536.0; }
        int k = (int)b_u(&s, 5);
        double tx = b_s(&s, k) / 20.0, ty = b_s(&s, k) / 20.0;
        if (s.bad) return 0;
        at = b_align(&s);
        p->has_matrix = 1;
        p->m[0] = a; p->m[1] = b; p->m[2] = c; p->m[3] = dd; p->m[4] = tx; p->m[5] = ty;
    }
    if (f1 & 0x08) {
        bits_t s = { d, n, at * 8, 0 };
        unsigned has_add = b_u(&s, 1), has_mult = b_u(&s, 1);
        int k = (int)b_u(&s, 4);
        if (has_mult) for (int i = 0; i < 4; i++) p->cx[i] = b_s(&s, k);
        if (has_add) for (int i = 0; i < 4; i++) p->cx[4 + i] = b_s(&s, k);
        if (s.bad) return 0;
        at = b_align(&s);
        p->has_cx = 1;
    }
    if (f1 & 0x10) { if (at + 2 > n) return 0; p->has_ratio = 1; p->ratio = rd_le16(d + at); at += 2; }
    if (f1 & 0x20) {
        at = c_string(d, n, at, &p->name, &p->name_len);
        if (at == (size_t)-1) return 0;
        p->has_name = 1;
    }
    if (f1 & 0x40) { if (at + 2 > n) return 0; p->has_clip = 1; p->clip_depth = rd_le16(d + at); at += 2; }
    if (tag == 70) {
        if (f2 & 0x01) { at = parse_filters(d, n, at, p); if (at == (size_t)-1) return 1; }
        if ((f2 & 0x02) && at < n) p->blend = d[at];
    }
    return 1;
}

/* 1 when a DoAction body stops its timeline (an ActionStop outside function bodies). */
static int action_stops(const unsigned char *d, size_t n)
{
    size_t at = 0;
    while (at < n) {
        unsigned code = d[at++];
        if (code == 0) return 0;
        if (code == 0x07) return 1;
        if (code < 0x80) continue;
        if (at + 2 > n) return 0;
        unsigned len = rd_le16(d + at);
        at += 2;
        if (len > n - at) return 0;
        size_t body = at + len;
        if (code == 0x9B || code == 0x8E) {           /* DefineFunction(2): skip the function's code too */
            if (len < 2) return 0;
            unsigned code_size = rd_le16(d + body - 2);
            if (code_size > n - body) return 0;
            body += code_size;
        }
        at = body;
    }
    return 0;
}

static const char *kind_name(unsigned k)
{
    static const char *const NAMES[] = { "empty", "image", "shape", "morph", "sprite", "font", "text", "editText" };
    return k < 8 ? NAMES[k] : "unknown";
}

/* Frame f's command range of a sprite. */
static void frame_range(const swf_sprite *s, unsigned f, unsigned *a, unsigned *z)
{
    *a = rd_be32(s->offsets + (size_t)f * 4);
    *z = rd_be32(s->offsets + (size_t)(f + 1) * 4);
    if (*z > s->ncmds) *z = s->ncmds;
    if (*a > *z) *a = *z;
}

static void j_color(sh_text_buf *out, const unsigned char *c)
{
    sh_text_append(out, "[", 1);
    for (int i = 0; i < 4; i++) { if (i) sh_text_append(out, ",", 1); j_int(out, c[i]); }
    sh_text_append(out, "]", 1);
}

/* The vertex and index arrays of one fill or line draw (including endVerts v2 for morph shapes). */
static int j_tris(sh_text_buf *out, rd_t *r, int morph)
{
    unsigned nv = 0, ne = 0, ni = 0;
    const unsigned char *v = r_array(r, 8, &nv);
    const unsigned char *ve = r_array(r, 8, &ne);
    const unsigned char *ix = r_array(r, 2, &ni);
    if (r->bad) return 0;
    j_key(out, "v", 1);
    sh_text_append(out, "[", 1);
    for (unsigned i = 0; i < nv * 2; i++) { if (i) sh_text_append(out, ",", 1); j_num(out, rd_bef(v + (size_t)i * 4)); }
    sh_text_append(out, "]", 1);
    if (morph) {
        j_key(out, "v2", 1);
        sh_text_append(out, "[", 1);
        for (unsigned i = 0; i < ne * 2; i++) { if (i) sh_text_append(out, ",", 1); j_num(out, rd_bef(ve + (size_t)i * 4)); }
        sh_text_append(out, "]", 1);
    }
    j_key(out, "i", 1);
    sh_text_append(out, "[", 1);
    for (unsigned i = 0; i < ni; i++) {
        unsigned k = rd_be16(ix + (size_t)i * 2);
        if (k >= nv) k = 0;
        if (i) sh_text_append(out, ",", 1);
        j_int(out, k);
    }
    sh_text_append(out, "]", 1);
    return 1;
}

static int j_shape(sh_text_buf *out, const swf_entry *e, int simple)
{
    rd_t r = { e->rec, e->len, 0, 0 };
    const unsigned char *bounds = r_take(&r, 32);
    if (!bounds) return 0;
    int morph = (e->kind == 3);
    sh_text_append_str(out, morph ? "{\"k\":\"morph\",\"b\":[" : "{\"k\":\"shape\",\"b\":[");
    for (int i = 0; i < 4; i++) { if (i) sh_text_append(out, ",", 1); j_num(out, rd_bef(bounds + i * 4)); }
    if (morph) {
        sh_text_append_str(out, "],\"b2\":[");
        for (int i = 0; i < 4; i++) { if (i) sh_text_append(out, ",", 1); j_num(out, rd_bef(bounds + 16 + i * 4)); }
    }
    sh_text_append_str(out, "],\"f\":[");
    unsigned fills = r_u32(&r);
    for (unsigned i = 0; i < fills && !r.bad; i++) {
        const unsigned char *st = r_take(&r, 58);
        if (!st) return 0;
        if (i) sh_text_append(out, ",", 1);
        sh_text_append(out, "{", 1);
        j_key(out, "t", 0); j_int(out, st[0]);
        j_key(out, "s", 1); j_int(out, st[1]);
        j_key(out, "c", 1); j_color(out, st + 2);
        if (morph) { j_key(out, "c2", 1); j_color(out, st + 6); }
        j_key(out, "m", 1);
        sh_text_append(out, "[", 1);
        for (int k = 0; k < 6; k++) { if (k) sh_text_append(out, ",", 1); j_num(out, rd_bef(st + 10 + k * 4)); }
        sh_text_append(out, "]", 1);
        if (morph) {
            j_key(out, "m2", 1);
            sh_text_append(out, "[", 1);
            for (int k = 0; k < 6; k++) { if (k) sh_text_append(out, ",", 1); j_num(out, rd_bef(st + 34 + k * 4)); }
            sh_text_append(out, "]", 1);
        }
        unsigned ng = r_u8(&r);
        const unsigned char *g = r_take(&r, (size_t)ng * 10);
        const unsigned char *tail = r_take(&r, 6);
        if (!tail) return 0;
        j_key(out, "gr", 1);
        sh_text_append(out, "[", 1);
        for (unsigned k = 0; k < ng; k++) {
            const unsigned char *q = g + (size_t)k * 10;
            if (k) sh_text_append(out, ",", 1);
            sh_text_append(out, "[", 1);
            j_int(out, q[0]);
            for (int c = 0; c < 4; c++) { sh_text_append(out, ",", 1); j_int(out, q[2 + c]); }
            sh_text_append(out, "]", 1);
        }
        sh_text_append(out, "]", 1);
        if (morph) {
            j_key(out, "gr2", 1);
            sh_text_append(out, "[", 1);
            for (unsigned k = 0; k < ng; k++) {
                const unsigned char *q = g + (size_t)k * 10;
                if (k) sh_text_append(out, ",", 1);
                sh_text_append(out, "[", 1);
                j_int(out, q[1]);
                for (int c = 0; c < 4; c++) { sh_text_append(out, ",", 1); j_int(out, q[6 + c]); }
                sh_text_append(out, "]", 1);
            }
            sh_text_append(out, "]", 1);
        }
        j_key(out, "fp", 1); j_num(out, rd_bef(tail));
        j_key(out, "bm", 1); j_int(out, rd_be16(tail + 4));
        if (!j_tris(out, &r, morph)) return 0;
        sh_text_append(out, "}", 1);
    }
    sh_text_append_str(out, "],\"l\":[");
    unsigned lines = r_u32(&r);
    for (unsigned i = 0; i < lines && !r.bad; i++) {
        const unsigned char *ls = r_take(&r, 12);
        if (!ls) return 0;
        if (simple) {
            unsigned c;
            r_array(&r, 8, &c); r_array(&r, 8, &c); r_array(&r, 2, &c);
            continue;
        }
        if (i) sh_text_append(out, ",", 1);
        sh_text_append(out, "{", 1);
        j_key(out, "w", 0); j_num(out, rd_be16(ls) / 20.0);
        if (morph) { j_key(out, "w2", 1); j_num(out, rd_be16(ls + 2) / 20.0); }
        j_key(out, "c", 1); j_color(out, ls + 4);
        if (morph) { j_key(out, "c2", 1); j_color(out, ls + 8); }
        if (!j_tris(out, &r, morph)) return 0;
        sh_text_append(out, "}", 1);
    }
    sh_text_append_str(out, "]}");
    return !r.bad;
}

/* Static text (kind 6, idSWFText): 40-byte bounds+matrix, 15-byte text records, 8-byte glyph entries. */
static int j_static_text(sh_text_buf *out, const swf_entry *e)
{
    rd_t r = { e->rec, e->len, 0, 0 };
    const unsigned char *hd = r_take(&r, 40);
    unsigned nr = 0, ng = 0;
    const unsigned char *recs = r_array(&r, 15, &nr);
    const unsigned char *glys = r_array(&r, 8, &ng);
    if (!hd || r.bad) return 0;
    sh_text_append_str(out, "{\"k\":\"text\",\"b\":[");
    for (int i = 0; i < 4; i++) { if (i) sh_text_append(out, ",", 1); j_num(out, rd_bef(hd + i * 4)); }
    sh_text_append_str(out, "],\"m\":[");
    for (int i = 0; i < 6; i++) { if (i) sh_text_append(out, ",", 1); j_num(out, rd_bef(hd + 16 + i * 4)); }
    sh_text_append_str(out, "],\"r\":[");
    for (unsigned i = 0; i < nr; i++) {
        const unsigned char *q = recs + (size_t)i * 15;
        if (i) sh_text_append(out, ",", 1);
        sh_text_append(out, "[", 1);
        j_int(out, rd_be16(q)); sh_text_append(out, ",", 1);
        j_color(out, q + 2); sh_text_append(out, ",", 1);
        j_num(out, (short)rd_be16(q + 6) / 20.0); sh_text_append(out, ",", 1);
        j_num(out, (short)rd_be16(q + 8) / 20.0); sh_text_append(out, ",", 1);
        j_num(out, rd_be16(q + 10) / 20.0); sh_text_append(out, ",", 1);
        j_int(out, rd_be16(q + 12)); sh_text_append(out, ",", 1);
        j_int(out, q[14]);
        sh_text_append(out, "]", 1);
    }
    sh_text_append_str(out, "],\"g\":[");
    for (unsigned i = 0; i < ng; i++) {
        const unsigned char *g = glys + (size_t)i * 8;
        if (i) sh_text_append(out, ",", 1);
        sh_text_append(out, "[", 1);
        j_int(out, rd_be32(g)); sh_text_append(out, ",", 1);
        j_num(out, (int)rd_be32(g + 4) / 20.0);
        sh_text_append(out, "]", 1);
    }
    sh_text_append_str(out, "]}");
    return 1;
}

static void j_filters(sh_text_buf *out, const swf_filter *fl, unsigned nf)
{
    j_key(out, "fl", 1);
    sh_text_append(out, "[", 1);
    for (unsigned i = 0; i < nf; i++) {
        const swf_filter *f = &fl[i];
        if (i) sh_text_append(out, ",", 1);
        sh_text_append(out, "{", 1);
        j_key(out, "t", 0); j_int(out, f->id);
        if (f->id == 0 || f->id == 2 || f->id == 3 || f->id == 4 || f->id == 7) {
            j_key(out, "c", 1); j_color(out, f->c);
            if (f->id == 3) { j_key(out, "hc", 1); j_color(out, f->hc); }
            j_key(out, "bx", 1); j_num(out, f->bx);
            j_key(out, "by", 1); j_num(out, f->by);
            if (f->id != 2) {
                j_key(out, "an", 1); j_num(out, f->an);
                j_key(out, "ds", 1); j_num(out, f->ds);
            }
            j_key(out, "st", 1); j_num(out, f->st);
            j_key(out, "f", 1); j_int(out, f->flags);
        } else if (f->id == 1) {
            j_key(out, "bx", 1); j_num(out, f->bx);
            j_key(out, "by", 1); j_num(out, f->by);
            j_key(out, "p", 1); j_int(out, f->flags);
        } else if (f->id == 5) {
            j_key(out, "mx", 1); j_int(out, f->mx);
            j_key(out, "my", 1); j_int(out, f->my);
            j_key(out, "dv", 1); j_num(out, f->dv);
            j_key(out, "bi", 1); j_num(out, f->bi);
        } else if (f->id == 6) {
            j_key(out, "m", 1);
            sh_text_append(out, "[", 1);
            for (int k = 0; k < 20; k++) { if (k) sh_text_append(out, ",", 1); j_num(out, f->cm[k]); }
            sh_text_append(out, "]", 1);
        }
        sh_text_append(out, "}", 1);
    }
    sh_text_append(out, "]", 1);
}

static void j_sprite_draw(sh_text_buf *out, const swf_sprite *s, int simple)
{
    unsigned nframes = (simple && s->frames > 16u) ? 16u : s->frames;
    sh_text_append_str(out, "{\"k\":\"sprite\",\"fc\":");
    j_int(out, nframes);
    sh_text_append_str(out, ",\"st\":[");
    int first = 1;
    for (unsigned f = 0; f < nframes; f++) {
        unsigned a, z;
        frame_range(s, f, &a, &z);
        for (unsigned c = a; c < z; c++)
            if (s->cmds[c].tag == 12 && action_stops(s->cmds[c].data, s->cmds[c].len)) {
                if (!first) sh_text_append(out, ",", 1);
                j_int(out, f + 1); first = 0;
                break;
            }
    }
    sh_text_append_str(out, "],\"fr\":[");
    for (unsigned f = 0; f < nframes; f++) {
        unsigned a, z;
        frame_range(s, f, &a, &z);
        if (f) sh_text_append(out, ",", 1);
        sh_text_append(out, "[", 1);
        int any = 0;
        for (unsigned c = a; c < z; c++) {
            swf_place p;
            if (!decode_place(s->cmds[c].tag, s->cmds[c].data, s->cmds[c].len, &p)) continue;
            if (any++) sh_text_append(out, ",", 1);
            if (p.remove) { sh_text_append_str(out, "{\"r\":"); j_int(out, p.depth); sh_text_append(out, "}", 1); continue; }
            sh_text_append_str(out, "{\"d\":"); j_int(out, p.depth);
            if (p.move) sh_text_append_str(out, ",\"mv\":1");
            if (p.has_char) { j_key(out, "c", 1); j_int(out, p.ch); }
            if (p.has_matrix) {
                j_key(out, "m", 1); sh_text_append(out, "[", 1);
                for (int k = 0; k < 6; k++) { if (k) sh_text_append(out, ",", 1); j_num(out, p.m[k]); }
                sh_text_append(out, "]", 1);
            }
            if (p.has_cx) {
                j_key(out, "x", 1); sh_text_append(out, "[", 1);
                for (int k = 0; k < 8; k++) { if (k) sh_text_append(out, ",", 1); j_int(out, p.cx[k]); }
                sh_text_append(out, "]", 1);
            }
            if (p.has_ratio) { j_key(out, "ra", 1); j_num(out, p.ratio / 65535.0); }
            if (p.has_name) { j_key(out, "n", 1); j_text(out, p.name, p.name_len); }
            if (p.has_clip) { j_key(out, "cd", 1); j_int(out, p.clip_depth); }
            if (p.blend) { j_key(out, "bl", 1); j_int(out, p.blend); }
            if (p.nfilters && !simple) j_filters(out, p.filters, p.nfilters);
            sh_text_append(out, "}", 1);
        }
        sh_text_append(out, "]", 1);
    }
    sh_text_append_str(out, "]}");
}

/* Edit text: bounds, flags, font id, height (twips), color, max length, align, margins, indent, leading. */
static void j_edit_fields(sh_text_buf *out, const unsigned char *e, const unsigned char *var, unsigned vl,
                          const unsigned char *txt, unsigned tl)
{
    j_key(out, "b", 1);
    sh_text_append(out, "[", 1);
    for (int i = 0; i < 4; i++) { if (i) sh_text_append(out, ",", 1); j_num(out, rd_bef(e + i * 4)); }
    sh_text_append(out, "]", 1);
    j_key(out, "font", 1); j_int(out, rd_be16(e + 20));
    j_key(out, "size", 1); j_num(out, rd_be16(e + 22) / 20.0);
    j_key(out, "color", 1); j_color(out, e + 24);
    j_key(out, "align", 1); j_int(out, rd_be32(e + 30));
    j_key(out, "var", 1); j_text(out, var ? var : (const unsigned char *)"", var ? vl : 0);
    j_key(out, "text", 1); j_text(out, txt ? txt : (const unsigned char *)"", txt ? tl : 0);
}

#define SWF_LIST_MAX   4000
#define SEEN_SLOTS     16384u   /* a power of two, over 2 * SWF_LIST_MAX */

/* Adds (parent, character, name) to an open-addressed set of hashes; returns 0 when it was already there. */
static int seen_add(unsigned long long *set, unsigned slots, int parent, unsigned ch, const unsigned char *name, size_t l)
{
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < l; i++) { h ^= name[i]; h *= 1099511628211ULL; }
    h ^= (unsigned long long)(unsigned)parent << 32 ^ ch;
    h *= 1099511628211ULL;
    if (!h) h = 1;
    for (unsigned i = (unsigned)h & (slots - 1), probe = 0; probe < slots; probe++, i = (i + 1) & (slots - 1)) {
        if (set[i] == h) return 0;
        if (!set[i]) { set[i] = h; return 1; }
    }
    return 0;
}
#define SWF_DRAW_MAX   (48u * 1024u * 1024u)

static int emit_swf_draw(sh_text_buf *out, const swf_movie *m, size_t mark, int simple)
{
    int ok = 1;
    j_key(out, "draw", 1);
    sh_text_append_str(out, "{\"root\":");
    j_sprite_draw(out, &m->root, simple);
    sh_text_append_str(out, ",\"chars\":[");
    for (unsigned i = 0; i < m->count && ok && !out->oom; i++) {
        const swf_entry *e = &m->dict[i];
        if (i) sh_text_append(out, ",", 1);
        if (e->kind == 2 || e->kind == 3) ok = j_shape(out, e, simple);
        else if (e->kind == 4) j_sprite_draw(out, &e->sprite, simple);
        else if (e->kind == 1) {
            rd_t r = { e->rec, e->len, 0, 0 };
            unsigned l; const unsigned char *s = r_str(&r, &l);
            const unsigned char *q = r_take(&r, 32);
            if (!q) { sh_text_append_str(out, "null"); continue; }
            sh_text_append_str(out, "{\"k\":\"image\",\"mat\":");
            j_text(out, s ? s : (const unsigned char *)"", s ? l : 0);
            j_key(out, "w", 1); j_int(out, rd_be32(q));
            j_key(out, "x", 1); j_int(out, rd_be32(q + 4));
            j_key(out, "h", 1); j_int(out, rd_be32(q + 8));
            j_key(out, "y", 1); j_int(out, rd_be32(q + 12));
            j_key(out, "cs", 1);
            sh_text_append(out, "[", 1);
            for (int k = 0; k < 4; k++) { if (k) sh_text_append(out, ",", 1); j_num(out, rd_bef(q + 16 + k * 4)); }
            sh_text_append_str(out, "]}");
        } else if (e->kind == 6) {
            ok = j_static_text(out, e);
        } else if (e->kind == 7) {
            rd_t r = { e->rec, e->len, 0, 0 };
            const unsigned char *x = r_take(&r, 42);
            unsigned vl, tl;
            const unsigned char *var = r_str(&r, &vl), *txt = r_str(&r, &tl);
            if (!x) { sh_text_append_str(out, "null"); continue; }
            sh_text_append_str(out, "{\"k\":\"edit\"");
            j_edit_fields(out, x, var, vl, txt, tl);
            sh_text_append(out, "}", 1);
        } else if (e->kind == 5) {
            rd_t r = { e->rec, e->len, 0, 0 };
            unsigned l; const unsigned char *s = r_str(&r, &l);
            sh_text_append_str(out, "{\"k\":\"font\",\"name\":");
            j_text(out, s ? s : (const unsigned char *)"", s ? l : 0);
            r_take(&r, 6);
            unsigned ng = r_u32(&r);
            if (!r.bad && ng > 0) {
                j_key(out, "g", 1);
                sh_text_append(out, "[", 1);
                for (unsigned gi = 0; gi < ng && !r.bad; gi++) {
                    unsigned code = r_u16(&r), c;
                    r_u16(&r);
                    r_array(&r, 8, &c);
                    r_array(&r, 2, &c);
                    if (gi) sh_text_append(out, ",", 1);
                    j_int(out, code);
                }
                sh_text_append(out, "]", 1);
            }
            sh_text_append(out, "}", 1);
        } else {
            sh_text_append_str(out, "null");
        }
        if (out->n - mark > SWF_DRAW_MAX) ok = 0;
    }
    sh_text_append_str(out, "]}");
    return ok && !out->oom && (out->n - mark <= SWF_DRAW_MAX);
}

/* args: {"draw": 1} adds the geometry and placements the page's movie renderer needs. */
static int media_swf(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    unsigned char *b = NULL;
    size_t n = 0;
    long long draw = 0;
    sh_asset_arg_int(req, "draw", 0, 1, &draw);
    if (!sh_asset_read(req, 32u * 1024u * 1024u, &rec, &b, &n, why, why_cap)) return 0;
    if (n == 0) { free(b); return sh_asset_fail(why, why_cap, "This movie is empty in the game's files."); }
    swf_movie m;
    if (!swf_parse(b, n, &m)) { free(b); return sh_asset_fail(why, why_cap, "This movie could not be read."); }

    unsigned counts[8] = {0};
    for (unsigned i = 0; i < m.count; i++) if (m.dict[i].kind < 8) counts[m.dict[i].kind]++;
    char atlas[300] = "";
    {
        const char *nm = rec.name ? rec.name : req->name;
        size_t l = strlen(nm);
        if (_strnicmp(nm, "swf/", 4) == 0 && l > 8 && _stricmp(nm + l - 4, ".swf") == 0)
            _snprintf_s(atlas, sizeof atlas, _TRUNCATE, "generated/%.*s.bimage", (int)(l - 4), nm);
    }
    sh_imgpreview_record arec;
    int atlas_present = atlas[0] && sh_imgpreview_lookup(related_kind(req, SH_ASSET_IMAGE), atlas, &arec) && arec.usz > 0;

    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    j_key(out, "version", 1); j_int(out, m.version);
    j_key(out, "width", 1); j_num(out, m.width);
    j_key(out, "height", 1); j_num(out, m.height);
    j_key(out, "fps", 1); j_num(out, m.rate / 256.0);
    j_key(out, "frames", 1); j_int(out, m.root.frames);
    j_key(out, "atlas", 1);
    sh_text_append(out, "{", 1);
    j_key(out, "image", 0); if (atlas[0]) j_str(out, atlas); else sh_text_append_str(out, "null");
    j_key(out, "w", 1); j_int(out, m.atlas_w);
    j_key(out, "h", 1); j_int(out, m.atlas_h);
    j_key(out, "present", 1); j_bool(out, atlas_present);
    sh_text_append(out, "}", 1);
    j_key(out, "dictionary", 1); j_int(out, m.count);
    j_key(out, "counts", 1);
    sh_text_append(out, "{", 1);
    for (int k = 0; k < 8; k++) { j_key(out, kind_name((unsigned)k), k > 0); j_int(out, counts[k]); }
    sh_text_append(out, "}", 1);

    /* Fonts and images by id, edit-text defaults. */
    int listed = 0;
    j_key(out, "fonts", 1);
    sh_text_append(out, "[", 1);
    for (unsigned i = 0; i < m.count; i++) {
        if (m.dict[i].kind != 5) continue;
        rd_t r = { m.dict[i].rec, m.dict[i].len, 0, 0 };
        unsigned l; const unsigned char *s = r_str(&r, &l);
        if (listed++) sh_text_append(out, ",", 1);
        sh_text_append_str(out, "{\"id\":"); j_int(out, i);
        j_key(out, "name", 1); j_text(out, s ? s : (const unsigned char *)"", s ? l : 0);
        sh_text_append(out, "}", 1);
    }
    sh_text_append(out, "]", 1);
    listed = 0;
    j_key(out, "images", 1);
    sh_text_append(out, "[", 1);
    for (unsigned i = 0; i < m.count && listed < SWF_LIST_MAX; i++) {
        if (m.dict[i].kind != 1) continue;
        rd_t r = { m.dict[i].rec, m.dict[i].len, 0, 0 };
        unsigned l; const unsigned char *s = r_str(&r, &l);
        const unsigned char *q = r_take(&r, 32);
        if (!q) continue;
        if (listed++) sh_text_append(out, ",", 1);
        sh_text_append_str(out, "{\"id\":"); j_int(out, i);
        j_key(out, "material", 1); j_text(out, s ? s : (const unsigned char *)"", s ? l : 0);
        j_key(out, "w", 1); j_int(out, rd_be32(q));
        j_key(out, "x", 1); j_int(out, rd_be32(q + 4));
        j_key(out, "h", 1); j_int(out, rd_be32(q + 8));
        j_key(out, "y", 1); j_int(out, rd_be32(q + 12));
        j_key(out, "cs", 1);
        sh_text_append(out, "[", 1);
        for (int k = 0; k < 4; k++) { if (k) sh_text_append(out, ",", 1); j_num(out, rd_bef(q + 16 + k * 4)); }
        sh_text_append_str(out, "]}");
    }
    sh_text_append(out, "]", 1);
    listed = 0;
    j_key(out, "texts", 1);
    sh_text_append(out, "[", 1);
    for (unsigned i = 0; i < m.count && listed < SWF_LIST_MAX; i++) {
        if (m.dict[i].kind != 7) continue;
        rd_t r = { m.dict[i].rec, m.dict[i].len, 0, 0 };
        const unsigned char *e = r_take(&r, 42);
        unsigned vl, tl;
        const unsigned char *var = r_str(&r, &vl), *txt = r_str(&r, &tl);
        if (!e) continue;
        if (listed++) sh_text_append(out, ",", 1);
        sh_text_append_str(out, "{\"id\":"); j_int(out, i);
        j_edit_fields(out, e, var, vl, txt, tl);
        sh_text_append(out, "}", 1);
    }
    sh_text_append(out, "]", 1);

    /* Instance names, once per (parent, name, character), and frame labels. */
    listed = 0;
    unsigned long long *seen = (unsigned long long *)calloc(SEEN_SLOTS, sizeof *seen);
    if (!seen) { swf_free(&m); free(b); out->oom = 1; return 1; }
    j_key(out, "symbols", 1);
    sh_text_append(out, "[", 1);
    for (int si = -1; si < (int)m.count && listed < SWF_LIST_MAX; si++) {
        const swf_sprite *s = si < 0 ? &m.root : (m.dict[si].kind == 4 ? &m.dict[si].sprite : NULL);
        if (!s) continue;
        for (unsigned c = 0; c < s->ncmds && listed < SWF_LIST_MAX; c++) {
            swf_place p;
            if (!decode_place(s->cmds[c].tag, s->cmds[c].data, s->cmds[c].len, &p) || !p.has_name || !p.has_char) continue;
            if (!seen_add(seen, SEEN_SLOTS, si, p.ch, p.name, p.name_len)) continue;
            if (listed++) sh_text_append(out, ",", 1);
            sh_text_append(out, "{", 1);
            j_key(out, "name", 0); j_text(out, p.name, p.name_len);
            j_key(out, "id", 1); j_int(out, p.ch);
            j_key(out, "kind", 1); j_str(out, p.ch < m.count ? kind_name(m.dict[p.ch].kind) : "unknown");
            j_key(out, "parent", 1); j_int(out, si);
            sh_text_append(out, "}", 1);
        }
    }
    sh_text_append(out, "]", 1);
    free(seen);
    listed = 0;
    j_key(out, "labels", 1);
    sh_text_append(out, "[", 1);
    for (int si = -1; si < (int)m.count && listed < SWF_LIST_MAX; si++) {
        const swf_sprite *s = si < 0 ? &m.root : (m.dict[si].kind == 4 ? &m.dict[si].sprite : NULL);
        if (!s || !s->nlabels) continue;
        rd_t r = { m.b, m.n, (size_t)(s->labels - m.b), 0 };
        for (unsigned k = 0; k < s->nlabels && listed < SWF_LIST_MAX; k++) {
            unsigned frame = r_u32(&r), l;
            const unsigned char *nm = r_str(&r, &l);
            if (r.bad) break;
            if (listed++) sh_text_append(out, ",", 1);
            sh_text_append_str(out, "{\"sprite\":"); j_int(out, si);
            j_key(out, "frame", 1); j_int(out, frame);
            j_key(out, "name", 1); j_text(out, nm, l);
            sh_text_append(out, "}", 1);
        }
    }
    sh_text_append(out, "]", 1);
    unsigned actions = 0;
    for (unsigned c = 0; c < m.root.ncmds; c++) actions += m.root.cmds[c].tag == 12;
    for (unsigned i = 0; i < m.count; i++)
        if (m.dict[i].kind == 4) for (unsigned c = 0; c < m.dict[i].sprite.ncmds; c++) actions += m.dict[i].sprite.cmds[c].tag == 12;
    j_key(out, "scripts", 1); j_int(out, actions);

    if (draw) {
        size_t mark = out->n;
        if (!emit_swf_draw(out, &m, mark, 0)) {
            out->oom = 0;
            out->n = mark;
            if (out->p) out->p[mark] = 0;
            if (emit_swf_draw(out, &m, mark, 1)) {
                j_key(out, "drawSimplified", 1);
                j_bool(out, 1);
            } else {
                out->oom = 0;
                out->n = mark;
                if (out->p) out->p[mark] = 0;
                j_key(out, "drawWhy", 1);
                j_str(out, "This movie is too large to draw here.");
            }
        }
    }
    sh_text_append(out, "}", 1);
    swf_free(&m);
    free(b);
    return 1;
}

#define SWF_ATLAS_MAX 2048u

/* The movie's atlas, generated/swf/<stem>.bimage, as a PNG no larger than 2048 pixels a side. */
static int media_swfatlas(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    char atlas[300];
    if (!sh_imgpreview_lookup(req->kind, req->name, &rec)) return sh_asset_fail(why, why_cap, "This movie is not in the game's files.");
    size_t l = strlen(rec.name);
    if (_strnicmp(rec.name, "swf/", 4) != 0 || l <= 8 || _stricmp(rec.name + l - 4, ".swf") != 0)
        return sh_asset_fail(why, why_cap, "This movie has no atlas image.");
    _snprintf_s(atlas, sizeof atlas, _TRUNCATE, "generated/%.*s.bimage", (int)(l - 4), rec.name);
    sh_imgpreview_record arec;
    if (!sh_imgpreview_lookup(related_kind(req, SH_ASSET_IMAGE), atlas, &arec) || arec.usz == 0)
        return sh_asset_fail(why, why_cap, "This movie has no atlas image.");
    bim_image img;
    if (!read_image(req, atlas, BIM_MAXSIDE, &img, &arec, why, why_cap)) return 0;
    unsigned full_w = img.w, full_h = img.h, side = img.w > img.h ? img.w : img.h, factor = 1;
    while (side / factor > SWF_ATLAS_MAX) factor++;
    if (img.channels == 1) {
        unsigned char *rgba = (unsigned char *)malloc((size_t)img.w * img.h * 4);
        if (!rgba) { free(img.px); return sh_asset_fail(why, why_cap, "There was not enough memory to show this atlas."); }
        for (size_t p = 0; p < (size_t)img.w * img.h; p++) { rgba[p * 4] = rgba[p * 4 + 1] = rgba[p * 4 + 2] = img.px[p]; rgba[p * 4 + 3] = 255; }
        free(img.px); img.px = rgba; img.channels = 4;
    }
    if (!bim_shrink(&img, factor)) { free(img.px); return sh_asset_fail(why, why_cap, "There was not enough memory to show this atlas."); }
    sh_text_append(out, "{", 1);
    j_key(out, "image", 0); j_str(out, atlas);
    j_key(out, "w", 1); j_int(out, full_w);
    j_key(out, "h", 1); j_int(out, full_h);
    j_key(out, "scale", 1); j_int(out, factor);
    j_key(out, "format", 1); j_int(out, img.fmt);
    j_key(out, "uri", 1);
    int ok = j_pixels(out, img.px, img.w, img.h, 4);
    free(img.px);
    if (!ok) return sh_asset_fail(why, why_cap, "There was not enough memory to show this atlas.");
    sh_text_append(out, "}", 1);
    return 1;
}

/* ---------------------------------------------------------------- video */

/* Materials whose declarations name a .bik, collected once from every installed material. */
typedef struct { char *material; char *video; } video_ref;
static SRWLOCK    g_vref_lock = SRWLOCK_INIT;
static video_ref *g_vref;
static int        g_vref_count, g_vref_built;
static unsigned long long g_vref_key;   /* hash of the material listing the table was built from */

static void vref_add(const char *material, const char *video, size_t vl, int *cap)
{
    for (int i = 0; i < g_vref_count; i++)
        if (_stricmp(g_vref[i].material, material) == 0 && strlen(g_vref[i].video) == vl &&
            _strnicmp(g_vref[i].video, video, vl) == 0) return;
    if (g_vref_count == *cap) {
        int nc = *cap ? *cap * 2 : 64;
        video_ref *g = (video_ref *)realloc(g_vref, (size_t)nc * sizeof *g);
        if (!g) return;
        g_vref = g; *cap = nc;
    }
    char *m = _strdup(material), *v = (char *)malloc(vl + 1);
    if (!m || !v) { free(m); free(v); return; }
    memcpy(v, video, vl); v[vl] = 0;
    g_vref[g_vref_count].material = m;
    g_vref[g_vref_count].video = v;
    g_vref_count++;
}

static void vref_clear(void)
{
    for (int i = 0; i < g_vref_count; i++) { free(g_vref[i].material); free(g_vref[i].video); }
    free(g_vref);
    g_vref = NULL;
    g_vref_count = 0;
}

/* (Re)builds the table when the installed material catalog differs from the one it was built from. */
static void vref_refresh(void)
{
    char *list = sh_imgpreview_list(SH_ASSET_MATERIAL);
    int cap = 0;
    if (!list) return;
    unsigned long long key = 1469598103934665603ULL;
    for (const char *c = list; *c; c++) { key ^= (unsigned char)*c; key *= 1099511628211ULL; }
    if (g_vref_built && key == g_vref_key) { sh_iface_text_free(list); return; }
    vref_clear();
    g_vref_key = key;
    g_vref_built = 1;
    for (char *p = list; *p; ) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        unsigned char *bytes = NULL;
        size_t len = 0;
        if (*p && sh_imgpreview_read_record(SH_ASSET_MATERIAL, p, 256u * 1024u, NULL, &bytes, &len) == SH_IMGPREVIEW_READ_OK) {
            const char *t = (const char *)bytes;
            for (size_t i = 0; i + 4 <= len; i++) {
                if (_strnicmp(t + i, ".bik", 4) != 0 && _strnicmp(t + i, ".bk2", 4) != 0) continue;
                size_t s = i;
                while (s > 0 && !strchr(" \t\r\n\"=;{}", t[s - 1])) s--;
                vref_add(p, t + s, i + 4 - s, &cap);
            }
        }
        free(bytes);
        if (!e) break;
        p = e + 1;
    }
    sh_iface_text_free(list);
}

/* Resolves a listed loose video path, with a bounded fallback for base/video/*.bk2 files. */
static int video_resolve_path(int kind, const char *name, wchar_t *out, size_t cap)
{
    if (sh_imgpreview_loose_path(kind, name, out, cap)) return 1;
    if (!name || !out || !cap) return 0;
    size_t l = strlen(name);
    if (l < 11 || _strnicmp(name, "video/", 6) != 0 || _stricmp(name + l - 4, ".bk2") != 0) return 0;
    if (strstr(name, "..") != NULL) return 0;
    for (size_t i = 0; i < l; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c >= 0x7F || c == '\\' || c == ':') return 0;
    }
    const wchar_t *root = sh_host_dir();
    if (!root || !root[0]) return 0;
    int n = _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\base\\", root);
    if (n < 0 || (size_t)n + l + 1 > cap) return 0;
    for (size_t i = 0; i < l; i++) out[(size_t)n + i] = name[i] == '/' ? L'\\' : (wchar_t)(unsigned char)name[i];
    out[(size_t)n + l] = 0;
    DWORD attr = GetFileAttributesW(out);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

/* ---- Dynamic bink2w64.dll loader and SEH-guarded frame decoder ---- */

#define BINK_SNDTRACK       0x00004000u
#define BINK_SURFACE32RA    6u
#define BINK_COPYALL        0x80000000u
#define VIDEO_FRAME_DEF_MAX 640u
#define VIDEO_FRAME_MIN_MAX 64u
#define VIDEO_FRAME_HI_MAX  2048u

typedef struct {
    unsigned Width;
    unsigned Height;
    unsigned Frames;
    unsigned FrameNum;
} bink_hdr_t;

typedef void  (__stdcall *pfn_bink_set_sound_track)(unsigned total_tracks, unsigned *tracks);
typedef void *(__stdcall *pfn_bink_open)(const char *name, unsigned flags);
typedef int   (__stdcall *pfn_bink_do_frame)(void *bnk);
typedef int   (__stdcall *pfn_bink_copy_to_buffer)(void *bnk, void *dest, int destpitch, unsigned destheight,
                                                   unsigned destx, unsigned desty, unsigned flags);
typedef void  (__stdcall *pfn_bink_goto)(void *bnk, unsigned frame, int flags);
typedef void  (__stdcall *pfn_bink_next_frame)(void *bnk);
typedef void  (__stdcall *pfn_bink_close)(void *bnk);

static SRWLOCK g_bink_lock = SRWLOCK_INIT;
static int     g_bink_ready;
static wchar_t g_bink_tried_dir[MAX_PATH];
static pfn_bink_set_sound_track g_bink_set_sound_track;
static pfn_bink_open            g_bink_open;
static pfn_bink_do_frame        g_bink_do_frame;
static pfn_bink_copy_to_buffer  g_bink_copy_to_buffer;
static pfn_bink_goto            g_bink_goto;
static pfn_bink_next_frame      g_bink_next_frame;
static pfn_bink_close           g_bink_close;

static HMODULE bink_load_lib_seh(const wchar_t *dll_path)
{
    HMODULE mod = NULL;
    __try {
        mod = LoadLibraryW(dll_path);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        mod = NULL;
    }
    return mod;
}

static int bink_ensure_loaded_locked(void)
{
    if (g_bink_ready) return 1;
    HMODULE mod = GetModuleHandleW(L"bink2w64.dll");
    if (!mod) {
        const wchar_t *root = sh_host_dir();
        if (!root || !root[0]) return 0;
        if (g_bink_tried_dir[0] && _wcsicmp(g_bink_tried_dir, root) == 0) return 0;
        wcsncpy_s(g_bink_tried_dir, MAX_PATH, root, _TRUNCATE);
        wchar_t dll_path[1024];
        if (_snwprintf_s(dll_path, sizeof dll_path / sizeof dll_path[0], _TRUNCATE, L"%ls\\bink2w64.dll", root) < 0)
            return 0;
        if (GetFileAttributesW(dll_path) == INVALID_FILE_ATTRIBUTES) return 0;
        mod = bink_load_lib_seh(dll_path);
        if (!mod) return 0;
    }
    pfn_bink_set_sound_track p_snd = (pfn_bink_set_sound_track)(void *)GetProcAddress(mod, "BinkSetSoundTrack");
    pfn_bink_open            p_opn = (pfn_bink_open)(void *)GetProcAddress(mod, "BinkOpen");
    pfn_bink_do_frame        p_do  = (pfn_bink_do_frame)(void *)GetProcAddress(mod, "BinkDoFrame");
    pfn_bink_copy_to_buffer  p_cpy = (pfn_bink_copy_to_buffer)(void *)GetProcAddress(mod, "BinkCopyToBuffer");
    pfn_bink_goto            p_gto = (pfn_bink_goto)(void *)GetProcAddress(mod, "BinkGoto");
    pfn_bink_next_frame      p_nxt = (pfn_bink_next_frame)(void *)GetProcAddress(mod, "BinkNextFrame");
    pfn_bink_close           p_cls = (pfn_bink_close)(void *)GetProcAddress(mod, "BinkClose");
    if (!p_snd || !p_opn || !p_do || !p_cpy || !p_gto || !p_nxt || !p_cls) return 0;
    g_bink_set_sound_track = p_snd;
    g_bink_open            = p_opn;
    g_bink_do_frame        = p_do;
    g_bink_copy_to_buffer  = p_cpy;
    g_bink_goto            = p_gto;
    g_bink_next_frame      = p_nxt;
    g_bink_close           = p_cls;
    g_bink_ready           = 1;
    return 1;
}

/* One muted stream for the active viewer, protected by g_bink_lock.
 * Seeking within a long GOP for every sample can cost more than a frame. */
static void *g_video_stream;
static char g_video_path[1024];
static unsigned g_video_frame;

static void video_close_locked(void)
{
    void *old = g_video_stream;
    g_video_stream = NULL;
    g_video_path[0] = 0;
    if (old) {
        __try { g_bink_close(old); }
        __except (EXCEPTION_EXECUTE_HANDLER) { }
    }
}

static int bink_decode_seh(const char *path_a, unsigned frame_idx, unsigned char **out_rgba,
                           unsigned *out_w, unsigned *out_h, unsigned *out_frames, int stream)
{
    unsigned char *rgba = NULL;
    int ok = 0;
    __try {
        if (g_video_stream && (!stream || strcmp(path_a, g_video_path))) video_close_locked();
        int fresh = g_video_stream == NULL;
        if (fresh) {
            g_bink_set_sound_track(0, NULL);
            g_video_stream = g_bink_open(path_a, BINK_SNDTRACK);
            strcpy_s(g_video_path, sizeof g_video_path, path_a);
        }
        void *bnk = g_video_stream;
        if (bnk) {
            const bink_hdr_t *bh = (const bink_hdr_t *)bnk;
            unsigned w = bh->Width, h = bh->Height, frames = bh->Frames;
            if (w && h && w <= 8192u && h <= 8192u && frames) {
                unsigned target = frame_idx < frames ? frame_idx : frames - 1u;
                if (!fresh && target > g_video_frame && target - g_video_frame <= 12u) {
                    while (g_video_frame < target) {
                        g_bink_next_frame(bnk);
                        g_bink_do_frame(bnk);
                        ++g_video_frame;
                    }
                } else if (fresh || target != g_video_frame) {
                    if (target || !fresh) g_bink_goto(bnk, target + 1u, 0);
                    g_bink_do_frame(bnk);
                    g_video_frame = target;
                }
                rgba = (unsigned char *)malloc((size_t)w * h * 4u);
                if (rgba) {
                    g_bink_copy_to_buffer(bnk, rgba, (int)(w * 4u), h, 0, 0, BINK_SURFACE32RA | BINK_COPYALL);
                    *out_rgba = rgba;
                    *out_w = w;
                    *out_h = h;
                    *out_frames = frames;
                    rgba = NULL;
                    ok = 1;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    if (!stream || !ok) video_close_locked();
    free(rgba);
    return ok;
}

/* Area-averages RGBA8 down so max(ow, oh) <= max_side. Returns malloc'd buffer, or NULL if no scaling needed/OOM. */
static unsigned char *rgba_scale_max(const unsigned char *src, unsigned sw, unsigned sh, unsigned max_side,
                                     unsigned *ow, unsigned *oh, int *scaled)
{
    *scaled = 0;
    unsigned side = sw > sh ? sw : sh;
    if (!side || side <= max_side) { *ow = sw; *oh = sh; return NULL; }
    unsigned dw = (unsigned)((unsigned long long)sw * max_side / side);
    unsigned dh = (unsigned)((unsigned long long)sh * max_side / side);
    if (!dw) dw = 1;
    if (!dh) dh = 1;
    unsigned char *dst = (unsigned char *)malloc((size_t)dw * (size_t)dh * 4u);
    if (!dst) return NULL;
    for (unsigned y = 0; y < dh; y++) {
        unsigned y0 = (unsigned)((unsigned long long)y * sh / dh);
        unsigned y1 = (unsigned)((unsigned long long)(y + 1u) * sh / dh);
        if (y1 <= y0) y1 = y0 + 1u;
        if (y1 > sh) y1 = sh;
        for (unsigned x = 0; x < dw; x++) {
            unsigned x0 = (unsigned)((unsigned long long)x * sw / dw);
            unsigned x1 = (unsigned)((unsigned long long)(x + 1u) * sw / dw);
            if (x1 <= x0) x1 = x0 + 1u;
            if (x1 > sw) x1 = sw;
            unsigned r = 0, g = 0, b = 0, a = 0, cnt = 0;
            for (unsigned sy = y0; sy < y1; sy++) {
                const unsigned char *row = src + ((size_t)sy * sw + x0) * 4u;
                for (unsigned sx = x0; sx < x1; sx++, row += 4) {
                    r += row[0]; g += row[1]; b += row[2]; a += row[3]; cnt++;
                }
            }
            unsigned char *d = dst + ((size_t)y * dw + x) * 4u;
            d[0] = (unsigned char)(cnt ? r / cnt : 0);
            d[1] = (unsigned char)(cnt ? g / cnt : 0);
            d[2] = (unsigned char)(cnt ? b / cnt : 0);
            d[3] = (unsigned char)(cnt ? a / cnt : 255);
        }
    }
    *ow = dw;
    *oh = dh;
    *scaled = 1;
    return dst;
}

/* Decodes frame `frame_idx` (0-based) of `path` to RGBA8 scaled to <= max_side. Sets *decoder_avail. */
static int bink_decode_frame(const wchar_t *path, unsigned frame_idx, unsigned max_side,
                             unsigned char **out_px, unsigned *out_w, unsigned *out_h,
                             unsigned *out_frames, int *decoder_avail, int stream)
{
    *out_px = NULL; *out_w = 0; *out_h = 0;
    if (out_frames) *out_frames = 0;
    if (decoder_avail) *decoder_avail = 0;
    wchar_t short_path[1024];
    const wchar_t *use_w = path;
    char path_a[1024];
    BOOL used_def = FALSE;
    int na = WideCharToMultiByte(CP_ACP, 0, use_w, -1, path_a, (int)sizeof path_a, NULL, &used_def);
    if (na <= 0 || used_def) {
        DWORD sl = GetShortPathNameW(path, short_path, sizeof short_path / sizeof short_path[0]);
        if (sl > 0 && sl < sizeof short_path / sizeof short_path[0]) use_w = short_path;
        na = WideCharToMultiByte(CP_ACP, 0, use_w, -1, path_a, (int)sizeof path_a, NULL, NULL);
        if (na <= 0) return 0;
    }

    unsigned char *raw = NULL;
    unsigned rw = 0, rh = 0, frames = 0;
    int ok = 0;
    AcquireSRWLockExclusive(&g_bink_lock);
    if (bink_ensure_loaded_locked()) {
        if (decoder_avail) *decoder_avail = 1;
        ok = bink_decode_seh(path_a, frame_idx, &raw, &rw, &rh, &frames, stream);
    }
    ReleaseSRWLockExclusive(&g_bink_lock);
    if (!ok || !raw) { free(raw); return 0; }

    unsigned sw = rw, sh = rh;
    int scaled = 0;
    unsigned char *resized = rgba_scale_max(raw, rw, rh, max_side, &sw, &sh, &scaled);
    if (scaled) {
        free(raw);
        *out_px = resized;
    } else if (rw > max_side || rh > max_side) {
        free(raw);
        return 0;
    } else {
        *out_px = raw;
    }
    *out_w = sw;
    *out_h = sh;
    if (out_frames) *out_frames = frames;
    return 1;
}

static int video_read_header(const sh_asset_request *req, wchar_t *path, size_t path_cap,
                             unsigned char hd[44], long long *out_bytes, int *out_bink2,
                             char *why, size_t why_cap)
{
    if (!video_resolve_path(req->kind, req->name, path, path_cap))
        return sh_asset_fail(why, why_cap, "This video is not in the game's files.");
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return sh_asset_fail(why, why_cap, "This video could not be read from the game's files.");
    DWORD got = 0;
    LARGE_INTEGER size;
    BOOL ok = GetFileSizeEx(h, &size) && ReadFile(h, hd, 44, &got, NULL);
    CloseHandle(h);
    if (!ok) return sh_asset_fail(why, why_cap, "This video could not be read from the game's files.");
    if (got < 44) return sh_asset_fail(why, why_cap, "This video file is empty or cut short.");
    int bink2 = memcmp(hd, "KB2", 3) == 0;
    if (!bink2 && memcmp(hd, "BIK", 3) != 0) return sh_asset_fail(why, why_cap, "This file is not a Bink video.");
    *out_bytes = size.QuadPart;
    *out_bink2 = bink2;
    return 1;
}

static int media_video(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    wchar_t path[1024];
    unsigned char hd[44];
    long long fbytes = 0;
    int bink2 = 0;
    if (!video_read_header(req, path, sizeof path / sizeof path[0], hd, &fbytes, &bink2, why, why_cap)) return 0;
    unsigned frames = rd_le32(hd + 8), w = rd_le32(hd + 20), hh = rd_le32(hd + 24);
    unsigned num = rd_le32(hd + 28), den = rd_le32(hd + 32), flags = rd_le32(hd + 36), tracks = rd_le32(hd + 40);

    /* Decode an initial poster frame (frame 0) when bink2w64.dll is available. */
    unsigned char *poster = NULL;
    unsigned pw = 0, ph = 0;
    int can_decode = 0;
    if (frames > 0 && w > 0 && hh > 0)
        bink_decode_frame(path, 0, VIDEO_FRAME_DEF_MAX, &poster, &pw, &ph, NULL, &can_decode, 0);

    AcquireSRWLockExclusive(&g_vref_lock);
    vref_refresh();
    sh_text_append(out, "{", 1);
    j_key(out, "name", 0); j_str(out, req->name);
    j_key(out, "source", 1); j_str(out, "loose");
    j_key(out, "bytes", 1); j_int(out, fbytes);
    j_key(out, "codec", 1); j_str(out, bink2 ? "Bink 2" : "Bink");
    j_key(out, "revision", 1);
    { char rv[2] = { (char)(hd[3] >= 0x20 && hd[3] < 0x7F ? hd[3] : '?'), 0 }; j_str(out, rv); }
    j_key(out, "width", 1); j_int(out, w);
    j_key(out, "height", 1); j_int(out, hh);
    j_key(out, "frames", 1); j_int(out, frames);
    j_key(out, "fpsNum", 1); j_int(out, num);
    j_key(out, "fpsDen", 1); j_int(out, den);
    j_key(out, "fps", 1); j_num(out, den ? (double)num / den : 0);
    j_key(out, "seconds", 1); j_num(out, num ? (double)frames * den / num : 0);
    j_key(out, "flags", 1); j_int(out, flags);
    j_key(out, "audioTracks", 1); j_int(out, tracks > 256 ? 0 : tracks);
    j_key(out, "canDecode", 1); j_bool(out, can_decode);
    if (poster) {
        size_t mark = out->n;
        j_key(out, "frame", 1); j_int(out, 0);
        j_key(out, "frameW", 1); j_int(out, pw);
        j_key(out, "frameH", 1); j_int(out, ph);
        j_key(out, "uri", 1);
        if (!j_pixels(out, poster, pw, ph, 4)) { out->n = mark; if (out->p) out->p[mark] = 0; }
        free(poster);
    }
    j_key(out, "materials", 1);
    sh_text_append(out, "[", 1);
    int listed = 0;
    for (int i = 0; i < g_vref_count; i++) {
        if (_stricmp(g_vref[i].video, req->name) != 0) continue;
        if (listed++) sh_text_append(out, ",", 1);
        j_str(out, g_vref[i].material);
    }
    sh_text_append(out, "]", 1);
    sh_text_append(out, "}", 1);
    ReleaseSRWLockExclusive(&g_vref_lock);
    return 1;
}

/* args: {"frame": 0..frames-1 (default 0), "max": 64..2048 (default 640)} */
static int media_video_frame(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    long long stream = 0, close_stream = 0;
    sh_asset_arg_int(req, "close", 0, 1, &close_stream);
    if (close_stream) {
        AcquireSRWLockExclusive(&g_bink_lock);
        video_close_locked();
        ReleaseSRWLockExclusive(&g_bink_lock);
        sh_text_append_str(out, "{}");
        return 1;
    }
    sh_asset_arg_int(req, "stream", 0, 1, &stream);
    wchar_t path[1024];
    unsigned char hd[44];
    long long fbytes = 0;
    int bink2 = 0;
    if (!video_read_header(req, path, sizeof path / sizeof path[0], hd, &fbytes, &bink2, why, why_cap)) return 0;
    unsigned frames = rd_le32(hd + 8), w = rd_le32(hd + 20), hh = rd_le32(hd + 24);
    if (!frames || !w || !hh) return sh_asset_fail(why, why_cap, "This video has no frames to decode.");
    long long want_frame = 0, max_edge = VIDEO_FRAME_DEF_MAX;
    sh_asset_arg_int(req, "frame", 0, (long long)frames - 1, &want_frame);
    sh_asset_arg_int(req, "max", VIDEO_FRAME_MIN_MAX, VIDEO_FRAME_HI_MAX, &max_edge);

    unsigned char *px = NULL;
    unsigned fw = 0, fh = 0, bframes = 0;
    int avail = 0;
    if (!bink_decode_frame(path, (unsigned)want_frame, (unsigned)max_edge, &px, &fw, &fh, &bframes, &avail, (int)stream)) {
        if (!avail) return sh_asset_fail(why, why_cap, "The game's Bink decoder is not available.");
        return sh_asset_fail(why, why_cap, "This video frame could not be decoded.");
    }
    sh_text_append(out, "{", 1);
    j_key(out, "name", 0); j_str(out, req->name);
    j_key(out, "frame", 1); j_int(out, want_frame);
    j_key(out, "frames", 1); j_int(out, bframes ? bframes : frames);
    j_key(out, "width", 1); j_int(out, w);
    j_key(out, "height", 1); j_int(out, hh);
    j_key(out, "w", 1); j_int(out, fw);
    j_key(out, "h", 1); j_int(out, fh);
    j_key(out, "uri", 1);
    int ok = j_pixels(out, px, fw, fh, 4);
    free(px);
    if (!ok) return sh_asset_fail(why, why_cap, "There was not enough memory to show this video frame.");
    sh_text_append(out, "}", 1);
    return 1;
}

/* ---------------------------------------------------------------- export (asset_export.c) */

/* The image an icon, font or movie draws, resolved as the icon, font and swfatlas actions resolve it. */
int sh_asset_media_image(int kind, const char *name, char *image, size_t image_cap, char *material, size_t material_cap)
{
    sh_asset_request req;
    sh_imgpreview_record rec;
    int k = kind & SH_ASSET_KIND_MASK;
    memset(&req, 0, sizeof req);
    req.kind = kind; req.name = name;
    if (image_cap) image[0] = 0;
    if (material_cap) material[0] = 0;
    if (!name || !sh_imgpreview_lookup(kind, name, &rec)) return 0;
    if (k == SH_ASSET_SWF) {
        size_t l = strlen(rec.name);
        char atlas[300];
        sh_imgpreview_record arec;
        if (_strnicmp(rec.name, "swf/", 4) != 0 || l <= 8 || _stricmp(rec.name + l - 4, ".swf") != 0) return 0;
        _snprintf_s(atlas, sizeof atlas, _TRUNCATE, "generated/%.*s.bimage", (int)(l - 4), rec.name);
        if (!sh_imgpreview_lookup(related_kind(&req, SH_ASSET_IMAGE), atlas, &arec) || arec.usz == 0) return 0;
        strncpy_s(image, image_cap, arec.name, _TRUNCATE);
        return 1;
    }
    unsigned char *b = NULL;
    size_t n = 0;
    if (sh_imgpreview_read_record(kind, name, 4u * 1024u * 1024u, &rec, &b, &n) != SH_IMGPREVIEW_READ_OK) { free(b); return 0; }
    int found = 0;
    if (k == SH_ASSET_FONT) {
        if (n >= FONT_HEAD_OLD && memcmp(b, "idf", 3) == 0 && (b[3] == '+' || b[3] == '*') &&
            n >= (b[3] == '+' ? FONT_HEAD : FONT_HEAD_OLD)) {
            int point = (short)rd_be16(b + 4);
            char stem[160], tried[256];
            static const char *const FORMS[] = { "fonts/%s/%d_df.tga", "fonts/%s/%d.tga", NULL };
            strncpy_s(stem, sizeof stem, rec.name, _TRUNCATE);
            for (char *c = stem; *c; c++) if (*c == ' ' || *c == '-') *c = '_';
            for (int f = 0; FORMS[f] && !found; f++) {
                _snprintf_s(tried, sizeof tried, _TRUNCATE, FORMS[f], stem, point);
                found = find_image_name(&req, tried, image, image_cap);
            }
        }
        free(b);
        return found;
    }
    decl_field *f = (decl_field *)calloc(ICON_FIELDS, sizeof *f);
    if (!f) { free(b); return 0; }
    int nf = decl_fields((const char *)b, n, f, ICON_FIELDS);
    free(b);
    static const char *const ROLES[] = { "paletteIcon", "modelIcon", "image", NULL };
    for (int r = 0; ROLES[r] && found != 1; r++) {
        const char *mat = NULL;
        for (int i = 0; i < nf; i++) if (strcmp(f[i].key, ROLES[r]) == 0) mat = f[i].value;
        if (!mat || !mat[0]) continue;
        unsigned char *mb = NULL;
        size_t ml = 0;
        sh_imgpreview_record mrec;
        int vt = 0;
        if (sh_imgpreview_read_record(related_kind(&req, SH_ASSET_MATERIAL), mat, 256u * 1024u, &mrec, &mb, &ml) == SH_IMGPREVIEW_READ_OK) {
            char src[256];
            if (material_image((const char *)mb, ml, src, sizeof src, &vt) && find_image_name(&req, src, image, image_cap)) found = 1;
            else if (!found) { strncpy_s(material, material_cap, mrec.name, _TRUNCATE); found = 2; }
        } else if (find_image_name(&req, mat, image, image_cap)) {
            found = 1;
        }
        free(mb);
    }
    free(f);
    if (found != 1 && image_cap) image[0] = 0;
    return found;
}

/* ---------------------------------------------------------------- registration */

static const sh_asset_action g_media_actions[] = {
    { "icon",        media_icon },
    { "font",        media_font },
    { "swf",         media_swf },
    { "swfatlas",    media_swfatlas },
    { "video",       media_video },
    { "video_frame", media_video_frame },
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_media = { "media", g_media_actions };
