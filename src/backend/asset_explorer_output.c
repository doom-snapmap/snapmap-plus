/* Extract a static prop from the explorer's immutable selection. All parsing, building and
 * file I/O runs on the worker. Only a ready serving index can cross to the game thread. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "asset_explorer_output.h"
#include "asset_explorer_scene.h"
#include "asset_export.h"
#include "modauthor.h"
#include "modlibrary.h"
#include "modscope.h"
#include "modserve.h"
#include "modstock.h"
#include "apply_engine.h"

#define XO_MOD "Extracted Assets"
#define XO_MATERIAL 256
#define XO_VERTS 65535u
#define XO_BUCKETS 1024

typedef struct xo_bounds { float lo[3], hi[3]; } xo_bounds;
typedef struct xo_vertex { unsigned char data[48]; } xo_vertex;
typedef struct xo_draw {
    char material[XO_MATERIAL];
    xo_vertex *verts;
    uint16_t *indices;
    unsigned nv, ni, vcap, icap;
    unsigned *table;
    unsigned slots;
    xo_bounds bounds;
    struct xo_draw *next, *chain;
} xo_draw;

typedef struct xo_mesh {
    xo_draw *first, *last, *bucket[XO_BUCKETS];
    unsigned nd, nv, ni;
    xo_bounds bounds;
    char label[384], pivot[16], collision[16], dest[16], new_mod[401], icon[XO_MATERIAL];
    float point[3], yaw, scale;
    sh_json_object overrides;
    const volatile long *cancelled;
    const char *error;
} xo_mesh;

static int xo_cancelled(const xo_mesh *m)
{
    return m->cancelled && InterlockedCompareExchange((volatile LONG *)m->cancelled, 0, 0);
}

static void xo_free(xo_mesh *m)
{
    while (m->first) {
        xo_draw *d = m->first;
        m->first = d->next;
        free(d->verts);
        free(d->indices);
        free(d->table);
        free(d);
    }
    sh_json_object_free(&m->overrides);
}

static void xo_bound(xo_bounds *b, const float *p, int first)
{
    for (int k = 0; k < 3; ++k) {
        if (first || b->lo[k] > p[k]) b->lo[k] = p[k];
        if (first || b->hi[k] < p[k]) b->hi[k] = p[k];
    }
}

static float xo_float(const unsigned char *p)
{
    uint32_t bits;
    float f;
    memcpy(&bits, p, 4);
    bits = _byteswap_ulong(bits);
    memcpy(&f, &bits, 4);
    return f;
}

static void xo_put_float(unsigned char *p, float f)
{
    uint32_t bits;
    memcpy(&bits, &f, 4);
    bits = _byteswap_ulong(bits);
    memcpy(p, &bits, 4);
}

static int xo_string(const sh_asset_request *req, const char *key, const char *fallback, char *out, size_t cap)
{
    const char *raw = sh_json_object_get(req->args, key);
    size_t n;
    if (!raw) return strcpy_s(out, cap, fallback) == 0;
    return sh_json_decode_string(raw, strlen(raw), out, cap, &n) && n < cap && n == strlen(out);
}

static int xo_number(const sh_asset_request *req, const char *key, float fallback, float *value)
{
    const char *raw = sh_json_object_get(req->args, key);
    char *end;
    if (!raw) { *value = fallback; return 1; }
    *value = strtof(raw, &end);
    return raw != end && !*end && isfinite(*value);
}

static int xo_options(xo_mesh *m, const sh_asset_request *req)
{
    const char *raw = sh_json_object_get(req->args, "overrides");
    if (raw && !sh_json_parse_object(raw, strlen(raw), 2, &m->overrides)) return 0;
    if (!xo_string(req, "label", "Extracted prop", m->label, sizeof m->label) ||
        !xo_string(req, "icon", "textures/guis/snapmaps/entity_icons/prop/crate01", m->icon, sizeof m->icon) ||
        !xo_string(req, "pivot", "bottom", m->pivot, sizeof m->pivot) ||
        !xo_string(req, "collision", "auto", m->collision, sizeof m->collision) ||
        !xo_string(req, "destination", "managed", m->dest, sizeof m->dest) ||
        !xo_number(req, "yaw", 0, &m->yaw) || !xo_number(req, "scale", 1, &m->scale) || m->scale <= 0) return 0;
    if (!m->label[0]) strcpy_s(m->label, sizeof m->label, "Extracted prop");
    if (!m->icon[0] || strstr(m->icon, "..") ||
        strspn(m->icon, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_/-") != strlen(m->icon)) return 0;
    if (strcmp(m->collision, "box") && strcmp(m->collision, "auto") && strcmp(m->collision, "none") &&
        strcmp(m->collision, "mesh") && strcmp(m->collision, "hull")) return 0;
    if (strcmp(m->pivot, "picked"))
        return !strcmp(m->pivot, "origin") || !strcmp(m->pivot, "bottom") || !strcmp(m->pivot, "center");
    raw = sh_json_object_get(req->args, "point");
    char tail;
    return raw && sscanf_s(raw, " [ %f , %f , %f %c", m->point, m->point + 1, m->point + 2, &tail, 1u) == 4 &&
           tail == ']' && isfinite(m->point[0]) && isfinite(m->point[1]) && isfinite(m->point[2]);
}

/* The library owns folder naming and identity. The picker supplies a display title only. */
static int xo_new_title(xo_mesh *m, const sh_asset_request *req)
{
    if (!xo_string(req, "newMod", "", m->new_mod, sizeof m->new_mod)) return 0;
    const char *s = m->new_mod;
    if (!*s || *s == ' ' || s[strlen(s) - 1] == ' ' || !_stricmp(s, XO_MOD) ||
        !strcmp(s, ".") || !strcmp(s, "..") || strpbrk(s, "\\/")) return 0;
    for (; *s; ++s) if ((unsigned char)*s < 32) return 0;
    return 1;
}

