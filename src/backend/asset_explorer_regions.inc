/* Curved, welded scenery has no per-object IDs. Recover a hierarchy on the
 * complete original surface, independent of the aim position and render LOD.
 * Only the serial Explorer worker uses this scratch space. A failed walk leaves
 * the ordinary structural picker intact, never a cropped or partial region. */

// The normal field of a plane is constant. A cylindrical bevel varies
// along one axis. On a sculpted patch it sweeps an area on the unit sphere.
// Test rank in the original packed integers to avoid an angular tolerance.
static int double_curvature(const byte_t *p[3])
{
    int u[3], v[3];
    for (unsigned k = 0; k < 3; ++k) {
        u[k] = p[1][20+k] - p[0][20+k];
        v[k] = p[2][20+k] - p[0][20+k];
    }
    return u[1]*v[2] != u[2]*v[1] || u[2]*v[0] != u[0]*v[2] || u[0]*v[1] != u[1]*v[0];
}

// A flat-shaded face has no shading gradient. Look for independent
// bends across its edges, excluding orthogonal returns and parallel trim.
static int irregular_corner(const world *w, const part *a, unsigned i)
{
    float v[3][3], normal[3], first[3] = {0};
    source_triangle(w, a+i, v);
    face_normal(v, normal);
    int bends = 0;
    for (unsigned k = 0; k < 3; ++k) {
        unsigned id = a[i].adjacent[k];
        if (!id || a[id-1].material != a[i].material) continue;
        float q[3][3], other[3], axis[3];
        source_triangle(w, a+id-1, q);
        face_normal(q, other);
        float cosine = fabsf(dot3(normal, other));
        if (cosine < 0.1f || cosine > 0.9999f) continue;
        cross(normal, other, axis);
        normalize(axis);
        if (!bends++) memcpy(first, axis, sizeof first);
        else if (fabsf(dot3(first, axis)) < 0.92f) return 1;
    }
    return 0;
}

static int curved_surface(const world *w, const part *a, unsigned seed)
{
    // Compare areas so a dense trim strip cannot classify a building.
    double balance = 0, faceted = 0;
    for (unsigned i = a[seed].first; i != UINT_MAX; i = a[i].next) {
        if (a[i].frame != UINT_MAX || (a[i].adjacent[0] & EX_COPY)) return 0;
        const byte_t *p[3];
        corners(w->draws + a[i].src, w->order[a[i].slot], p);
        float x[3], y[3], z[3], normal[3];
        xyz(p[0], x); xyz(p[1], y); xyz(p[2], z);
        for (int k = 0; k < 3; ++k) { y[k] -= x[k]; z[k] -= x[k]; }
        cross(y, z, normal);
        double area = sqrt(dot3(normal, normal));
        balance += double_curvature(p) ? area : -area;
        if (!memcmp(p[0]+20,p[1]+20,3) && !memcmp(p[0]+20,p[2]+20,3) && irregular_corner(w,a,i))
            faceted += area;
        else faceted -= area;
    }
    return balance > 0 ? 1 : faceted > 0 ? 2 : 0;
}

typedef struct {
    unsigned slot, src, mate[3], patch;
    double normal[3], area;
} region_tri;

typedef struct {
    unsigned short head[256], next[EX_RAY_BLOCK * 3];
    unsigned index[EX_RAY_BLOCK];
} region_block;

typedef struct {
    const world *w;
    region_block **blocks;
    region_tri *tri;
    unsigned count, capacity;
} region_walk;

typedef struct {
    const byte_t *a, *b;
    unsigned slot, bucket, src, other, side, block;
    int ambiguous, rounded;
    float vertices[3][3];
    box3 edge;
} region_query;

static unsigned region_bucket(unsigned a, unsigned b)
{
    return ((a + b) * 0x9e3779b1u ^ (a ^ b) * 0x85ebca6bu) >> 24;
}

