/* modbundle.c -- see modbundle.h. Mod descriptor, tree walk, hashes, logical
 * names, decl needs, validation and the canonical bundle manifest. */
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <shlobj.h>
#pragma comment(lib, "shell32.lib")   /* SHGetKnownFolderPath */
#pragma comment(lib, "ole32.lib")     /* CoTaskMemFree */

#include "../common/profile_dir.h"
#include "modbundle.h"
#include "clip_events.h"
#include "attach_tags.h"
#include "hands_subweb.h"
#include "modprog.h"    /* SH_MODPROG_CONTAINER: the render programs the product derives */
#include "modlook.h"    /* sh_look_compile: the Graphics SDK's looks, checked and scanned as the engine reads them */
#include "modsalt.h"
#include "modauthor.h"  /* the mod folder an author writes and the engine names it stands for */
#include "strkeys.h"   /* string edits: keys the game or the product defines */
#include "companion.h"
#include "mp_json.h"
#include "plain_reason.h"
#include "config_json.h"
#include "decl_text.h"
#include "decl_tree.h"
#include "json_pretty.h"
#include "backend_log.h"
#include "sha256.h"
#include "script/script_sdk.h"    /* the libraries a script may require without carrying them */
#include "script/script_node.h"   /* the Script node row: its reserved paths, which mods get it */
#include "store_lock.h"
#include "text.h"

#define MB_ANY_SIZE ((size_t)-1)   /* a read of a whole file, of any size */

#define MB_JSON_DEPTH   32u
#define MB_SCAN_DEPTH   128
#define MB_READ_CHUNK   (1u << 20)

/* ------------------------------------------------------------ SHA-256 ---- */

void sh_mb_sha256_hex(const void *data, size_t len, char out[SH_MB_HASH_HEX + 1])
{
    sh_sha256 s;
    BCRYPT_HASH_HANDLE hash = NULL;
    if (len >= 64 && len <= ULONG_MAX &&
        BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, NULL, 0, NULL, 0, 0) >= 0) {
        unsigned char digest[32];
        int ok = BCryptHashData(hash, (PUCHAR)data, (ULONG)len, 0) >= 0 &&
                 BCryptFinishHash(hash, digest, sizeof digest, 0) >= 0;
        BCryptDestroyHash(hash);
        if (ok) {
            static const char hex[] = "0123456789abcdef";
            for (size_t i = 0; i < sizeof digest; i++) {
                out[2 * i] = hex[digest[i] >> 4];
                out[2 * i + 1] = hex[digest[i] & 15];
            }
            out[SH_MB_HASH_HEX] = 0;
            return;
        }
    }
    sh_sha256_init(&s);
    sh_sha256_update(&s, data, len);
    sh_sha256_hex(&s, out, SH_MB_HASH_HEX);
}

/* ------------------------------------------------------------- buffers ---- */

typedef struct mb_buf {
    char *p;
    size_t n, cap;
    int oom;
} mb_buf;

static void mb_put(mb_buf *b, const char *s, size_t n)
{
    if (b->oom) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        char *grown;
        while (b->n + n + 1 > cap) cap *= 2;
        grown = (char *)realloc(b->p, cap);
        if (!grown) { b->oom = 1; return; }
        b->p = grown;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static void mb_puts(mb_buf *b, const char *s) { mb_put(b, s, strlen(s)); }

/* A JSON string in the canonical spelling (JSON.stringify's). */
static void mb_put_jstr(mb_buf *b, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    size_t i, run = 0;
    mb_put(b, "\"", 1);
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
            if (run) mb_put(b, s + i - run, run);
            run = 0;
            mb_puts(b, esc);
        } else {
            run++;
        }
    }
    if (run) mb_put(b, s + n - run, run);
    mb_put(b, "\"", 1);
}

static void mb_put_jcstr(mb_buf *b, const char *s) { mb_put_jstr(b, s, strlen(s)); }

static void mb_put_u64(mb_buf *b, unsigned long long v)
{
    char t[32];
    _snprintf_s(t, sizeof t, _TRUNCATE, "%llu", v);
    mb_puts(b, t);
}

static char *mb_strndup(const char *s, size_t n)
{
    char *p = (char *)malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static char *mb_strdup(const char *s) { return s ? mb_strndup(s, strlen(s)) : NULL; }

static void mb_lower(char *s)
{
    for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
}

static int mb_ieq_n(const char *a, size_t an, const char *b)
{
    size_t bn = strlen(b), i;
    if (an != bn) return 0;
    for (i = 0; i < an; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
    }
    return 1;
}

static int mb_iends(const char *s, size_t n, const char *suffix)
{
    size_t m = strlen(suffix);
    return n >= m && mb_ieq_n(s + n - m, m, suffix);
}

static int mb_starts(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static int mb_ends(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && memcmp(s + n - m, suffix, m) == 0;
}

/* --------------------------------------------------- wide path helpers ---- */

char *sh_mb_utf8(const wchar_t *wide)
{
    int n;
    char *out;
    if (!wide) return NULL;
    n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    out = (char *)malloc((size_t)n);
    if (!out) return NULL;
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, out, n, NULL, NULL) != n) {
        free(out);
        return NULL;
    }
    return out;
}

wchar_t *sh_mb_wpath(const char *utf8)
{
    int n;
    wchar_t *raw, *full, *out;
    DWORD need;
    size_t len;
    if (!utf8 || !utf8[0]) return NULL;
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (n <= 0) return NULL;
    raw = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)n);
    if (!raw) return NULL;
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, raw, n);
    for (wchar_t *p = raw; *p; p++) if (*p == L'/') *p = L'\\';
    if (wcsncmp(raw, L"\\\\?\\", 4) == 0) return raw;
    need = GetFullPathNameW(raw, 0, NULL, NULL);
    if (!need) { free(raw); return NULL; }
    full = (wchar_t *)malloc(sizeof(wchar_t) * need);
    if (!full || !GetFullPathNameW(raw, need, full, NULL)) { free(raw); free(full); return NULL; }
    free(raw);
    len = wcslen(full);
    out = (wchar_t *)malloc(sizeof(wchar_t) * (len + 8));
    if (!out) { free(full); return NULL; }
    if (full[0] == L'\\' && full[1] == L'\\') {
        wcscpy_s(out, len + 8, L"\\\\?\\UNC\\");
        wcscat_s(out, len + 8, full + 2);
    } else {
        wcscpy_s(out, len + 8, L"\\\\?\\");
        wcscat_s(out, len + 8, full);
    }
    free(full);
    return out;
}

const char *sh_mb_user_root(void)
{
    static char *volatile root;
    PWSTR known = NULL;
    char *made;
    if (root) return root;
    known = sh_profile_dir();
    if (!known) return NULL;
    made = sh_mb_utf8(known);
    CoTaskMemFree(known);
    if (!made) return NULL;
    /* The first thread to resolve it keeps its copy; a later one frees its own. */
    if (InterlockedCompareExchangePointer((void *volatile *)&root, made, NULL) != NULL) free(made);
    return root;
}

static wchar_t *mb_wjoin(const wchar_t *dir, const wchar_t *name)
{
    size_t a = wcslen(dir), b = wcslen(name);
    wchar_t *p = (wchar_t *)malloc(sizeof(wchar_t) * (a + b + 2));
    if (!p) return NULL;
    memcpy(p, dir, sizeof(wchar_t) * a);
    p[a] = L'\\';
    memcpy(p + a + 1, name, sizeof(wchar_t) * (b + 1));
    return p;
}

static unsigned char *mb_read_wfile(const wchar_t *path, size_t max, size_t *out_len)
{
    HANDLE h;
    LARGE_INTEGER size;
    unsigned char *buf;
    DWORD got;
    size_t done = 0;
    if (out_len) *out_len = 0;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || (unsigned long long)size.QuadPart > max) {
        CloseHandle(h);
        return NULL;
    }
    buf = (unsigned char *)malloc((size_t)size.QuadPart + 1);
    if (!buf) { CloseHandle(h); return NULL; }
    while (done < (size_t)size.QuadPart) {
        DWORD want = (DWORD)(((size_t)size.QuadPart - done) > MB_READ_CHUNK ? MB_READ_CHUNK
                                                                            : ((size_t)size.QuadPart - done));
        if (!ReadFile(h, buf + done, want, &got, NULL) || got == 0) break;
        done += got;
    }
    CloseHandle(h);
    if (done != (size_t)size.QuadPart) { free(buf); return NULL; }
    buf[done] = 0;
    if (out_len) *out_len = done;
    return buf;
}

unsigned char *sh_mb_read_file(const char *path, size_t max, size_t *out_len)
{
    wchar_t *w = sh_mb_wpath(path);
    unsigned char *r;
    if (out_len) *out_len = 0;
    if (!w) return NULL;
    r = mb_read_wfile(w, max, out_len);
    free(w);
    return r;
}

/* The namespaces a binary spells: every mods/<salt>/ in its bytes (a chunk's last 13 bytes are kept for the next). */
typedef struct mb_spell { const char *own; char found[SH_MB_ID_MAX + 1]; unsigned char tail[13]; size_t ntail; } mb_spell;

static int mb_spell_salt_char(unsigned char c, int first) { return (c >= 'a' && c <= 'z') || (!first && c >= '0' && c <= '9'); }

static void mb_spell_at(mb_spell *sp, const unsigned char *p, size_t n, size_t limit)
{
    size_t i, k;
    for (i = 0; i + 14 <= n && i < limit; ++i) {
        if (memcmp(p + i, "mods/", 5) || p[i + 13] != '/') continue;
        for (k = 0; k < 8 && mb_spell_salt_char(p[i + 5 + k], k == 0); ++k) {}
        if (k < 8) continue;
        /* a namespace other than the mod's own wins: it is the one serving has to map */
        if (!sp->found[0] || (sp->own && !strncmp(sp->found, sp->own, 8) && strncmp((const char *)p + i + 5, sp->own, 8))) {
            memcpy(sp->found, p + i + 5, 8);
            sp->found[8] = 0;
        }
    }
}

static void mb_spell_feed(mb_spell *sp, const unsigned char *buf, size_t got)
{
    unsigned char win[26];
    size_t head = got < 13 ? got : 13;
    if (sp->ntail) {
        memcpy(win, sp->tail, sp->ntail);
        memcpy(win + sp->ntail, buf, head);
        mb_spell_at(sp, win, sp->ntail + head, sp->ntail);
    }
    mb_spell_at(sp, buf, got, got);
    if (got >= 13) { memcpy(sp->tail, buf + got - 13, 13); sp->ntail = 13; }
    else {
        size_t keep = sp->ntail + got > 13 ? 13 - got : sp->ntail;
        memmove(sp->tail, sp->tail + sp->ntail - keep, keep);
        memcpy(sp->tail + keep, buf, got);
        sp->ntail = keep + got;
    }
}

/* A file's first bytes, kept beside its hash for the stock match (SH_MB_STOCK_HEAD). */
typedef struct mb_head { unsigned char bytes[SH_MB_STOCK_HEAD]; size_t len; } mb_head;

static void mb_head_feed(mb_head *hd, const unsigned char *p, size_t n)
{
    size_t room = sizeof hd->bytes - hd->len;
    if (n > room) n = room;
    memcpy(hd->bytes + hd->len, p, n);
    hd->len += n;
}

static int mb_hash_wfile_spell(const wchar_t *path, unsigned long long *size, char out[SH_MB_HASH_HEX + 1], mb_spell *sp,
                               mb_head *hd);

/* The file cache's records (see "the file cache" below). */
typedef struct mb_fact {
    char *path;
    unsigned long long size, mtime;
    char sha[SH_MB_HASH_HEX + 1];
    char kind;                      /* 'b', 'k', 'd' */
    char spell[SH_MB_ID_MAX + 1];   /* what a scan of this file alone finds: "" no namespace, else the one it spells */
    unsigned char head[SH_MB_STOCK_HEAD];
    unsigned head_len;
    int needs_known;                /* a binary: its N lines are recorded (a model's materials; none for any other) */
    sh_mb_need *needs;
    size_t need_count;
    char **events, **notes, **warns;
    size_t event_count, note_count, warn_count;
    char *skeleton;                 /* NULL when not read */
    int live;                       /* this build matched or made it: it is saved */
} mb_fact;

typedef struct mb_time { char *path; unsigned long long size, mtime; } mb_time;

typedef struct mb_cache {
    mb_fact *v;                     /* sorted by path once loaded; new ones appended after `sorted` */
    size_t n, cap, sorted;
    mb_time *times;                 /* the folder's files as the tree hash saw them, by lower-case path */
    size_t ntimes;
    mb_fact **of;                   /* per file of the build, in the order mb_check_files sorts them */
    unsigned char *hit;             /* per file: 1 when its fact was read from the cache */
    size_t nof;
    char keys[SH_MB_HASH_HEX + 1];  /* the own-string-keys hash the decl facts were made under */
    char prev[160];                 /* the P line as loaded ("" for none) */
    wchar_t *root;                  /* the folder the build read: the only one the cache is saved in */
    int dirty;
    unsigned hits, misses;
} mb_cache;

static int mb_fact_needs(mb_fact *x, const sh_mb_file *f, size_t from);
static int mb_write_wfile(const wchar_t *path, const void *data, size_t len);

static int mb_hash_wfile(const wchar_t *path, unsigned long long *size, char out[SH_MB_HASH_HEX + 1])
{
    return mb_hash_wfile_spell(path, size, out, NULL, NULL);
}

static int mb_hash_wfile_spell(const wchar_t *path, unsigned long long *size, char out[SH_MB_HASH_HEX + 1], mb_spell *sp,
                               mb_head *hd)
{
    HANDLE h;
    unsigned char *buf;
    DWORD got;
    sh_sha256 s;
    unsigned long long total = 0;
    int ok = 1;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                    FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    buf = (unsigned char *)malloc(MB_READ_CHUNK);
    if (!buf) { CloseHandle(h); return 0; }
    sh_sha256_init(&s);
    for (;;) {
        if (!ReadFile(h, buf, MB_READ_CHUNK, &got, NULL)) { ok = 0; break; }
        if (got == 0) break;
        sh_sha256_update(&s, buf, got);
        if (sp) mb_spell_feed(sp, buf, got);
        if (hd) mb_head_feed(hd, buf, got);
        total += got;
    }
    free(buf);
    CloseHandle(h);
    if (!ok) return 0;
    sh_sha256_hex(&s, out, SH_MB_HASH_HEX);
    if (size) *size = total;
    return 1;
}

int sh_mb_sha256_file(const char *path, unsigned long long *size, char out[SH_MB_HASH_HEX + 1])
{
    wchar_t *w = sh_mb_wpath(path);
    int ok;
    if (!w) return 0;
    ok = mb_hash_wfile(w, size, out);
    free(w);
    return ok;
}

/* ----------------------------------------------------------- JSON tree ---- */
/* Strings are decoded to UTF-8 bytes; numbers keep their text. Input is
 * validated strictly (config_json) before it reaches this parser. */

enum { MBJ_NULL, MBJ_BOOL, MBJ_NUM, MBJ_STR, MBJ_ARR, MBJ_OBJ };

typedef struct mbj {
    int t;
    int b;
    char *s;               /* STR bytes (NUL-terminated, may hold NUL) or NUM text */
    size_t n;
    struct mbj **items;
    char **keys;
    size_t *klen;
    size_t count, cap;
} mbj;

typedef struct mbj_parser {
    const char *p, *end;
    unsigned depth;
    int failed;
} mbj_parser;

static void mbj_free(mbj *v)
{
    size_t i;
    if (!v) return;
    for (i = 0; i < v->count; i++) {
        mbj_free(v->items[i]);
        if (v->keys) free(v->keys[i]);
    }
    free(v->items);
    free(v->keys);
    free(v->klen);
    free(v->s);
    free(v);
}

static void mbj_ws(mbj_parser *ps)
{
    while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\r' || *ps->p == '\n')) ps->p++;
}

static int mbj_hex4(const char *p, unsigned *out)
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

static int mbj_string(mbj_parser *ps, char **out, size_t *out_len)
{
    mb_buf b = {0};
    if (ps->p >= ps->end || *ps->p != '"') return 0;
    ps->p++;
    while (ps->p < ps->end && *ps->p != '"') {
        if (*ps->p == '\\') {
            char c;
            if (ps->p + 1 >= ps->end) goto fail;
            c = ps->p[1];
            ps->p += 2;
            if (c == 'u') {
                unsigned cp, lo;
                char u[4];
                size_t k = 0;
                if (ps->end - ps->p < 4 || !mbj_hex4(ps->p, &cp)) goto fail;
                ps->p += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (ps->end - ps->p < 6 || ps->p[0] != '\\' || ps->p[1] != 'u' ||
                        !mbj_hex4(ps->p + 2, &lo) || lo < 0xDC00 || lo > 0xDFFF) goto fail;
                    ps->p += 6;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    goto fail;   /* a lone surrogate has no UTF-8 spelling */
                }
                if (cp < 0x80) u[k++] = (char)cp;
                else if (cp < 0x800) { u[k++] = (char)(0xC0 | (cp >> 6)); u[k++] = (char)(0x80 | (cp & 63)); }
                else if (cp < 0x10000) {
                    u[k++] = (char)(0xE0 | (cp >> 12)); u[k++] = (char)(0x80 | ((cp >> 6) & 63));
                    u[k++] = (char)(0x80 | (cp & 63));
                } else {
                    u[k++] = (char)(0xF0 | (cp >> 18)); u[k++] = (char)(0x80 | ((cp >> 12) & 63));
                    u[k++] = (char)(0x80 | ((cp >> 6) & 63)); u[k++] = (char)(0x80 | (cp & 63));
                }
                mb_put(&b, u, k);
            } else {
                char d;
                switch (c) {
                case '"': d = '"'; break;
                case '\\': d = '\\'; break;
                case '/': d = '/'; break;
                case 'b': d = '\b'; break;
                case 'f': d = '\f'; break;
                case 'n': d = '\n'; break;
                case 'r': d = '\r'; break;
                case 't': d = '\t'; break;
                default: goto fail;
                }
                mb_put(&b, &d, 1);
            }
        } else {
            const char *start = ps->p;
            while (ps->p < ps->end && *ps->p != '"' && *ps->p != '\\') ps->p++;
            mb_put(&b, start, (size_t)(ps->p - start));
        }
    }
    if (ps->p >= ps->end || b.oom) goto fail;
    ps->p++;
    if (!b.p) { b.p = (char *)calloc(1, 1); if (!b.p) return 0; }
    *out = b.p;
    *out_len = b.n;
    return 1;
fail:
    free(b.p);
    return 0;
}

static int mbj_push(mbj *v, mbj *item, char *key, size_t klen)
{
    if (v->count == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 8;
        mbj **items = (mbj **)realloc(v->items, sizeof(mbj *) * cap);
        if (!items) return 0;
        v->items = items;
        if (v->t == MBJ_OBJ) {
            char **keys = (char **)realloc(v->keys, sizeof(char *) * cap);
            size_t *kl;
            if (!keys) return 0;
            v->keys = keys;
            kl = (size_t *)realloc(v->klen, sizeof(size_t) * cap);
            if (!kl) return 0;
            v->klen = kl;
        }
        v->cap = cap;
    }
    v->items[v->count] = item;
    if (v->t == MBJ_OBJ) { v->keys[v->count] = key; v->klen[v->count] = klen; }
    v->count++;
    return 1;
}

static mbj *mbj_value(mbj_parser *ps)
{
    mbj *v;
    mbj_ws(ps);
    if (ps->p >= ps->end) return NULL;
    v = (mbj *)calloc(1, sizeof *v);
    if (!v) return NULL;
    switch (*ps->p) {
    case '{':
    case '[': {
        int obj = *ps->p == '{';
        char close = obj ? '}' : ']';
        v->t = obj ? MBJ_OBJ : MBJ_ARR;
        if (++ps->depth > MB_JSON_DEPTH) goto fail;
        ps->p++;
        mbj_ws(ps);
        if (ps->p < ps->end && *ps->p == close) { ps->p++; ps->depth--; return v; }
        for (;;) {
            char *key = NULL;
            size_t klen = 0;
            mbj *item;
            if (obj) {
                mbj_ws(ps);
                if (!mbj_string(ps, &key, &klen)) goto fail;
                mbj_ws(ps);
                if (ps->p >= ps->end || *ps->p != ':') { free(key); goto fail; }
                ps->p++;
            }
            item = mbj_value(ps);
            if (!item || !mbj_push(v, item, key, klen)) { mbj_free(item); free(key); goto fail; }
            mbj_ws(ps);
            if (ps->p < ps->end && *ps->p == ',') { ps->p++; continue; }
            if (ps->p < ps->end && *ps->p == close) { ps->p++; break; }
            goto fail;
        }
        ps->depth--;
        return v;
    }
    case '"':
        v->t = MBJ_STR;
        if (!mbj_string(ps, &v->s, &v->n)) goto fail;
        return v;
    case 't':
        if (ps->end - ps->p < 4 || memcmp(ps->p, "true", 4)) goto fail;
        v->t = MBJ_BOOL; v->b = 1; ps->p += 4;
        return v;
    case 'f':
        if (ps->end - ps->p < 5 || memcmp(ps->p, "false", 5)) goto fail;
        v->t = MBJ_BOOL; ps->p += 5;
        return v;
    case 'n':
        if (ps->end - ps->p < 4 || memcmp(ps->p, "null", 4)) goto fail;
        v->t = MBJ_NULL; ps->p += 4;
        return v;
    default: {
        const char *start = ps->p;
        while (ps->p < ps->end && (strchr("+-.eE", *ps->p) || (*ps->p >= '0' && *ps->p <= '9'))) ps->p++;
        if (ps->p == start) goto fail;
        v->t = MBJ_NUM;
        v->s = mb_strndup(start, (size_t)(ps->p - start));
        v->n = (size_t)(ps->p - start);
        if (!v->s) goto fail;
        return v;
    }
    }
fail:
    mbj_free(v);
    return NULL;
}

/* Strict validation (UTF-8, duplicate keys, syntax) then the tree. */
static int mb_cause(char **cause, const char *fmt, ...);

static mbj *mbj_parse(const char *text, size_t len, char **cause)
{
    sh_json_kind kind;
    sh_json_error err = {0};
    mbj_parser ps;
    mbj *v;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF) { text += 3; len -= 3; }
    if (!sh_json_validate_ex(text, len, MB_JSON_DEPTH, &kind, &err)) {
        mb_cause(cause, "invalid JSON at byte %zu: %s", err.offset, err.reason ? err.reason : "syntax error");
        return NULL;
    }
    ps.p = text; ps.end = text + len; ps.depth = 0; ps.failed = 0;
    v = mbj_value(&ps);
    if (v) mbj_ws(&ps);
    if (!v || ps.p != ps.end) {
        mbj_free(v);
        mb_cause(cause, "JSON could not be read (strings must be valid Unicode)");
        return NULL;
    }
    return v;
}

static mbj *mbj_get(const mbj *o, const char *key)
{
    size_t i, n = strlen(key);
    if (!o || o->t != MBJ_OBJ) return NULL;
    for (i = 0; i < o->count; i++)
        if (o->klen[i] == n && memcmp(o->keys[i], key, n) == 0) return o->items[i];
    return NULL;
}

/* A plain integer -?(0|[1-9][0-9]*) of at most 15 digits (exact in a double). */
static int mb_plain_integer(const char *s, size_t n)
{
    size_t i = 0, digits;
    if (i < n && s[i] == '-') i++;
    digits = n - i;
    if (digits == 0 || digits > 15) return 0;
    if (s[i] == '0' && digits != 1) return 0;
    for (; i < n; i++) if (s[i] < '0' || s[i] > '9') return 0;
    return 1;
}

/* A plain integer followed by a point and 1 to 17 fraction digits, with no exponent: the canonical spelling
 * of a fixed decimal such as the owner-local transforms in a companions block. The digits are kept verbatim
 * so the canonical text, and the bundle hash, never depend on float formatting. */
static int mb_plain_decimal(const char *s, size_t n)
{
    size_t dot = 0, frac;
    while (dot < n && s[dot] != '.') dot++;
    if (dot == 0 || dot >= n) return 0;
    if (!mb_plain_integer(s, dot)) return 0;
    frac = n - dot - 1;
    if (frac == 0 || frac > 17) return 0;
    for (dot++; dot < n; dot++) if (s[dot] < '0' || s[dot] > '9') return 0;
    return 1;
}

/* qsort_s comparator over member indices of the object passed as context. */
static int mb_key_cmp(void *ctx, const void *a, const void *b)
{
    const mbj *o = (const mbj *)ctx;
    size_t x = *(const size_t *)a, y = *(const size_t *)b;
    size_t nx = o->klen[x], ny = o->klen[y];
    int c = memcmp(o->keys[x], o->keys[y], nx < ny ? nx : ny);
    if (c) return c;
    return nx < ny ? -1 : nx > ny ? 1 : 0;
}

/* Canonical text of a value: sorted keys, no whitespace, integer or fixed-decimal numbers kept verbatim. */
static int mbj_canon(const mbj *v, mb_buf *b, char **cause)
{
    size_t i;
    switch (v->t) {
    case MBJ_NULL: mb_puts(b, "null"); return 1;
    case MBJ_BOOL: mb_puts(b, v->b ? "true" : "false"); return 1;
    case MBJ_STR: mb_put_jstr(b, v->s, v->n); return 1;
    case MBJ_NUM:
        if (!mb_plain_integer(v->s, v->n) && !mb_plain_decimal(v->s, v->n)) {
            mb_cause(cause, "number %s is not a plain integer or fixed decimal", v->s);
            return 0;
        }
        mb_puts(b, strcmp(v->s, "-0") == 0 ? "0" : v->s);
        return 1;
    case MBJ_ARR:
        mb_put(b, "[", 1);
        for (i = 0; i < v->count; i++) {
            if (i) mb_put(b, ",", 1);
            if (!mbj_canon(v->items[i], b, cause)) return 0;
        }
        mb_put(b, "]", 1);
        return 1;
    case MBJ_OBJ: {
        size_t *order = (size_t *)malloc(sizeof(size_t) * (v->count ? v->count : 1));
        if (!order) return 0;
        for (i = 0; i < v->count; i++) order[i] = i;
        qsort_s(order, v->count, sizeof(size_t), mb_key_cmp, (void *)v);
        mb_put(b, "{", 1);
        for (i = 0; i < v->count; i++) {
            if (i) mb_put(b, ",", 1);
            mb_put_jstr(b, v->keys[order[i]], v->klen[order[i]]);
            mb_put(b, ":", 1);
            if (!mbj_canon(v->items[order[i]], b, cause)) { free(order); return 0; }
        }
        mb_put(b, "}", 1);
        free(order);
        return 1;
    }
    }
    return 0;
}

/* The type sh_mb_scan_needs reports a sound of DOOM's own named by its event with (compared by address): no file
 * holds it, so it is not a need (mb_need_cb keeps it in the file's events). */
static const char MB_SOUND_EVENT[] = "soundEvent";

/* ------------------------------------------------- decl type spellings ---- */
/* generated/decls/<folder>/ to the engine's type name, from the 13954591 snap_gameresources.index and
 * gameresources.index decl rows (278 folders), sorted by folder for bsearch. `renderparm` carries one
 * renderProg row in the archive; its type is renderParm. */
typedef struct mb_decl_type { const char *folder, *type; } mb_decl_type;
static const mb_decl_type MB_DECL_TYPES[] = {
    {"accolade","accolade"},{"actormodifier","actorModifier"},{"actorpopulation","actorPopulation"},{"advancedscreenviewshake","advancedScreenViewShake"},
    {"aibehavior","aiBehavior"},{"aibehaviorevents","aiBehaviorEvents"},{"aibehaviorvo","aiBehaviorVo"},{"aicomponent_attack","aiComponent_Attack"},
    {"aicomponent_cacodemon","aiComponent_Cacodemon"},{"aicomponent_cyberdemon","aiComponent_Cyberdemon"},{"aicomponent_extendedsense","aiComponent_ExtendedSense"},{"aicomponent_flight","aiComponent_Flight"},
    {"aicomponent_hellknight","aiComponent_Hellknight"},{"aicomponent_jetpack","aiComponent_Jetpack"},{"aicomponent_lasertargeter","aiComponent_LaserTargeter"},{"aicomponent_lostsoul","aiComponent_LostSoul"},
    {"aicomponent_missilebarrage","aiComponent_MissileBarrage"},{"aicomponent_oliviasguard","aiComponent_OliviasGuard"},{"aicomponent_pathmanager","aiComponent_PathManager"},{"aicomponent_positionawareness","aiComponent_PositionAwareness"},
    {"aicomponent_prototypes","aiComponent_Prototypes"},{"aicomponent_resurrector","aiComponent_Resurrector"},{"aicomponent_scythe","aiComponent_Scythe"},{"aicomponent_spidermastermind","aiComponent_SpiderMastermind"},
    {"aicomponent_strategy","aiComponent_Strategy"},{"aicomponent_transientfocus","aiComponent_TransientFocus"},{"aicomponent_waveblast","aiComponent_WaveBlast"},{"aievent","aiEvent"},
    {"aifsmmanager","aiFSMManager"},{"aiglobalsettings","aiGlobalSettings"},{"aimassist","aimAssist"},{"aimonstertypeinheritance","aiMonsterTypeInheritance"},
    {"aimovementgraph","aiMovementGraph"},{"aipaingraph","AIPainGraph"},{"aipoolnumbers","aiPoolNumbers"},{"aipositioningparms","aiPositioningParms"},
    {"aisensorysettings","aiSensorySettings"},{"aispawntimesettings","aiSpawnTimeSettings"},{"aithreatmanagement","aiThreatManagement"},{"aiturnparms","aiTurnParms"},
    {"aivignettegraph","aiVignetteGraph"},{"aivoiceover","aiVoiceOver"},{"ammo","ammo"},{"animweb","animWeb"},
    {"arcadescoring","arcadeScoring"},{"argui","arGui"},{"articulatedfigure","articulatedFigure"},{"attackgraph","attackGraph"},
    {"audiolog","audioLog"},{"audiologstory","audioLogStory"},{"berzerkattack","berzerkattack"},{"boostpack","boostPack"},
    {"botbehaviortreemanager","botBehaviorTreeManager"},{"botdef","botDef"},{"botskilldef","botSkillDef"},{"breakable","breakable"},
    {"cameratrigger","cameraTrigger"},{"challengelist","challengeList"},{"chargeattack","chargeattack"},{"cheatcode","cheatCode"},
    {"cloth","cloth"},{"codex","codex"},{"collectibles","collectibles"},{"combatencounterscoring","combatEncounterScoring"},
    {"commodities","commodities"},{"commodityconversion","commodityconversion"},{"commoditywallet","commodityWallet"},{"credits","credits"},
    {"damage","damage"},{"deathcamdef","deathCamDef"},{"decoyhologram","decoyHologram"},{"designsystem_turret_upgrades","designSystem_turret_upgrades"},
    {"designsystem_upgrades","designSystem_upgrades"},{"devinvloadout","devInvLoadout"},{"devmenuoption","devMenuOption"},{"dynamicchallenge","dynamicChallenge"},
    {"ebolt","ebolt"},{"entitydamage","entityDamage"},{"entitydef","entityDef"},{"entitydeffloatlist","entityDefFloatList"},
    {"env","env"},{"explosion","explosion"},{"faction","faction"},{"factiongraph","factionGraph"},
    {"fkgraph","FKGraph"},{"flare","flare"},{"focusattack","focusattack"},{"footstepevents","footstepEvents"},
    {"fx","fx"},{"gamedifficulty","gameDifficulty"},{"gameeventcallout","gameEventCallout"},{"gamefacts","gamefacts"},
    {"gamemode","gameMode"},{"gorebehavior","goreBehavior"},{"goregraph","goreGraph"},{"gorewounds","gorewounds"},
    {"hackmodule","hackModule"},{"handsbobcycle","handsBobCycle"},{"hotspot","hotSpot"},{"ignoremodeui","ignoreModeUI"},
    {"impactsounds","impactSounds"},{"interaction","interaction"},{"inventoryitem","inventoryItem"},{"jumpboots","jumpBoots"},
    {"layer","layer"},{"loadout","loadout"},{"loadoutarmor","loadoutArmor"},{"lootdrop","lootDrop"},
    {"mapeolstats","mapEOLStats"},{"mapinfo","mapInfo"},{"material","material"},{"md6def","md6Def"},
    {"metric","metric"},{"missionselectinfolist","missionSelectInfoList"},{"nineslice","nineSlice"},{"objective","objective"},
    {"onlinelevel","onlineLevel"},{"outlines","outlines"},{"particle","particle"},{"perkgroups","perkGroups"},
    {"perks","perks"},{"playerprops","playerProps"},{"progressionmanager","progressionManager"},{"projectile","projectile"},
    {"projectileimpacteffect","projectileImpactEffect"},{"proparcademode","propArcadeMode"},{"propattribs","propAttribs"},{"propbecomedemon","propBecomeDemon"},
    {"propbecomedemonthink","propBecomeDemonThink"},{"propbillboard","propBillboard"},{"propbreakable","propBreakable"},{"propcoopammo","propCoopAmmo"},
    {"propcoopbackpack","propCoopBackpack"},{"propcooprotatebob","propCoopRotateBob"},{"propdamage","propDamage"},{"prophealth","propHealth"},
    {"propincomingdemon","propIncomingDemon"},{"propitem","propItem"},{"propmoveable","propMoveable"},{"propstatuseffect","propStatusEffect"},
    {"propthinkfreezetag","propThinkFreezeTag"},{"propthinksouldrop","propThinkSoulDrop"},{"propuniversalammo","propUniversalAmmo"},{"propusefreezetag","propUseFreezeTag"},
    {"propusesouldrop","propUseSoulDrop"},{"pvpmap","pvpMap"},{"renderparm","renderParm"},{"renderprog","renderProg"},
    {"renderprogflag","renderProgFlag"},{"researchdossierorder","researchDossierOrder"},{"researchunlockablegroup","researchUnlockableGroup"},{"rewardtable","rewardTable"},
    {"ribbon","ribbon"},{"rumble","rumble"},{"screenviewshake","screenViewShake"},{"securityunlock","securityUnlock"},
    {"shellmenu","shellMenu"},{"simplehealthcomponents","simpleHealthComponents"},{"skins","skins"},{"snapaiencounter","snapAIEncounter"},
    {"snapaiencountertable","snapAIEncounterTable"},{"snapaiscore","snapAIScore"},{"snapbackgrounddef","snapBackgroundDef"},{"snapcaplist","snapCapList"},
    {"snapcustomicon","snapCustomIcon"},{"snapcustomtileoptions","snapCustomTileOptions"},{"snapdroppable","snapDroppable"},{"snapeditorassetbank","snapEditorAssetBank"},
    {"snapeditorentitybank","snapEditorEntityBank"},{"snapeditorentitydef","snapEditorEntityDef"},{"snapeditorsettings","snapEditorSettings"},{"snapentitystateiconbank","snapEntityStateIconBank"},
    {"snaplayers","snapLayers"},{"snapmoduleinfo","snapModuleInfo"},{"snappalette","snapPalette"},{"snappalettegroup","snapPaletteGroup"},
    {"snappropertyinspector_angle","snapPropertyInspector_Angle"},{"snappropertyinspector_animwebpath","snapPropertyInspector_AnimWebPath"},{"snappropertyinspector_bitflag","snapPropertyInspector_BitFlag"},{"snappropertyinspector_blockingvolumerendermodel","snapPropertyInspector_BlockingVolumeRenderModel"},
    {"snappropertyinspector_bool","snapPropertyInspector_Bool"},{"snappropertyinspector_cachedentity","snapPropertyInspector_CachedEntity"},{"snappropertyinspector_capdecl","snapPropertyInspector_CapDecl"},{"snappropertyinspector_color","snapPropertyInspector_Color"},
    {"snappropertyinspector_colorswatch","snapPropertyInspector_ColorSwatch"},{"snappropertyinspector_decal","snapPropertyInspector_Decal"},{"snappropertyinspector_doorproperties","snapPropertyInspector_DoorProperties"},{"snappropertyinspector_droppabledecl","snapPropertyInspector_DroppableDecl"},
    {"snappropertyinspector_echoproperty","snapPropertyInspector_EchoProperty"},{"snappropertyinspector_enablebobandrotate","snapPropertyInspector_EnableBobAndRotate"},{"snappropertyinspector_encounterdecl","snapPropertyInspector_EncounterDecl"},{"snappropertyinspector_encounterdecllist","snapPropertyInspector_EncounterDeclList"},
    {"snappropertyinspector_entitypicker","snapPropertyInspector_EntityPicker"},{"snappropertyinspector_enum","snapPropertyInspector_Enum"},{"snappropertyinspector_enum_powercorestation","snapPropertyInspector_Enum_PowerCoreStation"},{"snappropertyinspector_environment","snapPropertyInspector_Environment"},
    {"snappropertyinspector_float","snapPropertyInspector_Float"},{"snappropertyinspector_gamecalloutdecl","snapPropertyInspector_GameCalloutDecl"},{"snappropertyinspector_guiscale","snapPropertyInspector_GuiScale"},{"snappropertyinspector_hideatstart","snapPropertyInspector_HideAtStart"},
    {"snappropertyinspector_hudinfo","snapPropertyInspector_HudInfo"},{"snappropertyinspector_icon","snapPropertyInspector_Icon"},{"snappropertyinspector_int","snapPropertyInspector_Int"},{"snappropertyinspector_inventorydecl","snapPropertyInspector_InventoryDecl"},
    {"snappropertyinspector_lightcolor","snapPropertyInspector_LightColor"},{"snappropertyinspector_lightintensity","snapPropertyInspector_LightIntensity"},{"snappropertyinspector_loadoutweapons","snapPropertyInspector_LoadoutWeapons"},{"snappropertyinspector_material","snapPropertyInspector_Material"},
    {"snappropertyinspector_musicdecl","snapPropertyInspector_MusicDecl"},{"snappropertyinspector_percentage","snapPropertyInspector_Percentage"},{"snappropertyinspector_playermodifier","snapPropertyInspector_PlayerModifier"},{"snappropertyinspector_playerresource","snapPropertyInspector_PlayerResource"},
    {"snappropertyinspector_propfx","snapPropertyInspector_PropFX"},{"snappropertyinspector_publishedmap","snapPropertyInspector_PublishedMap"},{"snappropertyinspector_radius","snapPropertyInspector_Radius"},{"snappropertyinspector_range_float","snapPropertyInspector_Range_Float"},
    {"snappropertyinspector_range_int","snapPropertyInspector_Range_Int"},{"snappropertyinspector_range_time","snapPropertyInspector_Range_Time"},{"snappropertyinspector_rendermodel","snapPropertyInspector_RenderModel"},{"snappropertyinspector_rotation","snapPropertyInspector_Rotation"},
    {"snappropertyinspector_spawnerpair","snapPropertyInspector_SpawnerPair"},{"snappropertyinspector_speakerdecl","snapPropertyInspector_SpeakerDecl"},{"snappropertyinspector_statuseffectdecl","snapPropertyInspector_StatusEffectDecl"},{"snappropertyinspector_stringbuilder","snapPropertyInspector_StringBuilder"},
    {"snappropertyinspector_stringparamlist","snapPropertyInspector_StringParamList"},{"snappropertyinspector_text","snapPropertyInspector_Text"},{"snappropertyinspector_time","snapPropertyInspector_Time"},{"snappropertyinspector_vec2","snapPropertyInspector_Vec2"},
    {"snappropertyinspector_vec3","snapPropertyInspector_Vec3"},{"snappropertyinspector_vec4","snapPropertyInspector_Vec4"},{"snappropertyinspector_vodecl","snapPropertyInspector_VoDecl"},{"snappropertyinspector_weaponcomponentfromentity","snapPropertyInspector_WeaponComponentFromEntity"},
    {"snappropertyinspector_weaponfilter","snapPropertyInspector_WeaponFilter"},{"snappropertyinspector_whitelistencounterdecl","snapPropertyInspector_WhiteListEncounterDecl"},{"snappropertyinspector_whitelistencounterdecllist","snapPropertyInspector_WhiteListEncounterDeclList"},{"snaptileimage","snapTileImage"},
    {"snaptutorial","snapTutorial"},{"snaptutorialmaplist","snapTutorialMapList"},{"sound","sound"},{"spawninfluencer","spawnInfluencer"},
    {"staticimage","staticImage"},{"statuseffect","statusEffect"},{"summonweapon","summonweapon"},{"syncinteractions","syncInteractions"},
    {"table","table"},{"targeting","targeting"},{"throwable","throwable"},{"tooltip","tooltip"},
    {"trackingparms","trackingParms"},{"tutorialevent","tutorialEvent"},{"twitchpain","twitchPain"},{"uicallout","uicallout"},
    {"universaltraversaltable","universalTraversalTable"},{"unlock","unlock"},{"unlockable","unlockable"},{"unlockarmor","unlockArmor"},
    {"unlockinventory","unlockInventory"},{"unlockmodel","unlockModel"},{"unlocksnaptile","unlockSnapTile"},{"unlockvanity","unlockVanity"},
    {"upgrade","upgrade"},{"walkik","walkIK"},{"weapon","weapon"},{"weapondataarccannon","weaponDataArcCannon"},
    {"weapondatachaingun","weaponDataChainGun"},{"weapondatachainsaw","weaponDataChainsaw"},{"weapondatachainsawslice","weaponDataChainsawSlice"},{"weapondatachargeablepistol","weaponDataChargeablePistol"},
    {"weapondatachargeball","weaponDataChargeball"},{"weapondatadoublebarrelshotgun","weaponDataDoubleBarrelShotgun"},{"weapondatalightninggun","weaponDataLightningGun"},{"weapondatamancubusgland","weaponDataMancubusGland"},
    {"weapondataplasmarifle","weaponDataPlasmaRifle"},{"weapondatarailgun","weaponDataRailGun"},{"weapondatasalvocannon","weaponDataSalvoCannon"},{"weapondatastaticcannon","weaponDataStaticCannon"},
    {"weaponreticle","weaponReticle"},{"weaponreticleswfinfo","weaponReticleSWFInfo"}
};

static int mb_decl_type_cmp(const void *key, const void *row)
{
    return strcmp((const char *)key, ((const mb_decl_type *)row)->folder);
}

const char *sh_mb_decl_type(const char *folder, size_t folder_len)
{
    char key[64];
    const mb_decl_type *hit;
    size_t i;
    if (!folder || folder_len == 0 || folder_len >= sizeof key) return NULL;
    for (i = 0; i < folder_len; i++) {
        char c = folder[i];
        key[i] = (char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
    }
    key[folder_len] = 0;
    hit = (const mb_decl_type *)bsearch(key, MB_DECL_TYPES, sizeof MB_DECL_TYPES / sizeof MB_DECL_TYPES[0],
                                        sizeof MB_DECL_TYPES[0], mb_decl_type_cmp);
    return hit ? hit->type : NULL;
}

/* ------------------------------------------------------ name rules -------- */

static int mb_path_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           (c && strchr("._-$+@~() ", c) != NULL);
}

/* Set *cause (when cause is not NULL) to the formatted sentence, replacing
 * what it held. Returns 0, the failure the caller returns. */
static int mb_cause(char **cause, const char *fmt, ...)
{
    va_list ap;
    char *text;
    if (!cause) return 0;
    va_start(ap, fmt);
    text = sh_vtextf(fmt, ap);
    va_end(ap);
    free(*cause);
    *cause = text ? text : _strdup("out of memory");
    return 0;
}

int sh_mb_check_request(const char *r, char **cause)
{
    size_t n, i, seg = 0;
    if (!r || !r[0]) return mb_cause(cause, "empty path");
    n = strlen(r);
    if (r[0] == '/' || r[0] == '\\' || (n > 1 && r[1] == ':'))
        return mb_cause(cause, "absolute path: %s", r);
    for (i = 0; i <= n; i++) {
        char c = r[i];
        if (c == '/' || c == 0) {
            size_t len = i - seg;
            if (len == 0) return mb_cause(cause, "empty path segment: %s", r);
            if ((len == 1 && r[seg] == '.') || (len == 2 && r[seg] == '.' && r[seg + 1] == '.'))
                return mb_cause(cause, "path traversal segment: %s", r);
            if (r[i - 1] == '.' || r[i - 1] == ' ')
                return mb_cause(cause, "path segment ends with '.' or a space: %s", r);
            if (r[seg] == ' ') return mb_cause(cause, "path segment starts with a space: %s", r);
            seg = i + 1;
            continue;
        }
        if (c == '\\') return mb_cause(cause, "backslash in path: %s", r);
        if (!mb_path_char(c)) {
            /* The character itself (a UTF-8 sequence decoded), named in plain words. */
            const unsigned char *u = (const unsigned char *)r + i;
            unsigned long cp = u[0];
            char *why;
            if (u[0] >= 0xc2 && u[0] < 0xe0 && (u[1] & 0xc0) == 0x80) cp = ((u[0] & 0x1fu) << 6) | (u[1] & 0x3fu);
            else if (u[0] >= 0xe0 && u[0] < 0xf0 && (u[1] & 0xc0) == 0x80 && (u[2] & 0xc0) == 0x80)
                cp = ((u[0] & 0x0fu) << 12) | ((u[1] & 0x3fu) << 6) | (u[2] & 0x3fu);
            else if (u[0] >= 0xf0 && u[0] < 0xf5 && (u[1] & 0xc0) == 0x80 && (u[2] & 0xc0) == 0x80 && (u[3] & 0xc0) == 0x80)
                cp = ((u[0] & 0x07ul) << 18) | ((u[1] & 0x3ful) << 12) | ((u[2] & 0x3ful) << 6) | (u[3] & 0x3ful);
            why = sh_reason(SH_REASON_NAME, (long)cp, r, 0);
            mb_cause(cause, "%s", why ? why : "a file name holds a character the game does not accept; rename it");
            free(why);
            return 0;
        }
    }
    return 1;
}

int sh_mb_extension_allowed(const char *request)
{
    static const char *const allowed[] = { ".decl", ".bmd6model", ".bmd6skl", ".bmd6anim", ".bimage",
                                           ".bmodel", ".bcm", ".bnk", ".json", ".bin", ".vspv",
                                           ".fspv", ".cspv", ".mrpr", ".dmodel", ".pmodel", NULL };
    const char *slash = strrchr(request, '/');
    const char *dot = strrchr(slash ? slash : request, '.');
    size_t i;
    if (!dot) return 0;
    for (i = 0; allowed[i]; i++) if (mb_ieq_n(dot, strlen(dot), allowed[i])) return 1;
    /* A cooked movie only where the engine asks for one (modswf.c serves it). */
    if (mb_ieq_n(dot, strlen(dot), ".bswf")) return _strnicmp(request, "generated/swf/", 14) == 0;
    /* A script only in the mod's scripts folder (sh_mb_script_request). */
    if (mb_ieq_n(dot, strlen(dot), ".lua")) return sh_mb_script_request(request, NULL, NULL) > 0;
    /* Plain PCM audio assets served only under the mod's own mods/<salt>/ tree. */
    if (mb_ieq_n(dot, strlen(dot), ".wav")) return _strnicmp(request, "mods/", 5) == 0;
    /* A virtual-texture family member only at a name the engine's loader builds. */
    if (mb_ieq_n(dot, strlen(dot), ".mega2")) return sh_mb_vt_member(request, NULL, NULL);
    /* .baas_<class>, for example .baas_monster48 */
    if (strlen(dot) > 6 && mb_ieq_n(dot, 6, ".baas_")) {
        for (i = 6; dot[i]; i++)
            if (!((dot[i] >= 'a' && dot[i] <= 'z') || (dot[i] >= 'A' && dot[i] <= 'Z') ||
                  (dot[i] >= '0' && dot[i] <= '9') || dot[i] == '_')) return 0;
        return 1;
    }
    return 0;
}

int sh_mb_pointer_only_kind(const char *request)
{
    static const char *const kinds[] = { ".sbsp", ".ambientsh", ".tome", ".pages", NULL };
    const char *slash, *dot;
    size_t i;
    if (!request) return 0;
    slash = strrchr(request, '/');
    dot = strrchr(slash ? slash : request, '.');
    if (!dot) return 0;
    for (i = 0; kinds[i]; i++) if (mb_ieq_n(dot, strlen(dot), kinds[i])) return 1;
    return 0;
}

/* ------------------------------------------------------- mod scripts ---- */

static int mb_sdk_lib(const char *name)
{
    const sh_script_sdk_lib *lib;
    for (lib = SH_SCRIPT_SDK_LIBS; lib->name; lib++)
        if (!strcmp(lib->name, name)) return 1;
    return 0;
}

static int mb_script_name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

int sh_mb_script_request(const char *request, const char **name, size_t *name_len)
{
    const char *p, *at, *slash;
    size_t n, i, len;
    int kind = SH_MB_SCRIPT_ENTRY;
    if (name) *name = NULL;
    if (name_len) *name_len = 0;
    n = request ? strlen(request) : 0;
    if (n < 4 || !mb_ieq_n(request + n - 4, 4, ".lua")) return 0;
    /* mods/<salt>/scripts/<name>.lua or mods/<salt>/scripts/lib/<name>.lua */
    if (_strnicmp(request, "mods/", 5) != 0) return SH_MB_SCRIPT_MISPLACED;
    slash = strchr(request + 5, '/');
    if (!slash || slash == request + 5 || _strnicmp(slash + 1, "scripts/", 8) != 0) return SH_MB_SCRIPT_MISPLACED;
    p = slash + 9;
    if (_strnicmp(p, "lib/", 4) == 0) { p += 4; kind = SH_MB_SCRIPT_LIB; }
    at = request + n - 4;
    len = (size_t)(at - p);
    if (!len) return SH_MB_SCRIPT_MISPLACED;
    for (i = 0; i < len; i++) if (!mb_script_name_char(p[i])) return SH_MB_SCRIPT_MISPLACED;
    if (name) *name = p;
    if (name_len) *name_len = len;
    return kind;
}

char *sh_mb_script_file_name(const char *request)
{
    const char *name = NULL;
    size_t len = 0;
    int kind = sh_mb_script_request(request, &name, &len);
    if (kind > 0) return sh_textf("scripts\\%s%.*s.lua", kind == SH_MB_SCRIPT_LIB ? "lib\\" : "", (int)len, name);
    return sh_text(request ? request : "");
}

char *sh_mb_script_where(const char *child, const char *salt, const char *folder)
{
    char *where, *out, *p;
    (void)salt;
    (void)folder;
    where = sh_text(child ? child : "");
    if (!where) return NULL;
    for (p = where; *p; p++) if (*p == '/') *p = '\\';
    out = sh_textf("%s: a script goes in the mod's scripts folder, scripts\\ for the files that run or scripts\\lib\\ "
                   "for the files loaded with require, named with letters, digits, _ and -; move it there", where);
    free(where);
    return out;
}

static volatile sh_mb_script_check_fn g_mb_script_check;

void sh_mb_set_script_check(sh_mb_script_check_fn fn)
{
    g_mb_script_check = fn;
}

static sh_mb_extra_check_fn g_mb_extra_check;

void sh_mb_set_extra_check(sh_mb_extra_check_fn fn)
{
    g_mb_extra_check = fn;
}

/* The static pass's lexer: just enough of Lua 5.4's to step over comments,
 * strings and numbers and to see the registration calls. */
static int mbs_ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int mbs_ident(char c) { return mbs_ident_start(c) || (c >= '0' && c <= '9'); }

/* At t[i] == '[': the level of a long bracket ([[ is 0, [==[ is 2), or -1. */
static int mbs_long_level(const char *t, size_t n, size_t i)
{
    size_t j = i + 1;
    int level = 0;
    while (j < n && t[j] == '=') { level++; j++; }
    return j < n && t[j] == '[' ? level : -1;
}

/* Past the long bracket opening at i (level `level`) and its closing. */
static size_t mbs_skip_long(const char *t, size_t n, size_t i, int level, int *line)
{
    size_t j = i + (size_t)level + 2;
    for (; j < n; j++) {
        if (t[j] == '\n') (*line)++;
        else if (t[j] == ']') {
            size_t k = j + 1;
            int e = 0;
            while (k < n && t[k] == '=') { e++; k++; }
            if (e == level && k < n && t[k] == ']') return k + 1;
        }
    }
    return n;
}

/* Past the short string opening at i; *escaped when it holds a backslash. */
static size_t mbs_skip_short(const char *t, size_t n, size_t i, int *line, int *escaped)
{
    char q = t[i];
    size_t j = i + 1;
    if (escaped) *escaped = 0;
    while (j < n && t[j] != q) {
        if (t[j] == '\n') { (*line)++; return j; }          /* unfinished: the compile check names it */
        if (t[j] == '\\') {
            if (escaped) *escaped = 1;
            if (j + 1 < n && t[j + 1] == '\n') (*line)++;
            j += 2;
            continue;
        }
        j++;
    }
    return j < n ? j + 1 : n;
}

/* Past whitespace and comments from i. */
static size_t mbs_skip_space(const char *t, size_t n, size_t i, int *line)
{
    while (i < n) {
        char c = t[i];
        if (c == '\n') { (*line)++; i++; }
        else if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') i++;
        else if (c == '-' && i + 1 < n && t[i + 1] == '-') {
            int level;
            i += 2;
            if (i < n && t[i] == '[' && (level = mbs_long_level(t, n, i)) >= 0) i = mbs_skip_long(t, n, i, level, line);
            else while (i < n && t[i] != '\n') i++;
        } else break;
    }
    return i;
}

/* A string literal at i: 1 with its contents (a short string without escapes,
 * or a long string), 0 for anything else. *end is past what was read. */
static int mbs_literal(const char *t, size_t n, size_t i, int *line, const char **s, size_t *len, size_t *end)
{
    int level, escaped = 0;
    *end = i;
    if (i >= n) return 0;
    if (t[i] == '"' || t[i] == '\'') {
        size_t j = mbs_skip_short(t, n, i, line, &escaped);
        *end = j;
        if (escaped || j < i + 2 || t[j - 1] != t[i]) return 0;
        *s = t + i + 1;
        *len = j - i - 2;
        return 1;
    }
    if (t[i] == '[' && (level = mbs_long_level(t, n, i)) >= 0) {
        size_t open = i + (size_t)level + 2, j = mbs_skip_long(t, n, i, level, line);
        *end = j;
        if (j < open + (size_t)level + 2) return 0;
        if (open < n && t[open] == '\n') open++;               /* Lua drops a first newline */
        *s = t + open;
        *len = j - (size_t)level - 2 - open;
        return 1;
    }
    return 0;
}

/* After the callee at i: "(" literal, or a bare string argument when
 * `bare_ok`. 1 literal, 0 a call with another argument, -1 not a call. */
static int mbs_call_arg(const char *t, size_t n, size_t i, int bare_ok, const char **s, size_t *len)
{
    int line = 0;
    size_t end;
    i = mbs_skip_space(t, n, i, &line);
    if (i >= n) return -1;
    if (t[i] == '(') {
        i = mbs_skip_space(t, n, i + 1, &line);
        if (!mbs_literal(t, n, i, &line, s, len, &end)) return 0;
        end = mbs_skip_space(t, n, end, &line);
        return end < n && (t[end] == ',' || t[end] == ')') ? 1 : 0;
    }
    if (bare_ok && (t[i] == '"' || t[i] == '\'' || t[i] == '[')) return mbs_literal(t, n, i, &line, s, len, &end) ? 1 : 0;
    return -1;
}

/* One argument of a call, at i (after its "(" or ","): 1 with a string literal, 2 with the literal of
 * native("<name>") (*native_at the word native), 0 for anything computed. *next is at the "," or ")" that ends the
 * argument (n when the text ends first). */
static int mbs_arg(const char *t, size_t n, size_t i, const char **s, size_t *len, size_t *native_at, size_t *next)
{
    int line = 0, depth = 0;
    size_t end, j;
    i = mbs_skip_space(t, n, i, &line);
    if (mbs_literal(t, n, i, &line, s, len, &end)) {
        j = mbs_skip_space(t, n, end, &line);
        if (j >= n || t[j] == ',' || t[j] == ')') { *next = j; return 1; }
    } else if (i + 6 < n && !memcmp(t + i, "native", 6) && !mbs_ident(t[i + 6]) && mbs_call_arg(t, n, i + 6, 1, s, len) == 1) {
        const char *skip;
        size_t skip_len;
        j = mbs_skip_space(t, n, i + 6, &line);
        if (t[j] == '(') {
            j = mbs_skip_space(t, n, j + 1, &line);
            (void)mbs_literal(t, n, j, &line, &skip, &skip_len, &end);
            j = mbs_skip_space(t, n, end, &line) + 1;              /* past its ")" */
        } else {
            (void)mbs_literal(t, n, j, &line, &skip, &skip_len, &end);
            j = end;
        }
        j = mbs_skip_space(t, n, j, &line);
        if (j >= n || t[j] == ',' || t[j] == ')') { *native_at = i; *next = j; return 2; }
    }
    /* computed: to the "," or ")" that ends it, over brackets, blocks, strings and comments */
    for (j = i; j < n;) {
        size_t k = mbs_skip_space(t, n, j, &line);
        char c;
        if (k != j) { j = k; continue; }
        c = t[j];
        if (c == '"' || c == '\'') { j = mbs_skip_short(t, n, j, &line, NULL); continue; }
        if (c == '[') {
            int level = mbs_long_level(t, n, j);
            if (level >= 0) { j = mbs_skip_long(t, n, j, level, &line); continue; }
        }
        if (mbs_ident_start(c)) {
            size_t w = j;
            while (j < n && mbs_ident(t[j])) j++;
            if ((j - w == 8 && !memcmp(t + w, "function", 8)) || (j - w == 2 && (!memcmp(t + w, "do", 2) || !memcmp(t + w, "if", 2))) ||
                (j - w == 6 && !memcmp(t + w, "repeat", 6)))
                depth++;
            else if (depth && ((j - w == 3 && !memcmp(t + w, "end", 3)) || (j - w == 5 && !memcmp(t + w, "until", 5)))) depth--;
            continue;
        }
        if (c == '(' || c == '{' || c == '[') depth++;
        else if (c == ')' || c == '}' || c == ']') { if (!depth) break; depth--; }
        else if (c == ',' && !depth) break;
        j++;
    }
    *next = j;
    return 0;
}

/* The local a script gave an SDK library: `<name> = require("<lib>")`, for the calls made through it. */
typedef struct mbs_alias { const char *name; size_t len; char lib; } mbs_alias;
typedef struct mbs_scan {
    mbs_alias alias[8];
    int naliases;
    size_t native_done;        /* a native(...) reported as its call's argument: not reported again by itself */
} mbs_scan;

/* require("<lib>") at `at` is assigned to a name: remember it for enemy and weapon. */
static void mbs_note_alias(mbs_scan *st, const char *t, size_t at, const char *lib, size_t lib_len)
{
    size_t e = at, s;
    char which = lib_len == 5 && !memcmp(lib, "enemy", 5) ? 'e' : lib_len == 6 && !memcmp(lib, "weapon", 6) ? 'w' : 0;
    if (!which || st->naliases == (int)(sizeof st->alias / sizeof st->alias[0])) return;
    while (e && (t[e - 1] == ' ' || t[e - 1] == '\t' || t[e - 1] == '\r' || t[e - 1] == '\n')) e--;
    if (!e || t[e - 1] != '=' || (e > 1 && strchr("=~<>", t[e - 2]))) return;
    e--;
    while (e && (t[e - 1] == ' ' || t[e - 1] == '\t' || t[e - 1] == '\r' || t[e - 1] == '\n')) e--;
    s = e;
    while (s && mbs_ident(t[s - 1])) s--;
    if (s == e || !mbs_ident_start(t[s])) return;
    st->alias[st->naliases].name = t + s;
    st->alias[st->naliases].len = e - s;
    st->alias[st->naliases++].lib = which;
}

/* The word [s, s + wl) is no field of anything: when it starts a call that takes an asset's name, report it
 * (modbundle.h SH_MB_SCRIPT_ASSET, SH_MB_SCRIPT_USES). `i` is past the word. */
static void mbs_asset_call(mbs_scan *st, const char *t, size_t n, size_t s, size_t wl, size_t i, int line,
                           sh_mb_script_call_fn fn, void *context)
{
    static const struct { const char *word; int arg; } plain[] = {
        { "spawn", 1 }, { "native", 1 }, { "play_effect", 1 }, { "sound", 2 }, { "decl", 2 }, { "uses", 1 } };
    static const char *const audio[] = { "post_event", "play_wav", "play_speech" };
    const char *call = NULL, *name = NULL, *first = NULL;
    char callee[96];
    size_t nlen = 0, flen = 0, native_at = (size_t)-1, next = 0, k, j;
    int which = 1, l2 = 0, got, what = SH_MB_SCRIPT_ASSET;
    char lib = 0;
    for (k = 0; k < sizeof plain / sizeof plain[0] && !call; k++)
        if (strlen(plain[k].word) == wl && !memcmp(t + s, plain[k].word, wl)) { call = plain[k].word; which = plain[k].arg; }
    if (!call) {
        size_t e;
        if (wl == 5 && !memcmp(t + s, "audio", 5)) lib = 'a';
        else if (wl == 3 && !memcmp(t + s, "hud", 3)) lib = 'h';
        for (k = 0; !lib && k < (size_t)st->naliases; k++)
            if (st->alias[k].len == wl && !memcmp(st->alias[k].name, t + s, wl)) lib = st->alias[k].lib;
        if (!lib) return;
        j = mbs_skip_space(t, n, i, &l2);
        if (j >= n || t[j] != '.' || (j + 1 < n && t[j + 1] == '.')) return;
        j = mbs_skip_space(t, n, j + 1, &l2);
        for (e = j; e < n && mbs_ident(t[e]); e++) {}
        if (lib == 'e' && e - j == 4 && !memcmp(t + j, "bind", 4)) call = "enemy.bind";
        else if (lib == 'w' && e - j == 8 && !memcmp(t + j, "register", 8)) call = "weapon.register";
        else if (lib == 'h' && e - j == 5 && !memcmp(t + j, "image", 5)) call = "hud.image";
        else if (lib == 'h' && e - j == 9 && !memcmp(t + j, "image_rot", 9)) call = "hud.image_rot";
        for (k = 0; lib == 'a' && k < sizeof audio / sizeof audio[0]; k++)
            if (strlen(audio[k]) == e - j && !memcmp(t + j, audio[k], e - j)) {
                _snprintf_s(callee, sizeof callee, _TRUNCATE, "audio.%s", audio[k]);
                call = callee;
            }
        if (!call) return;
        i = e;
    }
    j = mbs_skip_space(t, n, i, &l2);
    if (j >= n) return;
    if (t[j] == '(') {
        got = mbs_arg(t, n, j + 1, &name, &nlen, &native_at, &next);
        if (which == 2) {
            if (got == 1) { first = name; flen = nlen; }
            if (next >= n || t[next] != ',') return;       /* the argument that names the asset is not given */
            native_at = (size_t)-1;
            got = mbs_arg(t, n, next + 1, &name, &nlen, &native_at, &next);
        }
    } else if (which == 1 && (t[j] == '"' || t[j] == '\'' || (t[j] == '[' && mbs_long_level(t, n, j) >= 0))) {
        size_t end;
        got = mbs_literal(t, n, j, &l2, &name, &nlen, &end) ? 1 : 0;       /* f"name" */
    } else return;
    if (!strcmp(call, "native")) {
        if (s == st->native_done) return;
        if (got == 2) got = 0;                             /* native(native("x")) names nothing */
        what |= SH_MB_SCRIPT_NATIVE;
    } else if (!strcmp(call, "uses")) {
        what = SH_MB_SCRIPT_USES;
        if (got == 2) got = 0;
    } else if (got == 2) {
        what |= SH_MB_SCRIPT_NATIVE;
        st->native_done = native_at;
    }
    if (!strcmp(call, "decl") && first && flen && flen < sizeof callee - 8) {
        _snprintf_s(callee, sizeof callee, _TRUNCATE, "decl %.*s", (int)flen, first);
        call = callee;
    }
    fn(context, got ? what : what | SH_MB_SCRIPT_DYNAMIC, call, got ? name : NULL, got ? nlen : 0, line);
}

void sh_mb_script_scan(const char *t, size_t n, sh_mb_script_call_fn fn, void *context)
{
    size_t i = 0;
    int line = 1, field = 0;   /* field: the previous token was a single '.' or ':' */
    mbs_scan st;
    if (!t || !fn) return;
    memset(&st, 0, sizeof st);
    st.native_done = (size_t)-1;
    if (n >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF) i = 3;
    if (i + 1 < n && t[i] == '#') while (i < n && t[i] != '\n') i++;   /* a first line "#..." is skipped by Lua */
    while (i < n) {
        char c = t[i];
        size_t next = mbs_skip_space(t, n, i, &line);
        if (next != i) { i = next; continue; }
        if (c == '"' || c == '\'') { i = mbs_skip_short(t, n, i, &line, NULL); field = 0; continue; }
        if (c == '[') {
            int level = mbs_long_level(t, n, i);
            if (level >= 0) { i = mbs_skip_long(t, n, i, level, &line); field = 0; continue; }
        }
        if (c >= '0' && c <= '9') {
            i++;
            while (i < n && (mbs_ident(t[i]) || t[i] == '.' ||
                             ((t[i] == '+' || t[i] == '-') && strchr("eEpP", t[i - 1])))) i++;
            field = 0;
            continue;
        }
        if (mbs_ident_start(c)) {
            size_t s = i, wl;
            const char *name = NULL;
            size_t nlen = 0;
            while (i < n && mbs_ident(t[i])) i++;
            wl = i - s;
            if (!field) {
                if (wl == 2 && !memcmp(t + s, "on", 2)) {
                    int l2 = 0;
                    size_t j = mbs_skip_space(t, n, i, &l2), e;
                    if (j < n && t[j] == '.' && !(j + 1 < n && t[j + 1] == '.')) {
                        j = mbs_skip_space(t, n, j + 1, &l2);
                        e = j;
                        while (e < n && mbs_ident(t[e])) e++;
                        if (e > j && mbs_ident_start(t[j])) {
                            char ev[16];
                            int what = 0, got;
                            size_t el = e - j;
                            if (el < sizeof ev) {
                                memcpy(ev, t + j, el);
                                ev[el] = 0;
                                if (!strcmp(ev, "spawn") || !strcmp(ev, "think") || !strcmp(ev, "remove") ||
                                    !strcmp(ev, "damage") || !strcmp(ev, "death") || !strcmp(ev, "animation") ||
                                    !strcmp(ev, "pain") || !strcmp(ev, "projectile") || !strcmp(ev, "frame_event"))
                                    what = SH_MB_SCRIPT_BIND;
                                else if (!strcmp(ev, "input")) what = SH_MB_SCRIPT_INPUT;
                                else if (!strcmp(ev, "map_start") || !strcmp(ev, "map_end")) what = SH_MB_SCRIPT_MAP;
                                else what = SH_MB_SCRIPT_HOOK;
                            }
                            if (what && (got = mbs_call_arg(t, n, e, 0, &name, &nlen)) >= 0) {
                                if (what == SH_MB_SCRIPT_HOOK || what == SH_MB_SCRIPT_MAP) fn(context, what, ev, NULL, 0, line);
                                else fn(context, got ? what : what | SH_MB_SCRIPT_DYNAMIC, ev, got ? name : NULL,
                                        got ? nlen : 0, line);
                            }
                        }
                    }
                } else if (wl == 4 && !memcmp(t + s, "node", 4)) {
                    int got = mbs_call_arg(t, n, i, 0, &name, &nlen);
                    if (got >= 0)
                        fn(context, got ? SH_MB_SCRIPT_OUTPUT : SH_MB_SCRIPT_OUTPUT | SH_MB_SCRIPT_DYNAMIC, "",
                           got ? name : NULL, got ? nlen : 0, line);
                } else if (wl == 7 && !memcmp(t + s, "require", 7)) {
                    int got = mbs_call_arg(t, n, i, 1, &name, &nlen);
                    if (got >= 0)
                        fn(context, got ? SH_MB_SCRIPT_REQUIRE : SH_MB_SCRIPT_REQUIRE | SH_MB_SCRIPT_DYNAMIC, "",
                           got ? name : NULL, got ? nlen : 0, line);
                    if (got == 1) mbs_note_alias(&st, t, s, name, nlen);
                } else mbs_asset_call(&st, t, n, s, wl, i, line, fn, context);
            }
            field = 0;
            continue;
        }
        if (c == '.') {
            if (i + 1 < n && t[i + 1] == '.') { i += 2; while (i < n && t[i] == '.') i++; field = 0; }
            else { i++; field = 1; }
            continue;
        }
        if (c == ':') {
            if (i + 1 < n && t[i + 1] == ':') { i += 2; field = 0; }
            else { i++; field = 1; }
            continue;
        }
        i++;
        field = 0;
    }
}

int sh_mb_script_literals(const char *t, size_t n, sh_mb_script_literal_fn fn, void *context)
{
    size_t i = 0;
    if (!t || !fn) return 1;
    while (i < n) {
        char ch = t[i];
        if (ch == '-' && i + 1 < n && t[i + 1] == '-') {
            int level, line = 0;
            i += 2;
            if (i < n && t[i] == '[' && (level = mbs_long_level(t, n, i)) >= 0) i = mbs_skip_long(t, n, i, level, &line);
            else while (i < n && t[i] != '\n') i++;
            continue;
        }
        if (ch == '"' || ch == '\'') {
            char *buf = (char *)malloc(n - i + 1);
            size_t bl = 0;
            int go;
            if (!buf) return 0;
            for (i++; i < n && t[i] != ch && t[i] != '\n'; i++) {
                if (t[i] == '\\' && i + 1 < n) {
                    char e = t[++i];
                    buf[bl++] = e == 'n' ? '\n' : e == 't' ? '\t' : e;
                } else buf[bl++] = t[i];
            }
            i++;
            go = fn(context, buf, bl);
            free(buf);
            if (!go) return 1;
            continue;
        }
        if (ch == '[') {
            int level = mbs_long_level(t, n, i);
            if (level >= 0) {
                size_t start = i + (size_t)level + 2, j, close = n;   /* unclosed: to the end */
                for (j = start; j < n; j++) {
                    size_t q = j + 1;
                    int e = 0;
                    if (t[j] != ']') continue;
                    while (q < n && t[q] == '=') { e++; q++; }
                    if (e == level && q < n && t[q] == ']') { close = j; j = q; break; }
                }
                if (start < n && t[start] == '\n') start++;
                i = j + 1;
                if (close > start && !fn(context, t + start, close - start)) return 1;
                continue;
            }
        }
        i++;
    }
    return 1;
}

int sh_mb_script_module_name(const char *s, size_t n)
{
    size_t i;
    if (!s || !n) return 0;
    for (i = 0; i < n; i++) if (!mb_script_name_char(s[i])) return 0;
    return 1;
}

int sh_mb_stock_restore(const char *request, const char *source)
{
    size_t rn, sn;
    const char *slash;
    if (!request || !source || !request[0] || !source[0]) return 0;
    if (_stricmp(request, source) == 0) return 1;
    /* generated/decls/<type>/<source>.decl, for a source that is itself an
     * own-path decl file of a type this game ships. */
    if (_strnicmp(request, "generated/decls/", 16) != 0) return 0;
    slash = strchr(request + 16, '/');
    if (!slash || slash == request + 16 || !sh_mb_decl_type(request + 16, (size_t)(slash - (request + 16)))) return 0;
    rn = strlen(slash + 1);
    sn = strlen(source);
    return mb_iends(source, sn, ".decl") && _strnicmp(source, "generated/", 10) != 0 &&
           rn == sn + 5 && _strnicmp(slash + 1, source, sn) == 0 && _stricmp(slash + 1 + sn, ".decl") == 0;
}

int sh_mb_product_decl(const char *request)
{
    const char *slash, *name;
    size_t rn = request ? strlen(request) : 0, pn = sizeof SH_MB_PRODUCT_ROOT - 1;
    if (rn < 22 || _strnicmp(request, "generated/decls/", 16) != 0 || !mb_iends(request, rn, ".decl")) return 0;
    slash = strchr(request + 16, '/');
    if (!slash || slash == request + 16) return 0;
    name = slash + 1;
    return _strnicmp(name, SH_MB_PRODUCT_ROOT, pn) == 0 && (name[pn] == '/' || name[pn] == '_') &&
           strlen(name) > pn + 1 + 5;
}

/* `s` holds 16 hex digits and then exactly `tail`. */
static int mb_hex16_then(const char *s, const char *tail)
{
    int i;
    for (i = 0; i < 16; i++) if (!isxdigit((unsigned char)s[i])) return 0;
    return _stricmp(s + 16, tail) == 0;
}

int sh_mb_product_hashed(const char *request)
{
    static const char img[] = "generated/image/" SH_MB_PRODUCT_ROOT "/look/";
    const char *slash, *name;
    if (!request) return 0;
    if (!_strnicmp(request, img, sizeof img - 1)) {
        name = request + sizeof img - 1;
        if (*name == 'c' || *name == 'C') name++;
        return mb_hex16_then(name, ".bimage");
    }
    if (_strnicmp(request, "generated/decls/", 16) != 0 || !(slash = strchr(request + 16, '/')) || slash == request + 16)
        return 0;
    name = slash + 1;
    if (!_strnicmp(name, SH_MB_PRODUCT_ROOT "/sdk/", sizeof SH_MB_PRODUCT_ROOT + 4))
        return mb_hex16_then(name + sizeof SH_MB_PRODUCT_ROOT + 4, ".decl");
    if (!_strnicmp(name, SH_MB_PRODUCT_ROOT "_sdk_", sizeof SH_MB_PRODUCT_ROOT + 4))
        return mb_hex16_then(name + sizeof SH_MB_PRODUCT_ROOT + 4, ".decl");
    return 0;
}

/* maps/modules/<path>.decl outside maps/modules/palettes/: a snapModule decl. */
static int mb_is_module_request(const char *r)
{
    size_t n = r ? strlen(r) : 0;
    return n > 18 && _strnicmp(r, "maps/modules/", 13) == 0 && _strnicmp(r, "maps/modules/palettes/", 22) != 0 &&
           mb_iends(r, n, ".decl");
}

char *sh_mb_module_info_request(const char *request)
{
    char *out;
    if (!mb_is_module_request(request)) return NULL;
    /* "maps/modules/" + <path> + ".decl" -> "generated/decls/snapmoduleinfo/" + <path> + ".decl" */
    out = sh_textf("generated/decls/snapmoduleinfo/%s", request + 13);
    if (out) mb_lower(out);
    return out;
}

/* The mega2 loader opens <path without extension>_sq1..16.mega2 for the path SetSource is given, and modvt.c
 * gives "virtualtextures/" + the family name + ".pages", so a member's family is the request without
 * "virtualtextures/" and "_sq<N>.mega2". The family must sit in a folder below mods/ and must not contain
 * "_vmtr" (a material whose landpagefile contains it binds the stock family). */
int sh_mb_vt_member(const char *request, char **family, int *member)
{
    const char *leaf, *digits, *end;
    size_t n, fam_len, i;
    int num;
    if (!request || _strnicmp(request, "virtualtextures/mods/", 21) != 0) return 0;
    n = strlen(request);
    if (n < 28 || _stricmp(request + n - 6, ".mega2") != 0) return 0;
    end = request + n - 6;                                  /* the '.' of .mega2 */
    leaf = strrchr(request, '/');
    if (leaf <= request + 21) return 0;                     /* no <id>/ folder below mods/ */
    for (digits = end; digits > leaf + 1 && digits[-1] >= '0' && digits[-1] <= '9'; --digits) {}
    if (end - digits < 1 || end - digits > 2 || digits[0] == '0') return 0;
    if (digits - 3 <= leaf + 1 || _strnicmp(digits - 3, "_sq", 3) != 0) return 0;
    num = atoi(digits);
    if (num < 1 || num > 16) return 0;
    fam_len = (size_t)(digits - 3 - (request + 16));        /* "mods/<id>/.../<family>" */
    for (i = 16; i + 5 <= 16 + fam_len; ++i)
        if (!_strnicmp(request + i, "_vmtr", 5)) return 0;
    if (family && !(*family = sh_textn(request + 16, fam_len))) return 0;
    if (member) *member = num;
    return 1;
}

/* ----------------------------------------------------- sound banks ---- */

uint32_t sh_mb_fnv1_lower(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n && s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        h = h * 16777619u;
        h ^= c;
    }
    return h;
}

uint32_t sh_mb_fnv1_continue(uint32_t h, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n && s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        h = h * 16777619u;
        h ^= c;
    }
    return h;
}

uint32_t sh_mb_sound_event(uint32_t bank_event, const char *salt)
{
    return sh_mb_fnv1_continue(sh_mb_fnv1_continue(bank_event, "_", 1), salt, salt ? strlen(salt) : 0);
}

/* Every Event object (type 4) of a bank's HIRC chunk: `fn` gets where its id is and the rest of the object. A
 * damaged chunk ends the walk; what came before stands. */
typedef void (*mb_bank_object_fn)(void *context, const unsigned char *id, const unsigned char *rest, size_t rest_len);
static size_t mb_bank_objects(const unsigned char *bytes, size_t len, mb_bank_object_fn fn, void *context)
{
    size_t at = 0, count = 0;
    if (!bytes) return 0;
    while (at + 8 <= len) {
        uint32_t size;
        memcpy(&size, bytes + at + 4, 4);
        if (size > len - at - 8) break;
        if (!memcmp(bytes + at, "HIRC", 4) && size >= 4) {
            const size_t end = at + 8 + size;
            size_t o = at + 12;
            uint32_t n, i;
            memcpy(&n, bytes + at + 8, 4);
            for (i = 0; i < n && o + 5 <= end; ++i) {
                uint32_t body;
                memcpy(&body, bytes + o + 1, 4);
                if (body > end - o - 5) break;
                if (bytes[o] == 4 && body >= 4) {
                    fn(context, bytes + o + 5, bytes + o + 9, body - 4);
                    count++;
                }
                o += 5 + (size_t)body;
            }
        }
        at += 8 + (size_t)size;
    }
    return count;
}

typedef struct mb_bank_ids { sh_mb_bank_event_fn fn; void *context; } mb_bank_ids;
static void mb_bank_id_cb(void *context, const unsigned char *id, const unsigned char *rest, size_t rest_len)
{
    mb_bank_ids *c = (mb_bank_ids *)context;
    uint32_t v, sum = 2166136261u;
    size_t i;
    memcpy(&v, id, 4);
    for (i = 0; i < rest_len; i++) sum = (sum * 16777619u) ^ rest[i];
    c->fn(c->context, v, sum);
}

size_t sh_mb_bank_event_ids(const unsigned char *bytes, size_t len, sh_mb_bank_event_fn fn, void *context)
{
    mb_bank_ids c = { fn, context };
    return fn ? mb_bank_objects(bytes, len, mb_bank_id_cb, &c) : 0;
}

static void mb_bank_salt_cb(void *context, const unsigned char *id, const unsigned char *rest, size_t rest_len)
{
    uint32_t v;
    (void)rest;
    (void)rest_len;
    memcpy(&v, id, 4);
    v = sh_mb_sound_event(v, (const char *)context);
    memcpy((unsigned char *)id, &v, 4);   /* the walk was given the caller's own writable bytes */
}

size_t sh_mb_bank_salt_events(unsigned char *bytes, size_t len, const char *salt)
{
    return salt && salt[0] ? mb_bank_objects(bytes, len, mb_bank_salt_cb, (void *)salt) : 0;
}

int sh_mb_bank_stem(const char *request, char *stem, size_t cap)
{
    static const char dir[] = "sound/soundbanks/pc/";
    const char *leaf;
    size_t n;
    if (!request || _strnicmp(request, dir, sizeof dir - 1) != 0) return 0;
    leaf = request + sizeof dir - 1;
    n = strlen(leaf);
    if (n <= 4 || _stricmp(leaf + n - 4, ".bnk") != 0 || strchr(leaf, '/') || strchr(leaf, 0x5C)) return 0;
    if (stem) {
        if (n - 4 + 1 > cap) return 0;
        memcpy(stem, leaf, n - 4);
        stem[n - 4] = 0;
    }
    return 1;
}

int sh_mb_bank_rule(const char *request, const char *id, char **cause)
{
    char stem[SH_MB_BANK_STEM_MAX + 1], prefix[SH_MB_ID_MAX + 2], low[SH_MB_BANK_STEM_MAX + 1];
    size_t i, n, pn;
    if (!sh_mb_bank_stem(request, stem, sizeof stem))
        return mb_cause(cause, "%s: a sound bank goes in sound/soundbanks/pc/ itself, with a file name of at most 238 "
                        "characters (Windows holds a file name of 255, and the game is handed the bank under its "
                        "name with a short code added); move or rename it", request ? request : "");
    _snprintf_s(prefix, sizeof prefix, _TRUNCATE, "%s_", id);
    pn = strlen(prefix);
    n = strlen(stem);
    for (i = 0; i < n; i++) {
        char c = stem[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return mb_cause(cause, "%s: a sound bank's file name may hold only letters, digits and _; rename it",
                            request);
        low[i] = c;
    }
    low[n] = 0;
    if (n <= pn || strncmp(low, prefix, pn) != 0)
        return mb_cause(cause, "%s: a sound bank's file name must start with this mod folder's name and _ (for "
                        "example <folder name>_music.bnk); rename it and press Refresh", request);
    /* The engine's listed-bank filter skips these in some game mode (doom_*_sp
     * in SnapMap, *_snapmaps outside it, *initial* and Init always), and the
     * product submits banks through that filter. */
    if (strstr(low, "_sp") || strstr(low, "_snapmaps") || strstr(low, "initial") || !strcmp(low, "init"))
        return mb_cause(cause, "%s: the game skips a sound bank whose file name contains _sp, _snapmaps or "
                        "initial; rename it", request);
    return 1;
}

int sh_mb_bank_header_ok(const unsigned char *bytes, size_t len, const char *stem, char **cause)
{
    uint32_t size, version, id, want;
    if (!bytes || len < 16 || memcmp(bytes, "BKHD", 4) != 0)
        return mb_cause(cause, "%s.bnk is not a Wwise sound bank; export it from Wwise again", stem);
    memcpy(&size, bytes + 4, 4);
    memcpy(&version, bytes + 8, 4);
    memcpy(&id, bytes + 12, 4);
    if (size < 8 || (size_t)size + 8 > len)
        return mb_cause(cause, "%s.bnk is cut short; export it from Wwise again", stem);
    if (version != SH_MB_BANK_VERSION)
        return mb_cause(cause, "%s.bnk is a Wwise bank of version %u, and this game reads only version %u; export "
                        "it with the Wwise version DOOM uses", stem, (unsigned)version, (unsigned)SH_MB_BANK_VERSION);
    /* The id is the serving index's to give (ms_bank_stems: the bank is served under a stem of its own hash) */
    (void)id;
    (void)want;
    return 1;
}

static int mb_copy_out(char *dst, size_t cap, const char *src, size_t n)
{
    if (n + 1 > cap) return 0;
    memcpy(dst, src, n);
    dst[n] = 0;
    return 1;
}

/* *name = the n bytes at s followed by tail (malloc'd). */
static int mb_name_out(char **name, const char *s, size_t n, const char *tail)
{
    *name = sh_textf("%.*s%s", (int)n, s, tail);
    return *name != NULL;
}

/* The logical-name table, on a lower-cased request path. */
int sh_mb_logical_name(const char *r, char type[SH_MB_TYPE_CAP], char **name)
{
    size_t n = strlen(r);
    const char *cls = "file";
    const size_t tcap = SH_MB_TYPE_CAP;
    *name = NULL;
    if (mb_starts(r, "generated/decls/") && mb_ends(r, ".decl")) {
        const char *rest = r + 16, *slash = strchr(rest, '/');
        const char *spelled;
        size_t nlen;
        if (!slash) return 0;
        spelled = sh_mb_decl_type(rest, (size_t)(slash - rest));
        if (!spelled) return 0;
        nlen = (size_t)((r + n - 5) - (slash + 1));
        if (nlen == 0) return 0;
        return mb_copy_out(type, tcap, spelled, strlen(spelled)) && mb_name_out(name, slash + 1, nlen, "");
    }
    if (mb_starts(r, "generated/basemodel/") && mb_ends(r, ".bmd6model") && n > 30)
        return mb_copy_out(type, tcap, "baseModel", 9) && mb_name_out(name, r + 20, n - 20 - 10, ".md6mesh");
    if (mb_starts(r, "generated/skeleton/") && mb_ends(r, ".bmd6skl") && n > 27)
        return mb_copy_out(type, tcap, "skeleton", 8) && mb_name_out(name, r + 19, n - 19 - 8, ".md6skl");
    if (mb_starts(r, "cooked/anim/") && mb_ends(r, ".bmd6anim") && n > 21)
        return mb_copy_out(type, tcap, "anim", 4) && mb_name_out(name, r + 12, n - 12 - 9, ".md6anim");
    if (mb_starts(r, "generated/image/") && mb_ends(r, ".bimage") && n > 23)
        return mb_copy_out(type, tcap, "image", 5) && mb_name_out(name, r + 16, n - 16 - 7, "");
    /* generated/swf/<stem>.bswf is the movie a consumer names swf/<stem>.swf. */
    if (mb_starts(r, "generated/swf/") && mb_ends(r, ".bswf") && n > 19)
        return mb_copy_out(type, tcap, "swf", 3) && mb_name_out(name, r + 10, n - 10 - 5, ".swf");
    /* A SnapMap module decl is named by its own path, as a map's moduleName holds it. */
    if (mb_is_module_request(r)) return mb_copy_out(type, tcap, "snapModule", 10) && mb_name_out(name, r, n, "");
    /* A permutation decl (generated/renderprogs/permutations/<program>_<mask>.decl) is named by its request
     * path, the string the permutation lookup passes to DeclFind (VK 0x141910010). It is never registered;
     * it is served when opened and checked with its program (mb_check_renderprogs). */
    if (sh_mb_bank_stem(r, NULL, 0)) cls = "soundBank";
    else if (sh_mb_script_request(r, NULL, NULL) > 0) cls = "script";
    else if (mb_starts(r, "mods/") && strstr(r, "/hands_subweb/") && mb_ends(r, ".decl")) cls = "handsSubweb";
    else if (mb_ends(r, ".bmodel")) cls = "model";
    else if (mb_ends(r, ".bcm")) cls = "cm";
    else if (strstr(r, ".baas_") && !strchr(strstr(r, ".baas_"), '/')) cls = "aas";
    else if (mb_starts(r, "generated/renderprogs/") || mb_starts(r, "generated/spirv/") ||
             mb_ends(r, ".vspv") || mb_ends(r, ".fspv") || mb_ends(r, ".cspv") ||
             mb_ends(r, ".mrpr")) cls = "renderProg";
    else if (mb_starts(r, "generated/discreteanimation/") || mb_ends(r, ".dmodel")) cls = "discreteAnimation";
    /* The mesh a particle stage draws per particle (systemProperties.staticData
     * "<name>.lwo"): the engine opens generated/<name>.pmodel, a vertex list
     * with no reference inside it. */
    else if (mb_ends(r, ".pmodel")) cls = "staticParticleModel";
    else if (mb_starts(r, "generated/anim/")) cls = "anim";
    else if (mb_starts(r, "generated/decalatlas/")) cls = "decalatlas";
    else if (mb_starts(r, "generated/lightatlas/")) cls = "lightatlas";
    else if (mb_starts(r, "generated/transsortatlas/")) cls = "transsortatlas";
    return mb_copy_out(type, tcap, cls, strlen(cls)) && mb_name_out(name, r, n, "");
}

/* The engine's binary name for an extension-differs load: "<root>/<list type>/<stem>.<ext>", stem = name
 * without extension or compression suffix, then every character outside [A-Za-z0-9$./\\] becomes '_' (':' kept at
 * index 1). The product lower-cases what the hook sees. */
/* The engine's binary name as a heap string, or NULL (no stem, or out of memory). */
static char *mb_binary_name(const char *root, const char *list, const char *name, const char *ext)
{
    const char *slash = strrchr(name, '/');
    const char *dot = strrchr(slash ? slash : name, '.');
    const char *dollar = strchr(name, '$');
    size_t stem = dot ? (size_t)(dot - name) : strlen(name), i;
    char *out;
    if (dollar && (size_t)(dollar - name) < stem) stem = (size_t)(dollar - name);
    if (stem == 0) return NULL;
    out = sh_textf("%s/%s/%.*s.%s", root, list, (int)stem, name, ext);
    if (!out) return NULL;
    for (i = 0; out[i]; i++) {
        char c = out[i];
        int keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '$' || c == '.' || c == '/' || c == '\\' || (c == ':' && i == 1);
        c = keep ? c : '_';
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[i] = c;
    }
    return out;
}

/* Some material stages explicitly request a compressed image. Keep its on-disk suffix. */
static char *mb_image_variant(const char *list, const char *name, const char *suffix)
{
    char *base = mb_binary_name("generated", list, name, "bimage"), *variant = NULL;
    if (base) {
        variant = sh_textf("%.*s%s.bimage", (int)(strlen(base) - 7), base, suffix);
        if (variant) mb_lower(variant);
        free(base);
    }
    return variant;
}

static char *mb_own_name(const char *name)
{
    char *out = mb_strdup(name);
    if (out) mb_lower(out);
    return out;
}

/* Put a heap request into out[*k] when it is not NULL. */
static void mb_put_req(char *out[], int *k, int max, char *req)
{
    if (!req) return;
    if (*k < max) out[(*k)++] = req;
    else free(req);
}

void sh_mb_requests_free(char *out[], int count)
{
    int i;
    for (i = 0; out && i < count; i++) { free(out[i]); out[i] = NULL; }
}

char *sh_mb_model_key(const char *name)
{
    size_t n;
    if (!name) return NULL;
    n = strlen(name);
    if (!n || strchr(name, '"') || strchr(name, ' ')) return NULL;
    if (mb_iends(name, n, ".bmodel")) return mb_own_name(name);
    if (!mb_iends(name, n, ".lwo") && !mb_iends(name, n, ".ase") && !mb_iends(name, n, ".ma") &&
        !mb_iends(name, n, ".obj") && !mb_iends(name, n, ".fbx"))
        return NULL;
    return mb_binary_name("cooked", "model", name, "bmodel");
}

int sh_mb_model_keys(const char *name, char *out[], int max)
{
    size_t n;
    int k = 0;
    if (!name || !out || max <= 0) return 0;
    n = strlen(name);
    if (!n || strchr(name, '"') || strchr(name, ' ')) return 0;
    if (mb_iends(name, n, ".bmodel")) { mb_put_req(out, &k, max, mb_own_name(name)); return k; }
    if (!mb_iends(name, n, ".lwo") && !mb_iends(name, n, ".ase") && !mb_iends(name, n, ".ma") &&
        !mb_iends(name, n, ".obj") && !mb_iends(name, n, ".fbx"))
        return 0;
    /* As sh_mb_need_requests resolves a model need: cooked/model/ for
     * authored models, generated/model/ for the md6 collision models the game
     * ships only there. */
    mb_put_req(out, &k, max, mb_binary_name("cooked", "model", name, "bmodel"));
    mb_put_req(out, &k, max, mb_binary_name("generated", "model", name, "bmodel"));
    return k;
}

int sh_mb_editor_time(const char *request)
{
    static const char *const prefixes[] = {
        "generated/decls/snapeditor", "generated/decls/snappropertyinspector", "generated/decls/snappalette",
        "generated/swf/snapmaps/snap_editor", "generated/swf/snapmaps/entity_menu", "generated/swf/snapmaps/list_view",
        NULL
    };
    int i;
    if (!request) return 0;
    for (i = 0; prefixes[i]; ++i) if (!_strnicmp(request, prefixes[i], strlen(prefixes[i]))) return 1;
    return 0;
}

int sh_mb_editor_only(const sh_mb_bundle *bundle)
{
    size_t i;
    if (!bundle || bundle->requirements) return 0;
    if (!bundle->file_count) {
        mbj *extra = bundle->extra ? mbj_parse(bundle->extra, strlen(bundle->extra), NULL) : NULL;
        int layout = mbj_get(extra, "editor") != NULL;
        mbj_free(extra);
        return layout;
    }
    for (i = 0; i < bundle->file_count; i++)
        if (!sh_mb_editor_time(bundle->files[i].request) || strstr(bundle->files[i].request, "/mods/")) return 0;
    return 1;
}

int sh_mb_need_requests(const char *type, const char *name, char *out[], int max)
{
    size_t tl, nl;
    int k = 0;
    if (!type || !name || !name[0] || !out || max <= 0) return 0;
    tl = strlen(type);
    nl = strlen(name);
    if (name[0] == '_') { mb_put_req(out, &k, max, mb_own_name(name)); return k; }
    if (mb_ieq_n(type, tl, "handsSubweb")) {
        mb_put_req(out, &k, max, mb_own_name(name));
        return k;
    }
    if (mb_ieq_n(type, tl, "baseModel")) {
        mb_put_req(out, &k, max, mb_iends(name, nl, ".bmd6model") ? mb_own_name(name)
                                                                  : mb_binary_name("generated", "baseModel", name, "bmd6model"));
        return k;
    }
    if (mb_ieq_n(type, tl, "skeleton")) {
        mb_put_req(out, &k, max, mb_iends(name, nl, ".bmd6skl") ? mb_own_name(name)
                                                                : mb_binary_name("generated", "skeleton", name, "bmd6skl"));
        return k;
    }
    if (mb_ieq_n(type, tl, "anim")) {
        if (mb_iends(name, nl, ".bmd6anim")) { mb_put_req(out, &k, max, mb_own_name(name)); return k; }
        /* cooked/ at load state >= 2, generated/ as the retry form. */
        mb_put_req(out, &k, max, mb_binary_name("cooked", "anim", name, "bmd6anim"));
        mb_put_req(out, &k, max, mb_binary_name("generated", "anim", name, "bmd6anim"));
        return k;
    }
    if (mb_ieq_n(type, tl, "image")) {
        if (mb_iends(name, nl, ".bimage")) { mb_put_req(out, &k, max, mb_own_name(name)); return k; }
        const char *slash = strrchr(name, '/'), *suffix = strchr(slash ? slash : name, '$');
        int decal = nl > 5 && !_strnicmp(name, "mods/", 5);
        if (suffix && suffix[1] && strspn(suffix + 1, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == strlen(suffix + 1)) {
            mb_put_req(out, &k, max, mb_image_variant("image", name, suffix));
            if (decal) mb_put_req(out, &k, max, mb_image_variant("decalatlas", name, suffix));
        }
        mb_put_req(out, &k, max, mb_binary_name("generated", "image", name, "bimage"));
        if (decal) mb_put_req(out, &k, max, mb_binary_name("generated", "decalatlas", name, "bimage"));
        return k;
    }
    if (mb_ieq_n(type, tl, "lightatlas")) {
        mb_put_req(out, &k, max, mb_binary_name("generated", "lightatlas", name, "bimage"));
        return k;
    }
    if (mb_ieq_n(type, tl, "model")) {
        if (mb_iends(name, nl, ".bmodel")) { mb_put_req(out, &k, max, mb_own_name(name)); return k; }
        /* cooked/model/ for authored models; the md6 collision models (md6/.../collision/<x>.lwo, named by
         * the death-collision entities) ship only as generated/model/md6/... beside generated/cm/md6/...,
         * and 13954591 holds no cooked/model/md6/ row. */
        mb_put_req(out, &k, max, mb_binary_name("cooked", "model", name, "bmodel"));
        mb_put_req(out, &k, max, mb_binary_name("generated", "model", name, "bmodel"));
        return k;
    }
    if (mb_ieq_n(type, tl, "discreteAnimation")) {
        mb_put_req(out, &k, max, mb_iends(name, nl, ".dmodel") ? mb_own_name(name)
                                                                : mb_binary_name("generated", "discreteanimation", name, "dmodel"));
        return k;
    }
    if (mb_ieq_n(type, tl, "cm") && mb_starts(name, "generated/cm/") && mb_iends(name, nl, ".bcm")) {
        mb_put_req(out, &k, max, mb_own_name(name));
        return k;
    }
    if (mb_ieq_n(type, tl, "swf")) {
        /* A movie named swf/<stem>.swf is served as generated/swf/<stem>.bswf,
         * the inverse of sh_mb_logical_name (no character is replaced). */
        const char *slash = strrchr(name, '/'), *dot = strrchr(slash ? slash : name, '.');
        size_t stem = dot ? (size_t)(dot - name) : nl;
        char *req;
        if (stem > 4 && mb_ieq_n(name, 4, "swf/")) { name += 4; stem -= 4; }
        req = sh_textf("generated/swf/%.*s.bswf", (int)stem, name);
        if (req) mb_lower(req);
        mb_put_req(out, &k, max, req);
        return k;
    }
    if (sh_mb_decl_type(type, tl)) {
        char *req = sh_textf("generated/decls/%s/%s.decl", type, name);
        if (req) mb_lower(req);
        mb_put_req(out, &k, max, req);
        return k;
    }
    return 0;
}

void sh_mb_row_strings(const char *extra, sh_json_object *english)
{
    sh_json_object root = {0}, strings = {0};
    memset(english, 0, sizeof *english);
    if (extra && sh_json_parse_object(extra, strlen(extra), MB_JSON_DEPTH, &root)) {
        const char *all = sh_json_object_get(&root, "strings");
        if (all && sh_json_parse_object(all, strlen(all), MB_JSON_DEPTH, &strings)) {
            const char *en = sh_json_object_get(&strings, "en");
            if (en) (void)sh_json_parse_object(en, strlen(en), MB_JSON_DEPTH, english);
        }
    }
    sh_json_object_free(&strings);
    sh_json_object_free(&root);
}

char *sh_mb_row_title(const sh_json_object *english, const char *salt, const char *tag)
{
    if (!tag || !english->count) return NULL;
    if (!_strnicmp(tag, "#str_", 5)) tag += 5;
    size_t prefix = strlen(salt);
    for (size_t i = 0; i < english->count; i++) {
        const sh_json_member *m = &english->members[i];
        const char *k = m->key;
        if (_stricmp(k, tag) && (!prefix || _strnicmp(k, salt, prefix) || k[prefix] != '_' ||
            _stricmp(k + prefix + 1, tag))) continue;
        size_t len = strlen(m->value_json);
        char *title = malloc(len + 1);
        if (title && sh_json_decode_string(m->value_json, len, title, len + 1, NULL)) return title;
        free(title);
    }
    return NULL;
}

char *sh_mb_strip_key(const char *in)
{
    size_t n, i;
    if (!in) return NULL;
    n = strlen(in);
    for (i = 0; i + 5 < n; i++) {
        const char *seg, *end;
        char *out;
        size_t head, tail;
        if (i && in[i - 1] != '/') continue;
        if (_strnicmp(in + i, "mods/", 5) != 0) continue;
        seg = in + i + 5;
        end = strchr(seg, '/');
        if (!end || end == seg || !end[1]) continue;
        head = i;
        tail = strlen(end + 1);
        out = (char *)malloc(head + tail + 1);
        if (!out) return NULL;
        memcpy(out, in, head);
        memcpy(out + head, end + 1, tail + 1);
        mb_lower(out);
        return out;
    }
    return NULL;
}

/* ------------------------------------------------------- decl scanning ---- */
/* A lexical pass over decl text that records references; it is not a parser and accepts anything the
 * structural check admits. Tokens are quoted strings (no escapes: the engine's decl lexer keeps
 * backslashes), words, braces, '=', ';', ',' and skipped groups; mb_scan_value holds the scanned keys. */

typedef struct mb_tok { int kind; const char *p; size_t n; } mb_tok;
enum { TK_END, TK_WORD, TK_STR, TK_LBRACE, TK_RBRACE, TK_EQ, TK_SEMI, TK_COMMA, TK_GROUP };

static mb_tok mb_next_tok(const unsigned char *t, size_t len, size_t *pos)
{
    mb_tok k = { TK_END, NULL, 0 };
    size_t i = *pos;
    for (;;) {
        while (i < len && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n')) i++;
        if (i + 1 < len && t[i] == '/' && t[i + 1] == '/') {
            while (i < len && t[i] != '\n') i++;
            continue;
        }
        if (i + 1 < len && t[i] == '/' && t[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(t[i] == '*' && t[i + 1] == '/')) i++;
            i = i + 2 <= len ? i + 2 : len;
            continue;
        }
        break;
    }
    if (i >= len) { *pos = len; return k; }
    switch (t[i]) {
    case '"': {
        size_t s = ++i;
        while (i < len && t[i] != '"' && t[i] != '\n') i++;
        k.kind = TK_STR; k.p = (const char *)t + s; k.n = i - s;
        if (i < len && t[i] == '"') i++;
        break;
    }
    case '{': k.kind = TK_LBRACE; i++; break;
    case '}': k.kind = TK_RBRACE; i++; break;
    case '=': k.kind = TK_EQ; i++; break;
    case ';': k.kind = TK_SEMI; i++; break;
    case ',': k.kind = TK_COMMA; i++; break;
    case '(': {
        int depth = 0;
        size_t start = i + 1;
        while (i < len) {
            if (t[i] == '(') depth++;
            else if (t[i] == ')' && --depth == 0) { i++; break; }
            i++;
        }
        k.kind = TK_GROUP;
        k.p = (const char *)t + start;
        k.n = i > start ? i - start - 1 : 0;
        break;
    }
    default: {
        size_t s = i;
        while (i < len && !strchr(" \t\r\n{}=;,\"()", t[i])) i++;
        if (i == s) i++;   /* a stray ')' */
        k.kind = TK_WORD; k.p = (const char *)t + s; k.n = i - s;
        break;
    }
    }
    *pos = i;
    return k;
}

typedef struct mb_scan {
    const char *decl_type;
    int is_md6, is_sedef, is_material, is_animweb, is_fx, is_emitter, is_entitydef;
    sh_mb_need_fn fn, optional;
    void *ctx;
    const char *block[MB_SCAN_DEPTH];
    size_t block_n[MB_SCAN_DEPTH];
    int depth;
    mb_tok render_model, clip_name, clip_type;
} mb_scan;

/* 1 when a referenced name is a mod's ("mods/...") or one the Graphics SDK derives ("snapmapplus/..." or
 * "snapmapplus_sdk_..."). */
static int mb_sdk_or_mod(const char *v, size_t vn)
{
    return (vn > 5 && mb_ieq_n(v, 5, "mods/")) || (vn > 12 && mb_ieq_n(v, 12, "snapmapplus/")) ||
           (vn > 16 && mb_ieq_n(v, 16, "snapmapplus_sdk_"));
}

static int mb_in_block(const mb_scan *sc, const char *name)
{
    int i;
    for (i = 0; i < sc->depth && i < MB_SCAN_DEPTH; i++)
        if (sc->block[i] && mb_ieq_n(sc->block[i], sc->block_n[i], name)) return 1;
    return 0;
}

static void mb_scan_af_shape(mb_scan *sc, const unsigned char *text, size_t len, size_t pos)
{
    mb_tok args = mb_next_tok(text, len, &pos), model;
    char *name, *request;
    size_t first = 0;
    if (args.kind != TK_GROUP) return;
    model = mb_next_tok((const unsigned char *)args.p, args.n, &first);
    if (model.kind != TK_STR || !model.n) return;
    name = sh_textn(model.p, model.n);
    request = name ? mb_binary_name("generated", "cm", name, "bcm") : NULL;
    if (request) sc->fn(sc->ctx, "cm", request, strlen(request));
    free(request);
    free(name);
}

typedef struct mb_ref_field {
    const char *owner, *field, *type;
    int list;
} mb_ref_field;

static const mb_ref_field MB_REF_FIELDS[] = {
#include "mod_asset_fields.inc"
};

static const char *mb_reflected_field(const char *owner, const char *field, size_t len, int list)
{
    size_t lo = 0, hi = sizeof MB_REF_FIELDS / sizeof *MB_REF_FIELDS;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const mb_ref_field *row = &MB_REF_FIELDS[mid];
        int cmp = strcmp(owner, row->owner);
        if (!cmp) {
            size_t n = strlen(row->field);
            cmp = _strnicmp(field, row->field, len < n ? len : n);
            if (!cmp) cmp = len < n ? -1 : len > n ? 1 : list - row->list;
        }
        if (!cmp) return row->type;
        if (cmp < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

static const char *mb_asset_field(const mb_scan *sc, const char *key, size_t len)
{
    int list = len > 5 && mb_ieq_n(key, 5, "item[") && sc->depth > 0 && sc->depth <= MB_SCAN_DEPTH;
    const char *type = list ? mb_reflected_field(sc->decl_type, sc->block[sc->depth-1], sc->block_n[sc->depth-1], 1)
                            : mb_reflected_field(sc->decl_type, key, len, 0);
    if (type) return type;
    if (sc->is_md6 && mb_ieq_n(key, len, "sound")) return "sound";
    if (sc->is_md6 && mb_ieq_n(key, len, "rumble")) return "rumble";
    if (sc->is_entitydef) {
        if (mb_ieq_n(key, len, "componentDecl") && mb_in_block(sc, "aiConstants") && mb_in_block(sc, "components") &&
            sc->depth > 0 && sc->depth <= MB_SCAN_DEPTH) {
            static const char *const types[] = {
#include "mod_ai_component_types.inc"
            };
            const char *p = sc->block[sc->depth-1];
            size_t n = sc->block_n[sc->depth-1], index = 0, i = 4;
            if (n < 6 || n > 7 || !mb_ieq_n(p, 4, "ptr[") || p[n-1] != ']') return NULL;
            for (; i+1 < n; i++) {
                if (p[i] < '0' || p[i] > '9') return NULL;
                index = index * 10 + (size_t)(p[i]-'0');
            }
            return index < sizeof types / sizeof *types ? types[index] : NULL;
        }
        if (mb_ieq_n(key, len, "inventoryDecl") && mb_in_block(sc, "startingInventory")) return "inventory";
        if (mb_ieq_n(key, len, "decl")) {
            if (mb_in_block(sc, "behaviors")) return "aiBehavior";
            if (mb_in_block(sc, "threatManagementDecls")) return "aiThreatManagement";
        }
        if (len > 8 && mb_ieq_n(key, 8, "animwebs") && key[8] == '[' && mb_in_block(sc, "animWebs")) return "animWeb";
        if (mb_in_block(sc, "actorConstants") &&
            ((len >= 19 && mb_ieq_n(key, 19, "footstepEffectTable") && (len == 19 || key[19] == '_')) ||
             (len >= 20 && mb_ieq_n(key, 20, "ledgeGrabEffectTable") && (len == 20 || key[20] == '_'))))
            return "projectileImpactEffect";
    }
    return NULL;
}

/* The native breakable grammar accepts unquoted paths, including Windows separators. */
static void mb_breakable_need(mb_scan *sc, const char *type, const mb_tok *value)
{
    if (!value->n || value->p[0] == '_') return;
    if (!memchr(value->p, '\\', value->n)) {
        sc->optional(sc->ctx, type, value->p, value->n);
    } else {
        char *name = sh_textn(value->p, value->n);
        size_t i;
        if (!name) return;
        for (i = 0; i < value->n; i++) if (name[i] == '\\') name[i] = '/';
        sc->optional(sc->ctx, type, name, value->n);
        free(name);
    }
}

static void mb_scan_value(mb_scan *sc, const mb_tok *key, const mb_tok *val)
{
    const char *k = key->p, *v = val->p;
    size_t kn = key->n, vn = val->n;
    int quoted = val->kind == TK_STR;
    const char *parent = sc->depth > 0 && sc->depth <= MB_SCAN_DEPTH ? sc->block[sc->depth - 1] : NULL;
    size_t parent_n = sc->depth > 0 && sc->depth <= MB_SCAN_DEPTH ? sc->block_n[sc->depth - 1] : 0;
    if (sc->is_animweb && key->kind == TK_STR && parent &&
        (mb_ieq_n(parent, parent_n, "modelInfos") || mb_ieq_n(parent, parent_n, "models"))) {
        /* modelInfos { "<md6>" "<alias>" ... } pairs; models { "<md6>" ... } a list. */
        if (mb_iends(k, kn, ".md6")) sc->fn(sc->ctx, "md6Def", k, kn);
        if (quoted && vn && mb_ieq_n(parent, parent_n, "models") && mb_iends(v, vn, ".md6")) sc->fn(sc->ctx, "md6Def", v, vn);
        return;
    }
    if (vn == 0 || v[0] == '_') return;
    if (sc->optional && !strcmp(sc->decl_type, "breakable") && (quoted || val->kind == TK_WORD)) {
        const char *type = NULL;
        if (sc->depth == 1 && mb_ieq_n(k, kn, "model")) type = "discreteAnimation";
        else if (parent && sc->depth == 2 && (mb_ieq_n(parent, parent_n, "explosion") ||
                 mb_ieq_n(parent, parent_n, "trail") || mb_ieq_n(parent, parent_n, "decal")))
            type = mb_reflected_field("breakable", k, kn, 0);
        if (type) { mb_breakable_need(sc, type, val); return; }
    }
    if (sc->is_material && mb_iends(k, kn, "program") && (quoted || val->kind == TK_WORD)) {
        sc->fn(sc->ctx, "renderProg", v, vn);
        return;
    }
    if (sc->is_material && (quoted || val->kind == TK_WORD) &&
        (mb_ieq_n(k, kn, "lightprojectmap") || mb_ieq_n(k, kn, "lightfalloffmap"))) {
        size_t i = vn;
        while (i && !isspace((unsigned char)v[i - 1])) --i;
        if (i < vn && v[i] != '_') sc->fn(sc->ctx, "lightatlas", v + i, vn - i);
        return;
    }
    /* A material's register program names a table the Graphics SDK derived (sdkvalues.c: `temp5
     * snapmapplus_sdk_<hex>[temp2]`): the table is a need. Stock tables in expressions stay unscanned. */
    if (!quoted && sc->is_material && val->kind == TK_WORD) {
        const char *t = NULL;
        size_t i, pn = strlen("snapmapplus_sdk_");
        for (i = 0; i + pn <= vn; i++)
            if (!_strnicmp(v + i, "snapmapplus_sdk_", pn) && (i == 0 || !isalnum((unsigned char)v[i - 1]))) { t = v + i; break; }
        if (t) {
            size_t tn = 0;
            while (t + tn < v + vn && (isalnum((unsigned char)t[tn]) || t[tn] == '_')) tn++;
            sc->fn(sc->ctx, "table", t, tn);
            return;
        }
    }
    /* A compiled look writes the layerparms image unquoted; the build must see it as it sees a quoted one */
    if (!quoted && sc->is_material && mb_ieq_n(k, kn, "layerparms")) { sc->fn(sc->ctx, "image", v, vn); return; }
    /* A look's keys the compiler passes through as the author wrote them (a particle look's transmap, a base
     * surface's maps) may be bare words: a bare mod image path is the same need a quoted one is. */
    if (!quoted && sc->is_material && val->kind == TK_WORD && vn > 5 && mb_ieq_n(v, 5, "mods/") &&
        (mb_iends(k, kn, "map") || mb_iends(k, kn, "mask") || (kn > 18 && mb_ieq_n(k, 18, "multilayerextramap")))) {
        sc->fn(sc->ctx, "image", v, vn);
        return;
    }
    if (sc->is_material && sc->optional && (quoted || val->kind == TK_WORD) &&
        (mb_ieq_n(k, kn, "transmap") || (kn > 8 && mb_ieq_n(k, 8, "transmap") && k[8] >= '0' && k[8] <= '9'))) {
        size_t i = 8;
        while (i < kn && k[i] >= '0' && k[i] <= '9') i++;
        if (i == kn) sc->optional(sc->ctx, "image", v, vn);
    }
    if (!quoted) return;
    if (sc->depth == 1 && mb_ieq_n(k, kn, "inherit")) {
        if (vn > 5 && mb_ieq_n(v, 5, "mods/")) sc->fn(sc->ctx, sc->decl_type, v, vn);
        else if (sc->optional) sc->optional(sc->ctx, sc->decl_type, v, vn);
        return;
    }
    if (sc->is_entitydef && sc->optional && parent && sc->depth == 3 &&
        mb_ieq_n(sc->block[1], sc->block_n[1], "edit")) {
        if (mb_ieq_n(parent, parent_n, "renderModelInfo") && mb_ieq_n(k, kn, "model")) sc->render_model = *val;
        if (mb_ieq_n(parent, parent_n, "clipModelInfo")) {
            if (mb_ieq_n(k, kn, "type")) sc->clip_type = *val;
            if (mb_ieq_n(k, kn, "clipModelName")) sc->clip_name = *val;
        }
    }
    if (sc->optional) {
        const char *type = mb_asset_field(sc, k, kn);
        if (type) sc->optional(sc->ctx, type, v, vn);
    }
    if (sc->optional && sc->is_fx && parent && mb_ieq_n(parent, parent_n, "modelParms") &&
        mb_ieq_n(k, kn, "modelName") && !mb_iends(v, vn, ".md6")) {
        sc->optional(sc->ctx, "model", v, vn);
        return;
    }
    if (sc->is_animweb && mb_ieq_n(k, kn, "name") && mb_iends(v, vn, ".md6anim")) {
        sc->fn(sc->ctx, "anim", v, vn);
        return;
    }
    if (sc->is_fx) {
        /* An effect spawns its particles and ribbons by decl name. */
        if (mb_ieq_n(k, kn, "declPrt")) { sc->fn(sc->ctx, "particle", v, vn); return; }
        if (mb_ieq_n(k, kn, "declRibbon")) { sc->fn(sc->ctx, "ribbon", v, vn); return; }
        if (mb_ieq_n(k, kn, "lightMtr") || mb_ieq_n(k, kn, "decalMtr")) { sc->fn(sc->ctx, "material", v, vn); return; }
        if (mb_ieq_n(k, kn, "triggerDef")) { sc->fn(sc->ctx, "entityDef", v, vn); return; }
        if (mb_ieq_n(k, kn, "damageDecl")) { sc->fn(sc->ctx, "damage", v, vn); return; }
        /* The tables, flares and envs an effect names, when they are the mod's or the product's (the Graphics SDK's
         * derived ones: snapmapplus_sdk_<hex>, snapmapplus/sdk/<hex>); the game's own stay unscanned. */
        if (mb_sdk_or_mod(v, vn)) {
            if (mb_ieq_n(k, kn, "intensityTable") || mb_ieq_n(k, kn, "sizeTable") || mb_ieq_n(k, kn, "customTable1") ||
                mb_ieq_n(k, kn, "customTable2") || (kn > 11 && mb_ieq_n(k, 11, "offsetTable")) ||
                (kn > 11 && mb_ieq_n(k, 11, "rotateTable"))) { sc->fn(sc->ctx, "table", v, vn); return; }
            if (mb_ieq_n(k, kn, "declFlare")) { sc->fn(sc->ctx, "flare", v, vn); return; }
            if (mb_ieq_n(k, kn, "declEnv")) { sc->fn(sc->ctx, "env", v, vn); return; }
            if (mb_ieq_n(k, kn, "overlay")) { sc->fn(sc->ctx, "material", v, vn); return; }
        }
    }
    if (sc->is_emitter && mb_ieq_n(k, kn, "material")) { sc->fn(sc->ctx, "material", v, vn); return; }
    /* a particle decl's curve tables (edit.tableDecls item[N]), the mod's or the product's */
    if (sc->is_emitter && parent && mb_ieq_n(parent, parent_n, "tableDecls") && kn > 5 && mb_ieq_n(k, 5, "item[") &&
        mb_sdk_or_mod(v, vn)) {
        sc->fn(sc->ctx, "table", v, vn);
        return;
    }
    if (sc->is_entitydef && mb_iends(v, vn, ".swf")) { sc->fn(sc->ctx, "swf", v, vn); return; }
    if (sc->is_md6) {
        if (mb_ieq_n(k, kn, "mesh")) { sc->fn(sc->ctx, "baseModel", v, vn); return; }
        if (mb_ieq_n(k, kn, "skeleton")) { sc->fn(sc->ctx, "skeleton", v, vn); return; }
        if (mb_ieq_n(k, kn, "anim")) { sc->fn(sc->ctx, "anim", v, vn); return; }
    }
    if (mb_ieq_n(k, kn, "model") || mb_ieq_n(k, kn, "renderModelName")) {
        if (sc->optional && mb_iends(v, vn, ".break")) { sc->optional(sc->ctx, "breakable", v, vn - 6); return; }
        if (mb_iends(v, vn, ".md6")) sc->fn(sc->ctx, "md6Def", v, vn);
        else if (mb_iends(v, vn, ".lwo") || mb_iends(v, vn, ".ase") || mb_iends(v, vn, ".ma") ||
                 mb_iends(v, vn, ".obj") || mb_iends(v, vn, ".fbx") || mb_iends(v, vn, ".bmodel"))
            sc->fn(sc->ctx, "model", v, vn);
        return;
    }
    if (mb_ieq_n(k, kn, "md6Def")) { sc->fn(sc->ctx, "md6Def", v, vn); return; }
    /* A sound decl a mod provides: stock names are Wwise events registered
     * from the events file, not files, so only a mods/ name is a need. */
    if ((mb_ieq_n(k, kn, "soundShader") || mb_ieq_n(k, kn, "sound")) && vn > 5 && mb_ieq_n(v, 5, "mods/")) {
        sc->fn(sc->ctx, "sound", v, vn);
        return;
    }
    /* DOOM's own event, named by itself: not a need (no file), but the stock-bank question asks about it */
    if ((mb_ieq_n(k, kn, "soundShader") || mb_ieq_n(k, kn, "sound")) && vn > 5 &&
        (mb_ieq_n(v, 5, "play_") || mb_ieq_n(v, 5, "stop_"))) {
        sc->fn(sc->ctx, MB_SOUND_EVENT, v, vn);
        return;
    }
    /* renderModelInfo customMaterial names the material the decl's model is
     * drawn with, so the plan registers it before the entityDef that names it. */
    if (mb_ieq_n(k, kn, "customMaterial")) { sc->fn(sc->ctx, "material", v, vn); return; }
    if (mb_ieq_n(k, kn, "entityDef")) { sc->fn(sc->ctx, "entityDef", v, vn); return; }
    if (parent && mb_ieq_n(parent, parent_n, "buildGameRefEntityDefs") && kn > 5 && mb_ieq_n(k, 5, "item[")) {
        sc->fn(sc->ctx, "entityDef", v, vn);
        return;
    }
    if (sc->is_sedef && mb_ieq_n(k, kn, "previewImage")) { sc->fn(sc->ctx, "material", v, vn); return; }
    if (sc->is_material && (mb_iends(k, kn, "map") || mb_iends(k, kn, "mask") ||
                            mb_ieq_n(k, kn, "editorimage") || mb_ieq_n(k, kn, "qer_editorimage") ||
                            mb_ieq_n(k, kn, "layerparms") || (kn > 18 && mb_ieq_n(k, 18, "multilayerextramap")))) {
        sc->fn(sc->ctx, "image", v, vn);
    }
}

static void mb_scan_refs(const char *decl_type, const unsigned char *text, size_t len, sh_mb_need_fn optional,
                      sh_mb_need_fn fn, void *ctx)
{
    mb_scan sc;
    mb_tok key = { TK_END, NULL, 0 }, t;
    size_t pos = 0;
    enum { EXPECT_KEY, AFTER_KEY, AFTER_VALUE } state = EXPECT_KEY;
    if (!decl_type || !text || !fn) return;
    memset(&sc, 0, sizeof sc);
    sc.decl_type = decl_type;
    sc.is_md6 = strcmp(decl_type, "md6Def") == 0;
    sc.is_sedef = strcmp(decl_type, "snapEditorEntityDef") == 0;
    sc.is_material = strcmp(decl_type, "material") == 0 || strcmp(decl_type, "material2") == 0;
    sc.is_animweb = strcmp(decl_type, "animWeb") == 0;
    sc.is_fx = strcmp(decl_type, "fx") == 0;
    sc.is_emitter = strcmp(decl_type, "particle") == 0 || strcmp(decl_type, "ribbon") == 0;
    sc.is_entitydef = strcmp(decl_type, "entityDef") == 0;
    sc.fn = fn;
    sc.optional = optional;
    sc.ctx = ctx;
    for (;;) {
        t = mb_next_tok(text, len, &pos);
        if (t.kind == TK_END) break;
        switch (t.kind) {
        case TK_LBRACE:
            if (sc.depth < MB_SCAN_DEPTH) {
                int named = state != EXPECT_KEY && key.p != NULL;
                sc.block[sc.depth] = named ? key.p : "";
                sc.block_n[sc.depth] = named ? key.n : 0;
            }
            sc.depth++;
            state = EXPECT_KEY;
            key.p = NULL;
            break;
        case TK_RBRACE:
            if (state == AFTER_KEY && key.p) {
                mb_tok none = { TK_STR, key.p + key.n, 0 };
                mb_scan_value(&sc, &key, &none);
            }
            if (sc.depth > 0) sc.depth--;
            state = EXPECT_KEY;
            key.p = NULL;
            break;
        case TK_EQ:
            break;
        case TK_SEMI:
        case TK_COMMA:
            state = EXPECT_KEY;
            key.p = NULL;
            break;
        case TK_GROUP:
            if (state == AFTER_KEY) state = AFTER_VALUE;
            break;
        case TK_WORD:
        case TK_STR:
            if (sc.optional && !strcmp(sc.decl_type, "breakable") && sc.depth == 3 &&
                mb_ieq_n(sc.block[1], sc.block_n[1], "decal")) {
                const char *type = mb_reflected_field("breakable", sc.block[2], sc.block_n[2], 1);
                if (type) { mb_breakable_need(&sc, type, &t); break; }
            }
            if (state == AFTER_KEY && key.p) {
                if (!strcmp(sc.decl_type, "articulatedFigure") && mb_ieq_n(key.p, key.n, "model") &&
                    mb_ieq_n(t.p, t.n, "custom") && mb_in_block(&sc, "body"))
                    mb_scan_af_shape(&sc, text, len, pos);
                mb_scan_value(&sc, &key, &t);
                state = AFTER_VALUE;
            } else {
                key = t;
                state = AFTER_KEY;
            }
            break;
        }
    }
    if (sc.is_entitydef && sc.optional) {
        mb_tok model = {0};
        if (!sc.clip_type.p || mb_ieq_n(sc.clip_type.p, sc.clip_type.n, "CLIPMODEL_RENDERMODEL"))
            model = sc.render_model;
        else if (mb_ieq_n(sc.clip_type.p, sc.clip_type.n, "CLIPMODEL_CUSTOM")) model = sc.clip_name;
        if (model.n && !mb_iends(model.p, model.n, ".md6")) {
            char *name = sh_textn(model.p, model.n);
            char *request = name ? mb_binary_name("generated", "cm", name, "bcm") : NULL;
            if (request) sc.optional(sc.ctx, "cm", request, strlen(request));
            free(request);
            free(name);
        }
    }
}

void sh_mb_scan_needs(const char *decl_type, const unsigned char *text, size_t len, sh_mb_need_fn fn, void *ctx)
{
    mb_scan_refs(decl_type, text, len, NULL, fn, ctx);
}

/* A bare (unquoted) word naming a mod resource whose name holds '-'. The engine's breakable and material
 * lexers end a bare word at '-', so `fx mods/<salt>/fx/x-y` reaches the game as two tokens and the decl
 * falls back to defaults. A decl name is therefore quoted; a raw file (an image, a model) may instead use
 * '_', the spelling the engine derives its path with. A salt itself never has '-'. */
int sh_mb_scan_bare_hyphen(const unsigned char *text, size_t len, sh_mb_bare_fn fn, void *ctx)
{
    size_t pos = 0, counted = 0;
    int line = 1, found = 0;
    if (!text) return 0;
    for (;;) {
        mb_tok t = mb_next_tok(text, len, &pos);
        size_t at;
        if (t.kind == TK_END) break;
        if (t.kind != TK_WORD || t.n <= 5 || !mb_ieq_n(t.p, 5, "mods/") || !memchr(t.p, '-', t.n)) continue;
        at = (size_t)((const unsigned char *)t.p - text);
        for (; counted < at; counted++) if (text[counted] == '\n') line++;
        found++;
        if (fn) fn(ctx, line, t.p, t.n);
    }
    return found;
}

/* ------------------------------------------------------ bundle helpers ---- */

static void mb_error(sh_mb_bundle *b, const char *fmt, ...)
{
    va_list ap;
    if (b->errors++ == 0) {
        va_start(ap, fmt);
        free(b->first_cause);
        b->first_cause = sh_vtextf(fmt, ap);
        va_end(ap);
    }
}

const char *sh_mb_first_cause(const sh_mb_bundle *b)
{
    if (b && b->first_cause) return b->first_cause;
    return b && b->errors ? "out of memory" : "";
}

const char *sh_mb_first_warning(const sh_mb_bundle *b) { return b && b->first_warning ? b->first_warning : ""; }
const char *sh_mb_state_cause(const sh_mb_bundle *b) { return b && b->state_cause ? b->state_cause : ""; }

static int mb_set_text(char **dst, const char *text)
{
    char *copy = NULL;
    if (text && !(copy = mb_strdup(text))) return 0;
    free(*dst);
    *dst = copy;
    return 1;
}

int sh_mb_set_first_cause(sh_mb_bundle *b, const char *text) { return b && mb_set_text(&b->first_cause, text); }
int sh_mb_set_state_cause(sh_mb_bundle *b, const char *text) { return b && mb_set_text(&b->state_cause, text); }

typedef struct mb_bare_ctx { sh_mb_bundle *b; const sh_mb_file *f; } mb_bare_ctx;

static sh_mb_look_fn volatile g_mb_look;

void sh_mb_set_look_compiler(sh_mb_look_fn fn) { InterlockedExchangePointer((PVOID volatile *)&g_mb_look, (PVOID)fn); }

static sh_mb_sdk_fn volatile g_mb_sdk;

void sh_mb_set_sdk_compiler(sh_mb_sdk_fn fn) { InterlockedExchangePointer((PVOID volatile *)&g_mb_sdk, (PVOID)fn); }

static sh_mb_speech_fn volatile g_mb_speech;

void sh_mb_set_speech_baker(sh_mb_speech_fn fn) { InterlockedExchangePointer((PVOID volatile *)&g_mb_speech, (PVOID)fn); }

static void mb_bare_cb(void *context, int line, const char *name, size_t len)
{
    mb_bare_ctx *c = (mb_bare_ctx *)context;
    mb_error(c->b, "%s line %d: '%.*s' is written without quotes and contains '-', which the game splits at the "
                   "hyphen; quote it (a decl name), or for a raw file use '_'", c->f->path, line, (int)len, name);
}

static void mb_warn(sh_mb_bundle *b, const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (b->warnings++ == 0 && line) b->first_warning = mb_strdup(line);
    if (!line) return;
    if (b->warning_list_count == b->warning_list_cap) {
        size_t cap = b->warning_list_cap ? b->warning_list_cap * 2 : 8;
        char **grown = (char **)realloc(b->warning_list, sizeof(char *) * cap);
        if (!grown) { free(line); return; }
        b->warning_list = grown;
        b->warning_list_cap = cap;
    }
    b->warning_list[b->warning_list_count++] = line;
}

struct mb_cache;
static void mb_cache_free(struct mb_cache *c);

static void mb_file_free(sh_mb_file *f)
{
    size_t i;
    free(f->path);
    free(f->request);
    free(f->ptype);
    free(f->pname);
    free(f->stock_source);
    free(f->edit);
    for (i = 0; i < f->need_count; i++) { free(f->needs[i].type); free(f->needs[i].name); }
    free(f->needs);
    for (i = 0; i < f->event_count; i++) free(f->events[i]);
    free(f->events);
    free(f->bank_ids);
    free(f->bank_sums);
}

void sh_mb_free(sh_mb_bundle *b)
{
    size_t i;
    if (!b) return;
    for (i = 0; i < b->file_count; i++) mb_file_free(&b->files[i]);
    free(b->files);
    for (i = 0; i < b->shadow_count; i++) free(b->shadows[i]);
    free(b->shadows);
    for (i = 0; i < b->units_of_count; i++) free(b->units_of[i]);
    free(b->units_of);
    free(b->name);
    free(b->author);
    free(b->homepage);
    free(b->requirements);
    free(b->campaign_cvars);
    free(b->unit_source);
    free(b->updated_source);
    free(b->extra);
    free(b->canonical);
    free(b->registries);
    free(b->scripts);
    free(b->edits);
    for (i = 0; i < b->note_count; i++) free(b->notes[i]);
    free(b->notes);
    for (i = 0; i < b->warning_list_count; i++) free(b->warning_list[i]);
    free(b->warning_list);
    free(b->first_cause);
    free(b->first_warning);
    free(b->state_cause);
    sh_ma_keys_free(b->own_keys, b->own_key_count);
    mb_cache_free((struct mb_cache *)b->file_cache);
    memset(b, 0, sizeof *b);
}

/* The text of one of the mod's own files as the engine reads it (modauthor.h): every name of the mod written as the
 * engine names it. Takes `raw` (from mb_read_wfile) and returns the text to read (raw itself, or a new heap block
 * with raw freed), *len updated; NULL when out of memory (raw freed). */
static unsigned char *mb_engine_text(const sh_mb_bundle *b, unsigned char *raw, size_t *len)
{
    sh_ma_keys keys;
    size_t n = 0;
    char *t;
    unsigned char *out;
    if (!raw || !b->id[0]) return raw;
    keys.keys = b->own_keys;
    keys.count = b->own_key_count;
    t = sh_ma_text(b->id, (const char *)raw, *len, sh_ma_keys_has, &keys, &n);
    if (!t) {
        if (n == (size_t)-1) { free(raw); return NULL; }
        return raw;
    }
    out = (unsigned char *)t;   /* malloc'd and NUL-terminated, as mb_read_wfile's */
    *len = n;
    free(raw);
    return out;
}

/* One report line of the build (sh_mb_bundle.notes). */
static void mb_note(sh_mb_bundle *b, const char *fmt, ...)
{
    va_list ap;
    char *copy;
    va_start(ap, fmt);
    copy = sh_vtextf(fmt, ap);
    va_end(ap);
    if (!copy) return;
    if (b->note_count == b->note_cap) {
        size_t cap = b->note_cap ? b->note_cap * 2 : 8;
        char **grown = (char **)realloc(b->notes, sizeof(char *) * cap);
        if (!grown) { free(copy); return; }
        b->notes = grown;
        b->note_cap = cap;
    }
    b->notes[b->note_count++] = copy;
}


void sh_mb_classes_text(const sh_mb_classes *c, char *out, size_t cap)
{
    if (!out || !cap) return;
    if (!c) { out[0] = 0; return; }
    _snprintf_s(out, cap, _TRUNCATE, "%u adds, %u borrows, %u edits, %u replaces, %u editor, %u surfaces", c->adds,
                c->borrows, c->edits, c->replaces, c->editor, c->surfaces);
}


/* The engine's cooked spelling of a name (mb_binary_name): every character
 * outside [A-Za-z0-9$./\] becomes '_', lower-cased (malloc'd). */
static char *mb_cooked_key(const char *in)
{
    char *out = mb_strdup(in);
    size_t i;
    for (i = 0; out && out[i]; i++) {
        char c = out[i];
        int keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '$' || c == '.' ||
                   c == '/' || c == '\\';
        c = keep ? c : '_';
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[i] = c;
    }
    return out;
}

static int mb_name_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
           c == '.' || c == '$';
}

/* At t[i]: "mods/<f>" in any case, not inside a longer name on either side
 * ('/' or any character that cannot continue a name follows). The matched
 * length, or 0. */
static size_t mb_rekey_at(const char *t, size_t n, size_t i, const char *f)
{
    size_t fl = strlen(f), end = i + 5 + fl;
    if (!fl || end > n || _strnicmp(t + i, "mods/", 5) != 0 || _strnicmp(t + i + 5, f, fl) != 0) return 0;
    if (i > 0 && mb_name_char((unsigned char)t[i - 1])) return 0;
    if (end < n && t[end] != '/' && mb_name_char((unsigned char)t[end])) return 0;
    return 5 + fl;
}

size_t sh_mb_rekey_text(const char *t, size_t n, const char *folder, const char *key, char **out, size_t *out_len)
{
    char *cooked;
    const char *forms[2];
    size_t i, count = 0, kl;
    int nf = 0, k;
    mb_buf o = {0};
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!t || !folder || !folder[0] || !key) return 0;
    kl = strlen(key);
    if (!(cooked = mb_cooked_key(folder))) return (size_t)-1;
    forms[nf++] = folder;
    if (_stricmp(cooked, folder) != 0) forms[nf++] = cooked;
    for (i = 0; i < n;) {
        size_t m = 0;
        for (k = 0; k < nf && !m; k++) m = mb_rekey_at(t, n, i, forms[k]);
        if (!m) {
            if (out) mb_put(&o, t + i, 1);
            i++;
            continue;
        }
        count++;
        if (out) { mb_put(&o, t + i, 5); mb_put(&o, key, kl); }
        i += m;
    }
    free(cooked);
    if (!out) return count;
    if (!count) { free(o.p); return 0; }
    mb_put(&o, "", 1);   /* the terminator, not counted in out_len */
    if (o.oom) { free(o.p); return (size_t)-1; }
    *out = o.p;
    if (out_len) *out_len = o.n - 1;
    return count;
}

int sh_mb_rekey_path(const char *rel, const char *folder, const char *key, char **out_text)
{
    char *cooked;
    const char *seg = rel, *prev = NULL;
    size_t prev_len = 0, fl, cl;
    int changed = 0;
    mb_buf o = {0};
    if (out_text) *out_text = NULL;
    if (!rel || !folder || !folder[0] || !key || !out_text) return -1;
    if (!(cooked = mb_cooked_key(folder))) return -1;
    fl = strlen(folder);
    cl = strlen(cooked);
    while (*seg) {
        const char *slash = strchr(seg, '/');
        size_t len = slash ? (size_t)(slash - seg) : strlen(seg);
        const char *put = seg;
        size_t plen = len;
        /* A folder segment right after a "mods" segment. */
        if (slash && prev && prev_len == 4 && _strnicmp(prev, "mods", 4) == 0 &&
            ((len == fl && _strnicmp(seg, folder, len) == 0) || (len == cl && _strnicmp(seg, cooked, len) == 0))) {
            put = key;
            plen = strlen(key);
            changed = 1;
        }
        mb_put(&o, put, plen);
        if (slash) mb_put(&o, "/", 1);
        prev = seg;
        prev_len = len;
        seg = slash ? slash + 1 : seg + len;
    }
    free(cooked);
    mb_put(&o, "", 1);
    if (o.oom) { free(o.p); return -1; }
    if (!changed) { free(o.p); return 0; }
    *out_text = o.p;
    return 1;
}

/* The author keys the build refuses: the first one `root` holds at its top level, or "hud.schema"; NULL when
 * none. */
static const char *mb_retired_key(const mbj *root)
{
    static const char *const retired[] = { "id", "key", "shadows", "stock", "scope", "player", "extends", "replaces",
                                           "legacy", "composes", "schema", NULL };
    const mbj *hud;
    int k;
    if (!root || root->t != MBJ_OBJ) return NULL;
    for (k = 0; retired[k]; k++) if (mbj_get(root, retired[k])) return retired[k];
    hud = mbj_get(root, "hud");
    if (hud && hud->t == MBJ_OBJ && mbj_get(hud, "schema")) return "hud.schema";
    return NULL;
}

int sh_mb_descriptor_state_why(const char *folder, char **cause)
{
    wchar_t *root = folder ? sh_mb_wpath(folder) : NULL, *p;
    unsigned char *text = NULL;
    size_t len = 0;
    mbj *j;
    const mbj *block, *fmt, *salt;
    const char *retired;
    int state, pkg = 0;
    if (!root) { mb_cause(cause, "This mod folder could not be found; press Refresh"); return SH_MB_DESC_UNREADABLE; }
    p = mb_wjoin(root, L"mod.json");
    if (p) text = mb_read_wfile(p, MB_ANY_SIZE, &len);
    free(p);
    if (!text) {
        p = mb_wjoin(root, L"package.json");
        pkg = p && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
        free(p);
    }
    free(root);
    if (!text && pkg) {
        mb_cause(cause, SH_MB_EARLIER);
        return SH_MB_DESC_EARLIER;
    }
    if (!text) { mb_cause(cause, "This mod folder's mod.json is missing or cannot be read; close any program holding it and press Refresh"); return SH_MB_DESC_UNREADABLE; }
    j = mbj_parse((const char *)text, len, NULL);
    free(text);
    if (!j || j->t != MBJ_OBJ) {
        mbj_free(j);
        mb_cause(cause, "mod.json is not valid JSON (one object, { ... }); correct it and press Refresh");
        return SH_MB_DESC_UNREADABLE;
    }
    block = mbj_get(j, SH_MB_BLOCK_KEY);
    fmt = block && block->t == MBJ_OBJ ? mbj_get(block, "format") : NULL;
    salt = block && block->t == MBJ_OBJ ? mbj_get(block, "salt") : NULL;
    retired = mb_retired_key(j);
    if (block && (block->t != MBJ_OBJ || !fmt || fmt->t != MBJ_NUM || strcmp(fmt->s, "2") != 0)) {
        mb_cause(cause, SH_MB_EARLIER);
        state = SH_MB_DESC_EARLIER;
    } else if (retired) {
        (void)retired;
        mb_cause(cause, SH_MB_EARLIER);
        state = SH_MB_DESC_RETIRED_KEY;
    } else if (block && (!salt || salt->t != MBJ_STR || !sh_salt_valid(salt->s, salt->n))) {
        mb_cause(cause, "The part of mod.json that Snapmap+ writes (\"" SH_MB_BLOCK_KEY "\") is damaged, so this mod cannot be told apart; put back mod.json from a backup, or make the mod again with New mod");
        state = SH_MB_DESC_UNREADABLE;
    } else {
        state = block ? SH_MB_DESC_BUILT : SH_MB_DESC_FRESH;
    }
    mbj_free(j);
    return state;
}

int sh_mb_descriptor_state(const char *folder)
{
    return sh_mb_descriptor_state_why(folder, NULL);
}

static sh_mb_file *mb_add_file(sh_mb_bundle *b)
{
    if (b->file_count == b->file_cap) {
        size_t cap = b->file_cap ? b->file_cap * 2 : 32;
        sh_mb_file *grown = (sh_mb_file *)realloc(b->files, sizeof(sh_mb_file) * cap);
        if (!grown) return NULL;
        b->files = grown;
        b->file_cap = cap;
    }
    memset(&b->files[b->file_count], 0, sizeof(sh_mb_file));
    return &b->files[b->file_count++];
}

static int mb_add_need(sh_mb_file *f, const char *type, const char *name, size_t nlen)
{
    size_t i;
    for (i = 0; i < f->need_count; i++)
        if (strcmp(f->needs[i].type, type) == 0 && strlen(f->needs[i].name) == nlen &&
            memcmp(f->needs[i].name, name, nlen) == 0) return 1;
    if (f->need_count == f->need_cap) {
        size_t cap = f->need_cap ? f->need_cap * 2 : 8;
        sh_mb_need *grown = (sh_mb_need *)realloc(f->needs, sizeof(sh_mb_need) * cap);
        if (!grown) return 0;
        f->needs = grown;
        f->need_cap = cap;
    }
    f->needs[f->need_count].type = mb_strdup(type);
    f->needs[f->need_count].name = mb_strndup(name, nlen);
    if (!f->needs[f->need_count].type || !f->needs[f->need_count].name) {
        free(f->needs[f->need_count].type);
        free(f->needs[f->need_count].name);
        return 0;
    }
    f->need_count++;
    return 1;
}

static int mb_need_cmp(const void *a, const void *b)
{
    const sh_mb_need *x = (const sh_mb_need *)a, *y = (const sh_mb_need *)b;
    int c = strcmp(x->type, y->type);
    return c ? c : strcmp(x->name, y->name);
}

/* A tile's declared companions (the descriptor's "companions" block, kept in
 * extra) are needs of the tile's own entityDef: the serving closure then
 * registers them with the owner and the validator checks that they resolve. */
static void mb_companion_needs(sh_mb_bundle *b)
{
    sh_companion_table t;
    size_t i;
    int k;
    if (!b->extra) return;
    memset(&t, 0, sizeof t);
    if (sh_companion_add_bundle(&t, b->id, b->extra, strlen(b->extra), NULL, NULL) > 0) {
        for (i = 0; i < b->file_count; i++) {
            sh_mb_file *f = &b->files[i];
            const sh_companion_owner *owner;
            if (!f->is_decl || !f->ptype || !f->pname || _stricmp(f->ptype, "entityDef") != 0) continue;
            owner = sh_companion_find(&t, f->pname);
            if (!owner) continue;
            for (k = 0; k < owner->count; k++)
                if (!mb_add_need(f, "entityDef", owner->entries[k].entitydef, strlen(owner->entries[k].entitydef)))
                    mb_error(b, "out of memory");
            qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
        }
    }
    sh_companion_table_free(&t);
}

/* What a scene node's "scenes" entry spawns (modscene_decl.h, kept in extra) is a need of the node's own
 * entityDef, like a companion. The block's grammar is the registered extra check's (sh_mb_set_extra_check);
 * here only well-formed spawn names count. */

static void mb_scene_needs(sh_mb_bundle *b)
{
    mpj *root, *block;
    size_t i;
    int k, j;
    if (!b->extra) return;
    root = mpj_parse(b->extra, strlen(b->extra));
    block = (root && root->type == MPJ_OBJ) ? mpj_get(root, "scenes") : NULL;
    if (block && block->type == MPJ_OBJ) {
        for (i = 0; i < b->file_count; i++) {
            sh_mb_file *f = &b->files[i];
            int added = 0;
            if (!f->is_decl || !f->ptype || !f->pname || _stricmp(f->ptype, "entityDef") != 0) continue;
            for (k = 0; k < block->n; k++) {
                const mpj *spawn;
                if (_stricmp(block->keys[k], f->pname) != 0 || !block->items[k] || block->items[k]->type != MPJ_OBJ)
                    continue;
                spawn = mpj_get(block->items[k], "spawn");
                if (!spawn || spawn->type != MPJ_ARR) continue;
                for (j = 0; j < spawn->n; j++) {
                    const mpj *def = (spawn->items[j] && spawn->items[j]->type == MPJ_OBJ)
                                         ? mpj_get(spawn->items[j], "entityDef") : NULL;
                    if (!def || def->type != MPJ_STR || !def->text[0]) continue;
                    if (!mb_add_need(f, "entityDef", def->text, strlen(def->text))) mb_error(b, "out of memory");
                    added = 1;
                }
            }
            if (added) qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
        }
    }
    mpj_free(root);
}

static int mb_file_cmp(const void *a, const void *b)
{
    return strcmp(((const sh_mb_file *)a)->path, ((const sh_mb_file *)b)->path);
}

/* Closure indices by their file's request (qsort_s; context the bundle). */
static int mb_by_request_cmp(void *ctx, const void *a, const void *b)
{
    const sh_mb_bundle *bundle = (const sh_mb_bundle *)ctx;
    return strcmp(bundle->files[*(const size_t *)a].request, bundle->files[*(const size_t *)b].request);
}

static int mb_request_ptr_cmp(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* 1 when two files of the bundle share a request, -1 out of memory (sorted,
 * so any count of files is checked in n log n). */
static int mb_requests_repeat(const sh_mb_bundle *b)
{
    const char **req;
    size_t i;
    int repeat = 0;
    if (b->file_count < 2) return 0;
    req = (const char **)malloc(sizeof *req * b->file_count);
    if (!req) return -1;
    for (i = 0; i < b->file_count; i++) req[i] = b->files[i].request;
    qsort(req, b->file_count, sizeof *req, mb_request_ptr_cmp);
    for (i = 1; i < b->file_count && !repeat; i++) repeat = strcmp(req[i - 1], req[i]) == 0;
    free(req);
    return repeat;
}

static int mb_str_cmp(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

typedef struct mb_need_ctx { sh_mb_file *file; int oom; const sh_mb_bundle *bundle; } mb_need_ctx;
static void mb_need_cb(void *ctx, const char *type, const char *name, size_t n)
{
    mb_need_ctx *c = (mb_need_ctx *)ctx;
    if (type == MB_SOUND_EVENT) {
        sh_mb_file *f = c->file;
        char **g = (char **)realloc(f->events, (f->event_count + 1) * sizeof *g);
        if (!g || !(g[f->event_count] = mb_strndup(name, n))) { if (g) f->events = g; c->oom = 1; return; }
        f->events = g;
        f->event_count++;
        return;
    }
    /* A look's image (snapmapplus/look/<hash>) is derived by the look compiler from this very material
     * wherever it serves, so it is no need: recorded, it would become a pointer a player's product cannot
     * answer before the material has served (modserve.c ms_open_derived). */
    if (n > 17 && !_strnicmp(name, "snapmapplus/look/", 17)) return;
    if (!mb_add_need(c->file, type, name, n)) c->oom = 1;
}

static char *mb_trimmed_dup(const mbj *v)
{
    size_t a = 0, z = v->n;
    while (a < z && strchr(" \t\r\n", v->s[a])) a++;
    while (z > a && strchr(" \t\r\n", v->s[z - 1])) z--;
    return mb_strndup(v->s + a, z - a);
}

/* ----------------------------------------------------------- descriptor ---- */

/* requirements: {"cvars": {<name>: <value>}, "commands": {"activate": [...], "deactivate": [...]}} -> canonical
 * text. No cvar or command is named here: a cvar is any engine identifier, a command any single console line, and
 * the player accepted them by installing the mod. The canonical text is
 *   {"commands":{"activate":[...],"deactivate":[...]},"cvars":{...}}
 * with "cvars" always present (sorted names, string values) and "commands" and each list only when not empty. */
static int mb_req_cvar_name(const char *s, size_t n)
{
    size_t i;
    if (n < 1) return 0;
    if (!((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z') || s[0] == '_')) return 0;
    for (i = 1; i < n; i++)
        if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
            return 0;
    return 1;
}

static int mb_req_printable(const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] > 0x7e) return 0;
    return 1;
}

/* A cvar value as its canonical string: a string as written, an integer as
 * its digits, a boolean as "1" or "0". NULL with a cause otherwise. */
static const char *mb_req_value(const mbj *v, const char *name, char *num, size_t num_cap, size_t *len,
                                char **cause)
{
    if (v->t == MBJ_STR) {
        if (strlen(v->s) != v->n || !mb_req_printable(v->s, v->n)) {
            mb_cause(cause, "requirements.cvars.%s must be printable ASCII", name);
            return NULL;
        }
        *len = v->n;
        return v->s;
    }
    if (v->t == MBJ_BOOL) { *len = 1; return v->b ? "1" : "0"; }
    if (v->t == MBJ_NUM && mb_plain_integer(v->s, v->n)) {
        strcpy_s(num, num_cap, strcmp(v->s, "-0") == 0 ? "0" : v->s);
        *len = strlen(num);
        return num;
    }
    mb_cause(cause, "requirements.cvars.%s must be a string, an integer or a boolean (write a decimal as a string)",
             name);
    return NULL;
}

/* One commands list: an array of single console lines, trimmed of spaces. */
static int mb_req_lines(const mbj *arr, const char *which, mb_buf *out, char **cause)
{
    size_t i;
    if (arr->t != MBJ_ARR) { mb_cause(cause, "requirements.commands.%s must be an array of console lines", which); return 0; }
    for (i = 0; i < arr->count; i++) {
        const mbj *v = arr->items[i];
        size_t a = 0, z;
        if (v->t != MBJ_STR || strlen(v->s) != v->n) {
            mb_cause(cause, "requirements.commands.%s[%zu] must be a string", which, i);
            return 0;
        }
        z = v->n;
        while (a < z && v->s[a] == ' ') a++;
        while (z > a && v->s[z - 1] == ' ') z--;
        if (a == z || !mb_req_printable(v->s + a, z - a) || memchr(v->s + a, ';', z - a)) {
            mb_cause(cause, "requirements.commands.%s[%zu] must be one console command: printable ASCII without ';', "
                     "not empty", which, i);
            return 0;
        }
        if (out->n) mb_put(out, ",", 1);
        mb_put_jstr(out, v->s + a, z - a);
    }
    return 1;
}

static char *mb_requirements(const mbj *req, char **cause)
{
    const mbj *cvars, *commands;
    mb_buf out = {0}, act = {0}, deact = {0};
    size_t i, *order = NULL;
    if (req->t != MBJ_OBJ) { mb_cause(cause, "requirements must be an object"); return NULL; }
    for (i = 0; i < req->count; i++)
        if (!(req->klen[i] == 5 && memcmp(req->keys[i], "cvars", 5) == 0) &&
            !(req->klen[i] == 8 && memcmp(req->keys[i], "commands", 8) == 0)) {
            mb_cause(cause, "requirements key %s is not supported (cvars, commands)", req->keys[i]);
            return NULL;
        }
    cvars = mbj_get(req, "cvars");
    commands = mbj_get(req, "commands");
    if (cvars && cvars->t != MBJ_OBJ) { mb_cause(cause, "requirements.cvars must be an object"); return NULL; }
    if (commands && commands->t != MBJ_OBJ) {
        mb_cause(cause, "requirements.commands must be an object of activate and deactivate lists");
        return NULL;
    }
    for (i = 0; commands && i < commands->count; i++) {
        const char *k = commands->keys[i];
        size_t n = commands->klen[i];
        int is_act = n == 8 && memcmp(k, "activate", 8) == 0, is_deact = n == 10 && memcmp(k, "deactivate", 10) == 0;
        if (!is_act && !is_deact) {
            mb_cause(cause, "requirements.commands key %s is not supported (activate, deactivate)", k);
            goto fail;
        }
        if (!mb_req_lines(commands->items[i], is_act ? "activate" : "deactivate", is_act ? &act : &deact, cause))
            goto fail;
    }
    mb_puts(&out, "{");
    if (act.n || deact.n) {
        mb_puts(&out, "\"commands\":{");
        if (act.n) { mb_puts(&out, "\"activate\":["); mb_put(&out, act.p, act.n); mb_puts(&out, "]"); }
        if (act.n && deact.n) mb_put(&out, ",", 1);
        if (deact.n) { mb_puts(&out, "\"deactivate\":["); mb_put(&out, deact.p, deact.n); mb_puts(&out, "]"); }
        mb_puts(&out, "},");
    }
    mb_puts(&out, "\"cvars\":{");
    if (cvars && cvars->count) {
        order = (size_t *)malloc(sizeof(size_t) * cvars->count);
        if (!order) goto fail;
        for (i = 0; i < cvars->count; i++) order[i] = i;
        qsort_s(order, cvars->count, sizeof(size_t), mb_key_cmp, (void *)cvars);
        for (i = 0; i < cvars->count; i++) {
            const char *name = cvars->keys[order[i]];
            size_t n = cvars->klen[order[i]], len = 0, k;
            char num[32];
            const char *value;
            if (!mb_req_cvar_name(name, n) || strlen(name) != n) {
                mb_cause(cause, "requirements.cvars key %s is not a cvar name (a letter or '_', then letters, "
                         "digits or '_')", name);
                goto fail;
            }
            for (k = 0; k < i; k++)
                if (_stricmp(name, cvars->keys[order[k]]) == 0) {
                    mb_cause(cause, "requirements.cvars names %s twice", name);
                    goto fail;
                }
            value = mb_req_value(cvars->items[order[i]], name, num, sizeof num, &len, cause);
            if (!value) goto fail;
            if (i) mb_put(&out, ",", 1);
            mb_put_jstr(&out, name, n);
            mb_put(&out, ":", 1);
            mb_put_jstr(&out, value, len);
        }
    }
    mb_puts(&out, "}}");
    if (out.oom || act.oom || deact.oom) { mb_cause(cause, "out of memory"); goto fail; }
    free(order);
    free(act.p);
    free(deact.p);
    return out.p;
fail:
    free(order);
    free(act.p);
    free(deact.p);
    free(out.p);
    return NULL;
}

char *sh_mb_requirements_canonical(const char *text, size_t len, char **cause)
{
    mbj *root;
    char *out;
    if (!text) return NULL;
    root = mbj_parse(text, len, cause);
    if (!root) return NULL;
    out = mb_requirements(root, cause);
    mbj_free(root);
    return out;
}

/* The derived "shadows" a manifest or a built block records (already
 * lower-cased and sorted; the caller checks the order). */
static int mb_set_shadows(sh_mb_bundle *b, const mbj *arr)
{
    size_t i;
    char *cause = NULL;
    if (arr->t != MBJ_ARR) { mb_error(b, "shadows must be an array of request paths"); return 0; }
    b->shadows = (char **)calloc(arr->count ? arr->count : 1, sizeof(char *));
    if (!b->shadows) { mb_error(b, "out of memory"); return 0; }
    for (i = 0; i < arr->count; i++) {
        const mbj *v = arr->items[i];
        char *s;
        if (v->t != MBJ_STR || strlen(v->s) != v->n) { mb_error(b, "shadows entries must be strings"); return 0; }
        s = mb_strdup(v->s);
        if (!s) { mb_error(b, "out of memory"); return 0; }
        if (mb_starts(s, "assets/")) {
            mb_error(b, "shadows entry %s must be a request path", s);
            free(s);
            return 0;
        }
        if (!sh_mb_check_request(s, &cause)) {
            mb_error(b, "shadows entry: %s", cause);
            free(cause);
            free(s);
            return 0;
        }
        b->shadows[b->shadow_count++] = s;
    }
    return 1;
}

/* ------------------------------------------------------ stock pointers ---- */

static sh_mb_stock_ops g_stock;
static volatile LONG g_stock_set;

void sh_mb_set_stock_ops(const sh_mb_stock_ops *ops)
{
    InterlockedExchange(&g_stock_set, 0);
    if (ops) memcpy(&g_stock, ops, sizeof g_stock);
    else memset(&g_stock, 0, sizeof g_stock);
    if (ops) InterlockedExchange(&g_stock_set, 1);
}

int sh_mb_stock_available(void)
{
    return InterlockedCompareExchange(&g_stock_set, 0, 0) != 0;
}

static const sh_mb_stock_ops *mb_stock(void)
{
    return sh_mb_stock_available() ? &g_stock : NULL;
}

static void mb_stock_cause(int r, const char *source, const char *path, char **cause)
{
    const char *who = path && path[0] ? path : source;
    if (r == SH_MB_STOCK_UNAVAILABLE)
        mb_cause(cause, "%s uses the game's file %s, and Snapmap+ could not read the game's files to check it; start "
                 "DOOM normally and press Refresh", who, source);
    else if (r == SH_MB_STOCK_MISMATCH)
        mb_cause(cause, "%s uses the game's file %s, which your copy of DOOM holds with other bytes (another game "
                 "version); verify the game's files in Steam", who, source);
    else
        mb_cause(cause, "%s uses the game's file %s, which your copy of DOOM does not have; verify the game's files in "
                 "Steam", who, source);
}

int sh_mb_stock_verify(const char *source, const char *sha256, unsigned long long *size,
                       const char *path, char **cause)
{
    const sh_mb_stock_ops *ops = mb_stock();
    unsigned long long got = 0;
    int r = ops && ops->verify ? ops->verify(ops->context, source, sha256, &got) : SH_MB_STOCK_UNAVAILABLE;
    if (size) *size = r == SH_MB_STOCK_OK ? got : 0;
    if (r != SH_MB_STOCK_OK) mb_stock_cause(r, source, path, cause);
    return r;
}

int sh_mb_stock_identify(const char *source, char sha256[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    const sh_mb_stock_ops *ops = mb_stock();
    if (sha256) sha256[0] = 0;
    if (size) *size = 0;
    if (!source || !sha256 || !size) return SH_MB_STOCK_ABSENT;
    return ops && ops->identify ? ops->identify(ops->context, source, sha256, size) : SH_MB_STOCK_UNAVAILABLE;
}

int sh_mb_stock_read(const char *source, const char *sha256, unsigned char **bytes, size_t *len,
                     const char *path, char **cause)
{
    const sh_mb_stock_ops *ops = mb_stock();
    int r;
    if (bytes) *bytes = NULL;
    if (len) *len = 0;
    if (!bytes || !len) return SH_MB_STOCK_UNAVAILABLE;
    r = ops && ops->read ? ops->read(ops->context, source, sha256, bytes, len) : SH_MB_STOCK_UNAVAILABLE;
    if (r != SH_MB_STOCK_OK) {
        if (*bytes) HeapFree(GetProcessHeap(), 0, *bytes);
        *bytes = NULL;
        *len = 0;
        mb_stock_cause(r, source, path, cause);
    }
    return r;
}

int sh_mb_stock_container(const char *source, const char *sha256, char *out, size_t cap)
{
    const sh_mb_stock_ops *ops = mb_stock();
    if (out && cap) out[0] = 0;
    if (!source || !out || !cap || !ops || !ops->container) return 0;
    if (ops->container(ops->context, source, sha256, out, cap) == SH_MB_STOCK_OK && out[0]) return 1;
    out[0] = 0;
    return 0;
}

int sh_mb_check_source(const char *source, char **cause)
{
    if (!source || !source[0]) return mb_cause(cause, "the stock source is empty");
    return sh_mb_check_request(source, cause);
}

/* Lower-case, '/' separators: the spelling a request or a source is kept in. */
static char *mb_path_dup(const char *s, size_t n)
{
    char *d = mb_strndup(s, n), *p;
    if (!d) return NULL;
    for (p = d; *p; p++) if (*p == '\\') *p = '/';
    mb_lower(d);
    return d;
}

/* The author's fields of mod.json: name, author, homepage, requirements. */
static int mb_common_fields(sh_mb_bundle *b, const mbj *root)
{
    const mbj *name = mbj_get(root, "name");
    const mbj *author = mbj_get(root, "author"), *home = mbj_get(root, "homepage");
    const mbj *req = mbj_get(root, "requirements");
    const char *what = "mod.json";
    char *cause = NULL;

    if (!name || name->t != MBJ_STR || strlen(name->s) != name->n) {
        mb_error(b, "%s is missing its required name", what);
        return 0;
    }
    /* Name, author and homepage are as long as the author writes them. */
    b->name = mb_trimmed_dup(name);
    if (!b->name) { mb_error(b, "out of memory"); return 0; }
    if (!b->name[0]) { mb_error(b, "%s name is empty; give the mod a name and press Refresh", what); return 0; }
    if (author) {
        if (author->t != MBJ_STR || strlen(author->s) != author->n) { mb_error(b, "%s author must be a string", what); return 0; }
        b->author = mb_trimmed_dup(author);
        if (!b->author) { mb_error(b, "out of memory"); return 0; }
        if (!b->author[0]) { free(b->author); b->author = NULL; }
    }
    if (home) {
        if (home->t != MBJ_STR || strlen(home->s) != home->n) { mb_error(b, "%s homepage must be a string", what); return 0; }
        b->homepage = mb_trimmed_dup(home);
        if (!b->homepage) { mb_error(b, "out of memory"); return 0; }
        if (!b->homepage[0]) { free(b->homepage); b->homepage = NULL; }
        else if (!(mb_starts(b->homepage, "https://") || mb_starts(b->homepage, "http://")) ||
                 strpbrk(b->homepage, " \t\r\n\"<>")) {
            mb_error(b, "%s homepage must be an http:// or https:// address", what);
            return 0;
        }
    }
    if (req) {
        b->requirements = mb_requirements(req, &cause);
        if (!b->requirements) { mb_error(b, "%s %s", what, cause ? cause : "out of memory"); free(cause); return 0; }
    }
    return 1;
}

/* The author block of mod.json (the file without its "snapmap-plus" member). `block` is the builder block of
 * the same file, or NULL. A key mb_retired_key names refuses the folder; every other key that is not a known
 * field is kept verbatim in "extra" (strings, hud, companions, description, ...). */
static int mb_is_hex64(const mbj *v);

static int mb_descriptor_root(sh_mb_bundle *b, const mbj *root, const mbj *block, int building)
{
    char *cause = NULL;
    mb_buf extra = {0};
    size_t i, kept = 0;
    const char *retired;
    if (root->t != MBJ_OBJ) { mb_error(b, "mod.json must contain one JSON object"); return 0; }
    if ((retired = mb_retired_key(root)) != NULL) {
        mb_error(b, SH_MB_EARLIER);
        return 0;
    }
    if (mbj_get(root, "files") || mbj_get(root, "bundle") || mbj_get(root, "build")) {
        mb_error(b, "mod.json has entries at its top level that Snapmap+ writes itself; remove them and press "
                 "Refresh");
        return 0;
    }
    if (block && block->t != MBJ_OBJ) { mb_error(b, "mod.json \"" SH_MB_BLOCK_KEY "\" must be an object"); return 0; }
    if (!mb_common_fields(b, root)) return 0;
    {
        mbj tmp;
        memset(&tmp, 0, sizeof tmp);
        tmp.t = MBJ_OBJ;
        for (i = 0; i < root->count; i++) {
            static const char *const known[] = { "name", "author", "homepage", "requirements",
                                                 SH_MB_BLOCK_KEY, NULL };
            int k, is_known = 0;
            for (k = 0; known[k]; k++)
                if (strlen(known[k]) == root->klen[i] && memcmp(known[k], root->keys[i], root->klen[i]) == 0) is_known = 1;
            if (is_known) continue;
            if ((root->klen[i] == 7 && memcmp(root->keys[i], "strings", 7) == 0 && root->items[i]->t != MBJ_OBJ) ||
                (root->klen[i] == 3 && memcmp(root->keys[i], "hud", 3) == 0 && root->items[i]->t != MBJ_OBJ)) {
                mb_error(b, "mod.json %s must be an object", root->keys[i]);
                free(tmp.items); free(tmp.keys); free(tmp.klen);
                return 0;
            }
            if (!mbj_push(&tmp, root->items[i], root->keys[i], root->klen[i])) {
                free(tmp.items); free(tmp.keys); free(tmp.klen);
                mb_error(b, "out of memory");
                return 0;
            }
            kept++;
        }
        if (kept) {
            if (!mbj_canon(&tmp, &extra, &cause)) {
                mb_error(b, "mod.json: %s", cause ? cause : "out of memory");
                free(cause);
                free(tmp.items); free(tmp.keys); free(tmp.klen);
                free(extra.p);
                return 0;
            }
            b->extra = extra.p;
        }
        free(tmp.items); free(tmp.keys); free(tmp.klen);   /* items and keys belong to root */
    }
    return 1;
}

/* ---------------------------------------------------------------- walk ---- */

typedef struct mb_walk {
    sh_mb_bundle *b;
    int editor_native;
    wchar_t *root;          /* the mod folder, long form */
    const char *folder;     /* its name, as the author named it (UTF-8) */
    int stock;              /* a stock reader is registered: defer type and size refusals */
    const sh_mb_resolver *r;/* whether DOOM holds a path; may be NULL */
    int outside;            /* walking a folder that is none of the mod's: every file is refused */
} mb_walk;

static const char *mb_rp_forbidden(const char *request);

/* One file found in one of the mod's folders at `child` ("materials/...", "native/...": modauthor.h). */
static void mb_walk_file(mb_walk *w, const char *child, unsigned long long size)
{
    char *cause = NULL;
    char *req_lower = NULL, *path_lower = mb_strdup(child);
    sh_mb_file *f;
    /* With a stock reader a file of a type a bundle cannot carry is refused
     * only after it is found not to be a copy of installed content. */
    int defer = w->stock;
    int deferred = 0;
    if (!path_lower) { mb_error(w->b, "out of memory"); return; }
    mb_lower(path_lower);
    if (w->outside) {
        /* the file is named, and the sentence says whether it is DOOM's own */
        int dooms = w->r && w->r->stock && w->r->stock(w->r->stock_context, path_lower) == 1;
        char *why = sh_ma_outside_cause(child, dooms);
        mb_error(w->b, "%s", why ? why : "out of memory");
        free(why);
        free(path_lower);
        return;
    }
    if (!sh_mb_check_request(path_lower, &cause)) {
        mb_error(w->b, "%s: %s", child, cause);
        free(cause);
        free(path_lower);
        return;
    }
    if (!sh_ma_request(w->b->id, path_lower, &req_lower, &cause)) {
        if (cause) mb_error(w->b, "%s", cause);
        free(cause);
        free(path_lower);
        return;
    }
    if (w->editor_native && (!mb_starts(req_lower, "generated/decls/") || !mb_ends(req_lower, ".decl") ||
        !sh_mb_editor_time(req_lower) || strstr(req_lower, "/mods/"))) {
        mb_error(w->b, "editor/%s must be an editor declaration outside a mod namespace", child);
    } else if (!sh_mb_check_request(req_lower, &cause)) {
        mb_error(w->b, "%s: %s", child, cause);
    } else if (mb_rp_forbidden(req_lower)) {
        mb_error(w->b, "%s may not ship: %s", child, mb_rp_forbidden(req_lower));
    } else if (sh_mb_script_request(req_lower, NULL, NULL) == SH_MB_SCRIPT_MISPLACED) {
        char *where = sh_mb_script_where(child, w->b->id, w->folder);
        mb_error(w->b, "%s", where ? where : "out of memory");
        free(where);
    } else if (sh_script_node_reserved(w->b->id, req_lower)) {
        mb_error(w->b, "%s: " SH_MB_SCRIPT_NODE_RESERVED, child);
    } else if (!sh_mb_extension_allowed(req_lower) && !(defer && (deferred = 1))) {
        if (sh_mb_pointer_only_kind(req_lower))
            mb_error(w->b, "%s can only be an unchanged copy of the game's own file, and Snapmap+ could not "
                     "read the game's files to check it; start DOOM normally and press Refresh", child);
        else mb_error(w->b, "file type not allowed: %s", child);
    } else if (size == 0) {
        mb_error(w->b, "empty file: %s", child);
    } else if ((f = mb_add_file(w->b)) == NULL) {
        mb_error(w->b, "out of memory");
    } else {
        /* The recorded path is lower case with '/', whatever the spelling on disk (Windows opens it either
         * way); archives and installs use it. */
        f->path = path_lower;
        path_lower = NULL;
        f->request = req_lower;
        req_lower = NULL;
        f->size = size;
        f->deferred = deferred;
        w->b->total_size += size;
        if (!f->path) mb_error(w->b, "out of memory");
    }
    free(cause);
    free(req_lower);
    free(path_lower);
}

/* Every file below `dir` (rel: the folder's name), any depth: a folder holds as many
 * levels as Windows' path length allows, so the walk keeps its pending
 * folders on the heap rather than recursing. */
typedef struct mb_walk_dir_item { wchar_t *dir; char *rel; } mb_walk_dir_item;

static void mb_walk_dir(mb_walk *w, const wchar_t *top, const char *top_rel)
{
    mb_walk_dir_item *stack = NULL;
    size_t n = 0, cap = 0;
    mb_walk_dir_item cur;
    cur.dir = _wcsdup(top);
    cur.rel = mb_strdup(top_rel);
    if (!cur.dir || !cur.rel) { free(cur.dir); free(cur.rel); mb_error(w->b, "out of memory"); return; }
    for (;;) {
        WIN32_FIND_DATAW fd;
        wchar_t *pattern = mb_wjoin(cur.dir, L"*");
        HANDLE h = INVALID_HANDLE_VALUE;
        if (!pattern) mb_error(w->b, "out of memory");
        else {
            h = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
            free(pattern);
            if (h == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_NOT_FOUND)
                mb_error(w->b, "cannot list %s: %s", cur.rel, sh_reason_win32(GetLastError(), cur.rel, 0));
        }
        while (h != INVALID_HANDLE_VALUE) {
            char *name, *child;
            if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
                name = sh_mb_utf8(fd.cFileName);
                child = name ? sh_textf("%s/%s", cur.rel, name) : NULL;
                if (!name) mb_error(w->b, "a file name under %s is not valid Unicode", cur.rel);
                else if (!child) mb_error(w->b, "out of memory");
                else if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    mb_error(w->b, "symbolic link or junction not allowed: %s", child);
                } else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    mb_walk_dir_item sub;
                    sub.dir = mb_wjoin(cur.dir, fd.cFileName);
                    sub.rel = child;
                    if (n == cap) {
                        size_t grow = cap ? cap * 2 : 16;
                        mb_walk_dir_item *g = (mb_walk_dir_item *)realloc(stack, sizeof *stack * grow);
                        if (g) { stack = g; cap = grow; }
                    }
                    if (!sub.dir || n == cap) { free(sub.dir); mb_error(w->b, "out of memory"); }
                    else { stack[n++] = sub; child = NULL; }
                } else {
                    mb_walk_file(w, child, ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
                }
                free(child);
                free(name);
            }
            if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
        }
        free(cur.dir);
        free(cur.rel);
        if (!n) break;
        cur = stack[--n];
    }
    free(stack);
}

static void mb_walk_top(mb_walk *w)
{
    WIN32_FIND_DATAW fd;
    wchar_t *pattern = mb_wjoin(w->root, L"*");
    HANDLE h;
    if (!pattern) { mb_error(w->b, "out of memory"); return; }
    h = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) { mb_error(w->b, "cannot list the mod folder: %s", sh_reason_win32(GetLastError(), "the mod folder", 0)); return; }
    do {
        char *name;
        /* The mod is mod.json and its folders by what things are (modauthor.h): a file beside mod.json (a
         * README, desktop.ini) and a folder whose name starts with '.' (.git) are ignored and never carried;
         * any other folder is a mistake the build names. */
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        name = sh_mb_utf8(fd.cFileName);
        if (!name) { mb_error(w->b, "out of memory"); continue; }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            mb_error(w->b, "%s is a link to another folder; make it a real folder and press Refresh", name);
        } else if (_stricmp(name, "editor")) {
            wchar_t *sub = mb_wjoin(w->root, fd.cFileName);
            char *rel = sh_text(name);
            if (rel) mb_lower(rel);
            /* a folder that is none of the mod's: each file in it is refused by name */
            w->outside = !sh_ma_folder(name, strlen(name));
            if (sub && rel) mb_walk_dir(w, sub, rel);
            else mb_error(w->b, "out of memory");
            w->outside = 0;
            free(sub);
            free(rel);
        }
        free(name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* ------------------------------------------------------ needs, namespace ---- */

typedef struct mb_req_index { const char **req; size_t n; } mb_req_index;

static int mb_req_cmp(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

static int mb_req_has(const mb_req_index *ix, const char *r)
{
    return ix->n && bsearch(&r, ix->req, ix->n, sizeof(char *), mb_req_cmp) != NULL;
}

static int mb_is_shadow(const sh_mb_bundle *b, const char *request)
{
    return b->shadow_count &&
           bsearch(&request, b->shadows, b->shadow_count, sizeof(char *), mb_str_cmp) != NULL;
}

/* 1 resolved, 0 absent, -1 cannot tell. */
static int mb_resolve_one(sh_mb_bundle *b, const mb_req_index *own, const sh_mb_resolver *r,
                          const sh_mb_need *need)
{
    char *cand[SH_MB_NEED_REQUESTS];
    int n = sh_mb_need_requests(need->type, need->name, cand, SH_MB_NEED_REQUESTS), i, unknown = 0, found = 0;
    if (n <= 0) return 0;
    for (i = 0; i < n && !found; i++) if (mb_req_has(own, cand[i])) { b->needs.local++; found = 1; }
    if (!found && r && r->installed)
        for (i = 0; i < n && !found; i++)
            if (r->installed(r->installed_context, cand[i]) == 1) { b->needs.installed++; found = 1; }
    if (!found && (!r || !r->stock)) unknown = 1;
    else
        for (i = 0; i < n && !found; i++) {
            int got = r->stock(r->stock_context, cand[i]);
            if (got == 1) { b->needs.stock++; found = 1; }
            if (got < 0) unknown = 1;
        }
    sh_mb_requests_free(cand, n);
    return found ? 1 : unknown ? -1 : 0;
}

/* The installed text a file came from, for needs the game's own text leaves dangling: a pointer's text, or
 * the installed decl at a carried decl's request with the mods/<salt>/ segment cut (a copy of stock text
 * after the namespace rewrite). Loaded once per file, on its first unresolved need. */
typedef struct mb_twin {
    int state;                          /* 0 not looked up, 1 loaded, -1 none */
    sh_mb_file text;                    /* only needs, need_count used */
    char *source;
} mb_twin;

static void mb_twin_reset(mb_twin *t)
{
    size_t i;
    for (i = 0; i < t->text.need_count; i++) { free(t->text.needs[i].type); free(t->text.needs[i].name); }
    free(t->text.needs);
    free(t->source);
    memset(t, 0, sizeof *t);
}

static void mb_twin_load(mb_twin *t, const sh_mb_file *f)
{
    const sh_mb_stock_ops *ops = mb_stock();
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size = 0;
    unsigned char *text = NULL;
    size_t len = 0;
    t->state = -1;
    if (!f->is_decl || !f->ptype || !ops || !ops->identify) return;
    if (!(t->source = sh_mb_strip_key(f->request))) return;
    if (ops->identify(ops->context, t->source, sha, &size) != SH_MB_STOCK_OK || strlen(sha) != SH_MB_HASH_HEX) return;
    if (sh_mb_stock_read(t->source, sha, &text, &len, f->path, NULL) != SH_MB_STOCK_OK) return;
    if (sh_decl_text_well_formed(text, len)) {
        mb_need_ctx nc = { &t->text, 0 };
        sh_mb_scan_needs(f->ptype, text, len, mb_need_cb, &nc);
        if (!nc.oom) t->state = 1;
    }
    HeapFree(GetProcessHeap(), 0, text);
}

/* The installed decl that names this unresolved need too, or NULL. */
static const char *mb_stock_names_too(mb_twin *t, const sh_mb_file *f, const sh_mb_need *need)
{
    char *cut;
    size_t i;
    if (f->stock && f->stock_source) return f->stock_source;
    if (!t->state) mb_twin_load(t, f);
    if (t->state != 1) return NULL;
    cut = sh_mb_strip_key(need->name);
    for (i = 0; i < t->text.need_count; i++) {
        const sh_mb_need *s = &t->text.needs[i];
        if (strcmp(s->type, need->type) != 0) continue;
        if (_stricmp(s->name, need->name) == 0 || (cut && _stricmp(s->name, cut) == 0)) { free(cut); return t->source; }
    }
    free(cut);
    return NULL;
}

/* ----------------------------------------------------- render programs ---- */
/* A bundle that carries a render program must carry what the engine checks: the cooked program's checksum is
 * MD5fold of the served decl text, each SPIR-V header holds the MD5fold of its stage text, and every stage
 * and permutation the engine binds is present (a missing stage file is a fatal error at bind). MD5fold is
 * MD5 with its four 32-bit words XORed together (VK 0x1402d6a90). */

static const uint32_t MB_MD5_K[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
};
static const unsigned char MB_MD5_S[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };

static void mb_md5_block(uint32_t h[4], const unsigned char *p)
{
    uint32_t m[16], a = h[0], b = h[1], c = h[2], d = h[3];
    int i;
    for (i = 0; i < 16; i++)
        m[i] = (uint32_t)p[4 * i] | ((uint32_t)p[4 * i + 1] << 8) | ((uint32_t)p[4 * i + 2] << 16) |
               ((uint32_t)p[4 * i + 3] << 24);
    for (i = 0; i < 64; i++) {
        uint32_t f, t;
        int g, s = MB_MD5_S[(i >> 4) * 4 + (i & 3)];
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
        else { f = c ^ (b | ~d); g = (7 * i) & 15; }
        t = f + a + MB_MD5_K[i] + m[g];
        a = d; d = c; c = b;
        b = b + ((t << s) | (t >> (32 - s)));
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
}

void sh_mb_md5(const void *data, size_t len, unsigned char digest[16])
{
    uint32_t h[4] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u };
    const unsigned char *p = (const unsigned char *)data;
    unsigned char tail[128];
    uint64_t bits = (uint64_t)len * 8u;
    size_t done = 0, rest, pad, i;
    for (; done + 64 <= len; done += 64) mb_md5_block(h, p + done);
    rest = len - done;
    memcpy(tail, p + done, rest);
    tail[rest] = 0x80;
    pad = rest < 56 ? 64 : 128;
    memset(tail + rest + 1, 0, pad - rest - 1);
    for (i = 0; i < 8; i++) tail[pad - 8 + i] = (unsigned char)(bits >> (8 * i));
    mb_md5_block(h, tail);
    if (pad == 128) mb_md5_block(h, tail + 64);
    for (i = 0; i < 16; i++) digest[i] = (unsigned char)(h[i / 4] >> (8 * (i % 4)));
}

unsigned sh_mb_md5fold(const void *data, size_t len)
{
    unsigned char d[16];
    uint32_t w[4];
    int i;
    sh_mb_md5(data, len, d);
    for (i = 0; i < 4; i++)
        w[i] = (uint32_t)d[4 * i] | ((uint32_t)d[4 * i + 1] << 8) | ((uint32_t)d[4 * i + 2] << 16) |
               ((uint32_t)d[4 * i + 3] << 24);
    return w[0] ^ w[1] ^ w[2] ^ w[3];
}

static uint32_t mb_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t mb_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int mb_stage_text_ok(const unsigned char *t, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!(t[i] == '\t' || t[i] == '\n' || t[i] == '\r' || (t[i] >= 0x20 && t[i] < 0x7f))) return 0;
    return 1;
}

/* The body reader (VK 0x14190f4a0, GL 0x141904030) ends with three stage
 * records -- u32, u32, u16 (big-endian), then the stage text as a
 * little-endian u32 length and that many bytes -- and a 36-byte trailer of
 * nine u32 fields. The fields before the records depend on the renderparm
 * types the engine resolves while reading, so the records are found from the
 * end: the one offset whose three records end exactly at the trailer. */
int sh_mb_rp_stages(const unsigned char *bin, size_t len, size_t off[3], size_t n[3])
{
    size_t p, found = 0, o[3] = { 0, 0, 0 }, c[3] = { 0, 0, 0 };
    if (!bin || len < 8 + 3 * 14 + 36) return 0;
    for (p = 8; p + 3 * 14 + 36 <= len; p++) {
        size_t q = p, to[3], tn[3];
        int k;
        for (k = 0; k < 3; k++) {
            uint32_t ln;
            if (q + 14 > len - 36) break;
            ln = mb_le32(bin + q + 10);
            if (ln > len - 36 - (q + 14)) break;
            if (!mb_stage_text_ok(bin + q + 14, ln)) break;
            to[k] = q + 14; tn[k] = ln;
            q += 14 + ln;
        }
        if (k == 3 && q == len - 36) {
            if (++found > 1) return -1;
            memcpy(o, to, sizeof o); memcpy(c, tn, sizeof c);
        }
    }
    if (!found) return 0;
    if (off) memcpy(off, o, sizeof o);
    if (n) memcpy(n, c, sizeof c);
    return 1;
}

/* The stage loader's file name: "generated/spirv/" + the program's name with
 * its extension replaced, where a basename (extension included) of 38 or more
 * characters is cut into 30-character components. */
char *sh_mb_spirv_request(const char *name, const char *ext)
{
    const char *slash = strrchr(name, '/'), *base = slash ? slash + 1 : name, *dot = strrchr(base, '.');
    size_t dir_n = (size_t)(base - name), base_n = dot ? (size_t)(dot - base) : strlen(base), ext_n = strlen(ext);
    size_t pos = 0, i;
    char *out = (char *)malloc(16 + dir_n + base_n + base_n / 30 + ext_n + 1);
    if (!out) return NULL;
    memcpy(out, "generated/spirv/", 16); pos = 16;
    memcpy(out + pos, name, dir_n); pos += dir_n;
    if (base_n + ext_n < 38) {
        memcpy(out + pos, base, base_n); pos += base_n;
    } else {
        for (i = 0; i < base_n; i++) {
            if (i && i % 30 == 0) out[pos++] = '/';
            out[pos++] = base[i];
        }
    }
    memcpy(out + pos, ext, ext_n + 1);
    return out;
}

/* generated/renderprogs/permutations/<program>_<16 hex digits>.decl: the name
 * the permutation lookup formats (VK 0x141910010) and passes to DeclFind. */
int sh_mb_rp_permutation(const char *request, char **program, char mask[17])
{
    static const char prefix[] = "generated/renderprogs/permutations/";
    size_t n = strlen(request), pn = sizeof prefix - 1, i, prog_n;
    const char *m;
    if (n < pn + 1 + 1 + 16 + 5 || strncmp(request, prefix, pn) != 0 || strcmp(request + n - 5, ".decl") != 0)
        return 0;
    m = request + n - 5 - 16;
    if (m[-1] != '_') return 0;
    for (i = 0; i < 16; i++)
        if (!((m[i] >= '0' && m[i] <= '9') || (m[i] >= 'a' && m[i] <= 'f'))) return 0;
    prog_n = (size_t)(m - 1 - (request + pn));
    if (prog_n == 0) return 0;
    if (program && !(*program = sh_textn(request + pn, prog_n))) return 0;
    if (mask) { memcpy(mask, m, 16); mask[16] = 0; }
    return 1;
}

/* Files the engine writes or shares between every program (check 7). */
static const char *mb_rp_forbidden(const char *r)
{
    const char *slash = strrchr(r, '/');
    if (mb_starts(r, "decls/renderprogs/"))
        return "a shared render-program include (decls/renderprogs/) changes every program that includes it";
    if (!strcmp(slash ? slash + 1 : r, "vulkan_pipelines.bin"))
        return "vulkan_pipelines.bin is the engine's pipeline warm-up list";
    if (mb_starts(r, "generated/glslbinaries/"))
        return "generated/glslBinaries/ is the OpenGL driver's binary cache";
    if (mb_starts(r, "generated/glsl/"))
        return "generated/glsl/ is the engine's debug dump of generated GLSL";
    return NULL;
}

typedef struct mb_rp {
    sh_mb_bundle *b;
    const wchar_t *root;
    unsigned char *used;
} mb_rp;

#define MB_RP_ERR(strict, ...) do { if (strict) mb_error(rp->b, __VA_ARGS__); else mb_warn(rp->b, __VA_ARGS__); } while (0)

static sh_mb_file *mb_rp_find(mb_rp *rp, const char *request)
{
    size_t i;
    for (i = 0; i < rp->b->file_count; i++)
        if (!strcmp(rp->b->files[i].request, request)) { rp->used[i] = 1; return &rp->b->files[i]; }
    return NULL;
}

/* The file's bytes: a carried file from the folder, a pointer from the
 * installed game. Free with mb_rp_release. */
static unsigned char *mb_rp_bytes(mb_rp *rp, const sh_mb_file *f, size_t *len, int *heap)
{
    *heap = 0;
    *len = 0;
    if (f->stock) {
        unsigned char *bytes = NULL;
        if (!f->stock_source || sh_mb_stock_read(f->stock_source, f->blob, &bytes, len, f->path, NULL) != SH_MB_STOCK_OK) {
            mb_error(rp->b, "cannot read %s to check its render program", f->path);
            return NULL;
        }
        *heap = 1;
        return bytes;
    } else {
        char *rel = mb_strdup(f->path);
        wchar_t *wrel = NULL, *full;
        unsigned char *bytes;
        int wn;
        if (!rel) return NULL;
        for (char *p = rel; *p; p++) if (*p == '/') *p = '\\';
        wn = MultiByteToWideChar(CP_UTF8, 0, rel, -1, NULL, 0);
        if (wn > 0 && (wrel = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wn)) != NULL)
            MultiByteToWideChar(CP_UTF8, 0, rel, -1, wrel, wn);
        free(rel);
        full = wrel ? mb_wjoin(rp->root, wrel) : NULL;
        free(wrel);
        if (!full) return NULL;
        bytes = mb_read_wfile(full, MB_ANY_SIZE, len);
        free(full);
        if (!bytes) mb_error(rp->b, "cannot read %s to check its render program", f->path);
        return bytes;
    }
}

static void mb_rp_release(unsigned char *p, int heap)
{
    if (!p) return;
    if (heap) HeapFree(GetProcessHeap(), 0, p);
    else free(p);
}

/* Check 1: magic 0xB68800AD, then the checksum SetText (VK 0x141563030)
 * stores: MD5fold of the decl text without trailing spaces, CRs and LFs.
 * Returns the cooked bytes on success (the caller releases them). */
static unsigned char *mb_rp_check_bin(mb_rp *rp, const sh_mb_file *decl, const sh_mb_file *bin, int strict,
                                      size_t *bin_len, int *bin_heap)
{
    size_t dlen = 0, blen = 0;
    int dheap = 0, bheap = 0;
    unsigned char *d = mb_rp_bytes(rp, decl, &dlen, &dheap), *c;
    unsigned want, got;
    if (!d) return NULL;
    while (dlen && (d[dlen - 1] == ' ' || d[dlen - 1] == '\r' || d[dlen - 1] == '\n')) dlen--;
    want = sh_mb_md5fold(d, dlen);
    mb_rp_release(d, dheap);
    c = mb_rp_bytes(rp, bin, &blen, &bheap);
    if (!c) return NULL;
    if (blen < 8 || mb_be32(c) != 0xB68800ADu) {
        MB_RP_ERR(strict, "%s is not a cooked render program (magic 0xB68800AD missing)", bin->path);
        mb_rp_release(c, bheap);
        return NULL;
    }
    got = mb_be32(c + 4);
    if (got != want) {
        MB_RP_ERR(strict, "%s has checksum %08x but MD5fold of %s is %08x: the engine ignores it and compiles the decl text",
                  bin->path, got, decl->path, want);
        mb_rp_release(c, bheap);
        return NULL;
    }
    *bin_len = blen;
    *bin_heap = bheap;
    return c;
}

/* Check 2 on one SPIR-V file: header {4, hashA, hashB, length}, big-endian;
 * hashA is MD5fold of the stage text when it is known (stage != NULL). */
static void mb_rp_check_spirv(mb_rp *rp, const sh_mb_file *f, const unsigned char *stage, size_t stage_n, int strict)
{
    size_t len = 0;
    int heap = 0;
    unsigned char *s = mb_rp_bytes(rp, f, &len, &heap);
    if (!s) return;
    if (len < 16 || mb_be32(s) != 4u)
        MB_RP_ERR(strict, "%s: SPIR-V header version is not 4 (the engine stops with \"out of date\" at a map load)", f->path);
    else if (mb_be32(s + 12) != len - 16)
        MB_RP_ERR(strict, "%s: SPIR-V header length %u but %llu bytes follow it", f->path, mb_be32(s + 12),
                  (unsigned long long)(len - 16));
    else if (stage && mb_be32(s + 4) != sh_mb_md5fold(stage, stage_n))
        MB_RP_ERR(strict, "%s: SPIR-V hash %08x is not MD5fold of its stage text in the cooked program (%08x): "
                  "the engine stops with \"out of date\" at a map load",
                  f->path, mb_be32(s + 4), sh_mb_md5fold(stage, stage_n));
    mb_rp_release(s, heap);
}

/* One program unit (the program or one permutation): checks 1 to 3 for the
 * Vulkan files, check 1 for an OpenGL _pc.bin if one ships. `name` is what
 * the engine builds the SPIR-V names from. */
static void mb_rp_unit(mb_rp *rp, const sh_mb_file *decl, const char *stem, const char *name, int strict)
{
    static const char *const ext[3] = { ".vspv", ".fspv", ".cspv" };
    static const char *const stage_name[3] = { "vertex", "fragment", "compute" };
    char *req;
    const sh_mb_file *bin, *gl;
    unsigned char *c;
    size_t blen = 0, off[3], n[3];
    int heap = 0, k, r;

    req = sh_textf("%s_pc.bin", stem);
    if (!req) { mb_error(rp->b, "out of memory"); return; }
    gl = mb_rp_find(rp, req);
    free(req);
    if (gl) {
        size_t gl_len = 0;
        int gl_heap = 0;
        mb_rp_release(mb_rp_check_bin(rp, decl, gl, strict, &gl_len, &gl_heap), gl_heap);
    }
    req = sh_textf("%s_pc_vulkan.bin", stem);
    if (!req) { mb_error(rp->b, "out of memory"); return; }
    bin = mb_rp_find(rp, req);
    if (!bin) {
        MB_RP_ERR(strict, "%s ships no native/%s: Vulkan needs the cooked program", decl->path, req);
        free(req);
        return;
    }
    free(req);
    c = mb_rp_check_bin(rp, decl, bin, strict, &blen, &heap);
    if (!c) return;
    r = sh_mb_rp_stages(c, blen, off, n);
    for (k = 0; k < 3; k++) {
        const sh_mb_file *s;
        if (r == 1 && n[k] == 0) continue;
        if (!(req = sh_mb_spirv_request(name, ext[k]))) { mb_error(rp->b, "out of memory"); break; }
        s = mb_rp_find(rp, req);
        if (!s) {
            /* With the stage texts unknown, only the two stages every
             * drawing program has are required. */
            if (r == 1 || k < 2)
                MB_RP_ERR(strict, "%s needs native/%s (its %s stage): the engine stops with \"not found\" when it binds",
                          decl->path, req, stage_name[k]);
            free(req);
            continue;
        }
        free(req);
        mb_rp_check_spirv(rp, s, r == 1 ? c + off[k] : NULL, r == 1 ? n[k] : 0, strict);
    }
    if (r != 1)
        mb_warn(rp->b, "%s: the stage texts were not found, so SPIR-V hashes were not checked (version and length only)",
                bin->path);
    mb_rp_release(c, heap);
}

/* A permutation decl is decl text the engine parses like the program's. */
static int mb_rp_decl_ok(mb_rp *rp, const sh_mb_file *f, int strict)
{
    size_t len = 0;
    int heap = 0, ok;
    unsigned char *t = mb_rp_bytes(rp, f, &len, &heap);
    if (!t) return 0;
    ok = sh_decl_text_well_formed(t, len);
    if (!ok) MB_RP_ERR(strict, "%s is not a well-formed decl", f->path);
    mb_rp_release(t, heap);
    return ok;
}

static int mb_rp_last_has_dot(const char *name, size_t n)
{
    size_t i = n;
    while (i > 0 && name[i - 1] != '/') i--;
    return memchr(name + i, '.', n - i) != NULL;
}

/* Check 6: a material names a program in quotes (the lexer cuts a bare name
 * at '/', '.' or '-'), and a mod program has no '.' in its last component
 * (the cooked-name builder strips from the last '.'). */
static void mb_rp_check_material(mb_rp *rp, const sh_mb_file *f)
{
    static const char *const keys[] = { "addProgram", "ambientProgram", "blendProgram", "depthFixupProgram",
                                        "fadePerturbProgram", "interactionProgram", "particleLightAtlasProgram",
                                        "shadowProgram", "stageProgram", "zprepassProgram", NULL };
    size_t len = 0, pos = 0;
    int heap = 0, strict = 1;
    unsigned char *t = mb_rp_bytes(rp, f, &len, &heap);
    mb_tok prev = { TK_END, NULL, 0 }, k;
    if (!t) return;
    for (;;) {
        k = mb_next_tok(t, len, &pos);
        if (k.kind == TK_END) break;
        if (prev.kind == TK_WORD && (k.kind == TK_WORD || k.kind == TK_STR)) {
            int i;
            for (i = 0; keys[i]; i++) if (mb_ieq_n(prev.p, prev.n, keys[i])) break;
            if (keys[i]) {
                size_t j;
                int bare_bad = 0;
                if (k.kind == TK_WORD)
                    for (j = 0; j < k.n; j++) if (strchr("/\\:.$-", k.p[j])) { bare_bad = 1; break; }
                if (bare_bad)
                    MB_RP_ERR(strict, "%s: %s %.*s must be quoted (the engine reads a bare program name only up to '/', '.' or '-')",
                              f->path, keys[i], (int)k.n, k.p);
                else if (k.n > 5 && mb_ieq_n(k.p, 5, "mods/") && mb_rp_last_has_dot(k.p, k.n))
                    MB_RP_ERR(strict, "%s: program %.*s has a '.' in its last component, which the engine's file names cut",
                              f->path, (int)k.n, k.p);
                prev.kind = TK_END;
                continue;
            }
        }
        prev = k;
    }
    mb_rp_release(t, heap);
}

static int mb_rp_relevant(const char *r)
{
    return mb_starts(r, "generated/renderprogs/") || mb_starts(r, "generated/spirv/") ||
           mb_starts(r, "generated/decls/renderprog/");
}

static void mb_check_renderprogs(sh_mb_bundle *b, const wchar_t *root)
{
    mb_rp ctx, *rp = &ctx;
    size_t i, j, any = 0;
    char *program, mask[17], *stem;
    ctx.b = b;
    ctx.root = root;
    ctx.used = (unsigned char *)calloc(b->file_count ? b->file_count : 1, 1);
    if (!ctx.used) { mb_error(b, "out of memory"); return; }

    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        if (!f->ptype || !f->pname) continue;
        if (f->is_decl && (!strcmp(f->ptype, "material") || !strcmp(f->ptype, "material2"))) mb_rp_check_material(rp, f);
        if (mb_rp_relevant(f->request)) any = 1;
    }
    if (!any) { free(ctx.used); return; }

    /* Each program decl, its permutations and their files. A shadow replaces
     * a stock program, whose other files the game may still provide, so its
     * missing files only warn. */
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        int strict, perms = 0;
        if (!f->is_decl || !f->ptype || !f->pname || strcmp(f->ptype, "renderProg") != 0) continue;
        ctx.used[i] = 1;
        strict = !f->shadowed;
        if (f->shadowed)
            mb_warn(b, "%s replaces the built-in render program %s for every material that names it", f->path, f->pname);
        if (mb_rp_last_has_dot(f->pname, strlen(f->pname))) {
            MB_RP_ERR(1, "%s: program %s has a '.' in its last component, which the engine's file names cut",
                      f->path, f->pname);
            continue;
        }
        if (!(stem = sh_textf("generated/renderprogs/%s", f->pname))) { mb_error(b, "out of memory"); break; }
        mb_rp_unit(rp, f, stem, f->pname, strict);
        free(stem);
        for (j = 0; j < b->file_count; j++) {
            const sh_mb_file *p = &b->files[j];
            int same;
            program = NULL;
            same = sh_mb_rp_permutation(p->request, &program, mask) && strcmp(program, f->pname) == 0;
            free(program);
            if (!same) continue;
            ctx.used[j] = 1;
            perms++;
            if (!mb_rp_decl_ok(rp, p, strict)) continue;
            /* the stem is the request without ".decl" */
            if (!(stem = sh_textn(p->request, strlen(p->request) - 5))) { mb_error(b, "out of memory"); break; }
            mb_rp_unit(rp, p, stem, p->request, strict);
            free(stem);
        }
        if (!perms)
            MB_RP_ERR(strict, "%s ships no permutation decl (generated/renderprogs/permutations/%s_<16 hex digits>.decl): "
                      "on GPUs with the AMD shader extensions the program binds no shaders",
                      f->path, f->pname);
    }

    /* Render-program files no program of the bundle reads. */
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        const char *r = f->request;
        if (ctx.used[i] || !f->ptype) continue;
        if (mb_starts(r, "generated/renderprogs/permutations/") && mb_ends(r, ".decl")) {
            program = NULL;
            if (sh_mb_rp_permutation(r, &program, mask))
                MB_RP_ERR(1, "%s is a permutation of %s, which this mod does not include; add the program's decl or delete the permutation", f->path, program);
            else if (!program)
                MB_RP_ERR(1, "%s: a permutation decl is named <program>_<16 hex digits>.decl", f->path);
            free(program);
        } else if (mb_starts(r, "generated/renderprogs/") && mb_ends(r, ".bin")) {
            MB_RP_ERR(1, "%s: no render program of this mod reads it; add its decl or delete the file", f->path);
        } else if (mb_starts(r, "generated/spirv/")) {
            mb_rp_check_spirv(rp, f, NULL, 0, 1);
            mb_warn(b, "%s: no render program of this mod uses it; it can be deleted", f->path);
        }
    }
    free(ctx.used);
}

/* ------------------------------------------------------ classification ---- */

static size_t mb_text_end(const unsigned char *t, size_t n)
{
    while (n && (t[n - 1] == '\n' || t[n - 1] == '\r')) n--;
    return n;
}

int sh_mb_text_same(const unsigned char *a, size_t an, const unsigned char *b, size_t bn)
{
    size_t i = 0, j = 0;
    if (!a || !b) return 0;
    an = mb_text_end(a, an);
    bn = mb_text_end(b, bn);
    for (;;) {
        if (i + 1 < an && a[i] == '\r' && a[i + 1] == '\n') i++;
        if (j + 1 < bn && b[j] == '\r' && b[j + 1] == '\n') j++;
        if (i == an || j == bn) return i == an && j == bn;
        if (a[i] != b[j]) return 0;
        i++;
        j++;
    }
}

/* Decl-grammar text: a decl under generated/decls/, a snapModule decl, or a render program's permutation
 * decl (generated/renderprogs/permutations/<program>_<mask>.decl), which the engine parses like its
 * program's decl. Its identity is its text and a copy at a game name is never a binary. */
static int mb_decl_text(const sh_mb_file *f)
{
    return f->is_decl || f->is_module || sh_mb_rp_permutation(f->request, NULL, NULL);
}

/* A decl-grammar copy at a game name whose text is the game's but for line ends (an export that turned CRLF
 * into LF) is the game's file: a pointer recording the game's bytes, served from the player's disk. Anything
 * else (an edited copy, or a name the game does not hold) stays as it is. */
static wchar_t *mb_file_wpath(const wchar_t *root, const char *path);
static void mb_text_pointer(sh_mb_bundle *b, sh_mb_file *f, const wchar_t *root)
{
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size = 0;
    unsigned char *game = NULL, *copy;
    size_t glen = 0, clen = 0;
    wchar_t *full;
    if (sh_mb_stock_identify(f->request, sha, &size) != SH_MB_STOCK_OK) return;
    if (sh_mb_stock_read(f->request, sha, &game, &glen, f->path, NULL) != SH_MB_STOCK_OK) return;
    full = sh_mb_payload_wpath(root, f->path);
    copy = full ? mb_read_wfile(full, MB_ANY_SIZE, &clen) : NULL;
    free(full);
    copy = mb_engine_text(b, copy, &clen);
    if (copy && sh_mb_text_same(game, glen, copy, clen)) {
        char *source = mb_strdup(f->request);
        if (!source) {
            mb_error(b, "out of memory");
        } else {
            f->stock = 1;
            f->stock_source = source;
            memcpy(f->blob, sha, sizeof sha);
            f->size = size;
        }
    }
    free(copy);
    HeapFree(GetProcessHeap(), 0, game);
}

/* Whether f's name is under the mod's own namespace: 1 yes; 0 no, with the rule it misses in `why`. A decl
 * is named mods/<salt>/...; a skins decl by the mesh it skins and a raw file by its path, either containing
 * /mods/<salt>/ or the engine's '_' spelling of it; a module lives in maps/modules/mods/<salt>/; a bank's
 * stem starts with the key. Pure: the sub-rules of a name under it are the caller's. */
static int mb_ns_test(const sh_mb_bundle *b, const sh_mb_file *f, char **why)
{
    char ns_decl[SH_MB_ID_MAX + 8], ns_raw[SH_MB_ID_MAX + 8];
    char *slashed;
    int under;
    _snprintf_s(ns_decl, sizeof ns_decl, _TRUNCATE, "mods/%s/", b->id);
    _snprintf_s(ns_raw, sizeof ns_raw, _TRUNCATE, "/mods/%s/", b->id);
    if (f->is_module) {
        char mod_ns[SH_MB_ID_MAX + 32];
        _snprintf_s(mod_ns, sizeof mod_ns, _TRUNCATE, "maps/modules/mods/%s/", b->id);
        if (mb_starts(f->request, mod_ns)) return 1;
        return mb_cause(why, "a snapModule decl must be maps/modules/mods/<this folder's name>/<name>.decl");
    }
    if (f->is_decl && f->ptype && _stricmp(f->ptype, "skins") == 0) {
        char *p;
        if (!(slashed = sh_textf("/%s", f->pname ? f->pname : ""))) return mb_cause(why, "out of memory");
        for (p = slashed; *p; p++) *p = (char)tolower((unsigned char)*p);
        under = strstr(slashed, ns_raw) != NULL;
        free(slashed);
        if (under) return 1;
        return mb_cause(why, "skins decl %s does not name a mesh under /mods/<this folder's name>/", f->pname ? f->pname : "");
    }
    if (f->is_decl) {
        if (f->pname && mb_starts(f->pname, ns_decl)) return 1;
        return mb_cause(why, "decl %s %s is outside mods/<this folder's name>/", f->ptype ? f->ptype : "", f->pname ? f->pname : "");
    }
    if (mb_ends(f->request, ".bnk")) {
        return sh_mb_bank_rule(f->request, b->id, why);
    }
    if (!(slashed = sh_textf("/%s", f->request))) return mb_cause(why, "out of memory");
    under = strstr(slashed, ns_raw) != NULL;
    free(slashed);
    if (under) return 1;
    return mb_cause(why, "it is not under a mods folder named like this mod folder");
}

/* SH_MB_CLASS_* of one file of a built or loaded bundle. */
static int mb_class_of(const sh_mb_bundle *b, const sh_mb_file *f)
{
    int restore = f->stock && f->stock_source && sh_mb_stock_restore(f->request, f->stock_source);
    int in_ns = !restore && mb_ns_test(b, f, NULL);
    /* An editor type outside the key is a local tweak; under the key it is a
     * Toybox row the mod adds and travels with it */
    if (sh_mb_editor_time(f->request) && !in_ns) return SH_MB_CLASS_EDITOR;
    if (restore) return SH_MB_CLASS_SURFACE;
    if (in_ns) return f->stock ? SH_MB_CLASS_BORROW : SH_MB_CLASS_ADD;
    return SH_MB_CLASS_REPLACE;
}

static void mb_classify_all(sh_mb_bundle *b)
{
    size_t i;
    memset(&b->classes, 0, sizeof b->classes);
    for (i = 0; i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        f->edited = 0;
        f->cls = mb_class_of(b, f);
        switch (f->cls) {
        case SH_MB_CLASS_ADD: b->classes.adds++; break;
        case SH_MB_CLASS_BORROW: b->classes.borrows++; break;
        case SH_MB_CLASS_REPLACE: b->classes.replaces++; break;
        case SH_MB_CLASS_EDITOR: b->classes.editor++; break;
        case SH_MB_CLASS_SURFACE: b->classes.surfaces++; break;
        default: break;
        }
    }
}

/* The canonical shadows of a bundle that is not grandfathered: every file
 * the classification put at a game name outside the namespace. */
static void mb_derive_shadows(sh_mb_bundle *b)
{
    size_t i, n = 0;
    for (i = 0; i < b->shadow_count; i++) free(b->shadows[i]);
    free(b->shadows);
    b->shadows = NULL;
    b->shadow_count = 0;
    for (i = 0; i < b->file_count; i++) if (b->files[i].shadowed) n++;
    if (!n) return;
    b->shadows = (char **)calloc(n, sizeof(char *));
    if (!b->shadows) { mb_error(b, "out of memory"); return; }
    for (i = 0; i < b->file_count; i++) {
        if (!b->files[i].shadowed) continue;
        b->shadows[b->shadow_count] = mb_strdup(b->files[i].request);
        if (!b->shadows[b->shadow_count]) { mb_error(b, "out of memory"); return; }
        b->shadow_count++;
    }
    qsort(b->shadows, b->shadow_count, sizeof(char *), mb_str_cmp);
}

static int mb_cstr_cmp(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

static sh_mb_bank_need_fn volatile g_bank_need;
void sh_mb_set_bank_need(sh_mb_bank_need_fn fn) { InterlockedExchangePointer((void *volatile *)&g_bank_need, (void *)fn); }

/* registries "banks": the stock banks the mod's sound decls need loaded on
 * demand (each once, byte order), with one note per bank naming the first
 * decl that needs it. */
static void mb_registry_banks(sh_mb_bundle *b, mb_buf *o, int *first)
{
    /* As many banks as the mod's sounds need, with no count of its own. */
    sh_mb_bank_need_fn need = g_bank_need;
    char (*banks)[80] = NULL, **ord = NULL;
    const char **why = NULL;
    size_t i, n = 0, k, cap = 0;
    if (!need) return;
    /* A sound is its decl's name: one of the mod's own (whose event carries the namespace, so it is the mod's
     * bank's), or one of DOOM's a text names, such as a stock event's own name (every event is a sound decl). */
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        size_t q;
        for (q = 0; q <= f->event_count; q++) {
            char bank[80];
            const char *name = q < f->event_count ? f->events[q] : f->pname;
            const char *type = q < f->event_count ? "sound" : f->ptype;
            if (!type || !name || _stricmp(type, "sound") != 0) continue;
            if (!need(name, bank, sizeof bank) || !bank[0]) continue;
            for (k = 0; k < n && strcmp(banks[k], bank); k++) {}
            if (k < n) continue;
            if (n == cap) {
                size_t next = cap ? cap * 2 : 16;
                char (*nb)[80] = (char (*)[80])realloc(banks, next * sizeof *banks);
                const char **nw = nb ? (const char **)realloc((void *)why, next * sizeof *why) : NULL;
                if (nb) banks = nb;
                if (!nb || !nw) { mb_error(b, "out of memory listing the game's sound banks the mod needs"); free(banks); free((void *)why); return; }
                why = nw;
                cap = next;
            }
            strcpy_s(banks[n], sizeof banks[n], bank);
            why[n] = name;
            n++;
        }
    }
    if (!n || !(ord = (char **)malloc(n * sizeof *ord))) {
        if (n) mb_error(b, "out of memory listing the game's sound banks the mod needs");
        free(banks);
        free((void *)why);
        return;
    }
    for (i = 0; i < n; i++) {
        ord[i] = banks[i];
        mb_note(b, "sound %s plays a game event only %s holds, a bank SnapMap skips; it is loaded once per session "
                "for a map that declares this mod", why[i], banks[i]);
    }
    qsort(ord, n, sizeof ord[0], mb_cstr_cmp);
    mb_puts(o, *first ? "\"banks\":[" : ",\"banks\":[");
    for (i = 0; i < n; i++) {
        if (i) mb_put(o, ",", 1);
        mb_put_jcstr(o, ord[i]);
    }
    mb_put(o, "]", 1);
    *first = 0;
    free(ord);
    free(banks);
    free((void *)why);
}

/* The product block's "registries" object: what the
 * product will generate from this bundle when a map declares it. Keys in
 * byte order; members only when not empty. */
/* A strings key is `<salt>_<name>`: the salt, an underscore, and a name of letters, digits and underscores.
 * No '/': the engine's string ids are only exercised with [a-z0-9_]. Keys compare without case. */
static int mb_string_key_ok(const char *key, const char *salt)
{
    size_t n = strlen(salt), i;
    if (!n || _strnicmp(key, salt, n) != 0 || key[n] != '_' || !key[n + 1]) return 0;
    for (i = n + 1; key[i]; i++)
        if (!((key[i] >= 'a' && key[i] <= 'z') || (key[i] >= 'A' && key[i] <= 'Z') ||
              (key[i] >= '0' && key[i] <= '9') || key[i] == '_')) return 0;
    return 1;
}

typedef struct mb_ce_ctx { sh_mb_bundle *b; const wchar_t *root; } mb_ce_ctx;

static int mb_ce_name_same(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b) {
        char x = *a == '\\' ? '/' : (char)tolower((unsigned char)*a);
        char y = *b == '\\' ? '/' : (char)tolower((unsigned char)*b);
        if (x != y) return 0;
    }
    return !*a && !*b;
}

/* The text of the mod's own md6Def `name`, read from its folder (clip events' build check). */
static int mb_ce_text(void *context, const char *name, char **text, size_t *len)
{
    mb_ce_ctx *c = (mb_ce_ctx *)context;
    size_t i;
    *text = NULL;
    *len = 0;
    for (i = 0; i < c->b->file_count; i++) {
        const sh_mb_file *f = &c->b->files[i];
        wchar_t *path;
        unsigned char *data;
        if (!f->ptype || !f->pname || _stricmp(f->ptype, "md6Def") != 0 || !mb_ce_name_same(f->pname, name)) continue;
        if (f->absent || !c->root) return 0;
        path = sh_mb_payload_wpath(c->root, f->path);
        data = path ? mb_read_wfile(path, MB_ANY_SIZE, len) : NULL;
        free(path);
        data = mb_engine_text(c->b, data, len);
        if (!data) return -1;
        *text = (char *)data;
        return 1;
    }
    return 0;
}

/* 1 when the author's "animation_events" lists the md6Def `name`. */
static int mb_ce_listed(const sh_mb_bundle *b, const char *name)
{
    mbj *extra = name && b->extra ? mbj_parse(b->extra, strlen(b->extra), NULL) : NULL;
    const mbj *list = extra ? mbj_get(extra, "animation_events") : NULL;
    size_t i;
    int found = 0;
    for (i = 0; list && list->t == MBJ_ARR && i < list->count && !found; i++)
        found = list->items[i] && list->items[i]->t == MBJ_STR && mb_ce_name_same(list->items[i]->s, name);
    mbj_free(extra);
    return found;
}

static void mb_ce_warn(void *context, const char *line)
{
    mb_warn((sh_mb_bundle *)context, "%s", line);
}

/* registries "clipEvents": the author's "animation_events" checked and recorded (clip_events.h). A value that is
 * not a list, or an entry that is not a name, is left out with a warning, never failing the build. */
static void mb_registry_clip_events(sh_mb_bundle *b, const wchar_t *root, const mbj *extra, mb_buf *o, int *first)
{
    const mbj *list = extra ? mbj_get(extra, "animation_events") : NULL;
    const char **names;
    char *json;
    size_t i;
    int n = 0, oom = 0;
    mb_ce_ctx c;
    if (!list) return;
    if (list->t != MBJ_ARR) {
        mb_warn(b, "mod.json \"animation_events\" is not a list, so it was ignored. Write it as a list of this mod's md6Def "
                "names, like \"animation_events\": [\"mods/<folder name>/<path>.md6\"].");
        return;
    }
    if (!list->count) return;
    names = (const char **)calloc(list->count, sizeof *names);
    if (!names) { mb_error(b, "out of memory"); return; }
    for (i = 0; i < list->count; i++) {
        const mbj *e = list->items[i];
        if (!e || e->t != MBJ_STR || !e->n || strlen(e->s) != e->n || strchr(e->s, '"') || strchr(e->s, '\\')) {
            mb_warn(b, "mod.json \"animation_events\" entry %zu is not an md6Def name, so it was ignored. Write each entry "
                    "as a name in quotes, like \"mods/<folder name>/<path>.md6\".", i + 1);
            continue;
        }
        names[n++] = e->s;
    }
    c.b = b;
    c.root = root;
    json = n ? sh_ce_build_registry(b->id, names, n, mb_ce_text, &c, mb_ce_warn, b, &oom) : NULL;
    free((void *)names);
    if (oom) { free(json); mb_error(b, "out of memory"); return; }
    if (!json) return;
    mb_puts(o, *first ? "\"clipEvents\":" : ",\"clipEvents\":");
    mb_puts(o, json);
    *first = 0;
    free(json);
}

/* registries "attachmentTags": the author's "attachment_tags" checked and recorded (attach_tags.h), as the
 * "animation_events" are above: a value that is not a list, or an entry that is not a name, is left out with a
 * warning, never failing the build. */
static void mb_registry_attach_tags(sh_mb_bundle *b, const wchar_t *root, const mbj *extra, mb_buf *o, int *first)
{
    const mbj *list = extra ? mbj_get(extra, "attachment_tags") : NULL;
    const char **names;
    char *json;
    size_t i;
    int n = 0, oom = 0;
    mb_ce_ctx c;
    if (!list) return;
    if (list->t != MBJ_ARR) {
        mb_warn(b, "mod.json \"attachment_tags\" is not a list, so it was ignored. Write it as a list of this mod's "
                "md6Def names, like \"attachment_tags\": [\"mods/<folder name>/<path>.md6\"].");
        return;
    }
    if (!list->count) return;
    names = (const char **)calloc(list->count, sizeof *names);
    if (!names) { mb_error(b, "out of memory"); return; }
    for (i = 0; i < list->count; i++) {
        const mbj *e = list->items[i];
        if (!e || e->t != MBJ_STR || !e->n || strlen(e->s) != e->n || strchr(e->s, '"') || strchr(e->s, '\\')) {
            mb_warn(b, "mod.json \"attachment_tags\" entry %zu is not an md6Def name, so it was ignored. Write each "
                    "entry as a name in quotes, like \"mods/<folder name>/<path>.md6\".", i + 1);
            continue;
        }
        names[n++] = e->s;
    }
    c.b = b;
    c.root = root;
    json = n ? sh_at_build_registry(b->id, names, n, mb_ce_text, &c, mb_ce_warn, b, &oom) : NULL;
    free((void *)names);
    if (oom) { free(json); mb_error(b, "out of memory"); return; }
    if (!json) return;
    mb_puts(o, *first ? "\"attachmentTags\":" : ",\"attachmentTags\":");
    mb_puts(o, json);
    *first = 0;
    free(json);
}

/* The text of one hands_subweb fragment listed by author path (or engine request path). */
static int mb_hs_read(void *context, const char *author_path, char **text, size_t *len, char **request)
{
    mb_ce_ctx *c = (mb_ce_ctx *)context;
    size_t i;
    *text = NULL;
    *len = 0;
    if (request) *request = NULL;
    for (i = 0; i < c->b->file_count; i++) {
        const sh_mb_file *f = &c->b->files[i];
        wchar_t *wpath;
        unsigned char *data;
        if (!f->path || !f->request) continue;
        if (!mb_ce_name_same(f->path, author_path) && !mb_ce_name_same(f->request, author_path)) continue;
        if (f->absent || !c->root) return 0;
        wpath = sh_mb_payload_wpath(c->root, f->path);
        data = wpath ? mb_read_wfile(wpath, MB_ANY_SIZE, len) : NULL;
        free(wpath);
        data = mb_engine_text(c->b, data, len);
        if (!data) return -1;
        *text = (char *)data;
        if (request) *request = sh_text(f->request);
        return 1;
    }
    return 0;
}

/* Link each weapon decl that names one of this mod's hands_subweb subWebs to that fragment file
 * as a handsSubweb need so unit closures and Play views keep the fragment and its animations. */
static void mb_link_hands_subwebs(sh_mb_bundle *b, const wchar_t *root, const char *hs_json)
{
    mbj *arr = mbj_parse(hs_json, strlen(hs_json), NULL);
    typedef struct { const char *subweb; const char *req; } hs_pair;
    hs_pair *pairs = NULL;
    size_t np = 0, cp = 0, i, j, k;
    if (!arr || arr->t != MBJ_ARR) { mbj_free(arr); return; }
    for (i = 0; i < arr->count; i++) {
        const mbj *ent = arr->items[i];
        const mbj *req = ent && ent->t == MBJ_OBJ ? mbj_get(ent, "request") : NULL;
        const mbj *sws = ent && ent->t == MBJ_OBJ ? mbj_get(ent, "subwebs") : NULL;
        if (!req || req->t != MBJ_STR || !req->s || !req->s[0] || !sws || sws->t != MBJ_ARR) continue;
        for (j = 0; j < sws->count; j++) {
            const mbj *sw = sws->items[j];
            if (!sw || sw->t != MBJ_STR || !sw->s || !sw->s[0]) continue;
            if (np == cp) {
                size_t nc = cp ? cp * 2 : 8;
                hs_pair *g = (hs_pair *)realloc(pairs, nc * sizeof *g);
                if (!g) { free(pairs); mbj_free(arr); mb_error(b, "out of memory"); return; }
                pairs = g; cp = nc;
            }
            pairs[np].subweb = sw->s;
            pairs[np].req = req->s;
            np++;
        }
    }
    if (!np) { free(pairs); mbj_free(arr); return; }
    for (i = 0; i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        wchar_t *full;
        size_t len = 0;
        unsigned char *text;
        int added = 0;
        if (!f->is_decl || f->stock || !f->ptype || _stricmp(f->ptype, "weapon") != 0) continue;
        full = sh_mb_payload_wpath(root, f->path);
        if (!full) { mb_error(b, "out of memory"); break; }
        text = mb_read_wfile(full, MB_ANY_SIZE, &len);
        free(full);
        if (!text) continue;
        for (k = 0; k < np; k++) {
            size_t sl = strlen(pairs[k].subweb);
            const char *p = (const char *)text, *end = (const char *)text + len;
            int found = 0;
            while (p < end) {
                const char *q = (const char *)memchr(p, '"', (size_t)(end - p));
                if (!q || (size_t)(end - q) < sl + 2) break;
                if (q[sl + 1] == '"' && _strnicmp(q + 1, pairs[k].subweb, sl) == 0) { found = 1; break; }
                p = q + 1;
            }
            if (found) {
                if (!mb_add_need(f, "handsSubweb", pairs[k].req, strlen(pairs[k].req))) mb_error(b, "out of memory");
                else added = 1;
            }
        }
        if (added) qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
        free(text);
    }
    free(pairs);
    mbj_free(arr);
}

/* registries "handsSubwebs": the author's "hands_subwebs" checked and recorded (hands_subweb.h). */
static void mb_registry_hands_subwebs(sh_mb_bundle *b, const wchar_t *root, const mbj *extra, mb_buf *o, int *first)
{
    const mbj *list = extra ? mbj_get(extra, "hands_subwebs") : NULL;
    const char **paths;
    char *json;
    size_t i;
    int n = 0, oom = 0;
    mb_ce_ctx c;
    if (!list) return;
    if (list->t != MBJ_ARR) {
        mb_warn(b, "mod.json \"hands_subwebs\" is not a list, so it was ignored. Write it as a list of relative "
                "paths inside this mod, like \"hands_subwebs\": [\"decls/hands_subweb/example.decl\"].");
        return;
    }
    if (!list->count) return;
    paths = (const char **)calloc(list->count, sizeof *paths);
    if (!paths) { mb_error(b, "out of memory"); return; }
    for (i = 0; i < list->count; i++) {
        const mbj *e = list->items[i];
        if (!e || e->t != MBJ_STR || !e->n || strlen(e->s) != e->n || strchr(e->s, '"')) {
            mb_warn(b, "mod.json \"hands_subwebs\" entry %zu is not a path string, so it was ignored.", i + 1);
            continue;
        }
        paths[n++] = e->s;
    }
    c.b = b;
    c.root = root;
    json = n ? sh_hs_build_registry(b->id, paths, n, mb_hs_read, &c, mb_ce_warn, b, &oom) : NULL;
    free((void *)paths);
    if (oom) { free(json); mb_error(b, "out of memory"); return; }
    if (!json) return;
    mb_link_hands_subwebs(b, root, json);
    mb_puts(o, *first ? "\"" SH_HS_REGISTRY_KEY "\":" : ",\"" SH_HS_REGISTRY_KEY "\":");
    mb_puts(o, json);
    *first = 0;
    free(json);
}

static void mb_registries(sh_mb_bundle *b, const wchar_t *root)
{
    mb_buf o = {0};
    size_t i;
    int any, first = 1;
    mbj *extra = NULL;
    const mbj *strings = NULL, *en = NULL;
    if (b->extra) extra = mbj_parse(b->extra, strlen(b->extra), NULL);
    mb_put(&o, "{", 1);
    mb_registry_attach_tags(b, root, extra, &o, &first);   /* "attachmentTags" sorts first */
    mb_registry_banks(b, &o, &first);   /* then "banks" */
    mb_registry_clip_events(b, root, extra, &o, &first);   /* then "clipEvents" */
    for (i = 0, any = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        if (!f->ptype || !f->pname || _stricmp(f->ptype, "snapAIEncounter") != 0) continue;
        mb_puts(&o, any ? "," : first ? "\"conductor\":[" : ",\"conductor\":[");
        mb_put_jcstr(&o, f->pname);
        any = 1;
    }
    if (any) { mb_put(&o, "]", 1); first = 0; }
    mb_registry_hands_subwebs(b, root, extra, &o, &first); /* then "handsSubwebs" */
    strings = extra ? mbj_get(extra, "strings") : NULL;
    en = strings && strings->t == MBJ_OBJ ? mbj_get(strings, "en") : NULL;
    if (en && en->t == MBJ_OBJ && en->count) {
        /* A key the game or the product defines is an edit of that string ("stringEdits"); every other key
         * is the mod's own, named under its salt ("strings"). */
        char **keys = (char **)calloc(en->count, sizeof(char *)), **edits = (char **)calloc(en->count, sizeof(char *));
        size_t n = 0, ne = 0;
        for (i = 0; keys && edits && i < en->count; i++) {
            char *k = mb_strndup(en->keys[i], en->klen[i]);
            if (!k) continue;
            if (sh_strkey_is_edit(k, strlen(k))) edits[ne++] = k;
            else keys[n++] = k;
        }
        if (edits && ne) {
            qsort(edits, ne, sizeof(char *), mb_cstr_cmp);
            mb_puts(&o, first ? "\"stringEdits\":[" : ",\"stringEdits\":[");
            for (i = 0; i < ne; i++) {
                if (i) mb_put(&o, ",", 1);
                mb_put_jcstr(&o, edits[i]);
            }
            mb_put(&o, "]", 1);
            first = 0;
            mb_note(b, "changes the text of %zu string%s the game or Snapmap+ defines: they apply %s", ne,
                    ne == 1 ? "" : "s", "where this mod's other edits apply");
        }
        if (keys && n) {
            qsort(keys, n, sizeof(char *), mb_cstr_cmp);
            mb_puts(&o, first ? "\"strings\":[" : ",\"strings\":[");
            for (i = 0; i < n; i++) {
                if (i) mb_put(&o, ",", 1);
                mb_put_jcstr(&o, keys[i]);
                if (!mb_string_key_ok(keys[i], b->id))
                    mb_error(b, "mod.json strings key %s does not start with %s_; press Refresh and Snapmap+ names it "
                             "so (a key the game already defines changes that game string instead)", keys[i], b->id);
            }
            mb_put(&o, "]", 1);
        }
        for (i = 0; keys && i < n; i++) free(keys[i]);
        for (i = 0; edits && i < ne; i++) free(edits[i]);
        free(keys);
        free(edits);
    }
    mbj_free(extra);
    mb_put(&o, "}", 1);
    free(b->registries);
    b->registries = o.oom ? NULL : o.p;
    if (o.oom) { free(o.p); mb_error(b, "out of memory"); }
}

static void mb_counts_cb(void *context, const char *file, const sh_dt_counts *counts)
{
    (void)file;
    *(sh_dt_counts *)context = *counts;
}

/* The wide path of a file under the folder. */
static wchar_t *mb_file_wpath(const wchar_t *root, const char *path)
{
    wchar_t *w, *full, *q;
    int wn = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
    if (wn <= 0 || !(w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wn))) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, path, -1, w, wn);
    for (q = w; *q; q++) if (*q == L'/') *q = L'\\';
    full = mb_wjoin(root, w);
    free(w);
    return full;
}

static wchar_t *mb_manifest_path(const wchar_t *folder, int create);

/* Compiled rows use a stable file per author ID across rebuilds. */
static wchar_t *mb_compiled_path(const wchar_t *root, const char *rel, int create)
{
    wchar_t *manifest, *leaf, *path;
    char digest[65];
    DWORD attrs;
    if (strncmp(rel, "decls/snapeditorentitydef/", 26) || !mb_ends(rel, ".decl")) return NULL;
    manifest = mb_manifest_path(root, create);
    if (!manifest) return NULL;
    leaf = wcsrchr(manifest, L'\\');
    *leaf = 0;
    sh_mb_sha256_hex(rel, strlen(rel), digest);
    path = sh_wtextf(L"%s\\tile-%hs.decl", manifest, digest);
    free(manifest);
    attrs = path ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        free(path); return NULL;
    }
    return path;
}

/* Where the build keeps the line a speech decl speaks, served as the mod's file `rel` (audio/<name>.wav):
 * <folder>\.build\speech\<SHA-256 of rel>.wav. `create` makes the folders. */
static wchar_t *mb_speech_path(const wchar_t *root, const char *rel, int create)
{
    wchar_t *manifest = mb_manifest_path(root, create), *leaf, *dir, *path = NULL;
    char digest[65];
    if (!manifest) return NULL;
    leaf = wcsrchr(manifest, L'\\');
    *leaf = 0;
    dir = sh_wtextf(L"%s\\speech", manifest);
    free(manifest);
    if (dir && (!create || CreateDirectoryW(dir, NULL) || GetLastError() == ERROR_ALREADY_EXISTS)) {
        sh_mb_sha256_hex(rel, strlen(rel), digest);
        path = sh_wtextf(L"%s\\%hs.wav", dir, digest);
    }
    free(dir);
    return path;
}

wchar_t *sh_mb_payload_wpath(const wchar_t *root, const char *rel)
{
    wchar_t *plain = mb_file_wpath(root, rel), *compiled;
    int alias = mb_starts(rel, "native/") && sh_mb_editor_time(rel + 7);
    int tile = mb_starts(rel, "decls/snapeditorentitydef/");
    int spoken = mb_starts(rel, "audio/") && mb_ends(rel, ".wav");
    if (plain && (tile || alias || spoken) && GetFileAttributesW(plain) == INVALID_FILE_ATTRIBUTES) {
        if (alias) {
            char *aliased = sh_textf("editor/%s", rel);
            compiled = aliased ? mb_file_wpath(root, aliased) : NULL;
            free(aliased);
        } else if (spoken) compiled = mb_speech_path(root, rel, 0);
        else compiled = mb_compiled_path(root, rel, 0);
        DWORD attr = compiled ? GetFileAttributesW(compiled) : INVALID_FILE_ATTRIBUTES;
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
            free(plain); return compiled;
        }
        free(compiled);
    }
    return plain;
}

char *sh_mb_payload_path(const char *folder, const char *rel)
{
    wchar_t *root = folder ? sh_mb_wpath(folder) : NULL;
    wchar_t *path = root && rel ? sh_mb_payload_wpath(root, rel) : NULL;
    char *utf8 = sh_mb_utf8(path);
    free(root); free(path);
    return utf8;
}

/* Derived edits: every decl the mod carries at a game name with other bytes is an edited copy. Its
 * structural diff against the game's text of the same decl is recorded (b->edits); the product applies it
 * per map and never serves the copy. A copy or a game text outside the decl grammar is refused. */
/* The edited copies (sh_mb_file.edited): each REPLACE file the bundle's edits
 * name moves from classes.replaces to classes.edits. After mb_classify_all,
 * once the edits are derived (a build) or read (a load). */
static void mb_mark_edited_cb(void *context, const char *file, const sh_dt_counts *counts)
{
    sh_mb_bundle *b = (sh_mb_bundle *)context;
    size_t i;
    (void)counts;
    for (i = 0; file && i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        if (f->cls != SH_MB_CLASS_REPLACE || f->edited || _stricmp(f->request, file)) continue;
        f->edited = 1;
        if (b->classes.replaces) b->classes.replaces--;
        b->classes.edits++;
    }
}

static void mb_mark_edited(sh_mb_bundle *b)
{
    if (b->edits) (void)sh_dt_edits_files(b->edits, strlen(b->edits), mb_mark_edited_cb, b);
}

/* The names of the bundle's own namespace that a file needs and nothing resolves (the build's own resolution). */
typedef struct mb_names { char **v; size_t n; } mb_names;

static void mb_names_add(mb_names *s, const char *name)
{
    size_t i;
    char **g;
    for (i = 0; i < s->n; i++) if (!_stricmp(s->v[i], name)) return;
    if (!(g = (char **)realloc(s->v, (s->n + 1) * sizeof *g))) return;
    s->v = g;
    if ((s->v[s->n] = sh_text(name)) != NULL) s->n++;
}

static void mb_names_free(mb_names *s)
{
    size_t i;
    for (i = 0; i < s->n; i++) free(s->v[i]);
    free(s->v);
    memset(s, 0, sizeof *s);
}

/* An edit's entry is kept unless it names a name of the bundle's own namespace that nothing resolves: a
 * unit, or a composition of units, carries the mod's edited copy of a DOOM decl whole, and its entries for
 * the mod's other objects would name what is not served. */
static int mb_edit_entry_keep(void *context, const char *entry)
{
    const mb_names *absent = (const mb_names *)context;
    const char *p;
    size_t i;
    if (!absent || !absent->n) return 1;
    for (p = entry; (p = strchr(p, '"')) != NULL; ) {
        const char *name = p + 1, *end = strchr(name, '"');
        if (!end) break;
        for (i = 0; i < absent->n; i++)
            if (strlen(absent->v[i]) == (size_t)(end - name) && !_strnicmp(absent->v[i], name, (size_t)(end - name))) return 0;
        p = end + 1;
    }
    return 1;
}

static void mb_derive_edits(sh_mb_bundle *b, const wchar_t *root, const mb_names *absent_own)
{
    mb_buf o = {0};
    size_t i;
    free(b->edits);
    b->edits = NULL;
    b->edit_files = 0;
    for (i = 0; i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        unsigned char *copy = NULL, *stock = NULL;
        size_t clen = 0, slen = 0;
        unsigned long long size = 0;
        char sha[SH_MB_HASH_HEX + 1], cause[SH_DT_CAUSE_CAP];
        wchar_t *full;
        sh_dt_counts counts;
        char *json;
        free(f->edit);
        f->edit = NULL;
        if (f->shadowed && !f->stock && !f->is_decl && !f->is_module && mb_decl_text(f)) {
            /* modserve generates edited game files under generated/decls/
             * only (ms_registry_files): an edit here would build and never
             * apply. */
            mb_error(b, "%s edits the game's render-program permutation %s, which the product cannot generate per map "
                     "(it generates edited decls under generated/decls/ only, and a permutation is opened with its "
                     "program's cooked .bin and SPIR-V); delete your copy and the mod borrows the game's, or ship your "
                     "program whole under mods/%s/ (decl, .bin, SPIR-V and permutations) and point your material at it",
                     f->path, f->request, b->id);
            continue;
        }
        if (!f->shadowed || !f->is_decl || f->stock || f->is_module || sh_mb_editor_time(f->request)) continue;
        full = sh_mb_payload_wpath(root, f->path);
        copy = full ? mb_read_wfile(full, MB_ANY_SIZE, &clen) : NULL;
        free(full);
        copy = mb_engine_text(b, copy, &clen);
        if (!copy) { mb_error(b, "cannot read %s", f->path); continue; }
        if (sh_mb_stock_identify(f->request, sha, &size) != SH_MB_STOCK_OK ||
            sh_mb_stock_read(f->request, sha, &stock, &slen, f->path, NULL) != SH_MB_STOCK_OK) {
            mb_error(b, "%s: the game's %s cannot be read, so the edits this copy makes cannot be derived", f->path,
                     f->request);
            free(copy);
            continue;
        }
        json = sh_dt_diff(f->request, (const char *)stock, slen, (const char *)copy, clen, &counts, cause, sizeof cause);
        HeapFree(GetProcessHeap(), 0, stock);
        free(copy);

        if (!json) {
            if (!strncmp(cause, "the game's text", 15))
                mb_error(b, "%s: %s, so the edits this copy makes cannot be derived", f->path, cause);
            else
                mb_error(b, "%s does not parse as a decl (%s); the product derives the edits from the whole edited copy "
                         "of %s, so the copy must be a whole decl", f->path, cause, f->request);
            continue;
        }
        {
            int dropped = 0;
            char *kept = absent_own && absent_own->n
                             ? sh_dt_edits_keep(json, strlen(json), mb_edit_entry_keep, (void *)absent_own, &counts, &dropped)
                             : NULL;
            if (kept && dropped) {
                free(json);
                json = kept;
                mb_note(b, "edits %s: %d entr%s name%s objects of this mod it does not carry and %s left out", f->request,
                        dropped, dropped == 1 ? "y" : "ies", dropped == 1 ? "s" : "", dropped == 1 ? "is" : "are");
            } else free(kept);
        }
        f->edit = json;
        mb_put(&o, b->edit_files ? "," : "[", 1);
        mb_puts(&o, json);
        b->edit_files++;
    }
    if (b->edit_files) {
        mb_put(&o, "]", 1);
        if (o.oom) { free(o.p); mb_error(b, "out of memory"); }
        else b->edits = o.p;
    }
    mb_mark_edited(b);
}

/* The build's report lines about the files (sh_mb_bundle.notes). */
static void mb_report(sh_mb_bundle *b)
{
    size_t i;
    unsigned declared = 0;
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        if (f->cls == SH_MB_CLASS_REPLACE && f->edit) {
            /* an edited copy: its diff is applied per map, the copy never served */
            sh_dt_counts c;
            int ops;
            size_t el = strlen(f->edit);
            char *arr = (char *)malloc(el + 3);
            memset(&c, 0, sizeof c);
            if (arr) {
                arr[0] = '[';
                memcpy(arr + 1, f->edit, el);
                arr[el + 1] = ']';
                arr[el + 2] = 0;
                (void)sh_dt_edits_files(arr, el + 2, mb_counts_cb, &c);
                free(arr);
            }
            ops = sh_dt_counts_total(&c);
            mb_note(b, "edits %s: %d operation%s (%d set, %d removed, %d list entr%s added, %d keyed, %d bag entr%s added, "
                    "%d entr%s removed); generated per map from the game's text, the copy is never served", f->request, ops,
                    ops == 1 ? "" : "s", c.set, c.remove, c.list, c.list == 1 ? "y" : "ies", c.keyed, c.bag,
                    c.bag == 1 ? "y" : "ies", c.drop, c.drop == 1 ? "y" : "ies");
            declared++;
        } else if (f->cls == SH_MB_CLASS_REPLACE) mb_note(b, "replaces %s", f->request);
    }
    if (b->classes.surfaces) mb_note(b, "surfaces %u game file%s", b->classes.surfaces, b->classes.surfaces == 1 ? "" : "s");
    if (b->edit_files)
        mb_note(b, "edits %u game file%s: maps that declare this mod get the game's text with these edits", b->edit_files,
                b->edit_files == 1 ? "" : "s");
    (void)declared;
}

/* -------------------------------------------- campaign-only closure ---- */
/* SnapMap's session loads snap_gameresources, never the campaign's gameresources, so a served decl naming
 * content only the campaign archive holds leaves a hole the engine logs. Every such name becomes a pointer
 * at the game's own path (served from the player's disk, never carried), and a decl brought along is scanned
 * for its own needs in turn. A movie brings its atlas (generated/swf/<stem>.bimage); an image no archive
 * holds standalone may be an atlas of that name; a virtual-textured material's image needs nothing when it
 * has an installed row. The set derives from this build's needs alone; the first name past the file-count or
 * manifest-size bound fails the build. */

static void mb_emit_file(mb_buf *o, const sh_mb_file *f);
static char *mb_emit(const sh_mb_bundle *b, int with_bundle, size_t *out_len);

typedef struct mb_closure {
    sh_mb_bundle *b;
    const sh_mb_resolver *r;
    const sh_mb_stock_ops *ops;
    const wchar_t *root;
    size_t *by_req;        /* file indices sorted by request */
    size_t n, cap;
    size_t manifest;       /* canonical bytes so far (estimated before the hash and number) */
    unsigned borrowed;     /* files this build added */
    unsigned derived;      /* of them, files of the product's derived render programs (modprog.h) */
    const char *first_derived;
    const char *first;     /* the first of them, for the build note */
    int stopped;
    char **vt_rows;        /* material names of the installed virtual-texture rows, sorted */
    size_t vt_n;
    int vt_state;          /* 0 not read, 1 read */
    char **programs;       /* the render programs closed so far (mb_closure_program) */
    size_t nprograms;
} mb_closure;

static size_t mb_closure_find(const mb_closure *c, const char *request, int *found)
{
    size_t lo = 0, hi = c->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int d = strcmp(c->b->files[c->by_req[mid]].request, request);
        if (d == 0) { *found = 1; return mid; }
        if (d < 0) lo = mid + 1; else hi = mid;
    }
    *found = 0;
    return lo;
}

/* The installed virtual-texture tables (virtualtextures/_vmtr.vmtr and _vmtr_dlc<N>.vmtr, loose files at the
 * install root): every quoted string of a table is the material name of one row. Read once per build, and
 * only when a virtual-textured material's image would otherwise be added. */
static void mb_closure_vt_load(mb_closure *c)
{
    unsigned u;
    c->vt_state = 1;
    for (u = 0; u < 16; u++) {
        char src[64], sha[SH_MB_HASH_HEX + 1];
        unsigned long long size = 0;
        unsigned char *text = NULL;
        size_t len = 0, i;
        if (u == 0) strcpy_s(src, sizeof src, "virtualtextures/_vmtr.vmtr");
        else _snprintf_s(src, sizeof src, _TRUNCATE, "virtualtextures/_vmtr_dlc%u.vmtr", u);
        if (c->ops->identify(c->ops->context, src, sha, &size) != SH_MB_STOCK_OK) {
            if (u == 0) continue;
            break;
        }
        if (c->ops->read(c->ops->context, src, sha, &text, &len) != SH_MB_STOCK_OK) continue;
        for (i = 0; i < len; i++) {
            size_t s, n;
            char **grown, *name;
            if (text[i] != '"') continue;
            s = ++i;
            while (i < len && text[i] != '"' && text[i] != '\n') i++;
            n = i - s;
            if (!n || i >= len || text[i] != '"') continue;
            grown = (char **)realloc(c->vt_rows, sizeof(char *) * (c->vt_n + 1));
            if (grown) c->vt_rows = grown;
            name = grown ? (char *)malloc(n + 1) : NULL;
            if (!name) break;
            memcpy(name, text + s, n);
            name[n] = 0;
            mb_lower(name);
            c->vt_rows[c->vt_n++] = name;
        }
        HeapFree(GetProcessHeap(), 0, text);
    }
    if (c->vt_n > 1) qsort(c->vt_rows, c->vt_n, sizeof(char *), mb_str_cmp);
}

/* 1 when material `f` sets usevirtualmapping, names `image` in a
 * virtual-texture source field and has an installed virtual-texture row: the
 * engine samples the baked pages, not a standalone image. */
static int mb_closure_vt_served(mb_closure *c, const sh_mb_file *f, const char *image)
{
    static const char *const fields[] = { "diffusemap", "bumpmap", "powermap", "specularmap", "bloommask", "sssmap",
                                          "colormaskmap", NULL };
    unsigned char *text = NULL;
    size_t len = 0, pos = 0, in = strlen(image);
    int heap = 0, virt = 0, named = 0, after = 0, hit = 0;
    mb_tok t;
    if (!f->ptype || (strcmp(f->ptype, "material") && strcmp(f->ptype, "material2")) || !f->pname) return 0;
    if (f->stock) {
        if (!f->stock_source || sh_mb_stock_read(f->stock_source, f->blob, &text, &len, f->path, NULL) != SH_MB_STOCK_OK)
            return 0;
        heap = 1;
    } else {
        char *rel = mb_strdup(f->path), *p;
        wchar_t *wrel = NULL, *full = NULL;
        int wn;
        if (!rel || !c->root) { free(rel); return 0; }
        for (p = rel; *p; p++) if (*p == '/') *p = '\\';
        wn = MultiByteToWideChar(CP_UTF8, 0, rel, -1, NULL, 0);
        if (wn > 0 && (wrel = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wn)) != NULL)
            MultiByteToWideChar(CP_UTF8, 0, rel, -1, wrel, wn);
        free(rel);
        if (wrel) full = mb_wjoin(c->root, wrel);
        free(wrel);
        if (full) text = mb_read_wfile(full, MB_ANY_SIZE, &len);
        free(full);
        text = mb_engine_text(c->b, text, &len);
        if (!text) return 0;
    }
    /* `key [=] value` at any depth: a source field naming the image, and
     * usevirtualmapping with a non-zero value. */
    for (;;) {
        t = mb_next_tok(text, len, &pos);
        if (t.kind == TK_END) break;
        if (t.kind == TK_EQ) continue;
        if (after == 1) {
            if ((t.kind == TK_WORD || t.kind == TK_STR) && t.n) {
                char num[32];
                _snprintf_s(num, sizeof num, _TRUNCATE, "%.*s", (int)t.n, t.p);
                virt = atof(num) != 0.0;
            }
            after = 0;
            continue;
        }
        if (after == 2) {
            if ((t.kind == TK_WORD || t.kind == TK_STR) && t.n == in && mb_ieq_n(t.p, t.n, image)) named = 1;
            after = 0;
            continue;
        }
        if (t.kind == TK_WORD && mb_ieq_n(t.p, t.n, "usevirtualmapping")) { after = 1; continue; }
        if (t.kind == TK_WORD) {
            int k;
            for (k = 0; fields[k]; k++)
                if (mb_ieq_n(t.p, t.n, fields[k])) { after = 2; break; }
        }
    }
    if (heap) HeapFree(GetProcessHeap(), 0, text); else free(text);
    if (!virt || !named) return 0;
    if (!c->vt_state) mb_closure_vt_load(c);
    if (c->vt_n) {
        char *name = mb_strdup(f->pname);
        if (!name) return 0;
        mb_lower(name);
        hit = bsearch(&name, c->vt_rows, c->vt_n, sizeof(char *), mb_str_cmp) != NULL;
        free(name);
    }
    return hit;
}

/* ----------------------------------------------------- whole models ---- */
/* A model is one unit: the engine loads an md6Def's mesh, then the skeleton whose name the cooked mesh
 * carries (a little-endian u32 length at 0x0C and the name, "MM" at 2), then that skeleton's default clip
 * <skeleton>/_default.md6anim. The builder reads the skeleton's name from the mesh bytes (the bundle's own
 * copy, else the installed one SnapMap loads first) and records the skeleton and the default clip as needs
 * of the md6Def. A kept md6Def keeps all three for the session (sh_modserve_holds_raise), and only a name
 * only the campaign archives hold becomes a pointer; a name nothing holds is not recorded. */

#define MB_MESH_PREFIX 4096u

/* The first bytes of a carried file of the bundle (malloc'd). */
static unsigned char *mb_read_prefix(const wchar_t *root, const char *path, size_t max, size_t *len)
{
    char *rel = mb_strdup(path), *p;
    wchar_t *wrel = NULL, *full = NULL;
    unsigned char *buf = NULL;
    HANDLE h;
    DWORD got = 0;
    int wn;
    *len = 0;
    if (!rel || !root) { free(rel); return NULL; }
    for (p = rel; *p; p++) if (*p == '/') *p = '\\';
    wn = MultiByteToWideChar(CP_UTF8, 0, rel, -1, NULL, 0);
    if (wn > 0 && (wrel = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wn)) != NULL)
        MultiByteToWideChar(CP_UTF8, 0, rel, -1, wrel, wn);
    free(rel);
    if (wrel) full = mb_wjoin(root, wrel);
    free(wrel);
    if (!full) return NULL;
    h = CreateFileW(full, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(full);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    buf = (unsigned char *)malloc(max);
    if (buf && (!ReadFile(h, buf, (DWORD)max, &got, NULL) || !got)) { free(buf); buf = NULL; }
    CloseHandle(h);
    if (buf) *len = got;
    return buf;
}

/* The skeleton name a cooked mesh carries, or 0. */
static char *mb_mesh_skeleton(const unsigned char *d, size_t len)
{
    uint32_t n, i;
    char *out;
    if (len < 16 || d[2] != 'M' || d[3] != 'M') return NULL;
    n = (uint32_t)d[12] | ((uint32_t)d[13] << 8) | ((uint32_t)d[14] << 16) | ((uint32_t)d[15] << 24);
    if (n < 8 || n > len - 16) return NULL;
    for (i = 0; i < n; i++)
        if (d[16 + i] < 0x21 || d[16 + i] > 0x7e) return NULL;
    if (!(out = sh_textn((const char *)d + 16, n))) return NULL;
    mb_lower(out);
    if (mb_ends(out, ".md6skl")) return out;
    free(out);
    return NULL;
}

static const sh_mb_file *mb_file_at(const sh_mb_bundle *b, const char *request)
{
    size_t i;
    for (i = 0; i < b->file_count; i++)
        if (b->files[i].request && strcmp(b->files[i].request, request) == 0) return &b->files[i];
    return NULL;
}

/* A SnapMap-resident reference needs no manifest entry. Keep an authored or campaign-only provider. */
static void mb_optional_provider(mb_need_ctx *c, const char *type, const char *value, size_t len, const char *name, int concrete)
{
    const sh_mb_stock_ops *ops = mb_stock();
    char *req[SH_MB_NEED_REQUESTS], where[32];
    int count, i, needed;
    needed = concrete && mb_sdk_or_mod(value, len);
    count = sh_mb_need_requests(type, name, req, SH_MB_NEED_REQUESTS);
    for (i = 0; i < count && !needed; i++) {
        const sh_mb_file *own = c->bundle ? mb_file_at(c->bundle, req[i]) : NULL;
        if (own && own != c->file) needed = 1;
        else if (ops && ops->container && ops->container(ops->context, req[i], NULL, where, sizeof where) == SH_MB_STOCK_OK)
            needed = !strcmp(where, "gameresources") || !strcmp(where, SH_MODPROG_CONTAINER);
    }
    if (needed) mb_need_cb(c, type, name, len);
    sh_mb_requests_free(req, count);
}

static void mb_optional_need(void *context, const char *type, const char *value, size_t len)
{
    mb_need_ctx *c = (mb_need_ctx *)context;
    char *name = sh_textn(value, len);
    size_t i;
    if (!name) { c->oom = 1; return; }
    if (!strcmp(type, "propUseComponent") || !strcmp(type, "propThinkComponent")) {
        static const char *const use[] = {"propHealth", "propItem", "propUniversalAmmo", "propUseFreezeTag", "propUseSoulDrop"};
        static const char *const think[] = {"propMoveable", "propThinkFreezeTag", "propThinkSoulDrop"};
        int is_use = !strcmp(type, "propUseComponent");
        const char *const *types = is_use ? use : think;
        size_t count = is_use ? sizeof use / sizeof *use : sizeof think / sizeof *think;
        for (i = 0; i < count; i++) mb_optional_provider(c, types[i], value, len, name, 0);
    } else if (!strcmp(type, "inventory")) {
        static const char *const inventory[] = { "weapon", "ammo", "inventory", "item" };
        for (i = 0; i < sizeof inventory / sizeof *inventory; i++) mb_optional_provider(c, inventory[i], value, len, name, 0);
    } else {
        /* A breakable can still simulate without its optional effect. Follow the supplied provider when it exists. */
        int required = !c->file || !c->file->ptype || strcmp(c->file->ptype, "breakable");
        mb_optional_provider(c, type, value, len, name, required);
    }
    free(name);
}

static int mb_model_string(const unsigned char *data, size_t len, size_t *at, size_t *size)
{
    if (*at > len || len - *at < 4) return 0;
    *size = mb_le32(data + *at);
    *at += 4;
    if (*size > len - *at) return 0;
    *at += *size;
    return 1;
}

/* Both static model versions put a material table after their surface and index records. */
static size_t mb_static_material_table(const unsigned char *data, size_t len)
{
    size_t at = 12, size;
    uint32_t i, j, magic, surfaces;
    if (len < 16) return 0;
    magic = mb_be32(data);
    surfaces = mb_be32(data + 8);
    if ((magic != 0x1a4c4d42 && magic != 0x1b4c4d42) || surfaces > len / 32) return 0;
    for (i = 0; i < surfaces; i++) {
        uint32_t patches, verts, indices;
        if (!mb_model_string(data, len, &at, &size)) return 0;
        if (magic == 0x1b4c4d42) at += 4;
        if (at > len || len - at < 12) return 0;
        patches = mb_be32(data + at + 8); at += 12;
        for (j = 0; j < patches; j++) if (!mb_model_string(data, len, &at, &size)) return 0;
        if (len - at < 52 || mb_be32(data + at + 8) != 0x1801f) return 0;
        verts = mb_be32(data + at); indices = mb_be32(data + at + 4); at += 52;
        if (verts > (len - at) / 48) return 0;
        at += (size_t)verts * 48;
        if (indices > (len - at) / 2) return 0;
        at += (size_t)indices * 2;
        if (len - at < 32 || mb_be32(data + at + 28) != magic) return 0;
        at += 32;
    }
    return at;
}

static int mb_model_skip(size_t limit, size_t *at, uint32_t count, size_t width)
{
    if (*at > limit || (width && count > (limit - *at) / width)) return 0;
    *at += (size_t)count * width;
    return 1;
}

/* The skinned model has the same material table after its joints, shapes and mesh geometry. */
static size_t mb_md6_material_table(const unsigned char *d, size_t len)
{
    size_t at = 12, size;
    uint32_t count, i, vertices, triangles, blends;
    int morph;
    if (len < 16 || mb_be32(d) != 0x2b024d4d ||
        !mb_model_string(d, len, &at, &size) || !mb_model_skip(len, &at, 25, 1) ||
        !mb_model_string(d, len, &at, &size) || len - at < 2) return 0;
    count = ((uint32_t)d[at] << 8) | d[at+1]; at += 2;
    if (!mb_model_skip(len, &at, count, 1) || !mb_model_skip(len, &at, 24, 1) || len - at < 4) return 0;
    count = mb_be32(d+at); at += 4;
    for (i = 0; i < count; i++) if (!mb_model_string(d, len, &at, &size)) return 0;
    if (!mb_model_skip(len, &at, 36, 1) || len - at < 4) return 0;
    count = mb_be32(d+at); at += 4;
    for (i = 0; i < count; i++) {
        if (!mb_model_string(d, len, &at, &size) || !mb_model_string(d, len, &at, &size) || len-at < 37) return 0;
        vertices = mb_be32(d+at+5); triangles = mb_be32(d+at+9); at += 37;
        if (!mb_model_skip(len,&at,vertices,48) || !mb_model_skip(len,&at,triangles,6) || len-at < 13) return 0;
        morph = d[at+12]; at += 13;
        if (morph) {
            int wide;
            if (at == len) return 0;
            wide = d[at++];
            if (!mb_model_skip(len,&at,vertices,wide ? 8 : 4)) return 0;
        }
        if (len-at < 4) return 0;
        blends = mb_be32(d+at); at += 4;
        if (blends && !morph && !mb_model_skip(len,&at,blends,(size_t)vertices*8)) return 0;
    }
    return at;
}

static void mb_model_materials(const unsigned char *data, size_t len, int skinned, mb_need_ctx *c)
{
    size_t size, table, at;
    uint32_t i, surfaces;
    if (skinned) {
        if (len < 8 || mb_be32(data+len-4) != 0x2b024d4d) return;
        len -= 4;
        at = mb_md6_material_table(data, len);
    } else at = mb_static_material_table(data, len);
    if (!at || len-at < 4) return;

    surfaces = mb_be32(data + at); at += 4; table = at;
    for (i = 0; i < surfaces; i++) {
        if (!mb_model_string(data, len, &at, &size) || !size || len - at < 12 ||
            memchr(data + at - size, 0, size)) return;
        at += 12;
    }
    if (at != len) return;
    at = table;
    for (i = 0; i < surfaces && !c->oom; i++) {
        mb_model_string(data, len, &at, &size);
        mb_optional_need(c, "material", (const char *)data + at - size, size);
        at += 12;
    }
}

static int mb_cooked_material_needs(sh_mb_bundle *b, size_t i, const wchar_t *root)
{
    sh_mb_file *f = &b->files[i];
    mb_need_ctx c = { f, 0, b };
    unsigned char *bytes = NULL;
    size_t len = 0, k;
    mb_cache *cache = (mb_cache *)b->file_cache;
    mb_fact *fact = cache && i < cache->nof && !f->stock ? cache->of[i] : NULL;
    int skinned = f->ptype && !strcmp(f->ptype, "baseModel") && mb_ends(f->request, ".bmd6model");
    if (!skinned && (!f->ptype || strcmp(f->ptype, "model") || !mb_ends(f->request, ".bmodel"))) return 1;
    if (fact && fact->kind == 'b' && fact->needs_known && cache->hit[i]) {
        /* the materials an unchanged model names, as the build that read it found them */
        for (k = 0; k < fact->need_count; k++)
            if (!mb_add_need(f, fact->needs[k].type, fact->needs[k].name, strlen(fact->needs[k].name))) return 0;
        return 1;
    }
    if (fact && fact->kind == 'b' && !f->need_count) {
        size_t n;
        bytes = f->size < SIZE_MAX ? mb_read_prefix(root, f->path, (size_t)f->size, &len) : NULL;
        if (bytes) mb_model_materials(bytes, len, skinned, &c);
        free(bytes);
        if (f->need_count > 1) qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
        if (bytes && !c.oom) {
            for (n = 0; n < fact->need_count; n++) { free(fact->needs[n].type); free(fact->needs[n].name); }
            free(fact->needs);
            fact->needs = NULL;
            fact->need_count = 0;
            fact->needs_known = mb_fact_needs(fact, f, 0);
            cache->dirty = 1;
        }
        return !c.oom;
    }
    if (f->stock) {
        if (f->stock_source && sh_mb_stock_read(f->stock_source, f->blob, &bytes, &len, f->path, NULL) == SH_MB_STOCK_OK) {
            mb_model_materials(bytes, len, skinned, &c);
            HeapFree(GetProcessHeap(), 0, bytes);
        }
    } else if (f->size < SIZE_MAX && (bytes = mb_read_prefix(root, f->path, (size_t)f->size, &len)) != NULL) {
        mb_model_materials(bytes, len, skinned, &c);
        free(bytes);
    }
    if (f->need_count > 1) qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
    return !c.oom;
}

/* 1 when a need of (type, name) names something: a file of the bundle,
 * another installed bundle's, or an installed archive's. */
static int mb_need_held(const sh_mb_bundle *b, const sh_mb_resolver *r, const char *type, const char *name)
{
    const sh_mb_stock_ops *ops = mb_stock();
    char *cand[SH_MB_NEED_REQUESTS], where[32];
    int n = sh_mb_need_requests(type, name, cand, SH_MB_NEED_REQUESTS), i, held = 0;
    for (i = 0; i < n && !held; i++)
        held = mb_file_at(b, cand[i]) || (r && r->installed && r->installed(r->installed_context, cand[i]) == 1) ||
               (ops && ops->container && ops->container(ops->context, cand[i], NULL, where, sizeof where) == SH_MB_STOCK_OK);
    sh_mb_requests_free(cand, n);
    return held;
}

static int mb_has_need(const sh_mb_file *f, const char *type, const char *name)
{
    size_t i;
    for (i = 0; i < f->need_count; i++)
        if (strcmp(f->needs[i].type, type) == 0 && _stricmp(f->needs[i].name, name) == 0) return 1;
    return 0;
}

/* Record the skeleton and the default clip of each mesh md6Def `file`
 * names. Returns 0 only when memory ran out. */
static int mb_model_needs(sh_mb_bundle *b, size_t file, const sh_mb_resolver *r, const wchar_t *root)
{
    const sh_mb_stock_ops *ops = mb_stock();
    size_t k, count;
    int added = 0;
    if (!b->files[file].ptype || strcmp(b->files[file].ptype, "md6Def") != 0) return 1;
    count = b->files[file].need_count;
    for (k = 0; k < count; k++) {
        char *mesh = NULL, *skl, *clip;
        const sh_mb_need *need = &b->files[file].needs[k];
        const sh_mb_file *own;
        const char *known = NULL;
        unsigned char *bytes = NULL;
        size_t len = 0;
        int heap = 0, ok = 1;
        if (strcmp(need->type, "baseModel") != 0 || sh_mb_need_requests("baseModel", need->name, &mesh, 1) != 1) continue;
        own = mb_file_at(b, mesh);
        if (own && own->stock) {
            if (own->stock_source &&
                sh_mb_stock_read(own->stock_source, own->blob, &bytes, &len, own->path, NULL) == SH_MB_STOCK_OK)
                heap = 1;
        } else if (own) {
            /* an unchanged mesh's skeleton is what the build that read it found */
            mb_cache *cache = (mb_cache *)b->file_cache;
            size_t at = (size_t)(own - b->files);
            mb_fact *fact = cache && at < cache->nof ? cache->of[at] : NULL;
            if (fact && fact->skeleton) {
                known = fact->skeleton;
            } else {
                bytes = mb_read_prefix(root, own->path, MB_MESH_PREFIX, &len);
                if (bytes && fact && fact->kind == 'b') {
                    char *found = mb_mesh_skeleton(bytes, len);
                    fact->skeleton = mb_strdup(found ? found : "");
                    free(found);
                    cache->dirty = 1;
                }
            }
        } else if (ops && ops->identify && ops->read) {
            char sha[SH_MB_HASH_HEX + 1];
            unsigned long long size = 0;
            if (ops->identify(ops->context, mesh, sha, &size) == SH_MB_STOCK_OK &&
                ops->read(ops->context, mesh, sha, &bytes, &len) == SH_MB_STOCK_OK)
                heap = 1;
        }
        free(mesh);
        if (known) {
            skl = known[0] ? mb_strdup(known) : NULL;
        } else {
            if (!bytes) continue;
            skl = mb_mesh_skeleton(bytes, len);
            if (heap) HeapFree(GetProcessHeap(), 0, bytes); else free(bytes);
        }
        if (!skl) continue;
        if (!(clip = sh_textf("%s/_default.md6anim", skl))) { free(skl); return 0; }
        if (!mb_has_need(&b->files[file], "skeleton", skl) && mb_need_held(b, r, "skeleton", skl)) {
            if (!mb_add_need(&b->files[file], "skeleton", skl, strlen(skl))) ok = 0;
            added = 1;
        }
        if (ok && !mb_has_need(&b->files[file], "anim", clip) && mb_need_held(b, r, "anim", clip)) {
            if (!mb_add_need(&b->files[file], "anim", clip, strlen(clip))) ok = 0;
            added = 1;
        }
        free(skl);
        free(clip);
        if (!ok) return 0;
    }
    if (added) qsort(b->files[file].needs, b->files[file].need_count, sizeof(sh_mb_need), mb_need_cmp);
    return 1;
}

/* Add `request` (installed only in gameresources) as a surface pointer at
 * sorted position `at`; returns 0 when the walk must stop. */
static int mb_closure_add(mb_closure *c, size_t at, const char *request, const sh_mb_need *need, const char *by)
{
    sh_mb_bundle *b = c->b;
    sh_mb_file *f;
    char sha[SH_MB_HASH_HEX + 1], type[SH_MB_TYPE_CAP], *name = NULL;
    unsigned long long size = 0;
    size_t idx;
    mb_buf one = {0};
    if (c->ops->identify(c->ops->context, request, sha, &size) != SH_MB_STOCK_OK || strlen(sha) != SH_MB_HASH_HEX ||
        !sh_mb_logical_name(request, type, &name))
        return 1;   /* left to the need check, which reports it */
    if (c->n == c->cap) {
        size_t grown_cap = c->cap * 2 + 64, *grown = (size_t *)realloc(c->by_req, sizeof(size_t) * grown_cap);
        if (!grown) { free(name); mb_error(b, "out of memory"); return 0; }
        c->by_req = grown;
        c->cap = grown_cap;
    }
    f = mb_add_file(b);
    if (!f) { free(name); mb_error(b, "out of memory"); return 0; }
    idx = b->file_count - 1;
    f->path = sh_ma_path(b->id, request);   /* native/<request>: DOOM's own file at its own path */
    f->request = mb_strdup(request);
    f->stock_source = mb_strdup(request);
    f->ptype = mb_strdup(type);
    f->pname = name;
    if (!f->path || !f->request || !f->stock_source || !f->ptype || !f->pname) { mb_error(b, "out of memory"); return 0; }
    memcpy(f->blob, sha, sizeof sha);
    f->size = size;
    f->stock = 1;
    f->absent = 1;
    f->closure = 1;
    f->is_decl = mb_starts(request, "generated/decls/");
    if (f->is_decl) {
        unsigned char *text = NULL;
        size_t len = 0;
        if (sh_mb_stock_read(request, sha, &text, &len, f->path, NULL) == SH_MB_STOCK_OK) {
            if (sh_decl_text_well_formed(text, len)) {
                mb_need_ctx nc = { f, 0, b };
                mb_scan_refs(f->ptype, text, len, mb_optional_need, mb_need_cb, &nc);
                if (nc.oom) { HeapFree(GetProcessHeap(), 0, text); mb_error(b, "out of memory"); return 0; }
                qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
            }
            HeapFree(GetProcessHeap(), 0, text);
        }
        if (!mb_model_needs(b, idx, c->r, c->root)) { mb_error(b, "out of memory"); return 0; }
        f = &b->files[idx];
    }
    if (!mb_cooked_material_needs(b, idx, c->root)) { mb_error(b, "out of memory"); return 0; }
    mb_emit_file(&one, f);
    if (one.oom) { free(one.p); mb_error(b, "out of memory"); return 0; }
    c->manifest += one.n + 1;
    free(one.p);
    memmove(c->by_req + at + 1, c->by_req + at, sizeof(size_t) * (c->n - at));
    c->by_req[at] = idx;
    c->n++;
    c->borrowed++;
    if (!c->first) c->first = f->request;
    return 1;
}

/* One need of file `file`, met by any of the `n` (at most 2) candidate requests. Returns 1 when it is
 * settled (in the bundle, loaded by SnapMap on its own, or added), 0 when no archive holds any candidate.
 * Another installed mod pointing at the same campaign file does not settle it: that mod is served only where
 * a map declares it, so this bundle carries its own pointer. */
static int mb_closure_offer(mb_closure *c, size_t file, const sh_mb_need *need, char *const cand[], int n)
{
    sh_mb_bundle *b = c->b;
    char *by;
    size_t at[2] = { 0, 0 };
    int i, found, campaign = -1, derived = 0;
    for (i = 0; i < n; i++) {
        size_t pos = mb_closure_find(c, cand[i], &found);
        if (found) return 1;
        at[i] = pos;
    }
    for (i = 0; i < n; i++) {
        char where[32];
        if (c->ops->container(c->ops->context, cand[i], NULL, where, sizeof where) != SH_MB_STOCK_OK) continue;
        /* SnapMap loads it on its own, unless the campaign archive or the product's derived programs hold it */
        if (strcmp(where, "gameresources") != 0 && strcmp(where, SH_MODPROG_CONTAINER) != 0) return 1;
        if (campaign < 0) { campaign = i; derived = !strcmp(where, SH_MODPROG_CONTAINER); }
    }
    if (campaign < 0) return 0;
    if (strcmp(need->type, "image") == 0 && mb_closure_vt_served(c, &b->files[file], need->name)) return 1;
    /* A copy: the files array may move while the closure grows. */
    if (!(by = mb_strdup(b->files[file].path))) { mb_error(b, "out of memory"); c->stopped = 1; return 1; }
    {
        unsigned before = c->borrowed;
        if (!mb_closure_add(c, at[campaign], cand[campaign], need, by)) c->stopped = 1;
        if (derived && c->borrowed > before) {
            c->derived++;
            if (!c->first_derived) c->first_derived = b->files[c->by_req[at[campaign]]].request;
        }
    }
    free(by);
    return 1;
}

/* One member of a program, by its request path. */
static int mb_closure_member(mb_closure *c, size_t file, const char *request)
{
    char *cand[1];
    sh_mb_need need;
    int r;
    if (!(cand[0] = mb_strdup(request))) { mb_error(c->b, "out of memory"); c->stopped = 1; return 0; }
    need.type = "renderProg";
    need.name = cand[0];
    r = mb_closure_offer(c, file, &need, cand, 1);
    free(cand[0]);
    return r;
}

static void mb_closure_missing(mb_closure *c, size_t file, const char *program, const char *member)
{
    mb_error(c->b, "%s uses the campaign render program %s, but no archive holds its %s; a program is served whole or "
             "not at all, since the game stops when it binds a missing one (check the game's files in Steam)",
             c->b->files[file].path, program, member);
    c->stopped = 1;
}

/* A program unit (the program or one permutation): its cooked Vulkan .bin (required), an OpenGL .bin and the
 * SPIR-V stages the archive holds. Which stages a unit needs is checked afterwards from the .bin itself
 * (mb_check_renderprogs). */
static void mb_closure_unit(mb_closure *c, size_t file, const char *program, const char *stem, const char *spirv_name)
{
    static const char *const ext[3] = { ".vspv", ".fspv", ".cspv" };
    char *req;
    int k;
    if (!(req = sh_textf("%s_pc_vulkan.bin", stem))) { mb_error(c->b, "out of memory"); c->stopped = 1; return; }
    if (!mb_closure_member(c, file, req)) {
        if (!c->stopped) mb_closure_missing(c, file, program, req);
        free(req);
        return;
    }
    free(req);
    if (c->stopped) return;
    if ((req = sh_textf("%s_pc.bin", stem)) != NULL) (void)mb_closure_member(c, file, req);
    free(req);
    for (k = 0; k < 3 && !c->stopped; k++)
        if ((req = sh_mb_spirv_request(spirv_name, ext[k])) != NULL) { (void)mb_closure_member(c, file, req); free(req); }
}

typedef struct mb_perm_list {
    const char *program;
    char **req;
    size_t n, cap;
    int oom;
} mb_perm_list;

static void mb_perm_cb(void *context, const char *path)
{
    mb_perm_list *l = (mb_perm_list *)context;
    char *program = NULL;
    size_t i;
    int same;
    if (l->oom) return;
    same = sh_mb_rp_permutation(path, &program, NULL) && strcmp(program, l->program) == 0;
    free(program);
    if (!same) return;
    for (i = 0; i < l->n; i++) if (!strcmp(l->req[i], path)) return;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 8;
        void *g = realloc(l->req, cap * sizeof *l->req);
        if (!g) { l->oom = 1; return; }
        l->req = (char **)g;
        l->cap = cap;
    }
    if (!(l->req[l->n] = mb_strdup(path))) { l->oom = 1; return; }
    l->n++;
}

/* The render parms a program's decl text names ($parm), each offered as its decl: a parm SnapMap holds settles
 * itself, one the product declares is added. */
static void mb_closure_parms(mb_closure *c, size_t file, const char *decl)
{
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size = 0;
    unsigned char *text = NULL;
    size_t len = 0, i;
    if (c->ops->identify(c->ops->context, decl, sha, &size) != SH_MB_STOCK_OK ||
        c->ops->read(c->ops->context, decl, sha, &text, &len) != SH_MB_STOCK_OK)
        return;
    for (i = 0; i + 1 < len && !c->stopped; i++) {
        size_t s = i + 1, e = s;
        char *name, *cand[1];
        sh_mb_need need;
        if (text[i] != '$' || !(isalpha(text[s]) || text[s] == '_')) continue;
        while (e < len && (isalnum(text[e]) || text[e] == '_')) e++;
        i = e - 1;
        if (!(name = mb_strndup((const char *)text + s, e - s))) { mb_error(c->b, "out of memory"); c->stopped = 1; break; }
        mb_lower(name);
        cand[0] = sh_textf("generated/decls/renderparm/%s.decl", name);
        need.type = "renderParm";
        need.name = name;
        if (cand[0]) (void)mb_closure_offer(c, file, &need, cand, 1);
        else { mb_error(c->b, "out of memory"); c->stopped = 1; }
        free(cand[0]);
        free(name);
    }
    HeapFree(GetProcessHeap(), 0, text);
}

/* A material's program is one unit with its files: the decl, the cooked .bin and SPIR-V, and every
 * permutation's decl, .bin and SPIR-V, at the paths the archive stores (split SPIR-V names included; the
 * shared includes under decls/renderprogs/ never), for all 923 programs of 13954591. Shipping a program
 * without its permutation files is fatal (0xE06D7363 when the permutation open fails), so a campaign-only
 * program comes whole or the build fails naming the first missing member. SnapMap's own programs add
 * nothing. */
static void mb_closure_program(mb_closure *c, size_t file, const char *name)
{
    char *program, *decl, *stem, where[32];
    mb_perm_list perms;
    size_t i, n = strlen(name);
    int listed;
    if (n == 0 || (n > 5 && mb_ieq_n(name, 5, "mods/"))) return;
    if (!(program = mb_strdup(name))) { mb_error(c->b, "out of memory"); c->stopped = 1; return; }
    mb_lower(program);
    /* A program many materials name is closed once: every member it brings is in the bundle after the first. */
    for (i = 0; i < c->nprograms; i++) if (!strcmp(c->programs[i], program)) { free(program); return; }
    {
        char **g = (char **)realloc(c->programs, (c->nprograms + 1) * sizeof *g);
        if (g) {
            c->programs = g;
            if ((g[c->nprograms] = mb_strdup(program)) != NULL) c->nprograms++;
        }
    }
    decl = sh_textf("generated/decls/renderprog/%s.decl", program);
    if (!decl || c->ops->container(c->ops->context, decl, NULL, where, sizeof where) != SH_MB_STOCK_OK ||
        (strcmp(where, "gameresources") != 0 && strcmp(where, SH_MODPROG_CONTAINER) != 0) || !c->ops->list) {
        free(decl);
        free(program);
        return;
    }
    /* A program the product derives reads render parms the product declares: each one its decl names ($parm)
     * that the game does not hold comes along too. */
    if (!strcmp(where, SH_MODPROG_CONTAINER)) mb_closure_parms(c, file, decl);
    free(decl);
    if (!(stem = sh_textf("generated/renderprogs/%s", program))) {
        mb_error(c->b, "out of memory");
        c->stopped = 1;
        free(program);
        return;
    }
    mb_closure_unit(c, file, program, stem, program);
    free(stem);
    if (c->stopped) { free(program); return; }
    memset(&perms, 0, sizeof perms);
    perms.program = program;
    stem = sh_textf("generated/renderprogs/permutations/%s_", program);
    listed = stem ? c->ops->list(c->ops->context, stem, mb_perm_cb, &perms) : SH_MB_STOCK_OK;
    if (!stem) perms.oom = 1;
    free(stem);
    if (listed != SH_MB_STOCK_OK) {
        mb_error(c->b, "%s uses render program %s, and Snapmap+ could not read the game's files to find its parts; "
                 "start DOOM normally and press Refresh", c->b->files[file].path, program);
        c->stopped = 1;
    } else if (perms.oom) {
        mb_error(c->b, "out of memory");
        c->stopped = 1;
    } else if (!perms.n) {
        char *member = sh_textf("permutation (generated/renderprogs/permutations/%s_<16 hex digits>.decl)", program);
        mb_closure_missing(c, file, program, member ? member : "permutation");
        free(member);
    }
    for (i = 0; i < perms.n && !c->stopped; i++) {
        if (!mb_closure_member(c, file, perms.req[i]) || c->stopped) continue;
        if (!(stem = sh_textn(perms.req[i], strlen(perms.req[i]) - 5))) {
            mb_error(c->b, "out of memory");
            c->stopped = 1;
            break;
        }
        mb_closure_unit(c, file, program, stem, perms.req[i]);
        free(stem);
    }
    for (i = 0; i < perms.n; i++) free(perms.req[i]);
    free(perms.req);
    free(program);
}

static void mb_closure_need(mb_closure *c, size_t file, size_t k)
{
    char *cand[SH_MB_NEED_REQUESTS];
    sh_mb_need need = c->b->files[file].needs[k];
    int n = sh_mb_need_requests(need.type, need.name, cand, SH_MB_NEED_REQUESTS), held;
    if (n <= 0) return;
    held = mb_closure_offer(c, file, &need, cand, n);
    if (c->stopped) { sh_mb_requests_free(cand, n); return; }
    if (_stricmp(need.type, "renderProg") == 0) {
        char *name = mb_strdup(need.name);   /* the files array may move while the closure grows */
        if (name) mb_closure_program(c, file, name);
        else { mb_error(c->b, "out of memory"); c->stopped = 1; }
        free(name);
    } else if (strcmp(need.type, "swf") == 0) {
        /* The movie's atlas is its sibling: generated/swf/<stem>.bimage. */
        size_t m = strlen(cand[0]);
        if (m > 5 && !strcmp(cand[0] + m - 5, ".bswf")) {
            char *atlas[1];
            if ((atlas[0] = sh_textf("%.*s.bimage", (int)(m - 5), cand[0])) != NULL) {
                mb_closure_offer(c, file, &need, atlas, 1);
                free(atlas[0]);
            }
        }
    } else if (!held && strcmp(need.type, "image") == 0) {
        /* No standalone image: a transparency or decal atlas of that name. */
        char *atlas[2];
        atlas[0] = mb_binary_name("generated", "transsortatlas", need.name, "bimage");
        atlas[1] = mb_binary_name("generated", "decalatlas", need.name, "bimage");
        if (atlas[0] && atlas[1]) mb_closure_offer(c, file, &need, atlas, 2);
        free(atlas[0]);
        free(atlas[1]);
    }
    sh_mb_requests_free(cand, n);
}

static void mb_close_campaign(sh_mb_bundle *b, const sh_mb_resolver *r, const wchar_t *root)
{
    mb_closure c;
    size_t i, k, len = 0;
    char *text;
    memset(&c, 0, sizeof c);
    c.b = b;
    c.r = r;
    c.root = root;
    c.ops = mb_stock();
    if (!c.ops || !c.ops->container || !c.ops->identify || !c.ops->read) return;
    c.cap = b->file_count + 64;
    c.by_req = (size_t *)malloc(sizeof(size_t) * c.cap);
    if (!c.by_req) { mb_error(b, "out of memory"); return; }
    for (i = 0; i < b->file_count; i++) c.by_req[c.n++] = i;
    qsort_s(c.by_req, c.n, sizeof *c.by_req, mb_by_request_cmp, b);
    text = mb_emit(b, 1, &len);
    c.manifest = len + SH_MB_HASH_HEX + 20;
    free(text);
    /* The bundle grows while it is walked: every file added is walked too. */
    for (i = 0; i < b->file_count && !c.stopped; i++)
        for (k = 0; k < b->files[i].need_count && !c.stopped; k++) mb_closure_need(&c, i, k);
    free(c.by_req);
    for (i = 0; i < c.vt_n; i++) free(c.vt_rows[i]);
    free(c.vt_rows);
    for (i = 0; i < c.nprograms; i++) free(c.programs[i]);
    free(c.programs);
    if (c.borrowed > c.derived)
        mb_note(b, "%u game file%s borrowed for completeness: campaign content a served decl needs, which SnapMap does "
                "not load on its own (first %s)", c.borrowed - c.derived, c.borrowed - c.derived == 1 ? "" : "s", c.first);
    if (c.derived)
        mb_note(b, "%u file%s of Snapmap+'s own render programs, which a material names, made from the game's own "
                "programs on this computer (first %s)", c.derived, c.derived == 1 ? "" : "s", c.first_derived);
    qsort(b->files, b->file_count, sizeof(sh_mb_file), mb_file_cmp);
}

/* ------------------------------------------------- scripts at build ---- */

/* The event words of on.<event>(name, ...) that bind an entityDef, in the
 * order the builder block lists them. */
static const char *const mb_script_events[] = { "spawn", "think", "remove", "damage", "death", "animation", "pain",
                                                 "projectile", "frame_event", NULL };

typedef struct mb_script_use {
    int what;              /* SH_MB_SCRIPT_BIND .. SH_MB_SCRIPT_USES */
    unsigned events;       /* BIND: the bit of its event in mb_script_events */
    char *name;            /* as written; NULL for a uses() whose prefix is computed */
    char *file;            /* the script's name as an author sees it (sh_mb_script_file_name) */
    char *call;            /* ASSET: the call that takes the name (modbundle.h) */
    int native;            /* ASSET: the name is DOOM's own, written native("<name>") */
    int line;
} mb_script_use;

typedef struct mb_scripts {
    mb_script_use *u;
    size_t n, cap;
    const char *cur;       /* the file being scanned (sh_mb_script_file_name) */
    unsigned files, dynamic;
    unsigned long long bytes;
    char **hooks;          /* the engine-bus hooks the scripts register (on.<hook>), each once */
    size_t nhooks;
    int node;              /* a script registers an input: the mod gets its Script node row */
    int oom;
} mb_scripts;

static void mb_scripts_free(mb_scripts *s)
{
    size_t i;
    for (i = 0; i < s->n; i++) { free(s->u[i].name); free(s->u[i].file); free(s->u[i].call); }
    free(s->u);
    for (i = 0; i < s->nhooks; i++) free(s->hooks[i]);
    free(s->hooks);
    memset(s, 0, sizeof *s);
}

static void mb_script_use_cb(void *context, int what, const char *event, const char *name, size_t len, int line)
{
    mb_scripts *s = (mb_scripts *)context;
    mb_script_use *u;
    unsigned k;
    int kind = what & 0xff;
    if (kind == SH_MB_SCRIPT_MAP) return;
    if (kind == SH_MB_SCRIPT_HOOK) {
        size_t i;
        char **grown;
        for (i = 0; i < s->nhooks; i++) if (!strcmp(s->hooks[i], event)) return;
        if (!(grown = (char **)realloc(s->hooks, (s->nhooks + 1) * sizeof *grown))) { s->oom = 1; return; }
        s->hooks = grown;
        if (!(grown[s->nhooks] = mb_strdup(event))) { s->oom = 1; return; }
        s->nhooks++;
        return;
    }
    /* A name computed while running is the runtime's to check; a computed uses() is said (mb_scripts_finish). */
    if ((what & SH_MB_SCRIPT_DYNAMIC) && kind == SH_MB_SCRIPT_ASSET) return;
    if ((what & SH_MB_SCRIPT_DYNAMIC) && kind != SH_MB_SCRIPT_USES) {
        /* A module chosen while running is the runtime's to check. */
        if (kind != SH_MB_SCRIPT_REQUIRE) s->dynamic++;
        return;
    }
    if (s->n == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 32;
        mb_script_use *grown = (mb_script_use *)realloc(s->u, cap * sizeof *grown);
        if (!grown) { s->oom = 1; return; }
        s->u = grown;
        s->cap = cap;
    }
    u = &s->u[s->n];
    memset(u, 0, sizeof *u);
    u->what = kind;
    u->native = (what & SH_MB_SCRIPT_NATIVE) != 0;
    for (k = 0; kind == SH_MB_SCRIPT_BIND && mb_script_events[k]; k++)
        if (!strcmp(event, mb_script_events[k])) u->events = 1u << k;
    u->name = name ? mb_strndup(name, len) : NULL;
    u->file = mb_strdup(s->cur);
    u->call = kind == SH_MB_SCRIPT_ASSET ? mb_strdup(event) : NULL;
    if ((name && !u->name) || !u->file || (kind == SH_MB_SCRIPT_ASSET && !u->call)) {
        free(u->name);
        free(u->file);
        free(u->call);
        s->oom = 1;
        return;
    }
    u->line = line;
    s->n++;
}

/* One of DOOM's own decls a script names is a need of the script, so the build brings what SnapMap does not load
 * on its own (mb_close_campaign) and a unit that carries the script points to it. Only a name DOOM holds is
 * recorded: a name it lacks is the runtime's to refuse, where the script's own line says so. With no type the
 * call gives none (a native("<name>") kept for later), and every decl type DOOM has that name under is a need. */
static void mb_script_game_need(sh_mb_bundle *b, sh_mb_file *f, const sh_mb_resolver *r, const char *type,
                                const char *name)
{
    size_t n = strlen(name), k;
    if (!r || !r->stock || !n) return;
    if (type) {
        char *cand[SH_MB_NEED_REQUESTS];
        int got = sh_mb_need_requests(type, name, cand, SH_MB_NEED_REQUESTS), i, held = 0;
        for (i = 0; i < got && !held; i++) held = r->stock(r->stock_context, cand[i]) == 1;
        sh_mb_requests_free(cand, got);
        if (held && !mb_add_need(f, type, name, n)) mb_error(b, "out of memory");
        return;
    }
    for (k = 0; k < sizeof MB_DECL_TYPES / sizeof MB_DECL_TYPES[0]; k++) {
        char *request = sh_textf("generated/decls/%s/%s.decl", MB_DECL_TYPES[k].folder, name);
        if (!request) { mb_error(b, "out of memory"); return; }
        mb_lower(request);
        if (r->stock(r->stock_context, request) == 1 && !mb_add_need(f, MB_DECL_TYPES[k].type, name, n))
            mb_error(b, "out of memory");
        free(request);
    }
}

/* What a script's asset calls give the build: DOOM's decls as needs, and the events it posts for the stock-bank
 * question (registries "banks"; an event the mod's own bank holds is the mod's, and asking costs nothing). The
 * mod's own names are the closure's to reach (modunit.c). */
static void mb_script_asset(sh_mb_bundle *b, sh_mb_file *f, const sh_mb_resolver *r, const mb_script_use *u)
{
    const char *call = u->call, *type = NULL;
    int event = 0, any = 0;
    if (!strcmp(call, "sound")) event = u->native;
    else if (!strcmp(call, "audio.post_event")) event = 1;
    else if (!strcmp(call, "spawn") || !strcmp(call, "play_effect") || !strcmp(call, "enemy.bind")) type = "entityDef";
    else if (!strcmp(call, "weapon.register")) type = "weapon";
    else if (!strcmp(call, "hud.image") || !strcmp(call, "hud.image_rot")) type = "material";
    else if (!strncmp(call, "decl ", 5)) { if (!(type = sh_mb_decl_type(call + 5, strlen(call + 5)))) return; }
    else if (!strcmp(call, "native") || !strcmp(call, "decl")) any = 1;
    else return;                                           /* audio.play_wav, audio.play_speech: the mod's own files */
    if (event) {
        mb_need_ctx nc = { f, 0, b };
        mb_need_cb(&nc, MB_SOUND_EVENT, u->name, strlen(u->name));
        if (nc.oom) mb_error(b, "out of memory");
        return;
    }
    /* weapon.register takes a weapon's full name, DOOM's or the mod's, with no native() */
    if (!u->native && strcmp(call, "weapon.register")) return;
    mb_script_game_need(b, f, r, any ? NULL : type, u->name);
}

/* Well-formed UTF-8 (no overlong form, surrogate or code point past U+10FFFF). */
static int mb_utf8_ok(const unsigned char *t, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned char c = t[i];
        size_t k, more;
        unsigned long cp;
        if (c < 0x80) { i++; continue; }
        if (c >= 0xC2 && c <= 0xDF) { more = 1; cp = c & 0x1Fu; }
        else if (c >= 0xE0 && c <= 0xEF) { more = 2; cp = c & 0x0Fu; }
        else if (c >= 0xF0 && c <= 0xF4) { more = 3; cp = c & 0x07u; }
        else return 0;
        if (i + more >= n) return 0;
        for (k = 1; k <= more; k++) {
            if ((t[i + k] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (t[i + k] & 0x3Fu);
        }
        if ((more == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (more == 3 && (cp < 0x10000 || cp > 0x10FFFF)))
            return 0;
        i += more + 1;
    }
    return 1;
}

/* A script message: "scripts\x.lua line N: what. Todo." (without the line
 * when there is none), as the runtime's stop line words a file and line. */
static void mb_script_error(sh_mb_bundle *b, const char *file, int line, const char *what, const char *todo)
{
    char *where = line > 0 ? sh_textf("%s line %d", file, line) : mb_strdup(file);
    char first[8];
    if (!where) { mb_error(b, "out of memory"); return; }
    if (todo && todo[0]) {
        first[0] = (char)toupper((unsigned char)todo[0]);
        first[1] = 0;
        mb_error(b, "%s: %s. %s%s.", where, what, first, todo + 1);
    } else {
        mb_error(b, "%s: %s.", where, what);
    }
    free(where);
}

/* One script's text: the checks of modbundle.h, the compile check, then the
 * static pass (only for a file that compiles). */
static void mb_script_file(sh_mb_bundle *b, size_t fi, const unsigned char *text, size_t len, mb_scripts *s,
                           const sh_mb_resolver *r)
{
    sh_mb_file *f = &b->files[fi];
    size_t before = s->n, k;
    sh_mb_script_check_fn check = g_mb_script_check;
    char *file, *what = NULL, *todo = NULL;
    int line = 0;
    if (!(file = sh_mb_script_file_name(f->request))) { mb_error(b, "out of memory"); return; }
    if (len >= 4 && !memcmp(text, "\x1bLua", 4)) {
        mb_script_error(b, file, 0, "the file is compiled Lua, not script text", "put the .lua source text in the file");
    } else if (memchr(text, 0, len) || !mb_utf8_ok(text, len)) {
        mb_script_error(b, file, 0, "the file is not UTF-8 text", "save it as UTF-8 text");
    } else if (!check) {
        mb_script_error(b, file, 0, "the file cannot be checked by this program", "build the mod in Snapmap+");
    } else if (!check(file, sh_mb_script_request(f->request, NULL, NULL) == SH_MB_SCRIPT_ENTRY, (const char *)text, len,
                      &line, &what, &todo)) {
        mb_script_error(b, file, line, what && what[0] ? what : "does not compile", todo);
    } else {
        s->cur = file;
        sh_mb_script_scan((const char *)text, len, mb_script_use_cb, s);
        s->cur = NULL;
        if (sh_script_node_registers_input((const char *)text, len)) s->node = 1;
        for (k = before; k < s->n; k++)
            if (s->u[k].what == SH_MB_SCRIPT_ASSET) mb_script_asset(b, f, r, &s->u[k]);
        if (f->need_count) qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
    }
    free(what);
    free(todo);
    free(file);
}

/* A use's name with this mod's own "mods/<salt>/" taken off: the
 * mod-relative name (points into name); NULL when it names another mod's
 * namespace. */
static const char *mb_script_own_name(const sh_mb_bundle *b, const char *name)
{
    size_t sl = strlen(b->id);
    if (_strnicmp(name, "mods/", 5) != 0) return name;
    if (_strnicmp(name + 5, b->id, sl) != 0 || name[5 + sl] != '/' || !name[6 + sl]) return NULL;
    return name + 6 + sl;
}

static int mb_script_name_cmp(const void *a, const void *b)
{
    const char *x = *(const char *const *)a, *y = *(const char *const *)b;
    int c = _stricmp(x, y);
    return c ? c : strcmp(x, y);
}

/* Sorted, one of each spelling without case, as a JSON array member. */
static void mb_script_put_names(mb_buf *o, const char *key, char **names, size_t n)
{
    size_t i;
    int first = 1;
    if (!n) return;
    qsort(names, n, sizeof(char *), mb_script_name_cmp);
    mb_puts(o, ",\"");
    mb_puts(o, key);
    mb_puts(o, "\":[");
    for (i = 0; i < n; i++) {
        if (i && !_stricmp(names[i - 1], names[i])) continue;
        if (!first) mb_put(o, ",", 1);
        first = 0;
        mb_put_jcstr(o, names[i]);
    }
    mb_put(o, "]", 1);
}

static int mb_script_entity_owned(const sh_mb_bundle *b, const char *rel)
{
    size_t i, sl = strlen(b->id);
    for (i = 0; i < b->file_count; i++) {
        const char *p = b->files[i].pname;
        if (b->files[i].ptype && p && !_stricmp(b->files[i].ptype, "entityDef") && !_strnicmp(p, "mods/", 5) &&
            !_strnicmp(p + 5, b->id, sl) && p[5 + sl] == '/' && !_stricmp(p + 6 + sl, rel))
            return 1;
    }
    return 0;
}

/* The mod's scripts as one: the per-mod caps, each literal require and name
 * checked against the mod's own files, and the builder block's "scripts". */
static void mb_scripts_finish(sh_mb_bundle *b, const mb_req_index *own, mb_scripts *s)
{
    char **ent = NULL, **in = NULL, **outn = NULL;
    unsigned *ev = NULL;
    size_t nent = 0, nin = 0, nout = 0, i, k;
    mb_buf o = {0};
    char num[64];
    b->script_files = s->files;
    if (!s->files) return;
    if (s->oom) { mb_error(b, "out of memory"); return; }
    ent = (char **)calloc(s->n + 1, sizeof(char *));
    ev = (unsigned *)calloc(s->n + 1, sizeof(unsigned));
    in = (char **)calloc(s->n + 1, sizeof(char *));
    outn = (char **)calloc(s->n + 1, sizeof(char *));
    if (!ent || !ev || !in || !outn) { mb_error(b, "out of memory"); goto done; }
    for (i = 0; i < s->n; i++) {
        const mb_script_use *u = &s->u[i];
        const char *file = u->file, *rel;
        char *what = NULL;
        if (u->what == SH_MB_SCRIPT_ASSET) continue;
        if (u->what == SH_MB_SCRIPT_USES) {
            /* a prefix the closure follows (modunit.c); one the build cannot read does nothing, which is said */
            if (!u->name || !u->name[0])
                mb_warn(b, "%s line %d: uses() does nothing here, because its prefix is not written out: Snapmap+ reads "
                        "it without running the script. Write the prefix in quotes, as uses(\"effects/boss_\")", file,
                        u->line);
            continue;
        }
        if (u->what == SH_MB_SCRIPT_REQUIRE) {
            size_t n = strlen(u->name), c;
            int ok = n > 0;
            char *req;
            for (c = 0; ok && c < n; c++) ok = mb_script_name_char(u->name[c]);
            if (!ok) {
                what = sh_textf("\"require\" was given \"%s\", which is not a file of this mod's scripts\\lib", u->name);
                mb_script_error(b, file, u->line, what ? what : "out of memory", "use the file's name in scripts\\lib "
                                "without folders or \".lua\", as require(\"fsm\") for scripts\\lib\\fsm.lua; a script "
                                "loads only its own mod's files");
                free(what);
                continue;
            }
            if (!(req = sh_textf("mods/%s/scripts/lib/%s.lua", b->id, u->name))) { mb_error(b, "out of memory"); goto done; }
            mb_lower(req);
            /* one of the mod's own files, else one of the libraries Snapmap+ ships (script_sdk.h) */
            if (!mb_req_has(own, req) && !mb_sdk_lib(u->name)) {
                what = sh_textf("\"require\" found no scripts\\lib\\%s.lua in this mod", u->name);
                mb_script_error(b, file, u->line, what ? what : "out of memory", "add the file to scripts\\lib or "
                                "correct the name; a script loads only its own mod's files");
                free(what);
            }
            free(req);
            continue;
        }
        if (!(rel = mb_script_own_name(b, u->name))) {
            what = sh_textf("\"%s\" is another mod's name", u->name);
            mb_script_error(b, file, u->line, what ? what : "out of memory",
                            "name this mod's own content by its path inside the mod, as \"ai/imp\"");
            free(what);
            continue;
        }
        if (u->what == SH_MB_SCRIPT_BIND) {
            for (k = 0; k < nent && _stricmp(ent[k], rel); k++) {}
            if (k == nent) {
                if (!mb_script_entity_owned(b, rel)) {
                    const char *word = "spawn";
                    unsigned e;
                    for (e = 0; mb_script_events[e]; e++) if (u->events == 1u << e) word = mb_script_events[e];
                    mb_warn(b, "%s line %d: this mod has no entityDef \"%s\" for on.%s; check the name", file, u->line,
                            rel, word);
                }
                if (!(ent[nent] = mb_strdup(rel))) { mb_error(b, "out of memory"); goto done; }
                nent++;
            }
            ev[k] |= u->events;
        } else if (u->what == SH_MB_SCRIPT_INPUT) {
            if (!(in[nin++] = mb_strdup(rel))) { mb_error(b, "out of memory"); goto done; }
        } else if (u->what == SH_MB_SCRIPT_OUTPUT) {
            if (!(outn[nout++] = mb_strdup(rel))) { mb_error(b, "out of memory"); goto done; }
        }
    }
    _snprintf_s(num, sizeof num, _TRUNCATE, "{\"files\":%u", s->files);
    mb_puts(&o, num);
    if (nent) {
        /* Sort the names with their events. */
        for (i = 1; i < nent; i++) {
            char *nm = ent[i];
            unsigned e = ev[i];
            k = i;
            while (k > 0 && mb_script_name_cmp(&ent[k - 1], &nm) > 0) { ent[k] = ent[k - 1]; ev[k] = ev[k - 1]; k--; }
            ent[k] = nm;
            ev[k] = e;
        }
        mb_puts(&o, ",\"entities\":[");
        for (i = 0; i < nent; i++) {
            unsigned e;
            int first = 1;
            if (i) mb_put(&o, ",", 1);
            mb_puts(&o, "{\"name\":");
            mb_put_jcstr(&o, ent[i]);
            mb_puts(&o, ",\"events\":[");
            for (e = 0; mb_script_events[e]; e++) {
                if (!(ev[i] & (1u << e))) continue;
                if (!first) mb_put(&o, ",", 1);
                first = 0;
                mb_put_jcstr(&o, mb_script_events[e]);
            }
            mb_puts(&o, "]}");
        }
        mb_put(&o, "]", 1);
    }
    mb_script_put_names(&o, "hooks", s->hooks, s->nhooks);
    mb_script_put_names(&o, "inputs", in, nin);
    mb_script_put_names(&o, "outputs", outn, nout);
    if (s->node) mb_puts(&o, ",\"node\":true");
    if (s->dynamic) {
        _snprintf_s(num, sizeof num, _TRUNCATE, ",\"dynamic\":%u", s->dynamic);
        mb_puts(&o, num);
    }
    mb_put(&o, "}", 1);
    if (o.oom) { free(o.p); mb_error(b, "out of memory"); goto done; }
    {
        /* Canonical (keys in byte order), as a load of the block reads it. */
        mbj *parsed = mbj_parse(o.p, o.n, NULL);
        mb_buf canon = {0};
        free(o.p);
        if (!parsed || !mbj_canon(parsed, &canon, NULL) || canon.oom) {
            mbj_free(parsed);
            free(canon.p);
            mb_error(b, "out of memory");
            goto done;
        }
        mbj_free(parsed);
        free(b->scripts);
        b->scripts = canon.p;
    }
    mb_note(b, "carries %u script file%s; a build with scripts is never sliced", s->files, s->files == 1 ? "" : "s");
done:
    for (i = 0; ent && i < nent; i++) free(ent[i]);
    for (i = 0; in && i < nin; i++) free(in[i]);
    for (i = 0; outn && i < nout; i++) free(outn[i]);
    free(ent);
    free(ev);
    free(in);
    free(outn);
}

static const char *const mb_campaign_cvars[] = { "g_useResourceBlackList", "g_useImageBlackList" };

static size_t mb_cvar_index(const mbj *obj, const char *name)
{
    size_t i;
    for (i = 0; obj && i < obj->count; i++)
        if (mb_ieq_n(obj->keys[i], obj->klen[i], name)) return i;
    return SIZE_MAX;
}

static int mb_cvar_ownership(const mbj *identity, char **text)
{
    const mbj *history = mbj_get(identity, "campaign_cvars");
    mb_buf json = {0};
    size_t i, found = 0;
    int k;
    *text = NULL;
    if (!history) return 1;
    if (history->t != MBJ_OBJ || history->count > 2) return 0;
    for (k = 0; k < 2; k++) {
        char number[32];
        size_t len = 0;
        i = mb_cvar_index(history, mb_campaign_cvars[k]);
        if (i == SIZE_MAX) continue;
        if (history->items[i]->t != MBJ_NULL &&
            !mb_req_value(history->items[i], history->keys[i], number, sizeof number, &len, NULL)) return 0;
        found++;
    }
    if (found != history->count) return 0;
    if (found && !mbj_canon(history, &json, NULL)) { free(json.p); return 0; }
    *text = json.p;
    return 1;
}

static int mb_uses_campaign(const sh_mb_bundle *b)
{
    size_t i;
    for (i = 0; i < b->file_count; i++)
        if (b->files[i].closure || b->files[i].cls == SH_MB_CLASS_SURFACE) return 1;
    return 0;
}

static int mb_missing_legacy_cvars(sh_mb_bundle *b)
{
    mbj *req;
    const mbj *cvars;
    size_t i;
    int k, present = 0;
    if (!mb_uses_campaign(b)) return 0;
    if (!b->requirements) return 1;
    req = mbj_parse(b->requirements, strlen(b->requirements), NULL);
    if (!req) { mb_error(b, "cannot read the mod's console settings"); return 0; }
    cvars = mbj_get(req, "cvars");
    for (i = 0; cvars && i < cvars->count; i++) {
        for (k = 0; k < 2; k++) {
            const char *key = cvars->keys[i];
            if (!mb_ieq_n(key, cvars->klen[i], mb_campaign_cvars[k])) continue;
            if (!strcmp(cvars->items[i]->s, "0")) {
                if (!strcmp(key, mb_campaign_cvars[k])) present++;
            }
        }
    }
    mbj_free(req);
    return present != 2;
}

static char *mb_campaign_source(const char *text, size_t len, size_t *written);

static int mb_read_completed_requirements(sh_mb_bundle *b, const char *text, size_t len)
{
    mbj *doc = text ? mbj_parse(text, len, NULL) : NULL;
    const mbj *req = mbj_get(doc, "requirements");
    char *settings = req ? mb_requirements(req, NULL) : NULL;
    int ok = doc && (!req || settings);
    mbj_free(doc);
    if (!ok) { mb_error(b, "cannot record the detected console settings in mod.json"); return 0; }
    free(b->requirements);
    b->requirements = settings;
    return 1;
}

/* A native/ file whose bytes are DOOM's own is a pointer, never carried, and the build says the mod does not
 * need it, but only where that is true: content SnapMap sees (snap_gameresources, a loose file) or campaign
 * content another file of the mod names (the closure finds it). A campaign file nothing names is what makes
 * it reach SnapMap, so it is needed. */
static void mb_warn_native_same(sh_mb_bundle *b)
{
    size_t i, j, k;
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        char where[32] = "";
        int unneeded = 0;
        if (!f->stock || f->absent || !f->path || !mb_starts(f->path, SH_MA_NATIVE)) continue;
        if (f->stock_source && sh_mb_stock_container(f->stock_source, f->blob, where, sizeof where) &&
            strcmp(where, "gameresources") != 0)
            unneeded = 1;
        for (j = 0; !unneeded && f->ptype && f->pname && j < b->file_count; j++) {
            const sh_mb_file *g = &b->files[j];
            if (j == i) continue;
            for (k = 0; k < g->need_count && !unneeded; k++)
                unneeded = g->needs[k].type && g->needs[k].name && !_stricmp(g->needs[k].type, f->ptype) &&
                           !_stricmp(g->needs[k].name, f->pname);
        }
        if (unneeded) mb_warn(b, "%s is the same as DOOM's own file, so the mod does not need it.", f->path);
    }
}

/* A text of the mod that spells one of its names as the engine does (mods/<salt>/x): served as written, it
 * breaks when the mod gets another salt, so the build says to write the name by its folder. One warning per
 * file, at the first such name; the namespace it spells counts for "spelled". */
static void mb_spelled_text(sh_mb_bundle *b, const sh_mb_file *f, const unsigned char *t, size_t n, mb_spell *sp)
{
    size_t i, k, line = 1;
    mb_spell_at(sp, t, n, n);
    for (i = 0; i + 14 <= n; ++i) {
        if (t[i] == '\n') line++;
        if (memcmp(t + i, "mods/", 5) || t[i + 13] != '/' || (i && t[i - 1] != '"' && t[i - 1] != ' ' &&
                                                                t[i - 1] != '\t' && t[i - 1] != '(' && t[i - 1] != '='))
            continue;
        for (k = 0; k < 8 && mb_spell_salt_char(t[i + 5 + k], k == 0); ++k) {}
        if (k < 8 || strncmp((const char *)t + i + 5, b->id, 8)) continue;
        for (k = i + 14; k < n && (isalnum(t[k]) || t[k] == '_' || t[k] == '/' || t[k] == '.' || t[k] == '-'); ++k) {}
        mb_warn(b, "%s line %u writes %.*s, the engine's spelling of one of this mod's names; write it by the mod's "
                "folder for its kind (entities/, materials/, sounds/, ...) and Snapmap+ names it for the engine",
                f->path, (unsigned)line, (int)(k - i), (const char *)t + i);
        return;
    }
}

/* ------------------------------------------------------ the file cache ---- */

/* A build reads every file of the folder to hash it and to find what it names. The file cache keeps what one build
 * learned of each file, keyed by the file's path, size and write time, so the next build of the folder reads only
 * the files that changed. It is <folder>\.build\files.cache, written beside the build by sh_mb_write, and is only
 * ever a saving: a missing, damaged or stale cache means the files are read.
 *
 * A line per record, fields separated by tabs ('\\', tab and line end escaped):
 *   snapmap-plus files 1 <SH_MB_RULES> <salt> <SHA-256 of the mod's own string keys>
 *   P <manifest size> <manifest write time> <built> <build hash or ->
 *                        what the next build takes from the build manifest beside it (when the folder was first
 *                        built, the last build's hash), good while that file has this size and write time
 *   F <path> <size> <write time> <sha256> <kind> <spelled or -> <first bytes, hex>
 *   N <type> <name>      a need the file's bytes name, in the order the build keeps them
 *   E <event>            a DOOM sound event its text names
 *   T <note>  W <warning>   the build's report lines its text gave
 *   K <skeleton>         a mesh: the skeleton its first bytes name ("" when none)
 * Kinds: b a binary (hashed; its N lines, when it is a model, are the materials it names), k a sound bank whose
 * header was checked, d a decl or module whose N, E, T and W lines are everything reading it gives. A decl of a
 * kind the SDK's compilers read (a material, an effect, an entityDef...) is never kind d: compiling it registers
 * what the product derives from it in this process, so it is read by every build.
 *
 * Kinds whose bytes are pixels or samples spell no name (SH_MB_PIXEL): they are hashed and never scanned. */

static void mb_fact_free(mb_fact *x)
{
    size_t i;
    free(x->path);
    for (i = 0; i < x->need_count; i++) { free(x->needs[i].type); free(x->needs[i].name); }
    free(x->needs);
    for (i = 0; i < x->event_count; i++) free(x->events[i]);
    for (i = 0; i < x->note_count; i++) free(x->notes[i]);
    for (i = 0; i < x->warn_count; i++) free(x->warns[i]);
    free(x->events);
    free(x->notes);
    free(x->warns);
    free(x->skeleton);
    memset(x, 0, sizeof *x);
}

static void mb_cache_free(struct mb_cache *c)
{
    size_t i;
    if (!c) return;
    for (i = 0; i < c->n; i++) mb_fact_free(&c->v[i]);
    free(c->v);
    for (i = 0; i < c->ntimes; i++) free(c->times[i].path);
    free(c->times);
    free(c->of);
    free(c->hit);
    free(c->root);
    free(c);
}

/* A file whose bytes are pixels or audio samples: no name of a mod is spelled in it. */
int sh_mb_pixel_kind(const char *request)
{
    return request && (mb_ends(request, ".bimage") || mb_ends(request, ".pages") || mb_ends(request, ".mega2") ||
                       mb_ends(request, ".wav"));
}

/* A decl the SDK's compilers or the look compiler are given (mb_check_files): never answered from the cache. */
static int mb_compiled_type(const char *ptype)
{
    return !_stricmp(ptype, "material") || !_stricmp(ptype, "material2") || !_stricmp(ptype, "fx") ||
           !_stricmp(ptype, "env") || !_stricmp(ptype, "gorewounds") || !_stricmp(ptype, "entitydef") ||
           !_stricmp(ptype, "weapon");
}

static int mb_time_cmp(const void *a, const void *b) { return strcmp(((const mb_time *)a)->path, ((const mb_time *)b)->path); }
static int mb_fact_cmp(const void *a, const void *b) { return strcmp(((const mb_fact *)a)->path, ((const mb_fact *)b)->path); }

/* The write time the tree hash saw for `path` at `size`; 0 when the folder has no such file of that size. */
static int mb_cache_time(const mb_cache *c, const char *path, unsigned long long size, unsigned long long *mtime)
{
    mb_time key;
    const mb_time *t;
    if (!c || !c->ntimes) return 0;
    key.path = (char *)path;
    t = (const mb_time *)bsearch(&key, c->times, c->ntimes, sizeof *c->times, mb_time_cmp);
    if (!t || t->size != size) return 0;
    *mtime = t->mtime;
    return 1;
}

static mb_fact *mb_cache_find(mb_cache *c, const char *path, unsigned long long size, unsigned long long mtime)
{
    mb_fact key, *x;
    if (!c || !c->sorted) return NULL;
    key.path = (char *)path;
    x = (mb_fact *)bsearch(&key, c->v, c->sorted, sizeof *c->v, mb_fact_cmp);
    return x && x->size == size && x->mtime == mtime && !x->live ? x : NULL;
}

/* A new fact for `path` (the cache owns it); NULL when out of memory. Earlier pointers into the cache stay valid:
 * the array only grows in place while a build runs because it is reserved for every file at once (mb_cache_reserve). */
static mb_fact *mb_cache_new(mb_cache *c, const char *path, unsigned long long size, unsigned long long mtime)
{
    mb_fact *x;
    if (!c || c->n == c->cap) return NULL;
    x = &c->v[c->n];
    memset(x, 0, sizeof *x);
    if (!(x->path = mb_strdup(path))) return NULL;
    x->size = size;
    x->mtime = mtime;
    x->live = 1;
    c->n++;
    c->dirty = 1;
    return x;
}

static int mb_cache_reserve(mb_cache *c, size_t files)
{
    mb_fact *g;
    if (c->cap >= c->n + files) return 1;
    if (!(g = (mb_fact *)realloc(c->v, (c->n + files) * sizeof *g))) return 0;
    c->v = g;
    c->cap = c->n + files;
    return 1;
}

static void mb_cache_field(mb_buf *o, const char *s)
{
    for (; s && *s; s++) {
        if (*s == '\\') mb_put(o, "\\\\", 2);
        else if (*s == '\t') mb_put(o, "\\t", 2);
        else if (*s == '\n') mb_put(o, "\\n", 2);
        else if (*s == '\r') mb_put(o, "\\r", 2);
        else mb_put(o, s, 1);
    }
}

/* Undo mb_cache_field in place; the field ends at the first tab or at the line's end. Returns what follows. */
static char *mb_cache_take(char *p, char **field)
{
    char *w = p;
    *field = p;
    while (*p && *p != '\t') {
        if (*p == '\\' && p[1]) {
            p++;
            *w++ = *p == 't' ? '\t' : *p == 'n' ? '\n' : *p == 'r' ? '\r' : *p;
            p++;
        } else *w++ = *p++;
    }
    if (*p == '\t') p++;
    *w = 0;
    return p;
}

static int mb_cache_push(char ***list, size_t *n, const char *text)
{
    char **g = (char **)realloc(*list, (*n + 1) * sizeof *g);
    if (!g) return 0;
    *list = g;
    if (!(g[*n] = mb_strdup(text))) return 0;
    (*n)++;
    return 1;
}

static wchar_t *mb_cache_path(const wchar_t *root, int create)
{
    wchar_t *manifest = mb_manifest_path(root, create), *leaf, *path;
    if (!manifest) return NULL;
    leaf = wcsrchr(manifest, L'\\');
    *leaf = 0;
    path = sh_wtextf(L"%s\\files.cache", manifest);
    free(manifest);
    return path;
}

/* The size and write time of the folder's build manifest; 0 when there is none. */
static int mb_manifest_stat(const wchar_t *root, unsigned long long *size, unsigned long long *mtime)
{
    wchar_t *path = mb_manifest_path(root, 0);
    WIN32_FILE_ATTRIBUTE_DATA a;
    int ok = path && GetFileAttributesExW(path, GetFileExInfoStandard, &a) && !(a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    free(path);
    if (!ok) return 0;
    *size = ((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    *mtime = ((unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    return 1;
}

/* What a build of the folder takes from the build manifest beside it, from the cache's P line: 1 with *built and
 * `hash` ("" for none) when the cache was written for this salt and rules beside the manifest as it stands. The
 * manifest is then not read. */
static int mb_cache_previous(const wchar_t *root, const char *salt, long long *built, char hash[SH_MB_HASH_HEX + 1])
{
    wchar_t *path = mb_cache_path(root, 0);
    char head[512], want[64], *p, *stop;
    unsigned long long size = 0, mtime = 0, was_size, was_mtime;
    DWORD got = 0;
    HANDLE h;
    int ok = 0;
    *built = 0;
    hash[0] = 0;
    if (!path) return 0;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(path);
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(h, head, sizeof head - 1, &got, NULL)) got = 0;
    CloseHandle(h);
    head[got] = 0;
    _snprintf_s(want, sizeof want, _TRUNCATE, "snapmap-plus files 1\t%d\t%s\t", SH_MB_RULES, salt);
    if (strncmp(head, want, strlen(want)) || !(p = strchr(head, '\n')) || p[1] != 'P' || p[2] != '\t') return 0;
    p += 3;
    if (!(stop = strchr(p, '\n'))) return 0;
    *stop = 0;
    was_size = _strtoui64(p, &p, 10);
    if (*p++ != '\t') return 0;
    was_mtime = _strtoui64(p, &p, 10);
    if (*p++ != '\t') return 0;
    *built = _strtoi64(p, &p, 10);
    if (*p++ != '\t' || *built < 0) return 0;
    if (strcmp(p, "-")) {
        if (strlen(p) != SH_MB_HASH_HEX || strspn(p, "0123456789abcdef") != SH_MB_HASH_HEX) return 0;
        memcpy(hash, p, SH_MB_HASH_HEX + 1);
    }
    ok = mb_manifest_stat(root, &size, &mtime) && size == was_size && mtime == was_mtime;
    if (!ok) { *built = 0; hash[0] = 0; }
    return ok;
}

static void mb_keys_hash(const sh_mb_bundle *b, char out[SH_MB_HASH_HEX + 1])
{
    sh_sha256 s;
    size_t i;
    sh_sha256_init(&s);
    for (i = 0; i < b->own_key_count; i++) {
        sh_sha256_update(&s, b->own_keys[i], strlen(b->own_keys[i]));
        sh_sha256_update(&s, "\n", 1);
    }
    sh_sha256_hex(&s, out, SH_MB_HASH_HEX);
}

/* Read the folder's cache into `c`. A cache of other rules or another salt is not read; one made under other
 * string keys keeps what it knows of binaries and banks. */
static void mb_cache_load(mb_cache *c, const sh_mb_bundle *b, const wchar_t *root)
{
    wchar_t *path = mb_cache_path(root, 0);
    size_t len = 0;
    char *text = path ? (char *)mb_read_wfile(path, MB_ANY_SIZE, &len) : NULL, *p, *line, *field, want[64];
    mb_fact *cur = NULL;
    size_t lines = 0, i;
    int same_keys = 0, ok = 1;
    free(path);
    mb_keys_hash(b, c->keys);
    c->root = _wcsdup(root);
    if (!text) return;
    for (p = text; *p; p++) if (*p == '\n') lines++;
    if (!mb_cache_reserve(c, lines)) { free(text); return; }
    p = text;
    line = p;
    if ((p = strchr(p, '\n')) != NULL) *p++ = 0;
    _snprintf_s(want, sizeof want, _TRUNCATE, "snapmap-plus files 1\t%d\t%s\t", SH_MB_RULES, b->id);
    if (!p || strncmp(line, want, strlen(want))) { free(text); return; }
    same_keys = !strcmp(line + strlen(want), c->keys);
    if (p[0] == 'P' && p[1] == '\t') {
        /* read by mb_cache_previous; kept to tell whether the saved one still says the same */
        char *stop = strchr(p, '\n');
        size_t n = stop ? (size_t)(stop - p) : strlen(p);
        if (n < sizeof c->prev) { memcpy(c->prev, p, n); c->prev[n] = 0; }
        p = stop ? stop + 1 : p + n;
    }
    while (ok && p && *p) {
        char *next = strchr(p, '\n'), tag = p[0];
        if (next) *next++ = 0;
        if (!tag || p[1] != '\t') { ok = 0; break; }
        p += 2;
        if (tag == 'F') {
            char *size, *mtime, *sha, *kind, *spell, *head;
            size_t hl, k;
            cur = &c->v[c->n];
            memset(cur, 0, sizeof *cur);
            p = mb_cache_take(p, &field);
            p = mb_cache_take(p, &size);
            p = mb_cache_take(p, &mtime);
            p = mb_cache_take(p, &sha);
            p = mb_cache_take(p, &kind);
            p = mb_cache_take(p, &spell);
            p = mb_cache_take(p, &head);
            hl = strlen(head);
            if (!field[0] || strlen(sha) != SH_MB_HASH_HEX || strspn(sha, "0123456789abcdef") != SH_MB_HASH_HEX ||
                !strchr("bkd", kind[0]) || kind[0] == 0 || strlen(spell) > SH_MB_ID_MAX || (hl & 1) ||
                hl > 2 * SH_MB_STOCK_HEAD || strspn(head, "0123456789abcdef") != hl || !(cur->path = mb_strdup(field))) {
                ok = 0;
                break;
            }
            cur->size = _strtoui64(size, NULL, 10);
            cur->mtime = _strtoui64(mtime, NULL, 10);
            memcpy(cur->sha, sha, SH_MB_HASH_HEX + 1);
            cur->kind = kind[0];
            cur->needs_known = kind[1] == '+';
            if (strcmp(spell, "-")) strcpy_s(cur->spell, sizeof cur->spell, spell);
            for (k = 0; k < hl / 2; k++) {
                char two[3] = { head[2 * k], head[2 * k + 1], 0 };
                cur->head[k] = (unsigned char)strtoul(two, NULL, 16);
            }
            cur->head_len = (unsigned)(hl / 2);
            c->n++;
        } else if (!cur) {
            ok = 0;
        } else if (tag == 'N') {
            char *type, *name;
            sh_mb_need *g = (sh_mb_need *)realloc(cur->needs, (cur->need_count + 1) * sizeof *g);
            p = mb_cache_take(p, &type);
            p = mb_cache_take(p, &name);
            if (!g) { ok = 0; break; }
            cur->needs = g;
            g[cur->need_count].type = mb_strdup(type);
            g[cur->need_count].name = mb_strdup(name);
            if (!g[cur->need_count].type || !g[cur->need_count].name) { free(g[cur->need_count].type); free(g[cur->need_count].name); ok = 0; break; }
            cur->need_count++;
        } else if (tag == 'E' || tag == 'T' || tag == 'W') {
            p = mb_cache_take(p, &field);
            ok = tag == 'E' ? mb_cache_push(&cur->events, &cur->event_count, field)
               : tag == 'T' ? mb_cache_push(&cur->notes, &cur->note_count, field)
                            : mb_cache_push(&cur->warns, &cur->warn_count, field);
        } else if (tag == 'K') {
            p = mb_cache_take(p, &field);
            free(cur->skeleton);
            ok = (cur->skeleton = mb_strdup(field)) != NULL;
        } else ok = 0;
        p = next;
    }
    free(text);
    if (!ok) {
        /* a damaged cache is no cache */
        for (i = 0; i < c->n; i++) mb_fact_free(&c->v[i]);
        c->n = 0;
        c->dirty = 1;
        return;
    }
    if (!same_keys) {
        /* the mod's string keys decide how a decl's text is read */
        size_t kept = 0;
        for (i = 0; i < c->n; i++) {
            if (c->v[i].kind == 'd') { mb_fact_free(&c->v[i]); continue; }
            if (kept != i) c->v[kept] = c->v[i];
            kept++;
        }
        if (kept != c->n) c->dirty = 1;
        c->n = kept;
    }
    qsort(c->v, c->n, sizeof *c->v, mb_fact_cmp);
    c->sorted = c->n;
}

/* Save the facts this build matched or made (a file that left the folder leaves the cache). Nothing is written
 * when the cache on disk already says the same. */
static void mb_cache_save(const sh_mb_bundle *b, const wchar_t *root)
{
    mb_cache *c = (mb_cache *)b->file_cache;
    mb_buf o = {0};
    wchar_t *path;
    char num[96], prev[160] = "";
    unsigned long long msize = 0, mmtime = 0;
    size_t i, k;
    if (!c) return;
    /* what the next build takes from the manifest this build just wrote (a composition's unit list is read from
     * the manifest itself) */
    if (!b->units_of_count && mb_manifest_stat(root, &msize, &mmtime))
        _snprintf_s(prev, sizeof prev, _TRUNCATE, "P\t%llu\t%llu\t%lld\t%s", msize, mmtime, b->built > 0 ? b->built : 0,
                    !b->errors && b->canonical && b->hash[0] ? b->hash : "-");
    if (strcmp(prev, c->prev)) c->dirty = 1;
    for (i = 0; !c->dirty && i < c->sorted; i++) if (!c->v[i].live) c->dirty = 1;
    if (!c->dirty) return;
    _snprintf_s(num, sizeof num, _TRUNCATE, "snapmap-plus files 1\t%d\t%s\t", SH_MB_RULES, b->id);
    mb_puts(&o, num);
    mb_puts(&o, c->keys);
    mb_put(&o, "\n", 1);
    if (prev[0]) { mb_puts(&o, prev); mb_put(&o, "\n", 1); }
    for (i = 0; i < c->n; i++) {
        const mb_fact *x = &c->v[i];
        static const char hex[] = "0123456789abcdef";
        if (!x->live || !x->path) continue;
        mb_puts(&o, "F\t");
        mb_cache_field(&o, x->path);
        _snprintf_s(num, sizeof num, _TRUNCATE, "\t%llu\t%llu\t", x->size, x->mtime);
        mb_puts(&o, num);
        mb_puts(&o, x->sha);
        num[0] = '\t'; num[1] = x->kind; num[2] = x->needs_known ? '+' : 0; num[3] = 0;
        mb_puts(&o, num);
        mb_put(&o, "\t", 1);
        mb_puts(&o, x->spell[0] ? x->spell : "-");
        mb_put(&o, "\t", 1);
        for (k = 0; k < x->head_len; k++) { num[0] = hex[x->head[k] >> 4]; num[1] = hex[x->head[k] & 15]; mb_put(&o, num, 2); }
        mb_put(&o, "\n", 1);
        for (k = 0; k < x->need_count; k++) {
            mb_puts(&o, "N\t");
            mb_cache_field(&o, x->needs[k].type);
            mb_put(&o, "\t", 1);
            mb_cache_field(&o, x->needs[k].name);
            mb_put(&o, "\n", 1);
        }
        for (k = 0; k < x->event_count; k++) { mb_puts(&o, "E\t"); mb_cache_field(&o, x->events[k]); mb_put(&o, "\n", 1); }
        for (k = 0; k < x->note_count; k++) { mb_puts(&o, "T\t"); mb_cache_field(&o, x->notes[k]); mb_put(&o, "\n", 1); }
        for (k = 0; k < x->warn_count; k++) { mb_puts(&o, "W\t"); mb_cache_field(&o, x->warns[k]); mb_put(&o, "\n", 1); }
        if (x->skeleton) { mb_puts(&o, "K\t"); mb_cache_field(&o, x->skeleton); mb_put(&o, "\n", 1); }
    }
    if (!o.oom && (path = mb_cache_path(root, 1)) != NULL) {
        if (mb_write_wfile(path, o.p, o.n)) { c->dirty = 0; strcpy_s(c->prev, sizeof c->prev, prev); }
        free(path);
    }
    free(o.p);
}

void sh_mb_cache_stats(const sh_mb_bundle *b, unsigned *hits, unsigned *misses)
{
    const mb_cache *c = b ? (const mb_cache *)b->file_cache : NULL;
    if (hits) *hits = c ? c->hits : 0;
    if (misses) *misses = c ? c->misses : 0;
}

int sh_mb_cache_time(const sh_mb_bundle *b, size_t file, unsigned long long *size, unsigned long long *mtime)
{
    const mb_cache *c = b ? (const mb_cache *)b->file_cache : NULL;
    const sh_mb_file *f;
    if (!c || file >= b->file_count || !size || !mtime) return 0;
    f = &b->files[file];
    if (f->absent || !f->path || !mb_cache_time(c, f->path, f->size, mtime)) return 0;
    *size = f->size;
    return 1;
}

static wchar_t *mb_build_leaf(const char *folder, const char *leaf)
{
    wchar_t *root = folder && leaf ? sh_mb_wpath(folder) : NULL, *manifest, *slash, *path = NULL;
    if (!root) return NULL;
    if ((manifest = mb_manifest_path(root, 0)) != NULL && (slash = wcsrchr(manifest, L'\\')) != NULL) {
        *slash = 0;
        path = sh_wtextf(L"%s\\%hs", manifest, leaf);
    }
    free(manifest);
    free(root);
    return path;
}

unsigned char *sh_mb_build_file_read(const char *folder, const char *leaf, size_t *len)
{
    wchar_t *path = mb_build_leaf(folder, leaf);
    unsigned char *bytes;
    size_t n = 0;
    if (len) *len = 0;
    if (!path) return NULL;
    bytes = mb_read_wfile(path, MB_ANY_SIZE, &n);
    free(path);
    if (bytes && len) *len = n;
    return bytes;
}

int sh_mb_build_file_write(const char *folder, const char *leaf, const void *data, size_t len)
{
    wchar_t *path = mb_build_leaf(folder, leaf);
    int ok = path && mb_write_wfile(path, data, len);
    free(path);
    return ok;
}

/* What one file's scan found, joined to the build's: the first namespace other than the mod's own wins, as the
 * scan of every file in turn decides it (mb_spell_at). */
static void mb_spell_join(mb_spell *all, const char *one)
{
    if (!one[0]) return;
    if (!all->found[0] || (all->own && !strncmp(all->found, all->own, 8) && strncmp(one, all->own, 8))) {
        memcpy(all->found, one, 8);
        all->found[8] = 0;
    }
}

/* Keep a copy of the needs `f` holds from index `from` on in `x`. */
static int mb_fact_needs(mb_fact *x, const sh_mb_file *f, size_t from)
{
    size_t k;
    if (f->need_count <= from) return 1;
    if (!(x->needs = (sh_mb_need *)calloc(f->need_count - from, sizeof *x->needs))) return 0;
    for (k = from; k < f->need_count; k++) {
        x->needs[x->need_count].type = mb_strdup(f->needs[k].type);
        x->needs[x->need_count].name = mb_strdup(f->needs[k].name);
        if (!x->needs[x->need_count].type || !x->needs[x->need_count].name) {
            free(x->needs[x->need_count].type);
            free(x->needs[x->need_count].name);
            return 0;
        }
        x->need_count++;
    }
    return 1;
}

static void mb_bank_event_cb(void *context, uint32_t id, uint32_t body_sum)
{
    sh_mb_file *f = (sh_mb_file *)context;
    if (!(f->bank_event_count & 63)) {
        uint32_t *ids = (uint32_t *)realloc(f->bank_ids, (f->bank_event_count + 64) * sizeof *ids), *sums;
        if (!ids) return;
        f->bank_ids = ids;
        if (!(sums = (uint32_t *)realloc(f->bank_sums, (f->bank_event_count + 64) * sizeof *sums))) return;
        f->bank_sums = sums;
    }
    f->bank_ids[f->bank_event_count] = id;
    f->bank_sums[f->bank_event_count++] = body_sum;
}

/* The bank of the build that holds the event `id`, or NULL. */
static const sh_mb_file *mb_bank_with(const sh_mb_bundle *b, uint32_t id)
{
    size_t i, k;
    for (i = 0; i < b->file_count; i++)
        for (k = 0; k < b->files[i].bank_event_count; k++)
            if (b->files[i].bank_ids[k] == id) return &b->files[i];
    return NULL;
}

typedef struct mb_bank_event { uint32_t id, sum; size_t file; } mb_bank_event;
static int mb_bank_event_cmp(const void *a, const void *b)
{
    const mb_bank_event *x = (const mb_bank_event *)a, *y = (const mb_bank_event *)b;
    return x->id != y->id ? (x->id < y->id ? -1 : 1) : x->file < y->file ? -1 : x->file > y->file;
}

/* The sound rules on a build's own sounds (modbundle.h): each broken one is one sentence. What would make the game
 * post another event than the mod's own stops the build; a sound that is only silent, or an event two banks make
 * differently, is a warning. */
static void mb_check_sounds(sh_mb_bundle *b)
{
    enum { SAID = 4 };
    char root[SH_MB_ID_MAX + 40];
    size_t i, k, rl, sl = strlen(b->id), banks = 0, events = 0, silent = 0, clashes = 0, ne = 0;
    mb_bank_event *all;
    _snprintf_s(root, sizeof root, _TRUNCATE, "generated/decls/sound/mods/%s/", b->id);
    rl = strlen(root);
    for (i = 0; i < b->file_count; i++) {
        char stem[SH_MB_BANK_STEM_MAX + 1];
        if (!b->files[i].stock && sh_mb_bank_stem(b->files[i].request, stem, sizeof stem)) banks++;
        events += b->files[i].bank_event_count;
    }
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        const char *rest, *leaf;
        char name[300];
        size_t ll, nl;
        uint32_t id;
        int ascii = 1;
        if (f->stock || f->speech || _strnicmp(f->request, root, rl)) continue;
        rest = f->request + rl;
        leaf = strrchr(rest, '/');
        leaf = leaf ? leaf + 1 : rest;
        ll = strlen(leaf);
        nl = strlen(rest);
        /* <leaf>_<salt>.decl: one of the mod's own sounds (a leaf without the ending borrows DOOM's event) */
        if (ll <= sl + 6 || _stricmp(leaf + ll - 5, ".decl") || leaf[ll - 6 - sl] != '_' || _strnicmp(leaf + ll - 5 - sl, b->id, sl))
            continue;
        ll -= sl + 6;
        for (k = 0; k < ll; k++) ascii &= (unsigned char)leaf[k] < 0x80;
        if (memchr(leaf, '.', ll)) {
            mb_error(b, "%s: a sound's file name can hold no '.' before its .decl, because the game cuts a sound's name "
                     "at its last '.' and would play another sound's event; rename the file", f->path);
            continue;
        }
        if (!ascii) {
            mb_error(b, "%s: a sound's file name can hold only unaccented letters, digits, _ and -, because the game "
                     "reads any other character two ways and would play another sound's event; rename the file", f->path);
            continue;
        }
        if (5 + sl + 1 + (nl - 5) > 255 || ll + 1 + sl > 250) {
            mb_error(b, "%s: this sound's name is too long for the game, which keeps a sound's name in 255 characters "
                     "and its last part in 250; shorten the file's name or its folders", f->path);
            continue;
        }
        if (ll + 6 > sizeof name) continue;
        _snprintf_s(name, sizeof name, _TRUNCATE, "play_%.*s", (int)ll, leaf);
        id = sh_mb_fnv1_lower(name, strlen(name));
        if (mb_bank_with(b, id)) continue;
        if (++silent > SAID) continue;
        if (!banks)
            mb_warn(b, "%s plays the event %s, and this mod has no sound bank to hold it, so it is silent; add the bank "
                    "that holds the event to sounds/, or borrow one of DOOM's events with a decl in decls/sound/", f->path, name);
        else if (ll > 5 && !_strnicmp(leaf, "play_", 5) && mb_bank_with(b, sh_mb_fnv1_lower(leaf, ll)))
            mb_warn(b, "%s plays the event %s, because the game adds play_ to a sound's name itself, and the mod's bank "
                    "holds %.*s; rename the file %.*s.decl", f->path, name, (int)ll, leaf, (int)(ll - 5), leaf + 5);
        else if (ll > 5 && !_strnicmp(leaf, "stop_", 5) && mb_bank_with(b, sh_mb_fnv1_lower(leaf, ll)))
            mb_warn(b, "%s plays the event %s, because the game adds play_ to every sound decl's name, so a decl "
                    "cannot post the bank's event %.*s; post it from a script with audio.post_event(\"%.*s\")", f->path,
                    name, (int)ll, leaf, (int)ll, leaf);
        else
            mb_warn(b, "%s plays the event %s, which none of this mod's sound banks holds, so it is silent; check the "
                    "file's name against the events in the bank", f->path, name);
    }
    if (silent > SAID)
        mb_warn(b, "%zu more sounds in sounds/ play events none of this mod's sound banks holds, so they are silent",
                silent - SAID);
    /* an event two banks hold is one event: made differently, the bank the game loaded first decides what plays */
    if (banks < 2 || !events || !(all = (mb_bank_event *)malloc(events * sizeof *all))) return;
    for (i = 0; i < b->file_count; i++)
        for (k = 0; k < b->files[i].bank_event_count; k++) {
            all[ne].id = b->files[i].bank_ids[k];
            all[ne].sum = b->files[i].bank_sums[k];
            all[ne++].file = i;
        }
    qsort(all, ne, sizeof *all, mb_bank_event_cmp);
    for (i = 1; i < ne; i++) {
        if (all[i].id != all[i - 1].id || all[i].file == all[i - 1].file || all[i].sum == all[i - 1].sum) continue;
        if (++clashes <= SAID)
            mb_warn(b, "%s and %s each hold an event of one name (id %08x) and make it differently, so the bank the "
                    "game loaded first decides which one plays; give the two events different names", b->files[all[i - 1].file].path,
                    b->files[all[i].file].path, all[i].id);
        while (i + 1 < ne && all[i + 1].id == all[i].id) i++;
    }
    if (clashes > SAID)
        mb_warn(b, "%zu more events are held by two of this mod's sound banks and made differently", clashes - SAID);
    free(all);
}

/* Speech decls (modbundle.h sh_mb_set_speech_baker), before the build reads its files: each is a source, taken
 * out of the build, and the line it speaks goes in as the file audio/<name>.wav. A decl in sounds/ that the file
 * cache holds unchanged was read as a sound decl by an earlier build and is not read again here. */
static void mb_speech_pass(sh_mb_bundle *b, const wchar_t *root, mb_cache *cache)
{
    sh_mb_speech_fn bake = (sh_mb_speech_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_mb_speech, NULL, NULL);
    typedef struct spoken { char *rel, *source; unsigned long long size; } spoken;
    spoken *lines = NULL;
    size_t i, k, n = b->file_count, nlines = 0, kept = 0;
    char *dir = NULL;
    if (bake) (void)bake(b->id, NULL, NULL, NULL, 0, NULL, NULL, NULL, NULL, 0);
    for (i = 0; i < n; i++) {
        sh_mb_file *f = &b->files[i];
        int in_audio = mb_starts(f->path, "audio/"), in_sounds = mb_starts(f->path, "sounds/"), made;
        unsigned long long mtime = 0;
        size_t len = 0, wav_len = 0, old_len = 0, skip = in_audio ? 6 : 7;
        unsigned char *text, *wav = NULL, *old;
        char why[400] = "", *name, *rel;
        wchar_t *full, *out;
        spoken *grown;
        if ((!in_audio && !in_sounds) || !mb_ends(f->path, ".decl") || strlen(f->path) <= skip + 5) continue;
        if (in_sounds && (!bake || (mb_cache_time(cache, f->path, f->size, &mtime) && mb_cache_find(cache, f->path, f->size, mtime))))
            continue;
        f->speech = in_audio;                              /* audio/ holds no decl the game reads */
        if (!bake) {
            mb_error(b, "%s: a speech decl is baked by Snapmap+ when it builds the mod, and this program cannot; build "
                     "the mod in Snapmap+", f->path);
            continue;
        }
        full = mb_file_wpath(root, f->path);
        text = full ? mb_read_wfile(full, MB_ANY_SIZE, &len) : NULL;
        free(full);
        if (!text) {
            if (in_audio) mb_error(b, "cannot read %s", f->path);
            continue;                                      /* a sound decl that does not read is named when it is read */
        }
        if (!dir) {
            wchar_t *probe = mb_speech_path(root, "audio/x.wav", 1), *leaf = probe ? wcsrchr(probe, L'\\') : NULL;
            if (leaf) *leaf = 0;
            dir = probe ? sh_mb_utf8(probe) : NULL;
            free(probe);
        }
        name = mb_strndup(f->path + skip, strlen(f->path) - skip - 5);
        rel = name ? sh_textf("audio/%s.wav", name) : NULL;
        made = dir && rel ? bake(b->id, name, f->path, (const char *)text, len, dir, &wav, &wav_len, why, sizeof why) : SH_LOOK_OOM;
        free(text);
        free(name);
        if (made == SH_LOOK_SAME) {
            if (in_audio)
                mb_error(b, "%s: audio/ holds .wav files and speech decls (a decl that begins with type speech), and "
                         "this is neither; move it to the folder for what it is", f->path);
            free(rel);
            continue;
        }
        f->speech = 1;
        if (made != SH_LOOK_CHANGED || !wav || !wav_len) {
            mb_error(b, "%s", made == SH_LOOK_MISTAKE && why[0] ? why : "out of memory");
            free(wav);
            free(rel);
            continue;
        }
        /* the line's own file beside the build: written when it is not there with these bytes */
        out = mb_speech_path(root, rel, 1);
        old = out ? mb_read_wfile(out, MB_ANY_SIZE, &old_len) : NULL;
        if (!out || ((!old || old_len != wav_len || memcmp(old, wav, wav_len)) && !mb_write_wfile(out, wav, wav_len))) {
            mb_error(b, "%s: the line it speaks could not be written under the mod's .build folder; check that the "
                     "folder can be written to and press Refresh", f->path);
            free(old);
            free(out);
            free(wav);
            free(rel);
            continue;
        }
        free(old);
        free(out);
        free(wav);
        if (!(grown = (spoken *)realloc(lines, (nlines + 1) * sizeof *grown))) { mb_error(b, "out of memory"); free(rel); continue; }
        lines = grown;
        lines[nlines].rel = rel;
        lines[nlines].source = mb_strdup(f->path);
        lines[nlines++].size = wav_len;
    }
    free(dir);
    for (i = 0; i < b->file_count; i++) {
        if (b->files[i].speech) { mb_file_free(&b->files[i]); continue; }
        if (kept != i) b->files[kept] = b->files[i];
        kept++;
    }
    b->file_count = kept;
    for (k = 0; k < nlines; k++) {
        sh_mb_file *f = NULL;
        char *request = NULL;
        for (i = 0; i < b->file_count && !f; i++) if (!strcmp(b->files[i].path, lines[k].rel)) f = &b->files[i];
        if (f)
            mb_error(b, "%s and the speech decl %s both make the mod's file %s; remove one of them", f->path,
                     lines[k].source ? lines[k].source : "", lines[k].rel);
        else if (!sh_ma_request(b->id, lines[k].rel, &request, NULL) || !(f = mb_add_file(b))) {
            mb_error(b, "out of memory");
            free(request);
        } else {
            f->path = lines[k].rel;
            lines[k].rel = NULL;
            f->request = request;
            f->size = lines[k].size;
        }
        free(lines[k].rel);
        free(lines[k].source);
    }
    free(lines);
}

static void mb_check_files(sh_mb_bundle *b, const wchar_t *root, const sh_mb_resolver *r, int from_unit)
{
    char ns_decl[SH_MB_ID_MAX + 8], ns_raw[SH_MB_ID_MAX + 8];
    mb_req_index own = { NULL, 0 };
    mb_names absent_own = { NULL, 0 }, synth = { NULL, 0 };
    const sh_mb_stock_ops *stock = mb_stock();
    mb_scripts scripts;
    mb_spell spell;
    mb_cache *cache = (mb_cache *)b->file_cache;
    size_t i, k;

    memset(&scripts, 0, sizeof scripts);
    memset(&spell, 0, sizeof spell);
    spell.own = b->id;
    _snprintf_s(ns_decl, sizeof ns_decl, _TRUNCATE, "mods/%s/", b->id);
    _snprintf_s(ns_raw, sizeof ns_raw, _TRUNCATE, "/mods/%s/", b->id);

    if (!from_unit) mb_speech_pass(b, root, cache);
    qsort(b->files, b->file_count, sizeof(sh_mb_file), mb_file_cmp);
    own.req = (const char **)malloc(sizeof(char *) * (b->file_count ? b->file_count : 1));
    if (!own.req) { mb_error(b, "out of memory"); return; }
    for (i = 0; i < b->file_count; i++) own.req[i] = b->files[i].request;
    own.n = b->file_count;
    qsort(own.req, own.n, sizeof(char *), mb_req_cmp);
    for (i = 1; i < own.n; i++)
        if (strcmp(own.req[i - 1], own.req[i]) == 0) mb_error(b, "two files of this mod land on one game path, %s (they differ only in letter case); delete one",
                                                          own.req[i]);

    if (stock && stock->match && stock->expect && b->file_count) {
        const char **requests = (const char **)malloc(sizeof *requests * b->file_count);
        unsigned long long *sizes = (unsigned long long *)malloc(sizeof *sizes * b->file_count);
        if (requests && sizes) {
            for (i = 0; i < b->file_count; i++) { requests[i] = b->files[i].request; sizes[i] = b->files[i].size; }
            stock->expect(stock->context, requests, sizes, b->file_count);
        }
        free((void *)requests);
        free(sizes);
    }

    if (cache) {
        cache->of = (mb_fact **)calloc(b->file_count + 1, sizeof *cache->of);
        cache->hit = (unsigned char *)calloc(b->file_count + 1, 1);
        cache->nof = cache->of && cache->hit ? b->file_count : 0;
        if (!cache->nof || !mb_cache_reserve(cache, b->file_count)) cache = NULL;
    }

    for (i = 0; i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        char type[SH_MB_TYPE_CAP], *name = NULL;
        wchar_t *full;
        unsigned long long got = 0, mtime = 0;
        mb_head head;
        const char *forbidden = mb_rp_forbidden(f->request);
        /* what the cache holds of the file as it stands, and what this build learns of it */
        mb_fact *known = NULL, *made = NULL;
        mb_spell one;
        unsigned errors_before = b->errors;
        size_t notes_before = b->note_count, warns_before = b->warning_list_count;
        int timed = mb_cache_time(cache, f->path, f->size, &mtime), cacheable = 0;
        char kind = 'b';

        head.len = 0;
        memset(&one, 0, sizeof one);
        one.own = b->id;
        if (timed) known = mb_cache_find(cache, f->path, f->size, mtime);

        if (forbidden) {
            mb_error(b, "%s may not ship: %s", f->path, forbidden);
            continue;
        }
        if (!sh_mb_logical_name(f->request, type, &name)) {
            if (f->deferred == 1) mb_error(b, "file type not allowed: %s", f->path);
            else mb_error(b, "%s: generated/decls/<type>/ names no decl type this game ships, or the name is empty", f->path);
            continue;
        }
        f->ptype = mb_strdup(type);
        f->pname = name;
        f->is_decl = mb_starts(f->request, "generated/decls/");
        f->is_module = strcmp(f->ptype ? f->ptype : type, "snapModule") == 0;
        f->shadowed = mb_is_shadow(b, f->request);
        if (!f->ptype || !f->pname) { mb_error(b, "out of memory"); continue; }

        full = sh_mb_payload_wpath(root, f->path);
        if (!full) { mb_error(b, "out of memory"); continue; }

        if (known && (f->is_decl || f->is_module || (f->ptype && !strcmp(f->ptype, "handsSubweb"))
                      ? known->kind == 'd' && !mb_compiled_type(f->ptype)
                      : mb_ends(f->request, ".bnk") ? known->kind == 'k'
                      : known->kind == 'b' && sh_mb_script_request(f->request, NULL, NULL) <= 0)) {
            /* Unchanged since a build read it: what that build learned stands. */
            memcpy(f->blob, known->sha, sizeof f->blob);
            got = f->size;
            memcpy(head.bytes, known->head, known->head_len);
            head.len = known->head_len;
            strcpy_s(one.found, sizeof one.found, known->spell);
            if (known->kind == 'd') {
                mb_need_ctx nc = { f, 0, b };
                for (k = 0; k < known->need_count && !nc.oom; k++)
                    if (!mb_add_need(f, known->needs[k].type, known->needs[k].name, strlen(known->needs[k].name))) nc.oom = 1;
                for (k = 0; k < known->event_count && !nc.oom; k++)
                    mb_need_cb(&nc, MB_SOUND_EVENT, known->events[k], strlen(known->events[k]));
                for (k = 0; k < known->note_count; k++) mb_note(b, "%s", known->notes[k]);
                for (k = 0; k < known->warn_count; k++) mb_warn(b, "%s", known->warns[k]);
                if (nc.oom) mb_error(b, "out of memory");
            } else if (known->kind == 'k') {
                /* a bank's events, as "<id> <digest>" */
                for (k = 0; k < known->event_count; k++) {
                    char *sum = NULL;
                    uint32_t id = (uint32_t)strtoul(known->events[k], &sum, 16);
                    mb_bank_event_cb(f, id, sum ? (uint32_t)strtoul(sum, NULL, 16) : 0);
                }
            }
            known->live = 1;
            cache->of[i] = known;
            cache->hit[i] = 1;
            cache->hits++;
        } else if (f->is_decl || f->is_module || (f->ptype && !strcmp(f->ptype, "handsSubweb"))) {
            size_t len = 0;
            unsigned char *text = mb_read_wfile(full, MB_ANY_SIZE, &len);
            if (!text) { mb_error(b, "cannot read %s", f->path); free(full); continue; }
            sh_mb_sha256_hex(text, len, f->blob);
            got = len;
            mb_head_feed(&head, text, len);
            mb_spelled_text(b, f, text, len, &one);
            kind = 'd';
            cacheable = !mb_compiled_type(f->ptype);
            /* read as the engine will: the mod's names as the engine names them */
            if (!(text = mb_engine_text(b, text, &len))) { mb_error(b, "out of memory"); free(full); continue; }
            if (!sh_decl_text_well_formed(text, len)) {
                mb_error(b, "%s is not a well-formed decl (unbalanced braces, quotes or comments, or a NUL byte)", f->path);
            } else if (f->is_module) {
                /* A module's entity texts are quoted strings: nothing to scan. */
            } else if (f->ptype && !strcmp(f->ptype, "handsSubweb")) {
                mb_need_ctx nc = { f, 0, b };
                mb_scan_refs("animWeb", text, len, mb_optional_need, mb_need_cb, &nc);
                if (nc.oom) mb_error(b, "out of memory");
                qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
            } else {
                mb_need_ctx nc = { f, 0, b };
                mb_bare_ctx bc = { b, f };
                char *look = NULL, *notes = NULL;
                size_t look_len = 0;
                /* A material is read as the engine will read it: a look compiled (a mistake in one stops the
                 * build with its sentence) and the compiled text scanned. */
                sh_mb_look_fn look_fn = (sh_mb_look_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_mb_look, NULL, NULL);
                sh_mb_sdk_fn sdk_fn = (sh_mb_sdk_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_mb_sdk, NULL, NULL);
                int refused = 0, is_mat = !strcmp(f->ptype, "material") || !strcmp(f->ptype, "material2");
                char *sdk_needs = NULL;
                if (sdk_fn && mb_compiled_type(f->ptype)) {
                    /* the SDK's compilers: a look, an effect, an environment, values that change; the request path
                     * names the decl's type and name (an effect's emitter is named after it) */
                    char why[400];
                    int lr = sdk_fn(f->request, (const char *)text, len, &look, &look_len, why, sizeof why, &notes,
                                    &sdk_needs, from_unit);
                    if (lr == SH_LOOK_MISTAKE) {
                        /* the sentence names the file by its base name; the build names the file */
                        mb_error(b, "%s", why);
                        refused = 1;
                    } else if (lr == SH_LOOK_OOM) { mb_error(b, "out of memory"); refused = 1; }
                    for (char *n = notes; n && *n;) {
                        char *e = strchr(n, '\n');
                        if (e) *e = 0;
                        mb_note(b, "%s", n);
                        n = e ? e + 1 : NULL;
                    }
                    free(notes);
                    notes = NULL;
                    for (char *n = sdk_needs; !refused && n && *n;) {
                        char *e = strchr(n, '\n'), *sp = strchr(n, ' ');
                        if (e) *e = 0;
                        if (sp && (!e || sp < e)) {
                            *sp = 0;
                            if (!strcmp(n, "provides")) {
                                char *sp2 = strchr(sp + 1, ' ');
                                if (sp2) {
                                    char *cand[SH_MB_NEED_REQUESTS];
                                    int nc2, ci;
                                    *sp2 = 0;
                                    nc2 = sh_mb_need_requests(sp + 1, sp2 + 1, cand, SH_MB_NEED_REQUESTS);
                                    for (ci = 0; ci < nc2; ci++) mb_names_add(&synth, cand[ci]);
                                    sh_mb_requests_free(cand, nc2);
                                }
                            } else {
                                mb_need_cb(&nc, n, sp + 1, strlen(sp + 1));
                            }
                        }
                        n = e ? e + 1 : NULL;
                    }
                    free(sdk_needs);
                } else if (look_fn && is_mat) {
                    char why[400];
                    int lr = look_fn(f->path, (const char *)text, len, &look, &look_len, why, sizeof why, &notes);
                    if (lr == SH_LOOK_MISTAKE) { mb_error(b, "%s", why); refused = 1; }
                    else if (lr == SH_LOOK_OOM) { mb_error(b, "out of memory"); refused = 1; }
                    for (char *n = notes; n && *n;) {
                        char *e = strchr(n, '\n');
                        if (e) *e = 0;
                        mb_note(b, "%s", n);
                        n = e ? e + 1 : NULL;
                    }
                    free(notes);
                }
                if (!refused)
                    mb_scan_refs(f->ptype, look ? (const unsigned char *)look : text, look ? look_len : len, mb_optional_need, mb_need_cb, &nc);
                free(look);
                if (nc.oom) mb_error(b, "out of memory");
                qsort(f->needs, f->need_count, sizeof(sh_mb_need), mb_need_cmp);
                sh_mb_scan_bare_hyphen(text, len, mb_bare_cb, &bc);
            }
            free(text);
        } else if (mb_ends(f->request, ".bnk")) {
            /* A bank is read whole: its header must name the id the game will
             * load it as. */
            size_t len = 0;
            unsigned char *bytes = mb_read_wfile(full, MB_ANY_SIZE, &len);
            char stem[SH_MB_BANK_STEM_MAX + 1], *cause = NULL;
            if (!bytes) { mb_error(b, "cannot read %s", f->path); free(full); continue; }
            sh_mb_sha256_hex(bytes, len, f->blob);
            got = len;
            mb_head_feed(&head, bytes, len);
            if (sh_mb_bank_stem(f->request, stem, sizeof stem) && !sh_mb_bank_header_ok(bytes, len, stem, &cause))
                mb_error(b, "%s: %s", f->path, cause);
            free(cause);
            (void)sh_mb_bank_event_ids(bytes, len, mb_bank_event_cb, f);
            free(bytes);
            kind = 'k';
            cacheable = 1;
        } else if (sh_mb_script_request(f->request, NULL, NULL) > 0) {
            /* A script is read whole: checked, compiled and scanned (mb_script_file). */
            size_t len = 0;
            unsigned char *text = mb_read_wfile(full, (size_t)-1, &len);
            if (!text) { mb_error(b, "cannot read %s", f->path); free(full); continue; }
            sh_mb_sha256_hex(text, len, f->blob);
            got = len;
            mb_head_feed(&head, text, len);
            mb_spelled_text(b, f, text, len, &one);
            scripts.files++;
            scripts.bytes += len;
            if (got == f->size) mb_script_file(b, i, text, len, &scripts, r);
            free(text);
        } else if (!mb_hash_wfile_spell(full, &got, f->blob, sh_mb_pixel_kind(f->request) ? NULL : &one, &head)) {
            mb_error(b, "cannot read %s", f->path);
            free(full);
            continue;
        } else cacheable = 1;
        free(full);
        mb_spell_join(&spell, one.found);
        if (got != f->size) { mb_error(b, "%s changed while Snapmap+ was building the mod; save your work and press Refresh", f->path); continue; }
        if (cache && !cache->of[i]) cache->misses++;
        if (cache && !cache->of[i] && cacheable && timed && b->errors == errors_before &&
            (made = mb_cache_new(cache, f->path, f->size, mtime)) != NULL) {
            /* What reading it gave, for the next build. */
            int kept = 1;
            memcpy(made->sha, f->blob, sizeof made->sha);
            made->kind = kind;
            strcpy_s(made->spell, sizeof made->spell, one.found);
            memcpy(made->head, head.bytes, head.len);
            made->head_len = (unsigned)head.len;
            if (kind == 'd') {
                kept = mb_fact_needs(made, f, 0);
                for (k = 0; kept && k < f->event_count; k++) kept = mb_cache_push(&made->events, &made->event_count, f->events[k]);
                for (k = notes_before; kept && k < b->note_count; k++) kept = mb_cache_push(&made->notes, &made->note_count, b->notes[k]);
                for (k = warns_before; kept && k < b->warning_list_count; k++)
                    kept = mb_cache_push(&made->warns, &made->warn_count, b->warning_list[k]);
            } else if (kind == 'k') {
                for (k = 0; kept && k < f->bank_event_count; k++) {
                    char pair[24];
                    _snprintf_s(pair, sizeof pair, _TRUNCATE, "%x %x", f->bank_ids[k], f->bank_sums[k]);
                    kept = mb_cache_push(&made->events, &made->event_count, pair);
                }
            }
            if (kept) cache->of[i] = made;
            else { mb_fact_free(made); cache->n--; }
        }

        /* A carried copy of installed content becomes a stock pointer,
         * matched by size and hash (path first, then renamed copies). */
        if (stock && stock->match) {
            char *source = NULL;
            if (stock->match(stock->context, f->request, f->size, f->blob, head.bytes, head.len, &source) == SH_MB_STOCK_OK &&
                source &&
                sh_mb_check_source(source, NULL)) {
                f->stock = 1;
                f->stock_source = source;
            } else {
                free(source);
            }
        }
        /* Identity of decl text is textual: line ends are not content. */
        if (!f->stock && stock && mb_decl_text(f)) mb_text_pointer(b, f, root);
        if (!f->stock && f->deferred) {
            if (f->deferred == 1 && sh_mb_pointer_only_kind(f->request))
                mb_error(b, "%s is not the game's own file: a .sbsp, .ambientsh, .tome or .pages file can only be an "
                         "unchanged copy of the game's; delete it", f->path);
            else mb_error(b, "file type not allowed: %s", f->path);
            continue;
        }

        {
            /* The file's path and bytes decide what it is (mb_class_of): installed content under the game's
             * own name is a surface, a name under the key an addition or a borrow, any other game name a
             * shadow (an edited copy for a decl, mb_derive_edits) or an editor tweak; a binary there is
             * refused. */
            char *why = NULL;
            int restore = f->stock && f->stock_source && sh_mb_stock_restore(f->request, f->stock_source);
            int in_ns = !restore && mb_ns_test(b, f, &why);
            if (restore) {
                /* a surface: the game's own bytes at the game's own name */
            } else if (mb_ends(f->request, ".bnk")) {
                if (in_ns && f->stock) {
                    mb_error(b, "%s is a copy of a game sound bank; a mod's bank must be its own, so delete it or rebuild it under "
                                "its own name", f->path);
                } else if (!in_ns) {
                    int got = r && r->stock ? r->stock(r->stock_context, f->request) : -1;
                    if (got == 1)
                        mb_error(b, "%s: the game loads its own sound banks before mods, so a mod cannot replace one; "
                                 "delete it and put your sounds in a bank of your own", f->path);
                    else mb_error(b, "%s", why);
                }
            } else if (in_ns) {
                /* A family member is named by its family, which must be the mod's own. */
                /* "virtualtextures/" then "/mods/<salt>/" from its '/' on */
                if (!f->is_decl && sh_mb_vt_member(f->request, NULL, NULL) &&
                    _strnicmp(f->request + 15, ns_raw, strlen(ns_raw)) != 0)
                    mb_error(b, "%s: a virtual-texture family member must be virtualtextures/mods/<this folder's name>/<family>_sq<N>.mega2",
                             f->path);
            } else {
                int got = r && r->stock ? r->stock(r->stock_context, f->request) : -1;
                /* A changed DOOM file (native/): a decl is an edited copy (mb_derive_edits), any other kind
                 * a replacement served at DOOM's name only in maps that use the mod (a shadow). A native/
                 * path DOOM does not hold is the mod's own and goes in its kind's folder. */
                if (got == 1) {
                    f->shadowed = 1;
                } else if (got == 0) {
                    char *own_path = sh_ma_kind_path(f->request);
                    if (own_path)
                        mb_error(b, "This mod was not built: %s is not one of DOOM's files, so it is the mod's own; move "
                                 "it to %s.", f->path, own_path);
                    else
                        mb_error(b, "This mod was not built: %s is not one of DOOM's files, so it is the mod's own. %s",
                                 f->path, sh_ma_kind_list());
                    free(own_path);
                } else {
                    mb_error(b, "%s: %s, and Snapmap+ could not read the game's files to tell whether it replaces "
                             "one; start DOOM normally and press Refresh", f->path, why);
                }
            }
            free(why);
        }
    }

    memcpy(b->spelled, spell.found, sizeof b->spelled);
    if (!from_unit) mb_check_sounds(b);   /* the author's build holds the rules; a composition serves what was published */
    mb_companion_needs(b);
    mb_scene_needs(b);

    /* A module is placed through its snapModuleInfo, which must travel with it. */
    for (i = 0; i < b->file_count; i++) {
        char *info;
        if (!b->files[i].is_module) continue;
        info = sh_mb_module_info_request(b->files[i].request);
        if (!info || !mb_req_has(&own, info)) {
            char *where = info ? sh_ma_path(b->id, info) : NULL;
            mb_error(b, "%s: a snapModule needs its snapModuleInfo %s in the same mod", b->files[i].path,
                     where ? where : info ? info : "?");
            free(where);
        }
        free(info);
    }

    /* Pointers carry nothing: the caps count the carried files only. */
    b->total_size = 0;
    b->stock_count = 0;
    b->stock_bytes = 0;
    for (i = 0; i < b->file_count; i++) {
        if (b->files[i].stock) { b->stock_count++; b->stock_bytes += b->files[i].size; }
        else b->total_size += b->files[i].size;
    }

    /* Additive mods: the shadows are derived from the files, so the
     * canonical manifest of a mod that listed exactly its replacements keeps
     * its text and hash. */
    mb_derive_shadows(b);

    /* Each md6Def's model is whole: its mesh's skeleton and default clip. */
    for (i = 0; i < b->file_count; i++)
        if (!mb_cooked_material_needs(b, i, root) || (b->files[i].is_decl && !mb_model_needs(b, i, r, root)))
            mb_error(b, "out of memory");

    /* Campaign-only content the served decls need joins the bundle as
     * pointers before the needs are resolved. */
    if (!b->errors) {
        size_t before = b->file_count;
        mb_close_campaign(b, r, root);
        if (b->file_count != before) {
            for (i = 0; i < b->file_count; i++)
                if (b->files[i].closure) {
                    b->stock_count++;
                    b->stock_bytes += b->files[i].size;
                }
            free(own.req);
            own.req = (const char **)malloc(sizeof(char *) * (b->file_count + synth.n));
            own.n = 0;
            if (!own.req) { mb_error(b, "out of memory"); mb_names_free(&synth); mb_scripts_free(&scripts); return; }
            for (i = 0; i < b->file_count; i++) own.req[own.n++] = b->files[i].request;
            for (i = 0; i < synth.n; i++) own.req[own.n++] = synth.v[i];
            qsort(own.req, own.n, sizeof(char *), mb_req_cmp);
        }
    }
    if (synth.n && own.n == b->file_count) {
        const char **grown = (const char **)realloc((void *)own.req, sizeof(char *) * (b->file_count + synth.n));
        if (!grown) { mb_error(b, "out of memory"); mb_names_free(&synth); mb_scripts_free(&scripts); free(own.req); return; }
        own.req = grown;
        for (i = 0; i < synth.n; i++) own.req[own.n++] = synth.v[i];
        qsort(own.req, own.n, sizeof(char *), mb_req_cmp);
    }

    /* Needs: own files, then installed bundles, then the game. */
    for (i = 0; i < b->file_count; i++) {
        sh_mb_file *f = &b->files[i];
        mb_twin twin;
        memset(&twin, 0, sizeof twin);
        for (k = 0; k < f->need_count; k++) {
            int got = mb_resolve_one(b, &own, r, &f->needs[k]);
            const char *also;
            b->needs.total++;
            if (got == 1) continue;
            b->needs.unresolved++;
            if (got == 0 && f->shadowed && f->needs[k].name && b->id[0] && !_strnicmp(f->needs[k].name, "mods/", 5) &&
                !_strnicmp(f->needs[k].name + 5, b->id, strlen(b->id)) && f->needs[k].name[5 + strlen(b->id)] == '/')
                mb_names_add(&absent_own, f->needs[k].name);
            /* Game text brought along for completeness: what it names and no
             * archive holds, the game already plays without. */
            if (f->closure) continue;
            /* Stock materials name virtual-texture source images that have no
             * standalone image resource, so an unresolved image is reported,
             * not refused. */
            if (strcmp(f->needs[k].type, "image") == 0)
                mb_warn(b, "%s needs image %s, which resolves to nothing", f->path, f->needs[k].name);
            /* A shadow replaces a stock file whose own text may name content the game ships without (the
             * stock hands model names six animations no archive holds); the engine already tolerates those
             * names, so a replacement that keeps them is reported, not refused. */
            else if (f->shadowed && got == 0)
                mb_warn(b, "%s needs %s %s, which resolves to nothing (a replaced stock file: reported, not refused)",
                        f->path, f->needs[k].type, f->needs[k].name);
            /* The game's own text of the decl this file is a copy of names the same missing resource (stock
             * md6Defs keep event and alias blocks of clips no archive holds): the engine tolerates it, so
             * the copy is reported, not refused. A need only the mod introduces stays an error. */
            else if (got == 0 && (also = mb_stock_names_too(&twin, f, &f->needs[k])) != NULL)
                mb_warn(b, "%s names %s %s, which no archive holds; the game's own %s names it too", f->path,
                        f->needs[k].type, f->needs[k].name, also);
            /* An animWeb clip no archive holds is reported, not refused (the
             * engine tolerates it). */
            else if (got == 0 && f->ptype && strcmp(f->ptype, "animWeb") == 0 && strcmp(f->needs[k].type, "anim") == 0)
                mb_warn(b, "%s names anim %s, which no archive holds (an animWeb clip: reported, not refused)", f->path,
                        f->needs[k].name);
            /* A clip a animation_events md6Def gives rows to and the mod does not carry: those rows never
             * play, and the mod still builds (clip_events.h). */
            else if (got == 0 && f->ptype && !strcmp(f->ptype, "md6Def") && !strcmp(f->needs[k].type, "anim") &&
                     mb_ce_listed(b, f->pname))
                mb_warn(b, "mod.json animation_events: \"%s\" adds rows to \"%s\", which this mod does not carry, so those "
                        "rows never play. Check the clip's name, or add the clip to the mod.", f->pname,
                        f->needs[k].name);
            /* Effects, particles, ribbons and movies likewise. */
            else if (got == 0 && (!strcmp(f->needs[k].type, "particle") || !strcmp(f->needs[k].type, "ribbon") ||
                                  !strcmp(f->needs[k].type, "swf") ||
                                  (f->ptype && (!strcmp(f->ptype, "fx") || !strcmp(f->ptype, "particle") ||
                                                !strcmp(f->ptype, "ribbon")))))
                mb_warn(b, "%s names %s %s, which no archive holds (an effect's or a movie's reference: reported, not "
                        "refused)", f->path, f->needs[k].type, f->needs[k].name);
            else if (got < 0)
                mb_error(b, "%s needs %s %s, which this mod does not include, and Snapmap+ could not read the game's "
                         "files to look for it; start DOOM normally and press Refresh",
                         f->path, f->needs[k].type, f->needs[k].name);
            else
                mb_error(b, "%s needs %s %s, which resolves to nothing", f->path, f->needs[k].type, f->needs[k].name);
        }
        mb_twin_reset(&twin);
    }
    mb_warn_native_same(b);
    mb_scripts_finish(b, &own, &scripts);
    mb_scripts_free(&scripts);
    mb_classify_all(b);
    mb_derive_edits(b, root, &absent_own);
    mb_names_free(&absent_own);
    mb_names_free(&synth);
    mb_registries(b, root);
    mb_report(b);
    free(own.req);
    if (!b->errors) mb_check_renderprogs(b, root);
}

/* ------------------------------------------------------------ manifest ---- */

static void mb_key(mb_buf *o, int *first, const char *key)
{
    if (!*first) mb_put(o, ",", 1);
    *first = 0;
    mb_put_jcstr(o, key);
    mb_put(o, ":", 1);
}

/* Keys in byte order: author bundle extra files format homepage id name requirements shadows; file keys:
 * blob needs path provides request size, or for a stock pointer needs path provides request stock{sha256
 * source}. "bundle" (the hash itself) only in the manifest form a reader checks. */
/* One file element of the canonical manifest's "files" array. */
static void mb_emit_file(mb_buf *o, const sh_mb_file *f)
{
    size_t k;
    if (f->stock) mb_puts(o, "{\"needs\":[");
    else {
        mb_puts(o, "{\"blob\":");
        mb_put_jcstr(o, f->blob);
        mb_puts(o, ",\"needs\":[");
    }
    for (k = 0; k < f->need_count; k++) {
        if (k) mb_put(o, ",", 1);
        mb_puts(o, "{\"name\":");
        mb_put_jcstr(o, f->needs[k].name);
        mb_puts(o, ",\"type\":");
        mb_put_jcstr(o, f->needs[k].type);
        mb_put(o, "}", 1);
    }
    mb_puts(o, "],\"path\":");
    mb_put_jcstr(o, f->path);
    mb_puts(o, ",\"provides\":{\"name\":");
    mb_put_jcstr(o, f->pname ? f->pname : "");
    mb_puts(o, ",\"type\":");
    mb_put_jcstr(o, f->ptype ? f->ptype : "");
    mb_puts(o, "},\"request\":");
    mb_put_jcstr(o, f->request);
    if (f->stock) {
        mb_puts(o, ",\"stock\":{\"sha256\":");
        mb_put_jcstr(o, f->blob);
        mb_puts(o, ",\"source\":");
        mb_put_jcstr(o, f->stock_source ? f->stock_source : "");
        mb_put(o, "}", 1);
    } else {
        mb_puts(o, ",\"size\":");
        mb_put_u64(o, f->size);
    }
    mb_put(o, "}", 1);
}

static char *mb_emit(const sh_mb_bundle *b, int with_bundle, size_t *out_len)
{
    mb_buf o = {0};
    int first = 1;
    size_t i;
    mb_put(&o, "{", 1);
    if (b->author) { mb_key(&o, &first, "author"); mb_put_jcstr(&o, b->author); }
    if (with_bundle) { mb_key(&o, &first, "bundle"); mb_put_jcstr(&o, b->hash); }
    if (b->extra) { mb_key(&o, &first, "extra"); mb_puts(&o, b->extra); }
    mb_key(&o, &first, "files");
    mb_put(&o, "[", 1);
    for (i = 0; i < b->file_count; i++) {
        if (i) mb_put(&o, ",", 1);
        mb_emit_file(&o, &b->files[i]);
    }
    mb_put(&o, "]", 1);
    mb_key(&o, &first, "format");
    mb_puts(&o, "2");
    if (b->homepage) { mb_key(&o, &first, "homepage"); mb_put_jcstr(&o, b->homepage); }
    mb_key(&o, &first, "id");
    mb_put_jcstr(&o, b->id);
    mb_key(&o, &first, "name");
    mb_put_jcstr(&o, b->name ? b->name : "");
    if (b->requirements) { mb_key(&o, &first, "requirements"); mb_puts(&o, b->requirements); }
    if (b->shadow_count) {
        mb_key(&o, &first, "shadows");
        mb_put(&o, "[", 1);
        for (i = 0; i < b->shadow_count; i++) {
            if (i) mb_put(&o, ",", 1);
            mb_put_jcstr(&o, b->shadows[i]);
        }
        mb_put(&o, "]", 1);
    }
    mb_put(&o, "}", 1);
    if (o.oom) { free(o.p); return NULL; }
    if (out_len) *out_len = o.n;
    return o.p;
}

static void mb_finish(sh_mb_bundle *b)
{
    free(b->canonical);
    b->canonical = mb_emit(b, 0, &b->canonical_len);
    if (!b->canonical) { mb_error(b, "out of memory"); return; }
    sh_mb_sha256_hex(b->canonical, b->canonical_len, b->hash);
}

/* Write through a temporary file and replace atomically. */
static int mb_write_wfile(const wchar_t *path, const void *data, size_t len)
{
    size_t n = wcslen(path);
    wchar_t *tmp = (wchar_t *)malloc(sizeof(wchar_t) * (n + 16));
    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD put = 0, err = 0;
    int ok = 0, attempt;
    if (!tmp) return 0;
    _snwprintf_s(tmp, n + 16, _TRUNCATE, L"%s.tmp%lu", path, GetCurrentProcessId());
    /* A virus scanner, the indexer or a reader holds the file open for a moment after it is written or read,
     * and the replace then fails with a sharing or access error. mb_record_read waits those out; the write
     * waits them out the same way. */
    for (attempt = 0; attempt < 20; attempt++) {
        SetLastError(ERROR_SUCCESS);
        h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            put = 0;
            ok = WriteFile(h, data, (DWORD)len, &put, NULL) && put == (DWORD)len && FlushFileBuffers(h);
            CloseHandle(h);
            ok = ok && MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            if (ok) break;
            err = GetLastError();
            DeleteFileW(tmp);
        } else err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED && err != ERROR_LOCK_VIOLATION) break;
        Sleep(50);
    }
    if (!ok) SetLastError(err);
    free(tmp);
    return ok;
}


/* ---------------------------------------------------------------- load ---- */

static int mb_is_hex64(const mbj *v)
{
    size_t i;
    if (!v || v->t != MBJ_STR || v->n != SH_MB_HASH_HEX) return 0;
    for (i = 0; i < SH_MB_HASH_HEX; i++)
        if (!((v->s[i] >= '0' && v->s[i] <= '9') || (v->s[i] >= 'a' && v->s[i] <= 'f'))) return 0;
    return 1;
}

static int mb_only_keys(const mbj *o, const char *const *keys)
{
    size_t i;
    for (i = 0; i < o->count; i++) {
        int k, hit = 0;
        for (k = 0; keys[k]; k++)
            if (strlen(keys[k]) == o->klen[i] && memcmp(keys[k], o->keys[i], o->klen[i]) == 0) hit = 1;
        if (!hit) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------ mod.json ---- */

#define MB_BLOCK_EDITED "This mod's saved build is damaged; press Refresh in the Mods tab to build it again"

static long long mb_now(void)
{
    FILETIME ft;
    ULARGE_INTEGER u;
    GetSystemTimeAsFileTime(&ft);
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return (long long)((u.QuadPart - 116444736000000000ull) / 10000000ull);
}

/* One entry of the product block's "files" (pointer 0) or "stock" (pointer 1) list.
 * Every refusal of the product's own section is MB_BLOCK_EDITED: the next
 * scan builds the folder again and writes the section anew. */
#ifdef SH_MB_EARLIER_ASSETS
static int mb_reading_earlier_assets;
#endif

static int mb_load_block_file(sh_mb_bundle *b, const mbj *e, size_t index, int pointer)
{
    static const char *const keys[] = { "needs", "path", "provides", "sha256", "size", NULL };
    static const char *const pkeys[] = { "closure", "needs", "path", "provides", "sha256", "source", NULL };
    const char *list = pointer ? "stock" : "files";
    const mbj *sha, *needs, *path, *prov, *size, *src, *closure, *pt, *pn;
    char type[SH_MB_TYPE_CAP], *name = NULL, *expect;
    sh_mb_file *f;
    size_t k;
    unsigned long long sz = 0;
    if (e->t != MBJ_OBJ || !mb_only_keys(e, pointer ? pkeys : keys)) {
        mb_error(b, MB_BLOCK_EDITED);
        return 0;
    }
    sha = mbj_get(e, "sha256");
    needs = mbj_get(e, "needs");
    path = mbj_get(e, "path");
    prov = mbj_get(e, "provides");
    size = mbj_get(e, "size");
    src = mbj_get(e, "source");
    closure = mbj_get(e, "closure");
    if (!sha || !needs || !path || !prov || (pointer ? !src : !size)) {
        mb_error(b, MB_BLOCK_EDITED);
        return 0;
    }
    if (path->t != MBJ_STR || strlen(path->s) != path->n) {
        mb_error(b, MB_BLOCK_EDITED);
        return 0;
    }
    /* the engine request the folder's path stands for (modauthor.h) */
    expect = NULL;
#ifdef SH_MB_EARLIER_ASSETS
    if (mb_reading_earlier_assets) {
        if (!mb_starts(path->s, "assets/") || !(expect = mb_strdup(path->s + 7))) { mb_error(b, MB_BLOCK_EDITED); return 0; }
    } else
#endif
    if (!sh_ma_request(b->id, path->s, &expect, NULL)) { mb_error(b, MB_BLOCK_EDITED); return 0; }
    if (!sh_mb_check_request(expect, NULL)) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
    if (!pointer && !sh_mb_extension_allowed(expect)) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
    pt = prov->t == MBJ_OBJ ? mbj_get(prov, "type") : NULL;
    pn = prov->t == MBJ_OBJ ? mbj_get(prov, "name") : NULL;
    if (!sh_mb_logical_name(expect, type, &name) || !pt || !pn || prov->count != 2 ||
        pt->t != MBJ_STR || pn->t != MBJ_STR || strcmp(pt->s, type) != 0 || strcmp(pn->s, name) != 0) {
        mb_error(b, MB_BLOCK_EDITED);
        free(name);
        free(expect);
        return 0;
    }
    free(name);
    name = NULL;
    if (!mb_is_hex64(sha)) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
    if (pointer) {
        char *lower;
        int same;
        if (src->t != MBJ_STR || strlen(src->s) != src->n || !sh_mb_check_source(src->s, NULL)) {
            mb_error(b, MB_BLOCK_EDITED);
            free(expect);
            return 0;
        }
        lower = mb_path_dup(src->s, src->n);
        same = lower && strcmp(lower, src->s) == 0;
        free(lower);
        if (!same) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
        if (closure && closure->t != MBJ_BOOL) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
    } else if (size->t != MBJ_NUM || !mb_plain_integer(size->s, size->n) || size->s[0] == '-' ||
               (sz = _strtoui64(size->s, NULL, 10)) == 0) {
        mb_error(b, MB_BLOCK_EDITED);
        free(expect);
        return 0;
    }
    if (needs->t != MBJ_ARR) { mb_error(b, MB_BLOCK_EDITED); free(expect); return 0; }
    f = mb_add_file(b);
    if (!f) { mb_error(b, "out of memory"); free(expect); return 0; }
    f->path = mb_strdup(path->s);
    f->request = expect;
    memcpy(f->blob, sha->s, SH_MB_HASH_HEX + 1);
    f->size = sz;
    f->ptype = mb_strdup(type);
    f->pname = mb_strdup(pn->s);
    f->is_decl = mb_starts(expect, "generated/decls/");
    f->is_module = strcmp(type, "snapModule") == 0;
    if (pointer) {
        f->stock = 1;
        f->stock_source = mb_strdup(src->s);
        f->closure = closure && closure->b;
        f->absent = f->closure;   /* derived each build, never a file in the folder */
        b->stock_count++;
        if (!f->stock_source) { mb_error(b, "out of memory"); return 0; }
    }
    b->total_size += sz;
    for (k = 0; k < needs->count; k++) {
        const mbj *n = needs->items[k], *nt = mbj_get(n, "type"), *nn = mbj_get(n, "name");
        if (n->t != MBJ_OBJ || n->count != 2 || !nt || !nn || nt->t != MBJ_STR || nn->t != MBJ_STR ||
            !nt->n || !nn->n || strlen(nn->s) != nn->n || strlen(nt->s) != nt->n) {
            mb_error(b, MB_BLOCK_EDITED);
            return 0;
        }
        if (f->need_count) {
            sh_mb_need probe;
            probe.type = nt->s;
            probe.name = nn->s;
            if (mb_need_cmp(&f->needs[f->need_count - 1], &probe) >= 0) {
                mb_error(b, MB_BLOCK_EDITED);
                return 0;
            }
        }
        if (!mb_add_need(f, nt->s, nn->s, nn->n)) { mb_error(b, "out of memory"); return 0; }
    }
    if (!f->path || !f->ptype || !f->pname) { mb_error(b, "out of memory"); return 0; }
    return 1;
}

/* The block's "units_of" (a composition's unit hashes) into the bundle; 1, or 0 when it is not a list of hashes
 * (or memory runs out). */
static int mb_units_of_read(sh_mb_bundle *out, const mbj *block)
{
    const mbj *v = block ? mbj_get(block, "units_of") : NULL;
    size_t i;
    if (!v) return 1;
    if (v->t != MBJ_ARR) return 0;
    for (i = 0; i < out->units_of_count; i++) free(out->units_of[i]);
    free(out->units_of);
    out->units_of = NULL;
    out->units_of_count = 0;
    if (!v->count) return 1;
    if (!(out->units_of = (char **)calloc(v->count, sizeof *out->units_of))) return 0;
    for (i = 0; i < v->count; i++) {
        if (!mb_is_hex64(v->items[i]) || !(out->units_of[i] = mb_strndup(v->items[i]->s, v->items[i]->n))) return 0;
        out->units_of_count++;
    }
    return 1;
}

static const char *mb_identity(const mbj *block)
{
    const mbj *format = mbj_get(block, "format"), *salt = mbj_get(block, "salt");
    if (!format || format->t != MBJ_NUM || strcmp(format->s, "2") || !salt || salt->t != MBJ_STR ||
        !sh_salt_valid(salt->s, salt->n)) return NULL;
    return salt->s;
}

/* Read a mod's own build directory without following links out of its folder. */
static wchar_t *mb_manifest_path(const wchar_t *folder, int create)
{
    wchar_t *dir = mb_wjoin(folder, L".build"), *path = NULL;
    DWORD attr;
    if (!dir) return NULL;
    if (create && !CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) goto done;
    attr = GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT))
        goto done;
    path = mb_wjoin(dir, L"manifest.json");
    attr = path ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        free(path);
        path = NULL;
    }
done:
    free(dir);
    return path;
}

static char *mb_manifest_bytes(const wchar_t *root, size_t *len)
{
    wchar_t *path = root ? mb_manifest_path(root, 0) : NULL;
    char *text = path ? (char *)mb_read_wfile(path, MB_ANY_SIZE, len) : NULL;
    free(path);
    return text;
}

char *sh_mb_read_manifest_file(const char *folder, size_t *len)
{
    wchar_t *root = folder ? sh_mb_wpath(folder) : NULL;
    char *text;
    if (len) *len = 0;
    text = mb_manifest_bytes(root, len);
    free(root);
    return text;
}

#include "editor_ids.h"
#include "editor_panel_schema.h"
#include "modbundle_editor.inc"
#include "modbundle_tiles.inc"

static mbj *mb_read_manifest(const wchar_t *root, const char *salt)
{
    size_t len = 0;
    char *text = salt ? mb_manifest_bytes(root, &len) : NULL;
    mbj *doc = text ? mbj_parse(text, len, NULL) : NULL;
    const char *id = mb_identity(doc);
    free(text);
    if (!id || strcmp(id, salt)) { mbj_free(doc); return NULL; }
    return doc;
}

static int mb_load_root(sh_mb_bundle *out, const mbj *root, const mbj *block, int unbuilt)
{
    static const char *const bkeys[] = { "build", "built", "campaign_cvars", "cause", "classes", "edits", "editor", "files", "format",
                                         "registries", "rules", "salt", "scripts", "shadows", "spelled", "stock", "tree",
                                         "units_of", "warnings", NULL };
    const mbj *v, *files, *stock, *bundle, *sh;
    size_t i;
    if (root->t != MBJ_OBJ) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    if (!block || block->t != MBJ_OBJ) {
        mb_error(out, "This mod has not been built yet; press Refresh in the Mods tab");
        return 0;
    }
    v = mbj_get(block, "format");
    if (!v || v->t != MBJ_NUM || strcmp(v->s, "2") != 0) {
        mb_error(out, SH_MB_EARLIER);
        return 0;
    }
    v = mbj_get(block, "salt");
    if (!v || v->t != MBJ_STR || !sh_salt_valid(v->s, v->n)) {
        mb_error(out, "The part of mod.json that Snapmap+ writes (\"" SH_MB_BLOCK_KEY "\") is damaged, so this mod cannot be told apart; put back mod.json from a backup, or make the mod again with New mod");
        return 0;
    }
    memcpy(out->id, v->s, SH_SALT_LEN);
    out->id[SH_SALT_LEN] = 0;
    if (unbuilt) { mb_error(out, "not built yet"); return 0; }
    if (!mb_only_keys(block, bkeys)) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    v = mbj_get(block, "built");
    if (v && (v->t != MBJ_NUM || !mb_plain_integer(v->s, v->n) || v->s[0] == '-')) {
        mb_error(out, MB_BLOCK_EDITED);
        return 0;
    }
    out->built = v ? _strtoi64(v->s, NULL, 10) : 0;
    v = mbj_get(block, "rules");
    if (v && (v->t != MBJ_NUM || !mb_plain_integer(v->s, v->n) || v->s[0] == '-')) {
        mb_error(out, MB_BLOCK_EDITED);
        return 0;
    }
    out->rules = v ? atoi(v->s) : 0;
    v = mbj_get(block, "tree");
    if (v && !mb_is_hex64(v)) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    if (v) memcpy(out->tree, v->s, SH_MB_HASH_HEX + 1);
    v = mbj_get(block, "cause");
    if (v && v->t != MBJ_STR) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    if (v && !sh_mb_set_state_cause(out, v->s)) { mb_error(out, "out of memory"); return 0; }
    out->validated = v == NULL;
    bundle = mbj_get(block, "build");
    if (!bundle) {
        if (out->state_cause && out->state_cause[0]) mb_error(out, "not built: %s", out->state_cause);
        else mb_error(out, "not built yet");
        return 0;
    }
    if (!mb_is_hex64(bundle)) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    if (!mb_descriptor_root(out, root, block, 0)) return 0;
    v = mbj_get(block, "spelled");
    if (v && (v->t != MBJ_STR || !sh_salt_valid(v->s, v->n))) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    if (v) { memcpy(out->spelled, v->s, SH_SALT_LEN); out->spelled[SH_SALT_LEN] = 0; }
    if (!mb_units_of_read(out, block)) { mb_error(out, MB_BLOCK_EDITED); return 0; }
    v = mbj_get(block, "registries");
    if (v) {
        mb_buf rb = {0};
        if (v->t != MBJ_OBJ || !mbj_canon(v, &rb, NULL)) {
            free(rb.p);
            mb_error(out, MB_BLOCK_EDITED);
            return 0;
        }
        out->registries = rb.p;
    }
    v = mbj_get(block, "edits");
    if (v) {
        mb_buf eb = {0};
        if (v->t != MBJ_ARR || !mbj_canon(v, &eb, NULL)) {
            free(eb.p);
            mb_error(out, MB_BLOCK_EDITED);
            return 0;
        }
        out->edits = eb.p;
        out->edit_files = (unsigned)v->count;
    }
    v = mbj_get(block, "scripts");
    if (v) {
        mb_buf sb = {0};
        if (v->t != MBJ_OBJ || !mbj_canon(v, &sb, NULL)) {
            free(sb.p);
            mb_error(out, MB_BLOCK_EDITED);
            return 0;
        }
        out->scripts = sb.p;
    }
    sh = mbj_get(block, "shadows");
    if (sh) {
        if (!mb_set_shadows(out, sh)) return 0;
        for (i = 1; i < out->shadow_count; i++)
            if (strcmp(out->shadows[i - 1], out->shadows[i]) >= 0) {
                mb_error(out, MB_BLOCK_EDITED);
                return 0;
            }
    }
    files = mbj_get(block, "files");
    stock = mbj_get(block, "stock");
    if ((files && files->t != MBJ_ARR) || (stock && stock->t != MBJ_ARR)) {
        mb_error(out, MB_BLOCK_EDITED);
        return 0;
    }
    for (i = 0; files && i < files->count; i++) if (!mb_load_block_file(out, files->items[i], i, 0)) return 0;
    for (i = 0; stock && i < stock->count; i++) if (!mb_load_block_file(out, stock->items[i], i, 1)) return 0;
    qsort(out->files, out->file_count, sizeof(sh_mb_file), mb_file_cmp);
    for (i = 1; i < out->file_count; i++) {
        if (strcmp(out->files[i - 1].path, out->files[i].path) == 0) {
            mb_error(out, MB_BLOCK_EDITED);
            return 0;
        }
    }
    switch (mb_requests_repeat(out)) {
    case 0: break;
    case 1: mb_error(out, MB_BLOCK_EDITED); return 0;
    default: mb_error(out, "out of memory"); return 0;
    }
    for (i = 0; i < out->file_count; i++) {
        out->files[i].shadowed = mb_is_shadow(out, out->files[i].request);
        if (!out->files[i].stock && sh_mb_script_request(out->files[i].request, NULL, NULL) > 0) out->script_files++;
    }
    mb_classify_all(out);
    mb_mark_edited(out);
    if (out->rules < 17 && mb_missing_legacy_cvars(out)) {
        /* An older bundle's hash includes settings its author file could omit. */
        char *old = sh_textf("{\"requirements\":%s}", out->requirements ? out->requirements : "{}");
        size_t n = 0;
        char *completed = old ? mb_campaign_source(old, strlen(old), &n) : NULL;
        out->legacy_cvars = mb_read_completed_requirements(out, completed, n);
        free(completed);
        free(old);
    }
    mb_finish(out);
    if (!out->errors && strcmp(out->hash, bundle->s) != 0)
        mb_error(out, "mod.json was edited after its last build; press Refresh in the Mods tab to build it again");
    return out->errors == 0;
}

#ifdef SH_MB_EARLIER_ASSETS
/* Called only in the installer helper's single-threaded verification process. */
int sh_mb_verify_earlier_assets_text(const char *text, size_t len, const char *hash)
{
    mbj *root = mbj_parse(text, len, NULL);
    sh_mb_bundle b = {0};
    int ok;
    if (!root) return 0;
    mb_reading_earlier_assets = 1;
    ok = mb_load_root(&b, root, mbj_get(root, SH_MB_BLOCK_KEY), 0) && b.validated && !strcmp(b.hash, hash);
    mb_reading_earlier_assets = 0;
    sh_mb_free(&b);
    mbj_free(root);
    return ok;
}
#endif

static int mb_load_modjson(const char *text, size_t len, sh_mb_bundle *out, const wchar_t *folder)
{
    char *cause = NULL;
    mbj *root;
    int ok;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!text) { mb_error(out, "cannot read mod.json"); return 0; }
    root = mbj_parse(text, len, &cause);
    if (!root) { mb_error(out, "mod.json: %s", cause ? cause : "out of memory"); free(cause); return 0; }
    if (!mb_cvar_ownership(mbj_get(root, SH_MB_BLOCK_KEY), &out->campaign_cvars)) {
        mbj_free(root); mb_error(out, "mod.json has invalid campaign CVar ownership"); return 0;
    }
    {
        /* The author's part read as the engine names it (modauthor.h), as the build read it. */
        const mbj *block = mbj_get(root, SH_MB_BLOCK_KEY), *salt = block ? mbj_get(block, "salt") : NULL;
        if (salt && salt->t == MBJ_STR && sh_salt_valid(salt->s, salt->n)) {
            char id[SH_SALT_LEN + 1], *engine;
            size_t en = 0;
            mbj *again;
            memcpy(id, salt->s, SH_SALT_LEN);
            id[SH_SALT_LEN] = 0;
            if (!sh_ma_string_keys(text, len, sh_strkey_is_edit, &out->own_keys, &out->own_key_count)) {
                mbj_free(root);
                mb_error(out, "out of memory");
                return 0;
            }
            engine = sh_ma_json(id, text, len, sh_strkey_is_edit, &en);
            if (engine && (again = mbj_parse(engine, en, NULL)) != NULL) { mbj_free(root); root = again; }
            free(engine);
        }
    }
    {
        const mbj *identity = mbj_get(root, SH_MB_BLOCK_KEY);
        mbj *manifest = folder ? mb_read_manifest(folder, mb_identity(identity)) : NULL;
        ok = mb_load_root(out, root, manifest ? manifest : identity, folder && !manifest);
        mbj_free(manifest);
    }
    mbj_free(root);
    return ok;
}

int sh_mb_load_text(const char *text, size_t len, sh_mb_bundle *out)
{
    return mb_load_modjson(text, len, out, NULL);
}

int sh_mb_load(const char *path, sh_mb_bundle *out)
{
    size_t len = 0;
    wchar_t *full = path ? sh_mb_wpath(path) : NULL, *leaf = full ? wcsrchr(full, L'\\') : NULL;
    char *text = full ? (char *)mb_read_wfile(full, MB_ANY_SIZE, &len) : NULL;
    int source = leaf && !_wcsicmp(leaf + 1, L"mod.json"), assembled = 0, ok;
    if (source) {
        if (leaf > full && leaf[-1] == L':') leaf[1] = 0;
        else *leaf = 0;
    }
    if (source && text) {
        char *reason = NULL, *effective = mb_editor_source(full, text, len, &len, &reason);
        if (reason) {
            if (out) { memset(out, 0, sizeof *out); mb_error(out, "%s", reason); }
            free(reason); free(text); free(full); return 0;
        }
        if (effective) { free(text); text = effective; assembled = 1; }
    }
    ok = mb_load_modjson(text, len, out, source ? full : NULL);
    if (ok && assembled) { out->unit_source = text; text = NULL; }
    free(text);
    free(full);
    return ok;
}

int sh_mb_load_folder(const char *folder, sh_mb_bundle *out)
{
    char *path = folder ? sh_textf("%s\\mod.json", folder) : NULL;
    int ok = sh_mb_load(path, out);
    free(path);
    return ok;
}

/* ----------------------------------------------------------- splicing ---- */

typedef struct mb_member { size_t key_at, key_end, value_at, value_end; } mb_member;

static size_t mb_skip_ws(const char *t, size_t n, size_t i)
{
    while (i < n && (t[i] == ' ' || t[i] == '\t' || t[i] == '\r' || t[i] == '\n')) i++;
    return i;
}

/* Index after the string starting at t[i] == '"', or 0. */
static size_t mb_skip_string(const char *t, size_t n, size_t i)
{
    for (i++; i < n; i++) {
        if (t[i] == '\\') { i++; continue; }
        if (t[i] == '"') return i + 1;
    }
    return 0;
}

/* Index after the value starting at t[i], or 0. */
static size_t mb_skip_value(const char *t, size_t n, size_t i)
{
    int depth = 0;
    if (i >= n) return 0;
    if (t[i] == '"') return mb_skip_string(t, n, i);
    if (t[i] != '{' && t[i] != '[') {
        while (i < n && !strchr(",}] \t\r\n", t[i])) i++;
        return i;
    }
    while (i < n) {
        if (t[i] == '"') { i = mb_skip_string(t, n, i); if (!i) return 0; continue; }
        if (t[i] == '{' || t[i] == '[') depth++;
        else if ((t[i] == '}' || t[i] == ']') && --depth == 0) return i + 1;
        i++;
    }
    return 0;
}

/* The top-level members of a JSON object text (malloc'd array, *count of
 * them); *open is the index of the object's '{'. NULL when the text is not
 * an object. */
static mb_member *mb_members(const char *t, size_t n, size_t *count, size_t *open)
{
    size_t i = 0, cap = 16;
    mb_member *m = (mb_member *)malloc(sizeof *m * cap);
    *count = 0;
    if (!m) return NULL;
    if (n >= 3 && (unsigned char)t[0] == 0xEF && (unsigned char)t[1] == 0xBB && (unsigned char)t[2] == 0xBF) i = 3;
    i = mb_skip_ws(t, n, i);
    if (i >= n || t[i] != '{') { free(m); return NULL; }
    *open = i;
    i = mb_skip_ws(t, n, i + 1);
    if (i < n && t[i] == '}') return m;
    for (;;) {
        mb_member one;
        if (i >= n || t[i] != '"') break;
        one.key_at = i;
        one.key_end = mb_skip_string(t, n, i);
        if (!one.key_end) break;
        i = mb_skip_ws(t, n, one.key_end);
        if (i >= n || t[i] != ':') break;
        one.value_at = mb_skip_ws(t, n, i + 1);
        one.value_end = mb_skip_value(t, n, one.value_at);
        if (!one.value_end) break;
        if (*count == cap) {
            mb_member *grown = (mb_member *)realloc(m, sizeof *m * cap * 2);
            if (!grown) break;
            m = grown;
            cap *= 2;
        }
        m[(*count)++] = one;
        i = mb_skip_ws(t, n, one.value_end);
        if (i < n && t[i] == ',') { i = mb_skip_ws(t, n, i + 1); continue; }
        if (i < n && t[i] == '}') return m;
        break;
    }
    free(m);
    return NULL;
}

static int mb_member_is(const char *t, const mb_member *m, const char *key)
{
    size_t k = strlen(key);
    return m->key_end - m->key_at == k + 2 && memcmp(t + m->key_at + 1, key, k) == 0;
}

/* Edit only one requirements.cvars entry. Other tokens, including commands, keep their original bytes. */
static char *mb_edit_campaign_cvar(const char *text, size_t len, const char *name, const char *value, size_t *written)
{
    const char *keys[] = { "requirements", "cvars", name };
    size_t base = 0, span = len, count, open, i, at, tail, cut_from = 0, cut_to = 0;
    mb_member *members;
    mb_buf out = {0};
    int level, j;
    for (level = 0; level < 3; level++) {
        const char *obj = text + base;
        members = mb_members(obj, span, &count, &open);
        if (!members) return NULL;
        for (i = 0; i < count; i++) {
            const mb_member *m = &members[i];
            mbj *key;
            int match;
            if (mb_member_is(obj, m, keys[level])) break;
            if (level != 2 && !memchr(obj + m->key_at, '\\', m->key_end - m->key_at)) continue;
            key = mbj_parse(obj + m->key_at, m->key_end - m->key_at, NULL);
            if (!key) { free(members); return NULL; }
            match = key->n == strlen(keys[level]) && (level == 2
                ? mb_ieq_n(key->s, key->n, name) : !memcmp(key->s, keys[level], key->n));
            mbj_free(key);
            if (match) break;
        }
        if (!value && i != count && (!level || count > 1)) {
            /* Remove the outermost object made empty by deleting this setting. */
            cut_from = base + (i ? members[i - 1].value_end : members[i].key_at);
            cut_to = base + (!i && count > 1 ? members[1].key_at : members[i].value_end);
        }
        if (i == count) {
            size_t indent;
            if (!value) { free(members); *written = len; return mb_strndup(text, len); }
            at = count ? members[count - 1].value_end : open + 1;
            mb_put(&out, text, base + at);
            if (count) mb_puts(&out, ",");
            if (count && memchr(obj + open, '\n', members[0].key_at - open)) {
                indent = members[0].key_at;
                while (indent > open && (obj[indent - 1] == ' ' || obj[indent - 1] == '\t')) indent--;
                mb_puts(&out, strstr(text, "\r\n") ? "\r\n" : "\n");
                mb_put(&out, obj + indent, members[0].key_at - indent);
            } else mb_puts(&out, " ");
            for (j = level; j < 3; j++) {
                mb_put_jcstr(&out, keys[j]);
                mb_puts(&out, j == 2 ? ": " : ": { ");
            }
            mb_puts(&out, value);
            for (j = level; j < 2; j++) mb_puts(&out, " }");
            tail = base + at;
        } else if (level == 2) {
            mb_member m = members[i];
            if (value) {
                mb_put(&out, text, base + m.key_at);
                mb_put_jcstr(&out, name);
                mb_put(&out, obj + m.key_end, m.value_at - m.key_end);
                mb_puts(&out, value);
                tail = base + m.value_end;
            } else {
                mb_put(&out, text, cut_from);
                tail = cut_to;
            }
        } else {
            span = members[i].value_end - members[i].value_at;
            base += members[i].value_at;
            free(members);
            continue;
        }
        free(members);
        mb_put(&out, text + tail, len - tail);
        if (out.oom) { free(out.p); return NULL; }
        *written = out.n;
        return out.p;
    }
    return NULL;
}

static char *mb_campaign_source(const char *text, size_t len, size_t *written)
{
    char *one = mb_edit_campaign_cvar(text, len, mb_campaign_cvars[0], "\"0\"", &len);
    char *both = one ? mb_edit_campaign_cvar(one, len, mb_campaign_cvars[1], "\"0\"", written) : NULL;
    free(one);
    return both;
}

static int mb_source_update(const sh_mb_bundle *b, const char *text, size_t size,
                            char **update, size_t *len, char **cause)
{
    char digest[SH_MB_HASH_HEX + 1];
    *len = size;
    *update = NULL;
    if (!b->updated_source || b->errors) return 1;
    if (!strcmp(b->updated_source, text)) return 1;
    sh_mb_sha256_hex(text, size, digest);
    if (strcmp(digest, b->cvar_source_hash))
        return mb_cause(cause, "mod.json changed during the build; press Refresh to build the latest edits");
    *len = strlen(b->updated_source);
    *update = mb_strndup(b->updated_source, *len);
    return *update != NULL || mb_cause(cause, "out of memory");
}

char *sh_mb_author_bytes(const char *t, size_t n, size_t *out_len, int *had_block)
{
    size_t count = 0, open = 0, i, cut_from = 0, cut_to = 0;
    mb_member *m = t ? mb_members(t, n, &count, &open) : NULL;
    char *out;
    if (had_block) *had_block = 0;
    if (!m) return NULL;
    for (i = 0; i < count; i++) {
        if (!mb_member_is(t, &m[i], SH_MB_BLOCK_KEY)) continue;
        if (had_block) *had_block = 1;
        if (i > 0) { cut_from = m[i - 1].value_end; cut_to = m[i].value_end; }
        else if (count > 1) { cut_from = m[0].key_at; cut_to = m[1].key_at; }
        else { cut_from = open + 1; cut_to = m[0].value_end; }
        break;
    }
    free(m);
    out = (char *)malloc(n - (cut_to - cut_from) + 1);
    if (!out) return NULL;
    memcpy(out, t, cut_from);
    memcpy(out + cut_from, t + cut_to, n - cut_to);
    out[n - (cut_to - cut_from)] = 0;
    if (out_len) *out_len = n - (cut_to - cut_from);
    return out;
}

/* Insert ,NL NL "snapmap-plus": <block> after the last member of `own`. The
 * block text is json_pretty output; its lines are indented by two more
 * spaces. NL is CRLF when the author's file uses CRLF. */
static char *mb_splice(const char *own, size_t n, const char *block, size_t *out_len)
{
    size_t count = 0, open = 0, at, i;
    mb_member *m = mb_members(own, n, &count, &open);
    const char *nl;
    mb_buf o = {0};
    size_t bl = strlen(block);
    if (!m) return NULL;
    nl = strstr(own, "\r\n") ? "\r\n" : "\n";
    at = count ? m[count - 1].value_end : open + 1;
    free(m);
    while (bl && (block[bl - 1] == '\n' || block[bl - 1] == '\r')) bl--;
    mb_put(&o, own, at);
    if (count) { mb_puts(&o, ","); mb_puts(&o, nl); }
    mb_puts(&o, nl);
    mb_puts(&o, "  \"" SH_MB_BLOCK_KEY "\": ");
    for (i = 0; i < bl; i++) {
        if (block[i] == '\n') { mb_puts(&o, nl); mb_puts(&o, "  "); }
        else mb_put(&o, &block[i], 1);
    }
    if (!count) mb_puts(&o, nl);
    mb_put(&o, own + at, n - at);
    if (o.oom) { free(o.p); return NULL; }
    if (out_len) *out_len = o.n;
    return o.p;
}

static char *mb_pretty(const char *compact, size_t n)
{
    size_t need = json_pretty(compact, n, NULL, 0);
    char *p;
    if (!need) return NULL;
    p = (char *)malloc(need + 1);
    if (!p) return NULL;
    json_pretty(compact, n, p, need);
    p[need] = 0;
    return p;
}

static char *mb_salt_source(const char *text, size_t n, const char *from, const char *salt,
                            const char *ownership, size_t *out_len)
{
    char *own, *moved = NULL, *block, *out;
    size_t own_len = 0, moved_len = 0, count = 0;
    mb_buf o = {0};
    if (!salt || !sh_salt_valid(salt, strlen(salt))) return NULL;
    own = text ? sh_mb_author_bytes(text, n, &own_len, NULL) : NULL;
    if (!own) return NULL;
    /* The author's own references follow the salt: strings keys, hud decl
     * names, any value naming mods/<from>/. */
    if (from && from[0]) count = sh_mb_rekey_text(own, own_len, from, salt, &moved, &moved_len);
    if (count == (size_t)-1) { free(own); return NULL; }
    if (count && moved) { free(own); own = moved; own_len = moved_len; }
    mb_puts(&o, "{\"format\":2,\"salt\":");
    mb_put_jcstr(&o, salt);
    if (ownership) { mb_puts(&o, ",\"campaign_cvars\":"); mb_puts(&o, ownership); }
    mb_puts(&o, "}");
    block = o.oom ? NULL : mb_pretty(o.p, o.n);
    free(o.p);
    out = block ? mb_splice(own, own_len, block, out_len) : NULL;
    free(own);
    free(block);
    return out;
}

char *sh_mb_salt_modjson(const char *text, size_t n, const char *from, const char *salt, size_t *out_len)
{
    mbj *doc = text ? mbj_parse(text, n, NULL) : NULL;
    char *history = NULL, *result = NULL;
    if (doc && mb_cvar_ownership(mbj_get(doc, SH_MB_BLOCK_KEY), &history))
        result = mb_salt_source(text, n, from, salt, history, out_len);
    free(history);
    mbj_free(doc);
    return result;
}

/* A null entry remembers an insertion. A scalar remembers the author's value while the gate is forced off. */
static int mb_plan_campaign_cvars(sh_mb_bundle *b, const char *text, size_t len, int needed)
{
    mbj *doc = mbj_parse(text, len, NULL);
    const mbj *current = mbj_get(mbj_get(doc, "requirements"), "cvars");
    const mbj *previous = mbj_get(mbj_get(doc, SH_MB_BLOCK_KEY), "campaign_cvars");
    mb_buf history = {0};
    char *edited = NULL;
    size_t size = len;
    int k, changed = 0, ok = 0;
    if (!doc) goto done;
    for (k = 0; k < 2; k++) {
        const char *gate = mb_campaign_cvars[k], *key = gate, *replacement = NULL, *owner_key = NULL;
        size_t pos = mb_cvar_index(current, gate), prior = mb_cvar_index(previous, gate);
        const mbj *value = pos == SIZE_MAX ? NULL : current->items[pos];
        const mbj *original = NULL;
        mb_buf restored = {0};
        int edit = 0;
        int ours = prior != SIZE_MAX && value && !strcmp(current->keys[pos], gate) &&
                   value->t == MBJ_STR && !strcmp(value->s, "0");
        if (ours) {
            original = previous->items[prior];
            key = previous->keys[prior];
            if (needed) owner_key = key;
            else {
                edit = 1;
                if (original->t != MBJ_NULL) {
                    if (!mbj_canon(original, &restored, NULL)) { free(restored.p); goto done; }
                    replacement = restored.p;
                }
            }
        } else if (needed) {
            size_t n;
            char number[32];
            const char *setting = value ? mb_req_value(value, gate, number, sizeof number, &n, NULL) : NULL;
            if (!setting || strcmp(setting, "0") || strcmp(current->keys[pos], gate)) {
                if (setting && strcmp(setting, "0"))
                    mb_warn(b, "Campaign content needs %s set to 0. The build remembers your value.", gate);
                edit = 1;
                replacement = "\"0\"";
                owner_key = value ? current->keys[pos] : gate;
                original = value;
            }
        }
        if (owner_key) {
            mb_puts(&history, history.n ? "," : "{");
            mb_put_jcstr(&history, owner_key);
            mb_puts(&history, ":");
            if (original) {
                if (!mbj_canon(original, &history, NULL)) { free(restored.p); goto done; }
            } else mb_puts(&history, "null");
        }
        if (edit) {
            char *next = mb_edit_campaign_cvar(edited ? edited : text, size, key, replacement, &size);
            free(edited);
            edited = next;
            if (!edited) { free(restored.p); goto done; }
        }
        free(restored.p);
        if (edit || (prior != SIZE_MAX && !ours)) changed = 1;
    }
    if (changed) {
        if (history.n) mb_puts(&history, "}");
        if (history.oom) goto done;
        b->updated_source = mb_salt_source(edited ? edited : text, size, NULL, b->id, history.p, NULL);
        if (!b->updated_source) goto done;
        sh_mb_sha256_hex(text, len, b->cvar_source_hash);
        free(b->campaign_cvars);
        b->campaign_cvars = history.p;
        history.p = NULL;
    }
    ok = 1;
done:
    free(history.p);
    free(edited);
    mbj_free(doc);
    return ok;
}
/* ------------------------------------------- a new mod's strings keys ---- */
/* At every scan that moves a folder's own content under its salt, its strings keys without the "<salt>_"
 * prefix (string edits aside) gain it and their "#str_<key>" references follow (sh_ms_assign_salt). A key is
 * found by a byte-exact walk of the author's text; a new key equal to one the object holds takes "_2", "_3". */


/* Past one JSON value at p (whitespace before it skipped); NULL when it does
 * not read. Only the extent is checked, not the grammar of literals. */
static const char *mb_sk_skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static const char *mb_sk_skip_string(const char *p, const char *end)
{
    if (p >= end || *p != '"') return NULL;
    for (p++; p < end; p++) {
        if (*p == '\\') { p++; continue; }
        if (*p == '"') return p + 1;
    }
    return NULL;
}

static const char *mb_sk_skip_value(const char *p, const char *end, int depth)
{
    p = mb_sk_skip_ws(p, end);
    if (p >= end || depth > 64) return NULL;
    if (*p == '"') return mb_sk_skip_string(p, end);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        int obj = *p == '{';
        p = mb_sk_skip_ws(p + 1, end);
        if (p < end && *p == close) return p + 1;
        for (;;) {
            if (obj) {
                p = mb_sk_skip_string(mb_sk_skip_ws(p, end), end);
                p = p ? mb_sk_skip_ws(p, end) : NULL;
                if (!p || p >= end || *p != ':') return NULL;
                p++;
            }
            p = mb_sk_skip_value(p, end, depth + 1);
            p = p ? mb_sk_skip_ws(p, end) : NULL;
            if (!p || p >= end) return NULL;
            if (*p == close) return p + 1;
            if (*p != ',') return NULL;
            p++;
        }
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

/* Walk the members of the object at p, calling fn with each key's span
 * (quotes included) and value start. Returns the end of the object, or NULL. */
typedef int (*mb_sk_member_fn)(void *ctx, const char *key, size_t key_len, const char *value, const char *value_end);
static const char *mb_sk_members(const char *p, const char *end, mb_sk_member_fn fn, void *ctx)
{
    p = mb_sk_skip_ws(p, end);
    if (p >= end || *p != '{') return NULL;
    p = mb_sk_skip_ws(p + 1, end);
    if (p < end && *p == '}') return p + 1;
    for (;;) {
        const char *k = mb_sk_skip_ws(p, end), *ke = mb_sk_skip_string(k, end), *v, *ve;
        if (!ke) return NULL;
        p = mb_sk_skip_ws(ke, end);
        if (p >= end || *p != ':') return NULL;
        v = mb_sk_skip_ws(p + 1, end);
        ve = mb_sk_skip_value(v, end, 1);
        if (!ve) return NULL;
        if (fn && !fn(ctx, k, (size_t)(ke - k), v, ve)) return NULL;
        p = mb_sk_skip_ws(ve, end);
        if (p >= end) return NULL;
        if (*p == '}') return p + 1;
        if (*p != ',') return NULL;
        p++;
    }
}

typedef struct mb_sk_span { size_t at, len; char *to; } mb_sk_span;

typedef struct mb_sk_ctx {
    const char *base, *salt, *from;
    mb_sk_span *spans;
    size_t n, cap;
    sh_mb_strkey *keys;
    size_t nkeys, kcap;
    const char *lang, *lang_end;   /* the language object being walked */
    int failed;
} mb_sk_ctx;

/* Whether the language object [lang, end) already has the key `name`. */
typedef struct mb_sk_find { const char *name; int hit; } mb_sk_find;
static int mb_sk_find_cb(void *vctx, const char *key, size_t key_len, const char *value, const char *value_end)
{
    mb_sk_find *f = (mb_sk_find *)vctx;
    (void)value; (void)value_end;
    if (key_len - 2 == strlen(f->name) && !_strnicmp(key + 1, f->name, key_len - 2)) f->hit = 1;
    return 1;
}
static int mb_sk_has_key(const mb_sk_ctx *c, const char *name)
{
    mb_sk_find f;
    f.name = name;
    f.hit = 0;
    if (c->lang) (void)mb_sk_members(c->lang, c->lang_end, mb_sk_find_cb, &f);
    return f.hit;
}

static int mb_sk_is_name(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* The prefixed key: "<salt>_<key>", with a leading "mods/<salt>/" dropped and every other character outside
 * [A-Za-z0-9_] made '_'. */
static char *mb_sk_new_key(const char *key, size_t n, const char *salt, const char *from)
{
    size_t sl = strlen(salt), fl = from ? strlen(from) : 0, i, w;
    char *out;
    if (n > 5 + sl + 1 && !_strnicmp(key, "mods/", 5) && !_strnicmp(key + 5, salt, sl) && key[5 + sl] == '/') {
        key += 6 + sl;
        n -= 6 + sl;
    } else if (fl && n > fl + 1 && sh_salt_valid(from, fl) && !_strnicmp(key, from, fl) && key[fl] == '_') {
        /* A copy's keys carry the salt it is leaving. */
        key += fl + 1;
        n -= fl + 1;
    }
    out = (char *)malloc(sl + 1 + n + 1);
    if (!out) return NULL;
    memcpy(out, salt, sl);
    out[sl] = '_';
    for (i = 0, w = sl + 1; i < n; i++) out[w++] = mb_sk_is_name(key[i]) ? key[i] : '_';
    out[w] = 0;
    return out;
}

static int mb_sk_key(void *vctx, const char *key, size_t key_len, const char *value, const char *value_end)
{
    mb_sk_ctx *c = (mb_sk_ctx *)vctx;
    const char *k = key + 1;
    size_t kn = key_len - 2, i, sl = strlen(c->salt);
    char *to = NULL, *from;
    (void)value;
    (void)value_end;
    if (memchr(k, '\\', kn)) return 1;   /* an escaped key is left as written (the build names it) */
    if (kn > sl && !_strnicmp(k, c->salt, sl) && k[sl] == '_') return 1;   /* already prefixed */
    if (sh_strkey_is_edit(k, kn)) return 1;   /* a string edit stays as the game names it */
    for (i = 0; i < c->nkeys && !(strlen(c->keys[i].from) == kn && !memcmp(c->keys[i].from, k, kn)); i++) {}
    if (i == c->nkeys) {
        if (c->nkeys == c->kcap) {
            size_t cap = c->kcap ? c->kcap * 2 : 32;
            sh_mb_strkey *g = (sh_mb_strkey *)realloc(c->keys, cap * sizeof *g);
            if (!g) { c->failed = 1; return 0; }
            c->keys = g;
            c->kcap = cap;
        }
        from = mb_strndup(k, kn);
        to = mb_sk_new_key(k, kn, c->salt, c->from);
        if (!from || !to) { free(from); free(to); c->failed = 1; return 0; }
        {
            /* Two keys that differ only in characters a key cannot hold
             * ("a b", "a_b") stay two keys: "_2", "_3", ... */
            size_t j, tl = strlen(to);
            unsigned dup = 1;
            for (;;) {
                int clash = 0;
                for (j = 0; j < c->nkeys && !clash; j++) clash = !_stricmp(c->keys[j].to, to);
                if (!clash) clash = mb_sk_has_key(c, to);   /* a key the mod already has */
                if (!clash) break;
                {
                    char *next = (char *)malloc(tl + 16);
                    if (!next) { free(from); free(to); c->failed = 1; return 0; }
                    _snprintf_s(next, tl + 16, _TRUNCATE, "%.*s_%u", (int)tl, to, ++dup);
                    free(to);
                    to = next;
                }
            }
        }
        c->keys[c->nkeys].from = from;
        c->keys[c->nkeys].to = to;
        c->nkeys++;
    }
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 32;
        mb_sk_span *g = (mb_sk_span *)realloc(c->spans, cap * sizeof *g);
        if (!g) { c->failed = 1; return 0; }
        c->spans = g;
        c->cap = cap;
    }
    c->spans[c->n].at = (size_t)(k - c->base);
    c->spans[c->n].len = kn;
    c->spans[c->n].to = c->keys[i].to;
    c->n++;
    return 1;
}

static int mb_sk_language(void *vctx, const char *key, size_t key_len, const char *value, const char *value_end)
{
    mb_sk_ctx *c = (mb_sk_ctx *)vctx;
    (void)key; (void)key_len;
    if (*value != '{') return 1;
    c->lang = value;
    c->lang_end = value_end;
    return mb_sk_members(value, value_end, mb_sk_key, vctx) != NULL;
}

static int mb_sk_top(void *vctx, const char *key, size_t key_len, const char *value, const char *value_end)
{
    if (key_len != 9 || memcmp(key, "\"strings\"", 9) || *value != '{') return 1;
    return mb_sk_members(value, value_end, mb_sk_language, vctx) != NULL;
}

void sh_mb_strkeys_free(sh_mb_strkey *keys, size_t count)
{
    size_t i;
    for (i = 0; keys && i < count; i++) { free(keys[i].from); free(keys[i].to); }
    free(keys);
}

char *sh_mb_salt_strings(const char *text, size_t n, const char *from, const char *salt, sh_mb_strkey **keys, size_t *count,
                         size_t *out_len)
{
    mb_sk_ctx c;
    mb_buf o = {0};
    size_t i, at = 0, skip = 0;
    if (keys) *keys = NULL;
    if (count) *count = 0;
    if (out_len) *out_len = 0;
    if (!text || !salt || !sh_salt_valid(salt, strlen(salt))) return NULL;
    memset(&c, 0, sizeof c);
    if (n >= 3 && !memcmp(text, "\xef\xbb\xbf", 3)) skip = 3;
    c.base = text;
    c.salt = salt;
    c.from = from;
    if (!mb_sk_members(text + skip, text + n, mb_sk_top, &c) || c.failed) {
        free(c.spans);
        sh_mb_strkeys_free(c.keys, c.nkeys);
        return NULL;
    }
    for (i = 0; i < c.n; i++) {
        mb_put(&o, text + at, c.spans[i].at - at);
        mb_puts(&o, c.spans[i].to);
        at = c.spans[i].at + c.spans[i].len;
    }
    mb_put(&o, text + at, n - at);
    free(c.spans);
    if (o.oom || !o.p) { free(o.p); sh_mb_strkeys_free(c.keys, c.nkeys); return NULL; }
    if (keys) *keys = c.keys;
    else sh_mb_strkeys_free(c.keys, c.nkeys);
    if (count) *count = c.nkeys;
    if (out_len) *out_len = o.n;
    return o.p;
}

size_t sh_mb_restr_text(const char *text, size_t n, const sh_mb_strkey *keys, size_t count, char **out, size_t *out_len)
{
    mb_buf o = {0};
    size_t i = 0, at = 0, hits = 0, k;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!text || !count) return 0;
    while (i + 5 <= n) {
        const char *p = (const char *)memchr(text + i, '#', n - i);
        size_t pos, best = (size_t)-1, best_len = 0;
        if (!p) break;
        pos = (size_t)(p - text);
        i = pos + 1;
        if (pos + 5 > n || _strnicmp(p, "#str_", 5)) continue;
        /* The longest key that ends at a name boundary. */
        for (k = 0; k < count; k++) {
            size_t kl = strlen(keys[k].from);
            if (pos + 5 + kl > n || kl <= best_len || _strnicmp(p + 5, keys[k].from, kl)) continue;
            if (pos + 5 + kl < n && mb_sk_is_name(text[pos + 5 + kl])) continue;
            best = k;
            best_len = kl;
        }
        if (best == (size_t)-1) continue;
        hits++;
        if (out) {
            mb_put(&o, text + at, pos + 5 - at);
            mb_puts(&o, keys[best].to);
        }
        at = pos + 5 + best_len;
        i = at;
    }
    if (!out || !hits) return hits;
    mb_put(&o, text + at, n - at);
    if (o.oom) { free(o.p); return (size_t)-1; }
    *out = o.p;
    if (out_len) *out_len = o.n;
    return hits;
}
/* The canonical text of `key` in the bundle's extra, or NULL. */
static char *mb_extra_member(const sh_mb_bundle *b, const char *key)
{
    mbj *extra;
    const mbj *v;
    mb_buf o = {0};
    if (!b->extra) return NULL;
    extra = mbj_parse(b->extra, strlen(b->extra), NULL);
    v = extra ? mbj_get(extra, key) : NULL;
    if (v && !mbj_canon(v, &o, NULL)) { free(o.p); o.p = NULL; }
    mbj_free(extra);
    return v ? o.p : NULL;
}

static void mb_put_needs(mb_buf *o, const sh_mb_file *f)
{
    size_t k;
    mb_puts(o, ",\"provides\":{\"type\":");
    mb_put_jcstr(o, f->ptype ? f->ptype : "");
    mb_puts(o, ",\"name\":");
    mb_put_jcstr(o, f->pname ? f->pname : "");
    mb_puts(o, "},\"needs\":[");
    for (k = 0; k < f->need_count; k++) {
        if (k) mb_put(o, ",", 1);
        mb_puts(o, "{\"type\":");
        mb_put_jcstr(o, f->needs[k].type);
        mb_puts(o, ",\"name\":");
        mb_put_jcstr(o, f->needs[k].name);
        mb_put(o, "}", 1);
    }
    mb_put(o, "]", 1);
}

/* The generated manifest stored under .build/. */
static char *mb_block_text(const sh_mb_bundle *b, int inline_source)
{
    mb_buf o = {0};
    char num[32], *pretty;
    size_t i, pointers = 0;
    int first;
    mb_puts(&o, "{\"format\":2,\"salt\":");
    mb_put_jcstr(&o, b->id);
    if (inline_source && b->campaign_cvars) {
        mb_puts(&o, ",\"campaign_cvars\":");
        mb_puts(&o, b->campaign_cvars);
    }
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"rules\":%d", b->legacy_cvars ? b->rules : SH_MB_RULES);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"built\":%lld", b->built > 0 ? b->built : mb_now());
    mb_puts(&o, num);
    if (b->tree[0]) { mb_puts(&o, ",\"tree\":"); mb_put_jcstr(&o, b->tree); }
    mb_puts(&o, ",\"build\":");
    mb_put_jcstr(&o, b->hash);
    if (!b->validated && b->state_cause && b->state_cause[0]) { mb_puts(&o, ",\"cause\":"); mb_put_jcstr(&o, b->state_cause); }
    if (b->warning_list_count) {
        mb_puts(&o, ",\"warnings\":[");
        for (i = 0; i < b->warning_list_count; i++) {
            if (i) mb_put(&o, ",", 1);
            mb_put_jcstr(&o, b->warning_list[i]);
        }
        mb_put(&o, "]", 1);
    }
    /* Derived facts the Mods tab and the doctor read;
     * not part of the canonical manifest. */
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"classes\":{\"adds\":%u", b->classes.adds);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"borrows\":%u", b->classes.borrows);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"edits\":%u", b->classes.edits);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"replaces\":%u", b->classes.replaces);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"editor\":%u", b->classes.editor);
    mb_puts(&o, num);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"surfaces\":%u}", b->classes.surfaces);
    mb_puts(&o, num);
    mb_puts(&o, ",\"editor\":[");
    for (i = 0, first = 1; i < b->file_count; i++) {
        if (b->files[i].cls != SH_MB_CLASS_EDITOR) continue;
        if (!first) mb_put(&o, ",", 1);
        first = 0;
        mb_put_jcstr(&o, b->files[i].request);
    }
    mb_put(&o, "]", 1);
    mb_puts(&o, ",\"registries\":");
    mb_puts(&o, b->registries ? b->registries : "{}");
    if (b->edits) { mb_puts(&o, ",\"edits\":"); mb_puts(&o, b->edits); }
    if (b->scripts) { mb_puts(&o, ",\"scripts\":"); mb_puts(&o, b->scripts); }
    if (b->spelled[0]) { mb_puts(&o, ",\"spelled\":"); mb_put_jcstr(&o, b->spelled); }
    if (b->units_of_count) {
        mb_puts(&o, ",\"units_of\":[");
        for (i = 0; i < b->units_of_count; i++) {
            if (i) mb_put(&o, ",", 1);
            mb_put_jcstr(&o, b->units_of[i]);
        }
        mb_put(&o, "]", 1);
    }
    if (b->shadow_count) {
        mb_puts(&o, ",\"shadows\":[");
        for (i = 0; i < b->shadow_count; i++) {
            if (i) mb_put(&o, ",", 1);
            mb_put_jcstr(&o, b->shadows[i]);
        }
        mb_put(&o, "]", 1);
    }
    mb_puts(&o, ",\"files\":[");
    for (i = 0, first = 1; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        if (f->stock) { pointers++; continue; }
        if (!first) mb_put(&o, ",", 1);
        first = 0;
        mb_puts(&o, "{\"path\":");
        mb_put_jcstr(&o, f->path);
        mb_puts(&o, ",\"sha256\":");
        mb_put_jcstr(&o, f->blob);
        mb_puts(&o, ",\"size\":");
        mb_put_u64(&o, f->size);
        mb_put_needs(&o, f);
        mb_put(&o, "}", 1);
    }
    mb_put(&o, "]", 1);
    if (pointers) {
        mb_puts(&o, ",\"stock\":[");
        for (i = 0, first = 1; i < b->file_count; i++) {
            const sh_mb_file *f = &b->files[i];
            if (!f->stock) continue;
            if (!first) mb_put(&o, ",", 1);
            first = 0;
            mb_puts(&o, "{\"path\":");
            mb_put_jcstr(&o, f->path);
            mb_puts(&o, ",\"sha256\":");
            mb_put_jcstr(&o, f->blob);
            mb_puts(&o, ",\"source\":");
            mb_put_jcstr(&o, f->stock_source ? f->stock_source : "");
            mb_put_needs(&o, f);
            if (f->closure) mb_puts(&o, ",\"closure\":true");
            mb_put(&o, "}", 1);
        }
        mb_put(&o, "]", 1);
    }
    mb_put(&o, "}", 1);
    if (o.oom) { free(o.p); return NULL; }
    pretty = mb_pretty(o.p, o.n);
    free(o.p);
    return pretty;
}

/* An author block for a bundle known only by its manifest: the display
 * keys, requirements and every extra key; shadows live in the builder
 * block only. */
static char *mb_author_synth(const sh_mb_bundle *b, size_t *out_len)
{
    mb_buf o = {0};
    mbj *extra = NULL;
    char *pretty;
    size_t i;
    mb_puts(&o, "{\"name\":");
    mb_put_jcstr(&o, b->name ? b->name : b->id);
    if (b->author) { mb_puts(&o, ",\"author\":"); mb_put_jcstr(&o, b->author); }
    if (b->homepage) { mb_puts(&o, ",\"homepage\":"); mb_put_jcstr(&o, b->homepage); }
    if (b->requirements) { mb_puts(&o, ",\"requirements\":"); mb_puts(&o, b->requirements); }
    if (b->extra) extra = mbj_parse(b->extra, strlen(b->extra), NULL);
    for (i = 0; extra && extra->t == MBJ_OBJ && i < extra->count; i++) {
        mb_put(&o, ",", 1);
        mb_put_jstr(&o, extra->keys[i], extra->klen[i]);
        mb_put(&o, ":", 1);
        if (!mbj_canon(extra->items[i], &o, NULL)) o.oom = 1;
    }
    mbj_free(extra);
    mb_put(&o, "}", 1);
    if (o.oom) { free(o.p); return NULL; }
    pretty = mb_pretty(o.p, o.n);
    free(o.p);
    if (pretty && b->id[0]) {
        /* the manifest holds the engine's strings keys (<salt>_<key>); the author writes <key> */
        size_t an = 0;
        char *author = sh_ma_json_author_keys(b->id, pretty, strlen(pretty), &an);
        if (author) { free(pretty); pretty = author; }
    }
    if (pretty && out_len) *out_len = strlen(pretty);
    return pretty;
}

static char *mb_modjson(const sh_mb_bundle *b, const char *author, size_t alen, size_t *out_len)
{
    char *own, *block, *out, *update = NULL;
    size_t own_len = 0;
    if (!b || !b->canonical) return NULL;
    if (author && !mb_source_update(b, author, alen, &update, &alen, NULL)) return NULL;
    if (update) author = update;
    own = author ? sh_mb_author_bytes(author, alen, &own_len, NULL) : mb_author_synth(b, &own_len);
    free(update);
    if (!own) return NULL;
    block = mb_block_text(b, 1);
    out = block ? mb_splice(own, own_len, block, out_len) : NULL;
    free(own);
    free(block);
    return out;
}

char *sh_mb_modjson_text(const sh_mb_bundle *b, const char *author_text, size_t author_len, size_t *out_len)
{
    return mb_modjson(b, author_text, author_len, out_len);
}

char *sh_mb_read_unit_source(const sh_mb_bundle *b, const char *folder, size_t *size)
{
    if (b->unit_source && !b->cvar_source_hash[0]) {
        *size = strlen(b->unit_source);
        return mb_strdup(b->unit_source);
    }
    char *path = sh_textf("%s\\mod.json", folder);
    char *source = path ? (char *)sh_mb_read_file(path, MB_ANY_SIZE, size) : NULL;
    free(path);
    if (source && b->cvar_source_hash[0]) {
        char *completed;
        int ok = mb_source_update(b, source, *size, &completed, size, NULL);
        if (!ok || completed) { free(source); source = completed; }
    }
    if (source && b->unit_source) {
        free(source);
        source = mb_strdup(b->unit_source);
        *size = source ? strlen(source) : 0;
    }
    return source;
}

static int mb_write_manifest(const sh_mb_bundle *b, const char *folder, const char *block, char **cause)
{
    wchar_t *root = folder ? sh_mb_wpath(folder) : NULL, *path = NULL, *manifest = NULL;
    char *existing = NULL, *synth = NULL, *source = NULL, *completed = NULL;
    const char *input;
    size_t size = 0, length = 0;
    mbj *doc = NULL;
    const mbj *identity;
    const char *salt;
    int ok = 0;
    if (!block || !root || !(path = mb_wjoin(root, L"mod.json"))) { mb_cause(cause, "out of memory"); goto done; }
    existing = (char *)mb_read_wfile(path, MB_ANY_SIZE, &size);
    if (!existing && GetLastError() != ERROR_FILE_NOT_FOUND) { mb_cause(cause, "cannot read mod.json"); goto done; }
    if (!existing) synth = mb_author_synth(b, &size);
    if ((!existing && !synth) || !(doc = mbj_parse(existing ? existing : synth, size, NULL)) || doc->t != MBJ_OBJ) {
        mb_cause(cause, "mod.json is missing or is not a JSON object");
        goto done;
    }
    identity = mbj_get(doc, SH_MB_BLOCK_KEY);
    salt = mb_identity(identity);
    if (identity && (!salt || strcmp(salt, b->id))) { mb_cause(cause, "The mod's identity changed; press Refresh."); goto done; }
    input = existing ? existing : synth;
    if (existing) {
        if (!mb_source_update(b, existing, size, &completed, &size, cause)) goto done;
        if (completed) input = completed;
    }
    if (!completed && (!identity || identity->count > (mbj_get(identity, "campaign_cvars") ? 3u : 2u))) {
        source = existing ? sh_mb_salt_modjson(input, size, NULL, b->id, &length)
                          : mb_salt_source(input, size, NULL, b->id, b->campaign_cvars, &length);
        if (!source) { mb_cause(cause, "cannot prepare mod.json"); goto done; }
        input = source;
        size = length;
    }
    if ((!existing || strcmp(input, existing)) && !mb_write_wfile(path, input, size)) {
        mb_cause(cause, "cannot save mod.json"); goto done;
    }
    manifest = mb_manifest_path(root, 1);
    ok = manifest && mb_write_wfile(manifest, block, strlen(block));
    if (ok && b->validated) mb_editor_prune(root, b);
    if (!ok) mb_cause(cause, "cannot save the mod's build: %s", sh_reason_win32(GetLastError(), ".build", strlen(block)));
done:
    mbj_free(doc);
    free(existing);
    free(completed);
    free(synth);
    free(source);
    free(manifest);
    free(path);
    free(root);
    return ok;
}

static void mb_cache_write(const sh_mb_bundle *b, const char *folder)
{
    /* A build saved somewhere else (a copy of the mod in a store) takes no cache: its files are other files. */
    const mb_cache *c = (const mb_cache *)b->file_cache;
    wchar_t *root = c && c->root && folder ? sh_mb_wpath(folder) : NULL;
    if (root && !_wcsicmp(root, c->root)) mb_cache_save(b, root);
    free(root);
}

int sh_mb_write(const sh_mb_bundle *b, const char *folder, char **cause)
{
    char *block;
    int ok;
    if (!b || b->errors || !b->canonical) return mb_cause(cause, "the mod has errors, so its build cannot be saved");
    block = mb_block_text(b, 0);
    ok = mb_write_manifest(b, folder, block, cause);
    free(block);
    if (ok) mb_cache_write(b, folder);
    return ok;
}

int sh_mb_write_failed(const sh_mb_bundle *b, const char *folder, char **why)
{
    char *block, num[32];
    mb_buf o = {0};
    int ok;
    if (!b || !sh_salt_valid(b->id, strlen(b->id))) return mb_cause(why, "This mod folder has not been scanned yet; press Refresh in the Mods tab");
    mb_puts(&o, "{\"format\":2,\"salt\":");
    mb_put_jcstr(&o, b->id);
    _snprintf_s(num, sizeof num, _TRUNCATE, ",\"rules\":%d", SH_MB_RULES);
    mb_puts(&o, num);
    if (b->built > 0) {
        _snprintf_s(num, sizeof num, _TRUNCATE, ",\"built\":%lld", b->built);
        mb_puts(&o, num);
    }
    if (b->tree[0]) { mb_puts(&o, ",\"tree\":"); mb_put_jcstr(&o, b->tree); }
    mb_puts(&o, ",\"cause\":");
    mb_put_jcstr(&o, b->first_cause && b->first_cause[0] ? b->first_cause : "the build failed");
    mb_puts(&o, "}");
    block = o.oom ? NULL : mb_pretty(o.p, o.n);
    ok = mb_write_manifest(b, folder, block, why);
    free(o.p);
    free(block);
    /* what the files that did read gave is kept: the next Refresh reads the one being corrected */
    if (ok) mb_cache_write(b, folder);
    return ok;
}

int sh_mb_set_state(const char *folder, int validated, const char *cause, char **why)
{
    sh_mb_bundle b;
    int ok;
    if (!sh_mb_load_folder(folder, &b)) {
        mb_cause(why, "%s", sh_mb_first_cause(&b));
        sh_mb_free(&b);
        return 0;
    }
    if (b.validated == (validated != 0) && strcmp(sh_mb_state_cause(&b), validated ? "" : (cause ? cause : "")) == 0) {
        sh_mb_free(&b);
        return 1;
    }
    b.validated = validated != 0;
    if (!sh_mb_set_state_cause(&b, validated ? NULL : (cause ? cause : ""))) {
        sh_mb_free(&b);
        return mb_cause(why, "out of memory");
    }
    ok = sh_mb_write(&b, folder, why);
    sh_mb_free(&b);
    return ok;
}

/* -------------------------------------------------------- salt paths ---- */

int sh_mb_salt_paths_check(const sh_mb_bundle *b, char **cause)
{
    size_t i;
    int pass;
    if (!b || !sh_salt_valid(b->id, strlen(b->id))) return mb_cause(cause, "This mod folder has not been scanned yet; press Refresh in the Mods tab");
    for (i = 0; i < b->file_count; i++) {
        const sh_mb_file *f = &b->files[i];
        for (pass = 0; pass < 2; pass++) {
            const char *t = pass ? f->pname : f->request;
            size_t at;
            if (!t) continue;
            for (at = 0; t[at]; at++) {
                const char *seg, *end;
                if (_strnicmp(t + at, "mods/", 5) != 0 || (at && t[at - 1] != '/')) continue;
                seg = t + at + 5;
                end = strchr(seg, '/');
                if (!end || end == seg) continue;
                if ((size_t)(end - seg) == SH_SALT_LEN && _strnicmp(seg, b->id, SH_SALT_LEN) == 0) continue;
                return mb_cause(cause, "%s is under mods/%.*s/, which is not under this mod folder's name; "
                                "move it under a mods folder named like this folder and press Refresh",
                                f->path ? f->path : t, (int)(end - seg), seg);

            }
        }
    }
    return 1;
}

/* -------------------------------------------------------------- build ---- */

static int mb_tree_hash(const char *folder, const char *descriptor, size_t len, char out[SH_MB_HASH_HEX + 1],
                        mb_cache *times);

static int mb_build_in(const char *folder, const char *salt, const sh_mb_resolver *resolver, sh_mb_bundle *out,
                       int from_unit);

/* One build, inside the stock reader's scope for it (sh_mb_stock_ops.scope). */
static int mb_build(const char *folder, const char *salt, const sh_mb_resolver *resolver, sh_mb_bundle *out, int from_unit)
{
    const sh_mb_stock_ops *ops = mb_stock();
    int ok;
    if (ops && ops->scope) ops->scope(ops->context, 1);
    ok = mb_build_in(folder, salt, resolver, out, from_unit);
    if (ops && ops->scope) ops->scope(ops->context, 0);
    return ok;
}

static int mb_build_in(const char *folder, const char *salt, const sh_mb_resolver *resolver, sh_mb_bundle *out,
                       int from_unit)
{
    wchar_t *root, *desc_mod, *desc_pkg;
    DWORD attr;
    int has_mod, has_pkg;
    unsigned char *text = NULL;
    char *effective = NULL;
    size_t len = 0, effective_len = 0;
    long long prev_built = 0;
    mbj *rootj = NULL;
    mb_walk w;

    if (!out) return 0;
    memset(out, 0, sizeof *out);
    root = folder ? sh_mb_wpath(folder) : NULL;
    if (!root) { mb_error(out, "no mod folder given"); return 0; }
    attr = GetFileAttributesW(root);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        mb_error(out, "%s is not a folder", folder);
        free(root);
        return 0;
    }
    if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
        mb_error(out, "the mod folder is a symbolic link or junction");
        free(root);
        return 0;
    }
    /* A mod folder's build keeps what it learns of each file for the next one (the file cache); a composition is
     * built once from files whose hashes its units name. */
    if (!from_unit) out->file_cache = calloc(1, sizeof(mb_cache));
    /* The rebuild rule's key, recorded in the block (failed or not). */
    if (!mb_tree_hash(folder, NULL, 0, out->tree, (mb_cache *)out->file_cache)) out->tree[0] = 0;
    desc_mod = mb_wjoin(root, L"mod.json");
    desc_pkg = mb_wjoin(root, L"package.json");
    has_mod = desc_mod && GetFileAttributesW(desc_mod) != INVALID_FILE_ATTRIBUTES;
    has_pkg = desc_pkg && GetFileAttributesW(desc_pkg) != INVALID_FILE_ATTRIBUTES;
    if (!has_mod && has_pkg) {
        mb_error(out, SH_MB_EARLIER);
    } else if (!has_mod) {
        mb_error(out, "the mod folder has no mod.json");
    } else {
        char *cause = NULL;
        text = mb_read_wfile(desc_mod, MB_ANY_SIZE, &len);
        if (!text) mb_error(out, "cannot read mod.json (missing or unreadable)");
        else if (!from_unit && (effective = mb_editor_source(root, (const char *)text, len, &effective_len, &cause)) == NULL && cause)
            mb_error(out, "%s", cause);
        else if (!(rootj = mbj_parse(effective ? effective : (const char *)text, effective ? effective_len : len, &cause)))
            mb_error(out, "mod.json: %s", cause ? cause : "out of memory");
        else if (!from_unit && !effective && mbj_get(rootj, "editor"))
            mb_error(out, "move mod.json editor definitions into editor/*.json");
        else {
            const mbj *block = mbj_get(rootj, SH_MB_BLOCK_KEY), *fmt = NULL, *bs = NULL, *pt;
            if (block && block->t == MBJ_OBJ) {
                fmt = mbj_get(block, "format");
                bs = mbj_get(block, "salt");
            }
            if (block && (block->t != MBJ_OBJ || !fmt || fmt->t != MBJ_NUM || strcmp(fmt->s, "2") != 0)) {
                mb_error(out, SH_MB_EARLIER);
            } else if (bs && (bs->t != MBJ_STR || !sh_salt_valid(bs->s, bs->n))) {
                mb_error(out, "The part of mod.json that Snapmap+ writes (\"" SH_MB_BLOCK_KEY "\") is damaged, so this mod cannot be told apart; put back mod.json from a backup, or make the mod again with New mod");
            } else if (bs && salt && (strlen(salt) != bs->n || memcmp(salt, bs->s, bs->n) != 0)) {
                mb_error(out, "This folder's mod.json belongs to another mod; put back this folder's own mod.json from a backup, or make the mod again with New mod");
            } else if (!bs && !(salt && sh_salt_valid(salt, strlen(salt)))) {
                mb_error(out, "This mod folder has not been scanned yet; press Refresh in the Mods tab");
            } else {
                const char *id = bs ? bs->s : salt;
                size_t en = 0;
                char *engine;
                memcpy(out->id, id, SH_SALT_LEN);
                out->id[SH_SALT_LEN] = 0;
                if (!mb_cvar_ownership(block, &out->campaign_cvars))
                    mb_error(out, "mod.json has invalid campaign CVar ownership");
                /* The author's part read as the engine names it (modauthor.h): the mod's names under its salt and
                 * its strings keys <salt>_<key>. The file itself keeps the author's text. */
                const char *author = effective ? effective : (const char *)text;
                size_t author_len = effective ? effective_len : len;
                if (!sh_ma_string_keys(author, author_len, sh_strkey_is_edit, &out->own_keys, &out->own_key_count))
                    mb_error(out, "out of memory");
                engine = sh_ma_json(out->id, author, author_len, sh_strkey_is_edit, &en);
                if (engine) {
                    mbj *again = mbj_parse(engine, en, NULL);
                    if (again) {
                        mbj_free(rootj);
                        rootj = again;
                        block = mbj_get(rootj, SH_MB_BLOCK_KEY);
                    } else mb_error(out, "out of memory");
                    free(engine);
                } else if (en == (size_t)-1) mb_error(out, "out of memory");
                int rooted = mb_descriptor_root(out, rootj, block, 1) && block;
                if (rooted && !from_unit && mb_cache_previous(root, out->id, &prev_built, out->prev_hash)) {
                    /* the folder's last manifest, as the file cache recorded it: not read again */
                } else if (rooted) {
                    mbj *previous = mb_read_manifest(root, out->id);
                    pt = mbj_get(previous, "built");
                    if (pt && pt->t == MBJ_NUM && mb_plain_integer(pt->s, pt->n) && pt->s[0] != '-')
                        prev_built = _strtoi64(pt->s, NULL, 10);
                    pt = mbj_get(previous, "build");
                    if (mb_is_hex64(pt)) memcpy(out->prev_hash, pt->s, SH_MB_HASH_HEX + 1);
                    if (!mb_units_of_read(out, previous)) mb_error(out, "the stored unit list is invalid");
                    mbj_free(previous);
                }
            }
        }
        free(cause);
    }
    mbj_free(rootj);
    free(desc_mod);
    free(desc_pkg);
    out->built = prev_built;
    out->rules = SH_MB_RULES;
    if (out->errors) goto finish;

    w.b = out;
    w.root = root;
    {
        const wchar_t *leaf = wcsrchr(root, L'\\');
        w.folder = sh_mb_utf8(leaf ? leaf + 1 : root);
    }
    w.stock = mb_stock() != NULL && mb_stock()->match != NULL;
    w.r = resolver;
    w.outside = 0;
    w.editor_native = 0;
    mb_walk_top(&w);
    if (!from_unit && effective && !out->errors) {
        wchar_t *native = mb_file_wpath(root, "editor/native");
        DWORD attr = native ? GetFileAttributesW(native) : INVALID_FILE_ATTRIBUTES;
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
            w.editor_native = 1;
            mb_walk_dir(&w, native, "native");
            w.editor_native = 0;
        }
        free(native);
    }
    if (!out->errors && effective) mb_editor_build(&w, effective, effective_len);
    free((void *)w.folder);
    if (!out->errors) {
        /* Identity: the folder's files live under mods/<its salt>/. */
        char *cause = NULL;
        sh_mb_bundle names;
        memset(&names, 0, sizeof names);
        memcpy(names.id, out->id, sizeof names.id);
        names.files = out->files;
        names.file_count = out->file_count;
        if (!sh_mb_salt_paths_check(&names, &cause)) mb_error(out, "%s", cause ? cause : "out of memory");
        free(cause);
    }
    if (!out->errors && out->extra && g_mb_extra_check) {
        /* The content blocks the game reads later ("scenes", "hud"),
         * checked now so a mistake is the build's cause. */
        char *cause = NULL;
        if (!g_mb_extra_check(out->id, out->extra, strlen(out->extra), &cause))
            mb_error(out, "%s", cause ? cause : "out of memory");
        free(cause);
    }
    if (!out->errors && out->file_cache) mb_cache_load((mb_cache *)out->file_cache, out, root);
    if (!out->errors) mb_check_files(out, root, resolver, from_unit);

    if (!out->errors) {
        int needed = mb_uses_campaign(out);
        if ((needed || out->campaign_cvars) && !mb_plan_campaign_cvars(out, (const char *)text, len, needed))
            mb_error(out, "cannot update campaign console settings in mod.json");
    }
    if (!out->errors && out->updated_source) {
        const char *completed = out->updated_source;
        size_t size = strlen(completed), en = 0;
        char *engine = sh_ma_json(out->id, completed, size, sh_strkey_is_edit, &en);
        if (!engine && en == (size_t)-1) mb_error(out, "out of memory");
        else if (mb_read_completed_requirements(out, engine ? engine : completed, engine ? en : size)) {
            char projected[SH_MB_HASH_HEX + 1], current[SH_MB_HASH_HEX + 1];
            if (!mb_tree_hash(folder, completed, size, projected, NULL) || !sh_mb_tree_hash(folder, current)
                    || strcmp(current, out->tree))
                mb_error(out, "cannot verify the mod's files after building; press Refresh to try again");
            else {
                memcpy(out->tree, projected, sizeof projected);
                mb_note(out, "Updated the campaign console settings in mod.json.");
            }
        }
        free(engine);
    }
    mb_finish(out);
    out->validated = out->errors == 0;
    if (out->validated && effective) {
        if (out->updated_source) {
            char *cause = NULL;
            out->unit_source = mb_editor_source(root, out->updated_source, strlen(out->updated_source), &effective_len, &cause);
            if (!out->unit_source) { mb_error(out, "%s", cause ? cause : "could not read editor files after building"); out->validated = 0; }
            free(cause);
        } else { out->unit_source = effective; effective = NULL; }
    }
    if (out->validated && out->built <= 0) out->built = mb_now();
finish:
    free(effective);
    free(text);
    free(root);
    return out->errors == 0;
}

int sh_mb_build(const char *folder, const char *salt, const sh_mb_resolver *resolver, sh_mb_bundle *out)
{
    return mb_build(folder, salt, resolver, out, 0);
}

int sh_mb_build_composition(const char *folder, const char *salt, const sh_mb_resolver *resolver, sh_mb_bundle *out)
{
    return mb_build(folder, salt, resolver, out, 1);
}

/* ---------------------------------------------------------- tree hash ---- */

typedef struct mb_tent { char *rel; wchar_t *full; unsigned long long size, mtime; } mb_tent;
typedef struct mb_tlist { mb_tent *e; size_t n, cap; int failed; volatile LONG next; } mb_tlist;

/* The file's own size and write time, not the folder listing's copy of them: the listing keeps stale ones while
 * another program still holds a file it wrote (an editor that keeps it open), so a Refresh would see no change.
 * A large folder is asked by a few threads at once; each entry is asked once. */
#define MB_TREE_THREADS 6
#define MB_TREE_BATCH   64
static DWORD WINAPI mb_tree_stat_run(LPVOID arg)
{
    mb_tlist *l = (mb_tlist *)arg;
    for (;;) {
        size_t i = (size_t)(InterlockedExchangeAdd(&l->next, MB_TREE_BATCH)), end;
        if (i >= l->n) break;
        end = i + MB_TREE_BATCH < l->n ? i + MB_TREE_BATCH : l->n;
        for (; i < end; i++) {
            WIN32_FILE_ATTRIBUTE_DATA a;
            if (l->e[i].full && GetFileAttributesExW(l->e[i].full, GetFileExInfoStandard, &a)) {
                l->e[i].size = ((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
                l->e[i].mtime = ((unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
            }
            free(l->e[i].full);
            l->e[i].full = NULL;
        }
    }
    return 0;
}

static void mb_tree_stat(mb_tlist *l)
{
    HANDLE threads[MB_TREE_THREADS];
    int started = 0, t;
    l->next = 0;
    if (l->n >= 4 * MB_TREE_BATCH && l->n < 0x40000000u)
        for (t = 0; t < MB_TREE_THREADS - 1; t++) {
            threads[started] = CreateThread(NULL, 0, mb_tree_stat_run, l, 0, NULL);
            if (threads[started]) started++;
        }
    mb_tree_stat_run(l);
    if (started) WaitForMultipleObjects((DWORD)started, threads, TRUE, INFINITE);
    for (t = 0; t < started; t++) CloseHandle(threads[t]);
}

/* Every file below `top` at any depth (the entries are sorted afterwards, so
 * the order of the walk does not matter); pending folders on the heap. */
static void mb_tree_walk(mb_tlist *l, const wchar_t *top, const char *top_rel)
{
    mb_walk_dir_item *stack = NULL, cur;
    size_t n = 0, cap = 0;
    cur.dir = _wcsdup(top);
    cur.rel = mb_strdup(top_rel);
    if (!cur.dir || !cur.rel) { free(cur.dir); free(cur.rel); l->failed = 1; return; }
    for (;;) {
        WIN32_FIND_DATAW fd;
        wchar_t *pattern = mb_wjoin(cur.dir, L"*");
        HANDLE h = pattern ? FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0)
                           : INVALID_HANDLE_VALUE;
        if (!pattern) l->failed = 1;
        free(pattern);
        while (h != INVALID_HANDLE_VALUE) {
            if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
                char *name = sh_mb_utf8(fd.cFileName);
                char *child = name ? sh_textf("%s/%s", cur.rel, name) : NULL;
                free(name);
                if (!child) l->failed = 1;
                else if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                         !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    mb_walk_dir_item sub;
                    sub.dir = mb_wjoin(cur.dir, fd.cFileName);
                    sub.rel = child;
                    if (n == cap) {
                        size_t grow = cap ? cap * 2 : 16;
                        mb_walk_dir_item *g = (mb_walk_dir_item *)realloc(stack, sizeof *stack * grow);
                        if (g) { stack = g; cap = grow; }
                    }
                    if (!sub.dir || n == cap) { free(sub.dir); free(child); l->failed = 1; }
                    else stack[n++] = sub;
                } else {
                    if (l->n == l->cap) {
                        size_t grow = l->cap ? l->cap * 2 : 256;
                        mb_tent *grown = (mb_tent *)realloc(l->e, sizeof *grown * grow);
                        if (grown) { l->e = grown; l->cap = grow; }
                    }
                    if (l->n == l->cap) { free(child); l->failed = 1; }
                    else {
                        /* the listing's size and time stand only where the file itself cannot be asked
                         * (mb_tree_stat) */
                        l->e[l->n].full = mb_wjoin(cur.dir, fd.cFileName);
                        l->e[l->n].rel = child;
                        l->e[l->n].size = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                        l->e[l->n].mtime = ((unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32) |
                                           fd.ftLastWriteTime.dwLowDateTime;
                        l->n++;
                    }
                }
            }
            if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
        }
        free(cur.dir);
        free(cur.rel);
        if (!n) break;
        cur = stack[--n];
    }
    free(stack);
}

static int mb_tent_cmp(const void *a, const void *b)
{
    return strcmp(((const mb_tent *)a)->rel, ((const mb_tent *)b)->rel);
}

/* `times` (optional) takes the listing: each file's path in lower case with its size and write time, sorted, for
 * the file cache's lookups. */
static int mb_tree_hash(const char *folder, const char *descriptor, size_t len, char out[SH_MB_HASH_HEX + 1],
                        mb_cache *times)
{
    wchar_t *root = folder ? sh_mb_wpath(folder) : NULL, *p, *assets;
    unsigned char *text = NULL;
    char *own = NULL;
    size_t own_len = 0, i;
    mb_tlist l;
    sh_sha256 s;
    int ok = 0;
    out[0] = 0;
    if (!root) return 0;
    memset(&l, 0, sizeof l);
    if (!descriptor) {
        p = mb_wjoin(root, L"mod.json");
        if (p) text = mb_read_wfile(p, MB_ANY_SIZE, &len);
        free(p);
        descriptor = (const char *)text;
    }
    if (descriptor) own = sh_mb_author_bytes(descriptor, len, &own_len, NULL);
    if (!own) goto done;
    sh_sha256_init(&s);
    sh_sha256_update(&s, "snapmap-plus tree 1\n", 20);
    sh_sha256_update(&s, own, own_len);
    sh_sha256_update(&s, "\n", 1);
    /* every folder of the mod (modauthor.h), and any other folder but a dot folder, whose files the build reads or
     * names in its cause */
    assets = mb_wjoin(root, L"*");
    if (assets) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(assets, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
        free(assets);
        while (h != INVALID_HANDLE_VALUE) {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.') {
                wchar_t *sub = mb_wjoin(root, fd.cFileName);
                char *rel = sh_mb_utf8(fd.cFileName);
                if (rel) mb_lower(rel);
                if (sub && rel) mb_tree_walk(&l, sub, rel);
                else l.failed = 1;
                free(sub);
                free(rel);
            }
            if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
        }
    } else l.failed = 1;
    if (l.failed) goto done;
    mb_tree_stat(&l);
    if (l.n > 1) qsort(l.e, l.n, sizeof *l.e, mb_tent_cmp);
    for (i = 0; i < l.n; i++) {
        char meta[64];
        int n = _snprintf_s(meta, sizeof meta, _TRUNCATE, " %llu %llu\n", l.e[i].size, l.e[i].mtime);
        sh_sha256_update(&s, l.e[i].rel, strlen(l.e[i].rel));
        if (n > 0) sh_sha256_update(&s, meta, (size_t)n);
    }
    sh_sha256_hex(&s, out, SH_MB_HASH_HEX);
    ok = 1;
    if (times && !times->times && l.n && (times->times = (mb_time *)calloc(l.n, sizeof *times->times)) != NULL) {
        for (i = 0; i < l.n; i++) {
            mb_lower(l.e[i].rel);
            times->times[i].path = l.e[i].rel;
            times->times[i].size = l.e[i].size;
            times->times[i].mtime = l.e[i].mtime;
            l.e[i].rel = NULL;
        }
        times->ntimes = l.n;
        qsort(times->times, times->ntimes, sizeof *times->times, mb_time_cmp);
    }
done:
    for (i = 0; i < l.n; i++) { free(l.e[i].rel); free(l.e[i].full); }
    free(l.e);
    free(own);
    free(text);
    free(root);
    return ok;
}

int sh_mb_tree_hash(const char *folder, char out[SH_MB_HASH_HEX + 1])
{
    return mb_tree_hash(folder, NULL, 0, out, NULL);
}

/* ---------------------------------------------------- product record ---- */

/* The mods folder's named lock (store_lock.h), shared by every process that writes the folder or its record.
 * One mutex per folder serves both the store lock (modlibrary_lock) and the record lock below; it is recursive
 * within a thread, so a store step that writes the record holds it once more. Handles are opened once per
 * folder and kept. */
static SRWLOCK g_lock_open = SRWLOCK_INIT;
static struct { wchar_t name[64]; HANDLE h; } g_lock_handles[32];
static unsigned g_lock_next;
static volatile LONG g_lock_waiting;   /* threads of this process waiting for it now */
static volatile LONG g_lock_waits;     /* waits so far */

void *sh_mb_store_mutex(const char *mods_root)
{
    wchar_t *w = mods_root && mods_root[0] ? sh_mb_wpath(mods_root) : NULL, name[64];
    HANDLE h = NULL;
    unsigned i;
    int named = w && sh_store_lock_name(w, name, 64);
    free(w);
    if (!named) return NULL;
    AcquireSRWLockExclusive(&g_lock_open);
    for (i = 0; i < 32 && !h; i++) if (g_lock_handles[i].h && !wcscmp(g_lock_handles[i].name, name)) h = g_lock_handles[i].h;
    if (!h && (h = CreateMutexW(NULL, FALSE, name)) != NULL) {
        /* Only a test walks more than 32 folders; an older handle stays open,
         * since a thread may still hold it. */
        i = g_lock_next++ % 32;
        wcscpy_s(g_lock_handles[i].name, 64, name);
        g_lock_handles[i].h = h;
    }
    ReleaseSRWLockExclusive(&g_lock_open);
    return h;
}

void sh_mb_store_wait(void *h)
{
    DWORD w = WaitForSingleObject(h, 0);
    if (w == WAIT_TIMEOUT) {
        /* The waiting count is raised before the wait count, so a holder that
         * sees a new wait always finds the waiter (modlibrary.c's yield). */
        InterlockedIncrement(&g_lock_waiting);
        InterlockedIncrement(&g_lock_waits);
        backend_log("MODS: store: waiting for another store operation to finish (an install, a download or a build)");
        w = WaitForSingleObject(h, INFINITE);
        InterlockedDecrement(&g_lock_waiting);
    }
    if (w == WAIT_ABANDONED)
        backend_log("MODS: store: another Snapmap+ process ended while it was changing the mods folder; continuing");
}

long sh_mb_store_waiting(void) { return InterlockedCompareExchange(&g_lock_waiting, 0, 0); }
unsigned sh_mb_store_waits(void) { return (unsigned)InterlockedCompareExchange(&g_lock_waits, 0, 0); }

static __declspec(thread) HANDLE t_rec_held;
static __declspec(thread) LONG   t_rec_depth;

void sh_mb_record_lock(const char *mods_root)
{
    HANDLE h;
    if (t_rec_depth > 0) { t_rec_depth++; return; }
    h = sh_mb_store_mutex(mods_root);
    if (h) sh_mb_store_wait(h);
    else backend_log("MODS: record: the mods folder's lock could not be opened; the record is read and written unguarded");
    t_rec_held = h;
    t_rec_depth = 1;
}

void sh_mb_record_unlock(void)
{
    if (t_rec_depth <= 0) return;
    if (--t_rec_depth == 0 && t_rec_held) {
        HANDLE h = t_rec_held;
        t_rec_held = NULL;
        ReleaseMutex(h);
    }
}

static wchar_t *mb_record_path(const char *mods_root)
{
    char *path;
    wchar_t *w;
    if (!mods_root || !mods_root[0]) return NULL;
    if (!(path = sh_textf("%s\\" SH_MB_RECORD_FILE, mods_root))) return NULL;
    w = sh_mb_wpath(path);
    free(path);
    return w;
}

/* The record's root object: *state 1 read, 0 absent, -1 the file cannot be read (`why` says why), -2 it is
 * not a JSON object. Another program holding the file without read sharing (a backup tool, an editor, a
 * scanner) is waited for, up to a second. */
/* `why` holds a short phrase of its own (no name): MB_REC_WHY bytes. */
#define MB_REC_WHY 96
static mbj *mb_record_read(const wchar_t *path, int *state, char why[MB_REC_WHY])
{
    unsigned char *text = NULL;
    size_t len = 0;
    mbj *root;
    DWORD err = 0;
    int attempt;
    *state = 0;
    if (!path || GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return NULL;
    for (attempt = 0; attempt < 20; attempt++) {
        SetLastError(ERROR_SUCCESS);
        text = mb_read_wfile(path, MB_ANY_SIZE, &len);
        if (text) break;
        err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION) break;
        Sleep(50);
    }
    if (!text) {
        *state = -1;
        if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION)
            _snprintf_s(why, MB_REC_WHY, _TRUNCATE, "another program has it open");
        else _snprintf_s(why, MB_REC_WHY, _TRUNCATE, "Windows error %lu", err);
        return NULL;
    }
    root = mbj_parse((const char *)text, len, NULL);
    free(text);
    if (!root || root->t != MBJ_OBJ) { mbj_free(root); *state = -2; return NULL; }
    *state = 1;
    return root;
}

static void mb_rec_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    backend_log(line ? line : "MODS: record: a line could not be written (out of memory)");
    free(line);
}

/* The sentence a caller shows the player about the last record read or write
 * this thread could not make: the file and the next step. */
static __declspec(thread) char *g_rec_why;

static void mb_rec_why(const char *name, const char *why)
{
    char *text = sh_text("Snapmap+'s record of your mods could not be saved; close any program that holds files in "
                         "your mods folder, then try again.");
    mb_rec_log("MODS: record: %s could not be used (%s)", name ? name : SH_MB_RECORD_FILE,
               why && why[0] ? why : "it could not be read");
    if (!text) return;
    free(g_rec_why);
    g_rec_why = text;
}

void sh_mb_record_why_clear(void) { free(g_rec_why); g_rec_why = NULL; }

const char *sh_mb_record_why(void) { return g_rec_why; }

/* The record's path for a log line: UTF-8, without the \\?\ prefix (malloc'd). */
static char *mb_record_name(const wchar_t *path)
{
    char *u = sh_mb_utf8(path && !wcsncmp(path, L"\\\\?\\", 4) ? path + 4 : path);
    return u ? u : mb_strdup(SH_MB_RECORD_FILE);
}

/* Sections whose last read failed (root and section): a section read as
 * absent after a failure and written back would drop what it holds, so it
 * is not written until a read of it succeeds again. Under the record lock. */
#define MB_REC_FAILED_MAX 16
static unsigned long long g_rec_failed[MB_REC_FAILED_MAX];
static unsigned g_rec_failed_next;

static unsigned long long mb_rec_key(const char *mods_root, const char *section)
{
    unsigned long long h = 1469598103934665603ull;
    const char *p;
    for (p = mods_root; *p; p++) { h ^= (unsigned char)tolower((unsigned char)*p); h *= 1099511628211ull; }
    h ^= '|'; h *= 1099511628211ull;
    for (p = section; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ull; }
    return h ? h : 1;
}

static int mb_rec_failed_at(unsigned long long key)
{
    int i;
    for (i = 0; i < MB_REC_FAILED_MAX; i++) if (g_rec_failed[i] == key) return i;
    return -1;
}

int sh_mb_record_get(const char *mods_root, const char *section, char **json_out)
{
    wchar_t *path = mb_record_path(mods_root);
    mbj *root;
    const mbj *v;
    mb_buf o = {0};
    int state, r = 0, at;
    char why[MB_REC_WHY] = "";
    unsigned long long key;
    if (json_out) *json_out = NULL;
    if (!path || !section) { free(path); return -1; }
    key = mb_rec_key(mods_root, section);
    sh_mb_record_lock(mods_root);
    root = mb_record_read(path, &state, why);
    at = mb_rec_failed_at(key);
    if (state == -1) {
        char *name = mb_record_name(path);
        if (at < 0) g_rec_failed[g_rec_failed_next++ % MB_REC_FAILED_MAX] = key;
        mb_rec_log("MODS: record: cannot read %s (%s); its \"%s\" section is not written until it reads again",
                   name ? name : SH_MB_RECORD_FILE, why, section);
        mb_rec_why(name ? name : SH_MB_RECORD_FILE, why);
        free(name);
    } else if (at >= 0) g_rec_failed[at] = 0;
    sh_mb_record_unlock();
    free(path);
    if (state < 0) return -1;
    v = root ? mbj_get(root, section) : NULL;
    if (v && mbj_canon(v, &o, NULL) && !o.oom) {
        r = 1;
        if (json_out) { *json_out = o.p; o.p = NULL; }
    }
    free(o.p);
    mbj_free(root);
    return r;
}

int sh_mb_record_put(const char *mods_root, const char *section, const char *json)
{
    wchar_t *path = mb_record_path(mods_root), *dir;
    mbj *root, *value = NULL;
    mb_buf o = {0};
    char *pretty = NULL;
    size_t i;
    int state, placed = 0, ok = 0;
    char why[MB_REC_WHY] = "", *name;
    if (!path || !section || !section[0] || !strcmp(section, "format")) { free(path); return 0; }
    if (json && !(value = mbj_parse(json, strlen(json), NULL))) { free(path); return 0; }
    if (!(name = mb_record_name(path))) { mbj_free(value); free(path); return 0; }
    sh_mb_record_lock(mods_root);
    if (mb_rec_failed_at(mb_rec_key(mods_root, section)) >= 0) {
        /* The caller's text was built from a failed read: writing it would
         * replace what the section holds with less. */
        mb_rec_log("MODS: record: the \"%s\" section of %s was not written: its last read failed, and the write would "
                   "drop what it holds; it is written once it reads again", section, name);
        if (!g_rec_why) mb_rec_why(name, "it could not be read a moment ago");
        sh_mb_record_unlock();
        mbj_free(value);
        free(path);
        free(name);
        return 0;
    }
    root = mb_record_read(path, &state, why);
    if (state == -1) {
        mb_rec_log("MODS: record: the \"%s\" section of %s was not written: the record cannot be read (%s)", section, name,
                   why);
        mb_rec_why(name, why);
        sh_mb_record_unlock();
        mbj_free(value);
        free(path);
        free(name);
        return 0;
    }
    if (state < 0) {
        /* Never silently lost: the unreadable record is kept beside it. */
        size_t pn = wcslen(path) + 40;
        wchar_t *aside = (wchar_t *)malloc(sizeof(wchar_t) * pn);
        char *aname = NULL;
        DWORD err = ERROR_NOT_ENOUGH_MEMORY;
        int moved = 0;
        if (aside) {
            _snwprintf_s(aside, pn, _TRUNCATE, L"%s.unreadable-%lld", path, mb_now());
            aname = mb_record_name(aside);
            moved = MoveFileExW(path, aside, MOVEFILE_REPLACE_EXISTING) != 0;
            if (!moved) err = GetLastError();
        }
        if (moved) {
            mb_rec_log("MODS: record: %s is not valid JSON; it was kept as %s and a new record started (the published "
                       "maps' links and claims it held are in that file)", name, aname ? aname : "a file beside it");
        } else {
            mb_rec_log("MODS: record: the \"%s\" section of %s was not written: the record is not valid JSON and could not "
                       "be moved aside (Windows error %lu)", section, name, err);
            mb_rec_why(name, "it is not valid JSON and could not be moved aside");
        }
        free(aname);
        free(aside);
        if (!moved) {
            sh_mb_record_unlock();
            mbj_free(value);
            free(path);
            free(name);
            return 0;
        }
    }
    mb_puts(&o, "{\"format\":1");
    for (i = 0; root && i < root->count; i++) {
        const mbj *v = root->items[i];
        if (root->klen[i] == 6 && memcmp(root->keys[i], "format", 6) == 0) continue;
        if (root->klen[i] == strlen(section) && memcmp(root->keys[i], section, root->klen[i]) == 0) {
            placed = 1;
            if (!value) continue;
            v = value;
        }
        mb_put(&o, ",", 1);
        mb_put_jstr(&o, root->keys[i], root->klen[i]);
        mb_put(&o, ":", 1);
        if (!mbj_canon(v, &o, NULL)) o.oom = 1;
    }
    if (!placed && value) {
        mb_put(&o, ",", 1);
        mb_put_jcstr(&o, section);
        mb_put(&o, ":", 1);
        if (!mbj_canon(value, &o, NULL)) o.oom = 1;
    }
    mb_put(&o, "}", 1);
    if (!o.oom) pretty = mb_pretty(o.p, o.n);
    if (pretty) {
        /* The store folder may not exist yet (a claim before any install). */
        dir = (wchar_t *)malloc(sizeof(wchar_t) * (wcslen(path) + 1));
        if (dir) {
            wchar_t *slash;
            wcscpy_s(dir, wcslen(path) + 1, path);
            slash = wcsrchr(dir, L'\\');
            if (slash) { *slash = 0; CreateDirectoryW(dir, NULL); }
            free(dir);
        }
        ok = mb_write_wfile(path, pretty, strlen(pretty));
        if (!ok) {
            DWORD err = GetLastError();
            _snprintf_s(why, sizeof why, _TRUNCATE, err == ERROR_SHARING_VIOLATION || err == ERROR_ACCESS_DENIED
                        ? "another program has it open" : "Windows error %lu", err);
            mb_rec_log("MODS: record: the \"%s\" section of %s was not written (%s)", section, name, why);
            mb_rec_why(name, why);
        }
    }
    sh_mb_record_unlock();
    free(pretty);
    free(o.p);
    mbj_free(root);
    mbj_free(value);
    free(path);
    free(name);
    return ok;
}

