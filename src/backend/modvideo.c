/* modvideo.c -- see modvideo.h. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "modvideo.h"
#include "sha256.h"
#include "../common/profile_dir.h"
#include "../common/wide_path.h"

#ifndef SH_MODVIDEO_PURE
#include "backend_log.h"
#include "hook.h"
#include "patch.h"
#include "modserve.h"
#include "modlibrary.h"
#include "modsalt.h"
#endif

static SRWLOCK             g_mv_lock = SRWLOCK_INIT;
static sh_modvideo_open_fn g_mv_reader = NULL;
static wchar_t             g_mv_cache_override[SH_WPATH_MAX];
static volatile LONG       g_mv_tmp_seq = 0;

void sh_modvideo_set_reader(sh_modvideo_open_fn fn)
{
    AcquireSRWLockExclusive(&g_mv_lock);
    g_mv_reader = fn;
    ReleaseSRWLockExclusive(&g_mv_lock);
}

int sh_modvideo_set_cache_dir(const wchar_t *cache_root)
{
    int ok = 1;
    AcquireSRWLockExclusive(&g_mv_lock);
    g_mv_cache_override[0] = L'\0';
    if (cache_root && cache_root[0]) {
        if (wcscpy_s(g_mv_cache_override, SH_WPATH_MAX, cache_root) != 0 ||
            !sh_wpath_long(g_mv_cache_override, SH_WPATH_MAX)) {
            g_mv_cache_override[0] = L'\0';
            ok = 0;
        }
    }
    ReleaseSRWLockExclusive(&g_mv_lock);
    return ok;
}

/* Clean and lowercase a virtual request path: '/' separators, no leading slash,
 * no drive colon, and no "." or ".." path segments. Returns length or 0 if rejected. */
static size_t mv_clean_request(const char *raw, char *out, size_t cap)
{
    size_t w = 0, seg_start = 0;
    const unsigned char *p = (const unsigned char *)raw;
    if (!raw || !out || cap < 8) return 0;
    while (*p == '/' || *p == '\\') return 0; /* absolute/UNC paths are OS paths, never virtual */
    if ((isalpha(p[0]) && p[1] == ':') || !p[0]) return 0;

    for (; *p; ++p) {
        unsigned char c = *p;
        if (c < 0x20 || c >= 0x7F || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            return 0;
        if (c == '\\') c = '/';
        if (c == '/') {
            size_t seg_len = w - seg_start;
            if (seg_len == 0) continue; /* collapse duplicate slashes */
            if ((seg_len == 1 && out[seg_start] == '.') ||
                (seg_len == 2 && out[seg_start] == '.' && out[seg_start + 1] == '.'))
                return 0;
            if (w + 1 >= cap) return 0;
            out[w++] = '/';
            seg_start = w;
        } else {
            if (w + 1 >= cap) return 0;
            out[w++] = (char)tolower(c);
        }
    }
    if (w == 0 || out[w - 1] == '/') return 0;
    {
        size_t seg_len = w - seg_start;
        if ((seg_len == 1 && out[seg_start] == '.') ||
            (seg_len == 2 && out[seg_start] == '.' && out[seg_start + 1] == '.'))
            return 0;
    }
    out[w] = '\0';
    return w;
}

static int mv_has_bink_ext(const char *path, size_t len)
{
    if (len >= 4 && (!memcmp(path + len - 4, ".bk2", 4) || !memcmp(path + len - 4, ".bik", 4))) return 1;
    return 0;
}

static int mv_open_virtual(const char *request, unsigned char **bytes, size_t *len)
{
    sh_modvideo_open_fn fn;
    AcquireSRWLockShared(&g_mv_lock);
    fn = g_mv_reader;
    ReleaseSRWLockShared(&g_mv_lock);
    if (fn) return fn(request, bytes, len);
#ifndef SH_MODVIDEO_PURE
    return sh_modserve_open(request, bytes, len);
#else
    (void)request;
    if (bytes) *bytes = NULL;
    if (len) *len = 0;
    return 0;
#endif
}

#ifndef SH_MODVIDEO_PURE
/* Fallback for loose unindexed .bk2/.bik files inside an active local mod folder when
 * requested as mods/<salt>/<rel> (or video/mods/<salt>/<rel>). */
static int mv_read_file_heap(const wchar_t *wpath, unsigned char **bytes, size_t *len)
{
    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER sz;
    unsigned char *buf;
    size_t got = 0;
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || (uint64_t)sz.QuadPart > (512ull << 20)) {
        CloseHandle(h);
        return 0;
    }
    buf = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, (size_t)sz.QuadPart);
    if (!buf) {
        CloseHandle(h);
        return -1;
    }
    while (got < (size_t)sz.QuadPart) {
        DWORD chunk = (size_t)sz.QuadPart - got > (1u << 20) ? (1u << 20) : (DWORD)((size_t)sz.QuadPart - got);
        DWORD rd = 0;
        if (!ReadFile(h, buf + got, chunk, &rd, NULL) || rd == 0) {
            HeapFree(GetProcessHeap(), 0, buf);
            CloseHandle(h);
            return -1;
        }
        got += rd;
    }
    CloseHandle(h);
    *bytes = buf;
    *len = got;
    return 1;
}

