/* A single expanded viewer owns the installed record and its spatial index. Camera
 * requests never reinflate a model. Selection, preview and output share the same
 * source triangles, preserving UV seams, winding and material patch identity. */

#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <math.h>
#include <float.h>
#include <limits.h>
#include "asset_explorer_scene.h"

#define EX_READ_MAX    (512u * 1024u * 1024u)
#define EX_FACE_MAX    12000000u
#define EX_LEAF        4096u
#define EX_RAY_BLOCK   128u
#define EX_BATCH       24u
#define EX_HISTORY     12u
#define EX_GROUP_MAX   524288u
#define EX_HOVER_MAX   32768u
#define EX_HOVER_FACES 12000u
#define EX_MATERIALS   65536u

typedef unsigned char byte_t;
typedef struct { float lo[3], hi[3]; } box3;
typedef struct {
    const byte_t *v, *indices;
    unsigned nv, count, uv, nmat, *mat;
    unsigned first, leaf, leaves;
    box3 bounds;
} draw;

/* A slot indexes the permutation, never a decoded vertex or a display index.
 * Slots remain stable throughout the session, including after hiding or eviction. */
typedef struct {
    unsigned source, first, count, selected, visible, pinned, block, blocks;
    box3 bounds;
} leaf;
typedef struct { unsigned id, count; float priority, distance; } visible;
typedef struct { unsigned first, count; box3 bounds; } ray_block;
typedef struct {
    box3 bounds;
    unsigned first, count, left, right, axis;
} branch;
typedef struct {
    unsigned char *raw;
    int kind;
    char *name;
    unsigned id, revision, nfaces, ndraw, nleaf, capacity, nmat;
    char **names;
    unsigned *intern, *order;
    draw *draws;
    leaf *leaves;
    ray_block *blocks;
    unsigned nblock, block_cap;
    branch *tree;
    unsigned *draw_order, branches;
    visible *queue;
    box3 bounds;
    size_t mask_bytes;
    byte_t *past[EX_HISTORY], *hidden;
    unsigned step, states, count, hidden_count;
} world;

static world scene;
static SRWLOCK lock = SRWLOCK_INIT;

static int cancelled(const sh_asset_request *req)
{
    return req->cancelled && InterlockedCompareExchange((volatile LONG *)req->cancelled, 0, 0) != 0;
}

static unsigned be16(const byte_t *p) { return ((unsigned)p[0] << 8) | p[1]; }
static unsigned be32(const byte_t *p) { return (be16(p) << 16) | be16(p + 2); }
static float bef(const byte_t *p) { unsigned u = be32(p); float f; memcpy(&f, &u, 4); return f; }
static void xyz(const byte_t *p, float x[3])
{
    x[0] = bef(p); x[1] = bef(p + 4); x[2] = bef(p + 8);
}
static void empty(box3 *b)
{
    for (int k = 0; k < 3; ++k) { b->lo[k] = FLT_MAX; b->hi[k] = -FLT_MAX; }
}
static void include_point(box3 *b, const float *p)
{
    for (int k = 0; k < 3; ++k) {
        if (p[k] < b->lo[k]) b->lo[k] = p[k];
        if (p[k] > b->hi[k]) b->hi[k] = p[k];
    }
}
static void merge(box3 *b, const box3 *other)
{
    include_point(b, other->lo);
    include_point(b, other->hi);
}
static int overlap(const box3 *a, const box3 *b)
{
    for (int k = 0; k < 3; ++k)
        if (a->hi[k] < b->lo[k] || b->hi[k] < a->lo[k]) return 0;
    return 1;
}
static void corners(const draw *d, unsigned face, const byte_t *p[3])
{
    const byte_t *i = d->indices + face * 6;
    for (unsigned k = 0; k < 3; ++k) p[k] = d->v + be16(i + 2 * k) * 48;
}
static unsigned patch(const draw *d, const byte_t *v) { return d->uv == 32 ? be16(v + 40) : 0; }
static unsigned material(const draw *d, const byte_t *v) { return d->mat[patch(d, v)]; }
static int has(const byte_t *mask, unsigned i) { return (mask[i >> 3] >> (i & 7)) & 1; }
static void set(byte_t *mask, unsigned i) { mask[i >> 3] |= (byte_t)(1u << (i & 7)); }
static const byte_t *pins(const world *w) { return w->past[w->step]; }
static int shown(const world *w, unsigned i, int isolate)
{
    return isolate ? has(pins(w), i) : !has(w->hidden, i);
}

static void release(world *w)
{
    for (unsigned i = 0; i < w->states; ++i) free(w->past[i]);
    if (w->draws) for (unsigned i = 0; i < w->ndraw; ++i) free(w->draws[i].mat);
    for (unsigned i = 0; i < w->nmat; ++i) free(w->names[i]);
    free(w->names); free(w->intern); free(w->name); free(w->raw);
    free(w->draws); free(w->order); free(w->leaves); free(w->queue); free(w->hidden); free(w->blocks);
    free(w->tree); free(w->draw_order);
    memset(w, 0, sizeof *w);
}
void sh_explorer_shutdown(void)
{
    AcquireSRWLockExclusive(&lock);
    release(&scene);
    ReleaseSRWLockExclusive(&lock);
}

/* The record reader retains pointers into the immutable allocation. */
typedef struct { const byte_t *p; size_t n; } reader;
static const byte_t *take(reader *r, size_t n)
{
    if (n > r->n) return NULL;
    const byte_t *p = r->p;
    r->p += n; r->n -= n;
    return p;
}
static int read_name(reader *r, char name[1024])
{
    const byte_t *s = take(r, 4);
    if (!s) return 0;
    unsigned n = s[0] | ((unsigned)s[1] << 8) | ((unsigned)s[2] << 16) | ((unsigned)s[3] << 24);
    if (n >= 1024 || !(s = take(r, n))) return 0;
    while (n && !s[n - 1]) --n;
    if (memchr(s, 0, n)) return 0;
    memcpy(name, s, n); name[n] = 0;
    return 1;
}
static int intern(world *w, const char *name, unsigned *id)
{
    unsigned h = 0;
    for (const char *p = name; *p; ++p) h = h * 16777619u ^ (unsigned char)sh_path_fold(*p);
    h %= EX_MATERIALS * 2;
    while (w->intern[h]) {
        *id = w->intern[h] - 1;
        if (sh_path_eq(w->names[*id], name)) return 1;
        h = (h + 1) % (EX_MATERIALS * 2);
    }
    if (w->nmat >= EX_MATERIALS || !(w->names[w->nmat] = _strdup(name))) return 0;
    *id = w->nmat;
    w->intern[h] = ++w->nmat;
    return 1;
}
static int read_draw(world *w, reader *r, draw *d, int modern)
{
    char base[1024], name[1024];
    if (!read_name(r, base) || (modern && !take(r, 4))) return 0;
    const byte_t *p = take(r, 12);
    if (!p) return 0;
    unsigned n = be32(p + 8);
    if (n > 10000) return 0;
    d->nmat = n ? n : 1;
    d->mat = (unsigned *)calloc(d->nmat, sizeof *d->mat);
    if (!d->mat) return 0;
    for (unsigned i = 0; i < n; ++i)
        if (!read_name(r, name) || !intern(w, name, &d->mat[i])) return 0;
    if (!n && !intern(w, base, &d->mat[0])) return 0;
    int mega = 0;
    for (const char *s = base; *s; ++s) if (!_strnicmp(s, "mega", 4)) { mega = 1; break; }
    d->uv = n && (n > 1 || mega || _stricmp(name, base)) ? 32 : 12;
    if (!(p = take(r, 52))) return 0;
    d->nv = be32(p);
    unsigned ni = be32(p + 4);
    if (!d->nv || d->nv > 65536 || !ni || ni % 3 || ni / 3 > EX_FACE_MAX - w->nfaces) return 0;
    d->count = ni / 3; d->first = w->nfaces;
    w->nfaces += d->count;
    d->v = take(r, d->nv * 48);
    d->indices = take(r, ni * 2);
    return d->v && d->indices && take(r, 32);
}

