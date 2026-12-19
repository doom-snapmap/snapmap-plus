/* Resolve competing claims on a detached detail in the temporary component
 * graph. All tests use the original world positions, regardless of render LOD. */
static float segment_gap2(const float p[3], const float a[3], const float b[3])
{
    float edge[3], delta[3];
    for (int k = 0; k < 3; ++k) { edge[k] = b[k] - a[k]; delta[k] = p[k] - a[k]; }
    float denom = dot3(edge, edge);
    float t = denom > 0 ? fminf(1, fmaxf(0, dot3(delta, edge) / denom)) : 0;
    for (int k = 0; k < 3; ++k) delta[k] -= t * edge[k];
    return dot3(delta, delta);
}
static float face_gap2(const float p[3], const float v[3][3])
{
    float ab[3], ac[3], ap[3], n[3], c[3];
    for (int k = 0; k < 3; ++k) {
        ab[k] = v[1][k] - v[0][k];
        ac[k] = v[2][k] - v[0][k];
        ap[k] = p[k] - v[0][k];
    }
    cross(ab, ac, n);
    float nn = dot3(n, n);
    cross(ap, ac, c);
    float u = dot3(c, n);
    cross(ab, ap, c);
    float t = dot3(c, n);
    if (nn > 0 && u >= 0 && t >= 0 && u + t <= nn) {
        float h = dot3(ap, n);
        return h * h / nn;
    }
    return fminf(segment_gap2(p, v[0], v[1]),
                 fminf(segment_gap2(p, v[1], v[2]), segment_gap2(p, v[2], v[0])));
}

/* Fixed, evenly spaced face samples avoid favoring a tightly tessellated
 * body. Use the median so one point touching another prop cannot decide. */
#define EX_SAMPLES 7
static float part_gap2(const world *w, const part *a, unsigned detail, unsigned body)
{
    float sample[EX_SAMPLES][3], gap[EX_SAMPLES];
    unsigned pos = 0, i = a[detail].first;
    for (unsigned k = 0; k < EX_SAMPLES; ++k) {
        unsigned at = ((2 * k + 1) * a[detail].size) / (2 * EX_SAMPLES);
        while (pos < at) { i = a[i].next; ++pos; }
        const byte_t *p[3];
        corners(&w->draws[a[i].src], w->order[a[i].slot], p);
        xyz(p[k % 3], sample[k]);
        gap[k] = FLT_MAX;
    }
    for (i = a[body].first; i != UINT_MAX; i = a[i].next) {
        const byte_t *p[3];
        float v[3][3];
        corners(&w->draws[a[i].src], w->order[a[i].slot], p);
        for (unsigned k = 0; k < 3; ++k) xyz(p[k], v[k]);
        for (unsigned k = 0; k < EX_SAMPLES; ++k) gap[k] = fminf(gap[k], face_gap2(sample[k], v));
    }
    for (unsigned k = 1; k < EX_SAMPLES; ++k) {
        unsigned j = k;
        float value = gap[k];
        while (j && gap[j - 1] > value) { gap[j] = gap[j - 1]; --j; }
        gap[j] = value;
    }
    return gap[EX_SAMPLES / 2];
}

/* The ray hits architecture before anything behind it. Suppress room-sized
 * spans and broad thin sheets here, never by making them transparent to rays. */
static int structural(const part *a)
{
    const box3 *b = &a->box;
    float major = span(b), minor = major, sum = 0;
    for (int k = 0; k < 3; ++k) {
        float width = b->hi[k] - b->lo[k];
        minor = fminf(minor, width);
        sum += width;
    }
    float middle = sum - major - minor;
    return major > 1024 || (major >= 64 && middle >= 32 && minor <= 0.05f * middle) ||
           (major > 512 && a->size <= 16) || (major > 256 && a->size <= 4);
}
static unsigned shared_finishes(const part *a, const part *b)
{
    unsigned n = 0;
    for (unsigned i = 0; i < a->colors; ++i)
        for (unsigned j = 0; j < b->colors; ++j) n += a->palette[i] == b->palette[j];
    return n;
}

