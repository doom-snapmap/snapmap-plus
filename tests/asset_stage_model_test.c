/* asset_stage_model_test.c -- the Asset Workbench model stage (asset_stage_model.c) through the ext 41 assets
 * slot: synthetic .lwo / particle / BCM8 / md6mesh / md6skl / md6anim / skins / animWeb / bimage records in a
 * temporary base folder, then (doom=<game dir>) the installed 13954591 archives, read-only. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/imgpreview.c"
#include "../src/backend/asset_inspect.h"
#include "../src/backend/asset_export.h"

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

/* ---- growable byte buffer ---- */
typedef struct { unsigned char *p; size_t n, cap; } buf;
static void b_put(buf *b, const void *s, size_t n)
{
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap : 4096;
        while (c < b->n + n) c *= 2;
        b->p = (unsigned char *)realloc(b->p, c);
        b->cap = c;
    }
    if (n) memcpy(b->p + b->n, s, n);
    b->n += n;
}
static void b_u8(buf *b, unsigned v) { unsigned char c = (unsigned char)v; b_put(b, &c, 1); }
static void b_be16(buf *b, unsigned v) { unsigned char c[2] = { (unsigned char)(v >> 8), (unsigned char)v }; b_put(b, c, 2); }
static void b_be32(buf *b, unsigned v) { unsigned char c[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v }; b_put(b, c, 4); }
static void b_le32(buf *b, unsigned v) { unsigned char c[4] = { (unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24) }; b_put(b, c, 4); }
static void b_bef(buf *b, float f) { unsigned u; memcpy(&u, &f, 4); b_be32(b, u); }
static void b_zero(buf *b, size_t n) { while (n--) b_u8(b, 0); }
static void b_idstr(buf *b, const char *s) { b_le32(b, (unsigned)strlen(s)); b_put(b, s, strlen(s)); }
static void b_set_be16(buf *b, size_t at, unsigned v) { b->p[at] = (unsigned char)(v >> 8); b->p[at + 1] = (unsigned char)v; }

/* One 48-byte idDrawVert: position, uv, normal up, packed weights, joint bytes. */
static void b_vert(buf *b, float x, float y, float z, float s, float t, unsigned w_nib, unsigned w1, const unsigned char *joints)
{
    b_bef(b, x); b_bef(b, y); b_bef(b, z); b_bef(b, s); b_bef(b, t);
    b_u8(b, 128); b_u8(b, 128); b_u8(b, 255); b_u8(b, w_nib);
    b_u8(b, 255); b_u8(b, 128); b_u8(b, 128); b_u8(b, w1);
    for (int i = 0; i < 4; ++i) b_u8(b, joints ? joints[i] : 0);
    b_zero(b, 16);
}

/* ---- containers ---- */
typedef struct { const char *type, *name; size_t off, len; } row_t;
#define MAX_ROWS 64
static row_t g_rows[MAX_ROWS];
static int g_nrows;
static buf g_res;

static void add_row(const char *type, const char *name, const void *bytes, size_t n)
{
    g_rows[g_nrows].type = type; g_rows[g_nrows].name = name;
    g_rows[g_nrows].off = g_res.n; g_rows[g_nrows].len = n;
    g_nrows++;
    b_put(&g_res, bytes, n);
}
static void add_text(const char *type, const char *name, const char *text) { add_row(type, name, text, strlen(text)); }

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

/* <stem>.index: 05 'SER', BE row count at 0x20, rows from 0x28 (three LE idStrs, BE offset u64, sizes, ...). */
static void write_index(const wchar_t *leaf, const row_t *rows, int n)
{
    buf b = { 0 };
    b_u8(&b, 5); b_put(&b, "SER", 3); b_zero(&b, 0x1C);
    b_be32(&b, (unsigned)n); b_zero(&b, 4);
    for (int i = 0; i < n; ++i) {
        const char *f[3] = { rows[i].type, rows[i].name, "payload/path" };
        for (int k = 0; k < 3; ++k) b_idstr(&b, f[k]);
        b_be32(&b, 0); b_be32(&b, (unsigned)rows[i].off);
        b_be32(&b, (unsigned)rows[i].len); b_be32(&b, (unsigned)rows[i].len);
        b_zero(&b, 4); b_u8(&b, 0);
        if (i + 1 < n) b_zero(&b, 4);
    }
    CHECK(write_file(leaf, b.p, b.n));
    free(b.p);
}

/* ---- fixtures ---- */
static void make_bmodel_v(buf *b, const char *material, unsigned grid, unsigned surfaces, unsigned version)
{
    b_u8(b, version); b_put(b, "\x4c\x4d\x42", 3); b_be32(b, 1); b_be32(b, surfaces);
    for (unsigned s = 0; s < surfaces; ++s) {
        unsigned nv = (grid + 1) * (grid + 1), ni = grid * grid * 6;
        b_idstr(b, material); b_zero(b, version == 0x1b ? 4 : 0); b_zero(b, 12);
        b_be32(b, nv); b_be32(b, ni); b_zero(b, 44);
        for (unsigned y = 0; y <= grid; ++y)
            for (unsigned x = 0; x <= grid; ++x)
                b_vert(b, (float)x + (float)s * (float)(grid + 2), (float)y, 0, (float)x / (float)grid, (float)y / (float)grid, 0, 0, NULL);
        for (unsigned y = 0; y < grid; ++y)
            for (unsigned x = 0; x < grid; ++x) {
                unsigned a = y * (grid + 1) + x, c = a + grid + 1;
                b_be16(b, a); b_be16(b, a + 1); b_be16(b, c);
                b_be16(b, a + 1); b_be16(b, c + 1); b_be16(b, c);
            }
        b_zero(b, 32);
    }
    b_zero(b, 24);
}
static void make_bmodel(buf *b, const char *material, unsigned grid, unsigned surfaces) { make_bmodel_v(b, material, grid, surfaces, 0x1b); }

/* Mega .bmodel with 2 VMTR patches, uv1 != uv0, and non-default vertex colors. */
static void make_bmodel_mega_vcol(buf *b)
{
    b_put(b, "\x1b\x4c\x4d\x42", 4); b_be32(b, 0); b_be32(b, 1);
    b_idstr(b, "maps/modules/palettes/mega_blessed/mega.decl");
    b_be32(b, 0); b_be32(b, 0); b_be32(b, 0); b_be32(b, 2);   /* 2 VMTR patches */
    b_idstr(b, "textures/test/wall_a");
    b_idstr(b, "textures/test/wall_b");
    b_be32(b, 6); b_be32(b, 6); b_zero(b, 44);
    for (int i = 0; i < 6; ++i) {
        size_t at = b->n;
        unsigned patch = (unsigned)(i / 3);
        b_vert(b, (float)(i % 3), (float)patch, 0.0f, 0.1f, 0.1f, 0, 0, NULL);
        /* +0x1C RGBA vertex color */
        b->p[at + 0x1C] = 120; b->p[at + 0x1D] = 180; b->p[at + 0x1E] = 240; b->p[at + 0x1F] = 255;
        /* +0x20 uv1 (BE f32 x2) and +0x28 BE u16 patch_idx */
        float u1 = patch ? 0.75f : 0.25f, v1 = 0.5f;
        unsigned uu, vv; memcpy(&uu, &u1, 4); memcpy(&vv, &v1, 4);
        b_set_be16(b, at + 0x20, uu >> 16); b_set_be16(b, at + 0x22, uu & 0xFFFF);
        b_set_be16(b, at + 0x24, vv >> 16); b_set_be16(b, at + 0x26, vv & 0xFFFF);
        b_set_be16(b, at + 0x28, patch);
    }
    for (unsigned i = 0; i < 6; ++i) b_be16(b, i);
    b_zero(b, 32);
    b_zero(b, 24);
}

/* BCM8 with table 3 polygon (1 quad = 2 triangles) + table 4 edge refs + table 5 edges + table 6 verts. */
static void make_bcm_poly(buf *b)
{
    b_put(b, "BCM8", 4); b_zero(b, 52); b_u8(b, 0);
    b_be32(b, 0); b_be32(b, 1);
    b_be32(b, 224); b_be32(b, 0); b_zero(b, 24);
    size_t blob = b->n;
    b_zero(b, 224);
    /* T6 verts @ 112 (4*16=64 -> 176), T5 edges @ 176 (4*4=16 -> 192), T3 polys @ 192 (1*16 -> 208), T4 refs @ 208 (4*2 -> 216) */
    unsigned cnt[9] = { 0, 0, 0, 1, 4, 4, 4, 0, 0 }, off[9] = { 0, 0, 0, 192, 208, 176, 112, 0, 0 };
    for (int t = 0; t < 9; ++t) {
        unsigned char *p = b->p + blob + 36 + t * 8;
        p[0] = (unsigned char)(cnt[t] >> 24); p[1] = (unsigned char)(cnt[t] >> 16); p[2] = (unsigned char)(cnt[t] >> 8); p[3] = (unsigned char)cnt[t];
        p[4] = (unsigned char)(off[t] >> 24); p[5] = (unsigned char)(off[t] >> 16); p[6] = (unsigned char)(off[t] >> 8); p[7] = (unsigned char)off[t];
    }
    float v[4][3] = { { 0, 0, 0 }, { 8, 0, 0 }, { 8, 8, 0 }, { 0, 8, 0 } };
    for (int i = 0; i < 4; ++i)
        for (int c = 0; c < 4; ++c) {
            float f = c < 3 ? v[i][c] : 0; unsigned u; memcpy(&u, &f, 4);
            unsigned char *p = b->p + blob + 112 + i * 16 + c * 4;
            p[0] = (unsigned char)(u >> 24); p[1] = (unsigned char)(u >> 16); p[2] = (unsigned char)(u >> 8); p[3] = (unsigned char)u;
        }
    unsigned e[4][2] = { { 0, 1 }, { 1, 2 }, { 3, 2 }, { 3, 0 } };
    for (int i = 0; i < 4; ++i) { b_set_be16(b, blob + 176 + i * 4, e[i][0]); b_set_be16(b, blob + 176 + i * 4 + 2, e[i][1]); }
    b->p[blob + 192 + 12] = 0x01; b->p[blob + 192 + 13] = 4; b_set_be16(b, blob + 192 + 14, 0);
    /* Edge 2 is reversed (3->2 becomes 2->3) */
    unsigned refs[4] = { 0, 1, 0x8002u, 3 };
    for (int i = 0; i < 4; ++i) b_set_be16(b, blob + 208 + i * 2, refs[i]);
    b_put(b, "BCM8", 4);
}

