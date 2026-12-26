/* modserve_scope.c -- build/publish, editor layout, map scope, bank stems and index lifecycle. */
#include "modserve_internal.h"

/* ------------------------------------------------------------------ build and publish */

static ms_body *ms_reg_body(const ms_index *x, int file);

/* Native palette entries outlive a withdrawal. Rebuild at editor idle, never
 * inside the scope lock, a level load or a cancellation callback. */
static volatile LONG g_retired_rows;

int sh_modserve_retired_rows(void)
{
    return InterlockedCompareExchange(&g_retired_rows, 0, 0) != 0;
}

void ms_retired_rows_rebuilt(void) { InterlockedExchange(&g_retired_rows, 0); }

/* Map scope: the file that serves winner `f`'s path for the current listing (ms_scope_compute), or -1 when the
 * game's bytes answer; with map scope off the static winner serves. Read lock-free. */
int ms_scoped(const ms_index *x, int f)
{
    if (!x->files[f].layout && !InterlockedCompareExchange((volatile LONG *)&g_scope_on, 0, 0)) return f;
    return (int)InterlockedCompareExchange((volatile LONG *)&x->files[f].scope_alt, 0, 0);
}

/* The file whose needs describe winner `f` for the open map: the build serving its path (a map's own copy of a
 * salt, not the root's), or `f` itself when nothing serves it in this scope (the engine may still hold it). */
const ms_file *ms_serving_file(const ms_index *x, int f)
{
    int s = ms_scoped(x, f);
    return &x->files[s >= 0 ? s : f];
}

/* The composed text a file serves instead of its own bytes, or NULL: the
 * listing's composition from the declared providers with map scope on, the
 * static composition from every provider with it off. */
const unsigned char *ms_original_body(const ms_file *f, size_t *len)
{
    int scoped = InterlockedCompareExchange((volatile LONG *)&g_scope_on, 0, 0) != 0;
    if (scoped || f->layout) {
        const ms_body *b = (const ms_body *)InterlockedCompareExchangePointer((PVOID volatile *)&f->scope_body, NULL, NULL);
        if (scoped || b) {
            *len = b ? b->len : 0;
            return b ? b->p : NULL;
        }
    }
    *len = f->body_len;
    return f->body;
}

const unsigned char *ms_body_of(const ms_file *f, size_t *len)
{
    static const unsigned char standin[] = SH_MODSERVE_STANDIN_CLASS("idPlaceableSnapAIEncounter");
    if (f->withdrawn == 3) { *len = sizeof standin - 1; return standin; }
    return ms_original_body(f, len);
}

/* Two files of successive tables that serve the same bytes. */
static int ms_same_bytes(const ms_file *a, const ms_file *b)
{
    size_t la, lb;
    const unsigned char *ba = ms_body_of(a, &la), *bb = ms_body_of(b, &lb);
    if (ba || bb) return ba && bb && la == lb && !memcmp(ba, bb, la);
    return a->blob && b->blob && !strcmp(a->blob, b->blob);
}

int ms_is_type(const char *t, const char *want) { return t && !_stricmp(t, want); }

static int ms_refusal_stock(ms_file *f)
{
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size;
    if (!f->is_shadow && !f->is_restore) return 0;
    if (!f->stock_fallback)
        f->stock_fallback = sh_mb_stock_identify(f->request, sha, &size) == SH_MB_STOCK_OK ? 1 : -1;
    return f->stock_fallback == 1;
}

/* An inactive build still describes its own object. The local map's content check precedes selecting its scope. */
int ms_refusal_provider(const ms_index *x, const ms_file *consumer, int winner)
{
    const ms_file *w = &x->files[winner];
    int pick = ms_scoped(x, winner), i;
    if (pick >= 0 && x->files[pick].bundle == consumer->bundle) return pick;
    if (w->bundle == consumer->bundle) return winner;
    for (i = 0; i < w->alt_count; ++i) {
        int a = x->alts[w->alt_first + i];
        if (x->files[a].bundle == consumer->bundle) return a;
    }
    return pick;
}

static void ms_mark_actor_standins(ms_index *x)
{
    static const char def[] = SH_MODSERVE_STANDIN_CLASS("idAI2");
    for (int i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        const ms_bundle *b = &x->bundles[f->bundle];
        if (!b->place || strcmp(b->place, SH_MODSERVE_CONTENT) || f->size != sizeof def - 1 ||
            !ms_is_type(f->ptype, "entityDef") || !f->pname || _strnicmp(f->pname, "mods/", 5)) continue;
        const char *path = strchr(f->pname + 5, '/');
        if (!path || (size_t)(path - (f->pname + 5)) != strlen(b->id) ||
            _strnicmp(f->pname + 5, b->id, strlen(b->id))) continue;
        char *name = sh_textf("mods/%s/" SH_MODSERVE_STANDIN_DIR "%s", b->id, path);
        int row = name ? ms_provider(x, "snapEditorEntityDef", name) : -1;
        free(name);
        if (row < 0 || (row = ms_refusal_provider(x, f, row)) < 0 || x->files[row].bundle != f->bundle) continue;
        size_t len = 0;
        unsigned char *bytes = ms_file_raw(f, &len);
        if (!bytes) x->inventory_incomplete = 1;
        if (bytes && len == sizeof def - 1 && !memcmp(bytes, def, len)) {
            f->actor_standin = 1;
            x->has_actor_standins = 1;
        }
        if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
    }
}

static int ms_actor_unavailable(const ms_index *x, int winner)
{
    int pick = winner >= 0 ? ms_scoped(x, winner) : -1;
    return pick >= 0 && (x->files[pick].withdrawn == 1 || x->files[pick].actor_standin);
}

/* Each edge points from a consumer to its selected provider. A refused override can still satisfy
 * the edge with verified game bytes. Consumers with no such fallback carry the failure onward. */
static int ms_refusal_closure(ms_index *x)
{
    int i, changed, published = 0;
    if (!x->refusals) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        size_t len;
        const unsigned char *body;
        f->refusal_cause = 0;
        if (!f->refused) continue;
        body = ms_original_body(f, &len);
        if ((!body && !f->refused_body) || (body && f->refused_body && len == f->refused_len &&
            !memcmp(body, f->refused_body, len))) f->refusal_cause = i + 1;
    }
    do {
        changed = 0;
        for (i = 0; i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            int k;
            if (!f->is_decl || f->refusal_cause || (!f->served && f->alt_of < 0)) continue;
            for (k = f->encounter_need ? -1 : 0; k < f->need_count; ++k) {
                int p = k < 0 ? f->encounter_need - 1 : x->needs[f->need_first + k].file;
                if (p < 0 || (p = ms_refusal_provider(x, f, p)) < 0 || !x->files[p].refusal_cause ||
                    x->files[p].placeable_encounter || ms_refusal_stock(&x->files[p])) continue;
                f->refusal_cause = x->files[p].refusal_cause;
                changed = 1;
                break;
            }
        }
    } while (changed);
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        LONG next = f->refusal_cause ? (ms_refusal_stock(f) ? 2 : 1) : 0;
        if (next == 1 && f->placeable_encounter && !f->refused) next = 3;
        LONG was = InterlockedExchange(&f->withdrawn, next);
        if (next == was) continue;
        published = 1;
        InterlockedExchange(&f->reg_state, 0);
        InterlockedExchange(&f->plan_seen, 0);
    }
    return published;
}

int ms_update_refusals(ms_index *x)
{
    uint64_t entities = 0;
    if (!x->refusals && !x->has_actor_standins) return 0;
    int changed = ms_refusal_closure(x);
    for (int i = 0; i < x->nfiles; ++i)
        if (x->files[i].served && ms_is_type(x->files[i].ptype, "entityDef") && ms_actor_unavailable(x, i))
            entities = (entities ^ (uint64_t)(i + 1)) * 1099511628211ull;
    if (entities != x->refused_entities) { x->refused_entities = entities; changed = 1; }
    if (changed) x->refusal_revision++;
    return changed;
}

/* Refresh: what the engine may hold from the replaced table. */
int ms_kind(const ms_file *f)
{
    if (f->is_decl) return SH_MODSERVE_RF_DECL;
    if (f->ptype && !_stricmp(f->ptype, "baseModel")) return SH_MODSERVE_RF_MODEL;
    /* A static model (a .bmodel) is reloaded in place like an md6 model: a session-held one (OpenGL keeps DOOM's
     * props for the session) otherwise keeps the bytes it was first read with across maps. */
    if (f->ptype && !_stricmp(f->ptype, "model")) return SH_MODSERVE_RF_MODEL;
    if (f->ptype && !_stricmp(f->ptype, "image")) return SH_MODSERVE_RF_IMAGE;
    /* Held anims (level 4) are reloaded in place at a map pass;
     * a skeleton has no in-place route and stays a restart. */
    if (f->ptype && !_stricmp(f->ptype, "anim") && !strncmp(f->request, "cooked/anim/", 12)) return SH_MODSERVE_RF_ANIM;
    return 0;
}

static void ms_diff_note(char *out, size_t cap, const char *request)
{
    size_t at = strlen(out);
    if (at + strlen(request) + 8 >= cap) {
        if (at + 6 < cap && (at < 5 || strcmp(out + at - 5, ", ...")))
            _snprintf_s(out + at, cap - at, _TRUNCATE, ", ...");
        return;
    }
    _snprintf_s(out + at, cap - at, _TRUNCATE, "%s%s", at ? ", " : "", request);
}

static int ms_add_gone(ms_index *x, int *cap, const char *type, const char *name, const char *request,
                       const char *bundle_id, int is_shadow, int pending)
{
    ms_gone *g;
    if (!ms_grow((void **)&x->gone, cap, x->ngone + 1, sizeof *x->gone)) return 0;
    g = &x->gone[x->ngone];
    g->type = type ? ms_strdup(x, type) : NULL;
    g->name = name ? ms_strdup(x, name) : NULL;
    g->request = ms_strdup(x, request);
    g->bundle_id = ms_strdup(x, bundle_id);
    if ((type && !g->type) || (name && !g->name) || !g->request || !g->bundle_id) return 0;
    g->is_shadow = is_shadow;
    g->pending = pending;
    x->ngone++;
    return 1;
}

/* Only file numbers cross the handoff. They refer to immutable parts of one
 * generation. Scope, registration and open state can still change until commit. */
typedef struct ms_match {
    int winner;                          /* previous table's key for this path */
    int provider;                        /* same source as a decl, otherwise winner */
} ms_match;

struct sh_modserve_prepared {
    ms_index *index;                     /* NULL after the worker proves equivalence */
    uint64_t generation;
    ms_match *matches;
    int *removed, nremoved;
    int same_strings;
};

/* This hint belongs to one notification, even during nested publications. */
static __declspec(thread) int t_same_strings;
int sh_modserve_strings_unchanged(void) { return t_same_strings; }

static uint64_t g_index_generation;       /* under g_build_lock, including no-op commits */
static volatile LONG g_preparing;         /* do not prune served paths before commit */

/* ms_carry_forward collects all salts in use once, including newly registered
 * decls, before checking the added names. */
static int ms_id_registered(const ms_index *t, const char *id)
{
    for (int i = 0; i < t->nreg_ids; ++i) if (!strcmp(t->reg_ids[i], id)) return 1;
    return 0;
}

/* What the new table carries from the old one, so no later question reads the old table: the salts registered
 * this session, and per file whether the old table served the same bytes the engine read. */
static int ms_carry_forward(ms_index *x, const ms_index *old, const ms_match *matches)
{
    int i, cap = 0;
    for (i = 0; i < old->nreg_ids + old->nfiles; ++i) {
        const char *id;
        if (i < old->nreg_ids) id = old->reg_ids[i];
        else {
            const ms_file *f = &old->files[i - old->nreg_ids];
            if (f->reg_state != 1 || f->is_sedef) continue;
            id = old->bundles[f->bundle].id;
        }
        if (ms_id_registered(x, id)) continue;
        if (!ms_grow((void **)&x->reg_ids, &cap, x->nreg_ids + 1, sizeof *x->reg_ids)) return 0;
        x->reg_ids[x->nreg_ids] = ms_strdup(x, id);
        if (!x->reg_ids[x->nreg_ids]) return 0;
        x->nreg_ids++;
    }
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        int o = matches[i].provider, w = matches[i].winner;
        const ms_file *of = o >= 0 ? &old->files[o] : NULL;
        int same = of && ms_same_bytes(f, of);
        if (f->is_decl && of && !f->withdrawn && !of->withdrawn && (of->reg_state == 1 || same)) {
            f->reg_state = of->reg_state;
            f->plan_seen = of->plan_seen;
        }
        if (same) {
            f->opens = of->opens;
            f->reparse_tried = of->reparse_tried;
            f->opened_ungated = of->opened_ungated;
        }
        of = w >= 0 ? &old->files[w] : NULL;
        if (of && (o == w ? same : ms_same_bytes(f, of)) &&
            (of->settled || InterlockedCompareExchange((volatile LONG *)&of->opens, 0, 0) ||
             InterlockedCompareExchange((volatile LONG *)&of->reparse_tried, 0, 0)))
            f->settled = 1;
    }
    return 1;
}

/* Per served request path, the new table against the old one. Marks of unchanged bytes carry over; changed
 * decls, models and images and gone shadow decls become pending; a gone new name stays registered until
 * DOOM restarts. */
static int ms_diff(ms_index *x, const ms_index *old, const sh_modserve_prepared *p)
{
    sh_modserve_diff *d = &x->diff;
    int i, cap = 0;
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        int o, kind;
        if (!(f->layout_anchor && f->registry_keyed) && (!f->served || !x->bundles[f->bundle].admitted)) continue;
        o = p->matches[i].winner;
        if (o >= 0 && !old->files[o].served && !old->files[o].layout_anchor) o = -1;
        if (o < 0) {
            int cur = ms_scoped(x, i);
            const ms_file *cf = cur >= 0 ? &x->files[cur] : NULL;
            d->added++;
            if (f->ptype && !strcmp(f->ptype, "script")) d->changed_scripts++;
            /* A new editor row that shadows a stock one is a palette change too; the palette is built again
             * to show it. */
            if (f->is_sedef && f->is_shadow && f->ptype && f->pname) d->changed_rows++;   /* it replaces the stock row */
            if (f->is_decl && !f->is_shadow) {
                d->added_decls++;
                if (f->is_sedef) d->added_rows++;
                else if (!ms_surface(f) && ms_id_registered(x, x->bundles[f->bundle].id)) {
                    /* Re-enabling an unused pack restores its palette.
                     * Prior registration in this session does not make
                     * every private gameplay decl an active map edit. */
                    const ms_bundle *b = &x->bundles[f->bundle];
                    if (!(x->switching && b->root_build && b->has_rows && b->rank < 0 &&
                          f->pname && !_strnicmp(f->pname, "mods/", 5))) {
                        f->refresh_new = 1;
                        d->added_active++;
                    }
                }
            } else if ((f->is_shadow || f->refresh) && cf) {
                /* A remounted native resource may still have its old bytes
                 * in the engine's cache. Only exact changed paths are marked.
                 * A shadow the previous table did not serve replaces a stock file the engine may already hold
                 * parsed: pending like a changed file, so the refresh re-parses or reloads it. A shadow the
                 * map scope withdraws changes nothing yet. */
                kind = ms_kind(cf);
                if (kind && f->ptype && f->pname && !ms_surface(cf)) f->refresh = 1;
                if (kind == SH_MODSERVE_RF_DECL) d->changed_decls++;
                else if (kind == SH_MODSERVE_RF_MODEL) d->changed_models++;
                else if (kind == SH_MODSERVE_RF_IMAGE) d->changed_images++;
                else if (kind == SH_MODSERVE_RF_ANIM) d->changed_anims++;
            }
            continue;
        }
        {
            int cur = ms_scoped(x, i);
            int prev = ms_scoped(old, o);
            const ms_file *cf = cur >= 0 ? &x->files[cur] : NULL;
            const ms_file *pf = prev >= 0 ? &old->files[prev] : NULL;
            int same = (!cf && !pf) ? 1 : (cf && pf) ? ms_same_bytes(cf, pf) : 0;
            if (same) {
                f->refresh = old->files[o].refresh;
                f->refresh_gen = old->files[o].refresh_gen;
                f->refresh_new = old->files[o].refresh_new && (cf ? cf->reg_state : f->reg_state) != 1;
                continue;
            }
            d->changed++;
            if (f->is_sedef) d->changed_rows++;
            kind = ms_kind(cf ? cf : pf);
            /* A withdrawn shadow's new bytes are read when a map that uses it opens; one that was served
             * before and reverted to stock (prev >= 0 -> cur < 0) needs refresh so DOOM reloads stock. */
            if (kind && f->ptype && f->pname) {
                if (cf ? !ms_surface(cf) : (f->is_shadow && !ms_surface(pf))) f->refresh = 1;
            }
        }
        if (kind == SH_MODSERVE_RF_DECL) d->changed_decls++;
        else if (kind == SH_MODSERVE_RF_MODEL) d->changed_models++;
        else if (kind == SH_MODSERVE_RF_IMAGE) d->changed_images++;
        else if (kind == SH_MODSERVE_RF_ANIM) d->changed_anims++;
        else if (!strncmp(f->request, "generated/swf/", 14) || ms_is_type(f->ptype, "snapModule") ||
                 f->module_check >= 3) d->changed_map++;
        else if (f->ptype && !strcmp(f->ptype, "script")) d->changed_scripts++;
        /* The bank listener owns replacement. Only the live engine ledger
         * can distinguish a held skeleton from a change before first use. */
        else if (!ms_is_type(f->ptype, "soundBank") && !ms_is_type(f->ptype, "skeleton")) {
            d->changed_restart++;
            ms_diff_note(d->restart_first, sizeof d->restart_first, f->request);
        }
    }
    for (int j = 0; j < p->nremoved; ++j) {
        i = p->removed[j];
        const ms_file *of = &old->files[i];
        d->gone++;
        /* A shadow the map scope had withdrawn: the engine holds the game's bytes already. */
        if (of->is_shadow && !of->is_restore && ms_scoped(old, i) < 0) continue;
        /* A removed editor row (the mod's own or a shadow of a stock one) resolves no entityDef or the game's
         * row, so the palette is built again without it. */
        if (of->is_sedef && of->ptype && of->pname) d->gone_rows++;
        if (of->is_decl && of->is_shadow && !of->is_restore && of->ptype && of->pname) {
            d->gone_shadows++;
            if (!ms_add_gone(x, &cap, of->ptype, of->pname, of->request, old->bundles[of->bundle].id, of->is_shadow, 1))
                return 0;
        } else if (of->is_sedef && !of->is_restore && of->ptype && of->pname) {
            if (!ms_add_gone(x, &cap, of->ptype, of->pname, of->request, old->bundles[of->bundle].id, of->is_shadow, 1))
                return 0;
        } else if (of->is_decl) d->gone_names++;
        else if (!of->is_shadow && ms_kind(of) && (of->opens || of->settled || of->refresh)) {
            /* The engine may have opened the file after preparation. Check
             * at publication, when the retiring table's marks are current. */
            ms_unmounted *u = &x->unmounted[x->nunmounted++];
            u->request = ms_strdup(x, of->request);
            u->blob = of->blob && !of->body && !of->refresh ? ms_strdup(x, of->blob) : NULL;
            if (!u->request) return 0;
        }
    }
    /* Registries: a rescan that changes the text a registry generates for the listing marks the path that
     * serves it, as a changed decl is marked. */
    for (i = 0; i < x->reg_count; ++i) {
        int nf = x->reg_first + i, of = -1, j, target = -1;
        const ms_body *nb = ms_reg_body(x, nf), *ob = NULL;
        for (j = 0; j < old->reg_count && of < 0; ++j)
            if (!strcmp(old->files[old->reg_first + j].request, x->files[nf].request)) of = old->reg_first + j;
        if (of >= 0) ob = ms_reg_body(old, of);
        if (!nb && !ob) continue;
        if (nb && ob && nb->len == ob->len && !memcmp(nb->p, ob->p, nb->len)) continue;
        if (x->files[nf].registry_keyed) target = nf;
        else
            for (j = 0; j < x->nfiles && target < 0; ++j) if (x->files[j].registry_of == nf + 1) target = j;
        if (target < 0 || !x->files[target].ptype || !x->files[target].pname) continue;
        InterlockedExchange(&x->files[target].refresh_gen, 0);
        InterlockedExchange(&x->files[target].refresh, 1);
        d->changed++;
        d->changed_decls++;
    }
    /* Gone shadows a previous rescan left pending, still not served. */
    for (i = 0; i < old->ngone; ++i) {
        const ms_gone *g = &old->gone[i];
        int n;
        if (!InterlockedCompareExchange((volatile LONG *)&g->pending, 0, 0)) continue;
        n = x->nkeys ? ms_find(x->slots, x->mask, g->request) : -1;
        if (n >= 0 && (x->files[n].served || x->files[n].layout_anchor)) continue;
        if (!ms_add_gone(x, &cap, g->type, g->name, g->request, g->bundle_id, g->is_shadow, 1)) return 0;
    }
    return 1;
}

/* Map scope: the current map's listing, the bundle hashes it declares in row order. Written by
 * sh_modserve_scope_set under g_build_lock and g_scope_lock and read by the index build under the build lock;
 * the per-bundle and per-path results are read lock-free by every lookup. */
SRWLOCK g_scope_lock = SRWLOCK_INIT;
static char (*g_scope_hashes)[SH_MODSERVE_HASH_HEX + 1];
static int g_scope_n, g_scope_cap;
static char (*g_prefab_hashes)[SH_MODSERVE_HASH_HEX + 1];
static volatile LONG g_prefab_count;
static volatile LONG g_scope_open;
static int g_scope_rules_set;
static volatile LONG g_scope_play;     /* SH_MODSERVE_MODE_PLAY: Play, or a map launched outside the editor */
static sh_modserve_scope_source_fn volatile g_scope_source;

/* Why a path is served as it is (sh_modserve_layer_report). */
const char *const g_why_text[] = {
    "the only provider", "identical bytes", "its needs resolve against the mods the map uses",
    "most of the mods the map uses carry these bytes", "the first of the map's rows", "composed from the mods the map uses",
    "not declared; offered for the Toybox", "editor-time content, served in every map", "no mod the map uses provides it",
    "not declared; a surface (the game's own bytes)",
    "generated by Snapmap+ from the mods in use (a registry)",
    "the mod this map chose",
};

/* Editor-time content: a bundle whose shadows include the editor's own decls or movies. Those editor tweaks
 * serve in every map the editor opens; the rest of the bundle obeys the declared rule like any bundle's. */
static int ms_scope_always(const ms_bundle *b) { return !b->place && b->scope_editor != NULL; }

static int ms_prefab_build(const ms_bundle *b)
{
    if (!b->place || strcmp(b->place, SH_MODSERVE_CONTENT)) return 0;
    for (int i = 0; i < g_prefab_count; i++)
        if (!_stricmp(g_prefab_hashes[i], b->hash)) return 1;
    return 0;
}

/* The Play views of the listing's local rows (modserve.h), under g_scope_lock, and the closure misses of the Play. */
typedef struct ms_view { char hash[SH_MODSERVE_HASH_HEX + 1]; char **off; size_t noff; char **rule_off; size_t nrule_off; } ms_view;
static ms_view *g_views;
static int g_nviews;
static ms_view *g_vt_preview;

ms_miss *g_misses;
int g_nmisses, g_cmisses;
SRWLOCK g_miss_lock = SRWLOCK_INIT;
PVOID volatile g_miss_listener;

static int ms_view_str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void ms_views_free(ms_view *v, int n)
{
    int i;
    size_t k;
    for (i = 0; v && i < n; ++i) {
        for (k = 0; k < v[i].noff; ++k) free(v[i].off[k]);
        free(v[i].off);
        for (k = 0; k < v[i].nrule_off; ++k) free(v[i].rule_off[k]);
        free(v[i].rule_off);
    }
    free(v);
}

static void ms_misses_clear(void)
{
    int i;
    AcquireSRWLockExclusive(&g_miss_lock);
    for (i = 0; i < g_nmisses; ++i) { free(g_misses[i].mod); free(g_misses[i].folder); free(g_misses[i].file); free(g_misses[i].request); }
    g_nmisses = 0;
    ReleaseSRWLockExclusive(&g_miss_lock);
}

/* The view of the build `hash`, or NULL (g_scope_lock held). */
static const ms_view *ms_view_of(const char *hash)
{
    int i;
    for (i = 0; hash && i < g_nviews; ++i) if (!_stricmp(g_views[i].hash, hash)) return &g_views[i];
    return NULL;
}

static int ms_view_withdraws(const ms_view *v, const char *request)
{
    return v && v->noff && request && bsearch(&request, v->off, v->noff, sizeof *v->off, ms_view_str_cmp) != NULL;
}

static int ms_view_rule_withdraws(const ms_view *v, const char *request)
{
    return v && v->nrule_off && request &&
           bsearch(&request, v->rule_off, v->nrule_off, sizeof *v->rule_off, ms_view_str_cmp) != NULL;
}