/* Hash complete rendered attributes. Distinct UVs, colours or tangent handedness stay split. */
static unsigned xo_slot(const xo_draw *d, const xo_vertex *v)
{
    unsigned i = (unsigned)sh_text_hash((const char *)v->data, 32) & (d->slots - 1);
    while (d->table[i] && memcmp(&d->verts[d->table[i] - 1], v, 32)) i = (i + 1) & (d->slots - 1);
    return i;
}

static int xo_append(xo_draw *d, const unsigned char *src, unsigned uv)
{
    xo_vertex v = {{0}};
    memcpy(v.data, src, 12);
    memcpy(v.data + 12, src + uv, 8);
    memcpy(v.data + 20, src + 20, 12);
    v.data[40] = v.data[41] = 255;
    if (!isfinite(xo_float(v.data + 12)) || !isfinite(xo_float(v.data + 16))) return 0;
    if (d->nv == d->vcap) {
        unsigned cap = d->vcap ? 2 * d->vcap : 64;
        xo_vertex *verts = realloc(d->verts, (size_t)cap * sizeof *verts);
        if (!verts) return 0;
        d->verts = verts;
        d->vcap = cap;
        free(d->table);
        d->slots = cap * 2;
        d->table = calloc(d->slots, sizeof *d->table);
        if (!d->table) return 0;
        for (unsigned i = 0; i < d->nv; ++i) d->table[xo_slot(d, d->verts + i)] = i + 1;
    }
    unsigned slot = xo_slot(d, &v);
    if (!d->table[slot]) {
        d->verts[d->nv] = v;
        d->table[slot] = ++d->nv;
    }
    if (d->ni == d->icap) {
        unsigned cap = d->icap ? d->icap * 2 : 192;
        uint16_t *indices = realloc(d->indices, (size_t)cap * sizeof *indices);
        if (!indices) return 0;
        d->indices = indices;
        d->icap = cap;
    }
    d->indices[d->ni++] = (uint16_t)(d->table[slot] - 1);
    return 1;
}

static int xo_face(void *ctx, const char *name, const unsigned char *a, const unsigned char *b,
                   const unsigned char *c, unsigned uv)
{
    xo_mesh *m = ctx;
    char dest[XO_MATERIAL];
    const char *raw = sh_json_object_get(&m->overrides, name);
    m->error = "Choose a valid material for this surface.";
    if (raw) {
        size_t n;
        if (!sh_json_decode_string(raw, strlen(raw), dest, sizeof dest, &n) || n >= sizeof dest || n != strlen(dest)) return 0;
        name = dest;
    }
    size_t len = strlen(name);
    if (!len || len >= XO_MATERIAL || strpbrk(name, "\r\n\t\"<>|:*?") || strstr(name, "..") ||
        name[0] == '/' || name[0] == '\\') return 0;

    unsigned h = (unsigned)sh_text_hash(name, len) % XO_BUCKETS;
    xo_draw *d = m->bucket[h];
    for (; d && strcmp(d->material, name); d = d->chain) {}
    m->error = "Could not prepare this geometry. Check its coordinates and available memory.";
    if (!d || d->nv > XO_VERTS - 3) {
        d = calloc(1, sizeof *d);
        if (!d) return 0;
        strcpy_s(d->material, sizeof d->material, name);
        if (m->last) m->last->next = d;
        else m->first = d;
        m->last = d;
        d->chain = m->bucket[h];
        m->bucket[h] = d;
        ++m->nd;
    }
    unsigned old = d->nv;
    if ((uv != 12 && uv != 32) || !xo_append(d, a, uv) || !xo_append(d, b, uv) || !xo_append(d, c, uv)) return 0;
    for (unsigned i = old; i < d->nv; ++i) {
        float p[3];
        for (int k = 0; k < 3; ++k) {
            p[k] = xo_float(d->verts[i].data + k * 4);
            if (!isfinite(p[k])) return 0;
        }
        xo_bound(&m->bounds, p, m->nv == 0);
        ++m->nv;
    }
    m->ni += 3;
    m->error = NULL;
    return 1;
}

/* Rotate both packed basis vectors about Z. Their W bytes encode other information. */
static void xo_basis(unsigned char *p, double co, double sn)
{
    double x = p[0] - 127.5, y = p[1] - 127.5;
    p[0] = (unsigned char)fmin(255., fmax(0., 128. + x * co - y * sn));
    p[1] = (unsigned char)fmin(255., fmax(0., 128. + y * co + x * sn));
}

static int xo_transform(xo_mesh *m)
{
    double yaw = fmod((double)m->yaw, 360.) * 0.017453292519943295;
    double co = cos(yaw), sn = sin(yaw), pivot[3];
    for (int i = 0; i < 3; ++i) {
        if (!strcmp(m->pivot, "origin")) pivot[i] = 0;
        else if (!strcmp(m->pivot, "picked")) pivot[i] = m->point[i];
        else if (i == 2 && !strcmp(m->pivot, "bottom")) pivot[i] = m->bounds.lo[i];
        else pivot[i] = ((double)m->bounds.lo[i] + m->bounds.hi[i]) / 2.;
    }
    for (xo_draw *d = m->first; d; d = d->next) {
        if (xo_cancelled(m)) return 0;
        free(d->table);
        d->table = NULL;
        for (unsigned i = 0; i < d->nv; ++i) {
            unsigned char *v = d->verts[i].data;
            double x = xo_float(v) - pivot[0], y = xo_float(v + 4) - pivot[1];
            float p[3] = {(float)((x * co - y * sn) * m->scale), (float)((x * sn + y * co) * m->scale),
                          (float)((xo_float(v + 8) - pivot[2]) * m->scale)};
            for (int k = 0; k < 3; ++k) {
                if (!isfinite(p[k])) return 0;
                xo_put_float(v + 4 * k, p[k]);
            }
            if (yaw) { xo_basis(v + 20, co, sn); xo_basis(v + 24, co, sn); }
            xo_bound(&d->bounds, p, i == 0);
            xo_bound(&m->bounds, p, d == m->first && !i);
        }
    }
    return m->ni != 0;
}

