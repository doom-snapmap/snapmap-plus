/* script_store.c -- store.mod, store.map and store.player: a mod's saved data (script_store.h). The Lua calls run on
 * the script thread; one worker thread writes the files. Every store lives in g_stores under g_lock, and only the
 * worker frees one, so a pointer the script thread holds under the lock stays valid until it leaves the lock. No Lua
 * allocation is made while the lock is held, so a raised error never leaves it held. Pure half builds standalone under
 * SH_SCRIPT_PURE. */
#include <windows.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "script_store.h"
#include "script_runtime.h"
#include "../../third_party/lua/lauxlib.h"
#include "../../common/wide_path.h"

#define ST_MT_SCOPE "store_scope"
#define ST_MT_BUF   "sh.store.buffer"
#define ST_HEAD     "{\"version\":1,\"data\":{"
#define ST_TAIL     "}}"
#define ST_FRAME    (sizeof ST_HEAD - 1 + sizeof ST_TAIL - 1)
#define ST_SALT_MAX 63

static const char *const k_kind_name[SH_STORE_KINDS] = { "mod", "map", "player" };
static const size_t k_kind_cap[SH_STORE_KINDS] = { SH_STORE_MOD_CAP, SH_STORE_MAP_CAP, SH_STORE_PLAYER_CAP };

/* ------------------------------------------------------------- the stores */

typedef struct st_entry {
    char  *key, *val;            /* the key (validated: never escaped) and the value's JSON text */
    size_t klen, vlen;
} st_entry;

typedef struct st_store {
    char      salt[ST_SALT_MAX + 1];
    char      dir[ST_SALT_MAX + 16];             /* the salt, file-name safe */
    int       kind;
    char      map_id[SH_STORE_MAP_ID_MAX + 1];   /* "" for mod and player, and for a map without identity */
    st_entry *e;                                 /* sorted by key, byte-wise */
    int       n, cap;
    size_t    bytes;                             /* the size of the file these entries make */
    unsigned  gen;                               /* changes made; the worker clears dirty only when none was made
                                                  * while it wrote */
    unsigned char persistent;                    /* written to a file */
    unsigned char frozen;                        /* never written: the file could not be read or is newer */
    unsigned char dirty, evict, dead, failed_said;
} st_store;

static INIT_ONCE          g_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION   g_lock;
static CONDITION_VARIABLE g_cv, g_done_cv;
static st_store         **g_stores;
static int                g_nstores, g_capstores;
static HANDLE             g_thread;
static int                g_stop;
static unsigned           g_req, g_done;         /* flush requests made and passes finished */
static ULONGLONG          g_deadline;            /* the next periodic pass, 0 when nothing waits */
static sh_script_store_ops g_ops;
static wchar_t           *g_root;                /* the data folder, once known */
static int                g_root_state;          /* 0 not asked, 1 known, -1 unavailable */
static int                g_registered;
/* The script thread's view of this map (reset at map end). */
static int                g_map_state;           /* 0 not asked, 1 g_map_id holds it, -1 none */
static int                g_map_said;
static char               g_map_id[SH_STORE_MAP_ID_MAX + 1];

static BOOL CALLBACK st_init_once(PINIT_ONCE once, PVOID p, PVOID *ctx)
{
    (void)once; (void)p; (void)ctx;
    InitializeCriticalSection(&g_lock);
    InitializeConditionVariable(&g_cv);
    InitializeConditionVariable(&g_done_cv);
    return TRUE;
}

static void st_init(void) { InitOnceExecuteOnce(&g_once, st_init_once, NULL, NULL); }

static void st_log(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    if (!g_ops.log) return;
    va_start(ap, fmt);
    _vsnprintf_s(line, sizeof line, _TRUNCATE, fmt, ap);
    va_end(ap);
    g_ops.log(line);
}

static void st_free(st_store *s)
{
    int i;
    if (!s) return;
    for (i = 0; i < s->n; i++) { free(s->e[i].key); free(s->e[i].val); }
    free(s->e);
    free(s);
}

/* The position of `key` (found: 1) or where it goes (0). */
static int st_find(const st_store *s, const char *key, size_t klen, int *pos)
{
    int lo = 0, hi = s->n;
    while (lo < hi) {
        int mid = (lo + hi) / 2, c;
        size_t m = s->e[mid].klen < klen ? s->e[mid].klen : klen;
        c = memcmp(s->e[mid].key, key, m);
        if (!c) c = s->e[mid].klen < klen ? -1 : s->e[mid].klen > klen ? 1 : 0;
        if (!c) { *pos = mid; return 1; }
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    *pos = lo;
    return 0;
}

static size_t st_entry_bytes(size_t klen, size_t vlen) { return klen + 3 + vlen; }   /* "key":value */

/* The file size after putting a value of vlen bytes under `key`. */
static size_t st_bytes_after_put(const st_store *s, const char *key, size_t klen, size_t vlen)
{
    int pos;
    if (st_find(s, key, klen, &pos)) return s->bytes - s->e[pos].vlen + vlen;
    return s->bytes + st_entry_bytes(klen, vlen) + (s->n ? 1 : 0);
}

/* Put a value (taking `val`, malloc'd) under a copy of `key`. 0 when out of memory (val freed). */
static int st_put(st_store *s, const char *key, size_t klen, char *val, size_t vlen)
{
    int pos;
    if (st_find(s, key, klen, &pos)) {
        s->bytes = s->bytes - s->e[pos].vlen + vlen;
        free(s->e[pos].val);
        s->e[pos].val = val;
        s->e[pos].vlen = vlen;
        return 1;
    }
    if (s->n == s->cap) {
        int cap = s->cap ? s->cap * 2 : 8;
        st_entry *grown = (st_entry *)realloc(s->e, (size_t)cap * sizeof *grown);
        if (!grown) { free(val); return 0; }
        s->e = grown;
        s->cap = cap;
    }
    {
        char *k = (char *)malloc(klen + 1);
        if (!k) { free(val); return 0; }
        memcpy(k, key, klen);
        k[klen] = 0;
        memmove(s->e + pos + 1, s->e + pos, (size_t)(s->n - pos) * sizeof *s->e);
        s->e[pos].key = k;
        s->e[pos].klen = klen;
        s->e[pos].val = val;
        s->e[pos].vlen = vlen;
    }
    s->bytes += st_entry_bytes(klen, vlen) + (s->n ? 1 : 0);
    s->n++;
    return 1;
}

static int st_remove(st_store *s, const char *key, size_t klen)
{
    int pos;
    if (!st_find(s, key, klen, &pos)) return 0;
    s->n--;
    s->bytes -= st_entry_bytes(s->e[pos].klen, s->e[pos].vlen) + (s->n ? 1 : 0);
    free(s->e[pos].key);
    free(s->e[pos].val);
    memmove(s->e + pos, s->e + pos + 1, (size_t)(s->n - pos) * sizeof *s->e);
    return 1;
}

static void st_clear(st_store *s)
{
    int i;
    for (i = 0; i < s->n; i++) { free(s->e[i].key); free(s->e[i].val); }
    s->n = 0;
    s->bytes = ST_FRAME;
}

/* The file text: exactly s->bytes bytes, NUL-terminated. NULL when out of memory. */
static char *st_render(const st_store *s, size_t *len)
{
    char *t = (char *)malloc(s->bytes + 1), *p;
    int i;
    if (!t) return NULL;
    p = t;
    memcpy(p, ST_HEAD, sizeof ST_HEAD - 1); p += sizeof ST_HEAD - 1;
    for (i = 0; i < s->n; i++) {
        if (i) *p++ = ',';
        *p++ = '"';
        memcpy(p, s->e[i].key, s->e[i].klen); p += s->e[i].klen;
        *p++ = '"';
        *p++ = ':';
        memcpy(p, s->e[i].val, s->e[i].vlen); p += s->e[i].vlen;
    }
    memcpy(p, ST_TAIL, sizeof ST_TAIL - 1); p += sizeof ST_TAIL - 1;
    *p = 0;
    *len = (size_t)(p - t);
    return t;
}

/* ------------------------------------------------------------ file names */

static int st_name_byte(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
}

/* A name Windows reserves for a device (CON, NUL, COM1 ...), before any extension. */
static int st_reserved(const char *s)
{
    static const char *const k_dev[] = { "con", "prn", "aux", "nul" };
    size_t n = strcspn(s, ".");
    size_t i;
    if (n == 3)
        for (i = 0; i < 4; i++) if (!_strnicmp(s, k_dev[i], 3)) return 1;
    if (n == 4 && (!_strnicmp(s, "com", 3) || !_strnicmp(s, "lpt", 3)) && s[3] >= '1' && s[3] <= '9') return 1;
    return 0;
}

static uint32_t st_fnv(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; }
    return h;
}