// Index a ray block only when an unresolved edge can actually fit inside it.
static region_block *region_index(region_walk *walk, const draw *d, unsigned block)
{
    region_block *map = walk->blocks[block];
    if (map) return map;
    const world *w = walk->w;
    const ray_block *b = w->blocks + block;
    map = (region_block *)calloc(1, sizeof *map);
    if (!map) return NULL;
    walk->blocks[block] = map;
    for (unsigned i = 0; i < b->count; ++i) {
        unsigned slot = b->first + i;
        if (!shown(w, slot, 0)) continue;
        const byte_t *p[3];
        corners(d, w->order[slot], p);
        unsigned key[] = { vertex_key(p[0]), vertex_key(p[1]), vertex_key(p[2]) };
        for (unsigned k = 0; k < 3; ++k) {
            unsigned h = region_bucket(key[k], key[(k + 1) % 3]), edge = i * 3 + k;
            map->next[edge] = map->head[h];
            map->head[h] = (unsigned short)(edge + 1);
        }
    }
    return map;
}

static int region_find(region_walk *walk, region_query *q, unsigned node)
{
    const world *w = walk->w;
    const branch *tree = w->tree + node;
    float slack = q->rounded ? EX_SEAM_EPS : 0;
    if (q->ambiguous || !enclosed(&q->edge, &tree->bounds, slack)) return 1;
    if (!tree->count)
        return region_find(walk, q, tree->left) && region_find(walk, q, tree->right);
    for (unsigned j = tree->first; j < tree->first + tree->count; ++j) {
        unsigned src = w->draw_order[j];
        const draw *d = w->draws + src;
        if (!enclosed(&q->edge, &d->bounds, slack)) continue;
        for (unsigned l = d->leaf; l < d->leaf + d->leaves; ++l) {
            const leaf *part_leaf = w->leaves + l;
            if (!enclosed(&q->edge, &part_leaf->bounds, slack)) continue;
            for (unsigned b = part_leaf->block; b < part_leaf->block + part_leaf->blocks; ++b) {
                const ray_block *block = w->blocks + b;
                if (!enclosed(&q->edge, &block->bounds, slack)) continue;
                region_block *map = region_index(walk, d, b);
                if (!map) return 0;
                unsigned start = q->rounded ? 3*block->count : map->head[q->bucket];
                for (unsigned id = start; id; id = q->rounded ? id - 1 : map->next[id - 1]) {
                    unsigned slot = block->first + (id - 1) / 3, e = (id - 1) % 3;
                    if (slot == q->slot) continue;
                    const byte_t *p[3];
                    corners(d, w->order[slot], p);
                    if (q->rounded) {
                        if (!shown(w, slot, 0)) continue;
                        float v[3][3];
                        for (unsigned k = 0; k < 3; ++k) xyz(p[(e+k)%3], v[k]);
                        if (!opposing_edges(q->vertices, v)) continue;
                    } else {
                        const byte_t *a = p[e], *end = p[(e + 1) % 3];
                        if (same_xyz(q->a, a) && same_xyz(q->b, end)) { q->ambiguous = 1; return 1; }
                        if (!same_xyz(q->a, end) || !same_xyz(q->b, a)) continue;
                    }
                    if (q->other != UINT_MAX) { q->ambiguous = 1; return 1; }
                    q->src = src; q->other = slot; q->side = e; q->block = b;
                }
            }
        }
    }
    return 1;
}

// Prefer exact edges. A quantized seam must be open at both ends
// and have one reciprocal match under the same tolerance as prop welding.
static int region_neighbor(region_walk *walk, region_query *q, const byte_t *p[3], unsigned k)
{
    q->a = p[k]; q->b = p[(k+1)%3]; q->other = UINT_MAX;
    q->bucket = region_bucket(vertex_key(q->a), vertex_key(q->b));
    empty(&q->edge);
    for (unsigned i = 0; i < 3; ++i) xyz(p[(k+i)%3], q->vertices[i]);
    include_point(&q->edge, q->vertices[0]); include_point(&q->edge, q->vertices[1]);
    if (!region_find(walk, q, 0)) return 0;
    if (!q->ambiguous && q->other == UINT_MAX) {
        q->rounded = 1;
        return region_find(walk, q, 0);
    }
    return 1;
}

static int region_append(region_walk *walk, unsigned slot, unsigned src)
{
    if (walk->capacity == walk->count) {
        unsigned cap = walk->capacity ? walk->capacity * 2 : 256;
        region_tri *more = (region_tri *)realloc(walk->tri, cap * sizeof *more);
        if (!more) return 0;
        walk->tri = more;
        walk->capacity = cap;
    }
    region_tri *f = walk->tri + walk->count;
    f->slot = slot; f->src = src; f->patch = walk->count++;
    for (int k = 0; k < 3; ++k) f->mate[k] = UINT_MAX;
    return 1;
}

