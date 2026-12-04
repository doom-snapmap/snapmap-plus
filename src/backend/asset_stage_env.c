/* Asset Workbench stage "env" (Track 5, Environment & Lighting): env presets, light materials, light atlas
 * images and the table decls that animate them. Read-only; runs on the asset worker thread (STAGE_CONTRACT.md).
 *
 * Actions:
 *   env_info      the env decl's renderParms, own and resolved through its inherit chain, its images, and the
 *                 SnapMap editor's default environment (snapmap/base) resolved the same way for comparison.
 *   light_info    a light material (lights/, lights_blended/) or an atlas-only light image: projection and
 *                 falloff images, blend mode, atlas placement, the tables it reads and, when its colour
 *                 expressions are plain arithmetic over time and tables, the flicker they produce.
 *   light_cookie  args {image?, max?}: a light image decoded to a small grey (BC4) or RGBA picture, base64.
 *   table_samples args {table, count?}: one table decl parsed as the engine parses it and sampled over one period.
 *   table_list    args {filter?}: table decl names containing filter, for the flicker picker.
 *
 * Table semantics follow build 13954591 (VK): the parser FUN_1417f62e0 (snap, clamp, spline, min, max, left,
 * right, a brace list of `y` or `x:y`, at most 64 points, values outside 0..1 renormalised into min/max), the
 * finaliser FUN_140283f10 (sort by x; when the last x passes 1 it is scaled to 1, or to (n-1)/n for a clamped
 * table; the wrap gap is 1 - last x), AlgoCurveEval 0x140284410 (clamp, snap step, linear, or the Catmull-Rom
 * basis of FUN_140283d50) and FUN_140284390 (the result is lerp(min, max, curve)). left and right are stored but
 * not read by the evaluator. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset_inspect.h"
#include "asset_export.h"
#include "bcn.h"

#define ENV_DECL_MAX     (256u * 1024u)   /* env and light decls are a few KB; tables under 4 KB */
#define ENV_PARMS_MAX    512
#define ENV_KEY_MAX      64
#define ENV_STR_MAX      192
#define ENV_PARENTS_MAX  8
#define ENV_CHAIN_MAX    16
#define ENV_BLOCKS_MAX   32
#define TABLE_POINTS_MAX 64
#define TABLE_SAMPLES_DEF 128
#define LIGHT_LINES_MAX  512
#define LIGHT_TABLES_MAX 32
#define FLICKER_SAMPLES  240
#define COOKIE_MAX_DEF   128
#define IMAGE_READ_MAX   (8u * 1024u * 1024u)
#define BASELINE_ENV     "snapmap/base"
#define BIM_DIM_MAX      16384u
#define ENV_PI           3.14159265358979323846f

/* ---- small JSON writers ---- */

static void json_num(sh_text_buf *out, double v)
{
    char n[40];
    if (!isfinite(v)) v = 0.0;
    if (v == 0.0) v = 0.0;   /* no "-0" */
    _snprintf_s(n, sizeof n, _TRUNCATE, "%.6g", v);
    sh_text_append_str(out, n);
}

static void json_bool(sh_text_buf *out, int b) { sh_text_append_str(out, b ? "true" : "false"); }

static void json_floats(sh_text_buf *out, const float *v, int n)
{
    sh_text_append(out, "[", 1);
    for (int i = 0; i < n; i++) {
        if (i) sh_text_append(out, ",", 1);
        json_num(out, v[i]);
    }
    sh_text_append(out, "]", 1);
}

static const char *source_of(int box) { return box ? "campaign" : "snapmap"; }

static int arg_bool(const sh_asset_request *req, const char *key, int def)
{
    const char *v = req && req->args ? sh_json_object_get(req->args, key) : NULL;
    if (!v) return def;
    if (strcmp(v, "true") == 0) return 1;
    if (strcmp(v, "false") == 0) return 0;
    return def;
}

/* The box flag of the request (0 when it names none), so linked reads prefer the same container. */
static int box_flag(const sh_asset_request *req)
{
    return req->kind & (SH_ASSET_FLAG_SNAPMAP | SH_ASSET_FLAG_CAMPAIGN);
}

/* Reads one decl as NUL-terminated text. Returns 1 with *text owned. */
static int read_decl(int kind, const char *name, sh_imgpreview_record *rec, char **text, size_t *len)
{
    unsigned char *bytes = NULL;
    size_t n = 0;
    *text = NULL;
    if (sh_imgpreview_read_record(kind, name, ENV_DECL_MAX, rec, &bytes, &n) != SH_IMGPREVIEW_READ_OK) return 0;
    char *t = (char *)realloc(bytes, n + 1);
    if (!t) { free(bytes); return 0; }
    t[n] = 0;
    for (size_t i = 0; i < n; i++) if (!t[i]) t[i] = ' ';
    *text = t;
    if (len) *len = n;
    return 1;
}

/* ---- line helpers ---- */

typedef struct { const char *p; size_t n; } span;

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }

static span trim(const char *p, size_t n)
{
    while (n && is_space(*p)) { p++; n--; }
    while (n && is_space(p[n - 1])) n--;
    span s = { p, n };
    return s;
}

/* Next line of text (without its line feed); returns 0 at the end. */
static int next_line(const char **at, const char *end, span *line)
{
    const char *p = *at;
    if (p >= end) return 0;
    const char *e = memchr(p, '\n', (size_t)(end - p));
    if (!e) e = end;
    *line = trim(p, (size_t)(e - p));
    *at = e < end ? e + 1 : end;
    return 1;
}

static void copy_span(char *out, size_t cap, const char *p, size_t n)
{
    if (!cap) return;
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = 0;
}

static int span_is(span s, const char *word)
{
    size_t n = strlen(word);
    return s.n == n && _strnicmp(s.p, word, n) == 0;
}

/* First word of a line ([A-Za-z0-9_.]) and the trimmed rest. */
static void split_word(span line, span *word, span *rest)
{
    size_t i = 0;
    while (i < line.n && !is_space(line.p[i]) && line.p[i] != '{' && line.p[i] != '=' && line.p[i] != '}') i++;
    word->p = line.p; word->n = i;
    *rest = trim(line.p + i, line.n - i);
}

/* Reads up to four numbers from "{ a, b, c }"; returns the count, or -1 when the braces hold anything else. */
static int parse_vector(span s, double *v, int cap)
{
    const char *p = s.p, *end = s.p + s.n;
    int n = 0;
    if (p >= end || *p != '{') return -1;
    p++;
    for (;;) {
        while (p < end && (is_space(*p) || *p == ',')) p++;
        if (p >= end) return -1;
        if (*p == '}') return n;
        char buf[48];
        size_t k = 0;
        while (p < end && k < sizeof buf - 1 && !is_space(*p) && *p != ',' && *p != '}') buf[k++] = *p++;
        buf[k] = 0;
        char *stop = NULL;
        double d = strtod(buf, &stop);
        if (!k || *stop) return -1;
        if (n < cap) v[n] = d;
        n++;
    }
}

static int parse_number(span s, double *v)
{
    char buf[48];
    char *stop = NULL;
    if (!s.n || s.n >= sizeof buf) return 0;
    copy_span(buf, sizeof buf, s.p, s.n);
    size_t n = strlen(buf);
    if (n && buf[n - 1] == ';') buf[n - 1] = 0;
    *v = strtod(buf, &stop);
    return stop != buf && *stop == 0;
}

/* ---- env decls ---- */

typedef struct env_parm {
    char   block[ENV_KEY_MAX]; /* top-level block name: "renderParms", "fog", "sky", "postProcess", ... */
    char   key[ENV_KEY_MAX];
    int    dims;               /* 1..4 numbers, or 0 for a string */
    double v[4];
    char   str[ENV_STR_MAX];
} env_parm;

typedef struct env_decl {
    env_parm parms[ENV_PARMS_MAX];
    int      count;
    char     parents[ENV_PARENTS_MAX][128];
    int      parent_count;
    int      allow_override;   /* -1 when the decl does not say */
    int      truncated;
} env_decl;

static env_parm *env_find(env_decl *d, const char *block, const char *key)
{
    for (int i = 0; i < d->count; i++)
        if (_stricmp(d->parms[i].block, block) == 0 && _stricmp(d->parms[i].key, key) == 0) return &d->parms[i];
    return NULL;
}

static void env_put(env_decl *d, const env_parm *p)
{
    env_parm *at = env_find(d, p->block, p->key);
    if (!at) {
        if (d->count >= ENV_PARMS_MAX) { d->truncated = 1; return; }
        at = &d->parms[d->count++];
    }
    *at = *p;
}

static void env_parse_parm(env_decl *d, const char *block, const char *subprefix, span word, span rest)
{
    env_parm p;
    memset(&p, 0, sizeof p);
    if (!word.n || !block || !block[0]) return;
    strncpy_s(p.block, sizeof p.block, block, _TRUNCATE);
    if (subprefix && subprefix[0]) {
        if (strlen(subprefix) + 1 + word.n >= ENV_KEY_MAX) return;
        _snprintf_s(p.key, sizeof p.key, _TRUNCATE, "%s/%.*s", subprefix, (int)word.n, word.p);
    } else {
        if (word.n >= ENV_KEY_MAX) return;
        copy_span(p.key, sizeof p.key, word.p, word.n);
    }
    if (rest.n && rest.p[0] == '=') rest = trim(rest.p + 1, rest.n - 1);
    if (rest.n && rest.p[rest.n - 1] == ';') rest = trim(rest.p, rest.n - 1);
    if (!rest.n) return;
    if (rest.p[0] == '{') {
        int n = parse_vector(rest, p.v, 4);
        if (n <= 0) return;
        p.dims = n > 4 ? 4 : n;
    } else if (parse_number(rest, &p.v[0])) {
        p.dims = 1;
    } else {
        if (rest.n >= 2 && rest.p[0] == '"' && rest.p[rest.n - 1] == '"') rest = trim(rest.p + 1, rest.n - 2);
        p.dims = 0;
        copy_span(p.str, sizeof p.str, rest.p, rest.n);
    }
    env_put(d, &p);
}

