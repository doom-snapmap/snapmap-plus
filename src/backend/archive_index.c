/* archive_index.c -- see archive_index.h. Single shared read-only parser and HANDLE pool for
 * base\snap_gameresources and base\gameresources. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../common/text.h"
#include "../common/wide_path.h"
#include "archive_index.h"
#include "raw_deflate.h"

#define AI_MAX_PINDEX   (64u << 20)
#define AI_MAX_ROWS     1000000u
#define AI_MAX_TYPES    2048u
#define AI_HEAD_STORED  2048u

const char *const sh_archive_container_name[SH_ARCHIVE_CONTAINERS] = {
    "snap_gameresources",
    "gameresources"
};

enum { AI_NEW = 0, AI_READY = 1, AI_FAILED = -1 };

static SRWLOCK g_lock = SRWLOCK_INIT;
static volatile LONG g_state = AI_NEW;
static volatile LONG g_gen = 0;
static volatile LONG g_parse_count = 0;

static char *g_root;
static char *g_cause;
static sh_archive_row *g_rows;
static uint32_t g_nrows;
static char *g_strings;
static size_t g_strings_len;
static char **g_types;
static uint16_t g_ntypes;
static HANDLE g_files[SH_ARCHIVE_CONTAINERS][2];
static int g_box_loaded[SH_ARCHIVE_CONTAINERS];
static int g_box_pindex[SH_ARCHIVE_CONTAINERS];
static size_t g_raw_index_bytes;
static double g_load_ms;

static __inline char ai_fold(char c)
{
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c == '\\' ? '/' : c;
}

static unsigned ai_be32(const unsigned char *p)
{
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | p[3];
}

static unsigned ai_le32(const unsigned char *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}

static double ai_now_ms(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

static wchar_t *ai_wpath(const char *utf8)
{
    int need;
    wchar_t *buf;
    size_t cap;
    if (!utf8 || !utf8[0]) return NULL;
    need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (need <= 0) return NULL;
    cap = (size_t)need + 16u;
    if (cap > SH_WPATH_MAX) cap = SH_WPATH_MAX;
    buf = (wchar_t *)malloc(cap * sizeof *buf);
    if (!buf) return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, buf, (int)cap) <= 0) {
        free(buf);
        return NULL;
    }
    (void)sh_wpath_long(buf, cap);
    return buf;
}

static char *ai_utf8_from_w(const wchar_t *w)
{
    int need;
    char *out;
    if (!w || !w[0]) return NULL;
    if (!wcsncmp(w, L"\\\\?\\UNC\\", 8)) {
        need = WideCharToMultiByte(CP_UTF8, 0, w + 8, -1, NULL, 0, NULL, NULL);
        if (need <= 0) return NULL;
        out = (char *)malloc((size_t)need + 2u);
        if (!out) return NULL;
        out[0] = '\\'; out[1] = '\\';
        if (WideCharToMultiByte(CP_UTF8, 0, w + 8, -1, out + 2, need, NULL, NULL) <= 0) { free(out); return NULL; }
        return out;
    }
    if (!wcsncmp(w, L"\\\\?\\", 4)) w += 4;
    need = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (need <= 0) return NULL;
    out = (char *)malloc((size_t)need);
    if (!out) return NULL;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, need, NULL, NULL) <= 0) { free(out); return NULL; }
    return out;
}

static char *ai_default_root(void)
{
    DWORD cap = MAX_PATH, n;
    wchar_t *exe = NULL, *slash;
    char *out;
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
    out = ai_utf8_from_w(exe);
    free(exe);
    return out;
}

static HANDLE ai_open_read(const char *path_utf8, int random)
{
    wchar_t *w = ai_wpath(path_utf8);
    HANDLE h;
    if (!w) return INVALID_HANDLE_VALUE;
    h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                    random ? FILE_FLAG_RANDOM_ACCESS : FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    free(w);
    return h;
}

static char *ai_base_path(const char *root, const char *stem, const char *ext)
{
    return sh_textf("%s\\base\\%s.%s", root ? root : "", stem, ext);
}

int sh_archive_pread(HANDLE h, uint64_t offset, void *buf, uint32_t n)
{
    OVERLAPPED ov;
    DWORD got = 0;
    unsigned char *p = (unsigned char *)buf;
    if (!h || h == INVALID_HANDLE_VALUE) return 0;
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

static void *ai_alloc(size_t n, int to_process_heap)
{
    return to_process_heap ? HeapAlloc(GetProcessHeap(), 0, n ? n : 1u) : malloc(n ? n : 1u);
}

static void ai_free(void *p, int to_process_heap)
{
    if (!p) return;
    if (to_process_heap) HeapFree(GetProcessHeap(), 0, p);
    else free(p);
}

unsigned char *sh_archive_read_handle(HANDLE h, uint64_t offset, uint32_t usz, uint32_t csz,
                                      int to_process_heap, size_t *out_len)
{
    unsigned char *out, *stored;
    if (out_len) *out_len = 0;
    if (!h || h == INVALID_HANDLE_VALUE) return NULL;
    if (!usz || !csz || usz > SH_ARCHIVE_MAX_SLICE || csz > SH_ARCHIVE_MAX_SLICE) return NULL;
    out = (unsigned char *)ai_alloc(usz, to_process_heap);
    if (!out) return NULL;
    if (csz == usz) {
        if (!sh_archive_pread(h, offset, out, usz)) { ai_free(out, to_process_heap); return NULL; }
        if (out_len) *out_len = usz;
        return out;
    }
    stored = (unsigned char *)malloc(csz);
    if (!stored || !sh_archive_pread(h, offset, stored, csz)) {
        free(stored);
        ai_free(out, to_process_heap);
        return NULL;
    }
    {
        size_t n = sh_inflate_raw(stored, csz, out, usz);
        free(stored);
        if (n != usz) { ai_free(out, to_process_heap); return NULL; }
        if (out_len) *out_len = n;
        return out;
    }
}

size_t sh_archive_read_head(HANDLE h, uint64_t offset, uint32_t usz, uint32_t csz,
                            unsigned char *out, size_t want_cap)
{
    uint32_t want, take;
    if (!h || h == INVALID_HANDLE_VALUE || !out || !want_cap) return 0;
    if (!usz || !csz || usz > SH_ARCHIVE_MAX_SLICE || csz > SH_ARCHIVE_MAX_SLICE) return 0;
    want = usz < want_cap ? usz : (uint32_t)want_cap;
    if (csz == usz)
        return sh_archive_pread(h, offset, out, want) ? want : 0;
    for (take = csz < AI_HEAD_STORED ? csz : AI_HEAD_STORED;; take = csz) {
        unsigned char *stored = (unsigned char *)malloc(take);
        size_t got = stored && sh_archive_pread(h, offset, stored, take)
                   ? sh_inflate_raw_head(stored, take, out, want) : 0;
        free(stored);
        if (got == want) return got;
        if (take == csz) return 0;
    }
}

static unsigned char *ai_read_whole(const char *path, size_t max_bytes, size_t *out_len)
{
    HANDLE h = ai_open_read(path, 0);
    LARGE_INTEGER sz;
    unsigned char *buf;
    *out_len = 0;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || (unsigned long long)sz.QuadPart > max_bytes) {
        CloseHandle(h);
        return NULL;
    }
    buf = (unsigned char *)malloc((size_t)sz.QuadPart);
    if (!buf || !sh_archive_pread(h, 0, buf, (uint32_t)sz.QuadPart)) {
        free(buf);
        CloseHandle(h);
        return NULL;
    }
    CloseHandle(h);
    *out_len = (size_t)sz.QuadPart;
    return buf;
}

int sh_archive_parse_buffer(const unsigned char *buf, size_t len, int allow_patch,
                            int (*visit)(void *ctx, const sh_archive_raw_row *row), void *ctx)
{
    unsigned rows, r, body_len;
    size_t pos;
    if (!buf || len < 0x24u || buf[0] != 0x05 || memcmp(buf + 1, "SER", 3) != 0) return 0;
    body_len = ai_be32(buf + 4);
    if (body_len != 0 && (size_t)body_len != len - 0x20u) return 0;
    rows = ai_be32(buf + 0x20);
    if (rows > AI_MAX_ROWS) return 0;
    if (rows == 0) return (len == 0x24u || len == 0x28u) ? 1 : 0;

    pos = 0x24u;
    for (r = 0; r < rows; r++) {
        const unsigned char *s[3];
        unsigned n[3], k, i;
        const unsigned char *fixed;
        sh_archive_raw_row raw;
        int vr;
        if (len - pos < 4u) return 0;
        pos += 4u;
        for (k = 0; k < 3; k++) {
            if (len - pos < 4u) return 0;
            n[k] = ai_le32(buf + pos);
            pos += 4u;
            if (n[k] > SH_ARCHIVE_MAX_FIELD || n[k] > len - pos) return 0;
            for (i = 0; i < n[k]; i++)
                if (buf[pos + i] == 0 || buf[pos + i] > 0x7e) return 0;
            s[k] = buf + pos;
            pos += n[k];
        }
        if (len - pos < 21u) return 0;
        fixed = buf + pos;
        pos += 21u;
        if (fixed[20] > 1u || (fixed[20] == 1u && !allow_patch)) return 0;
        if (visit) {
            raw.type = (const char *)s[0];
            raw.type_len = n[0];
            raw.name = (const char *)s[1];
            raw.name_len = n[1];
            raw.path = (const char *)s[2];
            raw.path_len = n[2];
            raw.offset = ((uint64_t)ai_be32(fixed) << 32) | ai_be32(fixed + 4);
            raw.size = ai_be32(fixed + 8);
            raw.zsize = ai_be32(fixed + 12);
            raw.selector = fixed[20];
            vr = visit(ctx, &raw);
            if (vr <= 0) return vr;
        }
    }
    return (pos == len || (body_len == 0 && len - pos == 4u)) ? 1 : 0;
}

static int ai_grow(void **p, size_t *cap, size_t need, size_t elem)
{
    size_t nc;
    void *g;
    if (need <= *cap) return 1;
    nc = *cap ? *cap : 4096u;
    while (nc < need) nc *= 2u;
    g = realloc(*p, nc * elem);
    if (!g) return 0;
    *p = g;
    *cap = nc;
    return 1;
}

static int ai_intern_type(const char *type, uint32_t len, uint16_t *out_id)
{
    uint16_t i;
    char *copy;
    for (i = 0; i < g_ntypes; i++)
        if (strlen(g_types[i]) == len && !memcmp(g_types[i], type, len)) { *out_id = i; return 1; }
    if (g_ntypes >= AI_MAX_TYPES) return 0;
    {
        char **bigger = (char **)realloc(g_types, ((size_t)g_ntypes + 1u) * sizeof *bigger);
        if (!bigger) return -1;
        g_types = bigger;
    }
    copy = (char *)malloc((size_t)len + 1u);
    if (!copy) return -1;
    if (len) memcpy(copy, type, len);
    copy[len] = 0;
    g_types[g_ntypes] = copy;
    *out_id = g_ntypes++;
    return 1;
}

typedef struct ai_load_ctx {
    int container;
    size_t rows_cap;
    size_t strings_cap;
} ai_load_ctx;

static int ai_row_visit(void *user, const sh_archive_raw_row *raw)
{
    ai_load_ctx *c = (ai_load_ctx *)user;
    uint16_t type_id = 0;
    int tr;
    const char *path_src = raw->path_len ? raw->path : raw->name;
    uint32_t path_len = raw->path_len ? raw->path_len : raw->name_len;
    int name_is_folded_path = (raw->name_len == path_len);
    uint32_t i;
    size_t need_str;
    sh_archive_row *row;

    tr = ai_intern_type(raw->type, raw->type_len, &type_id);
    if (tr <= 0) return tr;

    if (name_is_folded_path) {
        for (i = 0; i < path_len; i++) {
            if (raw->name[i] != ai_fold(path_src[i])) { name_is_folded_path = 0; break; }
        }
    }
    need_str = g_strings_len + (size_t)raw->name_len + 1u + (name_is_folded_path ? 0u : (size_t)path_len + 1u);
    if (need_str > 0xffffffffu) return -1;
    if (!ai_grow((void **)&g_rows, &c->rows_cap, (size_t)g_nrows + 1u, sizeof(sh_archive_row)) ||
        !ai_grow((void **)&g_strings, &c->strings_cap, need_str, 1u))
        return -1;

    row = &g_rows[g_nrows++];
    row->offset = raw->offset;
    row->size = raw->size;
    row->zsize = raw->zsize;
    row->type_id = type_id;
    row->container = (uint8_t)c->container;
    row->selector = raw->selector;

    row->name_off = (uint32_t)g_strings_len;
    if (raw->name_len) memcpy(g_strings + g_strings_len, raw->name, raw->name_len);
    g_strings[g_strings_len + raw->name_len] = 0;
    g_strings_len += (size_t)raw->name_len + 1u;

    if (name_is_folded_path) {
        row->path_off = row->name_off;
    } else {
        row->path_off = (uint32_t)g_strings_len;
        for (i = 0; i < path_len; i++) g_strings[g_strings_len + i] = ai_fold(path_src[i]);
        g_strings[g_strings_len + path_len] = 0;
        g_strings_len += (size_t)path_len + 1u;
    }
    return 1;
}

static void ai_free_table_locked(void)
{
    int c, s;
    uint16_t t;
    for (c = 0; c < SH_ARCHIVE_CONTAINERS; c++) {
        for (s = 0; s < 2; s++) {
            if (g_files[c][s] && g_files[c][s] != INVALID_HANDLE_VALUE) CloseHandle(g_files[c][s]);
            g_files[c][s] = NULL;
        }
        g_box_loaded[c] = 0;
        g_box_pindex[c] = 0;
    }
    free(g_rows); g_rows = NULL; g_nrows = 0;
    free(g_strings); g_strings = NULL; g_strings_len = 0;
    for (t = 0; t < g_ntypes; t++) free(g_types[t]);
    free(g_types); g_types = NULL; g_ntypes = 0;
    g_raw_index_bytes = 0;
}

static void ai_load_locked(void)
{
    ai_load_ctx ctx;
    double t0 = ai_now_ms();
    int c, any = 0;
    memset(&ctx, 0, sizeof ctx);
    ai_free_table_locked();
    if (!g_root || !g_root[0]) { free(g_root); g_root = ai_default_root(); }
    free(g_cause); g_cause = NULL;

    for (c = 0; c < SH_ARCHIVE_CONTAINERS; c++) {
        char *res_path = ai_base_path(g_root, sh_archive_container_name[c], "resources");
        HANDLE res = res_path ? ai_open_read(res_path, 1) : INVALID_HANDLE_VALUE;
        int pindex;
        free(res_path);
        if (res == INVALID_HANDLE_VALUE) continue;

        for (pindex = 1; pindex >= 0; pindex--) {
            HANDLE patch = INVALID_HANDLE_VALUE;
            char *idx_path;
            unsigned char *buf;
            size_t len = 0;
            uint32_t saved_rows = g_nrows;
            size_t saved_str = g_strings_len;
            int ok;

            if (pindex) {
                char *pat_path = ai_base_path(g_root, sh_archive_container_name[c], "patch");
                patch = pat_path ? ai_open_read(pat_path, 1) : INVALID_HANDLE_VALUE;
                free(pat_path);
                if (patch == INVALID_HANDLE_VALUE) continue;
            }
            idx_path = ai_base_path(g_root, sh_archive_container_name[c], pindex ? "pindex" : "index");
            buf = idx_path ? ai_read_whole(idx_path, AI_MAX_PINDEX, &len) : NULL;
            free(idx_path);
            if (!buf) {
                if (patch != INVALID_HANDLE_VALUE) CloseHandle(patch);
                continue;
            }
            ctx.container = c;
            ok = sh_archive_parse_buffer(buf, len, pindex, ai_row_visit, &ctx);
            free(buf);
            if (ok < 0) {
                if (patch != INVALID_HANDLE_VALUE) CloseHandle(patch);
                CloseHandle(res);
                sh_text_set(&g_cause, "out of memory reading the installed indexes");
                goto fail;
            }
            if (!ok) {
                g_nrows = saved_rows;
                g_strings_len = saved_str;
                if (patch != INVALID_HANDLE_VALUE) CloseHandle(patch);
                continue;
            }
            g_files[c][0] = res;
            g_files[c][1] = pindex ? patch : INVALID_HANDLE_VALUE;
            g_box_loaded[c] = 1;
            g_box_pindex[c] = pindex;
            g_raw_index_bytes += len;
            any = 1;
            res = INVALID_HANDLE_VALUE;
            break;
        }
        if (res != INVALID_HANDLE_VALUE) CloseHandle(res);
    }

    if (!any) {
        sh_text_set(&g_cause, "no installed index under %s\\base", g_root ? g_root : "the game's folder");
        goto fail;
    }
    /* Shrink working buffers to exact size. */
    if (g_nrows) {
        sh_archive_row *exact = (sh_archive_row *)realloc(g_rows, (size_t)g_nrows * sizeof *exact);
        if (exact) g_rows = exact;
    }
    if (g_strings_len) {
        char *exact = (char *)realloc(g_strings, g_strings_len);
        if (exact) g_strings = exact;
    }
    g_load_ms = ai_now_ms() - t0;
    InterlockedIncrement(&g_parse_count);
    InterlockedIncrement(&g_gen);
    InterlockedExchange(&g_state, AI_READY);
    return;

