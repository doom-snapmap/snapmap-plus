#include "modupgrade.h"
#include "modsalt.h"
#include "mp_json.h"
#include "../common/text.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct ug_entity {
    int uid, retired, accepts_unknown;
    char *before, *after;
} ug_entity;

typedef struct ug_room { char *before, *after; } ug_room;

typedef struct ug_job {
    sh_modupgrade_lookup_fn lookup;
    void *ctx;
    char *err;
    size_t err_cap;
    ug_entity *entities;
    int count, changed, retired, renamed;
    ug_room *rooms;
    int room_count;
} ug_job;

static int ug_fail(ug_job *job, const char *reason)
{
    if (job->err && job->err_cap && !job->err[0]) snprintf(job->err, job->err_cap, "%s", reason);
    return 0;
}

/* Keep the raw tree: engine floats, including exponents, must round-trip verbatim.
 * Decode only the strings used for path comparisons and escape only new values. */
static char *ug_text(const mpj *v)
{
    char *s, *body;
    size_t len, decoded;
    if (!v || v->type != MPJ_STR) return NULL;
    if (!strchr(v->text, '\\')) return sh_text(v->text);
    s = mpj_dump(v, &len);
    if (!s) return NULL;
    body = (char *)malloc(len);
    if (body && (!mpj_decode_str(s, len, body, len, &decoded) || decoded != strlen(body))) {
        free(body);
        body = NULL;
    }
    free(s);
    return body;
}

static int ug_write(mpj *v, const char *name)
{
    mpj str = { MPJ_STR };
    size_t n;
    char *s;
    str.text = (char *)name;
    str.len = strlen(name);
    s = mpj_dump_canonical(&str, &n, NULL, 0);
    if (!s) return 0;
    memmove(s, s + 1, n - 2);
    s[n - 2] = 0;
    free(v->text);
    v->text = s;
    v->len = n - 2;
    return 1;
}

static int ug_integer(const mpj *v, int *value)
{
    long long n;
    if (!mpj_is_num(v) || !mpj_is_plain_int(v->text, v->len)) return 0;
    n = mpj_int(v);
    if (n < INT_MIN || n > INT_MAX) return 0;
    *value = (int)n;
    return 1;
}

static int ug_compare(const void *a, const void *b)
{
    int x = ((const ug_entity *)a)->uid, y = ((const ug_entity *)b)->uid;
    return (x > y) - (x < y);
}

static const ug_entity *ug_find(const ug_job *job, int uid)
{
    ug_entity key = { uid };
    return (const ug_entity *)bsearch(&key, job->entities, job->count, sizeof key, ug_compare);
}

/* The input rows in unknown/unknown.decl, expressed as their placed entityDefs. */
static int ug_unknown_input(const char *name)
{
    static const char *const inputs[] = {
        "snapmaps/action/utils/hide", "snapmaps/action/utils/show", "snapmaps/action/utils/remove",
        "snapmaps/action/ai/heal", "snapmaps/action/echo/set_anim",
        "snapmaps/action/utils/set_poi", "snapmaps/action/utils/remove_poi"
    };
    for (size_t i = 0; i < sizeof inputs / sizeof *inputs; i++)
        if (sh_path_eq(name, inputs[i])) return 1;
    return 0;
}

/* The room part of a Timeline target uses the instance index and short
 * module name, e.g. "0_hall/". Only rewrite a complete matching prefix. */
static char *ug_room_prefix(int index, const char *path)
{
    const char *leaf = strrchr(path, '/');
    size_t n;
    if (!leaf) return NULL;
    n = strlen(++leaf);
    if (n >= 5 && !_stricmp(leaf + n - 5, ".decl")) n -= 5;
    return n && n <= INT_MAX ? sh_textf("%d_%.*s/", index, (int)n, leaf) : NULL;
}

