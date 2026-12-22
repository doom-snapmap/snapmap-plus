static const unsigned bcm_stride[] = {16, 2, 16, 16, 2, 4, 16, 16, 16};
static int bcm_fits(unsigned polys, unsigned edges, unsigned vertices, unsigned brushes)
{
    return edges <= 0x4000 &&
           ((polys + 7) / 8 + (edges + 7) / 8 + (vertices + 7) / 8 + (brushes + 7) / 8 + 15u & ~15u) <= 0x3a0;
}
int sh_module_collision_valid(const octet *p, size_t len, unsigned mask)
{
    mb_span s = {p, len}, body, table[9];
    const octet *q, *nodes;
    unsigned all = 0;
    if (!p || !take(&s, 61) || memcmp(p, "BCM8", 4) || (u32(p + 49) & mask))
        return 0;
    unsigned n = u32(p + 57);
    if (n > INT_MAX || !(nodes = take(&s, (size_t)n * 16)) || !(q = take(&s, 4)))
        return 0;
    unsigned areas = u32(q);
    if (!areas || areas != n + 1)
        return 0;
    for (unsigned i = 0; i < n; i++) {
        q = nodes + i * 16;
        if (u32(q) > 2 || !isfinite(real32(q + 4)))
            return 0;
        for (int k = 8; k < 16; k += 4) {
            int c = (int)u32(q + k);
            if (c < 0 ? (unsigned)~c >= areas : ((unsigned)c <= i || (unsigned)c >= n))
                return 0;
        }
    }
    for (unsigned i = 0; i < areas; i++) {
        if (!(q = take(&s, 32)) || u32(q + 4) != 32)
            return 0;
        body.len = u32(q);
        if (body.len < 112 || !(body.p = take(&s, body.len)) || u32(body.p) != body.len || u32(body.p + 4) != body.len)
            return 0;
        unsigned count[9], bits = 0;
        for (int k = 0; k < 9; k++) {
            unsigned off = u32(body.p + 40 + 8 * k);
            count[k] = u32(body.p + 36 + 8 * k);
            if ((count[k] && off < 112) || !mb_span_rows(body, off, count[k], bcm_stride[k], 65536, &table[k]))
                return 0;
        }
        if (!count[0] || !count[2] || !bcm_fits(count[3], count[5], count[6], count[7]))
            return 0;
        for (unsigned j = 0; j < count[0]; j++) {
            q = table[0].p + 16 * j;
            if (i16(q) < -1 || i16(q) > 2 || u16(q + 2) + u16(q + 12) + u16(q + 14) > count[1])
                return 0;
            if (i16(q) >= 0)
                for (int k = 8; k <= 10; k += 2)
                    if (u16(q + k) <= j || u16(q + k) >= count[0])
                        return 0;
            for (unsigned k = 0; k < u16(q + 12) + u16(q + 14); k++)
                if (u16(table[1].p + 2 * (u16(q + 2) + k)) >= count[k < u16(q + 12) ? 3 : 7])
                    return 0;
        }
        for (int t = 3; t <= 7; t += 4)
            for (unsigned j = 0; j < count[t]; j++) {
                q = table[t].p + 16 * j;
                if (q[12] >= count[2] || q[13] < 3 || u16(q + 14) + q[13] > count[t + 1])
                    return 0;
                bits |= u32(table[2].p + 16 * q[12]);
                if (t == 3) {
                    unsigned first = 0, last = 0;
                    for (unsigned k = 0; k < q[13]; k++) {
                        unsigned ref = u16(table[4].p + 2 * (u16(q + 14) + k)), edge = ref & 16383;
                        if (edge >= count[5])
                            return 0;
                        const octet *e = table[5].p + 4 * edge;
                        unsigned v = u16(e + ((ref & 32768) ? 2 : 0));
                        if (k && v != last)
                            return 0;
                        if (!k)
                            first = v;
                        last = u16(e + ((ref & 32768) ? 0 : 2));
                        if (v >= count[6] || last >= count[6] || v == last)
                            return 0;
                    }
                    if (last != first)
                        return 0;
                }
            }
        for (unsigned j = 0; j < count[6]; j++)
            for (int k = 0; k < 3; k++)
                if (!isfinite(real32(table[6].p + 16 * j + 4 * k)))
                    return 0;
        if (!bits || bits != u32(body.p + 108) || (bits & mask))
            return 0;
        all |= bits;
    }
    return all == u32(p + 49) && s.len == 4 && !memcmp(s.p, "BCM8", 4);
}
/* Bounds in the short polygon/brush table saturate. Positions and
 * the model and area bounds still use their full floating-point range. */