int sh_modserve_has_boards(const char *hash)
{
    int found = 0;
    sh_modserve_read_begin();
    const ms_index *x = g_index;
    int at = x && hash ? ms_bundle_by_hash(x, hash, 1) : -1;
    if (at >= 0) {
        const ms_bundle *b = &x->bundles[at];
        for (int i = b->first_file; i < b->first_file + b->file_count && i < x->nfiles; ++i)
            if (sh_mb_vt_member(x->files[i].request, NULL, NULL)) { found = 1; break; }
    }
    sh_modserve_read_end();
    return found;
}

/* The file class a bundle's serve flags admit. */
static int ms_sv_class(const ms_file *f)
{
    /* Editor-only names need their SDK programs and textures even when a pinned slice owns the salt. */
    if (f->product) return MS_SV_NEW;
    if (f->is_restore) return MS_SV_RESTORE;
    if (f->is_shadow) return ms_editor_time(f->request) ? MS_SV_EDITOR : MS_SV_SHADOW;
    return MS_SV_NEW;
}

static int ms_sv_allows(const ms_index *x, int file)
{
    const ms_file *f = &x->files[file];
    const ms_bundle *b = &x->bundles[f->bundle];
    LONG sv = InterlockedCompareExchange((volatile LONG *)&b->sv, 0, 0);
    if (InterlockedCompareExchange((volatile LONG *)&f->view_off, 0, 0)) return 0;   /* outside its row's Play view */
    if ((sv & MS_SV_NEW) && f->is_restore && b->inert &&
        x->files[f->alt_of >= 0 ? f->alt_of : file].editor_dependency) return 1;
    return (sv & ms_sv_class(f)) != 0;
}

/* Apply the local views under g_scope_lock after assigning bundle ranks.
 * Return 1 when a file crosses the view boundary. */
static int ms_views_apply(ms_index *x, int play)
{
    int i, k, moved = 0;
    LONG live = 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        const ms_view *v = b->admitted && !b->place && InterlockedCompareExchange((volatile LONG *)&b->rank, 0, 0) >= 0
                           ? ms_view_of(b->hash) : NULL;
        int inactive = g_scope_rules_set && g_scope_on && g_scope_open && !b->place && b->admitted && b->rank < 0;
        int whole = !b->placeable && !b->editor_only && (b->has_shadows || b->req_text);
        const ms_view *preview = !play && g_vt_preview && b->hash && !strcmp(g_vt_preview->hash, b->hash)
                                 ? g_vt_preview : NULL;
        for (k = b->first_file; k < b->first_file + b->file_count && k < x->nfiles; ++k) {
            ms_file *f = &x->files[k];
            LONG off = !v || ms_sv_class(f) == MS_SV_EDITOR ? 0 : ms_view_rule_withdraws(v, f->request) ? 2
                       : play && ms_view_withdraws(v, f->request) ? 1 : 0;
            /* Hide inactive scripts and stock changes, including the private
             * assets of whole-map overrides. Keep loose assets, palette
             * content and editor dependencies available for previews. */
            if (inactive && ms_sv_class(f) != MS_SV_EDITOR) {
                int script = f->ptype && !_stricmp(f->ptype, "script");
                if (script || (!f->editor_dependency && (whole || (f->is_shadow && !f->is_restore)))) off = 2;
            }
            /* SetSource probes all sixteen siblings. A probe is not a Play closure miss.
             * Only the active units, a paste or the current preview own squares. */
            if (g_scope_on && g_scope_open && f->request && f->request[0] == 'v' && sh_mb_vt_member(f->request, NULL, NULL)) {
                int placed = b->rank >= 0 && !off && !ms_view_withdraws(v, f->request);
                int shown = preview && !ms_view_withdraws(preview, f->request);
                off = placed || shown || (!play && ms_prefab_build(b)) ? 0 : 3;
            }
            if (InterlockedExchange(&f->view_off, off) != off) moved = 1;
            live |= off == 1;
        }
    }
    InterlockedExchange(&x->views_live, live);
    return moved;
}

int sh_modserve_rule_withdrawn(const char *hash, const char *request)
{
    const ms_index *x;
    int at, held = 0;
    if (!hash || !request) return 0;
    sh_modserve_read_begin();
    x = g_index;
    at = x ? ms_bundle_by_hash(x, hash, 1) : -1;
    if (at >= 0) {
        const ms_bundle *b = &x->bundles[at];
        for (int k = b->first_file; k < b->first_file + b->file_count; k++) {
            const ms_file *f = &x->files[k];
            if (InterlockedCompareExchange((volatile LONG *)&f->view_off, 0, 0) == 2 &&
                !_stricmp(f->request, request)) { held = 1; break; }
        }
    }
    sh_modserve_read_end();
    return held;
}

/* The bytes a pick serves: two picks serve the same bytes when both are the
 * game's (-1), or carry the same composed text, or the same file hash. */
static int ms_pick_same(const ms_index *x, int a, const ms_body *ba, int b, const ms_body *bb)
{
    const ms_file *fa, *fb;
    if (a < 0 || b < 0) return a == b;
    if (ba || bb) return ba && bb && (ba == bb || (ba->len == bb->len && !memcmp(ba->p, bb->p, ba->len)));
    fa = &x->files[a];
    fb = &x->files[b];
    return a == b || (fa->blob && fb->blob && !strcmp(fa->blob, fb->blob));
}

/* The admitted files of the declared bundles, as ms_avail_build lists them. */
static int ms_avail_declared(ms_index *x, ms_avail *av)
{
    int i, n = 0;
    av->n = 0;
    av->keys = (char **)malloc(sizeof(char *) * (size_t)(x->nfiles * 2 + 1));
    if (!av->keys) return 0;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        if (!x->bundles[f->bundle].admitted || InterlockedCompareExchange(&x->bundles[f->bundle].rank, 0, 0) < 0 ||
            f->view_off) continue;
        av->keys[n] = ms_pkey(x, f->ptype, f->pname);
        if (av->keys[n]) n++;
        av->keys[n++] = (char *)f->request;
    }
    qsort(av->keys, (size_t)n, sizeof(char *), ms_pstr_cmp);
    av->n = n;
    return 1;
}

/* The text the declared providers `d[0..nd)` compose to (d[0] the pick),
 * memoized on the winner by that exact list; NULL when they do not compose
 * (not all decls, unreadable, a parse the list grammar refuses). */
static ms_body *ms_scope_compose(ms_index *x, int winner, const int *d, int nd)
{
    ms_body *m;
    char *text;
    size_t len = 0;
    int added = 0, *from;
    for (m = (ms_body *)x->files[winner].scope_composed; m; m = m->next)
        if (m->nfrom == nd && !memcmp(m->from, d, sizeof *d * (size_t)nd)) return m->p ? m : NULL;
    text = ms_compose_files(x, d, nd, &len, &added);
    m = (ms_body *)ms_alloc(x, sizeof *m);
    from = (int *)ms_alloc(x, sizeof *d * (size_t)(nd ? nd : 1));
    if (!m || !from) { free(text); return NULL; }
    memset(m, 0, sizeof *m);
    memcpy(from, d, sizeof *d * (size_t)nd);
    m->from = from;
    m->nfrom = nd;
    if (text) {
        unsigned char *body = (unsigned char *)ms_alloc(x, len ? len : 1);
        if (body) { memcpy(body, text, len); m->p = body; m->len = len; m->added = added; }
        free(text);
    }
    m->next = (ms_body *)x->files[winner].scope_composed;
    x->files[winner].scope_composed = m;
    return m->p ? m : NULL;
}

/* Registries (modregistry.h): the index carries one synthetic file per game file an admitted bundle's "edits"
 * names. Each belongs to the product's pseudo-bundle (bundles[nbundles], never counted or admitted), is never
 * "served" and has no disk file; its bytes are the text generated for the current listing (ms_reg_memo.body,
 * read through scope_body), the game's text with the serving bundles' edits applied. Where a bundle shadows
 * that name, its winner points at the synthetic file (registry_of) and the scope pick moves there; elsewhere
 * the synthetic file is the path's key (registry_keyed). With no text for the listing the game's file answers. */

typedef struct ms_reg_memo {
    uint64_t sig;                         /* the serving set and the choices it was generated for */
    ms_body **body;                       /* per registry file: the text it serves, or NULL (the game's) */
    int nrw;                              /* encounter and score decls served with the assigned bits */
    int *rw_file;
    ms_body **rw_body;
    const char **lines;                   /* sh_modserve_registry_report */
    int nlines, nsources;
    int *gate;                            /* per registry file: the source bundle whose requirement gates gate its text, or -1 */
    unsigned standin[32];                 /* per spawn-type bit assigned to a ported demon: the stock bits it stands in for */
    int nsingles;
    sh_mr_single *singles;
    int *actors, nactors;                 /* private entityDefs listed in this conductor */
    sh_mr_weapon_filter *weapon_filters;
    int nweapon_filters;
    int npins;                            /* the types it gave, to pin on a save (sh_modserve_spawn_pins) */
    const char **pin_salt, **pin_slot;
    struct ms_reg_memo *next;
} ms_reg_memo;

int ms_conductor_actor(const ms_index *x, int file)
{
    const ms_reg_memo *m = InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL);
    for (int i = 0; m && i < m->nactors; ++i)
        if (m->actors[i] == file) return 1;
    return 0;
}

/* Stand-ins belong to the published registry. A private build never changes them. */
unsigned sh_modserve_spawn_type_standin(unsigned type)
{
    unsigned result = 0;
    if (!type || (type & ((1u << 19) - 1u)) || (type & (1u << 30))) return 0;   /* a stock type: the game's own */
    sh_modserve_read_begin();
    ms_index *x = g_index;
    const ms_reg_memo *m = x ? InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL) : NULL;
    for (int b = 19; m && !result && b < 32; ++b)
        if (type & (1u << b)) result = m->standin[b];
    sh_modserve_read_end();
    return result;
}

typedef struct ms_scope_choice { char *slot, *key; } ms_scope_choice;   /* both malloc'd */
static ms_scope_choice *g_scope_choice;   /* the open map's choices between mods' edits (g_scope_lock) */
static int g_scope_nchoice;

static volatile LONG g_scope_choice_rev;

/* The key chosen for the slot `kind` + `name` (any case), or NULL (under g_scope_lock). */
static const char *ms_scope_choice_key(const char *kind, const char *name)
{
    size_t kl = strlen(kind);
    int i;
    for (i = 0; i < g_scope_nchoice; ++i)
        if (!strncmp(g_scope_choice[i].slot, kind, kl) && !_stricmp(g_scope_choice[i].slot + kl, name))
            return g_scope_choice[i].key;
    return NULL;
}

int sh_modserve_scope_choice(const char *slot, char *key, size_t cap)
{
    const char *got;
    if (key && cap) key[0] = 0;
    if (!slot) return 0;
    AcquireSRWLockShared(&g_scope_lock);
    got = ms_scope_choice_key("", slot);
    if (got && key && cap) strncpy_s(key, cap, got, _TRUNCATE);
    ReleaseSRWLockShared(&g_scope_lock);
    return got != NULL;
}

long sh_modserve_scope_choice_revision(void) { return InterlockedCompareExchange(&g_scope_choice_rev, 0, 0); }

/* The open map selects a single whole-map unit per salt (g_scope_lock). */
typedef struct ms_scope_rules { char salt[64]; char *rules; } ms_scope_rules;
static ms_scope_rules *g_scope_rules;
static int g_scope_nrules;

/* The selected map root, or an empty string (under g_scope_lock). */
static const char *ms_scope_rules_of(const char *salt)
{
    int i;
    for (i = 0; salt && i < g_scope_nrules; ++i) if (!_stricmp(g_scope_rules[i].salt, salt)) return g_scope_rules[i].rules;
    return "";
}

static void ms_scope_rules_clear(void)
{
    int i;
    for (i = 0; i < g_scope_nrules; ++i) free(g_scope_rules[i].rules);
    free(g_scope_rules);
    g_scope_rules = NULL;
    g_scope_nrules = 0;
    g_scope_rules_set = 0;
}

int sh_modserve_scope_set_rules(const char *const *salts, const char *const *rules, int n, int recompute)
{
    ms_index *x;
    int i, changed = 0;
    AcquireSRWLockExclusive(&g_build_lock);
    x = (ms_index *)g_index;
    AcquireSRWLockExclusive(&g_scope_lock);
    __try {
        ms_scope_rules_clear();
        g_scope_rules_set = 1;
        if (n > 0 && (g_scope_rules = (ms_scope_rules *)calloc((size_t)n, sizeof *g_scope_rules)) != NULL)
            for (i = 0; salts && rules && i < n; ++i) {
                ms_scope_rules *r = &g_scope_rules[g_scope_nrules];
                if (!salts[i] || !rules[i] || !rules[i][0] || strlen(salts[i]) >= sizeof r->salt) continue;
                strcpy_s(r->salt, sizeof r->salt, salts[i]);
                if (!(r->rules = _strdup(rules[i]))) continue;
                g_scope_nrules++;
            }
        if (recompute && x) changed = ms_scope_compute(x, 1);
    } __finally {
        ReleaseSRWLockExclusive(&g_scope_lock);
        ReleaseSRWLockExclusive(&g_build_lock);
    }
    return changed;
}

/* Forget the choices (under g_scope_lock). */
static void ms_scope_choices_clear(void)
{
    int i;
    InterlockedIncrement(&g_scope_choice_rev);
    for (i = 0; i < g_scope_nchoice; ++i) { free(g_scope_choice[i].slot); free(g_scope_choice[i].key); }
    free(g_scope_choice);
    g_scope_choice = NULL;
    g_scope_nchoice = 0;
}

/* The bundle whose requirement gates gate what `f` serves: its own, or, for
 * a generated text, the first source with requirements whose edits changed
 * it. */
const ms_bundle *ms_gate_of(const ms_index *x, const ms_file *f)
{
    if (f->registry) {
        const ms_reg_memo *m = (const ms_reg_memo *)InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL);
        int k = (int)(f - x->files) - x->reg_first;
        if (m && m->gate && k >= 0 && k < x->reg_count && m->gate[k] >= 0) return &x->bundles[m->gate[k]];
    }
    return &x->bundles[f->bundle];
}

int ms_live(const ms_index *x, const ms_file *f)
{
    return ((f->served && x->bundles[f->bundle].admitted) || f->registry_keyed) && !f->edit;
}


typedef struct ms_req_list { char **reqs; int n, cap; int oom; } ms_req_list;

static void ms_req_list_add(void *context, const char *file, const sh_dt_counts *counts)
{
    ms_req_list *l = (ms_req_list *)context;
    char *req;
    int k;
    (void)counts;
    if (!file) return;
    if (!(req = _strdup(file))) { l->oom = 1; return; }
    ms_lower(req);
    for (k = 0; k < l->n; ++k) if (!strcmp(l->reqs[k], req)) { free(req); return; }
    if (!ms_grow((void **)&l->reqs, &l->cap, l->n + 1, sizeof *l->reqs)) { free(req); l->oom = 1; return; }
    l->reqs[l->n++] = req;
}

static void ms_req_list_free(ms_req_list *l)
{
    int k;
    for (k = 0; k < l->n; ++k) free(l->reqs[k]);
    free(l->reqs);
    l->reqs = NULL;
    l->n = l->cap = 0;
}

static int ms_req_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The edited copies of each admitted bundle (ms_file.edit): never served. */
static void ms_mark_edits(ms_index *x)
{
    int i, k, j;
    for (i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        ms_req_list l = { NULL, 0, 0, 0 };
        if (!b->edits || !b->edits_len) continue;
        if (sh_dt_edits_files(b->edits, b->edits_len, ms_req_list_add, &l) < 0)
            ms_log("bundle '%s': its product block's edits do not read; nothing it edits is generated", b->folder);
        for (k = b->first_file; k < b->first_file + b->file_count; ++k)
            for (j = 0; j < l.n; ++j)
                if (!strcmp(x->files[k].request, l.reqs[j])) { x->files[k].edit = 1; break; }
        ms_req_list_free(&l);
    }
}

/* A later refresh must retry failed reads before deciding the inventory is equivalent. */
static char *ms_inventory_text(ms_index *x, const ms_file *f, size_t *len)
{
    const ms_bundle *b = x->bundles + f->bundle;
    ms_prepared_file *input = b->prepared && !f->stock && b->prepared->ready ?
        b->prepared->files + (f - x->files - b->first_file) : NULL;
    if (input && input->picker_text) {
        *len = (size_t)f->size;
        return (char *)ms_text_copy(input->picker_text, *len);
    }
    char *text = NULL;
    if (x->boot && f - x->files < x->boot_count) {
        const ms_boot_file *slot = &x->boot[f - x->files];
        if (slot->bytes && slot->disk == f->disk) {
            *len = (size_t)f->size;
            text = (char *)ms_text_copy(slot->bytes, *len);
        }
    }
    if (!text) text = ms_reg_text(f, len);
    if (!text) x->inventory_incomplete = 1;
    else if (input && *len == f->size) input->picker_text = ms_keep_text(x, text, *len);
    return text;
}

/* Both picker chains require a local intermediate. Check its metadata
 * before reading every entity or Toybox declaration in an unrelated pack. */
static int ms_has_picker_input(const ms_index *x, const ms_bundle *b, const char *type)
{
    for (int i = b->first_file; i < b->first_file + b->file_count; ++i) {
        const ms_file *f = &x->files[i];
        if ((f->served || f->alt_of >= 0) && !f->edit && !f->is_shadow && f->pname && ms_is_type(f->ptype, type))
            return 1;
    }
    return 0;
}

/* The single-demon encounters of the installed mods' root builds (each snapAiEncounter a mod's own Toybox
 * placeable spawns, via idPlaceableSnapAIEncounter encounterToSpawn), offered by the editor's pickers
 * (SH_MR_GROWN_LISTS); a grown list never declares a mod, only referencing the mod's entity does. */
static int ms_registry_grown(ms_index *x)
{
    const char **names = NULL;
    int i, k, cap = 0, n = 0;
    x->grown = NULL;
    x->ngrown = 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted || !ms_has_picker_input(x, b, "snapAiEncounter")) continue;
        for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
            ms_file *f = &x->files[k];
            size_t len = 0;
            char *t, spawn[512];
            int q;
            if ((!f->served && f->alt_of < 0) || f->edit || f->is_shadow || !ms_is_type(f->ptype, "entityDef") || !f->pname) continue;
            if (!(t = ms_inventory_text(x, f, &len))) continue;
            q = sh_modregistry_placeable_encounter(t, len, spawn, sizeof spawn);
            HeapFree(GetProcessHeap(), 0, t);
            if (!q) continue;
            for (q = b->first_file; q < b->first_file + b->file_count; ++q) {
                const ms_file *e = &x->files[q];
                int d, held = 0;
                if ((!e->served && e->alt_of < 0) || e->edit || e->is_shadow || !ms_is_type(e->ptype, "snapAiEncounter") || !e->pname ||
                    _stricmp(e->pname, spawn)) continue;
                f->placeable_encounter = 1;
                f->encounter_need = (e->served ? q : e->alt_of) + 1;
                if (b->place || (!e->served && e->alt_of < 0) || (!f->served && f->alt_of < 0)) break;
                for (d = 0; d < n && !held; ++d) held = !_stricmp(names[d], e->pname);
                if (held) break;
                if (!ms_grow((void **)&names, &cap, n + 1, sizeof(char *))) { free(names); return 0; }
                names[n++] = e->pname;
                break;
            }
        }
    }
    if (n) {
        x->grown = (const char **)ms_alloc(x, sizeof(char *) * (size_t)n);
        if (!x->grown) { free(names); return 0; }
        memcpy((void *)x->grown, names, sizeof(char *) * (size_t)n);
        x->ngrown = n;
    }
    free(names);
    if (x->ngrown) ms_log("registry: the editor's encounter pickers offer %d single-demon encounter(s) of the installed mods",
                          x->ngrown);
    return 1;
}

static const ms_file *ms_bundle_find_decl(const ms_index *x, const ms_bundle *b, const char *ptype, const char *pname)
{
    int k;
    if (!pname || !pname[0]) return NULL;
    for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
        const ms_file *f = &x->files[k];
        if ((!f->served && f->alt_of < 0) || f->edit || f->is_shadow || !f->pname) continue;
        if (ms_is_type(f->ptype, ptype) && !_stricmp(f->pname, pname)) return f;
    }
    return NULL;
}

/* Discover Toybox weapons of admitted root builds along the decl chain:
 * snapEditorEntityDef -> entityDef -> useableComponentDecl (propItem) -> inventoryDecl (weapon). */
static int ms_registry_grown_weapons(ms_index *x)
{
    sh_mr_weapon *list = NULL;
    int i, k, cap = 0, n = 0;
    x->grown_weapons = NULL;
    x->ngrown_weapons = 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted || b->place || !ms_has_picker_input(x, b, "propItem")) continue;
        for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
            const ms_file *sf = &x->files[k], *ef, *pf, *wf;
            char *st = NULL, *et = NULL, *pt = NULL, *wt = NULL;
            size_t slen = 0, elen = 0, plen = 0, wlen = 0;
            char sedef_ent[512] = "", disp[256] = "", desc[256] = "";
            char ent_static[512] = "", ent_pinata[512] = "", prop_name[512] = "", wep_name[512] = "";
            int d, held = 0;
            if ((!sf->served && sf->alt_of < 0) || sf->edit || sf->is_shadow || !ms_is_type(sf->ptype, "snapEditorEntityDef")) continue;
            if (!(st = ms_inventory_text(x, sf, &slen))) continue;
            if (!sh_modregistry_decl_string(st, slen, "entityDef", sedef_ent, sizeof sedef_ent) || !sedef_ent[0]) {
                HeapFree(GetProcessHeap(), 0, st);
                continue;
            }
            (void)sh_modregistry_decl_string(st, slen, "displayNameTag", disp, sizeof disp);
            (void)sh_modregistry_decl_string(st, slen, "displayDescriptionTag", desc, sizeof desc);
            HeapFree(GetProcessHeap(), 0, st);

            ef = ms_bundle_find_decl(x, b, "entityDef", sedef_ent);
            if (!ef || !(et = ms_inventory_text(x, ef, &elen))) continue;
            (void)sh_modregistry_decl_string(et, elen, "entityStatic", ent_static, sizeof ent_static);
            (void)sh_modregistry_decl_string(et, elen, "entityPinata", ent_pinata, sizeof ent_pinata);
            (void)sh_modregistry_decl_string(et, elen, "useableComponentDecl", prop_name, sizeof prop_name);
            if (!disp[0]) (void)sh_modregistry_decl_string(et, elen, "displayName", disp, sizeof disp);
            HeapFree(GetProcessHeap(), 0, et);

            if (!ent_static[0]) strncpy_s(ent_static, sizeof ent_static, sedef_ent, _TRUNCATE);
            if (!prop_name[0] && _stricmp(ent_static, sedef_ent) != 0) {
                const ms_file *esf = ms_bundle_find_decl(x, b, "entityDef", ent_static);
                size_t eslen = 0;
                char *est = esf ? ms_inventory_text(x, esf, &eslen) : NULL;
                if (est) {
                    (void)sh_modregistry_decl_string(est, eslen, "useableComponentDecl", prop_name, sizeof prop_name);
                    HeapFree(GetProcessHeap(), 0, est);
                }
            }
            if (!prop_name[0]) continue;
            pf = ms_bundle_find_decl(x, b, "propItem", prop_name);
            if (!pf || !(pt = ms_inventory_text(x, pf, &plen))) continue;
            (void)sh_modregistry_decl_string(pt, plen, "inventoryDecl", wep_name, sizeof wep_name);
            HeapFree(GetProcessHeap(), 0, pt);
            if (!wep_name[0]) continue;

            wf = ms_bundle_find_decl(x, b, "weapon", wep_name);
            if (!wf) {
                char *request = NULL, sha[SH_MB_HASH_HEX + 1];
                unsigned long long size;
                if (!sh_mb_need_requests("weapon", wep_name, &request, 1)) continue;
                int shipped = sh_mb_stock_identify(request, sha, &size) == SH_MB_STOCK_OK;
                /* This decision depends on installed game content outside the folder inventory. */
                x->inventory_incomplete = 1;
                free(request);
                if (!shipped) continue;
            }
            for (d = 0; d < n && !held; ++d) held = !_stricmp(list[d].weapon, wep_name);
            if (held) continue;

            if (wf && (wt = ms_inventory_text(x, wf, &wlen)) != NULL) {
                if (!disp[0]) (void)sh_modregistry_decl_string(wt, wlen, "displayName", disp, sizeof disp);
                if (!desc[0]) (void)sh_modregistry_decl_string(wt, wlen, "description", desc, sizeof desc);
                if (!ent_pinata[0]) {
                    char wdrop[512] = "";
                    if (sh_modregistry_decl_string(wt, wlen, "entityDef", wdrop, sizeof wdrop) && wdrop[0] &&
                        ms_bundle_find_decl(x, b, "entityDef", wdrop))
                        strncpy_s(ent_pinata, sizeof ent_pinata, wdrop, _TRUNCATE);
                }
                HeapFree(GetProcessHeap(), 0, wt);
            }
            if (!ent_pinata[0]) strncpy_s(ent_pinata, sizeof ent_pinata, ent_static, _TRUNCATE);
            if (!ms_grow((void **)&list, &cap, n + 1, sizeof *list)) { free(list); return 0; }
            list[n].weapon = wf ? wf->pname : ms_strdup(x, wep_name);
            list[n].display_name = disp[0] ? ms_strdup(x, disp) : list[n].weapon;
            list[n].description = desc[0] ? ms_strdup(x, desc) : "";
            list[n].entity_static = ms_strdup(x, ent_static);
            list[n].entity_pinata = ms_strdup(x, ent_pinata);
            if (!list[n].weapon || !list[n].display_name || !list[n].description || !list[n].entity_static || !list[n].entity_pinata) {
                free(list);
                return 0;
            }
            n++;
        }
    }
    if (n) {
        x->grown_weapons = (sh_mr_weapon *)ms_alloc(x, sizeof *x->grown_weapons * (size_t)n);
        if (!x->grown_weapons) { free(list); return 0; }
        memcpy(x->grown_weapons, list, sizeof *x->grown_weapons * (size_t)n);
        x->ngrown_weapons = n;
    }
    free(list);
    if (x->ngrown_weapons)
        ms_log("registry: the editor's weapon pickers offer %d weapon(s) of the installed mods", x->ngrown_weapons);
    return 1;
}

