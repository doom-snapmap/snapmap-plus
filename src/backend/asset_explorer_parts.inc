/* Edge connectivity is geometric. The two sides of a seam often have
 * different UVs, materials, source indices and even different draws. */
typedef struct { unsigned hash, face, side, other, third; } seam;

static unsigned vertex_key(const byte_t *v)
{
    unsigned h = 2166136261u;
    for (int k = 0; k < 3; ++k) {
        unsigned word = be32(v + k * 4);
        if (!(word << 1)) word = 0;  /* treat negative and positive zero alike */
        h = (h ^ word) * 16777619u;
    }
    h ^= h >> 16;
    return h;
}
static int same_xyz(const byte_t *x, const byte_t *y)
{
    for (unsigned k = 0; k < 12; k += 4) if (bef(x + k) != bef(y + k)) return 0;
    return 1;
}

// The high bit identifies a coincident copy. Its canonical face owns the edges.
#define EX_COPY 0x80000000u
static void record_edge(const world *w, part *a, unsigned face, unsigned side, seam *grid,
                        unsigned *table, unsigned *occupied, unsigned *filled, unsigned mask,
                        const byte_t *p[3], const unsigned key[3])
{
    unsigned j = (side + 1) % 3, x = key[side], y = key[j];
    if (x == y && same_xyz(p[side], p[j])) return;
    unsigned hash = (x + y) * 0x9e3779b1u ^ (x ^ y) * 0x85ebca6bu;
    hash ^= hash >> 16;
    unsigned i = hash & mask;
    for (; table[i]; i = (i + 1) & mask) {
        seam *e = grid + table[i] - 1;
        if (e->hash != hash) continue;
        const part *left = a + e->face - 1;
        const byte_t *q[3];
        corners(w->draws + left->src, w->order[left->slot], q);
        const byte_t *u = q[e->side & 3], *v = q[((e->side & 3) + 1) % 3];
        if ((same_xyz(p[side], u) && same_xyz(p[j], v)) || (same_xyz(p[side], v) && same_xyz(p[j], u))) {
            /* Three or more incident triangles can join two otherwise independent props. */
            // Store the two local edge numbers in two bits apiece.
            if (!e->other) { e->other = face + 1; e->side |= side << 2; }
            else if (!e->third) e->third = face + 1;
            else {
                // Preserve the veto for every face beyond the two primary
                // neighbors, even when the edge no longer stores their IDs.
                if (e->third != UINT_MAX) a[e->third - 1].owner = e->third - 1;
                a[face].owner = face;
                e->third = UINT_MAX;
            }
            return;
        }
    }
    seam *entry = grid + *filled;
    table[i] = ++*filled;
    occupied[i >> 5] |= 1u << (i & 31);
    *entry = (seam){hash, face + 1, side, 0, 0};
}

/* The world compiler fills the open underside of a placed model with
 * pieces of the surrounding tiled surface. Those contacts can be exact
 * edges, even for a tipped-over prop. Keep model and world patches apart. */
static int model_contact(const world *w, const part *a, const part *b)
{
    if (a->material == b->material) return 0;
    const char *x = w->names[a->material], *y = w->names[b->material];
    return (sh_path_after_prefix(x, "models/") && sh_path_after_prefix(y, "textures/")) ||
           (sh_path_after_prefix(y, "models/") && sh_path_after_prefix(x, "textures/"));
}

static void join_faces(part *a, unsigned x, unsigned y)
{
    x = root(a, x);
    y = root(a, y);
    if (x == y) return;
    if (a[x].size > a[y].size) { unsigned tmp = x; x = y; y = tmp; }
    a[x].parent = y;
    a[y].size += a[x].size;
    merge(&a[y].box, &a[x].box);
}

/* Atlas splits and layered glass can repeat a triangle under new vertex
 * IDs. Keep each source slot, but count only one copy toward edge valence. */