static int bcm_bounds(octet *p, const float *b)
{
    for (int i = 0; i < 6; i++) {
        if (!isfinite(b[i]))
            return 0;
        float v = i < 3 ? floorf(b[i]) : ceilf(b[i]);
        w16(p + 2 * i, (int)fminf(32767.f, fmaxf(-32768.f, v)));
    }
    return 1;
}
static int bcm_leaf(buffer *out, const triangle *t, unsigned n, const float *b, int flight)
{
    unsigned count[] = {1, n, 1, n, 3 * n + 4, 3 * n, 3 * n, 0, 0}, offset[9], size = 112,
             contents = flight ? 0x4000 : 1;
    if (flight) {
        unsigned box_counts[] = {1, 7, 1, 6, 28, 12, 8, 1, 6};
        memcpy(count, box_counts, sizeof count);
    }
    for (int i = 0; i < 9; i++) {
        unsigned stride = bcm_stride[i];
        offset[i] = ((size + stride - 1) / stride) * stride;
        size = offset[i] + count[i] * stride;
    }
    octet *head = space(out, 32 + size);
    if (!head)
        return 0;
    w32(head, size);
    w32(head + 4, 32);
    bounds32(head + 8, b);
    octet *body = head + 32;
    memcpy(body, head, 32);
    w32(body + 4, size);
    w32(body + 108, contents);
    for (int i = 0; i < 9; i++) {
        w32(body + 36 + 8 * i, count[i]);
        w32(body + 40 + 8 * i, offset[i]);
    }
    octet *node = body + offset[0], *mat = body + offset[2];
    w16(node, -1);
    w16(node + 12, count[3]);
    w16(node + 14, count[7]);
    w32(mat, contents);
    w32(mat + 12, 0xffffff00);
    for (unsigned i = 0; i < count[3]; i++) {
        octet *poly = body + offset[3] + 16 * i;
        float bb[6];
        if (flight) {
            memcpy(bb, b, sizeof bb);
            bb[(i % 3) + (i < 3 ? 3 : 0)] = b[i];
        } else
            tri_bounds(t + i, 1, bb);
        if (!bcm_bounds(poly, bb))
            return 0;
        w16(body + offset[1] + 2 * i, i);
        poly[13] = flight ? 4 : 3;
        w16(poly + 14, i * poly[13]);
        if (flight) {
            octet *plane = body + offset[8] + 16 * i;
            wf(plane + 4 * (i % 3), i < 3 ? -1.f : 1.f);
            wf(plane + 12, i < 3 ? b[i] : -b[i]);
            unsigned base = i < 3 ? 0 : 1u << (i % 3), a = 1u << ((i + 1) % 3), c = 1u << ((i + 2) % 3);
            unsigned ring[] = {base, base | (i < 3 ? c : a), base | a | c, base | (i < 3 ? a : c)};
            for (int j = 0; j < 4; j++) {
                unsigned from = ring[j], to = ring[(j + 1) % 4], lo = from & to;
                unsigned axis = (from ^ to) == 1 ? 0 : (from ^ to) == 2 ? 1 : 2;
                unsigned id = axis * 4 + ((lo >> ((axis + 1) % 3)) & 1) + 2 * ((lo >> ((axis + 2) % 3)) & 1);
                w16(body + offset[4] + 2 * (4 * i + j), id | (from > to ? 32768 : 0));
                w16(body + offset[5] + 4 * id, lo);
                w16(body + offset[5] + 4 * id + 2, from | to);
            }
        } else
            for (int k = 0; k < 3; k++) {
                unsigned j = i * 3 + k;
                w16(body + offset[4] + 2 * j, j);
                w16(body + offset[5] + 4 * j, j);
                w16(body + offset[5] + 4 * j + 2, i * 3 + (k + 1) % 3);
                for (int a = 0; a < 3; a++)
                    wf(body + offset[6] + 16 * j + 4 * a, t[i].p[k][a]);
            }
    }
    if (flight) {
        octet *brush = body + offset[7];
        if (!bcm_bounds(brush, b))
            return 0;
        brush[13] = 6;
        for (int j = 0; j < 8; j++)
            for (int a = 0; a < 3; a++)
                wf(body + offset[6] + 16 * j + 4 * a, b[a + 3 * ((j >> a) & 1)]);
    }
    return 1;
}
static int bcm_split(buffer *nodes, buffer *leaves, int *areas, const triangle *t, unsigned n, unsigned depth,
                     int *result)
{
    float b[6];
    tri_bounds(t, n, b);
    if (bcm_fits(n, 3 * n, 3 * n, 0)) {
        *result = ~(*areas)++;
        return bcm_leaf(leaves, t, n, b, 0);
    }
    if (depth > 48)
        return 0;
    int longest = 0;
    for (int i = 1; i < 3; i++)
        if (b[i + 3] - b[i] > b[longest + 3] - b[longest])
            longest = i;
    for (int attempt = 0; attempt < 3; attempt++) {
        int axis = (longest + attempt) % 3;
        float mid = (b[axis] + b[axis + 3]) / 2;
        if (mid <= b[axis] || mid >= b[axis + 3])
            continue;
        buffer half[2] = {0};
        for (unsigned i = 0; i < n; i++)
            for (int side = 0; side < 2; side++) {
                float ring[6][3];
                int used = 0;
                for (int j = 0; j < 3; j++) {
                    const float *a = t[i].p[j], *c = t[i].p[(j + 1) % 3];
                    float x = a[axis] - mid, y = c[axis] - mid;
                    if (side ? x <= 0 : x >= 0)
                        memcpy(ring[used++], a, 12);
                    if (x * y < 0) {
                        for (int k = 0; k < 3; k++)
                            ring[used][k] = a[k] + (c[k] - a[k]) * x / (x - y);
                        ring[used++][axis] = mid;
                    }
                }
                for (int k = 2; k < used; k++) {
                    triangle split;
                    float v[3];
                    memcpy(split.p[0], ring[0], 12);
                    memcpy(split.p[1], ring[k - 1], 24);
                    if (tri_normal(&split, v))
                        append(half + side, &split, sizeof split);
                }
            }
        int progress = 1;
        for (int i = 0; i < 2; i++)
            if (half[i].failed || !half[i].len || half[i].len / sizeof(triangle) >= n)
                progress = 0;
        if (progress) {
            size_t at = nodes->len;
            *result = (int)(at / 16);
            octet *p = space(nodes, 16);
            int ok = p != NULL;
            if (p) {
                w32(p, axis);
                wf(p + 4, mid);
            }
            for (int i = 0; i < 2 && ok; i++) {
                int id;
                ok = bcm_split(nodes, leaves, areas, (triangle *)half[i].data,
                               (unsigned)(half[i].len / sizeof(triangle)), depth + 1, &id);
                if (ok)
                    w32(nodes->data + at + 8 + i * 4, id);
            }
            free(half[0].data);
            free(half[1].data);
            return ok;
        }
        free(half[0].data);
        free(half[1].data);
    }
    return 0;
}
static int bcm_build(buffer *out, const triangle *t, unsigned n, const float *b, int flight)
{
    buffer nodes = {0}, leaves = {0};
    int areas = flight, root = 0, ok = 0;
    octet *p = space(out, 57);
    if (!p)
        return 0;
    memcpy(p, "BCM8", 4);
    for (int i = 0; i < 3; i++)
        wf(p + 12 + 4 * i, 1);
    bounds32(p + 25, b);
    w32(p + 49, flight ? 0x4000 : 1);
    if (flight ? !bcm_leaf(&leaves, NULL, 0, b, 1) : !bcm_split(&nodes, &leaves, &areas, t, n, 0, &root))
        goto done;
    add32(out, (unsigned)nodes.len / 16);
    append(out, nodes.data, nodes.len);
    add32(out, areas);
    append(out, leaves.data, leaves.len);
    append(out, "BCM8", 4);
    ok = !out->failed && sh_module_collision_valid(out->data, out->len, 0x9400);
done:
    free(nodes.data);
    free(leaves.data);
    return ok;
}
int sh_module_collision(buffer *out, const triangle *t, size_t count, int floor_only)
{
    buffer mesh = {0};
    float b[6], n[3];
    int ok = 0;
    for (size_t i = 0; i < count; i++)
        if (tri_normal(t + i, n) && (!floor_only || n[2] >= .7f))
            append(&mesh, t + i, sizeof *t);
    if (!mesh.failed && mesh.len) {
        unsigned num = (unsigned)(mesh.len / sizeof *t);
        tri_bounds((triangle *)mesh.data, num, b);
        ok = bcm_build(out, (triangle *)mesh.data, num, b, 0);
    }
    free(mesh.data);
    return ok;
}
