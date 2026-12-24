/* Build the optional companions of entities/<id>.decl while the file graph
 * can still grow. A unit carries those exact files under their logical paths. */
#include "enemy_placement.h"

typedef struct mb_enemy {
    char *id;
    unsigned member;
    const char *flag;
    char *model, *skeleton;
    int damage, targeting;
} mb_enemy;

typedef struct mb_enemies {
    mb_enemy *actors;
    size_t n;
    unsigned *reserved;
    size_t nreserved;
} mb_enemies;

static void mb_enemies_free(mb_enemies *plan)
{
    for (size_t i = 0; i < plan->n; i++) {
        free(plan->actors[i].id);
        free(plan->actors[i].model);
        free(plan->actors[i].skeleton);
    }
    free(plan->actors);
    free(plan->reserved);
}

static sh_mb_file *mb_enemy_file(sh_mb_bundle *b, const char *name, int request)
{
    for (size_t i = 0; name && i < b->file_count; i++) {
        sh_mb_file *f = b->files + i;
        if (!f->absent && !_stricmp(request ? f->request : f->path, name)) return f;
    }
    return NULL;
}

/* Look up a cooked reference through the ordinary typed request mapping.
 * A joint on another model in the pack cannot validate this actor. */
static unsigned char *mb_enemy_read(sh_mb_bundle *b, const wchar_t *root, const char *type,
                                    const char *name, size_t *len)
{
    char *req[SH_MB_NEED_REQUESTS];
    int n = sh_mb_need_requests(type, name, req, SH_MB_NEED_REQUESTS);
    unsigned char *bytes = NULL;
    for (int i = 0; i < n && !bytes; ++i) {
        const sh_mb_file *f = mb_enemy_file(b, req[i], 1);
        if (f && !strcmp(type, "baseModel")) {
            bytes = mb_read_prefix(root, f->path, 4096, len);
        } else if (f) {
            wchar_t *path = sh_mb_payload_wpath(root, f->path);
            if (path) bytes = mb_read_wfile(path, MB_ANY_SIZE, len);
            free(path);
        } else {
            const sh_mb_stock_ops *stock = mb_stock();
            char sha[SH_MB_HASH_HEX + 1];
            unsigned long long size = 0;
            unsigned char *data = NULL;
            if (stock && stock->identify && stock->read &&
                stock->identify(stock->context, req[i], sha, &size) == SH_MB_STOCK_OK &&
                stock->read(stock->context, req[i], sha, &data, len) == SH_MB_STOCK_OK) {
                if (!strcmp(type, "baseModel") && *len > 4096) *len = 4096;
                bytes = (unsigned char *)mb_strndup((const char *)data, *len);
                HeapFree(GetProcessHeap(), 0, data);
            }
        }
    }
    sh_mb_requests_free(req, n);
    return bytes;
}

static char *mb_enemy_value(sh_dt_node *node)
{
    if (!node || !node->val || !node->val_n) return NULL;
    if (node->val_n >= 2 && *node->val == '"') return mb_strndup(node->val + 1, node->val_n - 2);
    return mb_strndup(node->val, node->val_n);
}

/* idStr lengths are little endian even in the big-endian MD6 containers.
 * The skeleton joint names start after the data block, before user channels. */
static int mb_enemy_idstr(const unsigned char *d, size_t n, size_t *pos, const char **s, size_t *len)
{
    uint32_t bytes;
    if (*pos > n || n - *pos < 4) return 0;
    memcpy(&bytes, d + *pos, 4);
    *pos += 4;
    if (!bytes || bytes > n - *pos || memchr(d + *pos, 0, bytes)) return 0;
    *s = (const char *)d + *pos;
    *len = bytes;
    *pos += bytes;
    return 1;
}

static int mb_enemy_joint(const unsigned char *d, size_t n, const char *joint)
{
    if (!d || n < 30 || memcmp(d, "\x0e\x02\x53\x4d", 4)) return 0;
    size_t bytes = ((size_t)d[8] << 24) | (d[9] << 16) | (d[10] << 8) | d[11];
    size_t count = (d[14] << 8) | d[15], pos = 12 + bytes;
    if (bytes < 18 || pos > n || !count) return 0;
    int found = 0;
    for (size_t i = 0; i < count; ++i) {
        const char *name;
        size_t len;
        if (!mb_enemy_idstr(d, n, &pos, &name, &len)) return 0;
        if (len == strlen(joint) && !_strnicmp(name, joint, len)) found++;
    }
    return found == 1;
}

