/* Asset Workbench export (asset_export.h): the writers. Every decoder it uses lives in a stage file; this file
 * names the output, frames glTF / OBJ / WAV / PNG / decl files and writes them under the folder or file the
 * player chose. It never writes anywhere else: the chosen root must be an absolute path with no "." or ".."
 * segment, and every relative part comes from sh_asset_export_safe_relpath. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asset_export.h"
#include "asset_glb_storage.h"
#include "asset_inspect.h"
#include "imgpreview.h"

#define EXPORT_IMAGE_READ_MAX  (256u * 1024u * 1024u)   /* one .bimage, every mip of an 8K BC7 included */
#define EXPORT_RAW_READ_MAX    (1024u * 1024u * 1024u)  /* one archive record exported as stored */
#define EXPORT_DECL_READ_MAX   (16u * 1024u * 1024u)
#define EXPORT_VT_EDGE         16384u
#define EXPORT_PATH_MAX        1024
#define EXPORT_NAME_MAX        768
#define EXPORT_CHANNELS_MAX    8

/* ===================================================================================== small helpers */

static volatile LONG_PTR g_vt;   /* sh_export_vt_fn */

void sh_asset_export_set_vt_reader(sh_export_vt_fn fn)
{
    InterlockedExchangePointer((PVOID volatile *)&g_vt, (PVOID)fn);
}

static sh_export_vt_fn vt_reader(void)
{
    return (sh_export_vt_fn)InterlockedCompareExchangePointer((PVOID volatile *)&g_vt, NULL, NULL);
}

typedef struct xbuf { unsigned char *p; size_t n, cap; int oom; } xbuf;

static void xb_put(xbuf *b, const void *s, size_t n)
{
    if (b->oom || !n) return;
    if (n > SIZE_MAX - b->n) { b->oom = 1; return; }
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->n + n) { if (cap > ((size_t)-1) / 2) { b->oom = 1; return; } cap *= 2; }
        unsigned char *p = (unsigned char *)realloc(b->p, cap);
        if (!p) { b->oom = 1; return; }
        b->p = p; b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
}

static void xb_pad(xbuf *b, unsigned align, unsigned char v)
{
    while (!b->oom && b->n % align) xb_put(b, &v, 1);
}

static void tb_printf(sh_text_buf *t, const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf_s(line, sizeof line, _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) n = (int)strlen(line);
    sh_text_append(t, line, (size_t)n);
}

/* A float as the shortest text that reads back exactly; never nan or inf. */
static void tb_float(sh_text_buf *t, float f)
{
    if (!isfinite(f)) f = 0.0f;
    tb_printf(t, "%.9g", (double)f);
}

static int ends_with_i(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && _stricmp(s + n - m, suffix) == 0;
}

static const char *leaf_of(const char *name)
{
    const char *l = name;
    for (const char *p = name; *p; p++) if (*p == '/' || *p == '\\') l = p + 1;
    return l;
}

static int base_kind(int kind) { return kind & SH_ASSET_KIND_MASK; }
static int kind_flags(int kind) { return kind & (SH_ASSET_FLAG_SNAPMAP | SH_ASSET_FLAG_CAMPAIGN); }

/* ===================================================================================== asset classes */

enum { CL_MODEL, CL_IMAGE, CL_SOUND, CL_MEDIA, CL_VIDEO, CL_DECL };

static int class_of(int kind)
{
    switch (base_kind(kind)) {
    case SH_ASSET_MODEL: case SH_ASSET_MODULE: case SH_ASSET_BMODEL: case SH_ASSET_CLIPMODEL:
    case SH_ASSET_PARTMESH: case SH_ASSET_SKELETON: case SH_IMGPREVIEW_BASEMODEL_KIND:
        return CL_MODEL;
    case SH_ASSET_MATERIAL: case SH_ASSET_VTONLY: case SH_ASSET_IMAGE: case SH_ASSET_DECALATLAS:
    case SH_ASSET_LIGHT: case SH_ASSET_LIGHTATLAS:
        return CL_IMAGE;
    case SH_ASSET_SOUND: case SH_ASSET_SNDBANK:
        return CL_SOUND;
    case SH_ASSET_ICON: case SH_ASSET_FONT: case SH_ASSET_SWF:
        return CL_MEDIA;
    case SH_ASSET_VIDEO:
        return CL_VIDEO;
    default:
        return CL_DECL;
    }
}

/* ===================================================================================== names */

/* Extensions a converted export replaces; any other suffix stays part of the name. */
static const char *const KNOWN_EXT[] = {
    ".tga", ".png", ".dds", ".jpg", ".bimage", ".lwo", ".bmodel", ".md6", ".md6mesh", ".md6skl", ".md6anim",
    ".cm", ".swf", ".bswf", ".bik", ".wem", ".decl", NULL
};

static const char *known_ext(const char *name)
{
    const char *leaf = leaf_of(name), *dot = strrchr(leaf, '.');
    if (!dot) return NULL;
    for (int i = 0; KNOWN_EXT[i]; i++) if (_stricmp(dot, KNOWN_EXT[i]) == 0) return dot;
    return NULL;
}

/* The converted name: the canonical name with its file extension replaced by `ext`, unless another row of the same
 * kind shares that stem (models/a.lwo beside models/a.bmodel), when the whole name keeps its extension and gains
 * `ext`. Single and folder exports therefore name a given asset the same way. */
static void converted_name(int kind, const char *name, const char *ext, char *out, size_t cap)
{
    const char *dot = known_ext(name);
    int whole = !dot;
    if (dot) {
        char cand[EXPORT_NAME_MAX];
        size_t stem = (size_t)(dot - name);
        sh_imgpreview_record rec;
        for (int i = -1; KNOWN_EXT[i < 0 ? 0 : i] && !whole; i++) {
            const char *e = i < 0 ? "" : KNOWN_EXT[i];
            if (i >= 0 && _stricmp(e, dot) == 0) continue;
            _snprintf_s(cand, sizeof cand, _TRUNCATE, "%.*s%s", (int)stem, name, e);
            if (sh_imgpreview_lookup(base_kind(kind), cand, &rec) &&
                _stricmp(rec.name, name) != 0)
                whole = 1;
        }
        if (!whole) { _snprintf_s(out, cap, _TRUNCATE, "%.*s%s", (int)stem, name, ext); return; }
    }
    _snprintf_s(out, cap, _TRUNCATE, "%s%s", name, ext);
}

/* The extension a raw export carries: the stored resource's own, by its type. */
static const char *raw_ext(const sh_imgpreview_record *rec)
{
    const char *t = rec->type ? rec->type : "";
    if (!strcmp(t, "image") || !strcmp(t, "lightatlas") || !strcmp(t, "decalatlas")) return ".bimage";
    if (!strcmp(t, "cm")) return ".cm";
    if (!strcmp(t, "baseModel")) return ".md6mesh";
    if (!strcmp(t, "skeleton")) return ".md6skl";
    if (!strcmp(t, "anim")) return ".md6anim";
    if (!strcmp(t, "file")) return ".bswf";
    if (!strcmp(t, "model") || !strcmp(t, "discreteAnimation") || !strcmp(t, "staticParticleModel"))
        return ends_with_i(rec->name, ".bmodel") ? ".bmodel" : ".lwo";
    return ".decl";
}

static void raw_name(const sh_imgpreview_record *rec, char *out, size_t cap)
{
    const char *ext = raw_ext(rec);
    size_t n = strlen(rec->name);
    if (!strcmp(ext, ".bswf") && ends_with_i(rec->name, ".swf")) { _snprintf_s(out, cap, _TRUNCATE, "%.*s.bswf", (int)(n - 4), rec->name); return; }
    if (ends_with_i(rec->name, ext)) { strncpy_s(out, cap, rec->name, _TRUNCATE); return; }
    if ((!strcmp(ext, ".lwo") || !strcmp(ext, ".bmodel")) && known_ext(rec->name)) { strncpy_s(out, cap, rec->name, _TRUNCATE); return; }
    _snprintf_s(out, cap, _TRUNCATE, "%s%s", rec->name, ext);
}

/* A sound file's name: <event>.<ext> for a single-variant event, <event>_NN_<wemid>.<ext> otherwise. */
static void sound_name(const sh_export_sound *s, int variant, int numbered, const char *ext, char *out, size_t cap)
{
    if (!numbered) _snprintf_s(out, cap, _TRUNCATE, "%s%s", s->event, ext);
    else _snprintf_s(out, cap, _TRUNCATE, "%s_%02d_%u%s", s->event, variant + 1, s->wem[variant], ext);
}

/* ===================================================================================== paths */

static int is_sep(char c) { return c == '/' || c == '\\'; }

static int reserved_device(const char *seg, size_t base)
{
    static const char *const R[] = { "CON", "PRN", "AUX", "NUL", NULL };
    char b[8];
    if (base == 3) {
        memcpy(b, seg, 3); b[3] = 0;
        for (int i = 0; R[i]; i++) if (_stricmp(b, R[i]) == 0) return 1;
    }
    if (base == 4 && seg[3] >= '1' && seg[3] <= '9' && (_strnicmp(seg, "COM", 3) == 0 || _strnicmp(seg, "LPT", 3) == 0)) return 1;
    return 0;
}

int sh_asset_export_safe_relpath(const char *name, char *out, size_t cap)
{
    size_t w = 0;
    const char *p = name;
    if (!name || !out || cap < 2) return 0;
    out[0] = 0;
    if (((p[0] | 32) >= 'a' && (p[0] | 32) <= 'z') && p[1] == ':') p += 2;
    while (*p) {
        while (is_sep(*p)) p++;
        if (!*p) break;
        const char *s = p;
        while (*p && !is_sep(*p)) p++;
        size_t n = (size_t)(p - s);
        if ((n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) continue;
        char seg[260];
        size_t m = 0;
        for (size_t i = 0; i < n && m + 2 < sizeof seg; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c < 0x20 || c == 0x7F || strchr(":*?\"<>|", c)) c = '_';
            seg[m++] = (char)c;
        }
        seg[m] = 0;
        for (size_t k = m; k > 0 && (seg[k - 1] == '.' || seg[k - 1] == ' '); k--) seg[k - 1] = '_';
        const char *dot = strchr(seg, '.');
        size_t base = dot ? (size_t)(dot - seg) : m;
        if (reserved_device(seg, base)) { memmove(seg + base + 1, seg + base, m - base + 1); seg[base] = '_'; m++; }
        if (w + (w ? 1 : 0) + m + 1 > cap) return 0;
        if (w) out[w++] = '\\';
        memcpy(out + w, seg, m);
        w += m;
        out[w] = 0;
    }
    return w > 0;
}

static int to_wide(const char *s, wchar_t *out, size_t cap)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, out, (int)cap);
    return n > 0;
}

static void to_utf8(const wchar_t *s, char *out, size_t cap)
{
    if (!wcsncmp(s, L"\\\\?\\UNC\\", 8)) { out[0] = out[1] = '\\'; if (!WideCharToMultiByte(CP_UTF8, 0, s + 8, -1, out + 2, (int)cap - 2, NULL, NULL)) out[0] = 0; return; }
    if (!wcsncmp(s, L"\\\\?\\", 4)) s += 4;
    if (!WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)cap, NULL, NULL)) out[0] = 0;
}

/* The chosen root: an absolute drive or UNC path, separators normalised, no "." or ".." segment, no trailing
 * separator. Returns 1. */
static int root_path(const char *utf8, wchar_t *out, size_t cap)
{
    if (!utf8 || !utf8[0] || !to_wide(utf8, out, cap)) return 0;
    for (wchar_t *c = out; *c; c++) if (*c == L'/') *c = L'\\';
    size_t n = wcslen(out), skip;
    if (!wcsncmp(out, L"\\\\?\\", 4)) skip = 4;
    else skip = 0;
    const wchar_t *p = out + skip;
    int drive = ((p[0] | 32) >= L'a' && (p[0] | 32) <= L'z') && p[1] == L':' && p[2] == L'\\';
    int unc = !skip && p[0] == L'\\' && p[1] == L'\\' && p[2] && p[2] != L'\\' && p[2] != L'?' && p[2] != L'.';
    if (skip && !drive && _wcsnicmp(p, L"UNC\\", 4) != 0) return 0;
    if (!drive && !unc && !skip) return 0;
    /* No "." or ".." segment anywhere, and no device-namespace forms. */
    for (const wchar_t *s = p; *s; ) {
        while (*s == L'\\') s++;
        const wchar_t *e = s;
        while (*e && *e != L'\\') e++;
        size_t len = (size_t)(e - s);
        if ((len == 1 && s[0] == L'.') || (len == 2 && s[0] == L'.' && s[1] == L'.')) return 0;
        for (const wchar_t *c = s; c < e; c++) if (*c < 0x20 || wcschr(L"*?\"<>|", *c) || (*c == L':' && !(drive && c == p + 1))) return 0;
        s = e;
    }
    while (n > 3 && out[n - 1] == L'\\') out[--n] = 0;
    return 1;
}

/* root\rel as a path CreateFileW takes at any length. */
static int join_path(const wchar_t *root, const char *rel_utf8, wchar_t *out, size_t cap)
{
    wchar_t rel[EXPORT_PATH_MAX], tmp[EXPORT_PATH_MAX * 2];
    if (rel_utf8 && rel_utf8[0] && !to_wide(rel_utf8, rel, EXPORT_PATH_MAX)) return 0;
    if (rel_utf8 && rel_utf8[0]) {
        if (_snwprintf_s(tmp, sizeof tmp / sizeof tmp[0], _TRUNCATE, L"%ls%ls%ls", root,
                         root[wcslen(root) - 1] == L'\\' ? L"" : L"\\", rel) < 0) return 0;
    } else if (wcscpy_s(tmp, sizeof tmp / sizeof tmp[0], root)) return 0;
    if (!wcsncmp(tmp, L"\\\\?\\", 4) || wcslen(tmp) < 240) return wcscpy_s(out, cap, tmp) == 0;
    if (tmp[0] == L'\\') return _snwprintf_s(out, cap, _TRUNCATE, L"\\\\?\\UNC\\%ls", tmp + 2) >= 0;
    return _snwprintf_s(out, cap, _TRUNCATE, L"\\\\?\\%ls", tmp) >= 0;
}

/* Creates every folder above the file `full` names. */
static void make_parent_dirs(wchar_t *full)
{
    wchar_t *p = full;
    if (!wcsncmp(p, L"\\\\?\\UNC\\", 8)) p += 8;
    else if (!wcsncmp(p, L"\\\\?\\", 4)) p += 4;
    else if (p[0] == L'\\' && p[1] == L'\\') p += 2;
    if (p[0] && p[1] == L':') p += 3;
    else {
        /* \\server\share\: skip the server and share */
        for (int k = 0; k < 2 && *p; k++) { while (*p && *p != L'\\') p++; if (*p) p++; }
    }
    for (; *p; p++) {
        if (*p != L'\\') continue;
        *p = 0;
        CreateDirectoryW(full, NULL);
        *p = L'\\';
    }
}

