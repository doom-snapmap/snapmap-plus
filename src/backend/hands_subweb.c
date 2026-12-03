/* hands_subweb.c -- pure additive composer for first-person hands animWeb subWebs (hands_subweb.h). */
#include "hands_subweb.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp_json.h"
#include "../common/text.h"

/* ---------------- Lexer (skips whitespace and // / /* comments) ---------------- */

typedef enum hs_tok_kind {
    HS_EOF = 0,
    HS_WORD,
    HS_STR,
    HS_LB,
    HS_RB,
    HS_EQ,
    HS_SEMI,
    HS_OTHER
} hs_tok_kind;

typedef struct hs_tok {
    hs_tok_kind k;
    const char *p;      /* for HS_STR: inside quotes; otherwise token slice */
    size_t      n;
    size_t      start;  /* byte offset of token start (including opening quote for HS_STR) */
    size_t      end;    /* byte offset one past token end */
} hs_tok;

typedef struct hs_lex {
    const char *t;
    size_t      len;
    size_t      pos;
} hs_lex;

static void hs_skip_ws(hs_lex *lx)
{
    while (lx->pos < lx->len) {
        unsigned char c = (unsigned char)lx->t[lx->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            lx->pos++;
            continue;
        }
        if (c == '/' && lx->pos + 1 < lx->len && lx->t[lx->pos + 1] == '/') {
            lx->pos += 2;
            while (lx->pos < lx->len && lx->t[lx->pos] != '\n') lx->pos++;
            continue;
        }
        if (c == '/' && lx->pos + 1 < lx->len && lx->t[lx->pos + 1] == '*') {
            lx->pos += 2;
            while (lx->pos + 1 < lx->len && !(lx->t[lx->pos] == '*' && lx->t[lx->pos + 1] == '/'))
                lx->pos++;
            lx->pos = (lx->pos + 2 <= lx->len) ? lx->pos + 2 : lx->len;
            continue;
        }
        break;
    }
}

static int hs_word_char(unsigned char c)
{
    return isalnum(c) || c == '_' || c == '[' || c == ']' || c == '-' || c == '.' || c == '+' || c == '$';
}

static hs_tok hs_next(hs_lex *lx)
{
    hs_tok tok = { HS_EOF, NULL, 0, lx->pos, lx->pos };
    unsigned char c;
    hs_skip_ws(lx);
    tok.start = lx->pos;
    if (lx->pos >= lx->len) { tok.end = lx->pos; return tok; }
    c = (unsigned char)lx->t[lx->pos];
    if (c == '{') { tok.k = HS_LB; tok.p = lx->t + lx->pos; tok.n = 1; tok.end = ++lx->pos; return tok; }
    if (c == '}') { tok.k = HS_RB; tok.p = lx->t + lx->pos; tok.n = 1; tok.end = ++lx->pos; return tok; }
    if (c == '=') { tok.k = HS_EQ; tok.p = lx->t + lx->pos; tok.n = 1; tok.end = ++lx->pos; return tok; }
    if (c == ';') { tok.k = HS_SEMI; tok.p = lx->t + lx->pos; tok.n = 1; tok.end = ++lx->pos; return tok; }
    if (c == '"') {
        size_t s = ++lx->pos;
        while (lx->pos < lx->len && lx->t[lx->pos] != '"' && lx->t[lx->pos] != '\n') {
            if (lx->t[lx->pos] == '\\' && lx->pos + 1 < lx->len) lx->pos++;
            lx->pos++;
        }
        tok.k = HS_STR;
        tok.p = lx->t + s;
        tok.n = lx->pos - s;
        if (lx->pos < lx->len && lx->t[lx->pos] == '"') lx->pos++;
        tok.end = lx->pos;
        return tok;
    }
    if (hs_word_char(c)) {
        size_t s = lx->pos;
        while (lx->pos < lx->len && hs_word_char((unsigned char)lx->t[lx->pos])) lx->pos++;
        tok.k = HS_WORD;
        tok.p = lx->t + s;
        tok.n = lx->pos - s;
        tok.end = lx->pos;
        return tok;
    }
    tok.k = HS_OTHER;
    tok.p = lx->t + lx->pos;
    tok.n = 1;
    tok.end = ++lx->pos;
    return tok;
}

static hs_tok hs_peek(const hs_lex *lx)
{
    hs_lex copy = *lx;
    return hs_next(&copy);
}

static int hs_is_word(const hs_tok *t, const char *w)
{
    size_t wn = strlen(w);
    return t->k == HS_WORD && t->n == wn && _strnicmp(t->p, w, wn) == 0;
}

static int hs_is_item_word(const hs_tok *t)
{
    return t->k == HS_WORD && t->n >= 7 && _strnicmp(t->p, "item[", 5) == 0 && t->p[t->n - 1] == ']';
}

static int hs_parse_int(const hs_tok *t, int *out)
{
    char buf[32];
    char *end = NULL;
    long v;
    if (t->k != HS_WORD || t->n == 0 || t->n >= sizeof buf) return 0;
    if (!isdigit((unsigned char)t->p[0])) return 0;
    memcpy(buf, t->p, t->n);
    buf[t->n] = 0;
    v = strtol(buf, &end, 10);
    if (!end || *end != 0 || v < 0 || v > 1000000) return 0;
    *out = (int)v;
    return 1;
}

/* Given lx positioned immediately AFTER an opening '{', advance past its matching '}'.
 * Returns 1 and writes the byte offset of the matching '}' to *close_pos; 0 if unbalanced. */
static int hs_skip_block(hs_lex *lx, size_t *close_pos)
{
    int depth = 1;
    while (depth > 0) {
        hs_tok t = hs_next(lx);
        if (t.k == HS_EOF) return 0;
        if (t.k == HS_LB) depth++;
        else if (t.k == HS_RB) {
            depth--;
            if (depth == 0) {
                if (close_pos) *close_pos = t.start;
                return 1;
            }
        }
    }
    return 0;
}

/* ---------------- Small dynamic lists ---------------- */

typedef struct hs_model_entry {
    char *model;
    char *alias;
} hs_model_entry;

typedef struct hs_subweb_entry {
    char  *name;
    size_t body_start;  /* inside the outer '{ ... }' of this subWeb or item[i] */
    size_t body_end;
    int    is_assign;   /* 1 if parsed from assignment-style item[i] = { ... }, 0 if bare subWeb "x" { ... } */
} hs_subweb_entry;

typedef struct hs_kv_entry {
    char  *key;
    size_t raw_start;
    size_t raw_end;
} hs_kv_entry;

typedef struct hs_parsed_frag {
    hs_model_entry  *models;
    int              nmodels, cmodels;
    hs_subweb_entry *subwebs;
    int              nsubwebs, csubwebs;
    hs_kv_entry     *states;
    int              nstates, cstates;
    hs_kv_entry     *scalars;
    int              nscalars, cscalars;
} hs_parsed_frag;

static void hs_parsed_frag_free(hs_parsed_frag *f)
{
    int i;
    if (!f) return;
    for (i = 0; i < f->nmodels; i++) { free(f->models[i].model); free(f->models[i].alias); }
    free(f->models);
    for (i = 0; i < f->nsubwebs; i++) free(f->subwebs[i].name);
    free(f->subwebs);
    for (i = 0; i < f->nstates; i++) free(f->states[i].key);
    free(f->states);
    for (i = 0; i < f->nscalars; i++) free(f->scalars[i].key);
    free(f->scalars);
    memset(f, 0, sizeof *f);
}

static int hs_frag_push_model(hs_parsed_frag *f, const char *m, size_t mn, const char *a, size_t an)
{
    char *mc, *ac;
    if (f->nmodels == f->cmodels) {
        int c = f->cmodels ? f->cmodels * 2 : 8;
        hs_model_entry *g = (hs_model_entry *)realloc(f->models, (size_t)c * sizeof *g);
        if (!g) return 0;
        f->models = g;
        f->cmodels = c;
    }
    mc = sh_textn(m, mn);
    ac = sh_textn(a ? a : "", a ? an : 0);
    if (!mc || !ac) { free(mc); free(ac); return 0; }
    f->models[f->nmodels].model = mc;
    f->models[f->nmodels].alias = ac;
    f->nmodels++;
    return 1;
}

