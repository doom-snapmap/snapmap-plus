/* Multi-output compiler shared by Refresh and the offline slicer. */
#include "sdk_module_compiler.h"
#include "modbundle_internal.h"
#include <math.h>

typedef unsigned char octet;
typedef sh_module_bytes buffer;
typedef sh_module_tri triangle;
typedef sh_module_box box;
typedef struct {
    const octet *p;
    size_t len;
} mb_span;
static int mb_span_rows(mb_span s, size_t off, size_t n, size_t stride, size_t cap, mb_span *out)
{
    if (!stride || off > s.len || n > cap || n > INT_MAX || n > (s.len - off) / stride)
        return 0;
    out->p = s.p + off;
    out->len = n * stride;
    return 1;
}
static const octet *take(mb_span *s, size_t n)
{
    if (n > s->len)
        return NULL;
    const octet *p = s->p;
    s->p += n;
    s->len -= n;
    return p;
}
static unsigned u16(const octet *p) { return p[0] * 256 + p[1]; }
static int i16(const octet *p) { return (int16_t)u16(p); }
static uint32_t u32(const octet *p) { return (u16(p) << 16) | u16(p + 2); }
static float real32(const octet *p)
{
    uint32_t v = u32(p);
    float f;
    memcpy(&f, &v, 4);
    return f;
}
static void w16(octet *p, int n)
{
    p[0] = (octet)((unsigned)n >> 8);
    p[1] = (octet)n;
}
static void w32(octet *p, uint32_t n)
{
    w16(p, n >> 16);
    w16(p + 2, n);
}
static void wf(octet *p, float f)
{
    uint32_t n;
    memcpy(&n, &f, 4);
    w32(p, n);
}
static octet *space(buffer *b, size_t n)
{
    if (b->failed || n > 512u * 1024 * 1024 - b->len) {
        b->failed = 1;
        return NULL;
    }
    if (b->len + n > b->cap) {
        size_t cap = (b->len + n) * 3 / 2 + 128;
        octet *p = realloc(b->data, cap);
        if (!p) {
            b->failed = 1;
            return NULL;
        }
        b->data = p;
        b->cap = cap;
    }
    octet *r = b->data + b->len;
    memset(r, 0, n);
    b->len += n;
    return r;
}
static void add32(buffer *b, unsigned n)
{
    octet *p = space(b, 4);
    if (p)
        w32(p, n);
}
static void append(buffer *b, const void *src, size_t len)
{
    if (len) {
        octet *p = space(b, len);
        if (p)
            memcpy(p, src, len);
    }
}
static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void normal3(const float *a, const float *b, const float *c, float *n)
{
    for (int k = 0; k < 3; k++) {
        int j = (k + 1) % 3, l = (k + 2) % 3;
        n[k] = (b[j] - a[j]) * (c[l] - a[l]) - (b[l] - a[l]) * (c[j] - a[j]);
    }
}
static int tri_normal(const triangle *t, float *n)
{
    normal3(t->p[0], t->p[1], t->p[2], n);
    float length = sqrtf(dot3(n, n));
    if (!isfinite(length) || length < 1e-6f)
        return 0;
    for (int i = 0; i < 3; i++)
        n[i] /= length;
    return 1;
}
static void tri_bounds(const triangle *t, size_t count, float *b)
{
    for (int i = 0; i < 3; i++)
        b[i] = b[i + 3] = t->p[0][i];
    for (size_t j = 0; j < count; j++)
        for (int k = 0; k < 3; k++)
            for (int i = 0; i < 3; i++) {
                float v = t[j].p[k][i];
                if (v < b[i])
                    b[i] = v;
                if (v > b[i + 3])
                    b[i + 3] = v;
            }
}
static void bounds32(octet *p, const float *b)
{
    for (int i = 0; i < 6; i++)
        wf(p + 4 * i, b[i]);
}
static int bounds16(octet *p, const float *b)
{
    for (int i = 0; i < 6; i++) {
        float v = i < 3 ? floorf(b[i]) : ceilf(b[i]);
        if (!isfinite(v) || v < -32768 || v > 32767)
            return 0;
        w16(p + 2 * i, (int)v);
    }
    return 1;
}
static int clean_bounds(const float *b)
{
    for (int i = 0; i < 3; i++)
        if (!isfinite(b[i]) || !isfinite(b[3 + i]) || b[i] >= b[i + 3])
            return 0;
    return 1;
}
static int empty_row(const octet *p, int n)
{
    while (n--)
        if (*p++)
            return 0;
    return 1;
}
/* One color per node, including completed shared subtrees. Reject back
 * edges and account for a shared child's height at every incoming edge. */