static int repeated_face(const world *w, part *a, unsigned face, unsigned *heads, unsigned mask,
                         const byte_t *p[3], const unsigned key[3])
{
    // A cyclic change of the starting corner leaves the hash unchanged.
    // Reuse the frame field until the edge table has been built.
    unsigned hash = (key[0] + key[1] + key[2]) * 0x85ebca6bu ^
                    (key[0] ^ key[1] ^ key[2]) * 0xc2b2ae35u ^ a[face].material;
    unsigned *head = heads + ((hash ^ (hash >> 16)) & mask);
    for (unsigned i = *head; i; i = a[i - 1].next) {
        const part *other = a + i - 1;
        if (other->face_hash != hash || other->material != a[face].material) continue;
        const byte_t *q[3];
        corners(w->draws + other->src, w->order[other->slot], q);
        // Exact positions in the same winding only. A reversed sheet,
        // another finish or a nearby surface is not a duplicate.
        for (unsigned j = 0; j < 3; ++j) {
            if (!same_xyz(p[0], q[j]) || !same_xyz(p[1], q[(j + 1) % 3]) ||
                !same_xyz(p[2], q[(j + 2) % 3])) continue;
            a[face].adjacent[0] = EX_COPY | i;
            join_faces(a, face, i - 1);
            return 1;
        }
    }
    a[face].face_hash = hash;
    a[face].next = *head;
    *head = face + 1;
    return 0;
}

/* The cooker can round the two copies of a seam differently. The tolerance
 * is under 0.04 mm in world space and applies only to unmatched edges. */
#define EX_SEAM_EPS (1.0f / 512.0f)
static unsigned seam_cell(unsigned x, unsigned y, unsigned z)
{
    unsigned h = x * 0x9e3779b1u ^ y * 0x85ebca6bu ^ z * 0xc2b2ae35u;
    return h ^ (h >> 16);
}
static void seam_corners(const world *w, const part *a, const seam *e, float v[3][3])
{
    const part *f = a + e->face - 1;
    const byte_t *p[3];
    corners(w->draws + f->src, w->order[f->slot], p);
    for (unsigned k = 0; k < 3; ++k) xyz(p[(e->side + k) % 3], v[k]);
}
static int opposing_edges(const float u[3][3], const float v[3][3])
{
    float along[3], left[3], right[3], x[3], y[3];
    for (int k = 0; k < 3; ++k) {
        if (fabsf(u[0][k] - v[1][k]) > EX_SEAM_EPS || fabsf(u[1][k] - v[0][k]) > EX_SEAM_EPS) return 0;
        along[k] = u[1][k] - u[0][k];
        left[k] = u[2][k] - u[0][k];
        right[k] = v[2][k] - v[1][k];
    }
    // Reject tiny edges and coincident sheets facing in opposite directions.
    if (dot3(along, along) <= 16 * EX_SEAM_EPS * EX_SEAM_EPS) return 0;
    cross(along, left, x);
    cross(along, right, y);
    float xy = dot3(x, y);
    return xy < 0 || (double)xy * xy < 0.99 * dot3(x, x) * dot3(y, y);
}

/* Only reciprocal, unambiguous matches may join. Reuse the exact-edge
 * table for the boundary list and the unused root IDs for its hash heads. */
