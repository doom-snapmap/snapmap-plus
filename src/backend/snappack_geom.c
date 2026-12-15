/* Inline BML, discrete animation and skinned MM surfaces. Only the
 * explicitly counted vertex and index arrays change representation. */
#include "snappack_internal.h"

typedef struct {
    const uint8_t *src;
    uint8_t *dst;
    size_t left;
    int inverse;
} cursor;

static int skip(cursor *c, size_t n)
{
    if (n > c->left) return 0;
    c->src += n;
    if (c->dst) c->dst += n;
    c->left -= n;
    return 1;
}

static int name(cursor *c)
{
    return c->left >= 4 && skip(c,4ull+spk_u32(c->src));
}

static int count(cursor *c, unsigned *n)
{
    if (c->left < 4) return 0;
    *n = spk_be32(c->src);
    return skip(c,4);
}

static int records(cursor *c, unsigned tail)
{
    unsigned n;
    if (!count(c,&n)) return 0;
    for (unsigned i = 0; i < n; i++) if (!name(c) || !skip(c,tail)) return 0;
    return 1;
}

static int surface(cursor *c, size_t nv, size_t ni)
{
    if (nv*48+ni*2 > c->left) return 0;
    if (c->dst) spk_transpose(c->src,c->dst,nv,48,c->inverse);
    if (!skip(c,nv*48)) return 0;
    /* Zigzag the signed, modulo-65536 difference to the previous index. */
    unsigned prev = 0;
    if (c->dst) for (size_t i = 0; i < ni; i++) {
        if (c->inverse) {
            unsigned v = c->src[i] | (c->src[ni+i]<<8);
            prev = (prev + ((v>>1) ^ (0u-(v&1)))) & 65535;
            c->dst[2*i] = (uint8_t)(prev>>8);
            c->dst[2*i+1] = (uint8_t)prev;
        } else {
            unsigned x = spk_be16(c->src+2*i), d = (x-prev)&65535;
            unsigned v = (d<<1) ^ (0u-(d>>15));
            c->dst[i] = (uint8_t)v;
            c->dst[ni+i] = (uint8_t)(v>>8);
            prev = x;
        }
    }
    return skip(c,ni*2);
}

static int bmodel(cursor *c)
{
    unsigned n;
    if (!skip(c,8) || !count(c,&n) || !n) return 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned nv, ni;
        if (!name(c) || !skip(c,12) || c->left < 4 || spk_be32(c->src) || !skip(c,4) ||
            !count(c,&nv) || !count(c,&ni) || c->left < 44 || spk_be32(c->src) != 0x1801f ||
            !skip(c,44) || !surface(c,nv,ni) || !skip(c,28) ||
            c->left < 4 || spk_u32(c->src) != 0x424d4c1b || !skip(c,4)) return 0;
    }
    return records(c,12);
}

static int dmodel(cursor *c)
{
    unsigned n;
    if (!skip(c,36) || !count(c,&n) || !skip(c,1536ull*n) || !records(c,0) ||
        !count(c,&n) || !skip(c,48ull*n) || !count(c,&n) || !n) return 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned nv, ni;
        if (!name(c) || !skip(c,8) || !count(c,&nv) || !count(c,&ni) || !surface(c,nv,ni)) return 0;
    }
    if (!records(c,16) || !c->left) return 0;
    int base = c->src[0];
    return skip(c,1) && (!base || name(c));
}

static int skinned(cursor *c)
{
    unsigned n;
    if (!skip(c,12) || !name(c) || !skip(c,25) || !name(c) || c->left < 2 ||
        !skip(c,2+spk_be16(c->src)) || !skip(c,24) || !records(c,0) ||
        !skip(c,36) || !count(c,&n) || !n) return 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned nv, nt, shapes;
        if (!name(c) || !name(c) || !skip(c,5) || !count(c,&nv) || !count(c,&nt) ||
            !skip(c,24) || !surface(c,nv,3ull*nt) || !skip(c,12) || c->left < 1) return 0;
        int morph = c->src[0];
        if (!skip(c,1) || (morph && (!c->left || !skip(c,1+(c->src[0] ? 8ull : 4ull)*nv)))) return 0;
        if (!count(c,&shapes)) return 0;
        if (!morph && nv && (shapes > c->left/(8ull*nv) || !skip(c,8ull*nv*shapes))) return 0;
    }
    return records(c,12) && c->left == 4 && spk_be32(c->src) == 0x2b024d4d && skip(c,4);
}

int spk_geom(const uint8_t *src, uint8_t *dst, size_t n, int inverse, const spk_span *span)
{
    cursor c = {src,dst,n,inverse};
    (void)span;
    if (n < 4) return 0;
    switch (spk_be32(src)) {
    case 0x1b4c4d42: return bmodel(&c) && !c.left;
    case 0x02024d44: return dmodel(&c) && !c.left;
    case 0x2b024d4d: return skinned(&c) && !c.left;
    default: return 0;
    }
}
