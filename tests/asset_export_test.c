/* asset_export_test.c -- Asset Workbench export (asset_export.c) through the ext 41 assets slot: synthetic .lwo /
 * .bmodel / BCM8 / md6mesh / md6skl / md6Def / material / BC1 and BC4 image / light / decl records and synthetic
 * Wwise banks in temporary installs, exported as GLB, OBJ + MTL, PNG, channel PNGs, PCM16 WAV, .wem, raw and decl
 * files into a temporary folder and read back; folder batches keep the canonical tree and never write outside the
 * chosen folder. With doom=<game dir> the installed 13954591 archives are exported the same way (read-only: every
 * write goes under the temporary folder). */
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/backend/imgpreview.c"
#include "../src/backend/asset_inspect.h"
#include "../src/backend/asset_export.h"
#include "../src/backend/vt_channel.h"
#include "../src/backend/raw_deflate.h"

static int failures;
#define CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); failures++; } \
} while (0)

static wchar_t g_root[MAX_PATH];
static unsigned g_pub_w, g_pub_h, g_pub_px;
void backend_log(const char *msg) { (void)msg; }
const wchar_t *sh_host_dir(void) { return g_root; }
const char *sh_megapreview_name_at(int index) { (void)index; return NULL; }
int sh_preview_publish(unsigned long generation, const unsigned char *rgba, unsigned w, unsigned h)
{ (void)generation; g_pub_w = w; g_pub_h = h; g_pub_px = rgba ? rgba[0] | rgba[1] << 8 | rgba[2] << 16 : 0; return SH_PREVIEW_PUBLISHED; }

/* ===================================================================================== model fixtures (asset_stage_model_test.c) */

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
                /* Stock render meshes wind clockwise around their outward +Z normals. */
                b_be16(b, a); b_be16(b, c); b_be16(b, a + 1);
                b_be16(b, a + 1); b_be16(b, c); b_be16(b, c + 1);
            }
        b_zero(b, 32);
    }
    b_zero(b, 24);
}
static void make_bmodel(buf *b, const char *material, unsigned grid, unsigned surfaces) { make_bmodel_v(b, material, grid, surfaces, 0x1b); }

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

/* A well-formed BCM8 whose one area holds no vertices or edges (as two installed MP movers do). */
static void make_bcm_hollow(buf *b)
{
    b_put(b, "BCM8", 4); b_zero(b, 52);
    b_u8(b, 0);
    b_be32(b, 0);                              /* nodes */
    b_be32(b, 1);                              /* areas */
    b_be32(b, 128); b_be32(b, 0); b_zero(b, 24);
    size_t blob = b->n;
    b_zero(b, 128);
    unsigned char *p = b->p + blob + 36;       /* table 0: one 16-byte entry at +112; no vertices, no edges */
    p[3] = 1; p[7] = 112;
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
        b_idstr(b, names[m]); b_idstr(b, m ? "models/test/gore" : "models/test/skinmat"); b_u8(b, 0);
        b_be32(b, 1); b_be32(b, 3); b_be32(b, 1); b_zero(b, 24);
        b_vert(b, 0, 0, 0, 0, 0, 0, 0, j0);
        b_vert(b, 10, 0, 10, 1, 0, 0, 0, j1);
        b_vert(b, 0, 10, 10, 0, 1, 0, 127, j2);
        b_be16(b, 0); b_be16(b, 2); b_be16(b, 1);
        b_be32(b, 0); b_be32(b, 2); b_be32(b, 0); b_u8(b, 0); b_be32(b, 0);
    }
    b_be32(b, 2);
    for (int m = 0; m < 2; ++m) { b_idstr(b, names[m]); b_zero(b, 12); }
    b_put(b, "\x2b\x02\x4d\x4d", 4);
}


static const char *MD6DEF =
    "{\n\tinit {\n\t\tmesh \"md6/test/assets/mesh/rig.md6mesh\"\n\t\toffset ( 0 0 0 )\n\t}\n"
    "\tmeshKits {\n\t\tGore 1 {\n\t\t\t\"gore_a\" = \"gore_b\"\n\t\t}\n\t}\n"
    "\taliases {\n\t\talias {\n\t\t\tname \"idle\"\n\t\t\tanim \"md6/test/motion/idle.md6anim\"\n\t\t}\n"
    "\t\talias {\n\t\t\tname \"gone\"\n\t\t\tanim \"md6/test/motion/gone.md6anim\"\n\t\t}\n"
    "\t\talias {\n\t\t\tname \"idle_again\" // the same clip twice\n\t\t\tanim \"md6/test/motion/idle.md6anim\"\n\t\t}\n\t}\n"
    "\tprops {\n\t\tprop \"_info\" {\n\t\t\ttag \"muzzle\" {\n\t\t\t\ttrans ( 1 2 3 )\n\t\t\t\trot ( 0 0 0.7071068 0.7071068 )\n"
    "\t\t\t\tparent \"child\"\n\t\t\t}\n\t\t}\n\t}\n}\n";

/* ===================================================================================== Wwise fixtures (asset_stage_audio_test.c) */
/* ---- byte builder ---- */
typedef struct { unsigned char *p; size_t n, cap; } buf_t;
static void put(buf_t *b, const void *s, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->n + n) cap *= 2;
        b->p = (unsigned char *)realloc(b->p, cap);
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
}
static void wu8(buf_t *b, unsigned v) { unsigned char c = (unsigned char)v; put(b, &c, 1); }
static void wu16(buf_t *b, unsigned v) { wu8(b, v & 0xFF); wu8(b, (v >> 8) & 0xFF); }
static void wu32(buf_t *b, uint32_t v) { wu16(b, v & 0xFFFF); wu16(b, v >> 16); }
static void wbe32(buf_t *b, uint32_t v) { wu8(b, v >> 24); wu8(b, (v >> 16) & 0xFF); wu8(b, (v >> 8) & 0xFF); wu8(b, v & 0xFF); }
static void wf32(buf_t *b, float f) { uint32_t v; memcpy(&v, &f, 4); wu32(b, v); }
static void wbef32(buf_t *b, float f) { uint32_t v; memcpy(&v, &f, 4); wbe32(b, v); }
static void chunk(buf_t *b, const char *tag, const buf_t *body) { put(b, tag, 4); wu32(b, (uint32_t)body->n); put(b, body->p, body->n); }

static uint32_t fnv(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) { unsigned char c = (unsigned char)*s; if (c >= 'A' && c <= 'Z') c += 32; h = (h * 16777619u) ^ c; }
    return h;
}

/* ---- Wwise objects (v113) ---- */
typedef struct { int vol, pitch, loop; float v, p; uint32_t l; uint32_t att; uint32_t parent; } node_t;
static void node(buf_t *b, const node_t *n)
{
    int count = (n->vol ? 1 : 0) + (n->pitch ? 1 : 0) + (n->loop ? 1 : 0);
    wu8(b, 0); wu8(b, 0);                 /* initial FX: no override, no slots */
    wu8(b, 0);                           /* attachment override */
    wu32(b, 0x9B8E862Fu);                /* bus */
    wu32(b, n->parent);
    wu8(b, 0);                           /* priority bits */
    wu8(b, (unsigned)count);
    if (n->vol) wu8(b, 0);
    if (n->pitch) wu8(b, 2);
    if (n->loop) wu8(b, 58);
    if (n->vol) wf32(b, n->v);
    if (n->pitch) wf32(b, n->p);
    if (n->loop) wu32(b, n->l);
    wu8(b, 0);                           /* ranged properties */
    if (n->att) { wu8(b, 0x09); wu8(b, 0x01); wu32(b, n->att); } else wu8(b, 0x00);
    wu8(b, 0);                           /* aux */
    wu8(b, 0); wu8(b, 0); wu16(b, 0); wu8(b, 0); wu8(b, 0);   /* advanced */
    wu32(b, 0);                          /* state groups */
    wu16(b, 0);                          /* RTPCs */
}
static void obj(buf_t *hirc, unsigned *count, unsigned type, const buf_t *body)
{
    wu8(hirc, type); wu32(hirc, (uint32_t)body->n); put(hirc, body->p, body->n);
    (*count)++;
}
static void sound(buf_t *hirc, unsigned *count, uint32_t id, uint32_t plugin, unsigned stream, uint32_t wem, const node_t *n)
{
    buf_t b = {0};
    wu32(&b, id); wu32(&b, plugin); wu8(&b, stream); wu32(&b, wem); wu32(&b, 0); wu8(&b, 0);
    if ((plugin & 0x0F) == 2) wu32(&b, 0);
    node(&b, n);
    obj(hirc, count, 2, &b); free(b.p);
}
static void ranseq(buf_t *hirc, unsigned *count, uint32_t id, unsigned mode, const uint32_t *kids, unsigned nkids)
{
    buf_t b = {0};
    node_t n = {0};
    n.vol = 1; n.v = -6.0f; n.loop = 1; n.l = 0;
    wu32(&b, id); node(&b, &n);
    wu16(&b, 1); wu16(&b, 0); wu16(&b, 0); wu32(&b, 0); wu32(&b, 0); wu32(&b, 0); wu16(&b, 1);
    wu8(&b, 0); wu8(&b, 0); wu8(&b, mode); wu8(&b, 0);
    wu32(&b, nkids);
    for (unsigned i = 0; i < nkids; i++) wu32(&b, kids[i]);
    wu16(&b, 0);
    obj(hirc, count, 5, &b); free(b.p);
}
static void action(buf_t *hirc, unsigned *count, uint32_t id, unsigned type, uint32_t target)
{
    buf_t b = {0};
    wu32(&b, id); wu16(&b, type); wu32(&b, target); wu8(&b, 0); wu8(&b, 0); wu8(&b, 0); wu8(&b, 4); wu32(&b, 0x1234);
    obj(hirc, count, 3, &b); free(b.p);
}
static void event(buf_t *hirc, unsigned *count, const char *name, const uint32_t *actions, unsigned n)
{
    buf_t b = {0};
    wu32(&b, fnv(name)); wu32(&b, n);
    for (unsigned i = 0; i < n; i++) wu32(&b, actions[i]);
    obj(hirc, count, 4, &b); free(b.p);
}
static void attenuation(buf_t *hirc, unsigned *count, uint32_t id)
{
    buf_t b = {0};
    wu32(&b, id); wu8(&b, 0);
    wu8(&b, 0); for (int i = 0; i < 6; i++) wu8(&b, 0xFF);
    wu8(&b, 1);                                  /* one curve */
    wu8(&b, 2); wu16(&b, 3);
    wf32(&b, 0.0f);    wf32(&b, 0.0f);   wu32(&b, 4);
    wf32(&b, 100.0f);  wf32(&b, 0.0f);   wu32(&b, 4);
    wf32(&b, 1000.0f); wf32(&b, -96.0f); wu32(&b, 4);
    wu16(&b, 0);
    obj(hirc, count, 14, &b); free(b.p);
}

/* ---- media ---- */
/* Mono Wwise IMA, `blocks` blocks: predictor 1000 + 7 * block, step index 0, every nibble 1, so each block decodes
 * to start, start + 2, ..., start + 126 (delta ((2*1+1)*7)>>3 = 2, index stays 0). Stereo: right is -left. */
static void ima_wem(buf_t *w, int channels, uint32_t rate, unsigned blocks)
{
    buf_t d = {0}, f = {0};
    for (unsigned k = 0; k < blocks; k++)
        for (int c = 0; c < channels; c++) {
            int start = (int)(1000 + 7 * (k % 1000));
            if (c == 1) {
                /* right channel: predictor -start, nibble 9 (magnitude 1, negative) */
                wu16(&d, (unsigned)(uint16_t)(int16_t)(-start)); wu8(&d, 0); wu8(&d, 0);
                for (int i = 0; i < 32; i++) wu8(&d, 0x99);
            } else {
                wu16(&d, (unsigned)start); wu8(&d, 0); wu8(&d, 0);
                for (int i = 0; i < 32; i++) wu8(&d, 0x11);
            }
        }
    wu16(&f, 2); wu16(&f, (unsigned)channels); wu32(&f, rate); wu32(&f, rate * 36u * (unsigned)channels / 64u);
    wu16(&f, 36u * (unsigned)channels); wu16(&f, 4); wu16(&f, 6); wu16(&f, 0); wu32(&f, channels == 1 ? 4u : 3u);
    {
        buf_t body = {0};
        put(&body, "WAVE", 4);
        chunk(&body, "fmt ", &f);
        chunk(&body, "data", &d);
        put(w, "RIFF", 4); wu32(w, (uint32_t)body.n); put(w, body.p, body.n);
        free(body.p);
    }
    free(d.p); free(f.p);
}
static void pcm_wem(buf_t *w, unsigned frames)
{
    buf_t d = {0}, f = {0}, body = {0};
    for (unsigned i = 0; i < frames; i++) wu16(&d, (unsigned)(uint16_t)(int16_t)(i % 2 ? -16384 : 16384));
    wu16(&f, 1); wu16(&f, 1); wu32(&f, 24000); wu32(&f, 48000); wu16(&f, 2); wu16(&f, 16);
    put(&body, "WAVE", 4); chunk(&body, "fmt ", &f); chunk(&body, "data", &d);
    put(w, "RIFF", 4); wu32(w, (uint32_t)body.n); put(w, body.p, body.n);
    free(d.p); free(f.p); free(body.p);
}

static void bank(buf_t *out, const buf_t *hirc, unsigned count, const uint32_t *ids, const buf_t *media, unsigned nmedia)
{
    buf_t bk = {0}, didx = {0}, data = {0}, hc = {0};
    wu32(&bk, 113); wu32(&bk, 0xABCDEF01u); wu32(&bk, 0); wu32(&bk, 0x2C1); wu32(&bk, 0); wu32(&bk, 0); wu32(&bk, 0); wu32(&bk, 0);
    chunk(out, "BKHD", &bk);
    if (nmedia) {
        for (unsigned i = 0; i < nmedia; i++) {
            while (data.n % 16) wu8(&data, 0);
            wu32(&didx, ids[i]); wu32(&didx, (uint32_t)data.n); wu32(&didx, (uint32_t)media[i].n);
            put(&data, media[i].p, media[i].n);
        }
        chunk(out, "DIDX", &didx);
        chunk(out, "DATA", &data);
    }
    wu32(&hc, count); put(&hc, hirc->p, hirc->n);
    chunk(out, "HIRC", &hc);
    free(bk.p); free(didx.p); free(data.p); free(hc.p);
}

