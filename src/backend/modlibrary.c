/* modlibrary.c -- see modlibrary.h. The mods\ folders, the
 * salt, install, verification and the scan. */
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <limits.h>
#include <ctype.h>
#include <stdint.h>

#include "modlibrary.h"
#include "modmanifest.h"
#include "modauthor.h"
#include "renderprog_path.h"
#include "config_json.h"
#include "mp_json.h"
#include "backend_log.h"
#include "plain_reason.h"
#include "text.h"

/* The file helpers, defined below and used throughout. */
static int         ms_cause(char **cause, const char *fmt, ...);
static const char *ms_why(DWORD err, const char *name, int in_store, unsigned long long bytes);
static void        ms_log(const char *fmt, ...);
static wchar_t    *ms_wjoin(const wchar_t *dir, const wchar_t *name);
static wchar_t    *ms_wjoin_utf8(const wchar_t *dir, const char *rel);
static wchar_t    *ms_wroot(void);
static int         ms_mkdirs(const wchar_t *path);
static int         ms_inside(const wchar_t *path, const wchar_t *dir);
static int         ms_candidate(const WIN32_FIND_DATAW *fd);
static int         ms_has_descriptor(const wchar_t *folder);
static int         ms_delete_file(const wchar_t *path);
static int         ms_rmtree(const wchar_t *path, const wchar_t *root);
static int         ms_exists(const wchar_t *path);
static int         ms_is_dir(const wchar_t *path);
static int         ms_file_size(const wchar_t *path, unsigned long long *size);
static int         ms_hash_wfile(const wchar_t *path, unsigned long long *size, char out[SH_MB_HASH_HEX + 1]);
static char       *ms_read_text(const wchar_t *path, size_t max, size_t *len);

/* ------------------------------------------------------------ lock ----- */

/* The store lock: the mods folder's named lock (store_lock.h, via modbundle.c's sh_mb_store_mutex and
 * sh_mb_store_wait), so every writer of mods\ in any process takes turns. It is recursive because the install and
 * verification take it themselves while their callers (a download) hold it around a larger step. */
static volatile LONG    g_ms_lock_depth;   /* nested holds of this process's owner; read from any thread */
static volatile LONG    g_ms_lock_gen;     /* outermost holds released so far */
static __declspec(thread) HANDLE t_ms_held;   /* the mutex this thread holds */
static __declspec(thread) LONG   t_ms_depth;  /* this thread's nested holds */

void modlibrary_lock(void)
{
    const char *root;
    HANDLE h;
    if (t_ms_depth > 0) {
        t_ms_depth++;
        InterlockedIncrement(&g_ms_lock_depth);
        return;
    }
    root = sh_ms_root();
    h = sh_mb_store_mutex(root ? root : "");
    if (h) sh_mb_store_wait(h);
    else backend_log("MODS: store: the mods folder's lock could not be opened; the store operation goes ahead unguarded");
    t_ms_held = h;
    t_ms_depth = 1;
    InterlockedIncrement(&g_ms_lock_depth);
}

void modlibrary_unlock(void)
{
    if (t_ms_depth <= 0) return;
    if (InterlockedDecrement(&g_ms_lock_depth) == 0) InterlockedIncrement(&g_ms_lock_gen);
    if (--t_ms_depth == 0 && t_ms_held) {
        HANDLE h = t_ms_held;
        t_ms_held = NULL;
        ReleaseMutex(h);
    }
}

int modlibrary_lock_busy(unsigned *generation)
{
    if (generation) *generation = (unsigned)InterlockedCompareExchange(&g_ms_lock_gen, 0, 0);
    return InterlockedCompareExchange(&g_ms_lock_depth, 0, 0) > 0;
}

unsigned modlibrary_lock_waits(void)
{
    return sh_mb_store_waits();
}

/* The boot build's hand-over between folders: when another thread waits for the store and this thread holds it
 * once (not inside a larger step), the hold is released until the waiter has it, then taken again. 1 when it
 * yielded. */
static int ms_lock_yield(void)
{
    int i;
    if (sh_mb_store_waiting() <= 0 ||
        InterlockedCompareExchange(&g_ms_lock_depth, 0, 0) != 1)
        return 0;
    modlibrary_unlock();
    /* The waiter leaves the count once it holds the lock; until then this
     * thread stays off it, so the mutex's unfair hand-over cannot give it
     * straight back. */
    for (i = 0; i < 2000 && sh_mb_store_waiting() > 0; i++) Sleep(1);
    modlibrary_lock();
    return 1;
}

/* The root a test set (sh_ms_set_root), or NULL for the
 * default. A replaced root is kept, never freed: a reader on another thread
 * may still hold it. */
static const char *volatile g_ms_root;

static int ms_cause(char **cause, const char *fmt, ...)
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

/* A Win32 failure as a plain reason with the next step (plain_reason.h). `name` is the file or folder, relative
 * to the store root (then prefixed) when `in_store`; NULL names the store folder. A full disk names the store's
 * drive and the bytes needed (0: unknown). The text lives in a per-thread buffer: one call per message. */
static const char *ms_why(DWORD err, const char *name, int in_store, unsigned long long bytes)
{
    const char *root = sh_ms_root(), *why;
    char *path;
    if (!name || !name[0]) path = sh_text(root ? root : "the mods folder");
    else if (in_store && root) path = sh_textf("%s\\%s", root, name);
    else if ((err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL) && root && name[1] != ':')
        path = sh_textf("%s\\%s", root, name);
    else path = sh_text(name);
    why = sh_reason_win32(err, path ? path : name, bytes);
    free(path);
    return why;
}

static void ms_log(const char *fmt, ...)
{
    char *line;
    va_list ap;
    va_start(ap, fmt);
    line = sh_vtextf(fmt, ap);
    va_end(ap);
    backend_log(line ? line : "MODS: store: a line could not be written (out of memory)");
    free(line);
}

int sh_ms_set_root(const char *root)
{
    char *copy = NULL;
    if (root && root[0] && !(copy = sh_text(root))) return 0;
    g_ms_root = copy;
    return 1;
}

static INIT_ONCE g_ms_profile_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK ms_profile_root(PINIT_ONCE once, PVOID arg, PVOID *root)
{
    const char *base = sh_mb_user_root();
    (void)once;
    (void)arg;
    if (!base) return FALSE;
    *root = sh_textf("%s\\mods", base);
    return *root != NULL;
}

const char *sh_ms_root(void)
{
    PVOID profile = NULL;
    const char *set = g_ms_root;
    if (set) return set;
    if (!InitOnceExecuteOnce(&g_ms_profile_once, ms_profile_root, NULL, &profile)) return NULL;
    return (const char *)profile;
}

/* ------------------------------------------------------------ paths ---- */

static wchar_t *ms_wjoin(const wchar_t *dir, const wchar_t *name)
{
    size_t a = wcslen(dir), b = wcslen(name);
    wchar_t *p = (wchar_t *)malloc(sizeof(wchar_t) * (a + b + 2));
    if (!p) return NULL;
    memcpy(p, dir, sizeof(wchar_t) * a);
    p[a] = L'\\';
    memcpy(p + a + 1, name, sizeof(wchar_t) * (b + 1));
    return p;
}

/* dir + "\" + a UTF-8 relative path ('/' or '\'). */
static wchar_t *ms_wjoin_utf8(const wchar_t *dir, const char *rel)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, rel, -1, NULL, 0);
    wchar_t *w, *out;
    if (n <= 0) return NULL;
    w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)n);
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, rel, -1, w, n);
    for (wchar_t *p = w; *p; p++) if (*p == L'/') *p = L'\\';
    out = ms_wjoin(dir, w);
    free(w);
    return out;
}



static wchar_t *ms_wroot(void)
{
    const char *root = sh_ms_root();
    return root ? sh_mb_wpath(root) : NULL;
}

/* Create every missing folder of a \\?\ path. */
static int ms_mkdirs(const wchar_t *path)
{
    size_t n = wcslen(path), i, start = 0;
    wchar_t *copy = (wchar_t *)malloc(sizeof(wchar_t) * (n + 1));
    int ok = 1;
    if (!copy) return 0;
    memcpy(copy, path, sizeof(wchar_t) * (n + 1));
    if (wcsncmp(copy, L"\\\\?\\UNC\\", 8) == 0) {
        /* skip \\?\UNC\server\share\ */
        int seps = 0;
        for (start = 8; start < n && seps < 2; start++) if (copy[start] == L'\\') seps++;
    } else if (wcsncmp(copy, L"\\\\?\\", 4) == 0) {
        start = 7;   /* \\?\C:\ */
    }
    for (i = start; i <= n && ok; i++) {
        if (copy[i] == L'\\' || copy[i] == 0) {
            wchar_t keep = copy[i];
            copy[i] = 0;
            if (i > start && !CreateDirectoryW(copy, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) ok = 0;
            copy[i] = keep;
        }
    }
    free(copy);
    return ok;
}

static int ms_mkdirs_parent(const wchar_t *file)
{
    const wchar_t *slash = wcsrchr(file, L'\\');
    wchar_t *dir;
    int ok;
    if (!slash) return 0;
    dir = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)(slash - file + 1));
    if (!dir) return 0;
    memcpy(dir, file, sizeof(wchar_t) * (size_t)(slash - file));
    dir[slash - file] = 0;
    ok = ms_mkdirs(dir);
    free(dir);
    return ok;
}

/* `path` lies strictly inside `dir` (both long form). */
static int ms_inside(const wchar_t *path, const wchar_t *dir)
{
    size_t n = wcslen(dir);
    return _wcsnicmp(path, dir, n) == 0 && path[n] == L'\\' && path[n + 1] != 0;
}

static const char *ms_leaf(const char *folder)
{
    const char *a = strrchr(folder ? folder : "", '\\'), *b = strrchr(folder ? folder : "", '/');
    const char *s = a > b ? a : b;
    return s ? s + 1 : (folder ? folder : "");
}

/* A folder's name under mods\: its path below the store root when it lies
 * there (a nested folder keeps its organizing folders, "demon-mods\x"), else
 * its leaf. Points into `folder`. */
static const char *ms_rel(const char *folder)
{
    const char *root = sh_ms_root();
    size_t n;
    if (!folder) return "";
    if (!root) return ms_leaf(folder);
    n = strlen(root);
    if (_strnicmp(folder, root, n) == 0 && (folder[n] == '\\' || folder[n] == '/') && folder[n + 1]) return folder + n + 1;
    return ms_leaf(folder);
}

/* A work folder of an install or a salting: "<name>.staging-<pid>"
 * or "<name>.old-<pid>", the suffix last. A mod named "doom.old-school" is not one.
 * ms_work_at: where the suffix starts, or NULL. */
static const wchar_t *ms_work_at(const wchar_t *name, const wchar_t *tag)
{
    const wchar_t *at = NULL, *p;
    for (p = wcsstr(name, tag); p; p = wcsstr(p + 1, tag)) at = p;
    if (!at) return NULL;
    p = at + wcslen(tag);
    if (!*p) return NULL;
    for (; *p; p++) if (*p < L'0' || *p > L'9') return NULL;
    return at;
}

static int ms_work_suffix(const wchar_t *name, const wchar_t *tag) { return ms_work_at(name, tag) != NULL; }

/* Folders of the store that can be mods: not hidden, not a staging or
 * replaced copy. */
static int ms_candidate(const WIN32_FIND_DATAW *fd)
{
    if (!(fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
    if (fd->cFileName[0] == L'.') return 0;

    if (ms_work_suffix(fd->cFileName, L".staging-") || ms_work_suffix(fd->cFileName, L".old-")) return 0;
    return 1;
}

/* --------------------------------------------------------- deletion ---- */

#ifndef FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE
#define FILE_DISPOSITION_FLAG_DELETE                   0x00000001
#define FILE_DISPOSITION_FLAG_POSIX_SEMANTICS          0x00000002
#define FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE 0x00000010
#endif
typedef struct ms_disposition_ex { DWORD Flags; } ms_disposition_ex;
#define MS_FILE_DISPOSITION_INFO_EX ((FILE_INFO_BY_HANDLE_CLASS)21)

/* Delete one file or link, read-only or not. */
static int ms_delete_file(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        ms_disposition_ex d;
        BOOL done;
        d.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS |
                  FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE;
        done = SetFileInformationByHandle(h, MS_FILE_DISPOSITION_INFO_EX, &d, sizeof d);
        CloseHandle(h);
        if (done) return 1;
    }
    SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    return DeleteFileW(path) || GetLastError() == ERROR_FILE_NOT_FOUND;
}

/* Remove a tree under the store root. Reparse points are removed, never
 * followed. Refuses anything outside the root and the root itself. */
static int ms_rmtree(const wchar_t *path, const wchar_t *root)
{
    WIN32_FIND_DATAW fd;
    wchar_t *pattern;
    HANDLE h;
    int ok = 1;
    if (!ms_inside(path, root)) return 0;
    pattern = ms_wjoin(path, L"*");
    if (!pattern) return 0;
    h = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    free(pattern);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            wchar_t *child;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            child = ms_wjoin(path, fd.cFileName);
            if (!child) { ok = 0; continue; }
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                if (!ms_rmtree(child, root)) ok = 0;
            } else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!RemoveDirectoryW(child)) ok = 0;
            } else if (!ms_delete_file(child)) {
                ok = 0;
            }
            free(child);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(path, FILE_ATTRIBUTE_DIRECTORY);
    if (!RemoveDirectoryW(path) && GetLastError() != ERROR_FILE_NOT_FOUND) ok = 0;
    return ok;
}

/* ------------------------------------------------- the Recycle Bin ---- */

#ifndef FOF_NORECURSEREPARSE
#define FOF_NORECURSEREPARSE 0x8000   /* reparse points are items, never containers */
#endif


/* Move a whole folder, retrying briefly on ERROR_ACCESS_DENIED or ERROR_SHARING_VIOLATION (an indexer, a virus
 * scanner or the engine's just-closed handles can hold the old or new name for a few tens of milliseconds). Any
 * other error, or persistence past the budget, fails. */
static BOOL ms_move_folder(const wchar_t *from, const wchar_t *to)
{
    int attempt;
    for (attempt = 0; ; attempt++) {
        DWORD err;
        if (MoveFileExW(from, to, 0)) return TRUE;
        err = GetLastError();
        if ((err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) || attempt >= 20) {
            SetLastError(err);
            return FALSE;
        }
        Sleep(50);
    }
}


#if defined(SH_MODLIBRARY_TESTING) || defined(SH_MODUI_TESTING)
static volatile LONG g_ms_recycle_refused;
void sh_ms_recycle_refuse_for_test(int refuse) { InterlockedExchange(&g_ms_recycle_refused, refuse ? 1 : 0); }
#endif

/* Move a folder of the store (a \\?\ path) to the Windows Recycle Bin through the shell: FO_DELETE with
 * FOF_ALLOWUNDO, no UI, reparse points moved as themselves and never entered. Only a fixed drive's folder is
 * offered, since on a network or removable drive the shell deletes it outright silently. 1 when the folder
 * went to the bin; else 0 with why the bin could not take it in `why`. */
static int ms_recycle(const wchar_t *path, char **why)
{
    const wchar_t *plain = path;
    wchar_t drive[4], *from;
    SHFILEOPSTRUCTW op;
    size_t n;
    int rc;
#if defined(SH_MODLIBRARY_TESTING) || defined(SH_MODUI_TESTING)
    if (g_ms_recycle_refused) { ms_cause(why, "the shell refused it (test)"); return 0; }
#endif
    if (!wcsncmp(path, L"\\\\?\\UNC\\", 8)) { ms_cause(why, "a network folder has no Recycle Bin"); return 0; }
    if (!wcsncmp(path, L"\\\\?\\", 4)) plain = path + 4;
    n = wcslen(plain);
    /* The shell takes plain drive paths shorter than MAX_PATH only. */
    if (n < 3 || plain[1] != L':' || plain[2] != L'\\') { ms_cause(why, "the Recycle Bin cannot take this path"); return 0; }
    if (n >= MAX_PATH) { ms_cause(why, "its path is too long for the Recycle Bin"); return 0; }
    drive[0] = plain[0]; drive[1] = L':'; drive[2] = L'\\'; drive[3] = 0;
    if (GetDriveTypeW(drive) != DRIVE_FIXED) { ms_cause(why, "drive %lc: has no Recycle Bin", plain[0]); return 0; }
    from = (wchar_t *)calloc(n + 2, sizeof(wchar_t));   /* double-NUL terminated */
    if (!from) { ms_cause(why, "out of memory"); return 0; }
    memcpy(from, plain, n * sizeof(wchar_t));
    memset(&op, 0, sizeof op);
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_NORECURSEREPARSE;
    rc = SHFileOperationW(&op);
    free(from);
    if (rc) { ms_log("MODS: store: the shell refused the move to the Recycle Bin (error 0x%x)", (unsigned)rc);
              ms_cause(why, "Windows would not move it to the Recycle Bin"); return 0; }
    if (op.fAnyOperationsAborted) { ms_cause(why, "the shell stopped before it finished"); return 0; }
    if (ms_exists(path)) { ms_cause(why, "the shell left part of it in place"); return 0; }
    return 1;
}

/* Remove a tree under the store root: the Recycle Bin first, the outright
 * delete (ms_rmtree: links removed, never followed) when the bin cannot take
 * it. SH_MS_RECYCLED, SH_MS_DELETED, or 0 when it could not be removed. */
static int ms_retire(const wchar_t *path, const wchar_t *root, char **why)
{
    if (!ms_inside(path, root)) return 0;
    if (!ms_exists(path)) return SH_MS_DELETED;   /* nothing there: nothing to say */
    if (ms_recycle(path, why)) return SH_MS_RECYCLED;
    return ms_rmtree(path, root) ? SH_MS_DELETED : 0;
}


static int  ms_store_mod_folder(const wchar_t *path, const wchar_t *root);
static int  ms_store_listed_folder(const wchar_t *path, const wchar_t *root);
static void ms_salts_drop_folder(const char *rel);

static void ms_log_discard(const char *folder, int r, const char *why)
{
    if (r == SH_MS_RECYCLED) ms_log("MODS: store: moved mods\\%s to the Recycle Bin", ms_rel(folder));
    else if (r == SH_MS_DELETED && why && why[0])
        ms_log("MODS: store: deleted mods\\%s outright; the Recycle Bin could not take it (%s)", ms_rel(folder), why);
}

int sh_ms_remove_folder(const char *folder)
{
    wchar_t *root, *w;
    char *why = NULL;
    int r = 0;
    modlibrary_lock();
    __try {
        root = ms_wroot();
        w = folder ? sh_mb_wpath(folder) : NULL;
        if (root && w) r = ms_retire(w, root, &why);
        if (r) ms_salts_drop_folder(ms_rel(folder));
        ms_log_discard(folder, r, why);
        free(root);
        free(w);
        free(why);
    } __finally {
        modlibrary_unlock();
    }
    return r;
}

int sh_ms_delete_mod_folder(const char *folder, char **cause)
{
    wchar_t *root, *w;
    char *why = NULL;
    int r = 0;
    if (!folder || !folder[0]) { ms_cause(cause, "no folder named"); return 0; }
    modlibrary_lock();
    __try {
        root = ms_wroot();
        w = sh_mb_wpath(folder);
        if (!root || !w) ms_cause(cause, "the store folder cannot be resolved");
        else if (!ms_is_dir(w)) ms_cause(cause, "%s is no longer in the store", ms_rel(folder));
        else if (!ms_store_listed_folder(w, root)) ms_cause(cause, "%s is not a mod folder of the store", ms_rel(folder));
        else if ((r = ms_retire(w, root, &why)) == 0)
            ms_cause(cause, "%s could not be deleted completely: %s", ms_rel(folder), ms_why(GetLastError(), ms_rel(folder), 1, 0));
        else if (r == SH_MS_DELETED) ms_cause(cause, "%s", why ? why : "");
        if (r) ms_salts_drop_folder(ms_rel(folder));
        ms_log_discard(folder, r, why);
        free(root);
        free(w);
        free(why);
    } __finally {
        modlibrary_unlock();
    }
    return r;
}
/* -------------------------------------------------------- file utils ---- */

