/* decl_tree.c -- see decl_tree.h. Pure C; no engine or filesystem dependency. */
#include "../common/text.h"
#include "decl_tree.h"
#include "script/script_sdk.h"

#include <ctype.h>
#include <stdarg.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DT_DEPTH 48
#define DT_PATH  64

typedef struct dt_chunk { struct dt_chunk *next; size_t used, cap; char data[1]; } dt_chunk;

struct sh_dt {
    dt_chunk *arena;
    sh_dt_node *root;
    const char *eol;
    int failed;
};

static void *dt_alloc(sh_dt *t, size_t n)
{
    dt_chunk *c = t->arena;
    n = (n + 7u) & ~(size_t)7u;
    if (!c || c->cap - c->used < n) {
        size_t cap = n > 65536 ? n : 65536;
        c = (dt_chunk *)malloc(sizeof *c + cap);
        if (!c) { t->failed = 1; return NULL; }
        c->next = t->arena;
        c->used = 0;
        c->cap = cap;
        t->arena = c;
    }
    c->used += n;
    return c->data + c->used - n;
}

static char *dt_copy(sh_dt *t, const char *s, size_t n)
{
    char *d = (char *)dt_alloc(t, n + 1);
    if (!d) return NULL;
    if (n) memcpy(d, s, n);
    d[n] = 0;
    return d;
}

void sh_dt_free(sh_dt *t)
{
    dt_chunk *c, *n;
    if (!t) return;
    for (c = t->arena; c; c = n) { n = c->next; free(c); }
    free(t);
}

sh_dt_node *sh_dt_root(sh_dt *t) { return t ? t->root : NULL; }

static sh_dt_node *dt_node(sh_dt *t)
{
    sh_dt_node *n = (sh_dt_node *)dt_alloc(t, sizeof *n);
    if (n) { memset(n, 0, sizeof *n); n->src = -1; }
    return n;
}

static int dt_add_kid(sh_dt *t, sh_dt_node *parent, sh_dt_node *kid)
{
    if (parent->nkids == parent->ckids) {
        int cap = parent->ckids ? parent->ckids * 2 : 8;
        sh_dt_node **k = (sh_dt_node **)dt_alloc(t, sizeof(sh_dt_node *) * (size_t)cap);
        if (!k) return 0;
        if (parent->nkids) memcpy(k, parent->kids, sizeof(sh_dt_node *) * (size_t)parent->nkids);
        parent->kids = k;
        parent->ckids = cap;
    }
    parent->kids[parent->nkids++] = kid;
    return 1;
}

sh_dt_node *sh_dt_member(sh_dt *t, const char *key, int block)
{
    sh_dt_node *n = dt_node(t);
    if (!n) return NULL;
    n->key_n = strlen(key);
    n->key = dt_copy(t, key, n->key_n);
    n->block = block;
    n->eq = 1;
    n->semi = !block;
    return n->key ? n : NULL;
}

int sh_dt_append(sh_dt *t, sh_dt_node *parent, sh_dt_node *child)
{
    return parent && child && parent->block && dt_add_kid(t, parent, child);
}

int sh_dt_copy_child(sh_dt *t, sh_dt_node *parent, const sh_dt_node *child)
{
    int i;
    sh_dt_node *n = dt_node(t);
    if (!n) return 0;
    *n = *child;
    n->kids = NULL;
    n->nkids = n->ckids = 0;
    n->key = dt_copy(t, child->key, child->key_n);
    if (child->name) n->name = dt_copy(t, child->name, child->name_n);
    if (child->val) n->val = dt_copy(t, child->val, child->val_n);
    if (t->failed) return 0;
    for (i = 0; i < child->nkids; ++i)
        if (!sh_dt_copy_child(t, n, child->kids[i])) return 0;
    return dt_add_kid(t, parent, n);
}

void sh_dt_remove_child(sh_dt_node *parent, int i)
{
    if (i < 0 || i >= parent->nkids) return;
    memmove(parent->kids + i, parent->kids + i + 1, sizeof(sh_dt_node *) * (size_t)(parent->nkids - i - 1));
    parent->nkids--;
}

static char *dt_done(sh_text_buf *b, size_t *len)
{
    if (b->oom) { free(b->p); b->p = NULL; return NULL; }
    if (!b->p) { b->p = (char *)malloc(1); if (!b->p) return NULL; b->p[0] = 0; }
    if (len) *len = b->n;
    return b->p;
}

static int dt_lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

static int dt_ieq(const char *a, size_t an, const char *b, size_t bn)
{
    size_t i;
    if (an != bn) return 0;
    for (i = 0; i < an; ++i) if (dt_lower((unsigned char)a[i]) != dt_lower((unsigned char)b[i])) return 0;
    return 1;
}

static int dt_key_is(const sh_dt_node *n, const char *w) { return dt_ieq(n->key, n->key_n, w, strlen(w)); }

static void dt_cause(char *cause, size_t cap, const char *fmt, ...)
{
    va_list ap;
    if (!cause || !cap) return;
    va_start(ap, fmt);
    _vsnprintf_s(cause, cap, _TRUNCATE, fmt, ap);
    va_end(ap);
}

enum { DT_END, DT_WORD, DT_STR, DT_LB, DT_RB, DT_EQ, DT_SEMI, DT_GROUP, DT_BAD };
typedef struct dt_tok { int kind; const char *p; size_t n; } dt_tok;
typedef struct dt_lex { const char *t; size_t len, pos; } dt_lex;

static dt_tok dt_next(dt_lex *l)
{
    dt_tok k = { DT_END, NULL, 0 };
    const char *t = l->t;
    size_t i = l->pos, len = l->len;
    for (;;) {
        while (i < len && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n' || t[i] == '\f')) i++;
        if (i + 1 < len && t[i] == '/' && t[i + 1] == '/') { while (i < len && t[i] != '\n') i++; continue; }
        if (i + 1 < len && t[i] == '/' && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(t[i] == '*' && t[i + 1] == '/')) i++;
            i = i + 2 <= len ? i + 2 : len;
            continue;
        }
        break;
    }
    k.p = t + i;
    if (i >= len) { l->pos = len; return k; }
    switch (t[i]) {
    case '"':
        for (++i; i < len && t[i] != '"' && t[i] != '\n'; ++i) {}
        if (i >= len || t[i] != '"') { k.kind = DT_BAD; break; }
        ++i;
        k.kind = DT_STR;
        break;
    case '{': k.kind = DT_LB; ++i; break;
    case '}': k.kind = DT_RB; ++i; break;
    case '=': k.kind = DT_EQ; ++i; break;
    case ';': k.kind = DT_SEMI; ++i; break;
    case '(': {
        int depth = 0;
        for (; i < len; ++i) {
            if (t[i] == '(') depth++;
            else if (t[i] == ')' && --depth == 0) { ++i; break; }
            else if (t[i] == '{' || t[i] == '}' || t[i] == ';') { depth = -1; break; }
        }
        k.kind = depth == 0 ? DT_GROUP : DT_BAD;
        break;
    }
    default: {
        size_t s = i;
        while (i < len && !strchr(" \t\r\n\f{}=;\"()", t[i])) i++;
        k.kind = i > s ? DT_WORD : DT_BAD;
        if (i == s) i++;
        break;
    }
    }
    k.n = (size_t)(t + i - k.p);
    l->pos = i;
    return k;
}

static dt_tok dt_peek(dt_lex *l)
{
    size_t at = l->pos;
    dt_tok k = dt_next(l);
    l->pos = at;
    return k;
}

static int dt_line_of(const dt_lex *l, const char *p)
{
    int line = 1;
    const char *q;
    for (q = l->t; q < p && q < l->t + l->len; ++q) if (*q == '\n') line++;
    return line;
}

/* item[<digits>]: its index, or -1. */
static long dt_item_index(const sh_dt_node *n)
{
    size_t i;
    long v = 0;
    if (n->name || n->key_n < 7 || _strnicmp(n->key, "item[", 5) || n->key[n->key_n - 1] != ']') return -1;
    for (i = 5; i + 1 < n->key_n; ++i) {
        if (n->key[i] < '0' || n->key[i] > '9' || v > 100000000L) return -1;
        v = v * 10 + (n->key[i] - '0');
    }
    return v;
}

static int dt_int(const char *s, size_t n, long *out)
{
    size_t i = 0;
    long v = 0;
    int neg = 0;
    if (n && s[0] == '-') { neg = 1; i = 1; }
    if (i >= n) return 0;
    for (; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9' || v > 100000000L) return 0;
        v = v * 10 + (s[i] - '0');
    }
    *out = neg ? -v : v;
    return 1;
}

/* A dense ordered list: one `num = N` scalar and item[0] .. item[k-1] in order. */
static void dt_mark_list(sh_dt_node *n)
{
    int i, nums = 0;
    long items = 0, num = 0;
    n->list = 0;
    n->num_delta = 0;
    if (!n->block || n->name) return;
    for (i = 0; i < n->nkids; ++i) {
        const sh_dt_node *k = n->kids[i];
        if (dt_key_is(k, "num") && !k->block && k->eq) {
            if (!dt_int(k->val, k->val_n, &num)) return;
            nums++;
            continue;
        }
        if (dt_item_index(k) != items) return;
        items++;
    }
    if (nums != 1) return;
    n->list = 1;
    n->num_delta = num - items;
}

/* 1 when a line break lies between the end of one token and the start of the next. */
static int dt_newline_between(const char *from, const char *to)
{
    for (; from < to; ++from) if (*from == '\n') return 1;
    return 0;
}

static int dt_is_value(int kind) { return kind == DT_WORD || kind == DT_STR || kind == DT_GROUP; }

/* A value: one token, then every further word, string or group on the same
 * line (`color = 0 0 1 1;`, `tags far scramble`, `model box( ... )`). */
static void dt_value(dt_lex *l, sh_dt_node *n, dt_tok first)
{
    const char *end = first.p + first.n;
    for (;;) {
        size_t at = l->pos;
        dt_tok k = dt_next(l);
        if (!dt_is_value(k.kind) || dt_newline_between(end, k.p)) { l->pos = at; break; }
        end = k.p + k.n;
    }
    n->val = first.p;
    n->val_n = (size_t)(end - first.p);
}

/* Statements up to the closing brace (consumed). */
static int dt_parse_block(sh_dt *t, dt_lex *l, sh_dt_node *parent, int depth, char *cause, size_t cap)
{
    if (depth > DT_DEPTH) { dt_cause(cause, cap, "blocks nested deeper than %d", DT_DEPTH); return 0; }
    for (;;) {
        dt_tok key = dt_next(l), tk;
        sh_dt_node *n;
        if (key.kind == DT_RB) { dt_mark_list(parent); return 1; }
        if (key.kind == DT_END) { dt_cause(cause, cap, "line %d: a block is not closed", dt_line_of(l, key.p)); return 0; }
        n = dt_node(t);
        if (!n) { dt_cause(cause, cap, "out of memory"); return 0; }
        if (key.kind == DT_LB) {
            /* An anonymous block (a table's `{ { 0, 1 } }`). */
            n->key = key.p;
            n->key_n = 0;
            n->block = 1;
            if (!dt_parse_block(t, l, n, depth + 1, cause, cap)) return 0;
        } else {
            if (!dt_is_value(key.kind)) {
                dt_cause(cause, cap, "line %d: expected a key, found '%.*s'", dt_line_of(l, key.p),
                         (int)(key.n ? (key.n > 20 ? 20 : key.n) : 1), key.p);
                return 0;
            }
            n->key = key.p;
            n->key_n = key.n;
            tk = dt_peek(l);
            if (tk.kind != DT_EQ && tk.kind != DT_LB && dt_is_value(tk.kind) && !dt_newline_between(key.p + key.n, tk.p)) {
                /* `key name {`, `key name = value`, or `key value ...` (md6Def). */
                dt_tok after;
                dt_next(l);
                after = dt_peek(l);
                if (after.kind == DT_LB || after.kind == DT_EQ) {
                    n->name = tk.p;
                    n->name_n = tk.n;
                    tk = dt_peek(l);
                } else {
                    dt_value(l, n, tk);
                    tk.kind = DT_END;   /* done */
                }
            }
            if (!n->val && tk.kind == DT_EQ) {
                dt_next(l);
                n->eq = 1;
                tk = dt_peek(l);
                if (tk.kind != DT_LB) {
                    if (!dt_is_value(tk.kind)) {
                        dt_cause(cause, cap, "line %d: %.*s has no value", dt_line_of(l, key.p), (int)(key.n > 60 ? 60 : key.n), key.p);
                        return 0;
                    }
                    dt_next(l);
                    dt_value(l, n, tk);
                }
            }
            if (!n->val && tk.kind == DT_LB) {
                dt_next(l);
                n->block = 1;
                if (!dt_parse_block(t, l, n, depth + 1, cause, cap)) return 0;
            } else if (!n->val && !n->block) {
                if (n->name) { dt_cause(cause, cap, "line %d: %.*s has no value", dt_line_of(l, key.p), (int)(key.n > 60 ? 60 : key.n), key.p); return 0; }
                n->val = "";                   /* a bare member: `{ "MD6_WEIGHTGROUP_ALL" }`, a joint name on its line */
                n->val_n = 0;
            }
        }
        if (dt_peek(l).kind == DT_SEMI) { dt_next(l); n->semi = 1; }
        if (!dt_add_kid(t, parent, n)) { dt_cause(cause, cap, "out of memory"); return 0; }
    }
}

/* Parse `text` (already in t's arena) as one block into a new root. */
static sh_dt_node *dt_parse_into(sh_dt *t, const char *text, size_t len, char *cause, size_t cap)
{
    dt_lex l;
    dt_tok k;
    sh_dt_node *root;
    l.t = text;
    l.len = len;
    l.pos = 0;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) l.pos = 3;
    root = dt_node(t);
    if (!root) { dt_cause(cause, cap, "out of memory"); return NULL; }
    root->block = 1;
    k = dt_next(&l);
    if (k.kind != DT_LB) { dt_cause(cause, cap, "line %d: the text is not one { ... } decl body", dt_line_of(&l, k.p)); return NULL; }
    if (!dt_parse_block(t, &l, root, 0, cause, cap)) return NULL;
    k = dt_next(&l);
    if (k.kind == DT_SEMI) k = dt_next(&l);
    if (k.kind != DT_END) { dt_cause(cause, cap, "line %d: text after the decl's closing brace", dt_line_of(&l, k.p)); return NULL; }
    return root;
}