static int stitch_open_edges(const world *w, neighborhood *local, seam *edges, unsigned n,
                             unsigned mask, const sh_asset_request *req)
{
    part *a = local->parts;
    unsigned *heads = local->roots;
    // Pathological coincident boundaries must not cause quadratic hover work.
    // No gap repairs are applied until all pairs have been checked.
    unsigned checks = 32 * n;
    memset(heads, 0, (mask + 1) * sizeof *heads);
    for (unsigned i = 0; i < n; ++i) {
        if (!(i % 1024) && cancelled(req)) return 0;
        seam *e = edges + i;
        float v[3][3];
        seam_corners(w, a, e, v);
        // Midpoint cells are twice the tolerance. Probe both neighboring
        // cells on each axis, including across zero and rounding boundaries.
        unsigned cell[3], lo[3];
        for (int k = 0; k < 3; ++k) {
            double p = ((double)v[0][k] + v[1][k]) * (0.25 / EX_SEAM_EPS);
            cell[k] = (unsigned)(int64_t)floor(p);
            lo[k] = (unsigned)(int64_t)floor(p - 0.5);
        }
        for (unsigned q = 0; q < 8; ++q) {
            unsigned h = seam_cell(lo[0] + (q & 1), lo[1] + ((q >> 1) & 1), lo[2] + (q >> 2));
            for (unsigned j = heads[h & mask]; j; j = edges[j - 1].third) {
                if (!checks) return 1;
                --checks;
                seam *other = edges + j - 1;
                if (other->hash != h || other->face == e->face) continue;
                float u[3][3];
                seam_corners(w, a, other, u);
                if (!opposing_edges(u, v)) continue;
                e->other = e->other ? UINT_MAX : j;
                other->other = other->other ? UINT_MAX : i + 1;
            }
        }
        e->hash = seam_cell(cell[0], cell[1], cell[2]);
        e->third = heads[e->hash & mask];
        heads[e->hash & mask] = i + 1;
    }
    for (unsigned i = 0; i < n; ++i) {
        const seam *e = edges + i;
        if (e->other <= i + 1 || e->other == UINT_MAX) continue;
        const seam *other = edges + e->other - 1;
        if (other->other != i + 1 || model_contact(w, a + e->face - 1, a + other->face - 1)) continue;
        a[e->face - 1].adjacent[e->side] = other->face;
        a[other->face - 1].adjacent[other->side] = e->face;
        join_faces(a, e->face - 1, other->face - 1);
    }
    return 1;
}

/* A material island is an insert only if its entire boundary meets a
 * single surrounding component. One open or disputed edge vetoes a claim. */
static void note_border(part *a, unsigned face, unsigned neighbor)
{
    unsigned i = a[face - 1].island;
    unsigned other = neighbor ? a[neighbor - 1].island : i;
    if (a[i].owner == UINT_MAX) a[i].owner = other;
    else if (a[i].owner != other) a[i].owner = i;
}

