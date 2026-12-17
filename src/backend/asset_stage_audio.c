/* Asset Workbench stage "audio" (Track 3): a sound's Wwise event, the media it can play and a waveform of one.
 *
 * info      -> the event a sound row starts (the engine's own naming rule), the banks that file it, how the event
 *              picks its media (random, sequence, switch, layers, music), every media file it can play with
 *              where it is stored, the event's catalog record (soundbanksinfo.events: looping, 2D, streaming,
 *              duration, attenuation, priority, limit), the target's volume / pitch / loop properties, its
 *              attenuation curve, and the sound decl's text when the row is a decl.
 * waveform  -> args {"variant": n, "buckets": b}: decodes that media file (every DOOM 2016 media file is Wwise
 *              4-bit IMA ADPCM; 16-bit PCM is read too) in one streaming pass into min/max peak buckets and a
 *              bounded 16-bit WAV data URI (at most AU_WAV_MAX bytes: stereo, else mono, else a lower rate,
 *              else the opening seconds) for the page's sandbox audition.
 *
 * The installed soundbank folder (base/sound/soundbanks/pc and all its locale subfolders) is indexed once per
 * install root: every bank's HIRC objects, its DIDX media, every .pck stream table and the events catalog,
 * about 14 MB held for the process. The v113 HIRC grammar here is the one doomforge/doom2016/sound/hirc_v113.py
 * round-trips; music objects carry one flags byte before their node, and a music track lists its sources
 * first. The IMA block layout is the one wwise_ima_multi.py documents (36 bytes per channel per 64 frames:
 * the header predictor is the first sample, then 63 nibbles). Read-only; runs on the asset worker thread and
 * never touches engine state. Self-contained on purpose: it links with the asset_inspect test set alone. */

#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset_inspect.h"
#include "asset_export.h"
#include "host_image.h"

#define AU_FILES_MAX        1024u
#define AU_LOCALES_MAX      64u
#define AU_BANKS_MAX        32
#define AU_HIRC_MAX         (32u * 1024u * 1024u)    /* one bank's HIRC chunk */
#define AU_TABLE_MAX        (8u * 1024u * 1024u)     /* one DIDX or .pck stream table */
#define AU_CATALOG_MAX      (16u * 1024u * 1024u)    /* soundbanksinfo.events */
#define AU_MEDIA_MAX        SH_ASSETS_READ_MAX       /* one media file */
#define AU_WAV_MAX          (4u * 1024u * 1024u)     /* the WAV the page auditions */
#define AU_VARIANTS_MAX     64
#define AU_VISIT_MAX        8192
#define AU_STACK_MAX        4096
#define AU_PARENT_DEPTH     32
#define AU_BUCKETS_DEFAULT  1024
#define AU_BUCKETS_MIN      64
#define AU_BUCKETS_MAX      4096
#define AU_DECL_MAX         (256u * 1024u)
#define AU_CHANNELS_MAX     8
#define AU_MIN_OUT_RATE     8000u

#define AU_PLUGIN_PCM       0x00010001u
#define AU_PLUGIN_ADPCM     0x00020001u
#define AU_PLUGIN_VORBIS    0x00040001u
#define AU_PROP_VOLUME      0
#define AU_PROP_PITCH       2
#define AU_PROP_LOOP        58

#define AU_WHY_NO_FOLDER    "The game's sound banks could not be found."
#define AU_WHY_NO_MEMORY    "There was not enough memory to read this sound."

/* ---- little readers with bounds ---- */

static uint32_t au_le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t au_le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t au_be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3]; }
static float au_f32(uint32_t bits) { float f; memcpy(&f, &bits, 4); return f; }

typedef struct au_cur { const uint8_t *p; size_t n, o; int bad; } au_cur;
static int au_take(au_cur *c, size_t k) { if (c->bad || k > c->n - c->o) { c->bad = 1; return 0; } c->o += k; return 1; }
static uint8_t  au_u8(au_cur *c)  { return au_take(c, 1) ? c->p[c->o - 1] : 0; }
static uint16_t au_u16(au_cur *c) { return au_take(c, 2) ? au_le16(c->p + c->o - 2) : 0; }
static uint32_t au_u32(au_cur *c) { return au_take(c, 4) ? au_le32(c->p + c->o - 4) : 0; }
/* Skips count records of `each` bytes, refusing a count whose size would overflow. */
static void au_skip(au_cur *c, uint64_t count, size_t each)
{
    if (each && count > (uint64_t)(c->n - c->o) / each) { c->bad = 1; return; }
    au_take(c, (size_t)count * each);
}

/* Wwise 32-bit FNV-1 of the lower-cased name (audio_sysbank.c computes the same hash). */
static uint32_t au_fnv1(const char *s)
{
    uint32_t h = 2166136261u;
    for (; s && *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch >= 'A' && ch <= 'Z') ch = (unsigned char)(ch + 32);
        h = (h * 16777619u) ^ ch;
    }
    return h;
}

/* ---- the install index ---- */

typedef struct au_file {
    char     leaf[128];      /* "doom_monsters.bnk", "English(US)/doom_vo.bnk" */
    char     locale[64];     /* "" for root, "English(US)", "French(France)", ... */
    wchar_t *path;
    uint64_t size;
    uint8_t *hirc;           /* a bank's HIRC chunk (owned), NULL for a package */
    uint32_t hirc_len;
} au_file;

typedef struct au_obj { uint32_t id; uint16_t file; uint8_t type; uint32_t off, len; } au_obj;
typedef struct au_media { uint32_t id; uint16_t file; uint8_t packed; uint64_t off; uint32_t size; } au_media;
typedef struct au_event {
    uint32_t id;
    const char *name, *group, *bus, *att;
    uint8_t flags[5];        /* looping, is_sfx, ignore_dry_level, is_2d, is_streaming */
    float dmin, dmax, maxatt;
    int32_t priority, limit;
} au_event;

typedef struct au_index {
    volatile LONG refs;
    wchar_t *root;
    au_file *files;
    unsigned nfiles, files_cap;
    char     locales[AU_LOCALES_MAX][64];
    unsigned nlocales;
    au_obj  *objs;   size_t nobjs;
    au_media *media; size_t nmedia;
    au_event *events; size_t nevents;
    char *pool;              /* catalog strings, NUL-terminated */
} au_index;

static SRWLOCK   g_au_lock = SRWLOCK_INIT;
static au_index *g_au_index;

static void au_index_free(au_index *x)
{
    if (!x) return;
    for (unsigned i = 0; i < x->nfiles; i++) { free(x->files[i].path); free(x->files[i].hirc); }
    free(x->files);
    free(x->root); free(x->objs); free(x->media); free(x->events); free(x->pool);
    free(x);
}

static void au_release(au_index *x)
{
    if (x && InterlockedDecrement(&x->refs) == 0) au_index_free(x);
}

static HANDLE au_open(const wchar_t *path)
{
    return CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}

/* Reads len bytes at off. 1 when all of them were read. */
static int au_read_at(HANDLE h, uint64_t off, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    while (len) {
        OVERLAPPED ov;
        DWORD want = len > 0x40000000u ? 0x40000000u : (DWORD)len, got = 0;
        memset(&ov, 0, sizeof ov);
        ov.Offset = (DWORD)off;
        ov.OffsetHigh = (DWORD)(off >> 32);
        if (!ReadFile(h, p, want, &got, &ov) || got == 0) return 0;
        p += got; off += got; len -= got;
    }
    return 1;
}

/* Reads a whole small file (at most cap bytes). */
static uint8_t *au_read_file(const wchar_t *path, size_t cap, size_t *len)
{
    HANDLE h = au_open(path);
    LARGE_INTEGER sz;
    uint8_t *buf = NULL;
    *len = 0;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && (unsigned long long)sz.QuadPart <= cap) {
        buf = (uint8_t *)malloc((size_t)sz.QuadPart);
        if (buf && au_read_at(h, 0, buf, (size_t)sz.QuadPart)) *len = (size_t)sz.QuadPart;
        else { free(buf); buf = NULL; }
    }
    CloseHandle(h);
    return buf;
}

typedef struct au_vec { void *p; size_t n, cap, each; int oom; } au_vec;
static void *au_push(au_vec *v)
{
    if (v->oom) return NULL;
    if (v->n == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 1024;
        void *q = realloc(v->p, cap * v->each);
        if (!q) { v->oom = 1; return NULL; }
        v->p = q; v->cap = cap;
    }
    return (uint8_t *)v->p + v->each * v->n++;
}

/* Root files rank first, English(US) second (default preferred VO locale), all other locales after. */
static int au_locale_rank(const char *locale)
{
    if (!locale || !locale[0]) return 0;
    if (_stricmp(locale, "English(US)") == 0) return 1;
    return 2;
}

static void au_add_file(au_index *x, const wchar_t *dir, const wchar_t *name, const char *prefix, const char *locale)
{
    au_file *f;
    char leaf[96];
    if (x->nfiles >= AU_FILES_MAX) return;
    if (WideCharToMultiByte(CP_UTF8, 0, name, -1, leaf, (int)sizeof leaf, NULL, NULL) <= 0) return;
    if (x->nfiles == x->files_cap) {
        unsigned cap = x->files_cap ? x->files_cap * 2u : 64u;
        if (cap > AU_FILES_MAX) cap = AU_FILES_MAX;
        au_file *q = (au_file *)realloc(x->files, cap * sizeof *q);
        if (!q) return;
        x->files = q; x->files_cap = cap;
    }
    f = &x->files[x->nfiles];
    memset(f, 0, sizeof *f);
    _snprintf_s(f->leaf, sizeof f->leaf, _TRUNCATE, "%s%s", prefix, leaf);
    strncpy_s(f->locale, sizeof f->locale, locale ? locale : "", _TRUNCATE);
    f->path = sh_wtextf(L"%ls\\%ls", dir, name);
    if (!f->path) return;
    x->nfiles++;
}