sh_dt *sh_dt_parse(const char *text, size_t len, char *cause, size_t cap)
{
    sh_dt *t;
    char *own;
    if (cause && cap) cause[0] = 0;
    if (!text) { dt_cause(cause, cap, "no text"); return NULL; }
    if (memchr(text, 0, len)) { dt_cause(cause, cap, "a NUL byte in the text"); return NULL; }
    t = (sh_dt *)calloc(1, sizeof *t);
    if (!t) { dt_cause(cause, cap, "out of memory"); return NULL; }
    t->eol = "\n";
    {
        size_t i;
        for (i = 0; i + 1 < len; ++i) if (text[i] == '\n') { if (i && text[i - 1] == '\r') t->eol = "\r\n"; break; }
    }
    own = dt_copy(t, text, len);
    t->root = own ? dt_parse_into(t, own, len, cause, cap) : NULL;
    if (!t->root) { if (!own) dt_cause(cause, cap, "out of memory"); sh_dt_free(t); return NULL; }
    return t;
}

static void dt_indent(sh_text_buf *b, int depth) { int i; for (i = 0; i < depth; ++i) sh_text_append(b, "\t", 1); }

static void dt_write_members(sh_text_buf *b, const sh_dt_node *n, int depth, int canon, const char *eol);

/* One statement; `item` >= 0 writes the key as item[item]. */
static void dt_write_stmt(sh_text_buf *b, const sh_dt_node *k, int depth, int canon, const char *eol, long item)
{
    char tmp[48];
    if (item >= 0) {
        _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "item[%ld]", item);
        sh_text_append_str(b, tmp);
    } else sh_text_append(b, k->key, k->key_n);
    if (k->name) { sh_text_append(b, " ", 1); sh_text_append(b, k->name, k->name_n); }
    if (k->block) {
        sh_text_append_str(b, k->eq ? " = {" : " {");
        sh_text_append_str(b, eol);
        dt_write_members(b, k, depth + 1, canon, eol);
        dt_indent(b, depth);
        sh_text_append(b, "}", 1);
        if (k->semi && !canon) sh_text_append(b, ";", 1);
    } else if (k->eq) {
        sh_text_append(b, " = ", 3);
        sh_text_append(b, k->val, k->val_n);
        if (k->semi || canon) sh_text_append(b, ";", 1);
    } else if (k->val_n) {
        sh_text_append(b, " ", 1);
        sh_text_append(b, k->val, k->val_n);
        if (k->semi && !canon) sh_text_append(b, ";", 1);
    } else if (k->semi && !canon) sh_text_append(b, ";", 1);
}

static void dt_write_members(sh_text_buf *b, const sh_dt_node *n, int depth, int canon, const char *eol)
{
    int i;
    long item = 0;
    if (n->list) {
        const sh_dt_node *num = NULL;
        long count = 0;
        char tmp[48];
        for (i = 0; i < n->nkids; ++i) { if (dt_key_is(n->kids[i], "num") && !n->kids[i]->block) num = n->kids[i]; else count++; }
        dt_indent(b, depth);
        _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "%.*s = %ld%s", num ? (int)num->key_n : 3, num ? num->key : "num",
                    count + n->num_delta, (canon || !num || num->semi) ? ";" : "");
        sh_text_append_str(b, tmp);
        sh_text_append_str(b, eol);
    }
    for (i = 0; i < n->nkids; ++i) {
        const sh_dt_node *k = n->kids[i];
        if (n->list && dt_key_is(k, "num") && !k->block) continue;
        dt_indent(b, depth);
        dt_write_stmt(b, k, depth, canon, eol, n->list ? item++ : -1);
        sh_text_append_str(b, eol);
    }
}

char *sh_dt_text(const sh_dt *t, size_t *len)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    if (!t || !t->root) return NULL;
    sh_text_append(&b, "{", 1);
    sh_text_append_str(&b, t->eol);
    dt_write_members(&b, t->root, 1, 0, t->eol);
    sh_text_append(&b, "}", 1);
    sh_text_append_str(&b, t->eol);
    return dt_done(&b, len);
}

/* A statement's text at depth 0, without the final line end (malloc'd). */
static char *dt_stmt_text(const sh_dt_node *k, int canon, const char *eol)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    dt_write_stmt(&b, k, 0, canon, eol, -1);
    return dt_done(&b, NULL);
}

/* A value's text: a scalar's token, or a block's braces and members. */
static char *dt_value_text(const sh_dt_node *k, const char *eol)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    if (!k->block) sh_text_append(&b, k->val, k->val_n);
    else {
        sh_text_append(&b, "{", 1);
        sh_text_append_str(&b, eol);
        dt_write_members(&b, k, 1, 0, eol);
        sh_text_append(&b, "}", 1);
    }
    return dt_done(&b, NULL);
}

/* A value with its runs of blanks and line breaks outside strings as one
 * space: two spellings of `0 0 1 1` compare equal. */
static void dt_put_flat(sh_text_buf *b, const char *v, size_t n)
{
    size_t i;
    int in_str = 0, gap = 0;
    for (i = 0; i < n; ++i) {
        char c = v[i];
        if (c == '"') in_str = !in_str;
        if (!in_str && (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f')) { gap = 1; continue; }
        if (gap) { sh_text_append(b, " ", 1); gap = 0; }
        sh_text_append(b, &c, 1);
    }
}

static int dt_val_eq(const char *a, size_t an, const char *b, size_t bn)
{
    sh_text_buf x = { NULL, 0, 0, 0 }, y = { NULL, 0, 0, 0 };
    int eq;
    if (an == bn && !memcmp(a, b, an)) return 1;
    dt_put_flat(&x, a, an);
    dt_put_flat(&y, b, bn);
    eq = !x.oom && !y.oom && x.n == y.n && (!x.n || !memcmp(x.p, y.p, x.n));
    free(x.p);
    free(y.p);
    return eq;
}

static int dt_str_cmp(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

/* Order-free text: fields and entries sorted, list items in order, keys
 * lower case, ';' and the list's renumbering normalised. `with_key` 0
 * writes the value only (a list item). */
static void dt_sorted(sh_text_buf *b, const sh_dt_node *n, int with_key)
{
    size_t i;
    if (with_key) {
        for (i = 0; i < n->key_n; ++i) { char c = (char)dt_lower((unsigned char)n->key[i]); sh_text_append(b, &c, 1); }
        if (n->name) { sh_text_append(b, " ", 1); sh_text_append(b, n->name, n->name_n); }
        sh_text_append(b, n->eq ? "=" : " ", 1);
    }
    if (!n->block) { dt_put_flat(b, n->val, n->val_n); return; }
    sh_text_append(b, "{", 1);
    if (n->list) {
        char tmp[48];
        long count = 0;
        int k;
        for (k = 0; k < n->nkids; ++k) if (!(dt_key_is(n->kids[k], "num") && !n->kids[k]->block)) count++;
        _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "#%ld", count + n->num_delta);
        sh_text_append_str(b, tmp);
        for (k = 0; k < n->nkids; ++k) {
            if (dt_key_is(n->kids[k], "num") && !n->kids[k]->block) continue;
            sh_text_append(b, "\x1e", 1);
            dt_sorted(b, n->kids[k], 0);
        }
    } else if (n->nkids) {
        char **parts = (char **)malloc(sizeof(char *) * (size_t)n->nkids);
        int k, np = 0;
        if (!parts) { b->oom = 1; return; }
        for (k = 0; k < n->nkids; ++k) {
            sh_text_buf one = { NULL, 0, 0, 0 };
            dt_sorted(&one, n->kids[k], 1);
            if (one.oom) { free(one.p); b->oom = 1; continue; }
            parts[np++] = dt_done(&one, NULL);
        }
        qsort(parts, (size_t)np, sizeof *parts, dt_str_cmp);
        for (k = 0; k < np; ++k) { sh_text_append(b, "\x1f", 1); sh_text_append_str(b, parts[k] ? parts[k] : ""); free(parts[k]); }
        free(parts);
    }
    sh_text_append(b, "}", 1);
}

static char *dt_sorted_text(const sh_dt_node *n, int with_key)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    dt_sorted(&b, n, with_key);
    return dt_done(&b, NULL);
}

static int dt_same(const sh_dt_node *a, const sh_dt_node *b, int with_key)
{
    char *x, *y;
    int eq;
    if (a->block != b->block) return 0;
    if (!a->block) {
        if (with_key && (!dt_ieq(a->key, a->key_n, b->key, b->key_n) || a->eq != b->eq)) return 0;
        return dt_val_eq(a->val, a->val_n, b->val, b->val_n);
    }
    x = dt_sorted_text(a, with_key);
    y = dt_sorted_text(b, with_key);
    eq = x && y && !strcmp(x, y);
    free(x);
    free(y);
    return eq;
}

/* The canonical head of a member: its key, plus ` <name>` for a named block. */
static char *dt_head(const sh_dt_node *n)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    sh_text_append(&b, n->key, n->key_n);
    if (n->name) { sh_text_append(&b, " ", 1); sh_text_append(&b, n->name, n->name_n); }
    return dt_done(&b, NULL);
}

static int dt_head_is(const sh_dt_node *n, const char *seg)
{
    size_t sl = strlen(seg), w = n->key_n;
    if (!n->name) return dt_ieq(n->key, n->key_n, seg, sl);
    if (sl != w + 1 + n->name_n || seg[w] != ' ') return 0;
    return dt_ieq(n->key, w, seg, w) && dt_ieq(n->name, n->name_n, seg + w + 1, n->name_n);
}

/* The value of a block's name field: a `name` member, or one under
 * `object`, or under `object/object` (aifsmmanager graphs and states). */
static int dt_name_field(const sh_dt_node *n, const char **p, size_t *len)
{
    int depth, i;
    const sh_dt_node *at = n;
    for (depth = 0; at && at->block && depth < 3; ++depth) {
        const sh_dt_node *obj = NULL;
        int objs = 0;
        for (i = 0; i < at->nkids; ++i) {
            const sh_dt_node *k = at->kids[i];
            if (!k->block && dt_key_is(k, "name") && k->val_n) {
                *p = k->val;
                *len = k->val_n;
                if (*len >= 2 && (*p)[0] == '"') { (*p)++; *len -= 2; }
                return 1;
            }
            if (k->block && !k->name && dt_key_is(k, "object")) { obj = k; objs++; }
        }
        at = objs == 1 ? obj : NULL;
    }
    return 0;
}

static int dt_word_eq(const sh_dt_node *a, const sh_dt_node *b) { return dt_ieq(a->key, a->key_n, b->key, b->key_n); }

static void dt_jstr(sh_text_buf *b, const char *s, size_t n)
{
    size_t i;
    sh_text_append(b, "\"", 1);
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        char esc[8];
        if (c == '"') sh_text_append(b, "\\\"", 2);
        else if (c == '\\') sh_text_append(b, "\\\\", 2);
        else if (c == '\n') sh_text_append(b, "\\n", 2);
        else if (c == '\r') sh_text_append(b, "\\r", 2);
        else if (c == '\t') sh_text_append(b, "\\t", 2);
        else if (c < 0x20) { _snprintf_s(esc, sizeof esc, _TRUNCATE, "\\u%04x", c); sh_text_append_str(b, esc); }
        else sh_text_append(b, (const char *)&s[i], 1);
    }
    sh_text_append(b, "\"", 1);
}

static void dt_jcstr(sh_text_buf *b, const char *s) { dt_jstr(b, s, strlen(s)); }

enum { DJ_NULL, DJ_STR, DJ_NUM, DJ_ARR, DJ_OBJ, DJ_LIT };
typedef struct dj {
    int t;
    char *s; size_t n;                 /* string (decoded) or number text */
    struct dj **items; char **keys;
    int count, cap;
} dj;

typedef struct dj_ps { const char *p, *e; int depth; } dj_ps;

static void dj_free(dj *v)
{
    int i;
    if (!v) return;
    for (i = 0; i < v->count; ++i) { dj_free(v->items[i]); if (v->keys) free(v->keys[i]); }
    free(v->items);
    free(v->keys);
    free(v->s);
    free(v);
}

static void dj_ws(dj_ps *ps) { while (ps->p < ps->e && strchr(" \t\r\n", *ps->p)) ps->p++; }

static int dj_hex(const char *p, unsigned *out)
{
    int i;
    unsigned v = 0;
    for (i = 0; i < 4; ++i) {
        char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return 0;
    }
    *out = v;
    return 1;
}

static char *dj_string(dj_ps *ps, size_t *len)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    if (ps->p >= ps->e || *ps->p != '"') return NULL;
    ps->p++;
    while (ps->p < ps->e && *ps->p != '"') {
        char c = *ps->p++;
        if (c != '\\') { sh_text_append(&b, &c, 1); continue; }
        if (ps->p >= ps->e) { free(b.p); return NULL; }
        c = *ps->p++;
        switch (c) {
        case 'n': sh_text_append(&b, "\n", 1); break;
        case 'r': sh_text_append(&b, "\r", 1); break;
        case 't': sh_text_append(&b, "\t", 1); break;
        case 'b': sh_text_append(&b, "\b", 1); break;
        case 'f': sh_text_append(&b, "\f", 1); break;
        case 'u': {
            unsigned u;
            char out[4];
            if (ps->e - ps->p < 4 || !dj_hex(ps->p, &u)) { free(b.p); return NULL; }
            ps->p += 4;
            if (u < 0x80) { out[0] = (char)u; sh_text_append(&b, out, 1); }
            else if (u < 0x800) { out[0] = (char)(0xC0 | (u >> 6)); out[1] = (char)(0x80 | (u & 0x3F)); sh_text_append(&b, out, 2); }
            else { out[0] = (char)(0xE0 | (u >> 12)); out[1] = (char)(0x80 | ((u >> 6) & 0x3F)); out[2] = (char)(0x80 | (u & 0x3F)); sh_text_append(&b, out, 3); }
            break;
        }
        default: sh_text_append(&b, &c, 1); break;
        }
    }
    if (ps->p >= ps->e) { free(b.p); return NULL; }
    ps->p++;
    return dt_done(&b, len);
}