static const char *win_reason(DWORD e)
{
    switch (e) {
    case ERROR_ACCESS_DENIED: return "access was denied";
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: return "the disk is full";
    case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: return "another program has the file open";
    case ERROR_PATH_NOT_FOUND: return "the folder could not be created";
    case ERROR_WRITE_PROTECT: return "the disk is write-protected";
    case ERROR_FILENAME_EXCED_RANGE: return "the path is too long";
    default: return "Windows refused the write";
    }
}

/* ===================================================================================== the export context */

typedef struct xctx {
    wchar_t root[EXPORT_PATH_MAX];   /* the chosen folder */
    sh_text_buf files;               /* the JSON array body of the files written */
    int nfiles;
    const sh_assets_progress_call *progress;
    char glb_companion[96];
    char *why;
    size_t why_cap;
} xctx;

static void export_progress(xctx *c, enum sh_export_phase phase, unsigned done, unsigned total)
{
    if (c->progress && c->progress->notify)
        c->progress->notify(c->progress->user, phase, done, total);
}

static void note_file(xctx *c, const wchar_t *full)
{
    char u[EXPORT_PATH_MAX * 3];
    to_utf8(full, u, sizeof u);
    if (c->nfiles++) sh_text_append(&c->files, ",", 1);
    sh_asset_json_string(&c->files, u);
}

/* Writes bytes to root\rel (rel already made safe). */
static int put_file(xctx *c, const char *rel, const void *bytes, size_t n)
{
    wchar_t full[EXPORT_PATH_MAX * 2];
    if (!join_path(c->root, rel, full, sizeof full / sizeof full[0]))
        return sh_asset_fail(c->why, c->why_cap, "The export path for %s is too long.", leaf_of(rel));
    make_parent_dirs(full);
    HANDLE h = CreateFileW(full, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return sh_asset_fail(c->why, c->why_cap, "Windows could not write %s: %s.", leaf_of(rel), win_reason(GetLastError()));
    const unsigned char *p = (const unsigned char *)bytes;
    size_t left = n;
    DWORD err = 0;
    while (left) {
        DWORD chunk = left > (1u << 30) ? (1u << 30) : (DWORD)left, wrote = 0;
        if (!WriteFile(h, p, chunk, &wrote, NULL) || wrote != chunk) { err = GetLastError(); if (!err) err = ERROR_DISK_FULL; break; }
        p += chunk; left -= chunk;
    }
    CloseHandle(h);
    if (err) {
        DeleteFileW(full);
        return sh_asset_fail(c->why, c->why_cap, "Windows could not write %s: %s.", leaf_of(rel), win_reason(err));
    }
    note_file(c, full);
    return 1;
}

/* rel made safe from a canonical name, then written. */
static int put_named(xctx *c, const char *name, const void *bytes, size_t n)
{
    char rel[EXPORT_PATH_MAX];
    if (!sh_asset_export_safe_relpath(name, rel, sizeof rel))
        return sh_asset_fail(c->why, c->why_cap, "The name \"%s\" cannot be written as a file.", name);
    return put_file(c, rel, bytes, n);
}

/* ===================================================================================== images */

/* An image row's face 0, mip 0 as RGBA. Images, light images and decal images are tried in the listed source
 * first, then in either. */
static int image_rgba(const char *image, int flags, unsigned char **rgba, unsigned *w, unsigned *h, char *why, size_t why_cap)
{
    static const int KINDS[] = { SH_ASSET_IMAGE, SH_ASSET_LIGHTATLAS, SH_ASSET_DECALATLAS };
    unsigned char *b = NULL;
    size_t n = 0;
    int got = SH_IMGPREVIEW_READ_MISSING, passes = flags ? 2 : 1;
    for (int pass = 0; pass < passes && got != SH_IMGPREVIEW_READ_OK; pass++)
        for (int k = 0; k < 3 && got != SH_IMGPREVIEW_READ_OK; k++) {
            int r = sh_imgpreview_read_record(KINDS[k] | (pass ? 0 : flags), image, EXPORT_IMAGE_READ_MAX, NULL, &b, &n);
            if (r == SH_IMGPREVIEW_READ_OK) got = r;
            else { free(b); b = NULL; if (r != SH_IMGPREVIEW_READ_MISSING) got = r; }
        }
    if (got == SH_IMGPREVIEW_READ_TOO_LARGE) return sh_asset_fail(why, why_cap, "The image %s is too large to export here.", image);
    if (got != SH_IMGPREVIEW_READ_OK) return sh_asset_fail(why, why_cap, "The image %s is not in the game's files.", image);
    unsigned fmt = 0;
    int r = sh_asset_bimage_rgba(b, n, rgba, w, h, &fmt);
    free(b);
    if (r < 0) return sh_asset_fail(why, why_cap, "The image %s is stored in pixel format %u, which the exporter cannot decode yet.", image, fmt);
    if (r == 0) return sh_asset_fail(why, why_cap, "The image %s could not be decoded.", image);
    return 1;
}

/* A material's atlas rectangle through the running game's page decoder. Returns 1, 0, or -1 (nothing to read). */
static int vt_rgba(const char *material, unsigned char **rgba, unsigned *w, unsigned *h, char *why, size_t why_cap)
{
    sh_export_vt_fn vt = vt_reader();
    if (!vt) return sh_asset_fail(why, why_cap, "This material's pixels live in the virtual texture, which only the running game can decode.");
    int r = vt(material, EXPORT_VT_EDGE, rgba, w, h);
    if (r == 1) return 1;
    if (r == 0) { sh_asset_fail(why, why_cap, "This material draws no image of its own."); return -1; }
    return sh_asset_fail(why, why_cap, "The virtual-texture pages for this material could not be decoded.");
}

/* The image the asset draws, as PNG export takes it. Returns 1, 0, or -1 when the asset draws no image. */
static int asset_rgba(int kind, const char *name, unsigned char **rgba, unsigned *w, unsigned *h, char *why, size_t why_cap)
{
    int k = base_kind(kind), flags = kind_flags(kind);
    char image[EXPORT_NAME_MAX], material[EXPORT_NAME_MAX];
    *rgba = NULL;
    if (k == SH_ASSET_VTONLY) return vt_rgba(name, rgba, w, h, why, why_cap);
    if (k == SH_ASSET_IMAGE || k == SH_ASSET_DECALATLAS) return image_rgba(name, flags, rgba, w, h, why, why_cap);
    if (k == SH_ASSET_LIGHT || k == SH_ASSET_LIGHTATLAS) {
        if (!sh_asset_light_image(kind, name, image, sizeof image)) { sh_asset_fail(why, why_cap, "This light has no projection image."); return -1; }
        return image_rgba(image, flags, rgba, w, h, why, why_cap);
    }
    if (k == SH_ASSET_MATERIAL) {
        sh_asset_channel_ref refs[EXPORT_CHANNELS_MAX];
        int vt = 0, n = sh_asset_material_channels(kind, name, refs, EXPORT_CHANNELS_MAX, &vt);
        for (int i = 0; i < n; i++)
            if (!strcmp(refs[i].channel, "albedo")) return image_rgba(refs[i].image, flags, rgba, w, h, why, why_cap);
        if (vt || vt_reader()) return vt_rgba(name, rgba, w, h, why, why_cap);
        sh_asset_fail(why, why_cap, "This material draws no albedo image.");
        return -1;
    }
    if (class_of(kind) == CL_MEDIA) {
        int r = sh_asset_media_image(kind, name, image, sizeof image, material, sizeof material);
        if (r == 1) return image_rgba(image, flags, rgba, w, h, why, why_cap);
        if (r == 2) return asset_rgba(SH_ASSET_MATERIAL | flags, material, rgba, w, h, why, why_cap);
        sh_asset_fail(why, why_cap, "This asset draws no image.");
        return -1;
    }
    return sh_asset_fail(why, why_cap, "PNG export takes materials, images, decals, lights, icons, fonts and Flash movies.");
}

static int put_png(xctx *c, const char *rel_name, const unsigned char *px, unsigned w, unsigned h, int channels)
{
    size_t len = 0;
    unsigned char *png = sh_asset_png_encode(px, w, h, channels, &len);
    if (!png) return sh_asset_fail(c->why, c->why_cap, "There was not enough memory to write %s.", leaf_of(rel_name));
    int ok = put_named(c, rel_name, png, len);
    free(png);
    return ok;
}

/* ===================================================================================== decl text */

static int read_decl_utf8(int kind, const char *name, char **owned, unsigned char **bytes, const char **text, size_t *len,
                          sh_imgpreview_record *rec, char *why, size_t why_cap)
{
    size_t n = 0;
    *owned = NULL; *bytes = NULL;
    int r = sh_imgpreview_read_record(kind, name, EXPORT_DECL_READ_MAX, rec, bytes, &n);
    if (r == SH_IMGPREVIEW_READ_TOO_LARGE) return sh_asset_fail(why, why_cap, "This decl is too large to export as text; export it raw instead.");
    if (r != SH_IMGPREVIEW_READ_OK) return sh_asset_fail(why, why_cap, "This asset is not in the game's files.");
    r = sh_asset_text_utf8(*bytes, n, owned, text, len);
    if (r < 0) { free(*bytes); *bytes = NULL; return sh_asset_fail(why, why_cap, "There was not enough memory to export this decl."); }
    if (r == 0) { free(*bytes); *bytes = NULL; return sh_asset_fail(why, why_cap, "This asset is binary, not decl text; export it raw instead."); }
    return 1;
}

static void decl_name(const char *name, char *out, size_t cap)
{
    if (ends_with_i(name, ".decl")) strncpy_s(out, cap, name, _TRUNCATE);
    else _snprintf_s(out, cap, _TRUNCATE, "%s.decl", name);
}

/* ===================================================================================== glTF 2.0 binary */

#ifdef SH_ASSET_EXPORT_TESTING
static uint32_t glb_file_limit = UINT32_MAX;
void sh_asset_export_test_glb_limit(uint32_t limit) { glb_file_limit = limit; }
#define GLB_FILE_LIMIT glb_file_limit
#else
#define GLB_FILE_LIMIT UINT32_MAX
#endif

typedef struct gltf {
    sh_text_buf js;           /* the JSON body built piecewise */
    sh_text_buf acc, views, meshes, nodes, mats, imgs, texs, anims;
    int nacc, nviews, nmeshes, nnodes, nmats, ntexs, nanims;
    int has_pages_sampler;
    xbuf bin;
} gltf;

static int gl_view(gltf *g, const void *data, size_t n, int target)
{
    xb_pad(&g->bin, 4, 0);
    size_t off = g->bin.n;
    xb_put(&g->bin, data, n);
    if (g->nviews++) sh_text_append(&g->views, ",", 1);
    tb_printf(&g->views, "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu", off, n);
    if (target) tb_printf(&g->views, ",\"target\":%d", target);
    sh_text_append(&g->views, "}", 1);
    return g->nviews - 1;
}

/* An accessor over a fresh buffer view. ctype: 5126 float, 5125 uint, 5123 ushort, 5121 ubyte. */
static int gl_accessor(gltf *g, const void *data, size_t count, int ctype, const char *type, int comps, int normalized,
                       int target, const float *mn, const float *mx)
{
    size_t csize = ctype == 5126 || ctype == 5125 ? 4 : ctype == 5123 ? 2 : 1;
    int view = gl_view(g, data, count * comps * csize, target);
    if (g->nacc++) sh_text_append(&g->acc, ",", 1);
    tb_printf(&g->acc, "{\"bufferView\":%d,\"componentType\":%d,\"count\":%zu,\"type\":\"%s\"", view, ctype, count, type);
    if (normalized) sh_text_append_str(&g->acc, ",\"normalized\":true");
    if (mn && mx) {
        sh_text_append_str(&g->acc, ",\"min\":[");
        for (int i = 0; i < comps; i++) { if (i) sh_text_append(&g->acc, ",", 1); tb_float(&g->acc, mn[i]); }
        sh_text_append_str(&g->acc, "],\"max\":[");
        for (int i = 0; i < comps; i++) { if (i) sh_text_append(&g->acc, ",", 1); tb_float(&g->acc, mx[i]); }
        sh_text_append(&g->acc, "]", 1);
    }
    sh_text_append(&g->acc, "}", 1);
    return g->nacc - 1;
}

static void gl_free(gltf *g)
{
    free(g->js.p); free(g->acc.p); free(g->views.p); free(g->meshes.p); free(g->nodes.p); free(g->mats.p);
    free(g->imgs.p); free(g->texs.p); free(g->anims.p); free(g->bin.p);
    memset(g, 0, sizeof *g);
}

static void quat_norm(const float *q, float *o)
{
    double l = sqrt((double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3]);
    if (!(l > 1e-12) || !isfinite(l)) { o[0] = o[1] = o[2] = 0; o[3] = 1; return; }
    for (int i = 0; i < 4; i++) o[i] = (float)(q[i] / l);
}

static void mat3_to_quat(const float r[9], float q[4])
{
    double tr = (double)r[0] + r[4] + r[8];
    double x, y, z, w;
    if (tr > 0.0) {
        double s = sqrt(tr + 1.0) * 2.0;
        w = 0.25 * s; x = ((double)r[7] - r[5]) / s; y = ((double)r[2] - r[6]) / s; z = ((double)r[3] - r[1]) / s;
    } else if (r[0] > r[4] && r[0] > r[8]) {
        double s = sqrt(1.0 + (double)r[0] - r[4] - r[8]) * 2.0;
        w = ((double)r[7] - r[5]) / s; x = 0.25 * s; y = ((double)r[1] + r[3]) / s; z = ((double)r[2] + r[6]) / s;
    } else if (r[4] > r[8]) {
        double s = sqrt(1.0 + (double)r[4] - r[0] - r[8]) * 2.0;
        w = ((double)r[2] - r[6]) / s; x = ((double)r[1] + r[3]) / s; y = 0.25 * s; z = ((double)r[5] + r[7]) / s;
    } else {
        double s = sqrt(1.0 + (double)r[8] - r[0] - r[4]) * 2.0;
        w = ((double)r[3] - r[1]) / s; x = ((double)r[2] + r[6]) / s; y = ((double)r[5] + r[7]) / s; z = 0.25 * s;
    }
    float tmp[4] = { (float)x, (float)y, (float)z, (float)w };
    quat_norm(tmp, q);
}

/* Row-major 3x4 local matrix T * R * S from a unit quaternion (x y z w), scale and translation. */
static void trs_matrix(const float *q, const float *s, const float *t, double m[12])
{
    double x = q[0], y = q[1], z = q[2], w = q[3];
    double r[9] = {
        1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w),
        2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
        2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y)
    };
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) m[row * 4 + col] = r[row * 3 + col] * (s ? s[col] : 1.0);
        m[row * 4 + 3] = t ? t[row] : 0.0;
    }
}