/* Distinct housings and moving parts can interlock without sharing vertices.
 * Require two shared finishes plus interior overlap on every axis. Avoid
 * swallowing another copy of an equally sized, similarly oriented body. */
static int interlocks(const part *a, const part *b)
{
    if (a->colors < 3 || b->colors < 3 || a->size < 24 || b->size < 24 ||
        structural(a) || structural(b) || shared_finishes(a, b) < 2) return 0;
    int twin = 1;
    for (int k = 0; k < 3; ++k) {
        float x = a->box.hi[k] - a->box.lo[k], y = b->box.hi[k] - b->box.lo[k];
        float penetration = fminf(a->box.hi[k], b->box.hi[k]) - fmaxf(a->box.lo[k], b->box.lo[k]);
        if (penetration <= fminf(8, fminf(x, y) * 0.08f)) return 0;
        if (fabsf(x - y) > fmaxf(x, y) * 0.1f) twin = 0;
    }
    return !twin;
}

/* Only loose details can be claimed by a larger matching housing. Two
 * adjacent copies stay separate even when their bounding boxes intersect. */
static int fits(const part *body, const part *detail)
{
    float scale = span(&body->box);
    if (scale > 512 || structural(body) || structural(detail) || detail->colors >= 3) return 0;
    if (detail->size * 2 >= body->size || span(&detail->box) > scale * 0.65f) return 0;
    float padding = fminf(4.0f, scale * 0.04f);
    for (int k = 0; k < 3; ++k) {
        float center = (detail->box.lo[k] + detail->box.hi[k]) * 0.5f;
        if (center < body->box.lo[k] - padding || center > body->box.hi[k] + padding) return 0;
    }
    return shared_finishes(body, detail) != 0;
}

/* Bounds nominate candidates. A loose part can belong to only one body.
 * Unclear ties and crowded neighborhoods leave the part available to Add. */
static unsigned part_owner(const world *w, const part *a, const unsigned *roots, unsigned count,
                           unsigned detail, unsigned *remaining, int *uncertain)
{
    unsigned choices[8], n = 0;
    if (count > *remaining) { *uncertain = 1; return detail; }
    *remaining -= count;
    for (unsigned k = 0; k < count; ++k) {
        unsigned i = roots[k];
        if (i == detail || !fits(a + i, a + detail)) continue;
        if (n == 8) { *uncertain = 1; return detail; }
        choices[n++] = i;
    }
    if (!n) return detail;
    if (n == 1) return choices[0];
    float best = FLT_MAX, second = FLT_MAX;
    unsigned owner = detail;
    for (unsigned k = 0; k < n; ++k) {
        unsigned i = choices[k], cost = a[i].size * EX_SAMPLES;
        if (cost > *remaining) { *uncertain = 1; return detail; }
        *remaining -= cost;
        float gap = part_gap2(w, a, detail, i);
        if (gap < best) { second = best; best = gap; owner = i; }
        else if (gap < second) second = gap;
    }
    if (best * 4 + 0.01f >= second) { *uncertain = 1; return detail; }
    return owner;
}
static unsigned assign_parts(const world *w, neighborhood *local, unsigned seed, int *uncertain)
{
    part *a = local->parts;
    unsigned *roots = local->roots, count = local->count, remaining = 250000;
    unsigned body = part_owner(w, a, roots, count, seed, &remaining, uncertain);
    for (unsigned k = 0; k < count; ++k) a[roots[k]].owner = roots[k];
    a[seed].owner = body;
    unsigned queue[64] = {body}, end = 1;
    for (unsigned pos = 0; pos < end; ++pos) {
        unsigned owner = queue[pos];
        if (remaining < count) { *uncertain = 1; break; }
        remaining -= count;
        for (unsigned k = 0; k < count; ++k) {
            unsigned i = roots[k];
            if (a[i].owner == body) continue;
            if (interlocks(a + owner, a + i)) {
                if (end == _countof(queue)) { *uncertain = 1; continue; }
                a[i].owner = body;
                queue[end++] = i;
            } else if (fits(a + owner, a + i) &&
                       part_owner(w, a, roots, count, i, &remaining, uncertain) == owner) {
                a[i].owner = body;
            }
        }
    }
    return body;
}