static void au_list_dir(au_index *x, const wchar_t *dir, const char *prefix, const char *locale)
{
    static const wchar_t *const pats[] = { L"*.bnk", L"*.pck" };
    for (int k = 0; k < 2; k++) {
        WIN32_FIND_DATAW fd;
        wchar_t *pat = sh_wtextf(L"%ls\\%ls", dir, pats[k]);
        HANDLE h = pat ? FindFirstFileW(pat, &fd) : INVALID_HANDLE_VALUE;
        free(pat);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) au_add_file(x, dir, fd.cFileName, prefix, locale);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

static int au_file_cmp(const void *a, const void *b)
{
    const au_file *fa = (const au_file *)a, *fb = (const au_file *)b;
    int ra = au_locale_rank(fa->locale), rb = au_locale_rank(fb->locale);
    if (ra != rb) return ra < rb ? -1 : 1;
    return _stricmp(fa->leaf, fb->leaf);
}

static int au_ends_with(const char *s, const char *tail)
{
    size_t n = strlen(s), k = strlen(tail);
    return n >= k && _stricmp(s + n - k, tail) == 0;
}

/* One bank: its HIRC (kept) and DIDX (into media). */
static void au_scan_bank(au_index *x, unsigned fi, HANDLE h, au_vec *media)
{
    au_file *f = &x->files[fi];
    uint64_t at = 0, data_off = 0;
    uint8_t *didx = NULL;
    uint32_t didx_len = 0;
    int have_data = 0;
    while (at + 8 <= f->size) {
        uint8_t hdr[8];
        uint32_t len;
        if (!au_read_at(h, at, hdr, 8)) break;
        len = au_le32(hdr + 4);
        if ((uint64_t)len > f->size - at - 8) break;
        if (!memcmp(hdr, "HIRC", 4) && !f->hirc && len >= 4 && len <= AU_HIRC_MAX) {
            f->hirc = (uint8_t *)malloc(len);
            if (f->hirc && au_read_at(h, at + 8, f->hirc, len)) f->hirc_len = len;
            else { free(f->hirc); f->hirc = NULL; }
        } else if (!memcmp(hdr, "DIDX", 4) && !didx && len % 12 == 0 && len <= AU_TABLE_MAX && len) {
            didx = (uint8_t *)malloc(len);
            if (didx && au_read_at(h, at + 8, didx, len)) didx_len = len;
            else { free(didx); didx = NULL; }
        } else if (!memcmp(hdr, "DATA", 4)) {
            data_off = at + 8;
            have_data = 1;
        }
        at += 8 + (uint64_t)len;
    }
    if (didx && have_data) {
        for (uint32_t i = 0; i + 12 <= didx_len; i += 12) {
            uint32_t off = au_le32(didx + i + 4), size = au_le32(didx + i + 8);
            au_media *m;
            if (!size || data_off + off + size > f->size) continue;
            m = (au_media *)au_push(media);
            if (!m) break;
            m->id = au_le32(didx + i); m->file = (uint16_t)fi; m->packed = 0;
            m->off = data_off + off; m->size = size;
        }
    }
    free(didx);
}

/* One file package: its stream table (into media). The header is AKPK, the header size, the version and four
 * table sizes (languages, banks, streams, externals); a stream row is id, block size, size, start block, language. */
static void au_scan_package(au_index *x, unsigned fi, HANDLE h, au_vec *media)
{
    au_file *f = &x->files[fi];
    uint8_t hdr[28], *tab;
    uint32_t lm, bl, sl;
    uint64_t at;
    if (f->size < 28 || !au_read_at(h, 0, hdr, 28) || memcmp(hdr, "AKPK", 4)) return;
    lm = au_le32(hdr + 12); bl = au_le32(hdr + 16); sl = au_le32(hdr + 20);
    at = 28ull + lm + bl;
    if (sl < 4 || sl > AU_TABLE_MAX || at + sl > f->size) return;
    tab = (uint8_t *)malloc(sl);
    if (!tab) return;
    if (au_read_at(h, at, tab, sl)) {
        uint32_t count = au_le32(tab);
        if ((uint64_t)count * 20u <= sl - 4u) {
            for (uint32_t i = 0; i < count; i++) {
                const uint8_t *r = tab + 4 + 20u * i;
                uint64_t off = (uint64_t)au_le32(r + 4) * au_le32(r + 12);
                uint32_t size = au_le32(r + 8);
                au_media *m;
                if (!size || off + size > f->size) continue;
                m = (au_media *)au_push(media);
                if (!m) break;
                m->id = au_le32(r); m->file = (uint16_t)fi; m->packed = 1; m->off = off; m->size = size;
            }
        }
    }
    free(tab);
}

static int au_obj_cmp(const void *a, const void *b)
{
    const au_obj *x = (const au_obj *)a, *y = (const au_obj *)b;
    if (x->id != y->id) return x->id < y->id ? -1 : 1;
    if (x->file != y->file) return x->file < y->file ? -1 : 1;
    return x->off < y->off ? -1 : x->off > y->off;
}
static int au_media_cmp(const void *a, const void *b)
{
    const au_media *x = (const au_media *)a, *y = (const au_media *)b;
    if (x->id != y->id) return x->id < y->id ? -1 : 1;
    if (x->packed != y->packed) return x->packed < y->packed ? -1 : 1;
    return x->file < y->file ? -1 : x->file > y->file;
}
static int au_event_cmp(const void *a, const void *b)
{
    const au_event *x = (const au_event *)a, *y = (const au_event *)b;
    return x->id < y->id ? -1 : x->id > y->id;
}

/* soundbanksinfo.events: a big-endian count, then per event a big-endian id, four little-endian
 * length-prefixed strings (name, group, bus, attenuation), five flag bytes, three big-endian floats
 * (duration min, duration max, max attenuation) and two big-endian ints (priority, limit). */
static void au_load_catalog(au_index *x)
{
    size_t len = 0, need = 0, at, pool_at = 0;
    uint8_t *raw;
    uint32_t count;
    wchar_t *path = sh_wtextf(L"%ls\\soundbanksinfo.events", x->root);
    raw = path ? au_read_file(path, AU_CATALOG_MAX, &len) : NULL;
    free(path);
    if (!raw || len < 4) { free(raw); return; }
    count = au_be32(raw);
    /* First pass: validate and size the string pool. */
    at = 4;
    for (uint32_t i = 0; i < count; i++) {
        if (len - at < 4) { count = i; break; }
        at += 4;
        for (int s = 0; s < 4; s++) {
            uint32_t n;
            if (len - at < 4) { count = i; goto sized; }
            n = au_le32(raw + at);
            if (n > len - at - 4) { count = i; goto sized; }
            at += 4 + n; need += n + 1;
        }
        if (len - at < 25) { count = i; break; }
        at += 25;
    }
sized:
    if (!count) { free(raw); return; }
    x->events = (au_event *)calloc(count, sizeof *x->events);
    x->pool = (char *)malloc(need ? need : 1);
    if (!x->events || !x->pool) { free(x->events); free(x->pool); x->events = NULL; x->pool = NULL; free(raw); return; }
    at = 4;
    for (uint32_t i = 0; i < count; i++) {
        au_event *e = &x->events[i];
        const char **slots[4] = { &e->name, &e->group, &e->bus, &e->att };
        e->id = au_be32(raw + at); at += 4;
        for (int s = 0; s < 4; s++) {
            uint32_t n = au_le32(raw + at);
            memcpy(x->pool + pool_at, raw + at + 4, n);
            x->pool[pool_at + n] = 0;
            *slots[s] = x->pool + pool_at;
            pool_at += n + 1; at += 4 + n;
        }
        memcpy(e->flags, raw + at, 5); at += 5;
        e->dmin = au_f32(au_be32(raw + at)); e->dmax = au_f32(au_be32(raw + at + 4));
        e->maxatt = au_f32(au_be32(raw + at + 8));
        e->priority = (int32_t)au_be32(raw + at + 12); e->limit = (int32_t)au_be32(raw + at + 16);
        at += 20;
    }
    x->nevents = count;
    qsort(x->events, x->nevents, sizeof *x->events, au_event_cmp);
    free(raw);
}

static au_index *au_build_at(const wchar_t *root, const wchar_t *bank)
{
    au_index *x = (au_index *)calloc(1, sizeof *x);
    au_vec objs = { NULL, 0, 0, sizeof(au_obj), 0 }, media = { NULL, 0, 0, sizeof(au_media), 0 };
    wchar_t *subpat;
    if (!x) return NULL;
    x->refs = 1;
    x->root = sh_wtextf(L"%ls", root);
    if (!x->root) { au_index_free(x); return NULL; }
    if (bank) au_add_file(x, x->root, bank, "", "");
    else au_list_dir(x, x->root, "", "");
    /* Scan every locale subdirectory under base/sound/soundbanks/pc/. */
    subpat = bank ? NULL : sh_wtextf(L"%ls\\*", x->root);
    if (subpat) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(subpat, &fd);
        free(subpat);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                char loc[64], pfx[72];
                wchar_t *sub;
                if (WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, loc, (int)sizeof loc, NULL, NULL) <= 0) continue;
                _snprintf_s(pfx, sizeof pfx, _TRUNCATE, "%s/", loc);
                sub = sh_wtextf(L"%ls\\%ls", x->root, fd.cFileName);
                if (sub) {
                    au_list_dir(x, sub, pfx, loc);
                    free(sub);
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    if (!x->nfiles) { au_index_free(x); return NULL; }
    qsort(x->files, x->nfiles, sizeof x->files[0], au_file_cmp);
    for (unsigned i = 0; i < x->nfiles; i++) {
        const char *loc = x->files[i].locale;
        if (loc[0] && x->nlocales < AU_LOCALES_MAX) {
            int seen = 0;
            for (unsigned l = 0; l < x->nlocales; l++) if (_stricmp(x->locales[l], loc) == 0) { seen = 1; break; }
            if (!seen) strncpy_s(x->locales[x->nlocales++], sizeof x->locales[0], loc, _TRUNCATE);
        }
    }
    for (unsigned i = 0; i < x->nfiles; i++) {
        au_file *f = &x->files[i];
        HANDLE h = au_open(f->path);
        LARGE_INTEGER sz;
        if (h == INVALID_HANDLE_VALUE) continue;
        if (GetFileSizeEx(h, &sz)) f->size = (uint64_t)sz.QuadPart;
        if (au_ends_with(f->leaf, ".bnk")) au_scan_bank(x, i, h, &media);
        else au_scan_package(x, i, h, &media);
        CloseHandle(h);
        if (f->hirc) {
            uint32_t count = au_le32(f->hirc), at = 4;
            for (uint32_t k = 0; k < count && f->hirc_len - at >= 5; k++) {
                uint32_t len = au_le32(f->hirc + at + 1);
                au_obj *o;
                if (len > f->hirc_len - at - 5) break;
                if (len >= 4 && (o = (au_obj *)au_push(&objs)) != NULL) {
                    o->id = au_le32(f->hirc + at + 5); o->file = (uint16_t)i; o->type = f->hirc[at];
                    o->off = at + 5; o->len = len;
                }
                at += 5 + len;
            }
        }
    }
    if (objs.oom || media.oom) { free(objs.p); free(media.p); au_index_free(x); return NULL; }
    x->objs = (au_obj *)objs.p; x->nobjs = objs.n;
    x->media = (au_media *)media.p; x->nmedia = media.n;
    qsort(x->objs, x->nobjs, sizeof *x->objs, au_obj_cmp);
    qsort(x->media, x->nmedia, sizeof *x->media, au_media_cmp);
    if (!bank) au_load_catalog(x);
    return x;
}

/* The index for the current install, built on first use and rebuilt when the install root changes. The caller
 * releases it. A fault while it is held only leaks a reference. */
static au_index *au_acquire(char *why, size_t why_cap)
{
    const wchar_t *game = sh_host_dir();
    wchar_t *root;
    au_index *x = NULL;
    if (!game || !game[0]) { sh_asset_fail(why, why_cap, AU_WHY_NO_FOLDER); return NULL; }
    root = sh_wtextf(L"%ls\\base\\sound\\soundbanks\\pc", game);
    if (!root) { sh_asset_fail(why, why_cap, AU_WHY_NO_MEMORY); return NULL; }
    AcquireSRWLockShared(&g_au_lock);
    if (g_au_index && _wcsicmp(g_au_index->root, root) == 0) { x = g_au_index; InterlockedIncrement(&x->refs); }
    ReleaseSRWLockShared(&g_au_lock);
    if (!x) {
        au_index *built = au_build_at(root, NULL), *old = NULL;
        if (!built) { free(root); sh_asset_fail(why, why_cap, AU_WHY_NO_FOLDER); return NULL; }
        AcquireSRWLockExclusive(&g_au_lock);
        if (g_au_index && _wcsicmp(g_au_index->root, root) == 0) {
            x = g_au_index;                       /* another request built it meanwhile */
        } else {
            old = g_au_index;
            g_au_index = built; built = NULL;     /* the published reference */
            x = g_au_index;
        }
        InterlockedIncrement(&x->refs);
        ReleaseSRWLockExclusive(&g_au_lock);
        if (built) au_index_free(built);
        au_release(old);
    }
    free(root);
    return x;
}

static const au_obj *au_find(const au_index *x, uint32_t id, size_t *count)
{
    size_t lo = 0, hi = x->nobjs;
    while (lo < hi) { size_t mid = (lo + hi) / 2; if (x->objs[mid].id < id) lo = mid + 1; else hi = mid; }
    if (lo >= x->nobjs || x->objs[lo].id != id) { if (count) *count = 0; return NULL; }
    if (count) { size_t e = lo; while (e < x->nobjs && x->objs[e].id == id) e++; *count = e - lo; }
    return &x->objs[lo];
}
static const uint8_t *au_body(const au_index *x, const au_obj *o) { return x->files[o->file].hirc + o->off; }

static const au_event *au_catalog(const au_index *x, uint32_t id)
{
    size_t lo = 0, hi = x->nevents;
    while (lo < hi) { size_t mid = (lo + hi) / 2; if (x->events[mid].id < id) lo = mid + 1; else hi = mid; }
    return lo < x->nevents && x->events[lo].id == id ? &x->events[lo] : NULL;
}

/* ---- HIRC v113 objects ---- */

typedef struct au_node {
    uint32_t bus, parent, att;
    uint8_t  pos_bits, bits3d;
    int      has_vol, has_pitch, has_loop, has_att, pos_override;
    float    vol, pitch;
    uint32_t loop;
} au_node;

/* NodeBaseParams: initial FX, attachment override, bus, parent, priority bits, properties, ranged properties,
 * positioning (with the 3D automation tail), aux, advanced settings, state groups and RTPCs. */
static int au_parse_node(au_cur *c, au_node *out)
{
    uint8_t fx, pc, rc;
    uint8_t ids[256];
    memset(out, 0, sizeof *out);
    au_u8(c);
    fx = au_u8(c);
    if (fx) { au_u8(c); au_skip(c, fx, 7); }
    au_u8(c);
    out->bus = au_u32(c);
    out->parent = au_u32(c);
    au_u8(c);
    pc = au_u8(c);
    for (unsigned i = 0; i < pc; i++) ids[i] = au_u8(c);
    for (unsigned i = 0; i < pc; i++) {
        uint32_t v = au_u32(c);
        if (ids[i] == AU_PROP_VOLUME) { out->has_vol = 1; out->vol = au_f32(v); }
        else if (ids[i] == AU_PROP_PITCH) { out->has_pitch = 1; out->pitch = au_f32(v); }
        else if (ids[i] == AU_PROP_LOOP) { out->has_loop = 1; out->loop = v; }
    }
    rc = au_u8(c);
    au_skip(c, rc, 1);
    au_skip(c, rc, 8);
    out->pos_bits = au_u8(c);
    out->pos_override = out->pos_bits & 0x01;
    if ((out->pos_bits & 0x01) && (out->pos_bits & 0x08)) {
        out->bits3d = au_u8(c);
        out->att = au_u32(c);
        out->has_att = 1;
        if ((out->bits3d & 0x03) != 1) {
            uint32_t verts, items;
            au_u8(c); au_u32(c);
            verts = au_u32(c); au_skip(c, verts, 16);
            items = au_u32(c); au_skip(c, items, 8); au_skip(c, items, 12);
        }
    }
    if (au_u8(c) & 0x08) au_skip(c, 4, 4);
    au_skip(c, 1, 6);
    {
        uint32_t groups = au_u32(c);
        for (uint32_t g = 0; g < groups && !c->bad; g++) { uint16_t states; au_u32(c); au_u8(c); states = au_u16(c); au_skip(c, states, 8); }
    }
    {
        uint16_t rtpcs = au_u16(c);
        for (uint32_t r = 0; r < rtpcs && !c->bad; r++) { uint16_t pts; au_skip(c, 1, 12); pts = au_u16(c); au_skip(c, pts, 12); }
    }
    return !c->bad;
}

typedef struct au_source { uint32_t plugin, wem, mem_size; uint8_t stream; } au_source;

static void au_read_source(au_cur *c, au_source *s)
{
    s->plugin = au_u32(c);
    s->stream = au_u8(c);
    s->wem = au_u32(c);
    s->mem_size = au_u32(c);
    au_u8(c);
    if ((s->plugin & 0x0F) == 2 || (s->plugin & 0x0F) == 5) { uint32_t n = au_u32(c); au_skip(c, n, 1); }
}

/* A node-based object's node (music objects carry a flags byte first); 0 when it has none or does not parse. */
static int au_object_node(const au_index *x, const au_obj *o, au_node *node, au_cur *after)
{
    au_cur c = { au_body(x, o), o->len, 4, 0 };
    switch (o->type) {
    case 2: { au_source s; au_read_source(&c, &s); break; }
    case 5: case 6: case 7: case 9: break;
    case 10: case 12: case 13: au_u8(&c); break;
    default: return 0;
    }
    if (!au_parse_node(&c, node)) return 0;
    if (after) *after = c;
    return 1;
}

/* ---- resolution: event -> play actions -> containers -> media ---- */

typedef struct au_variant {
    au_source src;
    uint32_t owner;          /* the Sound or Music Track holding the source */
    au_node  node;           /* the Sound's node (empty for a music track) */
    int      has_node;
} au_variant;

typedef struct au_resolved {
    uint32_t event_id;
    int      found;                       /* the event is in a bank */
    int      banks[AU_BANKS_MAX]; int nbanks;
    int      actions;                     /* play actions followed */
    uint32_t target; uint8_t target_type;
    int      pick_mode;                   /* random/sequence for a random-sequence container */
    int      container_loop;              /* its loop count, -1 when not one */
    au_node  target_node; int has_target_node;
    au_variant v[AU_VARIANTS_MAX];
    int      count, total, silent;        /* listed, media sources found, synthesized sources */
} au_resolved;

typedef struct au_seen { uint64_t keys[AU_VISIT_MAX * 2]; int n; } au_seen;
/* 1 when id was not seen before (and marks it); 0 when seen or the table is full. */
static int au_mark(au_seen *s, uint32_t id)
{
    uint32_t cap = AU_VISIT_MAX * 2, h = (id * 2654435761u) % cap;
    uint64_t key = (uint64_t)id + 1u;
    if (s->n >= AU_VISIT_MAX) return 0;
    for (uint32_t k = 0; k < cap; k++) {
        uint64_t *slot = &s->keys[(h + k) % cap];
        if (*slot == key) return 0;
        if (*slot == 0) { *slot = key; s->n++; return 1; }
    }
    return 0;
}

static void au_add_variant(au_resolved *r, const au_source *s, uint32_t owner, const au_node *node)
{
    if (s->plugin != AU_PLUGIN_ADPCM && s->plugin != AU_PLUGIN_PCM && s->plugin != AU_PLUGIN_VORBIS &&
        (s->plugin & 0x0F) != 1) { r->silent++; return; }
    for (int i = 0; i < r->count; i++) if (r->v[i].src.wem == s->wem) return;
    r->total++;
    if (r->count >= AU_VARIANTS_MAX) return;
    r->v[r->count].src = *s;
    r->v[r->count].owner = owner;
    r->v[r->count].has_node = node != NULL;
    if (node) r->v[r->count].node = *node;
    r->count++;
}

/* Pushes an object's media sources (as variants) or its children (onto the stack). */
static void au_expand(const au_index *x, const au_obj *o, au_resolved *r, uint32_t *stack, int *sp)
{
    au_node node;
    au_cur c;
    uint32_t n;
    if (o->type == 2) {
        au_source s;
        au_cur sc = { au_body(x, o), o->len, 4, 0 };
        au_read_source(&sc, &s);
        if (sc.bad) return;
        au_add_variant(r, &s, o->id, au_parse_node(&sc, &node) ? &node : NULL);
        return;
    }
    if (o->type == 11) {
        au_cur mc = { au_body(x, o), o->len, 4, 0 };
        au_u8(&mc);
        n = au_u32(&mc);
        for (uint32_t i = 0; i < n && !mc.bad; i++) {
            au_source s;
            au_read_source(&mc, &s);
            if (!mc.bad) au_add_variant(r, &s, o->id, NULL);
        }
        return;
    }
    if (!au_object_node(x, o, &node, &c)) return;
    if (o->type == 5) au_skip(&c, 1, 24);
    else if (o->type == 6) au_skip(&c, 1, 10);
    else if (o->type != 7 && o->type != 9 && o->type != 10 && o->type != 12 && o->type != 13) return;
    n = au_u32(&c);
    if (c.bad || (uint64_t)n * 4u > c.n - c.o) return;
    /* Children are pushed in reverse so the first child is expanded first. */
    for (uint32_t i = n; i-- > 0; ) if (*sp < AU_STACK_MAX) stack[(*sp)++] = au_le32(c.p + c.o + 4u * i);
}

static void au_resolve(const au_index *x, uint32_t event_id, au_resolved *r)
{
    size_t copies = 0;
    const au_obj *ev = au_find(x, event_id, &copies);
    uint32_t *stack;
    au_seen *seen;
    int sp = 0;
    memset(r, 0, sizeof *r);
    r->event_id = event_id;
    r->container_loop = -1;
    for (size_t i = 0; ev && i < copies; i++) {
        if (ev[i].type != 4) continue;
        r->found = 1;
        if (r->nbanks < AU_BANKS_MAX) {
            int dup = 0;
            for (int b = 0; b < r->nbanks; b++) if (r->banks[b] == ev[i].file) dup = 1;
            if (!dup) r->banks[r->nbanks++] = ev[i].file;
        }
    }
    while (ev && copies && ev->type != 4) { ev++; copies--; }
    if (!r->found) return;
    stack = (uint32_t *)malloc(AU_STACK_MAX * sizeof *stack);
    seen = (au_seen *)calloc(1, sizeof *seen);
    if (stack && seen) {
        au_cur c = { au_body(x, ev), ev->len, 4, 0 };
        uint32_t nact = au_u32(&c);
        for (uint32_t a = 0; a < nact && !c.bad; a++) {
            const au_obj *act = au_find(x, au_u32(&c), NULL);
            const uint8_t *b;
            uint32_t target;
            if (c.bad || !act || act->type != 3 || act->len < 10) continue;
            b = au_body(x, act);
            if ((au_le16(b + 4) & 0xFF00) != 0x0400) continue;     /* Play actions only */
            target = au_le32(b + 6);
            r->actions++;
            if (!r->target) {
                const au_obj *t = au_find(x, target, NULL);
                r->target = target;
                if (t) {
                    au_cur tc;
                    r->target_type = t->type;
                    r->has_target_node = au_object_node(x, t, &r->target_node, &tc);
                    if (r->has_target_node && t->type == 5 && tc.n - tc.o >= 24) {
                        r->container_loop = (int16_t)au_le16(tc.p + tc.o);
                        r->pick_mode = tc.p[tc.o + 22];
                    }
                }
            }
            if (sp < AU_STACK_MAX) stack[sp++] = target;
            /* Expand this action's tree now, so variants keep action order. */
            while (sp > 0) {
                uint32_t id = stack[--sp];
                const au_obj *o;
                if (!au_mark(seen, id)) continue;
                o = au_find(x, id, NULL);
                if (o) au_expand(x, o, r, stack, &sp);
            }
        }
    }
    free(stack);
    free(seen);
}

/* The engine's event for a sound row (VK 0x141687210): a name starting play_ or stop_ with no slash is the event;
 * any other is lower-cased, path- and extension-stripped and prefixed play_. */
static void au_event_name(const char *name, char *out, size_t cap)
{
    const char *leaf = name, *dot;
    size_t n;
    if ((_strnicmp(name, "play_", 5) == 0 || _strnicmp(name, "stop_", 5) == 0) && !strpbrk(name, "/\\")) {
        strncpy_s(out, cap, name, _TRUNCATE);
        return;
    }
    for (const char *p = name; *p; p++) if (*p == '/' || *p == '\\') leaf = p + 1;
    dot = strrchr(leaf, '.');
    n = dot ? (size_t)(dot - leaf) : strlen(leaf);
    _snprintf_s(out, cap, _TRUNCATE, "play_%.*s", (int)n, leaf);
    for (char *p = out; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
}

/* The attenuation a sound plays with: its own positioning override, else its nearest ancestor's. */
static int au_find_attenuation(const au_index *x, uint32_t start, uint32_t *att)
{
    uint32_t id = start;
    for (int depth = 0; id && depth < AU_PARENT_DEPTH; depth++) {
        const au_obj *o = au_find(x, id, NULL);
        au_node node;
        if (!o || !au_object_node(x, o, &node, NULL)) return 0;
        if (node.pos_override) {
            if (!node.has_att) return 0;
            *att = node.att;
            return 1;
        }
        id = node.parent;
    }
    return 0;
}

/* ---- JSON pieces ---- */

static void au_num(sh_text_buf *out, double v, int decimals)
{
    char n[48];
    if (!(v == v) || v > 1e12 || v < -1e12) { sh_text_append_str(out, "null"); return; }
    _snprintf_s(n, sizeof n, _TRUNCATE, "%.*f", decimals, v);
    /* Trim trailing zeros for compact output. */
    if (decimals > 0) {
        size_t k = strlen(n);
        while (k > 1 && n[k - 1] == '0') n[--k] = 0;
        if (k > 1 && n[k - 1] == '.') n[--k] = 0;
        if (strcmp(n, "-0") == 0) strcpy_s(n, sizeof n, "0");
    }
    sh_text_append_str(out, n);
}
static void au_uint(sh_text_buf *out, unsigned long long v) { char n[32]; _snprintf_s(n, sizeof n, _TRUNCATE, "%llu", v); sh_text_append_str(out, n); }
static void au_int(sh_text_buf *out, long long v) { char n[32]; _snprintf_s(n, sizeof n, _TRUNCATE, "%lld", v); sh_text_append_str(out, n); }
static void au_bool(sh_text_buf *out, int v) { sh_text_append_str(out, v ? "true" : "false"); }

static const char *au_stream_word(uint8_t stream) { return stream == 0 ? "bank" : stream == 1 ? "prefetch" : "streamed"; }
static const char *au_codec_word(uint32_t plugin)
{
    return plugin == AU_PLUGIN_ADPCM ? "Wwise IMA ADPCM" : plugin == AU_PLUGIN_PCM ? "PCM"
         : plugin == AU_PLUGIN_VORBIS ? "Wwise Vorbis" : "Wwise media";
}
static const char *au_pick_word(const au_resolved *r)
{
    if (r->actions > 1) return "layered";
    switch (r->target_type) {
    case 2:  return "single";
    case 5:  return r->pick_mode == 1 ? "sequence" : "random";
    case 6:  return "switch";
    case 9:  return "blend";
    case 7:  return "mixer";
    case 10: case 11: case 12: case 13: return "music";
    default: return "unknown";
    }
}

/* The media row for a WEM ID, optionally restricted to a locale. When want_locale is NULL/empty, root and
 * English(US) files win over other locales because x->files is ordered by (au_locale_rank, leaf). */
static const au_media *au_locate_id(const au_index *x, uint32_t wem_id, uint8_t stream, const char *want_locale, int *partial)
{
    size_t lo = 0, hi = x->nmedia;
    const au_media *bank = NULL, *pack = NULL;
    if (partial) *partial = 0;
    while (lo < hi) { size_t mid = (lo + hi) / 2; if (x->media[mid].id < wem_id) lo = mid + 1; else hi = mid; }
    for (; lo < x->nmedia && x->media[lo].id == wem_id; lo++) {
        if (want_locale && want_locale[0] && _stricmp(x->files[x->media[lo].file].locale, want_locale) != 0) continue;
        if (x->media[lo].packed) { if (!pack) pack = &x->media[lo]; }
        else if (!bank) bank = &x->media[lo];
    }
    if (stream == 0) return bank ? bank : pack;
    if (pack) return pack;
    if (bank && stream == 1 && partial) *partial = 1;
    return bank;
}

/* The media row for a source: a package for streamed and prefetched media, the bank's DIDX for in-bank media,
 * else whichever holds it. *partial is set when only a prefetch's in-bank head was found. */
static const au_media *au_locate(const au_index *x, const au_source *s, int *partial)
{
    return au_locate_id(x, s->wem, s->stream, NULL, partial);
}

/* Locates media for a variant in a requested locale (falling back to default when want_locale is empty).
 * Localized VO banks share the Sound HIRC object id (owner) with per-locale WEM ids, so check sibling
 * locale copies of owner first, then the default WEM id inside want_locale. */
static const au_media *au_locate_locale(const au_index *x, const au_variant *v, const char *want_locale,
                                        int *partial, uint32_t *resolved_wem)
{
    if (resolved_wem) *resolved_wem = v->src.wem;
    if (!want_locale || !want_locale[0]) return au_locate(x, &v->src, partial);
    if (v->owner) {
        size_t copies = 0;
        const au_obj *o = au_find(x, v->owner, &copies);
        for (size_t i = 0; o && i < copies; i++) {
            if (o[i].type != 2) continue;
            if (_stricmp(x->files[o[i].file].locale, want_locale) != 0) continue;
            au_source ls;
            au_cur sc = { au_body(x, &o[i]), o[i].len, 4, 0 };
            au_read_source(&sc, &ls);
            if (!sc.bad) {
                const au_media *lm = au_locate_id(x, ls.wem, ls.stream, want_locale, partial);
                if (!lm) lm = au_locate_id(x, ls.wem, ls.stream, NULL, partial);
                if (lm) {
                    if (resolved_wem) *resolved_wem = ls.wem;
                    return lm;
                }
            }
        }
    }
    return au_locate_id(x, v->src.wem, v->src.stream, want_locale, partial);
}

/* Collects distinct non-empty locale names available for a variant (via sibling locale HIRC copies of owner
 * or multiple media copies of the same WEM id), ordered by x->files order (English(US) first). */
static int au_variant_locales(const au_index *x, const au_variant *v, const char **out_locs, int cap)
{
    int n = 0;
    size_t copies = 0, lo = 0, hi = x->nmedia;
    const au_obj *o = v->owner ? au_find(x, v->owner, &copies) : NULL;
    for (size_t i = 0; o && i < copies && n < cap; i++) {
        const char *loc = x->files[o[i].file].locale;
        int dup = 0;
        if (!loc[0]) continue;
        for (int k = 0; k < n; k++) if (_stricmp(out_locs[k], loc) == 0) { dup = 1; break; }
        if (!dup) out_locs[n++] = loc;
    }
    while (lo < hi) { size_t mid = (lo + hi) / 2; if (x->media[mid].id < v->src.wem) lo = mid + 1; else hi = mid; }
    for (; lo < x->nmedia && x->media[lo].id == v->src.wem && n < cap; lo++) {
        const char *loc = x->files[x->media[lo].file].locale;
        int dup = 0;
        if (!loc[0]) continue;
        for (int k = 0; k < n; k++) if (_stricmp(out_locs[k], loc) == 0) { dup = 1; break; }
        if (!dup) out_locs[n++] = loc;
    }
    return n;
}

static void au_node_json(sh_text_buf *out, const au_node *n)
{
    sh_asset_json_key(out, "volume", 0);  if (n->has_vol) au_num(out, n->vol, 2); else sh_text_append_str(out, "null");
    sh_asset_json_key(out, "pitch", 1);   if (n->has_pitch) au_num(out, n->pitch, 1); else sh_text_append_str(out, "null");
    sh_asset_json_key(out, "loop", 1);    if (n->has_loop) au_uint(out, n->loop); else sh_text_append_str(out, "null");
}

/* Attenuation (HIRC 14): id, cone flag (+5 words), seven curve selectors, curves of (scaling, points). The
 * first selector names the dry-volume curve; its last point is the distance at which the sound is gone. */
static void au_attenuation_json(sh_text_buf *out, const au_index *x, uint32_t att_id)
{
    const au_obj *o = au_find(x, att_id, NULL);
    au_cur c;
    uint8_t sel[7], curves;
    int want;
    if (!o || o->type != 14) { sh_text_append_str(out, "null"); return; }
    c.p = au_body(x, o); c.n = o->len; c.o = 4; c.bad = 0;
    if (au_u8(&c)) au_skip(&c, 5, 4);
    for (int i = 0; i < 7; i++) sel[i] = au_u8(&c);
    curves = au_u8(&c);
    want = sel[0] == 0xFF ? -1 : sel[0];
    for (int k = 0; k < curves && !c.bad; k++) {
        uint16_t pts;
        au_u8(&c);
        pts = au_u16(&c);
        if (k == want && pts && !c.bad && (size_t)pts * 12u <= c.n - c.o) {
            const uint8_t *p = c.p + c.o;
            float first_to = au_f32(au_le32(p + 4)), flat = au_f32(au_le32(p)), last = au_f32(au_le32(p + 12u * (pts - 1)));
            for (unsigned i = 1; i < pts && au_f32(au_le32(p + 12u * i + 4)) == first_to; i++) flat = au_f32(au_le32(p + 12u * i));
            sh_text_append(out, "{", 1);
            sh_asset_json_key(out, "id", 0);          au_uint(out, att_id);
            sh_asset_json_key(out, "minDistance", 1); au_num(out, flat, 2);
            sh_asset_json_key(out, "maxDistance", 1); au_num(out, last, 2);
            sh_asset_json_key(out, "points", 1);
            sh_text_append(out, "[", 1);
            for (unsigned i = 0; i < pts && i < 32; i++) {
                if (i) sh_text_append(out, ",", 1);
                sh_text_append(out, "[", 1);
                au_num(out, au_f32(au_le32(p + 12u * i)), 2);
                sh_text_append(out, ",", 1);
                au_num(out, au_f32(au_le32(p + 12u * i + 4)), 2);
                sh_text_append(out, "]", 1);
            }
            sh_text_append_str(out, "]}");
            return;
        }
        au_skip(&c, pts, 12);
    }
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "id", 0); au_uint(out, att_id);
    sh_text_append(out, "}", 1);
}

/* The event part every action reports: name, id, banks, catalog name. */
static void au_event_json(sh_text_buf *out, const au_index *x, const char *event, const au_resolved *r)
{
    const au_event *cat = au_catalog(x, r->event_id);
    sh_asset_json_key(out, "event", 1);   sh_asset_json_string(out, cat && cat->name[0] ? cat->name : event);
    sh_asset_json_key(out, "eventId", 1); au_uint(out, r->event_id);
    sh_asset_json_key(out, "banks", 1);
    sh_text_append(out, "[", 1);
    for (int b = 0; b < r->nbanks; b++) {
        if (b) sh_text_append(out, ",", 1);
        sh_asset_json_string(out, x->files[r->banks[b]].leaf);
    }
    sh_text_append(out, "]", 1);
}

/* Shared by both actions: the index, the event the row names and its resolution. */
typedef struct au_job { au_index *x; char event[512]; au_resolved *r; int is_decl; } au_job;

/* A bank in the author folder has its original event IDs. Keep its index
 * isolated from the installed one, even when the two share media IDs. */
static au_index *au_local_bank(const wchar_t *path)
{
    wchar_t *dir = _wcsdup(path);
    wchar_t *slash = dir ? wcsrchr(dir, L'\\') : NULL;
    au_index *x = NULL;
    if (slash) {
        *slash = 0;
        x = au_build_at(dir, slash + 1);
    }
    free(dir);
    return x;
}

int sh_asset_bank_list(const wchar_t *path, void (*emit)(void *, unsigned), void *ctx)
{
    au_index *x = au_local_bank(path);
    if (!x) return 0;
    for (size_t i = 0; i < x->nobjs; ++i)
        if (x->objs[i].type == 4) emit(ctx, x->objs[i].id);
    int count = (int)x->nmedia;
    au_release(x);
    return count;
}

static int au_begin(const sh_asset_request *req, au_job *job, char *why, size_t why_cap)
{
    memset(job, 0, sizeof *job);
    if (!req->name || !req->name[0]) return sh_asset_fail(why, why_cap, "Choose a sound first.");
    job->x = req->bank ? au_local_bank(req->bank) : au_acquire(why, why_cap);
    if (!job->x) return 0;
    job->r = (au_resolved *)malloc(sizeof *job->r);
    if (!job->r) { au_release(job->x); job->x = NULL; return sh_asset_fail(why, why_cap, AU_WHY_NO_MEMORY); }
    if (req->bank) {
        strncpy_s(job->event, sizeof job->event, req->name, _TRUNCATE);
        au_resolve(job->x, req->event_id, job->r);
        return 1;
    }
    /* A sound decl starts the event the engine derives from its name; a row that is a Wwise event (no decl) is
     * that event, whatever it is called (pause, Set_State_...), when the banks file it. */
    {
        sh_imgpreview_record rec;
        size_t copies = 0;
        const au_obj *own = NULL;
        job->is_decl = sh_imgpreview_lookup(req->kind, req->name, &rec);
        if (!job->is_decl && !strpbrk(req->name, "/\\")) {
            own = au_find(job->x, au_fnv1(req->name), &copies);
            while (own && copies && own->type != 4) { own++; copies--; }
        }
        if (own && copies) strncpy_s(job->event, sizeof job->event, req->name, _TRUNCATE);
        else au_event_name(req->name, job->event, sizeof job->event);
    }
    au_resolve(job->x, au_fnv1(job->event), job->r);
    return 1;
}
static void au_end(au_job *job) { free(job->r); au_release(job->x); }

/* ---- info ---- */

/* The decl's text, when the row is a sound decl and its text is plain. */
static void au_decl_json(sh_text_buf *out, const sh_asset_request *req)
{
    sh_imgpreview_record rec;
    unsigned char *bytes = NULL;
    size_t len = 0;
    int plain = 1;
    sh_asset_json_key(out, "decl", 1);
    if (sh_imgpreview_read_record(req->kind, req->name, AU_DECL_MAX, &rec, &bytes, &len) != SH_IMGPREVIEW_READ_OK) {
        free(bytes);
        sh_text_append_str(out, "null");
        return;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = bytes[i];
        if ((ch < 0x20 && ch != '\t' && ch != '\n' && ch != '\r') || ch >= 0x7F) { plain = 0; break; }
    }
    sh_text_append(out, "{", 1);
    sh_asset_json_record(out, &rec);
    if (plain) { sh_asset_json_key(out, "text", 1); sh_json_append_quoted(out, (const char *)bytes, len); }
    sh_text_append(out, "}", 1);
    free(bytes);
}

static int audio_info(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    au_job job;
    const au_event *cat;
    au_resolved *r;
    uint32_t att = 0;
    int has_att = 0;
    if (!au_begin(req, &job, why, why_cap)) return 0;
    r = job.r;
    cat = au_catalog(job.x, r->event_id);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "name", 0); sh_asset_json_string(out, req->name);
    au_event_json(out, job.x, job.event, r);
    sh_asset_json_key(out, "found", 1);   au_bool(out, r->found);
    sh_asset_json_key(out, "isDecl", 1);  au_bool(out, job.is_decl);
    sh_asset_json_key(out, "pick", 1);    sh_asset_json_string(out, r->found ? au_pick_word(r) : "none");
    sh_asset_json_key(out, "actions", 1); au_int(out, r->actions);
    sh_asset_json_key(out, "containerLoop", 1);
    if (r->container_loop >= 0) au_int(out, r->container_loop); else sh_text_append_str(out, "null");
    sh_asset_json_key(out, "target", 1);
    if (r->has_target_node) { sh_text_append(out, "{", 1); au_node_json(out, &r->target_node); sh_text_append(out, "}", 1); }
    else sh_text_append_str(out, "null");
    sh_asset_json_key(out, "catalog", 1);
    if (cat) {
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "group", 0);          sh_asset_json_string(out, cat->group);
        sh_asset_json_key(out, "bus", 1);            sh_asset_json_string(out, cat->bus);
        sh_asset_json_key(out, "attenuation", 1);    sh_asset_json_string(out, cat->att);
        sh_asset_json_key(out, "looping", 1);        au_bool(out, cat->flags[0]);
        sh_asset_json_key(out, "isSfx", 1);          au_bool(out, cat->flags[1]);
        sh_asset_json_key(out, "is2d", 1);           au_bool(out, cat->flags[3]);
        sh_asset_json_key(out, "streaming", 1);      au_bool(out, cat->flags[4]);
        sh_asset_json_key(out, "durationMin", 1);    au_num(out, cat->dmin, 3);
        sh_asset_json_key(out, "durationMax", 1);    au_num(out, cat->dmax, 3);
        sh_asset_json_key(out, "maxAttenuation", 1); au_num(out, cat->maxatt, 2);
        sh_asset_json_key(out, "priority", 1);       au_int(out, cat->priority);
        sh_asset_json_key(out, "limit", 1);          au_int(out, cat->limit);
        sh_text_append(out, "}", 1);
    } else sh_text_append_str(out, "null");
    if (r->count) has_att = au_find_attenuation(job.x, r->v[0].owner, &att);
    if (!has_att && r->target) has_att = au_find_attenuation(job.x, r->target, &att);
    sh_asset_json_key(out, "attenuation", 1);
    if (has_att) au_attenuation_json(out, job.x, att); else sh_text_append_str(out, "null");
    sh_asset_json_key(out, "variantTotal", 1); au_int(out, r->total);
    sh_asset_json_key(out, "silentSources", 1); au_int(out, r->silent);
    sh_asset_json_key(out, "variants", 1);
    sh_text_append(out, "[", 1);
    for (int i = 0; i < r->count; i++) {
        const au_variant *v = &r->v[i];
        int partial = 0;
        const au_media *m = au_locate(job.x, &v->src, &partial);
        const char *vlocs[AU_LOCALES_MAX];
        int nvlocs = au_variant_locales(job.x, v, vlocs, (int)AU_LOCALES_MAX);
        const char *mloc = (m && job.x->files[m->file].locale[0]) ? job.x->files[m->file].locale : NULL;
        if (i) sh_text_append(out, ",", 1);
        sh_text_append(out, "{", 1);
        sh_asset_json_key(out, "index", 0);     au_int(out, i);
        sh_asset_json_key(out, "wemId", 1);     au_uint(out, v->src.wem);
        sh_asset_json_key(out, "codec", 1);     sh_asset_json_string(out, au_codec_word(v->src.plugin));
        sh_asset_json_key(out, "stream", 1);    sh_asset_json_string(out, au_stream_word(v->src.stream));
        sh_asset_json_key(out, "container", 1); sh_asset_json_string(out, m ? job.x->files[m->file].leaf : NULL);
        sh_asset_json_key(out, "bytes", 1);     if (m) au_uint(out, m->size); else sh_text_append_str(out, "null");
        sh_asset_json_key(out, "partial", 1);   au_bool(out, partial);
        sh_text_append(out, ",", 1);
        if (v->has_node) au_node_json(out, &v->node);
        else sh_text_append_str(out, "\"volume\":null,\"pitch\":null,\"loop\":null");
        sh_asset_json_key(out, "locale", 1);    sh_asset_json_string(out, mloc);
        sh_asset_json_key(out, "locales", 1);
        sh_text_append(out, "[", 1);
        for (int l = 0; l < nvlocs; l++) {
            if (l) sh_text_append(out, ",", 1);
            sh_asset_json_string(out, vlocs[l]);
        }
        sh_text_append(out, "]", 1);
        sh_text_append(out, "}", 1);
    }
    sh_text_append(out, "]", 1);
    au_decl_json(out, req);
    sh_asset_json_key(out, "indexedFiles", 1); au_uint(out, job.x->nfiles);
    sh_asset_json_key(out, "indexedLocales", 1);
    sh_text_append(out, "[", 1);
    for (unsigned l = 0; l < job.x->nlocales; l++) {
        if (l) sh_text_append(out, ",", 1);
        sh_asset_json_string(out, job.x->locales[l]);
    }
    sh_text_append(out, "]", 1);
    sh_text_append(out, "}", 1);
    au_end(&job);
    return 1;
}