static void mat_mul34(const double a[12], const double b[12], double o[12])
{
    double r[12];
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 4; col++) {
            double v = a[row * 4 + 0] * b[0 * 4 + col] + a[row * 4 + 1] * b[1 * 4 + col] + a[row * 4 + 2] * b[2 * 4 + col];
            if (col == 3) v += a[row * 4 + 3];
            r[row * 4 + col] = v;
        }
    }
    memcpy(o, r, sizeof r);
}

/* The inverse of an affine 3x4 as a column-major 4x4 (glTF's layout). */
static void inverse_bind(const double m[12], float out[16])
{
    double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    double det = a * A + b * B + c * C;
    double inv[9];
    if (fabs(det) < 1e-20) { memset(out, 0, 16 * sizeof(float)); out[0] = out[5] = out[10] = out[15] = 1; return; }
    inv[0] = A / det;                inv[1] = -(b * i - c * h) / det;  inv[2] = (b * f - c * e) / det;
    inv[3] = B / det;                inv[4] = (a * i - c * g) / det;   inv[5] = -(a * f - c * d) / det;
    inv[6] = C / det;                inv[7] = -(a * h - b * g) / det;  inv[8] = (a * e - b * d) / det;
    double t[3] = { m[3], m[7], m[11] }, it[3];
    for (int r = 0; r < 3; r++) it[r] = -(inv[r * 3] * t[0] + inv[r * 3 + 1] * t[1] + inv[r * 3 + 2] * t[2]);
    for (int col = 0; col < 3; col++) {
        for (int r = 0; r < 3; r++) out[col * 4 + r] = (float)inv[r * 3 + col];
        out[col * 4 + 3] = 0;
    }
    out[12] = (float)it[0]; out[13] = (float)it[1]; out[14] = (float)it[2]; out[15] = 1;
}

static void unpack_normal(const unsigned char *b, float *n)
{
    double x = b[0] / 127.5 - 1.0, y = b[1] / 127.5 - 1.0, z = b[2] / 127.5 - 1.0, l = sqrt(x * x + y * y + z * z);
    if (l < 1e-6) { n[0] = 0; n[1] = 0; n[2] = 1; return; }
    n[0] = (float)(x / l); n[1] = (float)(y / l); n[2] = (float)(z / l);
}

static int find_joint(const sh_export_model *m, const char *name)
{
    for (unsigned j = 0; j < m->nj; j++) if (_stricmp(m->joint[j], name) == 0) return (int)j;
    return -1;
}

/* ---- .pages UV-atlas Sutherland-Hodgman clipper & remapper (shared by GLB and OBJ) ---- */

typedef struct pg_vert {
    float pos[3], nrm[3], gx, gy;
    float col[4];
} pg_vert;

typedef struct pg_mesh {
    float *pos, *nrm, *uv;
    unsigned char *col;
    uint32_t *idx;
    uint32_t nv, vcap, ni, icap;
    int has_nrm, has_col;
} pg_mesh;

static void pg_mesh_free(pg_mesh *pm)
{
    free(pm->pos); free(pm->nrm); free(pm->uv); free(pm->col); free(pm->idx);
    memset(pm, 0, sizeof *pm);
}

static int pg_mesh_push_vert(pg_mesh *pm, const pg_vert *v, float au, float av)
{
    if (pm->nv == pm->vcap) {
        uint32_t nc = pm->vcap ? pm->vcap * 2u : 256u;
        float *p = (float *)realloc(pm->pos, (size_t)nc * 12u);
        float *u = (float *)realloc(pm->uv, (size_t)nc * 8u);
        float *n = pm->has_nrm ? (float *)realloc(pm->nrm, (size_t)nc * 12u) : NULL;
        unsigned char *c = pm->has_col ? (unsigned char *)realloc(pm->col, (size_t)nc * 4u) : NULL;
        if (!p || !u || (pm->has_nrm && !n) || (pm->has_col && !c)) {
            if (p) pm->pos = p; if (u) pm->uv = u; if (n) pm->nrm = n; if (c) pm->col = c;
            return 0;
        }
        pm->pos = p; pm->uv = u; pm->nrm = n; pm->col = c; pm->vcap = nc;
    }
    uint32_t i = pm->nv++;
    pm->pos[i * 3u] = isfinite(v->pos[0]) ? v->pos[0] : 0.0f;
    pm->pos[i * 3u + 1u] = isfinite(v->pos[1]) ? v->pos[1] : 0.0f;
    pm->pos[i * 3u + 2u] = isfinite(v->pos[2]) ? v->pos[2] : 0.0f;
    pm->uv[i * 2u] = isfinite(au) ? au : 0.0f;
    pm->uv[i * 2u + 1u] = isfinite(av) ? av : 0.0f;
    if (pm->has_nrm) {
        float nx = v->nrm[0], ny = v->nrm[1], nz = v->nrm[2];
        float len = sqrtf(nx * nx + ny * ny + nz * nz);
        if (len > 1e-6f) { nx /= len; ny /= len; nz /= len; } else { nx = 0.0f; ny = 0.0f; nz = 1.0f; }
        pm->nrm[i * 3u] = nx; pm->nrm[i * 3u + 1u] = ny; pm->nrm[i * 3u + 2u] = nz;
    }
    if (pm->has_col) {
        for (int k = 0; k < 4; ++k) {
            float cv = v->col[k];
            if (!isfinite(cv) || cv < 0.0f) cv = 0.0f;
            if (cv > 255.0f) cv = 255.0f;
            pm->col[i * 4u + k] = (unsigned char)(cv + 0.5f);
        }
    }
    return 1;
}

static int pg_mesh_push_tri(pg_mesh *pm, uint32_t a, uint32_t b, uint32_t c)
{
    if (pm->ni + 3u > pm->icap) {
        uint32_t nc = pm->icap ? pm->icap * 2u : 512u;
        while (nc < pm->ni + 3u) nc *= 2u;
        uint32_t *ix = (uint32_t *)realloc(pm->idx, (size_t)nc * 4u);
        if (!ix) return 0;
        pm->idx = ix; pm->icap = nc;
    }
    pm->idx[pm->ni++] = a; pm->idx[pm->ni++] = b; pm->idx[pm->ni++] = c;
    return 1;
}

