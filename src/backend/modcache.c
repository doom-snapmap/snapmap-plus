/* modcache.c -- see modcache.h. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modcache.h"
#include "mod_paths.h"
#include "composition_path.h"
#include "modmanifest.h"
#include "modpublish.h"
#include "modunit.h"
#include "modbundle.h"
#include "modserve.h"   /* SH_MODSERVE_STANDIN_DIR: the stand-in rows' folder */
#include "modauthor.h"  /* a unit's root as the engine names it, for its label */
#include "modprog.h"
#include "modzip.h"
#include "map_carrier.h"
#include "mp_json.h"
#include "standin_rows.h"
#include "decl_tree.h"
#include "grid_room.h"
#include "backend_log.h"
#include "saved_maps.h"
#include "../common/text.h"

static SRWLOCK g_lock = SRWLOCK_INIT;     /* the rows, the notices, the local index, the settings */
static SRWLOCK g_blob_fetch = SRWLOCK_INIT;   /* a file fetched alone: one at a time (sh_cache_prepare's threads) */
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
    if (ok && (w = sh_mb_wpath(dest)) != NULL) { SetFileAttributesW(w, FILE_ATTRIBUTE_READONLY); free(w); }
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
    ok = dir && path && mc_mkdirs(dir) && (mc_exists(path, NULL) || mc_write(path, bytes, len));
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

void sh_cache_local_changed(void)
{
    size_t i;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < g_nlocal; i++) free(g_local[i].path);
    free(g_local);
    g_local = NULL;
    g_nlocal = 0;
    g_local_ready = 0;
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

typedef struct mc_local_build_ctx { size_t cap; } mc_local_build_ctx;

static int mc_local_build_visit(const char *folder, void *context)
{
    mc_local_build_ctx *ctx = (mc_local_build_ctx *)context;
    sh_mb_bundle b;
    memset(&b, 0, sizeof b);
    if (sh_mb_load_folder(folder, &b) && b.validated) {
        size_t i;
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
            g_local[g_nlocal].size = f->size;
            g_local[g_nlocal].path = sh_mb_payload_path(folder, f->path);
            mc_slashes(g_local[g_nlocal].path);
            if (g_local[g_nlocal].path) g_nlocal++;
        }
    }
    sh_mb_free(&b);
    return 0;
}

/* Every built mod folder under the mods root (including organizing subfolders; never a dot folder or mods\maps\):
 * its carried files, by SHA-256. Called with the lock held exclusively. */
static void mc_local_build_locked(void)
{
    char *root = g_mods_root ? sh_text(g_mods_root) : (g_store_root && g_store_root() ? sh_text(g_store_root()) : NULL);
    mc_local_build_ctx ctx = { 0 };
    g_local_ready = 1;
    GetSystemTimeAsFileTime(&g_local_built_at);
    if (root) mc_walk_mods(root, 1, 0, mc_local_build_visit, &ctx);
    if (g_nlocal) qsort(g_local, g_nlocal, sizeof *g_local, mc_local_cmp);
    free(root);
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
static int mc_local_stale_locked(void)
{
    char *root = g_mods_root ? sh_text(g_mods_root) : (g_store_root && g_store_root() ? sh_text(g_store_root()) : NULL);
    int stale = 0;
    if (root) mc_walk_mods(root, 1, 0, mc_local_stale_visit, &stale);
    free(root);
    return stale;
}

/* A file of the list by SHA-256 and size, its bytes checked (malloc'd path), or NULL. Lock held exclusively. */
static char *mc_local_lookup_locked(const char *sha, unsigned long long size)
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
        if (g_local[idx].size == size && mc_local_verified(&g_local[idx]))
            return sh_text(g_local[idx].path);
    }
    return NULL;
}

