/* mp_json.c -- see mp_json.h. */
#include "../common/text.h"
#include "mp_json.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

typedef struct mpj_in {
    const char *s, *end;
    unsigned depth, max_depth;
    int decode;
} mpj_in;

mpj *mpj_new(mpj_type t)
{
    mpj *v = (mpj *)calloc(1, sizeof *v);
    if (v) v->type = t;
    return v;
}

mpj *mpj_new_int(long long x)
{
    char buf[32];
    size_t len;
    mpj *v = mpj_new(MPJ_NUM);
    if (!v) return NULL;
    snprintf(buf, sizeof buf, "%lld", x);
    len = strlen(buf);
    v->text = sh_textn(buf, len);
    if (!v->text) { free(v); return NULL; }
    v->len = len;
    return v;
}

mpj *mpj_new_float(double x)
{
    char buf[48];
    size_t len;
    mpj *v = mpj_new(MPJ_NUM);
    if (!v) return NULL;
    if (!isfinite(x)) x = 0.0;
    if (x == floor(x) && fabs(x) < 1e15) snprintf(buf, sizeof buf, "%.1f", x);
    else snprintf(buf, sizeof buf, "%.9g", x);
    len = strlen(buf);
    v->text = sh_textn(buf, len);
    if (!v->text) { free(v); return NULL; }
    v->len = len;
    return v;
}

mpj *mpj_new_str(const char *raw)
{
    size_t len = raw ? strlen(raw) : 0;
    mpj *v = mpj_new(MPJ_STR);
    if (!v) return NULL;
    v->text = sh_textn(raw ? raw : "", len);
    if (!v->text) { free(v); return NULL; }
    v->len = len;
    return v;
}

void mpj_free(mpj *v)
{
    int i;
    if (!v) return;
    for (i = 0; i < v->n; i++) {
        mpj_free(v->items[i]);
        if (v->keys) free(v->keys[i]);
    }
    free(v->items);
    free(v->keys);
    free(v->klens);
    free(v->text);
    free(v);
}

static int mpj_grow(mpj *v)
{
    int cap;
    mpj **items;
    char **keys = NULL;
    size_t *klens = NULL;
    if (v->n < v->cap) return 1;
    cap = v->cap ? v->cap * 2 : 8;
    items = (mpj **)realloc(v->items, (size_t)cap * sizeof *items);
    if (!items) return 0;
    v->items = items;
    if (v->type == MPJ_OBJ) {
        keys = (char **)realloc(v->keys, (size_t)cap * sizeof *keys);
        if (!keys) return 0;
        v->keys = keys;
        klens = (size_t *)realloc(v->klens, (size_t)cap * sizeof *klens);
        if (!klens) return 0;
        v->klens = klens;
    }
    v->cap = cap;
    return 1;
}

int mpj_push(mpj *arr, mpj *v)
{
    if (!arr || !v || arr->type != MPJ_ARR || !mpj_grow(arr)) { mpj_free(v); return 0; }
    arr->items[arr->n++] = v;
    return 1;
}

int mpj_obj_append(mpj *obj, char *key, size_t klen, mpj *v)
{
    if (!obj || obj->type != MPJ_OBJ || !mpj_grow(obj)) return 0;
    obj->keys[obj->n] = key;
    obj->klens[obj->n] = klen;
    obj->items[obj->n++] = v;
    return 1;
}

mpj *mpj_get(const mpj *obj, const char *key)
{
    int i;
    size_t klen;
    if (!obj || obj->type != MPJ_OBJ || !key) return NULL;
    klen = strlen(key);
    for (i = 0; i < obj->n; i++) {
        if (obj->klens) {
            if (obj->klens[i] == klen && memcmp(obj->keys[i], key, klen) == 0) return obj->items[i];
        } else if (!strcmp(obj->keys[i], key)) {
            return obj->items[i];
        }
    }
    return NULL;
}

int mpj_set(mpj *obj, const char *key, mpj *v)
{
    int i;
    size_t klen;
    char *k;
    if (!obj || obj->type != MPJ_OBJ || !key || !v) { mpj_free(v); return 0; }
    klen = strlen(key);
    for (i = 0; i < obj->n; i++) {
        int same = obj->klens ? (obj->klens[i] == klen && memcmp(obj->keys[i], key, klen) == 0)
                              : (!strcmp(obj->keys[i], key));
        if (same) {
            mpj_free(obj->items[i]);
            obj->items[i] = v;
            return 1;
        }
    }
    k = sh_textn(key, klen);
    if (!k || !mpj_grow(obj)) { free(k); mpj_free(v); return 0; }
    obj->keys[obj->n] = k;
    obj->klens[obj->n] = klen;
    obj->items[obj->n++] = v;
    return 1;
}

