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

static void record_edge(const world *w, part *a, unsigned face, unsigned side, seam *grid,
                        unsigned mask, const byte_t *p[3], const unsigned key[3])
{
    unsigned j = (side + 1) % 3, x = key[side], y = key[j];
    if (x == y && same_xyz(p[side], p[j])) return;
    unsigned hash = (x + y) * 0x9e3779b1u ^ (x ^ y) * 0x85ebca6bu;
    hash ^= hash >> 16;
    unsigned i = hash & mask;
    for (; grid[i].face; i = (i + 1) & mask) {
        seam *e = grid + i;
        if (e->hash != hash) continue;
        const part *left = a + e->face - 1;
        const byte_t *q[3];
        corners(w->draws + left->src, w->order[left->slot], q);
        const byte_t *u = q[e->side], *v = q[(e->side + 1) % 3];
        if ((same_xyz(p[side], u) && same_xyz(p[j], v)) || (same_xyz(p[side], v) && same_xyz(p[j], u))) {
            /* Three or more incident triangles can join two otherwise independent props. */
            if (!e->other) e->other = face + 1;
            else e->third = e->third ? UINT_MAX : face + 1;
            return;
        }
    }
    grid[i].hash = hash;
    grid[i].face = face + 1;
    grid[i].side = side;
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

static int connect_parts(const world *w, neighborhood *local, const sh_asset_request *req)
{
    part *a = local->parts;
    unsigned buckets = 16;
    while (buckets < 5 * local->used) buckets *= 2;
    seam *grid = (seam *)calloc(buckets, sizeof *grid);
    if (!grid) return 0;
    for (unsigned i = 0; i < local->used; ++i) {
        if (!(i % 2048) && cancelled(req)) { free(grid); return 0; }
        const byte_t *p[3];
        corners(w->draws + a[i].src, w->order[a[i].slot], p);
        unsigned key[] = {vertex_key(p[0]), vertex_key(p[1]), vertex_key(p[2])};
        for (unsigned k = 0; k < 3; ++k) record_edge(w, a, i, k, grid, buckets - 1, p, key);
    }
    for (unsigned i = 0; i < buckets; ++i) {
        seam e = grid[i];
        if (!e.other || e.third || model_contact(w, a + e.face - 1, a + e.other - 1)) continue;
        unsigned x = root(a, e.face - 1), y = root(a, e.other - 1);
        if (x == y) continue;
        if (a[x].size > a[y].size) { unsigned tmp = x; x = y; y = tmp; }
        a[x].parent = y;
        a[y].size += a[x].size;
        merge(&a[y].box, &a[x].box);
    }
    /* A small closing triangle can share an edge with both sides of a seam.
     * Accept it only after the two larger neighbors already agree on ownership. */
    for (unsigned i = 0; i < buckets; ++i) {
        const seam *e = grid + i;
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
    free(grid);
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
static int scan_parts(world *w, const box3 *area, int isolate, const sh_asset_request *req)
{
    neighborhood *local = &w->nearby;
    local->revision = local->used = 0;
    for (unsigned j = 0; j < w->ndraw; ++j) {
        const draw *d = w->draws + j;
        if (!overlap(&d->bounds, area)) continue;
        if (cancelled(req)) return 0;
        const leaf *last = w->leaves + d->leaf + d->leaves - 1;
        for (unsigned b = w->leaves[d->leaf].block; b < last->block + last->blocks; ++b) {
            const ray_block *block = w->blocks + b;
            if (!overlap(&block->bounds, area)) continue;
            for (unsigned i = block->first; i < block->first + block->count; ++i) {
                if (!shown(w, i, isolate)) continue;
                const byte_t *p[3];
                float v[3];
                box3 bounds;
                empty(&bounds);
                corners(d, w->order[i], p);
                for (int k = 0; k < 3; ++k) { xyz(p[k], v); include_point(&bounds, v); }
                if (!overlap(&bounds, area)) continue;
                if (local->used == EX_AIM_MAX) return -1;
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
                row->size = 1; row->first = UINT_MAX; row->box = bounds;
                row->material = material(d, p[0]); row->colors = 0;
            }
        }
    }
    if (!connect_parts(w, local, req)) return 0;
    local->revision = w->revision;
    local->isolated = isolate;
    local->bounds = *area;
    return 1;
}
