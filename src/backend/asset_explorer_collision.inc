/* Static collision uses the same transformed positions as the extracted
 * model. BCM8 polygons are outward wound, opposite the renderer's indices. */
typedef struct xc_point { float v[3]; } xc_point;
typedef struct xc_tri { xc_point p[3]; } xc_tri;
typedef struct xc_face { unsigned v[3]; double n[3], d; } xc_face;
typedef struct xc_edge { unsigned a, b; } xc_edge;

static double xc_plane(xc_face *f, const xc_point *p, unsigned a, unsigned b, unsigned c)
{
    double u[3], v[3], length = 0;
    f->v[0] = a; f->v[1] = b; f->v[2] = c;
    for (int k = 0; k < 3; ++k) {
        u[k] = (double)p[b].v[k] - p[a].v[k];
        v[k] = (double)p[c].v[k] - p[a].v[k];
    }
    for (int k = 0; k < 3; ++k) {
        int i = (k + 1) % 3, j = (k + 2) % 3;
        f->n[k] = u[i]*v[j] - u[j]*v[i];
        length += f->n[k]*f->n[k];
    }
    length = sqrt(length);
    f->d = 0;
    for (int k = 0; length && k < 3; ++k) {
        f->n[k] /= length;
        f->d += f->n[k] * p[a].v[k];
    }
    return length;
}

static double xc_height(const xc_face *f, xc_point p)
{
    return f->n[0]*p.v[0] + f->n[1]*p.v[1] + f->n[2]*p.v[2] - f->d;
}

static int xc_compare(const void *l, const void *r)
{
    const xc_edge *a = l, *b = r;
    unsigned i = min(a->a, a->b), j = min(b->a, b->b);
    if (i == j) { i = max(a->a, a->b); j = max(b->a, b->b); }
    return (i > j) - (i < j);
}

/* Incremental convex hull. Each new point replaces the faces visible from
 * it with the fan on their boundary. On a plane, remove the temporary apex
 * and retain just the flat convex polygon. */
static xc_tri *xc_hull(const xo_mesh *m, unsigned *count)
{
    xc_point *p = malloc(((size_t)m->nv + 1) * sizeof *p);
    xc_face *faces = NULL, f = {0};
    xc_edge *edges = NULL;
    xc_tri *out = NULL;
    unsigned n = 0, nf = 2, cap = 0, a = 0, b = 0, c = 0, apex = 0;
    double longest = 0, area = 0, height = 0;
    if (!p) goto done;
    for (const xo_draw *d = m->first; d; d = d->next)
        for (unsigned i = 0; i < d->nv; ++i, ++n)
            for (int k = 0; k < 3; ++k) p[n].v[k] = xo_float(d->verts[i].data + 4*k);
    for (int k = 0; k < 3; ++k) {
        unsigned lo = 0, hi = 0;
        for (unsigned i = 1; i < n; ++i) {
            if (p[i].v[k] < p[lo].v[k]) lo = i;
            if (p[i].v[k] > p[hi].v[k]) hi = i;
        }
        double w = (double)p[hi].v[k] - p[lo].v[k];
        if (w > longest) { a = lo; b = hi; longest = w; }
    }
    for (unsigned i = 0; i < n; ++i) {
        double size = xc_plane(&f, p, a, b, i);
        if (size > area) { c = i; area = size; }
    }
    if (!area) goto done;
    xc_plane(&f, p, a, b, c);
    for (unsigned i = 0; i < n; ++i) {
        double h = fabs(xc_height(&f, p[i]));
        if (h > height) { apex = i; height = h; }
    }
    double tolerance = longest * 1.e-9;
    if (height <= tolerance) {
        apex = n;
        for (int k = 0; k < 3; ++k) p[n].v[k] = (float)(p[a].v[k] + longest*f.n[k]);
    }
    for (unsigned pass = 0; pass <= n; ++pass) {
        if (!(pass & 255) && xo_cancelled(m)) goto done;
        unsigned i = pass ? pass - 1 : apex;
        if (nf > cap / 4) {
            cap = nf * 8;
            xc_face *next = realloc(faces, cap * sizeof *faces);
            if (!next) goto done;
            faces = next;
            free(edges);
            edges = malloc(cap * sizeof *edges);
            if (!edges) goto done;
        }
        if (!pass) {
            faces[0] = f;
            xc_plane(faces + 1, p, c, b, a);
        }
        unsigned ne = 0, keep = 0;
        for (unsigned j = 0; j < nf; ++j) {
            if (xc_height(faces + j, p[i]) <= tolerance) {
                if (keep != j) faces[keep] = faces[j];
                ++keep;
            } else for (int k = 0; k < 3; ++k) {
                edges[ne].a = faces[j].v[k];
                edges[ne++].b = faces[j].v[(k+1)%3];
            }
        }
        if (!ne) continue;
        nf = keep;
        qsort(edges, ne, sizeof *edges, xc_compare);
        for (unsigned j = 0; j < ne; ++j) {
            if (j+1 < ne && !xc_compare(edges+j, edges+j+1)) { ++j; continue; }
            if (xc_plane(faces+nf, p, edges[j].a, edges[j].b, i)) ++nf;
        }
    }
    out = malloc(nf * sizeof *out);
    *count = 0;
    for (unsigned i = 0; out && i < nf; ++i) {
        const unsigned *v = faces[i].v;
        if (v[0] == n || v[1] == n || v[2] == n) continue;
        for (int k = 0; k < 3; ++k) out[*count].p[k] = p[v[k]];
        ++*count;
    }
done:
    free(faces); free(edges); free(p);
    return out;
}