static int longest(const box3 *b)
{
    int axis = 0;
    for (int k = 1; k < 3; ++k)
        if (b->hi[k] - b->lo[k] > b->hi[axis] - b->lo[axis]) axis = k;
    return axis;
}

/* Split on triangle centers, retaining the bounds of every complete primitive.
 * A balanced fallback bounds recursion even when many triangles share a center. */
typedef struct { box3 b; } extent;
static int split(world *w, unsigned src, const extent *ext, unsigned first, unsigned n, int mesh)
{
    box3 bounds;
    empty(&bounds);
    unsigned *order = w->order + first;
    for (unsigned i = 0; i < n; ++i) merge(&bounds, &ext[order[i]].b);
    if (n > (mesh ? EX_LEAF : EX_RAY_BLOCK)) {
        int axis = longest(&bounds);
        float pivot = bounds.lo[axis] + bounds.hi[axis];
        unsigned a = 0;
        for (unsigned i = 0; i < n; ++i) {
            const box3 *b = &ext[order[i]].b;
            if (b->lo[axis] + b->hi[axis] < pivot) {
                unsigned tmp = order[a]; order[a++] = order[i]; order[i] = tmp;
            }
        }
        if (a < n / 8 || n - a < n / 8) a = n / 2;
        return split(w, src, ext, first, a, mesh) && split(w, src, ext, first + a, n - a, mesh);
    }
    if (!mesh) {
        if (w->nblock == w->block_cap) {
            unsigned cap = w->block_cap ? w->block_cap * 2 : 256;
            ray_block *p = (ray_block *)realloc(w->blocks, cap * sizeof *p);
            if (!p) return 0;
            w->blocks = p; w->block_cap = cap;
        }
        ray_block *block = &w->blocks[w->nblock++];
        block->bounds = bounds; block->first = first; block->count = n;
        return 1;
    }
    if (w->nleaf == w->capacity) {
        unsigned cap = w->capacity ? w->capacity * 2 : 128;
        leaf *p = (leaf *)realloc(w->leaves, cap * sizeof *p);
        if (!p) return 0;
        w->leaves = p; w->capacity = cap;
    }
    leaf *l = &w->leaves[w->nleaf++];
    memset(l, 0, sizeof *l);
    l->source = src; l->first = first; l->count = l->visible = n; l->bounds = bounds;
    l->block = w->nblock;
    if (!split(w, src, ext, first, n, 0)) return 0;
    l->blocks = w->nblock - l->block;
    return 1;
}
/* A small upper BVH avoids testing every draw for every line of sight. */
static unsigned index_draws(world *w, unsigned first, unsigned n)
{
    unsigned id = w->branches++;
    branch *b = w->tree + id;
    unsigned *order = w->draw_order + first;
    empty(&b->bounds);
    for (unsigned i = 0; i < n; ++i) merge(&b->bounds, &w->draws[order[i]].bounds);
    if (n <= 6) { b->first = first; b->count = n; return id; }
    int axis = longest(&b->bounds);
    float pivot = b->bounds.lo[axis] + b->bounds.hi[axis];
    unsigned a = 0;
    for (unsigned i = 0; i < n; ++i) {
        const box3 *box = &w->draws[order[i]].bounds;
        if (box->lo[axis] + box->hi[axis] < pivot) {
            unsigned tmp = order[a]; order[a++] = order[i]; order[i] = tmp;
        }
    }
    if (!a || a == n || a < n / 8 || n - a < n / 8) a = n / 2;
    b->axis = (unsigned)axis;
    b->left = index_draws(w, first, a);
    b->right = index_draws(w, first + a, n - a);
    return id;
}

typedef struct { float x[3]; unsigned patch; } point;
static int index_draw(world *w, unsigned src, extent *ext, point *vertices)
{
    draw *d = &w->draws[src];
    empty(&d->bounds);
    /* A scratch row per vertex lasts for one draw. Shared corners decode once. */
    for (unsigned i = 0; i < d->nv; ++i) {
        const byte_t *v = d->v + i * 48;
        xyz(v, vertices[i].x);
        for (int a = 0; a < 3; ++a) if (!(fabsf(vertices[i].x[a]) <= 1e8f)) return 0;
        if (!isfinite(bef(v + d->uv)) || !isfinite(bef(v + d->uv + 4))) return 0;
        vertices[i].patch = patch(d, v);
    }
    for (unsigned t = 0; t < d->count; ++t) {
        const byte_t *idx = d->indices + t * 6;
        box3 *b = &ext[t].b;
        empty(b);
        unsigned pid = 0;
        for (unsigned k = 0; k < 3; ++k) {
            unsigned index = be16(idx + k * 2);
            if (index >= d->nv) return 0;
            unsigned current = vertices[index].patch;
            if (current >= d->nmat || (k && current != pid)) return 0;
            pid = current;
            include_point(b, vertices[index].x);
        }
        merge(&d->bounds, b);
        w->order[d->first + t] = t;
    }
    merge(&w->bounds, &d->bounds);
    d->leaf = w->nleaf;
    if (!split(w, src, ext, d->first, d->count, 1)) return 0;
    d->leaves = w->nleaf - d->leaf;
    return 1;
}
static int build(world *w, size_t n, const sh_asset_request *req)
{
    reader r = { w->raw, n };
    const byte_t *head = take(&r, 12);
    if (!head || head[0] < 0x19 || head[0] > 0x1b || memcmp(head + 1, "LMB", 3)) return 0;
    w->ndraw = be32(head + 8);
    if (!w->ndraw || w->ndraw > 65536) return 0;
    w->draws = (draw *)calloc(w->ndraw, sizeof *w->draws);
    w->names = (char **)calloc(EX_MATERIALS, sizeof *w->names);
    w->intern = (unsigned *)calloc(EX_MATERIALS * 2, sizeof *w->intern);
    if (!w->draws || !w->names || !w->intern) return 0;
    unsigned max_draw = 0, max_vertices = 0;
    for (unsigned i = 0; i < w->ndraw; ++i) {
        if (cancelled(req) || !read_draw(w, &r, &w->draws[i], head[0] == 0x1b)) return 0;
        if (w->draws[i].count > max_draw) max_draw = w->draws[i].count;
        if (w->draws[i].nv > max_vertices) max_vertices = w->draws[i].nv;
    }
    free(w->intern); w->intern = NULL;
    w->mask_bytes = (w->nfaces + 7) / 8;
    w->hidden = (byte_t *)calloc(w->mask_bytes, 1);
    w->past[0] = (byte_t *)calloc(w->mask_bytes, 1);
    w->states = 1;
    w->order = (unsigned *)malloc(w->nfaces * sizeof *w->order);
    w->draw_order = (unsigned *)malloc(w->ndraw * sizeof *w->draw_order);
    w->tree = (branch *)calloc(2 * w->ndraw, sizeof *w->tree);
    if (!w->hidden || !w->past[0] || !w->order || !w->tree || !w->draw_order) return 0;
    extent *ext = (extent *)malloc(max_draw * sizeof *ext);
    point *vertices = (point *)malloc(max_vertices * sizeof *vertices);
    empty(&w->bounds);
    int ok = ext && vertices;
    for (unsigned i = 0; ok && i < w->ndraw; ++i) {
        w->draw_order[i] = i;
        ok = !cancelled(req) && index_draw(w, i, ext, vertices);
    }
    free(ext); free(vertices);
    if (!ok) return 0;
    index_draws(w, 0, w->ndraw);
    w->queue = (visible *)malloc(w->nleaf * sizeof *w->queue);
    return w->queue != NULL;
}