static int dj_push(dj *v, dj *item, char *key)
{
    if (v->count == v->cap) {
        int cap = v->cap ? v->cap * 2 : 8;
        dj **g = (dj **)realloc(v->items, sizeof(dj *) * (size_t)cap);
        char **gk;
        if (!g) return 0;
        v->items = g;
        if (v->t == DJ_OBJ) {
            gk = (char **)realloc(v->keys, sizeof(char *) * (size_t)cap);
            if (!gk) return 0;
            v->keys = gk;
        }
        v->cap = cap;
    }
    if (v->t == DJ_OBJ) v->keys[v->count] = key;
    v->items[v->count++] = item;
    return 1;
}

static dj *dj_value(dj_ps *ps)
{
    dj *v;
    dj_ws(ps);
    if (ps->p >= ps->e || ++ps->depth > 32) return NULL;
    v = (dj *)calloc(1, sizeof *v);
    if (!v) return NULL;
    if (*ps->p == '"') {
        v->t = DJ_STR;
        v->s = dj_string(ps, &v->n);
        if (!v->s) { free(v); return NULL; }
    } else if (*ps->p == '{' || *ps->p == '[') {
        int obj = *ps->p == '{';
        v->t = obj ? DJ_OBJ : DJ_ARR;
        ps->p++;
        dj_ws(ps);
        if (ps->p < ps->e && *ps->p == (obj ? '}' : ']')) ps->p++;
        else for (;;) {
            char *key = NULL;
            dj *item;
            dj_ws(ps);
            if (obj) {
                key = dj_string(ps, NULL);
                dj_ws(ps);
                if (!key || ps->p >= ps->e || *ps->p != ':') { free(key); dj_free(v); return NULL; }
                ps->p++;
            }
            item = dj_value(ps);
            if (!item || !dj_push(v, item, key)) { free(key); dj_free(item); dj_free(v); return NULL; }
            dj_ws(ps);
            if (ps->p < ps->e && *ps->p == ',') { ps->p++; continue; }
            if (ps->p < ps->e && *ps->p == (obj ? '}' : ']')) { ps->p++; break; }
            dj_free(v);
            return NULL;
        }
    } else {
        const char *s = ps->p;
        while (ps->p < ps->e && !strchr(",]} \t\r\n", *ps->p)) ps->p++;
        if (ps->p == s) { free(v); return NULL; }
        v->t = (*s == '-' || (*s >= '0' && *s <= '9')) ? DJ_NUM : DJ_LIT;
        v->n = (size_t)(ps->p - s);
        v->s = (char *)malloc(v->n + 1);
        if (!v->s) { free(v); return NULL; }
        memcpy(v->s, s, v->n);
        v->s[v->n] = 0;
    }
    ps->depth--;
    return v;
}

static dj *dj_parse(const char *text, size_t len)
{
    dj_ps ps;
    dj *v;
    if (!text) return NULL;
    ps.p = text;
    ps.e = text + len;
    ps.depth = 0;
    v = dj_value(&ps);
    dj_ws(&ps);
    if (v && ps.p != ps.e) { dj_free(v); return NULL; }
    return v;
}

static const dj *dj_get(const dj *o, const char *key)
{
    int i;
    if (!o || o->t != DJ_OBJ) return NULL;
    for (i = 0; i < o->count; ++i) if (!strcmp(o->keys[i], key)) return o->items[i];
    return NULL;
}

static const char *dj_str(const dj *o, const char *key)
{
    const dj *v = dj_get(o, key);
    return v && v->t == DJ_STR ? v->s : NULL;
}

static int dj_int(const dj *o, const char *key)
{
    const dj *v = dj_get(o, key);
    return v && v->t == DJ_NUM ? atoi(v->s) : 0;
}

typedef struct dt_diff {
    sh_text_buf out;                        /* the ops array's members */
    int first;
    sh_dt_counts counts;
    const char *eol;
    const char *segs[DT_PATH];
    int nseg;
    int failed;
} dt_diff;

static void dt_op_begin(dt_diff *d, const char *op, const char *last_seg)
{
    int i;
    if (!d->first) sh_text_append(&d->out, ",", 1);
    d->first = 0;
    sh_text_append_str(&d->out, "{\"op\":");
    dt_jcstr(&d->out, op);
    sh_text_append_str(&d->out, ",\"path\":[");
    for (i = 0; i < d->nseg; ++i) { if (i) sh_text_append(&d->out, ",", 1); dt_jcstr(&d->out, d->segs[i]); }
    if (last_seg) { if (d->nseg) sh_text_append(&d->out, ",", 1); dt_jcstr(&d->out, last_seg); }
    sh_text_append(&d->out, "]", 1);
}

static void dt_op_member(dt_diff *d, const char *member, const char *text)
{
    sh_text_append(&d->out, ",", 1);
    dt_jcstr(&d->out, member);
    sh_text_append(&d->out, ":", 1);
    dt_jcstr(&d->out, text ? text : "");
    if (!text) d->failed = 1;
}

static void dt_op_end(dt_diff *d) { sh_text_append(&d->out, "}", 1); }

static void dt_op_stmt(dt_diff *d, const char *op, const sh_dt_node *n, const char *last_seg)
{
    char *t = dt_stmt_text(n, 0, "\n");
    dt_op_begin(d, op, last_seg);
    dt_op_member(d, "entry", t);
    dt_op_end(d);
    free(t);
}

static void dt_op_set(dt_diff *d, const sh_dt_node *n)
{
    char *seg = dt_head(n);
    if (!seg) { d->failed = 1; return; }
    dt_op_stmt(d, "set", n, seg);
    free(seg);
    d->counts.set++;
}

static void dt_op_remove(dt_diff *d, const sh_dt_node *n)
{
    char *seg = dt_head(n);
    if (!seg) { d->failed = 1; return; }
    dt_op_begin(d, "remove", seg);
    dt_op_end(d);
    free(seg);
    d->counts.remove++;
}

static void dt_op_keyed(dt_diff *d, const char *op, const sh_dt_node *n, const char *name, size_t name_n)
{
    char *word = sh_textn(n->key, n->key_n), *nm = sh_textn(name, name_n);
    char *t = op[0] == 'k' ? dt_stmt_text(n, 0, "\n") : NULL;
    if (!word || !nm || (op[0] == 'k' && !t)) { free(word); free(nm); free(t); d->failed = 1; return; }
    dt_op_begin(d, op, NULL);
    dt_op_member(d, "word", word);
    dt_op_member(d, "name", nm);
    if (op[0] == 'k') dt_op_member(d, "entry", t);
    dt_op_end(d);
    free(word);
    free(nm);
    free(t);
    if (op[0] == 'k') d->counts.keyed++; else d->counts.drop++;
}

static void dt_diff_block(dt_diff *d, const sh_dt_node *s, const sh_dt_node *c);

/* A whole list or field written over the game's (the copy's text). */
static void dt_diff_member(dt_diff *d, const sh_dt_node *s, const sh_dt_node *c)
{
    if (dt_same(s, c, 1)) return;
    if (s->block && c->block && s->list == c->list && s->eq == c->eq && !s->name && !c->name) {
        char *seg = dt_head(c);
        if (!seg || d->nseg >= DT_PATH) { free(seg); d->failed = 1; return; }
        d->segs[d->nseg++] = seg;
        if (s->list) {
            /* Ordered list: the copy is the game's items (some removed) then new ones. */
            int ns = 0, nc = 0, i, k, ok = s->num_delta == c->num_delta, nr = 0;
            const sh_dt_node **si = (const sh_dt_node **)malloc(sizeof(void *) * (size_t)(s->nkids + 1));
            const sh_dt_node **ci = (const sh_dt_node **)malloc(sizeof(void *) * (size_t)(c->nkids + 1));
            char **st = (char **)calloc((size_t)(s->nkids + 1), sizeof(char *));
            char **ct = (char **)calloc((size_t)(c->nkids + 1), sizeof(char *));
            unsigned char *kept = (unsigned char *)calloc((size_t)(s->nkids + 1), 1);
            int *match = (int *)malloc(sizeof(int) * (size_t)(c->nkids + 1));
            if (!si || !ci || !st || !ct || !kept || !match) { d->failed = 1; ok = 0; }
            for (i = 0; ok && i < s->nkids; ++i) if (!(dt_key_is(s->kids[i], "num") && !s->kids[i]->block)) { si[ns] = s->kids[i]; st[ns++] = dt_sorted_text(s->kids[i], 0); }
            for (i = 0; ok && i < c->nkids; ++i) if (!(dt_key_is(c->kids[i], "num") && !c->kids[i]->block)) { ci[nc] = c->kids[i]; ct[nc++] = dt_sorted_text(c->kids[i], 0); }
            /* Each copy item to the first unused game item of the same text. */
            for (k = 0; ok && k < nc; ++k) {
                match[k] = -1;
                for (i = 0; i < ns && match[k] < 0; ++i)
                    if (!kept[i] && st[i] && ct[k] && !strcmp(st[i], ct[k])) { kept[i] = 1; match[k] = i; }
            }
            /* In order: matched copy items first, in the game's order, then the new ones. */
            if (ok) {
                int last = -1, seen_new = 0;
                for (k = 0; k < nc && ok; ++k) {
                    if (match[k] < 0) { seen_new = 1; continue; }
                    if (seen_new || match[k] < last) ok = 0;
                    last = match[k];
                }
            }
            if (ok) {
                for (i = 0; i < ns; ++i) if (!kept[i]) {
                    char *v = dt_value_text(si[i], "\n");
                    dt_op_begin(d, "unlist", NULL);
                    dt_op_member(d, "entry", v);
                    dt_op_end(d);
                    free(v);
                    d->counts.drop++;
                    nr++;
                }
                for (k = 0; k < nc; ++k) if (match[k] < 0) {
                    char *v = dt_value_text(ci[k], "\n");
                    dt_op_begin(d, "list", NULL);
                    dt_op_member(d, "entry", v);
                    dt_op_end(d);
                    free(v);
                    d->counts.list++;
                }
            }
            for (i = 0; st && i < ns; ++i) free(st[i]);
            for (i = 0; ct && i < nc; ++i) free(ct[i]);
            free((void *)si); free((void *)ci); free(st); free(ct); free(kept); free(match);
            d->nseg--;
            free(seg);
            if (!ok && !d->failed) dt_op_set(d, c);
            return;
        }
        dt_diff_block(d, s, c);
        d->nseg--;
        free(seg);
        return;
    }
    dt_op_set(d, c);
}

/* Members of one key word, both sides. */
typedef struct dt_group { const sh_dt_node **s, **c; int ns, nc; } dt_group;

static void dt_diff_entries(dt_diff *d, const sh_dt_node *sb, dt_group *g)
{
    int i, k, named = 0, keyed = 1, unique = 1;
    unsigned char *used_s = (unsigned char *)calloc((size_t)g->ns + 1, 1);
    char **st = (char **)calloc((size_t)g->ns + 1, sizeof(char *));
    (void)sb;
    if (!used_s || !st) { free(used_s); free(st); d->failed = 1; return; }
    for (i = 0; i < g->ns; ++i) named |= g->s[i]->name != NULL;
    for (i = 0; i < g->nc; ++i) named |= g->c[i]->name != NULL;
    if (named) {
        /* Named blocks, unique by name on each side. */
        for (i = 0; i < g->ns && unique; ++i)
            for (k = i + 1; k < g->ns && unique; ++k)
                if (!g->s[i]->name || !g->s[k]->name || dt_ieq(g->s[i]->name, g->s[i]->name_n, g->s[k]->name, g->s[k]->name_n)) unique = 0;
        for (i = 0; i < g->nc && unique; ++i) {
            if (!g->c[i]->name) unique = 0;
            for (k = i + 1; k < g->nc && unique; ++k)
                if (!g->c[k]->name || dt_ieq(g->c[i]->name, g->c[i]->name_n, g->c[k]->name, g->c[k]->name_n)) unique = 0;
        }
        if (unique) {
            for (k = 0; k < g->nc; ++k) {
                const sh_dt_node *c = g->c[k], *s = NULL;
                for (i = 0; i < g->ns && !s; ++i)
                    if (dt_ieq(g->s[i]->name, g->s[i]->name_n, c->name, c->name_n)) { s = g->s[i]; used_s[i] = 1; }
                if (!s) { dt_op_stmt(d, "bag", c, NULL); d->counts.bag++; continue; }
                if (dt_same(s, c, 1)) continue;
                if (s->block && c->block && !s->list && !c->list && s->eq == c->eq) {
                    char *seg = dt_head(c);
                    if (!seg || d->nseg >= DT_PATH) { free(seg); d->failed = 1; continue; }
                    d->segs[d->nseg++] = seg;
                    dt_diff_block(d, s, c);
                    d->nseg--;
                    free(seg);
                } else {
                    dt_op_stmt(d, "unbag", s, NULL); d->counts.drop++;
                    dt_op_stmt(d, "bag", c, NULL); d->counts.bag++;
                }
            }
            for (i = 0; i < g->ns; ++i) if (!used_s[i]) { dt_op_stmt(d, "unbag", g->s[i], NULL); d->counts.drop++; }
            free(used_s);
            free(st);
            return;
        }
    } else {
        /* Keyed: every one a block with a name field, unique on each side. */
        const char *np[2]; size_t nn[2];
        for (i = 0; i < g->ns && keyed; ++i) keyed = g->s[i]->block && dt_name_field(g->s[i], &np[0], &nn[0]);
        for (i = 0; i < g->nc && keyed; ++i) keyed = g->c[i]->block && dt_name_field(g->c[i], &np[0], &nn[0]);
        for (i = 0; i < g->ns && keyed; ++i)
            for (k = i + 1; k < g->ns && keyed; ++k) {
                dt_name_field(g->s[i], &np[0], &nn[0]);
                dt_name_field(g->s[k], &np[1], &nn[1]);
                if (dt_ieq(np[0], nn[0], np[1], nn[1])) keyed = 0;
            }
        for (i = 0; i < g->nc && keyed; ++i)
            for (k = i + 1; k < g->nc && keyed; ++k) {
                dt_name_field(g->c[i], &np[0], &nn[0]);
                dt_name_field(g->c[k], &np[1], &nn[1]);
                if (dt_ieq(np[0], nn[0], np[1], nn[1])) keyed = 0;
            }
        if (keyed && g->ns + g->nc > 0) {
            for (k = 0; k < g->nc; ++k) {
                const sh_dt_node *c = g->c[k], *s = NULL;
                dt_name_field(c, &np[0], &nn[0]);
                for (i = 0; i < g->ns && !s; ++i) {
                    dt_name_field(g->s[i], &np[1], &nn[1]);
                    if (dt_ieq(np[0], nn[0], np[1], nn[1])) { s = g->s[i]; used_s[i] = 1; }
                }
                if (s && dt_same(s, c, 1)) continue;
                dt_op_keyed(d, "keyed", c, np[0], nn[0]);
            }
            for (i = 0; i < g->ns; ++i) if (!used_s[i]) {
                dt_name_field(g->s[i], &np[1], &nn[1]);
                dt_op_keyed(d, "unkey", g->s[i], np[1], nn[1]);
            }
            free(used_s);
            free(st);
            return;
        }
    }
    /* Bag: matched by the whole text. */
    for (i = 0; i < g->ns; ++i) st[i] = dt_sorted_text(g->s[i], 1);
    for (k = 0; k < g->nc; ++k) {
        char *ct = dt_sorted_text(g->c[k], 1);
        int hit = -1;
        for (i = 0; i < g->ns && hit < 0; ++i) if (!used_s[i] && st[i] && ct && !strcmp(st[i], ct)) hit = i;
        free(ct);
        if (hit >= 0) { used_s[hit] = 1; continue; }
        dt_op_stmt(d, "bag", g->c[k], NULL);
        d->counts.bag++;
    }
    for (i = 0; i < g->ns; ++i) if (!used_s[i]) { dt_op_stmt(d, "unbag", g->s[i], NULL); d->counts.drop++; }
    for (i = 0; i < g->ns; ++i) free(st[i]);
    free(st);
    free(used_s);
}

