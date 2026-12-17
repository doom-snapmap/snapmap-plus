/* Asset Workbench stage "material" (Track 1, Material / VT): material decl channels, .bimage headers and mips,
 * decal channel sets, and bounded channel decodes for the Material & Virtual Texture Sandbox.
 *
 *   meta     -> what the selection is made of: for a material its decl's maps sorted into channels (albedo,
 *               normal, specular, smoothness, alpha, emissive), its video and table references, its stage and
 *               blend programs and the flags they imply, its non-system parms and its virtualmapping rectangle;
 *               for an image or decal its .bimage header (size, mips, format, faces) and, for a decal, the
 *               sibling decal images that carry its other channels.
 *   channel  -> args {"channel": albedo|normal|specular|smoothness|alpha|emissive|full, "image"?: name,
 *               "max"?: 16..512}. Decodes one mip of the channel's image (never larger than needed) and returns
 *               it as an RGBA PNG data URI no larger than max x max.
 *
 * Read-only over the installed archives through imgpreview's catalog; no engine calls. The atlas (.vmtr) route
 * needs the native page decoder, so an atlas-only albedo is left to the page's existing preview request. */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset_inspect.h"
#include "asset_export.h"
#include "bcn.h"
#include "vt_channel.h"

static sh_vt_channel_fn g_vt_channel_reader;

void sh_vt_channel_set_reader(sh_vt_channel_fn fn)
{
    g_vt_channel_reader = fn;
}

int sh_vt_channel_read(const char *material, const char *pages_stem, int plane,
                       unsigned max_edge, unsigned char **rgba, unsigned *w, unsigned *h,
                       sh_vt_channel_info *out_info)
{
    if (out_info) memset(out_info, 0, sizeof *out_info);
    if (rgba) *rgba = NULL;
    if (w) *w = 0;
    if (h) *h = 0;
    if (!g_vt_channel_reader) return 0;
    return g_vt_channel_reader(material, pages_stem, plane, max_edge, rgba, w, h, out_info);
}

#define MAT_DECL_MAX      (1u * 1024u * 1024u)   /* compiled material decls are a few KB */
#define MAT_LINES_MAX     512                     /* lines kept from one decl */
#define MAT_PARMS_MAX     48                      /* parms reported */
#define MAT_NAME_MAX      256
#define CH_DEFAULT_EDGE   256u
#define CH_MIN_EDGE       16u
#define CH_MAX_EDGE       512u
#define BIM_HEAD_MIN      0x3Eu                   /* header + one mip record header */
#define BIM_MIP0          0x2Au
#define BIM_MIP_HEAD      0x14u
#define BIM_EDGE_MAX      16384u
#define BIM_MIPS_REPORTED 16
#define MAT_WHOLE_PX      (1u << 20)              /* larger mips are sampled, not decoded whole */

/* ---- small helpers ---- */

static unsigned rd_be32(const unsigned char *p)
{ return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3]; }
static unsigned rd_le32(const unsigned char *p)
{ return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24); }

static void json_uint(sh_text_buf *out, unsigned long long v)
{
    char n[32];
    _snprintf_s(n, sizeof n, _TRUNCATE, "%llu", v);
    sh_text_append_str(out, n);
}
static void json_int(sh_text_buf *out, long long v)
{
    char n[32];
    _snprintf_s(n, sizeof n, _TRUNCATE, "%lld", v);
    sh_text_append_str(out, n);
}
static void json_bool(sh_text_buf *out, int v) { sh_text_append_str(out, v ? "true" : "false"); }

static int base_kind(int kind) { return kind & SH_ASSET_KIND_MASK; }
static int kind_flags(int kind) { return kind & (SH_ASSET_FLAG_SNAPMAP | SH_ASSET_FLAG_CAMPAIGN); }

static int ends_with_i(const char *s, const char *tail)
{
    size_t n = strlen(s), t = strlen(tail);
    return n >= t && _stricmp(s + n - t, tail) == 0;
}
static int contains_i(const char *s, const char *needle)
{
    size_t n = strlen(needle);
    for (; *s; ++s) if (_strnicmp(s, needle, n) == 0) return 1;
    return 0;
}

/* ---- .bimage ---- */

typedef struct { unsigned level, face, w, h, size; size_t data; } mat_mip;
typedef struct {
    unsigned width, height, mips, format, texture_type;
    unsigned faces;                  /* 6 for a cube map, else 1 */
    int ok;
} mat_bimage;

/* The record header (verified on build 13954591 archives): +0x04 "\x07MIB", +0x08 BE texture type,
 * +0x0C BE width, +0x10 BE height, +0x18 BE mip count, +0x20 LE format; records from +0x2A, each
 * BE level, face, width, height, size, then the data (level-major, a cube's six faces per level). */
static int mat_mip_at(const unsigned char *b, size_t n, size_t at, mat_mip *m)
{
    if (at > n || n - at < BIM_MIP_HEAD) return 0;
    m->level = rd_be32(b + at);
    m->face = rd_be32(b + at + 4);
    m->w = rd_be32(b + at + 8);
    m->h = rd_be32(b + at + 12);
    m->size = rd_be32(b + at + 16);
    m->data = at + BIM_MIP_HEAD;
    return m->w && m->h && m->w <= BIM_EDGE_MAX && m->h <= BIM_EDGE_MAX && m->size <= n - m->data;
}

static int mat_bimage_header(const unsigned char *b, size_t n, mat_bimage *h)
{
    mat_mip m;
    memset(h, 0, sizeof *h);
    if (!b || n < BIM_HEAD_MIN || memcmp(b + 4, "\x07MIB", 4) != 0) return 0;
    h->texture_type = rd_be32(b + 0x08);
    h->width = rd_be32(b + 0x0C);
    h->height = rd_be32(b + 0x10);
    h->mips = rd_be32(b + 0x18);
    h->format = rd_le32(b + 0x20);
    h->faces = 1;
    if (mat_mip_at(b, n, BIM_MIP0, &m)) {
        mat_mip next;
        if (mat_mip_at(b, n, m.data + m.size, &next) && next.level == 0 && next.face == 1) h->faces = 6;
        if (!h->width || !h->height) { h->width = m.w; h->height = m.h; }
    }
    h->ok = 1;
    return 1;
}

static const char *mat_format_name(unsigned f)
{
    switch (f) {
    case 2:  return "RGBA16F";
    case 3:  return "RGBA8";
    case 5:  return "Alpha8";
    case 6:  return "L8A8";
    case 10: return "BC1 (DXT1)";
    case 11: return "BC3 (DXT5)";
    case 22: return "BC6H";
    case 23: return "BC7";
    case 24: return "BC4";
    case 25: return "BC5";
    default: return NULL;
    }
}
static int mat_format_decodes(unsigned f) { return mat_format_name(f) != NULL; }

/* Bytes one mip of format f needs at w x h, or 0 when f is not one this file decodes. */
static size_t mat_mip_bytes(unsigned f, unsigned w, unsigned h)
{
    size_t bw = (w + 3u) / 4u, bh = (h + 3u) / 4u;
    switch (f) {
    case 2:  return (size_t)w * h * 8u;
    case 3:  return (size_t)w * h * 4u;
    case 5:  return (size_t)w * h;
    case 6:  return (size_t)w * h * 2u;
    case 10: case 24: return bw * bh * 8u;
    case 11: case 22: case 23: case 25: return bw * bh * 16u;
    default: return 0;
    }
}

/* Face `want_face` of the largest mip whose longer side is at most `edge`; the smallest one when none fits. */
static int mat_pick_mip_face(const unsigned char *b, size_t n, unsigned edge, unsigned want_face, mat_mip *out)
{
    mat_mip m, smallest;
    size_t at = BIM_MIP0;
    int have = 0;
    while (mat_mip_at(b, n, at, &m)) {
        at = m.data + m.size;
        if (m.face != want_face) continue;
        if (m.w <= edge && m.h <= edge) { *out = m; return 1; }
        if (!have || (unsigned long long)m.w * m.h < (unsigned long long)smallest.w * smallest.h) smallest = m;
        have = 1;
    }
    if (have) *out = smallest;
    return have;
}

static int mat_pick_mip(const unsigned char *b, size_t n, unsigned edge, mat_mip *out)
{
    return mat_pick_mip_face(b, n, edge, 0u, out);
}

static int mat_collect_cube_faces(const unsigned char *b, size_t n, unsigned level, unsigned w, unsigned h,
                                  mat_mip faces[6])
{
    unsigned mask = 0;
    mat_mip m;
    size_t at = BIM_MIP0;
    while (mat_mip_at(b, n, at, &m)) {
        at = m.data + m.size;
        if (m.level == level && m.face < 6u && m.w == w && m.h == h) {
            faces[m.face] = m;
            mask |= (1u << m.face);
            if (mask == 0x3Fu) return 1;
        }
    }
    return mask == 0x3Fu;
}

/* Picks the largest mip level whose 4*w x 3*h horizontal cross fits within `edge` (or the smallest level)
 * and collects all 6 faces. Returns 1 when all 6 faces exist at that level. */