static void package(buf_t *out, const uint32_t *ids, const buf_t *media, unsigned n)
{
    const uint32_t block = 16;
    buf_t lang = {0}, banks = {0}, streams = {0}, ext = {0}, data = {0};
    size_t header;
    wu32(&lang, 0); wu32(&banks, 0); wu32(&ext, 0);
    header = 28 + 4 + 4 + (4 + 20u * n) + 4;
    while (header % block) header++;
    wu32(&streams, n);
    for (unsigned i = 0; i < n; i++) {
        while ((header + data.n) % block) wu8(&data, 0);
        wu32(&streams, ids[i]); wu32(&streams, block); wu32(&streams, (uint32_t)media[i].n);
        wu32(&streams, (uint32_t)((header + data.n) / block)); wu32(&streams, 0);
        put(&data, media[i].p, media[i].n);
    }
    put(out, "AKPK", 4);
    wu32(out, (uint32_t)(20 + lang.n + banks.n + streams.n + ext.n));
    wu32(out, 1); wu32(out, (uint32_t)lang.n); wu32(out, (uint32_t)banks.n); wu32(out, (uint32_t)streams.n); wu32(out, (uint32_t)ext.n);
    put(out, lang.p, lang.n); put(out, banks.p, banks.n); put(out, streams.p, streams.n); put(out, ext.p, ext.n);
    while (out->n < header) wu8(out, 0);
    put(out, data.p, data.n);
    free(lang.p); free(banks.p); free(streams.p); free(ext.p); free(data.p);
}

static void lestr(buf_t *b, const char *s) { wu32(b, (uint32_t)strlen(s)); put(b, s, strlen(s)); }
static void catalog(buf_t *b)
{
    wbe32(b, 1);
    wbe32(b, fnv("play_test_sound"));
    lestr(b, "Play_Test_Sound"); lestr(b, "test/group/"); lestr(b, "World_SFX"); lestr(b, "att_test");
    wu8(b, 1); wu8(b, 1); wu8(b, 0); wu8(b, 0); wu8(b, 1);
    wbef32(b, 1.5f); wbef32(b, 2.0f); wbef32(b, 1000.0f);
    wbe32(b, 50); wbe32(b, 3);
    wbe32(b, 0); wbe32(b, 0); wbe32(b, 0);   /* bus, state and switch tables */
}

/* ---- fixture files ---- */
static void path_in(wchar_t *out, size_t cap, const wchar_t *leaf)
{
    _snwprintf_s(out, cap, _TRUNCATE, L"%ls\\base\\sound\\soundbanks\\pc%ls%ls", g_root, leaf[0] ? L"\\" : L"", leaf);
}
static int write_leaf(const wchar_t *leaf, const buf_t *b)
{
    wchar_t p[MAX_PATH];
    DWORD put_n = 0;
    HANDLE h;
    path_in(p, MAX_PATH, leaf);
    h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    WriteFile(h, b->p, (DWORD)b->n, &put_n, NULL);
    CloseHandle(h);
    return put_n == (DWORD)b->n;
}

#define S_RAN   0x1000u
#define S_ONE   0x1001u
#define S_TWO   0x1002u
#define S_SIL   0x1003u
#define S_LONG  0x1004u
#define S_SLOW  0x1005u
#define S_VO    0x1006u
#define ATT_ID  0x2000u
#define W_ONE   0x3001u
#define W_TWO   0x3002u
#define W_LONG  0x3004u
#define W_SLOW  0x3005u
#define W_VO    0x3006u

static void make_install(void)
{
    wchar_t p[MAX_PATH];
    buf_t hirc = {0}, out = {0}, media[1] = {{0}}, pk[3] = {{0}}, cat = {0}, vo = {0}, vohirc = {0}, vomedia[1] = {{0}};
    unsigned count = 0, vocount = 0;
    uint32_t kids[2] = { S_ONE, S_TWO }, a;
    node_t n1 = {0}, n2 = {0}, plain = {0};
    const wchar_t *dirs[] = { L"\\base", L"\\base\\sound", L"\\base\\sound\\soundbanks", L"\\base\\sound\\soundbanks\\pc",
                              L"\\base\\sound\\soundbanks\\pc\\English(US)" };
    for (int i = 0; i < 5; i++) { _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls%ls", g_root, dirs[i]); CreateDirectoryW(p, NULL); }

    n1.vol = 1; n1.v = -3.0f; n1.pitch = 1; n1.p = 100.0f; n1.att = ATT_ID; n1.parent = S_RAN;
    n2.parent = S_RAN;
    attenuation(&hirc, &count, ATT_ID);
    sound(&hirc, &count, S_ONE, 0x00020001u, 0, W_ONE, &n1);
    sound(&hirc, &count, S_TWO, 0x00020001u, 2, W_TWO, &n2);
    ranseq(&hirc, &count, S_RAN, 0, kids, 2);
    sound(&hirc, &count, S_SIL, 0x00650002u, 0, 0, &plain);
    sound(&hirc, &count, S_LONG, 0x00020001u, 2, W_LONG, &plain);
    sound(&hirc, &count, S_SLOW, 0x00020001u, 2, W_SLOW, &plain);
    action(&hirc, &count, 0x4001, 0x0403, S_RAN);  a = 0x4001; event(&hirc, &count, "play_test_sound", &a, 1);
    action(&hirc, &count, 0x4002, 0x0403, S_ONE);  a = 0x4002; event(&hirc, &count, "play_single", &a, 1);
    action(&hirc, &count, 0x4003, 0x0403, S_SIL);  a = 0x4003; event(&hirc, &count, "play_silent", &a, 1);
    action(&hirc, &count, 0x4004, 0x0403, S_LONG); a = 0x4004; event(&hirc, &count, "play_long", &a, 1);
    action(&hirc, &count, 0x4005, 0x0403, S_SLOW); a = 0x4005; event(&hirc, &count, "play_slow", &a, 1);
    action(&hirc, &count, 0x4006, 0x0103, S_ONE);  a = 0x4006; event(&hirc, &count, "stop_single", &a, 1);
    action(&hirc, &count, 0x4007, 0x0403, S_ONE);  a = 0x4007; event(&hirc, &count, "pause_all", &a, 1);
    ima_wem(&media[0], 1, 48000, 2);
    {
        uint32_t ids[1] = { W_ONE };
        bank(&out, &hirc, count, ids, media, 1);
    }
    CHECK(write_leaf(L"test.bnk", &out));

    ima_wem(&pk[0], 2, 44100, 3);
    ima_wem(&pk[1], 1, 48000, 40000);    /* 2,560,000 frames: mono 16-bit needs 5 MB, so the WAV halves the rate */
    ima_wem(&pk[2], 1, 8000, 40000);     /* 320 s at 8 kHz: no lower rate is allowed, so the WAV holds the start */
    {
        uint32_t ids[3] = { W_TWO, W_LONG, W_SLOW };
        buf_t pack = {0};
        package(&pack, ids, pk, 3);
        CHECK(write_leaf(L"streamed.pck", &pack));
        free(pack.p);
    }

    plain.vol = 1; plain.v = 2.0f;
    sound(&vohirc, &vocount, S_VO, 0x00010001u, 0, W_VO, &plain);
    action(&vohirc, &vocount, 0x4010, 0x0403, S_VO); a = 0x4010; event(&vohirc, &vocount, "play_vo_line", &a, 1);
    pcm_wem(&vomedia[0], 2400);
    {
        uint32_t ids[1] = { W_VO };
        bank(&vo, &vohirc, vocount, ids, vomedia, 1);
    }
    CHECK(write_leaf(L"English(US)\\vo.bnk", &vo));

    catalog(&cat);
    CHECK(write_leaf(L"soundbanksinfo.events", &cat));
    free(hirc.p); free(out.p); free(media[0].p); free(pk[0].p); free(pk[1].p); free(pk[2].p); free(cat.p);
    free(vo.p); free(vohirc.p); free(vomedia[0].p);
}
static void remove_install(void)
{
    const wchar_t *leaves[] = { L"test.bnk", L"streamed.pck", L"English(US)\\vo.bnk", L"soundbanksinfo.events" };
    const wchar_t *dirs[] = { L"\\base\\sound\\soundbanks\\pc\\English(US)", L"\\base\\sound\\soundbanks\\pc",
                              L"\\base\\sound\\soundbanks", L"\\base\\sound", L"\\base", L"" };
    wchar_t p[MAX_PATH];
    for (int i = 0; i < 4; i++) { path_in(p, MAX_PATH, leaves[i]); DeleteFileW(p); }
    for (int i = 0; i < 6; i++) { _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls%ls", g_root, dirs[i]); RemoveDirectoryW(p); }
}


/* ===================================================================================== export fixtures */

/* A one-mip .bimage with a constant compressed block. */
static void make_bim(buf *b, unsigned fmt, unsigned w, unsigned h, const unsigned char *block)
{
    unsigned blocks = ((w + 3) / 4) * ((h + 3) / 4);
    unsigned bytes = fmt == 10 || fmt == 24 ? 8 : 16;
    b_zero(b, 0x2A);
    memcpy(b->p + 4, "\x07MIB", 4);
    b->p[0x20] = (unsigned char)fmt;
    b_be32(b, 0); b_be32(b, 0); b_be32(b, w); b_be32(b, h); b_be32(b, blocks * bytes);
    for (unsigned k = 0; k < blocks; ++k) b_put(b, block, bytes);
}

static void make_bmodel_vcol(buf *b, const char *material)
{
    b_put(b, "\x1b\x4c\x4d\x42", 4); b_be32(b, 0); b_be32(b, 1);
    b_idstr(b, material); b_be32(b, 0); b_zero(b, 12);
    b_be32(b, 3); b_be32(b, 3); b_zero(b, 44);
    float uv[3][2] = { { 0.1f, 0.1f }, { 0.9f, 0.1f }, { 0.1f, 0.9f } };
    float pos[3][3] = { { 0, 0, 0 }, { 10, 0, 0 }, { 0, 10, 0 } };
    /* World and static vertex bytes, with cooked clockwise winding. */
    static const unsigned char color[3][4] = { { 0, 0, 0, 15 }, { 255, 255, 255, 0 }, { 199, 199, 199, 255 } };
    for (int i = 0; i < 3; ++i)
        b_vert(b, pos[i][0], pos[i][1], pos[i][2], uv[i][0], uv[i][1], 0, 0, color[i]);
    b_be16(b, 0); b_be16(b, 2); b_be16(b, 1);
    b_zero(b, 32); b_zero(b, 24);
}

static void make_bcm_poly(buf *b)
{
    b_put(b, "BCM8", 4); b_zero(b, 52); b_u8(b, 0);
    b_be32(b, 0); b_be32(b, 1);
    b_be32(b, 224); b_be32(b, 0); b_zero(b, 24);
    size_t blob = b->n;
    b_zero(b, 224);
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
    unsigned refs[4] = { 0, 1, 0x8002u, 3 };
    for (int i = 0; i < 4; ++i) b_set_be16(b, blob + 208 + i * 2, refs[i]);
    b_put(b, "BCM8", 4);
}

static void make_dmodel_x(buf *b)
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

static void make_md6mesh_blend_x(buf *b)
{
    static const unsigned char j0[4] = { 0, 0, 0, 0 };
    b_put(b, "\x2b\x02\x4d\x4d", 4); b_be32(b, 1); b_be32(b, 2);
    b_idstr(b, "md6/test/assets/mesh/rig.md6skl");
    b_zero(b, 24); b_u8(b, 1); b_idstr(b, "");
    b_be16(b, 2); b_u8(b, 0); b_u8(b, 1);
    b_zero(b, 24);
    b_be32(b, 1); b_idstr(b, "openShape");
    b_bef(b, 0.0f); b_bef(b, 0.0f); b_bef(b, 0.0f);
    b_bef(b, 10.0f); b_bef(b, 10.0f); b_bef(b, 10.0f);
    b_bef(b, 0.1f); b_bef(b, 0.1f); b_bef(b, 0.1f);
    b_be32(b, 1);
    b_idstr(b, "head"); b_idstr(b, "models/test/skinmat"); b_u8(b, 0);
    b_be32(b, 1); b_be32(b, 3); b_be32(b, 1); b_zero(b, 24);
    b_vert(b, 0, 0, 0, 0, 0, 0, 0, j0);
    b_vert(b, 2, 0, 0, 1, 0, 0, 0, j0);
    b_vert(b, 0, 2, 0, 0, 1, 0, 0, j0);
    b_be16(b, 0); b_be16(b, 1); b_be16(b, 2);
    b_be32(b, 0); b_be32(b, 2); b_be32(b, 0); b_u8(b, 0);   /* jointOffset, jointCount, checksum, morph=0 */
    b_be32(b, 1);
    for (int v = 0; v < 3; ++v) { unsigned char rec[8] = { 10, 0, 0, 0, 128, 128, 128, 128 }; b_put(b, rec, 8); }
    b_be32(b, 1); b_idstr(b, "head"); b_zero(b, 12);
    b_put(b, "\x2b\x02\x4d\x4d", 4);
}

static void make_anim_x(buf *b)
{
    buf d = { 0 };
    b_zero(&d, 0x104);
    unsigned hdr[13] = { 0x104, 0, 3, 30, 1, 0xB8, 0xB8, 0xB0, 0xB6, 0xB6, 0xB6, 0, 0 };
    for (int i = 0; i < 13; ++i) b_set_be16(&d, 0x0C + i * 2, hdr[i]);
    b_set_be16(&d, 0x90, 1);
    unsigned maps[8] = { 0x14, 0x17, 0x17, 0x17, 0x17, 0x17, 0x18, 0x17 };
    for (int i = 0; i < 8; ++i) b_set_be16(&d, 0x94 + i * 2, maps[i]);
    d.p[0xA4] = 1; d.p[0xA5] = 1; d.p[0xA6] = 0;
    d.p[0xA7] = 0;
    d.p[0xA8] = 1; d.p[0xA9] = 1; d.p[0xAA] = 1;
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
    d.p[base + 0x40] = 0x20;
    b_put(b, "\x26\x02\x41\x4d", 4); b_be32(b, 1); b_be32(b, 2);
    b_idstr(b, "md6/test/assets/mesh/rig.md6skl");
    b_zero(b, 24); b_be32(b, (unsigned)d.n); b_put(b, d.p, d.n);
    free(d.p);
}

static int pages_light_only, page_batches;

static int mock_pages_reader_x(const char *stem, int level, const uint32_t *px_py_pairs, unsigned count,
                               int plane, unsigned char *out_tiles, sh_pages_info *out_info)
{
    if (!stem || strcmp(stem, "maps/test/mega") != 0) return 0;
    if (out_info) { out_info->pages_wide = 2u; out_info->num_levels = 2u; }
    if (!px_py_pairs || !count) return 1;
    if (level < 0 || level >= 2 || !out_tiles || plane != SH_PAGES_SURFACE) return -1;
    ++page_batches;
    out_info->has_pbr = !pages_light_only;
    for (unsigned i = 0; i < count; ++i) {
        sh_pages_tile *tile = (sh_pages_tile *)out_tiles + i;
        unsigned char x = (unsigned char)(60 + px_py_pairs[i * 2u] * 80);
        unsigned char y = (unsigned char)(60 + px_py_pairs[i * 2u + 1u] * 80);
        for (unsigned p = 0; p < 128u * 128u * 4u; p += 4) {
            unsigned char *d = tile->plane[0] + p;
            d[0] = x; d[1] = y; d[2] = 200; d[3] = x;
            d = tile->plane[1] + p;
            d[0] = d[1] = d[2] = x == 60 ? 56 : 230; d[3] = y;
            tile->plane[2][p + 3] = y == 60 ? 128 : 255;
        }
    }
    return (int)count;
}

static buf g_lwo, g_mesh, g_skl;
static const char *LATIN = "{\n\tname \"caf\xE9\"\n}\n";
static const char *LIGHT = "{\nlightprojectmap\t\"borderClamp uncompressed lights/test_bc4\"\n}\n";
static const char *BOXMAT = "{\n\tdiffusemap \"textures/test/box\"\n\tbumpmap \"textures/test/box_n\"\n\tspecularmap \"textures/test/box_s\"\n\tpowermap \"lights/test_bc4\"\n}\n";

static void write_model_fixtures(void)
{
    static const unsigned char RED[8] = { 0x00, 0xF8, 0x00, 0xF8, 0, 0, 0, 0 };
    static const unsigned char BC5[16] = { 160, 0, 0, 0, 0, 0, 0, 0, 192 };
    static const unsigned char BC7[16] = { 0x40, 0x28, 0x14, 0x0C, 0xA6, 0xD3, 0xFF, 0x7F };
    static const unsigned char BC3[16] = { 160, 0, 0, 0, 0, 0, 0, 0, 0xE0, 0x05, 0xE0, 0x05 };
    static const unsigned char SPEC[8] = { 58 };
    static const unsigned char GREY[8] = { 200, 10, 0, 0, 0, 0, 0, 0 };
    buf bm = { 0 }, bcm = { 0 }, hollow = { 0 }, img = { 0 }, imgn = { 0 }, bc4 = { 0 };
    buf vcol = { 0 }, pgm = { 0 }, bcm_poly = { 0 }, dm = { 0 }, blend = { 0 }, anim = { 0 };
    make_bmodel(&g_lwo, "models/test/boxmat", 1, 1);
    make_bmodel(&bm, "models/test/boxmat", 1, 2);
    make_bmodel_vcol(&vcol, "models/test/boxmat");
    make_bmodel_vcol(&pgm, "maps/test/mega.decl");
    make_bcm(&bcm);
    make_bcm_poly(&bcm_poly);
    make_bcm_hollow(&hollow);
    make_dmodel_x(&dm);
    make_skel(&g_skl);
    make_md6mesh(&g_mesh);
    make_md6mesh_blend_x(&blend);
    make_anim_x(&anim);
    make_bim(&img, 10, 8, 8, RED);
    make_bim(&imgn, 25, 8, 8, BC5);
    make_bim(&bc4, 24, 8, 8, GREY);

    sh_imgpreview_shutdown();
    g_nrows = 0; g_res.n = 0;
    add_row("model", "models/test/box.lwo", g_lwo.p, g_lwo.n);
    add_row("model", "models/extra/vcol.lwo", vcol.p, vcol.n);
    add_row("model", "maps/test/_combo/_world.bmodel", pgm.p, pgm.n);
    add_row("discreteAnimation", "models/extra/crate.lwo", dm.p, dm.n);
    add_text("md6Def", "models/test/box.md6", "{\n\tinit {\n\t\tmesh \"md6/test/assets/mesh/rig.md6mesh\"\n\t}\n}\n");
    add_text("md6Def", "zion/test/blend.md6", "{\n\tinit {\n\t\tmesh \"md6/test/assets/mesh/blend.md6mesh\"\n\t}\n}\n");
    add_row("model", "models/test/empty.lwo", "", 0);
    add_row("model", "maps/test/_combo/floor.bmodel", bm.p, bm.n);
    add_row("cm", "models/test/box.lwo", bcm.p, bcm.n);
    add_row("cm", "models/test/quad.bcm", bcm_poly.p, bcm_poly.n);
    add_row("cm", "maps/test/hollow_mover.bcm", hollow.p, hollow.n);
    add_row("skeleton", "md6/test/assets/mesh/rig.md6skl", g_skl.p, g_skl.n);
    add_row("baseModel", "md6/test/assets/mesh/rig.md6mesh", g_mesh.p, g_mesh.n);
    add_row("baseModel", "md6/test/assets/mesh/blend.md6mesh", blend.p, blend.n);
    add_row("anim", "md6/test/motion/idle.md6anim", anim.p, anim.n);
    add_text("md6Def", "zion/test/rig.md6", MD6DEF);
    add_text("material", "models/test/boxmat", BOXMAT);
    add_text("material", "maps/test/mega.decl", "{\n\tlandPageFile \"maps/test/mega.pages\"\n}\n");
    add_text("material", "models/test/skinmat", "{\n\tdiffusemap \"textures/test/box\"\n}\n");
    add_text("material", "models/test/vtonly", "{\n\tusevirtualmapping 1\n}\n");
    add_row("image", "textures/test/box", img.p, img.n);
    add_row("image", "textures/test/box_n", imgn.p, imgn.n);
    buf spec = {0};
    make_bim(&spec, 24, 4, 4, SPEC);
    add_row("image", "textures/test/box_s", spec.p, spec.n);
    free(spec.p);
    for (int j = 0; j < 2; ++j) {
        buf mesh = {0}, image = {0};
        const char *mat = j ? "pbr/bc7" : "pbr/bc3";
        make_bmodel(&mesh, mat, 1, 1);
        make_bim(&image, j ? 23 : 11, 4, 4, j ? BC7 : BC3);
        add_row("model", j ? "pbr/bc7.lwo" : "pbr/bc3.lwo", mesh.p, mesh.n);
        add_row("image", mat, image.p, image.n);
        add_text("material", mat, j ? "{\nsparebumpmap \"pbr/bc7\"\n}\n" : "{\nbumpmap \"pbr/bc3\"\n}\n");
        free(mesh.p); free(image.p);
    }
    /* A spare bump sampler can point at a flat RGB565 normal with opaque
     * alpha. Reading A as X here would fabricate a tangent to the surface. */
    static const unsigned char FLAT[8] = { 0x1F, 0x84, 0x1F, 0x84 };
    buf neutral = {0}, flat = {0};
    make_bmodel(&neutral, "pbr/neutral", 1, 1);
    make_bim(&flat, 10, 4, 4, FLAT);
    add_row("model", "pbr/neutral.lwo", neutral.p, neutral.n);
    add_row("image", "pbr/flat", flat.p, flat.n);
    add_text("material", "pbr/neutral", "{\ndiffusemap \"textures/test/box\"\nsparebumpmap \"pbr/flat\"\n}\n");
    free(neutral.p); free(flat.p);
    add_text("material", "lights/test_flicker", LIGHT);
    add_row("image", "lights/test_bc4", bc4.p, bc4.n);
    add_text("entityDef", "test/latin", LATIN);
    add_text("entityDef", "../../evil/escape", "{\n}\n");
    add_text("entityDef", "test/aux", "{\n}\n");
    add_row("entityDef", "test/bin", "\x00\x01\x02\x03", 4);
    CHECK(write_file(L"snap_gameresources.resources", g_res.p, g_res.n));
    write_index(L"snap_gameresources.index", g_rows, g_nrows);
    row_t none = { "material", "campaign/none", 0, 1 };
    CHECK(write_file(L"gameresources.resources", "x", 1));
    write_index(L"gameresources.index", &none, 1);
    free(bm.p); free(bcm.p); free(hollow.p); free(img.p); free(imgn.p); free(bc4.p);
    free(vcol.p); free(pgm.p); free(bcm_poly.p); free(dm.p); free(blend.p); free(anim.p);
}

/* ===================================================================================== reading exports back */

static wchar_t g_out[MAX_PATH];
static char g_out8[MAX_PATH * 3];   /* with '/' separators, as a JSON string body */

static unsigned char *read_path(const wchar_t *path, size_t *n)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER sz;
    unsigned char *p = NULL;
    DWORD got = 0;
    *n = 0;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart < (1ll << 30)) {
        p = (unsigned char *)malloc((size_t)sz.QuadPart + 1);
        if (p && ReadFile(h, p, (DWORD)sz.QuadPart, &got, NULL) && got == (DWORD)sz.QuadPart) { p[got] = 0; *n = got; }
        else { free(p); p = NULL; }
    }
    CloseHandle(h);
    return p;
}

