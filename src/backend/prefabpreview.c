/* prefabpreview.c -- see prefabpreview.h. Pure file/codec work on one bounded worker thread. */
#include <windows.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "prefabpreview.h"
#include "imgpreview.h"
#include "backend_log.h"

#define PP_MAX_SOURCE_BYTES (64u * 1024u * 1024u)
#define PP_MAX_VERTICES     250000u
#define PP_MAX_INDICES      750000u
#define PP_MAX_SURFACES     512u
#define PP_NAME_CAP         512u
#define PP_REQUEST_CAP      128u
#define PP_RESULT_CAP       32u
/* Per-model triangle bound for the preview; larger meshes are clustered to fit (see
 * pp_limit_triangles). About 2.5 MB of blob at the bound. */
#define PP_PREVIEW_TRIANGLES 65536u

typedef struct pp_vertex {
    float x, y, z;
    unsigned char normal[4];
} pp_vertex;

typedef struct pp_mesh {
    pp_vertex *vertices;
    uint32_t *indices;
    uint32_t vertex_count, vertex_capacity;
    uint32_t index_count, index_capacity;
    float bounds[6];
    int have_bounds;
} pp_mesh;

typedef struct pp_reader {
    const unsigned char *data;
    size_t len, pos;
} pp_reader;

typedef struct pp_request {
    unsigned long generation;
    char name[PP_NAME_CAP];
} pp_request;

typedef struct pp_result {
    unsigned char *blob;
    int bytes;
} pp_result;

static CRITICAL_SECTION g_pp_lock;
static HANDLE g_pp_event;
static HANDLE g_pp_thread;
static int g_pp_installed;
static unsigned long g_pp_generation;
static pp_request g_pp_requests[PP_REQUEST_CAP];
static unsigned g_pp_request_head, g_pp_request_count;
static pp_result g_pp_results[PP_RESULT_CAP];
static unsigned g_pp_result_head, g_pp_result_count;

typedef char pp_vertex_size_must_be_16[(sizeof(pp_vertex) == SH_PREFAB_MESH_VERTEX_STRIDE) ? 1 : -1];
typedef char pp_header_size_must_be_56[(sizeof(sh_prefab_mesh_blob_header) == 56) ? 1 : -1];