static void env_add_parent(env_decl *d, span name)
{
    if (name.n >= 2 && name.p[0] == '"' && name.p[name.n - 1] == '"') name = trim(name.p + 1, name.n - 2);
    if (!name.n || name.n >= sizeof d->parents[0] || d->parent_count >= ENV_PARENTS_MAX) return;
    copy_span(d->parents[d->parent_count++], sizeof d->parents[0], name.p, name.n);
}

/* Strips trailing // comments outside quotes. */
static span env_strip_comment(span line)
{
    int in_q = 0;
    for (size_t i = 0; i + 1 < line.n; i++) {
        if (line.p[i] == '"') in_q = !in_q;
        else if (!in_q && line.p[i] == '/' && line.p[i + 1] == '/') return trim(line.p, i);
    }
    return line;
}

/* Builds nested sub-block key prefix for depths >= 3 (e.g. bnames[2]/bnames[3]). */
static void env_subprefix(char bnames[][ENV_KEY_MAX], int depth, char *out, size_t cap)
{
    size_t pos = 0;
    out[0] = 0;
    for (int i = 2; i < depth; i++) {
        if (!bnames[i][0]) continue;
        if (pos && pos + 1 < cap) out[pos++] = '/';
        size_t l = strlen(bnames[i]);
        if (pos + l >= cap) l = cap - pos - 1;
        memcpy(out + pos, bnames[i], l);
        pos += l;
        out[pos] = 0;
    }
}

/* Parses all top-level blocks of an env decl (renderParms, fog, sky, postProcess, lighting, etc.),
 * inherit blocks/assignments, and allowOverride in both key-value and `key = value;` dialects. */
static void env_parse(const char *text, size_t len, env_decl *d)
{
    enum { B_ROOT, B_INHERIT, B_BLOCK };
    int stack[16], depth = 0;
    char bnames[16][ENV_KEY_MAX];
    char pending_block[ENV_KEY_MAX] = {0};
    const char *at = text, *end = text + len;
    span line;
    memset(d, 0, sizeof *d);
    memset(bnames, 0, sizeof bnames);
    d->allow_override = -1;
    while (next_line(&at, end, &line)) {
        line = env_strip_comment(line);
        if (!line.n) continue;
        int top = depth ? stack[depth - 1] : B_ROOT;
        if (line.n == 1 && line.p[0] == '{') {
            int kind = B_ROOT;
            if (depth == 0) kind = B_ROOT;
            else if (pending_block[0]) kind = _stricmp(pending_block, "inherit") == 0 ? B_INHERIT : B_BLOCK;
            else kind = top == B_BLOCK ? B_BLOCK : B_ROOT;
            if (depth < 16) {
                stack[depth] = kind;
                strncpy_s(bnames[depth], sizeof bnames[0], pending_block, _TRUNCATE);
            }
            pending_block[0] = 0;
            depth++;
            continue;
        }
        if (line.p[0] == '}') { pending_block[0] = 0; if (depth) depth--; continue; }
        span word, rest;
        split_word(line, &word, &rest);
        /* "name {" or "name = {" opens a block. */
        span after_eq = rest;
        if (after_eq.n && after_eq.p[0] == '=') after_eq = trim(after_eq.p + 1, after_eq.n - 1);
        if (after_eq.n == 1 && after_eq.p[0] == '{') {
            int kind = (depth == 1 && span_is(word, "inherit")) ? B_INHERIT : B_BLOCK;
            if (depth < 16) {
                stack[depth] = kind;
                copy_span(bnames[depth], sizeof bnames[0], word.p, word.n);
            }
            pending_block[0] = 0;
            depth++;
            continue;
        }
        /* Bare word at depth 1 (not inside inherit) may precede a next-line '{' block header. */
        if (depth == 1 && !rest.n && !span_is(word, "allowOverride")) {
            copy_span(pending_block, sizeof pending_block, word.p, word.n);
            continue;
        }
        pending_block[0] = 0;
        if (span_is(word, "inherit") && rest.n && rest.p[0] == '{') {
            span inner = trim(rest.p + 1, rest.n >= 2 ? rest.n - 2 : 0);
            if (inner.n) env_add_parent(d, inner);
            continue;
        }
        if (span_is(word, "inherit") && rest.n && rest.p[0] == '=') {
            span v = trim(rest.p + 1, rest.n - 1);
            if (v.n && v.p[v.n - 1] == ';') v = trim(v.p, v.n - 1);
            env_add_parent(d, v);
            continue;
        }
        if (top == B_INHERIT) { env_add_parent(d, line); continue; }
        if (top == B_BLOCK && depth >= 2 && bnames[1][0]) {
            char sub[ENV_KEY_MAX];
            env_subprefix(bnames, depth, sub, sizeof sub);
            env_parse_parm(d, bnames[1], sub, word, rest);
            continue;
        }
        if (depth <= 1 && span_is(word, "allowOverride")) {
            span v = rest;
            if (v.n && v.p[0] == '=') v = trim(v.p + 1, v.n - 1);
            d->allow_override = v.n >= 4 && _strnicmp(v.p, "true", 4) == 0;
            continue;
        }
        if (depth == 1 && rest.n) {
            env_parse_parm(d, "root", "", word, rest);
        }
    }
}

typedef struct env_resolved {
    env_decl own;                       /* the decl itself */
    env_decl effective;                 /* parents first, then the decl */
    char     chain[ENV_CHAIN_MAX][128]; /* the decl, then each ancestor read */
    int      chain_count;
    int      missing_parent;            /* an inherited name could not be read */
} env_resolved;

static int env_chain_has(const env_resolved *r, const char *name)
{
    for (int i = 0; i < r->chain_count; i++) if (_stricmp(r->chain[i], name) == 0) return 1;
    return 0;
}

/* Merges `name` and its ancestors into r->effective (ancestors first). */
static void env_merge(env_resolved *r, int kind, const char *name, int depth, env_decl *scratch)
{
    sh_imgpreview_record rec;
    char *text = NULL;
    size_t len = 0;
    if (depth >= ENV_CHAIN_MAX - 1 || r->chain_count >= ENV_CHAIN_MAX || env_chain_has(r, name)) return;
    if (!read_decl(kind, name, &rec, &text, &len)) { r->missing_parent = 1; return; }
    copy_span(r->chain[r->chain_count], sizeof r->chain[0], rec.name, strlen(rec.name));
    r->chain_count++;
    env_parse(text, len, scratch);
    free(text);
    env_decl *mine = (env_decl *)malloc(sizeof *mine);
    if (!mine) return;
    *mine = *scratch;
    for (int i = 0; i < mine->parent_count; i++) env_merge(r, kind, mine->parents[i], depth + 1, scratch);
    for (int i = 0; i < mine->count; i++) env_put(&r->effective, &mine->parms[i]);
    free(mine);
}

/* Resolves one env: its own parms from `text`, then the inherit chain read with the same container preference. */
static int env_resolve(int kind, const char *name, const char *text, size_t len, env_resolved *r)
{
    env_decl *scratch = (env_decl *)malloc(sizeof *scratch);
    if (!scratch) return 0;
    memset(r, 0, sizeof *r);
    env_parse(text, len, &r->own);
    copy_span(r->chain[0], sizeof r->chain[0], name, strlen(name));
    r->chain_count = 1;
    for (int i = 0; i < r->own.parent_count; i++) env_merge(r, kind, r->own.parents[i], 1, scratch);
    for (int i = 0; i < r->own.count; i++) env_put(&r->effective, &r->own.parms[i]);
    r->effective.truncated |= r->own.truncated;
    free(scratch);
    return 1;
}

static void json_parm_value(sh_text_buf *out, const env_parm *p)
{
    if (!p->dims) { sh_asset_json_string(out, p->str); return; }
    if (p->dims == 1) { json_num(out, p->v[0]); return; }
    sh_text_append(out, "[", 1);
    for (int i = 0; i < p->dims; i++) { if (i) sh_text_append(out, ",", 1); json_num(out, p->v[i]); }
    sh_text_append(out, "]", 1);
}

static void json_parms_block(sh_text_buf *out, const env_decl *d, const char *block)
{
    int any = 0;
    sh_text_append(out, "{", 1);
    for (int i = 0; i < d->count; i++) {
        if (_stricmp(d->parms[i].block, block) != 0) continue;
        sh_asset_json_key(out, d->parms[i].key, any++ > 0);
        json_parm_value(out, &d->parms[i]);
    }
    sh_text_append(out, "}", 1);
}

static void json_parms(sh_text_buf *out, const env_decl *d)
{
    json_parms_block(out, d, "renderParms");
}

static void json_blocks(sh_text_buf *out, const env_decl *d)
{
    const char *names[ENV_BLOCKS_MAX];
    int nb = 0;
    for (int i = 0; i < d->count && nb < ENV_BLOCKS_MAX; i++) {
        int seen = 0;
        for (int b = 0; b < nb; b++) if (_stricmp(names[b], d->parms[i].block) == 0) { seen = 1; break; }
        if (!seen) names[nb++] = d->parms[i].block;
    }
    sh_text_append(out, "{", 1);
    for (int b = 0; b < nb; b++) {
        sh_asset_json_key(out, names[b], b > 0);
        json_parms_block(out, d, names[b]);
    }
    sh_text_append(out, "}", 1);
}

/* A string parm naming an image: bloomDustMap, userEnvMap, any other "...Map". */
static int env_is_image_key(const char *key)
{
    size_t n = strlen(key);
    return n > 3 && _stricmp(key + n - 3, "map") == 0;
}

static void json_env_images(sh_text_buf *out, const env_decl *d)
{
    int any = 0;
    sh_text_append(out, "[", 1);
    for (int i = 0; i < d->count; i++) {
        const env_parm *p = &d->parms[i];
        if (p->dims || !p->str[0] || !env_is_image_key(p->key)) continue;
        sh_imgpreview_record rec;
        if (any++) sh_text_append(out, ",", 1);
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "key", 0);    sh_asset_json_string(out, p->key);
        sh_asset_json_key(out, "name", 1);   sh_asset_json_string(out, p->str);
        sh_asset_json_key(out, "listed", 1); json_bool(out, sh_imgpreview_lookup(SH_ASSET_IMAGE, p->str, &rec));
        sh_text_append(out, "}", 1);
    }
    sh_text_append(out, "]", 1);
}