static int ms_bundle_has_hands_subwebs(const ms_bundle *b)
{
    return b && b->registries && strstr(b->registries, "\"" SH_HS_REGISTRY_KEY "\"") != NULL;
}

static const char *ms_spawn_picker(const ms_file *f)
{
    if (!f->served || f->edit || f->is_shadow || f->is_restore ||
        !ms_is_type(f->ptype, "snapPropertyInspector_Enum")) return NULL;
    return sh_modregistry_spawn_picker(f->pname);
}

/* The synthetic files, after ms_resolve (winners known), before the tables. */
static int ms_registry_files(ms_index *x)
{
    ms_req_list l = { NULL, 0, 0, 0 };
    int i, k, any_hs = 0, any_wpn = 0;
    ms_bundle *pb;
    x->reg_count = 0;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted) continue;
        if (b->edits)
            (void)sh_dt_edits_files(b->edits, b->edits_len, ms_req_list_add, &l);
        if (ms_bundle_has_hands_subwebs(b)) any_hs = 1;
        for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
            const ms_file *f = &x->files[k];
            const char *picker = b->place ? NULL : ms_spawn_picker(f);
            if (picker) ms_req_list_add(&l, picker, NULL);
            if (f->served && !f->edit && !f->is_shadow && ms_is_type(f->ptype, "weapon")) any_wpn = 1;
            if (!b->place && f->is_shadow && !f->is_restore &&
                ms_is_type(f->ptype, "snapPropertyInspector_WeaponComponentFromEntity"))
                ms_req_list_add(&l, f->request, NULL);
        }
    }
    if (any_hs) {
        ms_req_list_add(&l, SH_HS_TARGET_MP, NULL);
        ms_req_list_add(&l, SH_HS_TARGET_MP_D1, NULL);
        ms_req_list_add(&l, SH_HS_TARGET_SP, NULL);
        ms_req_list_add(&l, SH_HS_TARGET_SP_D1, NULL);
    }
    if (!ms_registry_grown(x)) goto oom;
    if (!ms_registry_grown_weapons(x)) goto oom;
    for (i = 0; x->ngrown && i < SH_MR_GROWN_LIST_COUNT; ++i) ms_req_list_add(&l, SH_MR_GROWN_LISTS[i], NULL);
    if (x->ngrown) ms_req_list_add(&l, SH_MR_FLAG_PICKER, NULL);
    if (x->ngrown_weapons) {
        ms_req_list_add(&l, SH_MR_WEAPON_INSPECTOR, NULL);
        ms_req_list_add(&l, SH_MR_WEAPON_SPAWNER_INSPECTOR, NULL);
    }
    if (any_wpn) {
        for (i = 0; i < SH_MR_UNIVERSAL_AMMO_COUNT; ++i)
            ms_req_list_add(&l, SH_MR_UNIVERSAL_AMMO_TABLES[i], NULL);
    }
    if (l.oom) goto oom;
    if (l.n > 1) qsort(l.reqs, (size_t)l.n, sizeof *l.reqs, ms_req_cmp);
    /* The pseudo-bundle one past the count. */
    if (!ms_grow((void **)&x->bundles, &x->cbundles, x->nbundles + 1, sizeof(ms_bundle))) goto oom;
    pb = &x->bundles[x->nbundles];
    memset(pb, 0, sizeof *pb);
    pb->dir = pb->folder = "";
    pb->id = "snapmap-plus.registries";
    pb->hash = "";
    pb->name = "game files generated by the product from the declared mods' edits";
    pb->rank = -1;
    pb->cause = _strdup("the product's generated game files, per map");
    x->reg_made = 1;
    pb->first_file = x->nfiles;
    x->reg_bundle = x->nbundles;
    x->reg_first = x->nfiles;
    for (k = 0; k < l.n; ++k) {
        ms_file *f;
        int w = -1, j;
        const char *rest, *slash, *type;
        size_t n;
        if (strncmp(l.reqs[k], "generated/decls/", 16)) continue;
        rest = l.reqs[k] + 16;
        slash = strchr(rest, '/');
        n = strlen(rest);
        if (!slash || n < 6 || strcmp(rest + n - 5, ".decl")) continue;
        type = sh_mb_decl_type(rest, (size_t)(slash - rest));
        if (!ms_grow((void **)&x->files, &x->cfiles, x->nfiles + 1, sizeof(ms_file))) goto oom;
        f = &x->files[x->nfiles];
        memset(f, 0, sizeof *f);
        f->bundle = x->reg_bundle;
        f->request = ms_strdup(x, l.reqs[k]);
        f->disk = "";
        if (!f->request) goto oom;
        f->ptype = type ? type : ms_strndup(x, rest, (size_t)(slash - rest));
        f->pname = ms_strndup(x, slash + 1, strlen(slash + 1) - 5);
        if (!f->pname || !f->ptype) goto oom;
        f->reg = f->request + 16;
        f->is_decl = 1;
        f->is_shadow = 1;                 /* a game name: with nothing generated the game's bytes come back */
        f->rank = ms_rank(f->ptype);
        f->registry = x->reg_count + 1;
        f->alt_of = -1;
        f->scope_alt = -1;
        f->scope_last = -1;
        f->scope_last_body = NULL;
        for (j = 0; j < x->nfiles && w < 0; ++j)
            if (x->files[j].served && x->bundles[x->files[j].bundle].admitted && !strcmp(x->files[j].request, f->request)) w = j;
        if (w >= 0) x->files[w].registry_of = x->nfiles + 1;
        else f->registry_keyed = 1;
        x->nfiles++;
        x->reg_count++;
    }
    pb->file_count = x->reg_count;
    x->reg_xtext = (const char **)ms_alloc(x, sizeof(char *) * (size_t)(x->reg_count + 1));
    x->reg_xlen = (size_t *)ms_alloc(x, sizeof(size_t) * (size_t)(x->reg_count + 1));
    x->reg_xread = (unsigned char *)ms_alloc(x, (size_t)(x->reg_count + 1));
    if (!x->reg_xtext || !x->reg_xlen || !x->reg_xread) goto oom;
    memset((void *)x->reg_xtext, 0, sizeof(char *) * (size_t)(x->reg_count + 1));
    memset(x->reg_xlen, 0, sizeof(size_t) * (size_t)(x->reg_count + 1));
    memset(x->reg_xread, 0, (size_t)(x->reg_count + 1));
    ms_req_list_free(&l);
    return 1;
oom:
    ms_req_list_free(&l);
    return 0;
}

/* Which bundles the generator reads: edits, a served file at a registry's
 * name, or an encounter (the conductor's bits). */
static void ms_registry_relevant(ms_index *x)
{
    int i, k, r;
    x->has_spawn_choices = 0;
    x->has_weapon_decls = 0;
    for (i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        b->reg_relevant = 0;
        b->has_spawn_choices = 0;
        b->has_weapon_decls = 0;
        if (!b->admitted) continue;
        b->reg_relevant = b->edits != NULL || ms_bundle_has_hands_subwebs(b);
        for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
            const ms_file *f = &x->files[k];
            if (!b->place && ms_spawn_picker(f))
                b->reg_relevant = b->has_spawn_choices = x->has_spawn_choices = 1;
            if (!f->is_restore && ((!f->edit && !f->is_shadow && ms_is_type(f->ptype, "weapon")) ||
                ms_is_type(f->ptype, "snapPropertyInspector_WeaponComponentFromEntity"))) {
                b->has_weapon_decls = 1;
                x->has_weapon_decls = 1;
                b->reg_relevant = 1;
            }
            if (!b->reg_relevant) {
                b->reg_relevant = ms_is_type(f->ptype, "snapAiEncounter");
                for (r = 0; r < x->reg_count && !b->reg_relevant; ++r)
                    b->reg_relevant = f->served && !strcmp(f->request, x->files[x->reg_first + r].request);
            }
        }
    }
}

static ms_body *ms_reg_body_new(ms_index *x, const char *p, size_t len)
{
    ms_body *m = (ms_body *)ms_alloc(x, sizeof *m);
    unsigned char *b = (unsigned char *)ms_alloc(x, len ? len : 1);
    if (!m || !b) return NULL;
    memset(m, 0, sizeof *m);
    memcpy(b, p, len);
    m->p = b;
    m->len = len;
    return m;
}

/* A file's bytes as a NUL-terminated process-heap text, or NULL. */
char *ms_reg_text(const ms_file *f, size_t *len)
{
    size_t n = 0;
    unsigned char *raw = ms_file_raw(f, &n), *t;
    *len = 0;
    if (!raw) return NULL;
    t = (unsigned char *)HeapReAlloc(GetProcessHeap(), 0, raw, n + 1);
    if (!t) { HeapFree(GetProcessHeap(), 0, raw); return NULL; }
    t[n] = 0;
    *len = n;
    return (char *)t;
}

/* The game's text of registry file k, read once per index through the
 * installed-content reader (nothing is generated for one it cannot read). */
static void ms_registry_stock(ms_index *x, int k)
{
    const ms_file *f = &x->files[x->reg_first + k];
    char sha[SH_MB_HASH_HEX + 1];
    unsigned long long size = 0;
    unsigned char *bytes = NULL;
    size_t len = 0;
    if (x->reg_xread[k]) return;
    x->reg_xread[k] = 1;
    if (sh_mb_stock_identify(f->request, sha, &size) == SH_MB_STOCK_OK &&
        sh_mb_stock_read(f->request, sha, &bytes, &len, f->request, NULL) == SH_MB_STOCK_OK) {
        char *t = (char *)ms_alloc(x, len + 1);
        if (t) { memcpy(t, bytes, len); t[len] = 0; x->reg_xtext[k] = t; x->reg_xlen[k] = len; }
        HeapFree(GetProcessHeap(), 0, bytes);
    } else ms_log("registry: the game's %s could not be read; nothing is generated for it", f->request);
}

static int ms_reg_order(const void *a, const void *b)
{
    const ms_bundle *x = *(const ms_bundle *const *)a, *y = *(const ms_bundle *const *)b;
    int c;
    if (x->rank >= 0 || y->rank >= 0) {
        if (x->rank < 0) return 1;
        if (y->rank < 0) return -1;
        return x->rank < y->rank ? -1 : x->rank > y->rank;
    }
    c = strcmp(x->id, y->id);
    return c ? c : strcmp(x->hash, y->hash);
}

static int ms_reg_own(char ***owned, int *n, int *cap, char *text)
{
    if (!text) return 0;
    if (!ms_grow((void **)owned, cap, *n + 1, sizeof(char *))) { HeapFree(GetProcessHeap(), 0, text); return 0; }
    (*owned)[(*n)++] = text;
    return 1;
}

/* Generate the registry files for the bundles in `set` (serving order). */
static int ms_entity_unavailable(void *context, const char *name)
{
    const ms_index *x = (const ms_index *)context;
    return ms_actor_unavailable(x, ms_provider(x, "entityDef", name));
}

static void ms_single_actor(void *context, int encounter, const char *actor)
{
    ms_index *x = (ms_index *)context;
    int f = ms_provider(x, "entityDef", actor);
    if (f >= 0 && encounter >= 0 && encounter < x->nfiles) x->files[encounter].encounter_need = f + 1;
}

/* Only immutable inputs cross from scope selection to registry generation.
 * Bundle pointers and copied strings belong to the private index. */
typedef struct ms_registry_inputs {
    ms_bundle **set;
    int n, grow, nchoices;
    uint64_t sig;
    sh_mr_choice *choices;
    const char **rules;
} ms_registry_inputs;

static ms_reg_memo *ms_registry_generate(ms_index *x, const ms_registry_inputs *in)
{
    ms_bundle **set = in->set;
    int n = in->n, grow = in->grow;
    sh_mr_source *src = (sh_mr_source *)calloc((size_t)(n ? n : 1), sizeof *src);
    sh_mr_decl **decls = (sh_mr_decl **)calloc((size_t)(n ? n : 1), sizeof *decls);
    char **derived = (char **)calloc((size_t)(n ? n : 1), sizeof *derived);   /* a shadow's edits (malloc'd) */
    sh_mr_target *tg = (sh_mr_target *)calloc((size_t)(x->reg_count + 1), sizeof *tg);
    char **owned = NULL;
    int nowned = 0, cowned = 0, i, k;
    sh_mr_result r;
    ms_reg_memo *m = NULL;
    memset(&r, 0, sizeof r);
    if (!src || !decls || !derived || !tg) goto done;
    for (k = 0; k < x->reg_count; ++k) {
        ms_registry_stock(x, k);
        tg[k].request = x->files[x->reg_first + k].request;
        tg[k].text = x->reg_xtext[k];
        tg[k].len = x->reg_xlen[k];
    }
    for (i = 0; i < n; ++i) {
        ms_bundle *b = set[i];
        sh_mr_source *s = &src[i];
        int declared = b->rank >= 0;
        int nd = 0, want_decls = declared && b->edits && strstr(b->edits, SH_MB_REGISTRY_CONDUCTOR) != NULL;
        s->key = b->id;
        s->who = ms_strdup(x, ms_label(b));
        s->editor_only = !declared;
        if (x->refusals) {
            s->entity_unavailable = ms_entity_unavailable;
            s->single_actor = ms_single_actor;
            s->context = x;
        }
        if (declared) {
            s->edits = b->edits;
            s->edits_len = b->edits_len;
            /* Published units already contain the selected changes. Local
             * placeables carry their full edits with any placement. */
            s->rule_filter = !b->placeable && !b->place;
            if (s->rule_filter) s->rules = in->rules[i];
        }
        /* A full shadow copy contributes its diff. Skip withdrawn files before composing it. */
        for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
            const ms_file *f = &x->files[k];
            int inspector = f->is_shadow && ms_is_type(f->ptype, "snapPropertyInspector_WeaponComponentFromEntity");
            int provider = inspector && f->alt_of >= 0 ? f->alt_of : k;
            /* A local view keeps the whole catalog file, just as a support unit does. Filter
             * its entries before assigning types and before emitting the registry. The previous
             * scope's provider choices are still installed here, so use this view's bits. */
            if (f->view_off) {
                if (!f->is_shadow && !f->is_restore && f->pname && ms_is_type(f->ptype, "entityDef")) {
                    if (!s->absent && !(s->absent = calloc((size_t)b->file_count, sizeof *s->absent))) goto done;
                    s->absent[s->absent_count++] = f->pname;
                }
                continue;
            }
            if (inspector ? (!grow || b->place || f->is_restore) : !declared) continue;
            if (!x->files[provider].served || f->edit || !x->files[provider].registry_of) continue;
            int q = x->files[provider].registry_of - 1 - x->reg_first;
            if (q < 0 || q >= x->reg_count || !tg[q].text) continue;
            {
                size_t len = 0;
                char *t = ms_reg_text(f, &len), cause[SH_DT_CAUSE_CAP], *one;
                if (!ms_reg_own(&owned, &nowned, &cowned, t)) continue;
                one = sh_dt_diff(f->request, tg[q].text, tg[q].len, t, len, NULL, cause, sizeof cause);
                if (!one) {
                    ms_log("registry: %s: %s's copy of %s does not parse (%s); it adds nothing", ms_label(b), b->id, f->request,
                           cause);
                    continue;
                }
                {
                    size_t ol = derived[i] ? strlen(derived[i]) : 0, al = strlen(one);
                    char *g = (char *)realloc(derived[i], ol + al + 3);
                    if (g) {
                        if (!ol) { g[0] = '['; memcpy(g + 1, one, al); g[al + 1] = ']'; g[al + 2] = 0; }
                        else { g[ol - 1] = ','; memcpy(g + ol, one, al); g[ol + al] = ']'; g[ol + al + 1] = 0; }
                        derived[i] = g;
                    }
                }
                free(one);
                if (!_stricmp(f->request, SH_MB_REGISTRY_CONDUCTOR)) want_decls = 1;
                ms_log("registry: %s carries its own %s; its edits against the game's text are applied", ms_label(b),
                       f->request);
            }
        }
        /* The derived edits join the build's own (an edited copy of another registry file, the conductor's among
         * them): both apply, neither replaces the other. */
        if (declared && derived[i] && b->edits && b->edits_len > 2 && b->edits[0] == '[') {
            size_t dl = strlen(derived[i]), el = b->edits_len;
            char *both = (char *)malloc(el + dl + 2);
            while (el > 1 && b->edits[el - 1] != ']') el--;   /* to the array's closing bracket */
            el--;                                              /* "[a,b" */
            if (both && el >= 1) {
                memcpy(both, b->edits, el);   /* "[a,b" */
                both[el] = ',';
                memcpy(both + el + 1, derived[i] + 1, dl);   /* "c,d]" and its NUL */
                free(derived[i]);
                derived[i] = both;
            } else free(both);
        }
        if (derived[i]) { s->edits = derived[i]; s->edits_len = strlen(derived[i]); }
        if (want_decls || b->has_weapon_decls || (grow && b->has_spawn_choices)) {
            decls[i] = (sh_mr_decl *)calloc((size_t)(b->file_count ? b->file_count : 1), sizeof **decls);
            if (!decls[i]) goto done;
            for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
                const ms_file *f = &x->files[k];
                int kind = -1;
                size_t len = 0;
                char *t;
                if (f->view_off) continue;
                if (grow && b->has_spawn_choices && ms_spawn_picker(f)) kind = SH_MR_DECL_SPAWN_INSP;
                else if (want_decls && ms_is_type(f->ptype, "snapAiScore")) kind = SH_MR_DECL_SCORE;
                else if (want_decls && ms_is_type(f->ptype, "snapAiEncounter")) kind = SH_MR_DECL_ENCOUNTER;
                else if (b->has_weapon_decls && (f->served || f->alt_of >= 0) && !f->edit && !f->is_shadow &&
                         ms_is_type(f->ptype, "weapon")) kind = SH_MR_DECL_WEAPON;
                else if (b->has_weapon_decls && (f->served || f->alt_of >= 0) && !f->edit && !f->is_shadow &&
                         ms_is_type(f->ptype, "snapPropertyInspector_WeaponComponentFromEntity")) kind = SH_MR_DECL_WEAPON_INSP;
                else if (declared && b->has_weapon_decls && (f->served || f->alt_of >= 0) && !f->edit && !f->is_shadow &&
                         ms_is_type(f->ptype, "ammo")) kind = SH_MR_DECL_AMMO;
                if (kind < 0) continue;
                t = ms_reg_text(f, &len);
                if (!ms_reg_own(&owned, &nowned, &cowned, t)) continue;
                decls[i][nd].text = t;
                decls[i][nd].len = len;
                decls[i][nd].name = f->pname;
                decls[i][nd].score = kind;
                decls[i][nd].id = k;
                nd++;
            }
            s->decls = decls[i];
            s->ndecls = nd;
        }
    }
    if (!sh_modregistry_generate_ex(src, n, tg, x->reg_count, in->choices, in->nchoices, grow ? x->grown : NULL,
                                    grow ? x->ngrown : 0, grow ? x->grown_weapons : NULL,
                                    grow ? x->ngrown_weapons : 0, &r)) goto done;
    m = (ms_reg_memo *)ms_alloc(x, sizeof *m);
    if (!m) goto done;
    memset(m, 0, sizeof *m);
    m->sig = in->sig;
    m->nsources = n;
    if (r.nweapon_filters) {
        m->weapon_filters = ms_alloc(x, (size_t)r.nweapon_filters * sizeof *m->weapon_filters);
        if (!m->weapon_filters) { m = NULL; goto done; }
        for (i = 0; i < r.nweapon_filters; i++) {
            sh_mr_weapon_filter *copy = &m->weapon_filters[i];
            *copy = r.weapon_filters[i];
            size_t bytes = (size_t)copy->count * sizeof *copy->families;
            copy->families = ms_alloc(x, bytes);
            if (!copy->families) { m = NULL; goto done; }
            memcpy(copy->families, r.weapon_filters[i].families, bytes);
        }
        m->nweapon_filters = r.nweapon_filters;
    }
    if (r.nentries) m->actors = ms_alloc(x, (size_t)r.nentries * sizeof *m->actors);
    for (i = 0; i < r.nentries; ++i) {
        if (m->actors && r.entries[i].def && !strncmp(r.entries[i].def, "mods/", 5)) {
            int actor = ms_provider(x, "entityDef", r.entries[i].def);
            if (actor >= 0 && &x->bundles[x->files[actor].bundle] == set[r.entries[i].source])
                m->actors[m->nactors++] = actor;
        }
        unsigned bit = r.entries[i].bit;
        int b;
        for (b = 19; b < 32; ++b) if (bit == (1u << b) && !m->standin[b]) m->standin[b] = r.entries[i].standin;
    }
    if (r.nsingles) {
        m->singles = (sh_mr_single *)ms_alloc(x, sizeof *m->singles * (size_t)r.nsingles);
        if (!m->singles) { m = NULL; goto done; }
        for (i = 0; i < r.nsingles; ++i) {
            m->singles[i].file = r.singles[i].file;
            m->singles[i].actor = ms_strdup(x, r.singles[i].actor);
            if (!m->singles[i].actor) { m = NULL; goto done; }
        }
        m->nsingles = r.nsingles;
    }
    if (r.nentries) {
        m->pin_salt = (const char **)ms_alloc(x, sizeof(char *) * (size_t)r.nentries);
        m->pin_slot = (const char **)ms_alloc(x, sizeof(char *) * (size_t)r.nentries);
        for (i = 0; m->pin_salt && m->pin_slot && i < r.nentries; ++i) {
            const sh_mr_entry *e = &r.entries[i];
            char slot[600];
            int b;
            if (e->shared || !e->encounter || !src[e->source].key) continue;
            for (b = SH_MR_BIT_FIRST; b <= SH_MR_BIT_LAST && e->bit != (1u << b); ++b) {}
            if (b > SH_MR_BIT_LAST) continue;
            _snprintf_s(slot, sizeof slot, _TRUNCATE, "%s%d/%s", SH_MR_PIN, b, e->encounter);
            if (!sh_modregistry_slot_valid(slot)) continue;
            m->pin_salt[m->npins] = ms_strdup(x, src[e->source].key);
            m->pin_slot[m->npins] = ms_strdup(x, slot);
            if (m->pin_salt[m->npins] && m->pin_slot[m->npins]) m->npins++;
        }
    }
    m->body = (ms_body **)ms_alloc(x, sizeof(ms_body *) * (size_t)(x->reg_count ? x->reg_count : 1));
    m->gate = (int *)ms_alloc(x, sizeof(int) * (size_t)(x->reg_count ? x->reg_count : 1));
    if (!m->body || !m->gate) { m = NULL; goto done; }
    memset(m->body, 0, sizeof(ms_body *) * (size_t)(x->reg_count ? x->reg_count : 1));
    for (k = 0; k < x->reg_count; ++k) {
        m->gate[k] = -1;
        if (k < r.ntargets && r.text[k]) m->body[k] = ms_reg_body_new(x, r.text[k], r.len[k]);
        /* The gates of the generated texts: the first contributing source with requirements. */
        for (i = 0; k < r.ntargets && i < n && m->gate[k] < 0; ++i)
            if (r.used[k][i] && ms_req_needs(set[i])) m->gate[k] = (int)(set[i] - x->bundles);
    }
    /* Additive first-person hands animWeb subWeb composition from declared bundles. */
    {
        const char **hs_texts = NULL;
        size_t *hs_lens = NULL;
        int n_hs = 0, c_hs = 0, first_hs_gate = -1;
        for (i = 0; i < n; ++i) {
            ms_bundle *b = set[i];
            char **hreqs = NULL;
            int nhreqs = 0, hi;
            if (b->rank < 0 || !ms_bundle_has_hands_subwebs(b)) continue;
            /* Pickups use their world models in the editor. Parsing the
             * player's four hands webs here would load the first-person
             * clips for every sibling weapon. A local weapon pack uses
             * the Play view's selected fragments before map conversion.
             * grow is in the memo key and always false in Play. */
            if (grow && b->root_build && !b->place && b->has_rows && b->has_weapon_decls) continue;
            if (!sh_hs_registry_requests(b->registries, &hreqs, &nhreqs)) continue;
            for (hi = 0; hi < nhreqs; ++hi) {
                int fi;
                for (fi = b->first_file; fi < b->first_file + b->file_count && fi < x->nfiles; ++fi) {
                    const ms_file *f = &x->files[fi];
                    size_t flen = 0;
                    char *ftext;
                    if (!f->request || _stricmp(f->request, hreqs[hi]) != 0) continue;
                    if (f->withdrawn || InterlockedCompareExchange((volatile LONG *)&f->view_off, 0, 0)) break;
                    ftext = ms_reg_text(f, &flen);
                    if (!ftext) break;
                    if (!ms_reg_own(&owned, &nowned, &cowned, ftext)) break;
                    if (n_hs == c_hs) {
                        int nc = c_hs ? c_hs * 2 : 8;
                        const char **gt = (const char **)realloc((void *)hs_texts, (size_t)nc * sizeof *gt);
                        size_t *gl = gt ? (size_t *)realloc(hs_lens, (size_t)nc * sizeof *gl) : NULL;
                        if (!gt || !gl) { if (gt) hs_texts = gt; break; }
                        hs_texts = gt;
                        hs_lens = gl;
                        c_hs = nc;
                    }
                    hs_texts[n_hs] = ftext;
                    hs_lens[n_hs] = flen;
                    n_hs++;
                    if (first_hs_gate < 0 && ms_req_needs(b)) first_hs_gate = (int)(b - x->bundles);
                    break;
                }
            }
            sh_hs_requests_free(hreqs, nhreqs);
        }
        if (n_hs > 0) {
            for (k = 0; k < x->reg_count; ++k) {
                const char *base_p;
                size_t base_len;
                char *comp = NULL;
                size_t comp_len = 0;
                sh_hs_stats hstats;
                if (_stricmp(tg[k].request, SH_HS_TARGET_MP) != 0 &&
                    _stricmp(tg[k].request, SH_HS_TARGET_MP_D1) != 0 &&
                    _stricmp(tg[k].request, SH_HS_TARGET_SP) != 0 &&
                    _stricmp(tg[k].request, SH_HS_TARGET_SP_D1) != 0)
                    continue;
                base_p = m->body[k] ? (const char *)m->body[k]->p : tg[k].text;
                base_len = m->body[k] ? m->body[k]->len : tg[k].len;
                if (!base_p || !base_len) continue;
                {
                    int hrc = sh_hands_subweb_compose(base_p, base_len, hs_texts, hs_lens, n_hs,
                                                      &comp, &comp_len, &hstats);
                    if (hrc == SH_HS_ERR_EDGE_LIMIT) {
                        ms_log("hands-subweb: REFUSED %s (%d total edges exceeds %d safety ceiling; "
                               "DOOM 2016's signed int16 edgeIndex overflows at %d and corrupts heap memory -- "
                               "share subWebs across variants or omit unused bringup_intro nodes)",
                               tg[k].request, hstats.edges_total, SH_HS_EDGE_LIMIT, SH_HS_ENGINE_EDGE_MAX);
                    } else if (hrc == 1 && comp) {
                        if (hstats.edge_warn) {
                            ms_log("hands-subweb: WARNING %s has %d total edges (above %d warning threshold; "
                                   "DOOM 2016's signed int16 edgeIndex ceiling is %d)",
                                   tg[k].request, hstats.edges_total, SH_HS_EDGE_WARN, SH_HS_ENGINE_EDGE_MAX);
                        }
                        if (hstats.models_added > 0 || hstats.subwebs_added > 0) {
                            ms_body *nb = ms_reg_body_new(x, comp, comp_len);
                            if (nb) {
                                m->body[k] = nb;
                                if (m->gate[k] < 0 && first_hs_gate >= 0) m->gate[k] = first_hs_gate;
                                ms_log("hands-subweb: composed %s (+%d model(s), +%d subWeb(s), +%d weapon-switch "
                                       "edge(s), %d total edges from %d fragment(s))",
                                       tg[k].request, hstats.models_added, hstats.subwebs_added,
                                       hstats.switch_edges_added, hstats.edges_total, n_hs);
                            }
                        }
                        free(comp);
                    }
                }
            }
        }
        free((void *)hs_texts);
        free(hs_lens);
    }
    if (r.nrewrites) {
        m->rw_file = (int *)ms_alloc(x, sizeof(int) * (size_t)r.nrewrites);
        m->rw_body = (ms_body **)ms_alloc(x, sizeof(ms_body *) * (size_t)r.nrewrites);
        if (m->rw_file && m->rw_body)
            for (i = 0; i < r.nrewrites; ++i) {
                m->rw_file[m->nrw] = r.rewrites[i].id;
                m->rw_body[m->nrw] = ms_reg_body_new(x, r.rewrites[i].text, r.rewrites[i].len);
                if (m->rw_body[m->nrw]) m->nrw++;
            }
    }
    if (r.nlines) {
        m->lines = (const char **)ms_alloc(x, sizeof(char *) * (size_t)r.nlines);
        if (m->lines)
            for (i = 0; i < r.nlines; ++i) {
                m->lines[m->nlines] = ms_strdup(x, r.lines[i]);
                if (m->lines[m->nlines]) m->nlines++;
            }
    }
    m->next = x->reg_memo;
    x->reg_memo = m;