static double region_dot(const double a[3], const double b[3])
{
    return a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
}

static int region_gather(region_walk *walk, const part *hit, int automatic, const sh_asset_request *req)
{
    const world *w = walk->w;
    if (!region_append(walk, hit->slot, hit->src)) return 0;
    double balance = 0;
    for (unsigned i = 0; i < walk->count; ++i) {
        if (!(i % 128) && cancelled(req)) return 0;
        region_tri *f = walk->tri + i;
        const byte_t *p[3];
        corners(w->draws + f->src, w->order[f->slot], p);
        float v[3][3];
        for (int k = 0; k < 3; ++k) xyz(p[k], v[k]);
        double u[3], t[3];
        for (int k = 0; k < 3; ++k) {
            u[k] = (double)v[2][k] - v[0][k];
            t[k] = (double)v[1][k] - v[0][k];
        }
        for (int k = 0; k < 3; ++k) {
            int x = (k + 1) % 3, y = (k + 2) % 3;
            f->normal[k] = u[x]*t[y] - u[y]*t[x];
        }
        double length = sqrt(region_dot(f->normal, f->normal));
        if (!(length > 0)) return 0;
        f->area = length * 0.5;
        balance += double_curvature(p) ? f->area : -f->area;
        for (int k = 0; k < 3; ++k) f->normal[k] /= length;
        for (unsigned k = 0; k < 3; ++k) {
            if (walk->tri[i].mate[k] != UINT_MAX) continue;
            region_query q = {0};
            q.slot = walk->tri[i].slot;
            if (!region_neighbor(walk, &q, p, k)) return 0;
            if (q.ambiguous || q.other == UINT_MAX) continue;
            const byte_t *opposite[3];
            corners(w->draws + q.src, w->order[q.other], opposite);
            if (q.rounded) {
                region_query back = {0};
                back.slot = q.other;
                if (!region_neighbor(walk, &back, opposite, q.side)) return 0;
                if (!back.rounded || back.ambiguous || back.other != q.slot || back.side != k) continue;
            }
            if (sh_path_after_prefix(w->names[material(w->draws + q.src, opposite[0])], "models/")) continue;
            unsigned *id = &walk->blocks[q.block]->index[q.other - w->blocks[q.block].first];
            if (q.other == hit->slot) *id = 1;
            if (!*id) {
                if (!region_append(walk, q.other, q.src)) return 0;
                *id = walk->count;
            }
            unsigned j = *id - 1;
            walk->tri[i].mate[k] = 3*j + q.side;
            walk->tri[j].mate[q.side] = 3*i + k;
        }
    }
    if (!automatic || balance > 0) return 1;
    if (automatic != 2) return 0;
    // Recheck on the complete walk so one rocky strip cannot classify
    // the entire building. A developable sheet bends about only one axis.
    double faceted = 0;
    for (unsigned i = 0; i < walk->count; ++i) {
        const region_tri *f = walk->tri+i;
        double first[3] = {0};
        int bends = 0, corner = 0;
        for (int k = 0; k < 3; ++k) {
            if (f->mate[k] == UINT_MAX) continue;
            const double *n = f->normal, *m = walk->tri[f->mate[k]/3].normal;
            double cosine = fabs(region_dot(n,m));
            if (cosine < 0.1 || cosine > 0.9999) continue;
            double axis[] = {n[1]*m[2]-n[2]*m[1], n[2]*m[0]-n[0]*m[2], n[0]*m[1]-n[1]*m[0]};
            double length = sqrt(region_dot(axis,axis));
            if (!bends++) for (int j = 0; j < 3; ++j) first[j] = axis[j]/length;
            else if (fabs(region_dot(first,axis)) < 0.92*length) corner = 1;
        }
        faceted += corner ? f->area : -f->area;
    }
    return faceted > 0;
}

// Every live boundary has two half-edges in the neighbor lists and one
// indexed heap entry. Contraction reuses those entries instead of leaving
// stale candidates in an ever-growing priority queue.
typedef struct {
    unsigned node[2], next[2], prev[2], pos;
    double length, turn, fold, resistance, priority;
} region_edge;

