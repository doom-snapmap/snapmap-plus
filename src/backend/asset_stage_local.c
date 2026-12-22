/* Mod Details uses the Asset Workbench with the same bytes the author sees on
 * disk. Only entries published by the native folder walk are addressable. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "modpreview.h"
#include "modbundle.h"
#include "asset_inspect.h"
#include "snappack_pyramid.h"

#define MP_NAME 1024
#define MP_BOARD 245760
#define MP_SIDE (MP_BOARD / 4)
#define MP_VT 500
#define MP_EVENT 501

typedef struct mp_file {
    char *path, *name, *rig, *family;
    const char *type;
    int kind, rect[4], parsed;
    unsigned event, size;
} mp_file;

typedef struct mp_index {
    wchar_t *folder;
    mp_file *files, *selected;
    size_t n;
    unsigned id;
} mp_index;

/* Only the asset worker uses these caches. Publishing a fresh directory
 * atomically retires the previous aliases, material mappings and rig names. */
static SRWLOCK mp_lock = SRWLOCK_INIT;
static mp_index mp;
static unsigned mp_serial;

static int ends(const char *s, const char *tail)
{
    size_t n = strlen(s), k = strlen(tail);
    return n >= k && !_stricmp(s + n - k, tail);
}

static wchar_t *mp_wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (!n) return NULL;
    wchar_t *w = malloc(n * sizeof *w);
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n);
    for (wchar_t *p = w; *p; ++p)
        if (*p == L'/') *p = L'\\';
    return w;
}

static void release_index(mp_index *s)
{
    for (size_t i = 0; i < s->n; i++) {
        mp_file *f = s->files + i;
        free(f->path);
        free(f->name);
        free(f->rig);
        free(f->family);
    }
    free(s->files);
    free(s->folder);
}

static const char *leaf(const char *p)
{
    const char *q = strrchr(p, '/');
    return q ? q + 1 : p;
}

/* A mod can be republished with a new salt while the original binary headers
 * still carry its authoring salt. Compare paths within this one mod only. */
static const char *relative_name(const char *p)
{
    const char *slash = strstr(p, "mods/");
    if (slash && (slash == p || slash[-1] == '/')) {
        const char *name = strchr(slash + 5, '/');
        if (name) return name + 1;
    }
    return p;
}

static int same_name(const char *a, const char *b)
{
    return !_stricmp(a, b) || !_stricmp(relative_name(a), relative_name(b));
}