static float pg_clamp01(float v) { return !isfinite(v) || v < 0.0f ? 0.0f : (v > 0.999999f ? 0.999999f : v); }
static float pg_clamp_unit(float v) { return !isfinite(v) || v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

static int pg_find_cell(const sh_pages_atlas *pa, unsigned px, unsigned py)
{
    for (unsigned i = 0; i < pa->ncells; ++i)
        if (pa->cells[i * 2u] == px && pa->cells[i * 2u + 1u] == py) return (int)i;
    return -1;
}

static void pg_lerp(const pg_vert *a, const pg_vert *b, float t, pg_vert *o)
{
    for (int k = 0; k < 3; ++k) { o->pos[k] = a->pos[k] + (b->pos[k] - a->pos[k]) * t; o->nrm[k] = a->nrm[k] + (b->nrm[k] - a->nrm[k]) * t; }
    for (int k = 0; k < 4; ++k) o->col[k] = a->col[k] + (b->col[k] - a->col[k]) * t;
    o->gx = a->gx + (b->gx - a->gx) * t;
    o->gy = a->gy + (b->gy - a->gy) * t;
}

/* Clip a 2D polygon in page-grid space against one half-plane (axis 0=x, 1=y; sign +1: coord >= edge, -1: coord <= edge). */
static int pg_clip_plane(const pg_vert *in, int nin, int axis, float edge, int sign, pg_vert *out)
{
    if (nin < 3) return 0;
    int nout = 0;
    for (int i = 0; i < nin && nout < 12; ++i) {
        const pg_vert *a = &in[i], *b = &in[(i + 1) % nin];
        float da = ((axis == 0 ? a->gx : a->gy) - edge) * (float)sign;
        float db = ((axis == 0 ? b->gx : b->gy) - edge) * (float)sign;
        int ina = da >= -1e-5f, inb = db >= -1e-5f;
        if (ina) {
            out[nout++] = *a;
            if (!inb && nout < 12) {
                float denom = da - db;
                float t = fabsf(denom) > 1e-8f ? da / denom : 0.0f;
                pg_lerp(a, b, pg_clamp_unit(t), &out[nout++]);
            }
        } else if (inb) {
            float denom = da - db;
            float t = fabsf(denom) > 1e-8f ? da / denom : 0.0f;
            pg_lerp(a, b, pg_clamp_unit(t), &out[nout++]);
        }
    }
    return nout;
}

static void pg_map_uv(const sh_pages_atlas *pa, int ti, float lu, float lv, float *au, float *av)
{
    unsigned tx = (unsigned)ti % pa->cols, ty = (unsigned)ti / pa->cols;
    *au = ((float)(tx * pa->tile + pa->border) + pg_clamp_unit(lu) * (float)pa->core) / (float)pa->w;
    *av = ((float)(ty * pa->tile + pa->border) + pg_clamp_unit(lv) * (float)pa->core) / (float)pa->h;
}

/* Remap one triangle surface's UVs into its repacked .pages atlas, clipping boundary-crossing triangles cleanly. */
static int pg_remap_surface(const sh_export_model *m, const sh_export_surface *sf, const sh_pages_atlas *pa, pg_mesh *pm)
{
    memset(pm, 0, sizeof *pm);
    pm->has_nrm = m->nrm != NULL;
    pm->has_col = m->col != NULL;
    if (!pa || !pa->grid || !pa->ncells || !pa->w || !pa->h || !m->uv) return 0;
    uint32_t end = sf->first + sf->count;
    if (end > m->ni) end = m->ni;
    for (uint32_t i = sf->first; i + 2u < end; i += 3u) {
        pg_vert tri[3];
        for (int k = 0; k < 3; ++k) {
            uint32_t v = m->idx[i + (uint32_t)k];
            if (v >= m->nv) { pg_mesh_free(pm); return 0; }
            memcpy(tri[k].pos, m->pos + (size_t)v * 3u, 12);
            if (m->nrm) unpack_normal(m->nrm + (size_t)v * 4u, tri[k].nrm);
            else { tri[k].nrm[0] = 0; tri[k].nrm[1] = 0; tri[k].nrm[2] = 1; }
            if (m->col) for (int c = 0; c < 4; ++c) tri[k].col[c] = (float)m->col[(size_t)v * 4u + c];
            else for (int c = 0; c < 4; ++c) tri[k].col[c] = 255.0f;
            tri[k].gx = pg_clamp01(m->uv[(size_t)v * 2u]) * (float)pa->grid;
            tri[k].gy = pg_clamp01(m->uv[(size_t)v * 2u + 1u]) * (float)pa->grid;
        }
        float minx = tri[0].gx < tri[1].gx ? (tri[0].gx < tri[2].gx ? tri[0].gx : tri[2].gx) : (tri[1].gx < tri[2].gx ? tri[1].gx : tri[2].gx);
        float maxx = tri[0].gx > tri[1].gx ? (tri[0].gx > tri[2].gx ? tri[0].gx : tri[2].gx) : (tri[1].gx > tri[2].gx ? tri[1].gx : tri[2].gx);
        float miny = tri[0].gy < tri[1].gy ? (tri[0].gy < tri[2].gy ? tri[0].gy : tri[2].gy) : (tri[1].gy < tri[2].gy ? tri[1].gy : tri[2].gy);
        float maxy = tri[0].gy > tri[1].gy ? (tri[0].gy > tri[2].gy ? tri[0].gy : tri[2].gy) : (tri[1].gy > tri[2].gy ? tri[1].gy : tri[2].gy);
        unsigned px0 = (unsigned)minx, px1 = (unsigned)maxx, py0 = (unsigned)miny, py1 = (unsigned)maxy;
        if (px0 >= pa->grid) px0 = pa->grid - 1u; if (px1 >= pa->grid) px1 = pa->grid - 1u;
        if (py0 >= pa->grid) py0 = pa->grid - 1u; if (py1 >= pa->grid) py1 = pa->grid - 1u;

        if ((px0 == px1 && py0 == py1) || (px1 - px0 + 1u) * (py1 - py0 + 1u) > 64u) {
            unsigned cx = (unsigned)((tri[0].gx + tri[1].gx + tri[2].gx) / 3.0f);
            unsigned cy = (unsigned)((tri[0].gy + tri[1].gy + tri[2].gy) / 3.0f);
            if (cx >= pa->grid) cx = pa->grid - 1u;
            if (cy >= pa->grid) cy = pa->grid - 1u;
            int ti = pg_find_cell(pa, cx, cy);
            if (ti < 0) ti = 0;
            uint32_t base = pm->nv;
            for (int k = 0; k < 3; ++k) {
                float au, av;
                pg_map_uv(pa, ti, tri[k].gx - (float)cx, tri[k].gy - (float)cy, &au, &av);
                if (!pg_mesh_push_vert(pm, &tri[k], au, av)) { pg_mesh_free(pm); return 0; }
            }
            if (!pg_mesh_push_tri(pm, base, base + 1u, base + 2u)) { pg_mesh_free(pm); return 0; }
        } else {
            int emitted = 0;
            for (unsigned cy = py0; cy <= py1; ++cy) {
                for (unsigned cx = px0; cx <= px1; ++cx) {
                    int ti = pg_find_cell(pa, cx, cy);
                    if (ti < 0) continue;
                    pg_vert a[12], b[12];
                    int na = 3;
                    memcpy(a, tri, sizeof tri);
                    na = pg_clip_plane(a, na, 0, (float)cx, 1, b);
                    na = pg_clip_plane(b, na, 0, (float)(cx + 1u), -1, a);
                    na = pg_clip_plane(a, na, 1, (float)cy, 1, b);
                    na = pg_clip_plane(b, na, 1, (float)(cy + 1u), -1, a);
                    if (na < 3) continue;
                    uint32_t base = pm->nv;
                    for (int k = 0; k < na; ++k) {
                        float au, av;
                        pg_map_uv(pa, ti, a[k].gx - (float)cx, a[k].gy - (float)cy, &au, &av);
                        if (!pg_mesh_push_vert(pm, &a[k], au, av)) { pg_mesh_free(pm); return 0; }
                    }
                    for (int k = 1; k + 1 < na; ++k)
                        if (!pg_mesh_push_tri(pm, base, base + (uint32_t)k, base + (uint32_t)(k + 1))) { pg_mesh_free(pm); return 0; }
                    emitted = 1;
                }
            }
            if (!emitted) {
                int ti = pg_find_cell(pa, px0, py0);
                if (ti < 0) ti = 0;
                uint32_t base = pm->nv;
                for (int k = 0; k < 3; ++k) {
                    float au, av;
                    pg_map_uv(pa, ti, tri[k].gx - (float)px0, tri[k].gy - (float)py0, &au, &av);
                    if (!pg_mesh_push_vert(pm, &tri[k], au, av)) { pg_mesh_free(pm); return 0; }
                }
                if (!pg_mesh_push_tri(pm, base, base + 1u, base + 2u)) { pg_mesh_free(pm); return 0; }
            }
        }
    }
    return 1;
}

/* One primitive per surface over that surface's own vertices, so every Blender object holds only its own. */
static int gl_surfaces(gltf *g, const sh_export_model *m, char (*mat_names)[256], int nmat,
                       const sh_pages_atlas *pages, const unsigned char *has_pages, int *mesh_of_surf)
{
    uint32_t *loc = (uint32_t *)malloc((size_t)(m->nv ? m->nv : 1) * sizeof *loc);
    uint32_t *stamp = (uint32_t *)calloc(m->nv ? m->nv : 1, sizeof *stamp);
    uint32_t *glob = (uint32_t *)malloc((size_t)(m->nv ? m->nv : 1) * sizeof *glob);
    float *pos = (float *)malloc((size_t)(m->nv ? m->nv : 1) * 12);
    float *nrm = (float *)malloc((size_t)(m->nv ? m->nv : 1) * 12);
    float *uv = (float *)malloc((size_t)(m->nv ? m->nv : 1) * 8);
    unsigned char *col = m->col ? (unsigned char *)malloc((size_t)(m->nv ? m->nv : 1) * 4) : NULL;
    uint16_t *jn = m->skinned ? (uint16_t *)malloc((size_t)(m->nv ? m->nv : 1) * 8) : NULL;
    unsigned char *wt = m->skinned ? (unsigned char *)malloc((size_t)(m->nv ? m->nv : 1) * 4) : NULL;
    uint32_t *ix = (uint32_t *)malloc((size_t)(m->ni ? m->ni : 1) * 4);
    int ok = loc && stamp && glob && pos && nrm && uv && ix && (!m->col || col) && (!m->skinned || (jn && wt));
    for (uint32_t s = 0; ok && s < m->ns; s++) {
        const sh_export_surface *sf = &m->surf[s];
        mesh_of_surf[s] = -1;
        uint32_t first = sf->first, count = sf->count, nl = 0;
        if (m->prim == 0 && !m->ni) { first = 0; count = m->nv; }
        if (!count || (m->ni && (first > m->ni || count > m->ni - first))) continue;
        int mat = -1;
        if (sf->material[0]) {
            for (int i = 0; i < nmat && mat < 0; i++) if (!strcmp(mat_names[i], sf->material)) mat = i;
        }
        int a_pos = -1, a_nrm = -1, a_uv = -1, a_col = -1, a_j = -1, a_w = -1, a_ix = -1;
        int blend_acc[64];
        uint32_t nblend_acc = 0;
        if (mat >= 0 && has_pages && has_pages[mat] && m->prim == 4 && m->ni) {
            pg_mesh pm;
            if (!pg_remap_surface(m, sf, &pages[mat], &pm)) { ok = 0; break; }
            if (!pm.nv || !pm.ni) { pg_mesh_free(&pm); continue; }
            float mn[3] = { INFINITY, INFINITY, INFINITY }, mx[3] = { -INFINITY, -INFINITY, -INFINITY };
            for (uint32_t i = 0; i < pm.nv; i++)
                for (int k = 0; k < 3; k++) {
                    float f = pm.pos[i * 3u + k];
                    if (f < mn[k]) mn[k] = f;
                    if (f > mx[k]) mx[k] = f;
                }
            a_pos = gl_accessor(g, pm.pos, pm.nv, 5126, "VEC3", 3, 0, 34962, mn, mx);
            if (pm.has_nrm) a_nrm = gl_accessor(g, pm.nrm, pm.nv, 5126, "VEC3", 3, 0, 34962, NULL, NULL);
            a_uv = gl_accessor(g, pm.uv, pm.nv, 5126, "VEC2", 2, 0, 34962, NULL, NULL);
            if (pm.has_col) a_col = gl_accessor(g, pm.col, pm.nv, 5121, "VEC4", 4, 1, 34962, NULL, NULL);
            if (pm.nv <= 65535u) {
                uint16_t *i16 = (uint16_t *)pm.idx;
                for (uint32_t i = 0; i < pm.ni; i++) i16[i] = (uint16_t)pm.idx[i];
                a_ix = gl_accessor(g, i16, pm.ni, 5123, "SCALAR", 1, 0, 34963, NULL, NULL);
            } else a_ix = gl_accessor(g, pm.idx, pm.ni, 5125, "SCALAR", 1, 0, 34963, NULL, NULL);
            pg_mesh_free(&pm);
        } else {
            for (uint32_t i = 0; i < count; i++) {
                uint32_t v = m->ni ? m->idx[first + i] : first + i;
                if (v >= m->nv) { ok = 0; break; }
                if (stamp[v] != s + 1) {
                    stamp[v] = s + 1; loc[v] = nl; glob[nl] = v;
                    memcpy(pos + nl * 3, m->pos + (size_t)v * 3, 12);
                    if (m->nrm) unpack_normal(m->nrm + (size_t)v * 4, nrm + nl * 3);
                    if (m->uv) memcpy(uv + nl * 2, m->uv + (size_t)v * 2, 8);
                    if (col) memcpy(col + nl * 4, m->col + (size_t)v * 4, 4);
                    if (m->skinned) {
                        unsigned sum = 0, best = 0;
                        for (int k = 0; k < 4; k++) {
                            uint16_t j = m->jnt[(size_t)v * 4 + k];
                            unsigned char wv = m->wgt[(size_t)v * 4 + k];
                            if (j >= m->nj) { j = 0; wv = 0; }
                            jn[nl * 4 + k] = j; wt[nl * 4 + k] = wv; sum += wv;
                            if (wv > wt[nl * 4 + best]) best = (unsigned)k;
                        }
                        if (!sum) { jn[nl * 4] = 0; wt[nl * 4] = 255; for (int k = 1; k < 4; k++) wt[nl * 4 + k] = 0; }
                        else if (sum != 255) {
                            int fix = (int)wt[nl * 4 + best] + 255 - (int)sum;
                            if (fix >= 0 && fix <= 255) wt[nl * 4 + best] = (unsigned char)fix;
                        }
                    }
                    nl++;
                }
                if (m->ni) ix[i] = loc[v];
            }
            if (!ok) break;
            float mn[3] = { INFINITY, INFINITY, INFINITY }, mx[3] = { -INFINITY, -INFINITY, -INFINITY };
            for (uint32_t i = 0; i < nl; i++)
                for (int k = 0; k < 3; k++) {
                    float f = pos[i * 3 + k];
                    if (!isfinite(f)) pos[i * 3 + k] = f = 0;
                    if (f < mn[k]) mn[k] = f;
                    if (f > mx[k]) mx[k] = f;
                }
            a_pos = gl_accessor(g, pos, nl, 5126, "VEC3", 3, 0, 34962, mn, mx);
            a_nrm = m->nrm && m->prim == 4 ? gl_accessor(g, nrm, nl, 5126, "VEC3", 3, 0, 34962, NULL, NULL) : -1;
            a_uv = m->uv && m->prim == 4 ? gl_accessor(g, uv, nl, 5126, "VEC2", 2, 0, 34962, NULL, NULL) : -1;
            a_col = col && m->prim == 4 ? gl_accessor(g, col, nl, 5121, "VEC4", 4, 1, 34962, NULL, NULL) : -1;
            a_j = m->skinned ? gl_accessor(g, jn, nl, 5123, "VEC4", 4, 0, 34962, NULL, NULL) : -1;
            a_w = m->skinned ? gl_accessor(g, wt, nl, 5121, "VEC4", 4, 1, 34962, NULL, NULL) : -1;
            if (m->ni) {
                if (nl <= 65535) {
                    uint16_t *i16 = (uint16_t *)ix;   /* in place: each u16 slot lies at or below its u32 source */
                    for (uint32_t i = 0; i < count; i++) i16[i] = (uint16_t)ix[i];
                    a_ix = gl_accessor(g, i16, count, 5123, "SCALAR", 1, 0, 34963, NULL, NULL);
                } else a_ix = gl_accessor(g, ix, count, 5125, "SCALAR", 1, 0, 34963, NULL, NULL);
            }
            if (sf->blend_count && sf->blend_pos && sf->blend_nv && nl) {
                uint32_t nb = sf->blend_count > 64u ? 64u : sf->blend_count;
                float *bpos = (float *)malloc((size_t)nl * 12u);
                if (!bpos) { ok = 0; break; }
                for (uint32_t bi = 0; bi < nb; ++bi) {
                    float bmn[3] = { INFINITY, INFINITY, INFINITY }, bmx[3] = { -INFINITY, -INFINITY, -INFINITY };
                    for (uint32_t li = 0; li < nl; ++li) {
                        uint32_t gv = glob[li];
                        float dx = 0.0f, dy = 0.0f, dz = 0.0f;
                        if (gv >= sf->blend_vbase && gv - sf->blend_vbase < sf->blend_nv) {
                            const float *dp = sf->blend_pos + ((size_t)bi * sf->blend_nv + (gv - sf->blend_vbase)) * 3u;
                            dx = isfinite(dp[0]) ? dp[0] : 0.0f;
                            dy = isfinite(dp[1]) ? dp[1] : 0.0f;
                            dz = isfinite(dp[2]) ? dp[2] : 0.0f;
                        }
                        bpos[li * 3u] = dx; bpos[li * 3u + 1u] = dy; bpos[li * 3u + 2u] = dz;
                        if (dx < bmn[0]) bmn[0] = dx; if (dx > bmx[0]) bmx[0] = dx;
                        if (dy < bmn[1]) bmn[1] = dy; if (dy > bmx[1]) bmx[1] = dy;
                        if (dz < bmn[2]) bmn[2] = dz; if (dz > bmx[2]) bmx[2] = dz;
                    }
                    blend_acc[nblend_acc++] = gl_accessor(g, bpos, nl, 5126, "VEC3", 3, 0, 34962, bmn, bmx);
                }
                free(bpos);
            }
        }
        if (g->nmeshes++) sh_text_append(&g->meshes, ",", 1);
        sh_text_append_str(&g->meshes, "{\"name\":");
        sh_asset_json_string(&g->meshes, sf->name);
        tb_printf(&g->meshes, ",\"primitives\":[{\"attributes\":{\"POSITION\":%d", a_pos);
        if (a_nrm >= 0) tb_printf(&g->meshes, ",\"NORMAL\":%d", a_nrm);
        if (a_uv >= 0) tb_printf(&g->meshes, ",\"TEXCOORD_0\":%d", a_uv);
        if (a_col >= 0) tb_printf(&g->meshes, ",\"COLOR_0\":%d", a_col);
        if (a_j >= 0) tb_printf(&g->meshes, ",\"JOINTS_0\":%d,\"WEIGHTS_0\":%d", a_j, a_w);
        sh_text_append(&g->meshes, "}", 1);
        if (a_ix >= 0) tb_printf(&g->meshes, ",\"indices\":%d", a_ix);
        if (mat >= 0) tb_printf(&g->meshes, ",\"material\":%d", mat);
        if (nblend_acc) {
            sh_text_append_str(&g->meshes, ",\"targets\":[");
            for (uint32_t bi = 0; bi < nblend_acc; ++bi)
                tb_printf(&g->meshes, bi ? ",{\"POSITION\":%d}" : "{\"POSITION\":%d}", blend_acc[bi]);
            sh_text_append(&g->meshes, "]", 1);
        }
        tb_printf(&g->meshes, ",\"mode\":%d}]", m->prim);
        if (nblend_acc) {
            sh_text_append_str(&g->meshes, ",\"weights\":[");
            for (uint32_t bi = 0; bi < nblend_acc; ++bi) sh_text_append_str(&g->meshes, bi ? ",0" : "0");
            sh_text_append(&g->meshes, "]", 1);
        }
        if (sf->kit || nblend_acc) {
            sh_text_append_str(&g->meshes, ",\"extras\":{");
            int need_comma = 0;
            if (sf->kit) { sh_text_append_str(&g->meshes, "\"doomKitSurface\":true"); need_comma = 1; }
            if (nblend_acc) {
                if (need_comma) sh_text_append(&g->meshes, ",", 1);
                sh_text_append_str(&g->meshes, "\"targetNames\":[");
                for (uint32_t bi = 0; bi < nblend_acc; ++bi) {
                    if (bi) sh_text_append(&g->meshes, ",", 1);
                    char fallback[32];
                    const char *bn = (m->blend_names != NULL && bi < m->nblends && m->blend_names[bi][0]) ? m->blend_names[bi] : NULL;
                    if (!bn) { _snprintf_s(fallback, sizeof fallback, _TRUNCATE, "blend_%u", bi); bn = fallback; }
                    sh_asset_json_string(&g->meshes, bn);
                }
                sh_text_append(&g->meshes, "]", 1);
            }
            sh_text_append(&g->meshes, "}", 1);
        }
        sh_text_append(&g->meshes, "}", 1);
        mesh_of_surf[s] = g->nmeshes - 1;
        if (m->prim == 0 && !m->ni) break;
    }
    free(loc); free(stamp); free(glob); free(pos); free(nrm); free(uv); free(col); free(jn); free(wt); free(ix);
    return ok;
}

static void gl_node_name(gltf *g, const char *name)
{
    if (g->nnodes++) sh_text_append(&g->nodes, ",", 1);
    sh_text_append_str(&g->nodes, "{\"name\":");
    sh_asset_json_string(&g->nodes, name);
}

static void gl_children(sh_text_buf *t, const int *kids, int n)
{
    if (!n) return;
    sh_text_append_str(t, ",\"children\":[");
    for (int i = 0; i < n; i++) tb_printf(t, i ? ",%d" : "%d", kids[i]);
    sh_text_append(t, "]", 1);
}

static void tb_vec(sh_text_buf *t, const char *key, const float *v, int n)
{
    tb_printf(t, ",\"%s\":[", key);
    for (int i = 0; i < n; i++) { if (i) sh_text_append(t, ",", 1); tb_float(t, v[i]); }
    sh_text_append(t, "]", 1);
}

static void gl_document(gltf *g, const sh_export_model *m, int ns, int nj, const int *mesh_of,
                        int first_mesh_node, int first_joint, int a_ibm, uint64_t bin_len)
{
    g->js.n = 0;
    sh_text_append_str(&g->js, "{\"asset\":{\"version\":\"2.0\",\"generator\":\"SnapMap+ Asset Workbench\"},\"scene\":0,\"scenes\":[{\"name\":");
    sh_asset_json_string(&g->js, m->name);
    sh_text_append_str(&g->js, ",\"nodes\":[0");
    if (m->skinned) for (int s = 0, node = first_mesh_node; s < ns; s++) if (mesh_of[s] >= 0) tb_printf(&g->js, ",%d", node++);
    sh_text_append_str(&g->js, "]}],\"nodes\":[");
    sh_text_append(&g->js, g->nodes.p ? g->nodes.p : "", g->nodes.n);
    sh_text_append(&g->js, "]", 1);
    if (g->nmeshes) { sh_text_append_str(&g->js, ",\"meshes\":["); sh_text_append(&g->js, g->meshes.p, g->meshes.n); sh_text_append(&g->js, "]", 1); }
    if (g->nmats) { sh_text_append_str(&g->js, ",\"materials\":["); sh_text_append(&g->js, g->mats.p, g->mats.n); sh_text_append(&g->js, "]", 1); }
    if (g->ntexs) {
        sh_text_append_str(&g->js, ",\"textures\":["); sh_text_append(&g->js, g->texs.p, g->texs.n); sh_text_append(&g->js, "]", 1);
        sh_text_append_str(&g->js, ",\"images\":["); sh_text_append(&g->js, g->imgs.p, g->imgs.n); sh_text_append(&g->js, "]", 1);
        sh_text_append_str(&g->js, ",\"samplers\":[{\"magFilter\":9729,\"minFilter\":9987,\"wrapS\":10497,\"wrapT\":10497}");
        if (g->has_pages_sampler) sh_text_append_str(&g->js, ",{\"magFilter\":9729,\"minFilter\":9729,\"wrapS\":33071,\"wrapT\":33071}");
        sh_text_append(&g->js, "]", 1);
    }
    if (m->skinned) {
        sh_text_append_str(&g->js, ",\"skins\":[{\"name\":");
        sh_asset_json_string(&g->js, m->skeleton[0] ? m->skeleton : m->name);
        tb_printf(&g->js, ",\"inverseBindMatrices\":%d,\"skeleton\":0,\"joints\":[", a_ibm);
        for (int j = 0; j < nj; j++) tb_printf(&g->js, j ? ",%d" : "%d", first_joint + j);
        sh_text_append_str(&g->js, "]}]");
    }
    if (g->nanims) { sh_text_append_str(&g->js, ",\"animations\":["); sh_text_append(&g->js, g->anims.p, g->anims.n); sh_text_append(&g->js, "]", 1); }
    if (g->nacc) { sh_text_append_str(&g->js, ",\"accessors\":["); sh_text_append(&g->js, g->acc.p, g->acc.n); sh_text_append(&g->js, "]", 1); }
    if (g->nviews) { sh_text_append_str(&g->js, ",\"bufferViews\":["); sh_text_append(&g->js, g->views.p, g->views.n); sh_text_append(&g->js, "]", 1); }
    if (bin_len) tb_printf(&g->js, ",\"buffers\":[{\"byteLength\":%llu}]", (unsigned long long)bin_len);
    sh_text_append(&g->js, "}", 1);
    while (!g->js.oom && g->js.n % 4) sh_text_append(&g->js, " ", 1);
}

/* The whole .glb: root node (the canonical name, turned Z-up to Y-up), one node per surface, the joint tree with
 * the attach tags under their joints, breakable pieces with convex hulls, one skin, materials with embedded
 * baseColor PNG textures (.bimage, VMTR or repacked .pages atlas) and glTF animations. */
static int write_glb(xctx *c, const sh_export_model *m, int flags, const char *rel_name)
{
    gltf g = {0};
    sh_glb_images images = {0};
    wchar_t target[EXPORT_PATH_MAX * 2];
    char safe[EXPORT_PATH_MAX];
    if (!sh_asset_export_safe_relpath(rel_name, safe, sizeof safe) ||
        !join_path(c->root, safe, target, _countof(target)))
        return sh_asset_fail(c->why, c->why_cap, "The model export path is too long.");
    make_parent_dirs(target);
    const char *error = "There was not enough memory to write this model.";
    int ns = (int)m->ns, nj = (int)m->nj, nt = (int)m->ntags, np = (int)m->npieces, nmat = 0;
    int *mesh_of = (int *)calloc(ns ? ns : 1, sizeof *mesh_of);
    int *piece_mesh = (int *)malloc((size_t)(np ? np : 1) * sizeof *piece_mesh);
    char (*mat_names)[256] = (char (*)[256])calloc(ns ? ns : 1, 256);
    int *mat_tex = (int *)malloc((size_t)(ns ? ns : 1) * sizeof *mat_tex);
    sh_pages_atlas *pages = (sh_pages_atlas *)calloc(ns ? ns : 1, sizeof *pages);
    unsigned char *has_pages = (unsigned char *)calloc(ns ? ns : 1, 1);
    int *kids = (int *)malloc((size_t)(ns + nj + nt + np + 1) * sizeof *kids);
    double *world = (double *)malloc((size_t)(nj ? nj : 1) * 12 * sizeof(double));
    signed char *done = (signed char *)calloc(nj ? nj : 1, 1);
    float *ibm = (float *)malloc((size_t)(nj ? nj : 1) * 16 * sizeof(float));
    int *tag_joint = (int *)malloc((size_t)(nt ? nt : 1) * sizeof(int));
    int ok = mesh_of && piece_mesh && mat_names && mat_tex && pages && has_pages && kids && world && done && ibm && tag_joint;

    if (!ok || !sh_glb_images_init(&images, target, (unsigned)ns)) goto fail;
    /* Collect distinct materials in surface order and resolve any landPageFile (.pages) atlases up front so
     * gl_surfaces can repack their UVs into [0, 1]^2. */
    for (int s = 0; ok && s < ns; s++) {
        const sh_export_surface *sf = &m->surf[s];
        uint32_t first = sf->first, count = sf->count;
        if (m->prim == 0 && !m->ni) { first = 0; count = m->nv; }
        if (!count || (m->ni && (first > m->ni || count > m->ni - first))) continue;
        if (sf->material[0]) {
            int found = 0;
            for (int i = 0; i < nmat; i++) if (!strcmp(mat_names[i], sf->material)) { found = 1; break; }
            if (!found && nmat < ns) {
                strcpy_s(mat_names[nmat], 256, sf->material);
                mat_tex[nmat] = -1;
                if (m->prim == 4 && m->uv &&
                    sh_asset_model_pages_atlas(mat_names[nmat], flags, m->uv, m->nv, m->idx, m->ni, m->surf, m->ns, &pages[nmat]) == 1)
                    has_pages[nmat] = 1;
                nmat++;
            }
        }
        if (m->prim == 0 && !m->ni) break;
    }

    if (ok) ok = gl_surfaces(&g, m, mat_names, nmat, pages, has_pages, mesh_of);
    if (!ok) goto fail;

    /* Breakable piece convex hull meshes (piece-local coordinates). */
    for (int pi = 0; pi < np; pi++) {
        const sh_export_piece *pc = &m->pieces[pi];
        piece_mesh[pi] = -1;
        if (!pc->hull_nv || !pc->hull_ni || !pc->hull_pos || !pc->hull_idx || !pc->hull_prim) continue;
        float mn[3] = { INFINITY, INFINITY, INFINITY }, mx[3] = { -INFINITY, -INFINITY, -INFINITY };
        for (uint32_t vi = 0; vi < pc->hull_nv; vi++)
            for (int k = 0; k < 3; k++) {
                float f = pc->hull_pos[vi * 3u + k];
                if (f < mn[k]) mn[k] = f;
                if (f > mx[k]) mx[k] = f;
            }
        int a_pos = gl_accessor(&g, pc->hull_pos, pc->hull_nv, 5126, "VEC3", 3, 0, 34962, mn, mx);
        int a_ix = gl_accessor(&g, pc->hull_idx, pc->hull_ni, 5125, "SCALAR", 1, 0, 34963, NULL, NULL);
        char pname[48];
        _snprintf_s(pname, sizeof pname, _TRUNCATE, "piece_%d_hull", pi);
        if (g.nmeshes++) sh_text_append(&g.meshes, ",", 1);
        sh_text_append_str(&g.meshes, "{\"name\":");
        sh_asset_json_string(&g.meshes, pname);
        tb_printf(&g.meshes, ",\"primitives\":[{\"attributes\":{\"POSITION\":%d},\"indices\":%d,\"mode\":%d}],\"extras\":{\"doomCollisionHull\":true,\"doomBreakablePiece\":%d}}",
                  a_pos, a_ix, pc->hull_prim, pi);
        piece_mesh[pi] = g.nmeshes - 1;
    }

    /* Node indices: 0 root, then surface nodes, joints, tags, breakable piece nodes. */
    int first_mesh_node = 1, mesh_nodes = 0;
    for (int s = 0; s < ns; s++) if (mesh_of[s] >= 0) mesh_nodes++;
    int first_joint = first_mesh_node + mesh_nodes, first_tag = first_joint + nj, first_piece = first_tag + nt;
    for (int t = 0; t < nt; t++) tag_joint[t] = m->tags[t].parent[0] ? find_joint(m, m->tags[t].parent) : -1;

    /* Joint world matrices from the local TRS chain, so the inverse binds agree with the node tree exactly. */
    for (int pass = 0; pass < nj; pass++) {
        int progress = 0;
        for (int j = 0; j < nj; j++) {
            if (done[j]) continue;
            int p = m->parent[j];
            if (p >= 0 && p < nj && p != j && !done[p]) continue;
            float q[4];
            double local[12];
            quat_norm(m->jq + j * 4, q);
            trs_matrix(q, m->js + j * 3, m->jt + j * 3, local);
            if (p >= 0 && p < nj && p != j) mat_mul34(world + p * 12, local, world + j * 12);
            else memcpy(world + j * 12, local, sizeof local);
            done[j] = 1; progress = 1;
        }
        if (!progress) break;
    }
    for (int j = 0; j < nj; j++) {   /* a joint in a parent cycle hangs from the root with its local transform */
        if (done[j]) continue;
        float q[4];
        quat_norm(m->jq + j * 4, q);
        trs_matrix(q, m->js + j * 3, m->jt + j * 3, world + j * 12);
    }

    /* root */
    int nk = 0;
    gl_node_name(&g, m->name);
    sh_text_append_str(&g.nodes, ",\"rotation\":[-0.707106781,0,0,0.707106781]");
    for (int s = 0, node = first_mesh_node; s < ns; s++) if (mesh_of[s] >= 0) { if (!m->skinned) kids[nk++] = node; node++; }
    for (int j = 0; j < nj; j++) { int p = m->parent[j]; if (p < 0 || p >= nj || p == j || !done[j]) kids[nk++] = first_joint + j; }
    for (int t = 0; t < nt; t++) if (tag_joint[t] < 0) kids[nk++] = first_tag + t;
    for (int pi = 0; pi < np; pi++) kids[nk++] = first_piece + pi;
    gl_children(&g.nodes, kids, nk);
    sh_text_append_str(&g.nodes, ",\"extras\":{\"doomName\":");
    sh_asset_json_string(&g.nodes, m->name);
    sh_text_append_str(&g.nodes, ",\"doomType\":");
    sh_asset_json_string(&g.nodes, m->type);
    if (m->mesh[0]) { sh_text_append_str(&g.nodes, ",\"doomMesh\":"); sh_asset_json_string(&g.nodes, m->mesh); }
    if (m->skeleton[0]) { sh_text_append_str(&g.nodes, ",\"doomSkeleton\":"); sh_asset_json_string(&g.nodes, m->skeleton); }
    sh_text_append_str(&g.nodes, "}}");

    /* surface nodes */
    for (int s = 0; s < ns; s++) {
        if (mesh_of[s] < 0) continue;
        gl_node_name(&g, m->surf[s].name);
        tb_printf(&g.nodes, ",\"mesh\":%d", mesh_of[s]);
        if (m->skinned) sh_text_append_str(&g.nodes, ",\"skin\":0");
        sh_text_append(&g.nodes, "}", 1);
    }
    /* joints */
    for (int j = 0; j < nj; j++) {
        float q[4];
        nk = 0;
        for (int c = 0; c < nj; c++) if (c != j && m->parent[c] == j && done[c]) kids[nk++] = first_joint + c;
        for (int t = 0; t < nt; t++) if (tag_joint[t] == j) kids[nk++] = first_tag + t;
        gl_node_name(&g, m->joint[j]);
        quat_norm(m->jq + j * 4, q);
        tb_vec(&g.nodes, "translation", m->jt + j * 3, 3);
        tb_vec(&g.nodes, "rotation", q, 4);
        tb_vec(&g.nodes, "scale", m->js + j * 3, 3);
        gl_children(&g.nodes, kids, nk);
        sh_text_append(&g.nodes, "}", 1);
    }
    /* attach tags: empties */
    for (int t = 0; t < nt; t++) {
        float q[4];
        gl_node_name(&g, m->tags[t].name);
        quat_norm(m->tags[t].rot, q);
        tb_vec(&g.nodes, "translation", m->tags[t].trans, 3);
        tb_vec(&g.nodes, "rotation", q, 4);
        sh_text_append_str(&g.nodes, ",\"extras\":{\"doomAttachTag\":true,\"joint\":");
        sh_asset_json_string(&g.nodes, m->tags[t].parent);
        sh_text_append_str(&g.nodes, "}}");
    }
    /* breakable pieces (dmodel): transforms + convex hulls */
    for (int pi = 0; pi < np; pi++) {
        const sh_export_piece *pc = &m->pieces[pi];
        char pname[48];
        float q[4];
        _snprintf_s(pname, sizeof pname, _TRUNCATE, "piece_%d", pi);
        gl_node_name(&g, pname);
        mat3_to_quat(pc->rot, q);
        tb_vec(&g.nodes, "translation", pc->trans, 3);
        tb_vec(&g.nodes, "rotation", q, 4);
        if (piece_mesh[pi] >= 0) tb_printf(&g.nodes, ",\"mesh\":%d", piece_mesh[pi]);
        tb_printf(&g.nodes, ",\"extras\":{\"doomBreakablePiece\":%d", pi);
        tb_vec(&g.nodes, "bounds", pc->bounds, 6);
        sh_text_append_str(&g.nodes, "}}");
    }

    /* Stage resolved base-color PNGs once, without retaining them all in memory. */
    if (m->prim == 4 && m->uv) {
        for (int i = 0; i < nmat; i++) {
            export_progress(c, SH_EXPORT_MATERIALS, (unsigned)i, (unsigned)nmat);
            unsigned char *rgba = NULL, *png = NULL;
            unsigned tw = 0, th = 0;
            size_t png_len = 0;
            int own_rgba = 0, sampler = 0;
            if (has_pages[i]) {
                rgba = pages[i].rgba; tw = pages[i].w; th = pages[i].h;
                sampler = 1;
            } else {
                char ignore_why[SH_ASSETS_WHY_MAX];
                if (asset_rgba(SH_ASSET_MATERIAL | flags, mat_names[i], &rgba, &tw, &th, ignore_why, sizeof ignore_why) == 1)
                    own_rgba = 1;
            }
            if (rgba && tw && th) {
                png = sh_asset_png_encode(rgba, tw, th, 4, &png_len);
                if (own_rgba) free(rgba);
                if (!png) {
                    error = "A resolved model texture could not be encoded as PNG.";
                    goto fail;
                }
                int staged = sh_glb_stage_png(&images, png, png_len);
                free(png);
                if (!staged) {
                    error = "A model texture could not be staged in the chosen folder.";
                    goto fail;
                }
                if (g.ntexs) sh_text_append(&g.texs, ",", 1);
                if (sampler == 1) g.has_pages_sampler = 1;
                tb_printf(&g.texs, "{\"sampler\":%d,\"source\":%d}", sampler, g.ntexs);
                mat_tex[i] = g.ntexs++;
            }
        }
    }

    if (m->prim == 4 && m->uv && nmat) export_progress(c, SH_EXPORT_MATERIALS, (unsigned)nmat, (unsigned)nmat);
    /* Animation and skin accessors share the geometry buffer. */
    if (m->nanims && m->anims && nj > 0) {
        for (uint32_t ai = 0; ai < m->nanims; ++ai) {
            const sh_export_anim *a = &m->anims[ai];
            if (!a->ntracks || !a->tracks) continue;
            sh_text_buf ch = { 0 }, sp = { 0 };
            int nsp = 0;
            for (uint32_t ti = 0; ti < a->ntracks; ++ti) {
                const sh_export_anim_track *tr = &a->tracks[ti];
                if (!tr->nkeys || !tr->times || !tr->values || tr->joint >= (uint32_t)nj) continue;
                float tmin = tr->times[0], tmax = tr->times[tr->nkeys - 1u];
                int a_in = gl_accessor(&g, tr->times, tr->nkeys, 5126, "SCALAR", 1, 0, 0, &tmin, &tmax);
                const char *path_str = tr->path == 0 ? "rotation" : tr->path == 1 ? "scale" : "translation";
                int comps = tr->path == 0 ? 4 : 3;
                const char *vtype = tr->path == 0 ? "VEC4" : "VEC3";
                int a_out = gl_accessor(&g, tr->values, tr->nkeys, 5126, vtype, comps, 0, 0, NULL, NULL);
                if (nsp++) { sh_text_append(&sp, ",", 1); sh_text_append(&ch, ",", 1); }
                tb_printf(&sp, "{\"input\":%d,\"interpolation\":\"LINEAR\",\"output\":%d}", a_in, a_out);
                tb_printf(&ch, "{\"sampler\":%d,\"target\":{\"node\":%d,\"path\":\"%s\"}}",
                          nsp - 1, first_joint + (int)tr->joint, path_str);
            }
            if (nsp && !ch.oom && !sp.oom) {
                if (g.nanims++) sh_text_append(&g.anims, ",", 1);
                sh_text_append_str(&g.anims, "{\"name\":");
                sh_asset_json_string(&g.anims, a->name);
                sh_text_append_str(&g.anims, ",\"channels\":[");
                sh_text_append(&g.anims, ch.p, ch.n);
                sh_text_append_str(&g.anims, "],\"samplers\":[");
                sh_text_append(&g.anims, sp.p, sp.n);
                sh_text_append(&g.anims, "]", 1);
                if (a->additive) sh_text_append_str(&g.anims, ",\"extras\":{\"doomAdditive\":true}");
                sh_text_append(&g.anims, "}", 1);
            }
            free(ch.p); free(sp.p);
        }
    }

    int a_ibm = -1;
    if (m->skinned) {
        for (int j = 0; j < nj; j++) inverse_bind(world + j * 12, ibm + j * 16);
        a_ibm = gl_accessor(&g, ibm, (size_t)nj, 5126, "MAT4", 16, 0, 0, NULL, NULL);
    }
    for (int i = 0; i < nmat; i++) {
        if (g.nmats++) sh_text_append(&g.mats, ",", 1);
        sh_text_append_str(&g.mats, "{\"name\":");
        sh_asset_json_string(&g.mats, mat_names[i]);
        if (mat_tex[i] >= 0) {
            tb_printf(&g.mats, ",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":%d},\"metallicFactor\":0,\"roughnessFactor\":1}}", mat_tex[i]);
        } else {
            sh_text_append_str(&g.mats, ",\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.8,0.8,0.8,1],\"metallicFactor\":0,\"roughnessFactor\":1}}");
        }
    }

    xb_pad(&g.bin, 4, 0);
    uint64_t limit = GLB_FILE_LIMIT;
    int embed = g.bin.n + images.padded_size <= limit;
    size_t geom_views = g.views.n;
    int geom_count = g.nviews;
    for (;;) {
        /* Size both the padded chunks and their headers. JSON can itself push a
         * nearly-full embedded file over the limit, requiring a second layout. */
        uint64_t bin_len = g.bin.n;
        if (!embed && !sh_glb_companion_name(&images)) {
            error = "The model's companion texture folder could not be prepared.";
            goto fail;
        }
        g.views.n = geom_views;
        g.nviews = geom_count;
        g.imgs.n = 0;
        for (int mat = 0; mat < nmat; mat++) {
            int id = mat_tex[mat];
            if (id < 0) continue;
            if (id) sh_text_append(&g.imgs, ",", 1);
            if (embed) {
                size_t len = images.lengths[id];
                if (g.nviews) sh_text_append(&g.views, ",", 1);
                tb_printf(&g.views, "{\"buffer\":0,\"byteOffset\":%llu,\"byteLength\":%zu}",
                          (unsigned long long)bin_len, len);
                tb_printf(&g.imgs, "{\"bufferView\":%d,\"mimeType\":\"image/png\",\"name\":", g.nviews++);
                bin_len += ((uint64_t)len + 3u) & ~(uint64_t)3u;
            } else {
                tb_printf(&g.imgs, "{\"uri\":\"%s/%d.png\",\"name\":", images.companion, id);
            }
            sh_asset_json_string(&g.imgs, mat_names[mat]);
            sh_text_append(&g.imgs, "}", 1);
        }
        gl_document(&g, m, ns, nj, mesh_of, first_mesh_node, first_joint, a_ibm, bin_len);
        if (g.js.oom || g.acc.oom || g.views.oom || g.meshes.oom || g.nodes.oom || g.mats.oom ||
            g.imgs.oom || g.texs.oom || g.anims.oom || g.bin.oom) goto fail;
        uint64_t total = 20 + (uint64_t)g.js.n + (bin_len ? 8 + bin_len : 0);
        if (total <= limit) break;
        if (!embed || !images.count) {
            error = "The model geometry and metadata alone exceed the GLB file-size limit.";
            goto fail;
        }
        embed = 0;
    }
    export_progress(c, SH_EXPORT_WRITING, 0, 0);
    if (!sh_glb_publish(&images, g.js.p, g.js.n, g.bin.p, g.bin.n, embed)) {
        error = "Windows could not publish the complete GLB and its textures in the chosen folder.";
        goto fail;
    }
    note_file(c, target);
    if (!embed) {
        strcpy_s(c->glb_companion, sizeof c->glb_companion, images.companion);
        wchar_t *slash = wcsrchr(target, L'\\');
        if (slash) {
            for (unsigned i = 0; i < images.count; i++) {
                wchar_t file[4096];
                _snwprintf_s(file, _countof(file), _TRUNCATE, L"%.*ls%hs\\%u.png",
                             (int)(slash + 1 - target), target, images.companion, i);
                note_file(c, file);
            }
        }
    }
    ok = 1;
    goto cleanup;
fail:
    ok = sh_asset_fail(c->why, c->why_cap, "%s", error);
cleanup:
    sh_glb_images_free(&images);
    for (int i = 0; i < nmat; i++) if (has_pages && has_pages[i]) sh_asset_model_pages_atlas_free(&pages[i]);
    gl_free(&g); free(mesh_of); free(piece_mesh); free(mat_names); free(mat_tex); free(pages); free(has_pages);
    free(kids); free(world); free(done); free(ibm); free(tag_joint);
    return ok;
}

