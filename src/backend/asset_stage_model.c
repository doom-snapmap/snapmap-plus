/* Asset Workbench model stage (Track 2): static and skinned geometry, skeletons, attach tags, clips and the
 * pictures a model's surfaces carry, decoded from the installed archives for the page's 3D sandbox.
 *
 *   mesh          the selection as drawable data: .lwo/.bmodel/module surfaces, particle point meshes, an md6Def's
 *                 skinned md6mesh with its skeleton, attach tags, skins and paired collision, a clip model's
 *                 wireframe, a skins decl's remap pairs, a skeleton, or a clip's header and its rig.
 *   anims         the clips and skin variants that fit the selection.
 *   pose          joint world transforms for a window of clip frames (or the bind pose).
 *   material_tex  one material's (or image's) picture as a small PNG data URI.
 *
 * Every read is bounded, read-only and owns its buffers; nothing here touches the engine. Formats follow the
 * maintained readers: prefabpreview.c (bmodel, md6mesh), src/md6_codec.py (md6mesh, md6skl),
 * doomforge/doom2016/anim (md6anim R1, msb_stored contiguous keys) and the BCM8 clip-model layout. */

#include <windows.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "archive_index.h"
#include "decl_tree.h"
#include "asset_inspect.h"
#include "asset_export.h"
#include "asset_stage_model.h"
#include "bcn.h"
#include "vt_channel.h"

/* ---- Budgets ---- */
#define MS_BMODEL_READ_MAX (512u * 1024u * 1024u) /* whole-map _world.bmodel records (up to ~380 MiB) */
#define MS_MAX_VERTS      12000000u   /* source vertices read for one model (largest _world.bmodel is ~7.4M) */
#define MS_MAX_INDICES    36000000u   /* source indices read for one model (blood_keep is 24.1M) */
#define MS_MAX_SURFACES   65536u
#define MS_TRI_BUDGET     400000u     /* triangles sent to the page; larger models are clustered */
#define MS_MAX_EDGES      400000u     /* clip-model wireframe edges */
#define MS_MAX_JOINTS     1024u
#define MS_MAX_CLIPS      2000u
#define MS_MAX_TAGS       512u
#define MS_MAX_VARIANTS   64u
#define MS_MAX_PAIRS      512u
#define MS_MAX_EXPORT_ANIMS 16u       /* max clips embedded in one md6Def GLB export */
#define MS_POSE_FRAMES    240u        /* frames one pose request returns */
#define MS_POSE_CELLS     200000u     /* joints x frames per pose request */
#define MS_TEX_DEFAULT    256u
#define MS_NAME           256u

/* ---- Small readers over one owned buffer ---- */
typedef struct mr { const unsigned char *p; size_t n, at; } mr;

static uint32_t be32(const unsigned char *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint32_t le32(const unsigned char *p) { return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0]; }
static unsigned be16(const unsigned char *p) { return ((unsigned)p[0] << 8) | p[1]; }
static float bef(const unsigned char *p) { uint32_t u = be32(p); float f; memcpy(&f, &u, 4); return f; }

static int mr_take(mr *r, size_t n, const unsigned char **out)
{
    if (r->at > r->n || r->n - r->at < n) return 0;
    if (out) *out = r->p + r->at;
    r->at += n;
    return 1;
}
static int mr_u8(mr *r, unsigned *v) { const unsigned char *p; if (!mr_take(r, 1, &p)) return 0; *v = p[0]; return 1; }
static int mr_u16(mr *r, unsigned *v) { const unsigned char *p; if (!mr_take(r, 2, &p)) return 0; *v = be16(p); return 1; }
static int mr_u32(mr *r, uint32_t *v) { const unsigned char *p; if (!mr_take(r, 4, &p)) return 0; *v = be32(p); return 1; }
/* idStr: little-endian u32 length, then the bytes. */
static int mr_idstr(mr *r, const unsigned char **s, uint32_t *n)
{
    const unsigned char *p;
    if (!mr_take(r, 4, &p)) return 0;
    uint32_t len = le32(p);
    if (len > 65536u || !mr_take(r, len, s)) return 0;
    if (n) *n = len;
    return 1;
}
static void copy_str(char *dst, size_t cap, const unsigned char *s, size_t n)
{
    if (!cap) return;
    if (n >= cap) n = cap - 1;
    if (n && s) memcpy(dst, s, n);
    dst[n] = 0;
}
static int ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && _stricmp(s + a - b, suffix) == 0;
}
static int finite3(float x, float y, float z) { return isfinite(x) && isfinite(y) && isfinite(z); }

/* ---- JSON output ---- */
static void j_key(sh_text_buf *o, const char *k) { sh_asset_json_key(o, k, 1); }
static void j_str(sh_text_buf *o, const char *k, const char *v) { j_key(o, k); sh_asset_json_string(o, v ? v : ""); }
static void j_bool(sh_text_buf *o, const char *k, int v) { j_key(o, k); sh_text_append_str(o, v ? "true" : "false"); }
static void j_int(sh_text_buf *o, const char *k, long long v)
{
    char b[32];
    _snprintf_s(b, sizeof b, _TRUNCATE, "%lld", v);
    j_key(o, k); sh_text_append_str(o, b);
}
static void j_num(sh_text_buf *o, double v)
{
    char b[40];
    if (!isfinite(v)) v = 0.0;
    _snprintf_s(b, sizeof b, _TRUNCATE, "%.6g", v);
    sh_text_append_str(o, b);
}
static void j_nums(sh_text_buf *o, const char *k, const float *v, int n)
{
    j_key(o, k); sh_text_append(o, "[", 1);
    for (int i = 0; i < n; ++i) { if (i) sh_text_append(o, ",", 1); j_num(o, v[i]); }
    sh_text_append(o, "]", 1);
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static void b64_raw(sh_text_buf *o, const void *data, size_t n)
{
    const unsigned char *s = (const unsigned char *)data;
    char buf[4096];
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        unsigned a = s[i], b = i + 1 < n ? s[i + 1] : 0, c = i + 2 < n ? s[i + 2] : 0;
        buf[k++] = B64[a >> 2];
        buf[k++] = B64[((a & 3) << 4) | (b >> 4)];
        buf[k++] = i + 1 < n ? B64[((b & 15) << 2) | (c >> 6)] : '=';
        buf[k++] = i + 2 < n ? B64[c & 63] : '=';
        if (k >= sizeof buf - 4) { sh_text_append(o, buf, k); k = 0; }
    }
    if (k) sh_text_append(o, buf, k);
}
/* "key":"<base64>" of little-endian array data (the page reads it into typed arrays). */
static void j_b64(sh_text_buf *o, const char *k, const void *data, size_t n)
{
    j_key(o, k);
    sh_text_append(o, "\"", 1);
    if (n) b64_raw(o, data, n);
    sh_text_append(o, "\"", 1);
}

/* ---- Reads ---- */
static int read_kind(int kind, const char *name, size_t max, sh_imgpreview_record *rec,
                     unsigned char **bytes, size_t *len)
{
    *bytes = NULL; *len = 0;
    if (!name || !name[0]) return 0;
    return sh_asset_record(kind, name, max, rec, bytes, len) == SH_IMGPREVIEW_READ_OK;
}

/* ===================================================================================== decl lexer */
typedef enum { TK_END, TK_OPEN, TK_CLOSE, TK_LPAR, TK_RPAR, TK_STR, TK_WORD, TK_PUNCT } tk_kind;
typedef struct tk { tk_kind k; const char *s; size_t n; } tk;
typedef struct lx { const char *p; size_t n, at; } lx;

static int lx_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static tk lx_next(lx *l)
{
    tk t = { TK_END, NULL, 0 };
    for (;;) {
        while (l->at < l->n && lx_space(l->p[l->at])) l->at++;
        if (l->at + 1 < l->n && l->p[l->at] == '/' && l->p[l->at + 1] == '/') {
            while (l->at < l->n && l->p[l->at] != '\n') l->at++;
            continue;
        }
        if (l->at + 1 < l->n && l->p[l->at] == '/' && l->p[l->at + 1] == '*') {
            l->at += 2;
            while (l->at + 1 < l->n && !(l->p[l->at] == '*' && l->p[l->at + 1] == '/')) l->at++;
            l->at = l->at + 2 <= l->n ? l->at + 2 : l->n;
            continue;
        }
        break;
    }
    if (l->at >= l->n) return t;
    char c = l->p[l->at];
    t.s = l->p + l->at;
    if (c == '{') { t.k = TK_OPEN; t.n = 1; l->at++; return t; }
    if (c == '}') { t.k = TK_CLOSE; t.n = 1; l->at++; return t; }
    if (c == '(') { t.k = TK_LPAR; t.n = 1; l->at++; return t; }
    if (c == ')') { t.k = TK_RPAR; t.n = 1; l->at++; return t; }
    if (c == '=' || c == ';' || c == ',') { t.k = TK_PUNCT; t.n = 1; l->at++; return t; }
    if (c == '"') {
        size_t s = ++l->at;
        while (l->at < l->n && l->p[l->at] != '"') { if (l->p[l->at] == '\\' && l->at + 1 < l->n) l->at++; l->at++; }
        t.k = TK_STR; t.s = l->p + s; t.n = l->at - s;
        if (l->at < l->n) l->at++;
        return t;
    }
    size_t s = l->at;
    while (l->at < l->n && !lx_space(l->p[l->at]) && !strchr("{}()=;,\"", l->p[l->at])) l->at++;
    t.k = TK_WORD; t.s = l->p + s; t.n = l->at - s;
    return t;
}
static int tk_is(const tk *t, const char *w)
{
    size_t n = strlen(w);
    return (t->k == TK_WORD || t->k == TK_STR) && t->n == n && _strnicmp(t->s, w, n) == 0;
}
static int tk_number(const tk *t, float *v)
{
    char b[48];
    if (t->k != TK_WORD || !t->n || t->n >= sizeof b) return 0;
    memcpy(b, t->s, t->n); b[t->n] = 0;
    char *e = NULL;
    double d = strtod(b, &e);
    if (e == b) return 0;
    *v = (float)d;
    return 1;
}

/* A block-structured walk: each '{' opens a frame named by the word before it (and the string label, as in
 * prop "x" { ... } or Gore 3 { ... }). The visitor sees every token with the frame path. */
#define WK_DEPTH 16
typedef struct wk_frame { char name[64]; char label[MS_NAME]; } wk_frame;
typedef struct wk {
    wk_frame f[WK_DEPTH];
    int depth;          /* frames open; f[0] is the decl's outer brace */
    int overflow;       /* frames past WK_DEPTH */
} wk;

static int wk_at(const wk *w, int level, const char *name)
{
    return w->depth > level && _stricmp(w->f[level].name, name) == 0;
}

/* ===================================================================================== mesh builder */
typedef struct ms_surface {
    char name[96];
    char material[MS_NAME];
    uint32_t first, count;
    uint32_t vertex_base, vertex_count;
    int hidden;
    uint32_t blend_count, blend_vbase, blend_nv;
    float *blend_pos;   /* blend_count * blend_nv * 3 position deltas (shape-major) */
} ms_surface;
typedef struct ms_piece {
    float trans[3], rot[9], bounds[6];
    uint32_t hull_nv, hull_ni;
    int hull_prim;      /* 4 triangles, 1 lines, 0 none */
    float *hull_pos;
    uint32_t *hull_idx;
} ms_piece;
typedef struct ms_mesh {
    float *pos, *uv;
    unsigned char *nrm, *col, *wgt;
    uint16_t *jnt, *piece_id;
    uint32_t nv, vcap;
    uint32_t *idx;
    uint32_t ni, icap;
    ms_surface *surf;
    uint32_t ns, scap;
    char (*blend_names)[96];
    uint32_t nblends;
    ms_piece *pieces;
    uint32_t npieces;
    int skinned, points, clustered, has_vcol, want_vcol, want_piece_id;
    float bounds[6];
    int have_bounds;
    uint32_t hidden_surfaces, source_tris;
    int over;       /* a budget refused the model */
} ms_mesh;

static void ms_free(ms_mesh *m)
{
    for (uint32_t i = 0; i < m->ns; ++i) free(m->surf[i].blend_pos);
    for (uint32_t i = 0; i < m->npieces; ++i) { free(m->pieces[i].hull_pos); free(m->pieces[i].hull_idx); }
    free(m->pos); free(m->uv); free(m->nrm); free(m->col); free(m->wgt); free(m->jnt); free(m->piece_id);
    free(m->idx); free(m->surf); free(m->blend_names); free(m->pieces);
    memset(m, 0, sizeof *m);
}
static int grow(void **p, uint32_t *cap, uint32_t need, size_t elem, uint32_t limit)
{
    if (need <= *cap) return 1;
    if (need > limit) return 0;
    uint32_t c = *cap ? *cap : 1024u;
    while (c < need) c = c > limit / 2u ? limit : c * 2u;
    void *q = realloc(*p, (size_t)c * elem);
    if (!q) return 0;
    *p = q; *cap = c;
    return 1;
}
static int ms_reserve(ms_mesh *m, uint32_t addv, uint32_t addi)
{
    if (addv > MS_MAX_VERTS - m->nv || addi > MS_MAX_INDICES - m->ni) { m->over = 1; return 0; }
    uint32_t need = m->nv + addv, vc = m->vcap;
    if (need > vc) {
        uint32_t c = m->vcap;
        if (!grow((void **)&m->pos, &c, need, 12, MS_MAX_VERTS)) return 0;
        c = vc; if (!grow((void **)&m->uv, &c, need, 8, MS_MAX_VERTS)) return 0;
        c = vc; if (!grow((void **)&m->nrm, &c, need, 4, MS_MAX_VERTS)) return 0;
        if (m->want_vcol) {
            c = vc; if (!grow((void **)&m->col, &c, need, 4, MS_MAX_VERTS)) return 0;
        }
        if (m->want_piece_id) {
            c = vc; if (!grow((void **)&m->piece_id, &c, need, 2, MS_MAX_VERTS)) return 0;
        }
        if (m->skinned) {
            c = vc; if (!grow((void **)&m->wgt, &c, need, 4, MS_MAX_VERTS)) return 0;
            c = vc; if (!grow((void **)&m->jnt, &c, need, 8, MS_MAX_VERTS)) return 0;
        }
        m->vcap = c;
    }
    return grow((void **)&m->idx, &m->icap, m->ni + addi, 4, MS_MAX_INDICES);
}
static ms_surface *ms_add_surface(ms_mesh *m, const unsigned char *name, size_t nn, const unsigned char *mat, size_t mn)
{
    if (m->ns >= MS_MAX_SURFACES || !grow((void **)&m->surf, &m->scap, m->ns + 1u, sizeof(ms_surface), MS_MAX_SURFACES))
        return NULL;
    ms_surface *s = &m->surf[m->ns++];
    memset(s, 0, sizeof *s);
    copy_str(s->name, sizeof s->name, name, nn);
    copy_str(s->material, sizeof s->material, mat, mn);
    s->first = m->ni;
    return s;
}
static void ms_bound(ms_mesh *m, float x, float y, float z)
{
    if (!m->have_bounds) {
        m->bounds[0] = m->bounds[3] = x; m->bounds[1] = m->bounds[4] = y; m->bounds[2] = m->bounds[5] = z;
        m->have_bounds = 1;
        return;
    }
    if (x < m->bounds[0]) m->bounds[0] = x; if (x > m->bounds[3]) m->bounds[3] = x;
    if (y < m->bounds[1]) m->bounds[1] = y; if (y > m->bounds[4]) m->bounds[4] = y;
    if (z < m->bounds[2]) m->bounds[2] = z; if (z > m->bounds[5]) m->bounds[5] = z;
}

/* One 48-byte idDrawVert: BE xyz at 0, BE st at 0xC, normal bytes at 0x14 (b = (v + 1) * 127.5), tangent at
 * 0x18, color at 0x1C, vmtrTC (uv1) at 0x20, vmtrSB (patch_idx u16 + rect hints) at 0x28. A skinned vertex
 * keeps four palette-local joints in its color bytes and three packed weights: w1 = (byte 0x1B & 0x7f) / 254,
 * w2 = (byte 0x17 >> 4) / 45, w3 = (byte 0x17 & 15) / 60. */
static int ms_add_vertex_ex(ms_mesh *m, const unsigned char *v, const uint16_t *palette, unsigned palette_n,
                            uint32_t joint_offset, int use_uv1, int read_color)
{
    float x = bef(v), y = bef(v + 4), z = bef(v + 8);
    float s = bef(v + (use_uv1 ? 0x20 : 0x0C)), t = bef(v + (use_uv1 ? 0x24 : 0x10));
    if (!finite3(x, y, z)) return 0;
    if (!isfinite(s)) s = 0; if (!isfinite(t)) t = 0;
    uint32_t i = m->nv++;
    m->pos[i * 3] = x; m->pos[i * 3 + 1] = y; m->pos[i * 3 + 2] = z;
    m->uv[i * 2] = s; m->uv[i * 2 + 1] = t;
    m->nrm[i * 4] = v[0x14]; m->nrm[i * 4 + 1] = v[0x15]; m->nrm[i * 4 + 2] = v[0x16]; m->nrm[i * 4 + 3] = 0;
    if (read_color && m->col) {
        unsigned char r = v[0x1C], g = v[0x1D], b = v[0x1E], a = v[0x1F];
        m->col[i * 4] = r; m->col[i * 4 + 1] = g; m->col[i * 4 + 2] = b; m->col[i * 4 + 3] = a;
        if (!((r == 255 && g == 255 && b == 255 && a == 255) || (r == 0 && g == 0 && b == 0 && a == 0)))
            m->has_vcol = 1;
    }
    if (palette) {
        float w[4];
        w[1] = (float)(v[0x1B] & 0x7f) / 254.0f;
        w[2] = (float)(v[0x17] >> 4) / 45.0f;
        w[3] = (float)(v[0x17] & 15) / 60.0f;
        w[0] = 1.0f - w[1] - w[2] - w[3];
        unsigned sum = 0, big = 0;
        for (int k = 0; k < 4; ++k) {
            if (w[k] < 0) w[k] = 0;
            unsigned b = (unsigned)(w[k] * 255.0f + 0.5f);
            if (b > 255) b = 255;
            m->wgt[i * 4 + k] = (unsigned char)b;
            sum += b;
            if (b > m->wgt[i * 4 + big]) big = (unsigned)k;
            uint32_t slot = joint_offset + v[0x1C + k];
            m->jnt[i * 4 + k] = slot < palette_n ? palette[slot] : 0;
        }
        if (sum && sum != 255) {
            int fixed = (int)m->wgt[i * 4 + big] + (255 - (int)sum);
            m->wgt[i * 4 + big] = (unsigned char)(fixed < 0 ? 0 : fixed > 255 ? 255 : fixed);
        }
    }
    ms_bound(m, x, y, z);
    return 1;
}
static int ms_add_vertex(ms_mesh *m, const unsigned char *v, const uint16_t *palette, unsigned palette_n,
                         uint32_t joint_offset)
{
    return ms_add_vertex_ex(m, v, palette, palette_n, joint_offset, 0, !palette && m->want_vcol);
}

/* Vertex clustering for a model over the page's triangle budget: on a lattice over the bounds each vertex
 * maps to the first vertex of its (surface, cell) bucket (keeping that surface's UV, normal and skin so
 * material seams never bleed), collapsed triangles are dropped, and the lattice coarsens until the triangles
 * fit. Surfaces keep their order and their ranges, and compaction walks vertices in ascending index order
 * so d <= v strictly holds and no unvisited vertex is ever overwritten in place. */
static int ms_cluster(ms_mesh *m, uint32_t budget)
{
    if (m->ni / 3u <= budget || m->points) return 1;
    float span = 0;
    for (int a = 0; a < 3; ++a) if (m->bounds[a + 3] - m->bounds[a] > span) span = m->bounds[a + 3] - m->bounds[a];
    if (!(span > 0)) return 0;
    size_t cap = 1;
    while (cap < (size_t)m->nv * 2u) cap <<= 1;
    uint64_t *keys = (uint64_t *)malloc(cap * sizeof *keys);
    uint32_t *vals = (uint32_t *)malloc(cap * sizeof *vals);
    uint32_t *rep = (uint32_t *)malloc((size_t)m->nv * sizeof *rep);
    uint32_t *vsurf = (uint32_t *)calloc((size_t)m->nv, sizeof *vsurf);
    uint32_t *nidx = (uint32_t *)malloc((size_t)budget * 3u * sizeof *nidx);
    uint32_t *first = (uint32_t *)calloc((size_t)(m->ns ? m->ns : 1) * 2u, sizeof *first);
    int ok = 0;
    if (!keys || !vals || !rep || !vsurf || !nidx || !first) goto done;
    for (uint32_t s = 0; s < m->ns; ++s) {
        uint32_t end = m->surf[s].first + m->surf[s].count;
        for (uint32_t t = m->surf[s].first; t < end && t < m->ni; ++t) {
            uint32_t v = m->idx[t];
            if (v < m->nv && !vsurf[v]) vsurf[v] = s + 1u;
        }
    }
    unsigned start_grid = (m->ni / 3u > budget * 8u) ? 512u : 1024u;
    for (unsigned grid = start_grid; grid >= 6; grid = grid * 3u / 4u) {
        float cell = span / (float)grid;
        int last_try = (grid * 3u / 4u < 6);
        memset(keys, 0, cap * sizeof *keys);
        for (uint32_t v = 0; v < m->nv; ++v) {
            uint64_t key = ((uint64_t)(vsurf[v] & 0x1FFFFFu) << 42) | (1ull << 63);
            for (int a = 0; a < 3; ++a) {
                float q = (m->pos[v * 3 + a] - m->bounds[a]) / cell;
                uint64_t c = q <= 0 ? 0 : q >= 16383.0f ? 16383u : (uint64_t)q;
                key |= (c << (a * 14));
            }
            size_t h = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 20) & (cap - 1);
            while (keys[h] && keys[h] != key) h = (h + 1) & (cap - 1);
            if (!keys[h]) { keys[h] = key; vals[h] = v; }
            rep[v] = vals[h];
        }
        uint32_t n = 0;
        int exceeded = 0;
        for (uint32_t s = 0; s < m->ns; ++s) {
            if (exceeded) {
                first[s * 2] = n;
                first[s * 2 + 1] = 0;
                continue;
            }
            first[s * 2] = n;
            uint32_t end = m->surf[s].first + m->surf[s].count;
            for (uint32_t t = m->surf[s].first; t + 2 < end; t += 3) {
                uint32_t a = rep[m->idx[t]], b = rep[m->idx[t + 1]], c = rep[m->idx[t + 2]];
                if (a == b || b == c || a == c) continue;
                if (n / 3u >= budget) { exceeded = 1; break; }
                nidx[n++] = a; nidx[n++] = b; nidx[n++] = c;
            }
            first[s * 2 + 1] = n - first[s * 2];
        }
        if (!exceeded || last_try) {
            if (exceeded && last_try) {
                /* Even at coarsest grid, clamp cleanly to budget so we never OOB nidx. */
                for (uint32_t s = 0; s < m->ns; ++s) {
                    if (first[s * 2] > n) { first[s * 2] = n; first[s * 2 + 1] = 0; }
                    else if (first[s * 2 + 1] > n - first[s * 2]) first[s * 2 + 1] = n - first[s * 2];
                }
            }
            memcpy(m->idx, nidx, (size_t)n * sizeof *nidx);
            m->ni = n;
            for (uint32_t s = 0; s < m->ns; ++s) { m->surf[s].first = first[s * 2]; m->surf[s].count = first[s * 2 + 1]; }
            ok = n > 0;
            m->clustered = 1;
            break;
        }
    }
    if (ok) {
        /* Mark referenced vertices, then compact strictly in ascending index order (d <= v)
         * so no unvisited vertex is overwritten before its data is copied. */
        uint32_t *map = rep, nv = 0;
        memset(map, 0, (size_t)m->nv * sizeof *map);
        for (uint32_t i = 0; i < m->ni; ++i) map[m->idx[i]] = 1;
        for (uint32_t v = 0; v < m->nv; ++v) {
            if (!map[v]) { map[v] = UINT32_MAX; continue; }
            uint32_t d = nv++;
            map[v] = d;
            if (d != v) {
                memcpy(m->pos + d * 3, m->pos + v * 3, 12);
                memcpy(m->uv + d * 2, m->uv + v * 2, 8);
                memcpy(m->nrm + d * 4, m->nrm + v * 4, 4);
                if (m->col) memcpy(m->col + d * 4, m->col + v * 4, 4);
                if (m->piece_id) m->piece_id[d] = m->piece_id[v];
                if (m->skinned) {
                    memcpy(m->wgt + d * 4, m->wgt + v * 4, 4);
                    memcpy(m->jnt + d * 4, m->jnt + v * 4, 8);
                }
            }
        }
        for (uint32_t i = 0; i < m->ni; ++i) m->idx[i] = map[m->idx[i]];
        m->nv = nv;
    }
done:
    free(keys); free(vals); free(rep); free(vsurf); free(nidx); free(first);
    return ok;
}

/* ===================================================================================== static models */
static int str_has_ci(const unsigned char *s, size_t n, const char *needle)
{
    size_t k = strlen(needle);
    if (!s || k > n) return 0;
    for (size_t i = 0; i + k <= n; ++i)
        if (_strnicmp((const char *)s + i, needle, k) == 0) return 1;
    return 0;
}

/* Coalesce surfaces sharing the same material (case-insensitive) into one contiguous index range per material.
 * Used after splitting mega .bmodel patch tables so a whole map has one surface per distinct VMTR material. */
static int ms_coalesce_materials(ms_mesh *m)
{
    if (m->ns <= 1u || !m->ni) return 1;
    uint32_t *grp = (uint32_t *)malloc((size_t)m->ns * sizeof *grp);
    uint32_t *cnt = (uint32_t *)calloc(m->ns, sizeof *cnt);
    uint32_t *off = (uint32_t *)malloc((size_t)m->ns * sizeof *off);
    uint32_t *nidx = (uint32_t *)malloc((size_t)m->ni * sizeof *nidx);
    ms_surface *nsurf = NULL;
    uint32_t ng = 0;
    if (!grp || !cnt || !off || !nidx) { free(grp); free(cnt); free(off); free(nidx); return 0; }
    /* Small O(ns * ng) lookup is fine: ng <= ~600 distinct materials even on polar_core. */
    uint32_t *first_surf = (uint32_t *)malloc((size_t)m->ns * sizeof *first_surf);
    if (!first_surf) { free(grp); free(cnt); free(off); free(nidx); return 0; }
    for (uint32_t s = 0; s < m->ns; ++s) {
        uint32_t g = ng;
        for (uint32_t k = 0; k < ng; ++k) {
            if (_stricmp(m->surf[first_surf[k]].material, m->surf[s].material) == 0) { g = k; break; }
        }
        if (g == ng) first_surf[ng++] = s;
        grp[s] = g;
        cnt[g] += m->surf[s].count;
    }
    if (ng == m->ns) { free(grp); free(cnt); free(off); free(nidx); free(first_surf); return 1; }
    nsurf = (ms_surface *)calloc(ng, sizeof *nsurf);
    if (!nsurf) { free(grp); free(cnt); free(off); free(nidx); free(first_surf); return 0; }
    uint32_t cur = 0;
    for (uint32_t g = 0; g < ng; ++g) {
        nsurf[g] = m->surf[first_surf[g]];
        nsurf[g].first = cur;
        nsurf[g].count = cnt[g];
        off[g] = cur;
        cur += cnt[g];
    }
    for (uint32_t s = 0; s < m->ns; ++s) {
        uint32_t g = grp[s];
        uint32_t c = m->surf[s].count;
        if (c && m->surf[s].first + c <= m->ni) {
            memcpy(nidx + off[g], m->idx + m->surf[s].first, (size_t)c * sizeof *nidx);
            off[g] += c;
        }
    }
    memcpy(m->idx, nidx, (size_t)cur * sizeof *nidx);
    m->ni = cur;
    free(m->surf);
    m->surf = nsurf;
    m->ns = ng;
    m->scap = ng;
    free(grp); free(cnt); free(off); free(nidx); free(first_surf);
    return 1;
}