static uint32_t xo_crc32(const char *s)
{
    uint32_t crc = UINT32_MAX;
    while (*s) {
        crc ^= (unsigned char)*s++;
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
    }
    return ~crc;
}

static void xo_u32(sh_text_buf *out, uint32_t value)
{
    value = _byteswap_ulong(value);
    sh_text_append(out, (const char *)&value, 4);
}

static void xo_material(sh_text_buf *out, const char *name)
{
    uint32_t n = (uint32_t)strlen(name);
    sh_text_append(out, (const char *)&n, 4);
    sh_text_append(out, name, n);
}

/* Static v27 stores little-endian name lengths but big-endian scalars and clockwise indices. */
static int xo_encode(const xo_mesh *m, sh_text_buf *out)
{
    static const unsigned char header[] = {0x1b, 'L', 'M', 'B', 0x50, 0xe5, 0xbc, 5};
    static const unsigned params[] = {1, 1, 1, 0, 0, 0, 1, 1, 0, 0};
    size_t n = 16 + 48ull * m->nv + 2ull * m->ni;
    for (const xo_draw *d = m->first; d; d = d->next) n += 120 + 2 * strlen(d->material);
    out->p = malloc(n + 1);
    if (!out->p) return 0;
    out->cap = n + 1;
    sh_text_append(out, (const char *)header, sizeof header);
    xo_u32(out, m->nd);
    for (const xo_draw *d = m->first; d; d = d->next) {
        xo_material(out, d->material);
        xo_u32(out, xo_crc32(d->material));
        xo_u32(out, UINT32_MAX);
        xo_u32(out, 0);
        xo_u32(out, 0);
        xo_u32(out, d->nv);
        xo_u32(out, d->ni);
        xo_u32(out, 0x0001801fu);
        for (int k = 0; k < 10; ++k) xo_u32(out, params[k] ? 0x3f800000u : 0);
        sh_text_append(out, (const char *)d->verts, (size_t)d->nv * 48);
        for (unsigned j = 0; j < d->ni; ++j) {
            uint16_t index = _byteswap_ushort(d->indices[j]);
            sh_text_append(out, (const char *)&index, 2);
        }
        unsigned char bounds[24];
        for (int k = 0; k < 3; ++k) {
            xo_put_float(bounds + k * 4, d->bounds.lo[k]);
            xo_put_float(bounds + 12 + k * 4, d->bounds.hi[k]);
        }
        sh_text_append(out, (const char *)bounds, sizeof bounds);
        xo_u32(out, 0);
        sh_text_append(out, (const char *)header, 4);
    }
    xo_u32(out, m->nd);
    unsigned index = 0;
    for (const xo_draw *d = m->first; d; d = d->next) {
        xo_material(out, d->material);
        xo_u32(out, index++);
        xo_u32(out, 0);
        xo_u32(out, d->nv - 1);
    }
    return !out->oom && out->n == n;
}

/* Exporters take counterclockwise triangles and own the final axis/atlas conversions. */
static int xo_interchange(const xo_mesh *m, int kind, int glb, const char *root, const char *stem,
                          char *why, size_t cap)
{
    sh_export_model model = {0};
    sh_export_surface *surf = calloc(m->nd, sizeof *surf);
    float *pos = malloc(m->nv * 3ull * sizeof(float)), *uv = malloc(m->nv * 2ull * sizeof(float));
    uint32_t *idx = malloc(m->ni * sizeof *idx);
    unsigned char *nrm = malloc(m->nv * 4ull), *col = malloc(m->nv * 4ull);
    int ok = 0;
    if (!surf || !pos || !uv || !idx || !nrm || !col) {
        sh_asset_fail(why, cap, "There is not enough memory to export this selection.");
        goto done;
    }
    strcpy_s(model.name, sizeof model.name, strlen(m->label) < sizeof model.name ? m->label : stem);
    strcpy_s(model.type, sizeof model.type, "model");
    strcpy_s(model.format, sizeof model.format, "bmodel");
    model.prim = 4;
    model.pos = pos;
    model.uv = uv;
    model.nrm = nrm;
    model.idx = idx;
    model.surf = surf;
    for (const xo_draw *d = m->first; d; d = d->next) {
        sh_export_surface *sf = surf + model.ns++;
        strcpy_s(sf->material, sizeof sf->material, d->material);
        strcpy_s(sf->name, sizeof sf->name, d->material);
        sf->first = model.ni;
        sf->count = d->ni;
        for (unsigned i = 0; i < d->ni; i += 3) {
            idx[model.ni++] = model.nv + d->indices[i];
            idx[model.ni++] = model.nv + d->indices[i + 2];
            idx[model.ni++] = model.nv + d->indices[i + 1];
        }
        for (unsigned i = 0; i < d->nv; ++i) {
            const unsigned char *v = d->verts[i].data;
            unsigned j = model.nv++;
            for (unsigned k = 0; k < 3; ++k) pos[3 * j + k] = xo_float(v + 4 * k);
            for (unsigned k = 0; k < 2; ++k) uv[2 * j + k] = xo_float(v + 12 + 4 * k);
            memcpy(nrm + 4 * j, v + 20, 4);
            memcpy(col + 4 * j, v + 28, 4);
            if (memcmp(v + 28, "\xff\xff\xff\xff", 4)) model.col = col;
        }
    }
    ok = sh_asset_export_selection(&model, kind, glb, root, stem, m->cancelled, why, cap);
done:
    free(pos); free(uv); free(nrm); free(col); free(idx); free(surf);
    return ok;
}