/* ---- waveform ---- */

/* Down-mix weights per channel from the WAVE channel mask (front left/right, centre, LFE, back and side). */
static void au_mix_weights(uint32_t mask, int channels, int out_ch, float wl[AU_CHANNELS_MAX], float wr[AU_CHANNELS_MAX])
{
    int ch = 0;
    for (int i = 0; i < AU_CHANNELS_MAX; i++) wl[i] = wr[i] = 0.0f;
    if (channels == 1) { wl[0] = wr[0] = 1.0f; }
    else if (channels == 2 && (!mask || mask == 0x3)) { wl[0] = 1.0f; wr[1] = 1.0f; }
    else {
        if (!mask) mask = channels == 3 ? 0x7u : channels == 4 ? 0x33u : channels == 6 ? 0x3Fu : 0x3u;
        for (uint32_t bit = 0; bit < 32 && ch < channels; bit++) {
            uint32_t b = 1u << bit;
            if (!(mask & b)) continue;
            switch (b) {
            case 0x1: wl[ch] = 1.0f; break;                                   /* front left */
            case 0x2: wr[ch] = 1.0f; break;                                   /* front right */
            case 0x4: wl[ch] = wr[ch] = 0.7071f; break;                       /* front centre */
            case 0x8: break;                                                  /* LFE */
            case 0x10: case 0x200: case 0x40: wl[ch] = 0.7071f; break;        /* back / side left */
            case 0x20: case 0x400: case 0x80: wr[ch] = 0.7071f; break;        /* back / side right */
            default: wl[ch] = wr[ch] = 0.5f; break;
            }
            ch++;
        }
        for (; ch < channels; ch++) wl[ch] = wr[ch] = 0.5f;
    }
    if (out_ch == 1) for (int i = 0; i < AU_CHANNELS_MAX; i++) { float m = (wl[i] + wr[i]) * 0.5f; wl[i] = wr[i] = m; }
}