typedef struct {
    double area, length, fold, cost;
    unsigned child[2], head, link, label;
    int convex, split;
} region_node;

typedef struct {
    region_node *nodes;
    region_edge *edges;
    unsigned *heap, size, used, count;
    double perimeter, area;
} region_graph;

static int region_precedes(const region_graph *g, unsigned i, unsigned j)
{
    const region_edge *a = g->edges + i, *b = g->edges + j;
    if (a->priority != b->priority) return a->priority > b->priority;
    if (a->node[0] != b->node[0]) return a->node[0] < b->node[0];
    return a->node[1] < b->node[1];
}

static void region_heap(region_graph *g, unsigned at, unsigned id)
{
    unsigned *heap = g->heap;
    while (at && region_precedes(g, id, heap[(at - 1) / 2])) {
        unsigned p = (at - 1) / 2;
        g->edges[heap[at] = heap[p]].pos = at;
        at = p;
    }
    while (2*at + 1 < g->size) {
        unsigned p = 2*at + 1;
        if (p + 1 < g->size && region_precedes(g, heap[p+1], heap[p])) ++p;
        if (!region_precedes(g, heap[p], id)) break;
        g->edges[heap[at] = heap[p]].pos = at;
        at = p;
    }
    heap[at] = id;
    g->edges[id].pos = at;
}

static void region_attach(region_graph *g, unsigned id)
{
    region_edge *e = g->edges + id;
    double inverse = 0;
    for (unsigned k = 0; k < 2; ++k) {
        region_node *n = g->nodes + e->node[k];
        inverse += 1 / n->area;
        unsigned h = n->head;
        e->prev[k] = UINT_MAX; e->next[k] = h;
        if (h != UINT_MAX) g->edges[h/2].prev[h%2] = 2*id + k;
        n->head = 2*id + k;
    }
    e->priority = e->resistance * inverse;
    unsigned at = g->size++;
    region_heap(g, at, id);
}

static void region_detach(region_graph *g, unsigned id)
{
    region_edge *e = g->edges + id;
    for (unsigned k = 0; k < 2; ++k) {
        unsigned p = e->prev[k], q = e->next[k];
        if (p != UINT_MAX) g->edges[p/2].next[p%2] = q;
        else g->nodes[e->node[k]].head = q;
        if (q != UINT_MAX) g->edges[q/2].prev[q%2] = p;
    }
    --g->size;
    if (e->pos < g->size) region_heap(g, e->pos, g->heap[g->size]);
}

static void region_combine(region_edge *a, const region_edge *b)
{
    a->length += b->length;
    a->fold += b->fold;
    a->turn += b->turn;
    a->resistance += b->resistance;
}

// Score the whole seam against bending within the two regions. Normalize
// by the physical open perimeter, independent of interior triangulation.
static void region_merge(region_graph *g, unsigned id)
{
    const region_edge *e = g->edges + id;
    unsigned parent = g->used++;
    region_node *n = g->nodes + parent;
    region_node *a = g->nodes + e->node[0], *b = g->nodes + e->node[1];
    n->child[0] = e->node[0]; n->child[1] = e->node[1];
    n->area = a->area + b->area;
    double share = n->area / g->area;
    n->cost = g->perimeter * share * share;
    double inside = a->length + b->length, turn = a->fold + b->fold;
    n->length = inside + e->length;
    n->fold = turn + e->fold;
    n->convex = a->convex || b->convex;
    double separate = a->cost + b->cost + e->resistance;
    if (separate < n->cost && (n->convex || !inside) &&
        e->turn / e->length > (inside ? turn / inside : 0)) {
        n->cost = separate;
        n->split = 1;
    }
    region_detach(g, id);
}