static int env_info(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    char *text = NULL;
    size_t len = 0;
    unsigned char *bytes = NULL;
    if (!sh_asset_read(req, ENV_DECL_MAX, &rec, &bytes, &len, why, why_cap)) return 0;
    if (_stricmp(rec.type, "env") != 0) {
        free(bytes);
        return sh_asset_fail(why, why_cap, "This asset is not an environment.");
    }
    text = (char *)realloc(bytes, len + 1);
    if (!text) { free(bytes); return sh_asset_fail(why, why_cap, "There was not enough memory to read this environment."); }
    text[len] = 0;

    env_resolved *r = (env_resolved *)malloc(sizeof *r), *base = NULL;
    if (!r || !env_resolve(SH_ASSET_ENV | box_flag(req), rec.name, text, len, r)) {
        free(r); free(text);
        return sh_asset_fail(why, why_cap, "There was not enough memory to read this environment.");
    }
    free(text);
    if (!r->own.count && !r->own.parent_count) {
        free(r);
        return sh_asset_fail(why, why_cap, "This environment has no settings the Workbench can read.");
    }

    int with_base = arg_bool(req, "baseline", 1);
    sh_imgpreview_record base_rec;
    if (with_base) {
        char *btext = NULL;
        size_t blen = 0;
        if (read_decl(SH_ASSET_ENV | SH_ASSET_FLAG_SNAPMAP, BASELINE_ENV, &base_rec, &btext, &blen)) {
            base = (env_resolved *)malloc(sizeof *base);
            if (base && !env_resolve(SH_ASSET_ENV | SH_ASSET_FLAG_SNAPMAP, base_rec.name, btext, blen, base)) {
                free(base); base = NULL;
            }
            free(btext);
        }
    }

    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    sh_asset_json_key(out, "inherits", 1);
    sh_text_append(out, "[", 1);
    for (int i = 0; i < r->own.parent_count; i++) {
        if (i) sh_text_append(out, ",", 1);
        sh_asset_json_string(out, r->own.parents[i]);
    }
    sh_text_append(out, "]", 1);
    sh_asset_json_key(out, "chain", 1);
    sh_text_append(out, "[", 1);
    for (int i = 0; i < r->chain_count; i++) {
        if (i) sh_text_append(out, ",", 1);
        sh_asset_json_string(out, r->chain[i]);
    }
    sh_text_append(out, "]", 1);
    sh_asset_json_key(out, "missingParent", 1); json_bool(out, r->missing_parent);
    if (r->own.allow_override >= 0) { sh_asset_json_key(out, "allowOverride", 1); json_bool(out, r->own.allow_override); }
    sh_asset_json_key(out, "truncated", 1); json_bool(out, r->effective.truncated);
    sh_asset_json_key(out, "own", 1);       json_parms(out, &r->own);
    sh_asset_json_key(out, "effective", 1); json_parms(out, &r->effective);
    sh_asset_json_key(out, "ownBlocks", 1); json_blocks(out, &r->own);
    sh_asset_json_key(out, "blocks", 1);    json_blocks(out, &r->effective);
    sh_asset_json_key(out, "images", 1);    json_env_images(out, &r->effective);
    sh_asset_json_key(out, "baseline", 1);
    if (base) {
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "name", 0);   sh_asset_json_string(out, base_rec.name);
        sh_asset_json_key(out, "source", 1); sh_asset_json_string(out, source_of(base_rec.box));
        sh_asset_json_key(out, "effective", 1); json_parms(out, &base->effective);
        sh_text_append(out, "}", 1);
    } else {
        sh_text_append_str(out, "null");
    }
    sh_text_append(out, "}", 1);
    free(base);
    free(r);
    return 1;
}

/* ---- table decls ---- */

typedef struct env_table {
    char  name[128];
    int   box, patched;
    int   n;
    float x[TABLE_POINTS_MAX], y[TABLE_POINTS_MAX];
    float min, max, left, right;
    float gap;
    int   snap, clamp, spline, truncated, empty;
} env_table;

/* Table text tokens: words, numbers, and the single characters { } , : */
typedef struct tlex { const char *p, *end; } tlex;

static int tlex_next(tlex *lx, char *tok, size_t cap)
{
    while (lx->p < lx->end && is_space(*lx->p)) lx->p++;
    if (lx->p >= lx->end) return 0;
    char c = *lx->p;
    if (c == '{' || c == '}' || c == ',' || c == ':') { tok[0] = c; tok[1] = 0; lx->p++; return 1; }
    size_t k = 0;
    while (lx->p < lx->end && !is_space(*lx->p) && !strchr("{},:", *lx->p)) {
        if (k + 1 < cap) tok[k++] = *lx->p;
        lx->p++;
    }
    tok[k] = 0;
    return 1;
}

static int tok_number(const char *tok, float *v)
{
    char *stop = NULL;
    double d = strtod(tok, &stop);
    if (stop == tok || *stop) return 0;
    *v = (float)d;
    return 1;
}

/* Parses the body of a table decl the way FUN_1417f62e0 does. Returns 1 when at least one point was read. */
static int table_parse(const char *text, size_t len, env_table *t)
{
    tlex lx = { text, text + len };
    char tok[64];
    float lo = 1e30f, hi = -1e30f;
    t->n = 0; t->min = 0.0f; t->max = 1.0f; t->left = 0.0f; t->right = 0.0f;
    t->snap = t->clamp = t->spline = t->truncated = 0;
    /* The decl's own opening brace. */
    if (!tlex_next(&lx, tok, sizeof tok) || strcmp(tok, "{") != 0) return 0;
    while (tlex_next(&lx, tok, sizeof tok) && strcmp(tok, "}") != 0) {
        float v;
        if (_stricmp(tok, "snap") == 0) t->snap = 1;
        else if (_stricmp(tok, "clamp") == 0) t->clamp = 1;
        else if (_stricmp(tok, "spline") == 0) t->spline = 1;
        else if (_stricmp(tok, "min") == 0 || _stricmp(tok, "max") == 0 ||
                 _stricmp(tok, "left") == 0 || _stricmp(tok, "right") == 0) {
            char key[8];
            strncpy_s(key, sizeof key, tok, _TRUNCATE);
            if (!tlex_next(&lx, tok, sizeof tok) || !tok_number(tok, &v)) return 0;
            if (_stricmp(key, "min") == 0) t->min = v;
            else if (_stricmp(key, "max") == 0) t->max = v;
            else if (_stricmp(key, "left") == 0) t->left = v;
            else t->right = v;
        } else if (strcmp(tok, "{") == 0) {
            float counter = 0.0f;
            for (;;) {
                float a, b, x, y;
                if (!tlex_next(&lx, tok, sizeof tok)) return 0;
                if (strcmp(tok, "}") == 0) break;                 /* an empty list */
                if (!tok_number(tok, &a)) return 0;
                if (!tlex_next(&lx, tok, sizeof tok)) return 0;
                if (strcmp(tok, ":") == 0) {
                    if (!tlex_next(&lx, tok, sizeof tok) || !tok_number(tok, &b)) return 0;
                    x = a; y = b;
                    if (!tlex_next(&lx, tok, sizeof tok)) return 0;
                } else {
                    x = counter; y = a;
                }
                if (t->n >= TABLE_POINTS_MAX) { t->truncated = 1; }
                else {
                    t->x[t->n] = x; t->y[t->n] = y; t->n++;
                    if (y < lo) lo = y;
                    if (y > hi) hi = y;
                }
                counter = x + 1.0f;
                if (strcmp(tok, "}") == 0) break;
                if (strcmp(tok, ",") != 0) return 0;
            }
        } else {
            return 0;   /* "unknown token" */
        }
    }
    if (!t->n) return 0;
    /* Values outside 0..1 are renormalised and min/max carry the range. */
    if (lo < 0.0f || hi > 1.0f) {
        float range = hi - lo;
        for (int i = 0; i < t->n; i++) t->y[i] = range != 0.0f ? (t->y[i] - lo) / range : 0.0f;
        t->min = t->min * range + lo;
        t->max = t->max * range + lo;
    }
    if (t->spline && t->snap) t->snap = 0;
    /* Finalise: sort by x, fit the last x to the period, note the wrap gap. */
    for (int i = 1; i < t->n; i++) {
        float xv = t->x[i], yv = t->y[i];
        int j = i - 1;
        while (j >= 0 && t->x[j] > xv) { t->x[j + 1] = t->x[j]; t->y[j + 1] = t->y[j]; j--; }
        t->x[j + 1] = xv; t->y[j + 1] = yv;
    }
    if (t->n > 1 && t->x[t->n - 1] > 1.0f) {
        float last = t->x[t->n - 1];
        float target = t->clamp ? (float)(t->n - 1) / (float)t->n : 1.0f;
        for (int i = 0; i < t->n; i++) t->x[i] = target / last * t->x[i];
    }
    t->gap = 1.0f - t->x[t->n - 1];
    return 1;
}

/* Point position k, extended past the ends as FUN_1402845a0 does (one period is last x + gap = 1). */
static float table_x(const env_table *t, int k)
{
    int n = t->n, last = n - 1;
    if (k < 0) {
        if (!t->clamp) {
            int m = ((k % n) + n) % n;
            return (float)(k / n) * (t->gap + t->x[0]) - ((t->gap + t->x[0]) - t->x[m]);
        }
        return (t->x[1] - t->x[0]) * (float)k + t->x[0];
    }
    if (k <= last) return t->x[k];
    if (!t->clamp) return (t->x[last] + t->gap) * (float)(k / n) + t->x[k % n];
    return (t->x[last] - t->x[n - 2]) * (float)(k - last) + t->x[last];
}

/* Point value k, extended as FUN_140284680 does: wrapped for a looping table, held for a clamped one. */
static float table_y(const env_table *t, int k)
{
    int n = t->n;
    if (k < 0) return t->clamp ? t->y[0] : t->y[((k % n) + n) % n];
    if (k > n - 1) return t->clamp ? t->y[n - 1] : t->y[k % n];
    return t->y[k];
}

