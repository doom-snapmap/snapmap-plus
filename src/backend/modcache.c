/* modcache.c -- see modcache.h. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modcache.h"
#include "modtransfer.h"
#include "mod_paths.h"
#include "composition_path.h"
#include "modmanifest.h"
#include "modpublish.h"
#include "modunit.h"
#include "modbundle.h"
#include "modserve.h"   /* SH_MODSERVE_STANDIN_DIR: the stand-in rows' folder */
#include "modauthor.h"  /* a unit's root as the engine names it, for its label */
#include "modsalt.h"
#include "modprog.h"
#include "modzip.h"
#include "map_carrier.h"
#include "mp_json.h"
#include "standin_rows.h"
#include "decl_tree.h"
#include "grid_room.h"
#include "backend_log.h"
#include "saved_maps.h"
#include "sha256.h"
#include "../common/text.h"

static SRWLOCK g_lock = SRWLOCK_INIT;     /* the rows, the notices, the local index, the settings */
static SRWLOCK g_blob_lock = SRWLOCK_INIT;   /* per-SHA in-flight blob table (no global serialization across distinct blobs) */
static CONDITION_VARIABLE g_blob_cv = CONDITION_VARIABLE_INIT;
static char (*g_blob_inflight)[SH_MB_HASH_HEX + 1];
static size_t g_nblob_inflight;
static SRWLOCK g_disk = SRWLOCK_INIT;     /* the cache's folders: a composition put in place, the sweep */
static char *g_mods_root;                  /* override (tests, tools); NULL: the product's */
static char *g_saved_dir, *g_published_dir;
static sh_cache_local_fn g_local_fn;
static void *g_local_ctx;
static sh_mb_resolver g_resolver;
static int g_resolver_set;
static int (*g_rescan)(void);
static sh_cache_library_fn g_library;
static SRWLOCK g_library_lock = SRWLOCK_INIT;
static const char *(*g_store_root)(void);
static sh_unit_game_fn g_unit_game_fn;
static void *g_unit_game_ctx;
static unsigned long long g_parallel_archive_min_bytes = 32ull << 20;
static __declspec(thread) int t_published_probe;

typedef struct mc_inflight { char hash[SH_CACHE_HASH_HEX + 1]; unsigned refs; } mc_inflight;
static mc_inflight *g_inflight_units;
static size_t g_ninflight_units;
static mc_inflight *g_inflight_comps;
static size_t g_ninflight_comps;

static int mc_hex64(const char *s);

static void mc_inflight_add(mc_inflight **list, size_t *n, const char *hash)
{
    size_t i;
    if (!mc_hex64(hash)) return;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < *n; i++) {
        if (!strcmp((*list)[i].hash, hash)) { (*list)[i].refs++; ReleaseSRWLockExclusive(&g_lock); return; }
    }
    {
        mc_inflight *grown = (mc_inflight *)realloc(*list, (*n + 1) * sizeof *grown);
        if (grown) {
            *list = grown;
            strcpy_s((*list)[*n].hash, sizeof (*list)[*n].hash, hash);
            (*list)[*n].refs = 1;
            (*n)++;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

static void mc_inflight_drop(mc_inflight **list, size_t *n, const char *hash)
{
    size_t i;
    if (!mc_hex64(hash)) return;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < *n; i++) {
        if (strcmp((*list)[i].hash, hash)) continue;
        if ((*list)[i].refs > 1) (*list)[i].refs--;
        else (*list)[i] = (*list)[--(*n)];
        break;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

void sh_cache_hold_unit(const char *hash) { mc_inflight_add(&g_inflight_units, &g_ninflight_units, hash); }
void sh_cache_release_unit(const char *hash) { mc_inflight_drop(&g_inflight_units, &g_ninflight_units, hash); }

static void mc_log(const char *line) { backend_log(line); }
static void mc_logf(const char *fmt, ...)
{
    va_list ap;
    char *line;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    if (line) { mc_log(line); free(line); }
}

void sh_cache_set_mods_root(const char *mods_root)
{
    AcquireSRWLockExclusive(&g_lock);
    free(g_mods_root);
    g_mods_root = mods_root ? sh_text(mods_root) : NULL;
    ReleaseSRWLockExclusive(&g_lock);
    sh_cache_local_changed();
}

void sh_cache_set_store_root(const char *(*fn)(void)) { g_store_root = fn; }

static char *mc_mods_root(void)
{
    char *out;
    AcquireSRWLockShared(&g_lock);
    out = g_mods_root ? sh_text(g_mods_root) : NULL;
    ReleaseSRWLockShared(&g_lock);
    if (!out && g_store_root && g_store_root()) out = sh_text(g_store_root());
    return out;
}

char *sh_cache_root(void)
{
    char *mods = mc_mods_root(), *cache = sh_mod_cache_dir(mods);
    char *out = cache ? sh_textf("%s\\content", cache) : NULL;
    free(mods);
    free(cache);
    return out;
}

void sh_cache_set_resolver(const sh_mb_resolver *resolver)
{
    if (resolver) { g_resolver = *resolver; g_resolver_set = 1; }
    else { memset(&g_resolver, 0, sizeof g_resolver); g_resolver_set = 0; }
}

void sh_cache_published_probe(int on) { t_published_probe = on; }

void sh_cache_set_unit_game(int (*fn)(void *context, const char *request, char sha256[SH_CACHE_HASH_HEX + 1],
                                      char *source, size_t cap), void *context)
{
    AcquireSRWLockExclusive(&g_lock);
    g_unit_game_fn = fn;
    g_unit_game_ctx = context;
    ReleaseSRWLockExclusive(&g_lock);
}

void sh_cache_set_parallel_archive_threshold(unsigned long long min_bytes)
{
    AcquireSRWLockExclusive(&g_lock);
    g_parallel_archive_min_bytes = min_bytes ? min_bytes : (32ull << 20);
    ReleaseSRWLockExclusive(&g_lock);
}

static unsigned long long mc_parallel_archive_min_bytes(void)
{
    unsigned long long v;
    AcquireSRWLockShared(&g_lock);
    v = g_parallel_archive_min_bytes;
    ReleaseSRWLockShared(&g_lock);
    return v ? v : (32ull << 20);
}

static int mc_unit_game_default(void *context, const char *request, char sha256[SH_MB_HASH_HEX + 1], char *source,
                                size_t cap)
{
    unsigned long long size = 0;
    int got;
    (void)context;
    if (sh_modprog_owns(request)) {
        unsigned char *bytes = NULL;
        size_t len = 0;
        if (sh_modprog_read(request, &bytes, &len) != SH_MB_STOCK_OK || !bytes) return -1;
        sh_mb_sha256_hex(bytes, len, sha256);
        HeapFree(GetProcessHeap(), 0, bytes);
        strcpy_s(source, cap, SH_MODPROG_CONTAINER);
        return 1;
    }
    got = sh_mb_stock_identify(request, sha256, &size);
    if (got == SH_MB_STOCK_ABSENT) return 0;
    if (got != SH_MB_STOCK_OK) return -1;
    if (!sh_mb_stock_container(request, sha256, source, cap)) strcpy_s(source, cap, "loose");
    return 1;
}

void sh_cache_set_rescan(int (*rescan)(void)) { g_rescan = rescan; }
void sh_cache_set_library(sh_cache_library_fn fn) { g_library = fn; }
void sh_cache_library_import_begin(void) { AcquireSRWLockShared(&g_library_lock); }
void sh_cache_library_import_end(void) { ReleaseSRWLockShared(&g_library_lock); }

int sh_cache_composition_hash(const char *salt, const char *const *units, size_t count, char out[SH_CACHE_HASH_HEX + 1])
{
    return sh_modmanifest_composition_hash(salt, units, count, out);
}

static int mc_hex64(const char *s)
{
    size_t i;
    if (!s) return 0;
    for (i = 0; i < 64; i++) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return s[64] == 0;
}

static void mc_slashes(char *p) { for (; p && *p; p++) if (*p == '/') *p = '\\'; }

static int mc_mkdirs(const char *path)
{
    wchar_t *w = sh_mb_wpath(path), *p;
    int ok = 1;
    if (!w) return 0;
    DWORD attr = GetFileAttributesW(w);
    if (attr != INVALID_FILE_ATTRIBUTES) { free(w); return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0; }
    for (p = w + 1; *p; p++) {
        if (*p != L'\\') continue;
        if (p > w && p[-1] == L':') continue;
        if (p >= w + 4 && !wcsncmp(w, L"\\\\?\\", 4) && p == w + 3) continue;
        *p = 0;
        CreateDirectoryW(w, NULL);
        *p = L'\\';
    }
    if (!CreateDirectoryW(w, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) ok = 0;
    free(w);
    return ok;
}

static int mc_exists(const char *path, unsigned long long *size)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    wchar_t *w = sh_mb_wpath(path);
    int ok = w && GetFileAttributesExW(w, GetFileExInfoStandard, &a) && !(a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    if (ok && size) *size = ((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    free(w);
    return ok;
}

/* 1 when the file was last written more than `seconds` ago. */
static int mc_untouched_for(const char *path, unsigned long long seconds)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    FILETIME now;
    ULARGE_INTEGER t, n;
    wchar_t *w = sh_mb_wpath(path);
    int ok = w && GetFileAttributesExW(w, GetFileExInfoStandard, &a);
    free(w);
    if (!ok) return 0;
    GetSystemTimeAsFileTime(&now);
    t.LowPart = a.ftLastWriteTime.dwLowDateTime; t.HighPart = a.ftLastWriteTime.dwHighDateTime;
    n.LowPart = now.dwLowDateTime; n.HighPart = now.dwHighDateTime;
    return n.QuadPart > t.QuadPart && (n.QuadPart - t.QuadPart) / 10000000ull > seconds;
}

static int mc_dir_exists(const char *path)
{
    wchar_t *w = sh_mb_wpath(path);
    DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    free(w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}

#ifndef FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE
#define FILE_DISPOSITION_FLAG_DELETE                   0x00000001
#define FILE_DISPOSITION_FLAG_POSIX_SEMANTICS          0x00000002
#define FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE 0x00000010
#endif
typedef struct mc_disposition_ex { DWORD Flags; } mc_disposition_ex;
#define MC_FILE_DISPOSITION_INFO_EX ((FILE_INFO_BY_HANDLE_CLASS)21)

/* Unlink one file or hard link without stripping FILE_ATTRIBUTE_READONLY from shared cache blob inodes. */
static int mc_unlink_w(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, DELETE | FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    int shared = 0;
    if (h == INVALID_HANDLE_VALUE) {
        h = CreateFileW(path, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                        FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    }
    if (h != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION fi;
        mc_disposition_ex d;
        BOOL done;
        if (GetFileInformationByHandle(h, &fi) && fi.nNumberOfLinks > 1) shared = 1;
        d.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS |
                  FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE;
        done = SetFileInformationByHandle(h, MC_FILE_DISPOSITION_INFO_EX, &d, sizeof d);
        CloseHandle(h);
        if (done) return 1;
    }
    if (!shared) SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    return DeleteFileW(path) != 0;
}

static int mc_delete(const char *path)
{
    wchar_t *w = sh_mb_wpath(path);
    int ok = w ? mc_unlink_w(w) : 0;
    free(w);
    return ok;
}

static void mc_rmtree_w(const wchar_t *top)
{
    if (GetFileAttributesW(top) & FILE_ATTRIBUTE_REPARSE_POINT) { RemoveDirectoryW(top); return; }
    WIN32_FIND_DATAW fd;
    wchar_t *pattern = sh_wtextf(L"%s\\*", top);
    HANDLE h = pattern ? FindFirstFileW(pattern, &fd) : INVALID_HANDLE_VALUE;
    free(pattern);
    while (h != INVALID_HANDLE_VALUE) {
        if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) {
            wchar_t *child = sh_wtextf(L"%s\\%s", top, fd.cFileName);
            if (child) {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                    mc_rmtree_w(child);
                else (void)mc_unlink_w(child);
                free(child);
            }
        }
        if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
    }
    RemoveDirectoryW(top);
}

static int mc_rmtree(const char *path)
{
    wchar_t *w = sh_mb_wpath(path);
    int ok;
    if (!w) return 0;
    mc_rmtree_w(w);
    ok = GetFileAttributesW(w) == INVALID_FILE_ATTRIBUTES;
    free(w);
    return ok;
}

static int mc_move(const char *from, const char *to)
{
    wchar_t *a = sh_mb_wpath(from), *b = sh_mb_wpath(to);
    DWORD error = ERROR_NOT_ENOUGH_MEMORY;
    if (a && b) {
        for (unsigned attempt = 0; ; attempt++) {
            if (MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING)) { error = ERROR_SUCCESS; break; }
            error = GetLastError();
            if (attempt == 7 || (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION &&
                                 error != ERROR_ACCESS_DENIED)) break;
            Sleep(16u << attempt);
        }
    }
    free(a);
    free(b);
    SetLastError(error);
    return error == ERROR_SUCCESS;
}

static int mc_write(const char *path, const void *data, size_t len)
{
    char *tmp = sh_textf("%s.tmp-%lu", path, GetCurrentThreadId());
    wchar_t *w = tmp ? sh_mb_wpath(tmp) : NULL;
    HANDLE h;
    DWORD put = 0;
    int ok = 0;
    if (w) {
        h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            ok = len <= 0xFFFFFFFFu && WriteFile(h, data, (DWORD)len, &put, NULL) && put == (DWORD)len && FlushFileBuffers(h);
            CloseHandle(h);
        }
    }
    if (ok) ok = mc_move(tmp, path);
    if (!ok && tmp) mc_delete(tmp);
    free(w);
    free(tmp);
    return ok;
}

/* Atomic temp-write and rename without per-file FlushFileBuffers: used for content-addressed cache blobs, which are
 * verified by SHA-256 on read and re-fetchable if a power loss ever tore an un-flushed write. */
static int mc_write_fast(const char *path, const void *data, size_t len)
{
    char *tmp = sh_textf("%s.tmp-%lu", path, GetCurrentThreadId());
    wchar_t *w = tmp ? sh_mb_wpath(tmp) : NULL;
    HANDLE h;
    DWORD put = 0;
    int ok = 0;
    if (w) {
        h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            ok = len <= 0xFFFFFFFFu && WriteFile(h, data, (DWORD)len, &put, NULL) && put == (DWORD)len;
            CloseHandle(h);
        }
    }
    if (ok) ok = mc_move(tmp, path);
    if (!ok && tmp) mc_delete(tmp);
    free(w);
    free(tmp);
    return ok;
}

/* <cache>\<sub> (malloc'd). */
static char *mc_path(const char *fmt, ...)
{
    va_list ap;
    char *root = sh_cache_root(), *rel, *out = NULL;
    if (!root) return NULL;
    va_start(ap, fmt);
    rel = sh_vtextf(fmt, ap);
    va_end(ap);
    if (rel) out = sh_textf("%s\\%s", root, rel);
    free(rel);
    free(root);
    return out;
}

static int mc_blob_verified(const char *path, const char *sha, unsigned long long size)
{
    char have[SH_MB_HASH_HEX + 1];
    unsigned long long got = 0;
    return path && mc_hex64(sha) && sh_mb_sha256_file(path, &got, have) && got == size && !strcmp(have, sha);
}

static char *mc_blob_path(const char *sha, unsigned long long *size)
{
    char *p;
    if (!mc_hex64(sha)) return NULL;
    p = mc_path("files\\%.2s\\%s", sha, sha);
    if (p && !mc_exists(p, size)) { free(p); p = NULL; }
    return p;
}

/* Cached blob path when its size matches `size`; evicts wrong-size blobs so fetches recover instead of livelocking. */
static char *mc_blob_sized_path(const char *sha, unsigned long long size)
{
    unsigned long long got = 0;
    char *p = mc_blob_path(sha, &got);
    if (p && got != size) {
        mc_logf("MODS: content: cached file %.16s has size %llu (expected %llu); evicted", sha, got, size);
        mc_delete(p);
        free(p);
        return NULL;
    }
    return p;
}

/* Cached blob path verified by size and SHA-256; evicts corrupt blobs so fetches/repairs recover. */
static char *mc_blob_verified_path(const char *sha, unsigned long long size)
{
    char *p = mc_blob_sized_path(sha, size);
    if (p && !mc_blob_verified(p, sha, size)) {
        mc_logf("MODS: content: cached file %.16s failed SHA-256 check; evicted", sha);
        mc_delete(p);
        free(p);
        return NULL;
    }
    return p;
}

char *sh_cache_blob_path(const char *sha) { return mc_blob_path(sha, NULL); }

static int mc_put_blob_locked(const char *from, const char *sha, unsigned long long size)
{
    char *dest, *dir;
    wchar_t *w;
    int ok;
    dir = mc_path("files\\%.2s", sha);
    dest = mc_path("files\\%.2s\\%s", sha, sha);
    ok = dir && dest && mc_mkdirs(dir);
    if (ok && mc_exists(dest, NULL)) {
        if (mc_blob_verified(dest, sha, size)) {
            mc_delete(from);
        } else {
            mc_logf("MODS: content: replacing corrupt cached file %.16s", sha);
            mc_delete(dest);
            if (!(ok = mc_move(from, dest)) && mc_blob_verified(dest, sha, size)) {
                mc_delete(from);
                ok = 1;
            }
        }
    } else if (ok && !(ok = mc_move(from, dest)) && mc_blob_verified(dest, sha, size)) {
        /* another fetch stored the same file meanwhile (units share files; four fetch at once) */
        mc_delete(from);
        ok = 1;
    }
    if (ok && (w = sh_mb_wpath(dest)) != NULL) {
        SetFileAttributesW(w, FILE_ATTRIBUTE_READONLY);
        sh_mb_note_verified(w, size, sha);
        free(w);
    }
    free(dir);
    free(dest);
    return ok;
}

static int mc_put_blob_verify(const char *from, const char *sha, unsigned long long size)
{
    char have[SH_MB_HASH_HEX + 1];
    unsigned long long got = 0;
    if (!from || !mc_hex64(sha)) return 0;
    if (!sh_mb_sha256_file(from, &got, have) || strcmp(have, sha) || got != size) {
        mc_logf("MODS: content: a downloaded file was not the bytes its SHA-256 names (%.16s); it was discarded", sha);
        mc_delete(from);
        return 0;
    }
    return 1;
}

int sh_cache_put_blob(const char *from, const char *sha, unsigned long long size)
{
    int ok;
    if (!mc_put_blob_verify(from, sha, size)) return 0;
    AcquireSRWLockShared(&g_disk);
    ok = mc_put_blob_locked(from, sha, size);
    ReleaseSRWLockShared(&g_disk);
    return ok;
}

/* Verify in-memory `bytes` against (`sha`, `size`) once and write directly into files\<aa>\<sha>, avoiding a temp file
 * flush + disk re-read + second SHA-256 pass during archive extraction. Returns 1 stored, 0 bad hash/size, -1 disk error. */
static int mc_put_blob_bytes(const char *sha, unsigned long long size, const void *bytes, size_t len)
{
    char have[SH_MB_HASH_HEX + 1], *dir, *dest;
    wchar_t *w;
    int ok;
    if (!mc_hex64(sha) || (unsigned long long)len != size) {
        mc_logf("MODS: content: a downloaded file had size %zu (expected %llu for %.16s); it was discarded",
                len, size, sha ? sha : "?");
        return 0;
    }
    sh_mb_sha256_hex(bytes, len, have);
    if (strcmp(have, sha)) {
        mc_logf("MODS: content: a downloaded file was not the bytes its SHA-256 names (%.16s); it was discarded", sha);
        return 0;
    }
    AcquireSRWLockShared(&g_disk);
    dir = mc_path("files\\%.2s", sha);
    dest = dir ? sh_textf("%s\\%s", dir, sha) : NULL;
    ok = dest && mc_mkdirs(dir);
    if (ok && mc_exists(dest, NULL)) {
        unsigned long long got = 0;
        if (!mc_exists(dest, &got) || got != size || !mc_blob_verified(dest, sha, size)) {
            mc_logf("MODS: content: replacing corrupt cached file %.16s", sha);
            mc_delete(dest);
            ok = mc_write_fast(dest, bytes, len) || mc_blob_verified(dest, sha, size);
        }
    } else if (ok) {
        ok = mc_write_fast(dest, bytes, len) || mc_blob_verified(dest, sha, size);
    }
    if (ok && (w = sh_mb_wpath(dest)) != NULL) { SetFileAttributesW(w, FILE_ATTRIBUTE_READONLY); free(w); }
    ReleaseSRWLockShared(&g_disk);
    free(dest);
    free(dir);
    return ok ? 1 : -1;
}

int sh_cache_import_blob(const char *sha, const void *bytes, size_t len, int *damaged)
{
    char have[SH_MB_HASH_HEX + 1], *dir, *dest;
    wchar_t *w;
    int ok;
    *damaged = 0;
    if (!mc_hex64(sha)) return 0;
    sh_mb_sha256_hex(bytes, len, have);
    if (strcmp(have, sha)) { *damaged = 1; return 0; }
    AcquireSRWLockShared(&g_disk);
    dir = mc_path("files\\%.2s", sha);
    dest = dir ? sh_textf("%s\\%s", dir, sha) : NULL;
    ok = dest && mc_mkdirs(dir);
    if (ok && mc_exists(dest, NULL)) {
        if (!mc_blob_verified(dest, sha, (unsigned long long)len)) {
            mc_logf("MODS: content: replacing corrupt cached file %.16s on import", sha);
            mc_delete(dest);
            ok = mc_write(dest, bytes, len) || mc_blob_verified(dest, sha, (unsigned long long)len);
        }
    } else if (ok) {
        ok = mc_write(dest, bytes, len) || mc_blob_verified(dest, sha, (unsigned long long)len);
    }
    if (ok && (w = sh_mb_wpath(dest)) != NULL) { SetFileAttributesW(w, FILE_ATTRIBUTE_READONLY); free(w); }
    ReleaseSRWLockShared(&g_disk);
    free(dest);
    free(dir);
    return ok;
}

int sh_cache_put_manifest(const char *hash, const void *bytes, size_t len)
{
    char have[SH_MB_HASH_HEX + 1], *dir, *path;
    int ok;
    if (!mc_hex64(hash) || !bytes || !len) return 0;
    sh_mb_sha256_hex(bytes, len, have);
    if (strcmp(have, hash)) return 0;
    AcquireSRWLockShared(&g_disk);
    dir = mc_path("units");
    path = mc_path("units\\%s.json", hash);
    ok = dir && path && mc_mkdirs(dir) && (mc_exists(path, NULL) || mc_write_fast(path, bytes, len));
    ReleaseSRWLockShared(&g_disk);
    free(dir);
    free(path);
    return ok;
}

int sh_cache_manifest_exists(const char *hash)
{
    char *path = mc_hex64(hash) ? mc_path("units\\%s.json", hash) : NULL;
    int here = path && mc_exists(path, NULL);
    free(path);
    return here;
}

char *sh_cache_manifest(const char *hash, size_t *len)
{
    char *path = mc_hex64(hash) ? mc_path("units\\%s.json", hash) : NULL, have[SH_MB_HASH_HEX + 1];
    unsigned char *bytes = path ? sh_mb_read_file(path, 1u << 30, len) : NULL;
    free(path);
    if (!bytes) return NULL;
    sh_mb_sha256_hex(bytes, *len, have);
    if (strcmp(have, hash)) { free(bytes); return NULL; }   /* damaged: treated as absent */
    return (char *)bytes;
}

typedef struct mc_local {
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size;
    char *path;
    unsigned long long checked_size;   /* the size and write time the file had when its SHA-256 was last checked */
    FILETIME checked_time;
    int workshop;                      /* immutable Workshop files can be hard-linked back into the cache */
    int checked;                       /* 1 the bytes were the recorded SHA-256 then, -1 they were not */
} mc_local;
static mc_local *g_local;
static size_t g_nlocal;
static int g_local_ready;
static FILETIME g_local_built_at;   /* when the list was read from the folders (system time) */

static int mc_local_cmp(const void *a, const void *b) { return strcmp(((const mc_local *)a)->sha, ((const mc_local *)b)->sha); }

void sh_cache_set_local(sh_cache_local_fn fn, void *context)
{
    AcquireSRWLockExclusive(&g_lock);
    g_local_fn = fn;
    g_local_ctx = context;
    ReleaseSRWLockExclusive(&g_lock);
}

static void mc_local_clear_locked(void)
{
    size_t i;
    for (i = 0; i < g_nlocal; i++) free(g_local[i].path);
    free(g_local);
    g_local = NULL;
    g_nlocal = 0;
    g_local_ready = 0;
}

void sh_cache_local_changed(void)
{
    AcquireSRWLockExclusive(&g_lock);
    mc_local_clear_locked();
    ReleaseSRWLockExclusive(&g_lock);
}

/* 1 when `folder` carries a mod descriptor (mod.json or package.json), matching ms_find_mods. */
static int mc_has_descriptor(const char *folder)
{
    char *mj = sh_textf("%s\\mod.json", folder);
    int has = mj && mc_exists(mj, NULL);
    free(mj);
    if (has) return 1;
    mj = sh_textf("%s\\package.json", folder);
    has = mj && mc_exists(mj, NULL);
    free(mj);
    return has;
}

/* Recursively discover mod folders under `dir` (matching ms_find_mods: stop at folders with mod.json/package.json,
 * skip dot folders, reparse points, and top-level maps\). */
static void mc_walk_mods(const char *dir, int at_root, int depth,
                         int (*visit)(const char *folder, void *ctx), void *ctx)
{
    char *pattern = dir ? sh_textf("%s\\*", dir) : NULL;
    wchar_t *wp = pattern ? sh_mb_wpath(pattern) : NULL;
    WIN32_FIND_DATAW fd;
    HANDLE h = wp ? FindFirstFileW(wp, &fd) : INVALID_HANDLE_VALUE;
    int stop = 0;
    while (h != INVALID_HANDLE_VALUE && !stop) {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            fd.cFileName[0] != L'.' && !(at_root && !_wcsicmp(fd.cFileName, L"maps"))) {
            char *leaf = sh_mb_utf8(fd.cFileName);
            char *folder = leaf ? sh_textf("%s\\%s", dir, leaf) : NULL;
            if (folder) {
                if (mc_has_descriptor(folder)) stop = visit(folder, ctx);
                else if (depth < 16) mc_walk_mods(folder, 0, depth + 1, visit, ctx);
            }
            free(folder);
            free(leaf);
        }
        if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
    }
    if (h != INVALID_HANDLE_VALUE) FindClose(h);
    free(wp);
    free(pattern);
}

typedef struct mc_local_build_ctx { size_t cap; int workshop; } mc_local_build_ctx;

static int mc_local_build_visit(const char *folder, void *context)
{
    mc_local_build_ctx *ctx = (mc_local_build_ctx *)context;
    sh_mb_bundle b;
    memset(&b, 0, sizeof b);
    if (sh_mb_load_folder(folder, &b) && b.validated) {
        size_t i;
        sh_mb_load_file_times(&b, folder);
        for (i = 0; i < b.file_count; i++) {
            const sh_mb_file *f = &b.files[i];
            if (f->stock || f->absent || !f->path || !mc_hex64(f->blob)) continue;
            if (g_nlocal == ctx->cap) {
                size_t next = ctx->cap ? ctx->cap * 2 : 1024;
                mc_local *grown = (mc_local *)realloc(g_local, next * sizeof *grown);
                if (!grown) break;
                g_local = grown;
                ctx->cap = next;
            }
            memset(&g_local[g_nlocal], 0, sizeof g_local[g_nlocal]);
            strcpy_s(g_local[g_nlocal].sha, sizeof g_local[g_nlocal].sha, f->blob);
            g_local[g_nlocal].workshop = ctx->workshop;
            g_local[g_nlocal].size = f->size;
            g_local[g_nlocal].path = sh_mb_payload_path(folder, f->path);
            mc_slashes(g_local[g_nlocal].path);
            unsigned long long stamp = 0;
            if (sh_mb_cache_time(&b, i, &g_local[g_nlocal].checked_size, &stamp) && stamp) {
                g_local[g_nlocal].checked_time.dwLowDateTime = (DWORD)stamp;
                g_local[g_nlocal].checked_time.dwHighDateTime = (DWORD)(stamp >> 32);
                g_local[g_nlocal].checked = 1;
            }
            if (g_local[g_nlocal].path) g_nlocal++;
        }
    }
    sh_mb_free(&b);
    return 0;
}

/* Derive the profile's user root (parent of cache\ and mods\) from `mods_root` without acquiring g_lock. */
static char *mc_user_root_from_mods(const char *mods_root)
{
    char *cache = mods_root ? sh_mod_cache_dir(mods_root) : NULL;
    char *cut;
    if (!cache) return NULL;
    if ((cut = strrchr(cache, '\\')) != NULL) {
        *cut = 0;
        return cache;
    }
    free(cache);
    return NULL;
}

/* Derive the sibling workshop\ directory from `mods_root` without acquiring g_lock (matches sh_ws_root). */
static char *mc_workshop_dir_from_mods(const char *mods_root)
{
    char *user = mc_user_root_from_mods(mods_root);
    char *ws = user ? sh_textf("%s\\workshop", user) : NULL;
    free(user);
    return ws;
}

/* The sweep and local lookup share one interpretation of the subscription record.
 * Only an active folder can serve a file. The sweep also protects downloads waiting
 * for a safe point, without ever publishing those folders to local lookup. */
typedef int (*mc_subscription_fn)(const char *id, const char *folder, const char *active, const mpj *sub, void *ctx);
static int mc_subscriptions(const char *mods_root, mc_subscription_fn visit, void *ctx)
{
    char *ws = mc_workshop_dir_from_mods(mods_root);
    char *json = NULL;
    int rc;
    if (!ws || !mc_dir_exists(ws)) { free(ws); return 1; }
    rc = sh_mb_record_get(mods_root, "subscriptions", &json);
    if (rc == 1 && json) {
        mpj *doc = mpj_parse(json, strlen(json));
        if (doc && doc->type == MPJ_OBJ) {
            int i;
            for (i = 0; i < doc->n; i++) {
                const char *id = doc->keys[i];
                const mpj *sub = doc->items[i];
                const mpj *st = sub && sub->type == MPJ_OBJ ? mpj_get(sub, "state") : NULL;
                const mpj *act = sub && sub->type == MPJ_OBJ ? mpj_get(sub, "active") : NULL;
                const mpj *unit = act && act->type == MPJ_OBJ ? mpj_get(act, "unit") : NULL;
                const mpj *off = sub ? mpj_get(sub, "turn_off") : NULL;
                char *folder;
                int stop = 0;
                if (!id || !sh_salt_valid(id, strlen(id)) || !st || !mpj_str_is(st, "subscribed") ||
                    (off && mpj_int(off)) || mpj_str_is(mpj_get(sub, "listing"), "removed")) continue;
                folder = sh_textf("%s\\%s", ws, id);
                if (!folder) { rc = -1; break; }
                const char *active = unit && unit->type == MPJ_STR && mc_hex64(unit->text) &&
                                     mc_dir_exists(folder) && mc_has_descriptor(folder) ? unit->text : NULL;
                stop = visit(id, folder, active, sub, ctx);
                free(folder);
                if (stop) break;
            }
        } else rc = -1;
        mpj_free(doc);
        free(json);
    }
    free(ws);
    return rc >= 0;
}

typedef struct mc_folder_visit {
    int (*fn)(const char *folder, void *ctx);
    void *ctx;
} mc_folder_visit;

static int mc_active_folder(const char *id, const char *folder, const char *active, const mpj *sub, void *ctx)
{
    mc_folder_visit *walk = ctx;
    (void)id;
    (void)sub;
    return active && walk->fn(folder, walk->ctx);
}

static void mc_walk_workshop_active(const char *mods_root, int (*visit)(const char *folder, void *ctx), void *ctx)
{
    mc_folder_visit walk = {visit, ctx};
    (void)mc_subscriptions(mods_root, mc_active_folder, &walk);
}

/* Every built mod folder under the mods root (including organizing subfolders; never a dot folder or mods\maps\) plus
 * active Workshop release folders as a read-only local fallback: their carried files, by SHA-256. Lock held exclusively. */
static void mc_local_build_locked(const char *root)
{
    mc_local_build_ctx ctx = { 0 };
    g_local_ready = 1;
    GetSystemTimeAsFileTime(&g_local_built_at);
    if (root) {
        mc_walk_mods(root, 1, 0, mc_local_build_visit, &ctx);
        ctx.workshop = 1;
        mc_walk_workshop_active(root, mc_local_build_visit, &ctx);
    }
    if (g_nlocal) qsort(g_local, g_nlocal, sizeof *g_local, mc_local_cmp);
}

/* A local mod's file serves a unit only with the exact SHA-256 the unit names, checked again whenever its size or
 * write time changed since it was last checked. Lock held exclusively. */
static int mc_local_verified(mc_local *l)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    wchar_t *w = sh_mb_wpath(l->path);
    unsigned long long size;
    char have[SH_MB_HASH_HEX + 1];
    int ok = w && GetFileAttributesExW(w, GetFileExInfoStandard, &a);
    free(w);
    if (!ok) return 0;
    size = ((unsigned long long)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    if (l->checked && size == l->checked_size && !CompareFileTime(&a.ftLastWriteTime, &l->checked_time)) return l->checked > 0;
    l->checked_size = size;
    l->checked_time = a.ftLastWriteTime;
    l->checked = size == l->size && sh_mb_sha256_file(l->path, &size, have) && !strcmp(have, l->sha) ? 1 : -1;
    return l->checked > 0;
}

static int mc_local_stale_visit(const char *folder, void *context)
{
    int *stale = (int *)context;
    char *json = sh_textf("%s\\" SH_MB_BUILD_MANIFEST, folder);
    wchar_t *wj = json ? sh_mb_wpath(json) : NULL;
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (wj && GetFileAttributesExW(wj, GetFileExInfoStandard, &a) &&
        CompareFileTime(&a.ftLastWriteTime, &g_local_built_at) >= 0)
        *stale = 1;
    free(wj);
    free(json);
    return *stale;
}

/* A new build manifest can make more local files available by hash. Lock held exclusively. */
static int mc_local_stale_locked(const char *root)
{
    int stale = 0;
    if (root) {
        mc_walk_mods(root, 1, 0, mc_local_stale_visit, &stale);
        if (!stale) mc_walk_workshop_active(root, mc_local_stale_visit, &stale);
    }
    return stale;
}

/* A file of the list by SHA-256 and size, its bytes checked (malloc'd path), or NULL. Lock held exclusively. */
static char *mc_local_lookup_locked(const char *sha, unsigned long long size, int *workshop)
{
    mc_local key;
    const mc_local *hit;
    size_t idx;
    strcpy_s(key.sha, sizeof key.sha, sha);
    hit = g_nlocal ? (const mc_local *)bsearch(&key, g_local, g_nlocal, sizeof *g_local, mc_local_cmp) : NULL;
    if (!hit) return NULL;
    idx = (size_t)(hit - g_local);
    while (idx > 0 && !strcmp(g_local[idx - 1].sha, sha)) idx--;
    for (; idx < g_nlocal && !strcmp(g_local[idx].sha, sha); idx++) {
        if (g_local[idx].size == size && mc_local_verified(&g_local[idx])) {
            if (workshop) *workshop = g_local[idx].workshop;
            return sh_text(g_local[idx].path);
        }
    }
    return NULL;
}

static char *mc_local_lookup(const char *sha, unsigned long long size, int refresh, int *workshop)
{
    char *out = NULL, *root;
    int ready;
    sh_cache_local_fn fn;
    void *ctx;
    AcquireSRWLockShared(&g_lock);
    fn = g_local_fn;
    ctx = g_local_ctx;
    ReleaseSRWLockShared(&g_lock);
    if (fn) return fn(ctx, sha, size);
    AcquireSRWLockExclusive(&g_lock);
    ready = g_local_ready;
    if (ready) out = mc_local_lookup_locked(sha, size, workshop);
    ReleaseSRWLockExclusive(&g_lock);
    if (ready && (out || !refresh)) return out;

    /* Workshop edits can query the cache while holding the record. Always take it first on the scan path. */
    root = mc_mods_root();
    if (root) sh_mb_record_lock(root);
    AcquireSRWLockExclusive(&g_lock);
    if (!g_local_ready || (refresh && mc_local_stale_locked(root))) {
        mc_local_clear_locked();
        mc_local_build_locked(root);
    }
    out = mc_local_lookup_locked(sha, size, workshop);
    ReleaseSRWLockExclusive(&g_lock);
    if (root) sh_mb_record_unlock();
    free(root);
    return out;
}

static char *mc_local_find(const char *sha, unsigned long long size)
{
    return mc_local_lookup(sha, size, 1, NULL);
}

/* Where a file's bytes are here: a blob of the right size, else a local mod's file (malloc'd), else NULL. */
static char *mc_source_of(const char *sha, unsigned long long size)
{
    char *p = mc_blob_sized_path(sha, size);
    return p ? p : mc_local_find(sha, size);
}

char *sh_cache_file_source(const char *sha, unsigned long long size) { return mc_source_of(sha, size); }

typedef struct mc_file {
    char *path, *source;
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size;
    int cached;
} mc_file;
typedef struct mc_unit {
    char hash[SH_MB_HASH_HEX + 1];
    char *bytes; size_t len;          /* the manifest, when here */
    mc_file *files; size_t nfiles;
    char *root, *kind;
    int format;
    int author_content;
    int state;                        /* 1 present, 0 files missing, -1 no manifest, -2 unknown format */
    int cause;                        /* SH_CACHE_ABSENT_* when not present */
    size_t nmissing;
    unsigned long long bytes_total, bytes_missing;
} mc_unit;

static void mc_unit_free(mc_unit *u)
{
    size_t i;
    if (!u) return;
    for (i = 0; i < u->nfiles; i++) { free(u->files[i].path); free(u->files[i].source); }
    free(u->files);
    free(u->bytes);
    free(u->root);
    free(u->kind);
    memset(u, 0, sizeof *u);
}

/* Parse a manifest's files and root; 0 when it is not a unit manifest. */
static int mc_unit_parse(mc_unit *u)
{
    mpj *m = mpj_parse(u->bytes, u->len);
    const mpj *files = m ? mpj_get(m, "files") : NULL, *root = m ? mpj_get(m, "root") : NULL, *fmt = m ? mpj_get(m, "format") : NULL;
    int i, ok = 0;
    if (!m || !files || files->type != MPJ_ARR || !fmt || !mpj_is_num(fmt)) goto done;
    u->format = (int)mpj_int(fmt);
    {
        const mpj *game = mpj_get(m, "game"), *mod = mpj_get(m, "mod");
        u->author_content = files->n || (mod && mod->type == MPJ_OBJ && mod->n);
        for (i = 0; game && game->type == MPJ_ARR && i < game->n; i++) {
            const mpj *at = mpj_get(game->items[i], "at");
            if (at && at->type == MPJ_STR && at->text[0]) u->author_content = 1;
        }
    }
    if (root && root->type == MPJ_OBJ) {
        const mpj *n = mpj_get(root, "name"), *k = mpj_get(root, "kind");
        if (n && n->type == MPJ_STR) u->root = sh_text(n->text);
        if (k && k->type == MPJ_STR) u->kind = sh_text(k->text);
    }
    if (files->n && !(u->files = (mc_file *)calloc((size_t)files->n, sizeof *u->files))) goto done;
    for (i = 0; i < files->n; i++) {
        const mpj *p = mpj_get(files->items[i], "path"), *s = mpj_get(files->items[i], "sha256"), *z = mpj_get(files->items[i], "size");
        if (!p || p->type != MPJ_STR || !s || s->type != MPJ_STR || !mc_hex64(s->text) || !z || !mpj_is_num(z)) goto done;
        u->files[u->nfiles].path = sh_text(p->text);
        strcpy_s(u->files[u->nfiles].sha, sizeof u->files[u->nfiles].sha, s->text);
        u->files[u->nfiles].size = (unsigned long long)mpj_int(z);
        u->bytes_total += u->files[u->nfiles].size;
        u->nfiles++;
    }
    ok = 1;
done:
    mpj_free(m);
    return ok;
}

/* Only cache paths are eligible for corrupt-blob eviction. A local file always belongs to its owner. */
static int mc_file_resolve(mc_file *f)
{
    f->source = mc_blob_sized_path(f->sha, f->size);
    f->cached = f->source != NULL;
    if (!f->cached) f->source = mc_local_find(f->sha, f->size);
    return f->source != NULL;
}

/* The unit's manifest and whether each file is here. */
static void mc_unit_load(mc_unit *u, const char *hash)
{
    size_t i;
    memset(u, 0, sizeof *u);
    strcpy_s(u->hash, sizeof u->hash, hash);
    if (!(u->bytes = sh_cache_manifest(hash, &u->len))) { u->state = -1; return; }
    if (!mc_unit_parse(u)) { u->state = -2; return; }
    if (u->format != SH_UNIT_FORMAT) { u->state = -2; return; }
    u->state = 1;
    for (i = 0; i < u->nfiles; i++) {
        mc_file *f = &u->files[i];
        if (!mc_file_resolve(f)) { u->state = 0; u->nmissing++; u->bytes_missing += f->size; }
    }
}

int sh_cache_unit_state(const char *hash, size_t *missing, unsigned long long *missing_bytes, unsigned long long *bytes)
{
    mc_unit u;
    int state;
    if (!mc_hex64(hash)) return -1;
    mc_unit_load(&u, hash);
    if (missing) *missing = u.nmissing;
    if (missing_bytes) *missing_bytes = u.bytes_missing;
    if (bytes) *bytes = u.bytes_total;
    state = u.state;
    mc_unit_free(&u);
    return state;
}

typedef struct mc_absent { char *object, *mod; int cause; } mc_absent;
/* What the map saved of a placed name: its entity's class and its reference slot counts (a stand-in keeps them). */
typedef struct mc_placed_info { char *cls; int entrefs, varrefs, known; } mc_placed_info;
typedef struct mc_row {
    char chash[SH_CACHE_HASH_HEX + 1];
    char salt[SH_MODMANIFEST_SALT_CAP];
    char *name;
    size_t n;
    char (*units)[SH_CACHE_HASH_HEX + 1];
    char **roots;
    char **placed; size_t nplaced;     /* names the map places under mods/<salt>/ */
    mc_placed_info *pinfo;             /* per placed name, when the map text was read */
    char **placed_modules; size_t nplaced_modules; /* modules the map places under maps/modules/mods/<salt>/ */
    int map_read;                      /* 1 when the map JSON was read during note_rows */
    char *modules;                     /* the row's module records, JSON, or NULL */
    char *labels;                      /* the row's labels: each placed object's name as the author sees it, or NULL */
    mc_absent *absent; size_t nabsent; /* what its last composition stood in for */
    int unavailable;
    char **missing;
    size_t missing_count;
    int broken;                        /* a row of no units: the local folder is here and cannot be used */
    int notice;                        /* the absent objects wait for the notice */
} mc_row;

/* A pinned stock manifest can be reproduced from the player's own archives. All row consumers use the same
 * exact-hash rule before trying a portable archive or the store. A different unit never replaces the pin. */
static void mc_load_row_unit(mc_unit *unit, const mc_row *row, size_t i)
{
    const char *hash = row->units[i];
    sh_unit generated = {0};
    char *why = NULL;
    mc_unit_load(unit, hash);
    if (unit->state != -1 || strcmp(row->salt, SH_MODMANIFEST_STOCK_SALT) || !row->roots || !row->roots[i]) return;
    if (sh_unit_stock_for_pin(row->roots[i], hash, &generated, &why)) {
        if (sh_cache_put_manifest(hash, generated.manifest, generated.manifest_len)) {
            mc_unit_free(unit);
            mc_unit_load(unit, hash);
            mc_logf("MODS: stock: reproduced pinned %s (%s) from installed archives", row->roots[i], hash);
        } else mc_logf("MODS: stock: could not store the reproduced manifest for %s", row->roots[i]);
    } else mc_logf("MODS: stock: could not reproduce pin %s for %s: %s", hash, row->roots[i], why ? why : "unknown");
    sh_unit_free(&generated);
    free(why);
}

static mc_row *g_rows;
static size_t g_nrows;

static void mc_row_clear(mc_row *r)
{
    size_t i;
    free(r->name);
    if (r->roots) for (i = 0; i < r->n; i++) free(r->roots[i]);
    free(r->roots);
    free(r->units);
    for (i = 0; i < r->nplaced; i++) {
        free(r->placed[i]);
        if (r->pinfo) free(r->pinfo[i].cls);
    }
    free(r->placed);
    free(r->pinfo);
    sh_modmanifest_names_free(r->placed_modules, r->nplaced_modules);
    sh_modmanifest_names_free(r->missing, r->missing_count);
    free(r->modules);
    free(r->labels);
    for (i = 0; i < r->nabsent; i++) { free(r->absent[i].object); free(r->absent[i].mod); }
    free(r->absent);
    memset(r, 0, sizeof *r);
}

static mc_row *mc_row_find_locked(const char *chash)
{
    size_t i;
    for (i = 0; i < g_nrows; i++) if (!strcmp(g_rows[i].chash, chash)) return &g_rows[i];
    return NULL;
}

/* The map's entities under mods/: each one's inherit, class and reference slot counts (entityEntRefs and
 * entityVarRefs rows keyed by uniqueId, the counts the map validator compares with the entity's palette row). */
typedef struct mc_map_ent { const char *inherit, *cls; int entrefs, varrefs; } mc_map_ent;
typedef struct mc_map_ents { mpj *doc; mc_map_ent *v; size_t n; } mc_map_ents;

static int mc_csr_count(const mpj *mm, long long uid)
{
    const mpj *kv = mm ? mpj_get(mm, "keyValues") : NULL;
    long long b, e;
    if (!kv || kv->type != MPJ_ARR || uid < 0 || uid + 1 >= kv->n) return 0;
    b = mpj_int(kv->items[uid]);
    e = mpj_int(kv->items[uid + 1]);
    return e > b ? (int)(e - b) : 0;
}

static void mc_map_ents_read(mc_map_ents *out, const char *json, size_t len)
{
    const mpj *ents, *refs, *er, *vr;
    int i;
    memset(out, 0, sizeof *out);
    if (!json || !len || !(out->doc = mpj_parse(json, len))) return;
    ents = mpj_get(out->doc, "entities");
    refs = mpj_get(out->doc, "references");
    er = refs ? mpj_get(refs, "entityEntRefs") : NULL;
    vr = refs ? mpj_get(refs, "entityVarRefs") : NULL;
    if (!ents || ents->type != MPJ_ARR || !ents->n) return;
    if (!(out->v = (mc_map_ent *)calloc((size_t)ents->n, sizeof *out->v))) return;
    for (i = 0; i < ents->n; i++) {
        const mpj *def = mpj_get(ents->items[i], "entityDef"), *inh = def ? mpj_get(def, "inherit") : NULL,
                  *cls = def ? mpj_get(def, "className") : NULL, *uid = mpj_get(ents->items[i], "uniqueId");
        if (!inh || inh->type != MPJ_STR || _strnicmp(inh->text, "mods/", 5)) continue;
        out->v[out->n].inherit = inh->text;
        out->v[out->n].cls = cls && cls->type == MPJ_STR ? cls->text : "";
        if (uid && mpj_is_num(uid)) {
            out->v[out->n].entrefs = mc_csr_count(er, mpj_int(uid));
            out->v[out->n].varrefs = mc_csr_count(vr, mpj_int(uid));
        }
        out->n++;
    }
}

static void mc_map_ents_free(mc_map_ents *m)
{
    free(m->v);
    mpj_free(m->doc);
    memset(m, 0, sizeof *m);
}

void sh_cache_note_rows(const sh_modmanifest_list *rows, char *const *placed, size_t placed_count)
{
    size_t i, k;
    mc_map_ents ents;
    size_t text_len = 0;
    const char *text = sh_modmanifest_content_text(&text_len);
    int preserve = !placed && !placed_count && !text;
    if (!rows) return;
    /* Read once, outside the lock: what the map saved of its mod objects, for their stand-ins. */
    mc_map_ents_read(&ents, text, text_len);
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < rows->count; i++) {
        const sh_modmanifest_row *row = &rows->rows[i];
        mc_row *r;
        char prefix[SH_MODMANIFEST_SALT_CAP + 8], mprefix[SH_MODMANIFEST_SALT_CAP + 32];
        size_t pl, mpl;
        int is_new = 0;
        if (!row->pinned) continue;
        r = mc_row_find_locked(row->build);
        if (!r) {
            mc_row *grown = (mc_row *)realloc(g_rows, (g_nrows + 1) * sizeof *grown);
            if (!grown) break;
            g_rows = grown;
            r = &g_rows[g_nrows++];
            memset(r, 0, sizeof *r);
            is_new = 1;
        } else {
            mc_absent *keep = r->absent;
            size_t nkeep = r->nabsent;
            int notice = r->notice;
            char **keep_placed = preserve ? r->placed : NULL;
            size_t keep_nplaced = preserve ? r->nplaced : 0;
            mc_placed_info *keep_pinfo = preserve ? r->pinfo : NULL;
            char **keep_pmods = preserve ? r->placed_modules : NULL;
            size_t keep_npmods = preserve ? r->nplaced_modules : 0;
            int keep_map_read = preserve ? r->map_read : 0;
            r->absent = NULL;
            r->nabsent = 0;
            if (preserve) {
                r->placed = NULL;
                r->nplaced = 0;
                r->pinfo = NULL;
                r->placed_modules = NULL;
                r->nplaced_modules = 0;
            }
            mc_row_clear(r);
            r->absent = keep;
            r->nabsent = nkeep;
            r->notice = notice;
            if (preserve) {
                r->placed = keep_placed;
                r->nplaced = keep_nplaced;
                r->pinfo = keep_pinfo;
                r->placed_modules = keep_pmods;
                r->nplaced_modules = keep_npmods;
                r->map_read = keep_map_read;
            }
        }
        strcpy_s(r->chash, sizeof r->chash, row->build);
        strcpy_s(r->salt, sizeof r->salt, row->salt);
        r->name = sh_text(sh_modmanifest_row_name(row)[0] ? row->name : row->salt);
        r->modules = row->modules ? sh_text(row->modules) : NULL;
        r->labels = row->labels ? sh_text(row->labels) : NULL;
        r->broken = row->local_broken;
        r->unavailable = row->unavailable;
        if (row->missing_count) r->missing = calloc(row->missing_count, sizeof *r->missing);
        for (k = 0; r->missing && k < row->missing_count; k++) {
            if (!(r->missing[k] = sh_text(row->missing[k]))) break;
            r->missing_count++;
        }
        r->n = row->unit_count;
        r->units = row->unit_count ? calloc(row->unit_count, sizeof *r->units) : NULL;
        r->roots = row->unit_count ? (char **)calloc(row->unit_count, sizeof *r->roots) : NULL;
        for (k = 0; r->units && r->roots && k < row->unit_count; k++) {
            strcpy_s(r->units[k], sizeof r->units[k], row->units[k]);
            r->roots[k] = sh_text(row->roots[k]);
        }
        if (preserve) {
            /* When re-applying without map JSON (e.g. Workshop Keep or map-rule toggle), a new composition hash for
             * the same salt inherits the placed entities/shapes from the prior row of that salt. */
            if (is_new && g_nrows >= 2) {
                size_t j;
                for (j = g_nrows - 1; j-- > 0;) {
                    const mc_row *src = &g_rows[j];
                    if (strcmp(src->salt, row->salt) || (!src->nplaced && !src->nplaced_modules)) continue;
                    r->map_read = src->map_read;
                    if (src->nplaced) {
                        r->placed = (char **)calloc(src->nplaced, sizeof *r->placed);
                        for (k = 0; r->placed && k < src->nplaced; k++) r->placed[k] = sh_text(src->placed[k]);
                        r->nplaced = r->placed ? src->nplaced : 0;
                        if (r->nplaced && src->pinfo &&
                            (r->pinfo = (mc_placed_info *)calloc(r->nplaced, sizeof *r->pinfo)) != NULL) {
                            for (k = 0; k < r->nplaced; k++) {
                                r->pinfo[k] = src->pinfo[k];
                                r->pinfo[k].cls = src->pinfo[k].cls ? sh_text(src->pinfo[k].cls) : NULL;
                            }
                        }
                    }
                    if (src->nplaced_modules) {
                        r->placed_modules = (char **)calloc(src->nplaced_modules, sizeof *r->placed_modules);
                        for (k = 0; r->placed_modules && k < src->nplaced_modules; k++)
                            r->placed_modules[k] = sh_text(src->placed_modules[k]);
                        r->nplaced_modules = r->placed_modules ? src->nplaced_modules : 0;
                    }
                    break;
                }
            }
            continue;
        }
        r->map_read = ents.doc != NULL;
        _snprintf_s(prefix, sizeof prefix, _TRUNCATE, "mods/%s/", row->salt);
        pl = strlen(prefix);
        _snprintf_s(mprefix, sizeof mprefix, _TRUNCATE, "maps/modules/mods/%s/", row->salt);
        mpl = strlen(mprefix);
        for (k = 0; placed && k < placed_count; k++) {
            if (!placed[k]) continue;
            if (!_strnicmp(placed[k], prefix, pl)) {
                char **grown = (char **)realloc(r->placed, (r->nplaced + 1) * sizeof *grown);
                if (!grown) break;
                r->placed = grown;
                r->placed[r->nplaced] = sh_text(placed[k]);
                if (r->placed[r->nplaced]) r->nplaced++;
            } else if (!_strnicmp(placed[k], mprefix, mpl)) {
                char **grown = (char **)realloc(r->placed_modules, (r->nplaced_modules + 1) * sizeof *grown);
                if (!grown) break;
                r->placed_modules = grown;
                r->placed_modules[r->nplaced_modules] = sh_text(placed[k]);
                if (r->placed_modules[r->nplaced_modules]) r->nplaced_modules++;
            }
        }
        if (r->nplaced && ents.n && (r->pinfo = (mc_placed_info *)calloc(r->nplaced, sizeof *r->pinfo)) != NULL) {
            size_t p, e;
            for (p = 0; p < r->nplaced; p++)
                for (e = 0; e < ents.n; e++) {
                    if (_stricmp(ents.v[e].inherit, r->placed[p])) continue;
                    r->pinfo[p].cls = sh_text(ents.v[e].cls);
                    r->pinfo[p].entrefs = ents.v[e].entrefs;
                    r->pinfo[p].varrefs = ents.v[e].varrefs;
                    r->pinfo[p].known = 1;
                    break;
                }
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    mc_map_ents_free(&ents);
}

int sh_cache_row_known(const char *chash)
{
    int known;
    if (!mc_hex64(chash)) return 0;
    AcquireSRWLockShared(&g_lock);
    known = mc_row_find_locked(chash) != NULL;
    ReleaseSRWLockShared(&g_lock);
    return known;
}

static mpj *mc_composition_info(const char *chash)
{
    char *base = mc_hex64(chash) ? mc_path("served\\%s", chash) : NULL;
    mpj *side = base ? sh_composition_side(base) : NULL;
    char *view = side ? sh_composition_view_path(base, side) : NULL;   /* composition_path.h */
    const mpj *c = side ? mpj_get(side, "complete") : NULL;
    int here = view && mc_dir_exists(base) && mc_exists(view, NULL);
    /* a view written under other builder rules is not this version's composition: the row is composed again */
    if (!here || !c || c->type != MPJ_BOOL || !sh_composition_current(side)) { mpj_free(side); side = NULL; }
    free(base);
    free(view);
    return side;
}

int sh_cache_absent_causes(const char *chash, unsigned *mask)
{
    mpj *j = mc_composition_info(chash);
    int here = j != NULL;
    if (mask) *mask = 0;
    if (here && mask) {
        const mpj *c = j ? mpj_get(j, "complete") : NULL, *a = j ? mpj_get(j, "absent") : NULL;
        int k;
        if (!(c && c->type == MPJ_BOOL && c->b)) {
            for (k = 0; a && a->type == MPJ_ARR && k < a->n; k++) {
                const mpj *why = mpj_get(a->items[k], "cause");
                long long cause = why && mpj_is_num(why) ? mpj_int(why) : 0;
                *mask |= 1u << (cause > 0 && cause < 32 ? (unsigned)cause : 0u);
            }
            if (mpj_get(j, "unavailable") && mpj_get(j, "unavailable")->b) *mask |= 1u << SH_CACHE_ABSENT_UNPUBLISHED;
            if (!*mask) *mask = 1u;   /* stood in, no cause recorded */
        }
    }
    mpj_free(j);
    return here;
}

/* A view records what was present at composition time. Its inputs can move or change without a new view. */
static int mc_side_available(const mpj *side)
{
    const mpj *units = mpj_get(side, "units");
    if (!units || units->type != MPJ_ARR) return 0;
    for (int i = 0; i < units->n; i++) {
        const mpj *u = units->items[i];
        if (u->type != MPJ_STR || sh_cache_unit_state(u->text, NULL, NULL, NULL) != 1) return 0;
    }
    return 1;
}

int sh_cache_composed(const char *chash, int *complete)
{
    mpj *side = mc_composition_info(chash);
    int here = side != NULL;
    if (complete) *complete = here && mpj_get(side, "complete")->b && mc_side_available(side);
    mpj_free(side);
    return here;
}

char *sh_cache_object_name(const char *root)
{
    const char *leaf = root ? strrchr(root, '/') : NULL;
    char *out;
    size_t i;
    int up = 1;
    leaf = leaf ? leaf + 1 : (root ? root : "");
    if (!root || !strcmp(root, SH_UNIT_ROOT_MAP) || !strcmp(root, SH_UNIT_ROOT_SUPPORT)) return sh_text("");   /* the mod's own name stands for its map and support units */
    if (!(out = sh_text(leaf))) return NULL;
    for (i = 0; out[i]; i++) {
        if (out[i] == '_' || out[i] == '-' || out[i] == '.') { out[i] = ' '; up = 1; continue; }
        if (up && out[i] >= 'a' && out[i] <= 'z') out[i] = (char)(out[i] - 'a' + 'A');
        up = 0;
    }
    return out;
}

/* The name a notice gives an object of row `r`: the name the author sees, carried by the row's labels under
 * the name the map places it by (a unit's root is first spelled as the engine names it), else one made from the root
 * or placed name. malloc'd. */
static char *mc_object_label(const mc_row *r, const char *name, int root)
{
    sh_modmanifest_row probe;
    char *engine = NULL, *label;
    if (!name) return sh_text("");
    if (!strcmp(name, SH_UNIT_ROOT_MAP) || !strcmp(name, SH_UNIT_ROOT_SUPPORT)) return sh_text("");   /* the mod's own name stands for its map and support units */
    memset(&probe, 0, sizeof probe);
    probe.labels = r->labels;
    if (root) engine = sh_ma_engine_name(r->salt, name, strlen(name));
    label = sh_modmanifest_row_label(&probe, engine ? engine : name);
    free(engine);
    if (label) return label;
    {
        size_t nl = strlen(name);
        if (nl > 5 && !_stricmp(name + nl - 5, ".decl")) {
            char *trimmed = sh_textn(name, nl - 5);
            char *out = trimmed ? sh_cache_object_name(trimmed) : NULL;
            free(trimmed);
            return out;
        }
    }
    return sh_cache_object_name(name);
}

/* A mod's name in a player sentence: a row with no name is kept under its salt, which is never shown. */
static const char *mc_mod_label(const char *name, const char *salt)
{
    return name && name[0] && (!salt || strcmp(name, salt)) ? name : "a mod";
}

/* The cause order: the most actionable first. */
static int mc_cause_rank(int cause)
{
    switch (cause) {
    case SH_CACHE_ABSENT_OFFLINE: return 0;
    case SH_CACHE_ABSENT_UNREACHABLE: return 1;
    case SH_CACHE_ABSENT_DISK: return 2;
    case SH_CACHE_ABSENT_NEWER: return 3;
    case SH_CACHE_ABSENT_GAME: return 4;
    case SH_CACHE_ABSENT_NOT_IN_STORE: return 5;
    case SH_CACHE_ABSENT_REMOVED: return 6;
    case SH_CACHE_ABSENT_BROKEN: return 7;
    case SH_CACHE_ABSENT_STALE: return 7;
    case SH_CACHE_ABSENT_DISABLED: return 8;
    case SH_CACHE_ABSENT_LOCAL: return 8;
    case SH_CACHE_ABSENT_LACKED: return 9;
    case SH_CACHE_ABSENT_REFUSED: return 10;
    case SH_CACHE_ABSENT_UNPUBLISHED: return 11;
    default: return 10;
    }
}

/* How many bytes the game's dialog holds of a notice, with the end (modpublished.c). */
#define MC_NOTICE_MAX 250

/* The subject of an absence sentence. fit 0: every object named; 1: counted, the mods named; 2: counted alone. The
 * map root's object is empty: the mod's own name stands for its map unit. */
static char *mc_subject(const sh_cache_absent *a, size_t n, int fit)
{
    char *subject = NULL;
    size_t i, k, mods = 0;
    const char *mod0 = NULL;
    int plural = n > 1;
    if (!a || !n) return NULL;
    for (i = 0; i < n; i++) {
        int seen = 0;
        for (k = 0; k < i && !seen; k++) seen = !strcmp(a[k].mod ? a[k].mod : "", a[i].mod ? a[i].mod : "");
        if (!seen) { mods++; if (!mod0) mod0 = a[i].mod; }
    }
    if (fit == 2) return plural ? sh_textf("%u objects", (unsigned)n) : sh_text("an object");
    if (!plural) {
        const char *mod = a[0].mod && a[0].mod[0] ? a[0].mod : "a mod";
        subject = a[0].object && a[0].object[0] ? sh_textf("the %s from %s", a[0].object, mod) : sh_text(mod);
    } else if (fit == 1) {
        subject = mods > 1 ? sh_textf("%u objects from %u mods", (unsigned)n, (unsigned)mods)
                           : sh_textf("%u objects from %s", (unsigned)n, mod0 && mod0[0] ? mod0 : "a mod");
    } else {
        char *list = NULL;
        size_t shown = n > 3 ? 3 : n;
        for (i = 0; i < shown; i++) {
            const char *sep = !i ? "" : (i + 1 == shown && n <= 3) ? " and " : ", ";
            if (a[i].object && a[i].object[0]) (void)sh_text_set(&list, "%s%sthe %s", list ? list : "", sep, a[i].object);
            else (void)sh_text_set(&list, "%s%s%s", list ? list : "", sep, a[i].mod && a[i].mod[0] ? a[i].mod : "a mod");
        }
        if (n > 3) (void)sh_text_set(&list, "%s and %u more", list ? list : "", (unsigned)(n - 3));
        subject = mods > 1 ? sh_textf("%u objects from %u mods (%s)", (unsigned)n, (unsigned)mods, list ? list : "")
                           : sh_textf("%u objects from %s (%s)", (unsigned)n, mod0 && mod0[0] ? mod0 : "a mod", list ? list : "");
        free(list);
    }
    return subject;
}

char *sh_cache_objects_subject(const sh_cache_absent *a, size_t n)
{
    return mc_subject(a, n, 0);
}

/* One cause's sentence around a subject. */
static char *mc_notice_sentence(const char *subject, int cause, int plural)
{
    char *out = NULL;
    switch (cause) {
    case SH_CACHE_ABSENT_OFFLINE:
        out = sh_textf("This map is playing without %s, which %s not on this computer. Connect to the internet and open the map "
                       "again to get %s.", subject, plural ? "are" : "is", plural ? "them" : "it");
        break;
    case SH_CACHE_ABSENT_UNREACHABLE:
        out = plural ? sh_textf("This map is playing without %s: the mod store could not be reached. Open it again later to get them.", subject)
                     : sh_textf("This map is playing without %s: the mod store could not be reached. Open the map again later to get it.", subject);
        break;
    case SH_CACHE_ABSENT_NEWER:
        out = sh_textf("This map is playing without %s, which need%s a newer Snapmap+; run the Snapmap+ installer to update.", subject,
                       plural ? "" : "s");
        break;
    case SH_CACHE_ABSENT_GAME:
        out = sh_textf("This map is playing without %s, which need%s a different version of DOOM's own files.", subject, plural ? "" : "s");
        break;
    case SH_CACHE_ABSENT_UNPUBLISHED:
        out = sh_textf("This map is playing without %s because the author published the map without that content.", subject);
        break;
    case SH_CACHE_ABSENT_NOT_IN_STORE:
        out = sh_textf("This map is playing without %s, which %s not in the mod store yet.", subject, plural ? "are" : "is");
        break;
    case SH_CACHE_ABSENT_REMOVED:
        out = sh_textf("This map is playing without %s, which %s removed from the mod store.", subject, plural ? "were" : "was");
        break;
    case SH_CACHE_ABSENT_DISK:
        out = sh_textf("This map is playing without %s, because there is not enough free disk space.", subject);
        break;
    case SH_CACHE_ABSENT_DISABLED:
        out = sh_textf("This map uses %s from a disabled mod. Enable it in the Mods tab to restore the content.", subject);
        break;
    case SH_CACHE_ABSENT_LOCAL:
        out = sh_textf("This map is playing without %s, which %s not on this computer.", subject, plural ? "are" : "is");
        break;
    case SH_CACHE_ABSENT_BROKEN:
        out = sh_textf("This map is playing without %s: your folder of it cannot be used. The Mods tab says why.", subject);
        break;
    case SH_CACHE_ABSENT_STALE:
        out = sh_textf("The local mod files for %s have changed. Reopen the map after the mod finishes building. "
                       "You can rebuild it with Refresh in the Mods tab.", subject);
        break;
    case SH_CACHE_ABSENT_LACKED:
        out = sh_textf("This map is playing without %s, which your folder of the mod no longer has.", subject);
        break;
    case SH_CACHE_ABSENT_REFUSED:
        out = sh_textf("This map is playing without %s because the game could not load it. Fix the file in the Mods tab and press Refresh.", subject);
        break;
    default:
        out = sh_textf("This map is playing without %s.", subject);
        break;
    }
    return out;
}

/* The sentence for the objects a map is playing without: never over what the game's dialog holds, so a long list of names gives
 * way to the count, the cause's tail kept. */
char *sh_cache_notice_text(const sh_cache_absent *a, size_t n)
{
    char *out = NULL;
    size_t i, best = 0;
    int fit;
    if (!a || !n) return NULL;
    for (i = 1; i < n; i++) if (mc_cause_rank(a[i].cause) < mc_cause_rank(a[best].cause)) best = i;
    for (fit = 0; fit <= 2; fit++) {
        char *subject = mc_subject(a, n, fit);
        if (!subject) return NULL;
        free(out);
        out = mc_notice_sentence(subject, a[best].cause, n > 1);
        free(subject);
        if (!out || strlen(out) <= MC_NOTICE_MAX) break;
    }
    return out;
}

int sh_cache_notice_pending(void)
{
    size_t i;
    int any = 0;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nrows && !any; i++) any = g_rows[i].notice && g_rows[i].nabsent;
    ReleaseSRWLockShared(&g_lock);
    return any;
}

void sh_cache_notice_drop(void)
{
    size_t i;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < g_nrows; i++) g_rows[i].notice = 0;
    ReleaseSRWLockExclusive(&g_lock);
}

char *sh_cache_take_notice(void)
{
    sh_cache_absent *list = NULL;
    size_t n = 0, i, k;
    char *out = NULL;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < g_nrows; i++) {
        mc_row *r = &g_rows[i];
        if (!r->notice) continue;
        r->notice = 0;
        for (k = 0; k < r->nabsent; k++) {
            sh_cache_absent *grown = (sh_cache_absent *)realloc(list, (n + 1) * sizeof *grown);
            if (!grown) break;
            list = grown;
            list[n].object = r->absent[k].object;
            list[n].mod = r->absent[k].mod;
            list[n].cause = r->absent[k].cause;
            n++;
        }
    }
    if (n) out = sh_cache_notice_text(list, n);
    ReleaseSRWLockExclusive(&g_lock);
    free(list);
    return out;
}