/* An md6mesh with 2 named blend shapes ("openShape", "wideShape") and non-zero quantized deltas. */
static void make_md6mesh_blend(buf *b)
{
    static const unsigned char j0[4] = { 0, 0, 0, 0 };
    b_put(b, "\x2b\x02\x4d\x4d", 4); b_be32(b, 1); b_be32(b, 2);
    b_idstr(b, "md6/test/assets/mesh/rig.md6skl");
    b_zero(b, 24); b_u8(b, 1); b_idstr(b, "");
    b_be16(b, 2); b_u8(b, 0); b_u8(b, 1);
    b_zero(b, 24);
    /* mid_block: 2 blend shape names + 36-byte bias/invScale/scale trailer */
    b_be32(b, 2); b_idstr(b, "openShape"); b_idstr(b, "wideShape");
    b_bef(b, 0.0f); b_bef(b, 0.0f); b_bef(b, 0.0f);       /* bias */
    b_bef(b, 10.0f); b_bef(b, 10.0f); b_bef(b, 10.0f);    /* invScale */
    b_bef(b, 0.1f); b_bef(b, 0.1f); b_bef(b, 0.1f);       /* scale */
    b_be32(b, 1);
    b_idstr(b, "head"); b_idstr(b, "models/test/skinmat"); b_u8(b, 0);
    b_be32(b, 1); b_be32(b, 3); b_be32(b, 1); b_zero(b, 24);
    b_vert(b, 0, 0, 0, 0, 0, 0, 0, j0);
    b_vert(b, 2, 0, 0, 1, 0, 0, 0, j0);
    b_vert(b, 0, 2, 0, 0, 1, 0, 0, j0);
    b_be16(b, 0); b_be16(b, 1); b_be16(b, 2);
    b_be32(b, 0); b_be32(b, 2); b_be32(b, 0); b_u8(b, 0);   /* jointOffset, jointCount, checksum, morph=0 */
    b_be32(b, 2);   /* 2 blend shapes: 2 * 3 * 8 = 48 bytes */
    for (int s = 0; s < 2; ++s)
        for (int v = 0; v < 3; ++v) {
            unsigned char rec[8] = { (unsigned char)(s == 0 ? 10 : 0), (unsigned char)(s == 1 ? 20 : 0), 0, 0, 128, 128, 128, 128 };
            b_put(b, rec, 8);
        }
    b_be32(b, 1); b_idstr(b, "head"); b_zero(b, 12);
    b_put(b, "\x2b\x02\x4d\x4d", 4);
}

/* Legacy 25 02 41 4d anim with additive flag, root motion (120, 0, 0), constU[0]=0.75 and animU[1]: 1.0 -> 0.0. */
static void make_anim_v25(buf *b)
{
    buf d = { 0 };
    b_zero(&d, 0x120);
    unsigned hdr[13] = { 0x120, 0x0401, 3, 30, 1, 0xC0, 0xC0, 0xB0, 0xB6, 0xB6, 0xB6, 0, 0 };
    for (int i = 0; i < 13; ++i) b_set_be16(&d, 0x0C + i * 2, hdr[i]);
    /* endDelta.t at +0x78: (120, 0, 0) */
    { float rm = 120.0f; unsigned u; memcpy(&u, &rm, 4); b_set_be16(&d, 0x78, u >> 16); b_set_be16(&d, 0x7A, u & 0xFFFF); }
    b_set_be16(&d, 0x90, 1);
    /* Maps relative to 0x90: constR=0x14, constS=0x17, constT=0x17, constU=0x18, animR=0x17, animS=0x17, animT=0x1B, animU=0x1E */
    unsigned maps[8] = { 0x14, 0x17, 0x17, 0x18, 0x17, 0x17, 0x1B, 0x1E };
    for (int i = 0; i < 8; ++i) b_set_be16(&d, 0x94 + i * 2, maps[i]);
    d.p[0xA4] = 1; d.p[0xA5] = 1; d.p[0xA6] = 0;      /* constR: joint 0 */
    d.p[0xA7] = 0;                                     /* empty */
    d.p[0xA8] = 1; d.p[0xA9] = 1; d.p[0xAA] = 0;      /* constU: channel 0 */
    d.p[0xAB] = 1; d.p[0xAC] = 1; d.p[0xAD] = 1;      /* animT: joint 1 */
    d.p[0xAE] = 1; d.p[0xAF] = 1; d.p[0xB0] = 1;      /* animU: channel 1 */
    /* Place constR at 0xB2, constU at 0xB8, fs_tbl at 0xC0 */
    b_set_be16(&d, 0x1A, 0xB2); b_set_be16(&d, 0x1C, 0xB8); b_set_be16(&d, 0x1E, 0xB8); b_set_be16(&d, 0x20, 0xB8);
    for (int i = 0; i < 3; ++i) b_set_be16(&d, 0xB2 + i * 2, 0x4000);
    { float cu = 0.75f; unsigned u; memcpy(&u, &cu, 4); b_set_be16(&d, 0xB8, u >> 16); b_set_be16(&d, 0xBA, u & 0xFFFF); }
    b_set_be16(&d, 0xC0, 0x0D); b_set_be16(&d, 0xC2, 0);   /* frameset at 0x0D * 16 = 0xD0 */
    size_t base = 0xD0;
    /* firstR=0x28, firstS=0x28, firstT=0x28, firstU=0x34, rangeR=0x38, rangeS=0x38, rangeT=0x38, rangeU=0x44,
     * RBits=0x48, SBits=0x48, TBits=0x48, UBits=0x49 */
    unsigned fs[19] = { 0x28, 0x28, 0x28, 0x34, 0x38, 0x38, 0x38, 0x44, 0x48, 0x48, 0x48, 0x49, 0, 0, 0, 0, 0x4C, 0, 3 };
    for (int i = 0; i < 19; ++i) b_set_be16(&d, base + i * 2, fs[i]);
    float first_t[3] = { 0, 0, 10 }, key_t[3] = { 0, 0, 20 }, first_u = 1.0f, key_u = 0.0f;
    for (int i = 0; i < 3; ++i) {
        unsigned u; memcpy(&u, &first_t[i], 4);
        b_set_be16(&d, base + 0x28 + i * 4, u >> 16); b_set_be16(&d, base + 0x28 + i * 4 + 2, u & 0xFFFF);
        memcpy(&u, &key_t[i], 4);
        b_set_be16(&d, base + 0x38 + i * 4, u >> 16); b_set_be16(&d, base + 0x38 + i * 4 + 2, u & 0xFFFF);
    }
    { unsigned u; memcpy(&u, &first_u, 4); b_set_be16(&d, base + 0x34, u >> 16); b_set_be16(&d, base + 0x36, u & 0xFFFF); }
    { unsigned u; memcpy(&u, &key_u, 4); b_set_be16(&d, base + 0x44, u >> 16); b_set_be16(&d, base + 0x46, u & 0xFFFF); }
    d.p[base + 0x48] = 0x20; /* TBits: key at frame 2 */
    d.p[base + 0x49] = 0x20; /* UBits: key at frame 2 */
    b_put(b, "\x25\x02\x41\x4d", 4); b_be32(b, 1); b_be32(b, 2);
    b_idstr(b, "md6/test/assets/mesh/rig.md6skl");
    b_zero(b, 24); b_be32(b, (unsigned)d.n); b_put(b, d.p, d.n);
    free(d.p);
}

/* A breakable's .dmodel: two tetrahedron pieces, piece 1 moved to x = 10, one surface with a triangle each. */
static void make_dmodel(buf *b)
{
    b_put(b, "\x02\x02\x4d\x44", 4); b_be32(b, 0); b_bef(b, 1.0f);
    for (int i = 0; i < 6; ++i) b_bef(b, i < 3 ? 0.0f : 11.0f);
    b_be32(b, 2);
    for (int p = 0; p < 2; ++p) {
        size_t at = b->n;
        b_zero(b, 0x600);
        static const float tv[4][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        static const unsigned te[6][2] = { { 0, 1 }, { 0, 2 }, { 0, 3 }, { 1, 2 }, { 1, 3 }, { 2, 3 } };
        for (int v = 0; v < 4; ++v)
            for (int k = 0; k < 3; ++k) { unsigned u; memcpy(&u, &tv[v][k], 4); for (int q = 0; q < 4; ++q) b->p[at + 0x80 * k + 4 * v + q] = (unsigned char)(u >> (24 - 8 * q)); }
        for (int e = 0; e < 6; ++e) { b_set_be16(b, at + 0x540 + 4 * e, te[e][0]); b_set_be16(b, at + 0x542 + 4 * e, te[e][1]); }
        b->p[at + 0x5C7] = 4; b->p[at + 0x5CB] = 6;
    }
    b_be32(b, 2); b_idstr(b, "models/test/boxmat"); b_idstr(b, "models/test/boxmat");
    b_be32(b, 2);
    for (int p = 0; p < 2; ++p)
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) b_bef(b, c == r ? 1.0f : (c == 3 && r == 0 ? 10.0f * (float)p : 0.0f));
    b_be32(b, 1);
    b_idstr(b, "models/test/boxmat"); b_be32(b, 0); b_be32(b, 2); b_be32(b, 6); b_be32(b, 6);
    for (int p = 0; p < 2; ++p) {
        unsigned char j[4] = { (unsigned char)p, (unsigned char)p, (unsigned char)p, (unsigned char)p };
        b_vert(b, 0, 0, 0, 0, 0, 0, 0, j); b_vert(b, 1, 0, 0, 1, 0, 0, 0, j); b_vert(b, 0, 1, 0, 0, 1, 0, 0, j);
    }
    for (int i = 0; i < 6; ++i) b_be16(b, (unsigned)i);
    b_be32(b, 2);
    for (int p = 0; p < 2; ++p) { b_idstr(b, "models/test/boxmat"); b_be32(b, 0); b_be32(b, 0); b_be32(b, (unsigned)p * 3); b_be32(b, (unsigned)p * 3 + 2); }
    b_u8(b, 0);
}