static int hs_frag_push_subweb(hs_parsed_frag *f, const char *name, size_t nn,
                               size_t body_start, size_t body_end, int is_assign)
{
    char *nc;
    if (f->nsubwebs == f->csubwebs) {
        int c = f->csubwebs ? f->csubwebs * 2 : 8;
        hs_subweb_entry *g = (hs_subweb_entry *)realloc(f->subwebs, (size_t)c * sizeof *g);
        if (!g) return 0;
        f->subwebs = g;
        f->csubwebs = c;
    }
    nc = sh_textn(name, nn);
    if (!nc) return 0;
    f->subwebs[f->nsubwebs].name = nc;
    f->subwebs[f->nsubwebs].body_start = body_start;
    f->subwebs[f->nsubwebs].body_end = body_end;
    f->subwebs[f->nsubwebs].is_assign = is_assign;
    f->nsubwebs++;
    return 1;
}

static int hs_frag_push_kv(hs_kv_entry **arr, int *n, int *cap,
                           const char *key, size_t kn, size_t rs, size_t re)
{
    char *kc;
    if (*n == *cap) {
        int c = *cap ? *cap * 2 : 8;
        hs_kv_entry *g = (hs_kv_entry *)realloc(*arr, (size_t)c * sizeof *g);
        if (!g) return 0;
        *arr = g;
        *cap = c;
    }
    kc = sh_textn(key, kn);
    if (!kc) return 0;
    (*arr)[*n].key = kc;
    (*arr)[*n].raw_start = rs;
    (*arr)[*n].raw_end = re;
    (*n)++;
    return 1;
}

/* ---------------- Fragment parser ---------------- */

/* Parse inside `modelInfos { ... }` or `modelInfos = { ... }`. */
static int hs_parse_model_infos_block(hs_lex *lx, hs_parsed_frag *out)
{
    for (;;) {
        hs_tok t = hs_next(lx);
        if (t.k == HS_EOF || t.k == HS_RB) return 1;
        if (t.k == HS_STR) {
            /* Bare format: "<model>" "<alias>" */
            hs_tok next = hs_peek(lx);
            const char *alias = "";
            size_t alen = 0;
            if (next.k == HS_STR) {
                next = hs_next(lx);
                alias = next.p;
                alen = next.n;
            }
            if (t.n > 0 && !hs_frag_push_model(out, t.p, t.n, alias, alen)) return 0;
        } else if (hs_is_item_word(&t)) {
            /* Assignment format: item[i] = { model = "..."; alias = "..."; } */
            hs_tok eq = hs_peek(lx);
            if (eq.k == HS_EQ) (void)hs_next(lx);
            eq = hs_next(lx);
            if (eq.k == HS_LB) {
                const char *m = NULL, *a = "";
                size_t mn = 0, an = 0;
                int depth = 1;
                while (depth > 0) {
                    hs_tok k = hs_next(lx);
                    if (k.k == HS_EOF) return 1;
                    if (k.k == HS_LB) depth++;
                    else if (k.k == HS_RB) depth--;
                    else if (depth == 1 && hs_is_word(&k, "model")) {
                        if (hs_peek(lx).k == HS_EQ) (void)hs_next(lx);
                        k = hs_next(lx);
                        if (k.k == HS_STR) { m = k.p; mn = k.n; }
                    } else if (depth == 1 && (hs_is_word(&k, "alias") || hs_is_word(&k, "anim"))) {
                        if (hs_peek(lx).k == HS_EQ) (void)hs_next(lx);
                        k = hs_next(lx);
                        if (k.k == HS_STR) { a = k.p; an = k.n; }
                    }
                }
                if (m && mn > 0 && !hs_frag_push_model(out, m, mn, a, an)) return 0;
            }
        } else if (t.k == HS_LB) {
            if (!hs_skip_block(lx, NULL)) return 1;
        }
    }
}

/* Scan an assignment-style subweb body `{ name = "<n>"; ... }` for its top-level `name`. */
static int hs_find_assign_name(const char *text, size_t start, size_t end,
                               const char **name_out, size_t *len_out)
{
    hs_lex lx = { text, end, start };
    int depth = 0;
    *name_out = NULL;
    *len_out = 0;
    for (;;) {
        hs_tok t = hs_next(&lx);
        if (t.k == HS_EOF) return 0;
        if (t.k == HS_LB) { depth++; continue; }
        if (t.k == HS_RB) { if (depth > 0) depth--; continue; }
        if (depth == 0 && hs_is_word(&t, "name")) {
            if (hs_peek(&lx).k == HS_EQ) (void)hs_next(&lx);
            t = hs_next(&lx);
            if (t.k == HS_STR && t.n > 0) {
                *name_out = t.p;
                *len_out = t.n;
                return 1;
            }
        }
    }
}

/* Parse inside `subWebs { ... }` or `subWebs = { ... }`. */
static int hs_parse_subwebs_block(hs_lex *lx, hs_parsed_frag *out)
{
    for (;;) {
        hs_tok t = hs_next(lx);
        if (t.k == HS_EOF || t.k == HS_RB) return 1;
        if (hs_is_word(&t, "subWeb")) {
            hs_tok name = hs_next(lx);
            hs_tok lb = hs_next(lx);
            size_t close_pos = 0;
            if (name.k != HS_STR || lb.k != HS_LB) continue;
            if (!hs_skip_block(lx, &close_pos)) return 1;
            if (name.n > 0 && !hs_frag_push_subweb(out, name.p, name.n, lb.end, close_pos, 0))
                return 0;
        } else if (hs_is_item_word(&t)) {
            hs_tok lb;
            size_t close_pos = 0;
            if (hs_peek(lx).k == HS_EQ) (void)hs_next(lx);
            lb = hs_next(lx);
            if (lb.k != HS_LB) continue;
            if (!hs_skip_block(lx, &close_pos)) return 1;
            {
                const char *nm = NULL;
                size_t nlen = 0;
                if (hs_find_assign_name(lx->t, lb.end, close_pos, &nm, &nlen)) {
                    if (!hs_frag_push_subweb(out, nm, nlen, lb.end, close_pos, 1)) return 0;
                }
            }
        } else if (t.k == HS_LB) {
            if (!hs_skip_block(lx, NULL)) return 1;
        }
    }
}

/* Parse optional bare `states { state "<name>" { ... } }` block. */
static int hs_parse_states_block(hs_lex *lx, hs_parsed_frag *out)
{
    for (;;) {
        hs_tok t = hs_next(lx);
        if (t.k == HS_EOF || t.k == HS_RB) return 1;
        if (hs_is_word(&t, "state")) {
            hs_tok nm = hs_next(lx);
            hs_tok lb = hs_next(lx);
            size_t close_pos = 0;
            if (nm.k != HS_STR || lb.k != HS_LB) continue;
            if (!hs_skip_block(lx, &close_pos)) return 1;
            if (nm.n > 0 && !hs_frag_push_kv(&out->states, &out->nstates, &out->cstates,
                                             nm.p, nm.n, t.start, close_pos + 1))
                return 0;
        } else if (t.k == HS_LB) {
            if (!hs_skip_block(lx, NULL)) return 1;
        }
    }
}

/* Parse optional bare `scalars { <name> <val> }` block. */
static int hs_parse_scalars_block(hs_lex *lx, hs_parsed_frag *out)
{
    for (;;) {
        hs_tok k = hs_next(lx);
        hs_tok v;
        if (k.k == HS_EOF || k.k == HS_RB) return 1;
        if (k.k == HS_LB) { if (!hs_skip_block(lx, NULL)) return 1; continue; }
        if (k.k != HS_WORD) continue;
        v = hs_peek(lx);
        if (v.k == HS_WORD || v.k == HS_STR) {
            v = hs_next(lx);
            if (!hs_frag_push_kv(&out->scalars, &out->nscalars, &out->cscalars,
                                 k.p, k.n, k.start, v.end))
                return 0;
        }
    }
}

