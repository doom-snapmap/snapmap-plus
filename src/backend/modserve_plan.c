/* modserve_plan.c -- registration plan, resource watermark/attribution/holds and requirements apply. */
#include "modserve_internal.h"
#include "entitydef_layout.h"

/* ------------------------------------------------------------------ plan */

static int ms_need_blocks(const char *name)
{
    return !strncmp(name, "mods/", 5) || strstr(name, "/mods/") != NULL;
}

/* Register owned and product-derived declarations. A child can also bring in its campaign parent. */
#define MS_PLAN_PRODUCT_PROGRAMS 1
static int ms_product_planned(const ms_file *f)
{
    if (!f->product) return 0;
    if (!MS_PLAN_PRODUCT_PROGRAMS && (!_stricmp(f->ptype, "renderProg") || !_stricmp(f->ptype, "renderParm"))) return 0;
    return 1;
}

int ms_plannable(const ms_index *x, const ms_file *f)
{
    (void)x;
    return f->is_decl && !f->edit && (!ms_surface(f) || ms_product_planned(f)) && !f->is_shadow;
}

#ifdef SH_MODSERVE_TESTING
static unsigned g_parent_reads;
unsigned sh_modserve_test_parent_reads(void) { return g_parent_reads; }
#endif

/* A composition owns its inheritance. Ordinary files already had their engine spelling read by the index. */
const char *ms_decl_parent(const ms_file *f, char **temporary)
{
    size_t len = 0;
    const unsigned char *served = ms_body_of(f, &len);
    if (served) return *temporary = ms_top_inherit(served, len);
    PVOID volatile *slot = (PVOID volatile *)&f->disk_parent;
    char *parent = InterlockedCompareExchangePointer(slot, NULL, NULL);
    if (parent) return *parent ? parent : NULL;
#ifdef SH_MODSERVE_TESTING
    ++g_parent_reads;
#endif
    unsigned char *text = ms_file_raw(f, &len);
    if (!text) return NULL;
    char *read = ms_top_inherit(text, len);
    HeapFree(GetProcessHeap(), 0, text);
    parent = InterlockedCompareExchangePointer(slot, read ? read : ms_no_parent, NULL);
    if (!parent) return read;
    free(read);
    return *parent ? parent : NULL;
}

/* Register a supplied campaign parent before the engine parses its child. */
static int ms_campaign_parent(const ms_file *child, const ms_file *candidate, char **parent, int *read)
{
    char container[32];
    if (!candidate->is_restore || !candidate->is_decl || candidate->is_shadow || candidate->edit ||
        !child->ptype || !candidate->ptype || !candidate->pname || _stricmp(child->ptype, candidate->ptype)) return 0;
    if (!*read) {
        char *temporary = NULL;
        const char *name = ms_decl_parent(child, &temporary);
        *read = 1;
        *parent = temporary ? temporary : name ? _strdup(name) : NULL;
    }
    return *parent && !_stricmp(*parent, candidate->pname) &&
           sh_mb_stock_container(candidate->stock, NULL, container, sizeof container) &&
           !strcmp(container, "gameresources");
}

/* Map activation also registers campaign-only entityDefs, animWebs, md6Defs,
 * renderParms, renderProgs and tables before Editor preview or Play: below lifecycle
 * state 2, DeclFind(..., makeDefault=0) queries DeclSourceFind rather than the
 * existence probe, while material surfaces remain excluded (ADD-G6 / add-l11).
 * A material's register expression finds its terms that way (the term parser, VK
 * 0x141a046e0 / GL 0x141a20780: the renderParm manager, then the table manager, both
 * with makeDefault 0), so a campaign table no source names reads as "Bad term" and
 * the material that indexes it (`color2 c4flickertable[time * 2]`) parses to its default. */
static int ms_campaign_map_decl(const ms_file *candidate)
{
    char container[32];
    if (!candidate || !candidate->is_restore || !candidate->is_decl || candidate->is_shadow ||
        candidate->edit || candidate->is_sedef || !candidate->ptype || !candidate->pname) return 0;
    if (_stricmp(candidate->ptype, "entityDef") && _stricmp(candidate->ptype, "animWeb") &&
        _stricmp(candidate->ptype, "md6Def") && _stricmp(candidate->ptype, "renderParm") &&
        _stricmp(candidate->ptype, "renderProg") && _stricmp(candidate->ptype, "table")) return 0;
    return sh_mb_stock_container(candidate->stock, NULL, container, sizeof container) &&
           !strcmp(container, "gameresources");
}

/* A plan and its split parts can borrow this reason until the serving index retires. */
static const char *ms_need_reason(ms_need *need)
{
    PVOID volatile *slot = (PVOID volatile *)&need->blocked;
    char *prior = (char *)InterlockedCompareExchangePointer(slot, NULL, NULL);
    const char *format = need->file < 0 ? "needs %s '%s', which no installed mod provides" : "needs %s '%s', which is blocked";
    char *text;
    if (prior) return prior;
    text = sh_textf(format, need->type, need->name);
    if (!text) return need->file < 0 ? "needs a file no installed mod provides" : "needs a blocked decl";
    prior = (char *)InterlockedCompareExchangePointer(slot, text, NULL);
    if (!prior) return text;
    free(text);
    return prior;
}

static void ms_ready_add(uint64_t *heap, int *count, const ms_file *files, int index)
{
    uint64_t key = (uint64_t)(unsigned)files[index].rank << 32 | (unsigned)index;
    int pos = (*count)++;
    while (pos > 0 && key < heap[(pos - 1) / 2]) {
        heap[pos] = heap[(pos - 1) / 2];
        pos = (pos - 1) / 2;
    }
    heap[pos] = key;
}

static int ms_ready_take(uint64_t *heap, int *count)
{
    int first = (int)(uint32_t)heap[0], pos = 0;
    uint64_t last = heap[--*count];
    while (pos < *count / 2) {
        int child = 2 * pos + 1;
        if (child + 1 < *count && heap[child + 1] < heap[child]) ++child;
        if (heap[child] >= last) break;
        heap[pos] = heap[child];
        pos = child;
    }
    heap[pos] = last;
    return first;
}

typedef struct ms_plan_node {
    const ms_file *source;
    const char *blocked;
    size_t first;
    int pending, state;
} ms_plan_node;
typedef struct ms_plan_edge { size_t next; int dependent; } ms_plan_edge;

/* Release only the dependents of each chosen step. Equal ranks keep manifest order, including cycle breaks. */
static int ms_order_plan(const ms_index *x, ms_plan_node *nodes, int *queue, int count, int *order)
{
    uint64_t *ready = (uint64_t *)calloc((size_t)count + 1, sizeof *ready);
    ms_plan_edge *edges;
    size_t capacity = 0, used = 0;
    int i, nready = 0, fallback = 0, rank, n = 0;
    for (i = 0; i < count; ++i) capacity += (size_t)nodes[queue[i]].source->need_count;
    edges = (ms_plan_edge *)calloc(capacity + 1, sizeof *edges);
    if (!ready || !edges) { free(ready); free(edges); return -1; }
    for (i = 0; i < count; ++i) {
        int index = queue[i], k;
        const ms_file *file = nodes[index].source;
        for (k = 0; k < file->need_count; ++k) {
            int parent = x->needs[file->need_first + k].file;
            if (parent < 0 || parent == index || !nodes[parent].state) continue;
            ++nodes[index].pending;
            edges[++used].dependent = index;
            edges[used].next = nodes[parent].first;
            nodes[parent].first = used;
        }
        if (!nodes[index].pending) ms_ready_add(ready, &nready, x->files, index);
    }
    for (rank = 0; rank <= SH_MODSERVE_RANK_MAX; ++rank)
        for (i = 0; i < x->nfiles; ++i)
            if (nodes[i].state && x->files[i].rank == rank) queue[n++] = i;
    for (i = 0; i < count; ++i) {
        int best;
        size_t edge;
        if (nready) best = ms_ready_take(ready, &nready);
        else {
            while (nodes[queue[fallback]].state == 2) ++fallback;
            best = queue[fallback++];
        }
        nodes[best].state = 2;
        order[i] = best;
        for (edge = nodes[best].first; edge; edge = edges[edge].next) {
            int dep = edges[edge].dependent;
            if (nodes[dep].state == 1 && --nodes[dep].pending == 0)
                ms_ready_add(ready, &nready, x->files, dep);
        }
    }
    free(edges); free(ready);
    return count;
}

/* Collect `roots` and the closure of bundle-provided decls they need into an
 * ordered plan. */
int ms_plan_from(const ms_index *x, const unsigned char *root_mark, int persist_sedefs,
                        sh_modserve_plan *out)
{
    ms_plan_node *nodes = NULL;
    int *queue = NULL, *order = NULL;
    int nq = 0, qh = 0, i, k, changed, n = 0, nf = x->nfiles;
    memset(out, 0, sizeof *out);
    nodes = (ms_plan_node *)calloc((size_t)nf + 1, sizeof *nodes);
    queue = (int *)malloc(sizeof(int) * ((size_t)nf + 1));
    if (!nodes || !queue) goto oom;
    for (i = 0; i < nf; ++i)
        if (root_mark[i] && ms_scoped(x, i) >= 0) { nodes[i].state = 1; queue[nq++] = i; }
    /* Every step's needs are those of the build that serves its path for the
     * open map (ms_serving_file); a step is still named by the path's winner. */
    while (qh < nq) {
        int at = queue[qh++];
        const ms_file *f = ms_serving_file(x, at);
        char *parent = NULL;
        int read = 0;
        nodes[at].source = f;
        for (k = 0; k < f->need_count; ++k) {
            ms_need *nd = &x->needs[f->need_first + k];
            int p = nd->file;
            if (p < 0 || ms_scoped(x, p) < 0) {
                if (!nodes[at].blocked && (ms_need_blocks(nd->name) || (p >= 0 && x->files[p].product)))
                    nodes[at].blocked = ms_need_reason(nd);
                continue;
            }
            if (!nodes[p].state && (ms_plannable(x, &x->files[p]) ||
                ms_campaign_parent(f, ms_serving_file(x, p), &parent, &read) ||
                (!persist_sedefs && ms_campaign_map_decl(ms_serving_file(x, p))))) {
                nodes[p].state = 1;
                queue[nq++] = p;
            }
        }
        free(parent);
    }
    /* Blocked needs propagate to dependents. */
    do {
        changed = 0;
        for (i = 0; i < nf; ++i) {
            const ms_file *f = nodes[i].source;
            if (!f || nodes[i].blocked) continue;
            for (k = 0; k < f->need_count; ++k) {
                ms_need *nd = &x->needs[f->need_first + k];
                int p = nd->file;
                if (p >= 0 && nodes[p].blocked) {
                    nodes[i].blocked = ms_need_reason(nd);
                    changed = 1;
                    break;
                }
            }
        }
    } while (changed);
    /* Order: dependencies first, then rank, then manifest order. */
    order = (int *)calloc((size_t)nq + 1, sizeof *order);
    if (!order || (n = ms_order_plan(x, nodes, queue, nq, order)) < 0) goto oom;
    out->steps = ms_steps_alloc(n);
    if (!out->steps) goto oom;
    for (i = 0; i < n; ++i) {
        const ms_file *f = &x->files[order[i]];
        sh_modserve_step *s = &out->steps[i];
        s->type = f->ptype;
        s->name = f->pname;
        s->reg_path = f->reg;
        s->bundle_id = x->bundles[f->bundle].id;
        s->rank = f->rank;
        /* A palette row must survive Play. Its dependencies can load successfully at their native lifetime. */
        s->persist = f->is_sedef && persist_sedefs ? 1 : (persist_sedefs || f->editor_closure) ? 2 : 0;
        s->shadow = f->is_shadow;
        s->blocked = nodes[order[i]].blocked;
        s->file = order[i];
        if (s->blocked) out->blocked++;
    }
    out->count = n;
    free(nodes); free(queue); free(order);
    return n;
oom:
    free(nodes); free(queue); free(order);
    memset(out, 0, sizeof *out);
    return -1;
}

/* Keep the row, its entity definition, inspectors, icons and shader bindings.
 * Private rigs need a registered source for the editor's first lookup. The
 * engine can parse these on demand. Retain all validated source names:
 * an indirect reference resolved during a native parse must not turn
 * into a permanent default just because its first load was deferred. */
static void ms_catalog_plan(const ms_index *x, sh_modserve_plan *plan, unsigned char *mark)
{
    if (plan->blocked) return;
    memset(mark, 0, x->nfiles);
    for (int i = 0; i < plan->count; ++i) {
        const sh_modserve_step *s = &plan->steps[i];
        const ms_file *f = ms_serving_file(x, s->file);
        const ms_bundle *b = &x->bundles[f->bundle];
        if (!b->root_build || b->place || f->refresh || f->withdrawn ||
            (b->req_text && !ms_preview_gates(b)) || f->is_sedef ||
            !_strnicmp(s->type, "snapPropertyInspector", 21) ||
            !_stricmp(s->type, "renderParm") || !_stricmp(s->type, "renderProg"))
            mark[s->file] = 1;
        if (!f->is_sedef) continue;
        for (int k = 0; k < f->need_count; ++k) {
            int p = x->needs[f->need_first + k].file;
            if (p < 0 || mark[p] || !x->files[p].is_decl) continue;
            const char *type = x->files[p].ptype;
            if (!ms_is_type(type, "md6Def") && !ms_is_type(type, "animWeb") && !ms_is_type(type, "fx"))
                mark[p] = 1;
        }
    }
    /* Parse parents of the eager rows with them, in dependency order. */
    for (int i = plan->count - 1; i >= 0; --i) {
        const sh_modserve_step *s = &plan->steps[i];
        if (mark[s->file] != 1) continue;
        const ms_file *f = ms_serving_file(x, s->file);
        for (int k = 0; k < f->need_count; ++k) {
            int p = x->needs[f->need_first + k].file;
            if (p < 0 || mark[p] || !x->files[p].is_decl) continue;
            if (ms_is_type(x->files[p].ptype, s->type)) mark[p] = 1;
        }
    }
    for (int i = 0; i < plan->count; ++i)
        plan->steps[i].source_only = mark[plan->steps[i].file] != 1;
}

static int ms_plan_rows(sh_modserve_plan *out, int validator, int preview)
{
    const ms_index *x;
    unsigned char *mark;
    int i, r;
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
    mark = (unsigned char *)calloc((size_t)x->nfiles + 1, 1);
    if (!mark) { sh_modserve_read_end(); return -1; }
    for (i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        /* The validator's real palette pass already keeps the models
         * these rows need. Include stock meshes and animation graphs when the
         * same preview permissions are available. Keep unrelated stock
         * and all gameplay-only sources on the map plan. */
        if (preview && f->served && f->editor_dependency && ms_surface(f) &&
            f->ptype && (!_stricmp(f->ptype, "md6Def") || !_stricmp(f->ptype, "animWeb"))) {
            int at = ms_scoped(x, i);
            if (at >= 0) {
                const ms_file *pick = &x->files[at];
                const ms_bundle *b = &x->bundles[pick->bundle];
                if (b->root_build && b->has_rows && ms_preview_gates(b) && ms_campaign_map_decl(pick))
                    mark[i] = 1;
            }
        }
        if (!f->served || !f->is_sedef || !ms_plannable(x, f)) continue;
        int use = ms_scoped(x, i);
        if (use >= 0 && (x->bundles[x->files[use].bundle].root_build ||
                         (validator && sh_modserve_scope_enabled()))) mark[i] = 1;
    }
    r = ms_plan_from(x, mark, 1, out);
    if (preview && r > 0) ms_catalog_plan(x, out, mark);
    free(mark);
    sh_modserve_read_end();
    return r;
}

int sh_modserve_plan_editor(sh_modserve_plan *out) { return ms_plan_rows(out, 0, 0); }
int sh_modserve_plan_palette(sh_modserve_plan *out) { return ms_plan_rows(out, 1, 0); }
int sh_modserve_plan_preview(sh_modserve_plan *out) { return ms_plan_rows(out, 1, 1); }

/* The bundle at `hash`, the hash half of the row resolver (ms_row_build): the root's folder at that hash, else the
 * content cache's composition of that hash (modcache.h), which a pinned row names and no other folder carries. */
int ms_bundle_by_hash(const ms_index *x, const char *hash, int admitted_only)
{
    int i, round, at = -1;
    if (!x || !hash) return -1;
    for (round = 0; at < 0 && round < 2; ++round)
        for (i = 0; at < 0 && i < x->nbundles; ++i) {
            const ms_bundle *b = &x->bundles[i];
            if (!b->hash || _stricmp(b->hash, hash) || (admitted_only && !b->admitted)) continue;
            if (round == 0 ? b->place != NULL : (!b->place || strcmp(b->place, SH_MODSERVE_CONTENT))) continue;
            at = i;
        }
    return at;
}

/* A build to describe, not to serve (bundle scope and state, the logs that
 * name a build once): the folder the resolver names, else any folder that
 * holds that build. */
int ms_bundle_describe(const ms_index *x, const char *hash, int admitted_only)
{
    int i = ms_bundle_by_hash(x, hash, admitted_only);
    for (int k = 0; i < 0 && x && hash && k < x->nbundles; ++k) {
        const ms_bundle *b = &x->bundles[k];
        if (b->hash && !_stricmp(b->hash, hash) && (!admitted_only || b->admitted)) i = k;
    }
    return i;
}

int sh_modserve_plan_bundles(const char *const *bundle_hashes, int n, sh_modserve_plan *out, int *unknown)
{
    const ms_index *x;
    unsigned char *mark;
    int i, r, missing = 0;
    if (unknown) *unknown = 0;
    if (!out) return -1;
    memset(out, 0, sizeof *out);
    if (n <= 0 || !bundle_hashes) { if (unknown && n > 0) *unknown = n; return 0; }
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); if (unknown && n > 0) *unknown = n; return 0; }
    mark = (unsigned char *)calloc((size_t)x->nfiles + 1, 1);
    if (!mark) { sh_modserve_read_end(); return -1; }
    for (i = 0; i < n; ++i) {
        int b = ms_bundle_by_hash(x, bundle_hashes[i], 1), k;
        if (b < 0) { missing++; continue; }
        for (k = x->bundles[b].first_file; k < x->bundles[b].first_file + x->bundles[b].file_count; ++k) {
            const ms_file *f = &x->files[k];
            int use = k;
            if (!f->served) {
                /* Another build of the same key is the path's static winner:
                 * the step registers the name, and the provider serves it the
                 * bytes of the build this map declares (ms_scope_compute). */
                int w = ms_find(x->slots, x->mask, f->request);
                if (w < 0 || strcmp(x->bundles[x->files[w].bundle].id, x->bundles[b].id)) continue;
                use = w;
            }
            f = &x->files[use];
            {
                const ms_file *sf = ms_serving_file(x, use);
                if (f->served && !f->is_sedef &&
                    (ms_plannable(x, f) ||
                     ((x->bundles[b].place != NULL || sf->is_closure) && ms_campaign_map_decl(sf))))
                    mark[use] = 1;
            }
        }
    }
    r = ms_plan_from(x, mark, 0, out);
    free(mark);
    sh_modserve_read_end();
    if (unknown) *unknown = missing;
    return r;
}