static int ms_file_size(const wchar_t *path, unsigned long long *size)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &d)) return 0;
    if (d.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
    *size = ((unsigned long long)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    return 1;
}

static int ms_exists(const wchar_t *path)
{
    return path && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

static int ms_is_dir(const wchar_t *path)
{
    DWORD a = path ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}


static int ms_hash_wfile(const wchar_t *path, unsigned long long *size, char out[SH_MB_HASH_HEX + 1])
{
    char *u = sh_mb_utf8(path);
    int ok;
    if (!u) return 0;
    ok = sh_mb_sha256_file(u, size, out);
    free(u);
    return ok;
}


int sh_ms_copy_file(const wchar_t *from, const wchar_t *to)
{
    size_t n;
    wchar_t *tmp;
    int ok;
    if (!from || !to) return 0;
    n = wcslen(to);
    tmp = (wchar_t *)malloc(sizeof(wchar_t) * (n + 24));
    if (!tmp) return 0;
    _snwprintf_s(tmp, n + 24, _TRUNCATE, L"%s.tmp-%lu", to, GetCurrentProcessId());
    ms_delete_file(tmp);
    ok = ms_mkdirs_parent(to) && CopyFileW(from, tmp, FALSE);
    if (ok) {
        /* A copy of a read-only blob would stay read-only; mod files are the author's. */
        SetFileAttributesW(tmp, FILE_ATTRIBUTE_NORMAL);
        if (ms_exists(to)) ms_delete_file(to);
        ok = MoveFileExW(tmp, to, MOVEFILE_REPLACE_EXISTING);
    }
    if (!ok) ms_delete_file(tmp);
    free(tmp);
    return ok;
}

/* Read a small file whole (UTF-8 result is raw bytes, NUL-terminated). */
static char *ms_read_text(const wchar_t *path, size_t max, size_t *len)
{
    char *u = path ? sh_mb_utf8(path) : NULL;
    unsigned char *t = u ? sh_mb_read_file(u, max, len) : NULL;
    free(u);
    return (char *)t;
}

static int ms_write_text(const wchar_t *path, const char *text, size_t len)
{
    size_t n = wcslen(path);
    wchar_t *tmp = (wchar_t *)malloc(sizeof(wchar_t) * (n + 16));
    HANDLE h;
    DWORD put = 0;
    int ok;
    if (!tmp) return 0;
    _snwprintf_s(tmp, n + 16, _TRUNCATE, L"%s.tmp%lu", path, GetCurrentProcessId());
    h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { free(tmp); return 0; }
    ok = WriteFile(h, text, (DWORD)len, &put, NULL) && put == (DWORD)len && FlushFileBuffers(h);
    CloseHandle(h);
    ok = ok && MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(tmp);
    free(tmp);
    return ok;
}

/* ------------------------------------------------------ build causes ---- */

/* The cause of the last refused build per folder, for this process. */
typedef struct ms_bcause { char *folder; char *cause; } ms_bcause;
/* Index diagnostics may read these records while a different thread owns the store. */
static SRWLOCK g_cause_lock = SRWLOCK_INIT;
static ms_bcause *g_bcause;
static size_t g_bcause_count, g_bcause_cap;

/* A folder spelled with or without the long-path prefix is one folder. */
static const char *ms_plain(const char *folder)
{
    return folder && !strncmp(folder, "\\\\?\\", 4) && strncmp(folder, "\\\\?\\UNC\\", 8) ? folder + 4 : folder;
}

static void ms_note_cause(const char *folder, const char *cause)
{
    size_t i;
    folder = ms_plain(folder);
    if (!folder) return;
    AcquireSRWLockExclusive(&g_cause_lock);
    __try {
        for (i = 0; i < g_bcause_count; i++)
            if (!_stricmp(g_bcause[i].folder, folder)) {
                char *copy = cause && cause[0] ? _strdup(cause) : NULL;
                if (copy) {
                    free(g_bcause[i].cause);
                    g_bcause[i].cause = copy;
                } else if (!cause || !cause[0]) {
                    free(g_bcause[i].folder);
                    free(g_bcause[i].cause);
                    g_bcause[i] = g_bcause[--g_bcause_count];
                }
                return;
            }
        if (cause && cause[0]) {
            if (g_bcause_count == g_bcause_cap) {
                size_t cap = g_bcause_cap ? g_bcause_cap * 2 : 16;
                ms_bcause *grown = (ms_bcause *)realloc(g_bcause, sizeof *grown * cap);
                if (!grown) return;
                g_bcause = grown;
                g_bcause_cap = cap;
            }
            g_bcause[g_bcause_count].folder = _strdup(folder);
            g_bcause[g_bcause_count].cause = _strdup(cause);
            if (g_bcause[g_bcause_count].folder && g_bcause[g_bcause_count].cause) g_bcause_count++;
            else {
                free(g_bcause[g_bcause_count].folder);
                free(g_bcause[g_bcause_count].cause);
            }
        }
    } __finally {
        ReleaseSRWLockExclusive(&g_cause_lock);
    }
}

void sh_ms_note_build_failure(const char *folder, const char *cause)
{
    if (folder && cause && cause[0]) ms_note_cause(folder, cause);
}

char *sh_ms_build_cause(const char *folder)
{
    size_t i;
    char *out = NULL;
    if (!folder) return NULL;
    folder = ms_plain(folder);
    AcquireSRWLockShared(&g_cause_lock);
    __try {
        for (i = 0; i < g_bcause_count; i++)
            if (!_stricmp(g_bcause[i].folder, folder)) { out = _strdup(g_bcause[i].cause); break; }
    } __finally {
        ReleaseSRWLockShared(&g_cause_lock);
    }
    return out;
}

int sh_ms_descriptor_unparsable(const char *folder, char **out)
{
    char *path;
    unsigned char *text;
    size_t len = 0;
    sh_json_kind kind;
    sh_json_error err = { 0, NULL };
    int bad;
    if (!folder || !(path = sh_textf("%s\\mod.json", folder))) return 0;
    text = sh_mb_read_file(path, (size_t)-1, &len);
    free(path);
    if (!text) return 0;   /* missing, or unreadable: the build says which */
    bad = !sh_json_validate_ex((const char *)text, len, 16u, &kind, &err) || kind != SH_JSON_OBJECT;
    free(text);
    if (bad)
        ms_cause(out, "mod.json is not a valid JSON object (%s at byte %zu); fix the file and it builds again",
                 err.reason ? err.reason : "not an object", err.offset);
    return bad;
}

/* ------------------------------------------------------------- walk ---- */

static int ms_has_descriptor(const wchar_t *folder)
{
    wchar_t *dm = ms_wjoin(folder, L"mod.json"), *dp = ms_wjoin(folder, L"package.json");
    int has = ms_exists(dm) || ms_exists(dp);
    free(dm);
    free(dp);
    return has;
}

/* The mod folders under a directory at any depth: a folder with mod.json or package.json is a mod and is not
 * entered, any other is entered (pending folders are kept on the heap, so depth costs no stack); the store
 * root's top folder "maps" (SH_MS_RETIRED_PLACES) is skipped. `rel` is each folder's path below the root. */
typedef struct ms_found { wchar_t *folder, *rel; } ms_found;
typedef struct ms_found_list { ms_found *items; size_t count, cap; } ms_found_list;

static void ms_found_free(ms_found_list *l)
{
    size_t i;
    for (i = 0; i < l->count; i++) { free(l->items[i].folder); free(l->items[i].rel); }
    free(l->items);
    memset(l, 0, sizeof *l);
}

/* The walk's order: a folder's contents in name order, a folder before the
 * folders inside it (a separator sorts before every name character). */
static int ms_found_cmp(const void *a, const void *b)
{
    const wchar_t *x = ((const ms_found *)a)->rel, *y = ((const ms_found *)b)->rel;
    for (;; x++, y++) {
        wchar_t cx = *x == L'\\' ? 1 : towlower(*x), cy = *y == L'\\' ? 1 : towlower(*y);
        if (cx != cy || !cx) return cx < cy ? -1 : cx > cy;
    }
}

static int ms_found_push(ms_found_list *l, wchar_t *folder, wchar_t *rel)
{
    if (l->count == l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 16;
        ms_found *n = (ms_found *)realloc(l->items, ncap * sizeof *n);
        if (!n) return 0;
        l->items = n;
        l->cap = ncap;
    }
    l->items[l->count].folder = folder;
    l->items[l->count].rel = rel;
    l->count++;
    return 1;
}

/* 1 when a file lies in `dir` at any depth (a link is not followed and counts as content), 0 when the folder
 * holds folders alone or nothing, -1 when it cannot be read or memory runs out. Stops at the first file. */
static int ms_tree_has_file(const wchar_t *dir)
{
    ms_found_list todo = { NULL, 0, 0 };
    wchar_t *at = _wcsdup(dir);
    int has = at ? 0 : -1;
    while (at) {
        WIN32_FIND_DATAW fd;
        wchar_t *pattern = ms_wjoin(at, L"*");
        HANDLE h = pattern ? FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0)
                           : INVALID_HANDLE_VALUE;
        free(pattern);
        if (h == INVALID_HANDLE_VALUE) has = -1;
        while (h != INVALID_HANDLE_VALUE) {
            if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    has = 1;
                } else {
                    wchar_t *child = ms_wjoin(at, fd.cFileName);
                    if (!child || !ms_found_push(&todo, child, NULL)) { free(child); has = -1; }
                }
            }
            if (has || !FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
        }
        free(at);
        at = NULL;
        if (!has && todo.count) at = todo.items[--todo.count].folder;
    }
    ms_found_free(&todo);
    return has;
}

/* `empty`, when given, receives the folders that are no mod and hold no file at any depth (the topmost such folder
 * of each empty tree): the listing shows them, so a leftover folder can be opened or removed. */
static void ms_find_mods(ms_found_list *l, const wchar_t *top, const wchar_t *top_rel, int at_root, ms_found_list *empty)
{
    ms_found_list pending = { NULL, 0, 0 };   /* organizing folders still to enter */
    wchar_t *dir = _wcsdup(top), *rel = _wcsdup(top_rel ? top_rel : L"");
    int root_level = at_root;
    for (;;) {
        WIN32_FIND_DATAW fd;
        wchar_t *pattern = dir && rel ? ms_wjoin(dir, L"*") : NULL;
        HANDLE h = pattern ? FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0)
                           : INVALID_HANDLE_VALUE;
        free(pattern);
        while (h != INVALID_HANDLE_VALUE) {
            if (ms_candidate(&fd)) {
                wchar_t *child = ms_wjoin(dir, fd.cFileName);
                wchar_t *crel = rel[0] ? ms_wjoin(rel, fd.cFileName) : _wcsdup(fd.cFileName);
                if (!child || !crel) { free(child); free(crel); }
                else if (root_level && !_wcsicmp(fd.cFileName, L"" SH_MS_RETIRED_PLACES)) {
                    /* mods\maps\ is never read. */
                    free(child);
                    free(crel);
                } else if (ms_has_descriptor(child)) {
                    if (!ms_found_push(l, child, crel)) { free(child); free(crel); }
                } else if (empty && ms_tree_has_file(child) == 0) {
                    if (!ms_found_push(empty, child, crel)) { free(child); free(crel); }
                } else if (!ms_found_push(&pending, child, crel)) {
                    free(child);
                    free(crel);
                }
            }
            if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
        }
        free(dir);
        free(rel);
        root_level = 0;
        if (!pending.count) break;
        pending.count--;
        dir = pending.items[pending.count].folder;
        rel = pending.items[pending.count].rel;
    }
    free(pending.items);
    qsort(l->items, l->count, sizeof *l->items, ms_found_cmp);
}

/* Every mod folder of the store. */
static void ms_find_store(ms_found_list *l, const wchar_t *root)
{
    memset(l, 0, sizeof *l);
    ms_find_mods(l, root, L"", 1, NULL);
}

/* Whether `path` is mods\maps\ or lies in it (SH_MS_RETIRED_PLACES). */
static int ms_in_retired_area(const wchar_t *path, const wchar_t *root)
{
    size_t n = wcslen(root), pl = sizeof SH_MS_RETIRED_PLACES - 1;
    return ms_inside(path, root) && !_wcsnicmp(path + n + 1, L"" SH_MS_RETIRED_PLACES, pl) &&
           (path[n + 1 + pl] == L'\\' || path[n + 1 + pl] == 0);
}

/* `path` is a place of the store a mod folder can be: strictly inside the root, with no mod folder between it and
 * the root (a folder inside a mod is that mod's content, not a mod), and not in mods\maps\. */
static int ms_store_place(const wchar_t *path, const wchar_t *root)
{
    wchar_t *copy, *p;
    size_t n = wcslen(root);
    if (!ms_inside(path, root) || ms_in_retired_area(path, root)) return 0;
    copy = _wcsdup(path);
    if (!copy) return 0;
    for (p = copy + n + 1; (p = wcschr(p, L'\\')) != NULL; p++) {
        int inner;
        *p = 0;
        inner = ms_has_descriptor(copy);
        *p = L'\\';
        if (inner) { free(copy); return 0; }
    }
    free(copy);
    return 1;
}

/* `path` is a mod folder of the store: such a place, holding a descriptor. */
static int ms_store_mod_folder(const wchar_t *path, const wchar_t *root)
{
    return ms_has_descriptor(path) && ms_store_place(path, root);
}

/* `path` is a folder the store lists (sh_ms_enumerate): a mod folder, or a folder that is no mod and holds no file
 * at any depth (SH_MS_EMPTY_FOLDER). Uninstall removes exactly these. */
static int ms_store_listed_folder(const wchar_t *path, const wchar_t *root)
{
    if (!ms_store_place(path, root)) return 0;
    return ms_has_descriptor(path) || ms_tree_has_file(path) == 0;
}

/* ------------------------------------------------------- enumeration ---- */

int sh_ms_entry_usable(const sh_ms_entry *e)
{
    return e && e->loaded && e->sizes_ok && e->validated && !e->refused;
}

int sh_ms_entry_matches(const sh_ms_entry *e, const char *spec)
{
    size_t n;
    char *norm;
    int hit;
    if (!e || !spec || !spec[0] || !e->name || !(norm = _strdup(spec))) return 0;
    for (n = 0; norm[n]; n++) if (norm[n] == '/') norm[n] = '\\';
    hit = !_stricmp(e->name, norm) ||
          (strchr(e->name, '\\') && !strchr(norm, '\\') && !_stricmp(ms_leaf(e->name), norm));   /* a nested folder by its own name */
    free(norm);
    return hit || (e->salt[0] && !_stricmp(e->salt, spec));
}

static sh_ms_entry *ms_add_entry(sh_ms_list *l)
{
    if (l->count == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 16;
        sh_ms_entry *grown = (sh_ms_entry *)realloc(l->items, sizeof(sh_ms_entry) * cap);
        if (!grown) return NULL;
        l->items = grown;
        l->cap = cap;
    }
    memset(&l->items[l->count], 0, sizeof(sh_ms_entry));
    return &l->items[l->count++];
}

void sh_ms_list_free(sh_ms_list *l)
{
    size_t i;
    if (!l) return;
    for (i = 0; i < l->count; i++) {
        sh_mb_free(&l->items[i].bundle);
        free(l->items[i].folder);
        free(l->items[i].name);
        free(l->items[i].key);
        free(l->items[i].cause);
    }
    free(l->items);
    memset(l, 0, sizeof *l);
}

/* Replace the entry's cause with a copy of `text`. */
static void ms_entry_cause(sh_ms_entry *e, const char *text)
{
    char *copy = _strdup(text ? text : "");
    if (!copy) return;
    free(e->cause);
    e->cause = copy;
}

/* A folder of the store that is no mod and holds no file: listed refused with SH_MS_EMPTY_FOLDER, so the Mods tab
 * can say so and open or remove it. It serves nothing and no scan builds it. */
static void ms_load_empty(sh_ms_list *l, const wchar_t *folder, const wchar_t *rel)
{
    sh_ms_entry *e = ms_add_entry(l);
    if (!e) return;
    e->folder = sh_mb_utf8(folder);
    e->name = sh_mb_utf8(rel);
    e->key = e->name ? _strdup(e->name) : NULL;
    e->cause = _strdup(SH_MS_EMPTY_FOLDER);
    if (!e->folder || !e->name || !e->key || !e->cause) {
        free(e->folder); free(e->name); free(e->key); free(e->cause);
        l->count--;
        return;
    }
    e->state = SH_MB_DESC_UNREADABLE;
    e->refused = 1;
}

static void ms_block_salt(const wchar_t *folder, char out[SH_SALT_LEN + 1]);

static void ms_load_entry(sh_ms_list *l, const wchar_t *folder, const wchar_t *rel, int load_bundle)
{
    sh_ms_entry *e;
    char *why = NULL, *recorded = NULL, *unparsable = NULL;
    size_t i;
    if (!ms_has_descriptor(folder)) return;
    e = ms_add_entry(l);
    if (!e) return;
    e->folder = sh_mb_utf8(folder);
    e->name = sh_mb_utf8(rel);
    e->key = e->name ? _strdup(e->name) : NULL;
    e->cause = _strdup("");
    if (!e->folder || !e->name || !e->key || !e->cause) {
        /* Out of memory: the entry is dropped, never listed half-made. */
        free(e->folder); free(e->name); free(e->key); free(e->cause);
        l->count--;
        return;
    }
    recorded = sh_ms_build_cause(e->folder);
    if (!load_bundle) {
        if (recorded) { free(e->cause); e->cause = recorded; }
        return;
    }
    e->state = sh_mb_descriptor_state_why(e->folder, &why);
    if (sh_ms_boot_pending_folder(e->folder)) {
        ms_block_salt(folder, e->salt);
        char *key = e->salt[0] ? _strdup(e->salt) : NULL;
        if (key) { free(e->key); e->key = key; }
        ms_entry_cause(e, "Snapmap+ is building this mod.");
        goto done;
    }
    switch (e->state) {
    case SH_MB_DESC_FRESH:
        if (recorded) {
            ms_entry_cause(e, recorded);
        } else {
            ms_entry_cause(e, "a new mod, not built yet (Refresh in the Mods tab builds it)");
        }
        goto done;
    case SH_MB_DESC_BUILT:
        break;
    default:
        e->refused = 1;
        if (e->state == SH_MB_DESC_UNREADABLE && sh_ms_descriptor_unparsable(e->folder, &unparsable))
            ms_entry_cause(e, unparsable);
        else ms_entry_cause(e, why && why[0] ? why : "This mod folder's mod.json cannot be read; close any program holding it and press Refresh");
        goto done;
    }
    e->loaded = sh_mb_load_folder(e->folder, &e->bundle);
    /* The salt is read with the block even when the build is not there. */
    if (sh_salt_valid(e->bundle.id, strlen(e->bundle.id))) {
        char *key = _strdup(e->bundle.id);
        strcpy_s(e->salt, sizeof e->salt, e->bundle.id);
        if (key) { free(e->key); e->key = key; }
    }
    e->installed_at = e->bundle.built;
    if (!e->loaded) {
        if (recorded) ms_entry_cause(e, recorded);
        else if (!strcmp(sh_mb_first_cause(&e->bundle), "not built yet"))
            ms_entry_cause(e, "not built yet (Refresh in the Mods tab builds it)");
        else ms_entry_cause(e, sh_mb_first_cause(&e->bundle)[0] ? sh_mb_first_cause(&e->bundle) : "mod.json unreadable");
        goto done;
    }
    free(why);
    why = NULL;
    if (!sh_mb_salt_paths_check(&e->bundle, &why)) {
        e->refused = 1;
        ms_entry_cause(e, why);
        goto done;
    }
    e->validated = e->bundle.validated;
    e->sizes_ok = 1;
    for (i = 0; i < e->bundle.file_count; i++) {
        unsigned long long size = 0;
        wchar_t *p;
        int present;
        if (e->bundle.files[i].stock) continue;   /* installed content: checked at install and verify */
        p = sh_mb_payload_wpath(folder, e->bundle.files[i].path);
        present = p && ms_file_size(p, &size);
        free(p);
        if (!present || size != e->bundle.files[i].size) {
            char *text = sh_textf("%s is %s", e->bundle.files[i].path,
                                  present ? "not the size its build records" : "missing");
            e->sizes_ok = 0;
            if (text) { free(e->cause); e->cause = text; }
            break;
        }
    }
    if (!e->validated && e->sizes_ok)
        ms_entry_cause(e, sh_mb_state_cause(&e->bundle)[0] ? sh_mb_state_cause(&e->bundle) : "failed verification");
done:
    free(why);
    free(recorded);
    free(unparsable);
}

static mpj *ms_salts_record(void);
static mpj *ms_subscriptions_record(void);
static wchar_t *ms_ws_root_w(const wchar_t *mods_root);
static int ms_salt_foreign_workshop(const mpj *subs, const wchar_t *ws_root, const char *salt);
static int ms_keeps_salt(const mpj *rec, const char *salt, const char *a_name, const char *a_folder, const char *b_name,
                         const char *b_folder);

/* The copy rule's order (ms_keeps_salt): 1 when a keeps the salt over b. */
static int ms_older(const mpj *rec, const sh_ms_entry *a, const sh_ms_entry *b)
{
    return ms_keeps_salt(rec, a->salt, a->name, a->folder, b->name, b->folder);
}

/* A local folder shadows its Workshop subscription. Only another local folder
 * can make it a duplicate, even before the subscription has been downloaded. */