/* The source of a composition's files: O(1) open-addressing path -> blob or local file map (first unit wins). */
typedef struct mc_src_slot {
    const char *path;
    const char *source;
    size_t hash;
} mc_src_slot;

typedef struct mc_src {
    mc_unit *units;
    size_t n;
    mc_src_slot *slots;
    size_t cap;
} mc_src;

static size_t mc_path_hash(const char *s)
{
    size_t h = (size_t)14695981039346656037ull;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * (size_t)1099511628211ull;
    return h ? h : 1;
}

static void mc_src_init(mc_src *s, mc_unit *units, size_t n)
{
    size_t total = 0, cap = 64, mask, u, f;
    memset(s, 0, sizeof *s);
    s->units = units;
    s->n = n;
    for (u = 0; u < n; u++) if (units[u].state == 1) total += units[u].nfiles;
    if (!total) return;
    while (cap < total * 2) cap *= 2;
    s->slots = (mc_src_slot *)calloc(cap, sizeof *s->slots);
    if (!s->slots) return;
    s->cap = cap;
    mask = cap - 1;
    for (u = 0; u < n; u++) {
        if (units[u].state != 1) continue;
        for (f = 0; f < units[u].nfiles; f++) {
            const char *path = units[u].files[f].path;
            size_t h, idx;
            int exists = 0;
            if (!path) continue;
            h = mc_path_hash(path);
            idx = h & mask;
            while (s->slots[idx].path) {
                if (s->slots[idx].hash == h && !strcmp(s->slots[idx].path, path)) { exists = 1; break; }
                idx = (idx + 1) & mask;
            }
            if (!exists) {
                s->slots[idx].path = path;
                s->slots[idx].source = units[u].files[f].source;
                s->slots[idx].hash = h;
            }
        }
    }
}

static void mc_src_free(mc_src *s)
{
    free(s->slots);
    s->slots = NULL;
    s->cap = 0;
}

static const char *mc_src_peek(const mc_src *s, const char *path)
{
    size_t u, f;
    if (!s || !path) return NULL;
    if (s->slots && s->cap) {
        size_t h = mc_path_hash(path), mask = s->cap - 1, idx = h & mask;
        while (s->slots[idx].path) {
            if (s->slots[idx].hash == h && !strcmp(s->slots[idx].path, path)) return s->slots[idx].source;
            idx = (idx + 1) & mask;
        }
        return NULL;
    }
    for (u = 0; u < s->n; u++) {
        if (s->units[u].state != 1) continue;
        for (f = 0; f < s->units[u].nfiles; f++)
            if (!strcmp(s->units[u].files[f].path, path)) return s->units[u].files[f].source;
    }
    return NULL;
}

static char *mc_compose_source(void *context, const char *path)
{
    const char *src = mc_src_peek((const mc_src *)context, path);
    return src ? sh_text(src) : NULL;
}

static const char MC_ENTITY_STANDIN[] =
    "{\n"
    "\tinherit = \"snapmaps/unknown\";\n"
    "}\n";

/* The folder of the stand-in rows: decls/snapeditorentitydef/<this>/<the placed name's path>.decl. The serving index
 * knows its names by it (modserve.h sh_modserve_standin_name): never a unit's miss, never read again once the row's
 * real composition serves. */
#define MC_STANDIN_ROWS SH_MODSERVE_STANDIN_DIR