static int ug_name(ug_job *job, mpj *v, int kind, int index)
{
    const char *prefix = kind == SH_UPGRADE_MODULE ? "maps/modules/mods/" : "mods/";
    const char *salt;
    ug_entity *entity = kind == SH_UPGRADE_ENTITY ? &job->entities[index] : NULL;
    char *name, *replacement = NULL;
    int action, ok = 1;
    if (!v || v->type != MPJ_STR) return 1;
    if (!strchr(v->text, '\\') && !sh_path_after_prefix(v->text, prefix)) {
        if (entity) entity->accepts_unknown = ug_unknown_input(v->text);
        return 1;
    }
    name = ug_text(v);
    if (!name) return 0;
    for (char *p = name; *p; p++) if (*p == '\\') *p = '/';
    if (entity) entity->accepts_unknown = ug_unknown_input(name);
    salt = sh_path_after_prefix(name, prefix);
    if (!salt || strlen(salt) <= SH_SALT_LEN + 1 || sh_path_fold(salt[SH_SALT_LEN]) != '/') goto done;
    action = job->lookup(job->ctx, kind, name, &replacement, job->err, job->err_cap);
    if (action == SH_UPGRADE_KEEP) goto done;
    if (action == SH_UPGRADE_RENAME) {
        const char *to = sh_path_after_prefix(replacement, prefix);
        if (!to || strlen(to) <= SH_SALT_LEN + 1 || sh_path_fold(to[SH_SALT_LEN]) != '/' ||
            _strnicmp(salt, to, SH_SALT_LEN) || !ug_write(v, replacement)) { ok = 0; goto done; }
        if (kind == SH_UPGRADE_MODULE) {
            ug_room *room = &job->rooms[index];
            room->before = ug_room_prefix(index, name);
            room->after = ug_room_prefix(index, replacement);
            if (!room->before || !room->after) { ok = 0; goto done; }
        }
        if (kind != SH_UPGRADE_MATERIAL) job->renamed++;
    } else if (action == SH_UPGRADE_RETIRE && kind != SH_UPGRADE_MODULE) {
        if (!ug_write(v, entity ? "snapmaps/unknown" : "")) { ok = 0; goto done; }
        if (entity) { entity->retired = 1; job->retired++; }
    } else { ok = 0; goto done; }
    if (entity) {
        entity->before = name;
        entity->after = replacement;
        name = replacement = NULL;
    }
    job->changed = 1;
done:
    free(name);
    free(replacement);
    return ok;
}

static int ug_materials(ug_job *job, mpj *edit)
{
    if (!edit) return 1;
    for (int i = 0; i < edit->n; i++) {
        if (edit->type == MPJ_OBJ && !strcmp(edit->keys[i], "customMaterial")) {
            if (!ug_name(job, edit->items[i], SH_UPGRADE_MATERIAL, 0)) return 0;
        } else if (!ug_materials(job, edit->items[i])) return 0;
    }
    return 1;
}

/* An Unknown keeps its transform and the two appearance fields the native
 * inspector can edit. Drop subclass state and references to the old assets.
 * The display name, identity, layers and membership belong to the outer entity. */
static int ug_unknown(mpj *def)
{
    static const char *const keep[][2] = {
        { "spawnPosition", NULL }, { "spawnOrientation", NULL },
        { "clipModelInfo", "size" }, { "renderModelInfo", "color" }
    };
    mpj *old = mpj_get(mpj_get(def, "state"), "edit");
    mpj *state = mpj_new(MPJ_OBJ), *edit;
    if (!mpj_set(state, "edit", mpj_new(MPJ_OBJ))) goto fail;
    edit = mpj_get(state, "edit");
    for (size_t i = 0; i < sizeof keep / sizeof *keep; i++) {
        const char *field = keep[i][0], *part = keep[i][1];
        const mpj *v = mpj_get(old, field);
        if (part) v = mpj_get(v, part);
        if (!v) continue;
        if (!part) {
            if (!mpj_set(edit, field, mpj_clone(v))) goto fail;
        } else if (!mpj_set(edit, field, mpj_new(MPJ_OBJ)) ||
                   !mpj_set(mpj_get(edit, field), part, mpj_clone(v))) goto fail;
    }
    if (!mpj_set(def, "className", mpj_new_str("idEntity"))) goto fail;
    return mpj_set(def, "state", state);
fail:
    mpj_free(state);
    return 0;
}