LONG sh_modserve_row_revision(void)
{
    return InterlockedCompareExchange(&g_row_revision, 0, 0);
}

long sh_modserve_skeleton_revision(void) { return InterlockedCompareExchange(&g_skeleton_revision, 0, 0); }

void sh_modserve_palette_rebuilt(void)
{
    ++g_palette_pass;
    ms_retired_rows_rebuilt();
}

/* The map validator uses the built palette. A launch can register a declaration without adding its row. */
int sh_modserve_map_rows_sync(const char *const *bundle_hashes, int n, const sh_modserve_palette_ops *ops,
                              sh_modserve_rows_sync *out)
{
    const ms_index *x;
    unsigned char *cand = NULL;
    int i, k, r = 0;
    sh_modserve_rows_sync res;
    memset(&res, 0, sizeof res);
    res.rows_before = res.rows_after = -1;
    if (out) *out = res;
    if (n <= 0 || !bundle_hashes) return 0;
    if (!ops || !ops->palette_ready || !ops->in_palette || !ops->rebuild) return -1;
    InterlockedIncrement(&g_readers);
    x = g_index;
    if (!x || !x->nfiles) goto done;
    cand = (unsigned char *)calloc((size_t)x->nfiles + 1, 1);
    if (!cand) { r = -1; goto done; }
    for (i = 0; i < n; ++i) {
        int b = ms_bundle_by_hash(x, bundle_hashes[i], 1);
        if (b < 0) continue;
        for (k = x->bundles[b].first_file; k < x->bundles[b].first_file + x->bundles[b].file_count; ++k) {
            const ms_file *f = &x->files[k];
            int use = k;
            if (!f->served) {
                int w = ms_find(x->slots, x->mask, f->request);
                if (w < 0 || strcmp(x->bundles[x->files[w].bundle].id, x->bundles[b].id)) continue;
                use = w;
            }
            f = &x->files[use];
            if (f->served && f->is_sedef && ms_plannable(x, f) && !cand[use]) { cand[use] = 1; res.rows++; }
        }
    }
    /* No palette yet: the first editor entry's build registers every row. */
    if (!res.rows || ops->palette_ready(ops->context) != 1) goto done;
    for (i = 0; i < x->nfiles; ++i) {
        if (!cand[i]) continue;
        ms_file *f = &x->files[i];
        if (f->reg_state < 0 || f->palette_checked == g_palette_pass) { cand[i] = 0; continue; }
        if (ops->in_palette(ops->context, f->pname) == 1) {
            f->palette_checked = g_palette_pass;
            cand[i] = 0;
            continue;
        }
        cand[i] = 2;
        res.missing++;
    }
    if (!res.missing) goto done;
    /* Once per call: the rebuild's editor pass registers the rows (and the
     * closure they need) before the builder runs. */
    res.rebuild = ops->rebuild(ops->context, &res.rows_before, &res.rows_after);
    r = 1;
    if (res.rebuild == 1)
        for (i = 0; i < x->nfiles; ++i) {
            if (cand[i] != 2) continue;
            if (x->files[i].reg_state == 1) {
                res.registered++;
                x->files[i].palette_checked = g_palette_pass;
            }
            if (ops->in_palette(ops->context, x->files[i].pname) == 1) res.admitted++;
        }
done:
    free(cand);
    InterlockedDecrement(&g_readers);
    if (out) *out = res;
    return r;
}

/* Steps for a plan; the plan holds its table until sh_modserve_plan_free. */
sh_modserve_step *ms_steps_alloc(int n)
{
    sh_modserve_step *s = (sh_modserve_step *)calloc((size_t)(n > 0 ? n : 1), sizeof(sh_modserve_step));
    if (s) InterlockedIncrement(&g_plans_alive);
    return s;
}

void sh_modserve_plan_free(sh_modserve_plan *plan)
{
    if (!plan) return;
    if (plan->steps) InterlockedDecrement(&g_plans_alive);
    free(plan->steps);
    memset(plan, 0, sizeof *plan);
}

/* The bytes a file serves (HeapAlloc'd), composed or from disk. */
static unsigned char *ms_file_bytes(const ms_file *f, size_t *len)
{
    unsigned char *b;
    const unsigned char *body;
    size_t blen = 0;
    *len = 0;
    if ((body = ms_body_of(f, &blen)) != NULL) {
        b = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, blen ? blen : 1u);
        if (b) { memcpy(b, body, blen); *len = blen; }
        return b;
    }
    return ms_file_raw(f, len);
}

/* An editor preview may request the original model only for a bundle that explicitly supplied its bytes and
 * declared the matching resource requirement. The open map keeps its own settings. */
static int ms_owns_preview_model(const ms_index *x, const ms_file *web, const ms_file *model)
{
    const ms_bundle *owner = &x->bundles[web->bundle];
    int i;
    if (sh_modserve_scope_mode_get() != SH_MODSERVE_MODE_EDITOR || !owner->admitted || owner->req_lost_to ||
        !owner->req_off || !model->blob) return 0;
    for (i = 0; i < owner->req_ncvars; ++i)
        if (!_stricmp(owner->req_cvars[i].name, "g_useResourceBlackList") &&
            sh_map_cvar_same(owner->req_cvars[i].value, "0")) break;
    if (i == owner->req_ncvars) return 0;
    for (i = owner->first_file; i < owner->first_file + owner->file_count; ++i) {
        const ms_file *file = &x->files[i];
        if (ms_surface(file) && !file->withdrawn && file->blob && !strcmp(file->blob, model->blob) &&
            !strcmp(file->request, model->request)) return 1;
    }
    return 0;
}

/* Native animWeb parsing uses DeclFind without makeDefault. A strict load must resolve each model before
 * parsing the web. A non-strict check may also use the registry and archives for ordinary game models. */