static void make_bcm(buf *b)
{
    b_put(b, "BCM8", 4); b_zero(b, 52);       /* header through byte 56 (nonstreamed = 0) */
    b_u8(b, 0);
    b_be32(b, 0);                              /* nodes */
    b_be32(b, 1);                              /* areas */
    b_be32(b, 176); b_be32(b, 0); b_zero(b, 24);
    size_t blob = b->n;
    b_zero(b, 176);
    unsigned cnt[9] = { 0, 0, 0, 0, 0, 3, 3, 0, 0 }, off[9] = { 0, 0, 0, 0, 0, 160, 112, 0, 0 };
    for (int t = 0; t < 9; ++t) {
        unsigned char *p = b->p + blob + 36 + t * 8;
        p[0] = (unsigned char)(cnt[t] >> 24); p[1] = (unsigned char)(cnt[t] >> 16); p[2] = (unsigned char)(cnt[t] >> 8); p[3] = (unsigned char)cnt[t];
        p[4] = (unsigned char)(off[t] >> 24); p[5] = (unsigned char)(off[t] >> 16); p[6] = (unsigned char)(off[t] >> 8); p[7] = (unsigned char)off[t];
    }
    float v[3][3] = { { 0, 0, 0 }, { 8, 0, 0 }, { 0, 8, 4 } };
    for (int i = 0; i < 3; ++i)
        for (int c = 0; c < 4; ++c) {
            float f = c < 3 ? v[i][c] : 0; unsigned u; memcpy(&u, &f, 4);
            unsigned char *p = b->p + blob + 112 + i * 16 + c * 4;
            p[0] = (unsigned char)(u >> 24); p[1] = (unsigned char)(u >> 16); p[2] = (unsigned char)(u >> 8); p[3] = (unsigned char)u;
        }
    unsigned e[3][2] = { { 0, 1 }, { 1, 2 }, { 2, 0 } };
    for (int i = 0; i < 3; ++i) { b_set_be16(b, blob + 160 + i * 4, e[i][0]); b_set_be16(b, blob + 160 + i * 4 + 2, e[i][1]); }
    b_put(b, "BCM8", 4);
}

/* Two joints: origin at the root, child 10 units up. */
static void make_skel(buf *b)
{
    buf d = { 0 };
    unsigned nj = 2, pj = 8, base = 64, inv = base + pj * 40, ptbl = inv + pj * 48, size = ptbl + 16;
    b_be16(&d, size); b_be16(&d, nj); b_be16(&d, 0); b_be16(&d, 0x1234); b_be16(&d, base); b_be16(&d, inv);
    b_be16(&d, ptbl); b_be16(&d, ptbl); b_be16(&d, ptbl);
    b_zero(&d, base - d.n);
    for (unsigned j = 0; j < pj; ++j) { b_bef(&d, 0); b_bef(&d, 0); b_bef(&d, 0); b_bef(&d, 1); }
    for (unsigned j = 0; j < pj; ++j) { b_bef(&d, 1); b_bef(&d, 1); b_bef(&d, 1); }
    for (unsigned j = 0; j < pj; ++j) { b_bef(&d, 0); b_bef(&d, 0); b_bef(&d, j == 1 ? 10.0f : 0.0f); }
    for (unsigned j = 0; j < pj; ++j) {
        float m[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, j == 1 ? -10.0f : 0.0f };
        for (int c = 0; c < 12; ++c) b_bef(&d, m[c]);
    }
    b_be16(&d, 0xFFFF); b_be16(&d, 0); b_zero(&d, 12);
    b_put(b, "\x0e\x02\x53\x4d", 4); b_be32(b, 7); b_be32(b, (unsigned)d.n); b_put(b, d.p, d.n);
    b_idstr(b, "origin"); b_idstr(b, "child");
    free(d.p);
}

static void make_md6mesh(buf *b)
{
    static const unsigned char j0[4] = { 0, 0, 0, 0 }, j1[4] = { 1, 1, 1, 1 }, j2[4] = { 1, 0, 0, 0 };
    b_put(b, "\x2b\x02\x4d\x4d", 4); b_be32(b, 1); b_be32(b, 2);
    b_idstr(b, "md6/test/assets/mesh/rig.md6skl");
    b_zero(b, 24); b_u8(b, 1); b_idstr(b, "");
    b_be16(b, 2); b_u8(b, 0); b_u8(b, 1);
    b_zero(b, 24); b_be32(b, 0); b_zero(b, 36);
    b_be32(b, 2);
    const char *names[2] = { "body", "gore_a" };
    for (int m = 0; m < 2; ++m) {
        b_idstr(b, names[m]); b_idstr(b, m ? "models/test/gore" : "genericvmtr"); b_u8(b, 0);
        b_be32(b, 1); b_be32(b, 3); b_be32(b, 1); b_zero(b, 24);
        b_vert(b, 0, 0, 0, 0, 0, 0, 0, j0);
        b_vert(b, 10, 0, 10, 1, 0, 0, 0, j1);
        b_vert(b, 0, 10, 10, 0, 1, 0, 127, j2);
        b_be16(b, 0); b_be16(b, 1); b_be16(b, 2);
        b_be32(b, 0); b_be32(b, 2); b_be32(b, 0); b_u8(b, 0); b_be32(b, 0);
    }
    b_be32(b, 2);
    b_idstr(b, "models/test/skinmat"); b_be32(b, 0); b_be32(b, 0); b_be32(b, 2);
    b_idstr(b, "models/test/gore"); b_be32(b, 1); b_be32(b, 0); b_be32(b, 2);
    b_put(b, "\x2b\x02\x4d\x4d", 4);
}

/* Three frames in one frame set: joint 0 holds a constant identity rotation; joint 1's translation is
 * (0,0,10) at frame 0 and keyed to (0,0,20) at frame 2. */
static void make_anim(buf *b)
{
    buf d = { 0 };
    b_zero(&d, 0x104);
    unsigned hdr[13] = { 0x104, 0, 3, 30, 1, 0xB8, 0xB8, 0xB0, 0xB6, 0xB6, 0xB6, 0, 0 };
    for (int i = 0; i < 13; ++i) b_set_be16(&d, 0x0C + i * 2, hdr[i]);
    b_set_be16(&d, 0x90, 1);
    unsigned maps[8] = { 0x14, 0x17, 0x17, 0x17, 0x17, 0x17, 0x18, 0x17 };   /* relative to 0x90 */
    for (int i = 0; i < 8; ++i) b_set_be16(&d, 0x94 + i * 2, maps[i]);
    d.p[0xA4] = 1; d.p[0xA5] = 1; d.p[0xA6] = 0;      /* constR: joint 0 */
    d.p[0xA7] = 0;                                     /* empty */
    d.p[0xA8] = 1; d.p[0xA9] = 1; d.p[0xAA] = 1;      /* animT: joint 1 */
    for (int i = 0; i < 3; ++i) b_set_be16(&d, 0xB0 + i * 2, 0x4000);
    b_set_be16(&d, 0xB8, 0x0C); b_set_be16(&d, 0xBA, 0);
    size_t base = 0xC0;
    unsigned fs[19] = { 0x28, 0x28, 0x28, 0x34, 0x34, 0x34, 0x34, 0x40, 0x40, 0x40, 0x40, 0x41, 0, 0, 0, 0, 0x44, 0, 3 };
    for (int i = 0; i < 19; ++i) b_set_be16(&d, base + i * 2, fs[i]);
    float first[3] = { 0, 0, 10 }, key[3] = { 0, 0, 20 };
    for (int i = 0; i < 3; ++i) {
        unsigned u; memcpy(&u, &first[i], 4);
        b_set_be16(&d, base + 0x28 + i * 4, u >> 16); b_set_be16(&d, base + 0x28 + i * 4 + 2, u & 0xFFFF);
        memcpy(&u, &key[i], 4);
        b_set_be16(&d, base + 0x34 + i * 4, u >> 16); b_set_be16(&d, base + 0x34 + i * 4 + 2, u & 0xFFFF);
    }
    d.p[base + 0x40] = 0x20;                           /* key bit at frame 2 */
    b_put(b, "\x26\x02\x41\x4d", 4); b_be32(b, 1); b_be32(b, 2);
    b_idstr(b, "md6/test/assets/mesh/rig.md6skl");
    b_zero(b, 24); b_be32(b, (unsigned)d.n); b_put(b, d.p, d.n);
    free(d.p);
}

/* An 8x8 BC1 image, all red. */
static void make_bimage(buf *b)
{
    b_zero(b, 0x2A);
    memcpy(b->p + 4, "\x07MIB", 4);
    b->p[0x20] = 10;
    b_be32(b, 0); b_be32(b, 0); b_be32(b, 8); b_be32(b, 8); b_be32(b, 32);
    for (int k = 0; k < 4; ++k) { b_u8(b, 0x00); b_u8(b, 0xF8); b_u8(b, 0x00); b_u8(b, 0xF8); b_zero(b, 4); }
}