/* A cooked .lwo / .bmodel: magic (1b|1a|19) 4c 4d 42, BE surface count at +8, then per surface an idStr
 * material, 4-byte hash (v0x1b only), a 12-byte block whose last BE word counts the VMTR patch strings after
 * it, a 52-byte block opening with the vertex and index counts, the vertices, BE u16 indices and 32 bytes of
 * metadata. When split_patches is set and a mega surface lists VMTR patches[], each triangle is split by
 * be16(vert + 0x28) into its real VMTR material with uv1 (+0x20) instead of the lightmap uv0 (+0x0C). */
static int decode_bmodel(const unsigned char *d, size_t n, ms_mesh *m, int split_patches)
{
    mr r = { d, n, 8 };
    uint32_t surfaces = 0;
    if (n < 12 || memcmp(d + 1, "\x4c\x4d\x42", 3) != 0 || !mr_u32(&r, &surfaces)) return 0;
    /* Occlusion and sky shells carry no drawable surface. Versions 0x19 and 0x1a lack the 4-byte material
     * hash that 0x1b writes after each surface's material name. */
    if (!surfaces) return 2;
    if ((d[0] != 0x1b && d[0] != 0x1a && d[0] != 0x19) || surfaces > MS_MAX_SURFACES) {
        m->over = surfaces > MS_MAX_SURFACES;
        return 0;
    }
    const size_t hash_bytes = d[0] == 0x1b ? 4u : 0u;
    m->want_vcol = 1;
    int did_split = 0;
    for (uint32_t s = 0; s < surfaces; ++s) {
        const unsigned char *mat, *p, *verts, *ind;
        uint32_t ml = 0;
        if (!mr_idstr(&r, &mat, &ml) || !mr_take(&r, hash_bytes, NULL) || !mr_take(&r, 12, &p)) return 0;
        uint32_t patches = be32(p + 8);
        if (patches > 10000u) return 0;
        const unsigned char **pstr = NULL;
        uint32_t *plen = NULL;
        if (patches && split_patches) {
            pstr = (const unsigned char **)malloc((size_t)patches * sizeof *pstr);
            plen = (uint32_t *)malloc((size_t)patches * sizeof *plen);
            if (!pstr || !plen) { free(pstr); free(plen); return 0; }
        }
        for (uint32_t i = 0; i < patches; ++i) {
            const unsigned char *ps = NULL; uint32_t pl = 0;
            if (!mr_idstr(&r, &ps, &pl)) { free(pstr); free(plen); return 0; }
            if (pstr) { pstr[i] = ps; plen[i] = pl; }
        }
        if (!mr_take(&r, 52, &p)) { free(pstr); free(plen); return 0; }
        uint32_t nv = be32(p), ni = be32(p + 4);
        if (!nv || !ni || ni % 3u || nv > 65536u || ni > MS_MAX_INDICES ||
            !mr_take(&r, (size_t)nv * 48u, &verts) || !mr_take(&r, (size_t)ni * 2u, &ind) || !mr_take(&r, 32, NULL)) {
            free(pstr); free(plen); return 0;
        }
        int use_patches = 0;
        if (split_patches && patches > 0 && pstr) {
            if (patches > 1u || str_has_ci(mat, ml, "mega") ||
                plen[0] != ml || _strnicmp((const char *)mat, (const char *)pstr[0], ml) != 0)
                use_patches = 1;
        }
        if (!ms_reserve(m, nv, ni)) { free(pstr); free(plen); return 0; }
        uint32_t base = m->nv;
        for (uint32_t i = 0; i < nv; ++i) {
            if (!ms_add_vertex_ex(m, verts + (size_t)i * 48u, NULL, 0, 0, use_patches, 1)) {
                free(pstr); free(plen); return 0;
            }
        }
        if (use_patches) {
            uint32_t ntri = ni / 3u;
            uint32_t *bcnt = (uint32_t *)calloc(patches, sizeof *bcnt);
            uint32_t *boff = (uint32_t *)malloc((size_t)patches * sizeof *boff);
            if (!bcnt || !boff) { free(bcnt); free(boff); free(pstr); free(plen); return 0; }
            for (uint32_t t = 0; t < ntri; ++t) {
                unsigned k0 = be16(ind + (size_t)t * 6u), k1 = be16(ind + (size_t)t * 6u + 2u), k2 = be16(ind + (size_t)t * 6u + 4u);
                if (k0 >= nv || k1 >= nv || k2 >= nv) { free(bcnt); free(boff); free(pstr); free(plen); return 0; }
                unsigned pid = be16(verts + (size_t)k0 * 48u + 0x28u);
                if (pid >= patches) pid = 0;
                bcnt[pid] += 3u;
            }
            uint32_t first_idx = m->ni, cur = first_idx;
            for (uint32_t pid = 0; pid < patches; ++pid) {
                boff[pid] = cur;
                if (bcnt[pid]) {
                    const unsigned char *pm = pstr[pid];
                    uint32_t pm_len = plen[pid];
                    const unsigned char *leaf = pm;
                    for (uint32_t j = 0; j < pm_len; ++j) if (pm[j] == '/' || pm[j] == '\\') leaf = pm + j + 1;
                    size_t leaf_len = (size_t)(pm + pm_len - leaf);
                    ms_surface *sf = ms_add_surface(m, leaf_len ? leaf : pm, leaf_len ? leaf_len : pm_len, pm, pm_len);
                    if (!sf) { free(bcnt); free(boff); free(pstr); free(plen); m->over = 1; return 0; }
                    sf->first = cur;
                    sf->count = bcnt[pid];
                    cur += bcnt[pid];
                }
            }
            for (uint32_t t = 0; t < ntri; ++t) {
                unsigned k0 = be16(ind + (size_t)t * 6u), k1 = be16(ind + (size_t)t * 6u + 2u), k2 = be16(ind + (size_t)t * 6u + 4u);
                unsigned pid = be16(verts + (size_t)k0 * 48u + 0x28u);
                if (pid >= patches) pid = 0;
                uint32_t dst = boff[pid];
                m->idx[dst] = base + k0;
                m->idx[dst + 1] = base + k1;
                m->idx[dst + 2] = base + k2;
                boff[pid] = dst + 3u;
            }
            m->ni = cur;
            did_split = 1;
            free(bcnt); free(boff);
        } else {
            char label[32];
            _snprintf_s(label, sizeof label, _TRUNCATE, "surface %u", s);
            ms_surface *sf = ms_add_surface(m, (const unsigned char *)label, strlen(label), mat, ml);
            if (!sf) { free(pstr); free(plen); m->over = 1; return 0; }
            for (uint32_t i = 0; i < ni; ++i) {
                unsigned k = be16(ind + (size_t)i * 2u);
                if (k >= nv) { free(pstr); free(plen); return 0; }
                m->idx[m->ni++] = base + k;
            }
            sf->count = ni;
        }
        free(pstr); free(plen);
    }
    if (did_split && !ms_coalesce_materials(m)) return 0;
    m->source_tris = m->ni / 3u;
    return m->nv > 0 && m->ni > 0;
}

/* A staticParticleModel (.pmodel): magic 01 4c 4d 50, 4 bytes, BE vertex count, then idDrawVerts with no
 * index list -- the points a mesh emitter spawns from. */
static int decode_particle(const unsigned char *d, size_t n, ms_mesh *m)
{
    if (n < 12 || memcmp(d, "\x01\x4c\x4d\x50", 4) != 0) return 0;
    uint32_t nv = be32(d + 8);
    m->want_vcol = 1;
    if (!nv || nv > MS_MAX_VERTS || (n - 12u) / 48u < nv || !ms_reserve(m, nv, 0)) return 0;
    if (!ms_add_surface(m, (const unsigned char *)"points", 6, (const unsigned char *)"", 0)) return 0;
    for (uint32_t i = 0; i < nv; ++i) if (!ms_add_vertex(m, d + 12 + (size_t)i * 48u, NULL, 0, 0)) return 0;
    m->points = 1;
    return 1;
}

/* ===================================================================================== discrete models */
/* A breakable's discreteAnimation model (.dmodel; doomforge/doom2016/model/dmodel.py, reader VK 0x1419aac20):
 * magic 02 02 4d 44, stamp, radius, 6 f32 bounds, then numPieces 0x600-byte convex hulls (idTraceModel), the
 * hull materials, numPieces 3x4 transforms (column 3 = the piece's centre of mass), and surfaces: idStr
 * material, first piece, piece count, vertex and index counts, idDrawVerts (piece-local, the piece index in
 * each colour byte) and BE u16 indices; then per-piece remaps and an optional base-collision name. The intact
 * model is every piece at its transform; the hulls are its collision, drawn as wireframe/faces and exported
 * under per-piece transform nodes. */
typedef struct wire {
    float *pos; uint32_t nv, vcap;
    uint32_t *edge; uint32_t ne, ecap;
    uint32_t *tri; uint32_t ntri, tcap;
    float bounds[6]; int have; uint32_t areas;
} wire;
static void wire_free(wire *w) { free(w->pos); free(w->edge); free(w->tri); memset(w, 0, sizeof *w); }
static int wire_add_point(wire *w, float x, float y, float z)
{
    if (!grow((void **)&w->pos, &w->vcap, w->nv + 1u, 12, MS_MAX_VERTS)) return 0;
    float *o = w->pos + (size_t)w->nv * 3u;
    o[0] = x; o[1] = y; o[2] = z;
    w->nv++;
    if (!w->have) { w->bounds[0] = w->bounds[3] = x; w->bounds[1] = w->bounds[4] = y; w->bounds[2] = w->bounds[5] = z; w->have = 1; }
    if (x < w->bounds[0]) w->bounds[0] = x; if (x > w->bounds[3]) w->bounds[3] = x;
    if (y < w->bounds[1]) w->bounds[1] = y; if (y > w->bounds[4]) w->bounds[4] = y;
    if (z < w->bounds[2]) w->bounds[2] = z; if (z > w->bounds[5]) w->bounds[5] = z;
    return 1;
}
static int wire_add_edge(wire *w, uint32_t a, uint32_t b)
{
    if (w->ne >= MS_MAX_EDGES || !grow((void **)&w->edge, &w->ecap, (w->ne + 1u) * 2u, 4, MS_MAX_EDGES * 2u)) return 0;
    w->edge[w->ne * 2] = a; w->edge[w->ne * 2 + 1] = b;
    w->ne++;
    return 1;
}
static int wire_add_tri(wire *w, uint32_t a, uint32_t b, uint32_t c)
{
    if (w->ntri >= MS_MAX_INDICES / 3u || !grow((void **)&w->tri, &w->tcap, (w->ntri + 1u) * 3u, 4, MS_MAX_INDICES)) return 0;
    w->tri[w->ntri * 3] = a; w->tri[w->ntri * 3 + 1] = b; w->tri[w->ntri * 3 + 2] = c;
    w->ntri++;
    return 1;
}

#define DM_HULL 0x600u
static int decode_dmodel(const unsigned char *d, size_t n, ms_mesh *m, wire *w)
{
    mr r = { d, n, 4 };
    const unsigned char *hulls, *xf;
    uint32_t pieces = 0, count = 0, surfaces = 0;
    if (n < 40 || memcmp(d, "\x02\x02\x4d\x44", 4) != 0 || !mr_take(&r, 4 + 4 + 24, NULL) || !mr_u32(&r, &pieces) ||
        pieces > 4096u || !mr_take(&r, (size_t)pieces * DM_HULL, &hulls) || !mr_u32(&r, &count) || count != pieces) return 0;
    for (uint32_t i = 0; i < count; ++i) if (!mr_idstr(&r, NULL, NULL)) return 0;
    if (!mr_u32(&r, &count) || count != pieces || !mr_take(&r, (size_t)pieces * 48u, &xf) || !mr_u32(&r, &surfaces) ||
        surfaces > MS_MAX_SURFACES) return 0;
    m->want_piece_id = 1;
    for (uint32_t s = 0; s < surfaces; ++s) {
        const unsigned char *mat, *verts, *ind;
        uint32_t ml = 0, first = 0, np = 0, nv = 0, ni = 0;
        if (!mr_idstr(&r, &mat, &ml) || !mr_u32(&r, &first) || !mr_u32(&r, &np) || !mr_u32(&r, &nv) || !mr_u32(&r, &ni) ||
            nv > 65536u || ni % 3u || !mr_take(&r, (size_t)nv * 48u, &verts) || !mr_take(&r, (size_t)ni * 2u, &ind)) return 0;
        char label[32];
        _snprintf_s(label, sizeof label, _TRUNCATE, "surface %u", s);
        ms_surface *sf = ms_add_surface(m, (const unsigned char *)label, strlen(label), mat, ml);
        if (!sf || !ms_reserve(m, nv, ni)) return 0;
        uint32_t base = m->nv;
        for (uint32_t i = 0; i < nv; ++i) {
            const unsigned char *v = verts + (size_t)i * 48u;
            unsigned char moved[48];
            unsigned piece = v[0x1C];
            memcpy(moved, v, 48);
            if (piece < pieces) {
                const unsigned char *t = xf + (size_t)piece * 48u;
                float p[3] = { bef(v), bef(v + 4), bef(v + 8) }, o[3];
                for (int k = 0; k < 3; ++k)
                    o[k] = bef(t + k * 16) * p[0] + bef(t + k * 16 + 4) * p[1] + bef(t + k * 16 + 8) * p[2] + bef(t + k * 16 + 12);
                for (int k = 0; k < 3; ++k) {
                    uint32_t u; memcpy(&u, &o[k], 4);
                    moved[k * 4] = (unsigned char)(u >> 24); moved[k * 4 + 1] = (unsigned char)(u >> 16);
                    moved[k * 4 + 2] = (unsigned char)(u >> 8); moved[k * 4 + 3] = (unsigned char)u;
                }
            }
            if (!ms_add_vertex_ex(m, moved, NULL, 0, 0, 0, 0)) return 0;
            if (m->piece_id) m->piece_id[base + i] = (uint16_t)(piece < pieces ? piece : 0);
        }
        for (uint32_t i = 0; i < ni; ++i) {
            unsigned k = be16(ind + (size_t)i * 2u);
            if (k >= nv) return 0;
            m->idx[m->ni++] = base + k;
        }
        sf->count = ni;
    }
    if (!mr_u32(&r, &count) || count > 65536u) return 0;
    for (uint32_t i = 0; i < count; ++i) if (!mr_idstr(&r, NULL, NULL) || !mr_take(&r, 16, NULL)) return 0;
    unsigned has = 0;
    if (!mr_u8(&r, &has) || (has && !mr_idstr(&r, NULL, NULL)) || r.at != r.n) return 0;
    m->source_tris = m->ni / 3u;
    /* Per-piece transforms, bounds and convex hulls (idTraceModel): vertices in three 32-float planes,
     * polyEdges[16][16] at 0x400, polyNumEdges[16] at 0x500, edgeVerts[32][2] at 0x540, counts at 0x5C4,
     * bounds at 0x5E0. */
    if (pieces) {
        m->pieces = (ms_piece *)calloc(pieces, sizeof *m->pieces);
        if (!m->pieces) return 0;
        m->npieces = pieces;
    }
    for (uint32_t p = 0; p < pieces; ++p) {
        const unsigned char *h = hulls + (size_t)p * DM_HULL, *t = xf + (size_t)p * 48u;
        ms_piece *pc = &m->pieces[p];
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                float v = bef(t + row * 16 + col * 4);
                pc->rot[row * 3 + col] = isfinite(v) ? v : (row == col ? 1.0f : 0.0f);
            }
            float tv = bef(t + row * 16 + 12);
            pc->trans[row] = isfinite(tv) ? tv : 0.0f;
        }
        for (int k = 0; k < 6; ++k) {
            float bv = bef(h + 0x5E0 + k * 4);
            pc->bounds[k] = isfinite(bv) ? bv : 0.0f;
        }
        uint32_t hv = be32(h + 0x5C4), he = be32(h + 0x5C8), hp = be32(h + 0x5CC);
        if (hv > 32u || he > 32u || hp > 16u) continue;
        uint32_t wbase = w ? w->nv : 0;
        if (hv) {
            pc->hull_pos = (float *)malloc((size_t)hv * 3u * sizeof(float));
            if (!pc->hull_pos) return 0;
            pc->hull_nv = hv;
            for (uint32_t i = 0; i < hv; ++i) {
                float q[3] = { bef(h + i * 4u), bef(h + 0x80 + i * 4u), bef(h + 0x100 + i * 4u) };
                if (!finite3(q[0], q[1], q[2])) { q[0] = q[1] = q[2] = 0.0f; }
                pc->hull_pos[i * 3] = q[0]; pc->hull_pos[i * 3 + 1] = q[1]; pc->hull_pos[i * 3 + 2] = q[2];
                if (w) {
                    float o[3];
                    for (int k = 0; k < 3; ++k)
                        o[k] = pc->rot[k * 3] * q[0] + pc->rot[k * 3 + 1] * q[1] + pc->rot[k * 3 + 2] * q[2] + pc->trans[k];
                    if (!finite3(o[0], o[1], o[2]) || !wire_add_point(w, o[0], o[1], o[2])) return 0;
                }
            }
        }
        if (w) {
            for (uint32_t i = 0; i < he; ++i) {
                unsigned a = be16(h + 0x540 + i * 4u), b = be16(h + 0x542 + i * 4u);
                if (a < hv && b < hv && !wire_add_edge(w, wbase + a, wbase + b)) return 0;
            }
            w->areas++;
        }
        /* Hull polygon triangles (solid convex hull) when numPolys > 0, else wireframe edges. */
        uint32_t tri_buf[16 * 14 * 3];
        uint32_t nti = 0;
        for (uint32_t fi = 0; fi < hp; ++fi) {
            uint32_t ne = be32(h + 0x500 + fi * 4u);
            if (ne < 3u || ne > 16u) continue;
            uint32_t ring[16], rn = 0;
            int poly_ok = 1;
            for (uint32_t ei = 0; ei < ne; ++ei) {
                unsigned eb = h[0x400 + fi * 16u + ei];
                unsigned eidx = eb & 0x7Fu;
                if (eidx >= he) { poly_ok = 0; break; }
                unsigned v0 = be16(h + 0x540 + eidx * 4u), v1 = be16(h + 0x542 + eidx * 4u);
                if (v0 >= hv || v1 >= hv) { poly_ok = 0; break; }
                ring[rn++] = (eb & 0x80u) ? v1 : v0;
            }
            if (poly_ok && rn >= 3u) {
                for (uint32_t k = 1; k + 1 < rn; ++k) {
                    tri_buf[nti++] = ring[0]; tri_buf[nti++] = ring[k]; tri_buf[nti++] = ring[k + 1];
                    if (w && !wire_add_tri(w, wbase + ring[0], wbase + ring[k], wbase + ring[k + 1])) return 0;
                }
            }
        }
        if (nti) {
            pc->hull_idx = (uint32_t *)malloc((size_t)nti * sizeof(uint32_t));
            if (!pc->hull_idx) return 0;
            memcpy(pc->hull_idx, tri_buf, (size_t)nti * sizeof(uint32_t));
            pc->hull_ni = nti;
            pc->hull_prim = 4;
        } else if (he) {
            pc->hull_idx = (uint32_t *)malloc((size_t)he * 2u * sizeof(uint32_t));
            if (!pc->hull_idx) return 0;
            uint32_t ni_e = 0;
            for (uint32_t i = 0; i < he; ++i) {
                unsigned a = be16(h + 0x540 + i * 4u), b = be16(h + 0x542 + i * 4u);
                if (a < hv && b < hv) { pc->hull_idx[ni_e++] = a; pc->hull_idx[ni_e++] = b; }
            }
            pc->hull_ni = ni_e;
            pc->hull_prim = ni_e ? 1 : 0;
        }
    }
    return m->nv > 0 && m->ni > 0;
}

/* ===================================================================================== md6 */
#define MS_HIDDEN 96u
typedef struct hidden_names { unsigned n; char name[MS_HIDDEN][96]; } hidden_names;
static int hidden_has(const hidden_names *h, const unsigned char *s, uint32_t n)
{
    if (!h) return 0;
    for (unsigned i = 0; i < h->n; ++i)
        if (strlen(h->name[i]) == n && _strnicmp(h->name[i], (const char *)s, n) == 0) return 1;
    return 0;
}

/* Packed MD6 surfaces use genericvmtr as a draw program. Material records
 * following the meshes assign inclusive local vertex ranges to real materials.
 * UV0 is already local to those materials. Keep the original vertex buffers,
 * weights and blend allocations, splitting only the index draws. */
typedef struct md6_range {
    const unsigned char *name;
    uint32_t len;
} md6_range;

static int md6_materials(mr *r, ms_mesh *m, uint32_t count)
{
    uint32_t ns = m->ns;
    int ok = 0;
    md6_range *ranges = NULL;
    uint32_t *owner = NULL;
    for (uint32_t i = 0; i < count; ++i) {
        const unsigned char *name;
        uint32_t len, mesh, lo, hi;
        if (!mr_idstr(r, &name, &len) || !mr_u32(r, &mesh) || !mr_u32(r, &lo) || !mr_u32(r, &hi)) goto done;
        if (mesh >= ns || !len) continue;
        ms_surface *sf = &m->surf[mesh];
        if (!sf->count || _stricmp(sf->material, "genericvmtr")) continue;
        if (lo > hi || hi >= sf->vertex_count) goto done;
        if (!ranges) {
            ranges = (md6_range *)calloc(count, sizeof *ranges);
            owner = (uint32_t *)calloc(m->nv, sizeof *owner);
            if (!ranges || !owner) goto done;
        }
        ranges[i].name = name; ranges[i].len = len;
        for (uint32_t j = lo; j <= hi; ++j) {
            uint32_t *slot = &owner[sf->vertex_base + j];
            if (*slot) goto done;
            *slot = i + 1;
        }
    }
    for (uint32_t i = 0; owner && i < ns; ++i) {
        ms_surface *sf = &m->surf[i];
        if (!sf->count || _stricmp(sf->material, "genericvmtr")) continue;
        uint32_t end = sf->first + sf->count;
        sf->count = 0;
        for (uint32_t k = sf->first; k < end; k += 3) {
            uint32_t id = owner[m->idx[k]];
            if (!id || owner[m->idx[k + 1]] != id || owner[m->idx[k + 2]] != id) goto done;
            md6_range rec = ranges[id - 1];
            if (!sf->count) copy_str(sf->material, sizeof sf->material, rec.name, rec.len);
            else if (strlen(sf->material) != rec.len || memcmp(sf->material, rec.name, rec.len)) {
                /* Adding a surface can relocate m->surf. Never share the blend allocation. */
                sf = ms_add_surface(m, (const unsigned char *)"", 0, rec.name, rec.len);
                if (!sf) goto done;
                memcpy(sf->name, m->surf[i].name, sizeof sf->name);
                sf->first = k;
                sf->hidden = m->surf[i].hidden;
                if (sf->hidden) ++m->hidden_surfaces;
            }
            sf->count += 3;
        }
    }
    ok = 1;
done:
    free(owner); free(ranges);
    return ok;
}

/* md6mesh (src/md6_codec.py): magic 2b 02 4d 4d, two timestamps, idStr skeleton, 24 bytes bounds, u8, idStr,
 * BE u16 joint-remap count and bytes, 24 bytes, a named-shape table (BE u32 count, idStrs, 36 bytes of
 * bias/invScale/scale for quantized blend shapes), BE u32 mesh count; per mesh idStr name, idStr material,
 * u8, texture sets, vertices, triangles, 24 bytes bounds, vertices, BE u16 indices, joint offset, joint
 * count, checksum, an optional morph table and blend shapes (blends * nv * 8 bytes: 3 u8 quantized pos
 * deltas + 0x00 + 3 u8 normal deltas + 0x80); then material records and the magic again. A vertex's global
 * joint is palette[jointOffset + local], where palette is the inverse of the remap. */
static int decode_md6mesh(const unsigned char *d, size_t n, ms_mesh *m, const hidden_names *hidden, int keep_hidden,
                          char *skeleton, size_t skeleton_cap)
{
    static const unsigned char magic[4] = { 0x2b, 0x02, 0x4d, 0x4d };
    mr r = { d, n, 4 };
    const unsigned char *s, *remap = NULL, *mid_trailer = NULL;
    uint32_t sl = 0, shape_count = 0, count = 0;
    unsigned small_flag = 0, remap_n = 0;
    if (n < 16 || memcmp(d, magic, 4) != 0) return 0;
    if (!mr_take(&r, 8, NULL) || !mr_idstr(&r, &s, &sl) || !mr_take(&r, 24, NULL) || !mr_u8(&r, &small_flag) ||
        !mr_idstr(&r, NULL, NULL) || !mr_u16(&r, &remap_n) || !mr_take(&r, remap_n, &remap) ||
        !mr_take(&r, 24, NULL) || !mr_u32(&r, &shape_count) || shape_count > 256u) return 0;
    if (skeleton) copy_str(skeleton, skeleton_cap, s, sl);
    if (shape_count) {
        m->blend_names = (char (*)[96])calloc(shape_count, 96);
        if (!m->blend_names) return 0;
        m->nblends = shape_count;
    }
    for (uint32_t i = 0; i < shape_count; ++i) {
        const unsigned char *sn = NULL; uint32_t snl = 0;
        if (!mr_idstr(&r, &sn, &snl)) return 0;
        copy_str(m->blend_names[i], 96, sn, snl);
    }
    if (!mr_take(&r, 36, &mid_trailer) || !mr_u32(&r, &count) || count > MS_MAX_SURFACES) return 0;
    float blend_bias[3], blend_scale[3];
    for (int c = 0; c < 3; ++c) {
        float bv = bef(mid_trailer + c * 4u), sv = bef(mid_trailer + 24u + c * 4u);
        blend_bias[c] = isfinite(bv) ? bv : 0.0f;
        blend_scale[c] = isfinite(sv) ? sv : 0.0f;
    }

    uint16_t palette[256];
    unsigned palette_n = remap_n ? (remap_n < 256u ? remap_n : 256u) : 256u;
    for (unsigned i = 0; i < 256u; ++i) palette[i] = (uint16_t)i;
    for (unsigned j = 0; j < remap_n && j < 256u; ++j) if (remap[j] < 256u) palette[remap[j]] = (uint16_t)j;
    m->skinned = 1;

    for (uint32_t k = 0; k < count; ++k) {
        const unsigned char *name, *mat, *verts, *ind, *p, *bdata = NULL;
        uint32_t nl = 0, ml = 0, texsets = 0, nv = 0, nt = 0, joint_offset = 0, blends = 0;
        unsigned morph = 0;
        if (!mr_idstr(&r, &name, &nl) || !mr_idstr(&r, &mat, &ml) || !mr_u8(&r, &small_flag) ||
            !mr_u32(&r, &texsets) || !mr_u32(&r, &nv) || !mr_u32(&r, &nt) || nv > MS_MAX_VERTS ||
            nt > MS_MAX_INDICES / 3u || !mr_take(&r, 24, NULL) || !mr_take(&r, (size_t)nv * 48u, &verts) ||
            !mr_take(&r, (size_t)nt * 6u, &ind) || !mr_take(&r, 12, &p) || !mr_u8(&r, &morph)) return 0;
        joint_offset = be32(p);
        if (morph) {
            unsigned wide = 0;
            if (!mr_u8(&r, &wide) || !mr_take(&r, (size_t)nv * (wide ? 8u : 4u), NULL)) return 0;
        }
        if (!mr_u32(&r, &blends)) return 0;
        if (blends && !morph) {
            if (blends > 256u || !mr_take(&r, (size_t)blends * nv * 8u, &bdata)) return 0;
        }
        m->source_tris += nt;
        ms_surface *sf = ms_add_surface(m, name, nl, mat, ml);
        if (!sf) return 0;
        sf->vertex_base = m->nv; sf->vertex_count = nv;
        if (hidden_has(hidden, name, nl)) { sf->hidden = 1; m->hidden_surfaces++; if (!keep_hidden) continue; }
        if (!ms_reserve(m, nv, nt * 3u)) return 0;
        uint32_t base = m->nv;
        for (uint32_t i = 0; i < nv; ++i)
            if (!ms_add_vertex(m, verts + (size_t)i * 48u, palette, palette_n, joint_offset)) return 0;
        for (uint32_t i = 0; i < nt * 3u; ++i) {
            unsigned v = be16(ind + (size_t)i * 2u);
            if (v >= nv) return 0;
            m->idx[m->ni++] = base + v;
        }
        sf->count = nt * 3u;
        if (blends && bdata && nv) {
            size_t total_f = (size_t)blends * nv * 3u;
            sf->blend_pos = (float *)malloc(total_f * sizeof(float));
            if (!sf->blend_pos) return 0;
            sf->blend_count = blends;
            sf->blend_vbase = base;
            sf->blend_nv = nv;
            for (uint32_t b = 0; b < blends; ++b) {
                for (uint32_t vi = 0; vi < nv; ++vi) {
                    const unsigned char *e = bdata + ((size_t)b * nv + vi) * 8u;
                    float *dst = sf->blend_pos + ((size_t)b * nv + vi) * 3u;
                    for (int c = 0; c < 3; ++c) {
                        float dv = (float)e[c] * blend_scale[c] + blend_bias[c];
                        dst[c] = isfinite(dv) ? dv : 0.0f;
                    }
                }
            }
            if (blends > m->nblends) {
                char (*nb)[96] = (char (*)[96])realloc(m->blend_names, (size_t)blends * sizeof *nb);
                if (!nb) return 0;
                memset(nb + m->nblends, 0, (size_t)(blends - m->nblends) * sizeof *nb);
                m->blend_names = nb;
                m->nblends = blends;
            }
        }
    }
    if (!mr_u32(&r, &count) || count > MS_MAX_SURFACES) return 0;
    if (!md6_materials(&r, m, count)) return 0;
    const unsigned char *tail;
    if (!mr_take(&r, 4, &tail) || memcmp(tail, magic, 4) != 0 || r.at != r.n) return 0;
    /* A mesh with no visible surface (an invisible placeholder, or all kit surfaces) still carries a rig. */
    return m->nv > 0 && m->ni > 0 ? 1 : 2;
}

