/* Conservative repairs for thin gaps along a curved, textured surface.
 * Selection display and output share indices without changing the source mask. */
#define EX_GAP_MAX 0.16f  /* about 3 mm in the world */

static void fill_indices(const world *w, const part *a, const seam *e, unsigned short ix[3])
{
    const part *p = a + e->face - 1;
    const byte_t *src = w->draws[p->src].indices + 6 * w->order[p->slot];
    for (unsigned i = 0; i < 3; ++i) ix[i] = (unsigned short)be16(src + 2 * ((e->side + i) % 3));
}

/* Signed UV area per unit of surface. A texture seam, mirror or fold must
 * never turn into a stretched stripe across the repair. */
static float fill_density(const draw *d, const unsigned short ix[3], float n[3])
{
    float x[3], y[3];
    lod_delta(d, ix[1], ix[0], x);
    lod_delta(d, ix[2], ix[0], y);
    cross(x, y, n);
    float area = sqrtf(dot3(n, n));
    if (!normalize(n)) return 0;
    return lod_uv_area(d, ix[0], ix[1], ix[2]) / area;
}

static int fill_pair(const draw *d, const unsigned short x[3], const unsigned short y[3], fill_face out[2])
{
    float edge[3], gap[2][3], width[2];
    lod_delta(d, x[1], x[0], edge);
    float len = dot3(edge, edge);
    for (int k = 0; k < 2; ++k) {
        lod_delta(d, y[1-k], x[k], gap[k]);
        width[k] = dot3(gap[k], gap[k]);
        if (width[k] > EX_GAP_MAX * EX_GAP_MAX || len < 64 * width[k]) return 0;
    }
    if ((!width[0] && !width[1]) || patch(d, d->v + x[0]*48) != patch(d, d->v + y[0]*48)) return 0;
    if (width[0] && width[1]) {
        float larger = fmaxf(width[0], width[1]);
        if (dot3(gap[0], gap[1]) < 0.9f * larger) return 0;
    }

    float left[3], right[3];
    float density = fill_density(d, x, left), other = fill_density(d, y, right);
    if (!(fabsf(density) > 1e-12f && fabsf(other - density) < 0.12f * fabsf(density))) return 0;
    float bend = dot3(left, right);
    // Flat slots and sharp corners have no convincing curved continuation.
    if (!(bend > 0.60f && bend < 0.999f)) return 0;

    // Traverse both open edges backwards. A shared endpoint means only
    // half the strip is missing. Keep every original UV and shading record.
    fill_face strip[] = { {{x[1],x[0],y[1]}}, {{x[1],y[1],y[0]}} };
    int count = 0;
    for (int k = 0; k < 2; ++k) {
        if (!width[k]) {
            const byte_t *p = d->v + 48*x[k] + d->uv, *q = d->v + 48*y[1-k] + d->uv;
            if (bef(p) != bef(q) || bef(p+4) != bef(q+4)) return 0;
            continue;
        }
        float n[3], u = fill_density(d, strip[k].index, n);
        if (!(fabsf(u - density) < 0.12f * fabsf(density))) return 0;
        if (dot3(n, left) < bend - 0.01f || dot3(n, right) < bend - 0.01f) return 0;
        // Reject a sideways jump along the UV atlas even if area agrees.
        const byte_t *p = d->v + 48*x[k] + d->uv, *q = d->v + 48*y[1-k] + d->uv;
        float du = bef(q) - bef(p), dv = bef(q+4) - bef(p+4);
        float ratio = (du*du + dv*dv) / (width[k] * fabsf(density));
        if (!(ratio > 0.7f && ratio < 1.4f)) return 0;
        out[count++] = strip[k];
    }
    return count;
}

typedef struct { float v[3][3], edge[3][3], n[3]; box3 box; unsigned support; } fill_triangle;

static void fill_geometry(fill_triangle *t, const byte_t *v[3])
{
    empty(&t->box);
    for (unsigned i = 0; i < 3; ++i) {
        xyz(v[i], t->v[i]);
        include_point(&t->box, t->v[i]);
    }
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) t->edge[i][k] = t->v[(i+1)%3][k] - t->v[i][k];
    cross(t->edge[0], t->edge[1], t->n);
    normalize(t->n);
}

/* Test relative to a local vertex to retain precision far from the origin.
 * A shared border is fine. A face crossing the interior vetoes the repair. */