static const char *MD6DEF =
    "{\n\tinit {\n\t\tmesh \"md6/test/assets/mesh/rig.md6mesh\"\n\t\toffset ( 0 0 0 )\n\t}\n"
    "\tmeshKits {\n\t\tGore 1 {\n\t\t\t\"gore_a\" = \"gore_b\"\n\t\t}\n\t}\n"
    "\taliases {\n\t\talias {\n\t\t\tname \"idle\"\n\t\t\tanim \"md6/test/motion/idle.md6anim\"\n\t\t}\n"
    "\t\talias {\n\t\t\tname \"gone\"\n\t\t\tanim \"md6/test/motion/gone.md6anim\"\n\t\t}\n"
    "\t\talias {\n\t\t\tname \"travel/walk\"\n\t\t\tanim \"md6/test/motion/walk.md6anim\"\n\t\t}\n"
    "\t\talias {\n\t\t\tname \"idle_again\" // the same clip twice\n\t\t\tanim \"md6/test/motion/idle.md6anim\"\n\t\t}\n\t}\n"
    "\tprops {\n\t\tprop \"_info\" {\n\t\t\ttag \"muzzle\" {\n\t\t\t\ttrans ( 1 2 3 )\n\t\t\t\trot ( 0 0 0.7071068 0.7071068 )\n"
    "\t\t\t\tparent \"child\"\n\t\t\t}\n\t\t}\n\t}\n}\n";
static const char *SKINS = "{\n\tred {\n\t\t\"models/test/skinmat\" \"models/test/red\"\n\t}\n"
                           "\tblue {\n\t\t\"a\" \"b\"\n\t\t\"c\" \"d\"\n\t}\n}\n";
#define REST_TREE "blendTrees {\n tree {\n modelIndex 0\n anims { alias { name \"md6/test/motion/idle.md6anim\" } }\n }\n }\n"
static const char *ANIMWEB =
    "{\n props { modelInfos {\n \"zion/test/rig.md6\" \"\"\n \"other/model.md6\" \"\"\n } }\n"
    "subWebs { subWeb \"base\" {\n node \"rest\" {\n" REST_TREE "}\n"
    "subWebs { subWeb \"head\" { node \"still\" {\n" REST_TREE "} } }\n"
    "node \"other\" { blendTrees { tree {\n modelIndex 1\n anims { alias { name \"md6/test/motion/idle.md6anim\" } }\n } } }\n"
    "} }\n}";
#undef REST_TREE
static const char *FIGURE = "{\nsettings {\n\tmodel \"zion/test/rig.md6\"\n\tskin \"\"\n}\n}\n";

static void write_fixtures(void)
{
    buf old = { 0 }, dm = { 0 }, v19 = { 0 }, mega = { 0 }, bcm_poly = { 0 }, blend = { 0 }, anim25 = { 0 };
    make_bmodel_v(&old, "models/test/boxmat", 2, 1, 0x1a);
    make_bmodel_v(&v19, "models/test/boxmat", 1, 1, 0x19);
    make_bmodel_mega_vcol(&mega);
    make_dmodel(&dm);
    make_bcm_poly(&bcm_poly);
    make_md6mesh_blend(&blend);
    make_anim_v25(&anim25);
    buf lwo = { 0 }, big = { 0 }, bcm = { 0 }, skl = { 0 }, mesh = { 0 }, anim = { 0 }, img = { 0 }, part = { 0 };
    make_bmodel(&lwo, "models/test/boxmat", 1, 1);
    make_bmodel(&big, "models/test/boxmat", 200, 6);   /* 480000 triangles: over the 400000 page budget */
    make_bcm(&bcm);
    make_skel(&skl);
    make_md6mesh(&mesh);
    make_anim(&anim);
    make_bimage(&img);
    b_put(&part, "\x01\x4c\x4d\x50", 4); b_be32(&part, 0); b_be32(&part, 4);
    for (int i = 0; i < 4; ++i) b_vert(&part, (float)(i & 1) * 16.0f, (float)(i >> 1) * 16.0f, 0, 0, 0, 0, 0, NULL);

    sh_imgpreview_shutdown();
    g_nrows = 0; g_res.n = 0;
    add_row("model", "models/test/box.lwo", lwo.p, lwo.n);
    add_row("model", "models/test/big.lwo", big.p, big.n);
    add_row("model", "models/test/broken.lwo", "\x1b\x4c\x4d\x42\0\0\0\1\0\0\0\5", 12);
    add_row("cm", "models/test/box.lwo", bcm.p, bcm.n);
    add_row("cm", "models/test/quad.bcm", bcm_poly.p, bcm_poly.n);
    add_row("cm", "models/test/empty.lwo", "", 0);
    add_row("staticParticleModel", "models/test/spray.lwo", part.p, part.n);
    add_row("model", "maps/test/_combo/old.bmodel", old.p, old.n);
    add_row("model", "maps/test/_combo/v19.bmodel", v19.p, v19.n);
    add_row("model", "maps/test/_combo/v19_occ.bmodel", "\x19\x4c\x4d\x42\0\0\0\0\0\0\0\0\0\0\0\0", 16);
    add_row("model", "maps/test/_combo/mega_room.bmodel", mega.p, mega.n);
    add_row("model", "maps/test/_combo/sky.bmodel", "\x1b\x4c\x4d\x42\0\0\0\0\0\0\0\0\0\0\0\0", 16);
    add_row("discreteAnimation", "models/test/crate.lwo", dm.p, dm.n);
    add_text("md6Def", "zion/test/rig_variant.md6", "{\n\tinit {\n\t\tinherit \"zion/test/rig.md6\"\n\t}\n}\n");
    add_text("md6Def", "zion/test/blend.md6", "{\n\tinit {\n\t\tmesh \"md6/test/assets/mesh/blend.md6mesh\"\n\t}\n}\n");
    add_row("md6Def", "zion/test/empty.md6", "", 0);
    add_row("skeleton", "md6/test/assets/mesh/rig.md6skl", skl.p, skl.n);
    add_row("baseModel", "md6/test/assets/mesh/rig.md6mesh", mesh.p, mesh.n);
    add_row("baseModel", "md6/test/assets/mesh/blend.md6mesh", blend.p, blend.n);
    add_row("anim", "md6/test/motion/idle.md6anim", anim.p, anim.n);
    add_row("anim", "md6/test/motion/walk.md6anim", anim.p, anim.n);
    add_row("anim", "md6/test/motion/legacy25.md6anim", anim25.p, anim25.n);
    add_row("anim", "md6/other/motion/run.md6anim", anim.p, anim.n);
    add_text("md6Def", "zion/test/rig.md6", MD6DEF);
    add_text("skins", "md6/test/assets/mesh/rig", SKINS);
    add_text("animWeb", "unrelated/fixture", ANIMWEB);
    add_text("animWeb", "unrelated/broken", "{\nprops { modelInfos { \"zion/test/rig.md6\" \"\" } }\nsubWebs {");
    add_text("md6Def", "other/noweb.md6", MD6DEF);
    add_text("md6Def", "other/partial.md6", MD6DEF);
    add_text("animWeb", "unrelated/partial", "{\nprops { modelInfos { \"other/partial.md6\" \"\" } }\nsubWebs {");
    add_text("articulatedFigure", "af/test", FIGURE);
    add_text("material", "models/test/boxmat", "{\n\tdiffusemap \"textures/test/box\"\n\tbumpmap \"textures/test/box_n\"\n}\n");
    add_text("material", "models/test/vtonly", "{\n\tusevirtualmapping 1\n\tbumpmap \"_default\"\n}\n");
    add_row("image", "textures/test/box", img.p, img.n);
    add_text("material", "models/test/mixedcase", "{\n DeCaLbUmPmAp \"fullScaleBias test/normal.tga\"\n}\n");
    add_text("material", "models/test/spec", "{\n decalspecularmap test/specular\n}\n");
    add_text("material", "decals/test/ordinary",
             "{\n/*\ndecaldiffusemap test/image\n*/\n// decalBumpMap test/normal\n"
             "nickname \"decalBumpMap\"\nscalar decalSpecularMap 1\ndecalBumpMap \"\"\n"
             "other {\n decalSpecularMap test/spec\n}\n}\n");
    add_row("decalatlas", "fullscalebias test/normal.tga", img.p, img.n);
    CHECK(write_file(L"snap_gameresources.resources", g_res.p, g_res.n));
    write_index(L"snap_gameresources.index", g_rows, g_nrows);
    g_nrows = 0; g_res.n = 0;
    add_text("material", "models/test/boxmat", "{\n decalDiffuseMap test/campaign_cloud\n}\n");
    CHECK(write_file(L"gameresources.resources", g_res.p, g_res.n));
    write_index(L"gameresources.index", g_rows, g_nrows);
    free(lwo.p); free(big.p); free(bcm.p); free(skl.p); free(mesh.p); free(anim.p); free(img.p); free(part.p); free(old.p); free(dm.p);
    free(v19.p); free(mega.p); free(bcm_poly.p); free(blend.p); free(anim25.p);
}

/* ---- slot and JSON helpers ---- */
static char *inspect(int kind, const char *name, const char *action, const char *args, int *ok)
{
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = SH_ASSETS_INSPECT; call.kind = kind; call.name = name; call.stage = "model"; call.action = action; call.args = args;
    *ok = sh_assets_slot(NULL, &call);
    return call.out;
}
static long long json_int(const char *json, const char *key)
{
    char pat[80];
    _snprintf_s(pat, sizeof pat, _TRUNCATE, "\"%s\":", key);
    const char *p = json ? strstr(json, pat) : NULL;
    return p ? _strtoi64(p + strlen(pat), NULL, 10) : -1;
}
static int json_has(const char *json, const char *text) { return json && strstr(json, text) != NULL; }