static void dt_diff_block(dt_diff *d, const sh_dt_node *s, const sh_dt_node *c)
{
    /* Key words in order of appearance: the copy's, then the game's alone. */
    int total = s->nkids + c->nkids, nw = 0, i, w;
    const sh_dt_node **words = (const sh_dt_node **)malloc(sizeof(void *) * (size_t)(total + 1));
    dt_group g;
    g.s = (const sh_dt_node **)malloc(sizeof(void *) * (size_t)(s->nkids + 1));
    g.c = (const sh_dt_node **)malloc(sizeof(void *) * (size_t)(c->nkids + 1));
    if (!words || !g.s || !g.c) { free((void *)words); free((void *)g.s); free((void *)g.c); d->failed = 1; return; }
    for (i = 0; i < total; ++i) {
        const sh_dt_node *n = i < c->nkids ? c->kids[i] : s->kids[i - c->nkids];
        int seen = 0;
        for (w = 0; w < nw && !seen; ++w) seen = dt_word_eq(words[w], n);
        if (!seen) words[nw++] = n;
    }
    for (w = 0; w < nw && !d->failed; ++w) {
        int named = 0, entry;
        g.ns = g.nc = 0;
        for (i = 0; i < s->nkids; ++i) if (dt_word_eq(s->kids[i], words[w])) { g.s[g.ns++] = s->kids[i]; named |= s->kids[i]->name != NULL; }
        for (i = 0; i < c->nkids; ++i) if (dt_word_eq(c->kids[i], words[w])) { g.c[g.nc++] = c->kids[i]; named |= c->kids[i]->name != NULL; }
        /* Entries: a key repeated on either side, a named block, or members
         * of a block the game leaves empty. */
        entry = g.ns > 1 || g.nc > 1 || named || (s->nkids == 0 && g.nc > 0);
        if (entry) { dt_diff_entries(d, s, &g); continue; }
        if (g.ns && !g.nc) dt_op_remove(d, g.s[0]);
        else if (!g.ns && g.nc) dt_op_set(d, g.c[0]);
        else dt_diff_member(d, g.s[0], g.c[0]);
    }
    free((void *)words);
    free((void *)g.s);
    free((void *)g.c);
}

int sh_dt_counts_total(const sh_dt_counts *c)
{
    return c ? c->set + c->remove + c->list + c->keyed + c->bag + c->drop : 0;
}

/* The SHA-256 is the caller's (modbundle has it); here a stable digest of the stock text. */
char *sh_dt_diff(const char *request, const char *stock, size_t stock_len, const char *copy, size_t copy_len,
                 sh_dt_counts *counts, char *cause, size_t cap)
{
    sh_dt *s, *c;
    dt_diff d;
    sh_text_buf o = { NULL, 0, 0, 0 };
    char why[300], tmp[160];
    if (counts) memset(counts, 0, sizeof *counts);
    if (cause && cap) cause[0] = 0;
    s = sh_dt_parse(stock, stock_len, why, sizeof why);
    if (!s) { dt_cause(cause, cap, "the game's text does not parse: %s", why); return NULL; }
    c = sh_dt_parse(copy, copy_len, why, sizeof why);
    if (!c) { sh_dt_free(s); dt_cause(cause, cap, "%s", why); return NULL; }
    memset(&d, 0, sizeof d);
    d.first = 1;
    d.eol = "\n";
    dt_diff_block(&d, s->root, c->root);
    sh_dt_free(s);
    sh_dt_free(c);
    if (d.failed || d.out.oom) { free(d.out.p); dt_cause(cause, cap, "out of memory"); return NULL; }
    sh_text_append_str(&o, "{\"file\":");
    dt_jcstr(&o, request ? request : "");
    _snprintf_s(tmp, sizeof tmp, _TRUNCATE, ",\"stock\":\"%016llx\"", sh_text_hash(stock, stock_len));
    sh_text_append_str(&o, tmp);
    _snprintf_s(tmp, sizeof tmp, _TRUNCATE, ",\"counts\":{\"set\":%d,\"remove\":%d,\"list\":%d,\"keyed\":%d,\"bag\":%d,\"drop\":%d}",
                d.counts.set, d.counts.remove, d.counts.list, d.counts.keyed, d.counts.bag, d.counts.drop);
    sh_text_append_str(&o, tmp);
    sh_text_append_str(&o, ",\"ops\":[");
    if (d.out.p) sh_text_append(&o, d.out.p, d.out.n);
    sh_text_append_str(&o, "]}");
    free(d.out.p);
    if (counts) *counts = d.counts;
    if (o.oom) { free(o.p); dt_cause(cause, cap, "out of memory"); return NULL; }
    return dt_done(&o, NULL);
}

sh_dt_node *sh_dt_child(sh_dt_node *n, const char *key)
{
    int i, hits = 0;
    sh_dt_node *hit = NULL;
    if (!n || !n->block) return NULL;
    for (i = 0; i < n->nkids; ++i) if (dt_key_is(n->kids[i], key)) { hit = n->kids[i]; hits++; }
    return hits == 1 ? hit : NULL;
}

/* The member whose head is `seg`: its index, -1 none, -2 several. */
static int dt_find_seg(const sh_dt_node *n, const char *seg)
{
    int i, hit = -1;
    for (i = 0; i < n->nkids; ++i)
        if (dt_head_is(n->kids[i], seg)) { if (hit >= 0) return -2; hit = i; }
    return hit;
}

sh_dt_node *sh_dt_at(sh_dt_node *n, const char *path)
{
    const char *p = path;
    while (n && p && *p) {
        const char *e = strchr(p, '/');
        size_t sl = e ? (size_t)(e - p) : strlen(p);
        char *seg = sh_textn(p, sl);
        int k;
        if (!seg) return NULL;
        k = dt_find_seg(n, seg);
        free(seg);
        n = k >= 0 && n->kids[k]->block ? n->kids[k] : NULL;
        p = e ? e + 1 : NULL;
    }
    return n;
}

static int dt_own_name(const char *name, const char *salt)
{
    size_t n = strlen(salt);
    return name && !_strnicmp(name, "mods/", 5) && !_strnicmp(name + 5, salt, n) &&
           name[5 + n] == '/' && name[6 + n];
}

static char *dt_decl_value(const sh_dt_node *field)
{
    if (!field || !field->val || field->val_n < 3 || field->val[0] != '"' ||
        field->val[field->val_n - 1] != '"') return NULL;
    return sh_textn(field->val + 1, field->val_n - 2);
}

static int dt_named_member(sh_dt_node *parent, const char *key, const char *name, sh_dt_node **found)
{
    int i;
    *found = NULL;
    if (!parent) return 0;
    for (i = 0; i < parent->nkids; ++i) {
        sh_dt_node *node = parent->kids[i];
        const char *field;
        size_t n;
        if (!dt_key_is(node, key) || !dt_name_field(node, &field, &n) || !dt_ieq(field, n, name, strlen(name))) continue;
        if (*found) return 0;
        *found = node;
    }
    return 1;
}

#define DT_SCRIPTED_ENEMY_CONDITION \
    "object = { requiredConditions = { num = 1; item[0] = { className = \"idAICondition_Shared_HasTempMemoryKey\"; " \
    "object = { keyName = \"" SH_SCRIPTED_COMBAT_KEY "\"; keyValue = 1; acceptGreaterThan = false; } } } } "

char *sh_dt_scripted_enemy_route(int route_kind, const char *text, size_t len, size_t *out_len)
{
    static const char search[] =
        "{ node = { object = { className = \"idAIFSMGraphState\"; object = { name = \"smp_scripted_behaviors\"; "
        "stateType = { className = \"idShared_ExecuteChildFSM\"; } childFSMName = \"behavior_shared\"; isDefault = false; } } "
        "layers = { layer = \"common\"; } } "
        "link = { object = { className = \"idAIFSMGraphTransition\"; object = { name = \"smp_enter_scripted_behaviors\"; "
        "transitionType = { className = \"Shared_DefaultUse\"; " DT_SCRIPTED_ENEMY_CONDITION
        "} transCode = \"TRANSCODE_NONE\"; transGroup = \"TRANSGROUP_STATE\"; "
        "orderIndex = 0; } } startNode = \"behaviors_default\"; endNode = \"smp_scripted_behaviors\"; } }";
    static const char wake[] =
        "{ object = { requiredConditions = { num = 1; item[0] = { className = \"idAICondition_Shared_HasTempMemoryKey\"; "
        "object = { invertLogic = true; keyName = \"" SH_SCRIPTED_COMBAT_KEY "\"; keyValue = 1; acceptGreaterThan = false; } } } } "
        "link = { object = { className = \"idAIFSMGraphTransition\"; object = { name = \"smp_reclaim_scripted_body\"; "
        "transitionType = { className = \"Shared_ExecutingScript\"; " DT_SCRIPTED_ENEMY_CONDITION
        "} transCode = \"TRANSCODE_NONE\"; transGroup = \"TRANSGROUP_STATE\"; orderIndex = 0; } } "
        "startNode = \"behaviors\"; endNode = \"ac_default\"; } }";
    static const char hold_combat[] =
        "{ node = { object = { className = \"idAIFSMGraphState\"; object = { name = \"smp_scripted_combat\"; "
        "stateType = { className = \"idShared_IdleStage\"; } childFSMName = \"\"; isDefault = false; } } "
        "layers = { layer = \"common\"; } } "
        "link = { object = { className = \"idAIFSMGraphTransition\"; object = { name = \"smp_hold_scripted_combat\"; "
        "transitionType = { className = \"Shared_DefaultUse\"; " DT_SCRIPTED_ENEMY_CONDITION
        "} transCode = \"TRANSCODE_NONE\"; transGroup = \"TRANSGROUP_STATE\"; "
        "orderIndex = 0; } } startNode = \"combat_default\"; endNode = \"smp_scripted_combat\"; } }";
    sh_dt *tree = sh_dt_parse(text, len, NULL, 0), *patch = NULL;
    sh_dt_node *graph, *nodes, *links, *from, *start, *end, *existing_edge, *node, *link;
    const char *graph_name, *origin, *dest, *edge, *additions;
    long last = -1;
    char order[32], *out = NULL;
    int i, require_dest = 0;
    if (out_len) *out_len = 0;
    if (route_kind == 0) {
        graph_name = "fsm_behaviors"; origin = "behaviors_default"; dest = "smp_scripted_behaviors";
        edge = "smp_enter_scripted_behaviors"; additions = search;
    } else if (route_kind == 1) {
        graph_name = "FSM_alertCycle"; origin = "behaviors"; dest = "ac_default";
        edge = "smp_reclaim_scripted_body"; additions = wake; require_dest = 1;
    } else if (route_kind == 2) {
        graph_name = "behaviors_combat"; origin = "combat_default"; dest = "smp_scripted_combat";
        edge = "smp_hold_scripted_combat"; additions = hold_combat;
    } else goto done;
    if (!tree || !dt_named_member(sh_dt_at(tree->root, "edit/subGraphs"), "subGraph", graph_name, &graph) || !graph) goto done;
    nodes = sh_dt_child(graph, "nodes");
    links = sh_dt_child(graph, "links");
    from = sh_dt_child(links, origin);
    if (!from || !dt_named_member(nodes, "node", origin, &start) || !start ||
        !dt_named_member(nodes, "node", dest, &end) || !dt_named_member(from, "link", edge, &existing_edge)) goto done;
    if (require_dest && !end) goto done;
    for (i = 0; i < from->nkids; ++i) {
        sh_dt_node *slot = from->kids[i], *priority;
        long value;
        if (slot == existing_edge || !dt_key_is(slot, "link")) continue;
        priority = sh_dt_child(sh_dt_at(slot, "object/object"), "orderIndex");
        value = 0;
        if (priority && (!priority->val || !dt_int(priority->val, priority->val_n, &value))) goto done;
        if (value > last) last = value;
    }
    if (last == LONG_MAX) goto done;
    patch = sh_dt_parse(additions, strlen(additions), NULL, 0);
    if (!patch) goto done;
    node = sh_dt_child(patch->root, "node");
    link = sh_dt_child(patch->root, "link");
    _snprintf_s(order, sizeof order, _TRUNCATE, "%ld", last + 1);
    if (!sh_dt_set_value(patch, sh_dt_child(sh_dt_at(link, "object/object"), "orderIndex"), order, strlen(order))) goto done;
    if ((node && end && !dt_same(end, node, 1)) || (existing_edge && !dt_same(existing_edge, link, 1))) goto done;
    if (end && existing_edge) goto done;
    if (route_kind == 1) {
        /* Script pursuit borrows actionEntity for MoveToEntity. A second, native forced move
         * could retry after the script released that handle. Only gate the stock edge. */
        static const char has_action[] = "\"Shared_HasActionEntity\"";
        sh_dt_node *force, *type, *cls, *defaults = sh_dt_at(links, "ac_default");
        if (defaults && dt_named_member(defaults, "link", "ac_default_To_force_move_to_entity", &force) &&
            force && (type = sh_dt_at(force, "object/object/transitionType")) && type->nkids == 1 &&
            (cls = sh_dt_child(type, "className")) && cls->val &&
            dt_val_eq(cls->val, cls->val_n, has_action, sizeof has_action - 1) &&
            !sh_dt_copy_child(tree, type, sh_dt_child(patch->root, "object"))) goto done;
    }
    if ((!end && !sh_dt_copy_child(tree, nodes, node)) || (!existing_edge && !sh_dt_copy_child(tree, from, link)) ||
        (node && !sh_dt_ensure_block(tree, links, dest))) goto done;
    out = sh_dt_text(tree, out_len);
done:
    sh_dt_free(patch);
    sh_dt_free(tree);
    return out;
}