static int fill_separate(const fill_triangle *a, const fill_triangle *b, const float axis[3])
{
    float lo = FLT_MAX, hi = -FLT_MAX, lower = FLT_MAX, upper = -FLT_MAX;
    for (int i = 0; i < 3; ++i) {
        float x[3], y[3];
        for (int k = 0; k < 3; ++k) {
            x[k] = a->v[i][k] - a->v[0][k];
            y[k] = b->v[i][k] - a->v[0][k];
        }
        float p = dot3(x, axis), q = dot3(y, axis);
        lo = fminf(lo, p); hi = fmaxf(hi, p);
        lower = fminf(lower, q); upper = fmaxf(upper, q);
    }
    float margin = (hi - lo) * 0.0001f;
    return upper < lo + margin || lower > hi - margin;
}

static int fill_intersects(const fill_triangle *a, const fill_triangle *b)
{
    if (!overlap(&a->box, &b->box)) return 0;
    // Include in-plane edge normals for coplanar triangles.
    for (int i = 0; i < 3; ++i) {
        float axis[3];
        cross(a->n, a->edge[i], axis);
        if (fill_separate(a, b, axis)) return 0;
        cross(b->n, b->edge[i], axis);
        if (fill_separate(a, b, axis)) return 0;
    }
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) {
        float axis[3];
        cross(a->edge[i], b->edge[j], axis);
        if (fill_separate(a, b, axis)) return 0;
    }
    return !fill_separate(a, b, a->n) && !fill_separate(a, b, b->n);
}

/* A cut can leave a matching edge even when the source face turned away
 * from the proposed strip. Also catch shorter edges along a T junction. */
static int fill_cut(const fill_triangle *a, const fill_triangle *b)
{
    for (int i = 0; i < 3; ++i) {
        const float *edge = a->edge[i];
        float len = dot3(edge, edge);
        if (len < EX_GAP_MAX * EX_GAP_MAX) continue;
        float t[3];
        int on[3];
        for (int j = 0; j < 3; ++j) {
            float delta[3];
            for (int k = 0; k < 3; ++k) delta[k] = b->v[j][k] - a->v[i][k];
            t[j] = dot3(delta, edge) / len;
            for (int k = 0; k < 3; ++k) delta[k] -= t[j] * edge[k];
            on[j] = dot3(delta, delta) <= EX_SEAM_EPS * EX_SEAM_EPS;
        }
        for (int j = 0; j < 3; ++j) {
            int k = (j + 1) % 3;
            if (!on[j] || !on[k]) continue;
            float start = fmaxf(0, fminf(t[j], t[k])), end = fminf(1, fmaxf(t[j], t[k]));
            if (end > start && (end-start)*(end-start)*len > EX_SEAM_EPS * EX_SEAM_EPS) return 1;
        }
    }
    return 0;
}

// Track only actual shared edges. Proximity alone cannot prove that a
// proposed face belongs to the rim or that its winding is consistent.
static int fill_equal(const float *x, const float *y)
{
    return x[0] == y[0] && x[1] == y[1] && x[2] == y[2];
}

static int fill_contact(const fill_triangle *a, const fill_triangle *b, unsigned *left, unsigned *right)
{
    int touched = 0;
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) {
        if (!fill_equal(a->v[i], b->v[j])) continue;
        if (fill_equal(a->v[(i+1)%3], b->v[(j+1)%3])) return -1;
        int k = (j+2)%3;
        if (!fill_equal(a->v[(i+1)%3], b->v[k])) continue;
        if ((*left & (1u<<i)) || (*right & (1u<<k))) return -1;
        *left |= 1u<<i;
        *right |= 1u<<k;
        touched = 1;
    }
    return touched;
}

