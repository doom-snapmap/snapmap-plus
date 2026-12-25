/* A descriptor is a copy. No serving index pointer escapes the read transaction. */
#include "modserve_internal.h"
#include "module_catalog.h"
#include "sdk_module_compiler.h"
#include "mp_json.h"
#include "sha256.h"

static void label(char *out, size_t cap, const mpj *item)
{
    if (item && item->type == MPJ_STR && item->len && item->len < cap)
        strcpy_s(out, cap, item->text);
}
static void metadata(sh_module_row *row, const mpj *j, const char *key)
{
    mpj *editor = mpj_get(j, "editor"), *item = mpj_get(mpj_get(editor, "modules"), key);
    label(row->title, sizeof row->title, mpj_get(item, "title"));
    label(row->group, sizeof row->group, mpj_get(item, "tab"));
    label(row->group, sizeof row->group, mpj_get(mpj_get(mpj_get(editor, "tabs"), row->group), "title"));
    row->order = (int)mpj_int(mpj_get(item, "order"));
}
/* Validate each immutable payload at most once per serving index. Stock BCM files
 * use additional primitive layouts, but share the same aggregate contents field. */
static int validate(ms_file *file, int kind, const ms_index *old)
{
    if (file->module_check)
        return file->module_check == kind;
    int i = old ? ms_find(old->slots, old->mask, file->request) : -1;
    if (i >= 0 && file->blob && !file->external && !file->view_file) {
        const ms_file *prev = old->files + i;
        if (prev->module_check == kind && prev->blob && !strcmp(prev->blob, file->blob) &&
            prev->size == file->size && prev->source_time == file->source_time &&
            !prev->external && !prev->view_file &&
            (file->stock ? prev->stock && !strcmp(file->stock, prev->stock) :
             !prev->stock && file->disk && prev->disk && !strcmp(file->disk, prev->disk))) {
            file->module_check = kind;
            return 1;
        }
    }
    size_t len = 0;
    unsigned char *p = ms_file_raw(file, &len);
    int ok = 0;
    if (p) {
        if (kind == 2) {
            if (file->stock)
                ok = len >= 12 && (p[0] == 26 || p[0] == 27) && !memcmp(p + 1, "LMB", 3);
            else {
                sh_module_tri *mesh = NULL;
                size_t count = 0;
                float bounds[6];
                ok = sh_module_model(p, len, &mesh, &count, bounds);
                free(mesh);
            }
        } else if (file->stock)
            ok = len >= 61 && !memcmp(p, "BCM8", 4) && (kind == 4 || !(p[51] & 0x94));
        else
            ok = sh_module_collision_valid(p, len, kind == 4 ? 0 : 0x9400);
        HeapFree(GetProcessHeap(), 0, p);
    }
    file->module_check = ok ? kind : -1;
    return ok;
}

/* Keep file indices, not live provider choices. A map can still select a
 * different build or withdraw a provider after the worker finishes. */
typedef struct ms_module {
    sh_module_row row;
    int file[5];
    char native_revision[65];
} ms_module;

static const char *const components[] = {"", "module card", "render model", "world collision (check contents 0x9400)",
                                         "floor collision"};