static int mv_open_local_mod_video(const char *clean, unsigned char **bytes, size_t *len)
{
    const char *p = clean;
    char salt[SH_SALT_LEN + 1];
    const char *rel;
    sh_ms_list list;
    int rc = 0;

    if (!strncmp(p, "video/", 6)) p += 6;
    else if (!strncmp(p, "movies/", 7)) p += 7;
    if (strncmp(p, "mods/", 5)) return 0;
    p += 5;
    rel = strchr(p, '/');
    if (!rel || (size_t)(rel - p) != SH_SALT_LEN) return 0;
    memcpy(salt, p, SH_SALT_LEN);
    salt[SH_SALT_LEN] = '\0';
    rel++;
    if (!rel[0] || !sh_salt_valid(salt, SH_SALT_LEN) || sh_ms_disabled(salt)) return 0;

    memset(&list, 0, sizeof list);
    if (!sh_ms_enumerate(&list)) return 0;
    const sh_ms_entry *e = sh_ms_find_salt(&list, salt, NULL);
    if (e && e->folder && e->folder[0]) {
        static wchar_t wdir[SH_WPATH_MAX], wtry[SH_WPATH_MAX];
        int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, e->folder, -1, wdir, SH_WPATH_MAX);
        if (n > 0 && sh_wpath_long(wdir, SH_WPATH_MAX)) {
            const char *prefixes[2] = { "", "video/" };
            for (int k = 0; k < 2 && rc == 0; ++k) {
                char sub[512];
                if (prefixes[k][0] && !strncmp(rel, "video/", 6)) continue;
                if (_snprintf_s(sub, sizeof sub, _TRUNCATE, "%s%s", prefixes[k], rel) < 0) continue;
                wcscpy_s(wtry, SH_WPATH_MAX, wdir);
                if (sh_wpath_append_utf8(wtry, SH_WPATH_MAX, sub))
                    rc = mv_read_file_heap(wtry, bytes, len);
            }
        }
    }
    sh_ms_list_free(&list);
    return rc;
}
#endif

/* Probe candidate paths in the serving index (handling InitFromFile's default ".bik" suffix
 * when the mod actually carries ".bk2", as well as optional "video/" prefixing). */