static int mat_pick_cube_cross(const unsigned char *b, size_t n, unsigned edge, mat_mip faces[6])
{
    mat_mip m, chosen;
    size_t at = BIM_MIP0;
    int have = 0;
    while (mat_mip_at(b, n, at, &m)) {
        at = m.data + m.size;
        if (m.face != 0) continue;
        if (m.w * 4u <= edge && m.h * 3u <= edge) { chosen = m; have = 1; break; }
        if (!have || (unsigned long long)m.w * m.h < (unsigned long long)chosen.w * chosen.h) { chosen = m; have = 1; }
    }
    if (!have) return 0;
    return mat_collect_cube_faces(b, n, chosen.level, chosen.w, chosen.h, faces);
}

/* Decodes one mip into tightly packed RGBA (w*h*4, caller frees). */
static unsigned char *mat_decode_mip(const unsigned char *b, unsigned fmt, const mat_mip *m)
{
    unsigned w = m->w, h = m->h;
    size_t need = mat_mip_bytes(fmt, w, h);
    unsigned char *rgba = NULL;
    if (!need || need > m->size) return NULL;
    size_t padded = bcn_rgba_size(w, h);
    unsigned pw = BCN_PAD(w);
    unsigned char *tmp = padded ? (unsigned char *)malloc(padded) : NULL;
    if (!tmp || !bcn_decode(fmt, b + m->data, m->size, w, h, tmp)) { free(tmp); return NULL; }
    rgba = (unsigned char *)malloc((size_t)w * h * 4u);
    if (!rgba) { free(tmp); return NULL; }
    for (unsigned y = 0; y < h; ++y)
        memcpy(rgba + (size_t)y * w * 4u, tmp + (size_t)y * pw * 4u, (size_t)w * 4u);
    free(tmp);
    return rgba;
}

/* The output size for a sw x sh source fitted within edge x edge, aspect kept. */
static void mat_fit_size(unsigned sw, unsigned sh, unsigned edge, unsigned *w, unsigned *h)
{
    *w = sw; *h = sh;
    if (sw <= edge && sh <= edge) return;
    if (sw >= sh) { *h = (unsigned)((unsigned long long)sh * edge / sw); *w = edge; }
    else          { *w = (unsigned)((unsigned long long)sw * edge / sh); *h = edge; }
    if (!*w) *w = 1;
    if (!*h) *h = 1;
}

/* A mip over MAT_WHOLE_PX pixels (the archives hold single-mip BC7 menu sheets up to 5504 x 7932, 175 MB as
 * RGBA) is sampled instead of decoded whole: each output pixel averages a 2 x 2 grid of source pixels and
 * only the 4 x 4 blocks those land in are decoded. Memory is the output alone; time is a few hundred
 * thousand blocks at most. */
static unsigned char *mat_decode_sampled(const unsigned char *b, unsigned fmt, const mat_mip *m, unsigned edge,
                                         unsigned *dw, unsigned *dh)
{
    unsigned w = m->w, h = m->h, ow, oh;
    size_t need = mat_mip_bytes(fmt, w, h);
    if (!need || need > m->size) return NULL;
    mat_fit_size(w, h, edge, &ow, &oh);
    unsigned char *out = (unsigned char *)malloc((size_t)ow * oh * 4u);
    if (!out) return NULL;
    const unsigned char *src = b + m->data;
    int bc = fmt == 10 || fmt == 11 || fmt == 22 || fmt == 23 || fmt == 24 || fmt == 25;
    size_t bs = (fmt == 10 || fmt == 24) ? 8u : 16u, bw = (w + 3u) / 4u, cached = (size_t)-1;
    unsigned char blk[64], one[4];
    for (unsigned y = 0; y < oh; ++y)
        for (unsigned x = 0; x < ow; ++x) {
            unsigned acc[4] = {0, 0, 0, 0};
            for (unsigned s = 0; s < 4; ++s) {
                unsigned px = (unsigned)((4ull * x + 2u * (s & 1u) + 1u) * w / (4ull * ow));
                unsigned py = (unsigned)((4ull * y + 2u * (s >> 1) + 1u) * h / (4ull * oh));
                const unsigned char *p = one;
                size_t i = (size_t)py * w + px;
                if (bc) {
                    size_t bi = (size_t)(py / 4u) * bw + px / 4u;
                    if (bi != cached) {
                        if (!bcn_decode(fmt, src + bi * bs, bs, 4, 4, blk)) { free(out); return NULL; }
                        cached = bi;
                    }
                    p = blk + ((py & 3u) * 4u + (px & 3u)) * 4u;
                } else if (fmt == 2) {
                    if (!bcn_decode(2u, src + i * 8u, 8u, 1, 1, blk)) { free(out); return NULL; }
                    p = blk;
                } else if (fmt == 3) {
                    p = src + i * 4u;
                } else if (fmt == 5) {
                    one[0] = one[1] = one[2] = 255; one[3] = src[i];
                } else {
                    one[0] = one[1] = one[2] = src[i * 2u]; one[3] = src[i * 2u + 1u];
                }
                acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2]; acc[3] += p[3];
            }
            unsigned char *d = out + ((size_t)y * ow + x) * 4u;
            for (int c = 0; c < 4; ++c) d[c] = (unsigned char)((acc[c] + 2u) / 4u);
        }
    *dw = ow; *dh = oh;
    return out;
}

/* Box filter to fit within edge x edge (aspect kept). Returns a new buffer or the input when it fits. */
static unsigned char *mat_fit(unsigned char *src, unsigned sw, unsigned sh, unsigned edge, unsigned *dw, unsigned *dh)
{
    unsigned w, h;
    if (sw <= edge && sh <= edge) { *dw = sw; *dh = sh; return src; }
    mat_fit_size(sw, sh, edge, &w, &h);
    unsigned char *dst = (unsigned char *)malloc((size_t)w * h * 4u);
    if (!dst) return NULL;
    for (unsigned y = 0; y < h; ++y) {
        unsigned y0 = (unsigned)((unsigned long long)y * sh / h), y1 = (unsigned)((unsigned long long)(y + 1) * sh / h);
        if (y1 <= y0) y1 = y0 + 1;
        for (unsigned x = 0; x < w; ++x) {
            unsigned x0 = (unsigned)((unsigned long long)x * sw / w), x1 = (unsigned)((unsigned long long)(x + 1) * sw / w);
            unsigned acc[4] = {0, 0, 0, 0}, cnt = 0;
            if (x1 <= x0) x1 = x0 + 1;
            for (unsigned yy = y0; yy < y1; ++yy)
                for (unsigned xx = x0; xx < x1; ++xx) {
                    const unsigned char *s = src + ((size_t)yy * sw + xx) * 4u;
                    acc[0] += s[0]; acc[1] += s[1]; acc[2] += s[2]; acc[3] += s[3]; ++cnt;
                }
            unsigned char *d = dst + ((size_t)y * w + x) * 4u;
            for (int c = 0; c < 4; ++c) d[c] = (unsigned char)(acc[c] / cnt);
        }
    }
    *dw = w; *dh = h;
    return dst;
}

/* ---- PNG data URI (RGBA8, stored DEFLATE blocks; the sandbox's images are at most 512 x 512) ---- */