done:
    sh_modregistry_result_free(&r);
    for (i = 0; i < nowned; ++i) HeapFree(GetProcessHeap(), 0, owned[i]);
    free(owned);
    for (i = 0; i < n; ++i) {
        if (decls) free(decls[i]);
        if (derived) free(derived[i]);
        if (src) free(src[i].absent);
    }
    free(src); free(decls); free(derived); free(tg);
    return m;
}

/* Two listings' registries serve the same bytes: per registry file the same
 * text, and the same rewritten decls. */
static int ms_reg_same(const ms_index *x, const ms_reg_memo *a, const ms_reg_memo *b)
{
    int k, i;
    if (a == b) return 1;
    for (k = 0; k < x->reg_count; ++k) {
        const ms_body *ba = a ? a->body[k] : NULL;
        const ms_body *bb = b ? b->body[k] : NULL;
        if (ba || bb) {
            if (!ba || !bb || ba->len != bb->len || memcmp(ba->p, bb->p, ba->len)) return 0;
        }
    }
    if ((a ? a->nrw : 0) != (b ? b->nrw : 0)) return 0;
    for (i = 0; a && b && i < a->nrw; ++i)
        if (a->rw_file[i] != b->rw_file[i] || a->rw_body[i]->len != b->rw_body[i]->len ||
            memcmp(a->rw_body[i]->p, b->rw_body[i]->p, a->rw_body[i]->len)) return 0;
    return 1;
}

/* The game's spawnAIType_t gains a member per free bit (sh_modregistry_flag_name), once: the AI Filter's flag
 * picker offers, reads and writes a type only by the name of a member (modregistry.h), and a map's saved mask names
 * a ported demon's type by it. The type system's call is bound at install (dllmain.c); retried until it answers. */
static sh_modserve_enum_extend_fn g_enum_extend;

void sh_modserve_set_enum_extend(sh_modserve_enum_extend_fn fn) { g_enum_extend = fn; }

static void ms_spawn_type_members(void)
{
    static volatile LONG done;
    static char names[SH_MR_BIT_LAST - SH_MR_BIT_FIRST + 1][32];
    const char *list[SH_MR_BIT_LAST - SH_MR_BIT_FIRST + 1];
    long long values[SH_MR_BIT_LAST - SH_MR_BIT_FIRST + 1];
    int b, n = 0, r;
    if (!g_enum_extend || InterlockedCompareExchange(&done, 0, 0)) return;
    for (b = SH_MR_BIT_FIRST; b <= SH_MR_BIT_LAST; ++b) {
        if (!sh_modregistry_flag_name(1u << b, names[n], sizeof names[n])) continue;
        list[n] = names[n];
        values[n++] = (long long)(1u << b);
    }
    r = g_enum_extend("spawnAIType_t", list, values, n);
    if (r < 0) return;                     /* the type system is not up yet */
    InterlockedExchange(&done, 1);
    if (r > 0) ms_log("registry: spawnAIType_t holds %d member(s) for ported demons' types (SPAWN_AI_TYPE_MOD_%d .. %d)",
                      r, SH_MR_BIT_FIRST, SH_MR_BIT_LAST);
    else ms_log("registry: spawnAIType_t takes no member for ported demons' types (it holds them already, or its record is not writable)");
}

int sh_modserve_weapon_filter_contains(unsigned handle, unsigned family)
{
    unsigned index = handle - SH_MR_WPN_FILTER_TAG;
    InterlockedIncrement(&g_readers);
    ms_index *x = g_index;
    const ms_reg_memo *m = x ? (const ms_reg_memo *)InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL) : NULL;
    int match = m && index < (unsigned)m->nweapon_filters && sh_mr_weapon_filter_contains(&m->weapon_filters[index], family);
    InterlockedDecrement(&g_readers);
    return match;
}

char *sh_modserve_shared_actor(const char *encounter)
{
    char *actor = NULL;
    const ms_reg_memo *m;
    ms_index *x;
    int i, file;
    if (!encounter || _strnicmp(encounter, "mods/", 5)) return NULL;
    InterlockedIncrement(&g_readers);
    x = g_index;
    m = x ? (const ms_reg_memo *)InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL) : NULL;
    if (m && m->nsingles && (file = ms_provider(x, "snapAiEncounter", encounter)) >= 0) {
        file = ms_scoped(x, file);
        for (i = 0; file >= 0 && i < m->nsingles; ++i) {
            if (m->singles[i].file != file || x->files[file].withdrawn) continue;
            actor = _strdup(m->singles[i].actor);
            break;
        }
    }
    InterlockedDecrement(&g_readers);
    return actor;
}

int sh_modserve_spawn_pins(void (*fn)(void *context, const char *salt, const char *slot), void *context)
{
    ms_index *x;
    const ms_reg_memo *m;
    int i, n = 0;
    AcquireSRWLockShared(&g_build_lock);
    __try {
        x = g_index;
        m = x ? x->reg_cur : NULL;
        for (i = 0; m && i < m->npins; ++i) {
            if (fn) fn(context, m->pin_salt[i], m->pin_slot[i]);
            n++;
        }
    } __finally {
        ReleaseSRWLockShared(&g_build_lock);
    }
    return n;
}

/* With the scope lock held, capture just what the registry generator
 * needs for this listing. A memo hit needs no copy of rules or choices. */
static int ms_registry_select(ms_index *x, int play, ms_registry_inputs *in, ms_reg_memo **found)
{
    ms_bundle **set;
    int n = 0, i;
    /* The pickers grow in the editor only: in Play (the editor's, or a launched map) no undeclared mod serves, so
     * a list naming its encounters would name decls nothing serves; the game's lists serve there. */
    int grow = (x->has_spawn_choices || x->ngrown > 0 || x->ngrown_weapons > 0 || x->has_weapon_decls) && !play;
    uint64_t sig = (1469598103934665603ull ^ x->refusal_revision) * 1099511628211ull ^ (uint64_t)grow;
    if (x->refusals) sig ^= 2;
    in->set = set = (ms_bundle **)malloc(sizeof(ms_bundle *) * (size_t)(x->nbundles ? x->nbundles : 1));
    if (!set) return 0;
    for (i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        if (!b->admitted || !b->reg_relevant || b->inert) continue;
        if (b->rank < 0 && !(grow && !b->place && (b->has_weapon_decls || b->has_spawn_choices))) continue;
        set[n++] = b;   /* every serving bundle, plus installed picker contributions in the editor */
    }
    qsort(set, (size_t)n, sizeof *set, ms_reg_order);
    for (i = 0; i < n; ++i) {
        const char *h = set[i]->hash;
        int fi;
        for (; *h; ++h) sig = (sig ^ (unsigned char)*h) * 1099511628211ull;
        sig = (sig ^ (uint64_t)(set[i]->rank >= 0 ? 'D' : 'E')) * 1099511628211ull;
        sig = (sig ^ '|') * 1099511628211ull;
        /* Preview texture changes never change the registry. */
        for (fi = set[i]->first_file; fi < set[i]->first_file + set[i]->file_count && fi < x->nfiles; ++fi)
            if (x->files[fi].view_off && x->files[fi].view_off != 3)
                sig = (sig ^ (uint64_t)(fi + 1)) * 1099511628211ull;
    }
    for (i = 0; i < g_scope_nchoice; ++i) {
        const char *p;
        for (p = g_scope_choice[i].slot; *p; ++p) sig = (sig ^ (unsigned char)*p) * 1099511628211ull;
        sig = (sig ^ '=') * 1099511628211ull;
        for (p = g_scope_choice[i].key; *p; ++p) sig = (sig ^ (unsigned char)*p) * 1099511628211ull;
        sig = (sig ^ ';') * 1099511628211ull;
    }
    /* Whole-map selections change the set of active edits. */
    for (i = 0; i < g_scope_nrules; ++i) {
        const char *p;
        for (p = g_scope_rules[i].salt; *p; ++p) sig = (sig ^ (unsigned char)*p) * 1099511628211ull;
        sig = (sig ^ ':') * 1099511628211ull;
        for (p = g_scope_rules[i].rules; *p; ++p) sig = (sig ^ (unsigned char)*p) * 1099511628211ull;
        sig = (sig ^ '#') * 1099511628211ull;
    }
    if (!n && !grow) return 1;
    for (ms_reg_memo *m = x->reg_memo; m; m = m->next)
        if (m->sig == sig) { *found = m; return 1; }
    in->n = n;
    in->grow = grow;
    in->sig = sig;
    in->nchoices = g_scope_nchoice;
    if (n && !(in->rules = ms_alloc(x, (size_t)n * sizeof *in->rules))) return 0;
    for (i = 0; i < n; ++i) {
        const ms_bundle *b = set[i];
        if (b->rank >= 0 && !b->placeable && !b->place &&
            !(in->rules[i] = ms_strdup(x, ms_scope_rules_of(b->id)))) return 0;
    }
    if (in->nchoices && !(in->choices = ms_alloc(x, (size_t)in->nchoices * sizeof *in->choices))) return 0;
    for (i = 0; i < in->nchoices; ++i) {
        in->choices[i].slot = ms_strdup(x, g_scope_choice[i].slot);
        in->choices[i].key = ms_strdup(x, g_scope_choice[i].key);
        if (!in->choices[i].slot || !in->choices[i].key) return 0;
    }
    return 1;
}

/* A worker may already have built the memo. Only the live scope pass
 * extends the engine enum or selects a memo to serve. */
static int ms_registry_compute(ms_index *x, int on, int play)
{
    ms_reg_memo *m = NULL, *was = x->reg_cur;
    int i;
    if (!x->reg_count && !x->has_weapon_decls) return 0;
    if (on) {
        ms_registry_inputs in = {0};
        ms_spawn_type_members();
        if (ms_registry_select(x, play, &in, &m) && !m && (in.n || in.grow))
            m = ms_registry_generate(x, &in);
        free(in.set);
    }
    InterlockedExchangePointer((PVOID volatile *)&x->reg_cur, m);
    /* What serves from now on, said when it changes: the lines of the mods the listing declares, never a memo made
     * for another map's listing. */
    if (m != was) {
        if (!m && was) ms_log("registry: no declared mod edits a game file now; the game's own files serve");
        for (i = 0; m && i < m->nlines; ++i) ms_log("registry: serving for the declared mods: %s", m->lines[i]);
    }
    return !ms_reg_same(x, was, m);
}

/* The text registry file `file` serves for the listing, or NULL. */
static ms_body *ms_reg_body(const ms_index *x, int file)
{
    const ms_reg_memo *m = (const ms_reg_memo *)InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL);
    int k = file - x->reg_first;
    return m && k >= 0 && k < x->reg_count ? m->body[k] : NULL;
}

#include "editor_layout.inc"

/* An encounter or score decl served with the assigned spawn-type bits, or NULL. */
static ms_body *ms_reg_rewrite(const ms_index *x, int file)
{
    const ms_reg_memo *m = (const ms_reg_memo *)InterlockedCompareExchangePointer((PVOID volatile *)&x->reg_cur, NULL, NULL);
    int i;
    for (i = 0; m && i < m->nrw; ++i) if (m->rw_file[i] == file) return m->rw_body[i];
    return NULL;
}

/* A local row and its stand-in supplement are the only two declared builds of the same salt.
 * Pick the real file until the game refuses it, then use the supplement for that path. */
static int ms_local_or_standin(const ms_index *x, int first, int second)
{
    const ms_file *a = &x->files[first], *b = &x->files[second];
    const ms_bundle *ab = &x->bundles[a->bundle], *bb = &x->bundles[b->bundle];
    if (ab->rank < 0 || bb->rank < 0 || (ab->place == NULL) == (bb->place == NULL) ||
        strcmp(ab->id, bb->id)) return -1;
    int local = ab->place ? second : first;
    if (x->files[local].withdrawn != 1) return local;
    return ab->place ? first : second;
}

/* Assign bundle ranks and views, without looking up or composing any files. */
static int ms_scope_bundles(ms_index *x, int on, int open, int play)
{
    int i, k, next = 0, changed = 0;
    for (i = 0; i < x->nbundles; ++i) x->bundles[i].inert = 0;
    /* The declared bundles, by hash, in row order (ms_bundle_by_hash picks the root's folder, else the
     * composition); a later row naming another build of a salt already declared is not one. */
    {
        LONG *rank = (LONG *)malloc(sizeof(LONG) * ((size_t)x->nbundles + 1));
        if (!rank) return -1;
        for (i = 0; i < x->nbundles; ++i) rank[i] = -1;
        for (k = 0; k < g_scope_n; ++k) {
            int b = ms_bundle_by_hash(x, g_scope_hashes[k], 1), dup = 0;
            if (b < 0 || rank[b] >= 0) continue;
            for (i = 0; i < x->nbundles && !dup; ++i)
                dup = rank[i] >= 0 && !strcmp(x->bundles[i].id, x->bundles[b].id) &&
                      /* the stand-ins of the names a local folder lacks join that folder's build */
                      !(ms_standin_supplement(x, b) && !x->bundles[i].place);
            if (!dup) rank[b] = next++;
        }
        for (i = 0; i < x->nbundles; ++i) {
            ms_bundle *b = &x->bundles[i];
            LONG sv, roff, was_sv, was_r, was_rank;
            int inert = 0, overlay = 0;
            if (!b->admitted) continue;
            for (k = 0; k < x->nbundles && !inert; ++k)
                if (k != i && rank[k] >= 0 && rank[i] < 0 && !strcmp(x->bundles[k].id, b->id)) {
                    inert = 1;
                    /* Local Toybox entries also need the stock files their units did not bring.
                     * The declared composition still wins on every request it carries. */
                    overlay = !play && b->root_build && x->bundles[k].place &&
                              !strcmp(x->bundles[k].place, SH_MODSERVE_CONTENT);
                }
            if (!on || rank[i] >= 0) sv = MS_SV_ALL;
            else if (overlay) sv = (ms_scope_always(b) ? MS_SV_EDITOR : 0) | MS_SV_NEW;
            else if (inert) sv = 0;
            else if (!play && open && ms_prefab_build(b)) sv = MS_SV_NEW;
            else if (play || !b->root_build) sv = ms_scope_always(b) ? MS_SV_EDITOR : 0;
            else sv = (ms_scope_always(b) ? MS_SV_EDITOR : 0) | MS_SV_NEW | MS_SV_RESTORE;
            /* Only a declared bundle's requirements apply: an undeclared mod's Toybox rows register without
             * them, and once a placement declares the mod they apply and what was read without them is read
             * again (ms_stale). Placeables carry all requirements automatically. */
            roff = on && rank[i] < 0;
            {
                LONG rmoff = on && open && g_scope_rules_set && rank[i] >= 0 && !b->place && !b->placeable &&
                             !sh_dt_rules_has(ms_scope_rules_of(b->id), "map");
                LONG was_rm = InterlockedExchange(&b->req_rules_off, rmoff);
                if (was_rm != rmoff) changed++;
            }
            b->inert = inert;
            was_sv = InterlockedExchange(&b->sv, sv);
            was_rank = InterlockedExchange(&b->rank, on ? rank[i] : -1);
            (void)InterlockedExchange(&b->shadows_off, (sv & (MS_SV_SHADOW | MS_SV_EDITOR)) ? 0 : 1);
            was_r = InterlockedExchange(&b->req_off, roff);
            if (was_sv != sv || was_r != roff || was_rank != (on ? rank[i] : -1)) changed++;
        }
        free(rank);
    }
    /* A local row's Play view: what its closure does not reach leaves the listing while the map is played. */
    if (ms_views_apply(x, on && play)) changed++;
    return changed;
}

/* Capture the current inputs under the scope lock, then read and compose
 * registry payloads without it. The normal pass rechecks the key at commit.
 * If the map changed in the meantime it selects the new set as usual. */
static void ms_prepare_registries(ms_index *x)
{
    ms_registry_inputs in = {0};
    ms_reg_memo *found = NULL;
    int generate = 0;
    if (!x->reg_count && !x->has_weapon_decls) return;
    AcquireSRWLockShared(&g_scope_lock);
    __try {
        int open = g_scope_open != 0, play = open && g_scope_play;
        if (g_scope_on && ms_scope_bundles(x, 1, open, play) >= 0)
            generate = ms_registry_select(x, play, &in, &found) && !found && (in.n || in.grow);
    } __finally { ReleaseSRWLockShared(&g_scope_lock); }
    __try {
        if (generate) (void)ms_registry_generate(x, &in);
    } __finally { free(in.set); }
}

/* Set every admitted bundle's serve flags from the listing and the mode, then choose the file serving each
 * path (caller holds g_scope_lock and the build lock). Declared bundles serve everything they carry; a build
 * of a salt the map declares at another hash is inert. An undeclared bundle serves its names (root build only)
 * and surfaces for the Toybox, never its shadows, with no map open or in the editor, and nothing in Play. With
 * `mark`, a path whose served bytes changed is marked pending as at a rescan. Returns the bundles changed. */