/* 1 when `cls` reads as a class name (letters, digits, '_'), so it can be written into a decl. */
static int mc_class_name(const char *cls)
{
    const char *c;
    if (!cls || !*cls || strlen(cls) > 128) return 0;
    for (c = cls; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_')) return 0;
    return 1;
}

/* An absent placed object's entityDef: the stock snapmaps/unknown (idEntity, no model, no collision, no AI) with the
 * class the map saved for the entity, so it has that class's defaults. A class other than idEntity derives from it,
 * which is all the entityDef parse asks of an inherit. For an idPlaceableSnapAIEncounter the default encounterToSpawn
 * is NULL, and the engine then logs one level-4 line and never spawns. */
char *sh_cache_standin_def_text(const char *cls)
{
    if (!mc_class_name(cls) || !strcmp(cls, "idEntity")) return sh_text(MC_ENTITY_STANDIN);
    return sh_textf(SH_MODSERVE_STANDIN_CLASS("%s"), cls);
}

/* The stock row a stand-in row inherits for (cls, entrefs, varrefs): exactly that key, else the class's row with
 * no references, else its first; NULL when DOOM has no row of that class. *exact 1 for the exact key. */
static const char *mc_standin_base(const char *cls, int entrefs, int varrefs, int *exact)
{
    size_t i;
    const char *any = NULL, *bare = NULL;
    *exact = 0;
    if (!cls) return NULL;
    for (i = 0; i < SH_STANDIN_ROWS_N; i++) {
        const sh_standin_row_base *b = &SH_STANDIN_ROWS[i];
        if (strcmp(b->cls, cls)) continue;
        if (b->entrefs == entrefs && b->varrefs == varrefs) { *exact = 1; return b->row; }
        if (!any) any = b->row;
        if (!bare && !b->entrefs && !b->varrefs) bare = b->row;
    }
    return bare ? bare : any;
}

char *sh_cache_standin_row_text(const char *def_source, const char *cls, int entrefs, int varrefs)
{
    int exact = 0;
    const char *base = mc_standin_base(mc_class_name(cls) ? cls : NULL, entrefs, varrefs, &exact);
    char *inherit = base ? sh_textf("\tinherit = \"%s\";\n", base) : sh_text(""), *refs = sh_text(""), *out;
    /* Not an exact stock key: the counts the map saved are written over the base's, so the validator's comparison
     * holds; the slots then have the base's paths up to its count and none past it. */
    if (!exact) {
        free(refs);
        refs = sh_textf("\t\tentRefs = {\n\t\t\tnum = %d;\n\t\t}\n\t\tvarRefs = {\n\t\t\tnum = %d;\n\t\t}\n",
                        entrefs < 0 ? 0 : entrefs, varrefs < 0 ? 0 : varrefs);
    }
    out = inherit && refs ? sh_textf("{\n%s"
                                     "\tedit = {\n"
                                     "\t\tentityDef = \"%s\";\n"
                                     "\t\tdisplayNameTag = \"#str_sh_unknown\";\n"
                                     "\t\tdisplayDescriptionTag = \"#str_sh_unknown_desc\";\n"
                                     "\t\tflags = {\n"
                                     "\t\t\tplaceable = false;\n"
                                     "\t\t\teditable = true;\n"
                                     "\t\t\tisMoveable = true;\n"
                                     "\t\t\tisDeletable = true;\n"
                                     "\t\t\tallowsDecals = false;\n"
                                     "\t\t\tisEchoModel = false;\n"
                                     "\t\t\tisPlayer = false;\n"
                                     "\t\t\tisSWFObject = false;\n"
                                     "\t\t\tisPhysicsObject = false;\n"
                                     "\t\t\tisDecal = false;\n"
                                     "\t\t\tisWorldText = false;\n"
                                     "\t\t\tisLaser = false;\n"
                                     "\t\t\tisLight = false;\n"
                                     "\t\t\tisParticle = false;\n"
                                     "\t\t\tisFx = false;\n"
                                     "\t\t\tisLaunchPad = false;\n"
                                     "\t\t\talwaysBillboard = false;\n"
                                     "\t\t}\n"
                                     "\t\trenderInfo = {\n"
                                     "\t\t\talwaysDrawBounds = true;\n"
                                     "\t\t\talwaysDrawLabel = true;\n"
                                     "\t\t\trenderModelName = \"\";\n"
                                     "\t\t\tinteractRenderModel = \"\";\n"
                                     "\t\t\trenderModelAttachments = {\n"
                                     "\t\t\t\tnum = 0;\n"
                                     "\t\t\t}\n"
                                     "\t\t}\n"
                                     "\t\tfxInfo = {\n"
                                     "\t\t\tfxDecl = NULL;\n"
                                     "\t\t}\n"
                                     "\t\tpropertySheets = {\n"
                                     "\t\t\tnum = 0;\n"
                                     "\t\t}\n"
                                     "\t\teventInfo = {\n"
                                     "\t\t\tanimWebDecl = NULL;\n"
                                     "\t\t\tidleEvent = {\n\t\t\t\tanimInfo = {\n\t\t\t\t\tanimHandle = \"\";\n\t\t\t\t}\n\t\t\t}\n"
                                     "\t\t\thoveredEvent = {\n\t\t\t\tanimInfo = {\n\t\t\t\t\tanimHandle = \"\";\n\t\t\t\t}\n\t\t\t}\n"
                                     "\t\t\tselectedEvent = {\n\t\t\t\tanimInfo = {\n\t\t\t\t\tanimHandle = \"\";\n\t\t\t\t}\n\t\t\t}\n"
                                     "\t\t\tplacedEvent = {\n\t\t\t\tanimInfo = {\n\t\t\t\t\tanimHandle = \"\";\n\t\t\t\t}\n\t\t\t}\n"
                                     "\t\t\tinspectedEvent = {\n\t\t\t\tanimInfo = {\n\t\t\t\t\tanimHandle = \"\";\n\t\t\t\t}\n\t\t\t}\n"
                                     "\t\t}\n"
                                     "%s"
                                     "\t}\n"
                                     "}\n", inherit, def_source, refs)
                              : NULL;
    free(inherit);
    free(refs);
    return out;
}

/* A number member of a decl block (0 when absent, as the decl's own default). */
static double mc_dt_num(sh_dt_node *n, const char *key)
{
    sh_dt_node *c = n ? sh_dt_child(n, key) : NULL;
    char buf[64];
    if (!c || !c->val || !c->val_n || c->val_n >= sizeof buf) return 0;
    memcpy(buf, c->val, c->val_n);
    buf[c->val_n] = 0;
    return atof(buf);
}

/* "bounds = { b = { b[0] = {x y z} b[1] = {x y z} } }" as six numbers into the text. */
static void mc_bounds_json(char **t, sh_dt_node *bounds)
{
    sh_dt_node *b = bounds ? sh_dt_child(bounds, "b") : NULL, *lo = b ? sh_dt_child(b, "b[0]") : NULL,
               *hi = b ? sh_dt_child(b, "b[1]") : NULL;
    (void)sh_text_set(t, "%s[%g,%g,%g,%g,%g,%g]", *t ? *t : "", mc_dt_num(lo, "x"), mc_dt_num(lo, "y"), mc_dt_num(lo, "z"),
                      mc_dt_num(hi, "x"), mc_dt_num(hi, "y"), mc_dt_num(hi, "z"));
}

char *sh_cache_module_record(const char *name, const char *decl, size_t len)
{
    char cause[256], *t = NULL;
    sh_dt *tree;
    sh_dt_node *module, *portals;
    int i, first = 1;
    if (!name || !decl || !(tree = sh_dt_parse(decl, len, cause, sizeof cause))) return NULL;
    module = sh_dt_at(sh_dt_root(tree), "edit/module");
    if (!module) { sh_dt_free(tree); return NULL; }
    t = sh_text("{\"name\":\"");
    (void)sh_text_set(&t, "%s%s\",\"bounds\":", t ? t : "", name);
    mc_bounds_json(&t, sh_dt_child(module, "bounds"));
    (void)sh_text_set(&t, "%s,\"portals\":[", t ? t : "");
    portals = sh_dt_child(module, "portals");
    for (i = 0; portals && i < portals->nkids; i++) {
        sh_dt_node *item = portals->kids[i], *dir;
        char d[64];
        if (!item->block || item->key_n < 5 || _strnicmp(item->key, "item[", 5)) continue;
        dir = sh_dt_child(item, "dir");
        d[0] = 0;
        if (dir && dir->val && dir->val_n > 2 && dir->val_n < sizeof d) {
            memcpy(d, dir->val + 1, dir->val_n - 2);   /* the token's quotes off */
            d[dir->val_n - 2] = 0;
        }
        (void)sh_text_set(&t, "%s%s{\"bounds\":", t ? t : "", first ? "" : ",");
        mc_bounds_json(&t, sh_dt_child(item, "bounds"));
        (void)sh_text_set(&t, "%s,\"dir\":\"%s\"}", t ? t : "", d);
        first = 0;
    }
    (void)sh_text_set(&t, "%s]}", t ? t : "");
    sh_dt_free(tree);
    return t;
}

int sh_cache_row_record_modules(sh_modmanifest_row *row, const char *map_json, size_t len, sh_cache_read_fn read,
                                void *context)
{
    mpj *m = map_json && len ? mpj_parse(map_json, len) : NULL;
    const mpj *inst = m ? mpj_get(m, "instances") : NULL;
    char prefix[SH_MODMANIFEST_SALT_CAP + 32], *out = NULL;
    size_t pl;
    int i, k, n = 0;
    if (!row || !read) { mpj_free(m); return -1; }
    if (!inst || inst->type != MPJ_ARR) { mpj_free(m); return 0; }
    _snprintf_s(prefix, sizeof prefix, _TRUNCATE, "maps/modules/mods/%s/", row->salt);
    pl = strlen(prefix);
    for (i = 0; i < inst->n; i++) {
        const mpj *name = mpj_get(inst->items[i], "moduleName");
        size_t dl = 0;
        char *decl, *rec;
        int seen = 0;
        if (!name || name->type != MPJ_STR || _strnicmp(name->text, prefix, pl)) continue;
        for (k = 0; k < i && !seen; k++) {
            const mpj *o = mpj_get(inst->items[k], "moduleName");
            seen = o && o->type == MPJ_STR && !_stricmp(o->text, name->text);
        }
        if (seen || !(decl = read(context, name->text, &dl))) continue;
        rec = sh_cache_module_record(name->text, decl, dl);
        free(decl);
        if (!rec) continue;
        (void)sh_text_set(&out, "%s%s%s", out ? out : "[", n ? "," : "", rec);
        free(rec);
        n++;
    }
    mpj_free(m);
    if (n) {
        (void)sh_text_set(&out, "%s]", out);
        if (!out) return -1;
    }
    free(row->modules);
    row->modules = out;
    return n;
}

/* The six numbers of a record's bounds array. */
static int mc_six(const mpj *a, double v[6])
{
    int i;
    if (!a || a->type != MPJ_ARR || a->n != 6) return 0;
    for (i = 0; i < 6; i++) {
        if (!mpj_is_num(a->items[i])) return 0;
        v[i] = mpj_num(a->items[i]);
    }
    return 1;
}

static void mc_bounds_decl(char **t, const char *indent, const double v[6])
{
    (void)sh_text_set(t, "%s%sbounds = {\n%s\tb = {\n%s\t\tb[0] = {\n%s\t\t\tx = %g;\n%s\t\t\ty = %g;\n%s\t\t\tz = %g;\n"
                      "%s\t\t}\n%s\t\tb[1] = {\n%s\t\t\tx = %g;\n%s\t\t\ty = %g;\n%s\t\t\tz = %g;\n%s\t\t}\n%s\t}\n%s}\n",
                      *t ? *t : "", indent, indent, indent, indent, v[0], indent, v[1], indent, v[2], indent, indent, indent,
                      v[3], indent, v[4], indent, v[5], indent, indent, indent);
}

/* The rebuilt blank room a module of these bounds stands in with: the product's grid room of the bounds' size
 * (modern; clamped to the grid room's limits), "maps/modules/smpgrid/v1/m/<x>_<y>_<z>.decl", and its size. */
static int mc_module_room(const double b[6], char *out, size_t cap, sh_grid_size *size)
{
    float req[3];
    int i;
    for (i = 0; i < 3; i++) req[i] = (float)(b[3 + i] - b[i] > 0 ? b[3 + i] - b[i] : 0);
    if (!sh_grid_clamp(SH_GRID_MODERN, req, size) || !sh_grid_name(size, out, cap)) return 0;
    return strcat_s(out, cap, ".decl") == 0;
}

/* The modules standing in now: a module's logical name ("mods/<salt>/rooms/hall") and the grid room size it
 * stands in as. A composition sets each of its row's module records here when no present unit carries the module, and
 * clears it when one does, so the asset layer answers a stand-in's derived files only while it stands in. */
typedef struct mc_standin_module { char *logical; sh_grid_size size; } mc_standin_module;
static mc_standin_module *g_standin_modules;
static size_t g_nstandin_modules;

static void mc_standin_module_set(const char *logical, const sh_grid_size *size)
{
    size_t i;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < g_nstandin_modules && _stricmp(g_standin_modules[i].logical, logical); i++) {}
    if (i < g_nstandin_modules) {
        if (size) g_standin_modules[i].size = *size;
        else {
            free(g_standin_modules[i].logical);
            g_standin_modules[i] = g_standin_modules[--g_nstandin_modules];
        }
    } else if (size) {
        mc_standin_module *grown = (mc_standin_module *)realloc(g_standin_modules, (g_nstandin_modules + 1) * sizeof *grown);
        char *copy = sh_text(logical);
        if (grown && copy) {
            g_standin_modules = grown;
            g_standin_modules[g_nstandin_modules].logical = copy;
            g_standin_modules[g_nstandin_modules].size = *size;
            g_nstandin_modules++;
        } else {
            if (grown) g_standin_modules = grown;
            free(copy);
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

int sh_cache_module_standin(const char *logical, sh_grid_size *size)
{
    size_t i;
    int found = 0;
    if (!logical) return 0;
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_nstandin_modules && !found; i++)
        if (!_stricmp(g_standin_modules[i].logical, logical)) {
            if (size) *size = g_standin_modules[i].size;
            found = 1;
        }
    ReleaseSRWLockShared(&g_lock);
    return found;
}

void sh_cache_standin_modules_clear(void)
{
    size_t i;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < g_nstandin_modules; i++) free(g_standin_modules[i].logical);
    free(g_standin_modules);
    g_standin_modules = NULL;
    g_nstandin_modules = 0;
    ReleaseSRWLockExclusive(&g_lock);
}

static char *mc_module_standin(const char *record_json, size_t len, char **room, sh_grid_size *size_out)
{
    mpj *r = mpj_parse(record_json, len);
    const mpj *portals = r ? mpj_get(r, "portals") : NULL;
    double b[6];
    char name[160], *t = NULL;
    sh_grid_size size;
    int i, n = 0;
    if (room) *room = NULL;
    if (!r || !mc_six(mpj_get(r, "bounds"), b) || !portals || portals->type != MPJ_ARR || !mc_module_room(b, name, sizeof name, &size)) {
        mpj_free(r);
        return NULL;
    }
    /* The room's own walls, floor and lights; the absent module's bounds and portals, so the map's instance, its
     * door slots (RepairAndMigrate's door pass compares their count with the module's portals) and the entities
     * inside keep their places. */
    t = sh_textf("{\n\tinherit = \"%s\";\n\tedit = {\n\t\tmodule = {\n", name);
    if (size_out) *size_out = size;
    mc_bounds_decl(&t, "\t\t\t", b);
    for (i = 0; i < portals->n; i++) if (mc_six(mpj_get(portals->items[i], "bounds"), b)) n++;
    (void)sh_text_set(&t, "%s\t\t\tportals = {\n\t\t\t\tnum = %d;\n", t ? t : "", n);
    for (i = 0, n = 0; i < portals->n; i++) {
        const mpj *dir = mpj_get(portals->items[i], "dir");
        char head[48];
        if (!mc_six(mpj_get(portals->items[i], "bounds"), b)) continue;
        _snprintf_s(head, sizeof head, _TRUNCATE, "\t\t\t\titem[%d] = {\n", n++);
        (void)sh_text_set(&t, "%s%s", t ? t : "", head);
        mc_bounds_decl(&t, "\t\t\t\t\t", b);
        if (dir && dir->type == MPJ_STR && mc_class_name(dir->text))
            (void)sh_text_set(&t, "%s\t\t\t\t\tdir = \"%s\";\n", t ? t : "", dir->text);
        (void)sh_text_set(&t, "%s\t\t\t\t}\n", t ? t : "");
    }
    (void)sh_text_set(&t, "%s\t\t\t}\n\t\t}\n\t}\n}\n", t ? t : "");
    if (room) *room = sh_text(name);
    mpj_free(r);
    return t;
}

char *sh_cache_module_standin_text(const char *record_json, size_t len, char **room)
{
    return mc_module_standin(record_json, len, room, NULL);
}

/* The stock resolver, with the product's grid rooms as the game's: a module stand-in inherits one, and the product
 * derives it from the installed blank room wherever it is asked for. */
static int mc_stock_or_grid(void *context, const char *request)
{
    const sh_mb_resolver *inner = (const sh_mb_resolver *)context;
    sh_grid_size size;
    if (request && sh_grid_parse_name(request, &size)) return 1;
    return inner && inner->stock ? inner->stock(inner->stock_context, request) : -1;   /* -1: not known, as no reader */
}

/* 1 when a present unit carries `path`. */
static int mc_carried(const mc_unit *units, size_t n, const char *path)
{
    size_t u, f;
    for (u = 0; u < n; u++) {
        if (units[u].state != 1) continue;
        for (f = 0; f < units[u].nfiles; f++) if (!_stricmp(units[u].files[f].path, path)) return 1;
    }
    return 0;
}

/* 1 when a present unit carries any author file for logical relative name `lower` (e.g. effects/<lower>.decl or
 * materials/<lower>.decl), so a non-entity edit ref never gets a bogus entityDef stand-in when its asset is present. */
static int mc_carried_any(const mc_unit *units, size_t n, const char *lower)
{
    size_t u, f, ll = strlen(lower);
    for (u = 0; u < n; u++) {
        if (units[u].state != 1) continue;
        for (f = 0; f < units[u].nfiles; f++) {
            const char *p = units[u].files[f].path;
            const char *slash;
            size_t pl;
            if (!p || !(slash = strchr(p, '/'))) continue;
            slash++;
            pl = strlen(slash);
            if (pl == ll && !_stricmp(slash, lower)) return 1;
            if (pl == ll + 5 && !_strnicmp(slash, lower, ll) && !_stricmp(slash + ll, ".decl")) return 1;
        }
    }
    return 0;
}

typedef struct mc_extras { sh_unit_extra *v; char **paths, **texts; size_t n; } mc_extras;

/* Add the stand-in file `path` with `text` (both taken; the bare entity stand-in when text is NULL). */
static void mc_extra_add_text(mc_extras *e, const mc_unit *units, size_t nunits, char *path, char *text)
{
    size_t i;
    if (!path) { free(text); return; }
    for (i = 0; i < e->n; i++) if (!_stricmp(e->paths[i], path)) { free(path); free(text); return; }
    if (mc_carried(units, nunits, path)) { free(path); free(text); return; }
    if (!text && !(text = sh_text(MC_ENTITY_STANDIN))) { free(path); return; }
    {
        sh_unit_extra *gv = (sh_unit_extra *)realloc(e->v, (e->n + 1) * sizeof *gv);
        char **gp = gv ? (char **)realloc(e->paths, (e->n + 1) * sizeof *gp) : NULL;
        char **gt = gp ? (char **)realloc(e->texts, (e->n + 1) * sizeof *gt) : NULL;
        if (gv) e->v = gv;
        if (gp) e->paths = gp;
        if (!gv || !gp || !gt) { free(path); free(text); return; }
        e->texts = gt;
        e->paths[e->n] = path;
        e->texts[e->n] = text;
        e->v[e->n].path = path;
        e->v[e->n].text = text;
        e->v[e->n].len = strlen(text);
        e->n++;
    }
}

static void mc_extra_add(mc_extras *e, const mc_unit *units, size_t nunits, char *path)
{
    mc_extra_add_text(e, units, nunits, path, NULL);
}

/* Every module record of the row whose module no present unit carries gets the rebuilt blank room of its
 * size with its bounds and portals (sh_cache_module_standin_text) at the module's own file, and a module info at its
 * info's name inheriting the blank room's, so the module palette holds it. Returns the stand-ins added. */
static int mc_module_standins(mc_extras *e, const mc_unit *units, size_t nunits, const char *salt, const char *modules)
{
    mpj *a = modules ? mpj_parse(modules, strlen(modules)) : NULL;
    char prefix[SH_MODMANIFEST_SALT_CAP + 32];
    size_t pl;
    int i, added = 0;
    if (!a || a->type != MPJ_ARR) { mpj_free(a); return 0; }
    _snprintf_s(prefix, sizeof prefix, _TRUNCATE, "maps/modules/mods/%s/", salt);
    pl = strlen(prefix);
    for (i = 0; i < a->n; i++) {
        const mpj *name = mpj_get(a->items[i], "name");
        char *rest, *path, *info, *text, *room = NULL, *body, *c;
        size_t rl;
        if (!name || name->type != MPJ_STR || _strnicmp(name->text, prefix, pl) || !name->text[pl]) continue;
        rest = sh_text(name->text + pl);
        for (c = rest; c && *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
        if (!rest) continue;
        rl = strlen(rest);
        if (rl > 5 && !strcmp(rest + rl - 5, ".decl")) rest[rl - 5] = 0;
        path = sh_textf("map-modules/%s.decl", rest);
        info = sh_textf("decls/snapmoduleinfo/%s.decl", rest);
        body = mpj_dump(a->items[i], NULL);
        text = body ? mc_module_standin(body, strlen(body), &room, NULL) : NULL;
        if (path && text && !mc_carried(units, nunits, path)) {
            char *stock_info = room ? sh_textf("{\n\tinherit = \"%s\";\n}\n", sh_grid_stock_name(SH_GRID_MODERN) + strlen("maps/modules/"))
                                    : NULL;
            mc_extra_add_text(e, units, nunits, path, text);
            text = NULL;
            path = NULL;
            if (info && stock_info) { mc_extra_add_text(e, units, nunits, info, stock_info); info = NULL; stock_info = NULL; }
            free(stock_info);
            added++;
        }
        free(text);
        free(body);
        free(room);
        free(path);
        free(info);
        free(rest);
    }
    mpj_free(a);
    return added;
}

/* Which of the row's recorded modules stand in now (sh_cache_module_standin): each record whose module no present unit
 * carries stands in as the grid room of its size, and one a present unit carries does not. Every composition of the
 * row marks them, a made one or one already on disk. */
static void mc_module_marks(const mc_unit *units, size_t nunits, const char *salt, const char *modules)
{
    mpj *a = modules ? mpj_parse(modules, strlen(modules)) : NULL;
    char prefix[SH_MODMANIFEST_SALT_CAP + 32];
    size_t pl;
    int i;
    if (!a || a->type != MPJ_ARR) { mpj_free(a); return; }
    _snprintf_s(prefix, sizeof prefix, _TRUNCATE, "maps/modules/mods/%s/", salt);
    pl = strlen(prefix);
    for (i = 0; i < a->n; i++) {
        const mpj *name = mpj_get(a->items[i], "name");
        char logical[256], path[256], room[160];
        double b[6];
        sh_grid_size size;
        size_t n;
        if (!name || name->type != MPJ_STR || _strnicmp(name->text, prefix, pl) || !name->text[pl]) continue;
        n = strlen(name->text);
        if (n < 6 || _stricmp(name->text + n - 5, ".decl") || n - 13 - 5 >= sizeof logical) continue;
        memcpy(logical, name->text + 13, n - 13 - 5);
        logical[n - 13 - 5] = 0;
        _strlwr_s(logical, sizeof logical);
        _snprintf_s(path, sizeof path, _TRUNCATE, "map-modules/%s.decl", logical + strlen("mods/") + strlen(salt) + 1);
        if (mc_carried(units, nunits, path)) mc_standin_module_set(logical, NULL);
        else if (mc_six(mpj_get(a->items[i], "bounds"), b) && mc_module_room(b, room, sizeof room, &size))
            mc_standin_module_set(logical, &size);
    }
    mpj_free(a);
}

/* Append a JSON-escaped string (with surrounding quotes) to `t`. */
static void mc_append_json_str(sh_text_buf *t, const char *s)
{
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    char esc[8];
    sh_text_append(t, "\"", 1);
    for (; *p; p++) {
        if (*p == '"') sh_text_append(t, "\\\"", 2);
        else if (*p == '\\') sh_text_append(t, "\\\\", 2);
        else if (*p == '\b') sh_text_append(t, "\\b", 2);
        else if (*p == '\f') sh_text_append(t, "\\f", 2);
        else if (*p == '\n') sh_text_append(t, "\\n", 2);
        else if (*p == '\r') sh_text_append(t, "\\r", 2);
        else if (*p == '\t') sh_text_append(t, "\\t", 2);
        else if (*p < 0x20) { snprintf(esc, sizeof esc, "\\u%04x", (unsigned)*p); sh_text_append_str(t, esc); }
        else sh_text_append(t, (const char *)p, 1);
    }
    sh_text_append(t, "\"", 1);
}

/* 1 when `s` is a safe relative decl path segment (no traversal, drive/separator, or invalid filename chars). */
static int mc_safe_rel_path(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t len = 0;
    if (!s || !s[0] || s[0] == '/') return 0;
    for (; *p; p++, len++) {
        if (len >= 240 || *p < 0x20 || *p == '\\' || *p == ':' || *p == '*' || *p == '?' ||
            *p == '"' || *p == '<' || *p == '>' || *p == '|')
            return 0;
        if (*p == '/' && (p[1] == '/' || p[1] == 0)) return 0;
        if (*p == '.' && (p == (const unsigned char *)s || p[-1] == '/')) {
            if (p[1] == 0 || p[1] == '/') return 0;
            if (p[1] == '.' && (p[2] == 0 || p[2] == '/')) return 0;
        }
    }
    return 1;
}

static int mc_stock_entity(const mc_unit *u, const char *root);

/* The sidecar beside a composition: what it holds. */
static int mc_sidecar(const char *path, const mc_row *r, const mc_unit *units, int complete,
                      const char *generation, const mpj *prior_shapes)
{
    sh_text_buf t = {0};
    char field[200];
    size_t i;
    int first = 1, ok;
    snprintf(field, sizeof field, "{\"complete\":%s,\"rules\":%d,\"salt\":\"%s\"", complete ? "true" : "false",
             SH_MB_RULES, r->salt);
    sh_text_append_str(&t, field);
    if (generation) {
        snprintf(field, sizeof field, ",\"generation\":\"%s\",\"virtual\":true", generation);
        sh_text_append_str(&t, field);
    }
    sh_text_append_str(&t, ",\"units\":[");
    for (i = 0; i < r->n; i++) {
        if (units[i].state != 1) continue;
        snprintf(field, sizeof field, "%s\"%s\"", first ? "" : ",", units[i].hash);
        sh_text_append_str(&t, field);
        first = 0;
    }
    sh_text_append_str(&t, "]");
    if (!strcmp(r->salt, SH_MODMANIFEST_STOCK_SALT)) {
        sh_text_append_str(&t, ",\"stockRoots\":{");
        first = 1;
        for (i = 0; i < r->n; i++) {
            int standin = units[i].state == -3 && units[i].root && !_stricmp(units[i].root, r->roots[i]) &&
                          mc_stock_entity(&units[i], units[i].root);
            if (!units[i].root || (units[i].state != 1 && !standin)) continue;
            if (!first) sh_text_append_str(&t, ",");
            mc_append_json_str(&t, units[i].hash);
            sh_text_append_str(&t, ":{\"name\":");
            mc_append_json_str(&t, units[i].root);
            sh_text_append_str(&t, standin ? ",\"standin\":true}" : "}");
            first = 0;
        }
        sh_text_append_str(&t, "}");
    }
    sh_text_append_str(&t, ",\"absent\":[");
    first = 1;
    for (i = 0; i < r->n; i++) {
        if (units[i].state == 1) continue;
        snprintf(field, sizeof field, "%s{\"unit\":\"%s\",\"cause\":%d}", first ? "" : ",", units[i].hash, units[i].cause);
        sh_text_append_str(&t, field);
        first = 0;
    }
    sh_text_append_str(&t, "]");
    if (!complete) {
        if (r->unavailable) sh_text_append_str(&t, ",\"unavailable\":true");
        if (r->modules && r->modules[0] && strcmp(r->modules, "[]")) {
            char hash[SH_CACHE_HASH_HEX + 1];
            sh_mb_sha256_hex(r->modules, strlen(r->modules), hash);
            snprintf(field, sizeof field, ",\"moduleLayout\":\"%s\"", hash);
            sh_text_append_str(&t, field);
        }
        sh_text_append_str(&t, ",\"placements\":");
        if (prior_shapes) {
            char *shapes = mpj_dump(prior_shapes, NULL);
            if (!shapes) { free(t.p); return 0; }
            sh_text_append_str(&t, shapes);
            free(shapes);
        } else {
            sh_text_append_str(&t, "{");
            for (i = 0; i < r->nplaced; i++) {
                const mc_placed_info *p = r->pinfo ? &r->pinfo[i] : NULL;
                if (i) sh_text_append_str(&t, ",");
                mc_append_json_str(&t, r->placed[i]);
                if (!p || !p->known) { sh_text_append_str(&t, ":null"); continue; }
                sh_text_append_str(&t, ":[");
                mc_append_json_str(&t, p->cls ? p->cls : "");
                snprintf(field, sizeof field, ",%d,%d]", p->entrefs, p->varrefs);
                sh_text_append_str(&t, field);
            }
            sh_text_append_str(&t, "}");
        }
    }
    sh_text_append_str(&t, "}");
    ok = !t.oom && mc_write(path, t.p, t.n);
    free(t.p);
    return ok;
}

/* Incomplete compositions can be reused when their available units and requested stand-in shapes still match. */
static int mc_side_shapes_same(const mpj *j, const mc_row *r)
{
    const mpj *placements = mpj_get(j, "placements");
    const mpj *layout = mpj_get(j, "moduleLayout");
    size_t i;
    if (!placements || placements->type != MPJ_OBJ || (size_t)placements->n != r->nplaced) return 0;
    if (r->modules && r->modules[0] && strcmp(r->modules, "[]")) {
        char hash[SH_CACHE_HASH_HEX + 1];
        sh_mb_sha256_hex(r->modules, strlen(r->modules), hash);
        if (!mpj_str_is(layout, hash)) return 0;
    } else if (layout) return 0;
    for (i = 0; i < r->nplaced; ++i) {
        const mc_placed_info *p = r->pinfo ? &r->pinfo[i] : NULL;
        const mpj *old = mpj_get(placements, r->placed[i]);
        if (!old) return 0;
        if (!p || !p->known) continue;
        if (old->type != MPJ_ARR || old->n != 3 || !mpj_str_is(old->items[0], p->cls ? p->cls : "") ||
            !mpj_is_num(old->items[1]) || mpj_int(old->items[1]) != p->entrefs ||
            !mpj_is_num(old->items[2]) || mpj_int(old->items[2]) != p->varrefs) return 0;
    }
    return 1;
}

static int mc_view_has_bundle(const char *chash, const mpj *side)
{
    char *base = mc_hex64(chash) ? mc_path("served\\%s", chash) : NULL;
    char *vp = base && side ? sh_composition_view_path(base, side) : NULL;
    unsigned long long vsize = 0;
    int has = vp && mc_exists(vp, &vsize) && vsize > sizeof "snapmap-plus view 1\n";
    free(vp);
    free(base);
    return has;
}

static int mc_side_same(const mpj *j, const mc_unit *units, const mc_row *r)
{
    const mpj *u = mpj_get(j, "units");
    size_t i, present = 0;
    if (!u || u->type != MPJ_ARR || !mc_side_shapes_same(j, r)) return 0;
    if ((r->n || r->unavailable) && !mc_view_has_bundle(r->chash, j)) return 0;
    for (i = 0; i < r->n; i++) {
        int k, found = 0;
        if (units[i].state != 1) continue;
        present++;
        for (k = 0; k < u->n && !found; k++) found = mpj_str_is(u->items[k], units[i].hash);
        if (!found) return 0;
    }
    if ((size_t)u->n != present) return 0;
    return 1;
}

/* The absence causes the composition's sidecar recorded, for the absent units whose cause is still 0: what the last
 * attempt to get each one learned (the store's answer at a fetch), which a later load that asks nothing repeats. */
static void mc_side_causes(const char *chash, mc_unit *units, size_t n)
{
    char *side = mc_path("served\\%s.json", chash);
    size_t len = 0, i;
    unsigned char *t = side ? sh_mb_read_file(side, 1u << 24, &len) : NULL;
    mpj *j = t ? mpj_parse((const char *)t, len) : NULL;
    const mpj *a = j ? mpj_get(j, "absent") : NULL;
    int k;
    for (k = 0; a && a->type == MPJ_ARR && k < a->n; k++) {
        const mpj *u = mpj_get(a->items[k], "unit"), *c = mpj_get(a->items[k], "cause");
        for (i = 0; u && c && mpj_is_num(c) && i < n; i++)
            if (units[i].state != 1 && !units[i].cause && mpj_str_is(u, units[i].hash)) units[i].cause = (int)mpj_int(c);
    }
    mpj_free(j);
    free(t);
    free(side);
}

/* Compose row `chash`. The absence cause of unit i when it is not here is causes[i] (a fetch's answer), else the one
 * the composition on disk recorded, else `cause` (SH_CACHE_ABSENT_OFFLINE: nothing asked). A composition that is not
 * made again keeps its sidecar, rewritten only when a fetch brought causes. */
static int mc_product_ok(const mc_unit *u);
enum mc_compose_mode { MC_LOAD, MC_PREFAB, MC_PUBLISHED_PROBE };

/* A new generation's name: 32 hex digits no other composition of this cache has. */
static void mc_generation(char out[33])
{
    static volatile LONG serial;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    snprintf(out, 33, "%08lx%08lx%08lx%08lx", now.dwHighDateTime, now.dwLowDateTime, GetCurrentProcessId(),
             (DWORD)InterlockedIncrement(&serial));
}

/* Single-pass streaming copy + SHA-256 verification (no FlushFileBuffers, no second disk read). */
static int mc_copy_verify_to(const wchar_t *wf, const wchar_t *wt, const char *expect_sha,
                             unsigned long long expect_size, unsigned char *buf, size_t buf_cap)
{
    HANDLE hf, ht;
    sh_sha256 sha;
    char got_sha[SH_MB_HASH_HEX + 1];
    unsigned long long total = 0;
    int ok = 1;
    if (!wf || !wt || !mc_hex64(expect_sha) || !buf || !buf_cap) return 0;
    hf = CreateFileW(wf, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                     FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    ht = CreateFileW(wt, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (ht == INVALID_HANDLE_VALUE) { CloseHandle(hf); return 0; }
    sh_sha256_init(&sha);
    for (;;) {
        DWORD rd = 0, wr = 0;
        if (!ReadFile(hf, buf, (DWORD)buf_cap, &rd, NULL)) { ok = 0; break; }
        if (!rd) break;
        sh_sha256_update(&sha, buf, rd);
        if (!WriteFile(ht, buf, rd, &wr, NULL) || wr != rd) { ok = 0; break; }
        total += rd;
        if (total > expect_size) { ok = 0; break; }
    }
    CloseHandle(ht);
    CloseHandle(hf);
    if (ok) {
        sh_sha256_hex(&sha, got_sha, SH_MB_HASH_HEX);
        ok = total == expect_size && !strcmp(got_sha, expect_sha);
    }
    if (!ok) mc_unlink_w(wt);
    return ok;
}

static int mc_view_write(const char *chash, const char *generation, const char *folder, const sh_mb_bundle *b,
                         const mc_src *src, char **why)
{
    sh_text_buf t = {0};
    char num[64], *path = NULL, *manifest = NULL;
    unsigned char *modjson = NULL, *copy_buf = NULL;
    size_t ml = 0, bl = 0, i;
    int ok = 0;
    sh_text_append_str(&t, "snapmap-plus view 1\n");
    if (folder && b) {
        char *part_dir = NULL;
        int part_ready = 0;
        path = sh_textf("%s\\mod.json", folder);
        modjson = path ? sh_mb_read_file(path, (size_t)1 << 28, &ml) : NULL;
        free(path);
        path = NULL;
        manifest = sh_mb_read_manifest_file(folder, &bl);
        if (!modjson || !manifest) { if (why && !*why) *why = sh_text("the composition's build could not be read"); goto done; }
        snprintf(num, sizeof num, "M %zu\n", ml);
        sh_text_append_str(&t, num);
        sh_text_append(&t, (const char *)modjson, ml);
        snprintf(num, sizeof num, "\nB %zu\n", bl);
        sh_text_append_str(&t, num);
        sh_text_append(&t, manifest, bl);
        sh_text_append_str(&t, "\n");
        for (i = 0; i < b->file_count; i++) {
            const sh_mb_file *f = &b->files[i];
            char *blob;
            const char *source;
            int have;
            if (f->stock || f->absent || !f->path || !mc_hex64(f->blob)) continue;
            source = src ? mc_src_peek(src, f->path) : NULL;
            /* Only a unit can borrow installed bytes. A generated text must survive the staging folder. */
            blob = source ? mc_source_of(f->blob, f->size) : mc_blob_sized_path(f->blob, f->size);
            have = blob != NULL;
            free(blob);
            if (!have) {
                char *from = source ? sh_text(source) : sh_textf("%s\\%s", folder, f->path), *p;
                char *tmp = mc_path("partial\\%s.copy-%lu", f->blob, GetCurrentThreadId());
                wchar_t *wf, *wt;
                int put = 0;
                if (!copy_buf) copy_buf = (unsigned char *)malloc(256u * 1024u);
                if (!part_ready) {
                    part_dir = mc_path("partial");
                    part_ready = part_dir && mc_mkdirs(part_dir);
                }
                for (p = from; p && *p; p++) if (*p == '/') *p = '\\';
                wf = from ? sh_mb_wpath(from) : NULL;
                wt = tmp ? sh_mb_wpath(tmp) : NULL;
                if (wf && wt && part_ready && copy_buf &&
                    mc_copy_verify_to(wf, wt, f->blob, f->size, copy_buf, 256u * 1024u)) {
                    /* mc_view_write already holds g_disk shared; avoid recursive SRWLOCK acquire. */
                    put = mc_put_blob_locked(tmp, f->blob, f->size);
                }
                free(wf);
                free(wt);
                free(from);
                free(tmp);
                if (!put) {
                    free(part_dir);
                    if (why && !*why) *why = sh_textf("%s could not be kept in the content cache", f->path);
                    goto done;
                }
            }
            if (!source) {
                /* no unit carries it: the view keeps its blob */
                sh_text_append_str(&t, "T ");
                sh_text_append_str(&t, f->blob);
                sh_text_append_str(&t, "\n");
            }
        }
        free(part_dir);
    }
    path = mc_path("served\\%s.v-%s", chash, generation);
    ok = !t.oom && path && mc_write(path, t.p, t.n);
    if (!ok && why && !*why) *why = sh_text("the composition's view could not be written");
done:
    free(copy_buf);
    free(path);
    free(modjson);
    free(manifest);
    free(t.p);
    return ok;
}

/* Write a minimal 0-file view <chash>.v-<generation> carrying valid M (mod.json) and B (manifest.json) records so
 * modserve admits (salt, chash) into SH_MODSERVE_CONTENT with 0 files while the sidecar records complete = 0. */
static int mc_view_write_empty(const char *chash, const char *generation, const char *salt, const char *name,
                               char **why)
{
    sh_text_buf canon = {0}, mj = {0}, t = {0};
    const char *label = name && name[0] ? name : salt;
    char bhash[SH_MB_HASH_HEX + 1], *manifest = NULL, *path = NULL, num[64];
    size_t bl = 0;
    int ok = 0;
    if (!salt || !sh_salt_valid(salt, strlen(salt)) || !mc_hex64(chash)) {
        if (why && !*why) *why = sh_text("the composition's view could not be written");
        return 0;
    }
    snprintf(num, sizeof num, "{\"files\":[],\"format\":%d,\"id\":", SH_MB_FORMAT);
    sh_text_append_str(&canon, num);
    mc_append_json_str(&canon, salt);
    sh_text_append_str(&canon, ",\"name\":");
    mc_append_json_str(&canon, label);
    sh_text_append_str(&canon, "}");
    if (canon.oom || !canon.p) { if (why && !*why) *why = sh_text("out of memory"); goto done; }
    sh_mb_sha256_hex(canon.p, canon.n, bhash);

    sh_text_append_str(&mj, "{\"name\":");
    mc_append_json_str(&mj, label);
    snprintf(num, sizeof num, ",\"%s\":{\"format\":%d,\"salt\":", SH_MB_BLOCK_KEY, SH_MB_FORMAT);
    sh_text_append_str(&mj, num);
    mc_append_json_str(&mj, salt);
    sh_text_append_str(&mj, "}}");

    manifest = sh_textf("{\"format\":%d,\"rules\":%d,\"salt\":\"%s\",\"build\":\"%s\","
                        "\"files\":[],\"stock\":[],\"shadows\":[]}",
                        SH_MB_FORMAT, SH_MB_RULES, salt, bhash);
    if (mj.oom || !mj.p || !manifest) { if (why && !*why) *why = sh_text("out of memory"); goto done; }
    bl = strlen(manifest);
    sh_text_append_str(&t, "snapmap-plus view 1\n");
    snprintf(num, sizeof num, "M %zu\n", mj.n);
    sh_text_append_str(&t, num);
    sh_text_append(&t, mj.p, mj.n);
    snprintf(num, sizeof num, "\nB %zu\n", bl);
    sh_text_append_str(&t, num);
    sh_text_append(&t, manifest, bl);
    sh_text_append_str(&t, "\n");
    path = mc_path("served\\%s.v-%s", chash, generation);
    ok = !t.oom && path && mc_write(path, t.p, t.n);
    if (!ok && why && !*why) *why = sh_text("the composition's view could not be written");
done:
    free(path);
    free(manifest);
    free(mj.p);
    free(canon.p);
    free(t.p);
    return ok;
}

static void mc_view_drop(const char *chash, const char *generation)
{
    char *path = mc_path("served\\%s.v-%s", chash, generation);
    if (path) mc_delete(path);
    free(path);
}

static int mc_game_ok(const mc_unit *u);
/* 1 when stock unit `u` (its manifest here) points at DOOM's entityDef `root`: an entity the map places by name. */
static int mc_stock_entity(const mc_unit *u, const char *root)
{
    char *path = sh_textf("\"generated/decls/entitydef/%s.decl\"", root);
    int is = path && u->bytes && strstr(u->bytes, path) != NULL;
    free(path);
    return is;
}

static int mc_compose_once(const char *chash, const int *causes, int cause, char **why, int *built,
                           enum mc_compose_mode mode, int *changed, mc_unit **preloaded_units, size_t preloaded_n)
{
    mc_row snapshot;
    mc_unit *units = NULL;
    mc_extras extras = { 0 };
    const char **manifests = NULL;
    size_t *lens = NULL, nm = 0, i, k;
    char *dest = NULL, *staging = NULL, *side = NULL, *reason = NULL;
    char generation[33];
    mpj *initial = NULL, *current = NULL;
    sh_mb_bundle out;
    sh_mb_resolver resolver, inner;
    int ok = 0, complete = 1, had_complete = 0, here, modules = 0, viewed = 0, stock, pinned_inflight = 0;
    mc_src src;

    if (why) *why = NULL;
    if (built) *built = 0;
    memset(&snapshot, 0, sizeof snapshot);
    memset(&out, 0, sizeof out);
    memset(&src, 0, sizeof src);
    AcquireSRWLockShared(&g_lock);
    {
        const mc_row *r = mc_row_find_locked(chash);
        if (r) {
            strcpy_s(snapshot.chash, sizeof snapshot.chash, r->chash);
            strcpy_s(snapshot.salt, sizeof snapshot.salt, r->salt);
            snapshot.name = sh_text(r->name ? r->name : r->salt);
            snapshot.modules = r->modules ? sh_text(r->modules) : NULL;
            snapshot.labels = r->labels ? sh_text(r->labels) : NULL;
            snapshot.broken = r->broken;
            snapshot.unavailable = r->unavailable;
            snapshot.map_read = r->map_read;
            if (r->missing_count) snapshot.missing = calloc(r->missing_count, sizeof *snapshot.missing);
            for (i = 0; snapshot.missing && i < r->missing_count; i++) {
                if (!(snapshot.missing[i] = sh_text(r->missing[i]))) break;
                snapshot.missing_count++;
            }
            snapshot.n = r->n;
            snapshot.units = r->n ? calloc(r->n, sizeof *snapshot.units) : NULL;
            snapshot.roots = r->n ? (char **)calloc(r->n, sizeof *snapshot.roots) : NULL;
            for (i = 0; snapshot.units && snapshot.roots && i < r->n; i++) {
                strcpy_s(snapshot.units[i], sizeof snapshot.units[i], r->units[i]);
                snapshot.roots[i] = sh_text(r->roots[i]);
            }
            snapshot.placed = r->nplaced ? (char **)calloc(r->nplaced, sizeof *snapshot.placed) : NULL;
            for (i = 0; snapshot.placed && i < r->nplaced; i++) snapshot.placed[i] = sh_text(r->placed[i]);
            snapshot.nplaced = snapshot.placed ? r->nplaced : 0;
            if (snapshot.nplaced && r->pinfo &&
                (snapshot.pinfo = (mc_placed_info *)calloc(snapshot.nplaced, sizeof *snapshot.pinfo)) != NULL) {
                for (i = 0; i < snapshot.nplaced; i++) {
                    snapshot.pinfo[i] = r->pinfo[i];
                    snapshot.pinfo[i].cls = r->pinfo[i].cls ? sh_text(r->pinfo[i].cls) : NULL;
                }
            }
            snapshot.placed_modules = r->nplaced_modules ? (char **)calloc(r->nplaced_modules, sizeof *snapshot.placed_modules) : NULL;
            for (i = 0; snapshot.placed_modules && i < r->nplaced_modules; i++)
                snapshot.placed_modules[i] = sh_text(r->placed_modules[i]);
            snapshot.nplaced_modules = snapshot.placed_modules ? r->nplaced_modules : 0;
        }
    }
    ReleaseSRWLockShared(&g_lock);
    if (!snapshot.chash[0]) { if (why) *why = sh_text("the map's row is not known"); return 0; }
    if (snapshot.n && (!snapshot.units || !snapshot.roots)) { reason = sh_text("out of memory"); goto done; }
    mc_inflight_add(&g_inflight_comps, &g_ninflight_comps, chash);
    for (i = 0; i < snapshot.n; i++) sh_cache_hold_unit(snapshot.units[i]);
    pinned_inflight = 1;

    initial = mc_composition_info(chash);
    here = initial != NULL;
    had_complete = here && mpj_get(initial, "complete")->b;
    int check_modules = snapshot.modules && snapshot.modules[0] && strcmp(snapshot.modules, "[]");
    stock = !strcmp(snapshot.salt, SH_MODMANIFEST_STOCK_SALT);
    if (here && !had_complete && mode == MC_PUBLISHED_PROBE && mc_side_available(initial) &&
        (!(snapshot.n || snapshot.unavailable) || mc_view_has_bundle(chash, initial))) {
        if ((!snapshot.unavailable && !check_modules) || mc_side_shapes_same(initial, &snapshot)) {
            if (check_modules) {
                const mpj *uarr = mpj_get(initial, "units");
                mc_unit *probe_u = snapshot.n ? (mc_unit *)calloc(snapshot.n, sizeof *probe_u) : NULL;
                if (!snapshot.n || probe_u) {
                    for (i = 0; i < snapshot.n; i++) {
                        int m, in_side = 0;
                        for (m = 0; uarr && uarr->type == MPJ_ARR && m < uarr->n && !in_side; m++)
                            in_side = mpj_str_is(uarr->items[m], snapshot.units[i]);
                        if (in_side) mc_unit_load(&probe_u[i], snapshot.units[i]);
                        else { strcpy_s(probe_u[i].hash, sizeof probe_u[i].hash, snapshot.units[i]); probe_u[i].state = -1; }
                    }
                    mc_module_marks(probe_u, snapshot.n, snapshot.salt, snapshot.modules);
                    for (i = 0; probe_u && i < snapshot.n; i++) mc_unit_free(&probe_u[i]);
                    free(probe_u);
                }
            }
            ok = 1;
            goto done;
        }
        mode = MC_LOAD;
    }

    {
        int reuse = preloaded_units && *preloaded_units && preloaded_n == snapshot.n &&
                    !(mode == MC_PUBLISHED_PROBE && !had_complete);
        for (i = 0; reuse && i < snapshot.n; i++)
            if (strcmp((*preloaded_units)[i].hash, snapshot.units[i])) reuse = 0;
        if (reuse) {
            units = *preloaded_units;
            *preloaded_units = NULL;
        } else {
            units = snapshot.n ? (mc_unit *)calloc(snapshot.n, sizeof *units) : NULL;
        }
        manifests = snapshot.n ? (const char **)calloc(snapshot.n, sizeof *manifests) : NULL;
        lens = snapshot.n ? (size_t *)calloc(snapshot.n, sizeof *lens) : NULL;
        if (snapshot.n && (!units || !manifests || !lens)) { reason = sh_text("out of memory"); goto done; }
        for (i = 0; i < snapshot.n; i++) {
            /* The engine first reads published map metadata on its main thread. Its launch worker prepares the full
             * row before Play; this probe only needs the same safe palette used by a player with an empty cache. */
            if (mode == MC_PUBLISHED_PROBE && !had_complete) {
                strcpy_s(units[i].hash, sizeof units[i].hash, snapshot.units[i]);
                units[i].state = -1;
            } else if (!reuse) {
                mc_load_row_unit(&units[i], &snapshot, i);
            }
            if (units[i].state == 1 && !mc_product_ok(&units[i])) units[i].state = -2;
            /* A stock unit is DOOM's own files: one whose files differ on this computer stands in, the others play. */
            if (units[i].state == 1 && stock) {
                if (!units[i].kind || strcmp(units[i].kind, "stock") || !units[i].root || !*units[i].root || units[i].nfiles)
                    units[i].state = -2;
                else if (!mc_game_ok(&units[i])) units[i].state = -3;
            }
            if (units[i].state == 1) { manifests[nm] = units[i].bytes; lens[nm] = units[i].len; nm++; continue; }
            complete = 0;
            units[i].cause = units[i].state == -2 ? SH_CACHE_ABSENT_NEWER : units[i].state == -3 ? SH_CACHE_ABSENT_GAME :
                             (causes && causes[i]) ? causes[i] : 0;
            if (!units[i].root) units[i].root = sh_text(snapshot.roots[i]);
        }
    }
    /* A row of no units (a local row whose folder is not here): every object the map places under its namespace
     * stands in. */
    if (!snapshot.n || snapshot.unavailable) complete = 0;
    if (mode != MC_PREFAB) mc_module_marks(units, snapshot.n, snapshot.salt, snapshot.modules);
    if (had_complete && complete) { ok = 1; goto record; }
    if (mode == MC_PREFAB && !complete) {
        /* A prefab is placed whole or not at all: no stand-ins. The cause is the fetch's (sh_cache_prepare_prefab). */
        for (i = 0; i < snapshot.n; i++) if (units[i].state != 1) {
            const char *mod = mc_mod_label(snapshot.name, snapshot.salt);
            switch (units[i].cause) {
            case SH_CACHE_ABSENT_NEWER:
                reason = sh_textf("%s needs a newer Snapmap+", mod);
                break;
            case SH_CACHE_ABSENT_REMOVED:
                reason = sh_textf("%s was removed from the mod store", mod);
                break;
            case SH_CACHE_ABSENT_DISK:
                reason = sh_textf("there is not enough free disk space for %s", mod);
                break;
            case SH_CACHE_ABSENT_OFFLINE: case SH_CACHE_ABSENT_UNREACHABLE:
                reason = sh_textf("%s is not on this computer and the mod store could not be reached. Connect to the "
                                  "internet, or import the prefab's .zip export", mod);
                break;
            default:
                reason = sh_textf("%s is not on this computer or in the mod store. Import the prefab's .zip export", mod);
                break;
            }
            break;
        }
        if (!reason) reason = sh_textf("%s has content this map cannot use", mc_mod_label(snapshot.name, snapshot.salt));
        goto done;
    }
    if (!complete) {
        if (here) mc_side_causes(chash, units, snapshot.n);
        for (i = 0; i < snapshot.n; i++) if (units[i].state != 1 && !units[i].cause) units[i].cause = cause;
    }
    if (here && !complete && mc_side_same(initial, units, &snapshot)) {
        AcquireSRWLockExclusive(&g_disk);
        current = mc_composition_info(chash);
        const mpj *whole = mpj_get(current, "complete");
        complete = whole && whole->type == MPJ_BOOL && whole->b;
        ok = complete || mc_side_same(current, units, &snapshot);
        if (ok && !complete && causes) {
            char *sp = mc_path("served\\%s.json", chash);
            const mpj *gen = mpj_get(current, "generation");
            if (sp)
                (void)mc_sidecar(sp, &snapshot, units, 0, gen && gen->type == MPJ_STR ? gen->text : NULL,
                                 mpj_get(current, "placements"));
            free(sp);
        }
        ReleaseSRWLockExclusive(&g_disk);
        if (!ok) { *changed = 1; goto done; }
        goto record;
    }

    /* Stand-ins for what is absent: every name the map places under the namespace that no present unit
     * provides (first, so a placed name keeps its class and row), then the absent roots that are entities. */
    if (!complete) {
        int read = snapshot.map_read;
        for (k = 0; !read && snapshot.pinfo && k < snapshot.nplaced; k++) read |= snapshot.pinfo[k].known;
        for (k = 0; k < snapshot.nplaced; k++) {
            const char *rest = snapshot.placed[k] + strlen("mods/") + strlen(snapshot.salt) + 1;
            const mc_placed_info *pi = snapshot.pinfo && snapshot.pinfo[k].known ? &snapshot.pinfo[k] : NULL;
            char *lower, *c, *def_path, *def_source, *row_path;
            if (!mc_safe_rel_path(rest)) continue;
            lower = sh_text(rest);
            for (c = lower; c && *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
            if (!lower) continue;
            if (read && !pi && mc_carried_any(units, snapshot.n, lower)) { free(lower); continue; }
            def_path = sh_textf("entities/%s.decl", lower);
            def_source = sh_textf("entities/%s", lower);
            /* What the map saved of the entity decides both stand-ins: the definition keeps its class, and a palette
             * row names it with the reference slots the map saved, because the map validator (RepairAndMigrate)
             * refuses a placed entity whose name no palette row carries, or whose slot counts differ from its
             * row's. A map text not read: no row. */
            if (mc_carried(units, snapshot.n, def_path)) { free(def_path); def_path = NULL; }
            if (def_path) {
                mc_extra_add_text(&extras, units, snapshot.n, def_path, sh_cache_standin_def_text(pi ? pi->cls : NULL));
                if (pi && def_source) {
                    row_path = sh_textf("decls/snapeditorentitydef/" MC_STANDIN_ROWS "/%s.decl", lower);
                    mc_extra_add_text(&extras, units, snapshot.n, row_path,
                                      sh_cache_standin_row_text(def_source, pi->cls, pi->entrefs, pi->varrefs));
                }
            }
            free(def_source);
            free(lower);
        }
        for (i = 0; i < snapshot.n; i++) {
            if (units[i].state == 1 || !snapshot.roots[i]) continue;
            if (!strncmp(snapshot.roots[i], "entities/", 9)) mc_extra_add(&extras, units, snapshot.n, sh_textf("%s.decl", snapshot.roots[i]));
            /* A stock entity whose DOOM files are not this computer's: a stand-in of its name at DOOM's own path. */
            if (stock && mc_stock_entity(&units[i], snapshot.roots[i]))
                mc_extra_add(&extras, units, snapshot.n,
                             sh_textf(SH_MA_NATIVE "generated/decls/entitydef/%s.decl", snapshot.roots[i]));
        }
        modules = mc_module_standins(&extras, units, snapshot.n, snapshot.salt, snapshot.modules);
    }

    dest = mc_path("served\\%s", chash);
    side = mc_path("served\\%s.json", chash);
    mc_generation(generation);
    /* where the row's files are laid out for its build to be made; it is gone before the composition is published */
    staging = dest ? sh_textf("%s.tmp-%s", dest, generation) : NULL;
    if (!dest || !side || !staging) { reason = sh_text("out of memory"); goto done; }
    {
        char *served = mc_path("served");
        int made = served && mc_mkdirs(served);
        free(served);
        if (!made) { reason = sh_text("the content cache's folder could not be made"); goto done; }
    }
    if (!nm && !extras.n) {
        char none_hash[SH_CACHE_HASH_HEX + 1];
        int local_none = !snapshot.n && !snapshot.unavailable &&
                         sh_modmanifest_composition_hash(snapshot.salt, NULL, 0, none_hash) &&
                         !_stricmp(chash, none_hash);
        /* Nothing of the row is here and nothing stands in: a pinned row publishes a valid minimal 0-file view so
         * modserve admits (salt, chash) into SH_MODSERVE_CONTENT while complete stays 0; a map-wide local row's
         * none hash keeps an empty stub so ms_row_build still reports the uninstalled local mod missing. */
        complete = 0;
        AcquireSRWLockShared(&g_disk);
        viewed = local_none
               ? mc_view_write(chash, generation, NULL, NULL, NULL, &reason)
               : mc_view_write_empty(chash, generation, snapshot.salt, snapshot.name, &reason);
        ReleaseSRWLockShared(&g_disk);
        if (!viewed) goto done;
        goto publish;
    }
    memset(&resolver, 0, sizeof resolver);
    if (g_resolver_set) resolver = g_resolver;
    if (modules) {
        /* A module stand-in inherits a grid room, which the game's archives do not list. */
        inner = resolver;
        resolver.stock = mc_stock_or_grid;
        resolver.stock_context = &inner;
    }
    mc_src_init(&src, units, snapshot.n);
    if (!sh_unit_compose_ex(manifests, lens, nm, mc_compose_source, &src, extras.v, extras.n, 1, snapshot.salt,
                            snapshot.name, &resolver, staging, &out, &reason)) {
        /* Evict any same-size corrupt cached blob so the next fetch or compose recovers instead of livelocking. */
        for (i = 0; i < snapshot.n; i++) {
            size_t f;
            if (units[i].state != 1) continue;
            for (f = 0; f < units[i].nfiles; f++) {
                if (units[i].files[f].cached && units[i].files[f].source &&
                    !mc_blob_verified(units[i].files[f].source, units[i].files[f].sha, units[i].files[f].size)) {
                    mc_logf("MODS: content: cached file %.16s failed SHA-256 during compose; evicted",
                            units[i].files[f].sha);
                    mc_delete(units[i].files[f].source);
                }
            }
        }
        goto done;
    }
    /* The view keeps hashes and generated texts. No staging path escapes. */
    AcquireSRWLockShared(&g_disk);
    viewed = mc_view_write(chash, generation, staging, &out, &src, &reason);
    ReleaseSRWLockShared(&g_disk);
    sh_mb_free(&out);
    mc_rmtree(staging);
    if (!viewed) goto done;
publish:
    /* A view is never changed: the row's sidecar is replaced to name the new one. */
    mc_logf("MODS: content: prepared %s.v-%s", chash, generation);
    AcquireSRWLockExclusive(&g_disk);
    current = mc_composition_info(chash);
    /* Only replace the stale generation we inspected. A newer publication still wins. */
    int same = current && initial && mpj_get(initial, "generation") &&
               mpj_str_is(mpj_get(current, "generation"), mpj_get(initial, "generation")->text);
    if (current && !same && (mpj_get(current, "complete")->b || mode == MC_PUBLISHED_PROBE)) {
        ReleaseSRWLockExclusive(&g_disk);
        mc_view_drop(chash, generation);
        viewed = 0;
        ok = 1;
        if (mode == MC_PUBLISHED_PROBE) goto done;
        complete = 1;
        goto record;
    }
    if (current && !complete) {
        const mpj *gen = mpj_get(current, "generation");
        if (!initial || (gen && !mpj_str_is(mpj_get(initial, "generation"), gen->text))) {
            /* Another writer published while we built these stand-ins. Read the available units again. */
            ReleaseSRWLockExclusive(&g_disk);
            *changed = 1;
            goto done;
        }
    }
    ok = mc_mkdirs(dest) && mc_sidecar(side, &snapshot, units, complete, generation, NULL);
    ReleaseSRWLockExclusive(&g_disk);
    if (!ok) { reason = sh_text("the composition's sidecar could not be put in place"); goto done; }
    viewed = 0;   /* published: the view is the row's now */
    mc_logf("MODS: content: %s composed from %zu unit(s)%s%s", snapshot.name, nm, complete ? "" : ", with stand-ins for ",
            complete ? "" : "the objects that are not here");
    if (built) *built = 1;

record:
    if (mode == MC_PREFAB) goto done;
    /* What the load's notice names: the objects of the units that are not here. */
    AcquireSRWLockExclusive(&g_lock);
    {
        mc_row *r = mc_row_find_locked(chash);
        if (r) {
            for (i = 0; i < r->nabsent; i++) { free(r->absent[i].object); free(r->absent[i].mod); }
            free(r->absent);
            r->absent = NULL;
            r->nabsent = 0;
            r->notice = 0;
            if (!complete && (snapshot.n || snapshot.unavailable)) {
                r->absent = (mc_absent *)calloc(snapshot.n + snapshot.missing_count + 1, sizeof *r->absent);
                for (i = 0; r->absent && i < snapshot.n; i++) {
                    if (units[i].state == 1) continue;
                    r->absent[r->nabsent].object = mc_object_label(&snapshot, snapshot.roots[i], 1);
                    r->absent[r->nabsent].mod = sh_text(mc_mod_label(snapshot.name, snapshot.salt));
                    r->absent[r->nabsent].cause = units[i].cause;
                    r->nabsent++;
                }
                for (i = 0; r->absent && snapshot.unavailable && i < (snapshot.missing_count ? snapshot.missing_count : 1); i++) {
                    const char *name = snapshot.missing_count ? snapshot.missing[i] : SH_UNIT_ROOT_MAP;
                    r->absent[r->nabsent].object = mc_object_label(&snapshot, name, 0);
                    r->absent[r->nabsent].mod = sh_text(mc_mod_label(snapshot.name, snapshot.salt));
                    r->absent[r->nabsent].cause = SH_CACHE_ABSENT_UNPUBLISHED;
                    r->nabsent++;
                }
                r->notice = r->nabsent > 0;
            } else if (!snapshot.n && (snapshot.nplaced || snapshot.nplaced_modules ||
                                       (snapshot.modules && snapshot.modules[0] && strcmp(snapshot.modules, "[]")))) {
                /* A local row whose folder is not here: each object the map places of it, an entity's inherit
                 * (a name only a value spells, a skin, is no object); every name when the map text was not read. */
                int read = snapshot.map_read;
                int local_cause = snapshot.broken == SH_MODMANIFEST_LOCAL_DISABLED ? SH_CACHE_ABSENT_DISABLED :
                                  snapshot.broken == SH_MODMANIFEST_LOCAL_REFUSED ? SH_CACHE_ABSENT_REFUSED :
                                  snapshot.broken == SH_MODMANIFEST_LOCAL_STALE ? SH_CACHE_ABSENT_STALE :
                                  snapshot.broken == SH_MODMANIFEST_LOCAL_LACKS ? SH_CACHE_ABSENT_LACKED
                                  : snapshot.broken ? SH_CACHE_ABSENT_BROKEN : SH_CACHE_ABSENT_LOCAL;
                for (i = 0; !read && snapshot.pinfo && i < snapshot.nplaced; i++) read |= snapshot.pinfo[i].known;
                r->absent = (mc_absent *)calloc(snapshot.nplaced + snapshot.nplaced_modules + 1, sizeof *r->absent);
                for (i = 0; r->absent && i < snapshot.nplaced; i++) {
                    /* A loadout can name a mod without any entity inheriting from it. */
                    if (read && (!snapshot.pinfo || !snapshot.pinfo[i].known)) continue;
                    r->absent[r->nabsent].object = mc_object_label(&snapshot, snapshot.placed[i], 0);
                    r->absent[r->nabsent].mod = sh_text(mc_mod_label(snapshot.name, snapshot.salt));
                    r->absent[r->nabsent].cause = local_cause;
                    r->nabsent++;
                }
                for (i = 0; r->absent && i < snapshot.nplaced_modules; i++) {
                    r->absent[r->nabsent].object = mc_object_label(&snapshot, snapshot.placed_modules[i], 0);
                    r->absent[r->nabsent].mod = sh_text(mc_mod_label(snapshot.name, snapshot.salt));
                    r->absent[r->nabsent].cause = local_cause;
                    r->nabsent++;
                }
                if (r->absent && !r->nabsent && snapshot.modules && snapshot.modules[0] && strcmp(snapshot.modules, "[]")) {
                    r->absent[r->nabsent].object = sh_text("");
                    r->absent[r->nabsent].mod = sh_text(mc_mod_label(snapshot.name, snapshot.salt));
                    r->absent[r->nabsent].cause = local_cause;
                    r->nabsent++;
                }
                r->notice = r->nabsent > 0;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_lock);

done:
    if (pinned_inflight) {
        for (i = 0; i < snapshot.n; i++) sh_cache_release_unit(snapshot.units[i]);
        mc_inflight_drop(&g_inflight_comps, &g_ninflight_comps, chash);
    }
    if (staging && mc_dir_exists(staging)) mc_rmtree(staging);
    if (viewed) mc_view_drop(chash, generation);   /* a view no sidecar came to name */
    if (!ok && reason) mc_logf("MODS: content: %s could not be composed: %s", snapshot.name ? snapshot.name : snapshot.salt, reason);
    if (why) *why = reason;
    else free(reason);
    mc_src_free(&src);
    for (i = 0; units && i < snapshot.n; i++) mc_unit_free(&units[i]);
    free(units);
    free((void *)manifests);
    free(lens);
    for (i = 0; i < extras.n; i++) { free(extras.paths[i]); free(extras.texts[i]); }
    free(extras.paths);
    free(extras.texts);
    free(extras.v);
    free(dest);
    free(side);
    free(staging);
    mpj_free(current);
    mpj_free(initial);
    mc_row_clear(&snapshot);
    return ok;
}

static int mc_compose_with_units(const char *chash, const int *causes, int cause, char **why, int *built,
                                 enum mc_compose_mode mode, mc_unit **preloaded_units, size_t preloaded_n)
{
    int changed, ok;
    do {
        changed = 0;
        ok = mc_compose_once(chash, causes, cause, why, built, mode, &changed, preloaded_units, preloaded_n);
    } while (changed);
    if (preloaded_units && *preloaded_units) {
        size_t i;
        for (i = 0; i < preloaded_n; i++) mc_unit_free(&(*preloaded_units)[i]);
        free(*preloaded_units);
        *preloaded_units = NULL;
    }
    return ok;
}

static int mc_compose(const char *chash, const int *causes, int cause, char **why, int *built, enum mc_compose_mode mode)
{
    return mc_compose_with_units(chash, causes, cause, why, built, mode, NULL, 0);
}

int sh_cache_compose_now(const char *chash, int cause, char **why)
{
    return mc_compose(chash, NULL, cause ? cause : SH_CACHE_ABSENT_OFFLINE, why, NULL, MC_LOAD);
}

static int mc_fetch_row(const mc_row *snapshot, const modnet_io *io, int *causes, mc_unit **out_units, int legacy);
static int mc_row_snapshot_units(const char *chash, mc_row *snapshot);
static void mc_row_snapshot_units_free(mc_row *snapshot);

int sh_cache_prepare_prefab(const sh_modmanifest_list *rows, const modnet_io *io, char **why)
{
    int made = 0, ok = 1;
    if (why) *why = NULL;
    for (size_t i = 0; rows && i < rows->count && ok; i++) {
        mc_row snapshot;
        mc_unit *preloaded = NULL;
        size_t preloaded_n = 0;
        int built = 0, complete = 0, *causes = NULL;
        if (!(sh_cache_composed(rows->rows[i].build, &complete) && complete) && mc_row_snapshot_units(rows->rows[i].build, &snapshot)) {
            /* What is not here comes from the store by its hash, as for a map's row. */
            int code = MODNET_E_NOMEM;
            preloaded_n = snapshot.n;
            causes = snapshot.n ? (int *)calloc(snapshot.n, sizeof *causes) : NULL;
            if (!snapshot.n || causes) code = mc_fetch_row(&snapshot, io, causes, &preloaded, 0);
            mc_row_snapshot_units_free(&snapshot);
            if (code != MODNET_OK) {
                size_t u;
                for (u = 0; preloaded && u < preloaded_n; u++) mc_unit_free(&preloaded[u]);
                free(preloaded);
                if (why) *why = sh_text(code == MODNET_E_CANCELLED ? "its download was cancelled" : "Snapmap+ ran out of memory");
                free(causes);
                ok = 0;
                break;
            }
        }
        ok = mc_compose_with_units(rows->rows[i].build, causes, 0, why, &built, MC_PREFAB, &preloaded, preloaded_n);
        free(causes);
        made |= built;
    }
    if ((made || ok) && g_rescan && g_rescan() < 0 && ok) {
        if (why) *why = sh_text("the mod content could not be indexed");
        ok = 0;
    }
    return ok;
}

/* A failure's absence cause. */
static int mc_net_cause(int code, const modnet_result *r)
{
    /* No name resolved: this computer is not connected, not a store that did not answer. */
    if (code == MODNET_E_NET && r && r->offline) return SH_CACHE_ABSENT_OFFLINE;
    if (code == MODNET_E_BLOCKED) return SH_CACHE_ABSENT_REMOVED;
    if (code == MODNET_E_RETIRED) return SH_CACHE_ABSENT_NEWER;   /* a 410: this Snapmap+ is too old */
    if (code == MODNET_E_NOT_FOUND) return SH_CACHE_ABSENT_NOT_IN_STORE;
    if (code == MODNET_E_ARG && r && r->message && strstr(r->message, "(error 112)")) return SH_CACHE_ABSENT_DISK;
    return SH_CACHE_ABSENT_UNREACHABLE;
}

int sh_cache_net_cause(int code)
{
    return mc_net_cause(code, NULL);
}

int sh_cache_net_retry_ms(int code, int attempt)
{
    if (attempt < 0) return -1;
    if (code == MODNET_E_PROTOCOL) {
        if (attempt >= 3) return -1;
        return 250 << attempt;   /* 250, 500, 1000 ms (truncated streams resumed from .part) */
    }
    if (attempt >= 4) return -1;
    switch (code) {
    case MODNET_E_NET: case MODNET_E_TIMEOUT: case MODNET_E_RATE: case MODNET_E_UNAVAILABLE:
        return 250 << attempt;   /* 250, 500, 1000, 2000 ms */
    default:
        return -1;
    }
}

static int mc_io_cancelled(const modnet_io *io)
{
    return io && io->cancel && InterlockedCompareExchange(io->cancel, 0, 0) != 0;
}

/* Sleep `ms` milliseconds, waking early if `io->cancel` is raised. Returns 1 when cancelled. */
static int mc_retry_sleep(int ms, const modnet_io *io)
{
    int left = ms;
    while (left > 0) {
        DWORD step = left > 50 ? 50u : (DWORD)left;
        if (mc_io_cancelled(io)) return 1;
        Sleep(step);
        left -= (int)step;
    }
    return mc_io_cancelled(io);
}

/* Per-SHA in-flight blob ownership: prevents duplicate concurrent downloads of the same blob without serializing
 * unrelated blobs across threads. */
static void mc_blob_claim(const char *sha)
{
    AcquireSRWLockExclusive(&g_blob_lock);
    for (;;) {
        size_t i;
        int busy = 0;
        for (i = 0; i < g_nblob_inflight; i++) {
            if (!strcmp(g_blob_inflight[i], sha)) { busy = 1; break; }
        }
        if (!busy) {
            char (*grown)[SH_MB_HASH_HEX + 1] = (char (*)[SH_MB_HASH_HEX + 1])realloc(
                g_blob_inflight, (g_nblob_inflight + 1) * sizeof *grown);
            if (grown) {
                g_blob_inflight = grown;
                strcpy_s(g_blob_inflight[g_nblob_inflight], sizeof g_blob_inflight[0], sha);
                g_nblob_inflight++;
            }
            ReleaseSRWLockExclusive(&g_blob_lock);
            return;
        }
        SleepConditionVariableSRW(&g_blob_cv, &g_blob_lock, INFINITE, 0);
    }
}

static void mc_blob_unclaim(const char *sha)
{
    size_t i;
    AcquireSRWLockExclusive(&g_blob_lock);
    for (i = 0; i < g_nblob_inflight; i++) {
        if (!strcmp(g_blob_inflight[i], sha)) {
            if (i + 1 < g_nblob_inflight)
                memcpy(g_blob_inflight[i], g_blob_inflight[g_nblob_inflight - 1], sizeof g_blob_inflight[0]);
            g_nblob_inflight--;
            break;
        }
    }
    WakeAllConditionVariable(&g_blob_cv);
    ReleaseSRWLockExclusive(&g_blob_lock);
}

/* Open-addressing hash set of 64-hex SHA-256 digests for O(1) cross-unit and intra-unit deduplication. */
typedef struct mc_sha_set {
    char (*slots)[SH_MB_HASH_HEX + 1];
    size_t cap;   /* power of 2 */
    size_t n;
} mc_sha_set;

static size_t mc_sha_hash(const char *sha)
{
    size_t h = 0;
    int i;
    for (i = 0; i < 16; i++) {
        char c = sha[i];
        unsigned v = (c >= '0' && c <= '9') ? (unsigned)(c - '0') : (unsigned)(c - 'a' + 10);
        h = (h << 4) | v;
    }
    return h;
}

static void mc_sha_set_free(mc_sha_set *s)
{
    free(s->slots);
    memset(s, 0, sizeof *s);
}

/* Insert `sha` into `s`. Returns 1 if newly inserted, 0 if already present, -1 on OOM. */
static int mc_sha_set_add(mc_sha_set *s, const char *sha)
{
    size_t mask, idx;
    if (!s->cap || (s->n + 1) * 10 >= s->cap * 7) {
        size_t ncap = s->cap ? s->cap * 2 : 256, i;
        char (*nslots)[SH_MB_HASH_HEX + 1] = (char (*)[SH_MB_HASH_HEX + 1])calloc(ncap, sizeof *nslots);
        if (!nslots) return -1;
        mask = ncap - 1;
        for (i = 0; i < s->cap; i++) {
            if (!s->slots[i][0]) continue;
            idx = mc_sha_hash(s->slots[i]) & mask;
            while (nslots[idx][0]) idx = (idx + 1) & mask;
            memcpy(nslots[idx], s->slots[i], SH_MB_HASH_HEX + 1);
        }
        free(s->slots);
        s->slots = nslots;
        s->cap = ncap;
    }
    mask = s->cap - 1;
    idx = mc_sha_hash(sha) & mask;
    while (s->slots[idx][0]) {
        if (!memcmp(s->slots[idx], sha, SH_MB_HASH_HEX)) return 0;
        idx = (idx + 1) & mask;
    }
    memcpy(s->slots[idx], sha, SH_MB_HASH_HEX + 1);
    s->n++;
    return 1;
}

/* One blob into files\, resumed from partial\, checked; one retry after a bad download, and up to four after a
 * failure in the network (sh_cache_net_retry_ms). 0, or a cause. */
static int mc_fetch_blob(const char *sha, unsigned long long size, const modnet_io *io)
{
    char *dir = mc_path("partial"), *part = mc_path("partial\\%s.part", sha);
    int tries, net = 0, cause = SH_CACHE_ABSENT_UNREACHABLE;
    if (!dir || !part || !mc_mkdirs(dir)) { free(dir); free(part); return SH_CACHE_ABSENT_DISK; }
    for (tries = 0; tries < 2; tries++) {
        unsigned long long have = 0;
        modnet_result r;
        int code, wait;
        if (!mc_exists(part, &have) || have > size) have = 0;
        code = modnet_get_blob(sha, part, have, io, &r);
        if (code != MODNET_OK && (wait = sh_cache_net_retry_ms(code, net)) >= 0) {
            mc_logf("MODS: content: a unit's file %.16s stopped (%s); tried again in %d ms", sha,
                    r.message ? r.message : modnet_code_text(code), wait);
            if (mc_retry_sleep(wait, io)) { cause = -1; break; }
            net++;
            tries--;   /* a network retry is not one of the bad-download tries */
            continue;
        }
        if (code != MODNET_OK) {
            cause = mc_net_cause(code, &r);
            if (code == MODNET_E_CANCELLED) cause = -1;
            else mc_logf("MODS: content: a unit's file %.16s did not download (%s; HTTP %d, %llu of %llu bytes here)", sha,
                         r.message ? r.message : modnet_code_text(code), r.status, have + r.received, size);
            break;
        }
        if (sh_cache_put_blob(part, sha, size)) {
            if (have && r.status == 206) mc_logf("MODS: content: file %.16s resumed at byte %llu (HTTP 206)", sha, have);
            cause = 0;
            break;
        }
        /* the bytes were not the blob's: discarded by put_blob; once more from the start */
    }
    free(dir);
    free(part);
    return cause;
}

/* The archive of a held unit (one request): unit.json first, then the requested files (either `want_mask`, or when
 * `auto_mask` is set, the unique missing files of `u`, else every file). A transfer stopped by the network or a
 * truncated stream is resumed from partial\; each extracted file is verified in memory and written once to files\.
 * 0, a cause, or -1 cancelled. */
static int mc_fetch_archive(mc_unit *u, const char *hash, const unsigned char *want_mask, size_t want_mask_len,
                            int auto_mask, const modnet_io *io)
{
    unsigned char *owned_mask = NULL;
    const unsigned char *mask = want_mask;
    size_t mask_len = want_mask ? want_mask_len : 0, f, lacking = 0;
    char *dir = mc_path("partial"), *part = NULL, *cause_text = NULL;
    unsigned long long have = 0, started = GetTickCount64();
    modnet_result r;
    sh_zip_reader z;
    size_t stored = 0;
    int code = MODNET_OK, cause = 0, net = 0;
    if (!mask && auto_mask && u->state == 0 && u->nfiles) {
        mc_sha_set seen = { 0 };
        mask_len = (u->nfiles + 7) / 8;
        if ((owned_mask = (unsigned char *)calloc(mask_len, 1)) == NULL) { free(dir); return SH_CACHE_ABSENT_DISK; }
        for (f = 0; f < u->nfiles; f++) {
            int added;
            char *src = mc_source_of(u->files[f].sha, u->files[f].size);
            if (src) { free(src); continue; }
            added = mc_sha_set_add(&seen, u->files[f].sha);
            if (added < 0) { mc_sha_set_free(&seen); free(owned_mask); free(dir); return SH_CACHE_ABSENT_DISK; }
            if (!added) continue;   /* duplicate SHA-256 within the same unit: request only once */
            owned_mask[f >> 3] |= (unsigned char)(1u << (f & 7));
            lacking++;
        }
        mc_sha_set_free(&seen);
        if (lacking == 0) { free(owned_mask); free(dir); return 0; }
        if (lacking == u->nfiles) { free(owned_mask); owned_mask = NULL; mask_len = 0; }   /* every file: no mask */
        mask = owned_mask;
    }
    if (mask) {
        char msha[SH_MB_HASH_HEX + 1];
        sh_mb_sha256_hex(mask, mask_len, msha);
        part = mc_path("partial\\%s.%.16s.zip.part", hash, msha);   /* another mask is another archive */
    } else part = mc_path("partial\\%s.zip.part", hash);
    if (!dir || !part || !mc_mkdirs(dir)) { cause = SH_CACHE_ABSENT_DISK; goto done; }
    for (;;) {
        int wait;
        if (!mc_exists(part, &have)) have = 0;
        code = modnet_get_unit_archive(hash, mask, mask_len, part, have, io, &r);
        if (code == MODNET_OK || (wait = sh_cache_net_retry_ms(code, net)) < 0) break;
        mc_logf("MODS: content: unit %.16s's archive stopped (%s); tried again in %d ms", hash,
                r.message ? r.message : modnet_code_text(code), wait);
        if (mc_retry_sleep(wait, io)) { code = MODNET_E_CANCELLED; break; }
        net++;
    }
    if (code == MODNET_E_CANCELLED) { cause = -1; goto done; }
    if (code != MODNET_OK) {
        cause = mc_net_cause(code, &r);
        mc_logf("MODS: content: unit %.16s's archive did not download (%s; HTTP %d)", hash,
                r.message ? r.message : modnet_code_text(code), r.status);
        goto done;
    }
    if (have && r.status == 206) mc_logf("MODS: content: unit %.16s's archive resumed at byte %llu (HTTP 206)", hash, have);
    memset(&z, 0, sizeof z);
    if (!sh_zip_reader_open(&z, part, &cause_text)) {
        mc_logf("MODS: content: unit %.16s's archive did not read (%s)", hash, cause_text ? cause_text : "?");
        free(cause_text);
        mc_delete(part);
        cause = SH_CACHE_ABSENT_UNREACHABLE;
        goto done;
    }
    if (u->state == -1) {
        /* The manifest arrives as the archive's first entry; it must be the unit's (its hash). */
        long idx = sh_zip_reader_find(&z, "unit.json");
        size_t len = 0;
        unsigned char *bytes = idx >= 0 ? sh_zip_reader_read(&z, idx, (size_t)1 << 28, &len, &cause_text) : NULL;
        free(cause_text);
        cause_text = NULL;
        if (!bytes || !sh_cache_put_manifest(hash, bytes, len)) {
            mc_logf("MODS: content: unit %.16s's archive carries no manifest of the unit", hash);
            cause = SH_CACHE_ABSENT_UNREACHABLE;
        }
        free(bytes);
        mc_unit_free(u);
        mc_unit_load(u, hash);
    }
    for (f = 0; !cause && u->state >= 0 && f < u->nfiles; f++) {
        long idx;
        unsigned char *bytes;
        size_t len = 0;
        int put;
        char *src;
        if (mask && (f >> 3) < mask_len && !(mask[f >> 3] & (unsigned char)(1u << (f & 7)))) continue;
        src = mc_source_of(u->files[f].sha, u->files[f].size);
        if (src) { free(src); continue; }
        if ((idx = sh_zip_reader_find(&z, u->files[f].path)) < 0) continue;
        bytes = sh_zip_reader_read(&z, idx, (size_t)u->files[f].size + 1, &len, &cause_text);
        free(cause_text);
        cause_text = NULL;
        if (!bytes) continue;
        put = mc_put_blob_bytes(u->files[f].sha, u->files[f].size, bytes, len);
        if (put < 0) cause = SH_CACHE_ABSENT_DISK;
        else if (put > 0) stored++;
        free(bytes);
    }
    /* What one archive brought, so a live check reads the requests and the time a unit took. */
    (void)mc_exists(part, &have);
    mc_logf("MODS: content: unit %.16s's archive: %zu file(s) stored of %zu in the unit, %llu bytes, %s, "
            "%d network retr%s, %.1f s", hash, stored, u->state >= 0 ? u->nfiles : 0, have,
            mask ? "the files this computer lacked (a mask)" : "every file", net, net == 1 ? "y" : "ies",
            (double)(GetTickCount64() - started) / 1000.0);
    sh_zip_reader_close(&z);
    mc_delete(part);
done:
    free(owned_mask);
    free(dir);
    free(part);
    return cause;
}

/* The game's files a unit points to must be this game's bytes. 1 when they are. */
int sh_cache_pointer_checked(const char *source)
{
    /* The product's container (modprog.h) holds files the installed product derives from DOOM's and the mod's own; a
     * unit names them by the bytes the publishing product derived, which this product derives again where they serve,
     * so they are not checked against DOOM's files. */
    return !(source && (!strcmp(source, SH_MODPROG_CONTAINER) || !strcmp(source, "product")));
}

/* The unit's pointers into the product's own container name bytes this product derives (modprog.h); a product
 * that derives other bytes, or none, does not have the unit's content (a different product version). 1 ok. */
static int mc_product_ok(const mc_unit *u)
{
    mpj *m = mpj_parse(u->bytes, u->len);
    const mpj *game = m ? mpj_get(m, "game") : NULL;
    int i, ok = 1;
    for (i = 0; ok && game && game->type == MPJ_ARR && i < game->n; i++) {
        const mpj *p = mpj_get(game->items[i], "path"), *s = mpj_get(game->items[i], "sha256"), *src = mpj_get(game->items[i], "source");
        unsigned char *bytes = NULL;
        size_t len = 0;
        char have[SH_MB_HASH_HEX + 1];
        if (!p || p->type != MPJ_STR || !s || s->type != MPJ_STR || !src || src->type != MPJ_STR) continue;
        if (sh_cache_pointer_checked(src->text)) continue;   /* DOOM's own files: mc_game_ok */
        /* A file the product names by its bytes' hash (a look's image) exists here only once the unit's own material
         * has compiled, after this check: this product's compiler answers for it and serves the name its own compile
         * spells (modserve.h sh_modserve_set_product_reader), so a unit pointing at one is not refused for it. */
        if (sh_mb_product_hashed(p->text) && !sh_modprog_owns(p->text)) continue;
        if (!sh_modprog_owns(p->text) || sh_modprog_read(p->text, &bytes, &len) != SH_MB_STOCK_OK || !bytes) {
            mc_logf("MODS: content: a unit names %s of Snapmap+'s own files, which this Snapmap+ does not make", p->text);
            ok = 0;
            continue;
        }
        sh_mb_sha256_hex(bytes, len, have);
        HeapFree(GetProcessHeap(), 0, bytes);
        if (strcmp(have, s->text)) {
            mc_logf("MODS: content: a unit names other bytes of Snapmap+'s own %s than this Snapmap+ makes", p->text);
            ok = 0;
        }
    }
    mpj_free(m);
    return ok;
}

static int mc_game_ok(const mc_unit *u)
{
    mpj *m = mpj_parse(u->bytes, u->len);
    const mpj *game = m ? mpj_get(m, "game") : NULL;
    int stock = u->kind && !strcmp(u->kind, "stock");
    int i, ok = !stock || (game && game->type == MPJ_ARR && game->n > 0);
    for (i = 0; ok && game && game->type == MPJ_ARR && i < game->n; i++) {
        const mpj *p = mpj_get(game->items[i], "path"), *s = mpj_get(game->items[i], "sha256"), *src = mpj_get(game->items[i], "source");
        unsigned long long size = 0;
        if (stock) {
            const mpj *at = mpj_get(game->items[i], "at");
            if (!p || p->type != MPJ_STR || !s || s->type != MPJ_STR || !mc_hex64(s->text) ||
                !src || src->type != MPJ_STR || !at || at->type != MPJ_STR ||
                strncmp(at->text, SH_MA_NATIVE, sizeof SH_MA_NATIVE - 1) ||
                strcmp(at->text + sizeof SH_MA_NATIVE - 1, p->text)) { ok = 0; break; }
        }
        if (!p || p->type != MPJ_STR || !s || s->type != MPJ_STR) continue;
        if (src && src->type == MPJ_STR && !sh_cache_pointer_checked(src->text)) continue;   /* the product's own */
        {
            char *cause = NULL;
            int v = sh_mb_stock_verify(p->text, s->text, &size, p->text, &cause);
            free(cause);
            if ((stock && v != SH_MB_STOCK_OK) || v == SH_MB_STOCK_ABSENT || v == SH_MB_STOCK_MISMATCH) {
                if (stock) mc_logf("MODS: stock: %s in %s failed archive verification (expected %s, status %d)",
                                   p->text, src->text, s->text, v);
                ok = 0;
            }
        }
    }
    mpj_free(m);
    return ok;
}

/* sh_cache_fetch_unit's progress: one transfer's bytes on top of what the earlier ones of the unit brought. */
typedef struct mc_unit_progress {
    const modnet_io *outer;
    unsigned long long base, total;
} mc_unit_progress;

static void mc_unit_progress_fn(void *context, unsigned long long done, unsigned long long total)
{
    mc_unit_progress *p = (mc_unit_progress *)context;
    (void)total;
    if (p->outer && p->outer->progress) p->outer->progress(p->outer->context, p->base + done, p->total);
}

/* Restore a swept link from an immutable Workshop snapshot. Verify the temporary
 * link before publishing, even if the folder swapped during the scan. Downloads
 * may copy when links are unavailable. A sweep never allocates duplicate bytes. */
static int mc_import_path(const char *from, const char *sha, unsigned long long size, int workshop, int sweep)
{
    int ok = 0;
    char *part = NULL, *dir = mc_path("partial");
    wchar_t *wf = NULL, *wp = NULL;
    if (from && dir && mc_mkdirs(dir) && (part = mc_path("partial\\%s.%lu.local", sha, GetCurrentThreadId())) != NULL &&
        (wf = sh_mb_wpath(from)) != NULL && (wp = sh_mb_wpath(part)) != NULL) {
        DWORD attrs = GetFileAttributesW(wf);
        int linked;
        if (GetFileAttributesW(wp) != INVALID_FILE_ATTRIBUTES) mc_delete(part);
        linked = workshop && attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY) &&
                 !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) && CreateHardLinkW(wp, wf, NULL);
        if (linked || (!sweep && CopyFileW(wf, wp, TRUE))) {
            if (!linked) SetFileAttributesW(wp, FILE_ATTRIBUTE_NORMAL);
            /* The sweep already owns g_disk exclusively. */
            ok = sweep ? mc_put_blob_verify(part, sha, size) && mc_put_blob_locked(part, sha, size)
                       : sh_cache_put_blob(part, sha, size);
            if (!ok) mc_delete(part);
        }
    }
    free(dir);
    free(part);
    free(wf);
    free(wp);
    return ok;
}

static int mc_import_local(const mc_file *f)
{
    int workshop = 0;
    char *from = mc_local_lookup(f->sha, f->size, 1, &workshop);
    int ok = mc_import_path(from, f->sha, f->size, workshop, 0);
    free(from);
    return ok;
}

/* Phase A fallback + Stage B1/B2 concurrency: 6 parallel WinHTTP streams over HTTP/2 + 16 max conns/server. */
#define MC_FETCH_AT_ONCE 6
#define MC_ARCHIVE_SPLIT_WAYS 4

typedef struct mc_fetch_work_item {
    size_t ui;                        /* index in units/causes */
    mc_unit *u;                       /* loaded manifest (state >= 0, read-only during Stage B1) */
    const char *hash;                 /* 64-hex unit hash */
    unsigned char *mask;              /* malloc'd ?want= bitmask, or NULL when requesting full archive */
    size_t mask_len;
    size_t count;
    unsigned long long bytes;
} mc_fetch_work_item;

typedef struct mc_mask_bit {
    size_t f;
    unsigned long long size;
} mc_mask_bit;

static int mc_mask_bit_desc_cmp(const void *a, const void *b)
{
    const mc_mask_bit *x = (const mc_mask_bit *)a, *y = (const mc_mask_bit *)b;
    if (x->size != y->size) return x->size > y->size ? -1 : 1;
    return x->f < y->f ? -1 : (x->f > y->f ? 1 : 0);
}

/* Append 1 work item for (`ui`, `u`, `hash`, `mask`), or split into up to 4 disjoint byte-balanced ?want= items when
 * `count > 16 && bytes >= par_thresh`. Takes ownership of `mask` (or frees it when split). Returns 1 ok, 0 OOM. */
static int mc_append_unit_work(mc_fetch_work_item **items, size_t *nitems, size_t *cap, size_t ui, mc_unit *u,
                               const char *hash, unsigned char *mask, size_t mask_len, size_t count,
                               unsigned long long bytes, unsigned long long par_thresh)
{
    if (!count || !u) { free(mask); return 1; }
    if (count > 16 && bytes >= par_thresh && mask && mask_len) {
        mc_mask_bit *bits = (mc_mask_bit *)malloc(count * sizeof *bits);
        unsigned char *sub_masks[MC_ARCHIVE_SPLIT_WAYS] = {0};
        size_t sub_counts[MC_ARCHIVE_SPLIT_WAYS] = {0};
        unsigned long long sub_bytes[MC_ARCHIVE_SPLIT_WAYS] = {0};
        size_t nb = 0, f, p, ways = MC_ARCHIVE_SPLIT_WAYS;
        if (!bits) { free(mask); return 0; }
        for (f = 0; f < u->nfiles && nb < count; f++) {
            if ((f >> 3) < mask_len && (mask[f >> 3] & (unsigned char)(1u << (f & 7)))) {
                bits[nb].f = f;
                bits[nb].size = u->files[f].size;
                nb++;
            }
        }
        free(mask);
        if (nb < ways) ways = nb;
        for (p = 0; p < ways; p++) {
            sub_masks[p] = (unsigned char *)calloc(mask_len, 1);
            if (!sub_masks[p]) {
                size_t q;
                for (q = 0; q < p; q++) free(sub_masks[q]);
                free(bits);
                return 0;
            }
        }
        qsort(bits, nb, sizeof *bits, mc_mask_bit_desc_cmp);
        for (f = 0; f < nb; f++) {
            size_t best = 0;
            for (p = 1; p < ways; p++) {
                if (sub_bytes[p] < sub_bytes[best] ||
                    (sub_bytes[p] == sub_bytes[best] && sub_counts[p] < sub_counts[best]))
                    best = p;
            }
            sub_masks[best][bits[f].f >> 3] |= (unsigned char)(1u << (bits[f].f & 7));
            sub_counts[best]++;
            sub_bytes[best] += bits[f].size;
        }
        free(bits);
        for (p = 0; p < ways; p++) {
            if (!sub_counts[p]) { free(sub_masks[p]); continue; }
            if (*nitems == *cap) {
                size_t ncap = *cap ? *cap * 2 : 16;
                mc_fetch_work_item *g = (mc_fetch_work_item *)realloc(*items, ncap * sizeof *g);
                if (!g) {
                    for (; p < ways; p++) free(sub_masks[p]);
                    return 0;
                }
                *items = g;
                *cap = ncap;
            }
            (*items)[*nitems].ui = ui;
            (*items)[*nitems].u = u;
            (*items)[*nitems].hash = hash;
            (*items)[*nitems].mask = sub_masks[p];
            (*items)[*nitems].mask_len = mask_len;
            (*items)[*nitems].count = sub_counts[p];
            (*items)[*nitems].bytes = sub_bytes[p];
            (*nitems)++;
        }
        return 1;
    }
    if (*nitems == *cap) {
        size_t ncap = *cap ? *cap * 2 : 16;
        mc_fetch_work_item *g = (mc_fetch_work_item *)realloc(*items, ncap * sizeof *g);
        if (!g) { free(mask); return 0; }
        *items = g;
        *cap = ncap;
    }
    if (count >= u->nfiles) {
        /* Every file in the unit is unique & missing: omit ?want= so the full archive streams directly. */
        free(mask);
        mask = NULL;
        mask_len = 0;
    }
    (*items)[*nitems].ui = ui;
    (*items)[*nitems].u = u;
    (*items)[*nitems].hash = hash;
    (*items)[*nitems].mask = mask;
    (*items)[*nitems].mask_len = mask_len;
    (*items)[*nitems].count = count;
    (*items)[*nitems].bytes = bytes;
    (*nitems)++;
    return 1;
}

/* Stage B1: parallel masked archive fetch for work items with assigned unique missing blobs.
 * Progress is normalized per work item onto exact unique missing payload bytes (constant total), guaranteeing
 * strict monotonicity and zero slot wrap for rows of any size (>16 units) and split large units. */
typedef struct mc_fetch_pool {
    const mc_fetch_work_item *work;
    size_t nwork;
    volatile LONG next;
    int *causes;
    const modnet_io *outer;
    CRITICAL_SECTION lock;
    unsigned long long *work_done;    /* size nwork: normalized bytes done for work[w] */
    unsigned long long total_bytes;   /* exact sum of work[w].bytes across 0..nwork-1 */
    unsigned long long base_done;     /* pre-existing bytes (0 for row prepare, pr.base for single-unit fetch) */
    unsigned long long report_total;  /* outer total bytes (total_bytes for row prepare, pr.total for single-unit) */
    unsigned long long high_done;     /* monotonic high-water mark */
    volatile LONG cancelled;
} mc_fetch_pool;

typedef struct mc_fetch_slot { mc_fetch_pool *pool; size_t w; } mc_fetch_slot;

static void mc_fetch_emit_locked(mc_fetch_pool *p)
{
    unsigned long long sum = 0, rep;
    size_t w;
    if (!p->total_bytes || !p->outer || !p->outer->progress) return;
    for (w = 0; w < p->nwork; w++) sum += p->work_done[w];
    if (sum > p->total_bytes) sum = p->total_bytes;
    if (sum < p->high_done) sum = p->high_done;
    else p->high_done = sum;
    rep = p->base_done + sum;
    if (p->report_total && rep > p->report_total) rep = p->report_total;
    p->outer->progress(p->outer->context, rep, p->report_total ? p->report_total : p->total_bytes);
}

static void mc_fetch_progress(void *context, unsigned long long done, unsigned long long total)
{
    mc_fetch_slot *s = (mc_fetch_slot *)context;
    mc_fetch_pool *p = s->pool;
    unsigned long long weight = p->work[s->w].bytes, scaled = 0;
    if (!weight) return;
    if (total > 0) {
        if (done >= total) scaled = weight;
        else if (done <= (~0ull / weight)) scaled = (done * weight) / total;
        else scaled = (unsigned long long)((double)done * (double)weight / (double)total);
    } else {
        scaled = done < weight ? done : weight;
    }
    EnterCriticalSection(&p->lock);
    if (scaled > p->work_done[s->w]) {
        p->work_done[s->w] = scaled;
        mc_fetch_emit_locked(p);
    }
    LeaveCriticalSection(&p->lock);
}

static DWORD WINAPI mc_fetch_worker(LPVOID context)
{
    mc_fetch_pool *p = (mc_fetch_pool *)context;
    for (;;) {
        LONG w = InterlockedIncrement(&p->next) - 1;
        const mc_fetch_work_item *it;
        mc_fetch_slot slot;
        modnet_io io;
        int c;
        if (w < 0 || (size_t)w >= p->nwork || InterlockedCompareExchange(&p->cancelled, 0, 0)) break;
        it = &p->work[w];
        slot.pool = p;
        slot.w = (size_t)w;
        memset(&io, 0, sizeof io);
        if (p->outer) io.cancel = p->outer->cancel;
        io.progress = mc_fetch_progress;
        io.context = &slot;
        c = mc_fetch_archive(it->u, it->hash, it->mask, it->mask_len, 0, &io);
        if (c < 0) { InterlockedExchange(&p->cancelled, 1); break; }
        if (c) {
            EnterCriticalSection(&p->lock);
            if (!p->causes[it->ui]) p->causes[it->ui] = c;
            LeaveCriticalSection(&p->lock);
        } else {
            EnterCriticalSection(&p->lock);
            if (it->bytes > p->work_done[w]) {
                p->work_done[w] = it->bytes;
                mc_fetch_emit_locked(p);
            }
            LeaveCriticalSection(&p->lock);
        }
        if (InterlockedCompareExchange(&p->cancelled, 0, 0)) break;
    }
    return 0;
}

static int mc_legacy_fetch(const char *hash, const modnet_io *io, sh_cache_fetch_stats *st)
{
    mc_unit u;
    mc_unit_progress pr;
    modnet_io one;
    size_t f, lacking = 0;
    unsigned long long lacking_bytes = 0, par_thresh;
    int cause = 0;
    if (st) memset(st, 0, sizeof *st);
    if (!mc_hex64(hash)) return SH_CACHE_ABSENT_NOT_IN_STORE;
    sh_cache_hold_unit(hash);
    mc_unit_load(&u, hash);
    if (u.state == -1) {
        /* The manifest first (GET /manifest, falling back to two ranges of /archive). Metadata never reports as payload bytes. */
        char *m = NULL;
        size_t len = 0;
        modnet_io meta_io = {0};
        modnet_result r;
        int code;
        if (io) meta_io.cancel = io->cancel;
        code = modnet_get_unit_manifest(hash, &m, &len, &meta_io, &r);
        if (code == MODNET_E_CANCELLED) { cause = -1; goto done; }
        if (code != MODNET_OK || !sh_cache_put_manifest(hash, m, len)) {
            if (code == MODNET_OK) code = MODNET_E_HASH;
            mc_logf("MODS: workshop: unit %.16s's manifest did not download (%s; HTTP %d)", hash,
                    r.message ? r.message : modnet_code_text(code), r.status);
            free(m);
            cause = code == MODNET_E_HASH ? SH_CACHE_ABSENT_UNREACHABLE : mc_net_cause(code, &r);
            goto done;
        }
        free(m);
        mc_unit_free(&u);
        mc_unit_load(&u, hash);
        if (st) st->manifest = 1;
    }
    if (u.state == -2 || (u.state >= 0 && !mc_product_ok(&u))) { cause = SH_CACHE_ABSENT_NEWER; goto done; }
    if (u.state < 0) { cause = SH_CACHE_ABSENT_UNREACHABLE; goto done; }
    if (!mc_game_ok(&u)) { cause = SH_CACHE_ABSENT_GAME; goto done; }
    memset(&pr, 0, sizeof pr);
    pr.outer = io;
    for (f = 0; f < u.nfiles; f++) {
        char *have = mc_blob_verified_path(u.files[f].sha, u.files[f].size);
        pr.total += u.files[f].size;
        if (have) { free(have); pr.base += u.files[f].size; continue; }
        if (mc_import_local(&u.files[f])) { pr.base += u.files[f].size; if (st) st->imported++; continue; }
        lacking++;
    }
    if (st) st->lacking = lacking;
    lacking_bytes = pr.total >= pr.base ? pr.total - pr.base : 0;
    par_thresh = mc_parallel_archive_min_bytes();
    memset(&one, 0, sizeof one);
    if (io) one.cancel = io->cancel;
    one.progress = mc_unit_progress_fn;
    one.context = &pr;
    if (lacking > 16 && lacking_bytes >= par_thresh && u.nfiles) {
        /* Large multi-file unit (e.g. Workshop subscribe >32 MiB & >16 files): split into 4 parallel ?want= archives. */
        mc_sha_set seen = {0};
        size_t mask_len = (u.nfiles + 7) / 8, unique_count = 0, nwork = 0, wcap = 0, w;
        unsigned long long unique_bytes = 0;
        unsigned char *base_mask = (unsigned char *)calloc(mask_len, 1);
        mc_fetch_work_item *work = NULL;
        int unit_cause = 0;
        if (!base_mask) { cause = SH_CACHE_ABSENT_DISK; goto done; }
        for (f = 0; f < u.nfiles; f++) {
            char *have = mc_blob_sized_path(u.files[f].sha, u.files[f].size);
            int added;
            if (have) { free(have); continue; }
            added = mc_sha_set_add(&seen, u.files[f].sha);
            if (added < 0) { mc_sha_set_free(&seen); free(base_mask); cause = SH_CACHE_ABSENT_DISK; goto done; }
            if (!added) continue;
            base_mask[f >> 3] |= (unsigned char)(1u << (f & 7));
            unique_count++;
            unique_bytes += u.files[f].size;
        }
        mc_sha_set_free(&seen);
        if (unique_count > 16 && unique_bytes >= par_thresh) {
            if (!mc_append_unit_work(&work, &nwork, &wcap, 0, &u, hash, base_mask, mask_len, unique_count,
                                     unique_bytes, par_thresh)) {
                for (w = 0; w < nwork; w++) free(work[w].mask);
                free(work);
                cause = SH_CACHE_ABSENT_DISK;
                goto done;
            }
            {
                mc_fetch_pool pool;
                HANDLE threads[MC_ARCHIVE_SPLIT_WAYS];
                DWORD started = 0, t;
                memset(&pool, 0, sizeof pool);
                pool.work_done = (unsigned long long *)calloc(nwork, sizeof *pool.work_done);
                if (!pool.work_done) {
                    for (w = 0; w < nwork; w++) free(work[w].mask);
                    free(work);
                    cause = SH_CACHE_ABSENT_DISK;
                    goto done;
                }
                pool.work = work;
                pool.nwork = nwork;
                pool.causes = &unit_cause;
                pool.outer = io;
                pool.total_bytes = unique_bytes;
                pool.base_done = pr.base;
                pool.report_total = pr.base + unique_bytes;
                InitializeCriticalSection(&pool.lock);
                if (io && io->progress && pool.report_total)
                    io->progress(io->context, pr.base, pool.report_total);
                for (t = 0; t < MC_ARCHIVE_SPLIT_WAYS && t < nwork; t++) {
                    threads[started] = CreateThread(NULL, 0, mc_fetch_worker, &pool, 0, NULL);
                    if (threads[started]) started++;
                }
                if (!started) (void)mc_fetch_worker(&pool);
                else WaitForMultipleObjects(started, threads, TRUE, INFINITE);
                for (t = 0; t < started; t++) CloseHandle(threads[t]);
                DeleteCriticalSection(&pool.lock);
                free(pool.work_done);
                for (w = 0; w < nwork; w++) free(work[w].mask);
                free(work);
                if (pool.cancelled) { cause = -1; goto done; }
                cause = unit_cause;
                if (!cause && st) { st->archive = 1; st->fetched = lacking; st->bytes += lacking_bytes; }
            }
        } else {
            free(base_mask);
            if (lacking <= SH_CACHE_PER_BLOB_MAX) goto per_blob;
            cause = mc_fetch_archive(&u, hash, NULL, 0, 1, &one);
            if (!cause && st) { st->archive = 1; st->fetched = lacking; st->bytes += lacking_bytes; }
        }
    } else if (lacking && lacking <= SH_CACHE_PER_BLOB_MAX) {
per_blob:
        /* A few files: each alone, resumed from partial\ and checked (the request a published map's row makes). */
        for (f = 0; f < u.nfiles && !cause; f++) {
            char *have = mc_blob_sized_path(u.files[f].sha, u.files[f].size);
            if (have) { free(have); continue; }
            mc_blob_claim(u.files[f].sha);
            have = mc_blob_sized_path(u.files[f].sha, u.files[f].size);
            cause = have ? 0 : mc_fetch_blob(u.files[f].sha, u.files[f].size, &one);
            mc_blob_unclaim(u.files[f].sha);
            if (!have && !cause && st) { st->fetched++; st->bytes += u.files[f].size; }
            free(have);
            pr.base += u.files[f].size;
        }
    } else if (lacking) {
        /* Many files: one archive of those this computer lacks (a mask), resumed from partial\. */
        cause = mc_fetch_archive(&u, hash, NULL, 0, 1, &one);
        if (!cause && st) { st->archive = 1; st->fetched = lacking; st->bytes += lacking_bytes; }
    }
    /* Every file of the unit in files\, each checked as it arrived. */
    for (f = 0; !cause && f < u.nfiles; f++) {
        char *have = mc_blob_sized_path(u.files[f].sha, u.files[f].size);
        if (!have) cause = SH_CACHE_ABSENT_UNREACHABLE;
        free(have);
    }
done:
    mc_unit_free(&u);
    sh_cache_release_unit(hash);
    return cause;
}

typedef struct mc_manifest_pool {
    const char (*units)[SH_MB_HASH_HEX + 1];
    const size_t *need_ui;
    size_t nneed_m;
    mc_unit *all_units;
    int *causes;
    const modnet_io *outer;
    volatile LONG next;
    volatile LONG cancelled;
} mc_manifest_pool;

static DWORD WINAPI mc_manifest_worker(LPVOID context)
{
    mc_manifest_pool *p = (mc_manifest_pool *)context;
    modnet_io meta_io;
    memset(&meta_io, 0, sizeof meta_io);
    if (p->outer) meta_io.cancel = p->outer->cancel;
    for (;;) {
        LONG j = InterlockedIncrement(&p->next) - 1;
        size_t ui;
        const char *hash;
        char *m = NULL;
        size_t mlen = 0;
        modnet_result r;
        int code, net = 0;
        if (j < 0 || (size_t)j >= p->nneed_m || InterlockedCompareExchange(&p->cancelled, 0, 0)) break;
        ui = p->need_ui[j];
        hash = p->units[ui];
        for (;;) {
            int wait;
            code = modnet_get_unit_manifest(hash, &m, &mlen, &meta_io, &r);
            if (code == MODNET_OK || (wait = sh_cache_net_retry_ms(code, net)) < 0) break;
            mc_logf("MODS: content: unit %.16s's manifest stopped (%s); tried again in %d ms", hash,
                    r.message ? r.message : modnet_code_text(code), wait);
            if (mc_retry_sleep(wait, &meta_io)) { code = MODNET_E_CANCELLED; break; }
            net++;
        }
        if (code == MODNET_E_CANCELLED) {
            free(m);
            InterlockedExchange(&p->cancelled, 1);
            break;
        }
        if (code != MODNET_OK || !sh_cache_put_manifest(hash, m, mlen)) {
            if (code == MODNET_OK) code = MODNET_E_HASH;
            mc_logf("MODS: content: unit %.16s's manifest did not download (%s; HTTP %d)", hash,
                    r.message ? r.message : modnet_code_text(code), r.status);
            free(m);
            p->causes[ui] = code == MODNET_E_HASH ? SH_CACHE_ABSENT_UNREACHABLE : mc_net_cause(code, &r);
            continue;
        }
        free(m);
        mc_unit_free(&p->all_units[ui]);
        mc_unit_load(&p->all_units[ui], hash);
    }
    return 0;
}

/* Stage B2: deduplicated per-blob repair for any blob still missing after all masked archives finish. */
typedef struct mc_repair_blob {
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size;
    int cause;
} mc_repair_blob;

typedef struct mc_repair_pool {
    mc_repair_blob *items;
    size_t nitems;
    const modnet_io *outer;
    volatile LONG next;
    volatile LONG cancelled;
} mc_repair_pool;

static DWORD WINAPI mc_repair_worker(LPVOID context)
{
    mc_repair_pool *p = (mc_repair_pool *)context;
    modnet_io bio;
    memset(&bio, 0, sizeof bio);
    if (p->outer) bio.cancel = p->outer->cancel;
    for (;;) {
        LONG j = InterlockedIncrement(&p->next) - 1;
        char *src;
        int c;
        if (j < 0 || (size_t)j >= p->nitems || InterlockedCompareExchange(&p->cancelled, 0, 0)) break;
        mc_blob_claim(p->items[j].sha);
        src = mc_source_of(p->items[j].sha, p->items[j].size);
        c = src ? 0 : mc_fetch_blob(p->items[j].sha, p->items[j].size, &bio);
        mc_blob_unclaim(p->items[j].sha);
        free(src);
        if (c < 0) { InterlockedExchange(&p->cancelled, 1); break; }
        p->items[j].cause = c;
    }
    return 0;
}

/* The units, roots and identity of the noted row `chash` (released with mc_row_snapshot_units_free). 0 when no map
 * or prefab noted the row. */
static int mc_row_snapshot_units(const char *chash, mc_row *snapshot)
{
    size_t i;
    int known = 0;
    memset(snapshot, 0, sizeof *snapshot);
    AcquireSRWLockShared(&g_lock);
    {
        const mc_row *row = mc_row_find_locked(chash);
        if (row) {
            known = 1;
            snapshot->n = row->n;
            strcpy_s(snapshot->chash, sizeof snapshot->chash, row->chash);
            strcpy_s(snapshot->salt, sizeof snapshot->salt, row->salt);
            snapshot->units = row->n ? calloc(row->n, sizeof *snapshot->units) : NULL;
            snapshot->roots = row->n && row->roots ? (char **)calloc(row->n, sizeof *snapshot->roots) : NULL;
            for (i = 0; snapshot->units && i < row->n; i++) {
                strcpy_s(snapshot->units[i], sizeof snapshot->units[i], row->units[i]);
                if (snapshot->roots && row->roots[i]) snapshot->roots[i] = sh_text(row->roots[i]);
            }
        }
    }
    ReleaseSRWLockShared(&g_lock);
    if (known && snapshot->n && !snapshot->units) {
        mc_row_snapshot_units_free(snapshot);
        known = 0;
    }
    return known;
}

static void mc_row_snapshot_units_free(mc_row *snapshot)
{
    size_t i;
    if (!snapshot) return;
    if (snapshot->roots) {
        for (i = 0; i < snapshot->n; i++) free(snapshot->roots[i]);
        free(snapshot->roots);
    }
    free(snapshot->units);
    memset(snapshot, 0, sizeof *snapshot);
}

/* Tier 0B: discover locally installed built bundles matching `salt` (in mods\ and active workshop\ releases) and
 * cryptographically derive missing unit manifests via sh_unit_of_many. Only manifests whose SHA-256 matches
 * snapshot->units[ui] are persisted (via sh_cache_put_manifest without FlushFileBuffers); any mismatch cleanly leaves
 * state == -1 to fall through to Tier 1. */
typedef struct mc_salt_bundles {
    const char *salt;
    char **folders;
    sh_mb_bundle *bundles;
    size_t n, cap;
} mc_salt_bundles;

static int mc_salt_bundle_visit(const char *folder, void *context)
{
    mc_salt_bundles *sb = (mc_salt_bundles *)context;
    sh_mb_bundle b;
    size_t i;
    for (i = 0; i < sb->n; i++) if (!_stricmp(sb->folders[i], folder)) return 0;
    memset(&b, 0, sizeof b);
    if (sh_mb_load_folder(folder, &b) && b.validated && !_stricmp(b.id, sb->salt)) {
        if (sb->n == sb->cap) {
            size_t ncap = sb->cap ? sb->cap * 2 : 4;
            char **nf = (char **)realloc(sb->folders, ncap * sizeof *nf);
            sh_mb_bundle *nb;
            if (!nf) { sh_mb_free(&b); return 0; }
            sb->folders = nf;
            nb = (sh_mb_bundle *)realloc(sb->bundles, ncap * sizeof *nb);
            if (!nb) { sh_mb_free(&b); return 0; }
            sb->bundles = nb;
            sb->cap = ncap;
        }
        sb->folders[sb->n] = sh_text(folder);
        if (!sb->folders[sb->n]) { sh_mb_free(&b); return 0; }
        sb->bundles[sb->n] = b;
        sb->n++;
        return 0;
    }
    sh_mb_free(&b);
    return 0;
}

static void mc_tier0b_derive_local(const mc_row *snapshot, mc_unit *all_units, const modnet_io *io)
{
    mc_salt_bundles sb;
    sh_unit_env env;
    char *mods_root;
    size_t *miss_ui = NULL;
    const char **miss_roots = NULL;
    sh_unit *derived = NULL;
    size_t i, bi, nmiss = 0, derived_total = 0;
    if (!snapshot || !snapshot->n || !snapshot->roots || !snapshot->salt[0] ||
        !_stricmp(snapshot->salt, SH_MODMANIFEST_STOCK_SALT) || !_stricmp(snapshot->salt, SH_MODMANIFEST_PRODUCT))
        return;
    for (i = 0; i < snapshot->n; i++) if (all_units[i].state == -1 && snapshot->roots[i] && snapshot->roots[i][0]) nmiss++;
    if (!nmiss) return;
    mods_root = mc_mods_root();
    if (!mods_root) return;
    memset(&sb, 0, sizeof sb);
    sb.salt = snapshot->salt;
    mc_walk_mods(mods_root, 1, 0, mc_salt_bundle_visit, &sb);
    mc_walk_workshop_active(mods_root, mc_salt_bundle_visit, &sb);
    free(mods_root);
    if (!sb.n) return;
    AcquireSRWLockShared(&g_lock);
    env.game = g_unit_game_fn ? g_unit_game_fn : mc_unit_game_default;
    env.game_context = g_unit_game_fn ? g_unit_game_ctx : NULL;
    ReleaseSRWLockShared(&g_lock);
    miss_ui = (size_t *)malloc(snapshot->n * sizeof *miss_ui);
    miss_roots = (const char **)malloc(snapshot->n * sizeof *miss_roots);
    derived = (sh_unit *)malloc(snapshot->n * sizeof *derived);
    if (miss_ui && miss_roots && derived) {
        for (bi = 0; bi < sb.n && !mc_io_cancelled(io); bi++) {
            char *why = NULL;
            size_t j;
            nmiss = 0;
            for (i = 0; i < snapshot->n; i++) {
                if (all_units[i].state == -1 && snapshot->roots[i] && snapshot->roots[i][0]) {
                    miss_ui[nmiss] = i;
                    miss_roots[nmiss] = snapshot->roots[i];
                    nmiss++;
                }
            }
            if (!nmiss) break;
            memset(derived, 0, nmiss * sizeof *derived);
            if (sh_unit_of_many(&sb.bundles[bi], sb.folders[bi], miss_roots, nmiss, &env, derived, &why)) {
                for (j = 0; j < nmiss; j++) {
                    size_t ui = miss_ui[j];
                    if (!derived[j].absent_root && derived[j].manifest && derived[j].manifest_len > 0 &&
                        !strcmp(derived[j].hash, snapshot->units[ui]) &&
                        sh_cache_put_manifest(snapshot->units[ui], derived[j].manifest, derived[j].manifest_len)) {
                        mc_unit_free(&all_units[ui]);
                        mc_unit_load(&all_units[ui], snapshot->units[ui]);
                        derived_total++;
                    }
                    sh_unit_free(&derived[j]);
                }
            } else if (nmiss > 1) {
                /* One root's file on disk may have been edited since the last build: salvage clean roots individually. */
                for (j = 0; j < nmiss && !mc_io_cancelled(io); j++) {
                    size_t ui = miss_ui[j];
                    sh_unit one_u = {0};
                    char *one_why = NULL;
                    if (sh_unit_of(&sb.bundles[bi], sb.folders[bi], miss_roots[j], &env, &one_u, &one_why) &&
                        !one_u.absent_root && one_u.manifest && one_u.manifest_len > 0 &&
                        !strcmp(one_u.hash, snapshot->units[ui]) &&
                        sh_cache_put_manifest(snapshot->units[ui], one_u.manifest, one_u.manifest_len)) {
                        mc_unit_free(&all_units[ui]);
                        mc_unit_load(&all_units[ui], snapshot->units[ui]);
                        derived_total++;
                    }
                    sh_unit_free(&one_u);
                    free(one_why);
                }
            }
            free(why);
        }
    }
    if (derived_total)
        mc_logf("MODS: content: derived %zu/%zu unit manifest(s) locally for %s (0 network)",
                derived_total, snapshot->n, snapshot->salt);
    free(miss_ui);
    free((void *)miss_roots);
    free(derived);
    for (bi = 0; bi < sb.n; bi++) {
        free(sb.folders[bi]);
        sh_mb_free(&sb.bundles[bi]);
    }
    free(sb.folders);
    free(sb.bundles);
}

static void mc_unit_refresh_sources(mc_unit *u);

static int mc_units_need_recovery(const mc_unit *all_units, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (all_units[i].state == -1 || all_units[i].state == 0) return 1;
    return 0;
}

/* Extract any missing unit manifests (units/<uhash>.json) and missing file blobs (files/<sha> or files/<aa>/<sha>)
 * needed by `snapshot` from one portable rawmap or migrated companion .zip archive, verifying every SHA-256. */
static void mc_recover_from_zip(const char *zip_path, const mc_row *snapshot, mc_unit *all_units,
                                const modnet_io *io, size_t *out_manifests, size_t *out_blobs)
{
    sh_zip_reader zr;
    char *zcause = NULL;
    char entry[SH_MB_HASH_HEX + 32];
    size_t i, f;
    memset(&zr, 0, sizeof zr);
    if (!zip_path || !sh_zip_reader_open(&zr, zip_path, &zcause) || !sh_zip_reader_sort(&zr, &zcause)) {
        free(zcause);
        sh_zip_reader_close(&zr);
        return;
    }
    free(zcause);
    zcause = NULL;
    for (i = 0; i < snapshot->n && !mc_io_cancelled(io); i++) {
        long idx;
        size_t elen = 0;
        unsigned char *bytes;
        if (all_units[i].state != -1) continue;
        _snprintf_s(entry, sizeof entry, _TRUNCATE, "units/%s.json", snapshot->units[i]);
        idx = sh_zip_reader_find(&zr, entry);
        if (idx < 0 || !zr.e[idx].usize || zr.e[idx].usize > (64ull << 20)) continue;
        bytes = sh_zip_reader_read(&zr, idx, (size_t)zr.e[idx].usize, &elen, &zcause);
        free(zcause);
        zcause = NULL;
        if (!bytes) continue;
        if (sh_cache_put_manifest(snapshot->units[i], bytes, elen)) {
            mc_unit_free(&all_units[i]);
            mc_unit_load(&all_units[i], snapshot->units[i]);
            (*out_manifests)++;
        }
        free(bytes);
    }
    for (i = 0; i < snapshot->n && !mc_io_cancelled(io); i++) {
        if (all_units[i].state != 0) continue;
        for (f = 0; f < all_units[i].nfiles && !mc_io_cancelled(io); f++) {
            mc_file *mf = &all_units[i].files[f];
            long idx;
            size_t elen = 0;
            unsigned char *bytes;
            if (mf->source) continue;
            mf->source = mc_blob_sized_path(mf->sha, mf->size);
            if (mf->source) { mf->cached = 1; continue; }
            _snprintf_s(entry, sizeof entry, _TRUNCATE, "files/%s", mf->sha);
            idx = sh_zip_reader_find(&zr, entry);
            if (idx < 0) {
                _snprintf_s(entry, sizeof entry, _TRUNCATE, "files/%.2s/%s", mf->sha, mf->sha);
                idx = sh_zip_reader_find(&zr, entry);
            }
            if (idx < 0 || zr.e[idx].usize != mf->size || mf->size > (unsigned long long)((size_t)-1) - 1) continue;
            bytes = sh_zip_reader_read(&zr, idx, (size_t)mf->size, &elen, &zcause);
            free(zcause);
            zcause = NULL;
            if (!bytes) continue;
            if ((unsigned long long)elen == mf->size && mc_put_blob_bytes(mf->sha, mf->size, bytes, elen) == 1) {
                mf->source = mc_blob_sized_path(mf->sha, mf->size);
                mf->cached = mf->source != NULL;
                (*out_blobs)++;
            }
            free(bytes);
        }
        mc_unit_refresh_sources(&all_units[i]);
    }
    sh_zip_reader_close(&zr);
}

static void mc_recover_walk_zips(const char *dir, const char *skip_dir, const char *skip_mods, int depth,
                                 const mc_row *snapshot, mc_unit *all_units, const modnet_io *io,
                                 size_t *out_manifests, size_t *out_blobs)
{
    char *pat;
    wchar_t *wp;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    if (!dir || depth > 16 || mc_io_cancelled(io) || !mc_units_need_recovery(all_units, snapshot->n)) return;
    if ((skip_dir && !_stricmp(dir, skip_dir)) || (skip_mods && !_stricmp(dir, skip_mods))) return;
    if (!mc_dir_exists(dir)) return;
    pat = sh_textf("%s\\*", dir);
    wp = pat ? sh_mb_wpath(pat) : NULL;
    h = wp ? FindFirstFileW(wp, &fd) : INVALID_HANDLE_VALUE;
    free(wp);
    free(pat);
    while (h != INVALID_HANDLE_VALUE) {
        if (!mc_io_cancelled(io) && mc_units_need_recovery(all_units, snapshot->n) &&
            !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (fd.cFileName[0] != L'.') {
                    char *leaf = sh_mb_utf8(fd.cFileName);
                    char *sub = leaf ? sh_textf("%s\\%s", dir, leaf) : NULL;
                    if (sub) mc_recover_walk_zips(sub, skip_dir, skip_mods, depth + 1, snapshot, all_units, io,
                                                  out_manifests, out_blobs);
                    free(sub);
                    free(leaf);
                }
            } else {
                size_t wl = wcslen(fd.cFileName);
                if (wl > 4 && !_wcsicmp(fd.cFileName + wl - 4, L".zip")) {
                    char *leaf = sh_mb_utf8(fd.cFileName);
                    char *zpath = leaf ? sh_textf("%s\\%s", dir, leaf) : NULL;
                    if (zpath) mc_recover_from_zip(zpath, snapshot, all_units, io, out_manifests, out_blobs);
                    free(zpath);
                    free(leaf);
                }
            }
        }
        if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
    }
}

/* Tier 0C: self-heal missing unit manifests and blobs from migrated companion archives (rawmaps\Updated saves\*.zip)
 * and portable rawmap exports under the profile's user root before making any network requests. */
static void mc_tier0c_recover_archives(const mc_row *snapshot, mc_unit *all_units, const modnet_io *io)
{
    char *mods_root, *user_root, *updated, *rawmaps, *maps_dir, *root_zip;
    size_t got_m = 0, got_b = 0;
    if (!snapshot || !snapshot->n || !mc_units_need_recovery(all_units, snapshot->n)) return;
    mods_root = mc_mods_root();
    user_root = mc_user_root_from_mods(mods_root);
    if (!user_root) { free(mods_root); return; }
    updated = sh_textf("%s\\rawmaps\\Updated saves", user_root);
    rawmaps = sh_textf("%s\\rawmaps", user_root);
    maps_dir = sh_textf("%s\\maps", user_root);
    /* A locked legacy companion may still be waiting for relocation. */
    root_zip = sh_textf("%s\\rawmap.zip", user_root);
    mc_recover_walk_zips(updated, NULL, mods_root, 0, snapshot, all_units, io, &got_m, &got_b);
    mc_recover_walk_zips(rawmaps, updated, mods_root, 0, snapshot, all_units, io, &got_m, &got_b);
    mc_recover_walk_zips(maps_dir, NULL, mods_root, 0, snapshot, all_units, io, &got_m, &got_b);
    if (root_zip && !mc_io_cancelled(io) && mc_units_need_recovery(all_units, snapshot->n) && mc_exists(root_zip, NULL))
        mc_recover_from_zip(root_zip, snapshot, all_units, io, &got_m, &got_b);
    if (got_m || got_b)
        mc_logf("MODS: content: recovered %zu unit manifest(s) and %zu file(s) from local map archives for %s (0 network)",
                got_m, got_b, snapshot->salt);
    free(root_zip);
    free(maps_dir);
    free(rawmaps);
    free(updated);
    free(user_root);
    free(mods_root);
}

/* Balanced cross-unit blob assignment entry for Phase B. */
typedef struct mc_blob_carrier {
    size_t ui;
    size_t f;
} mc_blob_carrier;

typedef struct mc_unique_blob {
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size;
    mc_blob_carrier first;
    mc_blob_carrier *more;
    size_t ncarriers, more_cap;
} mc_unique_blob;

typedef struct mc_blob_map {
    size_t *slots;   /* 0 = empty, else index + 1 into items */
    size_t cap;
    mc_unique_blob *items;
    size_t n, items_cap;
} mc_blob_map;

static void mc_blob_map_free(mc_blob_map *m)
{
    size_t i;
    for (i = 0; i < m->n; i++) free(m->items[i].more);
    free(m->items);
    free(m->slots);
    memset(m, 0, sizeof *m);
}

static int mc_blob_map_add_carrier(mc_blob_map *m, const char *sha, unsigned long long size, size_t ui, size_t f)
{
    size_t mask, idx, k;
    if (!m->cap || (m->n + 1) * 10 >= m->cap * 7) {
        size_t ncap = m->cap ? m->cap * 2 : 256, i;
        size_t *nslots = (size_t *)calloc(ncap, sizeof *nslots);
        if (!nslots) return 0;
        mask = ncap - 1;
        for (i = 0; i < m->n; i++) {
            idx = mc_sha_hash(m->items[i].sha) & mask;
            while (nslots[idx]) idx = (idx + 1) & mask;
            nslots[idx] = i + 1;
        }
        free(m->slots);
        m->slots = nslots;
        m->cap = ncap;
    }
    mask = m->cap - 1;
    idx = mc_sha_hash(sha) & mask;
    while (m->slots[idx]) {
        mc_unique_blob *ub = &m->items[m->slots[idx] - 1];
        if (!memcmp(ub->sha, sha, SH_MB_HASH_HEX)) {
            if (ub->size != size) return 0;
            /* Duplicate SHA within the same unit: keep only its first file index in that unit. */
            if (ub->first.ui == ui) return 1;
            for (k = 0; k < ub->ncarriers - 1; k++) if (ub->more[k].ui == ui) return 1;
            if (ub->ncarriers - 1 == ub->more_cap) {
                size_t ncap = ub->more_cap ? ub->more_cap * 2 : 4;
                mc_blob_carrier *g = (mc_blob_carrier *)realloc(ub->more, ncap * sizeof *g);
                if (!g) return 0;
                ub->more = g;
                ub->more_cap = ncap;
            }
            ub->more[ub->ncarriers - 1].ui = ui;
            ub->more[ub->ncarriers - 1].f = f;
            ub->ncarriers++;
            return 1;
        }
        idx = (idx + 1) & mask;
    }
    if (m->n == m->items_cap) {
        size_t ncap = m->items_cap ? m->items_cap * 2 : 128;
        mc_unique_blob *g = (mc_unique_blob *)realloc(m->items, ncap * sizeof *g);
        if (!g) return 0;
        m->items = g;
        m->items_cap = ncap;
    }
    {
        mc_unique_blob *ub = &m->items[m->n];
        memset(ub, 0, sizeof *ub);
        memcpy(ub->sha, sha, SH_MB_HASH_HEX + 1);
        ub->size = size;
        ub->first.ui = ui;
        ub->first.f = f;
        ub->ncarriers = 1;
    }
    m->n++;
    m->slots[idx] = m->n;
    return 1;
}

static int mc_shared_blob_desc_cmp(const void *a, const void *b)
{
    const mc_unique_blob *x = *(const mc_unique_blob *const *)a;
    const mc_unique_blob *y = *(const mc_unique_blob *const *)b;
    if (x->size != y->size) return x->size > y->size ? -1 : 1;
    return strcmp(x->sha, y->sha);
}

/* Refresh missing file sources in `u` after Stage B1/B2 downloaded blobs into files\, avoiding a disk manifest reload. */
static void mc_unit_refresh_sources(mc_unit *u)
{
    size_t f, nmiss = 0;
    unsigned long long bmiss = 0;
    if (!u || u->state != 0) return;
    for (f = 0; f < u->nfiles; f++) {
        mc_file *mf = &u->files[f];
        if (!mf->source && !mc_file_resolve(mf)) {
            nmiss++;
            bmiss += mf->size;
        }
    }
    u->nmissing = nmiss;
    u->bytes_missing = bmiss;
    if (nmiss == 0) u->state = 1;
}

/* A Workshop release is materialized from physical cache files only. A local build can supply
 * bytes without a download, but never becomes a hardlink target for a release. */
static int mc_verify_cached(void *context, size_t i, const modnet_io *io)
{
    mc_file *f = &((mc_unit *)context)->files[i];
    (void)io;
    if (f->source && f->cached) {
        if (sh_mb_is_verified(f->source, f->size, f->sha)) return MODNET_OK;
        free(f->source);
        f->source = mc_blob_verified_path(f->sha, f->size);
    }
    return MODNET_OK;
}

static int mc_physical_unit(mc_unit *u, sh_cache_fetch_stats *st, const modnet_io *io)
{
    if (u->state < 0) return MODNET_OK;
    if (!mc_product_ok(u)) { u->state = -2; return MODNET_OK; }
    if (!mc_game_ok(u)) { u->cause = SH_CACHE_ABSENT_GAME; return MODNET_OK; }
    int code = sh_transfer_parallel(u->nfiles, mc_verify_cached, u, io);
    if (code) return code;
    u->state = 1;
    for (size_t i = 0; i < u->nfiles; i++) {
        mc_file *f = &u->files[i];
        if (mc_io_cancelled(io)) return MODNET_E_CANCELLED;
        if ((!f->cached && f->source) || (f->cached && !f->source)) {
            free(f->source);
            f->source = NULL;
            if (mc_import_local(f)) {
                f->source = mc_blob_sized_path(f->sha, f->size);
                if (st) st->imported++;
            }
        }
        if (!f->source) u->state = 0;
    }
    return MODNET_OK;
}

static int mc_receive_ranges(const mpj *plan, mc_blob_map *missing, const modnet_io *io, sh_cache_fetch_stats *st)
{
    static volatile LONG sequence;
    if (!missing->n) return MODNET_OK;
    sh_transfer_file *files = calloc(missing->n, sizeof *files);
    char *dir = mc_path("partial");
    int code = MODNET_E_LOCAL;
    if (!files || !dir || !mc_mkdirs(dir)) goto done;
    if (st) { st->lacking = missing->n; st->ranges = 1; }
    for (size_t i = 0; i < missing->n; i++) {
        files[i].sha = missing->items[i].sha;
        files[i].size = missing->items[i].size;
        files[i].stage = sh_textf("%s\\%s.%lu.%ld.range", dir, files[i].sha, GetCurrentProcessId(),
                                  InterlockedIncrement(&sequence));
        if (!files[i].stage) { code = MODNET_E_NOMEM; goto done; }
    }
    code = sh_transfer_get(plan, files, missing->n, io);
    for (size_t i = 0; i < missing->n; i++) {
        sh_transfer_file *file = &files[i];
        if (!file->ready) continue;
        AcquireSRWLockShared(&g_disk);
        int ok = mc_put_blob_locked(file->stage, file->sha, file->size);
        ReleaseSRWLockShared(&g_disk);
        if (ok && st) { st->fetched++; st->bytes += file->size; }
        if (ok) { free(file->stage); file->stage = NULL; }
        else if (!code) code = MODNET_E_LOCAL;
    }
done:
    for (size_t i = 0; files && i < missing->n; i++) if (files[i].stage) {
        mc_delete(files[i].stage);
        free(files[i].stage);
    }
    free(files);
    free(dir);
    return code;
}

/* The same batch serves Workshop, map play and the lobby. Only manifests requested by hash and
 * accepted by the ordinary cache parser can add a target. Range metadata supplies no local paths.
 * MODNET_E_NOT_FOUND is reserved for a legacy store that lacks the plan route. */
static int mc_batch_fetch(mc_unit *units, size_t n, int *causes, const unsigned char *stock, int physical,
                          const modnet_io *io, sh_cache_fetch_stats *st)
{
    const char **ask = calloc(n, sizeof *ask), **exclude = NULL;
    size_t count = 0, known = 0;
    mc_sha_set requested = {0}, cached = {0};
    mc_blob_map missing = {0};
    mpj *plan = NULL;
    int code = MODNET_OK, offline = 0;
    if (!ask) return MODNET_E_NOMEM;
    for (size_t i = 0; i < n; i++) {
        mc_unit *u = units + i;
        if (physical && (code = mc_physical_unit(u, st, io)) != MODNET_OK) goto done;
        if (u->cause) causes[i] = u->cause;
        if (u->state == -2) causes[i] = SH_CACHE_ABSENT_NEWER;
        if (causes[i] || u->state == 1) continue;
        int add = mc_sha_set_add(&requested, u->hash);
        if (add < 0) { code = MODNET_E_NOMEM; goto done; }
        if (add) ask[count++] = u->hash;
        for (size_t k = 0; k < u->nfiles; k++) {
            mc_file *f = &u->files[k];
            if (f->source && mc_sha_set_add(&cached, f->sha) < 0) { code = MODNET_E_NOMEM; goto done; }
        }
    }
    if (!count) goto done;
    if (cached.n && !(exclude = calloc(cached.n, sizeof *exclude))) { code = MODNET_E_NOMEM; goto done; }
    for (size_t i = 0; i < cached.cap; i++) if (*cached.slots[i]) exclude[known++] = cached.slots[i];
    code = sh_transfer_query(ask, count, exclude, known, io, &plan, &offline);
    if (code) goto done;
    const mpj *rows = mpj_get(plan, "units");
    if (!rows || rows->type != MPJ_ARR || (size_t)rows->n != count) { code = MODNET_E_PROTOCOL; goto done; }
    for (size_t i = 0; i < n; i++) {
        mc_unit *u = units + i;
        if (causes[i] || u->state == 1) continue;
        const mpj *row = NULL;
        for (int j = 0; j < rows->n; j++) {
            if (mpj_str_is(mpj_get(rows->items[j], "hash"), u->hash)) { row = rows->items[j]; break; }
        }
        const mpj *state = mpj_get(row, "state"), *m = mpj_get(row, "manifest");
        if (mpj_str_is(state, "removed")) { causes[i] = SH_CACHE_ABSENT_REMOVED; continue; }
        if (mpj_str_is(state, "missing")) { causes[i] = SH_CACHE_ABSENT_NOT_IN_STORE; continue; }
        if (!mpj_str_is(state, "held") || !m || m->type != MPJ_STR) { code = MODNET_E_PROTOCOL; goto done; }
        if (u->state < 0) {
            char hash[65];
            memcpy(hash, u->hash, sizeof hash);
            char digest[65];
            sh_mb_sha256_hex(m->text, m->len, digest);
            if (strcmp(digest, hash)) { code = MODNET_E_HASH; goto done; }
            if (!sh_cache_put_manifest(hash, m->text, m->len)) { code = MODNET_E_LOCAL; goto done; }
            mc_unit_free(u);
            mc_unit_load(u, hash);
            if (st) st->manifest = 1;
            if (physical && (code = mc_physical_unit(u, st, io)) != MODNET_OK) goto done;
        }
        if (u->cause) causes[i] = u->cause;
        else if (u->state == -2 || !mc_product_ok(u) || (stock && stock[i] &&
            (!u->kind || strcmp(u->kind, "stock") || !u->root || !*u->root || u->nfiles))) {
            u->state = -2;
            causes[i] = SH_CACHE_ABSENT_NEWER;
        } else if (u->state < 0) causes[i] = SH_CACHE_ABSENT_UNREACHABLE;
        else if (!physical && !mc_game_ok(u)) causes[i] = SH_CACHE_ABSENT_GAME;
        if (causes[i]) continue;
        for (size_t f = 0; f < u->nfiles; f++) {
            mc_file *file = &u->files[f];
            if (!file->source && !mc_blob_map_add_carrier(&missing, file->sha, file->size, i, f)) {
                code = MODNET_E_NOMEM;
                goto done;
            }
        }
    }
    code = mc_receive_ranges(plan, &missing, io, st);
    if (code == MODNET_E_NOT_FOUND) code = MODNET_E_UNAVAILABLE;
done:
    mc_sha_set_free(&requested);
    mc_sha_set_free(&cached);
    mc_blob_map_free(&missing);
    mpj_free(plan);
    free(ask);
    free(exclude);
    if (code && code != MODNET_E_NOT_FOUND && code != MODNET_E_NOMEM && code != MODNET_E_CANCELLED) {
        int cause = offline ? SH_CACHE_ABSENT_OFFLINE : code == MODNET_E_LOCAL ? SH_CACHE_ABSENT_DISK : sh_cache_net_cause(code);
        mc_logf("MODS: content: the transfer failed (%s)", modnet_code_text(code));
        for (size_t i = 0; i < n; i++) if (!causes[i] && units[i].state != 1) causes[i] = cause;
        code = MODNET_OK;
    }
    return code;
}

int sh_cache_fetch_units(const char *const *hashes, size_t n, const modnet_io *io, sh_cache_fetch_stats *st)
{
    int cause = 0;
    if (st) memset(st, 0, sizeof *st);
    if (!n) return 0;
    for (size_t i = 0; i < n; i++) if (!hashes || !mc_hex64(hashes[i])) return SH_CACHE_ABSENT_NOT_IN_STORE;
    mc_unit *units = calloc(n, sizeof *units);
    int *causes = calloc(n, sizeof *causes);
    if (!units || !causes) { free(units); free(causes); return SH_CACHE_ABSENT_DISK; }
    for (size_t i = 0; i < n; i++) {
        sh_cache_hold_unit(hashes[i]);
        mc_unit_load(units + i, hashes[i]);
    }
    int code = mc_batch_fetch(units, n, causes, NULL, 1, io, st);
    if (code == MODNET_E_NOT_FOUND) {
        for (size_t i = 0; i < n && !cause; i++) {
            sh_cache_fetch_stats s;
            cause = mc_legacy_fetch(hashes[i], io, &s);
            if (st) {
                st->manifest |= s.manifest; st->archive |= s.archive;
                st->fetched += s.fetched; st->bytes += s.bytes;
                st->lacking += s.lacking; st->imported += s.imported;
            }
        }
    } else if (code) cause = code == MODNET_E_CANCELLED ? -1 : SH_CACHE_ABSENT_DISK;
    for (size_t i = 0; i < n; i++) {
        if (!cause) cause = causes[i];
        mc_unit_free(units + i);
        sh_cache_release_unit(hashes[i]);
    }
    free(units);
    free(causes);
    return cause;
}

int sh_cache_fetch_unit(const char *hash, const modnet_io *io, sh_cache_fetch_stats *st)
{
    return sh_cache_fetch_units(&hash, 1, io, st);
}


/* The one fetch, for a map's row and a prefab's:
 *   0. Tier 0B (Offline Local Cryptographic Derivation): derive missing unit manifests from locally installed built
 *      bundles matching snapshot->salt (mods\ + active workshop\ releases) via sh_unit_of_many; 0 network calls when
 *      unchanged local/Workshop content satisfies the row.
 *   1. Tier 1 (1-RTT Manifest Check): fetch any remaining missing manifests (state == -1) via batch
 *      POST /mods/units/manifests (falling back to 6-way parallel modnet_get_unit_manifest), with no redundant
 *      POST /mods/units preflight.
 *   2. Phase B (Balanced global cross-unit blob dedup + 4-way large-unit split): assign exclusive blobs first, then
 *      LPT-balance shared blobs across carrying units, split any >32 MiB & >16-file unit into 4 disjoint ?want=
 *      sub-masks, and download across 6 parallel threads (Stage B1) + deduplicated per-blob repair (Stage B2).
 *   3. Reuse loaded mc_unit array directly into mc_compose_with_units (1 manifest load per unit instead of 3). */
static int mc_fetch_row(const mc_row *snapshot, const modnet_io *io, int *causes, mc_unit **out_units, int legacy)
{
    const char **need_hashes = NULL;
    size_t *need_ui = NULL, nneed_m = 0, ntodo = 0;
    int code = MODNET_OK, stock;
    size_t i, k;
    mc_unit *all_units = NULL;
    unsigned char **masks = NULL;
    size_t *mask_lens = NULL, *assigned_count = NULL;
    unsigned long long *assigned_bytes = NULL, total_missing_bytes = 0, par_thresh;
    mc_blob_map bmap = {0};
    const mc_unique_blob **shared = NULL;
    size_t nshared = 0;
    mc_fetch_work_item *work = NULL;
    size_t nwork = 0, work_cap = 0;
    mc_repair_blob *repairs = NULL;
    size_t nrepairs = 0, repairs_cap = 0;
    modnet_io meta_io;

    if (out_units) *out_units = NULL;
    if (!snapshot->n) return MODNET_OK;
    memset(&meta_io, 0, sizeof meta_io);
    if (io) meta_io.cancel = io->cancel;
    for (i = 0; i < snapshot->n; i++) sh_cache_hold_unit(snapshot->units[i]);
    all_units = (mc_unit *)calloc(snapshot->n, sizeof *all_units);
    if (!all_units) { code = MODNET_E_NOMEM; goto done; }
    for (i = 0; i < snapshot->n; i++) {
        mc_load_row_unit(&all_units[i], snapshot, i);
        if (all_units[i].state != 1) ntodo++;
    }
    if (!ntodo) goto handoff;

    /* ---- Tier 0B: offline local cryptographic derivation (0 HTTP calls for local mods & unchanged Workshop) ---- */
    mc_tier0b_derive_local(snapshot, all_units, io);
    if (mc_io_cancelled(io)) { code = MODNET_E_CANCELLED; goto done; }
    mc_tier0c_recover_archives(snapshot, all_units, io);
    if (mc_io_cancelled(io)) { code = MODNET_E_CANCELLED; goto done; }

    ntodo = 0;
    for (i = 0; i < snapshot->n; i++) if (all_units[i].state != 1) ntodo++;
    if (!ntodo) goto handoff;

    if (!legacy) {
        unsigned char *is_stock = calloc(snapshot->n, sizeof *is_stock);
        if (!is_stock) { code = MODNET_E_NOMEM; goto done; }
        if (!strcmp(snapshot->salt, SH_MODMANIFEST_STOCK_SALT)) memset(is_stock, 1, snapshot->n);
        code = mc_batch_fetch(all_units, snapshot->n, causes, is_stock, 0, io, NULL);
        free(is_stock);
        if (code == MODNET_OK) goto handoff;
        if (code != MODNET_E_NOT_FOUND) goto done;
        code = MODNET_OK;
    }

    /* ---- Tier 1 / Phase A: 1-RTT manifest-first fetch (no redundant POST /mods/units preflight) ---- */
    need_ui = (size_t *)calloc(snapshot->n, sizeof *need_ui);
    need_hashes = (const char **)calloc(snapshot->n, sizeof *need_hashes);
    if (!need_ui || !need_hashes) { code = MODNET_E_NOMEM; goto done; }
    for (i = 0; i < snapshot->n; i++) {
        if (all_units[i].state == -1) {
            need_ui[nneed_m] = i;
            need_hashes[nneed_m] = snapshot->units[i];
            nneed_m++;
        }
    }
    if (nneed_m) {
        modnet_unit_manifest *batch_out = (modnet_unit_manifest *)calloc(nneed_m, sizeof *batch_out);
        modnet_result mr;
        int mcode = MODNET_E_NOMEM, mnet = 0, fallback = 0;
        if (!batch_out) { code = MODNET_E_NOMEM; goto done; }
        for (;;) {
            int wait;
            mcode = modnet_get_unit_manifests(need_hashes, nneed_m, batch_out, &meta_io, &mr);
            if (mcode == MODNET_OK || mcode == MODNET_E_NOT_FOUND || mcode == MODNET_E_CANCELLED) break;
            if ((wait = sh_cache_net_retry_ms(mcode, mnet)) < 0) break;
            mc_logf("MODS: content: batch manifest fetch stopped (%s); tried again in %d ms",
                    mr.message ? mr.message : modnet_code_text(mcode), wait);
            if (mc_retry_sleep(wait, &meta_io)) { mcode = MODNET_E_CANCELLED; break; }
            mnet++;
        }
        if (mcode == MODNET_E_CANCELLED) {
            modnet_unit_manifests_free(batch_out, nneed_m);
            free(batch_out);
            code = MODNET_E_CANCELLED;
            goto done;
        }
        if (mcode == MODNET_OK) {
            for (k = 0; k < nneed_m; k++) {
                size_t ui = need_ui[k];
                const char *hash = snapshot->units[ui];
                if (batch_out[k].state == MODNET_UNIT_REMOVED) {
                    causes[ui] = SH_CACHE_ABSENT_REMOVED;
                } else if (batch_out[k].state == MODNET_UNIT_MISSING) {
                    causes[ui] = SH_CACHE_ABSENT_NOT_IN_STORE;
                } else if (batch_out[k].state == MODNET_UNIT_HELD && batch_out[k].bytes) {
                    if (!sh_cache_put_manifest(hash, batch_out[k].bytes, batch_out[k].len)) {
                        causes[ui] = SH_CACHE_ABSENT_DISK;
                    } else {
                        mc_unit_free(&all_units[ui]);
                        mc_unit_load(&all_units[ui], hash);
                    }
                } else {
                    causes[ui] = SH_CACHE_ABSENT_UNREACHABLE;
                }
            }
        } else if (mcode == MODNET_E_NOT_FOUND || mcode == MODNET_E_HASH || mcode == MODNET_E_PROTOCOL) {
            /* Older Worker without POST /mods/units/manifests (404/405/501) or malformed/mismatched batch:
             * fall back cleanly to 6-way parallel per-unit modnet_get_unit_manifest. */
            fallback = 1;
        } else {
            int cause = mc_net_cause(mcode, &mr);
            mc_logf("MODS: content: batch manifest fetch failed (%s; HTTP %d)",
                    mr.message ? mr.message : modnet_code_text(mcode), mr.status);
            for (k = 0; k < nneed_m; k++) causes[need_ui[k]] = cause;
        }
        modnet_unit_manifests_free(batch_out, nneed_m);
        free(batch_out);

        if (fallback) {
            mc_manifest_pool mp;
            HANDLE threads[MC_FETCH_AT_ONCE];
            DWORD started = 0, t;
            memset(&mp, 0, sizeof mp);
            mp.units = (const char (*)[SH_MB_HASH_HEX + 1])snapshot->units;
            mp.need_ui = need_ui;
            mp.nneed_m = nneed_m;
            mp.all_units = all_units;
            mp.causes = causes;
            mp.outer = io;
            for (t = 0; t < MC_FETCH_AT_ONCE && t < nneed_m; t++) {
                threads[started] = CreateThread(NULL, 0, mc_manifest_worker, &mp, 0, NULL);
                if (threads[started]) started++;
            }
            if (!started) (void)mc_manifest_worker(&mp);
            else WaitForMultipleObjects(started, threads, TRUE, INFINITE);
            for (t = 0; t < started; t++) CloseHandle(threads[t]);
            if (mp.cancelled) { code = MODNET_E_CANCELLED; goto done; }
        }
    }

    /* Validate every incomplete unit's manifest identically to sh_cache_fetch_unit before downloading payload bytes. */
    stock = !strcmp(snapshot->salt, SH_MODMANIFEST_STOCK_SALT);
    for (i = 0; i < snapshot->n; i++) {
        if (stock && all_units[i].state >= 0 && (!all_units[i].kind || strcmp(all_units[i].kind, "stock") ||
            !all_units[i].root || !*all_units[i].root || all_units[i].nfiles)) {
            all_units[i].state = -2;
            causes[i] = SH_CACHE_ABSENT_NEWER;
        }
        if (causes[i] || all_units[i].state == 1) continue;
        if (all_units[i].state == -2 || (all_units[i].state >= 0 && !mc_product_ok(&all_units[i]))) {
            causes[i] = SH_CACHE_ABSENT_NEWER;
            continue;
        }
        if (all_units[i].state < 0) {
            causes[i] = SH_CACHE_ABSENT_UNREACHABLE;
            continue;
        }
        if ((stock || all_units[i].state == 0) && !mc_game_ok(&all_units[i])) {
            causes[i] = SH_CACHE_ABSENT_GAME;
            continue;
        }
    }

    /* ---- Phase B: balanced global cross-unit blob deduplication across all incomplete units ---- */
    for (i = 0; i < snapshot->n; i++) {
        size_t f;
        if (causes[i] || all_units[i].state != 0) continue;
        for (f = 0; f < all_units[i].nfiles; f++) {
            if (all_units[i].files[f].source) continue;
            if (!mc_blob_map_add_carrier(&bmap, all_units[i].files[f].sha, all_units[i].files[f].size, i, f)) {
                code = MODNET_E_NOMEM;
                goto done;
            }
        }
    }

    if (bmap.n == 0) {
        mc_logf("MODS: content: %zu unit(s) ready from local cache (0 missing bytes)", snapshot->n);
        goto handoff;
    }

    masks = (unsigned char **)calloc(snapshot->n, sizeof *masks);
    mask_lens = (size_t *)calloc(snapshot->n, sizeof *mask_lens);
    assigned_count = (size_t *)calloc(snapshot->n, sizeof *assigned_count);
    assigned_bytes = (unsigned long long *)calloc(snapshot->n, sizeof *assigned_bytes);
    if (!masks || !mask_lens || !assigned_count || !assigned_bytes) { code = MODNET_E_NOMEM; goto done; }

    /* Pass 1: assign exclusive blobs (carried by 1 unit) directly; collect shared blobs for LPT balancing. */
    for (k = 0; k < bmap.n; k++) {
        const mc_unique_blob *ub = &bmap.items[k];
        total_missing_bytes += ub->size;
        if (ub->ncarriers == 1) {
            size_t ui = ub->first.ui, f = ub->first.f;
            if (!masks[ui]) {
                mask_lens[ui] = (all_units[ui].nfiles + 7) / 8;
                masks[ui] = (unsigned char *)calloc(mask_lens[ui], 1);
                if (!masks[ui]) { code = MODNET_E_NOMEM; goto done; }
            }
            masks[ui][f >> 3] |= (unsigned char)(1u << (f & 7));
            assigned_count[ui]++;
            assigned_bytes[ui] += ub->size;
        } else {
            nshared++;
        }
    }
    if (nshared) {
        size_t s = 0;
        shared = (const mc_unique_blob **)malloc(nshared * sizeof *shared);
        if (!shared) { code = MODNET_E_NOMEM; goto done; }
        for (k = 0; k < bmap.n; k++) if (bmap.items[k].ncarriers > 1) shared[s++] = &bmap.items[k];
        qsort((void *)shared, nshared, sizeof *shared, mc_shared_blob_desc_cmp);
        for (s = 0; s < nshared; s++) {
            const mc_unique_blob *ub = shared[s];
            size_t best_ui = ub->first.ui, best_f = ub->first.f, c;
            for (c = 0; c < ub->ncarriers - 1; c++) {
                size_t cui = ub->more[c].ui;
                if (assigned_bytes[cui] < assigned_bytes[best_ui] ||
                    (assigned_bytes[cui] == assigned_bytes[best_ui] && assigned_count[cui] < assigned_count[best_ui])) {
                    best_ui = cui;
                    best_f = ub->more[c].f;
                }
            }
            if (!masks[best_ui]) {
                mask_lens[best_ui] = (all_units[best_ui].nfiles + 7) / 8;
                masks[best_ui] = (unsigned char *)calloc(mask_lens[best_ui], 1);
                if (!masks[best_ui]) { code = MODNET_E_NOMEM; goto done; }
            }
            masks[best_ui][best_f >> 3] |= (unsigned char)(1u << (best_f & 7));
            assigned_count[best_ui]++;
            assigned_bytes[best_ui] += ub->size;
        }
    }

    par_thresh = mc_parallel_archive_min_bytes();
    for (i = 0; i < snapshot->n; i++) {
        unsigned char *m;
        if (!assigned_count[i]) continue;
        m = masks[i];
        masks[i] = NULL;   /* ownership transfers to mc_append_unit_work */
        if (!mc_append_unit_work(&work, &nwork, &work_cap, i, &all_units[i], snapshot->units[i], m, mask_lens[i],
                                 assigned_count[i], assigned_bytes[i], par_thresh)) {
            code = MODNET_E_NOMEM;
            goto done;
        }
    }

    /* ---- Stage B1 + Phase C: 6-way parallel masked archive fetch with monotonic row-wide progress ---- */
    {
        mc_fetch_pool pool;
        HANDLE threads[MC_FETCH_AT_ONCE];
        DWORD started = 0, t;
        memset(&pool, 0, sizeof pool);
        pool.work_done = (unsigned long long *)calloc(nwork, sizeof *pool.work_done);
        if (!pool.work_done) { code = MODNET_E_NOMEM; goto done; }
        pool.work = work;
        pool.nwork = nwork;
        pool.causes = causes;
        pool.outer = io;
        pool.total_bytes = total_missing_bytes;
        pool.base_done = 0;
        pool.report_total = total_missing_bytes;
        InitializeCriticalSection(&pool.lock);
        if (io && io->progress && total_missing_bytes)
            io->progress(io->context, 0, total_missing_bytes);
        for (t = 0; t < MC_FETCH_AT_ONCE && t < nwork; t++) {
            threads[started] = CreateThread(NULL, 0, mc_fetch_worker, &pool, 0, NULL);
            if (threads[started]) started++;
        }
        if (!started) (void)mc_fetch_worker(&pool);
        else WaitForMultipleObjects(started, threads, TRUE, INFINITE);
        for (t = 0; t < started; t++) CloseHandle(threads[t]);
        DeleteCriticalSection(&pool.lock);
        free(pool.work_done);
        if (pool.cancelled) { code = MODNET_E_CANCELLED; goto done; }
    }

    /* ---- Stage B2: deduplicated per-blob repair for any file still missing after masked archives finish ---- */
    {
        mc_sha_set repair_set = {0};
        for (i = 0; i < snapshot->n; i++) {
            size_t f;
            if (causes[i] || all_units[i].state != 0) continue;
            for (f = 0; f < all_units[i].nfiles; f++) {
                int added;
                if (all_units[i].files[f].source) continue;
                if (mc_file_resolve(&all_units[i].files[f])) continue;
                added = mc_sha_set_add(&repair_set, all_units[i].files[f].sha);
                if (added < 0) { mc_sha_set_free(&repair_set); code = MODNET_E_NOMEM; goto done; }
                if (!added) continue;
                if (nrepairs == repairs_cap) {
                    size_t ncap = repairs_cap ? repairs_cap * 2 : 32;
                    mc_repair_blob *g = (mc_repair_blob *)realloc(repairs, ncap * sizeof *g);
                    if (!g) { mc_sha_set_free(&repair_set); code = MODNET_E_NOMEM; goto done; }
                    repairs = g;
                    repairs_cap = ncap;
                }
                strcpy_s(repairs[nrepairs].sha, sizeof repairs[nrepairs].sha, all_units[i].files[f].sha);
                repairs[nrepairs].size = all_units[i].files[f].size;
                repairs[nrepairs].cause = 0;
                nrepairs++;
            }
        }
        mc_sha_set_free(&repair_set);
    }
    if (nrepairs) {
        mc_repair_pool rp;
        HANDLE threads[MC_FETCH_AT_ONCE];
        DWORD started = 0, t;
        memset(&rp, 0, sizeof rp);
        rp.items = repairs;
        rp.nitems = nrepairs;
        rp.outer = io;
        for (t = 0; t < MC_FETCH_AT_ONCE && t < nrepairs; t++) {
            threads[started] = CreateThread(NULL, 0, mc_repair_worker, &rp, 0, NULL);
            if (threads[started]) started++;
        }
        if (!started) (void)mc_repair_worker(&rp);
        else WaitForMultipleObjects(started, threads, TRUE, INFINITE);
        for (t = 0; t < started; t++) CloseHandle(threads[t]);
        if (rp.cancelled) { code = MODNET_E_CANCELLED; goto done; }
        /* Propagate any failed repair cause to every unit that still lacks that blob. */
        for (i = 0; i < snapshot->n; i++) {
            size_t f, j;
            if (causes[i] || all_units[i].state != 0) continue;
            for (f = 0; f < all_units[i].nfiles; f++) {
                if (all_units[i].files[f].source) continue;
                if (mc_file_resolve(&all_units[i].files[f])) continue;
                causes[i] = SH_CACHE_ABSENT_UNREACHABLE;
                for (j = 0; j < nrepairs; j++) {
                    if (!strcmp(repairs[j].sha, all_units[i].files[f].sha) && repairs[j].cause) {
                        causes[i] = repairs[j].cause;
                        break;
                    }
                }
                break;
            }
        }
    }

handoff:
    for (i = 0; i < snapshot->n; i++) if (!causes[i]) mc_unit_refresh_sources(&all_units[i]);
    if (out_units && code == MODNET_OK) {
        *out_units = all_units;
        all_units = NULL;
    }

done:
    mc_blob_map_free(&bmap);
    free((void *)shared);
    free(repairs);
    for (k = 0; k < nwork; k++) free(work[k].mask);
    free(work);
    if (masks) for (i = 0; i < snapshot->n; i++) free(masks[i]);
    free(masks);
    free(mask_lens);
    free(assigned_count);
    free(assigned_bytes);
    if (all_units) {
        for (i = 0; i < snapshot->n; i++) mc_unit_free(&all_units[i]);
        free(all_units);
    }
    free(need_ui);
    free((void *)need_hashes);
    for (i = 0; i < snapshot->n; i++) sh_cache_release_unit(snapshot->units[i]);
    return code;
}

static int mc_prepare_one(const char *chash, const modnet_io *io, int legacy)
{
    mc_row snapshot;
    mc_unit *preloaded = NULL;
    size_t preloaded_n = 0;
    int *causes = NULL;
    int code = MODNET_OK, ok;
    char *why = NULL;

    if (!mc_row_snapshot_units(chash, &snapshot)) return -1;
    preloaded_n = snapshot.n;
    /* Fetch checks every source once and hands the inspected units to compose, even on a warm hit. */
    causes = snapshot.n ? (int *)calloc(snapshot.n, sizeof *causes) : NULL;
    if (snapshot.n && !causes) { code = MODNET_E_NOMEM; goto done; }
    if ((code = mc_fetch_row(&snapshot, io, causes, &preloaded, legacy)) != MODNET_OK) goto done;
    ok = mc_compose_with_units(chash, causes, SH_CACHE_ABSENT_UNREACHABLE, &why, NULL, MC_LOAD, &preloaded, preloaded_n);
    if (!ok) { mc_logf("MODS: content: the map's row could not be composed: %s", why ? why : "?"); code = -1; }
done:
    if (preloaded) {
        size_t i;
        for (i = 0; i < preloaded_n; i++) mc_unit_free(&preloaded[i]);
        free(preloaded);
    }
    free(why);
    free(causes);
    mc_row_snapshot_units_free(&snapshot);
    return code;
}

int sh_cache_prepare(const char *chash, const modnet_io *io)
{
    return mc_prepare_one(chash, io, 0);
}

/* The map can span several mods. Derive local sources per mod, then deduplicate all
 * remaining units and ranges across mod boundaries. Keep the snapshots pinned until
 * composition so a concurrent sweep cannot strand a successful fetch. */
int sh_cache_prepare_rows(const char (*hashes)[65], size_t count, const modnet_io *io)
{
    if (!count) return MODNET_OK;
    if (count == 1) return sh_cache_prepare(*hashes, io);
    mc_row *rows = calloc(count, sizeof *rows);
    mc_unit *units = NULL;
    unsigned char *stock = NULL;
    int *causes = NULL, code = MODNET_E_NOMEM;
    size_t total = 0, offset = 0;
    if (!rows) return code;
    for (size_t j = 0; j < count; j++) {
        mc_row *r = &rows[j];
        if (!mc_row_snapshot_units(hashes[j], r)) continue;
        for (size_t i = 0; i < r->n; i++) sh_cache_hold_unit(r->units[i]);
        if (r->n > SIZE_MAX - total) goto done;
        total += r->n;
    }
    if (!total) { code = MODNET_OK; goto done; }
    if (!(units = calloc(total, sizeof *units)) || !(stock = calloc(total, sizeof *stock)) ||
        !(causes = calloc(total, sizeof *causes))) goto done;
    for (size_t j = 0; j < count; j++) {
        mc_row *r = &rows[j];
        int needs = 0;
        if (!r->n) continue;
        if (!strcmp(r->salt, SH_MODMANIFEST_STOCK_SALT)) memset(stock + offset, 1, r->n);
        for (size_t i = 0; i < r->n; i++) {
            mc_load_row_unit(units + offset + i, r, i);
            if (units[offset + i].state != 1) needs = 1;
        }
        if (needs) {
            mc_tier0b_derive_local(r, units + offset, io);
            if (mc_io_cancelled(io)) { code = MODNET_E_CANCELLED; goto done; }
            mc_tier0c_recover_archives(r, units + offset, io);
            if (mc_io_cancelled(io)) { code = MODNET_E_CANCELLED; goto done; }
        }
        offset += r->n;
    }
    code = mc_batch_fetch(units, total, causes, stock, 0, io, NULL);
    if (code == MODNET_E_NOT_FOUND) {
        code = MODNET_OK;
        for (size_t j = 0; j < count; j++) {
            int rc = mc_prepare_one(hashes[j], io, 1);
            if (rc == MODNET_E_CANCELLED || rc == MODNET_E_NOMEM) { code = rc; break; }
        }
        goto done;
    }
    if (code) goto done;
    offset = 0;
    for (size_t j = 0; j < count; j++) {
        size_t n = rows[j].n;
        char *why = NULL;
        if (!n) continue;
        mc_unit *owned = calloc(n, sizeof *owned);
        if (!owned) { code = MODNET_E_NOMEM; goto done; }
        memcpy(owned, units + offset, n * sizeof *owned);
        memset(units + offset, 0, n * sizeof *owned);
        for (size_t i = 0; i < n; i++) if (!causes[offset + i]) mc_unit_refresh_sources(owned + i);
        if (!mc_compose_with_units(hashes[j], causes + offset, SH_CACHE_ABSENT_UNREACHABLE, &why, NULL,
                                   MC_LOAD, &owned, n))
            mc_logf("MODS: content: the map's row could not be composed: %s", why ? why : "?");
        for (size_t i = 0; owned && i < n; i++) mc_unit_free(owned + i);
        free(owned);
        free(why);
        offset += n;
    }
done:
    for (size_t i = 0; units && i < total; i++) mc_unit_free(units + i);
    for (size_t j = 0; j < count; j++) {
        for (size_t i = 0; i < rows[j].n; i++) sh_cache_release_unit(rows[j].units[i]);
        mc_row_snapshot_units_free(rows + j);
    }
    free(causes);
    free(stock);
    free(units);
    free(rows);
    return code;
}

/* The manifest's content step (modmanifest.h sh_modmanifest_set_content): note the rows; compose each pinned row
 * whose composition is not on disk, or is a stand-in composition whose units are all here now. */
void sh_cache_on_load(const sh_modmanifest_list *rows, char *const *placed, size_t count)
{
    size_t i, made = 0;
    sh_cache_standin_modules_clear();
    sh_cache_notice_drop();   /* only this load's rows say what it plays without */
    if (!rows || !rows->count) return;
    sh_cache_note_rows(rows, placed, count);
    for (i = 0; i < rows->count; i++) {
        char *why = NULL;
        int built = 0;
        if (!rows->rows[i].pinned) continue;
        /* Cheap when nothing changed; a stand-in composition whose units are all here now is composed in full. */
        /* Stock pins can be answered entirely from DOOM on the first read, including offline launches
         * with no native completion to resume. Third-party metadata stays on its existing worker path. */
        enum mc_compose_mode mode = t_published_probe && rows->rows[i].unit_count && !sh_modmanifest_row_is_stock(&rows->rows[i])
                                  ? MC_PUBLISHED_PROBE : MC_LOAD;
        if (mc_compose(rows->rows[i].build, NULL, SH_CACHE_ABSENT_OFFLINE, &why, &built, mode) && built) made++;
        free(why);
    }
    if (made && g_rescan) (void)g_rescan();
}

/* ------------------------------------------------------------ stock content ---- */

/* What each stock name gives on this computer (the installed game does not change while the game runs): its unit's
 * manifest, or none when SnapMap offers the name. */
typedef struct mc_stock_memo { char *name; int stock; char unit[SH_MB_HASH_HEX + 1]; char *manifest; size_t len; } mc_stock_memo;
static mc_stock_memo *g_stock_memo;
static size_t g_nstock_memo;
static SRWLOCK g_stock_lock = SRWLOCK_INIT;

static int mc_stock_unit(const char *name, char unit[SH_MODMANIFEST_HASH_CAP], int persist)
{
    size_t i;
    int stock = -1;
    char *manifest = NULL, *why = NULL;
    size_t len = 0;
    sh_unit u;
    if (!name || !name[0] || !unit) return -1;
    unit[0] = 0;
    AcquireSRWLockShared(&g_stock_lock);
    for (i = 0; i < g_nstock_memo; i++) {
        if (strcmp(g_stock_memo[i].name, name)) continue;
        stock = g_stock_memo[i].stock;
        strcpy_s(unit, SH_MODMANIFEST_HASH_CAP, g_stock_memo[i].unit);
        if (persist && stock == 1) manifest = sh_textn(g_stock_memo[i].manifest, g_stock_memo[i].len), len = g_stock_memo[i].len;
        break;
    }
    ReleaseSRWLockShared(&g_stock_lock);
    if (stock < 0) {
        if (!sh_unit_stock(name, &u, &why)) {
            char *line = sh_textf("MODS: stock content: %s could not be read from the installed game (%s)", name,
                                  why ? why : "unknown");
            backend_log(line ? line : "MODS: stock content: a name could not be read from the installed game");
            free(line);
            free(why);
            return -1;
        }
        stock = u.empty ? 0 : 1;
        if (stock) {
            strcpy_s(unit, SH_MODMANIFEST_HASH_CAP, u.hash);
            manifest = sh_textn(u.manifest, u.manifest_len);
            len = u.manifest_len;
        }
        sh_unit_free(&u);
        if (stock && !manifest) return -1;
        AcquireSRWLockExclusive(&g_stock_lock);
        {
            int dup = 0;
            for (i = 0; i < g_nstock_memo && !dup; i++) dup = !strcmp(g_stock_memo[i].name, name);
            if (!dup) {
                mc_stock_memo *grown = (mc_stock_memo *)realloc(g_stock_memo, (g_nstock_memo + 1) * sizeof *grown);
                if (grown) {
                    mc_stock_memo *m = &(g_stock_memo = grown)[g_nstock_memo];
                    memset(m, 0, sizeof *m);
                    m->name = sh_text(name);
                    m->stock = stock;
                    strcpy_s(m->unit, sizeof m->unit, unit);
                    m->manifest = stock ? sh_textn(manifest, len) : NULL;
                    m->len = len;
                    if (m->name && (!stock || m->manifest)) g_nstock_memo++;
                    else { free(m->name); free(m->manifest); }
                }
            }
        }
        ReleaseSRWLockExclusive(&g_stock_lock);
    }
    /* The unit's manifest is in the cache whenever a row names it: a sweep may have removed an earlier copy. */
    if (persist && stock == 1 && (!manifest || !sh_cache_put_manifest(unit, manifest, len))) stock = -1;
    free(manifest);
    return stock;
}

int sh_cache_stock_unit(const char *name, char unit[SH_MODMANIFEST_HASH_CAP])
{
    return mc_stock_unit(name, unit, 1);
}

int sh_cache_stock_lookup(const char *name, char unit[SH_MODMANIFEST_HASH_CAP])
{
    return mc_stock_unit(name, unit, 0);
}

int sh_cache_stock_compose_why(const sh_modmanifest_list *rows, char **why_out)
{
    size_t i;
    int made = 0, failed = 0;
    if (why_out) *why_out = NULL;
    if (!rows) return 0;
    sh_cache_note_rows(rows, NULL, 0);
    for (i = 0; i < rows->count; i++) {
        char *why = NULL;
        int built = 0;
        if (!rows->rows[i].pinned) continue;
        if (mc_compose(rows->rows[i].build, NULL, SH_CACHE_ABSENT_OFFLINE, &why, &built, MC_LOAD)) {
            if (built) made = 1;
        } else {
            failed = 1;
            if (why_out && !*why_out && why) { *why_out = why; why = NULL; }
        }
        free(why);
    }
    return failed ? -1 : made;
}

int sh_cache_stock_compose(const sh_modmanifest_list *rows)
{
    return sh_cache_stock_compose_why(rows, NULL) > 0 ? 1 : 0;
}

void sh_cache_stock_ready(const sh_modmanifest_list *rows)
{
    if (sh_cache_stock_compose(rows) && g_rescan) (void)g_rescan();
}

void sh_cache_set_map_folders(const char *saved, const char *published)
{
    AcquireSRWLockExclusive(&g_lock);
    free(g_saved_dir);
    free(g_published_dir);
    g_saved_dir = saved ? sh_text(saved) : NULL;
    g_published_dir = published ? sh_text(published) : NULL;
    ReleaseSRWLockExclusive(&g_lock);
}

/* A growing list of hashes. */
typedef struct mc_set { char (*v)[SH_CACHE_HASH_HEX + 1]; size_t n, cap; } mc_set;
static int mc_set_has(const mc_set *s, const char *h)
{
    size_t i;
    for (i = 0; i < s->n; i++) if (!strcmp(s->v[i], h)) return 1;
    return 0;
}
static void mc_set_add(mc_set *s, const char *h)
{
    if (!mc_hex64(h) || mc_set_has(s, h)) return;
    if (s->n == s->cap) {
        size_t next = s->cap ? s->cap * 2 : 64;
        void *g = realloc(s->v, next * sizeof *s->v);
        if (!g) return;
        s->v = g;
        s->cap = next;
    }
    strcpy_s(s->v[s->n++], SH_CACHE_HASH_HEX + 1, h);
}

typedef struct mc_slot_item { char *id; int pinned; } mc_slot_item;

/* What the kept maps use: every unit and composition their pinned rows name. A kept map whose text is
 * there and does not read (a file that cannot be opened, a slot that does not decode, a row that does not parse) is
 * counted in `unreadable`: what it uses is unknown, so the sweep removes nothing while there is one. */
typedef struct mc_kept {
    mc_set units, comps;
    mc_slot_item *slots;
    size_t nslots;
    size_t maps, unreadable;
} mc_kept;

/* Retain any 64-hex unit digest named inside an earlier carrier member so a sweep before the installer runs never
 * drops cached units that an unmigrated map still references. */
static void mc_kept_earlier_units(mc_kept *k, const char *s, size_t len)
{
    size_t i;
    for (i = 0; s && i + SH_CACHE_HASH_HEX + 2 <= len; i++) {
        char hex[SH_CACHE_HASH_HEX + 1];
        if (s[i] != '"' || s[i + 1 + SH_CACHE_HASH_HEX] != '"') continue;
        memcpy(hex, s + i + 1, SH_CACHE_HASH_HEX);
        hex[SH_CACHE_HASH_HEX] = 0;
        if (mc_hex64(hex)) {
            mc_set_add(&k->units, hex);
            i += SH_CACHE_HASH_HEX + 1;
        }
    }
}

static size_t mc_kept_text(mc_kept *k, const char *text, size_t len)
{
    size_t i, u, pinned = 0;
    unsigned rejected = 0;
    sh_modmanifest_list rows;
    memset(&rows, 0, sizeof rows);
    {
        sh_carrier_view member;
        if (!sh_carrier_view_read(text, len, &member)) { k->unreadable++; return 0; }
        if (member.format == 1) return 0;   /* A released earlier version's map: it named whole builds, never a unit. */
        if (member.format >= 2 && member.format < SH_CARRIER_FORMAT[0] - '0') {
            mc_kept_earlier_units(k, text + member.value_from, member.value_to - member.value_from);
            return 0;
        }
        if (member.state == SH_CARRIER_MALFORMED) k->unreadable++;
        if (member.state == SH_CARRIER_PRESENT && member.mods.present)
            sh_modmanifest_read(text, len, &rows, &rejected);
    }
    /* A row of an earlier shape names no unit and is not counted; only a row that does not parse leaves what the map
     * uses unknown. */
    if (rejected > rows.earlier) k->unreadable++;
    for (i = 0; i < rows.count; i++) {
        if (!rows.rows[i].pinned) continue;
        pinned++;
        mc_set_add(&k->comps, rows.rows[i].build);
        for (u = 0; u < rows.rows[i].unit_count; u++) mc_set_add(&k->units, rows.rows[i].units[u]);
    }
    if (pinned) k->maps++;
    sh_modmanifest_list_free(&rows);
    return pinned;
}

/* The files of `dir` matching `pattern` (leaf names, malloc'd array of malloc'd). *failed (optional) is set when the
 * folder is there and cannot be listed. */
static char **mc_list_ex(const char *dir, const char *pattern, int dirs, size_t *count, int *failed)
{
    char *pat = sh_textf("%s\\%s", dir, pattern), **out = NULL;
    wchar_t *wp = pat ? sh_mb_wpath(pat) : NULL;
    WIN32_FIND_DATAW fd;
    HANDLE h = wp ? FindFirstFileW(wp, &fd) : INVALID_HANDLE_VALUE;
    size_t n = 0;
    if (h == INVALID_HANDLE_VALUE && failed) {
        DWORD e = wp ? GetLastError() : ERROR_OUTOFMEMORY;
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND && e != ERROR_NO_MORE_FILES) *failed = 1;
    }
    while (h != INVALID_HANDLE_VALUE) {
        int isdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (fd.cFileName[0] != L'.' && isdir == dirs) {
            char **g = (char **)realloc(out, (n + 1) * sizeof *g);
            if (g) { out = g; if ((out[n] = sh_mb_utf8(fd.cFileName)) != NULL) n++; }
            else if (failed) *failed = 1;
        }
        if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
    }
    free(wp);
    free(pat);
    *count = n;
    return out;
}

static char **mc_list(const char *dir, const char *pattern, int dirs, size_t *count)
{
    return mc_list_ex(dir, pattern, dirs, count, NULL);
}

static void mc_list_free(char **v, size_t n) { size_t i; for (i = 0; i < n; i++) free(v[i]); free(v); }

/* Every map text (*.decl) of one of the game's map folders. When `skip_unpinned_slots` is set (saved-maps), any
 * publish-upload cloud copy whose item id belongs to an unpinned signed local savegame.user slot is skipped so the
 * author's local slot remains authoritative, while downloaded maps with pinned slots keep both revisions. */
static void mc_kept_dir(mc_kept *k, const char *dir, int skip_unpinned_slots)
{
    char **names;
    size_t n, i;
    int failed = 0;
    if (!dir) { k->unreadable++; return; }
    names = mc_list_ex(dir, "*.decl", 0, &n, &failed);
    if (failed) k->unreadable++;
    for (i = 0; names && i < n; i++) {
        size_t len = 0;
        char *leaf = names[i], *rev = strchr(leaf, '_'), *path;
        unsigned char *text;
        if (skip_unpinned_slots && rev && rev != leaf && strlen(rev) > 10 &&
            !_stricmp(leaf + strlen(leaf) - 9, "_map.decl")) {
            size_t plen = (size_t)(rev - leaf), slot;
            for (slot = 0; slot < k->nslots; slot++)
                if (strlen(k->slots[slot].id) == plen && !_strnicmp(leaf, k->slots[slot].id, plen)) break;
            if (slot != k->nslots && !k->slots[slot].pinned) continue;
        }
        path = sh_textf("%s\\%s", dir, leaf);
        text = path ? sh_mb_read_file(path, (size_t)1 << 31, &len) : NULL;
        if (text) (void)mc_kept_text(k, (const char *)text, len);
        else k->unreadable++;
        free(text);
        free(path);
    }
    mc_list_free(names, names ? n : 0);
}

static void mc_kept_slot(void *context, const char *local_id, const char *item_id, const char *text, size_t len)
{
    mc_kept *k = (mc_kept *)context;
    size_t before = k->unreadable, pinned, s;
    (void)local_id;
    pinned = mc_kept_text(k, text, len);
    if (item_id && *item_id && k->unreadable == before) {
        for (s = 0; s < k->nslots; s++) {
            if (!_stricmp(k->slots[s].id, item_id)) {
                if (pinned) k->slots[s].pinned = 1;
                return;
            }
        }
        {
            char *copy = sh_text(item_id);
            mc_slot_item *slots = copy ? (mc_slot_item *)realloc(k->slots, (k->nslots + 1) * sizeof *slots) : NULL;
            if (!slots) { free(copy); k->unreadable++; return; }
            k->slots = slots;
            slots[k->nslots].id = copy;
            slots[k->nslots].pinned = pinned != 0;
            k->nslots++;
        }
    }
}

/* Prepare a rawmap or migrated .local JSON text for carrier inspection: strips UTF-8 BOM and, when present, blanks
 * line and block comments outside strings. 1 when the document is a JSON object (*owned malloc'd only when comments
 * were blanked), 0 for non-object or non-JSON scratch files. */
static int mc_clean_json_view(const char *text, size_t len, char **owned, const char **out_p, size_t *out_len)
{
    sh_carrier_view probe;
    char *copy;
    size_t i;
    *owned = NULL;
    *out_p = NULL;
    *out_len = 0;
    if (!text || !len) return 0;
    if (len >= 3 && !memcmp(text, "\xef\xbb\xbf", 3)) { text += 3; len -= 3; }
    if (!len) return 0;
    if (sh_carrier_view_read(text, len, &probe)) {
        *out_p = text;
        *out_len = len;
        return 1;
    }
    if (!memchr(text, '/', len)) return 0;
    copy = sh_textn(text, len);
    if (!copy) return -1;
    for (i = 0; i < len;) {
        if (copy[i] == '"') {
            for (i++; i < len && copy[i] != '"'; i++) if (copy[i] == '\\' && i + 1 < len) i++;
            if (i < len) i++;
        } else if (copy[i] == '/' && i + 1 < len && (copy[i + 1] == '/' || copy[i + 1] == '*')) {
            size_t start = i;
            int block = copy[i + 1] == '*';
            i += 2;
            if (block) {
                while (i + 1 < len && (copy[i] != '*' || copy[i + 1] != '/')) i++;
                if (i + 1 >= len) { free(copy); return 0; }
                i += 2;
            } else {
                while (i < len && copy[i] != '\r' && copy[i] != '\n') i++;
            }
            memset(copy + start, ' ', i - start);
        } else i++;
    }
    if (!sh_carrier_view_read(copy, len, &probe)) { free(copy); return 0; }
    *owned = copy;
    *out_p = copy;
    *out_len = len;
    return 1;
}

static void mc_kept_rawmap(void *ctx, const char *path, const char *p, size_t n)
{
    mc_kept *k = (mc_kept *)ctx;
    size_t i, u, pinned = 0;
    sh_carrier_view member;
    sh_modmanifest_list rows = {0};
    (void)path;
    if (!sh_carrier_view_read(p, n, &member) || member.format == 1) return;
    if (member.format >= 2 && member.format < SH_CARRIER_FORMAT[0] - '0') {
        mc_kept_earlier_units(k, p + member.value_from, member.value_to - member.value_from);
        return;
    }
    if (member.state != SH_CARRIER_PRESENT || !member.mods.present) return;
    sh_modmanifest_read_member(p, &member.mods, &rows, NULL);
    for (i = 0; i < rows.count; i++) {
        if (!rows.rows[i].pinned) continue;
        pinned++;
        mc_set_add(&k->comps, rows.rows[i].build);
        for (u = 0; u < rows.rows[i].unit_count; u++) mc_set_add(&k->units, rows.rows[i].units[u]);
    }
    if (pinned) k->maps++;
    sh_modmanifest_list_free(&rows);
}

typedef struct mc_raw_reader {
    sh_cache_rawmap_fn visit;
    void *ctx;
    size_t prefix, unreadable;
} mc_raw_reader;

/* Share the same exclusions, comment handling and migration paths across
 * retention, storage reporting and the uninstall preview. */
static void mc_read_rawmap(mc_raw_reader *k, const char *path)
{
    size_t len = 0, n = 0;
    unsigned char *text = path ? sh_mb_read_file(path, (size_t)1 << 31, &len) : NULL;
    char *owned = NULL;
    const char *p = NULL;
    int rc = text ? mc_clean_json_view((const char *)text, len, &owned, &p, &n) : -1;
    if (rc > 0) k->visit(k->ctx, path + k->prefix, p, n);
    if (rc < 0) k->unreadable++;
    free(owned);
    free(text);
}

static void mc_kept_opt_json_file(mc_raw_reader *k, const char *path)
{
    wchar_t *w;
    DWORD a;
    if (!path) { k->unreadable++; return; }
    w = sh_mb_wpath(path);
    if (!w) { k->unreadable++; return; }
    a = GetFileAttributesW(w);
    free(w);
    if (a == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) k->unreadable++;
        return;
    }
    if ((a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return;
    mc_read_rawmap(k, path);
}

/* Recursively walk a user maps folder (rawmaps\ or maps\, including .local redirect directories across all Steam
 * accounts while skipping .git/other dot folders, reparse points, and .zip/.meta.json files). */
static void mc_kept_walk_json(mc_raw_reader *k, const char *dir, const char *skip_mods)
{
    wchar_t *wdir, *wp;
    char *pat;
    DWORD a;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    if (!dir) { k->unreadable++; return; }
    if (skip_mods && !_stricmp(dir, skip_mods)) return;
    wdir = sh_mb_wpath(dir);
    if (!wdir) { k->unreadable++; return; }
    a = GetFileAttributesW(wdir);
    free(wdir);
    if (a == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) k->unreadable++;
        return;
    }
    if (!(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return;
    pat = sh_textf("%s\\*", dir);
    wp = pat ? sh_mb_wpath(pat) : NULL;
    if (!pat || !wp) { free(wp); free(pat); k->unreadable++; return; }
    h = FindFirstFileW(wp, &fd);
    free(wp);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND && e != ERROR_NO_MORE_FILES) k->unreadable++;
        return;
    }
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char *leaf, *sub;
            if (fd.cFileName[0] == L'.' && _wcsicmp(fd.cFileName, L".local") != 0) continue;
            leaf = sh_mb_utf8(fd.cFileName);
            sub = leaf ? sh_textf("%s\\%s", dir, leaf) : NULL;
            if (!leaf || !sub) k->unreadable++;
            else mc_kept_walk_json(k, sub, skip_mods);
            free(sub);
            free(leaf);
        } else {
            size_t wl = wcslen(fd.cFileName);
            char *leaf, *path;
            if (wl <= 5 || _wcsicmp(fd.cFileName + wl - 5, L".json") != 0) continue;
            if (wl > 10 && _wcsicmp(fd.cFileName + wl - 10, L".meta.json") == 0) continue;
            leaf = sh_mb_utf8(fd.cFileName);
            path = leaf ? sh_textf("%s\\%s", dir, leaf) : NULL;
            mc_read_rawmap(k, path);
            free(path);
            free(leaf);
        }
    } while (FindNextFileW(h, &fd));
    if (GetLastError() != ERROR_NO_MORE_FILES) k->unreadable++;
    FindClose(h);
}

size_t sh_cache_each_rawmap(sh_cache_rawmap_fn visit, void *ctx)
{
    mc_raw_reader reader = {visit, ctx};
    char *mods_root, *user_root;
    mods_root = mc_mods_root();
    user_root = mc_user_root_from_mods(mods_root);
    if (user_root) {
        reader.prefix = strlen(user_root) + 1;
        char *rawmaps = sh_textf("%s\\rawmaps", user_root);
        char *maps_dir = sh_textf("%s\\maps", user_root);
        char *root_raw = sh_textf("%s\\rawmap.json", user_root);
        mc_kept_walk_json(&reader, rawmaps, mods_root);
        mc_kept_walk_json(&reader, maps_dir, mods_root);
        /* Keep units referenced by a legacy file if startup could not relocate it. */
        mc_kept_opt_json_file(&reader, root_raw);
        free(root_raw);
        free(maps_dir);
        free(rawmaps);
    }
    free(user_root);
    free(mods_root);
    return reader.unreadable;
}

int sh_cache_each_prefab(sh_cache_prefab_fn visit, void *ctx)
{
    int ok;
    AcquireSRWLockExclusive(&g_library_lock);
    ok = !g_library || g_library(visit, ctx);
    ReleaseSRWLockExclusive(&g_library_lock);
    return ok;
}

static void mc_keep_prefab(void *ctx, const char *path, const sh_modmanifest_list *rows)
{
    mc_kept *kept = (mc_kept *)ctx;
    (void)path;
    for (size_t i = 0; i < rows->count; i++) {
        const sh_modmanifest_row *r = &rows->rows[i];
        if (!r->pinned) continue;
        mc_set_add(&kept->comps, r->build);
        for (size_t k = 0; k < r->unit_count; k++) mc_set_add(&kept->units, r->units[k]);
    }
}

/* The kept maps: the player's local saves (My Maps slots, the only copy of a map saved offline), migrated .local
 * redirects and rawmaps\*.json under the profile's user root, the cloud copies of saved maps, and, unless
 * `drop_played`, the published maps the game keeps. */
static void mc_kept_read(mc_kept *k, int drop_played)
{
    char *saved, *published;
    size_t bad = 0;
    AcquireSRWLockShared(&g_lock);
    saved = g_saved_dir ? sh_text(g_saved_dir) : sh_saved_maps_cloud_dir(0);
    published = g_published_dir ? sh_text(g_published_dir) : sh_saved_maps_cloud_dir(1);
    ReleaseSRWLockShared(&g_lock);
    if (sh_saved_maps_each(mc_kept_slot, k, &bad) < 0) k->unreadable++;
    k->unreadable += bad;
    mc_kept_dir(k, saved, 1);
    if (!drop_played) mc_kept_dir(k, published, 0);
    k->unreadable += sh_cache_each_rawmap(mc_kept_rawmap, k);
    free(saved);
    free(published);
}

typedef struct mc_workshop_refs {
    mc_set *units, *blobs;
    int preview;
} mc_workshop_refs;

/* Older installations may have lost the cache name of a link, and even the
 * release manifest. Recreate only the missing cache name, without writing to
 * the canonical file or to any editable folder. Called with g_disk exclusive. */
static void mc_restore_workshop_link(const char *folder, const sh_mb_file *file)
{
    char *dest = mc_path("files\\%.2s\\%s", file->blob, file->blob);
    if (dest && !mc_exists(dest, NULL)) {
        char *src = sh_mb_payload_path(folder, file->path);
        mc_slashes(src);
        (void)mc_import_path(src, file->blob, file->size, 1, 1);
        free(src);
    }
    free(dest);
}

static int mc_workshop_marker(const char *folder, const char *unit)
{
    size_t len = 0;
    unsigned char *mark = folder && mc_dir_exists(folder) ? sh_mb_build_file_read(folder, "workshop.unit", &len) : NULL;
    int matches = mark && len == SH_CACHE_HASH_HEX && !memcmp(mark, unit, len);
    free(mark);
    return matches;
}

static int mc_keep_workshop(const char *id, const char *folder, const char *active, const mpj *sub, void *context)
{
    mc_workshop_refs *refs = context;
    const mpj *head = mpj_get(sub, "head_unit");
    if (head && head->type == MPJ_STR && mc_hex64(head->text) && (!active || strcmp(head->text, active))) {
        char *tmp = sh_textf("%s.tmp", folder);
        /* The safe point can move tmp to folder after the record was read. */
        if (mc_workshop_marker(tmp, head->text) || mc_workshop_marker(folder, head->text))
            mc_set_add(refs->units, head->text);
        free(tmp);
    }
    if (active) {
        sh_mb_bundle b = {0};
        mc_set_add(refs->units, active);
        if (sh_mb_load_folder(folder, &b) && b.validated && !b.errors && !strcmp(b.id, id)) {
            for (size_t i = 0; i < b.file_count; i++) {
                const sh_mb_file *f = b.files + i;
                if (f->stock || f->absent || !f->path || !mc_hex64(f->blob)) continue;
                mc_set_add(refs->blobs, f->blob);
                if (!refs->preview) mc_restore_workshop_link(folder, f);
            }
        }
        sh_mb_free(&b);
    }
    return 0;
}

#define MC_PARTIAL_IDLE_S 3600ull   /* a partial download nobody wrote for this long is not running */

static int mc_sweep_run(int drop_played, const char *const *held, size_t held_count, int preview,
                        sh_cache_sweep_stats *out)
{
    mc_kept kept;
    mc_set blobs = { 0 }, required = { 0 };
    char *udir = mc_path("units"), *sdir = mc_path("served"), *fdir = mc_path("files"), *pdir = mc_path("partial");
    char **names;
    size_t n, i;
    sh_cache_sweep_stats st;
    sh_modmanifest_list cur;
    memset(&st, 0, sizeof st);
    memset(&kept, 0, sizeof kept);
    /* Import writes a library entry and its blobs as one reference for collection. */
    AcquireSRWLockExclusive(&g_library_lock);
    mc_kept_read(&kept, drop_played);
    if (g_library && !g_library(mc_keep_prefab, &kept)) kept.unreadable++;
    memset(&cur, 0, sizeof cur);
    if (sh_modmanifest_current(&cur)) {
        for (i = 0; i < cur.count; i++) {
            size_t k;
            if (!cur.rows[i].pinned) {
                /* The open map's local row may be served by its stand-ins (a row of no units). */
                char none[SH_CACHE_HASH_HEX + 1];
                if (strcmp(cur.rows[i].salt, SH_MODMANIFEST_PRODUCT) && sh_modmanifest_composition_hash(cur.rows[i].salt, NULL, 0, none))
                    mc_set_add(&kept.comps, none);
                continue;
            }
            mc_set_add(&kept.comps, cur.rows[i].build);
            for (k = 0; k < cur.rows[i].unit_count; k++) mc_set_add(&kept.units, cur.rows[i].units[k]);
        }
    }
    sh_modmanifest_list_free(&cur);
    for (i = 0; held && i < held_count; i++) mc_set_add(&required, held[i]);
    st.maps = kept.maps;
    if (kept.unreadable) {
        /* A kept map that does not read may use any unit here: nothing is removed until it reads. */
        if (!preview) mc_logf("MODS: content: the sweep removed nothing because it could not read every kept map or prefab (%zu unreadable)",
                kept.unreadable);
        st.unreadable = kept.unreadable;
        goto done;
    }

    AcquireSRWLockExclusive(&g_disk);
    /* Snapshot transfers before looking for completed Workshop folders. A transfer
     * releases its hold only after writing the temporary folder's final marker. */
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_ninflight_units; i++) mc_set_add(&required, g_inflight_units[i].hash);
    for (i = 0; i < g_ninflight_comps; i++) mc_set_add(&kept.comps, g_inflight_comps[i].hash);
    ReleaseSRWLockShared(&g_lock);
    {
        char *mods = mc_mods_root();
        mc_workshop_refs refs = { &required, &blobs, preview };
        int ok = !mods || mc_subscriptions(mods, mc_keep_workshop, &refs);
        free(mods);
        if (!ok) {
            ReleaseSRWLockExclusive(&g_disk);
            st.unreadable++;
            if (!preview) mc_logf("MODS: content: the sweep kept all files because subscriptions could not be read");
            goto done;
        }
    }
    /* The files no unit carries that a kept composition's view names (a stand-in's text) stay in the blob store. */
    names = sdir ? mc_list(sdir, "*", 1, &n) : NULL;
    for (i = 0; names && i < n; i++) {
        char *base, *view_path;
        mpj *side;
        sh_composition_view view;
        size_t k;
        if (strlen(names[i]) != 64 || !mc_hex64(names[i]) || !mc_set_has(&kept.comps, names[i])) continue;
        base = sh_textf("%s\\%s", sdir, names[i]);
        side = base ? sh_composition_side(base) : NULL;
        view_path = side ? sh_composition_view_path(base, side) : NULL;
        if (view_path && sh_composition_view_read(view_path, &view)) {
            for (k = 0; k < view.ntexts; k++) mc_set_add(&blobs, view.texts[k]);
            sh_composition_view_free(&view);
        }
        free(view_path);
        mpj_free(side);
        free(base);
    }
    mc_list_free(names, names ? n : 0);
    /* Also keep stand-in T blobs referenced by any fresh or in-flight .v-* view (written before its sidecar publishes). */
    names = sdir ? mc_list(sdir, "*.v-*", 0, &n) : NULL;
    for (i = 0; names && i < n; i++) {
        char hash[SH_CACHE_HASH_HEX + 1], *vpath;
        sh_composition_view view;
        size_t k;
        if (strlen(names[i]) != 99 || strncmp(names[i] + 64, ".v-", 3)) continue;
        memcpy(hash, names[i], 64);
        hash[64] = 0;
        if (!mc_hex64(hash)) continue;
        vpath = sh_textf("%s\\%s", sdir, names[i]);
        if (vpath && (mc_set_has(&kept.comps, hash) || !mc_untouched_for(vpath, MC_PARTIAL_IDLE_S)) &&
            sh_composition_view_read(vpath, &view)) {
            for (k = 0; k < view.ntexts; k++) mc_set_add(&blobs, view.texts[k]);
            sh_composition_view_free(&view);
        }
        free(vpath);
    }
    mc_list_free(names, names ? n : 0);
    /* Manifests no reference names; the blobs every remaining manifest names. */
    names = udir ? mc_list(udir, "*.json", 0, &n) : NULL;
    for (i = 0; names && i < n; i++) {
        char hash[SH_CACHE_HASH_HEX + 1], *path = sh_textf("%s\\%s", udir, names[i]);
        size_t len = strlen(names[i]);
        if (!path) continue;
        if (len != 69 || strcmp(names[i] + 64, ".json")) { free(path); continue; }
        memcpy(hash, names[i], 64);
        hash[64] = 0;
        int must_keep = mc_set_has(&required, hash);
        if (!must_keep && !mc_set_has(&kept.units, hash)) {
            int held_now = 0;
            size_t j;
            AcquireSRWLockShared(&g_lock);
            for (j = 0; j < g_ninflight_units; j++)
                if (!strcmp(g_inflight_units[j].hash, hash)) { held_now = 1; break; }
            ReleaseSRWLockShared(&g_lock);
            if (!held_now) {
                if (!preview && mc_delete(path)) st.units_removed++;
                free(path);
                continue;
            }
            must_keep = 1;
        }
        st.units_kept++;
        {
            mc_unit u;
            size_t f;
            memset(&u, 0, sizeof u);
            if ((u.bytes = sh_cache_manifest(hash, &u.len)) != NULL && mc_unit_parse(&u))
                for (f = 0; f < u.nfiles; f++) {
                    /* A transfer or an installed release needs the physical blob. Saved rows need the bytes
                     * only once. Never drop a stand-in or a blob already marked by another unit. */
                    const mc_file *file = &u.files[f];
                    char *local = must_keep ? NULL : mc_local_lookup(file->sha, file->size, 0, NULL);
                    if (!local) mc_set_add(&blobs, file->sha);
                    free(local);
                }
            mc_unit_free(&u);
        }
        free(path);
    }
    mc_list_free(names, names ? n : 0);
    /* Blobs no remaining manifest names. */
    names = fdir ? mc_list(fdir, "*", 1, &n) : NULL;
    for (i = 0; names && i < n; i++) {
        char *sub = sh_textf("%s\\%s", fdir, names[i]), **leaves;
        size_t m, j;
        leaves = sub ? mc_list(sub, "*", 0, &m) : NULL;
        for (j = 0; leaves && j < m; j++) {
            char *path = sh_textf("%s\\%s", sub, leaves[j]);
            unsigned long long size = 0;
            if (path && mc_hex64(leaves[j]) && !mc_set_has(&blobs, leaves[j])) {
                (void)mc_exists(path, &size);
                if (preview || mc_delete(path)) { st.blobs_removed++; st.bytes_removed += size; }
                else st.bytes_kept += size;
            } else if (path && mc_exists(path, &size)) st.bytes_kept += size;
            free(path);
        }
        mc_list_free(leaves, leaves ? m : 0);
        free(sub);
    }
    mc_list_free(names, names ? n : 0);
    if (preview) {
        ReleaseSRWLockExclusive(&g_disk);
        goto done;
    }
    /* Compositions no kept map's row uses, and what a crash left of a composition being made or replaced. */
    names = sdir ? mc_list(sdir, "*", 1, &n) : NULL;
    for (i = 0; names && i < n; i++) {
        char hash[SH_CACHE_HASH_HEX + 1], *path = sh_textf("%s\\%s", sdir, names[i]);
        int stale = strlen(names[i]) != 64;
        if (!stale) {
            memcpy(hash, names[i], 65);
            stale = !mc_hex64(hash) || !mc_set_has(&kept.comps, hash);
            if (stale && mc_hex64(hash)) {
                size_t j;
                AcquireSRWLockShared(&g_lock);
                for (j = 0; j < g_ninflight_comps; j++)
                    if (!strcmp(g_inflight_comps[j].hash, hash)) { stale = 0; break; }
                ReleaseSRWLockShared(&g_lock);
            }
        } else {
            stale = path && mc_untouched_for(path, MC_PARTIAL_IDLE_S);
        }
        if (path && stale && mc_rmtree(path)) {
            char *side = strlen(names[i]) == 64 ? sh_textf("%s.json", path) : NULL;
            if (side) mc_delete(side);
            free(side);
            if (strlen(names[i]) == 64) st.served_removed++;
        }
        free(path);
    }
    mc_list_free(names, names ? n : 0);
    /* Views: one whose composition went, and one no sidecar names that nothing wrote for an hour (a composition
     * being made writes its view before its sidecar). */
    names = sdir ? mc_list(sdir, "*.v-*", 0, &n) : NULL;
    for (i = 0; names && i < n; i++) {
        char hash[SH_CACHE_HASH_HEX + 1], *path, *base;
        mpj *current;
        const mpj *gen;
        int stale;
        if (strlen(names[i]) != 99 || strncmp(names[i] + 64, ".v-", 3)) continue;
        memcpy(hash, names[i], 64);
        hash[64] = 0;
        if (!mc_hex64(hash)) continue;
        path = sh_textf("%s\\%s", sdir, names[i]);
        base = sh_textf("%s\\%s", sdir, hash);
        current = base && mc_dir_exists(base) ? sh_composition_side(base) : NULL;
        gen = current ? mpj_get(current, "generation") : NULL;
        stale = !base || !mc_dir_exists(base) ||
                (!(sh_composition_virtual(current) && mpj_str_is(gen, names[i] + 67)) && path && mc_untouched_for(path, MC_PARTIAL_IDLE_S));
        if (path && stale) mc_delete(path);
        mpj_free(current);
        free(base);
        free(path);
    }
    mc_list_free(names, names ? n : 0);
    /* A download cut short leaves its partial file, which the next download of the same file resumes. Once no kept map
     * names its unit or file and nothing has written it for an hour (a running download writes all the time), it goes
     * too. */
    names = pdir ? mc_list(pdir, "*.part", 0, &n) : NULL;
    for (i = 0; names && i < n; i++) {
        char key[SH_CACHE_HASH_HEX + 1], *path;
        if (strlen(names[i]) < 64) continue;
        memcpy(key, names[i], 64);
        key[64] = 0;
        if (!mc_hex64(key) || mc_set_has(&kept.units, key) || mc_set_has(&required, key) || mc_set_has(&blobs, key)) continue;
        path = sh_textf("%s\\%s", pdir, names[i]);
        if (path && mc_untouched_for(path, MC_PARTIAL_IDLE_S) && mc_delete(path)) st.partials_removed++;
        free(path);
    }
    mc_list_free(names, names ? n : 0);
    ReleaseSRWLockExclusive(&g_disk);
    mc_logf("MODS: content: the sweep kept %zu unit(s) of %zu map(s) and removed %zu unit(s), %zu file(s) (%llu bytes), "
            "%zu composition(s) and %zu partial download(s)%s", st.units_kept, st.maps, st.units_removed, st.blobs_removed,
            st.bytes_removed, st.served_removed, st.partials_removed,
            drop_played ? "; content of maps only played was removed" : "");
done:
    ReleaseSRWLockExclusive(&g_library_lock);
    if (out) *out = st;
    for (i = 0; i < kept.nslots; i++) free(kept.slots[i].id);
    free(kept.slots);
    free(kept.units.v);
    free(kept.comps.v);
    free(blobs.v);
    free(required.v);
    free(udir);
    free(sdir);
    free(fdir);
    free(pdir);
    return 1;
}

