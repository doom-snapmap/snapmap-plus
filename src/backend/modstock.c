/* modstock.c -- see modstock.h. Builds stock-matching indices over the shared archive_index
 * (base\snap_gameresources and gameresources) and loose files under <doom>\base\ and <doom>\.
 * Nothing here writes a file. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/text.h"
#include "../common/wide_path.h"
#include "archive_index.h"
#include "modstock.h"
#include "sdk_module_compiler.h"
#include "modbundle.h"
#include "modprog.h"
#include "backend_log.h"

#define MST_CONTAINERS     SH_ARCHIVE_CONTAINERS
#define MST_MAX_FIELD      SH_ARCHIVE_MAX_FIELD
#define MST_FETCH_THREADS  16      /* readers of a build's candidate heads; a disk answers them together */
#define MST_FETCH_MIN      64u     /* fewer unread heads than this are left to the match itself */

typedef struct mst_row {
    uint64_t hash;          /* FNV-1a 64 of the folded path */
    uint32_t archive_idx;   /* index into sh_archive_rows() */
    uint32_t ext;           /* FNV-1a 32 of the folded extension */
} mst_row;

enum { MST_NEW = 0, MST_READY = 1, MST_FAILED = -1 };

static SRWLOCK g_lock = SRWLOCK_INIT;           /* the derived tables */
static volatile LONG g_state = MST_NEW;
static uint32_t g_archive_gen;                  /* sh_archive_generation() when derived tables were built */
static const sh_archive_row *g_arows;           /* borrowed from archive_index while g_archive_gen matches */
static const char *g_astr;                      /* borrowed from archive_index */
static mst_row *g_rows;
static uint32_t g_nrows;
static uint32_t *g_by_name;                     /* row indices sorted by hash */
static uint32_t *g_by_size;                     /* row indices sorted by (size, ext, container, name) */
static unsigned char *g_slice_dup;              /* 1: an earlier row of g_by_size names the same slice */
static double g_load_ms;
static char *g_cause;                           /* why the table is unavailable (malloc'd), or NULL */

static SRWLOCK g_memo_lock = SRWLOCK_INIT;      /* the per-row SHA-256 and head memos */
static unsigned char (*g_sha)[32];
static unsigned char *g_sha_done;
static uint64_t *g_head;                        /* FNV-1a 64 of a row's first min(size, SH_MB_STOCK_HEAD) bytes */
static unsigned char *g_head_done;              /* 1 known, 2 the head could not be read */
static volatile LONG g_slices_hashed, g_heads_read, g_reads;
static volatile LONG64 g_bytes_hashed;

static __inline const sh_archive_row *mst_ar(uint32_t idx) { return &g_arows[g_rows[idx].archive_idx]; }
static __inline const char *mst_path(uint32_t idx) { return g_astr + g_arows[g_rows[idx].archive_idx].path_off; }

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
    free(g_rows); g_rows = NULL; g_nrows = 0;
    g_arows = NULL; g_astr = NULL;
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
    uint32_t ia = *(const uint32_t *)a, ib = *(const uint32_t *)b;
    const mst_row *x = &g_rows[ia], *y = &g_rows[ib];
    const sh_archive_row *ax = &g_arows[x->archive_idx], *ay = &g_arows[y->archive_idx];
    if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
    if (ax->container != ay->container) return ax->container < ay->container ? -1 : 1;
    return ia < ib ? -1 : 1;
}

static int __cdecl mst_size_order(const void *a, const void *b)
{
    uint32_t ia = *(const uint32_t *)a, ib = *(const uint32_t *)b;
    const mst_row *x = &g_rows[ia], *y = &g_rows[ib];
    const sh_archive_row *ax = &g_arows[x->archive_idx], *ay = &g_arows[y->archive_idx];
    int c;
    if (ax->size != ay->size) return ax->size < ay->size ? -1 : 1;
    if (x->ext != y->ext) return x->ext < y->ext ? -1 : 1;
    if (ax->container != ay->container) return ax->container < ay->container ? -1 : 1;
    c = strcmp(g_astr + ax->path_off, g_astr + ay->path_off);
    if (c) return c;
    return ia < ib ? -1 : 1;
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
        uint32_t r = g_by_size[i];
        const sh_archive_row *ar = mst_ar(r);
        k[i].offset = ar->offset; k[i].ext = g_rows[r].ext; k[i].pos = i;
        k[i].container = ar->container; k[i].selector = ar->selector;
    }
    qsort(k, g_nrows, sizeof *k, mst_slice_order);
    for (i = 1; i < g_nrows; i++)
        if (k[i].container == k[i - 1].container && k[i].selector == k[i - 1].selector &&
            k[i].offset == k[i - 1].offset && k[i].ext == k[i - 1].ext)
            g_slice_dup[g_by_size[k[i].pos]] = 1;
    free(k);
    return 1;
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
    if (!buf || !sh_archive_pread(h, 0, buf, (uint32_t)sz.QuadPart)) { mst_free(buf, heap); CloseHandle(h); return NULL; }
    CloseHandle(h);
    *len = (size_t)sz.QuadPart;
    return buf;
}