/* md6skl: magic 0e 02 53 4d, timestamp, BE u32 data size, the data block, then nj + nc idStr names. Data
 * header: 9 BE u16 (size, joints, channels, crc, base pose, inverse bind, parents, ...). The base pose holds
 * padded-joint arrays of quaternions (x y z w), scales and translations; the inverse bind is a 3x4 row-major
 * matrix per joint. */
typedef struct skel {
    unsigned nj, nc;
    char (*names)[64];
    char (*uchan_names)[64];
    int16_t *parent;
    float *q, *s, *t;     /* bind local: 4, 3, 3 per joint */
    float *inv;           /* 12 per joint */
    float *world;         /* bind world, 12 per joint */
} skel;

static void skel_free(skel *k)
{
    free(k->names); free(k->uchan_names); free(k->parent); free(k->q); free(k->s); free(k->t); free(k->inv); free(k->world);
    memset(k, 0, sizeof *k);
}

/* 3x4 row-major affine transforms. */
static void m34_from_trs(const float *t, const float *q, const float *s, float *o)
{
    float x = q[0], y = q[1], z = q[2], w = q[3];
    float len = sqrtf(x * x + y * y + z * z + w * w);
    if (!(len > 0)) { x = y = z = 0; w = 1; len = 1; }
    x /= len; y /= len; z /= len; w /= len;
    float r[9] = {
        1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),
        2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
        2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y) };
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) o[i * 4 + j] = r[i * 3 + j] * s[j];
        o[i * 4 + 3] = t[i];
    }
}
static void m34_mul(const float *a, const float *b, float *o)
{
    float r[12];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 4; ++j)
            r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + (j == 3 ? a[i * 4 + 3] : 0.0f);
    }
    memcpy(o, r, sizeof r);
}
static void skel_world(const skel *k, const float *q, const float *s, const float *t, float *world)
{
    for (unsigned j = 0; j < k->nj; ++j) {
        float local[12];
        m34_from_trs(t + j * 3, q + j * 4, s + j * 3, local);
        int p = k->parent[j];
        if (p >= 0 && (unsigned)p < j) m34_mul(world + (size_t)p * 12, local, world + (size_t)j * 12);
        else memcpy(world + (size_t)j * 12, local, sizeof local);
    }
}

static int decode_skel(const unsigned char *d, size_t n, skel *k)
{
    memset(k, 0, sizeof *k);
    if (n < 12 + 18 || memcmp(d, "\x0e\x02\x53\x4d", 4) != 0) return 0;
    uint32_t size = be32(d + 8);
    if (size < 18 || size > n - 12) return 0;
    const unsigned char *b = d + 12;
    unsigned nj = be16(b + 2), nc = be16(b + 4), base = be16(b + 8), inv = be16(b + 10), ptbl = be16(b + 12);
    unsigned pj = (nj + 7u) & ~7u;
    if (!nj || nj > MS_MAX_JOINTS) return 0;
    if ((size_t)base + (size_t)pj * 40u > size || (size_t)inv + (size_t)nj * 48u > size ||
        (size_t)ptbl + (size_t)nj * 2u > size) return 0;
    k->nj = nj;
    k->nc = nc;
    k->names = (char (*)[64])calloc(nj, 64);
    if (nc) k->uchan_names = (char (*)[64])calloc(nc, 64);
    k->parent = (int16_t *)malloc(nj * sizeof *k->parent);
    k->q = (float *)malloc(nj * 16u); k->s = (float *)malloc(nj * 12u); k->t = (float *)malloc(nj * 12u);
    k->inv = (float *)malloc(nj * 48u); k->world = (float *)malloc(nj * 48u);
    if (!k->names || (nc && !k->uchan_names) || !k->parent || !k->q || !k->s || !k->t || !k->inv || !k->world) { skel_free(k); return 0; }
    for (unsigned j = 0; j < nj; ++j) {
        for (int c = 0; c < 4; ++c) k->q[j * 4 + c] = bef(b + base + j * 16u + c * 4u);
        for (int c = 0; c < 3; ++c) {
            k->s[j * 3 + c] = bef(b + base + pj * 16u + j * 12u + c * 4u);
            k->t[j * 3 + c] = bef(b + base + pj * 28u + j * 12u + c * 4u);
        }
        for (int c = 0; c < 12; ++c) k->inv[j * 12 + c] = bef(b + inv + j * 48u + c * 4u);
        int p = (int16_t)be16(b + ptbl + j * 2u);
        k->parent[j] = (int16_t)((p >= 0 && (unsigned)p < j) ? p : -1);
        for (int c = 0; c < 3; ++c) if (!isfinite(k->s[j * 3 + c]) || !isfinite(k->t[j * 3 + c])) { skel_free(k); return 0; }
    }
    mr r = { d, n, 12u + size };
    for (unsigned j = 0; j < nj + nc; ++j) {
        const unsigned char *s; uint32_t sl = 0;
        if (!mr_idstr(&r, &s, &sl)) { skel_free(k); return 0; }
        if (j < nj) copy_str(k->names[j], 64, s, sl);
        else if (k->uchan_names) copy_str(k->uchan_names[j - nj], 64, s, sl);
    }
    skel_world(k, k->q, k->s, k->t, k->world);
    return 1;
}

static int skel_find(const skel *k, const char *name)
{
    for (unsigned j = 0; j < k->nj; ++j) if (_stricmp(k->names[j], name) == 0) return (int)j;
    return -1;
}

static int read_skel(const char *name, skel *k)
{
    unsigned char *b = NULL; size_t n = 0;
    if (!read_kind(SH_ASSET_SKELETON, name, SH_ASSETS_READ_MAX, NULL, &b, &n)) return 0;
    int ok = decode_skel(b, n, k);
    free(b);
    return ok;
}

/* ---- md6anim (R1, big-endian, msb_stored contiguous keys) ---- */
typedef struct anim_fs {
    unsigned first[3], range[3], bits[3], next_bits;   /* R, S, T offsets from base; next_bits = UBits */
    unsigned range_end[3];                              /* rangeS, rangeT, rangeU */
    unsigned first_u, range_u, range_u_end, bits_u;     /* user-channel offsets from base */
    unsigned frame_start, frame_range;
    size_t base;
} anim_fs;
typedef struct anim {
    const unsigned char *b; size_t n;
    unsigned frames, fps, sets, flags;
    int additive;
    unsigned char map[8][256]; unsigned count[8];   /* constR constS constT constU animR animS animT animU */
    unsigned const_off[3], const_u_off;
    float start_delta_t[3], end_delta_t[3], root_delta_t[3], root_delta_dist;
    int has_root_motion;
    anim_fs *fs;
    char skeleton[MS_NAME];
} anim;

static int anim_rle(const unsigned char *b, size_t n, size_t at, unsigned char *out, unsigned *count)
{
    if (at >= n) return 0;
    unsigned total = b[at], got = 0;
    size_t p = at + 1;
    while (got < total) {
        if (p + 2 > n) return 0;
        unsigned c = b[p], s = b[p + 1];
        p += 2;
        if (!c || c > 127 || got + c > total || s + c > 256u) return 0;
        for (unsigned i = 0; i < c; ++i) out[got++] = (unsigned char)(s + i);
    }
    *count = total;
    return 1;
}

static void anim_free(anim *a) { free(a->fs); memset(a, 0, sizeof *a); }

static int is_anim_magic(const unsigned char *d, size_t n)
{
    return n >= 4 && (memcmp(d, "\x26\x02\x41\x4d", 4) == 0 || memcmp(d, "\x25\x02\x41\x4d", 4) == 0);
}

/* Container: magic 26/25 02 41 4d, two timestamps, idStr skeleton, 12 + 12 bytes of bounds, BE u32 blob size, blob. */
static int decode_anim(const unsigned char *d, size_t n, anim *a)
{
    memset(a, 0, sizeof *a);
    mr r = { d, n, 4 };
    const unsigned char *s, *blob;
    uint32_t sl = 0, total = 0;
    if (n < 16 || !is_anim_magic(d, n) || !mr_take(&r, 8, NULL) || !mr_idstr(&r, &s, &sl) ||
        !mr_take(&r, 24, NULL) || !mr_u32(&r, &total) || !mr_take(&r, total, &blob)) return 0;
    copy_str(a->skeleton, sizeof a->skeleton, s, sl);
    a->b = blob; a->n = total;
    if (total < 0xA4) return 0;
    a->flags = be16(blob + 0x0E);
    a->additive = (a->flags & 1u) != 0;
    a->frames = be16(blob + 0x10);
    a->fps = be16(blob + 0x12);
    a->sets = be16(blob + 0x14);
    unsigned fs_tbl = be16(blob + 0x18);
    a->const_off[0] = be16(blob + 0x1A); a->const_off[1] = be16(blob + 0x1C); a->const_off[2] = be16(blob + 0x1E);
    a->const_u_off = be16(blob + 0x20);
    /* startDelta (+0x28: q[4], s[4], t[4]) and endDelta (+0x58: q[4], s[4], t[4]) root motion. */
    {
        float st[3] = { bef(blob + 0x48), bef(blob + 0x4C), bef(blob + 0x50) };
        float et[3] = { bef(blob + 0x78), bef(blob + 0x7C), bef(blob + 0x80) };
        if (finite3(st[0], st[1], st[2]) && finite3(et[0], et[1], et[2])) {
            for (int c = 0; c < 3; ++c) {
                a->start_delta_t[c] = st[c];
                a->end_delta_t[c] = et[c];
                a->root_delta_t[c] = et[c] - st[c];
            }
            a->root_delta_dist = sqrtf(a->root_delta_t[0] * a->root_delta_t[0] +
                                       a->root_delta_t[1] * a->root_delta_t[1] +
                                       a->root_delta_t[2] * a->root_delta_t[2]);
            a->has_root_motion = a->root_delta_dist > 1e-3f;
        }
    }
    if (!a->frames || !a->sets || a->sets > 4096u || be16(blob + 0x90) != 1) return 0;
    for (int m = 0; m < 8; ++m)
        if (!anim_rle(blob, total, 0x90u + be16(blob + 0x94 + m * 2), a->map[m], &a->count[m])) return 0;
    for (int c = 0; c < 3; ++c) {
        size_t need = (size_t)a->const_off[c] + (size_t)a->count[c] * (c ? 12u : 6u);
        if (need > total) return 0;
    }
    if (a->count[3] && (size_t)a->const_u_off + (size_t)a->count[3] * 4u > total) return 0;
    if ((size_t)fs_tbl + ((size_t)a->sets + 1u) * 2u > total) return 0;
    a->fs = (anim_fs *)calloc(a->sets, sizeof *a->fs);
    if (!a->fs) return 0;
    unsigned prev = 0;
    for (unsigned i = 0; i < a->sets; ++i) {
        size_t base = (size_t)be16(blob + fs_tbl + i * 2u) * 16u;
        if (base + 38u > total) { anim_free(a); return 0; }
        const unsigned char *h = blob + base;
        anim_fs *f = &a->fs[i];
        f->base = base;
        for (int c = 0; c < 3; ++c) { f->first[c] = be16(h + c * 2); f->range[c] = be16(h + 8 + c * 2); f->bits[c] = be16(h + 16 + c * 2); }
        f->range_end[0] = f->range[1]; f->range_end[1] = f->range[2]; f->range_end[2] = be16(h + 14);
        f->first_u = be16(h + 6);
        f->range_u = be16(h + 14);
        f->range_u_end = f->bits[0];
        f->next_bits = be16(h + 22);
        f->bits_u = f->next_bits;
        f->frame_start = be16(h + 34);
        f->frame_range = be16(h + 36);
        if ((i == 0 && f->frame_start != 0) || (i && f->frame_start <= prev)) { anim_free(a); return 0; }
        prev = f->frame_start;
        unsigned rb = (f->frame_range + 7u) >> 3;
        for (int c = 0; c < 3; ++c) {
            unsigned cnt = a->count[4 + c];
            unsigned bend = c < 2 ? f->bits[c + 1] : f->next_bits;
            size_t fsz = (size_t)cnt * (c ? 12u : 6u);
            if (base + f->first[c] + fsz > total || f->range_end[c] < f->range[c] || base + f->range_end[c] > total ||
                bend < f->bits[c] || base + bend > total || (size_t)(bend - f->bits[c]) != (size_t)rb * cnt) {
                anim_free(a); return 0;
            }
        }
        if (a->count[7]) {
            if (base + f->first_u + (size_t)a->count[7] * 4u > total ||
                f->range_u_end < f->range_u || base + f->range_u_end > total ||
                base + f->bits_u + (size_t)rb * a->count[7] > total) {
                anim_free(a); return 0;
            }
        }
    }
    return 1;
}

static void dequant3(unsigned v0, unsigned v1, unsigned v2, float *q)
{
    const float QS = 2.0f * 0.70710678118f / 32767.0f, QO = 0.70710678118f;
    unsigned idx = (((v0 >> 1) | (v1 & 0x8000u)) >> 14) & 3u;
    float c[4] = { (v0 & 0x7fff) * QS - QO, (v1 & 0x7fff) * QS - QO, (v2 & 0x7fff) * QS - QO, 0 };
    float sum = c[0] * c[0] + c[1] * c[1] + c[2] * c[2];
    c[3] = sqrtf(sum < 1.0f ? 1.0f - sum : 0.0f);
    for (int k = 0; k < 4; ++k) q[k] = c[(idx + (unsigned)k) & 3u];
    float len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (len > 0) for (int k = 0; k < 4; ++k) q[k] /= len;
}

/* One channel value: R as a quaternion from three u16, S/T as three f32. `tag` < 0 is the set's first value,
 * -2 the next set's first value, otherwise a range entry. Returns 0 when the entry lies outside its table. */
static int anim_value(const anim *a, unsigned set, int c, unsigned ordinal, long tag, float *out)
{
    const anim_fs *f = &a->fs[set];
    const unsigned char *b = a->b;
    size_t at;
    if (tag == -2) { if (set + 1 >= a->sets) return 0; f = &a->fs[set + 1]; tag = -1; }
    if (tag < 0) at = f->base + f->first[c] + (size_t)ordinal * (c ? 12u : 6u);
    else {
        at = f->base + f->range[c] + (size_t)tag * (c ? 12u : 6u);
        if (at + (c ? 12u : 6u) > f->base + f->range_end[c]) return 0;
    }
    if (at + (c ? 12u : 6u) > a->n) return 0;
    if (!c) dequant3(be16(b + at), be16(b + at + 2), be16(b + at + 4), out);
    else for (int k = 0; k < 3; ++k) out[k] = bef(b + at + k * 4u);
    return 1;
}

/* Samples every animated joint of channel c at one frame into q (R) or v (S, T) indexed by skeleton joint. */
static void anim_channel(const anim *a, unsigned frame, int c, float *q, float *v, unsigned nj)
{
    unsigned set = 0;
    for (unsigned i = 0; i < a->sets; ++i) if (a->fs[i].frame_start <= frame) set = i;
    const anim_fs *f = &a->fs[set];
    unsigned rel = frame - f->frame_start, fr = f->frame_range, rb = (fr + 7u) >> 3;
    unsigned cnt = a->count[4 + c];
    const unsigned char *bits = a->b + f->base + f->bits[c];
    long cursor = 0;
    for (unsigned k = 0; k < cnt; ++k) {
        const unsigned char *rec = bits + (size_t)k * rb;
        /* Keys: frame 0 = first value, then each set bit position (1..fr-1) with the next range entry, then fr
         * = the next set's first value when there is one. */
        long lo_pos = 0, hi_pos = -1, lo_tag = -1, hi_tag = -1, entry = cursor;
        for (unsigned pos = 1; pos < fr; ++pos) {
            if (!(rec[pos >> 3] & (0x80u >> (pos & 7u)))) continue;
            if ((long)pos <= (long)rel) { lo_pos = pos; lo_tag = entry; }
            if ((long)pos >= (long)rel && hi_pos < 0) { hi_pos = pos; hi_tag = entry; }
            entry++;
        }
        cursor = entry;
        if (hi_pos < 0 && set + 1 < a->sets) { hi_pos = fr; hi_tag = -2; }
        unsigned j = a->map[4 + c][k];
        if (j >= nj) continue;
        float x[4], y[4];
        if (!anim_value(a, set, c, k, lo_tag, x)) continue;
        if (hi_pos < 0 || hi_pos == lo_pos || !anim_value(a, set, c, k, hi_tag, y)) {
            if (!c) memcpy(q + j * 4, x, 16); else memcpy(v + j * 3, x, 12);
            continue;
        }
        float t = (float)((long)rel - lo_pos) / (float)(hi_pos - lo_pos);
        if (!c) {
            if (x[0] * y[0] + x[1] * y[1] + x[2] * y[2] + x[3] * y[3] < 0) for (int i = 0; i < 4; ++i) y[i] = -y[i];
            float o[4], len = 0;
            for (int i = 0; i < 4; ++i) { o[i] = x[i] + (y[i] - x[i]) * t; len += o[i] * o[i]; }
            len = sqrtf(len);
            if (len > 0) for (int i = 0; i < 4; ++i) o[i] /= len;
            memcpy(q + j * 4, o, 16);
        } else {
            for (int i = 0; i < 3; ++i) v[j * 3 + i] = x[i] + (y[i] - x[i]) * t;
        }
    }
}

/* Local pose of the clip's skeleton at a frame: bind, then the clip's constants, then its animated channels. */
static void anim_local(const anim *a, const skel *k, unsigned frame, float *q, float *s, float *t)
{
    unsigned nj = k->nj;
    memcpy(q, k->q, nj * 16u); memcpy(s, k->s, nj * 12u); memcpy(t, k->t, nj * 12u);
    const unsigned char *b = a->b;
    for (unsigned i = 0; i < a->count[0]; ++i) {
        unsigned j = a->map[0][i];
        size_t at = a->const_off[0] + i * 6u;
        if (j < nj) dequant3(be16(b + at), be16(b + at + 2), be16(b + at + 4), q + j * 4);
    }
    for (int c = 1; c < 3; ++c)
        for (unsigned i = 0; i < a->count[c]; ++i) {
            unsigned j = a->map[c][i];
            if (j >= nj) continue;
            for (int e = 0; e < 3; ++e) (c == 1 ? s : t)[j * 3 + e] = bef(b + a->const_off[c] + i * 12u + e * 4u);
        }
    if (frame >= a->frames) frame = a->frames - 1;
    anim_channel(a, frame, 0, q, NULL, nj);
    anim_channel(a, frame, 1, NULL, s, nj);
    anim_channel(a, frame, 2, NULL, t, nj);
}

static int anim_user_value(const anim *a, unsigned set, unsigned ordinal, long tag, float *out)
{
    const anim_fs *f = &a->fs[set];
    size_t at;
    if (tag == -2) { if (set + 1 >= a->sets) return 0; f = &a->fs[set + 1]; tag = -1; }
    if (tag < 0) at = f->base + f->first_u + (size_t)ordinal * 4u;
    else {
        at = f->base + f->range_u + (size_t)tag * 4u;
        if (at + 4u > f->base + f->range_u_end) return 0;
    }
    if (at + 4u > a->n) return 0;
    float v = bef(a->b + at);
    *out = isfinite(v) ? v : 0.0f;
    return 1;
}

static void anim_user_channels(const anim *a, unsigned frame, float *u, unsigned nu)
{
    memset(u, 0, (size_t)nu * sizeof(float));
    for (unsigned i = 0; i < a->count[3]; ++i) {
        unsigned ch = a->map[3][i];
        if (ch < nu && (size_t)a->const_u_off + (size_t)i * 4u + 4u <= a->n) {
            float v = bef(a->b + a->const_u_off + (size_t)i * 4u);
            u[ch] = isfinite(v) ? v : 0.0f;
        }
    }
    if (!a->count[7]) return;
    if (frame >= a->frames) frame = a->frames - 1;
    unsigned set = 0;
    for (unsigned i = 0; i < a->sets; ++i) if (a->fs[i].frame_start <= frame) set = i;
    const anim_fs *f = &a->fs[set];
    unsigned rel = frame - f->frame_start, fr = f->frame_range, rb = (fr + 7u) >> 3;
    const unsigned char *bits = a->b + f->base + f->bits_u;
    long cursor = 0;
    for (unsigned k = 0; k < a->count[7]; ++k) {
        const unsigned char *rec = bits + (size_t)k * rb;
        long lo_pos = 0, hi_pos = -1, lo_tag = -1, hi_tag = -1, entry = cursor;
        for (unsigned pos = 1; pos < fr; ++pos) {
            if (!(rec[pos >> 3] & (0x80u >> (pos & 7u)))) continue;
            if ((long)pos <= (long)rel) { lo_pos = pos; lo_tag = entry; }
            if ((long)pos >= (long)rel && hi_pos < 0) { hi_pos = pos; hi_tag = entry; }
            entry++;
        }
        cursor = entry;
        if (hi_pos < 0 && set + 1 < a->sets) { hi_pos = fr; hi_tag = -2; }
        unsigned ch = a->map[7][k];
        if (ch >= nu) continue;
        float x = 0.0f, y = 0.0f;
        if (!anim_user_value(a, set, k, lo_tag, &x)) continue;
        if (hi_pos < 0 || hi_pos == lo_pos || !anim_user_value(a, set, k, hi_tag, &y)) { u[ch] = x; continue; }
        float t = (float)((long)rel - lo_pos) / (float)(hi_pos - lo_pos);
        u[ch] = x + (y - x) * t;
    }
}

/* Why a clip did not decode: the cook writes a "_defaulted_" stand-in (no joints, no motion) for a clip
 * whose source was missing, and that is not an encoding the viewer lacks. */
static const char *anim_why(const unsigned char *b, size_t n)
{
    static const char tag[] = "_defaulted_";
    for (size_t i = 0; b && i + sizeof tag - 1 <= n && i < 64; ++i)
        if (memcmp(b + i, tag, sizeof tag - 1) == 0)
            return "This clip is a stand-in the game built for a missing animation: it holds no joints or motion.";
    return "This clip uses an encoding the viewer cannot play.";
}

/* ===================================================================================== decl parsing */
typedef struct clip { char name[MS_NAME]; char anim[MS_NAME]; } clip;
typedef struct tag_def { char name[96]; char parent[64]; char prop[MS_NAME]; float trans[3], rot[4]; } tag_def;
typedef struct md6def {
    char mesh[MS_NAME];
    char inherit[MS_NAME], clip_parent[MS_NAME];
    clip *clips; unsigned nclips;
    tag_def *tags; unsigned ntags;
    hidden_names hidden;
} md6def;

static void md6def_free(md6def *d) { free(d->clips); free(d->tags); memset(d, 0, sizeof *d); }

static void tk_copy(const tk *t, char *dst, size_t cap) { copy_str(dst, cap, (const unsigned char *)t->s, t->n); }

/* Reads up to `want` numbers inside ( ... ) after the current token. */
static int read_tuple(lx *l, float *v, int want)
{
    tk t = lx_next(l);
    if (t.k != TK_LPAR) return 0;
    int got = 0;
    for (;;) {
        t = lx_next(l);
        if (t.k == TK_RPAR || t.k == TK_END) break;
        float f;
        if (t.k == TK_PUNCT) continue;
        if (tk_number(&t, &f) && got < want) v[got++] = f;
    }
    return got == want;
}

