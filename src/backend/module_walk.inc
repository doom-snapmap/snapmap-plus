#include "aas_edit.h"
/* Clockwise convex supports. Keep a separate overhanging approach at each
 * aperture: the native join identifies it by bounds and inward walks. */
typedef struct {
    float v[4][3], b[6], normal[3];
    int n, door, group;
} walk_cell;
static void walk_bounds(walk_cell *c)
{
    for (int j = 0; j < 3; j++)
        c->b[j] = c->b[j + 3] = c->v[0][j];
    for (int i = 1; i < c->n; i++)
        for (int j = 0; j < 3; j++) {
            c->b[j] = fminf(c->b[j], c->v[i][j]);
            c->b[j + 3] = fmaxf(c->b[j + 3], c->v[i][j]);
        }
}
static void walk_rect(walk_cell *c, const float *b)
{
    c->n = 4;
    c->normal[2] = 1;
    for (int j = 0; j < 4; j++) {
        c->v[j][0] = b[j >= 2 ? 3 : 0];
        c->v[j][1] = b[j == 1 || j == 2 ? 4 : 1];
        c->v[j][2] = b[2];
    }
    walk_bounds(c);
}
static int walk_header(buffer *out, int width)
{
    static const float settings[] = {0, 0,    -1, 1066, 18,   0,  0, 0,  .7f, 80, 260, 150, 50, 0,
                                     0, 1024, 32, 64,   1024, 64, 8, 64, 32,  80, 0,   8,   256};
    octet *p = space(out, 394);
    if (!p)
        return 0;
    memcpy(p, "2SAA\003\035", 6);
    w32(p + 30, 1);
    for (int i = 0; i < 3; i++) {
        w32(p + 34 + i * 68, 64);
        snprintf((char *)p + 38 + i * 68, 64, i == 0 ? "aas_monster%d" : i == 1 ? "aas" : "aas%d", width);
    }
    p += 238;
    for (int i = 0; i < 2; i++) {
        wf(p + 4 * i, -width * .5f);
        wf(p + 12 + 4 * i, width * .5f);
    }
    wf(p + 20, width == 48 ? 96.f : 180.f);
    for (int i = 0; i < 27; i++)
        wf(p + 32 + 4 * i, settings[i]);
    for (int i = 35; i < 39; i++)
        w32(p + 4 * i, i == 38 ? 200 : 100);
    return 1;
}
static int walk_node(buffer *a, float *plane, int front, int back)
{
    int id = (int)a[6].len / 16;
    octet *p = space(&a[6], 16), *q = space(&a[0], 16);
    if (!p || !q)
        return 0;
    for (int j = 0; j < 4; j++)
        wf(q + 4 * j, plane[j]);
    w32(p, id - 1);
    w32(p + 4, plane[2] != 0);
    w32(p + 8, front);
    w32(p + 12, back);
    return id;
}
static float walk_edge(const float *v, const float *w, float *plane)
{
    float x = w[0] - v[0], y = w[1] - v[1], len = hypotf(x, y);
    if (len > 0) {
        plane[0] = y / len;
        plane[1] = -x / len;
        plane[2] = 0;
        plane[3] = -dot3(v, plane);
    }
    return len;
}
static int walk_tree(buffer *a, walk_cell *cells, int *idx, int n, int depth)
{
    if (depth > 117 || n <= 0)
        return 0;
    int pivot = -1, best = n;
    float cut[4] = {0};
    /* Prefer a balanced, non-cutting separator. */
    for (int axis = 0; axis < 3; axis++)
        for (int j = 0; j < n; j++) {
            float d = cells[idx[j]].b[axis];
            int left = 0, right = 0;
            for (int k = 0; k < n; k++) {
                const float *b = cells[idx[k]].b;
                if (b[axis] >= d)
                    right++;
                else if (b[axis + 3] <= d)
                    left++;
                else
                    break;
            }
            if (left + right == n && left && right && abs(left - right) < best) {
                pivot = axis;
                best = abs(left - right);
                memset(cut, 0, sizeof cut);
                cut[axis] = 1;
                cut[3] = -d;
            }
        }
    if (pivot >= 0) {
        int split = 0;
        for (int j = 0; j < n; j++)
            if (cells[idx[j]].b[pivot] >= -cut[3]) {
                int tmp = idx[j];
                idx[j] = idx[split];
                idx[split++] = tmp;
            }
        int id = walk_node(a, cut, 0, 0);
        int f = walk_tree(a, cells, idx, split, depth + 1), b = walk_tree(a, cells, idx + split, n - split, depth + 1);
        if (!id || !f || !b)
            return 0;
        w32(a[6].data + 16 * id + 8, f);
        w32(a[6].data + 16 * id + 12, b);
        return id;
    }
    int root = (int)a[6].len / 16;
    for (int j = 0; j < n; j++) {
        walk_cell *c = cells + idx[j];
        int end = (int)a[6].len / 16 + c->n + 2;
        if (depth + c->n + 2 > 125)
            return 0;
        for (int k = 0; k < c->n + 2; k++) {
            float plane[4] = {0};
            if (k < c->n) {
                if (!walk_edge(c->v[k], c->v[(k + 1) % c->n], plane))
                    return 0;
            } else if (k == c->n) {
                memcpy(plane, c->normal, 12);
                plane[3] = 9.6f - dot3(plane, c->v[0]);
            } else {
                plane[2] = -1;
                plane[3] = c->b[5] + 256;
            }
            if (!walk_node(a, plane, k == c->n + 1 ? -idx[j] - 1 : (int)a[6].len / 16 + 1, j + 1 < n ? end : 0))
                return 0;
        }
        depth += c->n + 2;
    }
    return root;
}
static int walk_reach(buffer *a, int from, int to, const float *pt, const float *inward)
{
    int id = (int)a[4].len / 40;
    octet *p = space(&a[4], 40);
    if (!p)
        return 0;
    octet *head = a[5].data + 44 * from + 20, *rev = a[5].data + 44 * to + 24;
    w32(p, 32);
    w16(p + 4, 5);
    w16(p + 6, from);
    w16(p + 8, to);
    for (int k = 0; k < 3; k++) {
        if (fabsf(pt[k]) > 32766)
            return 0;
        w16(p + 12 + 2 * k, (int)(pt[k] + inward[k]));
        w16(p + 18 + 2 * k, (int)(pt[k] - inward[k]));
    }
    w32(p + 32, u32(head));
    w32(p + 36, u32(rev));
    w32(head, id);
    w32(rev, id);
    return 1;
}
static int walk_link(buffer *a, walk_cell *c, int i, int j)
{
    for (int k = 0; k < c[i].n; k++) {
        float *p = c[i].v[k], *q = c[i].v[(k + 1) % c[i].n], plane[4] = {0};
        float len = walk_edge(p, q, plane);
        if (len < 2)
            continue;
        for (int l = 0; l < c[j].n; l++) {
            float *v = c[j].v[l], *w = c[j].v[(l + 1) % c[j].n], other[4] = {0};
            if (!walk_edge(v, w, other) || dot3(plane, other) > -.9999f || fabsf(plane[3] + other[3]) > .01f)
                continue;
            float start = fmaxf(0, ((w[0] - p[0]) * (q[0] - p[0]) + (w[1] - p[1]) * (q[1] - p[1])) / len);
            float stop = fminf(len, ((v[0] - p[0]) * (q[0] - p[0]) + (v[1] - p[1]) * (q[1] - p[1])) / len);
            if (stop - start < 2 || fabsf(p[2] - w[2]) > 18 || fabsf(q[2] - v[2]) > 18)
                continue;
            int steps = (int)ceilf((stop - start - 10) / 576);
            for (int m = -1; m <= steps; m++) {
                if (m >= 0 && (steps <= 0 || 2 * m == steps))
                    continue;
                float t = (m < 0 ? (stop + start) / 2 : start + 5 + (stop - start - 10) * m / steps) / len;
                float pt[3], back[3];
                for (int b = 0; b < 3; b++) {
                    pt[b] = p[b] + (q[b] - p[b]) * t;
                    back[b] = -plane[b];
                }
                if (!walk_reach(a, i + 1, j + 1, pt, plane) || !walk_reach(a, j + 1, i + 1, pt, back))
                    return -1;
            }
            return 1;
        }
    }
    return 0;
}
static int walk_pack(buffer *out, walk_cell *cells, int n, int width)
{
    buffer a[22] = {0};
    int ok = 0, *ids = calloc(n, sizeof(int));
    if (!ids || !walk_header(out, width))
        goto done;
    for (int i = 0; i < 22; i++)
        if (i == 2 || i == 5 || i == 6 || i == 7 || i == 9 || i == 15 || i == 18 || i == 19 || i == 21)
            if (!space(&a[i], SH_AAS_LUMP_DEFS[i].record))
                goto done;
    w16(a[7].data + 10, -1);
    memset(a[5].data + 20, 255, 8);
    for (int i = 0; i < 6; i++)
        w16(a[21].data + 2 * i, i < 3 ? 1 : -1);
    w16(a[15].data + 30, -1);
    w32(a[15].data + 48, 0x3fff);
    for (int i = 0; i < n; i++) {
        walk_cell *c = cells + i;
        ids[i] = i;
        c->group = i + 1;
        octet *row = space(&a[5], 44), *bounds = space(&a[21], 12);
        if (!row || !bounds || !bounds16(bounds, c->b))
            goto done;
        w32(row, 8);
        w16(row + 4, 10);
        w16(row + 6, c->n);
        w32(row + 8, (unsigned)a[3].len / 4);
        memset(row + 20, 255, 8);
        for (int k = 0; k < c->n; k++) {
            int edge = (int)a[2].len / 12;
            for (int j = 1; j < edge; j++) {
                octet *e = a[2].data + 12 * j;
                int equal = 1;
                for (int l = 0; l < 2; l++)
                    for (int b = 0; b < 3; b++)
                        if (real32(a[1].data + 12 * u32(e + 4 * l) + 4 * b) != c->v[(k + 1 - l) % c->n][b])
                            equal = 0;
                if (equal) {
                    w32(e + 8, 0xc00);
                    edge = -j;
                    break;
                }
            }
            if (edge > 0) {
                octet *e = space(&a[2], 12);
                if (!e)
                    goto done;
                for (int l = 0; l < 2; l++) {
                    int id = (int)a[1].len / 12;
                    const float *v = c->v[(k + l) % c->n];
                    for (int j = 0; j < id; j++) {
                        const octet *pt = a[1].data + 12 * j;
                        if (real32(pt) == v[0] && real32(pt + 4) == v[1] && real32(pt + 8) == v[2]) {
                            id = j;
                            break;
                        }
                    }
                    if (id == (int)a[1].len / 12) {
                        octet *pt = space(&a[1], 12);
                        if (!pt)
                            goto done;
                        for (int b = 0; b < 3; b++)
                            wf(pt + 4 * b, v[b]);
                    }
                    w32(e + l * 4, id);
                }
                w32(e + 8, c->door == k + 1 ? 0xc02 : 0xc01);
            }
            add32(&a[3], edge);
        }
    }
    for (int i = 0; i < n; i++)
        for (int j = 0; j < i; j++) {
            int linked = walk_link(a, cells, i, j);
            if (linked < 0)
                goto done;
            if (linked) {
                int group = cells[i].group;
                for (int k = 0; k < n; k++)
                    if (cells[k].group == group)
                        cells[k].group = cells[j].group;
            }
        }
    int clusters = 0;
    for (int i = 0; i < n; i++)
        if (cells[i].group == i + 1) {
            int ordinal = 0;
            clusters++;
            for (int j = 0; j < n; j++)
                if (cells[j].group == i + 1) {
                    octet *p = a[5].data + 44 * (j + 1);
                    w16(p + 12, clusters);
                    w16(p + 14, ordinal++);
                    if (cells[j].door && (int)u32(p + 20) < 0)
                        goto done;
                }
            add32(&a[9], ordinal);
            add32(&a[9], ordinal);
            add32(&a[9], 0);
            add32(&a[9], 0);
        }
    /* Literal rows include the zero area position. */
    for (int i = 0; i <= n; i++) {
        w32(a[5].data + 44 * i + 16, (unsigned)a[10].len);
        for (int j = 0; j <= n; j += 7) {
            octet *v = space(&a[10], 1);
            if (!v)
                goto done;
            for (int k = 0; k < 7 && j + k <= n; k++)
                if (i && j + k)
                    *v |= 1 << k;
        }
    }
    if (walk_tree(a, cells, ids, n, 0) != 1)
        goto done;
    octet *tree = space(&a[20], 24);
    if (!tree)
        goto done;
    wf(tree + 8, 1);
    w32(tree + 12, 1);
    w32(tree + 16, 1);
    w32(tree + 20, n + 1);
    for (int i = 0; i < 22; i++) {
        if (a[i].failed)
            goto done;
        add32(out, (unsigned)a[i].len / SH_AAS_LUMP_DEFS[i].record);
        append(out, a[i].data, a[i].len);
    }
    ok = !out->failed && out->len <= 16 * 1024 * 1024;
done:
    free(ids);
    for (int i = 0; i < 22; i++)
        free(a[i].data);
    return ok;
}
/* Two up-facing triangles are a rectangle only if the shared diagonal
 * joins opposite corners. Equal bounding boxes alone can hide a hole. */