/* The file-name form of `id`, after "<prefix>-" when prefix is not NULL (script_store.h). */
static int st_safe(const char *prefix, const char *id, char *out, size_t cap)
{
    size_t plen = prefix ? strlen(prefix) + 1 : 0, ilen, room, keep, i;
    int changed = 0;
    if (!id || !out || !cap) return 0;
    out[0] = 0;
    ilen = strlen(id);
    if (!ilen || cap < plen + 1 + 9 + 1) return 0;
    room = cap - 1 - plen;
    for (i = 0; i < ilen; i++) if (!st_name_byte((unsigned char)id[i])) changed = 1;
    if (!prefix && (id[0] == '.' || st_reserved(id))) changed = 1;
    if (id[ilen - 1] == '.') changed = 1;
    if (ilen > room) changed = 1;
    keep = changed ? (ilen < room - 9 ? ilen : room - 9) : ilen;
    if (prefix) { memcpy(out, prefix, plen - 1); out[plen - 1] = '-'; }
    for (i = 0; i < keep; i++) {
        unsigned char c = (unsigned char)id[i];
        out[plen + i] = st_name_byte(c) && !(i == 0 && !prefix && c == '.') ? (char)c : '_';
    }
    out[plen + keep] = 0;
    if (changed) _snprintf_s(out + plen + keep, cap - plen - keep, _TRUNCATE, "-%08x", (unsigned)st_fnv(id));
    return 1;
}

int sh_script_store_safe_name(const char *prefix, const char *id, char *out, size_t cap)
{
    return prefix && prefix[0] ? st_safe(prefix, id, out, cap) : 0;
}

int sh_script_store_pick_map_id(int launch, const char *launch_id, int editor_play, const char *edit_local_id,
                                const char *lobby_item, char *out, size_t cap)
{
    int has_launch = launch_id && launch_id[0], has_item = lobby_item && lobby_item[0];
    if (!out || !cap) return 0;
    out[0] = 0;
    if (launch == SH_STORE_LAUNCH_LOCAL && has_launch) return st_safe("local", launch_id, out, cap);
    if (launch == SH_STORE_LAUNCH_PUBLISHED && has_launch) return st_safe("item", launch_id, out, cap);
    if (launch == SH_STORE_LAUNCH_PUBLISHED && has_item) return st_safe("item", lobby_item, out, cap);
    if (editor_play && edit_local_id && edit_local_id[0]) return st_safe("local", edit_local_id, out, cap);
    if (has_item) return st_safe("item", lobby_item, out, cap);
    return 0;
}

/* <root>\store\<salt>\mod.json, player.json or maps\<map id>.json; make_dirs creates the folders on the way. */
static int st_path(const wchar_t *root, const st_store *s, wchar_t *out, size_t cap, int make_dirs)
{
    char leaf[SH_STORE_MAP_ID_MAX + 8];
    size_t n = wcslen(root);
    if (n + 1 > cap) return 0;
    memcpy(out, root, (n + 1) * sizeof *out);
    if (!sh_wpath_append(out, cap, L"store") || (make_dirs && !sh_wpath_ensure_dir(out))) return 0;
    if (!sh_wpath_append_utf8(out, cap, s->dir) || (make_dirs && !sh_wpath_ensure_dir(out))) return 0;
    if (s->kind == SH_STORE_MAP) {
        if (!sh_wpath_append(out, cap, L"maps") || (make_dirs && !sh_wpath_ensure_dir(out))) return 0;
        _snprintf_s(leaf, sizeof leaf, _TRUNCATE, "%s.json", s->map_id);
        return sh_wpath_append_utf8(out, cap, leaf) != 0;
    }
    return sh_wpath_append(out, cap, s->kind == SH_STORE_MOD ? L"mod.json" : L"player.json") != 0;
}

/* 1 read (text malloc'd, NUL-terminated), 0 no such file, -1 unreadable, -2 larger than SH_STORE_FILE_MAX. */
static int st_read_file(const wchar_t *path, char **text, size_t *len)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER size;
    char *buf;
    DWORD got;
    size_t at = 0;
    *text = NULL;
    *len = 0;
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? 0 : -1;
    }
    if (!GetFileSizeEx(h, &size)) { CloseHandle(h); return -1; }
    if (size.QuadPart > (LONGLONG)SH_STORE_FILE_MAX) { CloseHandle(h); return -2; }
    buf = (char *)malloc((size_t)size.QuadPart + 1);
    if (!buf) { CloseHandle(h); return -1; }
    while (at < (size_t)size.QuadPart) {
        if (!ReadFile(h, buf + at, (DWORD)((size_t)size.QuadPart - at), &got, NULL) || !got) break;
        at += got;
    }
    CloseHandle(h);
    if (at != (size_t)size.QuadPart) { free(buf); return -1; }
    buf[at] = 0;
    *text = buf;
    *len = at;
    return 1;
}

/* A temporary file beside `path`, then a replacing rename: the file is whole or untouched. */
static int st_write_file(const wchar_t *path, const char *text, size_t len)
{
    size_t n = wcslen(path);
    wchar_t *tmp = (wchar_t *)malloc((n + 5) * sizeof *tmp);
    HANDLE h;
    DWORD put;
    size_t at = 0;
    int ok;
    if (!tmp) return 0;
    memcpy(tmp, path, n * sizeof *tmp);
    memcpy(tmp + n, L".tmp", 5 * sizeof *tmp);
    h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { free(tmp); return 0; }
    while (at < len) {
        if (!WriteFile(h, text + at, (DWORD)(len - at), &put, NULL) || !put) break;
        at += put;
    }
    ok = at == len && FlushFileBuffers(h);
    CloseHandle(h);
    ok = ok && MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(tmp);
    free(tmp);
    return ok;
}

/* ------------------------------------------------------------------ JSON */

typedef struct st_buf {
    char  *p;
    size_t n, cap, limit;
    int    over;            /* the text passed `limit` */
    int    oom;
} st_buf;

static int sb_put(st_buf *b, const void *p, size_t n)
{
    if (!b) return 1;
    if (b->over || b->oom) return 0;
    if (b->n + n > b->limit) { b->over = 1; return 0; }
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 64;
        char *grown;
        while (cap < b->n + n + 1) cap *= 2;
        if (cap > b->limit + 1) cap = b->limit + 1;
        grown = (char *)realloc(b->p, cap);
        if (!grown) { b->oom = 1; return 0; }
        b->p = grown;
        b->cap = cap;
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
    b->p[b->n] = 0;
    return 1;
}

static int sb_ch(st_buf *b, char c) { return sb_put(b, &c, 1); }