// Gather all incident boundaries first. The opposite node remembers the
// first contact so a common neighbor gets exactly one combined edge.
static int region_contract(region_graph *g, const sh_asset_request *req)
{
    unsigned checks = 0;
    while (g->size) {
        if (!(g->used % 256) && cancelled(req)) return 0;
        unsigned parent = g->used;
        region_merge(g, g->heap[0]);
        region_node *n = g->nodes + parent;
        unsigned pending = UINT_MAX;
        for (unsigned k = 0; k < 2; ++k) {
            region_node *child = g->nodes + n->child[k];
            while (child->head != UINT_MAX) {
                if (!(++checks % 1024) && cancelled(req)) return 0;
                unsigned h = child->head, id = h/2;
                region_edge *e = g->edges + id;
                unsigned other = e->node[1 - h%2];
                region_detach(g, id);
                unsigned *link = &g->nodes[other].link;
                if (*link) region_combine(g->edges + *link - 1, e);
                else {
                    *link = id + 1;
                    e->node[0] = other; e->node[1] = parent;
                    e->next[0] = pending; pending = id;
                }
            }
        }
        while (pending != UINT_MAX) {
            unsigned id = pending;
            region_edge *e = g->edges + id;
            pending = e->next[0];
            g->nodes[e->node[0]].link = 0;
            region_attach(g, id);
        }
    }
    if (g->used != 2*g->count - 1) return 0;
    // Propagate each retained region down to its original planar patches.
    for (unsigned i = g->used; i-- > g->count;) {
        region_node *n = g->nodes + i;
        if (n->split && n->label == i) continue;
        for (int k = 0; k < 2; ++k) g->nodes[n->child[k]].label = n->label;
    }
    return 1;
}

static unsigned region_root(region_tri *tri, unsigned i)
{
    while (tri[i].patch != i) {
        tri[i].patch = tri[tri[i].patch].patch;
        i = tri[i].patch;
    }
    return i;
}

static int region_angle_order(const void *x, const void *y)
{
    const region_edge *a = x, *b = y;
    if (a->turn != b->turn) return a->turn < b->turn ? 1 : -1;
    if (a->node[0] != b->node[0]) return a->node[0] < b->node[0] ? -1 : 1;
    return (int)a->node[1] - (int)b->node[1];
}

static int region_slot_order(const void *x, const void *y)
{
    return (int)((const region_face *)x)->slot - (int)((const region_face *)y)->slot;
}

// Follow each vertex fan once. On a closed fan, net outward curvature
// distinguishes a raised feature from a smooth hollow. An edge midpoint
// only has two incident planar regions, so it cannot introduce a peak.
static void region_peaks(region_walk *walk, region_graph *g, double *turn)
{
    for (unsigned start = 0; start < 3*walk->count; ++start) {
        unsigned h = start, changes = 0;
        double total = 0;
        do {
            unsigned i = h/3, mate = walk->tri[i].mate[h%3];
            if (mate == UINT_MAX || turn[h] == DBL_MAX) break;
            if (walk->tri[i].patch != walk->tri[mate/3].patch) ++changes;
            total += turn[h];
            turn[h] = DBL_MAX;
            h = mate - mate%3 + (mate%3 + 1)%3;
        } while (h != start);
        if (h != start || changes < 3 || total >= 0) continue;
        do {
            g->nodes[walk->tri[h/3].patch].convex = 1;
            unsigned mate = walk->tri[h/3].mate[h%3];
            h = mate - mate%3 + (mate%3 + 1)%3;
        } while (h != start);
    }
}

// Collect edges by their first endpoint. Combine contacts along a planar
// seam in linear time before putting any of them into the indexed heap.
static void region_connect(region_graph *g, unsigned edges)
{
    for (unsigned i = edges; i--;) {
        region_edge *e = g->edges + i;
        if (e->node[0] == e->node[1]) continue;
        unsigned *bucket = &g->nodes[e->node[0]].child[0];
        e->next[0] = *bucket;
        *bucket = i + 1;
    }
    for (unsigned i = 0; i < g->count; ++i) {
        unsigned pending = 0;
        for (unsigned p = g->nodes[i].child[0]; p;) {
            region_edge *e = g->edges + p - 1;
            unsigned *link = &g->nodes[e->node[1]].link;
            unsigned next = e->next[0];
            if (*link) region_combine(g->edges + *link - 1, e);
            else {
                *link = p;
                e->next[0] = pending;
                pending = p;
            }
            p = next;
        }
        while (pending) {
            unsigned id = pending - 1;
            region_edge *e = g->edges + id;
            pending = e->next[0];
            g->nodes[e->node[1]].link = 0;
            region_attach(g, id);
        }
    }
}