static unsigned g_crc[256];
static INIT_ONCE g_crc_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK mat_crc_init(PINIT_ONCE once, PVOID p, PVOID *ctx)
{
    (void)once; (void)p; (void)ctx;
    for (unsigned i = 0; i < 256; ++i) {
        unsigned c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        g_crc[i] = c;
    }
    return TRUE;
}
static unsigned mat_crc(unsigned c, const unsigned char *p, size_t n)
{
    for (size_t i = 0; i < n; ++i) c = g_crc[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return c;
}
static void put_be32(unsigned char *p, unsigned v)
{ p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }

/* Builds the PNG file for w x h RGBA. Returns a malloc'd buffer and its length, or NULL. */
static unsigned char *mat_png(const unsigned char *rgba, unsigned w, unsigned h, size_t *out_len)
{
    InitOnceExecuteOnce(&g_crc_once, mat_crc_init, NULL, NULL);
    size_t stride = (size_t)w * 4u + 1u, raw_len = stride * h;
    size_t blocks = (raw_len + 65534u) / 65535u;
    if (!blocks) blocks = 1;
    size_t idat_len = 2u + blocks * 5u + raw_len + 4u;
    size_t cap = 8u + 25u + 12u + idat_len + 12u;
    unsigned char *png = (unsigned char *)malloc(cap);
    if (!png) return NULL;
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    size_t o = 0;
    memcpy(png, sig, 8); o = 8;
    put_be32(png + o, 13); memcpy(png + o + 4, "IHDR", 4);
    put_be32(png + o + 8, w); put_be32(png + o + 12, h);
    png[o + 16] = 8; png[o + 17] = 6; png[o + 18] = 0; png[o + 19] = 0; png[o + 20] = 0;
    put_be32(png + o + 21, mat_crc(0xFFFFFFFFu, png + o + 4, 17) ^ 0xFFFFFFFFu);
    o += 25;
    size_t idat = o;
    put_be32(png + o, (unsigned)idat_len); memcpy(png + o + 4, "IDAT", 4); o += 8;
    png[o++] = 0x78; png[o++] = 0x01;
    unsigned a = 1, b2 = 0;
    size_t row = 0, col = 0;   /* position in the virtual raw stream (filter byte + row pixels) */
    for (size_t blk = 0, done = 0; blk < blocks; ++blk) {
        size_t n = raw_len - done;
        if (n > 65535u) n = 65535u;
        png[o++] = (unsigned char)(blk + 1u == blocks ? 1u : 0u);
        png[o++] = (unsigned char)(n & 0xFFu); png[o++] = (unsigned char)(n >> 8);
        png[o++] = (unsigned char)(~n & 0xFFu); png[o++] = (unsigned char)((~n >> 8) & 0xFFu);
        for (size_t i = 0; i < n; ++i) {
            unsigned char v = col == 0 ? 0u : rgba[row * (size_t)w * 4u + (col - 1u)];
            png[o++] = v;
            a = (a + v) % 65521u; b2 = (b2 + a) % 65521u;
            if (++col == stride) { col = 0; ++row; }
        }
        done += n;
    }
    put_be32(png + o, (b2 << 16) | a); o += 4;
    put_be32(png + o, mat_crc(0xFFFFFFFFu, png + idat + 4, o - idat - 4) ^ 0xFFFFFFFFu); o += 4;
    put_be32(png + o, 0); memcpy(png + o + 4, "IEND", 4);
    put_be32(png + o + 8, mat_crc(0xFFFFFFFFu, png + o + 4, 4) ^ 0xFFFFFFFFu); o += 12;
    *out_len = o;
    return png;
}

static void mat_append_data_uri(sh_text_buf *out, const unsigned char *png, size_t n)
{
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char q[4];
    sh_text_append_str(out, "\"data:image/png;base64,");
    size_t i = 0;
    for (; i + 2 < n; i += 3) {
        unsigned v = ((unsigned)png[i] << 16) | ((unsigned)png[i + 1] << 8) | png[i + 2];
        q[0] = b64[(v >> 18) & 63]; q[1] = b64[(v >> 12) & 63]; q[2] = b64[(v >> 6) & 63]; q[3] = b64[v & 63];
        sh_text_append(out, q, 4);
    }
    if (i < n) {
        unsigned v = (unsigned)png[i] << 16;
        if (n - i == 2) v |= (unsigned)png[i + 1] << 8;
        q[0] = b64[(v >> 18) & 63]; q[1] = b64[(v >> 12) & 63];
        q[2] = (n - i == 2) ? b64[(v >> 6) & 63] : '='; q[3] = '=';
        sh_text_append(out, q, 4);
    }
    sh_text_append(out, "\"", 1);
}

/* ---- material decls ---- */

typedef struct { char key[64]; char value[MAT_NAME_MAX]; } mat_line;
typedef struct { mat_line *lines; int n; } mat_decl;

/* Compiled material decls are "{", one `key<ws>value` per line, "}". Keys are kept lower-case. */
static int mat_parse_decl(const unsigned char *text, size_t len, mat_decl *d)
{
    d->n = 0;
    d->lines = (mat_line *)calloc(MAT_LINES_MAX, sizeof *d->lines);
    if (!d->lines) return 0;
    size_t i = 0;
    while (i < len && d->n < MAT_LINES_MAX) {
        size_t s = i;
        while (i < len && text[i] != '\n') ++i;
        size_t e = i;
        if (i < len) ++i;
        while (s < e && (text[s] == ' ' || text[s] == '\t')) ++s;
        while (e > s && (text[e - 1] == '\r' || text[e - 1] == ' ' || text[e - 1] == '\t')) --e;
        if (e <= s || text[s] == '{' || text[s] == '}' || (e - s >= 2 && text[s] == '/' && text[s + 1] == '/')) continue;
        size_t k = s;
        while (k < e && text[k] != ' ' && text[k] != '\t') ++k;
        size_t v = k;
        while (v < e && (text[v] == ' ' || text[v] == '\t')) ++v;
        if (k - s == 0 || k - s >= sizeof d->lines[0].key || v >= e) continue;
        mat_line *ln = &d->lines[d->n];
        for (size_t c = 0; c < k - s; ++c) {
            char ch = (char)text[s + c];
            ln->key[c] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
        }
        ln->key[k - s] = 0;
        size_t vn = e - v;
        if (vn >= sizeof ln->value) vn = sizeof ln->value - 1;
        memcpy(ln->value, text + v, vn);
        ln->value[vn] = 0;
        d->n++;
    }
    return 1;
}

static const char *mat_get(const mat_decl *d, const char *key)
{
    for (int i = 0; i < d->n; ++i) if (strcmp(d->lines[i].key, key) == 0) return d->lines[i].value;
    return NULL;
}

/* The asset name a map value names: quotes removed, leading sampler words ("borderClamp uncompressed
 * x") dropped, backslashes turned into slashes. Empty for an engine built-in ("_black", "_vmtrpagetable"). */
static void mat_map_name(const char *value, char *out, size_t cap)
{
    char tmp[MAT_NAME_MAX];
    size_t n = 0;
    const char *last = value;
    for (const char *p = value; *p; ++p) if ((*p == ' ' || *p == '\t') && p[1] && p[1] != ' ' && p[1] != '\t') last = p + 1;
    for (const char *p = last; *p && n + 1 < sizeof tmp; ++p) {
        if (*p == '"') continue;
        tmp[n++] = *p == '\\' ? '/' : *p;
    }
    tmp[n] = 0;
    if (!tmp[0] || tmp[0] == '_' || tmp[0] == '{') tmp[0] = 0;
    strncpy_s(out, cap, tmp, _TRUNCATE);
}

/* Keys that every compiled material carries for the virtual-texture system; not parms an author sets. */
static int mat_system_key(const char *k)
{
    static const char *const sys[] = {
        "minlodmap", "pagetablemap", "physicalmappingsmap", "physicalpagesmaparray0", "physicalpagesmaparray1",
        "physicalpagesmap4", "physicalpagesprtmap4", "physicalfilterparms", "virtualtexturefeedbackfloat",
        "lightprojatlasscalebias", "lightfalloffatlasscalebias", "decalsatlasalbedoscalebias",
        "decalsatlasspecularscalebias", "decalsatlasnormalscalebias", "stageprogram", "blendprogram", NULL };
    for (int i = 0; sys[i]; ++i) if (strcmp(k, sys[i]) == 0) return 1;
    return 0;
}

/* Map keys per channel, most specific first. */
static const char *const CH_ALBEDO[] = { "diffusemap", "albedomap", "basecolormap", "texturemap", "colormap",
    "decaldiffusemap", "transmap", "transatlasmap", "transsortmap", "virtualtransmap", "sparediffusemap",
    "covermap", "transmap1", "spare1map", NULL };
static const char *const CH_NORMAL[] = { "bumpmap", "normalmap", "decalbumpmap", "sparebumpmap", NULL };
static const char *const CH_SPECULAR[] = { "specularmap", "decalspecularmap", "sparespecularmap", NULL };
static const char *const CH_SMOOTH[] = { "powermap", "smoothnessmap", "glossmap", "decalpowermap", "sparepowermap", NULL };
static const char *const CH_EMISSIVE[] = { "bloommask", "emissivemap", "glowmap", NULL };
static const char *const CH_ALPHA[] = { "opacitymap", NULL };

typedef struct { const char *id; const char *const *keys; } mat_channel_def;
static const mat_channel_def CHANNELS[] = {
    { "albedo", CH_ALBEDO }, { "normal", CH_NORMAL }, { "specular", CH_SPECULAR },
    { "smoothness", CH_SMOOTH }, { "emissive", CH_EMISSIVE }, { "alpha", CH_ALPHA }, { NULL, NULL }
};
static const mat_channel_def *mat_channel(const char *id)
{
    for (int i = 0; CHANNELS[i].id; ++i) if (strcmp(CHANNELS[i].id, id) == 0) return &CHANNELS[i];
    return NULL;
}

/* An image name as the catalog lists it. Tries the value, then with/without ".tga"; the catalog itself takes
 * sampler-variant suffixes. Fills rec and returns 1 when found. */
static int mat_find_image(int flags, const char *name, sh_imgpreview_record *rec)
{
    char alt[MAT_NAME_MAX];
    if (!name[0]) return 0;
    if (sh_asset_lookup(SH_ASSET_IMAGE | flags, name, rec)) return 1;
    if (ends_with_i(name, ".tga")) {
        strncpy_s(alt, sizeof alt, name, _TRUNCATE);
        alt[strlen(alt) - 4] = 0;
    } else {
        _snprintf_s(alt, sizeof alt, _TRUNCATE, "%s.tga", name);
    }
    return sh_asset_lookup(SH_ASSET_IMAGE | flags, alt, rec);
}

/* The first key of a channel whose value names an installed image. */
static int mat_channel_image(const mat_decl *d, int flags, const mat_channel_def *ch, const char **key,
                             sh_imgpreview_record *rec)
{
    char name[MAT_NAME_MAX];
    for (int k = 0; ch->keys[k]; ++k) {
        const char *v = mat_get(d, ch->keys[k]);
        if (!v) continue;
        mat_map_name(v, name, sizeof name);
        if (mat_find_image(flags, name, rec)) { if (key) *key = ch->keys[k]; return 1; }
    }
    return 0;
}

static void mat_json_ref(sh_text_buf *out, const char *key, const char *value, const char *type, const char *path, int listed)
{
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "key", 0);    sh_asset_json_string(out, key);
    sh_asset_json_key(out, "value", 1);  sh_asset_json_string(out, value);
    sh_asset_json_key(out, "type", 1);   sh_asset_json_string(out, type);
    sh_asset_json_key(out, "path", 1);   sh_asset_json_string(out, path);
    sh_asset_json_key(out, "listed", 1); json_bool(out, listed);
    sh_text_append(out, "}", 1);
}

