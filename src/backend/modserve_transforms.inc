/* The build cache describes author files. This cache describes the next step:
 * engine spelling, copied namespaces and Wwise bank/event names. Keep only
 * immutable facts in the owning index arena. Never share pointers across
 * generations, reuse a pinned view, or reuse any scope/engine state here. */
typedef struct ms_component_query {
    const char *bare;
    int absent;
    struct ms_component_query *next;
} ms_component_query;

/* Bare component names are resolved against the installed game too.
 * An unavailable reader gives the same conservative answer as a stock hit.
 * Recheck just those queries when considering the bundle for reuse. */
static int ms_remember_component(ms_index *x, ms_prepared_bundle *p, const char *bare, int absent)
{
    ms_component_query *q = ms_alloc(x, sizeof *q);
    if (!q || !(q->bare = ms_strdup(x, bare))) return 0;
    q->absent = absent;
    q->next = p->components;
    p->components = q;
    return 1;
}

/* A repair can restore the exact hash and path with a new timestamp. Publish
 * its new validation record once so later scans can reuse the repair. */
static int ms_same_transforms(const ms_bundle *a, const ms_bundle *b)
{
    const ms_prepared_bundle *p = a->prepared, *old = b->prepared;
    if (!p || !p->ready) return !old || !old->ready;
    if (!old || !old->ready || a->file_count != b->file_count) return 0;
    if (p->reused) return 1;
    for (int i = 0; i < a->file_count; ++i)
        if (p->files[i].out_time != old->files[i].out_time) return 0;
    return 1;
}

static int ms_input_equal(const char *a, const char *b)
{
    return a == b || (a && b && !strcmp(a, b));
}

/* A switch can import a validated file list from an identical local manifest.
 * Rebuild provider links and SDK rows in the new index. Copy only parser
 * inputs, never pointers, resolution results or engine state from the old one. */
static int ms_copy_authored(ms_index *x, const ms_bundle *b, const ms_index *old, const ms_bundle *o, int mounted)
{
    if (!ms_grow((void **)&x->files, &x->cfiles, x->nfiles + o->authored_files, sizeof(ms_file))) return 0;
    for (int i = 0; i < o->authored_files; ++i) {
        const ms_file *src = &old->files[o->first_file + i];
        const ms_prepared_file *r = &o->prepared->files[i];
        ms_file *f = &x->files[x->nfiles++];
        memset(f, 0, sizeof *f);
        f->bundle = (int)(b - x->bundles);
        f->request = ms_strdup(x, r->request);
        f->disk = ms_strdup(x, r->disk);
        f->path = ms_strdup(x, src->path);
        f->ptype = ms_strdup(x, src->ptype);
        f->pname = r->pname == r->request ? f->request : ms_strdup(x, r->pname);
        if (!f->request || !f->disk || !f->path || !f->ptype || !f->pname ||
            (r->blob && !(f->blob = ms_strdup(x, r->blob))) ||
            (src->stock && !(f->stock = ms_strdup(x, src->stock)))) return 0;
        f->size = r->size;
        if (mounted && src->author_text)
            f->author_text = ms_keep_text(x, src->author_text, (size_t)f->size);
        f->source_time = src->source_time;
        f->is_decl = src->is_decl;
        if (f->is_decl) f->reg = f->request + sizeof("generated/decls/") - 1;
        f->rank = src->rank;
        f->is_sedef = src->is_sedef;
        f->is_shadow = src->is_shadow;
        f->is_restore = src->is_restore;
        f->is_closure = src->is_closure;
        f->product = src->product;
        f->need_first = x->nneeds;
        f->need_count = src->need_count;
        if (f->need_count && !ms_grow((void **)&x->needs, &x->cneeds, x->nneeds + f->need_count, sizeof(ms_need))) return 0;
        for (int k = 0; k < src->need_count; ++k) {
            const ms_need *from = &old->needs[src->need_first + k];
            ms_need *to = &x->needs[x->nneeds++];
            memset(to, 0, sizeof *to);
            to->file = -1;
            if (!(to->type = ms_strdup(x, from->type)) || !(to->name = ms_strdup(x, from->name))) return 0;
        }
    }
    return 1;
}