static int md6def_parse(const char *txt, size_t len, md6def *d)
{
    memset(d, 0, sizeof *d);
    lx l = { txt, len, 0 };
    wk w; memset(&w, 0, sizeof w);
    tk prev = { TK_END, NULL, 0 }, prev2 = prev;
    clip cur_clip; tag_def cur_tag;
    memset(&cur_clip, 0, sizeof cur_clip); memset(&cur_tag, 0, sizeof cur_tag);
    unsigned clip_cap = 0, tag_cap = 0;
    for (;;) {
        tk t = lx_next(&l);
        if (t.k == TK_END) break;
        if (t.k == TK_OPEN) {
            if (w.depth >= WK_DEPTH) { w.overflow++; }
            else {
                wk_frame *f = &w.f[w.depth];
                memset(f, 0, sizeof *f);
                if (prev.k == TK_STR) { tk_copy(&prev, f->label, sizeof f->label); if (prev2.k == TK_WORD) tk_copy(&prev2, f->name, sizeof f->name); }
                else if (prev.k == TK_WORD) {
                    float num;
                    if (tk_number(&prev, &num) && prev2.k == TK_WORD) tk_copy(&prev2, f->name, sizeof f->name);
                    else tk_copy(&prev, f->name, sizeof f->name);
                }
                w.depth++;
                if (w.depth == 3 && wk_at(&w, 1, "aliases") && wk_at(&w, 2, "alias")) memset(&cur_clip, 0, sizeof cur_clip);
                if (w.depth == 4 && wk_at(&w, 1, "props") && wk_at(&w, 2, "prop") && wk_at(&w, 3, "tag")) {
                    memset(&cur_tag, 0, sizeof cur_tag);
                    cur_tag.rot[3] = 1;
                    copy_str(cur_tag.name, sizeof cur_tag.name, (const unsigned char *)w.f[3].label, strlen(w.f[3].label));
                    copy_str(cur_tag.prop, sizeof cur_tag.prop, (const unsigned char *)w.f[2].label, strlen(w.f[2].label));
                }
            }
        } else if (t.k == TK_CLOSE) {
            if (w.overflow) w.overflow--;
            else if (w.depth > 0) {
                if (w.depth == 3 && wk_at(&w, 1, "aliases") && wk_at(&w, 2, "alias") && cur_clip.anim[0] &&
                    d->nclips < MS_MAX_CLIPS && grow((void **)&d->clips, &clip_cap, d->nclips + 1u, sizeof(clip), MS_MAX_CLIPS)) {
                    int dup = 0;
                    for (unsigned i = 0; i < d->nclips && !dup; ++i) dup = _stricmp(d->clips[i].anim, cur_clip.anim) == 0;
                    if (!dup) { if (!cur_clip.name[0]) strncpy_s(cur_clip.name, sizeof cur_clip.name, cur_clip.anim, _TRUNCATE); d->clips[d->nclips++] = cur_clip; }
                }
                if (w.depth == 4 && wk_at(&w, 1, "props") && wk_at(&w, 2, "prop") && wk_at(&w, 3, "tag") && cur_tag.name[0] &&
                    d->ntags < MS_MAX_TAGS && grow((void **)&d->tags, &tag_cap, d->ntags + 1u, sizeof(tag_def), MS_MAX_TAGS))
                    d->tags[d->ntags++] = cur_tag;
                w.depth--;
            }
        } else if (!w.overflow) {
            if (t.k == TK_WORD && w.depth == 2 && wk_at(&w, 1, "init") && (tk_is(&t, "mesh") || tk_is(&t, "inherit"))) {
                char *dst = tk_is(&t, "mesh") ? d->mesh : d->inherit;
                tk v = lx_next(&l);
                if (v.k == TK_PUNCT) v = lx_next(&l);
                if ((v.k == TK_STR || v.k == TK_WORD) && !dst[0]) tk_copy(&v, dst, MS_NAME);
                prev2 = prev; prev = v;
                continue;
            }
            if (t.k == TK_WORD && w.depth == 3 && wk_at(&w, 1, "aliases") && wk_at(&w, 2, "alias") && (tk_is(&t, "name") || tk_is(&t, "anim"))) {
                int is_name = tk_is(&t, "name");
                tk v = lx_next(&l);
                if (v.k == TK_PUNCT) v = lx_next(&l);
                if (v.k == TK_STR || v.k == TK_WORD) tk_copy(&v, is_name ? cur_clip.name : cur_clip.anim, MS_NAME);
                prev2 = prev; prev = v;
                continue;
            }
            if (t.k == TK_WORD && w.depth == 4 && wk_at(&w, 1, "props") && wk_at(&w, 2, "prop") && wk_at(&w, 3, "tag")) {
                if (tk_is(&t, "trans")) { read_tuple(&l, cur_tag.trans, 3); prev2 = prev; prev.k = TK_RPAR; continue; }
                if (tk_is(&t, "rot")) { read_tuple(&l, cur_tag.rot, 4); prev2 = prev; prev.k = TK_RPAR; continue; }
                if (tk_is(&t, "parent")) {
                    tk v = lx_next(&l);
                    if (v.k == TK_PUNCT) v = lx_next(&l);
                    if (v.k == TK_STR || v.k == TK_WORD) tk_copy(&v, cur_tag.parent, sizeof cur_tag.parent);
                    prev2 = prev; prev = v;
                    continue;
                }
            }
            /* Surfaces the damage and highlight kits show only on demand (prefabpreview's rule). */
            if (t.k == TK_STR && w.depth == 3 && wk_at(&w, 1, "meshKits") &&
                (wk_at(&w, 2, "Gore") || wk_at(&w, 2, "Melee_Highlight")) && d->hidden.n < MS_HIDDEN && t.n < 96) {
                tk_copy(&t, d->hidden.name[d->hidden.n], 96);
                d->hidden.n++;
            }
        }
        prev2 = prev; prev = t;
    }
    return d->mesh[0] != 0 || d->inherit[0] != 0;
}

/* skins decl: { variant { "from" "to" ... } ... }; a variant's index is its order (customSkinIndex). */
typedef struct skin_pair { char from[MS_NAME], to[MS_NAME]; } skin_pair;
typedef struct skin_variant { char name[96]; unsigned first, count; } skin_variant;
typedef struct skins {
    skin_variant v[MS_MAX_VARIANTS]; unsigned nv;
    skin_pair *pairs; unsigned np, pcap;
} skins;

static void skins_free(skins *s) { free(s->pairs); memset(s, 0, sizeof *s); }

static int skins_parse(const char *txt, size_t len, skins *s)
{
    memset(s, 0, sizeof *s);
    lx l = { txt, len, 0 };
    int depth = 0, pending = 0;
    tk prev = { TK_END, NULL, 0 };
    char from[MS_NAME];
    for (;;) {
        tk t = lx_next(&l);
        if (t.k == TK_END) break;
        if (t.k == TK_OPEN) {
            depth++;
            if (depth == 2 && s->nv < MS_MAX_VARIANTS) {
                skin_variant *v = &s->v[s->nv++];
                memset(v, 0, sizeof *v);
                if (prev.k == TK_WORD || prev.k == TK_STR) tk_copy(&prev, v->name, sizeof v->name);
                v->first = s->np;
                pending = 0;
            }
        } else if (t.k == TK_CLOSE) {
            depth--;
            if (depth < 0) break;
        } else if (depth == 2 && s->nv && (t.k == TK_STR || t.k == TK_WORD)) {
            if (!pending) { tk_copy(&t, from, sizeof from); pending = 1; }
            else {
                pending = 0;
                if (s->np < MS_MAX_PAIRS && grow((void **)&s->pairs, &s->pcap, s->np + 1u, sizeof(skin_pair), MS_MAX_PAIRS)) {
                    strncpy_s(s->pairs[s->np].from, MS_NAME, from, _TRUNCATE);
                    tk_copy(&t, s->pairs[s->np].to, MS_NAME);
                    s->np++;
                    s->v[s->nv - 1].count++;
                }
            }
        }
        prev = t;
    }
    return 1;
}

/* The first quoted string (or word) after `field` anywhere in the decl. */
static int decl_field(const char *txt, size_t len, const char *field, char *out, size_t cap)
{
    lx l = { txt, len, 0 };
    for (;;) {
        tk t = lx_next(&l);
        if (t.k == TK_END) return 0;
        if (t.k == TK_WORD && tk_is(&t, field)) {
            tk v = lx_next(&l);
            if (v.k == TK_PUNCT) v = lx_next(&l);
            if ((v.k == TK_STR || v.k == TK_WORD) && v.n) { tk_copy(&v, out, cap); return 1; }
        }
    }
}

/* ===================================================================================== resolution */
static int read_text(int kind, const char *name, char **txt, size_t *len, sh_imgpreview_record *rec)
{
    unsigned char *b = NULL;
    if (!read_kind(kind, name, SH_ASSETS_DECL_MAX, rec, &b, len)) return 0;
    *txt = (char *)b;
    return 1;
}

/* "a/b/c.md6mesh" -> "a/b/c" in out. */
static void strip_ext(const char *s, char *out, size_t cap)
{
    strncpy_s(out, cap, s ? s : "", _TRUNCATE);
    char *dot = strrchr(out, '.'), *slash = strrchr(out, '/');
    if (dot && (!slash || dot > slash)) *dot = 0;
}

/* The clip folder for a skeleton: md6/<x>/assets/mesh/<n>.md6skl -> md6/<x>/; else the skeleton's folder. */
static void skeleton_clip_root(const char *skeleton, char *out, size_t cap)
{
    strncpy_s(out, cap, skeleton ? skeleton : "", _TRUNCATE);
    char *p = strstr(out, "/assets/");
    if (p) { p[1] = 0; return; }
    char *slash = strrchr(out, '/');
    if (slash) slash[1] = 0; else out[0] = 0;
}

/* An animWeb declares its models in props/modelInfos as ordered model/skin pairs.
 * Only the bindings are cached. Clip lists read the selected webs on demand. */
typedef struct web_binding { char model[MS_NAME], web[MS_NAME]; int slot; } web_binding;
typedef struct web_bindings { web_binding *rows; unsigned count, cap; } web_bindings;
static SRWLOCK web_lock = SRWLOCK_INIT;
static web_bindings web_index;
static uint32_t web_generation;

static int web_models(lx *l)
{
    int depth = 0, props = 0;
    tk prev = {0};
    for (;;) {
        tk t = lx_next(l);
        if (t.k == TK_END) return 0;
        if (t.k == TK_OPEN) {
            if (depth == 1) props = tk_is(&prev, "props");
            if (depth == 2 && props && tk_is(&prev, "modelInfos")) return 1;
            depth++;
        } else if (t.k == TK_CLOSE) depth--;
        if (t.k != TK_PUNCT) prev = t;
    }
}

static int web_bind(web_bindings *list, const web_binding *row)
{
    if (!list->cap) {
        list->rows = malloc(4 * sizeof *row);
        if (!list->rows) return 0;
        list->cap = 4;
    }
    if (!grow((void **)&list->rows, &list->cap, list->count + 1, sizeof *row, UINT_MAX)) return 0;
    list->rows[list->count++] = *row;
    return 1;
}

static int index_web_models(void)
{
    char *names = sh_imgpreview_list(SH_ASSET_ANIMATION);
    if (!names) return 0;
    web_bindings next = {0};
    int ok = 1;
    for (char *name = names; *name && ok;) {
        char *end = strchr(name, '\n');
        if (end) *end = 0;
        sh_imgpreview_record rec;
        char *txt = NULL; size_t len = 0;
        if (!ends_with(name, ".md6anim") && sh_asset_lookup(SH_ASSET_ANIMATION, name, &rec) &&
            strcmp(rec.type, "animWeb") == 0 && read_text(SH_ASSET_ANIMATION, name, &txt, &len, NULL)) {
            lx l = {txt, len, 0};
            if (web_models(&l)) {
                for (int i = 0;; i++) {
                    tk model = lx_next(&l), skin = lx_next(&l);
                    if (model.k != TK_STR || skin.k != TK_STR) break;
                    web_binding row = {0};
                    tk_copy(&model, row.model, sizeof row.model);
                    strncpy_s(row.web, sizeof row.web, name, _TRUNCATE);
                    row.slot = i;
                    if (!(ok = web_bind(&next, &row))) break;
                }
            }
            free(txt);
        }
        if (!end) break;
        name = end + 1;
    }
    sh_iface_text_free(names);
    if (!ok) { free(next.rows); return 0; }
    free(web_index.rows);
    web_index = next;
    web_generation = sh_archive_generation();
    return 1;
}

static int model_webs(const char *model, const char *parent, web_bindings *matches)
{
    AcquireSRWLockExclusive(&web_lock);
    int ok = (web_generation && web_generation == sh_archive_generation()) || index_web_models();
    for (int pass = 0; ok && pass < 2 && !matches->count; pass++) {
        const char *wanted = pass ? parent : model;
        if (!*wanted) continue;
        for (unsigned i = 0; ok && i < web_index.count; i++)
            if (sh_path_eq(wanted, web_index.rows[i].model)) ok = web_bind(matches, &web_index.rows[i]);
    }
    ReleaseSRWLockExclusive(&web_lock);
    return ok;
}

/* The animWeb an md6Def plays under, by the naming the game uses (zion/<path>/base/<n>.md6 is driven by
 * zion/<path>): the md6Def's stem and up to three parent folders, the first that is an indexed animWeb. */
static int find_animweb(const char *md6, char *out, size_t cap)
{
    char cand[MS_NAME];
    sh_imgpreview_record rec;
    strip_ext(md6, cand, sizeof cand);
    for (int up = 0; up < 4 && cand[0]; ++up) {
        if (sh_asset_lookup(SH_ASSET_ANIMATION, cand, &rec) && rec.type && strcmp(rec.type, "animWeb") == 0) {
            strncpy_s(out, cap, rec.name ? rec.name : "", _TRUNCATE);
            return 1;
        }
        char *slash = strrchr(cand, '/');
        if (!slash) break;
        *slash = 0;
    }
    return 0;
}

/* A clip model with collision data: a palette module's maps/modules/<family>/<name>/_combo/world.bcm (the page's
 * abModuleClip rule), the cm row of the same name, or <stem>.bcm. */
static int find_collision(const char *model, char *out, size_t cap)
{
    static const char palette[] = "maps/modules/palettes/mega_blessed/";
    sh_imgpreview_record rec;
    char cand[MS_NAME];
    size_t pl = sizeof palette - 1;
    if (_strnicmp(model, palette, pl) == 0 && ends_with(model, ".bmodel") && strchr(model + pl, '/')) {
        _snprintf_s(cand, sizeof cand, _TRUNCATE, "maps/modules/%.*s/_combo/world.bcm",
                    (int)(strlen(model) - pl - 7u), model + pl);
        if (sh_asset_lookup(SH_ASSET_CLIPMODEL, cand, &rec) && rec.usz > 61) {
            strncpy_s(out, cap, rec.name ? rec.name : "", _TRUNCATE);
            return 1;
        }
    }
    if (sh_asset_lookup(SH_ASSET_CLIPMODEL, model, &rec) && rec.usz > 61) {
        strncpy_s(out, cap, rec.name ? rec.name : "", _TRUNCATE);
        return 1;
    }
    strip_ext(model, cand, sizeof cand);
    strncat_s(cand, sizeof cand, ".bcm", _TRUNCATE);
    if (sh_asset_lookup(SH_ASSET_CLIPMODEL, cand, &rec) && rec.usz > 61) {
        strncpy_s(out, cap, rec.name ? rec.name : "", _TRUNCATE);
        return 1;
    }
    return 0;
}

/* What a selection resolves to: the md6Def (or none), its mesh, skeleton, skins decl and clip. */
typedef struct target {
    sh_imgpreview_record rec;
    char type[48];
    char md6[MS_NAME], mesh[MS_NAME], skeleton[MS_NAME], skins[MS_NAME], animweb[MS_NAME], clip[MS_NAME];
    md6def def;
    int have_def;
} target;

static void target_free(target *t) { md6def_free(&t->def); }

/* `init { inherit "parent.md6" }` takes the parent's mesh, and its clips, tags and hidden surfaces where
 * the child declares none of its own (the sync-entity and variant md6Defs are written this way). */
static void md6def_inherit(md6def *d, int depth)
{
    if (!d->inherit[0] || depth > 4) return;
    char *txt = NULL; size_t len = 0;
    md6def p;
    if (!read_text(SH_ASSET_MODEL, d->inherit, &txt, &len, NULL)) return;
    int ok = md6def_parse(txt, len, &p);
    free(txt);
    if (!ok) { md6def_free(&p); return; }
    md6def_inherit(&p, depth + 1);
    if (!d->mesh[0]) strncpy_s(d->mesh, sizeof d->mesh, p.mesh, _TRUNCATE);
    if (!d->nclips) strncpy_s(d->clip_parent, sizeof d->clip_parent, p.clip_parent[0] ? p.clip_parent : d->inherit, _TRUNCATE);
    if (!d->nclips) { clip *c = d->clips; d->clips = p.clips; d->nclips = p.nclips; p.clips = c; p.nclips = 0; }
    if (!d->ntags) { tag_def *g = d->tags; d->tags = p.tags; d->ntags = p.ntags; p.tags = g; p.ntags = 0; }
    if (!d->hidden.n) d->hidden = p.hidden;
    md6def_free(&p);
}

static int load_md6def(target *t, const char *name)
{
    char *txt = NULL; size_t len = 0;
    if (!read_text(SH_ASSET_MODEL, name, &txt, &len, NULL)) return 0;
    int ok = md6def_parse(txt, len, &t->def);
    free(txt);
    if (ok) md6def_inherit(&t->def, 0);
    if (ok && !t->def.mesh[0]) ok = 0;
    if (!ok) { md6def_free(&t->def); return 0; }
    strncpy_s(t->md6, sizeof t->md6, name, _TRUNCATE);
    strncpy_s(t->mesh, sizeof t->mesh, t->def.mesh, _TRUNCATE);
    t->have_def = 1;
    return 1;
}

/* The md6mesh's skeleton name, read from its header without decoding the geometry. */
static int mesh_skeleton(const char *mesh, char *out, size_t cap)
{
    unsigned char *b = NULL; size_t n = 0;
    if (!read_kind(SH_IMGPREVIEW_BASEMODEL_KIND, mesh, SH_ASSETS_READ_MAX, NULL, &b, &n)) return 0;
    mr r = { b, n, 12 };
    const unsigned char *s; uint32_t sl = 0;
    int ok = n > 16 && memcmp(b, "\x2b\x02\x4d\x4d", 4) == 0 && mr_idstr(&r, &s, &sl) && sl;
    if (ok) copy_str(out, cap, s, sl);
    free(b);
    return ok;
}

static void fill_rig(target *t)
{
    if (t->mesh[0] && !t->skeleton[0]) mesh_skeleton(t->mesh, t->skeleton, sizeof t->skeleton);
    if (t->mesh[0] && !t->skins[0]) {
        char stem[MS_NAME];
        strip_ext(t->mesh, stem, sizeof stem);
        if (sh_asset_has(SH_ASSET_SKIN, stem)) strncpy_s(t->skins, sizeof t->skins, stem, _TRUNCATE);
    }
    if (t->md6[0] && !t->animweb[0]) find_animweb(t->md6, t->animweb, sizeof t->animweb);
}

/* Resolves the request's selection. Returns 0 with a sentence when the row is missing. */
static int resolve(const sh_asset_request *req, target *t, char *why, size_t why_cap)
{
    memset(t, 0, sizeof *t);
    if (!sh_asset_lookup(req->kind, req->name, &t->rec))
        return sh_asset_fail(why, why_cap, "This asset is not in the game's files.");
    strncpy_s(t->type, sizeof t->type, t->rec.type ? t->rec.type : "", _TRUNCATE);
    const char *name = t->rec.name;
    char *txt = NULL; size_t len = 0;
    if (strcmp(t->type, "_defaulted_") == 0 || strcmp(name, "_defaulted_") == 0)
        return sh_asset_fail(why, why_cap, "This is the stand-in the game builds when an asset is missing; it holds nothing to show.");
    if (!t->rec.usz && (strcmp(t->type, "md6Def") == 0 || strcmp(t->type, "skeleton") == 0 || strcmp(t->type, "anim") == 0 ||
                        strcmp(t->type, "skins") == 0 || strcmp(t->type, "animWeb") == 0 || strcmp(t->type, "articulatedFigure") == 0))
        return sh_asset_fail(why, why_cap, "This declaration is empty: the game keeps nothing under this name.");
    if (strcmp(t->type, "baseModel") == 0) {
        strncpy_s(t->mesh, sizeof t->mesh, name, _TRUNCATE);
    } else if (strcmp(t->type, "md6Def") == 0) {
        if (!load_md6def(t, name)) return sh_asset_fail(why, why_cap, "This model's declaration names no mesh the viewer can read.");
    } else if (strcmp(t->type, "skeleton") == 0) {
        char stem[MS_NAME];
        strncpy_s(t->skeleton, sizeof t->skeleton, name, _TRUNCATE);
        strip_ext(name, stem, sizeof stem);
        strncat_s(stem, sizeof stem, ".md6mesh", _TRUNCATE);
        if (sh_asset_has(SH_IMGPREVIEW_BASEMODEL_KIND, stem)) strncpy_s(t->mesh, sizeof t->mesh, stem, _TRUNCATE);
    } else if (strcmp(t->type, "anim") == 0) {
        unsigned char *b = NULL; size_t n = 0;
        strncpy_s(t->clip, sizeof t->clip, name, _TRUNCATE);
        /* The clip's rig is named right after the container's two timestamps. */
        if (read_kind(SH_ASSET_ANIMATION, name, SH_ASSETS_READ_MAX, NULL, &b, &n)) {
            mr r = { b, n, 12 };
            const unsigned char *s; uint32_t sl = 0;
            if (n > 16 && is_anim_magic(b, n) && mr_idstr(&r, &s, &sl)) copy_str(t->skeleton, sizeof t->skeleton, s, sl);
            free(b);
        }
        if (t->skeleton[0]) {
            char stem[MS_NAME];
            strip_ext(t->skeleton, stem, sizeof stem);
            strncat_s(stem, sizeof stem, ".md6mesh", _TRUNCATE);
            if (sh_asset_has(SH_IMGPREVIEW_BASEMODEL_KIND, stem)) strncpy_s(t->mesh, sizeof t->mesh, stem, _TRUNCATE);
        }
    } else if (strcmp(t->type, "animWeb") == 0 || strcmp(t->type, "articulatedFigure") == 0 || strcmp(t->type, "skins") == 0) {
        if (!read_text(req->kind, name, &txt, &len, NULL)) return sh_asset_fail(why, why_cap, "This asset could not be read from the game's files.");
        if (strcmp(t->type, "skins") == 0) {
            char mesh[MS_NAME];
            strncpy_s(t->skins, sizeof t->skins, name, _TRUNCATE);
            _snprintf_s(mesh, sizeof mesh, _TRUNCATE, "%s.md6mesh", name);
            if (sh_asset_has(SH_IMGPREVIEW_BASEMODEL_KIND, mesh)) strncpy_s(t->mesh, sizeof t->mesh, mesh, _TRUNCATE);
        } else {
            char md6[MS_NAME] = "";
            lx l = { txt, len, 0 };
            if (strcmp(t->type, "articulatedFigure") == 0) decl_field(txt, len, "model", md6, sizeof md6);
            else if (web_models(&l)) {
                tk model = lx_next(&l);
                if (model.k == TK_STR) tk_copy(&model, md6, sizeof md6);
            }
            if (strcmp(t->type, "animWeb") == 0) strncpy_s(t->animweb, sizeof t->animweb, name, _TRUNCATE);
            if (md6[0]) load_md6def(t, md6);
        }
        free(txt);
    }
    fill_rig(t);
    return 1;
}

/* ===================================================================================== JSON pieces */
static void emit_surfaces(sh_text_buf *o, const ms_mesh *m)
{
    j_key(o, "surfaces"); sh_text_append(o, "[", 1);
    for (uint32_t i = 0; i < m->ns; ++i) {
        const ms_surface *s = &m->surf[i];
        if (i) sh_text_append(o, ",", 1);
        sh_text_append(o, "{", 1);
        sh_asset_json_key(o, "name", 0); sh_asset_json_string(o, s->name);
        j_str(o, "material", s->material);
        j_int(o, "first", s->first);
        j_int(o, "count", s->count);
        if (s->hidden) j_bool(o, "hidden", 1);
        if (s->blend_count) j_int(o, "blendShapeCount", s->blend_count);
        sh_text_append(o, "}", 1);
    }
    sh_text_append(o, "]", 1);
}

static void emit_mesh(sh_text_buf *o, const ms_mesh *m)
{
    j_nums(o, "bounds", m->bounds, 6);
    j_int(o, "vertexCount", m->nv);
    j_int(o, "triangleCount", m->ni / 3u);
    j_int(o, "sourceTriangles", m->source_tris);
    j_bool(o, "clustered", m->clustered);
    j_bool(o, "points", m->points);
    j_bool(o, "skinned", m->skinned);
    if (m->hidden_surfaces) j_int(o, "hiddenSurfaces", m->hidden_surfaces);
    if (m->has_vcol && m->col) j_bool(o, "hasVertexColors", 1);
    if (m->nblends) {
        j_int(o, "blendShapeCount", m->nblends);
        j_key(o, "blendShapes"); sh_text_append(o, "[", 1);
        for (uint32_t i = 0; i < m->nblends; ++i) {
            if (i) sh_text_append(o, ",", 1);
            sh_asset_json_string(o, m->blend_names ? m->blend_names[i] : "");
        }
        sh_text_append(o, "]", 1);
    }
    if (m->npieces) {
        j_int(o, "pieceCount", m->npieces);
        j_key(o, "pieces"); sh_text_append(o, "[", 1);
        for (uint32_t i = 0; i < m->npieces; ++i) {
            if (i) sh_text_append(o, ",", 1);
            sh_text_append(o, "{", 1);
            sh_asset_json_key(o, "trans", 0);
            sh_text_append(o, "[", 1);
            for (int c = 0; c < 3; ++c) { if (c) sh_text_append(o, ",", 1); j_num(o, m->pieces[i].trans[c]); }
            sh_text_append(o, "]", 1);
            j_nums(o, "bounds", m->pieces[i].bounds, 6);
            sh_text_append(o, "}", 1);
        }
        sh_text_append(o, "]", 1);
    }
    emit_surfaces(o, m);
    j_b64(o, "positions", m->pos, (size_t)m->nv * 12u);
    j_b64(o, "normals", m->nrm, (size_t)m->nv * 4u);
    j_b64(o, "uvs", m->uv, (size_t)m->nv * 8u);
    j_b64(o, "indices", m->idx, (size_t)m->ni * 4u);
    if (m->has_vcol && m->col) j_b64(o, "colors", m->col, (size_t)m->nv * 4u);
    if (m->npieces && m->piece_id) j_b64(o, "pieceIds", m->piece_id, (size_t)m->nv * 2u);
    if (m->skinned) {
        j_b64(o, "joints", m->jnt, (size_t)m->nv * 8u);
        j_b64(o, "weights", m->wgt, (size_t)m->nv * 4u);
    }
}

static void emit_skeleton(sh_text_buf *o, const char *name, const skel *k)
{
    j_key(o, "rig"); sh_text_append(o, "{", 1);
    sh_asset_json_key(o, "name", 0); sh_asset_json_string(o, name);
    j_int(o, "jointCount", k->nj);
    j_key(o, "joints"); sh_text_append(o, "[", 1);
    for (unsigned j = 0; j < k->nj; ++j) { if (j) sh_text_append(o, ",", 1); sh_asset_json_string(o, k->names[j]); }
    sh_text_append(o, "]", 1);
    j_key(o, "parents"); sh_text_append(o, "[", 1);
    for (unsigned j = 0; j < k->nj; ++j) {
        char b[16];
        _snprintf_s(b, sizeof b, _TRUNCATE, "%s%d", j ? "," : "", (int)k->parent[j]);
        sh_text_append_str(o, b);
    }
    sh_text_append(o, "]", 1);
    j_b64(o, "bind", k->world, (size_t)k->nj * 48u);
    j_b64(o, "invBind", k->inv, (size_t)k->nj * 48u);
    j_b64(o, "local", k->t, (size_t)k->nj * 12u);
    sh_text_append(o, "}", 1);
}

static void emit_tags(sh_text_buf *o, const md6def *d)
{
    j_key(o, "tags"); sh_text_append(o, "[", 1);
    for (unsigned i = 0; i < d->ntags; ++i) {
        const tag_def *t = &d->tags[i];
        if (i) sh_text_append(o, ",", 1);
        sh_text_append(o, "{", 1);
        sh_asset_json_key(o, "name", 0); sh_asset_json_string(o, t->name);
        j_str(o, "parent", t->parent);
        j_str(o, "prop", t->prop);
        j_nums(o, "trans", t->trans, 3);
        j_nums(o, "rot", t->rot, 4);
        sh_text_append(o, "}", 1);
    }
    sh_text_append(o, "]", 1);
}

static void emit_variants(sh_text_buf *o, const skins *s, int with_pairs)
{
    j_key(o, "variants"); sh_text_append(o, "[", 1);
    for (unsigned i = 0; i < s->nv; ++i) {
        const skin_variant *v = &s->v[i];
        if (i) sh_text_append(o, ",", 1);
        sh_text_append(o, "{", 1);
        sh_asset_json_key(o, "name", 0); sh_asset_json_string(o, v->name);
        j_int(o, "index", i);
        if (with_pairs) {
            j_key(o, "pairs"); sh_text_append(o, "[", 1);
            for (unsigned p = 0; p < v->count; ++p) {
                if (p) sh_text_append(o, ",", 1);
                sh_text_append(o, "[", 1);
                sh_asset_json_string(o, s->pairs[v->first + p].from);
                sh_text_append(o, ",", 1);
                sh_asset_json_string(o, s->pairs[v->first + p].to);
                sh_text_append(o, "]", 1);
            }
            sh_text_append(o, "]", 1);
        }
        sh_text_append(o, "}", 1);
    }
    sh_text_append(o, "]", 1);
}

static int load_skins(const char *name, skins *s)
{
    char *txt = NULL; size_t len = 0;
    memset(s, 0, sizeof *s);
    if (!name[0] || !read_text(SH_ASSET_SKIN, name, &txt, &len, NULL)) return 0;
    skins_parse(txt, len, s);
    free(txt);
    return 1;
}