static void ms_mark_duplicates(sh_ms_list *l)
{
    size_t i, k, *keeper;
    mpj *rec;
    if (!l->count || !(keeper = (size_t *)malloc(l->count * sizeof *keeper))) return;
    rec = ms_salts_record();
    for (i = 0; i < l->count; i++) {
        const sh_ms_entry *e = &l->items[i];
        keeper[i] = (size_t)-1;
        if (!e->salt[0] || e->refused) continue;
        for (k = 0; k < l->count; k++) {
            const sh_ms_entry *o = &l->items[k];
            if (k == i || o->refused || !o->salt[0] || _stricmp(o->salt, e->salt)) continue;
            if (ms_older(rec, o, e) && (keeper[i] == (size_t)-1 || ms_older(rec, o, &l->items[keeper[i]]))) keeper[i] = k;
        }
    }
    mpj_free(rec);
    for (i = 0; i < l->count; i++) {
        sh_ms_entry *e = &l->items[i];
        if (keeper[i] == (size_t)-1) continue;
        e->refused = 1;
        {
            /* A copy the scan could not give a new salt (its binaries name
             * the salt, as an outside converter's do) says why, plainly;
             * any other waits for the scan's new salt. */
            char *why = sh_ms_build_cause(e->folder);
            if (!why)
                why = sh_textf("%s is a copy of your folder %s; Refresh in the Mods tab makes it a new mod", e->name,
                               l->items[keeper[i]].name);
            if (why) { free(e->cause); e->cause = why; }
        }
    }
    free(keeper);
}

static int ms_entry_cmp(const void *a, const void *b)
{
    const sh_ms_entry *x = (const sh_ms_entry *)a, *y = (const sh_ms_entry *)b;
    int c = _stricmp(x->name, y->name);
    return c ? c : strcmp(x->name, y->name);
}

int sh_ms_folder_is_mod(const char *folder)
{
    wchar_t *w = folder && folder[0] ? sh_mb_wpath(folder) : NULL;
    int r = w && ms_is_dir(w) && ms_has_descriptor(w);
    free(w);
    return r;
}

int sh_ms_find_mods(const char *dir, char ***out, size_t *count)
{
    wchar_t *w, *root;
    ms_found_list found;
    size_t i;
    char **list = NULL;
    if (out) *out = NULL;
    if (count) *count = 0;
    if (!dir || !dir[0] || !out || !count) return 0;
    w = sh_mb_wpath(dir);
    if (!w || !ms_is_dir(w)) { free(w); return 0; }
    root = ms_wroot();
    memset(&found, 0, sizeof found);
    ms_find_mods(&found, w, L"", root && !_wcsicmp(root, w), NULL);
    free(root);
    free(w);
    if (found.count) {
        list = (char **)calloc(found.count, sizeof *list);
        if (!list) { ms_found_free(&found); return 0; }
        for (i = 0; i < found.count; i++) list[i] = sh_mb_utf8(found.items[i].folder);
    }
    *out = list;
    *count = found.count;
    ms_found_free(&found);
    return 1;
}

void sh_ms_find_free(char **folders, size_t count)
{
    size_t i;
    if (!folders) return;
    for (i = 0; i < count; i++) free(folders[i]);
    free(folders);
}

int sh_ms_walk(sh_ms_walk_fn fn, void *ctx)
{
    wchar_t *root = ms_wroot();
    ms_found_list found;
    size_t i;
    if (!root) return 0;
    if (!fn || !ms_exists(root)) { free(root); return 1; }
    ms_find_store(&found, root);
    for (i = 0; i < found.count; i++) {
        char *folder = sh_mb_utf8(found.items[i].folder), *name = sh_mb_utf8(found.items[i].rel);
        int stop = 0;
        if (folder && name) stop = fn(ctx, folder, name);
        free(folder);
        free(name);
        if (stop) break;
    }
    ms_found_free(&found);
    free(root);
    return 1;
}

/* Follow just the selected branch of the store walk. Check each real directory name before
 * descending, so aliases, links, work folders and paths inside another mod cannot select a mod. */
int sh_ms_inspect(const char *name, int load_bundle, sh_ms_list *out)
{
    wchar_t *root, *folder, *rel, *part;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    if (!name || !name[0] || strpbrk(name, ":/*?")) return 1;
    root = ms_wroot();
    if (!root) return 0;
    folder = ms_wjoin_utf8(root, name);
    if (!folder) { free(root); return 0; }
    if (ms_in_retired_area(folder, root)) goto done;
    rel = folder + wcslen(root) + 1;
    for (part = rel; ; ) {
        WIN32_FIND_DATAW fd;
        HANDLE h;
        wchar_t *sep = wcschr(part, L'\\');
        if (sep) *sep = 0;
        if (!*part || *part == L'.') break;
        h = FindFirstFileExW(folder, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
        if (h == INVALID_HANDLE_VALUE) break;
        FindClose(h);
        if (!ms_candidate(&fd) || _wcsicmp(fd.cFileName, part)) break;
        if (!sep) {
            if (ms_has_descriptor(folder)) ms_load_entry(out, folder, rel, load_bundle);
            else if (load_bundle && ms_tree_has_file(folder) == 0) ms_load_empty(out, folder, rel);
            break;
        }
        if (ms_has_descriptor(folder)) break;
        *sep = L'\\';
        part = sep + 1;
    }
done:
    free(folder);
    free(root);
    return 1;
}

#ifdef SH_MODUI_TESTING
static LONG g_test_enumerations;
int sh_ms_test_enumerations(void) { return InterlockedCompareExchange(&g_test_enumerations, 0, 0); }
#endif

int sh_ms_enumerate(sh_ms_list *out)
{
#ifdef SH_MODUI_TESTING
    InterlockedIncrement(&g_test_enumerations);
#endif
    wchar_t *root;
    ms_found_list found, empty;
    size_t i;
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    root = ms_wroot();
    if (!root) return 0;
    if (!ms_exists(root)) { free(root); return 1; }
    memset(&found, 0, sizeof found);
    memset(&empty, 0, sizeof empty);
    ms_find_mods(&found, root, L"", 1, &empty);
    for (i = 0; i < found.count; i++) ms_load_entry(out, found.items[i].folder, found.items[i].rel, 1);
    for (i = 0; i < empty.count; i++) ms_load_empty(out, empty.items[i].folder, empty.items[i].rel);
    ms_found_free(&found);
    ms_found_free(&empty);
    free(root);
    ms_mark_duplicates(out);
    if (out->count > 1) qsort(out->items, out->count, sizeof(sh_ms_entry), ms_entry_cmp);
    return 1;
}

const sh_ms_entry *sh_ms_resolve(const sh_ms_list *l, const char *hash)
{
    const sh_ms_entry *first = NULL;
    size_t i;
    if (!l || !hash || !hash[0]) return NULL;
    for (i = 0; i < l->count; i++) {
        const sh_ms_entry *e = &l->items[i];
        if (!e->loaded || !e->bundle.hash[0] || _stricmp(e->bundle.hash, hash)) continue;
        if (sh_ms_entry_usable(e)) return e;
        if (!first) first = e;
    }
    return first;
}

const sh_ms_entry *sh_ms_find_salt(const sh_ms_list *l, const char *salt, const char *hash)
{
    const sh_ms_entry *first = NULL;
    size_t i;
    if (!l || !salt || !salt[0]) return NULL;
    for (i = 0; i < l->count; i++) {
        const sh_ms_entry *e = &l->items[i];
        if (e->refused || !e->salt[0] || _stricmp(e->salt, salt)) continue;
        if (hash && (!e->loaded || _stricmp(e->bundle.hash, hash))) continue;
        if (sh_ms_entry_usable(e)) return e;
        if (!first) first = e;
    }
    return first;
}

static PVOID volatile g_build_listener;
void sh_ms_set_build_listener(sh_ms_build_listener fn) { InterlockedExchangePointer(&g_build_listener, (PVOID)fn); }

int sh_ms_note_build(const char *folder, const sh_mb_bundle *b)
{
    sh_ms_build_listener heard;
    if (!folder || !b) return 0;
    ms_note_cause(folder, NULL);   /* a build succeeded: the recorded failure is cleared */
    heard = (sh_ms_build_listener)InterlockedCompareExchangePointer(&g_build_listener, NULL, NULL);
    if (heard) heard(b, folder);
    return 1;
}

/* ------------------------------------------------------------ salts ---- */

/* Every salt a folder of the store holds (built, failed or salted only), read
 * from the blocks alone: a new salt is never one of them. */
typedef struct ms_salts { char (*s)[SH_SALT_LEN + 1]; size_t n, cap; const char *also; } ms_salts;

static void ms_salts_add(ms_salts *h, const char *salt)
{
    if (!sh_salt_valid(salt, strlen(salt))) return;
    if (h->n == h->cap) {
        size_t cap = h->cap ? h->cap * 2 : 32;
        char (*grown)[SH_SALT_LEN + 1] = realloc(h->s, cap * sizeof *grown);
        if (!grown) return;
        h->s = grown;
        h->cap = cap;
    }
    strcpy_s(h->s[h->n++], SH_SALT_LEN + 1, salt);
}

/* The block's salt of a mod.json, or "" (no block, or no valid salt). */
static void ms_block_salt(const wchar_t *folder, char out[SH_SALT_LEN + 1])
{
    wchar_t *p = ms_wjoin(folder, L"mod.json");
    size_t len = 0;
    char *text = p ? ms_read_text(p, (size_t)-1, &len) : NULL;
    size_t start = text && len >= 3 && !memcmp(text, "\xef\xbb\xbf", 3) ? 3 : 0;
    mpj *j = text ? mpj_parse_decoded(text + start, len - start, 128) : NULL;
    const mpj *block = j ? mpj_get(j, SH_MB_BLOCK_KEY) : NULL, *s = block ? mpj_get(block, "salt") : NULL;
    out[0] = 0;
    if (s && s->type == MPJ_STR && s->text && sh_salt_valid(s->text, strlen(s->text))) strcpy_s(out, SH_SALT_LEN + 1, s->text);
    mpj_free(j);
    free(text);
    free(p);
}

/* The record is read once per profile, and replaced under the same named
 * lock as its other sections. Never wait for the store with a reader lock
 * held. A failed read is retried and never overwritten by an empty set. */
#define MS_DISABLED_SECTION "disabledMods"
static SRWLOCK g_disabled_lock = SRWLOCK_INIT;
static const char *g_disabled_root;
static mpj *g_disabled;

static mpj *ms_disabled_read(const char *root)
{
    char *text = NULL;
    int found = sh_mb_record_get(root, MS_DISABLED_SECTION, &text);
    mpj *doc = !found ? mpj_new(MPJ_OBJ) : text ? mpj_parse(text, strlen(text)) : NULL;
    free(text);
    if (doc && doc->type != MPJ_OBJ) { mpj_free(doc); return NULL; }
    return doc;
}

static void ms_disabled_publish(const char *root, mpj *doc)
{
    AcquireSRWLockExclusive(&g_disabled_lock);
    mpj *old = g_disabled;
    g_disabled = doc;
    g_disabled_root = root;
    ReleaseSRWLockExclusive(&g_disabled_lock);
    mpj_free(old);
}

/* NULL asks whether the library has any exclusions at all. */
int sh_ms_disabled(const char *salt)
{
    const char *root = sh_ms_root();
    if (!root) return 0;
    AcquireSRWLockShared(&g_disabled_lock);
    if (g_disabled_root != root) {
        ReleaseSRWLockShared(&g_disabled_lock);
        sh_mb_record_lock(root);
        mpj *doc = ms_disabled_read(root);
        if (doc) ms_disabled_publish(root, doc);
        sh_mb_record_unlock();
        if (!doc) return 0;
        AcquireSRWLockShared(&g_disabled_lock);
    }
    int disabled = salt ? mpj_get(g_disabled, salt) != NULL : g_disabled->n > 0;
    ReleaseSRWLockShared(&g_disabled_lock);
    return disabled;
}

int sh_ms_disabled_folder(const char *root, const char *folder)
{
    const char *profile = sh_ms_root();
    if (!profile || _stricmp(root, profile) || !sh_ms_disabled(NULL)) return 0;
    char salt[SH_SALT_LEN + 1] = "";
    wchar_t *path = sh_mb_wpath(folder);
    if (path) ms_block_salt(path, salt);
    free(path);
    return *salt && sh_ms_disabled(salt);
}

int sh_ms_set_disabled(const char *salt, int disabled)
{
    const char *root = sh_ms_root();
    char *json = NULL;
    int ok = 0;
    if (!root || !salt || !sh_salt_valid(salt, strlen(salt))) return 0;
    sh_mb_record_lock(root);
    mpj *doc = ms_disabled_read(root);
    if (doc) {
        if (!disabled) mpj_drop(doc, salt);
        else if (!mpj_set(doc, salt, mpj_new_int(1))) goto done;
        if (doc->n && !(json = mpj_dump(doc, NULL))) goto done;
        if ((ok = sh_mb_record_put(root, MS_DISABLED_SECTION, json)) != 0)
            ms_disabled_publish(root, doc);
    }
done:
    sh_mb_record_unlock();
    if (!ok) mpj_free(doc);
    free(json);
    return ok;
}

static mpj *ms_subscriptions_record(void)
{
    const char *rootu = sh_ms_root();
    char *text = NULL;
    mpj *doc = NULL;
    if (!rootu) return NULL;
    if (sh_mb_record_get(rootu, "subscriptions", &text) == 1 && text) doc = mpj_parse(text, strlen(text));
    free(text);
    if (doc && doc->type != MPJ_OBJ) { mpj_free(doc); doc = NULL; }
    return doc;
}

static wchar_t *ms_ws_root_w(const wchar_t *mods_root)
{
    const wchar_t *slash;
    wchar_t *parent, *ws;
    size_t len;
    if (!mods_root) return NULL;
    len = wcslen(mods_root);
    while (len > 0 && mods_root[len - 1] == L'\\') len--;
    slash = len ? wcsrchr(mods_root, L'\\') : NULL;
    if (!slash || slash >= mods_root + len) return NULL;
    parent = (wchar_t *)malloc(((size_t)(slash - mods_root) + 1) * sizeof *parent);
    if (!parent) return NULL;
    memcpy(parent, mods_root, (size_t)(slash - mods_root) * sizeof *parent);
    parent[slash - mods_root] = 0;
    ws = ms_wjoin(parent, L"workshop");
    free(parent);
    return ws;
}

/* 1 when `salt` belongs to a Workshop mod on this computer that this computer does not own (`subscriptions.<salt>`
 * without `owned`, or a `<data>\workshop\<salt>` release folder not marked `owned`). */
static int ms_salt_foreign_workshop(const mpj *subs, const wchar_t *ws_root, const char *salt)
{
    int i;
    if (!salt || !sh_salt_valid(salt, strlen(salt))) return 0;
    if (subs && subs->type == MPJ_OBJ) {
        for (i = 0; i < subs->n; i++) {
            const mpj *entry, *owned;
            if (!subs->keys[i] || _stricmp(subs->keys[i], salt)) continue;
            entry = subs->items[i];
            owned = entry && entry->type == MPJ_OBJ ? mpj_get(entry, "owned") : NULL;
            if (owned && ((mpj_is_num(owned) && mpj_int(owned) != 0) || (owned->type == MPJ_BOOL && owned->b)))
                return 0;
            return 1;
        }
    }
    if (ws_root && ms_is_dir(ws_root)) {
        wchar_t *dir = ms_wjoin_utf8(ws_root, salt);
        int present = dir && ms_is_dir(dir);
        free(dir);
        if (present) return 1;
    }
    return 0;
}

static void ms_salts_read(ms_salts *h, const char *also)
{
    wchar_t *root = ms_wroot(), *ws_root;
    ms_found_list found;
    mpj *subs;
    size_t i;
    int k;
    memset(h, 0, sizeof *h);
    h->also = also;
    if (!root) return;
    ms_find_store(&found, root);
    for (i = 0; i < found.count; i++) {
        char s[SH_SALT_LEN + 1];
        ms_block_salt(found.items[i].folder, s);
        if (s[0]) ms_salts_add(h, s);
    }
    ms_found_free(&found);
    subs = ms_subscriptions_record();
    for (k = 0; subs && k < subs->n; k++)
        if (subs->keys[k]) ms_salts_add(h, subs->keys[k]);
    mpj_free(subs);
    ws_root = ms_ws_root_w(root);
    if (ws_root && ms_is_dir(ws_root)) {
        wchar_t *pat = ms_wjoin(ws_root, L"*");
        WIN32_FIND_DATAW fd;
        HANDLE hf = pat ? FindFirstFileExW(pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0) : INVALID_HANDLE_VALUE;
        free(pat);
        while (hf != INVALID_HANDLE_VALUE) {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.') {
                char *u = sh_mb_utf8(fd.cFileName);
                if (u && sh_salt_valid(u, strlen(u))) ms_salts_add(h, u);
                free(u);
            }
            if (!FindNextFileW(hf, &fd)) { FindClose(hf); hf = INVALID_HANDLE_VALUE; }
        }
    }
    free(ws_root);
    free(root);
}

static int ms_salt_held(void *ctx, const char *salt)
{
    const ms_salts *h = (const ms_salts *)ctx;
    size_t i;
    if (h->also && !_stricmp(h->also, salt)) return 1;
    for (i = 0; i < h->n; i++) if (!_stricmp(h->s[i], salt)) return 1;
    return 0;
}

/* A new salt no folder of the store holds (nor `also`). */
static int ms_new_salt(char out[SH_SALT_LEN + 1], const char *also)
{
    ms_salts h;
    int ok;
    ms_salts_read(&h, also);
    ok = sh_salt_generate_except(out, ms_salt_held, &h);
    free(h.s);
    return ok;
}


/* The salting's plan (sh_ms_assign_salt): every file of the folder is read and rewritten in memory first,
 * mods/<from>/ to mods/<salt>/ in texts and in the folder segments of paths under assets/. A binary naming
 * mods/<from>/ refuses a new folder and is kept as it is in a copy of a salted mod (serving maps it); a new
 * folder serves nothing until its block records a build. */
#define MS_RK_CHUNK    (4u << 20)   /* a binary is scanned in pieces; a text, of any size, is read whole */

typedef struct ms_rk_file {
    char *rel, *new_rel;      /* under the folder, '/'-separated */
    char *text;               /* rewritten bytes, or NULL to keep the file */
    size_t text_len;
    int dir;
} ms_rk_file;

typedef struct ms_rk {
    ms_rk_file *f;
    sh_mb_bundle previous;
    size_t n, cap;
    const char *leaf, *key;      /* from (NULL: no mods/<from>/ rewrite), and the salt */
    const sh_mb_strkey *skeys;   /* the strings keys renamed "<salt>_<key>" */
    size_t nskeys;
    char bank_from[SH_MB_BANK_STEM_MAX + 1];   /* a bank stem prefix that becomes "<salt>_", or "" */
    int keep;                    /* a folder that has its salt: binaries naming mods/<from>/ are left alone */
    int spelled_ok;              /* `from` is the salt a copy carried: a binary naming mods/<from>/ keeps it, and the
                                    build records it as "spelled", which serving maps to the new salt */
    unsigned spelled;            /* such binaries kept */
    unsigned refs, rewritten, moved, srefs, banks;
    int failed;
    char *cause;                 /* the first failure (ms_rk_fail) */
} ms_rk;

static void ms_rk_free(ms_rk *r)
{
    size_t i;
    sh_mb_free(&r->previous);
    for (i = 0; i < r->n; i++) { free(r->f[i].rel); free(r->f[i].new_rel); free(r->f[i].text); }
    free(r->f);
    free(r->cause);
    r->f = NULL;
    r->cause = NULL;
    r->n = r->cap = 0;
}

static void ms_rk_fail(ms_rk *r, const char *fmt, ...)
{
    va_list ap;
    if (r->failed) return;
    r->failed = 1;
    va_start(ap, fmt);
    r->cause = sh_vtextf(fmt, ap);
    va_end(ap);
}

/* 1 when the file holds no NUL byte (a text, of any size), 0 when it does (a
 * binary), -1 when it cannot be read. Read in pieces. */
static int ms_rk_is_text(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    char *buf;
    int text = 1;
    if (h == INVALID_HANDLE_VALUE) return -1;
    buf = (char *)malloc(MS_RK_CHUNK);
    if (!buf) { CloseHandle(h); return -1; }
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(h, buf, MS_RK_CHUNK, &got, NULL)) { text = -1; break; }
        if (!got) break;
        if (memchr(buf, 0, got)) { text = 0; break; }
    }
    free(buf);
    CloseHandle(h);
    return text;
}

/* Whether a binary file names the folder (1) or one of the renamed strings
 * keys (2), scanned in pieces whatever its size; 0 neither, -1 when it
 * cannot be read. */