void sh_dt_tile_fields(const char *text, size_t len, char **entity, char **tag)
{
    dt_lex lex = {text, len, 0};
    dt_tok key;
    *entity = *tag = NULL;
    while ((!*entity || !*tag) && (key = dt_next(&lex)).kind != DT_END && key.kind != DT_BAD) {
        char **out;
        if (key.kind != DT_WORD) continue;
        if (dt_ieq(key.p, key.n, "entityDef", 9)) out = entity;
        else if (dt_ieq(key.p, key.n, "displayNameTag", 14)) out = tag;
        else continue;
        dt_lex field = lex;
        if (*out || dt_next(&field).kind != DT_EQ) continue;
        dt_tok value = dt_next(&field);
        if (value.kind == DT_STR && value.n > 2) {
            *out = sh_textn(value.p + 1, value.n - 2);
            lex = field;
        }
    }
}

char *sh_dt_enemy_behavior(const char *salt, const char *entitydef, sh_dt_enemy_read read, void *context)
{
    char *parent = NULL, *behavior = NULL;
    const char *name = entitydef;
    sh_text_buf visited = {0};
    if (!salt || !*salt || !read) return NULL;
    while (dt_own_name(name, salt)) {
        sh_dt *tree = NULL;
        sh_dt_node *root, *field;
        size_t at = 0;
        /* A declaration may inherit through many files. Stop before reading the same name twice. */
        while (at < visited.n && _stricmp(visited.p + at, name))
            at += strlen(visited.p + at) + 1;
        if (at < visited.n) break;
        sh_text_append(&visited, name, strlen(name) + 1);
        if (visited.oom) break;
        if (!read(context, "entitydef", name, &tree) || !tree) {
            sh_dt_free(tree);
            break;
        }
        root = sh_dt_root(tree);
        field = sh_dt_child(sh_dt_at(root, "edit/aiEditable/behaviors"), "decl");
        if (field) {
            behavior = dt_decl_value(field);
            sh_dt_free(tree);
            if (!dt_own_name(behavior, salt) || !read(context, "aibehavior", behavior, NULL)) {
                free(behavior);
                behavior = NULL;
            }
            break;
        }
        free(parent);
        parent = dt_decl_value(sh_dt_child(root, "inherit"));
        name = parent;
        sh_dt_free(tree);
    }
    free(parent);
    free(visited.p);
    return behavior;
}

int sh_dt_set_value(sh_dt *t, sh_dt_node *n, const char *val, size_t len)
{
    char *v;
    if (!t || !n || n->block) return 0;
    v = dt_copy(t, val, len);
    if (!v) return 0;
    n->val = v;
    n->val_n = len;
    return 1;
}

static sh_dt_node *dt_ensure_member(sh_dt *t, sh_dt_node *parent, const char *key, int block)
{
    int i;
    sh_dt_node *n;
    if (!parent || !parent->block) return NULL;
    n = sh_dt_child(parent, key);
    if (n) return n->block == block ? n : NULL;
    for (i = 0; i < parent->nkids; ++i)
        if (dt_key_is(parent->kids[i], key)) return NULL;
    n = sh_dt_member(t, key, block);
    return sh_dt_append(t, parent, n) ? n : NULL;
}

sh_dt_node *sh_dt_ensure_block(sh_dt *t, sh_dt_node *parent, const char *key)
{
    return dt_ensure_member(t, parent, key, 1);
}

int sh_dt_assign_scalar(sh_dt *t, sh_dt_node *parent, const char *key, const char *token)
{
    sh_dt_node *n = dt_ensure_member(t, parent, key, 0);
    return n && sh_dt_set_value(t, n, token, strlen(token));
}

enum { OP_SET, OP_REMOVE, OP_LIST, OP_UNLIST, OP_KEYED, OP_UNKEY, OP_BAG, OP_UNBAG, OP_BAD };

typedef struct dt_op {
    int kind;
    const char *path[DT_PATH];         /* into the parsed JSON */
    int npath;
    const char *word, *name, *entry;
    char *slot;                        /* malloc'd (dt_src_ops_free) */
    unsigned long long digest;
    int skip;                          /* lost a clash */
    int lost_to, lost_by_choice;       /* with skip: serving source; map chose it */
    int unioned;                       /* with skip: types merged into the first source's value */
    char *own_entry;                   /* malloc'd composed statement `entry` points to, or NULL */
} dt_op;

typedef struct dt_src_ops { dj *json; dt_op *ops; int n; } dt_src_ops;

static void dt_src_ops_free(dt_src_ops *so)
{
    int k;
    for (k = 0; so->ops && k < so->n; ++k) { free(so->ops[k].slot); free(so->ops[k].own_entry); }
    free(so->ops);
    dj_free(so->json);
    so->ops = NULL;
    so->json = NULL;
    so->n = 0;
}

static int dt_op_kind(const char *s)
{
    static const char *const names[] = { "set", "remove", "list", "unlist", "keyed", "unkey", "bag", "unbag" };
    int i;
    for (i = 0; s && i < 8; ++i) if (!strcmp(s, names[i])) return i;
    return OP_BAD;
}

char *sh_dt_game_name(const char *request)
{
    size_t n;
    if (!request) return NULL;
    n = strlen(request);
    if (n > 21 && !_strnicmp(request, "generated/decls/", 16) && !_stricmp(request + n - 5, ".decl"))
        return sh_textn(request + 16, n - 21);
    return sh_text(request);
}

/* One slot segment: the key, or `word:name` for a named block. */
static void dt_slot_seg(sh_text_buf *b, const char *seg)
{
    const char *sp = strchr(seg, ' ');
    if (!sp) { sh_text_append_str(b, seg); return; }
    sh_text_append(b, seg, (size_t)(sp - seg));
    sh_text_append(b, ":", 1);
    sp++;
    if (*sp == '"') { size_t n = strlen(sp); sh_text_append(b, sp + 1, n >= 2 ? n - 2 : 0); }
    else sh_text_append_str(b, sp);
}

static void dt_op_slot(dt_op *op, const char *game)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    int i;
    char *s;
    sh_text_append_str(&b, game);
    for (i = 0; i < op->npath; ++i) { sh_text_append(&b, "/", 1); dt_slot_seg(&b, op->path[i]); }
    if (op->kind == OP_KEYED || op->kind == OP_UNKEY) { sh_text_append(&b, "/", 1); sh_text_append_str(&b, op->name ? op->name : ""); }
    s = dt_done(&b, NULL);
    free(op->slot);
    op->slot = s ? s : sh_text("");
}

/* The digest of what an op sets its slot to (removal is its own value). */
static unsigned long long dt_op_digest(const dt_op *op)
{
    sh_dt *t;
    unsigned long long h;
    char *txt;
    if (op->kind == OP_REMOVE || op->kind == OP_UNKEY || !op->entry) return 0x52454d4f564544ull;
    t = sh_dt_parse("{}", 2, NULL, 0);
    h = sh_text_hash(op->entry, strlen(op->entry));
    if (t) {
        sh_text_buf w = { NULL, 0, 0, 0 };
        sh_dt_node *root;
        char *in;
        sh_text_append_str(&w, "{\n");
        sh_text_append_str(&w, op->entry);
        sh_text_append_str(&w, "\n}");
        in = w.p ? dt_copy(t, w.p, w.n) : NULL;
        root = in ? dt_parse_into(t, in, w.n, NULL, 0) : NULL;
        if (root && root->nkids == 1 && (txt = dt_sorted_text(root->kids[0], 1)) != NULL) { h = sh_text_hash(txt, strlen(txt)); free(txt); }
        free(w.p);
        sh_dt_free(t);
    }
    return h;
}

static void dt_line(sh_dt_report *r, const char *fmt, ...);

