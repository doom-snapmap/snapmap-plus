/* Display-only reduction of an indexed world leaf. The cooker has already
 * split vertices at patch and UV boundaries. Work in that original index
 * space so open edges, including cuts between leaves, remain fixed. */

#define LOD_RING 24
typedef struct {
    unsigned short head[65536], next[EX_LEAF * 3];
    byte_t fixed[65536];
} lod_work;

static void lod_delta(const draw *d, unsigned a, unsigned b, float delta[3])
{
    for (int k = 0; k < 3; ++k)
        delta[k] = bef(d->v + a * 48 + k * 4) - bef(d->v + b * 48 + k * 4);
}

static float lod_uv_area(const draw *d, unsigned a, unsigned b, unsigned c)
{
    const byte_t *p = d->v + d->uv;
    float u = bef(p + a * 48), v = bef(p + a * 48 + 4);
    return (bef(p + b * 48) - u) * (bef(p + c * 48 + 4) - v)
         - (bef(p + c * 48) - u) * (bef(p + b * 48 + 4) - v);
}

/* Reject folds, flipped UVs and large changes in texel density. Reusing an
 * existing corner preserves the exact position, UV and normal at that corner. */
static int lod_safe(const draw *d, unsigned from, unsigned to, unsigned a, unsigned b)
{
    float edge[3], before[3], after[3], n[3], m[3];
    lod_delta(d, b, a, edge);
    lod_delta(d, from, a, before);
    lod_delta(d, to, a, after);
    cross(edge, before, n);
    cross(edge, after, m);
    float nn = dot3(n, n), mm = dot3(m, m), nm = dot3(n, m);
    if (!(nm > 0 && nm * nm >= 0.9f * nn * mm && mm >= 0.04f * nn && mm <= 25 * nn)) return 0;
    float uv = lod_uv_area(d, a, b, from), next = lod_uv_area(d, a, b, to);
    if (uv == 0) return next == 0;
    if (!(uv * next > 0)) return 0;
    float change = (next / uv) * (next / uv) * nn;
    return change >= 0.64f * mm && change <= 1.5625f * mm;
}

/* Only a single closed fan is eligible. A missing reverse edge identifies a
 * seam or an open boundary. Ambiguous or very high valence fans stay intact. */
static unsigned lod_target(const draw *d, const scratch *s, const lod_work *work,
                           unsigned from, float limit)
{
    unsigned a[LOD_RING], b[LOD_RING], degree = 0, target = UINT_MAX;
    float best = limit * limit;
    for (unsigned h = work->head[from]; h; h = work->next[h - 1]) {
        unsigned corner = h - 1;
        const unsigned short *tri = s->tri[corner / 3];
        if (degree == LOD_RING) return UINT_MAX;
        unsigned v = tri[(corner + 1) % 3];
        a[degree] = v;
        b[degree++] = tri[(corner + 2) % 3];
        float delta[3];
        lod_delta(d, from, v, delta);
        float cost = dot3(delta, delta);
        if (cost > 0 && cost < best) { target = v; best = cost; }
    }
    if (degree < 4 || target == UINT_MAX) return UINT_MAX;
    unsigned walk = a[0];
    for (unsigned k = 0; k < degree; ++k) {
        unsigned j = k;
        while (j < degree && a[j] != walk) ++j;
        if (j == degree) return UINT_MAX;
        for (unsigned i = j + 1; i < degree; ++i) if (a[i] == walk) return UINT_MAX;
        a[j] = a[k]; a[k] = walk;
        walk = b[j]; b[j] = b[k]; b[k] = walk;
        if (k + 1 < degree && walk == a[0]) return UINT_MAX;
    }
    if (walk != a[0]) return UINT_MAX;

    // A collapse cannot create a second edge to a nonadjacent fan vertex.
    unsigned links = 0;
    for (unsigned h = work->head[target]; h; h = work->next[h - 1]) {
        if (++links > LOD_RING) return UINT_MAX;
        unsigned c = h - 1;
        const unsigned short *tri = s->tri[c / 3];
        for (unsigned i = 0; i < degree; ++i) {
            if (a[i] == target || b[i] == target || a[(i + degree - 1) % degree] == target) continue;
            if (tri[(c + 1) % 3] == a[i] || tri[(c + 2) % 3] == a[i]) return UINT_MAX;
        }
    }
    for (unsigned i = 0; i < degree; ++i) {
        if (a[i] == target || b[i] == target) continue;
        if (!lod_safe(d, from, target, a[i], b[i])) return UINT_MAX;
    }
    return target;
}