static int b64v(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}
/* Decodes the base64 string value of `key` (after `from` when given); returns the byte count. Caller frees. */
static size_t json_b64(const char *json, const char *key, unsigned char **out)
{
    char pat[80];
    _snprintf_s(pat, sizeof pat, _TRUNCATE, "\"%s\":\"", key);
    const char *p = json ? strstr(json, pat) : NULL;
    *out = NULL;
    if (!p) return 0;
    p += strlen(pat);
    if (strncmp(p, "data:image/png;base64,", 22) == 0) p += 22;
    const char *e = strchr(p, '"');
    size_t n = (size_t)(e - p), o = 0;
    *out = (unsigned char *)malloc(n / 4 * 3 + 3);
    for (size_t i = 0; i + 4 <= n; i += 4) {
        int a = b64v(p[i]), b = b64v(p[i + 1]), c = b64v(p[i + 2]), d = b64v(p[i + 3]);
        (*out)[o++] = (unsigned char)((a << 2) | (b >> 4));
        if (c >= 0) (*out)[o++] = (unsigned char)((b << 4) | (c >> 2));
        if (d >= 0) (*out)[o++] = (unsigned char)((c << 6) | d);
    }
    return o;
}
static uint32_t crc32_ieee(const unsigned char *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; }
    return ~c;
}
static float f_at(const unsigned char *p, size_t i) { float f; memcpy(&f, p + i * 4, 4); return f; }
static int close_to(float a, float b, float eps) { return fabsf(a - b) <= eps; }

/* ---- synthetic checks ---- */
static void check_static(void)
{
    int ok;
    char *out = inspect(SH_ASSET_MODEL, "models/test/box.lwo", "mesh", NULL, &ok);
    CHECK(ok);
    CHECK(json_has(out, "\"format\":\"lwo\""));
    CHECK(json_int(out, "vertexCount") == 4);
    CHECK(json_int(out, "triangleCount") == 2);
    CHECK(json_has(out, "\"clustered\":false"));
    CHECK(json_has(out, "\"collision\":\"models/test/box.lwo\""));
    CHECK(json_has(out, "\"material\":\"models/test/boxmat\""));
    CHECK(json_has(out, "{\"type\":\"material\",\"path\":\"models/test/boxmat\",\"label\":\"Material\"}"));
    CHECK(json_has(out, "{\"type\":\"clipmodel\",\"path\":\"models/test/box.lwo\""));
    unsigned char *pos = NULL, *uv = NULL;
    CHECK(json_b64(out, "positions", &pos) == 48);
    CHECK(pos && close_to(f_at(pos, 3), 1, 0) && close_to(f_at(pos, 4), 0, 0));   /* vertex 1 = (1,0,0) */
    CHECK(json_b64(out, "uvs", &uv) == 32);
    free(pos); free(uv);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "models/test/big.lwo", "mesh", NULL, &ok);
    CHECK(ok);
    CHECK(json_has(out, "\"clustered\":true"));
    CHECK(json_int(out, "sourceTriangles") == 480000);
    CHECK(json_int(out, "triangleCount") > 1000 && json_int(out, "triangleCount") <= 400000);
    {
        /* Verify vertex compaction never corrupted vertex coordinates (ascending d <= v invariant). */
        unsigned char *bpos = NULL, *bidx = NULL;
        size_t pbytes = json_b64(out, "positions", &bpos);
        size_t ibytes = json_b64(out, "indices", &bidx);
        long long nverts = json_int(out, "vertexCount");
        long long ntris = json_int(out, "triangleCount");
        CHECK(bpos && bidx && pbytes == (size_t)nverts * 12u && ibytes == (size_t)ntris * 12u);
        if (bpos && bidx) {
            int bad_edge = 0;
            for (long long t = 0; t < ntris && !bad_edge; ++t) {
                uint32_t ia, ib, ic;
                memcpy(&ia, bidx + t * 12 + 0, 4);
                memcpy(&ib, bidx + t * 12 + 4, 4);
                memcpy(&ic, bidx + t * 12 + 8, 4);
                if (ia >= (uint32_t)nverts || ib >= (uint32_t)nverts || ic >= (uint32_t)nverts) { bad_edge = 1; break; }
                float ax = f_at(bpos, ia * 3), ay = f_at(bpos, ia * 3 + 1), az = f_at(bpos, ia * 3 + 2);
                float bx = f_at(bpos, ib * 3), by = f_at(bpos, ib * 3 + 1), bz = f_at(bpos, ib * 3 + 2);
                float cx = f_at(bpos, ic * 3), cy = f_at(bpos, ic * 3 + 1), cz = f_at(bpos, ic * 3 + 2);
                /* Every cell in the 200x200 grid is 1x1; clustered triangles must stay local, never span the room. */
                if (fabsf(ax - bx) > 20.0f || fabsf(ay - by) > 20.0f || fabsf(az - bz) > 20.0f ||
                    fabsf(ax - cx) > 20.0f || fabsf(ay - cy) > 20.0f || fabsf(az - cz) > 20.0f) bad_edge = 1;
            }
            CHECK(!bad_edge);
        }
        free(bpos); free(bidx);
    }
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "models/test/broken.lwo", "mesh", NULL, &ok);
    CHECK(!ok && json_has(out, "layout the viewer cannot draw"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_BMODEL, "maps/test/_combo/old.bmodel", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"format\":\"bmodel\"") && json_int(out, "triangleCount") == 8);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_BMODEL, "maps/test/_combo/sky.bmodel", "mesh", NULL, &ok);
    CHECK(!ok && json_has(out, "occlusion or sky shell"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "models/test/crate.lwo", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"format\":\"dmodel\"") && json_int(out, "triangleCount") == 2);
    CHECK(json_int(out, "edgeCount") == 12 && json_int(out, "areas") == 2);
    {
        unsigned char *pos = NULL;
        size_t pn = json_b64(out, "positions", &pos);
        float x3 = 0, x4 = 0;
        if (pn >= 60) { memcpy(&x3, pos + 36, 4); memcpy(&x4, pos + 48, 4); }
        CHECK(pn >= 72 && close_to(x3, 10.0f, 0.001f) && close_to(x4, 11.0f, 0.001f));   /* piece 1 sits at its transform */
        free(pos);
    }
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_PARTMESH, "models/test/spray.lwo", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"format\":\"particle\"") && json_has(out, "\"points\":true"));
    CHECK(json_int(out, "vertexCount") == 4 && json_int(out, "triangleCount") == 0);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_CLIPMODEL, "models/test/box.lwo", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"format\":\"cm\""));
    CHECK(json_int(out, "edgeCount") == 3 && json_int(out, "areas") == 1);
    unsigned char *edges = NULL;
    CHECK(json_b64(out, "edges", &edges) == 24);
    CHECK(edges && edges[4] == 1 && edges[8] == 1 && edges[12] == 2);
    free(edges);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_CLIPMODEL, "models/test/empty.lwo", "mesh", NULL, &ok);
    CHECK(!ok && json_has(out, "empty"));
    sh_iface_text_free(out);

    /* BCM8 with table 3/4 polygon faces: triangleCount == 2 alongside wire edges. */
    out = inspect(SH_ASSET_CLIPMODEL, "models/test/quad.bcm", "mesh", NULL, &ok);
    CHECK(ok && json_int(out, "edgeCount") == 4 && json_int(out, "triangleCount") == 2);
    unsigned char *tris = NULL;
    CHECK(json_b64(out, "triangles", &tris) == 24);
    free(tris);
    sh_iface_text_free(out);

    /* .bmodel v0x19: both geometry and 0-surface occlusion shell. */
    out = inspect(SH_ASSET_BMODEL, "maps/test/_combo/v19.bmodel", "mesh", NULL, &ok);
    CHECK(ok && json_int(out, "triangleCount") == 2);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_BMODEL, "maps/test/_combo/v19_occ.bmodel", "mesh", NULL, &ok);
    CHECK(!ok && json_has(out, "occlusion or sky shell"));
    sh_iface_text_free(out);

    /* Mega .bmodel patch splitting (uses uv1 + VMTR patches[]) and non-default vertex colors. */
    out = inspect(SH_ASSET_BMODEL, "maps/test/_combo/mega_room.bmodel", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"material\":\"textures/test/wall_a\"") && json_has(out, "\"material\":\"textures/test/wall_b\"") &&
          !json_has(out, "mega.decl") && json_has(out, "\"hasVertexColors\":true"));
    unsigned char *uvs = NULL, *cols = NULL;
    CHECK(json_b64(out, "uvs", &uvs) == 6 * 8 && uvs && close_to(f_at(uvs, 0), 0.25f, 1e-4f) && close_to(f_at(uvs, 6), 0.75f, 1e-4f));
    CHECK(json_b64(out, "colors", &cols) == 6 * 4 && cols && cols[0] == 120 && cols[1] == 180 && cols[2] == 240 && cols[3] == 255);
    free(uvs); free(cols);
    sh_iface_text_free(out);

    /* dmodel breakable piece metadata & pieceIds. */
    out = inspect(SH_ASSET_MODEL, "models/test/crate.lwo", "mesh", NULL, &ok);
    CHECK(ok && json_int(out, "pieceCount") == 2 && json_has(out, "\"pieces\":[") && json_has(out, "\"pieceIds\":\""));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "models/test/none.lwo", "mesh", NULL, &ok);
    CHECK(!ok && json_has(out, "not in the game's files"));
    sh_iface_text_free(out);
}