fail:
    ai_free_table_locked();
    InterlockedIncrement(&g_gen);
    InterlockedExchange(&g_state, AI_FAILED);
}

int sh_archive_ready(void)
{
    LONG s = InterlockedCompareExchange(&g_state, 0, 0);
    if (s != AI_NEW) return s == AI_READY;
    AcquireSRWLockExclusive(&g_lock);
    if (InterlockedCompareExchange(&g_state, 0, 0) == AI_NEW) ai_load_locked();
    ReleaseSRWLockExclusive(&g_lock);
    return InterlockedCompareExchange(&g_state, 0, 0) == AI_READY;
}

static int ai_same_root(const char *a, const char *b)
{
    size_t la, lb;
    if (!a || !b) return 0;
    la = strlen(a);
    lb = strlen(b);
    while (la > 0 && (a[la - 1] == '\\' || a[la - 1] == '/')) la--;
    while (lb > 0 && (b[lb - 1] == '\\' || b[lb - 1] == '/')) lb--;
    if (la != lb) return 0;
    for (size_t i = 0; i < la; i++)
        if (ai_fold(a[i]) != ai_fold(b[i])) return 0;
    return 1;
}

void sh_archive_set_root_utf8(const char *doom_root)
{
    AcquireSRWLockExclusive(&g_lock);
    ai_free_table_locked();
    free(g_root);
    g_root = (doom_root && doom_root[0]) ? sh_text(doom_root) : NULL;
    free(g_cause);
    g_cause = NULL;
    InterlockedIncrement(&g_gen);
    InterlockedExchange(&g_state, AI_NEW);
    ReleaseSRWLockExclusive(&g_lock);
}