static int ms_animweb_unresolved(const ms_index *x, const ms_file *f, const sh_modserve_engine_ops *ops,
                                 int strict, char **model)
{
    size_t len = 0;
    unsigned char *text = ms_file_bytes(f, &len);
    mc_lex l;
    mc_tok t;
    int found = 0;
    *model = NULL;
    if (!text) return 0;
    l.t = (const char *)text;
    l.len = len;
    l.pos = 0;
    while (!found && (t = mc_next(&l)).kind != MC_END) {
        /* modelInfos { "<md6>" "<alias>" ... } and models { "<md6>" ... } */
        int pairs;
        if (t.kind != MC_WORD) continue;
        if (t.n == 10 && !_strnicmp(t.p, "modelInfos", 10)) pairs = 1;
        else if (t.n == 6 && !_strnicmp(t.p, "models", 6)) pairs = 0;
        else continue;
        if (mc_next(&l).kind != MC_LB) continue;
        for (;;) {
            mc_tok m = mc_next(&l), v;
            char *name, *key;
            int p, engine, resolved = 0;
            if (m.kind == MC_RB || m.kind == MC_END || m.kind == MC_BAD) break;
            if (m.kind != MC_STR) continue;
            if (pairs) {
                v = mc_peek(&l);
                if (v.kind != MC_STR) continue;
                mc_next(&l);
            }
            if (m.n < 3 || !(name = sh_textn(m.p + 1, m.n - 2))) continue;
            ms_lower(name);
            key = sh_textf("md6def\x01%s", name);
            p = key ? ms_find(x->pslots, x->pmask, key) : -1;
            free(key);
            if (p >= 0 && x->files[p].served && !x->files[p].withdrawn && ms_scoped(x, p) >= 0) {
                const ms_file *provider = ms_serving_file(x, p);
                resolved = 1;
                /* Private models have their own plan step. A stock surface supplies bytes without
                 * publishing a source. An animWeb's native DeclFind may still miss that name. */
                if (ms_surface(provider) && ops->decl_found && ops->decl_found(ops->context, "md6Def", name) == 0) {
                    unsigned state = 0, lifetime = 0;
                    resolved = 0;
                    if (!ops->held || ops->held(ops->context, "md6Def", name, &state, &lifetime) == 0) {
                        int source = ops->source_registered(ops->context, "md6Def", name);
                        if (source == 0 && ops->register_file &&
                            ops->register_file(ops->context, "md6Def", name, provider->reg)) {
                            source = 1;
                            resolved = ops->decl_found(ops->context, "md6Def", name) == 1;
                        }
                        if (!resolved && source == 1 && ops->held && ops->find_supplied_model &&
                            ms_owns_preview_model(x, f, provider) &&
                            ops->held(ops->context, "md6Def", name, &state, &lifetime) == 0) {
                            resolved = ops->find_supplied_model(ops->context, name) == 1;
                            ms_log("animWeb '%s': scoped lookup of supplied md6Def '%s' %s",
                                   f->pname, name, resolved ? "resolved" : "missed");
                        }
                    }
                }
            } else {
                engine = ops->decl_found ? ops->decl_found(ops->context, "md6Def", name) : -1;
                if (engine == 1) resolved = 1;
                if (!resolved && (engine != 0 || !strict)) {
                    if (ops->source_registered(ops->context, "md6Def", name) != 0) resolved = 1;
                    else if (ops->stock_exists) {
                        char *request = sh_textf("generated/decls/md6def/%s.decl", name);
                        if (request && ops->stock_exists(ops->context, request) != 0) resolved = 1;
                        free(request);
                    }
                }
            }
            if (resolved) { free(name); continue; }
            *model = name;
            found = 1;
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, text);
    return found;
}

int sh_modserve_animweb_check(const char *request, const sh_modserve_engine_ops *ops, char **model)
{
    const ms_index *x = NULL;
    const ms_file *f;
    int r = -1;
    if (!model) return -1;
    *model = NULL;
    if (!ops || !ops->source_registered) return -1;
    sh_modserve_read_begin();
    f = ms_lookup_file(&x, request);
    if (f && f->is_decl && f->ptype && !_stricmp(f->ptype, "animWeb"))
        r = ms_animweb_unresolved(x, f, ops, 1, model);
    sh_modserve_read_end();
    return r;
}

static void ms_refuse_file(ms_index *x, ms_file *f)
{
    AcquireSRWLockExclusive(&g_build_lock);
    AcquireSRWLockShared(&g_scope_lock);
    __try {
        f->refused_body = ms_original_body(f, &f->refused_len);
        if (!f->refused) x->refusals++;
        f->refused = 1;
        if (ms_update_refusals(x)) {
            (void)ms_scope_compute(x, 1);
            InterlockedIncrement(&g_refusal_version);
        }
    } __finally {
        ReleaseSRWLockShared(&g_scope_lock);
        ReleaseSRWLockExclusive(&g_build_lock);
    }
}

/* Prefer the directly affected entity's name over the model or animation file in the player notice. */
static int ms_refusal_notice(const ms_index *x, const ms_file *f)
{
    const ms_file *entity = NULL;
    const char *leaf;
    char *title;
    int i, k, cause = (int)(f - x->files) + 1, direct = 0;
    for (i = 0; i < x->nfiles && !direct; ++i) {
        const ms_file *g = &x->files[i];
        if (g->refusal_cause != cause || g->stock_fallback == 1 || !ms_is_type(g->ptype, "entityDef") ||
            !g->pname || (!g->served && g->alt_of < 0) || g->edit) continue;
        if (!entity) entity = g;
        if (g == f) { entity = g; break; }
        for (k = 0; k < g->need_count; ++k) {
            int p = x->needs[g->need_first + k].file;
            if (p >= 0 && ms_refusal_provider(x, g, p) == cause - 1) { entity = g; direct = 1; break; }
        }
    }
    if (!entity) return 0;
    leaf = strrchr(entity->pname, '/');
    leaf = leaf ? leaf + 1 : entity->pname;
    title = sh_textn(leaf, strlen(leaf));
    if (!title) return 0;
    for (i = 0; title[i]; ++i) {
        if (title[i] == '_') title[i] = ' ';
        else if (!i || title[i - 1] == ' ') title[i] = (char)toupper((unsigned char)title[i]);
    }
    ms_console("%s in %s could not load. Fix %s in %s and press Refresh.", title,
               ms_label(&x->bundles[entity->bundle]), f->path ? f->path : f->request, ms_label(&x->bundles[f->bundle]));
    free(title);
    return 1;
}

int sh_modserve_withdraw(const char *request, const char *type, const char *name, const char *why)
{
    const ms_index *x = NULL;
    ms_file *f;
    const char *bundle;
    int res = 0;
    sh_modserve_read_begin();
    f = (ms_file *)ms_lookup_file(&x, request);
    if (f) {
        bundle = x->bundles[f->bundle].id;
        ms_refuse_file((ms_index *)x, f);
        ms_log("withdrawn: %s '%s' (%s): %s", type ? type : "?", name ? name : request, bundle, why ? why : "");
        if (!ms_refusal_notice(x, f)) ms_console("%s: %s was not loaded: %s. Fix the file and press Refresh in the Mods tab.",
                   ms_label(&x->bundles[f->bundle]), f->path ? f->path : f->request, why ? why : "the game could not use it");
        res = (int)f->withdrawn;
    }
    sh_modserve_read_end();
    return res;
}

int sh_modserve_error_names_decl(const char *text, const char *type, const char *name)
{
    char *hay, *needle;
    size_t i;
    int named;
    if (!text || !type || !name || !text[0]) return 0;
    needle = sh_textf("decls/%s/%s.decl", type, name);
    hay = _strdup(text);
    if (!needle || !hay) { free(needle); free(hay); return 0; }
    for (i = 0; needle[i]; ++i) needle[i] = needle[i] == '\\' ? '/' : (char)ms_fold(needle[i]);
    for (i = 0; hay[i]; ++i) hay[i] = hay[i] == '\\' ? '/' : (char)ms_fold(hay[i]);
    named = strstr(hay, needle) != NULL;
    free(needle);
    free(hay);
    return named;
}

/* ------------------------------------------------------------------ resource watermark */

#define MS_RL_NAME    0x10
#define MS_RL_NEXT    0x18
#define MS_RL_ENTRIES 0x20
#define MS_RL_COUNT   0x28
#define MS_RL_TYPE    0x08
#define MS_RES_LEVEL  0x28
#define MS_RES_NAME   0x08
#define MS_RES_LIST   0x10
#define MS_RES_STATE  0x2c
#define MS_RES_FAILED  0x01   /* +0x2c bit 0: the load failed */
#define MS_RES_DEFAULT 0x04   /* +0x2c bit 2: the engine made a default (a failed read, GenericLoad) */
#define MS_RL_MAX_LISTS   4096
#define MS_RL_MAX_ENTRIES (1 << 22)

/* Visit every resource: fn(context, list, resource). 1 when the walk completed. */
typedef void (*ms_res_fn)(void *context, const unsigned char *list, unsigned char *res);
/* The engine's resource lock: list add, remove and find run
 * under one CRITICAL_SECTION, and list add swap-removes and grows the entry
 * array, so a walk takes it. `g_res_lock` is the address of the static struct
 * whose first qword is the CRITICAL_SECTION pointer (VK RVA 0x5D79238, GL
 * 0x467E8B8 on 13954591); the section is recursive on one thread. */
static void *volatile g_res_lock;

void sh_modserve_set_resource_lock(void *lock) { InterlockedExchangePointer((PVOID volatile *)&g_res_lock, lock); }

static CRITICAL_SECTION *ms_res_lock(void)
{
    void *lk = InterlockedCompareExchangePointer((PVOID volatile *)&g_res_lock, NULL, NULL);
    CRITICAL_SECTION *cs = NULL;
    if (!lk) return NULL;
    __try { cs = *(CRITICAL_SECTION *const *)lk; } __except (EXCEPTION_EXECUTE_HANDLER) { cs = NULL; }
    return cs;
}

typedef int (*ms_list_fn)(void *context, const unsigned char *list, unsigned char *const *entries, size_t count);

char *sh_modserve_resource_names(const void *list)
{
    const unsigned char *l = (const unsigned char *)list;
    CRITICAL_SECTION *cs = ms_res_lock();
    ms_text names = {0};
    if (!l || !cs) return NULL;
    EnterCriticalSection(cs);
    __try {
        const unsigned char *const *entries = *(const unsigned char *const *const *)(l + MS_RL_ENTRIES);
        int count = *(const int *)(l + MS_RL_COUNT);
        for (int i = 0; entries && i < count && !names.oom; ++i) {
            const char *name = entries[i] ? *(const char *const *)(entries[i] + MS_RES_NAME) : NULL;
            if (!name || !*name) continue;
            ms_text_put(&names, name, strlen(name));
            ms_text_put(&names, "\n", 1);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LeaveCriticalSection(cs);
        free(names.p);
        ms_log("could not read the resource names for the entity Inherit list");
        return NULL;
    }
    LeaveCriticalSection(cs);
    if (names.oom) { free(names.p); return NULL; }
    return names.p;
}

static int ms_list_walk(const void *head_slot, ms_list_fn fn, void *context, unsigned *lists)
{
    int ok = 0;
    unsigned nl = 0;
    CRITICAL_SECTION *cs;
    if (lists) *lists = 0;
    if (!head_slot) return 0;
    cs = ms_res_lock();
    if (cs) EnterCriticalSection(cs);
    __try {
        const unsigned char *l = *(const unsigned char *const *)head_slot;
        size_t total = 0;
        for (; l && nl < MS_RL_MAX_LISTS; l = *(const unsigned char *const *)(l + MS_RL_NEXT), nl++) {
            unsigned char *const *entries = *(unsigned char *const *const *)(l + MS_RL_ENTRIES);
            int count = *(const int *)(l + MS_RL_COUNT);
            if (count < 0 || count > MS_RL_MAX_ENTRIES || (count && !entries)) break;
            total += (size_t)count;
            if (total > MS_RL_MAX_ENTRIES) break;
            if (!fn(context, l, entries, (size_t)count)) break;
        }
        ok = !l;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    if (cs) LeaveCriticalSection(cs);
    if (lists) *lists = nl;
    return ok;
}

typedef struct ms_res_visit {
    ms_res_fn fn;
    void *context;
    sh_modserve_list_filter include;
    void *filter_context;
    unsigned name_offset;
} ms_res_visit;

static int ms_visit_entries(void *context, const unsigned char *list, unsigned char *const *entries, size_t n)
{
    const ms_res_visit *v = context;
    if (v->include && !v->include(*(const char *const *)(list + v->name_offset), v->filter_context)) return 1;
    for (size_t i = 0; i < n; ++i) if (entries[i]) v->fn(v->context, list, entries[i]);
    return 1;
}

static int ms_res_walk_filtered(const void *head_slot, ms_res_fn fn, void *context, unsigned *lists,
                                sh_modserve_list_filter include, void *filter_context, unsigned name_offset)
{
    ms_res_visit visit = { fn, context, include, filter_context, name_offset };
    return ms_list_walk(head_slot, ms_visit_entries, &visit, lists);
}

static int ms_res_walk(const void *head_slot, ms_res_fn fn, void *context, unsigned *lists)
{
    return ms_res_walk_filtered(head_slot, fn, context, lists, NULL, NULL, MS_RL_NAME);
}

#define MS_KEPT_MAX  (1u << 20)
#define MS_PAIRS_MAX (1u << 20)
typedef struct ms_aset { uintptr_t *slot; size_t cap, n; } ms_aset;
typedef struct ms_pair { uintptr_t parent, child; } ms_pair;
static ms_aset g_kept;
static ms_pair *g_pairs;
static size_t g_pairs_cap, g_pairs_n;
static int g_attrib_full;
static unsigned g_attrib_raised_at_load;

static size_t ms_aset_at(const uintptr_t *slot, size_t cap, uintptr_t key)
{
    size_t i = (size_t)((key >> 4) * 0x9E3779B97F4A7C15ull) & (cap - 1);
    while (slot[i] && slot[i] != key) i = (i + 1) & (cap - 1);
    return i;
}

static int ms_aset_has(const ms_aset *s, uintptr_t key)
{
    return key && s->cap && s->slot[ms_aset_at(s->slot, s->cap, key)] == key;
}

/* 1 added, 0 already there, -1 the bound or memory refused it. */
static int ms_aset_add(ms_aset *s, uintptr_t key, size_t max)
{
    size_t i;
    if (!key) return 0;
    if ((s->n + 1) * 2 > s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 4096, j;
        uintptr_t *slot;
        if (s->n >= max) return ms_aset_has(s, key) ? 0 : -1;
        slot = (uintptr_t *)calloc(cap, sizeof *slot);
        if (!slot) return ms_aset_has(s, key) ? 0 : -1;
        for (j = 0; j < s->cap; ++j)
            if (s->slot[j]) slot[ms_aset_at(slot, cap, s->slot[j])] = s->slot[j];
        free(s->slot);
        s->slot = slot;
        s->cap = cap;
    }
    i = ms_aset_at(s->slot, s->cap, key);
    if (s->slot[i]) return 0;
    s->slot[i] = key;
    s->n++;
    return 1;
}

static void ms_aset_free(ms_aset *s)
{
    free(s->slot);
    memset(s, 0, sizeof *s);
}

/* Resources whose last load ran with a map heap selected (sh_modserve_attrib_enter with heap != 0): what the
 * load allocated with the current heap (an MD6 skeleton's joints, VK 0x1416d0770 at +0x40) belongs to that
 * heap, which the next map load releases whatever the resource's level. No keep raises one; the purge and the
 * next load recreate it whole. A load in process heap 0 clears the mark. */
static ms_aset g_mapheap;
static unsigned g_left_n;
static char g_left_first[300];

/* Linear-probing delete: shift the run back over the hole. */
static void ms_aset_del(ms_aset *s, uintptr_t key)
{
    size_t i, j, k;
    if (!key || !s->cap) return;
    i = ms_aset_at(s->slot, s->cap, key);
    if (s->slot[i] != key) return;
    s->slot[i] = 0;
    s->n--;
    for (j = (i + 1) & (s->cap - 1); s->slot[j]; j = (j + 1) & (s->cap - 1)) {
        k = (size_t)((s->slot[j] >> 4) * 0x9E3779B97F4A7C15ull) & (s->cap - 1);
        if ((j > i && (k <= i || k > j)) || (j < i && (k <= i && k > j))) {
            s->slot[i] = s->slot[j];
            s->slot[j] = 0;
            i = j;
        }
    }
}

/* Both renderers destroy and rebuild decal atlas entries when resetting the atlas. */
static const char *ms_resource_type(const unsigned char *res)
{
    const unsigned char *list = *(const unsigned char *const *)(res + MS_RES_LIST);
    return list ? *(const char *const *)(list + MS_RL_TYPE) : NULL;
}

static int ms_atlas_entry(const void *resource)
{
    const char *type = ms_resource_type(resource);
    return type && !strcmp(type, "decalatlas");
}

static int ms_process_owned(const unsigned char *res)
{
    const char *name;
    size_t at;
    /* A process-heap reload can replace a resource's buffers, but cannot
     * move a resource constructed on the map heap. */
    if (*(const unsigned *)(res + MS_RES_LEVEL) != 2 && !ms_aset_has(&g_mapheap, (uintptr_t)res)) return 1;
    g_left_n++;
    name = *(const char *const *)(res + MS_RES_NAME);
    at = strlen(g_left_first);
    if (name && at + strlen(name) + 3 < sizeof g_left_first)
        _snprintf_s(g_left_first + at, sizeof g_left_first - at, _TRUNCATE, "%s%s", at ? ", " : "", name);
    return 0;
}

static void ms_mark_kept(const void *resource)
{
    if (ms_aset_add(&g_kept, (uintptr_t)resource, MS_KEPT_MAX) < 0) g_attrib_full = 1;
}

/* A parsed declaration owns borrowed references that its consumers follow without
 * a name lookup. Visit those targets first, even when they predate the current load. */
#define MS_KEEP_DEPTH 32
static int ms_keep_chain(unsigned char *res, unsigned char **path, unsigned depth, int retain)
{
    if (!res || depth == MS_KEEP_DEPTH || !ms_process_owned(res)) return 0;
    unsigned level = *(unsigned *)(res + MS_RES_LEVEL);
    const char *type = ms_resource_type(res);
    if ((level != 1 && level != 4) || (type && !strcmp(type, "decalatlas"))) return 0;
    for (unsigned i = 0; i < depth; ++i) if (path[i] == res) return 0;
    path[depth] = res;
    if (type && !(res[MS_RES_STATE] & MS_RES_FAILED)) {
        unsigned char *parent = NULL;
        if (!_stricmp(type, "md6Def")) {
            unsigned char *model = *(unsigned char **)(res + 0x60);
            if (model && !ms_keep_chain(model, path, depth + 1, retain)) return 0;
            parent = *(unsigned char **)(res + 0x98);
        } else if (!_stricmp(type, "entityDef") && !res[SH_ENTITYDEF_EXPANDED]) {
            parent = *(unsigned char **)(res + SH_ENTITYDEF_PARENT);
        }
        if (parent && !ms_keep_chain(parent, path, depth + 1, retain)) return 0;
    }
    if (retain) {
        *(unsigned *)(res + MS_RES_LEVEL) = 4;
        ms_mark_kept(res);
    }
    return 1;
}

int sh_modserve_keepable(const void *resource)
{
    unsigned char *path[MS_KEEP_DEPTH];
    return ms_keep_chain((unsigned char *)resource, path, 0, 0);
}

int sh_modserve_keep(void *resource)
{
    unsigned char *path[MS_KEEP_DEPTH];
    return ms_keep_chain(resource, path, 0, 1);
}
int sh_modserve_palette_reference(void *resource, int retain)
{
    unsigned char *res = (unsigned char *)resource;
    if (!res || (res[MS_RES_STATE] & 3)) return 0;
    if (retain) return sh_modserve_keep(res);
    return *(const unsigned *)(res + MS_RES_LEVEL) == 4 && sh_modserve_keepable(res);
}

unsigned sh_modserve_left_to_map(char *names, size_t cap)
{
    unsigned n = g_left_n;
    if (names && cap) strncpy_s(names, cap, g_left_first, _TRUNCATE);
    g_left_n = 0;
    g_left_first[0] = 0;
    return n;
}

typedef struct ms_mark_list { const unsigned char *list; size_t at, count; } ms_mark_list;
typedef struct ms_mark {
    ms_mark_list *lists;
    size_t count, capacity, used;
    ms_aset members;
} ms_mark;

static int ms_snapshot_list(void *context, const unsigned char *list, unsigned char *const *entries, size_t count)
{
    sh_modserve_watermark *w = context;
    ms_mark *m = w->snapshot;
    if (!count) return 1;
    if (m->count == m->capacity) {
        size_t cap = m->capacity ? m->capacity * 2 : 32;
        ms_mark_list *p = realloc(m->lists, cap * sizeof *p);
        if (!p) return 0;
        m->lists = p;
        m->capacity = cap;
    }
    if (m->used + count > w->capacity) {
        size_t cap = w->capacity * 2;
        if (cap < m->used + count) cap = m->used + count;
        uintptr_t *p = realloc(w->res, cap * sizeof *p);
        if (!p) return 0;
        w->res = p;
        w->capacity = cap;
    }
    m->lists[m->count++] = (ms_mark_list){ list, m->used, count };
    memcpy(w->res + m->used, entries, count * sizeof *entries);
    m->used += count;
    for (size_t i = 0; i < count; ++i) w->n += entries[i] != NULL;
    return 1;
}

int sh_modserve_watermark_take(const void *head_slot, sh_modserve_watermark *w)
{
    if (!w) return 0;
    memset(w, 0, sizeof *w);
    w->snapshot = calloc(1, sizeof *w->snapshot);
    w->ok = w->snapshot && ms_list_walk(head_slot, ms_snapshot_list, w, NULL);
    return w->ok;
}

typedef struct ms_raise_cls { const unsigned char *list; unsigned n; } ms_raise_cls;
typedef struct ms_raise { const sh_modserve_watermark *w; sh_modserve_raised *out; ms_raise_cls cls[64]; int ncls; size_t next; } ms_raise;
static void ms_raise_one(ms_raise *r, const unsigned char *list, unsigned char *res)
{
    int c;
    if (sh_modserve_watermark_has(r->w, res)) return;
    r->out->created++;
    if (*(unsigned *)(res + MS_RES_LEVEL) == 4) sh_modserve_kept_add(res);
    if (*(unsigned *)(res + MS_RES_LEVEL) != 1 || !sh_modserve_keep(res)) return;
    r->out->raised++;
    for (c = 0; c < r->ncls && r->cls[c].list != list; ++c) {}
    if (c == r->ncls && r->ncls < 64) { r->cls[c].list = list; r->cls[c].n = 0; r->ncls++; }
    if (c < r->ncls) r->cls[c].n++;
}

/* Unchanged slots prove the resource already existed. A changed slot still checks every list's original membership. */
static int ms_raise_list(void *context, const unsigned char *list, unsigned char *const *entries, size_t count)
{
    ms_raise *r = context;
    const ms_mark *m = r->w->snapshot;
    const uintptr_t *before = NULL;
    size_t common = 0, at = r->next;
    if (!count) return 1;
    if (at >= m->count || m->lists[at].list != list)
        for (at = 0; at < m->count && m->lists[at].list != list; ++at) {}
    if (at < m->count) {
        const ms_mark_list *old = &m->lists[at];
        r->next = at + 1;
        before = r->w->res + old->at;
        common = old->count < count ? old->count : count;
        if (memcmp(entries, before, common * sizeof *entries))
            for (size_t i = 0; i < common; ++i)
                if (entries[i] && (uintptr_t)entries[i] != before[i]) ms_raise_one(r, list, entries[i]);
    }
    for (size_t i = common; i < count; ++i) if (entries[i]) ms_raise_one(r, list, entries[i]);
    return 1;
}

int sh_modserve_watermark_raise(const void *head_slot, const sh_modserve_watermark *w, sh_modserve_raised *out)
{
    ms_raise r;
    sh_modserve_raised local;
    int ok, i, j;
    size_t at = 0;
    if (!out) out = &local;
    memset(out, 0, sizeof *out);
    if (!w || !w->ok) return 0;
    memset(&r, 0, sizeof r);
    r.w = w;
    r.out = out;
    ok = ms_list_walk(head_slot, ms_raise_list, &r, &out->lists);
    /* The classes, largest first, for the log. */
    for (i = 0; i < r.ncls; ++i)
        for (j = i + 1; j < r.ncls; ++j)
            if (r.cls[j].n > r.cls[i].n) { ms_raise_cls t = r.cls[i]; r.cls[i] = r.cls[j]; r.cls[j] = t; }
    for (i = 0; i < r.ncls && at + 40 < sizeof out->summary; ++i) {
        char name[32] = "?";
        int w2;
        __try {
            const char *s = *(const char *const *)(r.cls[i].list + MS_RL_NAME);
            if (s) { strncpy_s(name, sizeof name, s, _TRUNCATE); }
        } __except (EXCEPTION_EXECUTE_HANDLER) { strcpy_s(name, sizeof name, "?"); }
        w2 = _snprintf_s(out->summary + at, sizeof out->summary - at, _TRUNCATE, "%s%s %u", i ? ", " : "", name, r.cls[i].n);
        if (w2 < 0) break;
        at += (size_t)w2;
    }
    return ok;
}

/* Every resource the engine's lists hold: fn(context, list class, resource, name). Collected under the lock;
 * the callback (a reload, a re-parse) runs after it is released, since GenericLoad under the lock is unverified. */
typedef struct ms_res_item { const char *list; void *res; const char *name; } ms_res_item;
typedef struct ms_res_items { ms_res_item *v; size_t n, cap; int oom; } ms_res_items;
static void ms_each_res_one(void *context, const unsigned char *list, unsigned char *res)
{
    ms_res_items *c = (ms_res_items *)context;
    const char *ln = *(const char *const *)(list + MS_RL_NAME), *rn = *(const char *const *)(res + 8);
    if (!rn || c->oom) return;
    if (c->n == c->cap) {
        size_t cap = c->cap ? c->cap * 2 : 1024;
        ms_res_item *v = (ms_res_item *)realloc(c->v, cap * sizeof *v);
        if (!v) { c->oom = 1; return; }
        c->v = v;
        c->cap = cap;
    }
    c->v[c->n].list = ln;
    c->v[c->n].res = res;
    c->v[c->n].name = rn;
    c->n++;
}

int sh_modserve_resource_each(const void *head_slot, sh_modserve_list_filter include, sh_modserve_resource_fn fn, void *context)
{
    ms_res_items c;
    size_t i;
    int ok;
    if (!fn) return 0;
    memset(&c, 0, sizeof c);
    ok = ms_res_walk_filtered(head_slot, ms_each_res_one, &c, NULL, include, context, MS_RL_NAME) && !c.oom;
    __try {
        for (i = 0; i < c.n; ++i) fn(context, c.v[i].list, c.v[i].res, c.v[i].name);
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = 0; }
    free(c.v);
    return ok;
}

int sh_modserve_watermark_has(const sh_modserve_watermark *w, const void *resource)
{
    uintptr_t key = (uintptr_t)resource;
    if (!key || !w || !w->ok || !w->n) return 0;
    ms_mark *m = w->snapshot;
    if (!m->members.cap) {
        size_t cap = 2;
        while (cap < w->n * 2) cap *= 2;
        uintptr_t *p = calloc(cap, sizeof *p);
        if (!p) {
            for (size_t i = 0; i < m->used; ++i) if (w->res[i] == key) return 1;
            return 0;
        }
        for (size_t i = 0; i < m->used; ++i)
            if (w->res[i]) p[ms_aset_at(p, cap, w->res[i])] = w->res[i];
        m->members.slot = p;
        m->members.cap = cap;
    }
    return ms_aset_has(&m->members, key);
}

void sh_modserve_watermark_free(sh_modserve_watermark *w)
{
    if (!w) return;
    if (w->snapshot) {
        ms_aset_free(&w->snapshot->members);
        free(w->snapshot->lists);
        free(w->snapshot);
    }
    free(w->res);
    memset(w, 0, sizeof *w);
}

/* What a kept pass looks up (sh_modserve_lookups_*). An open-addressing set
 * of resource addresses, filled by the engine side's ResourceLookup detour
 * while a pass is open and emptied when it closes. */
#define MS_LOOKUPS_MAX (1u << 20)
static uintptr_t *g_lookups;
static size_t g_lookups_cap, g_lookups_n;
static int g_lookups_open, g_lookups_full;

static size_t ms_lookup_slot(const uintptr_t *set, size_t cap, uintptr_t key)
{
    size_t i = (size_t)((key >> 4) * 0x9E3779B97F4A7C15ull) & (cap - 1);
    while (set[i] && set[i] != key) i = (i + 1) & (cap - 1);
    return i;
}

static int ms_lookups_grow(void)
{
    size_t cap = g_lookups_cap ? g_lookups_cap * 2 : 4096, i;
    uintptr_t *set;
    if (cap > MS_LOOKUPS_MAX * 2) return 0;
    set = (uintptr_t *)calloc(cap, sizeof *set);
    if (!set) return 0;
    for (i = 0; i < g_lookups_cap; ++i)
        if (g_lookups[i]) set[ms_lookup_slot(set, cap, g_lookups[i])] = g_lookups[i];
    free(g_lookups);
    g_lookups = set;
    g_lookups_cap = cap;
    return 1;
}

void sh_modserve_lookups_open(void)
{
    if (g_lookups && g_lookups_cap) memset(g_lookups, 0, g_lookups_cap * sizeof *g_lookups);
    g_lookups_n = 0;
    g_lookups_full = 0;
    g_lookups_open = 1;
}

int sh_modserve_lookups_recording(void)
{
    return g_lookups_open;
}

void sh_modserve_lookups_note(const void *resource)
{
    uintptr_t key = (uintptr_t)resource;
    size_t i;
    if (!g_lookups_open || !key || g_lookups_full) return;
    if ((g_lookups_n + 1) * 2 > g_lookups_cap && !ms_lookups_grow()) { g_lookups_full = 1; return; }
    i = ms_lookup_slot(g_lookups, g_lookups_cap, key);
    if (g_lookups[i]) return;
    g_lookups[i] = key;
    g_lookups_n++;
}

typedef struct ms_lookups_raise { sh_modserve_lookups *out; } ms_lookups_raise;
static void ms_lookups_raise_one(void *context, const unsigned char *list, unsigned char *res)
{
    sh_modserve_lookups *out = ((ms_lookups_raise *)context)->out;
    const char *name;
    size_t at;
    (void)list;
    if (g_lookups[ms_lookup_slot(g_lookups, g_lookups_cap, (uintptr_t)res)] != (uintptr_t)res) return;
    out->live++;
    if (*(unsigned *)(res + MS_RES_LEVEL) != 1 || !sh_modserve_keep(res)) return;
    out->raised++;
    name = *(const char *const *)(res + MS_RES_NAME);
    at = strlen(out->first);
    if (name && at + strlen(name) + 3 < sizeof out->first)
        _snprintf_s(out->first + at, sizeof out->first - at, _TRUNCATE, "%s%s", at ? ", " : "", name);
}

/* Close the pass: every resource it looked up that the lists still hold at
 * level 1 is raised to 4, under the resource lock as the watermark raise
 * does. The set is emptied whether or not the walk completes. */
int sh_modserve_lookups_close(const void *head_slot, sh_modserve_lookups *out)
{
    sh_modserve_lookups local;
    ms_lookups_raise r;
    int ok = 1;
    if (!out) out = &local;
    memset(out, 0, sizeof *out);
    if (!g_lookups_open) return 0;
    g_lookups_open = 0;
    out->looked_up = (unsigned)g_lookups_n;
    out->overflow = g_lookups_full;
    if (g_lookups_n) {
        r.out = out;
        ok = ms_res_walk(head_slot, ms_lookups_raise_one, &r, &out->lists);
        memset(g_lookups, 0, g_lookups_cap * sizeof *g_lookups);
    }
    g_lookups_n = 0;
    g_lookups_full = 0;
    return ok;
}

/* What the engine looks up on behalf of a kept object (sh_modserve_attrib_*).
 * Two open-addressing tables owned by the main thread: the kept set, by
 * address, and the recorded (parent, child) pairs. */

static size_t ms_pair_at(const ms_pair *t, size_t cap, uintptr_t parent, uintptr_t child)
{
    size_t i = (size_t)(((parent >> 4) * 0x9E3779B97F4A7C15ull) ^ ((child >> 4) * 0xC2B2AE3D27D4EB4Full)) & (cap - 1);
    while (t[i].parent && (t[i].parent != parent || t[i].child != child)) i = (i + 1) & (cap - 1);
    return i;
}

/* 1 added, 0 already there, -1 the bound or memory refused it. */
static int ms_pair_add(uintptr_t parent, uintptr_t child)
{
    size_t i;
    if ((g_pairs_n + 1) * 2 > g_pairs_cap) {
        size_t cap = g_pairs_cap ? g_pairs_cap * 2 : 8192, j;
        ms_pair *t;
        if (g_pairs_n >= MS_PAIRS_MAX) return -1;
        t = (ms_pair *)calloc(cap, sizeof *t);
        if (!t) return -1;
        for (j = 0; j < g_pairs_cap; ++j)
            if (g_pairs[j].parent) t[ms_pair_at(t, cap, g_pairs[j].parent, g_pairs[j].child)] = g_pairs[j];
        free(g_pairs);
        g_pairs = t;
        g_pairs_cap = cap;
    }
    i = ms_pair_at(g_pairs, g_pairs_cap, parent, child);
    if (g_pairs[i].parent) return 0;
    g_pairs[i].parent = parent;
    g_pairs[i].child = child;
    g_pairs_n++;
    return 1;
}

void sh_modserve_kept_add(const void *resource)
{
    if (resource && !ms_atlas_entry(resource)) ms_mark_kept(resource);
}

int sh_modserve_kept_has(const void *resource)
{
    return ms_aset_has(&g_kept, (uintptr_t)resource);
}

/* Native animation webs can cache an unkept clip before any editor row is
 * admitted. Keep the payload of a process-born clip in its owner's arena
 * even when the engine first loads it during the preceding SnapMap Play.
 * The ordinary purge still owns the lifetime of an unreferenced resource. */
int sh_modserve_temporary_load_moves(const void *resource, int heap, int editor)
{
    const unsigned char *r = resource;
    if (!r || heap <= 0 || *(const unsigned *)(r + MS_RES_LEVEL) != 1) return 0;
    const unsigned char *list = *(const unsigned char *const *)(r + MS_RES_LIST);
    const char *cls = list ? *(const char *const *)(list + MS_RL_NAME) : NULL;
    if (!cls) return 0;
    if (!_stricmp(cls, "idMD6Anim")) return 1;
    return editor && (!_strnicmp(cls, "idDecl", 6) || !_stricmp(cls, "idMD6Model") || !_stricmp(cls, "idMD6Skel"));
}

int sh_modserve_tracking_needed(int files, int actor_rows, int editor_pass)
{
    if (files || actor_rows) return SH_MODSERVE_TRACK_LOAD | SH_MODSERVE_TRACK_CONTENT;
    return editor_pass ? SH_MODSERVE_TRACK_LOAD : 0;
}

int sh_modserve_kept_load_moves(const void *resource, int heap)
{
    const unsigned char *r = (const unsigned char *)resource;
    if (!r || heap <= 0 || !ms_aset_has(&g_kept, (uintptr_t)r)) return 0;
    return *(const unsigned *)(r + MS_RES_LEVEL) == 4;
}

int sh_modserve_attrib_note(const void *parent, const void *child)
{
    uintptr_t p = (uintptr_t)parent, c = (uintptr_t)child;
    if (!p || !c || p == c || ms_atlas_entry(parent) || ms_atlas_entry(child)) return 0;
    if (!g_attrib_full && ms_pair_add(p, c) < 0) g_attrib_full = 1;
    if (!ms_aset_has(&g_kept, p)) return 0;
    ms_mark_kept(child);
    return ms_aset_has(&g_kept, c);
}

int sh_modserve_attrib_keep(void *resource)
{
    unsigned char *r = (unsigned char *)resource;
    int raised = 0;
    if (!r || !ms_aset_has(&g_kept, (uintptr_t)r)) return 0;
    __try {
        if (*(unsigned *)(r + MS_RES_LEVEL) != 4) raised = sh_modserve_keep(r);
    } __except (EXCEPTION_EXECUTE_HANDLER) { raised = 0; }
    g_attrib_raised_at_load += (unsigned)raised;
    return raised;
}

static void *g_nest[SH_MODSERVE_NEST_MAX];
static int g_nest_depth;

int sh_modserve_attrib_enter(void *resource, int heap, int *kept)
{
    int depth = g_nest_depth, k = 0;
    if (heap > 0) { if (ms_aset_add(&g_mapheap, (uintptr_t)resource, MS_KEPT_MAX) < 0) g_attrib_full = 1; }
    else if (heap == 0) ms_aset_del(&g_mapheap, (uintptr_t)resource);
    if (depth > 0 && depth <= SH_MODSERVE_NEST_MAX) k = sh_modserve_attrib_note(g_nest[depth - 1], resource);
    if (depth < SH_MODSERVE_NEST_MAX) g_nest[depth] = resource;
    g_nest_depth = depth + 1;
    if (kept) *kept = k;
    return depth;
}

void sh_modserve_attrib_leave(int depth)
{
    g_nest_depth = depth < 0 ? 0 : depth;
}

int sh_modserve_attrib_depth(void)
{
    return g_nest_depth;
}

void sh_modserve_attrib_found(void *resource)
{
    int depth = g_nest_depth;
    if (resource && depth > 0 && depth <= SH_MODSERVE_NEST_MAX && sh_modserve_attrib_note(g_nest[depth - 1], resource))
        (void)sh_modserve_attrib_keep(resource);
}

void sh_modserve_attrib_reset(void)
{
    g_nest_depth = 0;
    ms_aset_free(&g_kept);
    ms_aset_free(&g_mapheap);
    g_left_n = 0;
    g_left_first[0] = 0;
    free(g_pairs);
    g_pairs = NULL;
    g_pairs_cap = g_pairs_n = 0;
    g_attrib_full = 0;
    g_attrib_raised_at_load = 0;
}

/* ------------------------------------------------------------------ request names */

/* The salt of the first mods/<salt>/ segment of `request`, or 0. */
int ms_request_salt(const char *request, char salt[SH_MODSERVE_HASH_HEX + 1])
{
    const char *p;
    for (p = request; p && *p; p++) {
        const char *seg, *end;
        if ((p != request && p[-1] != '/') || _strnicmp(p, "mods/", 5)) continue;
        seg = p + 5;
        end = strchr(seg, '/');
        if (!end || !end[1] || !sh_salt_valid(seg, (size_t)(end - seg))) continue;
        memcpy(salt, seg, (size_t)(end - seg));
        salt[end - seg] = 0;
        ms_lower(salt);
        return 1;
    }
    return 0;
}

int sh_modserve_standin_name(const char *name)
{
    static const char dir[] = SH_MODSERVE_STANDIN_DIR;
    const size_t dn = sizeof dir - 1;
    const char *p;
    for (p = name; p && *p; p++) {
        if ((p == name || p[-1] == '/' || p[-1] == '\\') && !_strnicmp(p, dir, dn) && (p[dn] == '/' || p[dn] == '\\'))
            return 1;
    }
    return 0;
}

static int ms_pair_parent_cmp(const void *a, const void *b)
{
    uintptr_t x = ((const ms_pair *)a)->parent, y = ((const ms_pair *)b)->parent;
    return x < y ? -1 : x > y;
}

typedef struct ms_attrib_walk {
    ms_aset tracked;
    unsigned char *state;          /* per slot: absent, live, or live at level 4 */
    sh_modserve_attrib *out;
} ms_attrib_walk;

static unsigned ms_attrib_state(const ms_attrib_walk *w, uintptr_t address)
{
    if (!address || !w->tracked.cap) return 0;
    size_t at = ms_aset_at(w->tracked.slot, w->tracked.cap, address);
    return w->tracked.slot[at] ? w->state[at] : 0;
}

static void ms_attrib_live_one(void *context, const unsigned char *list, unsigned char *res)
{
    ms_attrib_walk *w = (ms_attrib_walk *)context;
    (void)list;
    if (!w->tracked.cap) return;
    size_t at = ms_aset_at(w->tracked.slot, w->tracked.cap, (uintptr_t)res);
    if (w->tracked.slot[at]) w->state[at] = *(const unsigned *)(res + MS_RES_LEVEL) == 4 ? 2 : 1;
}

static int ms_attrib_track(ms_attrib_walk *w, const ms_aset *from)
{
    for (size_t i = 0; i < from->cap; ++i)
        if (ms_aset_add(&w->tracked, from->slot[i], MS_RL_MAX_ENTRIES) < 0) return 0;
    return 1;
}

static int ms_attrib_prune(ms_aset *set, const ms_attrib_walk *w)
{
    size_t i = 0;
    ms_aset retained = {0};
    while (i < set->cap && (!set->slot[i] || ms_attrib_state(w, set->slot[i]))) ++i;
    if (i == set->cap) return 1;
    for (i = 0; i < set->cap; ++i) {
        if (ms_attrib_state(w, set->slot[i]) && ms_aset_add(&retained, set->slot[i], MS_KEPT_MAX) < 0) {
            ms_aset_free(&retained);
            return 0;
        }
    }
    ms_aset_free(set);
    *set = retained;
    return 1;
}

static void ms_attrib_raise_one(void *context, const unsigned char *list, unsigned char *res)
{
    sh_modserve_attrib *out = ((ms_attrib_walk *)context)->out;
    const char *name;
    size_t at;
    (void)list;
    if (*(unsigned *)(res + MS_RES_LEVEL) != 1 || !ms_aset_has(&g_kept, (uintptr_t)res) || !sh_modserve_keep(res)) return;
    out->raised++;
    name = *(const char *const *)(res + MS_RES_NAME);
    at = strlen(out->first);
    if (name && at + strlen(name) + 3 < sizeof out->first)
        _snprintf_s(out->first + at, sizeof out->first - at, _TRUNCATE, "%s%s", at ? ", " : "", name);
}

int sh_modserve_attrib_close(const void *head_slot, int forget, sh_modserve_attrib *out)
{
    sh_modserve_attrib local;
    ms_attrib_walk w;
    ms_pair *edges = NULL;
    uintptr_t *queue = NULL;
    size_t ne = 0, nq = 0, qcap = 0, i;
    int ok;
    if (!out) out = &local;
    memset(out, 0, sizeof *out);
    memset(&w, 0, sizeof w);
    w.out = out;
    out->pairs = (unsigned)g_pairs_n;
    out->raised_at_load = g_attrib_raised_at_load;
    out->overflow = g_attrib_full;
    g_attrib_raised_at_load = 0;
    /* Only recorded addresses can participate in the closure. Validate their membership on every pass. */
    ok = ms_attrib_track(&w, &g_kept) && ms_attrib_track(&w, &g_mapheap);
    for (i = 0; ok && i < g_pairs_cap; ++i) {
        if (!g_pairs[i].parent) continue;
        ok = ms_aset_add(&w.tracked, g_pairs[i].parent, MS_RL_MAX_ENTRIES) >= 0 &&
             ms_aset_add(&w.tracked, g_pairs[i].child, MS_RL_MAX_ENTRIES) >= 0;
    }
    if (!ok) goto done;
    w.state = calloc(w.tracked.cap ? w.tracked.cap : 1, sizeof *w.state);
    ok = w.state && ms_res_walk(head_slot, ms_attrib_live_one, &w, &out->lists);
    if (!ok) goto done;
    /* Only what a list still holds stays kept: an address the engine frees
     * and reuses must not inherit the keep. */
    ok = ms_attrib_prune(&g_kept, &w) && ms_attrib_prune(&g_mapheap, &w);
    if (!ok) goto done;
    /* Walk the live pairs from the kept parents. */
    if (g_pairs_n) {
        edges = (ms_pair *)malloc(g_pairs_n * sizeof *edges);
        if (!edges) { ok = 0; goto done; }
        for (i = 0; i < g_pairs_cap; ++i)
            if (g_pairs[i].parent && ms_attrib_state(&w, g_pairs[i].parent) && ms_attrib_state(&w, g_pairs[i].child))
                edges[ne++] = g_pairs[i];
        qsort(edges, ne, sizeof *edges, ms_pair_parent_cmp);
    }
    if (ne && g_kept.n) {
        qcap = (ne < g_kept.n ? ne : g_kept.n) + 64;
        queue = (uintptr_t *)malloc(qcap * sizeof *queue);
        if (!queue) { ok = 0; goto done; }
        if (ne < g_kept.n) {
            for (i = 0; i < ne; ++i)
                if ((!i || edges[i].parent != edges[i - 1].parent) && ms_aset_has(&g_kept, edges[i].parent))
                    queue[nq++] = edges[i].parent;
        } else {
            for (i = 0; i < g_kept.cap; ++i) if (g_kept.slot[i]) queue[nq++] = g_kept.slot[i];
        }
        while (nq) {
            uintptr_t parent = queue[--nq];
            size_t lo = 0, hi = ne;
            while (lo < hi) { size_t mid = (lo + hi) / 2; if (edges[mid].parent < parent) lo = mid + 1; else hi = mid; }
            for (; lo < ne && edges[lo].parent == parent; ++lo) {
                int added = ms_aset_add(&g_kept, edges[lo].child, MS_KEPT_MAX);
                if (added < 0) { out->overflow = 1; continue; }
                if (!added) continue;
                out->followed++;
                if (nq == qcap) {
                    uintptr_t *g = (uintptr_t *)realloc(queue, qcap * 2 * sizeof *queue);
                    if (!g) { ok = 0; goto done; }
                    queue = g;
                    qcap *= 2;
                }
                queue[nq++] = edges[lo].child;
            }
        }
    }
    ok = ms_res_walk(head_slot, ms_attrib_raise_one, &w, NULL);
    /* The pairs: all forgotten before a purge, else only those a later keep can still follow stay: a parent not
     * kept yet and not permanent (the engine's own level-4 objects are never raised). */
    free(g_pairs);
    g_pairs = NULL;
    g_pairs_cap = g_pairs_n = 0;
    g_attrib_full = 0;
    if (!forget)
        for (i = 0; i < ne; ++i) {
            if (ms_aset_has(&g_kept, edges[i].parent) || ms_attrib_state(&w, edges[i].parent) == 2) continue;
            if (ms_pair_add(edges[i].parent, edges[i].child) < 0) { g_attrib_full = 1; break; }
        }
done:
    out->kept = (unsigned)g_kept.n;
    free(edges);
    free(queue);
    ms_aset_free(&w.tracked);
    free(w.state);
    return ok;
}


/* What kept decls hold (sh_modserve_holds_raise): a (type, name) key, the type case-insensitive and the name
 * folded as the raw-name match folds it (case, '\' as '/', '-' as '_', as the engine's binary names spell
 * a source path's '-'; ms_sanitize). */
typedef struct ms_hold {
    const char *type, *name;
    int file;              /* the file that describes it for the open map, or -1 */
    int live;              /* that file serves its path in the open map's scope */
    int rank;
    uint32_t hash;
    int bucket, next;
} ms_hold;

/* Owned by one pinned index. Never retain native pointers, levels, model state or
 * heap ownership. A concurrent or nested walk can always build its own result. */
typedef struct ms_hold_memo {
    volatile LONG busy;
    int valid;
    unsigned char *roots;
    int *providers;                 /* by need winner, including hidden (-1), unvisited (-2) */
    int *matches;                   /* indices of previous successful root lookups in visit order */
    ms_hold *set;
    size_t n;
} ms_hold_memo;

static char ms_hold_fold(char c)
{
    if (c == '-') return '_';
    return ms_fold(c);
}

static int ms_hold_name_cmp(const char *s, const char *t)
{
    for (; *s && *t; ++s, ++t) {
        char x = ms_hold_fold(*s), y = ms_hold_fold(*t);
        if (x != y) return (unsigned char)x < (unsigned char)y ? -1 : 1;
    }
    return *s ? 1 : *t ? -1 : 0;
}

static int ms_hold_cmp(const void *pa, const void *pb)
{
    const ms_hold *a = (const ms_hold *)pa, *b = (const ms_hold *)pb;
    int c = _stricmp(a->type, b->type);
    return c ? c : ms_hold_name_cmp(a->name, b->name);
}

static uint32_t ms_hold_hash(const char *name)
{
    uint32_t hash = 0;
    for (; *name; ++name) hash = hash * 31u + (unsigned char)ms_hold_fold(*name);
    return hash ^ (hash >> 16);
}

/* Holds are searched by type range and name hash. Within each type only
 * equal names need adjacent ranks. Avoid walking common path prefixes
 * at every comparison, and still check the full name on a collision. */
static int ms_need_order(const void *pa, const void *pb)
{
    const ms_hold *a = pa, *b = pb;
    if (strcmp(a->type, b->type)) {
        int c = _stricmp(a->type, b->type);
        if (c) return c;
    }
    if (a->hash != b->hash) return a->hash < b->hash ? -1 : 1;
    return ms_hold_name_cmp(a->name, b->name);
}

/* Reuse the sorted rows as the bucket array. Equivalent spellings select the same provider as the sorted lookup. */
static void ms_hold_index(ms_hold *set, size_t n, int duplicates)
{
    for (size_t i = 0; i < n; ++i) set[i].bucket = 0;
    for (size_t i = 0; i < n;) {
        size_t end = i + 1;
        while (duplicates && end < n && !ms_hold_cmp(&set[i], &set[end])) ++end;
        ms_hold *h = end == i + 1 ? &set[i] : bsearch(&set[i], set, n, sizeof *set, ms_hold_cmp);
        h->hash = ms_hold_hash(h->name);
        int *bucket = &set[h->hash % n].bucket;
        h->next = *bucket;
        *bucket = (int)(h - set) + 1;
        i = end;
    }
}

/* Type/name order is fixed for an index. The active file for each name is picked on every walk. */
int ms_prepare_holds(ms_index *x)
{
    ms_hold *needs;
    size_t count = 0;
    int rank = 0;
    if (x->nfiles) {
        x->hold_roots = (ms_hold *)ms_alloc(x, (size_t)x->nfiles * sizeof *x->hold_roots);
        if (!x->hold_roots) return 0;
    }
    for (int i = 0; i < x->nfiles; ++i) {
        const ms_file *f = &x->files[i];
        int is_module = f->ptype && !_stricmp(f->ptype, "snapModule");
        if ((!f->is_decl && !is_module) || !f->served || ms_surface(f) || !f->ptype || !f->pname || !x->bundles[f->bundle].admitted) continue;
        ms_hold *root = &x->hold_roots[x->nhold_roots++];
        root->type = f->ptype;
        root->name = f->pname;
        root->file = i;
    }
    if (x->nhold_roots > 1) qsort(x->hold_roots, x->nhold_roots, sizeof *x->hold_roots, ms_hold_cmp);
    ms_hold_index(x->hold_roots, x->nhold_roots, 1);
    if (!x->nneeds) return 1;
    needs = (ms_hold *)malloc((size_t)x->nneeds * sizeof *needs);
    if (!needs) return 0;
    for (int i = 0; i < x->nneeds; ++i) {
        const ms_need *nd = &x->needs[i];
        if (!nd->type || !nd->name) continue;
        needs[count].type = nd->type;
        needs[count].name = nd->name;
        needs[count].hash = ms_hold_hash(nd->name);
        needs[count++].file = i;
    }
    qsort(needs, count, sizeof *needs, ms_need_order);
    for (size_t i = 0; i < count; ++i) {
        if (i && ms_need_order(&needs[i - 1], &needs[i])) ++rank;
        x->needs[needs[i].file].hold_rank = rank;
    }
    free(needs);
    if (count && x->nhold_roots) {
        ms_hold_memo *memo = ms_alloc(x, sizeof *memo);
        if (memo) {
            memset(memo, 0, sizeof *memo);
            memo->roots = ms_alloc(x, (size_t)x->nfiles);
            memo->providers = ms_alloc(x, (size_t)x->nfiles * sizeof *memo->providers);
            memo->set = ms_alloc(x, ((size_t)rank + 1) * sizeof *memo->set);
            memo->matches = ms_alloc(x, x->nhold_roots * sizeof *memo->matches);
            if (memo->matches) memset(memo->matches, 0, x->nhold_roots * sizeof *memo->matches);
            if (memo->roots && memo->providers && memo->set) x->hold_memo = memo;
        }
    }
    return 1;
}

static int ms_hold_rank_cmp(const void *left, const void *right)
{
    return ((const ms_hold *)left)->rank - ((const ms_hold *)right)->rank;
}

typedef struct ms_holds_walk {
    const ms_hold *set; size_t n;
    const ms_hold *first, *end;
    uint64_t prefixes[4];
    const char *name;
    const ms_index *index;
    int *matches;
    size_t matched;
    unsigned char *root;                  /* pass 1: per index file, held at level 4 */
    sh_modserve_holds *out;               /* pass 2: raised */
} ms_holds_walk;

static size_t ms_hold_type_bound(const ms_hold *set, size_t lo, size_t hi, const char *type, int after)
{
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = _stricmp(set[mid].type, type);
        if (c < 0 || (after && !c)) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static unsigned ms_hold_prefix(const char *name)
{
    unsigned key = 0;
    for (int i = 0; i < 4 && name[i]; ++i)
        key = key * 31u + (unsigned char)ms_hold_fold(name[i]);
    return key & 255u;
}

static int ms_holds_type(const char *type, void *context)
{
    ms_holds_walk *w = context;
    if (!w->n || !type) return 0;
    size_t first = ms_hold_type_bound(w->set, 0, w->n, type, 0);
    if (first == w->n || _stricmp(w->set[first].type, type)) return 0;
    w->first = w->set + first;
    w->end = w->set + ms_hold_type_bound(w->set, first, w->n, type, 1);
    memset(w->prefixes, 0, sizeof w->prefixes);
    for (const ms_hold *h = w->first; h < w->end; ++h) {
        unsigned k = ms_hold_prefix(h->name);
        w->prefixes[k >> 6] |= UINT64_C(1) << (k & 63);
    }
    return 1;
}

static const ms_hold *ms_holds_find(ms_holds_walk *w, const unsigned char *res)
{
    w->name = *(const char *const *)(res + MS_RES_NAME);
    if (!w->name) return NULL;
    unsigned k = ms_hold_prefix(w->name);
    if (!(w->prefixes[k >> 6] & (UINT64_C(1) << (k & 63)))) return NULL;
    /* Most of the same decls occur in the same order on a repeat placement.
     * A hint must match the current list type and the entire current name.
     * Reordering, renames and alternate spellings use the ordinary lookup. */
    if (w->matches && w->matched < w->n && w->matches[w->matched]) {
        const ms_hold *h = &w->set[w->matches[w->matched] - 1];
        if (h >= w->first && h < w->end && !strcmp(w->name, h->name)) return h;
    }
    uint32_t hash = ms_hold_hash(w->name);
    for (int next = w->set[hash % w->n].bucket; next; next = w->set[next - 1].next) {
        const ms_hold *h = &w->set[next - 1];
        if (h >= w->first && h < w->end && h->hash == hash && !ms_hold_name_cmp(w->name, h->name)) return h;
    }
    return NULL;
}

static void ms_holds_roots_one(void *context, const unsigned char *list, unsigned char *res)
{
    ms_holds_walk *w = (ms_holds_walk *)context;
    const ms_hold *h;
    if (*(const unsigned *)(res + MS_RES_LEVEL) != 4) return;
    (void)list;
    h = ms_holds_find(w, res);
    if (h) {
        if (w->matches && w->matched < w->n) w->matches[w->matched++] = (int)(h - w->set) + 1;
        w->root[ms_serving_file(w->index, h->file) - w->index->files] = 1;
        sh_modserve_kept_add(res);
    }
}

static void ms_holds_raise_one(void *context, const unsigned char *list, unsigned char *res)
{
    ms_holds_walk *w = (ms_holds_walk *)context;
    const char *name;
    size_t at;
    (void)list;
    if (*(const unsigned *)(res + MS_RES_LEVEL) != 1 || !ms_holds_find(w, res) || !sh_modserve_keep(res)) return;
    w->out->raised++;
    name = *(const char *const *)(res + MS_RES_NAME);
    at = strlen(w->out->first);
    if (at + strlen(name) + 3 < sizeof w->out->first)
        _snprintf_s(w->out->first + at, sizeof w->out->first - at, _TRUNCATE, "%s%s", at ? ", " : "", name);
}

/* Scope can change on a native map read. A writer in progress leaves the next
 * stage to its ordinary fresh walk. Enabling scope changes the flag before
 * the writer takes the lock and recomputes the file selections. */
static int ms_hold_scope(const ms_index *x, unsigned *revision, int *enabled)
{
    if (!TryAcquireSRWLockShared(&g_build_lock)) return 0;
    int current = g_index == x;
    if (current) {
        *revision = x->scope_revision;
        *enabled = sh_modserve_scope_enabled();
    }
    ReleaseSRWLockShared(&g_build_lock);
    return current;
}

typedef struct ms_hold_pass {
    ms_hold_memo *memo;
    ms_hold *owned;
    const ms_hold *set;
    size_t n;
    unsigned revision;
    int enabled;
    unsigned char *expected;       /* cold path: roots before looking up the models */
    CRITICAL_SECTION *locked;
} ms_hold_pass;

static void ms_hold_unlock(ms_hold_pass *pass)
{
    if (pass->locked) LeaveCriticalSection(pass->locked);
    pass->locked = NULL;
}

static void ms_hold_end(ms_hold_pass *pass)
{
    ms_hold_unlock(pass);
    if (pass->memo) InterlockedExchange(&pass->memo->busy, 0);
    free(pass->expected);
    free(pass->owned);
}

static int ms_hold_current(const ms_index *x, const ms_hold_pass *pass)
{
    unsigned revision;
    int enabled;
    return ms_hold_scope(x, &revision, &enabled) && pass->revision == revision && pass->enabled == enabled;
}

/* A different scope can still select the same providers. Check every edge we
 * followed, including duplicate names before deduplication. Changing even one
 * selected file or switching a hidden winner to live can change model loads. */
static int ms_hold_same_providers(const ms_index *x, const ms_hold_memo *memo)
{
    for (int i = 0; i < x->nfiles; ++i)
        if (memo->providers[i] != -2 && memo->providers[i] != ms_scoped(x, i)) return 0;
    return 1;
}

static int ms_hold_roots(const ms_index *x, const void *head_slot, unsigned char *root, unsigned *lists,
                         ms_hold_memo *memo)
{
    ms_holds_walk w = {0};
    w.root = root;
    w.index = x;
    w.matches = memo ? memo->matches : NULL;
    w.set = x->hold_roots;
    w.n = x->nhold_roots;
    return ms_res_walk_filtered(head_slot, ms_holds_roots_one, &w, lists, ms_holds_type, &w, MS_RL_TYPE);
}

/* The closure of what level-4 decls of served bundles hold. A warm model
 * pass can check the lists and raise names under one recursive resource
 * lock. Drop it before any graph construction or native load callback. */
static int ms_holds_closure(const ms_index *x, const void *head_slot, ms_hold_pass *pass,
                            sh_modserve_holds *out, int verify)
{
    unsigned char *root;
    ms_hold *set = NULL;
    int *queue = NULL, nq = 0, qh = 0, i, k, ok = 0;
    size_t ns = 0, cs = 0;
    int current = ms_hold_scope(x, &pass->revision, &pass->enabled);
    ms_hold_memo *memo = current ? x->hold_memo : NULL;
    if (memo && InterlockedCompareExchange(&memo->busy, 1, 0)) memo = NULL;
    pass->memo = memo;
    int candidate = memo && memo->valid && ms_hold_same_providers(x, memo);
    root = (unsigned char *)calloc((size_t)x->nfiles, 1);
    if (!root) goto done;
    if (verify && candidate) {
        CRITICAL_SECTION *lock = ms_res_lock();
        if (lock) {
            EnterCriticalSection(lock);
            pass->locked = lock;
        }
    }
    if (!ms_hold_roots(x, head_slot, root, &out->lists, memo)) goto done;
    for (i = 0; i < x->nfiles; ++i) out->roots += root[i];
    if (candidate && !memcmp(memo->roots, root, (size_t)x->nfiles) && ms_hold_current(x, pass)) {
        pass->set = memo->set;
        pass->n = memo->n;
        out->names = (unsigned)memo->n;
        out->reused = 1;
        if (verify && !pass->locked) {
            pass->expected = root;
            root = NULL;
        }
        ok = 1;
        goto done;
    }
    ms_hold_unlock(pass);
    if (verify && current) {
        pass->expected = malloc((size_t)x->nfiles);
        if (pass->expected) memcpy(pass->expected, root, (size_t)x->nfiles);
    }
    if (memo) {
        memo->valid = 0;
        memcpy(memo->roots, root, (size_t)x->nfiles);
        for (i = 0; i < x->nfiles; ++i) memo->providers[i] = -2;
    }
    queue = (int *)malloc(sizeof *queue * (size_t)x->nfiles);
    if (!queue) goto done;
    for (i = 0; i < x->nfiles; ++i) if (root[i]) queue[nq++] = i;
    /* Their needs, closed through the files that provide them. */
    while (qh < nq) {
        const ms_file *f = &x->files[queue[qh++]];
        for (k = 0; k < f->need_count; ++k) {
            const ms_need *nd = &x->needs[f->need_first + k];
            if (!nd->type || !nd->name) continue;
            if (ns == cs) {
                size_t c = cs ? cs * 2 : 256;
                ms_hold *g = (ms_hold *)realloc(set, sizeof *set * c);
                if (!g) goto done;
                set = g;
                cs = c;
            }
            set[ns].type = nd->type;
            set[ns].name = nd->name;
            set[ns].rank = nd->hold_rank;
            set[ns].file = -1;
            set[ns].live = 0;
            if (nd->file >= 0 && nd->file < x->nfiles) {
                int s = ms_scoped(x, nd->file), p = s >= 0 ? s : nd->file;
                if (memo) memo->providers[nd->file] = s;
                set[ns].file = p;
                set[ns].live = s >= 0;
                if (!root[p]) {
                    root[p] = 1;
                    queue[nq++] = p;
                }
            }
            ns++;
        }
    }
    if (ns > 1) qsort(set, ns, sizeof *set, ms_hold_rank_cmp);
    for (i = 0, k = 0; (size_t)i < ns; ++i)
        if (!k || set[k - 1].rank != set[i].rank) set[k++] = set[i];
    ns = (size_t)k;
    ms_hold_index(set, ns, 0);
    if (memo && ms_hold_current(x, pass)) {
        if (ns) memcpy(memo->set, set, ns * sizeof *set);
        memo->n = ns;
        memo->valid = 1;
    }
    out->names = (unsigned)ns;
    pass->set = pass->owned = set;
    pass->n = ns;
    set = NULL;
    ok = 1;
done:
    free(set);
    free(queue);
    free(root);
    return ok;
}

/* Everything a level-4 decl of a served bundle holds, by name: the needs the builder recorded for its file and,
 * through every need another file of the index provides, that file's needs, at any depth. A decl the pass keeps
 * may predate its watermark, so the watermark alone cannot keep what it holds. Each named resource found at
 * level 1 is raised to 4; one not held yet is raised by the first pass after it is created. */
static int ms_raise_names(const void *head_slot, const ms_hold *set, size_t ns, sh_modserve_holds *out)
{
    ms_holds_walk w = {0};
    w.set = set;
    w.n = ns;
    w.out = out;
    return !ns || ms_res_walk_filtered(head_slot, ms_holds_raise_one, &w, &out->lists, ms_holds_type, &w, MS_RL_TYPE);
}

int sh_modserve_holds_raise(const void *head_slot, sh_modserve_holds *out)
{
    const ms_index *x;
    sh_modserve_holds local;
    ms_hold_pass pass = {0};
    int ok = 0;
    if (!out) out = &local;
    memset(out, 0, sizeof *out);
    if (!head_slot) return 0;
    sh_modserve_read_begin();
    __try {
        x = g_index;
        if (x && x->nfiles && ms_holds_closure(x, head_slot, &pass, out, 0))
            ok = ms_raise_names(head_slot, pass.set, pass.n, out);
    } __finally {
        ms_hold_end(&pass);
        sh_modserve_read_end();
    }
    return ok;
}

/* The resource list of a type (its +0x08 type name), as the walks find it. */
void *sh_modserve_resource_list(const void *head_slot, const char *type)
{
    void *found = NULL;
    unsigned nl = 0;
    CRITICAL_SECTION *cs;
    if (!head_slot || !type) return NULL;
    cs = ms_res_lock();
    if (cs) EnterCriticalSection(cs);
    __try {
        const unsigned char *l = *(const unsigned char *const *)head_slot;
        for (; l && nl < MS_RL_MAX_LISTS && !found; l = *(const unsigned char *const *)(l + MS_RL_NEXT), nl++) {
            const char *t = *(const char *const *)(l + MS_RL_TYPE);
            if (t && !_stricmp(t, type)) found = (void *)l;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { found = NULL; }
    if (cs) LeaveCriticalSection(cs);
    return found;
}

/* The render models kept decls hold (sh_modserve_held_models). */
typedef struct ms_held_model_walk {
    ms_holds_walk lookup;
    void **res;                 /* per entry: the resource the lists hold, or NULL */
    unsigned char *load;        /* 1 to load, 0 already held, 2 outside this scope */
} ms_held_model_walk;

static int ms_held_model_type(const char *type, void *context)
{
    return type && !_stricmp(type, SH_MODSERVE_HELD_MODEL_TYPE) && ms_holds_type(type, context);
}

static void ms_held_model_one(void *context, const unsigned char *list, unsigned char *res)
{
    ms_held_model_walk *w = (ms_held_model_walk *)context;
    const ms_hold *h = ms_holds_find(&w->lookup, res);
    (void)list;
    size_t i;
    unsigned state;
    if (!h) return;
    i = (size_t)(h - w->lookup.first);
    if (w->load[i] == 2) return;
    w->res[i] = res;
    state = *(const unsigned char *)(res + MS_RES_STATE);
    /* Held whole or at level 1 in process heap 0 (the holds raise keeps it): nothing to do. The default box
     * (the engine's model for a file it could not read) or one loaded from a map heap
     * (sh_modserve_keepable) is loaded again. */
    if (state & (MS_RES_FAILED | MS_RES_DEFAULT)) w->load[i] = 1;
    else if (*(const unsigned *)(res + MS_RES_LEVEL) == 4) w->load[i] = 0;
    else w->load[i] = ms_aset_has(&g_mapheap, (uintptr_t)res) ? 1 : 0;
}

static int ms_hold_verified(const ms_index *x, const void *head_slot, const ms_hold_pass *pass)
{
    if (!ms_hold_current(x, pass)) return 0;
    if (pass->locked) return 1;
    if (!pass->expected) return 0;
    unsigned char *root = calloc((size_t)x->nfiles, 1);
    int same = root && ms_hold_roots(x, head_slot, root, NULL, pass->memo) &&
               !memcmp(pass->expected, root, (size_t)x->nfiles) && ms_hold_current(x, pass);
    free(root);
    return same;
}

static int ms_maintain_models(const ms_index *x, const void *head_slot, sh_modserve_held_model_fn fn,
                              void *context, sh_modserve_holds *out, int *named, ms_hold_pass *pass,
                              ms_held_model_walk *w)
{
    sh_modserve_holds local;
    const ms_hold *models;
    size_t first, nm, i;
    int visited = 0, eligible = 0;
    if (named) *named = 0;
    if (!out) out = &local;
    memset(out, 0, sizeof *out);
    if (!x || !head_slot || !x->nfiles || !fn || !ms_holds_closure(x, head_slot, pass, out, named != NULL))
        return -1;
    /* The model range already has a hash index and the same iteration order
     * as the closure. Ignore stock and hidden models in that range. */
    first = ms_hold_type_bound(pass->set, 0, pass->n, SH_MODSERVE_HELD_MODEL_TYPE, 0);
    nm = ms_hold_type_bound(pass->set, first, pass->n, SH_MODSERVE_HELD_MODEL_TYPE, 1) - first;
    if (!nm) goto done;
    models = pass->set + first;
    w->lookup.set = pass->set;
    w->lookup.n = pass->n;
    w->res = (void **)calloc(nm, sizeof *w->res);
    w->load = (unsigned char *)malloc(nm);
    if (!w->res || !w->load) return -1;
    for (i = 0; i < nm; ++i) {
        int file = models[i].file;
        if (file >= 0 && file < x->nfiles && models[i].live && x->bundles[x->files[file].bundle].admitted) {
            w->load[i] = 1;
            eligible = 1;
        } else w->load[i] = 2;
    }
    if (!eligible) goto done;
    if (!ms_res_walk_filtered(head_slot, ms_held_model_one, w, &out->lists, ms_held_model_type, &w->lookup, MS_RL_TYPE))
        return -1;
    for (i = 0; i < nm; ++i) {
        if (w->load[i] != 1) continue;
        /* Never synthesize missing models of a dormant preview. Existing
         * default objects and map-owned resources still require repair. */
        const ms_file *f = x->files + models[i].file;
        if (!w->res[i] && sh_modserve_scope_enabled() &&
            sh_modserve_scope_mode_get() == SH_MODSERVE_MODE_EDITOR &&
            x->bundles[f->bundle].root_build &&
            (x->bundles[f->bundle].rank < 0 ||
             (f->defer_revision && f->defer_revision == x->scope_revision))) continue;
        ms_hold_unlock(pass);
        visited++;
        if (!fn(context, models[i].name, w->res[i])) break;
    }
done:
    if (!visited && named && ms_hold_verified(x, head_slot, pass))
        *named = ms_raise_names(head_slot, pass->set, pass->n, out);
    return visited;
}

int sh_modserve_maintain_models(const void *head_slot, sh_modserve_held_model_fn fn, void *context,
                                sh_modserve_holds *out, int *named)
{
    int visited;
    ms_hold_pass pass = {0};
    ms_held_model_walk w = {0};
    InterlockedIncrement(&g_readers);
    __try { visited = ms_maintain_models(g_index, head_slot, fn, context, out, named, &pass, &w); }
    __finally {
        ms_hold_end(&pass);
        free(w.res);
        free(w.load);
        InterlockedDecrement(&g_readers);
    }
    return visited;
}

int sh_modserve_held_models(const void *head_slot, sh_modserve_held_model_fn fn, void *context,
                            sh_modserve_holds *out)
{
    return sh_modserve_maintain_models(head_slot, fn, context, out, NULL);
}

unsigned sh_modserve_load_keep_lifetime(void *resource, void (*load)(void *), unsigned *was)
{
    unsigned char *r = (unsigned char *)resource;
    unsigned before, after;
    before = *(unsigned *)(r + MS_RES_LEVEL);
    if (was) *was = before;
    load(resource);
    after = *(unsigned *)(r + MS_RES_LEVEL);
    if (after != before) *(unsigned *)(r + MS_RES_LEVEL) = before;
    return after;
}

int sh_modserve_inplace_keeper(int mark_depth, int work)
{
    return mark_depth <= 0 && work > 0;
}

int sh_modserve_load_left_to_engine(unsigned lifetime, unsigned state, int persist)
{
    return persist != 1 && lifetime == 4 && !(state & 1);
}

int sh_modserve_editor_refs(const sh_modserve_plan *plan, sh_modserve_ref_fn fn, void *context)
{
    const ms_index *x;
    int i, calls = 0;
    if (!plan || !fn) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return 0; }
    for (i = 0; i < plan->count; ++i) {
        const sh_modserve_step *s = &plan->steps[i];
        size_t len = 0;
        unsigned char *text;
        mc_lex l;
        mc_tok t;
        if (s->rank != SH_MODSERVE_RANK_SEDEF || s->ready != 1 || s->file < 0 || s->file >= x->nfiles) continue;
        text = ms_file_bytes(&x->files[s->file], &len);
        if (!text) continue;
        l.t = (const char *)text;
        l.len = len;
        l.pos = 0;
        while ((t = mc_next(&l)).kind != MC_END) {
            const char *type = NULL;
            mc_tok v;
            char *name, *rq;
            int surface;
            if (t.kind != MC_WORD) continue;
            if (t.n == 11 && !_strnicmp(t.p, "animWebDecl", 11)) type = "animWeb";
            else if (t.n == 6 && !_strnicmp(t.p, "fxDecl", 6)) type = "fx";
            else if (t.n == 15 && !_strnicmp(t.p, "renderModelName", 15)) type = "md6Def";
            else if (t.n == 12 && !_strnicmp(t.p, "previewImage", 12)) type = "material";
            else continue;
            if (mc_peek(&l).kind != MC_EQ) continue;
            mc_next(&l);
            v = mc_next(&l);
            if (v.kind != MC_STR || v.n < 3 || !(name = sh_textn(v.p + 1, v.n - 2))) continue;
            /* A render model that is not an md6 is not a decl. */
            if (!strcmp(type, "md6Def") && (strlen(name) < 4 || _stricmp(name + strlen(name) - 4, ".md6"))) {
                free(name);
                continue;
            }
            /* A surface is the game's own decl: the game parses and keeps it. */
            rq = sh_textf("generated/decls/%s/%s.decl", type, name);
            surface = rq && sh_modserve_is_surface(rq);
            free(rq);
            if (!surface) {
                fn(context, type, name, s->name);
                calls++;
            }
            free(name);
        }
        HeapFree(GetProcessHeap(), 0, text);
    }
    sh_modserve_read_end();
    return calls;
}

int sh_modserve_plan_run(sh_modserve_plan *plan, const sh_modserve_engine_ops *ops, const char *phase)
{
    ms_index *x;
    int i, k, ready = 0;
    unsigned char *failed, *stock;
    int *failed_at;
    if (!plan || !ops || !ops->source_registered || !ops->register_file || !ops->load) return -1;
    sh_modserve_read_begin();
    x = g_index;
    if (!x) { sh_modserve_read_end(); return -1; }
    if (!phase) phase = "plan";
    failed = (unsigned char *)calloc((size_t)plan->count + 1, 1);
    stock = (unsigned char *)calloc((size_t)plan->count + 1, 1);
    failed_at = calloc((size_t)x->nfiles + 1, sizeof *failed_at);
    if (!failed || !stock || !failed_at) {
        free(failed_at); free(failed); free(stock); sh_modserve_read_end(); return -1;
    }
    /* 1: publish every source, so a parse that names another mod decl finds it. */
    for (i = 0; i < plan->count; ++i) {
        sh_modserve_step *s = &plan->steps[i];
        ms_file *f = (ms_file *)ms_serving_file(x, s->file);
        s->ready = 0;
        if (s->blocked) {
            failed[i] = 1;
            ms_log("%s: %s '%s' (%s) BLOCKED: %s", phase, s->type, s->name, s->bundle_id, s->blocked);
            continue;
        }
        if (f->withdrawn == 2) { stock[i] = 2; continue; }
        if (f->withdrawn == 1) {
            /* Withdrawn by an earlier pass (a model SnapMap cannot load, or a
             * parse the engine refused): its bytes are not parsed again. */
            failed[i] = 1;
            InterlockedExchange(&f->reg_state, -1);
            ms_log("%s: %s '%s' (%s) NOT READY: withdrawn earlier in this session", phase, s->type, s->name,
                   s->bundle_id);
            continue;
        }
        if (f->reg_state == 1 || (s->source_only && f->plan_seen == -1)) continue;
        {
            int known = ops->source_registered(ops->context, s->type, s->name) == 1;
            char *model = NULL;
            /* An animWeb whose models block names a model nothing provides is refused by the engine's parse
             * (a C++ throw per load): its file is withdrawn, a stock decl it shadowed serves again, and a new
             * name is never registered. */
            if (!_stricmp(s->type, "animWeb") && ms_animweb_unresolved(x, f, ops, !known, &model)) {
                ms_refuse_file(x, f);
                if (f->withdrawn == 2) {
                    InterlockedExchange(&f->reg_state, 1);
                    stock[i] = 2;
                    ms_log("%s: animWeb '%s' (%s) shadow WITHDRAWN: it names model '%s', which neither a bundle nor "
                           "the game provides; the game's own animWeb is served", phase, s->name, s->bundle_id, model);
                    ms_console("%s: its animation file %s names the model %s, which SnapMap cannot load, so "
                               "the game's own animation is used. Name a model SnapMap has, then press Refresh.",
                               ms_label(&x->bundles[f->bundle]), f->path ? f->path : f->request, model);
                } else {
                    failed[i] = 1;
                    InterlockedExchange(&f->reg_state, -1);
                    ms_log("%s: animWeb '%s' (%s) NOT READY: it names model '%s', which neither a bundle nor the game "
                           "provides; withdrawn and not registered (the engine would refuse it)", phase, s->name,
                           s->bundle_id, model);
                    if (!ms_refusal_notice(x, f)) ms_console("%s: %s was not loaded because it names the model %s, which SnapMap cannot "
                               "load (it is campaign-only or missing). Name a model SnapMap has, then press Refresh.",
                               ms_label(&x->bundles[f->bundle]), f->path ? f->path : f->request, model);
                }
                free(model);
                continue;
            }
            if (known) {
                /* A shadow the engine already knows is a stock decl: the provider
                 * serves its bytes, and it is never reloaded here. */
                if (s->shadow) stock[i] = 1;
                continue;
            }
        }
        if (ops->held) {
            /* Registering a file re-parses a resource the engine already holds
             * under that name; a permanent one is left to the game as `load`
             * leaves it, so this pass never binds it to its level-1 objects. */
            unsigned hstate = 0, hlife = 0;
            if (ops->held(ops->context, s->type, s->name, &hstate, &hlife) == 1 &&
                sh_modserve_load_left_to_engine(hlife, hstate, s->persist)) {
                stock[i] = 3;
                ms_log("%s: %s '%s' (%s) left to the game: permanent, %s (state 0x%02x lifetime %u); not registered "
                       "by this pass, whose registration would re-parse it in place; the provider serves these bytes "
                       "whenever the game parses it", phase, s->type, s->name, s->bundle_id,
                       (hstate & 3) == 2 ? "not parsed yet" : "already parsed", hstate & 0xff, hlife);
                continue;
            }
        }
        if (!ops->register_file(ops->context, s->type, s->name, s->reg_path)) {
            failed[i] = 1;
            InterlockedExchange(&f->reg_state, -1);
            ms_log("%s: %s '%s' (%s) NOT READY: DeclRegisterFile('%s') refused", phase, s->type, s->name,
                   s->bundle_id, s->reg_path);
        }
    }
    if (ops->sources_published) ops->sources_published(ops->context);
    /* 2: load in dependency order; a step whose needed decl failed is skipped. */
    for (i = 0; i < plan->count; ++i) {
        sh_modserve_step *s = &plan->steps[i];
        ms_file *f = (ms_file *)ms_serving_file(x, s->file);
        unsigned state = 0, lifetime = 0;
        int dep_failed = -1, loaded;
        /* Record only completed failures, preserving the original cycle
         * break and earliest failed dependency without a quadratic scan. */
        if (i && failed[i - 1]) failed_at[plan->steps[i - 1].file] = i;
        if (f->withdrawn == 2) { s->ready = 1; ready++; continue; }
        if (failed[i] || f->withdrawn == 1) {
            if (f->withdrawn == 1 && !failed[i])
                ms_log("%s: %s '%s' (%s) NOT READY: a needed decl was withdrawn", phase, s->type, s->name, s->bundle_id);
            failed[i] = 1;
            s->ready = -1;
            continue;
        }
        if (f->reg_state == 1) { s->ready = 1; ready++; continue; }
        if (stock[i] == 2) { s->ready = 1; ready++; continue; }   /* withdrawn: the stock decl serves */
        if (stock[i] == 3) {
            /* Held permanent: left unregistered and unloaded (logged above). Not
             * remembered as registered, so a pass that keeps its decls still can. */
            s->ready = 1;
            ready++;
            continue;
        }
        if (stock[i]) {
            /* Remembered as ready, so later loads of the map skip it quietly. */
            InterlockedExchange(&f->reg_state, 1);
            s->ready = 1;
            ready++;
            ms_log("%s: %s '%s' (%s) shadows a stock decl; served by the provider", phase, s->type, s->name,
                   s->bundle_id);
            continue;
        }
        for (k = 0; f->withdrawn != 3 && k < f->need_count; ++k) {
            int p = x->needs[f->need_first + k].file;
            if (p >= 0 && failed_at[p] && (dep_failed < 0 || failed_at[p] - 1 < dep_failed))
                dep_failed = failed_at[p] - 1;
        }
        if (dep_failed >= 0) {
            failed[i] = 1;
            s->ready = -1;
            ms_log("%s: %s '%s' (%s) NOT READY: needs %s '%s', which failed", phase, s->type, s->name,
                   s->bundle_id, plan->steps[dep_failed].type, plan->steps[dep_failed].name);
            continue;
        }
        if (s->source_only) {
            s->ready = 1;
            ++ready;
            continue;
        }
        loaded = ops->load(ops->context, s->type, s->name, s->persist, &state, &lifetime);
        if (loaded == SH_MODSERVE_LOAD_LEFT) {
            /* A permanent decl: this pass neither parses nor re-parses it
             * (sh_modserve_load_left_to_engine). The line carries the state and
             * lifetime the decl had before the load. */
            InterlockedExchange(&f->reg_state, 1);
            s->ready = 1;
            ready++;
            ms_log("%s: %s '%s' (%s) left to the game: permanent, %s (state 0x%02x lifetime %u); the provider "
                   "serves these bytes whenever the game parses it", phase, s->type, s->name, s->bundle_id,
                   (state & 3) == 2 ? "not parsed yet" : "already parsed", state & 0xff, lifetime);
        } else if (loaded == SH_MODSERVE_LOAD_REFUSED) {
            /* The parse failed although the load reports success: withdrawn,
             * so no later pass or demand load parses these bytes again. */
            char why[300];
            why[0] = 0;
            if (ops->refusal) ops->refusal(ops->context, why, sizeof why);
            ms_refuse_file(x, f);
            failed[i] = f->withdrawn != 2;
            s->ready = failed[i] ? -1 : 1;
            if (!failed[i]) ready++;
            ms_log("%s: %s '%s' (%s) NOT READY: the engine refused its parse%s%s; withdrawn, not loaded again", phase,
                   s->type, s->name, s->bundle_id, why[0] ? ": " : "", why);
            {
                char *nl = strpbrk(why, "\r\n");
                if (nl) *nl = 0;
                if (!ms_refusal_notice(x, f)) ms_console("%s: the game could not read %s%s%s. Fix the file and press Refresh.",
                           ms_label(&x->bundles[f->bundle]), f->path ? f->path : f->request, why[0] ? ": " : "", why);
            }
        } else if (loaded) {
            InterlockedExchange(&f->reg_state, 1);
            s->ready = 1;
            ready++;
            ms_log("%s: %s '%s' (%s) READY: state 0x%02x lifetime %u", phase, s->type, s->name, s->bundle_id,
                   state & 0xff, lifetime);
        } else {
            failed[i] = 1;
            s->ready = -1;
            InterlockedExchange(&f->reg_state, -1);
            ms_log("%s: %s '%s' (%s) NOT READY: state 0x%02x lifetime %u", phase, s->type, s->name,
                   s->bundle_id, state & 0xff, lifetime);
        }
    }
    /* What this run settled ready is not visited again by a later pass of
     * the same steps (sh_modserve_plan_unvisited). */
    for (i = 0; i < plan->count; ++i) {
        const sh_modserve_step *s = plan->steps + i;
        if (s->ready != 1) continue;
        volatile LONG *seen = (volatile LONG *)&ms_serving_file(x, s->file)->plan_seen;
        if (s->source_only) InterlockedCompareExchange(seen, -1, 0);
        else InterlockedExchange(seen, 1);
    }
    free(failed_at);
    free(failed);
    free(stock);
    sh_modserve_read_end();
    return ready;
}

int sh_modserve_plan_unvisited(const sh_modserve_plan *plan)
{
    const ms_index *x;
    int i, n = 0;
    if (!plan) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (x) {
        for (i = 0; i < plan->count; ++i) {
            const ms_file *f;
            if (plan->steps[i].file < 0 || plan->steps[i].file >= x->nfiles) continue;
            f = ms_serving_file(x, plan->steps[i].file);
            if (InterlockedCompareExchange((volatile LONG *)&f->reg_state, 0, 0) == -1 ||
                (f->withdrawn && f->withdrawn != 3))
                continue;   /* failed or withdrawn: no pass parses it again */
            LONG seen = InterlockedCompareExchange((volatile LONG *)&f->plan_seen, 0, 0);
            if (!seen || (seen == -1 && !plan->steps[i].source_only)) n++;
        }
    }
    sh_modserve_read_end();
    return n;
}


/* ------------------------------------------------------------------ requirements (apply) */

/* The cvars the requirements set and the bundles whose lines ran, across
 * tables (a rescan replaces the index, not this state). A cvar entry exists
 * while an accepted bundle needs it or while this layer holds the value it
 * displaced; a cvar is restored only when no bundle needs it any more and
 * nobody else changed it since. Written by the pass (main thread) under
 * g_req_lock; the reports and an index build read it shared. */
typedef struct ms_held {
    char *name;                           /* malloc'd, any length */
    char *want;                           /* the value the accepted bundles ask (malloc'd) */
    char *original;                       /* what this layer displaced, whole (owned only; malloc'd) */
    char *owner;                          /* the name of the earliest install asking it (malloc'd) */
    int needed;                           /* an accepted bundle asks it (this pass) */
    int owned;                            /* this layer changed the cvar at least once */
    int tracked;                          /* also holds a value already set by a script */
    int state;                            /* 1 live, 0 not applied yet, -1 not live */
    char *why;                            /* not live: the cause (malloc'd), or NULL */
} ms_held;

/* Replace *dst with a copy of `text` (NULL clears it). */
static void ms_req_set(char **dst, const char *text)
{
    if (*dst == text || (*dst && text && !strcmp(*dst, text))) return;
    char *copy = text ? _strdup(text) : NULL;
    if (text && !copy) return;
    free(*dst);
    *dst = copy;
}

static void ms_held_free(ms_held *h)
{
    free(h->name);
    free(h->want);
    free(h->original);
    free(h->owner);
    free(h->why);
}

typedef struct ms_active {
    char id[100], *who;                   /* who: the mod's name (malloc'd) */
    char **deact;                         /* its deactivate lines, run when it stops (malloc'd) */
    int ndeact, act_ran, act_total;
} ms_active;

static SRWLOCK g_req_lock = SRWLOCK_INIT;
static ms_held *g_held;
static int g_nheld, g_cheld;
static ms_active *g_active;
static int g_nactive, g_cactive;
/* Ids whose requirements ran and then stopped (the map scope withdrew them,
 * or they were removed), until they start again: the report says "restored"
 * instead of "not applied yet". */
static char (*g_stopped)[100];
static int g_nstopped, g_cstopped;

static int ms_stopped_find(const char *id)
{
    int i;
    for (i = 0; i < g_nstopped; ++i) if (!strcmp(g_stopped[i], id)) return i;
    return -1;
}

static void ms_stopped_set(const char *id, int stopped)
{
    int i = ms_stopped_find(id);
    if (!stopped) {
        if (i >= 0) { memmove(&g_stopped[i], &g_stopped[i + 1], sizeof *g_stopped * (size_t)(g_nstopped - i - 1)); g_nstopped--; }
        return;
    }
    if (i >= 0 || !ms_grow((void **)&g_stopped, &g_cstopped, g_nstopped + 1, sizeof *g_stopped)) return;
    strncpy_s(g_stopped[g_nstopped++], sizeof *g_stopped, id, _TRUNCATE);
}

/* 1 when bundle b has at least one cvar active under the open map's rule state. */
static int ms_req_has_active_cvars(const ms_bundle *b)
{
    int k;
    for (k = 0; b && k < b->req_ncvars; ++k) if (ms_req_cvar_active(b, k)) return 1;
    return 0;
}

/* Accepted: admitted, not lost a conflict (ms_req_conflicts), and in scope for
 * the current map (modserve.h, map scope). */
static int ms_req_accepted(const ms_bundle *b)
{
    return b->admitted && b->req_text && !InterlockedCompareExchange((volatile LONG *)&b->req_lost_to, 0, 0) &&
           (ms_req_has_active_cvars(b) || (ms_req_cmds_active(b) && (b->req_nact || b->req_ndeact))) &&
           !InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0);
}

/* The order requirements are decided in: bundles the open map declares first (one the map chose for a cvar it asks
 * before the others, then in row order), then the others (every bundle with map scope off) oldest install first. 1 when `a` is decided after `b`. Install order
 * never decides between a map's own rows, so every player of the map gets the same result. */
static int ms_req_after(const ms_index *x, int a, int b)
{
    LONG ra = InterlockedCompareExchange((volatile LONG *)&x->bundles[a].rank, 0, 0);
    LONG rb = InterlockedCompareExchange((volatile LONG *)&x->bundles[b].rank, 0, 0);
    LONG ca = InterlockedCompareExchange((volatile LONG *)&x->bundles[a].req_chosen, 0, 0);
    LONG cb = InterlockedCompareExchange((volatile LONG *)&x->bundles[b].req_chosen, 0, 0);
    if ((ra >= 0) != (rb >= 0)) return rb >= 0;
    if (ra >= 0 && !ca != !cb) return cb != 0;
    if (ra >= 0) return ra > rb;
    return ms_newer(x, a, b);
}

/* The bundles for which `keep` holds, in decision order (ms_req_after). */
static int ms_req_order(const ms_index *x, int *order, int (*keep)(const ms_bundle *))
{
    int i, j, n = 0;
    for (i = 0; i < x->nbundles; ++i) if (keep(&x->bundles[i])) order[n++] = i;
    for (i = 1; i < n; ++i)
        for (j = i; j > 0 && ms_req_after(x, order[j - 1], order[j]); --j) { int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
    return n;
}

/* Its requirements apply for the current listing: admitted, asks active cvars, in scope. */
static int ms_req_contends(const ms_bundle *b)
{
    return b->admitted && b->req_text && ms_req_has_active_cvars(b) &&
           !InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0);
}

/* The first active cvar of `b` that `w` asks at another value: its index in each. */
static int ms_req_clash(const ms_bundle *b, const ms_bundle *w, int *bk, int *wm)
{
    int k, m;
    for (k = 0; k < b->req_ncvars; ++k) {
        if (!ms_req_cvar_active(b, k)) continue;
        for (m = 0; m < w->req_ncvars; ++m)
            if (ms_req_cvar_active(w, m) && !_stricmp(w->req_cvars[m].name, b->req_cvars[k].name) &&
                !sh_map_cvar_same(w->req_cvars[m].value, b->req_cvars[k].value)) {
                *bk = k;
                *wm = m;
                return 1;
            }
    }
    return 0;
}

/* "com_maxFps=60 lost to <mod>, ... which asks "120"" for a bundle that lost
 * (malloc'd), or NULL. */
static char *ms_req_lost_text(const ms_index *x, const ms_bundle *b)
{
    LONG to = InterlockedCompareExchange((volatile LONG *)&b->req_lost_to, 0, 0);
    const ms_bundle *w;
    int k = 0, m = 0;
    if (!x || to <= 0 || to > x->nbundles) return NULL;
    w = &x->bundles[to - 1];
    if (!ms_req_clash(b, w, &k, &m)) return _strdup("a cvar lost a conflict");
    if (w->rank >= 0 && b->rank >= 0 && w->req_chosen && !b->req_chosen)
        return sh_textf("%s=%s lost to %s, which this map chose and asks \"%s\"", b->req_cvars[k].name,
                        b->req_cvars[k].value, ms_label(w), w->req_cvars[m].value);
    if (w->rank >= 0 && b->rank >= 0)
        return sh_textf("%s=%s lost to %s, which this map lists first and asks \"%s\"", b->req_cvars[k].name,
                        b->req_cvars[k].value, ms_label(w), w->req_cvars[m].value);
    if (w->rank >= 0)
        return sh_textf("%s=%s lost to %s, which this map uses and asks \"%s\"", b->req_cvars[k].name,
                        b->req_cvars[k].value, ms_label(w), w->req_cvars[m].value);
    return sh_textf("%s=%s lost to %s, installed earlier, which asks \"%s\"", b->req_cvars[k].name,
                    b->req_cvars[k].value, ms_label(w), w->req_cvars[m].value);
}

/* Requirement conflicts for the current listing (caller holds the build lock: ms_scope_compute). Bundles whose
 * requirements apply contend in decision order (ms_req_after); one asking a cvar that an earlier-decided
 * bundle asks at another value loses, so a row never loses to an install. Returns the bundles changed. */
int ms_req_conflicts(ms_index *x)
{
    int *order, n, i, j, changed = 0;
    if (!x || !x->nbundles) return 0;
    order = (int *)malloc(sizeof(int) * (size_t)x->nbundles);
    if (!order) return 0;
    n = ms_req_order(x, order, ms_req_contends);
    for (i = 0; i < x->nbundles; ++i)
        if (!ms_req_contends(&x->bundles[i]) && InterlockedExchange(&x->bundles[i].req_lost_to, 0)) changed++;
    for (i = 0; i < n; ++i) {
        ms_bundle *b = &x->bundles[order[i]];
        LONG to = 0, was;
        int k = 0, m = 0;
        for (j = 0; j < i && !to; ++j) {
            const ms_bundle *e = &x->bundles[order[j]];
            if (InterlockedCompareExchange((volatile LONG *)&e->req_lost_to, 0, 0)) continue;
            if (ms_req_clash(b, e, &k, &m)) to = order[j] + 1;
        }
        was = InterlockedExchange(&b->req_lost_to, to);
        if (was == to) continue;
        changed++;
        if (to) {
            const ms_bundle *e = &x->bundles[to - 1];
            ms_log("requirements: conflict: %s: %s asks \"%s\", %s asks \"%s\"; %s, %s, loses and its requirements are "
                   "not applied", b->req_cvars[k].name, ms_label(b), b->req_cvars[k].value, ms_label(e),
                   e->req_cvars[m].value, ms_label(b),
                   e->rank >= 0 && b->rank >= 0 && e->req_chosen && !b->req_chosen ? "which this map did not choose"
                   : e->rank >= 0 && b->rank >= 0 ? "listed after it in this map"
                   : e->rank >= 0              ? "which this map does not use"
                                               : "the later install");
        }
    }
    free(order);
    return changed;
}

static ms_held *ms_held_find(const char *name)
{
    int i;
    for (i = 0; i < g_nheld; ++i) if (!_stricmp(g_held[i].name, name)) return &g_held[i];
    return NULL;
}

static ms_active *ms_active_find(const char *id)
{
    int i;
    for (i = 0; i < g_nactive; ++i) if (!strcmp(g_active[i].id, id)) return &g_active[i];
    return NULL;
}

static void ms_active_drop(int i)
{
    int k;
    for (k = 0; k < g_active[i].ndeact; ++k) free(g_active[i].deact[k]);
    free(g_active[i].deact);
    free(g_active[i].who);
    memmove(&g_active[i], &g_active[i + 1], sizeof *g_active * (size_t)(g_nactive - i - 1));
    g_nactive--;
}

/* Set the bundle's requirements cause to `text` (NULL: none), kept in the arena; an unchanged text keeps the
 * string it has. */
static void ms_req_cause_set(ms_index *x, ms_bundle *b, const char *text)
{
    if (!text) { b->req_cause = NULL; return; }
    if (b->req_cause && !strcmp(b->req_cause, text)) return;
    b->req_cause = ms_strdup(x, text);
    if (!b->req_cause) b->req_cause = "requirements are not live";
}

/* A bundle's cvars are live when each one's entry is live at its value. Caller holds g_req_lock (shared is
 * enough: it writes only the bundle). */
static void ms_req_mark_bundle(ms_index *x, ms_bundle *b)
{
    int k, unmet = 0;
    ms_text names = { NULL, 0, 0, 0 };
    char *text;
    if (InterlockedCompareExchange(&b->req_lost_to, 0, 0)) {
        char *lost = ms_req_lost_text(x, b);
        text = lost ? sh_textf("requirement %s", lost) : NULL;
        free(lost);
        ms_req_cause_set(x, b, text ? text : "requirements are not live");
        free(text);
        InterlockedExchange(&b->req_live, 0);
        return;
    }
    if (InterlockedCompareExchange(&b->req_off, 0, 0)) {
        ms_req_cause_set(x, b, "its requirements apply only in maps that use it");
        InterlockedExchange(&b->req_live, 0);
        return;
    }
    for (k = 0; k < b->req_ncvars; ++k) {
        const ms_held *h;
        if (!ms_req_cvar_active(b, k)) continue;
        h = ms_held_find(b->req_cvars[k].name);
        if (h && h->state == 1 && sh_map_cvar_same(h->want, b->req_cvars[k].value)) continue;
        if (names.n) ms_text_put(&names, ", ", 2);
        ms_text_put(&names, b->req_cvars[k].name, strlen(b->req_cvars[k].name));
        ms_text_put(&names, "=", 1);
        ms_text_put(&names, b->req_cvars[k].value, strlen(b->req_cvars[k].value));
        unmet++;
    }
    ms_text_put(&names, "", 1);
    if (unmet) {
        text = sh_textf("requirement%s %s %s not live", unmet > 1 ? "s" : "", names.p && !names.oom ? names.p : "",
                        unmet > 1 ? "are" : "is");
        ms_req_cause_set(x, b, text ? text : "requirements are not live");
        free(text);
    } else ms_req_cause_set(x, b, NULL);
    free(names.p);
    InterlockedExchange(&b->req_live, unmet ? 0 : 1);
}

static int ms_req_has_text(const ms_bundle *b) { return b->admitted && b->req_text != NULL; }

/* At index build, after ms_req_conflicts: the log lines (once per bundle and requirements text) and the
 * liveness the held state already gives, so a bundle whose cvars a pass made live serves as live. */
void ms_req_index(ms_index *x, const ms_index *old)
{
    int *order, n = 0, i, k;
    order = (int *)malloc(sizeof(int) * (size_t)(x->nbundles ? x->nbundles : 1));
    if (!order) return;
    n = ms_req_order(x, order, ms_req_has_text);
    for (i = 0; i < n; ++i) {
        const ms_bundle *b = &x->bundles[order[i]];
        int seen = 0;
        if (old) {
            int o = ms_bundle_describe(old, b->hash, 1);
            seen = o >= 0 && old->bundles[o].req_text && !strcmp(old->bundles[o].req_text, b->req_text) &&
                   !old->bundles[o].req_lost_to == !b->req_lost_to;
        }
        if (seen || b->req_lost_to) continue;
        for (k = 0; k < b->req_ncvars; ++k)
            ms_log("requirements: %s=%s for %s", b->req_cvars[k].name, b->req_cvars[k].value, ms_label(b));
        if (b->req_nact || b->req_ndeact)
            ms_log("requirements: %d activate and %d deactivate command(s) for %s", b->req_nact, b->req_ndeact, ms_label(b));
    }
    free(order);
    AcquireSRWLockShared(&g_req_lock);
    for (i = 0; i < x->nbundles; ++i)
        if (x->bundles[i].admitted && ms_req_needs(&x->bundles[i])) ms_req_mark_bundle(x, &x->bundles[i]);
    ReleaseSRWLockShared(&g_req_lock);
}

int sh_modserve_requirements(void)
{
    const ms_index *x;
    int i, k, n = 0, j, dup;
    sh_modserve_read_begin();
    x = g_index;
    for (i = 0; x && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        if (!ms_req_accepted(b)) continue;
        for (k = 0; k < b->req_ncvars; ++k) {
            if (!ms_req_cvar_active(b, k)) continue;
            dup = 0;
            for (j = 0; j < i && !dup; ++j) {
                const ms_bundle *e = &x->bundles[j];
                int m;
                if (!ms_req_accepted(e)) continue;
                for (m = 0; m < e->req_ncvars && !dup; ++m)
                    dup = ms_req_cvar_active(e, m) && !_stricmp(e->req_cvars[m].name, b->req_cvars[k].name);
            }
            for (j = 0; j < k && !dup; ++j)
                dup = ms_req_cvar_active(b, j) && !_stricmp(b->req_cvars[j].name, b->req_cvars[k].name);
            n += !dup;
        }
    }
    sh_modserve_read_end();
    return n;
}

int sh_modserve_requirements_held(void)
{
    const ms_index *x;
    int i, any;
    sh_modserve_read_begin();
    x = g_index;
    AcquireSRWLockShared(&g_req_lock);
    any = g_nheld > 0 || g_nactive > 0;
    ReleaseSRWLockShared(&g_req_lock);
    for (i = 0; !any && x && i < x->nbundles; ++i) any = ms_req_accepted(&x->bundles[i]);
    sh_modserve_read_end();
    return any;
}

/* The held cvars `pick` selects (1 needed, 2 not live, 3 changed and live, 4 flagged) as "name=value, ...",
 * whole (malloc'd; "" when none). */
static char *ms_held_names(int pick, const unsigned char *flag)
{
    int i;
    ms_text out = { NULL, 0, 0, 0 };
    for (i = 0; i < g_nheld; ++i) {
        const ms_held *h = &g_held[i];
        if (!h->needed) continue;
        if (pick == 2 && h->state == 1) continue;
        if (pick == 3 && !(flag && flag[i] && h->state == 1)) continue;
        if (pick == 4 && !(flag && flag[i])) continue;
        if (out.n) ms_text_put(&out, ", ", 2);
        ms_text_put(&out, h->name, strlen(h->name));
        ms_text_put(&out, "=", 1);
        ms_text_put(&out, h->want, strlen(h->want));
    }
    ms_text_put(&out, "", 1);
    if (out.oom) { free(out.p); return _strdup("(out of memory)"); }
    return out.p;
}

static int ms_req_line(const sh_modserve_gate_ops *ops, const char *phase, const char *id, const char *line)
{
    int ok = 0;
    if (ops && ops->command) ok = ops->command(ops->context, line) == 1;
    if (ok) ms_log("requirements: %s: command \"%s\"", id, line);
    else ms_log("%s: requirements: %s: command \"%s\" NOT run (the command buffer is unavailable)", phase, id, line);
    return ok;
}

static const char *ms_refusal(int code)
{
    if (code == SH_MODSERVE_GATE_READ_ONLY) return "the engine marks it read-only";
    if (code == SH_MODSERVE_GATE_INIT_ONLY) return "the engine allows it only on the command line";
    return "the engine refused the value";
}

int sh_modserve_requirements_apply(const sh_modserve_gate_ops *ops, const char *phase, sh_modserve_gates *out)
{
    ms_index *x;
    sh_modserve_gates r;
    unsigned char *changed = NULL, *queued = NULL, *restoring = NULL, *refused = NULL;
    char **target = NULL;
    char *names = NULL;
    int i, k, result, slots = 0;
    memset(&r, 0, sizeof r);
    if (!phase) phase = "plan";
    sh_modserve_read_begin();
    x = g_index;
    AcquireSRWLockExclusive(&g_req_lock);
    for (i = 0; i < g_nheld; ++i) g_held[i].needed = 0;
    /* What the accepted bundles ask, the first in decision order (the open
     * map's rows first, ms_req_after) naming each cvar. */
    if (x) {
        int *order = (int *)malloc(sizeof(int) * (size_t)(x->nbundles ? x->nbundles : 1)), n = 0;
        if (order) {
            n = ms_req_order(x, order, ms_req_accepted);
            for (i = 0; i < n; ++i) {
                const ms_bundle *b = &x->bundles[order[i]];
                for (k = 0; k < b->req_ncvars; ++k) {
                    ms_held *h;
                    if (!ms_req_cvar_active(b, k)) continue;
                    h = ms_held_find(b->req_cvars[k].name);
                    if (h && h->needed) continue;
                    if (!h) {
                        char *name = _strdup(b->req_cvars[k].name);
                        if (!name || !ms_grow((void **)&g_held, &g_cheld, g_nheld + 1, sizeof *g_held)) {
                            free(name);
                            continue;
                        }
                        h = &g_held[g_nheld++];
                        memset(h, 0, sizeof *h);
                        h->name = name;
                    }
                    if (!h->want || strcmp(h->want, b->req_cvars[k].value)) {
                        char *want = _strdup(b->req_cvars[k].value);
                        if (!want) continue;
                        free(h->want);
                        h->want = want;
                        h->state = 0;
                    }
                    ms_req_set(&h->owner, ms_label(b));
                    h->needed = 1;
                    r.needed++;
                }
            }
            free(order);
        }
    }
    /* Nothing asked and nothing held: no cvar is read or set, no line runs. */
    if (!r.needed && !g_nheld && !g_nactive) {
        for (i = 0; x && i < x->nbundles; ++i) if (x->bundles[i].admitted && ms_req_needs(&x->bundles[i])) ms_req_mark_bundle(x, &x->bundles[i]);
        ReleaseSRWLockExclusive(&g_req_lock);
        sh_modserve_read_end();
        if (out) *out = r;
        return 0;
    }
    /* Lines of bundles whose requirements stopped (uninstalled, removed, dropped
     * by a rescan, lost a conflict) run first; their cvars are released below. */
    for (i = g_nactive - 1; i >= 0; --i) {
        int still = 0, b;
        for (b = 0; x && b < x->nbundles && !still; ++b)
            still = ms_req_accepted(&x->bundles[b]) && ms_req_cmds_active(&x->bundles[b]) && !strcmp(x->bundles[b].id, g_active[i].id);
        if (still) continue;
        if (g_active[i].ndeact && (!ops || !ops->command)) continue;   /* kept until a pass can run its lines */
        ms_log("%s: requirements of %s stopped%s", phase, g_active[i].who,
               g_active[i].ndeact ? "; running its deactivate commands" : "");
        for (k = 0; k < g_active[i].ndeact; ++k)
            r.commands += ms_req_line(ops, phase, g_active[i].id, g_active[i].deact[k]);
        ms_stopped_set(g_active[i].id, 1);
        ms_active_drop(i);
    }
    if (!ops || !ops->read || !ops->set) {
        names = ms_held_names(1, NULL);
        if (r.needed) ms_log("%s: requirements %s NOT applied: the cvar system is unavailable", phase, names ? names : "");
        free(names);
        names = NULL;
        for (i = 0; i < g_nheld; ++i)
            if (g_held[i].needed) {
                g_held[i].state = -1;
                ms_req_set(&g_held[i].why, "the cvar system is unavailable");
            }
        r.not_live = r.needed;
        goto finish;
    }
    slots = g_nheld;
    changed = (unsigned char *)calloc((size_t)g_nheld + 1, 1);
    queued = (unsigned char *)calloc((size_t)g_nheld + 1, 1);
    restoring = (unsigned char *)calloc((size_t)g_nheld + 1, 1);
    refused = (unsigned char *)calloc((size_t)g_nheld + 1, 1);
    target = (char **)calloc((size_t)g_nheld + 1, sizeof(char *));
    if (!changed || !queued || !restoring || !refused || !target) {
        ms_log("%s: requirements NOT applied: out of memory", phase);
        for (i = 0; i < g_nheld; ++i) if (g_held[i].needed) { g_held[i].state = -1; ms_req_set(&g_held[i].why, "out of memory"); }
        r.not_live = r.needed;
        goto finish;
    }
    /* Phase 1: read every affected cvar, then set what differs. */
    for (i = 0; i < g_nheld; ++i) {
        ms_held *h = &g_held[i];
        char *now = NULL;
        int set;
        if (h->needed && ops->allow_requirement && !ops->allow_requirement(h->name, h->want)) {
            /* Keep r.needed so the bundle fails its gate. A previously held
             * solo value takes the normal release path, including readback. */
            ms_log("%s: requirement %s unavailable in a shared session", phase, h->name);
            h->state = -1;
            h->needed = 0;
        }
        if (!h->needed && !h->tracked) continue;
        if (ops->read(ops->context, h->name, &now) != 1) {
            refused[i] = 1;
            if (h->needed) { h->state = -1; ms_req_set(&h->why, "the engine has no such cvar"); }
            else { sh_map_cvar_release(SH_CVAR_REQUIREMENT, h->name); h->tracked = h->owned = 0; }
            free(now);
            continue;
        }
        if (h->needed) {
            ms_req_set(&target[i], h->want);
            if (sh_map_cvar_same(now, h->want)) {
                h->tracked = sh_map_cvar_hold(SH_CVAR_REQUIREMENT, h->name, now, now, NULL, NULL) == 1;
                free(now); continue;
            }
        } else {
            /* Changed by someone else since: theirs. */
            restoring[i] = 1;
            ms_req_set(&target[i], sh_map_cvar_restore_to(SH_CVAR_REQUIREMENT, h->name, now));
            if (target[i] && sh_map_cvar_same(now, target[i])) { free(now); continue; }
        }
        if (!target[i]) set = 0;
        else if (h->needed) set = sh_map_cvar_hold(SH_CVAR_REQUIREMENT, h->name, now, target[i], ops->set, ops->context);
        else set = ops->set(ops->context, h->name, target[i]);
        if (set != SH_MODSERVE_GATE_SET && set != SH_MODSERVE_GATE_QUEUED) {
            refused[i] = 1;
            if (h->needed) { h->state = -1; ms_req_set(&h->why, target[i] ? ms_refusal(set) : "out of memory"); }
            else ms_log("%s: requirement release: %s could not be restored to \"%s\" (%s)", phase, h->name,
                        target[i] ? target[i] : "", target[i] ? ms_refusal(set) : "out of memory");
            free(now);
            continue;
        }
        changed[i] = 1;
        r.changed++;
        if (set == SH_MODSERVE_GATE_QUEUED) { queued[i] = 1; r.queued++; }
        if (h->needed) h->tracked = 1;
        if (h->needed && !h->owned) { free(h->original); h->original = now; now = NULL; h->owned = 1; }
        free(now);
    }
    /* A queued set reaches the cvar only when the command buffer runs: drain
     * it here, between the phases, so the registration that follows is never
     * asked to parse a name the engine still resolves the old way. */
    if (r.queued) {
        if (ops->drain && ops->drain(ops->context) == 1) r.drained = 1;
        else {
            names = ms_held_names(4, queued);
            ms_log("%s: requirement set%s %s queued but the command buffer could not be drained", phase,
                   r.queued > 1 ? "s" : "", names && names[0] ? names : "(restore)");
            free(names);
            names = NULL;
        }
    }
    /* Phase 2: the registration pass runs only against read-back values. */
    for (i = 0; i < g_nheld; ++i) {
        ms_held *h = &g_held[i];
        char *now = NULL;
        if (refused[i] || (!h->needed && !restoring[i])) continue;
        if (ops->read(ops->context, h->name, &now) != 1) {
            if (h->needed) { h->state = -1; ms_req_set(&h->why, "the engine has no such cvar"); }
            free(now);
            continue;
        }
        if (h->needed) {
            if (sh_map_cvar_same(now, h->want)) { h->state = 1; ms_req_set(&h->why, NULL); }
            else {
                char *why = sh_textf("the engine kept \"%s\"", now);
                h->state = -1;
                ms_req_set(&h->why, why ? why : "the engine kept another value");
                free(why);
            }
        } else if (target[i] && sh_map_cvar_same(now, target[i])) {
            if (changed[i]) ms_log("%s: requirement released: %s restored to %s (no active bundle needs it)", phase, h->name,
                                   target[i]);
            if (h->owned) r.restored++;
            sh_map_cvar_release(SH_CVAR_REQUIREMENT, h->name);
            h->tracked = h->owned = 0;
        }
        free(now);
    }
    for (i = 0; i < g_nheld; ++i) if (g_held[i].needed && g_held[i].state == 1) r.live++;
    r.not_live = r.needed - r.live;
    names = ms_held_names(3, changed);
    if (names && names[0])
        ms_log("%s: requirements applied: %s (%s)", phase, names,
               r.drained ? "queued, live after a command-buffer drain" : "set directly, live immediately");
    free(names);
    names = NULL;
    if (r.not_live) {
        names = ms_held_names(2, NULL);
        ms_log("%s: requirements %s are NOT live; the steps of bundles that need them are blocked", phase, names ? names : "");
        free(names);
        names = NULL;
        for (i = 0; i < g_nheld; ++i)
            if (g_held[i].needed && g_held[i].state != 1)
                ms_log("%s: requirement %s=%s (%s) is not live: %s", phase, g_held[i].name, g_held[i].want,
                       g_held[i].owner ? g_held[i].owner : "", g_held[i].why && g_held[i].why[0] ? g_held[i].why : "not read back");
    }
finish:
    /* Entries neither asked nor holding a displaced value are done. */
    for (i = g_nheld - 1; i >= 0; --i)
        if (!g_held[i].needed && !g_held[i].tracked) {
            ms_held_free(&g_held[i]);
            memmove(&g_held[i], &g_held[i + 1], sizeof *g_held * (size_t)(g_nheld - i - 1));
            g_nheld--;
        }
    /* Lines of bundles whose requirements start, after their cvars. */
    for (i = 0; x && i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        ms_active *a;
        if (!ms_req_accepted(b) || !ms_req_cmds_active(b)) continue;
        a = ms_active_find(b->id);
        if (!a) {
            int ran = 0;
            if (b->req_nact && (!ops || !ops->command)) {
                ms_log("%s: requirements: %s: %d activate command(s) wait for the command buffer", phase, ms_label(b),
                       b->req_nact);
                continue;
            }
            if (!ms_grow((void **)&g_active, &g_cactive, g_nactive + 1, sizeof *g_active)) continue;
            a = &g_active[g_nactive++];
            memset(a, 0, sizeof *a);
            strncpy_s(a->id, sizeof a->id, b->id, _TRUNCATE);
            ms_stopped_set(b->id, 0);
            if (b->req_nact) ms_log("%s: requirements of %s start; running its activate commands", phase, ms_label(b));
            for (k = 0; k < b->req_nact; ++k) ran += ms_req_line(ops, phase, b->id, b->req_act[k]);
            r.commands += ran;
            a->act_ran = ran;
            a->act_total = b->req_nact;
        }
        /* The current build's lines run when it stops. */
        ms_req_set(&a->who, ms_label(b));
        for (k = 0; k < a->ndeact; ++k) free(a->deact[k]);
        free(a->deact);
        a->deact = NULL;
        a->ndeact = 0;
        if (b->req_ndeact > 0 && (a->deact = (char **)calloc((size_t)b->req_ndeact, sizeof(char *))) != NULL)
            for (k = 0; k < b->req_ndeact; ++k) {
                a->deact[a->ndeact] = _strdup(b->req_deact[k]);
                if (a->deact[a->ndeact]) a->ndeact++;
            }
    }
    for (i = 0; x && i < x->nbundles; ++i)
        if (x->bundles[i].admitted && ms_req_needs(&x->bundles[i])) ms_req_mark_bundle(x, &x->bundles[i]);
    ReleaseSRWLockExclusive(&g_req_lock);
    sh_map_cvars_flush();
    free(changed);
    free(queued);
    free(restoring);
    free(refused);
    for (i = 0; target && i < slots; ++i) free(target[i]);
    free(target);
    if (out) *out = r;
    sh_modserve_read_end();
    result = !r.needed ? 0 : r.not_live ? -1 : 1;
    return result;
}

int sh_modserve_requirements_check(const sh_modserve_gate_ops *ops, const char *phase, sh_modserve_gates *out)
{
    sh_modserve_gates r;
    int result = sh_modserve_requirements_apply(ops, phase, &r);
    if (result == 1 && !r.changed) {
        char *names;
        AcquireSRWLockShared(&g_req_lock);
        names = ms_held_names(1, NULL);
        ReleaseSRWLockShared(&g_req_lock);
        ms_log("%s: requirements live: %s (unchanged since the last pass)", phase ? phase : "plan", names ? names : "");
        free(names);
    }
    if (out) *out = r;
    return result;
}

int sh_modserve_plan_block_unmet(sh_modserve_plan *plan, const sh_modserve_gates *gates)
{
    const ms_index *x;
    int i, n = 0;
    (void)gates;
    if (!plan) return 0;
    sh_modserve_read_begin();
    x = g_index;
    if (x) {
        for (i = 0; i < plan->count; ++i) {
            sh_modserve_step *s = &plan->steps[i];
            /* The gates of the build that serves the step's path for the open map (ms_scoped), not of the static
             * winner, which with two builds installed can be the build the map does not use (req_off). */
            int g = ms_scoped(x, s->file);
            const ms_bundle *b = ms_gate_of(x, &x->files[g >= 0 ? g : s->file]);
            /* A step registered while its requirements were live stays ready. A mod whose cvar lost to another mod
             * the map uses is still served (only its value is not applied), and a mod the map does not declare
             * registers its rows without its requirements (req_off): nothing of it waits. */
            if (ms_req_needs(b) && !InterlockedCompareExchange((volatile LONG *)&b->req_lost_to, 0, 0) &&
                !InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0) &&
                !InterlockedCompareExchange((volatile LONG *)&b->req_live, 0, 0) && !s->blocked &&
                ms_serving_file(x, s->file)->reg_state != 1) {
                s->blocked = b->req_cause && b->req_cause[0] ? b->req_cause : "requirements are not live";
                plan->blocked++;
                n++;
            }
        }
    }
    sh_modserve_read_end();
    return n;
}

int sh_modserve_plan_run_gated(sh_modserve_plan *plan, const sh_modserve_engine_ops *ops,
                               const sh_modserve_gate_ops *gates, const char *phase, sh_modserve_gates *out)
{
    sh_modserve_gates r;
    int res;
    if (out) memset(out, 0, sizeof *out);
    if (!plan) return -1;
    sh_modserve_read_begin();
    if (!g_index) { sh_modserve_read_end(); return -1; }
    if (!plan->count) { sh_modserve_read_end(); return 0; }
    /* Phases 1 and 2 (set, then verify after any drain) finish before the
     * plan's first DeclRegisterFile. */
    sh_modserve_requirements_apply(gates, phase, &r);
    sh_modserve_plan_block_unmet(plan, &r);
    if (out) *out = r;
    res = sh_modserve_plan_run(plan, ops, phase);
    sh_modserve_read_end();
    return res;
}

int sh_modserve_requirements_report(sh_modserve_line_fn fn, void *context)
{
    const ms_index *x;
    int i, k, lines = 0, any = 0;
    if (!fn) return 0;
    sh_modserve_read_begin();
    x = g_index;
    AcquireSRWLockShared(&g_req_lock);
    for (i = 0; x && i < x->nbundles; ++i) {
        const ms_bundle *b = &x->bundles[i];
        const ms_active *a;
        int off, stopped;
        const char *scope_why;
        char *lost;
        if (!b->admitted || !b->req_text || (!b->req_ncvars && !b->req_nact && !b->req_ndeact)) continue;
        any = 1;
        a = ms_active_find(b->id);
        /* Each line is this bundle's own state for the open map: another
         * mod holding the same value does not make an inactive one live. */
        lost = b->req_lost_to ? ms_req_lost_text(x, b) : NULL;
        off = !b->req_lost_to && InterlockedCompareExchange((volatile LONG *)&b->req_off, 0, 0);
        stopped = !a && ms_stopped_find(b->id) >= 0;
        scope_why = sh_modserve_scope_map_open() ? "the open map does not use it" : "no map is open";
        for (k = 0; k < b->req_ncvars; ++k) {
            const ms_held *h = ms_held_find(b->req_cvars[k].name);
            const char *state;
            char *why;
            int roff = !off && !ms_req_cvar_active(b, k);
            if (b->req_lost_to) state = "refused", why = sh_textf(" (%s)", lost ? lost : "a cvar lost a conflict");
            else if (off || roff) {
                const char *rwhy = roff ? "Not applied to this map" : scope_why;
                state = "not active for this map";
                if (h && h->needed && h->state == 1 && sh_map_cvar_same(h->want, b->req_cvars[k].value))
                    why = sh_textf(" (%s; the cvar has this value because %s asks it)", rwhy, h->owner ? h->owner : "");
                else if (h && h->owned && !h->needed)
                    why = sh_textf(" (%s; restored to \"%s\" at the next editor pass or map load)", rwhy,
                                   h->original ? h->original : "");
                else if (stopped)
                    why = sh_textf(" (%s; restored: the cvar is back at the value it displaced)", rwhy);
                else why = sh_textf(" (%s)", rwhy);
            } else if (!h || !h->needed || !sh_map_cvar_same(h->want, b->req_cvars[k].value) || h->state == 0)
                state = "not applied yet", why = _strdup(" (the next editor pass or map load applies it)");
            else if (h->state == 1) state = "live", why = _strdup("");
            else state = "NOT live", why = sh_textf(" (%s; its steps are blocked)", h->why ? h->why : "");
            ms_say(fn, context, "requirements: %s: cvar %s=%s: %s%s", ms_label(b),
                        b->req_cvars[k].name, b->req_cvars[k].value, state, why ? why : "");
            free(why);
            lines++;
        }
        for (k = 0; k < b->req_nact; ++k) {
            const char *state = b->req_lost_to ? "not run (a cvar lost a conflict)"
                              : a ? (k < a->act_ran ? "ran" : "NOT run")
                              : (off || !ms_req_cmds_active(b)) ? (stopped ? "ran, then stopped (not active for this map)" : "not run (not active for this map)")
                              : "runs at the next editor pass or map load";
            ms_say(fn, context, "requirements: %s: activate command \"%s\": %s", ms_label(b),
                        b->req_act[k], state);
            lines++;
        }
        for (k = 0; k < b->req_ndeact; ++k) {
            ms_say(fn, context, "requirements: %s: deactivate command \"%s\": %s", ms_label(b),
                        b->req_deact[k], stopped ? "ran when it stopped" : "runs when the mod stops");
            lines++;
        }
        free(lost);
    }
    for (i = 0; i < g_nheld; ++i)
        if (!g_held[i].needed && g_held[i].owned) {
            ms_say(fn, context, "requirements: %s is restored to \"%s\" at the next editor pass or "
                        "map load (no installed mod needs it)", g_held[i].name, g_held[i].original ? g_held[i].original : "");
            lines++;
        }
    for (i = 0; i < g_nactive; ++i) {
        int still = 0, b;
        for (b = 0; x && b < x->nbundles && !still; ++b)
            still = ms_req_accepted(&x->bundles[b]) && ms_req_cmds_active(&x->bundles[b]) && !strcmp(x->bundles[b].id, g_active[i].id);
        if (still) continue;
        ms_say(fn, context, "requirements: %s stopped; its %d deactivate command(s) run at the next "
                    "editor pass or map load", g_active[i].who, g_active[i].ndeact);
        lines++;
    }
    ReleaseSRWLockShared(&g_req_lock);
    if (!any && !lines) { fn(context, "requirements: none (no installed mod sets a cvar or runs a command)"); lines++; }
    sh_modserve_read_end();
    return lines;
}

#ifdef SH_MODSERVE_TESTING
/* Forget the held cvars and the lines that ran, without restoring anything. */
void sh_modserve_test_reset_gates(void)
{
    int i;
    AcquireSRWLockExclusive(&g_req_lock);
    for (i = g_nactive - 1; i >= 0; --i) ms_active_drop(i);
    for (i = 0; i < g_nheld; ++i) {
        sh_map_cvar_release(SH_CVAR_REQUIREMENT, g_held[i].name);
        ms_held_free(&g_held[i]);
    }
    g_nheld = 0;
    g_nstopped = 0;
    ReleaseSRWLockExclusive(&g_req_lock);
}
unsigned sh_modserve_test_gates_owned(void)
{
    int i;
    unsigned n = 0;
    for (i = 0; i < g_nheld; ++i) n += g_held[i].owned ? 1u : 0u;
    return n;
}
#endif