/* ===================================================================================== clip model */
/* BCM8 (nonstreamed): 57-byte header, BE u32 node count and 16-byte nodes, BE u32 area count; each area a
 * 32-byte header (size, flags, bounds) and, when size != 32, a blob of `size` bytes with nine (count, offset)
 * tables at +36: edges are table 5 (two BE u16 vertex indices), vertices table 6 (BE f32 xyz + pad). */

/* A well-formed record whose areas carry no vertices or edges (an area with cleared bounds, as some MP movers
 * have): nothing to draw or export, and not a layout fault. */
#define BCM_NO_SHAPE "This clip model holds no collision shape: its areas are empty."

static int decode_bcm(const unsigned char *d, size_t n, wire *w)
{
    static const unsigned stride[9] = { 16, 2, 16, 16, 2, 4, 16, 16, 16 };
    /* BCM7 (a few SnapMap rows) shares the BCM8 area layout. */
    if (n < 65 || (memcmp(d, "BCM8", 4) != 0 && memcmp(d, "BCM7", 4) != 0) || d[56] != 0) return 0;
    uint32_t nodes = be32(d + 57);
    if (nodes > (n - 61u) / 16u) return 0;
    size_t p = 61u + (size_t)nodes * 16u;
    if (p + 4u > n) return 0;
    uint32_t areas = be32(d + p);
    p += 4;
    if (areas > 100000u) return 0;
    for (uint32_t a = 0; a < areas; ++a) {
        if (p + 32u > n) return 0;
        uint32_t size = be32(d + p);
        p += 32;
        if (size == 32) continue;
        if (size < 112 || size > n - p) return 0;
        const unsigned char *blob = d + p;
        uint32_t cnt[9], off[9];
        for (int t = 0; t < 9; ++t) {
            cnt[t] = be32(blob + 36 + t * 8);
            off[t] = be32(blob + 40 + t * 8);
            if (cnt[t] > size / stride[t] || off[t] > size - (size_t)cnt[t] * stride[t]) return 0;
        }
        uint32_t base = w->nv;
        if (cnt[6] > MS_MAX_VERTS - w->nv || cnt[5] > MS_MAX_EDGES - w->ne) return 0;
        if (!grow((void **)&w->pos, &w->vcap, w->nv + cnt[6], 12, MS_MAX_VERTS) ||
            !grow((void **)&w->edge, &w->ecap, (w->ne + cnt[5]) * 2u, 4, MS_MAX_EDGES * 2u)) return 0;
        for (uint32_t i = 0; i < cnt[6]; ++i) {
            const unsigned char *v = blob + off[6] + (size_t)i * 16u;
            float x = bef(v), y = bef(v + 4), z = bef(v + 8);
            if (!finite3(x, y, z)) return 0;
            float *o = w->pos + (size_t)w->nv * 3u;
            o[0] = x; o[1] = y; o[2] = z;
            w->nv++;
            if (!w->have) { w->bounds[0] = w->bounds[3] = x; w->bounds[1] = w->bounds[4] = y; w->bounds[2] = w->bounds[5] = z; w->have = 1; }
            if (x < w->bounds[0]) w->bounds[0] = x; if (x > w->bounds[3]) w->bounds[3] = x;
            if (y < w->bounds[1]) w->bounds[1] = y; if (y > w->bounds[4]) w->bounds[4] = y;
            if (z < w->bounds[2]) w->bounds[2] = z; if (z > w->bounds[5]) w->bounds[5] = z;
        }
        for (uint32_t i = 0; i < cnt[5]; ++i) {
            const unsigned char *e = blob + off[5] + (size_t)i * 4u;
            unsigned a0 = be16(e), a1 = be16(e + 2);
            if (a0 >= cnt[6] || a1 >= cnt[6]) return 0;
            w->edge[w->ne * 2] = base + a0; w->edge[w->ne * 2 + 1] = base + a1;
            w->ne++;
        }
        /* Table 3 polygons (stride 16: +13 u8 numEdges, +14 BE u16 firstEdge) -> table 4 edge refs
         * (u16: low 14 bits edge index into table 5, bit 15 reversed). Fan-triangulate each polygon. */
        for (uint32_t pi = 0; pi < cnt[3]; ++pi) {
            const unsigned char *poly = blob + off[3] + (size_t)pi * 16u;
            unsigned ne = poly[13], fe = be16(poly + 14);
            if (ne < 3u || ne > 64u || fe + ne > cnt[4]) continue;
            uint32_t ring[64];
            unsigned nr = 0;
            int valid = 1;
            for (unsigned k = 0; k < ne; ++k) {
                unsigned raw = be16(blob + off[4] + (size_t)(fe + k) * 2u);
                unsigned eidx = raw & 0x3fffu;
                int rev = (raw & 0x8000u) != 0;
                if (eidx >= cnt[5]) { valid = 0; break; }
                const unsigned char *e = blob + off[5] + (size_t)eidx * 4u;
                unsigned v0 = be16(e), v1 = be16(e + 2);
                if (v0 >= cnt[6] || v1 >= cnt[6]) { valid = 0; break; }
                uint32_t v = base + (rev ? v1 : v0);
                if (!nr || ring[nr - 1] != v) ring[nr++] = v;
            }
            if (valid && nr >= 3u) {
                if (ring[nr - 1] == ring[0]) nr--;
                for (unsigned k = 1; k + 1 < nr; ++k)
                    if (!wire_add_tri(w, ring[0], ring[k], ring[k + 1])) break;
            }
        }
        w->areas++;
        p += size;
    }
    return p + 4u == n && memcmp(d + p, d, 4) == 0;
}

/* ===================================================================================== actions */
static void emit_related(sh_text_buf *o, const target *t, const ms_mesh *m, const char *collision)
{
    j_key(o, "related"); sh_text_append(o, "[", 1);
    int first = 1;
#define REL(TYPE, NAME, LABEL) do { if ((NAME)[0]) { if (!first) sh_text_append(o, ",", 1); first = 0; \
        sh_text_append(o, "{", 1); sh_asset_json_key(o, "type", 0); sh_asset_json_string(o, TYPE); \
        j_str(o, "path", NAME); j_str(o, "label", LABEL); sh_text_append(o, "}", 1); } } while (0)
    if (t->md6[0] && _stricmp(t->md6, t->rec.name) != 0) REL("model", t->md6, "Model");
    if (t->skeleton[0] && _stricmp(t->skeleton, t->rec.name) != 0 && sh_asset_has(SH_ASSET_SKELETON, t->skeleton)) REL("skeleton", t->skeleton, "Skeleton");
    if (t->skins[0] && _stricmp(t->skins, t->rec.name) != 0) REL("skin", t->skins, "Skins");
    if (collision && collision[0]) REL("clipmodel", collision, "Collision");
    if (t->animweb[0] && _stricmp(t->animweb, t->rec.name) != 0) REL("animation", t->animweb, "Animation web");
    if (m) {
        unsigned shown = 0;
        for (uint32_t i = 0; i < m->ns && shown < 16; ++i) {
            const char *mat = m->surf[i].material;
            int dup = !mat[0] || m->surf[i].hidden;
            for (uint32_t k = 0; k < i && !dup; ++k) dup = _stricmp(m->surf[k].material, mat) == 0;
            if (dup || !sh_asset_has(SH_ASSET_MATERIAL, mat)) continue;
            REL("material", mat, "Material");
            shown++;
        }
    }
#undef REL
    sh_text_append(o, "]", 1);
}

static int model_mesh(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    target t;
    ms_mesh m; memset(&m, 0, sizeof m);
    skel k; memset(&k, 0, sizeof k);
    skins sk; memset(&sk, 0, sizeof sk);
    wire w; memset(&w, 0, sizeof w);
    unsigned char *b = NULL; size_t n = 0;
    char collision[MS_NAME] = "";
    const char *format = "";
    int ok = 0, have_mesh = 0, have_anim = 0, empty_mesh = 0;
    anim a; memset(&a, 0, sizeof a);
    if (!resolve(req, &t, why, why_cap)) return 0;
    const char *type = t.type;

    if (strcmp(type, "cm") == 0) {
        if (!t.rec.usz) { sh_asset_fail(why, why_cap, "This clip model is empty: the game keeps no collision data under this name."); goto done; }
        if (!read_kind(req->kind, t.rec.name, SH_ASSETS_READ_MAX, NULL, &b, &n)) { sh_asset_fail(why, why_cap, "This clip model could not be read from the game's files."); goto done; }
        if (!decode_bcm(b, n, &w)) { sh_asset_fail(why, why_cap, "This clip model uses a layout the viewer cannot draw."); goto done; }
        if (!w.ne) { sh_asset_fail(why, why_cap, BCM_NO_SHAPE); goto done; }
        format = "cm";
    } else if (strcmp(type, "model") == 0 || strcmp(type, "staticParticleModel") == 0 || strcmp(type, "discreteAnimation") == 0) {
        size_t max_read = ends_with(t.rec.name, ".bmodel") ? MS_BMODEL_READ_MAX : SH_ASSETS_READ_MAX;
        if (!t.rec.usz) { sh_asset_fail(why, why_cap, "This model is empty: the game keeps no geometry under this name."); goto done; }
        if (t.rec.usz > max_read) {
            sh_asset_fail(why, why_cap, "This model is %u MB (a whole map's geometry), too large to show here.", (t.rec.usz + 524288u) / 1048576u);
            goto done;
        }
        if (!read_kind(req->kind, t.rec.name, max_read, NULL, &b, &n)) { sh_asset_fail(why, why_cap, "This model could not be read from the game's files."); goto done; }
        if (n >= 4 && memcmp(b, "\x01\x4c\x4d\x50", 4) == 0) { format = "particle"; have_mesh = decode_particle(b, n, &m); }
        else if (n >= 4 && memcmp(b, "\x02\x02\x4d\x44", 4) == 0) { format = "dmodel"; have_mesh = decode_dmodel(b, n, &m, &w); }
        else { format = ends_with(t.rec.name, ".bmodel") ? "bmodel" : "lwo"; have_mesh = decode_bmodel(b, n, &m, 1); }
        free(b); b = NULL;
        if (have_mesh == 2) { sh_asset_fail(why, why_cap, "This model holds no drawable surface: it is an occlusion or sky shell the game never shows."); goto done; }
        if (!have_mesh) { sh_asset_fail(why, why_cap, m.over ? "This model is too large to show here." : "This model uses a layout the viewer cannot draw."); goto done; }
        if (!m.points && strcmp(format, "dmodel") != 0) find_collision(t.rec.name, collision, sizeof collision);
    } else {
        format = t.have_def ? "md6" : type;
        if (t.mesh[0]) {
            int got = read_kind(SH_IMGPREVIEW_BASEMODEL_KIND, t.mesh, SH_ASSETS_READ_MAX, NULL, &b, &n) ?
                      decode_md6mesh(b, n, &m, t.have_def ? &t.def.hidden : NULL, 0, NULL, 0) : 0;
            if (got == 1) have_mesh = 1;
            else {
                if (!got && t.have_def) {
                    sh_asset_fail(why, why_cap, m.over ? "This model is too large to show here." : "This model's mesh could not be read from the game's files.");
                    goto done;
                }
                empty_mesh = got == 2;
                ms_free(&m);
            }
            free(b); b = NULL;
        }
        if (t.skeleton[0] && !read_skel(t.skeleton, &k)) memset(&k, 0, sizeof k);
        if (strcmp(type, "anim") == 0) {
            if (read_kind(SH_ASSET_ANIMATION, t.rec.name, SH_ASSETS_READ_MAX, NULL, &b, &n)) have_anim = decode_anim(b, n, &a);
            if (!have_anim) { sh_asset_fail(why, why_cap, "%s", anim_why(b, n)); goto done; }
        }
        if (!have_mesh && !k.nj && !have_anim && !(t.have_def && empty_mesh)) {
            sh_asset_fail(why, why_cap,
                strcmp(type, "skins") == 0 ? "This skin's model is not in the game's files, so it has nothing to show it on." :
                strcmp(type, "skeleton") == 0 ? "This skeleton could not be read from the game's files." :
                strcmp(type, "articulatedFigure") == 0 ? "This ragdoll names no model in the game's files." :
                strcmp(type, "animWeb") == 0 ? "This animation web names no model in the game's files." :
                "Nothing in the game's files draws this asset.");
            goto done;
        }
        if (t.md6[0]) find_collision(t.md6, collision, sizeof collision);
        if (t.skins[0]) load_skins(t.skins, &sk);
    }
    if (have_mesh && !ms_cluster(&m, MS_TRI_BUDGET)) { sh_asset_fail(why, why_cap, "This model is too large to show here."); goto done; }

    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &t.rec);
    j_str(out, "format", format);
    j_str(out, "assetType", type);
    if (t.md6[0]) j_str(out, "md6", t.md6);
    if (t.mesh[0]) j_str(out, "mesh", t.mesh);
    if (t.skeleton[0]) j_str(out, "skeleton", t.skeleton);
    if (t.skins[0]) j_str(out, "skins", t.skins);
    if (t.animweb[0]) j_str(out, "animWeb", t.animweb);
    if (t.clip[0]) j_str(out, "clip", t.clip);
    if (collision[0]) j_str(out, "collision", collision);
    if (have_mesh) emit_mesh(out, &m);
    if (k.nj) emit_skeleton(out, t.skeleton, &k);
    if (t.have_def) {
        emit_tags(out, &t.def);
        j_int(out, "clipCount", t.def.nclips);
    }
    if (sk.nv) emit_variants(out, &sk, 1);
    if (w.ne) {
        if (!have_mesh) j_nums(out, "bounds", w.bounds, 6);
        j_key(out, "wire"); sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "vertexCount", 0); { char nb[24]; _snprintf_s(nb, sizeof nb, _TRUNCATE, "%u", w.nv); sh_text_append_str(out, nb); }
        j_int(out, "edgeCount", w.ne);
        j_int(out, "areas", w.areas);
        j_b64(out, "positions", w.pos, (size_t)w.nv * 12u);
        j_b64(out, "edges", w.edge, (size_t)w.ne * 8u);
        if (w.ntri) {
            j_int(out, "triangleCount", w.ntri);
            j_b64(out, "triangles", w.tri, (size_t)w.ntri * 12u);
        }
        sh_text_append(out, "}", 1);
    }
    if (empty_mesh) j_bool(out, "emptyMesh", 1);
    if (have_anim) {
        {
            j_key(out, "anim"); sh_text_append(out, "{", 1);
            sh_asset_json_key(out, "frames", 0); { char nb[24]; _snprintf_s(nb, sizeof nb, _TRUNCATE, "%u", a.frames); sh_text_append_str(out, nb); }
            j_int(out, "fps", a.fps);
            j_int(out, "frameSets", a.sets);
            j_int(out, "animatedJoints", a.count[4] > a.count[6] ? a.count[4] : a.count[6]);
            j_int(out, "constantJoints", a.count[0]);
            j_key(out, "duration"); j_num(out, a.fps ? (double)(a.frames > 1 ? a.frames - 1 : 1) / (double)a.fps : 0.0);
            j_str(out, "clipSkeleton", a.skeleton);
            j_int(out, "flags", a.flags);
            j_bool(out, "additive", a.additive);
            j_int(out, "userChannels", a.count[3] + a.count[7]);
            j_int(out, "constUserChannels", a.count[3]);
            j_int(out, "animUserChannels", a.count[7]);
            j_key(out, "rootMotion"); sh_text_append(out, "{", 1);
            sh_asset_json_key(out, "delta", 0); sh_text_append(out, "[", 1);
            for (int c = 0; c < 3; ++c) { if (c) sh_text_append(out, ",", 1); j_num(out, a.root_delta_t[c]); }
            sh_text_append(out, "]", 1);
            j_key(out, "distance"); j_num(out, a.root_delta_dist);
            j_bool(out, "hasMotion", a.has_root_motion);
            sh_text_append(out, "}", 1);
            sh_text_append(out, "}", 1);
        }
    }
    emit_related(out, &t, have_mesh ? &m : NULL, collision);
    sh_text_append(out, "}", 1);
    ok = 1;
done:
    free(b);
    ms_free(&m); skel_free(&k); skins_free(&sk); wire_free(&w); target_free(&t); anim_free(&a);
    return ok;
}

/* The web's nodes own declaration paths. A tree in a multi-model web owns only
 * the animations for its modelIndex. Edges and the global states list do not play clips. */
typedef struct state_path { char *name; struct state_path *next; } state_path;
typedef struct web_clips {
    clip *clips;
    state_path **paths;
    unsigned count, cap;
    int slot, failed;
} web_clips;

static int web_key(const sh_dt_node *n, const char *key)
{
    return n->key_n == strlen(key) && _strnicmp(n->key, key, n->key_n) == 0;
}

static tk web_token(const char *s, size_t len)
{
    lx l = {s, len, 0};
    return lx_next(&l);
}

static void web_add_path(web_clips *w, tk anim, const char *path)
{
    if (!anim.n || anim.n >= MS_NAME || w->failed) return;
    char name[MS_NAME];
    tk_copy(&anim, name, sizeof name);
    unsigned i = 0;
    while (i < w->count && !sh_path_eq(name, w->clips[i].anim) && !sh_path_eq(name, w->clips[i].name)) i++;
    if (i == w->count) {
        if (!ends_with(name, ".md6anim") || !sh_asset_has(SH_ASSET_ANIMATION, name)) return;
        if (!grow((void **)&w->clips, &w->cap, i + 1, sizeof(clip), UINT_MAX)) { w->failed = 1; return; }
        state_path **paths = realloc(w->paths, (i + 1u) * sizeof *paths);
        if (!paths) { w->failed = 1; return; }
        w->paths = paths;
        paths[i] = NULL;
        strcpy_s(w->clips[i].anim, MS_NAME, name);
        strcpy_s(w->clips[i].name, MS_NAME, name);
        w->count++;
    }
    state_path **at = &w->paths[i];
    while (*at && !sh_path_eq((*at)->name, path)) at = &(*at)->next;
    if (*at) return;
    *at = calloc(1, sizeof **at);
    if (!*at || !((*at)->name = sh_text(path))) w->failed = 1;
}

static void web_node_clips(web_clips *w, sh_dt_node *node, const char *path)
{
    sh_dt_node *trees = sh_dt_child(node, "blendTrees");
    for (int i = 0; trees && i < trees->nkids; i++) {
        sh_dt_node *tree = trees->kids[i];
        if (!web_key(tree, "tree")) continue;
        sh_dt_node *slot = sh_dt_child(tree, "modelIndex");
        if ((slot && (!slot->val || !slot->val_n)) || (slot ? atoi(slot->val) : 0) != w->slot) continue;
        sh_dt_node *anims = sh_dt_child(tree, "anims");
        for (int j = 0; anims && j < anims->nkids; j++) {
            sh_dt_node *alias = anims->kids[j];
            sh_dt_node *name = web_key(alias, "alias") ? sh_dt_child(alias, "name") : NULL;
            if (name && name->val) web_add_path(w, web_token(name->val, name->val_n), path);
        }
    }
}

static void web_nodes(web_clips *w, sh_dt_node *group, const char *prefix)
{
    for (int i = 0; group && !w->failed && i < group->nkids; i++) {
        sh_dt_node *n = group->kids[i];
        if (web_key(n, "subWebs")) { web_nodes(w, n, prefix); continue; }
        int sub = web_key(n, "subWeb");
        if (!n->block || !n->name || (!sub && !web_key(n, "node"))) continue;
        tk label = web_token(n->name, n->name_n);
        char *path = sh_textf("%s/%.*s", prefix, (int)label.n, label.s);
        if (!path) { w->failed = 1; return; }
        if (sub) web_nodes(w, n, path);
        else web_node_clips(w, n, path);
        free(path);
    }
}

static int read_web_paths(web_clips *w, int kind, const char *name, int slot)
{
    char *txt = NULL; size_t len = 0;
    if (!read_text(kind, name, &txt, &len, NULL)) return 0;
    while (len && !txt[len - 1]) len--;
    sh_dt *tree = sh_dt_parse(txt, len, NULL, 0);
    free(txt);
    if (!tree) return 0;
    w->slot = slot;
    web_nodes(w, sh_dt_child(sh_dt_root(tree), "subWebs"), "");
    sh_dt_free(tree);
    return !w->failed;
}

static void emit_state_paths(sh_text_buf *out, state_path *path)
{
    if (!path) return;
    j_key(out, "paths"); sh_text_append(out, "[", 1);
    for (; path; path = path->next) {
        sh_asset_json_string(out, path->name);
        if (path->next) sh_text_append(out, ",", 1);
    }
    sh_text_append(out, "]", 1);
}

static void emit_clip(sh_text_buf *out, unsigned *listed, const char *name, const char *anim, state_path *paths)
{
    if ((*listed)++) sh_text_append(out, ",", 1);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0); sh_asset_json_string(out, name);
    j_str(out, "anim", anim);
    emit_state_paths(out, paths);
    sh_text_append(out, "}", 1);
}

/* The clips and skins that fit the selection. */
static int model_anims(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    target t;
    skins sk;
    if (!resolve(req, &t, why, why_cap)) return 0;
    web_clips w = {0};
    w.clips = t.def.clips;
    w.cap = w.count = t.def.nclips;
    t.def.clips = NULL;
    w.paths = calloc(w.count ? w.count : 1, sizeof *w.paths);
    int ok = w.paths != NULL;
    web_bindings matches = {0};
    if (ok && strcmp(t.type, "animWeb") == 0) {
        ok = read_web_paths(&w, req->kind, t.animweb, 0);
    } else if (ok && t.have_def) {
        t.animweb[0] = 0;
        model_webs(t.md6, t.def.clip_parent, &matches);
        for (unsigned i = 0; !w.failed && i < matches.count; i++) {
            web_binding *row = &matches.rows[i];
            if (read_web_paths(&w, SH_ASSET_ANIMATION, row->web, row->slot) && !t.animweb[0])
                strncpy_s(t.animweb, sizeof t.animweb, row->web, _TRUNCATE);
        }
        ok = !w.failed;
    }
    free(matches.rows);
    if (!ok) {
        sh_asset_fail(why, why_cap, "The animation web's clip paths could not be read.");
        goto free_clips;
    }
    load_skins(t.skins, &sk);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0); sh_asset_json_string(out, t.rec.name);
    if (t.md6[0]) j_str(out, "md6", t.md6);
    if (t.skeleton[0]) j_str(out, "skeleton", t.skeleton);
    if (t.animweb[0]) j_str(out, "animWeb", t.animweb);
    if (t.skins[0]) j_str(out, "skins", t.skins);
    j_key(out, "clips"); sh_text_append(out, "[", 1);
    unsigned listed = 0, missing = 0;
    if (t.clip[0]) emit_clip(out, &listed, t.clip, t.clip, NULL);
    for (unsigned i = 0; i < w.count; ++i) {
        if (!sh_asset_has(SH_ASSET_ANIMATION, w.clips[i].anim)) { missing++; continue; }
        emit_clip(out, &listed, w.clips[i].name, w.clips[i].anim, w.paths[i]);
    }
    /* Without an md6Def's alias list (a skeleton or a lone clip), every clip filed under the rig's folder. */
    if (sh_asset_source && t.skeleton[0]) {
        size_t cursor = 0;
        const char *clip;
        while (listed < MS_MAX_CLIPS && (clip = sh_asset_source->clip(t.skeleton, &cursor)) != NULL)
            if (_stricmp(clip, t.clip)) emit_clip(out, &listed, clip, clip, NULL);
    } else if (!t.have_def && t.skeleton[0]) {
        char root[MS_NAME];
        skeleton_clip_root(t.skeleton, root, sizeof root);
        size_t rl = strlen(root);
        char *list = rl ? sh_imgpreview_list(SH_ASSET_ANIMATION) : NULL;
        if (list) {
            for (char *line = list; *line && listed < MS_MAX_CLIPS;) {
                char *end = strchr(line, '\n');
                if (end) *end = 0;
                if (_strnicmp(line, root, rl) == 0 && ends_with(line, ".md6anim") && !(t.clip[0] && _stricmp(line, t.clip) == 0))
                    emit_clip(out, &listed, line + rl, line, NULL);
                if (!end) break;
                line = end + 1;
            }
            sh_iface_text_free(list);
        }
    }
    sh_text_append(out, "]", 1);
    j_int(out, "clipCount", listed);
    if (missing) j_int(out, "missingClips", missing);
    if (sk.nv) emit_variants(out, &sk, 0);
    sh_text_append(out, "}", 1);
    skins_free(&sk);
free_clips:
    for (unsigned i = 0; w.paths && i < w.count; i++) {
        state_path *path = w.paths[i];
        while (path) { state_path *next = path->next; free(path->name); free(path); path = next; }
    }
    free(w.paths); free(w.clips);
    target_free(&t);
    return ok;
}

/* Joint world transforms (3x4 row-major f32 per joint per frame) on the model's skeleton. A clip filed under
 * another rig is mapped joint by joint by name; joints it does not drive keep the bind pose.
 * args: {"skeleton": s, "anim": a, "start": n, "count": n} or {"frame": n} or {"tpose": true}. */