/* The length of the UTF-8 sequence at p (a code point other than a surrogate, at most U+10FFFF), 0 when invalid. */
static size_t st_utf8_one(const unsigned char *p, const unsigned char *end)
{
    unsigned c = p[0], cp, min;
    size_t len, k;
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1F; min = 0x80; }
    else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0F; min = 0x800; }
    else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07; min = 0x10000; }
    else return 0;
    if ((size_t)(end - p) < len) return 0;
    for (k = 1; k < len; k++) {
        if ((p[k] & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (p[k] & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    return len;
}

static int st_utf8_ok(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s, *end = p + n;
    while (p < end) {
        size_t k = st_utf8_one(p, end);
        if (!k) return 0;
        p += k;
    }
    return 1;
}

/* A JSON string of s (already known to be UTF-8). */
static int st_put_string(st_buf *b, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    size_t i, run = 0;
    if (!sb_ch(b, '"')) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char esc[7];
        size_t elen = 0;
        if (c == '"' || c == '\\') { esc[0] = '\\'; esc[1] = (char)c; elen = 2; }
        else if (c < 0x20) {
            esc[0] = '\\';
            switch (c) {
            case '\b': esc[1] = 'b'; elen = 2; break;
            case '\f': esc[1] = 'f'; elen = 2; break;
            case '\n': esc[1] = 'n'; elen = 2; break;
            case '\r': esc[1] = 'r'; elen = 2; break;
            case '\t': esc[1] = 't'; elen = 2; break;
            default:
                esc[1] = 'u'; esc[2] = '0'; esc[3] = '0'; esc[4] = hex[c >> 4]; esc[5] = hex[c & 15]; elen = 6;
            }
        }
        if (!elen) continue;
        if (i > run && !sb_put(b, s + run, i - run)) return 0;
        if (!sb_put(b, esc, elen)) return 0;
        run = i + 1;
    }
    if (n > run && !sb_put(b, s + run, n - run)) return 0;
    return sb_ch(b, '"');
}

/* -------- Lua value -> JSON */

typedef struct st_enc {
    lua_State  *L;
    st_buf     *b;
    const char *call;       /* "store.mod:set" */
    char        err[256];   /* the sentence a refused value raises */
} st_enc;

typedef struct { const char *s; size_t n; } st_key;

static int st_key_cmp(const void *a, const void *b)
{
    const st_key *x = (const st_key *)a, *y = (const st_key *)b;
    size_t m = x->n < y->n ? x->n : y->n;
    int c = memcmp(x->s, y->s, m);
    return c ? c : x->n < y->n ? -1 : x->n > y->n ? 1 : 0;
}

static int st_enc_fail(st_enc *x, const char *fmt, ...)
{
    va_list ap;
    int n = _snprintf_s(x->err, sizeof x->err, _TRUNCATE, "%s ", x->call);
    va_start(ap, fmt);
    if (n > 0) _vsnprintf_s(x->err + n, sizeof x->err - (size_t)n, _TRUNCATE, fmt, ap);
    va_end(ap);
    return 0;
}

/* A number Lua reads back as the same float: the shortest of %.15g to %.17g that round-trips, with ".0" when it
 * would otherwise read as a whole number. */
static int st_put_float(st_enc *x, lua_Number v)
{
    char t[48];
    int prec;
    if (v != v || v == HUGE_VAL || v == -HUGE_VAL)
        return st_enc_fail(x, "cannot save inf or nan; a store keeps finite numbers");
    for (prec = 15; prec <= 17; prec++) {
        char *c;
        int same = 0;
        _snprintf_s(t, sizeof t, _TRUNCATE, "%.*g", prec, (double)v);
        for (c = t; *c; c++) if (*c == ',') *c = '.';
        if (!strpbrk(t, ".eE")) strcat_s(t, sizeof t, ".0");
        if (lua_stringtonumber(x->L, t)) {
            same = lua_tonumber(x->L, -1) == v;
            lua_pop(x->L, 1);
        }
        if (same) break;
    }
    return sb_put(x->b, t, strlen(t));
}

static int st_enc_value(st_enc *x, int idx, int depth);

static int st_enc_table(st_enc *x, int idx, int depth)
{
    lua_State *L = x->L;
    lua_Integer max = 0;
    size_t nint = 0, nstr = 0, nother = 0, i;
    if (depth >= SH_STORE_DEPTH_MAX)
        return st_enc_fail(x, "cannot save tables nested more than %d deep (or a table that holds itself)",
                           SH_STORE_DEPTH_MAX);
    luaL_checkstack(L, 8, "store value");
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        lua_pop(L, 1);
        if (lua_type(L, -1) == LUA_TSTRING) nstr++;
        else if (lua_isinteger(L, -1) && lua_tointeger(L, -1) >= 1) {
            nint++;
            if (lua_tointeger(L, -1) > max) max = lua_tointeger(L, -1);
        } else nother++;
    }
    if (nother || (nstr && nint))
        return st_enc_fail(x, "saves tables whose keys are all strings or are the indexes 1 to n, not a mix "
                              "or other keys");
    if (nint) {
        if ((lua_Integer)nint != max)
            return st_enc_fail(x, "saves lists without holes: the indexes run from 1 to n");
        if (!sb_ch(x->b, '[')) return 0;
        for (i = 1; i <= nint; i++) {
            int ok;
            if (i > 1 && !sb_ch(x->b, ',')) return 0;
            lua_rawgeti(L, idx, (lua_Integer)i);
            ok = st_enc_value(x, lua_gettop(L), depth + 1);
            lua_pop(L, 1);
            if (!ok) return 0;
        }
        return sb_ch(x->b, ']');
    }
    {
        /* the keys, anchored in a table of their own, sorted so equal tables give equal text */
        st_key *keys;
        int ktab, ok = 1;
        size_t k = 0;
        lua_createtable(L, (int)(nstr > 0x7FFFFFFF ? 0 : nstr), 0);
        ktab = lua_gettop(L);
        lua_pushnil(L);
        while (lua_next(L, idx)) {
            lua_pop(L, 1);
            if (lua_type(L, -1) != LUA_TSTRING || k == nstr) {
                lua_pop(L, 1);
                lua_settop(L, ktab - 1);
                return st_enc_fail(x, "found a table that changed while it was being saved");
            }
            lua_pushvalue(L, -1);
            lua_rawseti(L, ktab, (lua_Integer)++k);
        }
        if (k != nstr) { lua_settop(L, ktab - 1); return st_enc_fail(x, "found a table that changed while it was being saved"); }
        keys = (st_key *)lua_newuserdatauv(L, (nstr ? nstr : 1) * sizeof *keys, 0);
        for (i = 0; i < nstr; i++) {
            lua_rawgeti(L, ktab, (lua_Integer)i + 1);
            keys[i].s = lua_tolstring(L, -1, &keys[i].n);   /* kept alive by ktab */
            lua_pop(L, 1);
            if (!st_utf8_ok(keys[i].s, keys[i].n)) {
                lua_settop(L, ktab - 1);
                return st_enc_fail(x, "saves text that is UTF-8; a table key is not");
            }
        }
        qsort(keys, nstr, sizeof *keys, st_key_cmp);
        ok = sb_ch(x->b, '{');
        for (i = 0; ok && i < nstr; i++) {
            if (i && !(ok = sb_ch(x->b, ','))) break;
            if (!(ok = st_put_string(x->b, keys[i].s, keys[i].n) && sb_ch(x->b, ':'))) break;
            lua_pushlstring(L, keys[i].s, keys[i].n);
            lua_rawget(L, idx);
            ok = st_enc_value(x, lua_gettop(L), depth + 1);
            lua_pop(L, 1);
        }
        lua_settop(L, ktab - 1);
        return ok && sb_ch(x->b, '}');
    }
}

static int st_enc_value(st_enc *x, int idx, int depth)
{
    lua_State *L = x->L;
    switch (lua_type(L, idx)) {
    case LUA_TBOOLEAN:
        return lua_toboolean(L, idx) ? sb_put(x->b, "true", 4) : sb_put(x->b, "false", 5);
    case LUA_TNUMBER:
        if (lua_isinteger(L, idx)) {
            char t[32];
            _snprintf_s(t, sizeof t, _TRUNCATE, "%lld", (long long)lua_tointeger(L, idx));
            return sb_put(x->b, t, strlen(t));
        }
        return st_put_float(x, lua_tonumber(L, idx));
    case LUA_TSTRING: {
        size_t n;
        const char *s = lua_tolstring(L, idx, &n);
        if (!st_utf8_ok(s, n)) return st_enc_fail(x, "saves text that is UTF-8; this text is not");
        return st_put_string(x->b, s, n);
    }
    case LUA_TTABLE:
        return st_enc_table(x, idx, depth);
    case LUA_TNIL:
        return st_enc_fail(x, "cannot save nil inside a list; a list holds values from 1 to n");
    default:
        return st_enc_fail(x, "cannot save a %s; a store keeps nil, booleans, numbers, text and tables of these",
                           luaL_typename(L, idx));
    }
}

/* -------- JSON -> checked and compact text (a file's content) */

typedef struct st_in { const unsigned char *p, *end; } st_in;

static void st_ws(st_in *in)
{
    while (in->p < in->end && (*in->p == ' ' || *in->p == '\t' || *in->p == '\n' || *in->p == '\r')) in->p++;
}

static int st_hex4(const unsigned char *p, const unsigned char *end, unsigned *out)
{
    unsigned v = 0;
    int i;
    if (end - p < 4) return 0;
    for (i = 0; i < 4; i++) {
        unsigned c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return 0;
    }
    *out = v;
    return 1;
}

/* A string at in->p (at its quote), copied whole with its quotes and escapes. */
static int st_scan_string(st_in *in, st_buf *out)
{
    const unsigned char *start = in->p;
    if (in->p >= in->end || *in->p != '"') return 0;
    in->p++;
    while (in->p < in->end) {
        unsigned c = *in->p;
        if (c == '"') { in->p++; return sb_put(out, start, (size_t)(in->p - start)); }
        if (c < 0x20) return 0;
        if (c == '\\') {
            unsigned u, lo;
            if (++in->p >= in->end) return 0;
            c = *in->p;
            if (c == 'u') {
                if (!st_hex4(in->p + 1, in->end, &u)) return 0;
                in->p += 5;
                if (u >= 0xDC00 && u <= 0xDFFF) return 0;
                if (u >= 0xD800 && u <= 0xDBFF) {
                    if (in->end - in->p < 6 || in->p[0] != '\\' || in->p[1] != 'u' ||
                        !st_hex4(in->p + 2, in->end, &lo) || lo < 0xDC00 || lo > 0xDFFF) return 0;
                    in->p += 6;
                }
                continue;
            }
            if (c != '"' && c != '\\' && c != '/' && c != 'b' && c != 'f' && c != 'n' && c != 'r' && c != 't') return 0;
            in->p++;
            continue;
        }
        {
            size_t k = st_utf8_one(in->p, in->end);
            if (!k) return 0;
            in->p += k;
        }
    }
    return 0;
}

static int st_digit(st_in *in) { return in->p < in->end && *in->p >= '0' && *in->p <= '9'; }

static int st_scan_number(st_in *in, st_buf *out)
{
    const unsigned char *s = in->p;
    if (in->p < in->end && *in->p == '-') in->p++;
    if (!st_digit(in)) return 0;
    if (*in->p == '0') in->p++;
    else while (st_digit(in)) in->p++;
    if (in->p < in->end && *in->p == '.') {
        in->p++;
        if (!st_digit(in)) return 0;
        while (st_digit(in)) in->p++;
    }
    if (in->p < in->end && (*in->p == 'e' || *in->p == 'E')) {
        in->p++;
        if (in->p < in->end && (*in->p == '+' || *in->p == '-')) in->p++;
        if (!st_digit(in)) return 0;
        while (st_digit(in)) in->p++;
    }
    if (in->p - s > 40) return 0;
    return sb_put(out, s, (size_t)(in->p - s));
}

static int st_scan_word(st_in *in, st_buf *out, const char *word)
{
    size_t n = strlen(word);
    if ((size_t)(in->end - in->p) < n || memcmp(in->p, word, n)) return 0;
    in->p += n;
    return sb_put(out, word, n);
}

/* One value, checked and copied without white space; depth is the tables it is inside. */
static int st_scan_value(st_in *in, st_buf *out, int depth)
{
    st_ws(in);
    if (in->p >= in->end) return 0;
    switch (*in->p) {
    case '"': return st_scan_string(in, out);
    case 't': return st_scan_word(in, out, "true");
    case 'f': return st_scan_word(in, out, "false");
    case 'n': return st_scan_word(in, out, "null");
    case '{': case '[': {
        unsigned char close = *in->p == '{' ? '}' : ']';
        if (depth >= SH_STORE_DEPTH_MAX || !sb_ch(out, (char)*in->p)) return 0;
        in->p++;
        st_ws(in);
        if (in->p < in->end && *in->p == close) { in->p++; return sb_ch(out, (char)close); }
        for (;;) {
            if (close == '}') {
                st_ws(in);
                if (!st_scan_string(in, out)) return 0;
                st_ws(in);
                if (in->p >= in->end || *in->p != ':' || !sb_ch(out, ':')) return 0;
                in->p++;
            }
            if (!st_scan_value(in, out, depth + 1)) return 0;
            st_ws(in);
            if (in->p >= in->end) return 0;
            if (*in->p == ',') { in->p++; if (!sb_ch(out, ',')) return 0; continue; }
            if (*in->p == close) { in->p++; return sb_ch(out, (char)close); }
            return 0;
        }
    }
    default: return st_scan_number(in, out);
    }
}

static int st_key_ok(const char *k, size_t n)
{
    size_t i;
    if (!n || n > SH_STORE_KEY_MAX) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)k[i];
        if (c < 0x20 || c > 0x7E || c == '"' || c == '\\') return 0;
    }
    return 1;
}