/* ===================================================================================== Wavefront OBJ */

/* A token OBJ and MTL readers split on whitespace: spaces become underscores (DOOM names carry none). */
static void obj_token(sh_text_buf *t, const char *s)
{
    for (; *s; s++) { char c = (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ? '_' : *s; sh_text_append(t, &c, 1); }
}

/* The .obj and .mtl beside it, plus textures/<material>.png for every material whose albedo decodes. Y-up, as the
 * GLB root turns it: (x, y, z) -> (x, z, -y). */
static int write_obj(xctx *c, const sh_export_model *m, const char *stem, int flags)
{
    if (!m->nv || !m->ns) return sh_asset_fail(c->why, c->why_cap, "This asset has no geometry to write as OBJ; export GLB for its joints.");
    sh_text_buf o = {0}, mt = {0};
    char rel[EXPORT_PATH_MAX], file[EXPORT_NAME_MAX];
    const char *mtl_leaf = leaf_of(stem);
    int tri = m->prim == 4, has_uv = tri && m->uv, has_n = tri && m->nrm;

    /* Pre-resolve any landPageFile (.pages) atlases so OBJ surfaces using them get repacked [0,1]^2 UVs. */
    char (*mat_names)[256] = (char (*)[256])calloc(m->ns, 256);
    sh_pages_atlas *pages = (sh_pages_atlas *)calloc(m->ns, sizeof *pages);
    unsigned char *has_pages = (unsigned char *)calloc(m->ns, 1);
    uint32_t nmat = 0;
    if (!mat_names || !pages || !has_pages) {
        free(mat_names); free(pages); free(has_pages);
        return sh_asset_fail(c->why, c->why_cap, "There was not enough memory to write this model.");
    }
    for (uint32_t s = 0; s < m->ns; s++) {
        const char *mat = m->surf[s].material;
        if (!mat[0]) continue;
        int seen = 0;
        for (uint32_t p = 0; p < nmat; p++) if (!strcmp(mat_names[p], mat)) { seen = 1; break; }
        if (!seen) {
            strcpy_s(mat_names[nmat], 256, mat);
            if (has_uv && sh_asset_model_pages_atlas(mat, flags, m->uv, m->nv, m->idx, m->ni, m->surf, m->ns, &pages[nmat]) == 1)
                has_pages[nmat] = 1;
            nmat++;
        }
    }

    tb_printf(&o, "# %s exported by SnapMap+ from DOOM (2016)\n", m->name);
    sh_text_append_str(&o, "mtllib ");
    obj_token(&o, mtl_leaf);
    sh_text_append_str(&o, ".mtl\no ");
    obj_token(&o, m->mesh[0] ? m->mesh : m->name);
    sh_text_append(&o, "\n", 1);
    for (uint32_t v = 0; v < m->nv; v++) {
        const float *p = m->pos + (size_t)v * 3;
        sh_text_append_str(&o, "v "); tb_float(&o, p[0]); sh_text_append(&o, " ", 1); tb_float(&o, p[2]);
        sh_text_append(&o, " ", 1); tb_float(&o, -p[1]); sh_text_append(&o, "\n", 1);
    }
    if (has_uv) for (uint32_t v = 0; v < m->nv; v++) {
        sh_text_append_str(&o, "vt "); tb_float(&o, m->uv[v * 2]); sh_text_append(&o, " ", 1);
        tb_float(&o, 1.0f - m->uv[v * 2 + 1]); sh_text_append(&o, "\n", 1);
    }
    if (has_n) for (uint32_t v = 0; v < m->nv; v++) {
        float n[3];
        unpack_normal(m->nrm + (size_t)v * 4, n);
        sh_text_append_str(&o, "vn "); tb_float(&o, n[0]); sh_text_append(&o, " ", 1); tb_float(&o, n[2]);
        sh_text_append(&o, " ", 1); tb_float(&o, -n[1]); sh_text_append(&o, "\n", 1);
    }
    uint32_t next_v = m->nv;
    for (uint32_t s = 0; s < m->ns; s++) {
        const sh_export_surface *sf = &m->surf[s];
        uint32_t first = sf->first, count = sf->count;
        if (m->prim == 0 && !m->ni) { first = 0; count = m->nv; }
        if (!count || (m->ni && (first > m->ni || count > m->ni - first))) continue;
        int mi = -1;
        if (sf->material[0]) for (uint32_t p = 0; p < nmat; p++) if (!strcmp(mat_names[p], sf->material)) { mi = (int)p; break; }
        if (mi >= 0 && has_pages[mi] && tri && m->ni) {
            pg_mesh pm;
            if (!pg_remap_surface(m, sf, &pages[mi], &pm)) { o.oom = 1; break; }
            if (pm.nv && pm.ni) {
                for (uint32_t v = 0; v < pm.nv; v++) {
                    const float *p = pm.pos + (size_t)v * 3;
                    sh_text_append_str(&o, "v "); tb_float(&o, p[0]); sh_text_append(&o, " ", 1); tb_float(&o, p[2]);
                    sh_text_append(&o, " ", 1); tb_float(&o, -p[1]); sh_text_append(&o, "\n", 1);
                }
                for (uint32_t v = 0; v < pm.nv; v++) {
                    sh_text_append_str(&o, "vt "); tb_float(&o, pm.uv[v * 2]); sh_text_append(&o, " ", 1);
                    tb_float(&o, 1.0f - pm.uv[v * 2 + 1]); sh_text_append(&o, "\n", 1);
                }
                if (has_n) for (uint32_t v = 0; v < pm.nv; v++) {
                    const float *n = pm.nrm + (size_t)v * 3;
                    sh_text_append_str(&o, "vn "); tb_float(&o, n[0]); sh_text_append(&o, " ", 1); tb_float(&o, n[2]);
                    sh_text_append(&o, " ", 1); tb_float(&o, -n[1]); sh_text_append(&o, "\n", 1);
                }
                sh_text_append_str(&o, "g "); obj_token(&o, sf->name); sh_text_append(&o, "\n", 1);
                sh_text_append_str(&o, "usemtl "); obj_token(&o, sf->material); sh_text_append(&o, "\n", 1);
                for (uint32_t i = 0; i + 3u <= pm.ni; i += 3u) {
                    sh_text_append_str(&o, "f");
                    for (unsigned k = 0; k < 3u; k++) {
                        uint32_t v = next_v + pm.idx[i + k] + 1u;
                        if (has_n) tb_printf(&o, " %u/%u/%u", v, v, v);
                        else tb_printf(&o, " %u/%u", v, v);
                    }
                    sh_text_append(&o, "\n", 1);
                }
                next_v += pm.nv;
            }
            pg_mesh_free(&pm);
            continue;
        }
        sh_text_append_str(&o, "g "); obj_token(&o, sf->name); sh_text_append(&o, "\n", 1);
        if (sf->material[0]) { sh_text_append_str(&o, "usemtl "); obj_token(&o, sf->material); sh_text_append(&o, "\n", 1); }
        unsigned per = tri ? 3 : m->prim == 1 ? 2 : 1;
        for (uint32_t i = 0; i + per <= count; i += per) {
            sh_text_append_str(&o, tri ? "f" : per == 2 ? "l" : "p");
            for (unsigned k = 0; k < per; k++) {
                uint32_t v = (m->ni ? m->idx[first + i + k] : first + i + k) + 1u;
                if (has_uv && has_n) tb_printf(&o, " %u/%u/%u", v, v, v);
                else if (has_uv) tb_printf(&o, " %u/%u", v, v);
                else if (has_n) tb_printf(&o, " %u//%u", v, v);
                else tb_printf(&o, " %u", v);
            }
            sh_text_append(&o, "\n", 1);
        }
        if (m->prim == 0 && !m->ni) break;
    }
    /* .mtl: one entry per distinct material, with its albedo (or repacked .pages atlas) when it decodes */
    tb_printf(&mt, "# materials of %s\n", m->name);
    for (uint32_t i = 0; i < nmat; i++) {
        export_progress(c, SH_EXPORT_MATERIALS, i, nmat);
        const char *mat = mat_names[i];
        sh_text_append_str(&mt, "\nnewmtl "); obj_token(&mt, mat);
        sh_text_append_str(&mt, "\nKd 0.8 0.8 0.8\nKs 0 0 0\nd 1\nillum 1\n");
        unsigned char *rgba = NULL;
        unsigned w = 0, h = 0;
        int own_rgba = 0;
        if (has_pages[i]) {
            rgba = pages[i].rgba; w = pages[i].w; h = pages[i].h;
        } else {
            char why[SH_ASSETS_WHY_MAX];
            if (has_uv && asset_rgba(SH_ASSET_MATERIAL | flags, mat, &rgba, &w, &h, why, sizeof why) == 1)
                own_rgba = 1;
        }
        if (rgba && w && h) {
            char tex[EXPORT_NAME_MAX], trel[EXPORT_PATH_MAX];
            _snprintf_s(tex, sizeof tex, _TRUNCATE, "textures/%s.png", mat);
            if (sh_asset_export_safe_relpath(tex, trel, sizeof trel) && put_png(c, trel, rgba, w, h, 4)) {
                for (char *q = trel; *q; q++) if (*q == '\\') *q = '/';
                sh_text_append_str(&mt, "map_Kd "); obj_token(&mt, trel); sh_text_append(&mt, "\n", 1);
            }
        }
        if (own_rgba) free(rgba);
    }
    if (nmat) export_progress(c, SH_EXPORT_MATERIALS, nmat, nmat);
    for (uint32_t i = 0; i < nmat; i++) if (has_pages[i]) sh_asset_model_pages_atlas_free(&pages[i]);
    free(mat_names); free(pages); free(has_pages);
    export_progress(c, SH_EXPORT_WRITING, 0, 0);
    int ok = !o.oom && !mt.oom;
    if (!ok) sh_asset_fail(c->why, c->why_cap, "There was not enough memory to write this model.");
    if (ok) { _snprintf_s(file, sizeof file, _TRUNCATE, "%s.obj", mtl_leaf); ok = sh_asset_export_safe_relpath(file, rel, sizeof rel) && put_file(c, rel, o.p, o.n); }
    if (ok) { _snprintf_s(file, sizeof file, _TRUNCATE, "%s.mtl", mtl_leaf); ok = sh_asset_export_safe_relpath(file, rel, sizeof rel) && put_file(c, rel, mt.p, mt.n); }
    if (!ok && !c->why[0]) sh_asset_fail(c->why, c->why_cap, "The OBJ file could not be written.");
    free(o.p); free(mt.p);
    return ok;
}

/* ===================================================================================== the formats */

static int fmt_is(const char *f, const char *x) { return f && !strcmp(f, x); }

/* Whether `format` applies to the asset's class. */
static int format_allowed(int kind, const char *format)
{
    int cl = class_of(kind), k = base_kind(kind);
    if (fmt_is(format, "raw")) return 1;
    if (fmt_is(format, "decl")) return cl != CL_VIDEO && k != SH_ASSET_VTONLY;
    if (fmt_is(format, "glb")) return cl == CL_MODEL || k == SH_ASSET_ANIMATION;
    if (fmt_is(format, "obj")) return cl == CL_MODEL && k != SH_ASSET_SKELETON;
    if (fmt_is(format, "png")) return cl == CL_IMAGE || cl == CL_MEDIA;
    if (fmt_is(format, "channels")) return k == SH_ASSET_MATERIAL || k == SH_ASSET_DECALATLAS || k == SH_ASSET_IMAGE;
    if (fmt_is(format, "wav") || fmt_is(format, "wav_all")) return cl == CL_SOUND;
    return 0;
}

static int format_is_folder(const char *format)
{
    return fmt_is(format, "obj") || fmt_is(format, "channels") || fmt_is(format, "wav_all");
}

/* The file (or, for folder formats, the stem) one asset exports under, relative and canonical. */
static int plan_name(int kind, const char *name, const char *format, int variant, char *out, size_t cap,
                     char *why, size_t why_cap)
{
    sh_imgpreview_record rec;
    int cl = class_of(kind);
    if (cl == CL_SOUND && (fmt_is(format, "wav") || fmt_is(format, "raw") || fmt_is(format, "wav_all"))) {
        sh_export_sound s;
        if (!sh_asset_audio_export(kind, name, &s, why, why_cap)) return 0;
        if (variant < 0 || variant >= s.variants) variant = 0;
        if (fmt_is(format, "wav_all")) strncpy_s(out, cap, s.event, _TRUNCATE);
        else sound_name(&s, variant, s.variants > 1, fmt_is(format, "wav") ? ".wav" : ".wem", out, cap);
        sh_asset_audio_export_free(&s);
        return 1;
    }
    if (cl == CL_VIDEO) { strncpy_s(out, cap, name, _TRUNCATE); return 1; }
    if (fmt_is(format, "raw")) {
        if (base_kind(kind) == SH_ASSET_VTONLY) return sh_asset_fail(why, why_cap, "This material lives only in the virtual texture: it has no archive file. Export PNG instead.");
        if (!sh_imgpreview_lookup(kind, name, &rec)) return sh_asset_fail(why, why_cap, "This asset is not in the game's files.");
        raw_name(&rec, out, cap);
        return 1;
    }
    if (fmt_is(format, "decl")) { decl_name(name, out, cap); return 1; }
    if (fmt_is(format, "glb")) { converted_name(kind, name, ".glb", out, cap); return 1; }
    if (fmt_is(format, "png")) { converted_name(kind, name, ".png", out, cap); return 1; }
    converted_name(kind, name, "", out, cap);   /* obj, channels: the stem */
    return 1;
}

static int export_raw(xctx *c, int kind, const char *name, const char *rel_name)
{
    if (class_of(kind) == CL_VIDEO) {
        wchar_t src[EXPORT_PATH_MAX], full[EXPORT_PATH_MAX * 2];
        char rel[EXPORT_PATH_MAX];
        if (!sh_imgpreview_loose_path(kind, name, src, EXPORT_PATH_MAX)) return sh_asset_fail(c->why, c->why_cap, "This video is not in the game's files.");
        if (!sh_asset_export_safe_relpath(rel_name, rel, sizeof rel) || !join_path(c->root, rel, full, sizeof full / sizeof full[0]))
            return sh_asset_fail(c->why, c->why_cap, "The export path for %s is too long.", leaf_of(rel_name));
        make_parent_dirs(full);
        if (!CopyFileW(src, full, FALSE))
            return sh_asset_fail(c->why, c->why_cap, "Windows could not write %s: %s.", leaf_of(rel_name), win_reason(GetLastError()));
        note_file(c, full);
        return 1;
    }
    if (base_kind(kind) == SH_ASSET_VTONLY) {
        sh_asset_fail(c->why, c->why_cap, "This material lives only in the virtual texture: it has no archive file.");
        return -1;
    }
    sh_imgpreview_record rec;
    unsigned char *b = NULL;
    size_t n = 0;
    int r = sh_imgpreview_read_record(kind, name, EXPORT_RAW_READ_MAX, &rec, &b, &n);
    if (r == SH_IMGPREVIEW_READ_OK && !n) { free(b); sh_asset_fail(c->why, c->why_cap, "This is an empty placeholder row: the game keeps no data under this name."); return -1; }
    if (r == SH_IMGPREVIEW_READ_TOO_LARGE) return sh_asset_fail(c->why, c->why_cap, "This record is too large to export here.");
    if (r != SH_IMGPREVIEW_READ_OK) { free(b); return sh_asset_fail(c->why, c->why_cap, "This asset could not be read from the game's files."); }
    int ok = put_named(c, rel_name, b, n);
    free(b);
    return ok;
}

static int export_decl(xctx *c, int kind, const char *name, const char *rel_name)
{
    sh_imgpreview_record rec;
    char *owned = NULL;
    unsigned char *bytes = NULL;
    const char *text = NULL;
    size_t len = 0;
    if (!read_decl_utf8(kind, name, &owned, &bytes, &text, &len, &rec, c->why, c->why_cap)) return 0;
    int ok = put_named(c, rel_name, text, len);
    free(owned); free(bytes);
    return ok;
}

static int export_png(xctx *c, int kind, const char *name, const char *rel_name)
{
    unsigned char *rgba = NULL;
    unsigned w = 0, h = 0;
    int r = asset_rgba(kind, name, &rgba, &w, &h, c->why, c->why_cap);
    if (r != 1) return r;
    int ok = put_png(c, rel_name, rgba, w, h, 4);
    free(rgba);
    return ok;
}

/* <stem>_<channel>.png for every channel image, plus <stem>.decl for a material. */
static int export_channels(xctx *c, int kind, const char *name, const char *stem)
{
    sh_asset_channel_ref refs[EXPORT_CHANNELS_MAX];
    int vt = 0, flags = kind_flags(kind), n = sh_asset_material_channels(kind, name, refs, EXPORT_CHANNELS_MAX, &vt), wrote = 0;
    char file[EXPORT_NAME_MAX];
    const char *albedo = NULL;
    for (int i = 0; i < n; i++) if (!strcmp(refs[i].channel, "albedo")) albedo = refs[i].image;
    for (int i = 0; i < n; i++) {
        unsigned char *rgba = NULL;
        unsigned w = 0, h = 0;
        if (!image_rgba(refs[i].image, flags, &rgba, &w, &h, c->why, c->why_cap)) return 0;
        _snprintf_s(file, sizeof file, _TRUNCATE, "%s_%s.png", leaf_of(stem), refs[i].channel);
        int ok;
        if (!strcmp(refs[i].channel, "alpha")) {
            /* the albedo's alpha, or the alpha image's red, as grey */
            int from_alpha = albedo && !_stricmp(albedo, refs[i].image);
            size_t px = (size_t)w * h;
            for (size_t p = 0; p < px; p++) rgba[p] = rgba[p * 4 + (from_alpha ? 3 : 0)];
            ok = put_png(c, file, rgba, w, h, 1);
        } else ok = put_png(c, file, rgba, w, h, 4);
        free(rgba);
        if (!ok) return 0;
        wrote++;
    }
    if (!albedo && base_kind(kind) == SH_ASSET_MATERIAL && (vt || vt_reader())) {
        unsigned char *rgba = NULL;
        unsigned w = 0, h = 0;
        if (vt_rgba(name, &rgba, &w, &h, c->why, c->why_cap) == 1) {
            _snprintf_s(file, sizeof file, _TRUNCATE, "%s_albedo.png", leaf_of(stem));
            int ok = put_png(c, file, rgba, w, h, 4);
            free(rgba);
            if (!ok) return 0;
            wrote++;
        }
    }
    if (base_kind(kind) == SH_ASSET_MATERIAL) {
        _snprintf_s(file, sizeof file, _TRUNCATE, "%s.decl", leaf_of(stem));
        if (!export_decl(c, kind, name, file)) return 0;
        wrote++;
    }
    if (!wrote) return sh_asset_fail(c->why, c->why_cap, "This asset draws no channel images.");
    return 1;
}

static int export_model(xctx *c, int kind, const char *name, const char *format, const char *rel_name)
{
    sh_export_model m;
    int r = sh_asset_model_export(kind, name, &m, c->why, c->why_cap);
    if (r != 1) return r;
    int ok;
    if (fmt_is(format, "obj")) ok = write_obj(c, &m, rel_name, kind_flags(kind));
    else ok = write_glb(c, &m, kind_flags(kind), rel_name);
    sh_asset_model_export_free(&m);
    return ok;
}

/* Every variant (all), or just `variant`, as WAV or .wem. */
static int export_sound(xctx *c, int kind, const char *name, int want_wav, int all, int variant, const char *single_rel)
{
    sh_export_sound s;
    char file[EXPORT_NAME_MAX];
    if (!sh_asset_audio_export(kind, name, &s, c->why, c->why_cap)) return 0;
    int first = all ? 0 : variant, last = all ? s.variants : variant + 1, ok = 1;
    if (first < 0 || first >= s.variants) { sh_asset_audio_export_free(&s); return sh_asset_fail(c->why, c->why_cap, "That variant is not part of this sound."); }
    for (int v = first; ok && v < last; v++) {
        unsigned char *b = NULL;
        size_t n = 0;
        ok = sh_asset_audio_export_media(&s, v, want_wav, &b, &n, c->why, c->why_cap);
        if (!ok) break;
        if (single_rel) strncpy_s(file, sizeof file, single_rel, _TRUNCATE);
        else sound_name(&s, v, s.variants > 1, want_wav ? ".wav" : ".wem", file, sizeof file);
        ok = put_named(c, file, b, n);
        free(b);
    }
    sh_asset_audio_export_free(&s);
    return ok;
}

/* One asset in one format; rel is the file name (single-file formats) or stem (folder formats). Returns 1, 0, or -1
 * when the asset holds nothing that format writes. */
static int export_as(xctx *c, int kind, const char *name, const char *format, int variant, const char *rel)
{
    int cl = class_of(kind);
    if (fmt_is(format, "raw")) {
        if (cl == CL_SOUND) return export_sound(c, kind, name, 0, 0, variant, rel);
        return export_raw(c, kind, name, rel);
    }
    if (fmt_is(format, "decl")) return export_decl(c, kind, name, rel);
    if (fmt_is(format, "glb") || fmt_is(format, "obj")) return export_model(c, kind, name, format, rel);
    if (fmt_is(format, "png")) return export_png(c, kind, name, rel);
    if (fmt_is(format, "channels")) return export_channels(c, kind, name, rel);
    if (fmt_is(format, "wav")) return export_sound(c, kind, name, 1, 0, variant, rel);
    if (fmt_is(format, "wav_all")) return export_sound(c, kind, name, 1, 1, 0, NULL);
    return sh_asset_fail(c->why, c->why_cap, "That export format is not supported.");
}

/* ===================================================================================== arguments */

static int arg_string(const sh_json_object *o, const char *key, char *out, size_t cap)
{
    const char *v = sh_json_object_get(o, key);
    size_t n = 0;
    if (!v || v[0] != '"') return 0;
    return sh_json_decode_string(v, strlen(v), out, cap, &n) && n < cap;
}

static long long arg_int(const sh_json_object *o, const char *key, long long def, long long lo, long long hi)
{
    const char *v = sh_json_object_get(o, key);
    char *end = NULL;
    if (!v) return def;
    long long n = _strtoi64(v, &end, 10);
    if (end == v || *end || n < lo || n > hi) return def;
    return n;
}

static int arg_true(const sh_json_object *o, const char *key)
{
    const char *v = sh_json_object_get(o, key);
    return v && !strcmp(v, "true");
}

#define EXPORT_ARGS_MAX (8u * 1024u * 1024u)

static int parse_args(const char *args, sh_json_object *o)
{
    memset(o, 0, sizeof *o);
    if (!args || !args[0]) args = "{}";
    size_t n = strlen(args);
    return n <= EXPORT_ARGS_MAX && sh_json_parse_object(args, n, 8, o);
}

/* ===================================================================================== the slot operations */

int sh_asset_export_one(const sh_assets_call *call, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_json_object args;
    char path[EXPORT_PATH_MAX * 3], rel[EXPORT_NAME_MAX];
    const char *format = call->action ? call->action : "";
    if (fmt_is(format, "png_channels")) format = "channels";   /* the same export under its longer name */
    if (!format_allowed(call->kind, format)) return sh_asset_fail(why, why_cap, "This asset cannot be exported as %s.", format[0] ? format : "that");
    if (!parse_args(call->args, &args)) return sh_asset_fail(why, why_cap, "The export request was not a valid JSON object.");
    int variant = (int)arg_int(&args, "variant", 0, 0, SH_EXPORT_SOUND_VARIANTS - 1);
    int plan = arg_true(&args, "plan");
    int have_path = arg_string(&args, "path", path, sizeof path);
    sh_json_object_free(&args);
    if (!plan_name(call->kind, call->name, format, variant, rel, sizeof rel, why, why_cap)) return 0;
    if (plan) {
        sh_text_append_str(out, "{\"plan\":true,\"format\":");
        sh_asset_json_string(out, format);
        sh_text_append_str(out, ",\"folder\":");
        sh_text_append_str(out, format_is_folder(format) ? "true" : "false");
        sh_text_append_str(out, ",\"name\":");
        sh_asset_json_string(out, rel);
        sh_text_append_str(out, ",\"fileName\":");
        sh_asset_json_string(out, leaf_of(rel));
        sh_text_append(out, "}", 1);
        return 1;
    }
    if (!have_path) return sh_asset_fail(why, why_cap, "Choose where to save the export first.");

    xctx c;
    memset(&c, 0, sizeof c);
    c.why = why; c.why_cap = why_cap;
    if (call->op == SH_ASSETS_EXPORT_TRACKED) c.progress = (const sh_assets_progress_call *)call;
    char leaf[EXPORT_NAME_MAX];
    if (format_is_folder(format)) {
        if (!root_path(path, c.root, EXPORT_PATH_MAX)) return sh_asset_fail(why, why_cap, "That folder is not a place the export can write to.");
        strncpy_s(leaf, sizeof leaf, leaf_of(rel), _TRUNCATE);
    } else {
        /* The chosen file: its folder is the root, its name the leaf. */
        wchar_t full[EXPORT_PATH_MAX];
        if (!root_path(path, full, EXPORT_PATH_MAX)) return sh_asset_fail(why, why_cap, "That file is not a place the export can write to.");
        wchar_t *slash = wcsrchr(full, L'\\');
        if (!slash || !slash[1]) return sh_asset_fail(why, why_cap, "That file is not a place the export can write to.");
        char u[EXPORT_NAME_MAX];
        if (!WideCharToMultiByte(CP_UTF8, 0, slash + 1, -1, u, sizeof u, NULL, NULL)) return sh_asset_fail(why, why_cap, "That file name is too long.");
        if (!sh_asset_export_safe_relpath(u, leaf, sizeof leaf) || strchr(leaf, '\\')) return sh_asset_fail(why, why_cap, "That file name cannot be written.");
        if (slash == full + 2 && full[1] == L':') slash[1] = 0; else *slash = 0;
        wcscpy_s(c.root, EXPORT_PATH_MAX, full);
    }
    int r = export_as(&c, call->kind, call->name, format, variant, leaf);
    if (r != 1) { free(c.files.p); return 0; }
    sh_text_append_str(out, "{\"ok\":true,\"format\":");
    sh_asset_json_string(out, format);
    sh_text_append_str(out, ",\"name\":");
    sh_asset_json_string(out, call->name);
    sh_text_append_str(out, ",\"path\":");
    sh_asset_json_string(out, path);
    if (c.glb_companion[0]) {
        sh_text_append_str(out, ",\"textureFolder\":");
        sh_asset_json_string(out, c.glb_companion);
    }
    tb_printf(out, ",\"count\":%d,\"files\":[", c.nfiles);
    sh_text_append(out, c.files.p ? c.files.p : "", c.files.n);
    sh_text_append_str(out, "]}");
    free(c.files.p);
    return 1;
}

/* The names a folder export walks: the explicit list, or every listed name under the prefix. */
typedef struct name_list { char *owned; const char **v; size_t n, cap; char **decoded; size_t ndecoded; } name_list;

static void names_free(name_list *l)
{
    if (l->owned) sh_iface_text_free(l->owned);
    for (size_t i = 0; i < l->ndecoded; i++) free(l->decoded[i]);
    free(l->decoded);
    free((void *)l->v);
    memset(l, 0, sizeof *l);
}

static int names_push(name_list *l, const char *s)
{
    if (l->n >= SH_EXPORT_FOLDER_MAX) return 0;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 256;
        const char **v = (const char **)realloc((void *)l->v, cap * sizeof *v);
        if (!v) return 0;
        l->v = v; l->cap = cap;
    }
    l->v[l->n++] = s;
    return 1;
}

