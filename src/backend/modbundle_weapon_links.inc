/* Infer registration only for carriers that a weapon actually consumes.
 * Add a real dependency to the weapon so a sliced build can repeat this
 * step with just its own fragment, model, clip and script files. */
#include "md6_tokens.h"

typedef struct mb_wr_owner {
    sh_mb_file *file;
    char *text;
    size_t len;
} mb_wr_owner;

static int mb_wr_needs(const sh_mb_file *f, const char *type, const char *name)
{
    for (size_t k = 0; k < f->need_count; ++k)
        if (!_stricmp(f->needs[k].type, type) && mb_ce_name_same(f->needs[k].name, name)) return 1;
    return 0;
}

static int mb_wr_register(mpj *extra, const char *key, const char *name)
{
    mpj *list = mpj_get(extra, key);
    if (!list) {
        if (!mpj_set(extra, key, mpj_new(MPJ_ARR))) return 0;
        list = mpj_get(extra, key);
    }
    if (list->type != MPJ_ARR) return 1; /* Existing diagnostic in the registry reader. */
    for (int i = 0; i < list->n; ++i)
        if (list->items[i]->type == MPJ_STR && mb_ce_name_same(list->items[i]->text, name)) return 1;
    return mpj_push(list, mpj_new_str(name));
}

static int mb_wr_names_web(mb_wr_owner *owner, const sh_hs_fragment_info *web)
{
    size_t pos = 0;
    for (;;) {
        md6_token k = md6_next(owner->text, owner->len, &pos);
        if (k.k == MD6_END) break;
        if (k.k != MD6_WORD || (!md6_word(&k, "subweb") && (k.n < 7 || _strnicmp(k.p, "subweb_", 7)))) continue;
        md6_token v = md6_next(owner->text, owner->len, &pos);
        if (v.k == MD6_OTHER && pos && owner->text[pos-1] == '=') v = md6_next(owner->text, owner->len, &pos);
        if (v.k != MD6_STR && v.k != MD6_WORD) continue;
        for (int j = 0; j < web->nsubwebs; ++j)
            if (strlen(web->subwebs[j]) == v.n && !_strnicmp(v.p, web->subwebs[j], v.n)) return 1;
    }
    return 0;
}

static void mb_wr_link_fragment(mb_ce_ctx *c, sh_mb_file *f, mpj *extra, mb_wr_owner *owners, size_t n, int discover)
{
    int generated = mb_starts(f->path, "decls/hands_subweb/_rig/");
    if (!discover && !generated) {
        const mpj *list = mpj_get(extra, "hands_subwebs");
        int included = 0;
        for (int i = 0; list && list->type == MPJ_ARR && i < list->n; ++i) {
            const mpj *item = list->items[i];
            if (item->type == MPJ_STR && (mb_ce_name_same(f->request, item->text) ||
                mb_ce_name_same(f->path, item->text))) { included = 1; break; }
        }
        if (!included) return;
    }
    char *text = NULL;
    size_t len;
    sh_hs_fragment_info info = {0};
    if (mb_hs_read(c, f->path, &text, &len, NULL) != 1) return;
    if (!sh_hs_fragment_read(text, len, &info)) mb_error(c->b, "out of memory");
    free(text);
    for (size_t i = 0; !c->b->errors && i < n; ++i) {
        sh_mb_file *owner = owners[i].file;
        if (!mb_wr_needs(owner, "handsSubweb", f->request) && !mb_wr_names_web(owners+i, &info)) continue;
        if (!mb_add_need(owner, "handsSubweb", f->request, strlen(f->request)) ||
            ((discover || generated) && !mb_wr_register(extra, "hands_subwebs", f->path)))
            mb_error(c->b, "out of memory");
        for (size_t j = 0; j < f->need_count; ++j) {
            const sh_mb_need *need = f->needs+j;
            if ((!strcmp(need->type, "anim") && sh_ce_clip_of_mod(need->name, c->b->id)) ||
                (!strcmp(need->type, "md6Def") && sh_ce_def_of_mod(need->name, c->b->id))) {
                if (!mb_add_need(owner, need->type, need->name, strlen(need->name))) mb_error(c->b, "out of memory");
            }
        }
    }
    sh_hs_fragment_free(&info);
}