/* Called with g_lock held exclusively. */
static void mst_load_locked(void)
{
    double t0 = mst_now_ms();
    uint32_t total, i, keep = 0;
    mst_free_table();
    free(g_cause); g_cause = NULL;
    if (!sh_archive_ready()) {
        const char *why = sh_archive_cause();
        sh_text_set(&g_cause, "%s", why && why[0] ? why : "no installed index");
        goto fail;
    }
    g_arows = sh_archive_rows();
    g_astr = sh_archive_strings();
    total = sh_archive_row_count();
    for (i = 0; i < total; i++) {
        if (g_arows[i].size && g_astr[g_arows[i].path_off]) keep++;
    }
    g_rows = (mst_row *)malloc(sizeof(mst_row) * (keep ? keep : 1));
    g_by_name = (uint32_t *)malloc(sizeof(uint32_t) * (keep ? keep : 1));
    g_by_size = (uint32_t *)malloc(sizeof(uint32_t) * (keep ? keep : 1));
    if (!g_rows || !g_by_name || !g_by_size) { sh_text_set(&g_cause, "out of memory sorting the installed indexes"); goto fail; }
    g_nrows = 0;
    for (i = 0; i < total; i++) {
        const char *p;
        size_t plen;
        if (!g_arows[i].size) continue;
        p = g_astr + g_arows[i].path_off;
        if (!p[0]) continue;
        plen = strlen(p);
        g_rows[g_nrows].hash = mst_fnv64(p, plen);
        g_rows[g_nrows].archive_idx = i;
        g_rows[g_nrows].ext = mst_ext_hash(p, plen);
        g_by_name[g_nrows] = g_by_size[g_nrows] = g_nrows;
        g_nrows++;
    }
    qsort(g_by_name, g_nrows, sizeof(uint32_t), mst_name_order);
    qsort(g_by_size, g_nrows, sizeof(uint32_t), mst_size_order);
    if (!mst_mark_slice_dups()) { sh_text_set(&g_cause, "out of memory sorting the installed indexes"); goto fail; }
    g_archive_gen = sh_archive_generation();
    g_load_ms = sh_archive_load_ms() + (mst_now_ms() - t0);
    InterlockedExchange(&g_state, MST_READY);
    {
        char line[256];
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "MODS: stock: installed indexes read in %.1f ms (%u rows with bytes, %llu KiB held)", g_load_ms,
                    g_nrows, (unsigned long long)(g_nrows * (sizeof(mst_row) + 8ull) + sh_archive_strings_len()) >> 10);
        backend_log(line);
    }
    return;
fail:
    mst_free_table();
    g_archive_gen = sh_archive_generation();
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
    uint32_t gen = sh_archive_generation();
    if (s != MST_NEW && g_archive_gen == gen) return s == MST_READY;
    AcquireSRWLockExclusive(&g_lock);
    s = InterlockedCompareExchange(&g_state, 0, 0);
    if (s == MST_NEW || g_archive_gen != sh_archive_generation()) mst_load_locked();
    ReleaseSRWLockExclusive(&g_lock);
    return InterlockedCompareExchange(&g_state, 0, 0) == MST_READY;
}

/* The decoded bytes of one row, or NULL. */
static unsigned char *mst_slice(const sh_archive_row *ar, int heap)
{
    return sh_archive_read_slice(ar->container, ar->selector, ar->offset, ar->size, ar->zsize, heap, NULL);
}