static uint16_t pp_be16(const unsigned char *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t pp_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t pp_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float pp_bef(const unsigned char *p)
{
    uint32_t bits = pp_be32(p);
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

static int pp_take(pp_reader *r, size_t bytes, const unsigned char **out)
{
    if (!r || bytes > r->len - r->pos) return 0;
    if (out) *out = r->data + r->pos;
    r->pos += bytes;
    return 1;
}

static int pp_u8(pp_reader *r, unsigned *out)
{
    const unsigned char *p;
    if (!pp_take(r, 1, &p)) return 0;
    *out = p[0];
    return 1;
}

static int pp_u16be(pp_reader *r, unsigned *out)
{
    const unsigned char *p;
    if (!pp_take(r, 2, &p)) return 0;
    *out = pp_be16(p);
    return 1;
}

static int pp_u32be(pp_reader *r, uint32_t *out)
{
    const unsigned char *p;
    if (!pp_take(r, 4, &p)) return 0;
    *out = pp_be32(p);
    return 1;
}

static int pp_idstr(pp_reader *r, const unsigned char **out, uint32_t *out_len)
{
    const unsigned char *p;
    if (!pp_take(r, 4, &p)) return 0;
    uint32_t n = pp_le32(p);
    if (n > 1024u * 1024u || !pp_take(r, n, out)) return 0;
    if (out_len) *out_len = n;
    return 1;
}

static void pp_mesh_free(pp_mesh *m)
{
    if (!m) return;
    free(m->vertices);
    free(m->indices);
    memset(m, 0, sizeof *m);
}

static int pp_reserve(pp_mesh *m, uint32_t add_vertices, uint32_t add_indices)
{
    if (!m || add_vertices > PP_MAX_VERTICES - m->vertex_count ||
        add_indices > PP_MAX_INDICES - m->index_count) return 0;
    uint32_t want_v = m->vertex_count + add_vertices;
    uint32_t want_i = m->index_count + add_indices;
    if (want_v > m->vertex_capacity) {
        uint32_t cap = m->vertex_capacity ? m->vertex_capacity : 256u;
        while (cap < want_v && cap < PP_MAX_VERTICES / 2u) cap *= 2u;
        if (cap < want_v) cap = want_v;
        pp_vertex *larger = (pp_vertex *)realloc(m->vertices, (size_t)cap * sizeof *larger);
        if (!larger) return 0;
        m->vertices = larger;
        m->vertex_capacity = cap;
    }
    if (want_i > m->index_capacity) {
        uint32_t cap = m->index_capacity ? m->index_capacity : 768u;
        while (cap < want_i && cap < PP_MAX_INDICES / 2u) cap *= 2u;
        if (cap < want_i) cap = want_i;
        uint32_t *larger = (uint32_t *)realloc(m->indices, (size_t)cap * sizeof *larger);
        if (!larger) return 0;
        m->indices = larger;
        m->index_capacity = cap;
    }
    return 1;
}

static int pp_add_vertex(pp_mesh *m, const unsigned char *disk_vertex)
{
    float x = pp_bef(disk_vertex), y = pp_bef(disk_vertex + 4), z = pp_bef(disk_vertex + 8);
    if (!_finite(x) || !_finite(y) || !_finite(z)) return 0;
    pp_vertex *v = &m->vertices[m->vertex_count++];
    v->x = x; v->y = y; v->z = z;
    memcpy(v->normal, disk_vertex + 0x14, 4);
    if (!m->have_bounds) {
        m->bounds[0] = m->bounds[3] = x;
        m->bounds[1] = m->bounds[4] = y;
        m->bounds[2] = m->bounds[5] = z;
        m->have_bounds = 1;
    } else {
        if (x < m->bounds[0]) m->bounds[0] = x;
        if (y < m->bounds[1]) m->bounds[1] = y;
        if (z < m->bounds[2]) m->bounds[2] = z;
        if (x > m->bounds[3]) m->bounds[3] = x;
        if (y > m->bounds[4]) m->bounds[4] = y;
        if (z > m->bounds[5]) m->bounds[5] = z;
    }
    return 1;
}

/* One cooked bmodel surface, read in place: a material string, 4 bytes, a 12-byte block whose last word counts
 * the patch strings after it, a 52-byte block that opens with the vertex and index counts, the 48-byte vertices,
 * the 16-bit indices and a 32-byte metadata block. */
typedef struct pp_bm_surface {
    const unsigned char *vertices, *indices;
    uint32_t vertex_count, index_count;
} pp_bm_surface;

static int pp_bmodel_open(const unsigned char *data, size_t len, pp_reader *r, uint32_t *surfaces)
{
    if (!data || len < 12 || memcmp(data, "\x1b\x4c\x4d\x42", 4) != 0) return 0;
    r->data = data; r->len = len; r->pos = 8;
    return pp_u32be(r, surfaces) && *surfaces > 0 && *surfaces <= PP_MAX_SURFACES;
}

static int pp_bmodel_surface(pp_reader *r, pp_bm_surface *s)
{
    const unsigned char *p;
    uint32_t patches, nv, ni;
    if (!pp_idstr(r, NULL, NULL) || !pp_take(r, 4, NULL) || !pp_take(r, 12, &p)) return 0;
    patches = pp_be32(p + 8);
    if (patches > 10000u) return 0;
    for (uint32_t i = 0; i < patches; ++i) if (!pp_idstr(r, NULL, NULL)) return 0;
    if (!pp_take(r, 52, &p)) return 0;
    nv = pp_be32(p); ni = pp_be32(p + 4);
    if (!nv || !ni || ni % 3u != 0 || nv > 65536u || ni > PP_MAX_INDICES ||
        !pp_take(r, (size_t)nv * 48u, &s->vertices) || !pp_take(r, (size_t)ni * 2u, &s->indices) ||
        !pp_take(r, 32, NULL)) return 0;
    for (uint32_t i = 0; i < ni; ++i) if (pp_be16(s->indices + (size_t)i * 2u) >= nv) return 0;
    s->vertex_count = nv; s->index_count = ni;
    return 1;
}

/* min_trailer: the bytes a whole model must leave after its last surface (an entity model's renderer trailer;
 * a palette module model ends four bytes after it). */
static int pp_decode_bmodel_ex(const unsigned char *data, size_t len, pp_mesh *mesh, size_t min_trailer)
{
    pp_reader r;
    uint32_t surfaces = 0;
    if (!pp_bmodel_open(data, len, &r, &surfaces)) return 0;
    for (uint32_t s = 0; s < surfaces; ++s) {
        pp_bm_surface surf;
        if (!pp_bmodel_surface(&r, &surf) || !pp_reserve(mesh, surf.vertex_count, surf.index_count)) return 0;
        uint32_t base = mesh->vertex_count;
        for (uint32_t i = 0; i < surf.vertex_count; ++i)
            if (!pp_add_vertex(mesh, surf.vertices + (size_t)i * 48u)) return 0;
        for (uint32_t i = 0; i < surf.index_count; ++i)
            mesh->indices[mesh->index_count++] = base + pp_be16(surf.indices + (size_t)i * 2u);
    }
    /* The remaining model-level trailer is variable (bounds, joints, and other renderer metadata)
     * and is deliberately not needed for this neutral static preview. */
    return mesh->vertex_count > 0 && mesh->index_count > 0 && len - r.pos >= min_trailer;
}

static int pp_decode_bmodel(const unsigned char *data, size_t len, pp_mesh *mesh)
{
    return pp_decode_bmodel_ex(data, len, mesh, 24u);
}

/* Surface names an md6Def lists in its damage and highlight mesh kits. The engine shows those
 * surfaces only on demand (wounds, gore, melee highlights), so drawing them in the bind pose would
 * stack overlays on the body. */
#define PP_HIDDEN_CAP  64u
#define PP_HIDDEN_NAME 96u
typedef struct pp_names {
    unsigned count;
    char name[PP_HIDDEN_CAP][PP_HIDDEN_NAME];
} pp_names;

static int pp_names_has(const pp_names *names, const unsigned char *s, uint32_t n)
{
    if (!names || !s) return 0;
    for (unsigned i = 0; i < names->count; ++i)
        if (strlen(names->name[i]) == n && _strnicmp(names->name[i], (const char *)s, n) == 0) return 1;
    return 0;
}

static int pp_decode_md6_ex(const unsigned char *data, size_t len, pp_mesh *mesh,
                            const pp_names *hidden)
{
    static const unsigned char magic[4] = { 0x2b, 0x02, 0x4d, 0x4d };
    if (!data || len < 16 || memcmp(data, magic, 4) != 0) return 0;
    pp_reader r = { data, len, 4 };
    const unsigned char *p;
    uint32_t n = 0, nv = 0, nt = 0;
    unsigned small_value = 0;
    if (!pp_take(&r, 8, NULL) || !pp_idstr(&r, &p, NULL) || !pp_take(&r, 24, NULL) ||
        !pp_u8(&r, &small_value) || !pp_idstr(&r, &p, NULL) || !pp_u16be(&r, &small_value) ||
        !pp_take(&r, small_value, NULL) || !pp_take(&r, 24, NULL) || !pp_u32be(&r, &n) ||
        n > 256u) return 0;
    for (uint32_t i = 0; i < n; ++i) if (!pp_idstr(&r, &p, NULL)) return 0;
    if (!pp_take(&r, 36, NULL) || !pp_u32be(&r, &n) || n == 0 || n > PP_MAX_SURFACES) return 0;

    /* Surface: name, material, u8, u32 texture sets, vertices, triangles, 24-byte bounds, 48-byte vertices (big-endian
     * XYZ at +0, packed normal at +0x14), u16 indices, 12 bytes, a morph flag with its table, and blend weights;
     * the vertices are the bind pose in model units, with no skeleton applied. */
    for (uint32_t s = 0; s < n; ++s) {
        uint32_t texsets = 0, surface_len = 0;
        const unsigned char *surface = NULL;
        if (!pp_idstr(&r, &surface, &surface_len) || !pp_idstr(&r, &p, NULL) || !pp_u8(&r, &small_value) ||
            !pp_u32be(&r, &texsets) || !pp_u32be(&r, &nv) || !pp_u32be(&r, &nt) ||
            nt > UINT32_MAX / 3u || !pp_take(&r, 24, NULL)) return 0;
        if (pp_names_has(hidden, surface, surface_len)) {
            if (nv > SIZE_MAX / 48u || !pp_take(&r, (size_t)nv * 48u, NULL) ||
                !pp_take(&r, (size_t)nt * 6u, NULL)) return 0;
        } else {
            if (!pp_reserve(mesh, nv, nt * 3u)) return 0;
            uint32_t base = mesh->vertex_count;
            for (uint32_t i = 0; i < nv; ++i) {
                if (!pp_take(&r, 48, &p) || !pp_add_vertex(mesh, p)) return 0;
            }
            for (uint32_t i = 0; i < nt * 3u; ++i) {
                unsigned local = 0;
                if (!pp_u16be(&r, &local) || local >= nv) return 0;
                mesh->indices[mesh->index_count++] = base + local;
            }
        }
        if (!pp_take(&r, 12, NULL) || !pp_u8(&r, &small_value)) return 0;
        unsigned has_morph = small_value;
        if (has_morph) {
            unsigned wide = 0;
            if (!pp_u8(&r, &wide) || nv > SIZE_MAX / (wide ? 8u : 4u) ||
                !pp_take(&r, (size_t)nv * (wide ? 8u : 4u), NULL)) return 0;
        }
        uint32_t blends = 0;
        if (!pp_u32be(&r, &blends)) return 0;
        if (blends && !has_morph) {
            if (blends > 256u || nv > SIZE_MAX / 8u / blends ||
                !pp_take(&r, (size_t)blends * nv * 8u, NULL)) return 0;
        }
    }

    if (!pp_u32be(&r, &n) || n > PP_MAX_SURFACES) return 0;
    for (uint32_t i = 0; i < n; ++i)
        if (!pp_idstr(&r, &p, NULL) || !pp_take(&r, 12, NULL)) return 0;
    if (!pp_take(&r, 4, &p) || memcmp(p, magic, 4) != 0 || r.pos != r.len) return 0;
    return mesh->vertex_count > 0 && mesh->index_count > 0;
}

static int pp_ascii_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int pp_find_decl_mesh(const unsigned char *data, size_t len, char *out, size_t cap)
{
    if (!data || !out || cap < 2) return 0;
    out[0] = '\0';
    for (size_t i = 0; i + 4u <= len; ++i) {
        if (_strnicmp((const char *)data + i, "mesh", 4) != 0) continue;
        unsigned char before = i ? data[i - 1] : ' ';
        unsigned char after = (i + 4u < len) ? data[i + 4u] : ' ';
        if ((before >= 'A' && before <= 'Z') || (before >= 'a' && before <= 'z') || before == '_' ||
            (after >= 'A' && after <= 'Z') || (after >= 'a' && after <= 'z') || after == '_') continue;
        size_t p = i + 4u;
        while (p < len && pp_ascii_space(data[p])) ++p;
        if (p < len && data[p] == '=') { ++p; while (p < len && pp_ascii_space(data[p])) ++p; }
        int quoted = (p < len && data[p] == '"');
        if (quoted) ++p;
        size_t start = p;
        while (p < len && ((quoted && data[p] != '"') ||
               (!quoted && !pp_ascii_space(data[p]) && data[p] != ';' && data[p] != '}'))) ++p;
        size_t n = p - start;
        if (n > 0 && n < cap && n >= 8u) {
            memcpy(out, data + start, n); out[n] = '\0';
            if (n >= 8u && _stricmp(out + n - 8u, ".md6mesh") == 0) return 1;
            out[0] = '\0';
        }
    }
    return 0;
}

static int pp_decl_word(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static int pp_decl_token_at(const unsigned char *data, size_t len, size_t at, const char *token)
{
    size_t n = strlen(token);
    if (!data || at + n > len || _strnicmp((const char *)data + at, token, n) != 0) return 0;
    if (at && pp_decl_word(data[at - 1])) return 0;
    if (at + n < len && pp_decl_word(data[at + n])) return 0;
    return 1;
}

static int pp_decl_string_in_range(const unsigned char *data, size_t start, size_t end,
                                   const char *field, char *out, size_t cap)
{
    size_t field_len = strlen(field);
    if (!out || cap < 2 || start > end) return 0;
    out[0] = '\0';
    for (size_t i = start; i < end; ++i) {
        if (!pp_decl_token_at(data, end, i, field)) continue;
        size_t p = i + field_len;
        while (p < end && pp_ascii_space(data[p])) ++p;
        if (p < end && data[p] == '=') { ++p; while (p < end && pp_ascii_space(data[p])) ++p; }
        int quoted = p < end && data[p] == '"';
        if (quoted) ++p;
        size_t value = p;
        while (p < end && ((quoted && data[p] != '"') ||
               (!quoted && !pp_ascii_space(data[p]) && data[p] != ';' && data[p] != '}'))) ++p;
        size_t n = p - value;
        if (n > 0 && n < cap) { memcpy(out, data + value, n); out[n] = '\0'; return 1; }
    }
    return 0;
}

static int pp_decl_block_string(const unsigned char *data, size_t len, const char *block,
                                const char *field, char *out, size_t cap)
{
    size_t block_start = 0, block_end = 0;
    size_t block_len = strlen(block);
    for (size_t i = 0; i < len; ++i) {
        if (!pp_decl_token_at(data, len, i, block)) continue;
        size_t p = i + block_len;
        while (p < len && (pp_ascii_space(data[p]) || data[p] == '=')) ++p;
        if (p >= len || data[p] != '{') continue;
        block_start = ++p;
        int depth = 1, quote = 0, escape = 0;
        for (; p < len; ++p) {
            unsigned char c = data[p];
            if (quote) {
                if (escape) escape = 0;
                else if (c == '\\') escape = 1;
                else if (c == '"') quote = 0;
            } else if (c == '"') quote = 1;
            else if (c == '{') depth++;
            else if (c == '}' && --depth == 0) { block_end = p; break; }
        }
        if (block_end > block_start)
            return pp_decl_string_in_range(data, block_start, block_end, field, out, cap);
    }
    return 0;
}

static int pp_decl_block_range(const unsigned char *data, size_t start, size_t end,
                               const char *block, size_t *out_start, size_t *out_end)
{
    size_t block_len = strlen(block);
    if (!data || !out_start || !out_end || start > end) return 0;
    for (size_t i = start; i < end; ++i) {
        if (!pp_decl_token_at(data, end, i, block)) continue;
        size_t p = i + block_len;
        while (p < end && (pp_ascii_space(data[p]) || data[p] == '=')) ++p;
        if (p >= end || data[p] != '{') continue;
        size_t body = ++p;
        int depth = 1, quote = 0, escape = 0;
        for (; p < end; ++p) {
            unsigned char c = data[p];
            if (quote) {
                if (escape) escape = 0;
                else if (c == '\\') escape = 1;
                else if (c == '"') quote = 0;
            } else if (c == '"') quote = 1;
            else if (c == '{') depth++;
            else if (c == '}' && --depth == 0) {
                *out_start = body; *out_end = p; return 1;
            }
        }
    }
    return 0;
}

static int pp_decl_float_in_range(const unsigned char *data, size_t start, size_t end,
                                  const char *field, float *out)
{
    size_t field_len = strlen(field);
    for (size_t i = start; i < end; ++i) {
        if (!pp_decl_token_at(data, end, i, field)) continue;
        size_t p = i + field_len;
        while (p < end && pp_ascii_space(data[p])) ++p;
        if (p < end && data[p] == '=') { ++p; while (p < end && pp_ascii_space(data[p])) ++p; }
        size_t value = p;
        while (p < end && !pp_ascii_space(data[p]) && data[p] != ';' && data[p] != '}') ++p;
        size_t n = p - value;
        if (!n || n >= 64u) continue;
        char number[64], *tail = NULL;
        memcpy(number, data + value, n); number[n] = '\0';
        double parsed = strtod(number, &tail);
        if (tail && tail != number && *tail == '\0' && _finite(parsed) &&
            parsed >= -FLT_MAX && parsed <= FLT_MAX) {
            *out = (float)parsed; return 1;
        }
    }
    return 0;
}

static void pp_decl_render_scale(const unsigned char *data, size_t len,
                                 float scale[3], unsigned *have)
{
    size_t render_start = 0, render_end = 0, scale_start = 0, scale_end = 0;
    if (!pp_decl_block_range(data, 0, len, "renderModelInfo", &render_start, &render_end) ||
        !pp_decl_block_range(data, render_start, render_end, "scale", &scale_start, &scale_end)) return;
    static const char *fields[3] = { "x", "y", "z" };
    for (unsigned i = 0; i < 3; ++i) {
        float value = 0.0f;
        if (!(*have & (1u << i)) &&
            pp_decl_float_in_range(data, scale_start, scale_end, fields[i], &value)) {
            scale[i] = value; *have |= 1u << i;
        }
    }
}

static int pp_read_entity_decl(const char *name, unsigned char **out, size_t *out_len)
{
    if (sh_imgpreview_read_payload(SH_ASSET_SNAPDEF, name, PP_MAX_SOURCE_BYTES, out, out_len)) return 1;
    return sh_imgpreview_read_payload(SH_ASSET_ENTITYDEF, name, PP_MAX_SOURCE_BYTES, out, out_len);
}

int sh_prefabpreview_resolve_defaults(const char *inherit_name, char *out_model,
                                      size_t out_capacity, float out_scale[3])
{
    char current[PP_NAME_CAP], next[PP_NAME_CAP];
    if (!out_model || out_capacity < 2 || !out_scale) return 0;
    out_model[0] = '\0';
    out_scale[0] = out_scale[1] = out_scale[2] = 1.0f;
    if (!inherit_name || !inherit_name[0] || strlen(inherit_name) >= sizeof current) return 0;
    strcpy_s(current, sizeof current, inherit_name);
    int flags = 0;
    unsigned scale_have = 0;

    /* Derived fields win: collect the first model and first occurrence of each sparse scale component
     * while walking toward the base. A spawner switches to its represented entityStatic before any
     * generic spawner render defaults can masquerade as the physical pickup. */
    for (int depth = 0; depth < 20; ++depth) {
        unsigned char *decl = NULL; size_t len = 0;
        if (!pp_read_entity_decl(current, &decl, &len)) break;
        next[0] = '\0';
        if (pp_decl_block_string(decl, len, "spawnerEntityPair", "entityStatic",
                                 next, sizeof next)) {
            /* Discard any generic spawner defaults gathered before reaching the semantic payload. */
            flags = 0; scale_have = 0; out_model[0] = '\0';
            out_scale[0] = out_scale[1] = out_scale[2] = 1.0f;
            free(decl);
            if (!next[0] || _stricmp(next, current) == 0) break;
            strcpy_s(current, sizeof current, next);
            continue;
        }

        if (!(flags & SH_PREFAB_DEFAULT_MODEL) &&
            pp_decl_block_string(decl, len, "renderModelInfo", "model",
                                 out_model, out_capacity)) flags |= SH_PREFAB_DEFAULT_MODEL;
        pp_decl_render_scale(decl, len, out_scale, &scale_have);
        int inherited = pp_decl_string_in_range(decl, 0, len, "inherit", next, sizeof next);
        free(decl);
        if (!inherited || !next[0] || _stricmp(next, current) == 0) break;
        strcpy_s(current, sizeof current, next);
    }
    if (scale_have) flags |= SH_PREFAB_DEFAULT_SCALE;
    return flags;
}

int sh_prefabpreview_resolve_model(const char *inherit_name, char *out_model, size_t out_capacity)
{
    float scale[3];
    return (sh_prefabpreview_resolve_defaults(inherit_name, out_model, out_capacity, scale) &
            SH_PREFAB_DEFAULT_MODEL) != 0;
}

int sh_prefabpreview_is_mesh_name(const char *name)
{
    size_t n = name ? strlen(name) : 0;
    return (n > 4 && _stricmp(name + n - 4, ".lwo") == 0) ||
           (n > 4 && _stricmp(name + n - 4, ".md6") == 0) ||
           (n > 7 && _stricmp(name + n - 7, ".bmodel") == 0);
}

/* The first occurrence of `field` at brace depth 0 of [start, end), skipping quoted text, so a
 * renderInfo's own renderModelName wins over its attachments' nested ones. */
static int pp_decl_top_string(const unsigned char *data, size_t start, size_t end,
                              const char *field, char *out, size_t cap)
{
    int depth = 0, quote = 0, escape = 0;
    for (size_t i = start; i < end; ++i) {
        unsigned char c = data[i];
        if (quote) {
            if (escape) escape = 0;
            else if (c == '\\') escape = 1;
            else if (c == '"') quote = 0;
            continue;
        }
        if (c == '"') { quote = 1; continue; }
        if (c == '{') { depth++; continue; }
        if (c == '}') { depth--; continue; }
        if (depth == 0 && pp_decl_token_at(data, end, i, field))
            return pp_decl_string_in_range(data, i, end, field, out, cap);
    }
    return 0;
}

int sh_prefabpreview_editor_model(const char *sedef_name, char *out_model, size_t out_capacity,
                                  float out_size[3])
{
    char current[PP_NAME_CAP], next[PP_NAME_CAP];
    int flags = 0;
    if (!out_model || out_capacity < 2 || !out_size) return 0;
    out_model[0] = '\0';
    out_size[0] = out_size[1] = out_size[2] = 0.0f;
    if (!sedef_name || !sedef_name[0] || strlen(sedef_name) >= sizeof current) return 0;
    strcpy_s(current, sizeof current, sedef_name);
    for (int depth = 0; depth < 20; ++depth) {
        unsigned char *decl = NULL; size_t len = 0, rs = 0, re = 0, ss = 0, se = 0;
        if (!sh_imgpreview_read_payload(SH_ASSET_SNAPDEF, current, PP_MAX_SOURCE_BYTES, &decl, &len)) break;
        if (pp_decl_block_range(decl, 0, len, "renderInfo", &rs, &re)) {
            if (!(flags & SH_PREFAB_DEFAULT_MODEL) &&
                pp_decl_top_string(decl, rs, re, "renderModelName", out_model, out_capacity) &&
                out_model[0])
                flags |= SH_PREFAB_DEFAULT_MODEL;
            if (!(flags & SH_PREFAB_DEFAULT_SIZE) &&
                pp_decl_block_range(decl, rs, re, "size", &ss, &se)) {
                float v[3];
                if (pp_decl_float_in_range(decl, ss, se, "x", &v[0]) &&
                    pp_decl_float_in_range(decl, ss, se, "y", &v[1]) &&
                    pp_decl_float_in_range(decl, ss, se, "z", &v[2])) {
                    memcpy(out_size, v, sizeof v);
                    flags |= SH_PREFAB_DEFAULT_SIZE;
                }
            }
        }
        next[0] = '\0';
        int inherited = pp_decl_string_in_range(decl, 0, len, "inherit", next, sizeof next);
        free(decl);
        if ((flags & SH_PREFAB_DEFAULT_MODEL) && (flags & SH_PREFAB_DEFAULT_SIZE)) break;
        if (!inherited || !next[0] || _stricmp(next, current) == 0) break;
        strcpy_s(current, sizeof current, next);
    }
    if (!(flags & SH_PREFAB_DEFAULT_MODEL)) out_model[0] = '\0';
    return flags;
}

static int pp_read_logical_model(const char *name, unsigned char **out, size_t *out_len)
{
    int kinds[3] = { SH_ASSET_MODEL, SH_ASSET_BMODEL, SH_ASSET_MODULE };
    for (int i = 0; i < 3; ++i)
        if (sh_imgpreview_read_payload(kinds[i], name, PP_MAX_SOURCE_BYTES, out, out_len)) return 1;
    return sh_imgpreview_read_payload(SH_IMGPREVIEW_BASEMODEL_KIND, name,
                                      PP_MAX_SOURCE_BYTES, out, out_len);
}

static int pp_decode_payload(const unsigned char *data, size_t len, pp_mesh *mesh,
                             const pp_names *hidden)
{
    pp_mesh trial;
    memset(&trial, 0, sizeof trial);
    if (pp_decode_bmodel(data, len, &trial)) {
        pp_mesh_free(mesh); *mesh = trial; return 1;
    }
    pp_mesh_free(&trial);
    if (pp_decode_md6_ex(data, len, &trial, hidden)) {
        pp_mesh_free(mesh); *mesh = trial; return 1;
    }
    pp_mesh_free(&trial);
    return 0;
}

/* Collect the quoted surface names of the md6Def's Gore and Melee_Highlight mesh kits:
 * `meshKits { Gore 13 { "wound_body_B" = "wounds_body_B" ... } }`. Both sides of each pair are
 * kept; the right-hand name is the surface. */
static void pp_md6_hidden_kits(const unsigned char *data, size_t len, pp_names *names)
{
    static const char *kits[2] = { "Gore", "Melee_Highlight" };
    size_t ks = 0, ke = 0;
    names->count = 0;
    if (!data || !pp_decl_block_range(data, 0, len, "meshKits", &ks, &ke)) return;
    for (unsigned k = 0; k < 2; ++k) {
        size_t kit_len = strlen(kits[k]);
        for (size_t i = ks; i < ke; ++i) {
            if (!pp_decl_token_at(data, ke, i, kits[k])) continue;
            size_t p = i + kit_len;
            while (p < ke && pp_ascii_space(data[p])) ++p;
            while (p < ke && data[p] >= '0' && data[p] <= '9') ++p;
            while (p < ke && pp_ascii_space(data[p])) ++p;
            if (p >= ke || data[p] != '{') continue;
            for (++p; p < ke && data[p] != '}'; ++p) {
                if (data[p] != '"') continue;
                size_t q = ++p;
                while (p < ke && data[p] != '"') ++p;
                if (p > q && p - q < PP_HIDDEN_NAME && names->count < PP_HIDDEN_CAP) {
                    memcpy(names->name[names->count], data + q, p - q);
                    names->name[names->count][p - q] = '\0';
                    names->count++;
                }
            }
            break;
        }
    }
}

static float pp_unpack_normal(unsigned char b) { return (float)b / 255.0f * 2.0f - 1.0f; }

static unsigned char pp_pack_normal(float v)
{
    float q = (v * 0.5f + 0.5f) * 255.0f + 0.5f;
    if (!(q > 0.0f)) return 0;
    if (q > 255.0f) return 255;
    return (unsigned char)q;
}

/* One vertex-clustering pass on a `grid`-cell lattice over the mesh bounds: vertices in a cell
 * merge to their mean position and normal; collapsed and repeated triangles are dropped (the
 * preview draws both faces, so winding does not matter). */
static int pp_cluster_pass(const pp_mesh *src, unsigned grid, pp_mesh *out)
{
    float span = 0.0f, cell;
    size_t cap = 1;
    uint64_t *keys = NULL, *tri_keys = NULL;
    uint32_t *slot_index = NULL, *remap = NULL, *counts = NULL;
    float *acc = NULL;
    uint32_t merged = 0;
    int ok = 0;
    memset(out, 0, sizeof *out);
    for (unsigned a = 0; a < 3; ++a)
        if (src->bounds[a + 3] - src->bounds[a] > span) span = src->bounds[a + 3] - src->bounds[a];
    cell = span > 0.0f ? span / (float)grid : 1.0f;
    while (cap < (size_t)src->vertex_count * 2u) cap <<= 1;
    keys = (uint64_t *)calloc(cap, sizeof *keys);
    slot_index = (uint32_t *)malloc(cap * sizeof *slot_index);
    remap = (uint32_t *)malloc(((size_t)src->vertex_count + 1u) * sizeof *remap);
    acc = (float *)calloc(((size_t)src->vertex_count + 1u) * 6u, sizeof *acc);
    counts = (uint32_t *)calloc((size_t)src->vertex_count + 1u, sizeof *counts);
    if (!keys || !slot_index || !remap || !acc || !counts) goto done;
    for (uint32_t i = 0; i < src->vertex_count; ++i) {
        const pp_vertex *v = &src->vertices[i];
        float c[3] = { v->x, v->y, v->z };
        uint64_t key = 1;
        for (unsigned a = 0; a < 3; ++a) {
            float f = (c[a] - src->bounds[a]) / cell;
            uint64_t q = f > 0.0f ? (uint64_t)f : 0u;
            if (q > grid) q = grid;
            key |= q << (1u + 21u * a);
        }
        size_t h = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 20) & (cap - 1u);
        while (keys[h] && keys[h] != key) h = (h + 1u) & (cap - 1u);
        if (!keys[h]) { keys[h] = key; slot_index[h] = merged++; }
        uint32_t m = slot_index[h];
        remap[i] = m;
        counts[m]++;
        acc[m * 6u + 0] += v->x; acc[m * 6u + 1] += v->y; acc[m * 6u + 2] += v->z;
        acc[m * 6u + 3] += pp_unpack_normal(v->normal[0]);
        acc[m * 6u + 4] += pp_unpack_normal(v->normal[1]);
        acc[m * 6u + 5] += pp_unpack_normal(v->normal[2]);
    }
    if (!pp_reserve(out, merged, 0)) goto done;
    for (uint32_t m = 0; m < merged; ++m) {
        float inv = 1.0f / (float)counts[m];
        float nx = acc[m * 6u + 3], ny = acc[m * 6u + 4], nz = acc[m * 6u + 5];
        float nl = sqrtf(nx * nx + ny * ny + nz * nz);
        pp_vertex *v = &out->vertices[out->vertex_count++];
        v->x = acc[m * 6u + 0] * inv; v->y = acc[m * 6u + 1] * inv; v->z = acc[m * 6u + 2] * inv;
        if (nl > 1e-6f) { nx /= nl; ny /= nl; nz /= nl; } else { nx = 0.0f; ny = 0.0f; nz = 1.0f; }
        v->normal[0] = pp_pack_normal(nx); v->normal[1] = pp_pack_normal(ny);
        v->normal[2] = pp_pack_normal(nz); v->normal[3] = 255;
    }
    memcpy(out->bounds, src->bounds, sizeof out->bounds);
    out->have_bounds = 1;
    cap = 1;
    while (cap < (size_t)src->index_count) cap <<= 1;
    tri_keys = (uint64_t *)calloc(cap, sizeof *tri_keys);
    if (!tri_keys) goto done;
    for (uint32_t t = 0; t + 2u < src->index_count; t += 3u) {
        uint32_t a = remap[src->indices[t]], b = remap[src->indices[t + 1u]], c = remap[src->indices[t + 2u]];
        if (a == b || b == c || a == c) continue;
        uint32_t lo = a < b ? (a < c ? a : c) : (b < c ? b : c);
        uint32_t hi = a > b ? (a > c ? a : c) : (b > c ? b : c);
        uint32_t mid = a ^ b ^ c ^ lo ^ hi;
        uint64_t key = 1u | ((uint64_t)lo << 1) | ((uint64_t)mid << 22) | ((uint64_t)hi << 43);
        size_t h = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 20) & (cap - 1u);
        while (tri_keys[h] && tri_keys[h] != key) h = (h + 1u) & (cap - 1u);
        if (tri_keys[h]) continue;
        tri_keys[h] = key;
        if (!pp_reserve(out, 0, 3)) goto done;
        out->indices[out->index_count++] = a;
        out->indices[out->index_count++] = b;
        out->indices[out->index_count++] = c;
    }
    ok = out->vertex_count > 0 && out->index_count > 0;
done:
    free(keys); free(slot_index); free(remap); free(acc); free(counts); free(tri_keys);
    if (!ok) pp_mesh_free(out);
    return ok;
}

/* Bound a model to max_triangles by clustering on successively coarser lattices. A mesh already
 * within the bound is left untouched. Returns 1 when the mesh is within the bound afterwards. */
static int pp_limit_triangles(pp_mesh *mesh, uint32_t max_triangles)
{
    static const unsigned grids[] = { 1024u, 768u, 512u, 384u, 256u, 192u, 128u, 96u, 64u, 48u, 32u };
    const unsigned last = (unsigned)(sizeof grids / sizeof grids[0]) - 1u;
    if (!mesh || mesh->index_count / 3u <= max_triangles) return 1;
    if (mesh->vertex_count >= (1u << 21)) return 0;
    for (unsigned g = 0; g <= last; ++g) {
        pp_mesh trial;
        if (!pp_cluster_pass(mesh, grids[g], &trial)) continue;
        if (trial.index_count / 3u <= max_triangles || g == last) {
            pp_mesh_free(mesh);
            *mesh = trial;
            return mesh->index_count / 3u <= max_triangles;
        }
        pp_mesh_free(&trial);
    }
    return 0;
}

/* ---- Palette module models (maps/modules/palettes/<palette>/<module>.bmodel) ----
 * The palette draws each SnapMap module as one merged render model in module space; the stock set runs from 32 to
 * 1.2 million triangles (up to 56 MB inflated). A model above PP_MODULE_TRIANGLES is clustered while it is read:
 * each vertex falls into a cell of a lattice over the model's bounds, split by whether its normal faces up, down or
 * sideways so a floor and the wall beside it stay apart, and collapsed or repeated triangles are dropped. Memory follows the
 * output (about 6 MB of tables at the bound), never the source mesh; a pass that overflows is abandoned and the next
 * lattice is sized from its projection. */
#define PP_MODULE_TRIANGLES   40000u
#define PP_MODULE_VERTICES    65536u
#define PP_MODULE_FIRST_GRID  256u
#define PP_MODULE_MIN_GRID    12u
#define PP_MODULE_PASSES      8
#define PP_MODULE_CACHE_SLOTS 16u
#define PP_MODULE_CACHE_BYTES (16u * 1024u * 1024u)

static const char PP_MODULE_PREFIX[] = "maps/modules/palettes/";

int sh_prefabpreview_is_module_model(const char *name)
{
    size_t n = name ? strlen(name) : 0, p = sizeof PP_MODULE_PREFIX - 1u;
    return n > p + 7u && _strnicmp(name, PP_MODULE_PREFIX, p) == 0 && _stricmp(name + n - 7u, ".bmodel") == 0;
}

static sh_prefabpreview_source_fn volatile g_pp_module_source;

void sh_prefabpreview_set_module_source(sh_prefabpreview_source_fn fn) { g_pp_module_source = fn; }

/* The model's bounds and triangle count, walking every surface once without copying. */
static int pp_module_scan(const unsigned char *data, size_t len, float bounds[6], uint64_t *triangles)
{
    pp_reader r;
    uint32_t surfaces = 0;
    int have = 0;
    *triangles = 0;
    if (!pp_bmodel_open(data, len, &r, &surfaces)) return 0;
    for (uint32_t s = 0; s < surfaces; ++s) {
        pp_bm_surface surf;
        if (!pp_bmodel_surface(&r, &surf)) return 0;
        for (uint32_t i = 0; i < surf.vertex_count; ++i) {
            const unsigned char *v = surf.vertices + (size_t)i * 48u;
            float c[3];
            c[0] = pp_bef(v); c[1] = pp_bef(v + 4); c[2] = pp_bef(v + 8);
            if (!_finite(c[0]) || !_finite(c[1]) || !_finite(c[2])) return 0;
            for (unsigned a = 0; a < 3; ++a) {
                if (!have || c[a] < bounds[a]) bounds[a] = c[a];
                if (!have || c[a] > bounds[a + 3]) bounds[a + 3] = c[a];
            }
            have = 1;
        }
        *triangles += surf.index_count / 3u;
    }
    return have && *triangles > 0;
}

/* The direction bucket of a packed normal: 0 facing up (a floor), 1 facing down (a ceiling), 2 sideways (a wall).
 * Three buckets keep the floor-wall and ceiling-wall edges that shape a room; splitting walls by direction as well
 * (six buckets) measured coarser lattices on the stock set for no visible gain. */
static unsigned pp_normal_bucket(const unsigned char *packed)
{
    float nz = pp_unpack_normal(packed[2]);
    return nz > 0.7071f ? 0u : nz < -0.7071f ? 1u : 2u;
}

typedef struct pp_cluster {
    float origin[3], inv_cell;
    unsigned grid;
    size_t cell_cap, tri_cap;
    uint64_t *cells, *tris;
    uint32_t *cell_vertex, *counts;
    float *acc;
    uint32_t *indices;
    uint32_t vertices, index_count;
} pp_cluster;

static void pp_cluster_free(pp_cluster *c)
{
    free(c->cells); free(c->tris); free(c->cell_vertex); free(c->counts); free(c->acc); free(c->indices);
    memset(c, 0, sizeof *c);
}

static int pp_cluster_init(pp_cluster *c)
{
    memset(c, 0, sizeof *c);
    c->cell_cap = 1; while (c->cell_cap < (size_t)PP_MODULE_VERTICES * 2u) c->cell_cap <<= 1;
    c->tri_cap = 1; while (c->tri_cap < (size_t)PP_MODULE_TRIANGLES * 2u) c->tri_cap <<= 1;
    c->cells = (uint64_t *)malloc(c->cell_cap * sizeof *c->cells);
    c->tris = (uint64_t *)malloc(c->tri_cap * sizeof *c->tris);
    c->cell_vertex = (uint32_t *)malloc(c->cell_cap * sizeof *c->cell_vertex);
    c->counts = (uint32_t *)malloc(PP_MODULE_VERTICES * sizeof *c->counts);
    c->acc = (float *)malloc((size_t)PP_MODULE_VERTICES * 6u * sizeof *c->acc);
    c->indices = (uint32_t *)malloc((size_t)PP_MODULE_TRIANGLES * 3u * sizeof *c->indices);
    if (!c->cells || !c->tris || !c->cell_vertex || !c->counts || !c->acc || !c->indices) {
        pp_cluster_free(c); return 0;
    }
    return 1;
}

static void pp_cluster_reset(pp_cluster *c, const float bounds[6], unsigned grid)
{
    float span = 0.0f;
    for (unsigned a = 0; a < 3; ++a) {
        c->origin[a] = bounds[a];
        if (bounds[a + 3] - bounds[a] > span) span = bounds[a + 3] - bounds[a];
    }
    c->grid = grid;
    c->inv_cell = span > 0.0f ? (float)grid / span : 1.0f;
    memset(c->cells, 0, c->cell_cap * sizeof *c->cells);
    memset(c->tris, 0, c->tri_cap * sizeof *c->tris);
    c->vertices = c->index_count = 0;
}

/* The output vertex of one source vertex; UINT32_MAX when the pass is out of vertices. */
static uint32_t pp_cluster_vertex(pp_cluster *c, const unsigned char *v)
{
    float p[3], *acc;
    uint64_t key = 1u | ((uint64_t)pp_normal_bucket(v + 0x14) << 34);
    size_t h;
    uint32_t m;
    p[0] = pp_bef(v); p[1] = pp_bef(v + 4); p[2] = pp_bef(v + 8);
    for (unsigned a = 0; a < 3; ++a) {
        float f = (p[a] - c->origin[a]) * c->inv_cell;
        uint64_t q = f > 0.0f ? (uint64_t)f : 0u;
        if (q > c->grid) q = c->grid;
        key |= q << (1u + 11u * a);
    }
    h = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 24) & (c->cell_cap - 1u);
    while (c->cells[h] && c->cells[h] != key) h = (h + 1u) & (c->cell_cap - 1u);
    if (c->cells[h]) m = c->cell_vertex[h];
    else {
        if (c->vertices == PP_MODULE_VERTICES) return UINT32_MAX;
        c->cells[h] = key;
        m = c->cell_vertex[h] = c->vertices++;
        c->counts[m] = 0;
        memset(c->acc + (size_t)m * 6u, 0, 6u * sizeof *c->acc);
    }
    acc = c->acc + (size_t)m * 6u;
    acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2];
    acc[3] += pp_unpack_normal(v[0x14]); acc[4] += pp_unpack_normal(v[0x15]); acc[5] += pp_unpack_normal(v[0x16]);
    c->counts[m]++;
    return m;
}