static int model_pose(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    char sname[MS_NAME] = "", aname[MS_NAME] = "";
    long long start = 0, count = 1, frame = 0;
    const char *tp = sh_json_object_get(req->args, "tpose");
    int tpose = tp && strncmp(tp, "true", 4) == 0;
    skel k, ka;
    anim a;
    unsigned char *b = NULL; size_t n = 0;
    float *world = NULL, *q = NULL, *s = NULL, *tt = NULL, *mq = NULL, *ms = NULL, *mt = NULL, *uch = NULL;
    int *map = NULL, ok = 0, own_ka = 0;
    unsigned nu = 0;
    const skel *src_skel = &k;
    memset(&k, 0, sizeof k); memset(&ka, 0, sizeof ka); memset(&a, 0, sizeof a);

    sh_asset_arg_string(req, "skeleton", sname, sizeof sname);
    sh_asset_arg_string(req, "anim", aname, sizeof aname);
    if (!tpose && !aname[0]) return sh_asset_fail(why, why_cap, "Choose a clip to pose the model with.");
    if (!tpose) {
        if (!read_kind(SH_ASSET_ANIMATION, aname, SH_ASSETS_READ_MAX, NULL, &b, &n))
            return sh_asset_fail(why, why_cap, "This clip is not in the game's files.");
        if (!decode_anim(b, n, &a)) { const char *m = anim_why(b, n); free(b); return sh_asset_fail(why, why_cap, "%s", m); }
        if (!sname[0]) strncpy_s(sname, sizeof sname, a.skeleton, _TRUNCATE);
    }
    if (!sname[0]) {
        target t;
        if (resolve(req, &t, why, why_cap)) { strncpy_s(sname, sizeof sname, t.skeleton, _TRUNCATE); target_free(&t); }
    }
    if (!sname[0] || !read_skel(sname, &k)) { sh_asset_fail(why, why_cap, "This model's skeleton could not be read from the game's files."); goto done; }

    if (sh_asset_arg_int(req, "frame", 0, 65535, &frame)) { start = frame; count = 1; }
    else {
        sh_asset_arg_int(req, "start", 0, 65535, &start);
        if (!sh_asset_arg_int(req, "count", 1, MS_POSE_FRAMES, &count)) count = tpose ? 1 : MS_POSE_FRAMES;
    }
    unsigned total = tpose ? 1u : a.frames;
    if (start >= total) start = total - 1;
    if (start + count > total) count = total - start;
    if ((unsigned long long)count * k.nj > MS_POSE_CELLS) count = MS_POSE_CELLS / k.nj ? MS_POSE_CELLS / k.nj : 1;

    world = (float *)malloc((size_t)count * k.nj * 48u);
    if (!world) { sh_asset_fail(why, why_cap, "There was not enough memory to pose this model."); goto done; }
    if (tpose) memcpy(world, k.world, (size_t)k.nj * 48u);
    else {
        if (_stricmp(a.skeleton, sname) != 0 && a.skeleton[0] && read_skel(a.skeleton, &ka)) { src_skel = &ka; own_ka = 1; }
        map = (int *)malloc(k.nj * sizeof *map);
        q = (float *)malloc(src_skel->nj * 16u); s = (float *)malloc(src_skel->nj * 12u); tt = (float *)malloc(src_skel->nj * 12u);
        mq = (float *)malloc(k.nj * 16u); ms = (float *)malloc(k.nj * 12u); mt = (float *)malloc(k.nj * 12u);
        if (!map || !q || !s || !tt || !mq || !ms || !mt) { sh_asset_fail(why, why_cap, "There was not enough memory to pose this model."); goto done; }
        for (unsigned j = 0; j < k.nj; ++j) map[j] = src_skel == &k ? (int)j : skel_find(src_skel, k.names[j]);
        if (a.count[3] || a.count[7]) {
            nu = src_skel->nc;
            for (unsigned i = 0; i < a.count[3]; ++i) if ((unsigned)a.map[3][i] + 1u > nu) nu = (unsigned)a.map[3][i] + 1u;
            for (unsigned i = 0; i < a.count[7]; ++i) if ((unsigned)a.map[7][i] + 1u > nu) nu = (unsigned)a.map[7][i] + 1u;
            if (nu) uch = (float *)calloc((size_t)count * nu, sizeof(float));
        }
        for (long long f = 0; f < count; ++f) {
            anim_local(&a, src_skel, (unsigned)(start + f), q, s, tt);
            for (unsigned j = 0; j < k.nj; ++j) {
                int m = map[j];
                if (m >= 0) { memcpy(mq + j * 4, q + m * 4, 16); memcpy(ms + j * 3, s + m * 3, 12); memcpy(mt + j * 3, tt + m * 3, 12); }
                else { memcpy(mq + j * 4, k.q + j * 4, 16); memcpy(ms + j * 3, k.s + j * 3, 12); memcpy(mt + j * 3, k.t + j * 3, 12); }
            }
            skel_world(&k, mq, ms, mt, world + (size_t)f * k.nj * 12u);
            if (uch && nu) anim_user_channels(&a, (unsigned)(start + f), uch + (size_t)f * nu, nu);
        }
    }
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "skeleton", 0); sh_asset_json_string(out, sname);
    j_str(out, "anim", tpose ? "" : aname);
    j_bool(out, "tpose", tpose);
    j_int(out, "frames", total);
    j_int(out, "fps", tpose ? 0 : a.fps);
    j_int(out, "joints", k.nj);
    j_int(out, "start", start);
    j_int(out, "count", count);
    if (own_ka) j_str(out, "clipSkeleton", a.skeleton);
    if (!tpose) {
        j_int(out, "flags", a.flags);
        j_bool(out, "additive", a.additive);
        j_key(out, "rootMotion"); sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "delta", 0); sh_text_append(out, "[", 1);
        for (int c = 0; c < 3; ++c) { if (c) sh_text_append(out, ",", 1); j_num(out, a.root_delta_t[c]); }
        sh_text_append(out, "]", 1);
        j_key(out, "distance"); j_num(out, a.root_delta_dist);
        j_bool(out, "hasMotion", a.has_root_motion);
        sh_text_append(out, "}", 1);
        if (uch && nu) {
            j_int(out, "userChannelCount", nu);
            j_key(out, "userChannelNames"); sh_text_append(out, "[", 1);
            for (unsigned i = 0; i < nu; ++i) {
                if (i) sh_text_append(out, ",", 1);
                const char *nm = (i < src_skel->nc && src_skel->uchan_names) ? src_skel->uchan_names[i] : "";
                sh_asset_json_string(out, nm);
            }
            sh_text_append(out, "]", 1);
            j_b64(out, "userChannelValues", uch, (size_t)count * nu * sizeof(float));
        }
    }
    j_b64(out, "world", world, (size_t)count * k.nj * 48u);
    sh_text_append(out, "}", 1);
    ok = 1;
done:
    free(b); free(world); free(q); free(s); free(tt); free(mq); free(ms); free(mt); free(uch); free(map);
    skel_free(&k); skel_free(&ka); anim_free(&a);
    return ok;
}

/* ---- material_tex: decl -> image -> bimage mip -> RGBA -> small PNG ---- */
static const char *TEX_PREF[] = { "texturemap", "transmap", "transsortmap", "transatlasmap", "virtualtransmap",
                                  "basecolormap", "albedomap", "diffusemap", "colormap", "sparediffusemap", NULL };

/* imgpreview.c's rule: a field ending in "map" whose value is not an engine built-in (_x or {...}), the
 * albedo-like names first. */
static int decl_image(const char *txt, size_t len, char *out, size_t cap)
{
    char best[MS_NAME] = ""; int rank_best = 9999;
    size_t i = 0;
    while (i < len) {
        while (i < len && lx_space(txt[i])) ++i;
        size_t ks = i;
        while (i < len && txt[i] >= 'a' && txt[i] <= 'z') ++i;
        size_t ke = i;
        if (ke - ks >= 4 && memcmp(txt + ke - 3, "map", 3) == 0) {
            while (i < len && (txt[i] == ' ' || txt[i] == '\t')) ++i;
            size_t vs = i;
            if (i < len && txt[i] == '"') { vs = ++i; while (i < len && txt[i] != '"') ++i; }
            else while (i < len && !lx_space(txt[i])) ++i;
            size_t vl = i - vs;
            if (vl && vl < MS_NAME - 1 && txt[vs] != '_' && txt[vs] != '{') {
                char key[64]; size_t kl = ke - ks < 63 ? ke - ks : 63;
                memcpy(key, txt + ks, kl); key[kl] = 0;
                int rank = 500;
                for (int p = 0; TEX_PREF[p]; ++p) if (strcmp(key, TEX_PREF[p]) == 0) { rank = p; break; }
                if (rank < rank_best) { rank_best = rank; memcpy(best, txt + vs, vl); best[vl] = 0; }
            }
        }
        while (i < len && txt[i] != '\n') ++i;
    }
    if (!best[0]) return 0;
    strncpy_s(out, cap, best, _TRUNCATE);
    return 1;
}

/* Built once: the Workbench reader and the export worker can both encode at the same time. */
static uint32_t g_crc[256];
static INIT_ONCE g_crc_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK crc_build(PINIT_ONCE once, PVOID p, PVOID *ctx)
{
    (void)once; (void)p; (void)ctx;
    for (uint32_t n = 0; n < 256; ++n) {
        uint32_t c = n;
        for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_crc[n] = c;
    }
    return TRUE;
}
static void crc_init(void) { InitOnceExecuteOnce(&g_crc_once, crc_build, NULL, NULL); }
static uint32_t crc32_of(uint32_t c, const unsigned char *p, size_t n)
{
    c = ~c;
    while (n--) c = g_crc[(c ^ *p++) & 0xff] ^ (c >> 8);
    return ~c;
}
static void put32(unsigned char *p, uint32_t v) { p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }

/* RGBA -> PNG with stored (uncompressed) deflate blocks: no compressor is linked here. Caller frees. */
static unsigned char *png_encode(const unsigned char *rgba, unsigned w, unsigned h, size_t *out_len)
{
    crc_init();
    size_t raw = (size_t)h * ((size_t)w * 4u + 1u);
    size_t blocks = raw / 65535u + 1u;
    size_t idat = 2u + raw + blocks * 5u + 4u;
    size_t total = 8u + 25u + 12u + idat + 12u;
    unsigned char *png = (unsigned char *)malloc(total);
    if (!png) return NULL;
    unsigned char *p = png;
    memcpy(p, "\x89PNG\r\n\x1a\n", 8); p += 8;
    put32(p, 13); memcpy(p + 4, "IHDR", 4); put32(p + 8, w); put32(p + 12, h);
    p[16] = 8; p[17] = 6; p[18] = 0; p[19] = 0; p[20] = 0;
    put32(p + 21, crc32_of(0, p + 4, 17)); p += 25;
    put32(p, (uint32_t)idat); memcpy(p + 4, "IDAT", 4);
    unsigned char *d = p + 8, *q = d;
    *q++ = 0x78; *q++ = 0x01;
    uint32_t s1 = 1, s2 = 0;
    size_t left = raw, row = 0, col = 0, rowlen = (size_t)w * 4u + 1u;
    do {
        size_t chunk = left < 65535u ? left : 65535u;
        left -= chunk;
        *q++ = left ? 0 : 1;
        q[0] = (unsigned char)chunk; q[1] = (unsigned char)(chunk >> 8);
        q[2] = (unsigned char)~chunk; q[3] = (unsigned char)(~chunk >> 8);
        q += 4;
        for (size_t i = 0; i < chunk; ++i) {
            unsigned char byte = col == 0 ? 0 : rgba[row * (size_t)w * 4u + col - 1];
            *q++ = byte;
            s1 = (s1 + byte) % 65521u; s2 = (s2 + s1) % 65521u;
            if (++col == rowlen) { col = 0; row++; }
        }
    } while (left);
    put32(q, (s2 << 16) | s1); q += 4;
    uint32_t used = (uint32_t)(q - d);
    put32(p, used);
    put32(q, crc32_of(0, p + 4, (size_t)used + 4u)); q += 4;
    memcpy(q, "\0\0\0\0IEND\xae\x42\x60\x82", 12); q += 12;
    *out_len = (size_t)(q - png);
    return png;
}

static void downscale(const unsigned char *src, unsigned sw, unsigned sh, unsigned pitch,
                      unsigned char *dst, unsigned dw, unsigned dh)
{
    for (unsigned y = 0; y < dh; ++y) {
        unsigned y0 = y * sh / dh, y1 = (y + 1) * sh / dh; if (y1 <= y0) y1 = y0 + 1;
        for (unsigned x = 0; x < dw; ++x) {
            unsigned x0 = x * sw / dw, x1 = (x + 1) * sw / dw; if (x1 <= x0) x1 = x0 + 1;
            unsigned acc[4] = { 0, 0, 0, 0 }, cnt = 0;
            for (unsigned yy = y0; yy < y1; ++yy)
                for (unsigned xx = x0; xx < x1; ++xx) {
                    const unsigned char *s = src + ((size_t)yy * pitch + xx) * 4u;
                    acc[0] += s[0]; acc[1] += s[1]; acc[2] += s[2]; acc[3] += s[3]; ++cnt;
                }
            unsigned char *d = dst + ((size_t)y * dw + x) * 4u;
            for (int c = 0; c < 4; ++c) d[c] = (unsigned char)(acc[c] / (cnt ? cnt : 1));
        }
    }
}

#define VT_SENTENCE "This material's pixels live in the virtual texture, which this view reads through the material preview."
#define MS_PAGES_MAX_TILES 256u
#define MS_PAGES_MAX_GRID  1024u

static sh_pages_read_fn g_pages_reader;

void sh_asset_model_set_pages_reader(sh_pages_read_fn fn) { g_pages_reader = fn; }

static int mem_has(const unsigned char *p, size_t n, const char *needle)
{
    size_t k = strlen(needle);
    for (size_t i = 0; i + k <= n; ++i) if (_strnicmp((const char *)p + i, needle, k) == 0) return 1;
    return 0;
}

static int decl_pages_stem(const char *decl, size_t len, char *out, size_t cap)
{
    if (!decl || !len || !out || cap < 2) return 0;
    size_t i = 0;
    while (i < len) {
        size_t s = i;
        while (i < len && decl[i] != '\n') ++i;
        size_t e = i;
        if (i < len) ++i;
        while (s < e && (decl[s] == ' ' || decl[s] == '\t')) ++s;
        while (e > s && (decl[e - 1] == '\r' || decl[e - 1] == ' ' || decl[e - 1] == '\t')) --e;
        if (e - s < 14 || (decl[s] == '/' && decl[s + 1] == '/')) continue;
        if (_strnicmp(decl + s, "landPageFile", 12) != 0) continue;
        size_t p = s + 12;
        if (p >= e || (decl[p] != ' ' && decl[p] != '\t' && decl[p] != '=')) continue;
        while (p < e && (decl[p] == ' ' || decl[p] == '\t' || decl[p] == '=')) ++p;
        int quoted = 0;
        if (p < e && decl[p] == '"') { quoted = 1; ++p; }
        size_t v0 = p;
        while (p < e) {
            char c = decl[p];
            if (quoted ? (c == '"') : (c == ' ' || c == '\t' || c == ';')) break;
            ++p;
        }
        size_t vn = p - v0;
        if (!vn || vn >= cap) return 0;
        size_t n = 0;
        for (size_t k = 0; k < vn; ++k) {
            unsigned char c = (unsigned char)decl[v0 + k];
            if (c < 0x20 || c == ':' || c == '*' || c == '?' || c == '<' || c == '>' || c == '|') return 0;
            char ch = (c == '\\') ? '/' : (char)c;
            if (n == 0 && ch == '/') continue;
            out[n++] = ch;
        }
        out[n] = 0;
        if (n >= 6 && _stricmp(out + n - 6, ".pages") == 0) { n -= 6; out[n] = 0; }
        if (!n) return 0;
        for (size_t k = 0; k < n; ) {
            size_t seg = k;
            while (k < n && out[k] != '/') ++k;
            if (k - seg == 2 && out[seg] == '.' && out[seg + 1] == '.') return 0;
            if (k < n) ++k;
        }
        return 1;
    }
    return 0;
}

static float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 0.999999f ? 0.999999f : v); }

static int pages_cell_hits_tri(float x, float y, float ax, float ay, float bx, float by, float cx, float cy)
{
    float ex[3] = { bx - ax, cx - bx, ax - cx };
    float ey[3] = { by - ay, cy - by, ay - cy };
    float px[3] = { ax, bx, cx };
    float py[3] = { ay, by, cy };
    for (int k = 0; k < 3; ++k) {
        float rx = (-ey[k] > 0.0f) ? (x + 1.0f) : x;
        float ry = (ex[k] > 0.0f) ? (y + 1.0f) : y;
        if (ex[k] * (ry - py[k]) - ey[k] * (rx - px[k]) < -1e-4f) return 0;
    }
    return 1;
}

static void pages_mark_uv_span(const float *uv, uint32_t nv, const uint32_t *idx, uint32_t ni,
                               uint32_t first, uint32_t count, unsigned grid, unsigned char *bits)
{
    if (!uv || !idx || !grid || !bits || !count) return;
    uint32_t end = first + count;
    if (end > ni) end = ni;
    for (uint32_t i = first; i + 2 < end; i += 3) {
        uint32_t i0 = idx[i], i1 = idx[i + 1], i2 = idx[i + 2];
        if (i0 >= nv || i1 >= nv || i2 >= nv) continue;
        float ax = clamp01(uv[i0 * 2u]) * (float)grid, ay = clamp01(uv[i0 * 2u + 1u]) * (float)grid;
        float bx = clamp01(uv[i1 * 2u]) * (float)grid, by = clamp01(uv[i1 * 2u + 1u]) * (float)grid;
        float cx = clamp01(uv[i2 * 2u]) * (float)grid, cy = clamp01(uv[i2 * 2u + 1u]) * (float)grid;
        float minx = ax < bx ? (ax < cx ? ax : cx) : (bx < cx ? bx : cx);
        float maxx = ax > bx ? (ax > cx ? ax : cx) : (bx > cx ? bx : cx);
        float miny = ay < by ? (ay < cy ? ay : cy) : (by < cy ? by : cy);
        float maxy = ay > by ? (ay > cy ? ay : cy) : (by > cy ? by : cy);
        unsigned x0 = (unsigned)minx, x1 = (unsigned)maxx;
        unsigned y0 = (unsigned)miny, y1 = (unsigned)maxy;
        if (x1 >= grid) x1 = grid - 1u;
        if (y1 >= grid) y1 = grid - 1u;
        if ((x1 - x0 + 1u) * (y1 - y0 + 1u) <= 16u) {
            for (unsigned y = y0; y <= y1; ++y)
                for (unsigned x = x0; x <= x1; ++x) {
                    size_t bit = (size_t)y * grid + x;
                    bits[bit >> 3] |= (unsigned char)(1u << (bit & 7u));
                }
        } else {
            float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
            if (area < 0.0f) { float tx = bx; bx = cx; cx = tx; float ty = by; by = cy; cy = ty; }
            for (unsigned y = y0; y <= y1; ++y)
                for (unsigned x = x0; x <= x1; ++x) {
                    if (pages_cell_hits_tri((float)x, (float)y, ax, ay, bx, by, cx, cy)) {
                        size_t bit = (size_t)y * grid + x;
                        bits[bit >> 3] |= (unsigned char)(1u << (bit & 7u));
                    }
                }
        }
    }
}

static void pages_mark_mesh_uvs(const ms_mesh *m, const char *mat, unsigned grid, unsigned char *bits)
{
    if (!m || !m->uv || !m->idx || !grid || !bits) return;
    for (uint32_t s = 0; s < m->ns; ++s) {
        if (m->surf[s].hidden || !m->surf[s].count) continue;
        if (_stricmp(m->surf[s].material, mat) != 0) continue;
        pages_mark_uv_span(m->uv, m->nv, m->idx, m->ni, m->surf[s].first, m->surf[s].count, grid, bits);
    }
}

static unsigned pages_count_bits(const unsigned char *bits, unsigned grid)
{
    size_t total = (size_t)grid * grid;
    size_t bytes = (total + 7u) >> 3;
    unsigned n = 0;
    for (size_t i = 0; i < bytes; ++i) {
        unsigned char b = bits[i];
        while (b) { b &= (unsigned char)(b - 1u); n++; }
    }
    return n;
}

static void pages_fold_bits(const unsigned char *src, unsigned grid, unsigned char *dst)
{
    unsigned half = grid >> 1;
    memset(dst, 0, ((size_t)half * half + 7u) >> 3);
    for (unsigned y = 0; y < grid; ++y) {
        for (unsigned x = 0; x < grid; ++x) {
            size_t sb = (size_t)y * grid + x;
            if (src[sb >> 3] & (1u << (sb & 7u))) {
                size_t db = (size_t)(y >> 1) * half + (x >> 1);
                dst[db >> 3] |= (unsigned char)(1u << (db & 7u));
            }
        }
    }
}

static void pages_downsample_tile_64(const unsigned char *src128, unsigned char *dst64)
{
    for (unsigned y = 0; y < 64u; ++y) {
        for (unsigned x = 0; x < 64u; ++x) {
            const unsigned char *p00 = src128 + (((size_t)y * 2u) * 128u + x * 2u) * 4u;
            const unsigned char *p10 = p00 + 4u;
            const unsigned char *p01 = p00 + 128u * 4u;
            const unsigned char *p11 = p01 + 4u;
            unsigned char *d = dst64 + ((size_t)y * 64u + x) * 4u;
            for (int c = 0; c < 4; ++c)
                d[c] = (unsigned char)(((unsigned)p00[c] + p10[c] + p01[c] + p11[c] + 2u) >> 2);
        }
    }
}

/* Build a sparse tile-atlas + page-table indirection payload for a unique virtual texture (.pages) surface
 * of the current model/module. Returns 1 on success, 0 on failure (writing `why`). */
static int model_pages_tex(const sh_asset_request *req, const char *mat, const char *stem,
                           sh_text_buf *out, char *why, size_t why_cap)
{
    if (!g_pages_reader) return sh_asset_fail(why, why_cap, VT_SENTENCE);
    sh_pages_info pinfo;
    memset(&pinfo, 0, sizeof pinfo);
    if (g_pages_reader(stem, 0, NULL, 0, 0, NULL, &pinfo) != 1 || !pinfo.pages_wide || !pinfo.num_levels)
        return sh_asset_fail(why, why_cap, VT_SENTENCE);

    /* Load the model's mesh (unclustered) so every triangle's UV footprint is captured cleanly. */
    target t;
    memset(&t, 0, sizeof t);
    ms_mesh m;
    memset(&m, 0, sizeof m);
    unsigned char *mb = NULL;
    size_t mn = 0;
    int have_mesh = 0;
    char ignore_why[SH_ASSETS_WHY_MAX] = "";
    if (req->name && req->name[0] && resolve(req, &t, ignore_why, sizeof ignore_why)) {
        if (strcmp(t.type, "model") == 0 || strcmp(t.type, "discreteAnimation") == 0) {
            size_t max_read = ends_with(t.rec.name, ".bmodel") ? MS_BMODEL_READ_MAX : SH_ASSETS_READ_MAX;
            if (t.rec.usz && t.rec.usz <= max_read &&
                read_kind(req->kind, t.rec.name, max_read, NULL, &mb, &mn)) {
                if (mn >= 4 && memcmp(mb, "\x02\x02\x4d\x44", 4) == 0) have_mesh = decode_dmodel(mb, mn, &m, NULL) == 1;
                else have_mesh = decode_bmodel(mb, mn, &m, 0) == 1;
            }
        } else if (t.mesh[0]) {
            if (read_kind(SH_IMGPREVIEW_BASEMODEL_KIND, t.mesh, SH_ASSETS_READ_MAX, NULL, &mb, &mn))
                have_mesh = decode_md6mesh(mb, mn, &m, t.have_def ? &t.def.hidden : NULL, 0, NULL, 0) == 1;
        }
    }
    free(mb);
    target_free(&t);

    /* Start the occupancy bitset at L0 (or L1 if > 2048 wide) and fold coarsening until <= MS_PAGES_MAX_TILES
     * and grid <= MS_PAGES_MAX_GRID. */
    int level = 0;
    unsigned grid = pinfo.pages_wide;
    while (grid > 2048u && level + 1 < (int)pinfo.num_levels) { grid >>= 1; level++; }

    unsigned char *bits = (unsigned char *)calloc(((size_t)grid * grid + 7u) >> 3, 1);
    unsigned char *next_bits = NULL;
    uint32_t *pairs = NULL;
    unsigned char *raw_tiles = NULL, *atlas = NULL, *png = NULL;
    size_t pl = 0;
    int ok = 0;
    if (!bits) { ms_free(&m); return sh_asset_fail(why, why_cap, "There was not enough memory to show this material."); }

    if (have_mesh) pages_mark_mesh_uvs(&m, mat, grid, bits);
    ms_free(&m);

    unsigned used = pages_count_bits(bits, grid);
    if (!used) {
        /* Fallback when no matching UVs were found: show the 2x2 root overview. */
        level = pinfo.num_levels >= 2u ? (int)pinfo.num_levels - 2 : 0;
        grid = pinfo.pages_wide >> level;
        if (!grid || grid > 2u) { level = (int)pinfo.num_levels - 1; grid = 1u; }
        memset(bits, 0, ((size_t)grid * grid + 7u) >> 3);
        for (unsigned y = 0; y < grid; ++y)
            for (unsigned x = 0; x < grid; ++x) {
                size_t b = (size_t)y * grid + x;
                bits[b >> 3] |= (unsigned char)(1u << (b & 7u));
            }
        used = grid * grid;
    } else {
        while (level + 1 < (int)pinfo.num_levels && (used > MS_PAGES_MAX_TILES || grid > MS_PAGES_MAX_GRID)) {
            unsigned half = grid >> 1;
            next_bits = (unsigned char *)calloc(((size_t)half * half + 7u) >> 3, 1);
            if (!next_bits) { sh_asset_fail(why, why_cap, "There was not enough memory to show this material."); goto done; }
            pages_fold_bits(bits, grid, next_bits);
            free(bits);
            bits = next_bits;
            next_bits = NULL;
            grid = half;
            level++;
            used = pages_count_bits(bits, grid);
        }
    }
    if (!used || used > MS_PAGES_MAX_TILES) {
        sh_asset_fail(why, why_cap, VT_SENTENCE);
        goto done;
    }

    pairs = (uint32_t *)malloc((size_t)used * 2u * sizeof(uint32_t));
    raw_tiles = (unsigned char *)malloc((size_t)used * 128u * 128u * 4u);
    if (!pairs || !raw_tiles) {
        sh_asset_fail(why, why_cap, "There was not enough memory to show this material.");
        goto done;
    }
    unsigned k = 0;
    for (unsigned y = 0; y < grid && k < used; ++y) {
        for (unsigned x = 0; x < grid && k < used; ++x) {
            size_t b = (size_t)y * grid + x;
            if (bits[b >> 3] & (1u << (b & 7u))) {
                pairs[k * 2u] = x;
                pairs[k * 2u + 1u] = y;
                k++;
            }
        }
    }
    used = k;

    int decoded = g_pages_reader(stem, level, pairs, used, 0, raw_tiles, &pinfo);
    if (decoded <= 0) {
        sh_asset_fail(why, why_cap, VT_SENTENCE);
        goto done;
    }

    unsigned tile_edge = (used <= 64u) ? 128u : 64u;
    unsigned border = tile_edge / 32u;
    unsigned core = tile_edge - border * 2u;
    unsigned cols = 1u;
    while (cols * cols < used) cols++;
    unsigned rows = (used + cols - 1u) / cols;
    unsigned aw = cols * tile_edge, ah = rows * tile_edge;

    atlas = (unsigned char *)calloc((size_t)aw * ah, 4u);
    if (!atlas) { sh_asset_fail(why, why_cap, "There was not enough memory to show this material."); goto done; }

    unsigned char tile64[64u * 64u * 4u];
    for (unsigned i = 0; i < used; ++i) {
        unsigned tx = i % cols, ty = i / cols;
        const unsigned char *src = raw_tiles + (size_t)i * 128u * 128u * 4u;
        if (tile_edge == 64u) {
            pages_downsample_tile_64(src, tile64);
            src = tile64;
        }
        for (unsigned row = 0; row < tile_edge; ++row) {
            memcpy(atlas + (((size_t)(ty * tile_edge + row) * aw) + (size_t)tx * tile_edge) * 4u,
                   src + (size_t)row * tile_edge * 4u, (size_t)tile_edge * 4u);
        }
    }

    png = sh_asset_png_encode(atlas, aw, ah, 4, &pl);
    if (!png) { sh_asset_fail(why, why_cap, "There was not enough memory to show this material."); goto done; }

    {
        char img_label[300];
        _snprintf_s(img_label, sizeof img_label, _TRUNCATE, "%s.pages", stem);
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "material", 0); sh_asset_json_string(out, mat);
        j_str(out, "image", img_label);
        j_int(out, "width", aw); j_int(out, "height", ah);
        j_int(out, "srcWidth", (long long)pinfo.pages_wide * 120ll);
        j_int(out, "srcHeight", (long long)pinfo.pages_wide * 120ll);
        j_key(out, "pages");
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "grid", 0);
        { char num[32]; _snprintf_s(num, sizeof num, _TRUNCATE, "%u", grid); sh_text_append_str(out, num); }
        j_int(out, "level", level);
        j_int(out, "cols", cols);
        j_int(out, "rows", rows);
        j_int(out, "tile", tile_edge);
        j_int(out, "border", border);
        j_int(out, "core", core);
        j_key(out, "cells");
        sh_text_append(out, "[", 1);
        for (unsigned i = 0; i < used; ++i) {
            char pair[32];
            _snprintf_s(pair, sizeof pair, _TRUNCATE, "%s%u,%u", i ? "," : "", pairs[i * 2u], pairs[i * 2u + 1u]);
            sh_text_append_str(out, pair);
        }
        sh_text_append(out, "]}", 2);
        j_key(out, "uri"); sh_text_append_str(out, "\"data:image/png;base64,");
        b64_raw(out, png, pl);
        sh_text_append(out, "\"}", 2);
        ok = 1;
    }

done:
    free(bits); free(next_bits); free(pairs); free(raw_tiles); free(atlas); free(png);
    return ok;
}

void sh_asset_model_pages_atlas_free(sh_pages_atlas *a)
{
    if (!a) return;
    free(a->rgba);
    free(a->normal);
    free(a->spec_gloss);
    free(a->cells);
    memset(a, 0, sizeof *a);
}