/* Names under prefix: a name equal to it or starting with "<prefix>/" (any case); "" takes every name. */
static int under_prefix(const char *name, const char *prefix)
{
    size_t n = strlen(prefix);
    if (!n) return 1;
    return _strnicmp(name, prefix, n) == 0 && (name[n] == '/' || name[n] == 0);
}

static int names_from_catalog(name_list *l, int kind, const char *prefix)
{
    l->owned = sh_imgpreview_list(kind);
    if (!l->owned) return 0;
    for (char *p = l->owned; *p; ) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        size_t len = strlen(p);
        if (len && p[len - 1] == '\r') p[len - 1] = 0;
        if (p[0] && under_prefix(p, prefix) && !names_push(l, p)) return 0;
        if (!e) break;
        p = e + 1;
    }
    return 1;
}

/* The "names" array of the request: a JSON array of strings, kept in order. */
static int names_from_json(name_list *l, const char *arr)
{
    const char *p = arr;
    if (*p != '[') return 0;
    p++;
    size_t dcap = 0;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
        if (*p == ']') return 1;
        if (*p != '"') return 0;
        const char *s = p++;
        while (*p && *p != '"') { if (*p == '\\' && p[1]) p++; p++; }
        if (*p != '"') return 0;
        p++;
        size_t raw = (size_t)(p - s), n = 0;
        char *d = (char *)malloc(raw + 1);
        if (!d) return 0;
        if (l->ndecoded == dcap) {
            size_t ncap = dcap ? dcap * 2 : 256;
            char **dd = (char **)realloc(l->decoded, ncap * sizeof *dd);
            if (!dd) { free(d); return 0; }
            l->decoded = dd; dcap = ncap;
        }
        l->decoded[l->ndecoded++] = d;   /* owned from here, freed by names_free */
        if (!sh_json_decode_string(s, raw, d, raw + 1, &n) || !names_push(l, d)) return 0;
    }
    return 0;
}