static int ms_rk_binary_names(const wchar_t *path, const ms_rk *r)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    size_t keep = (r->leaf ? strlen(r->leaf) : 0) + 8, have = 0, k;
    char *buf;
    int hit = 0;
    if (h == INVALID_HANDLE_VALUE) return -1;
    for (k = 0; k < r->nskeys; k++) if (strlen(r->skeys[k].from) + 8 > keep) keep = strlen(r->skeys[k].from) + 8;
    buf = (char *)malloc(MS_RK_CHUNK + keep);
    if (!buf) { CloseHandle(h); return -1; }
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(h, buf + have, MS_RK_CHUNK, &got, NULL)) { hit = -1; break; }
        if (!got) break;
        have += got;
        if (r->leaf && sh_mb_rekey_text(buf, have, r->leaf, "k", NULL, NULL)) { hit = 1; break; }
        if (r->nskeys && sh_mb_restr_text(buf, have, r->skeys, r->nskeys, NULL, NULL) > 0) { hit = 2; break; }
        /* Keep the tail, so a name split across two pieces is still seen. */
        if (have > keep) { memmove(buf, buf + have - keep, keep); have = keep; }
    }
    free(buf);
    CloseHandle(h);
    return hit;
}

static ms_rk_file *ms_rk_add(ms_rk *r)
{
    if (r->n == r->cap) {
        size_t cap = r->cap ? r->cap * 2 : 64;
        ms_rk_file *grown = (ms_rk_file *)realloc(r->f, cap * sizeof *grown);
        if (!grown) return NULL;
        r->f = grown;
        r->cap = cap;
    }
    memset(&r->f[r->n], 0, sizeof r->f[r->n]);
    return &r->f[r->n++];
}

/* A sound bank: Wwise opens it by file name and the bank's id is FNV-1 of the
 * name, so a bank named for the folder ("<folder name>_x.bnk") is renamed
 * "<salt>_x.bnk", and a bank whose BKHD id does not match its (new) name has
 * the 4 id bytes corrected. Anything else is left to the build. */
static void ms_rk_bank(ms_rk *r, ms_rk_file *f, const wchar_t *path, const char *child)
{
    char stem[SH_MB_BANK_STEM_MAX + 1], low[SH_MB_BANK_STEM_MAX + 1], to[SH_MB_BANK_STEM_MAX + SH_SALT_LEN + 2];
    size_t i, len = 0, bl = strlen(r->bank_from);
    unsigned char *bytes;
    uint32_t id, want;
    if (!sh_mb_bank_stem(child + 7, stem, sizeof stem)) return;
    for (i = 0; stem[i]; i++) low[i] = (char)tolower((unsigned char)stem[i]);
    low[i] = 0;
    strcpy_s(to, sizeof to, stem);
    if (bl && !strncmp(low, r->bank_from, bl) && low[bl] == '_' && low[bl + 1])
        _snprintf_s(to, sizeof to, _TRUNCATE, "%s_%s", r->key, stem + bl + 1);
    if (strlen(to) > SH_MB_BANK_STEM_MAX) return;   /* the build names the length rule */
    want = sh_mb_fnv1_lower(to, strlen(to));
    if (r->keep && !strcmp(to, stem)) {
        const unsigned char *head = sh_mb_cached_prefix(&r->previous, child, path, &len);
        if (len >= 16 && !memcmp(head, "BKHD", 4) && !memcmp(head + 12, &want, 4)) return;
    }
    bytes = (unsigned char *)ms_read_text(path, (size_t)-1, &len);
    if (!bytes) return;   /* the build reads it again and names what is wrong */
    if (len < 16 || memcmp(bytes, "BKHD", 4)) { free(bytes); return; }
    memcpy(&id, bytes + 12, 4);
    if (id == want && !strcmp(to, stem)) { free(bytes); return; }
    memcpy(bytes + 12, &want, 4);
    if (strcmp(to, stem)) {
        size_t dl = strlen(child) - strlen(stem) - 4;   /* "assets/sound/soundbanks/pc/" as written */
        free(f->new_rel);
        f->new_rel = sh_textf("%.*s%s%s", (int)dl, child, to, child + dl + strlen(stem));
        if (!f->new_rel) { free(bytes); ms_rk_fail(r, "out of memory"); return; }
        r->moved++;
    }
    f->text = (char *)bytes;
    f->text_len = len;
    r->banks++;
}