typedef struct au_sink {
    /* input */
    uint64_t frames;          /* total input frames */
    int channels;
    /* peaks */
    int buckets;
    float *pmin, *pmax;
    uint64_t at;              /* frames consumed */
    /* wav */
    uint8_t *wav;             /* header + samples */
    size_t wav_len, wav_cap;
    int out_ch, factor;
    uint64_t out_frames;      /* frames the wav will hold */
    float wl[AU_CHANNELS_MAX], wr[AU_CHANNELS_MAX];
    float accl, accr;
    int acc_n;
    uint64_t written;
    int whole;                /* export: every channel at the source rate, no down-mix */
} au_sink;

static int16_t au_clip16(float v)
{
    if (v > 32767.0f) return 32767;
    if (v < -32768.0f) return -32768;
    return (int16_t)(v >= 0 ? v + 0.5f : v - 0.5f);
}

static void au_emit(au_sink *s, const int16_t *frame)
{
    int b = (int)((s->at * (uint64_t)s->buckets) / (s->frames ? s->frames : 1));
    float lo = 1.0f, hi = -1.0f;
    if (b >= s->buckets) b = s->buckets - 1;
    for (int c = 0; c < s->channels; c++) {
        float v = frame[c] * (1.0f / 32768.0f);
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    if (lo < s->pmin[b]) s->pmin[b] = lo;
    if (hi > s->pmax[b]) s->pmax[b] = hi;
    s->at++;
    if (s->whole) {
        if (s->wav && s->written < s->out_frames) {
            uint8_t *p = s->wav + s->wav_len;
            for (int c = 0; c < s->channels; c++) { p[2 * c] = (uint8_t)frame[c]; p[2 * c + 1] = (uint8_t)((uint16_t)frame[c] >> 8); }
            s->wav_len += 2u * (size_t)s->channels;
            s->written++;
        }
        return;
    }
    if (s->wav && s->written < s->out_frames) {
        float l = 0.0f, r = 0.0f;
        for (int c = 0; c < s->channels; c++) { l += frame[c] * s->wl[c]; r += frame[c] * s->wr[c]; }
        s->accl += l; s->accr += r; s->acc_n++;
        if (s->acc_n == s->factor) {
            int16_t vl = au_clip16(s->accl / (float)s->factor), vr = au_clip16(s->accr / (float)s->factor);
            uint8_t *p = s->wav + s->wav_len;
            p[0] = (uint8_t)vl; p[1] = (uint8_t)((uint16_t)vl >> 8);
            s->wav_len += 2;
            if (s->out_ch == 2) { p[2] = (uint8_t)vr; p[3] = (uint8_t)((uint16_t)vr >> 8); s->wav_len += 2; }
            s->accl = s->accr = 0.0f; s->acc_n = 0;
            s->written++;
        }
    }
}

/* Wwise IMA: per block, for each channel in turn a 4-byte header (int16 predictor, step index, 0) and 32 bytes of
 * nibbles, low first; the predictor is the channel's first sample of the block, then 63 nibbles follow. */
static void au_decode_ima(const uint8_t *data, size_t len, int channels, au_sink *s)
{
    static const int16_t steps[89] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
        107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
        876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
        5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
        27086, 29794, 32767 };
    static const int8_t index_step[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };
    int16_t block[AU_CHANNELS_MAX][64];
    size_t align = 36u * (size_t)channels;
    for (size_t base = 0; base + align <= len; base += align) {
        for (int c = 0; c < channels; c++) {
            const uint8_t *p = data + base + 36u * (size_t)c;
            int pred = (int16_t)au_le16(p), idx = p[2] > 88 ? 88 : p[2], k = 1;
            block[c][0] = (int16_t)pred;
            for (int i = 4; i < 36 && k < 64; i++) {
                for (int half = 0; half < 2 && k < 64; half++) {
                    int nib = half ? p[i] >> 4 : p[i] & 0x0F, step = steps[idx];
                    int delta = (((nib & 7) * 2 + 1) * step) >> 3;
                    pred += (nib & 8) ? -delta : delta;
                    if (pred > 32767) pred = 32767; else if (pred < -32768) pred = -32768;
                    idx += index_step[nib];
                    if (idx < 0) idx = 0; else if (idx > 88) idx = 88;
                    block[c][k++] = (int16_t)pred;
                }
            }
        }
        for (int f = 0; f < 64; f++) {
            int16_t frame[AU_CHANNELS_MAX];
            for (int c = 0; c < channels; c++) frame[c] = block[c][f];
            au_emit(s, frame);
        }
    }
}