/* A file's text into s: 1 read, 0 not a store file, 2 written by a newer Snapmap+. *dropped counts keys the key rule
 * refuses (left out). */
static int st_parse_file(st_store *s, const char *text, size_t len, int *dropped)
{
    st_in in;
    int have_version = 0;
    long long version = 0;
    *dropped = 0;
    in.p = (const unsigned char *)text;
    in.end = in.p + len;
    if (len >= 3 && in.p[0] == 0xEF && in.p[1] == 0xBB && in.p[2] == 0xBF) in.p += 3;
    st_ws(&in);
    if (in.p >= in.end || *in.p != '{') return 0;
    in.p++;
    st_ws(&in);
    if (in.p < in.end && *in.p == '}') return 0;   /* no version */
    for (;;) {
        const unsigned char *k0;
        size_t kn;
        st_ws(&in);
        k0 = in.p;
        if (!st_scan_string(&in, NULL)) return 0;
        kn = (size_t)(in.p - k0);
        st_ws(&in);
        if (in.p >= in.end || *in.p != ':') return 0;
        in.p++;
        st_ws(&in);
        if (kn == 9 && !memcmp(k0, "\"version\"", 9)) {
            st_buf num;
            memset(&num, 0, sizeof num);
            num.limit = 64;
            if (!st_scan_number(&in, &num) || strpbrk(num.p, ".eE-")) { free(num.p); return 0; }
            version = num.n > 18 ? 1000 : _atoi64(num.p);
            free(num.p);
            have_version = 1;
        } else if (kn == 6 && !memcmp(k0, "\"data\"", 6)) {
            if (in.p >= in.end || *in.p != '{') return 0;
            in.p++;
            st_ws(&in);
            if (in.p < in.end && *in.p == '}') in.p++;
            else for (;;) {
                const unsigned char *d0;
                size_t dn;
                st_buf val;
                st_ws(&in);
                d0 = in.p;
                if (!st_scan_string(&in, NULL)) return 0;
                dn = (size_t)(in.p - d0);
                st_ws(&in);
                if (in.p >= in.end || *in.p != ':') return 0;
                in.p++;
                memset(&val, 0, sizeof val);
                val.limit = SH_STORE_FILE_MAX;
                if (!st_scan_value(&in, &val, 0)) { free(val.p); return 0; }
                if (val.n == 4 && !memcmp(val.p, "null", 4)) free(val.p);
                else if (!st_key_ok((const char *)d0 + 1, dn - 2)) { (*dropped)++; free(val.p); }
                else if (!st_put(s, (const char *)d0 + 1, dn - 2, val.p, val.n)) return 0;
                st_ws(&in);
                if (in.p >= in.end) return 0;
                if (*in.p == ',') { in.p++; continue; }
                if (*in.p == '}') { in.p++; break; }
                return 0;
            }
        } else if (!st_scan_value(&in, NULL, 0)) return 0;
        st_ws(&in);
        if (in.p >= in.end) return 0;
        if (*in.p == ',') { in.p++; continue; }
        if (*in.p == '}') { in.p++; break; }
        return 0;
    }
    st_ws(&in);
    if (in.p != in.end || !have_version || version < 1) return 0;
    return version > 1 ? 2 : 1;
}

