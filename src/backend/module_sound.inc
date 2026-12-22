/* SND v11 uses signed portal incidence and a one-based BSP. */
static int sound_at(const octet **r, const float *v)
{
    int i = 1;
    while (i > 0) {
        const octet *node = r[6] + 8 * i, *p = r[0] + 16 * u32(node);
        float d = real32(p + 12);
        for (int j = 0; j < 3; j++)
            d += v[j] * real32(p + 4 * j);
        i = i16(node + (d >= 0 ? 4 : 6));
    }
    return -i;
}
int sh_module_sound_valid(const octet *p, size_t len)
{
    const unsigned stride[] = {16, 12, 4, 16, 4, 8, 8}, lo[] = {1, 1, 0, 1, 0, 2, 2},
                   hi[] = {65536, 65536, 65536, 32769, 65536, 4096, 32768};
    mb_span s = {p, len}, span;
    const octet *r[7], *q;
    unsigned n[7], env;
    if (!p || len > 16 * 1024 * 1024 || !take(&s, 4) || u32(p) != 0x534e440b)
        return 0;
    for (int i = 0; i < 7; i++) {
        if (!(q = take(&s, 4)) || (n[i] = u32(q)) < lo[i] || !mb_span_rows(s, 0, n[i], stride[i], hi[i], &span))
            return 0;
        r[i] = take(&s, span.len);
    }
    if (s.len != 12 || !(env = u32(s.p)) || env > 65535 || u32(s.p + 4) || u32(s.p + 8) != u32(p) ||
        !empty_row(r[1], 12) || !empty_row(r[3], 16) || !empty_row(r[5], 8) || !empty_row(r[6], 8) ||
        n[4] != 2 * (n[3] - 1))
        return 0;
    for (unsigned i = 0; i < n[0]; i++) {
        q = r[0] + 16 * i;
        float a = real32(q), b = real32(q + 4), c = real32(q + 8);
        if (!(fabsf(a * a + b * b + c * c - 1) <= .0001f) || !isfinite(real32(q + 12)))
            return 0;
    }
    for (unsigned i = 0; i < n[1] * 3; i++)
        if (!isfinite(real32(r[1] + 4 * i)))
            return 0;
    for (unsigned i = 1; i < n[6]; i++)
        if (u32(r[6] + 8 * i) >= n[0])
            return 0;
    if (!graph(r[6], n[6], 1, n[5], 0))
        return 0;
    octet *used = calloc(n[2] + n[4] + n[3], 1);
    if (!used)
        return 0;
    int ok = 0;
    for (unsigned i = 1; i < n[5]; i++) {
        q = r[5] + 8 * i;
        unsigned count = u16(q), start = u16(q + 2);
        if (count > 128 || start + count > n[4] || u16(q + 4) || u16(q + 6) >= env)
            goto done;
        for (unsigned j = start; j < start + count; j++) {
            int ref = (int)u32(r[4] + 4 * j);
            if (!ref || ref <= -(int)n[3] || ref >= (int)n[3] || used[n[2] + j]++)
                goto done;
            unsigned face = abs(ref), bit = ref > 0 ? 1 : 2;
            if (u16(r[3] + 16 * face + (ref > 0 ? 6 : 8)) != i)
                goto done;
            used[n[2] + n[4] + face] |= bit;
        }
    }
    for (unsigned i = 1; i < n[3]; i++) {
        float v[32][3], center[3] = {0}, normal[3];
        q = r[3] + 16 * i;
        unsigned pi = u16(q), count = u16(q + 2), start = u16(q + 4), front = u16(q + 6), back = u16(q + 8);
        if (used[n[2] + n[4] + i] != 3 || front == back || pi >= n[0] || count < 3 || count > 32 ||
            start + count > n[2])
            goto done;
        const octet *plane = r[0] + pi * 16;
        for (int k = 0; k < 3; k++)
            normal[k] = real32(plane + 4 * k);
        for (unsigned j = 0; j < count; j++) {
            unsigned id = u32(r[2] + 4 * (start + j));
            if (!id || id >= n[1] || used[start + j]++)
                goto done;
            for (int k = 0; k < 3; k++)
                center[k] += (v[j][k] = real32(r[1] + 12 * id + 4 * k));
            if (!(fabsf(dot3(normal, v[j]) + real32(plane + 12)) <= .01f))
                goto done;
        }
        for (unsigned a = 0; a < count; a++)
            for (unsigned b = 0; b < count; b++)
                if (b != a && b != (a + 1) % count) {
                    float cross[3];
                    normal3(v[a], v[(a + 1) % count], v[b], cross);
                    if (!(dot3(cross, normal) < -1e-6f))
                        goto done;
                }
        for (int k = 0; k < 3; k++) {
            center[k] /= count;
            if (truncf(center[k]) != i16(q + 10 + 2 * k))
                goto done;
            center[k] += .1f * normal[k];
        }
        if (sound_at(r, center) != (int)front)
            goto done;
        for (int k = 0; k < 3; k++)
            center[k] -= .2f * normal[k];
        if (sound_at(r, center) != (int)back)
            goto done;
    }
    for (unsigned i = 0; i < n[2] + n[4]; i++)
        if (!used[i])
            goto done;
    ok = 1;
done:
    free(used);
    return ok;
}
static unsigned sb_plane(buffer *planes, int axis, float pos)
{
    unsigned index = (unsigned)(planes->len / 16);
    octet *p = space(planes, 16);
    if (p) {
        wf(p + axis * 4, 1);
        wf(p + 12, -pos);
    }
    return index;
}
/* Disjoint rectangular acoustic cells. Every failed half-space advances
 * to the next shell. A common open face connects the two occupied leaves. */