/* One clustering pass. 1 done, 0 malformed, -1 over the bound with *projected the triangles it would have kept. */
static int pp_cluster_pass_stream(pp_cluster *c, const unsigned char *data, size_t len, uint64_t total,
                                  uint64_t *projected)
{
    pp_reader r;
    uint32_t surfaces = 0;
    uint64_t seen = 0;
    if (!pp_bmodel_open(data, len, &r, &surfaces)) return 0;
    for (uint32_t s = 0; s < surfaces; ++s) {
        pp_bm_surface surf;
        if (!pp_bmodel_surface(&r, &surf)) return 0;
        for (uint32_t t = 0; t + 2u < surf.index_count; t += 3u) {
            uint32_t o[3], lo, hi, mid;
            uint64_t key;
            size_t h;
            ++seen;
            for (unsigned k = 0; k < 3; ++k) {
                o[k] = pp_cluster_vertex(c, surf.vertices + (size_t)pp_be16(surf.indices + (size_t)(t + k) * 2u) * 48u);
                if (o[k] == UINT32_MAX) goto over;
            }
            if (o[0] == o[1] || o[1] == o[2] || o[0] == o[2]) continue;
            lo = o[0] < o[1] ? (o[0] < o[2] ? o[0] : o[2]) : (o[1] < o[2] ? o[1] : o[2]);
            hi = o[0] > o[1] ? (o[0] > o[2] ? o[0] : o[2]) : (o[1] > o[2] ? o[1] : o[2]);
            mid = o[0] ^ o[1] ^ o[2] ^ lo ^ hi;
            key = 1u | ((uint64_t)lo << 1) | ((uint64_t)mid << 22) | ((uint64_t)hi << 43);
            h = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 24) & (c->tri_cap - 1u);
            while (c->tris[h] && c->tris[h] != key) h = (h + 1u) & (c->tri_cap - 1u);
            if (c->tris[h]) continue;
            if (c->index_count / 3u == PP_MODULE_TRIANGLES) goto over;
            c->tris[h] = key;
            c->indices[c->index_count++] = o[0];
            c->indices[c->index_count++] = o[1];
            c->indices[c->index_count++] = o[2];
        }
    }
    return c->index_count > 0 ? 1 : 0;