int sh_dt_rules_has(const char *rules, const char *root)
{
    size_t rl = root ? strlen(root) : 0;
    const char *p = rules;
    if (!rules || !rl) return 0;
    while (*p) {
        const char *e = strchr(p, 0x0a);
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == rl && !_strnicmp(p, root, rl)) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

int sh_dt_entry_kept(const char *entry, const char *const *absent, size_t count)
{
    if (!entry || !count) return 1;
    for (const char *p = entry; (p = strchr(p, '"')) != NULL; ) {
        const char *name = p + 1, *end = strchr(name, '"');
        if (!end) break;
        for (size_t i = 0; i < count; i++)
            if (strlen(absent[i]) == (size_t)(end - name) && !_strnicmp(absent[i], name, (size_t)(end - name))) return 0;
        p = end + 1;
    }
    return 1;
}

/* An element based on another version of the game's text contributes no operations.
 * Filter by the source's active rules and available definitions before resolving slots. */
static int dt_src_load(const sh_dt_source *s, const char *request, const char *game, const char *stock,
                       size_t stock_len, dt_src_ops *out, sh_dt_report *report)
{
    const dj *arr;
    int i, k;
    memset(out, 0, sizeof *out);
    if (!s->edits || !s->edits_len) return 1;
    out->json = dj_parse(s->edits, s->edits_len);
    if (!out->json || out->json->t != DJ_ARR) return 0;
    arr = out->json;
    for (i = 0; i < arr->count; ++i) {
        const dj *e = arr->items[i], *ops;
        const char *file = dj_str(e, "file"), *base = dj_str(e, "stock"), *rule = dj_str(e, "rule");
        int held;
        if (!file || _stricmp(file, request)) continue;
        if (stock && base) {
            char now[32];
            _snprintf_s(now, sizeof now, _TRUNCATE, "%016llx", sh_text_hash(stock, stock_len));
            if (_stricmp(now, base)) {
                dt_line(report, "%s: %s's edits were made from another version of DOOM's %s, which changed since the mod "
                        "was built; none of them apply until the mod is built again", game, s->who ? s->who : "?",
                        request);
                if (report) report->stale++;
                break;
            }
        }
        held = s->rule_filter && !(rule && sh_dt_rules_has(s->rules, rule));
        ops = dj_get(e, "ops");
        if (!ops || ops->t != DJ_ARR) return 0;
        out->ops = (dt_op *)calloc((size_t)ops->count + 1, sizeof(dt_op));
        if (!out->ops) return 0;
        for (k = 0; k < ops->count; ++k) {
            const dj *o = ops->items[k], *path = dj_get(o, "path");
            dt_op *op = &out->ops[out->n];
            int p;
            if (held && dj_int(o, "rule")) { if (report) report->held++; continue; }
            if (s->absent_count) {
                if (!sh_dt_entry_kept(dj_str(o, "entry"), s->absent, s->absent_count)) continue;
                /* A generated globalAIMods item holds only a number. Its
                 * owner belongs in the edit metadata, outside the decl. */
                const char *owner = dj_str(o, "owner");
                if (owner) {
                    size_t j = 0;
                    while (j < s->absent_count && _stricmp(owner, s->absent[j])) ++j;
                    if (j != s->absent_count) continue;
                }
            }
            op->kind = dt_op_kind(dj_str(o, "op"));
            if (op->kind == OP_BAD || !path || path->t != DJ_ARR || path->count > DT_PATH) continue;
            for (p = 0; p < path->count; ++p) {
                if (path->items[p]->t != DJ_STR) break;
                op->path[op->npath++] = path->items[p]->s;
            }
            if (p < path->count) continue;
            op->word = dj_str(o, "word");
            op->name = dj_str(o, "name");
            op->entry = dj_str(o, "entry");
            if ((op->kind == OP_SET || op->kind == OP_REMOVE) && !op->npath) continue;
            if (op->kind != OP_REMOVE && op->kind != OP_UNKEY && !op->entry) continue;
            if ((op->kind == OP_KEYED || op->kind == OP_UNKEY) && (!op->word || !op->name)) continue;
            dt_op_slot(op, game);
            out->n++;
        }
        break;
    }
    return 1;
}

static void dt_line(sh_dt_report *r, const char *fmt, ...)
{
    char *buf;
    va_list ap;
    if (!r || !r->line) return;
    va_start(ap, fmt);
    buf = sh_vtextf(fmt, ap);
    va_end(ap);
    if (buf) r->line(r->context, buf);
    free(buf);
}

/* Parse an op's statement into the tree: the one member of `{ <entry> }`. */
static sh_dt_node *dt_entry_stmt(sh_dt *t, const char *entry)
{
    size_t n = strlen(entry);
    char *in = (char *)dt_alloc(t, n + 6);
    sh_dt_node *root;
    if (!in) return NULL;
    memcpy(in, "{\n", 2);
    memcpy(in + 2, entry, n);
    memcpy(in + 2 + n, "\n}", 3);
    root = dt_parse_into(t, in, n + 4, NULL, 0);
    return root && root->nkids == 1 ? root->kids[0] : NULL;
}

/* A list item from its value text. */
static sh_dt_node *dt_entry_item(sh_dt *t, const char *entry)
{
    size_t n = strlen(entry);
    char *in = (char *)dt_alloc(t, n + 16);
    sh_dt_node *root;
    if (!in) return NULL;
    memcpy(in, "{\nitem[0] = ", 12);
    memcpy(in + 12, entry, n);
    memcpy(in + 12 + n, "\n}", 3);
    root = dt_parse_into(t, in, n + 14, NULL, 0);
    return root && root->nkids == 1 ? root->kids[0] : NULL;
}

static void dt_mark_src(sh_dt_node *n, int src)
{
    int i;
    n->src = src;
    for (i = 0; i < n->nkids; ++i) dt_mark_src(n->kids[i], src);
}

static int dt_count_word(const sh_dt_node *n, const sh_dt_node *like)
{
    int i, c = 0;
    for (i = 0; i < n->nkids; ++i) if (dt_word_eq(n->kids[i], like) && (!like->name || (n->kids[i]->name &&
        dt_ieq(n->kids[i]->name, n->kids[i]->name_n, like->name, like->name_n)))) c++;
    return c;
}

/* Two mods' blocks of one named entry: the union of their members, the
 * held block's first; a scalar both set otherwise keeps the held value.
 * Returns the members appended, -1 out of memory. */
static int dt_union(sh_dt *t, sh_dt_node *held, const sh_dt_node *o, int src, int *kept)
{
    int i, k, rows = 0;
    for (i = 0; i < o->nkids; ++i) {
        sh_dt_node *m = o->kids[i];
        int dup = 0, same = -1, nsame = 0;
        for (k = 0; k < held->nkids && !dup; ++k) {
            const sh_dt_node *h = held->kids[k];
            if (!dt_word_eq(h, m)) continue;
            if (dt_same(h, m, 1)) { dup = 1; break; }
            if ((!h->name && !m->name) || (h->name && m->name && dt_ieq(h->name, h->name_n, m->name, m->name_n))) { same = k; nsame++; }
        }
        if (dup) continue;
        if (nsame == 1 && dt_count_word(o, m) == 1) {
            sh_dt_node *h = held->kids[same];
            if (!h->block && !m->block) { (*kept)++; continue; }
            if (h->block && m->block && h->name && m->name && !h->list && !m->list) {
                int r = dt_union(t, h, m, src, kept);
                if (r < 0) return -1;
                rows += r;
                continue;
            }
        }
        dt_mark_src(m, src);
        if (!dt_add_kid(t, held, m)) return -1;
        rows++;
    }
    return rows;
}

static sh_dt_node *dt_nav(sh_dt_node *n, const char *const *path, int npath, const char **why)
{
    int i;
    for (i = 0; n && i < npath; ++i) {
        int k = dt_find_seg(n, path[i]);
        if (k == -2) { *why = "the path names several members"; return NULL; }
        if (k < 0) { *why = "the path is not in the text"; return NULL; }
        if (!n->kids[k]->block) { *why = "the path ends at a value, not a block"; return NULL; }
        n = n->kids[k];
    }
    return n;
}

/* The op's path, "/"-joined (malloc'd), or NULL. */
static char *dt_path_text(const dt_op *op, int npath)
{
    sh_text_buf b = { NULL, 0, 0, 0 };
    int i;
    if (!npath) return sh_text("(the decl)");
    for (i = 0; i < npath; ++i) { if (i) sh_text_append(&b, "/", 1); sh_text_append_str(&b, op->path[i]); }
    return dt_done(&b, NULL);
}

/* Apply one op of source `s`. 1 changed, 0 merged (nothing to do), -1 skipped (*why). */
static int dt_apply_op(sh_dt *t, const dt_op *op, int s, const char **why)
{
    static const char *const kinds[] = { "set", "remove", "list", "unlist", "keyed", "unkey", "bag", "unbag" };
    int nav = op->kind == OP_SET || op->kind == OP_REMOVE ? op->npath - 1 : op->npath;
    sh_dt_node *box = dt_nav(t->root, op->path, nav, why), *e;
    int i, hit = -1, hits = 0;
    (void)kinds;
    if (!box) return -1;
    switch (op->kind) {
    case OP_SET:
        e = dt_entry_stmt(t, op->entry);
        if (!e) { *why = "its entry does not parse"; return -1; }
        i = dt_find_seg(box, op->path[op->npath - 1]);
        if (i == -2) { *why = "the field appears several times"; return -1; }
        dt_mark_src(e, s);
        if (i >= 0) {
            if (dt_same(box->kids[i], e, 1)) return 0;
            box->kids[i] = e;
            return 1;
        }
        return dt_add_kid(t, box, e) ? 1 : -1;
    case OP_REMOVE:
        i = dt_find_seg(box, op->path[op->npath - 1]);
        if (i == -2) { *why = "the field appears several times"; return -1; }
        if (i < 0) return 0;
        sh_dt_remove_child(box, i);
        return 1;
    case OP_LIST:
    case OP_UNLIST: {
        char *et, *kt;
        if (!box->list) { *why = "the container is not an ordered list"; return -1; }
        e = dt_entry_item(t, op->entry);
        if (!e) { *why = "its entry does not parse"; return -1; }
        et = dt_sorted_text(e, 0);
        for (i = 0; et && i < box->nkids && hit < 0; ++i) {
            if (dt_key_is(box->kids[i], "num") && !box->kids[i]->block) continue;
            kt = dt_sorted_text(box->kids[i], 0);
            if (kt && !strcmp(kt, et)) hit = i;
            free(kt);
        }
        free(et);
        if (op->kind == OP_UNLIST) {
            if (hit < 0) return 0;
            sh_dt_remove_child(box, hit);
            return 1;
        }
        if (hit >= 0) return 0;
        dt_mark_src(e, s);
        return dt_add_kid(t, box, e) ? 1 : -1;
    }
    case OP_KEYED:
    case OP_UNKEY:
        for (i = 0; i < box->nkids; ++i) {
            const char *np;
            size_t nn;
            if (!dt_ieq(box->kids[i]->key, box->kids[i]->key_n, op->word, strlen(op->word))) continue;
            if (!box->kids[i]->block || !dt_name_field(box->kids[i], &np, &nn)) continue;
            if (dt_ieq(np, nn, op->name, strlen(op->name))) { hit = i; hits++; }
        }
        if (hits > 1) { *why = "several entries have that name"; return -1; }
        if (op->kind == OP_UNKEY) {
            if (hit < 0) return 0;
            sh_dt_remove_child(box, hit);
            return 1;
        }
        e = dt_entry_stmt(t, op->entry);
        if (!e) { *why = "its entry does not parse"; return -1; }
        dt_mark_src(e, s);
        if (hit >= 0) {
            if (dt_same(box->kids[hit], e, 1)) return 0;
            box->kids[hit] = e;
            return 1;
        }
        return dt_add_kid(t, box, e) ? 1 : -1;
    case OP_BAG:
    case OP_UNBAG: {
        char *et;
        e = dt_entry_stmt(t, op->entry);
        if (!e) { *why = "its entry does not parse"; return -1; }
        if (op->kind == OP_BAG && e->name) {
            for (i = 0; i < box->nkids; ++i)
                if (dt_word_eq(box->kids[i], e) && box->kids[i]->name &&
                    dt_ieq(box->kids[i]->name, box->kids[i]->name_n, e->name, e->name_n)) { hit = i; hits++; }
            if (hits == 1) {
                int kept = 0, rows;
                if (dt_same(box->kids[hit], e, 1)) return 0;
                if (!box->kids[hit]->block || !e->block) { *why = "the named entry is not a block on both sides"; return -1; }
                rows = dt_union(t, box->kids[hit], e, s, &kept);
                if (rows < 0) return -1;
                return rows > 0 ? 2 : 0;   /* 2: merged into the entry another source holds */
            }
            hit = -1;
        }
        et = dt_sorted_text(e, 1);
        for (i = 0; et && i < box->nkids && hit < 0; ++i) {
            char *kt = dt_sorted_text(box->kids[i], 1);
            if (kt && !strcmp(kt, et)) hit = i;
            free(kt);
        }
        free(et);
        if (op->kind == OP_UNBAG) {
            if (hit < 0) return 0;
            sh_dt_remove_child(box, hit);
            return 1;
        }
        if (hit >= 0) return 0;
        dt_mark_src(e, s);
        return dt_add_kid(t, box, e) ? 1 : -1;
    }
    default:
        *why = "an operation this release does not know";
        return -1;
    }
}

#define DT_TYPES_MAX 32      /* memberType values one composed statement holds */

/* The memberType values of a statement: [at, at + n) of each value's inside,
 * in order; returns the count (-1 past DT_TYPES_MAX). */
static int dt_type_values(const char *entry, size_t *at, size_t *n)
{
    const char *p = entry;
    int c = 0;
    while ((p = strstr(p, "memberType")) != NULL) {
        const char *q = p + 10, *e;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') { p = q; continue; }
        q++;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '"' || !(e = strchr(q + 1, '"'))) { p = q; continue; }
        if (c == DT_TYPES_MAX) return -1;
        at[c] = (size_t)(q + 1 - entry);
        n[c++] = (size_t)(e - (q + 1));
        p = e + 1;
    }
    return c;
}

/* `words` gains each word of value[0..n) it does not hold yet (any case). */
static void dt_union_words(sh_text_buf *words, const char *value, size_t n)
{
    size_t i = 0;
    while (i < n) {
        size_t s, m;
        int held = 0;
        while (i < n && (value[i] == ' ' || value[i] == '\t')) i++;
        s = i;
        while (i < n && value[i] != ' ' && value[i] != '\t') i++;
        m = i - s;
        if (!m) continue;
        if (words->p) {
            const char *h = words->p;
            while (*h && !held) {
                const char *e = strchr(h, ' ');
                size_t hl = e ? (size_t)(e - h) : strlen(h);
                held = hl == m && !_strnicmp(h, value + s, m);
                h = e ? e + 1 : h + hl;
            }
        }
        if (held) continue;
        if (words->n) sh_text_append(words, " ", 1);
        sh_text_append(words, value + s, m);
    }
}

/* Spawn types (memberType) are flag sets, so values several sources set compose as the union of their
 * words in row order instead of clashing; this covers one memberType and a whole memberList differing
 * only in memberType values. Returns 1 when `op`'s slot was composed so (the first source's op carries it). */
static int dt_union_types(dt_src_ops *so, const sh_dt_source *src, const int *who, int nwho, const dt_op *op,
                          sh_dt_report *report)
{
    sh_text_buf names = { NULL, 0, 0, 0 }, out = { NULL, 0, 0, 0 };
    sh_text_buf words[DT_TYPES_MAX];
    size_t at0[DT_TYPES_MAX], n0[DT_TYPES_MAX], at[DT_TYPES_MAX], nn[DT_TYPES_MAX];
    dt_op *first = NULL;
    int w, k, c0 = 0, i, ok = 1;
    char *entry;
    if (op->kind != OP_SET || !op->entry) return 0;
    memset(words, 0, sizeof words);
    for (w = 0; w < nwho && ok; ++w)
        for (k = 0; k < so[who[w]].n && ok; ++k) {
            dt_op *o = &so[who[w]].ops[k];
            int c;
            if (_stricmp(o->slot, op->slot)) continue;
            if (o->kind != OP_SET || !o->entry) { ok = 0; break; }
            c = dt_type_values(o->entry, at, nn);
            if (!first) {
                first = o;
                c0 = c;
                memcpy(at0, at, sizeof at);
                memcpy(n0, nn, sizeof nn);
                if (c0 <= 0) { ok = 0; break; }
            } else {
                /* the same statement around the values: the text between them equal */
                size_t pa = 0, pb = 0;
                if (c != c0) { ok = 0; break; }
                for (i = 0; i <= c0 && ok; ++i) {
                    size_t ea = i < c0 ? at0[i] : strlen(first->entry), eb = i < c0 ? at[i] : strlen(o->entry);
                    if (ea - pa != eb - pb || memcmp(first->entry + pa, o->entry + pb, ea - pa)) ok = 0;
                    if (i < c0) { pa = at0[i] + n0[i]; pb = at[i] + nn[i]; }
                }
            }
            for (i = 0; ok && i < c0; ++i) dt_union_words(&words[i], o->entry + at[i], nn[i]);
        }
    if (ok && first) {
        size_t p = 0;
        for (i = 0; i < c0; ++i) {
            sh_text_append(&out, first->entry + p, at0[i] - p);
            if (words[i].p) sh_text_append_str(&out, words[i].p);
            p = at0[i] + n0[i];
        }
        sh_text_append_str(&out, first->entry + p);
    }
    for (i = 0; i < DT_TYPES_MAX; ++i) free(words[i].p);
    entry = ok && first && out.p && !out.oom ? out.p : NULL;
    if (!entry) { free(out.p); return 0; }
    for (w = 0; w < nwho; ++w)
        for (k = 0; k < so[who[w]].n; ++k) {
            dt_op *o = &so[who[w]].ops[k];
            if (o != first && !_stricmp(o->slot, op->slot)) { o->skip = 1; o->unioned = 1; }
        }
    for (w = 0; w < nwho; ++w) {
        if (w) sh_text_append_str(&names, ", ");
        sh_text_append_str(&names, src[who[w]].who ? src[who[w]].who : "?");
    }
    free(first->own_entry);
    first->own_entry = entry;
    first->entry = entry;
    dt_line(report, "%s: set by %s; serving the spawn types of all of them", op->slot,
            names.p && !names.oom ? names.p : "");
    free(names.p);
    return 1;
}

static const sh_dt_choice *dt_choice(const sh_dt_choice *ch, int n, const char *slot)
{
    int i;
    for (i = 0; ch && i < n; ++i) if (ch[i].slot && ch[i].key && !_stricmp(ch[i].slot, slot)) return &ch[i];
    return NULL;
}

/* The engine indexes a separate transition array per origin. Rank the final
 * links by their authored priority, breaking ties in composition order. Keep
 * the physical order and the implicit first priority of stock transitions. */
static int dt_fsm_priorities(sh_dt *t)
{
    typedef struct { sh_dt_node *body; long priority; } transition;
    sh_dt_node *graphs = sh_dt_at(t->root, "edit/subGraphs");
    int i, j, k;
    for (i = 0; graphs && i < graphs->nkids; ++i) {
        sh_dt_node *links = sh_dt_child(graphs->kids[i], "links");
        for (j = 0; links && j < links->nkids; ++j) {
            sh_dt_node *origin = links->kids[j];
            transition *rows;
            int count = 0;
            if (!origin->nkids) continue;
            rows = dt_alloc(t, (size_t)origin->nkids * sizeof *rows);
            if (!rows) return 0;
            for (k = 0; k < origin->nkids; ++k) {
                sh_dt_node *link = origin->kids[k], *body, *order;
                long priority = 0;
                int pos = count;
                if (!dt_key_is(link, "link")) continue;
                body = sh_dt_at(link, "object/object");
                if (!body) continue;
                order = sh_dt_child(body, "orderIndex");
                if (order && (!order->val || !dt_int(order->val, order->val_n, &priority))) return 0;
                while (pos && rows[pos - 1].priority > priority) {
                    rows[pos] = rows[pos - 1];
                    --pos;
                }
                rows[pos].body = body;
                rows[pos].priority = priority;
                ++count;
            }
            for (k = 0; k < count; ++k) {
                char value[16];
                if (rows[k].priority == k) continue;
                _snprintf_s(value, sizeof value, _TRUNCATE, "%d", k);
                if (!sh_dt_assign_scalar(t, rows[k].body, "orderIndex", value)) return 0;
            }
        }
    }
    return 1;
}