static void out_path(const char *rel, wchar_t *w, size_t cap)
{
    wchar_t r[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, rel, -1, r, MAX_PATH);
    for (wchar_t *c = r; *c; c++) if (*c == L'/') *c = L'\\';
    _snwprintf_s(w, cap, _TRUNCATE, L"%ls\\%ls", g_out, r);
}

static unsigned char *read_out(const char *rel, size_t *n)
{
    wchar_t w[MAX_PATH * 2];
    out_path(rel, w, MAX_PATH * 2);
    return read_path(w, n);
}

static int out_exists(const char *rel)
{
    wchar_t w[MAX_PATH * 2];
    out_path(rel, w, MAX_PATH * 2);
    return GetFileAttributesW(w) != INVALID_FILE_ATTRIBUTES;
}

static char *xcall(int op, int kind, const char *name, const char *action, const char *args, int *ok)
{
    sh_assets_call call;
    memset(&call, 0, sizeof call);
    call.op = op; call.kind = kind; call.name = name; call.action = action; call.args = args;
    *ok = sh_assets_slot(NULL, &call);
    return call.out;
}

/* Exports to <out>/<rel> (a file, or a folder for folder formats). */
static char *export_to(int kind, const char *name, const char *format, const char *rel, int variant, int *ok)
{
    char args[MAX_PATH * 4];
    _snprintf_s(args, sizeof args, _TRUNCATE, "{\"path\":\"%s/%s\",\"variant\":%d}", g_out8, rel, variant);
    return xcall(SH_ASSETS_EXPORT, kind, name, format, args, ok);
}

static char *plan(int kind, const char *name, const char *format, int *ok)
{
    return xcall(SH_ASSETS_EXPORT, kind, name, format, "{\"plan\":true}", ok);
}

static char *folder(int kind, const char *prefix, const char *mode, const char *rel, const char *extra, int *ok)
{
    char args[MAX_PATH * 8];
    _snprintf_s(args, sizeof args, _TRUNCATE, "{\"dir\":\"%s/%s\"%s%s}", g_out8, rel, extra ? "," : "", extra ? extra : "");
    return xcall(SH_ASSETS_EXPORT_FOLDER, kind, prefix, mode, args, ok);
}

static long long jint(const char *json, const char *key)
{
    char pat[80];
    _snprintf_s(pat, sizeof pat, _TRUNCATE, "\"%s\":", key);
    const char *p = json ? strstr(json, pat) : NULL;
    return p ? _strtoi64(p + strlen(pat), NULL, 10) : -1;
}
static int has(const char *s, const char *t) { return s && strstr(s, t) != NULL; }

static uint32_t rd32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t rbe32(const unsigned char *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* A .glb's JSON chunk (owned, NUL-terminated) and BIN chunk; NULL when the container is not valid glTF 2.0. */
static char *glb_parse(const unsigned char *p, size_t n, const unsigned char **bin, size_t *bin_len)
{
    *bin = NULL; *bin_len = 0;
    if (n < 20 || rd32(p) != 0x46546C67u || rd32(p + 4) != 2 || rd32(p + 8) != n) return NULL;
    uint32_t jl = rd32(p + 12);
    if (rd32(p + 16) != 0x4E4F534Au || jl % 4 || 20 + (size_t)jl > n) return NULL;
    char *js = (char *)malloc(jl + 1);
    memcpy(js, p + 20, jl); js[jl] = 0;
    size_t at = 20 + jl;
    if (at + 8 <= n) {
        uint32_t bl = rd32(p + at);
        if (rd32(p + at + 4) != 0x004E4942u || at + 8 + bl != n || bl % 4) { free(js); return NULL; }
        *bin = p + at + 8; *bin_len = bl;
    }
    for (const char *c = js; *c; c++) if ((unsigned char)*c >= 0x80) { free(js); return NULL; }
    return js;
}

/* A PNG decoded to w x h x ch bytes (8-bit grey or RGBA). */
static unsigned char *png_decode(const unsigned char *p, size_t n, unsigned *w, unsigned *h, int *ch)
{
    static const unsigned char SIG[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    buf z = { 0 };
    size_t at = 8;
    *w = *h = 0; *ch = 0;
    if (n < 8 || memcmp(p, SIG, 8)) return NULL;
    while (at + 12 <= n) {
        uint32_t len = rbe32(p + at);
        const unsigned char *t = p + at + 4;
        if (at + 12 + len > n) break;
        if (!memcmp(t, "IHDR", 4) && len >= 13) {
            *w = rbe32(t + 4); *h = rbe32(t + 8);
            if (t[12] != 8 || t[14] || t[15] || t[16]) { free(z.p); return NULL; }
            *ch = t[13] == 6 ? 4 : t[13] == 0 ? 1 : 0;
        } else if (!memcmp(t, "IDAT", 4)) b_put(&z, t + 4, len);
        else if (!memcmp(t, "IEND", 4)) break;
        at += 12 + len;
    }
    if (!*w || !*h || !*ch || z.n < 6) { free(z.p); return NULL; }
    size_t stride = (size_t)*w * *ch, raw_len = (stride + 1) * *h;
    unsigned char *raw = (unsigned char *)malloc(raw_len), *px = (unsigned char *)malloc(stride * *h);
    if (sh_inflate_raw_upto(z.p + 2, z.n - 6, raw, raw_len) != raw_len) { free(z.p); free(raw); free(px); return NULL; }
    free(z.p);
    for (unsigned y = 0; y < *h; y++) {
        unsigned f = raw[y * (stride + 1)];
        const unsigned char *s = raw + y * (stride + 1) + 1;
        unsigned char *d = px + y * stride, *up = y ? d - stride : NULL;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= (size_t)*ch ? d[x - *ch] : 0, b = up ? up[x] : 0, c = up && x >= (size_t)*ch ? up[x - *ch] : 0, v;
            switch (f) {
            case 0: v = s[x]; break;
            case 1: v = s[x] + a; break;
            case 2: v = s[x] + b; break;
            case 3: v = s[x] + (a + b) / 2; break;
            default: { int pp = a + b - c, pa = abs(pp - a), pb = abs(pp - b), pc = abs(pp - c);
                       v = s[x] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c); break; }
            }
            d[x] = (unsigned char)v;
        }
    }
    free(raw);
    return px;
}