static void au_decode_pcm16(const uint8_t *data, size_t len, int channels, au_sink *s)
{
    size_t align = 2u * (size_t)channels;
    for (size_t base = 0; base + align <= len; base += align) {
        int16_t frame[AU_CHANNELS_MAX];
        for (int c = 0; c < channels; c++) frame[c] = (int16_t)au_le16(data + base + 2u * (size_t)c);
        au_emit(s, frame);
    }
}

static void au_put_wav_header(uint8_t *p, uint32_t rate, int channels, uint32_t data_bytes)
{
    uint32_t block = (uint32_t)channels * 2u;
    memcpy(p, "RIFF", 4);
    p[4] = (uint8_t)(36 + data_bytes); p[5] = (uint8_t)((36 + data_bytes) >> 8); p[6] = (uint8_t)((36 + data_bytes) >> 16); p[7] = (uint8_t)((36 + data_bytes) >> 24);
    memcpy(p + 8, "WAVEfmt ", 8);
    p[16] = 16; p[17] = p[18] = p[19] = 0;
    p[20] = 1; p[21] = 0;
    p[22] = (uint8_t)channels; p[23] = 0;
    for (int i = 0; i < 4; i++) p[24 + i] = (uint8_t)(rate >> (8 * i));
    for (int i = 0; i < 4; i++) p[28 + i] = (uint8_t)((rate * block) >> (8 * i));
    p[32] = (uint8_t)block; p[33] = 0;
    p[34] = 16; p[35] = 0;
    memcpy(p + 36, "data", 4);
    for (int i = 0; i < 4; i++) p[40 + i] = (uint8_t)(data_bytes >> (8 * i));
}