static int hs_parse_fragment(const char *text, size_t len, hs_parsed_frag *out)
{
    hs_lex lx = { text, len, 0 };
    memset(out, 0, sizeof *out);
    if (!text || !len) return 1;
    for (;;) {
        hs_tok t = hs_next(&lx);
        if (t.k == HS_EOF) break;
        if (hs_is_word(&t, "modelInfos")) {
            hs_tok next = hs_peek(&lx);
            if (next.k == HS_EQ) (void)hs_next(&lx);
            if (hs_peek(&lx).k == HS_LB) {
                (void)hs_next(&lx);
                if (!hs_parse_model_infos_block(&lx, out)) { hs_parsed_frag_free(out); return 0; }
            }
        } else if (hs_is_word(&t, "subWebs")) {
            hs_tok next = hs_peek(&lx);
            if (next.k == HS_EQ) (void)hs_next(&lx);
            if (hs_peek(&lx).k == HS_LB) {
                (void)hs_next(&lx);
                if (!hs_parse_subwebs_block(&lx, out)) { hs_parsed_frag_free(out); return 0; }
            }
        } else if (hs_is_word(&t, "subWeb")) {
            /* Bare top-level `subWeb "<name>" { ... }` shorthand */
            hs_tok name = hs_next(&lx);
            hs_tok lb = hs_next(&lx);
            size_t close_pos = 0;
            if (name.k == HS_STR && lb.k == HS_LB && hs_skip_block(&lx, &close_pos)) {
                if (name.n > 0 && !hs_frag_push_subweb(out, name.p, name.n, lb.end, close_pos, 0)) {
                    hs_parsed_frag_free(out);
                    return 0;
                }
            }
        } else if (hs_is_word(&t, "states")) {
            if (hs_peek(&lx).k == HS_LB) {
                (void)hs_next(&lx);
                if (!hs_parse_states_block(&lx, out)) { hs_parsed_frag_free(out); return 0; }
            }
        } else if (hs_is_word(&t, "scalars")) {
            if (hs_peek(&lx).k == HS_LB) {
                (void)hs_next(&lx);
                if (!hs_parse_scalars_block(&lx, out)) { hs_parsed_frag_free(out); return 0; }
            }
        }
    }
    return 1;
}

int sh_hs_fragment_read(const char *text, size_t len, sh_hs_fragment_info *out)
{
    hs_parsed_frag f;
    int i;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!hs_parse_fragment(text, len, &f)) return 0;
    if (f.nmodels > 0) {
        out->models = (char **)calloc((size_t)f.nmodels, sizeof(char *));
        if (!out->models) { hs_parsed_frag_free(&f); return 0; }
        for (i = 0; i < f.nmodels; i++) {
            out->models[i] = f.models[i].model;
            f.models[i].model = NULL;
        }
        out->nmodels = f.nmodels;
    }
    if (f.nsubwebs > 0) {
        out->subwebs = (char **)calloc((size_t)f.nsubwebs, sizeof(char *));
        if (!out->subwebs) { sh_hs_fragment_free(out); hs_parsed_frag_free(&f); return 0; }
        for (i = 0; i < f.nsubwebs; i++) {
            out->subwebs[i] = f.subwebs[i].name;
            f.subwebs[i].name = NULL;
        }
        out->nsubwebs = f.nsubwebs;
    }
    hs_parsed_frag_free(&f);
    return 1;
}

void sh_hs_fragment_free(sh_hs_fragment_info *info)
{
    int i;
    if (!info) return;
    for (i = 0; i < info->nmodels; i++) free(info->models[i]);
    free(info->models);
    for (i = 0; i < info->nsubwebs; i++) free(info->subwebs[i]);
    free(info->subwebs);
    memset(info, 0, sizeof *info);
}

/* ---------------- Registry build & parse ---------------- */

static void hs_warnf(sh_hs_warn_fn warn, void *ctx, int *oom, const char *fmt, ...)
{
    va_list ap;
    char *s;
    if (!warn) return;
    va_start(ap, fmt);
    s = sh_vtextf(fmt, ap);
    va_end(ap);
    if (!s) { if (oom) *oom = 1; return; }
    warn(ctx, s);
    free(s);
}

static void hs_put_jstr(sh_text_buf *b, const char *s)
{
    const char *p;
    sh_text_append(b, "\"", 1);
    for (p = s ? s : ""; *p; p++) {
        if (*p == '"' || *p == '\\') { sh_text_append(b, "\\", 1); sh_text_append(b, p, 1); }
        else if (*p == '\n') sh_text_append(b, "\\n", 2);
        else if (*p == '\r') sh_text_append(b, "\\r", 2);
        else if (*p == '\t') sh_text_append(b, "\\t", 2);
        else sh_text_append(b, p, 1);
    }
    sh_text_append(b, "\"", 1);
}

char *sh_hs_build_registry(const char *salt, const char *const *paths, int n,
                           sh_hs_read_fn read_fn, void *read_ctx,
                           sh_hs_warn_fn warn_fn, void *warn_ctx, int *oom)
{
    sh_text_buf out = { 0 };
    char **seen_sw = NULL;
    int nseen_sw = 0, cseen_sw = 0;
    int i, k, rows = 0, dummy = 0;
    if (!oom) oom = &dummy;
    *oom = 0;
    if (!salt || !paths || n <= 0 || !read_fn) return NULL;
    sh_text_append(&out, "[", 1);
    for (i = 0; i < n; i++) {
        const char *path = paths[i];
        char *body = NULL, *req = NULL;
        size_t blen = 0;
        int dup = 0, found;
        sh_hs_fragment_info info;
        if (!path || !path[0]) continue;
        for (k = 0; k < i && !dup; k++) dup = paths[k] && sh_path_eq(paths[k], path);
        if (dup) {
            hs_warnf(warn_fn, warn_ctx, oom,
                     "mod.json hands_subwebs lists \"%s\" twice; the second entry is ignored.", path);
            continue;
        }
        found = read_fn(read_ctx, path, &body, &blen, &req);
        if (found <= 0) {
            free(body);
            free(req);
            hs_warnf(warn_fn, warn_ctx, oom, found < 0
                     ? "mod.json hands_subwebs: \"%s\" could not be read, so it was left out."
                     : "mod.json hands_subwebs: \"%s\" is not a file in this mod, so it was left out. "
                       "Place fragments under decls/hands_subweb/<name>.decl.", path);
            continue;
        }
        if (!sh_hs_fragment_read(body, blen, &info)) {
            free(body);
            free(req);
            *oom = 1;
            break;
        }
        free(body);
        if (info.nsubwebs == 0) {
            hs_warnf(warn_fn, warn_ctx, oom,
                     "mod.json hands_subwebs: \"%s\" defines no subWeb entries, so it was left out.", path);
            sh_hs_fragment_free(&info);
            free(req);
            continue;
        }
        /* Warn on duplicate subweb names across fragments within the same mod. */
        for (k = 0; k < info.nsubwebs; k++) {
            int j, sw_dup = 0;
            for (j = 0; j < nseen_sw && !sw_dup; j++)
                sw_dup = _stricmp(seen_sw[j], info.subwebs[k]) == 0;
            if (sw_dup) {
                hs_warnf(warn_fn, warn_ctx, oom,
                         "mod.json hands_subwebs: subWeb \"%s\" in \"%s\" was already defined by an earlier entry; "
                         "the first definition wins.", info.subwebs[k], path);
            } else {
                if (nseen_sw == cseen_sw) {
                    int c = cseen_sw ? cseen_sw * 2 : 16;
                    char **g = (char **)realloc(seen_sw, (size_t)c * sizeof *g);
                    if (!g) { *oom = 1; break; }
                    seen_sw = g;
                    cseen_sw = c;
                }
                seen_sw[nseen_sw] = sh_text(info.subwebs[k]);
                if (!seen_sw[nseen_sw]) { *oom = 1; break; }
                nseen_sw++;
            }
        }
        if (*oom) { sh_hs_fragment_free(&info); free(req); break; }
        sh_text_append_str(&out, rows ? ",{\"request\":" : "{\"request\":");
        hs_put_jstr(&out, req && req[0] ? req : path);
        sh_text_append_str(&out, ",\"models\":[");
        for (k = 0; k < info.nmodels; k++) {
            if (k) sh_text_append(&out, ",", 1);
            hs_put_jstr(&out, info.models[k]);
        }
        sh_text_append_str(&out, "],\"subwebs\":[");
        for (k = 0; k < info.nsubwebs; k++) {
            if (k) sh_text_append(&out, ",", 1);
            hs_put_jstr(&out, info.subwebs[k]);
        }
        sh_text_append_str(&out, "]}");
        rows++;
        sh_hs_fragment_free(&info);
        free(req);
    }
    sh_text_append(&out, "]", 1);
    for (i = 0; i < nseen_sw; i++) free(seen_sw[i]);
    free(seen_sw);
    if (out.oom) *oom = 1;
    if (*oom || !rows) { free(out.p); return NULL; }
    return out.p;
}