/* A PCM16 WAV's format and data. */
static int wav_parse(const unsigned char *p, size_t n, unsigned *channels, unsigned *rate, const unsigned char **data, size_t *data_len)
{
    size_t at = 12;
    int fmt = 0;
    if (n < 44 || memcmp(p, "RIFF", 4) || memcmp(p + 8, "WAVE", 4) || rd32(p + 4) + 8 != n) return 0;
    while (at + 8 <= n) {
        uint32_t len = rd32(p + at + 4);
        if (!memcmp(p + at, "fmt ", 4) && len >= 16) {
            fmt = (p[at + 8] | p[at + 9] << 8) == 1 && (p[at + 22] | p[at + 23] << 8) == 16;
            *channels = p[at + 10] | p[at + 11] << 8; *rate = rd32(p + at + 12);
        } else if (!memcmp(p + at, "data", 4)) { *data = p + at + 8; *data_len = len; return fmt && at + 8 + len <= n; }
        at += 8 + len + (len & 1);
    }
    return 0;
}

/* ===================================================================================== synthetic checks */

static void check_relpath(void)
{
    static const struct { const char *in, *out; } T[] = {
        { "models/test/box.lwo", "models\\test\\box.lwo" },
        { "../a/./b", "a\\b" },
        { "..\\..\\evil/escape", "evil\\escape" },
        { "C:\\x\\..\\y", "x\\y" },
        { "/abs/p", "abs\\p" },
        { "a/b:c*?.txt", "a\\b_c__.txt" },
        { "q/\"<>|", "q\\____" },
        { "con", "con_" },
        { "dir/COM1.txt", "dir\\COM1_.txt" },
        { "x/name. ", "x\\name__" },
        { "art/foo.tga$mtlkind=ao", "art\\foo.tga$mtlkind=ao" },
        { NULL, NULL }
    };
    char out[256];
    for (int i = 0; T[i].in; i++) {
        int ok = sh_asset_export_safe_relpath(T[i].in, out, sizeof out);
        if (!ok || strcmp(out, T[i].out)) fprintf(stderr, "relpath %s -> %s\n", T[i].in, ok ? out : "(refused)");
        CHECK(ok && !strcmp(out, T[i].out));
    }
    CHECK(!sh_asset_export_safe_relpath("", out, sizeof out));
    CHECK(!sh_asset_export_safe_relpath("../..", out, sizeof out));
    CHECK(!sh_asset_export_safe_relpath("/", out, sizeof out));
}

static void check_plans(void)
{
    int ok;
    char *o;
    /* box.lwo shares its stem with box.md6, so its converted name keeps the extension. */
    o = plan(SH_ASSET_MODEL, "models/test/box.lwo", "glb", &ok);
    CHECK(ok && has(o, "\"name\":\"models/test/box.lwo.glb\"") && has(o, "\"fileName\":\"box.lwo.glb\"") && has(o, "\"folder\":false"));
    sh_iface_text_free(o);
    o = plan(SH_ASSET_BMODEL, "maps/test/_combo/floor.bmodel", "glb", &ok);
    CHECK(ok && has(o, "\"name\":\"maps/test/_combo/floor.glb\""));
    sh_iface_text_free(o);
    o = plan(SH_ASSET_MODEL, "models/test/box.lwo", "obj", &ok);
    CHECK(ok && has(o, "\"folder\":true"));
    sh_iface_text_free(o);
    o = plan(SH_ASSET_MATERIAL, "models/test/boxmat", "png", &ok);
    CHECK(ok && has(o, "\"name\":\"models/test/boxmat.png\""));
    sh_iface_text_free(o);
    o = plan(SH_ASSET_IMAGE, "textures/test/box", "raw", &ok);
    CHECK(ok && has(o, "\"name\":\"textures/test/box.bimage\""));
    sh_iface_text_free(o);
    o = plan(SH_ASSET_MODEL, "zion/test/rig.md6", "raw", &ok);
    CHECK(ok && has(o, "\"name\":\"zion/test/rig.md6.decl\""));
    sh_iface_text_free(o);
    o = plan(SH_ASSET_SKELETON, "md6/test/assets/mesh/rig.md6skl", "raw", &ok);
    CHECK(ok && has(o, "\"name\":\"md6/test/assets/mesh/rig.md6skl\""));
    sh_iface_text_free(o);
    o = plan(SH_ASSET_ENTITYDEF, "test/latin", "decl", &ok);
    CHECK(ok && has(o, "\"fileName\":\"latin.decl\""));
    sh_iface_text_free(o);
    /* Formats the class does not take, and requests without a destination. */
    o = plan(SH_ASSET_MODEL, "models/test/box.lwo", "wav", &ok);
    CHECK(!ok && has(o, "cannot be exported as wav"));
    sh_iface_text_free(o);
    o = plan(SH_ASSET_SKELETON, "md6/test/assets/mesh/rig.md6skl", "obj", &ok);
    CHECK(!ok);
    sh_iface_text_free(o);
    o = xcall(SH_ASSETS_EXPORT, SH_ASSET_MODEL, "models/test/box.lwo", "glb", "{}", &ok);
    CHECK(!ok && has(o, "Choose where"));
    sh_iface_text_free(o);
    o = xcall(SH_ASSETS_EXPORT, SH_ASSET_MODEL, "models/test/box.lwo", "glb", "{\"path\":\"relative/box.glb\"}", &ok);
    CHECK(!ok && has(o, "not a place"));
    sh_iface_text_free(o);
    {
        char args[MAX_PATH * 4];
        _snprintf_s(args, sizeof args, _TRUNCATE, "{\"path\":\"%s/../escape.glb\"}", g_out8);
        o = xcall(SH_ASSETS_EXPORT, SH_ASSET_MODEL, "models/test/box.lwo", "glb", args, &ok);
        CHECK(!ok && has(o, "not a place"));
        sh_iface_text_free(o);
    }
}

static void check_opaque(const char *js)
{
    CHECK(js && has(js, "\"pbrMetallicRoughness\":") && !has(js, "\"COLOR_0\""));
    /* glTF defaults are OPAQUE and single-sided. */
    CHECK(!has(js, "\"alphaMode\":") && !has(js, "\"doubleSided\":"));
}

static void check_glb(void)
{
    int ok;
    size_t n, bl;
    const unsigned char *bin;
    char *o = export_to(SH_ASSET_MODEL, "models/test/box.lwo", "glb", "single/box.glb", 0, &ok);
    CHECK(ok && has(o, "\"count\":1") && has(o, "single\\\\box.glb"));
    sh_iface_text_free(o);
    unsigned char *f = read_out("single/box.glb", &n);
    char *js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js != NULL);
    CHECK(has(js, "\"nodes\":[{\"name\":\"models/test/box.lwo\"") && !has(js, "\"rotation\":"));
    CHECK(has(js, "\"materials\":[{\"name\":\"models/test/boxmat\""));
    CHECK(has(js, "\"baseColorTexture\":{\"index\":0}") && has(js, "\"images\":[{\"bufferView\":") &&
          has(js, "\"mimeType\":\"image/png\"") && has(js, "\"textures\":[{\"sampler\":0,\"source\":0},{\"sampler\":0,\"source\":1},{\"sampler\":0,\"source\":2}]") &&
          has(js, "\"samplers\":[{"));
    CHECK(has(js, "\"meshes\":[{\"name\":\"models/test/boxmat\",\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0,\"mode\":4}]}"));
    /* Verify the embedded PNG buffer inside bin is a valid 8x8 red PNG. */
    {
        const unsigned char *png_at = NULL;
        for (size_t i = 0; bin && i + 8 <= bl; ++i)
            if (memcmp(bin + i, "\x89PNG\r\n\x1a\n", 8) == 0) { png_at = bin + i; break; }
        unsigned pw = 0, ph = 0; int pch = 0;
        unsigned char *px = png_at ? png_decode(png_at, bl - (size_t)(png_at - bin), &pw, &ph, &pch) : NULL;
        CHECK(px && pw == 8 && ph == 8 && pch == 4 && px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
        free(px);
    }
    CHECK(has(js, "\"doomUnits\":\"meters\"") &&
          has(js, "\"count\":4,\"type\":\"VEC3\",\"min\":[0,0,-0.01905") &&
          has(js, "\"max\":[0.01905") &&
          has(js, "\"count\":6,\"type\":\"SCALAR\""));
    {
        char want[64];
        _snprintf_s(want, sizeof want, _TRUNCATE, "\"buffers\":[{\"byteLength\":%zu}]", bl);
        CHECK(has(js, want));
    }
    free(js); free(f);

    /* The md6Def: surfaces by their mesh names (the kit surface flagged), the joint tree, the attach tag under
     * its joint, a skin whose inverse binds undo the bind pose. */
    o = export_to(SH_ASSET_MODEL, "zion/test/rig.md6", "glb", "single/rig.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("single/rig.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js != NULL);
    CHECK(has(js, "\"name\":\"zion/test/rig.md6\""));
    CHECK(has(js, "\"doomMesh\":\"md6/test/assets/mesh/rig.md6mesh\"") && has(js, "\"doomSkeleton\":\"md6/test/assets/mesh/rig.md6skl\""));
    CHECK(has(js, "{\"name\":\"body\",\"primitives\"") && has(js, "{\"name\":\"gore_a\",\"primitives\""));
    CHECK(has(js, "\"mode\":4}],\"extras\":{\"doomKitSurface\":true}}"));
    CHECK(has(js, "{\"name\":\"models/test/skinmat\"") && has(js, "{\"name\":\"models/test/gore\""));
    CHECK(has(js, "\"JOINTS_0\":") && has(js, "\"WEIGHTS_0\":"));
    check_opaque(js);
    CHECK(has(js, "\"rotation\":[-0.707106781,0,0,0.707106781]"));
    CHECK(has(js, "{\"name\":\"origin\",\"translation\":[0,0,0],\"rotation\":[0,0,0,1],\"scale\":[1,1,1],\"children\":["));
    CHECK(has(js, "{\"name\":\"child\",\"translation\":[0,0,0.1905") &&
          has(js, "\"rotation\":[0,0,0,1],\"scale\":[1,1,1],\"children\":["));
    CHECK(has(js, "{\"name\":\"muzzle\",\"translation\":[0.01905") &&
          has(js, "\"rotation\":[0,0,0.707106"));
    CHECK(has(js, "\"extras\":{\"doomAttachTag\":true,\"joint\":\"child\"}"));
    CHECK(has(js, "\"skins\":[{\"name\":\"md6/test/assets/mesh/rig.md6skl\",\"inverseBindMatrices\":"));
    CHECK(has(js, "\"count\":2,\"type\":\"MAT4\""));
    /* Locate the inverse bind matrices through their accessor. Images may follow geometry. */
    const char *matrix = js ? strstr(js, "\"type\":\"MAT4\"") : NULL;
    while (matrix && matrix > js && *matrix != '{') --matrix;
    long long view_id = jint(matrix, "bufferView");
    const char *view = js ? strstr(js, "\"bufferViews\":[") : NULL;
    for (long long i = 0; view && i < view_id; i++) {
        view = strchr(view, '}');
        if (view) view++;
    }
    long long offset = jint(view, "byteOffset");
    if (bin && view_id >= 0 && offset >= 0 && bl >= 128 && (size_t)offset <= bl - 128) {
        float m[32];
        memcpy(m, bin + offset, 128);
        CHECK(m[0] == 1 && m[5] == 1 && m[10] == 1 && m[15] == 1 && m[12] == 0 && m[14] == 0);
        CHECK(fabsf(m[16 + 14] + 0.1905f) < 1e-6f && m[16 + 12] == 0 && m[16 + 15] == 1);
    } else CHECK(!"inverse binds");
    free(js); free(f);

    /* A skeleton: its joints, skinning the mesh beside it; a clip model: line pairs. */
    o = export_to(SH_ASSET_SKELETON, "md6/test/assets/mesh/rig.md6skl", "glb", "single/rig_skel.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("single/rig_skel.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "{\"name\":\"origin\"") && has(js, "{\"name\":\"child\"") && has(js, "\"skins\":[{\"name\":\"md6/test/assets/mesh/rig.md6skl\""));
    free(js); free(f);
    o = export_to(SH_ASSET_CLIPMODEL, "models/test/box.lwo", "glb", "single/box_clip.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("single/box_clip.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "\"mode\":1}") && has(js, "\"count\":6,\"type\":\"SCALAR\"") && has(js, "{\"name\":\"models/test/box.lwo\",\"primitives\""));
    free(js); free(f);
    /* A clip model whose areas are empty says so (not a layout fault) and writes nothing. */
    o = export_to(SH_ASSET_CLIPMODEL, "maps/test/hollow_mover.bcm", "glb", "single/hollow.glb", 0, &ok);
    CHECK(!ok && has(o, "holds no collision shape") && !out_exists("single/hollow.glb"));
    sh_iface_text_free(o);

    /* Polygon BCM8 exports as solid triangles (mode 4) with normals. */
    o = export_to(SH_ASSET_CLIPMODEL, "models/test/quad.bcm", "glb", "single/quad_cm.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("single/quad_cm.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "\"mode\":4") && has(js, "\"NORMAL\":1"));
    free(js); free(f);

    /* Packed vertex bytes must not multiply the decoded base color. */
    o = export_to(SH_ASSET_MODEL, "models/extra/vcol.lwo", "glb", "single/vcol.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("single/vcol.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    check_opaque(js);
    CHECK(has(js, "\"baseColorTexture\":{\"index\":0}") && !has(js, "\"rotation\":"));
    free(js); free(f);
    o = export_to(SH_ASSET_MODEL, "models/extra/vcol.lwo", "obj", "objcolor", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);

    /* Blend-shape md6Def exports glTF morph targets + weights + targetNames. */
    o = export_to(SH_ASSET_MODEL, "zion/test/blend.md6", "glb", "single/blend.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("single/blend.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "\"targets\":[{\"POSITION\":") && has(js, "\"weights\":[0]") && has(js, "\"targetNames\":[\"openShape\"]"));
    free(js); free(f);

    /* dmodel exports breakable piece transform nodes + convex hull meshes. */
    o = export_to(SH_ASSET_MODEL, "models/extra/crate.lwo", "glb", "single/crate.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("single/crate.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "\"name\":\"piece_0\"") && has(js, "\"name\":\"piece_1\"") &&
          has(js, "\"doomBreakablePiece\":1") && has(js, "\"doomCollisionHull\":true"));
    free(js); free(f);

    /* Standalone SH_ASSET_ANIMATION exports to GLB with glTF animations. */
    o = export_to(SH_ASSET_ANIMATION, "md6/test/motion/idle.md6anim", "glb", "single/idle_anim.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("single/idle_anim.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "\"animations\":[{\"name\":\"md6/test/motion/idle.md6anim\"") &&
          has(js, "\"path\":\"translation\"") && has(js, "\"path\":\"rotation\""));
    free(js); free(f);

    /* .pages UV-atlas repacking for GLB & OBJ: boundary-crossing triangle clipped into packed tiles,
     * every UV finite & inside [0, 1]^2, and repacked atlas PNG embedded (GLB) / written beside MTL (OBJ). */
    sh_asset_model_set_pages_reader(mock_pages_reader_x);
    o = export_to(SH_ASSET_BMODEL, "maps/test/_combo/_world.bmodel", "glb", "single/pages_tri.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("single/pages_tri.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "\"baseColorTexture\":{\"index\":0}") && has(js, "\"wrapS\":33071"));
    check_opaque(js);
    CHECK(!has(js, "\"rotation\":"));
    free(js); free(f);
    o = export_to(SH_ASSET_BMODEL, "maps/test/_combo/_world.bmodel", "obj", "objpages", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    CHECK(page_batches == 2);
    pages_light_only = 1;
    o = export_to(SH_ASSET_BMODEL, "maps/test/_combo/_world.bmodel", "glb", "single/bc6h.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("single/bc6h.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "baseColorTexture") && !has(js, "normalTexture") && !has(js, "metallicRoughnessTexture"));
    free(js); free(f);
    pages_light_only = 0;
    sh_asset_model_set_pages_reader(NULL);
    {
        char *obj = (char *)read_out("objpages/_world.obj", &n);
        char *mtl = (char *)read_out("objpages/_world.mtl", &n);
        CHECK(obj && mtl && has(mtl, "Kd 1 1 1\nmap_Kd textures/maps/test/mega.decl.png\n"));
        /* Verify every vt in the repacked OBJ is finite and inside [0, 1]^2. */
        int nvt = 0, bad_uv = 0;
        for (const char *p = obj; p && (p = strstr(p, "\nvt ")) != NULL; p += 4) {
            float u = 0, v = 0;
            if (sscanf_s(p + 4, "%f %f", &u, &v) == 2) {
                nvt++;
                if (!isfinite(u) || !isfinite(v) || u < -1e-4f || u > 1.0001f || v < -1e-4f || v > 1.0001f) bad_uv++;
            }
        }
        CHECK(nvt >= 9 && bad_uv == 0);
        unsigned pw = 0, ph = 0; int pch = 0;
        unsigned char *png = read_out("objpages/textures/maps/test/mega.decl.png", &n);
        unsigned char *px = png ? png_decode(png, n, &pw, &ph, &pch) : NULL;
        CHECK(px && pw == 256 && ph == 256 && pch == 4);
        free(px); free(png); free(obj); free(mtl);
    }
}