/* The first index whose x is at or past tm (n when tm passes the last point). */
static int table_find(const env_table *t, float tm)
{
    int i = 0;
    while (i < t->n && t->x[i] < tm) i++;
    return i;
}

/* The curve's value at time `s` in 0..1 terms (AlgoCurveEval), before min/max. */
static float table_curve(const env_table *t, float s)
{
    int n = t->n;
    if (n < 1) return 0.0f;
    if (n == 1) return t->y[0];
    float tm;
    if (t->clamp) {
        tm = s < t->x[0] ? t->x[0] : s > t->x[n - 1] ? t->x[n - 1] : s;
    } else {
        float period = t->x[n - 1] + t->gap;
        tm = period > 0.0f ? s - floorf(s / period) * period : s;
    }
    if (t->spline) {
        int i = table_find(t, tm);
        float xa = table_x(t, i - 1), xb = table_x(t, i);
        float f = xb != xa ? (tm - xa) / (xb - xa) : 0.0f;
        float w[4];
        w[0] = ((2.0f - f) * f - 1.0f) * f * 0.5f;
        w[1] = ((f * 3.0f - 5.0f) * f * f + 2.0f) * 0.5f;
        w[2] = ((4.0f - f * 3.0f) * f + 1.0f) * f * 0.5f;
        w[3] = (f - 1.0f) * f * f * 0.5f;
        float v = 0.0f;
        for (int k = 0; k < 4; k++) v += table_y(t, i - 2 + k) * w[k];
        return v;
    }
    if (t->clamp) {
        if (s <= t->x[0]) return t->y[0];
        if (t->x[n - 1] <= s) return t->y[n - 1];
    }
    int i = table_find(t, tm);
    if (t->snap) return table_y(t, i - 1);
    float xb = table_x(t, i), xa = table_x(t, i - 1);
    if (xb == xa) return 0.0f;
    float f = (tm - xa) / (xb - xa);
    return (1.0f - f) * table_y(t, i - 1) + f * table_y(t, i);
}

/* The engine's table lookup (FUN_140284390): lerp(min, max, curve). */
static float table_value(const env_table *t, float s)
{
    float c = table_curve(t, s);
    return (1.0f - c) * t->min + t->max * c;
}

static int table_load(const char *name, int flag, env_table *t)
{
    sh_imgpreview_record rec;
    char *text = NULL;
    size_t len = 0;
    memset(t, 0, sizeof *t);
    int ok;
    if (sh_imgpreview_lookup(SH_ASSET_TABLE | flag, name, &rec) && rec.usz == 0) {
        /* A zero-byte table (two ship): the engine reads no points, so every lookup is min, 0. */
        t->max = 1.0f;
        t->gap = 1.0f;
        t->empty = 1;
        ok = _stricmp(rec.type, "table") == 0;
    } else {
        if (!read_decl(SH_ASSET_TABLE | flag, name, &rec, &text, &len)) return 0;
        ok = _stricmp(rec.type, "table") == 0 && table_parse(text, len, t);
        free(text);
    }
    copy_span(t->name, sizeof t->name, rec.name, strlen(rec.name));
    t->box = rec.box;
    t->patched = rec.patched;
    return ok;
}

static void json_table(sh_text_buf *out, const env_table *t, int count)
{
    float *samples = (float *)malloc(sizeof(float) * (size_t)count);
    float lo = 0.0f, hi = 0.0f;
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0);     sh_asset_json_string(out, t->name);
    sh_asset_json_key(out, "source", 1);   sh_asset_json_string(out, source_of(t->box));
    sh_asset_json_key(out, "min", 1);      json_num(out, t->min);
    sh_asset_json_key(out, "max", 1);      json_num(out, t->max);
    sh_asset_json_key(out, "left", 1);     json_num(out, t->left);
    sh_asset_json_key(out, "right", 1);    json_num(out, t->right);
    sh_asset_json_key(out, "snap", 1);     json_bool(out, t->snap);
    sh_asset_json_key(out, "clamp", 1);    json_bool(out, t->clamp);
    sh_asset_json_key(out, "spline", 1);   json_bool(out, t->spline);
    sh_asset_json_key(out, "truncated", 1); json_bool(out, t->truncated);
    sh_asset_json_key(out, "empty", 1);    json_bool(out, t->empty);
    sh_asset_json_key(out, "points", 1);
    sh_text_append(out, "[", 1);
    for (int i = 0; i < t->n; i++) {
        if (i) sh_text_append(out, ",", 1);
        sh_text_append(out, "[", 1); json_num(out, t->x[i]); sh_text_append(out, ",", 1);
        json_num(out, t->y[i]); sh_text_append(out, "]", 1);
    }
    sh_text_append(out, "]", 1);
    if (samples) {
        for (int i = 0; i < count; i++) {
            samples[i] = table_value(t, (float)i / (float)count);
            if (!i || samples[i] < lo) lo = samples[i];
            if (!i || samples[i] > hi) hi = samples[i];
        }
        sh_asset_json_key(out, "lo", 1); json_num(out, lo);
        sh_asset_json_key(out, "hi", 1); json_num(out, hi);
        sh_asset_json_key(out, "samples", 1); json_floats(out, samples, count);
        free(samples);
    } else {
        out->oom = 1;
    }
    sh_text_append(out, "}", 1);
}

static int table_samples(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    char name[160];
    long long count = TABLE_SAMPLES_DEF;
    env_table *t;
    if (!sh_asset_arg_string(req, "table", name, sizeof name) || !name[0])
        return sh_asset_fail(why, why_cap, "Choose a table to sample.");
    sh_asset_arg_int(req, "count", 2, 1024, &count);
    t = (env_table *)malloc(sizeof *t);
    if (!t) return sh_asset_fail(why, why_cap, "There was not enough memory to read this table.");
    if (!table_load(name, box_flag(req), t)) {
        sh_imgpreview_record rec;
        int listed = sh_imgpreview_lookup(SH_ASSET_TABLE, name, &rec);
        free(t);
        return listed ? sh_asset_fail(why, why_cap, "The table \"%s\" could not be read as a curve.", name)
                      : sh_asset_fail(why, why_cap, "There is no table named \"%s\" in the game's files.", name);
    }
    json_table(out, t, (int)count);
    free(t);
    return 1;
}

static int table_list(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    char filter[96] = {0};
    sh_asset_arg_string(req, "filter", filter, sizeof filter);
    char *list = sh_imgpreview_list(SH_ASSET_TABLE);
    if (!list) return sh_asset_fail(why, why_cap, "The game's table list could not be read.");
    size_t fl = strlen(filter);
    int total = 0, shown = 0;
    sh_text_append_str(out, "{\"names\":[");
    for (const char *p = list; *p; ) {
        const char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        int hit = !fl;
        for (size_t i = 0; !hit && l >= fl && i + fl <= l; i++) hit = _strnicmp(p + i, filter, fl) == 0;
        if (l && hit) {
            total++;
            if (shown < 400) {
                if (shown++) sh_text_append(out, ",", 1);
                sh_json_append_quoted(out, p, l);
            }
        }
        p = e ? e + 1 : p + l;
    }
    sh_text_append_str(out, "]");
    sh_asset_json_key(out, "total", 1);
    { char n[16]; _snprintf_s(n, sizeof n, _TRUNCATE, "%d", total); sh_text_append_str(out, n); }
    sh_text_append(out, "}", 1);
    sh_iface_text_free(list);
    return 1;
}

/* ---- light images (BIM) ---- */

static unsigned be32(const unsigned char *p)
{ return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3]; }
static unsigned le32(const unsigned char *p)
{ return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24); }

#define BIM_MIP0     0x2Au
#define BIM_MIP_HEAD 0x14u
#define BIM_BC4      24u    /* every lightatlas row of build 13954591 (125 of 125) */

typedef struct bim_info {
    unsigned format, width, height, mips, faces;
    unsigned chosen_level;
    size_t   data, size;      /* face-0 of the chosen mip */
    size_t   face_data[6];    /* per-face offsets for the chosen mip (cubemaps) */
    size_t   face_size[6];    /* per-face byte sizes for the chosen mip */
    int      have_face[6];
    unsigned w, h;
} bim_info;

static const char *bim_format_name(unsigned f)
{
    switch (f) {
    case 2:  return "RGBA16F";
    case 3:  return "RGBA8";
    case 5:  return "ALPHA8";
    case 6:  return "L8A8";
    case 10: return "BC1";
    case 11: return "BC3";
    case 22: return "BC6H";
    case 23: return "BC7";
    case BIM_BC4: return "BC4";
    case 25: return "BC5";
    default: return "other";
    }
}

/* Walks all mips and faces (up to 16384 px); picks the largest mip whose longer side fits `max` (or `max/4` per
 * face for a 6-face cubemap horizontal cross), falling back to the smallest mip when none fits. */
static int bim_parse(const unsigned char *b, size_t n, unsigned max, bim_info *bi)
{
    memset(bi, 0, sizeof *bi);
    if (n < 0x40 || memcmp(b + 4, "\x07MIB", 4) != 0) return 0;
    bi->format = le32(b + 0x20);
    /* Pass 1: determine face count, base dimensions, and mip count. */
    size_t at = BIM_MIP0;
    while (at + BIM_MIP_HEAD <= n) {
        unsigned level = be32(b + at), face = be32(b + at + 4), w = be32(b + at + 8), h = be32(b + at + 12);
        unsigned size = be32(b + at + 16);
        size_t data = at + BIM_MIP_HEAD;
        if (!w || !h || w > BIM_DIM_MAX || h > BIM_DIM_MAX || size > n - data) break;
        if (face < 6 && face + 1 > bi->faces) bi->faces = face + 1;
        if (face == 0) {
            if (level == 0) { bi->width = w; bi->height = h; }
            bi->mips++;
        }
        at = data + size;
    }
    if (!bi->width) return 0;
    /* Pass 2: select the mip level and collect all face offsets for that level. */
    unsigned face_max = (bi->faces == 6 && max >= 16) ? (max / 4u) : max;
    int picked = 0;
    at = BIM_MIP0;
    while (at + BIM_MIP_HEAD <= n) {
        unsigned level = be32(b + at), face = be32(b + at + 4), w = be32(b + at + 8), h = be32(b + at + 12);
        unsigned size = be32(b + at + 16);
        size_t data = at + BIM_MIP_HEAD;
        if (!w || !h || w > BIM_DIM_MAX || h > BIM_DIM_MAX || size > n - data) break;
        if (face == 0) {
            if (!picked || bi->w > face_max || bi->h > face_max) {
                bi->w = w; bi->h = h; bi->data = data; bi->size = size;
                bi->chosen_level = level;
                memset(bi->have_face, 0, sizeof bi->have_face);
                bi->face_data[0] = data; bi->face_size[0] = size; bi->have_face[0] = 1;
                picked = 1;
            }
        } else if (picked && level == bi->chosen_level && face < 6 && w == bi->w && h == bi->h) {
            bi->face_data[face] = data; bi->face_size[face] = size; bi->have_face[face] = 1;
        }
        at = data + size;
    }
    return picked && bi->width;
}