int sh_asset_model_pages_atlas(const char *material, const char *stem,
                               const float *uv, uint32_t nv,
                               const uint32_t *idx, uint32_t ni,
                               const sh_export_surface *surf, uint32_t ns,
                               sh_pages_atlas *out)
{
    unsigned char *bits = NULL, *next_bits = NULL;
    sh_pages_tile *tiles = NULL;
    uint32_t *pairs = NULL;
    sh_pages_info pinfo = {0};
    memset(out, 0, sizeof *out);
    if (!material || !material[0] || !stem || !stem[0] || !g_pages_reader) return 0;
    if (g_pages_reader(stem, 0, NULL, 0, 0, NULL, &pinfo) != 1 || !pinfo.pages_wide || !pinfo.num_levels)
        return -1;

    int level = 0;
    unsigned grid = pinfo.pages_wide;
    while (grid > 2048u && level + 1 < (int)pinfo.num_levels) { grid >>= 1; level++; }
    bits = (unsigned char *)calloc(((size_t)grid * grid + 7u) >> 3, 1);
    if (!bits) return -1;

    if (uv && idx && surf && ns) {
        for (uint32_t s = 0; s < ns; ++s) {
            if (!surf[s].count || _stricmp(surf[s].material, material) != 0) continue;
            pages_mark_uv_span(uv, nv, idx, ni, surf[s].first, surf[s].count, grid, bits);
        }
    }
    unsigned used = pages_count_bits(bits, grid);
    if (!used) {
        level = pinfo.num_levels >= 2u ? (int)pinfo.num_levels - 2 : 0;
        grid = pinfo.pages_wide >> level;
        if (!grid || grid > 2u) { level = (int)pinfo.num_levels - 1; grid = 1u; }
        memset(bits, 0, ((size_t)grid * grid + 7u) >> 3);
        for (unsigned y = 0; y < grid; ++y)
            for (unsigned x = 0; x < grid; ++x) {
                size_t b = (size_t)y * grid + x;
                bits[b >> 3] |= (unsigned char)(1u << (b & 7u));
            }
        used = grid * grid;
    } else {
        while (level + 1 < (int)pinfo.num_levels && (used > MS_PAGES_MAX_TILES || grid > MS_PAGES_MAX_GRID)) {
            unsigned half = grid >> 1;
            next_bits = (unsigned char *)calloc(((size_t)half * half + 7u) >> 3, 1);
            if (!next_bits) { free(bits); return -1; }
            pages_fold_bits(bits, grid, next_bits);
            free(bits); bits = next_bits; next_bits = NULL;
            grid = half; level++;
            used = pages_count_bits(bits, grid);
        }
    }
    if (!used || used > MS_PAGES_MAX_TILES) { free(bits); return -1; }
    pairs = (uint32_t *)malloc((size_t)used * 2u * sizeof(uint32_t));
    tiles = malloc(used * sizeof *tiles);
    if (!pairs || !tiles) { free(bits); free(pairs); free(tiles); return -1; }
    unsigned k = 0;
    for (unsigned y = 0; y < grid && k < used; ++y)
        for (unsigned x = 0; x < grid && k < used; ++x) {
            size_t b = (size_t)y * grid + x;
            if (bits[b >> 3] & (1u << (b & 7u))) { pairs[k * 2u] = x; pairs[k * 2u + 1u] = y; k++; }
        }
    used = k;
    free(bits); bits = NULL;
    if (g_pages_reader(stem, level, pairs, used, SH_PAGES_SURFACE, (unsigned char *)tiles, &pinfo) <= 0) {
        free(pairs); free(tiles);
        return -1;
    }
    unsigned tile_edge = (used <= 64u) ? 128u : 64u;
    unsigned border = tile_edge / 32u;
    unsigned core = tile_edge - border * 2u;
    unsigned cols = 1u;
    while (cols * cols < used) cols++;
    unsigned rows = (used + cols - 1u) / cols;
    unsigned aw = cols * tile_edge, ah = rows * tile_edge;
    out->rgba = calloc((size_t)aw * ah, 4u);
    if (pinfo.has_pbr) {
        out->normal = calloc((size_t)aw * ah, 4u);
        out->spec_gloss = calloc((size_t)aw * ah, 4u);
    }
    if (!out->rgba || (pinfo.has_pbr && (!out->normal || !out->spec_gloss))) {
        free(pairs); free(tiles);
        sh_asset_model_pages_atlas_free(out);
        return -1;
    }
    /* Filter the physical planes together, before reconstructing Z. The same
     * tile index, border and destination pixel serve every channel. */
    for (unsigned i = 0; i < used; ++i) {
        unsigned tx = i % cols, ty = i / cols;
        if (tile_edge == 64u) {
            for (int p = 0; p < (pinfo.has_pbr ? 3 : 1); ++p)
                pages_downsample_tile_64(tiles[i].plane[p], tiles[i].plane[p]);
        }
        for (unsigned y = 0; y < tile_edge; ++y) {
            for (unsigned x = 0; x < tile_edge; ++x) {
                size_t d = ((size_t)(ty * tile_edge + y) * aw + tx * tile_edge + x) * 4u;
                size_t o = ((size_t)y * tile_edge + x) * 4u;
                memcpy(out->rgba + d, tiles[i].plane[0] + o, 3);
                out->rgba[d + 3] = 255;
                if (!pinfo.has_pbr) continue;
                out->normal[d] = tiles[i].plane[0][o + 3];
                out->normal[d + 1] = tiles[i].plane[1][o + 3];
                out->normal[d + 3] = 255;
                memcpy(out->spec_gloss + d, tiles[i].plane[1] + o, 3);
                out->spec_gloss[d + 3] = tiles[i].plane[2][o + 3];
            }
        }
    }
    free(tiles);
    out->w = aw; out->h = ah;
    out->grid = grid; out->level = level;
    out->cols = cols; out->rows = rows;
    out->tile = tile_edge; out->border = border; out->core = core;
    out->cells = pairs; out->ncells = used;
    return 1;
}

/* args: {"material": name, "size": n (16..512, default 256)}; a direct image name works too. */
static int model_material_tex(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    char mat[MS_NAME] = "", img[MS_NAME] = "";
    long long size = MS_TEX_DEFAULT;
    unsigned char *txt = NULL, *bim = NULL, *rgba = NULL, *thumb = NULL, *png = NULL;
    size_t tl = 0, bl = 0, pl = 0;
    sh_imgpreview_record rec;
    int ok = 0;
    if (!sh_asset_arg_string(req, "material", mat, sizeof mat) || !mat[0])
        return sh_asset_fail(why, why_cap, "Choose a material to show on the model.");
    sh_asset_arg_int(req, "size", 16, 512, &size);
    if (sh_asset_source && sh_asset_source->texture(mat, (unsigned)size, out)) return 1;
    if (read_kind(SH_ASSET_MATERIAL, mat, SH_ASSETS_DECL_MAX, &rec, &txt, &tl)) {
        char pages_stem[MS_NAME] = "";
        if (decl_pages_stem((const char *)txt, tl, pages_stem, sizeof pages_stem)) {
            ok = model_pages_tex(req, mat, pages_stem, out, why, why_cap);
            goto done;
        }
        if (mem_has(txt, tl, "usevirtualmapping")) {
            unsigned w = 0, h = 0;
            sh_vt_channel_info info;
            if (sh_vt_channel_read(mat, NULL, SH_VT_PLANE_ALBEDO, (unsigned)size, &rgba, &w, &h, &info) == 1 &&
                rgba && w && h && (png = png_encode(rgba, w, h, &pl)) != NULL) {
                sh_text_append(out, "{", 1);
                sh_asset_json_key(out, "material", 0); sh_asset_json_string(out, mat);
                j_str(out, "image", mat);
                j_int(out, "width", w); j_int(out, "height", h);
                j_int(out, "srcWidth", info.rect[2]); j_int(out, "srcHeight", info.rect[3]);
                j_key(out, "uri"); sh_text_append_str(out, "\"data:image/png;base64,");
                b64_raw(out, png, pl);
                sh_text_append(out, "\"}", 2);
                ok = 1;
                goto done;
            }
            free(rgba); rgba = NULL;
        }
        if (!decl_image((const char *)txt, tl, img, sizeof img)) {
            sh_asset_fail(why, why_cap, mem_has(txt, tl, "virtual") ? VT_SENTENCE : "This material names no image the viewer can read.");
            goto done;
        }
    } else strncpy_s(img, sizeof img, mat, _TRUNCATE);
    if (!sh_asset_lookup(SH_ASSET_IMAGE, img, &rec) ||
        !read_kind(SH_ASSET_IMAGE, rec.name, SH_ASSETS_READ_MAX, NULL, &bim, &bl)) {
        /* Model materials in the SnapMap files are virtual-textured: their images were baked into the
         * virtual texture and ship no image row. The page shows those through the material preview. */
        sh_asset_fail(why, why_cap, txt && mem_has(txt, tl, "virtual") ? VT_SENTENCE :
                      txt ? "This material's image is not in the game's files." : "This material is not in the game's files.");
        goto done;
    }
    if (bl < 0x40 || memcmp(bim + 4, "\x07MIB", 4) != 0) { sh_asset_fail(why, why_cap, "This material's image could not be read."); goto done; }
    /* Mip records from +0x2A: BE level, face, width, height, size, data. Take face 0 of the smallest level
     * still at least `size` on its longer side. */
    {
        size_t at = 0x2A, best_at = 0;
        unsigned bw = 0, bh = 0, bsz = 0, src_w = 0, src_h = 0, level = 0, want = (unsigned)size;
        if (at + 20u <= bl && be32(bim + at) == 0 && be32(bim + at + 4) == 0) {
            src_w = bw = be32(bim + at + 8); src_h = bh = be32(bim + at + 12); bsz = be32(bim + at + 16);
            if (!bw || !bh || bw > 16384u || bh > 16384u || bsz > bl - at - 20u) bw = 0;
            else { best_at = at + 20u; at = best_at + bsz; }
        }
        /* Walk face-0 records that are each the next level of the last while the picked one is larger than
         * wanted and the next still covers it (imgpreview.c's bim_pick_mip). */
        while (bw && (bw > want || bh > want) && at + 20u <= bl) {
            unsigned lv = be32(bim + at), face = be32(bim + at + 4), w = be32(bim + at + 8), h = be32(bim + at + 12), sz = be32(bim + at + 16);
            if (!w || !h || sz > bl - at - 20u) break;
            size_t data = at + 20u;
            at = data + sz;
            if (face) continue;
            if (lv != level + 1u || w != (bw > 1 ? bw / 2u : 1u) || h != (bh > 1 ? bh / 2u : 1u) || (w < want && h < want)) break;
            best_at = data; bw = w; bh = h; bsz = sz; level = lv;
        }
        if (!bw) { sh_asset_fail(why, why_cap, "This material's image could not be read."); goto done; }
        unsigned fmt = le32(bim + 0x20);
        rgba = (unsigned char *)malloc(bcn_rgba_size(bw, bh));
        if (!rgba) { sh_asset_fail(why, why_cap, "There was not enough memory to show this material."); goto done; }
        if (!bcn_decode(fmt, bim + best_at, bsz, bw, bh, rgba)) { sh_asset_fail(why, why_cap, "This image uses a format the viewer cannot show."); goto done; }
        unsigned dw = bw, dh = bh;
        if (dw > (unsigned)size || dh > (unsigned)size) {
            if (dw >= dh) { dh = dh * (unsigned)size / dw; dw = (unsigned)size; }
            else { dw = dw * (unsigned)size / dh; dh = (unsigned)size; }
            if (!dw) dw = 1; if (!dh) dh = 1;
        }
        thumb = (unsigned char *)malloc((size_t)dw * dh * 4u);
        if (!thumb) { sh_asset_fail(why, why_cap, "There was not enough memory to show this material."); goto done; }
        downscale(rgba, bw, bh, BCN_PAD(bw), thumb, dw, dh);
        png = png_encode(thumb, dw, dh, &pl);
        if (!png) { sh_asset_fail(why, why_cap, "There was not enough memory to show this material."); goto done; }
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "material", 0); sh_asset_json_string(out, mat);
        j_str(out, "image", rec.name);
        j_int(out, "width", dw); j_int(out, "height", dh);
        j_int(out, "srcWidth", src_w); j_int(out, "srcHeight", src_h);
        j_int(out, "format", fmt);
        j_key(out, "uri"); sh_text_append_str(out, "\"data:image/png;base64,");
        b64_raw(out, png, pl);
        sh_text_append(out, "\"}", 2);
        ok = 1;
    }
done:
    free(txt); free(bim); free(rgba); free(thumb); free(png);
    return ok;
}

/* ===================================================================================== export (asset_export.c) */
/* The selection decoded whole for the exporter: every surface (kit surfaces too, flagged), never clustered, with
 * the canonical mesh, surface, material, joint and attach-tag names. A static model's surfaces carry no name of
 * their own in the file, so each is named by its material. */
typedef struct export_anim_buf {
    sh_export_anim_track *tracks;
    float **times;
    float **values;
    uint32_t ntracks;
} export_anim_buf;

typedef struct export_priv {
    ms_mesh m;
    skel k;
    wire w;
    target t;
    sh_export_surface *surf;
    sh_export_tag *tags;
    sh_export_piece *pieces;
    sh_export_anim *anims;
    export_anim_buf *anim_bufs;
    uint32_t nanims;
    float *cm_pos;
    unsigned char *cm_nrm;
    uint32_t *cm_idx;
} export_priv;

static void export_anim_buf_free(export_anim_buf *ab)
{
    if (!ab) return;
    for (uint32_t i = 0; i < ab->ntracks; ++i) {
        free(ab->times ? ab->times[i] : NULL);
        free(ab->values ? ab->values[i] : NULL);
    }
    free(ab->tracks); free(ab->times); free(ab->values);
    memset(ab, 0, sizeof *ab);
}

void sh_asset_model_export_free(sh_export_model *out)
{
    export_priv *p = out ? (export_priv *)out->priv : NULL;
    if (p) {
        ms_free(&p->m); skel_free(&p->k); wire_free(&p->w); target_free(&p->t);
        free(p->surf); free(p->tags); free(p->pieces);
        if (p->anim_bufs) {
            for (uint32_t i = 0; i < p->nanims; ++i) export_anim_buf_free(&p->anim_bufs[i]);
            free(p->anim_bufs);
        }
        free(p->anims);
        free(p->cm_pos); free(p->cm_nrm); free(p->cm_idx);
        free(p);
    }
    if (out) memset(out, 0, sizeof *out);
}

static int clip_priority(const char *name)
{
    if (!name || !name[0]) return 100;
    if (strstr(name, "idle")) return 0;
    if (strstr(name, "walk")) return 1;
    if (strstr(name, "run")) return 2;
    if (strstr(name, "leap")) return 3;
    if (strstr(name, "attack")) return 4;
    if (strstr(name, "stand")) return 5;
    return 10;
}

/* Decode one md6anim clip into sparse-keyframed glTF animation tracks on skeleton `k`. */
static int extract_export_anim(const char *clip_name, const char *anim_path, const char *skel_name, const skel *k,
                               sh_export_anim *out_a, export_anim_buf *buf)
{
    unsigned char *b = NULL; size_t n = 0;
    anim a; skel ka;
    int *map = NULL;
    long *fs_cursor[3] = { NULL, NULL, NULL };
    int ok = 0;
    memset(&a, 0, sizeof a); memset(&ka, 0, sizeof ka);
    memset(out_a, 0, sizeof *out_a); memset(buf, 0, sizeof *buf);
    if (!k || !k->nj || !read_kind(SH_ASSET_ANIMATION, anim_path, SH_ASSETS_READ_MAX, NULL, &b, &n)) return 0;
    if (!decode_anim(b, n, &a)) { free(b); return 0; }

    const skel *src = k;
    if (a.skeleton[0] && (!skel_name || _stricmp(a.skeleton, skel_name) != 0)) {
        if (read_skel(a.skeleton, &ka)) src = &ka;
    }
    map = (int *)malloc(k->nj * sizeof *map);
    if (!map) goto done;
    for (unsigned j = 0; j < k->nj; ++j) map[j] = src == k ? (int)j : skel_find(src, k->names[j]);

    int const_ord[3][256], anim_ord[3][256];
    for (int c = 0; c < 3; ++c) {
        for (int i = 0; i < 256; ++i) { const_ord[c][i] = -1; anim_ord[c][i] = -1; }
        for (unsigned i = 0; i < a.count[c]; ++i) const_ord[c][a.map[c][i]] = (int)i;
        for (unsigned i = 0; i < a.count[4 + c]; ++i) anim_ord[c][a.map[4 + c][i]] = (int)i;
        if (a.count[4 + c]) {
            fs_cursor[c] = (long *)malloc((size_t)a.sets * a.count[4 + c] * sizeof(long));
            if (!fs_cursor[c]) goto done;
            for (unsigned si = 0; si < a.sets; ++si) {
                const anim_fs *f = &a.fs[si];
                unsigned fr = f->frame_range, rb = (fr + 7u) >> 3;
                const unsigned char *bits = a.b + f->base + f->bits[c];
                long cur = 0;
                for (unsigned ord = 0; ord < a.count[4 + c]; ++ord) {
                    fs_cursor[c][(size_t)si * a.count[4 + c] + ord] = cur;
                    const unsigned char *rec = bits + (size_t)ord * rb;
                    for (unsigned pos = 1; pos < fr; ++pos)
                        if (rec[pos >> 3] & (0x80u >> (pos & 7u))) cur++;
                }
            }
        }
    }

    uint32_t max_tracks = k->nj * 3u;
    buf->tracks = (sh_export_anim_track *)calloc(max_tracks, sizeof *buf->tracks);
    buf->times = (float **)calloc(max_tracks, sizeof(float *));
    buf->values = (float **)calloc(max_tracks, sizeof(float *));
    if (!buf->tracks || !buf->times || !buf->values) goto done;

    float fps = (float)(a.fps ? a.fps : 60u);
    uint32_t nt = 0;
    for (unsigned j = 0; j < k->nj; ++j) {
        int m = map[j];
        if (m < 0 || m >= 256) continue;
        for (int c = 0; c < 3; ++c) {
            int comps = c == 0 ? 4 : 3;
            int aord = anim_ord[c][m];
            int cord = const_ord[c][m];
            if (aord < 0 && cord < 0) continue;

            if (aord >= 0) {
                unsigned cap = a.sets + 2u;
                for (unsigned si = 0; si < a.sets; ++si) {
                    const anim_fs *f = &a.fs[si];
                    unsigned fr = f->frame_range, rb = (fr + 7u) >> 3;
                    const unsigned char *rec = a.b + f->base + f->bits[c] + (size_t)aord * rb;
                    for (unsigned pos = 1; pos < fr; ++pos)
                        if (rec[pos >> 3] & (0x80u >> (pos & 7u))) cap++;
                }
                float *tm = (float *)malloc((size_t)cap * sizeof(float));
                float *vl = (float *)malloc((size_t)cap * comps * sizeof(float));
                if (!tm || !vl) { free(tm); free(vl); goto done; }
                uint32_t nk = 0;
                unsigned last_frame = 0;
                for (unsigned si = 0; si < a.sets; ++si) {
                    const anim_fs *f = &a.fs[si];
                    unsigned fr = f->frame_range, rb = (fr + 7u) >> 3;
                    const unsigned char *rec = a.b + f->base + f->bits[c] + (size_t)aord * rb;
                    float val[4] = { 0, 0, 0, 1 };
                    if (f->frame_start < a.frames && (!nk || f->frame_start > last_frame) &&
                        anim_value(&a, si, c, (unsigned)aord, -1, val)) {
                        if (c == 0 && nk > 0) {
                            float *pv = vl + (size_t)(nk - 1) * 4u;
                            if (pv[0] * val[0] + pv[1] * val[1] + pv[2] * val[2] + pv[3] * val[3] < 0.0f)
                                for (int e = 0; e < 4; ++e) val[e] = -val[e];
                        }
                        tm[nk] = (float)f->frame_start / fps;
                        memcpy(vl + (size_t)nk * comps, val, (size_t)comps * sizeof(float));
                        last_frame = f->frame_start;
                        nk++;
                    }
                    long entry = fs_cursor[c][(size_t)si * a.count[4 + c] + (unsigned)aord];
                    for (unsigned pos = 1; pos < fr; ++pos) {
                        if (!(rec[pos >> 3] & (0x80u >> (pos & 7u)))) continue;
                        unsigned frm = f->frame_start + pos;
                        if (frm < a.frames && (!nk || frm > last_frame) &&
                            anim_value(&a, si, c, (unsigned)aord, entry, val)) {
                            if (c == 0 && nk > 0) {
                                float *pv = vl + (size_t)(nk - 1) * 4u;
                                if (pv[0] * val[0] + pv[1] * val[1] + pv[2] * val[2] + pv[3] * val[3] < 0.0f)
                                    for (int e = 0; e < 4; ++e) val[e] = -val[e];
                            }
                            tm[nk] = (float)frm / fps;
                            memcpy(vl + (size_t)nk * comps, val, (size_t)comps * sizeof(float));
                            last_frame = frm;
                            nk++;
                        }
                        entry++;
                    }
                }
                if (nk > 0 && a.frames > 1 && last_frame < a.frames - 1u && nk < cap) {
                    tm[nk] = (float)(a.frames - 1u) / fps;
                    memcpy(vl + (size_t)nk * comps, vl + (size_t)(nk - 1u) * comps, (size_t)comps * sizeof(float));
                    nk++;
                }
                if (!nk) { free(tm); free(vl); continue; }
                buf->times[nt] = tm;
                buf->values[nt] = vl;
                buf->tracks[nt].joint = j;
                buf->tracks[nt].path = c;
                buf->tracks[nt].nkeys = nk;
                buf->tracks[nt].times = tm;
                buf->tracks[nt].values = vl;
                nt++;
            } else {
                float *tm = (float *)malloc(sizeof(float));
                float *vl = (float *)malloc((size_t)comps * sizeof(float));
                if (!tm || !vl) { free(tm); free(vl); goto done; }
                tm[0] = 0.0f;
                if (c == 0) {
                    size_t at = a.const_off[0] + (size_t)cord * 6u;
                    dequant3(be16(a.b + at), be16(a.b + at + 2), be16(a.b + at + 4), vl);
                } else {
                    size_t at = a.const_off[c] + (size_t)cord * 12u;
                    for (int e = 0; e < 3; ++e) {
                        float fv = bef(a.b + at + (size_t)e * 4u);
                        vl[e] = isfinite(fv) ? fv : (c == 1 ? 1.0f : 0.0f);
                    }
                }
                buf->times[nt] = tm;
                buf->values[nt] = vl;
                buf->tracks[nt].joint = j;
                buf->tracks[nt].path = c;
                buf->tracks[nt].nkeys = 1;
                buf->tracks[nt].times = tm;
                buf->tracks[nt].values = vl;
                nt++;
            }
        }
    }
    buf->ntracks = nt;
    if (!nt) goto done;
    strncpy_s(out_a->name, sizeof out_a->name, clip_name && clip_name[0] ? clip_name : anim_path, _TRUNCATE);
    out_a->frames = a.frames;
    out_a->fps = a.fps ? a.fps : 60u;
    out_a->additive = a.additive;
    out_a->ntracks = nt;
    out_a->tracks = buf->tracks;
    ok = 1;
done:
    for (int c = 0; c < 3; ++c) free(fs_cursor[c]);
    free(map);
    skel_free(&ka);
    anim_free(&a);
    free(b);
    if (!ok) export_anim_buf_free(buf);
    return ok;
}

