/* asset_stage_media_test.c -- the Asset Workbench "media" stage (asset_stage_media.c): icon, font, swf, swfatlas and
 * video actions over synthetic containers written to a temporary base folder, with every returned PNG decoded
 * back and compared pixel for pixel. With doom=<game dir> the installed 13954591 archives and base/video are also
 * swept (read-only): every font, every movie, every icon decl and every loose video. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/imgpreview.c"
#include "../src/backend/asset_inspect.h"
#include "../src/backend/asset_export.h"
#include "../src/backend/raw_deflate.h"

static int failures;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

static wchar_t g_root[MAX_PATH];
void backend_log(const char *msg) { (void)msg; }
const wchar_t *sh_host_dir(void) { return g_root; }
const char *sh_megapreview_name_at(int index) { (void)index; return NULL; }
int sh_preview_publish(unsigned long generation, const unsigned char *rgba, unsigned w, unsigned h)
{ (void)generation; (void)rgba; (void)w; (void)h; return SH_PREVIEW_PUBLISHED; }

/* ---- byte writers ---- */

typedef struct { unsigned char *p; size_t n, cap; } buf_t;

static void b_put(buf_t *b, const void *s, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->n + n) cap *= 2;
        b->p = (unsigned char *)realloc(b->p, cap);
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
}
static void b_u8(buf_t *b, unsigned v) { unsigned char c = (unsigned char)v; b_put(b, &c, 1); }
static void b_be16(buf_t *b, unsigned v) { b_u8(b, v >> 8); b_u8(b, v); }
static void b_le16(buf_t *b, unsigned v) { b_u8(b, v); b_u8(b, v >> 8); }
static void b_be32(buf_t *b, unsigned v) { b_u8(b, v >> 24); b_u8(b, v >> 16); b_u8(b, v >> 8); b_u8(b, v); }
static void b_le32(buf_t *b, unsigned v) { b_u8(b, v); b_u8(b, v >> 8); b_u8(b, v >> 16); b_u8(b, v >> 24); }
static void b_bef(buf_t *b, float f) { unsigned v; memcpy(&v, &f, 4); b_be32(b, v); }
static void b_lef(buf_t *b, float f) { unsigned v; memcpy(&v, &f, 4); b_le32(b, v); }
static void b_str(buf_t *b, const char *s) { b_le32(b, (unsigned)strlen(s)); b_put(b, s, strlen(s)); }
static void b_text(buf_t *b, const char *s) { b_put(b, s, strlen(s)); }

/* A .bimage with one face-0 mip per entry of `sides` (halving), each `bpp` bytes per pixel (0: BC1 blocks). */
static void make_bimage(buf_t *b, unsigned fmt, unsigned w, unsigned h, int mips, int bpp, const unsigned char *px)
{
    unsigned char head[0x2A];
    memset(head, 0, sizeof head);
    memcpy(head + 4, "\x07MIB", 4);
    head[0x20] = (unsigned char)fmt;
    b_put(b, head, sizeof head);
    for (int m = 0; m < mips; m++) {
        size_t size = bpp ? (size_t)w * h * bpp : (size_t)((w + 3) / 4) * ((h + 3) / 4) * 8;
        b_be32(b, (unsigned)m); b_be32(b, 0); b_be32(b, w); b_be32(b, h); b_be32(b, (unsigned)size);
        if (m == 0 && px) b_put(b, px, size);
        else for (size_t i = 0; i < size; i++) b_u8(b, (unsigned)(0x40 + m));
        w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1;
    }
}

typedef struct { const char *type, *name; unsigned long long off; unsigned usz; } row_t;

static int write_file(const wchar_t *leaf, const void *bytes, size_t n)
{
    wchar_t p[MAX_PATH];
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\%ls", g_root, leaf);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD put = 0;
    int ok = WriteFile(h, bytes, (DWORD)n, &put, NULL) && put == (DWORD)n;
    CloseHandle(h);
    return ok;
}

static void remove_file(const wchar_t *leaf)
{
    wchar_t p[MAX_PATH];
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\%ls", g_root, leaf);
    DeleteFileW(p);
}

/* A plain .index: the "\x05SER" header, the row count at +0x20, rows from +0x28. */
static void write_index(const wchar_t *leaf, const row_t *rows, int n)
{
    buf_t b = {0};
    unsigned char head[0x28];
    memset(head, 0, sizeof head);
    head[0] = 0x05; memcpy(head + 1, "SER", 3);
    head[0x20] = (unsigned char)(n >> 24); head[0x21] = (unsigned char)(n >> 16);
    head[0x22] = (unsigned char)(n >> 8); head[0x23] = (unsigned char)n;
    b_put(&b, head, sizeof head);
    for (int i = 0; i < n; ++i) {
        b_str(&b, rows[i].type);
        b_str(&b, rows[i].name);
        b_str(&b, "payload/path");
        b_be32(&b, (unsigned)(rows[i].off >> 32)); b_be32(&b, (unsigned)rows[i].off);
        b_be32(&b, rows[i].usz); b_be32(&b, rows[i].usz);
        unsigned char fixed[9] = {0};
        b_put(&b, fixed, (i + 1 < n) ? 9 : 5);
    }
    CHECK(write_file(leaf, b.p, b.n));
    free(b.p);
}

/* ---- slot and JSON helpers ---- */

static char *inspect(int kind, const char *name, const char *action, const char *args, int *ok)
{
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_ASSETS_INSPECT; call.kind = kind; call.name = name; call.stage = "media"; call.action = action;
    call.args = args;
    *ok = sh_assets_slot(NULL, &call);
    return call.out;
}

/* The integer after "key": at or after `from`; -999999 when absent. */
static long long json_int(const char *s, const char *key)
{
    char pat[96];
    _snprintf_s(pat, sizeof pat, _TRUNCATE, "\"%s\":", key);
    const char *p = s ? strstr(s, pat) : NULL;
    return p ? _atoi64(p + strlen(pat)) : -999999;
}

static int b64v(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static unsigned rd32(const unsigned char *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }

static unsigned crc_of(const unsigned char *p, size_t n)
{
    unsigned c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return c ^ 0xFFFFFFFFu;
}

/* Decodes the n-th "uri" PNG in `json` (base64, zlib, filters) to pixels; checks every CRC and the Adler-32.
 * Returns malloc'd pixels with *w, *h, *channels, or NULL. */
static unsigned char *decode_uri(const char *json, int nth, unsigned *w, unsigned *h, int *channels)
{
    const char *tag = "\"uri\":\"data:image/png;base64,";
    const char *p = json;
    for (int i = 0; p && i <= nth; i++) { p = strstr(p, tag); if (p && i < nth) p += strlen(tag); }
    if (!p) return NULL;
    p += strlen(tag);
    const char *e = strchr(p, '"');
    if (!e) return NULL;
    size_t n64 = (size_t)(e - p), n = 0;
    unsigned char *png = (unsigned char *)malloc(n64);
    unsigned acc = 0; int bits = 0;
    for (size_t i = 0; i < n64; i++) {
        if (p[i] == '=') break;
        int v = b64v(p[i]);
        if (v < 0) { free(png); return NULL; }
        acc = acc << 6 | (unsigned)v; bits += 6;
        if (bits >= 8) { bits -= 8; png[n++] = (unsigned char)(acc >> bits); }
    }
    unsigned char *result = NULL, *idat = NULL;
    size_t idat_n = 0;
    if (n < 8 || memcmp(png, "\x89PNG\r\n\x1a\n", 8) != 0) goto done;
    size_t at = 8;
    int iend = 0;
    *w = *h = 0;
    while (at + 12 <= n) {
        unsigned len = rd32(png + at);
        if (len > n - at - 12) goto done;
        if (crc_of(png + at + 4, len + 4) != rd32(png + at + 8 + len)) goto done;
        if (memcmp(png + at + 4, "IHDR", 4) == 0) {
            *w = rd32(png + at + 8); *h = rd32(png + at + 12);
            *channels = png[at + 17] == 6 ? 4 : png[at + 17] == 0 ? 1 : 0;
            if (png[at + 16] != 8 || !*channels) goto done;
        } else if (memcmp(png + at + 4, "IDAT", 4) == 0) {
            idat = (unsigned char *)realloc(idat, idat_n + len);
            memcpy(idat + idat_n, png + at + 8, len);
            idat_n += len;
        } else if (memcmp(png + at + 4, "IEND", 4) == 0) { iend = 1; at += 12 + len; break; }
        at += 12 + len;
    }
    if (!iend || at != n || !*w || !*h || idat_n < 6 || idat[0] != 0x78) goto done;
    size_t stride = (size_t)*w * *channels, raw_n = (stride + 1) * *h;
    unsigned char *raw = (unsigned char *)malloc(raw_n);
    if (!sh_inflate_raw_exact(idat + 2, idat_n - 6, raw, raw_n)) { free(raw); goto done; }
    unsigned a1 = 1, a2 = 0;
    for (size_t i = 0; i < raw_n; i++) { a1 = (a1 + raw[i]) % 65521u; a2 = (a2 + a1) % 65521u; }
    if (((a2 << 16) | a1) != rd32(idat + idat_n - 4)) { free(raw); goto done; }
    result = (unsigned char *)malloc(stride * *h);
    for (unsigned y = 0; y < *h; y++) {
        unsigned f = raw[(size_t)y * (stride + 1)];
        const unsigned char *src = raw + (size_t)y * (stride + 1) + 1;
        unsigned char *row = result + (size_t)y * stride, *up = y ? row - stride : NULL;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= (size_t)*channels ? row[x - *channels] : 0, b = up ? up[x] : 0;
            int c = (up && x >= (size_t)*channels) ? up[x - *channels] : 0, pr;
            switch (f) {
            case 0: pr = 0; break;
            case 1: pr = a; break;
            case 2: pr = b; break;
            case 3: pr = (a + b) / 2; break;
            case 4: { int q = a + b - c, pa = abs(q - a), pb = abs(q - b), pc = abs(q - c);
                      pr = (pa <= pb && pa <= pc) ? a : pb <= pc ? b : c; break; }
            default: free(raw); free(result); result = NULL; goto done;
            }
            row[x] = (unsigned char)(src[x] + pr);
        }
    }
    free(raw);
done:
    free(idat);
    free(png);
    return result;
}