int sh_hs_registry_requests(const char *registries_json, char ***requests_out, int *count_out)
{
    mpj *root, *list;
    char **reqs = NULL;
    int n = 0, cap = 0, i;
    if (requests_out) *requests_out = NULL;
    if (count_out) *count_out = 0;
    if (!registries_json || !strstr(registries_json, "\"" SH_HS_REGISTRY_KEY "\"")) return 1;
    root = mpj_parse(registries_json, strlen(registries_json));
    if (!root) return 1;
    list = root->type == MPJ_OBJ ? mpj_get(root, SH_HS_REGISTRY_KEY) : NULL;
    for (i = 0; list && list->type == MPJ_ARR && i < list->n; i++) {
        const mpj *e = list->items[i];
        const mpj *rv = (e && e->type == MPJ_OBJ) ? mpj_get(e, "request") : NULL;
        const char *rs = (rv && rv->type == MPJ_STR && rv->text && rv->text[0]) ? rv->text : NULL;
        if (!rs) continue;
        if (n == cap) {
            int c = cap ? cap * 2 : 8;
            char **g = (char **)realloc(reqs, (size_t)c * sizeof *g);
            if (!g) { sh_hs_requests_free(reqs, n); mpj_free(root); return 0; }
            reqs = g;
            cap = c;
        }
        reqs[n] = sh_text(rs);
        if (!reqs[n]) { sh_hs_requests_free(reqs, n); mpj_free(root); return 0; }
        n++;
    }
    mpj_free(root);
    if (requests_out) *requests_out = reqs;
    else sh_hs_requests_free(reqs, n);
    if (count_out) *count_out = n;
    return 1;
}

void sh_hs_requests_free(char **requests, int count)
{
    int i;
    if (!requests) return;
    for (i = 0; i < count; i++) free(requests[i]);
    free(requests);
}

/* ---------------- Weapon switch edges ---------------- */

/* The hands web moves between two weapons' subWebs along edges: the held subWeb's
 * "bringdown" node carries one edge to every other subWeb's "bringup" node and, where
 * that subWeb has one, a twin to its "bringup_intro" (a first draw). The engine's path
 * search follows edges only, so a subWeb no edge reaches is never drawn and one with no
 * edge out is never put away. A fragment cannot write these itself: it does not know
 * which other subWebs the composed web holds. */
#define HS_NODE_BRINGDOWN  "bringdown"
#define HS_NODE_BRINGUP    "bringup"
#define HS_NODE_INTRO      "bringup_intro"
#define HS_NODE_MOD_SELECT "generic_unhide_mod_select"

typedef struct hs_switch_info {
    int    has_bringdown, has_bringup, has_intro, has_mod_select;
    int    bd_has_edges;    /* the bringdown node has an edges block */
    size_t bd_insert;       /* offset of the '}' closing that edges block, or the node when it has none */
    int    edge_count;      /* total edges across all nodes in this subWeb */
    char **targets;         /* sorted "<toState>\n<toSubWeb>" of the cross-subWeb edges bringdown already has */
    int    ntargets, ctargets;
} hs_switch_info;

static void hs_switch_info_free(hs_switch_info *s)
{
    int i;
    for (i = 0; i < s->ntargets; i++) free(s->targets[i]);
    free(s->targets);
    memset(s, 0, sizeof *s);
}

static int hs_str_cmp_ci(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return _stricmp(sa, sb);
}

static int hs_switch_has_target(const hs_switch_info *s, const char *state, const char *subweb)
{
    size_t sn, wn;
    char key_buf[256];
    const char *key;
    int lo, hi;
    if (!s || s->ntargets == 0) return 0;
    sn = strlen(state);
    wn = strlen(subweb);
    if (sn + wn + 2 <= sizeof key_buf) {
        memcpy(key_buf, state, sn);
        key_buf[sn] = '\n';
        memcpy(key_buf + sn + 1, subweb, wn + 1);
        key = key_buf;
        lo = 0;
        hi = s->ntargets - 1;
        while (lo <= hi) {
            int mid = lo + (hi - lo) / 2;
            int cmp = _stricmp(s->targets[mid], key);
            if (cmp == 0) return 1;
            if (cmp < 0) lo = mid + 1;
            else hi = mid - 1;
        }
        return 0;
    }
    for (lo = 0; lo < s->ntargets; lo++) {
        const char *t = s->targets[lo];
        if (_strnicmp(t, state, sn) == 0 && t[sn] == '\n' && _stricmp(t + sn + 1, subweb) == 0) return 1;
    }
    return 0;
}

/* Count bare edge blocks `{ ... }` inside an `edges { ... }` body. */
static int hs_count_edges_block(const char *text, size_t start, size_t end)
{
    hs_lex lx = { text, end, start };
    int count = 0;
    for (;;) {
        hs_tok t = hs_next(&lx);
        if (t.k == HS_EOF) return count;
        if (t.k == HS_LB) {
            count++;
            if (!hs_skip_block(&lx, NULL)) return count;
        }
    }
}

/* Read the edges of one bare `edges { edge { toState "x" toSubWeb "y" ... } }` body. */
static int hs_scan_switch_edges(const char *text, size_t start, size_t end, hs_switch_info *out)
{
    hs_lex lx = { text, end, start };
    for (;;) {
        hs_tok t = hs_next(&lx);
        if (t.k == HS_EOF) return 1;
        if (t.k == HS_LB) {
            const char *state = NULL, *subweb = NULL;
            size_t state_n = 0, subweb_n = 0;
            int depth = 1;
            out->edge_count++;
            while (depth > 0) {
                hs_tok k = hs_next(&lx);
                if (k.k == HS_EOF) return 1;
                if (k.k == HS_LB) depth++;
                else if (k.k == HS_RB) depth--;
                else if (depth == 1 && (hs_is_word(&k, "toState") || hs_is_word(&k, "toSubWeb"))) {
                    hs_tok v = hs_next(&lx);
                    if (v.k != HS_STR) continue;
                    if (hs_is_word(&k, "toState")) { state = v.p; state_n = v.n; }
                    else { subweb = v.p; subweb_n = v.n; }
                }
            }
            if (state && subweb && subweb_n > 0) {
                char *pair = (char *)malloc(state_n + subweb_n + 2);
                if (!pair) return 0;
                memcpy(pair, state, state_n);
                pair[state_n] = '\n';
                memcpy(pair + state_n + 1, subweb, subweb_n);
                pair[state_n + subweb_n + 1] = 0;
                if (out->ntargets == out->ctargets) {
                    int c = out->ctargets ? out->ctargets * 2 : 32;
                    char **g = (char **)realloc(out->targets, (size_t)c * sizeof *g);
                    if (!g) { free(pair); return 0; }
                    out->targets = g;
                    out->ctargets = c;
                }
                out->targets[out->ntargets++] = pair;
            }
        }
    }
}

/* Read the switch nodes and total edge count of one bare subWeb body text[start..end).
 * Returns 0 only when out of memory. */