#include "asset_explorer_collision.inc"

#ifndef SH_EXPLORER_GEOMETRY_TEST
static void xo_slug(char stem[64], const char *label)
{
    unsigned i = 0;
    int space = 0;
    for (; *label && i < 43; ++label) {
        char c = sh_path_fold(*label);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (space && i) stem[i++] = '_';
            stem[i++] = c;
            space = 0;
        } else space = 1;
    }
    stem[i] = 0;
    if (!i) strcpy_s(stem, 64, "prop");
}

/* Every new file is published by a same-directory rename. Never replace an authored file. */
static int xo_create(const wchar_t *path, const void *bytes, size_t n)
{
    static volatile LONG serial;
    size_t cap = wcslen(path) + 64;
    wchar_t *temp = malloc(cap * sizeof *temp);
    if (!temp) return 0;
    swprintf_s(temp, cap, L"%ls.%lu-%ld.tmp", path, GetCurrentProcessId(), InterlockedIncrement(&serial));
    HANDLE file = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) { free(temp); return 0; }
    const char *p = bytes;
    while (n) {
        DWORD chunk = (DWORD)(n > (1u << 28) ? 1u << 28 : n), written;
        if (!WriteFile(file, p, chunk, &written, NULL) || written != chunk) break;
        n -= chunk;
        p += chunk;
    }
    int ok = CloseHandle(file) && !n && MoveFileExW(temp, path, MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(temp);
    free(temp);
    return ok;
}

typedef struct xo_transaction {
    char *folder;
    char salt[SH_MB_ID_MAX + 1], model[128], hash[65], id[48];
    char previous[SH_SALT_LEN + 1];
    char *path;
    wchar_t *created[7], *dirs[5];
    sh_text_buf collision;
    unsigned files, ndirs;
    int reused, fresh, recorded, activation_failed;
} xo_transaction;

static int xo_dir(xo_transaction *tx, const char *leaf)
{
    char *name = sh_textf("%s\\%s", tx->folder, leaf);
    wchar_t *path = name ? sh_mb_wpath(name) : NULL;
    free(name);
    if (!path || tx->ndirs >= _countof(tx->dirs)) { free(path); return 0; }
    if (CreateDirectoryW(path, NULL)) {
        tx->dirs[tx->ndirs++] = path;
        return 1;
    }
    DWORD attr = GetFileAttributesW(path);
    free(path);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

/* Identical bytes are reusable even if another action has already saved the selection. */
static int xo_file(xo_transaction *tx, const char *leaf, const void *data, size_t n, const char *digest)
{
    char *name = sh_textf("%s\\%s", tx->folder, leaf);
    wchar_t *path = name ? sh_mb_wpath(name) : NULL;
    int ok = 0;
    if (!path || !data || !n || tx->files >= _countof(tx->created)) goto done;
    DWORD attrs = GetFileAttributesW(path);
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) goto done;
        char hash[65], input[65];
        unsigned long long size;
        if (!digest) { sh_mb_sha256_hex(data, n, input); digest = input; }
        ok = sh_mb_sha256_file(name, &size, hash) && size == n && !strcmp(hash, digest);
    } else if (xo_create(path, data, n)) {
        tx->created[tx->files++] = path;
        path = NULL;
        ok = 1;
    }
done:
    free(path);
    free(name);
    return ok;
}