/* ---- the synthetic archive ---- */

static unsigned char g_rgba[64 * 64 * 4];
static unsigned char g_gray[8 * 4];

static const char ICON_DECL[] =
    "{\n\tedit = {\n\t\tpaletteIcon = \"snap/icon_mat\";\n\t\tmodelIcon = \"snap/vt_mat\";\n"
    "\t\t// a comment = \"ignored\";\n\t\tpoiType = \"POI_ARMOR\";\n\t}\n}\n";
static const char BC_DECL[] = "{ edit = { image = \"snap/bc_mat\"; } }";
static const char BC4_DECL[] = "{ edit = { image = \"snap/bc4_mat\"; } }";
static const char LA_DECL[] = "{ edit = { image = \"snap/la_mat\"; } }";
static const char RETICLE_DECL[] =
    "{ edit = { style = \"RETICLE_STYLE_SHOTGUN\"; showSpread = true; burstBar0 = { name1 = \"a\"; } "
    "style = \"RETICLE_STYLE_DOT\"; } }";
static const char MISSING_DECL[] = "{ edit = { paletteIcon = \"snap/no_such_mat\"; } }";
static const char ICON_MAT[] = "{\n\tdecalinfo\n\ttransmap textures/icons/star\n\tdiffusemap _default\n}\n";
static const char VT_MAT[] = "{\n\tvirtualtexturemap \"textures/guis/vtonly.tga\"\n}\n";
static const char BC_MAT[] = "{\n\tvirtualtexturemap \"textures/icons/bc.tga\"\n}\n";
static const char BC4_MAT[] = "{\n\ttexturemap \"textures/icons/bc4.tga\"\n}\n";
static const char LA_MAT[] = "{\n\ttexturemap \"textures/icons/la.tga\"\n}\n";
static const char VIDEO_MAT[] = "{\n\tdiffusemap video/intro/logo.bik\n}\n";
static const char VIDEO_MAT2[] = "{ guivideo { movie = \"VIDEO/Intro/LOGO.BIK\"; } }";
static const char VIDEO_MAT3[] = "{ guivideo { movie = \"video/clip.bk2\"; } }";

/* The glyph table of "test font": code, width, height, top, left, xSkip, s, t. */
static const int GLYPHS[3][8] = { { 65, 10, 12, 11, 1, 12, 0, 0 }, { 66, 9, 12, 11, -2, 10, 12, 0 }, { 0x4E2D, 30, 31, 27, 0, 32, 640, 512 } };

static void make_font(buf_t *b, const char *magic)
{
    b_text(b, magic);
    b_be16(b, 64); b_be16(b, 52); b_be16(b, (unsigned)(unsigned short)-12);
    if (magic[3] == '+') b_be16(b, 3);
    b_be16(b, 3);
    for (int i = 0; i < 3; i++) {
        b_u8(b, (unsigned)GLYPHS[i][1]); b_u8(b, (unsigned)GLYPHS[i][2]);
        b_u8(b, (unsigned)(unsigned char)(signed char)GLYPHS[i][3]); b_u8(b, (unsigned)(unsigned char)(signed char)GLYPHS[i][4]);
        b_u8(b, (unsigned)GLYPHS[i][5]); b_u8(b, 0);
        b_le16(b, (unsigned)GLYPHS[i][6]); b_le16(b, (unsigned)GLYPHS[i][7]);
    }
    for (int i = 0; i < 3; i++) b_le32(b, (unsigned)GLYPHS[i][0]);
}

/* A sprite with one frame: PlaceObject2 (character, matrix, name), PlaceObject3 (blend), DoAction (stop). */
static void make_sprite(buf_t *b, unsigned ch, const char *name, int with_stop)
{
    buf_t po = {0};
    b_u8(&po, 0x02 | 0x04 | 0x20);          /* HasCharacter, HasMatrix, HasName */
    b_le16(&po, 1);                          /* depth */
    b_le16(&po, ch);
    /* MATRIX: HasScale 1, NScale 17 (2.0, 2.0), HasRotate 0, NTranslate 11 (tx 200 = 10 px, ty -100 = -5 px). */
    unsigned char mx[16] = {0};
    size_t nb = 0;
#define PUT(v, k) do { for (int i_ = (k) - 1; i_ >= 0; i_--, nb++)         if (((unsigned)(v) >> i_) & 1u) mx[nb >> 3] |= (unsigned char)(0x80u >> (nb & 7)); } while (0)
    PUT(1, 1); PUT(19, 5); PUT(131072, 19); PUT(131072, 19); PUT(0, 1); PUT(11, 5); PUT(200, 11); PUT((unsigned)-100, 11);
#undef PUT
    b_put(&po, mx, (nb + 7) / 8);
    b_put(&po, name, strlen(name) + 1);

    buf_t p3 = {0};
    b_u8(&p3, 0x02); b_u8(&p3, 0x02);        /* HasCharacter; HasBlendMode */
    b_le16(&p3, 2); b_le16(&p3, ch); b_u8(&p3, 8);

    static const unsigned char STOP[] = { 0x07, 0x00 };
    /* DefineFunction "f" (no parameters) whose one-byte body is an ActionStop: a stop the timeline never runs. */
    static const unsigned char FUNC_STOP[] = { 0x9B, 0x06, 0x00, 'f', 0x00, 0x00, 0x00, 0x01, 0x00, 0x07, 0x00 };
    int ncmd = 2 + (with_stop ? 1 : 0) + 1;
    b_be16(b, 1);                            /* frames */
    b_be32(b, 2); b_be32(b, 0); b_be32(b, (unsigned)ncmd);
    b_be32(b, 1); b_be32(b, 0); b_str(b, "intro");
    b_be32(b, (unsigned)ncmd);
    b_be32(b, 26); b_be32(b, (unsigned)po.n); b_put(b, po.p, po.n);
    b_be32(b, 70); b_be32(b, (unsigned)p3.n); b_put(b, p3.p, p3.n);
    b_be32(b, 12); b_be32(b, sizeof FUNC_STOP); b_put(b, FUNC_STOP, sizeof FUNC_STOP);
    if (with_stop) { b_be32(b, 12); b_be32(b, sizeof STOP); b_put(b, STOP, sizeof STOP); }
    b_be32(b, 0);                            /* init actions */
    free(po.p); free(p3.p);
}