static void mc_size_text(char *out, size_t cap, unsigned long long bytes)
{
    double v = (double)bytes;
    if (v >= 1024.0 * 1024.0 * 1024.0) _snprintf_s(out, cap, _TRUNCATE, "%.1f GB", v / (1024.0 * 1024.0 * 1024.0));
    else if (v >= 1024.0 * 1024.0) _snprintf_s(out, cap, _TRUNCATE, "%.1f MB", v / (1024.0 * 1024.0));
    else if (bytes >= 1024) _snprintf_s(out, cap, _TRUNCATE, "%.0f KB", v / 1024.0);
    else _snprintf_s(out, cap, _TRUNCATE, "%llu B", bytes);
}

/* Keep every retained revision's content, once per map and composition. */
typedef struct mc_report_row {
    char *map, *name;
    char hash[SH_CACHE_HASH_HEX + 1];
    const char *kind;
    size_t objects;
    unsigned long long bytes, shared;
    int complete, editable;
} mc_report_row;

typedef struct mc_blob_use {
    char sha[SH_CACHE_HASH_HEX + 1];
    size_t row;
    unsigned long long bytes;
} mc_blob_use;

typedef struct mc_report {
    mc_report_row *rows; size_t nrows, maps;
    mc_blob_use *uses; size_t nuses, cap;
    mc_unit *units; size_t nunits;
    char **slot_items; size_t nslots;
    mpj *links;
    unsigned long long total;
    int failed;
} mc_report;