static void check_md6(void)
{
    int ok;
    char *out = inspect(SH_ASSET_MODEL, "zion/test/rig.md6", "mesh", NULL, &ok);
    CHECK(ok);
    CHECK(json_has(out, "\"format\":\"md6\""));
    CHECK(json_has(out, "\"mesh\":\"md6/test/assets/mesh/rig.md6mesh\""));
    CHECK(json_has(out, "\"skeleton\":\"md6/test/assets/mesh/rig.md6skl\""));
    CHECK(json_has(out, "\"skins\":\"md6/test/assets/mesh/rig\""));
    CHECK(!json_has(out, "\"animWeb\"")); /* mesh preview does not scan the web catalog */
    CHECK(json_has(out, "\"skinned\":true"));
    CHECK(json_int(out, "vertexCount") == 3 && json_int(out, "hiddenSurfaces") == 1);
    CHECK(json_has(out, "\"name\":\"body\",\"material\":\"models/test/skinmat\""));
    CHECK(!json_has(out, "genericvmtr"));
    CHECK(json_has(out, "\"name\":\"gore_a\",\"material\":\"models/test/gore\",\"first\":3,\"count\":0,\"hidden\":true"));
    CHECK(json_int(out, "jointCount") == 2 && json_has(out, "\"joints\":[\"origin\",\"child\"]"));
    CHECK(json_has(out, "\"parents\":[-1,0]"));
    CHECK(json_has(out, "\"name\":\"muzzle\",\"parent\":\"child\",\"prop\":\"_info\",\"trans\":[1,2,3],\"rot\":[0,0,0.707107,0.707107]"));
    CHECK(json_int(out, "clipCount") == 3);
    CHECK(json_has(out, "\"variants\":[{\"name\":\"red\",\"index\":0,\"pairs\":[") && json_has(out, "{\"name\":\"blue\",\"index\":1,\"pairs\":["));   /* the skin remaps ride with the mesh */
    CHECK(json_has(out, "{\"type\":\"skeleton\",\"path\":\"md6/test/assets/mesh/rig.md6skl\""));
    CHECK(json_has(out, "{\"type\":\"skin\",\"path\":\"md6/test/assets/mesh/rig\""));

    unsigned char *j = NULL, *w = NULL, *bind = NULL;
    /* The mesh's per-vertex joints are base64; the rig's joint names are an array. */
    CHECK(json_b64(out, "joints", &j) == 24);
    CHECK(json_b64(out, "weights", &w) == 12);
    if (j && w) {
        CHECK(j[0] == 0 && j[8] == 1 && j[10] == 1 && j[16] == 1 && j[18] == 0);   /* u16 joints per vertex */
        CHECK(w[0] == 255 && w[4] == 255);
        CHECK(w[8] + w[9] + w[10] + w[11] == 255 && w[8] >= 127 && w[9] >= 127);
    }
    CHECK(json_b64(out, "bind", &bind) == 96);
    CHECK(bind && close_to(f_at(bind, 12 + 11), 10, 1e-5f));
    free(j); free(w); free(bind);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "zion/test/rig_variant.md6", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"mesh\":\"md6/test/assets/mesh/rig.md6mesh\"") && json_has(out, "\"rig\":"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODEL, "zion/test/empty.md6", "mesh", NULL, &ok);
    CHECK(!ok && json_has(out, "declaration is empty"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "zion/test/rig.md6", "anims", NULL, &ok);
    CHECK(ok);
    CHECK(json_has(out, "\"clips\":[{\"name\":\"idle\",\"anim\":\"md6/test/motion/idle.md6anim\",\"paths\":[\"/base/rest\",\"/base/head/still\"]}"));
    CHECK(json_has(out, "{\"name\":\"travel/walk\",\"anim\":\"md6/test/motion/walk.md6anim\"}"));
    CHECK(json_int(out, "clipCount") == 2 && json_int(out, "missingClips") == 1);
    CHECK(json_has(out, "\"variants\":[{\"name\":\"red\",\"index\":0}"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_ANIMATION, "unrelated/fixture", "anims", NULL, &ok);
    CHECK(ok && json_has(out, "\"paths\":[\"/base/rest\",\"/base/head/still\"]"));
    CHECK(!json_has(out, "/base/other"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODEL, "zion/test/rig_variant.md6", "anims", NULL, &ok);
    CHECK(ok && json_has(out, "\"paths\":[\"/base/rest\",\"/base/head/still\"]"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "other/noweb.md6", "anims", NULL, &ok);
    CHECK(ok && json_has(out, "\"name\":\"idle\",\"anim\":\"md6/test/motion/idle.md6anim\"}"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODEL, "other/partial.md6", "anims", NULL, &ok);
    CHECK(ok && json_has(out, "\"name\":\"idle\",\"anim\":\"md6/test/motion/idle.md6anim\"}"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_ANIMATION, "unrelated/broken", "anims", NULL, &ok);
    CHECK(!ok && json_has(out, "clip paths could not be read"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_SKIN, "md6/test/assets/mesh/rig", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"format\":\"skins\""));
    CHECK(json_has(out, "{\"name\":\"blue\",\"index\":1,\"pairs\":[[\"a\",\"b\"],[\"c\",\"d\"]]}"));
    CHECK(json_int(out, "vertexCount") == 6);   /* no md6Def: every surface shows */
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_SKELETON, "md6/test/assets/mesh/rig.md6skl", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"format\":\"skeleton\"") && json_int(out, "jointCount") == 2);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_SKELETON, "md6/test/assets/mesh/rig.md6skl", "anims", NULL, &ok);
    CHECK(ok && json_has(out, "{\"name\":\"motion/idle.md6anim\",\"anim\":\"md6/test/motion/idle.md6anim\"}"));
    CHECK(json_has(out, "md6/test/motion/walk.md6anim") && !json_has(out, "run.md6anim"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_SKELETON, "af/test", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"md6\":\"zion/test/rig.md6\"") && json_has(out, "{\"type\":\"model\",\"path\":\"zion/test/rig.md6\""));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_ANIMATION, "unrelated/fixture", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"md6\":\"zion/test/rig.md6\"") && json_has(out, "\"format\":\"md6\""));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_ANIMATION, "md6/test/motion/walk.md6anim", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"clip\":\"md6/test/motion/walk.md6anim\""));
    CHECK(json_has(out, "\"anim\":{\"frames\":3,\"fps\":30,\"frameSets\":1"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_ANIMATION, "md6/test/motion/walk.md6anim", "anims", NULL, &ok);
    CHECK(ok && json_has(out, "\"clips\":[{\"name\":\"md6/test/motion/walk.md6anim\",\"anim\":\"md6/test/motion/walk.md6anim\"},{\"name\":\"motion/idle.md6anim\""));
    sh_iface_text_free(out);

    /* md6mesh blend shapes. */
    out = inspect(SH_ASSET_MODEL, "zion/test/blend.md6", "mesh", NULL, &ok);
    CHECK(ok && json_int(out, "blendShapeCount") == 2 && json_has(out, "\"blendShapes\":[\"openShape\",\"wideShape\"]"));
    sh_iface_text_free(out);

    /* Legacy 25 02 41 4d anim with additive flag, root motion, and constU + animU user channels. */
    out = inspect(SH_ASSET_ANIMATION, "md6/test/motion/legacy25.md6anim", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"additive\":true") && json_int(out, "userChannels") == 2 &&
          json_int(out, "constUserChannels") == 1 && json_int(out, "animUserChannels") == 1 &&
          json_has(out, "\"hasMotion\":true"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODEL, "zion/test/rig.md6", "pose",
                  "{\"skeleton\":\"md6/test/assets/mesh/rig.md6skl\",\"anim\":\"md6/test/motion/legacy25.md6anim\"}", &ok);
    CHECK(ok && json_has(out, "\"additive\":true") && json_int(out, "userChannelCount") == 2);
    unsigned char *uc = NULL;
    CHECK(json_b64(out, "userChannelValues", &uc) == 3 * 2 * 4 && uc &&
          close_to(f_at(uc, 0), 0.75f, 1e-4f) && close_to(f_at(uc, 1), 1.0f, 1e-4f) &&
          close_to(f_at(uc, 3), 0.5f, 1e-4f) && close_to(f_at(uc, 5), 0.0f, 1e-4f));
    free(uc);
    sh_iface_text_free(out);
}

static void check_pose(void)
{
    int ok;
    unsigned char *w = NULL;
    char *out = inspect(SH_ASSET_MODEL, "zion/test/rig.md6", "pose",
                        "{\"skeleton\":\"md6/test/assets/mesh/rig.md6skl\",\"anim\":\"md6/test/motion/idle.md6anim\"}", &ok);
    CHECK(ok && json_int(out, "frames") == 3 && json_int(out, "count") == 3 && json_int(out, "fps") == 30);
    CHECK(json_b64(out, "world", &w) == 3 * 2 * 48);
    if (w) {
        CHECK(close_to(f_at(w, 12 + 11), 10, 1e-4f));       /* frame 0, joint 1 z */
        CHECK(close_to(f_at(w, 24 + 12 + 11), 15, 1e-4f));  /* frame 1: halfway to the key */
        CHECK(close_to(f_at(w, 48 + 12 + 11), 20, 1e-4f));
        CHECK(close_to(f_at(w, 0), 1, 1e-3f) && close_to(f_at(w, 1), 0, 1e-3f));   /* constant identity rotation */
    }
    free(w); w = NULL;
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "zion/test/rig.md6", "pose", "{\"anim\":\"md6/test/motion/idle.md6anim\",\"frame\":1}", &ok);
    CHECK(ok && json_int(out, "count") == 1 && json_int(out, "start") == 1);
    CHECK(json_b64(out, "world", &w) == 96 && w && close_to(f_at(w, 12 + 11), 15, 1e-4f));
    free(w); w = NULL;
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "zion/test/rig.md6", "pose", "{\"tpose\":true}", &ok);
    CHECK(ok && json_has(out, "\"tpose\":true") && json_b64(out, "world", &w) == 96 && w && close_to(f_at(w, 23), 10, 1e-5f));
    free(w);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "zion/test/rig.md6", "pose", "{\"anim\":\"md6/test/motion/gone.md6anim\"}", &ok);
    CHECK(!ok && json_has(out, "not in the game's files"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODEL, "zion/test/rig.md6", "pose", "{}", &ok);
    CHECK(!ok && json_has(out, "Choose a clip"));
    sh_iface_text_free(out);
}