static void make_swf(buf_t *b)
{
    b_text(b, "BSW\x17");
    b_be32(b, 0x5A000000u);
    b_bef(b, 1280.0f); b_bef(b, 720.0f);
    b_be16(b, 0x3C00);
    b_be32(b, 4); b_be32(b, 2);
    make_sprite(b, 1, "hello", 1);
    b_be32(b, 6);
    /* 0: edit text */
    b_be32(b, 7);
    b_bef(b, -2.0f); b_bef(b, -2.0f); b_bef(b, 300.0f); b_bef(b, 40.0f);
    b_be32(b, 0x1234);
    b_be16(b, 3); b_be16(b, 480);                  /* font id 3, 24 px */
    b_u8(b, 255); b_u8(b, 128); b_u8(b, 0); b_u8(b, 255);
    b_be16(b, 0xFFFF);                             /* max length */
    b_be32(b, 2);                                  /* align: center */
    { unsigned char tail[8] = {0}; b_put(b, tail, sizeof tail); }
    b_str(b, "txtVar"); b_str(b, "Hi there \"quoted\"");
    /* 1: shape with one solid fill and one line */
    b_be32(b, 2);
    b_bef(b, 0); b_bef(b, 0); b_bef(b, 10); b_bef(b, 10);
    { unsigned char z[16] = {0}; b_put(b, z, sizeof z); }
    b_be32(b, 1);
    b_u8(b, 0); b_u8(b, 0); b_u8(b, 10); b_u8(b, 20); b_u8(b, 30); b_u8(b, 255);
    { unsigned char z[52] = {0}; b_put(b, z, sizeof z); }
    b_u8(b, 0);                                    /* gradients */
    b_bef(b, 0.0f); b_be16(b, 65535);
    b_be32(b, 3); b_bef(b, 0); b_bef(b, 0); b_bef(b, 10); b_bef(b, 0); b_bef(b, 0); b_bef(b, 10);
    b_be32(b, 0);
    b_be32(b, 3); b_be16(b, 0); b_be16(b, 1); b_be16(b, 2);
    b_be32(b, 1);
    b_be16(b, 40); b_be16(b, 40); b_u8(b, 1); b_u8(b, 2); b_u8(b, 3); b_u8(b, 4); b_be32(b, 0);
    b_be32(b, 2); b_bef(b, 0); b_bef(b, 0); b_bef(b, 5); b_bef(b, 5);
    b_be32(b, 0);
    b_be32(b, 0);
    /* 2: sprite placing the shape */
    b_be32(b, 4);
    make_sprite(b, 1, "inner", 0);
    /* 3: font */
    b_be32(b, 5);
    b_str(b, "tt test");
    { unsigned char z[6] = {0}; b_put(b, z, sizeof z); }
    b_be32(b, 0);
    /* 4: image */
    b_be32(b, 1);
    b_str(b, "generated/swf/test");
    b_be32(b, 2); b_be32(b, 1); b_be32(b, 2); b_be32(b, 0);
    b_bef(b, 1.0f); b_bef(b, 1.0f); b_bef(b, 1.0f); b_bef(b, 0.5f);
    /* 5: empty */
    b_be32(b, 0);
}

/* A movie testing PlaceObject3 filters (drop shadow, blur, glow, color matrix), morph ratio & morph shape (kind 3),
 * font glyph table (kind 5) and static text (kind 6). */
static void make_rich_swf(buf_t *b)
{
    b_text(b, "BSW\x17");
    b_be32(b, 0x5A000001u);
    b_bef(b, 640.0f); b_bef(b, 360.0f);
    b_be16(b, 0x1E00);
    b_be32(b, 0); b_be32(b, 0);

    /* Root sprite: PlaceObject3 placing morph ch=0 at ratio 0x8000 with Blur + DropShadow + ColorMatrix + blend=4,
     * and PlaceObject2 placing static text ch=2. */
    buf_t p3 = {0};
    b_u8(&p3, 0x02 | 0x10);                   /* HasCharacter | HasRatio */
    b_u8(&p3, 0x01 | 0x02);                   /* HasFilterList | HasBlendMode */
    b_le16(&p3, 1);                           /* depth */
    b_le16(&p3, 0);                           /* ch = 0 (morph) */
    b_le16(&p3, 32768);                       /* ratio ~ 0.5 */
    b_u8(&p3, 3);                             /* 3 filters */
    /* Filter 0: Blur (id=1, bx=4.0, by=8.0, passes=2) */
    b_u8(&p3, 1); b_le32(&p3, 4u << 16); b_le32(&p3, 8u << 16); b_u8(&p3, 2u << 3);
    /* Filter 1: DropShadow (id=0, rgba=(0,0,0,128), bx=4, by=4, angle=0, dist=6, strength=1.0, flags=0x21) */
    b_u8(&p3, 0); b_u8(&p3, 0); b_u8(&p3, 0); b_u8(&p3, 0); b_u8(&p3, 128);
    b_le32(&p3, 4u << 16); b_le32(&p3, 4u << 16); b_le32(&p3, 0); b_le32(&p3, 6u << 16);
    b_le16(&p3, 256); b_u8(&p3, 0x21);
    /* Filter 2: ColorMatrix (id=6, 20 floats: identity with red*0.5, green+20) */
    b_u8(&p3, 6);
    {
        float cm[20] = { 0.5f,0,0,0,0, 0,1,0,0,20, 0,0,1,0,0, 0,0,0,1,0 };
        for (int i = 0; i < 20; i++) b_lef(&p3, cm[i]);
    }
    b_u8(&p3, 4);                             /* blend = screen */

    buf_t p2 = {0};
    b_u8(&p2, 0x02); b_le16(&p2, 2); b_le16(&p2, 2);  /* ch = 2 (static text) */

    b_be16(b, 1);
    b_be32(b, 2); b_be32(b, 0); b_be32(b, 2);
    b_be32(b, 0);                             /* labels */
    b_be32(b, 2);
    b_be32(b, 70); b_be32(b, (unsigned)p3.n); b_put(b, p3.p, p3.n);
    b_be32(b, 26); b_be32(b, (unsigned)p2.n); b_put(b, p2.p, p2.n);
    b_be32(b, 0);                             /* init actions */
    free(p3.p); free(p2.p);

    b_be32(b, 3);
    /* 0: morph shape (kind 3) */
    b_be32(b, 3);
    b_bef(b, 0); b_bef(b, 0); b_bef(b, 10); b_bef(b, 10);
    b_bef(b, 10); b_bef(b, 20); b_bef(b, 50); b_bef(b, 60);
    b_be32(b, 1);                             /* 1 fill */
    b_u8(b, 0); b_u8(b, 0);
    b_u8(b, 10); b_u8(b, 20); b_u8(b, 30); b_u8(b, 255);
    b_u8(b, 110); b_u8(b, 120); b_u8(b, 130); b_u8(b, 155);
    { unsigned char z[48] = {0}; b_put(b, z, sizeof z); }
    b_u8(b, 0); b_bef(b, 0.0f); b_be16(b, 65535);
    b_be32(b, 3); b_bef(b, 0); b_bef(b, 0); b_bef(b, 10); b_bef(b, 0); b_bef(b, 0); b_bef(b, 10);
    b_be32(b, 3); b_bef(b, 10); b_bef(b, 20); b_bef(b, 50); b_bef(b, 20); b_bef(b, 10); b_bef(b, 60);
    b_be32(b, 3); b_be16(b, 0); b_be16(b, 1); b_be16(b, 2);
    b_be32(b, 1);                             /* 1 line */
    b_be16(b, 20); b_be16(b, 60);             /* start w=1, end w=3 */
    b_u8(b, 0); b_u8(b, 0); b_u8(b, 0); b_u8(b, 255);
    b_u8(b, 200); b_u8(b, 100); b_u8(b, 50); b_u8(b, 255);
    b_be32(b, 2); b_bef(b, 0); b_bef(b, 0); b_bef(b, 10); b_bef(b, 0);
    b_be32(b, 2); b_bef(b, 10); b_bef(b, 20); b_bef(b, 50); b_bef(b, 20);
    b_be32(b, 0);
    /* 1: font with 2 glyphs ('A'=65, 'B'=66) */
    b_be32(b, 5);
    b_str(b, "tt rich");
    { unsigned char z[6] = {0}; b_put(b, z, sizeof z); }
    b_be32(b, 2);
    b_be16(b, 65); b_be16(b, 500); b_be32(b, 0); b_be32(b, 0);
    b_be16(b, 66); b_be16(b, 500); b_be32(b, 0); b_be32(b, 0);
    /* 2: static text (kind 6) */
    b_be32(b, 6);
    b_bef(b, 0); b_bef(b, 0); b_bef(b, 100); b_bef(b, 30);
    b_bef(b, 1); b_bef(b, 1); b_bef(b, 0); b_bef(b, 0); b_bef(b, 5); b_bef(b, 10);
    b_be32(b, 1);                             /* 1 text record (15 bytes) */
    b_be16(b, 1);                             /* fontId = 1 */
    b_u8(b, 255); b_u8(b, 200); b_u8(b, 100); b_u8(b, 255);
    b_be16(b, 40); b_be16(b, 400);            /* xOff = 2, yOff = 20 */
    b_be16(b, 320);                           /* textHeight = 16 */
    b_be16(b, 0); b_u8(b, 2);                 /* firstGlyph = 0, numGlyphs = 2 */
    b_be32(b, 2);                             /* 2 glyphs (8 bytes each) */
    b_be32(b, 0); b_be32(b, 240);             /* idx=0 ('A'), adv=12 */
    b_be32(b, 1); b_be32(b, 200);             /* idx=1 ('B'), adv=10 */
}