void sh_archive_set_root_w(const wchar_t *doom_root)
{
    char *utf8 = (doom_root && doom_root[0]) ? ai_utf8_from_w(doom_root) : NULL;
    AcquireSRWLockExclusive(&g_lock);
    {
        char *def = NULL;
        const char *cur = g_root;
        if (!cur || !cur[0]) { def = ai_default_root(); cur = def; }
        if (utf8 && cur && ai_same_root(cur, utf8)) {
            free(def);
            free(utf8);
            ReleaseSRWLockExclusive(&g_lock);
            return;
        }
        free(def);
    }
    ai_free_table_locked();
    free(g_root);
    g_root = utf8;
    free(g_cause);
    g_cause = NULL;
    InterlockedIncrement(&g_gen);
    InterlockedExchange(&g_state, AI_NEW);
    ReleaseSRWLockExclusive(&g_lock);
}

const char *sh_archive_root_utf8(void)
{
    const char *r;
    AcquireSRWLockExclusive(&g_lock);
    if (!g_root || !g_root[0]) { free(g_root); g_root = ai_default_root(); }
    r = g_root ? g_root : "";
    ReleaseSRWLockExclusive(&g_lock);
    return r;
}

uint32_t sh_archive_generation(void)
{
    return (uint32_t)InterlockedCompareExchange(&g_gen, 0, 0);
}