static void check_material_dims(void)
{
    static const struct {
        int kind;
        const char *name, *args;
        int projectable, width, height;
    } cases[] = {
        { SH_ASSET_MATERIAL | SH_ASSET_FLAG_SNAPMAP, "models/test/boxmat", NULL, 0, 8, 8 },
        { SH_ASSET_MATERIAL | SH_ASSET_FLAG_CAMPAIGN, "models/test/boxmat", NULL, 1, 0, 0 },
        { SH_ASSET_MATERIAL, "models/test/mixedcase", NULL, 1, 8, 8 },
        { SH_ASSET_MATERIAL, "models/test/spec", "{\"atlasWidth\":64,\"atlasHeight\":128}", 1, 64, 128 },
        { SH_ASSET_MATERIAL, "decals/test/ordinary", NULL, 0, 0, 0 },
        { SH_ASSET_VTONLY, "atlas/only", "{\"atlasWidth\":32,\"atlasHeight\":16}", 0, 32, 16 }
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        int ok;
        char *out = inspect(cases[i].kind, cases[i].name, "material_dims", cases[i].args, &ok);
        CHECK(ok && json_has(out, cases[i].projectable ? "\"projectable\":true" : "\"projectable\":false"));
        CHECK(json_int(out, "width") == cases[i].width && json_int(out, "height") == cases[i].height);
        sh_iface_text_free(out);
    }
}

static void check_material_tex(void)
{
    int ok;
    char *out = inspect(SH_ASSET_MODEL, "models/test/box.lwo", "material_tex", "{\"material\":\"models/test/boxmat\",\"size\":16}", &ok);
    CHECK(ok && json_int(out, "width") == 8 && json_int(out, "height") == 8 && json_int(out, "srcWidth") == 8);
    CHECK(json_has(out, "\"image\":\"textures/test/box\"") && json_has(out, "\"uri\":\"data:image/png;base64,iVBORw0KGgo"));
    unsigned char *png = NULL;
    size_t n = json_b64(out, "uri", &png);
    CHECK(n > 57 + 8 * 33);
    if (png && n > 60) {
        /* IHDR crc, then the stored-deflate IDAT: zlib header, one final stored block, filter 0 rows. */
        CHECK(memcmp(png + 12, "IHDR", 4) == 0 && png[24] == 8 && png[25] == 6);
        uint32_t crc = crc32_ieee(png + 12, 17);
        CHECK(((uint32_t)png[29] << 24 | (uint32_t)png[30] << 16 | (uint32_t)png[31] << 8 | png[32]) == crc);
        CHECK(memcmp(png + 37, "IDAT", 4) == 0 && png[41] == 0x78 && png[43] == 1);
        const unsigned char *row0 = png + 41 + 2 + 5;
        CHECK(row0[0] == 0 && row0[1] == 255 && row0[2] == 0 && row0[3] == 0 && row0[4] == 255);
        CHECK(memcmp(png + n - 8, "IEND", 4) == 0);
    }
    free(png);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "models/test/box.lwo", "material_tex", "{\"material\":\"textures/test/box\"}", &ok);
    CHECK(ok && json_int(out, "width") == 8);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODEL, "models/test/box.lwo", "material_tex", "{\"material\":\"models/test/vtonly\"}", &ok);
    CHECK(!ok && json_has(out, "virtual texture"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODEL, "models/test/box.lwo", "material_tex", "{}", &ok);
    CHECK(!ok && json_has(out, "Choose a material"));
    sh_iface_text_free(out);
}

static int mock_pages_reader(const char *stem, int level, const uint32_t *px_py_pairs, unsigned count,
                             int plane, unsigned char *out_tiles, sh_pages_info *out_info)
{
    (void)plane;
    if (!stem || strcmp(stem, "maps/modules/palettes/mega_blessed/mega") != 0) return 0;
    if (out_info) { out_info->pages_wide = 2048u; out_info->num_levels = 12u; }
    if (!px_py_pairs || !count) return 1;
    if (level < 0 || level >= 12 || !out_tiles) return -1;
    for (unsigned i = 0; i < count; ++i) {
        unsigned char *dst = out_tiles + (size_t)i * 128u * 128u * 4u;
        memset(dst, 0x80, 128u * 128u * 4u);
    }
    return (int)count;
}