static void make_bik(unsigned char *h, const char *magic, unsigned frames, unsigned w, unsigned hh, unsigned num, unsigned den, unsigned tracks)
{
    memset(h, 0, 64);
    memcpy(h, magic, 4);
    unsigned v[11] = { 0, 1000, frames, 500, frames, w, hh, num, den, 0, tracks };
    for (int i = 1; i < 11; i++) { h[i * 4] = (unsigned char)v[i]; h[i * 4 + 1] = (unsigned char)(v[i] >> 8);
                                    h[i * 4 + 2] = (unsigned char)(v[i] >> 16); h[i * 4 + 3] = (unsigned char)(v[i] >> 24); }
}

static void write_archive(void)
{
    sh_imgpreview_shutdown();
    for (int i = 0; i < 64 * 64; i++) {
        /* Runs, gradients and noise, so the LZ77 coder sees short and long matches at many distances. */
        unsigned r = (unsigned)i * 2654435761u;
        g_rgba[i * 4] = (unsigned char)(i % 64 < 20 ? 200 : (i * 7) & 0xFF);
        g_rgba[i * 4 + 1] = (unsigned char)(i / 64 * 4);
        g_rgba[i * 4 + 2] = (unsigned char)((i / 64) % 3 ? r >> 24 : 0x55);
        g_rgba[i * 4 + 3] = (unsigned char)(i % 64 < 32 ? 255 : r >> 16);
    }
    for (int i = 0; i < 32; i++) g_gray[i] = (unsigned char)(i * 8);

    buf_t res = {0}, item = {0};
    row_t rows[48];
    int n = 0;
#define ADD(type_, name_, bytes_, len_) do { rows[n].type = (type_); rows[n].name = (name_); rows[n].off = res.n; \
        rows[n].usz = (unsigned)(len_); b_put(&res, (bytes_), (len_)); n++; } while (0)
    ADD("snapCustomIcon", "snapicons/star", ICON_DECL, sizeof ICON_DECL - 1);
    ADD("snapTileImage", "tiles/bc", BC_DECL, sizeof BC_DECL - 1);
    ADD("snapTileImage", "tiles/bc4", BC4_DECL, sizeof BC4_DECL - 1);
    ADD("snapTileImage", "tiles/la", LA_DECL, sizeof LA_DECL - 1);
    ADD("weaponReticle", "weaponreticle/mp/shotgun", RETICLE_DECL, sizeof RETICLE_DECL - 1);
    ADD("weaponReticle", "weaponreticle/sp/missing", MISSING_DECL, sizeof MISSING_DECL - 1);
    ADD("material", "snap/icon_mat", ICON_MAT, sizeof ICON_MAT - 1);
    ADD("material", "snap/vt_mat", VT_MAT, sizeof VT_MAT - 1);
    ADD("material", "snap/bc_mat", BC_MAT, sizeof BC_MAT - 1);
    ADD("material", "snap/bc4_mat", BC4_MAT, sizeof BC4_MAT - 1);
    ADD("material", "snap/la_mat", LA_MAT, sizeof LA_MAT - 1);
    ADD("material", "gui/video_mat", VIDEO_MAT, sizeof VIDEO_MAT - 1);
    ADD("material", "gui/video_mat2", VIDEO_MAT2, sizeof VIDEO_MAT2 - 1);
    ADD("material", "gui/video_mat3", VIDEO_MAT3, sizeof VIDEO_MAT3 - 1);
    item.n = 0; make_bimage(&item, 0, 64, 64, 3, 4, g_rgba);
    ADD("image", "textures/icons/star", item.p, item.n);
    {
        /* BC1, one block: color0 pure red, every index 0. */
        static const unsigned char BLOCK[8] = { 0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0 };
        buf_t bc = {0};
        make_bimage(&bc, 10, 4, 4, 1, 0, BLOCK);
        ADD("image", "textures/icons/bc", bc.p, bc.n);
        free(bc.p);
    }
    {
        /* BC4 (fmt 24), one block: endpoint0 = 200, endpoint1 = 100, every index 0 -> (200,200,200,255). */
        static const unsigned char BLOCK4[8] = { 200, 100, 0, 0, 0, 0, 0, 0 };
        buf_t bc4 = {0};
        make_bimage(&bc4, 24, 4, 4, 1, 0, BLOCK4);
        ADD("image", "textures/icons/bc4", bc4.p, bc4.n);
        free(bc4.p);
    }
    {
        /* L8A8 (fmt 6), 2x2: (L, A) pairs expanded to (L, L, L, A). */
        static const unsigned char LA_PX[8] = { 10, 255, 80, 128, 160, 64, 240, 0 };
        buf_t la = {0};
        make_bimage(&la, 6, 2, 2, 1, 2, LA_PX);
        ADD("image", "textures/icons/la", la.p, la.n);
        free(la.p);
    }
    buf_t f1 = {0}, f2 = {0}, f3 = {0}, f4 = {0}, at = {0}, wide = {0}, swf = {0}, rswf = {0}, sat = {0};
    make_font(&f1, "idf+");
    ADD("font", "test font", f1.p, f1.n);
    make_font(&f2, "idf*");
    ADD("font", "old-font", f2.p, f2.n);
    make_font(&f4, "idf!");
    ADD("font", "bad-font", f4.p, f4.n);
    make_font(&f3, "idf+");
    ADD("font", "wide font", f3.p, f3.n);
    make_font(&f3, "idf+");
    ADD("font", "lost font", f3.p, f3.n);
    make_bimage(&at, 5, 8, 4, 1, 1, g_gray);
    ADD("image", "fonts/test_font/64_df.tga$borderclamp$alpha", at.p, at.n);
    ADD("image", "fonts/old_font/64_df.tga$borderclamp$alpha", at.p, at.n);
    {
        unsigned char *px = (unsigned char *)malloc(4100);
        for (int i = 0; i < 4100; i++) px[i] = (unsigned char)(i / 3 % 2 ? 90 : 30);
        make_bimage(&wide, 5, 4100, 1, 1, 1, px);
        free(px);
    }
    ADD("image", "fonts/wide_font/64_df.tga$borderclamp", wide.p, wide.n);
    ADD("material", "snapmap/test_font_worldText", "{ }", 3);
    make_swf(&swf);
    ADD("file", "generated/swf/test.bswf", swf.p, swf.n);
    make_rich_swf(&rswf);
    ADD("file", "generated/swf/rich.bswf", rswf.p, rswf.n);
    ADD("file", "generated/swf/broken.bswf", swf.p, swf.n - 3);
    ADD("file", "generated/swf/empty.bswf", "", 0);
    {
        unsigned char px[4 * 2 * 4];
        for (int i = 0; i < (int)sizeof px; i++) px[i] = (unsigned char)(i * 9);
        make_bimage(&sat, 0, 4, 2, 1, 4, px);
    }
    ADD("image", "generated/swf/test.bimage", sat.p, sat.n);