static void xc_word(unsigned char *p, unsigned v)
{
    uint16_t x = _byteswap_ushort((uint16_t)v);
    memcpy(p, &x, 2);
}

static void xc_long(unsigned char *p, unsigned v)
{
    uint32_t x = _byteswap_ulong(v);
    memcpy(p, &x, 4);
}

static void xc_bounds(unsigned char *p, const xo_bounds *bounds)
{
    for (int k = 0; k < 3; ++k) {
        xo_put_float(p + 4*k, bounds->lo[k]);
        xo_put_float(p + 12 + 4*k, bounds->hi[k]);
    }
}

typedef struct xc_tree {
    sh_text_buf nodes, leaves;
    const xo_mesh *mesh;
    unsigned areas;
} xc_tree;

/* BCM8 queries keep visited bits for vertices, edges, polygons and
 * brushes in one fixed scratch block. Each table rounds up to a byte,
 * then the complete block rounds up to 16. Budget by encoded topology,
 * independently of how many source triangles the author selected. */
static int xc_fits(unsigned faces)
{
    size_t points = 3ull * faces;
    size_t bytes = 2 * ((points + 7) / 8) + ((faces + 7ull) / 8);
    return ((bytes + 15) & ~(size_t)15) <= 0x3a0 && points <= 0x4000;
}

/* Each polygon names three consecutive references. Independent vertices
 * preserve the exact seams and winding of open and non-manifold meshes. */
static int xc_area(xc_tree *tree, const xc_tri *t, unsigned n, const xo_bounds *bounds)
{
    if (!xc_fits(n)) return 0;
    unsigned counts[] = {1, n, 1, n, 3*n+4, 3*n, 3*n, 0, 0};
    const unsigned stride[] = {16,2,16,16,2,4,16,16,16};
    unsigned off[9], bytes = 112;
    for (int k = 0; k < 9; ++k) {
        off[k] = (bytes + stride[k]-1) & ~(stride[k]-1);
        bytes = off[k] + counts[k]*stride[k];
    }
    unsigned char *header = calloc(32 + bytes, 1);
    if (!header) return 0;
    unsigned char *p = header + 32;
    xc_long(header, bytes); xc_long(header + 4, 32); xc_bounds(header + 8, bounds);
    xc_long(p, bytes); xc_long(p + 4, bytes); xc_bounds(p + 8, bounds);
    for (int k = 0; k < 9; ++k) {
        xc_long(p + 36 + 8*k, counts[k]);
        xc_long(p + 40 + 8*k, off[k]);
    }
    xc_long(p + 108, 1);
    xc_word(p + off[0], 0xffff);
    xc_word(p + off[0] + 12, n);
    xc_long(p + off[2], 1);
    xc_long(p + off[2] + 12, 0xffffff00);
    for (unsigned i = 0; i < n; ++i) {
        xo_bounds box;
        unsigned char *poly = p + off[3] + i*16;
        xc_word(p + off[1] + i*2, i);
        for (unsigned k = 0; k < 3; ++k) {
            unsigned j = 3*i+k;
            xo_bound(&box, t[i].p[k].v, !k);
            xc_word(p + off[4] + j*2, j);
            xc_word(p + off[5] + j*4, j);
            xc_word(p + off[5] + j*4 + 2, 3*i+(k+1)%3);
            for (int l = 0; l < 3; ++l) xo_put_float(p + off[6] + j*16 + l*4, t[i].p[k].v[l]);
        }
        for (unsigned k = 0; k < 6; ++k) {
            double v = k < 3 ? floor(box.lo[k]) : ceil(box.hi[k-3]);
            xc_word(poly + 2*k, (unsigned)(int)fmax(-32768., fmin(32767., v)));
        }
        poly[13] = 3;
        xc_word(poly + 14, i*3);
    }
    sh_text_append(&tree->leaves, (const char *)header, bytes + 32);
    free(header);
    return !tree->leaves.oom;
}

/* Split large models at a
 * spatial plane, clipping crossing faces into the corresponding areas. */