sh_dt *sh_dt_apply(const char *request, const char *stock, size_t stock_len, const sh_dt_source *src, int n,
                   const sh_dt_choice *choices, int nchoices, sh_dt_report *report)
{
    char *game, why[SH_DT_CAUSE_CAP];
    dt_src_ops *so;
    sh_dt *t = NULL;
    int s, k, any = 0;
    sh_dt_report none;
    if (!report) { memset(&none, 0, sizeof none); report = &none; }
    report->applied = report->merged = report->skipped = report->clashes = report->sources = 0;
    report->stale = report->held = 0;
    if (!request || !stock || !(game = sh_dt_game_name(request))) return NULL;
    so = (dt_src_ops *)calloc((size_t)(n > 0 ? n : 1), sizeof *so);
    if (!so) { free(game); return NULL; }
    for (s = 0; s < n; ++s) {
        if (!dt_src_load(&src[s], request, game, stock, stock_len, &so[s], report))
            dt_line(report, "%s: %s's edits do not read; nothing taken from them", game, src[s].who ? src[s].who : "?");
        if (so[s].n) { any = 1; report->sources++; }
    }
    if (!any) goto done;
    t = sh_dt_parse(stock, stock_len, why, sizeof why);
    if (!t) { dt_line(report, "%s: the game's text does not parse (%s); the game's own file serves", game, why); goto done; }
    /* Slots several sources set to different values: one serves. */
    for (s = 0; s < n; ++s)
        for (k = 0; k < so[s].n; ++k) {
            dt_op *op = &so[s].ops[k];
            if (op->kind == OP_SET || op->kind == OP_REMOVE || op->kind == OP_KEYED || op->kind == OP_UNKEY)
                op->digest = dt_op_digest(op);
        }
    for (s = 0; s < n; ++s)
        for (k = 0; k < so[s].n; ++k) {
            dt_op *op = &so[s].ops[k];
            int who[64], nwho = 0, differ = 0, serving, by_choice = 0, s2, k2, w;
            unsigned long long first_digest = op->digest;
            const sh_dt_choice *ch;
            sh_text_buf list = { NULL, 0, 0, 0 };
            const char *names;
            if (op->skip || !(op->kind == OP_SET || op->kind == OP_REMOVE || op->kind == OP_KEYED || op->kind == OP_UNKEY)) continue;
            /* Only the first claim of a slot is handled here; later claims ride with it. */
            {
                int earlier = 0;
                for (s2 = 0; s2 < s && !earlier; ++s2)
                    for (k2 = 0; k2 < so[s2].n && !earlier; ++k2)
                        earlier = (so[s2].ops[k2].kind == OP_SET || so[s2].ops[k2].kind == OP_REMOVE ||
                                   so[s2].ops[k2].kind == OP_KEYED || so[s2].ops[k2].kind == OP_UNKEY) &&
                                  !_stricmp(so[s2].ops[k2].slot, op->slot);
                if (earlier) continue;
            }
            for (s2 = s; s2 < n; ++s2)
                for (k2 = 0; k2 < so[s2].n; ++k2) {
                    dt_op *o2 = &so[s2].ops[k2];
                    if (!(o2->kind == OP_SET || o2->kind == OP_REMOVE || o2->kind == OP_KEYED || o2->kind == OP_UNKEY)) continue;
                    if (_stricmp(o2->slot, op->slot)) continue;
                    if (o2->digest != first_digest) differ = 1;
                    if (nwho < 64 && (!nwho || who[nwho - 1] != s2)) who[nwho++] = s2;
                    break;
                }
            if (!differ || nwho < 2) continue;
            if (dt_union_types(so, src, who, nwho, op, report)) continue;
            serving = who[0];
            ch = dt_choice(choices, nchoices, op->slot);
            if (ch)
                for (w = 0; w < nwho; ++w) if (src[who[w]].key && !_stricmp(src[who[w]].key, ch->key)) { serving = who[w]; by_choice = 1; break; }
            /* The serving source's value: every source whose value differs loses. */
            {
                unsigned long long win = 0;
                for (k2 = 0; k2 < so[serving].n; ++k2) if (!_stricmp(so[serving].ops[k2].slot, op->slot)) { win = so[serving].ops[k2].digest; break; }
                for (w = 0; w < nwho; ++w)
                    for (k2 = 0; k2 < so[who[w]].n; ++k2) {
                        dt_op *o2 = &so[who[w]].ops[k2];
                        if (!_stricmp(o2->slot, op->slot) && (o2->kind == OP_SET || o2->kind == OP_REMOVE ||
                            o2->kind == OP_KEYED || o2->kind == OP_UNKEY) && o2->digest != win) {
                            o2->skip = 1;
                            o2->lost_to = serving;
                            o2->lost_by_choice = by_choice;
                        }
                    }
            }
            for (w = 0; w < nwho; ++w) {
                if (w) sh_text_append_str(&list, ", ");
                sh_text_append_str(&list, src[who[w]].who ? src[who[w]].who : "?");
            }
            names = list.p && !list.oom ? list.p : "";
            report->clashes++;
            if (by_choice) dt_line(report, "%s: set by %s; serving %s (the map's choice)", op->slot, names, src[serving].who);
            else if (ch)
                dt_line(report, "%s: set by %s; the map chose %s, which does not set it; serving %s (row order)", op->slot,
                        names, ch->key, src[serving].who);
            else
                dt_line(report, "%s: set by %s; serving %s (row order; choose with sh_mods choose \"%s\" \"<mod name>\")", op->slot,
                        names, src[serving].who, op->slot);
            free(list.p);
            if (report->clash) report->clash(report->context, op->slot, who, nwho, serving, by_choice);
        }
    for (s = 0; s < n; ++s) {
        int changed = 0, merged = 0, skipped = 0, rows = 0, lost = 0, lost_to = -1, lost_choice = 0, lost_mixed = 0;
        char *superseded = NULL;
        for (k = 0; k < so[s].n; ++k) {
            const dt_op *op = &so[s].ops[k];
            const char *w = NULL;
            int r;
            if (op->unioned) { merged++; continue; }   /* its types serve in the first source's composed value */
            if (op->skip) {
                /* lost a clash: another source's value serves the slot */
                if (lost && (op->lost_to != lost_to || op->lost_by_choice != lost_choice)) lost_mixed = 1;
                lost_to = op->lost_to;
                lost_choice = op->lost_by_choice;
                lost++;
                continue;
            }
            r = dt_apply_op(t, op, s, &w);
            if (r == 1) changed++;
            else if (r == 2) { changed++; rows++; }
            else if (r == 0) merged++;
            else {
                static const char *const kinds[] = { "set", "remove", "list", "unlist", "keyed", "unkey", "bag", "unbag" };
                skipped++;
                if (skipped <= 4) {
                    char *path = dt_path_text(op, op->npath);
                    dt_line(report, "%s: %s: %s %s%s%s: %s; skipped", game, src[s].who, op->kind < OP_BAD ? kinds[op->kind] : "?",
                            path ? path : "", op->name ? " " : "", op->name ? op->name : "", w ? w : "out of memory");
                    free(path);
                }
            }
        }
        if (skipped > 4) dt_line(report, "%s: %s: %d more operation(s) skipped", game, src[s].who, skipped - 4);
        if (lost) {
            const char *by = lost_to >= 0 && lost_to < n ? (src[lost_to].key ? src[lost_to].key : src[lost_to].who) : NULL;
            if (lost_mixed || !by) superseded = sh_textf(", %d superseded by other mods' values", lost);
            else if (lost_choice) superseded = sh_textf(", %d superseded by %s's choice", lost, by);
            else superseded = sh_textf(", %d superseded by %s (row order)", lost, by);
        }
        if (so[s].n)
            dt_line(report, "%s: %d edit(s) from %s: %d applied%s%s, %d already held%s%s", game, so[s].n, src[s].who, changed,
                    rows ? ", " : "", rows ? "some merged into an entry another mod adds" : "", merged,
                    superseded ? superseded : "", skipped ? ", some skipped" : "");
        free(superseded);
        if (changed && report->used) report->used[s] = 1;
        report->applied += changed;
        report->merged += merged;
        report->skipped += skipped;
    }
    if (!t->failed && !_strnicmp(game, "aifsmmanager/", sizeof "aifsmmanager/" - 1) && !dt_fsm_priorities(t))
        t->failed = 1;
    if (t->failed) { sh_dt_free(t); t = NULL; }
done:
    for (s = 0; s < n; ++s) dt_src_ops_free(&so[s]);
    free(so);
    free(game);
    return t;
}

static void dt_counts_of(const dj *e, sh_dt_counts *c)
{
    const dj *cn = dj_get(e, "counts");
    memset(c, 0, sizeof *c);
    if (cn) {
        c->set = dj_int(cn, "set"); c->remove = dj_int(cn, "remove"); c->list = dj_int(cn, "list");
        c->keyed = dj_int(cn, "keyed"); c->bag = dj_int(cn, "bag"); c->drop = dj_int(cn, "drop");
    } else {
        const dj *ops = dj_get(e, "ops");
        int k;
        for (k = 0; ops && ops->t == DJ_ARR && k < ops->count; ++k)
            switch (dt_op_kind(dj_str(ops->items[k], "op"))) {
            case OP_SET: c->set++; break;
            case OP_REMOVE: c->remove++; break;
            case OP_LIST: c->list++; break;
            case OP_KEYED: c->keyed++; break;
            case OP_BAG: c->bag++; break;
            case OP_BAD: break;
            default: c->drop++; break;
            }
    }
}

/* A read JSON value written back. */
static void dt_jvalue(sh_text_buf *b, const dj *v)
{
    int i;
    if (!v) { sh_text_append_str(b, "null"); return; }
    switch (v->t) {
    case DJ_STR: dt_jstr(b, v->s ? v->s : "", v->s ? v->n : 0); break;
    case DJ_NUM: case DJ_LIT: if (v->s) sh_text_append(b, v->s, v->n); else sh_text_append_str(b, "null"); break;
    case DJ_ARR: case DJ_OBJ:
        sh_text_append(b, v->t == DJ_ARR ? "[" : "{", 1);
        for (i = 0; i < v->count; ++i) {
            if (i) sh_text_append(b, ",", 1);
            if (v->t == DJ_OBJ) { dt_jcstr(b, v->keys[i]); sh_text_append(b, ":", 1); }
            dt_jvalue(b, v->items[i]);
        }
        sh_text_append(b, v->t == DJ_ARR ? "]" : "}", 1);
        break;
    default: sh_text_append_str(b, "null"); break;
    }
}

char *sh_dt_edits_keep(const char *element, size_t len, int (*keep)(void *context, const char *entry), void *context,
                       sh_dt_counts *counts, int *dropped)
{
    dj *e = dj_parse(element, len);
    const dj *ops = e ? dj_get(e, "ops") : NULL;
    sh_text_buf o = { NULL, 0, 0, 0 };
    sh_dt_counts c;
    char tmp[160];
    int i, k, first = 1, gone = 0;
    if (dropped) *dropped = 0;
    memset(&c, 0, sizeof c);
    if (!e || e->t != DJ_OBJ || !ops || ops->t != DJ_ARR) { dj_free(e); return NULL; }
    sh_text_append_str(&o, "{");
    for (i = 0; i < e->count; ++i) {
        if (i) sh_text_append_str(&o, ",");
        dt_jcstr(&o, e->keys[i]);
        sh_text_append_str(&o, ":");
        if (!strcmp(e->keys[i], "counts")) { sh_text_append_str(&o, "\001"); continue; }   /* written once the ops are known */
        if (strcmp(e->keys[i], "ops")) { dt_jvalue(&o, e->items[i]); continue; }
        sh_text_append_str(&o, "[");
        for (k = 0; k < ops->count; ++k) {
            const char *entry = dj_str(ops->items[k], "entry");
            if (entry && keep && !keep(context, entry)) { gone++; continue; }
            if (!first) sh_text_append_str(&o, ",");
            first = 0;
            dt_jvalue(&o, ops->items[k]);
            switch (dt_op_kind(dj_str(ops->items[k], "op"))) {
            case OP_SET: c.set++; break;
            case OP_REMOVE: c.remove++; break;
            case OP_LIST: c.list++; break;
            case OP_KEYED: c.keyed++; break;
            case OP_BAG: c.bag++; break;
            case OP_BAD: break;
            default: c.drop++; break;
            }
        }
        sh_text_append_str(&o, "]");
    }
    sh_text_append_str(&o, "}");
    dj_free(e);
    if (o.oom || !o.p) { free(o.p); return NULL; }
    {
        /* the counts in place of their mark */
        char *out, *mark;
        sh_text_buf w = { NULL, 0, 0, 0 };
        sh_text_append(&o, "", 1);
        mark = strchr(o.p, '\001');
        _snprintf_s(tmp, sizeof tmp, _TRUNCATE, "{\"set\":%d,\"remove\":%d,\"list\":%d,\"keyed\":%d,\"bag\":%d,\"drop\":%d}",
                    c.set, c.remove, c.list, c.keyed, c.bag, c.drop);
        if (mark) {
            sh_text_append(&w, o.p, (size_t)(mark - o.p));
            sh_text_append_str(&w, tmp);
            sh_text_append_str(&w, mark + 1);
        } else sh_text_append_str(&w, o.p);
        free(o.p);
        if (w.oom) { free(w.p); return NULL; }
        out = dt_done(&w, NULL);
        if (counts) *counts = c;
        if (dropped) *dropped = gone;
        return out;
    }
}