int sh_module_sound(buffer *out, const box *cells, int count)
{
    buffer a[7] = {0};
    int ok = 0;
    unsigned stride[] = {16, 12, 4, 16, 4, 8, 8};
    if (count <= 0 || count > 4095)
        return 0;
    space(&a[1], 12);
    space(&a[3], 16);
    space(&a[5], 8);
    space(&a[6], 8);
    for (int i = 0; i < count; i++) {
        const float *b = cells[i].b;
        if (!clean_bounds(b))
            goto done;
        for (int j = 0; j < i; j++) {
            const float *c = cells[j].b;
            if (b[3] > c[0] && b[0] < c[3] && b[4] > c[1] && b[1] < c[4] && b[5] > c[2] && b[2] < c[5])
                goto done;
        }
        for (int j = 0; j < 6; j++) {
            int next = j < 5 ? 6 * i + j + 2 : -1 - i, miss = i + 1 < count ? 6 * i + 7 : 0;
            octet *p = space(&a[6], 8);
            if (!p)
                goto done;
            w32(p, sb_plane(&a[0], j % 3, b[j]));
            w16(p + 4, j < 3 ? next : miss);
            w16(p + 6, j < 3 ? miss : next);
        }
        for (int t = 0; t < count; t++)
            if (t != i)
                for (int d = 0; d < 3; d++) {
                    const float *c = cells[t].b;
                    if (b[d + 3] != c[d])
                        continue;
                    int u = (d + 1) % 3, v = (d + 2) % 3;
                    float x[] = {fmaxf(b[u], c[u]), fminf(b[u + 3], c[u + 3])},
                          y[] = {fmaxf(b[v], c[v]), fminf(b[v + 3], c[v + 3])};
                    if (x[1] <= x[0] || y[1] <= y[0])
                        continue;
                    octet *p = space(&a[3], 16);
                    if (!p || a[2].len / 4 > 65532)
                        goto done;
                    w16(p, sb_plane(&a[0], d, c[d]));
                    w16(p + 2, 4);
                    w16(p + 4, (int)a[2].len / 4);
                    w16(p + 6, t + 1);
                    w16(p + 8, i + 1);
                    float mid[3];
                    mid[d] = c[d];
                    mid[u] = (x[0] + x[1]) / 2;
                    mid[v] = (y[0] + y[1]) / 2;
                    for (int j = 0; j < 3; j++) {
                        if (fabsf(mid[j]) > 32767)
                            goto done;
                        w16(p + 10 + j * 2, (int)mid[j]);
                    }
                    for (int j = 0; j < 4; j++) {
                        add32(&a[2], (unsigned)a[1].len / 12);
                        octet *pt = space(&a[1], 12);
                        if (!pt)
                            goto done;
                        wf(pt + 4 * d, c[d]);
                        wf(pt + 4 * u, x[j >= 2]);
                        wf(pt + 4 * v, y[j == 1 || j == 2]);
                    }
                }
    }
    for (int i = 1; i <= count; i++) {
        octet *p = space(&a[5], 8);
        if (!p)
            goto done;
        int degree = 0;
        w16(p + 2, (int)a[4].len / 4);
        w16(p + 6, 1);
        for (int j = 1; j < (int)a[3].len / 16; j++) {
            const octet *q = a[3].data + 16 * j;
            if (i == i16(q + 6) || i == i16(q + 8)) {
                add32(&a[4], i == i16(q + 6) ? j : -j);
                degree++;
            }
        }
        w16(p, degree);
    }
    add32(out, 0x534e440b);
    for (int j = 0; j < 7; j++) {
        if (a[j].failed)
            goto done;
        add32(out, (unsigned)a[j].len / stride[j]);
        append(out, a[j].data, a[j].len);
    }
    add32(out, 2);
    add32(out, 0);
    add32(out, 0x534e440b);
    ok = !out->failed && sh_module_sound_valid(out->data, out->len);
done:
    for (int j = 0; j < 7; j++)
        free(a[j].data);
    return ok;
}