#undef ADD
    CHECK(write_file(L"snap_gameresources.resources", res.p, res.n));
    write_index(L"snap_gameresources.index", rows, n);
    CHECK(write_file(L"gameresources.resources", "x", 1));
    write_index(L"gameresources.index", rows, 0);

    unsigned char bik[64];
    make_bik(bik, "KB2j", 300, 1920, 1080, 30000, 1001, 1);
    CHECK(write_file(L"video\\intro\\logo.bik", bik, 64));
    make_bik(bik, "KB2j", 120, 1280, 720, 30, 1, 1);
    CHECK(write_file(L"video\\clip.bk2", bik, 64));
    make_bik(bik, "BIKi", 60, 640, 360, 30, 1, 0);
    CHECK(write_file(L"video\\old.bik", bik, 64));
    CHECK(write_file(L"video\\short.bik", "KB2", 3));
    CHECK(write_file(L"video\\fake.bik", "RIFF0000000000000000000000000000000000000000000000", 50));
    free(res.p); free(item.p); free(f1.p); free(f2.p); free(f3.p); free(f4.p); free(at.p); free(wide.p); free(swf.p); free(rswf.p); free(sat.p);
}

/* ---- the synthetic checks ---- */

static void check_icons(void)
{
    int ok = 0;
    unsigned w, h;
    int ch;
    char *out = inspect(SH_ASSET_ICON, "snapicons/star", "icon", NULL, &ok);
    CHECK(ok && out);
    CHECK(out && strstr(out, "\"type\":\"snapCustomIcon\"") && strstr(out, "[\"paletteIcon\",\"snap/icon_mat\"]") &&
          strstr(out, "[\"poiType\",\"POI_ARMOR\"]") && !strstr(out, "ignored"));
    CHECK(out && strstr(out, "\"role\":\"paletteIcon\",\"material\":\"snap/icon_mat\",\"hasMaterial\":true,"
                             "\"image\":\"textures/icons/star\",\"vt\":false"));
    CHECK(out && strstr(out, "\"role\":\"modelIcon\",\"material\":\"snap/vt_mat\",\"hasMaterial\":true,\"image\":null,\"vt\":true"));
    CHECK(json_int(out, "w") == 64 && json_int(out, "fullW") == 64 && json_int(out, "mips") == 3);
    unsigned char *px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && w == 64 && h == 64 && ch == 4 && memcmp(px, g_rgba, sizeof g_rgba) == 0);
    free(px);
    CHECK(out && !strstr(out, "\"reticle\""));
    sh_iface_text_free(out);

    /* The role argument picks which material decodes: the model icon is virtual-texture only. */
    out = inspect(SH_ASSET_ICON, "snapicons/star", "icon", "{\"role\":\"modelIcon\"}", &ok);
    CHECK(ok && out && !strstr(out, "\"uri\""));
    sh_iface_text_free(out);

    /* A virtual-texture material that names an image row decodes it (BC1). */
    out = inspect(SH_ASSET_ICON, "tiles/bc", "icon", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"image\":\"textures/icons/bc\"") && json_int(out, "format") == 10);
    px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && w == 4 && h == 4 && ch == 4);
    for (int i = 0; px && i < 16; i++) CHECK(px[i * 4] == 255 && px[i * 4 + 1] == 0 && px[i * 4 + 2] == 0 && px[i * 4 + 3] == 255);
    free(px);
    sh_iface_text_free(out);

    /* BC4 (fmt 24) and L8A8 (fmt 6) images decode cleanly to RGBA. */
    out = inspect(SH_ASSET_ICON, "tiles/bc4", "icon", NULL, &ok);
    CHECK(ok && out && json_int(out, "format") == 24);
    px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && w == 4 && h == 4 && ch == 4);
    for (int i = 0; px && i < 16; i++) CHECK(px[i * 4] == 200 && px[i * 4 + 1] == 200 && px[i * 4 + 2] == 200 && px[i * 4 + 3] == 255);
    free(px);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_ICON, "tiles/la", "icon", NULL, &ok);
    CHECK(ok && out && json_int(out, "format") == 6);
    px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && w == 2 && h == 2 && ch == 4);
    CHECK(px && px[0] == 10 && px[1] == 10 && px[2] == 10 && px[3] == 255 &&
          px[4] == 80 && px[7] == 128 && px[8] == 160 && px[11] == 64 && px[12] == 240 && px[15] == 0);
    free(px);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_ICON, "weaponreticle/mp/shotgun", "icon", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"reticle\":{\"style\":\"RETICLE_STYLE_DOT\",\"movie\":\"swf/mp_reticle.swf\"}"));
    CHECK(out && strstr(out, "[\"burstBar0.name1\",\"a\"]") && strstr(out, "\"images\":[]"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_ICON, "weaponreticle/sp/missing", "icon", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"movie\":\"swf/reticle.swf\"") && strstr(out, "\"style\":\"\"") &&
          strstr(out, "\"hasMaterial\":false,\"image\":null,\"vt\":false"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_ICON, "snapicons/none", "icon", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This asset is not in the game's files.") == 0);
    sh_iface_text_free(out);
}

static void check_fonts(void)
{
    int ok = 0;
    unsigned w, h;
    int ch;
    char *out = inspect(SH_ASSET_FONT, "test font", "font", NULL, &ok);
    CHECK(ok && out);
    CHECK(json_int(out, "pointSize") == 64 && json_int(out, "ascender") == 52 && json_int(out, "descender") == -12 &&
          json_int(out, "alignWord") == 3 && json_int(out, "glyphCount") == 3);
    CHECK(out && strstr(out, "\"distanceField\":true"));
    CHECK(out && strstr(out, "\"glyphs\":[[65,10,12,11,1,12,0,0],[66,9,12,11,-2,10,12,0],[20013,30,31,27,0,32,640,512]]"));
    CHECK(out && strstr(out, "{\"name\":\"fonts/test_font/64_df.tga\",\"present\":false}") &&
          strstr(out, "{\"name\":\"snapmap/test_font_worldText\",\"present\":true}") &&
          strstr(out, "{\"name\":\"snapmap/test_font_snapLabel\",\"present\":false}"));
    CHECK(out && strstr(out, "\"atlas\":{\"image\":\"fonts/test_font/64_df.tga$borderclamp$alpha\",\"w\":8,\"h\":4,\"scale\":1,\"format\":5"));
    unsigned char *px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && w == 8 && h == 4 && ch == 1 && memcmp(px, g_gray, sizeof g_gray) == 0);
    free(px);
    sh_iface_text_free(out);

    /* A 4100-pixel atlas is box-filtered by 3 to at most 2048 a side. */
    out = inspect(SH_ASSET_FONT, "wide font", "font", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"w\":4100,\"h\":1,\"scale\":3"));
    px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && w == 1367 && h == 1 && ch == 1);
    CHECK(px && px[0] == 30 && px[1] == 90 && px[2] == 30);
    free(px);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_FONT, "lost font", "font", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"atlas\":null,\"atlasWhy\":\"This font's glyph image is not in the game's files.\"") &&
          strstr(out, "\"distanceField\":false"));
    sh_iface_text_free(out);

    /* Older 12-byte idf* font header decodes its glyphs and atlas cleanly. */
    out = inspect(SH_ASSET_FONT, "old-font", "font", NULL, &ok);
    CHECK(ok && out && json_int(out, "pointSize") == 64 && json_int(out, "ascender") == 52 &&
          json_int(out, "descender") == -12 && json_int(out, "alignWord") == 0 && json_int(out, "glyphCount") == 3);
    CHECK(out && strstr(out, "\"glyphs\":[[65,10,12,11,1,12,0,0],[66,9,12,11,-2,10,12,0],[20013,30,31,27,0,32,640,512]]"));
    px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && w == 8 && h == 4 && ch == 1 && memcmp(px, g_gray, sizeof g_gray) == 0);
    free(px);
    sh_iface_text_free(out);
    {
        char img_out[256] = "", mat_out[256] = "";
        CHECK(sh_asset_media_image(SH_ASSET_FONT, "old-font", img_out, sizeof img_out, mat_out, sizeof mat_out) == 1);
        CHECK(strstr(img_out, "fonts/old_font/64_df.tga") != NULL);
    }

    out = inspect(SH_ASSET_FONT, "bad-font", "font", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This font uses an older format the game no longer reads.") == 0);
    sh_iface_text_free(out);
}

