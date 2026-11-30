/* modstock.c -- see modstock.h. Parses the installed game's two pindex files into one row table; a row's bytes are
 * one positional read, inflated when stored smaller than decoded, and loose files come from <doom>\base\<path>,
 * then <doom>\<path>. Nothing here writes a file. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/text.h"
#include "../common/wide_path.h"
#include "modstock.h"
#include "modbundle.h"
#include "modprog.h"
#include "raw_deflate.h"
#include "backend_log.h"

#define MST_CONTAINERS     2
#define MST_MAX_PINDEX     (64u << 20)
#define MST_MAX_ROWS       1000000u
#define MST_MAX_FIELD      4096u
#define MST_HEAD_STORED    2048u   /* stored bytes read first to decode a compressed row's head */
#define MST_FETCH_THREADS  16      /* readers of a build's candidate heads; a disk answers them together */
#define MST_FETCH_MIN      64u     /* fewer unread heads than this are left to the match itself */

/* Container order: SnapMap's own archive first, so a path both hold is named
 * by what SnapMap mounts; content found in either is accepted by its hash. */
static const char *const MST_CONTAINER[MST_CONTAINERS] = { "snap_gameresources", "gameresources" };

typedef struct mst_row {
    uint64_t hash;          /* FNV-1a 64 of the folded name */
    uint64_t offset;
    uint32_t name;          /* offset of the folded name in g_names */
    uint32_t size, zsize;   /* decoded and stored */
    uint32_t ext;           /* FNV-1a 32 of the folded extension */
    uint8_t container, selector;
} mst_row;

enum { MST_NEW = 0, MST_READY = 1, MST_FAILED = -1 };

static SRWLOCK g_lock = SRWLOCK_INIT;           /* the table and the root */
static volatile LONG g_state = MST_NEW;
static char *g_root;                            /* the game's folder (malloc'd), or NULL */
static mst_row *g_rows;
static uint32_t g_nrows;
static char *g_names;
static size_t g_names_len;
static uint32_t *g_by_name;                     /* row indices sorted by hash */
static uint32_t *g_by_size;                     /* row indices sorted by (size, ext, container, name) */
static unsigned char *g_slice_dup;              /* 1: an earlier row of g_by_size names the same slice */
static HANDLE g_files[MST_CONTAINERS][2];
static double g_load_ms;
static char *g_cause;                           /* why the table is unavailable (malloc'd), or NULL */

static SRWLOCK g_memo_lock = SRWLOCK_INIT;      /* the per-row SHA-256 and head memos */
static unsigned char (*g_sha)[32];
static unsigned char *g_sha_done;
static uint64_t *g_head;                        /* FNV-1a 64 of a row's first min(size, SH_MB_STOCK_HEAD) bytes */
static unsigned char *g_head_done;              /* 1 known, 2 the head could not be read */
static volatile LONG g_slices_hashed, g_heads_read, g_reads;
static volatile LONG64 g_bytes_hashed;

static __inline char mst_fold(char c)
{
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c == '\\' ? '/' : c;
}

static uint64_t mst_fnv64(const char *s, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    size_t i;
    for (i = 0; i < n; i++) { h ^= (unsigned char)mst_fold(s[i]); h *= 1099511628211ull; }
    return h;
}

static uint32_t mst_ext_hash(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i = n, k;
    while (i > 0 && s[i - 1] != '.' && s[i - 1] != '/') i--;
    if (i == 0 || s[i - 1] != '.') return 0;
    for (k = i; k < n; k++) { h ^= (unsigned char)mst_fold(s[k]); h *= 16777619u; }
    return h ? h : 1;
}

static int mst_name_eq(const char *folded, const char *s)
{
    for (;; folded++, s++) {
        if (*folded != mst_fold(*s)) return 0;
        if (!*folded) return 1;
    }
}

static unsigned mst_be32(const unsigned char *p)
{
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3];
}