static unsigned event_id(const char *stem)
{
    unsigned id = 2166136261u;
    for (const char *p = "play_"; *p; p++)
        id = id * 16777619u ^ *p;
    for (; *stem && *stem != '.'; ++stem) {
        unsigned ch = (unsigned char)*stem;
        id = id * 16777619u ^ (ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
    }
    return id;
}

static int classify(const char *p, const char *type, const char **name)
{
    if (ends(p, ".bimage")) {
        *name = "file";
        return SH_ASSET_IMAGE;
    }
    if (ends(p, ".bmodel")) {
        *name = "model";
        if (!_strnicmp(p,"map-modules/palettes/",21)) return SH_ASSET_MODULE;
        return SH_ASSET_BMODEL;
    }
    if (ends(p, ".dmodel")) {
        *name = "discreteAnimation";
        return SH_ASSET_MODEL;
    }
    if (ends(p, ".pmodel")) {
        *name = "staticParticleModel";
        return SH_ASSET_MODEL;
    }
    if (ends(p, ".bcm")) {
        *name = "cm";
        return SH_ASSET_CLIPMODEL;
    }
    if (ends(p, ".bmd6model")) {
        *name = "baseModel";
        return SH_IMGPREVIEW_BASEMODEL_KIND;
    }
    if (ends(p, ".bmd6anim")) {
        *name = "anim";
        return SH_ASSET_ANIMATION;
    }
    if (ends(p, ".bmd6skl")) {
        *name = "skeleton";
        return SH_ASSET_SKELETON;
    }
    if (ends(p, ".bnk")) {
        *name = "soundBank";
        return SH_ASSET_SOUND;
    }
    if (ends(p, ".mega2")) {
        *name = "mega2";
        return MP_VT;
    }
    if (ends(p, ".decl")) {
        if (!_stricmp(type, "material") || !_strnicmp(p, "materials/", 10) || strstr(p, "/decls/material/")) {
            *name = "material";
            return SH_ASSET_MATERIAL;
        }
        if (!_stricmp(type, "sound") || !_strnicmp(p, "sounds/", 7) || strstr(p, "/decls/sound/")) {
            *name = "sound";
            return MP_EVENT;
        }
    }
    return -1;
}

static char *alias(const mu_disk_file *row, int kind)
{
    const char *p = row->path;
    if (row->built && row->built->pname && *row->built->pname) return _strdup(row->built->pname);
    if (kind == SH_ASSET_ANIMATION || kind == SH_ASSET_SKELETON || kind == SH_IMGPREVIEW_BASEMODEL_KIND) {
        const char *s = strstr(p, "/md6/");
        if (s)
            p = s + 1;
        else if (!_strnicmp(p, "meshes/", 7))
            p += 7;
        else if (!_strnicmp(p, "animations/", 11))
            p += 11;
        return sh_textf("%.*s.%s", (int)(strrchr(p, '.') - p), p,
                        kind == SH_ASSET_ANIMATION  ? "md6anim"
                        : kind == SH_ASSET_SKELETON ? "md6skl"
                                                    : "md6mesh");
    }
    if (kind == SH_ASSET_MATERIAL && !_strnicmp(p, "materials/", 10))
        return sh_textf("%.*s", (int)strlen(p) - 15, p + 10);
    return _strdup(p);
}

unsigned sh_modpreview_publish(const char *folder, const mu_disk_file *rows, size_t count)
{
    mp_index next = {0}, prev;
    if (folder) {
        next.folder = mp_wide(folder);
        next.files = calloc(count ? count : 1, sizeof *next.files);
        if (!next.folder || !next.files) {
            release_index(&next);
            return 0;
        }
        for (size_t i = 0; i < count; i++) {
            const mu_disk_file *row = rows + i;
            const char *type = row->built && row->built->ptype ? row->built->ptype : "";
            mp_file *f = next.files + next.n;
            f->kind = classify(row->path, type, &f->type);
            if (f->kind < 0) continue;
            f->size = (unsigned)min(row->size, UINT_MAX);
            f->name = alias(row, f->kind);
            f->path = _strdup(row->path);
            next.n++;
            if (!f->path || !f->name) {
                release_index(&next);
                return 0;
            }
            if (f->kind == MP_EVENT) f->event = event_id(leaf(f->path));
        }
    }
    AcquireSRWLockExclusive(&mp_lock);
    prev = mp;
    next.id = ++mp_serial;
    mp = next;
    ReleaseSRWLockExclusive(&mp_lock);
    release_index(&prev);
    return next.id;
}

/* Never open a supplied path. Recheck every component of the indexed path
 * because authors can replace files and directories while Studio is open. */
static wchar_t *mp_path(const mp_file *f)
{
    DWORD root = GetFileAttributesW(mp.folder);
    if (root == INVALID_FILE_ATTRIBUTES || !(root & FILE_ATTRIBUTE_DIRECTORY) || (root & FILE_ATTRIBUTE_REPARSE_POINT))
        return NULL;
    wchar_t *rel = mp_wide(f->path);
    if (!rel) return NULL;
    wchar_t *full = sh_wtextf(L"%ls\\%ls", mp.folder, rel);
    free(rel);
    if (!full) return NULL;
    for (wchar_t *part = full + wcslen(mp.folder) + 1;;) {
        wchar_t *sep = wcschr(part, L'\\');
        if (sep) *sep = 0;
        DWORD attr = GetFileAttributesW(full);
        if (!*part || wcschr(part, L':') || !wcscmp(part, L"..") || !wcscmp(part, L".") ||
            attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT) ||
            (!!sep != !!(attr & FILE_ATTRIBUTE_DIRECTORY))) {
            free(full);
            return NULL;
        }
        if (!sep) return full;
        *sep = L'\\';
        part = sep + 1;
    }
}