static void au_base64(sh_text_buf *out, const uint8_t *p, size_t n)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char chunk[4096];
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16;
        if (i + 1 < n) v |= (uint32_t)p[i + 1] << 8;
        if (i + 2 < n) v |= p[i + 2];
        chunk[k++] = tbl[(v >> 18) & 63];
        chunk[k++] = tbl[(v >> 12) & 63];
        chunk[k++] = i + 1 < n ? tbl[(v >> 6) & 63] : '=';
        chunk[k++] = i + 2 < n ? tbl[v & 63] : '=';
        if (k + 4 > sizeof chunk) { sh_text_append(out, chunk, k); k = 0; }
    }
    if (k) sh_text_append(out, chunk, k);
}

/* The WAV the page can afford: stereo when it fits, else mono, else mono at 1/2 .. 1/6 the rate (never below
 * AU_MIN_OUT_RATE), else mono at the lowest such rate holding only the opening seconds. */
static void au_plan_wav(uint64_t frames, uint32_t rate, int channels, int *out_ch, int *factor, uint64_t *out_frames)
{
    const uint64_t room = (AU_WAV_MAX - 44u) / 2u;   /* 16-bit samples that fit */
    int best = 1;
    if (channels >= 2 && frames * 2u <= room) { *out_ch = 2; *factor = 1; *out_frames = frames; return; }
    *out_ch = 1;
    for (int f = 1; f <= 6; f++) {
        if (rate / (uint32_t)f < AU_MIN_OUT_RATE && f > 1) break;
        best = f;
        if (frames / (uint64_t)f <= room) { *factor = f; *out_frames = frames / (uint64_t)f; return; }
    }
    *factor = best;
    *out_frames = room;
}

/* Non-RIFF DIDX blob metadata (e.g. Wwise Convolution Reverb impulse responses or FX plugin state). */
static void au_write_plugin_data(sh_text_buf *out, const uint8_t *bytes, size_t len)
{
    char hex[64] = {0}, summary[192] = {0};
    size_t hlen = len < 16 ? len : 16;
    size_t pos = 0;
    int is_ir = 0;
    float hf[4] = { 0, 0, 0, 0 };
    for (size_t i = 0; i < hlen && pos + 3 < sizeof hex; i++) {
        if (i) hex[pos++] = ' ';
        _snprintf_s(hex + pos, sizeof hex - pos, _TRUNCATE, "%02x", bytes[i]);
        pos += 2;
    }
    if (len >= 16 && (len % 4u) == 0) {
        int all_finite = 1;
        for (int i = 0; i < 4; i++) {
            hf[i] = au_f32(au_le32(bytes + (size_t)i * 4u));
            if (!isfinite(hf[i]) || fabsf(hf[i]) > 1e7f) { all_finite = 0; break; }
        }
        if (all_finite && hf[1] >= 20.0f && hf[1] <= 24000.0f && hf[2] > hf[1] && hf[2] <= 48000.0f) {
            is_ir = 1;
            _snprintf_s(summary, sizeof summary, _TRUNCATE,
                        "Reverb impulse response (%zu bytes, %.0f-%.0f Hz band, %zu floats)",
                        len, (double)hf[1], (double)hf[2], len / 4u);
        }
    }
    if (!is_ir) {
        _snprintf_s(summary, sizeof summary, _TRUNCATE, "Non-RIFF plugin data (%zu bytes, header %s)",
                    len, hex[0] ? hex : "empty");
    }
    sh_asset_json_key(out, "pluginData", 1);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "kind", 0);          sh_asset_json_string(out, "plugin_data");
    sh_asset_json_key(out, "subtype", 1);       sh_asset_json_string(out, is_ir ? "impulse_response" : "plugin_blob");
    sh_asset_json_key(out, "bytes", 1);         au_uint(out, len);
    sh_asset_json_key(out, "headerHex", 1);     sh_asset_json_string(out, hex);
    sh_asset_json_key(out, "headerSummary", 1); sh_asset_json_string(out, summary);
    if (is_ir) {
        sh_asset_json_key(out, "headerFloats", 1);
        sh_text_append(out, "[", 1);
        for (int i = 0; i < 4; i++) { if (i) sh_text_append(out, ",", 1); au_num(out, hf[i], 4); }
        sh_text_append(out, "]", 1);
    }
    sh_text_append(out, "}", 1);
}