/* A row is [keyValues[uid], keyValues[uid+1]). The row remains, with
 * zero entries. Move each surviving slot once, including unbound sentinels. */
static int ug_references(const ug_job *job, mpj *table)
{
    mpj *keys = mpj_get(table, "keyValues"), *values = mpj_get(table, "values");
    int start = 0, write = 0, next = 0;
    if (!table) return 1;
    if (!keys || keys->type != MPJ_ARR || !values || values->type != MPJ_ARR) return 0;
    for (int i = 0; i < keys->n; i++) {
        int end, drop;
        if (!ug_integer(keys->items[i], &end) || end < start || end > values->n || (!i && end)) return 0;
        while (next < job->count && job->entities[next].uid < i - 1) next++;
        drop = next < job->count && job->entities[next].uid == i - 1 && job->entities[next].retired;
        for (; start < end; start++) {
            if (drop) { mpj_free(values->items[start]); values->items[start] = NULL; }
            else {
                if (write != start) {
                    values->items[write] = values->items[start];
                    values->items[start] = NULL;
                }
                write++;
            }
        }
        if (write != end) {
            mpj_free(keys->items[i]);
            if (!(keys->items[i] = mpj_new_int(write))) return 0;
        }
    }
    if (start != values->n) return 0;
    for (int i = next; i < job->count; i++)
        if (job->entities[i].retired && job->entities[i].uid >= keys->n - 1) return 0;
    values->n = write;
    return 1;
}

/* Negative markers store -(source + 1). Keep the original order of each run,
 * emitting its marker only when at least one destination survives. The two
 * derived multimaps are rebuilt by the engine from connections on load. */
static int ug_wires(const ug_job *job, mpj *targets)
{
    static const char *const derived[] = { "entitySources", "entityTargets" };
    mpj *connections = mpj_get(targets, "connections"), *kept;
    const ug_entity *source = NULL;
    int marker = 0, emit = 0;
    if (!connections) return 1;
    if (connections->type != MPJ_ARR) return 0;
    kept = mpj_new(MPJ_ARR);
    if (!kept) return 0;
    for (int i = 0; i < connections->n; i++) {
        const ug_entity *dst;
        int id;
        if (!ug_integer(connections->items[i], &id)) goto fail;
        if (id < 0) {
            marker = id;
            source = ug_find(job, -(id + 1));
            emit = 1;
            continue;
        }
        if (!marker) goto fail;
        if (source && source->retired) continue;
        dst = ug_find(job, id);
        if (dst && dst->retired && (!source || !source->accepts_unknown)) continue;
        if (emit && !mpj_push(kept, mpj_new_int(marker))) goto fail;
        emit = 0;
        if (!mpj_push(kept, mpj_new_int(id))) goto fail;
    }
    if (kept->n == connections->n) { mpj_free(kept); return 1; }
    if (!mpj_set(targets, "connections", kept)) return 0;
    for (int i = 0; i < 2; i++) {
        mpj *map = mpj_get(targets, derived[i]);
        if (map && (!mpj_set(map, "keyValues", mpj_new(MPJ_ARR)) ||
                    !mpj_set(map, "values", mpj_new(MPJ_ARR)))) return 0;
    }
    return 1;
fail:
    mpj_free(kept);
    return 0;
}

/* A Timeline's recipient and an edit.targets entry instead name a placed
 * object as <room>/<inherit>_<id>. Match both components: "box_1" must
 * never change "box_11", or a free-typed target such as "player1". */