int mpj_drop(mpj *obj, const char *key)
{
    int i;
    size_t klen;
    if (!obj || obj->type != MPJ_OBJ || !key) return 0;
    klen = strlen(key);
    for (i = 0; i < obj->n; i++) {
        int same = obj->klens ? (obj->klens[i] == klen && memcmp(obj->keys[i], key, klen) == 0)
                              : (obj->keys[i] && !strcmp(obj->keys[i], key));
        if (!same) continue;
        mpj_free(obj->items[i]);
        free(obj->keys[i]);
        memmove(&obj->items[i], &obj->items[i + 1], (size_t)(obj->n - i - 1) * sizeof(*obj->items));
        memmove(&obj->keys[i], &obj->keys[i + 1], (size_t)(obj->n - i - 1) * sizeof(*obj->keys));
        if (obj->klens)
            memmove(&obj->klens[i], &obj->klens[i + 1], (size_t)(obj->n - i - 1) * sizeof(*obj->klens));
        obj->n--;
        return 1;
    }
    return 0;
}

double mpj_num(const mpj *v) { return (v && v->type == MPJ_NUM && v->text) ? strtod(v->text, NULL) : 0.0; }

long long mpj_int(const mpj *v)
{
    double d;
    if (!v || v->type != MPJ_NUM || !v->text) return 0;
    if (!strpbrk(v->text, ".eE")) return strtoll(v->text, NULL, 10);
    d = strtod(v->text, NULL);
    return (long long)d;
}

int mpj_is_num(const mpj *v) { return v && v->type == MPJ_NUM; }

int mpj_str_is(const mpj *v, const char *s)
{
    size_t slen;
    if (!v || v->type != MPJ_STR || !v->text || !s) return 0;
    slen = strlen(s);
    return v->len == slen && memcmp(v->text, s, slen) == 0;
}

/* ------------------------------------------------------------------ UTF-8 string decoding */