static HANDLE mp_open(const mp_file *f, uint64_t *size)
{
    wchar_t *path = mp_path(f);
    if (!path) return INVALID_HANDLE_VALUE;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    free(path);
    if (h != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION info;
        if (!GetFileInformationByHandle(h, &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
            CloseHandle(h);
            return INVALID_HANDLE_VALUE;
        }
        *size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    }
    return h;
}

static int read_at(HANDLE h, uint64_t size, uint64_t pos, void *dst, size_t n)
{
    LARGE_INTEGER li;
    DWORD got;
    li.QuadPart = pos;
    return pos <= size && n <= size - pos && n <= UINT_MAX && SetFilePointerEx(h, li, NULL, FILE_BEGIN) &&
           ReadFile(h, dst, (DWORD)n, &got, NULL) && got == n;
}

static int load(const mp_file *f, size_t limit, unsigned char **bytes, size_t *len)
{
    uint64_t size;
    HANDLE h = mp_open(f, &size);
    *bytes = NULL;
    *len = 0;
    if (h == INVALID_HANDLE_VALUE) return SH_IMGPREVIEW_READ_FAILED;
    if (size > limit) {
        CloseHandle(h);
        return SH_IMGPREVIEW_READ_TOO_LARGE;
    }
    unsigned char *p = malloc((size_t)size + 1);
    int ok = p && read_at(h, size, 0, p, (size_t)size);
    CloseHandle(h);
    if (!ok) {
        free(p);
        return SH_IMGPREVIEW_READ_FAILED;
    }
    p[size] = 0;
    *bytes = p;
    *len = (size_t)size;
    return SH_IMGPREVIEW_READ_OK;
}

static const char *rig_name(mp_file *f)
{
    if (!f->rig) {
        char s[MP_NAME] = "";
        uint64_t size;
        uint32_t len;
        HANDLE h = mp_open(f, &size);
        if (h != INVALID_HANDLE_VALUE) {
            if (read_at(h, size, 12, &len, 4) && len && len < sizeof s && read_at(h, size, 16, s, len))
                s[len] = 0;
            else
                *s = 0;
            CloseHandle(h);
        }
        f->rig = _strdup(s);
    }
    return f->rig ? f->rig : "";
}

static mp_file *lookup(int kind, const char *name)
{
    kind &= SH_ASSET_KIND_MASK;
    if (!name || !*name) return NULL;
    /* Source declarations normally use the authoring image name (.tga)
     * while the selected directory contains its cooked .bimage. */
    char cooked[MP_NAME] = "";
    if (kind == SH_ASSET_IMAGE && (ends(name, ".tga") || ends(name, ".png") || ends(name, ".dds"))) {
        const char *stem = !_strnicmp(name, "images/", 7) ? name + 7 : relative_name(name);
        if (strlen(stem) >= 4)
            _snprintf_s(cooked, sizeof cooked, _TRUNCATE, "images/%.*s.bimage", (int)strlen(stem) - 4, stem);
    }
    if (mp.selected && mp.selected->kind == kind && !_stricmp(mp.selected->name, name)) return mp.selected;
    mp_file *candidate = NULL;
    for (size_t i = 0; i < mp.n; i++) {
        mp_file *f = mp.files + i;
        if (f->kind != kind) continue;
        if (!_stricmp(name, f->name) || !_stricmp(name, f->path) || (cooked[0] && !_stricmp(cooked, f->path))) return f;
        if (!candidate && same_name(name, f->name)) candidate = f;
    }
    if (candidate) return candidate;
    if (kind == SH_IMGPREVIEW_BASEMODEL_KIND && ends(name, ".md6mesh")) {
        char skel[MP_NAME];
        _snprintf_s(skel, sizeof skel, _TRUNCATE, "%.*s.md6skl", (int)strlen(name) - 8, name);
        for (size_t i = 0; i < mp.n; i++) {
            mp_file *f = mp.files + i;
            if (f->kind == kind && same_name(skel, rig_name(f))) return f;
        }
    }
    return NULL;
}

static int record(int kind, const char *name, size_t max_bytes, sh_imgpreview_record *rec, unsigned char **data,
                  size_t *len)
{
    mp_file *f = lookup(kind, name);
    if (!f) return SH_IMGPREVIEW_READ_MISSING;
    if (rec) {
        memset(rec, 0, sizeof *rec);
        rec->kind = f->kind;
        rec->name = f->name;
        rec->type = f->type;
        rec->usz = rec->csz = f->size;
    }
    return data ? load(f, max_bytes, data, len) : SH_IMGPREVIEW_READ_OK;
}

static const char *clip_for(const char *skeleton, size_t *cursor)
{
    if (!strcmp(skeleton, "_defaulted_")) return NULL;
    while (*cursor < mp.n) {
        mp_file *f = mp.files + (*cursor)++;
        if (f->kind == SH_ASSET_ANIMATION && same_name(skeleton, rig_name(f))) return f->name;
    }
    return NULL;
}

/* Material mappings cover rectangles in a 4x4 board of 61440-pixel squares.
 * Use the author's landpagefile and original coordinates, before runtime remapping. */
static const char *family_name(const char *s)
{
    if (!_strnicmp(s, "virtual-textures/", 17)) return s + 17;
    if (!_strnicmp(s, "entities/", 9)) return s + 9;
    return relative_name(s);
}

static int mapping(mp_file *f)
{
    if (!f->parsed) {
        unsigned char *bytes;
        size_t len;
        char family[MP_NAME];
        f->parsed = 1;
        if (load(f, SH_ASSETS_DECL_MAX, &bytes, &len) == SH_IMGPREVIEW_READ_OK) {
            if (sh_asset_material_rect((char *)bytes, len, family, sizeof family, f->rect))
                f->family = _strdup(family_name(family));
            free(bytes);
        }
    }
    return f->family != NULL;
}

static int square(const mp_file *board, const mp_file *mat)
{
    const char *path = family_name(board->path);
    size_t n = strlen(mat->family);
    unsigned index;
    int used = 0;
    if (_strnicmp(path, mat->family, n) || sscanf_s(path + n, "_sq%u.mega2%n", &index, &used) != 1 || !used ||
        path[n + used] || index < 1 || index > 16)
        return 0;
    int x = (int)(index - 1) % 4 * MP_SIDE, y = (int)(index - 1) / 4 * MP_SIDE;
    const int *r = mat->rect;
    return x < r[0] + r[2] && y < r[1] + r[3] && r[0] < x + MP_SIDE && r[1] < y + MP_SIDE;
}

typedef struct mp_items {
    sh_text_buf *out;
    unsigned count;
} mp_items;
static void item(mp_items *list, const char *name, const char *path, unsigned id, int *rect)
{
    sh_text_buf *out = list->out;
    sh_text_append_str(out, list->count++ ? ",{" : "{");
    sh_asset_json_key(out, "name", 0);
    sh_asset_json_string(out, name);
    sh_asset_json_key(out, "path", 1);
    sh_asset_json_string(out, path);
    char buf[128];
    if (rect)
        sprintf_s(buf, sizeof buf, ",\"id\":%u,\"width\":%d,\"height\":%d}", id, rect[2], rect[3]);
    else
        sprintf_s(buf, sizeof buf, ",\"id\":%u}", id);
    sh_text_append_str(out, buf);
}

static void bank_item(void *context, unsigned event)
{
    for (size_t i = 0; i < mp.n; i++) {
        mp_file *f = mp.files + i;
        if (f->kind == MP_EVENT && f->event == event) {
            item(context, leaf(f->path), f->path, event, NULL);
            return;
        }
    }
    char name[40];
    sprintf_s(name, sizeof name, "Event %u", event);
    item(context, name, "", event, NULL);
}

static int catalog(const mp_file *f, sh_text_buf *out, char *why, size_t cap)
{
    mp_items list = {out, 0};
    sh_text_append_str(out, "{\"items\":[");
    if (f->kind == SH_ASSET_SOUND) {
        wchar_t *path = mp_path(f);
        int clips = path ? sh_asset_bank_list(path, bank_item, &list) : 0;
        free(path);
        if (!list.count) return sh_asset_fail(why, cap, "No readable Wwise events in this bank.");
        char buf[64];
        sprintf_s(buf, sizeof buf, "],\"clips\":%d}", clips);
        sh_text_append_str(out, buf);
    } else {
        for (size_t i = 0; i < mp.n; i++) {
            mp_file *mat = mp.files + i;
            if (mat->kind == SH_ASSET_MATERIAL && mapping(mat) && square(f, mat))
                item(&list, leaf(mat->path), mat->path, (unsigned)i, mat->rect);
        }
        if (!list.count) return sh_asset_fail(why, cap, "No local material maps to this texture square.");
        sh_text_append_str(out, "]}");
    }
    return 1;
}

static void channel_pixel(unsigned char *p, const spk_pixels *px, unsigned y, unsigned x, const char *channel)
{
    const unsigned char *a = (*px)[0][y][x], *b = (*px)[1][y][x], *c = (*px)[2][y][x];
    if (!strcmp(channel, "normal")) {
        float u = a[3] / 127.5f - 1, v = b[3] / 127.5f - 1;
        p[0] = a[3];
        p[1] = b[3];
        p[2] = (unsigned char)(128 + 127 * sqrtf(fmaxf(0, 1 - u * u - v * v)));
    } else if (!strcmp(channel, "specular"))
        memcpy(p, b, 3);
    else if (!strcmp(channel, "smoothness"))
        memset(p, c[3], 3);
    else if (!strcmp(channel, "emissive"))
        memset(p, c[0], 3);
    else
        memcpy(p, a, 3);
    p[3] = 255;
}

/* Seek only to cells covering the requested mip. Even a gigabyte board needs
 * just one compressed page and one decoded page in memory beside the output. */
static int render_texture(mp_file *mat, const char *channel, unsigned edge, sh_text_buf *out)
{
    mp_file *board = NULL;
    for (size_t i = 0; i < mp.n; i++)
        if (mp.files[i].kind == MP_VT && square(mp.files + i, mat)) {
            board = mp.files + i;
            break;
        }
    if (!board) return 0;
    uint64_t size;
    HANDLE h = mp_open(board, &size);
    if (h == INVALID_HANDLE_VALUE) return 0;
    unsigned char header[368];
    unsigned char *raw = NULL, *pixels = NULL;
    spk_pixels *tile = NULL;
    spk_hdp *decoder = NULL;
    int ok = 0;
    if (!read_at(h, size, 0, header, sizeof header) || memcmp(header, "\x21\xbb\x3f\xa6\x02\0\0\0", 8)) goto done;
    uint64_t table, index;
    unsigned count, cells;
    memcpy(&table, header + 56, 8);
    memcpy(&index, header + 64, 8);
    memcpy(&count, header + 72, 4);
    memcpy(&cells, header + 76, 4);
    if (cells != SPK_CELLS || count > cells || table > size || index > size || count * 16ull > size - table ||
        cells * 4ull > size - index)
        goto done;
    unsigned mip = 0, axis = 512, base = 0;
    unsigned w = mat->rect[2], height = mat->rect[3];
    while (mip < 9 && (w > edge || height > edge)) {
        base += axis * axis;
        axis /= 2;
        mip++;
        w = (w + 1) / 2;
        height = (height + 1) / 2;
    }
    if (!w || !height || w > 2048 || height > 2048) goto done;
    unsigned x = (mat->rect[0] % MP_SIDE) >> mip, y = (mat->rect[1] % MP_SIDE) >> mip;
    pixels = calloc((size_t)w * height, 4);
    raw = malloc(SPK_PAGE_CAP);
    tile = malloc(sizeof *tile);
    decoder = spk_hdp_new();
    if (!pixels || !raw || !tile || !decoder) goto done;
    int any = 0;
    for (unsigned ty = y / 120; ty * 120 < y + height && ty < axis; ty++)
        for (unsigned tx = x / 120; tx * 120 < x + w && tx < axis; tx++) {
            uint32_t page;
            uint64_t entry[2];
            unsigned cell = base + ty * axis + tx;
            if (cell >= cells || !read_at(h, size, index + 4ull * cell, &page, 4) || page >= count ||
                !read_at(h, size, table + 16ull * page, entry, 16) || entry[1] > SPK_PAGE_CAP ||
                !read_at(h, size, entry[0], raw, (size_t)entry[1]) ||
                !spk_page_decode(decoder, raw, (size_t)entry[1], *tile))
                continue;
            any = 1;
            for (unsigned py = max(ty * 120, y); py < min(ty * 120 + 120, y + height); py++)
                for (unsigned px = max(tx * 120, x); px < min(tx * 120 + 120, x + w); px++)
                    channel_pixel(pixels + ((py - y) * w + px - x) * 4, tile, py % 120 + 4, px % 120 + 4, channel);
        }
    if (any) ok = sh_asset_channel_png(out, mat->name, channel, pixels, w, height, mat->rect[2], mat->rect[3], mip);
done:
    if (decoder) spk_hdp_free(decoder);
    free(tile);
    free(raw);
    free(pixels);
    CloseHandle(h);
    return ok;
}

static int model_texture(const char *name, unsigned edge, sh_text_buf *out)
{
    mp_file *mat = lookup(SH_ASSET_MATERIAL, name);
    return mat && mapping(mat) && render_texture(mat, "full", edge, out);
}

static int board_request(const sh_asset_request *req, long long id, sh_text_buf *out, char *why, size_t cap)
{
    if (id < 0 || (size_t)id >= mp.n) return sh_asset_fail(why, cap, "Select a material.");
    mp_file *mat = mp.files + id;
    if (mat->kind != SH_ASSET_MATERIAL || !mapping(mat) || !square(mp.selected, mat))
        return sh_asset_fail(why, cap, "This material is outside the selected texture.");
    if (!strcmp(req->action, "meta")) {
        char buf[192];
        sprintf_s(buf, sizeof buf, "{\"kind\":\"material\",\"width\":%d,\"height\":%d,\"channels\":[", mat->rect[2],
                  mat->rect[3]);
        sh_text_append_str(out, buf);
        sh_text_append_str(out, "{\"channel\":\"albedo\"},{\"channel\":\"normal\"},{\"channel\":\"specular\"},"
                                "{\"channel\":\"smoothness\"},{\"channel\":\"emissive\"}]}");
        return 1;
    }
    char channel[32] = "full";
    long long edge = 1024;
    sh_asset_arg_string(req, "channel", channel, sizeof channel);
    sh_asset_arg_int(req, "max", 16, 2048, &edge);
    if (render_texture(mat, channel, (unsigned)edge, out)) return 1;
    return sh_asset_fail(why, cap, "No readable texture pages for this material.");
}

static const sh_asset_local source = {record, clip_for, model_texture};
static int mp_request(sh_asset_request *req, sh_asset_action_fn fn, sh_text_buf *out, char *why, size_t cap)
{
    long long generation, id = -1, listing = 0;
    char path[4096];
    if (!sh_asset_arg_int(req, "modPreview", 1, UINT_MAX, &generation) ||
        !sh_asset_arg_string(req, "modFile", path, sizeof path))
        return sh_asset_fail(why, cap, "Select a mod file.");
    sh_asset_arg_int(req, "modItem", 0, UINT_MAX, &id);
    sh_asset_arg_int(req, "modList", 0, 1, &listing);
    int ok = 0;
    AcquireSRWLockExclusive(&mp_lock);
    __try {
        mp_file *f = NULL;
        if (generation == mp.id)
            for (size_t i = 0; i < mp.n; i++)
                if (!strcmp(mp.files[i].path, path)) {
                    f = mp.files + i;
                    break;
                }
        if (!f) {
            sh_asset_fail(why, cap, "Reopen Files to refresh this preview.");
            __leave;
        }
        mp.selected = f;
        sh_asset_source = &source;
        if (listing && (f->kind == MP_VT || f->kind == SH_ASSET_SOUND))
            ok = catalog(f, out, why, cap);
        else if (f->kind == MP_VT && !strcmp(req->stage, "material"))
            ok = board_request(req, id, out, why, cap);
        else if (f->kind == SH_ASSET_SOUND && !strcmp(req->stage, "audio") && id >= 0) {
            wchar_t *bank = mp_path(f);
            if (bank) {
                req->bank = bank;
                req->event_id = (unsigned)id;
                ok = fn(req, out, why, cap);
                free(bank);
            }
        } else if ((f->kind == SH_ASSET_IMAGE && !strcmp(req->stage, "material")) ||
                   ((f->kind == SH_ASSET_MODULE || f->kind == SH_ASSET_BMODEL || f->kind == SH_ASSET_MODEL || f->kind == SH_ASSET_CLIPMODEL ||
                     f->kind == SH_ASSET_ANIMATION || f->kind == SH_ASSET_SKELETON ||
                     f->kind == SH_IMGPREVIEW_BASEMODEL_KIND) &&
                    !strcmp(req->stage, "model"))) {
            if (!strcmp(req->name, f->path)) {
                req->name = f->name;
                req->kind = f->kind;
            }
            ok = fn(req, out, why, cap);
        }
        if (!ok && !*why) sh_asset_fail(why, cap, "This file is no longer available for preview.");
    } __finally {
        sh_asset_source = NULL;
        mp.selected = NULL;
        ReleaseSRWLockExclusive(&mp_lock);
    }
    return ok;
}

void sh_modpreview_install(void)
{
    sh_asset_register_mod(mp_request);
}