static int ug_target(const ug_job *job, mpj *v, int argument)
{
    const ug_entity *e;
    char *name, *tail, *end, *replacement;
    const char *room_prefix = "", *target;
    long long uid;
    size_t n;
    int result = SH_UPGRADE_KEEP;
    if (!v || v->type != MPJ_STR) return SH_UPGRADE_KEEP;
    name = ug_text(v);
    if (!name) return SH_UPGRADE_ERROR;
    tail = strrchr(name, '_');
    if (!tail || tail[1] < '0' || tail[1] > '9') goto done;
    uid = strtoll(tail + 1, &end, 10);
    if (*end || uid > INT_MAX) goto done;
    e = ug_find(job, (int)uid);
    if (!e) goto done;
    target = name;
    if (job->room_count && name[0] >= '0' && name[0] <= '9') {
        long long index = strtoll(name, &end, 10);
        if (*end == '_' && index < job->room_count) {
            const ug_room *room = &job->rooms[index];
            const char *rest = room->before ? sh_path_after_prefix(name, room->before) : NULL;
            if (rest && rest < tail) { room_prefix = room->after; target = rest; }
        }
    }
    if (e->before) {
        char *path;
        n = strlen(e->before);
        if (n > (size_t)(tail - target)) goto done;
        path = tail - n;
        if (path != target && path[-1] != '/') goto done;
        *tail = 0;
        if (!sh_path_eq(path, e->before)) goto done;
        /* A direct call to a retired subclass is no longer safe. An entity
         * argument still identifies the same placed object at its new name. */
        if (e->retired && !argument) { result = SH_UPGRADE_RETIRE; goto done; }
        *path = 0;
        replacement = sh_textf("%s%s%s_%d", room_prefix, target, e->retired ? "snapmaps/unknown" : e->after, e->uid);
    } else if (*room_prefix) replacement = sh_textf("%s%s", room_prefix, target);
    else goto done;
    if (!replacement || !ug_write(v, replacement)) result = SH_UPGRADE_ERROR;
    free(replacement);
done:
    free(name);
    return result;
}

static int ug_target_list(const ug_job *job, mpj *list, int timeline)
{
    int count, kept = 0;
    char key[32], to[32];
    if (!list || !mpj_get(list, "num")) return 1;
    if (!ug_integer(mpj_get(list, "num"), &count) || count < 0 || count > list->n) return 0;
    for (int i = 0; i < count; i++) {
        mpj *item;
        int action;
        snprintf(key, sizeof key, "item[%d]", i);
        item = mpj_get(list, key);
        action = ug_target(job, timeline ? mpj_get(item, "entity") : item, 0);
        if (action == SH_UPGRADE_ERROR) return 0;
        if (action == SH_UPGRADE_RETIRE) continue;
        if (kept != i) {
            snprintf(to, sizeof to, "item[%d]", kept);
            if (!item) mpj_drop(list, to);
            else if (!mpj_set(list, to, mpj_clone(item))) return 0;
        }
        kept++;
    }
    if (kept == count) return 1;
    for (int i = kept; i < count; i++) {
        snprintf(key, sizeof key, "item[%d]", i);
        mpj_drop(list, key);
    }
    return mpj_set(list, "num", mpj_new_int(kept));
}

static int ug_events(const ug_job *job, mpj *node, int in_call)
{
    if (!node) return 1;
    for (int i = 0; i < node->n; i++) {
        const char *key = node->keys ? node->keys[i] : "";
        mpj *v = node->items[i];
        if (!strcmp(key, "entityEvents") && !ug_target_list(job, v, 1)) return 0;
        if (in_call && !strcmp(key, "entity") && ug_target(job, v, 1) == SH_UPGRADE_ERROR) return 0;
        if (!ug_events(job, v, in_call || !strcmp(key, "eventCall"))) return 0;
    }
    return 1;
}