static int mb_enemy_validate(mb_walk *w, mb_enemy *a, const char *joint)
{
    size_t n = 0;
    char *parent = mb_strdup(a->model);
    int valid = 0;
    for (size_t depth = 0; parent && depth < 64; depth++) {
        unsigned char *def = mb_enemy_read(w->b, w->root, "md6Def", parent, &n);
        free(parent);
        parent = NULL;
        if (!def) break;
        def = mb_engine_text(w->b, def, &n);
        sh_dt *tree = def ? sh_dt_parse((const char *)def, n, NULL, 0) : NULL;
        sh_dt_node *init = tree ? sh_dt_child(sh_dt_root(tree), "init") : NULL;
        char *mesh = mb_enemy_value(sh_dt_child(init, "mesh"));
        a->skeleton = mb_enemy_value(sh_dt_child(init, "skeleton"));
        if (!mesh && !a->skeleton) parent = mb_enemy_value(sh_dt_child(init, "inherit"));
        sh_dt_free(tree);
        free(def);
        if (mesh && !a->skeleton) {
            unsigned char *model = mb_enemy_read(w->b, w->root, "baseModel", mesh, &n);
            if (model) a->skeleton = mb_mesh_skeleton(model, n);
            free(model);
        }
        free(mesh);
        if (a->skeleton) {
            if (w->b->spelled[0] && _stricmp(w->b->id, w->b->spelled)) {
                char *updated = NULL;
                size_t count = sh_mb_rekey_text(a->skeleton, strlen(a->skeleton),
                                                w->b->spelled, w->b->id, &updated, NULL);
                if (count == (size_t)-1) mb_error(w->b, "out of memory");
                else if (updated) { free(a->skeleton); a->skeleton = updated; }
            }
            unsigned char *skl = mb_enemy_read(w->b, w->root, "skeleton", a->skeleton, &n);
            valid = mb_enemy_joint(skl, n, joint);
            free(skl);
            break;
        }
    }
    free(parent);
    if (!valid)
        mb_error(w->b, "Check head_joint '%s' in entities/%s.decl because the model %s needs a readable .bmd6skl with that joint.",
                 joint, a->id, a->model);
    return valid;
}

static void mb_enemy_emit(mb_walk *w, const mb_enemy *a, const char *pattern, char *text)
{
    char *path = sh_textf(pattern, a->id);
    if (!path || !text) mb_error(w->b, "out of memory");
    else if (!w->b->errors) {
        int present = mb_enemy_file(w->b, path, 0) != NULL;
        wchar_t *full = present ? sh_mb_payload_wpath(w->root, path) : mb_compiled_path(w->root, path, 1);
        size_t len = strlen(text), old_len = 0;
        unsigned char *old = full ? mb_read_wfile(full, len, &old_len) : NULL;
        int same = old && old_len == len && !memcmp(old, text, len);
        free(old);
        if (present) {
            if (!same) mb_error(w->b, "%s conflicts with the declaration generated by entities/%s.decl, so remove one definition.", path, a->id);
        } else if (w->b->from_unit) {
            mb_error(w->b, "The published enemy entities/%s.decl is missing its companion %s.", a->id, path);
        } else if (!same && (!full || !mb_write_wfile(full, text, len))) {
            mb_error(w->b, "Check that .build is writable to create %s for entities/%s.decl.", path, a->id);
        } else mb_walk_file(w, path, len);
        free(full);
    }
    free(path);
    free(text);
}