static unsigned mst_le32(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

static double mst_now_ms(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

static void mst_hex(const unsigned char d[32], char out[SH_MB_HASH_HEX + 1])
{
    static const char hx[] = "0123456789abcdef";
    int i;
    for (i = 0; i < 32; i++) { out[2 * i] = hx[d[i] >> 4]; out[2 * i + 1] = hx[d[i] & 15]; }
    out[64] = 0;
}

static int mst_unhex(const char *s, unsigned char d[32])
{
    int i;
    if (!s || strlen(s) != SH_MB_HASH_HEX) return 0;
    for (i = 0; i < 64; i++) {
        char c = s[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return 0;
        if (i & 1) d[i / 2] |= (unsigned char)v;
        else d[i / 2] = (unsigned char)(v << 4);
    }
    return 1;
}

/* The folder of the running executable (malloc'd UTF-8), or NULL. */
static char *mst_default_root(void)
{
    DWORD cap = MAX_PATH, n;
    wchar_t *exe = NULL, *slash;
    char *out;
    /* GetModuleFileNameW fills the buffer when the path does not fit: grow
     * until it does (a long-path executable). */
    for (;;) {
        wchar_t *grown = (wchar_t *)realloc(exe, (size_t)cap * sizeof *exe);
        if (!grown) { free(exe); return NULL; }
        exe = grown;
        n = GetModuleFileNameW(NULL, exe, cap);
        if (!n) { free(exe); return NULL; }
        if (n < cap) break;
        if (cap >= (DWORD)SH_WPATH_MAX) { free(exe); return NULL; }
        cap *= 2;
    }
    slash = wcsrchr(exe, L'\\');
    if (!slash) { free(exe); return NULL; }
    *slash = 0;
    out = sh_mb_utf8(exe);
    free(exe);
    return out;
}

/* <root>\base\<name> (malloc'd), or NULL. */
static char *mst_base_path(const char *name, const char *ext)
{
    return sh_textf("%s\\base\\%s.%s", g_root ? g_root : "", name, ext);
}

static HANDLE mst_open_read(const char *path_utf8, int random)
{
    wchar_t *w = sh_mb_wpath(path_utf8);
    HANDLE h;
    if (!w) return INVALID_HANDLE_VALUE;
    h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                    random ? FILE_FLAG_RANDOM_ACCESS : FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    free(w);
    return h;
}

/* One positional read; safe on a handle shared by threads. */
static int mst_pread(HANDLE h, uint64_t offset, void *buf, uint32_t n)
{
    OVERLAPPED ov;
    DWORD got = 0;
    unsigned char *p = (unsigned char *)buf;
    while (n) {
        DWORD want = n > (1u << 30) ? (1u << 30) : n;
        memset(&ov, 0, sizeof ov);
        ov.Offset = (DWORD)offset;
        ov.OffsetHigh = (DWORD)(offset >> 32);
        if (!ReadFile(h, p, want, &got, &ov) || got != want) return 0;
        p += got;
        offset += got;
        n -= got;
    }
    return 1;
}

/* Buffers handed to a caller live on the process heap (modbundle.h read);
 * scratch buffers use the C heap. */
static void *mst_alloc(size_t n, int heap)
{
    return heap ? HeapAlloc(GetProcessHeap(), 0, n ? n : 1u) : malloc(n ? n : 1u);
}

static void mst_free(void *p, int heap)
{
    if (!p) return;
    if (heap) HeapFree(GetProcessHeap(), 0, p);
    else free(p);
}

static void mst_free_table(void)
{
    int c, s;
    for (c = 0; c < MST_CONTAINERS; c++)
        for (s = 0; s < 2; s++) {
            if (g_files[c][s] && g_files[c][s] != INVALID_HANDLE_VALUE) CloseHandle(g_files[c][s]);
            g_files[c][s] = NULL;
        }
    free(g_rows); g_rows = NULL; g_nrows = 0;
    free(g_names); g_names = NULL; g_names_len = 0;
    free(g_by_name); g_by_name = NULL;
    free(g_by_size); g_by_size = NULL;
    free(g_slice_dup); g_slice_dup = NULL;
    AcquireSRWLockExclusive(&g_memo_lock);
    free(g_sha); g_sha = NULL;
    free(g_sha_done); g_sha_done = NULL;
    free(g_head); g_head = NULL;
    free(g_head_done); g_head_done = NULL;
    ReleaseSRWLockExclusive(&g_memo_lock);
}

static int __cdecl mst_name_order(const void *a, const void *b)
{
    const mst_row *x = &g_rows[*(const uint32_t *)a], *y = &g_rows[*(const uint32_t *)b];
    if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
    if (x->container != y->container) return x->container < y->container ? -1 : 1;
    return *(const uint32_t *)a < *(const uint32_t *)b ? -1 : 1;
}

static int __cdecl mst_size_order(const void *a, const void *b)
{
    const mst_row *x = &g_rows[*(const uint32_t *)a], *y = &g_rows[*(const uint32_t *)b];
    int c;
    if (x->size != y->size) return x->size < y->size ? -1 : 1;
    if (x->ext != y->ext) return x->ext < y->ext ? -1 : 1;
    if (x->container != y->container) return x->container < y->container ? -1 : 1;
    c = strcmp(g_names + x->name, g_names + y->name);
    if (c) return c;
    return *(const uint32_t *)a < *(const uint32_t *)b ? -1 : 1;
}

/* Rows naming one slice (same archive, store and offset) under one
 * extension, in g_by_size order: all but the first are duplicates. */
typedef struct mst_slice_key { uint64_t offset; uint32_t ext, pos; uint8_t container, selector; } mst_slice_key;

static int __cdecl mst_slice_order(const void *a, const void *b)
{
    const mst_slice_key *x = (const mst_slice_key *)a, *y = (const mst_slice_key *)b;
    if (x->container != y->container) return x->container < y->container ? -1 : 1;
    if (x->selector != y->selector) return x->selector < y->selector ? -1 : 1;
    if (x->offset != y->offset) return x->offset < y->offset ? -1 : 1;
    if (x->ext != y->ext) return x->ext < y->ext ? -1 : 1;
    return x->pos < y->pos ? -1 : x->pos > y->pos;
}

static int mst_mark_slice_dups(void)
{
    mst_slice_key *k = (mst_slice_key *)malloc(sizeof(mst_slice_key) * (g_nrows ? g_nrows : 1));
    uint32_t i;
    g_slice_dup = (unsigned char *)calloc(g_nrows ? g_nrows : 1, 1);
    if (!k || !g_slice_dup) { free(k); return 0; }
    for (i = 0; i < g_nrows; i++) {
        const mst_row *r = &g_rows[g_by_size[i]];
        k[i].offset = r->offset; k[i].ext = r->ext; k[i].pos = i;
        k[i].container = r->container; k[i].selector = r->selector;
    }
    qsort(k, g_nrows, sizeof *k, mst_slice_order);
    for (i = 1; i < g_nrows; i++)
        if (k[i].container == k[i - 1].container && k[i].selector == k[i - 1].selector &&
            k[i].offset == k[i - 1].offset && k[i].ext == k[i - 1].ext)
            g_slice_dup[g_by_size[k[i].pos]] = 1;
    free(k);
    return 1;
}

static int mst_grow(void **p, size_t *cap, size_t need, size_t elem)
{
    size_t nc;
    void *g;
    if (need <= *cap) return 1;
    nc = *cap ? *cap : 4096;
    while (nc < need) nc *= 2;
    g = realloc(*p, nc * elem);
    if (!g) return 0;
    *p = g;
    *cap = nc;
    return 1;
}

/* pindex layout (13954591): 0x05 "SER", a big-endian length of the rest past 0x20, a big-endian row count at 0x20,
 * then per row 4 bytes, three length-prefixed (little-endian) ASCII strings (type, name, path) and 21 fixed bytes:
 * offset (be64), decoded size (be32), stored size (be32), four flag bytes, the selector (0 .resources, 1 .patch).
 * A row's name is its path, or its name when the path is empty. */
static int mst_parse_pindex(int container, const unsigned char *d, size_t len, size_t *rows_cap, size_t *names_cap)
{
    unsigned rows, r;
    size_t pos = 0x24;
    if (len < 0x24 || d[0] != 0x05 || memcmp(d + 1, "SER", 3) != 0 || mst_be32(d + 4) != len - 0x20) return 0;
    rows = mst_be32(d + 0x20);
    if (rows > MST_MAX_ROWS) return 0;
    for (r = 0; r < rows; r++) {
        const unsigned char *s[3];
        unsigned n[3], k, i;
        const unsigned char *fixed;
        const char *nm;
        unsigned nl;
        mst_row *row;
        if (len - pos < 4) return 0;
        pos += 4;
        for (k = 0; k < 3; k++) {
            if (len - pos < 4) return 0;
            n[k] = mst_le32(d + pos);
            pos += 4;
            if (n[k] > MST_MAX_FIELD || n[k] > len - pos) return 0;
            for (i = 0; i < n[k]; i++) if (d[pos + i] == 0 || d[pos + i] > 0x7e) return 0;
            s[k] = d + pos;
            pos += n[k];
        }
        if (len - pos < 21) return 0;
        fixed = d + pos;
        pos += 21;
        nm = (const char *)(n[2] ? s[2] : s[1]);
        nl = n[2] ? n[2] : n[1];
        if (!nl || fixed[20] > 1) continue;
        if (!mst_be32(fixed + 8)) continue;          /* no bytes: nothing a bundle file can equal */
        if (!mst_grow((void **)&g_rows, rows_cap, (size_t)g_nrows + 1, sizeof(mst_row)) ||
            !mst_grow((void **)&g_names, names_cap, g_names_len + nl + 1, 1) || g_names_len + nl + 1 > 0xffffffffu)
            return -1;
        row = &g_rows[g_nrows++];
        row->hash = mst_fnv64(nm, nl);
        row->ext = mst_ext_hash(nm, nl);
        row->name = (uint32_t)g_names_len;
        for (i = 0; i < nl; i++) g_names[g_names_len + i] = mst_fold(nm[i]);
        g_names[g_names_len + nl] = 0;
        g_names_len += nl + 1;
        row->offset = ((uint64_t)mst_be32(fixed) << 32) | mst_be32(fixed + 4);
        row->size = mst_be32(fixed + 8);
        row->zsize = mst_be32(fixed + 12);
        row->container = (uint8_t)container;
        row->selector = fixed[20];
    }
    return pos == len;
}

static unsigned char *mst_read_whole(const char *path, size_t max, size_t *len, int heap)
{
    HANDLE h = mst_open_read(path, 0);
    LARGE_INTEGER sz;
    unsigned char *buf;
    *len = 0;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || (unsigned long long)sz.QuadPart > max) { CloseHandle(h); return NULL; }
    buf = (unsigned char *)mst_alloc((size_t)sz.QuadPart, heap);
    if (!buf || !mst_pread(h, 0, buf, (uint32_t)sz.QuadPart)) { mst_free(buf, heap); CloseHandle(h); return NULL; }
    CloseHandle(h);
    *len = (size_t)sz.QuadPart;
    return buf;
}

/* Called with g_lock held exclusively. */
static void mst_load_locked(void)
{
    char *path;
    size_t rows_cap = 0, names_cap = 0;
    double t0 = mst_now_ms();
    int c, any = 0;
    uint32_t i;
    if (!g_root || !g_root[0]) { free(g_root); g_root = mst_default_root(); }
    for (c = 0; c < MST_CONTAINERS; c++) {
        size_t len = 0;
        unsigned char *d;
        int ok;
        path = mst_base_path(MST_CONTAINER[c], "pindex");
        d = path ? mst_read_whole(path, MST_MAX_PINDEX, &len, 0) : NULL;
        free(path);
        if (!d) continue;
        ok = mst_parse_pindex(c, d, len, &rows_cap, &names_cap);
        free(d);
        if (ok < 0) { sh_text_set(&g_cause, "out of memory reading the installed indexes"); goto fail; }
        if (!ok) { sh_text_set(&g_cause, "%s.pindex does not read as an index", MST_CONTAINER[c]); goto fail; }
        any = 1;
    }
    if (!any) {
        sh_text_set(&g_cause, "no installed index under %s\\base", g_root ? g_root : "the game's folder");
        goto fail;
    }
    g_by_name = (uint32_t *)malloc(sizeof(uint32_t) * (g_nrows ? g_nrows : 1));
    g_by_size = (uint32_t *)malloc(sizeof(uint32_t) * (g_nrows ? g_nrows : 1));
    if (!g_by_name || !g_by_size) { sh_text_set(&g_cause, "out of memory sorting the installed indexes"); goto fail; }
    for (i = 0; i < g_nrows; i++) g_by_name[i] = g_by_size[i] = i;
    qsort(g_by_name, g_nrows, sizeof(uint32_t), mst_name_order);
    qsort(g_by_size, g_nrows, sizeof(uint32_t), mst_size_order);
    if (!mst_mark_slice_dups()) { sh_text_set(&g_cause, "out of memory sorting the installed indexes"); goto fail; }
    g_load_ms = mst_now_ms() - t0;
    InterlockedExchange(&g_state, MST_READY);
    {
        char line[256];
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "MODS: stock: installed indexes read in %.1f ms (%u rows with bytes, %llu KiB held)", g_load_ms,
                    g_nrows, (unsigned long long)(g_nrows * (sizeof(mst_row) + 8ull) + g_names_len) >> 10);
        backend_log(line);
    }
    return;
fail:
    mst_free_table();
    InterlockedExchange(&g_state, MST_FAILED);
    {
        char *line = sh_textf("MODS: stock: installed content unavailable: %s", g_cause ? g_cause : "out of memory");
        backend_log(line ? line : "MODS: stock: installed content unavailable");
        free(line);
    }
}

static int mst_ready(void)
{
    LONG s = InterlockedCompareExchange(&g_state, 0, 0);
    if (s != MST_NEW) return s == MST_READY;
    AcquireSRWLockExclusive(&g_lock);
    if (InterlockedCompareExchange(&g_state, 0, 0) == MST_NEW) mst_load_locked();
    ReleaseSRWLockExclusive(&g_lock);
    return InterlockedCompareExchange(&g_state, 0, 0) == MST_READY;
}

static HANDLE mst_archive(const mst_row *r)
{
    HANDLE h = g_files[r->container][r->selector];
    if (h) return h;
    AcquireSRWLockExclusive(&g_lock);
    h = g_files[r->container][r->selector];
    if (!h) {
        char *path = mst_base_path(MST_CONTAINER[r->container], r->selector ? "patch" : "resources");
        h = path ? mst_open_read(path, 1) : INVALID_HANDLE_VALUE;
        free(path);
        g_files[r->container][r->selector] = h;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return h;
}

/* The decoded bytes of one row (malloc'd), or NULL. */
static unsigned char *mst_slice(const mst_row *r, int heap)
{
    HANDLE h;
    unsigned char *out, *stored;
    if (r->size > SH_MODSTOCK_MAX_SLICE || r->zsize > SH_MODSTOCK_MAX_SLICE || !r->zsize) return NULL;
    h = mst_archive(r);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    out = (unsigned char *)mst_alloc(r->size, heap);
    if (!out) return NULL;
    if (r->zsize == r->size) {
        if (!mst_pread(h, r->offset, out, r->size)) { mst_free(out, heap); return NULL; }
        return out;
    }
    stored = (unsigned char *)malloc(r->zsize);
    if (!stored || !mst_pread(h, r->offset, stored, r->zsize) ||
        sh_inflate_raw(stored, r->zsize, out, r->size) != r->size) {
        free(stored);
        mst_free(out, heap);
        return NULL;
    }
    free(stored);
    return out;
}

/* Remember a row's SHA-256. */
static void mst_memo_put(uint32_t index, const unsigned char sha[32])
{
    InterlockedIncrement(&g_slices_hashed);
    InterlockedAdd64(&g_bytes_hashed, g_rows[index].size);
    AcquireSRWLockExclusive(&g_memo_lock);
    if (!g_sha) {
        g_sha = (unsigned char (*)[32])malloc((size_t)g_nrows * 32u);
        g_sha_done = (unsigned char *)calloc(g_nrows ? g_nrows : 1, 1);
        if (!g_sha || !g_sha_done) { free(g_sha); free(g_sha_done); g_sha = NULL; g_sha_done = NULL; }
    }
    if (g_sha) { memcpy(g_sha[index], sha, 32); g_sha_done[index] = 1; }
    ReleaseSRWLockExclusive(&g_memo_lock);
}

static int mst_memo_get(uint32_t index, unsigned char out[32])
{
    int done = 0;
    AcquireSRWLockShared(&g_memo_lock);
    if (g_sha_done && g_sha_done[index]) { memcpy(out, g_sha[index], 32); done = 1; }
    ReleaseSRWLockShared(&g_memo_lock);
    return done;
}

/* The row's SHA-256 (computed once). Returns 1, or 0 when it cannot be read. */
static int mst_row_sha(uint32_t index, unsigned char out[32])
{
    unsigned char *bytes;
    char hex[SH_MB_HASH_HEX + 1];
    if (mst_memo_get(index, out)) return 1;
    bytes = mst_slice(&g_rows[index], 0);
    if (!bytes) return 0;
    sh_mb_sha256_hex(bytes, g_rows[index].size, hex);
    free(bytes);
    mst_unhex(hex, out);
    mst_memo_put(index, out);
    return 1;
}

static uint64_t mst_head_hash(const unsigned char *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    size_t i;
    for (i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

/* The hash of a row's head (its first min(size, SH_MB_STOCK_HEAD) decoded bytes), read through `h` from as little
 * of the archive as decodes them: 1, or 0 when they cannot be read. */
static int mst_read_head(HANDLE h, const mst_row *r, uint64_t *hash)
{
    unsigned char out[SH_MB_STOCK_HEAD];
    uint32_t want = r->size < SH_MB_STOCK_HEAD ? r->size : SH_MB_STOCK_HEAD, take;
    if (r->size > SH_MODSTOCK_MAX_SLICE || r->zsize > SH_MODSTOCK_MAX_SLICE || !r->zsize) return 0;
    if (!h || h == INVALID_HANDLE_VALUE) return 0;
    if (r->zsize == r->size) {
        if (!mst_pread(h, r->offset, out, want)) return 0;
        *hash = mst_head_hash(out, want);
        return 1;
    }
    for (take = r->zsize < MST_HEAD_STORED ? r->zsize : MST_HEAD_STORED;; take = r->zsize) {
        unsigned char *stored = (unsigned char *)malloc(take);
        size_t got = stored && mst_pread(h, r->offset, stored, take) ? sh_inflate_raw_head(stored, take, out, want) : 0;
        free(stored);
        if (got == want) { *hash = mst_head_hash(out, want); return 1; }
        if (take == r->zsize) return 0;
    }
}

/* Remember rows' heads: `state` 1 with the hash, 2 for a head that could not be read. */
static void mst_head_put(const uint32_t *rows, const uint64_t *hash, const unsigned char *state, uint32_t count)
{
    uint32_t i;
    AcquireSRWLockExclusive(&g_memo_lock);
    if (!g_head) {
        g_head = (uint64_t *)malloc((size_t)(g_nrows ? g_nrows : 1) * sizeof *g_head);
        g_head_done = (unsigned char *)calloc(g_nrows ? g_nrows : 1, 1);
        if (!g_head || !g_head_done) { free(g_head); free(g_head_done); g_head = NULL; g_head_done = NULL; }
    }
    for (i = 0; g_head && i < count; i++)
        if (state[i] && !g_head_done[rows[i]]) { g_head[rows[i]] = hash[i]; g_head_done[rows[i]] = state[i]; }
    ReleaseSRWLockExclusive(&g_memo_lock);
}

/* Whether a row can hold a file whose first bytes hash to `head`: 0 only when the row's own first bytes are known
 * and differ. Each row's head is read once per process. */
static int mst_head_agrees(uint32_t index, uint64_t head)
{
    uint64_t mine = 0;
    unsigned char state;
    AcquireSRWLockShared(&g_memo_lock);
    state = g_head_done ? g_head_done[index] : 0;
    if (state == 1) mine = g_head[index];
    ReleaseSRWLockShared(&g_memo_lock);
    if (!state) {
        state = mst_read_head(mst_archive(&g_rows[index]), &g_rows[index], &mine) ? 1 : 2;
        InterlockedIncrement(&g_heads_read);
        mst_head_put(&index, &mine, &state, 1);
    }
    return state != 1 || mine == head;
}

/* The first index in g_by_size at or after (size, ext). */
static uint32_t mst_size_first(unsigned long long size, uint32_t ext)
{
    uint32_t lo = 0, hi = g_nrows;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const mst_row *m = &g_rows[g_by_size[mid]];
        if (m->size < size || (m->size == size && m->ext < ext)) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* One reader of a build's candidate heads: its own archive handles, so the readers' reads overlap on the disk. */
typedef struct mst_fetch {
    const uint32_t *rows;
    uint64_t *hash;
    unsigned char *state;
    uint32_t count;
    volatile LONG next;
} mst_fetch;

static DWORD WINAPI mst_fetch_run(LPVOID param)
{
    mst_fetch *f = (mst_fetch *)param;
    HANDLE files[MST_CONTAINERS][2] = { { NULL, NULL }, { NULL, NULL } };
    int c, s;
    for (;;) {
        LONG i = InterlockedIncrement(&f->next) - 1;
        const mst_row *r;
        if (i < 0 || (uint32_t)i >= f->count) break;
        r = &g_rows[f->rows[i]];
        if (!files[r->container][r->selector]) {
            char *path = mst_base_path(MST_CONTAINER[r->container], r->selector ? "patch" : "resources");
            files[r->container][r->selector] = path ? mst_open_read(path, 1) : INVALID_HANDLE_VALUE;
            free(path);
        }
        f->state[i] = mst_read_head(files[r->container][r->selector], r, &f->hash[i]) ? 1 : 2;
    }
    for (c = 0; c < MST_CONTAINERS; c++)
        for (s = 0; s < 2; s++)
            if (files[c][s] && files[c][s] != INVALID_HANDLE_VALUE) CloseHandle(files[c][s]);
    return 0;
}

static int __cdecl mst_offset_order(const void *a, const void *b)
{
    const mst_row *x = &g_rows[*(const uint32_t *)a], *y = &g_rows[*(const uint32_t *)b];
    if (x->container != y->container) return x->container < y->container ? -1 : 1;
    if (x->selector != y->selector) return x->selector < y->selector ? -1 : 1;
    if (x->offset != y->offset) return x->offset < y->offset ? -1 : 1;
    return 0;
}

void sh_modstock_expect(const char *const *requests, const unsigned long long *sizes, size_t count)
{
    mst_fetch f;
    HANDLE threads[MST_FETCH_THREADS];
    unsigned char *seen;
    uint32_t *rows;
    uint32_t n = 0, i;
    size_t k;
    int t, started = 0;
    if (!requests || !sizes || !count || !mst_ready()) return;
    /* Every row a renamed copy of one of the files could be (sh_modstock_match's last step) whose head is not known. */
    seen = (unsigned char *)calloc(g_nrows ? g_nrows : 1, 1);
    rows = (uint32_t *)malloc(sizeof *rows * (g_nrows ? g_nrows : 1));
    if (!seen || !rows) { free(seen); free(rows); return; }
    AcquireSRWLockShared(&g_memo_lock);
    for (k = 0; k < count; k++) {
        uint32_t ext;
        if (!requests[k] || !sizes[k] || sizes[k] > 0xffffffffull) continue;
        ext = mst_ext_hash(requests[k], strlen(requests[k]));
        for (i = mst_size_first(sizes[k], ext); i < g_nrows; i++) {
            uint32_t r = g_by_size[i];
            if (g_rows[r].size != sizes[k] || g_rows[r].ext != ext) break;
            if (seen[r]) break;                      /* an earlier file of this size and extension listed them */
            seen[r] = 1;
            if (!g_slice_dup[r] && !(g_head_done && g_head_done[r])) rows[n++] = r;
        }
    }
    ReleaseSRWLockShared(&g_memo_lock);
    free(seen);
    if (n < MST_FETCH_MIN) { free(rows); return; }
    qsort(rows, n, sizeof *rows, mst_offset_order);
    memset(&f, 0, sizeof f);
    f.rows = rows;
    f.count = n;
    f.hash = (uint64_t *)malloc(sizeof *f.hash * n);
    f.state = (unsigned char *)calloc(n, 1);
    if (f.hash && f.state) {
        for (t = 0; t < MST_FETCH_THREADS; t++) {
            threads[started] = CreateThread(NULL, 0, mst_fetch_run, &f, 0, NULL);
            if (threads[started]) started++;
        }
        if (started) WaitForMultipleObjects((DWORD)started, threads, TRUE, INFINITE);
        for (t = 0; t < started; t++) CloseHandle(threads[t]);
        /* A head no reader reached (no thread started) stays unknown; the match reads it. */
        for (i = 0; i < n; i++) if (f.state[i]) InterlockedIncrement(&g_heads_read);
        mst_head_put(rows, f.hash, f.state, n);
    }
    free(f.hash);
    free(f.state);
    free(rows);
}

/* The first index in g_by_name whose row has this name's hash, and the count. */
static uint32_t mst_name_range(const char *name, uint32_t *count)
{
    uint64_t h = mst_fnv64(name, strlen(name));
    uint32_t lo = 0, hi = g_nrows, first;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (g_rows[g_by_name[mid]].hash < h) lo = mid + 1;
        else hi = mid;
    }
    first = lo;
    while (lo < g_nrows && g_rows[g_by_name[lo]].hash == h) lo++;
    *count = lo - first;
    return first;
}

/* The loose file of `source` under the game's folder (which 1) or its base
 * folder (which 0), malloc'd; NULL for a name that is not a stock source. */
/* A build asks about every file of a mod, and each question looks for a loose file under the install that is
 * nearly never there: four probes of the disk per file. Inside a build's scope (sh_modstock_scope) a folder of
 * the install found missing or present is remembered, so a file below a missing folder costs no probe. A record
 * answers only a thread whose build began no later than the record was made: what a build is told is what the
 * install held while it ran. */
#define MST_FOLDER_SLOTS 2048
typedef struct mst_folder { char *path; size_t len; unsigned long long seq; int there; } mst_folder;
static mst_folder g_folders[MST_FOLDER_SLOTS];
static SRWLOCK g_folder_lock = SRWLOCK_INIT;
static volatile LONG64 g_scope_seq;
static __declspec(thread) unsigned long long t_scope;   /* the build this thread is in, or 0 */
static __declspec(thread) unsigned t_scope_depth;

void sh_modstock_scope(int begin)
{
    if (begin) {
        if (!t_scope_depth++) t_scope = (unsigned long long)InterlockedIncrement64(&g_scope_seq);
    } else if (t_scope_depth && !--t_scope_depth) t_scope = 0;
}

/* Whether the folder `path[0..len)` exists; the `floor` first bytes (the install's folder) are taken to. */
static int mst_folder_there(const char *path, size_t len, size_t floor)
{
    uint32_t h = 2166136261u;
    mst_folder *g;
    size_t i, parent;
    int there = 0, known = 0;
    if (len <= floor) return 1;
    for (i = 0; i < len; i++) h = (h ^ (unsigned char)tolower((unsigned char)path[i])) * 16777619u;
    g = &g_folders[h % MST_FOLDER_SLOTS];
    AcquireSRWLockShared(&g_folder_lock);
    if (g->path && g->len == len && g->seq >= t_scope && !_strnicmp(g->path, path, len)) { there = g->there; known = 1; }
    ReleaseSRWLockShared(&g_folder_lock);
    if (known) return there;
    for (parent = len; parent > floor && path[parent - 1] != '\\'; parent--) {}
    there = mst_folder_there(path, parent > floor ? parent - 1 : floor, floor);
    {
        char *copy = (char *)malloc(len + 1);
        wchar_t *w;
        if (!copy) return 1;                         /* unknown: the file itself is looked for */
        memcpy(copy, path, len);
        copy[len] = 0;
        if (there) {
            DWORD a;
            w = sh_mb_wpath(copy);
            a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
            free(w);
            there = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
        }
        AcquireSRWLockExclusive(&g_folder_lock);
        free(g->path);
        g->path = copy;
        g->len = len;
        g->seq = t_scope;
        g->there = there;
        ReleaseSRWLockExclusive(&g_folder_lock);
    }
    return there;
}

static char *mst_loose_path(const char *source, int which)
{
    char *out, *p, *leaf;
    if (!sh_mb_check_source(source, NULL)) return NULL;
    if (!(out = sh_textf(which ? "%s\\%s" : "%s\\base\\%s", g_root ? g_root : "", source))) return NULL;
    for (p = out; *p; p++) if (*p == '/') *p = '\\';
    if (t_scope && (leaf = strrchr(out, '\\')) != NULL &&
        !mst_folder_there(out, (size_t)(leaf - out), g_root ? strlen(g_root) : 0)) {
        free(out);
        return NULL;
    }
    return out;
}

/* Size of a loose regular file, or -1. */
static long long mst_loose_size(const char *path)
{
    wchar_t *w = sh_mb_wpath(path);
    WIN32_FILE_ATTRIBUTE_DATA a;
    int ok;
    if (!w) return -1;
    ok = GetFileAttributesExW(w, GetFileExInfoStandard, &a);
    free(w);
    if (!ok || (a.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return -1;
    return (long long)(((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow);
}

static int mst_loose_sha(const char *path, char hex[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    if (!sh_mb_sha256_file(path, size, hex)) return 0;
    InterlockedAdd64(&g_bytes_hashed, (LONG64)*size);
    return 1;
}

/* *out = a copy of `name` when it is a stock source. */
static int mst_copy_source(const char *name, char **out)
{
    if (!sh_mb_check_source(name, NULL)) return 0;
    return (*out = sh_text(name)) != NULL;
}

/* Bytes hashing to `want` at exactly `name`: every row of that name and size
 * (both archives, which hold different bytes under some names), then a loose
 * file. 1 with *source (malloc'd), 0 when none. */
static int mst_match_at(const char *name, unsigned long long size, const unsigned char want[32], const char *sha256,
                        char **source)
{
    unsigned char got[32];
    uint32_t first, count, i;
    int which;
    first = mst_name_range(name, &count);
    for (i = first; i < first + count; i++) {
        uint32_t r = g_by_name[i];
        if (g_rows[r].size != size || !mst_name_eq(g_names + g_rows[r].name, name)) continue;
        if (mst_row_sha(r, got) && !memcmp(got, want, 32))
            return mst_copy_source(g_names + g_rows[r].name, source);
    }
    for (which = 0; which < 2; which++) {
        char hex[SH_MB_HASH_HEX + 1], *path = mst_loose_path(name, which);
        unsigned long long n = 0;
        int same = path && mst_loose_size(path) == (long long)size && mst_loose_sha(path, hex, &n) && n == size &&
                   !strcmp(hex, sha256);
        free(path);
        if (same) return mst_copy_source(name, source);
    }
    return 0;
}

int sh_modstock_match(const char *request, unsigned long long size, const char *sha256, const unsigned char *head,
                      size_t head_len, char **source)
{
    unsigned char want[32], got[32];
    uint32_t i;
    char *stripped;
    uint32_t ext;
    uint64_t head_hash = 0;
    int filter;
    if (source) *source = NULL;
    if (!request || !sha256 || !source || !mst_unhex(sha256, want) || !size) return SH_MB_STOCK_ABSENT;
    /* The file's first bytes rule out a same-size row without decoding it; fewer than a row's head rule out nothing. */
    filter = head && head_len == (size < SH_MB_STOCK_HEAD ? (size_t)size : SH_MB_STOCK_HEAD);
    if (filter) head_hash = mst_head_hash(head, head_len);
    if (!mst_ready()) return SH_MB_STOCK_UNAVAILABLE;
    /* The file's own path. */
    if (mst_match_at(request, size, want, sha256, source)) return SH_MB_STOCK_OK;
    /* The path with its mods/<salt>/ segment removed: a game file the author
     * copied under the mod's own folder is a borrow of the game's file there. */
    if ((stripped = sh_mb_strip_key(request)) != NULL) {
        int hit = mst_match_at(stripped, size, want, sha256, source);
        free(stripped);
        if (hit) return SH_MB_STOCK_OK;
    }
    /* A renamed copy: rows of the same decoded size and extension, in (size, extension, archive, name) order until
     * one matches. A row whose first bytes differ from the file's is passed over undecoded; the others are hashed,
     * each slice once per process. */
    if (size > 0xffffffffull) return SH_MB_STOCK_ABSENT;
    ext = mst_ext_hash(request, strlen(request));
    for (i = mst_size_first(size, ext); i < g_nrows; i++) {
        const mst_row *m = &g_rows[g_by_size[i]];
        if (m->size != size || m->ext != ext) break;
        /* One slice can be named by several rows; hash it once. */
        if (g_slice_dup[g_by_size[i]]) continue;
        if (filter && !mst_head_agrees(g_by_size[i], head_hash)) continue;
        if (mst_row_sha(g_by_size[i], got) && !memcmp(got, want, 32) && mst_copy_source(g_names + m->name, source))
            return SH_MB_STOCK_OK;
    }
    return SH_MB_STOCK_ABSENT;
}

/* The render programs the product derives from the installed game's own (modprog.h) are answered here as entries
 * of the container SH_MODPROG_CONTAINER, so the builder and the server treat them as installed content. */

static int mst_prog_identify(const char *source, char sha256[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    unsigned char *b = NULL;
    size_t n = 0;
    int r = sh_modprog_read(source, &b, &n);
    if (r != SH_MB_STOCK_OK) return r;
    sh_mb_sha256_hex(b, n, sha256);
    *size = n;
    HeapFree(GetProcessHeap(), 0, b);
    return SH_MB_STOCK_OK;
}

int sh_modstock_identify(const char *source, char sha256[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    uint32_t first, count, i;
    int which;
    if (sha256) sha256[0] = 0;
    if (size) *size = 0;
    if (!source || !sha256 || !size) return SH_MB_STOCK_ABSENT;
    if (sh_modprog_owns(source)) return mst_prog_identify(source, sha256, size);
    if (!mst_ready()) return SH_MB_STOCK_UNAVAILABLE;
    first = mst_name_range(source, &count);
    for (i = first; i < first + count; i++) {
        uint32_t r = g_by_name[i];
        unsigned char d[32];
        if (!mst_name_eq(g_names + g_rows[r].name, source)) continue;
        if (!mst_row_sha(r, d)) continue;
        mst_hex(d, sha256);
        *size = g_rows[r].size;
        return SH_MB_STOCK_OK;
    }
    for (which = 0; which < 2; which++) {
        char *path = mst_loose_path(source, which);
        int ok = path && mst_loose_size(path) >= 0 && mst_loose_sha(path, sha256, size);
        free(path);
        if (ok) return SH_MB_STOCK_OK;
    }
    return SH_MB_STOCK_ABSENT;
}

/* Find bytes of `source` hashing to `sha256`: the row index (>= 0), -2 for a
 * loose file (path filled), -1 when nothing matches; *exists tells whether
 * the source exists at all. */
static long long mst_locate(const char *source, const unsigned char want[32], const char *sha256,
                            int *exists, unsigned long long *size)
{
    uint32_t first, count, i;
    int which;
    *exists = 0;
    first = mst_name_range(source, &count);
    for (i = first; i < first + count; i++) {
        uint32_t r = g_by_name[i];
        unsigned char d[32];
        if (!mst_name_eq(g_names + g_rows[r].name, source)) continue;
        *exists = 1;
        if (mst_row_sha(r, d) && !memcmp(d, want, 32)) { *size = g_rows[r].size; return r; }
    }
    for (which = 0; which < 2; which++) {
        char hex[SH_MB_HASH_HEX + 1], *loose = mst_loose_path(source, which);
        unsigned long long n = 0;
        int same;
        if (!loose || mst_loose_size(loose) < 0) { free(loose); continue; }
        *exists = 1;
        same = mst_loose_sha(loose, hex, &n) && !strcmp(hex, sha256);
        free(loose);
        if (same) { *size = n; return -2; }
    }
    return -1;
}

int sh_modstock_verify(const char *source, const char *sha256, unsigned long long *size)
{
    unsigned char want[32];
    unsigned long long n = 0;
    int exists = 0;
    if (size) *size = 0;
    if (!source || !mst_unhex(sha256, want)) return SH_MB_STOCK_ABSENT;
    char *archived = sh_modprog_pinned_path(source);
    if (archived) {
        int result = sh_modstock_verify(archived, sha256, size);
        free(archived);
        return result;
    }
    if (sh_modprog_owns(source)) {
        char hex[SH_MB_HASH_HEX + 1];
        int r = mst_prog_identify(source, hex, &n);
        if (r != SH_MB_STOCK_OK) return r;
        if (strcmp(hex, sha256) != 0) return SH_MB_STOCK_MISMATCH;
        if (size) *size = n;
        return SH_MB_STOCK_OK;
    }
    if (!mst_ready()) return SH_MB_STOCK_UNAVAILABLE;
    if (mst_locate(source, want, sha256, &exists, &n) == -1)
        return exists ? SH_MB_STOCK_MISMATCH : SH_MB_STOCK_ABSENT;
    if (size) *size = n;
    return SH_MB_STOCK_OK;
}

int sh_modstock_read(const char *source, const char *sha256, unsigned char **bytes, size_t *len)
{
    unsigned char want[32], got[32];
    char hex[SH_MB_HASH_HEX + 1];
    uint32_t first, count, i;
    int exists = 0, which;
    if (bytes) *bytes = NULL;
    if (len) *len = 0;
    if (!source || !bytes || !len || !mst_unhex(sha256, want)) return SH_MB_STOCK_ABSENT;
    char *archived = sh_modprog_pinned_path(source);
    if (archived) {
        int result = sh_modstock_read(archived, sha256, bytes, len);
        free(archived);
        return result;
    }
    if (sh_modprog_owns(source)) {
        unsigned char *b = NULL;
        size_t n = 0;
        int r = sh_modprog_read(source, &b, &n);
        if (r != SH_MB_STOCK_OK) return r;
        sh_mb_sha256_hex(b, n, hex);
        if (strcmp(hex, sha256) != 0) { HeapFree(GetProcessHeap(), 0, b); return SH_MB_STOCK_MISMATCH; }
        *bytes = b;
        *len = n;
        InterlockedIncrement(&g_reads);
        return SH_MB_STOCK_OK;
    }
    if (!mst_ready()) return SH_MB_STOCK_UNAVAILABLE;
    /* Each candidate row is decoded once: a remembered hash decides without
     * decoding; otherwise the decoded bytes are hashed and handed over. */
    first = mst_name_range(source, &count);
    for (i = first; i < first + count; i++) {
        uint32_t r = g_by_name[i];
        unsigned char *plain;
        int known;
        if (!mst_name_eq(g_names + g_rows[r].name, source)) continue;
        exists = 1;
        known = mst_memo_get(r, got);
        if (known && memcmp(got, want, 32) != 0) continue;
        plain = mst_slice(&g_rows[r], 1);
        if (!plain) continue;
        if (!known) {
            sh_mb_sha256_hex(plain, g_rows[r].size, hex);
            mst_unhex(hex, got);
            mst_memo_put(r, got);
            if (memcmp(got, want, 32) != 0) { mst_free(plain, 1); continue; }
        }
        *bytes = plain;
        *len = g_rows[r].size;
        InterlockedIncrement(&g_reads);
        return SH_MB_STOCK_OK;
    }
    /* A loose file is hashed on every read: it can change between reads. */
    for (which = 0; which < 2; which++) {
        unsigned char *plain;
        size_t n = 0;
        char *loose = mst_loose_path(source, which);
        if (!loose || mst_loose_size(loose) < 0) { free(loose); continue; }
        exists = 1;
        plain = mst_read_whole(loose, (size_t)SH_MODSTOCK_MAX_SLICE, &n, 1);
        free(loose);
        if (!plain) continue;
        sh_mb_sha256_hex(plain, n, hex);
        InterlockedAdd64(&g_bytes_hashed, (LONG64)n);
        if (strcmp(hex, sha256) != 0) { mst_free(plain, 1); continue; }
        *bytes = plain;
        *len = n;
        InterlockedIncrement(&g_reads);
        return SH_MB_STOCK_OK;
    }
    return exists ? SH_MB_STOCK_MISMATCH : SH_MB_STOCK_ABSENT;
}

int sh_modstock_exists(const char *path)
{
    uint32_t first, count, i;
    int which;
    if (!path || !path[0]) return 0;
    if (sh_modprog_owns(path)) {
        char hex[SH_MB_HASH_HEX + 1];
        unsigned long long n = 0;
        int r = mst_prog_identify(path, hex, &n);
        return r == SH_MB_STOCK_OK ? 1 : r == SH_MB_STOCK_ABSENT ? 0 : -1;
    }
    if (!mst_ready()) return -1;
    first = mst_name_range(path, &count);
    for (i = first; i < first + count; i++)
        if (mst_name_eq(g_names + g_rows[g_by_name[i]].name, path)) return 1;
    for (which = 0; which < 2; which++) {
        char *loose = mst_loose_path(path, which);
        int here = loose && mst_loose_size(loose) >= 0;
        free(loose);
        if (here) return 1;
    }
    return 0;
}

int sh_modstock_container(const char *source, const char *sha256, char *out, size_t cap)
{
    uint32_t first, count, i;
    unsigned char want[32];
    int seen[MST_CONTAINERS] = { 0 }, which, c, kinds = 0;
    if (out && cap) out[0] = 0;
    if (!source || !source[0] || !out || !cap) return SH_MB_STOCK_ABSENT;
    char *archived = sha256 ? sh_modprog_pinned_path(source) : NULL;
    if (archived) {
        int result = sh_modstock_container(archived, sha256, out, cap);
        free(archived);
        return result;
    }
    if (sh_modprog_owns(source)) {
        char hex[SH_MB_HASH_HEX + 1];
        unsigned long long n = 0;
        int r = mst_prog_identify(source, hex, &n);
        if (r != SH_MB_STOCK_OK) return r;
        if (sha256 && strcmp(hex, sha256) != 0) return SH_MB_STOCK_ABSENT;
        strncpy_s(out, cap, SH_MODPROG_CONTAINER, _TRUNCATE);
        return SH_MB_STOCK_OK;
    }
    if (!mst_ready()) return SH_MB_STOCK_UNAVAILABLE;
    /* By name first: most names sit in one archive, so nothing is hashed.
     * A name both archives hold (with other bytes) is decided by the hash. */
    first = mst_name_range(source, &count);
    for (i = first; i < first + count; i++) {
        uint32_t r = g_by_name[i];
        if (!mst_name_eq(g_names + g_rows[r].name, source) || seen[g_rows[r].container]) continue;
        seen[g_rows[r].container] = 1;
        kinds++;
    }
    for (i = first; kinds > 1 && sha256 && mst_unhex(sha256, want) && i < first + count; i++) {
        uint32_t r = g_by_name[i];
        unsigned char d[32];
        if (mst_name_eq(g_names + g_rows[r].name, source) && mst_row_sha(r, d) && !memcmp(d, want, 32)) {
            strncpy_s(out, cap, MST_CONTAINER[g_rows[r].container], _TRUNCATE);
            return SH_MB_STOCK_OK;
        }
    }
    for (c = 0; c < MST_CONTAINERS; c++)
        if (seen[c]) { strncpy_s(out, cap, MST_CONTAINER[c], _TRUNCATE); return SH_MB_STOCK_OK; }
    for (which = 0; which < 2; which++) {
        char *loose = mst_loose_path(source, which);
        int here = loose && mst_loose_size(loose) >= 0;
        free(loose);
        if (here) { strncpy_s(out, cap, "loose", _TRUNCATE); return SH_MB_STOCK_OK; }
    }
    return SH_MB_STOCK_ABSENT;
}

int sh_modstock_list(const char *prefix, void (*fn)(void *context, const char *path), void *context)
{
    char folded[MST_MAX_FIELD + 1];
    size_t n, i;
    uint32_t r;
    if (!prefix || !fn) return SH_MB_STOCK_ABSENT;
    n = strlen(prefix);
    /* The installed index holds no name longer than its field (MST_MAX_FIELD):
     * no row starts with a longer prefix. */
    if (n > MST_MAX_FIELD) return SH_MB_STOCK_OK;
    for (i = 0; i < n; i++) folded[i] = mst_fold(prefix[i]);
    folded[n] = 0;
    if (!mst_ready()) return SH_MB_STOCK_UNAVAILABLE;
    for (r = 0; r < g_nrows; r++)
        if (!strncmp(g_names + g_rows[r].name, folded, n)) fn(context, g_names + g_rows[r].name);
    sh_modprog_list(folded, fn, context);
    return SH_MB_STOCK_OK;
}

static int op_match(void *c, const char *request, unsigned long long size, const char *sha, const unsigned char *head,
                    size_t head_len, char **src)
{ (void)c; return sh_modstock_match(request, size, sha, head, head_len, src); }
static void op_expect(void *c, const char *const *requests, const unsigned long long *sizes, size_t count)
{ (void)c; sh_modstock_expect(requests, sizes, count); }
static int op_identify(void *c, const char *source, char sha[SH_MB_HASH_HEX + 1], unsigned long long *size)
{ (void)c; return sh_modstock_identify(source, sha, size); }
static int op_verify(void *c, const char *source, const char *sha, unsigned long long *size)
{ (void)c; return sh_modstock_verify(source, sha, size); }
static int op_read(void *c, const char *source, const char *sha, unsigned char **bytes, size_t *len)
{ (void)c; return sh_modstock_read(source, sha, bytes, len); }
static int op_container(void *c, const char *source, const char *sha, char *out, size_t cap)
{ (void)c; return sh_modstock_container(source, sha, out, cap); }
static int op_list(void *c, const char *prefix, void (*fn)(void *context, const char *path), void *context)
{ (void)c; return sh_modstock_list(prefix, fn, context); }
static void op_scope(void *c, int begin) { (void)c; sh_modstock_scope(begin); }

void sh_modstock_register(void)
{
    sh_mb_stock_ops ops;
    memset(&ops, 0, sizeof ops);
    ops.match = op_match;
    ops.expect = op_expect;
    ops.identify = op_identify;
    ops.verify = op_verify;
    ops.read = op_read;
    ops.container = op_container;
    ops.list = op_list;
    ops.scope = op_scope;
    sh_mb_set_stock_ops(&ops);
}

void sh_modstock_set_install(const char *doom_root)
{
    AcquireSRWLockExclusive(&g_lock);
    mst_free_table();
    free(g_root);
    g_root = doom_root && doom_root[0] ? sh_text(doom_root) : NULL;
    free(g_cause);
    g_cause = NULL;
    InterlockedExchange(&g_state, MST_NEW);
    ReleaseSRWLockExclusive(&g_lock);
}

void sh_modstock_get_stats(sh_modstock_stats *out)
{
    LONG s;
    if (!out) return;
    memset(out, 0, sizeof *out);
    s = InterlockedCompareExchange(&g_state, 0, 0);
    out->loaded = s == MST_READY ? 1 : s == MST_FAILED ? -1 : 0;
    if (s == MST_READY) {
        out->rows = g_nrows;
        out->table_bytes = (unsigned long long)g_nrows * (sizeof(mst_row) + 8u) + g_names_len;
        out->load_ms = g_load_ms;
    }
    out->slices_hashed = (unsigned)InterlockedCompareExchange(&g_slices_hashed, 0, 0);
    out->heads_read = (unsigned)InterlockedCompareExchange(&g_heads_read, 0, 0);
    out->bytes_hashed = (unsigned long long)InterlockedCompareExchange64(&g_bytes_hashed, 0, 0);
    out->reads = (unsigned)InterlockedCompareExchange(&g_reads, 0, 0);
    out->cause = sh_text(g_cause ? g_cause : "");
}

void sh_modstock_stats_free(sh_modstock_stats *s)
{
    if (!s) return;
    free(s->cause);
    s->cause = NULL;
}

void sh_modstock_reset(void)
{
    sh_modstock_set_install(NULL);
    InterlockedExchange(&g_slices_hashed, 0);
    InterlockedExchange(&g_heads_read, 0);
    InterlockedExchange(&g_reads, 0);
    InterlockedExchange64(&g_bytes_hashed, 0);
}