static int region_prepare(region_walk *walk, region_graph *g, region_face *order, double *turn,
                          const sh_asset_request *req)
{
    region_tri *tri = walk->tri;
    const world *w = walk->w;
    unsigned edges = 0;
    double length = 0;
    for (unsigned i = 0; i < walk->count; ++i) {
        if (!(i % 512) && cancelled(req)) return 0;
        order[i].slot = tri[i].slot;
        order[i].next = i;
        g->area += tri[i].area;
        const byte_t *p[3];
        corners(w->draws + tri[i].src, w->order[tri[i].slot], p);
        float v[3][3];
        for (unsigned k = 0; k < 3; ++k) xyz(p[k], v[k]);
        for (unsigned k = 0; k < 3; ++k) {
            unsigned mate = tri[i].mate[k], j = mate/3;
            if (mate != UINT_MAX && tri[j].slot < tri[i].slot) continue;
            double side[3];
            for (int c = 0; c < 3; ++c) side[c] = (double)v[(k+1)%3][c] - v[k][c];
            double len = sqrt(region_dot(side, side));
            if (mate == UINT_MAX) { g->perimeter += len; continue; }
            // Clockwise front faces. The cross product's sign around this
            // directed edge distinguishes inward folds from outward ridges.
            const double *a = tri[i].normal, *b = tri[j].normal;
            double axis[] = {a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]};
            double cosine = region_dot(a, b);
            if (!region_dot(axis, axis) && cosine > 0) {
                unsigned u = region_root(tri, i), t = region_root(tri, j);
                if (tri[u].slot < tri[t].slot) tri[t].patch = u;
                else tri[u].patch = t;
                continue;
            }
            double angle = atan2(region_dot(axis, side) / len, cosine);
            turn[i*3+k] = turn[mate] = angle * len;
            region_edge *e = g->edges + edges++;
            e->node[0] = i; e->node[1] = j;
            e->turn = angle; e->length = len;
            length += len;
        }
    }
    qsort(order, walk->count, sizeof *order, region_slot_order);
    for (unsigned i = 0; i < walk->count; ++i) region_root(tri, i);
    // Root slots sort before their planar descendants. Reuse the patch
    // field only after all the union-find paths have been compressed.
    for (unsigned k = 0; k < walk->count; ++k) {
        unsigned i = order[k].next;
        tri[i].patch = tri[i].patch == i ? g->count++ : tri[tri[i].patch].patch;
        g->nodes[tri[i].patch].area += tri[i].area;
    }
    if (g->count == 1) {
        // One continuous plane already has a boundary.
        for (unsigned i = 0; i < walk->count; ++i) tri[i].patch = 0;
        g->count = g->used = 1;
        g->nodes[0].head = UINT_MAX;
        return 1;
    }
    g->used = g->count;
    for (unsigned i = 0; i < 2*g->count - 1; ++i) {
        region_node *n = g->nodes + i;
        n->label = i;
        n->head = UINT_MAX;
        double share = n->area / g->area;
        n->cost = g->perimeter * share * share;
    }
    region_peaks(walk, g, turn);

    // Rank valleys by the fraction of edge length at a stronger inward
    // angle. Ridges keep their full resistance, regardless of steepness.
    for (unsigned i = 0; i < edges; ++i) {
        region_edge *e = g->edges + i;
        unsigned a = tri[e->node[0]].patch, b = tri[e->node[1]].patch;
        e->node[0] = a < b ? a : b;
        e->node[1] = a < b ? b : a;
    }
    qsort(g->edges, edges, sizeof *g->edges, region_angle_order);
    double stronger = 0, previous = 0, rank = 1;
    for (unsigned i = 0; i < edges; ++i) {
        region_edge *e = g->edges + i;
        if (e->turn > 0) {
            if (e->turn != previous) { rank = stronger / length; previous = e->turn; }
            stronger += e->length;
        } else rank = 1;
        e->resistance = rank * e->length;
        e->turn *= e->length;
        e->fold = fabs(e->turn);
    }
    if (cancelled(req)) return 0;
    region_connect(g, edges);
    return region_contract(g, req);
}