static void mb_enemy_head(mb_walk *w, mb_enemy *a, const sdk_doc *doc, const enemy_placement *p)
{
    a->damage = !sdk_find(doc->root, "damage");
    a->targeting = !sdk_find(doc->root, "targeting");
    if (!a->damage && !a->targeting) return;
    const sdk_item *m = sdk_find(doc->root, "model");
    char model[192];
    if (!m || m->count != 2 || !m->atoms[1].n || m->atoms[1].n >= sizeof model ||
        memchr(m->atoms[1].p, 0, m->atoms[1].n)) {
        mb_error(w->b, "Give entities/%s.decl a model from meshes/ to use head_joint.", a->id);
        return;
    }
    sdk_text(m->atoms + 1, model, sizeof model);
    if (strpbrk(model, "\"\\\r\n")) { mb_error(w->b, "Check the model in entities/%s.decl.", a->id); return; }
    a->model = sh_ma_engine_name(w->b->id, model, strlen(model));
    if (!a->model) a->model = mb_strdup(model);
    if (!a->model) { mb_error(w->b, "out of memory"); return; }
    if (!mb_enemy_validate(w, a, p->joint)) return;
    char scale[48];
    snprintf(scale, sizeof scale, "%.9g", p->scale);
    if (a->damage)
        mb_enemy_emit(w, a, "decls/entitydamage/_enemy/%s.decl", sh_textf(
            "{ edit = { damageGroups = { num = 2;\n"
            " item[0] = { groupName = \"head\"; maxHealthFraction = 1; damageGroupScalarInfo = { num = 1;\n"
            " item[0] = { damageScale = %s; damageFlags = { headShot = true; } } } }\n"
            " item[1] = { groupName = \"chest\"; maxHealthFraction = 1; } } } }\n", scale));
    if (a->targeting)
        mb_enemy_emit(w, a, "decls/targeting/_enemy/%s.decl", mb_strdup(
            "{ inherit = \"default/ai\"; edit = { targetPoints = { num = 1;\n"
            " item[0] = { targetType = \"AIM_TARGET_TYPE_AIM_ASSIST AIM_TARGET_TYPE_SYNC_MELEE\";"
            " tagName = \"sh_aim_head\"; trace = true; } } } }\n"));
    /* Leave the model shared by other actors alone. The head entry and aim
     * tag belong only to this actor's derived md6Def. */
    char *group = a->damage ? sh_textf(" jointGroups {\n  damageGroup \"head\" {\n   %s\n  }\n }\n", p->joint) : mb_strdup("");
    char *tag = a->targeting ? sh_textf(" props {\n  prop \"_info\" {\n   tag \"sh_aim_head\" {\n"
        "    trans ( 0 0 0 )\n    rot ( 0 0 0 1 )\n    parent \"%s\"\n   }\n  }\n }\n", p->joint) : mb_strdup("");
    mb_enemy_emit(w, a, "meshes/_enemy/%s.md6.decl", group && tag ?
        sh_textf("{\n init {\n  inherit \"%s\"\n }\n%s%s}\n", model, group, tag) : NULL);
    free(group);
    free(tag);
}

/* The number identifies one encounter inside one source. The registry assigns
 * the actual free bit when it knows all the active sources and saved pins. */
static void mb_enemy_reserve(mb_walk *w, mb_enemies *plan)
{
    const sh_mb_file *f = mb_enemy_file(w->b, SH_MB_REGISTRY_CONDUCTOR, 1);
    if (!f) return;
    size_t len = 0;
    wchar_t *path = mb_file_wpath(w->root, f->path);
    unsigned char *bytes = path ? mb_read_wfile(path, MB_ANY_SIZE, &len) : NULL;
    free(path);
    sh_dt *tree = bytes ? sh_dt_parse((const char *)bytes, len, NULL, 0) : NULL;
    sh_dt_node *list = tree ? sh_dt_at(sh_dt_root(tree), "edit/aiTypeList") : NULL;
    for (int i = 0; list && i < list->nkids; ++i) {
        char *s = mb_enemy_value(sh_dt_child(list->kids[i], "aiType"));
        for (char *p = s; p && *p; p += strcspn(p, " \t")) {
            p += strspn(p, " \t");
            if (!isdigit((unsigned char)*p)) continue;
            unsigned *grown = realloc(plan->reserved, (plan->nreserved + 1) * sizeof *grown);
            if (!grown) { mb_error(w->b, "out of memory"); break; }
            plan->reserved = grown;
            plan->reserved[plan->nreserved++] = (unsigned)strtoul(p, NULL, 10);
        }
        free(s);
    }
    sh_dt_free(tree);
    free(bytes);
}

static int mb_enemy_taken(const mb_enemies *plan, unsigned member)
{
    for (size_t i = 0; i < plan->nreserved; ++i)
        if (plan->reserved[i] == member) return 1;
    for (size_t i = 0; i < plan->n; ++i)
        if (plan->actors[i].member == member) return 1;
    return 0;
}