static int mv_fetch_served(const char *clean, size_t clean_len, unsigned char **bytes, size_t *len, char *matched, size_t matched_cap)
{
    char cands[8][512];
    size_t nc = 0;
    char base_no_ext[512];
    int is_bik = clean_len >= 4 && !memcmp(clean + clean_len - 4, ".bik", 4);
    int is_bk2 = clean_len >= 4 && !memcmp(clean + clean_len - 4, ".bk2", 4);

    if (_snprintf_s(cands[nc], sizeof cands[nc], _TRUNCATE, "%s", clean) > 0) nc++;
    if (is_bik) {
        memcpy(base_no_ext, clean, clean_len - 4);
        base_no_ext[clean_len - 4] = '\0';
        if (_snprintf_s(cands[nc], sizeof cands[nc], _TRUNCATE, "%s.bk2", base_no_ext) > 0) nc++;
    } else if (!is_bk2) {
        if (_snprintf_s(cands[nc], sizeof cands[nc], _TRUNCATE, "%s.bk2", clean) > 0) nc++;
        if (_snprintf_s(cands[nc], sizeof cands[nc], _TRUNCATE, "%s.bik", clean) > 0) nc++;
    }
    if (strncmp(clean, "video/", 6) != 0 && strncmp(clean, "generated/", 10) != 0) {
        if (_snprintf_s(cands[nc], sizeof cands[nc], _TRUNCATE, "video/%s", clean) > 0) nc++;
        if (is_bik) {
            if (_snprintf_s(cands[nc], sizeof cands[nc], _TRUNCATE, "video/%s.bk2", base_no_ext) > 0) nc++;
        } else if (!is_bk2) {
            if (_snprintf_s(cands[nc], sizeof cands[nc], _TRUNCATE, "video/%s.bk2", clean) > 0) nc++;
            if (_snprintf_s(cands[nc], sizeof cands[nc], _TRUNCATE, "video/%s.bik", clean) > 0) nc++;
        }
    }

    for (size_t i = 0; i < nc; ++i) {
        size_t clen = strlen(cands[i]);
        if (!mv_has_bink_ext(cands[i], clen)) continue;
        int r = mv_open_virtual(cands[i], bytes, len);
        if (r == 1 && *bytes && *len > 0) {
            strncpy_s(matched, matched_cap, cands[i], _TRUNCATE);
            return 1;
        }
        if (r == 1 && *bytes) {
            HeapFree(GetProcessHeap(), 0, *bytes);
            *bytes = NULL;
        }
    }
#ifndef SH_MODVIDEO_PURE
    {
        int has_custom = 0;
        AcquireSRWLockShared(&g_mv_lock);
        has_custom = g_mv_reader != NULL;
        ReleaseSRWLockShared(&g_mv_lock);
        if (!has_custom) {
            for (size_t i = 0; i < nc; ++i) {
                size_t clen = strlen(cands[i]);
                if (!mv_has_bink_ext(cands[i], clen)) continue;
                int r = mv_open_local_mod_video(cands[i], bytes, len);
                if (r == 1 && *bytes && *len > 0) {
                    strncpy_s(matched, matched_cap, cands[i], _TRUNCATE);
                    return 1;
                }
            }
        }
    }
#endif
    return 0;
}

static const char *mv_choose_ext(const unsigned char *bytes, size_t len, const char *matched)
{
    size_t mlen;
    if (len >= 3) {
        if (bytes[0] == 'K' && bytes[1] == 'B' && bytes[2] == '2') return ".bk2";
        if (bytes[0] == 'B' && bytes[1] == 'I' && bytes[2] == 'K') return ".bik";
    }
    mlen = matched ? strlen(matched) : 0;
    if (mlen >= 4 && !memcmp(matched + mlen - 4, ".bik", 4)) return ".bik";
    return ".bk2";
}

static int mv_video_cache_dir(wchar_t *out, size_t cap)
{
    int have_override = 0;
    AcquireSRWLockShared(&g_mv_lock);
    if (g_mv_cache_override[0]) {
        have_override = wcscpy_s(out, cap, g_mv_cache_override) == 0;
    }
    ReleaseSRWLockShared(&g_mv_lock);

    if (!have_override) {
        if (!sh_profile_long(out, cap)) return 0;
        if (!sh_wpath_append(out, cap, L"cache")) return 0;
        if (!sh_wpath_ensure_dir(out)) return 0;
    } else {
        if (!sh_wpath_ensure_dir(out)) return 0;
    }
    if (!sh_wpath_append(out, cap, L"video")) return 0;
    return sh_wpath_ensure_dir(out);
}

/* Convert a long-form wide path to an ordinary UTF-8 OS path guaranteed to fit inside
 * idCinematic::InitFromBinkFile's 256-byte idStrStatic<256> buffer. */
