/* sdk_weapon.c -- Snapmap+ `type weapon` real DOOM 2016 weapon-decl family compiler (sdk_weapon.h). */
#include "sdk_weapon.h"

#include <ctype.h>
#include <math.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdk.h"
#include "sdkparse.h"
#include "sdk_weapon_rig.h"
#include "modlook.h"
#include "sha256.h"

#define DEFAULT_WEAPON_BASE "weapon/player/coop/loadout/pistol_mp_base"
#define DEFAULT_WEAPON_ICON "textures/guis/snapmaps/entity_icons/weapons/pistol_mp_base"

static void copyz(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!cap) return;
    n = src ? strlen(src) : 0;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

static int valid_ident(const char *s)
{
    size_t i;
    if (!s || !s[0]) return 0;
    if (!(isalpha((unsigned char)s[0]) || s[0] == '_')) return 0;
    for (i = 1; s[i]; i++)
        if (!(isalnum((unsigned char)s[i]) || s[i] == '_')) return 0;
    return 1;
}

static int is_ident_char(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

/* ---------------- Hierarchical DOOM `edit` tree ---------------- */

typedef struct wpn_node {
    char             *key;
    int               is_block;
    char             *val;       /* formatted DOOM literal */
    struct wpn_node **kids;
    size_t            count;
    size_t            cap;
} wpn_node;

static void wnode_free(wpn_node *n)
{
    size_t i;
    if (!n) return;
    free(n->key);
    free(n->val);
    for (i = 0; i < n->count; i++) wnode_free(n->kids[i]);
    free(n->kids);
    free(n);
}

static wpn_node *wnode_new(const char *key, int is_block)
{
    wpn_node *n = (wpn_node *)calloc(1, sizeof *n);
    if (!n) return NULL;
    if (key) {
        n->key = _strdup(key);
        if (!n->key) { free(n); return NULL; }
    }
    n->is_block = is_block;
    return n;
}

static wpn_node *wnode_find_child(wpn_node *parent, const char *key, size_t klen)
{
    size_t i;
    if (!parent || !parent->is_block) return NULL;
    for (i = 0; i < parent->count; i++) {
        if (strlen(parent->kids[i]->key) == klen && !_strnicmp(parent->kids[i]->key, key, klen))
            return parent->kids[i];
    }
    return NULL;
}

static wpn_node *wnode_ensure_child(wpn_node *parent, const char *key, size_t klen, int want_block)
{
    wpn_node *c = wnode_find_child(parent, key, klen);
    if (c) {
        if (want_block && !c->is_block) {
            free(c->val);
            c->val = NULL;
            c->is_block = 1;
        } else if (!want_block && c->is_block) {
            size_t i;
            for (i = 0; i < c->count; i++) wnode_free(c->kids[i]);
            free(c->kids);
            c->kids = NULL;
            c->count = c->cap = 0;
            c->is_block = 0;
        }
        return c;
    }
    if (parent->count == parent->cap) {
        size_t nc = parent->cap ? parent->cap * 2 : 8;
        wpn_node **g = (wpn_node **)realloc(parent->kids, nc * sizeof *g);
        if (!g) return NULL;
        parent->kids = g;
        parent->cap = nc;
    }
    {
        char *kc = (char *)malloc(klen + 1);
        if (!kc) return NULL;
        memcpy(kc, key, klen);
        kc[klen] = 0;
        c = wnode_new(kc, want_block);
        free(kc);
        if (!c) return NULL;
        parent->kids[parent->count++] = c;
        return c;
    }
}

static int wnode_set_scalar_path(wpn_node *root, const char *path, const char *formatted_val)
{
    const char *p = path;
    wpn_node *cur = root;
    while (p && *p) {
        const char *dot = strchr(p, '.');
        if (dot) {
            cur = wnode_ensure_child(cur, p, (size_t)(dot - p), 1);
            if (!cur) return 0;
            p = dot + 1;
        } else {
            wpn_node *leaf = wnode_ensure_child(cur, p, strlen(p), 0);
            char *vc;
            if (!leaf) return 0;
            vc = _strdup(formatted_val);
            if (!vc) return 0;
            free(leaf->val);
            leaf->val = vc;
            return 1;
        }
    }
    return 1;
}

static int wnode_set_quoted_path(wpn_node *root, const char *path, const char *raw)
{
    sdk_buf q = { 0 };
    const char *s;
    int ok;
    sdk_printf(&q, "\"");
    for (s = raw ? raw : ""; *s; s++) {
        if (*s == '"' || *s == '\\') sdk_printf(&q, "\\%c", *s);
        else if (*s != '\r' && *s != '\n') sdk_printf(&q, "%c", *s);
    }
    sdk_printf(&q, "\"");
    if (q.oom || !q.p) { free(q.p); return 0; }
    ok = wnode_set_scalar_path(root, path, q.p);
    free(q.p);
    return ok;
}

static int wnode_has_key(const wpn_node *parent, const char *key)
{
    size_t i;
    if (!parent || !key) return 0;
    for (i = 0; i < parent->count; i++) {
        if (parent->kids[i]->key && strcmp(parent->kids[i]->key, key) == 0)
            return 1;
    }
    return 0;
}

static void wnode_emit_tabs(sdk_buf *out, int depth)
{
    int i;
    for (i = 0; i < depth; i++) sdk_printf(out, "\t");
}

static void wnode_emit_children(const wpn_node *parent, sdk_buf *out, int depth)
{
    size_t i;
    for (i = 0; i < parent->count; i++) {
        const wpn_node *c = parent->kids[i];
        wnode_emit_tabs(out, depth);
        if (c->is_block) {
            sdk_printf(out, "%s = {\n", c->key);
            wnode_emit_children(c, out, depth + 1);
            wnode_emit_tabs(out, depth);
            sdk_printf(out, "}\n");
        } else {
            sdk_printf(out, "%s = %s;\n", c->key, c->val ? c->val : "\"\"");
        }
    }
}

/* ---------------- Raw `edit { ... }` extraction & deep merge ---------------- */

typedef struct wpn_edit_slice {
    const char *body;
    size_t      len;
    size_t      line;
} wpn_edit_slice;

typedef struct wpn_mod_slice {
    char       mod_id[64];
    const char *body;
    size_t      len;
    size_t      line;
} wpn_mod_slice;

static const char *base_name(const char *path)
{
    const char *base = path ? path : "", *s;
    for (s = base; *s; s++) if (*s == '/' || *s == '\\') base = s + 1;
    return base;
}

/* Skip whitespace/comments, return index at next token; updates *line. */
static size_t skip_ws_comments(const char *t, size_t len, size_t i, size_t *line)
{
    while (i < len) {
        char c = t[i];
        if (c == '\n') { (*line)++; i++; continue; }
        if (c == ' ' || c == '\t' || c == '\r') { i++; continue; }
        if (c == '/' && i + 1 < len && t[i + 1] == '/') {
            while (i < len && t[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < len && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(t[i] == '*' && t[i + 1] == '/')) {
                if (t[i] == '\n') (*line)++;
                i++;
            }
            i = (i + 2 <= len) ? i + 2 : len;
            continue;
        }
        break;
    }
    return i;
}

/* Given t[open_idx] == '{', find index one past its matching '}'. Returns 0 if unclosed. */
static size_t scan_matching_brace(const char *t, size_t len, size_t open_idx, size_t *line)
{
    size_t k = open_idx + 1;
    int depth = 1;
    while (k < len && depth > 0) {
        char c = t[k];
        if (c == '\n') { (*line)++; k++; continue; }
        if (c == '/' && k + 1 < len && t[k + 1] == '/') {
            while (k < len && t[k] != '\n') k++;
            continue;
        }
        if (c == '/' && k + 1 < len && t[k + 1] == '*') {
            k += 2;
            while (k + 1 < len && !(t[k] == '*' && t[k + 1] == '/')) {
                if (t[k] == '\n') (*line)++;
                k++;
            }
            k = (k + 2 <= len) ? k + 2 : len;
            continue;
        }
        if (c == '"') {
            k++;
            while (k < len && t[k] != '"' && t[k] != '\n') {
                if (t[k] == '\\' && k + 1 < len) k++;
                k++;
            }
            if (k < len && t[k] == '"') k++;
            continue;
        }
        if (c == '{') depth++;
        else if (c == '}') depth--;
        k++;
    }
    return depth == 0 ? k : 0;
}

/* Extract top-level `edit { ... }` blocks and (if `mods_out` non-NULL) top-level
 * `mod <id> { ... }` blocks from `text` at brace depth `target_depth`, blanking them
 * with spaces in `cleaned_out` while preserving '\n' for exact sdk_parse line numbers.
 * Returns 1 ok, 0 syntax error, -1 OOM. */
static int extract_special_blocks(const char *path, const char *text, size_t len,
                                  int target_depth, size_t start_line_no,
                                  char **cleaned_out,
                                  wpn_edit_slice **edits_out, size_t *nedits_out,
                                  wpn_mod_slice **mods_out, size_t *nmods_out,
                                  char *why, size_t why_len)
{
    char *clean = (char *)malloc(len + 1);
    wpn_edit_slice *edits = NULL;
    wpn_mod_slice *mods = NULL;
    size_t nedits = 0, cedits = 0, nmods = 0, cmods = 0;
    size_t i = 0, line = start_line_no;
    int depth = 0;
    const char *base = base_name(path);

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
            while (i < len && text[i] != '"' && text[i] != '\n') {
                if (text[i] == '\\' && i + 1 < len) i++;
                i++;
            }
            if (i < len && text[i] == '"') i++;
            continue;
        }
        if (c == '{') { depth++; i++; continue; }
        if (c == '}') { if (depth > 0) depth--; i++; continue; }

        if (depth == target_depth && i + 4 <= len && !_strnicmp(text + i, "edit", 4) &&
            (i == 0 || !is_ident_char(text[i - 1])) &&
            (i + 4 == len || !is_ident_char(text[i + 4]))) {
            size_t start = i, sline = line, j = i + 4, oline = line;
            for (;;) {
                j = skip_ws_comments(text, len, j, &oline);
                if (j < len && text[j] == '=') { j++; continue; }
                break;
            }
            if (j < len && text[j] == '{') {
                size_t eline = oline;
                size_t end = scan_matching_brace(text, len, j, &eline);
                if (!end) {
                    if (why && why_len)
                        snprintf(why, why_len, "%s line %u: an 'edit {' block here is never closed; add '}'.",
                                 base, (unsigned)sline);
                    free(clean); free(edits); free(mods);
                    return 0;
                }
                if (nedits == cedits) {
                    size_t nc = cedits ? cedits * 2 : 4;
                    wpn_edit_slice *g = (wpn_edit_slice *)realloc(edits, nc * sizeof *g);
                    if (!g) { free(clean); free(edits); free(mods); return -1; }
                    edits = g;
                    cedits = nc;
                }
                edits[nedits].body = text + j + 1;
                edits[nedits].len = (end - 1) - (j + 1);
                edits[nedits].line = oline;
                nedits++;
                if (end < len && text[end] == ';') end++;
                for (; start < end; start++) if (clean[start] != '\n') clean[start] = ' ';
                i = end;
                line = eline;
                continue;
            }
        }

        if (mods_out && depth == target_depth && i + 3 <= len && !_strnicmp(text + i, "mod", 3) &&
            (i == 0 || !is_ident_char(text[i - 1])) &&
            (i + 3 == len || !is_ident_char(text[i + 3]))) {
            size_t start = i, sline = line, j = i + 3, oline = line;
            char id_buf[64] = "";
            j = skip_ws_comments(text, len, j, &oline);
            if (j < len && text[j] == '"') {
                size_t qs = ++j, qe;
                while (j < len && text[j] != '"' && text[j] != '\n') j++;
                qe = j;
                if (j < len && text[j] == '"') j++;
                if (qe > qs && qe - qs < sizeof id_buf) {
                    memcpy(id_buf, text + qs, qe - qs);
                    id_buf[qe - qs] = 0;
                }
            } else if (j < len && is_ident_char(text[j])) {
                size_t is = j;
                while (j < len && is_ident_char(text[j])) j++;
                if (j - is < sizeof id_buf) {
                    memcpy(id_buf, text + is, j - is);
                    id_buf[j - is] = 0;
                }
            }
            j = skip_ws_comments(text, len, j, &oline);
            if (j < len && text[j] == '{') {
                size_t eline = oline;
                size_t end = scan_matching_brace(text, len, j, &eline);
                if (!valid_ident(id_buf)) {
                    if (why && why_len)
                        snprintf(why, why_len, "%s line %u: 'mod' requires a valid identifier before '{'.",
                                 base, (unsigned)sline);
                    free(clean); free(edits); free(mods);
                    return 0;
                }
                if (!end) {
                    if (why && why_len)
                        snprintf(why, why_len, "%s line %u: 'mod %s {' is never closed; add '}'.",
                                 base, (unsigned)sline, id_buf);
                    free(clean); free(edits); free(mods);
                    return 0;
                }
                if (nmods == cmods) {
                    size_t nc = cmods ? cmods * 2 : 4;
                    wpn_mod_slice *g = (wpn_mod_slice *)realloc(mods, nc * sizeof *g);
                    if (!g) { free(clean); free(edits); free(mods); return -1; }
                    mods = g;
                    cmods = nc;
                }
                copyz(mods[nmods].mod_id, sizeof mods[nmods].mod_id, id_buf);
                mods[nmods].body = text + j + 1;
                mods[nmods].len = (end - 1) - (j + 1);
                mods[nmods].line = oline;
                nmods++;
                if (end < len && text[end] == ';') end++;
                for (; start < end; start++) if (clean[start] != '\n') clean[start] = ' ';
                i = end;
                line = eline;
                continue;
            }
        }
        i++;
    }

    *cleaned_out = clean;
    *edits_out = edits;
    *nedits_out = nedits;
    if (mods_out) *mods_out = mods; else free(mods);
    if (nmods_out) *nmods_out = nmods;
    return 1;
}