/* BC4: two 8-bit endpoints and sixteen 3-bit indices per 4x4 block; dst is one byte per pixel, padded pitch. */
static int bc4_decode(const unsigned char *src, size_t len, unsigned w, unsigned h, unsigned char *dst)
{
    unsigned bw = (w + 3) / 4, bh = (h + 3) / 4, pitch = bw * 4;
    if ((size_t)bw * bh * 8 > len) return 0;
    for (unsigned by = 0; by < bh; by++)
        for (unsigned bx = 0; bx < bw; bx++) {
            const unsigned char *blk = src + ((size_t)by * bw + bx) * 8;
            unsigned a0 = blk[0], a1 = blk[1], pal[8];
            unsigned long long bits = 0;
            for (int k = 0; k < 6; k++) bits |= (unsigned long long)blk[2 + k] << (8 * k);
            pal[0] = a0; pal[1] = a1;
            if (a0 > a1) for (int k = 1; k <= 6; k++) pal[1 + k] = ((7 - k) * a0 + k * a1) / 7;
            else { for (int k = 1; k <= 4; k++) pal[1 + k] = ((5 - k) * a0 + k * a1) / 5; pal[6] = 0; pal[7] = 255; }
            for (int p = 0; p < 16; p++)
                dst[((size_t)by * 4 + p / 4) * pitch + bx * 4 + p % 4] = (unsigned char)pal[(bits >> (3 * p)) & 7];
        }
    return 1;
}

static void json_base64(sh_text_buf *out, const unsigned char *p, size_t n)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char q[4];
    sh_text_append(out, "\"", 1);
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned)p[i] << 16 | (i + 1 < n ? (unsigned)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        q[0] = A[v >> 18 & 63]; q[1] = A[v >> 12 & 63];
        q[2] = i + 1 < n ? A[v >> 6 & 63] : '=';
        q[3] = i + 2 < n ? A[v & 63] : '=';
        sh_text_append(out, q, 4);
    }
    sh_text_append(out, "\"", 1);
}

/* Reads a light image: a lightatlas row first (the light's own projection), then an Image. */
static int light_image_read(const char *name, int flag, unsigned char **bytes, size_t *len, sh_imgpreview_record *rec)
{
    if (sh_imgpreview_read_record(SH_ASSET_LIGHTATLAS | flag, name, IMAGE_READ_MAX, rec, bytes, len) == SH_IMGPREVIEW_READ_OK)
        return 1;
    return sh_imgpreview_read_record(SH_ASSET_IMAGE | flag, name, IMAGE_READ_MAX, rec, bytes, len) == SH_IMGPREVIEW_READ_OK;
}

/* ---- light materials ---- */

typedef struct light_line { char key[48]; char val[200]; } light_line;

typedef struct light_decl {
    light_line lines[LIGHT_LINES_MAX];
    int        count;
} light_decl;

static void light_parse(const char *text, size_t len, light_decl *d)
{
    const char *at = text, *end = text + len;
    span line;
    d->count = 0;
    while (next_line(&at, end, &line) && d->count < LIGHT_LINES_MAX) {
        if (!line.n || line.p[0] == '{' || line.p[0] == '}' || (line.n >= 2 && line.p[0] == '/' && line.p[1] == '/'))
            continue;
        size_t i = 0;
        while (i < line.n && !is_space(line.p[i])) i++;
        span rest = trim(line.p + i, line.n - i);
        if (!i || i >= sizeof d->lines[0].key) continue;
        copy_span(d->lines[d->count].key, sizeof d->lines[0].key, line.p, i);
        copy_span(d->lines[d->count].val, sizeof d->lines[0].val, rest.p, rest.n);
        d->count++;
    }
}

static const char *light_get(const light_decl *d, const char *key)
{
    for (int i = 0; i < d->count; i++) if (_stricmp(d->lines[i].key, key) == 0) return d->lines[i].val;
    return NULL;
}

/* "borderClamp uncompressed lights/biground1" -> image "lights/biground1", flags "borderClamp uncompressed". */
static void light_map_value(const char *val, char *image, size_t icap, char *flags, size_t fcap)
{
    char buf[200];
    size_t n;
    image[0] = 0;
    if (flags) flags[0] = 0;
    if (!val) return;
    strncpy_s(buf, sizeof buf, val, _TRUNCATE);
    n = strlen(buf);
    if (n >= 2 && buf[0] == '"' && buf[n - 1] == '"') { memmove(buf, buf + 1, n - 2); buf[n - 2] = 0; }
    span s = trim(buf, strlen(buf));
    size_t k = s.n;
    while (k && !is_space(s.p[k - 1])) k--;
    copy_span(image, icap, s.p + k, s.n - k);
    if (flags) { span f = trim(s.p, k); copy_span(flags, fcap, f.p, f.n); }
}

/* ---- the light colour expression evaluator ----
 * The compiled light materials write their colour as registers: `temp3 time * temp2`, `temp4 table[temp3]`,
 * `lightcolor.x temp4 * lightcolor`. Evaluates numbers, time, systime, sound (simulated audio envelope),
 * parm0..parm11 (decl defaults or neutral 1.0), global0..global7, earlier registers, lightcolor (and its
 * swizzles), archive table decls, built-in tables (sinTable, cosTable, squareTable, sawtoothTable,
 * triangleTable), math functions (clamp, min, max, abs, sin, cos, lerp, etc.), and arithmetic / comparison
 * operators with parentheses. */

typedef struct light_eval {
    const light_decl *d;
    env_table        *tables;        /* LIGHT_TABLES_MAX */
    int               table_count;
    int               flag;
    int               ok;
    int               uses_time;
    int               uses_sound;
    int               uses_parms;
    float             rate_max, rate_min;   /* of the table/wave lookups that run on time */
    int               measuring;
} light_eval;

typedef struct ex_cur { const char *p; } ex_cur;

static float ex_expr(light_eval *e, ex_cur *c, float t, int depth);

static void ex_skip(ex_cur *c) { while (*c->p == ' ' || *c->p == '\t') c->p++; }

static int ex_ident(ex_cur *c, char *out, size_t cap)
{
    size_t k = 0;
    ex_skip(c);
    if (!((*c->p >= 'a' && *c->p <= 'z') || (*c->p >= 'A' && *c->p <= 'Z') || *c->p == '_')) return 0;
    while ((*c->p >= 'a' && *c->p <= 'z') || (*c->p >= 'A' && *c->p <= 'Z') || (*c->p >= '0' && *c->p <= '9') ||
           *c->p == '_' || *c->p == '/' || *c->p == '.') {
        if (k + 1 < cap) out[k++] = *c->p;
        c->p++;
    }
    out[k] = 0;
    return k > 0;
}

static env_table *ex_table(light_eval *e, const char *name)
{
    for (int i = 0; i < e->table_count; i++) if (_stricmp(e->tables[i].name, name) == 0) return &e->tables[i];
    if (e->table_count >= LIGHT_TABLES_MAX) return NULL;
    env_table *t = &e->tables[e->table_count];
    if (!table_load(name, e->flag, t)) return NULL;
    e->table_count++;
    return t;
}

/* Built-in periodic waveform tables (period 1 in x), used when no archive table decl matches the name. */
static int ex_builtin_table(const char *name, float x, float *out)
{
    float f = x - floorf(x);
    if (_stricmp(name, "sinTable") == 0) { *out = sinf(x * 2.0f * ENV_PI); return 1; }
    if (_stricmp(name, "cosTable") == 0) { *out = cosf(x * 2.0f * ENV_PI); return 1; }
    if (_stricmp(name, "squareTable") == 0) { *out = f < 0.5f ? 1.0f : -1.0f; return 1; }
    if (_stricmp(name, "sawtoothTable") == 0) { *out = f; return 1; }
    if (_stricmp(name, "triangleTable") == 0) { *out = f < 0.5f ? (2.0f * f) : (2.0f * (1.0f - f)); return 1; }
    return 0;
}

/* Returns 1 if `id` is a material parm reference: parm0..parm11 (with optional swizzle), parm_<name>, or global0..7. */
static int ex_is_parm(const char *id)
{
    if (_strnicmp(id, "parm", 4) == 0) {
        const char *p = id + 4;
        if (*p >= '0' && *p <= '9') {
            while (*p >= '0' && *p <= '9') p++;
            return *p == 0 || *p == '.';
        }
        return *p == '_' && p[1] != 0;
    }
    if (_strnicmp(id, "global", 6) == 0 && id[6] >= '0' && id[6] <= '7' && (id[7] == 0 || id[7] == '.')) return 1;
    return 0;
}

static void ex_measure_rate(light_eval *e, const char *arg_at, int depth, float scale)
{
    if (!e->measuring) return;
    ex_cur a = { arg_at }, b = { arg_at };
    int was = e->measuring;
    e->measuring = 0;
    float i0 = ex_expr(e, &a, 0.0f, depth), i1 = ex_expr(e, &b, 1.0f, depth);
    e->measuring = was;
    float rate = fabsf(i1 - i0) * scale;
    if (rate > 0.0001f) {
        if (rate > e->rate_max) e->rate_max = rate;
        if (e->rate_min == 0.0f || rate < e->rate_min) e->rate_min = rate;
    }
}