static int walk_pair(const triangle *t, const float *b)
{
    unsigned corners[2] = {0};
    float normal[3];
    for (int j = 0; j < 2; j++) {
        if (!tri_normal(t + j, normal) || normal[2] != 1)
            return 0;
        for (int i = 0; i < 3; i++) {
            const float *p = t[j].p[i];
            if ((p[0] != b[0] && p[0] != b[3]) || (p[1] != b[1] && p[1] != b[4]) || p[2] != b[2])
                return 0;
            corners[j] |= 1u << ((p[0] == b[3]) + 2 * (p[1] == b[4]));
        }
    }
    unsigned both = corners[0] & corners[1];
    return (corners[0] | corners[1]) == 15 && (both == 6 || both == 9);
}
static int walk_neighbor(const walk_cell *raw, int n, int idx, const float *p, const float *q)
{
    for (int i = 0; i < n; i++) {
        if (i == idx)
            continue;
        for (int j = 0; j < raw[i].n; j++) {
            const float *a = raw[i].v[j], *b = raw[i].v[(j + 1) % raw[i].n];
            if (p[0] == b[0] && p[1] == b[1] && q[0] == a[0] && q[1] == a[1] && fabsf(p[2] - b[2]) <= 18 &&
                fabsf(q[2] - a[2]) <= 18)
                return 1;
        }
    }
    return 0;
}
/* Inset each exposed edge by the support function of the agent's XY
 * box. Leave seams between walkable faces intact, including ramps. */