/* Wwise Vorbis (0xFFFF) header metadata parsed from either an embedded fmt+0x18 block (fmt_len >= 0x42,
 * Wwise v112+) or a standalone "vorb" chunk (0x28, 0x2A, 0x2C, 0x32, 0x34 bytes). */
typedef struct au_vorbis_info {
    int      valid;
    uint32_t sample_count;
    uint32_t mod_signal;
    uint32_t setup_off;
    uint32_t audio_off;
    uint32_t uid;
    uint32_t blocksize0;
    uint32_t blocksize1;
    int      has_granule;
    int      has_first_granule;
    uint32_t first_granule;
    int      embedded;
} au_vorbis_info;

static void au_parse_vorbis(const uint8_t *fmt, size_t fmt_len, const uint8_t *vorb, size_t vorb_len,
                            const uint8_t *data, size_t data_len, au_vorbis_info *vi)
{
    const uint8_t *v = NULL;
    size_t vlen = 0;
    uint8_t bs0 = 0, bs1 = 0;
    memset(vi, 0, sizeof *vi);
    if (vorb && vorb_len >= 0x28) {
        v = vorb; vlen = vorb_len; vi->embedded = 0;
    } else if (fmt && fmt_len >= 0x42) {
        v = fmt + 0x18; vlen = fmt_len - 0x18; vi->embedded = 1;
    } else {
        return;
    }
    vi->valid = 1;
    vi->sample_count = au_le32(v + 0x00);
    if (vi->embedded || vlen == 0x2A) {
        vi->mod_signal = au_le32(v + 0x04);
        vi->setup_off  = au_le32(v + 0x10);
        vi->audio_off  = au_le32(v + 0x14);
        vi->uid        = au_le32(v + 0x24);
        bs0 = v[0x28];
        bs1 = v[0x29];
        vi->has_granule = 0;
    } else {
        vi->setup_off  = au_le32(v + 0x18);
        vi->audio_off  = au_le32(v + 0x1C);
        vi->has_granule = 1;
        if (vlen >= 0x32) {
            vi->uid = au_le32(v + 0x28);
            bs0 = v[0x2C];
            bs1 = v[0x2D];
        }
        if (data && data_len >= 6u && (size_t)vi->audio_off <= data_len - 6u) {
            vi->has_first_granule = 1;
            vi->first_granule = au_le32(data + (size_t)vi->audio_off + 2u);
        }
    }
    if (bs0 >= 6 && bs0 <= 13) vi->blocksize0 = 1u << bs0;
    if (bs1 >= 6 && bs1 <= 13) vi->blocksize1 = 1u << bs1;
}

static void au_write_vorbis_json(sh_text_buf *out, const au_vorbis_info *vi)
{
    sh_asset_json_key(out, "vorbis", 1);
    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "sampleCount", 0); au_uint(out, vi->sample_count);
    sh_asset_json_key(out, "setupOffset", 1); au_uint(out, vi->setup_off);
    sh_asset_json_key(out, "audioOffset", 1); au_uint(out, vi->audio_off);
    sh_asset_json_key(out, "blocksize0", 1);  au_uint(out, vi->blocksize0);
    sh_asset_json_key(out, "blocksize1", 1);  au_uint(out, vi->blocksize1);
    sh_asset_json_key(out, "uid", 1);         au_uint(out, vi->uid);
    sh_asset_json_key(out, "hasGranule", 1);  au_bool(out, vi->has_granule);
    sh_asset_json_key(out, "embedded", 1);    au_bool(out, vi->embedded);
    if (vi->has_first_granule) {
        sh_asset_json_key(out, "firstGranule", 1); au_uint(out, vi->first_granule);
    }
    sh_text_append(out, "}", 1);
}

static int audio_waveform(const sh_asset_request *req, sh_text_buf *out, char *why, size_t why_cap)
{
    au_job job;
    long long variant = 0, buckets = AU_BUCKETS_DEFAULT, direct_wem = -1;
    char want_locale[64] = {0};
    int has_direct_wem = 0;
    const au_variant *v = NULL;
    const au_media *m = NULL;
    uint32_t wem_id = 0;
    uint8_t stream_kind = 0;
    int partial = 0, ok = 0, is_riff = 0;
    HANDLE h;
    uint8_t *bytes = NULL;
    const uint8_t *fmt = NULL, *data = NULL, *vorb = NULL;
    size_t fmt_len = 0, data_len = 0, vorb_len = 0;
    uint16_t codec = 0, channels = 0, align = 0, bits = 0;
    uint32_t rate = 0, mask = 0;
    au_vorbis_info vi;
    au_sink s;
    const char *why_not = NULL;

    sh_asset_arg_int(req, "variant", 0, AU_VARIANTS_MAX - 1, &variant);
    sh_asset_arg_int(req, "buckets", AU_BUCKETS_MIN, AU_BUCKETS_MAX, &buckets);
    sh_asset_arg_string(req, "locale", want_locale, sizeof want_locale);
    has_direct_wem = !req->bank && sh_asset_arg_int(req, "wemId", 1, 0xFFFFFFFFll, &direct_wem);
    memset(&job, 0, sizeof job);
    memset(&vi, 0, sizeof vi);
    if (has_direct_wem) {
        job.x = au_acquire(why, why_cap);
        if (!job.x) return 0;
        wem_id = (uint32_t)direct_wem;
        m = au_locate_id(job.x, wem_id, 0, want_locale[0] ? want_locale : NULL, &partial);
        if (!m && want_locale[0]) m = au_locate_id(job.x, wem_id, 0, NULL, &partial);
        if (!m) { au_end(&job); return sh_asset_fail(why, why_cap, "This sound's audio is not in the game's sound files."); }
        stream_kind = m->packed ? 2 : 0;
    } else {
        if (!au_begin(req, &job, why, why_cap)) return 0;
        if (!job.r->found) { au_end(&job); return sh_asset_fail(why, why_cap, "This sound names no event in the game's sound banks."); }
        if (!job.r->count) { au_end(&job); return sh_asset_fail(why, why_cap, "This sound's event plays no recorded audio."); }
        if (variant >= job.r->count) { au_end(&job); return sh_asset_fail(why, why_cap, "That variant is not part of this sound."); }
        v = &job.r->v[variant];
        m = au_locate_locale(job.x, v, want_locale[0] ? want_locale : NULL, &partial, &wem_id);
        if (!m) { au_end(&job); return sh_asset_fail(why, why_cap, "This sound's audio is not in the game's sound files."); }
        stream_kind = v->src.stream;
    }
    if (m->size > AU_MEDIA_MAX) { au_end(&job); return sh_asset_fail(why, why_cap, "This sound is too long to draw here."); }
    bytes = (uint8_t *)malloc(m->size);
    if (!bytes) { au_end(&job); return sh_asset_fail(why, why_cap, AU_WHY_NO_MEMORY); }
    h = au_open(job.x->files[m->file].path);
    ok = h != INVALID_HANDLE_VALUE && au_read_at(h, m->off, bytes, m->size);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!ok) { free(bytes); au_end(&job); return sh_asset_fail(why, why_cap, "This sound could not be read from the game's files."); }

    /* RIFF/WAVE: fmt, vorb and data, word-aligned chunks; a prefetch head may stop inside data. */
    is_riff = (m->size >= 12 && !memcmp(bytes, "RIFF", 4) && !memcmp(bytes + 8, "WAVE", 4));
    if (is_riff) {
        size_t at = 12;
        while (at + 8 <= m->size) {
            uint32_t len = au_le32(bytes + at + 4);
            size_t avail = m->size - at - 8;
            if (!memcmp(bytes + at, "fmt ", 4) && !fmt && len <= avail) { fmt = bytes + at + 8; fmt_len = len; }
            else if (!memcmp(bytes + at, "vorb", 4) && !vorb && len <= avail) { vorb = bytes + at + 8; vorb_len = len; }
            else if (!memcmp(bytes + at, "data", 4) && !data) { data = bytes + at + 8; data_len = len <= avail ? len : avail; if (len > avail) partial = 1; break; }
            if (len > avail) break;
            at += 8 + (size_t)len + (len & 1u);
        }
    }
    if (fmt && fmt_len >= 16) {
        codec = au_le16(fmt); channels = au_le16(fmt + 2); rate = au_le32(fmt + 4);
        align = au_le16(fmt + 12); bits = au_le16(fmt + 14);
        if (fmt_len >= 24 && au_le16(fmt + 16) >= 6) mask = au_le32(fmt + 20);
        if (codec == 0xFFFF) au_parse_vorbis(fmt, fmt_len, vorb, vorb_len, data, data_len, &vi);
    }
    memset(&s, 0, sizeof s);
    if (!is_riff) why_not = "This bank entry holds audio plugin or reverb impulse data, not a playable sound recording.";
    else if (!fmt || !data) why_not = "This sound's audio could not be read.";
    else if (channels < 1 || channels > AU_CHANNELS_MAX || rate < 1000 || rate > 192000) why_not = "This sound uses a channel layout the Workbench cannot draw.";
    else if (codec == 0x0002 && (align != 36u * channels || bits != 4)) why_not = "This sound's audio could not be read.";
    else if (codec == 0x0001 && (bits != 16 || align != 2u * channels)) why_not = "This sound uses a format the Workbench cannot draw yet.";
    else if (codec == 0xFFFF) why_not = "This sound uses Wwise Vorbis audio; its header metadata was read, but Vorbis waveform decoding is not built in yet.";
    else if (codec != 0x0002 && codec != 0x0001) why_not = "This sound uses a format the Workbench cannot draw yet.";

    sh_text_append(out, "{", 1);
    sh_asset_json_key(out, "variant", 0);      au_int(out, variant);
    sh_asset_json_key(out, "variantTotal", 1); au_int(out, job.r ? job.r->total : 1);
    if (job.r) au_event_json(out, job.x, job.event, job.r);
    sh_asset_json_key(out, "wemId", 1);        au_uint(out, wem_id);
    sh_asset_json_key(out, "container", 1);    sh_asset_json_string(out, job.x->files[m->file].leaf);
    sh_asset_json_key(out, "locale", 1);
    sh_asset_json_string(out, job.x->files[m->file].locale[0] ? job.x->files[m->file].locale : NULL);
    sh_asset_json_key(out, "stream", 1);       sh_asset_json_string(out, au_stream_word(stream_kind));
    sh_asset_json_key(out, "bytes", 1);        au_uint(out, m->size);
    sh_asset_json_key(out, "kind", 1);         sh_asset_json_string(out, is_riff ? "audio" : "plugin_data");
    sh_asset_json_key(out, "codec", 1);
    sh_asset_json_string(out, !is_riff ? "Plugin / IR data"
        : codec == 0x0002 ? "Wwise IMA ADPCM" : codec == 0x0001 ? "PCM" : codec == 0xFFFF ? "Wwise Vorbis" : "Unknown");
    sh_asset_json_key(out, "partial", 1);      au_bool(out, partial);
    if (why_not) {
        sh_asset_json_key(out, "decoded", 1);  au_bool(out, 0);
        if (!is_riff) {
            au_write_plugin_data(out, bytes, m->size);
        } else if (codec == 0xFFFF && rate >= 1000 && rate <= 192000 && channels >= 1 && channels <= AU_CHANNELS_MAX) {
            sh_asset_json_key(out, "sampleRate", 1); au_uint(out, rate);
            sh_asset_json_key(out, "channels", 1);   au_uint(out, channels);
            if (vi.valid && vi.sample_count > 0) {
                sh_asset_json_key(out, "frames", 1);   au_uint(out, vi.sample_count);
                sh_asset_json_key(out, "duration", 1); au_num(out, (double)vi.sample_count / (double)rate, 4);
            }
            if (vi.valid) au_write_vorbis_json(out, &vi);
        }
        sh_asset_json_key(out, "why", 1);      sh_asset_json_string(out, why_not);
        sh_text_append(out, "}", 1);
        free(bytes); au_end(&job);
        return 1;
    }

    s.channels = channels;
    s.frames = codec == 0x0002 ? (uint64_t)(data_len / align) * 64u : (uint64_t)(data_len / align);
    s.buckets = (int)buckets;
    s.pmin = (float *)malloc(sizeof(float) * (size_t)buckets);
    s.pmax = (float *)malloc(sizeof(float) * (size_t)buckets);
    au_plan_wav(s.frames, rate, channels, &s.out_ch, &s.factor, &s.out_frames);
    if (s.out_frames > s.frames / (uint64_t)s.factor) s.out_frames = s.frames / (uint64_t)s.factor;
    s.wav_cap = 44u + (size_t)s.out_frames * (size_t)s.out_ch * 2u;
    s.wav = (uint8_t *)malloc(s.wav_cap);
    if (!s.pmin || !s.pmax || !s.wav || !s.frames) {
        free(s.pmin); free(s.pmax); free(s.wav); free(bytes); au_end(&job);
        return sh_asset_fail(why, why_cap, s.frames ? AU_WHY_NO_MEMORY : "This sound's audio is empty.");
    }
    for (int i = 0; i < s.buckets; i++) { s.pmin[i] = 1.0f; s.pmax[i] = -1.0f; }
    s.wav_len = 44;
    au_mix_weights(mask, channels, s.out_ch, s.wl, s.wr);
    if (codec == 0x0002) au_decode_ima(data, data_len, channels, &s);
    else au_decode_pcm16(data, data_len, channels, &s);
    for (int i = 0; i < s.buckets; i++) if (s.pmin[i] > s.pmax[i]) s.pmin[i] = s.pmax[i] = 0.0f;   /* no frame fell here */
    au_put_wav_header(s.wav, rate / (uint32_t)s.factor, s.out_ch, (uint32_t)(s.wav_len - 44));

    sh_asset_json_key(out, "decoded", 1);    au_bool(out, 1);
    sh_asset_json_key(out, "sampleRate", 1); au_uint(out, rate);
    sh_asset_json_key(out, "channels", 1);   au_uint(out, channels);
    sh_asset_json_key(out, "frames", 1);     au_uint(out, s.frames);
    sh_asset_json_key(out, "duration", 1);   au_num(out, (double)s.frames / rate, 4);
    sh_asset_json_key(out, "peaks", 1);
    sh_text_append_str(out, "{\"count\":"); au_int(out, s.buckets);
    sh_text_append_str(out, ",\"min\":[");
    for (int i = 0; i < s.buckets; i++) { if (i) sh_text_append(out, ",", 1); au_num(out, s.pmin[i], 3); }
    sh_text_append_str(out, "],\"max\":[");
    for (int i = 0; i < s.buckets; i++) { if (i) sh_text_append(out, ",", 1); au_num(out, s.pmax[i], 3); }
    sh_text_append_str(out, "]}");
    sh_asset_json_key(out, "wavRate", 1);     au_uint(out, rate / (uint32_t)s.factor);
    sh_asset_json_key(out, "wavChannels", 1); au_int(out, s.out_ch);
    sh_asset_json_key(out, "wavSeconds", 1);  au_num(out, (double)s.written * s.factor / rate, 4);
    sh_asset_json_key(out, "wavBytes", 1);    au_uint(out, s.wav_len);
    sh_asset_json_key(out, "wav", 1);
    sh_text_append_str(out, "\"data:audio/wav;base64,");
    au_base64(out, s.wav, s.wav_len);
    sh_text_append_str(out, "\"}");
    free(s.pmin); free(s.pmax); free(s.wav); free(bytes);
    au_end(&job);
    return 1;
}