static void mb_enemy_tile(mb_walk *w, mb_enemies *plan, mb_enemy *a, const sdk_doc *doc, const enemy_placement *p)
{
    static const struct { const char *standin, *editor, *type; } styles[] = {
        { "imp", "imp", "IMP" }, { "zombie", "zombie_scientist", "ZOMBIE_SCIENTIST SPAWN_AI_TYPE_ANY_ZOMBIE" },
        { "hellknight", "hellknight", "HELL_KNIGHT" }, { "pinky", "pinky", "PINKY" },
        { "revenant", "revenant", "REVENANT" }, { "cacodemon", "cacodemon", "CACODEMON" },
        { "lostsoul", "lost_soul", "LOST_SOUL" }, { "mancubus", "mancubus", "MANCUBUS" },
        { "baron", "baron", "BARON" }, { "cybermancubus", "cyber_mancubus", "CYBER_MANCUBUS" },
        { "spectre", "spectre", "SPECTRE" }, { "summoner", "archvile", "ARCHVILE" }
    };
    const sdk_item *st = sdk_find(doc->root, "standin");
    size_t style = 0;
    if (st) {
        size_t n = sizeof styles / sizeof styles[0];
        char key[64] = "";
        if (st->count == 2 && st->atoms[1].n < sizeof key) sdk_text(&st->atoms[1], key, sizeof key);
        while (style < n && _stricmp(key, styles[style].standin)) ++style;
        if (style == n) {
            mb_error(w->b, "Choose a standin such as imp for entities/%s.decl.", a->id);
            return;
        }
    }
    a->flag = styles[style].type;
    unsigned member = 0x40000001u + (unsigned)(enemy_key(a->id) % 0x3fffffffu);
    /* A slice may omit an actor that occupied this number in its original
     * folder. Preserve the selected encounter's resolved number in that case. */
    if (w->b->from_unit) {
        char *path = sh_textf("decls/snapaiencounter/%s.decl", a->id);
        wchar_t *file = path ? mb_file_wpath(w->root, path) : NULL;
        size_t len = 0;
        unsigned char *bytes = file ? mb_read_wfile(file, MB_ANY_SIZE, &len) : NULL;
        sh_dt *tree = bytes ? sh_dt_parse((const char *)bytes, len, NULL, 0) : NULL;
        char *saved = tree ? mb_enemy_value(sh_dt_at(sh_dt_root(tree), "edit/memberList/item[0]/memberType")) : NULL;
        unsigned original = saved ? (unsigned)strtoul(saved, NULL, 10) : 0;
        if (original > 0x40000000u && original <= INT_MAX) member = original;
        free(saved);
        sh_dt_free(tree);
        free(bytes);
        free(file);
        free(path);
    }
    while (mb_enemy_taken(plan, member)) member = member == INT_MAX ? 0x40000001u : member + 1;
    a->member = member;
    char title[128], desc[512], category[128], tab[128];
    char *actor = sh_textf("mods/%s/%s", w->b->id, a->id);
    if (!actor) { mb_error(w->b, "out of memory"); return; }
    enemy_string_key(title, sizeof title, actor, "title", p->title);
    enemy_string_key(desc, sizeof desc, actor, "description", p->description);
    enemy_string_key(category, sizeof category, actor, "category", p->category);
    enemy_string_key(tab, sizeof tab, actor, "tab", p->tab);
    free(actor);
    mb_enemy_emit(w, a, "decls/snapaiencounter/%s.decl", sh_textf(
        "{ edit = {\n memberList = { num = 1; item[0] = { memberType = \"%u\";"
        " memberArchetype = \"SPAWN_AI_ARCHETYPE_CUSTOM\"; numToSpawn = 1; maxNumActive = 1; } }\n"
        " displayStringId = \"#str_%s\"; descriptionStringId = \"#str_%s\";\n} }\n", member, title, desc));
    mb_enemy_emit(w, a, "entities/_encounter/%s.decl", sh_textf(
        "{ class = \"idPlaceableSnapAIEncounter\"; editorVars { placeable = false; }\n"
        " edit = { encounterToSpawn = \"decls/snapaiencounter/%s\"; } }\n", a->id));
    mb_enemy_emit(w, a, "decls/snapeditorentitydef/_encounter/%s.decl", sh_textf(
        "{ inherit = \"demons/%s_enc\"; edit = {\n"
        " displayNameTag = \"#str_%s\"; displayDescriptionTag = \"#str_%s\";\n"
        " entityDef = \"entities/_encounter/%s\"; buildGameRefEntityDefs = { num = 1; item[0] = \"entities/%s\"; }\n"
        "%s%s%s%s%s%s%s%s%s} }\n", styles[style].editor, title, desc, a->id, a->id,
        *p->icon ? " previewImage = \"" : "", p->icon, *p->icon ? "\";\n" : "",
        *p->category ? " categoryNameTag = \"#str_" : "", *p->category ? category : "", *p->category ? "\";\n" : "",
        *p->tab ? " metaCategoryNameTag = \"#str_" : "", *p->tab ? tab : "", *p->tab ? "\";\n" : ""));
}