int ms_scope_compute(ms_index *x, int mark)
{
    int i, k, changed = 0, marked = 0, on = InterlockedCompareExchange(&g_scope_on, 0, 0) != 0;
    int open = InterlockedCompareExchange(&g_scope_open, 0, 0) != 0;
    int play = open && InterlockedCompareExchange(&g_scope_play, 0, 0) != 0, av_built = 0;
    ms_avail av = { NULL, 0 };
    if (!x) return 0;
    changed = ms_scope_bundles(x, on, open, play);
    if (changed < 0) return 0;
    x->scope_revision++;
    /* Requirement conflicts among the bundles whose requirements apply: the mods the map chose for a cvar, then
     * the open map's rows in row order (ms_req_conflicts). */
    for (i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        LONG chosen = 0;
        for (k = 0; b->rank >= 0 && !chosen && k < b->req_ncvars; ++k) {
            const char *key;
            if (!ms_req_cvar_active(b, k)) continue;
            key = ms_scope_choice_key(SH_MR_SLOT_CVAR, b->req_cvars[k].name);
            chosen = key && b->id && !_stricmp(key, b->id);
        }
        (void)InterlockedExchange(&b->req_chosen, chosen);
    }
    if (ms_req_conflicts(x)) changed++;
    /* Registries from the bundles that serve (ms_registry_compute). */
    if (ms_registry_compute(x, on, play)) changed++;
    /* The per-path arrays are sized once to the most providers any path has. */
    int pmax = 64, s_cand[64], s_d[64], s_unres[64], s_share[64], s_order[64];
    long s_ok[64], s_ook[64];
    int *h_cand = s_cand, *h_d = s_d, *h_unres = s_unres, *h_share = s_share, *h_order = s_order;
    long *h_ok = s_ok, *h_ook = s_ook;
    for (i = 0; i < x->nfiles; ++i) if (x->files[i].alt_count + 1 > pmax) pmax = x->files[i].alt_count + 1;
    if (pmax > 64) {
        int *ints = (int *)malloc(sizeof(int) * 5 * (size_t)pmax);
        long *longs = ints ? (long *)malloc(sizeof(long) * 2 * (size_t)pmax) : NULL;
        if (!ints || !longs) {
            free(ints);
            pmax = 64;
            ms_log("scope: out of memory; a path with more than 64 providers is decided among its first 64");
        } else {
            h_cand = ints; h_d = ints + pmax; h_unres = ints + 2 * pmax; h_share = ints + 3 * pmax; h_order = ints + 4 * pmax;
            h_ok = longs; h_ook = longs + pmax;
        }
    }
    /* Each path: the file that serves it. */
    for (i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        int *cand = h_cand, nc = 0, *d = h_d, nd = 0, best = -1, why = MS_WHY_NONE, q, declared = 0;
        long *ok = h_ok;   /* per candidate: its row (declared), past every row (editor-time bundles), or -1 */
        LONG was;
        ms_body *body = NULL, *was_body;
        if (!f->served || !x->bundles[f->bundle].admitted) continue;
        cand[nc++] = i;
        for (k = 0; k < f->alt_count && nc < pmax; ++k) cand[nc++] = x->alts[f->alt_first + k];
        if (!on) best = i, why = MS_WHY_ONE;
        else {
            /* The providers that serve for the listing: the declared ones,
             * and editor-time bundles (they compose with the others after
             * every row). */
            for (k = 0; k < nc; ++k) {
                const ms_bundle *cb = &x->bundles[x->files[cand[k]].bundle];
                ok[k] = -1;
                if (!ms_sv_allows(x, cand[k])) continue;
                if (cb->rank >= 0) {
                    for (q = 0; q < nd; ++q) {
                        int pick = ms_local_or_standin(x, d[q], cand[k]);
                        if (pick < 0) continue;
                        d[q] = pick;
                        ok[q] = x->bundles[x->files[pick].bundle].rank;
                        break;
                    }
                    if (q < nd) continue;
                    ok[k] = cb->rank;
                    declared++;
                }
                else if (ms_scope_always(cb)) ok[k] = 1000000L + k;
                else continue;
                d[nd] = cand[k];
                ok[nd] = ok[k];
                nd++;
            }
            if (nd == 1) best = d[0], why = declared ? MS_WHY_ONE : MS_WHY_ALWAYS;
            else if (nd > 1 && !declared) {
                /* Only editor-time bundles: the static order and composition. */
                best = d[0];
                why = MS_WHY_ALWAYS;
                for (k = 1; k < nd; ++k) if (!ms_pick_same(x, d[0], NULL, d[k], NULL)) break;
                if (k < nd) {
                    body = ms_scope_compose(x, i, d, nd);
                    if (body) why = MS_WHY_COMPOSED;
                }
            } else if (nd > 1) {
                int same = 1, *unres = h_unres, *share = h_share, tie_un = 1, tie_sh = 1, bk = 0;
                for (k = 1; k < nd && same; ++k)
                    same = ms_pick_same(x, d[0], NULL, d[k], NULL);
                if (same) {
                    for (k = 1; k < nd; ++k) if (ok[k] < ok[bk]) bk = k;
                    best = d[bk], why = MS_WHY_SAME;
                } else {
                    if (!av_built) av_built = ms_avail_declared(x, &av);
                    for (k = 0; k < nd; ++k) {
                        unres[k] = av_built ? ms_unresolved(x, &av, &x->files[d[k]]) : 0;
                        share[k] = 0;
                        for (q = 0; q < nd; ++q) share[k] += ms_pick_same(x, d[k], NULL, d[q], NULL);
                    }
                    for (k = 1; k < nd; ++k) {
                        if (unres[k] != unres[bk]) { if (unres[k] < unres[bk]) bk = k; continue; }
                        if (share[k] != share[bk]) { if (share[k] > share[bk]) bk = k; continue; }
                        if (ok[k] < ok[bk]) bk = k;
                    }
                    for (k = 0; k < nd; ++k) {
                        if (unres[k] != unres[bk]) tie_un = 0;
                        if (share[k] != share[bk]) tie_sh = 0;
                    }
                    best = d[bk];
                    why = !tie_un ? MS_WHY_NEEDS : !tie_sh ? MS_WHY_SHARE : MS_WHY_ROWS;
                    {
                        /* the map's own choice between the mods that replace this file decides before any of that */
                        const char *chosen = ms_scope_choice_key(SH_MR_SLOT_BINARY, f->request);
                        for (k = 0; chosen && k < nd; ++k)
                            if (ok[k] < 1000000L && !_stricmp(x->bundles[x->files[d[k]].bundle].id, chosen)) {
                                bk = k;
                                best = d[k];
                                why = MS_WHY_CHOSEN;
                                break;
                            }
                    }
                    /* Lists and bags of the declared providers' texts compose
                     * (never two builds of one salt: only one is declared). */
                    {
                        int *order = h_order, no = 0;
                        long *ook = h_ook;
                        order[no] = best; ook[no++] = ok[bk];
                        for (k = 0; k < nd; ++k) if (d[k] != best) { order[no] = d[k]; ook[no++] = ok[k]; }
                        for (k = 1; k < no; ++k)   /* the rest in row order */
                            for (q = k; q > 1 && ook[q] < ook[q - 1]; --q) {
                                int t = order[q]; long tk = ook[q];
                                order[q] = order[q - 1]; ook[q] = ook[q - 1];
                                order[q - 1] = t; ook[q - 1] = tk;
                            }
                        body = ms_scope_compose(x, i, order, no);
                        if (body) why = MS_WHY_COMPOSED;
                    }
                }
            } else {
                if (!play && nc > 1 && g_prefab_count)
                    for (k = 0; k < nc && best < 0; ++k)
                        if (ms_sv_allows(x, cand[k]) && ms_prefab_build(&x->bundles[x->files[cand[k]].bundle]))
                            best = cand[k];
                for (k = 0; k < nc && best < 0; ++k) if (ms_sv_allows(x, cand[k])) best = cand[k];
                if (best >= 0)
                    why = ms_scope_always(&x->bundles[x->files[best].bundle]) ? MS_WHY_ALWAYS :
                          x->files[best].is_restore ? MS_WHY_SURFACE : MS_WHY_EDITOR;
            }
        }
        /* A registry's path: the text generated for the listing, else the
         * game's; any other pick: a decl served with the spawn-type bits the
         * conductor assigned. */
        if (on && f->registry_of) {
            body = ms_reg_body(x, f->registry_of - 1);
            best = body ? f->registry_of - 1 : -1;
            why = body ? MS_WHY_REGISTRY : MS_WHY_NONE;
        } else if (on && best >= 0 && !body && x->reg_cur) {
            ms_body *rw = ms_reg_rewrite(x, best);
            if (rw) body = rw;
        }
        if (f->layout) {
            f->layout->source = best;
            f->layout->source_body = body;
            f->scope_why = why;
            continue;
        }
        was = InterlockedCompareExchange(&f->scope_alt, 0, 0);
        was_body = was >= 0 && was < x->nfiles ?
            (ms_body *)InterlockedCompareExchangePointer((PVOID volatile *)&x->files[was].scope_body, NULL, NULL) : NULL;
        /* The same immutable pick was already published and recorded.
         * Keep its existing refresh marks and avoid rewriting live slots. */
        if (mark && was == best && was_body == body &&
            (best < 0 || (f->scope_last == best && f->scope_last_body == body))) {
            f->scope_why = why;
            continue;
        }
        /* The text first, then the pick, then clear the replaced pick: a reader sees the new pick with its own text
         * and never observes the old pick after its composed text was cleared. */
        if (best >= 0) (void)InterlockedExchangePointer((PVOID volatile *)&x->files[best].scope_body, body);
        (void)InterlockedExchange(&f->scope_alt, best);
        if (was >= 0 && was < x->nfiles && was != best)
            (void)InterlockedExchangePointer((PVOID volatile *)&x->files[was].scope_body, NULL);
        if (mark && was != best && was >= 0 && was < x->nfiles && f->is_sedef &&
            x->bundles[x->files[was].bundle].place)
            InterlockedExchange(&g_retired_rows, 1);
        if (mark && was != best && f->ptype && !_stricmp(f->ptype, "skeleton"))
            InterlockedIncrement(&g_skeleton_revision);
        f->scope_why = why;
        if (!mark) {
            if (best >= 0) { (void)InterlockedExchange(&f->scope_last, best); f->scope_last_body = body; }
            continue;
        }
        if (!ms_kind(f) || !f->ptype || !f->pname || f->is_restore) {
            if (best >= 0) { (void)InterlockedExchange(&f->scope_last, best); f->scope_last_body = body; }
            continue;
        }
        if (f->is_shadow) {
            if (ms_pick_same(x, (int)was, was_body, best, body)) continue;
        } else {
            /* A name: withdrawn, the engine keeps what it parsed; served again, it is read again only when
             * other bytes than the last served ones serve it (another build of its salt or rewritten text). */
            LONG last = InterlockedCompareExchange(&f->scope_last, 0, 0);
            const ms_body *last_body = f->scope_last_body;
            if (best < 0) continue;
            (void)InterlockedExchange(&f->scope_last, best);
            f->scope_last_body = body;
            if (last < 0 || ms_pick_same(x, (int)last, last_body, best, body)) continue;
        }
        if (best >= 0) { (void)InterlockedExchange(&f->scope_last, best); f->scope_last_body = body; }
        InterlockedExchange(&f->refresh_gen, 0);
        InterlockedExchange(&f->refresh, 1);
        marked++;
    }
    if (h_cand != s_cand) { free(h_cand); free(h_ok); }
    /* A registry path no bundle carries: its synthetic file is the key. */
    for (i = x->reg_first; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        ms_body *body, *was_body;
        LONG was;
        int best;
        if (!f->registry_keyed) continue;
        body = on && f->registry ? ms_reg_body(x, i) : NULL;
        best = body ? i : -1;
        if (f->layout) {
            f->layout->source = best;
            f->layout->source_body = body;
            continue;
        }
        was = InterlockedCompareExchange(&f->scope_alt, 0, 0);
        was_body = was >= 0 ? (ms_body *)InterlockedCompareExchangePointer((PVOID volatile *)&f->scope_body, NULL, NULL) : NULL;
        if (best >= 0) (void)InterlockedExchangePointer((PVOID volatile *)&f->scope_body, body);
        (void)InterlockedExchange(&f->scope_alt, best);
        if (best < 0 && was >= 0) (void)InterlockedExchangePointer((PVOID volatile *)&f->scope_body, NULL);
        f->scope_why = body ? MS_WHY_REGISTRY : MS_WHY_NONE;
        if (best >= 0) { (void)InterlockedExchange(&f->scope_last, best); f->scope_last_body = body; }
        if (!mark || ms_pick_same(x, (int)was, was_body, best, body)) continue;
        InterlockedExchange(&f->refresh_gen, 0);
        InterlockedExchange(&f->refresh, 1);
        marked++;
    }
    for (i = 0; i < x->nlayouts; i++) marked += ml_select_row(x, &x->layouts[i], on, play, mark);
    if (av_built) free(av.keys);
    if (marked) InterlockedExchange(&x->expanded, 0);
    /* A new selection can break or restore a dependency. Recompose any affected registry entries. */
    if (ms_update_refusals(x)) changed += ms_scope_compute(x, mark);
    return changed;
}

int sh_modserve_editor_preferences_changed(void)
{
    int changed = 0;
    AcquireSRWLockExclusive(&g_build_lock);
    AcquireSRWLockExclusive(&g_scope_lock);
    __try {
        ms_index *x = g_index;
        for (int i = 0; x && i < x->nlayouts; i++) {
            ms_layout_row *row = &x->layouts[i];
            if (!row->nsheets) continue;
            uint64_t key = sh_editor_sheets_preferences_key(row->sheets, row->nsheets);
            if (key == row->preferences) continue;
            row->preferences = key;
            changed += ml_select_row(x, row, g_scope_on != 0, g_scope_open && g_scope_play, 1);
        }
        if (changed) {
            if (x->diff.changed_rows < changed) x->diff.changed_rows = changed;
            InterlockedExchange(&x->expanded, 0);
        }
    } __finally {
        ReleaseSRWLockExclusive(&g_scope_lock);
        ReleaseSRWLockExclusive(&g_build_lock);
    }
    return changed;
}

/* Once per bundle and hash: an editor-time bundle. */
static void ms_scope_log(const ms_index *x, const ms_index *old)
{
    int i;
    for (i = 0; i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        int o;
        if (!b->admitted || !b->scope_editor) continue;
        o = old ? ms_bundle_describe(old, b->hash, 1) : -1;
        if (o >= 0) continue;
        ms_log("scope: %s shadows editor-time content (%s); its editor tweaks serve in every map this editor "
               "opens, the rest only in maps that declare it", ms_label(b), b->scope_editor);
    }
}

void sh_modserve_scope_enable(int on)
{
    ms_index *x;
    if (InterlockedExchange(&g_scope_on, on ? 1 : 0) != !!on) InterlockedIncrement(&g_skeleton_revision);
    AcquireSRWLockExclusive(&g_build_lock);
    x = (ms_index *)g_index;
    AcquireSRWLockShared(&g_scope_lock);
    __try {
        (void)ms_scope_compute(x, 1);
    } __finally {
        ReleaseSRWLockShared(&g_scope_lock);
        ReleaseSRWLockExclusive(&g_build_lock);
    }
}

int sh_modserve_scope_enabled(void) { return InterlockedCompareExchange(&g_scope_on, 0, 0) != 0; }
int sh_modserve_scope_map_open(void) { return InterlockedCompareExchange(&g_scope_open, 0, 0) != 0; }

/* Caller holds g_scope_lock exclusively. */
static void ms_scope_add_hash(const char *hash)
{
    char lower[SH_MODSERVE_HASH_HEX + 1];
    int i;
    if (!hash || strlen(hash) != SH_MODSERVE_HASH_HEX) return;
    strcpy_s(lower, sizeof lower, hash);
    if (!ms_valid_hash(lower)) return;
    for (i = 0; i < g_scope_n; ++i) if (!strcmp(g_scope_hashes[i], lower)) return;
    if (!ms_grow((void **)&g_scope_hashes, &g_scope_cap, g_scope_n + 1, sizeof *g_scope_hashes)) return;
    strcpy_s(g_scope_hashes[g_scope_n++], SH_MODSERVE_HASH_HEX + 1, lower);
}

int sh_modserve_scope_hashes(char (*out)[SH_MODSERVE_HASH_HEX + 1], int cap)
{
    int i, n;
    AcquireSRWLockShared(&g_scope_lock);
    n = g_scope_n;
    for (i = 0; out && i < n && i < cap; ++i) strcpy_s(out[i], SH_MODSERVE_HASH_HEX + 1, g_scope_hashes[i]);
    ReleaseSRWLockShared(&g_scope_lock);
    return n;
}

/* A prefab's own named files can populate its editor rows before its first object is committed. */
int sh_modserve_prefab_pending(void) { return InterlockedCompareExchange(&g_prefab_count, 0, 0) > 0; }

int sh_modserve_prefab_files(const char (*hashes)[SH_MODSERVE_HASH_HEX + 1], int count)
{
    char (*copy)[SH_MODSERVE_HASH_HEX + 1] = NULL;
    if (count < 0 || (count && !hashes)) return -1;
    if (!count && !sh_modserve_prefab_pending()) return 0;
    if (count) {
        copy = malloc((size_t)count * sizeof *copy);
        if (!copy) return -1;
        memcpy(copy, hashes, (size_t)count * sizeof *copy);
    }
    AcquireSRWLockExclusive(&g_build_lock);
    AcquireSRWLockExclusive(&g_scope_lock);
    __try {
        free(g_prefab_hashes);
        g_prefab_hashes = copy;
        InterlockedExchange(&g_prefab_count, count);
        (void)ms_scope_compute((ms_index *)g_index, 1);
    } __finally {
        ReleaseSRWLockExclusive(&g_scope_lock);
        ReleaseSRWLockExclusive(&g_build_lock);
    }
    return 1;
}

/* The listing Place in map replaced with the paste's (apply_engine.c ae_prepare_paste_content), kept until the
 * placement lands or is cancelled; a count of -1 says none is kept. Guarded by g_scope_lock. */
static char (*g_prefab_kept)[SH_MODSERVE_HASH_HEX + 1];
static int g_prefab_kept_n = -1;

/* Caller holds g_scope_lock exclusively. */
static void ms_prefab_kept_drop(void)
{
    free(g_prefab_kept);
    g_prefab_kept = NULL;
    g_prefab_kept_n = -1;
}

int sh_modserve_scope_prefab_keep(void)
{
    char (*copy)[SH_MODSERVE_HASH_HEX + 1] = NULL;
    int kept = 0;
    AcquireSRWLockExclusive(&g_scope_lock);
    if (g_prefab_kept_n < 0) {                  /* a second paste before the first ends: the first one's is the map's */
        if (g_scope_n && !(copy = malloc((size_t)g_scope_n * sizeof *copy))) kept = -1;
        else {
            if (g_scope_n) memcpy(copy, g_scope_hashes, (size_t)g_scope_n * sizeof *copy);
            g_prefab_kept = copy;
            g_prefab_kept_n = g_scope_n;
            kept = 1;
        }
    }
    ReleaseSRWLockExclusive(&g_scope_lock);
    return kept;
}

int sh_modserve_scope_prefab_restore(int apply)
{
    char (*kept)[SH_MODSERVE_HASH_HEX + 1];
    const char **list = NULL;
    int i, n, open;
    AcquireSRWLockExclusive(&g_scope_lock);
    kept = g_prefab_kept;
    n = g_prefab_kept_n;
    g_prefab_kept = NULL;
    g_prefab_kept_n = -1;
    ReleaseSRWLockExclusive(&g_scope_lock);
    if (n < 0) return 0;
    open = sh_modserve_scope_map_open();
    if (apply && open && n && !(list = (const char **)malloc((size_t)n * sizeof *list))) { free(kept); return -1; }
    if (apply && open) {
        for (i = 0; i < n; ++i) list[i] = kept[i];
        (void)sh_modserve_scope_set(list, n, 1);
    }
    free((void *)list);
    free(kept);
    return 1;
}

int sh_modserve_scope_set(const char *const *hashes, int nhashes, int map_open)
{
    ms_index *x;
    int i, changed;
    AcquireSRWLockExclusive(&g_build_lock);
    x = (ms_index *)g_index;
    AcquireSRWLockExclusive(&g_scope_lock);
    __try {
        if (!map_open) ms_prefab_kept_drop();       /* the map it was the listing of is closed */
        g_scope_n = 0;
        for (i = 0; hashes && i < nhashes; ++i) ms_scope_add_hash(hashes[i]);
        InterlockedExchange(&g_scope_open, map_open ? 1 : 0);
        if (!map_open) InterlockedExchange(&g_scope_play, 0);
        if (!map_open) { ms_scope_choices_clear(); ms_scope_rules_clear(); }   /* choices and rules belong to the open map */
        changed = ms_scope_compute(x, 1);
    } __finally {
        ReleaseSRWLockExclusive(&g_scope_lock);
        ReleaseSRWLockExclusive(&g_build_lock);
    }
    return changed;
}

int sh_modserve_scope_set_choices(const char *const *slots, const char *const *keys, int n, int recompute)
{
    ms_index *x;
    int i, changed = 0;
    AcquireSRWLockExclusive(&g_build_lock);
    x = (ms_index *)g_index;
    AcquireSRWLockExclusive(&g_scope_lock);
    __try {
        ms_scope_choices_clear();                              /* counts the change */
        if (n > 0 && (g_scope_choice = (ms_scope_choice *)calloc((size_t)n, sizeof *g_scope_choice)) != NULL)
            for (i = 0; slots && keys && i < n; ++i) {
                ms_scope_choice *c = &g_scope_choice[g_scope_nchoice];
                if (!slots[i] || !keys[i] || !slots[i][0] || !keys[i][0]) continue;
                c->slot = _strdup(slots[i]);
                c->key = _strdup(keys[i]);
                if (!c->slot || !c->key) { free(c->slot); free(c->key); c->slot = c->key = NULL; continue; }
                g_scope_nchoice++;
            }
        if (recompute && x) changed = ms_scope_compute(x, 1);
    } __finally {
        ReleaseSRWLockExclusive(&g_scope_lock);
        ReleaseSRWLockExclusive(&g_build_lock);
    }
    return changed;
}

int sh_modserve_registry_report(sh_modserve_line_fn fn, void *context)
{
    const ms_index *x;
    const ms_reg_memo *m;
    int i, n = 0;
    if (!fn) return 0;
    sh_modserve_read_begin();
    x = g_index;
    AcquireSRWLockShared(&g_scope_lock);
    __try {
        m = x ? (const ms_reg_memo *)x->reg_cur : NULL;
        if (!x || !x->reg_count) fn(context, "registries: no index");
        else {
            for (i = 0; i < x->reg_count; ++i) {
                const ms_file *f = &x->files[x->reg_first + i];
                const ms_body *b = m ? m->body[i] : NULL;
                if (b)
                    ms_say(fn, context, "registry %s: generated, %zu bytes%s", f->request, b->len,
                           f->registry_keyed ? "" : " (a bundle still carries this file; the generated text serves)");
                else
                    ms_say(fn, context, "registry %s: the game's own file", f->request);
                n++;
            }
            for (i = 0; m && i < m->nlines; ++i) {
                ms_say(fn, context, "registry: %s", m->lines[i]);
                n++;
            }
            {
                int k;
                for (k = 0; k < x->nfiles; ++k) {
                    const ms_file *f = &x->files[k];
                    const ms_bundle *b;
                    if (!f->edit || !x->bundles[f->bundle].admitted) continue;
                    b = &x->bundles[f->bundle];
                    ms_say(fn, context, "registry edits %s: %s edits it; its copy is never "
                                "served, its edits apply in maps that declare it", f->request, ms_label(b));
                    n++;
                }
            }
            for (i = 0; i < g_scope_nchoice; ++i) {
                ms_say(fn, context, "registry choice: %s -> %s", g_scope_choice[i].slot,
                            g_scope_choice[i].key);
                n++;
            }
        }
    } __finally {
        ReleaseSRWLockShared(&g_scope_lock);
        sh_modserve_read_end();
    }
    return n;
}

int sh_modserve_scope_mode(int mode)
{
    ms_index *x;
    int changed = 0;
    LONG want = mode == SH_MODSERVE_MODE_PLAY ? 1 : 0;
    AcquireSRWLockExclusive(&g_build_lock);
    x = (ms_index *)g_index;
    AcquireSRWLockShared(&g_scope_lock);
    __try {
        if (InterlockedExchange(&g_scope_play, want) != want) changed = ms_scope_compute(x, 1);
    } __finally {
        ReleaseSRWLockShared(&g_scope_lock);
        ReleaseSRWLockExclusive(&g_build_lock);
    }
    return changed;
}

int sh_modserve_scope_mode_get(void)
{
    return InterlockedCompareExchange(&g_scope_play, 0, 0) ? SH_MODSERVE_MODE_PLAY : SH_MODSERVE_MODE_EDITOR;
}

int sh_modserve_level_hides(const char *name)
{
    const ms_index *x;
    const char *salt, *end;
    size_t n;
    int hidden = 0;
    if (!name || !*name) return 0;
    if (!InterlockedCompareExchange(&g_scope_on, 0, 0)) return 0;
    InterlockedIncrement(&g_readers);
    x = g_index;
    if (!_strnicmp(name, "mods/", 5)) {
        salt = name + 5;
        end = strchr(salt, '/');
        if (end && end != salt) {
            n = (size_t)(end - salt);
            for (int i = 0; x && i < x->nbundles; ++i) {
                const ms_bundle *b = &x->bundles[i];
                if (!b->admitted || !b->id || strlen(b->id) != n || _strnicmp(b->id, salt, n)) continue;
                if (InterlockedCompareExchange((volatile LONG *)&b->rank, 0, 0) >= 0) {
                    /* A declared mod may serve only a subset in Play. The editor's
                     * retained entityDef must have a provider in that subset before
                     * the level can template it and resolve its backing assets. */
                    int provider = ms_provider(x, "entityDef", name);
                    hidden = provider >= 0 &&
                             ((sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY &&
                               !x->files[provider].is_shadow && ms_scoped(x, provider) < 0) ||
                              ms_actor_unavailable(x, provider));
                    break;
                }
                hidden = 1;
            }
        }
    } else if (x) {
        /* A mod-added native-path entityDef (not shadowing a stock SnapMap decl) belongs only to the
         * bundle(s) that provide it; hide it when the current map's scope does not admit any provider
         * so out-of-scope native mods never build level templates during shell_map or vanilla loads. */
        int p = ms_provider(x, "entityDef", name);
        if (p >= 0 && !x->files[p].is_shadow && ms_scoped(x, p) < 0)
            hidden = 1;
    }
    InterlockedDecrement(&g_readers);
    return hidden;
}

int sh_modserve_scope_relevant(void)
{
    const ms_index *x;
    int any, res;
    if (!InterlockedCompareExchange(&g_scope_on, 0, 0)) return 0;
    sh_modserve_read_begin();
    x = g_index;
    AcquireSRWLockShared(&g_scope_lock);
    any = g_scope_n > 0;
    ReleaseSRWLockShared(&g_scope_lock);
    /* Every admitted bundle is scoped: a map serves only what it declares. */
    res = any || (x && x->admitted > 0);
    sh_modserve_read_end();
    return res;
}

int sh_modserve_bundle_edits_live(const char *bundle_hash)
{
    sh_modserve_scope_info si;
    if (!sh_modserve_scope_enabled()) return 1;
    if (!bundle_hash || !sh_modserve_bundle_scope(bundle_hash, &si)) return 0;
    return si.listed || si.scope == SH_MODSERVE_SCOPE_ALWAYS;
}