/* Remember a row's SHA-256. */
static void mst_memo_put(uint32_t index, const unsigned char sha[32])
{
    InterlockedIncrement(&g_slices_hashed);
    InterlockedAdd64(&g_bytes_hashed, mst_ar(index)->size);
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
    const sh_archive_row *ar = mst_ar(index);
    if (mst_memo_get(index, out)) return 1;
    bytes = mst_slice(ar, 0);
    if (!bytes) return 0;
    sh_mb_sha256_hex(bytes, ar->size, hex);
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
static int mst_read_head(HANDLE h, const sh_archive_row *ar, uint64_t *hash)
{
    unsigned char out[SH_MB_STOCK_HEAD];
    size_t got = sh_archive_read_head(h, ar->offset, ar->size, ar->zsize, out, sizeof out);
    if (!got) return 0;
    *hash = mst_head_hash(out, got);
    return 1;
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
        const sh_archive_row *ar = mst_ar(index);
        state = mst_read_head(sh_archive_handle(ar->container, ar->selector), ar, &mine) ? 1 : 2;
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
        uint32_t r = g_by_size[mid];
        const sh_archive_row *ar = mst_ar(r);
        if (ar->size < size || (ar->size == size && g_rows[r].ext < ext)) lo = mid + 1;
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
        const sh_archive_row *ar;
        if (i < 0 || (uint32_t)i >= f->count) break;
        ar = mst_ar(f->rows[i]);
        if (!files[ar->container][ar->selector])
            files[ar->container][ar->selector] = sh_archive_open_container_file(ar->container, ar->selector);
        f->state[i] = mst_read_head(files[ar->container][ar->selector], ar, &f->hash[i]) ? 1 : 2;
    }
    for (c = 0; c < MST_CONTAINERS; c++)
        for (s = 0; s < 2; s++)
            if (files[c][s] && files[c][s] != INVALID_HANDLE_VALUE) CloseHandle(files[c][s]);
    return 0;
}

