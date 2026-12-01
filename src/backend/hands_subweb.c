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
    hs_kv_entry     *parms;
    int              nparms, cparms;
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
    for (i = 0; i < f->nparms; i++) free(f->parms[i].key);
    free(f->parms);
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

/* Parse optional bare `parms { <name> <val> }` block. */
static int hs_parse_parms_block(hs_lex *lx, hs_parsed_frag *out)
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
            if (!hs_frag_push_kv(&out->parms, &out->nparms, &out->cparms,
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
        } else if (hs_is_word(&t, "parms")) {
            if (hs_peek(&lx).k == HS_LB) {
                (void)hs_next(&lx);
                if (!hs_parse_parms_block(&lx, out)) { hs_parsed_frag_free(out); return 0; }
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

/* ---------------- Stock target analysis ---------------- */

typedef struct hs_stock_info {
    int    is_assign;           /* 1: edit = { modelInfos = { num = ... } }, 0: bare animWeb */
    int    has_models;
    int    has_subwebs;
    int    has_states;
    int    has_parms;
    size_t models_close;        /* byte offset of closing '}' of stock modelInfos */
    size_t models_num_start;    /* byte offset of stock modelInfos num digits (assign mode) */
    size_t models_num_end;
    int    has_models_num;
    size_t subwebs_close;       /* byte offset of closing '}' of stock subWebs */
    size_t subwebs_num_start;   /* byte offset of stock subWebs num digits (assign mode) */
    size_t subwebs_num_end;
    int    has_subwebs_num;
    size_t states_close;
    size_t parms_close;
    char **models;
    int    nmodels, cmodels;
    char **subwebs;
    int    nsubwebs, csubwebs;
    char **states;
    int    nstates, cstates;
    char **parms;
    int    nparms, cparms;
} hs_stock_info;

static void hs_stock_info_free(hs_stock_info *s)
{
    int i;
    if (!s) return;
    for (i = 0; i < s->nmodels; i++) free(s->models[i]);
    free(s->models);
    for (i = 0; i < s->nsubwebs; i++) free(s->subwebs[i]);
    free(s->subwebs);
    for (i = 0; i < s->nstates; i++) free(s->states[i]);
    free(s->states);
    for (i = 0; i < s->nparms; i++) free(s->parms[i]);
    free(s->parms);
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
                        if (!hs_strlist_push(&st->subwebs, &st->nsubwebs, &st->csubwebs, nm.p, nm.n)) return -1;
                        if (!hs_skip_block(&lx, NULL)) return 0;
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
        } else if (!st->has_parms && !st->is_assign && hs_is_word(&t, "parms")) {
            if (hs_peek(&lx).k != HS_LB) continue;
            (void)hs_next(&lx);
            st->has_parms = 1;
            for (;;) {
                hs_tok k = hs_next(&lx);
                if (k.k == HS_EOF) return 0;
                if (k.k == HS_RB) { st->parms_close = k.start; break; }
                if (k.k == HS_LB) { if (!hs_skip_block(&lx, NULL)) return 0; continue; }
                if (k.k == HS_WORD) {
                    if (!hs_strlist_push(&st->parms, &st->nparms, &st->cparms, k.p, k.n)) return -1;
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

int sh_hands_subweb_compose(const char *stock_text, size_t stock_len,
                            const char *const *fragments, const size_t *frag_lens, int nfragments,
                            char **out, size_t *out_len, sh_hs_stats *stats)
{
    hs_stock_info st;
    sh_text_buf add_models = { 0 }, add_subwebs = { 0 }, add_states = { 0 }, add_parms = { 0 };
    char models_num_buf[32], subwebs_num_buf[32];
    hs_splice splices[8];
    int nsplices = 0;
    sh_hs_stats local_stats;
    int sr, fi, rc = 0;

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

        /* Append subwebs with modelIndex remapping. */
        for (i = 0; i < frag.nsubwebs; i++) {
            const hs_subweb_entry *sw = &frag.subwebs[i];
            char *rewritten;
            size_t rlen = 0;
            int idx;
            if (hs_strlist_find_ci(st.subwebs, st.nsubwebs, sw->name) >= 0) {
                local_stats.subwebs_skipped++;
                continue;
            }
            if (!hs_strlist_push(&st.subwebs, &st.nsubwebs, &st.csubwebs, sw->name, strlen(sw->name))) {
                free(map);
                hs_parsed_frag_free(&frag);
                rc = -1;
                goto done;
            }
            rewritten = hs_rewrite_model_indices(fragments[fi], sw->body_start, sw->body_end,
                                                 map, frag.nmodels, &rlen);
            if (!rewritten) {
                free(map);
                hs_parsed_frag_free(&frag);
                rc = -1;
                goto done;
            }
            idx = st.nsubwebs - 1;
            local_stats.subwebs_added++;
            if (st.is_assign) {
                char head[64];
                snprintf(head, sizeof head, "\t\t\titem[%d] = {", idx);
                sh_text_append_str(&add_subwebs, head);
                if (!sw->is_assign) {
                    sh_text_append_str(&add_subwebs, "\n\t\t\t\tname = ");
                    hs_put_jstr(&add_subwebs, sw->name);
                    sh_text_append_str(&add_subwebs, ";\n");
                }
                sh_text_append(&add_subwebs, rewritten, rlen);
                sh_text_append_str(&add_subwebs, "}\n");
            } else {
                sh_text_append_str(&add_subwebs, "\t\tsubWeb ");
                hs_put_jstr(&add_subwebs, sw->name);
                sh_text_append_str(&add_subwebs, " {");
                sh_text_append(&add_subwebs, rewritten, rlen);
                sh_text_append_str(&add_subwebs, "}\n");
            }
            free(rewritten);
        }

        /* Optional bare states / parms merge (only for bare animWeb targets). */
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
        if (!st.is_assign && st.has_parms) {
            for (i = 0; i < frag.nparms; i++) {
                if (hs_strlist_find_ci(st.parms, st.nparms, frag.parms[i].key) >= 0) continue;
                if (!hs_strlist_push(&st.parms, &st.nparms, &st.cparms,
                                     frag.parms[i].key, strlen(frag.parms[i].key))) {
                    free(map);
                    hs_parsed_frag_free(&frag);
                    rc = -1;
                    goto done;
                }
                sh_text_append_str(&add_parms, "\t\t");
                sh_text_append(&add_parms, fragments[fi] + frag.parms[i].raw_start,
                               frag.parms[i].raw_end - frag.parms[i].raw_start);
                sh_text_append(&add_parms, "\n", 1);
            }
        }

        free(map);
        hs_parsed_frag_free(&frag);
    }

    if (add_models.oom || add_subwebs.oom || add_states.oom || add_parms.oom) { rc = -1; goto done; }

    if (st.is_assign && local_stats.models_added > 0 && st.has_models_num) {
        snprintf(models_num_buf, sizeof models_num_buf, "%d", st.nmodels);
        splices[nsplices++] = (hs_splice){ st.models_num_start, st.models_num_end,
                                           models_num_buf, strlen(models_num_buf) };
    }
    if (add_models.n > 0) {
        /* Insert right before the indentation preceding stock modelInfos closing '}'. */
        size_t ins = st.models_close;
        while (ins > 0 && (stock_text[ins - 1] == ' ' || stock_text[ins - 1] == '\t')) ins--;
        splices[nsplices++] = (hs_splice){ ins, ins, add_models.p, add_models.n };
    }
    if (st.is_assign && local_stats.subwebs_added > 0 && st.has_subwebs_num) {
        snprintf(subwebs_num_buf, sizeof subwebs_num_buf, "%d", st.nsubwebs);
        splices[nsplices++] = (hs_splice){ st.subwebs_num_start, st.subwebs_num_end,
                                           subwebs_num_buf, strlen(subwebs_num_buf) };
    }
    if (add_subwebs.n > 0) {
        size_t ins = st.subwebs_close;
        while (ins > 0 && (stock_text[ins - 1] == ' ' || stock_text[ins - 1] == '\t')) ins--;
        splices[nsplices++] = (hs_splice){ ins, ins, add_subwebs.p, add_subwebs.n };
    }
    if (add_states.n > 0) {
        size_t ins = st.states_close;
        while (ins > 0 && (stock_text[ins - 1] == ' ' || stock_text[ins - 1] == '\t')) ins--;
        splices[nsplices++] = (hs_splice){ ins, ins, add_states.p, add_states.n };
    }
    if (add_parms.n > 0) {
        size_t ins = st.parms_close;
        while (ins > 0 && (stock_text[ins - 1] == ' ' || stock_text[ins - 1] == '\t')) ins--;
        splices[nsplices++] = (hs_splice){ ins, ins, add_parms.p, add_parms.n };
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
    free(add_parms.p);
    hs_stock_info_free(&st);
    return rc;
}