/* virtualmapping { w, h, x, y } as fractions of the 245760-pixel atlas. */
static int mat_vm_rect(const char *v, int *xywh)
{
    double w, h, x, y;
    if (!v || sscanf_s(v, " { %lf , %lf , %lf , %lf }", &w, &h, &x, &y) != 4) return 0;
    if (!(w > 0 && h > 0 && x >= 0 && y >= 0 && x + w <= 1.000001 && y + h <= 1.000001)) return 0;
    xywh[0] = (int)(x * 245760.0 + 0.5); xywh[1] = (int)(y * 245760.0 + 0.5);
    xywh[2] = (int)(w * 245760.0 + 0.5); xywh[3] = (int)(h * 245760.0 + 0.5);
    return xywh[2] > 0 && xywh[3] > 0;
}

/* Normalize a landPageFile value to a safe relative stem (forward slashes, optional ".pages" stripped). */
static int mat_pages_stem(const char *value, char *out, size_t cap)
{
    if (!value || !out || cap < 2) return 0;
    char tmp[MAT_NAME_MAX];
    size_t n = 0;
    const char *p = value;
    while (*p == ' ' || *p == '\t' || *p == '=') ++p;
    int quoted = (*p == '"');
    if (quoted) ++p;
    while (*p && n + 1 < sizeof tmp) {
        char c = *p++;
        if (quoted ? (c == '"') : (c == ' ' || c == '\t' || c == ';')) break;
        if ((unsigned char)c < 0x20 || c == ':' || c == '*' || c == '?' || c == '<' || c == '>' || c == '|') return 0;
        if (c == '\\') c = '/';
        if (n == 0 && c == '/') continue;
        tmp[n++] = c;
    }
    tmp[n] = 0;
    if (n >= 6 && _stricmp(tmp + n - 6, ".pages") == 0) { n -= 6; tmp[n] = 0; }
    if (!n || n >= cap) return 0;
    for (size_t k = 0; k < n; ) {
        size_t seg = k;
        while (k < n && tmp[k] != '/') ++k;
        if (k - seg == 2 && tmp[seg] == '.' && tmp[seg + 1] == '.') return 0;
        if (k < n) ++k;
    }
    memcpy(out, tmp, n + 1);
    return 1;
}

int sh_asset_material_rect(const char *text, size_t len, char *family, size_t cap, int rect[4])
{
    mat_decl d;
    if (!mat_parse_decl((const unsigned char *)text, len, &d)) return 0;
    int ok = mat_pages_stem(mat_get(&d, "landpagefile"), family, cap) &&
             mat_vm_rect(mat_get(&d, "virtualmapping"), rect);
    free(d.lines);
    return ok;
}

int sh_asset_channel_png(sh_text_buf *out, const char *name, const char *channel, unsigned char *rgba,
                         unsigned w, unsigned h, unsigned sw, unsigned sh, unsigned mip)
{
    size_t bytes = 0;
    unsigned char *png = mat_png(rgba, w, h, &bytes);
    if (!png) return 0;
    sh_text_append_str(out, "{\"formatName\":\"Mega2\",\"image\":");
    sh_asset_json_string(out, name);
    sh_asset_json_key(out, "channel", 1); sh_asset_json_string(out, channel);
    sh_asset_json_key(out, "width", 1); json_uint(out, w);
    sh_asset_json_key(out, "height", 1); json_uint(out, h);
    sh_asset_json_key(out, "srcWidth", 1); json_uint(out, sw);
    sh_asset_json_key(out, "srcHeight", 1); json_uint(out, sh);
    sh_asset_json_key(out, "mip", 1); json_uint(out, mip);
    sh_asset_json_key(out, "uri", 1); mat_append_data_uri(out, png, bytes);
    sh_text_append_str(out, "}");
    free(png);
    return 1;
}

static int mat_vt_plane_of(const char *channel)
{
    if (strcmp(channel, "full") == 0 || strcmp(channel, "albedo") == 0) return SH_VT_PLANE_ALBEDO;
    if (strcmp(channel, "normal") == 0) return SH_VT_PLANE_NORMAL;
    if (strcmp(channel, "specular") == 0) return SH_VT_PLANE_SPECULAR;
    if (strcmp(channel, "smoothness") == 0) return SH_VT_PLANE_SMOOTHNESS;
    if (strcmp(channel, "emissive") == 0) return SH_VT_PLANE_EMISSIVE;
    return -1;
}

static void mat_append_vt_channel(sh_text_buf *out, int *first, const char *ch_id, const char *key, const char *img)
{
    if (!*first) sh_text_append(out, ",", 1);
    *first = 0;
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "channel", 0); sh_asset_json_string(out, ch_id);
    sh_asset_json_key(out, "key", 1);     sh_asset_json_string(out, key);
    sh_asset_json_key(out, "image", 1);   sh_asset_json_string(out, img);
    sh_asset_json_key(out, "listed", 1);  json_bool(out, 0);
    sh_asset_json_key(out, "source", 1);  sh_asset_json_string(out, "virtualtexture");
    sh_text_append(out, "}", 1);
}