// Each node owns one contiguous interval in the ordered source slots.
// Parent links and the hit patch locate either direction of a scale step
// without following every branch or repeating a geometric search.
static int cache_regions(world *w, region_walk *walk, region_graph *g, region_face *order, int automatic)
{
    unsigned count = walk->count;
    region_branch *tree = calloc(g->used, sizeof *tree);
    unsigned *slots = malloc(count * sizeof *slots);
    if (!tree || !slots) { free(tree); free(slots); return 0; }
    for (unsigned i = 0; i < count; ++i) {
        unsigned patch_id = walk->tri[order[i].next].patch;
        order[i].next = patch_id;
        order[i].first = g->nodes[patch_id].label;
        ++tree[patch_id].count;
    }
    for (unsigned i = g->count; i < g->used; ++i) {
        region_branch *n = tree + i;
        n->left = g->nodes[i].child[0];
        n->right = g->nodes[i].child[1];
        tree[n->left].parent = tree[n->right].parent = i;
        n->count = tree[n->left].count + tree[n->right].count;
    }
    for (unsigned i = g->used; i-- > g->count;) {
        region_branch *n = tree + i;
        tree[n->left].first = n->first;
        tree[n->right].first = n->first + tree[n->left].count;
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned patch_id = order[i].next;
        slots[tree[patch_id].first + g->nodes[patch_id].link++] = order[i].slot;
    }
    free_regions(&w->previous);
    w->previous = w->recent;
    w->recent = (region_cache){order, count, tree, slots, automatic};
    return 1;
}

static int build_regions(world *w, unsigned hit, int automatic, const sh_asset_request *req)
{
    region_walk walk = {0};
    region_graph graph = {0};
    walk.w = w;
    walk.blocks = (region_block **)calloc(w->nblock, sizeof *walk.blocks);
    if (!walk.blocks) return 0;
    int ok = region_gather(&walk, w->nearby.parts + hit, automatic, req);
    for (unsigned i = 0; i < w->nblock; ++i) if (walk.blocks[i]) free(walk.blocks[i]);
    free(walk.blocks);
    if (!ok || walk.count < 2) { free(walk.tri); return 0; }

    unsigned count = walk.count, capacity = 3*count/2 + 1;
    region_face *order = (region_face *)malloc(count * sizeof *order);
    double *turn = (double *)calloc(3*count, sizeof *turn);
    graph.nodes = (region_node *)calloc(2*count, sizeof *graph.nodes);
    graph.edges = (region_edge *)calloc(capacity, sizeof *graph.edges);
    graph.heap = (unsigned *)malloc(capacity * sizeof *graph.heap);
    ok = order && turn && graph.nodes && graph.edges && graph.heap &&
         region_prepare(&walk, &graph, order, turn, req) && !cancelled(req);
    if (ok) ok = cache_regions(w, &walk, &graph, order, automatic);
    if (!ok) free(order);
    free(graph.nodes); free(graph.edges); free(graph.heap); free(turn); free(walk.tri);
    return ok;
}

static int region_lookup(region_cache cache, unsigned slot, int scale, byte_t *mask, proposal *result)
{
    unsigned lo = 0, hi = cache.count;
    const region_face *index = cache.faces;
    while (lo < hi) {
        unsigned mid = (lo + hi)/2;
        if (index[mid].slot < slot) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= cache.count || index[lo].slot != slot) return 0;
    if (!scale && !cache.automatic) return 0;
    unsigned patch_id = index[lo].next;
    const region_branch *tree = cache.tree, *n = tree + index[lo].first;
    while (scale > 0 && n->parent) { n = tree + n->parent; --scale; }
    while (scale < 0 && n->right) {
        n = tree + (tree[patch_id].first < tree[n->right].first ? n->left : n->right);
        ++scale;
    }
    for (unsigned i = 0; i < n->count; ++i) propose_face(result, mask, cache.slots[n->first+i]);
    result->parts = result->surface = 1;
    return 1;
}

static int region_pick(world *w, unsigned slot, int scale, byte_t *mask, proposal *result)
{
    if (region_lookup(w->recent, slot, scale, mask, result)) return 1;
    if (!region_lookup(w->previous, slot, scale, mask, result)) return 0;
    region_cache temp = w->previous;
    w->previous = w->recent;
    w->recent = temp;
    return 1;
}