over:
    {
        /* Both bounds scale with the surface kept so far; project whichever ran out over the whole model. */
        uint64_t kept = c->index_count / 3u;
        uint64_t by_vertices = (uint64_t)c->vertices * PP_MODULE_TRIANGLES / PP_MODULE_VERTICES;
        if (by_vertices > kept) kept = by_vertices;
        *projected = seen ? kept * total / seen + 1u : total;
    }
    return -1;
}

static int pp_cluster_emit(const pp_cluster *c, const float bounds[6], pp_mesh *mesh)
{
    memset(mesh, 0, sizeof *mesh);
    if (!pp_reserve(mesh, c->vertices, c->index_count)) return 0;
    for (uint32_t m = 0; m < c->vertices; ++m) {
        const float *acc = c->acc + (size_t)m * 6u;
        float inv = 1.0f / (float)c->counts[m];
        float nx = acc[3], ny = acc[4], nz = acc[5], nl = sqrtf(nx * nx + ny * ny + nz * nz);
        pp_vertex *v = &mesh->vertices[mesh->vertex_count++];
        v->x = acc[0] * inv; v->y = acc[1] * inv; v->z = acc[2] * inv;
        if (nl > 1e-6f) { nx /= nl; ny /= nl; nz /= nl; } else { nx = 0.0f; ny = 0.0f; nz = 1.0f; }
        v->normal[0] = pp_pack_normal(nx); v->normal[1] = pp_pack_normal(ny);
        v->normal[2] = pp_pack_normal(nz); v->normal[3] = 255;
    }
    memcpy(mesh->indices, c->indices, (size_t)c->index_count * sizeof *mesh->indices);
    mesh->index_count = c->index_count;
    memcpy(mesh->bounds, bounds, sizeof mesh->bounds);
    mesh->have_bounds = 1;
    return 1;
}