static int ug_update(ug_job *job, mpj *root)
{
    mpj *rooms = mpj_get(root, "instances"), *entities = mpj_get(root, "entities");
    mpj *refs = mpj_get(root, "references"), *targets = mpj_get(root, "targets");
    int missing_id = 0;
    if (!root || root->type != MPJ_OBJ || (rooms && rooms->type != MPJ_ARR) ||
        (entities && entities->type != MPJ_ARR)) return 0;
    if (rooms && rooms->n) {
        job->rooms = (ug_room *)calloc((size_t)rooms->n, sizeof *job->rooms);
        if (!job->rooms) return 0;
        job->room_count = rooms->n;
        for (int i = 0; i < rooms->n; i++)
            if (!ug_name(job, mpj_get(rooms->items[i], "moduleName"), SH_UPGRADE_MODULE, i)) return 0;
    }
    if (!entities || !entities->n) return 1;
    job->entities = (ug_entity *)calloc((size_t)entities->n, sizeof *job->entities);
    if (!job->entities) return 0;
    job->count = entities->n;
    for (int i = 0; i < entities->n; i++) {
        mpj *entry = entities->items[i], *def = mpj_get(entry, "entityDef");
        ug_entity *entity = &job->entities[i];
        if (!ug_integer(mpj_get(entry, "uniqueId"), &entity->uid) || entity->uid < 0) {
            entity->uid = -1;
            missing_id = 1;
        }
        if (!ug_name(job, mpj_get(def, "inherit"), SH_UPGRADE_ENTITY, i)) return 0;
        if (entity->retired) {
            if (!ug_unknown(def)) return 0;
        } else if (!ug_materials(job, mpj_get(mpj_get(def, "state"), "edit"))) return 0;
    }
    if (!job->retired && !job->renamed) return 1;
    if (missing_id && (refs || targets)) return ug_fail(job, "A placed object is missing its ID.");
    qsort(job->entities, job->count, sizeof *job->entities, ug_compare);
    for (int i = 1; i < job->count; i++)
        if (job->entities[i].uid >= 0 && job->entities[i].uid == job->entities[i - 1].uid)
            return ug_fail(job, "Two placed objects have the same ID.");
    if (job->retired && ((refs && refs->type != MPJ_OBJ) || (targets && targets->type != MPJ_OBJ) ||
                         !ug_references(job, mpj_get(refs, "entityEntRefs")) ||
                         !ug_references(job, mpj_get(refs, "entityVarRefs")) || !ug_wires(job, targets)))
        return ug_fail(job, "Snapmap+ could not read the connections between these objects.");
    for (int i = 0; i < entities->n; i++) {
        mpj *def = mpj_get(entities->items[i], "entityDef");
        mpj *edit = mpj_get(mpj_get(def, "state"), "edit");
        if (!ug_target_list(job, mpj_get(edit, "targets"), 0) || !ug_events(job, edit, 0)) return 0;
    }
    return 1;
}

int sh_modupgrade_json(const char *json, size_t length, sh_modupgrade_lookup_fn lookup, void *ctx,
                       char **out, size_t *out_len, char *err, size_t err_cap)
{
    ug_job job = { lookup, ctx, err, err_cap };
    mpj *root;
    int ok;
    if (err && err_cap) err[0] = 0;
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!out || !json || !lookup) return 0;
    if (length >= 3 && !memcmp(json, "\xef\xbb\xbf", 3)) { json += 3; length -= 3; }
    root = mpj_parse(json, length);
    ok = ug_update(&job, root);
    if (ok && job.changed) ok = (*out = mpj_dump(root, out_len)) != NULL;
    if (!ok) ug_fail(&job, "Snapmap+ could not update the placed objects. Check the file and try again.");
    for (int i = 0; i < job.count; i++) {
        free(job.entities[i].before);
        free(job.entities[i].after);
    }
    free(job.entities);
    for (int i = 0; i < job.room_count; i++) {
        free(job.rooms[i].before);
        free(job.rooms[i].after);
    }
    free(job.rooms);
    mpj_free(root);
    return ok;
}