static int mat_meta_material(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    unsigned char *bytes = NULL;
    size_t len = 0;
    int flags = kind_flags(req->kind);
    if (!sh_asset_lookup(SH_ASSET_MATERIAL | flags, req->name, &rec)) {
        /* An atlas-only row: no decl. When the VT channel reader is active, report all 5 PBR channels. */
        sh_vt_channel_info vti;
        int has_vt = sh_vt_channel_read(req->name, NULL, SH_VT_PLANE_ALBEDO, 0, NULL, NULL, NULL, &vti) == 1 && vti.available;
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "kind", 0);  sh_asset_json_string(out, "material");
        sh_asset_json_key(out, "name", 1);  sh_asset_json_string(out, req->name);
        sh_asset_json_key(out, "decl", 1);  json_bool(out, 0);
        sh_asset_json_key(out, "atlasOnly", 1); json_bool(out, 1);
        sh_asset_json_key(out, "channels", 1);
        sh_text_append(out, "[", 1);
        if (has_vt) {
            static const char *const vt_chs[5] = { "albedo", "normal", "specular", "smoothness", "emissive" };
            int first = 1;
            for (int c = 0; c < 5; ++c) mat_append_vt_channel(out, &first, vt_chs[c], "virtualtexture", req->name);
        }
        sh_text_append(out, "]", 1);
        sh_asset_json_key(out, "refs", 1); sh_text_append_str(out, "[]");
        sh_asset_json_key(out, "parms", 1); sh_text_append_str(out, "[]");
        sh_asset_json_key(out, "rect", 1);
        if (has_vt && vti.rect[2] > 0 && vti.rect[3] > 0) {
            sh_text_append(out, "{", 1);
            sh_asset_json_key(out, "x", 0); json_int(out, vti.rect[0]);
            sh_asset_json_key(out, "y", 1); json_int(out, vti.rect[1]);
            sh_asset_json_key(out, "w", 1); json_int(out, vti.rect[2]);
            sh_asset_json_key(out, "h", 1); json_int(out, vti.rect[3]);
            sh_text_append(out, "}", 1);
        } else {
            sh_text_append_str(out, "null");
        }
        sh_text_append(out, "}", 1);
        return 1;
    }
    if (!sh_asset_read(req, MAT_DECL_MAX, &rec, &bytes, &len, why, why_cap)) return 0;
    mat_decl d;
    if (!mat_parse_decl(bytes, len, &d)) {
        free(bytes);
        return sh_asset_fail(why, why_cap, "There was not enough memory to read this material.");
    }
    free(bytes);

    const char *stage = mat_get(&d, "stageprogram");
    const char *blend = mat_get(&d, "blendprogram");
    const char *emis = mat_get(&d, "emissive");
    int has_trans = mat_get(&d, "transmap") || mat_get(&d, "transatlasmap") || mat_get(&d, "constantopacity");
    int additive = (stage && contains_i(stage, "add")) || (blend && contains_i(blend, "add"));
    int translucent = has_trans || additive || (stage && (contains_i(stage, "blend") || contains_i(stage, "glass") ||
                      contains_i(stage, "trans") || contains_i(stage, "particle") || contains_i(stage, "ribbon")));
    int twosided = (stage && contains_i(stage, "twoside")) || mat_get(&d, "twosided") != NULL;
    char pages_stem[MAT_NAME_MAX] = {0};
    int has_pages = mat_pages_stem(mat_get(&d, "landpagefile"), pages_stem, sizeof pages_stem);
    int vt = mat_get(&d, "virtualtexturemap") != NULL || mat_get(&d, "usevirtualmapping") != NULL || has_pages;
    int rect[4];
    int has_rect = mat_vm_rect(mat_get(&d, "virtualmapping"), rect);
    sh_vt_channel_info vti;
    memset(&vti, 0, sizeof vti);
    int has_vt_planes = 0;
    if (vt || has_rect) {
        has_vt_planes = sh_vt_channel_read(req->name, has_pages ? pages_stem : NULL, SH_VT_PLANE_ALBEDO, 0,
                                           NULL, NULL, NULL, &vti) == 1 && vti.available;
        if (!has_rect && has_vt_planes && vti.rect[2] > 0 && vti.rect[3] > 0) {
            memcpy(rect, vti.rect, sizeof rect);
            has_rect = 1;
        }
    }

    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    sh_asset_json_key(out, "kind", 1);  sh_asset_json_string(out, "material");
    sh_asset_json_key(out, "decl", 1);  json_bool(out, 1);
    sh_asset_json_key(out, "atlasOnly", 1); json_bool(out, 0);
    sh_asset_json_key(out, "stageProgram", 1); sh_asset_json_string(out, stage);
    sh_asset_json_key(out, "blendProgram", 1); sh_asset_json_string(out, blend);
    sh_asset_json_key(out, "flags", 1);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "emissive", 0);    json_bool(out, (emis && atof(emis) != 0.0) || mat_get(&d, "bloommask") != NULL);
    sh_asset_json_key(out, "translucent", 1); json_bool(out, translucent);
    sh_asset_json_key(out, "additive", 1);    json_bool(out, additive);
    sh_asset_json_key(out, "twoSided", 1);    json_bool(out, twosided);
    sh_asset_json_key(out, "virtual", 1);     json_bool(out, vt || has_rect);
    sh_text_append(out, "}", 1);

    /* Channels: installed image maps first, then VT planes 0..4 when the VT reader can serve this material. */
    sh_asset_json_key(out, "channels", 1);
    sh_text_append(out, "[", 1);
    int first = 1;
    for (int c = 0; CHANNELS[c].id; ++c) {
        sh_imgpreview_record img;
        const char *key = NULL;
        if (mat_channel_image(&d, flags, &CHANNELS[c], &key, &img)) {
            if (!first) sh_text_append(out, ",", 1);
            first = 0;
            sh_text_append(out, "{", 1);
            sh_asset_json_key(out, "channel", 0); sh_asset_json_string(out, CHANNELS[c].id);
            sh_asset_json_key(out, "key", 1);     sh_asset_json_string(out, key);
            sh_asset_json_key(out, "image", 1);   sh_asset_json_string(out, img.name);
            sh_asset_json_key(out, "listed", 1);  json_bool(out, !img.hidden);
            sh_asset_json_key(out, "source", 1);  sh_asset_json_string(out, img.box ? "campaign" : "snapmap");
            sh_text_append(out, "}", 1);
        } else if (has_vt_planes && mat_vt_plane_of(CHANNELS[c].id) >= 0) {
            mat_append_vt_channel(out, &first, CHANNELS[c].id,
                                  has_pages ? "landpagefile" : "virtualtexture",
                                  has_pages ? pages_stem : req->name);
        }
    }
    sh_text_append(out, "]", 1);

    /* Every referenced asset, in decl order: image maps, videos, tables. */
    sh_asset_json_key(out, "refs", 1);
    sh_text_append(out, "[", 1);
    first = 1;
    for (int i = 0; i < d.n; ++i) {
        const mat_line *ln = &d.lines[i];
        char name[MAT_NAME_MAX];
        size_t kl = strlen(ln->key);
        if (mat_system_key(ln->key)) continue;
        mat_map_name(ln->value, name, sizeof name);
        if (!name[0]) continue;
        if (strcmp(ln->key, "videomap") == 0 || ends_with_i(name, ".bik") || ends_with_i(name, ".bk2")) {
            wchar_t p[1024];
            int listed = sh_imgpreview_loose_path(SH_ASSET_VIDEO, name, p, sizeof p / sizeof p[0]);
            if (!first) sh_text_append(out, ",", 1);
            first = 0;
            mat_json_ref(out, ln->key, ln->value, "video", name, listed);
        } else if (kl > 6 && strcmp(ln->key + kl - 6, "_table") == 0) {
            sh_imgpreview_record t;
            int listed = sh_asset_lookup(SH_ASSET_TABLE | flags, name, &t) && !t.hidden;
            if (!first) sh_text_append(out, ",", 1);
            first = 0;
            mat_json_ref(out, ln->key, ln->value, "table", listed ? t.name : name, listed);
        } else if ((kl > 3 && strcmp(ln->key + kl - 3, "map") == 0) || strcmp(ln->key, "bloommask") == 0 ||
                   strcmp(ln->key, "woundbloodblend") == 0) {
            sh_imgpreview_record img;
            int found = mat_find_image(flags, name, &img);
            if (!first) sh_text_append(out, ",", 1);
            first = 0;
            if (found) mat_json_ref(out, ln->key, ln->value, "image", img.name, !img.hidden);
            else if (strcmp(ln->key, "virtualtexturemap") == 0) mat_json_ref(out, ln->key, ln->value, "atlas", name, 0);
            else mat_json_ref(out, ln->key, ln->value, "image", name, 0);
        }
    }
    sh_text_append(out, "]", 1);

    /* Authored parms: everything that is not a map reference or a system key. */
    sh_asset_json_key(out, "parms", 1);
    sh_text_append(out, "[", 1);
    int np = 0;
    for (int i = 0; i < d.n && np < MAT_PARMS_MAX; ++i) {
        const mat_line *ln = &d.lines[i];
        size_t kl = strlen(ln->key);
        if (mat_system_key(ln->key) || (kl > 3 && strcmp(ln->key + kl - 3, "map") == 0) ||
            strcmp(ln->key, "bloommask") == 0 || (kl > 6 && strcmp(ln->key + kl - 6, "_table") == 0)) continue;
        if (np++) sh_text_append(out, ",", 1);
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "key", 0);   sh_asset_json_string(out, ln->key);
        sh_asset_json_key(out, "value", 1); sh_asset_json_string(out, ln->value);
        sh_text_append(out, "}", 1);
    }
    sh_text_append(out, "]", 1);

    sh_asset_json_key(out, "rect", 1);
    if (has_rect) {
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "x", 0); json_int(out, rect[0]);
        sh_asset_json_key(out, "y", 1); json_int(out, rect[1]);
        sh_asset_json_key(out, "w", 1); json_int(out, rect[2]);
        sh_asset_json_key(out, "h", 1); json_int(out, rect[3]);
        sh_text_append(out, "}", 1);
    } else {
        sh_text_append_str(out, "null");
    }
    sh_text_append(out, "}", 1);
    free(d.lines);
    return 1;
}

/* A decal's other channels are sibling decal images: <stem>_local (normal), <stem>_s (specular),
 * <stem>_pm (smoothness), <stem>_bloommask (emissive), with or without ".tga". */
static int mat_decal_sibling(int flags, const char *name, const char *suffix, sh_imgpreview_record *rec)
{
    char stem[MAT_NAME_MAX], cand[MAT_NAME_MAX];
    strncpy_s(stem, sizeof stem, name, _TRUNCATE);
    int tga = ends_with_i(stem, ".tga");
    if (tga) stem[strlen(stem) - 4] = 0;
    _snprintf_s(cand, sizeof cand, _TRUNCATE, "%s%s%s", stem, suffix, tga ? ".tga" : "");
    return sh_asset_lookup(SH_ASSET_DECALATLAS | flags, cand, rec);
}
static const struct { const char *channel, *suffix; } DECAL_SIBLINGS[] = {
    { "normal", "_local" }, { "specular", "_s" }, { "smoothness", "_pm" }, { "emissive", "_bloommask" }, { NULL, NULL }
};