/* Independent editor files keep existing tabs and strings untouched. */
static int xo_tile(xo_transaction *tx, const xo_mesh *m)
{
    char path[128], collision[384];
    const char *id = tx->id;
    if (!strcmp(m->collision, "box")) {
        const float *a = m->bounds.lo, *b = m->bounds.hi;
        sprintf_s(collision, sizeof collision,
                  "type = \"CLIPMODEL_BOX\"; size = { x = %.9g; y = %.9g; z = %.9g; } "
                  "offset = { x = %.9g; y = %.9g; z = %.9g; }",
                  fmax(1., b[0] - a[0]), fmax(1., b[1] - a[1]), fmax(1., b[2] - a[2]),
                  (b[0] + a[0]) * .5, (b[1] + a[1]) * .5, (b[2] + a[2]) * .5);
    } else if (tx->collision.n) {
        sprintf_s(collision, sizeof collision,
                  "type = \"CLIPMODEL_CUSTOM\"; clipModelName = \"collision/%s_%s.lwo\";", id, m->collision);
    } else strcpy_s(collision, sizeof collision, !strcmp(m->collision, "none")
                       ? "type = \"CLIPMODEL_NONE\";" : "type = \"CLIPMODEL_AUTO\";");
    char *entity = sh_textf("{\n  class = \"idProp_Coop\";\n  edit = {\n"
                            "    renderModelInfo = { model = \"meshes/%s.bmodel\"; }\n"
                            "    clipModelInfo = { %s }\n  }\n}\n", id, collision);
    static const char tab[] = "{\n  \"tabs\": {\"extracted_props\":{\"title\":\"extracted_props_category\"}}\n}\n";
    char *tile = sh_textf("{\n  \"tiles\": {\n    \"%s\": {\n      \"entity\": \"entities/%s\",\n"
                          "      \"base\": \"prop/prop_base\",\n      \"title\": \"%s_name\",\n"
                          "      \"description\": \"%s_desc\",\n"
                          "      \"icon\": \"%s\",\n"
                          "      \"tab\": \"extracted_props\"\n    }\n  }\n}\n", id, id, id, id, m->icon);
    char *key = sh_textf("{\n  \"%s_name\": ", id);
    char *tail = sh_textf(",\n  \"%s_desc\": \"A static prop extracted in Assets.\"\n}\n", id);
    sh_text_buf strings = {0};
    int ok = 0;
    if (!entity || !tile || !key || !tail) goto done;
    sh_text_append_str(&strings, key);
    sh_asset_json_string(&strings, m->label);
    sh_text_append_str(&strings, tail);
    if (strings.oom || !xo_dir(tx, "editor") || !xo_dir(tx, "editor\\strings") || !xo_dir(tx, "entities")) goto done;
    static const char category[] = "{\n  \"extracted_props_category\": \"Extracted Assets\"\n}\n";
    if (!xo_file(tx, "editor\\extracted_props.json", tab, sizeof tab - 1, NULL) ||
        !xo_file(tx, "editor\\strings\\extracted_props.json", category, sizeof category - 1, NULL)) goto done;
    sprintf_s(path, sizeof path, "entities\\%s.decl", id);
    if (!xo_file(tx, path, entity, strlen(entity), NULL)) goto done;
    sprintf_s(path, sizeof path, "editor\\%s.json", id);
    if (!xo_file(tx, path, tile, strlen(tile), NULL)) goto done;
    sprintf_s(path, sizeof path, "editor\\strings\\%s.json", id);
    ok = xo_file(tx, path, strings.p, strings.n, NULL);
done:
    free(entity); free(tile); free(key); free(tail); free(strings.p);
    return ok;
}

/* The identity is the generated salt. An unrelated folder called Extracted Assets stays untouched. */
static int xo_managed_salt(char salt[SH_SALT_LEN + 1])
{
    char *record = NULL;
    const char *root = sh_ms_root();
    int found = root ? sh_mb_record_get(root, "asset-explorer", &record) : -1;
    size_t n;
    salt[0] = 0;
    if (found > 0 && (!sh_json_decode_string(record, strlen(record), salt, SH_SALT_LEN + 1, &n) ||
                      !sh_salt_valid(salt, n))) found = -1;
    free(record);
    return found;
}

static int xo_destinations(sh_text_buf *out, char *why, size_t cap)
{
    char managed[SH_SALT_LEN + 1];
    sh_ms_list list = {0};
    modlibrary_lock();
    int ok = xo_managed_salt(managed) >= 0 && sh_ms_enumerate(&list);
    modlibrary_unlock();
    if (!ok) return sh_asset_fail(why, cap, "Could not list local mods. Check your mods folder.");
    const sh_ms_entry *folder = *managed ? sh_ms_find_salt(&list, managed, NULL) : NULL;
    int emitted = 0;
    sh_text_append_str(out, "{\"destinations\":[");
    if (!*managed || !sh_ms_disabled(managed)) {
        sh_text_append_str(out, "{\"id\":\"managed\",\"name\":");
        sh_asset_json_string(out, folder ? folder->name : XO_MOD);
        sh_text_append_str(out, "}");
        emitted++;
    }
    for (size_t i = 0; i < list.count; ++i) {
        sh_ms_entry *e = list.items + i;
        if (!sh_ms_entry_usable(e) || !strcmp(e->salt, managed) || sh_ms_disabled(e->salt)) continue;
        sh_text_append_str(out, emitted++ ? ",{\"id\":" : "{\"id\":");
        sh_asset_json_string(out, e->salt);
        sh_text_append_str(out, ",\"name\":");
        sh_asset_json_string(out, e->name);
        sh_text_append_str(out, "}");
    }
    sh_text_append_str(out, "]}");
    sh_ms_list_free(&list);
    return !out->oom;
}

static int xo_stock(void *ctx, const char *request)
{
    (void)ctx;
    return sh_modstock_exists(request);
}

static int xo_build(xo_transaction *tx, const xo_mesh *m, char *why, size_t cap)
{
    sh_mb_resolver resolver = {xo_stock, NULL};
    sh_mb_bundle bundle;
    char *cause = NULL;
    int ok = 0;
    if (!sh_mb_build(tx->folder, NULL, &resolver, &bundle))
        sh_asset_fail(why, cap, "Could not build the mod. %s", sh_mb_first_cause(&bundle));
    else if (strcmp(tx->salt, bundle.id))
        sh_asset_fail(why, cap, "The selected mod changed. Refresh your mods and try again.");
    else if (xo_cancelled(m))
        sh_asset_fail(why, cap, "Output cancelled.");
    else if (!sh_mb_write(&bundle, tx->folder, &cause))
        sh_asset_fail(why, cap, "Could not save the mod. %s", cause ? cause : "Check available disk space.");
    else {
        sh_ms_note_build(tx->folder, &bundle);
        ok = 1;
    }
    free(cause);
    sh_mb_free(&bundle);
    return ok;
}

/* Read hit pointers only while the index is pinned. The root folder distinguishes a
 * local installation from a published snapshot carrying the same asset. */
static char *xo_indexed(const xo_transaction *tx)
{
    sh_modserve_hit hit;
    char *folder = NULL;
    sh_modserve_read_begin();
    if (sh_modserve_lookup_indexed(tx->model, &hit) && hit.file_hash && !strcmp(hit.file_hash, tx->hash) &&
        hit.bundle_id && !strcmp(hit.bundle_id, tx->salt))
        folder = sh_modserve_root_dir(hit.bundle_hash);
    sh_modserve_read_end();
    return folder;
}