/* A palette module model as a preview mesh of at most PP_MODULE_TRIANGLES. *grid_out is the lattice used, 0 for
 * the model as cooked. */
static int pp_decode_module(const unsigned char *data, size_t len, pp_mesh *mesh, unsigned *grid_out)
{
    float bounds[6];
    uint64_t total = 0, projected = 0;
    pp_cluster c;
    unsigned grid = PP_MODULE_FIRST_GRID;
    int ok = 0;
    *grid_out = 0;
    memset(mesh, 0, sizeof *mesh);
    if (!pp_module_scan(data, len, bounds, &total)) return 0;
    if (total <= PP_MODULE_TRIANGLES) {
        if (pp_decode_bmodel_ex(data, len, mesh, 0)) return 1;
        pp_mesh_free(mesh);
    }
    if (!pp_cluster_init(&c)) return 0;
    for (int pass = 0; pass < PP_MODULE_PASSES; ++pass) {
        int r;
        pp_cluster_reset(&c, bounds, grid);
        r = pp_cluster_pass_stream(&c, data, len, total, &projected);
        if (r == 0) break;
        if (r == 1) { ok = pp_cluster_emit(&c, bounds, mesh); *grid_out = grid; break; }
        if (grid <= PP_MODULE_MIN_GRID) break;
        {
            /* Kept triangles grow with the square of the lattice; aim a little under the bound. */
            double scale = sqrt(0.85 * (double)PP_MODULE_TRIANGLES / (double)(projected ? projected : 1u));
            unsigned next = (unsigned)((double)grid * (scale < 0.85 ? scale : 0.85));
            grid = next < PP_MODULE_MIN_GRID ? PP_MODULE_MIN_GRID : next;
        }
    }
    pp_cluster_free(&c);
    if (!ok) pp_mesh_free(mesh);
    return ok;
}