static int __cdecl mst_offset_order(const void *a, const void *b)
{
    const sh_archive_row *x = mst_ar(*(const uint32_t *)a), *y = mst_ar(*(const uint32_t *)b);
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
            if (mst_ar(r)->size != sizes[k] || g_rows[r].ext != ext) break;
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
    const char *root = sh_archive_root_utf8();
    char *out, *p, *leaf;
    if (!sh_mb_check_source(source, NULL)) return NULL;
    if (!(out = sh_textf(which ? "%s\\%s" : "%s\\base\\%s", root, source))) return NULL;
    for (p = out; *p; p++) if (*p == '/') *p = '\\';
    if (t_scope && (leaf = strrchr(out, '\\')) != NULL &&
        !mst_folder_there(out, (size_t)(leaf - out), strlen(root))) {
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
        if (mst_ar(r)->size != size || !mst_name_eq(mst_path(r), name)) continue;
        if (mst_row_sha(r, got) && !memcmp(got, want, 32))
            return mst_copy_source(mst_path(r), source);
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
        uint32_t r = g_by_size[i];
        const sh_archive_row *ar = mst_ar(r);
        if (ar->size != size || g_rows[r].ext != ext) break;
        /* One slice can be named by several rows; hash it once. */
        if (g_slice_dup[r]) continue;
        if (filter && !mst_head_agrees(r, head_hash)) continue;
        if (mst_row_sha(r, got) && !memcmp(got, want, 32) && mst_copy_source(mst_path(r), source))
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

/* Recipe v1 is derived entirely from the installed combined model. The
 * manifest carries the digest of the result, never a saved copy of the floor. */
static int mst_floor_recipe(const char *path)
{
    const char *suffix="/_combo/_world.bmodel.smp-floor-v1.bcm";
    size_t n=path?strlen(path):0,k=strlen(suffix);
    return n>k+13&&n<1024&&(!strncmp(path,"maps/game/sp/",13)||!strncmp(path,"maps/game/mp/",13))&&
        !strcmp(path+n-k,suffix)&&!strstr(path,"..");
}
static int mst_floor_build(const char *path,const char *expected,char *digest,unsigned long long *size,
                           unsigned char **out,size_t *len)
{
    char model[1024],sha[65];unsigned long long bytes;size_t n=0,count=0;
    unsigned char *bml=NULL;sh_module_tri *mesh=NULL;float bounds[6];sh_module_bytes floor={0};
    strcpy_s(model,sizeof model,path);model[strlen(model)-strlen(".smp-floor-v1.bcm")]=0;
    int status=sh_modstock_identify(model,sha,&bytes);if(status!=SH_MB_STOCK_OK)return status;
    status=sh_modstock_read(model,sha,&bml,&n);if(status!=SH_MB_STOCK_OK)return status;
    int ok=sh_module_model(bml,n,&mesh,&count,bounds);HeapFree(GetProcessHeap(),0,bml);
    ok=ok&&sh_module_collision(&floor,mesh,count,1);free(mesh);
    status=SH_MB_STOCK_MISMATCH;
    if(ok){
        sh_mb_sha256_hex(floor.data,floor.len,sha);
        if(!expected||!strcmp(expected,sha)){
            status=SH_MB_STOCK_OK;
            if(digest)memcpy(digest,sha,65);
            if(size)*size=floor.len;
            if(out){
                *out=HeapAlloc(GetProcessHeap(),0,floor.len);
                if(!*out)status=SH_MB_STOCK_UNAVAILABLE;
                else{memcpy(*out,floor.data,floor.len);*len=floor.len;}
            }
        }
    }
    free(floor.data);return status;
}

int sh_modstock_identify(const char *source, char sha256[SH_MB_HASH_HEX + 1], unsigned long long *size)
{
    uint32_t first, count, i;
    int which;
    if (sha256) sha256[0] = 0;
    if (size) *size = 0;
    if (!source || !sha256 || !size) return SH_MB_STOCK_ABSENT;
    if (mst_floor_recipe(source))return mst_floor_build(source,NULL,sha256,size,NULL,NULL);
    if (sh_modprog_owns(source)) return mst_prog_identify(source, sha256, size);
    if (!mst_ready()) return SH_MB_STOCK_UNAVAILABLE;
    first = mst_name_range(source, &count);
    for (i = first; i < first + count; i++) {
        uint32_t r = g_by_name[i];
        unsigned char d[32];
        if (!mst_name_eq(mst_path(r), source)) continue;
        if (!mst_row_sha(r, d)) continue;
        mst_hex(d, sha256);
        *size = mst_ar(r)->size;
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
        if (!mst_name_eq(mst_path(r), source)) continue;
        *exists = 1;
        if (mst_row_sha(r, d) && !memcmp(d, want, 32)) { *size = mst_ar(r)->size; return r; }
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
    if(mst_floor_recipe(source))return mst_floor_build(source,sha256,NULL,size,NULL,NULL);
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
    if(mst_floor_recipe(source))return mst_floor_build(source,sha256,NULL,NULL,bytes,len);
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
        const sh_archive_row *ar = mst_ar(r);
        unsigned char *plain;
        int known;
        if (!mst_name_eq(mst_path(r), source)) continue;
        exists = 1;
        known = mst_memo_get(r, got);
        if (known && memcmp(got, want, 32) != 0) continue;
        plain = mst_slice(ar, 1);
        if (!plain) continue;
        if (!known) {
            sh_mb_sha256_hex(plain, ar->size, hex);
            mst_unhex(hex, got);
            mst_memo_put(r, got);
            if (memcmp(got, want, 32) != 0) { mst_free(plain, 1); continue; }
        }
        *bytes = plain;
        *len = ar->size;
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
        if (mst_name_eq(mst_path(g_by_name[i]), path)) return 1;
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
    if(mst_floor_recipe(source)){
        char model[1024];strcpy_s(model,sizeof model,source);
        model[strlen(model)-strlen(".smp-floor-v1.bcm")]=0;
        return sh_modstock_container(model,NULL,out,cap);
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
        uint8_t c = mst_ar(r)->container;
        if (!mst_name_eq(mst_path(r), source) || seen[c]) continue;
        seen[c] = 1;
        kinds++;
    }
    for (i = first; kinds > 1 && sha256 && mst_unhex(sha256, want) && i < first + count; i++) {
        uint32_t r = g_by_name[i];
        unsigned char d[32];
        if (mst_name_eq(mst_path(r), source) && mst_row_sha(r, d) && !memcmp(d, want, 32)) {
            strncpy_s(out, cap, sh_archive_container_name[mst_ar(r)->container], _TRUNCATE);
            return SH_MB_STOCK_OK;
        }
    }
    for (c = 0; c < MST_CONTAINERS; c++)
        if (seen[c]) { strncpy_s(out, cap, sh_archive_container_name[c], _TRUNCATE); return SH_MB_STOCK_OK; }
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
        if (!strncmp(mst_path(r), folded, n)) fn(context, mst_path(r));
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
    sh_archive_set_root_utf8(doom_root);
    AcquireSRWLockExclusive(&g_lock);
    mst_free_table();
    free(g_cause);
    g_cause = NULL;
    g_archive_gen = 0;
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
        out->table_bytes = (unsigned long long)g_nrows * (sizeof(mst_row) + 8u) + sh_archive_strings_len();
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
    AcquireSRWLockExclusive(&g_folder_lock);
    for (size_t i = 0; i < MST_FOLDER_SLOTS; i++) free(g_folders[i].path);
    memset(g_folders, 0, sizeof g_folders);
    ReleaseSRWLockExclusive(&g_folder_lock);
    InterlockedExchange(&g_slices_hashed, 0);
    InterlockedExchange(&g_heads_read, 0);
    InterlockedExchange(&g_reads, 0);
    InterlockedExchange64(&g_bytes_hashed, 0);
}