static void check_swf(void)
{
    int ok = 0;
    unsigned w, h;
    int ch;
    char *out = inspect(SH_ASSET_SWF, "swf/test.swf", "swf", NULL, &ok);
    CHECK(ok && out);
    CHECK(out && strstr(out, "\"name\":\"swf/test.swf\"") && strstr(out, "\"version\":23,\"width\":1280,\"height\":720,\"fps\":60,\"frames\":1"));
    CHECK(out && strstr(out, "\"atlas\":{\"image\":\"generated/swf/test.bimage\",\"w\":4,\"h\":2,\"present\":true}"));
    CHECK(out && strstr(out, "\"dictionary\":6,\"counts\":{\"empty\":1,\"image\":1,\"shape\":1,\"morph\":0,\"sprite\":1,\"font\":1,\"text\":0,\"editText\":1}"));
    CHECK(out && strstr(out, "\"fonts\":[{\"id\":3,\"name\":\"tt test\"}]"));
    CHECK(out && strstr(out, "\"images\":[{\"id\":4,\"material\":\"generated/swf/test\",\"w\":2,\"x\":1,\"h\":2,\"y\":0,\"cs\":[1,1,1,0.5]}]"));
    CHECK(out && strstr(out, "\"texts\":[{\"id\":0,\"b\":[-2,-2,300,40],\"font\":3,\"size\":24,\"color\":[255,128,0,255],\"align\":2,"
                             "\"var\":\"txtVar\",\"text\":\"Hi there \\\"quoted\\\"\"}]"));
    CHECK(out && strstr(out, "{\"name\":\"hello\",\"id\":1,\"kind\":\"shape\",\"parent\":-1}") &&
          strstr(out, "{\"name\":\"inner\",\"id\":1,\"kind\":\"shape\",\"parent\":2}"));
    CHECK(out && strstr(out, "{\"sprite\":-1,\"frame\":0,\"name\":\"intro\"}") && json_int(out, "scripts") == 3);
    CHECK(out && !strstr(out, "\"draw\""));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_SWF, "swf/test.swf", "swf", "{\"draw\":1}", &ok);
    CHECK(ok && out && strstr(out, "\"draw\":{\"root\":{\"k\":\"sprite\",\"fc\":1,\"st\":[1],\"fr\":[[{\"d\":1,\"c\":1,\"m\":[2,0,0,2,10,-5],\"n\":\"hello\"},{\"d\":2,\"c\":1,\"bl\":8}]]}"));
    CHECK(out && strstr(out, "{\"k\":\"sprite\",\"fc\":1,\"st\":[],\"fr\""));
    CHECK(out && strstr(out, "{\"k\":\"shape\",\"b\":[0,0,10,10],\"f\":[{\"t\":0,\"s\":0,\"c\":[10,20,30,255],\"m\":[0,0,0,0,0,0],\"gr\":[],\"fp\":0,\"bm\":65535,"
                             "\"v\":[0,0,10,0,0,10],\"i\":[0,1,2]}],\"l\":[{\"w\":2,\"c\":[1,2,3,4],\"v\":[0,0,5,5],\"i\":[]}]}"));
    CHECK(out && strstr(out, "{\"k\":\"image\",\"mat\":\"generated/swf/test\",\"w\":2,\"x\":1,\"h\":2,\"y\":0,\"cs\":[1,1,1,0.5]}") &&
          strstr(out, "{\"k\":\"font\",\"name\":\"tt test\"},") && strstr(out, "{\"k\":\"edit\",\"b\":[") && strstr(out, ",null]}"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_SWF, "swf/test.swf", "swfatlas", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"image\":\"generated/swf/test.bimage\",\"w\":4,\"h\":2,\"scale\":1"));
    unsigned char *px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && w == 4 && h == 2 && ch == 4);
    for (int i = 0; px && i < 32; i++) CHECK(px[i] == (unsigned char)(i * 9));
    free(px);
    sh_iface_text_free(out);

    /* Rich movie: PlaceObject3 filters, morph ratio + morph shape (kind 3), font glyph codes, static text (kind 6). */
    out = inspect(SH_ASSET_SWF, "swf/rich.swf", "swf", "{\"draw\":1}", &ok);
    CHECK(ok && out && strstr(out, "\"ra\":0.5") && strstr(out, "\"bl\":4") &&
          strstr(out, "\"fl\":[{\"t\":1,\"bx\":4,\"by\":8,\"p\":2},{\"t\":0,\"c\":[0,0,0,128],\"bx\":4,\"by\":4,\"an\":0,\"ds\":6,\"st\":1,\"f\":33},{\"t\":6,\"m\":[0.5,0,0,0,0,0,1,0,0,20,0,0,1,0,0,0,0,0,1,0]}]"));
    CHECK(out && strstr(out, "{\"k\":\"morph\",\"b\":[0,0,10,10],\"b2\":[10,20,50,60],\"f\":[{\"t\":0,\"s\":0,\"c\":[10,20,30,255],\"c2\":[110,120,130,155]") &&
          strstr(out, "\"v2\":[10,20,50,20,10,60]") && strstr(out, "\"w\":1,\"w2\":3"));
    CHECK(out && strstr(out, "{\"k\":\"font\",\"name\":\"tt rich\",\"g\":[65,66]}"));
    CHECK(out && strstr(out, "{\"k\":\"text\",\"b\":[0,0,100,30],\"m\":[1,1,0,0,5,10],\"r\":[[1,[255,200,100,255],2,20,16,0,2]],\"g\":[[0,12],[1,10]]}"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_SWF, "swf/broken.swf", "swf", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This movie could not be read.") == 0);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_SWF, "swf/broken.swf", "swfatlas", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This movie has no atlas image.") == 0);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_SWF, "swf/empty.swf", "swf", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This movie is empty in the game's files.") == 0);
    sh_iface_text_free(out);
}

static void check_video(void)
{
    int ok = 0;
    char *out = inspect(SH_ASSET_VIDEO, "video/intro/logo.bik", "video", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"codec\":\"Bink 2\",\"revision\":\"j\",\"width\":1920,\"height\":1080,\"frames\":300,"
                                   "\"fpsNum\":30000,\"fpsDen\":1001,\"fps\":29.97,\"seconds\":10.01"));
    CHECK(out && strstr(out, "\"audioTracks\":1") && strstr(out, "\"bytes\":64") && strstr(out, "\"canDecode\":false"));
    CHECK(out && strstr(out, "\"materials\":[\"gui/video_mat\",\"gui/video_mat2\"]"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_VIDEO, "video/clip.bk2", "video", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"codec\":\"Bink 2\"") && strstr(out, "\"width\":1280") &&
          strstr(out, "\"materials\":[\"gui/video_mat3\"]"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_VIDEO, "video/intro/logo.bik", "video_frame", "{\"frame\":0}", &ok);
    CHECK(!ok && out && strstr(out, "Bink decoder is not available"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_VIDEO, "video/old.bik", "video", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"codec\":\"Bink\",\"revision\":\"i\",\"width\":640") && strstr(out, "\"seconds\":2,") &&
          strstr(out, "\"materials\":[]"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_VIDEO, "video/short.bik", "video", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This video file is empty or cut short.") == 0);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_VIDEO, "video/fake.bik", "video", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This file is not a Bink video.") == 0);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_VIDEO, "video/../snap_gameresources.index", "video", NULL, &ok);
    CHECK(!ok && out && strcmp(out, "This video is not in the game's files.") == 0);
    sh_iface_text_free(out);
}