static int hs_scan_switch(const char *text, size_t start, size_t end, hs_switch_info *out)
{
    hs_lex lx = { text, end, start };
    memset(out, 0, sizeof *out);
    for (;;) {
        hs_tok t = hs_next(&lx);
        if (t.k == HS_EOF) break;
        if (t.k == HS_LB) { if (!hs_skip_block(&lx, NULL)) break; continue; }
        if (!hs_is_word(&t, "node")) continue;
        {
            hs_tok name = hs_next(&lx);
            hs_tok lb = hs_next(&lx);
            hs_lex body;
            size_t node_close = 0;
            int is_first_bringdown;
            if (name.k != HS_STR || lb.k != HS_LB) continue;
            body = lx;
            if (!hs_skip_block(&lx, &node_close)) break;
            if (name.n == strlen(HS_NODE_BRINGUP) && !_strnicmp(name.p, HS_NODE_BRINGUP, name.n)) out->has_bringup = 1;
            if (name.n == strlen(HS_NODE_INTRO) && !_strnicmp(name.p, HS_NODE_INTRO, name.n)) out->has_intro = 1;
            if (name.n == strlen(HS_NODE_MOD_SELECT) && !_strnicmp(name.p, HS_NODE_MOD_SELECT, name.n)) out->has_mod_select = 1;
            is_first_bringdown = !out->has_bringdown &&
                                 name.n == strlen(HS_NODE_BRINGDOWN) &&
                                 !_strnicmp(name.p, HS_NODE_BRINGDOWN, name.n);
            if (is_first_bringdown) {
                out->has_bringdown = 1;
                out->bd_insert = node_close;
            }
            body.len = node_close;
            for (;;) {
                hs_tok k = hs_next(&body);
                if (k.k == HS_EOF) break;
                if (hs_is_word(&k, "edges") && hs_peek(&body).k == HS_LB) {
                    hs_tok elb = hs_next(&body);
                    size_t edges_close = 0;
                    if (!hs_skip_block(&body, &edges_close)) break;
                    if (is_first_bringdown && !out->bd_has_edges) {
                        out->bd_has_edges = 1;
                        out->bd_insert = edges_close;
                        if (!hs_scan_switch_edges(text, elb.end, edges_close, out)) return 0;
                    } else {
                        out->edge_count += hs_count_edges_block(text, elb.end, edges_close);
                    }
                    continue;
                }
                if (k.k == HS_LB && !hs_skip_block(&body, NULL)) break;
            }
        }
    }
    if (out->ntargets > 1)
        qsort(out->targets, (size_t)out->ntargets, sizeof *out->targets, hs_str_cmp_ci);
    return 1;
}

/* One switch edge as the stock web writes it: the last three frames of the bringdown
 * blend into the first three of the bringup. */
static void hs_put_switch_edge(sh_text_buf *b, const char *state, const char *subweb)
{
    sh_text_append_str(b, "\t\t\t\t\tedge {\n\t\t\t\t\t\ttoState ");
    hs_put_jstr(b, state);
    sh_text_append_str(b, "\n\t\t\t\t\t\ttoSubWeb ");
    hs_put_jstr(b, subweb);
    sh_text_append_str(b, "\n\t\t\t\t\t\tblendParms {\n"
                          "\t\t\t\t\t\t\tsrcAnim \"\"\n"
                          "\t\t\t\t\t\t\texceptSrcAnim \"\"\n"
                          "\t\t\t\t\t\t\tdestAnim \"\"\n"
                          "\t\t\t\t\t\t\tsourceStartFrame 3\n"
                          "\t\t\t\t\t\t\tsourceDuration 3\n"
                          "\t\t\t\t\t\t\tdestStartFrame 0\n"
                          "\t\t\t\t\t\t\tdestDuration 3\n"
                          "\t\t\t\t\t\t\tsourceEndRelative\n"
                          "\t\t\t\t\t\t}\n"
                          "\t\t\t\t\t}\n");
}

/* The edges `from` lacks toward `to` (its bringup and, only where it declares them,
 * its bringup_intro and generic_unhide_mod_select). When `b` is NULL, counts only. */
static int hs_put_switch_pair(sh_text_buf *b, const hs_switch_info *from,
                              const char *to_name, const hs_switch_info *to)
{
    int n = 0;
    if (!to->has_bringup) return 0;
    if (!hs_switch_has_target(from, HS_NODE_BRINGUP, to_name)) {
        if (b) hs_put_switch_edge(b, HS_NODE_BRINGUP, to_name);
        n++;
    }
    if (to->has_intro && !hs_switch_has_target(from, HS_NODE_INTRO, to_name)) {
        if (b) hs_put_switch_edge(b, HS_NODE_INTRO, to_name);
        n++;
    }
    if (to->has_mod_select && !hs_switch_has_target(from, HS_NODE_MOD_SELECT, to_name)) {
        if (b) hs_put_switch_edge(b, HS_NODE_MOD_SELECT, to_name);
        n++;
    }
    return n;
}

/* Wrap freshly written edges for a bringdown node that has no edges block of its own. */
static void hs_wrap_edges_block(sh_text_buf *edges)
{
    sh_text_buf w = { 0 };
    if (!edges->n) return;
    sh_text_append_str(&w, "\t\t\t\tedges {\n");
    sh_text_append(&w, edges->p, edges->n);
    sh_text_append_str(&w, "\t\t\t\t}\n");
    if (edges->oom) w.oom = 1;
    free(edges->p);
    *edges = w;
}

/* ---------------- Stock target analysis ---------------- */

typedef struct hs_stock_info {
    int    is_assign;           /* 1: edit = { modelInfos = { num = ... } }, 0: bare animWeb */
    int    has_models;
    int    has_subwebs;
    int    has_states;
    int    has_scalars;
    size_t models_close;        /* byte offset of closing '}' of stock modelInfos */
    size_t models_num_start;    /* byte offset of stock modelInfos num digits (assign mode) */
    size_t models_num_end;
    int    has_models_num;
    size_t subwebs_close;       /* byte offset of closing '}' of stock subWebs */
    size_t subwebs_num_start;   /* byte offset of stock subWebs num digits (assign mode) */
    size_t subwebs_num_end;
    int    has_subwebs_num;
    size_t states_close;
    size_t scalars_close;
    char **models;
    int    nmodels, cmodels;
    char **subwebs;
    int    nsubwebs, csubwebs;
    char **states;
    int    nstates, cstates;
    char **scalars;
    int    nscalars, cscalars;
    hs_switch_info *switches;   /* bare form: the switch nodes of each stock subWeb, in the web's order */
    int    nswitches, cswitches;
} hs_stock_info;

static void hs_stock_info_free(hs_stock_info *s)
{
    int i;
    if (!s) return;
    for (i = 0; i < s->nswitches; i++) hs_switch_info_free(&s->switches[i]);
    free(s->switches);
    for (i = 0; i < s->nmodels; i++) free(s->models[i]);
    free(s->models);
    for (i = 0; i < s->nsubwebs; i++) free(s->subwebs[i]);
    free(s->subwebs);
    for (i = 0; i < s->nstates; i++) free(s->states[i]);
    free(s->states);
    for (i = 0; i < s->nscalars; i++) free(s->scalars[i]);
    free(s->scalars);
    memset(s, 0, sizeof *s);
}

static int hs_strlist_push(char ***arr, int *n, int *cap, const char *p, size_t pn)
{
    char *copy;
    if (*n == *cap) {
        int c = *cap ? *cap * 2 : 32;
        char **g = (char **)realloc(*arr, (size_t)c * sizeof *g);
        if (!g) return 0;
        *arr = g;
        *cap = c;
    }
    copy = sh_textn(p, pn);
    if (!copy) return 0;
    (*arr)[(*n)++] = copy;
    return 1;
}

static int hs_strlist_find_path(char *const *arr, int n, const char *needle)
{
    int i;
    for (i = 0; i < n; i++)
        if (sh_path_eq(arr[i], needle)) return i;
    return -1;
}

static int hs_strlist_find_ci(char *const *arr, int n, const char *needle)
{
    int i;
    for (i = 0; i < n; i++)
        if (_stricmp(arr[i], needle) == 0) return i;
    return -1;
}