static const ms_bundle *ms_matching_inputs(const ms_index *old, const ms_bundle *b)
{
    for (int k = 0; old && k < old->nbundles; ++k) {
        const ms_bundle *o = &old->bundles[k];
        if (!o->admitted || !o->prepared || !o->prepared->ready || !o->authored_files ||
            strcmp(b->manifest_digest, o->manifest_digest) ||
            !ms_input_equal(b->dir, o->dir) || !ms_input_equal(b->id, o->id) ||
            !ms_input_equal(b->hash, o->hash) || !ms_input_equal(b->extra, o->extra)) continue;
        return o;
    }
    return NULL;
}

int ms_published_inputs(ms_index *x, ms_bundle *b, int *mounted)
{
    int first = x->nfiles, needs = x->nneeds;
    sh_modserve_read_begin();
    const ms_index *old = g_index;
    const ms_bundle *o = ms_matching_inputs(old, b);
    *mounted = o != NULL;
    /* The previous index stays pinned too. A re-enabled pack may reuse
     * its parsed manifest, but its files still need a fresh size check. */
    if (!o && old) {
        old = old->prev;
        o = ms_matching_inputs(old, b);
    }
    int matched = o && ms_copy_authored(x, b, old, o, *mounted);
    if (!matched) { x->nfiles = first; x->nneeds = needs; *mounted = 0; }
    sh_modserve_read_end();
    return matched;
}

/* Source timestamps are taken during the existing size check. SDK rows
 * generated in this scan already have content-addressed files. Include
 * their exact hashes too. A repaired or removed output invalidates reuse. */
static int ms_reusable(const ms_index *x, const ms_bundle *b, const ms_index *old, const ms_bundle *o)
{
    if (!o->prepared || !o->prepared->ready || !o->admitted || b->file_count != o->file_count ||
        !ms_input_equal(b->dir, o->dir) || !ms_input_equal(b->id, o->id) ||
        !ms_input_equal(b->hash, o->hash) || !ms_input_equal(b->spelled, o->spelled) ||
        !ms_input_equal(b->extra, o->extra)) return 0;
    for (const ms_component_query *q = o->prepared->components; q; q = q->next)
        if (sh_mb_stock_use_component_absent(q->bare) != q->absent) return 0;
    for (int i = 0; i < b->file_count; ++i) {
        const ms_file *f = &x->files[b->first_file + i], *of = &old->files[o->first_file + i];
        const ms_prepared_file *r = &o->prepared->files[i];
        if (f->source_time != of->source_time || f->size != r->size ||
            !ms_input_equal(f->blob, r->blob) || !ms_input_equal(f->disk, r->disk) ||
            !ms_input_equal(f->request, r->request) || !ms_input_equal(f->stock, of->stock) ||
            f->is_decl != of->is_decl || f->is_sedef != of->is_sedef ||
            f->need_count != of->need_count || !ms_input_equal(f->ptype, of->ptype)) return 0;
        for (int k = 0; k < f->need_count; k++) {
            const ms_need *n = &x->needs[f->need_first + k], *on = &old->needs[of->need_first + k];
            if (!ms_input_equal(n->type, on->type) || !ms_input_equal(n->name, on->name)) return 0;
        }
    }
    /* A switch keeps the other mounted builds. Refresh still verifies all
     * derived files, including any removed since the last publication. */
    return x->switching || ms_outputs_current(o->prepared->files, b->file_count);
}

static void ms_record_inputs(ms_index *x, ms_bundle *b)
{
    if (!b->admitted || b->place || !b->id || !b->hash || b->file_count <= 0 ||
        b->first_file < 0 || b->file_count > x->nfiles - b->first_file) return;
    ms_prepared_bundle *p = ms_alloc(x, sizeof *p);
    if (!p) return;
    memset(p, 0, sizeof *p);
    p->files = ms_alloc(x, (size_t)b->file_count * sizeof *p->files);
    if (!p->files) return;
    memset(p->files, 0, (size_t)b->file_count * sizeof *p->files);
    for (int i = 0; i < b->file_count; i++) {
        const ms_file *f = &x->files[b->first_file + i];
        ms_prepared_file *r = &p->files[i];
        if (f->view_file || f->external || (!f->stock && (!f->disk || !f->blob))) return;
        /* An authored file needs the size check's timestamp. Generated
         * rows have no author path and were just verified byte for byte.
         * Recreating their cache file does not change their identity. */
        if (!f->stock && f->path && !f->source_time) return;
        r->disk = f->disk;
        r->blob = f->blob;
        r->request = f->request;
        r->pname = f->pname;
        r->size = f->size;
    }
    b->prepared = p;
}