static int xo_commit(void *ctx)
{
    sh_modserve_prepared **prepared = ctx;
    if (sh_modscope_game_busy()) return 0;
    int changed = 0, result = sh_modserve_index_commit(*prepared, &changed);
    *prepared = NULL;
    if (changed) sh_modscope_note_changed();
    return result < 0 ? result : 1;
}

static int xo_activate(const xo_transaction *tx)
{
    sh_run_on_main_fn run = NULL;
    sh_apply_engine_get_run_on_main(&run);
    for (int i = 0; run && i < 3; ++i) {
        char *folder = xo_indexed(tx);
        if (folder) { free(folder); return 1; }
        sh_modserve_prepared *prepared = sh_modserve_index_prepare();
        if (!prepared) return 0;
        int result = 0;
        int ran = run(NULL, xo_commit, &prepared, 2000, &result);
        if (prepared) sh_modserve_index_discard(prepared);
        if (ran && result != -2) {
            if (result != 1) return 0;
            folder = xo_indexed(tx);
            if (!folder) return 0;
            free(folder);
            return 1;
        }
    }
    return 0;
}

static int xo_model_name(xo_transaction *tx)
{
    char rel[96], *request = NULL, *cause = NULL;
    sprintf_s(rel, sizeof rel, "meshes/%s.bmodel", tx->id);
    int ok = sh_ma_request(tx->salt, rel, &request, &cause);
    const char *name = ok ? sh_ma_static_model_alias(request) : NULL;
    ok = name && strcpy_s(tx->model, sizeof tx->model, name) == 0;
    free(request);
    free(cause);
    return ok;
}

static int xo_reuse(xo_transaction *tx)
{
    if (!tx->salt[0] || !xo_model_name(tx)) return 0;
    char *folder = xo_indexed(tx);
    if (!folder) return 0;
    char *path = sh_textf("%s\\meshes\\%s.bmodel", folder, tx->id);
    char sum[65];
    unsigned long long size;
    if (path && sh_mb_sha256_file(path, &size, sum) && !strcmp(sum, tx->hash)) {
        tx->folder = folder;
        tx->path = path;
        tx->reused = 1;
        return 1;
    }
    free(path);
    free(folder);
    return 0;
}

/* Save just the new file and rebuild just its destination. A repeat placement can
 * reuse the indexed immutable file without enumerating, scanning or writing mods. */
static int xo_save_locked(xo_transaction *tx, const xo_mesh *m, const sh_text_buf *data, const char *op,
                          char *why, size_t cap)
{
    char *cause = NULL;
    sh_ms_list list = {0};
    int managed = !strcmp(m->dest, "managed"), create = !strcmp(m->dest, "new");
    int tile = !strcmp(op, "toybox");
    if (managed) {
        if (xo_managed_salt(tx->salt) < 0)
            return sh_asset_fail(why, cap, "Could not read the Extracted Assets identity. Check your mods folder.");
        strcpy_s(tx->previous, sizeof tx->previous, tx->salt);
    } else if (create) {
        if (!m->new_mod[0]) return sh_asset_fail(why, cap, "Enter a name for the new mod.");
    } else if (sh_salt_valid(m->dest, strlen(m->dest))) strcpy_s(tx->salt, sizeof tx->salt, m->dest);
    else return sh_asset_fail(why, cap, "Choose a local mod first.");
    if (*tx->salt && sh_ms_disabled(tx->salt))
        return sh_asset_fail(why, cap, "Choose another destination or enable this mod in the Mods tab.");
    char slug[64];
    const char *leaf = strrchr(m->first->material, '/');
    xo_slug(slug, leaf ? leaf + 1 : m->first->material);
    sprintf_s(tx->id, sizeof tx->id, "%.16s_%.24s", slug, tx->hash);
    if (!tile && !tx->collision.n && xo_reuse(tx)) return 1;

    if (tx->salt[0]) {
        if (!sh_ms_enumerate(&list)) return sh_asset_fail(why, cap, "Could not read your mods folder.");
        const sh_ms_entry *entry = sh_ms_find_salt(&list, tx->salt, NULL);
        if (entry && sh_ms_entry_usable(entry)) tx->folder = _strdup(entry->folder);
        int absent = !entry;
        for (size_t i = 0; i < list.count; ++i) if (!strcmp(list.items[i].salt, tx->salt)) absent = 0;
        sh_ms_list_free(&list);
        if (!tx->folder && (!absent || !managed))
            return sh_asset_fail(why, cap, "The local mod is unavailable. Check its build in Mods.");
    }
    if (!tx->folder) {
        const char *name = managed ? XO_MOD : m->new_mod;
        if ((!managed && !create) || !sh_ms_new_mod(name, tx->salt, &tx->folder, &cause) || !tx->folder) {
            sh_asset_fail(why, cap, "Could not create the mod. %s", cause ? cause : "Check your mods folder.");
            free(cause);
            return 0;
        }
        tx->fresh = 1;
    }
    if (tx->fresh && managed) {
        char record[16];
        sprintf_s(record, sizeof record, "\"%s\"", tx->salt);
        if (!sh_mb_record_put(sh_ms_root(), "asset-explorer", record))
            return sh_asset_fail(why, cap, "Could not save the Extracted Assets identity. Check your mods folder.");
        tx->recorded = 1;
    }
    if (xo_cancelled(m)) return sh_asset_fail(why, cap, "Output cancelled.");
    if (!xo_model_name(tx)) return sh_asset_fail(why, cap, "Could not name this prop.");
    /* Re-extracting an archived selection must not create a second copy that
     * makes the original impossible to restore. Keep recovery explicit. */
    if (!tx->fresh) {
        char *archived = sh_textf("%s\\.archived-meshes\\%s.bmodel", tx->folder, tx->id);
        wchar_t *path = archived ? sh_mb_wpath(archived) : NULL;
        free(archived);
        if (!path) return sh_asset_fail(why, cap, "Could not check the mod's archived meshes.");
        DWORD attr = GetFileAttributesW(path), err = GetLastError();
        free(path);
        if (attr != INVALID_FILE_ATTRIBUTES)
            return sh_asset_fail(why, cap, "This mesh is archived. Restore %s.bmodel in Mods > Files first.", tx->id);
        if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND)
            return sh_asset_fail(why, cap, "Could not check the mod's archived meshes. Check folder permissions.");
    }
    char rel[96];
    sprintf_s(rel, sizeof rel, "meshes\\%s.bmodel", tx->id);
    tx->path = tile ? sh_textf("%s\\editor\\%s.json", tx->folder, tx->id)
                    : sh_textf("%s\\%s", tx->folder, rel);
    if (!tx->path || !xo_dir(tx, "meshes") || !xo_file(tx, rel, data->p, data->n, tx->hash))
        return sh_asset_fail(why, cap, "Could not save this mesh. Check for a conflicting file or a locked folder.");
    if (tx->collision.n) {
        sprintf_s(rel, sizeof rel, "collision\\%s_%s.bcm", tx->id, m->collision);
        if (!xo_dir(tx, "collision") || !xo_file(tx, rel, tx->collision.p, tx->collision.n, NULL))
            return sh_asset_fail(why, cap, "Could not save the collision model.");
    }
    if (tile && !xo_tile(tx, m))
        return sh_asset_fail(why, cap, "Could not add the Toybox entry. Check for an edited tile or a locked folder.");
    tx->reused = !tx->files;
    return !tx->files || xo_build(tx, m, why, cap);
}