static mc_unit *mc_report_unit(mc_report *rep, const char *hash)
{
    size_t i;
    mc_unit *grown;
    for (i = 0; i < rep->nunits; i++)
        if (!strcmp(rep->units[i].hash, hash)) return &rep->units[i];
    grown = realloc(rep->units, (i + 1) * sizeof *grown);
    if (!grown) { rep->failed = 1; return NULL; }
    rep->units = grown;
    mc_unit_load(&grown[i], hash);
    rep->nunits++;
    return &grown[i];
}

static void mc_report_blob(mc_report *rep, const mc_file *f)
{
    mc_blob_use *use;
    if (rep->nuses == rep->cap) {
        size_t cap = rep->cap ? rep->cap * 2 : 128;
        mc_blob_use *grown = realloc(rep->uses, cap * sizeof *grown);
        if (!grown) { rep->failed = 1; return; }
        rep->uses = grown;
        rep->cap = cap;
    }
    use = &rep->uses[rep->nuses++];
    strcpy_s(use->sha, sizeof use->sha, f->sha);
    use->bytes = f->size;
    use->row = rep->nrows;
}

static void mc_report_add(mc_report *rep, const sh_modmanifest_row *row, const char *map, const char *kind)
{
    size_t i, k, f, present = 0, start = rep->nuses;
    int new_map = 1;
    mc_report_row r = {0}, *grown;
    for (i = 0; i < rep->nrows; i++) {
        if (_stricmp(map, rep->rows[i].map)) continue;
        new_map = 0;
        if (!strcmp(row->build, rep->rows[i].hash)) return;
    }
    for (k = 0; k < row->unit_count && !rep->failed; k++) {
        mc_unit *u = mc_report_unit(rep, row->units[k]);
        if (!u || u->state < 0) continue;
        if (u->state == 1) {
            present++;
            if (sh_unit_root_is_object(row->roots[k])) r.objects++;
            if (u->author_content) r.editable = 1;
        }
        for (f = 0; f < u->nfiles && !rep->failed; f++)
            if (u->files[f].cached) mc_report_blob(rep, &u->files[f]);
    }
    if ((!present && rep->nuses == start) || rep->failed) { rep->nuses = start; return; }
    grown = realloc(rep->rows, (rep->nrows + 1) * sizeof *grown);
    if (!grown) { rep->failed = 1; return; }
    rep->rows = grown;
    r.map = sh_text(map);
    r.name = sh_text(sh_modmanifest_row_name(row)[0] ? row->name : "a mod");
    r.kind = kind;
    r.complete = !row->unavailable && present == row->unit_count;
    strcpy_s(r.hash, sizeof r.hash, row->build);
    if (!r.map || !r.name) rep->failed = 1;
    rep->rows[rep->nrows++] = r;
    if (new_map) rep->maps++;
}