static int mpj_hex4(const char *p, unsigned *out)
{
    unsigned v = 0;
    int i;
    for (i = 0; i < 4; i++) {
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

static size_t mpj_encode_utf8(unsigned cp, char u[4])
{
    if (cp < 0x80) { u[0] = (char)cp; return 1; }
    if (cp < 0x800) { u[0] = (char)(0xC0 | (cp >> 6)); u[1] = (char)(0x80 | (cp & 63)); return 2; }
    if (cp < 0x10000) {
        u[0] = (char)(0xE0 | (cp >> 12)); u[1] = (char)(0x80 | ((cp >> 6) & 63));
        u[2] = (char)(0x80 | (cp & 63));
        return 3;
    }
    u[0] = (char)(0xF0 | (cp >> 18)); u[1] = (char)(0x80 | ((cp >> 12) & 63));
    u[2] = (char)(0x80 | ((cp >> 6) & 63)); u[3] = (char)(0x80 | (cp & 63));
    return 4;
}

int mpj_decode_str(const char *s, size_t len, char *out, size_t cap, size_t *out_len)
{
    const char *p, *end;
    size_t n = 0;
    if (!s || len < 2 || s[0] != '"' || s[len - 1] != '"') return 0;
    p = s + 1;
    end = s + len - 1;
    while (p < end) {
        unsigned char c = (unsigned char)*p;
        if (c == '"') return 0;
        if (c < 0x20) return 0;
        if (c == '\\') {
            char e;
            if (p + 1 >= end) return 0;
            e = p[1];
            p += 2;
            if (e == 'u') {
                unsigned cp, lo;
                char u[4];
                size_t k;
                if ((size_t)(end - p) < 4 || !mpj_hex4(p, &cp)) return 0;
                p += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if ((size_t)(end - p) < 6 || p[0] != '\\' || p[1] != 'u' ||
                        !mpj_hex4(p + 2, &lo) || lo < 0xDC00 || lo > 0xDFFF) return 0;
                    p += 6;
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    return 0;
                }
                k = mpj_encode_utf8(cp, u);
                if (out && n + k < cap) memcpy(out + n, u, k);
                n += k;
            } else {
                char d;
                switch (e) {
                case '"': d = '"'; break;
                case '\\': d = '\\'; break;
                case '/': d = '/'; break;
                case 'b': d = '\b'; break;
                case 'f': d = '\f'; break;
                case 'n': d = '\n'; break;
                case 'r': d = '\r'; break;
                case 't': d = '\t'; break;
                default: return 0;
                }
                if (out && n + 1 < cap) out[n] = d;
                n++;
            }
        } else {
            const char *start = p;
            size_t run;
            while (p < end && (unsigned char)*p >= 0x20 && *p != '"' && *p != '\\') p++;
            run = (size_t)(p - start);
            if (out && n + run < cap) memcpy(out + n, start, run);
            n += run;
        }
    }
    if (out_len) *out_len = n;
    if (out && cap > n) out[n] = 0;
    return 1;
}

/* ------------------------------------------------------------------ DOM parser */

static void mpj_in_ws(mpj_in *in)
{
    while (in->s < in->end && (*in->s == ' ' || *in->s == '\t' || *in->s == '\n' || *in->s == '\r')) in->s++;
}

/* Scan a string token at in->s (on the opening quote); returns escaped or decoded body with exact length. */
static char *mpj_strtok(mpj_in *in, size_t *out_len)
{
    const char *open;
    if (in->s >= in->end || *in->s != '"') return NULL;
    open = in->s++;
    if (!in->decode) {
        const char *start = in->s;
        while (in->s < in->end) {
            unsigned char c = (unsigned char)*in->s;
            if (c == '"') {
                size_t len = (size_t)(in->s - start);
                char *r = sh_textn(start, len);
                in->s++;
                if (out_len) *out_len = len;
                return r;
            }
            if (c == '\\') {
                in->s++;
                if (in->s >= in->end) return NULL;
                if (*in->s == 'u') {
                    int k;
                    for (k = 1; k <= 4; k++) {
                        char h = in->s + k < in->end ? in->s[k] : 0;
                        if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F'))) return NULL;
                    }
                    in->s += 4;
                } else if (!strchr("\"\\/bfnrt", *in->s)) return NULL;
            } else if (c < 0x20) return NULL;
            in->s++;
        }
        return NULL;
    }
    {
        const char *p = in->s;
        size_t raw_len, dec_len = 0;
        char *buf;
        while (p < in->end && *p != '"') {
            if (*p == '\\') {
                if (++p >= in->end) return NULL;
            }
            p++;
        }
        if (p >= in->end) return NULL;
        p++;
        raw_len = (size_t)(p - open);
        /* Decoded UTF-8 is always <= raw_len - 2 bytes. */
        buf = (char *)malloc(raw_len);
        if (!buf) return NULL;
        if (!mpj_decode_str(open, raw_len, buf, raw_len, &dec_len) || dec_len >= raw_len) {
            free(buf);
            return NULL;
        }
        in->s = p;
        if (out_len) *out_len = dec_len;
        return buf;
    }
}

static mpj *mpj_value(mpj_in *in);

static mpj *mpj_container(mpj_in *in, int obj)
{
    mpj *v = mpj_new(obj ? MPJ_OBJ : MPJ_ARR);
    char close = obj ? '}' : ']';
    if (!v) return NULL;
    if (++in->depth > in->max_depth) { mpj_free(v); return NULL; }
    in->s++;
    mpj_in_ws(in);
    if (in->s < in->end && *in->s == close) { in->s++; in->depth--; return v; }
    for (;;) {
        char *key = NULL;
        size_t klen = 0;
        mpj *item;
        mpj_in_ws(in);
        if (obj) {
            key = mpj_strtok(in, &klen);
            if (!key) break;
            mpj_in_ws(in);
            if (in->s >= in->end || *in->s != ':') { free(key); break; }
            in->s++;
        }
        item = mpj_value(in);
        if (!item || !mpj_grow(v)) { free(key); mpj_free(item); break; }
        if (obj) {
            v->keys[v->n] = key;
            v->klens[v->n] = klen;
        }
        v->items[v->n++] = item;
        mpj_in_ws(in);
        if (in->s < in->end && *in->s == ',') { in->s++; continue; }
        if (in->s < in->end && *in->s == close) { in->s++; in->depth--; return v; }
        break;
    }
    mpj_free(v);
    return NULL;
}

static mpj *mpj_value(mpj_in *in)
{
    mpj_in_ws(in);
    if (in->s >= in->end) return NULL;
    switch (*in->s) {
    case '{': return mpj_container(in, 1);
    case '[': return mpj_container(in, 0);
    case '"': {
        mpj *v = mpj_new(MPJ_STR);
        if (!v) return NULL;
        v->text = mpj_strtok(in, &v->len);
        if (!v->text) { free(v); return NULL; }
        return v;
    }
    case 't': case 'f': case 'n': {
        static const char *words[] = { "true", "false", "null" };
        int k;
        for (k = 0; k < 3; k++) {
            size_t wl = strlen(words[k]);
            if ((size_t)(in->end - in->s) >= wl && !memcmp(in->s, words[k], wl)) {
                mpj *v = mpj_new(k == 2 ? MPJ_NULL : MPJ_BOOL);
                if (!v) return NULL;
                v->b = (k == 0);
                in->s += wl;
                return v;
            }
        }
        return NULL;
    }
    default: {
        const char *start = in->s;
        size_t nlen;
        mpj *v;
        if (*in->s == '-') in->s++;
        if (in->s >= in->end || !(*in->s >= '0' && *in->s <= '9')) return NULL;
        while (in->s < in->end && ((*in->s >= '0' && *in->s <= '9') || *in->s == '.' || *in->s == 'e' ||
                                   *in->s == 'E' || *in->s == '+' || *in->s == '-')) in->s++;
        v = mpj_new(MPJ_NUM);
        if (!v) return NULL;
        nlen = (size_t)(in->s - start);
        v->text = sh_textn(start, nlen);
        if (!v->text) { free(v); return NULL; }
        v->len = nlen;
        return v;
    }
    }
}

static mpj *mpj_parse_impl(const char *s, size_t len, unsigned max_depth, int decode)
{
    mpj_in in;
    mpj *v;
    if (!s) return NULL;
    in.s = s;
    in.end = s + len;
    in.depth = 0;
    in.max_depth = max_depth ? max_depth : MPJ_MAX_DEPTH;
    in.decode = decode;
    v = mpj_value(&in);
    if (!v) return NULL;
    mpj_in_ws(&in);
    if (in.s != in.end) { mpj_free(v); return NULL; }
    return v;
}

mpj *mpj_parse(const char *s, size_t len) { return mpj_parse_impl(s, len, MPJ_MAX_DEPTH, 0); }

mpj *mpj_parse_decoded(const char *s, size_t len, unsigned max_depth)
{
    return mpj_parse_impl(s, len, max_depth, 1);
}

mpj *mpj_clone(const mpj *v)
{
    mpj *c;
    int i;
    if (!v) return NULL;
    c = mpj_new(v->type);
    if (!c) return NULL;
    c->b = v->b;
    if (v->text) {
        c->text = sh_textn(v->text, v->len);
        if (!c->text) { mpj_free(c); return NULL; }
        c->len = v->len;
    }
    for (i = 0; i < v->n; i++) {
        mpj *item = mpj_clone(v->items[i]);
        if (!item || !mpj_grow(c)) { mpj_free(item); mpj_free(c); return NULL; }
        if (v->type == MPJ_OBJ) {
            size_t klen = v->klens ? v->klens[i] : strlen(v->keys[i]);
            c->keys[c->n] = sh_textn(v->keys[i], klen);
            if (!c->keys[c->n]) { mpj_free(item); mpj_free(c); return NULL; }
            c->klens[c->n] = klen;
        }
        c->items[c->n++] = item;
    }
    return c;
}

/* ------------------------------------------------------------------ raw serializer */

static void mpj_emit(sh_text_buf *o, const mpj *v)
{
    int i;
    switch (v->type) {
    case MPJ_NULL: sh_text_append(o, "null", 4); break;
    case MPJ_BOOL: if (v->b) sh_text_append(o, "true", 4); else sh_text_append(o, "false", 5); break;
    case MPJ_NUM: sh_text_append(o, v->text, v->len); break;
    case MPJ_STR: sh_text_append(o, "\"", 1); sh_text_append(o, v->text, v->len); sh_text_append(o, "\"", 1); break;
    case MPJ_ARR:
    case MPJ_OBJ:
        sh_text_append(o, v->type == MPJ_OBJ ? "{" : "[", 1);
        for (i = 0; i < v->n; i++) {
            if (i) sh_text_append(o, ",", 1);
            if (v->type == MPJ_OBJ) {
                size_t klen = v->klens ? v->klens[i] : strlen(v->keys[i]);
                sh_text_append(o, "\"", 1);
                sh_text_append(o, v->keys[i], klen);
                sh_text_append(o, "\":", 2);
            }
            mpj_emit(o, v->items[i]);
        }
        sh_text_append(o, v->type == MPJ_OBJ ? "}" : "]", 1);
        break;
    }
}

char *mpj_dump(const mpj *v, size_t *len)
{
    sh_text_buf o;
    memset(&o, 0, sizeof o);
    if (len) *len = 0;
    if (!v) return NULL;
    mpj_emit(&o, v);
    if (o.oom || !o.p) { free(o.p); return NULL; }
    if (len) *len = o.n;
    return o.p;
}

/* ------------------------------------------------------------------ canonical serializer */

int mpj_is_plain_int(const char *s, size_t n)
{
    size_t i = 0, digits;
    if (!s) return 0;
    if (i < n && s[i] == '-') i++;
    digits = n - i;
    if (digits == 0 || digits > 15) return 0;
    if (s[i] == '0' && digits != 1) return 0;
    for (; i < n; i++) if (s[i] < '0' || s[i] > '9') return 0;
    return 1;
}

int mpj_is_plain_decimal(const char *s, size_t n)
{
    size_t dot = 0, frac;
    if (!s) return 0;
    while (dot < n && s[dot] != '.') dot++;
    if (dot == 0 || dot >= n) return 0;
    if (!mpj_is_plain_int(s, dot)) return 0;
    frac = n - dot - 1;
    if (frac == 0 || frac > 17) return 0;
    for (dot++; dot < n; dot++) if (s[dot] < '0' || s[dot] > '9') return 0;
    return 1;
}

static void mpj_emit_quoted(sh_text_buf *o, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    size_t i, run = 0;
    sh_text_append(o, "\"", 1);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        const char *esc = NULL;
        char u[7];
        if (c == '"') esc = "\\\"";
        else if (c == '\\') esc = "\\\\";
        else if (c == '\b') esc = "\\b";
        else if (c == '\f') esc = "\\f";
        else if (c == '\n') esc = "\\n";
        else if (c == '\r') esc = "\\r";
        else if (c == '\t') esc = "\\t";
        else if (c < 0x20) {
            u[0] = '\\'; u[1] = 'u'; u[2] = '0'; u[3] = '0';
            u[4] = hex[c >> 4]; u[5] = hex[c & 15]; u[6] = 0;
            esc = u;
        }
        if (esc) {
            if (run) sh_text_append(o, s + i - run, run);
            run = 0;
            sh_text_append(o, esc, strlen(esc));
        } else {
            run++;
        }
    }
    if (run) sh_text_append(o, s + n - run, run);
    sh_text_append(o, "\"", 1);
}