/* Finished module blobs, kept by the worker alone so a module drawn again (another prefab, a reselection or a
 * WebView reload) skips the read and the clustering. Least recently used out first, bounded in bytes. */
typedef struct pp_cached_blob {
    char name[PP_NAME_CAP];
    unsigned char *blob;
    int bytes;
    unsigned long long used;
} pp_cached_blob;

static pp_cached_blob g_pp_cache[PP_MODULE_CACHE_SLOTS];
static size_t g_pp_cache_bytes;
static unsigned long long g_pp_cache_clock;

/* A copy of the cached blob for `name`, stamped with `generation`; NULL on a miss. */
static unsigned char *pp_cache_copy(const char *name, unsigned long generation, int *bytes)
{
    for (unsigned i = 0; i < PP_MODULE_CACHE_SLOTS; ++i) {
        pp_cached_blob *e = &g_pp_cache[i];
        unsigned char *copy;
        if (!e->blob || _stricmp(e->name, name) != 0) continue;
        copy = (unsigned char *)malloc((size_t)e->bytes);
        if (!copy) return NULL;
        memcpy(copy, e->blob, (size_t)e->bytes);
        ((sh_prefab_mesh_blob_header *)copy)->generation = (uint32_t)generation;
        e->used = ++g_pp_cache_clock;
        *bytes = e->bytes;
        return copy;
    }
    return NULL;
}