static void xo_rollback(xo_transaction *tx, int ok);

static int xo_save(xo_transaction *tx, const xo_mesh *m, const sh_text_buf *data, const char *op,
                   char *why, size_t cap)
{
    modlibrary_lock();
    int ok = 0;
    __try {
        if (xo_cancelled(m)) sh_asset_fail(why, cap, "Output cancelled.");
        else ok = xo_save_locked(tx, m, data, op, why, cap);
    } __finally {
        xo_rollback(tx, ok);
        modlibrary_unlock();
    }
    /* Save and Toybox writes also change the library without activating a mod. Wake the existing Mods watcher. */
    if (ok && !tx->reused) sh_modscope_note_changed();
    /* A successful save survives failed placement. Return its salt so a retry uses the same mod. */
    if (ok && !strcmp(op, "place")) tx->activation_failed = xo_cancelled(m) || !xo_activate(tx);
    return ok;
}

static void xo_rollback(xo_transaction *tx, int ok)
{
    while (tx->files) {
        wchar_t *p = tx->created[--tx->files];
        if (!ok) DeleteFileW(p);
        free(p);
    }
    while (tx->ndirs) {
        wchar_t *p = tx->dirs[--tx->ndirs];
        if (!ok) RemoveDirectoryW(p);
        free(p);
    }
    if (!ok && tx->fresh) {
        char *path = sh_textf("%s\\mod.json", tx->folder);
        wchar_t *desc = path ? sh_mb_wpath(path) : NULL;
        wchar_t *dir = sh_mb_wpath(tx->folder);
        if (desc) DeleteFileW(desc);
        if (dir) RemoveDirectoryW(dir);
        free(path); free(desc); free(dir);
        if (tx->recorded) {
            char record[16];
            sprintf_s(record, sizeof record, "\"%s\"", tx->previous);
            sh_mb_record_put(sh_ms_root(), "asset-explorer", tx->previous[0] ? record : NULL);
        }
    }
}

static int xo_export(xo_transaction *tx, const xo_mesh *m, const sh_text_buf *data, const sh_asset_request *req,
                     const char *op, char *why, size_t cap)
{
    const char *root = req->export_dir;
    if (!root || !root[0]) return sh_asset_fail(why, cap, "Choose an export folder.");
    char slug[64], leaf[96];
    xo_slug(slug, m->label);
    if (strcmp(op, "bmodel")) {
        sprintf_s(leaf, sizeof leaf, "%s_%s", slug, op);
        tx->path = sh_textf("%s\\%s\\%s.%s", root, leaf, leaf, op);
        return tx->path && xo_interchange(m, req->kind, !strcmp(op, "glb"), root, leaf, why, cap);
    }
    sprintf_s(leaf, sizeof leaf, "%s_%.12s.bmodel", slug, tx->hash);
    tx->folder = _strdup(root);
    tx->path = sh_textf("%s\\%s", root, leaf);
    if (!tx->folder || !tx->path || !xo_file(tx, leaf, data->p, data->n, tx->hash))
        return sh_asset_fail(why, cap, "Could not save this model. Choose a writable folder without conflicting files.");
    tx->reused = !tx->files;
    if (tx->files) free(tx->created[0]);
    return 1;
}

static const char *xo_display_path(const char *path)
{
    return !strncmp(path, "\\\\?\\", 4) && path[4] && path[5] == ':' ? path + 4 : path;
}

