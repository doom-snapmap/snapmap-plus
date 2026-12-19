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
        t->isolated != yes(req, "isolate")) return 0;
    return t->refine == yes(req, "refine") && t->include_world == yes(req, "includeWorld") &&
           r->found && has(t->mask, r->slot);
}

/* A fresh ray may veto an outdated preview. It can never replace the
 * displayed set with the result of a second grouping operation. */
static int take_target(world *w, const sh_asset_request *req, byte_t *mask, proposal *result)
{
    target *t = target_by_id(w, integer(req, "token"));
    char mode[16];
    ray r = { 0 };
    if (!t || integer(req, "revision") != w->revision || !sh_asset_arg_string(req, "mode", mode, sizeof mode)
        || !shoot(w, req, &r) || !target_matches(w, t, mode, req, &r)) return 0;
    memcpy(mask, t->mask, w->mask_bytes);
    result->found = 1;
    result->parts = t->parts;
    result->uncertain = t->uncertain;
    return 1;
}

/* Stream one complete overlay. For very large selections return the exact
 * count instead of showing a clipped subset or silently selecting one face. */
static int target_geometry(const world *w, const sh_asset_request *req, const target *t,
                           sh_text_buf *out, int reuse)
{
    unsigned vertices = 0;
    int members = !arg(req, "mode")[0];
    if (members) sh_text_append_str(out, ",\"members\":[");
    if (!reuse && t->count <= EX_HOVER_FACES) {
        for (unsigned j = 0; j < w->ndraw; ++j) {
            const draw *d = w->draws + j;
            if (cancelled(req)) return 0;
            for (unsigned i = d->first; i < d->first + d->count; ++i) {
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
    }
    if (members) sh_text_append_str(out, "]");
    if (t->count > EX_HOVER_FACES) sh_text_append_str(out, ",\"summary\":true");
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
        if (!shoot(w, req, &r)) return 0;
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
            if (result.blocked) fmt(out, ",\"blocked\":\"%s\"", result.blocked);
            fmt(out, ",\"hit\":false,\"limited\":%s,\"vertices\":0}", result.limited ? "true" : "false");
            return 1;
        }
        for (size_t i = 0; i < w->mask_bytes; ++i)
            for (unsigned b = mask[i]; b; b &= b - 1) ++t->count;
        if (!t->count) return 0;
        strcpy_s(t->mode, sizeof t->mode, mode);
        t->refine = yes(req, "refine");
        t->include_world = yes(req, "includeWorld");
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