static void mb_enemy_source(mb_walk *w, mb_enemies *plan, size_t file, const char *text, size_t len)
{
    sh_mb_bundle *b = w->b;
    const char *path = b->files[file].path;
    char why[512] = "";
    sdk_doc doc;
    enemy_placement p;
    if (sdk_parse(path, text, len, &doc, why, sizeof why) != 1) {
        mb_error(b, "%s", *why ? why : "out of memory");
        return;
    }
    if (!enemy_placement_read(&doc, &p, why, sizeof why)) mb_error(b, "%s", why);
    else if (p.toybox || *p.joint) {
        if (!plan->n) mb_enemy_reserve(w, plan);
        mb_enemy *grown = realloc(plan->actors, (plan->n + 1) * sizeof *grown);
        if (!grown) mb_error(b, "out of memory");
        else {
            plan->actors = grown;
            mb_enemy *a = grown + plan->n++;
            memset(a, 0, sizeof *a);
            a->id = mb_strndup(path + 9, strlen(path) - 14);
            if (!a->id) mb_error(b, "out of memory");
            else if (strpbrk(a->id, "\"\\\n\r{};")) mb_error(b, "Choose a simple file name for %s.", path);
            else {
                if (*p.joint) mb_enemy_head(w, a, &doc, &p);
                if (p.toybox && !b->errors) mb_enemy_tile(w, plan, a, &doc, &p);
            }
        }
    }
    sdk_doc_free(&doc);
}

static sh_mb_file *mb_enemy_part(sh_mb_bundle *b, const mb_enemy *a, const char *pattern)
{
    char *path = sh_textf(pattern, a->id);
    sh_mb_file *f = path ? mb_enemy_file(b, path, 0) : NULL;
    if (!f) mb_error(b, "Missing enemy file %s.", path ? path : a->id);
    free(path);
    return f;
}

static void mb_enemy_need(sh_mb_bundle *b, sh_mb_file *from, const char *type, const char *name)
{
    if (!from || !type || !name || !mb_add_need(from, type, name, strlen(name))) mb_error(b, "out of memory");
    else qsort(from->needs, from->need_count, sizeof *from->needs, mb_need_cmp);
}

static void mb_enemy_edge(sh_mb_bundle *b, sh_mb_file *from, const sh_mb_file *to)
{
    if (from && to) mb_enemy_need(b, from, to->ptype, to->pname);
}

/* Encounters contain numbers, not entityDef names. Store the exact pair in
 * the graph so enumeration and unit traversal never guess from a sibling. */
static void mb_enemy_links(sh_mb_bundle *b, const mb_enemies *plan)
{
    for (size_t i = 0; i < plan->n; ++i) {
        const mb_enemy *a = plan->actors + i;
        sh_mb_file *actor = mb_enemy_part(b, a, "entities/%s.decl");
        if (a->member) {
            sh_mb_file *enc = mb_enemy_part(b, a, "decls/snapaiencounter/%s.decl");
            sh_mb_file *wrapper = mb_enemy_part(b, a, "entities/_encounter/%s.decl");
            sh_mb_file *tile = mb_enemy_part(b, a, "decls/snapeditorentitydef/_encounter/%s.decl");
            mb_enemy_edge(b, enc, actor);
            mb_enemy_edge(b, wrapper, enc);
            mb_enemy_edge(b, tile, wrapper);
            mb_enemy_edge(b, tile, actor);
        }
        if (a->model) {
            sh_mb_file *rig = mb_enemy_part(b, a, "meshes/_enemy/%s.md6.decl");
            mb_enemy_edge(b, actor, rig);
            mb_enemy_need(b, rig, "md6Def", a->model);
            mb_enemy_need(b, rig, "skeleton", a->skeleton);
            if (a->damage) mb_enemy_edge(b, actor, mb_enemy_part(b, a, "decls/entitydamage/_enemy/%s.decl"));
            if (a->targeting) mb_enemy_edge(b, actor, mb_enemy_part(b, a, "decls/targeting/_enemy/%s.decl"));
        }
    }
}