/* Compact descriptors travel separately from the binary vertex streams. */
static void fmt(sh_text_buf *out, const char *format, ...)
{
    char s[384];
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(s, sizeof s, format, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof s) out->oom = 1;
    else sh_text_append(out, s, (size_t)n);
}
static void vec(sh_text_buf *out, const float *v)
{
    fmt(out, "[%.9g,%.9g,%.9g]", v[0], v[1], v[2]);
}
static void bounds_json(sh_text_buf *out, const box3 *b)
{
    sh_text_append_str(out, ",\"mins\":"); vec(out, b->lo);
    sh_text_append_str(out, ",\"maxs\":"); vec(out, b->hi);
}
static const char *arg(const sh_asset_request *req, const char *name)
{
    const char *s = sh_json_object_get(req->args, name);
    return s ? s : "";
}
static unsigned integer(const sh_asset_request *req, const char *name)
{
    long long i;
    return sh_asset_arg_int(req, name, 1, UINT_MAX, &i) ? (unsigned)i : 0;
}
static int yes(const sh_asset_request *req, const char *name)
{
    return !strcmp(arg(req, name), "true");
}
static int parse_number(const char **s, float *out)
{
    char *end;
    double d = strtod(*s, &end);
    if (*s == end || !(fabs(d) <= 1e12)) return 0;
    *out = (float)d;
    *s = end + strspn(end, " \t\r\n");
    return 1;
}
static int array(const sh_asset_request *req, const char *key, float *out, unsigned n)
{
    const char *s = arg(req, key);
    if (*s++ != '[') return 0;
    for (unsigned i = 0; i < n; ++i)
        if (!parse_number(&s, out + i) || *s++ != (i == n - 1 ? ']' : ',')) return 0;
    return 1;
}
static float dot3(const float *a, const float *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
static void cross(const float *a, const float *b, float *out)
{
    for (int i = 0; i < 3; ++i)
        out[i] = a[(i + 1) % 3] * b[(i + 2) % 3] - a[(i + 2) % 3] * b[(i + 1) % 3];
}
static int normalize(float *v)
{
    float l = sqrtf(dot3(v, v));
    if (!(l > 1e-12f)) return 0;
    for (int k = 0; k < 3; ++k) v[k] /= l;
    return 1;
}
static float dist(const box3 *b, const float *p)
{
    float d[3] = { 0 };
    for (int k = 0; k < 3; ++k) {
        if (p[k] < b->lo[k]) d[k] = b->lo[k] - p[k];
        if (p[k] > b->hi[k]) d[k] = p[k] - b->hi[k];
    }
    return sqrtf(dot3(d, d));
}
static int on_screen(const box3 *b, const float planes[6][4])
{
    for (int j = 0; j < 6; ++j) {
        float v = planes[j][3];
        for (int k = 0; k < 3; ++k)
            v += planes[j][k] * (planes[j][k] < 0 ? b->lo[k] : b->hi[k]);
        if (v < -0.001f) return 0;
    }
    return 1;
}
static int compare_visible(const void *a, const void *b)
{
    const visible *x = (const visible *)a, *y = (const visible *)b;
    if (x->priority != y->priority) return x->priority < y->priority ? -1 : 1;
    return (int)x->id - (int)y->id;
}
static int view(world *w, const sh_asset_request *req, sh_text_buf *out)
{
    float eye[3], vp[16], plane[6][4];
    unsigned budget = integer(req, "budget");
    int isolate = yes(req, "isolate");
    if (!array(req, "origin", eye, 3) || !array(req, "vp", vp, 16)) return 0;
    if (!budget) budget = 400000;
    for (int j = 0; j < 6; ++j)
        for (int k = 0; k < 4; ++k)
            plane[j][k] = vp[k * 4 + 3] + (j & 1 ? -1 : 1) * vp[k * 4 + j / 2];
    unsigned n = 0;
    for (unsigned i = 0; i < w->nleaf; ++i) {
        const leaf *l = w->leaves + i;
        unsigned count = isolate ? l->selected : l->visible;
        if (!count || !on_screen(&l->bounds, plane)) continue;
        visible *v = w->queue + n++;
        v->id = i; v->count = count;
        v->distance = dist(&l->bounds, eye);
        v->priority = v->distance - (l->pinned ? 1e9f : 0);
    }
    qsort(w->queue, n, sizeof *w->queue, compare_visible);
    fmt(out, "{\"revision\":%u,\"chunks\":[", w->revision);
    float radius = 1e8f;
    unsigned sent = 0, count = 0;
    for (unsigned i = 0; i < n; ++i) {
        const visible *v = w->queue + i;
        if (sent && count + v->count > budget) {
            if (v->distance < radius) radius = v->distance;
            continue;
        }
        fmt(out, "%s{\"id\":%u,\"count\":%u,\"distance\":%.9g}", sent++ ? "," : "", v->id, v->count, v->distance);
        count += v->count;
    }
    fmt(out, "],\"radius\":%.9g}", radius);
    return 1;
}

typedef struct {
    unsigned source[EX_LEAF * 3], remap[65536], rows[EX_LEAF];
    unsigned count[20000], next[20000];
} scratch;

/* Group only within a spatial leaf. The source draw owns its patch table and
 * each original vertex index, so a UV seam is never welded during upload. */
static int pack(const world *w, unsigned id, scratch *s, int isolate, sh_text_buf *bin, sh_text_buf *out)
{
    const leaf *l = &w->leaves[id];
    const draw *d = &w->draws[l->source];
    unsigned rows = 2 * d->nmat, nv = 0, ni = 0;
    memset(s->remap, 0xff, d->nv * sizeof *s->remap);
    memset(s->count, 0, rows * sizeof *s->count);
    for (unsigned j = 0; j < l->count; ++j) {
        unsigned i = l->first + j;
        if (!shown(w, i, isolate)) continue;
        const byte_t *idx = d->indices + w->order[i] * 6;
        unsigned group = 2 * patch(d, d->v + be16(idx) * 48) + has(pins(w), i);
        s->count[group] += 3;
        s->rows[ni / 3] = i;
        ni += 3;
        for (unsigned k = 0; k < 3; ++k) {
            unsigned src = be16(idx + 2 * k);
            if (s->remap[src] == UINT_MAX) {
                s->source[nv] = src;
                s->remap[src] = nv++;
            }
        }
    }
    fmt(out, "{\"id\":%u,\"offset\":%zu,\"vertices\":%u,\"indices\":%u,\"surfaces\":[", id, bin->n, nv, ni);
    unsigned base = 0;
    for (unsigned j = 0; j < rows; ++j) if (s->count[j]) {
        fmt(out, "%s{\"first\":%u,\"count\":%u,\"selected\":%s,\"material\":",
            base ? "," : "", base, s->count[j], j & 1 ? "true" : "false");
        sh_asset_json_string(out, w->names[d->mat[j / 2]]);
        sh_text_append_str(out, "}");
        s->next[j] = base;
        base += s->count[j];
    }
    sh_text_append_str(out, "]}");
    if (!ni) return 1;

    /* Reserve only the bytes returned to the page. Offsets are aligned to four. */
    size_t bytes = 24 * nv + 4 * ni;
    if (bin->n + bytes > bin->cap) {
        size_t cap = bin->cap ? bin->cap : 4096;
        while (cap < bin->n + bytes) cap *= 2;
        char *p = (char *)realloc(bin->p, cap);
        if (!p) return 0;
        bin->p = p; bin->cap = cap;
    }
    float *pos = (float *)(bin->p + bin->n), *uv = pos + 3 * nv;
    byte_t *norm = (byte_t *)(uv + 2 * nv);
    unsigned *indices = (unsigned *)(norm + 4 * nv);
    for (unsigned k = 0; k < nv; ++k) {
        const byte_t *v = d->v + s->source[k] * 48;
        xyz(v, pos + k * 3);
        uv[k * 2] = bef(v + d->uv); uv[k * 2 + 1] = bef(v + d->uv + 4);
        memcpy(norm + k * 4, v + 20, 3); norm[k * 4 + 3] = 0;
    }
    for (unsigned j = 0; j < ni / 3; ++j) {
        unsigned i = s->rows[j];
        const byte_t *idx = d->indices + w->order[i] * 6;
        unsigned group = 2 * patch(d, d->v + be16(idx) * 48) + has(pins(w), i);
        for (unsigned k = 0; k < 3; ++k) indices[s->next[group]++] = s->remap[be16(idx + k * 2)];
    }
    bin->n += bytes;
    return 1;
}
static int chunk(const world *w, const sh_asset_request *req, sh_text_buf *out)
{
    sh_text_buf *bin = req->binary;
    const char *p = arg(req, "ids");
    unsigned ids[EX_BATCH], n = 0;
    if (!bin || bin->n || integer(req, "revision") != w->revision || *p++ != '[') return 0;
    for (;;) {
        char *end;
        unsigned long id = strtoul(p, &end, 10);
        if (n == EX_BATCH || end == p || id >= w->nleaf) return 0;
        ids[n++] = id;
        p = end + strspn(end, " \n\r\t");
        if (*p == ']') break;
        if (*p++ != ',') return 0;
    }
    scratch *s = (scratch *)malloc(sizeof *s);
    if (!s) return 0;
    fmt(out, "{\"revision\":%u,\"chunks\":[", w->revision);
    int ok = 1;
    for (unsigned i = 0; i < n && ok; ++i) {
        if (bin->n + w->leaves[ids[i]].count * 84u > 4u * 1024u * 1024u) break;
        if (i) sh_text_append_str(out, ",");
        ok = !cancelled(req) && pack(w, ids[i], s, yes(req, "isolate"), bin, out);
    }
    free(s);
    sh_text_append_str(out, "]}");
    return ok;
}

typedef struct {
    float origin[3], dir[3], travel, normal[3];
    unsigned slot, leaf_id;
    int found;
} ray;
static int ray_box(const ray *r, const box3 *b)
{
    float lo = 0, hi = r->travel;
    for (int k = 0; k < 3; ++k) {
        float d = r->dir[k], o = r->origin[k];
        if (fabsf(d) < 1e-20f) {
            if (o < b->lo[k] || o > b->hi[k]) return 0;
        } else {
            float a = ((d < 0 ? b->hi[k] : b->lo[k]) - o) / d;
            float z = ((d < 0 ? b->lo[k] : b->hi[k]) - o) / d;
            if (a > lo) lo = a;
            if (z < hi) hi = z;
            if (lo > hi) return 0;
        }
    }
    return 1;
}

/* Two-sided picking keeps free flight usable inside hollow shells. The cooked
 * winding gives a consistent outward normal even for a hit from the inside. */
static void ray_face(const world *w, ray *r, unsigned id, unsigned slot)
{
    const draw *d = &w->draws[w->leaves[id].source];
    const byte_t *v[3];
    float a[3], e[3], f[3], q[3], p[3], o[3];
    corners(d, w->order[slot], v);
    xyz(v[0], a); xyz(v[1], e); xyz(v[2], f);
    for (int k = 0; k < 3; ++k) {
        e[k] -= a[k]; f[k] -= a[k]; o[k] = r->origin[k] - a[k];
    }
    cross(r->dir, f, p);
    float det = dot3(e, p);
    if (fabsf(det) < 1e-10f) return;
    float u = dot3(o, p) / det;
    if (u < -1e-6f || u > 1.000001f) return;
    cross(o, e, q);
    float t = dot3(r->dir, q) / det;
    if (t < -1e-6f || t + u > 1.000001f) return;
    float distance = dot3(f, q) / det;
    if (!(distance >= 0.001f && distance <= r->travel)) return;
    r->travel = distance;
    r->leaf_id = id; r->slot = slot; r->found = 1;
    cross(f, e, r->normal); normalize(r->normal);
}
static void trace(const world *w, ray *r, int isolate, unsigned node, int any_hit)
{
    const branch *tree = &w->tree[node];
    if (!ray_box(r, &tree->bounds)) return;
    if (!tree->count) {
        int reverse = r->dir[tree->axis] < 0;
        trace(w, r, isolate, reverse ? tree->right : tree->left, any_hit);
        if (!any_hit || !r->found) trace(w, r, isolate, reverse ? tree->left : tree->right, any_hit);
        return;
    }
    for (unsigned a = tree->first; a < tree->first + tree->count; ++a) {
        const draw *d = &w->draws[w->draw_order[a]];
        if (!ray_box(r, &d->bounds)) continue;
        for (unsigned j = d->leaf; j < d->leaf + d->leaves; ++j) {
            const leaf *l = &w->leaves[j];
            if (!(isolate ? l->selected : l->visible) || !ray_box(r, &l->bounds)) continue;
            for (unsigned k = l->block; k < l->block + l->blocks; ++k) {
                const ray_block *b = &w->blocks[k];
                if (!ray_box(r, &b->bounds)) continue;
                for (unsigned i = b->first; i < b->first + b->count; ++i) {
                    if (shown(w, i, isolate)) ray_face(w, r, j, i);
                    if (any_hit && r->found) return;
                }
            }
        }
    }
}
static int shoot(const world *w, const sh_asset_request *req, ray *r)
{
    const char *distance = arg(req, "distance");
    r->travel = 1e8f;
    if (*distance && (!parse_number(&distance, &r->travel) || r->travel <= 0)) return 0;
    if (!array(req, "origin", r->origin, 3) || !array(req, "dir", r->dir, 3) || !normalize(r->dir)) return 0;
    trace(w, r, yes(req, "isolate"), 0, 0);
    return 1;
}
static int hit(const world *w, const sh_asset_request *req, sh_text_buf *out)
{
    ray r = { 0 };
    if (!shoot(w, req, &r)) return 0;
    if (!r.found) { fmt(out, "{\"hit\":false,\"revision\":%u}", w->revision); return 1; }
    unsigned src = w->leaves[r.leaf_id].source;
    const draw *d = &w->draws[src];
    const byte_t *v[3];
    corners(d, w->order[r.slot], v);
    fmt(out, "{\"hit\":true,\"revision\":%u,\"distance\":%.9g,\"draw\":%u,\"face\":%u,\"chunk\":%u,\"material\":",
        w->revision, r.travel, src, w->order[r.slot], r.leaf_id);
    sh_asset_json_string(out, w->names[material(d, v[0])]);
    float p[3];
    for (int k = 0; k < 3; ++k) p[k] = r.origin[k] + r.travel * r.dir[k];
    sh_text_append_str(out, ",\"point\":"); vec(out, p);
    sh_text_append_str(out, ",\"normal\":"); vec(out, r.normal);
    sh_text_append_str(out, ",\"triangle\":[");
    for (int k = 0; k < 3; ++k) {
        xyz(v[k], p);
        fmt(out, "%s%.9g,%.9g,%.9g", k ? "," : "", p[0], p[1], p[2]);
    }
    sh_text_append_str(out, "]}");
    return 1;
}

/* Reconstruct adjacency on demand. Shared positions bridge split vertices and
 * draw boundaries. The weld exists only in this temporary grouping workspace. */
typedef struct { unsigned slot, src, parent, size; box3 box; } part;
typedef struct { unsigned key[3], member; } weld;
typedef struct { int found, single_face; unsigned parts, vertices; sh_text_buf *hover; } proposal;
static unsigned root(part *a, unsigned i)
{
    while (a[i].parent != i) {
        a[i].parent = a[a[i].parent].parent;
        i = a[i].parent;
    }
    return i;
}
static void join_position(part *a, unsigned i, weld *grid, unsigned mask, const float p[3])
{
    unsigned key[3];
    unsigned h = 2166136261u;
    for (int k = 0; k < 3; ++k) {
        float q = (float)(round((double)p[k] * 10000.0) * 0.0001);
        memcpy(&key[k], &q, 4);
        if (!q) key[k] = 0;
        h ^= key[k]; h *= 16777619u;
    }
    h = (h ^ (h >> 16)) & mask;
    while (grid[h].member) {
        if (!memcmp(grid[h].key, key, sizeof key)) {
            unsigned j = root(a, grid[h].member - 1);
            i = root(a, i);
            if (i == j) return;
            if (a[i].size > a[j].size) { unsigned tmp = i; i = j; j = tmp; }
            a[i].parent = j;
            a[j].size += a[i].size;
            merge(&a[j].box, &a[i].box);
            return;
        }
        h = (h + 1) & mask;
    }
    memcpy(grid[h].key, key, sizeof key);
    grid[h].member = i + 1;
}
static float span(const box3 *b)
{
    float max_span = 0;
    for (int k = 0; k < 3; ++k)
        if (b->hi[k] - b->lo[k] > max_span) max_span = b->hi[k] - b->lo[k];
    return max_span;
}

/* Include subordinate details whose centers belong to this body. Two adjacent
 * bodies of similar extent stay separate even when their bounds intersect. */
static int fits(const part *body, const part *detail)
{
    float scale = span(&body->box);
    if (detail->size * 2 >= body->size || span(&detail->box) > scale * 0.65f) return 0;
    float padding = fminf(4.0f, scale * 0.04f);
    for (int k = 0; k < 3; ++k) {
        float center = (detail->box.lo[k] + detail->box.hi[k]) * 0.5f;
        if (center < body->box.lo[k] - padding || center > body->box.hi[k] + padding) return 0;
    }
    return 1;
}
static int contains_material(const draw *d, unsigned m)
{
    for (unsigned j = 0; j < d->nmat; ++j) if (d->mat[j] == m) return 1;
    return 0;
}
/* Search near the ray first. If the connected body touches an unsearched
 * boundary, expand and retry instead of emitting a clipped component. */
static int group(const world *w, const ray *r, unsigned m, int object, int isolate, byte_t *mask,
                 const sh_asset_request *req, proposal *result, float radius)
{
    unsigned n = 0, reserved = 0, seed = UINT_MAX;
    part *a = NULL;
    box3 search;
    for (int k = 0; k < 3; ++k) {
        float p = r->origin[k] + r->dir[k] * r->travel;
        search.lo[k] = p - radius; search.hi[k] = p + radius;
    }
    for (unsigned j = 0; j < w->ndraw; ++j) {
        const draw *d = w->draws + j;
        if (cancelled(req)) { free(a); return 0; }
        if (!overlap(&d->bounds, &search) || !contains_material(d, m)) continue;
        const leaf *last = w->leaves + d->leaf + d->leaves - 1;
        for (unsigned b = w->leaves[d->leaf].block; b < last->block + last->blocks; ++b) {
            const ray_block *block = w->blocks + b;
            if (!overlap(&block->bounds, &search)) continue;
            for (unsigned i = block->first; i < block->first + block->count; ++i) {
                if (!shown(w, i, isolate)) continue;
                const byte_t *p[3];
                corners(d, w->order[i], p);
                if (material(d, p[0]) != m) continue;
                if (n == (result->hover ? EX_HOVER_MAX : EX_GROUP_MAX)) {
                    free(a);
                    result->single_face = 1;
                    if (mask) set(mask, r->slot);
                    return 1;
                }
                if (n == reserved) {
                    reserved = reserved ? reserved * 2 : 512;
                    part *next = (part *)realloc(a, reserved * sizeof *a);
                    if (!next) { free(a); return 0; }
                    a = next;
                }
                if (i == r->slot) seed = n;
                a[n].slot = i; a[n].src = j;
                a[n].parent = n; a[n].size = 1;
                ++n;
            }
        }
    }
    if (seed == UINT_MAX) { free(a); return 0; }
    unsigned buckets = 16;
    while (buckets < 4 * n) buckets *= 2;
    weld *grid = (weld *)calloc(buckets, sizeof *grid);
    if (!grid) { free(a); return 0; }
    for (unsigned i = 0; i < n; ++i) {
        if (!(i % 2048) && cancelled(req)) { free(grid); free(a); return 0; }
        const byte_t *p[3];
        float tri[3][3];
        corners(&w->draws[a[i].src], w->order[a[i].slot], p);
        empty(&a[i].box);
        for (int k = 0; k < 3; ++k) { xyz(p[k], tri[k]); include_point(&a[i].box, tri[k]); }
        for (int k = 0; k < 3; ++k) join_position(a, i, grid, buckets - 1, tri[k]);
    }
    free(grid);
    seed = root(a, seed);
    unsigned body = seed;
    if (object) {
        for (unsigned i = 0; i < n; ++i)
            if (a[i].parent == i && a[i].size > a[body].size && fits(&a[i], &a[seed])) body = i;
    }
    unsigned count = 0, faces = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (i != a[i].parent || (i != body && !(object && fits(&a[body], &a[i])))) continue;
        ++count;
        faces += a[i].size;
        for (int k = 0; k < 3; ++k) {
            if (a[i].box.lo[k] > search.lo[k] && a[i].box.hi[k] < search.hi[k]) continue;
            free(a);
            if (result->hover) return 1;
            return group(w, r, m, object, isolate, mask, req, result, radius * 4);
        }
    }
    result->parts = count;
    if (result->hover && faces > EX_HOVER_FACES) { free(a); return 1; }
    for (unsigned i = 0; i < n; ++i) {
        unsigned part_id = root(a, i);
        if (part_id != body && !(object && fits(&a[body], &a[part_id]))) continue;
        if (result->hover) {
            unsigned face = w->order[a[i].slot];
            const byte_t *p[3];
            float tri[3][3];
            corners(&w->draws[a[i].src], face, p);
            for (int k = 0; k < 3; ++k) xyz(p[k], tri[k]);
            sh_text_append(req->binary, (const char *)tri, sizeof tri);
            fmt(result->hover, "%s%u,%u", result->vertices ? "," : "", a[i].src, face);
            result->vertices += 3;
        } else set(mask, a[i].slot);
    }
    free(a);
    return 1;
}