/* Caption lookup can cross a bundle boundary, so resolve it from the
 * original tile and this generation's string catalogs on every pass. */
static int ms_reuse_bundle(ms_index *x, ms_bundle *b, const ms_bundle *o, ms_caption_catalog *catalogs)
{
    char ns[5 + SH_SALT_LEN + 2];
    for (const ms_component_query *q = o->prepared->components; q; q = q->next)
        if (!ms_remember_component(x, b->prepared, q->bare, q->absent)) return 0;
    _snprintf_s(ns, sizeof ns, _TRUNCATE, "mods/%s/", b->id);
    for (int i = 0; i < b->file_count; ++i) {
        ms_file *f = &x->files[b->first_file + i];
        const ms_prepared_file *r = &o->prepared->files[i];
        if (!f->stock && f->is_sedef && f->pname && !strncmp(f->pname, ns, sizeof ns - 1)) {
            size_t len = 0;
            unsigned char *bytes = ms_source_raw(x, f, &len);
            if (!bytes) return 0;
            int ok = ms_capture_caption(x, f, catalogs, (const char *)bytes, len);
            HeapFree(GetProcessHeap(), 0, bytes);
            if (!ok) return 0;
        }
        if (r->out_disk) {
            f->disk = ms_strdup(x, r->out_disk);
            f->blob = ms_strdup(x, r->out_blob);
            f->size = r->out_size;
            b->prepared->files[i].out_time = r->out_time;
            if (!f->disk || !f->blob) return 0;
        }
        if (r->out_request) {
            f->request = ms_strdup(x, r->out_request);
            if (!f->request) return 0;
            if (!f->is_decl) f->pname = f->request;
        }
        if (x->switching && r->picker_text)
            b->prepared->files[i].picker_text = ms_keep_text(x, r->picker_text, (size_t)f->size);
        if (r->parent) {
            f->disk_parent = r->parent[0] ? _strdup(r->parent) : ms_no_parent;
            if (!f->disk_parent) return 0;
        }
    }
    if (o->nbank_events) {
        size_t n = sizeof *o->bank_events * (size_t)o->nbank_events;
        uint32_t *events = ms_alloc(x, n);
        if (!events) return 0;
        memcpy(events, o->bank_events, n);
        b->bank_events = events;
        b->nbank_events = o->nbank_events;
    }
    b->prepared->reused = 1;
    return 1;
}

static int ms_snapshot_restore(ms_index *x, ms_bundle *b, ms_caption_catalog *catalogs);

static int ms_reuse_transforms(ms_index *x, ms_caption_catalog *catalogs)
{
    int ok = 1;
    sh_modserve_read_begin();
    __try {
        const ms_index *old = g_index;
        for (int i = 0; ok && i < x->nbundles; ++i) {
            ms_bundle *b = &x->bundles[i];
            ms_record_inputs(x, b);
            if (b->prepared && b->snapshot) {
                ok = ms_snapshot_restore(x, b, catalogs);
                continue;
            }
            if (!b->prepared || !old || !ms_input_equal(old->cache, x->cache)) continue;
            for (int k = 0; k < old->nbundles; k++) {
                const ms_bundle *o = &old->bundles[k];
                if (!ms_reusable(x, b, old, o)) continue;
                ok = ms_reuse_bundle(x, b, o, catalogs);
                break;
            }
        }
    } __finally { sh_modserve_read_end(); }
    return ok;
}

static void ms_finish_transforms(ms_index *x)
{
    int reused = 0, count = 0;
    for (int i = 0; i < x->nbundles; ++i) {
        ms_bundle *b = &x->bundles[i];
        ms_prepared_bundle *p = b->prepared;
        if (!p) continue;
        ++count;
        reused += p->reused;
        int j;
        for (j = 0; j < b->file_count; ++j) {
            const ms_file *f = &x->files[b->first_file + j];
            ms_prepared_file *r = &p->files[j];
            if (f->request != r->request) r->out_request = f->request;
            if (f->disk != r->disk) {
                if (!f->disk || !f->blob) break;
                r->out_disk = f->disk;
                r->out_blob = f->blob;
                r->out_size = f->size;
                if (!p->reused) r->out_time = ms_output_time(f->disk, f->size);
                if (!r->out_time) break;
            }
            if (f->disk_parent && !(r->parent = ms_strdup(x, f->disk_parent))) break;
        }
        p->ready = j == b->file_count;
    }
    if (count) ms_log("reused serving transforms for %d of %d local builds", reused, count);
}