static int mpj_key_cmp(void *ctx, const void *a, const void *b)
{
    const mpj *o = (const mpj *)ctx;
    int x = *(const int *)a, y = *(const int *)b;
    size_t nx = o->klens ? o->klens[x] : strlen(o->keys[x]);
    size_t ny = o->klens ? o->klens[y] : strlen(o->keys[y]);
    int c = memcmp(o->keys[x], o->keys[y], nx < ny ? nx : ny);
    if (c) return c;
    return nx < ny ? -1 : nx > ny ? 1 : 0;
}

static int mpj_emit_canon(sh_text_buf *o, const mpj *v, char *bad_num, size_t bad_cap)
{
    int i;
    switch (v->type) {
    case MPJ_NULL: sh_text_append(o, "null", 4); return 1;
    case MPJ_BOOL: sh_text_append(o, v->b ? "true" : "false", v->b ? 4 : 5); return 1;
    case MPJ_STR: mpj_emit_quoted(o, v->text ? v->text : "", v->len); return 1;
    case MPJ_NUM:
        if (!mpj_is_plain_int(v->text, v->len) && !mpj_is_plain_decimal(v->text, v->len)) {
            if (bad_num && bad_cap) {
                size_t copy = v->len < bad_cap - 1 ? v->len : bad_cap - 1;
                if (v->text && copy) memcpy(bad_num, v->text, copy);
                bad_num[copy] = 0;
            }
            return 0;
        }
        if (v->len == 2 && v->text[0] == '-' && v->text[1] == '0') sh_text_append(o, "0", 1);
        else sh_text_append(o, v->text, v->len);
        return 1;
    case MPJ_ARR:
        sh_text_append(o, "[", 1);
        for (i = 0; i < v->n; i++) {
            if (i) sh_text_append(o, ",", 1);
            if (!mpj_emit_canon(o, v->items[i], bad_num, bad_cap)) return 0;
        }
        sh_text_append(o, "]", 1);
        return 1;
    case MPJ_OBJ: {
        int *order = (int *)malloc(sizeof(int) * (size_t)(v->n ? v->n : 1));
        if (!order) { o->oom = 1; return 0; }
        for (i = 0; i < v->n; i++) order[i] = i;
        qsort_s(order, (size_t)v->n, sizeof(int), mpj_key_cmp, (void *)v);
        sh_text_append(o, "{", 1);
        for (i = 0; i < v->n; i++) {
            int idx = order[i];
            size_t klen = v->klens ? v->klens[idx] : strlen(v->keys[idx]);
            if (i) sh_text_append(o, ",", 1);
            mpj_emit_quoted(o, v->keys[idx], klen);
            sh_text_append(o, ":", 1);
            if (!mpj_emit_canon(o, v->items[idx], bad_num, bad_cap)) { free(order); return 0; }
        }
        sh_text_append(o, "}", 1);
        free(order);
        return 1;
    }
    }
    return 0;
}