/* Hover is read-only and bounded. Returning zero vertices lets the viewer keep
 * the exact hit highlight on a wall instead of building a level-sized overlay. */
static int preview(const world *w, const sh_asset_request *req, sh_text_buf *out)
{
    char mode[24] = "object";
    if (arg(req, "mode")[0] && !sh_asset_arg_string(req, "mode", mode, sizeof mode)) return 0;
    ray r = { 0 };
    if (!req->binary || !shoot(w, req, &r)) return 0;
    fmt(out, "{\"revision\":%u,\"hit\":%s,\"members\":[", w->revision, r.found ? "true" : "false");
    proposal result = { 0 };
    result.hover = out;
    if (r.found && (!strcmp(mode, "object") || !strcmp(mode, "connected"))) {
        const draw *d = &w->draws[w->leaves[r.leaf_id].source];
        const byte_t *v[3];
        corners(d, w->order[r.slot], v);
        if (!group(w, &r, material(d, v[0]), !strcmp(mode, "object"), yes(req, "isolate"), NULL, req, &result, 256))
            return 0;
    }
    fmt(out, "],\"vertices\":%u}", result.vertices);
    return !req->binary->oom;
}

typedef struct {
    box3 area;
    float center[3], half[3], c, s, eye[3];
    int check_visible;
} volume;
static int volume_init(volume *b, const sh_asset_request *req, int box)
{
    if (!array(req, "mins", b->area.lo, 3) || !array(req, "maxs", b->area.hi, 3)) return 0;
    for (int k = 0; k < 3; ++k) {
        if (b->area.lo[k] > b->area.hi[k]) return 0;
        b->center[k] = (b->area.lo[k] + b->area.hi[k]) * 0.5f;
        b->half[k] = (b->area.hi[k] - b->area.lo[k]) * 0.5f;
    }
    const char *yaw = arg(req, "yaw");
    float angle = 0;
    if (*yaw && !parse_number(&yaw, &angle)) return 0;
    b->c = cosf(angle * 0.01745329252f);
    b->s = sinf(angle * 0.01745329252f);
    for (int k = 0; k < 2; ++k) {
        float h = fabsf(b->c) * b->half[k] + fabsf(b->s) * b->half[1 - k];
        b->area.lo[k] = b->center[k] - h;
        b->area.hi[k] = b->center[k] + h;
    }
    b->check_visible = box && !strcmp(arg(req, "through"), "false");
    return !b->check_visible || array(req, "origin", b->eye, 3);
}

