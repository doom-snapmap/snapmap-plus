/* sdk_archetypes.c -- Data-driven Snapmap+ entityDef Archetype Registry & Compiler (sdk_archetypes.h).
 * Pure text compiler: maps concise author fields via sdk_archetype_defs.inc into a hierarchical DOOM
 * `edit` tree, merges raw `edit { ... }` escape-hatch blocks cleanly, and emits optional SnapMap
 * Toybox `snapEditorEntityDef` rows through sdk_register. */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdk_archetypes.h"
#include "sdk.h"
#include "sdkparse.h"
#include "sdkvalues.h"
#include "modlook.h"
#include "sha256.h"

#include "sdk_archetype_defs.inc"

#define ARCH_COUNT (sizeof(k_sdk_archetypes) / sizeof(k_sdk_archetypes[0]))

const sh_sdk_archetype *sh_sdk_archetype_find(const char *name)
{
    size_t i;
    if (!name || !name[0]) return NULL;
    for (i = 0; i < ARCH_COUNT; i++)
        if (!_stricmp(k_sdk_archetypes[i].name, name)) return &k_sdk_archetypes[i];
    return NULL;
}

size_t sh_sdk_archetype_count(void)
{
    return ARCH_COUNT;
}

const sh_sdk_archetype *sh_sdk_archetype_at(size_t index)
{
    return index < ARCH_COUNT ? &k_sdk_archetypes[index] : NULL;
}

/* ---------------- Hierarchical DOOM `edit` tree ---------------- */

typedef struct arch_node {
    char             *key;
    int               is_block;
    char             *val;       /* formatted DOOM scalar literal (already quoted if string) */
    struct arch_node **kids;
    size_t            count;
    size_t            cap;
} arch_node;

static void node_free(arch_node *n)
{
    size_t i;
    if (!n) return;
    free(n->key);
    free(n->val);
    for (i = 0; i < n->count; i++) node_free(n->kids[i]);
    free(n->kids);
    free(n);
}

static arch_node *node_new(const char *key, int is_block)
{
    arch_node *n = (arch_node *)calloc(1, sizeof *n);
    if (!n) return NULL;
    if (key) {
        n->key = _strdup(key);
        if (!n->key) { free(n); return NULL; }
    }
    n->is_block = is_block;
    return n;
}

static arch_node *node_find_child(arch_node *parent, const char *key, size_t klen)
{
    size_t i;
    if (!parent || !parent->is_block) return NULL;
    for (i = 0; i < parent->count; i++) {
        if (strlen(parent->kids[i]->key) == klen && !_strnicmp(parent->kids[i]->key, key, klen))
            return parent->kids[i];
    }
    return NULL;
}

static arch_node *node_ensure_child(arch_node *parent, const char *key, size_t klen, int want_block)
{
    arch_node *c = node_find_child(parent, key, klen);
    if (c) {
        if (want_block && !c->is_block) {
            free(c->val);
            c->val = NULL;
            c->is_block = 1;
        } else if (!want_block && c->is_block) {
            size_t i;
            for (i = 0; i < c->count; i++) node_free(c->kids[i]);
            free(c->kids);
            c->kids = NULL;
            c->count = c->cap = 0;
            c->is_block = 0;
        }
        return c;
    }
    if (parent->count == parent->cap) {
        size_t nc = parent->cap ? parent->cap * 2 : 8;
        arch_node **grown = (arch_node **)realloc(parent->kids, nc * sizeof *grown);
        if (!grown) return NULL;
        parent->kids = grown;
        parent->cap = nc;
    }
    {
        char *kcopy = (char *)malloc(klen + 1);
        if (!kcopy) return NULL;
        memcpy(kcopy, key, klen);
        kcopy[klen] = 0;
        c = node_new(kcopy, want_block);
        free(kcopy);
        if (!c) return NULL;
        parent->kids[parent->count++] = c;
        return c;
    }
}

static int node_set_scalar_path(arch_node *root, const char *path, const char *formatted_val)
{
    const char *p = path;
    arch_node *cur = root;
    while (p && *p) {
        const char *dot = strchr(p, '.');
        if (dot) {
            cur = node_ensure_child(cur, p, (size_t)(dot - p), 1);
            if (!cur) return 0;
            p = dot + 1;
        } else {
            arch_node *leaf = node_ensure_child(cur, p, strlen(p), 0);
            char *vcopy;
            if (!leaf) return 0;
            vcopy = _strdup(formatted_val);
            if (!vcopy) return 0;
            free(leaf->val);
            leaf->val = vcopy;
            return 1;
        }
    }
    return 1;
}

static int node_set_quoted_path(arch_node *root, const char *path, const char *raw_str)
{
    sdk_buf q = { 0 };
    const char *s;
    int ok;
    sdk_printf(&q, "\"");
    for (s = raw_str ? raw_str : ""; *s; s++) {
        if (*s == '"' || *s == '\\') sdk_printf(&q, "\\%c", *s);
        else if (*s != '\r' && *s != '\n') sdk_printf(&q, "%c", *s);
    }
    sdk_printf(&q, "\"");
    if (q.oom || !q.p) { free(q.p); return 0; }
    ok = node_set_scalar_path(root, path, q.p);
    free(q.p);
    return ok;
}

static int node_set_vec3_path(arch_node *root, const char *path, double x, double y, double z)
{
    char sx[32], sy[32], sz[32];
    char sub[192];
    sdk_fmt(sx, sizeof sx, x);
    sdk_fmt(sy, sizeof sy, y);
    sdk_fmt(sz, sizeof sz, z);
    snprintf(sub, sizeof sub, "%s.x", path); if (!node_set_scalar_path(root, sub, sx)) return 0;
    snprintf(sub, sizeof sub, "%s.y", path); if (!node_set_scalar_path(root, sub, sy)) return 0;
    snprintf(sub, sizeof sub, "%s.z", path); if (!node_set_scalar_path(root, sub, sz)) return 0;
    return 1;
}

