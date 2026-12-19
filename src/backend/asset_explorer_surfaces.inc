/* Only a welded structure reaches this pass. Keep compact object grouping
 * and manual material refinement independent of the angle thresholds. */
static unsigned sheet_root(sheet *s, unsigned i)
{
    while (s[i].parent != i) {
        s[i].parent = s[s[i].parent].parent;
        i = s[i].parent;
    }
    return i;
}

static void sheet_join(sheet *s, unsigned i, unsigned j)
{
    i = sheet_root(s, i);
    j = sheet_root(s, j);
    if (i == j) return;
    if (s[i].size > s[j].size) { unsigned tmp = i; i = j; j = tmp; }
    s[i].parent = j;
    s[j].size += s[i].size;
    s[j].regions += s[i].regions;
    merge(&s[j].bounds, &s[i].bounds);
}

// Weigh actual shared length. A highly subdivided edge must not win just
// because it contains more triangles than the other sides of a panel.
static void panel_border(const world *w, const part *a, sheet *s, unsigned i)
{
    sheet *panel = s + s[i].parent;
    float v[3][3];
    int loaded = 0;
    for (unsigned k = 0; k < 3; ++k) {
        unsigned id = a[i].adjacent[k];
        if (id && s[id - 1].parent == s[i].parent) continue;
        if (!loaded) { source_triangle(w, a + i, v); loaded = 1; }
        float d[3];
        for (int axis = 0; axis < 3; ++axis) d[axis] = v[k][axis] - v[(k + 1) % 3][axis];
        float length = sqrtf(dot3(d, d));
        panel->perimeter += length;
        if (!id || a[id - 1].frame == UINT_MAX) continue;
        unsigned host = s[id - 1].parent;
        if (panel->host == UINT_MAX) panel->host = host;
        if (panel->host == host) panel->contact += length;
        else panel->contested = 1;
    }
}