static void pp_cache_store(const char *name, const unsigned char *blob, int bytes)
{
    size_t n = strlen(name);
    if (!blob || bytes <= 0 || (size_t)bytes > PP_MODULE_CACHE_BYTES / 2u || n >= PP_NAME_CAP) return;
    for (;;) {
        pp_cached_blob *free_slot = NULL, *oldest = NULL;
        for (unsigned i = 0; i < PP_MODULE_CACHE_SLOTS; ++i) {
            pp_cached_blob *e = &g_pp_cache[i];
            if (!e->blob) { if (!free_slot) free_slot = e; continue; }
            if (!oldest || e->used < oldest->used) oldest = e;
        }
        if (free_slot && g_pp_cache_bytes + (size_t)bytes <= PP_MODULE_CACHE_BYTES) {
            unsigned char *copy = (unsigned char *)malloc((size_t)bytes);
            if (!copy) return;
            memcpy(copy, blob, (size_t)bytes);
            memcpy(free_slot->name, name, n + 1u);
            free_slot->blob = copy; free_slot->bytes = bytes; free_slot->used = ++g_pp_cache_clock;
            g_pp_cache_bytes += (size_t)bytes;
            return;
        }
        if (!oldest) return;
        g_pp_cache_bytes -= (size_t)oldest->bytes;
        free(oldest->blob); memset(oldest, 0, sizeof *oldest);
    }
}

/* A palette module model: a Grid Room or a stand-in through the module source, else the installed file. */
static int pp_load_module(const char *name, pp_mesh *mesh, unsigned *grid)
{
    unsigned char *body = NULL;
    size_t len = 0;
    int ok, claimed = 0;
    sh_prefabpreview_source_fn source = g_pp_module_source;
    *grid = 0;
    if (source) claimed = source(name, &body, &len);
    if (claimed < 0) { free(body); return 0; }
    if (!claimed && !sh_imgpreview_read_payload(SH_ASSET_MODULE, name, PP_MAX_SOURCE_BYTES, &body, &len) &&
        !sh_imgpreview_read_payload(SH_ASSET_BMODEL, name, PP_MAX_SOURCE_BYTES, &body, &len)) return 0;
    ok = body && len <= PP_MAX_SOURCE_BYTES && pp_decode_module(body, len, mesh, grid);
    free(body);
    return ok;
}

/* A model name is a logical model (an .lwo, .bmodel or module record, or an md6Def that names its
 * cooked .md6mesh). The md6 path hides the md6Def's damage-kit surfaces, then bounds the triangle
 * count for the preview. */
static int pp_load_model(const char *name, pp_mesh *mesh)
{
    unsigned char *body = NULL, *cooked = NULL;
    size_t len = 0, cooked_len = 0;
    int ok = 0;
    if (!pp_read_logical_model(name, &body, &len)) return 0;
    if (pp_decode_payload(body, len, mesh, NULL)) {
        ok = 1;
    } else {
        char mesh_name[PP_NAME_CAP];
        if (pp_find_decl_mesh(body, len, mesh_name, sizeof mesh_name) &&
            sh_imgpreview_read_payload(SH_IMGPREVIEW_BASEMODEL_KIND, mesh_name,
                                       PP_MAX_SOURCE_BYTES, &cooked, &cooked_len)) {
            pp_names *hidden = (pp_names *)calloc(1, sizeof *hidden);
            if (hidden) pp_md6_hidden_kits(body, len, hidden);
            ok = pp_decode_payload(cooked, cooked_len, mesh, hidden);
            /* A model made only of kit surfaces still previews whole. */
            if (!ok && hidden && hidden->count) ok = pp_decode_payload(cooked, cooked_len, mesh, NULL);
            free(hidden);
        }
    }
    free(cooked);
    free(body);
    if (ok) ok = pp_limit_triangles(mesh, PP_PREVIEW_TRIANGLES);
    if (!ok) pp_mesh_free(mesh);
    return ok;
}