static int mb_enemy_list(mpj *ops, const char *list, char *entry)
{
    mpj *op = mpj_new(MPJ_OBJ);
    if (!op || !entry || !mpj_set(op, "op", mpj_new_str("list")) ||
        !mpj_set(op, "path", mpj_new(MPJ_ARR)) ||
        !mpj_push(mpj_get(op, "path"), mpj_new_str("edit")) ||
        !mpj_push(mpj_get(op, "path"), mpj_new_str(list)) ||
        !mpj_set(op, "entry", mpj_new_str(entry))) {
        mpj_free(op);
        free(entry);
        return 0;
    }
    free(entry);
    return mpj_push(ops, op);
}

/* Add support operations to the source's existing conductor edits, if any.
 * No private stock copy enters a unit. Composing the selected actors rebuilds
 * just their list entries, sharing the same registry path as native mods. */
static void mb_enemy_edits(sh_mb_bundle *b, const mb_enemies *plan)
{
    unsigned added = 0;
    for (size_t i = 0; i < plan->n; ++i) if (plan->actors[i].member) added += 2;
    if (!added) return;
    mpj *all = b->edits ? mpj_parse_decoded(b->edits, strlen(b->edits), 0) : mpj_new(MPJ_ARR);
    mpj *edit = NULL;
    if (!all || all->type != MPJ_ARR) goto failed;
    for (int i = 0; i < all->n; ++i)
        if (mpj_str_is(mpj_get(all->items[i], "file"), SH_MB_REGISTRY_CONDUCTOR)) edit = all->items[i];
    if (!edit) {
        if (!mpj_push(all, mpj_new(MPJ_OBJ))) goto failed;
        edit = all->items[all->n - 1];
        if (!mpj_set(edit, "file", mpj_new_str(SH_MB_REGISTRY_CONDUCTOR)) ||
            !mpj_set(edit, "ops", mpj_new(MPJ_ARR))) goto failed;
    }
    mpj *ops = mpj_get(edit, "ops");
    if (!ops || ops->type != MPJ_ARR) goto failed;
    /* All 18 stock globalAIMods rows contain just aiType. The stock
     * aiTypeList words identify the stand-in for scoring and filters. */
    for (size_t i = 0; i < plan->n; ++i) {
        const mb_enemy *a = plan->actors + i;
        if (!a->member) continue;
        if (!mb_enemy_list(ops, "aiTypeList", sh_textf(
                "{ aiType = \"SPAWN_AI_TYPE_%s %u\"; entityDef = \"mods/%s/%s\"; }", a->flag, a->member, b->id, a->id)) ||
            !mb_enemy_list(ops, "globalAIMods", sh_textf("{ aiType = \"%u\"; }", a->member))) goto failed;
        char *owner = sh_textf("mods/%s/%s", b->id, a->id);
        int ok = owner && mpj_set(ops->items[ops->n - 1], "owner", mpj_new_str(owner));
        free(owner);
        if (!ok) goto failed;
    }
    if (!mpj_get(edit, "counts") && !mpj_set(edit, "counts", mpj_new(MPJ_OBJ))) goto failed;
    mpj *counts = mpj_get(edit, "counts");
    if (!mpj_set(counts, "list", mpj_new_int(mpj_int(mpj_get(counts, "list")) + added))) goto failed;
    char *updated = mpj_dump_canonical(all, NULL, NULL, 0);
    if (!updated) goto failed;
    free(b->edits);
    b->edits = updated;
    b->edit_files = (unsigned)all->n;
    b->scope_support += added;
    mpj_free(all);
    return;
failed:
    mpj_free(all);
    mb_error(b, "Could not add the enemies to the SnapMap conductor.");
}