static void mc_report_text(mc_report *rep, const char *map, const char *text, size_t len, const char *kind)
{
    sh_modmanifest_list rows = {0};
    size_t i;
    if (sh_carrier_part(text, len, "mods", NULL, NULL) == 1) sh_modmanifest_read(text, len, &rows, NULL);
    for (i = 0; i < rows.count && !rep->failed; i++)
        if (rows.rows[i].pinned) mc_report_add(rep, &rows.rows[i], map, kind);
    sh_modmanifest_list_free(&rows);
}

/* A saved source can identify one published item. Separate publications of that source keep their own identities. */
static const char *mc_publication(const mc_report *rep, const char *cloud, const char *local, const char *fallback)
{
    const char *item = NULL;
    int i;
    for (i = 0; rep->links && rep->links->type == MPJ_OBJ && i < rep->links->n; i++) {
        const mpj *link = rep->links->items[i], *c = mpj_get(link, "cloud"), *l = mpj_get(link, "local");
        if ((cloud && *cloud && c && c->type == MPJ_STR && !_stricmp(cloud, c->text)) ||
            (local && *local && l && l->type == MPJ_STR && !_stricmp(local, l->text))) {
            if (item) return fallback;
            item = rep->links->keys[i];
        }
    }
    return item ? item : fallback;
}