static int walk_inset(walk_cell *c, const walk_cell *raw, int n, int idx, float r, const box *doors, int num)
{
    float planes[4][4] = {{0}};
    const walk_cell *src = raw + idx;
    *c = *src;
    for (int j = 0; j < c->n; j++) {
        const float *p = src->v[j], *q = src->v[(j + 1) % c->n];
        float *v = planes[j];
        if (!walk_edge(p, q, v))
            return 0;
        if (walk_neighbor(raw, n, idx, p, q))
            continue;
        v[3] -= r * (fabsf(v[0]) + fabsf(v[1]));
        for (int i = 0; i < num; i++) {
            int d = doors[i].dir, k = d % 2;
            if (d < 0 || d > 3)
                return 0;
            if (p[k] == q[k] && p[k] == doors[i].b[k] && p[2] == doors[i].b[2] && v[k] == (d < 2 ? -1 : 1)) {
                v[3] -= 32;
                break;
            }
        }
    }
    for (int j = 0; j < c->n; j++) {
        const float *a = planes[(j + c->n - 1) % c->n], *b = planes[j], *o = src->v[0];
        float det = a[0] * b[1] - a[1] * b[0], *p = c->v[j];
        if (fabsf(det) < 1e-6f)
            return 0;
        p[0] = (a[1] * b[3] - a[3] * b[1]) / det;
        p[1] = (a[3] * b[0] - a[0] * b[3]) / det;
        p[2] = o[2] - ((p[0] - o[0]) * c->normal[0] + (p[1] - o[1]) * c->normal[1]) / c->normal[2];
        for (int i = 0; i < c->n; i++)
            if (!(dot3(p, planes[i]) + planes[i][3] >= -.01f))
                return 0;
    }
    walk_bounds(c);
    return c->b[3] > c->b[0] && c->b[4] > c->b[1];
}
static int walk_headroom(const walk_cell *c, const triangle *t, size_t count, float height)
{
    float point[3] = {0};
    for (int j = 0; j < c->n; j++)
        for (int k = 0; k < 3; k++)
            point[k] += c->v[j][k] / c->n;
    for (size_t i = 0; i < count; i++) {
        float normal[3];
        if (!tri_normal(t + i, normal) || fabsf(normal[2]) < .001f)
            continue;
        float above = (dot3(normal, t[i].p[0]) - dot3(normal, point)) / normal[2];
        if (above <= .01f || above >= height)
            continue;
        int inside = 1;
        for (int j = 0; j < 3; j++) {
            const float *a = t[i].p[j], *b = t[i].p[(j + 1) % 3];
            if (((b[0] - a[0]) * (point[1] - a[1]) - (b[1] - a[1]) * (point[0] - a[0])) * normal[2] < 0)
                inside = 0;
        }
        if (inside)
            return 0;
    }
    return 1;
}
int sh_module_aas(buffer *out, const triangle *t, size_t count, const box *doors, int num, int width)
{
    int n = 0, ok = 0, supports = 0;
    float radius = width * .5f;
    if (!t || !count || (num && !doors) || (width != 48 && width != 96 && width != 128) || num < 0 || num >= 65535 ||
        count > INT_MAX)
        return 0;
    walk_cell *cells = calloc(count + num + 1, sizeof *cells), *raw = calloc(count, sizeof *raw);
    if (!cells || !raw)
        goto done;
    for (size_t i = 0; i < count; i++) {
        float normal[3], b[6];
        if (!tri_normal(t + i, normal) || normal[2] < .7f)
            continue;
        tri_bounds(t + i, 1, b);
        if (supports >= 65534 - num)
            goto done;
        walk_cell *c = raw + supports;
        if (i + 1 < count && walk_pair(t + i, b)) {
            i++;
            walk_rect(c, b);
        } else {
            c->n = 3;
            memcpy(c->normal, normal, 12);
            for (int k = 0; k < 3; k++)
                memcpy(c->v[k], t[i].p[2 - k], 12);
            walk_bounds(c);
        }
        supports++;
    }
    for (int i = 0; i < supports; i++)
        if (walk_inset(cells + n, raw, supports, i, radius, doors, num) &&
            walk_headroom(cells + n, t, count, width == 48 ? 96.f : 180.f))
            n++;
    for (int i = 0; i < num; i++) {
        float b[6];
        memcpy(b, doors[i].b, 24);
        int d = doors[i].dir, axis = d % 2, k = 1 - axis;
        if (d < 0 || d > 3 || b[5] - b[2] < (width == 48 ? 96 : 180))
            goto done;
        float trim = radius + (b[k + 3] - b[k] == 512 ? 64 : 0);
        b[k] += trim;
        b[k + 3] -= trim;
        if (b[k] >= b[k + 3])
            goto done;
        b[axis] -= radius + (d < 2 ? 32 : 0);
        b[axis + 3] += radius + (d >= 2 ? 32 : 0);
        b[5] = b[2];
        walk_rect(cells + n, b);
        cells[n++].door = (int[]){3, 2, 1, 4}[d];
    }
    if (n)
        ok = walk_pack(out, cells, n, width);
done:
    free(raw);
    free(cells);
    return ok;
}