static int prepare_one(ms_index *x, int at, ms_module *module, const ms_index *old, const mpj *meta)
{
    const ms_file *root = &x->files[at];
    const ms_bundle *bundle = x->bundles + root->bundle;
    const char *name = root->request;
    sh_module_row *row = &module->row;
    char logical[512], key[512], path[768];
    if (!root->size || !name || !bundle->hash || !bundle->id)
        return 0;
    size_t n = strlen(name);
    if (n >= sizeof row->name || n <= 23 || _strnicmp(name, "maps/modules/mods/", 18) ||
        _stricmp(name + n - 5, ".decl"))
        return 0;
    memcpy(logical, name + 13, n - 18);
    logical[n - 18] = 0;
    const char *part = strchr(logical + 5, '/');
    if (!part || !part[1])
        return 0;
    const char *leaf = strrchr(logical, '/') + 1;
    memset(module, 0, sizeof *module);
    module->file[0] = at;
    strcpy_s(row->name, sizeof row->name, name);
    strcpy_s(row->revision, sizeof row->revision, bundle->hash);
    strncpy_s(row->provider, sizeof row->provider, bundle->id, _TRUNCATE);
    strncpy_s(row->title, sizeof row->title, leaf, _TRUNCATE);
    strcpy_s(row->group, sizeof row->group, "*Custom");
    snprintf(key, sizeof key, "map-modules/%s", part + 1);
    metadata(row, meta, key);
    snprintf(row->model, sizeof row->model, "maps/modules/palettes/mega_blessed/%s.bmodel", logical);
    sh_sha256 digest;
    sh_sha256_init(&digest);
    for (int i = 0; i <= 4; i++) {
        if (i == 1)
            snprintf(path, sizeof path, "generated/decls/snapmoduleinfo/%s.decl", logical);
        if (i == 2)
            strcpy_s(path, sizeof path, row->model);
        if (i == 3)
            snprintf(path, sizeof path, "maps/modules/%s/_combo/world.bcm", logical);
        if (i == 4)
            snprintf(path, sizeof path, "maps/modules/%s/%s_floor_collision.bcm", logical, leaf);
        if (i) {
            int winner = ms_find(x->slots, x->mask, path);
            module->file[i] = winner < 0 ? -1 : ms_refusal_provider(x, root, winner);
        }
        ms_file *f = module->file[i] < 0 ? NULL : x->files + module->file[i];
        if (!f || root->bundle != f->bundle || (!f->stock && !f->size) || (i >= 2 && !validate(f, i, old))) {
            snprintf(row->reason, sizeof row->reason, "Check the %s in this version of the mod.", components[i]);
            return 1;
        }
        const char *hash = f->blob ? f->blob : bundle->hash;
        sh_sha256_update(&digest, hash, strlen(hash) + 1);
    }
    sh_sha256_hex(&digest, module->native_revision, 64);
    return 1;
}

int ms_prepare_modules(ms_index *x, const ms_index *old)
{
    int count = 0, previous = -1;
    for (int i = 0; i < x->nfiles; i++)
        if (ms_is_type(x->files[i].ptype, "snapModule") && x->bundles[x->files[i].bundle].admitted)
            count++;
    if (!count)
        return 1;
    x->modules = ms_alloc(x, (size_t)count * sizeof *x->modules);
    if (!x->modules)
        return 0;
    mpj *meta = NULL;
    for (int i = 0; i < x->nfiles; i++) {
        const ms_file *f = x->files + i;
        if (!ms_is_type(f->ptype, "snapModule") || !x->bundles[f->bundle].admitted)
            continue;
        if (previous != f->bundle) {
            const char *extra = x->bundles[f->bundle].extra;
            mpj_free(meta);
            meta = extra ? mpj_parse(extra, strlen(extra)) : NULL;
            previous = f->bundle;
        }
        if (prepare_one(x, i, x->modules + x->nmodules, old, meta))
            x->nmodules++;
    }
    mpj_free(meta);
    return 1;
}

static int current(const ms_index *x, const ms_module *module, sh_module_row *out)
{
    if (out)
        *out = module->row;
    if (*module->row.reason)
        return 0;
    for (int i = 1; i <= 4; i++) {
        const ms_file *f = x->files + module->file[i];
        if (ms_lookup_file(NULL, f->request) != f) {
            if (out)
                snprintf(out->reason, sizeof out->reason, "Check the %s in this version of the mod.", components[i]);
            return 0;
        }
    }
    return g_index == x;
}

/* The palette mesh owns the room's material edges. A snapModule file
 * doesn't explicitly name the mesh the private loader opens for it. */
int ms_module_model(const ms_index *x, int root)
{
    for (int i = 0; i < x->nmodules; ++i) {
        const ms_module *m = x->modules + i;
        if (m->file[0] == root && !*m->row.reason) return m->file[2];
    }
    return -1;
}

static int admit(const char *name, sh_module_row *out, char *revision, int native)
{
    const ms_index *x = NULL;
    int ok = 0;
    if (!name)
        return 0;
    sh_modserve_read_begin();
    const ms_file *root = ms_lookup_file(&x, name);
    if (root) {
        int lo = 0, hi = x->nmodules, index = (int)(root - x->files);
        while (lo < hi) {
            int mid = lo + (hi - lo) / 2;
            const ms_module *m = x->modules + mid;
            if (m->file[0] == index) {
                ok = current(x, m, out);
                if (ok && revision)
                    memcpy(revision, native ? m->native_revision : m->row.revision, 65);
                break;
            }
            if (m->file[0] < index) lo = mid + 1;
            else hi = mid;
        }
    }
    sh_modserve_read_end();
    return ok;
}

