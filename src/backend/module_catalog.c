/* A descriptor is a copy. No serving index pointer escapes the read transaction. */
#include "modserve_internal.h"
#include "module_catalog.h"
#include "sdk_module_compiler.h"
#include "mp_json.h"

static void label(char *out, size_t cap, const mpj *item)
{
    if (item && item->type == MPJ_STR && item->len && item->len < cap)
        strcpy_s(out, cap, item->text);
}
static void metadata(sh_module_row *row, const ms_bundle *bundle, const char *key)
{
    mpj *j = bundle->extra ? mpj_parse(bundle->extra, strlen(bundle->extra)) : NULL;
    mpj *editor = mpj_get(j, "editor"), *item = mpj_get(mpj_get(editor, "modules"), key);
    label(row->title, sizeof row->title, mpj_get(item, "title"));
    label(row->group, sizeof row->group, mpj_get(item, "tab"));
    label(row->group, sizeof row->group, mpj_get(mpj_get(mpj_get(editor, "tabs"), row->group), "title"));
    row->order = (int)mpj_int(mpj_get(item, "order"));
    mpj_free(j);
}
/* Validate each immutable payload at most once per serving index. Stock BCM files
 * use additional primitive layouts, but share the same aggregate contents field. */
static int validate(const ms_file *file, int kind)
{
    volatile LONG *cached = &((ms_file *)file)->module_check;
    LONG state = InterlockedCompareExchange(cached, 0, 0);
    if (state)
        return state == 1;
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
    if (ok)
        InterlockedExchange(cached, 1);
    return ok;
}
static int admit(const char *name, sh_module_row *row, int describe)
{
    const ms_index *x = NULL, *owner = NULL;
    const ms_file *root = ms_lookup_file(&owner, name);
    char logical[512], key[512], path[768];
    const char *leaf;
    memset(row, 0, sizeof *row);
    if (!root || !root->ptype || strcmp(root->ptype, "snapModule") || !root->size || !root->request)
        return 0;
    name = root->request;
    size_t n = strlen(name);
    if (n >= sizeof row->name || n <= 23 || _strnicmp(name, "maps/modules/mods/", 18) ||
        _stricmp(name + n - 5, ".decl"))
        return 0;
    const ms_bundle *bundle = owner->bundles + root->bundle;
    if (!bundle->hash || !bundle->id)
        return 0;
    strcpy_s(row->name, sizeof row->name, name);
    strcpy_s(row->revision, sizeof row->revision, bundle->hash);
    strncpy_s(row->provider, sizeof row->provider, bundle->id, _TRUNCATE);
    memcpy(logical, name + 13, n - 18);
    logical[n - 18] = 0;
    leaf = strrchr(logical, '/') + 1;
    strncpy_s(row->title, sizeof row->title, leaf, _TRUNCATE);
    strcpy_s(row->group, sizeof row->group, "*Custom");
    const char *part = strchr(logical + 5, '/');
    if (!part || !part[1])
        return 0;
    snprintf(key, sizeof key, "map-modules/%s", part + 1);
    if (describe)
        metadata(row, bundle, key);
    snprintf(row->model, sizeof row->model, "maps/modules/palettes/mega_blessed/%s.bmodel", logical);
    for (int i = 1; i <= 4; i++) {
        if (i == 1)
            snprintf(path, sizeof path, "generated/decls/snapmoduleinfo/%s.decl", logical);
        if (i == 2)
            strcpy_s(path, sizeof path, row->model);
        if (i == 3)
            snprintf(path, sizeof path, "maps/modules/%s/_combo/world.bcm", logical);
        if (i == 4)
            snprintf(path, sizeof path, "maps/modules/%s/%s_floor_collision.bcm", logical, leaf);
        const ms_file *f = ms_lookup_file(&x, path);
        if (!f || owner != x || root->bundle != f->bundle || (!f->stock && !f->size) || (i >= 2 && !validate(f, i))) {
            static const char *what[] = {"", "module card", "render model", "world collision (check contents 0x9400)",
                                         "floor collision"};
            snprintf(row->reason, sizeof row->reason, "Check the %s in this version of the mod.", what[i]);
            return 0;
        }
    }
    return owner == g_index;
}
int sh_module_admit(const char *name, sh_module_row *out)
{
    sh_module_row temp;
    int ok;
    if (!name || _strnicmp(name, "maps/modules/mods/", 18))
        return 0;
    sh_modserve_read_begin();
    ok = admit(name, out ? out : &temp, out != NULL);
    sh_modserve_read_end();
    return ok;
}
int sh_module_revision(const char *name, char *revision)
{
    sh_module_row row;
    int ok;
    sh_modserve_read_begin();
    ok = admit(name, &row, 0);
    sh_modserve_read_end();
    if (ok)
        memcpy(revision, row.revision, 65);
    return ok;
}
size_t sh_module_catalog(sh_module_row **rows)
{
    size_t count = 0, cap = 0;
    *rows = NULL;
    sh_modserve_read_begin();
    const ms_index *x = g_index;
    for (int i = 0; x && i < x->nfiles; i++) {
        const ms_file *f = x->files + i;
        sh_module_row row;
        if (!f->ptype || strcmp(f->ptype, "snapModule") || ms_lookup_file(NULL, f->request) != f)
            continue;
        if (!admit(f->request, &row, 1) && !row.reason[0])
            continue;
        if (count == cap) {
            sh_module_row *p = realloc(*rows, (cap + 16) * sizeof *p);
            if (!p)
                break;
            *rows = p;
            cap += 16;
        }
        (*rows)[count++] = row;
    }
    if (x != g_index) {
        free(*rows);
        *rows = NULL;
        count = 0;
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