/* What a converted folder export writes for one asset. */
static const char *converted_format(int kind, const sh_imgpreview_record *rec)
{
    switch (class_of(kind)) {
    case CL_MODEL: return rec && rec->type && !strcmp(rec->type, "articulatedFigure") ? "decl" : "glb";
    case CL_IMAGE: case CL_MEDIA: return "png";
    case CL_SOUND: return "wav_all";
    case CL_VIDEO: return "raw";
    default: return rec && rec->type && (!strcmp(rec->type, "anim")) ? "raw" : "decl";
    }
}

int sh_asset_export_folder(const sh_assets_call *call, sh_text_buf *out, char *why, size_t why_cap)
{
    sh_json_object args;
    char dir[EXPORT_PATH_MAX * 3];
    const char *mode = call->action ? call->action : "";
    const char *prefix = call->name ? call->name : "";
    int raw = !strcmp(mode, "raw");
    if (!raw && strcmp(mode, "converted") != 0) return sh_asset_fail(why, why_cap, "Choose a converted or raw folder export.");
    if (strstr(prefix, "..") || strchr(prefix, '\\') || strchr(prefix, ':') || prefix[0] == '/')
        return sh_asset_fail(why, why_cap, "That folder name cannot be exported.");
    if (!parse_args(call->args, &args)) return sh_asset_fail(why, why_cap, "The export request was not a valid JSON object.");
    long long start = arg_int(&args, "start", 0, 0, SH_EXPORT_FOLDER_MAX);
    long long count = arg_int(&args, "count", SH_EXPORT_FOLDER_SLICE, 1, SH_EXPORT_FOLDER_MAX);
    int have_dir = arg_string(&args, "dir", dir, sizeof dir);
    name_list names;
    memset(&names, 0, sizeof names);
    const char *arr = sh_json_object_get(&args, "names");
    int listed = arr ? names_from_json(&names, arr) : names_from_catalog(&names, call->kind, prefix);
    sh_json_object_free(&args);
    if (!listed) { names_free(&names); return sh_asset_fail(why, why_cap, arr ? "The folder's asset list was not valid." : "The asset catalog is not available."); }
    if (!have_dir) { names_free(&names); return sh_asset_fail(why, why_cap, "Choose a folder to export into first."); }

    xctx c;
    memset(&c, 0, sizeof c);
    if (!root_path(dir, c.root, EXPORT_PATH_MAX)) { names_free(&names); return sh_asset_fail(why, why_cap, "That folder is not a place the export can write to."); }
    if (call->op == SH_ASSETS_EXPORT_FOLDER_TRACKED) c.progress = (const sh_assets_progress_call *)call;
    char item_why[SH_ASSETS_WHY_MAX];
    c.why = item_why; c.why_cap = sizeof item_why;
    sh_text_buf errs = {0};
    int exported = 0, skipped = 0, failed = 0, nerr = 0;
    size_t total = names.n, end = (size_t)start + (size_t)count;
    if ((size_t)start > total) start = (long long)total;
    if (end > total) end = total;
    for (size_t i = (size_t)start; i < end; i++) {
        export_progress(&c, SH_EXPORT_ASSETS, (unsigned)i, (unsigned)total);
        const char *name = names.v[i];
        sh_imgpreview_record rec;
        char rel[EXPORT_NAME_MAX];
        int r;
        item_why[0] = 0;
        int found = class_of(call->kind) == CL_VIDEO || base_kind(call->kind) == SH_ASSET_VTONLY ||
                    sh_imgpreview_lookup(call->kind, name, &rec);
        if (!found) { r = 0; sh_asset_fail(item_why, sizeof item_why, "This asset is not in the game's files."); }
        else if (!under_prefix(name, prefix)) { r = 0; sh_asset_fail(item_why, sizeof item_why, "This asset is not in the chosen folder."); }
        else if (class_of(call->kind) != CL_VIDEO && base_kind(call->kind) != SH_ASSET_VTONLY && rec.usz == 0 &&
                 class_of(call->kind) != CL_SOUND) {
            r = -1; sh_asset_fail(item_why, sizeof item_why, "This is an empty placeholder row: the game keeps no data under this name.");
        } else {
            const char *format = raw ? "raw" : converted_format(call->kind, class_of(call->kind) == CL_VIDEO || base_kind(call->kind) == SH_ASSET_VTONLY ? NULL : &rec);
            if (class_of(call->kind) == CL_SOUND) {
                r = export_sound(&c, call->kind, name, !raw, 1, 0, NULL);
            } else if (!plan_name(call->kind, name, format, 0, rel, sizeof rel, item_why, sizeof item_why)) {
                r = base_kind(call->kind) == SH_ASSET_VTONLY ? -1 : 0;
            } else {
                r = export_as(&c, call->kind, name, format, 0, rel);
                /* A decl-typed row that is binary after all exports raw. */
                if (r == 0 && fmt_is(format, "decl") && strstr(item_why, "binary")) {
                    item_why[0] = 0;
                    if (plan_name(call->kind, name, "raw", 0, rel, sizeof rel, item_why, sizeof item_why))
                        r = export_raw(&c, call->kind, name, rel);
                }
            }
        }
        if (r == 1) exported++;
        else {
            if (r < 0) skipped++; else failed++;
            if (nerr < SH_EXPORT_ERRORS_MAX) {
                if (nerr++) sh_text_append(&errs, ",", 1);
                sh_text_append_str(&errs, "{\"name\":");
                sh_asset_json_string(&errs, name);
                sh_text_append_str(&errs, ",\"skipped\":");
                sh_text_append_str(&errs, r < 0 ? "true" : "false");
                sh_text_append_str(&errs, ",\"why\":");
                sh_asset_json_string(&errs, item_why[0] ? item_why : "The export failed.");
                sh_text_append(&errs, "}", 1);
            }
        }
    }
    if (end > (size_t)start) export_progress(&c, SH_EXPORT_ASSETS, (unsigned)end, (unsigned)total);
    names_free(&names);
    tb_printf(out, "{\"total\":%zu,\"start\":%lld,\"next\":%zu,\"exported\":%d,\"skipped\":%d,\"failed\":%d,\"outDir\":",
              total, start, end, exported, skipped, failed);
    sh_asset_json_string(out, dir);
    sh_text_append_str(out, ",\"folder\":");
    sh_asset_json_string(out, prefix);
    sh_text_append_str(out, ",\"mode\":");
    sh_asset_json_string(out, raw ? "raw" : "converted");
    tb_printf(out, ",\"filesWritten\":%d,\"errors\":[", c.nfiles);
    sh_text_append(out, errs.p ? errs.p : "", errs.n);
    sh_text_append_str(out, "]}");
    free(errs.p); free(c.files.p);
    return 1;
}