/* ---- installed archives (read-only) ---- */
static void check_installed(const char *doom)
{
    wchar_t probe[MAX_PATH];
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%hs", doom);
    _snwprintf_s(probe, MAX_PATH, _TRUNCATE, L"%ls\\base\\snap_gameresources.pindex", g_root);
    if (GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES) { printf("installed archives: skipped (no .pindex under %s)\n", doom); return; }
    sh_imgpreview_shutdown();
    int ok;
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);

    char *out = inspect(SH_ASSET_MATERIAL | SH_ASSET_FLAG_SNAPMAP, "decals/lettering/font_01_a", "material_dims", NULL, &ok);
    CHECK(ok && json_has(out, "\"projectable\":true") && json_int(out, "width") == 128 && json_int(out, "height") == 128);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MATERIAL | SH_ASSET_FLAG_CAMPAIGN, "decals/damage/chunk_1", "material_dims", NULL, &ok);
    CHECK(ok && json_has(out, "\"projectable\":true") && json_int(out, "width") == 1024 && json_int(out, "height") == 1024);
    sh_iface_text_free(out);
    for (int pass = 0; pass < 2; pass++) {
        const char *guide = "zion/characters/humans/male/base/bfg_tour_guide.md6";
        LARGE_INTEGER mesh_done;
        QueryPerformanceCounter(&t0);
        out = inspect(SH_ASSET_MODEL, guide, "mesh", NULL, &ok);
        CHECK(ok && json_int(out, "vertexCount") > 0);
        sh_iface_text_free(out);
        QueryPerformanceCounter(&mesh_done);
        out = inspect(SH_ASSET_MODEL, guide, "anims", NULL, &ok);
        QueryPerformanceCounter(&t1);
        CHECK(ok && json_has(out, "\"animWeb\":\"zion/characters/male/bfg_tour_guide\""));
        CHECK(json_has(out, "\"name\":\"tour_guide/demons\",\"anim\":\"md6/cineractive/maps/bfg_division/uac_spokesperson/demons/demons.md6anim\",\"paths\":[\"/announcements/demons\""));
        printf("installed tour_guide %s: mesh %.1f ms, clips %.1f ms\n", pass ? "warm" : "cold web index",
               (mesh_done.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart, (t1.QuadPart - mesh_done.QuadPart) * 1000.0 / f.QuadPart);
        sh_iface_text_free(out);
    }
    QueryPerformanceCounter(&t0);
    out = inspect(SH_ASSET_MODEL, "zion/characters/monsters/imp/base/imp.md6", "mesh", NULL, &ok);
    QueryPerformanceCounter(&t1);
    CHECK(ok);
    CHECK(json_has(out, "\"mesh\":\"md6/characters/monsters/imp/base/assets/mesh/imp.md6mesh\""));
    CHECK(json_int(out, "jointCount") == 79 && json_has(out, "\"skinned\":true"));
    CHECK(json_has(out, "\"name\":\"right_hand\",\"parent\":\"righthandindex1\""));
    CHECK(json_int(out, "hiddenSurfaces") >= 1 && json_int(out, "triangleCount") > 5000);
    CHECK(json_int(out, "clipCount") > 100);
    printf("installed imp md6Def: %lld triangles, %lld vertices, %lld hidden surfaces, %lld clips, %zu bytes JSON, %.0f ms\n",
           json_int(out, "triangleCount"), json_int(out, "vertexCount"), json_int(out, "hiddenSurfaces"), json_int(out, "clipCount"),
           out ? strlen(out) : 0, (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart);
    sh_iface_text_free(out);

    /* The 19 ranges of this merged surface must resolve to the door,
     * not the black placeholder in the mesh header. */
    out = inspect(SH_ASSET_ANIMATION, "interact/doors/airlock_large", "mesh", NULL, &ok);
    CHECK(ok && json_int(out, "vertexCount") == 3535);
    CHECK(json_has(out, "\"material\":\"models/mapobjects/uac/doors/airlock_door\""));
    CHECK(!json_has(out, "genericvmtr"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "zion/characters/monsters/imp/base/imp.md6", "anims", NULL, &ok);
    CHECK(ok && json_has(out, "md6/characters/monsters/imp/base/motion/combat/leapattack.md6anim"));
    printf("installed imp clips: %lld listed, %lld not installed\n", json_int(out, "clipCount"), json_int(out, "missingClips"));
    sh_iface_text_free(out);

    /* The decode matches the maintained Python reader (doomforge anim_frames, msb_stored contiguous):
     * leapattack frame 10, joint 37 (head) world translation (101.0409, 0.3993, 54.1754). */
    unsigned char *w = NULL;
    out = inspect(SH_ASSET_MODEL, "zion/characters/monsters/imp/base/imp.md6", "pose",
                  "{\"skeleton\":\"md6/characters/monsters/imp/base/assets/mesh/imp.md6skl\","
                  "\"anim\":\"md6/characters/monsters/imp/base/motion/combat/leapattack.md6anim\",\"start\":0,\"count\":42}", &ok);
    CHECK(ok && json_int(out, "frames") == 42 && json_int(out, "joints") == 79);
    if (json_b64(out, "world", &w) == (size_t)42 * 79 * 48) {
        size_t at = ((size_t)10 * 79 + 37) * 12;
        printf("installed leapattack frame 10 head: %.4f %.4f %.4f\n", f_at(w, at + 3), f_at(w, at + 7), f_at(w, at + 11));
        CHECK(close_to(f_at(w, at + 3), 101.0409f, 0.01f) && close_to(f_at(w, at + 7), 0.3993f, 0.01f) && close_to(f_at(w, at + 11), 54.1754f, 0.01f));
        at = ((size_t)41 * 79 + 2) * 12;
        CHECK(close_to(f_at(w, at + 3), 507.0077f, 0.01f) && close_to(f_at(w, at + 11), 45.7808f, 0.01f));
    } else CHECK(!"leapattack pose size");
    free(w);
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODEL, "models/effects/misc/light_shaft_turbine.lwo", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"collision\":\"models/effects/misc/light_shaft_turbine.lwo\""));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_CLIPMODEL, "models/effects/misc/light_shaft_turbine.lwo", "mesh", NULL, &ok);
    CHECK(ok && json_int(out, "edgeCount") > 0 && json_int(out, "triangleCount") > 0);
    sh_iface_text_free(out);

    /* SnapMap mega modules split into their real VMTR patch materials with uv1, while direct mega.decl
     * material_tex still decodes the sparse .pages atlas cleanly. */
    out = inspect(SH_ASSET_MODULE, "maps/modules/palettes/mega_blessed/whitecollar/wc_90_incline.bmodel", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "textures/whitecollar/wc_panel_3") && !json_has(out, "mega.decl"));
    printf("installed wc_90_incline VMTR split: %lld triangles, %lld vertices\n", json_int(out, "triangleCount"), json_int(out, "vertexCount"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODULE, "maps/modules/palettes/mega_blessed/ind_dlc/ind_big_blank_room_4x.bmodel", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "textures/industrial/") && !json_has(out, "mega.decl"));
    sh_iface_text_free(out);

    out = inspect(SH_ASSET_MODULE, "maps/modules/palettes/mega_blessed/ind_medium/a_ind_entry_large.bmodel", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"clustered\":false") && json_int(out, "triangleCount") > 200000);
    sh_iface_text_free(out);

    /* Whole-map _world.bmodel (> 64 MiB): mp_basin (80 MB), mp_cataclysm (177 MB), blood_keep (368 MB). */
    out = inspect(SH_ASSET_BMODEL, "maps/game/mp/mp_basin/mp_basin/_combo/_world.bmodel", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"clustered\":true") && json_int(out, "sourceTriangles") > 1000000 && json_int(out, "triangleCount") <= 400000);
    printf("installed mp_basin _world.bmodel: %lld -> %lld tris\n", json_int(out, "sourceTriangles"), json_int(out, "triangleCount"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_BMODEL, "maps/game/mp/mp_cataclysm/mp_cataclysm/_combo/_world.bmodel", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"clustered\":true") && json_int(out, "sourceTriangles") > 3000000 && json_int(out, "triangleCount") <= 400000);
    printf("installed mp_cataclysm _world.bmodel: %lld -> %lld tris\n", json_int(out, "sourceTriangles"), json_int(out, "triangleCount"));
    sh_iface_text_free(out);

    /* .bmodel v0x19 (e1m2_occlusion.bmodel), md6mesh blend shapes (cacodemon), and anim rootMotion/additive. */
    out = inspect(SH_ASSET_BMODEL, "maps/game/classic/e1m2/e1m2_occlusion.bmodel", "mesh", NULL, &ok);
    CHECK(!ok && json_has(out, "occlusion or sky shell"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODEL, "zion/characters/monsters/cacodemon/base/cacodemon.md6", "mesh", NULL, &ok);
    CHECK(ok && json_int(out, "blendShapeCount") == 1 && json_has(out, "\"blendShapes\":[\"openShape\"]"));
    printf("installed cacodemon blend shapes: %lld\n", json_int(out, "blendShapeCount"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_ANIMATION, "md6/characters/monsters/imp/base/motion/combat/leapattack.md6anim", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"hasMotion\":true"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_ANIMATION, "md6/characters/monsters/cacodemon/base/motion/combat/additive/eye_blink.md6anim", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"additive\":true"));
    sh_iface_text_free(out);

    /* Sparse .pages tile-atlas builder against the real ind_big_blank_room_4x.bmodel + mega.decl. */
    sh_asset_model_set_pages_reader(mock_pages_reader);
    out = inspect(SH_ASSET_MODULE, "maps/modules/palettes/mega_blessed/ind_dlc/ind_big_blank_room_4x.bmodel",
                  "material_tex", "{\"material\":\"maps/modules/palettes/mega_blessed/mega.decl\"}", &ok);
    sh_asset_model_set_pages_reader(NULL);
    CHECK(ok && json_has(out, "\"pages\":{") && json_int(out, "grid") == 256 && json_int(out, "level") == 3 &&
          json_int(out, "tile") == 64 && json_int(out, "border") == 2 && json_int(out, "core") == 60 &&
          json_has(out, "data:image/png;base64,"));
    printf("installed ind_big_blank_room_4x .pages atlas: %lldx%lld (L%lld, grid %lld, %zu bytes JSON)\n",
           json_int(out, "width"), json_int(out, "height"), json_int(out, "level"), json_int(out, "grid"),
           out ? strlen(out) : 0);
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODULE, "maps/modules/palettes/mega_blessed/classic/classic_90.bmodel", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"collision\":\"maps/modules/classic/classic_90/_combo/world.bcm\""));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_SKIN, "md6/objects/weapons/shotguns/shotgun/assets/mesh/shotgun", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"name\":\"custom\",\"index\":0,\"pairs\":[[\"models/weapons/shotgun/shotgun_base\""));
    sh_iface_text_free(out);
    /* SnapMap model materials are virtual-textured (no image row); particle materials keep their images. */
    out = inspect(SH_ASSET_MODEL, "zion/characters/monsters/imp/base/imp.md6", "material_tex", "{\"material\":\"models/monsters/imp/imp\"}", &ok);
    CHECK(!ok && json_has(out, "virtual texture"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODEL, "zion/characters/monsters/imp/base/imp.md6", "material_tex", "{\"material\":\"textures/effects/particles/gpu_debris\"}", &ok);
    CHECK(ok && json_int(out, "width") > 0 && json_has(out, "data:image/png;base64,iVBORw0KGgo"));
    printf("installed particle material: %s %lldx%lld\n", ok ? "decoded" : (out ? out : "(null)"), json_int(out, "width"), json_int(out, "height"));
    sh_iface_text_free(out);
    out = inspect(SH_ASSET_MODEL, "zion/objects/weapons/ai/hellified_marine_rifle.md6", "mesh", NULL, &ok);
    CHECK(ok && json_has(out, "\"emptyMesh\":true") && json_has(out, "\"name\":\"muzzle\""));
    sh_iface_text_free(out);

    /* Sweep every listed model, module, clip model, skeleton and a slice of clips: each either draws or says
     * why in a sentence; nothing faults. */
    static const struct { int kind; const char *label; unsigned cap; } sweep[] = {
        { SH_ASSET_MODEL, "models", 100000 }, { SH_ASSET_MODULE, "modules", 100000 }, { SH_ASSET_BMODEL, "bmodels", 100000 },
        { SH_ASSET_CLIPMODEL, "clip models", 600 }, { SH_ASSET_SKELETON, "skeletons", 100000 },
        { SH_ASSET_SKIN, "skins", 100000 }, { SH_ASSET_ANIMATION, "animations", 400 }, { SH_ASSET_PARTMESH, "particle meshes", 100000 } };
    for (int s = 0; s < (int)(sizeof sweep / sizeof sweep[0]); ++s) {
        char *list = sh_imgpreview_list(sweep[s].kind);
        unsigned total = 0, drawn = 0, refused = 0, faulted = 0, nreason = 0;
        struct { char text[160]; char first[160]; unsigned n; } reason[8];
        QueryPerformanceCounter(&t0);
        for (char *line = list; line && *line && total < sweep[s].cap;) {
            char *end = strchr(line, '\n');
            if (end) *end = 0;
            out = inspect(sweep[s].kind, line, "mesh", NULL, &ok);
            total++;
            if (ok) drawn++;
            else if (out && strstr(out, "failed while reading")) { faulted++; fprintf(stderr, "fault: %s\n", line); }
            else {
                refused++;
                unsigned r = 0;
                while (r < nreason && strncmp(reason[r].text, out ? out : "", sizeof reason[r].text - 1) != 0) ++r;
                if (r == nreason && nreason < 8) { strncpy_s(reason[r].text, sizeof reason[r].text, out ? out : "", _TRUNCATE); strncpy_s(reason[r].first, sizeof reason[r].first, line, _TRUNCATE); reason[r].n = 0; nreason++; }
                if (r < nreason) reason[r].n++;
            }
            sh_iface_text_free(out);
            if (!end) break;
            line = end + 1;
        }
        QueryPerformanceCounter(&t1);
        printf("installed sweep %s: %u drawn, %u refused, %u faulted of %u (%.1f s)\n", sweep[s].label, drawn, refused, faulted, total,
               (double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart);
        for (unsigned r = 0; r < nreason; ++r) printf("    %u x %s [%s]\n", reason[r].n, reason[r].text, reason[r].first);
        CHECK(faulted == 0);
        CHECK(drawn > 0);
        /* Every refusal is a sentence the stage chose, never the generic layout fallback for a whole kind. */
        for (unsigned r = 0; r < nreason; ++r) CHECK(!(strstr(reason[r].text, "layout the viewer cannot draw") && reason[r].n * 20u > total));
        sh_iface_text_free(list);
    }
    sh_imgpreview_shutdown();
}

int main(int argc, char **argv)
{
    wchar_t tmp[MAX_PATH], p[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%lsmodelstage-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(g_root, NULL);
    _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);
    CreateDirectoryW(p, NULL);

    write_fixtures();
    check_static();
    check_md6();
    check_pose();
    check_material_tex();
    check_material_dims();
    sh_imgpreview_shutdown();

    remove_file(L"snap_gameresources.resources");
    remove_file(L"snap_gameresources.index");
    remove_file(L"gameresources.resources");
    remove_file(L"gameresources.index");
    RemoveDirectoryW(p);
    RemoveDirectoryW(g_root);
    free(g_res.p);

    for (int i = 1; i < argc; ++i)
        if (strncmp(argv[i], "doom=", 5) == 0) check_installed(argv[i] + 5);
        else if (strcmp(argv[i], "nodoom") == 0) printf("installed archives: skipped (no -Doom)\n");

    if (failures) {
        fprintf(stderr, "asset_stage_model_test: %d failure(s)\n", failures);
        return 1;
    }
    puts("asset_stage_model_test: OK");
    return 0;
}