static void mc_report_slot(void *context, const char *local_id, const char *item_id, const char *text, size_t len)
{
    mc_report *rep = context;
    char *key = item_id && item_id[0] ? sh_text(item_id) : sh_textf("slot:%s", local_id);
    if (!key) { rep->failed = 1; return; }
    mc_report_text(rep, mc_publication(rep, item_id, local_id, key), text, len, "kept");
    if (item_id && *item_id) {
        char **slots = realloc(rep->slot_items, (rep->nslots + 1) * sizeof *slots);
        if (!slots) { rep->failed = 1; free(key); return; }
        rep->slot_items = slots;
        slots[rep->nslots++] = key;
    } else free(key);
}

static void mc_report_dir(mc_report *rep, const char *dir, int published)
{
    char **names;
    size_t n, i;
    if (!dir) return;
    names = mc_list(dir, "*.decl", 0, &n);
    for (i = 0; names && i < n && !rep->failed; i++) {
        size_t len = 0;
        char *leaf = names[i], *rev = strchr(leaf, '_'), *path = sh_textf("%s\\%s", dir, leaf);
        unsigned char *text;
        size_t slot = 0;
        if (rev && rev != leaf && strlen(rev) > 10 && !_stricmp(leaf + strlen(leaf) - 9, "_map.decl")) *rev = 0;
        if (!published) {
            for (; slot < rep->nslots; slot++) if (!_stricmp(leaf, rep->slot_items[slot])) break;
            if (slot != rep->nslots) { free(path); continue; }  /* The signed local slot is the current saved map. */
        }
        text = path ? sh_mb_read_file(path, (size_t)1 << 31, &len) : NULL;
        if (text) mc_report_text(rep, published ? leaf : mc_publication(rep, leaf, NULL, leaf),
                                 (const char *)text, len, published ? "played" : "kept");
        free(text);
        free(path);
    }
    mc_list_free(names, names ? n : 0);
}