/* -------- JSON (as stored: checked) -> Lua */

static void st_push_value(lua_State *L, st_in *in);

static void st_push_string(lua_State *L, st_in *in)
{
    luaL_Buffer b;
    const unsigned char *run;
    luaL_buffinit(L, &b);
    in->p++;                                   /* the opening quote */
    run = in->p;
    while (in->p < in->end && *in->p != '"') {
        unsigned u, lo;
        char utf[4];
        size_t n = 0;
        if (*in->p != '\\') { in->p++; continue; }
        luaL_addlstring(&b, (const char *)run, (size_t)(in->p - run));
        in->p++;
        switch (*in->p) {
        case 'b': luaL_addchar(&b, '\b'); in->p++; break;
        case 'f': luaL_addchar(&b, '\f'); in->p++; break;
        case 'n': luaL_addchar(&b, '\n'); in->p++; break;
        case 'r': luaL_addchar(&b, '\r'); in->p++; break;
        case 't': luaL_addchar(&b, '\t'); in->p++; break;
        case 'u':
            u = 0;
            (void)st_hex4(in->p + 1, in->end, &u);
            in->p += 5;
            if (u >= 0xD800 && u <= 0xDBFF && st_hex4(in->p + 2, in->end, &lo)) {
                u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                in->p += 6;
            }
            if (u < 0x80) { utf[0] = (char)u; n = 1; }
            else if (u < 0x800) { utf[0] = (char)(0xC0 | (u >> 6)); utf[1] = (char)(0x80 | (u & 0x3F)); n = 2; }
            else if (u < 0x10000) {
                utf[0] = (char)(0xE0 | (u >> 12)); utf[1] = (char)(0x80 | ((u >> 6) & 0x3F));
                utf[2] = (char)(0x80 | (u & 0x3F)); n = 3;
            } else {
                utf[0] = (char)(0xF0 | (u >> 18)); utf[1] = (char)(0x80 | ((u >> 12) & 0x3F));
                utf[2] = (char)(0x80 | ((u >> 6) & 0x3F)); utf[3] = (char)(0x80 | (u & 0x3F)); n = 4;
            }
            luaL_addlstring(&b, utf, n);
            break;
        default: luaL_addchar(&b, (char)*in->p); in->p++; break;   /* " \ / */
        }
        run = in->p;
    }
    luaL_addlstring(&b, (const char *)run, (size_t)(in->p - run));
    if (in->p < in->end) in->p++;              /* the closing quote */
    luaL_pushresult(&b);
}

static void st_push_value(lua_State *L, st_in *in)
{
    luaL_checkstack(L, 4, "store value");
    if (in->p >= in->end) { lua_pushnil(L); return; }
    switch (*in->p) {
    case '"': st_push_string(L, in); return;
    case 't': in->p += 4; lua_pushboolean(L, 1); return;
    case 'f': in->p += 5; lua_pushboolean(L, 0); return;
    case 'n': in->p += 4; lua_pushnil(L); return;
    case '[': {
        lua_Integer i = 0;
        lua_newtable(L);
        in->p++;
        while (in->p < in->end && *in->p != ']') {
            st_push_value(L, in);
            ++i;
            if (lua_isnil(L, -1)) lua_pop(L, 1); else lua_rawseti(L, -2, i);
            if (in->p < in->end && *in->p == ',') in->p++;
        }
        if (in->p < in->end) in->p++;
        return;
    }
    case '{':
        lua_newtable(L);
        in->p++;
        while (in->p < in->end && *in->p == '"') {
            st_push_string(L, in);
            if (in->p < in->end && *in->p == ':') in->p++;
            st_push_value(L, in);
            if (lua_isnil(L, -1)) lua_pop(L, 2); else lua_rawset(L, -3);
            if (in->p < in->end && *in->p == ',') in->p++;
        }
        if (in->p < in->end) in->p++;
        return;
    default: {
        char t[48];
        size_t n = 0;
        while (in->p < in->end && n + 1 < sizeof t && (strchr("+-.eE", *in->p) || (*in->p >= '0' && *in->p <= '9')))
            t[n++] = (char)*in->p++;
        t[n] = 0;
        if (!lua_stringtonumber(L, t)) lua_pushnil(L);
        return;
    }
    }
}

/* ---------------------------------------------------------------- worker */

static int st_any_unwritten(void)
{
    int i;
    for (i = 0; i < g_nstores; i++)
        if (g_stores[i]->dirty && g_stores[i]->persistent && !g_stores[i]->frozen && !g_stores[i]->dead) return 1;
    return 0;
}

/* One pass over the stores, g_lock held (left around each file write). */
static void st_pass(wchar_t *path)
{
    int i;
    for (i = 0; i < g_nstores; i++) {
        st_store *s = g_stores[i];
        char *text;
        size_t len = 0;
        unsigned gen;
        int wrote;
        if (!s->dirty || !s->persistent || s->frozen || s->dead) continue;
        if (!g_root) continue;
        text = st_render(s, &len);
        gen = s->gen;
        wrote = text && st_path(g_root, s, path, SH_WPATH_MAX, 1);
        LeaveCriticalSection(&g_lock);
        wrote = wrote && st_write_file(path, text, len);
        free(text);
        EnterCriticalSection(&g_lock);
        if (wrote) {
            if (s->gen == gen) s->dirty = 0;
            s->failed_said = 0;
        } else if (!s->failed_said) {
            s->failed_said = 1;
            st_log("SCRIPTS: store.%s of mod %s could not be written; it is tried again in %u seconds",
                   k_kind_name[s->kind], s->salt, SH_STORE_FLUSH_MS / 1000u);
        }
    }
    /* what map end let go of, once written */
    for (i = g_nstores - 1; i >= 0; i--) {
        st_store *s = g_stores[i];
        if (s->dead || (s->evict && (!s->dirty || !s->persistent || s->frozen))) {
            g_stores[i] = g_stores[--g_nstores];
            st_free(s);
        }
    }
}

