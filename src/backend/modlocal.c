#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "modlocal.h"
#include "modupgrade.h"
#include "modserve.h"
#include "modlibrary.h"
#include "modauthor.h"
#include "modpin.h"
#include "modunit.h"
#include "mp_json.h"
#include "../common/text.h"

typedef struct local_mod {
    sh_modmanifest_row *row;
    sh_mb_bundle bundle;
    mpj *descriptor;
    int changed;
    size_t objects, materials, rules;
} local_mod;

typedef struct local_load {
    local_mod *mods;
    size_t count;
} local_load;

static const char *local_suffix(const char *name, const char *salt)
{
    size_t n = strlen(salt);
    if (!_strnicmp(name, "maps/modules/", 13)) name += 13;
    return !_strnicmp(name, "mods/", 5) && !_strnicmp(name + 5, salt, n) && name[5 + n] == '/'
        ? name + 6 + n : NULL;
}

/* Match against this folder's typed files. Another map's cached unit, a same-named
 * material or a virtual stand-in cannot establish that an entity still exists. */
static int local_has(const sh_mb_bundle *b, int kind, const char *name)
{
    size_t n = strlen(name);
    for (size_t i = 0; i < b->file_count; ++i) {
        const sh_mb_file *f = &b->files[i];
        if (kind == SH_UPGRADE_MODULE) {
            if (f->is_module && f->request && !_strnicmp(f->request, name, n) &&
                (!_stricmp(f->request + n, ".decl") || !f->request[n])) return 1;
            continue;
        }
        if (!f->ptype || !f->pname || _stricmp(f->pname, name)) continue;
        if (kind == SH_UPGRADE_ENTITY && !_stricmp(f->ptype, "entityDef")) return 1;
        if (kind == SH_UPGRADE_MATERIAL && (!_stricmp(f->ptype, "material") || !_stricmp(f->ptype, "material2"))) return 1;
    }
    return 0;
}

static const char *local_rename(local_mod *m, const char *prefix, const char *suffix)
{
    const mpj *ren = m->descriptor ? mpj_get(m->descriptor, "renamed") : NULL;
    size_t n = strlen(prefix);
    for (int k = 0; ren && ren->type == MPJ_OBJ && k < ren->n; k++) {
        const mpj *to = ren->items[k];
        if (_strnicmp(ren->keys[k], prefix, n)) continue;
        const char *from = ren->keys[k] + n;
        size_t len = strlen(from);
        if (_stricmp(from, suffix) && (strcmp(prefix, "map-modules/") ||
            _strnicmp(from, suffix, len) || _stricmp(suffix + len, ".decl"))) continue;
        if (to && to->type == MPJ_STR && !_strnicmp(to->text, prefix, n) && to->text[n])
            return to->text + n;
    }
    return NULL;
}

static int local_lookup(void *context, int kind, const char *name, char **replacement, char *err, size_t cap)
{
    local_load *load = context;
    for (size_t i = 0; i < load->count; ++i) {
        local_mod *m = &load->mods[i];
        const char *rest = local_suffix(name, m->row->salt), *to;
        if (!rest) continue;
        to = local_rename(m, kind == SH_UPGRADE_MODULE ? "map-modules/" :
                            kind == SH_UPGRADE_MATERIAL ? "materials/" : "entities/", rest);
        if (to) {
            int module = kind == SH_UPGRADE_MODULE;
            int ext = module && strlen(rest) >= 5 && !_stricmp(rest + strlen(rest) - 5, ".decl") &&
                (strlen(to) < 5 || _stricmp(to + strlen(to) - 5, ".decl"));
            char *next = sh_textf("%smods/%s/%s%s", module ? "maps/modules/" : "", m->row->salt, to, ext ? ".decl" : "");
            if (!next) return SH_UPGRADE_ERROR;
            if (local_has(&m->bundle, kind, next)) {
                *replacement = next;
                return SH_UPGRADE_RENAME;
            }
            free(next);
        }
        if (local_has(&m->bundle, kind, name)) return SH_UPGRADE_KEEP;
        if (kind == SH_UPGRADE_MODULE) {
            _snprintf_s(err, cap, _TRUNCATE, "The installed version of %s no longer includes the room module %s.",
                        sh_modmanifest_row_name(m->row), rest);
            return SH_UPGRADE_ERROR;
        }
        if (kind == SH_UPGRADE_ENTITY) m->objects++;
        else m->materials++;
        return SH_UPGRADE_RETIRE;
    }
    return SH_UPGRADE_KEEP;
}

static int local_has_rule(const sh_mb_bundle *b, const char *id)
{
    char slug[SH_MA_RULE_MAX + 1];
    for (size_t i = 0; i < b->file_count; ++i)
        if (b->files[i].path && sh_ma_rule_of(b->files[i].path, slug, sizeof slug) && !_stricmp(slug, id)) return 1;
    return 0;
}