static void mb_wr_link_model(mb_ce_ctx *c, sh_mb_file *f, mpj *extra, mb_wr_owner *owners, size_t n,
                             int tags, int events)
{
    int generated = mb_starts(f->path, "meshes/_rig/");
    if (!generated && !tags && !events) return;
    int inherited = 0;
    for (size_t i = 0; i < f->need_count; ++i) if (!strcmp(f->needs[i].type, "md6Def")) inherited = 1;
    if (!inherited) return;
    sh_at_md6 at = {0};
    sh_ce_md6 ce = {0};
    char *text = NULL;
    size_t len;
    if (mb_ce_text(c, f->pname, &text, &len) != 1) return;
    if (!sh_at_md6_read(text, len, &at) || !sh_ce_md6_read(text, len, &ce)) mb_error(c->b, "out of memory");
    free(text);
    for (size_t i = 0; !c->b->errors && i < n; ++i) {
        sh_mb_file *owner = owners[i].file;
        int direct = mb_wr_needs(owner, "md6Def", f->pname), use_tags = 0, use_events = 0;
        if (generated && !direct) continue;
        if (at.base && (tags || generated))
            for (int j = 0; j < at.nprops && !use_tags; ++j)
                if (sh_ce_def_of_mod(at.props[j], c->b->id) &&
                    (direct || mb_wr_needs(owner, "md6Def", at.props[j]))) use_tags = 1;
        if (ce.base && (events || generated))
            for (int j = 0; j < ce.nclips && !use_events; ++j)
                if (sh_ce_clip_of_mod(ce.clips[j], c->b->id) &&
                    (direct || use_tags || mb_wr_needs(owner, "anim", ce.clips[j]))) use_events = 1;
        if (!use_tags && !use_events) continue;
        if (!mb_add_need(owner, "md6Def", f->pname, strlen(f->pname)) ||
            (use_tags && !mb_wr_register(extra, "attachment_tags", f->pname)) ||
            (use_events && !mb_wr_register(extra, "animation_events", f->pname))) mb_error(c->b, "out of memory");
    }
    sh_at_md6_free(&at);
    sh_ce_md6_free(&ce);
}

static void mb_weapon_links(sh_mb_bundle *b, const wchar_t *root, mpj *extra)
{
    int webs = !mpj_get(extra, "hands_subwebs"), tags = !mpj_get(extra, "attachment_tags");
    int events = !mpj_get(extra, "animation_events");
    size_t count = 0, n = 0;
    for (size_t i = 0; i < b->file_count; ++i)
        if (b->files[i].weapon_source || (b->files[i].ptype && !_stricmp(b->files[i].ptype, "weapon") &&
            (webs || tags || events))) ++count;
    if (!count) return;
    mb_wr_owner *owners = calloc(count, sizeof *owners);
    if (!owners) { mb_error(b, "out of memory"); return; }
    mb_ce_ctx c = {b, root};
    for (size_t i = 0; i < b->file_count; ++i) {
        sh_mb_file *f = b->files+i;
        if (f->stock || f->absent || (!f->weapon_source &&
            (!f->ptype || _stricmp(f->ptype, "weapon") || !(webs || tags || events)))) continue;
        mb_wr_owner *o = owners + n++;
        o->file = f;
        wchar_t *path = sh_mb_payload_wpath(root, f->path);
        unsigned char *text = path ? mb_read_wfile(path, MB_ANY_SIZE, &o->len) : NULL;
        free(path);
        o->text = text ? (char *)mb_engine_text(b, text, &o->len) : NULL;
        if (!o->text) { mb_error(b, "Cannot read the weapon %s.", f->path); break; }
        /* Match values of model fields, not an example in a label or a
         * description. Comments and quoted strings stay atomic. */
        size_t pos = 0;
        for (;;) {
            md6_token field = md6_next(o->text, o->len, &pos);
            if (field.k == MD6_END) break;
            if (!md6_word(&field, "handsmodelmd6") && !md6_word(&field, "thirdpersonmd6") &&
                !md6_word(&field, "viewmodel") && !md6_word(&field, "worldmodel") &&
                !md6_word(&field, "hands") && !md6_word(&field, "body") && !md6_word(&field, "model")) continue;
            md6_token t = md6_next(o->text, o->len, &pos);
            if (t.k == MD6_OTHER && pos && o->text[pos-1] == '=') t = md6_next(o->text, o->len, &pos);
            if (t.k != MD6_STR || t.n < 5 || _strnicmp(t.p, "mods/", 5) ||
                _strnicmp(t.p+t.n-4, ".md6", 4)) continue;
            if (!mb_add_need(f, "md6Def", t.p, t.n)) mb_error(b, "out of memory");
        }
    }
    for (size_t i = 0; i < b->file_count && !b->errors; ++i) {
        sh_mb_file *f = b->files+i;
        if (!f->stock && !f->absent && f->ptype && !strcmp(f->ptype, "handsSubweb"))
            mb_wr_link_fragment(&c, f, extra, owners, n, webs);
    }
    for (size_t i = 0; i < b->file_count && !b->errors; ++i) {
        sh_mb_file *f = b->files+i;
        if (!f->stock && !f->absent && f->ptype && !strcmp(f->ptype, "md6Def"))
            mb_wr_link_model(&c, f, extra, owners, n, tags, events);
    }
    for (size_t i = 0; i < n; ++i) {
        sh_mb_file *f = owners[i].file;
        if (f->need_count > 1) qsort(f->needs, f->need_count, sizeof *f->needs, mb_need_cmp);
        free(owners[i].text);
    }
    free(owners);
}