static float ex_register(light_eval *e, const char *name, float t, int depth)
{
    const char *v = NULL;
    /* The latest assignment before use wins; registers are written once in the compiled form. */
    for (int i = 0; i < e->d->count; i++) if (_stricmp(e->d->lines[i].key, name) == 0) v = e->d->lines[i].val;
    if (!v || depth > 48) { e->ok = 0; return 0.0f; }
    ex_cur c = { v };
    float r = ex_expr(e, &c, t, depth + 1);
    ex_skip(&c);
    if (*c.p) e->ok = 0;
    return r;
}

static int ex_call_builtin(light_eval *e, const char *id, const float *args, int nargs, const char *arg0_at,
                           int depth, float *out)
{
    float v = 0.0f;
    if (nargs == 1 && ex_builtin_table(id, args[0], &v)) {
        ex_measure_rate(e, arg0_at, depth, 1.0f);
        *out = v;
        return 1;
    }
    if (nargs == 1) {
        float x = args[0];
        if (_stricmp(id, "abs") == 0 || _stricmp(id, "fabs") == 0) { *out = fabsf(x); return 1; }
        if (_stricmp(id, "sin") == 0) { ex_measure_rate(e, arg0_at, depth, 1.0f / (2.0f * ENV_PI)); *out = sinf(x); return 1; }
        if (_stricmp(id, "cos") == 0) { ex_measure_rate(e, arg0_at, depth, 1.0f / (2.0f * ENV_PI)); *out = cosf(x); return 1; }
        if (_stricmp(id, "tan") == 0) { *out = tanf(x); return 1; }
        if (_stricmp(id, "sqrt") == 0) { *out = x > 0.0f ? sqrtf(x) : 0.0f; return 1; }
        if (_stricmp(id, "floor") == 0) { *out = floorf(x); return 1; }
        if (_stricmp(id, "ceil") == 0) { *out = ceilf(x); return 1; }
        if (_stricmp(id, "fract") == 0 || _stricmp(id, "frac") == 0) { *out = x - floorf(x); return 1; }
        if (_stricmp(id, "saturate") == 0) { *out = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; return 1; }
        if (_stricmp(id, "exp") == 0) { *out = expf(x > 20.0f ? 20.0f : x < -20.0f ? -20.0f : x); return 1; }
        if (_stricmp(id, "log") == 0) { *out = x > 1e-6f ? logf(x) : -13.8f; return 1; }
    } else if (nargs == 2) {
        float a = args[0], b = args[1];
        if (_stricmp(id, "min") == 0) { *out = a < b ? a : b; return 1; }
        if (_stricmp(id, "max") == 0) { *out = a > b ? a : b; return 1; }
        if (_stricmp(id, "pow") == 0) { *out = (a <= 0.0f && floorf(b) != b) ? 0.0f : powf(a, b); return 1; }
        if (_stricmp(id, "mod") == 0 || _stricmp(id, "fmod") == 0) { *out = b != 0.0f ? fmodf(a, b) : 0.0f; return 1; }
        if (_stricmp(id, "step") == 0) { *out = b >= a ? 1.0f : 0.0f; return 1; }
    } else if (nargs == 3) {
        float a = args[0], b = args[1], c = args[2];
        if (_stricmp(id, "clamp") == 0) {
            float lo = b <= c ? b : c, hi = b <= c ? c : b;
            *out = a < lo ? lo : a > hi ? hi : a;
            return 1;
        }
        if (_stricmp(id, "lerp") == 0 || _stricmp(id, "mix") == 0) { *out = a + (b - a) * c; return 1; }
        if (_stricmp(id, "smoothstep") == 0) {
            float s = (b != a) ? (c - a) / (b - a) : (c >= b ? 1.0f : 0.0f);
            if (s < 0.0f) s = 0.0f; else if (s > 1.0f) s = 1.0f;
            *out = s * s * (3.0f - 2.0f * s);
            return 1;
        }
    }
    return 0;
}

static float ex_factor(light_eval *e, ex_cur *c, float t, int depth)
{
    char id[128];
    ex_skip(c);
    if (*c->p == '+') { c->p++; return ex_factor(e, c, t, depth); }
    if (*c->p == '-') { c->p++; return -ex_factor(e, c, t, depth); }
    if (*c->p == '!') { c->p++; return ex_factor(e, c, t, depth) == 0.0f ? 1.0f : 0.0f; }
    if (*c->p == '(') {
        c->p++;
        float v = ex_expr(e, c, t, depth);
        ex_skip(c);
        if (*c->p == ')') c->p++; else e->ok = 0;
        return v;
    }
    if ((*c->p >= '0' && *c->p <= '9') || *c->p == '.') {
        char *stop = NULL;
        double d = strtod(c->p, &stop);
        if (stop == c->p) { e->ok = 0; return 0.0f; }
        c->p = stop;
        return (float)d;
    }
    if (!ex_ident(c, id, sizeof id)) { e->ok = 0; return 0.0f; }
    ex_skip(c);
    if (*c->p == '[') {
        c->p++;
        const char *index_at = c->p;
        float idx = ex_expr(e, c, t, depth);
        ex_skip(c);
        if (*c->p == ']') c->p++; else e->ok = 0;
        env_table *tb = ex_table(e, id);
        if (tb) {
            ex_measure_rate(e, index_at, depth, 1.0f);
            return table_value(tb, idx);
        }
        float bv = 0.0f;
        if (ex_builtin_table(id, idx, &bv)) {
            ex_measure_rate(e, index_at, depth, 1.0f);
            return bv;
        }
        e->ok = 0;
        return 0.0f;
    }
    if (*c->p == '(') {
        float args[4] = {0};
        int nargs = 0;
        c->p++;
        ex_skip(c);
        const char *arg0_at = c->p;
        if (*c->p != ')') {
            for (;;) {
                if (nargs < 4) args[nargs] = ex_expr(e, c, t, depth + 1);
                nargs++;
                ex_skip(c);
                if (*c->p == ',') { c->p++; ex_skip(c); continue; }
                break;
            }
        }
        if (*c->p == ')') c->p++; else e->ok = 0;
        float rv = 0.0f;
        if (ex_call_builtin(e, id, args, nargs, arg0_at, depth, &rv)) return rv;
        /* Allow table(expr) syntax for archive tables too. */
        if (nargs == 1) {
            env_table *tb = ex_table(e, id);
            if (tb) { ex_measure_rate(e, arg0_at, depth, 1.0f); return table_value(tb, args[0]); }
        }
        e->ok = 0;
        return 0.0f;
    }
    if (_stricmp(id, "time") == 0 || _stricmp(id, "systime") == 0) { e->uses_time = 1; return t; }
    if (_stricmp(id, "sound") == 0) {
        e->uses_sound = 1;
        e->uses_time = 1;
        if (e->measuring && e->rate_min == 0.0f) {
            e->rate_min = 1.0f;
            if (e->rate_max < 1.0f) e->rate_max = 1.0f;
        }
        float sv = 0.6f + 0.25f * sinf(t * 2.0f * ENV_PI * 2.0f) + 0.15f * sinf(t * 2.0f * ENV_PI * 5.0f);
        return sv < 0.0f ? 0.0f : sv > 1.0f ? 1.0f : sv;
    }
    if (_strnicmp(id, "lightcolor", 10) == 0 && (id[10] == 0 || id[10] == '.')) return 1.0f;
    if (ex_is_parm(id)) {
        if (light_get(e->d, id)) return ex_register(e, id, t, depth);
        e->uses_parms = 1;
        return 1.0f;
    }
    return ex_register(e, id, t, depth);
}

static float ex_term(light_eval *e, ex_cur *c, float t, int depth)
{
    float v = ex_factor(e, c, t, depth);
    for (;;) {
        ex_skip(c);
        if (*c->p == '*') { c->p++; v *= ex_factor(e, c, t, depth); }
        else if (*c->p == '/') { c->p++; float d = ex_factor(e, c, t, depth); v = d != 0.0f ? v / d : 0.0f; }
        else if (*c->p == '%') { c->p++; float d = ex_factor(e, c, t, depth); v = d != 0.0f ? fmodf(v, d) : 0.0f; }
        else return v;
    }
}

static float ex_add(light_eval *e, ex_cur *c, float t, int depth)
{
    float v = ex_term(e, c, t, depth);
    for (;;) {
        ex_skip(c);
        if (*c->p == '+') { c->p++; v += ex_term(e, c, t, depth); }
        else if (*c->p == '-') { c->p++; v -= ex_term(e, c, t, depth); }
        else return v;
    }
}

static float ex_cmp(light_eval *e, ex_cur *c, float t, int depth)
{
    float v = ex_add(e, c, t, depth);
    for (;;) {
        ex_skip(c);
        if (c->p[0] == '<' && c->p[1] == '=') { c->p += 2; v = v <= ex_add(e, c, t, depth) ? 1.0f : 0.0f; }
        else if (c->p[0] == '>' && c->p[1] == '=') { c->p += 2; v = v >= ex_add(e, c, t, depth) ? 1.0f : 0.0f; }
        else if (c->p[0] == '=' && c->p[1] == '=') { c->p += 2; v = v == ex_add(e, c, t, depth) ? 1.0f : 0.0f; }
        else if (c->p[0] == '!' && c->p[1] == '=') { c->p += 2; v = v != ex_add(e, c, t, depth) ? 1.0f : 0.0f; }
        else if (c->p[0] == '<') { c->p++; v = v < ex_add(e, c, t, depth) ? 1.0f : 0.0f; }
        else if (c->p[0] == '>') { c->p++; v = v > ex_add(e, c, t, depth) ? 1.0f : 0.0f; }
        else return v;
    }
}