char *mpj_dump_canonical(const mpj *v, size_t *len, char *bad_num, size_t bad_cap)
{
    sh_text_buf o;
    memset(&o, 0, sizeof o);
    if (len) *len = 0;
    if (bad_num && bad_cap) bad_num[0] = 0;
    if (!v) return NULL;
    if (!mpj_emit_canon(&o, v, bad_num, bad_cap) || o.oom || !o.p) { free(o.p); return NULL; }
    if (len) *len = o.n;
    return o.p;
}

/* ------------------------------------------------------------------ streaming span cursor */

const char *mpj_ws(const char *p, const char *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    return p;
}

const char *mpj_skip_string(const char *p, const char *e)
{
    for (++p; p < e && *p != '"'; ++p) if (*p == '\\') ++p;
    return p < e ? p + 1 : e;
}

const char *mpj_skip_value(const char *p, const char *e)
{
    int depth = 0;
    p = mpj_ws(p, e);
    if (p >= e) return e;
    if (*p == '"') return mpj_skip_string(p, e);
    if (*p != '{' && *p != '[') {
        while (p < e && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' &&
               *p != '\n' && *p != '\r') ++p;
        return p;
    }
    while (p < e) {
        if (*p == '"') { p = mpj_skip_string(p, e); continue; }
        if (*p == '{' || *p == '[') ++depth;
        else if ((*p == '}' || *p == ']') && --depth == 0) return p + 1;
        ++p;
    }
    return e;
}