static void find_frames(const world *w, part *a, unsigned count, const seam *edges, const unsigned *order, unsigned n)
{
    for (unsigned i = 0; i < count; ++i) {
        a[i].island = root(a, i);
        if (a[i].owner != UINT_MAX) a[a[i].island].owner = a[i].island;
    }
    for (unsigned i = 0; i < n; ++i) {
        const seam *e = edges + order[i];
        if (!e->other || e->third || model_contact(w, a + e->face - 1, a + e->other - 1)) {
            note_border(a, e->face, 0);
            if (e->other) note_border(a, e->other, 0);
            if (e->third && e->third != UINT_MAX) note_border(a, e->third, 0);
        } else if (a[e->face - 1].island != a[e->other - 1].island) {
            note_border(a, e->face, e->other);
            note_border(a, e->other, e->face);
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned id = a[i].island;
        if (id != i) continue;
        unsigned owner = a[id].owner;
        if (owner == UINT_MAX || a[owner].size <= a[id].size ||
            !enclosed(&a[id].box, &a[owner].box, EX_SEAM_EPS)) a[id].owner = id;
    }
    // Only an island with a proven insert can claim additional panels.
    // Mark hosts before whole-object unions grow their boxes into the building.
    for (unsigned i = 0; i < count; ++i) {
        if (a[i].island != i || a[i].owner == i) continue;
        part *host = a + a[i].owner;
        if (span(&host->box) <= 1024) host->colors = 1;
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned host = a[a[i].island].owner;
        a[i].frame = a[host].colors ? host : UINT_MAX;
    }
    for (unsigned i = 0; i < count; ++i) a[i].colors = 0;
}

/* Two coincident layers can make an internal diagonal look like a junction.
 * A short edge can also end midway along a longer one. Only reconsider
 * unclaimed edges of isolated triangles, never two established objects. */
static void source_triangle(const world *w, const part *a, float v[3][3])
{
    const byte_t *p[3];
    corners(w->draws + a->src, w->order[a->slot], p);
    for (unsigned j = 0; j < 3; ++j) xyz(p[j], v[j]);
}

static void face_normal(float v[3][3], float n[3])
{
    float u[3], t[3];
    for (int k = 0; k < 3; ++k) {
        u[k] = v[1][k] - v[0][k];
        t[k] = v[2][k] - v[0][k];
    }
    cross(u, t, n);
    normalize(n);
}

static int continues_edge(float x[3][3], unsigned side, float y[3][3], unsigned edge)
{
    float axis[3], d[3], u[2];
    for (int k = 0; k < 3; ++k) axis[k] = x[(side + 1) % 3][k] - x[side][k];
    float length = sqrtf(dot3(axis, axis));
    if (length < 0.1f) return 0;
    for (int k = 0; k < 3; ++k) axis[k] /= length;
    for (unsigned j = 0; j < 2; ++j) {
        for (int k = 0; k < 3; ++k) d[k] = y[(edge + j) % 3][k] - x[side][k];
        u[j] = dot3(axis, d);
        for (int k = 0; k < 3; ++k) d[k] -= u[j] * axis[k];
        if (dot3(d, d) > 0.01f * 0.01f) return 0;
    }
    // Consistent normals and opposite edge traversal put the interiors
    // on opposite sides. Reject partial crossings and point contacts.
    float overlap = fminf(length, u[0]) - fmaxf(0, u[1]);
    return u[0] - u[1] >= 0.1f && overlap >= fminf(length, u[0] - u[1]) - 0.01f;
}

// Only consider neighbors from the same draw and finish as the isolated
// triangle. Shared authored indices take precedence over a geometric seam.
static unsigned repair_bucket(const part *p, unsigned mask)
{
    return (p->src * 0x9e3779b1u + p->material) & mask;
}

static void repair_loose(const world *w, neighborhood *local, unsigned mask)
{
    part *a = local->parts;
    unsigned count = local->used, budget = 12 * count;
    int needed = 0;
    for (unsigned i = 0; i < count; ++i)
        if (a[i].parent == i && a[i].size == 1) { needed = 1; break; }
    if (!needed) return;
    memset(local->roots, 0, (mask + 1) * sizeof *local->roots);
    for (unsigned i = 0; i < count; ++i) {
        a[i].owner = UINT_MAX;
        if (a[i].parent != i || a[i].size != 1) continue;
        a[i].owner = i;
        memset(a[i].pair, 0, sizeof a[i].pair);
        local->roots[repair_bucket(a + i, mask)] = UINT_MAX;
    }
    // Only index draws and finishes with a loose triangle.
    for (unsigned i = 0; i < count; ++i) {
        unsigned *head = local->roots + repair_bucket(a + i, mask);
        if (!*head || (a[i].adjacent[0] & EX_COPY) ||
            (a[i].adjacent[0] && a[i].adjacent[1] && a[i].adjacent[2])) continue;
        a[i].next = *head == UINT_MAX ? 0 : *head;
        *head = i + 1;
    }
    for (unsigned i = 0; i < count; ++i) {
        if (a[i].owner != i) continue;
        float x[3][3], normal[3];
        const byte_t *p[3];
        corners(w->draws + a[i].src, w->order[a[i].slot], p);
        source_triangle(w, a + i, x);
        face_normal(x, normal);
        box3 bounds = a[i].box;
        for (int k = 0; k < 3; ++k) { bounds.lo[k] -= 0.01f; bounds.hi[k] += 0.01f; }
        for (unsigned id = local->roots[repair_bucket(a + i, mask)]; id && id != UINT_MAX; id = a[id - 1].next) {
            if (!budget--) return;
            unsigned j = id - 1;
            if (i == j || a[i].src != a[j].src || a[i].material != a[j].material || !overlap(&bounds, &a[j].box)) continue;
            float y[3][3], other[3];
            const byte_t *q[3];
            corners(w->draws + a[j].src, w->order[a[j].slot], q);
            source_triangle(w, a + j, y);
            face_normal(y, other);
            if (dot3(normal, other) < 0.97f) continue;
            for (unsigned k = 0; k < 3; ++k) {
                if (a[i].adjacent[k] || a[i].pair[k] == UINT_MAX) continue;
                for (unsigned e = 0; e < 3; ++e) {
                    if (a[j].adjacent[e] || !continues_edge(x, k, y, e)) continue;
                    // Full matching edges at an ambiguous junction need
                    // shared indices. A T-junction has different endpoints.
                    if ((p[k] != q[(e + 1) % 3] || p[(k + 1) % 3] != q[e]) &&
                        same_xyz(p[k], q[(e + 1) % 3]) && same_xyz(p[(k + 1) % 3], q[e])) continue;
                    a[i].pair[k] = a[i].pair[k] ? UINT_MAX : (id << 2) | e;
                }
            }
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        if (a[i].owner != i) continue;
        for (unsigned k = 0; k < 3; ++k) {
            unsigned match = a[i].pair[k];
            if (!match || match == UINT_MAX) continue;
            unsigned j = (match >> 2) - 1, side = match & 3;
            if (a[j].owner == j && a[j].pair[side] != (((i + 1) << 2) | k)) continue;
            a[i].adjacent[k] = j + 1;
            if (!a[j].adjacent[side]) a[j].adjacent[side] = i + 1;
            join_faces(a, i, j);
        }
    }
}

static int connect_parts(const world *w, neighborhood *local, const sh_asset_request *req, int objects, int automatic)
{
    part *a = local->parts;
    if (!local->used) { local->count = 0; return 1; }
    unsigned heads = 1;
    while (heads < local->used) heads *= 2;
    memset(local->roots, 0, heads * sizeof *local->roots);
    unsigned buckets = 16;
    while (buckets < 5 * local->used) buckets *= 2;
    // Probe narrow indices. Keep the full edge records dense so unused
    // buckets take only one word during each neighborhood expansion.
    unsigned filled = 0;
    unsigned words = (buckets + 31) / 32;
    unsigned *table = (unsigned *)calloc(buckets + words, sizeof *table);
    seam *grid = (seam *)malloc(3 * local->used * sizeof *grid);
    if (!table || !grid) { free(table); free(grid); return 0; }
    unsigned *occupied = table + buckets;
    for (unsigned i = 0; i < local->used; ++i) {
        if (!(i % 2048) && cancelled(req)) { free(table); free(grid); return 0; }
        a[i].owner = UINT_MAX;
        const byte_t *p[3];
        corners(w->draws + a[i].src, w->order[a[i].slot], p);
        unsigned key[] = {vertex_key(p[0]), vertex_key(p[1]), vertex_key(p[2])};
        if (repeated_face(w, a, i, local->roots, heads - 1, p, key)) continue;
        for (unsigned k = 0; k < 3; ++k) record_edge(w, a, i, k, grid, table, occupied, &filled, buckets - 1, p, key);
    }
    // Retain bucket order for the original prop tie-breaks. Compact the
    // surviving boundary indices into the slots already visited.
    unsigned boundary = 0, openings = 0;
    for (unsigned word = 0; word < words; ++word) {
        for (unsigned bits = occupied[word]; bits; bits &= bits - 1) {
            unsigned long bit;
            _BitScanForward(&bit, bits);
            unsigned index = table[word * 32 + bit] - 1;
            const seam *e = grid + index;
            if (e->other && !e->third) {
                part *left = a + e->face - 1, *right = a + e->other - 1;
                if (!model_contact(w, left, right)) {
                    left->adjacent[e->side & 3] = e->other;
                    right->adjacent[e->side >> 2] = e->face;
                }
                if (left->material == right->material) {
                    join_faces(a, e->face - 1, e->other - 1);
                    continue;
                }
            }
            table[boundary++] = index;
            if (!e->other) ++openings;
        }
    }
    if (objects) {
        find_frames(w, a, local->used, grid, table, boundary);
        for (unsigned i = 0; i < boundary; ++i) {
            seam e = grid[table[i]];
            if (e.other && !e.third && !model_contact(w, a + e.face - 1, a + e.other - 1))
                join_faces(a, e.face - 1, e.other - 1);
        }
    } else {
        for (unsigned i = 0; i < local->used; ++i) a[i].frame = UINT_MAX;
    }
    seam *open = openings ? (seam *)malloc(openings * sizeof *open) : NULL;
    if (openings && !open) { free(table); free(grid); return 0; }
    unsigned open_edges = 0;
    /* A small closing triangle can share an edge with both sides of a seam.
     * Accept it only after the two larger neighbors already agree on ownership. */
    for (unsigned i = 0; i < boundary; ++i) {
        const seam *e = grid + table[i];
        if (!e->other) { open[open_edges++] = *e; continue; }
        if (!e->third || e->third == UINT_MAX || model_contact(w, a + e->face - 1, a + e->other - 1) ||
            model_contact(w, a + e->face - 1, a + e->third - 1)) continue;
        unsigned x = root(a, e->face - 1), y = root(a, e->other - 1), z = root(a, e->third - 1);
        if (x != y) {
            if (x == z) z = y;
            else if (y == z) { z = x; x = y; }
            else continue;
        }
        if (x == z || a[z].size != 1 || a[x].size < 2 || span(&a[z].box) > 0.1f * span(&a[x].box)) continue;
        a[z].parent = x;
        ++a[x].size;
        merge(&a[x].box, &a[z].box);
    }
    free(table);
    free(grid);
    int ok = !open_edges || stitch_open_edges(w, local, open, open_edges, heads - 1, req);
    free(open);
    if (!ok) return 0;
    if (automatic && !objects) repair_loose(w, local, heads - 1);
    local->count = 0;
    for (unsigned i = 0; i < local->used; ++i) {
        part *body = a + root(a, i);
        if (a + i == body) local->roots[local->count++] = i;
        a[i].next = body->first;
        body->first = i;
        unsigned k = 0;
        while (k < body->colors && body->palette[k] != a[i].material) ++k;
        if (k == body->colors && k < _countof(body->palette)) body->palette[body->colors++] = a[i].material;
    }
    return 1;
}

/* Keep one bounded scratch area in the open viewer. Draw, block and then
 * exact triangle bounds reject distant geometry before allocating edge rows. */
static int scan_parts(world *w, const box3 *area, int isolate, const sh_asset_request *req, unsigned finish, int automatic)
{
    neighborhood *local = &w->nearby;
    local->revision = local->used = 0;
    unsigned limit = finish == UINT_MAX ? EX_AIM_MAX : EX_SURFACE_MAX;
    for (unsigned j = 0; j < w->ndraw; ++j) {
        const draw *d = w->draws + j;
        if (!overlap(&d->bounds, area)) continue;
        if (cancelled(req)) return 0;
        if (finish != UINT_MAX) {
            unsigned k = 0;
            while (k < d->nmat && d->mat[k] != finish) ++k;
            if (k == d->nmat) continue;
        }
        const leaf *start = w->leaves + d->leaf;
        const leaf *last = start + d->leaves - 1;
        for (unsigned b = start->block; b < last->block + last->blocks; ++b) {
            const ray_block *block = w->blocks + b;
            if (!overlap(&block->bounds, area)) continue;
            for (unsigned i = block->first; i < block->first + block->count; ++i) {
                if (!shown(w, i, isolate)) continue;
                const byte_t *p[3];
                float v[3];
                box3 bounds;
                empty(&bounds);
                corners(d, w->order[i], p);
                unsigned mat = material(d, p[0]);
                if (finish != UINT_MAX && mat != finish) continue;
                for (int k = 0; k < 3; ++k) { xyz(p[k], v); include_point(&bounds, v); }
                if (!overlap(&bounds, area)) continue;
                if (local->used == limit) return -1;
                if (local->used == local->capacity) {
                    unsigned cap = local->capacity ? local->capacity * 2 : 512;
                    part *next = (part *)realloc(local->parts, cap * sizeof *next);
                    if (!next) return 0;
                    local->parts = next;
                    unsigned *ids = (unsigned *)realloc(local->roots, cap * sizeof *ids);
                    if (!ids) return 0;
                    local->roots = ids;
                    local->capacity = cap;
                }
                part *row = local->parts + local->used;
                row->slot = i; row->src = j; row->parent = local->used++;
                memset(row->adjacent, 0, sizeof row->adjacent);
                row->size = 1; row->first = UINT_MAX; row->box = bounds;
                row->material = mat; row->colors = 0;
            }
        }
    }
    if (!connect_parts(w, local, req, finish == UINT_MAX, automatic)) return 0;
    local->finish = finish;
    local->automatic = automatic;
    local->revision = w->revision;
    local->isolated = isolate;
    local->bounds = *area;
    return 1;
}