static float ex_expr(light_eval *e, ex_cur *c, float t, int depth)
{
    if (depth > 48) { e->ok = 0; return 0.0f; }
    float v = ex_cmp(e, c, t, depth);
    for (;;) {
        ex_skip(c);
        if (c->p[0] == '&' && c->p[1] == '&') { c->p += 2; float r = ex_cmp(e, c, t, depth); v = (v != 0.0f && r != 0.0f) ? 1.0f : 0.0f; }
        else if (c->p[0] == '|' && c->p[1] == '|') { c->p += 2; float r = ex_cmp(e, c, t, depth); v = (v != 0.0f || r != 0.0f) ? 1.0f : 0.0f; }
        else return v;
    }
}

/* Evaluates one top-level line's expression at time t. */
static float ex_line(light_eval *e, const char *val, float t)
{
    ex_cur c = { val };
    float v = ex_expr(e, &c, t, 0);
    ex_skip(&c);
    if (*c.p) e->ok = 0;
    return v;
}

/* Each colour channel's line (lightcolor.x / .y / .z, .xyz or plain lightcolor); NULL when the channel is fixed. */
static void light_channels(const light_decl *d, const char *ch[3])
{
    ch[0] = ch[1] = ch[2] = NULL;
    for (int i = 0; i < d->count; i++) {
        const char *k = d->lines[i].key;
        if (_strnicmp(k, "lightcolor", 10) != 0) continue;
        const char *swz = k[10] == '.' ? k + 11 : k[10] == 0 ? "xyz" : NULL;
        if (!swz) continue;
        for (; *swz; swz++) {
            int c = *swz == 'x' || *swz == 'r' ? 0 : *swz == 'y' || *swz == 'g' ? 1 : *swz == 'z' || *swz == 'b' ? 2 : -1;
            if (c >= 0) ch[c] = d->lines[i].val;
        }
    }
}

/* Writes the flicker object, or null. Returns "animated", "steady" (the colour lines never read time) or
 * "unreadable" (they use something this evaluator does not know). */
static const char *json_flicker(sh_text_buf *out, light_eval *e, const char *ch[3])
{
    float *s = (float *)malloc(sizeof(float) * FLICKER_SAMPLES * 3);
    if (!s) { out->oom = 1; return "unreadable"; }
    /* Measure the lookups' rates once, then sample one cycle of the slowest. */
    e->measuring = 1;
    for (int c = 0; c < 3; c++) if (ch[c]) ex_line(e, ch[c], 0.0f);
    e->measuring = 0;
    float duration = e->rate_min > 0.0f ? 1.0f / e->rate_min : 1.0f;
    if (duration < 0.2f) duration = 0.2f;
    if (duration > 12.0f) duration = 12.0f;
    int differ = 0;
    for (int i = 0; i < FLICKER_SAMPLES && e->ok; i++) {
        float t = duration * (float)i / (float)FLICKER_SAMPLES;
        for (int c = 0; c < 3; c++) s[c * FLICKER_SAMPLES + i] = ch[c] ? ex_line(e, ch[c], t) : 1.0f;
        if (s[i] != s[FLICKER_SAMPLES + i] || s[i] != s[2 * FLICKER_SAMPLES + i]) differ = 1;
    }
    if (!e->ok || !e->uses_time) {
        free(s);
        sh_text_append_str(out, "null");
        return e->ok ? "steady" : "unreadable";
    }
    float mono[FLICKER_SAMPLES];
    for (int i = 0; i < FLICKER_SAMPLES; i++)
        mono[i] = (s[i] + s[FLICKER_SAMPLES + i] + s[2 * FLICKER_SAMPLES + i]) / 3.0f;
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "duration", 0); json_num(out, duration);
    sh_asset_json_key(out, "rate", 1);     json_num(out, e->rate_min);
    sh_asset_json_key(out, "samples", 1);  json_floats(out, mono, FLICKER_SAMPLES);
    if (differ) {
        sh_asset_json_key(out, "r", 1); json_floats(out, s, FLICKER_SAMPLES);
        sh_asset_json_key(out, "g", 1); json_floats(out, s + FLICKER_SAMPLES, FLICKER_SAMPLES);
        sh_asset_json_key(out, "b", 1); json_floats(out, s + 2 * FLICKER_SAMPLES, FLICKER_SAMPLES);
    }
    if (e->uses_sound) { sh_asset_json_key(out, "soundDriven", 1); json_bool(out, 1); }
    sh_text_append(out, "}", 1);
    free(s);
    return "animated";
}

static void json_vec4_value(sh_text_buf *out, const char *val)
{
    double v[4] = {0};
    span s = trim(val ? val : "", val ? strlen(val) : 0);
    int n = parse_vector(s, v, 4);
    if (n < 1) { sh_text_append_str(out, "null"); return; }
    sh_text_append(out, "[", 1);
    for (int i = 0; i < n && i < 4; i++) { if (i) sh_text_append(out, ",", 1); json_num(out, v[i]); }
    sh_text_append(out, "]", 1);
}

/* {"name":..,"width":..,"height":..,"mips":..,"format":..} of a light image, or null when it cannot be read. */
static void json_image_meta(sh_text_buf *out, const char *name, int flag, bim_info *keep)
{
    unsigned char *b = NULL;
    size_t n = 0;
    sh_imgpreview_record rec;
    bim_info bi;
    if (!name || !name[0] || !light_image_read(name, flag, &b, &n, &rec) || !bim_parse(b, n, COOKIE_MAX_DEF, &bi)) {
        free(b);
        sh_text_append_str(out, "null");
        if (keep) memset(keep, 0, sizeof *keep);
        return;
    }
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0);     sh_asset_json_string(out, rec.name);
    sh_asset_json_key(out, "type", 1);     sh_asset_json_string(out, rec.type);
    sh_asset_json_key(out, "source", 1);   sh_asset_json_string(out, source_of(rec.box));
    sh_asset_json_key(out, "width", 1);    json_num(out, bi.width);
    sh_asset_json_key(out, "height", 1);   json_num(out, bi.height);
    sh_asset_json_key(out, "mips", 1);     json_num(out, bi.mips);
    sh_asset_json_key(out, "format", 1);   sh_asset_json_string(out, bim_format_name(bi.format));
    if (bi.faces > 1) {
        sh_asset_json_key(out, "faces", 1);   json_num(out, bi.faces);
        sh_asset_json_key(out, "cubemap", 1); json_bool(out, bi.faces == 6);
    }
    sh_text_append(out, "}", 1);
    if (keep) *keep = bi;
    free(b);
}

/* The light's atlas rectangle: scale/bias are fractions of _lightimageatlas, so the image size gives the atlas size. */
static void json_atlas(sh_text_buf *out, const char *proj, const char *falloff, const bim_info *img)
{
    double sb[4] = {0};
    span s = trim(proj ? proj : "", proj ? strlen(proj) : 0);
    int n = parse_vector(s, sb, 4);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "map", 0);              sh_asset_json_string(out, "_lightimageatlas");
    sh_asset_json_key(out, "projectScaleBias", 1); json_vec4_value(out, proj);
    sh_asset_json_key(out, "falloffScaleBias", 1); json_vec4_value(out, falloff);
    if (n == 4 && img && img->width && sb[0] > 0.0 && sb[1] > 0.0) {
        double aw = img->width / sb[0], ah = img->height / sb[1];
        sh_asset_json_key(out, "atlasWidth", 1);  json_num(out, floor(aw + 0.5));
        sh_asset_json_key(out, "atlasHeight", 1); json_num(out, floor(ah + 0.5));
        sh_asset_json_key(out, "x", 1);           json_num(out, floor(sb[2] * aw + 0.5));
        sh_asset_json_key(out, "y", 1);           json_num(out, floor(sb[3] * ah + 0.5));
    }
    sh_text_append(out, "}", 1);
}