static int ms_word(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

size_t sh_ms_rebank_text(const char *t, size_t n, const sh_ms_bank_rename *names, size_t count, char **out,
                         size_t *out_len)
{
    size_t i, k, w = 0, hits = 0, grow = 0;
    char *o;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    /* Each stem is at most SH_MB_BANK_STEM_MAX: a hit grows the text by at most that. */
    for (i = 0; i < n; i++) {
        if (i && ms_word(t[i - 1])) continue;
        for (k = 0; k < count; k++) {
            size_t fl = strlen(names[k].from);
            if (fl && i + fl <= n && !_strnicmp(t + i, names[k].from, fl) && (i + fl == n || !ms_word(t[i + fl]))) {
                hits++;
                grow += strlen(names[k].to);
                break;
            }
        }
    }
    if (!hits || !out) return hits;
    if (!(o = (char *)malloc(n + grow + 1))) return (size_t)-1;
    for (i = 0; i < n;) {
        int hit = 0;
        if (!i || !ms_word(t[i - 1]))
            for (k = 0; k < count && !hit; k++) {
                size_t fl = strlen(names[k].from), tl = strlen(names[k].to);
                if (fl && i + fl <= n && !_strnicmp(t + i, names[k].from, fl) && (i + fl == n || !ms_word(t[i + fl]))) {
                    memcpy(o + w, names[k].to, tl);
                    w += tl;
                    i += fl;
                    hit = 1;
                }
            }
        if (!hit) o[w++] = t[i++];
    }
    o[w] = 0;
    *out = o;
    if (out_len) *out_len = w;
    return hits;
}

/* The banks the plan renames, then every text of the folder that names them (mod.json in *modjson among them):
 * Wwise finds a bank by file name, so a decl or script naming the old stem would lose its sound. Rewritten
 * texts are rewritten again; other texts are read. */
static void ms_rk_rebank(ms_rk *r, const wchar_t *src, char **modjson, size_t *mlen)
{
    sh_ms_bank_rename *names = NULL;
    size_t i, count = 0;
    for (i = 0; i < r->n; i++) {
        const ms_rk_file *f = &r->f[i];
        char a[SH_MB_BANK_STEM_MAX + 1], b[SH_MB_BANK_STEM_MAX + 1];
        if (f->dir || _strnicmp(f->rel, "assets/", 7) || !sh_mb_bank_stem(f->rel + 7, a, sizeof a) ||
            !sh_mb_bank_stem(f->new_rel + 7, b, sizeof b) || !strcmp(a, b))
            continue;
        if (!count || !(count & (count - 1))) {
            sh_ms_bank_rename *grown = (sh_ms_bank_rename *)realloc(names, (count ? count * 2 : 4) * sizeof *names);
            if (!grown) { ms_rk_fail(r, "out of memory"); free(names); return; }
            names = grown;
        }
        strcpy_s(names[count].from, sizeof names[count].from, a);
        strcpy_s(names[count].to, sizeof names[count].to, b);
        count++;
    }
    if (!count) return;
    for (i = 0; i < r->n && !r->failed; i++) {
        ms_rk_file *f = &r->f[i];
        char *t = f->text, *o = NULL, *a = NULL;
        size_t len = f->text_len, ol = 0, c;
        if (f->dir || _strnicmp(f->rel, "assets/", 7) || sh_mb_bank_stem(f->rel + 7, NULL, 0)) continue;
        if (!t) {
            wchar_t *p = ms_wjoin_utf8(src, f->rel);
            t = a = p && ms_rk_is_text(p) == 1 ? ms_read_text(p, (size_t)-1, &len) : NULL;
            free(p);
            if (!t) continue;   /* a binary */
        }
        c = sh_ms_rebank_text(t, len, names, count, &o, &ol);
        if (c == (size_t)-1) ms_rk_fail(r, "out of memory");
        else if (c) {
            if (!f->text) r->rewritten++;
            free(f->text);
            f->text = o;
            f->text_len = ol;
        }
        free(a);
    }
    if (!r->failed) {
        char *o = NULL;
        size_t ol = 0, c = sh_ms_rebank_text(*modjson, *mlen, names, count, &o, &ol);
        if (c == (size_t)-1) ms_rk_fail(r, "out of memory");
        else if (c) { free(*modjson); *modjson = o; *mlen = ol; }
    }
    free(names);
}

/* Read the tree below `dir` (rel "" at the folder itself) into the plan. */

/* One entry `fd` of the folder `dir` (`rel` below the mod folder, "" at the
 * folder itself) into the plan; a folder joins `pending`. */
typedef struct ms_rk_dir { wchar_t *dir; char *rel; } ms_rk_dir;
typedef struct ms_rk_dirs { ms_rk_dir *d; size_t n, cap; } ms_rk_dirs;

static void ms_rk_entry(ms_rk *r, const wchar_t *dir, const char *rel, const WIN32_FIND_DATAW *fd, ms_rk_dirs *pending)
{
    char *name, *child, *moved = NULL;
    wchar_t *path;
    ms_rk_file *f;
    int changed = 0, in_assets, in_mod;
    if (!wcscmp(fd->cFileName, L".") || !wcscmp(fd->cFileName, L"..")) return;
    name = sh_mb_utf8(fd->cFileName);
    if (!name) { ms_rk_fail(r, "a file name under %s is not valid Unicode", rel[0] ? rel : "the folder"); return; }
    child = sh_textf("%s%s%s", rel, rel[0] ? "/" : "", name);
    free(name);
    if (!child) { ms_rk_fail(r, "out of memory"); return; }
    if (fd->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        ms_rk_fail(r, "symbolic link or junction not allowed: %s", child);
        free(child);
        return;
    }
    if (!rel[0] && !_stricmp(child, ".build")) { free(child); return; }
    /* The descriptor is rewritten on its own (sh_mb_salt_modjson). */
    if (!rel[0] && !(fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
        (!_stricmp(child, "mod.json") || !_stricmp(child, "package.json"))) {
        free(child);
        return;
    }
    in_assets = !_strnicmp(child, "assets/", 7);
    /* a file of the mod's folders (modauthor.h): its texts follow the salt where they spell the engine's names */
    {
        const char *slash = strchr(child, '/');
        in_mod = in_assets || (slash && sh_ma_folder(child, (size_t)(slash - child)));
    }
    if (in_assets && r->leaf) {
        /* "assets/x/mods/<from>/y" -> "assets/x/mods/<salt>/y"; a
         * directory is probed with a trailing '/' so its own last
         * segment counts as a folder segment. */
        int is_dir = (fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, c = -1;
        char *probe = sh_textf("%s%s", child + 7, is_dir ? "/" : ""), *tail = NULL;
        if (probe) c = sh_mb_rekey_path(probe, r->leaf, r->key, &tail);
        free(probe);
        if (c < 0) { ms_rk_fail(r, "out of memory"); free(child); return; }
        if (c > 0) {
            size_t tl = strlen(tail);
            if (is_dir && tl && tail[tl - 1] == '/') tail[tl - 1] = 0;
            moved = sh_textf("assets/%s", tail);
            changed = 1;
        }
        free(tail);
        if (c > 0 && !moved) { ms_rk_fail(r, "out of memory"); free(child); return; }
    }
    path = ms_wjoin(dir, fd->cFileName);
    f = path ? ms_rk_add(r) : NULL;
    if (!f || !(f->rel = _strdup(child)) || !(f->new_rel = moved ? moved : _strdup(child))) {
        if (!f || !f->new_rel) free(moved);
        free(path);
        free(child);
        ms_rk_fail(r, "out of memory");
        return;
    }
    if (changed && !(fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) r->moved++;
    if (fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        f->dir = 1;
        if (pending->n == pending->cap) {
            size_t cap = pending->cap ? pending->cap * 2 : 16;
            ms_rk_dir *g = (ms_rk_dir *)realloc(pending->d, cap * sizeof *g);
            if (!g) { free(path); free(child); ms_rk_fail(r, "out of memory"); return; }
            pending->d = g;
            pending->cap = cap;
        }
        pending->d[pending->n].dir = path;
        pending->d[pending->n].rel = child;
        pending->n++;
        return;
    } else if (!in_mod) {
        /* Outside mod.json and the mod's folders (a README, desktop.ini): the
         * build ignores it, and so does the move. */
    } else if (in_assets && sh_mb_bank_stem(child + 7, NULL, 0)) {
        ms_rk_bank(r, f, path, child);
    } else {
        size_t len = 0;
        const unsigned char *head = sh_mb_cached_prefix(&r->previous, child, path, &len);
        int is_text = head && memchr(head, 0, len) ? 0 : ms_rk_is_text(path);
        char *t = is_text == 1 ? ms_read_text(path, (size_t)-1, &len) : NULL;
        if (is_text < 0 || (is_text == 1 && !t)) {
            ms_rk_fail(r, "%s could not be read (%s); the folder is unchanged", child, ms_why(GetLastError(), child, 0, 0));
        } else if (t) {
            /* A text: decl text, scripts and anything else without a NUL
             * byte. mods/<from>/ first, then the #str_ references of the
             * renamed strings keys. */
            char *out = NULL, *out2 = NULL;
            size_t out_len = 0, out2_len = 0, s = 0;
            size_t c = r->leaf ? sh_mb_rekey_text(t, len, r->leaf, r->key, &out, &out_len) : 0;
            if (c != (size_t)-1 && r->nskeys)
                s = sh_mb_restr_text(c ? out : t, c ? out_len : len, r->skeys, r->nskeys, &out2, &out2_len);
            if (c == (size_t)-1 || s == (size_t)-1) { free(out); ms_rk_fail(r, "out of memory"); }
            else {
                if (s) { free(out); out = out2; out_len = out2_len; r->srefs += (unsigned)s; }
                if (c || s) { f->text = out; f->text_len = out_len; r->refs += (unsigned)c; r->rewritten++; }
            }
        } else if (!r->keep) {
            /* A new mod's binary that spells its folder's name or one of
             * its strings cannot be renamed with it. A mod that has its
             * salt keeps its binaries as they are: the build decides. */
            int hit = r->leaf || r->nskeys ? ms_rk_binary_names(path, r) : 0;
            if (hit < 0) ms_rk_fail(r, "%s could not be read (%s); the folder is unchanged", child, ms_why(GetLastError(), child, 0, 0));
            else if (hit == 1 && r->spelled_ok) r->spelled++;   /* served under the new salt, length for length */
            else if (hit == 1)
                ms_rk_fail(r, "%s names mods/%s/ inside a binary file, which Snapmap+ cannot rename; make the mod with "
                           "New mod in the Mods tab first, then export the file under the new mod's folder", child,
                           r->leaf);
            else if (hit == 2)
                ms_rk_fail(r, "%s names one of this mod's strings (#str_) inside a binary file, which Snapmap+ cannot "
                           "rename; make the mod with New mod in the Mods tab first, then export the file with the "
                           "string names that mod's mod.json shows", child);
        }
        free(t);
    }
    free(path);
    free(child);
}

/* Read the tree below `top` into the plan, as deep as it goes (the folders
 * still to read wait on the heap; the plan is sorted afterwards). */
static void ms_rk_walk(ms_rk *r, const wchar_t *top)
{
    ms_rk_dirs pending = { NULL, 0, 0 };
    wchar_t *dir = _wcsdup(top);
    char *rel = _strdup("");
    for (;;) {
        WIN32_FIND_DATAW fd;
        wchar_t *pattern = dir && rel ? ms_wjoin(dir, L"*") : NULL;
        HANDLE h = pattern ? FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0)
                           : INVALID_HANDLE_VALUE;
        if (!dir || !rel) ms_rk_fail(r, "out of memory");
        else if (h == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_NOT_FOUND)
            ms_rk_fail(r, "cannot list %s: %s", rel[0] ? rel : "the folder", ms_why(GetLastError(), rel[0] ? rel : "the folder", 0, 0));
        free(pattern);
        while (h != INVALID_HANDLE_VALUE) {
            if (!r->failed) ms_rk_entry(r, dir, rel, &fd, &pending);
            if (r->failed || !FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
        }
        free(dir);
        free(rel);
        if (!pending.n || r->failed) break;
        pending.n--;
        dir = pending.d[pending.n].dir;
        rel = pending.d[pending.n].rel;
    }
    while (pending.n) { pending.n--; free(pending.d[pending.n].dir); free(pending.d[pending.n].rel); }
    free(pending.d);
}

static int ms_rk_rel_cmp(const void *a, const void *b)
{
    return _stricmp(((const ms_rk_file *)a)->new_rel, ((const ms_rk_file *)b)->new_rel);
}

/* Build the staged folder: directories, links (or copies), rewritten texts
 * and the new mod.json. */
static int ms_rk_stage(ms_rk *r, const wchar_t *src, const wchar_t *staging, int link, const char *modjson, size_t mlen)
{
    size_t i;
    wchar_t *mj;
    if (!ms_mkdirs(staging)) { ms_rk_fail(r, "cannot create a working folder: %s", ms_why(GetLastError(), NULL, 0, 0)); return 0; }
    for (i = 0; i < r->n && !r->failed; i++) {
        const ms_rk_file *f = &r->f[i];
        wchar_t *from = ms_wjoin_utf8(src, f->rel), *to = ms_wjoin_utf8(staging, f->new_rel);
        int ok;
        if (!from || !to) ok = 0;
        else if (f->dir) ok = ms_mkdirs(to);
        else if (f->text) ok = ms_mkdirs_parent(to) && ms_write_text(to, f->text, f->text_len);
        else if (link) ok = ms_mkdirs_parent(to) && (CreateHardLinkW(to, from, NULL) || sh_ms_copy_file(from, to));
        else ok = sh_ms_copy_file(from, to);
        if (!ok) ms_rk_fail(r, "cannot stage %s (%s); the folder is unchanged", f->rel, ms_why(GetLastError(), f->rel, 0, 0));
        free(from);
        free(to);
    }
    if (r->failed) return 0;
    mj = ms_wjoin(staging, L"mod.json");
    if (!mj || !ms_write_text(mj, modjson, mlen))
        ms_rk_fail(r, "cannot write the new mod.json (%s); the folder is unchanged", ms_why(GetLastError(), "mod.json", 0, 0));
    free(mj);
    return !r->failed;
}

/* Whether `name` is the salt of some folder of the store. */
static int ms_is_store_salt(const char *name)
{
    ms_salts h;
    int held;
    if (!name || !sh_salt_valid(name, strlen(name))) return 0;
    ms_salts_read(&h, NULL);
    held = ms_salt_held(&h, name);
    free(h.s);
    return held;
}

/* The bank stem prefix a folder name gives ("Blue Imp" -> "blue_imp"). */
static void ms_bank_prefix(const char *name, char *out, size_t cap)
{
    size_t i;
    for (i = 0; name && name[i] && i + 1 < cap; i++) {
        unsigned char c = (unsigned char)tolower((unsigned char)name[i]);
        out[i] = (char)(((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) ? c : '_');
    }
    out[i] = 0;
}

/* Moves a folder's content under its salt, in memory first, then staged beside it and swapped in under the same
 * name: files under assets\...\mods\<from>\, mods/<from>/ references (assets\ texts, mod.json), unprefixed
 * strings keys and a bank named for the folder take the salt; `from` is the folder's name or the salt a copy
 * carried. `keep` marks a salted folder (block and binaries stay; 0 when nothing moves); else a new salt is
 * drawn and a binary spelling the folder's name refuses it. `dest` (must not exist) takes the result instead of
 * `folder`. Returns 1 with the salt, -1 with the cause; the caller holds the store lock. */
static int ms_assign_to(const char *folder, const char *given, size_t given_len, const char *from, int from_name,
                        const char *keep, const char *dest, char salt_out[SH_SALT_LEN + 1], char **cause)
{
    ms_rk r;
    char salt[SH_SALT_LEN + 1];
    wchar_t *src = NULL, *staging = NULL, *old = NULL, *mj, *parent = NULL, *slash;
    char *author = NULL, *modjson = NULL, *keyed = NULL;
    sh_mb_strkey *skeys = NULL;
    size_t alen = 0, mlen = 0, i, drefs = 0, nskeys = 0, srefs = 0;
    const char *named_salt = NULL;
    int ok = -1;
    memset(&r, 0, sizeof r);

    if (salt_out) salt_out[0] = 0;
    src = sh_mb_wpath(folder);
    if (!src || !(slash = wcsrchr(src, L'\\')) || !(parent = _wcsdup(src))) { ms_cause(cause, "out of memory"); goto done; }
    parent[slash - src] = 0;
    if (keep) strcpy_s(salt, sizeof salt, keep);
    else if (!ms_new_salt(salt, from)) {
        ms_cause(cause, "Windows could not supply the random numbers that name a new mod; restart the game and press "
                 "Refresh");
        goto done;
    }
    if (from_name && from && _stricmp(from, salt) && ms_is_store_salt(from)) {
        named_salt = from;   /* the name is another mod's salt: it names that mod */
        from = NULL;
    } else if (from_name && from && !_stricmp(from, salt)) from = NULL;
    r.leaf = from;
    r.key = salt;
    r.keep = keep != NULL;
    /* A copy of a salted mod (`from` the salt it carried): its binaries keep naming that namespace and serving
     * maps it to the new salt (modserve.c ms_respelled); a new mod's binary naming its folder still refuses it. */
    r.spelled_ok = !from_name && from && sh_salt_valid(from, strlen(from));
    if (from_name && from) ms_bank_prefix(from, r.bank_from, sizeof r.bank_from);
    /* Read and rewrite everything in memory first. */
    if (given) {
        author = (char *)malloc(given_len + 1);
        if (author) { memcpy(author, given, given_len); author[given_len] = 0; alen = given_len; }
        else { ms_cause(cause, "out of memory"); goto done; }
    } else {
        mj = ms_wjoin(src, L"mod.json");
        author = ms_read_text(mj, (size_t)-1, &alen);
        free(mj);
    }
    if (!author) { ms_cause(cause, "mod.json could not be read (%s); the folder is unchanged", ms_why(GetLastError(), "mod.json", 0, 0)); goto done; }
    if (from) drefs = sh_mb_rekey_text(author, alen, from, salt, NULL, NULL);
    if (drefs == (size_t)-1) { ms_cause(cause, "out of memory"); goto done; }
    if (keep) {
        /* The builder block stays; the next build rewrites it. */
        if (drefs) {
            size_t c = sh_mb_rekey_text(author, alen, from, salt, &modjson, &mlen);
            if (c == (size_t)-1) { ms_cause(cause, "out of memory"); goto done; }
        } else if ((modjson = (char *)malloc(alen + 1)) != NULL) {
            memcpy(modjson, author, alen + 1);
            mlen = alen;
        }
        if (!modjson) { ms_cause(cause, "out of memory"); goto done; }
    } else {
        modjson = sh_mb_salt_modjson(author, alen, from, salt, &mlen);
        if (!modjson) { ms_cause(cause, "mod.json is not one JSON object { ... }; correct it and press Refresh"); goto done; }
    }
    /* Its strings keys stay as the author wrote them: the build and the serving index give them the salt
     * (modauthor.h), so nothing on disk changes for them. */
    r.skeys = skeys;
    r.nskeys = nskeys;
    r.refs = (unsigned)drefs;
    if (keep) {
        strcpy_s(r.previous.id, sizeof r.previous.id, salt);
        sh_mb_load_file_times(&r.previous, folder);
    }
    ms_rk_walk(&r, src);
    if (!r.failed && r.n > 1) {
        qsort(r.f, r.n, sizeof *r.f, ms_rk_rel_cmp);
        for (i = 1; i < r.n && !r.failed; i++)
            if (!_stricmp(r.f[i - 1].new_rel, r.f[i].new_rel) && !(r.f[i - 1].dir && r.f[i].dir))
                ms_rk_fail(&r, "%s and %s would end up at the same place in this mod; rename one of them and press "
                           "Refresh (the folder is unchanged)", r.f[i - 1].rel, r.f[i].rel);
    }
    if (!r.failed) ms_rk_rebank(&r, src, &modjson, &mlen);
    if (keep && !r.failed && !drefs && !nskeys && !r.moved && !r.rewritten && !r.banks) {
        ok = 0;   /* nothing of the author's waits under the folder's name */
        goto done;
    }
    if (!r.failed && !keep) {
        /* Files under another mod's mods/<x>/ (x neither `from` nor the new
         * salt) would be refused by the build: refuse before anything moves. */
        unsigned files = 0, foreign = 0;
        const char *first = NULL, *other = "";
        int other_n = 0;
        for (i = 0; i < r.n; i++) {
            const char *p, *e;
            if (r.f[i].dir) continue;
            files++;
            p = !_strnicmp(r.f[i].new_rel, "assets/", 7) ? strstr(r.f[i].new_rel, "/mods/") : NULL;
            e = p ? strchr(p + 6, '/') : NULL;
            if (!e || ((size_t)(e - (p + 6)) == SH_SALT_LEN && !_strnicmp(p + 6, salt, SH_SALT_LEN))) continue;
            if (!foreign++) {
                first = r.f[i].rel;
                other = p + 6;
                other_n = (int)(e - (p + 6));
            }
        }
        if (foreign && named_salt && (size_t)other_n == strlen(named_salt) && !_strnicmp(other, named_salt, other_n))
            ms_rk_fail(&r, "this folder's name is another mod's ID, so its files belong to that mod; "
                       "rename this folder and press Refresh");
        else if (foreign)
            ms_rk_fail(&r, "%u of this folder's %u file(s) are under mods/%.*s/ (the first: %s), which is not this folder's "
                       "name; move them under a mods folder named like this folder and press Refresh", foreign, files,
                       other_n, other, first);
    }
    if (r.failed) { ms_cause(cause, "%s", r.cause ? r.cause : "out of memory"); goto done; }
    if (dest) {
        /* Written to `dest`; the folder itself is not touched. */
        wchar_t *to = sh_mb_wpath(dest);
        if (!to || ms_exists(to)) {
            ms_cause(cause, to ? "the work folder %s already exists" : "out of memory", dest);
            free(to);
            goto done;
        }
        /* Copy (link=0) when writing to a new editable destination so edits never mutate shared cache blobs. */
        if (!ms_rk_stage(&r, src, to, 0, modjson, mlen)) {
            wchar_t *tp = _wcsdup(to), *ts = tp ? wcsrchr(tp, L'\\') : NULL;
            if (ts) { *ts = 0; ms_rmtree(to, tp); }
            free(tp);
            free(to);
            ms_cause(cause, "%s", r.cause ? r.cause : "out of memory");
            goto done;
        }
        free(to);
        if (salt_out) strcpy_s(salt_out, SH_SALT_LEN + 1, salt);
        ok = 1;
        goto done;
    }
    {
        size_t n = wcslen(src) + 32;
        staging = (wchar_t *)malloc(sizeof(wchar_t) * n);
        old = (wchar_t *)malloc(sizeof(wchar_t) * n);
        if (!staging || !old) { ms_cause(cause, "out of memory"); goto done; }
        _snwprintf_s(staging, n, _TRUNCATE, L"%s.staging-%lu", src, GetCurrentProcessId());
        _snwprintf_s(old, n, _TRUNCATE, L"%s.old-%lu", src, GetCurrentProcessId());
    }
    /* Assemble beside it (unchanged files hard-linked), then swap. */
    if (ms_exists(staging)) ms_rmtree(staging, parent);
    if (!ms_rk_stage(&r, src, staging, 1, modjson, mlen)) {
        ms_rmtree(staging, parent);
        ms_cause(cause, "%s", r.cause ? r.cause : "out of memory");
        goto done;
    }
    if (ms_exists(old)) ms_rmtree(old, parent);
    if (!ms_move_folder(src, old)) {
        DWORD err = GetLastError();
        ms_rmtree(staging, parent);
        ms_cause(cause, "Snapmap+ could not prepare this mod folder (%s); close any program using it and press "
                 "Refresh (the folder is unchanged)", ms_why(err, ms_rel(folder), 0, 0));
        goto done;
    }
    if (!ms_move_folder(staging, src)) {
        DWORD err = GetLastError();
        if (!ms_move_folder(old, src))
            ms_log("MODS: store: %s: the folder could not be put back from %ls (%s)", ms_rel(folder), old,
                   ms_why(GetLastError(), ms_rel(folder), 0, 0));
        ms_rmtree(staging, parent);
        ms_cause(cause, "Snapmap+ could not finish preparing this mod folder (%s); close any program using it and "
                 "press Refresh (the folder is unchanged)", ms_why(err, ms_rel(folder), 0, 0));
        goto done;
    }
    {
        /* The original folder goes to the Recycle Bin (its files are the new folder's too, hard-linked);
         * outright when the bin cannot take it. */
        char *why = NULL;
        if (!ms_recycle(old, &why) && !ms_rmtree(old, parent))
            ms_log("MODS: store: %s: the folder as it was before its salt, %ls, could not be removed completely; it is not "
                   "a mod (its name ends in .old-)", ms_rel(folder), old);
        free(why);
    }
    ms_log("MODS: store: mods\\%s %s: salt %s; %u reference(s) to mods/%s/ rewritten in %u file(s)%s, %u file(s) "
           "moved under mods/%s/ (%u sound bank(s) named or corrected); %zu strings key(s) named %s_<key>, %u #str_ "
           "reference(s) to them rewritten",
           ms_rel(folder), keep ? "moved its new content under its salt" : "is a new mod", salt, r.refs,
           from ? from : "<none>", r.rewritten + (drefs ? 1u : 0u), drefs ? " (mod.json among them)" : "", r.moved, salt,
           r.banks, nskeys, salt, r.srefs + (unsigned)srefs);
    if (salt_out) strcpy_s(salt_out, SH_SALT_LEN + 1, salt);
    ok = 1;
done:
    ms_rk_free(&r);
    sh_mb_strkeys_free(skeys, nskeys);
    free(keyed);
    free(author);
    free(modjson);
    free(src);
    free(parent);
    free(staging);
    free(old);
    return ok;
}

/* A new salt for `folder`: from its name (from_name 1) or from the salt a
 * copy carried. */
static int ms_assign(const char *folder, const char *from, int from_name, char salt_out[SH_SALT_LEN + 1], char **cause)
{
    return ms_assign_to(folder, NULL, 0, from, from_name, NULL, NULL, salt_out, cause);
}

/* A salted root folder's new content under its name moved under its salt: 1 moved, 0 nothing to move, -1 with
 * the cause. */
static int ms_rehome(const char *folder, const char *name, const char *salt, char **cause)
{
    char got[SH_SALT_LEN + 1];
    return ms_assign_to(folder, NULL, 0, name, 1, salt, NULL, got, cause);
}

/* Whether `folder` lies in mods\maps\ (SH_MS_RETIRED_PLACES), which is never read. */
static int ms_in_retired(const char *folder)
{
    wchar_t *root = ms_wroot(), *w = folder ? sh_mb_wpath(folder) : NULL;
    int in = root && w && ms_in_retired_area(w, root);
    free(root);
    free(w);
    return in;
}
#define MS_RETIRED_SENTENCE "This folder is in the \"" SH_MS_RETIRED_PLACES "\" folder of your mods, where earlier " \
    "versions kept the mods of downloaded maps; this version does not read it. Run the Snapmap+ installer or move it " \
    "to the top of your mods folder and press Refresh"

int sh_ms_assign_salt(const char *folder, const char *from, char salt_out[SH_SALT_LEN + 1], char **cause)
{
    char *why = NULL;
    int state, r;
    if (salt_out) salt_out[0] = 0;
    if (!folder || !folder[0] || !from || !from[0]) return ms_cause(cause, "no folder named") - 1;
    modlibrary_lock();
    state = sh_mb_descriptor_state_why(folder, &why);
    if (state == SH_MB_DESC_BUILT) {
        if (salt_out) {
            wchar_t *w = sh_mb_wpath(folder);
            if (w) ms_block_salt(w, salt_out);
            free(w);
        }
        r = 0;
    } else if (state != SH_MB_DESC_FRESH) {
        ms_cause(cause, "%s", why ? why : "");
        r = -1;
    } else if (ms_in_retired(folder)) {
        ms_cause(cause, MS_RETIRED_SENTENCE);
        r = -1;
    } else {
        r = ms_assign_to(folder, NULL, 0, from, 1, NULL, NULL, salt_out, cause);
    }
    if (r < 0) ms_note_cause(folder, cause && *cause ? *cause : "the folder could not be set up as a mod");
    else if (r > 0) ms_note_cause(folder, NULL);
    modlibrary_unlock();
    free(why);
    return r;
}

int sh_ms_resalt_folder(const char *folder, const char *old_salt, char salt_out[SH_SALT_LEN + 1], char **cause)
{
    wchar_t *src = NULL, *mj = NULL;
    char *raw = NULL, *plain = NULL;
    size_t rlen = 0, plen = 0;
    mpj *doc = NULL;
    int r = -1;
    if (salt_out) salt_out[0] = 0;
    if (!folder || !folder[0] || !old_salt || !sh_salt_valid(old_salt, strlen(old_salt)))
        return ms_cause(cause, "no folder or mod ID named") - 1;
    modlibrary_lock();
    if (ms_in_retired(folder)) {
        ms_cause(cause, MS_RETIRED_SENTENCE);
    } else if ((src = sh_mb_wpath(folder)) == NULL || (mj = ms_wjoin(src, L"mod.json")) == NULL) {
        ms_cause(cause, "out of memory");
    } else if ((raw = ms_read_text(mj, 1u << 22, &rlen)) == NULL) {
        ms_cause(cause, "mod.json could not be read (%s); the folder is unchanged",
                 ms_why(GetLastError(), "mod.json", 0, 0));
    } else if ((doc = mpj_parse(raw, rlen)) == NULL || doc->type != MPJ_OBJ) {
        ms_cause(cause, "mod.json is not one JSON object { ... }; correct it and press Refresh");
    } else {
        (void)mpj_drop(doc, SH_MB_BLOCK_KEY);
        plain = mpj_dump(doc, &plen);
        if (!plain) ms_cause(cause, "out of memory");
        else r = ms_assign_to(folder, plain, plen, old_salt, 0, NULL, NULL, salt_out, cause);
    }
    if (r < 0) ms_note_cause(folder, cause && *cause ? *cause : "the folder could not be given a new ID");
    else if (r > 0) ms_note_cause(folder, NULL);
    modlibrary_unlock();
    free(plain);
    mpj_free(doc);
    free(raw);
    free(mj);
    free(src);
    return r;
}


static char *ms_free_root_name(const wchar_t *root, const char *leaf);

int sh_ms_add_copy(const char *staged, const char *modjson, size_t modjson_len, const char *salt, const char *name,
                   char **name_out, char **cause)
{
    wchar_t *root;
    char *seg, *leaf = NULL, *dest = NULL, got[SH_SALT_LEN + 1];
    int r = -1;
    if (name_out) *name_out = NULL;
    if (!staged || !modjson || !salt || !sh_salt_valid(salt, strlen(salt)) || !name || !name[0])
        return ms_cause(cause, "nothing to copy");
    if (!(root = ms_wroot())) return ms_cause(cause, "the store folder cannot be resolved");
    seg = sh_ms_title_segment(name);
    if (!seg) seg = _strdup("mod");
    modlibrary_lock();
    if (seg && ms_mkdirs(root) && (leaf = ms_free_root_name(root, seg)) != NULL) {
        wchar_t *w = ms_wjoin_utf8(root, leaf);
        char *du = w ? sh_mb_utf8(w) : NULL;
        free(w);
        dest = du ? _strdup(ms_plain(du)) : NULL;
        free(du);
    }
    if (!dest) ms_cause(cause, "out of memory");
    else r = ms_assign_to(staged, modjson, modjson_len, salt, 0, NULL, dest, got, cause);
    modlibrary_unlock();
    if (r > 0) ms_log("MODS: store: mods\\%s is a copy of %s (salt %s), a new mod of salt %s", leaf, name, salt, got);
    if (r > 0 && name_out) { *name_out = leaf; leaf = NULL; }
    free(seg);
    free(leaf);
    free(dest);
    free(root);
    return r > 0;
}

/* ------------------------------------------------- the store's names ---- */

char *sh_ms_title_segment(const char *title)
{
    char *seg;
    size_t w = 0, i, n, stem, chars = 0;
    int space = 0, device = 0;
    if (!title || !(seg = (char *)malloc(strlen(title) + 2))) return NULL;
    /* Windows holds a folder name of at most 255 characters (UTF-16 units):
     * the title is kept whole up to SH_MS_SEGMENT_CHARS of them, which leaves
     * room for a " (n)" suffix. */
    for (i = 0; title[i]; i++) {
        unsigned char c = (unsigned char)title[i];
        size_t len = 1, units = 1;
        if (c < 0x20 || c == 0x7F || c == ' ' || strchr("<>:\"/\\|?*", c)) { space = w > 0; continue; }
        if (c >= 0x80) {
            /* One whole UTF-8 sequence, or nothing of it. */
            len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 0;
            if (!len) continue;
            for (n = 1; n < len; n++) if (((unsigned char)title[i + n] & 0xC0) != 0x80) break;
            if (n < len) continue;
            units = len == 4 ? 2 : 1;
        }
        if (chars + (space ? 1 : 0) + units > SH_MS_SEGMENT_CHARS) break;
        if (space) { seg[w++] = ' '; chars++; space = 0; }
        memcpy(seg + w, title + i, len);
        w += len;
        chars += units;
        i += len - 1;
    }
    seg[w] = 0;
    /* No leading dot (a dot folder is skipped), no trailing dot or space. */
    for (i = 0; seg[i] == '.' || seg[i] == ' '; i++) {}
    if (i) { memmove(seg, seg + i, w - i + 1); w -= i; }
    while (w && (seg[w - 1] == '.' || seg[w - 1] == ' ')) seg[--w] = 0;
    if (!w) { free(seg); return NULL; }
    {
        /* The listing skips work folders by these suffixes. */
        char *p;
        while ((p = strstr(seg, ".staging-")) != NULL || (p = strstr(seg, ".old-")) != NULL) *p = '_';
    }
    stem = strcspn(seg, ".");
    while (stem && seg[stem - 1] == ' ') stem--;
    if (stem == 3 && (!_strnicmp(seg, "con", 3) || !_strnicmp(seg, "prn", 3) || !_strnicmp(seg, "aux", 3) ||
                      !_strnicmp(seg, "nul", 3)))
        device = 1;
    if (stem == 4 && (!_strnicmp(seg, "com", 3) || !_strnicmp(seg, "lpt", 3)) && seg[3] >= '1' && seg[3] <= '9')
        device = 1;
    if (device) {
        /* seg holds strlen(title) + 2 bytes and the segment is shorter than the title */
        memmove(seg + stem + 1, seg + stem, w - stem + 1);
        seg[stem] = '_';
        w++;
    }
    return seg;
}

/* ------------------------------------------ which folder keeps a salt ---- */

/* `s` as an escaped JSON string body (no quotes), malloc'd. */
static char *ms_pl_escape(const char *s)
{
    size_t n = strlen(s), w = 0, i;
    char *o = (char *)malloc(n * 6 + 1);
    if (!o) return NULL;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { o[w++] = '\\'; o[w++] = (char)c; }
        else if (c < 0x20) w += (size_t)_snprintf_s(o + w, 7, _TRUNCATE, "\\u%04x", c);
        else o[w++] = (char)c;
    }
    o[w] = 0;
    return o;
}

/* An escaped string body decoded (malloc'd), or NULL. A decoded body is
 * never longer than its escaped form. */
static char *ms_pl_decode(const char *body)
{
    char *quoted, *out;
    size_t got = 0, n;
    if (!body) return NULL;
    n = strlen(body);
    quoted = sh_textf("\"%s\"", body);
    out = (char *)malloc(n + 1);
    if (!quoted || !out || !sh_json_decode_string(quoted, n + 2, out, n + 1, &got)) { free(quoted); free(out); return NULL; }
    free(quoted);
    return out;
}

/* The record's "salts" section names the folder (its name under mods\) that held each root salt at the last
 * scan. Of two folders with one salt the named one keeps it, else the one created first; the build time never
 * decides, since an Explorer copy carries the same mod.json. */
#define MS_SALTS_SECTION "salts"

static mpj *ms_salts_record(void)
{
    const char *rootu = sh_ms_root();
    char *text = NULL;
    mpj *doc = NULL;
    if (!rootu) return NULL;
    if (sh_mb_record_get(rootu, MS_SALTS_SECTION, &text) == 1 && text) doc = mpj_parse(text, strlen(text));
    free(text);
    if (doc && doc->type != MPJ_OBJ) { mpj_free(doc); doc = NULL; }
    return doc;
}

static int ms_salt_recorded_at(const mpj *rec, const char *salt, const char *name)
{
    const mpj *v = rec && salt && salt[0] ? mpj_get(rec, salt) : NULL;
    char *held = v && v->type == MPJ_STR && v->text ? ms_pl_decode(v->text) : NULL;
    int at = held && !_stricmp(held, name);
    free(held);
    return at;
}

static unsigned long long ms_created(const char *folder)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    wchar_t *w = folder ? sh_mb_wpath(folder) : NULL;
    unsigned long long t = ULLONG_MAX;
    if (w && GetFileAttributesExW(w, GetFileExInfoStandard, &d))
        t = ((unsigned long long)d.ftCreationTime.dwHighDateTime << 32) | d.ftCreationTime.dwLowDateTime;
    free(w);
    return t;
}

static int ms_keeps_salt(const mpj *rec, const char *salt, const char *a_name, const char *a_folder, const char *b_name,
                  const char *b_folder)
{
    int ra = ms_salt_recorded_at(rec, salt, a_name), rb = ms_salt_recorded_at(rec, salt, b_name);
    unsigned long long ca, cb;
    if (ra != rb) return ra;
    ca = ms_created(a_folder);
    cb = ms_created(b_folder);
    if (ca != cb) return ca < cb;
    return _stricmp(a_name, b_name) < 0;
}

/* Record the folder of each salt at the root after a scan: `salts[i]` held
 * by `names[i]`. Written only when it changed. */
static void ms_salts_note(const char *const *salts, const char *const *names, size_t n)
{
    const char *rootu = sh_ms_root();
    mpj *doc = mpj_new(MPJ_OBJ), *was;
    char *a = NULL, *b = NULL;
    size_t i, al = 0, bl = 0;
    if (!doc || !rootu) { mpj_free(doc); return; }
    for (i = 0; i < n; i++) {
        char *e = ms_pl_escape(names[i]);
        if (!e || !mpj_set(doc, salts[i], mpj_new_str(e))) { free(e); mpj_free(doc); return; }
        free(e);
    }
    sh_mb_record_lock(rootu);
    was = ms_salts_record();
    a = mpj_dump(doc, &al);
    b = was ? mpj_dump(was, &bl) : NULL;
    if (a && (!b || al != bl || memcmp(a, b, al)))
        if (!sh_mb_record_put(rootu, MS_SALTS_SECTION, doc->n ? a : NULL))
            ms_log("MODS: record: which folder holds each salt could not be noted");
    sh_mb_record_unlock();
    free(a);
    free(b);
    mpj_free(was);
    mpj_free(doc);
}

static void ms_salts_drop_folder(const char *rel)
{
    const char *rootu = sh_ms_root();
    mpj *was;
    char *out;
    size_t rlen;
    int i, changed = 0;
    if (!rootu || !rel || !rel[0]) return;
    rlen = strlen(rel);
    sh_mb_record_lock(rootu);
    was = ms_salts_record();
    for (i = was ? was->n - 1 : -1; i >= 0; i--) {
        const mpj *v = was->items[i];
        char *held = v && v->type == MPJ_STR && v->text ? ms_pl_decode(v->text) : NULL;
        int drop = held && (!_stricmp(held, rel) || (!_strnicmp(held, rel, rlen) && held[rlen] == '\\'));
        free(held);
        if (drop && mpj_drop(was, was->keys[i])) changed = 1;
    }
    if (changed && (out = mpj_dump(was, NULL)) != NULL) {
        (void)sh_mb_record_put(rootu, MS_SALTS_SECTION, was->n ? out : NULL);
        free(out);
    }
    mpj_free(was);
    sh_mb_record_unlock();
}

/* Pre-format-2 record sections left behind by older betas before overrides, snapshots, cache aliases and legacy
 * claims were retired. */
static const char *const MS_RETIRED_SECTIONS[] = {
    "aliases", "asked", "cache", "claims", "converted", "downloads", "editorOnly",
    "layout", "loose", "migration", "pending", "places", "removed", "renamed", "snapshots"
};

static void ms_record_prune_retired(void)
{
    const char *rootu = sh_ms_root();
    if (!rootu) return;
    (void)sh_mb_record_prune(rootu, MS_RETIRED_SECTIONS, sizeof MS_RETIRED_SECTIONS / sizeof MS_RETIRED_SECTIONS[0]);
}

/* ---------------------------------------------------------- new mod ---- */

/* A top-level folder of a mod (modauthor.h): its files' names are written lower case at install, as the build records them. */
static int ms_author_folder(const wchar_t *name)
{
    char *u = sh_mb_utf8(name);
    int r = u && sh_ma_folder(u, strlen(u));
    free(u);
    return r;
}
static int ms_example_file(const wchar_t *dir, const char *rel, const char *text)
{
    wchar_t *path = ms_wjoin_utf8(dir, rel);
    int ok = path && ms_mkdirs_parent(path) && ms_write_text(path, text, strlen(text));
    free(path);
    return ok;
}

/* The prop compiler supplies the entity, its Toybox tile and labels. */
static int ms_write_example(const wchar_t *dir, char **rel_out)
{
    static const char path[] = "entities/example_crate.decl";
    static const char prop[] =
        "{\r\n"
        "    type prop\r\n"
        "    name \"Example crate\"\r\n"
        "    description \"A solid crate you can place in your map.\"\r\n"
        "    category \"Examples\"\r\n"
        "    model native(\"models/snapmaps/props/new/crate01.lwo\")\r\n"
        "    icon native(\"textures/guis/snapmaps/entity_icons/prop/crate01\")\r\n"
        "    collision yes\r\n"
        "    edit {\r\n"
        "        dynamicObstacle = true;\r\n"
        "    }\r\n"
        "}\r\n";
    if (!ms_example_file(dir, path, prop)) return 0;
    if (rel_out) *rel_out = sh_text(path);
    return !rel_out || *rel_out != NULL;
}

/* `s` as a JSON string body (no quotes), malloc'd. */
static char *ms_json_body(const char *s)
{
    size_t n = strlen(s), w = 0, i;
    char *o = (char *)malloc(n * 6 + 1);
    if (!o) return NULL;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { o[w++] = '\\'; o[w++] = (char)c; }
        else if (c < 0x20) w += (size_t)_snprintf_s(o + w, 7, _TRUNCATE, "\\u%04x", c);
        else o[w++] = (char)c;
    }
    o[w] = 0;
    return o;
}

static int ms_new_mod(const char *name, int example, char salt_out[SH_MB_ID_MAX + 1], char **folder_out,
                      char **example_out, char **cause)
{
    char salt[SH_SALT_LEN + 1], *esc = NULL, *seg = NULL, *leaf = NULL, *u, *text = NULL;
    wchar_t *root = NULL, *dir = NULL, *assets = NULL, *desc = NULL;
    size_t n;
    int round, ok = 0;
    if (salt_out) salt_out[0] = 0;
    if (folder_out) *folder_out = NULL;
    if (example_out) *example_out = NULL;
    while (name && (*name == ' ' || *name == '\t')) name++;
    if (!name || !name[0]) return ms_cause(cause, "a new mod needs a name");
    /* The name as the author typed it, any length. */
    if (!(esc = ms_json_body(name))) return ms_cause(cause, "out of memory");
    n = strlen(esc);
    while (n && esc[n - 1] == ' ') esc[--n] = 0;
    root = ms_wroot();
    if (!root) { free(esc); return ms_cause(cause, "the store folder cannot be resolved"); }
    seg = sh_ms_title_segment(name);
    if (!seg) seg = _strdup("mod");
    /* "maps" at the top of mods\ is never read (SH_MS_RETIRED_PLACES), so never a mod's. */
    if (seg && !_stricmp(seg, SH_MS_RETIRED_PLACES)) { free(seg); seg = _strdup(SH_MS_RETIRED_PLACES " mod"); }
    if (!seg) { free(esc); free(root); return ms_cause(cause, "out of memory"); }
    modlibrary_lock();
    /* A free folder name: the mod's, else numbered, as many numbers as it takes. */
    for (round = 1; !dir; round++) {
        free(leaf);
        leaf = round == 1 ? _strdup(seg) : sh_textf("%s (%d)", seg, round);
        dir = leaf ? ms_wjoin_utf8(root, leaf) : NULL;
        if (!dir) break;
        if (ms_exists(dir)) { free(dir); dir = NULL; }
    }
    if (!dir) { ms_cause(cause, "out of memory"); goto done; }
    if (!ms_new_salt(salt, NULL)) { ms_cause(cause, "Windows could not supply the random numbers that name a new mod; restart the game and "
                                                     "try again"); goto done; }
    assets = _wcsdup(dir);
    desc = ms_wjoin(dir, L"mod.json");
    if (!assets || !desc || !ms_mkdirs(assets)) {
        ms_cause(cause, "cannot create the folder %s in your mods folder: %s", leaf, ms_why(GetLastError(), leaf, 1, 0));
        goto done;
    }
    text = sh_textf("{\r\n  \"name\": \"%s\",\r\n  \"description\": \"\",\r\n  \"author\": \"\",\r\n"
                    "\r\n  \"" SH_MB_BLOCK_KEY "\": {\r\n    \"format\": %d,\r\n    \"salt\": \"%s\"\r\n  }\r\n}\r\n",
                    esc, SH_MB_FORMAT, salt);
    if (!text) { ms_cause(cause, "out of memory"); goto done; }
    if (!ms_write_text(desc, text, strlen(text))) { ms_cause(cause, "cannot write the mod.json of %s", leaf); goto done; }
    if (example && !ms_write_example(dir, example_out)) {
        ms_cause(cause, "cannot write the example files of %s: %s", leaf, ms_why(GetLastError(), leaf, 1, 0));
        goto done;
    }
    u = sh_mb_utf8(dir);
    if (folder_out && u) *folder_out = _strdup(ms_plain(u));   /* without the long-path prefix */
    free(u);
    if (salt_out) strcpy_s(salt_out, SH_MB_ID_MAX + 1, salt);
    ms_log("MODS: store: new mod \"%s\" created as mods\\%s, salt %s", name, leaf, salt);
    ok = 1;
done:
    modlibrary_unlock();
    free(root);
    free(dir);
    free(assets);
    free(desc);
    free(esc);
    free(seg);
    free(leaf);
    free(text);
    return ok;
}

int sh_ms_new_mod(const char *name, char salt_out[SH_MB_ID_MAX + 1], char **folder_out, char **cause)
{
    return ms_new_mod(name, 0, salt_out, folder_out, NULL, cause);
}

int sh_ms_new_mod_example(const char *name, char salt_out[SH_MB_ID_MAX + 1], char **folder_out, char **example_out,
                          char **cause)
{
    return ms_new_mod(name, 1, salt_out, folder_out, example_out, cause);
}

/* ---------------------------------------------------------- resolve ---- */

static int ms_file_matches(const sh_mb_file *f, const char *type, const char *name, char *const cand[], int ncand)
{
    int i;
    if (f->ptype && f->pname && _stricmp(f->ptype, type) == 0 && _stricmp(f->pname, name) == 0) return 1;
    for (i = 0; i < ncand; i++) if (strcmp(f->request, cand[i]) == 0) return 1;
    return 0;
}

int sh_ms_resolve_need(const sh_ms_list *l, const char *type, const char *name, sh_ms_hit *hit)
{
    char *cand[SH_MB_NEED_REQUESTS] = { NULL, NULL };
    int ncand;
    size_t i, k;
    const sh_mb_file *first = NULL;
    int differ = 0, decl = 0;
    sh_ms_hit h;
    memset(&h, 0, sizeof h);
    h.status = SH_MS_MISS;
    if (!l || !type || !name) { if (hit) *hit = h; return SH_MS_MISS; }
    ncand = sh_mb_need_requests(type, name, cand, SH_MB_NEED_REQUESTS);
    if (ncand < 0) ncand = 0;
    for (i = 0; i < l->count; i++) {
        const sh_ms_entry *e = &l->items[i];
        if (!sh_ms_entry_usable(e)) continue;
        for (k = 0; k < e->bundle.file_count; k++) {
            const sh_mb_file *f = &e->bundle.files[k];
            if (!ms_file_matches(f, type, name, cand, ncand)) continue;
            if (!first) {
                first = f;
                h.entry = i;
                h.file = k;
                decl = f->is_decl;
            } else {
                if (h.providers == 1) h.other_entry = i;
                if (f->is_decl || strcmp(f->blob, first->blob) != 0) differ = 1;
                if (f->is_decl) decl = 1;
            }
            h.providers++;
            break;   /* one provider per bundle */
        }
    }
    sh_mb_requests_free(cand, ncand);
    if (!first) h.status = SH_MS_MISS;
    else if (h.providers == 1) h.status = SH_MS_HIT;
    else h.status = (decl || differ) ? SH_MS_CONFLICT : SH_MS_DEDUPE;
    if (hit) *hit = h;
    return h.status;
}

/* ----------------------------------------------------------- verify ---- */

/* Rehash every carried file of one folder; resolve every pointer. */
static int ms_verify_folder(const wchar_t *folder, const sh_mb_bundle *b, sh_ms_verify_stats *st,
                            char **cause)
{
    char *first = NULL;
    int ok = 1;
    unsigned long long bytes = 0;
    size_t i;
    for (i = 0; i < b->file_count && ok; i++) {
        const sh_mb_file *f = &b->files[i];
        wchar_t *p;
        char hex[SH_MB_HASH_HEX + 1];
        unsigned long long size = 0;
        if (f->stock) {
            /* A stock pointer resolves against this player's installed game:
             * a different revision lacks the entry or holds other bytes. */
            if (sh_mb_stock_verify(f->stock_source, f->blob, &size, f->path, &first) != SH_MB_STOCK_OK) ok = 0;
            else if (st) { st->files++; st->pointers++; }
            continue;
        }
        p = sh_mb_payload_wpath(folder, f->path);
        if (!p) { ok = 0; ms_cause(&first, "out of memory"); }
        else if (!ms_hash_wfile(p, &size, hex)) {
            ok = 0;
            ms_cause(&first, "%s is missing or unreadable", f->path);
        } else if (size != f->size || strcmp(hex, f->blob) != 0) {
            ok = 0;
            ms_cause(&first, "%s does not match its build (damaged or edited)", f->path);
        }
        if (ok) { bytes += f->size; if (st) st->files++; }
        free(p);
    }
    if (st) st->bytes_mb += (unsigned)(bytes >> 20);
    if (!ok) ms_cause(cause, "%s", first ? first : "out of memory");
    free(first);
    return ok;
}

int sh_ms_verify(const char *spec, sh_ms_verify_stats *st, char **cause)
{
    sh_ms_list l;
    size_t i, matched = 0;
    int ok = 1;
    char *first = NULL;
    if (st) memset(st, 0, sizeof *st);
    if (!spec || !spec[0]) return ms_cause(cause, "Name the mod: its folder name under mods, or its ID");
    modlibrary_lock();
    if (!sh_ms_enumerate(&l)) { modlibrary_unlock(); return ms_cause(cause, "the store cannot be listed"); }
    for (i = 0; i < l.count; i++) {
        sh_ms_entry *e = &l.items[i];
        wchar_t *folder;
        char *one = NULL, *why = NULL;
        int passed;
        if (!sh_ms_entry_matches(e, spec)) continue;
        matched++;
        if (st) st->entries++;
        if (!e->loaded) {
            if (ok) ms_cause(&first, "%s", e->cause);
            ok = 0;
            continue;
        }
        folder = sh_mb_wpath(e->folder);
        passed = folder && ms_verify_folder(folder, &e->bundle, st, &one);
        if (!folder) ms_cause(&one, "out of memory");
        if (!passed) {
            if (ok) ms_cause(&first, "%s", one ? one : "out of memory");
            ok = 0;
        }
        if (!sh_mb_set_state(e->folder, passed, passed ? "" : (one ? one : ""), &why))
            ms_log("MODS: verify %s: the result could not be recorded in the build manifest: %s", e->name, why ? why : "");
        free(folder);
        free(one);
        free(why);
    }
    sh_ms_list_free(&l);
    modlibrary_unlock();
    if (!matched) ok = ms_cause(cause, "no installed mod is named %s", spec);
    else if (!ok) ms_cause(cause, "%s", first ? first : "out of memory");
    free(first);
    return ok;
}

/* ---------------------------------------------------------- install ---- */

/* Build a root folder of the store in place and write its block. A new mod gets its salt first (`from`: the name
 * its own references use; NULL: its folder name). A failed build writes its cause into the block and the folder
 * serves nothing until fixed; a folder in mods\maps\ is never built here. */
static int ms_build_in_place(const char *folder, const char *from, const sh_mb_resolver *resolver, sh_mb_bundle *b,
                             char **cause)
{
    char *one = NULL, *why = NULL, salt[SH_SALT_LEN + 1];
    int state, ok = 0;
    memset(b, 0, sizeof *b);
    if (ms_in_retired(folder)) {
        ms_cause(&one, MS_RETIRED_SENTENCE);
        goto refused;
    }
    state = sh_mb_descriptor_state_why(folder, &why);
    if (state == SH_MB_DESC_FRESH) {
        if (ms_assign(folder, from && from[0] ? from : ms_leaf(folder), 1, salt, &one) < 0) {
            ms_note_cause(folder, one);
            goto refused;
        }
    } else if (state != SH_MB_DESC_BUILT) {
        ms_cause(&one, "%s", why ? why : "");
        ms_note_cause(folder, one);
        goto refused;
    } else {
        /* Files the author put under the folder's name move under the salt before every build. */
        wchar_t *w = sh_mb_wpath(folder);
        salt[0] = 0;
        if (w) ms_block_salt(w, salt);
        free(w);
        if (salt[0] && ms_rehome(folder, from && from[0] ? from : ms_leaf(folder), salt, &one) < 0) {
            ms_note_cause(folder, one);
            goto refused;
        }
    }
    (void)sh_mb_build(folder, NULL, resolver, b);
    if (b->errors) {
        /* The cause goes into the block: the Mods tab shows it, and the folder
         * serves nothing until it builds again. */
        if (sh_salt_valid(b->id, strlen(b->id)) && !sh_mb_write_failed(b, folder, &one))
            ms_log("MODS: store: %s: the failed build could not be recorded in the build manifest: %s", ms_rel(folder), one ? one : "");
        ms_note_cause(folder, sh_mb_first_cause(b));
        ms_cause(cause, "%s", sh_mb_first_cause(b));
        goto out;
    }
    if (!sh_mb_write(b, folder, &one)) {
        ms_note_cause(folder, one ? one : "the build could not be saved");
        ms_cause(cause, "%s", one ? one : "the build could not be saved");
        goto out;
    }
    sh_ms_note_build(folder, b);
    ok = 1;
    goto out;
refused:
    if (!one) ms_cause(&one, "out of memory");
    sh_mb_set_first_cause(b, one);
    ms_cause(cause, "%s", one);
out:
    free(one);
    free(why);
    return ok;
}

/* Copy every file and folder below `src` into `dst` (created), real copies, no link followed; everything below
 * assets\ is named in lower case, as the game names the builder records. 1 when all of it was copied. */
typedef struct ms_copy_dir { wchar_t *src, *dst; int lower; } ms_copy_dir;

static int ms_copy_tree(const wchar_t *src_top, const wchar_t *dst_top, char **cause)
{
    ms_copy_dir *pending = NULL, cur;
    size_t n = 0, cap = 0;
    int ok = 1, top = 1;
    cur.src = _wcsdup(src_top);
    cur.dst = _wcsdup(dst_top);
    cur.lower = 0;
    if (!cur.src || !cur.dst) { free(cur.src); free(cur.dst); return ms_cause(cause, "out of memory"); }
    /* As deep as the folder goes: the folders still to copy wait on the heap. */
    for (;;) {
        WIN32_FIND_DATAW fd;
        wchar_t *pattern;
        HANDLE h = INVALID_HANDLE_VALUE;
        if (!ms_mkdirs(cur.dst)) ok = ms_cause(cause, "cannot create a folder in the store: %s", ms_why(GetLastError(), NULL, 0, 0));
        else {
            pattern = ms_wjoin(cur.src, L"*");
            h = pattern ? FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0) : INVALID_HANDLE_VALUE;
            free(pattern);
            if (h == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_NOT_FOUND) ok = ms_cause(cause, "cannot list the folder");
        }
        while (ok && h != INVALID_HANDLE_VALUE) {
            if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..") && !(top && !_wcsicmp(fd.cFileName, L".build"))) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    ok = ms_cause(cause, "a symbolic link or junction is not allowed in a mod folder");
                } else {
                    int sub = cur.lower || (top && (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && ms_author_folder(fd.cFileName));
                    wchar_t *name = _wcsdup(fd.cFileName), *from, *to;
                    size_t k;
                    for (k = 0; sub && name && name[k]; k++)
                        if (name[k] >= L'A' && name[k] <= L'Z') name[k] = (wchar_t)(name[k] - L'A' + L'a');
                    from = ms_wjoin(cur.src, fd.cFileName);
                    to = name ? ms_wjoin(cur.dst, name) : NULL;
                    free(name);
                    if (!from || !to) ok = ms_cause(cause, "out of memory");
                    else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                        if (n == cap) {
                            size_t grow = cap ? cap * 2 : 16;
                            ms_copy_dir *g = (ms_copy_dir *)realloc(pending, grow * sizeof *g);
                            if (g) { pending = g; cap = grow; }
                        }
                        if (n == cap) ok = ms_cause(cause, "out of memory");
                        else {
                            pending[n].src = from;
                            pending[n].dst = to;
                            pending[n].lower = sub;
                            n++;
                            from = to = NULL;
                        }
                    } else if (!sh_ms_copy_file(from, to)) {
                        char *u = sh_mb_utf8(fd.cFileName);
                        ok = ms_cause(cause, "cannot copy %s into the store: %s", u ? u : "a file", ms_why(GetLastError(), u ? u : "", 0, 0));
                        free(u);
                    }
                    free(from);
                    free(to);
                }
            }
            if (!ok || !FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
        }
        free(cur.src);
        free(cur.dst);
        top = 0;
        if (!ok || !n) break;
        cur = pending[--n];
    }
    while (n) { n--; free(pending[n].src); free(pending[n].dst); }
    free(pending);
    return ok;
}

