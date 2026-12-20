/* Preview snapshots are immutable until eviction or a scene edit. Keep a
 * small ring so an in-flight ray cannot invalidate the last painted frame. */
static target *target_by_id(world *w, unsigned token)
{
    for (unsigned i = 0; token && i < EX_TARGETS; ++i) {
        target *t = w->targets + i;
        if (t->token == token && t->revision == w->revision) return t;
    }
    return NULL;
}

static int target_matches(const world *w, const target *t, const char *mode,
                          const sh_asset_request *req, const ray *r)
{
    if (!t || t->revision != w->revision || strcmp(t->mode, mode) ||
        t->scale != pick_scale(req) || t->isolated != yes(req, "isolate")) return 0;
    return r->found && has(t->mask, r->slot);
}

/* A fresh ray may veto an outdated preview. It can never replace the
 * displayed set with the result of a second grouping operation. */
static int take_target(world *w, const sh_asset_request *req, byte_t *mask, proposal *result)
{
    target *t = target_by_id(w, integer(req, "token"));
    char mode[16];
    ray r = { 0 };
    if (!t || integer(req, "revision") != w->revision || !sh_asset_arg_string(req, "mode", mode, sizeof mode)
        || !shoot(w, req, &r, strcmp(mode, "triangle")) || !target_matches(w, t, mode, req, &r)) return 0;
    memcpy(mask, t->mask, w->mask_bytes);
    result->found = 1;
    result->parts = t->parts;
    result->uncertain = t->uncertain;
    return 1;
}

/* A hover matching the entire selection only changes its tint. For a
 * subset, include just the repairs supported by that object's source faces. */
static int target_geometry(const world *w, const sh_asset_request *req, const target *t,
                           sh_text_buf *out, int reuse)
{
    unsigned vertices = 0;
    int members = !arg(req, "mode")[0];
    if (members) sh_text_append_str(out, ",\"members\":[");
    if (t->recolor && !members) sh_text_append_str(out, ",\"recolor\":true");
    else if (!reuse) {
        for (unsigned j = 0; j < w->ndraw; ++j) {
            const draw *d = w->draws + j;
            if (d->first > t->last) break;
            if (d->first + d->count <= t->first) continue;
            if (cancelled(req)) return 0;
            unsigned start = d->first < t->first ? t->first : d->first;
            for (unsigned i = start; i < d->first + d->count && i <= t->last; ++i) {
                if (!t->mask[i >> 3]) { i |= 7; continue; }
                if (!has(t->mask, i)) continue;
                const byte_t *p[3];
                float tri[3][3];
                corners(d, w->order[i], p);
                for (int k = 0; k < 3; ++k) xyz(p[k], tri[k]);
                sh_text_append(req->binary, (const char *)tri, sizeof tri);
                if (members) fmt(out, "%s%u,%u", vertices ? "," : "", j, w->order[i]);
                vertices += 3;
            }
        }
        if (!members && strcmp(t->mode, "triangle")) {
            unsigned extra = 0;
            for (unsigned i = 0; i < w->filled; ++i) {
                const fill_face *f = w->fill + i;
                if ((f->hidden && !t->isolated) || !has(t->mask, f->support[0]) ||
                    !has(t->mask, f->support[1])) continue;
                const draw *d = w->draws + w->leaves[f->owner].source;
                float tri[3][3];
                for (int k = 0; k < 3; ++k) xyz(d->v + 48*f->index[k], tri[k]);
                sh_text_append(req->binary, (const char *)tri, sizeof tri);
                vertices += 3;
                ++extra;
            }
            if (extra) fmt(out, ",\"repairs\":%u", extra);
        }
    }
    if (members) sh_text_append_str(out, "]");
    if (t->surface) sh_text_append_str(out, ",\"surface\":true");
    fmt(out, ",\"token\":%u,\"count\":%u,\"parts\":%u,\"uncertain\":%s,\"reuse\":%s,\"vertices\":%u}",
        t->token, t->count, t->parts, t->uncertain ? "true" : "false", reuse ? "true" : "false", vertices);
    return !req->binary->oom;
}

static int preview(world *w, const sh_asset_request *req, sh_text_buf *out)
{
    char mode[16] = "object";
    if (arg(req, "mode")[0] && !sh_asset_arg_string(req, "mode", mode, sizeof mode)) return 0;
    if (arg(req, "revision")[0] && integer(req, "revision") != w->revision) return 0;
    ray r = { 0 };
    if (!req->binary) return 0;
    fmt(out, "{\"revision\":%u", w->revision);
    {
        if (!shoot(w, req, &r, strcmp(mode, "triangle"))) return 0;
        if (!r.found) { sh_text_append_str(out, ",\"hit\":false,\"vertices\":0}"); return 1; }
        const draw *d = w->draws + w->leaves[r.leaf_id].source;
        const byte_t *v[3];
        corners(d, w->order[r.slot], v);
        unsigned m = material(d, v[0]);
        fmt(out, ",\"distance\":%.9g,\"material\":", r.travel);
        sh_asset_json_string(out, w->names[m]);
    }
    unsigned current = integer(req, "current");
    target *t = target_by_id(w, current);
    int reuse = target_matches(w, t, mode, req, &r);
    if (!reuse) {
        t = NULL;
        for (unsigned i = 0; i < EX_TARGETS; ++i) {
            target *cached = w->targets + i;
            if (cached->token && target_matches(w, cached, mode, req, &r)) { t = cached; break; }
        }
    }
    if (!t) {
        // Recycle the oldest unprotected snapshot. The visual owner may
        // still be displaying a previous request while new data is in transit.
        for (unsigned i = 0; i < EX_TARGETS; ++i) {
            target *slot = w->targets + i;
            if (current && slot->token == current) continue;
            if (!t || slot->token < t->token) t = slot;
        }
        if (!t) return 0;
        byte_t *mask = t->mask;
        memset(t, 0, sizeof *t);
        if (mask) memset(mask, 0, w->mask_bytes);
        else mask = (byte_t *)calloc(w->mask_bytes, 1);
        if (!(t->mask = mask)) return 0;
        proposal result = { 0 };
        result.aim = &r;
        if (!candidates(w, req, mask, &result)) return 0;
        if (!result.found) {
            sh_text_append_str(out, ",\"hit\":false,\"vertices\":0}");
            return 1;
        }
        if (!result.count) return 0;
        t->scale = pick_scale(req);
        t->count = result.count;
        t->recolor = strcmp(mode, "triangle") && t->count == w->count &&
                     !memcmp(mask, pins(w), w->mask_bytes);
        t->first = result.first;
        t->last = result.last;
        strcpy_s(t->mode, sizeof t->mode, mode);
        t->surface = result.surface;
        t->isolated = yes(req, "isolate");
        t->parts = result.parts;
        t->uncertain = result.uncertain;
        t->revision = w->revision;
        if (!++w->serial) ++w->serial;
        t->token = w->serial;
    }
    sh_text_append_str(out, ",\"hit\":true");
    return target_geometry(w, req, t, out, reuse);
}