int sh_asset_model_export(int kind, const char *name, sh_export_model *out, char *why, size_t why_cap)
{
    sh_asset_request req;
    unsigned char *b = NULL; size_t n = 0;
    int ok = 0, have = 0, skip = 0;
    memset(out, 0, sizeof *out);
    export_priv *p = (export_priv *)calloc(1, sizeof *p);
    if (!p) return sh_asset_fail(why, why_cap, "There was not enough memory to export this model.");
    out->priv = p;
    memset(&req, 0, sizeof req);
    req.kind = kind; req.name = name;
    if (!resolve(&req, &p->t, why, why_cap)) goto done;
    target *t = &p->t;
    strncpy_s(out->name, sizeof out->name, t->rec.name, _TRUNCATE);
    strncpy_s(out->type, sizeof out->type, t->type, _TRUNCATE);
    out->prim = 4;

    if (strcmp(t->type, "cm") == 0) {
        if (!t->rec.usz) {
            skip = 1;
            sh_asset_fail(why, why_cap, "This clip model is empty: the game keeps no collision data under this name.");
            goto done;
        }
        if (!read_kind(kind, t->rec.name, SH_ASSETS_READ_MAX, NULL, &b, &n)) {
            sh_asset_fail(why, why_cap, "This clip model could not be read from the game's files.");
            goto done;
        }
        if (!decode_bcm(b, n, &p->w)) { sh_asset_fail(why, why_cap, "This clip model uses a layout the exporter cannot read."); goto done; }
        if (!p->w.ne && !p->w.ntri) { skip = 1; sh_asset_fail(why, why_cap, BCM_NO_SHAPE); goto done; }
        strncpy_s(out->format, sizeof out->format, "cm", _TRUNCATE);
        if (p->w.ntri > 0 && p->w.ntri <= MS_MAX_VERTS / 3u) {
            uint32_t nv = p->w.ntri * 3u;
            p->cm_pos = (float *)malloc((size_t)nv * 12u);
            p->cm_nrm = (unsigned char *)malloc((size_t)nv * 4u);
            p->cm_idx = (uint32_t *)malloc((size_t)nv * 4u);
            if (!p->cm_pos || !p->cm_nrm || !p->cm_idx) {
                sh_asset_fail(why, why_cap, "There was not enough memory to export this model.");
                goto done;
            }
            for (uint32_t ti = 0; ti < p->w.ntri; ++ti) {
                uint32_t i0 = p->w.tri[ti * 3u], i1 = p->w.tri[ti * 3u + 1u], i2 = p->w.tri[ti * 3u + 2u];
                const float *v0 = p->w.pos + (size_t)i0 * 3u;
                const float *v1 = p->w.pos + (size_t)i1 * 3u;
                const float *v2 = p->w.pos + (size_t)i2 * 3u;
                float ux = v1[0] - v0[0], uy = v1[1] - v0[1], uz = v1[2] - v0[2];
                float vx = v2[0] - v0[0], vy = v2[1] - v0[1], vz = v2[2] - v0[2];
                float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                float len = sqrtf(nx * nx + ny * ny + nz * nz);
                if (len > 1e-8f) { nx /= len; ny /= len; nz /= len; } else { nx = 0; ny = 0; nz = 1; }
                unsigned char nb[4] = {
                    (unsigned char)((nx * 0.5f + 0.5f) * 255.0f + 0.5f),
                    (unsigned char)((ny * 0.5f + 0.5f) * 255.0f + 0.5f),
                    (unsigned char)((nz * 0.5f + 0.5f) * 255.0f + 0.5f), 255
                };
                memcpy(p->cm_pos + (size_t)(ti * 3u) * 3u, v0, 12);
                memcpy(p->cm_pos + (size_t)(ti * 3u + 1u) * 3u, v1, 12);
                memcpy(p->cm_pos + (size_t)(ti * 3u + 2u) * 3u, v2, 12);
                for (int k = 0; k < 3; ++k) {
                    memcpy(p->cm_nrm + (size_t)(ti * 3u + (uint32_t)k) * 4u, nb, 4);
                    p->cm_idx[ti * 3u + (uint32_t)k] = ti * 3u + (uint32_t)k;
                }
            }
            out->prim = 4;
            out->nv = nv; out->pos = p->cm_pos; out->nrm = p->cm_nrm;
            out->ni = nv; out->idx = p->cm_idx;
        } else {
            out->prim = 1;
            out->nv = p->w.nv; out->pos = p->w.pos;
            out->ni = p->w.ne * 2u; out->idx = p->w.edge;
        }
        p->surf = (sh_export_surface *)calloc(1, sizeof *p->surf);
        if (!p->surf) { sh_asset_fail(why, why_cap, "There was not enough memory to export this model."); goto done; }
        strncpy_s(p->surf[0].name, sizeof p->surf[0].name, t->rec.name, _TRUNCATE);   /* the clip model itself */
        p->surf[0].count = out->ni;
        out->ns = 1; out->surf = p->surf;
        ok = 1;
        goto done;
    }
    if (strcmp(t->type, "model") == 0 || strcmp(t->type, "staticParticleModel") == 0 || strcmp(t->type, "discreteAnimation") == 0) {
        const char *format;
        size_t max_read = ends_with(t->rec.name, ".bmodel") ? MS_BMODEL_READ_MAX : SH_ASSETS_READ_MAX;
        if (!t->rec.usz) { skip = 1; sh_asset_fail(why, why_cap, "This model is empty: the game keeps no geometry under this name."); goto done; }
        if (t->rec.usz > max_read) { sh_asset_fail(why, why_cap, "This model is a whole map's geometry, too large to export here."); goto done; }
        if (!read_kind(kind, t->rec.name, max_read, NULL, &b, &n)) { sh_asset_fail(why, why_cap, "This model could not be read from the game's files."); goto done; }
        if (n >= 4 && memcmp(b, "\x01\x4c\x4d\x50", 4) == 0) { format = "particle"; have = decode_particle(b, n, &p->m); out->prim = 0; }
        else if (n >= 4 && memcmp(b, "\x02\x02\x4d\x44", 4) == 0) { format = "dmodel"; have = decode_dmodel(b, n, &p->m, NULL); }
        else { format = ends_with(t->rec.name, ".bmodel") ? "bmodel" : "lwo"; have = decode_bmodel(b, n, &p->m, 1); }
        free(b); b = NULL;
        if (have == 2) { skip = 1; sh_asset_fail(why, why_cap, "This model holds no drawable surface: it is an occlusion or sky shell the game never shows."); goto done; }
        if (have != 1) { sh_asset_fail(why, why_cap, p->m.over ? "This model is too large to export here." : "This model uses a layout the exporter cannot read."); goto done; }
        strncpy_s(out->format, sizeof out->format, format, _TRUNCATE);
    } else {
        strncpy_s(out->format, sizeof out->format, t->have_def ? "md6" : t->type, _TRUNCATE);
        if (t->mesh[0]) {
            int got = read_kind(SH_IMGPREVIEW_BASEMODEL_KIND, t->mesh, SH_ASSETS_READ_MAX, NULL, &b, &n) ?
                      decode_md6mesh(b, n, &p->m, t->have_def ? &t->def.hidden : NULL, 1, NULL, 0) : 0;
            if (got == 1) have = 1;
            else {
                if (!got && t->have_def) {
                    sh_asset_fail(why, why_cap, p->m.over ? "This model is too large to export here." : "This model's mesh could not be read from the game's files.");
                    goto done;
                }
                ms_free(&p->m);
            }
            free(b); b = NULL;
        }
        if (t->skeleton[0] && !read_skel(t->skeleton, &p->k)) memset(&p->k, 0, sizeof p->k);
        if (!have && !p->k.nj) {
            if (strcmp(t->type, "anim") == 0) {
                if (read_kind(SH_ASSET_ANIMATION, t->rec.name, SH_ASSETS_READ_MAX, NULL, &b, &n))
                    sh_asset_fail(why, why_cap, "%s", anim_why(b, n));
                else sh_asset_fail(why, why_cap, "This clip's skeleton is not in the game's files.");
            } else {
                sh_asset_fail(why, why_cap, strcmp(t->type, "skeleton") == 0 ? "This skeleton could not be read from the game's files."
                                                                              : "Nothing in the game's files draws this asset.");
            }
            goto done;
        }
    }
    strncpy_s(out->mesh, sizeof out->mesh, t->mesh, _TRUNCATE);
    strncpy_s(out->skeleton, sizeof out->skeleton, t->skeleton, _TRUNCATE);
    if (p->m.ns) {
        p->surf = (sh_export_surface *)calloc(p->m.ns, sizeof *p->surf);
        if (!p->surf) { sh_asset_fail(why, why_cap, "There was not enough memory to export this model."); goto done; }
        for (uint32_t i = 0; i < p->m.ns; ++i) {
            /* A static model's surfaces carry no name of their own: each is named by its material. */
            const char *nm = p->m.surf[i].name;
            if (!p->m.skinned && !p->m.points && p->m.surf[i].material[0]) nm = p->m.surf[i].material;
            strncpy_s(p->surf[i].name, sizeof p->surf[i].name, nm, _TRUNCATE);
            strncpy_s(p->surf[i].material, sizeof p->surf[i].material, p->m.surf[i].material, _TRUNCATE);
            p->surf[i].first = p->m.surf[i].first;
            p->surf[i].count = p->m.surf[i].count;
            p->surf[i].kit = p->m.surf[i].hidden;
            p->surf[i].blend_count = p->m.surf[i].blend_count;
            p->surf[i].blend_vbase = p->m.surf[i].blend_vbase;
            p->surf[i].blend_nv = p->m.surf[i].blend_nv;
            p->surf[i].blend_pos = p->m.surf[i].blend_pos;
        }
    }
    /* Cooked render surfaces wind clockwise when seen from outside. Both writers use
     * counterclockwise fronts and a rotation that preserves handedness. Convert the
     * render indices once, before atlas clipping. Collision has its own topology. */
    if (out->prim == 4) {
        for (uint32_t i = 0; i + 2u < p->m.ni; i += 3u) {
            uint32_t second = p->m.idx[i + 1u];
            p->m.idx[i + 1u] = p->m.idx[i + 2u];
            p->m.idx[i + 2u] = second;
        }
    }
    out->nv = p->m.nv; out->ni = p->m.ni; out->ns = p->m.ns;
    out->pos = p->m.pos; out->uv = p->m.uv; out->nrm = p->m.nrm; out->idx = p->m.idx; out->surf = p->surf;
    if (p->m.has_vcol && p->m.col) out->col = p->m.col;
    if (p->m.nblends && p->m.blend_names) {
        out->nblends = p->m.nblends;
        out->blend_names = (const char (*)[96])p->m.blend_names;
    }
    if (p->m.npieces && p->m.pieces) {
        p->pieces = (sh_export_piece *)calloc(p->m.npieces, sizeof *p->pieces);
        if (!p->pieces) { sh_asset_fail(why, why_cap, "There was not enough memory to export this model."); goto done; }
        for (uint32_t i = 0; i < p->m.npieces; ++i) {
            const ms_piece *sp = &p->m.pieces[i];
            sh_export_piece *dp = &p->pieces[i];
            memcpy(dp->trans, sp->trans, sizeof dp->trans);
            memcpy(dp->rot, sp->rot, sizeof dp->rot);
            memcpy(dp->bounds, sp->bounds, sizeof dp->bounds);
            dp->hull_nv = sp->hull_nv;
            dp->hull_ni = sp->hull_ni;
            dp->hull_prim = sp->hull_prim;
            dp->hull_pos = sp->hull_pos;
            dp->hull_idx = sp->hull_idx;
        }
        out->npieces = p->m.npieces;
        out->pieces = p->pieces;
    }
    out->skinned = p->m.skinned && p->k.nj > 0;
    if (out->skinned) { out->jnt = p->m.jnt; out->wgt = p->m.wgt; }
    if (p->k.nj) {
        out->nj = p->k.nj;
        out->joint = (const char (*)[64])p->k.names;
        out->parent = p->k.parent;
        out->jq = p->k.q; out->js = p->k.s; out->jt = p->k.t; out->jworld = p->k.world;
    }
    if (t->have_def && t->def.ntags) {
        p->tags = (sh_export_tag *)calloc(t->def.ntags, sizeof *p->tags);
        if (!p->tags) { sh_asset_fail(why, why_cap, "There was not enough memory to export this model."); goto done; }
        for (unsigned i = 0; i < t->def.ntags; ++i) {
            strncpy_s(p->tags[i].name, sizeof p->tags[i].name, t->def.tags[i].name, _TRUNCATE);
            strncpy_s(p->tags[i].parent, sizeof p->tags[i].parent, t->def.tags[i].parent, _TRUNCATE);
            memcpy(p->tags[i].trans, t->def.tags[i].trans, sizeof p->tags[i].trans);
            memcpy(p->tags[i].rot, t->def.tags[i].rot, sizeof p->tags[i].rot);
        }
        out->ntags = t->def.ntags; out->tags = p->tags;
    }
    /* Animations: single clip for `anim`, or up to MS_MAX_EXPORT_ANIMS clips for an `md6Def`. */
    if (p->k.nj > 0) {
        if (strcmp(t->type, "anim") == 0 && t->clip[0]) {
            p->anims = (sh_export_anim *)calloc(1, sizeof *p->anims);
            p->anim_bufs = (export_anim_buf *)calloc(1, sizeof *p->anim_bufs);
            if (p->anims && p->anim_bufs && extract_export_anim(t->clip, t->clip, t->skeleton, &p->k, &p->anims[0], &p->anim_bufs[0])) {
                p->nanims = 1;
            } else {
                if (read_kind(SH_ASSET_ANIMATION, t->clip, SH_ASSETS_READ_MAX, NULL, &b, &n))
                    sh_asset_fail(why, why_cap, "%s", anim_why(b, n));
                else sh_asset_fail(why, why_cap, "This clip could not be read from the game's files.");
                goto done;
            }
        } else if (t->have_def && t->def.nclips > 0) {
            uint32_t max_a = MS_MAX_EXPORT_ANIMS;
            if (max_a > 8u) max_a = 8u;
            p->anims = (sh_export_anim *)calloc(max_a, sizeof *p->anims);
            p->anim_bufs = (export_anim_buf *)calloc(max_a, sizeof *p->anim_bufs);
            if (p->anims && p->anim_bufs) {
                unsigned char *used = (unsigned char *)calloc(t->def.nclips, 1);
                if (used) {
                    /* First pass: prioritize idle/walk/run/leap/attack/stand, then fill remaining slots. */
                    for (int pass = 0; pass < 2 && p->nanims < max_a; ++pass) {
                        for (unsigned i = 0; i < t->def.nclips && p->nanims < max_a; ++i) {
                            if (used[i]) continue;
                            int pri = clip_priority(t->def.clips[i].name);
                            if (pass == 0 && pri >= 10) continue;
                            if (!sh_asset_has(SH_ASSET_ANIMATION, t->def.clips[i].anim)) { used[i] = 1; continue; }
                            used[i] = 1;
                            if (extract_export_anim(t->def.clips[i].name, t->def.clips[i].anim, t->skeleton, &p->k,
                                                    &p->anims[p->nanims], &p->anim_bufs[p->nanims]))
                                p->nanims++;
                        }
                    }
                    free(used);
                }
            }
        }
        out->nanims = p->nanims;
        out->anims = p->nanims ? p->anims : NULL;
    }
    ok = 1;
done:
    free(b);
    if (!ok) sh_asset_model_export_free(out);
    return ok ? 1 : skip ? -1 : 0;
}

/* ===================================================================================== fast bounds & placement */
/* Scan cooked .lwo / .bmodel surface vertex positions in place without allocating mesh or index arrays,
 * so even large _world.bmodel geometry resolves bounds with zero vertex-buffer allocations. */
static int bmodel_bounds_only(const unsigned char *d, size_t n, float out_bounds[6])
{
    mr r = { d, n, 8 };
    uint32_t surfaces = 0;
    int have = 0;
    if (n < 12 || memcmp(d + 1, "\x4c\x4d\x42", 3) != 0 || !mr_u32(&r, &surfaces)) return 0;
    if (!surfaces || (d[0] != 0x1b && d[0] != 0x1a && d[0] != 0x19) || surfaces > MS_MAX_SURFACES) return 0;
    const size_t hash_bytes = d[0] == 0x1b ? 4u : 0u;
    for (uint32_t s = 0; s < surfaces; ++s) {
        const unsigned char *mat, *p, *verts;
        uint32_t ml = 0;
        if (!mr_idstr(&r, &mat, &ml) || !mr_take(&r, hash_bytes, NULL) || !mr_take(&r, 12, &p)) return 0;
        uint32_t patches = be32(p + 8);
        if (patches > 10000u) return 0;
        for (uint32_t i = 0; i < patches; ++i) {
            const unsigned char *ps = NULL; uint32_t pl = 0;
            if (!mr_idstr(&r, &ps, &pl)) return 0;
        }
        if (!mr_take(&r, 52, &p)) return 0;
        uint32_t nv = be32(p), ni = be32(p + 4);
        if (!nv || !ni || ni % 3u || nv > 65536u || ni > MS_MAX_INDICES ||
            !mr_take(&r, (size_t)nv * 48u, &verts) || !mr_take(&r, (size_t)ni * 2u, NULL) || !mr_take(&r, 32, NULL))
            return 0;
        for (uint32_t i = 0; i < nv; ++i) {
            const unsigned char *v = verts + (size_t)i * 48u;
            float x = bef(v), y = bef(v + 4), z = bef(v + 8);
            if (!finite3(x, y, z)) return 0;
            if (!have) {
                out_bounds[0] = out_bounds[3] = x;
                out_bounds[1] = out_bounds[4] = y;
                out_bounds[2] = out_bounds[5] = z;
                have = 1;
            } else {
                if (x < out_bounds[0]) out_bounds[0] = x;
                if (x > out_bounds[3]) out_bounds[3] = x;
                if (y < out_bounds[1]) out_bounds[1] = y;
                if (y > out_bounds[4]) out_bounds[4] = y;
                if (z < out_bounds[2]) out_bounds[2] = z;
                if (z > out_bounds[5]) out_bounds[5] = z;
            }
        }
    }
    return have;
}

static int bounds_valid6(const float b[6])
{
    for (int i = 0; i < 6; ++i) if (!isfinite(b[i])) return 0;
    return b[0] <= b[3] && b[1] <= b[4] && b[2] <= b[5];
}

static int compute_model_bounds_uncached(const char *asset_name, float out_bounds[6], int depth)
{
    static const int k_kinds[] = { SH_ASSET_MODEL, SH_ASSET_BMODEL, SH_ASSET_MODULE };
    sh_imgpreview_record rec;
    unsigned char *b = NULL;
    size_t n = 0;
    ms_mesh m;
    int ok = 0;

    if (!asset_name || !asset_name[0] || depth > 2) return 0;
    for (size_t ki = 0; ki < sizeof k_kinds / sizeof k_kinds[0]; ++ki) {
        int kind = k_kinds[ki];
        if (!sh_asset_lookup(kind, asset_name, &rec)) continue;
        if (!rec.usz || !rec.type || strcmp(rec.type, "_defaulted_") == 0) continue;
        if (strcmp(rec.type, "md6Def") == 0) {
            target t;
            memset(&t, 0, sizeof t);
            memset(&m, 0, sizeof m);
            if (load_md6def(&t, rec.name) && t.mesh[0] &&
                read_kind(SH_IMGPREVIEW_BASEMODEL_KIND, t.mesh, SH_ASSETS_READ_MAX, NULL, &b, &n) &&
                decode_md6mesh(b, n, &m, &t.def.hidden, 0, NULL, 0) == 1 && m.have_bounds &&
                bounds_valid6(m.bounds)) {
                memcpy(out_bounds, m.bounds, 6 * sizeof(float));
                ok = 1;
            }
            free(b); b = NULL;
            ms_free(&m);
            target_free(&t);
            if (ok) return 1;
        } else if (strcmp(rec.type, "model") == 0 || strcmp(rec.type, "staticParticleModel") == 0 ||
                   strcmp(rec.type, "discreteAnimation") == 0) {
            size_t max_read = ends_with(rec.name, ".bmodel") ? MS_BMODEL_READ_MAX : SH_ASSETS_READ_MAX;
            if (rec.usz <= max_read && read_kind(kind, rec.name, max_read, NULL, &b, &n)) {
                if (n >= 4 && memcmp(b, "\x01\x4c\x4d\x50", 4) == 0) {
                    memset(&m, 0, sizeof m);
                    if (decode_particle(b, n, &m) == 1 && m.have_bounds && bounds_valid6(m.bounds)) {
                        memcpy(out_bounds, m.bounds, 6 * sizeof(float));
                        ok = 1;
                    }
                    ms_free(&m);
                } else if (n >= 4 && memcmp(b, "\x02\x02\x4d\x44", 4) == 0) {
                    memset(&m, 0, sizeof m);
                    if (decode_dmodel(b, n, &m, NULL) == 1 && m.have_bounds && bounds_valid6(m.bounds)) {
                        memcpy(out_bounds, m.bounds, 6 * sizeof(float));
                        ok = 1;
                    }
                    ms_free(&m);
                } else if (bmodel_bounds_only(b, n, out_bounds) && bounds_valid6(out_bounds)) {
                    ok = 1;
                }
            }
            free(b); b = NULL;
            if (ok) return 1;
        }
    }

    if (read_kind(SH_IMGPREVIEW_BASEMODEL_KIND, asset_name, SH_ASSETS_READ_MAX, NULL, &b, &n)) {
        memset(&m, 0, sizeof m);
        if (decode_md6mesh(b, n, &m, NULL, 0, NULL, 0) == 1 && m.have_bounds && bounds_valid6(m.bounds)) {
            memcpy(out_bounds, m.bounds, 6 * sizeof(float));
            ok = 1;
        }
        free(b); b = NULL;
        ms_free(&m);
        if (ok) return 1;
    }

    {
        char *txt = NULL;
        size_t len = 0;
        char ref[MS_NAME] = "";
        if (read_text(SH_ASSET_BREAKABLE, asset_name, &txt, &len, NULL)) {
            decl_field(txt, len, "model", ref, sizeof ref);
            free(txt);
            if (ref[0] && _stricmp(ref, asset_name) != 0)
                return compute_model_bounds_uncached(ref, out_bounds, depth + 1);
        }
    }
    return 0;
}

#define MS_BOUNDS_CACHE_CAP 64u
typedef struct bounds_cache_slot {
    char name[MS_NAME];
    float bounds[6];
    int ok;
    int used;
} bounds_cache_slot;

static SRWLOCK g_bounds_cache_lock = SRWLOCK_INIT;
static bounds_cache_slot g_bounds_cache[MS_BOUNDS_CACHE_CAP];
static unsigned g_bounds_cache_hand = 0;

int sh_stage_model_bounds(const char *asset_name, float out_bounds[6])
{
    float local_b[6] = { 0 };
    if (!asset_name || !asset_name[0] || !out_bounds || strlen(asset_name) >= MS_NAME) return 0;

    AcquireSRWLockShared(&g_bounds_cache_lock);
    for (unsigned i = 0; i < MS_BOUNDS_CACHE_CAP; ++i) {
        const bounds_cache_slot *s = &g_bounds_cache[i];
        if (s->used && _stricmp(s->name, asset_name) == 0) {
            int hit_ok = s->ok;
            if (hit_ok) memcpy(out_bounds, s->bounds, 6 * sizeof(float));
            ReleaseSRWLockShared(&g_bounds_cache_lock);
            return hit_ok;
        }
    }
    ReleaseSRWLockShared(&g_bounds_cache_lock);

    int ok = compute_model_bounds_uncached(asset_name, local_b, 0);

    AcquireSRWLockExclusive(&g_bounds_cache_lock);
    int present = 0;
    for (unsigned i = 0; i < MS_BOUNDS_CACHE_CAP; ++i) {
        if (g_bounds_cache[i].used && _stricmp(g_bounds_cache[i].name, asset_name) == 0) {
            present = 1;
            break;
        }
    }
    if (!present) {
        bounds_cache_slot *dst = &g_bounds_cache[g_bounds_cache_hand++ % MS_BOUNDS_CACHE_CAP];
        strncpy_s(dst->name, sizeof dst->name, asset_name, _TRUNCATE);
        if (ok) memcpy(dst->bounds, local_b, 6 * sizeof(float));
        else memset(dst->bounds, 0, sizeof dst->bounds);
        dst->ok = ok;
        dst->used = 1;
    }
    ReleaseSRWLockExclusive(&g_bounds_cache_lock);

    if (ok) memcpy(out_bounds, local_b, 6 * sizeof(float));
    return ok;
}

int sh_stage_model_placement_info(const char *asset_name, char *clip_out, size_t clip_cap,
                                  int *same_name_clip, float out_bounds[6])
{
    char clip_buf[MS_NAME] = "";
    float b[6] = { 0 };
    int has_clip = 0, has_bounds = 0;

    if (clip_out && clip_cap) clip_out[0] = '\0';
    if (same_name_clip) *same_name_clip = 0;
    if (out_bounds) memset(out_bounds, 0, 6 * sizeof(float));
    if (!asset_name || !asset_name[0]) return 0;

    has_clip = find_collision(asset_name, clip_buf, sizeof clip_buf);
    if (has_clip) {
        if (clip_out && clip_cap) strncpy_s(clip_out, clip_cap, clip_buf, _TRUNCATE);
        if (same_name_clip) *same_name_clip = (_stricmp(clip_buf, asset_name) == 0) ? 1 : 0;
    }
    if (out_bounds) {
        has_bounds = sh_stage_model_bounds(asset_name, b);
        if (has_bounds) memcpy(out_bounds, b, 6 * sizeof(float));
    }
    return (has_clip || has_bounds) ? 1 : 0;
}

static int model_placement_info(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    char clip[MS_NAME] = "";
    float b[6] = { 0 };
    int same_name = 0, has_clip = 0, has_bounds = 0;
    if (!req || !req->name || !req->name[0])
        return sh_asset_fail(why, why_cap, "Choose a model to inspect.");
    (void)sh_stage_model_placement_info(req->name, clip, sizeof clip, &same_name, NULL);
    has_clip = clip[0] != '\0';
    has_bounds = sh_stage_model_bounds(req->name, b);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0); sh_asset_json_string(out, req->name);
    j_str(out, "clipModel", clip);
    j_bool(out, "hasClip", has_clip);
    j_bool(out, "sameNameClip", has_clip && same_name);
    j_bool(out, "hasBounds", has_bounds);
    if (has_bounds) j_nums(out, "bounds", b, 6);
    sh_text_append(out, "}", 1);
    return 1;
}

/* A cooked material has one binding per line inside its outer braces. Its atlas
 * image name can include sampler options and spaces inside the quoted value. */
static tk decl_decal_image(const char *txt, size_t len)
{
    lx l = { txt, len, 0 };
    size_t last = 0;
    int depth = 0, start = 1;
    for (;;) {
        tk t = lx_next(&l);
        if (t.k == TK_END) return t;
        if (memchr(txt + last, '\n', (size_t)(t.s - txt) - last)) start = 1;
        last = l.at;
        if (t.k == TK_OPEN) { ++depth; start = 1; continue; }
        if (t.k == TK_CLOSE) { --depth; start = 1; continue; }
        if (depth == 1 && start && t.k == TK_WORD &&
            (tk_is(&t, "decaldiffusemap") || tk_is(&t, "decalspecularmap") || tk_is(&t, "decalbumpmap"))) {
            lx next = l;
            tk value = lx_next(&next);
            if ((value.k == TK_WORD || value.k == TK_STR) && value.n &&
                !memchr(txt + last, '\n', (size_t)(value.s - txt) - last))
                return value;
        }
        start = 0;
    }
}

static int model_material_dims(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    char img[MS_NAME] = "";
    char *atlas_image = NULL;
    unsigned char *txt = NULL, *bim = NULL;
    size_t tl = 0, bl = 0;
    sh_imgpreview_record rec;
    unsigned w = 0, h = 0;
    int flags, result, projectable = 0, image_kind = SH_ASSET_IMAGE;
    long long rw, rh;

    if (!req || !req->name || !req->name[0])
        return sh_asset_fail(why, why_cap, "Choose a material to inspect.");
    flags = req->kind & (SH_ASSET_FLAG_CAMPAIGN | SH_ASSET_FLAG_SNAPMAP);
    if (sh_asset_arg_int(req, "atlasWidth", 1, INT_MAX, &rw) &&
        sh_asset_arg_int(req, "atlasHeight", 1, INT_MAX, &rh)) {
        w = (unsigned)rw;
        h = (unsigned)rh;
    }
    result = sh_asset_record(SH_ASSET_MATERIAL | flags, req->name, SH_ASSETS_DECL_MAX, &rec, &txt, &tl);
    if (result == SH_IMGPREVIEW_READ_OK) {
        char pages_stem[MS_NAME] = "";
        tk decal = decl_decal_image((const char *)txt, tl);
        projectable = decal.k != TK_END;
        if (!w && projectable) {
            image_kind = SH_ASSET_DECALATLAS;
            atlas_image = sh_textn(decal.s, decal.n);
        }
        if (!w && decl_pages_stem((const char *)txt, tl, pages_stem, sizeof pages_stem) && g_pages_reader) {
            sh_pages_info pinfo;
            memset(&pinfo, 0, sizeof pinfo);
            if (g_pages_reader(pages_stem, 0, NULL, 0, 1, NULL, &pinfo) >= 0 && pinfo.pages_wide > 0) {
                w = pinfo.pages_wide * 128u;
                h = pinfo.pages_wide * 128u;
            }
        }
        if (!w && !projectable) decl_image((const char *)txt, tl, img, sizeof img);
    } else if (result == SH_IMGPREVIEW_READ_MISSING) {
        strncpy_s(img, sizeof img, req->name, _TRUNCATE);
    } else {
        return sh_asset_fail(why, why_cap, "This material declaration could not be read from the game's files.");
    }
    if (!w && read_kind(image_kind | flags, atlas_image ? atlas_image : img, SH_ASSETS_READ_MAX, NULL, &bim, &bl)) {
        if (bl >= 0x40 && memcmp(bim + 4, "\x07MIB", 4) == 0 && be32(bim + 0x2A) == 0 && be32(bim + 0x2A + 4) == 0) {
            unsigned bw = be32(bim + 0x2A + 8), bh = be32(bim + 0x2A + 12);
            if (bw > 0 && bh > 0 && bw <= 16384u && bh <= 16384u) { w = bw; h = bh; }
        }
    }
    free(txt);
    free(bim);
    free(atlas_image);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0); sh_asset_json_string(out, req->name);
    j_int(out, "width", (long long)w);
    j_int(out, "height", (long long)h);
    j_bool(out, "projectable", projectable);
    sh_text_append(out, "}", 1);
    return 1;
}

static int model_rig_joints(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    target t;
    skel k;
    int have_skel = 0;
    if (!req || !req->name || !req->name[0])
        return sh_asset_fail(why, why_cap, "Choose a model to inspect.");
    if (!resolve(req, &t, why, why_cap)) return 0;
    fill_rig(&t);
    memset(&k, 0, sizeof k);
    if (t.skeleton[0]) have_skel = read_skel(t.skeleton, &k);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0); sh_asset_json_string(out, t.rec.name ? t.rec.name : req->name);
    j_str(out, "type", t.type);
    j_bool(out, "skinned", have_skel && k.nj > 0);
    j_str(out, "skeleton", t.skeleton);
    j_key(out, "joints"); sh_text_append(out, "[", 1);
    if (have_skel) {
        for (unsigned j = 0; j < k.nj; ++j) {
            if (j) sh_text_append(out, ",", 1);
            sh_asset_json_string(out, k.names[j]);
        }
    }
    sh_text_append(out, "]", 1);
    j_key(out, "tags"); sh_text_append(out, "[", 1);
    for (unsigned i = 0; i < t.def.ntags; ++i) {
        if (i) sh_text_append(out, ",", 1);
        sh_asset_json_string(out, t.def.tags[i].name);
    }
    sh_text_append(out, "]", 1);
    sh_text_append(out, "}", 1);
    skel_free(&k);
    target_free(&t);
    return 1;
}

static const sh_asset_action g_model_actions[] = {
    { "mesh",           model_mesh },
    { "anims",          model_anims },
    { "pose",           model_pose },
    { "material_tex",   model_material_tex },
    { "placement_info", model_placement_info },
    { "material_dims",  model_material_dims },
    { "rig_joints",     model_rig_joints },
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_model = { "model", g_model_actions };