static int mat_meta_image(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    unsigned char *bytes = NULL;
    size_t len = 0;
    int decal = base_kind(req->kind) == SH_ASSET_DECALATLAS;
    if (!sh_asset_read(req, SH_ASSETS_READ_MAX, &rec, &bytes, &len, why, why_cap)) return 0;
    mat_bimage h;
    int ok = mat_bimage_header(bytes, len, &h);
    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    sh_asset_json_key(out, "kind", 1); sh_asset_json_string(out, decal ? "decal" : "image");
    sh_asset_json_key(out, "bimage", 1); json_bool(out, ok);
    if (ok) {
        const char *fname = mat_format_name(h.format);
        sh_asset_json_key(out, "width", 1);       json_uint(out, h.width);
        sh_asset_json_key(out, "height", 1);      json_uint(out, h.height);
        sh_asset_json_key(out, "mipCount", 1);    json_uint(out, h.mips);
        sh_asset_json_key(out, "format", 1);      json_uint(out, h.format);
        sh_asset_json_key(out, "formatName", 1);  sh_asset_json_string(out, fname ? fname : "");
        sh_asset_json_key(out, "decodable", 1);   json_bool(out, mat_format_decodes(h.format));
        sh_asset_json_key(out, "textureType", 1); json_uint(out, h.texture_type);
        sh_asset_json_key(out, "cube", 1);        json_bool(out, h.faces == 6);
        sh_asset_json_key(out, "mips", 1);
        sh_text_append(out, "[", 1);
        mat_mip m;
        size_t at = BIM_MIP0;
        int listed = 0;
        while (listed < BIM_MIPS_REPORTED && mat_mip_at(bytes, len, at, &m)) {
            at = m.data + m.size;
            if (m.face != 0) continue;
            if (listed++) sh_text_append(out, ",", 1);
            sh_text_append(out, "{", 1);
            sh_asset_json_key(out, "level", 0); json_uint(out, m.level);
            sh_asset_json_key(out, "w", 1);     json_uint(out, m.w);
            sh_asset_json_key(out, "h", 1);     json_uint(out, m.h);
            sh_asset_json_key(out, "bytes", 1); json_uint(out, m.size);
            sh_text_append(out, "}", 1);
        }
        sh_text_append(out, "]", 1);
    }
    free(bytes);
    /* The decal's channel set (itself as albedo, then its siblings). */
    sh_asset_json_key(out, "channels", 1);
    sh_text_append(out, "[", 1);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "channel", 0); sh_asset_json_string(out, "albedo");
    sh_asset_json_key(out, "image", 1);   sh_asset_json_string(out, rec.name);
    sh_asset_json_key(out, "listed", 1);  json_bool(out, !rec.hidden);
    sh_asset_json_key(out, "source", 1);  sh_asset_json_string(out, rec.box ? "campaign" : "snapmap");
    sh_text_append(out, "}", 1);
    if (decal) {
        int flags = kind_flags(req->kind);
        for (int s = 0; DECAL_SIBLINGS[s].channel; ++s) {
            sh_imgpreview_record sib;
            if (!mat_decal_sibling(flags, rec.name, DECAL_SIBLINGS[s].suffix, &sib)) continue;
            sh_text_append(out, ",{", 2);
            sh_asset_json_key(out, "channel", 0); sh_asset_json_string(out, DECAL_SIBLINGS[s].channel);
            sh_asset_json_key(out, "image", 1);   sh_asset_json_string(out, sib.name);
            sh_asset_json_key(out, "listed", 1);  json_bool(out, !sib.hidden);
            sh_asset_json_key(out, "source", 1);  sh_asset_json_string(out, sib.box ? "campaign" : "snapmap");
            sh_text_append(out, "}", 1);
        }
    }
    sh_text_append(out, "]", 1);
    sh_text_append(out, "}", 1);
    return 1;
}

/* meta: {} -> the selection's composition (see the file comment). */
static int material_meta(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    int k = base_kind(req->kind);
    if (k == SH_ASSET_MATERIAL || k == SH_ASSET_VTONLY) return mat_meta_material(req, out, why, why_cap);
    if (k == SH_ASSET_IMAGE || k == SH_ASSET_DECALATLAS) return mat_meta_image(req, out, why, why_cap);
    return sh_asset_fail(why, why_cap, "The material view reads materials, images and decals only.");
}

/* ---- channel ---- */

static int mat_valid_channel(const char *c)
{
    return mat_channel(c) != NULL || strcmp(c, "full") == 0;
}

/* Turns decoded pixels into the requested channel's view in place. */
static void mat_isolate(unsigned char *px, size_t count, const char *channel, int from_albedo_alpha)
{
    for (size_t i = 0; i < count; ++i) {
        unsigned char *p = px + i * 4u;
        if (strcmp(channel, "alpha") == 0) {
            unsigned char a = from_albedo_alpha ? p[3] : p[0];
            p[0] = p[1] = p[2] = a; p[3] = 255;
        } else if (strcmp(channel, "smoothness") == 0) {
            p[1] = p[2] = p[0]; p[3] = 255;
        } else if (strcmp(channel, "full") != 0) {
            p[3] = 255;
        }
    }
}

/* Parse optional args.face: "cross" (-1, default for 6-face cubemaps) or 0..5 (or "+x".."-z"). */
static int mat_parse_face_arg(const sh_asset_request *req, int *out_face)
{
    *out_face = -1;
    if (!sh_json_object_get(req->args, "face")) return 1;
    long long fi = -1;
    if (sh_asset_arg_int(req, "face", 0, 5, &fi)) { *out_face = (int)fi; return 1; }
    char s[16] = {0};
    if (!sh_asset_arg_string(req, "face", s, sizeof s)) return 0;
    if (_stricmp(s, "cross") == 0) { *out_face = -1; return 1; }
    if (strcmp(s, "0") == 0 || _stricmp(s, "+x") == 0) { *out_face = 0; return 1; }
    if (strcmp(s, "1") == 0 || _stricmp(s, "-x") == 0) { *out_face = 1; return 1; }
    if (strcmp(s, "2") == 0 || _stricmp(s, "+y") == 0) { *out_face = 2; return 1; }
    if (strcmp(s, "3") == 0 || _stricmp(s, "-y") == 0) { *out_face = 3; return 1; }
    if (strcmp(s, "4") == 0 || _stricmp(s, "+z") == 0) { *out_face = 4; return 1; }
    if (strcmp(s, "5") == 0 || _stricmp(s, "-z") == 0) { *out_face = 5; return 1; }
    return 0;
}

/* Decode a VT channel (plane 0..4) through vt_channel.h and emit the standard channel JSON.
 * Returns 1 decoded, 0 when the VT reader does not serve this material, -1 on failure (with `why` set). */
static int mat_emit_vt_channel(const char *material, const char *pages_stem, const char *channel,
                               unsigned edge, sh_text_buf *out, char *why, size_t why_cap)
{
    int plane = mat_vt_plane_of(channel);
    if (plane < 0) return 0;
    unsigned char *rgba = NULL, *fit = NULL, *png = NULL;
    unsigned rw = 0, rh = 0, dw = 0, dh = 0;
    size_t plen = 0;
    sh_vt_channel_info vti;
    int rc = sh_vt_channel_read(material, (pages_stem && pages_stem[0]) ? pages_stem : NULL,
                                plane, edge, &rgba, &rw, &rh, &vti);
    if (rc == 0) return 0;
    if (rc < 0 || !rgba || !rw || !rh) {
        free(rgba);
        sh_asset_fail(why, why_cap, "This virtual texture channel could not be decoded.");
        return -1;
    }
    fit = mat_fit(rgba, rw, rh, edge, &dw, &dh);
    if (!fit) {
        free(rgba);
        sh_asset_fail(why, why_cap, "There was not enough memory to show this image.");
        return -1;
    }
    mat_isolate(fit, (size_t)dw * dh, channel, 0);
    png = mat_png(fit, dw, dh, &plen);
    if (fit != rgba) free(fit);
    free(rgba);
    if (!png) {
        sh_asset_fail(why, why_cap, "There was not enough memory to show this image.");
        return -1;
    }
    int is_pages = vti.is_pages || (pages_stem && pages_stem[0]);
    unsigned sw = vti.rect[2] > 0 ? (unsigned)vti.rect[2] : rw;
    unsigned sh = vti.rect[3] > 0 ? (unsigned)vti.rect[3] : rh;
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "channel", 0);    sh_asset_json_string(out, channel);
    sh_asset_json_key(out, "image", 1);      sh_asset_json_string(out, is_pages && pages_stem && pages_stem[0] ? pages_stem : material);
    sh_asset_json_key(out, "key", 1);        sh_asset_json_string(out, is_pages ? "landpagefile" : "virtualtexture");
    sh_asset_json_key(out, "width", 1);      json_uint(out, dw);
    sh_asset_json_key(out, "height", 1);     json_uint(out, dh);
    sh_asset_json_key(out, "srcWidth", 1);   json_uint(out, sw);
    sh_asset_json_key(out, "srcHeight", 1);  json_uint(out, sh);
    sh_asset_json_key(out, "mip", 1);        json_uint(out, 0);
    sh_asset_json_key(out, "format", 1);     json_uint(out, 0);
    sh_asset_json_key(out, "formatName", 1); sh_asset_json_string(out, is_pages ? "Virtual Texture (.pages)" : "Virtual Texture (Mega2)");
    sh_asset_json_key(out, "uri", 1);        mat_append_data_uri(out, png, plen);
    sh_text_append(out, "}", 1);
    free(png);
    return 1;
}

/* channel: {"channel": id, "image"?: name, "face"?: "cross"|0..5, "max"?: 16..512} -> {channel, image,
 * key?, width, height, srcWidth, srcHeight, mip, format, formatName, face?, uri}. */