static int hs_scan_stock(const char *text, size_t len, hs_stock_info *st)
{
    hs_lex lx = { text, len, 0 };
    memset(st, 0, sizeof *st);
    for (;;) {
        hs_tok t = hs_next(&lx);
        if (t.k == HS_EOF) break;
        if (!st->has_models && hs_is_word(&t, "modelInfos")) {
            int assign = 0;
            if (hs_peek(&lx).k == HS_EQ) { (void)hs_next(&lx); assign = 1; }
            if (hs_peek(&lx).k != HS_LB) continue;
            (void)hs_next(&lx);
            st->has_models = 1;
            st->is_assign = assign;
            for (;;) {
                hs_tok k = hs_next(&lx);
                if (k.k == HS_EOF) return 0;
                if (k.k == HS_RB) { st->models_close = k.start; break; }
                if (!assign && k.k == HS_STR) {
                    if (!hs_strlist_push(&st->models, &st->nmodels, &st->cmodels, k.p, k.n)) return -1;
                    if (hs_peek(&lx).k == HS_STR) (void)hs_next(&lx);
                } else if (assign && hs_is_word(&k, "num")) {
                    hs_tok v;
                    if (hs_peek(&lx).k == HS_EQ) (void)hs_next(&lx);
                    v = hs_next(&lx);
                    if (v.k == HS_WORD) {
                        st->models_num_start = v.start;
                        st->models_num_end = v.end;
                        st->has_models_num = 1;
                    }
                } else if (assign && hs_is_item_word(&k)) {
                    if (hs_peek(&lx).k == HS_EQ) (void)hs_next(&lx);
                    if (hs_next(&lx).k == HS_LB) {
                        const char *m = "";
                        size_t mn = 0;
                        int depth = 1;
                        while (depth > 0) {
                            hs_tok f = hs_next(&lx);
                            if (f.k == HS_EOF) return 0;
                            if (f.k == HS_LB) depth++;
                            else if (f.k == HS_RB) depth--;
                            else if (depth == 1 && hs_is_word(&f, "model")) {
                                if (hs_peek(&lx).k == HS_EQ) (void)hs_next(&lx);
                                f = hs_next(&lx);
                                if (f.k == HS_STR) { m = f.p; mn = f.n; }
                            }
                        }
                        if (!hs_strlist_push(&st->models, &st->nmodels, &st->cmodels, m, mn)) return -1;
                    }
                } else if (k.k == HS_LB) {
                    if (!hs_skip_block(&lx, NULL)) return 0;
                }
            }
        } else if (!st->has_subwebs && hs_is_word(&t, "subWebs")) {
            int assign = 0;
            if (hs_peek(&lx).k == HS_EQ) { (void)hs_next(&lx); assign = 1; }
            if (hs_peek(&lx).k != HS_LB) continue;
            (void)hs_next(&lx);
            st->has_subwebs = 1;
            if (assign) st->is_assign = 1;
            for (;;) {
                hs_tok k = hs_next(&lx);
                if (k.k == HS_EOF) return 0;
                if (k.k == HS_RB) { st->subwebs_close = k.start; break; }
                if (!assign && hs_is_word(&k, "subWeb")) {
                    hs_tok nm = hs_next(&lx);
                    hs_tok lb = hs_next(&lx);
                    if (nm.k == HS_STR && lb.k == HS_LB) {
                        size_t body_close = 0;
                        if (!hs_strlist_push(&st->subwebs, &st->nsubwebs, &st->csubwebs, nm.p, nm.n)) return -1;
                        if (!hs_skip_block(&lx, &body_close)) return 0;
                        if (st->nswitches == st->cswitches) {
                            int c = st->cswitches ? st->cswitches * 2 : 32;
                            hs_switch_info *g = (hs_switch_info *)realloc(st->switches, (size_t)c * sizeof *g);
                            if (!g) return -1;
                            st->switches = g;
                            st->cswitches = c;
                        }
                        if (!hs_scan_switch(text, lb.end, body_close, &st->switches[st->nswitches])) {
                            hs_switch_info_free(&st->switches[st->nswitches]);
                            return -1;
                        }
                        st->nswitches++;
                    }
                } else if (assign && hs_is_word(&k, "num")) {
                    hs_tok v;
                    if (hs_peek(&lx).k == HS_EQ) (void)hs_next(&lx);
                    v = hs_next(&lx);
                    if (v.k == HS_WORD) {
                        st->subwebs_num_start = v.start;
                        st->subwebs_num_end = v.end;
                        st->has_subwebs_num = 1;
                    }
                } else if (assign && hs_is_item_word(&k)) {
                    hs_tok lb;
                    size_t close_pos = 0;
                    if (hs_peek(&lx).k == HS_EQ) (void)hs_next(&lx);
                    lb = hs_next(&lx);
                    if (lb.k == HS_LB) {
                        const char *nm = NULL;
                        size_t nlen = 0;
                        if (!hs_skip_block(&lx, &close_pos)) return 0;
                        if (hs_find_assign_name(text, lb.end, close_pos, &nm, &nlen)) {
                            if (!hs_strlist_push(&st->subwebs, &st->nsubwebs, &st->csubwebs, nm, nlen)) return -1;
                        } else {
                            if (!hs_strlist_push(&st->subwebs, &st->nsubwebs, &st->csubwebs, "", 0)) return -1;
                        }
                    }
                } else if (k.k == HS_LB) {
                    if (!hs_skip_block(&lx, NULL)) return 0;
                }
            }
        } else if (!st->has_states && !st->is_assign && hs_is_word(&t, "states")) {
            if (hs_peek(&lx).k != HS_LB) continue;
            (void)hs_next(&lx);
            st->has_states = 1;
            for (;;) {
                hs_tok k = hs_next(&lx);
                if (k.k == HS_EOF) return 0;
                if (k.k == HS_RB) { st->states_close = k.start; break; }
                if (hs_is_word(&k, "state")) {
                    hs_tok nm = hs_next(&lx);
                    hs_tok lb = hs_next(&lx);
                    if (nm.k == HS_STR && lb.k == HS_LB) {
                        if (!hs_strlist_push(&st->states, &st->nstates, &st->cstates, nm.p, nm.n)) return -1;
                        if (!hs_skip_block(&lx, NULL)) return 0;
                    }
                } else if (k.k == HS_LB) {
                    if (!hs_skip_block(&lx, NULL)) return 0;
                }
            }
        } else if (!st->has_scalars && !st->is_assign && hs_is_word(&t, "scalars")) {
            if (hs_peek(&lx).k != HS_LB) continue;
            (void)hs_next(&lx);
            st->has_scalars = 1;
            for (;;) {
                hs_tok k = hs_next(&lx);
                if (k.k == HS_EOF) return 0;
                if (k.k == HS_RB) { st->scalars_close = k.start; break; }
                if (k.k == HS_LB) { if (!hs_skip_block(&lx, NULL)) return 0; continue; }
                if (k.k == HS_WORD) {
                    if (!hs_strlist_push(&st->scalars, &st->nscalars, &st->cscalars, k.p, k.n)) return -1;
                    if (hs_peek(&lx).k == HS_WORD || hs_peek(&lx).k == HS_STR) (void)hs_next(&lx);
                }
            }
        }
    }
    return st->has_models && st->has_subwebs ? 1 : 0;
}

/* ---------------- modelIndex rewriting ---------------- */

/* Rewrite every `modelIndex <local>` or `modelIndex = <local>` inside text[start..end)
 * where 1 <= local <= nlocal, using map[local] as the replacement index.
 * Local index 0 (hands model) is always left untouched. Comments and strings are preserved. */
static char *hs_rewrite_model_indices(const char *text, size_t start, size_t end,
                                      const int *map, int nlocal, size_t *out_len)
{
    sh_text_buf b = { 0 };
    hs_lex lx = { text, end, start };
    size_t cursor = start;
    for (;;) {
        hs_tok t = hs_next(&lx);
        if (t.k == HS_EOF) break;
        if (hs_is_word(&t, "modelIndex")) {
            hs_tok nxt = hs_peek(&lx);
            hs_tok num;
            int local_idx = -1;
            if (nxt.k == HS_EQ) {
                (void)hs_next(&lx);
                num = hs_peek(&lx);
            } else {
                num = nxt;
            }
            if (hs_parse_int(&num, &local_idx)) {
                (void)hs_next(&lx);
                if (local_idx >= 1 && local_idx <= nlocal) {
                    char rep[32];
                    int rlen = snprintf(rep, sizeof rep, "%d", map[local_idx]);
                    if (num.start > cursor) sh_text_append(&b, text + cursor, num.start - cursor);
                    sh_text_append(&b, rep, (size_t)rlen);
                    cursor = num.end;
                }
            }
        }
    }
    if (end > cursor) sh_text_append(&b, text + cursor, end - cursor);
    if (b.oom) { free(b.p); return NULL; }
    if (!b.p) {
        b.p = (char *)malloc(1);
        if (!b.p) return NULL;
        b.p[0] = 0;
    }
    if (out_len) *out_len = b.n;
    return b.p;
}