/* A free folder name at the root for `leaf`: the leaf, else "<leaf> (2)" ...,
 * as many numbers as it takes (malloc'd), or NULL when memory runs out. */
static char *ms_free_root_name(const wchar_t *root, const char *leaf)
{
    int round;
    for (round = 1;; round++) {
        wchar_t *p;
        char *out = round == 1 ? _strdup(leaf) : sh_textf("%s (%d)", leaf, round);
        if (!out) return NULL;
        if (!_stricmp(out, SH_MS_RETIRED_PLACES)) { free(out); continue; }
        p = ms_wjoin_utf8(root, out);
        if (!p) { free(out); return NULL; }
        if (!ms_exists(p)) { free(p); return out; }
        free(p);
        free(out);
    }
}

/* The work folders of an install into `final`: staging and the replaced copy. */
static int ms_work_names(const wchar_t *final, wchar_t **staging, wchar_t **old)
{
    size_t n = wcslen(final) + 48;
    *staging = (wchar_t *)malloc(sizeof(wchar_t) * n);
    *old = (wchar_t *)malloc(sizeof(wchar_t) * n);
    if (!*staging || !*old) { free(*staging); free(*old); *staging = *old = NULL; return 0; }
    _snwprintf_s(*staging, n, _TRUNCATE, L"%s.staging-%lu", final, GetCurrentProcessId());
    _snwprintf_s(*old, n, _TRUNCATE, L"%s.old-%lu", final, GetCurrentProcessId());
    return 1;
}