static int mv_format_bink_os_path(const wchar_t *final_wpath, char *os_path_out, size_t os_path_cap)
{
    char utf8[1024];
    size_t n = sh_wpath_utf8(final_wpath, utf8, sizeof utf8);
    if (n > 0 && n <= SH_MODVIDEO_OSPATH_CAP && n + 1 <= os_path_cap) {
        memcpy(os_path_out, utf8, n + 1);
        return 1;
    }
    /* Long Windows user profile path: compact via 8.3 short path if the volume supports it. */
    {
        wchar_t short_w[MAX_PATH + 16];
        DWORD sn = GetShortPathNameW(final_wpath, short_w, MAX_PATH + 15);
        if (sn > 0 && sn < MAX_PATH + 15) {
            n = sh_wpath_utf8(short_w, utf8, sizeof utf8);
            if (n > 0 && n <= SH_MODVIDEO_OSPATH_CAP && n + 1 <= os_path_cap) {
                memcpy(os_path_out, utf8, n + 1);
                return 1;
            }
        }
    }
    return 0;
}

static int mv_materialize_atomic(const unsigned char *bytes, size_t len, const char *ext,
                                 char *os_path_out, size_t os_path_cap)
{
    sh_sha256 ctx;
    char hex[65], leaf[80], tmp_leaf[128];
    wchar_t *wdir = NULL, *wfinal = NULL, *wtmp = NULL;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    HANDLE h = INVALID_HANDLE_VALUE;
    size_t written_total = 0;
    int ok = 0;

    sh_sha256_init(&ctx);
    sh_sha256_update(&ctx, bytes, len);
    sh_sha256_hex(&ctx, hex, 64);
    if (_snprintf_s(leaf, sizeof leaf, _TRUNCATE, "%s%s", hex, ext) <= 0) return 0;

    wdir = (wchar_t *)malloc(SH_WPATH_MAX * sizeof(wchar_t));
    wfinal = (wchar_t *)malloc(SH_WPATH_MAX * sizeof(wchar_t));
    wtmp = (wchar_t *)malloc(SH_WPATH_MAX * sizeof(wchar_t));
    if (!wdir || !wfinal || !wtmp) goto done;
    if (!mv_video_cache_dir(wdir, SH_WPATH_MAX)) goto done;

    wcscpy_s(wfinal, SH_WPATH_MAX, wdir);
    if (!sh_wpath_append_utf8(wfinal, SH_WPATH_MAX, leaf)) goto done;

    if (GetFileAttributesExW(wfinal, GetFileExInfoStandard, &fad) &&
        !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        uint64_t disk_sz = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
        if (disk_sz == (uint64_t)len) {
            ok = mv_format_bink_os_path(wfinal, os_path_out, os_path_cap);
            goto done;
        }
    }

    {
        LONG seq = InterlockedIncrement(&g_mv_tmp_seq);
        _snprintf_s(tmp_leaf, sizeof tmp_leaf, _TRUNCATE, "%s.tmp.%lu.%lu.%ld",
                    leaf, (unsigned long)GetCurrentProcessId(),
                    (unsigned long)GetCurrentThreadId(), (long)seq);
    }
    wcscpy_s(wtmp, SH_WPATH_MAX, wdir);
    if (!sh_wpath_append_utf8(wtmp, SH_WPATH_MAX, tmp_leaf)) goto done;

    h = CreateFileW(wtmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) goto done;
    while (written_total < len) {
        DWORD chunk = (len - written_total) > (1u << 20) ? (1u << 20) : (DWORD)(len - written_total);
        DWORD wr = 0;
        if (!WriteFile(h, bytes + written_total, chunk, &wr, NULL) || wr != chunk) {
            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
            (void)DeleteFileW(wtmp);
            goto done;
        }
        written_total += wr;
    }
    CloseHandle(h);
    h = INVALID_HANDLE_VALUE;

    if (!MoveFileExW(wtmp, wfinal, MOVEFILE_REPLACE_EXISTING)) {
        /* Another thread may already have published and opened the identical content-addressed file. */
        if (GetFileAttributesExW(wfinal, GetFileExInfoStandard, &fad) &&
            !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            ((((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow) == (uint64_t)len)) {
            (void)DeleteFileW(wtmp);
        } else {
            (void)DeleteFileW(wtmp);
            goto done;
        }
    }
    ok = mv_format_bink_os_path(wfinal, os_path_out, os_path_cap);

done:
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    free(wdir);
    free(wfinal);
    free(wtmp);
    return ok;
}

int sh_modvideo_resolve(const char *cin_path, char *os_path_out, size_t os_path_cap)
{
    char clean[512], matched[512];
    size_t clean_len;
    unsigned char *bytes = NULL;
    size_t len = 0;
    int ok;

    if (os_path_out && os_path_cap) os_path_out[0] = '\0';
    if (!cin_path || !os_path_out || os_path_cap < 16) return 0;
    clean_len = mv_clean_request(cin_path, clean, sizeof clean);
    if (!clean_len) return 0;

    matched[0] = '\0';
    if (!mv_fetch_served(clean, clean_len, &bytes, &len, matched, sizeof matched)) return 0;
    ok = mv_materialize_atomic(bytes, len, mv_choose_ext(bytes, len, matched), os_path_out, os_path_cap);
    HeapFree(GetProcessHeap(), 0, bytes);
    return ok;
}

static int mv_read_cin_path(void *cinematic, const char **out)
{
    __try {
        *out = *(const char **)((unsigned char *)cinematic + SH_CINEMATIC_FILENAME_DATA_OFF);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = NULL;
        return 0;
    }
}

uint8_t sh_modvideo_invoke_init(void *cinematic, sh_modvideo_bink_init_fn orig_fn)
{
    const char *orig_path = NULL;
    char os_path[SH_MODVIDEO_OSPATH_CAP + 8];
    uint8_t result = 0;

    if (!orig_fn) return 0;
    if (!cinematic || !mv_read_cin_path(cinematic, &orig_path) || !orig_path || !orig_path[0])
        return orig_fn(cinematic);
    if (!sh_modvideo_resolve(orig_path, os_path, sizeof os_path))
        return orig_fn(cinematic);

    __try {
        *(const char **)((unsigned char *)cinematic + SH_CINEMATIC_FILENAME_DATA_OFF) = os_path;
        result = orig_fn(cinematic);
    } __finally {
        *(const char **)((unsigned char *)cinematic + SH_CINEMATIC_FILENAME_DATA_OFF) = orig_path;
    }
    return result;
}

#ifndef SH_MODVIDEO_PURE
static sh_modvideo_bink_init_fn g_mv_bink_tramp = NULL;
static int                      g_mv_installed = 0;

static uint8_t mv_init_from_bink_detour(void *cinematic)
{
    return sh_modvideo_invoke_init(cinematic, g_mv_bink_tramp);
}

int sh_modvideo_install(const sig_result *results, size_t count, const uint8_t *module_base)
{
    const sig_result *s;
    char line[200];
    (void)module_base;
    if (g_mv_installed) return 1;
    s = sig_ok(results, count, "CinematicInitFromBinkFile");
    if (!s) {
        backend_log("MODS: video: CinematicInitFromBinkFile did not match; mod videoMap serving unavailable");
        return 0;
    }
    g_mv_bink_tramp = (sh_modvideo_bink_init_fn)hook_prepare(
        (void *)s->addr, (void *)mv_init_from_bink_detour, SH_SIG_STEAL_CinematicInitFromBinkFile);
    if (!g_mv_bink_tramp || hook_commit((void *)g_mv_bink_tramp) != B2_PATCH_OK) {
        _snprintf_s(line, sizeof line, _TRUNCATE,
                    "MODS: video: CinematicInitFromBinkFile detour refused (%s)", hook_last_failure());
        backend_log(line);
        if (g_mv_bink_tramp && hook_unpatch((void *)g_mv_bink_tramp)) g_mv_bink_tramp = NULL;
        return 0;
    }
    g_mv_installed = 1;
    _snprintf_s(line, sizeof line, _TRUNCATE,
                "MODS: video: Bink2 videoMap detour installed at rva 0x%X", s->rva);
    backend_log(line);
    return 1;
}

int sh_modvideo_installed(void)
{
    return g_mv_installed;
}
#endif /* !SH_MODVIDEO_PURE */