int sh_dt_edits_files(const char *edits, size_t len,
                      void (*fn)(void *context, const char *file, const sh_dt_counts *counts), void *context)
{
    dj *a = dj_parse(edits, len);
    int i, n = 0;
    if (!a || a->t != DJ_ARR) { dj_free(a); return -1; }
    for (i = 0; i < a->count; ++i) {
        const char *file = dj_str(a->items[i], "file");
        sh_dt_counts c;
        if (!file) continue;
        dt_counts_of(a->items[i], &c);
        if (fn) fn(context, file, &c);
        n++;
    }
    dj_free(a);
    return n;
}

static int dt_edits_slots_in(const char *request, const char *edits, size_t len, int rule_filter, const char *rules,
                             void (*fn)(void *context, const char *slot, unsigned long long digest), void *context)
{
    sh_dt_source s;
    dt_src_ops so;
    char *game;
    int k, n = 0;
    memset(&s, 0, sizeof s);
    memset(&so, 0, sizeof so);
    s.edits = edits;
    s.edits_len = len;
    s.rule_filter = rule_filter;
    s.rules = rules;
    if (!(game = sh_dt_game_name(request))) return -1;
    if (!dt_src_load(&s, request, game, NULL, 0, &so, NULL)) { dt_src_ops_free(&so); free(game); return -1; }
    for (k = 0; k < so.n; ++k) {
        dt_op *op = &so.ops[k];
        if (!(op->kind == OP_SET || op->kind == OP_REMOVE || op->kind == OP_KEYED || op->kind == OP_UNKEY)) continue;
        if (fn) fn(context, op->slot, dt_op_digest(op));
        n++;
    }
    dt_src_ops_free(&so);
    free(game);
    return n;
}

int sh_dt_edits_slots(const char *request, const char *edits, size_t len,
                      void (*fn)(void *context, const char *slot, unsigned long long digest), void *context)
{
    return dt_edits_slots_in(request, edits, len, 0, NULL, fn, context);
}

int sh_dt_edits_slots_rules(const char *request, const char *edits, size_t len, const char *rules,
                            void (*fn)(void *context, const char *slot, unsigned long long digest), void *context)
{
    return dt_edits_slots_in(request, edits, len, 1, rules, fn, context);
}

/* ---------------------------------------------------------------- Edit scope (sh_dt_classify) ---- */

/* The names an entry spells (a quoted string or a bare word with a '/' in it): *own counts those under `ns`,
 * *other the rest, the first of which goes to `first` (cap bytes). */
static void dt_scope_names(const char *entry, const char *ns, int *own, int *other, char *first, size_t cap)
{
    const char *p = entry ? entry : "";
    size_t nl = ns ? strlen(ns) : 0;
    while (*p) {
        const char *s, *e;
        if (*p == '"') {
            s = ++p;
            while (*p && *p != '"') p += (*p == '\\' && p[1]) ? 2 : 1;
            e = p;
            if (*p) p++;
        } else if (isalnum((unsigned char)*p) || strchr("_/.-:#$", *p)) {
            s = p;
            while (*p && (isalnum((unsigned char)*p) || strchr("_/.-:#$", *p))) p++;
            e = p;
        } else { p++; continue; }
        if (!memchr(s, '/', (size_t)(e - s))) continue;
        if (nl && (size_t)(e - s) > nl && !_strnicmp(s, ns, nl)) (*own)++;
        else {
            if (!*other && first && cap) _snprintf_s(first, cap, _TRUNCATE, "%.*s", (int)(e - s), s);
            (*other)++;
        }
    }
}

/* A path segment as a reader names it: its key, without a named block's name. */
static void dt_scope_word(char *out, size_t cap, const char *seg)
{
    const char *sp = seg ? strchr(seg, ' ') : NULL;
    if (!seg || !*seg) { _snprintf_s(out, cap, _TRUNCATE, "an entry"); return; }
    _snprintf_s(out, cap, _TRUNCATE, "%.*s", (int)(sp ? (size_t)(sp - seg) : strlen(seg)), seg);
}

static void dt_scope_say(sh_text_buf *said, int *nsaid, const char *what)
{
    const char *p = said->p;
    size_t wl = strlen(what);
    /* each once */
    while (p && *p) {
        const char *e = strstr(p, ", ");
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == wl && !memcmp(p, what, wl)) return;
        if (!e) break;
        p = e + 2;
    }
    if ((*nsaid)++) sh_text_append_str(said, ", ");
    sh_text_append_str(said, what);
}

/* Describe a whole-map operation for the build report. */
static void dt_scope_op(sh_dt *st, const dj *o, const char *ns, char *what, size_t cap)
{
    const dj *path = dj_get(o, "path");
    const char *segs[DT_PATH], *entry = dj_str(o, "entry"), *why = NULL;
    char word[96], other[160] = "";
    int kind = dt_op_kind(dj_str(o, "op")), npath = 0, own = 0, others = 0, exists = 0, i;
    sh_dt_node *box;
    for (i = 0; path && path->t == DJ_ARR && i < path->count && i < DT_PATH; ++i)
        if (path->items[i]->t == DJ_STR) segs[npath++] = path->items[i]->s;
    dt_scope_word(word, sizeof word, npath ? segs[npath - 1] : NULL);
    switch (kind) {
    case OP_REMOVE: _snprintf_s(what, cap, _TRUNCATE, "%s removed", word); return;
    case OP_UNLIST: case OP_UNBAG: _snprintf_s(what, cap, _TRUNCATE, "%s entry removed", word); return;
    case OP_UNKEY:
        _snprintf_s(what, cap, _TRUNCATE, "%s %s removed", dj_str(o, "word") ? dj_str(o, "word") : word,
                    dj_str(o, "name") ? dj_str(o, "name") : "");
        return;
    case OP_SET:
        box = st && npath ? dt_nav(st->root, segs, npath - 1, &why) : NULL;
        exists = box && dt_find_seg(box, segs[npath - 1]) != -1;
        if (exists) { _snprintf_s(what, cap, _TRUNCATE, "%s changed", word); return; }
        break;
    case OP_KEYED:
        box = st ? dt_nav(st->root, segs, npath, &why) : NULL;
        for (i = 0; box && dj_str(o, "word") && dj_str(o, "name") && i < box->nkids && !exists; ++i) {
            const char *np;
            size_t nn;
            const char *w = dj_str(o, "word"), *n = dj_str(o, "name");
            if (!dt_ieq(box->kids[i]->key, box->kids[i]->key_n, w, strlen(w))) continue;
            exists = box->kids[i]->block && dt_name_field(box->kids[i], &np, &nn) && dt_ieq(np, nn, n, strlen(n));
        }
        if (exists) {
            _snprintf_s(what, cap, _TRUNCATE, "%s %s changed", dj_str(o, "word"), dj_str(o, "name"));
            return;
        }
        if (dj_str(o, "word")) _snprintf_s(word, sizeof word, _TRUNCATE, "%s", dj_str(o, "word"));
        break;
    case OP_BAG: {
        sh_dt_node *e = st && entry ? dt_entry_stmt(st, entry) : NULL;
        box = st ? dt_nav(st->root, segs, npath, &why) : NULL;
        for (i = 0; e && e->name && box && i < box->nkids && !exists; ++i)
            exists = dt_word_eq(box->kids[i], e) && box->kids[i]->name &&
                     dt_ieq(box->kids[i]->name, box->kids[i]->name_n, e->name, e->name_n);
        if (e) _snprintf_s(word, sizeof word, _TRUNCATE, "%.*s", (int)e->key_n, e->key);
        if (exists) { _snprintf_s(what, cap, _TRUNCATE, "%s changed", word); return; }
        break;
    }
    case OP_LIST: break;
    default: _snprintf_s(what, cap, _TRUNCATE, "%s changed", word); return;
    }
    /* Additions can refer to the mod itself, to stock entries or to no named object. */
    dt_scope_names(entry, ns, &own, &others, other, sizeof other);
    if (!others && (own || kind != OP_SET)) _snprintf_s(what, cap, _TRUNCATE, "%s added", word);
    else if (others) _snprintf_s(what, cap, _TRUNCATE, "%s added (names DOOM's %s)", word, other);
    else _snprintf_s(what, cap, _TRUNCATE, "%s set (DOOM's decl leaves it at its default)", word);
}

void sh_dt_scope_free(sh_dt_scope *scope)
{
    if (!scope) return;
    free(scope->edits);
    memset(scope, 0, sizeof *scope);
}

char *sh_dt_classify(const char *element, size_t len, const char *stock, size_t stock_len, const char *ns,
                     const char *rule_root, sh_dt_scope *scope)
{
    dj *e = dj_parse(element, len);
    const dj *ops = e ? dj_get(e, "ops") : NULL;
    sh_dt *st = stock ? sh_dt_parse(stock, stock_len, NULL, 0) : NULL;
    sh_text_buf o = { NULL, 0, 0, 0 }, said = { NULL, 0, 0, 0 };
    const char *root = rule_root && rule_root[0] ? rule_root : "map";
    int automatic = !strcmp(root, "support"), i, k, nsaid = 0, support = 0, rule = 0;
    if (scope) memset(scope, 0, sizeof *scope);
    if (!e || e->t != DJ_OBJ || !ops || ops->t != DJ_ARR) { dj_free(e); sh_dt_free(st); return NULL; }
    sh_text_append_str(&o, "{");
    for (i = 0; i < e->count; ++i) {
        if (!strcmp(e->keys[i], "rule")) continue;
        if (i && o.n > 1) sh_text_append_str(&o, ",");
        dt_jcstr(&o, e->keys[i]);
        sh_text_append_str(&o, ":");
        if (strcmp(e->keys[i], "ops")) { dt_jvalue(&o, e->items[i]); continue; }
        sh_text_append_str(&o, "[");
        for (k = 0; k < ops->count; ++k) {
            const dj *op = ops->items[k];
            char what[320];
            int r, m, first = 1;
            what[0] = 0;
            r = !automatic;
            if (r) dt_scope_op(st, op, ns, what, sizeof what);
            if (k) sh_text_append_str(&o, ",");
            sh_text_append_str(&o, "{");
            for (m = 0; op->t == DJ_OBJ && m < op->count; ++m) {
                if (!strcmp(op->keys[m], "rule")) continue;
                if (!first) sh_text_append_str(&o, ",");
                first = 0;
                dt_jcstr(&o, op->keys[m]);
                sh_text_append_str(&o, ":");
                dt_jvalue(&o, op->items[m]);
            }
            if (r) sh_text_append_str(&o, first ? "\"rule\":1" : ",\"rule\":1");
            sh_text_append_str(&o, "}");
            if (r) { rule++; dt_scope_say(&said, &nsaid, what); }
            else support++;
        }
        sh_text_append_str(&o, "]");
    }
    sh_text_append_str(&o, ",\"rule\":");
    dt_jcstr(&o, root);
    sh_text_append_str(&o, "}");
    dj_free(e);
    sh_dt_free(st);
    if (o.oom || said.oom) { free(o.p); free(said.p); return NULL; }
    if (scope) {
        scope->support = support;
        scope->rule = rule;
        scope->edits = said.p ? dt_done(&said, NULL) : NULL;
    } else free(said.p);
    return dt_done(&o, NULL);
}

/* A derived native decl can override just one inspector in an inherited item[N]. */
static int dt_sheet_length(sh_dt_node *list, int fallback)
{
    sh_dt_node *n = sh_dt_child(list, "num");
    int value = 0;
    size_t i;
    if (!n) return fallback;
    if (n->block || !n->val_n) return -1;
    for (i = 0; i < n->val_n; ++i) {
        if (n->val[i] < '0' || n->val[i] > '9' || value > (INT_MAX - 9) / 10) return -1;
        value = 10 * value + n->val[i] - '0';
    }
    return value;
}

static int dt_sheet_materialize(sh_dt *t, sh_dt_node *out, sh_dt_node *local, sh_dt_node *parent, int page_list)
{
    int count = dt_sheet_length(local, dt_sheet_length(parent, 0)), i;
    if (count < 0 || count > (local ? local->nkids : 0) + (parent ? parent->nkids : 0)) return 0;
    if (!out) return 0;
    {
        char n[32];
        snprintf(n, sizeof n, "%d", count);
        if (!sh_dt_assign_scalar(t, out, "num", n)) return 0;
    }
    out->list = 1;
    for (i = 0; i < count; ++i) {
        char key[32];
        sh_dt_node *base, *own, *dst;
        int pass, j;
        snprintf(key, sizeof key, "item[%d]", i);
        base = sh_dt_child(parent, key);
        own = sh_dt_child(local, key);
        dst = sh_dt_member(t, key, 1);
        if (!dst || !sh_dt_append(t, out, dst)) return 0;
        for (pass = 0; pass < 2; ++pass) {
            sh_dt_node *src = pass ? own : base;
            for (j = 0; src && j < src->nkids; ++j) {
                sh_dt_node *field = src->kids[j];
                char *name = sh_textf("%.*s", (int)field->key_n, field->key);
                int skip;
                if (!name) return 0;
                skip = (!pass && sh_dt_child(own, name)) || (page_list && !_stricmp(name, "properties"));
                free(name);
                if (!skip && !sh_dt_copy_child(t, dst, field)) return 0;
            }
        }
        if (page_list) {
            sh_dt_node *bp = sh_dt_child(base, "properties"), *op = sh_dt_child(own, "properties");
            if ((bp || op) && !dt_sheet_materialize(t, sh_dt_ensure_block(t, dst, "properties"), op, bp, 0)) return 0;
        }
    }
    return 1;
}

int sh_editor_sheets_inherit(sh_dt *tree, const sh_dt *parent)
{
    sh_dt_node *src = sh_dt_at(sh_dt_root((sh_dt *)parent), "edit/propertySheets"), *edit, *own, *merged;
    int i;
    if (!src) return 0;
    edit = sh_dt_ensure_block(tree, sh_dt_root(tree), "edit");
    if (!edit) return -1;
    own = sh_dt_child(edit, "propertySheets");
    if (!own) return sh_dt_copy_child(tree, edit, src) ? 1 : -1;
    merged = sh_dt_member(tree, "propertySheets", 1);
    if (!merged || !dt_sheet_materialize(tree, merged, own, src, 1)) return -1;
    for (i = 0; i < edit->nkids; ++i) if (edit->kids[i] == own) {
        edit->kids[i] = merged;
        return 1;
    }
    return -1;
}