/* Swap a staged folder in as `final`, the folder there (if any) moved aside and removed after. 1 on success;
 * on failure the staging is removed and the folder there put back. */
static int ms_swap_in(const wchar_t *staging, const wchar_t *final, const wchar_t *old, const wchar_t *root, const char *name,
                      int *replaced, char **cause)
{
    *replaced = 0;
    if (ms_exists(final)) {
        if (ms_exists(old)) ms_rmtree(old, root);
        if (!ms_move_folder(final, old)) {
            DWORD err = GetLastError();
            ms_rmtree(staging, root);
            return ms_cause(cause, "cannot replace your folder %s: %s", name, ms_why(err, name, 1, 0));
        }
        *replaced = 1;
    }
    if (!ms_move_folder(staging, final)) {
        DWORD err = GetLastError();
        if (*replaced) ms_move_folder(old, final);
        ms_rmtree(staging, root);
        return ms_cause(cause, "cannot put %s in your mods folder: %s", name, ms_why(err, name, 1, 0));
    }
    if (*replaced) {
        char *why = NULL;
        if (ms_retire(old, root, &why) == 0)
            ms_log("MODS: store: the replaced copy of mods\\%s could not be removed completely; it is not a mod (its name "
                   "ends in .old-)", name);
        free(why);
    }
    return 1;
}

/* `to_root`: sh_ms_install_to_root. The source is a built folder from outside the store (a received build); it
 * keeps its salt at the root, and a root folder of that salt is the install only when it holds this very
 * build. */
static int ms_install_locked(const char *folder, int to_root, const char *as,
                             const sh_mb_resolver *resolver, char **name_out,
                             sh_ms_install_stats *st, sh_mb_bundle *bundle_out, char **cause)
{
    sh_mb_bundle b;
    sh_ms_list list;
    wchar_t *root = NULL, *src = NULL, *final = NULL, *staging = NULL, *old = NULL;
    const char *rootu;
    char *name = NULL, *one = NULL, *why = NULL, *leaf = NULL;
    char *author = NULL;
    size_t i, author_len = 0;
    int ok = 0, state, copy_of_root = 0, foreign_ws = 0, replaced = 0;

    memset(st, 0, sizeof *st);
    memset(&b, 0, sizeof b);
    memset(&list, 0, sizeof list);
    if (name_out) *name_out = NULL;
    if (bundle_out) memset(bundle_out, 0, sizeof *bundle_out);
    root = ms_wroot();
    src = folder ? sh_mb_wpath(folder) : NULL;
    if (!root || !src || !(rootu = sh_ms_root())) {
        ms_cause(cause, root ? "no mod folder given" : "the store folder cannot be resolved");
        goto done;
    }
    if (_wcsicmp(src, root) == 0) { ms_cause(cause, "that folder is the store itself, not a mod"); goto done; }
    if (!ms_mkdirs(root)) { ms_cause(cause, "cannot create the store folder: %s", ms_why(GetLastError(), NULL, 0, 0)); goto done; }

    if (ms_in_retired_area(src, root)) { ms_cause(cause, MS_RETIRED_SENTENCE); goto done; }
    if (to_root && ms_inside(src, root)) {
        ms_cause(cause, "%s is already one of your mods", ms_rel(folder));
        goto done;
    }
    if (!to_root && ms_store_mod_folder(src, root)) {
        /* A folder of the store, at any depth: built in place. */
        st->in_place = 1;
        if (!ms_build_in_place(folder, NULL, resolver, &b, cause)) goto done;
        for (i = 0; i < b.file_count; i++)
            if (b.files[i].stock) { st->stock_files++; st->stock_bytes += b.files[i].size; }
        if (!(name = _strdup(ms_rel(folder)))) { ms_cause(cause, "out of memory"); goto done; }
        ok = 1;
        goto done;
    }
    if (!to_root && ms_inside(src, root)) {
        ms_cause(cause, ms_has_descriptor(src) ? "that folder is inside a mod of the store, not a mod itself"
                                                    : "that folder of the store has no mod.json");
        goto done;
    }
    {
        const wchar_t *s = wcsrchr(src, L'\\');
        /* the folder's own name, or the name the caller gives (a Workshop release folder is named by its unit) */
        leaf = as && as[0] ? sh_ms_title_segment(as) : sh_mb_utf8(s ? s + 1 : src);
        if (!leaf) { ms_cause(cause, "out of memory"); goto done; }
    }
    state = sh_mb_descriptor_state_why(folder, &why);
    if (to_root && state != SH_MB_DESC_BUILT) {
        ms_cause(cause, "%s", state == SH_MB_DESC_FRESH ? "it was never built" : why ? why : "");
        goto done;
    }
    if (state == SH_MB_DESC_FRESH) {
        /* A new mod from elsewhere: copied in whole under its own name, salted
         * with its references rewritten (the source is only read), built; a
         * refused build leaves nothing installed. */
        char *fu;
        name = ms_free_root_name(root, leaf);
        if (!name) { ms_cause(cause, "out of memory"); goto done; }
        final = ms_wjoin_utf8(root, name);
        if (!final || !ms_work_names(final, &staging, &old)) { ms_cause(cause, "out of memory"); goto done; }
        if (ms_exists(staging)) ms_rmtree(staging, root);
        if (!ms_copy_tree(src, staging, cause)) { ms_rmtree(staging, root); goto done; }
        if (!ms_swap_in(staging, final, old, root, name, &replaced, cause)) goto done;
        st->replaced = replaced;
        fu = sh_mb_utf8(final);
        if (!fu || !ms_build_in_place(ms_plain(fu), leaf, resolver, &b, cause)) {
            ms_rmtree(final, root);
            if (fu) ms_note_cause(ms_plain(fu), NULL);
            free(fu);
            goto done;
        }
        free(fu);
        for (i = 0; i < b.file_count; i++) {
            if (b.files[i].stock) { st->stock_files++; st->stock_bytes += b.files[i].size; }
            else st->copied++;
        }
        ok = 1;
        goto done;
    }
    if (state != SH_MB_DESC_BUILT) { ms_cause(cause, "%s", why ? why : ""); goto done; }

    /* A built mod from elsewhere: built in memory, the source is not written. */
    if (!sh_ms_enumerate(&list)) memset(&list, 0, sizeof list);
    if (!sh_mb_build(folder, NULL, resolver, &b)) { ms_cause(cause, "%s", sh_mb_first_cause(&b)); goto done; }
    {
        const sh_ms_entry *here = sh_ms_find_salt(&list, b.id, NULL);
        if (!to_root) {
            mpj *subs = ms_subscriptions_record();
            wchar_t *ws_root = ms_ws_root_w(root);
            foreign_ws = ms_salt_foreign_workshop(subs, ws_root, b.id);
            free(ws_root);
            mpj_free(subs);
        }
        if (to_root && here && !(here->loaded && !_stricmp(here->bundle.hash, b.hash) && sh_ms_entry_usable(here))) {
            /* One build per salt at the root: the player's own folder of this mod stays theirs. */
            ms_cause(cause, "your mods already hold %s, in your folder %s", b.name && b.name[0] ? b.name : "this mod",
                     here->name);
            goto done;
        } else if (!foreign_ws && here && here->loaded && !_stricmp(here->bundle.hash, b.hash) && sh_ms_entry_usable(here)) {
            name = _strdup(here->name);
            st->present = 1;
            ms_log("MODS: store: %s (salt %s, build %.16s) is already installed as mods\\%s; nothing was copied",
                   b.name ? b.name : b.id, b.id, b.hash, here->name);
        } else {
            name = ms_free_root_name(root, leaf);
        }
        if (!name) { ms_cause(cause, "out of memory"); goto done; }
        /* The arriving folder of a salt the root or a foreign Workshop subscription holds becomes a new mod. */
        if (!st->present && (foreign_ws || (here && _stricmp(here->name, name)))) copy_of_root = 1;
    }
    if (st->present) {
        for (i = 0; i < b.file_count; i++)
            if (b.files[i].stock) { st->stock_files++; st->stock_bytes += b.files[i].size; }
        ok = 1;
        goto done;
    }
    /* Every file the folder holds is installed, the game's own files included (the builder decides what is a
     * borrow); only a pointer the folder does not carry (the closure's) has nothing to copy. */
    for (i = 0; i < b.file_count; i++) {
        if (!b.files[i].stock) continue;
        st->stock_files++;
        st->stock_bytes += b.files[i].size;
    }
    final = ms_wjoin_utf8(root, name);
    if (!final || !ms_work_names(final, &staging, &old)) { ms_cause(cause, "out of memory"); goto done; }
    if (ms_exists(staging)) ms_rmtree(staging, root);
    if (!ms_mkdirs(staging)) { ms_cause(cause, "cannot create the folder %s in your mods folder: %s", name, ms_why(GetLastError(), name, 1, 0)); goto done; }
    /* These author files become descriptor rows, so b.files has no entry for them. */
    static const wchar_t *const catalogs[] = { L"editor", L"player", L"gameplay", L"strings", NULL };
    for (int j = 0; catalogs[j]; ++j) {
        wchar_t *from = ms_wjoin(src, catalogs[j]), *dest = ms_wjoin(staging, catalogs[j]);
        int copied = from && dest && (!ms_exists(from) || ms_copy_tree(from, dest, cause));
        free(from); free(dest);
        if (!copied) { ms_rmtree(staging, root); goto done; }
    }
    for (i = 0; i < b.file_count; i++) {
        wchar_t *from, *to;
        int copied;
        if (b.files[i].stock && b.files[i].absent) continue;
        from = sh_mb_payload_wpath(src, b.files[i].path);
        /* A line a speech decl spoke (kept beside the source's build) goes in as the file it is: the decl is no
         * file of the build, so the installed mod holds the recorded line and speaks nothing. */
        if (from && wcsstr(from, L"\\.build\\speech\\")) to = ms_wjoin_utf8(staging, b.files[i].path);
        else to = from && !wcsncmp(from, src, wcslen(src)) ? ms_wjoin(staging, from + wcslen(src) + 1) : NULL;
        copied = from && to && sh_ms_copy_file(from, to);
        /* A compiled module declaration also has a source. Keep it for the
         * next Refresh and for reconstruction of the author card. */
        if (copied && b.files[i].is_module && wcsstr(from,L"\\.build\\")) {
            wchar_t *input=ms_wjoin_utf8(src,b.files[i].path);
            wchar_t *output=ms_wjoin_utf8(staging,b.files[i].path);
            copied=input&&output&&sh_ms_copy_file(input,output);
            free(input);free(output);
        }
        if (copied && b.files[i].is_module && !_strnicmp(b.files[i].path, "map-modules/", 12)) {
            size_t n = strlen(b.files[i].path);
            if (n > 5 && !_stricmp(b.files[i].path + n - 5, ".decl")) {
                char *recipe = sh_textf("%.*s.source.json", (int)(n - 5), b.files[i].path);
                wchar_t *input = recipe ? ms_wjoin_utf8(src, recipe) : NULL;
                wchar_t *output = recipe ? ms_wjoin_utf8(staging, recipe) : NULL;
                copied = input && output && (!ms_exists(input) || sh_ms_copy_file(input, output));
                free(recipe);
                free(input);
                free(output);
            }
        }
        free(from);
        free(to);
        if (!copied) {
            DWORD err = GetLastError();
            ms_rmtree(staging, root);
            ms_cause(cause, "cannot copy %s into the store: %s", b.files[i].path, ms_why(err, name, 1, b.files[i].size));
            goto done;
        }
        st->copied++;
    }
    {
        wchar_t *mj = ms_wjoin(src, L"mod.json");
        author = ms_read_text(mj, (size_t)-1, &author_len);
        free(mj);
    }
    {
        wchar_t *mj = ms_wjoin(staging, L"mod.json");
        char *stage = sh_mb_utf8(staging);
        int wrote = mj && author && ms_write_text(mj, author, author_len) && stage && sh_mb_write(&b, ms_plain(stage), cause);
        free(stage);
        free(mj);
        if (!wrote) {
            ms_rmtree(staging, root);
            if (!cause || !*cause) ms_cause(cause, "cannot save the mod %s", name);
            goto done;
        }
    }
    /* The copy is what serves: hash it (the source may have changed since the build). */
    if (!ms_verify_folder(staging, &b, NULL, &one)) {
        ms_rmtree(staging, root);
        ms_cause(cause, "the copy did not verify: %s; install it again", one ? one : "out of memory");
        goto done;
    }
    if (!ms_swap_in(staging, final, old, root, name, &replaced, cause)) goto done;
    st->replaced = replaced;
    if (replaced) ms_log("MODS: store: replaced mods\\%s with %s (salt %s, build %.16s)", name, b.name ? b.name : b.id, b.id, b.hash);
    {
        char *fu = sh_mb_utf8(final);
        if (fu) ms_note_cause(ms_plain(fu), NULL);
        if (fu && copy_of_root) {
            /* A second folder of a root salt: it becomes a new mod. */
            char salt[SH_SALT_LEN + 1], was[SH_SALT_LEN + 1];
            const sh_ms_entry *here = sh_ms_find_salt(&list, b.id, NULL);
            strcpy_s(was, sizeof was, b.id);
            if (ms_assign(ms_plain(fu), was, 0, salt, cause) < 0) {
                ms_rmtree(final, root);
                free(fu);
                goto done;
            }
            if (foreign_ws)
                ms_log("MODS: store: mods\\%s carried Workshop mod %s's ID; it is a new mod of salt %s now", name, was, salt);
            else
                ms_log("MODS: store: mods\\%s is a copy of mods\\%s; it is a new mod now", name, here ? here->name : "?");
            st->resalted = 1;
            sh_mb_free(&b);
            if (!ms_build_in_place(ms_plain(fu), NULL, resolver, &b, cause)) {
                ms_rmtree(final, root);
                free(fu);
                goto done;
            }
        }
        free(fu);
    }
    ok = 1;
done:
    if (ok && name_out) { *name_out = name; name = NULL; }
    if (bundle_out) { *bundle_out = b; memset(&b, 0, sizeof b); }
    sh_mb_free(&b);
    sh_ms_list_free(&list);
    free(author);
    free(name); free(one); free(why); free(leaf);
    free(root); free(src); free(final); free(staging); free(old);
    return ok;
}

int sh_ms_install_from_folder(const char *folder, const sh_mb_resolver *resolver, char **name_out,
                              sh_ms_install_stats *stats, sh_mb_bundle *bundle_out, char **cause)
{
    sh_ms_install_stats local;
    int ok;
    modlibrary_lock();
    __try {
        ok = ms_install_locked(folder, 0, NULL, resolver, name_out, stats ? stats : &local, bundle_out, cause);
    } __finally {
        modlibrary_unlock();
    }
    return ok;
}

int sh_ms_install_to_root(const char *folder, const sh_mb_resolver *resolver, char **name_out,
                          sh_ms_install_stats *stats, sh_mb_bundle *bundle_out, char **cause)
{
    sh_ms_install_stats local;
    int ok;
    modlibrary_lock();
    __try {
        ok = ms_install_locked(folder, 1, NULL, resolver, name_out, stats ? stats : &local, bundle_out, cause);
    } __finally {
        modlibrary_unlock();
    }
    return ok;
}

int sh_ms_install_to_root_as(const char *folder, const char *title, const sh_mb_resolver *resolver, char **name_out,
                             sh_ms_install_stats *stats, sh_mb_bundle *bundle_out, char **cause)
{
    sh_ms_install_stats local;
    int ok;
    modlibrary_lock();
    __try {
        ok = ms_install_locked(folder, 1, title, resolver, name_out, stats ? stats : &local, bundle_out, cause);
    } __finally {
        modlibrary_unlock();
    }
    return ok;
}

/* ------------------------------------------------------------- sync ---- */

#ifdef SH_MODLIBRARY_TESTING
void (*sh_ms_test_between_folders)(unsigned built);
#endif

/* One root folder as the scan sees it. */
typedef struct ms_sf {
    char *folder;               /* absolute UTF-8, plain */
    char *name;
    char salt[SH_SALT_LEN + 1];
    int  state;
    long long built;            /* the block's "built", 0 when none */
    int  current;               /* built, under these rules, from this very tree */
} ms_sf;

static int ms_programs_current(const sh_mb_bundle *bundle)
{
    if (bundle->units_of_count || !bundle->stock_count || !sh_mb_stock_available()) return 1;
    for (size_t i = 0; i < bundle->file_count; ++i) {
        const sh_mb_file *file = &bundle->files[i];
        if (!file->stock || !file->stock_source) continue;
        const char *name = sh_renderprog_name(file->stock_source);
        if (!name || _strnicmp(name, SH_MB_PRODUCT_ROOT "/", sizeof SH_MB_PRODUCT_ROOT)) continue;
        int r = sh_mb_stock_verify(file->stock_source, file->blob, NULL, file->request, NULL);
        if (r == SH_MB_STOCK_MISMATCH || r == SH_MB_STOCK_ABSENT) return 0;
    }
    return 1;
}

/* Boot skips disabled files. An explicit Refresh can repair a disabled
 * mod's stale or missing build without admitting it to the serving index. */
typedef enum ms_sync_mode { MS_REFRESH, MS_BOOT, MS_BOOT_YIELD } ms_sync_mode;

/* An SDK update can change a program even when the author's tree is identical. */
static size_t ms_sync_scan(const wchar_t *root, ms_sf **out, ms_sync_mode mode)
{
    ms_found_list found;
    ms_sf *v;
    size_t i, n = 0;
    *out = NULL;
    ms_find_store(&found, root);
    v = found.count ? (ms_sf *)calloc(found.count, sizeof *v) : NULL;
    for (i = 0; v && i < found.count; i++) {
        ms_sf *f = &v[n];
        char *rel = sh_mb_utf8(found.items[i].rel), *u = sh_mb_utf8(found.items[i].folder);
        sh_mb_bundle b;
        if (!rel || !u) { free(rel); free(u); continue; }
        f->folder = _strdup(ms_plain(u));
        f->name = rel;
        free(u);
        if (!f->folder) { free(f->name); f->name = NULL; continue; }
        f->state = sh_mb_descriptor_state(f->folder);
        if (f->state == SH_MB_DESC_BUILT) {
            char tree[SH_MB_HASH_HEX + 1];
            /* Retain the identity for duplicate-folder resolution without opening
             * its build, walking its content or rebuilding a disabled mod. */
            if (mode != MS_REFRESH && sh_ms_disabled(NULL)) {
                ms_block_salt(found.items[i].folder, f->salt);
                if (*f->salt && sh_ms_disabled(f->salt)) {
                    f->current = 1;
                    n++;
                    continue;
                }
            }
            int loaded = sh_mb_load_folder(f->folder, &b);
            if (sh_salt_valid(b.id, strlen(b.id))) strcpy_s(f->salt, sizeof f->salt, b.id);
            f->built = b.built;
            f->current = loaded && b.rules == SH_MB_RULES && b.tree[0] && sh_mb_tree_hash(f->folder, tree) &&
                         !strcmp(tree, b.tree) && ms_programs_current(&b);
            sh_mb_free(&b);
        }
        n++;
    }
    ms_found_free(&found);
    *out = v;
    return n;
}