static char *mc_local_find(const char *sha, unsigned long long size)
{
    char *out = NULL;
    sh_cache_local_fn fn;
    void *ctx;
    AcquireSRWLockShared(&g_lock);
    fn = g_local_fn;
    ctx = g_local_ctx;
    ReleaseSRWLockShared(&g_lock);
    if (fn) return fn(ctx, sha, size);
    AcquireSRWLockExclusive(&g_lock);
    if (!g_local_ready) mc_local_build_locked();
    out = mc_local_lookup_locked(sha, size);
    if (!out && mc_local_stale_locked()) {
        /* a folder built since the list was made (a Refresh or `sh_mods rescan` after boot) carries files
         * the list does not know: read the folders again once, then look again */
        size_t i;
        for (i = 0; i < g_nlocal; i++) free(g_local[i].path);
        free(g_local);
        g_local = NULL;
        g_nlocal = 0;
        mc_local_build_locked();
        out = mc_local_lookup_locked(sha, size);
    }
    ReleaseSRWLockExclusive(&g_lock);
    return out;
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
        f->source = mc_blob_sized_path(f->sha, f->size);
        f->cached = f->source != NULL;
        if (!f->cached) f->source = mc_local_find(f->sha, f->size);
        if (!f->source) { u->state = 0; u->nmissing++; u->bytes_missing += f->size; }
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

int sh_cache_composed(const char *chash, int *complete)
{
    mpj *side = mc_composition_info(chash);
    int here = side != NULL;
    if (complete) *complete = here && mpj_get(side, "complete")->b;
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

/* The source of a composition's files: path -> blob or local file. */
typedef struct mc_src { mc_unit *units; size_t n; } mc_src;

static char *mc_compose_source(void *context, const char *path)
{
    const mc_src *s = (const mc_src *)context;
    size_t u, f;
    for (u = 0; u < s->n; u++) {
        if (s->units[u].state != 1) continue;
        for (f = 0; f < s->units[u].nfiles; f++)
            if (!strcmp(s->units[u].files[f].path, path)) return sh_text(s->units[u].files[f].source);
    }
    return NULL;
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
        free(row->modules);
        row->modules = out;
    }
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
    sh_text_append_str(&t, "],\"absent\":[");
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

static int mc_side_same(const mpj *j, const mc_unit *units, const mc_row *r)
{
    const mpj *u = mpj_get(j, "units");
    size_t i, present = 0;
    if (!u || u->type != MPJ_ARR || !mc_side_shapes_same(j, r)) return 0;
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

/* Write the view <chash>.v-<generation> (composition_path.h) of the composition whose folder of files is `folder`
 * and whose build is `b` (both NULL: a row with nothing here). Every file is the blob of its hash: one that is no
 * blob yet is copied into the blob store, from the local mod's file the unit was found in (`src`) or from `folder`
 * (a stand-in's text, a file only the folder has). No file of `folder` or of a mod is moved or changed. 1 written;
 * 0 with *why. */
static int mc_view_write(const char *chash, const char *generation, const char *folder, const sh_mb_bundle *b,
                         const mc_src *src, char **why)
{
    sh_text_buf t = {0};
    char num[64], *path = NULL, *manifest = NULL;
    unsigned char *modjson = NULL;
    size_t ml = 0, bl = 0, i;
    int ok = 0;
    sh_text_append_str(&t, "snapmap-plus view 1\n");
    if (folder && b) {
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
            char *blob, *source;
            int have;
            if (f->stock || f->absent || !f->path || !mc_hex64(f->blob)) continue;
            blob = mc_blob_sized_path(f->blob, f->size);
            have = blob != NULL;
            free(blob);
            source = src ? mc_compose_source((void *)src, f->path) : NULL;
            if (!have) {
                /* A unit's file found in a local mod's folder, or a file only this folder has: a copy of its bytes
                 * goes into the blob store, checked against the hash as it is stored. The file itself stays where
                 * it is (a mod's file is its author's to change; a blob never changes). */
                char *from = source ? sh_text(source) : sh_textf("%s\\%s", folder, f->path), *p;
                char *part = mc_path("partial"), *tmp = mc_path("partial\\%s.copy-%lu", f->blob, GetCurrentThreadId());
                wchar_t *wf, *wt;
                int put = 0;
                for (p = from; p && *p; p++) if (*p == '/') *p = '\\';
                wf = from ? sh_mb_wpath(from) : NULL;
                wt = tmp ? sh_mb_wpath(tmp) : NULL;
                if (wf && wt && part && mc_mkdirs(part) && CopyFileW(wf, wt, FALSE)) {
                    SetFileAttributesW(wt, FILE_ATTRIBUTE_NORMAL);
                    /* mc_view_write already holds g_disk shared; avoid recursive SRWLOCK acquire. */
                    put = mc_put_blob_verify(tmp, f->blob, f->size) && mc_put_blob_locked(tmp, f->blob, f->size);
                }
                free(wf);
                free(wt);
                free(from);
                free(part);
                free(tmp);
                if (!put) {
                    if (why && !*why) *why = sh_textf("%s could not be kept in the content cache", f->path);
                    free(source);
                    goto done;
                }
            }
            if (!source) {
                /* no unit carries it: the view keeps its blob */
                sh_text_append_str(&t, "T ");
                sh_text_append_str(&t, f->blob);
                sh_text_append_str(&t, "\n");
            }
            free(source);
        }
    }
    path = mc_path("served\\%s.v-%s", chash, generation);
    ok = !t.oom && path && mc_write(path, t.p, t.n);
    if (!ok && why && !*why) *why = sh_text("the composition's view could not be written");
done:
    free(path);
    free(modjson);
    free(manifest);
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
                           enum mc_compose_mode mode, int *changed)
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
    if (here && had_complete && !check_modules) { ok = 1; goto record; }
    if (here && !had_complete && mode == MC_PUBLISHED_PROBE) {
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

    stock = !strcmp(snapshot.salt, SH_MODMANIFEST_STOCK_SALT);
    units = snapshot.n ? (mc_unit *)calloc(snapshot.n, sizeof *units) : NULL;
    manifests = snapshot.n ? (const char **)calloc(snapshot.n, sizeof *manifests) : NULL;
    lens = snapshot.n ? (size_t *)calloc(snapshot.n, sizeof *lens) : NULL;
    if (snapshot.n && (!units || !manifests || !lens)) { reason = sh_text("out of memory"); goto done; }
    for (i = 0; i < snapshot.n; i++) {
        /* The engine first reads published map metadata on its main thread. Its launch worker prepares the full
         * row before Play; this probe only needs the same safe palette used by a player with an empty cache. */
        if (mode == MC_PUBLISHED_PROBE && !had_complete) {
            strcpy_s(units[i].hash, sizeof units[i].hash, snapshot.units[i]);
            units[i].state = -1;
        } else mc_unit_load(&units[i], snapshot.units[i]);
        if (units[i].state == 1 && !mc_product_ok(&units[i])) units[i].state = -2;
        /* A stock unit is DOOM's own files: one whose files differ on this computer stands in, the others play. */
        if (units[i].state == 1 && stock && !mc_game_ok(&units[i])) units[i].state = -3;
        if (units[i].state == 1) { manifests[nm] = units[i].bytes; lens[nm] = units[i].len; nm++; continue; }
        complete = 0;
        units[i].cause = units[i].state == -2 ? SH_CACHE_ABSENT_NEWER : units[i].state == -3 ? SH_CACHE_ABSENT_GAME :
                         (causes && causes[i]) ? causes[i] : 0;
        if (!units[i].root) units[i].root = sh_text(snapshot.roots[i]);
    }
    /* A row of no units (a local row whose folder is not here): every object the map places under its namespace
     * stands in. */
    if (!snapshot.n || snapshot.unavailable) complete = 0;
    if (mode != MC_PREFAB) mc_module_marks(units, snapshot.n, snapshot.salt, snapshot.modules);
    if (here && had_complete) { complete = ok = 1; goto record; }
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
        /* Nothing of the row is here and nothing stands in (an absent module): the row serves nothing. */
        complete = 0;
        AcquireSRWLockShared(&g_disk);
        viewed = mc_view_write(chash, generation, NULL, NULL, NULL, &reason);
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
    src.units = units;
    src.n = snapshot.n;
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
    /* The composition is its view: the build just made, over the cache's own files. The laid-out copy goes. */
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
    if (current && (mpj_get(current, "complete")->b || mode == MC_PUBLISHED_PROBE)) {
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
                int local_cause = snapshot.broken == SH_MODMANIFEST_LOCAL_REFUSED ? SH_CACHE_ABSENT_REFUSED :
                                  snapshot.broken == SH_MODMANIFEST_LOCAL_STALE ? SH_CACHE_ABSENT_STALE :
                                  snapshot.broken == SH_MODMANIFEST_LOCAL_LACKS ? SH_CACHE_ABSENT_LACKED
                                  : snapshot.broken ? SH_CACHE_ABSENT_BROKEN : SH_CACHE_ABSENT_LOCAL;
                for (i = 0; !read && snapshot.pinfo && i < snapshot.nplaced; i++) read |= snapshot.pinfo[i].known;
                r->absent = (mc_absent *)calloc(snapshot.nplaced + snapshot.nplaced_modules + 1, sizeof *r->absent);
                for (i = 0; r->absent && i < snapshot.nplaced; i++) {
                    if (read && !snapshot.pinfo[i].known) continue;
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

static int mc_compose(const char *chash, const int *causes, int cause, char **why, int *built, enum mc_compose_mode mode)
{
    int changed, ok;
    do {
        changed = 0;
        ok = mc_compose_once(chash, causes, cause, why, built, mode, &changed);
    } while (changed);
    return ok;
}

int sh_cache_compose_now(const char *chash, int cause, char **why)
{
    return mc_compose(chash, NULL, cause ? cause : SH_CACHE_ABSENT_OFFLINE, why, NULL, MC_LOAD);
}

static int mc_fetch_row(const mc_row *snapshot, const modnet_io *io, int *causes);
static int mc_row_snapshot_units(const char *chash, mc_row *snapshot);

int sh_cache_prepare_prefab(const sh_modmanifest_list *rows, const modnet_io *io, char **why)
{
    int made = 0, ok = 1;
    if (why) *why = NULL;
    for (size_t i = 0; rows && i < rows->count && ok; i++) {
        mc_row snapshot;
        int built = 0, complete = 0, *causes = NULL;
        if (!(sh_cache_composed(rows->rows[i].build, &complete) && complete) && mc_row_snapshot_units(rows->rows[i].build, &snapshot)) {
            /* What is not here comes from the store by its hash, as for a map's row. */
            int code = MODNET_E_NOMEM;
            causes = snapshot.n ? (int *)calloc(snapshot.n, sizeof *causes) : NULL;
            if (!snapshot.n || causes) code = mc_fetch_row(&snapshot, io, causes);
            free(snapshot.units);
            if (code != MODNET_OK) {
                if (why) *why = sh_text(code == MODNET_E_CANCELLED ? "its download was cancelled" : "Snapmap+ ran out of memory");
                free(causes);
                ok = 0;
                break;
            }
        }
        ok = mc_compose(rows->rows[i].build, causes, 0, why, &built, MC_PREFAB);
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
    if (attempt < 0 || attempt >= 4) return -1;
    switch (code) {
    case MODNET_E_NET: case MODNET_E_TIMEOUT: case MODNET_E_RATE: case MODNET_E_UNAVAILABLE:
        return 250 << attempt;   /* 250, 500, 1000, 2000 ms */
    default:
        return -1;
    }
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
            Sleep((DWORD)wait);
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

/* The archive of a held unit (one request): unit.json first, then the files this computer lacks (every file
 * when its manifest is not here or it lacks all, else those a mask names, bit i being the manifest's file i). A
 * transfer the network broke is resumed; the manifest is checked against the unit's hash and each file against
 * its SHA-256. 0, a cause, or -1 cancelled. */
static int mc_fetch_archive(mc_unit *u, const char *hash, const modnet_io *io)
{
    unsigned char *mask = NULL;
    size_t mask_len = 0, f, lacking = 0;
    char *dir = mc_path("partial"), *part = NULL, *cause_text = NULL;
    unsigned long long have = 0, started = GetTickCount64();
    modnet_result r;
    sh_zip_reader z;
    size_t stored = 0;
    int code = MODNET_OK, cause = 0, net = 0;
    if (u->state == 0 && u->nfiles) {
        mask_len = (u->nfiles + 7) / 8;
        if ((mask = (unsigned char *)calloc(mask_len, 1)) == NULL) { free(dir); return SH_CACHE_ABSENT_DISK; }
        for (f = 0; f < u->nfiles; f++) {
            char *src = mc_source_of(u->files[f].sha, u->files[f].size);
            if (src) { free(src); continue; }
            mask[f >> 3] |= (unsigned char)(1u << (f & 7));
            lacking++;
        }
        if (lacking == u->nfiles) { free(mask); mask = NULL; mask_len = 0; }   /* every file: no mask */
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
        Sleep((DWORD)wait);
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
        char *tmp, *src = mc_source_of(u->files[f].sha, u->files[f].size);
        if (src) { free(src); continue; }
        if ((idx = sh_zip_reader_find(&z, u->files[f].path)) < 0) continue;
        bytes = sh_zip_reader_read(&z, idx, (size_t)u->files[f].size + 1, &len, &cause_text);
        free(cause_text);
        cause_text = NULL;
        if (!bytes) continue;
        tmp = mc_path("partial\\%s.%lu.part", u->files[f].sha, GetCurrentThreadId());
        if (!tmp || !mc_write(tmp, bytes, len)) cause = SH_CACHE_ABSENT_DISK;
        else if (sh_cache_put_blob(tmp, u->files[f].sha, u->files[f].size)) stored++;
        free(tmp);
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
    free(mask);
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
    int i, ok = 1;
    for (i = 0; ok && game && game->type == MPJ_ARR && i < game->n; i++) {
        const mpj *p = mpj_get(game->items[i], "path"), *s = mpj_get(game->items[i], "sha256"), *src = mpj_get(game->items[i], "source");
        unsigned long long size = 0;
        if (!p || p->type != MPJ_STR || !s || s->type != MPJ_STR) continue;
        if (src && src->type == MPJ_STR && !sh_cache_pointer_checked(src->text)) continue;   /* the product's own */
        {
            char *cause = NULL;
            int v = sh_mb_stock_verify(p->text, s->text, &size, p->text, &cause);
            free(cause);
            if (v == SH_MB_STOCK_ABSENT || v == SH_MB_STOCK_MISMATCH) ok = 0;   /* unreadable: the composition says */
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

/* A file the cache lacks that a local mod holds with those bytes: copied into files\ (checked as any blob), so a
 * release folder links the cache's bytes and never a mod folder's. 1 held. */
static int mc_import_local(const mc_file *f)
{
    char *from = mc_local_find(f->sha, f->size), *part = NULL, *dir = mc_path("partial");
    wchar_t *wf = NULL, *wp = NULL;
    int ok = 0;
    if (from && dir && mc_mkdirs(dir) && (part = mc_path("partial\\%s.%lu.local", f->sha, GetCurrentThreadId())) != NULL &&
        (wf = sh_mb_wpath(from)) != NULL && (wp = sh_mb_wpath(part)) != NULL && CopyFileW(wf, wp, FALSE)) {
        SetFileAttributesW(wp, FILE_ATTRIBUTE_NORMAL);
        ok = sh_cache_put_blob(part, f->sha, f->size);
    }
    free(from);
    free(dir);
    free(part);
    free(wf);
    free(wp);
    return ok;
}

int sh_cache_fetch_unit(const char *hash, const modnet_io *io, sh_cache_fetch_stats *st)
{
    mc_unit u;
    mc_unit_progress pr;
    modnet_io one;
    size_t f, lacking = 0;
    int cause = 0;
    if (st) memset(st, 0, sizeof *st);
    if (!mc_hex64(hash)) return SH_CACHE_ABSENT_NOT_IN_STORE;
    sh_cache_hold_unit(hash);
    mc_unit_load(&u, hash);
    if (u.state == -1) {
        /* The manifest first, by two ranges of the unit's archive: what follows asks only for what is not here. */
        char *m = NULL;
        size_t len = 0;
        modnet_result r;
        int code = modnet_get_unit_manifest(hash, &m, &len, io, &r);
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
    memset(&one, 0, sizeof one);
    if (io) one.cancel = io->cancel;
    one.progress = mc_unit_progress_fn;
    one.context = &pr;
    if (lacking && lacking <= SH_CACHE_PER_BLOB_MAX) {
        /* A few files: each alone, resumed from partial\ and checked (the request a published map's row makes). */
        for (f = 0; f < u.nfiles && !cause; f++) {
            char *have = mc_blob_sized_path(u.files[f].sha, u.files[f].size);
            if (have) { free(have); continue; }
            AcquireSRWLockExclusive(&g_blob_fetch);
            have = mc_blob_sized_path(u.files[f].sha, u.files[f].size);
            cause = have ? 0 : mc_fetch_blob(u.files[f].sha, u.files[f].size, &one);
            ReleaseSRWLockExclusive(&g_blob_fetch);
            if (!have && !cause && st) { st->fetched++; st->bytes += u.files[f].size; }
            free(have);
            pr.base += u.files[f].size;
        }
    } else if (lacking) {
        /* Many files: one archive of those this computer lacks (a mask), resumed from partial\. */
        unsigned long long lacking_bytes = pr.total >= pr.base ? pr.total - pr.base : 0;
        cause = mc_fetch_archive(&u, hash, &one);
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

/* The held units of a row fetched on up to four threads: each takes the next unit, fetches its archive (and
 * alone any file the archive lacked) and records its cause. Progress is the sum of every transfer, reported to the
 * caller's callback under one lock. */
#define MC_FETCH_AT_ONCE 4
typedef struct mc_fetch_pool {
    const char (*units)[SH_MB_HASH_HEX + 1];
    const size_t *todo;
    size_t ntodo;
    volatile LONG next;
    int *causes;
    const modnet_io *outer;
    CRITICAL_SECTION lock;
    unsigned long long done[MC_FETCH_AT_ONCE * 4], total[MC_FETCH_AT_ONCE * 4];   /* per unit slot, mod the table */
    volatile LONG cancelled;
} mc_fetch_pool;

typedef struct mc_fetch_slot { mc_fetch_pool *pool; size_t slot; } mc_fetch_slot;

static void mc_fetch_progress(void *context, unsigned long long done, unsigned long long total)
{
    mc_fetch_slot *s = (mc_fetch_slot *)context;
    mc_fetch_pool *p = s->pool;
    unsigned long long sum = 0, all = 0;
    size_t k;
    EnterCriticalSection(&p->lock);
    p->done[s->slot] = done;
    if (total > p->total[s->slot]) p->total[s->slot] = total;
    for (k = 0; k < sizeof p->done / sizeof p->done[0]; k++) { sum += p->done[k]; all += p->total[k]; }
    if (p->outer && p->outer->progress) p->outer->progress(p->outer->context, sum, all);
    LeaveCriticalSection(&p->lock);
}

static DWORD WINAPI mc_fetch_worker(LPVOID context)
{
    mc_fetch_pool *p = (mc_fetch_pool *)context;
    for (;;) {
        LONG n = InterlockedIncrement(&p->next) - 1;
        size_t i, f;
        mc_unit u;
        mc_fetch_slot slot;
        modnet_io io;
        int c;
        if (n < 0 || (size_t)n >= p->ntodo || InterlockedCompareExchange(&p->cancelled, 0, 0)) break;
        i = p->todo[n];
        slot.pool = p;
        slot.slot = (size_t)n % (sizeof p->done / sizeof p->done[0]);
        memset(&io, 0, sizeof io);
        if (p->outer) io.cancel = p->outer->cancel;
        io.progress = mc_fetch_progress;
        io.context = &slot;
        mc_unit_load(&u, p->units[i]);
        /* Its manifest's checks first when it is here; else the archive brings it and they follow. */
        if (u.state == -2) { p->causes[i] = SH_CACHE_ABSENT_NEWER; mc_unit_free(&u); continue; }
        if (u.state >= 0 && !mc_product_ok(&u)) { p->causes[i] = SH_CACHE_ABSENT_NEWER; mc_unit_free(&u); continue; }
        if (u.state >= 0 && !mc_game_ok(&u)) { p->causes[i] = SH_CACHE_ABSENT_GAME; mc_unit_free(&u); continue; }
        if (u.state != 1) {
            c = mc_fetch_archive(&u, p->units[i], &io);
            if (c < 0) { InterlockedExchange(&p->cancelled, 1); mc_unit_free(&u); break; }
            if (c) p->causes[i] = c;
            else if (u.state == -2) p->causes[i] = SH_CACHE_ABSENT_NEWER;
            else if (!mc_product_ok(&u)) p->causes[i] = SH_CACHE_ABSENT_NEWER;
            else if (!mc_game_ok(&u)) p->causes[i] = SH_CACHE_ABSENT_GAME;
            /* An entry the archive lacked or that did not check: fetched alone (a repair, a few files), one at a time
             * across the threads, since two units may lack the same file. */
            for (f = 0; !p->causes[i] && u.state >= 0 && f < u.nfiles; f++) {
                char *src = mc_source_of(u.files[f].sha, u.files[f].size);
                if (src) { free(src); continue; }
                AcquireSRWLockExclusive(&g_blob_fetch);
                src = mc_source_of(u.files[f].sha, u.files[f].size);
                c = src ? 0 : mc_fetch_blob(u.files[f].sha, u.files[f].size, &io);
                ReleaseSRWLockExclusive(&g_blob_fetch);
                free(src);
                if (c < 0) { InterlockedExchange(&p->cancelled, 1); break; }
                if (c) p->causes[i] = c;
            }
        }
        mc_unit_free(&u);
        if (InterlockedCompareExchange(&p->cancelled, 0, 0)) break;
    }
    return 0;
}

/* The units and identity of the noted row `chash` (snapshot->units malloc'd; the caller frees it). 0 when no map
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
            snapshot->units = row->n ? calloc(row->n, sizeof *snapshot->units) : NULL;
            for (i = 0; snapshot->units && i < row->n; i++)
                strcpy_s(snapshot->units[i], sizeof snapshot->units[i], row->units[i]);
            strcpy_s(snapshot->chash, sizeof snapshot->chash, row->chash);
        }
    }
    ReleaseSRWLockShared(&g_lock);
    if (known && snapshot->n && !snapshot->units) { snapshot->n = 0; known = 0; }
    return known;
}

/* The one fetch, for a map's row and a prefab's: ask the store about the row's units that are not here (held,
 * missing, removed), then download the held ones, four at a time. causes[i] (one per unit, zeroed by the caller)
 * gets the absence cause of each unit that stayed absent. MODNET_OK, or MODNET_E_CANCELLED or MODNET_E_NOMEM. */
static int mc_fetch_row(const mc_row *snapshot, const modnet_io *io, int *causes)
{
    const char **want = NULL;
    int *states = NULL, code = MODNET_OK, st;
    size_t i, w = 0, nwant = 0, *todo = NULL, ntodo = 0;
    modnet_result r;
    if (!snapshot->n) return MODNET_OK;
    for (i = 0; i < snapshot->n; i++) sh_cache_hold_unit(snapshot->units[i]);
    want = (const char **)calloc(snapshot->n, sizeof *want);
    states = (int *)calloc(snapshot->n, sizeof *states);
    todo = (size_t *)calloc(snapshot->n, sizeof *todo);
    if (!want || !states || !todo) { code = MODNET_E_NOMEM; goto done; }
    for (i = 0; i < snapshot->n; i++)
        if (sh_cache_unit_state(snapshot->units[i], NULL, NULL, NULL) != 1) want[nwant++] = snapshot->units[i];
    if (!nwant) goto done;
    st = modnet_unit_status(want, nwant, states, io, &r);
    for (i = 0; i < snapshot->n; i++) {
        int state;
        if (w >= nwant || want[w] != snapshot->units[i]) continue;
        state = states[w++];
        if (st != MODNET_OK) {
            causes[i] = st == MODNET_E_CANCELLED ? SH_CACHE_ABSENT_UNREACHABLE : mc_net_cause(st, &r);
            mc_logf("MODS: content: the store's state of unit %.16s was not read (%s; HTTP %d)", snapshot->units[i],
                    r.message ? r.message : modnet_code_text(st), r.status);
            continue;
        }
        if (state == MODNET_UNIT_REMOVED) { causes[i] = SH_CACHE_ABSENT_REMOVED; continue; }
        if (state == MODNET_UNIT_MISSING) {
            /* Not in the store: what is here may still compose it (a local mod's files and the manifest). */
            causes[i] = SH_CACHE_ABSENT_NOT_IN_STORE;
            continue;
        }
        todo[ntodo++] = i;
    }
    if (ntodo) {
        mc_fetch_pool pool;
        HANDLE threads[MC_FETCH_AT_ONCE];
        DWORD started = 0, t;
        memset(&pool, 0, sizeof pool);
        pool.units = (const char (*)[SH_MB_HASH_HEX + 1])snapshot->units;
        pool.todo = todo;
        pool.ntodo = ntodo;
        pool.causes = causes;
        pool.outer = io;
        InitializeCriticalSection(&pool.lock);
        for (t = 0; t < MC_FETCH_AT_ONCE && t < ntodo; t++) {
            threads[started] = CreateThread(NULL, 0, mc_fetch_worker, &pool, 0, NULL);
            if (threads[started]) started++;
        }
        if (!started) (void)mc_fetch_worker(&pool);   /* no thread could start: this one fetches them */
        else WaitForMultipleObjects(started, threads, TRUE, INFINITE);
        for (t = 0; t < started; t++) CloseHandle(threads[t]);
        DeleteCriticalSection(&pool.lock);
        if (pool.cancelled) code = MODNET_E_CANCELLED;
    }
done:
    for (i = 0; i < snapshot->n; i++) sh_cache_release_unit(snapshot->units[i]);
    free((void *)want);
    free(states);
    free(todo);
    return code;
}

int sh_cache_prepare(const char *chash, const modnet_io *io)
{
    mc_row snapshot;
    int *causes = NULL;
    int code = MODNET_OK, ok, check_modules = 0;
    char *why = NULL;

    if (!mc_row_snapshot_units(chash, &snapshot)) return -1;
    AcquireSRWLockShared(&g_lock);
    {
        const mc_row *row = mc_row_find_locked(chash);
        check_modules = row && row->modules && strcmp(row->modules, "[]");
    }
    ReleaseSRWLockShared(&g_lock);
    if (!check_modules && sh_cache_composed(chash, &ok) && ok) {
        ok = mc_compose(chash, NULL, SH_CACHE_ABSENT_OFFLINE, &why, NULL, MC_LOAD);
        code = ok ? MODNET_OK : -1;
        goto done;
    }
    causes = snapshot.n ? (int *)calloc(snapshot.n, sizeof *causes) : NULL;
    if (snapshot.n && !causes) { code = MODNET_E_NOMEM; goto done; }
    if ((code = mc_fetch_row(&snapshot, io, causes)) != MODNET_OK) goto done;
    ok = mc_compose(chash, causes, SH_CACHE_ABSENT_UNREACHABLE, &why, NULL, MC_LOAD);
    if (!ok) { mc_logf("MODS: content: the map's row could not be composed: %s", why ? why : "?"); code = -1; }
done:
    free(why);
    free(causes);
    free(snapshot.units);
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
    sh_cache_local_changed(); /* the local mods' files as they are now (a Refresh may have rebuilt them) */
    sh_cache_note_rows(rows, placed, count);
    for (i = 0; i < rows->count; i++) {
        char *why = NULL;
        int built = 0;
        if (!rows->rows[i].pinned) continue;
        /* Cheap when nothing changed; a stand-in composition whose units are all here now is composed in full. */
        enum mc_compose_mode mode = t_published_probe && rows->rows[i].unit_count ? MC_PUBLISHED_PROBE : MC_LOAD;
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

int sh_cache_stock_unit(const char *name, char unit[SH_MODMANIFEST_HASH_CAP])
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
        if (stock == 1) manifest = sh_textn(g_stock_memo[i].manifest, g_stock_memo[i].len), len = g_stock_memo[i].len;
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
    if (stock == 1 && !sh_cache_put_manifest(unit, manifest, len)) stock = -1;
    free(manifest);
    return stock;
}

void sh_cache_stock_ready(const sh_modmanifest_list *rows)
{
    size_t i;
    int made = 0;
    if (!rows) return;
    sh_cache_note_rows(rows, NULL, 0);
    for (i = 0; i < rows->count; i++) {
        char *why = NULL;
        int built = 0;
        if (!rows->rows[i].pinned) continue;
        if (mc_compose(rows->rows[i].build, NULL, SH_CACHE_ABSENT_OFFLINE, &why, &built, MC_LOAD) && built) made = 1;
        free(why);
    }
    if (made && g_rescan) (void)g_rescan();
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

/* What the kept maps use: every unit and composition their pinned rows name. A kept map whose text is
 * there and does not read (a file that cannot be opened, a slot that does not decode, a row that does not parse) is
 * counted in `unreadable`: what it uses is unknown, so the sweep removes nothing while there is one. */
typedef struct mc_kept { mc_set units, comps; size_t maps, unreadable; } mc_kept;

static void mc_kept_text(mc_kept *k, const char *text, size_t len)
{
    size_t i, u, pinned = 0;
    unsigned rejected = 0;
    sh_modmanifest_list rows;
    memset(&rows, 0, sizeof rows);
    {
        sh_carrier_view member;
        if (!sh_carrier_view_read(text, len, &member)) { k->unreadable++; return; }
        if (member.format == 1) return;   /* A released earlier version's map: it named whole builds, never a unit. */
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

/* Every map text (*.decl) of one of the game's map folders. */
static void mc_kept_dir(mc_kept *k, const char *dir)
{
    char **names;
    size_t n, i;
    int failed = 0;
    if (!dir) { k->unreadable++; return; }
    names = mc_list_ex(dir, "*.decl", 0, &n, &failed);
    if (failed) k->unreadable++;
    for (i = 0; names && i < n; i++) {
        size_t len = 0;
        char *path;
        unsigned char *text;
        path = sh_textf("%s\\%s", dir, names[i]);
        text = path ? sh_mb_read_file(path, (size_t)1 << 31, &len) : NULL;
        if (text) mc_kept_text(k, (const char *)text, len);
        else k->unreadable++;
        free(text);
        free(path);
    }
    mc_list_free(names, names ? n : 0);
}

static void mc_kept_slot(void *context, const char *local_id, const char *item_id, const char *text, size_t len)
{
    (void)local_id;
    (void)item_id;
    mc_kept_text((mc_kept *)context, text, len);
}

/* The kept maps: the player's local saves (My Maps slots, the only copy of a map saved offline), the cloud
 * copies of saved maps, and, unless `drop_played`, the published maps the game keeps. */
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
    mc_kept_dir(k, saved);
    if (!drop_played) mc_kept_dir(k, published);
    free(saved);
    free(published);
}

#define MC_PARTIAL_IDLE_S 3600ull   /* a partial download nobody wrote for this long is not running */

static sh_cache_held_fn g_held, g_held_releases;

static int mc_sweep_run(int drop_played, const char *const *held, size_t held_count, int include_providers,
                        sh_cache_sweep_stats *out)
{
    mc_kept kept;
    mc_set blobs = { 0 };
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
    if (g_library) {
        sh_modmanifest_list library = {0};
        if (!g_library(&library)) kept.unreadable++;
        for (i = 0; i < library.count; i++) {
            const sh_modmanifest_row *r = &library.rows[i];
            mc_set_add(&kept.comps, r->build);
            for (size_t k = 0; k < r->unit_count; k++) mc_set_add(&kept.units, r->units[k]);
        }
        sh_modmanifest_list_free(&library);
    }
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
    for (i = 0; held && i < held_count; i++) mc_set_add(&kept.units, held[i]);
    st.maps = kept.maps;
    if (kept.unreadable) {
        /* A kept map that does not read may use any unit here: nothing is removed until it reads. */
        mc_logf("MODS: content: the sweep removed nothing because it could not read every kept map or prefab (%zu unreadable)",
                kept.unreadable);
        st.unreadable = kept.unreadable;
        goto done;
    }

    AcquireSRWLockExclusive(&g_disk);
    /* Re-read held providers and union in-flight units/compositions under g_disk so concurrent downloads, publishes,
     * and Workshop syncs never have manifests or blobs swept mid-flight. */
    if (include_providers) {
        char (*pheld)[SH_CACHE_HASH_HEX + 1] = NULL, (*prel)[SH_CACHE_HASH_HEX + 1] = NULL;
        size_t nh = g_held ? g_held(&pheld) : 0, nr = g_held_releases ? g_held_releases(&prel) : 0;
        for (i = 0; pheld && i < nh; i++) mc_set_add(&kept.units, pheld[i]);
        for (i = 0; prel && i < nr; i++) mc_set_add(&kept.units, prel[i]);
        free(pheld);
        free(prel);
    }
    AcquireSRWLockShared(&g_lock);
    for (i = 0; i < g_ninflight_units; i++) mc_set_add(&kept.units, g_inflight_units[i].hash);
    for (i = 0; i < g_ninflight_comps; i++) mc_set_add(&kept.comps, g_inflight_comps[i].hash);
    ReleaseSRWLockShared(&g_lock);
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
        if (!mc_set_has(&kept.units, hash)) {
            int held_now = 0;
            size_t j;
            AcquireSRWLockShared(&g_lock);
            for (j = 0; j < g_ninflight_units; j++)
                if (!strcmp(g_inflight_units[j].hash, hash)) { held_now = 1; break; }
            ReleaseSRWLockShared(&g_lock);
            if (!held_now) {
                if (mc_delete(path)) st.units_removed++;
                free(path);
                continue;
            }
            mc_set_add(&kept.units, hash);
        }
        st.units_kept++;
        {
            mc_unit u;
            size_t f;
            memset(&u, 0, sizeof u);
            if ((u.bytes = sh_cache_manifest(hash, &u.len)) != NULL && mc_unit_parse(&u))
                for (f = 0; f < u.nfiles; f++) mc_set_add(&blobs, u.files[f].sha);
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
                if (mc_delete(path)) { st.blobs_removed++; st.bytes_removed += size; }
            } else if (path && mc_exists(path, &size)) st.bytes_kept += size;
            free(path);
        }
        mc_list_free(leaves, leaves ? m : 0);
        free(sub);
    }
    mc_list_free(names, names ? n : 0);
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
        if (!mc_hex64(key) || mc_set_has(&kept.units, key) || mc_set_has(&blobs, key)) continue;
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
    free(kept.units.v);
    free(kept.comps.v);
    free(blobs.v);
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
    const char *want;
    sh_modmanifest_list found;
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
    if (rep->want) {
        if (!rep->found.count && !_stricmp(row->build, rep->want)) (void)sh_modmanifest_list_add(&rep->found, row);
        return;
    }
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
    for (i = 0; names && i < n && !rep->failed && !rep->found.count; i++) {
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

static void mc_report_run(mc_report *rep)
{
    char *saved, *published, *root = mc_mods_root(), *links = NULL;
    if (root && sh_mb_record_get(root, SH_MODPUBLISH_LINKS_SECTION, &links) == 1 && links)
        rep->links = mpj_parse(links, strlen(links));
    free(root);
    free(links);
    AcquireSRWLockShared(&g_lock);
    saved = g_saved_dir ? sh_text(g_saved_dir) : sh_saved_maps_cloud_dir(0);
    published = g_published_dir ? sh_text(g_published_dir) : sh_saved_maps_cloud_dir(1);
    ReleaseSRWLockShared(&g_lock);
    (void)sh_saved_maps_each(mc_report_slot, rep, NULL);
    mc_report_dir(rep, saved, 0);
    mc_report_dir(rep, published, 1);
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

void sh_cache_copy_free(sh_cache_copy *c)
{
    if (!c) return;
    if (c->dir && mc_dir_exists(c->dir)) (void)mc_rmtree(c->dir);
    free(c->dir);
    free(c->modjson);
    free(c->name);
    memset(c, 0, sizeof *c);
}

int sh_cache_stage_copy(const char *chash, sh_cache_copy *out, char **why)
{
    mc_report rep;
    const sh_modmanifest_row *row;
    mc_unit *units = NULL;
    const char **manifests = NULL;
    size_t *lens = NULL, i, n;
    sh_mb_bundle built;
    sh_mb_resolver resolver;
    mc_src src;
    char *reason = NULL, *text = NULL;
    const char *title;
    int ok = 0, editable = 0;
    if (why) *why = NULL;
    if (out) memset(out, 0, sizeof *out);
    memset(&built, 0, sizeof built);
    if (!out || !mc_hex64(chash)) { if (why) *why = sh_text("This map's mod could not be found on this computer."); return 0; }
    memset(&rep, 0, sizeof rep);
    rep.want = chash;
    mc_report_run(&rep);
    mc_report_free(&rep);
    if (!rep.found.count) {
        if (why) *why = sh_text("No map on this computer uses this mod any more; press Refresh.");
        sh_modmanifest_list_free(&rep.found);
        return 0;
    }
    row = &rep.found.rows[0];
    title = sh_modmanifest_row_name(row)[0] ? row->name : "This mod";
    n = row->unit_count;
    if (row->unavailable) {
        reason = sh_textf("%s could not be copied because the published map is missing some of its mod content.", title);
        goto done;
    }
    units = n ? (mc_unit *)calloc(n, sizeof *units) : NULL;
    manifests = n ? (const char **)calloc(n, sizeof *manifests) : NULL;
    lens = n ? (size_t *)calloc(n, sizeof *lens) : NULL;
    if (n && (!units || !manifests || !lens)) { reason = sh_textf("%s could not be copied: Snapmap+ ran out of memory.", title); goto done; }
    for (i = 0; i < n; i++) {
        mc_unit_load(&units[i], row->units[i]);
        if (units[i].state != 1) {
            reason = sh_textf("%s cannot be copied: some of its content is not on this computer. Play the map once online, "
                              "then try again.", title);
            goto done;
        }
        /* A unit whose binaries spell its namespace copies too; the copy's binaries keep spelling it, its build records
         * "spelled", and serving maps that namespace to the copy's salt (modserve.c). */
        manifests[i] = units[i].bytes;
        lens[i] = units[i].len;
        if (units[i].author_content) editable = 1;
        if (sh_unit_root_is_object(row->roots[i])) out->objects++;
    }
    if (!editable) { reason = sh_textf("%s has no editable content to copy.", title); goto done; }
    strcpy_s(out->salt, sizeof out->salt, row->salt);
    out->name = sh_modmanifest_row_name(row)[0] ? sh_textf("%s (my copy)", row->name) : sh_text("My copy of a mod");
    out->dir = mc_path("partial\\copy-%lu-%llu", GetCurrentThreadId(), (unsigned long long)GetTickCount64());
    if (!out->name || !out->dir) { reason = sh_textf("%s could not be copied: Snapmap+ ran out of memory.", title); goto done; }
    {
        char *partial = mc_path("partial");
        int made = partial && mc_mkdirs(partial);
        free(partial);
        if (!made) { reason = sh_textf("%s could not be copied: the content folder could not be written.", title); goto done; }
    }
    memset(&resolver, 0, sizeof resolver);
    if (g_resolver_set) resolver = g_resolver;
    src.units = units;
    src.n = n;
    /* Copies (link 0): the folder becomes the player's own, whose files they may edit; a hard link would edit the
     * cache's bytes. */
    if (!sh_unit_compose_ex(manifests, lens, n, mc_compose_source, &src, NULL, 0, 0, row->salt, out->name, &resolver,
                            out->dir, &built, &reason)) {
        char *said = sh_textf("%s could not be copied: %s.", title, reason ? reason : "its files did not check");
        free(reason);
        reason = said;
        goto done;
    }
    {
        char *mj = sh_textf("%s\\mod.json", out->dir);
        size_t len = 0;
        unsigned char *bytes = mj ? sh_mb_read_file(mj, (size_t)1 << 24, &len) : NULL;
        int had = 0;
        text = bytes ? sh_mb_author_bytes((const char *)bytes, len, &out->modjson_len, &had) : NULL;
        free(bytes);
        free(mj);
        if (!text) { reason = sh_textf("%s could not be copied: its mod.json could not be read back.", title); goto done; }
        out->modjson = text;
        text = NULL;
    }
    ok = 1;
done:
    sh_mb_free(&built);
    for (i = 0; units && i < n; i++) mc_unit_free(&units[i]);
    free(units);
    free((void *)manifests);
    free(lens);
    free(text);
    sh_modmanifest_list_free(&rep.found);
    if (!ok) {
        sh_cache_copy_free(out);
        if (why) *why = reason;
        else free(reason);
    } else free(reason);
    return ok;
}

/* The units this computer's published maps claim (modclaim.h modclaim_held), kept by every sweep: a claim's
 * units serve its self-repair after its map left this computer. Bound at install. */
void sh_cache_set_held(sh_cache_held_fn fn) { g_held = fn; }
void sh_cache_set_held_releases(sh_cache_held_fn fn) { g_held_releases = fn; }

int sh_cache_sweep(int drop_played, const char *const *held, size_t held_count, sh_cache_sweep_stats *out)
{
    return mc_sweep_run(drop_played, held, held_count, 0, out);
}

int sh_cache_sweep_kept(int drop_played, sh_cache_sweep_stats *out)
{
    return mc_sweep_run(drop_played, NULL, 0, 1, out);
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

int sh_cache_publish_unit(const char *hash, const modnet_signer *signer, const modnet_io *io, sh_cache_upload_stats *stats,
                          char **why)
{
    mc_unit u;
    char (*missing)[MODNET_HASH_HEX + 1] = NULL;
    size_t nmissing = 0, i, f;
    int held = 0, code;
    modnet_result r;
    sh_cache_upload_stats st;
    char *dir = mc_path("partial");
    memset(&st, 0, sizeof st);
    if (why) *why = NULL;
    sh_cache_hold_unit(hash);
    mc_unit_load(&u, hash);
    if (u.state == -1 || u.state == -2) {
        sh_cache_release_unit(hash);
        mc_unit_free(&u);
        free(dir);
        if (why) *why = sh_text("the unit's manifest is not here");
        return MODNET_E_ARG;
    }
    code = modnet_begin_unit(hash, u.bytes, u.len, signer, &held, &missing, &nmissing, io, &r);
    st.requests += r.requests;
    if (code != MODNET_OK) goto done;
    if (held) { st.held = 1; goto done; }
    /* The blobs the store lacks: those larger than one request in parts, the rest in archives of at most one request,
     * each with unit.json. Every file is read from here (the cache, or a local mod's file of that SHA-256). */
    {
        sh_zip_writer w;
        char *zpath = NULL;
        unsigned long long base = 30ull + 9ull + (unsigned long long)u.len + 46ull + 9ull + 256ull;
        unsigned long long in_zip = 0;
        int open = 0;
        memset(&w, 0, sizeof w);
        w.h = INVALID_HANDLE_VALUE;
        for (i = 0; i <= nmissing && code == MODNET_OK; i++) {
            const mc_file *file = NULL;
            char *src = NULL;
            unsigned long long entry = 0;
            int flush = i == nmissing;
            if (!flush) {
                for (f = 0; f < u.nfiles && !file; f++) if (!strcmp(u.files[f].sha, missing[i])) file = &u.files[f];
                if (!file || !(src = mc_source_of(file->sha, file->size))) {
                    code = MODNET_E_ARG;
                    if (why) *why = sh_textf("%s is not on this computer", file ? file->path : "a file of the unit");
                    free(src);
                    break;
                }
                entry = file->size + 76ull + 2ull * (unsigned long long)(file->path ? strlen(file->path) : 0) + 64ull;
                if (base + entry > MODNET_ONE_REQUEST_MAX) {
                    code = modnet_put_blob(file->sha, src, file->size, signer, io, &r);
                    st.requests += r.requests;
                    st.bytes_sent += r.sent;
                    st.parts += r.parts;
                    free(src);
                    continue;
                }
                flush = open && (in_zip + entry > MODNET_ONE_REQUEST_MAX);
            }
            if (flush && open) {
                unsigned long long size = w.off;
                int ok = sh_zip_writer_finish(&w), now = 0;
                if (w.h != INVALID_HANDLE_VALUE) { size = w.off; FlushFileBuffers(w.h); CloseHandle(w.h); w.h = INVALID_HANDLE_VALUE; }
                sh_zip_writer_free(&w);
                open = 0;
                if (!ok) { code = MODNET_E_ARG; if (why) *why = sh_text("the upload could not be written"); free(src); break; }
                code = modnet_put_unit_archive(hash, zpath, size, signer, &now, io, &r);
                st.requests += r.requests;
                st.bytes_sent += r.sent;
                st.archives++;
                mc_delete(zpath);
                free(zpath);
                zpath = NULL;
                in_zip = 0;
                if (code != MODNET_OK) { free(src); break; }
            }
            if (i == nmissing) { free(src); break; }
            if (!open) {
                wchar_t *wz;
                zpath = sh_textf("%s\\%s.upload-%lu.zip", dir ? dir : ".", hash, GetCurrentThreadId());
                wz = zpath && dir && mc_mkdirs(dir) ? sh_mb_wpath(zpath) : NULL;
                if (!wz || !sh_zip_writer_open(&w, wz) || !sh_zip_writer_add(&w, "unit.json", u.bytes, u.len)) {
                    free(wz);
                    code = MODNET_E_ARG;
                    if (why) *why = sh_text("the upload could not be written");
                    free(src);
                    break;
                }
                free(wz);
                in_zip = base;
                open = 1;
            }
            {
                size_t len = 0;
                unsigned char *bytes = mc_read_all(src, file->size, &len);
                if (!bytes || len != file->size || !sh_zip_writer_add(&w, file->path, bytes, len)) {
                    code = MODNET_E_ARG;
                    if (why) *why = sh_textf("%s could not be read", file->path);
                }
                in_zip += entry;
                free(bytes);
            }
            free(src);
        }
        if (open) { sh_zip_writer_free(&w); if (zpath) mc_delete(zpath); }
        free(zpath);
    }
    if (code == MODNET_OK) {
        code = modnet_complete_unit(hash, signer, io, &r);
        st.requests += r.requests;
        if (code == MODNET_OK) st.held = 1;
    }
done:
    sh_cache_release_unit(hash);
    if (code != MODNET_OK && why && !*why) *why = sh_text(r.message ? r.message : modnet_code_text(code));
    if (stats) *stats = st;
    free(missing);
    mc_unit_free(&u);
    free(dir);
    return code;
}