/* The centroid decides membership without clipping a triangle at the box.
 * Visible-only selection rejects a nearer hit along that same line of sight. */
static int inside(const world *w, const volume *b, const byte_t *v[3], int isolate)
{
    float p[3];
    for (int k = 0; k < 3; ++k)
        p[k] = (bef(v[0] + 4 * k) + bef(v[1] + 4 * k) + bef(v[2] + 4 * k)) / 3;
    float x = p[0] - b->center[0], y = p[1] - b->center[1];
    if (fabsf(x * b->c + y * b->s) > b->half[0] || fabsf(y * b->c - x * b->s) > b->half[1] ||
        fabsf(p[2] - b->center[2]) > b->half[2]) return 0;
    if (!b->check_visible) return 1;
    ray r = { 0 };
    memcpy(r.origin, b->eye, sizeof r.origin);
    for (int k = 0; k < 3; ++k) r.dir[k] = p[k] - b->eye[k];
    r.travel = sqrtf(dot3(r.dir, r.dir)) - 0.005f;
    if (r.travel <= 0 || !normalize(r.dir)) return 1;
    trace(w, &r, isolate, 0, 1);
    return !r.found;
}
static int candidates(const world *w, const sh_asset_request *req, byte_t *mask, proposal *result)
{
    char mode[24];
    if (!sh_asset_arg_string(req, "mode", mode, sizeof mode)) return 0;
    int isolate = yes(req, "isolate"), box = !strcmp(mode, "box"), surface = !strcmp(mode, "surface");
    int bounded = box || arg(req, "mins")[0] || arg(req, "maxs")[0];
    volume region;
    if (bounded && !volume_init(&region, req, box)) return 0;
    unsigned src = 0, pid = 0, m = 0;
    if (!box) {
        ray r = { 0 };
        if (!shoot(w, req, &r)) return 0;
        if (!r.found) return 1;
        src = w->leaves[r.leaf_id].source;
        const draw *d = &w->draws[src];
        const byte_t *v[3];
        corners(d, w->order[r.slot], v);
        pid = patch(d, v[0]); m = d->mat[pid];
        result->found = 1;
        if (!strcmp(mode, "face")) { set(mask, r.slot); return 1; }
        if (!strcmp(mode, "connected") || !strcmp(mode, "object"))
            return group(w, &r, m, !strcmp(mode, "object"), isolate, mask, req, result, 256);
        if (!surface && strcmp(mode, "material")) return 0;
        result->found = 0;
    }
    for (unsigned j = 0; j < w->ndraw; ++j) {
        const draw *d = &w->draws[j];
        if ((surface && j != src) || (!box && !contains_material(d, m))) continue;
        if (bounded && !overlap(&region.area, &d->bounds)) continue;
        for (unsigned k = d->leaf; k < d->leaf + d->leaves; ++k) {
            const leaf *l = &w->leaves[k];
            if (bounded && !overlap(&region.area, &l->bounds)) continue;
            for (unsigned i = l->first; i < l->first + l->count; ++i) {
                if (!(i % 128) && cancelled(req)) return 0;
                if (!shown(w, i, isolate)) continue;
                const byte_t *v[3];
                corners(d, w->order[i], v);
                if (!box && (material(d, v[0]) != m || (surface && patch(d, v[0]) != pid))) continue;
                if (bounded && !inside(w, &region, v, isolate)) continue;
                set(mask, i);
                result->found = 1;
            }
        }
    }
    return 1;
}