static void ms_sf_free(ms_sf *v, size_t n)
{
    size_t i;
    for (i = 0; v && i < n; i++) { free(v[i].folder); free(v[i].name); }
    free(v);
}

/* The folder of v[i]'s salt that keeps it (ms_keeps_salt), or (size_t)-1 when v[i] is that one. */
static size_t ms_sf_keeper(const mpj *rec, const ms_sf *v, size_t n, size_t i)
{
    size_t k, keep = (size_t)-1;
    if (!v[i].salt[0]) return keep;
    for (k = 0; k < n; k++) {
        if (k == i || !v[k].salt[0] || _stricmp(v[k].salt, v[i].salt) ||
            !ms_keeps_salt(rec, v[i].salt, v[k].name, v[k].folder, v[i].name, v[i].folder))
            continue;
        if (keep == (size_t)-1 || ms_keeps_salt(rec, v[i].salt, v[k].name, v[k].folder, v[keep].name, v[keep].folder))
            keep = k;
    }
    return keep;
}

/* A waiting map lends its rows to the boot worker. The worker alone builds
 * folders, and swaps the next one it needs to the front of the remaining
 * scan. Keep unfinished folders out of an intermediate serving index. */
static sh_mb_resolver g_boot_resolver;
static sh_ms_boot_finish_fn g_boot_finish;
static volatile LONG g_boot_released;
static SRWLOCK g_boot_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_boot_settled = CONDITION_VARIABLE_INIT;
static int g_boot_installing, g_boot_scanning;
typedef struct ms_waiter {
    const sh_modmanifest_list *rows;
    struct ms_waiter *next;
} ms_waiter;
static ms_waiter *g_waiters;
static ms_sf *g_queue;
static size_t g_queue_len, g_next, g_published = SIZE_MAX;

int sh_ms_boot_pending_folder(const char *folder)
{
    int pending = 0;
    AcquireSRWLockShared(&g_boot_lock);
    for (size_t i = g_next; i < g_queue_len; ++i)
        if (!g_queue[i].current && !_stricmp(g_queue[i].folder, ms_plain(folder))) { pending = 1; break; }
    ReleaseSRWLockShared(&g_boot_lock);
    return pending;
}

/* Under g_boot_lock. Empty rows (the editor palette) have no prerequisite.
 * Unreadable or older carriers wait for the complete scan. */
static size_t ms_required(const sh_modmanifest_list *rows, size_t from)
{
    for (size_t i = from; i < g_queue_len; ++i) {
        const ms_sf *f = &g_queue[i];
        if (f->current || f->state != SH_MB_DESC_BUILT) continue;
        for (size_t j = 0; j < rows->count; ++j)
            if (!_stricmp(f->salt, rows->rows[j].salt)) return i;
    }
    return g_queue_len;
}

static void ms_boot_next(ms_sf *v, size_t i, size_t n)
{
    AcquireSRWLockExclusive(&g_boot_lock);
    g_queue = v;
    g_queue_len = n;
    g_next = i;
    int publish = 0;
    for (ms_waiter *w = g_waiters; w; w = w->next) {
        if (!w->rows) continue;
        size_t needed = ms_required(w->rows, i);
        if (needed != n) {
            ms_sf swap = v[i];
            v[i] = v[needed];
            v[needed] = swap;
            publish = 0;
            break;
        }
        if (g_published == SIZE_MAX || ms_required(w->rows, g_published) != n) publish = 1;
    }
    ReleaseSRWLockExclusive(&g_boot_lock);
    if (!publish || !g_boot_finish) return;
    int admitted;
    modlibrary_unlock();
    __try { admitted = g_boot_finish(1); }
    __finally { modlibrary_lock(); }
    if (admitted < 0) return; /* the final publication retries */
    AcquireSRWLockExclusive(&g_boot_lock);
    g_published = i; /* first unpublished folder */
    WakeAllConditionVariable(&g_boot_settled);
    ReleaseSRWLockExclusive(&g_boot_lock);
}

/* The scan. With `yield` (the boot build) the store is handed to any thread
 * waiting for it between two folders, so the build never holds up a store
 * operation for longer than one folder's build. */
static void ms_sync_locked(const wchar_t *root, const sh_mb_resolver *resolver, sh_ms_sync_stats *st, ms_sync_mode mode, int *pending)
{
    ms_sf *v = NULL;
    size_t n, i;
    int yield = mode == MS_BOOT_YIELD;
    n = ms_sync_scan(root, &v, mode);
    st->folders = (unsigned)n;
    /* 1. A new mod gets its salt; its folder keeps its name. */
    for (i = 0; i < n; i++) {
        char salt[SH_SALT_LEN + 1], *cause = NULL;
        if (v[i].state != SH_MB_DESC_FRESH) continue;
        if (ms_assign(v[i].folder, ms_leaf(v[i].folder), 1, salt, &cause) < 0) {
            st->failed++;
            ms_note_cause(v[i].folder, cause ? cause : "out of memory");
            ms_log("MODS: store: %s refused: %s", v[i].name, cause ? cause : "out of memory");
            free(cause);
            continue;
        }
        ms_note_cause(v[i].folder, NULL);
        st->salted++;
        v[i].state = SH_MB_DESC_BUILT;
        strcpy_s(v[i].salt, sizeof v[i].salt, salt);
        v[i].built = 0;
        v[i].current = 0;
    }
    /* 2. Duplicate local folders receive their own salt. Subscriptions never displace an existing folder. */
    {
        size_t *keep = n ? (size_t *)malloc(n * sizeof *keep) : NULL;
        mpj *rec = ms_salts_record();
        for (i = 0; keep && i < n; i++) {
            keep[i] = (size_t)-1;
            if (v[i].state == SH_MB_DESC_BUILT) keep[i] = ms_sf_keeper(rec, v, n, i);
        }
        mpj_free(rec);
        for (i = 0; keep && i < n; i++) {
            char salt[SH_SALT_LEN + 1], was[SH_SALT_LEN + 1], *cause = NULL;
            if (keep[i] == (size_t)-1) continue;
            strcpy_s(was, sizeof was, v[i].salt);
            if (ms_assign(v[i].folder, was, 0, salt, &cause) < 0) {
                st->failed++;
                ms_note_cause(v[i].folder, cause ? cause : "out of memory");
                ms_log("MODS: store: %s is a copy of %s and could not become a new mod: %s", v[i].name, v[keep[i]].name,
                           cause ? cause : "out of memory");
                free(cause);
                v[i].state = 0;   /* not built: it serves nothing while it carries another mod's salt */
                continue;
            }
            ms_log("MODS: store: mods\\%s is a copy of mods\\%s; it is a new mod now", v[i].name, v[keep[i]].name);
            st->resalted++;
            strcpy_s(v[i].salt, sizeof v[i].salt, salt);
            v[i].built = 0;
            v[i].current = 0;
        }
        free(keep);
    }
    /* Each salt's folder, for the next scan's copy rule, plus one-pass retirement of legacy record sections. */
    ms_record_prune_retired();
    {
        const char **salts = n ? (const char **)malloc(n * sizeof *salts) : NULL, **names = n ? (const char **)malloc(n * sizeof *names) : NULL;
        size_t k = 0;
        for (i = 0; salts && names && i < n; i++)
            if (v[i].state == SH_MB_DESC_BUILT && v[i].salt[0]) { salts[k] = v[i].salt; names[k] = v[i].name; k++; }
        if (!n || (salts && names)) ms_salts_note(salts, names, k);
        free(salts);
        free(names);
    }
    if (pending) {
        *pending = (int)st->failed;
        for (i = 0; i < n; i++)
            if (v[i].state == SH_MB_DESC_BUILT && !v[i].current) ++*pending;
        if (!*pending) { ms_sf_free(v, n); return; }
        ms_log("MODS: store: boot: %d folder(s) not built yet (or changed since their build); building them, as a rescan would", *pending);
    }
    /* 3. The rebuild rule: a root folder not built from its current tree under
     * these rules is built again; one whose last build failed too. */
    for (i = 0; i < n; i++) {
        char *cause = NULL, classes[160], *why = NULL;
        sh_mb_bundle b;
        ULONGLONG b0;
        if (v[i].state != SH_MB_DESC_BUILT) {
            if (v[i].state && v[i].state != SH_MB_DESC_FRESH) {
                /* A folder of another shape: listed with its reason, nothing written. */
                sh_mb_descriptor_state_why(v[i].folder, &why);
                sh_ms_descriptor_unparsable(v[i].folder, &cause);
                st->failed++;
                ms_log("MODS: store: %s refused: %s", v[i].name, cause ? cause : why ? why : "");
                free(cause);
                free(why);
            }
            continue;
        }
        if (v[i].current) { ms_note_cause(v[i].folder, NULL); continue; }
#ifdef SH_MODLIBRARY_TESTING
        if (yield && st->rebuilt + st->failed && sh_ms_test_between_folders) sh_ms_test_between_folders(st->rebuilt);
#endif
        if (yield && st->rebuilt + st->failed) ms_lock_yield();
        if (yield) ms_boot_next(v, i, n);
        b0 = GetTickCount64();
        if (ms_build_in_place(v[i].folder, NULL, resolver, &b, &cause)) {
            st->rebuilt++;
            sh_mb_classes_text(&b.classes, classes, sizeof classes);
            unsigned hits, misses;
            sh_mb_cache_stats(&b, &hits, &misses);
            ms_log("MODS: store: %s built: %s (salt %s), build %.16s, %zu file(s) (%u stock pointer(s)), %llu ms%s; %s; file facts reused=%u read=%u",
                   v[i].name, b.name ? b.name : "", b.id, b.hash, b.file_count, b.stock_count,
                   (unsigned long long)(GetTickCount64() - b0),
                   b.prev_hash[0] && strcmp(b.prev_hash, b.hash) ? ", its tree changed" : (b.prev_hash[0] ? ", unchanged content" : ""),
                   classes, hits, misses);
        } else {
            st->failed++;
            ms_log("MODS: store: %s refused: %s", v[i].name, cause ? cause : "out of memory");
        }
        free(cause);
        sh_mb_free(&b);
    }
    if (yield) {
        AcquireSRWLockExclusive(&g_boot_lock);
        g_queue = NULL;
        g_next = g_queue_len = 0;
        g_published = SIZE_MAX;
        ReleaseSRWLockExclusive(&g_boot_lock);
    }
    ms_sf_free(v, n);
}

static int ms_sync(const sh_mb_resolver *resolver, sh_ms_sync_stats *st, ms_sync_mode mode, int *pending)
{
    sh_ms_sync_stats local;
    wchar_t *root;
    ULONGLONG t0 = GetTickCount64();
    if (!st) st = &local;
    memset(st, 0, sizeof *st);
    root = ms_wroot();
    if (!root) return 0;
    if (!ms_exists(root)) { free(root); return 1; }
    modlibrary_lock();
    __try { ms_sync_locked(root, resolver, st, mode, pending); }
    __finally {
        modlibrary_unlock();
        free(root);
    }
    st->ms = GetTickCount64() - t0;
    return 1;
}

int sh_ms_sync(const sh_mb_resolver *resolver, sh_ms_sync_stats *st) { return ms_sync(resolver, st, MS_REFRESH, NULL); }

int sh_ms_sync_pending(void)
{
    mpj *rec;
    wchar_t *root;
    ms_sf *v = NULL;
    size_t n, i;
    int pending = 0;
    root = ms_wroot();
    if (!root) return -1;
    if (!ms_exists(root)) { free(root); return 0; }
    modlibrary_lock();
    n = ms_sync_scan(root, &v, MS_BOOT);
    rec = ms_salts_record();
    for (i = 0; i < n; i++) {
        if (v[i].state == SH_MB_DESC_FRESH) pending++;
        else if (v[i].state == SH_MB_DESC_BUILT &&
                 (!v[i].current || ms_sf_keeper(rec, v, n, i) != (size_t)-1))
            pending++;
    }
    mpj_free(rec);
    ms_sf_free(v, n);
    modlibrary_unlock();
    free(root);
    return pending;
}

void sh_ms_boot_begin(void)
{
    AcquireSRWLockExclusive(&g_boot_lock);
    InterlockedExchange(&g_boot_released, 0);
    g_boot_installing = 1;
    ReleaseSRWLockExclusive(&g_boot_lock);
}

int sh_ms_boot_busy(void)
{
    AcquireSRWLockShared(&g_boot_lock);
    int busy = g_boot_installing || g_boot_scanning;
    ReleaseSRWLockShared(&g_boot_lock);
    return busy;
}

void sh_ms_boot_wait_for_rows(const sh_modmanifest_list *rows)
{
    AcquireSRWLockExclusive(&g_boot_lock);
    if (g_boot_installing || g_boot_scanning) {
        ms_waiter w = { rows, g_waiters };
        g_waiters = &w;
        ReleaseSRWLockExclusive(&g_boot_lock);
        ms_log("MODS: map open is waiting for the startup mod index");
        AcquireSRWLockExclusive(&g_boot_lock);
        while (g_boot_installing || (g_boot_scanning &&
               (g_published == SIZE_MAX || !rows || ms_required(rows, g_published) != g_queue_len)))
            SleepConditionVariableSRW(&g_boot_settled, &g_boot_lock, INFINITE, 0);
        ms_waiter **link = &g_waiters;
        while (*link != &w) link = &(*link)->next;
        *link = w.next;
    }
    ReleaseSRWLockExclusive(&g_boot_lock);
}

void sh_ms_boot_wait_for_map(void)
{
    const sh_modmanifest_list empty = {0};
    sh_ms_boot_wait_for_rows(&empty);
}

static void ms_boot_scan_state(int scanning)
{
    AcquireSRWLockExclusive(&g_boot_lock);
    g_boot_scanning = scanning;
    WakeAllConditionVariable(&g_boot_settled);
    ReleaseSRWLockExclusive(&g_boot_lock);
}

void sh_ms_boot_release(void)
{
    AcquireSRWLockExclusive(&g_boot_lock);
    InterlockedExchange(&g_boot_released, 1);
    g_boot_installing = 0;
    WakeAllConditionVariable(&g_boot_settled);
    ReleaseSRWLockExclusive(&g_boot_lock);
}

int sh_ms_boot_released(void) { return InterlockedCompareExchange(&g_boot_released, 0, 0) != 0; }

#ifdef SH_MODLIBRARY_TESTING
void sh_ms_test_boot_rearm(void)
{
    sh_ms_boot_begin();
}
#endif

static int ms_boot_run(int yield)
{
    sh_ms_sync_stats st;
    ULONGLONG t0 = GetTickCount64();
    int pending = 0, n = -1;
    if (!ms_sync(&g_boot_resolver, &st, yield ? MS_BOOT_YIELD : MS_BOOT, &pending)) {
        ms_log("MODS: store: boot: the store could not be read; nothing built");
        if (g_boot_finish) (void)g_boot_finish(0);
        return -1;
    }
    if (g_boot_finish) n = g_boot_finish(pending != 0);
    if (pending)
        ms_log("MODS: store: boot: %u of %u folder(s) built (%u refused) in %llu ms%s", st.rebuilt, st.folders, st.failed,
               (unsigned long long)(GetTickCount64() - t0),
               n >= 0 ? "; the serving index was rebuilt with them" : "; the serving index could not be rebuilt");
    return pending;
}

static DWORD WINAPI ms_boot_thread(LPVOID unused)
{
    ULONGLONG t0 = GetTickCount64();
    (void)unused;
    /* The startup install takes the store (the publish launch, the gates);
     * the build waits until it is done, so the startup never waits on it. */
    AcquireSRWLockExclusive(&g_boot_lock);
    while (!g_boot_released) SleepConditionVariableSRW(&g_boot_settled, &g_boot_lock, INFINITE, 0);
    ReleaseSRWLockExclusive(&g_boot_lock);
    ms_log("MODS: store: boot: the startup install released the store after %llu ms; checking the folders",
           (unsigned long long)(GetTickCount64() - t0));
    __try { ms_boot_run(1); }
    __finally { ms_boot_scan_state(0); }
    return 0;
}

int sh_ms_boot_sync(const sh_mb_resolver *resolver, sh_ms_boot_finish_fn finish, int background)
{
    HANDLE h;
    memset(&g_boot_resolver, 0, sizeof g_boot_resolver);
    if (resolver) g_boot_resolver = *resolver;
    g_boot_finish = finish;
    if (background) {
        /* The check reads every folder's tree, so it runs on the thread too, once the startup install has
         * released the store (sh_ms_boot_release). */
        ms_boot_scan_state(1);
        h = CreateThread(NULL, 0, ms_boot_thread, NULL, 0, NULL);
        if (h) { CloseHandle(h); return 1; }
        ms_log("MODS: store: boot: the build thread could not start; checking folders during startup");
        __try { ms_boot_run(0); }
        __finally { ms_boot_scan_state(0); }
        return 0;
    }
    return ms_boot_run(0);
}

/* ------------------------------------------- crash leftovers ---- */
/* Installs, downloads and salting assemble a folder as "<name>.staging-<pid>" and move a replaced one aside as
 * "<name>.old-<pid>" before the swap; a session that ends between the steps leaves them. */

/* The process that named a work folder is still running (this one included;
 * a process this one may not open is taken as running). */
static int ms_pid_alive(DWORD pid)
{
    HANDLE h;
    DWORD code = 0;
    int alive;
    if (pid == GetCurrentProcessId()) return 1;
    h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
    alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

static void ms_recover_dir(const wchar_t *dir, const wchar_t *rel, const wchar_t *root, ms_found_list *pending, int *put_back)
{
    WIN32_FIND_DATAW fd;
    wchar_t *pattern = ms_wjoin(dir, L"*");
    HANDLE h = pattern ? FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0) : INVALID_HANDLE_VALUE;
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const wchar_t *old_at, *at;
        wchar_t *child, *crel;
        char *what;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        old_at = ms_work_at(fd.cFileName, L".old-");
        at = old_at ? old_at : ms_work_at(fd.cFileName, L".staging-");
        if (!at) {
            /* An organizing folder is looked into, as the listing does; a mod is not, and nor is mods\maps\. */
            if (!ms_candidate(&fd)) continue;
            if (!(rel && rel[0]) && !_wcsicmp(fd.cFileName, L"" SH_MS_RETIRED_PLACES)) continue;
            child = ms_wjoin(dir, fd.cFileName);
            crel = rel && rel[0] ? ms_wjoin(rel, fd.cFileName) : _wcsdup(fd.cFileName);
            if (child && crel && !ms_has_descriptor(child) && ms_found_push(pending, child, crel)) continue;
            free(child);
            free(crel);
            continue;
        }
        if (ms_pid_alive((DWORD)wcstoul(wcschr(at + 1, L'-') + 1, NULL, 10))) continue;
        child = ms_wjoin(dir, fd.cFileName);
        crel = rel && rel[0] ? ms_wjoin(rel, fd.cFileName) : _wcsdup(fd.cFileName);
        what = crel ? sh_mb_utf8(crel) : NULL;
        if (child && what && old_at) {
            wchar_t *target = _wcsdup(child);
            if (target) target[wcslen(dir) + 1 + (size_t)(old_at - fd.cFileName)] = 0;
            if (target && !ms_exists(target)) {
                char *tu = sh_mb_utf8(target);
                if (ms_move_folder(child, target)) {
                    (*put_back)++;
                    ms_log("MODS: store: put %s back from %s: an earlier session ended while it was being replaced",
                           tu ? ms_rel(ms_plain(tu)) : "?", what);
                } else {
                    ms_log("MODS: store: %s holds the folder an earlier session was replacing, and it could not be put "
                           "back (error %lu); rename it without its .old- suffix to use it again", what, GetLastError());
                }
                free(tu);
                free(target);
                free(child);
                free(crel);
                free(what);
                continue;
            }
            free(target);
        }
        if (child && what) {
            if (ms_rmtree(child, root))
                ms_log("MODS: store: removed %s, a work folder an earlier session left when it ended mid-install", what);
            else
                ms_log("MODS: store: %s, a work folder an earlier session left, could not be removed completely; it is "
                       "not a mod and is tried again at the next boot", what);
        }
        free(child);
        free(crel);
        free(what);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}


int sh_ms_recover_work(void)
{
    wchar_t *root = ms_wroot();
    int put_back = 0;
    if (!root) return -1;
    if (!ms_exists(root)) { free(root); return 0; }
    modlibrary_lock();
    {
        /* Organizing folders at any depth: the ones still to look into wait on the heap. */
        ms_found_list pending = { NULL, 0, 0 };
        ms_recover_dir(root, L"", root, &pending, &put_back);
        while (pending.count) {
            ms_found next = pending.items[--pending.count];
            ms_recover_dir(next.folder, next.rel, root, &pending, &put_back);
            free(next.folder);
            free(next.rel);
        }
        free(pending.items);
    }
    modlibrary_unlock();
    free(root);
    return put_back;
}