/* ---------------- Splicing engine ---------------- */

typedef struct hs_splice {
    size_t      start;
    size_t      end;
    const char *text;
    size_t      len;
} hs_splice;

static int hs_splice_cmp(const void *a, const void *b)
{
    const hs_splice *sa = (const hs_splice *)a;
    const hs_splice *sb = (const hs_splice *)b;
    if (sa->start != sb->start) return sa->start < sb->start ? -1 : 1;
    return sa->end < sb->end ? -1 : sa->end > sb->end ? 1 : 0;
}

static int hs_apply_splices(const char *stock, size_t stock_len,
                            hs_splice *splices, int nsplices,
                            char **out, size_t *out_len)
{
    sh_text_buf b = { 0 };
    size_t cursor = 0;
    int i;
    if (nsplices > 1) qsort(splices, (size_t)nsplices, sizeof *splices, hs_splice_cmp);
    for (i = 0; i < nsplices; i++) {
        if (splices[i].start > cursor)
            sh_text_append(&b, stock + cursor, splices[i].start - cursor);
        if (splices[i].len > 0)
            sh_text_append(&b, splices[i].text, splices[i].len);
        cursor = splices[i].end;
    }
    if (stock_len > cursor)
        sh_text_append(&b, stock + cursor, stock_len - cursor);
    if (b.oom || !b.p) { free(b.p); return 0; }
    *out = b.p;
    if (out_len) *out_len = b.n;
    return 1;
}

/* ---------------- Main composer ---------------- */

/* One subWeb a fragment adds, held until every fragment is read: its switch edges name the others. */
typedef struct hs_added_subweb {
    char          *name;
    char          *text;        /* the subWeb's body with its model indices mapped */
    size_t         len;
    int            index;       /* its place in the composed web's subWebs */
    int            is_assign;   /* the fragment wrote it assignment-style */
    hs_switch_info sw;
} hs_added_subweb;

/* Back an insertion point up over the indentation of the closing brace it names. */
static size_t hs_line_start(const char *text, size_t pos)
{
    while (pos > 0 && (text[pos - 1] == ' ' || text[pos - 1] == '\t')) pos--;
    return pos;
}