int mpj_enter(mpj_cursor *c, char open)
{
    c->p = mpj_ws(c->p, c->e);
    if (c->p >= c->e || *c->p != open) return 0;
    ++c->p;
    return 1;
}

int mpj_next(mpj_cursor *c, char close)
{
    c->p = mpj_ws(c->p, c->e);
    if (c->p < c->e && *c->p == ',') c->p = mpj_ws(c->p + 1, c->e);
    if (c->p >= c->e) return 0;
    if (*c->p == close) { ++c->p; return 0; }
    return 1;
}

int mpj_member(mpj_cursor *c, char *key, size_t cap, const char **v, const char **ve)
{
    const char *ks = c->p, *ke;
    size_t n = 0;
    if (ks >= c->e || *ks != '"') return 0;
    ke = mpj_skip_string(ks, c->e);
    if (!mpj_decode_str(ks, (size_t)(ke - ks), key, cap, &n) || n >= cap) {
        if (key && cap) key[0] = 0;
    }
    c->p = mpj_ws(ke, c->e);
    if (c->p >= c->e || *c->p != ':') return 0;
    c->p = mpj_ws(c->p + 1, c->e);
    *v = c->p;
    *ve = mpj_skip_value(c->p, c->e);
    c->p = *ve;
    return 1;
}

int mpj_parse_num(const char *v, const char *ve, double *out)
{
    char buf[64];
    size_t n = (size_t)(ve - v);
    char *end;
    if (!n || n >= sizeof buf || !((*v >= '0' && *v <= '9') || *v == '-')) return 0;
    memcpy(buf, v, n);
    buf[n] = 0;
    *out = strtod(buf, &end);
    return end == buf + n;
}