static int large_level_texture(const char *material, unsigned max_edge, unsigned char **rgba, unsigned *w, unsigned *h)
{
    (void)max_edge;
    if (strcmp(material, "models/test/gore")) return 0;
    *w = *h = 128;
    *rgba = malloc(*w * *h * 4u);
    if (!*rgba) return -1;
    uint32_t state = 17;
    for (unsigned i = 0; i < *w * *h * 4u; i++) {
        state = state * 1664525u + 1013904223u;
        (*rgba)[i] = (unsigned char)(state >> 24);
    }
    return 1;
}

typedef struct progress_counts {
    unsigned assets, materials, writing;
} progress_counts;

static void record_progress(void *user, enum sh_export_phase phase, unsigned done, unsigned total)
{
    progress_counts *counts = user;
    if (phase == SH_EXPORT_ASSETS) {
        CHECK(total == 4 && done == 1 + counts->assets);
        counts->assets++;
    } else if (phase == SH_EXPORT_MATERIALS) {
        CHECK(total == 2 && done == counts->materials);
        counts->materials++;
    } else {
        CHECK(phase == SH_EXPORT_WRITING && !done && !total);
        counts->writing++;
    }
}

static void check_export_progress(void)
{
    progress_counts counts = {0};
    sh_assets_progress_call call = {0};
    char args[MAX_PATH * 4];
    call.notify = record_progress;
    call.user = &counts;
    call.base.args = args;
    call.base.op = SH_ASSETS_EXPORT_TRACKED;
    call.base.kind = SH_ASSET_MODEL;
    call.base.name = "zion/test/rig.md6";
    call.base.action = "glb";
    sprintf_s(args, sizeof args, "{\"path\":\"%s/progress.glb\"}", g_out8);
    CHECK(sh_assets_slot(NULL, &call.base));
    CHECK(counts.materials == 3 && counts.writing == 1 && !counts.assets);
    sh_iface_text_free(call.base.out);
    memset(&counts, 0, sizeof counts);
    call.base.action = "obj";
    sprintf_s(args, sizeof args, "{\"path\":\"%s/progress-obj\"}", g_out8);
    CHECK(sh_assets_slot(NULL, &call.base));
    CHECK(counts.materials == 3 && counts.writing == 1 && !counts.assets);
    sh_iface_text_free(call.base.out);
    call.base.op = SH_ASSETS_EXPORT_FOLDER_TRACKED;
    call.base.kind = SH_ASSET_ENTITYDEF;
    call.base.name = "";
    call.base.action = "raw";
    sprintf_s(args, sizeof args, "{\"dir\":\"%s/progress\",\"start\":1,\"count\":2}", g_out8);
    CHECK(sh_assets_slot(NULL, &call.base));
    CHECK(counts.assets == 3);
    sh_iface_text_free(call.base.out);
}

static int mock_export_vt(const char *name, const char *stem, int plane, unsigned edge, unsigned char **rgba,
                          unsigned *w, unsigned *h, sh_vt_channel_info *info)
{
    (void)stem; (void)edge; (void)info;
    if (strcmp(name, "models/test/gore") && strcmp(name, "models/test/vtonly")) return 0;
    if (plane == SH_VT_PLANE_ALBEDO && !strcmp(name, "models/test/gore")) return 0; /* legacy reader */
    static const unsigned char values[][4] = {
        {70, 80, 90, 255}, {160, 192, 0, 255}, {226, 170, 130, 255}, {128, 128, 128, 255}, {6, 6, 6, 255}
    };
    *w = *h = 128;
    *rgba = malloc(*w * *h * 4u);
    if (!*rgba) return -1;
    for (unsigned i = 0; i < *w * *h; ++i) memcpy(*rgba + i * 4, values[plane], 4);
    return 1;
}

static void check_large_glb(void)
{
    const char *model = "zion/test/rig.md6", *rel = "level/nested/rig.glb";
    int ok = 0;
    size_t n = 0, bl = 0;
    const unsigned char *bin;
    sh_asset_export_set_vt_reader(large_level_texture);
    sh_vt_channel_set_reader(mock_export_vt);
    char *channels = export_to(SH_ASSET_MATERIAL, "models/test/vtonly", "channels", "vt", 0, &ok);
    CHECK(ok && jint(channels, "count") == 6 && out_exists("vt/vtonly.decl"));
    CHECK(out_exists("vt/vtonly_albedo.png") && out_exists("vt/vtonly_normal.png") &&
          out_exists("vt/vtonly_specular.png") && out_exists("vt/vtonly_smoothness.png") &&
          out_exists("vt/vtonly_emissive.png"));
    sh_iface_text_free(channels);
    char *reply = export_to(SH_ASSET_MODEL, model, "glb", rel, 0, &ok);
    CHECK(ok && has(reply, "\"count\":1") && !has(reply, "textureFolder"));
    sh_iface_text_free(reply);
    unsigned char *glb = read_out(rel, &n);
    char *json = glb ? glb_parse(glb, n, &bin, &bl) : NULL;
    CHECK(json && has(json, "\"source\":1") && !has(json, "\"uri\":"));
    free(json); free(glb);
    CHECK(n > 32768);

    /* JSON and padding must count toward the limit, even when the binary chunk fits. */
    sh_asset_export_test_glb_limit((uint32_t)n - 4);
    reply = export_to(SH_ASSET_MODEL, model, "glb", rel, 0, &ok);
    char folder_name[80] = {0};
    const char *folder_at = reply ? strstr(reply, "\"textureFolder\":\"") : NULL;
    if (folder_at) sscanf_s(folder_at + strlen("\"textureFolder\":\""), "%79[^\" ]", folder_name, (unsigned)sizeof folder_name);
    if (!ok || !folder_at) fprintf(stderr, "external GLB (embedded size %zu): %s\n", n, reply ? reply : "(no reply)");
    CHECK(ok && !strncmp(folder_name, "textures-", 9) && strlen(folder_name) == 73 && has(reply, "\"count\":5"));
    sh_iface_text_free(reply);
    size_t external_len = 0;
    glb = read_out(rel, &external_len);
    json = glb ? glb_parse(glb, external_len, &bin, &bl) : NULL;
    CHECK(json && external_len < n && has(json, "\"source\":1") && !has(json, "\"mimeType\":\"image/png\""));
    CHECK(has(json, "\"normalTexture\":{\"index\":2}") && has(json, "\"metallicRoughnessTexture\":{\"index\":3}"));
    CHECK(has(json, "\"baseColorTexture\":{\"index\":0},\"metallicFactor\":0,\"roughnessFactor\":1"));
    for (unsigned i = 0; i < 4; i++) {
        char path[160], uri[100];
        sprintf_s(uri, sizeof uri, "%s/%u.png", folder_name, i);
        CHECK(has(json, uri));
        sprintf_s(path, sizeof path, "level/nested/%s", uri);
        size_t bytes = 0;
        unsigned char *png = read_out(path, &bytes);
        unsigned w, h;
        int channels;
        unsigned char *pixels = png ? png_decode(png, bytes, &w, &h, &channels) : NULL;
        CHECK(pixels && w == (i ? 128u : 8u) && h == w && channels == 4);
        if (i == 2) CHECK(pixels && pixels[0] == 160 && pixels[1] == 63 && pixels[2] > 230);
        if (i == 3) CHECK(pixels && pixels[1] == 200 && pixels[2] == 255);
        free(pixels); free(png);
    }
    free(json);
    reply = export_to(SH_ASSET_MODEL, model, "glb", rel, 0, &ok);
    CHECK(ok && has(reply, folder_name));
    sh_iface_text_free(reply);
    /* An edited companion must never be silently reused or overwritten. */
    char relative_png[160];
    wchar_t full_png[MAX_PATH];
    sprintf_s(relative_png, sizeof relative_png, "level/nested/%s/0.png", folder_name);
    out_path(relative_png, full_png, _countof(full_png));
    FILE *edited = NULL;
    if (!_wfopen_s(&edited, full_png, L"wb")) {
        fputs("user edit", edited);
        fclose(edited);
        reply = export_to(SH_ASSET_MODEL, model, "glb", rel, 0, &ok);
        char versioned[96];
        sprintf_s(versioned, sizeof versioned, "%s-2", folder_name);
        CHECK(ok && has(reply, versioned));
        sh_iface_text_free(reply);
        size_t edited_length = 0;
        unsigned char *bytes = read_out(relative_png, &edited_length);
        CHECK(bytes && edited_length == 9 && !memcmp(bytes, "user edit", 9));
        free(bytes);
    } else CHECK(0);
    free(glb);
    glb = read_out(rel, &external_len);
    sh_asset_export_test_glb_limit(1);
    reply = export_to(SH_ASSET_MODEL, model, "glb", rel, 0, &ok);
    CHECK(!ok && has(reply, "geometry and metadata"));
    sh_iface_text_free(reply);
    size_t prior_len = 0;
    unsigned char *prior = read_out(rel, &prior_len);
    CHECK(prior && glb && prior_len == external_len && !memcmp(prior, glb, prior_len));
    free(prior); free(glb);
    sh_asset_export_test_glb_limit(UINT32_MAX);
    sh_vt_channel_set_reader(NULL);
    sh_asset_export_set_vt_reader(NULL);
}