static int graph(const octet *rows, unsigned count, unsigned first, unsigned leaves, int ambient)
{
    unsigned *stack = calloc(count, sizeof(unsigned));
    octet *next = calloc(count, 1), *height = calloc(count, 1), *seen = calloc(leaves, 1);
    unsigned depth = 0, refs = 0, fan = ambient ? 8 : 2, limit = ambient ? 11 : 128;
    int ok = 0;
    if (!stack || !height || !next || !seen)
        goto done;
    stack[0] = first;
    for (;;) {
        unsigned node = stack[depth];
        if (next[node] == fan) {
            if (!height[node])
                height[node] = 1;
            if (!depth)
                break;
            depth--;
            continue;
        }
        const octet *p = rows + node * (ambient ? 32 : 8) + (ambient ? next[node] * 4 : 4 + next[node] * 2);
        int child = ambient ? (int)u32(p) : i16(p);
        if (ambient) {
            if (child < 0)
                goto done;
            if (child & 0x40000000) {
                child &= 0x3fffffff;
                if ((unsigned)child >= leaves)
                    goto done;
                seen[child] = 1;
                next[node]++;
                continue;
            }
        } else if (child <= 0) {
            if ((unsigned)-child >= leaves)
                goto done;
            seen[-child] = 1;
            next[node]++;
            continue;
        }
        if ((unsigned)child >= count)
            goto done;
        if (next[child] == fan) {
            if (height[child] >= limit)
                goto done;
            if (height[node] <= height[child])
                height[node] = height[child] + 1;
            next[node]++;
            refs++;
        } else {
            if (next[child] || depth + 1 >= limit || depth + 1 >= count)
                goto done;
            for (unsigned j = 0; j <= depth; j++)
                if (stack[j] == (unsigned)child)
                    goto done;
            stack[++depth] = child;
        }
    }
    if (ambient && refs >= 2097152)
        goto done;
    for (unsigned i = first; i < count; i++)
        if (next[i] != fan)
            goto done;
    for (unsigned i = first; i < leaves; i++)
        if (!seen[i])
            goto done;
    ok = 1;
done:
    free(stack);
    free(next);
    free(height);
    free(seen);
    return ok;
}
int sh_module_ambient_valid(const octet *p, size_t len)
{
    mb_span file = {p, len}, nodes, samples;
    if (!p || len < 12 || len > 16 * 1024 * 1024 || u32(p) != 0x21155702)
        return 0;
    unsigned n = u32(p + 4), s = u32(p + 8);
    if (!n || !s || !mb_span_rows(file, 12, n, 32, INT_MAX, &nodes) ||
        !mb_span_rows(file, 12 + nodes.len, s, 60, INT_MAX, &samples) || 12 + nodes.len + samples.len != len)
        return 0;
    for (unsigned i = 0; i < s; i++)
        for (int j = 0; j < 27; j++)
            if ((u16(samples.p + 60 * i + 2 * j) & 0x7c00) == 0x7c00)
                return 0;
    return graph(nodes.p, n, 0, s, 1);
}
int sh_module_ambient(buffer *out, const float *at)
{
    octet *p = space(out, 104);
    if (!p)
        return 0;
    w32(p, 0x21155702);
    w32(p + 4, 1);
    w32(p + 8, 1);
    for (int i = 0; i < 8; i++)
        w32(p + 12 + i * 4, 0x40000000);
    for (int i = 0; i < 3; i++) {
        if (!isfinite(at[i]) || fabsf(at[i]) > 32767)
            return 0;
        w16(p + 44 + 2 * i, 0x251f);
        w16(p + 98 + 2 * i, (int)at[i]);
    }
    return sh_module_ambient_valid(p, out->len);
}
#include "module_sound.inc"
#include "module_collision.inc"
#include "module_walk.inc"
#include "module_source.inc"