static void check_registry(void)
{
    int ok = 0;
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_ASSETS_STAGES;
    ok = sh_assets_slot(NULL, &call);
    CHECK(ok && call.out && strstr(call.out, "{\"id\":\"media\",\"actions\":[\"icon\",\"font\",\"swf\",\"swfatlas\",\"video\",\"video_frame\"]}"));
    sh_iface_text_free(call.out);
    char *out = inspect(SH_ASSET_FONT, "test font", "nope", NULL, &ok);
    CHECK(!ok && out && strstr(out, "has no action"));
    sh_iface_text_free(out);
}

/* ---- the installed archives ---- */

static int count_lines(const char *list)
{
    int n = 0;
    for (const char *p = list; p && *p; ++p) n += *p == '\n';
    return n;
}

/* Calls `action` on every row of `kind`; returns the number that succeeded. Refusals of a zero-byte record (the
 * archives hold a few) are counted in *empty, every other refusal in *failed. */
static int sweep(int kind, const char *action, const char *args, int *total, int *failed, int *empty, char *first_fail, size_t cap,
                 unsigned long long *bytes)
{
    char *list = sh_imgpreview_list(kind);
    int good = 0;
    *total = *failed = *empty = 0;
    first_fail[0] = 0;
    for (char *p = list; p && *p; ) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        if (*p) {
            int ok = 0;
            char *out = inspect(kind, p, action, args, &ok);
            (*total)++;
            if (ok) {
                good++;
                if (bytes && out) *bytes += strlen(out);
                if (out && strstr(out, "\"drawWhy\":")) {
                    (*failed)++;
                    if (!first_fail[0]) _snprintf_s(first_fail, cap, _TRUNCATE, "%s: drawWhy present", p);
                }
            }
            else if (out && strstr(out, "is empty in the game")) (*empty)++;
            else { (*failed)++; if (!first_fail[0]) _snprintf_s(first_fail, cap, _TRUNCATE, "%s: %s", p, out ? out : "(null)"); }
            sh_iface_text_free(out);
        }
        if (!e) break;
        p = e + 1;
    }
    sh_iface_text_free(list);
    return good;
}