static int structural_pick(world *w, unsigned seed, unsigned hit, int frame_only, const box3 *area, box3 *bounds,
                           byte_t *mask, const sh_asset_request *req, proposal *result)
{
    neighborhood *local = &w->nearby;
    part *a = local->parts;
    unsigned first = a[seed].first;
    if (local->sheet_capacity < local->used) {
        sheet *next = (sheet *)realloc(local->sheets, local->capacity * sizeof *next);
        if (!next) return 0;
        local->sheets = next;
        local->sheet_capacity = local->capacity;
    }
    sheet *s = local->sheets;
    int frames = 0;
    box3 original;
    empty(&original);
    for (unsigned i = first; i != UINT_MAX; i = a[i].next) {
        sheet *row = s + i;
        row->parent = i;
        row->size = 1;
        row->host = UINT_MAX;
        row->perimeter = row->contact = 0;
        row->contested = row->neighboring = 0;
        row->regions = a[i].frame != UINT_MAX && a[i].island == i;
        float v[3][3];
        source_triangle(w, a + i, v);
        empty(&row->bounds);
        for (unsigned j = 0; j < 3; ++j) include_point(&row->bounds, v[j]);
        if (local->finish == UINT_MAX && a[i].island == a[hit].island)
            merge(&original, &row->bounds);
        if (a[i].frame != UINT_MAX) { frames = 1; continue; }
        face_normal(v, row->normal);
    }
    if (cancelled(req)) return 0;
    // A clipped surround can look like an independent flat panel until
    // its inserts come into view. First finish the original island.
    if (local->finish == UINT_MAX && span(&original) <= 1024 &&
        !enclosed(&original, area, -0.01f)) { *bounds = original; return 2; }

    // Protect known frames and their fully enclosed inserts. Elsewhere
    // follow curvature across an edge, requiring closer agreement across finishes.
    for (unsigned i = first; i != UINT_MAX; i = a[i].next) {
        if (a[i].frame != UINT_MAX) { sheet_join(s, i, a[i].frame); continue; }
        if (a[i].adjacent[0] & EX_COPY) {
            sheet_join(s, i, (a[i].adjacent[0] & ~EX_COPY) - 1);
            continue;
        }
        for (unsigned k = 0; k < 3; ++k) {
            unsigned id = a[i].adjacent[k];
            if (!id || a[id - 1].frame != UINT_MAX) continue;
            // A long edge may have several short incident edges. In a
            // filtered pass the shorter side can be the only one with a link.
            if (local->finish == UINT_MAX && id <= i + 1) continue;
            float threshold = a[i].material == a[id - 1].material ? 0.90f : 0.97f;
            if (dot3(s[i].normal, s[id - 1].normal) > threshold) sheet_join(s, i, id - 1);
        }
    }
    // A fold can leave a triangular end cap. Keep that cap with the
    // closest adjoining sheet of its finish by normal alignment.
    for (unsigned i = first; i != UINT_MAX; i = a[i].next) {
        if (s[i].parent != i || s[i].size != 1 || a[i].frame != UINT_MAX) continue;
        unsigned neighbor = UINT_MAX;
        float best = -1.0f;
        for (unsigned k = 0; k < 3; ++k) {
            unsigned id = a[i].adjacent[k];
            if (!id || a[id - 1].material != a[i].material || a[id - 1].frame != UINT_MAX) continue;
            unsigned other = sheet_root(s, id - 1);
            float score = dot3(s[i].normal, s[id - 1].normal);
            if (score > best || (score == best && other < neighbor)) {
                best = score;
                neighbor = other;
            }
        }
        if (neighbor != UINT_MAX) sheet_join(s, i, neighbor);
    }
    for (unsigned i = first; i != UINT_MAX; i = a[i].next) sheet_root(s, i);
    if (frames) {
        for (unsigned i = first; i != UINT_MAX; i = a[i].next)
            if (a[i].frame == UINT_MAX && !(a[i].adjacent[0] & EX_COPY)) panel_border(w, a, s, i);
        // A panel must lie inside one frame and share a majority of its
        // perimeter with it. A disputed strip never links two frames.
        for (unsigned i = first; i != UINT_MAX; i = a[i].next) {
            sheet *panel = s + i;
            if (panel->parent != i || panel->host == UINT_MAX || panel->contested ||
                panel->contact * 2 <= panel->perimeter) continue;
            sheet *host = s + panel->host;
            if (!enclosed(&panel->bounds, &host->bounds, EX_SEAM_EPS)) continue;
            panel->parent = panel->host;
            host->size += panel->size;
            ++host->regions;
        }
    }
    unsigned chosen = sheet_root(s, hit);
    sheet *group = s + chosen;
    *bounds = group->bounds;
    if (local->finish == UINT_MAX && span(bounds) > 1024) return -1;
    if (!enclosed(bounds, area, -0.01f)) return 2;
    if (group->size == 1 || (frame_only && !group->regions)) return -1;
    if (local->finish == UINT_MAX && !group->regions) {
        // A flush continuation can lead to a clipped surrounding frame.
        // Finish its island before letting a face claim the neighboring side.
        unsigned finish = a[hit].material;
        int mixed = 0;
        for (unsigned i = first; i != UINT_MAX; i = a[i].next) {
            if (sheet_root(s, i) != chosen) continue;
            if (a[i].material != finish) mixed = 1;
            s[a[i].island].neighboring = 1;
        }
        if (mixed) {
            // Unframed surfaces need room to verify the neighboring finish
            // from either side. When crowded, keep the narrower boundary.
            if (local->used > EX_AIM_MAX / 2) return -1;
            // Check every contributing island independently, regardless
            // of which one the ray hit. A room-wide finish cannot be a frame.
            for (unsigned i = first; i != UINT_MAX; i = a[i].next)
                if (s[i].neighboring) empty(&s[i].bounds);
            for (unsigned i = first; i != UINT_MAX; i = a[i].next) {
                sheet *island = s + a[i].island;
                if (!island->neighboring) continue;
                float v[3][3];
                source_triangle(w, a + i, v);
                for (unsigned k = 0; k < 3; ++k) include_point(&island->bounds, v[k]);
            }
            for (unsigned i = first; i != UINT_MAX; i = a[i].next) {
                if (!s[i].neighboring || span(&s[i].bounds) > 1024) continue;
                merge(bounds, &s[i].bounds);
            }
            if (!enclosed(bounds, area, -0.01f)) return 2;
        } else {
            // Material-only search can see isolated stubs outside the welded
            // component. Restore those from both sides of a split edge.
            for (unsigned i = 0; i < local->used; ++i)
                if (a[i].src == a[hit].src && a[i].material == finish && a[i].parent == i &&
                    a[i].size == 1 && overlap(&a[i].box, bounds)) return -1;
        }
    }
    result->parts = group->regions ? group->regions : 1;
    result->surface = !group->regions;
    result->uncertain = 0;
    for (unsigned i = first; i != UINT_MAX; i = a[i].next)
        if (sheet_root(s, i) == chosen) propose_face(result, mask, a[i].slot);
    return 1;
}