static DWORD WINAPI st_worker(LPVOID arg)
{
    wchar_t *path = (wchar_t *)malloc(SH_WPATH_MAX * sizeof *path);
    (void)arg;
    EnterCriticalSection(&g_lock);
    while (!g_stop) {
        ULONGLONG now = GetTickCount64();
        unsigned want = g_req;
        if (want == g_done && !(g_deadline && now >= g_deadline)) {
            DWORD wait = g_deadline ? (DWORD)(g_deadline - now) : INFINITE;
            SleepConditionVariableCS(&g_cv, &g_lock, wait);
            continue;
        }
        g_deadline = 0;
        if (path) st_pass(path);
        if (st_any_unwritten()) g_deadline = GetTickCount64() + SH_STORE_FLUSH_MS;
        g_done = want;
        WakeAllConditionVariable(&g_done_cv);
    }
    LeaveCriticalSection(&g_lock);
    free(path);
    return 0;
}

/* g_lock held. */
static int st_ensure_worker(void)
{
    if (g_thread) return 1;
    g_stop = 0;
    g_thread = CreateThread(NULL, 0, st_worker, NULL, 0, NULL);
    return g_thread != NULL;
}

/* g_lock held. */
static void st_mark_dirty(st_store *s)
{
    s->gen++;
    s->dirty = 1;
    if (!s->persistent || s->frozen) return;
    if (!g_deadline) {
        g_deadline = GetTickCount64() + SH_STORE_FLUSH_MS;
        if (st_ensure_worker()) WakeConditionVariable(&g_cv);
    }
}

int sh_script_store_flush(unsigned wait_ms)
{
    unsigned mine;
    int clean;
    st_init();
    EnterCriticalSection(&g_lock);
    if (!st_any_unwritten() && !g_nstores) { LeaveCriticalSection(&g_lock); return 1; }
    if (!st_ensure_worker()) { clean = !st_any_unwritten(); LeaveCriticalSection(&g_lock); return clean; }
    mine = ++g_req;
    WakeAllConditionVariable(&g_cv);
    if (wait_ms) {
        ULONGLONG end = GetTickCount64() + wait_ms;
        while ((int)(g_done - mine) < 0) {
            ULONGLONG now = GetTickCount64();
            if (now >= end) break;
            SleepConditionVariableCS(&g_done_cv, &g_lock, (DWORD)(end - now));
        }
    }
    clean = !st_any_unwritten();
    LeaveCriticalSection(&g_lock);
    return clean;
}

void sh_script_store_shutdown(void)
{
    HANDLE t;
    int i;
    st_init();
    (void)sh_script_store_flush(5000);
    EnterCriticalSection(&g_lock);
    t = g_thread;
    g_stop = 1;
    WakeAllConditionVariable(&g_cv);
    LeaveCriticalSection(&g_lock);
    if (t) {
        if (WaitForSingleObject(t, 5000) != WAIT_OBJECT_0) return;   /* still writing: leave everything to it */
        CloseHandle(t);
    }
    EnterCriticalSection(&g_lock);
    g_thread = NULL;
    g_stop = 0;
    for (i = 0; i < g_nstores; i++) st_free(g_stores[i]);
    free(g_stores);
    g_stores = NULL;
    g_nstores = g_capstores = 0;
    g_deadline = 0;
    g_req = g_done = 0;
    free(g_root);
    g_root = NULL;
    g_root_state = 0;
    LeaveCriticalSection(&g_lock);
    g_map_state = 0;
    g_map_said = 0;
    g_map_id[0] = 0;
}

void sh_script_store_set_ops(const sh_script_store_ops *ops)
{
    st_init();
    EnterCriticalSection(&g_lock);
    if (ops) g_ops = *ops; else memset(&g_ops, 0, sizeof g_ops);
    free(g_root);
    g_root = NULL;
    g_root_state = 0;
    LeaveCriticalSection(&g_lock);
}

/* --------------------------------------------------------- opening a store */

/* g_lock held. */
static st_store *st_lookup(const char *salt, int kind, const char *map_id)
{
    int i;
    for (i = 0; i < g_nstores; i++) {
        st_store *s = g_stores[i];
        if (!s->dead && s->kind == kind && !strcmp(s->salt, salt) && !strcmp(s->map_id, map_id)) return s;
    }
    return NULL;
}

/* g_lock held: the data folder, asked once. */
static const wchar_t *st_root(void)
{
    if (!g_root_state) {
        wchar_t *buf = (wchar_t *)malloc(SH_WPATH_MAX * sizeof *buf);
        g_root_state = -1;
        if (buf && g_ops.root && g_ops.root(buf, SH_WPATH_MAX) && buf[0]) {
            size_t n = wcslen(buf);
            while (n > 3 && (buf[n - 1] == L'\\' || buf[n - 1] == L'/')) buf[--n] = 0;
            g_root = (wchar_t *)malloc((n + 1) * sizeof *g_root);
            if (g_root) { memcpy(g_root, buf, (n + 1) * sizeof *g_root); g_root_state = 1; }
        }
        free(buf);
        if (g_root_state < 0) st_log("SCRIPTS: the Snapmap+ data folder is unknown; mod stores are kept in memory only");
    }
    return g_root;
}

/* A store read from its file (or empty, or memory only when root is NULL). NULL when out of memory. */
static st_store *st_load(const char *salt, int kind, const char *map_id, const wchar_t *root, const char *mod)
{
    st_store *s = (st_store *)calloc(1, sizeof *s);
    wchar_t *path;
    char *text = NULL;
    size_t len = 0;
    int rc, dropped = 0;
    if (!s) return NULL;
    strcpy_s(s->salt, sizeof s->salt, salt);
    if (!st_safe(NULL, salt, s->dir, sizeof s->dir)) { free(s); return NULL; }
    s->kind = kind;
    strcpy_s(s->map_id, sizeof s->map_id, map_id);
    s->bytes = ST_FRAME;
    if (!root) return s;
    path = (wchar_t *)malloc(SH_WPATH_MAX * sizeof *path);
    if (!path) { free(s); return NULL; }
    if (!st_path(root, s, path, SH_WPATH_MAX, 0)) {
        st_log("SCRIPTS: store.%s of %s is kept in memory only: its file name does not fit", k_kind_name[kind], mod);
        free(path);
        return s;
    }
    s->persistent = 1;
    rc = st_read_file(path, &text, &len);
    if (rc == 1) {
        rc = st_parse_file(s, text, len, &dropped);
        if (rc == 2) {
            st_clear(s);
            s->frozen = 1;
            st_log("SCRIPTS: store.%s of %s was saved by a newer Snapmap+; it is read as empty and left unchanged",
                   k_kind_name[kind], mod);
        } else if (rc == 1 && dropped) {
            st_log("SCRIPTS: store.%s of %s left out %d key(s) that are not 1 to %u printable characters",
                   k_kind_name[kind], mod, dropped, SH_STORE_KEY_MAX);
        }
        if (rc == 0) rc = -2;
    } else if (rc == -1) {
        s->frozen = 1;
        st_log("SCRIPTS: store.%s of %s could not be read; it starts empty and is not saved this time",
               k_kind_name[kind], mod);
    }
    if (rc == -2) {
        /* not a store file: set it aside whole, start empty */
        size_t n = wcslen(path);
        wchar_t *bad = (wchar_t *)malloc((n + 5) * sizeof *bad);
        st_clear(s);
        if (bad) {
            memcpy(bad, path, n * sizeof *bad);
            memcpy(bad + n, L".bad", 5 * sizeof *bad);
        }
        if (bad && MoveFileExW(path, bad, MOVEFILE_REPLACE_EXISTING)) {
            st_log("SCRIPTS: store.%s of %s was not a readable store file; it was set aside with the ending .bad "
                   "and starts empty", k_kind_name[kind], mod);
        } else {
            s->frozen = 1;
            st_log("SCRIPTS: store.%s of %s was not a readable store file and could not be set aside; it starts "
                   "empty and is not saved", k_kind_name[kind], mod);
        }
        free(bad);
    }
    free(text);
    free(path);
    return s;
}