static int local_install(local_mod *m, sh_modmanifest_row *row, const sh_modserve_bundle_ref *ref)
{
    sh_modmanifest_row next = {0};
    char *folder = sh_modserve_ref_dir(ref, sh_ms_root());
    size_t len = 0;
    char *source;
    if (!folder || !sh_mb_load_folder(folder, &m->bundle) || !m->bundle.validated ||
        _stricmp(m->bundle.id, row->salt) || strcmp(m->bundle.hash, ref->hash)) {
        free(folder);
        return 0;
    }
    source = sh_mb_read_unit_source(&m->bundle, folder, &len);
    free(folder);
    if (source) m->descriptor = mpj_parse_decoded(source, len, 64);
    free(source);
    /* A pin's composition and the folder hash have different domains. Compare
     * the units the author actually selected, including their support. */
    m->changed = row->pinned ? sh_modpin_row_differs(row) == 1 :
        row->build[0] && strcmp(row->build, SH_MODMANIFEST_LOCAL_BUILD) && _stricmp(row->build, ref->hash);
    strcpy_s(next.salt, sizeof next.salt, row->salt);
    strcpy_s(next.build, sizeof next.build, ref->hash);
    next.size = ref->size;
    next.uses_map = row->uses_map;
    if (!sh_modmanifest_row_set_name(&next, ref->name[0] ? ref->name : sh_modmanifest_row_name(row))) return 0;
    for (size_t i = 0; i < row->rule_count; i++) {
        const char *id = row->rules[i] + sizeof SH_UNIT_ROOT_RULE - 1;
        const char *to = local_rename(m, "rule/", id);
        if (!to) to = local_rename(m, "rules/", id);
        if (to && local_has_rule(&m->bundle, to)) id = to;
        if (local_has_rule(&m->bundle, id)) {
            char root[sizeof SH_UNIT_ROOT_RULE + SH_MA_RULE_MAX];
            _snprintf_s(root, sizeof root, _TRUNCATE, "rule/%s", id);
            if (!sh_modmanifest_row_add_rule(&next, root)) { sh_modmanifest_row_free(&next); return 0; }
        } else m->rules++;
    }
    next.choices = row->choices;
    row->choices = NULL;
    sh_modmanifest_row_free(row);
    *row = next;
    m->row = row;
    return 1;
}

static char *local_notice(const local_load *load, const char *prefab)
{
    char *names = NULL, *line;
    size_t objects = 0, other = 0;
    for (size_t i = 0; i < load->count; ++i) {
        const local_mod *m = &load->mods[i];
        if (!m->changed && !m->objects && !m->rules && !m->materials) continue;
        const char *name = sh_modmanifest_row_name(m->row);
        char *joined = sh_textf("%s%s%s", names ? names : "", names ? ", " : "", *name ? name : "a mod");
        free(names);
        if (!(names = joined)) return NULL;
        objects += m->objects;
        other += m->materials + m->rules;
    }
    if (!names) return NULL;
    char detail[144] = "";
    if (objects)
        _snprintf_s(detail, sizeof detail, _TRUNCATE, " (%zu retired object%s converted to Unknown)",
                    objects, objects == 1 ? "" : "s");
    else if (other)
        _snprintf_s(detail, sizeof detail, _TRUNCATE, " (%zu retired item%s reset)", other, other == 1 ? "" : "s");
    line = prefab ? sh_textf("Placed %s using the installed version of %s%s.", prefab, names, detail)
                  : sh_textf("Updated %s in this map%s.", names, detail[0] ? detail : " to the installed version");
    free(names);
    return line;
}

int sh_modlocal_prepare(const char *text, size_t len, sh_modmanifest_list *rows, const char *prefab,
                        char **edited, size_t *size, char **notice, char *err, size_t cap)
{
    local_load load = {0};
    char **placed = NULL;
    size_t count = 0;
    int failed = 0, ok = 0;
    *notice = *edited = NULL;
    *size = len;
    err[0] = 0;
    if (!rows->count) return 1;
    if (!(load.mods = calloc(rows->count, sizeof *load.mods))) goto done;
    for (size_t i = 0; i < rows->count; ++i) {
        sh_modmanifest_row *r = &rows->rows[i], probe = {0};
        sh_modserve_bundle_ref ref = {0};
        if (sh_modmanifest_row_is_stock(r)) continue;
        strcpy_s(probe.salt, sizeof probe.salt, r->salt);
        if (!sh_modserve_row_build(&probe, &ref)) continue;
        if (!ref.place[0] && !local_install(&load.mods[load.count++], r, &ref)) {
            sh_modserve_bundle_ref_free(&ref);
            goto done;
        }
        sh_modserve_bundle_ref_free(&ref);
    }
    if (!load.count) { ok = 1; goto done; }
    if (!sh_modupgrade_json(text, len, local_lookup, &load, edited, size, err, cap)) goto done;
    if (!*edited) *size = len;
    count = sh_modmanifest_placed_names(*edited ? *edited : text, *size, &placed, &failed);
    if (failed) goto done;
    for (size_t i = 0; i < load.count; ++i) {
        sh_modmanifest_row *r = load.mods[i].row;
        for (size_t k = 0; k < count; ++k)
            if (local_suffix(placed[k], r->salt) && !sh_modmanifest_row_add_name(r, placed[k])) goto done;
    }
    *notice = local_notice(&load, prefab);
    ok = 1;
done:
    sh_modmanifest_names_free(placed, count);
    for (size_t i = 0; i < load.count; ++i) {
        sh_mb_free(&load.mods[i].bundle);
        mpj_free(load.mods[i].descriptor);
    }
    free(load.mods);
    if (!ok) {
        free(*edited);
        *edited = NULL;
        if (!err[0]) strcpy_s(err, cap, "Snapmap+ could not check the installed mods. Press Refresh and try again.");
    }
    return ok;
}