static void mc_report_rawmap(void *ctx, const char *relative, const char *text, size_t len)
{
    mc_report *rep = (mc_report *)ctx;
    char *key = sh_textf("rawmap:%s", relative);
    if (!key) rep->failed = 1;
    else if (!rep->failed) mc_report_text(rep, key, text, len, "kept");
    free(key);
}

static void mc_report_run(mc_report *rep)
{
    char *saved, *published, *root = mc_mods_root(), *links = NULL;
    if (root && sh_mb_record_get(root, SH_MODPUBLISH_LINKS_SECTION, &links) == 1 && links)
        rep->links = mpj_parse(links, strlen(links));
    free(links);
    AcquireSRWLockShared(&g_lock);
    saved = g_saved_dir ? sh_text(g_saved_dir) : sh_saved_maps_cloud_dir(0);
    published = g_published_dir ? sh_text(g_published_dir) : sh_saved_maps_cloud_dir(1);
    ReleaseSRWLockShared(&g_lock);
    (void)sh_saved_maps_each(mc_report_slot, rep, NULL);
    mc_report_dir(rep, saved, 0);
    mc_report_dir(rep, published, 1);
    (void)sh_cache_each_rawmap(mc_report_rawmap, rep);
    free(root);
    free(saved);
    free(published);
}

static int mc_use_compare(const void *a, const void *b)
{
    const mc_blob_use *x = a, *y = b;
    int c = strcmp(x->sha, y->sha);
    return c ? c : x->row < y->row ? -1 : x->row > y->row;
}

static void mc_report_sizes(mc_report *rep)
{
    size_t begin, end, i;
    if (!rep->nuses) return;
    qsort(rep->uses, rep->nuses, sizeof *rep->uses, mc_use_compare);
    for (begin = 0; begin < rep->nuses; begin = end) {
        const mc_blob_use *first = &rep->uses[begin];
        int shared = 0;
        for (end = begin + 1; end < rep->nuses && !strcmp(first->sha, rep->uses[end].sha); end++)
            if (_stricmp(rep->rows[first->row].map, rep->rows[rep->uses[end].row].map)) shared = 1;
        rep->total += first->bytes;
        for (i = begin; i < end; i++) {
            mc_report_row *row = &rep->rows[rep->uses[i].row];
            if (i != begin && rep->uses[i].row == rep->uses[i-1].row) continue;
            row->bytes += first->bytes;
            if (shared) row->shared += first->bytes;
        }
    }
}

static void mc_report_free(mc_report *rep)
{
    size_t i;
    for (i = 0; i < rep->nrows; i++) { free(rep->rows[i].map); free(rep->rows[i].name); }
    for (i = 0; i < rep->nunits; i++) mc_unit_free(&rep->units[i]);
    for (i = 0; i < rep->nslots; i++) free(rep->slot_items[i]);
    free(rep->slot_items);
    mpj_free(rep->links);
    free(rep->rows);
    free(rep->units);
    free(rep->uses);
}

static char *mc_storage_report(sh_cache_line_fn fn, void *context, int *lines)
{
    mc_report rep = {0};
    size_t i;
    char size[32], share[32], *summary;
    mc_report_run(&rep);
    if (rep.failed) { mc_report_free(&rep); return sh_text("Map content could not be read. Refresh to try again."); }
    mc_report_sizes(&rep);
    for (i = 0; fn && i < rep.nrows; i++) {
        mc_report_row *r = &rep.rows[i];
        const char *after = !r->complete ? " Some content is missing. Play this map online to get it." :
                            !r->editable ? " This mod has no editable content." : "";
        char *line;
        mc_size_text(size, sizeof size, r->bytes);
        mc_size_text(share, sizeof share, r->shared);
        line = sh_textf("A map you %s: %s, %zu object%s, %s%s%s%s.%s", r->kind, r->name, r->objects,
                        r->objects == 1 ? "" : "s", size, r->shared ? " (" : "", r->shared ? share : "",
                        r->shared ? " of it shared with other maps)" : "", after);
        if (line) { fn(context, line, r->complete && r->editable ? r->hash : ""); (*lines)++; }
        free(line);
    }
    mc_size_text(size, sizeof size, rep.total);
    summary = sh_textf("Map content: %s for %zu map%s.", size, rep.maps, rep.maps == 1 ? "" : "s");
    mc_report_free(&rep);
    return summary;
}

char *sh_cache_storage_line(void)
{
    return mc_storage_report(NULL, NULL, NULL);
}

int sh_cache_report(sh_cache_line_fn fn, void *context)
{
    int lines = 0;
    char *summary = mc_storage_report(fn, context, &lines);
    if (fn && summary) { fn(context, summary, NULL); lines++; }
    free(summary);
    return lines;
}

int sh_cache_sweep(int drop_played, const char *const *held, size_t held_count, sh_cache_sweep_stats *out)
{
    return mc_sweep_run(drop_played, held, held_count, 0, out);
}

int sh_cache_sweep_kept(int drop_played, sh_cache_sweep_stats *out)
{
    return sh_cache_sweep(drop_played, NULL, 0, out);
}

void sh_cache_preview_clear(sh_cache_sweep_stats *out)
{
    (void)mc_sweep_run(1, NULL, 0, 1, out);
}

/* The sweep at start and after a map is deleted or a mod uninstalled, off the calling thread. */
static DWORD WINAPI mc_sweep_thread(LPVOID unused)
{
    (void)unused;
    (void)sh_cache_sweep_kept(0, NULL);
    return 0;
}

void sh_cache_sweep_async(void)
{
    HANDLE h = CreateThread(NULL, 0, mc_sweep_thread, NULL, 0, NULL);
    if (h) CloseHandle(h);
}
/* Read a whole file (UTF-8 path) into memory; NULL when it cannot be read. */
static unsigned char *mc_read_all(const char *path, unsigned long long size, size_t *len)
{
    return sh_mb_read_file(path, (size_t)size + 1, len);
}

/* ---- Fast parallel unit archive packing & upload (in-memory stored ZIP + streaming SHA-256 + 4 pack workers) ---- */

#define MC_PACK_TARGET_BYTES  (28ull * 1024ull * 1024ull)
#define MC_PACK_THREADS       4

static uint32_t g_mc_crc_table[256];
static INIT_ONCE g_mc_crc_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK mc_crc_init(PINIT_ONCE once, PVOID p, PVOID *ctx)
{
    uint32_t i, k, c;
    (void)once; (void)p; (void)ctx;
    for (i = 0; i < 256; i++) {
        c = i;
        for (k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_mc_crc_table[i] = c;
    }
    return TRUE;
}

static uint32_t mc_crc32(const unsigned char *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    InitOnceExecuteOnce(&g_mc_crc_once, mc_crc_init, NULL, NULL);
    for (i = 0; i < n; i++) c = g_mc_crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static void mc_zput16(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void mc_zput32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}
static int mc_zascii(const char *s)
{
    for (; *s; s++) if ((unsigned char)*s >= 0x80) return 0;
    return 1;
}

typedef struct mc_pack_entry {
    const mc_file *file;
    char *src;
} mc_pack_entry;

typedef struct mc_pack_spec {
    size_t start, count;
    size_t zip_bytes;
    unsigned long long payload_bytes;
    unsigned long long done_bytes;
} mc_pack_spec;

/* Build one stored ZIP pack (`unit.json` + `entries[0..count-1]`) directly in memory while computing CRC-32 and
 * whole-ZIP SHA-256 in-stream (zero temp files, zero FlushFileBuffers, zero disk re-read). */
static unsigned char *mc_build_pack_zip(const char *manifest, size_t mlen, const mc_pack_entry *entries, size_t count,
                                        size_t *out_len, char out_sha[MODNET_HASH_HEX + 1], char **why)
{
    size_t total = 22, cd_size = 0, off = 0, cd_off, i;
    unsigned char *buf = NULL;
    uint32_t *crcs = NULL, *offs = NULL;
    unsigned *flags = NULL;
    sh_sha256 sha;

    *out_len = 0;
    total += (30 + 9 + mlen) + (46 + 9);
    cd_size += (46 + 9);
    for (i = 0; i < count; i++) {
        size_t nl = strlen(entries[i].file->path), sz = (size_t)entries[i].file->size;
        if (!nl || nl > 65535 || entries[i].file->size >= 0xFFFFFFFFull) {
            if (why && !*why) *why = sh_text("the upload could not be written");
            return NULL;
        }
        total += (30 + nl + sz) + (46 + nl);
        cd_size += (46 + nl);
    }
    buf = (unsigned char *)malloc(total);
    crcs = (uint32_t *)malloc((count + 1) * sizeof *crcs);
    offs = (uint32_t *)malloc((count + 1) * sizeof *offs);
    flags = (unsigned *)malloc((count + 1) * sizeof *flags);
    if (!buf || !crcs || !offs || !flags) {
        free(buf); free(crcs); free(offs); free(flags);
        if (why && !*why) *why = sh_text("out of memory");
        return NULL;
    }
    sh_sha256_init(&sha);

    /* Entry 0: unit.json */
    offs[0] = 0;
    flags[0] = 0;
    crcs[0] = mc_crc32((const unsigned char *)manifest, mlen);
    mc_zput32(buf + off, 0x04034b50u);
    mc_zput16(buf + off + 4, 20);
    mc_zput16(buf + off + 6, 0);
    mc_zput16(buf + off + 8, 0);
    mc_zput16(buf + off + 10, 0x0000u);
    mc_zput16(buf + off + 12, 0x0021u);
    mc_zput32(buf + off + 14, crcs[0]);
    mc_zput32(buf + off + 18, (uint32_t)mlen);
    mc_zput32(buf + off + 22, (uint32_t)mlen);
    mc_zput16(buf + off + 26, 9);
    mc_zput16(buf + off + 28, 0);
    memcpy(buf + off + 30, "unit.json", 9);
    memcpy(buf + off + 39, manifest, mlen);
    sh_sha256_update(&sha, buf + off, 39 + mlen);
    off += 39 + mlen;

    /* Entries 1..count: read directly from disk into their slice in `buf`. */
    for (i = 0; i < count; i++) {
        const mc_file *f = entries[i].file;
        size_t nl = strlen(f->path), sz = (size_t)f->size, got = 0, hdr_off = off, data_off = off + 30 + nl;
        wchar_t *ws = sh_mb_wpath(entries[i].src);
        HANDLE h = ws ? CreateFileW(ws, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                    OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL) : INVALID_HANDLE_VALUE;
        free(ws);
        if (h == INVALID_HANDLE_VALUE) {
            free(buf); free(crcs); free(offs); free(flags);
            if (why && !*why) *why = sh_textf("%s could not be read", f->path);
            return NULL;
        }
        while (got < sz) {
            DWORD want = (DWORD)((sz - got) > (1u << 22) ? (1u << 22) : (sz - got)), rd = 0;
            if (!ReadFile(h, buf + data_off + got, want, &rd, NULL) || rd == 0) break;
            got += rd;
        }
        if (got == sz) {
            BYTE extra;
            DWORD rd = 0;
            if (ReadFile(h, &extra, 1, &rd, NULL) && rd > 0) got++;
        }
        CloseHandle(h);
        if (got != sz) {
            free(buf); free(crcs); free(offs); free(flags);
            if (why && !*why) *why = sh_textf("%s could not be read", f->path);
            return NULL;
        }
        offs[i + 1] = (uint32_t)hdr_off;
        flags[i + 1] = mc_zascii(f->path) ? 0u : 0x0800u;
        crcs[i + 1] = mc_crc32(buf + data_off, sz);
        mc_zput32(buf + hdr_off, 0x04034b50u);
        mc_zput16(buf + hdr_off + 4, 20);
        mc_zput16(buf + hdr_off + 6, flags[i + 1]);
        mc_zput16(buf + hdr_off + 8, 0);
        mc_zput16(buf + hdr_off + 10, 0x0000u);
        mc_zput16(buf + hdr_off + 12, 0x0021u);
        mc_zput32(buf + hdr_off + 14, crcs[i + 1]);
        mc_zput32(buf + hdr_off + 18, (uint32_t)sz);
        mc_zput32(buf + hdr_off + 22, (uint32_t)sz);
        mc_zput16(buf + hdr_off + 26, (unsigned)nl);
        mc_zput16(buf + hdr_off + 28, 0);
        memcpy(buf + hdr_off + 30, f->path, nl);
        sh_sha256_update(&sha, buf + hdr_off, 30 + nl + sz);
        off = data_off + sz;
    }

    /* Central directory + EOCD */
    cd_off = off;
    for (i = 0; i <= count; i++) {
        const char *name = i == 0 ? "unit.json" : entries[i - 1].file->path;
        size_t nl = i == 0 ? 9 : strlen(name);
        uint32_t sz = (uint32_t)(i == 0 ? mlen : (size_t)entries[i - 1].file->size);
        mc_zput32(buf + off, 0x02014b50u);
        mc_zput16(buf + off + 4, 20);
        mc_zput16(buf + off + 6, 20);
        mc_zput16(buf + off + 8, flags[i]);
        mc_zput16(buf + off + 10, 0);
        mc_zput16(buf + off + 12, 0x0000u);
        mc_zput16(buf + off + 14, 0x0021u);
        mc_zput32(buf + off + 16, crcs[i]);
        mc_zput32(buf + off + 20, sz);
        mc_zput32(buf + off + 24, sz);
        mc_zput16(buf + off + 28, (unsigned)nl);
        mc_zput16(buf + off + 30, 0);
        mc_zput16(buf + off + 32, 0);
        mc_zput16(buf + off + 34, 0);
        mc_zput16(buf + off + 36, 0);
        mc_zput32(buf + off + 38, 0);
        mc_zput32(buf + off + 42, offs[i]);
        memcpy(buf + off + 46, name, nl);
        off += 46 + nl;
    }
    mc_zput32(buf + off, 0x06054b50u);
    mc_zput16(buf + off + 4, 0);
    mc_zput16(buf + off + 6, 0);
    mc_zput16(buf + off + 8, (unsigned)(count + 1));
    mc_zput16(buf + off + 10, (unsigned)(count + 1));
    mc_zput32(buf + off + 12, (uint32_t)cd_size);
    mc_zput32(buf + off + 16, (uint32_t)cd_off);
    mc_zput16(buf + off + 20, 0);
    off += 22;
    sh_sha256_update(&sha, buf + cd_off, cd_size + 22);
    sh_sha256_hex(&sha, out_sha, MODNET_HASH_HEX);
    free(crcs);
    free(offs);
    free(flags);
    *out_len = off;
    return buf;
}

typedef struct mc_pub_progress {
    const modnet_io *outer;
    CRITICAL_SECTION lock;
    unsigned long long total_bytes;
    unsigned long long base_done;
    unsigned long long cur_blob_done;
    unsigned long long high_done;
    mc_pack_spec *packs;
    size_t npacks;
} mc_pub_progress;

static void mc_pub_emit_locked(mc_pub_progress *p)
{
    unsigned long long sum = p->base_done + p->cur_blob_done;
    size_t i;
    if (!p->outer || !p->outer->progress || !p->total_bytes) return;
    for (i = 0; i < p->npacks; i++) sum += p->packs[i].done_bytes;
    if (sum > p->total_bytes) sum = p->total_bytes;
    if (sum < p->high_done) sum = p->high_done;
    else p->high_done = sum;
    p->outer->progress(p->outer->context, sum, p->total_bytes);
}

typedef struct mc_pack_pool {
    const char *hash;
    const char *manifest;
    size_t mlen;
    const mc_pack_entry *entries;
    mc_pack_spec *packs;
    size_t npacks;
    const modnet_signer *signer;
    const modnet_io *outer;
    mc_pub_progress *prog;
    volatile LONG next;
    volatile LONG stop;
    CRITICAL_SECTION lock;
    int err_code;
    char *err_why;
    unsigned requests, archives;
    unsigned long long bytes_sent;
} mc_pack_pool;

typedef struct mc_pack_slot {
    mc_pack_pool *pool;
    size_t idx;
} mc_pack_slot;

static void mc_pack_progress_fn(void *context, unsigned long long done, unsigned long long total)
{
    mc_pack_slot *s = (mc_pack_slot *)context;
    mc_pack_pool *pool = s->pool;
    mc_pub_progress *prog = pool->prog;
    unsigned long long weight = pool->packs[s->idx].payload_bytes, scaled = 0;
    if (!prog || !weight) return;
    if (total > 0) {
        if (done >= total) scaled = weight;
        else if (done <= (~0ull / weight)) scaled = (done * weight) / total;
        else scaled = (unsigned long long)((double)done * (double)weight / (double)total);
    } else {
        scaled = done < weight ? done : weight;
    }
    EnterCriticalSection(&prog->lock);
    if (scaled > prog->packs[s->idx].done_bytes) {
        prog->packs[s->idx].done_bytes = scaled;
        mc_pub_emit_locked(prog);
    }
    LeaveCriticalSection(&prog->lock);
}

static void mc_blob_pub_progress_fn(void *context, unsigned long long done, unsigned long long total)
{
    mc_pub_progress *prog = (mc_pub_progress *)context;
    (void)total;
    EnterCriticalSection(&prog->lock);
    if (done > prog->cur_blob_done) {
        prog->cur_blob_done = done;
        mc_pub_emit_locked(prog);
    }
    LeaveCriticalSection(&prog->lock);
}

static DWORD WINAPI mc_pack_worker(LPVOID context)
{
    mc_pack_pool *p = (mc_pack_pool *)context;
    for (;;) {
        LONG idx = InterlockedIncrement(&p->next) - 1;
        mc_pack_spec *sp;
        char zip_sha[MODNET_HASH_HEX + 1], *local_why = NULL;
        size_t zlen = 0;
        unsigned char *zbuf;
        mc_pack_slot slot;
        modnet_io pio;
        modnet_result pr;
        int now = 0, code;
        if (idx < 0 || (size_t)idx >= p->npacks || InterlockedCompareExchange(&p->stop, 0, 0)) break;
        sp = &p->packs[idx];
        zbuf = mc_build_pack_zip(p->manifest, p->mlen, p->entries + sp->start, sp->count, &zlen, zip_sha, &local_why);
        if (!zbuf) {
            EnterCriticalSection(&p->lock);
            if (p->err_code == MODNET_OK) {
                p->err_code = MODNET_E_ARG;
                p->err_why = local_why;
                local_why = NULL;
            }
            InterlockedExchange(&p->stop, 1);
            LeaveCriticalSection(&p->lock);
            free(local_why);
            break;
        }
        free(local_why);
        slot.pool = p;
        slot.idx = (size_t)idx;
        memset(&pio, 0, sizeof pio);
        if (p->outer) pio.cancel = p->outer->cancel;
        pio.progress = mc_pack_progress_fn;
        pio.context = &slot;
        memset(&pr, 0, sizeof pr);
        code = modnet_put_unit_archive_bytes(p->hash, zbuf, zlen, zip_sha, p->signer, &now, &pio, &pr);
        free(zbuf);
        EnterCriticalSection(&p->lock);
        p->requests += pr.requests;
        p->bytes_sent += pr.sent;
        if (code == MODNET_OK) {
            p->archives++;
        } else {
            if (p->err_code == MODNET_OK) {
                p->err_code = code;
                p->err_why = sh_text(pr.message ? pr.message : modnet_code_text(code));
            }
            InterlockedExchange(&p->stop, 1);
        }
        LeaveCriticalSection(&p->lock);
        if (code == MODNET_OK && p->prog) {
            EnterCriticalSection(&p->prog->lock);
            if (sp->payload_bytes > p->prog->packs[idx].done_bytes) {
                p->prog->packs[idx].done_bytes = sp->payload_bytes;
                mc_pub_emit_locked(p->prog);
            }
            LeaveCriticalSection(&p->prog->lock);
        }
    }
    return 0;
}

int sh_cache_publish_unit_known(const char *hash, const char (*known_missing)[MODNET_HASH_HEX + 1], size_t nknown,
                                int begun, const modnet_signer *signer, const modnet_io *io,
                                sh_cache_upload_stats *stats, char **why)
{
    mc_unit u;
    char (*owned_missing)[MODNET_HASH_HEX + 1] = NULL;
    const char (*active_missing)[MODNET_HASH_HEX + 1] = NULL;
    size_t nmissing = 0, i, f;
    size_t *file_slots = NULL, file_cap = 0;
    mc_sha_set seen_req = {0};
    mc_pack_entry *pack_entries = NULL, *big_entries = NULL;
    size_t npack_entries = 0, nbig_entries = 0;
    mc_pack_spec *packs = NULL;
    size_t npacks = 0;
    unsigned long long total_payload_bytes = 0;
    int held = 0, code = MODNET_OK;
    modnet_result r;
    sh_cache_upload_stats st;

    memset(&st, 0, sizeof st);
    memset(&r, 0, sizeof r);
    if (why) *why = NULL;
    sh_cache_hold_unit(hash);
    mc_unit_load(&u, hash);
    if (u.state == -1 || u.state == -2) {
        sh_cache_release_unit(hash);
        mc_unit_free(&u);
        if (why) *why = sh_text("the unit's manifest is not here");
        return MODNET_E_ARG;
    }
    if (!begun) {
        code = modnet_begin_unit(hash, u.bytes, u.len, signer, &held, &owned_missing, &nmissing, io, &r);
        st.requests += r.requests;
        if (code != MODNET_OK) goto done;
        if (held) { st.held = 1; goto done; }
        active_missing = (const char (*)[MODNET_HASH_HEX + 1])owned_missing;
    } else {
        active_missing = known_missing;
        nmissing = nknown;
    }

    if (nmissing > 0) {
        unsigned long long base = 30ull + 9ull + (unsigned long long)u.len + 46ull + 9ull + 256ull;
        /* O(1) sha -> file_index+1 hash map over u.files (first occurrence wins). */
        file_cap = 64;
        while (file_cap < u.nfiles * 2 + 16) file_cap *= 2;
        file_slots = (size_t *)calloc(file_cap, sizeof *file_slots);
        pack_entries = (mc_pack_entry *)calloc(nmissing, sizeof *pack_entries);
        big_entries = (mc_pack_entry *)calloc(nmissing, sizeof *big_entries);
        if (!file_slots || !pack_entries || !big_entries) { code = MODNET_E_NOMEM; goto done; }
        for (f = 0; f < u.nfiles; f++) {
            size_t mask = file_cap - 1, idx = mc_sha_hash(u.files[f].sha) & mask;
            while (file_slots[idx]) {
                if (!memcmp(u.files[file_slots[idx] - 1].sha, u.files[f].sha, SH_MB_HASH_HEX)) break;
                idx = (idx + 1) & mask;
            }
            if (!file_slots[idx]) file_slots[idx] = f + 1;
        }
        for (i = 0; i < nmissing; i++) {
            const mc_file *file = NULL;
            char *src = NULL;
            unsigned long long entry;
            int added = mc_sha_set_add(&seen_req, active_missing[i]);
            if (added < 0) { code = MODNET_E_NOMEM; goto done; }
            if (!added) continue;
            {
                size_t mask = file_cap - 1, idx = mc_sha_hash(active_missing[i]) & mask;
                while (file_slots[idx]) {
                    if (!memcmp(u.files[file_slots[idx] - 1].sha, active_missing[i], SH_MB_HASH_HEX)) {
                        file = &u.files[file_slots[idx] - 1];
                        break;
                    }
                    idx = (idx + 1) & mask;
                }
            }
            if (!file || !(src = mc_source_of(file->sha, file->size))) {
                code = MODNET_E_ARG;
                if (why) *why = sh_textf("%s is not on this computer", file ? file->path : "a file of the unit");
                free(src);
                goto done;
            }
            total_payload_bytes += file->size;
            entry = file->size + 76ull + 2ull * (unsigned long long)(file->path ? strlen(file->path) : 0) + 64ull;
            if (base + entry > MODNET_ONE_REQUEST_MAX) {
                big_entries[nbig_entries].file = file;
                big_entries[nbig_entries].src = src;
                nbig_entries++;
            } else {
                pack_entries[npack_entries].file = file;
                pack_entries[npack_entries].src = src;
                npack_entries++;
            }
        }

        /* Partition pack_entries into ~28 MiB packs (up to MODNET_ONE_REQUEST_MAX for single >28 MiB files). */
        if (npack_entries) {
            unsigned long long in_zip = 0;
            size_t cur_start = 0, cur_count = 0;
            unsigned long long cur_payload = 0;
            packs = (mc_pack_spec *)calloc(npack_entries, sizeof *packs);
            if (!packs) { code = MODNET_E_NOMEM; goto done; }
            for (i = 0; i < npack_entries; i++) {
                const mc_file *file = pack_entries[i].file;
                unsigned long long entry = file->size + 76ull + 2ull * (unsigned long long)strlen(file->path) + 64ull;
                unsigned long long limit = cur_count > 0 && in_zip + entry > MC_PACK_TARGET_BYTES ? MC_PACK_TARGET_BYTES
                                                                                                  : MODNET_ONE_REQUEST_MAX;
                if (cur_count > 0 && in_zip + entry > limit) {
                    packs[npacks].start = cur_start;
                    packs[npacks].count = cur_count;
                    packs[npacks].zip_bytes = (size_t)in_zip;
                    packs[npacks].payload_bytes = cur_payload;
                    npacks++;
                    cur_start = i;
                    cur_count = 0;
                    cur_payload = 0;
                    in_zip = 0;
                }
                if (cur_count == 0) in_zip = base;
                in_zip += entry;
                cur_payload += file->size;
                cur_count++;
            }
            if (cur_count > 0) {
                packs[npacks].start = cur_start;
                packs[npacks].count = cur_count;
                packs[npacks].zip_bytes = (size_t)in_zip;
                packs[npacks].payload_bytes = cur_payload;
                npacks++;
            }
        }

        {
            mc_pub_progress prog;
            memset(&prog, 0, sizeof prog);
            prog.outer = io;
            prog.total_bytes = total_payload_bytes;
            prog.packs = packs;
            prog.npacks = npacks;
            InitializeCriticalSection(&prog.lock);

            /* Large (>95 MiB) blobs upload via 4-thread parallel multipart modnet_put_blob. */
            for (i = 0; i < nbig_entries && code == MODNET_OK; i++) {
                modnet_io bio;
                memset(&bio, 0, sizeof bio);
                if (io) bio.cancel = io->cancel;
                bio.progress = mc_blob_pub_progress_fn;
                bio.context = &prog;
                EnterCriticalSection(&prog.lock);
                prog.cur_blob_done = 0;
                LeaveCriticalSection(&prog.lock);
                code = modnet_put_blob(big_entries[i].file->sha, big_entries[i].src, big_entries[i].file->size,
                                       signer, &bio, &r);
                st.requests += r.requests;
                st.bytes_sent += r.sent;
                st.parts += r.parts;
                if (code == MODNET_OK) {
                    EnterCriticalSection(&prog.lock);
                    prog.base_done += big_entries[i].file->size;
                    prog.cur_blob_done = 0;
                    mc_pub_emit_locked(&prog);
                    LeaveCriticalSection(&prog.lock);
                }
            }

            /* Upload stored ZIP packs across up to 4 parallel pack worker threads. */
            if (code == MODNET_OK && npacks > 0) {
                mc_pack_pool pool;
                HANDLE threads[MC_PACK_THREADS];
                DWORD started = 0, t;
                memset(&pool, 0, sizeof pool);
                pool.hash = hash;
                pool.manifest = u.bytes;
                pool.mlen = u.len;
                pool.entries = pack_entries;
                pool.packs = packs;
                pool.npacks = npacks;
                pool.signer = signer;
                pool.outer = io;
                pool.prog = &prog;
                InitializeCriticalSection(&pool.lock);
                for (t = 0; t < MC_PACK_THREADS && t < npacks; t++) {
                    threads[started] = CreateThread(NULL, 0, mc_pack_worker, &pool, 0, NULL);
                    if (threads[started]) started++;
                }
                if (!started) (void)mc_pack_worker(&pool);
                else WaitForMultipleObjects(started, threads, TRUE, INFINITE);
                for (t = 0; t < started; t++) CloseHandle(threads[t]);
                DeleteCriticalSection(&pool.lock);
                st.requests += pool.requests;
                st.bytes_sent += pool.bytes_sent;
                st.archives += pool.archives;
                if (pool.err_code != MODNET_OK) {
                    code = pool.err_code;
                    if (why && !*why && pool.err_why) { *why = pool.err_why; pool.err_why = NULL; }
                }
                free(pool.err_why);
            }
            DeleteCriticalSection(&prog.lock);
        }
    }

    if (code == MODNET_OK) {
        code = modnet_complete_unit(hash, signer, io, &r);
        st.requests += r.requests;
        if (code == MODNET_OK) {
            st.held = 1;
        } else if (begun && (code == MODNET_E_NOT_FOUND || code == MODNET_E_CONFLICT)) {
            /* Self-heal if the pre-begun pending record expired or a shared blob still needed re-upload. */
            mc_sha_set_free(&seen_req);
            free(file_slots);
            for (i = 0; pack_entries && i < npack_entries; i++) free(pack_entries[i].src);
            for (i = 0; big_entries && i < nbig_entries; i++) free(big_entries[i].src);
            free(pack_entries);
            free(big_entries);
            free(packs);
            free(owned_missing);
            mc_unit_free(&u);
            sh_cache_release_unit(hash);
            return sh_cache_publish_unit_known(hash, NULL, 0, 0, signer, io, stats, why);
        }
    }
done:
    sh_cache_release_unit(hash);
    if (code != MODNET_OK && why && !*why) *why = sh_text(r.message ? r.message : modnet_code_text(code));
    if (stats) *stats = st;
    mc_sha_set_free(&seen_req);
    free(file_slots);
    for (i = 0; pack_entries && i < npack_entries; i++) free(pack_entries[i].src);
    for (i = 0; big_entries && i < nbig_entries; i++) free(big_entries[i].src);
    free(pack_entries);
    free(big_entries);
    free(packs);
    free(owned_missing);
    mc_unit_free(&u);
    return code;
}

int sh_cache_publish_unit(const char *hash, const modnet_signer *signer, const modnet_io *io, sh_cache_upload_stats *stats,
                          char **why)
{
    return sh_cache_publish_units(&hash, 1, signer, io, stats, why);
}

int sh_cache_publish_units(const char *const *hashes, size_t n, const modnet_signer *signer, const modnet_io *io,
                           sh_cache_upload_stats *stats, char **why)
{
    modnet_begin_item *items;
    sh_transfer_plan *plan = NULL;
    int code = MODNET_OK;
    if (why) *why = NULL;
    if (stats) memset(stats, 0, sizeof *stats);
    if (!n) return MODNET_OK;
    if (!hashes) return MODNET_E_ARG;
    for (size_t i = 0; i < n; i++) if (!mc_hex64(hashes[i])) return MODNET_E_ARG;
    if (!(items = calloc(n, sizeof *items))) return MODNET_E_NOMEM;
    for (size_t i = 0; i < n; i++) {
        sh_cache_hold_unit(hashes[i]);
        items[i].hash = hashes[i];
        items[i].manifest = sh_cache_manifest(hashes[i], &items[i].len);
        if (!items[i].manifest) code = MODNET_E_ARG;
    }
    if (code) {
        if (why) *why = sh_text("the unit's manifest is not here");
    } else {
        code = sh_transfer_begin(items, n, signer, io, &plan, NULL, NULL, why);
        if (!code) code = sh_transfer_send(plan, signer, io, stats, why);
        else if (code == MODNET_E_NOT_FOUND) {
            for (size_t i = 0; i < n; i++) {
                sh_cache_upload_stats s = {0};
                code = sh_cache_publish_unit_known(hashes[i], NULL, 0, 0, signer, io, &s, why);
                if (stats) {
                    stats->requests += s.requests;
                    stats->archives += s.archives;
                    stats->parts += s.parts;
                    stats->bytes_sent += s.bytes_sent;
                    stats->held = s.held;
                }
                if (code) break;
            }
        }
    }
    sh_transfer_free(plan);
    for (size_t i = 0; i < n; i++) {
        free((void *)items[i].manifest);
        sh_cache_release_unit(hashes[i]);
    }
    free(items);
    return code;
}