/* The map's store identity, asked once per map on the script thread. */
static const char *st_map_id(void)
{
    if (!g_map_state) {
        size_t i, n;
        g_map_state = -1;
        g_map_id[0] = 0;
        if (g_ops.map_id && g_ops.map_id(g_map_id, sizeof g_map_id) && g_map_id[0]) {
            n = strlen(g_map_id);
            g_map_state = 1;
            for (i = 0; i < n; i++) if (!st_name_byte((unsigned char)g_map_id[i])) g_map_state = -1;
            if (g_map_id[0] == '.' || g_map_id[n - 1] == '.') g_map_state = -1;
        }
        if (g_map_state < 0) g_map_id[0] = 0;
    }
    if (g_map_state < 0 && !g_map_said) {
        g_map_said = 1;
        st_log("SCRIPTS: store.map is kept in memory until the map ends: this map has no saved or published identity");
    }
    return g_map_id;
}

/* The calling mod's store of `kind`, returned with g_lock held (the caller leaves it). NULL (lock held) when memory
 * ran out. */
static st_store *st_open(lua_State *L, int kind)
{
    const char *salt = sh_script_salt(L), *mod = sh_script_mod_name(L);
    const char *map_id = kind == SH_STORE_MAP ? st_map_id() : "";
    const wchar_t *root;
    wchar_t *root_copy = NULL;
    st_store *s;
    EnterCriticalSection(&g_lock);
    s = st_lookup(salt, kind, map_id);
    if (s) { s->evict = 0; return s; }
    root = kind == SH_STORE_MAP && !map_id[0] ? NULL : st_root();
    if (root) {
        size_t n = wcslen(root) + 1;
        root_copy = (wchar_t *)malloc(n * sizeof *root_copy);
        if (root_copy) memcpy(root_copy, root, n * sizeof *root_copy);
    }
    LeaveCriticalSection(&g_lock);
    s = (!root || root_copy) ? st_load(salt, kind, map_id, root_copy, mod && mod[0] ? mod : salt) : NULL;
    free(root_copy);
    EnterCriticalSection(&g_lock);
    if (!s) return NULL;
    if (g_nstores == g_capstores) {
        int cap = g_capstores ? g_capstores * 2 : 16;
        st_store **grown = (st_store **)realloc(g_stores, (size_t)cap * sizeof *grown);
        if (!grown) { st_free(s); return NULL; }
        g_stores = grown;
        g_capstores = cap;
    }
    g_stores[g_nstores++] = s;
    return s;
}

/* Map end: every store is let go once written; a map store without identity is forgotten. */
static void st_map_end(void)
{
    int i;
    st_init();
    EnterCriticalSection(&g_lock);
    for (i = 0; i < g_nstores; i++) {
        g_stores[i]->evict = 1;
        if (!g_stores[i]->persistent) g_stores[i]->dead = 1;
    }
    if (g_nstores && st_ensure_worker()) {
        ++g_req;
        WakeAllConditionVariable(&g_cv);
    }
    LeaveCriticalSection(&g_lock);
    g_map_state = 0;
    g_map_said = 0;
    g_map_id[0] = 0;
}

/* ------------------------------------------------------------- the calls */

static int st_buf_gc(lua_State *L)
{
    st_buf *b = (st_buf *)luaL_checkudata(L, 1, ST_MT_BUF);
    free(b->p);
    b->p = NULL;
    return 0;
}

static st_buf *st_buf_new(lua_State *L, size_t limit)
{
    st_buf *b = (st_buf *)lua_newuserdatauv(L, sizeof *b, 0);
    memset(b, 0, sizeof *b);
    b->limit = limit;
    luaL_setmetatable(L, ST_MT_BUF);
    return b;
}

/* The scope at argument 1 (SH_STORE_*); raises unless it is store.mod, store.map or store.player called with ':'. */
static int st_check_scope(lua_State *L, const char *call)
{
    int *u = (int *)luaL_testudata(L, 1, ST_MT_SCOPE);
    if (!u) sh_script_refuse(L, "\"%s\" is a call on a store, written store.mod:%s(...) with a colon", call, call);
    if (!sh_script_salt(L)) sh_script_refuse(L, "store.%s:%s is only for a mod's scripts", k_kind_name[*u], call);
    return *u;
}

static const char *st_check_key(lua_State *L, int kind, const char *call, size_t *len)
{
    const char *k;
    size_t n, i;
    if (lua_type(L, 2) != LUA_TSTRING)
        sh_script_refuse(L, "store.%s:%s needs a key (text) as its first value, got %s", k_kind_name[kind], call,
                         luaL_typename(L, 2));
    k = lua_tolstring(L, 2, &n);
    if (!n || n > SH_STORE_KEY_MAX)
        sh_script_refuse(L, "store.%s:%s needs a key of 1 to %u characters, got %u", k_kind_name[kind], call,
                         SH_STORE_KEY_MAX, (unsigned)n);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)k[i];
        if (c < 0x20 || c > 0x7E || c == '"' || c == '\\')
            sh_script_refuse(L, "store.%s:%s needs a key of printable ASCII characters without quotes or "
                                "backslashes", k_kind_name[kind], call);
    }
    *len = n;
    return k;
}

/* scope:get(key [, default]) */
static int l_store_get(lua_State *L)
{
    int kind = st_check_scope(L, "get"), pos, found = 0;
    size_t klen;
    const char *key = st_check_key(L, kind, "get", &klen);
    st_buf *b;
    st_store *s;
    lua_settop(L, 3);
    b = st_buf_new(L, SH_STORE_FILE_MAX);
    s = st_open(L, kind);
    if (s && st_find(s, key, klen, &pos)) {
        b->p = (char *)malloc(s->e[pos].vlen + 1);
        if (b->p) {
            memcpy(b->p, s->e[pos].val, s->e[pos].vlen);
            b->p[s->e[pos].vlen] = 0;
            b->n = s->e[pos].vlen;
            found = 1;
        }
    }
    LeaveCriticalSection(&g_lock);
    if (!s) return sh_script_refuse(L, "store.%s:get ran out of memory", k_kind_name[kind]);
    if (!found) { lua_pushvalue(L, 3); return 1; }
    {
        st_in in;
        in.p = (const unsigned char *)b->p;
        in.end = in.p + b->n;
        st_push_value(L, &in);
    }
    return 1;
}

/* scope:set(key, value) */
static int l_store_set(lua_State *L)
{
    int kind = st_check_scope(L, "set");
    size_t klen, after = 0, before = 0;
    const char *key = st_check_key(L, kind, "set", &klen);
    char call[32];
    st_enc x;
    st_buf *b;
    st_store *s;
    int frozen = 0, saved = 0;
    lua_settop(L, 3);
    if (lua_isnil(L, 3)) {
        s = st_open(L, kind);
        if (s && !s->frozen && st_remove(s, key, klen)) st_mark_dirty(s);
        LeaveCriticalSection(&g_lock);
        if (!s) return sh_script_refuse(L, "store.%s:set ran out of memory", k_kind_name[kind]);
        lua_pushboolean(L, 1);
        return 1;
    }
    _snprintf_s(call, sizeof call, _TRUNCATE, "store.%s:set", k_kind_name[kind]);
    b = st_buf_new(L, k_kind_cap[kind]);
    memset(&x, 0, sizeof x);
    x.L = L;
    x.b = b;
    x.call = call;
    if (!st_enc_value(&x, 3, 0)) {
        if (b->over) {
            lua_pushboolean(L, 0);
            lua_pushfstring(L, "the value takes more than the %d bytes store.%s holds", (int)k_kind_cap[kind],
                            k_kind_name[kind]);
            return 2;
        }
        if (b->oom) return sh_script_refuse(L, "%s ran out of memory", call);
        return sh_script_refuse(L, "%s", x.err);
    }
    s = st_open(L, kind);
    if (s) {
        frozen = s->frozen;
        before = s->bytes;
        after = st_bytes_after_put(s, key, klen, b->n);
        if (!frozen && (after <= k_kind_cap[kind] || after <= before)) {
            saved = st_put(s, key, klen, b->p, b->n) ? 1 : -1;
            b->p = NULL;                       /* the store owns it (or st_put freed it) */
            if (saved > 0) st_mark_dirty(s);
        }
    }
    LeaveCriticalSection(&g_lock);
    if (!s || saved < 0) return sh_script_refuse(L, "%s ran out of memory", call);
    if (saved) { lua_pushboolean(L, 1); return 1; }
    lua_pushboolean(L, 0);
    if (frozen) lua_pushfstring(L, "store.%s cannot be saved this time; the log says why", k_kind_name[kind]);
    else lua_pushfstring(L, "store.%s would take %d bytes, more than the %d it holds", k_kind_name[kind], (int)after,
                         (int)k_kind_cap[kind]);
    return 2;
}