int sh_hands_subweb_compose(const char *stock_text, size_t stock_len,
                            const char *const *fragments, const size_t *frag_lens, int nfragments,
                            char **out, size_t *out_len, sh_hs_stats *stats)
{
    hs_stock_info st;
    sh_text_buf add_models = { 0 }, add_subwebs = { 0 }, add_states = { 0 }, add_scalars = { 0 };
    char models_num_buf[32], subwebs_num_buf[32];
    hs_splice *splices = NULL;
    int nsplices = 0;
    hs_added_subweb *added = NULL;
    int nadded = 0, cadded = 0;
    sh_text_buf *stock_edges = NULL;    /* the switch edges each stock subWeb's bringdown gains */
    sh_hs_stats local_stats;
    int sr, fi, k, rc = 0;

    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    memset(&local_stats, 0, sizeof local_stats);
    if (stats) *stats = local_stats;
    if (!stock_text || !stock_len || !out || !fragments || nfragments <= 0) return 0;

    sr = hs_scan_stock(stock_text, stock_len, &st);
    if (sr < 0) { hs_stock_info_free(&st); return -1; }
    if (sr == 0) { hs_stock_info_free(&st); return 0; }

    local_stats.models_before = st.nmodels;
    local_stats.subwebs_before = st.nsubwebs;

    for (fi = 0; fi < nfragments; fi++) {
        hs_parsed_frag frag;
        int *map = NULL;
        int i;
        if (!fragments[fi] || !frag_lens || frag_lens[fi] == 0) continue;
        if (!hs_parse_fragment(fragments[fi], frag_lens[fi], &frag)) { rc = -1; goto done; }

        /* Map local model indices: 0 -> 0 (hands), 1 + i -> existing or newly appended global index. */
        map = (int *)calloc((size_t)(frag.nmodels + 1), sizeof(int));
        if (!map) { hs_parsed_frag_free(&frag); rc = -1; goto done; }
        map[0] = 0;
        for (i = 0; i < frag.nmodels; i++) {
            int existing = hs_strlist_find_path(st.models, st.nmodels, frag.models[i].model);
            if (existing >= 0) {
                map[1 + i] = existing;
                local_stats.models_reused++;
            } else {
                int idx = st.nmodels;
                if (!hs_strlist_push(&st.models, &st.nmodels, &st.cmodels,
                                     frag.models[i].model, strlen(frag.models[i].model))) {
                    free(map);
                    hs_parsed_frag_free(&frag);
                    rc = -1;
                    goto done;
                }
                map[1 + i] = idx;
                local_stats.models_added++;
                if (st.is_assign) {
                    char head[64];
                    snprintf(head, sizeof head, "\t\t\titem[%d] = {\n\t\t\t\tmodel = ", idx);
                    sh_text_append_str(&add_models, head);
                    hs_put_jstr(&add_models, frag.models[i].model);
                    sh_text_append_str(&add_models, ";\n\t\t\t}\n");
                } else {
                    char tail[64];
                    sh_text_append_str(&add_models, "\t\t\t");
                    hs_put_jstr(&add_models, frag.models[i].model);
                    sh_text_append(&add_models, " ", 1);
                    hs_put_jstr(&add_models, frag.models[i].alias);
                    snprintf(tail, sizeof tail, "\t// modelIndex %d\n", idx);
                    sh_text_append_str(&add_models, tail);
                }
            }
        }

        /* Take each new subWeb with its model indices mapped; it is written once every fragment is read. */
        for (i = 0; i < frag.nsubwebs; i++) {
            const hs_subweb_entry *sw = &frag.subwebs[i];
            hs_added_subweb *a;
            if (hs_strlist_find_ci(st.subwebs, st.nsubwebs, sw->name) >= 0) {
                local_stats.subwebs_skipped++;
                continue;
            }
            if (nadded == cadded) {
                int c = cadded ? cadded * 2 : 8;
                hs_added_subweb *g = (hs_added_subweb *)realloc(added, (size_t)c * sizeof *g);
                if (g) { added = g; cadded = c; }
            }
            if (nadded == cadded ||
                !hs_strlist_push(&st.subwebs, &st.nsubwebs, &st.csubwebs, sw->name, strlen(sw->name))) {
                free(map);
                hs_parsed_frag_free(&frag);
                rc = -1;
                goto done;
            }
            a = &added[nadded];
            memset(a, 0, sizeof *a);
            a->name = sh_text(sw->name);
            a->text = hs_rewrite_model_indices(fragments[fi], sw->body_start, sw->body_end,
                                               map, frag.nmodels, &a->len);
            a->index = st.nsubwebs - 1;
            a->is_assign = sw->is_assign;
            nadded++;
            if (!a->name || !a->text ||
                (!st.is_assign && !sw->is_assign && !hs_scan_switch(a->text, 0, a->len, &a->sw))) {
                free(map);
                hs_parsed_frag_free(&frag);
                rc = -1;
                goto done;
            }
            local_stats.subwebs_added++;
        }

        /* Optional bare states / scalars merge (only for bare animWeb targets). */
        if (!st.is_assign && st.has_states) {
            for (i = 0; i < frag.nstates; i++) {
                if (hs_strlist_find_ci(st.states, st.nstates, frag.states[i].key) >= 0) continue;
                if (!hs_strlist_push(&st.states, &st.nstates, &st.cstates,
                                     frag.states[i].key, strlen(frag.states[i].key))) {
                    free(map);
                    hs_parsed_frag_free(&frag);
                    rc = -1;
                    goto done;
                }
                sh_text_append_str(&add_states, "\t\t");
                sh_text_append(&add_states, fragments[fi] + frag.states[i].raw_start,
                               frag.states[i].raw_end - frag.states[i].raw_start);
                sh_text_append(&add_states, "\n", 1);
            }
        }
        if (!st.is_assign && st.has_scalars) {
            for (i = 0; i < frag.nscalars; i++) {
                if (hs_strlist_find_ci(st.scalars, st.nscalars, frag.scalars[i].key) >= 0) continue;
                if (!hs_strlist_push(&st.scalars, &st.nscalars, &st.cscalars,
                                     frag.scalars[i].key, strlen(frag.scalars[i].key))) {
                    free(map);
                    hs_parsed_frag_free(&frag);
                    rc = -1;
                    goto done;
                }
                sh_text_append_str(&add_scalars, "\t\t");
                sh_text_append(&add_scalars, fragments[fi] + frag.scalars[i].raw_start,
                               frag.scalars[i].raw_end - frag.scalars[i].raw_start);
                sh_text_append(&add_scalars, "\n", 1);
            }
        }

        free(map);
        hs_parsed_frag_free(&frag);
    }

    /* Count total edges (stock + added internal + projected weapon-switch edges) before
     * allocating switch-edge text so exceeding DOOM 2016's 32,767 int16 edgeIndex ceiling
     * fails cleanly without corrupting heap memory at parse time. */
    if (!st.is_assign) {
        int i, projected_switch = 0;
        for (i = 0; i < st.nswitches; i++)
            local_stats.edges_before += st.switches[i].edge_count;
        for (k = 0; k < nadded; k++)
            local_stats.internal_edges_added += added[k].sw.edge_count;
        if (nadded > 0) {
            for (i = 0; i < st.nswitches; i++) {
                if (!st.switches[i].has_bringdown) continue;
                for (k = 0; k < nadded; k++)
                    projected_switch += hs_put_switch_pair(NULL, &st.switches[i], added[k].name, &added[k].sw);
            }
            for (k = 0; k < nadded; k++) {
                if (!added[k].sw.has_bringdown) continue;
                for (i = 0; i < st.nswitches; i++)
                    projected_switch += hs_put_switch_pair(NULL, &added[k].sw, st.subwebs[i], &st.switches[i]);
                for (i = 0; i < nadded; i++)
                    if (i != k)
                        projected_switch += hs_put_switch_pair(NULL, &added[k].sw, added[i].name, &added[i].sw);
            }
        }
        local_stats.edges_total = local_stats.edges_before + local_stats.internal_edges_added + projected_switch;
        if (local_stats.edges_total > SH_HS_EDGE_WARN) local_stats.edge_warn = 1;
        if (local_stats.edges_total > SH_HS_EDGE_LIMIT) {
            local_stats.switch_edges_added = projected_switch;
            local_stats.edge_limit_hit = 1;
            if (stats) *stats = local_stats;
            rc = SH_HS_ERR_EDGE_LIMIT;
            goto done;
        }
    }

    /* Bare webs: every stock subWeb's bringdown gains its edges into each added subWeb. */
    if (!st.is_assign && nadded > 0 && st.nswitches > 0) {
        int i;
        stock_edges = (sh_text_buf *)calloc((size_t)st.nswitches, sizeof *stock_edges);
        if (!stock_edges) { rc = -1; goto done; }
        for (i = 0; i < st.nswitches; i++) {
            const hs_switch_info *from = &st.switches[i];
            if (!from->has_bringdown) continue;
            for (k = 0; k < nadded; k++)
                local_stats.switch_edges_added +=
                    hs_put_switch_pair(&stock_edges[i], from, added[k].name, &added[k].sw);
            if (!from->bd_has_edges) hs_wrap_edges_block(&stock_edges[i]);
            if (stock_edges[i].oom) { rc = -1; goto done; }
        }
    }

    /* Write the added subWebs, each bringdown with its edges into every other subWeb. */
    for (k = 0; k < nadded; k++) {
        const hs_added_subweb *a = &added[k];
        sh_text_buf edges = { 0 };
        size_t ins = a->len;
        if (!st.is_assign && a->sw.has_bringdown) {
            int i;
            for (i = 0; i < st.nswitches; i++)
                local_stats.switch_edges_added += hs_put_switch_pair(&edges, &a->sw, st.subwebs[i], &st.switches[i]);
            for (i = 0; i < nadded; i++)
                if (i != k)
                    local_stats.switch_edges_added += hs_put_switch_pair(&edges, &a->sw, added[i].name, &added[i].sw);
            if (!a->sw.bd_has_edges) hs_wrap_edges_block(&edges);
            if (edges.n) ins = hs_line_start(a->text, a->sw.bd_insert);
        }
        if (st.is_assign) {
            char head[64];
            snprintf(head, sizeof head, "\t\t\titem[%d] = {", a->index);
            sh_text_append_str(&add_subwebs, head);
            if (!a->is_assign) {
                sh_text_append_str(&add_subwebs, "\n\t\t\t\tname = ");
                hs_put_jstr(&add_subwebs, a->name);
                sh_text_append_str(&add_subwebs, ";\n");
            }
        } else {
            sh_text_append_str(&add_subwebs, "\t\tsubWeb ");
            hs_put_jstr(&add_subwebs, a->name);
            sh_text_append_str(&add_subwebs, " {");
        }
        sh_text_append(&add_subwebs, a->text, ins);
        if (edges.n) sh_text_append(&add_subwebs, edges.p, edges.n);
        sh_text_append(&add_subwebs, a->text + ins, a->len - ins);
        sh_text_append_str(&add_subwebs, "}\n");
        if (edges.oom) add_subwebs.oom = 1;
        free(edges.p);
    }

    if (add_models.oom || add_subwebs.oom || add_states.oom || add_scalars.oom) { rc = -1; goto done; }

    splices = (hs_splice *)calloc((size_t)(8 + st.nswitches), sizeof *splices);
    if (!splices) { rc = -1; goto done; }
    if (stock_edges) {
        int i;
        for (i = 0; i < st.nswitches; i++) {
            size_t ins;
            if (!stock_edges[i].n) continue;
            ins = hs_line_start(stock_text, st.switches[i].bd_insert);
            splices[nsplices++] = (hs_splice){ ins, ins, stock_edges[i].p, stock_edges[i].n };
        }
    }
    if (st.is_assign && local_stats.models_added > 0 && st.has_models_num) {
        snprintf(models_num_buf, sizeof models_num_buf, "%d", st.nmodels);
        splices[nsplices++] = (hs_splice){ st.models_num_start, st.models_num_end,
                                           models_num_buf, strlen(models_num_buf) };
    }
    if (add_models.n > 0) {
        size_t ins = hs_line_start(stock_text, st.models_close);
        splices[nsplices++] = (hs_splice){ ins, ins, add_models.p, add_models.n };
    }
    if (st.is_assign && local_stats.subwebs_added > 0 && st.has_subwebs_num) {
        snprintf(subwebs_num_buf, sizeof subwebs_num_buf, "%d", st.nsubwebs);
        splices[nsplices++] = (hs_splice){ st.subwebs_num_start, st.subwebs_num_end,
                                           subwebs_num_buf, strlen(subwebs_num_buf) };
    }
    if (add_subwebs.n > 0) {
        size_t ins = hs_line_start(stock_text, st.subwebs_close);
        splices[nsplices++] = (hs_splice){ ins, ins, add_subwebs.p, add_subwebs.n };
    }
    if (add_states.n > 0) {
        size_t ins = hs_line_start(stock_text, st.states_close);
        splices[nsplices++] = (hs_splice){ ins, ins, add_states.p, add_states.n };
    }
    if (add_scalars.n > 0) {
        size_t ins = hs_line_start(stock_text, st.scalars_close);
        splices[nsplices++] = (hs_splice){ ins, ins, add_scalars.p, add_scalars.n };
    }

    if (!hs_apply_splices(stock_text, stock_len, splices, nsplices, out, out_len)) {
        rc = -1;
        goto done;
    }
    if (stats) *stats = local_stats;
    rc = 1;

done:
    free(add_models.p);
    free(add_subwebs.p);
    free(add_states.p);
    free(add_scalars.p);
    free(splices);
    if (stock_edges) {
        for (k = 0; k < st.nswitches; k++) free(stock_edges[k].p);
        free(stock_edges);
    }
    for (k = 0; k < nadded; k++) {
        free(added[k].name);
        free(added[k].text);
        hs_switch_info_free(&added[k].sw);
    }
    free(added);
    hs_stock_info_free(&st);
    return rc;
}