int sh_modserve_bundle_scope(const char *bundle_hash, sh_modserve_scope_info *out)
{
    const ms_index *x;
    const ms_bundle *b;
    int at, k;
    LONG sv;
    if (out) memset(out, 0, sizeof *out);
    sh_modserve_read_begin();
    x = g_index;
    if (!x || !bundle_hash || (at = ms_bundle_describe(x, bundle_hash, 1)) < 0) {
        sh_modserve_read_end();
        return 0;
    }
    b = &x->bundles[at];
    if (!out) {
        sh_modserve_read_end();
        return 1;
    }
    out->scope = ms_scope_always(b) ? SH_MODSERVE_SCOPE_ALWAYS : SH_MODSERVE_SCOPE_MAP;
    out->automatic = b->scope_editor != NULL;
    out->rank = (int)InterlockedCompareExchange((volatile LONG *)&b->rank, 0, 0);
    out->listed = out->rank >= 0;
    out->inert = InterlockedCompareExchange((volatile LONG *)&b->inert, 0, 0) != 0;
    out->map_open = sh_modserve_scope_map_open();
    out->play = out->map_open && sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_PLAY;
    out->newest = b->root_build;
    out->in_place = b->place != NULL;
    for (k = b->first_file; k < b->first_file + b->file_count; ++k) {
        const ms_file *f = &x->files[k];
        if (f->is_shadow && !f->is_restore && (f->served || f->alt_of >= 0)) out->shadows++;
        if (!f->is_shadow && !f->is_restore) out->names++;
        if (f->is_restore) out->surfaces++;
    }
    sv = InterlockedCompareExchange((volatile LONG *)&b->sv, 0, 0);
    out->shadows_live = (sv & (MS_SV_SHADOW | MS_SV_EDITOR)) != 0;
    out->names_live = (sv & MS_SV_NEW) != 0;
    out->surfaces_live = (sv & MS_SV_RESTORE) != 0;
    out->requirements = b->req_text && (b->req_ncvars || b->req_nact || b->req_ndeact);
    out->requirements_live = out->requirements && !b->req_lost_to &&
                             !InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0);
    out->editor_path = b->scope_editor;
    sh_modserve_read_end();
    return 1;
}

/* A mod in a report a player reads (sh_mods map, doctor): its name, never
 * its salt or a hash. */

/* 1 when the providers of winner `i`'s path carry more than one set of bytes. */
static int ms_path_differs(const ms_index *x, int i)
{
    const ms_file *f = &x->files[i];
    int k;
    for (k = 0; k < f->alt_count; ++k) {
        const ms_file *g = &x->files[x->alts[f->alt_first + k]];
        if (!f->blob || !g->blob || strcmp(f->blob, g->blob)) return 1;
    }
    return 0;
}

/* Per path several bundles provide with different bytes: which layer serves
 * it for the open map and why (at most 40 lines); paths several bundles carry
 * with the same bytes are counted. */
static int ms_layer_lines(const ms_index *x, sh_modserve_line_fn fn, void *context)
{
    int i, lines = 0, shown = 0, declared = 0, editor = 0, game = 0, multi = 0, same = 0;
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        int p, k, why;
        if (!f->served || !x->bundles[f->bundle].admitted) continue;
        p = ms_scoped(x, i);
        if (p < 0) game++;
        else if (x->bundles[x->files[p].bundle].rank >= 0) declared++;
        else editor++;
        if (!f->alt_count) continue;
        if (!ms_path_differs(x, i)) { same++; continue; }
        multi++;
        if (shown >= 40) continue;
        why = InterlockedCompareExchange((volatile LONG *)&f->scope_alt, 0, 0) == -1 ? MS_WHY_NONE : f->scope_why;
        if (!sh_modserve_scope_enabled()) why = -1;
        {
            ms_text others = { NULL, 0, 0, 0 }, merged = { NULL, 0, 0, 0 };
            size_t blen = 0;
            int composed = p >= 0 && ms_body_of(&x->files[p], &blen) != NULL;
            for (k = -1; k < f->alt_count; ++k) {
                int c = k < 0 ? i : x->alts[f->alt_first + k];
                const ms_bundle *cb = &x->bundles[x->files[c].bundle];
                const char *one = ms_label(cb);
                ms_text *into;
                if (c == p) continue;
                /* A composed text carries the entries of the other providers that serve for the listing. */
                into = composed && (why < 0 || ((cb->sv & ms_sv_class(&x->files[c])) && (cb->rank >= 0 || ms_scope_always(cb))))
                     ? &merged : &others;
                if (into->n) ms_text_put(into, ", ", 2);
                ms_text_put(into, one, strlen(one));
            }
            ms_text_put(&others, "", 1);
            ms_text_put(&merged, "", 1);
            {
                const char *ot = others.p && !others.oom ? others.p : "", *mt = merged.p && !merged.oom ? merged.p : "";
                if (p >= 0) {
                    const ms_bundle *b = &x->bundles[x->files[p].bundle];
                    const char *text = why < 0 ? "map scope is off" :
                                       composed && b->rank < 0 ? "editor-time content, composed with the other editor-time providers" :
                                       g_why_text[why];
                    if (b->rank >= 0)
                        ms_say(fn, context, "serving: %s: %s, declared (row %ld): %s%s%s%s%s", f->request, ms_label(b),
                               (long)b->rank + 1, text, mt[0] ? "; with the entries of: " : "", mt,
                               ot[0] ? "; not used: " : "", ot);
                    else
                        ms_say(fn, context, "serving: %s: %s: %s%s%s%s%s", f->request, ms_label(b), text,
                               mt[0] ? "; with the entries of: " : "", mt, ot[0] ? "; not used: " : "", ot);
                } else
                    ms_say(fn, context, "serving: %s: the game (%s); not used: %s", f->request, g_why_text[MS_WHY_NONE], ot);
            }
            free(others.p);
            free(merged.p);
        }
        lines++;
        shown++;
    }
    if (multi > shown) {
        ms_say(fn, context, "serving: %d more path(s) several mods provide with different bytes",
                    multi - shown);
        lines++;
    }
    if (same) {
        ms_say(fn, context, "serving: %d path(s) several mods carry with the same bytes; one copy "
                    "is used when any of them may be", same);
        lines++;
    }
    ms_say(fn, context, "serving: %d path(s) from mods the open map uses, %d from mods it does not use (Toybox names, "
                "surfaces, editor-time content), %d left to the game", declared, editor, game);
    return lines + 1;
}

int sh_modserve_scope_report(sh_modserve_line_fn fn, void *context)
{
    const ms_index *x;
    int i, k, lines = 0, on = sh_modserve_scope_enabled();
    if (!fn) return 0;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        sh_modserve_scope_info si;
        char what[160], *state;
        int builds = 0, first = 1;
        if (!b->admitted || !sh_modserve_bundle_scope(b->hash, &si)) continue;
        /* One row per build of a salt: a header once, before its first build. */
        for (k = 0; k < x->nbundles; ++k) {
            if (!x->bundles[k].admitted || strcmp(x->bundles[k].id, b->id)) continue;
            builds++;
            if (k < i) first = 0;
        }
        if (builds > 1 && first) {
            ms_say(fn, context, "scope: %s is installed %d times: your own copy and the content maps "
                        "carry. Each map uses its own.", ms_label(b), builds);
            lines++;
        }
        _snprintf_s(what, sizeof what, _TRUNCATE, " (%d name%s, %d shadow%s, %d surface%s%s)", si.names, si.names == 1 ? "" : "s",
                    si.shadows, si.shadows == 1 ? "" : "s", si.surfaces, si.surfaces == 1 ? "" : "s",
                    si.requirements ? ", requirements" : "");
        if (!on) state = _strdup("map scope is off: serves everything it carries");
        else if (si.listed) state = sh_textf("declared by the open map (row %d): serves everything it carries", si.rank + 1);
        else if (si.inert) state = _strdup("not used here: this map uses its own copy of this mod");
        else if (si.scope == SH_MODSERVE_SCOPE_ALWAYS)
            state = sh_textf("editor-time content (%s): its editor tweaks serve in every map; the rest only in maps that "
                             "declare it", si.editor_path ? si.editor_path : "");
        else if (si.play) state = _strdup("not declared by the map being played: serves nothing");
        else if (!si.newest)
            state = sh_textf("not declared%s: a map's content; it serves only for a map that uses it",
                             si.map_open ? " by the open map" : " (no map is open)");
        else
            state = sh_textf("not declared%s: its names serve for the Toybox and its surfaces serve; its shadows do not",
                             si.map_open ? " by the open map" : " (no map is open)");
        ms_say(fn, context, "scope: %s%s: %s%s", ms_label(b), what, state ? state : "(out of memory)",
                    si.requirements && !si.listed ? "; its requirements apply only in maps that use it" : "");
        free(state);
        lines++;
    }
    if (!on) { fn(context, "scope: map scope is off; every bundle serves in every map"); lines++; }
    if (x) lines += ms_layer_lines(x, fn, context);
    sh_modserve_read_end();
    return lines;
}

static void ms_view_copy_off(ms_view *v, const sh_modserve_view *from)
{
    strcpy_s(v->hash, sizeof v->hash, from->hash);
    ms_lower(v->hash);
    v->off = from->noff ? calloc(from->noff, sizeof *v->off) : NULL;
    for (size_t k = 0; v->off && k < from->noff; ++k) {
        const char *request = from->off[k];
        if (!request || (!from->play && !sh_mb_vt_member(request, NULL, NULL))) continue;
        if ((v->off[v->noff] = _strdup(request)) != NULL) ++v->noff;
    }
    if (v->noff > 1) qsort(v->off, v->noff, sizeof *v->off, ms_view_str_cmp);
}

int sh_modserve_vt_preview(const sh_modserve_view *view)
{
    ms_view *copy = view ? calloc(1, sizeof *copy) : NULL;
    if (copy) ms_view_copy_off(copy, view);
    AcquireSRWLockExclusive(&g_build_lock);
    AcquireSRWLockExclusive(&g_scope_lock);
    ms_view *old = g_vt_preview;
    g_vt_preview = copy;
    int changed = (old || copy) && ms_scope_compute((ms_index *)g_index, 1) > 0;
    ReleaseSRWLockExclusive(&g_scope_lock);
    ReleaseSRWLockExclusive(&g_build_lock);
    ms_views_free(old, 1);
    return changed;
}

int sh_modserve_vt_preview_only(const char *hash, const char *request)
{
    int shown = 0;
    AcquireSRWLockShared(&g_scope_lock);
    if (g_scope_on && !g_scope_play && g_vt_preview && !strcmp(hash, g_vt_preview->hash)) {
        int i;
        for (i = 0; i < g_scope_n && strcmp(hash, g_scope_hashes[i]); ++i) {}
        shown = i == g_scope_n || ms_view_withdraws(ms_view_of(hash), request);
    }
    ReleaseSRWLockShared(&g_scope_lock);
    return shown;
}

void sh_modserve_scope_views(const sh_modserve_view *views, int n)
{
    ms_view *copy = NULL, *old;
    int i, count = 0, was, plays = 0;
    size_t k;
    if (views && n > 0 && (copy = (ms_view *)calloc((size_t)n, sizeof *copy)) != NULL) {
        for (i = 0; i < n; ++i) {
            ms_view *v = &copy[count];
            if (!views[i].hash || strlen(views[i].hash) != SH_MODSERVE_HASH_HEX) continue;
            ms_view_copy_off(v, views + i);
            v->rule_off = views[i].nrule_off ? (char **)calloc(views[i].nrule_off, sizeof *v->rule_off) : NULL;
            for (k = 0; v->rule_off && k < views[i].nrule_off; ++k)
                if (views[i].rule_off[k] && (v->rule_off[v->nrule_off] = _strdup(views[i].rule_off[k])) != NULL) {
                    ms_lower(v->rule_off[v->nrule_off]);
                    v->nrule_off++;
                }
            if (v->nrule_off > 1) qsort(v->rule_off, v->nrule_off, sizeof *v->rule_off, ms_view_str_cmp);
            if (views[i].play) plays = 1;
            count++;
        }
    }
    AcquireSRWLockExclusive(&g_build_lock);
    AcquireSRWLockExclusive(&g_scope_lock);
    old = g_views;
    was = g_nviews;
    g_views = copy;
    g_nviews = count;
    ReleaseSRWLockExclusive(&g_scope_lock);
    ReleaseSRWLockExclusive(&g_build_lock);
    ms_views_free(old, was);
    if (plays) ms_misses_clear();   /* a Play begins */
}

int sh_modserve_closure_misses(const char *salt, sh_modserve_miss_fn fn, void *context)
{
    const ms_index *x;
    int i, seen = 0;
    InterlockedIncrement(&g_readers);
    x = g_index;
    AcquireSRWLockShared(&g_miss_lock);
    __try {
        for (i = 0; i < g_nmisses; ++i) {
            const ms_miss *m = &g_misses[i];
            sh_modserve_miss out;
            if (salt && _stricmp(salt, m->salt)) continue;
            if (ms_bundle_by_hash(x, m->hash, 0) < 0) continue;   /* that build is gone: the mod was built again */
            out.salt = m->salt;
            out.hash = m->hash;
            out.mod = m->mod;
            out.folder = m->folder;
            out.file = m->file;
            out.request = m->request;
            if (fn) fn(context, &out);
            seen++;
        }
    } __finally {
        ReleaseSRWLockShared(&g_miss_lock);
        InterlockedDecrement(&g_readers);
    }
    return seen;
}

char *sh_modserve_closure_fix(const char *file)
{
    const char *slash, *dot;
    if (!file) return NULL;
    slash = strrchr(file, '/');
    dot = strrchr(file, '.');
    if (dot && (!slash || dot > slash) && dot > file) return sh_textf("uses(\"%.*s\")", (int)(dot - file), file);
    return sh_textf("uses(\"%s\")", file);
}

void sh_modserve_set_miss_listener(void (*fn)(void)) { InterlockedExchangePointer(&g_miss_listener, (PVOID)fn); }

char *sh_modserve_root_dir(const char *hash)
{
    const ms_index *x;
    char *dir = NULL;
    int i;
    InterlockedIncrement(&g_readers);
    x = g_index;
    for (i = 0; x && hash && !dir && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->place && b->hash && b->dir && !_stricmp(b->hash, hash)) dir = _strdup(b->dir);
    }
    InterlockedDecrement(&g_readers);
    return dir;
}

void sh_modserve_set_scope_source(sh_modserve_scope_source_fn fn) { g_scope_source = fn; }

int sh_modserve_scope_source(int when)
{
    sh_modserve_scope_source_fn fn = g_scope_source;
    int moved = 0, r;
    /* The Play entry: from here undeclared bundles serve nothing. */
    if (when == SH_MODSERVE_AT_PLAY && sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_PLAY) {
        InterlockedExchange(&g_scope_play, 1);
        moved = 1;
    }
    r = fn ? fn(when) : 0;
    if (moved && r <= 0) {
        ms_index *x;
        AcquireSRWLockExclusive(&g_build_lock);
        x = (ms_index *)g_index;
        AcquireSRWLockShared(&g_scope_lock);
        __try { r = ms_scope_compute(x, 1); }
        __finally {
            ReleaseSRWLockShared(&g_scope_lock);
            ReleaseSRWLockExclusive(&g_build_lock);
        }
    }
    return r;
}

/* ------------------------------------------------------------------ per-build bank stems */

static int ms_ci_eq(const char *a, const char *b, size_t n)
{
    return _strnicmp(a, b, n) == 0;
}

char *sh_modserve_bank_rename_text(const char *text, size_t len, const char *stem, const char *renamed, size_t *out_len)
{
    size_t sn = stem ? strlen(stem) : 0, rn = renamed ? strlen(renamed) : 0, i = 0, out_n = 0, cap;
    char *out = NULL;
    int changed = 0;
    if (out_len) *out_len = 0;
    if (!text || !sn || !rn) return NULL;
    cap = len + 64;
    out = (char *)malloc(cap + 1);
    if (!out) return NULL;
    while (i < len) {
        if (text[i] == '"') {
            size_t e = i + 1, body, k;
            while (e < len && text[e] != '"' && text[e] != '\n') { if (text[e] == '\\' && e + 1 < len) e++; e++; }
            body = e - (i + 1);
            /* the stem is the whole string, the string less ".bnk", or its last part before ".bnk" */
            for (k = 0; e < len && text[e] == '"' && k < 1; k++) {
                const char *s = text + i + 1;
                size_t at = (size_t)-1;
                if (body == sn && ms_ci_eq(s, stem, sn)) at = 0;
                else if (body == sn + 4 && ms_ci_eq(s, stem, sn) && ms_ci_eq(s + sn, ".bnk", 4)) at = 0;
                else if (body > sn + 4 && ms_ci_eq(s + body - 4, ".bnk", 4) && ms_ci_eq(s + body - 4 - sn, stem, sn) &&
                         s[body - 5 - sn] == '/')
                    at = body - 4 - sn;
                if (at != (size_t)-1) {
                    size_t need = out_n + body + rn + 2;
                    if (need + (len - e) > cap) {
                        char *g;
                        cap = need + (len - e) + 64;
                        g = (char *)realloc(out, cap + 1);
                        if (!g) { free(out); return NULL; }
                        out = g;
                    }
                    out[out_n++] = '"';
                    memcpy(out + out_n, s, at); out_n += at;
                    memcpy(out + out_n, renamed, rn); out_n += rn;
                    memcpy(out + out_n, s + at + sn, body - at - sn); out_n += body - at - sn;
                    out[out_n++] = '"';
                    i = e + 1;
                    changed = 1;
                    goto next;
                }
            }
            if (out_n + (e + 1 - i) > cap) {
                char *g;
                cap = out_n + (e + 1 - i) + (len - e) + 64;
                g = (char *)realloc(out, cap + 1);
                if (!g) { free(out); return NULL; }
                out = g;
            }
            k = e < len ? e + 1 : e;
            memcpy(out + out_n, text + i, k - i);
            out_n += k - i;
            i = k;
            continue;
        }
        if (out_n + 1 > cap) {
            char *g;
            cap = cap * 2 + 64;
            g = (char *)realloc(out, cap + 1);
            if (!g) { free(out); return NULL; }
            out = g;
        }
        out[out_n++] = text[i++];
next:   ;
    }
    if (!changed) { free(out); return NULL; }
    out[out_n] = 0;
    if (out_len) *out_len = out_n;
    return out;
}

/* A v113 Play action ends with its bank ID after two property lists and the fade curve. */
static unsigned char *ms_play_action_bank(unsigned char *obj, uint32_t len)
{
    size_t at;
    if (len < 18 || obj[5] != 4) return NULL;
    at = 12 + (size_t)obj[11] * 5;
    if (at >= len) return NULL;
    at += 1 + (size_t)obj[at] * 9;
    return at + 5 == len ? obj + at + 1 : NULL;
}

/* The bank id `from` in every Play action of a bank's HIRC chunk written as `to`. The count rewritten. */
static int ms_bank_action_ids(unsigned char *bytes, size_t len, uint32_t from, uint32_t to)
{
    size_t at = 0;
    int changed = 0;
    if (!bytes) return 0;
    while (at + 8 <= len) {
        uint32_t size;
        memcpy(&size, bytes + at + 4, 4);
        if (size > len - at - 8) return changed;   /* a damaged chunk: what came before stays */
        if (!memcmp(bytes + at, "HIRC", 4) && size >= 4) {
            const size_t end = at + 8 + size;
            size_t o = at + 12;
            uint32_t n, i;
            memcpy(&n, bytes + at + 8, 4);
            for (i = 0; i < n && o + 5 <= end; ++i) {
                uint32_t body, id;
                unsigned char *field = NULL;
                memcpy(&body, bytes + o + 1, 4);
                if (body > end - o - 5) break;
                if (bytes[o] == 3) field = ms_play_action_bank(bytes + o + 5, body);
                if (field) {
                    memcpy(&id, field, 4);
                    if (id == from) { memcpy(field, &to, 4); changed++; }
                }
                o += 5 + (size_t)body;
            }
        }
        at += 8 + (size_t)size;
    }
    return changed;
}

int sh_modserve_bank_patch_id(unsigned char *bytes, size_t len, const char *stem)
{
    uint32_t old, id, version;
    if (!bytes || len < 16 || memcmp(bytes, "BKHD", 4) || !stem) return 0;
    memcpy(&version, bytes + 8, 4);
    memcpy(&old, bytes + 12, 4);
    id = sh_mb_fnv1_lower(stem, strlen(stem));
    if (version == 113 && old && old != id) ms_bank_action_ids(bytes, len, old, id);
    memcpy(bytes + 12, &id, 4);
    return 1;
}

typedef struct ms_event_list { uint32_t *v; size_t n, cap; } ms_event_list;
static void ms_event_note(void *context, uint32_t id, uint32_t body_sum)
{
    ms_event_list *l = (ms_event_list *)context;
    (void)body_sum;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 256;
        uint32_t *g = (uint32_t *)realloc(l->v, cap * sizeof *g);
        if (!g) return;
        l->v = g;
        l->cap = cap;
    }
    l->v[l->n++] = id;
}

static int ms_u32_cmp(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

int sh_modserve_own_event(const char *salt, uint32_t event)
{
    const ms_index *x;
    int i, found = 0;
    if (!salt || !salt[0]) return 0;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!b->admitted || !b->id || !b->nbank_events || _stricmp(b->id, salt)) continue;
        if (bsearch(&event, b->bank_events, (size_t)b->nbank_events, sizeof event, ms_u32_cmp)) { found = 1; break; }
    }
    sh_modserve_read_end();
    return found;
}