static void check_obj(void)
{
    int ok;
    size_t n;
    char *o = export_to(SH_ASSET_MODEL, "models/test/box.lwo", "obj", "objdir", 0, &ok);
    CHECK(ok && jint(o, "count") == 7);
    sh_iface_text_free(o);
    char *obj = (char *)read_out("objdir/box.lwo.obj", &n), *mtl = (char *)read_out("objdir/box.lwo.mtl", &n);
    CHECK(has(obj, "mtllib box.lwo.mtl\no models/test/box.lwo\n"));
    CHECK(has(obj, "\nv 1 0 -0\n") || has(obj, "\nv 1 0 0\n"));
    CHECK(has(obj, "\ng models/test/boxmat\nusemtl models/test/boxmat\nf 1/1/1 2/2/2 3/3/3\n"));
    CHECK(has(mtl, "newmtl models/test/boxmat\n") && has(mtl, "Kd 1 1 1\nmap_Kd textures/models/test/boxmat.png\n"));
    CHECK(has(mtl, "Ks 1 1 1\nd 1\nillum 2\n") && has(mtl, "map_Bump textures/models/test/boxmat_normal.png\n"));
    CHECK(has(mtl, "map_Ks textures/models/test/boxmat_specular.png\n") &&
          has(mtl, "map_Pr textures/models/test/boxmat_roughness.png\n") &&
          has(mtl, "map_Pm textures/models/test/boxmat_metallic.png\n"));
    free(obj); free(mtl);
    unsigned w, h;
    int ch;
    unsigned char *png = read_out("objdir/textures/models/test/boxmat.png", &n), *px = png ? png_decode(png, n, &w, &h, &ch) : NULL;
    CHECK(px && w == 8 && h == 8 && ch == 4 && px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
    free(px); free(png);

    o = export_to(SH_ASSET_MODEL, "zion/test/rig.md6", "obj", "objrig", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    obj = (char *)read_out("objrig/rig.obj", &n);
    CHECK(has(obj, "o md6/test/assets/mesh/rig.md6mesh\n") && has(obj, "\ng body\nusemtl models/test/skinmat\nf 1/1/1 2/2/2 3/3/3\n") &&
          has(obj, "\ng gore_a\nusemtl models/test/gore\n"));
    free(obj);
}

/* These fixtures use separate tightly packed views and 16-bit indices.
 * Compare corners: GLB compacts each surface and an atlas adds vertices
 * after the original OBJ streams. */
static const char *array_entry(const char *js, const char *prefix, long long i)
{
    const char *p = js && i >= 0 ? strstr(js, prefix) : NULL;
    while (p && i-- > 0) {
        p = strchr(p, '}');
        if (p) p++;
    }
    return p;
}

static unsigned char *image_pixels(const char *js, const unsigned char *bin, size_t bl, int index, unsigned edge)
{
    const char *image = array_entry(js, "\"images\":[", index);
    const char *view = array_entry(js, "\"bufferViews\":[", jint(image, "bufferView"));
    long long off = jint(view, "byteOffset"), size = jint(view, "byteLength");
    if (!bin || off < 0 || size <= 0 || (size_t)off > bl || (size_t)size > bl - (size_t)off) return NULL;
    unsigned w, h;
    int channels;
    unsigned char *px = png_decode(bin + off, (size_t)size, &w, &h, &channels);
    if (!px || channels != 4 || w != edge || h != edge) { free(px); return NULL; }
    return px;
}

static void check_model_maps(void)
{
    {
        int ok;
        char *reply = export_to(SH_ASSET_MODEL, "pbr/neutral.lwo", "glb", "single/neutral.glb", 0, &ok);
        CHECK(ok);
        sh_iface_text_free(reply);
        size_t n, bl = 0;
        const unsigned char *bin = NULL;
        unsigned char *file = read_out("single/neutral.glb", &n);
        char *json = file ? glb_parse(file, n, &bin, &bl) : NULL;
        CHECK(json && has(json, "baseColorTexture") && !has(json, "normalTexture") && !has(json, "metallicRoughnessTexture"));
        free(json); free(file);
    }
    for (int i = 0; i < 4; ++i) {
        const char *paths[] = { "single/box.glb", "single/pages_tri.glb", "single/bc3.glb", "single/bc7.glb" };
        if (i >= 2) {
            int ok;
            char *r = export_to(SH_ASSET_MODEL, i == 2 ? "pbr/bc3.lwo" : "pbr/bc7.lwo", "glb", paths[i], 0, &ok);
            CHECK(ok);
            sh_iface_text_free(r);
        }
        size_t n, bl = 0;
        const unsigned char *bin = NULL;
        unsigned char *f = read_out(paths[i], &n);
        char *js = f ? glb_parse(f, n, &bin, &bl) : NULL;
        unsigned edge = i == 0 ? 8 : i == 1 ? 256 : 4;
        CHECK(has(js, i < 2 ? "\"normalTexture\":{\"index\":1}" : "\"normalTexture\":{\"index\":0}"));
        unsigned char *normal = image_pixels(js, bin, bl, i < 2 ? 1 : 0, edge);
        CHECK(normal);
        if (normal) {
            float len = 0;
            for (unsigned k = 0; k < 3; ++k) {
                float v = normal[k] / 127.5f - 1.0f;
                len += v * v;
            }
            CHECK(fabsf(len - 1) < 0.015f && normal[2] > 128 && normal[3] == 255);
            if (i != 1) CHECK(normal[0] == 160 && abs(normal[1] - 63) <= 2);
        }
        if (i < 2) {
            CHECK(has(js, "\"metallicRoughnessTexture\":{\"index\":2},\"metallicFactor\":1,\"roughnessFactor\":1"));
            unsigned char *mr = image_pixels(js, bin, bl, 2, edge);
            CHECK(mr);
            if (!i) CHECK(mr && mr[1] == 55 && !mr[2] && !mr[edge * edge * 4 - 2]);
            else {
                unsigned char *base = image_pixels(js, bin, bl, 0, edge);
                CHECK(base && has(js, "{\"sampler\":1,\"source\":1},{\"sampler\":1,\"source\":2}"));
                for (unsigned y = 0; base && normal && mr && y < 256; y += 128) {
                    for (unsigned x = 0; x < 256; x += 128) {
                        size_t k = ((size_t)y * edge + x) * 4;
                        CHECK(normal[k] == base[k] && normal[k+1] == 255 - base[k+1]);
                        CHECK(mr[k+1] == (base[k+1] == 60 ? 200 : 0) && mr[k+2] == (base[k] == 60 ? 0 : 255));
                    }
                }
                free(base);
            }
            free(mr);
        }
        free(normal); free(js); free(f);
    }
}

static const unsigned char *attribute(const char *js, const unsigned char *bin, size_t len,
                                      const char *prim, const char *key, size_t stride, size_t *count)
{
    const char *acc = array_entry(js, "\"accessors\":[", jint(prim, key));
    const char *view = array_entry(js, "\"bufferViews\":[", jint(acc, "bufferView"));
    long long off = jint(view, "byteOffset"), n = jint(acc, "count");
    if (off < 0 || n <= 0 || (size_t)off > len || (size_t)n > (len - (size_t)off) / stride ||
        (size_t)jint(view, "byteLength") != (size_t)n * stride) return NULL;
    *count = (size_t)n;
    return bin + off;
}

static void check_mesh_pair(const char *glb_path, const char *obj_path, int skinned,
                            const char *material, size_t expected_faces)
{
    size_t len, bl = 0, nv = 0, nn = 0, nt = 0, ni = 0;
    const unsigned char *bin = NULL;
    unsigned char *file = read_out(glb_path, &len);
    char *js = file ? glb_parse(file, len, &bin, &bl) : NULL;
    char *obj = (char *)read_out(obj_path, &len);
    const char **lines = NULL;
    if (!js || !bin || !obj) { CHECK(0); goto done; }
    check_opaque(js);
    CHECK(has(js, "\"rotation\":") == skinned);
    const char *meshes = strstr(js, "\"meshes\":[");
    const char *surface = meshes && material ? strstr(meshes, material) : meshes;
    const char *prim = surface ? strstr(surface, "\"primitives\":[") : NULL;
    const char *f = material ? strstr(obj, material) : strstr(obj, "\ng ");
    if (!prim || !f) { CHECK(0); goto done; }
    const float *p = (const float *)attribute(js, bin, bl, prim, "POSITION", 12, &nv);
    const float *n = (const float *)attribute(js, bin, bl, prim, "NORMAL", 12, &nn);
    const float *uv = (const float *)attribute(js, bin, bl, prim, "TEXCOORD_0", 8, &nt);
    const uint16_t *ix = (const uint16_t *)attribute(js, bin, bl, prim, "indices", 2, &ni);
    if (!p || !n || !uv || !ix || nv != nn || nv != nt || ni % 3 || ni < expected_faces * 3) {
        CHECK(0); goto done;
    }
    if (skinned) {
        size_t nj = 0, nw = 0;
        const uint16_t *j = (const uint16_t *)attribute(js, bin, bl, prim, "JOINTS_0", 8, &nj);
        const unsigned char *w = attribute(js, bin, bl, prim, "WEIGHTS_0", 4, &nw);
        CHECK(j && w && nj == 3 && nw == 3 && j[0] == 0 && j[4] == 1 && j[8] == 1 && j[9] == 0 &&
              w[0] == 255 && w[4] == 255 && w[8] + w[9] == 255 && abs((int)w[8] - w[9]) == 1);
    }
    size_t nobj = 0, good = 0;
    const char *next_group = strstr(f + 1, "\ng ");
    for (const char *s = obj; (s = strstr(s, "\nv ")) != NULL; s++) ++nobj;
    lines = calloc(nobj * 3, sizeof *lines);
    if (!lines) { CHECK(0); goto done; }
    const char *streams[] = { "\nv ", "\nvn ", "\nvt " };
    for (int k = 0; k < 3; ++k) {
        const char *s = obj;
        for (size_t i = 0; i < nobj; ++i) {
            s = strstr(s, streams[k]);
            if (!s) { CHECK(0); goto done; }
            lines[3*i+k] = ++s;
        }
    }
    for (size_t i = 0; i < ni; i += 3) {
        unsigned ids[9];
        f = strstr(f, "\nf ");
        if (!f || (next_group && f >= next_group) ||
            sscanf_s(f + 3, "%u/%u/%u %u/%u/%u %u/%u/%u", ids, ids+1, ids+2, ids+3, ids+4,
                           ids+5, ids+6, ids+7, ids+8) != 9) { CHECK(0); goto done; }
        f += 3;
        float q[3][3], normal[3][3];
        for (unsigned k = 0; k < 3; ++k) {
            unsigned v = ix[i + k], id = ids[3*k];
            if (v >= nv || !id || id != ids[3*k+1] || id != ids[3*k+2]) { CHECK(0); goto done; }
            if (id > nobj) { CHECK(0); goto done; }
            const char **line = lines + (id-1)*3;
            float u, t;
            if (sscanf_s(line[0]+2, "%f %f %f", q[k], q[k]+1, q[k]+2) != 3 ||
                sscanf_s(line[1]+3, "%f %f %f", normal[k], normal[k]+1, normal[k]+2) != 3 ||
                sscanf_s(line[2]+3, "%f %f", &u, &t) != 2) { CHECK(0); goto done; }
            CHECK(fabsf(u - uv[2*v]) < 1e-6f && fabsf(t - (1 - uv[2*v+1])) < 1e-6f);
            for (unsigned a = 0; a < 3; ++a) {
                unsigned b = skinned && a ? 3 - a : a;
                float sign = skinned && a == 2 ? -1.f : 1.f;
                CHECK(fabsf(q[k][a] * 0.01905f - sign * p[3*v+b]) < 1e-6f);
                CHECK(fabsf(normal[k][a] - sign * n[3*v+b]) < 1e-6f);
            }
        }
        double dot = 0, area_sq = 0;
        for (int a = 0; a < 3; ++a) {
            int b = (a+1)%3, c = (a+2)%3;
            double face = (q[1][b]-q[0][b])*(q[2][c]-q[0][c]) - (q[1][c]-q[0][c])*(q[2][b]-q[0][b]);
            area_sq += face * face;
            dot += face * (normal[0][a] + normal[1][a] + normal[2][a]);
        }
        CHECK(area_sq == 0 || dot > 0);
        if (dot > 0) ++good;
    }
    f = strstr(f, "\nf ");
    CHECK(!f || (next_group && f > next_group));
    /* The world fixture must split its one input triangle across atlas cells. */
    CHECK(expected_faces ? good == expected_faces : good > 1);
done:
    free(lines); free(js); free(file); free(obj);
}

static void check_png(void)
{
    int ok, ch;
    size_t n;
    unsigned w, h;
    char *o = export_to(SH_ASSET_MATERIAL, "models/test/boxmat", "png", "single/boxmat.png", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    unsigned char *png = read_out("single/boxmat.png", &n), *px = png ? png_decode(png, n, &w, &h, &ch) : NULL;
    CHECK(px && w == 8 && h == 8 && ch == 4 && px[0] == 255 && px[1] == 0 && px[2] == 0);
    free(px); free(png);

    /* The light's projection image, named in a quoted value after its sampler words, is BC4 (format 24). */
    o = export_to(SH_ASSET_LIGHT, "lights/test_flicker", "png", "single/flicker.png", 0, &ok);
    CHECK(ok);
    if (!ok) fprintf(stderr, "light png: %s\n", o ? o : "(null)");
    sh_iface_text_free(o);
    png = read_out("single/flicker.png", &n);
    px = png ? png_decode(png, n, &w, &h, &ch) : NULL;
    CHECK(px && w == 8 && h == 8 && px[0] == 200 && px[1] == 200 && px[2] == 200 && px[3] == 255);
    CHECK(px && px[(7 * 8 + 7) * 4] == 200);
    free(px); free(png);

    /* Channels: one PNG per resolved channel image and the decl. */
    o = export_to(SH_ASSET_MATERIAL, "models/test/boxmat", "channels", "chan", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    png = read_out("chan/boxmat_normal.png", &n);
    px = png ? png_decode(png, n, &w, &h, &ch) : NULL;
    CHECK(px && w == 8 && px[0] == 160 && px[1] == 160 && px[2] == 160 && px[3] == 192);
    free(px); free(png);
    CHECK(out_exists("chan/boxmat_albedo.png"));
    char *decl = (char *)read_out("chan/boxmat.decl", &n);
    CHECK(decl && !strcmp(decl, BOXMAT));
    free(decl);
    /* "png_channels" is the same export. */
    o = export_to(SH_ASSET_MATERIAL, "models/test/boxmat", "png_channels", "chan2", 0, &ok);
    CHECK(ok && has(o, "\"format\":\"channels\""));
    sh_iface_text_free(o);
    CHECK(out_exists("chan2/boxmat_normal.png") && out_exists("chan2/boxmat.decl"));

    /* Virtual-texture materials: through the registered reader, or a plain sentence without it. */
    o = export_to(SH_ASSET_MATERIAL, "models/test/vtonly", "png", "single/vt.png", 0, &ok);
    CHECK(!ok && has(o, "virtual texture"));
    sh_iface_text_free(o);
    o = export_to(SH_ASSET_VTONLY, "atlas/only", "raw", "single/vt.bimage", 0, &ok);
    CHECK(!ok && has(o, "virtual texture"));
    sh_iface_text_free(o);
}

static int fake_vt(const char *material, unsigned max_edge, unsigned char **rgba, unsigned *w, unsigned *h)
{
    (void)max_edge;
    if (strcmp(material, "atlas/only") && strcmp(material, "models/test/vtonly")) return 0;
    *rgba = (unsigned char *)malloc(4 * 4 * 4);
    for (int i = 0; i < 16; i++) { (*rgba)[i * 4] = 0; (*rgba)[i * 4 + 1] = 0; (*rgba)[i * 4 + 2] = 255; (*rgba)[i * 4 + 3] = 255; }
    *w = *h = 4;
    return 1;
}

static void check_vt(void)
{
    int ok, ch;
    size_t n;
    unsigned w, h;
    sh_asset_export_set_vt_reader(fake_vt);
    char *o = export_to(SH_ASSET_VTONLY, "atlas/only", "png", "single/atlas_only.png", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    unsigned char *png = read_out("single/atlas_only.png", &n), *px = png ? png_decode(png, n, &w, &h, &ch) : NULL;
    CHECK(px && w == 4 && h == 4 && px[2] == 255 && px[0] == 0);
    free(px); free(png);
    o = export_to(SH_ASSET_MATERIAL, "models/test/vtonly", "png", "single/vtonly.png", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    sh_asset_export_set_vt_reader(NULL);
}

static void check_raw_decl(void)
{
    int ok;
    size_t n;
    char *o = export_to(SH_ASSET_MODEL, "models/test/box.lwo", "raw", "raw/box.lwo", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    unsigned char *f = read_out("raw/box.lwo", &n);
    CHECK(f && n == g_lwo.n && !memcmp(f, g_lwo.p, n));
    free(f);
    o = export_to(SH_ASSET_SKELETON, "md6/test/assets/mesh/rig.md6skl", "raw", "raw/rig.md6skl", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("raw/rig.md6skl", &n);
    CHECK(f && n == g_skl.n && !memcmp(f, g_skl.p, n));
    free(f);
    o = export_to(SH_ASSET_MODEL, "models/test/empty.lwo", "raw", "raw/empty.lwo", 0, &ok);
    CHECK(!ok && has(o, "empty placeholder") && !out_exists("raw/empty.lwo"));
    sh_iface_text_free(o);
    /* Latin-1 decl text becomes UTF-8; binary rows are refused as decl text. */
    o = export_to(SH_ASSET_ENTITYDEF, "test/latin", "decl", "decl/latin.decl", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("decl/latin.decl", &n);
    CHECK(f && n == strlen(LATIN) + 1 && has((char *)f, "caf\xC3\xA9"));
    free(f);
    o = export_to(SH_ASSET_ENTITYDEF, "test/bin", "decl", "decl/bin.decl", 0, &ok);
    CHECK(!ok && has(o, "binary"));
    sh_iface_text_free(o);
}

static void check_folders(void)
{
    int ok;
    char *o = folder(SH_ASSET_MODEL, "models/test", "converted", "fold", NULL, &ok);
    CHECK(ok && jint(o, "total") == 3 && jint(o, "next") == 3 && jint(o, "exported") == 2 && jint(o, "skipped") == 1 && jint(o, "failed") == 0);
    CHECK(has(o, "{\"name\":\"models/test/empty.lwo\",\"skipped\":true,\"why\":\"This is an empty placeholder row"));
    sh_iface_text_free(o);
    CHECK(out_exists("fold/models/test/box.lwo.glb") && out_exists("fold/models/test/box.md6.glb"));

    o = folder(SH_ASSET_MODEL, "models/test", "raw", "foldraw", NULL, &ok);
    CHECK(ok && jint(o, "exported") == 2 && jint(o, "skipped") == 1);
    sh_iface_text_free(o);
    CHECK(out_exists("foldraw/models/test/box.lwo") && out_exists("foldraw/models/test/box.md6.decl"));

    /* Traversal in a canonical name stays inside the chosen folder; reserved device names are renamed. */
    o = folder(SH_ASSET_ENTITYDEF, "", "converted", "defs", NULL, &ok);
    CHECK(ok && jint(o, "total") == 4 && jint(o, "exported") == 4 && jint(o, "failed") == 0);
    sh_iface_text_free(o);
    CHECK(out_exists("defs/evil/escape.decl") && out_exists("defs/test/latin.decl") && out_exists("defs/test/aux_.decl") &&
          out_exists("defs/test/bin.decl"));
    {
        wchar_t p[MAX_PATH * 2];
        _snwprintf_s(p, MAX_PATH * 2, _TRUNCATE, L"%ls\\..\\evil", g_out);
        CHECK(GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES);
        _snwprintf_s(p, MAX_PATH * 2, _TRUNCATE, L"%ls\\evil", g_out);
        CHECK(GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES);
    }

    /* Slices, an explicit list, refusals. */
    o = folder(SH_ASSET_ENTITYDEF, "", "raw", "slice", "\"start\":1,\"count\":2", &ok);
    CHECK(ok && jint(o, "total") == 4 && jint(o, "start") == 1 && jint(o, "next") == 3 && jint(o, "exported") == 2);
    sh_iface_text_free(o);
    o = folder(SH_ASSET_MODEL, "models/test", "converted", "list", "\"names\":[\"models/test/box.lwo\",\"models/test/nope.lwo\",\"maps/test/_combo/floor.bmodel\"]", &ok);
    CHECK(ok && jint(o, "total") == 3 && jint(o, "exported") == 1 && jint(o, "failed") == 2);
    CHECK(has(o, "{\"name\":\"models/test/nope.lwo\",\"skipped\":false,\"why\":\"This asset is not in the game's files.\"}"));
    CHECK(has(o, "\"name\":\"maps/test/_combo/floor.bmodel\",\"skipped\":false,\"why\":\"This asset is not in the game's files.\"") ||
          has(o, "\"name\":\"maps/test/_combo/floor.bmodel\",\"skipped\":false,\"why\":\"This asset is not in the chosen folder.\""));
    sh_iface_text_free(o);
    o = folder(SH_ASSET_MODEL, "../models", "raw", "bad", NULL, &ok);
    CHECK(!ok && has(o, "cannot be exported"));
    sh_iface_text_free(o);
    o = xcall(SH_ASSETS_EXPORT_FOLDER, SH_ASSET_MODEL, "models/test", "raw", "{\"dir\":\"C:/x/../y\"}", &ok);
    CHECK(!ok && has(o, "not a place"));
    sh_iface_text_free(o);
    o = xcall(SH_ASSETS_EXPORT_FOLDER, SH_ASSET_MODEL, "models/test", "zip", "{\"dir\":\"C:/x\"}", &ok);
    CHECK(!ok);
    sh_iface_text_free(o);
}

static void check_light_thumbnail(void)
{
    char img[256];
    const char *why = NULL;
    static const char *D = "{\nlightprojectmap\t\"borderClamp uncompressed lights/biground1\"\nlightfalloffmap\t\"makeIntensity lights/squarelight1a\"\n}\n";
    CHECK(decl_find_image(D, strlen(D), img, sizeof img) && !strcmp(img, "lights/biground1"));
    g_pub_w = g_pub_h = 0; g_pub_px = 0;
    CHECK(sh_imgpreview_produce("lights/test_flicker", 1, &why) == SH_PREVIEW_PUBLISHED);
    CHECK(g_pub_w == 8 && g_pub_h == 8 && g_pub_px == (200u | 200u << 8 | 200u << 16));
}

/* ===================================================================================== synthetic sound */

static void check_sound(void)
{
    int ok;
    size_t n;
    unsigned ch = 0, rate = 0;
    const unsigned char *data;
    size_t dl;
    char *o = plan(SH_ASSET_SOUND, "play_test_sound", "wav", &ok);
    CHECK(ok && has(o, "\"fileName\":\"Play_Test_Sound_01_12289.wav\""));
    sh_iface_text_free(o);
    o = plan(SH_ASSET_SOUND, "play_single", "wav", &ok);
    CHECK(ok && has(o, "\"fileName\":\"play_single.wav\""));
    sh_iface_text_free(o);

    o = export_to(SH_ASSET_SOUND, "play_single", "wav", "snd/play_single.wav", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    unsigned char *f = read_out("snd/play_single.wav", &n);
    CHECK(f && wav_parse(f, n, &ch, &rate, &data, &dl) && ch == 1 && rate == 48000 && dl == 128 * 2);
    /* Bit-exact with the audio stage's own preview decode of the same media. */
    {
        sh_assets_call call;
        memset(&call, 0, sizeof call);
        call.op = SH_ASSETS_INSPECT; call.kind = SH_ASSET_SOUND; call.name = "play_single"; call.stage = "audio"; call.action = "waveform";
        ok = sh_assets_slot(NULL, &call);
        const char *u = call.out ? strstr(call.out, "base64,") : NULL;
        if (ok && u && f) {
            static const char *A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            unsigned char *pv = (unsigned char *)malloc(strlen(u));
            size_t pn = 0;
            unsigned acc = 0;
            int bits = 0;
            for (u += 7; *u && *u != '"' && *u != '='; u++) {
                const char *k = strchr(A, *u);
                if (!k) break;
                acc = acc << 6 | (unsigned)(k - A); bits += 6;
                if (bits >= 8) { bits -= 8; pv[pn++] = (unsigned char)(acc >> bits); }
            }
            unsigned pch = 0, prate = 0;
            const unsigned char *pd;
            size_t pdl;
            CHECK(wav_parse(pv, pn, &pch, &prate, &pd, &pdl) && pch == 1 && prate == 48000 && pdl == dl && !memcmp(pd, data, dl));
            free(pv);
        } else CHECK(!"preview waveform");
        sh_iface_text_free(call.out);
    }
    free(f);

    /* Every variant, named by event, index and media id, at its own rate and channel count. */
    o = export_to(SH_ASSET_SOUND, "play_test_sound", "wav_all", "snd/all", 0, &ok);
    CHECK(ok && jint(o, "count") == 2);
    sh_iface_text_free(o);
    f = read_out("snd/all/Play_Test_Sound_01_12289.wav", &n);
    CHECK(f && wav_parse(f, n, &ch, &rate, &data, &dl) && ch == 1 && rate == 48000 && dl == 128 * 2);
    free(f);
    f = read_out("snd/all/Play_Test_Sound_02_12290.wav", &n);
    CHECK(f && wav_parse(f, n, &ch, &rate, &data, &dl) && ch == 2 && rate == 44100 && dl == 192 * 4);
    free(f);

    /* Long media stays whole at its own rate (the preview halves it to fit 4 MiB). */
    o = export_to(SH_ASSET_SOUND, "play_long", "wav", "snd/long.wav", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("snd/long.wav", &n);
    CHECK(f && wav_parse(f, n, &ch, &rate, &data, &dl) && ch == 1 && rate == 48000 && dl == 2560000u * 2u);
    free(f);

    /* The stored .wem, byte for byte. */
    buf_t wem = {0};
    ima_wem(&wem, 1, 48000, 2);
    o = export_to(SH_ASSET_SOUND, "play_single", "raw", "snd/play_single.wem", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("snd/play_single.wem", &n);
    CHECK(f && n == wem.n && !memcmp(f, wem.p, n));
    free(f); free(wem.p);
    o = export_to(SH_ASSET_SOUND, "play_test_sound", "wav", "snd/v2.wav", 1, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("snd/v2.wav", &n);
    CHECK(f && wav_parse(f, n, &ch, &rate, &data, &dl) && ch == 2);
    free(f);
    o = export_to(SH_ASSET_SOUND, "play_silent", "wav", "snd/silent.wav", 0, &ok);
    CHECK(!ok && o && o[0]);
    sh_iface_text_free(o);
}

/* ===================================================================================== installed archives */

static void check_installed(const char *doom)
{
    wchar_t probe[MAX_PATH];
    int ok;
    size_t n, bl;
    const unsigned char *bin;
    char *o, *js;
    unsigned char *f;
    _snwprintf_s(g_root, MAX_PATH, _TRUNCATE, L"%hs", doom);
    _snwprintf_s(probe, MAX_PATH, _TRUNCATE, L"%ls\\base\\snap_gameresources.pindex", g_root);
    if (GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES) { printf("installed archives: skipped (no .pindex under %s)\n", doom); return; }
    sh_imgpreview_shutdown();

    /* The module merges two patches with the same material. Two of its 2,247
     * console triangles have zero area. The techbox has no degenerate faces. */
    static const char *ROOM = "maps/modules/palettes/mega_blessed/industrial_ms7/s_ind_e1m1_armor_room.bmodel";
    static const char *CAP = "models/snapmaps/door_caps/cap_02.lwo";
    o = export_to(SH_ASSET_MODULE, ROOM, "glb", "doom/room.glb", 0, &ok);
    CHECK(ok); sh_iface_text_free(o);
    o = export_to(SH_ASSET_MODULE, ROOM, "obj", "doom/room", 0, &ok);
    CHECK(ok); sh_iface_text_free(o);
    check_mesh_pair("doom/room.glb", "doom/room/s_ind_e1m1_armor_room.obj", 0,
                    "models/mapobjects/ca/ca_mp_graphite_consols/ca_mp_graphite_console_center", 2245);
    o = export_to(SH_ASSET_MODEL, CAP, "glb", "doom/cap.glb", 0, &ok);
    CHECK(ok); sh_iface_text_free(o);
    o = export_to(SH_ASSET_MODEL, CAP, "obj", "doom/cap", 0, &ok);
    CHECK(ok); sh_iface_text_free(o);
    check_mesh_pair("doom/cap.glb", "doom/cap/cap_02.obj", 0, "models/mapobjects/bluecollar/props/techbox_02", 1048);

    /* The imp: canonical md6Def, mesh, skeleton, surface, material, joint and attach-tag names. */
    static const char *IMP = "zion/characters/monsters/imp/base/imp.md6";
    o = export_to(SH_ASSET_MODEL, IMP, "glb", "doom/imp.glb", 0, &ok);
    CHECK(ok);
    if (!ok) fprintf(stderr, "imp glb: %s\n", o ? o : "(null)");
    sh_iface_text_free(o);
    f = read_out("doom/imp.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js != NULL);
    CHECK(has(js, "\"nodes\":[{\"name\":\"zion/characters/monsters/imp/base/imp.md6\""));
    CHECK(has(js, "\"doomMesh\":\"md6/characters/monsters/imp/base/assets/mesh/imp.md6mesh\""));
    CHECK(has(js, "\"skins\":[{\"name\":\"md6/characters/monsters/imp/base/assets/mesh/imp.md6skl\""));
    CHECK(has(js, "\"count\":79,\"type\":\"MAT4\""));
    CHECK(has(js, "{\"name\":\"righthandindex1\",\"translation\""));
    CHECK(has(js, "{\"name\":\"right_hand\",\"translation\"") && has(js, "\"doomAttachTag\":true,\"joint\":\"righthandindex1\""));
    CHECK(has(js, "{\"name\":\"models/monsters/imp/imp\""));
    check_opaque(js);
    CHECK(has(js, "\"animations\":["));
    {
        /* surface and material names as written */
        unsigned surfaces = 0;
        printf("installed imp.glb: %zu bytes; surfaces:", n);
        const char *m = js ? strstr(js, "\"meshes\":[") : NULL;
        for (const char *q = m; q && (q = strstr(q, "{\"name\":\"")) && q < strstr(m, "\"materials\":["); q += 9) {
            const char *e = strchr(q + 9, '"');
            if (strncmp(e, "\",\"primitives\"", 14) == 0) { printf(" %.*s", (int)(e - q - 9), q + 9); surfaces++; }
        }
        printf(" (%u)\n", surfaces);
        CHECK(surfaces >= 2);
    }
    free(js); free(f);
    {
        /* The joint tree's bind pose (local TRS composed) agrees with the skeleton's stored world matrices. */
        sh_export_model m;
        char why[256];
        CHECK(sh_asset_model_export(SH_ASSET_MODEL, IMP, &m, why, sizeof why) == 1);
        double worst = 0;
        double *w = (double *)calloc(m.nj ? m.nj : 1, 12 * sizeof(double));
        for (unsigned j = 0; j < m.nj; j++) {
            const float *q = m.jq + j * 4, *s = m.js + j * 3, *t = m.jt + j * 3;
            double l = sqrt((double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3]);
            double x = q[0] / l, y = q[1] / l, z = q[2] / l, ww = q[3] / l;
            double r[9] = { 1 - 2 * (y * y + z * z), 2 * (x * y - z * ww), 2 * (x * z + y * ww),
                            2 * (x * y + z * ww), 1 - 2 * (x * x + z * z), 2 * (y * z - x * ww),
                            2 * (x * z - y * ww), 2 * (y * z + x * ww), 1 - 2 * (x * x + y * y) };
            double loc[12];
            for (int a = 0; a < 3; a++) { for (int b = 0; b < 3; b++) loc[a * 4 + b] = r[a * 3 + b] * s[b]; loc[a * 4 + 3] = t[a]; }
            int p = m.parent[j];
            if (p >= 0 && (unsigned)p < j) {
                for (int a = 0; a < 3; a++) for (int b = 0; b < 4; b++) {
                    double v = w[p * 12 + a * 4] * loc[b] + w[p * 12 + a * 4 + 1] * loc[4 + b] + w[p * 12 + a * 4 + 2] * loc[8 + b];
                    if (b == 3) v += w[p * 12 + a * 4 + 3];
                    w[j * 12 + a * 4 + b] = v;
                }
            } else memcpy(w + j * 12, loc, sizeof loc);
            for (int k = 0; k < 12; k++) { double d = fabs(w[j * 12 + k] - m.jworld[j * 12 + k]); if (d > worst) worst = d; }
        }
        printf("installed imp bind pose: %u joints, %u attach tags, local chain vs stored world max diff %.6f\n", m.nj, m.ntags, worst);
        CHECK(m.nj == 79 && worst < 0.01);
        free(w);
        sh_asset_model_export_free(&m);
    }
    o = export_to(SH_ASSET_MODEL, IMP, "obj", "doom/imp_obj", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("doom/imp_obj/imp.obj", &n);
    CHECK(has((char *)f, "o md6/characters/monsters/imp/base/assets/mesh/imp.md6mesh\n") && has((char *)f, "\nusemtl models/monsters/imp/imp\n"));
    free(f);
    f = read_out("doom/imp_obj/imp.mtl", &n);
    CHECK(has((char *)f, "newmtl models/monsters/imp/imp\n"));
    free(f);

    /* A static .lwo: surfaces by material. */
    static const char *LWO = "models/effects/misc/light_shaft_turbine.lwo";
    o = export_to(SH_ASSET_MODEL, LWO, "glb", "doom/turbine.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("doom/turbine.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "\"nodes\":[{\"name\":\"models/effects/misc/light_shaft_turbine.lwo\"") && has(js, "\"materials\":[{\"name\":\""));
    if (js) { const char *m = strstr(js, "\"materials\":[{\"name\":\""); if (m) printf("installed turbine.glb: %zu bytes, first material %.60s\n", n, m + 22); }
    free(js); free(f);
    o = export_to(SH_ASSET_MODEL, LWO, "obj", "doom/turbine_obj", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("doom/turbine_obj/light_shaft_turbine.obj", &n);
    CHECK(has((char *)f, "o models/effects/misc/light_shaft_turbine.lwo\n") && has((char *)f, "\nusemtl "));
    free(f);
    o = export_to(SH_ASSET_CLIPMODEL, LWO, "glb", "doom/turbine_cm.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("doom/turbine_cm.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "\"mode\":4") && has(js, "\"NORMAL\":1"));
    free(js); free(f);

    /* Standalone animation GLB, cacodemon morph target GLB, SnapMap module VMTR split GLB, and whole-map _world.bmodel GLB. */
    o = export_to(SH_ASSET_ANIMATION, "md6/characters/monsters/imp/base/motion/combat/leapattack.md6anim", "glb", "doom/leap.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("doom/leap.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "\"animations\":[") && has(js, "leapattack.md6anim"));
    printf("installed leapattack.glb: %zu bytes\n", n);
    free(js); free(f);

    o = export_to(SH_ASSET_MODEL, "zion/characters/monsters/cacodemon/base/cacodemon.md6", "glb", "doom/caco.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("doom/caco.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "\"targets\":[{\"POSITION\":") && has(js, "\"openShape\"") && has(js, "\"animations\":["));
    printf("installed cacodemon.glb: %zu bytes (morph targets + animations)\n", n);
    free(js); free(f);

    o = export_to(SH_ASSET_MODULE, "maps/modules/palettes/mega_blessed/whitecollar/wc_90_incline.bmodel", "glb", "doom/wc90.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("doom/wc90.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && has(js, "textures/whitecollar/wc_panel_3") && !has(js, "mega.decl"));
    check_opaque(js);
    printf("installed wc_90_incline.glb: %zu bytes (VMTR patch split)\n", n);
    free(js); free(f);

    o = export_to(SH_ASSET_BMODEL, "maps/game/mp/mp_basin/mp_basin/_combo/_world.bmodel", "glb", "doom/mp_basin.glb", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("doom/mp_basin.glb", &n);
    js = f ? glb_parse(f, n, &bin, &bl) : NULL;
    CHECK(js && n > 10000000);
    check_opaque(js);
    printf("installed mp_basin.glb: %zu bytes (whole-map _world.bmodel)\n", n);
    free(js); free(f);

    /* A material, its albedo image, raw and PNG. */
    unsigned w, h;
    int ch;
    o = export_to(SH_ASSET_MATERIAL, "textures/effects/particles/gpu_debris", "png", "doom/gpu_debris.png", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("doom/gpu_debris.png", &n);
    unsigned char *px = f ? png_decode(f, n, &w, &h, &ch) : NULL;
    CHECK(px && w > 0 && h > 0 && ch == 4);
    printf("installed gpu_debris.png: %ux%u, %zu bytes\n", w, h, n);
    free(px); free(f);
    {
        sh_asset_channel_ref refs[8];
        int nr = sh_asset_material_channels(SH_ASSET_MATERIAL, "textures/effects/particles/gpu_debris", refs, 8, NULL);
        CHECK(nr > 0);
        if (nr > 0) {
            sh_imgpreview_record rec;
            CHECK(sh_imgpreview_lookup(SH_ASSET_IMAGE, refs[0].image, &rec));
            o = export_to(SH_ASSET_IMAGE, refs[0].image, "raw", "doom/albedo.bimage", 0, &ok);
            CHECK(ok);
            sh_iface_text_free(o);
            f = read_out("doom/albedo.bimage", &n);
            unsigned char *want = NULL;
            size_t wn = 0;
            CHECK(sh_imgpreview_read_record(SH_ASSET_IMAGE, refs[0].image, 1u << 28, NULL, &want, &wn) == SH_IMGPREVIEW_READ_OK);
            CHECK(f && want && n == wn && !memcmp(f, want, n) && !memcmp(f + 4, "\x07MIB", 4));
            free(f); free(want);
        }
    }
    o = export_to(SH_ASSET_MATERIAL, "models/monsters/imp/imp", "png", "doom/imp_vt.png", 0, &ok);
    CHECK(!ok && has(o, "virtual texture"));
    sh_iface_text_free(o);

    /* lights/biground1_flicker: a quoted map value with sampler words, a BC4 image. */
    {
        char img[256];
        unsigned char *b = NULL, *rgba = NULL;
        size_t bn = 0;
        unsigned fmt = 0, iw = 0, ih = 0;
        const char *why = NULL;
        CHECK(sh_asset_light_image(SH_ASSET_LIGHT, "lights/biground1_flicker", img, sizeof img));
        CHECK(sh_imgpreview_read_record(SH_ASSET_IMAGE, img, 1u << 26, NULL, &b, &bn) == SH_IMGPREVIEW_READ_OK ||
              sh_imgpreview_read_record(SH_ASSET_LIGHTATLAS, img, 1u << 26, NULL, &b, &bn) == SH_IMGPREVIEW_READ_OK);
        CHECK(b && sh_asset_bimage_rgba(b, bn, &rgba, &iw, &ih, &fmt) == 1);
        printf("installed lights/biground1_flicker: image %s, format %u, %ux%u\n", img, fmt, iw, ih);
        CHECK(fmt == 24);
        free(b); free(rgba);
        g_pub_w = 0;
        CHECK(sh_imgpreview_produce("lights/biground1_flicker", 7, &why) == SH_PREVIEW_PUBLISHED && g_pub_w > 0);
        o = export_to(SH_ASSET_LIGHT, "lights/biground1_flicker", "png", "doom/biground1_flicker.png", 0, &ok);
        CHECK(ok);
        sh_iface_text_free(o);
        f = read_out("doom/biground1_flicker.png", &n);
        px = f ? png_decode(f, n, &w, &h, &ch) : NULL;
        CHECK(px && w == iw && h == ih && px[0] == px[1] && px[1] == px[2]);
        free(px); free(f);
    }

    /* A Wwise sound: full PCM16, every variant, the stored .wem. */
    static const char *SND = "Play_gl_smoke_recharged_alert";
    o = plan(SH_ASSET_SOUND, SND, "wav", &ok);
    CHECK(ok);
    printf("installed sound plan: %s\n", o ? o : "(null)");
    sh_iface_text_free(o);
    o = export_to(SH_ASSET_SOUND, SND, "wav", "doom/sound.wav", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    {
        unsigned sch = 0, srate = 0;
        const unsigned char *d;
        size_t dl;
        f = read_out("doom/sound.wav", &n);
        CHECK(f && wav_parse(f, n, &sch, &srate, &d, &dl) && sch >= 1 && srate >= 8000 && dl > 0);
        printf("installed %s.wav: %u ch, %u Hz, %.2f s\n", SND, sch, srate, sch && srate ? (double)dl / (2.0 * sch * srate) : 0.0);
        free(f);
    }
    o = export_to(SH_ASSET_SOUND, SND, "wav_all", "doom/sound_all", 0, &ok);
    CHECK(ok && jint(o, "count") >= 1);
    sh_iface_text_free(o);
    o = export_to(SH_ASSET_SOUND, SND, "raw", "doom/sound.wem", 0, &ok);
    CHECK(ok);
    sh_iface_text_free(o);
    f = read_out("doom/sound.wem", &n);
    CHECK(f && n > 12 && !memcmp(f, "RIFF", 4) && !memcmp(f + 8, "WAVE", 4));
    free(f);

    /* Folder batches keep the canonical tree. */
    o = folder(SH_ASSET_MODEL, "models/effects/misc", "converted", "doom/fold", "\"start\":0,\"count\":6", &ok);
    CHECK(ok && jint(o, "total") > 6 && jint(o, "next") == 6 && jint(o, "exported") + jint(o, "skipped") + jint(o, "failed") == 6);
    printf("installed folder models/effects/misc (converted, first 6 of %lld): %lld exported, %lld skipped, %lld failed\n",
           jint(o, "total"), jint(o, "exported"), jint(o, "skipped"), jint(o, "failed"));
    CHECK(jint(o, "exported") >= 1);
    sh_iface_text_free(o);
    o = folder(SH_ASSET_MODEL, "models/effects/misc", "raw", "doom/foldraw", "\"start\":0,\"count\":6", &ok);
    CHECK(ok && jint(o, "exported") >= 1);
    sh_iface_text_free(o);
    {
        wchar_t pat[MAX_PATH * 2];
        WIN32_FIND_DATAW fd;
        unsigned glbs = 0;
        out_path("doom/fold/models/effects/misc/*.glb", pat, MAX_PATH * 2);
        HANDLE fh = FindFirstFileW(pat, &fd);
        if (fh != INVALID_HANDLE_VALUE) { do glbs++; while (FindNextFileW(fh, &fd)); FindClose(fh); }
        CHECK(glbs >= 1);
    }
    o = folder(SH_ASSET_MATERIAL, "textures/effects/particles", "converted", "doom/foldmat", "\"start\":0,\"count\":4", &ok);
    CHECK(ok && jint(o, "exported") >= 1);
    sh_iface_text_free(o);

    /* A sweep: every 150th listed model, module and clip model exports to GLB or says why; nothing faults. */
    static const int KINDS[] = { SH_ASSET_MODEL, SH_ASSET_MODULE, SH_ASSET_CLIPMODEL, SH_ASSET_SKELETON };
    for (int k = 0; k < 4; k++) {
        char *list = sh_imgpreview_list(KINDS[k]);
        unsigned i = 0, tried = 0, done = 0, faulted = 0, nwhy = 0, why_n[8] = {0};
        char why_s[8][160];
        for (char *line = list; line && *line; i++) {
            char *end = strchr(line, '\n');
            if (end) *end = 0;
            if (i % 150 == 0) {
                tried++;
                o = export_to(KINDS[k], line, "glb", "doom/sweep.glb", 0, &ok);
                if (ok) done++;
                else if (has(o, "failed while reading")) { faulted++; fprintf(stderr, "fault: %s\n", line); }
                else {   /* tally the plain sentences the refusals give */
                    const char *w = o ? o : "(none)";
                    unsigned j = 0;
                    while (j < nwhy && strncmp(why_s[j], w, sizeof why_s[j] - 1) != 0) j++;
                    if (j == nwhy && nwhy < 8) strncpy_s(why_s[nwhy++], sizeof why_s[0], w, _TRUNCATE);
                    if (j < nwhy) why_n[j]++;
                }
                sh_iface_text_free(o);
            }
            if (!end) break;
            line = end + 1;
        }
        printf("installed GLB sweep kind %d: %u of %u exported, %u faulted\n", KINDS[k], done, tried, faulted);
        for (unsigned j = 0; j < nwhy; j++) printf("  refused x%u: %s\n", why_n[j], why_s[j]);
        CHECK(faulted == 0 && done > 0);
        for (unsigned j = 0; j < nwhy; j++) CHECK(!has(why_s[j], "cannot read"));   /* every refusal names a real cause */
        sh_iface_text_free(list);
    }
    sh_imgpreview_shutdown();
}

/* ===================================================================================== main */

/* Deletes a folder this test made, depth first. */
static void remove_tree(const wchar_t *dir)
{
    wchar_t pat[MAX_PATH * 2], p[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    _snwprintf_s(pat, MAX_PATH * 2, _TRUNCATE, L"%ls\\*", dir);
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            _snwprintf_s(p, MAX_PATH * 2, _TRUNCATE, L"%ls\\%ls", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(p); else DeleteFileW(p);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

int main(int argc, char **argv)
{
    wchar_t tmp[MAX_PATH], top[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf_s(top, MAX_PATH, _TRUNCATE, L"%lsaexp-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(top, NULL);
    _snwprintf_s(a, MAX_PATH, _TRUNCATE, L"%ls\\models", top);
    _snwprintf_s(b, MAX_PATH, _TRUNCATE, L"%ls\\sound", top);
    _snwprintf_s(g_out, MAX_PATH, _TRUNCATE, L"%ls\\out", top);
    CreateDirectoryW(a, NULL); CreateDirectoryW(b, NULL); CreateDirectoryW(g_out, NULL);
    WideCharToMultiByte(CP_UTF8, 0, g_out, -1, g_out8, sizeof g_out8, NULL, NULL);
    for (char *c = g_out8; *c; c++) if (*c == '\\') *c = '/';

    setvbuf(stdout, NULL, _IONBF, 0);
    check_relpath();

    wcscpy_s(g_root, MAX_PATH, a);
    {
        wchar_t p[MAX_PATH];
        _snwprintf_s(p, MAX_PATH, _TRUNCATE, L"%ls\\base", g_root);
        CreateDirectoryW(p, NULL);
    }
    write_model_fixtures();
    check_plans();
    check_glb();
    check_model_maps();
    check_large_glb();
    check_export_progress();
    check_obj();
    check_mesh_pair("single/box.glb", "objdir/box.lwo.obj", 0, NULL, 2);
    check_mesh_pair("single/vcol.glb", "objcolor/vcol.obj", 0, NULL, 1);
    check_mesh_pair("single/pages_tri.glb", "objpages/_world.obj", 0, NULL, 0);
    check_mesh_pair("single/rig.glb", "objrig/rig.obj", 1, NULL, 1);
    check_png();
    check_vt();
    check_raw_decl();
    check_folders();
    check_light_thumbnail();
    sh_imgpreview_shutdown();

    wcscpy_s(g_root, MAX_PATH, b);
    make_install();
    check_sound();
    remove_install();
    sh_imgpreview_shutdown();

    for (int i = 1; i < argc; ++i)
        if (strncmp(argv[i], "doom=", 5) == 0) check_installed(argv[i] + 5);
        else if (strcmp(argv[i], "nodoom") == 0) printf("installed archives: skipped (no -Doom)\n");

    remove_tree(top);
    free(g_res.p); free(g_lwo.p); free(g_mesh.p); free(g_skl.p);
    if (failures) { fprintf(stderr, "asset_export_test: %d failure(s)\n", failures); return 1; }
    puts("asset_export_test: OK");
    return 0;
}