static int xc_split(xc_tree *tree, const xc_tri *t, unsigned n, unsigned *index)
{
    xo_bounds box;
    if (!n || xo_cancelled(tree->mesh)) return 0;
    for (unsigned i = 0; i < n; ++i)
        for (int j = 0; j < 3; ++j) xo_bound(&box, t[i].p[j].v, !i && !j);
    if (xc_fits(n)) {
        *index = ~(tree->areas++);
        return xc_area(tree, t, n, &box);
    }
    int axis = 0;
    for (int k = 1; k < 3; ++k)
        if (box.hi[k]-box.lo[k] > box.hi[axis]-box.lo[axis]) axis = k;
    float plane = 0.5f * (box.lo[axis]+box.hi[axis]);
    if (plane <= box.lo[axis] || plane >= box.hi[axis]) return 0;
    unsigned char node[16] = {0};
    xc_long(node, axis);
    xo_put_float(node+4, plane);
    size_t pos = tree->nodes.n;
    *index = (unsigned)(pos/16);
    sh_text_append(&tree->nodes, (const char *)node, 16);
    if (tree->nodes.oom) return 0;
    for (int side = 0; side < 2; ++side) {
        unsigned used = 0, id;
        xc_tri *piece = malloc(2ull * n * sizeof *piece);
        if (!piece) return 0;
        for (unsigned i = 0; i < n; ++i) {
            xc_point poly[4];
            int len = 0, coplanar = 1;
            for (int j = 0; j < 3; ++j) {
                xc_point a = t[i].p[j], b = t[i].p[(j+1)%3];
                double x = (double)a.v[axis]-plane, y = (double)b.v[axis]-plane;
                if (x != 0) coplanar = 0;
                if (side ? x <= 0 : x >= 0) poly[len++] = a;
                if (x*y < 0) {
                    for (int k = 0; k < 3; ++k) poly[len].v[k] = (float)((x*b.v[k]-y*a.v[k])/(x-y));
                    poly[len++].v[axis] = plane;
                }
            }
            if (coplanar && side) continue;
            for (int k = 2; k < len; ++k) {
                piece[used].p[0] = poly[0]; piece[used].p[1] = poly[k-1]; piece[used++].p[2] = poly[k];
            }
        }
        int ok = xc_split(tree, piece, used, &id);
        free(piece);
        if (!ok) return 0;
        xc_long((unsigned char *)tree->nodes.p + pos + 8 + 4*side, id);
    }
    return 1;
}

static int xc_tri_compare(const void *a, const void *b)
{
    return memcmp(a, b, sizeof(xc_tri));
}

static int xo_collision(const xo_mesh *m, sh_text_buf *out)
{
    unsigned n = 0, root;
    xc_tri *t = NULL;
    if (!strcmp(m->collision, "hull")) t = xc_hull(m, &n);
    else {
        t = malloc((m->ni/3) * sizeof *t);
        if (!t) return 0;
        for (const xo_draw *d = m->first; d; d = d->next) {
            if (xo_cancelled(m)) { free(t); return 0; }
            for (unsigned i = 0; i < d->ni; i += 3) {
                xc_face f;
                for (int k = 0; k < 3; ++k) {
                    const unsigned char *v = d->verts[d->indices[i+(3-k)%3]].data;
                    for (int l = 0; l < 3; ++l) t[n].p[k].v[l] = xo_float(v+4*l);
                }
                if (!xc_plane(&f, t[n].p, 0, 1, 2)) continue;
                // Rotate, preserving winding, so repeated draws have the
                // same collision key even across a UV or material seam.
                xc_tri tri = t[n];
                int start = 0;
                for (int j = 1; j < 3; ++j)
                    if (memcmp(&tri.p[j], &tri.p[start], sizeof(xc_point)) < 0) start = j;
                for (int j = 0; j < 3; ++j) t[n].p[j] = tri.p[(start+j)%3];
                ++n;
            }
        }
    }
    if (t && !xc_fits(n)) {
        qsort(t, n, sizeof *t, xc_tri_compare);
        unsigned unique = 0;
        for (unsigned i = 0; i < n; ++i)
            if (!unique || xc_tri_compare(&t[i], &t[unique-1])) t[unique++] = t[i];
        n = unique;
    }
    xc_tree tree = {0};
    tree.mesh = m;
    int ok = t && xc_split(&tree, t, n, &root);
    free(t);
    if (ok) {
        unsigned char header[57] = "BCM8";
        for (int k = 0; k < 3; ++k) xo_put_float(header + 12 + 4*k, 1);
        xc_bounds(header + 25, &m->bounds);
        xc_long(header + 49, 1);
        sh_text_append(out, (const char *)header, sizeof header);
        xo_u32(out, (unsigned)(tree.nodes.n / 16));
        if (tree.nodes.n) sh_text_append(out, tree.nodes.p, tree.nodes.n);
        xo_u32(out, tree.areas);
        sh_text_append(out, tree.leaves.p, tree.leaves.n);
        sh_text_append(out, "BCM8", 4);
    }
    free(tree.nodes.p);
    free(tree.leaves.p);
    return ok && !out->oom;
}