static int material_channel(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    char channel[24] = {0}, image[MAT_NAME_MAX] = {0};
    long long edge = CH_DEFAULT_EDGE;
    int face_arg = -1;
    int k = base_kind(req->kind), flags = kind_flags(req->kind);
    const char *key = NULL;
    int read_kind = SH_ASSET_IMAGE | flags;
    int albedo_alpha = 0;
    sh_imgpreview_record rec;

    if (!sh_asset_arg_string(req, "channel", channel, sizeof channel) || !mat_valid_channel(channel))
        return sh_asset_fail(why, why_cap, "Choose a channel: albedo, normal, specular, smoothness, alpha or emissive.");
    if (sh_asset_arg_int(req, "max", CH_MIN_EDGE, CH_MAX_EDGE, &edge) == 0 && sh_json_object_get(req->args, "max"))
        return sh_asset_fail(why, why_cap, "The preview size must be between %u and %u pixels.", CH_MIN_EDGE, CH_MAX_EDGE);
    if (!mat_parse_face_arg(req, &face_arg))
        return sh_asset_fail(why, why_cap, "Choose a cubemap face: cross or 0 through 5.");

    if (sh_asset_arg_string(req, "image", image, sizeof image) && image[0]) {
        /* An explicit image: a material's channel map, or a decal's sibling (decal rows first). */
        int found = 0;
        if (k == SH_ASSET_DECALATLAS) {
            read_kind = SH_ASSET_DECALATLAS | flags;
            found = sh_asset_lookup(read_kind, image, &rec);
        }
        if (!found) {
            read_kind = SH_ASSET_IMAGE | flags;
            found = mat_find_image(flags, image, &rec);
        }
        if (!found) return sh_asset_fail(why, why_cap, "That image is not in the game's files.");
        strncpy_s(image, sizeof image, rec.name, _TRUNCATE);
        albedo_alpha = strcmp(channel, "alpha") == 0;
    } else if (k == SH_ASSET_MATERIAL || k == SH_ASSET_VTONLY) {
        unsigned char *bytes = NULL;
        size_t len = 0;
        mat_decl d;
        if (!sh_asset_lookup(SH_ASSET_MATERIAL | flags, req->name, &rec)) {
            int vtr = mat_emit_vt_channel(req->name, NULL, channel, (unsigned)edge, out, why, why_cap);
            if (vtr != 0) return vtr > 0;
            return sh_asset_fail(why, why_cap, "This texture lives in the virtual texture atlas; its channels are not separate images.");
        }
        if (!sh_asset_read(req, MAT_DECL_MAX, &rec, &bytes, &len, why, why_cap)) return 0;
        int parsed = mat_parse_decl(bytes, len, &d);
        free(bytes);
        if (!parsed) return sh_asset_fail(why, why_cap, "There was not enough memory to read this material.");
        const mat_channel_def *ch = mat_channel(strcmp(channel, "full") == 0 ? "albedo" : channel);
        int found = mat_channel_image(&d, flags, ch, &key, &rec);
        if (!found && strcmp(channel, "alpha") == 0) {
            found = mat_channel_image(&d, flags, mat_channel("albedo"), &key, &rec);
            albedo_alpha = 1;
        }
        char pages_stem[MAT_NAME_MAX] = {0};
        int has_pages = mat_pages_stem(mat_get(&d, "landpagefile"), pages_stem, sizeof pages_stem);
        int has_vt = mat_get(&d, "virtualtexturemap") != NULL || mat_get(&d, "usevirtualmapping") != NULL ||
                     mat_get(&d, "virtualmapping") != NULL || has_pages;
        free(d.lines);
        if (!found) {
            if (has_vt) {
                int vtr = mat_emit_vt_channel(req->name, has_pages ? pages_stem : NULL, channel,
                                              (unsigned)edge, out, why, why_cap);
                if (vtr != 0) return vtr > 0;
                if (strcmp(channel, "albedo") == 0 || strcmp(channel, "full") == 0)
                    return sh_asset_fail(why, why_cap, "This texture lives in the virtual texture atlas; its channels are not separate images.");
            }
            return sh_asset_fail(why, why_cap, "This material has no %s map.", channel);
        }
        strncpy_s(image, sizeof image, rec.name, _TRUNCATE);
    } else if (k == SH_ASSET_IMAGE || k == SH_ASSET_DECALATLAS) {
        read_kind = k | flags;
        if (!sh_asset_lookup(read_kind, req->name, &rec)) return sh_asset_fail(why, why_cap, "This asset is not in the game's files.");
        if (k == SH_ASSET_DECALATLAS && strcmp(channel, "albedo") && strcmp(channel, "alpha") && strcmp(channel, "full")) {
            int s = 0;
            for (; DECAL_SIBLINGS[s].channel; ++s) if (strcmp(DECAL_SIBLINGS[s].channel, channel) == 0) break;
            if (!DECAL_SIBLINGS[s].channel || !mat_decal_sibling(flags, rec.name, DECAL_SIBLINGS[s].suffix, &rec))
                return sh_asset_fail(why, why_cap, "This decal has no %s map.", channel);
        }
        strncpy_s(image, sizeof image, rec.name, _TRUNCATE);
        albedo_alpha = strcmp(channel, "alpha") == 0;
    } else {
        return sh_asset_fail(why, why_cap, "The material view reads materials, images and decals only.");
    }

    /* Read and decode the chosen image. */
    unsigned char *bim = NULL, *rgba = NULL, *fit = NULL, *png = NULL;
    size_t blen = 0, plen = 0;
    unsigned dw = 0, dh = 0;
    mat_bimage h;
    mat_mip mip, cfaces[6];
    int is_cross = 0;
    int result = 0;
    switch (sh_asset_record(read_kind, image, SH_ASSETS_READ_MAX, &rec, &bim, &blen)) {
    case SH_IMGPREVIEW_READ_OK: break;
    case SH_IMGPREVIEW_READ_TOO_LARGE: return sh_asset_fail(why, why_cap, "This image is too large to read here.");
    case SH_IMGPREVIEW_READ_FAILED: return sh_asset_fail(why, why_cap, "This image could not be read from the game's files.");
    default: return sh_asset_fail(why, why_cap, "This image is not in the game's files.");
    }
    if (blen == 0) {
        /* The archives carry a few zero-byte placeholder rows (build 13954591: _bakepatterntexture,
         * decals/ground/snow_1.tga). */
        result = sh_asset_fail(why, why_cap, "This image is empty in the game's files.");
        goto done;
    }
    if (!mat_bimage_header(bim, blen, &h)) {
        result = sh_asset_fail(why, why_cap, "This image's data could not be read.");
        goto done;
    }
    if (!mat_format_decodes(h.format)) {
        result = sh_asset_fail(why, why_cap, "This image uses a format the Workbench cannot show yet.");
        goto done;
    }
    if (h.faces == 6 && face_arg < 0 && mat_pick_cube_cross(bim, blen, (unsigned)edge, cfaces)) {
        is_cross = 1;
        mip = cfaces[0];
    } else {
        unsigned want_f = (h.faces == 6 && face_arg >= 0) ? (unsigned)face_arg : 0u;
        if (!mat_pick_mip_face(bim, blen, (unsigned)edge, want_f, &mip)) {
            result = sh_asset_fail(why, why_cap, "This image's data could not be read.");
            goto done;
        }
    }
    if (is_cross) {
        /* Horizontal cross (4*w x 3*h): +Y top (col 1, row 0), -X/+Z/+X/-Z middle row, -Y bottom. */
        static const unsigned cell[6][2] = { {2, 1}, {0, 1}, {1, 0}, {1, 2}, {1, 1}, {3, 1} };
        unsigned fw = mip.w, fh = mip.h;
        unsigned cw = fw * 4u, ch = fh * 3u;
        rgba = (unsigned char *)calloc((size_t)cw * ch, 4u);
        if (!rgba) { result = sh_asset_fail(why, why_cap, "There was not enough memory to show this image."); goto done; }
        for (unsigned f = 0; f < 6u; ++f) {
            unsigned char *fpx = mat_decode_mip(bim, h.format, &cfaces[f]);
            if (!fpx) { result = sh_asset_fail(why, why_cap, "This image's data could not be decoded."); goto done; }
            unsigned ox = cell[f][0] * fw, oy = cell[f][1] * fh;
            for (unsigned y = 0; y < fh; ++y)
                memcpy(rgba + ((size_t)(oy + y) * cw + ox) * 4u, fpx + (size_t)y * fw * 4u, (size_t)fw * 4u);
            free(fpx);
        }
        fit = mat_fit(rgba, cw, ch, (unsigned)edge, &dw, &dh);
    } else if ((unsigned long long)mip.w * mip.h > MAT_WHOLE_PX) {
        fit = mat_decode_sampled(bim, h.format, &mip, (unsigned)edge, &dw, &dh);
        if (!fit) { result = sh_asset_fail(why, why_cap, "This image's data could not be decoded."); goto done; }
    } else {
        rgba = mat_decode_mip(bim, h.format, &mip);
        if (!rgba) { result = sh_asset_fail(why, why_cap, "This image's data could not be decoded."); goto done; }
        fit = mat_fit(rgba, mip.w, mip.h, (unsigned)edge, &dw, &dh);
    }
    if (!fit) { result = sh_asset_fail(why, why_cap, "There was not enough memory to show this image."); goto done; }
    mat_isolate(fit, (size_t)dw * dh, channel, albedo_alpha);
    png = mat_png(fit, dw, dh, &plen);
    if (!png) { result = sh_asset_fail(why, why_cap, "There was not enough memory to show this image."); goto done; }

    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "channel", 0);    sh_asset_json_string(out, channel);
    sh_asset_json_key(out, "image", 1);      sh_asset_json_string(out, rec.name);
    sh_asset_json_key(out, "key", 1);        sh_asset_json_string(out, key);
    sh_asset_json_key(out, "width", 1);      json_uint(out, dw);
    sh_asset_json_key(out, "height", 1);     json_uint(out, dh);
    sh_asset_json_key(out, "srcWidth", 1);   json_uint(out, h.width);
    sh_asset_json_key(out, "srcHeight", 1);  json_uint(out, h.height);
    sh_asset_json_key(out, "mip", 1);        json_uint(out, mip.level);
    sh_asset_json_key(out, "format", 1);     json_uint(out, h.format);
    sh_asset_json_key(out, "formatName", 1); sh_asset_json_string(out, mat_format_name(h.format));
    if (h.faces == 6) {
        sh_asset_json_key(out, "face", 1);
        if (is_cross) sh_asset_json_string(out, "cross");
        else json_uint(out, mip.face);
    }
    sh_asset_json_key(out, "uri", 1);        mat_append_data_uri(out, png, plen);
    sh_text_append(out, "}", 1);
    result = 1;