static void remember(world *w, byte_t *mask)
{
    while (w->states > w->step + 1) free(w->past[--w->states]);
    if (w->states == EX_HISTORY) {
        free(w->past[0]);
        memmove(w->past, w->past + 1, (--w->states) * sizeof *w->past);
    }
    w->step = w->states;
    w->past[w->states++] = mask;
}
static int modify(world *w, const sh_asset_request *req, int select_mode, proposal *result)
{
    char cmd[24];
    if (!select_mode && !sh_asset_arg_string(req, "cmd", cmd, sizeof cmd)) return 0;
    const byte_t *old = pins(w);
    if (select_mode || !strcmp(cmd, "clear")) {
        byte_t *mask = (byte_t *)calloc(w->mask_bytes, 1);
        if (!mask) return 0;
        if (select_mode) {
            result->found = 0;
            if (!candidates(w, req, mask, result) || cancelled(req)) { free(mask); return 0; }
            if (!result->found) { free(mask); return 1; }
            if (arg(req, "combine")[0]) {
                if (!sh_asset_arg_string(req, "combine", cmd, sizeof cmd)) { free(mask); return 0; }
                if (strcmp(cmd, "replace")) result->parts = 0;
                if (!strcmp(cmd, "add")) {
                    for (size_t i = 0; i < w->mask_bytes; ++i) mask[i] |= old[i];
                } else if (!strcmp(cmd, "remove")) {
                    for (size_t i = 0; i < w->mask_bytes; ++i) mask[i] = (byte_t)(old[i] & ~mask[i]);
                } else if (strcmp(cmd, "replace")) { free(mask); return 0; }
            }
        }
        if (!memcmp(old, mask, w->mask_bytes)) { free(mask); return 1; }
        remember(w, mask);
    } else if (!strcmp(cmd, "undo")) {
        if (!w->step) return 1;
        --w->step;
    } else if (!strcmp(cmd, "redo")) {
        if (w->step + 1 >= w->states) return 1;
        ++w->step;
    } else if (!strcmp(cmd, "hide") || !strcmp(cmd, "hideOthers")) {
        if (!w->count) return 1;
        int others = !strcmp(cmd, "hideOthers");
        for (size_t i = 0; i < w->mask_bytes; ++i)
            w->hidden[i] |= others ? (byte_t)~old[i] : old[i];
    } else if (!strcmp(cmd, "restore")) memset(w->hidden, 0, w->mask_bytes);
    else return 0;
    ++w->revision;
    return 1;
}