int sh_module_admit(const char *name, sh_module_row *out)
{
    return name && !_strnicmp(name, "maps/modules/mods/", 18) && admit(name, out, NULL, 0);
}
int sh_module_revision(const char *name, char *revision) { return admit(name, NULL, revision, 0); }
int sh_module_native_revision(const char *name, char *revision) { return admit(name, NULL, revision, 1); }

uint64_t sh_module_publication(void)
{
    sh_modserve_read_begin();
    const ms_index *x = g_index;
    unsigned id = x ? x->publication : 0;
    sh_modserve_read_end();
    /* Map choices can change the selected provider without a new index. */
    return ((uint64_t)id << 32) | (unsigned)sh_modserve_scope_choice_revision();
}

size_t sh_module_catalog(sh_module_row **rows)
{
    size_t count = 0;
    *rows = NULL;
    sh_modserve_read_begin();
    const ms_index *x = g_index;
    if (x && x->nmodules && (*rows = malloc((size_t)x->nmodules * sizeof **rows)) != NULL) {
        for (int i = 0; i < x->nmodules; i++) {
            const ms_module *m = x->modules + i;
            if (ms_lookup_file(NULL, m->row.name) == x->files + m->file[0])
                current(x, m, *rows + count++);
        }
        if (x != g_index || !count) {
            free(*rows);
            *rows = NULL;
            count = 0;
        }
    }
    sh_modserve_read_end();
    return count;
}

#include "imgpreview.h"
int sh_module_preview(const char *path, size_t max, unsigned char **bytes, size_t *len)
{
    const char *prefix = "maps/modules/palettes/mega_blessed/";
    char decl[512], expected[65] = "", current[65] = "";
    sh_modserve_hit hit;
    if (!len || !path)
        return SH_IMGPREVIEW_READ_FAILED;
    if (bytes)
        *bytes = NULL;
    *len = 0;
    size_t n = strlen(path), start = strlen(prefix);
    int is_mod_asset = !_strnicmp(path, "generated/decls/material/mods/", 30) ||
                       !_strnicmp(path, "generated/image/mods/", 21);
    if (!is_mod_asset) {
        if (n <= start + 7 || n >= sizeof decl || _strnicmp(path, prefix, start) || _stricmp(path + n - 7, ".bmodel"))
            return SH_IMGPREVIEW_READ_MISSING;
        snprintf(decl, sizeof decl, "maps/modules/%.*s.decl", (int)(n - start - 7), path + start);
        if (!sh_module_revision(decl, expected))
            return SH_IMGPREVIEW_READ_MISSING;
    }
    if (!sh_modserve_lookup(path, &hit))
        return SH_IMGPREVIEW_READ_MISSING;
    if (!is_mod_asset && (!hit.bundle_hash || strcmp(hit.bundle_hash, expected)))
        return SH_IMGPREVIEW_READ_MISSING;
    if (!bytes) {
        *len = (size_t)hit.size;
        return SH_IMGPREVIEW_READ_OK;
    }
    if (hit.size > max) {
        *len = (size_t)hit.size;
        return SH_IMGPREVIEW_READ_TOO_LARGE;
    }
    unsigned char *raw = NULL;
    size_t size = 0;
    if (sh_modserve_open(path, &raw, &size) != 1)
        return SH_IMGPREVIEW_READ_FAILED;
    if (size <= max && (is_mod_asset || (sh_module_revision(decl, current) && !strcmp(expected, current))) &&
        (*bytes = malloc(size ? size : 1)) != NULL) {
        if (size)
            memcpy(*bytes, raw, size);
        *len = size;
    } else if (size > max) {
        *len = size;
    }
    HeapFree(GetProcessHeap(), 0, raw);
    return *bytes ? SH_IMGPREVIEW_READ_OK : size > max ? SH_IMGPREVIEW_READ_TOO_LARGE : SH_IMGPREVIEW_READ_FAILED;
}