done:
    if (fit && fit != rgba) free(fit);
    free(rgba);
    free(png);
    free(bim);
    return result;
}

/* ---- export (asset_export.c) ---- */

int sh_asset_bimage_rgba(const unsigned char *bim, size_t n, unsigned char **rgba, unsigned *w, unsigned *h,
                         unsigned *format)
{
    mat_bimage hd;
    mat_mip m;
    *rgba = NULL; *w = *h = 0;
    if (format) *format = 0;
    if (!mat_bimage_header(bim, n, &hd) || !mat_mip_at(bim, n, BIM_MIP0, &m) || m.face != 0) return 0;
    if (format) *format = hd.format;
    if (!mat_format_decodes(hd.format)) return -1;
    *rgba = mat_decode_mip(bim, hd.format, &m);
    if (!*rgba) return 0;
    *w = m.w; *h = m.h;
    return 1;
}

/* Sample an uncompressed true-colour TGA directly into the thumbnail. */
static unsigned char *mat_tile_tga(const unsigned char *bytes, size_t len, unsigned *w, unsigned *h)
{
    if (!bytes || len < 18 || bytes[1] || bytes[2] != 2 || (bytes[16] != 24 && bytes[16] != 32)) return NULL;
    unsigned sw = bytes[12] | (bytes[13] << 8), sh = bytes[14] | (bytes[15] << 8), stride = bytes[16] / 8;
    size_t start = 18 + bytes[0];
    if (!sw || !sh || start > len || (size_t)sw * sh > (len - start) / stride) return NULL;
    mat_fit_size(sw, sh, 96, w, h);
    unsigned char *pixels = malloc((size_t)*w * *h * 4);
    if (!pixels) return NULL;
    for (unsigned y = 0; y < *h; y++) {
        unsigned sy = y * sh / *h;
        if (!(bytes[17] & 32)) sy = sh - 1 - sy;
        for (unsigned x = 0; x < *w; x++) {
            unsigned sx = x * sw / *w;
            if (bytes[17] & 16) sx = sw - 1 - sx;
            const unsigned char *src = bytes + start + ((size_t)sy * sw + sx) * stride;
            unsigned char *dst = pixels + ((size_t)y * *w + x) * 4;
            dst[0] = src[2]; dst[1] = src[1]; dst[2] = src[0]; dst[3] = stride == 4 ? src[3] : 255;
        }
    }
    return pixels;
}

char *sh_asset_tile_picture(const char *name, sh_tile_read read, void *context)
{
    size_t len = 0, png_len = 0;
    unsigned char *material = read(context, name, ".decl", &len), *bytes, *pixels = NULL, *png = NULL;
    char image[MAT_NAME_MAX];
    unsigned w = 0, h = 0;
    sh_text_buf uri = {0};
    mat_bimage header;
    mat_mip mip;
    if (!material) sh_imgpreview_read_payload(SH_ASSET_MATERIAL, name, MAT_DECL_MAX, &material, &len);
    strncpy_s(image, sizeof image, name, _TRUNCATE);
    if (material) {
        mat_decl decl;
        if (mat_parse_decl(material, len, &decl)) {
            for (int i = 0; CH_ALBEDO[i]; i++) {
                const char *map = mat_get(&decl, CH_ALBEDO[i]);
                if (map) { mat_map_name(map, image, sizeof image); break; }
            }
            free(decl.lines);
        }
        free(material);
    }
    bytes = read(context, image, ".png", &len);
    if (bytes && len > 24 && !memcmp(bytes, "\x89PNG\r\n\x1a\n", 8)) {
        mat_append_data_uri(&uri, bytes, len);
    } else {
        free(bytes);
        bytes = read(context, image, ".tga", &len);
        pixels = mat_tile_tga(bytes, len, &w, &h);
        if (!pixels) {
            free(bytes);
            bytes = read(context, image, ".bimage", &len);
            if (!bytes) {
                sh_imgpreview_record record;
                if (mat_find_image(0, image, &record))
                    sh_imgpreview_read_payload(SH_ASSET_IMAGE, record.name, 32u << 20, &bytes, &len);
            }
            if (bytes && mat_bimage_header(bytes, len, &header) && mat_mip_at(bytes, len, BIM_MIP0, &mip) &&
                mat_format_decodes(header.format))
                pixels = mat_decode_sampled(bytes, header.format, &mip, 96, &w, &h);
        }
        if (pixels) png = mat_png(pixels, w, h, &png_len);
        if (png) mat_append_data_uri(&uri, png, png_len);
        free(png); free(pixels);
    }
    free(bytes);
    if (uri.oom) { free(uri.p); return NULL; }
    return uri.p;
}

int sh_asset_material_maps(int kind, const char *name, sh_asset_channel_ref *out, int max, sh_material_maps *maps)
{
    int flags = kind_flags(kind), k = base_kind(kind), got = 0;
    sh_imgpreview_record rec;
    memset(maps, 0, sizeof *maps);
    if (!name || !out || max <= 0) return 0;
    if (k == SH_ASSET_DECALATLAS || k == SH_ASSET_IMAGE) {
        if (!sh_asset_lookup(kind, name, &rec)) return 0;
        strncpy_s(out[got].channel, sizeof out[got].channel, "albedo", _TRUNCATE);
        strncpy_s(out[got].image, sizeof out[got].image, rec.name, _TRUNCATE);
        got++;
        for (int s = 0; k == SH_ASSET_DECALATLAS && DECAL_SIBLINGS[s].channel && got < max; ++s) {
            sh_imgpreview_record sib;
            if (!mat_decal_sibling(flags, rec.name, DECAL_SIBLINGS[s].suffix, &sib)) continue;
            strncpy_s(out[got].channel, sizeof out[got].channel, DECAL_SIBLINGS[s].channel, _TRUNCATE);
            strncpy_s(out[got].image, sizeof out[got].image, sib.name, _TRUNCATE);
            got++;
        }
        return got;
    }
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (sh_asset_record(SH_ASSET_MATERIAL | flags, name, MAT_DECL_MAX, &rec, &bytes, &len) != SH_IMGPREVIEW_READ_OK) {
        free(bytes);
        return 0;
    }
    mat_decl d;
    int parsed = mat_parse_decl(bytes, len, &d);
    free(bytes);
    if (!parsed) return 0;
    mat_pages_stem(mat_get(&d, "landpagefile"), maps->pages_stem, sizeof maps->pages_stem);
    maps->virtual_textured = maps->pages_stem[0] || mat_get(&d, "virtualtexturemap") ||
                             mat_get(&d, "usevirtualmapping") || mat_get(&d, "virtualmapping");
    const char *packed = mat_get(&d, "packedspec");
    maps->packed_spec = packed && atof(packed) > 0;
    for (int c = 0; CHANNELS[c].id && got < max; ++c) {
        sh_imgpreview_record img;
        if (!mat_channel_image(&d, flags, &CHANNELS[c], NULL, &img)) continue;
        strncpy_s(out[got].channel, sizeof out[got].channel, CHANNELS[c].id, _TRUNCATE);
        strncpy_s(out[got].image, sizeof out[got].image, img.name, _TRUNCATE);
        got++;
    }
    free(d.lines);
    return got;
}

int sh_asset_material_channels(int kind, const char *name, sh_asset_channel_ref *out, int max, int *virtual_textured)
{
    sh_material_maps maps;
    int n = sh_asset_material_maps(kind, name, out, max, &maps);
    if (virtual_textured) *virtual_textured = maps.virtual_textured;
    return n;
}

static const sh_asset_action g_material_actions[] = {
    { "meta", material_meta },
    { "channel", material_channel },
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_material = { "material", g_material_actions };