static void check_installed(const char *doom)
{
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%hs", doom);
    wchar_t probe[MAX_PATH];
    _snwprintf_s(probe, MAX_PATH, _TRUNCATE, L"%ls\\base\\snap_gameresources.pindex", g_root);
    if (GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES) {
        printf("installed archives: skipped (no .pindex under %s\\base)\n", doom);
        return;
    }
    sh_imgpreview_shutdown();
    ULONGLONG started = GetTickCount64();
    int ok = 0;
    unsigned w, h;
    int ch;

    /* Fonts: korataki rg and the older idf* zero threes both read whole with their distance-field atlases. */
    char *out = inspect(SH_ASSET_FONT, "korataki rg", "font", NULL, &ok);
    CHECK(ok && out && json_int(out, "pointSize") == 64 && json_int(out, "glyphCount") > 90 &&
          strstr(out, "\"distanceField\":true") && strstr(out, "[65,"));
    unsigned char *px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && ch == 1 && w >= 512 && h >= 512 && json_int(out, "scale") == 1);
    free(px);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_FONT, "zero threes", "font", NULL, &ok);
    CHECK(ok && out && json_int(out, "pointSize") == 64 && json_int(out, "ascender") == 59 &&
          json_int(out, "descender") == -16 && json_int(out, "glyphCount") == 195 &&
          strstr(out, "\"distanceField\":true"));
    px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && ch == 1 && w == 896 && h == 896 && json_int(out, "scale") == 1);
    free(px);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_FONT, "dflihei_bd", "font", NULL, &ok);
    CHECK(ok && out && json_int(out, "scale") == 3 && json_int(out, "w") == 4224);
    px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && w == 1408 && h == 1408 && ch == 1);
    free(px);
    sh_iface_text_free(out);

    /* Movies: the compass and the reticle movie with their instance names, drawn; the compass atlas decodes. */
    out = inspect(SH_ASSET_SWF, "swf/hud/compass.swf", "swf", "{\"draw\":1}", &ok);
    CHECK(ok && out && strstr(out, "\"name\":\"dashes\"") && strstr(out, "\"name\":\"verticality\"") &&
          strstr(out, "\"atlas\":{\"image\":\"generated/swf/hud/compass.bimage\",\"w\":128,\"h\":64,\"present\":true}") &&
          strstr(out, "\"draw\":{\"root\":"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_SWF, "swf/reticle.swf", "swf", "{\"draw\":1}", &ok);
    CHECK(ok && out && strstr(out, "\"name\":\"shotgun\"") && strstr(out, "\"name\":\"chainsaw\"") && strstr(out, "\"draw\":{"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_SWF, "swf/hud/compass.swf", "swfatlas", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"w\":128,\"h\":64,\"scale\":1,\"format\":23"));
    px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && w == 128 && h == 64 && ch == 4);
    free(px);
    sh_iface_text_free(out);

    /* Sweeps. */
    char fail[512];
    int total, failed, empty;
    unsigned long long draw_bytes = 0, cdraw_bytes = 0;
    int fonts = sweep(SH_ASSET_FONT, "font", NULL, &total, &failed, &empty, fail, sizeof fail, NULL);
    printf("  fonts: %d of %d read (%d refused%s%s)\n", fonts, total, failed, failed ? "; first: " : "", fail);
    CHECK(total == 22 && fonts == 22 && failed == 0);
    int swfs = sweep(SH_ASSET_SWF | SH_ASSET_FLAG_SNAPMAP, "swf", "{\"draw\":1}", &total, &failed, &empty, fail, sizeof fail, &draw_bytes);
    printf("  SnapMap movies: %d of %d read and drawn (%llu bytes of JSON; %d zero-byte; %d refused%s%s)\n", swfs, total,
           draw_bytes, empty, failed, failed ? "; first: " : "", fail);
    CHECK(total > 150 && failed == 0 && swfs + empty == total && empty < 15);
    int cswfs = sweep(SH_ASSET_SWF | SH_ASSET_FLAG_CAMPAIGN, "swf", "{\"draw\":1}", &total, &failed, &empty, fail, sizeof fail, &cdraw_bytes);
    printf("  Campaign movies: %d of %d read and drawn (%llu bytes of JSON; %d zero-byte; %d refused%s%s)\n", cswfs, total,
           cdraw_bytes, empty, failed, failed ? "; first: " : "", fail);
    CHECK(total > 200 && failed == 0 && cswfs + empty == total && empty < 5);
    int atl = sweep(SH_ASSET_SWF | SH_ASSET_FLAG_SNAPMAP, "swfatlas", NULL, &total, &failed, &empty, fail, sizeof fail, NULL);
    printf("  SnapMap movie atlases: %d of %d decoded (%d without one%s%s)\n", atl, total, failed, failed ? "; first: " : "", fail);
    CHECK(atl > 100);
    unsigned long long icon_bytes = 0;
    int icons = sweep(SH_ASSET_ICON, "icon", NULL, &total, &failed, &empty, fail, sizeof fail, &icon_bytes);
    printf("  icon decls: %d of %d read (%llu bytes of JSON; %d refused%s%s)\n", icons, total, icon_bytes, failed,
           failed ? "; first: " : "", fail);
    CHECK(total > 200 && failed == 0);

    /* Icons: a SnapMap POI icon decodes a file image; a reticle names its movie and style. */
    char *list = sh_imgpreview_list(SH_ASSET_ICON);
    int decoded = 0, vt = 0, reticles = 0;
    for (char *p = list; p && *p; ) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        out = inspect(SH_ASSET_ICON, p, "icon", NULL, &ok);
        if (ok && out) {
            decoded += strstr(out, "\"uri\":\"data:image/png") != NULL;
            vt += strstr(out, "\"vt\":true") != NULL;
            reticles += strstr(out, "\"reticle\":{\"style\":\"RETICLE_STYLE_") != NULL;
            if (decoded == 1 && strstr(out, "\"uri\":\"")) {
                px = decode_uri(out, 0, &w, &h, &ch);
                CHECK(px && ch == 4 && w > 0 && h > 0 && (long long)w == json_int(out, "w"));
                free(px);
                decoded++;
            }
        }
        sh_iface_text_free(out);
        if (!e) break;
        p = e + 1;
    }
    sh_iface_text_free(list);
    printf("  icons: %d decoded to PNG, %d virtual-texture only, %d reticles with a style\n", decoded, vt, reticles);
    CHECK(decoded > 20 && vt > 20 && reticles > 50);

    /* Consecutive playback, skipped frames and backwards seeks must agree with independent reads. */
    {
        const char *film = "video/UAC_LoadingScreen.bik";
        const int frames[] = { 0, 1, 3, 4, 2 };
        char *expected[5];
        for (int stream = 0; stream <= 1; ++stream) {
            for (int i = 0; i < 5; ++i) {
                char args[80];
                sprintf_s(args, sizeof args, "{\"max\":128,\"frame\":%d,\"stream\":%d}", frames[i], stream);
                out = inspect(SH_ASSET_VIDEO, film, "video_frame", args, &ok);
                CHECK(ok && out && json_int(out, "frame") == frames[i]);
                if (!stream) expected[i] = out;
                else {
                    CHECK(out && expected[i] && !strcmp(expected[i], out));
                    sh_iface_text_free(expected[i]);
                    sh_iface_text_free(out);
                }
            }
        }
        out = inspect(SH_ASSET_VIDEO, film, "video_frame", "{\"close\":1}", &ok);
        CHECK(ok && out && !strcmp(out, "{}"));
        sh_iface_text_free(out);
    }

    /* Videos: real Bink 1 (BIKi) and Bink 2 (KB2j .bik and .bk2) decode via installed bink2w64.dll. */
    out = inspect(SH_ASSET_VIDEO, "video/dossier.bik", "video_frame", "{\"frame\":30,\"max\":640}", &ok);
    CHECK(ok && out && json_int(out, "frame") == 30 && json_int(out, "w") == 640 && json_int(out, "h") == 360);
    px = decode_uri(out, 0, &w, &h, &ch);
    {
        unsigned mx = 0;
        for (size_t i = 0; px && i < (size_t)w * h * 4; i += 4) {
            if (px[i] > mx) mx = px[i];
            if (px[i + 1] > mx) mx = px[i + 1];
            if (px[i + 2] > mx) mx = px[i + 2];
        }
        CHECK(px && ch == 4 && w == 640 && h == 360 && mx > 20);
    }
    free(px);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_VIDEO, "video/map_intros/game/sp/LoadScreenArgentTower.bk2", "video", NULL, &ok);
    CHECK(ok && out && strstr(out, "\"codec\":\"Bink 2\"") && strstr(out, "\"canDecode\":true") &&
          strstr(out, "\"uri\":\"data:image/png;base64,"));
    px = decode_uri(out, 0, &w, &h, &ch);
    CHECK(px && ch == 4 && w == 640 && h == 360);
    free(px);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_VIDEO, "video/map_intros/game/sp/LoadScreenArgentTower.bk2", "video_frame", "{\"frame\":100,\"max\":640}", &ok);
    CHECK(ok && out && json_int(out, "frame") == 100 && json_int(out, "w") == 640 && json_int(out, "h") == 360);
    px = decode_uri(out, 0, &w, &h, &ch);
    {
        unsigned mx = 0;
        for (size_t i = 0; px && i < (size_t)w * h * 4; i += 4) {
            if (px[i] > mx) mx = px[i];
            if (px[i + 1] > mx) mx = px[i + 1];
            if (px[i + 2] > mx) mx = px[i + 2];
        }
        CHECK(px && ch == 4 && w == 640 && h == 360 && mx > 50);
    }
    free(px);
    sh_iface_text_free(out);

    list = sh_imgpreview_list(SH_ASSET_VIDEO | SH_ASSET_FLAG_SNAPMAP);
    int videos = 0, bink2 = 0, paired = 0, vdecoded = 0, refused = 0;
    for (char *p = list; p && *p; ) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        out = inspect(SH_ASSET_VIDEO, p, "video", NULL, &ok);
        if (ok && out) {
            videos++;
            bink2 += strstr(out, "\"codec\":\"Bink 2\"") != NULL;
            paired += strstr(out, "\"materials\":[\"") != NULL;
            vdecoded += strstr(out, "\"uri\":\"data:image/png;base64,") != NULL;
            CHECK(json_int(out, "width") > 0 && json_int(out, "frames") > 0);
        } else {
            refused++;
            CHECK(out && (strstr(out, "empty or cut short") || strstr(out, "not a Bink video")));
        }
        sh_iface_text_free(out);
        if (!e) break;
        p = e + 1;
    }
    sh_iface_text_free(list);
    /* Also sweep all loose .bk2 files directly (covers both pre- and post-imgpreview .bk2 scan). */
    int bk2_ok = 0, bk2_decoded = 0;
    {
        wchar_t pat[MAX_PATH];
        WIN32_FIND_DATAW fd;
        _snwprintf_s(pat, MAX_PATH, _TRUNCATE, L"%ls\\base\\video\\map_intros\\game\\sp\\*.bk2", g_root);
        HANDLE hf = FindFirstFileW(pat, &fd);
        if (hf != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                char rel[256];
                _snprintf_s(rel, sizeof rel, _TRUNCATE, "video/map_intros/game/sp/%ls", fd.cFileName);
                out = inspect(SH_ASSET_VIDEO, rel, "video", NULL, &ok);
                if (ok && out) {
                    bk2_ok++;
                    bk2_decoded += strstr(out, "\"uri\":\"data:image/png;base64,") != NULL;
                }
                sh_iface_text_free(out);
            } while (FindNextFileW(hf, &fd));
            FindClose(hf);
        }
    }
    printf("  videos: %d listed read (%d Bink 2, %d decoded poster), %d .bk2 read (%d decoded poster), %d paired, %d refused\n",
           videos, bink2, vdecoded, bk2_ok, bk2_decoded, paired, refused);
    CHECK(videos >= 40 && vdecoded == videos && bk2_ok == 13 && bk2_decoded == 13 && bink2 >= 35 && paired >= 5 && refused <= 2);

    printf("installed archives: media stage checked in %llu ms\n", (unsigned long long)(GetTickCount64() - started));
    sh_imgpreview_shutdown();
}

int main(int argc, char **argv)
{
    wchar_t tmp[MAX_PATH], p[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%lsmediastage-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(g_root, NULL);
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);                CreateDirectoryW(p, NULL);
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video", g_root);         CreateDirectoryW(p, NULL);
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video\\intro", g_root);  CreateDirectoryW(p, NULL);
    write_archive();

    check_registry();
    check_icons();
    check_fonts();
    check_swf();
    check_video();
    sh_imgpreview_shutdown();

    {
        const wchar_t *leaves[] = { L"snap_gameresources.resources", L"snap_gameresources.index", L"gameresources.resources",
            L"gameresources.index", L"video\\intro\\logo.bik", L"video\\clip.bk2", L"video\\old.bik", L"video\\short.bik", L"video\\fake.bik" };
        for (int i = 0; i < (int)(sizeof leaves / sizeof leaves[0]); ++i) remove_file(leaves[i]);
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video\\intro", g_root); RemoveDirectoryW(p);
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base\\video", g_root);        RemoveDirectoryW(p);
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);               RemoveDirectoryW(p);
        RemoveDirectoryW(g_root);
    }

    for (int i = 1; i < argc; ++i)
        if (strncmp(argv[i], "doom=", 5) == 0) check_installed(argv[i] + 5);
        else if (strcmp(argv[i], "nodoom") == 0) printf("installed archives: skipped (no -Doom)\n");

    if (failures) { printf("asset_stage_media_test: %d failure(s)\n", failures); return 1; }
    printf("asset_stage_media_test: all checks passed\n");
    return 0;
}