static int node_set_color_path(arch_node *root, const char *path, double r, double g, double b, double a)
{
    char sr[32], sg[32], sb[32], sa[32];
    char sub[192];
    sdk_fmt(sr, sizeof sr, r);
    sdk_fmt(sg, sizeof sg, g);
    sdk_fmt(sb, sizeof sb, b);
    sdk_fmt(sa, sizeof sa, a);
    snprintf(sub, sizeof sub, "%s.r", path); if (!node_set_scalar_path(root, sub, sr)) return 0;
    snprintf(sub, sizeof sub, "%s.g", path); if (!node_set_scalar_path(root, sub, sg)) return 0;
    snprintf(sub, sizeof sub, "%s.b", path); if (!node_set_scalar_path(root, sub, sb)) return 0;
    snprintf(sub, sizeof sub, "%s.a", path); if (!node_set_scalar_path(root, sub, sa)) return 0;
    return 1;
}

static void emit_tabs(sdk_buf *out, int depth)
{
    int i;
    for (i = 0; i < depth; i++) sdk_printf(out, "\t");
}

static void node_emit_children(const arch_node *parent, sdk_buf *out, int depth)
{
    size_t i;
    for (i = 0; i < parent->count; i++) {
        const arch_node *c = parent->kids[i];
        emit_tabs(out, depth);
        if (c->is_block) {
            sdk_printf(out, "%s = {\n", c->key);
            node_emit_children(c, out, depth + 1);
            emit_tabs(out, depth);
            sdk_printf(out, "}\n");
        } else {
            sdk_printf(out, "%s = %s;\n", c->key, c->val ? c->val : "\"\"");
        }
    }
}

/* ---------------- Raw `edit { ... }` extraction & deep merge ---------------- */

typedef struct raw_edit_slice {
    const char *body;
    size_t      len;
    size_t      line;
} raw_edit_slice;