static int xo_result(const xo_transaction *tx, const xo_mesh *m, sh_text_buf *out)
{
    const float *lo = m->bounds.lo, *hi = m->bounds.hi;
    char stats[384];
    sprintf_s(stats, sizeof stats, "{\"triangles\":%u,\"min\":[%.9g,%.9g,%.9g],\"max\":[%.9g,%.9g,%.9g],"
              "\"reused\":%s,\"label\":", m->ni / 3, lo[0], lo[1], lo[2], hi[0], hi[1], hi[2],
              tx->reused ? "true" : "false");
    sh_text_append_str(out, stats);
    sh_asset_json_string(out, m->label);
    sh_text_append_str(out, ",\"path\":");
    sh_asset_json_string(out, xo_display_path(tx->path));
    if (tx->model[0]) {
        const char *folder = xo_display_path(tx->folder);
        const char *root = sh_ms_root();
        if (root) root = xo_display_path(root);
        size_t n = root ? strlen(root) : 0;
        const char *name = n && !_strnicmp(folder, root, n) && folder[n] == '\\' ? folder + n + 1 : folder;
        sh_text_append_str(out, ",\"model\":");
        sh_asset_json_string(out, tx->model);
        if (tx->collision.n) {
            char clip[160];
            sprintf_s(clip, sizeof clip, "md6/mods/%s/%s_%s.lwo", tx->salt, tx->id, m->collision);
            sh_text_append_str(out, ",\"clipModel\":");
            sh_asset_json_string(out, clip);
        }
        sh_text_append_str(out, ",\"folder\":");
        sh_asset_json_string(out, folder);
        sh_text_append_str(out, ",\"modName\":");
        sh_asset_json_string(out, name);
        if (tx->fresh) sh_text_append_str(out, ",\"createdMod\":true");
        if (tx->activation_failed) sh_text_append_str(out, ",\"activationFailed\":true");
        sh_text_append_str(out, ",\"salt\":");
        sh_asset_json_string(out, tx->salt);
    }
    sh_text_append_str(out, "}");
    return !out->oom;
}

/* Binary names are consumed literally. Resolve authored material names once, before hashing. */
static int xo_bind_materials(xo_mesh *m, char *why, size_t cap)
{
    for (xo_draw *d = m->first; d; d = d->next) {
        if (sh_asset_has(SH_ASSET_MATERIAL, d->material)) continue;
        if (sh_salt_valid(m->dest, strlen(m->dest)) && sh_path_after_prefix(d->material, "materials/")) {
            char *name = sh_ma_engine_name(m->dest, d->material, strlen(d->material));
            char *request = name ? sh_textf("generated/decls/material/%s.decl", name) : NULL;
            int known = request && strlen(name) < sizeof d->material && sh_modserve_lookup_indexed(request, NULL);
            if (known) strcpy_s(d->material, sizeof d->material, name);
            free(name);
            free(request);
            if (known) continue;
        }
        return sh_asset_fail(why, cap, "Could not resolve %.160s. Assign a material before saving.", d->material);
    }
    return 1;
}

int sh_explorer_output(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    char op[20];
    if (!xo_string(req, "op", "", op, sizeof op))
        return sh_asset_fail(why, why_cap, "Choose what to do with this selection.");
    if (!strcmp(op, "destinations")) return xo_destinations(out, why, why_cap);
    int mod = !strcmp(op, "place") || !strcmp(op, "save") || !strcmp(op, "toybox");
    int binary = mod || !strcmp(op, "bmodel");
    if (!binary && strcmp(op, "glb") && strcmp(op, "obj"))
        return sh_asset_fail(why, why_cap, "Choose a supported export format.");
    xo_mesh m = {0};
    xo_transaction tx = {0};
    sh_text_buf data = {0};
    int ok = 0;
    m.cancelled = req->cancelled;
    if (!xo_options(&m, req) || strpbrk(m.label, "\r\n\t")) {
        sh_asset_fail(why, why_cap, "Check the prop name, pivot, rotation and scale.");
        goto done;
    }
    if (mod && !strcmp(m.dest, "new") && !xo_new_title(&m, req)) {
        sh_asset_fail(why, why_cap, "Choose a mod name without slashes. Extracted Assets is reserved.");
        goto done;
    }
    if (!sh_explorer_faces(req, xo_face, &m, why, why_cap)) {
        if (m.error) sh_asset_fail(why, why_cap, "%s", m.error);
        goto done;
    }
    if (!xo_transform(&m)) {
        sh_asset_fail(why, why_cap, "%s", xo_cancelled(&m) ? "Output cancelled." : "Select geometry and check the scale and pivot.");
        goto done;
    }
    if (mod && !xo_bind_materials(&m, why, why_cap)) goto done;
    if (binary) {
        if (!xo_encode(&m, &data)) {
            sh_asset_fail(why, why_cap, "Could not encode the selected mesh. Check available memory.");
            goto done;
        }
        sh_mb_sha256_hex(data.p, data.n, tx.hash);
    }
    if (xo_cancelled(&m)) {
        sh_asset_fail(why, why_cap, "Output cancelled.");
        goto done;
    }
    if (mod && (!strcmp(m.collision, "mesh") || !strcmp(m.collision, "hull")) &&
        !xo_collision(&m, &tx.collision)) {
        sh_asset_fail(why, why_cap, "%s", xo_cancelled(&m) ? "Output cancelled." : "Could not build the collision model.");
        goto done;
    }
    ok = mod ? xo_save(&tx, &m, &data, op, why, why_cap)
             : xo_export(&tx, &m, &data, req, op, why, why_cap);
    if (ok) ok = xo_result(&tx, &m, out);
done:
    xo_free(&m);
    free(tx.collision.p);
    free(tx.folder);
    free(tx.path);
    free(data.p);
    return ok;
}
#endif