/* ---- export (asset_export.c) ---- */

void sh_asset_audio_export_free(sh_export_sound *s)
{
    au_job *job = s ? (au_job *)s->priv : NULL;
    if (job) { au_end(job); free(job); }
    if (s) memset(s, 0, sizeof *s);
}

/* The sound's event as the catalog names it and every media file it can play, in the order the page lists them. */
int sh_asset_audio_export(int kind, const char *name, sh_export_sound *out, char *why, size_t why_cap)
{
    sh_asset_request req;
    memset(out, 0, sizeof *out);
    memset(&req, 0, sizeof req);
    req.kind = kind; req.name = name;
    au_job *job = (au_job *)calloc(1, sizeof *job);
    if (!job) return sh_asset_fail(why, why_cap, AU_WHY_NO_MEMORY);
    if (!au_begin(&req, job, why, why_cap)) { free(job); return 0; }
    out->priv = job;
    if (!job->r->found) { sh_asset_audio_export_free(out); return sh_asset_fail(why, why_cap, "This sound names no event in the game's sound banks."); }
    if (!job->r->count) { sh_asset_audio_export_free(out); return sh_asset_fail(why, why_cap, "This sound's event plays no recorded audio."); }
    const au_event *cat = au_catalog(job->x, job->r->event_id);
    strncpy_s(out->event, sizeof out->event, cat && cat->name[0] ? cat->name : job->event, _TRUNCATE);
    out->event_id = job->r->event_id;
    out->variants = job->r->count < SH_EXPORT_SOUND_VARIANTS ? job->r->count : SH_EXPORT_SOUND_VARIANTS;
    for (int i = 0; i < out->variants; i++) out->wem[i] = job->r->v[i].src.wem;
    return 1;
}

/* One variant's media: the stored .wem bytes, or a PCM16 WAV of every channel at the source rate. */
int sh_asset_audio_export_media(const sh_export_sound *s, int variant, int want_wav, unsigned char **bytes_out,
                                size_t *len_out, char *why, size_t why_cap)
{
    au_job *job = s ? (au_job *)s->priv : NULL;
    int partial = 0, ok;
    *bytes_out = NULL; *len_out = 0;
    if (!job || variant < 0 || variant >= job->r->count) return sh_asset_fail(why, why_cap, "That variant is not part of this sound.");
    const au_media *m = au_locate(job->x, &job->r->v[variant].src, &partial);
    if (!m) return sh_asset_fail(why, why_cap, "This sound's audio is not in the game's sound files.");
    if (m->size > AU_MEDIA_MAX) return sh_asset_fail(why, why_cap, "This sound is too long to export here.");
    uint8_t *bytes = (uint8_t *)malloc(m->size ? m->size : 1);
    if (!bytes) return sh_asset_fail(why, why_cap, AU_WHY_NO_MEMORY);
    HANDLE h = au_open(job->x->files[m->file].path);
    ok = h != INVALID_HANDLE_VALUE && au_read_at(h, m->off, bytes, m->size);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!ok) { free(bytes); return sh_asset_fail(why, why_cap, "This sound could not be read from the game's files."); }
    if (partial) { free(bytes); return sh_asset_fail(why, why_cap, "Only the opening of this sound is in the game's files; its stream is missing."); }
    if (!want_wav) { *bytes_out = bytes; *len_out = m->size; return 1; }

    const uint8_t *fmt = NULL, *data = NULL;
    size_t fmt_len = 0, data_len = 0;
    if (m->size >= 12 && !memcmp(bytes, "RIFF", 4) && !memcmp(bytes + 8, "WAVE", 4)) {
        size_t at = 12;
        while (at + 8 <= m->size) {
            uint32_t len = au_le32(bytes + at + 4);
            size_t avail = m->size - at - 8;
            if (!memcmp(bytes + at, "fmt ", 4) && !fmt && len <= avail) { fmt = bytes + at + 8; fmt_len = len; }
            else if (!memcmp(bytes + at, "data", 4) && !data) { data = bytes + at + 8; data_len = len <= avail ? len : avail; break; }
            if (len > avail) break;
            at += 8 + (size_t)len + (len & 1u);
        }
    }
    uint16_t codec = 0, channels = 0, align = 0, bits = 0;
    uint32_t rate = 0;
    if (fmt && fmt_len >= 16) {
        codec = au_le16(fmt); channels = au_le16(fmt + 2); rate = au_le32(fmt + 4);
        align = au_le16(fmt + 12); bits = au_le16(fmt + 14);
    }
    const char *why_not = NULL;
    if (!fmt || !data) why_not = "This sound's audio could not be read.";
    else if (channels < 1 || channels > AU_CHANNELS_MAX || rate < 1000 || rate > 192000) why_not = "This sound uses a channel layout the exporter cannot decode.";
    else if (codec == 0x0002 && (align != 36u * channels || bits != 4)) why_not = "This sound's audio could not be read.";
    else if (codec == 0x0001 && (bits != 16 || align != 2u * channels)) why_not = "This sound uses a format the exporter cannot decode yet.";
    else if (codec != 0x0002 && codec != 0x0001) why_not = "This sound uses a format the exporter cannot decode yet.";
    if (why_not) { free(bytes); return sh_asset_fail(why, why_cap, "%s", why_not); }

    au_sink sk;
    float lo = 0.0f, hi = 0.0f;
    memset(&sk, 0, sizeof sk);
    sk.whole = 1;
    sk.channels = channels;
    sk.frames = codec == 0x0002 ? (uint64_t)(data_len / align) * 64u : (uint64_t)(data_len / align);
    sk.buckets = 1; sk.pmin = &lo; sk.pmax = &hi;
    sk.out_ch = channels; sk.factor = 1; sk.out_frames = sk.frames;
    if (!sk.frames) { free(bytes); return sh_asset_fail(why, why_cap, "This sound's audio is empty."); }
    uint64_t data_bytes = sk.frames * channels * 2u;
    if (data_bytes > 0xFFFFFFFFull - 44u || data_bytes > (uint64_t)SH_ASSETS_READ_MAX * 8u) {
        free(bytes); return sh_asset_fail(why, why_cap, "This sound is too long to export as one WAV file.");
    }
    sk.wav_cap = 44u + (size_t)data_bytes;
    sk.wav = (uint8_t *)malloc(sk.wav_cap);
    if (!sk.wav) { free(bytes); return sh_asset_fail(why, why_cap, AU_WHY_NO_MEMORY); }
    sk.wav_len = 44;
    if (codec == 0x0002) au_decode_ima(data, data_len, channels, &sk);
    else au_decode_pcm16(data, data_len, channels, &sk);
    au_put_wav_header(sk.wav, rate, channels, (uint32_t)(sk.wav_len - 44));
    free(bytes);
    *bytes_out = sk.wav; *len_out = sk.wav_len;
    return 1;
}

static const sh_asset_action g_audio_actions[] = {
    { "info",     audio_info },
    { "waveform", audio_waveform },
    { NULL, NULL }
};

const sh_asset_stage sh_asset_stage_audio = { "audio", g_audio_actions };