/* scope:remove(key) */
static int l_store_remove(lua_State *L)
{
    int kind = st_check_scope(L, "remove"), held = 0;
    size_t klen;
    const char *key = st_check_key(L, kind, "remove", &klen);
    st_store *s = st_open(L, kind);
    if (s && !s->frozen && st_remove(s, key, klen)) { held = 1; st_mark_dirty(s); }
    LeaveCriticalSection(&g_lock);
    if (!s) return sh_script_refuse(L, "store.%s:remove ran out of memory", k_kind_name[kind]);
    lua_pushboolean(L, held);
    return 1;
}

/* scope:keys() */
static int l_store_keys(lua_State *L)
{
    int kind = st_check_scope(L, "keys"), i, n = 0, ok = 1;
    st_buf *b = st_buf_new(L, SH_STORE_FILE_MAX);
    st_store *s = st_open(L, kind);
    if (s) {
        for (i = 0; i < s->n && ok; i++) ok = sb_put(b, s->e[i].key, s->e[i].klen + 1);   /* with its NUL */
        n = s->n;
    }
    LeaveCriticalSection(&g_lock);
    if (!s || !ok) return sh_script_refuse(L, "store.%s:keys ran out of memory", k_kind_name[kind]);
    lua_createtable(L, n, 0);
    {
        const char *p = b->p;
        for (i = 0; i < n; i++) {
            size_t len = strlen(p);
            lua_pushlstring(L, p, len);
            lua_rawseti(L, -2, (lua_Integer)i + 1);
            p += len + 1;
        }
    }
    return 1;
}

/* scope:usage() */
static int l_store_usage(lua_State *L)
{
    int kind = st_check_scope(L, "usage");
    size_t bytes = 0;
    st_store *s = st_open(L, kind);
    if (s) bytes = s->bytes;
    LeaveCriticalSection(&g_lock);
    if (!s) return sh_script_refuse(L, "store.%s:usage ran out of memory", k_kind_name[kind]);
    lua_pushinteger(L, (lua_Integer)bytes);
    lua_pushinteger(L, (lua_Integer)k_kind_cap[kind]);
    return 2;
}

#include "script_api_core_store.gen.h"

static int st_scope_tostring(lua_State *L)
{
    int *u = (int *)luaL_checkudata(L, 1, ST_MT_SCOPE);
    lua_pushfstring(L, "store.%s", k_kind_name[*u]);
    return 1;
}

static int st_scope_newindex(lua_State *L)
{
    int *u = (int *)luaL_checkudata(L, 1, ST_MT_SCOPE);
    return sh_script_refuse(L, "store.%s cannot be changed; save a value with store.%s:set(key, value)",
                            k_kind_name[*u], k_kind_name[*u]);
}

static int st_global_newindex(lua_State *L)
{
    return sh_script_refuse(L, "%s", lua_tostring(L, lua_upvalueindex(1)));
}

/* Every state: the scope objects' metatable and the read-only global store. */
static void st_open_state(lua_State *L)
{
    const char *sentence = SH_API_NAMESPACES[SH_API_NS_STORE].readonly;
    int k;
    luaL_newmetatable(L, ST_MT_BUF);
    lua_pushcfunction(L, st_buf_gc);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);
    luaL_newmetatable(L, ST_MT_SCOPE);
    lua_newtable(L);
    sh_script_api_fill(L, SH_API_NS_STORE_SCOPE);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, st_scope_newindex);
    lua_setfield(L, -2, "__newindex");
    lua_pushcfunction(L, st_scope_tostring);
    lua_setfield(L, -2, "__tostring");
    lua_pushstring(L, ST_MT_SCOPE);
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);
    lua_newtable(L);                           /* the global: an empty proxy */
    lua_newtable(L);                           /* its metatable */
    lua_newtable(L);                           /* what it shows */
    for (k = 0; k < SH_STORE_KINDS; k++) {
        int *u = (int *)lua_newuserdatauv(L, sizeof *u, 0);
        *u = k;
        luaL_setmetatable(L, ST_MT_SCOPE);
        lua_setfield(L, -2, k_kind_name[k]);
    }
    lua_setfield(L, -2, "__index");
    lua_pushstring(L, sentence ? sentence : "store cannot be changed");
    lua_pushcclosure(L, st_global_newindex, 1);
    lua_setfield(L, -2, "__newindex");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_setmetatable(L, -2);
    lua_setglobal(L, "store");
}

void sh_script_store_register(void)
{
    st_init();
    if (g_registered) return;
    g_registered = 1;
    sh_script_api_add_rows(k_api_core_store, K_API_CORE_STORE_COUNT);
    sh_script_api_add_opener(st_open_state);
    sh_script_api_add_closer(st_map_end);
}

/* ============================================================ product side */
#ifndef SH_SCRIPT_PURE
#include "../backend_log.h"
#include "../../common/profile_dir.h"
#include "../modscope.h"
#include "../modserve.h"
#include "../modlobby.h"
#include "../rawmap.h"

static SRWLOCK g_note_lock = SRWLOCK_INIT;
static int     g_note_kind;
static char    g_note_id[128];

void sh_script_store_note_launch(int kind, const char *id)
{
    AcquireSRWLockExclusive(&g_note_lock);
    g_note_kind = kind;
    strncpy_s(g_note_id, sizeof g_note_id, id ? id : "", _TRUNCATE);
    ReleaseSRWLockExclusive(&g_note_lock);
}

static int prod_root(wchar_t *out, size_t cap)
{
    return sh_profile_long(out, cap) != 0;
}

static int prod_map_id(char *out, size_t cap)
{
    int launch = SH_STORE_LAUNCH_NONE, editor = 0;
    char id[128] = "", edit[96] = "", item[128] = "";
    if (sh_modscope_launch_active()) {
        AcquireSRWLockShared(&g_note_lock);
        launch = g_note_kind;
        strcpy_s(id, sizeof id, g_note_id);
        ReleaseSRWLockShared(&g_note_lock);
    }
    if (launch == SH_STORE_LAUNCH_NONE) {
        editor = sh_modserve_engine_in_play();
        if (editor) {
            char *unsaved = NULL;
            /* a reloaded rawmap holds a borrowed saved map's id until its first save: no identity yet */
            if (!sh_rawmap_open_unsaved(&unsaved)) (void)sh_rawmap_edit_local_id(edit, sizeof edit);
            free(unsaved);
        }
    }
    if (launch != SH_STORE_LAUNCH_LOCAL) (void)sh_modlobby_session_item(item, sizeof item);
    return sh_script_store_pick_map_id(launch, id, editor, edit, item, out, cap);
}

static void prod_log(const char *line) { backend_log(line); }

int sh_script_store_install(void)
{
    static const sh_script_store_ops ops = { prod_root, prod_map_id, prod_log };
    sh_script_store_set_ops(&ops);
    sh_script_store_register();
    return 1;
}

#endif /* SH_SCRIPT_PURE */