static unsigned lod_pass(const draw *d, scratch *s, lod_work *work, unsigned faces, float limit)
{
    memset(work->head, 0, d->nv * sizeof *work->head);
    memset(work->fixed, 0, d->nv);
    for (unsigned i = 0; i < faces * 3; ++i) {
        unsigned v = s->tri[i / 3][i % 3];
        work->next[i] = work->head[v];
        work->head[v] = (unsigned short)(i + 1);
        s->remap[v] = v;
    }

    // Independent collapses keep the fan tests valid for the whole pass.
    for (unsigned i = 0; i < faces * 3; ++i) {
        unsigned from = s->tri[i / 3][i % 3];
        if (work->fixed[from]) continue;
        unsigned to = lod_target(d, s, work, from, limit);
        work->fixed[from] = 1;
        if (to == UINT_MAX) continue;
        s->remap[from] = to;
        for (unsigned h = work->head[from]; h; h = work->next[h - 1]) {
            unsigned c = h - 1;
            work->fixed[s->tri[c / 3][(c + 1) % 3]] = 1;
            work->fixed[s->tri[c / 3][(c + 2) % 3]] = 1;
        }
    }
    unsigned out = 0;
    for (unsigned i = 0; i < faces; ++i) {
        unsigned short *t = s->tri[i];
        unsigned a = s->remap[t[0]], b = s->remap[t[1]], c = s->remap[t[2]];
        if ((a == b || b == c || a == c) && t[0] != t[1] && t[1] != t[2] && t[0] != t[2]) continue;
        s->tri[out][0] = (unsigned short)a;
        s->tri[out][1] = (unsigned short)b;
        s->tri[out][2] = (unsigned short)c;
        s->rows[out++] = s->rows[i];
    }
    return out;
}

// With at most 16 units of displacement on each axis, small details are
// subpixel. Use a common lattice across draws. Keep source UVs and normals
// independent, and retain the largest face if a whole leaf fits one cell.
static float lod_snap(float x)
{
    return floorf(x / 32.0f + 0.5f) * 32.0f;
}

static unsigned lod_overview(const draw *d, scratch *s, unsigned faces)
{
    unsigned out = 0, largest = 0;
    float best = -1;
    for (unsigned i = 0; i < faces; ++i) {
        float p[3][3], n[3];
        unsigned short *t = s->tri[i];
        for (int j = 0; j < 3; ++j) xyz(d->v + t[j]*48, p[j]);
        for (int k = 0; k < 3; ++k) {
            p[1][k] = lod_snap(p[1][k]) - lod_snap(p[0][k]);
            p[2][k] = lod_snap(p[2][k]) - lod_snap(p[0][k]);
        }
        cross(p[1], p[2], n);
        if (!dot3(n, n)) {
            if (!out) {
                lod_delta(d, t[1], t[0], p[1]);
                lod_delta(d, t[2], t[0], p[2]);
                cross(p[1], p[2], n);
                float area = dot3(n, n);
                if (area > best) { best = area; largest = i; }
            }
            continue;
        }
        memcpy(s->tri[out], t, sizeof s->tri[out]);
        s->rows[out++] = s->rows[i];
    }
    if (!out) {
        memcpy(s->tri[0], s->tri[largest], sizeof s->tri[0]);
        s->rows[0] = s->rows[largest];
    }
    return out ? out : 1;
}

static unsigned lod_reduce(const draw *d, scratch *s, lod_work *work, unsigned faces, unsigned level)
{
    static const float limits[EX_LOD_LEVELS] = {0, 1.0f, 4.0f, 16.0f};
    for (unsigned i = 1; i <= level; ++i) faces = lod_pass(d, s, work, faces, nextafterf(limits[i], FLT_MAX));
    return level == 3 ? lod_overview(d, s, faces) : faces;
}