static int is_ident_char(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

/* Strips top-level `edit { ... }` (or `edit = { ... }`) blocks from `text` into `cleaned` (replacing
 * removed bytes with spaces while keeping '\n' intact so sdk_parse line numbers stay exact).
 * Returns 1 on success, 0 on syntax error (`why` set), -1 on OOM. */
static int extract_edit_blocks(const char *path, const char *text, size_t len,
                               char **cleaned_out, raw_edit_slice **slices_out, size_t *nslices_out,
                               char *why, size_t why_len)
{
    char *clean = (char *)malloc(len + 1);
    raw_edit_slice *slices = NULL;
    size_t nslices = 0, cap = 0;
    size_t i = 0, line = 1;
    int depth = 0;
    const char *base = path ? path : "";
    const char *s;
    for (s = base; *s; s++) if (*s == '/' || *s == '\\') base = s + 1;

    if (!clean) return -1;
    memcpy(clean, text, len);
    clean[len] = 0;

    while (i < len) {
        char c = text[i];
        if (c == '\n') { line++; i++; continue; }
        if (c == '/' && i + 1 < len && text[i + 1] == '/') {
            while (i < len && text[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < len && text[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(text[i] == '*' && text[i + 1] == '/')) {
                if (text[i] == '\n') line++;
                i++;
            }
            i = (i + 2 <= len) ? i + 2 : len;
            continue;
        }
        if (c == '"') {
            i++;
            while (i < len && text[i] != '"' && text[i] != '\n') i++;
            if (i < len && text[i] == '"') i++;
            continue;
        }
        if (c == '{') { depth++; i++; continue; }
        if (c == '}') { if (depth > 0) depth--; i++; continue; }

        /* Top-level `edit` keyword inside root `{ ... }` */
        if (depth == 1 && i + 4 <= len && !_strnicmp(text + i, "edit", 4) &&
            (i == 0 || !is_ident_char(text[i - 1])) &&
            (i + 4 == len || !is_ident_char(text[i + 4]))) {
            size_t start = i, start_line = line, j = i + 4, open_line = line;
            /* Skip blanks/comments and optional '=' */
            for (;;) {
                while (j < len && (text[j] == ' ' || text[j] == '\t' || text[j] == '\r' || text[j] == '\n')) {
                    if (text[j] == '\n') open_line++;
                    j++;
                }
                if (j + 1 < len && text[j] == '/' && text[j + 1] == '/') {
                    while (j < len && text[j] != '\n') j++;
                    continue;
                }
                if (j < len && text[j] == '=') { j++; continue; }
                break;
            }
            if (j < len && text[j] == '{') {
                size_t body_start = j + 1, body_line = open_line, k = j + 1;
                int bdepth = 1;
                size_t end_line = open_line;
                while (k < len && bdepth > 0) {
                    char bc = text[k];
                    if (bc == '\n') { end_line++; k++; continue; }
                    if (bc == '/' && k + 1 < len && text[k + 1] == '/') {
                        while (k < len && text[k] != '\n') k++;
                        continue;
                    }
                    if (bc == '/' && k + 1 < len && text[k + 1] == '*') {
                        k += 2;
                        while (k + 1 < len && !(text[k] == '*' && text[k + 1] == '/')) {
                            if (text[k] == '\n') end_line++;
                            k++;
                        }
                        k = (k + 2 <= len) ? k + 2 : len;
                        continue;
                    }
                    if (bc == '"') {
                        k++;
                        while (k < len && text[k] != '"' && text[k] != '\n') {
                            if (text[k] == '\\' && k + 1 < len) k++;
                            k++;
                        }
                        if (k < len && text[k] == '"') k++;
                        continue;
                    }
                    if (bc == '{') bdepth++;
                    else if (bc == '}') bdepth--;
                    k++;
                }
                if (bdepth != 0) {
                    if (why && why_len)
                        snprintf(why, why_len, "%s line %u: an 'edit {' block here is never closed; add the '}' that ends it.",
                                 base, (unsigned)start_line);
                    free(clean);
                    free(slices);
                    return 0;
                }
                if (nslices == cap) {
                    size_t ncap = cap ? cap * 2 : 4;
                    raw_edit_slice *grown = (raw_edit_slice *)realloc(slices, ncap * sizeof *grown);
                    if (!grown) { free(clean); free(slices); return -1; }
                    slices = grown;
                    cap = ncap;
                }
                slices[nslices].body = text + body_start;
                slices[nslices].len = (k - 1) - body_start;
                slices[nslices].line = body_line;
                nslices++;
                /* Optional trailing ';' after '}' */
                if (k < len && text[k] == ';') k++;
                /* Blank out span in `clean`, preserving '\n' */
                for (; start < k; start++) if (clean[start] != '\n') clean[start] = ' ';
                i = k;
                line = end_line;
                continue;
            }
        }
        i++;
    }

    *cleaned_out = clean;
    *slices_out = slices;
    *nslices_out = nslices;
    return 1;
}

typedef struct raw_lx {
    const char *t;
    size_t      len;
    size_t      pos;
    size_t      line;
    const char *file;
    char       *why;
    size_t      why_len;
    int         oom;
} raw_lx;

static void rlx_space(raw_lx *x)
{
    while (x->pos < x->len) {
        char c = x->t[x->pos];
        if (c == '\n') { x->line++; x->pos++; continue; }
        if (c == ' ' || c == '\t' || c == '\r' || c == ';' || c == ',') { x->pos++; continue; }
        if (c == '/' && x->pos + 1 < x->len && x->t[x->pos + 1] == '/') {
            while (x->pos < x->len && x->t[x->pos] != '\n') x->pos++;
            continue;
        }
        if (c == '/' && x->pos + 1 < x->len && x->t[x->pos + 1] == '*') {
            x->pos += 2;
            while (x->pos + 1 < x->len && !(x->t[x->pos] == '*' && x->t[x->pos + 1] == '/')) {
                if (x->t[x->pos] == '\n') x->line++;
                x->pos++;
            }
            x->pos = (x->pos + 2 <= x->len) ? x->pos + 2 : x->len;
            continue;
        }
        break;
    }
}

static int rlx_key_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '[' || c == ']' || c == '.' || c == '-';
}

static int is_numeric_literal(const char *s, size_t n)
{
    char tmp[64];
    char *end = NULL;
    if (!n || n >= sizeof tmp) return 0;
    if (!(isdigit((unsigned char)s[0]) || s[0] == '-' || s[0] == '+' || s[0] == '.')) return 0;
    memcpy(tmp, s, n);
    tmp[n] = 0;
    (void)strtod(tmp, &end);
    return end && end != tmp && *end == 0;
}

static int merge_raw_edit_body(raw_lx *x, arch_node *parent, int nested)
{
    for (;;) {
        size_t ks, ke, key_line;
        rlx_space(x);
        if (x->pos >= x->len) {
            if (nested) {
                if (x->why && x->why_len)
                    snprintf(x->why, x->why_len, "%s line %u: an 'edit' sub-block is never closed; add '}'.",
                             x->file, (unsigned)x->line);
                return 0;
            }
            return 1;
        }
        if (x->t[x->pos] == '}') {
            x->pos++;
            return 1;
        }
        ks = x->pos;
        key_line = x->line;
        while (x->pos < x->len && rlx_key_char(x->t[x->pos])) x->pos++;
        ke = x->pos;
        if (ke == ks) {
            if (x->why && x->why_len)
                snprintf(x->why, x->why_len, "%s line %u: unexpected '%c' inside 'edit' block.",
                         x->file, (unsigned)x->line, x->t[x->pos]);
            return 0;
        }
        /* Skip inline spaces and optional '=' */
        while (x->pos < x->len && (x->t[x->pos] == ' ' || x->t[x->pos] == '\t' || x->t[x->pos] == '\r')) x->pos++;
        if (x->pos < x->len && x->t[x->pos] == '=') {
            x->pos++;
            while (x->pos < x->len && (x->t[x->pos] == ' ' || x->t[x->pos] == '\t' || x->t[x->pos] == '\r' || x->t[x->pos] == '\n')) {
                if (x->t[x->pos] == '\n') x->line++;
                x->pos++;
            }
        }
        if (x->pos >= x->len) {
            if (x->why && x->why_len)
                snprintf(x->why, x->why_len, "%s line %u: missing value in 'edit' block.",
                         x->file, (unsigned)key_line);
            return 0;
        }
        if (x->t[x->pos] == '{') {
            arch_node *sub = node_ensure_child(parent, x->t + ks, ke - ks, 1);
            if (!sub) { x->oom = 1; return 0; }
            x->pos++;
            if (!merge_raw_edit_body(x, sub, 1)) return 0;
            continue;
        }
        /* Scalar value: quoted string, native("..."), tuple (...), or bare token */
        if (x->t[x->pos] == '"') {
            size_t vs = x->pos++;
            char *lit;
            arch_node *leaf;
            while (x->pos < x->len && x->t[x->pos] != '"' && x->t[x->pos] != '\n') {
                if (x->t[x->pos] == '\\' && x->pos + 1 < x->len) x->pos++;
                x->pos++;
            }
            if (x->pos >= x->len || x->t[x->pos] != '"') {
                if (x->why && x->why_len)
                    snprintf(x->why, x->why_len, "%s line %u: unclosed quote inside 'edit' block.",
                             x->file, (unsigned)key_line);
                return 0;
            }
            x->pos++;
            lit = (char *)malloc((x->pos - vs) + 1);
            if (!lit) { x->oom = 1; return 0; }
            memcpy(lit, x->t + vs, x->pos - vs);
            lit[x->pos - vs] = 0;
            leaf = node_ensure_child(parent, x->t + ks, ke - ks, 0);
            if (!leaf) { free(lit); x->oom = 1; return 0; }
            free(leaf->val);
            leaf->val = lit;
        } else if (x->t[x->pos] == '(') {
            size_t vs = x->pos++;
            char *lit;
            arch_node *leaf;
            while (x->pos < x->len && x->t[x->pos] != ')' && x->t[x->pos] != '\n') x->pos++;
            if (x->pos >= x->len || x->t[x->pos] != ')') {
                if (x->why && x->why_len)
                    snprintf(x->why, x->why_len, "%s line %u: unclosed '(' inside 'edit' block.",
                             x->file, (unsigned)key_line);
                return 0;
            }
            x->pos++;
            lit = (char *)malloc((x->pos - vs) + 1);
            if (!lit) { x->oom = 1; return 0; }
            memcpy(lit, x->t + vs, x->pos - vs);
            lit[x->pos - vs] = 0;
            leaf = node_ensure_child(parent, x->t + ks, ke - ks, 0);
            if (!leaf) { free(lit); x->oom = 1; return 0; }
            free(leaf->val);
            leaf->val = lit;
        } else {
            size_t vs = x->pos, ve;
            /* Check native("...") */
            if (x->pos + 7 < x->len && !_strnicmp(x->t + x->pos, "native(", 7)) {
                size_t q = x->pos + 7;
                while (q < x->len && (x->t[q] == ' ' || x->t[q] == '\t')) q++;
                if (q < x->len && x->t[q] == '"') {
                    size_t qs = ++q;
                    while (q < x->len && x->t[q] != '"' && x->t[q] != '\n') q++;
                    if (q < x->len && x->t[q] == '"') {
                        size_t qe = q++;
                        while (q < x->len && (x->t[q] == ' ' || x->t[q] == '\t')) q++;
                        if (q < x->len && x->t[q] == ')') {
                            char keybuf[128], valbuf[256];
                            size_t kl = (ke - ks < sizeof keybuf - 1) ? ke - ks : sizeof keybuf - 1;
                            size_t vl = (qe - qs < sizeof valbuf - 1) ? qe - qs : sizeof valbuf - 1;
                            memcpy(keybuf, x->t + ks, kl); keybuf[kl] = 0;
                            memcpy(valbuf, x->t + qs, vl); valbuf[vl] = 0;
                            x->pos = q + 1;
                            if (!node_set_quoted_path(parent, keybuf, valbuf)) { x->oom = 1; return 0; }
                            continue;
                        }
                    }
                }
            }
            while (x->pos < x->len && x->t[x->pos] != ';' && x->t[x->pos] != '\n' &&
                   x->t[x->pos] != '\r' && x->t[x->pos] != '}' && x->t[x->pos] != ',' &&
                   x->t[x->pos] != ' ' && x->t[x->pos] != '\t')
                x->pos++;
            ve = x->pos;
            if (ve == vs) {
                if (x->why && x->why_len)
                    snprintf(x->why, x->why_len, "%s line %u: missing value in 'edit' block.",
                             x->file, (unsigned)key_line);
                return 0;
            }
            {
                const char *vp = x->t + vs;
                size_t vn = ve - vs;
                arch_node *leaf = node_ensure_child(parent, x->t + ks, ke - ks, 0);
                if (!leaf) { x->oom = 1; return 0; }
                if ((vn == 4 && !_strnicmp(vp, "true", 4)) || (vn == 3 && !_strnicmp(vp, "yes", 3))) {
                    free(leaf->val); leaf->val = _strdup("true");
                } else if ((vn == 5 && !_strnicmp(vp, "false", 5)) || (vn == 2 && !_strnicmp(vp, "no", 2))) {
                    free(leaf->val); leaf->val = _strdup("false");
                } else if (vn == 4 && !_strnicmp(vp, "NULL", 4)) {
                    free(leaf->val); leaf->val = _strdup("NULL");
                } else if (is_numeric_literal(vp, vn)) {
                    char *num = (char *)malloc(vn + 1);
                    if (!num) { x->oom = 1; return 0; }
                    memcpy(num, vp, vn); num[vn] = 0;
                    free(leaf->val); leaf->val = num;
                } else {
                    char *lit = (char *)malloc(vn + 3);
                    if (!lit) { x->oom = 1; return 0; }
                    lit[0] = '"'; memcpy(lit + 1, vp, vn); lit[vn + 1] = '"'; lit[vn + 2] = 0;
                    free(leaf->val); leaf->val = lit;
                }
                if (!leaf->val) { x->oom = 1; return 0; }
            }
        }
    }
}

/* ---------------- Field parsing & default population ---------------- */

static void append_need(sdk_buf *nb, const char *type, const char *name)
{
    if (nb && type && name && name[0]) sdk_printf(nb, "%s %s\n", type, name);
}

static int apply_field_default(arch_node *root, const sh_sdk_archetype_field *f)
{
    const char *dv = f->default_val;
    if (!dv || !f->decl_path) return 1;
    switch (f->type) {
    case SH_ARCH_FT_STRING:
    case SH_ARCH_FT_DECL:
        if (!node_set_quoted_path(root, f->decl_path, dv)) return 0;
        if (f->decl_path2 && !node_set_quoted_path(root, f->decl_path2, dv)) return 0;
        return 1;
    case SH_ARCH_FT_NUMBER:
    case SH_ARCH_FT_INT:
    case SH_ARCH_FT_BOOL:
        if (!node_set_scalar_path(root, f->decl_path, dv)) return 0;
        if (f->decl_path2 && !node_set_scalar_path(root, f->decl_path2, dv)) return 0;
        return 1;
    case SH_ARCH_FT_VEC3: {
        double x = 0, y = 0, z = 0;
        int n = sscanf_s(dv, "%lf %lf %lf", &x, &y, &z);
        if (n == 1) { y = x; z = x; }
        if (!node_set_vec3_path(root, f->decl_path, x, y, z)) return 0;
        if (f->decl_path2 && !node_set_vec3_path(root, f->decl_path2, x, y, z)) return 0;
        return 1;
    }
    case SH_ARCH_FT_COLOR: {
        double r = 1, g = 1, b = 1, a = 1;
        (void)sscanf_s(dv, "%lf %lf %lf %lf", &r, &g, &b, &a);
        if (!node_set_color_path(root, f->decl_path, r, g, b, a)) return 0;
        if (f->decl_path2 && !node_set_color_path(root, f->decl_path2, r, g, b, a)) return 0;
        return 1;
    }
    }
    return 1;
}

static int read_bool_atom(const sdk_item *it, int *out, const sdk_doc *d, char *why, size_t why_len)
{
    char w[64];
    sdk_text(&it->atoms[0], w, sizeof w);
    if (it->count == 2 && (sdk_is(&it->atoms[1], "yes") || sdk_is(&it->atoms[1], "true"))) { *out = 1; return 1; }
    if (it->count == 2 && (sdk_is(&it->atoms[1], "no") || sdk_is(&it->atoms[1], "false"))) { *out = 0; return 1; }
    sdk_say(why, why_len, d, it->line, "'%s' takes yes or no (or true/false).", w);
    return 0;
}

static int read_numbers_from_item(const sdk_item *it, double *vals, int min_n, int max_n)
{
    if (it->count == 2) {
        int n = sdk_numbers(&it->atoms[1], vals, max_n);
        if (n >= min_n && n <= max_n) return n;
        return 0;
    }
    if ((int)(it->count - 1) >= min_n && (int)(it->count - 1) <= max_n) {
        size_t i;
        for (i = 1; i < it->count; i++) {
            if (it->atoms[i].kind != SDK_A_NUMBER) return 0;
            vals[i - 1] = it->atoms[i].num;
        }
        return (int)(it->count - 1);
    }
    return 0;
}

/* ---------------- Toybox (`snapEditorEntityDef`) emitter ---------------- */

/* `key = "<text>";` at two tabs, the text as a decl string: a quote or backslash escaped, line breaks dropped. */
static void emit_text_field(sdk_buf *b, const char *key, const char *text)
{
    const char *s;
    sdk_printf(b, "\t\t%s = \"", key);
    for (s = text; *s; s++) {
        if (*s == '"' || *s == '\\') sdk_printf(b, "\\%c", *s);
        else if (*s != '\r' && *s != '\n') sdk_printf(b, "%c", *s);
    }
    sdk_printf(b, "\";\n");
}

int sh_sdk_archetype_emit_toybox(const sh_sdk_archetype *arch, const char *entity_def_name,
                                 const char *display_name, const char *description,
                                 const char *category_override, const char *icon_override,
                                 char **out, size_t *out_len)
{
    sdk_buf b = { 0 };
    const char *cat, *icon, *meta, *place;
    if (!arch || !entity_def_name || !entity_def_name[0] || !out) return 0;
    *out = NULL;
    if (out_len) *out_len = 0;

    cat   = (category_override && category_override[0]) ? category_override : arch->toybox.category_tag;
    icon  = (icon_override && icon_override[0]) ? icon_override : arch->toybox.icon_fallback;
    meta  = arch->toybox.meta_category_tag ? arch->toybox.meta_category_tag : "#str_snapentity_metacategory_toybox";
    place = arch->toybox.placement_flags ? arch->toybox.placement_flags : "SNAP_ENTITY_PLACE_AIR";

    sdk_printf(&b, "// Snapmap+ Toybox row (%s archetype)\n{\n", arch->name);
    if (arch->toybox.sedef_inherit && arch->toybox.sedef_inherit[0])
        sdk_printf(&b, "\tinherit = \"%s\";\n", arch->toybox.sedef_inherit);
    sdk_printf(&b, "\tedit = {\n");
    if (icon && icon[0]) sdk_printf(&b, "\t\tpreviewImage = \"%s\";\n", icon);
    if (display_name && display_name[0]) emit_text_field(&b, "displayNameTag", display_name);
    if (description && description[0]) emit_text_field(&b, "displayDescriptionTag", description);
    sdk_printf(&b, "\t\tmetaCategoryNameTag = \"%s\";\n", meta);
    if (cat && cat[0]) sdk_printf(&b, "\t\tcategoryNameTag = \"%s\";\n", cat);
    sdk_printf(&b, "\t\tentityDef = \"%s\";\n", entity_def_name);
    sdk_printf(&b, "\t\tplacementFlags = \"%s\";\n", place);
    sdk_printf(&b, "\t}\n}\n");

    if (b.oom || !b.p) { free(b.p); return 0; }
    *out = b.p;
    if (out_len) *out_len = b.n;
    return 1;
}

/* ---------------- Main archetype compiler ---------------- */

int sh_sdk_archetypes_compile(const char *path, const char *text, size_t len, char **out, size_t *out_len,
                              char *why, size_t why_len, char **needs)
{
    char kind[64];
    const sh_sdk_archetype *arch;
    char *cleaned = NULL;
    raw_edit_slice *edit_slices = NULL;
    size_t n_edit_slices = 0, i, k;
    sdk_doc d;
    arch_node *root = NULL;
    sdk_buf outb = { 0 }, nb = { 0 };
    char inherit_def[256] = "";
    char title[128] = "", desc[512] = "", cat_override[128] = "", icon_override[256] = "";
    int toybox_on = 0, solid_explicit = 0, is_water = 0;
    int r;

    *out = NULL;
    if (out_len) *out_len = 0;
    if (needs) *needs = NULL;
    if (why && why_len) why[0] = 0;

    if (!sdk_first_type(text, len, kind, sizeof kind)) return SH_LOOK_SAME;
    arch = sh_sdk_archetype_find(kind);
    if (!arch) return SH_LOOK_SAME;

    /* Extract raw `edit { ... }` escape-hatch blocks before strict SDK parsing. */
    r = extract_edit_blocks(path, text, len, &cleaned, &edit_slices, &n_edit_slices, why, why_len);
    if (r < 0) return SH_LOOK_OOM;
    if (r == 0) return SH_LOOK_MISTAKE;

    r = sdk_parse(path, cleaned, len, &d, why, why_len);
    if (r < 0) { free(cleaned); free(edit_slices); return SH_LOOK_OOM; }
    if (r == 0) { free(cleaned); free(edit_slices); return SH_LOOK_MISTAKE; }

    root = node_new("edit", 1);
    if (!root) { free(cleaned); free(edit_slices); sdk_doc_free(&d); return SH_LOOK_OOM; }

    snprintf(inherit_def, sizeof inherit_def, "%s", arch->base_decl ? arch->base_decl : "");
    toybox_on = arch->toybox.auto_toybox;

    /* 1. Populate archetype field defaults first. */
    for (k = 0; k < arch->field_count; k++) {
        if (!apply_field_default(root, &arch->fields[k])) goto oom;
    }

    /* 2. Apply author fields from the parsed SDK document. */
    for (i = 1; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        const sh_sdk_archetype_field *f = NULL;
        char w[64];
        if (!it->count) continue;
        sdk_text(&it->atoms[0], w, sizeof w);

        if (sdk_is(&it->atoms[0], "edit")) {
            sdk_say(why, why_len, &d, it->line, "'edit' takes a brace block, as in 'edit { key = value; }'.");
            goto mistake;
        }

        for (k = 0; k < arch->field_count; k++) {
            if (sdk_is(&it->atoms[0], arch->fields[k].name) ||
                ((arch->fields[k].flags & SH_ARCH_FF_META_TITLE) && sdk_is(&it->atoms[0], "label"))) {
                f = &arch->fields[k];
                break;
            }
        }
        if (!f) {
            const char *cand[64];
            size_t nc = 0;
            const char *near = NULL;
            for (k = 0; k < arch->field_count && nc < 63; k++) cand[nc++] = arch->fields[k].name;
            cand[nc++] = "edit";
            if (it->atoms[0].kind == SDK_A_WORD)
                near = sdk_nearest(it->atoms[0].p, it->atoms[0].n, cand, nc);
            if (near)
                sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a %s; the nearest is '%s'.",
                        w, arch->name, near);
            else
                sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a %s.", w, arch->name);
            goto mistake;
        }

        if (!_stricmp(f->name, "solid")) solid_explicit = 1;

        switch (f->type) {
        case SH_ARCH_FT_STRING:
        case SH_ARCH_FT_DECL: {
            char val[512];
            if (it->count != 2 || (it->atoms[1].kind != SDK_A_WORD && it->atoms[1].kind != SDK_A_STRING)) {
                sdk_say(why, why_len, &d, it->line, "'%s' needs one name or quoted string.", f->name);
                goto mistake;
            }
            sdk_text(&it->atoms[1], val, sizeof val);
            if (f->flags & SH_ARCH_FF_INHERIT) {
                snprintf(inherit_def, sizeof inherit_def, "%s", val);
            }
            if (f->flags & SH_ARCH_FF_META_TITLE) {
                snprintf(title, sizeof title, "%s", val);
            }
            if (f->flags & SH_ARCH_FF_META_DESC) {
                snprintf(desc, sizeof desc, "%s", val);
            }
            if (f->flags & SH_ARCH_FF_META_CATEGORY) {
                snprintf(cat_override, sizeof cat_override, "%s", val);
            }
            if (f->flags & SH_ARCH_FF_META_ICON) {
                snprintf(icon_override, sizeof icon_override, "%s", val);
            }
            if (f->decl_path) {
                if (!node_set_quoted_path(root, f->decl_path, val)) goto oom;
            }
            if (f->decl_path2) {
                if (!node_set_quoted_path(root, f->decl_path2, val)) goto oom;
            }
            if (f->need_type) append_need(&nb, f->need_type, val);
            break;
        }
        case SH_ARCH_FT_NUMBER: {
            double v;
            char nbuf[32];
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER) {
                sdk_say(why, why_len, &d, it->line, "'%s' needs one number.", f->name);
                goto mistake;
            }
            v = it->atoms[1].num;
            if ((f->flags & SH_ARCH_FF_POSITIVE) && !(v > 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'%s' needs one positive number.", f->name);
                goto mistake;
            }
            if ((f->flags & SH_ARCH_FF_NONNEG) && (v < 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'%s' cannot be negative.", f->name);
                goto mistake;
            }
            if ((f->flags & SH_ARCH_FF_RANGE) && (v < f->min_val || v > f->max_val)) {
                sdk_say(why, why_len, &d, it->line, "'%s' must be between %g and %g.",
                        f->name, f->min_val, f->max_val);
                goto mistake;
            }
            sdk_fmt(nbuf, sizeof nbuf, v);
            if (f->decl_path && !node_set_scalar_path(root, f->decl_path, nbuf)) goto oom;
            if (f->decl_path2 && !node_set_scalar_path(root, f->decl_path2, nbuf)) goto oom;
            break;
        }
        case SH_ARCH_FT_INT: {
            double v;
            char ibuf[32];
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || floor(it->atoms[1].num) != it->atoms[1].num) {
                sdk_say(why, why_len, &d, it->line, "'%s' needs one whole number.", f->name);
                goto mistake;
            }
            v = it->atoms[1].num;
            if ((f->flags & SH_ARCH_FF_POSITIVE) && !(v > 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'%s' needs one positive whole number.", f->name);
                goto mistake;
            }
            if ((f->flags & SH_ARCH_FF_NONNEG) && (v < 0.0)) {
                sdk_say(why, why_len, &d, it->line, "'%s' cannot be negative.", f->name);
                goto mistake;
            }
            if ((f->flags & SH_ARCH_FF_RANGE) && (v < f->min_val || v > f->max_val)) {
                sdk_say(why, why_len, &d, it->line, "'%s' needs an integer from %d to %d.",
                        f->name, (int)f->min_val, (int)f->max_val);
                goto mistake;
            }
            snprintf(ibuf, sizeof ibuf, "%d", (int)v);
            if (f->decl_path && !node_set_scalar_path(root, f->decl_path, ibuf)) goto oom;
            if (f->decl_path2 && !node_set_scalar_path(root, f->decl_path2, ibuf)) goto oom;
            break;
        }
        case SH_ARCH_FT_BOOL: {
            int bv = 0;
            if (!read_bool_atom(it, &bv, &d, why, why_len)) goto mistake;
            if (f->flags & SH_ARCH_FF_META_TOYBOX) {
                toybox_on = bv;
            } else if (f->flags & SH_ARCH_FF_WATER) {
                is_water = bv;
                if (bv) {
                    if (!node_set_quoted_path(root, "clipModelInfo.overrideClipMaterial", "surfaceonly/liquid")) goto oom;
                }
            } else {
                const char *lit = bv ? "true" : "false";
                if (f->decl_path && !node_set_scalar_path(root, f->decl_path, lit)) goto oom;
                if (f->decl_path2 && !node_set_scalar_path(root, f->decl_path2, lit)) goto oom;
            }
            break;
        }
        case SH_ARCH_FT_VEC3: {
            double v[3];
            int n = read_numbers_from_item(it, v, 1, 3);
            if (n != 1 && n != 3) {
                sdk_say(why, why_len, &d, it->line, "'%s' needs one number or three numbers { x, y, z }.", f->name);
                goto mistake;
            }
            if (n == 1) { v[1] = v[0]; v[2] = v[0]; }
            if ((f->flags & SH_ARCH_FF_POSITIVE) && (!(v[0] > 0) || !(v[1] > 0) || !(v[2] > 0))) {
                sdk_say(why, why_len, &d, it->line, "'%s' needs positive numbers.", f->name);
                goto mistake;
            }
            if ((f->flags & SH_ARCH_FF_NONNEG) && (v[0] < 0 || v[1] < 0 || v[2] < 0)) {
                sdk_say(why, why_len, &d, it->line, "'%s' cannot contain negative numbers.", f->name);
                goto mistake;
            }
            if (f->decl_path && !node_set_vec3_path(root, f->decl_path, v[0], v[1], v[2])) goto oom;
            if (f->decl_path2 && !node_set_vec3_path(root, f->decl_path2, v[0], v[1], v[2])) goto oom;
            break;
        }
        case SH_ARCH_FT_COLOR: {
            double v[4] = { 1, 1, 1, 1 };
            int n = read_numbers_from_item(it, v, 3, 4);
            if (n < 3 || n > 4) {
                sdk_say(why, why_len, &d, it->line, "'%s' needs { r, g, b } or { r, g, b, a }.", f->name);
                goto mistake;
            }
            if (n == 3) v[3] = 1.0;
            if (f->decl_path && !node_set_color_path(root, f->decl_path, v[0], v[1], v[2], v[3])) goto oom;
            if (f->decl_path2 && !node_set_color_path(root, f->decl_path2, v[0], v[1], v[2], v[3])) goto oom;
            break;
        }
        }
    }

    if (is_water && !solid_explicit) {
        if (!node_set_scalar_path(root, "isSolid", "false")) goto oom;
    }

    /* 3. Merge raw `edit { ... }` escape-hatch blocks on top of defaults and mapped fields. */
    for (i = 0; i < n_edit_slices; i++) {
        raw_lx rx;
        memset(&rx, 0, sizeof rx);
        rx.t = edit_slices[i].body;
        rx.len = edit_slices[i].len;
        rx.line = edit_slices[i].line;
        rx.file = d.file;
        rx.why = why;
        rx.why_len = why_len;
        if (!merge_raw_edit_body(&rx, root, 0)) {
            if (rx.oom) goto oom;
            goto mistake;
        }
    }

    /* 4. Optional Toybox `snapEditorEntityDef` registration for Level 1 zero-Lua world tiles. */
    if (toybox_on) {
        char *def_name = sh_sdk_decl_name(path);
        if (def_name && def_name[0]) {
            char *sedef = NULL;
            size_t sedef_len = 0;
            if (!sh_sdk_archetype_emit_toybox(arch, def_name, title, desc, cat_override, icon_override,
                                              &sedef, &sedef_len)) {
                free(def_name);
                goto oom;
            }
            {
                const char *reg = sdk_register("snapEditorEntityDef", sedef);
                if (reg) append_need(&nb, "snapEditorEntityDef", reg);
            }
            free(sedef);
        }
        free(def_name);
    }

    /* 5. Emit the final DOOM 2016 entityDef text. */
    sdk_printf(&outb, "// Snapmap+ %s archetype\n{\n", arch->name);
    if (inherit_def[0]) sdk_printf(&outb, "\tinherit = \"%s\";\n", inherit_def);
    if (arch->class_name && arch->class_name[0])
        sdk_printf(&outb, "\tclass = \"%s\";\n", arch->class_name);
    sdk_printf(&outb, "\tedit = {\n");
    node_emit_children(root, &outb, 2);
    sdk_printf(&outb, "\t}\n}\n");

    if (outb.oom || nb.oom) goto oom;
    *out = outb.p;
    if (out_len) *out_len = outb.n;
    if (needs && nb.n) *needs = nb.p; else free(nb.p);
    node_free(root);
    free(edit_slices);
    sdk_doc_free(&d);
    free(cleaned);
    return SH_LOOK_CHANGED;

oom:
    free(outb.p);
    free(nb.p);
    node_free(root);
    free(edit_slices);
    sdk_doc_free(&d);
    free(cleaned);
    return SH_LOOK_OOM;

mistake:
    free(outb.p);
    free(nb.p);
    node_free(root);
    free(edit_slices);
    sdk_doc_free(&d);
    free(cleaned);
    return SH_LOOK_MISTAKE;
}

void sh_sdk_archetype_row_free(sh_sdk_archetype_row *row)
{
    int i;
    if (!row) return;
    free(row->row_text);
    for (i = 0; i < 3; i++) free(row->string_texts[i]);
    memset(row, 0, sizeof *row);
}

int sh_sdk_archetype_build_toybox_row(const char *path, const char *text, size_t len,
                                      sh_sdk_archetype_row *out)
{
    char kind[64];
    const sh_sdk_archetype *arch;
    char *cleaned = NULL, *def_name = NULL;
    raw_edit_slice *edit_slices = NULL;
    size_t n_edit_slices = 0, i, k;
    sdk_doc d;
    char why[128] = "";
    char title[128] = "", desc[512] = "", cat_override[128] = "", icon_override[256] = "";
    char title_tag[128] = "", desc_tag[128] = "", cat_tag[128] = "";
    int toybox_on = 0, r;

    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!path || !text || !len) return 0;
    if (!sdk_first_type(text, len, kind, sizeof kind)) return 0;
    arch = sh_sdk_archetype_find(kind);
    if (!arch) return 0;

    r = extract_edit_blocks(path, text, len, &cleaned, &edit_slices, &n_edit_slices, why, sizeof why);
    free(edit_slices);
    if (r <= 0) { free(cleaned); return 0; }

    r = sdk_parse(path, cleaned, len, &d, why, sizeof why);
    if (r <= 0) { free(cleaned); return 0; }

    toybox_on = arch->toybox.auto_toybox;
    for (i = 1; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        const sh_sdk_archetype_field *f = NULL;
        if (!it->count) continue;
        for (k = 0; k < arch->field_count; k++) {
            if (sdk_is(&it->atoms[0], arch->fields[k].name) ||
                ((arch->fields[k].flags & SH_ARCH_FF_META_TITLE) && sdk_is(&it->atoms[0], "label"))) {
                f = &arch->fields[k];
                break;
            }
        }
        if (!f) continue;
        if (f->flags & SH_ARCH_FF_META_TOYBOX) {
            int bv = 0;
            if (read_bool_atom(it, &bv, &d, why, sizeof why)) toybox_on = bv;
        } else if ((f->flags & (SH_ARCH_FF_META_TITLE | SH_ARCH_FF_META_DESC | SH_ARCH_FF_META_CATEGORY | SH_ARCH_FF_META_ICON)) &&
                   it->count == 2 && (it->atoms[1].kind == SDK_A_WORD || it->atoms[1].kind == SDK_A_STRING)) {
            char val[512];
            sdk_text(&it->atoms[1], val, sizeof val);
            if (f->flags & SH_ARCH_FF_META_TITLE)    snprintf(title, sizeof title, "%s", val);
            if (f->flags & SH_ARCH_FF_META_DESC)     snprintf(desc, sizeof desc, "%s", val);
            if (f->flags & SH_ARCH_FF_META_CATEGORY) snprintf(cat_override, sizeof cat_override, "%s", val);
            if (f->flags & SH_ARCH_FF_META_ICON)     snprintf(icon_override, sizeof icon_override, "%s", val);
        }
    }
    sdk_doc_free(&d);
    free(cleaned);

    if (!toybox_on) return 0;
    def_name = sh_sdk_decl_name(path);
    if (!def_name || !def_name[0]) { free(def_name); return 0; }

    snprintf(out->def_name, sizeof out->def_name, "%s", def_name);
    snprintf(out->row_request, sizeof out->row_request, "generated/decls/snapeditorentitydef/%s.decl", def_name);

    {
        sh_sha256 h;
        char full[17], hex8[9];
        sh_sha256_init(&h);
        sh_sha256_update(&h, "arch\n", 5);
        sh_sha256_update(&h, def_name, strlen(def_name));
        sh_sha256_hex(&h, full, 16);
        memcpy(hex8, full, 8);
        hex8[8] = 0;

        if (!title[0]) {
            const char *leaf = strrchr(def_name, '/');
            snprintf(title, sizeof title, "%s", leaf ? leaf + 1 : def_name);
        }
        if (!_strnicmp(title, "#str_", 5)) {
            snprintf(title_tag, sizeof title_tag, "%s", title);
        } else {
            snprintf(out->string_keys[out->nstrings], sizeof out->string_keys[0], "sh_arch_%s_title", hex8);
            out->string_texts[out->nstrings] = _strdup(title);
            if (!out->string_texts[out->nstrings]) { free(def_name); sh_sdk_archetype_row_free(out); return 0; }
            snprintf(title_tag, sizeof title_tag, "#str_%s", out->string_keys[out->nstrings]);
            out->nstrings++;
        }

        if (desc[0]) {
            if (!_strnicmp(desc, "#str_", 5)) {
                snprintf(desc_tag, sizeof desc_tag, "%s", desc);
            } else {
                snprintf(out->string_keys[out->nstrings], sizeof out->string_keys[0], "sh_arch_%s_desc", hex8);
                out->string_texts[out->nstrings] = _strdup(desc);
                if (!out->string_texts[out->nstrings]) { free(def_name); sh_sdk_archetype_row_free(out); return 0; }
                snprintf(desc_tag, sizeof desc_tag, "#str_%s", out->string_keys[out->nstrings]);
                out->nstrings++;
            }
        }

        if (cat_override[0]) {
            if (!_strnicmp(cat_override, "#str_", 5)) {
                snprintf(cat_tag, sizeof cat_tag, "%s", cat_override);
            } else {
                snprintf(out->string_keys[out->nstrings], sizeof out->string_keys[0], "sh_arch_%s_cat", hex8);
                out->string_texts[out->nstrings] = _strdup(cat_override);
                if (!out->string_texts[out->nstrings]) { free(def_name); sh_sdk_archetype_row_free(out); return 0; }
                snprintf(cat_tag, sizeof cat_tag, "#str_%s", out->string_keys[out->nstrings]);
                out->nstrings++;
            }
        }
    }

    if (!sh_sdk_archetype_emit_toybox(arch, def_name, title_tag, desc_tag[0] ? desc_tag : NULL,
                                      cat_tag[0] ? cat_tag : NULL,
                                      icon_override[0] ? icon_override : NULL, &out->row_text, NULL)) {
        free(def_name);
        sh_sdk_archetype_row_free(out);
        return 0;
    }
    free(def_name);
    return 1;
}