/* Create every directory of `path` (a file path) below the mods root. */
static int ms_mkdirs_for(const char *path)
{
    char *dir = _strdup(path), *p;
    wchar_t *wide;
    int ok;
    if (!dir || !(p = strrchr(dir, '\\'))) { free(dir); return 0; }
    *p = 0;
    for (p = dir + 3; *p; ++p) {
        if (*p != '\\') continue;
        *p = 0;
        if ((wide = sh_mb_wpath(dir)) != NULL) { CreateDirectoryW(wide, NULL); free(wide); }
        *p = '\\';
    }
    wide = sh_mb_wpath(dir);
    ok = wide && (CreateDirectoryW(wide, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
    free(wide);
    free(dir);
    return ok;
}

/* Write `bytes` at `path` unless it already holds exactly them. 1 the file
 * holds them. The bytes go to a temporary beside it first and replace it
 * whole, so another game instance reading the name never sees a part. */
int ms_write_served(const char *path, const unsigned char *bytes, size_t len)
{
    size_t have_len = 0;
    unsigned char *have = ms_read_whole(path, len, &have_len);
    char *tmp;
    wchar_t *wide = NULL, *wtmp = NULL;
    HANDLE h;
    DWORD put = 0;
    int same = have && have_len == len && !memcmp(have, bytes, len), ok = 0;
    if (have) HeapFree(GetProcessHeap(), 0, have);
    if (same) return 1;
    tmp = sh_textf("%s.%lu.%lu.tmp", path, (unsigned long)GetCurrentProcessId(), (unsigned long)GetCurrentThreadId());
    if (tmp && (wide = sh_mb_wpath(path)) != NULL && (wtmp = sh_mb_wpath(tmp)) != NULL) {
        h = CreateFileW(wtmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND && ms_mkdirs_for(path))
            h = CreateFileW(wtmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            ok = WriteFile(h, bytes, (DWORD)len, &put, NULL) && put == (DWORD)len;
            CloseHandle(h);
            if (ok) ok = MoveFileExW(wtmp, wide, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
            if (!ok) DeleteFileW(wtmp);
        }
    }
    free(tmp);
    free(wide);
    free(wtmp);
    return ok;
}

static int ms_served_path_order(const void *a, const void *b)
{
    return _stricmp(*(const char *const *)a, *(const char *const *)b);
}

static int ms_keep_tok_order(const void *a, const void *b);
static int ms_prune_served_snapshots(const ms_index *x, char (**keep_files)[17], size_t *nkeep_files,
                                     char (**keep_banks)[17], size_t *nkeep_banks, int *abort_prune);

static int ms_held_snapshot_claims(const char *name, int is_banks,
                                   const char (*held)[17], size_t nheld)
{
    char key[17];
    size_t nl;
    if (!name || !held || !nheld) return 0;
    nl = strlen(name);
    if (is_banks) {
        if (nl <= 21 || _stricmp(name + nl - 4, ".bnk") || name[nl - 21] != '.') return 0;
        memcpy(key, name + nl - 20, 16);
    } else {
        if (nl < 16 || (name[16] != '.' && name[16] != '\0')) return 0;
        memcpy(key, name, 16);
    }
    key[16] = '\0';
    return bsearch(key, held, nheld, sizeof *held, ms_keep_tok_order) != NULL;
}

/* Both directories share the same sorted list of live paths. */
static int ms_prune_served_dir(const ms_index *x, const char *sub, const char **live, size_t count,
                               const char (*held)[17], size_t nheld, int is_banks)
{
    char *dir = sh_textf("%s\\served\\%s", x->cache, sub), *pattern = dir ? sh_textf("%s\\*", dir) : NULL;
    wchar_t *wide = pattern ? sh_mb_wpath(pattern) : NULL;
    WIN32_FIND_DATAW fd;
    HANDLE h = wide ? FindFirstFileW(wide, &fd) : INVALID_HANDLE_VALUE;
    int removed = 0;
    free(pattern);
    free(wide);
    while (h != INVALID_HANDLE_VALUE) {
        char *name = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? NULL : sh_mb_utf8(fd.cFileName);
        char *path = name ? sh_textf("%s\\%s", dir, name) : NULL;
        if (path) {
            if (!bsearch(&path, live, count, sizeof *live, ms_served_path_order) &&
                !ms_held_snapshot_claims(name, is_banks, held, nheld) &&
                (wide = sh_mb_wpath(path)) != NULL) {
                if (DeleteFileW(wide)) removed++;
                free(wide);
            }
        }
        free(path);
        free(name);
        if (!FindNextFileW(h, &fd)) { FindClose(h); h = INVALID_HANDLE_VALUE; }
    }
    free(dir);
    return removed;
}

int sh_modserve_served_prune(void)
{
    static HANDLE instance;
    static wchar_t instance_name[64];
    const ms_index *x;
    wchar_t name[64], *wroot;
    int removed = 0, other = 0;
    AcquireSRWLockExclusive(&g_build_lock);
    x = g_index;
    /* Another game instance using this same mods folder may serve files this table does not name, so the
     * folder is left whole. The mark is named for the folder like its store lock (store_lock.h), so a game on
     * another folder is never mistaken for one. */
    wroot = x && x->root && x->root[0] ? sh_mb_wpath(x->root) : NULL;
    if (wroot && sh_store_lock_name(wroot, name, 64)) {
        wchar_t hex[17];
        wcscpy_s(hex, 17, name + wcslen(name) - 16);
        _snwprintf_s(name, 64, _TRUNCATE, SH_SERVED_MARK_PREFIX L"%s", hex);
        if (!instance || wcscmp(name, instance_name) != 0) {
            if (instance) CloseHandle(instance);
            instance = CreateMutexW(NULL, FALSE, name);
            other = instance && GetLastError() == ERROR_ALREADY_EXISTS;
            if (other) { CloseHandle(instance); instance = NULL; instance_name[0] = 0; }
            else wcscpy_s(instance_name, 64, name);
        }
    }
    free(wroot);
    if (other) ms_log("index: another game instance uses this mods folder; cache\\served is left as it is");
    else if (x && !InterlockedCompareExchange(&g_preparing, 0, 0)) {
        const char **live = malloc(((size_t)x->nfiles + 1) * sizeof *live);
        if (live) {
            char (*keep_files)[17] = NULL, (*keep_banks)[17] = NULL;
            size_t n = 0, nkeep_files = 0, nkeep_banks = 0;
            int abort_prune = 0;
            for (int i = 0; i < x->nfiles; ++i)
                if (x->files[i].disk) live[n++] = x->files[i].disk;
            qsort(live, n, sizeof *live, ms_served_path_order);
            removed += ms_prune_served_snapshots(x, &keep_files, &nkeep_files, &keep_banks, &nkeep_banks, &abort_prune);
            if (!abort_prune) {
                removed += ms_prune_served_dir(x, "banks", live, n, (const char (*)[17])keep_banks, nkeep_banks, 1);
                removed += ms_prune_served_dir(x, "files", live, n, (const char (*)[17])keep_files, nkeep_files, 0);
            }
            free(keep_files);
            free(keep_banks);
            free(live);
        }
    }
    ReleaseSRWLockExclusive(&g_build_lock);
    if (removed) ms_log("index: %d file(s) no mod uses any more removed from cache\\served", removed);
    return removed;
}

/* Serve `f` from rewritten bytes, written under cache\served\ by their own
 * hash (ONE-SHAPE rule 4: no folder is named by a build): a bank as
 * banks\<renamed stem>.bnk (its stem already carries the bank's hash), any
 * other file as files\<sha16>.<extension>. Size and blob follow. */

static void ms_record_parent(ms_file *f, const unsigned char *bytes, size_t len)
{
    char *parent;
    if (!f->is_decl) return;
    parent = ms_top_inherit(bytes, len);
    if (f->disk_parent != ms_no_parent) free(f->disk_parent);
    f->disk_parent = parent ? parent : ms_no_parent;
}

static char *ms_blob_path(const ms_index *x, const ms_file *f, const char *bank_stem, const char *blob)
{
    char *path, *p;
    const char *dot = strrchr(f->request, '.'), *slash = strrchr(f->request, '/');
    if (bank_stem) path = sh_textf("%s\\served\\banks\\%s.bnk", x->cache, bank_stem);
    else path = sh_textf("%s\\served\\files\\%.16s%s", x->cache, blob, dot && (!slash || dot > slash) ? dot : "");
    if (!path) return NULL;
    for (p = path; *p; ++p) if (*p == '/') *p = '\\';
    return path;
}

static char *ms_rewritten_path(const ms_index *x, const ms_file *f, const unsigned char *bytes, size_t len,
                               const char *bank_stem, char blob[SH_MB_HASH_HEX + 1])
{
    sh_mb_sha256_hex(bytes, len, blob);
    return ms_blob_path(x, f, bank_stem, blob);
}

static int ms_bind_rewritten(ms_index *x, ms_file *f, const unsigned char *bytes, size_t len,
                             const char *path, const char *blob)
{
    const char *disk = ms_strdup(x, path), *hash = ms_strdup(x, blob);
    if (!disk || !hash) return 0;
    f->disk = disk;
    f->blob = hash;
    f->size = (uint64_t)len;
    f->view_file = f->external = 0;   /* this derived file now has its own hash and lifetime */
    ms_record_parent(f, bytes, len);
    return 1;
}

int ms_serve_rewritten(ms_index *x, ms_file *f, const unsigned char *bytes, size_t len, const char *bank_stem)
{
    char blob[SH_MB_HASH_HEX + 1];
    char *path = ms_rewritten_path(x, f, bytes, len, bank_stem, blob);
    int ok = path && ms_write_served(path, bytes, len) && ms_bind_rewritten(x, f, bytes, len, path, blob);
    free(path);
    return ok;
}

/* The mod's own strings keys as its author wrote them: the keys of the engine-named extra (sh_ma_json) that carry
 * the salt, without it. */
static int ms_own_keys(const ms_bundle *b, sh_ma_keys *out)
{
    char **all = NULL;
    size_t n = 0, i, w = 0, sl;
    out->keys = NULL;
    out->count = 0;
    if (!b->extra || !b->id || !b->id[0]) return 1;
    if (!sh_ma_string_keys(b->extra, strlen(b->extra), NULL, &all, &n)) return 0;
    sl = strlen(b->id);
    for (i = 0; i < n; ++i) {
        if (!_strnicmp(all[i], b->id, sl) && all[i][sl] == '_' && all[i][sl + 1]) {
            memmove(all[i], all[i] + sl + 1, strlen(all[i] + sl + 1) + 1);
            all[w++] = all[i];
        } else free(all[i]);
    }
    out->keys = all;
    out->count = w;
    return 1;
}

typedef struct ms_caption_catalog { sh_json_object en; int read; } ms_caption_catalog;

static char *ms_caption_text(const ms_index *x, ms_caption_catalog *catalogs, int bundle, const char *tag)
{
    ms_caption_catalog *c = &catalogs[bundle];
    if (!c->read) {
        sh_mb_row_strings(x->bundles[bundle].extra, &c->en);
        c->read = 1;
    }
    return sh_mb_row_title(&c->en, x->bundles[bundle].id, tag);
}

static int ms_folder_order(const char *a, const char *b)
{
    int c = _stricmp(a, b);
    return c ? c : strcmp(a, b);
}

static int ms_capture_caption(ms_index *x, const ms_file *f, ms_caption_catalog *catalogs, const char *bytes, size_t len)
{
    const ms_bundle *b = &x->bundles[f->bundle];
    char *entity = NULL, *tag = NULL, *title = NULL;
    sh_dt_tile_fields(bytes, len, &entity, &tag);
    if (entity) {
        char *engine = sh_ma_engine_name(b->id, entity, strlen(entity));
        if (engine) { free(entity); entity = engine; }
    }
    if (!entity || _strnicmp(entity, "mods/", 5)) { free(entity); free(tag); return 1; }
    if (tag) {
        title = ms_caption_text(x, catalogs, f->bundle, tag);
        if (!title) {
            const char *selected = NULL;
            for (int i = 0; i < x->nbundles; i++) {
                const ms_bundle *other = &x->bundles[i];
                if (i == f->bundle || !other->admitted || other->place ||
                    (selected && ms_folder_order(other->folder, selected) >= 0)) continue;
                char *candidate = ms_caption_text(x, catalogs, i, tag);
                if (candidate) { free(title); title = candidate; selected = other->folder; }
            }
        }
    }
    if (!title) title = sh_mb_strip_key(f->pname);
    int ok = ms_grow((void **)&x->captions, &x->ccaptions, x->ncaptions + 1, sizeof *x->captions);
    if (ok) {
        ms_caption *c = &x->captions[x->ncaptions++];
        c->entity = ms_strdup(x, entity);
        c->title = ms_strdup(x, title ? title : f->pname);
        c->folder = b->folder;
        c->file = (int)(f - x->files);
        ok = c->entity && c->title;
    }
    free(entity);
    free(tag);
    free(title);
    return ok;
}

/* If several tiles place one entity, keep the first folder and then the first row in its manifest. */
static int ms_caption_order(const void *a, const void *b)
{
    const ms_caption *l = a, *r = b;
    int c = _stricmp(l->entity, r->entity);
    if (!c) c = ms_folder_order(l->folder, r->folder);
    return c ? c : (l->file > r->file) - (l->file < r->file);
}

static int ms_caption_key(const void *name, const void *row)
{
    return _stricmp((const char *)name, ((const ms_caption *)row)->entity);
}

void sh_modserve_placed_labels(const char *const *names, size_t count, char **titles)
{
    sh_modserve_read_begin();
    const ms_index *x = g_index;
    for (size_t i = 0; x && x->ncaptions && i < count; i++) {
        if (!names[i] || _strnicmp(names[i], "mods/", 5)) continue;
        const ms_caption *c = bsearch(names[i], x->captions, x->ncaptions, sizeof *c, ms_caption_key);
        if (c) titles[i] = sh_text(c->title);
    }
    sh_modserve_read_end();
}

/* Every decl a mod carries (its own and its edits of the game's), served as the engine names its names
 * (modauthor.h): the rewritten bytes go under cache\served\files\ by their hash, as a renamed bank's decls do, so
 * every open, the ledger and the bank rename after this see the engine's text. A stock pointer is the game's own. */
#include "modserve_transforms.inc"

typedef struct ms_component_needs { ms_index *index; const ms_file *file; } ms_component_needs;

static int ms_bind_component(void *context, const char *bare, const char *qualified)
{
    const ms_component_needs *refs = context;
    int found = 0;
    for (int i = 0; i < refs->file->need_count; i++) {
        const ms_need *need = &refs->index->needs[refs->file->need_first + i];
        if (!sh_mb_is_use_component(need->type)) continue;
        if (!_stricmp(need->name, bare)) return 0;
        if (!_stricmp(need->name, qualified)) found = 1;
    }
    if (!found) return 0;
    int absent = sh_mb_stock_use_component_absent(bare);
    ms_bundle *b = &refs->index->bundles[refs->file->bundle];
    if (b->prepared && !ms_remember_component(refs->index, b->prepared, bare, absent))
        b->prepared = NULL;
    return absent;
}

#include "modserve_batch.inc"
#include "modserve_snapshot.inc"

static int ms_engine_names(ms_index *x, ms_batch *batch)
{
    ms_caption_catalog *catalogs = calloc(x->nbundles ? x->nbundles : 1, sizeof *catalogs);
    int bi, i, ok = 1;
    if (!catalogs) return 0;
    ok = ms_reuse_transforms(x, catalogs);
    for (bi = 0; ok && bi < x->nbundles; ++bi) {
        ms_bundle *b = &x->bundles[bi];
        sh_ma_keys keys;
        int changed = 0;
        if (b->prepared && b->prepared->reused) continue;
        if (!b->admitted || !b->id || !sh_salt_valid(b->id, strlen(b->id)) || b->file_count <= 0) continue;
        if (!ms_own_keys(b, &keys)) { b->prepared = NULL; ms_log("bundle '%s': out of memory; its names are served as written", b->id); continue; }
        ok = ms_transform_files(batch, x, b, &keys, catalogs, &changed);
        if (changed) ms_log("bundle '%s': %d decl(s) served with the mod's names as the engine names them", b->id, changed);
        sh_ma_keys_free(keys.keys, keys.count);
    }
    for (bi = 0; bi < x->nbundles; bi++) sh_json_object_free(&catalogs[bi].en);
    free(catalogs);
    if (ok && x->ncaptions > 1) {
        qsort(x->captions, x->ncaptions, sizeof *x->captions, ms_caption_order);
        int kept = 1;
        for (i = 1; i < x->ncaptions; i++)
            if (_stricmp(x->captions[kept - 1].entity, x->captions[i].entity))
                x->captions[kept++] = x->captions[i];
        x->ncaptions = kept;
    }
    return ok;
}

size_t sh_modserve_respell(unsigned char *bytes, size_t len, const char *from, const char *to)
{
    size_t i, hits = 0;
    if (!bytes || !from || !to || strlen(from) != 8 || strlen(to) != 8 || !strcmp(from, to)) return 0;
    for (i = 1; i + 8 <= len; ++i) {
        int after = bytes[i - 1] == '/' || (i >= 5 && !memcmp(bytes + i - 5, "#str_", 5));
        unsigned char next = i + 8 < len ? bytes[i + 8] : 0;
        /* a sound's name ends in the namespace: _<from>, with nothing of a name after it */
        int ends = bytes[i - 1] == '_' && !(isalnum(next) || next == '_' || next == '/' || next == '-');
        if (memcmp(bytes + i, from, 8) || !((after && (next == '/' || next == '_')) || ends)) continue;
        memcpy(bytes + i, to, 8);
        hits++;
        i += 8;
    }
    return hits;
}

/* A mod whose binaries spell another namespace than its salt (a copy given a new salt; SPEC-distribution D12): every
 * file it serves, binary or text, has that namespace mapped to the salt, length for length, under cache\served\. */
static void ms_respelled(ms_index *x, ms_batch *batch)
{
    int bi;
    for (bi = 0; bi < x->nbundles; ++bi) {
        ms_bundle *b = &x->bundles[bi];
        if (b->prepared && b->prepared->reused) continue;
        int changed = 0;
        if (!b->admitted || !b->id || !b->spelled || !sh_salt_valid(b->spelled, strlen(b->spelled)) ||
            !_stricmp(b->spelled, b->id) || b->file_count <= 0)
            continue;
        (void)ms_transform_files(batch, x, b, NULL, NULL, &changed);
        if (changed) ms_log("bundle '%s': %d file(s) served with the namespace their bytes spell mapped to the mod's", b->id,
                            changed);
    }
}

static void ms_bank_stems(ms_index *x)
{
    int bi;
    for (bi = 0; bi < x->nbundles; ++bi) {
        ms_bundle *b = &x->bundles[bi];
        /* One entry per bank the bundle carries: as many as it has. */
        char (*stems)[SH_MB_BANK_STEM_MAX + 1] = NULL, (*renamed)[SH_MB_BANK_STEM_MAX + 20] = NULL;
        int n = 0, i, k;
        ms_event_list held = { NULL, 0, 0 };
        if (b->prepared && b->prepared->reused) continue;
        if (!b->admitted || !b->hash || strlen(b->hash) != 64 || !b->id || b->file_count <= 0) continue;
        stems = calloc((size_t)b->file_count, sizeof *stems);
        renamed = calloc((size_t)b->file_count, sizeof *renamed);
        if (!stems || !renamed) {
            b->prepared = NULL;
            free(stems);
            free(renamed);
            ms_log("bundle '%s': out of memory; its banks keep their names", b->id);
            continue;
        }
        for (i = b->first_file; i < b->first_file + b->file_count && i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            char stem[SH_MB_BANK_STEM_MAX + 1], req[SH_MB_BANK_STEM_MAX + 64];
            unsigned char *bytes;
            size_t len = 0;
            if (f->stock || !sh_mb_bank_stem(f->request, stem, sizeof stem)) continue;
            if (!f->blob || strlen(f->blob) != 64) {
                ms_log("bundle '%s': %s has no recorded hash; it keeps its name", b->id, f->request);
                continue;
            }
            bytes = ms_file_raw(f, &len);
            /* The bank's own hash names it, so two builds with one bank's bytes share it and Wwise loads it
             * once. Its events take the mod's namespace first, every one of them (modbundle.h, the sound
             * rules: the served bytes depend on the bank and the salt alone), and the hash is of those bytes. */
            if (bytes) (void)sh_mb_bank_event_ids(bytes, len, ms_event_note, &held);
            if (bytes && sh_mb_bank_salt_events(bytes, len, b->id)) {
                char sha[SH_MB_HASH_HEX + 1];
                sh_mb_sha256_hex(bytes, len, sha);
                _snprintf_s(renamed[n], sizeof renamed[0], _TRUNCATE, "%s.%.16s", stem, sha);
            } else _snprintf_s(renamed[n], sizeof renamed[0], _TRUNCATE, "%s.%.16s", stem, f->blob);
            if (!bytes || !sh_modserve_bank_patch_id(bytes, len, renamed[n])) {
                b->prepared = NULL;
                if (bytes) HeapFree(GetProcessHeap(), 0, bytes);
                ms_log("bundle '%s': %s cannot be served under a stem of its own (unreadable or not a BKHD bank); it keeps "
                       "its name", b->id, f->request);
                continue;
            }
            _snprintf_s(req, sizeof req, _TRUNCATE, "sound/soundbanks/pc/%s.bnk", renamed[n]);
            if (!ms_serve_rewritten(x, f, bytes, len, renamed[n])) {
                b->prepared = NULL;
                HeapFree(GetProcessHeap(), 0, bytes);
                ms_log("bundle '%s': %s could not be written to the serving cache; it keeps its name", b->id, f->request);
                continue;
            }
            HeapFree(GetProcessHeap(), 0, bytes);
            f->request = ms_strdup(x, req);
            if (!f->request) continue;
            if (!f->is_decl) f->pname = (char *)f->request;
            strcpy_s(stems[n], sizeof stems[0], stem);
            ms_log("bundle '%s': bank %s.bnk served as %s.bnk (a stem of its own to Wwise)", b->id, stem, renamed[n]);
            n++;
        }
        if (held.n) {
            uint32_t *own = (uint32_t *)ms_alloc(x, held.n * sizeof *own);
            if (own) {
                memcpy(own, held.v, held.n * sizeof *own);
                qsort(own, held.n, sizeof *own, ms_u32_cmp);
                b->bank_events = own;
                b->nbank_events = (int)held.n;
            } else b->prepared = NULL;
        }
        free(held.v);
        if (!n) { free(stems); free(renamed); continue; }
        /* The bundle's served decls naming a bank follow the rename. */
        for (i = b->first_file; i < b->first_file + b->file_count && i < x->nfiles; ++i) {
            ms_file *f = &x->files[i];
            unsigned char *bytes;
            char *text = NULL;
            size_t len = 0, tl = 0;
            int changed = 0;
            if (!f->is_decl || f->stock) continue;
            bytes = ms_file_raw(f, &len);
            if (!bytes) { b->prepared = NULL; continue; }
            text = (char *)malloc(len + 1);
            if (!text) b->prepared = NULL;
            if (text) { memcpy(text, bytes, len); text[len] = 0; tl = len; }
            HeapFree(GetProcessHeap(), 0, bytes);
            for (k = 0; text && k < n; ++k) {
                size_t nl = 0;
                char *next = sh_modserve_bank_rename_text(text, tl, stems[k], renamed[k], &nl);
                if (next) { free(text); text = next; tl = nl; changed = 1; }
            }
            if (changed && text) {
                if (ms_serve_rewritten(x, f, (const unsigned char *)text, tl, NULL))
                    ms_log("bundle '%s': %s names its bank; served with the bank's own stem", b->id, f->request);
                else { b->prepared = NULL; ms_log("bundle '%s': %s names its bank but could not be rewritten", b->id, f->request); }
            }
            free(text);
        }
        free(stems);
        free(renamed);
    }
    ms_finish_transforms(x);
}

static const char *ms_find_companion_salt(const ms_index *x, int own_bundle, int is_anim,
                                           const char *tail, size_t tail_len)
{
    char req[512];
    int pass, bi;
    size_t stem_len = tail_len;
    if (is_anim) {
        if (tail_len <= 8 || _strnicmp(tail + tail_len - 8, ".md6anim", 8) != 0) return NULL;
        stem_len = tail_len - 8;
    }
    /* If the owning bundle carries the asset itself, let ms_engine_names bind it to own_bundle. */
    if (own_bundle >= 0 && own_bundle < x->nbundles && x->bundles[own_bundle].id) {
        if (is_anim)
            _snprintf_s(req, sizeof req, _TRUNCATE, "cooked/anim/md6/mods/%s/%.*s.bmd6anim",
                        x->bundles[own_bundle].id, (int)stem_len, tail);
        else
            _snprintf_s(req, sizeof req, _TRUNCATE, "generated/decls/md6def/mods/%s/%.*s.decl",
                        x->bundles[own_bundle].id, (int)tail_len, tail);
        ms_lower(req);
        if (ms_bundle_carries(x, own_bundle, req)) return NULL;
    }
    /* Prefer admitted root builds first, then any admitted build carrying the target asset. */
    for (pass = 0; pass < 2; ++pass) {
        for (bi = 0; bi < x->nbundles; ++bi) {
            const ms_bundle *cb = &x->bundles[bi];
            if (bi == own_bundle || !cb->admitted || !cb->id || !sh_salt_valid(cb->id, strlen(cb->id))) continue;
            if (pass == 0 && cb->place != NULL) continue;
            if (pass == 1 && cb->place == NULL) continue;
            if (is_anim)
                _snprintf_s(req, sizeof req, _TRUNCATE, "cooked/anim/md6/mods/%s/%.*s.bmd6anim",
                            cb->id, (int)stem_len, tail);
            else
                _snprintf_s(req, sizeof req, _TRUNCATE, "generated/decls/md6def/mods/%s/%.*s.decl",
                            cb->id, (int)tail_len, tail);
            ms_lower(req);
            if (ms_bundle_carries(x, bi, req)) return cb->id;
        }
    }
    return NULL;
}

/* Resolve cross-bundle companion MD6 and MD6-animation paths inside generated playable_demon
 * companion decls (`_demon.decl` and `_animweb.decl`) before ms_engine_names and ms_reuse_transforms,
 * so companion demon packs need zero hardcoded foreign salts and pull into map scope automatically. */
static void ms_resolve_frontier_companions(ms_index *x)
{
    int bi, fi;
    for (bi = 0; bi < x->nbundles; ++bi) {
        ms_bundle *b = &x->bundles[bi];
        if (!b->admitted || !b->id || b->file_count <= 0) continue;
        for (fi = b->first_file; fi < b->first_file + b->file_count && fi < x->nfiles; ++fi) {
            ms_file *f = &x->files[fi];
            unsigned char *bytes;
            size_t len = 0, i = 0, copied = 0;
            ms_text out = { NULL, 0, 0, 0 };
            int changed = 0;
            if (!f->is_decl || f->stock || f->path != NULL || !f->request) continue;
            if (!strstr(f->request, "_demon.decl") && !strstr(f->request, "_animweb.decl")) continue;
            bytes = ms_file_raw(f, &len);
            if (!bytes) continue;
            if (len < 26 || memcmp(bytes, "// Snapmap+ playable demon", 26) != 0) {
                HeapFree(GetProcessHeap(), 0, bytes);
                continue;
            }
            while (i < len) {
                if (bytes[i] != '"') { i++; continue; }
                size_t s = i + 1, e = s;
                while (e < len && bytes[e] != '"' && bytes[e] != '\n') {
                    if (bytes[e] == '\\' && e + 1 < len) e++;
                    e++;
                }
                if (e < len && bytes[e] == '"') {
                    const char *tok = (const char *)bytes + s;
                    size_t tn = e - s;
                    if (tn > 7 && !_strnicmp(tok, "meshes/", 7)) {
                        const char *csalt = ms_find_companion_salt(x, bi, 0, tok + 7, tn - 7);
                        if (csalt) {
                            char resolved_md6[320], own_md6[320];
                            int nk;
                            _snprintf_s(resolved_md6, sizeof resolved_md6, _TRUNCATE, "mods/%s/%.*s",
                                        csalt, (int)(tn - 7), tok + 7);
                            _snprintf_s(own_md6, sizeof own_md6, _TRUNCATE, "mods/%s/%.*s",
                                        b->id, (int)(tn - 7), tok + 7);
                            ms_text_put(&out, (const char *)bytes + copied, s - copied);
                            ms_text_put(&out, resolved_md6, strlen(resolved_md6));
                            copied = e;
                            changed = 1;
                            ms_lower(resolved_md6);
                            ms_lower(own_md6);
                            for (nk = 0; nk < f->need_count; ++nk) {
                                ms_need *nd = &x->needs[f->need_first + nk];
                                if (nd->type && !_stricmp(nd->type, "md6Def") &&
                                    nd->name && !_stricmp(nd->name, own_md6)) {
                                    char *dup = ms_strdup(x, resolved_md6);
                                    if (dup) nd->name = dup;
                                }
                            }
                        }
                    } else if (tn > 19 && !_strnicmp(tok, "animations/", 11)) {
                        const char *csalt = ms_find_companion_salt(x, bi, 1, tok + 11, tn - 11);
                        if (csalt) {
                            char resolved_anim[384];
                            _snprintf_s(resolved_anim, sizeof resolved_anim, _TRUNCATE, "md6/mods/%s/%.*s",
                                        csalt, (int)(tn - 11), tok + 11);
                            ms_text_put(&out, (const char *)bytes + copied, s - copied);
                            ms_text_put(&out, resolved_anim, strlen(resolved_anim));
                            copied = e;
                            changed = 1;
                        }
                    }
                    i = e + 1;
                } else {
                    i = e;
                }
            }
            if (changed && !out.oom) {
                ms_text_put(&out, (const char *)bytes + copied, len - copied);
                if (!out.oom && out.p)
                    (void)ms_serve_rewritten(x, f, (const unsigned char *)out.p, out.n, NULL);
            }
            free(out.p);
            HeapFree(GetProcessHeap(), 0, bytes);
        }
    }
}

static int ms_scan_inventory(ms_index *x, int boot)
{
    double start = ms_now_ms();
    x->cache = sh_mod_cache_dir(x->root);
    if (!x->cache) return 0;
    x->startup = boot;
    ms_scan_folder(x, x->root);
    ms_one_per_area(x);
    ms_resolve_frontier_companions(x);
    int stage = boot;
    for (int i = 0; !stage && i < x->nbundles; ++i) stage = x->bundles[i].snapshot != NULL;
    if (stage && x->nfiles) {
        x->boot = calloc(x->nfiles, sizeof *x->boot);
        if (x->boot) {
            x->boot_count = x->nfiles;
            for (int i = 0; i < x->boot_count; ++i) x->boot[i].disk = x->files[i].disk;
        }
    }
    double scanned = ms_now_ms();
    ms_batch batch = {0};
    int names_ready = ms_engine_names(x, &batch);
    double named = ms_now_ms();
    ms_respelled(x, &batch);
    ms_batch_close(&batch);
    double copied = ms_now_ms();
    ms_bank_stems(x);
    if (stage) ms_snapshot_finish(x, names_ready);
    if (x->nfiles)
        ms_log("inventory timings scan=%.2f names=%.2f respell=%.2f banks=%.2f read=%.2f emit=%.2f inputs=%d outputs=%d",
               scanned-start, named-scanned, copied-named, ms_now_ms()-copied,
               batch.read_ms, batch.emit_ms, batch.inputs, batch.outputs);
    return names_ready;
}

static int ms_build_private(ms_index *x)
{
    int i;
    ms_mark_edits(x);
    if (!ms_resolve(x) || !ms_registry_files(x) || !ml_build(x) || !ms_build_tables(x) ||
        !ms_prepare_holds(x)) {
        return 0;
    }
    ms_resolve_needs(x);
    ms_mark_actor_standins(x);
    ms_mark_editor_closure(x);
    for (i = 0; i < x->nbundles; ++i) x->admitted += x->bundles[i].admitted;
    ms_registry_relevant(x);
    /* The build of each salt that serves for the Toybox with no map declaring it is the root folder's; a salt
     * held only in compositions offers no rows. */
    for (i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        b->root_build = b->admitted && !b->place;
        b->rank = -1;
    }
    return 1;
}

/* Only compare immutable data. A build hash alone omits the location, editor
 * metadata, generated rows and resolution of pinned files. A refresh diff
 * alone omits changes outside the current map's scope. */
static int ms_equal_text(const char *a, const char *b)
{
    return a == b || (a && b && !strcmp(a, b));
}

static int ms_same_bundle(const ms_bundle *a, const ms_bundle *b)
{
    if (a->admitted != b->admitted || a->workshop != b->workshop || a->installed_at != b->installed_at ||
        a->file_count != b->file_count || a->first_file != b->first_file || a->stale_files != b->stale_files ||
        a->total != b->total || a->nstock_roots != b->nstock_roots || a->nbank_events != b->nbank_events ||
        a->placeable != b->placeable || a->editor_only != b->editor_only ||
        !ms_equal_text(a->folder, b->folder) || !ms_equal_text(a->dir, b->dir) || !ms_equal_text(a->place, b->place) ||
        !ms_equal_text(a->id, b->id) || !ms_equal_text(a->hash, b->hash) || !ms_equal_text(a->unit, b->unit) ||
        !ms_equal_text(a->name, b->name) || !ms_equal_text(a->extra, b->extra) || !ms_equal_text(a->cause, b->cause) ||
        !ms_equal_text(a->req_text, b->req_text) || !ms_equal_text(a->registries, b->registries) ||
        !ms_equal_text(a->edits, b->edits) || !ms_equal_text(a->spelled, b->spelled) ||
        !ms_same_transforms(a, b)) return 0;
    for (int i = 0; i < a->nstock_roots; ++i) {
        const struct ms_stock_root *l = &a->stock_roots[i], *r = &b->stock_roots[i];
        if (l->standin != r->standin || !ms_equal_text(l->unit, r->unit) || !ms_equal_text(l->name, r->name)) return 0;
    }
    return !a->nbank_events || !memcmp(a->bank_events, b->bank_events, sizeof *a->bank_events * (size_t)a->nbank_events);
}

static int ms_same_index(const ms_index *a, const ms_index *b, int inventory)
{
    if (!b || a->nbundles != b->nbundles || a->nneeds != b->nneeds || a->ncaptions != b->ncaptions ||
        !ms_equal_text(a->root, b->root)) return 0;
    if (inventory) {
        /* The first synthetic file is the end of the scanned inventory.
         * Re-evaluate stock layouts, conflict composition and failed inputs
         * in full, including results obtained from outside the inventory. */
        if (a->nfiles != b->reg_first || b->conflicts ||
            b->inventory_incomplete || b->admitted != b->nbundles) return 0;
        for (int i = 0; i < b->nlayouts; ++i) {
            /* Private tiles with fixed tab/order have no stock or preference
             * input. Their complete layout is in the compared editor JSON. */
            const ms_layout_row *row = &b->layouts[i];
            if (row->nsheets || row->anchor >= 0 || strncmp(row->request, MS_TILE_PREFIX "mods/",
                                                           sizeof(MS_TILE_PREFIX "mods/") - 1)) return 0;
        }
    } else if (a->nfiles != b->nfiles || a->nlayouts != b->nlayouts || a->installed_layouts != b->installed_layouts ||
               a->ngrown != b->ngrown || a->ngrown_weapons != b->ngrown_weapons || a->nalts != b->nalts ||
               a->reg_count != b->reg_count || a->inventory_incomplete != b->inventory_incomplete) return 0;
    for (int i = 0; i < a->nbundles; ++i)
        if (!ms_same_bundle(&a->bundles[i], &b->bundles[i])) return 0;
    for (int i = 0; i < a->nfiles; ++i) {
        const ms_file *l = &a->files[i], *r = &b->files[i];
        if (l->bundle != r->bundle || l->size != r->size || l->source_time != r->source_time ||
            l->view_file != r->view_file || l->external != r->external ||
            l->need_first != r->need_first || l->need_count != r->need_count || l->is_shadow != r->is_shadow ||
            l->is_restore != r->is_restore || l->is_closure != r->is_closure || l->product != r->product ||
            !ms_equal_text(l->request, r->request) || !ms_equal_text(l->disk, r->disk) || !ms_equal_text(l->blob, r->blob) ||
            !ms_equal_text(l->path, r->path) || !ms_equal_text(l->stock, r->stock) ||
            !ms_equal_text(l->ptype, r->ptype) || !ms_equal_text(l->pname, r->pname)) return 0;
        if (inventory) {
            if (!l->blob || (!l->stock && l->path && !l->source_time)) return 0;
        } else if (l->served != r->served || l->alt_of != r->alt_of || l->alt_first != r->alt_first ||
                   l->alt_count != r->alt_count || l->actor_standin != r->actor_standin ||
                   l->placeable_encounter != r->placeable_encounter || l->body_len != r->body_len ||
                   !!l->body != !!r->body || (l->body && memcmp(l->body, r->body, l->body_len))) return 0;
    }
    for (int i = 0; i < a->nneeds; ++i) {
        const ms_need *l = &a->needs[i], *r = &b->needs[i];
        if ((!inventory && l->file != r->file) || !ms_equal_text(l->type, r->type) || !ms_equal_text(l->name, r->name)) return 0;
    }
    for (int i = 0; i < a->ncaptions; ++i) {
        const ms_caption *l = &a->captions[i], *r = &b->captions[i];
        if (l->file != r->file || !ms_equal_text(l->entity, r->entity) || !ms_equal_text(l->title, r->title)) return 0;
    }
    if (inventory) return 1;
    for (int i = 0; i < a->ngrown; ++i)
        if (!ms_equal_text(a->grown[i], b->grown[i])) return 0;
    for (int i = 0; i < a->ngrown_weapons; ++i) {
        const sh_mr_weapon *l = &a->grown_weapons[i], *r = &b->grown_weapons[i];
        if (!ms_equal_text(l->weapon, r->weapon) || !ms_equal_text(l->display_name, r->display_name) ||
            !ms_equal_text(l->description, r->description) || !ms_equal_text(l->entity_static, r->entity_static) ||
            !ms_equal_text(l->entity_pinata, r->entity_pinata)) return 0;
    }
    return !a->nalts || !memcmp(a->alts, b->alts, sizeof *a->alts * (size_t)a->nalts);
}

/* A decl has a registration per provider. Local rebuilds follow their salt,
 * while a pinned composition must match the exact build. */
static int ms_previous_provider(const ms_index *old, int w, const ms_bundle *b)
{
    if (w < 0) return -1;
    const ms_file *winner = &old->files[w];
    for (int k = -1; k < winner->alt_count; ++k) {
        int o = k < 0 ? w : old->alts[winner->alt_first + k];
        const ms_bundle *other = &old->bundles[old->files[o].bundle];
        if (!strcmp(b->id, other->id) && ms_same_area(b, other) &&
            (!b->place || !strcmp(b->hash, other->hash))) return o;
    }
    return -1;
}

/* The injector ignores bundles without a strings member. Compare the
 * complete metadata (including tab labels) and the sort keys of every
 * remaining provider. Any ambiguity costs a refresh, never a missed text. */
static const ms_bundle *ms_next_strings(const ms_index *x, int *at)
{
    while (*at < x->nbundles) {
        const ms_bundle *b = &x->bundles[(*at)++];
        if (!b->admitted || !b->extra) continue;
        mpj_cursor cur = { b->extra, b->extra + strlen(b->extra) };
        if (!mpj_enter(&cur, '{')) return b;
        while (mpj_next(&cur, '}')) {
            char key[128];
            const char *v, *ve;
            if (!mpj_member(&cur, key, sizeof key, &v, &ve) || !strcmp(key, "strings")) return b;
        }
    }
    return NULL;
}

static int ms_same_strings(const ms_index *x, const ms_index *old)
{
    int i = 0, j = 0;
    for (;;) {
        const ms_bundle *a = ms_next_strings(x, &i), *b = ms_next_strings(old, &j);
        if (!a || !b) return a == b;
        if (!ms_equal_text(a->folder, b->folder) || !ms_equal_text(a->place, b->place) ||
            !ms_equal_text(a->id, b->id) || !ms_equal_text(a->hash, b->hash) ||
            !ms_equal_text(a->extra, b->extra)) return 0;
    }
}

/* A different mod can publish a new table while an editor still owns these
 * page files. Preserve only an identical local winner. The stream opener also
 * rechecks the live file identity, length and timestamps on every transfer. */
static void ms_match_vt(ms_file *f, const ms_bundle *bundle, const ms_index *old, int winner)
{
    const ms_file *prev = &old->files[winner];
    const ms_bundle *prior = &old->bundles[prev->bundle];
    if (!f->disk || !f->blob || !bundle->hash || bundle->workshop || prior->workshop ||
        f->view_file || f->external || f->stock ||
        f->product || f->is_shadow || !prev->served || prev->view_file || prev->external ||
        prev->stock || prev->product || prev->is_shadow || f->size != prev->size ||
        f->source_time != prev->source_time || !ms_equal_text(f->blob, prev->blob) ||
        !ms_equal_text(f->request, prev->request) || !ms_equal_text(f->disk, prev->disk) ||
        !ms_equal_text(bundle->id, prior->id) || !ms_equal_text(bundle->hash, prior->hash)) return;
    f->vt_origin = ms_vt_origin(old, prev);
}

static int ms_match_files(sh_modserve_prepared *p, const ms_index *old, int force)
{
    ms_index *x = p->index;
    p->same_strings = !force && ms_same_strings(x, old);
    if (x->nfiles && !(p->matches = malloc((size_t)x->nfiles * sizeof *p->matches))) return 0;
    if (old->nfiles && !(p->removed = malloc((size_t)old->nfiles * sizeof *p->removed))) return 0;
    for (int i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        ms_match *m = &p->matches[i];
        m->winner = ms_find(old->slots, old->mask, f->request);
        m->provider = -1;
        if (f->is_decl && (f->served || f->alt_of >= 0))
            m->provider = ms_previous_provider(old, m->winner, &x->bundles[f->bundle]);
        else if (!f->is_decl && f->served) m->provider = m->winner;
        if (!force && !f->is_decl && f->served && m->winner >= 0 &&
            f->size >= SH_MODSERVE_CACHE_FILE && sh_mb_vt_member(f->request, NULL, NULL))
            ms_match_vt(&x->files[i], &x->bundles[f->bundle], old, m->winner);
        /* The ledger asks about thousands of native decls at activation.
         * Reuse only an affirmative plain-file verdict for an unchanged
         * local transform. Refusals and compiled outputs remain lazy. */
        if (!force && m->provider >= 0 && f->is_decl && !f->stock && f->blob &&
            x->bundles[f->bundle].prepared && x->bundles[f->bundle].prepared->reused) {
            const ms_file *o = &old->files[m->provider];
            LONG epoch = InterlockedCompareExchange(&g_filter_epoch, 0, 0);
            if (epoch && InterlockedCompareExchange((volatile LONG *)&o->plain_epoch, 0, 0) == epoch &&
                ms_equal_text(o->blob, f->blob) && ms_equal_text(o->request, f->request) &&
                ms_equal_text(o->disk, f->disk) && o->size == f->size && o->source_time == f->source_time) {
                x->files[i].plain_epoch = epoch;
                x->files[i].look_state = 1;
            }
        }
    }
    for (int i = 0; i < old->nfiles; ++i) {
        const ms_file *of = &old->files[i];
        if (!(of->layout_anchor && of->registry_keyed) && (!of->served || !old->bundles[of->bundle].admitted)) continue;
        int n = ms_find(x->slots, x->mask, of->request);
        if (n < 0 || (!x->files[n].served && !x->files[n].layout_anchor)) p->removed[p->nremoved++] = i;
    }
    /* A model, image or animation can survive removal from the serving
     * table for any number of intervening scans. Resolve its exact request
     * on the worker, never every file belonging to its mod. */
    size_t slots = (size_t)old->nunmounted + p->nremoved;
    if (slots && !(x->unmounted = ms_alloc(x, slots * sizeof *x->unmounted))) return 0;
    for (int i = 0; i < old->nunmounted; ++i) {
        const ms_unmounted *u = &old->unmounted[i];
        int n = ms_find(x->slots, x->mask, u->request);
        if (n >= 0 && x->files[n].served) {
            ms_file *f = &x->files[n];
            if (!f->is_decl && !f->is_shadow && ms_kind(f)) {
                if (!f->body && u->blob && ms_equal_text(u->blob, f->blob)) f->settled = 1;
                else f->refresh = 1;
            }
        } else {
            ms_unmounted *next = &x->unmounted[x->nunmounted++];
            next->request = ms_strdup(x, u->request);
            next->blob = u->blob ? ms_strdup(x, u->blob) : NULL;
            if (!next->request) return 0;
        }
    }
    return 1;
}

static int ms_copy_refusals(ms_index *x, const ms_index *old, const ms_match *matches)
{
    if (!old->refusals) return 1;
    for (int i = 0; i < x->nfiles; ++i) {
        ms_file *f = &x->files[i];
        int o = matches[i].provider;
        if (!f->is_decl || o < 0) continue;
        const ms_file *previous = &old->files[o];
        if (!previous->refused || !f->blob || !previous->blob || strcmp(f->blob, previous->blob)) continue;
        if (previous->refused_body) {
            size_t len = previous->refused_len;
            unsigned char *copy = ms_alloc(x, len ? len : 1);
            if (!copy) return 0;
            memcpy(copy, previous->refused_body, len);
            f->refused_body = copy;
            f->refused_len = len;
        }
        f->refused = 1;
        x->refusals++;
    }
    return 1;
}

void sh_modserve_index_discard(sh_modserve_prepared *p)
{
    if (!p) return;
    ms_index_free(p->index);
    free(p->matches);
    free(p->removed);
    free(p);
    InterlockedDecrement(&g_preparing);
}

/* The read pin keeps immutable data alive without serializing readers or
 * publishers. The generation check also catches a recycled table address. */
static sh_modserve_prepared *ms_prepare_index(const char *root, int force, int boot, int switching)
{
    sh_modserve_prepared *p = calloc(1, sizeof *p);
    int ready = 0;
    if (!p) return NULL;
    AcquireSRWLockShared(&g_build_lock);
    InterlockedIncrement(&g_preparing);
    p->generation = g_index_generation;
    if (!root && g_index) root = g_index->root;
    if (root && (p->index = calloc(1, sizeof *p->index)) != NULL)
        p->index->root = _strdup(root);
    ReleaseSRWLockShared(&g_build_lock);
    __try {
        ms_index *x = p->index;
        if (!x || !x->root) __leave;
        x->switching = switching;
        x->restore_missing = !force;
        if (g_blob_rescan) g_blob_rescan();
        double t0 = ms_now_ms();
        if (!ms_scan_inventory(x, boot)) __leave;
        if (!force) {
            sh_modserve_read_begin();
            __try { ready = ms_same_index(x, g_index, 1); }
            __finally { sh_modserve_read_end(); }
            if (ready) {
                ms_index_free(x);
                p->index = NULL;
                ms_log("serving inventory unchanged; keeping the current index");
                __leave;
            }
        }
        if (!ms_build_private(x)) __leave;
        /* A worker restoring newly enabled rows only needs the staged
         * declarations for registry discovery, before publication. */
        if (!boot && x->boot) {
            ms_boot_drop(x);
            free(x->boot);
            x->boot = NULL;
        }
        x->build_ms = ms_now_ms() - t0;

        int stale, same = 0;
        const ms_index *old;
        AcquireSRWLockShared(&g_build_lock);
        stale = g_index_generation != p->generation;
        old = g_index;
        if (!force && old && !stale && old->nlayouts == x->nlayouts) {
            same = 1;
            for (int i = 0; same && i < old->nlayouts; ++i)
                same = old->layouts[i].preferences == x->layouts[i].preferences;
        }
        sh_modserve_read_begin();
        ReleaseSRWLockShared(&g_build_lock);
        __try {
            if (same) same = ms_same_index(x, old, 0);
            ready = stale || same || ((!old || ms_match_files(p, old, force)) &&
                                      ms_prepare_modules(x, force ? NULL : old));
        } __finally { sh_modserve_read_end(); }
        if (stale || same) {
            /* Releasing an entire table belongs on the worker, too. */
            ms_index_free(x);
            p->index = NULL;
        } else if (ready && !force) ms_prepare_registries(x);
    } __finally {
        if (!ready || AbnormalTermination()) sh_modserve_index_discard(p);
    }
    return ready ? p : NULL;
}

sh_modserve_prepared *sh_modserve_index_prepare(void)
{
    return ms_prepare_index(NULL, 0, 0, 0);
}

sh_modserve_prepared *sh_modserve_index_prepare_switch(void)
{
    return ms_prepare_index(NULL, 0, 0, 1);
}

/* Only the caller that wins publication reconciles with live game state.
 * Apply the current map and any refusals before comparing scoped bytes. */
static int ms_publish_locked(sh_modserve_prepared *p)
{
    ms_index *old = g_index, *x = p->index;
    if (old && !ms_copy_refusals(x, old, p->matches)) return 0;
    for (int i = 0; i < x->nlayouts; ++i) {
        ms_layout_row *row = &x->layouts[i];
        if (row->nsheets) row->preferences = sh_editor_sheets_preferences_key(row->sheets, row->nsheets);
    }
    AcquireSRWLockShared(&g_scope_lock);
    __try { (void)ms_scope_compute(x, 0); }
    __finally { ReleaseSRWLockShared(&g_scope_lock); }
    if (!x->scope_revision) return 0;
    if (old && (!ms_carry_forward(x, old, p->matches) || !ms_diff(x, old, p))) return 0;
    ms_req_index(x, old);
    ms_scope_log(x, old);
    x->prev = old;
    static volatile LONG published;
    x->publication = (unsigned)InterlockedIncrement(&published);
    InterlockedExchangePointer((void *volatile *)&g_index, x);
    sh_modserve_cancel_mesh();
    p->index = NULL;
    InterlockedIncrement(&g_skeleton_revision);
    if (!old || x->diff.added_rows || x->diff.changed_rows || x->diff.gone_rows)
        InterlockedIncrement(&g_row_revision);
    return 1;
}

int sh_modserve_index_commit(sh_modserve_prepared *p, int *changed)
{
    int published = 0, admitted = -1, skipped = 0, conflicts = 0, files = 0;
    double build_ms = 0;
    if (changed) *changed = 0;
    if (!p) return -1;
    int same_strings = p->same_strings;
    AcquireSRWLockExclusive(&g_build_lock);
    __try {
        if (p->generation != g_index_generation) admitted = -2;
        else if (!p->index || (published = ms_publish_locked(p)) != 0) {
            ++g_index_generation;
            const ms_index *x = g_index;
            admitted = x->admitted;
            skipped = x->nbundles - admitted;
            files = x->served_files;
            conflicts = x->conflicts;
            build_ms = x->build_ms;
        }
    } __finally {
        ReleaseSRWLockExclusive(&g_build_lock);
        sh_modserve_index_discard(p);
    }
    if (!published) return admitted;
    if (changed) *changed = 1;
    ms_log("index built in %.1f ms (%d bundles, %d files)%s%s", build_ms, admitted, files,
           skipped ? "; skipped bundles are listed above" : "",
           conflicts ? "; conflicts are listed above" : "");
    int outer = t_same_strings;
    t_same_strings = same_strings;
    __try {
        for (sh_modserve_index_link *l = g_index_links; l; l = l->next) if (l->fn) l->fn();
    } __finally { t_same_strings = outer; }
    return admitted;
}

/* Legacy callers request a fresh table and notification even if equivalent.
 * They have no retry protocol, so recapture the root after a racing commit. */
static int ms_rebuild(const char *root, int boot)
{
    int admitted;
    do {
        admitted = sh_modserve_index_commit(ms_prepare_index(root, 1, boot, 0), NULL);
    } while (admitted == -2);
    if (admitted < 0) ms_log("index refused: out of memory; the previous table stays");
    return admitted;
}

int sh_modserve_index_build(const char *mods_root)
{
    return mods_root ? ms_rebuild(mods_root, 0) : -1;
}

void sh_modserve_index_link_add(sh_modserve_index_link *link, sh_modserve_index_fn fn)
{
    sh_modserve_index_link *l, *tail = NULL;
    AcquireSRWLockExclusive(&g_index_link_lock);
    if (!fn) {
        for (l = g_index_links; l; l = tail) { tail = l->next; l->next = NULL; l->linked = 0; }
        g_index_links = NULL;
    } else {
        int known = 0;
        for (l = g_index_links; l; l = l->next) { if (l->fn == fn) known = 1; tail = l; }
        if (!known && link->linked) link->fn = fn;   /* the same call site, another function */
        else if (!known) {
            link->fn = fn;
            link->next = NULL;
            link->linked = 1;
            /* Appended whole: a publish walking the list sees it or not, never half. */
            if (tail) InterlockedExchangePointer((void *volatile *)&tail->next, link);
            else InterlockedExchangePointer((void *volatile *)&g_index_links, link);
        }
    }
    ReleaseSRWLockExclusive(&g_index_link_lock);
}

int sh_modserve_index_boot(void)
{
    /* The store's own root (modlibrary.c), in UTF-8 as the store writes it:
     * the ANSI code page cannot spell every profile path. */
    const char *root = sh_ms_root();
    if (!root) {
        ms_log("index empty: the user-data folder is unavailable");
        return 0;
    }
    int admitted;
    /* The product's index is map-scoped from its first table: no map is open
     * at boot, so no map-scoped shadow serves before a map lists it. */
    InterlockedExchange(&g_scope_on, 1);
    admitted = ms_rebuild(root, 1);
    if (admitted > 0) ms_boot_schedule();
    if (admitted >= 0) (void)sh_modserve_served_prune();
    return admitted;
}

int sh_modserve_index_rescan(void)
{
    int have_root;
    AcquireSRWLockShared(&g_build_lock);
    have_root = g_index && g_index->root[0];
    ReleaseSRWLockShared(&g_build_lock);
    return have_root ? ms_rebuild(NULL, 0) : sh_modserve_index_boot();
}

int sh_modserve_active(void)
{
    const ms_index *x;
    int active;
    sh_modserve_read_begin();
    x = g_index;
    active = x && (x->served_files > 0 || x->installed_layouts > 0);   /* a registry's synthetic file is not a mod's */
    sh_modserve_read_end();
    return active;
}