static int pp_build_blob(unsigned long generation, const char *name, const pp_mesh *mesh,
                         unsigned char **out_blob, int *out_bytes)
{
    size_t name_len = strlen(name);
    size_t name_padded = (name_len + 3u) & ~(size_t)3u;
    size_t vertices = mesh ? (size_t)mesh->vertex_count * sizeof(pp_vertex) : 0;
    size_t indices = mesh ? (size_t)mesh->index_count * sizeof(uint32_t) : 0;
    size_t total = sizeof(sh_prefab_mesh_blob_header) + name_padded + vertices + indices;
    if (name_len >= PP_NAME_CAP || total > INT_MAX) return 0;
    unsigned char *blob = (unsigned char *)calloc(1, total);
    if (!blob) return 0;
    sh_prefab_mesh_blob_header *h = (sh_prefab_mesh_blob_header *)blob;
    h->magic = SH_PREFAB_MESH_MAGIC;
    h->version = SH_PREFAB_MESH_VERSION;
    h->status = mesh ? SH_PREFAB_MESH_OK : 0;
    h->generation = (uint32_t)generation;
    h->name_bytes = (uint32_t)name_len;
    h->vertex_count = mesh ? mesh->vertex_count : 0;
    h->index_count = mesh ? mesh->index_count : 0;
    h->vertex_stride = SH_PREFAB_MESH_VERTEX_STRIDE;
    if (mesh) memcpy(h->bounds, mesh->bounds, sizeof h->bounds);
    memcpy(blob + sizeof *h, name, name_len);
    if (mesh) {
        unsigned char *dst = blob + sizeof *h + name_padded;
        memcpy(dst, mesh->vertices, vertices);
        memcpy(dst + vertices, mesh->indices, indices);
    }
    *out_blob = blob;
    *out_bytes = (int)total;
    return 1;
}

static void pp_clear_results_locked(void)
{
    while (g_pp_result_count) {
        pp_result *r = &g_pp_results[g_pp_result_head];
        free(r->blob); r->blob = NULL; r->bytes = 0;
        g_pp_result_head = (g_pp_result_head + 1u) % PP_RESULT_CAP;
        g_pp_result_count--;
    }
    g_pp_result_head = 0;
}

static void pp_publish_result(unsigned long generation, unsigned char *blob, int bytes)
{
    EnterCriticalSection(&g_pp_lock);
    if (generation != g_pp_generation || !blob || bytes <= 0) {
        LeaveCriticalSection(&g_pp_lock);
        free(blob);
        return;
    }
    if (g_pp_result_count == PP_RESULT_CAP) {
        pp_result *old = &g_pp_results[g_pp_result_head];
        free(old->blob); old->blob = NULL; old->bytes = 0;
        g_pp_result_head = (g_pp_result_head + 1u) % PP_RESULT_CAP;
        g_pp_result_count--;
    }
    unsigned tail = (g_pp_result_head + g_pp_result_count) % PP_RESULT_CAP;
    g_pp_results[tail].blob = blob;
    g_pp_results[tail].bytes = bytes;
    g_pp_result_count++;
    LeaveCriticalSection(&g_pp_lock);
}

static DWORD WINAPI pp_worker(void *unused)
{
    (void)unused;
    for (;;) {
        WaitForSingleObject(g_pp_event, INFINITE);
        for (;;) {
            pp_request req;
            int have = 0;
            EnterCriticalSection(&g_pp_lock);
            if (g_pp_request_count) {
                req = g_pp_requests[g_pp_request_head];
                g_pp_request_head = (g_pp_request_head + 1u) % PP_REQUEST_CAP;
                g_pp_request_count--;
                have = 1;
            }
            LeaveCriticalSection(&g_pp_lock);
            if (!have) break;

            ULONGLONG started = GetTickCount64();
            int module = sh_prefabpreview_is_module_model(req.name);
            unsigned char *blob = NULL; int bytes = 0;
            if (module && (blob = pp_cache_copy(req.name, req.generation, &bytes)) != NULL) {
                pp_publish_result(req.generation, blob, bytes);
                continue;
            }
            pp_mesh mesh; memset(&mesh, 0, sizeof mesh);
            unsigned grid = 0;
            int ok = module ? pp_load_module(req.name, &mesh, &grid) : pp_load_model(req.name, &mesh);
            if (!pp_build_blob(req.generation, req.name, ok ? &mesh : NULL, &blob, &bytes)) {
                free(blob); blob = NULL; bytes = 0;
            }
            uint32_t triangles = mesh.index_count / 3u, vertices = mesh.vertex_count;
            pp_mesh_free(&mesh);
            if (module && ok) pp_cache_store(req.name, blob, bytes);
            pp_publish_result(req.generation, blob, bytes);

            char line[760], lattice[48] = "";
            if (grid) _snprintf_s(lattice, sizeof lattice, _TRUNCATE, ", clustered on a %u-cell lattice", grid);
            _snprintf_s(line, sizeof line, _TRUNCATE,
                        "PREFABS: preview -- %s '%s' (%u vertices, %u triangles%s, %d blob bytes) in %llu ms",
                        ok ? "decoded" : "proxy fallback for", req.name, vertices, triangles, lattice, bytes,
                        (unsigned long long)(GetTickCount64() - started));
            backend_log(line);
        }
    }
}

int sh_prefabpreview_install(void)
{
    if (g_pp_installed) return g_pp_thread != NULL;
    InitializeCriticalSection(&g_pp_lock);
    g_pp_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (g_pp_event) g_pp_thread = CreateThread(NULL, 0, pp_worker, NULL, 0, NULL);
    g_pp_installed = 1;
    backend_log(g_pp_thread ? "PREFABS: preview worker ready"
                            : "PREFABS: preview worker unavailable; the Prefabs tab draws boxes");
    return g_pp_thread != NULL;
}

int sh_prefabpreview_request(unsigned long generation, const char *model_name)
{
    if (!g_pp_installed || !g_pp_thread) return 0;
    if (!model_name) model_name = "";
    size_t n = strlen(model_name);
    if (n >= PP_NAME_CAP) return 0;

    EnterCriticalSection(&g_pp_lock);
    if (generation != g_pp_generation) {
        g_pp_generation = generation;
        g_pp_request_head = g_pp_request_count = 0;
        pp_clear_results_locked();
    }
    if (!model_name[0]) { LeaveCriticalSection(&g_pp_lock); return 1; }
    for (unsigned i = 0; i < g_pp_request_count; ++i) {
        unsigned at = (g_pp_request_head + i) % PP_REQUEST_CAP;
        if (g_pp_requests[at].generation == generation &&
            _stricmp(g_pp_requests[at].name, model_name) == 0) {
            LeaveCriticalSection(&g_pp_lock);
            return 1;
        }
    }
    if (g_pp_request_count == PP_REQUEST_CAP) {
        LeaveCriticalSection(&g_pp_lock);
        return 0;
    }
    unsigned tail = (g_pp_request_head + g_pp_request_count) % PP_REQUEST_CAP;
    g_pp_requests[tail].generation = generation;
    memcpy(g_pp_requests[tail].name, model_name, n + 1u);
    g_pp_request_count++;
    LeaveCriticalSection(&g_pp_lock);
    SetEvent(g_pp_event);
    return 1;
}

int sh_prefabpreview_take(void **out)
{
    unsigned char *blob;
    int bytes;
    if (!out) return 0;
    *out = NULL;
    if (!g_pp_installed) return 0;
    EnterCriticalSection(&g_pp_lock);
    if (!g_pp_result_count) { LeaveCriticalSection(&g_pp_lock); return 0; }
    pp_result *r = &g_pp_results[g_pp_result_head];
    blob = r->blob;
    bytes = r->bytes;
    r->blob = NULL; r->bytes = 0;
    g_pp_result_head = (g_pp_result_head + 1u) % PP_RESULT_CAP;
    g_pp_result_count--;
    LeaveCriticalSection(&g_pp_lock);
    /* Handed over as interface text: a process-heap copy the window releases. */
    *out = sh_iface_textn(blob, (size_t)bytes);
    free(blob);
    return *out ? bytes : 0;
}