typedef struct wpn_rlx {
    const char *t;
    size_t      len;
    size_t      pos;
    size_t      line;
    const char *file;
    char       *why;
    size_t      why_len;
    int         oom;
} wpn_rlx;

static void wrlx_space(wpn_rlx *x)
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

static int wrlx_key_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '[' || c == ']' || c == '.' || c == '-';
}

static int is_numeric_lit(const char *s, size_t n)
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

static int merge_raw_edit(wpn_rlx *x, wpn_node *parent, int nested)
{
    for (;;) {
        size_t ks, ke, key_line;
        wrlx_space(x);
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
        while (x->pos < x->len && wrlx_key_char(x->t[x->pos])) x->pos++;
        ke = x->pos;
        if (ke == ks) {
            if (x->why && x->why_len)
                snprintf(x->why, x->why_len, "%s line %u: unexpected '%c' inside 'edit' block.",
                         x->file, (unsigned)x->line, x->t[x->pos]);
            return 0;
        }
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
            wpn_node *sub = wnode_ensure_child(parent, x->t + ks, ke - ks, 1);
            if (!sub) { x->oom = 1; return 0; }
            x->pos++;
            if (!merge_raw_edit(x, sub, 1)) return 0;
            continue;
        }
        if (x->t[x->pos] == '"') {
            size_t vs = x->pos++;
            char *lit;
            wpn_node *leaf;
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
            leaf = wnode_ensure_child(parent, x->t + ks, ke - ks, 0);
            if (!leaf) { free(lit); x->oom = 1; return 0; }
            free(leaf->val);
            leaf->val = lit;
        } else if (x->t[x->pos] == '(') {
            size_t vs = x->pos++;
            char *lit;
            wpn_node *leaf;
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
            leaf = wnode_ensure_child(parent, x->t + ks, ke - ks, 0);
            if (!leaf) { free(lit); x->oom = 1; return 0; }
            free(leaf->val);
            leaf->val = lit;
        } else {
            size_t vs = x->pos, ve;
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
                wpn_node *leaf = wnode_ensure_child(parent, x->t + ks, ke - ks, 0);
                if (!leaf) { x->oom = 1; return 0; }
                if ((vn == 4 && !_strnicmp(vp, "true", 4)) || (vn == 3 && !_strnicmp(vp, "yes", 3))) {
                    free(leaf->val); leaf->val = _strdup("true");
                } else if ((vn == 5 && !_strnicmp(vp, "false", 5)) || (vn == 2 && !_strnicmp(vp, "no", 2))) {
                    free(leaf->val); leaf->val = _strdup("false");
                } else if (vn == 4 && !_strnicmp(vp, "NULL", 4)) {
                    free(leaf->val); leaf->val = _strdup("NULL");
                } else if (is_numeric_lit(vp, vn)) {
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

/* ---------------- String registration & helpers ---------------- */

static int add_str(sh_weapon_result *res, const char *key, const char *text)
{
    size_t i;
    sh_wpn_string *grown;
    char *copy;
    if (!res || !key || !key[0] || !text) return 1;
    for (i = 0; i < res->nstrings; i++) {
        if (!_stricmp(res->strings[i].key, key)) {
            copy = _strdup(text);
            if (!copy) return 0;
            free(res->strings[i].text);
            res->strings[i].text = copy;
            return 1;
        }
    }
    grown = (sh_wpn_string *)realloc(res->strings, (res->nstrings + 1) * sizeof *grown);
    if (!grown) return 0;
    res->strings = grown;
    copy = _strdup(text);
    if (!copy) return 0;
    copyz(res->strings[res->nstrings].key, sizeof res->strings[res->nstrings].key, key);
    res->strings[res->nstrings].text = copy;
    res->nstrings++;
    return 1;
}

/* Register `raw` under `key_name` unless `raw` already starts with `#str_`.
 * Writes the resulting `#str_...` tag into `tag_out`. Returns 1 ok, 0 OOM. */
static int register_tag(sh_weapon_result *res, const char *key_name, const char *raw,
                        char *tag_out, size_t tag_cap)
{
    if (!raw || !raw[0]) {
        if (tag_cap) tag_out[0] = 0;
        return 1;
    }
    if (!_strnicmp(raw, "#str_", 5)) {
        copyz(tag_out, tag_cap, raw);
        return 1;
    }
    if (!add_str(res, key_name, raw)) return 0;
    snprintf(tag_out, tag_cap, "#str_%s", key_name);
    return 1;
}

static int parse_str_item(const sdk_item *it, char *dst, size_t cap,
                          const sdk_doc *d, const char *field, char *why, size_t why_len)
{
    if (it->count != 2 || (it->atoms[1].kind != SDK_A_WORD && it->atoms[1].kind != SDK_A_STRING)) {
        sdk_say(why, why_len, d, it->line, "'%s' needs one name or quoted string.", field);
        return 0;
    }
    sdk_text(&it->atoms[1], dst, cap);
    return 1;
}

static int parse_bool_item(const sdk_item *it, int *out,
                           const sdk_doc *d, const char *field, char *why, size_t why_len)
{
    if (it->count == 2 && (sdk_is(&it->atoms[1], "yes") || sdk_is(&it->atoms[1], "true"))) { *out = 1; return 1; }
    if (it->count == 2 && (sdk_is(&it->atoms[1], "no") || sdk_is(&it->atoms[1], "false"))) { *out = 0; return 1; }
    sdk_say(why, why_len, d, it->line, "'%s' takes true or false (or yes/no).", field);
    return 0;
}

static void emit_escaped_str(sdk_buf *b, const char *s)
{
    const char *p;
    sdk_printf(b, "\"");
    for (p = s ? s : ""; *p; p++) {
        if (*p == '"' || *p == '\\') sdk_printf(b, "\\%c", *p);
        else if (*p != '\r' && *p != '\n') sdk_printf(b, "%c", *p);
    }
    sdk_printf(b, "\"");
}

/* ---------------- Genuine DOOM 2016 decl emitters ---------------- */

static char *emit_weapon_decl(const char *inherit_decl, const wpn_node *edit_root, size_t *out_len)
{
    sdk_buf b = { 0 };
    sdk_printf(&b, "// Snapmap+ weapon decl\n{\n");
    if (inherit_decl && inherit_decl[0]) {
        sdk_printf(&b, "\tinherit = ");
        emit_escaped_str(&b, inherit_decl);
        sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\tedit = {\n");
    wnode_emit_children(edit_root, &b, 2);
    sdk_printf(&b, "\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    if (out_len) *out_len = b.n;
    return b.p;
}

static char *emit_propitem_decl(const char *weapon_name)
{
    sdk_buf b = { 0 };
    sdk_printf(&b, "// Snapmap+ weapon propItem\n{\n");
    sdk_printf(&b, "\tinherit = \"weapon/coop/base\";\n");
    sdk_printf(&b, "\tedit = {\n");
    sdk_printf(&b, "\t\tinventoryDecl = ");
    emit_escaped_str(&b, weapon_name);
    sdk_printf(&b, ";\n\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *emit_pickup_entitydef(const char *inherit_base, const char *propitem_name,
                                   const char *pickup_model, int is_static)
{
    sdk_buf b = { 0 };
    sdk_printf(&b, "// Snapmap+ weapon pickup\n{\n");
    sdk_printf(&b, "\tinherit = \"%s\";\n", inherit_base);
    sdk_printf(&b, "\teditorVars {\n\t\tplaceable = false;\n\t\teditorName = \"\";\n\t}\n");
    sdk_printf(&b, "\tedit = {\n");
    if (is_static) sdk_printf(&b, "\t\thideOnUse = false;\n");
    if (pickup_model && pickup_model[0]) {
        sdk_printf(&b, "\t\trenderModelInfo = {\n\t\t\tmodel = ");
        emit_escaped_str(&b, pickup_model);
        sdk_printf(&b, ";\n\t\t}\n");
    }
    sdk_printf(&b, "\t\tuseableComponentDecl = ");
    emit_escaped_str(&b, propitem_name);
    sdk_printf(&b, ";\n\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *emit_weaponent_decl(const char *worldmodel)
{
    sdk_buf b = { 0 };
    sdk_printf(&b, "// Snapmap+ co-op weapon entity wrapper\n{\n");
    sdk_printf(&b, "\tinherit = \"weapons/weaponent\";\n");
    sdk_printf(&b, "\tedit = {\n\t\trenderModelInfo = {\n\t\t\tmodel = ");
    emit_escaped_str(&b, worldmodel);
    sdk_printf(&b, ";\n\t\t};\n\t};\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static char *emit_spawner_entitydef(const char *name_tag, const char *pickup_name,
                                    const char *drop_name, const char *propitem_name,
                                    const char *pickup_model, int toybox_on,
                                    int has_play_intro, int play_intro,
                                    int has_starting_ammo, int starting_ammo,
                                    size_t *out_len)
{
    sdk_buf b = { 0 };
    sdk_printf(&b, "// Snapmap+ weapon pickup spawner\n{\n");
    sdk_printf(&b, "\tclass = \"idSnapMapGameEntity_Spawner\";\n");
    sdk_printf(&b, "\teditorVars {\n"
                   "\t\trotatable = false;\n"
                   "\t\tshowOrientation = false;\n"
                   "\t\tshowFixedBox = false;\n"
                   "\t\tshowInRenderMode = false;\n"
                   "\t\tplaceable = false;\n"
                   "\t\tplaceableInLayers = false;\n"
                   "\t\tcolor = ( 1, 1, 1, 1 );\n"
                   "\t\tsize = ( 0, 0, 0 );\n"
                   "\t\toriginOffset = ( 0, 0, 0 );\n"
                   "\t\tmaterial = \"\";\n"
                   "\t\teditorName = \"\";\n"
                   "\t\tdescription = \"\";\n"
                   "\t}\n");
    sdk_printf(&b, "\tedit = {\n");
    if (toybox_on) {
        sdk_printf(&b, "\t\tspawnerEntityPair = {\n");
        if (name_tag && name_tag[0]) {
            sdk_printf(&b, "\t\t\tdisplayName = ");
            emit_escaped_str(&b, name_tag);
            sdk_printf(&b, ";\n");
        }
        sdk_printf(&b, "\t\t\tentityStatic = ");
        emit_escaped_str(&b, pickup_name);
        sdk_printf(&b, ";\n");
        sdk_printf(&b, "\t\t\tentityPinata = ");
        emit_escaped_str(&b, drop_name);
        sdk_printf(&b, ";\n\t\t}\n");
        sdk_printf(&b, "\t\tuseableComponentDecl = ");
        emit_escaped_str(&b, propitem_name);
        sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\t\tspawnOnStart = %s;\n", toybox_on ? "true" : "false");
    if (pickup_model && pickup_model[0]) {
        sdk_printf(&b, "\t\trenderModelToUse = ");
        emit_escaped_str(&b, pickup_model);
        sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\t\tlootData = {\n\t\t\tenable = true;\n\t\t}\n");
    sdk_printf(&b, "\t\tpickupBecomesUsedEvent = true;\n");
    if (has_play_intro || has_starting_ammo) {
        sdk_printf(&b, "\t\tsh_props = {\n");
        if (has_play_intro) {
            sdk_printf(&b, "\t\t\tplay_pickup_animation = %s;\n", play_intro ? "true" : "false");
        }
        if (has_starting_ammo) {
            sdk_printf(&b, "\t\t\tstarting_ammo = %d;\n", starting_ammo);
        }
        sdk_printf(&b, "\t\t}\n");
    }
    sdk_printf(&b, "\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    if (out_len) *out_len = b.n;
    return b.p;
}

static char *emit_weapon_sedef(const char *spawner_def_name, const char *name_tag,
                               const char *desc_tag, const char *cat_tag,
                               const char *icon_mat, const char *pickup_model)
{
    sdk_buf b = { 0 };
    const char *icon = (icon_mat && icon_mat[0]) ? icon_mat : DEFAULT_WEAPON_ICON;
    const char *cat  = (cat_tag && cat_tag[0]) ? cat_tag : "#str_snapentity_category_weapons";
    sdk_printf(&b, "// Snapmap+ Toybox weapon row\n{\n");
    sdk_printf(&b, "\tinherit = \"weapons/weapon_base\";\n");
    sdk_printf(&b, "\tedit = {\n");
    sdk_printf(&b, "\t\tpreviewImage = ");
    emit_escaped_str(&b, icon);
    sdk_printf(&b, ";\n");
    if (name_tag && name_tag[0]) {
        sdk_printf(&b, "\t\tdisplayNameTag = ");
        emit_escaped_str(&b, name_tag);
        sdk_printf(&b, ";\n");
    }
    if (desc_tag && desc_tag[0]) {
        sdk_printf(&b, "\t\tdisplayDescriptionTag = ");
        emit_escaped_str(&b, desc_tag);
        sdk_printf(&b, ";\n");
    }
    sdk_printf(&b, "\t\tmetaCategoryNameTag = \"#str_snapentity_metacategory_toybox\";\n");
    sdk_printf(&b, "\t\tcategoryNameTag = ");
    emit_escaped_str(&b, cat);
    sdk_printf(&b, ";\n");
    sdk_printf(&b, "\t\tentityDef = ");
    emit_escaped_str(&b, spawner_def_name);
    sdk_printf(&b, ";\n");
    if (pickup_model && pickup_model[0]) {
        sdk_printf(&b, "\t\trenderInfo = {\n\t\t\trenderModelName = ");
        emit_escaped_str(&b, pickup_model);
        sdk_printf(&b, ";\n\t\t\talternateRenderModelPath = \"renderModelToUse\";\n\t\t}\n");
    }
    sdk_printf(&b, "\t}\n}\n");
    if (b.oom || !b.p) { free(b.p); return NULL; }
    return b.p;
}

static void append_need(sdk_buf *nb, const char *type, const char *name)
{
    if (nb && type && name && name[0]) sdk_printf(nb, "%s %s\n", type, name);
}

static void append_provide(sdk_buf *nb, const char *type, const char *name)
{
    if (nb && type && name && name[0]) sdk_printf(nb, "provides %s %s\n", type, name);
}

/* ---------------- Variant (`mod <id> { ... }`) compiler ---------------- */

static int compile_variant(const char *path, const wpn_mod_slice *ms, const char *hex8,
                           const char *primary_name, const char *parent_pickup_model,
                           const char *parent_cat_tag, const char *parent_icon,
                           int parent_toybox, int parent_has_play_intro, int parent_play_intro,
                           int parent_has_starting_ammo, int parent_starting_ammo,
                           sh_weapon_result *res, sh_wpn_variant *out,
                           sdk_buf *nb, char *why, size_t why_len)
{
    static const char *const MOD_FIELDS[] = {
        "name", "label", "description", "secondary", "fx", "fx_3rd", "reticle", "icon", "toybox",
        "play_pickup_animation", "play_intro", "starting_ammo", "edit"
    };
    char *wrapped = NULL, *cleaned = NULL;
    wpn_edit_slice *edits = NULL;
    size_t nedits = 0, i, wlen;
    sdk_doc d;
    wpn_node *root = NULL;
    char v_name[128] = "", v_desc[512] = "", v_secondary[256] = "";
    char v_fx[256] = "", v_fx3[256] = "", v_reticle[256] = "", v_icon[256] = "";
    char name_tag[128] = "", desc_tag[128] = "", str_key[96];
    int has_secondary = 0, v_toybox = parent_toybox, r;
    int v_has_play_intro = parent_has_play_intro, v_play_intro = parent_play_intro;
    int v_has_starting_ammo = parent_has_starting_ammo, v_starting_ammo = parent_starting_ammo;
    const char *base = base_name(path);

    memset(out, 0, sizeof *out);
    copyz(out->mod_id, sizeof out->mod_id, ms->mod_id);
    snprintf(out->weapon_name, sizeof out->weapon_name, "%s_%s", primary_name, ms->mod_id);
    snprintf(out->pickup_name, sizeof out->pickup_name, "%s_pickup", out->weapon_name);
    snprintf(out->drop_name, sizeof out->drop_name, "%s_drop", out->weapon_name);

    /* Wrap mod body in `{ ... }` so extract_special_blocks and sdk_parse work identically. */
    wlen = ms->len + 4;
    wrapped = (char *)malloc(wlen + 1);
    if (!wrapped) return SH_LOOK_OOM;
    wrapped[0] = '{';
    wrapped[1] = '\n';
    memcpy(wrapped + 2, ms->body, ms->len);
    wrapped[2 + ms->len] = '\n';
    wrapped[3 + ms->len] = '}';
    wrapped[4 + ms->len] = 0;

    r = extract_special_blocks(path, wrapped, wlen, 1, ms->line > 1 ? ms->line - 1 : 1,
                               &cleaned, &edits, &nedits, NULL, NULL, why, why_len);
    if (r < 0) { free(wrapped); return SH_LOOK_OOM; }
    if (r == 0) { free(wrapped); return SH_LOOK_MISTAKE; }

    r = sdk_parse(path, cleaned, wlen, &d, why, why_len);
    if (r < 0) { free(wrapped); free(cleaned); free(edits); return SH_LOOK_OOM; }
    if (r == 0) { free(wrapped); free(cleaned); free(edits); return SH_LOOK_MISTAKE; }

    root = wnode_new("edit", 1);
    if (!root) goto oom;

    for (i = 0; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        char w[64];
        if (!it->count) continue;
        sdk_text(&it->atoms[0], w, sizeof w);

        if (sdk_is(&it->atoms[0], "name") || sdk_is(&it->atoms[0], "label")) {
            if (!parse_str_item(it, v_name, sizeof v_name, &d, w, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "description")) {
            if (!parse_str_item(it, v_desc, sizeof v_desc, &d, "description", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "secondary")) {
            if (!parse_str_item(it, v_secondary, sizeof v_secondary, &d, "secondary", why, why_len)) goto mistake;
            has_secondary = 1;
        } else if (sdk_is(&it->atoms[0], "fx")) {
            if (!parse_str_item(it, v_fx, sizeof v_fx, &d, "fx", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "fx_3rd")) {
            if (!parse_str_item(it, v_fx3, sizeof v_fx3, &d, "fx_3rd", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "reticle")) {
            if (!parse_str_item(it, v_reticle, sizeof v_reticle, &d, "reticle", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "icon")) {
            if (!parse_str_item(it, v_icon, sizeof v_icon, &d, "icon", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "toybox")) {
            if (!parse_bool_item(it, &v_toybox, &d, "toybox", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "play_pickup_animation") || sdk_is(&it->atoms[0], "play_intro")) {
            if (!parse_bool_item(it, &v_play_intro, &d, w, why, why_len)) goto mistake;
            v_has_play_intro = 1;
        } else if (sdk_is(&it->atoms[0], "starting_ammo")) {
            double v;
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER ||
                it->atoms[1].num < -1.0 || it->atoms[1].num > 1000000.0 ||
                floor(it->atoms[1].num) != it->atoms[1].num) {
                sdk_say(why, why_len, &d, it->line, "'starting_ammo' needs a whole number (-1 for weapon default, or >= 0).");
                goto mistake;
            }
            v = it->atoms[1].num;
            v_starting_ammo = (int)v;
            v_has_starting_ammo = 1;
        } else if (sdk_is(&it->atoms[0], "edit")) {
            sdk_say(why, why_len, &d, it->line, "'edit' takes a brace block, as in 'edit { key = value; }'.");
            goto mistake;
        } else {
            const char *near = it->atoms[0].kind == SDK_A_WORD
                ? sdk_nearest(it->atoms[0].p, it->atoms[0].n, MOD_FIELDS, sizeof MOD_FIELDS / sizeof MOD_FIELDS[0])
                : NULL;
            if (near)
                sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a weapon mod; the nearest is '%s'.", w, near);
            else
                sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a weapon mod.", w);
            goto mistake;
        }
    }

    out->toybox = v_toybox;
    if (v_name[0]) {
        snprintf(str_key, sizeof str_key, "sh_wpn_%s_%s_name", hex8, ms->mod_id);
        if (!register_tag(res, str_key, v_name, name_tag, sizeof name_tag)) goto oom;
        if (!wnode_set_quoted_path(root, "displayName", name_tag)) goto oom;
    } else if (v_toybox) {
        snprintf(str_key, sizeof str_key, "sh_wpn_%s_%s_name", hex8, ms->mod_id);
        if (!register_tag(res, str_key, ms->mod_id, name_tag, sizeof name_tag)) goto oom;
    }
    if (v_desc[0]) {
        snprintf(str_key, sizeof str_key, "sh_wpn_%s_%s_desc", hex8, ms->mod_id);
        if (!register_tag(res, str_key, v_desc, desc_tag, sizeof desc_tag)) goto oom;
        if (!wnode_set_quoted_path(root, "description", desc_tag)) goto oom;
    }
    if (v_toybox) {
        if (!wnode_set_quoted_path(root, "entityDef", out->drop_name)) goto oom;
    }
    if (has_secondary) {
        if (!_stricmp(v_secondary, "NULL") || !_stricmp(v_secondary, "none")) {
            if (!wnode_set_scalar_path(root, "secondaryFireDecl", "NULL")) goto oom;
        } else {
            if (!wnode_set_quoted_path(root, "secondaryFireDecl", v_secondary)) goto oom;
            append_need(nb, "weapon", v_secondary);
        }
    }
    if (v_fx[0]) {
        if (!wnode_set_quoted_path(root, "weaponFX", v_fx)) goto oom;
        append_need(nb, "fx", v_fx);
    }
    if (v_fx3[0]) {
        if (!wnode_set_quoted_path(root, "thirdPersonWeaponFX", v_fx3)) goto oom;
        append_need(nb, "fx", v_fx3);
    }
    if (v_reticle[0]) {
        if (!wnode_set_quoted_path(root, "reticle", v_reticle)) goto oom;
        append_need(nb, "weaponReticle", v_reticle);
    }
    if (v_icon[0]) {
        if (!wnode_set_quoted_path(root, "icon", v_icon)) goto oom;
        if (!wnode_set_quoted_path(root, "iconDetails", v_icon)) goto oom;
    }
    if (v_has_play_intro) {
        if (!wnode_set_scalar_path(root, "useIntroBringUp", v_play_intro ? "true" : "false")) goto oom;
    }

    /* Merge any raw `edit { ... }` blocks inside this mod variant. */
    for (i = 0; i < nedits; i++) {
        wpn_rlx rlx;
        rlx.t = edits[i].body;
        rlx.len = edits[i].len;
        rlx.pos = 0;
        rlx.line = edits[i].line;
        rlx.file = base;
        rlx.why = why;
        rlx.why_len = why_len;
        rlx.oom = 0;
        if (!merge_raw_edit(&rlx, root, 0)) {
            if (rlx.oom) goto oom;
            goto mistake;
        }
    }

    out->weapon_text = emit_weapon_decl(primary_name, root, NULL);
    if (!out->weapon_text) goto oom;
    append_provide(nb, "weapon", out->weapon_name);

    if (v_toybox) {
        const char *eff_icon = v_icon[0] ? v_icon : parent_icon;
        out->propitem_text = emit_propitem_decl(out->weapon_name);
        out->pickup_text   = emit_pickup_entitydef("coop/pickup/default", out->weapon_name, parent_pickup_model, 1);
        out->drop_text     = emit_pickup_entitydef("coop/pickup/default_drop", out->weapon_name, parent_pickup_model, 0);
        out->spawner_text  = emit_spawner_entitydef(name_tag, out->pickup_name, out->drop_name,
                                                    out->weapon_name, parent_pickup_model, 1,
                                                    v_has_play_intro, v_play_intro,
                                                    v_has_starting_ammo, v_starting_ammo, NULL);
        out->sedef_text    = emit_weapon_sedef(out->weapon_name, name_tag, desc_tag,
                                               parent_cat_tag, eff_icon, parent_pickup_model);
        if (!out->propitem_text || !out->pickup_text || !out->drop_text ||
            !out->spawner_text || !out->sedef_text)
            goto oom;
        append_provide(nb, "snapeditorentitydef", out->weapon_name);
        append_provide(nb, "propItem", out->weapon_name);
        append_provide(nb, "entityDef", out->pickup_name);
        append_provide(nb, "entityDef", out->drop_name);
        append_provide(nb, "entityDef", out->weapon_name);
    }

    wnode_free(root);
    sdk_doc_free(&d);
    free(edits);
    free(cleaned);
    free(wrapped);
    return SH_LOOK_CHANGED;

oom:
    wnode_free(root);
    sdk_doc_free(&d);
    free(edits);
    free(cleaned);
    free(wrapped);
    return SH_LOOK_OOM;

mistake:
    wnode_free(root);
    sdk_doc_free(&d);
    free(edits);
    free(cleaned);
    free(wrapped);
    return SH_LOOK_MISTAKE;
}

/* ---------------- Main `type weapon` compiler ---------------- */

int sh_sdk_weapon_build(const char *path, const char *text, size_t len,
                        sh_weapon_result *out, char *why, size_t why_len, char **needs)
{
    static const char *const WEAPON_FIELDS[] = {
        "name", "label", "description", "base", "viewmodel", "worldmodel", "pickup_model",
        "subweb", "ammo", "clip", "fire_interval", "slot", "family", "secondary",
        "fx", "fx_3rd", "reticle", "icon", "category", "toybox",
        "play_pickup_animation", "play_intro", "starting_ammo", "edit", "mod"
    };
    char kind[64];
    char *cleaned = NULL, *def_name = NULL;
    wpn_edit_slice *edits = NULL;
    wpn_mod_slice *mods = NULL;
    size_t nedits = 0, nmods = 0, i;
    sdk_doc d;
    wpn_node *root = NULL;
    sdk_buf nb = { 0 };

    char base_decl[256] = DEFAULT_WEAPON_BASE;
    char w_name[128] = "", w_desc[512] = "", w_cat[128] = "";
    char w_vm[256] = "", w_wm[256] = "", w_pm[256] = "";
    char w_subweb[128] = "", w_ammo[256] = "", w_family[128] = "";
    char w_secondary[256] = "", w_fx[256] = "", w_fx3[256] = "";
    char w_reticle[256] = "", w_icon[256] = "";
    int has_secondary = 0, has_fire_interval = 0, slot = -1, toybox_on = 1;
    int has_play_intro = 0, play_intro = 0;
    int has_starting_ammo = 0, starting_ammo = -1;
    double fire_interval = 0;
    int clip = 0;
    wr_rig rig = {0};

    char hex8[9], str_key[96], name_tag[128] = "", desc_tag[128] = "", cat_tag[128] = "";
    const char *eff_pickup_model;
    const char *base = base_name(path);
    int r;

    if (!out) return SH_LOOK_MISTAKE;
    memset(out, 0, sizeof *out);
    if (needs) *needs = NULL;
    if (why && why_len) why[0] = 0;
    if (!text || !len) return SH_LOOK_SAME;
    if (!sdk_first_type(text, len, kind, sizeof kind) || strcmp(kind, "weapon") != 0)
        return SH_LOOK_SAME;

    r = extract_special_blocks(path, text, len, 1, 1, &cleaned, &edits, &nedits,
                               &mods, &nmods, why, why_len);
    if (r < 0) return SH_LOOK_OOM;
    if (r == 0) return SH_LOOK_MISTAKE;

    r = sdk_parse(path, cleaned, len, &d, why, why_len);
    if (r < 0) { free(cleaned); free(edits); free(mods); return SH_LOOK_OOM; }
    if (r == 0) { free(cleaned); free(edits); free(mods); return SH_LOOK_MISTAKE; }

    /* Check for duplicate `mod <id>` blocks. */
    for (i = 0; i < nmods; i++) {
        size_t j;
        for (j = 0; j < i; j++) {
            if (!_stricmp(mods[i].mod_id, mods[j].mod_id)) {
                sdk_say(why, why_len, &d, mods[i].line, "duplicate weapon mod '%s'.", mods[i].mod_id);
                goto mistake;
            }
        }
    }

    root = wnode_new("edit", 1);
    if (!root) goto oom;

    for (i = 1; i < d.root->count; i++) {
        const sdk_item *it = &d.root->items[i];
        char w[64];
        if (!it->count) continue;
        sdk_text(&it->atoms[0], w, sizeof w);

        if (sdk_is(&it->atoms[0], "name") || sdk_is(&it->atoms[0], "label")) {
            if (!parse_str_item(it, w_name, sizeof w_name, &d, w, why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "description")) {
            if (!parse_str_item(it, w_desc, sizeof w_desc, &d, "description", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "base")) {
            if (!parse_str_item(it, base_decl, sizeof base_decl, &d, "base", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "viewmodel")) {
            if (rig.group || w_vm[0]) {
                sdk_say(why, why_len, &d, it->line, "Give the weapon one viewmodel path or one viewmodel block.");
                goto mistake;
            }
            if (it->count == 2 && it->atoms[1].kind == SDK_A_GROUP) {
                if (!wr_parse(&rig, &d, it->atoms[1].group, why, why_len)) goto mistake;
            } else if (!parse_str_item(it, w_vm, sizeof w_vm, &d, "viewmodel", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "worldmodel")) {
            if (!parse_str_item(it, w_wm, sizeof w_wm, &d, "worldmodel", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "pickup_model")) {
            if (!parse_str_item(it, w_pm, sizeof w_pm, &d, "pickup_model", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "subweb")) {
            if (!parse_str_item(it, w_subweb, sizeof w_subweb, &d, "subweb", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "ammo")) {
            if (!parse_str_item(it, w_ammo, sizeof w_ammo, &d, "ammo", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "clip")) {
            if (clip || it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER ||
                !(it->atoms[1].num >= 1 && it->atoms[1].num <= INT_MAX) ||
                floor(it->atoms[1].num) != it->atoms[1].num) {
                sdk_say(why, why_len, &d, it->line, "Give 'clip' once as a positive whole number of rounds.");
                goto mistake;
            }
            clip = (int)it->atoms[1].num;
        } else if (sdk_is(&it->atoms[0], "fire_interval")) {
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER || it->atoms[1].num <= 0.0) {
                sdk_say(why, why_len, &d, it->line, "'fire_interval' needs a positive duration in milliseconds.");
                goto mistake;
            }
            fire_interval = it->atoms[1].num;
            has_fire_interval = 1;
        } else if (sdk_is(&it->atoms[0], "slot")) {
            double v;
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER) {
                sdk_say(why, why_len, &d, it->line, "'slot' needs an integer from 0 to 9.");
                goto mistake;
            }
            v = it->atoms[1].num;
            if (v < 0.0 || v > 9.0 || floor(v) != v) {
                sdk_say(why, why_len, &d, it->line, "'slot' needs an integer from 0 to 9.");
                goto mistake;
            }
            slot = (int)v;
        } else if (sdk_is(&it->atoms[0], "family")) {
            if (it->count == 2 && it->atoms[1].kind == SDK_A_NUMBER &&
                it->atoms[1].num >= 0.0 && floor(it->atoms[1].num) == it->atoms[1].num) {
                snprintf(w_family, sizeof w_family, "%.0f", it->atoms[1].num);
            } else if (!parse_str_item(it, w_family, sizeof w_family, &d, "family", why, why_len)) {
                goto mistake;
            }
        } else if (sdk_is(&it->atoms[0], "secondary")) {
            if (!parse_str_item(it, w_secondary, sizeof w_secondary, &d, "secondary", why, why_len)) goto mistake;
            has_secondary = 1;
        } else if (sdk_is(&it->atoms[0], "fx")) {
            if (!parse_str_item(it, w_fx, sizeof w_fx, &d, "fx", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "fx_3rd")) {
            if (!parse_str_item(it, w_fx3, sizeof w_fx3, &d, "fx_3rd", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "reticle")) {
            if (!parse_str_item(it, w_reticle, sizeof w_reticle, &d, "reticle", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "icon")) {
            if (!parse_str_item(it, w_icon, sizeof w_icon, &d, "icon", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "category")) {
            if (!parse_str_item(it, w_cat, sizeof w_cat, &d, "category", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "toybox")) {
            if (!parse_bool_item(it, &toybox_on, &d, "toybox", why, why_len)) goto mistake;
        } else if (sdk_is(&it->atoms[0], "play_pickup_animation") || sdk_is(&it->atoms[0], "play_intro")) {
            if (!parse_bool_item(it, &play_intro, &d, w, why, why_len)) goto mistake;
            has_play_intro = 1;
        } else if (sdk_is(&it->atoms[0], "starting_ammo")) {
            double v;
            if (it->count != 2 || it->atoms[1].kind != SDK_A_NUMBER ||
                it->atoms[1].num < -1.0 || it->atoms[1].num > 1000000.0 ||
                floor(it->atoms[1].num) != it->atoms[1].num) {
                sdk_say(why, why_len, &d, it->line, "'starting_ammo' needs a whole number (-1 for weapon default, or >= 0).");
                goto mistake;
            }
            v = it->atoms[1].num;
            starting_ammo = (int)v;
            has_starting_ammo = 1;
        } else if (sdk_is(&it->atoms[0], "edit")) {
            sdk_say(why, why_len, &d, it->line, "'edit' takes a brace block, as in 'edit { key = value; }'.");
            goto mistake;
        } else if (sdk_is(&it->atoms[0], "mod")) {
            sdk_say(why, why_len, &d, it->line, "'mod' takes an identifier and brace block, as in 'mod alt { ... }'.");
            goto mistake;
        } else {
            const char *near = it->atoms[0].kind == SDK_A_WORD
                ? sdk_nearest(it->atoms[0].p, it->atoms[0].n, WEAPON_FIELDS, sizeof WEAPON_FIELDS / sizeof WEAPON_FIELDS[0])
                : NULL;
            if (near)
                sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a weapon; the nearest is '%s'.", w, near);
            else
                sdk_say(why, why_len, &d, it->line, "'%s' is not a field of a weapon.", w);
            goto mistake;
        }
    }

    def_name = sh_sdk_decl_name(path);
    if (def_name && def_name[0]) copyz(out->weapon_name, sizeof out->weapon_name, def_name);
    else copyz(out->weapon_name, sizeof out->weapon_name, "weapon");
    free(def_name);
    def_name = NULL;

    snprintf(out->pickup_name, sizeof out->pickup_name, "%s_pickup", out->weapon_name);
    snprintf(out->drop_name, sizeof out->drop_name, "%s_drop", out->weapon_name);
    out->toybox = toybox_on;
    wr_names(&rig, out->weapon_name);
    if (!w_family[0]) copyz(w_family, sizeof w_family, rig.key);
    if (rig.group) {
        if (w_subweb[0]) {
            sdk_say(why, why_len, &d, rig.group->line, "Remove 'subweb' when the viewmodel block supplies its own clips.");
            goto mistake;
        }
        copyz(w_vm, sizeof w_vm, rig.view);
        copyz(w_subweb, sizeof w_subweb, rig.key);
        if (!w_wm[0]) sdk_text(rig.model, w_wm, sizeof w_wm);
        append_need(&nb, "handsSubweb", rig.web);
        append_need(&nb, "md6Def", rig.hands_def);
        append_need(&nb, "md6Def", rig.body_def);
    }

    /* Deterministic 8-hex suffix for `#str_` keys derived from logical decl name. */
    {
        sh_sha256 h;
        char full[17];
        sh_sha256_init(&h);
        sh_sha256_update(&h, "wpn\n", 4);
        sh_sha256_update(&h, out->weapon_name, strlen(out->weapon_name));
        sh_sha256_hex(&h, full, 16);
        memcpy(hex8, full, 8);
        hex8[8] = 0;
    }

    if (w_name[0]) {
        snprintf(str_key, sizeof str_key, "sh_wpn_%s_name", hex8);
        if (!register_tag(out, str_key, w_name, name_tag, sizeof name_tag)) goto oom;
        if (!wnode_set_quoted_path(root, "displayName", name_tag)) goto oom;
    } else if (toybox_on) {
        const char *leaf = strrchr(out->weapon_name, '/');
        snprintf(str_key, sizeof str_key, "sh_wpn_%s_name", hex8);
        if (!register_tag(out, str_key, leaf ? leaf + 1 : out->weapon_name, name_tag, sizeof name_tag)) goto oom;
    }
    if (w_desc[0]) {
        snprintf(str_key, sizeof str_key, "sh_wpn_%s_desc", hex8);
        if (!register_tag(out, str_key, w_desc, desc_tag, sizeof desc_tag)) goto oom;
        if (!wnode_set_quoted_path(root, "description", desc_tag)) goto oom;
    }
    if (w_cat[0]) {
        snprintf(str_key, sizeof str_key, "sh_wpn_%s_cat", hex8);
        if (!register_tag(out, str_key, w_cat, cat_tag, sizeof cat_tag)) goto oom;
    }

    if (toybox_on) {
        if (!wnode_set_quoted_path(root, "entityDef", out->drop_name)) goto oom;
    }
    if (w_vm[0]) {
        if (!wnode_set_quoted_path(root, "handsModelMD6", w_vm)) goto oom;
        append_need(&nb, "md6Def", w_vm);
    }
    if (w_wm[0]) {
        if (!wnode_set_quoted_path(root, "thirdPersonMD6", w_wm)) goto oom;
        append_need(&nb, "md6Def", w_wm);
    }
    eff_pickup_model = w_pm[0] ? w_pm : w_wm;
    if (w_subweb[0]) {
        if (!wnode_set_quoted_path(root, "subweb_normal", w_subweb)) goto oom;
    }
    if (w_ammo[0]) {
        if (!wnode_set_quoted_path(root, "initialAmmoDecl", w_ammo)) goto oom;
        if (!wnode_set_quoted_path(root, "validAmmoClips.item[0].validAmmoDecl", w_ammo)) goto oom;
        append_need(&nb, "ammo", w_ammo);
    }
    if (clip) {
        char count[32];
        if (!w_ammo[0]) {
            sdk_say(why, why_len, &d, sdk_find(d.root, "clip")->line, "Give this weapon an 'ammo' declaration for its clip.");
            goto mistake;
        }
        snprintf(count, sizeof count, "%d", clip);
        /* The weapon owns its magazine. Reserve grants and limits belong to
         * the ammo declaration. An edit can specialize a per-shell reload. */
        if (!wnode_set_scalar_path(root, "noAmmoCache", "false") ||
            !wnode_set_scalar_path(root, "infiniteAmmo", "false") ||
            !wnode_set_scalar_path(root, "validAmmoClips.num", "1") ||
            !wnode_set_scalar_path(root, "validAmmoClips.item[0].clipSize", count) ||
            !wnode_set_scalar_path(root, "validAmmoClips.item[0].ammoPerReload", count) ||
            !wnode_set_scalar_path(root, "validAmmoClips.item[0].ammoPerShot", "1")) goto oom;
    }
    if (has_fire_interval) {
        char num[32];
        sdk_fmt(num, sizeof num, fire_interval);
        if (!wnode_set_scalar_path(root, "firingInterval", num)) goto oom;
    }
    if (slot >= 0) {
        char grp[48];
        snprintf(grp, sizeof grp, "WEAPONSELECTIONGROUP_%d", slot);
        if (!wnode_set_quoted_path(root, "weaponSelectionGroup", grp)) goto oom;
    }
    if (w_family[0]) {
        if (!wnode_set_quoted_path(root, "snapWeaponFamily", w_family)) goto oom;
    }
    if (has_secondary) {
        if (!_stricmp(w_secondary, "NULL") || !_stricmp(w_secondary, "none")) {
            if (!wnode_set_scalar_path(root, "secondaryFireDecl", "NULL")) goto oom;
        } else {
            if (!wnode_set_quoted_path(root, "secondaryFireDecl", w_secondary)) goto oom;
            append_need(&nb, "weapon", w_secondary);
        }
    }
    if (w_fx[0]) {
        if (!wnode_set_quoted_path(root, "weaponFX", w_fx)) goto oom;
        append_need(&nb, "fx", w_fx);
    }
    if (w_fx3[0]) {
        if (!wnode_set_quoted_path(root, "thirdPersonWeaponFX", w_fx3)) goto oom;
        append_need(&nb, "fx", w_fx3);
    }
    if (w_reticle[0]) {
        if (!wnode_set_quoted_path(root, "reticle", w_reticle)) goto oom;
        append_need(&nb, "weaponReticle", w_reticle);
    }
    if (w_icon[0]) {
        if (!wnode_set_quoted_path(root, "icon", w_icon)) goto oom;
        if (!wnode_set_quoted_path(root, "iconDetails", w_icon)) goto oom;
    }
    if (has_play_intro) {
        if (!wnode_set_scalar_path(root, "useIntroBringUp", play_intro ? "true" : "false")) goto oom;
    }

    append_need(&nb, "weapon", base_decl);

    /* Merge raw top-level `edit { ... }` escape-hatch blocks. */
    for (i = 0; i < nedits; i++) {
        wpn_rlx rlx;
        rlx.t = edits[i].body;
        rlx.len = edits[i].len;
        rlx.pos = 0;
        rlx.line = edits[i].line;
        rlx.file = base;
        rlx.why = why;
        rlx.why_len = why_len;
        rlx.oom = 0;
        if (!merge_raw_edit(&rlx, root, 0)) {
            if (rlx.oom) goto oom;
            goto mistake;
        }
    }

    /* Ensure co-op guests spawn weapons/weaponent with a matching static model. */
    if (w_wm[0] && !wnode_has_key(root, "weaponEntityDef")) {
        snprintf(out->weaponent_name, sizeof out->weaponent_name, "%s_3p", out->weapon_name);
        if (!wnode_set_quoted_path(root, "weaponEntityDef", out->weaponent_name)) goto oom;
        out->weaponent_text = emit_weaponent_decl(w_wm);
        if (!out->weaponent_text) goto oom;
        append_need(&nb, "entityDef", "weapons/weaponent");
        append_provide(&nb, "entityDef", out->weaponent_name);
    }

    out->weapon_text = emit_weapon_decl(base_decl, root, &out->weapon_len);
    if (!out->weapon_text) goto oom;
    append_provide(&nb, "weapon", out->weapon_name);

    out->spawner_text = emit_spawner_entitydef(name_tag, out->pickup_name, out->drop_name,
                                               out->weapon_name, eff_pickup_model, toybox_on,
                                               has_play_intro, play_intro,
                                               has_starting_ammo, starting_ammo,
                                               &out->spawner_len);
    if (!out->spawner_text) goto oom;

    if (toybox_on) {
        out->propitem_text = emit_propitem_decl(out->weapon_name);
        out->pickup_text   = emit_pickup_entitydef("coop/pickup/default", out->weapon_name, eff_pickup_model, 1);
        out->drop_text     = emit_pickup_entitydef("coop/pickup/default_drop", out->weapon_name, eff_pickup_model, 0);
        out->sedef_text    = emit_weapon_sedef(out->weapon_name, name_tag, desc_tag,
                                               cat_tag, w_icon, eff_pickup_model);
        if (!out->propitem_text || !out->pickup_text || !out->drop_text || !out->sedef_text)
            goto oom;
        append_provide(&nb, "snapeditorentitydef", out->weapon_name);
        append_provide(&nb, "propItem", out->weapon_name);
        append_provide(&nb, "entityDef", out->pickup_name);
        append_provide(&nb, "entityDef", out->drop_name);
    }

    /* Compile optional `mod <id> { ... }` child blocks. */
    if (nmods > 0) {
        out->variants = (sh_wpn_variant *)calloc(nmods, sizeof *out->variants);
        if (!out->variants) goto oom;
        for (i = 0; i < nmods; i++) {
            int vr = compile_variant(path, &mods[i], hex8, out->weapon_name, eff_pickup_model,
                                     cat_tag, w_icon, toybox_on, has_play_intro, play_intro,
                                     has_starting_ammo, starting_ammo,
                                     out, &out->variants[i],
                                     &nb, why, why_len);
            out->nvariants = i + 1;
            if (vr == SH_LOOK_OOM) goto oom;
            if (vr != SH_LOOK_CHANGED) goto mistake;
        }
    }

    if (nb.oom) goto oom;
    if (needs && nb.n) *needs = nb.p; else free(nb.p);
    wnode_free(root);
    sdk_doc_free(&d);
    free(edits);
    free(mods);
    free(cleaned);
    return SH_LOOK_CHANGED;

oom:
    free(nb.p);
    wnode_free(root);
    sdk_doc_free(&d);
    free(edits);
    free(mods);
    free(cleaned);
    sh_sdk_weapon_free(out);
    return SH_LOOK_OOM;

mistake:
    free(nb.p);
    wnode_free(root);
    sdk_doc_free(&d);
    free(edits);
    free(mods);
    free(cleaned);
    sh_sdk_weapon_free(out);
    return SH_LOOK_MISTAKE;
}

void sh_sdk_weapon_free(sh_weapon_result *res)
{
    size_t i;
    if (!res) return;
    free(res->weapon_text);
    free(res->weaponent_text);
    free(res->spawner_text);
    free(res->propitem_text);
    free(res->pickup_text);
    free(res->drop_text);
    free(res->sedef_text);
    for (i = 0; i < res->nvariants; i++) {
        free(res->variants[i].weapon_text);
        free(res->variants[i].propitem_text);
        free(res->variants[i].pickup_text);
        free(res->variants[i].drop_text);
        free(res->variants[i].spawner_text);
        free(res->variants[i].sedef_text);
    }
    free(res->variants);
    for (i = 0; i < res->nstrings; i++) free(res->strings[i].text);
    free(res->strings);
    memset(res, 0, sizeof *res);
}

static int path_is_weapon_decl(const char *path)
{
    const char *head = "generated/decls/weapon/";
    size_t hn = strlen(head), n = path ? strlen(path) : 0, i;
    for (i = 0; i + hn <= n; i++)
        if (!_strnicmp(path + i, head, hn) && (i == 0 || path[i - 1] == '/' || path[i - 1] == '\\'))
            return 1;
    return 0;
}

int sh_sdk_weapon_compile(const char *path, const char *text, size_t len,
                          char **out, size_t *out_len,
                          char *why, size_t why_len, char **needs)
{
    sh_weapon_result res;
    int r;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    r = sh_sdk_weapon_build(path, text, len, &res, why, why_len, needs);
    if (r != SH_LOOK_CHANGED) {
        sh_sdk_weapon_free(&res);
        return r;
    }
    if (out) {
        if (path_is_weapon_decl(path)) {
            *out = res.weapon_text;
            if (out_len) *out_len = res.weapon_len;
            res.weapon_text = NULL;
        } else {
            *out = res.spawner_text;
            if (out_len) *out_len = res.spawner_len;
            res.spawner_text = NULL;
        }
    }
    sh_sdk_weapon_free(&res);
    return SH_LOOK_CHANGED;
}