/* Summarize sparse edits by skipping groups of eight untouched slots. A hidden
 * face stays part of a pinned selection until the author subtracts or clears it. */
static int selection(world *w, const sh_asset_request *req, sh_text_buf *out, int select_mode)
{
    byte_t *seen = (byte_t *)calloc(w->nmat, 1);
    if (!seen) return 0;
    proposal result = { 1 };
    if (!modify(w, req, select_mode, &result)) { free(seen); return 0; }
    w->count = w->hidden_count = 0;
    box3 b;
    empty(&b);
    const byte_t *selected = pins(w);
    for (unsigned j = 0; j < w->nleaf; ++j) {
        leaf *l = &w->leaves[j];
        const draw *d = &w->draws[l->source];
        l->pinned = l->selected = 0;
        l->visible = l->count;
        unsigned end = l->first + l->count;
        for (unsigned i = l->first; i < end; ++i) {
            if (!(selected[i >> 3] | w->hidden[i >> 3])) { i |= 7; continue; }
            int hidden = has(w->hidden, i);
            if (hidden) { ++w->hidden_count; --l->visible; }
            if (!has(selected, i)) continue;
            ++w->count; ++l->selected;
            if (!hidden) ++l->pinned;
            const byte_t *v[3];
            corners(d, w->order[i], v);
            seen[material(d, v[0])] = 1;
            for (int k = 0; k < 3; ++k) { float x[3]; xyz(v[k], x); include_point(&b, x); }
        }
    }
    if (!w->count) memset(&b, 0, sizeof b);
    fmt(out, "{\"revision\":%u,\"hit\":%s,\"count\":%u,\"hidden\":%u,\"undo\":%s,\"redo\":%s",
        w->revision, result.found ? "true" : "false", w->count, w->hidden_count, w->step ? "true" : "false",
        w->step + 1 < w->states ? "true" : "false");
    if (result.parts) fmt(out, ",\"parts\":%u", result.parts);
    if (result.single_face)
        sh_text_append_str(out, ",\"notice\":\"This material covers a large area. Selected one face. Use Box to refine it.\"");
    bounds_json(out, &b);
    sh_text_append_str(out, ",\"materials\":[");
    int comma = 0;
    for (unsigned i = 0; i < w->nmat; ++i) if (seen[i]) {
        if (comma++) sh_text_append_str(out, ",");
        sh_asset_json_string(out, w->names[i]);
    }
    free(seen);
    sh_text_append_str(out, "]}");
    return 1;
}


/* Outlying shells skew the center of a level. Prefer an interior floor near
 * the median populated region, then prove headroom and a useful sight line. */
typedef struct { float xyz[3], score; } landing;
static int compare_landings(const void *a, const void *b)
{
    float x = ((const landing *)a)->score, y = ((const landing *)b)->score;
    return x < y ? -1 : x > y;
}
static void median_center(world *w, float center[3])
{
    for (int k = 0; k < 3; ++k) {
        for (unsigned i = 0; i < w->nleaf; ++i) {
            const box3 *b = &w->leaves[i].bounds;
            w->queue[i].id = i;
            w->queue[i].priority = (b->lo[k] + b->hi[k]) * 0.5f;
        }
        qsort(w->queue, w->nleaf, sizeof *w->queue, compare_visible);
        center[k] = w->queue[w->nleaf / 2].priority;
    }
}
static int floor_candidate(const world *w, const leaf *l, const float center[3], landing *spot)
{
    const draw *d = &w->draws[l->source];
    spot->score = FLT_MAX;
    unsigned step = l->count / 24 + 1;
    for (unsigned i = l->first; i < l->first + l->count; i += step) {
        const byte_t *v[3];
        float a[3], e[3], f[3], normal[3], p[3], diff[3];
        corners(d, w->order[i], v);
        xyz(v[0], a); xyz(v[1], e); xyz(v[2], f);
        for (int k = 0; k < 3; ++k) {
            p[k] = (a[k] + e[k] + f[k]) / 3;
            diff[k] = p[k] - center[k];
            e[k] -= a[k]; f[k] -= a[k];
        }
        cross(f, e, normal);
        float area = normal[2];
        if (area < 128 || area > 2000000 || !normalize(normal) || normal[2] < 0.96f) continue;
        const char *name = w->names[material(d, v[0])];
        if (strstr(name, "sky") || strstr(name, "clip") || strstr(name, "occlud")) continue;
        float score = sqrtf(dot3(diff, diff)) - fminf(sqrtf(area), 220);
        if (strstr(name, "floor") || strstr(name, "deck")) score -= 300;
        if (score < spot->score) {
            spot->score = score;
            memcpy(spot->xyz, p, sizeof p);
        }
    }
    return spot->score < FLT_MAX;
}
static int verify_floor(const world *w, const float floor_pos[3], float forward[3], float *score)
{
    /* These distances use game units, matching the viewer's 83-unit eye. */
    static const float axes[8][2] = {
        {1,0}, {0.707107f,0.707107f}, {0,1}, {-0.707107f,0.707107f},
        {-1,0}, {-0.707107f,-0.707107f}, {0,-1}, {0.707107f,-0.707107f}
    };
    ray up = { 0 };
    memcpy(up.origin, floor_pos, sizeof up.origin);
    up.origin[2] += 1; up.dir[2] = 1; up.travel = 1500;
    trace(w, &up, 0, 0, 0);
    if (up.travel < 94) return 0;
    float wall[8];
    for (int i = 0; i < 8; ++i) {
        ray around = { 0 };
        memcpy(around.origin, floor_pos, sizeof around.origin);
        around.origin[2] += 83;
        around.dir[0] = axes[i][0]; around.dir[1] = axes[i][1]; around.travel = 2200;
        trace(w, &around, 0, 0, 0);
        if (around.travel < 30) return 0;
        wall[i] = around.found ? fminf(around.travel, 900) : 0;
        if (!(i & 1)) {
            ray down = { 0 };
            memcpy(down.origin, around.origin, sizeof down.origin);
            for (int k = 0; k < 2; ++k) down.origin[k] += 16 * axes[i][k];
            down.dir[2] = -1; down.travel = 97;
            trace(w, &down, 0, 0, 0);
            if (!down.found || down.travel < 72 || down.normal[2] < 0.7f) return 0;
        }
    }
    float best = 0;
    for (int i = 0; i < 8; ++i) {
        if (wall[i] < 128) continue;
        float open_space = wall[i] + 0.4f * (wall[(i + 1) % 8] + wall[(i + 7) % 8]);
        if (open_space > best) {
            best = open_space;
            forward[0] = axes[i][0]; forward[1] = axes[i][1]; forward[2] = 0;
        }
    }
    *score = best + (up.found ? 700 : 0);
    return best > 0;
}
static void suggest_entry(world *w, const sh_asset_request *req, sh_text_buf *out)
{
    landing *spots = (landing *)malloc(w->nleaf * sizeof *spots);
    if (!spots) return;
    float center[3], best = -FLT_MAX, look[3] = { 0 };
    unsigned count = 0, valid = 0, index = 0;
    median_center(w, center);
    for (unsigned i = 0; i < w->nleaf; ++i)
        if (floor_candidate(w, w->leaves + i, center, &spots[count])) ++count;
    qsort(spots, count, sizeof *spots, compare_landings);
    for (unsigned i = 0; i < count && i < 80 && valid < 6 && !cancelled(req); ++i) {
        float dir[3], score;
        if (!verify_floor(w, spots[i].xyz, dir, &score)) continue;
        ++valid;
        score -= 0.1f * spots[i].score;
        if (score > best) { best = score; index = i; memcpy(look, dir, sizeof look); }
    }
    if (valid) {
        sh_text_append_str(out, ",\"floor\":"); vec(out, spots[index].xyz);
        sh_text_append_str(out, ",\"forward\":"); vec(out, look);
    }
    free(spots);
}