// Score each edge-connected repair independently. A successful repair
// elsewhere on the prop must never justify a bridge across an open slot.
static unsigned fill_filter(world *w, const fill_triangle *tri, unsigned count)
{
    unsigned used[EX_FILL_MAX], group[EX_FILL_MAX];
    int gain[EX_FILL_MAX] = {0};
    for (unsigned i = 0; i < count; ++i) {
        used[i] = tri[i].support;
        group[i] = i;
        for (unsigned j = 0; j < i; ++j) {
            if (!overlap(&tri[i].box, &tri[j].box)) continue;
            int link = fill_contact(tri+i, tri+j, used+i, used+j);
            if (!link) continue;
            unsigned from = group[j];
            if (link < 0) gain[i] = -4 * (int)EX_FILL_MAX;
            if (from == i) continue;
            gain[i] += gain[from];
            for (unsigned k = 0; k < i; ++k) if (group[k] == from) group[k] = i;
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        for (unsigned bit = 1; bit <= 4; bit <<= 1) {
            if (tri[i].support & bit) ++gain[group[i]];
            if (!(used[i] & bit)) --gain[group[i]];
        }
    }
    unsigned kept = 0;
    for (unsigned i = 0; i < count; ++i) if (gain[group[i]] > 0) {
        fill_face face = w->fill[i];
        leaf *l = w->leaves + face.owner;
        ++l->fill_count;
        if (!face.hidden) ++l->fill_visible;
        w->fill[kept++] = face;
    }
    return kept;
}

/* Query the original world, including hidden and deliberately removed faces.
 * Never cover a player's cut or double a face in another material or draw. */
static int fill_clear(const world *w, fill_triangle *t, unsigned node, unsigned *budget)
{
    const branch *b = w->tree + node;
    if (!overlap(&t->box, &b->bounds)) return 1;
    if (!b->count) return fill_clear(w, t, b->left, budget) && fill_clear(w, t, b->right, budget);
    for (unsigned i = b->first; i < b->first + b->count; ++i) {
        const draw *d = w->draws + w->draw_order[i];
        if (!overlap(&t->box, &d->bounds)) continue;
        for (const leaf *l = w->leaves + d->leaf; l < w->leaves + d->leaf + d->leaves; ++l) {
            if (!overlap(&t->box, &l->bounds)) continue;
            for (unsigned j = l->block; j < l->block + l->blocks; ++j) {
                const ray_block *r = w->blocks + j;
                if (!overlap(&t->box, &r->bounds)) continue;
                if (*budget < r->count) { *budget = 0; return 0; }
                *budget -= r->count;
                for (unsigned k = r->first; k < r->first + r->count; ++k) {
                    const byte_t *v[3];
                    fill_triangle other;
                    corners(d, w->order[k], v);
                    fill_geometry(&other, v);
                    if (!overlap(&t->box, &other.box)) continue;
                    unsigned side = 0;
                    int linked = fill_contact(t, &other, &t->support, &side);
                    if (linked < 0 || (!has(pins(w), k) && (linked || fill_cut(t, &other)))) return 0;
                    if (fill_intersects(t, &other)) return 0;
                }
            }
        }
    }
    return 1;
}

/* Index open edge midpoints. Only mutual, unique matches within one
 * connected shell can contribute faces, even in a multi-selection. */
static int fill_matches(const world *w, part *a, seam *edges, unsigned n, unsigned *heads,
                        unsigned mask, const sh_asset_request *req)
{
    unsigned checks = 32 * n;
    memset(heads, 0, (mask + 1) * sizeof *heads);
    for (unsigned i = 0; i < n; ++i) {
        if (!(i % 1024) && cancelled(req)) return 0;
        seam *e = edges + i;
        unsigned id = e->face - 1;
        unsigned short x[3], y[3];
        fill_indices(w, a, e, x);
        const draw *d = w->draws + a[id].src;
        unsigned cell[3], lo[3];
        for (int k = 0; k < 3; ++k) {
            double m = (double)bef(d->v + x[0]*48 + k*4) + bef(d->v + x[1]*48 + k*4);
            m /= 4.0 * EX_GAP_MAX;
            cell[k] = (unsigned)(int64_t)floor(m);
            lo[k] = (unsigned)(int64_t)floor(m - 0.5);
        }
        for (unsigned q = 0; q < 8; ++q) {
            unsigned h = seam_cell(lo[0] + (q&1), lo[1] + ((q>>1)&1), lo[2] + (q>>2));
            for (unsigned j = heads[h & mask]; j; j = edges[j-1].third) {
                if (!checks) return 0;
                --checks;
                seam *f = edges + j - 1;
                if (f->hash != h || e->face == f->face || a[id].src != a[f->face-1].src ||
                    root(a, id) != root(a, f->face-1)) continue;
                fill_indices(w, a, f, y);
                fill_face test[2];
                if (!fill_pair(d, y, x, test)) continue;
                e->other = e->other ? UINT_MAX : j;
                f->other = f->other ? UINT_MAX : i + 1;
            }
        }
        e->hash = seam_cell(cell[0], cell[1], cell[2]);
        e->third = heads[e->hash & mask];
        heads[e->hash & mask] = i + 1;
    }
    return 1;
}

/* A strip can end in a small jagged opening where a bevel turns a corner.
 * Only walk from a new short edge. Never cap an arbitrary world boundary. */
#define EX_TIP_MAX 8
typedef struct {
    unsigned short ix[EX_TIP_MAX], anchor;
    unsigned island;
    float normal[EX_TIP_MAX][3], density;
    seam *edge[EX_TIP_MAX];
    int hidden, length;
} fill_tip;

/* Build directed boundary chains once, after the long gaps have closed.
 * Side numbers above two refer to a newly inserted strip triangle. */
static void fill_border(const world *w, const part *a, const seam *e, unsigned short ix[3])
{
    if (e->side < 3) { fill_indices(w, a, e, ix); return; }
    const fill_face *f = w->fill + e->side/3 - 1;
    for (int k = 0; k < 3; ++k) ix[k] = f->index[(e->side+k)%3];
}

typedef struct {
    const world *w;
    part *a;
    seam *edges;
    unsigned *heads, mask, checks;
} fill_graph;

static void fill_tip_index(fill_graph *g, unsigned n, int original)
{
    memset(g->heads, 0, (g->mask + 1) * sizeof *g->heads);
    for (unsigned i = 0; i < n; ++i) if (original || !g->edges[i].other) {
        seam *e = g->edges + i;
        e->third = 0;
        unsigned short ix[3];
        fill_border(g->w, g->a, e, ix);
        const draw *d = g->w->draws + g->a[e->face-1].src;
        unsigned h = vertex_key(d->v + 48*ix[0]) & g->mask;
        e->hash = g->heads[h];
        g->heads[h] = i+1;
    }
}

/* Distinguish a thin slit from a notch in a broad opening. The projected
 * area of a closed rim divided by its squared perimeter is scale independent.
 * A circle scores one. A doubled-back crack scores close to zero. */
static int fill_keep_rims(fill_graph *g, unsigned n)
{
    const world *w = g->w;
    int candidate = 0;
    for (unsigned i = 0; i < n; ++i)
        if (g->edges[i].other && g->edges[i].other <= n) { candidate = 1; break; }
    if (!candidate) return 1;
    fill_tip_index(g, n, 1);
    unsigned checks = 32*n;
    for (unsigned i = 0; i < n; ++i) {
        if (g->edges[i].third) continue;
        unsigned current = i+1, last = UINT_MAX;
        float origin[3], area[3] = {0}, perimeter = 0;
        while (current && !g->edges[current-1].third) {
            seam *e = g->edges + current-1;
            e->third = last; last = current;
            unsigned src = g->a[e->face-1].src;
            const draw *d = w->draws + src;
            unsigned short ix[3];
            fill_indices(w, g->a, e, ix);
            const byte_t *end = d->v + 48*ix[1];
            float x[3], y[3], delta[3], z[3];
            xyz(d->v + 48*ix[0], x); xyz(end, y);
            if (current == i+1) memcpy(origin, x, sizeof x);
            for (int k = 0; k < 3; ++k) {
                delta[k] = y[k]-x[k]; x[k] -= origin[k]; y[k] -= origin[k];
            }
            cross(x, y, z);
            for (int k = 0; k < 3; ++k) area[k] += z[k];
            perimeter += sqrtf(dot3(delta, delta));

            current = 0;
            for (unsigned j = g->heads[vertex_key(end) & g->mask]; j; j = g->edges[j-1].hash) {
                if (!checks) return 0;
                --checks;
                const seam *f = g->edges + j-1;
                if (g->a[f->face-1].src != src) continue;
                unsigned short other[3];
                fill_indices(w, g->a, f, other);
                if (!same_xyz(end, d->v + 48*other[0])) continue;
                if (current) { current = 0; break; }
                current = j;
            }
        }
        if (current == i+1 && 6.2831853f * sqrtf(dot3(area, area)) > 0.55f * perimeter * perimeter) {
            // Exclude the whole rim from both strip matching and corner filling.
            for (; last != UINT_MAX; last = g->edges[last-1].third) g->edges[last-1].other = UINT_MAX;
        }
    }
    return 1;
}

static int fill_same_corner(const draw *d, const byte_t *p, const byte_t *q)
{
    return same_xyz(p, q) && patch(d, p) == patch(d, q) && !memcmp(p + d->uv, q + d->uv, 8);
}

// Two corner holes can meet at one point. Enumerate simple loops from
// one directed edge, rejecting repeated vertices and competing closures.
static void fill_walk(fill_graph *g, unsigned src, seam *e, int n, fill_tip *path, fill_tip *result, int *found)
{
    const draw *d = g->w->draws + src;
    unsigned short ix[3];
    fill_border(g->w, g->a, e, ix);
    const byte_t *at = d->v + 48*ix[1];
    // Keep even a chain of touching loops local to one original strip end.
    float offset[3];
    lod_delta(d, ix[1], path->anchor, offset);
    if (dot3(offset, offset) > 1.0f || root(g->a, e->face-1) != path->island) return;
    float density = fill_density(d, ix, path->normal[n]);
    if (!(fabsf(density) > 1e-12f)) return;
    if (!n) path->density = density;
    float ratio = density / path->density;
    if (!(ratio > 0.55f && ratio < 1.65f)) return;
    path->ix[n] = ix[0];
    path->edge[n] = e;
    ++n;
    if (fill_same_corner(d, at, d->v + 48*path->ix[0])) {
        if (n >= 3) {
            *result = *path;
            result->length = n;
            ++*found;
        }
        return;
    }
    if (n == EX_TIP_MAX) return;
    for (int k = 0; k < n; ++k) {
        float delta[3];
        lod_delta(d, ix[1], path->ix[k], delta);
        float r = dot3(delta, delta);
        if (!(r > 0 && r <= 1.0f)) return;  // at most 19 mm across
    }
    for (unsigned j = g->heads[vertex_key(at) & g->mask]; j && *found < 2; j = g->edges[j-1].hash) {
        if (!g->checks) return;
        --g->checks;
        seam *f = g->edges + j-1;
        if (f->other || g->a[f->face-1].src != src) continue;
        unsigned short next[3];
        fill_border(g->w, g->a, f, next);
        if (fill_same_corner(d, at, d->v + 48*next[0])) fill_walk(g, src, f, n, path, result, found);
    }
}

// Triangulate in the original texture chart. At most eight corners make
// it cheap to compare every diagonal, including on concave borders.
static int fill_triangulate(const draw *d, const fill_tip *tip, int n, fill_face *out)
{
    float cost[EX_TIP_MAX][EX_TIP_MAX] = {0};
    int split[EX_TIP_MAX][EX_TIP_MAX] = {0};
    for (int width = 2; width < n; ++width) for (int i = 0; i + width < n; ++i) {
        int j = i + width;
        cost[i][j] = FLT_MAX;
        for (int k = i+1; k < j; ++k) {
            if (cost[i][k] == FLT_MAX || cost[k][j] == FLT_MAX) continue;
            unsigned short ix[] = {tip->ix[i], tip->ix[j], tip->ix[k]};
            float normal[3], ratio = fill_density(d, ix, normal) / tip->density;
            if (!(ratio > 0.55f && ratio < 1.65f)) continue;
            float alignment = 1;
            if (k == i+1) alignment = fminf(alignment, dot3(normal, tip->normal[i]));
            if (j == k+1) alignment = fminf(alignment, dot3(normal, tip->normal[k]));
            if (width == n-1) alignment = fminf(alignment, dot3(normal, tip->normal[j]));
            if (alignment < 0.45f) continue;
            float score = cost[i][k] + cost[k][j] + fabsf(1-ratio) + (1-alignment);
            if (score < cost[i][j]) { cost[i][j] = score; split[i][j] = k; }
        }
    }
    if (!split[0][n-1]) return 0;
    int stack[EX_TIP_MAX][2] = {{0, n-1}}, todo = 1, size = 0;
    while (todo) {
        --todo;
        int i = stack[todo][0], j = stack[todo][1], k = split[i][j];
        out[size++] = (fill_face){{tip->ix[i], tip->ix[j], tip->ix[k]}, tip->anchor,
                                   0, tip->island, (byte_t)tip->hidden};
        if (i+1 < k) { stack[todo][0] = i; stack[todo++][1] = k; }
        if (k+1 < j) { stack[todo][0] = k; stack[todo++][1] = j; }
    }
    return size;
}

static int fill_append(world *w, leaf *l, fill_triangle *generated, unsigned *added,
                       const fill_face *faces, unsigned size, unsigned *budget)
{
    const draw *d = w->draws + l->source;
    if (*added + size > EX_FILL_MAX) return 0;
    for (unsigned k = 0; k < size; ++k) {
        fill_triangle *t = generated + *added + k;
        const unsigned short *ix = faces[k].index;
        const byte_t *v[] = { d->v + 48*ix[0], d->v + 48*ix[1], d->v + 48*ix[2] };
        fill_geometry(t, v);
        t->support = 0;
        if (!fill_clear(w, t, 0, budget)) return 0;
        for (unsigned m = 0; m < *added + k; ++m)
            if (fill_intersects(t, generated + m)) return 0;
    }
    // Accept a complete loop or leave it open.
    memcpy(w->fill + *added, faces, size * sizeof *faces);
    for (unsigned k = 0; k < size; ++k) w->fill[*added + k].owner = (unsigned)(l - w->leaves);
    *added += size;
    return 1;
}

/* Only seed from a reconstructed face. A second loop sharing one corner
 * can follow the first, but each boundary edge can be consumed just once. */
static void fill_corners(world *w, fill_graph *g, fill_triangle *generated, unsigned *added)
{
    unsigned budget = 131072, strips = *added;
    for (unsigned i = 0; i < *added && budget && g->checks; ++i) {
        const fill_face *seed = w->fill + i;
        leaf *l = w->leaves + seed->owner;
        const draw *d = w->draws + l->source;
        for (int k = 0; k < 3; ++k) {
            const byte_t *v = d->v + 48*seed->index[k];
            for (unsigned j = g->heads[vertex_key(v) & g->mask]; j; j = g->edges[j-1].hash) {
                if (!budget || !g->checks) return;
                --g->checks;
                seam *e = g->edges + j-1;
                if (e->other || g->a[e->face-1].src != l->source) continue;
                unsigned short ix[3];
                fill_border(w, g->a, e, ix);
                if (!fill_same_corner(d, v, d->v + 48*ix[0])) continue;
                fill_tip path = {0}, tip = {0};
                path.anchor = i < strips ? seed->index[k] : seed->anchor;
                path.island = seed->island;
                int found = 0;
                fill_walk(g, l->source, e, 0, &path, &tip, &found);
                if (!g->checks || found != 1) continue;
                tip.hidden = seed->hidden;
                for (int p = 0; p < tip.length; ++p) {
                    const seam *edge = tip.edge[p];
                    tip.hidden |= edge->side < 3 ? has(w->hidden, g->a[edge->face-1].slot)
                                                 : w->fill[edge->side/3 - 1].hidden;
                }
                fill_face cap[EX_TIP_MAX-2];
                int extra = fill_triangulate(d, &tip, tip.length, cap);
                for (int p = 0; p < extra; ++p)
                    memcpy(cap[p].support, seed->support, sizeof seed->support);
                if (extra && fill_append(w, l, generated, added, cap, (unsigned)extra, &budget))
                    for (int p = 0; p < tip.length; ++p) tip.edge[p]->other = UINT_MAX;
            }
        }
    }
}

static int fill_collect(world *w, part *a, seam *edges, unsigned *table, unsigned buckets,
                        const sh_asset_request *req)
{
    unsigned count = 0, used = 0;
    for (unsigned j = 0; j < w->nleaf; ++j) {
        const leaf *l = w->leaves + j;
        if (!l->selected) continue;
        if (cancelled(req)) return 0;
        for (unsigned i = l->first; i < l->first + l->count; ++i) if (has(pins(w), i)) {
            const byte_t *p[3];
            corners(w->draws + l->source, w->order[i], p);
            a[count].slot = i; a[count].src = l->source; a[count].next = j;
            a[count].parent = count; a[count].size = 1;
            unsigned key[] = {vertex_key(p[0]), vertex_key(p[1]), vertex_key(p[2])};
            for (unsigned k = 0; k < 3; ++k)
                record_edge(w, a, count, k, edges, table, table + buckets, &used, buckets - 1, p, key);
            ++count;
        }
    }
    unsigned n = 0;
    for (unsigned i = 0; i < used; ++i) {
        seam *e = edges + i;
        if (!e->other) edges[n++] = *e;
        else if (!e->third) {
            unsigned l = e->face - 1, r = e->other - 1;
            if (a[l].src != a[r].src) continue;
            const draw *d = w->draws + a[l].src;
            const byte_t *p[3], *q[3];
            corners(d, w->order[a[l].slot], p);
            corners(d, w->order[a[r].slot], q);
            if (patch(d, p[0]) == patch(d, q[0]) &&
                same_xyz(p[e->side & 3], q[((e->side >> 2) + 1) % 3])) join_faces(a, l, r);
        }
    }
    if (!fill_matches(w, a, edges, n, table, buckets - 1, req)) return 0;
    fill_graph graph = {w, a, edges, table, buckets-1, 65536};
    if (!fill_keep_rims(&graph, n)) return 0;

    unsigned added = 0, budget = 262144;
    fill_triangle generated[EX_FILL_MAX];
    for (unsigned i = 0; i < n; ++i) {
        seam *e = edges + i;
        if (e->other <= i + 1 || e->other > n) continue;
        seam *f = edges + e->other - 1;
        if (f->other != i + 1) continue;
        if (cancelled(req)) return 0;
        leaf *l = w->leaves + a[e->face-1].next;
        const draw *d = w->draws + l->source;
        unsigned short x[3], y[3];
        fill_indices(w, a, e, x);
        fill_indices(w, a, f, y);
        fill_face pair[2];
        unsigned size = fill_pair(d, x, y, pair);
        if (!size) continue;
        int hidden = has(w->hidden, a[e->face-1].slot) || has(w->hidden, a[f->face-1].slot);
        for (unsigned k = 0; k < size; ++k) {
            pair[k].hidden = (byte_t)hidden;
            pair[k].island = root(a, e->face-1);
            pair[k].support[0] = a[e->face-1].slot;
            pair[k].support[1] = a[f->face-1].slot;
        }
        if (!fill_append(w, l, generated, &added, pair, size, &budget)) {
            if (!budget || added + size > EX_FILL_MAX) return 0;
            continue;
        }
        // Replace the two long borders with the remaining short ends.
        if (!same_xyz(d->v + 48*x[0], d->v + 48*y[1])) {
            e->side = (added-size+1)*3 + 1;
            e->other = 0;
        }
        if (!same_xyz(d->v + 48*x[1], d->v + 48*y[0])) {
            f->side = added*3 + 2;
            f->other = 0;
        }
    }
    if (!added) return 1;
    fill_tip_index(&graph, n, 0);
    fill_corners(w, &graph, generated, &added);
    added = fill_filter(w, generated, added);
    if (!added) return 1;
    // Pack the two passes into contiguous ranges for the streaming leaves.
    fill_face sorted[EX_FILL_MAX];
    unsigned offset = 0;
    for (unsigned i = 0; i < w->nleaf; ++i) {
        offset += w->leaves[i].fill_count;
        w->leaves[i].fill_first = offset;
    }
    for (unsigned i = added; i; --i) {
        const fill_face *f = w->fill + i-1;
        sorted[--w->leaves[f->owner].fill_first] = *f;
    }
    memcpy(w->fill, sorted, added * sizeof *sorted);
    w->filled = added;
    return 1;
}

/* Resolve once on selection, before the viewer requests its new chunks. */
static void prepare_fill(world *w, const sh_asset_request *req)
{
    if (w->fill_revision == w->revision) return;
    w->filled = 0;
    for (unsigned i = 0; i < w->nleaf; ++i) w->leaves[i].fill_count = w->leaves[i].fill_visible = 0;
    if (w->count >= 2) {
        unsigned buckets = 16;
        while (buckets < 5*w->count) buckets *= 2;
        unsigned *table = calloc(buckets + (buckets+31)/32, sizeof *table);
        seam *edges = malloc(3*w->count * sizeof *edges);
        part *a = calloc(w->count, sizeof *a);
        if (table && edges && a && !fill_collect(w, a, edges, table, buckets, req))
            for (unsigned i = 0; i < w->nleaf; ++i) w->leaves[i].fill_count = w->leaves[i].fill_visible = 0;
        free(a); free(edges); free(table);
    }
    if (!cancelled(req)) w->fill_revision = w->revision;
}