static int light_info(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    unsigned char *bytes = NULL;
    size_t len = 0;
    int flag = box_flag(req);
    if (!sh_asset_read(req, IMAGE_READ_MAX, &rec, &bytes, &len, why, why_cap)) return 0;

    if (_stricmp(rec.type, "lightatlas") == 0) {
        /* An atlas-only light image: no material, so no colour, falloff or flicker. */
        free(bytes);
        sh_text_append(out, "{", 1);
        sh_asset_json_record(out, &rec);
        sh_asset_json_key(out, "rowKind", 1);    sh_asset_json_string(out, "lightatlas");
        sh_asset_json_key(out, "blend", 1);      sh_asset_json_string(out,
            _strnicmp(rec.name, "lights_blended/", 15) == 0 ? "blended" : "standard");
        sh_asset_json_key(out, "projection", 1); sh_asset_json_string(out, rec.name);
        sh_asset_json_key(out, "image", 1);      json_image_meta(out, rec.name, flag, NULL);
        sh_asset_json_key(out, "tables", 1);     sh_text_append_str(out, "[]");
        sh_asset_json_key(out, "flicker", 1);    sh_text_append_str(out, "null");
        sh_asset_json_key(out, "colorExpression", 1); sh_asset_json_string(out, "none");
        sh_text_append(out, "}", 1);
        return 1;
    }
    if (_stricmp(rec.type, "material") != 0) {
        free(bytes);
        return sh_asset_fail(why, why_cap, "This asset is not a light.");
    }

    char *text = (char *)realloc(bytes, len + 1);
    if (!text) { free(bytes); return sh_asset_fail(why, why_cap, "There was not enough memory to read this light."); }
    text[len] = 0;
    light_decl *d = (light_decl *)malloc(sizeof *d);
    env_table *tables = (env_table *)calloc(LIGHT_TABLES_MAX, sizeof *tables);
    if (!d || !tables) {
        free(d); free(tables); free(text);
        return sh_asset_fail(why, why_cap, "There was not enough memory to read this light.");
    }
    light_parse(text, len, d);
    free(text);

    char proj[192], projFlags[96], fall[192];
    light_map_value(light_get(d, "lightprojectmap"), proj, sizeof proj, projFlags, sizeof projFlags);
    light_map_value(light_get(d, "lightfalloffmap"), fall, sizeof fall, NULL, 0);
    const char *stage = light_get(d, "stageprogram");
    int blended = _strnicmp(rec.name, "lights_blended/", 15) == 0;

    light_eval e;
    memset(&e, 0, sizeof e);
    e.d = d; e.tables = tables; e.flag = flag; e.ok = 1;
    const char *ch[3];
    light_channels(d, ch);

    /* The named animation table first, so it leads the list even when no expression reads it. */
    char anim[160] = {0};
    light_map_value(light_get(d, "lightcoloranimation_table"), anim, sizeof anim, NULL, 0);
    if (anim[0]) ex_table(&e, anim);

    bim_info img;
    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    sh_asset_json_key(out, "rowKind", 1);    sh_asset_json_string(out, "material");
    sh_asset_json_key(out, "blend", 1);      sh_asset_json_string(out, blended ? "blended" : "standard");
    sh_asset_json_key(out, "stageProgram", 1); sh_asset_json_string(out, stage ? stage : "");
    sh_asset_json_key(out, "projection", 1); sh_asset_json_string(out, proj);
    sh_asset_json_key(out, "projectionFlags", 1); sh_asset_json_string(out, projFlags);
    sh_asset_json_key(out, "falloff", 1);    sh_asset_json_string(out, fall);
    sh_asset_json_key(out, "image", 1);      json_image_meta(out, proj, flag, &img);
    sh_asset_json_key(out, "falloffImage", 1); json_image_meta(out, fall, flag, NULL);
    sh_asset_json_key(out, "atlas", 1);
    json_atlas(out, light_get(d, "lightprojatlasscalebias"), light_get(d, "lightfalloffatlasscalebias"), &img);
    sh_asset_json_key(out, "animatesTransform", 1);
    json_bool(out, light_get(d, "lightrotation") || light_get(d, "lighttranslation.x") ||
                   light_get(d, "lighttranslation.y") || light_get(d, "lighttranslation.z"));
    if (anim[0]) {
        const char *ts = light_get(d, "lightcoloranimation_timescale");
        double scale = 0.0;
        sh_asset_json_key(out, "animation", 1);
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "table", 0); sh_asset_json_string(out, anim);
        sh_asset_json_key(out, "timescale", 1);
        if (ts && parse_number(trim(ts, strlen(ts)), &scale)) json_num(out, scale); else sh_text_append_str(out, "null");
        sh_text_append(out, "}", 1);
    }
    /* Evaluating the flicker loads every table the colour lines read. */
    sh_asset_json_key(out, "flicker", 1);
    const char *color = "none";
    if (ch[0] || ch[1] || ch[2]) color = json_flicker(out, &e, ch); else sh_text_append_str(out, "null");
    sh_asset_json_key(out, "colorExpression", 1); sh_asset_json_string(out, color);
    sh_asset_json_key(out, "tables", 1);
    sh_text_append(out, "[", 1);
    for (int i = 0; i < e.table_count; i++) {
        if (i) sh_text_append(out, ",", 1);
        json_table(out, &tables[i], TABLE_SAMPLES_DEF);
    }
    sh_text_append(out, "]", 1);
    if (e.uses_sound) { sh_asset_json_key(out, "soundDriven", 1); json_bool(out, 1); }
    if (e.uses_parms) { sh_asset_json_key(out, "usesParms", 1);   json_bool(out, 1); }
    sh_text_append(out, "}", 1);
    free(tables);
    free(d);
    return 1;
}

static int light_cookie(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    char image[192] = {0};
    long long max = COOKIE_MAX_DEF;
    int flag = box_flag(req);
    sh_asset_arg_int(req, "max", 16, 512, &max);
    if (!sh_asset_arg_string(req, "image", image, sizeof image) || !image[0]) {
        /* The selection's own projection image. */
        sh_imgpreview_record rec;
        unsigned char *bytes = NULL;
        size_t len = 0;
        if (!sh_asset_read(req, IMAGE_READ_MAX, &rec, &bytes, &len, why, why_cap)) return 0;
        if (_stricmp(rec.type, "lightatlas") == 0) {
            strncpy_s(image, sizeof image, rec.name, _TRUNCATE);
        } else {
            char *text = (char *)realloc(bytes, len + 1);
            light_decl *d = (light_decl *)malloc(sizeof *d);
            if (!text || !d) { free(d); free(text ? text : (char *)bytes); return sh_asset_fail(why, why_cap, "There was not enough memory to read this light."); }
            bytes = NULL;
            text[len] = 0;
            light_parse(text, len, d);
            light_map_value(light_get(d, "lightprojectmap"), image, sizeof image, NULL, 0);
            free(d);
            free(text);
        }
        free(bytes);
        if (!image[0]) return sh_asset_fail(why, why_cap, "This light has no projection image.");
    }

    unsigned char *b = NULL;
    size_t n = 0;
    sh_imgpreview_record rec;
    bim_info bi;
    if (!light_image_read(image, flag, &b, &n, &rec))
        return sh_asset_fail(why, why_cap, "The light image \"%s\" is not in the game's files.", image);
    if (!bim_parse(b, n, (unsigned)max, &bi)) {
        free(b);
        return sh_asset_fail(why, why_cap, "This light's image could not be read.");
    }
    unsigned pw = BCN_PAD(bi.w), ph = BCN_PAD(bi.h);
    int gray = bi.format == BIM_BC4;
    int ch = gray ? 1 : 4;
    size_t px = (size_t)pw * ph;
    int is_cube = (bi.faces == 6);
    for (int f = 0; is_cube && f < 6; f++) if (!bi.have_face[f]) is_cube = 0;
    unsigned out_w = is_cube ? bi.w * 4u : bi.w;
    unsigned out_h = is_cube ? bi.h * 3u : bi.h;
    unsigned char *dec = (unsigned char *)malloc(gray ? px : bcn_rgba_size(bi.w, bi.h));
    unsigned char *crop = (unsigned char *)calloc((size_t)out_w * out_h, (size_t)ch);
    int ok = dec && crop;
    if (ok && is_cube) {
        /* Standard horizontal-cross cubemap layout: +Y on top; -X, +Z, +X, -Z across middle; -Y on bottom. */
        static const unsigned col[6] = { 2, 0, 1, 1, 1, 3 };
        static const unsigned row[6] = { 1, 1, 0, 2, 1, 1 };
        for (int f = 0; f < 6 && ok; f++) {
            ok = gray ? bc4_decode(b + bi.face_data[f], bi.face_size[f], bi.w, bi.h, dec)
                      : bcn_decode(bi.format, b + bi.face_data[f], bi.face_size[f], bi.w, bi.h, dec);
            if (!ok) break;
            for (unsigned y = 0; y < bi.h; y++) {
                size_t dy = (size_t)(row[f] * bi.h + y) * out_w + (size_t)col[f] * bi.w;
                memcpy(crop + dy * (size_t)ch, dec + (size_t)y * pw * (size_t)ch, (size_t)bi.w * (size_t)ch);
            }
        }
    } else if (ok) {
        ok = gray ? bc4_decode(b + bi.data, bi.size, bi.w, bi.h, dec)
                  : bcn_decode(bi.format, b + bi.data, bi.size, bi.w, bi.h, dec);
        if (ok) {
            for (unsigned y = 0; y < bi.h; y++)
                memcpy(crop + (size_t)y * bi.w * (size_t)ch, dec + (size_t)y * pw * (size_t)ch, (size_t)bi.w * (size_t)ch);
        }
    }
    if (!ok) {
        free(b); free(dec); free(crop);
        return (dec && crop) ? sh_asset_fail(why, why_cap, "This light's image uses a format the Workbench cannot show yet.")
                             : sh_asset_fail(why, why_cap, "There was not enough memory to show this light's image.");
    }
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0);     sh_asset_json_string(out, rec.name);
    sh_asset_json_key(out, "type", 1);     sh_asset_json_string(out, rec.type);
    sh_asset_json_key(out, "source", 1);   sh_asset_json_string(out, source_of(rec.box));
    sh_asset_json_key(out, "format", 1);   sh_asset_json_string(out, bim_format_name(bi.format));
    sh_asset_json_key(out, "width", 1);    json_num(out, bi.width);
    sh_asset_json_key(out, "height", 1);   json_num(out, bi.height);
    sh_asset_json_key(out, "w", 1);        json_num(out, out_w);
    sh_asset_json_key(out, "h", 1);        json_num(out, out_h);
    sh_asset_json_key(out, "channels", 1); json_num(out, ch);
    if (is_cube) {
        sh_asset_json_key(out, "cubemap", 1);    json_bool(out, 1);
        sh_asset_json_key(out, "faces", 1);      json_num(out, 6);
        sh_asset_json_key(out, "layout", 1);     sh_asset_json_string(out, "horizontal_cross");
        sh_asset_json_key(out, "faceWidth", 1);  json_num(out, bi.w);
        sh_asset_json_key(out, "faceHeight", 1); json_num(out, bi.h);
    }
    sh_asset_json_key(out, "pixels", 1);   json_base64(out, crop, (size_t)out_w * out_h * (size_t)ch);
    sh_text_append(out, "}", 1);
    free(b); free(dec); free(crop);
    return 1;
}

/* Add { "action", fn } rows above the terminator. */
/* ---- export (asset_export.c) ---- */

int sh_asset_light_image(int kind, const char *name, char *image, size_t image_cap)
{
    sh_imgpreview_record rec;
    char *text = NULL;
    size_t len = 0;
    if (image_cap) image[0] = 0;
    if (!name || !sh_imgpreview_lookup(kind, name, &rec)) return 0;
    if (_stricmp(rec.type, "lightatlas") == 0) { strncpy_s(image, image_cap, rec.name, _TRUNCATE); return 1; }
    if (!read_decl(kind, name, &rec, &text, &len)) return 0;
    light_decl *d = (light_decl *)malloc(sizeof *d);
    if (d) {
        light_parse(text, len, d);
        light_map_value(light_get(d, "lightprojectmap"), image, image_cap, NULL, 0);
        free(d);
    }
    free(text);
    return image_cap && image[0] != 0;
}

static const sh_asset_action g_env_actions[] = {
    { "env_info",      env_info },
    { "light_info",    light_info },
    { "light_cookie",  light_cookie },
    { "table_samples", table_samples },
    { "table_list",    table_list },
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_env = { "env", g_env_actions };