static int matches(const world *w, const sh_asset_request *req)
{
    return w->id && w->id == integer(req, "session") && req->kind == w->kind && sh_path_eq(w->name, req->name);
}
static int open_session(world *w, const sh_asset_request *req, sh_text_buf *out, char *why, size_t cap)
{
    unsigned session = integer(req, "session");
    if (!session || (req->kind & SH_ASSET_KIND_MASK) != SH_ASSET_BMODEL || !req->name || !*req->name) return 0;
    release(w);
    size_t n = 0;
    sh_imgpreview_record rec = { 0 };
    w->name = _strdup(req->name);
    int read = sh_asset_source
        ? sh_asset_record(req->kind, req->name, EX_READ_MAX, &rec, &w->raw, &n)
        : sh_imgpreview_read_snapshot(req->kind, req->name, EX_READ_MAX, &rec, &w->raw, &n, req->cancelled);
    if (!w->name || read != SH_IMGPREVIEW_READ_OK) {
        release(w);
        return sh_asset_fail(why, cap, "The level could not be read from the installed game.");
    }
    if (cancelled(req) || !build(w, n, req)) {
        release(w);
        return sh_asset_fail(why, cap, "This level has incomplete geometry or ambiguous material patches.");
    }
    w->kind = req->kind; w->id = session; w->revision = 1;
    fmt(out, "{\"session\":%u,\"revision\":1,\"source\":\"%llx-%d-%d-%u-%u\",\"triangles\":%u,\"chunks\":%u",
        session, sh_text_hash(w->name, strlen(w->name)), rec.box, rec.patched, rec.usz, rec.csz, w->nfaces, w->nleaf);
    bounds_json(out, &w->bounds);
    suggest_entry(w, req, out);
    if (cancelled(req)) { release(w); return 0; }
    sh_text_append_str(out, "}");
    return 1;
}
static int dispatch(world *w, const sh_asset_request *req, sh_text_buf *out, char *why, size_t cap)
{
    char op[20];
    if (!sh_asset_arg_string(req, "op", op, sizeof op)) return 0;
    if (cancelled(req) && strcmp(op, "close")) return 0;
    if (!strcmp(op, "open")) return open_session(w, req, out, why, cap);
    if (!strcmp(op, "close")) {
        if (matches(w, req)) release(w);
        sh_text_append_str(out, "{}");
        return 1;
    }
    if (!matches(w, req))
        return sh_asset_fail(why, cap, "This level is no longer open. Reopen it to continue.");
    if (!strcmp(op, "hit")) return hit(w, req, out);
    if (!strcmp(op, "preview")) return preview(w, req, out);
    if (!strcmp(op, "view")) return view(w, req, out);
    if (!strcmp(op, "chunk")) return chunk(w, req, out);
    if (!strcmp(op, "select") || !strcmp(op, "edit")) {
        if (arg(req, "revision")[0] && integer(req, "revision") != w->revision)
            return sh_asset_fail(why, cap, "The selection changed. Try the action again.");
        return selection(w, req, out, !strcmp(op, "select"));
    }
    return 0;
}

int sh_explorer_scene(const sh_asset_request *req, sh_text_buf *out, char *why, size_t cap)
{
    if (cap) why[0] = 0;
    int ok = 0;
    AcquireSRWLockExclusive(&lock);
    __try {
        ok = dispatch(&scene, req, out, why, cap);
    } __finally {
        ReleaseSRWLockExclusive(&lock);
    }
    if (!ok && cancelled(req)) return sh_asset_fail(why, cap, "Level request cancelled.");
    if (!ok && (!cap || !why[0])) return sh_asset_fail(why, cap, "The level request is incomplete. Try again.");
    return ok && !out->oom;
}

static int visit_faces(const sh_asset_request *req, sh_explorer_face_fn fn, void *ctx, char *why, size_t cap)
{
    const world *w = &scene;
    int ok = 1;
    if (!fn || !matches(w, req) || integer(req, "revision") != w->revision || !w->count) {
        ok = sh_asset_fail(why, cap, "The selection changed. Select the prop again.");
    } else {
        for (unsigned j = 0; j < w->nleaf && ok; ++j) {
            if (cancelled(req)) { ok = sh_asset_fail(why, cap, "Output cancelled."); break; }
            const leaf *l = w->leaves + j;
            if (!l->selected) continue;
            const draw *d = w->draws + l->source;
            for (unsigned i = l->first; i < l->first + l->count; ++i) if (has(pins(w), i)) {
                const byte_t *v[3];
                corners(d, w->order[i], v);
                if (!fn(ctx, w->names[material(d, v[0])], v[0], v[1], v[2], d->uv)) { ok = 0; break; }
            }
        }
    }
    return ok;
}

int sh_explorer_faces(const sh_asset_request *req, sh_explorer_face_fn fn, void *ctx,
                      char *why, size_t cap)
{
    int ok = 0;
    AcquireSRWLockShared(&lock);
    __try {
        ok = visit_faces(req, fn, ctx, why, cap);
    } __finally {
        ReleaseSRWLockShared(&lock);
    }
    return ok;
}