uint32_t sh_archive_row_count(void) { return g_nrows; }
const sh_archive_row *sh_archive_rows(void) { return g_rows; }
const char *sh_archive_strings(void) { return g_strings; }
size_t sh_archive_strings_len(void) { return g_strings_len; }
const char *sh_archive_type_name(uint16_t type_id) { return type_id < g_ntypes ? g_types[type_id] : ""; }
uint16_t sh_archive_type_count(void) { return g_ntypes; }
int sh_archive_box_loaded(int container) { return (container >= 0 && container < SH_ARCHIVE_CONTAINERS) ? g_box_loaded[container] : 0; }
int sh_archive_box_pindex(int container) { return (container >= 0 && container < SH_ARCHIVE_CONTAINERS) ? g_box_pindex[container] : 0; }
size_t sh_archive_raw_index_bytes(void) { return g_raw_index_bytes; }
double sh_archive_load_ms(void) { return g_load_ms; }
const char *sh_archive_cause(void) { return g_cause ? g_cause : ""; }
uint32_t sh_archive_parse_count(void) { return (uint32_t)InterlockedCompareExchange(&g_parse_count, 0, 0); }

HANDLE sh_archive_handle(int container, int selector)
{
    HANDLE h;
    if (container < 0 || container >= SH_ARCHIVE_CONTAINERS || selector < 0 || selector > 1)
        return INVALID_HANDLE_VALUE;
    h = g_files[container][selector];
    return h ? h : INVALID_HANDLE_VALUE;
}

unsigned char *sh_archive_read_slice(int container, int selector, uint64_t offset,
                                     uint32_t usz, uint32_t csz, int to_process_heap, size_t *out_len)
{
    HANDLE h = sh_archive_handle(container, selector);
    return sh_archive_read_handle(h, offset, usz, csz, to_process_heap, out_len);
}

HANDLE sh_archive_open_container_file(int container, int selector)
{
    char *path;
    HANDLE h;
    if (container < 0 || container >= SH_ARCHIVE_CONTAINERS || selector < 0 || selector > 1)
        return INVALID_HANDLE_VALUE;
    AcquireSRWLockShared(&g_lock);
    path = ai_base_path(g_root, sh_archive_container_name[container], selector ? "patch" : "resources");
    ReleaseSRWLockShared(&g_lock);
    h = path ? ai_open_read(path, 1) : INVALID_HANDLE_VALUE;
    free(path);
    return h;
}

void sh_archive_shutdown(void)
{
    AcquireSRWLockExclusive(&g_lock);
    ai_free_table_locked();
    free(g_cause);
    g_cause = NULL;
    InterlockedIncrement(&g_gen);
    InterlockedExchange(&g_state, AI_NEW);
    ReleaseSRWLockExclusive(&g_lock);
}
