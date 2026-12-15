/* HD Photo v1 entropy syntax, adapted from the BSD jxrlib code and tables
 * in ../third_party/idjxr (see LICENSE). No pixel transform or quantizer.
 * Only the common spatial YUV444 + alpha, no-flexbits profile is transposed.
 * Other profiles and values outside the compact representation stay literal. */
#include "snappack_internal.h"
#include "snappack_vlc.h"
#include "../third_party/idjxr/vlc_tables.h"

static const uint8_t profile[] = {
    0x71,0,0xc3,0xc6,6,12,0x3c,0x60,0x60,0xc3,0xc6,6,0,
    0x11,0x8f,0x23,0xc8,0xf0,0xff,0,0,1,0
};

typedef struct {
    uint8_t bits, len;
    int8_t lo, hi;
} symbol;
typedef struct {
    symbol enc[12], dec[256];
} book;
typedef struct {
    const book *tab;
    int lo, hi, idx, last;
} huff;
typedef struct {
    huff h[23];
    spk_model dc[3], lp[3];
    int zero, full;
    unsigned order[16], total[16];
    int count0[3], count1[3], mode[3];
} context;

struct spk_vlc {
    book books[13][5];
    context init[2];
    /* Check at each macroblock boundary. Even 3*256 coefficients
     * at 64 bits each fit in the guard, including VLC lookahead. */
    uint8_t buf[65536 + 8192];
};
typedef struct {
    uint8_t *buf;
    unsigned pos;
    uint64_t acc;
    unsigned bits;
} bitio;

SPK_INLINE int clamp(int x, int a, int b) { return x < a ? a : x > b ? b : x; }

static void init_books(spk_vlc *v, int n, int count, const signed char *codes, const signed char *delta)
{
    for (int t = 0; t < count; t++) {
        book *b = &v->books[n][t];
        codes++;
        for (int i = 0; i < n; i++) {
            symbol *s = b->enc + i;
            s->bits = *codes++;
            s->len = *codes++;
            if (delta) {
                s->lo = delta[(t ? t-1 : 0)*n+i];
                s->hi = delta[(t == count-1 ? t-1 : t)*n+i];
            }
            int z = 1 << (8 - s->len);
            for (int j = 0; j < z; j++) {
                symbol *d = &b->dec[s->bits*z + j];
                *d = *s;
                d->bits = (uint8_t)i;
            }
        }
    }
}

spk_vlc *spk_vlc_new(void)
{
    static const int alphabet[] = {5,4,8,7,7, 12,6,6,12,6,6,7,7, 12,6,6,12,6,6,7,7, 5,9};
    static const int last[] = {0,0,0,0,0,1,3,1,0,1,0,0,4};
    static const unsigned order[] = {0,1,4,5,2,8,6,9,3,12,10,7,13,11,14,15};
    spk_vlc *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    init_books(v,4,1,code4,NULL);
    init_books(v,5,2,code5,delta5);
    init_books(v,6,4,code6,delta6);
    init_books(v,7,2,code7,delta7);
    init_books(v,8,1,code8,NULL);
    init_books(v,9,2,code9,delta9);
    init_books(v,12,5,code12,delta12);
    for (int a = 0; a < 2; a++) {
        context *c = v->init + a;
        for (int i = 0; i < 23; i++) {
            huff *h = c->h + i;
            int n = a && i == 22 ? 5 : alphabet[i];
            h->last = last[n];
            h->idx = h->last > 1;
            h->tab = &v->books[n][h->idx];
        }
        memcpy(c->order, order, sizeof order);
        c->zero = c->full = 1;
        for (int k = 0; k < 3; k++) {
            c->dc[k].bits = 8;
            c->lp[k].bits = 4;
            c->count0[k] = -4;
            c->count1[k] = 4;
        }
    }
    return v;
}

static void adapt(context *c)
{
    for (int i = 3; i < 23; i++) {
        huff *h = c->h + i;
        int step = h->idx && h->lo < -8 ? -1 : h->idx < h->last && h->hi > 8;
        if (step) {
            h->tab += step;
            h->idx += step;
            h->lo = h->hi = 0;
        } else {
            h->lo = clamp(h->lo, -64, 64);
            h->hi = clamp(h->hi, -64, 64);
        }
    }
}

/* Per-channel id model. HP has no refinement bits in this profile, so
 * its model scale never changes the transmitted quantized integers. */
SPK_INLINE unsigned peek(bitio *b)
{
    uint32_t w;
    memcpy(&w, b->buf + (b->pos >> 3), 4);
    return _byteswap_ulong(w) << (b->pos & 7);
}

SPK_INLINE unsigned get(bitio *b, unsigned n)
{
    unsigned w = peek(b);
    b->pos += n;
    return n ? w >> (32 - n) : 0;
}

SPK_INLINE void put(bitio *b, unsigned x, unsigned n)
{
    b->acc = (b->acc << n) | x;
    b->bits += n;
    /* Speculative word in the guarded buffer. A partial word gets
     * overwritten until it fills, so only advance on a complete word. */
    unsigned rem = b->bits & 31;
    uint32_t w = _byteswap_ulong((uint32_t)(b->acc >> rem));
    memcpy(b->buf+b->pos, &w, 4);
    b->pos += (b->bits >> 5)*4;
    b->bits = rem;
}

SPK_INLINE int read_code(bitio *b, huff *h)
{
    symbol s = h->tab->dec[peek(b) >> 24];
    b->pos += s.len;
    h->lo += s.lo;
    h->hi += s.hi;
    return s.bits;
}

SPK_INLINE void write_code(bitio *b, huff *h, int x)
{
    symbol s = h->tab->enc[x];
    put(b, s.bits, s.len);
    h->lo += s.lo;
    h->hi += s.hi;
}

SPK_INLINE int level(bitio *b, huff *h, int x, int write)
{
    static const uint8_t index[] = {0,1,2,2,3,3,3,3,4,4,4,4,5,5,5,5};
    static const uint8_t base[] = {0,1,2,4,8,12};
    static const uint8_t width[] = {0,0,1,2,2,2};
    if (write) {
        int i = x < 16 ? index[x] : 6;
        write_code(b,h,i);
        if (i < 6) put(b,x-base[i],width[i]);
        else {
            int n = 4;
            while (x >> (n+1)) n++;
            put(b,n-4,4);
            put(b,x-(1<<n),n);
        }
        return x;
    }
    int i = read_code(b,h);
    if (i < 6) return base[i] + get(b,width[i]);
    int n = 4 + get(b,4);
    if (n > 14) return 32768;
    return (1<<n) + get(b,n);
}

SPK_INLINE int run_bits(bitio *b, huff *h, int maxrun, int run, int write)
{
    static const int base[3][5] = {{1,2,3,5,7},{1,2,3,5,7},{1,2,3,4,5}};
    static const int width[3][5] = {{0,0,1,1,3},{0,0,1,1,2},{0,0,0,0,1}};
    if (maxrun < 5) {
        if (write) put(b,run != maxrun,run - (run == maxrun));
        else for (run = 1; run < maxrun && !get(b,1); run++) {}
        return run;
    }
    int bin = (maxrun <= 10) + (maxrun <= 6);
    if (write) {
        int i = bin == 2 ? (run < 5 ? run-1 : 4) :
                run <= 2 ? run-1 : run <= 4 ? 2 : run <= 6 ? 3 : 4;
        write_code(b,h,i);
        put(b,run-base[bin][i],width[bin][i]);
        return run;
    }
    int i = read_code(b,h);
    return base[bin][i] + get(b,width[bin][i]);
}

/* Scan positions are sufficient for HP. The adaptive permutation is
 * needed only for LP, where the refinement suffix uses natural order. */
SPK_INLINE int read_block(bitio *b, huff *h, huff *runs, int chroma, uint16_t *out)
{
    huff *idx = h + chroma*3;
    int x = read_code(b,idx);
    int cont = (x & 1) & (x >> 2), next = x >> 2;
    int sign = get(b,1), mag = (x & 2) ? level(b,h+6+cont,0,0)+1 : 0;
    int skip = (x & 1) ? 0 : run_bits(b,runs,14,0,0);
    int loc = 1 + skip, n = 0;
    for (;;) {
        if (mag > 1023 || loc > 15) return 0;
        out[n++] = (uint16_t)((mag<<6) | (sign<<5) | ((!next)<<4) | skip);
        if (!next) return n;
        loc++;
        if (loc > 15 || (next == 2 && loc == 15)) return 0;
        skip = next == 2 ? run_bits(b,runs,15-loc,0,0) : 0;
        loc += skip;
        if (loc > 15) return 0;
        if (loc < 14) x = read_code(b,idx+1+cont);
        else if (loc == 14) x = !get(b,1) ? 0 : !get(b,1) ? 2 : 1 + 2*(int)get(b,1);
        else x = get(b,1);
        next = x >> 1;
        cont &= next;
        sign = get(b,1);
        mag = (x & 1) ? level(b,h+6+cont,0,0)+1 : 0;
    }
}

SPK_INLINE int write_block(bitio *b, huff *h, huff *runs, int chroma, const uint16_t *in, unsigned left)
{
    static const int code[] = {0,6,2,7}, len[] = {1,3,2,3};
    huff *idx = h + chroma*3;
    int loc = 1, cont = 1;
    for (unsigned i = 0; i < left; i++) {
        unsigned z = in[i], mag = z >> 6, skip = z & 15;
        if (loc + skip > 15 || (!(z & 16) && i+1 == left)) return 0;
        int next = (z & 16) ? 0 : 1 + !!(in[i+1]&15);
        if (loc+skip+next > 15) return 0;
        int x = next*2 + (mag != 0);
        if (!i) {
            write_code(b,idx,x*2 + !skip);
            cont = !skip;
        } else {
            if (skip) run_bits(b,runs,15-loc,skip,1);
            if (loc+skip < 14) write_code(b,idx+1+cont,x);
            else if (loc+skip == 14) put(b,code[x],len[x]);
            else put(b,x,1);
        }
        put(b,(z>>5)&1,1);
        cont &= next;
        if (mag) level(b,h+6+cont,mag-1,1);
        if (!i && skip) run_bits(b,runs,14,skip,1);
        if (!next) return (int)i+1;
        loc += skip+1;
    }
    return 0;
}

SPK_INLINE unsigned scan(context *c, unsigned i)
{
    unsigned k = c->order[i], t = ++c->total[i];
    if (t > c->total[i-1]) {
        c->order[i] = c->order[i-1];
        c->order[i-1] = k;
        c->total[i] = c->total[i-1];
        c->total[i-1] = t;
    }
    return k;
}

SPK_INLINE int lowpass(bitio *b, context *c, int16_t a[][16], int channels, int write)
{
    uint16_t block[3][15];
    int counts[3] = {0}, mask = 0, dc = 0;
    if (write) {
        for (int k = 0; k < channels; k++)
            dc = dc*2 + !!(abs(a[k][0]) >> c->dc[k].bits);
        if (channels == 1) put(b,dc,1);
        else write_code(b,c->h+2,dc);
    } else dc = channels == 1 ? (int)get(b,1) : read_code(b,c->h+2);
    for (int k = 0; k < channels; k++) {
        int bits = c->dc[k].bits, high = (dc >> (channels-1-k)) & 1;
        huff *h = c->h + 3 + !!k;
        if (write) {
            int x = abs(a[k][0]);
            if (high) level(b,h,(x>>bits)-1,1);
            put(b,x&((1<<bits)-1),bits);
            if (x) put(b,a[k][0]<0,1);
        } else {
            unsigned x = high ? level(b,h,0,0)+1 : 0;
            x = (x << bits) | get(b,bits);
            if (x > 32767) return 0;
            a[k][0] = (int16_t)(x && get(b,1) ? -(int)x : (int)x);
        }
        spk_model_update(&c->dc[k], high*240);
    }
    if (write) {
        for (int k = 0; k < channels; k++) {
            int bits = c->lp[k].bits, skip = 0;
            for (int i = 1; i < 16; i++) {
                int x = a[k][c->order[i]], m = abs(x) >> bits;
                if (!m) { skip++; continue; }
                if (m > 1024) return 0;
                block[k][counts[k]++] = (uint16_t)(((m-1)<<6) | ((x<0)<<5) | skip);
                skip = 0;
                scan(c,i);
            }
            if (counts[k]) {
                block[k][counts[k]-1] |= 16;
                mask |= 1<<k;
            }
        }
    }
    if (channels == 3 && (c->zero <= 0 || c->full < 0)) {
        int flip = c->full < c->zero ? 7 : 0;
        if (write) {
            int x = mask ^ flip;
            if (!x) put(b,0,1);
            else if (x == 1) put(b,4,3);
            else put(b,8+x,4);
        } else {
            int x = 0;
            if (get(b,1)) {
                x = get(b,2);
                x = x ? x*2 + (int)get(b,1) : 1;
            }
            mask = x ^ flip;
        }
    } else if (write) put(b,mask,channels);
    else mask = get(b,channels);
    c->zero = clamp(c->zero+1-4*(mask==0),-8,7);
    c->full = clamp(c->full+1-4*(mask==7),-8,7);
    for (int k = 0; k < channels; k++) {
        int bits = c->lp[k].bits;
        if (!write) memset(a[k]+1,0,15*sizeof(int16_t));
        if (mask & (1<<k)) {
            if (write) {
                if (!write_block(b,c->h+5,c->h,k!=0,block[k],counts[k])) return 0;
            } else {
                int pos = 1;
                counts[k] = read_block(b,c->h+5,c->h,k!=0,block[k]);
                if (!counts[k]) return 0;
                for (int i = 0; i < counts[k]; i++) {
                    unsigned z = block[k][i];
                    pos += z&15;
                    int m = ((z>>6)+1) << bits;
                    if (m > 32767) return 0;
                    a[k][scan(c,pos++)] = (int16_t)((z&32) ? -m : m);
                }
            }
        }
        if (bits) for (int i = 1; i < 16; i++) {
            int x = a[k][i];
            if (write) {
                int m = abs(x);
                put(b,m&((1<<bits)-1),bits);
                if (m && !(m>>bits)) put(b,x<0,1);
            } else {
                int r = get(b,bits);
                if (x < 0 || (!x && r && get(b,1))) r = -r;
                a[k][i] = (int16_t)(x+r);
            }
        }
        spk_model_update(&c->lp[k],12*counts[k]);
    }
    return 1;
}

SPK_INLINE int pattern(bitio *b, huff *h, int v, int bias, int write)
{
    static const uint8_t pop[] = {0,1,1,2,1,2,2,3,1,2,2,3,2,3,3,4};
    static const uint8_t len[] = {0,2,2,2,2,2,3,2,2,3,3,2,3,2,2,0};
    static const uint8_t code[] = {0,0,1,0,2,1,4,3,3,5,6,2,7,1,0,0};
    static const uint8_t two[] = {3,3,5,5,6,9,10,12};
    if (write) {
        write_code(b,h,pop[v]-bias);
        put(b,code[v],len[v]);
        return v;
    }
    int n = read_code(b,h)+bias;
    if (n == 2) {
        int x = peek(b)>>29;
        b->pos += 2 + (x>=4);
        return two[x];
    }
    v = n >= 3 ? 15 : 0;
    return n & 1 ? v ^ (1<<get(b,2)) : v;
}

SPK_INLINE int ternary(bitio *b, int x, int write)
{
    if (write) {
        put(b,x == 1 ? 1 : 3-x,x == 1 ? 1 : 2);
        return x;
    }
    return get(b,1) ? 1 : 3-(int)get(b,1);
}

SPK_INLINE void cbp_bits(bitio *b, context *c, unsigned *diff, int channels, int write)
{
    static const uint8_t cat[] = {0,1,1,2,1,3,3,4,1,3,3,4,2,4,4,5};
    static const uint8_t code[] = {0,0,1,0,2,0,1,0,3,2,3,1,1,2,3,0};
    static const uint8_t len[] = {0,2,1,2,2,0}, start[] = {0,4,2,8,12,1};
    static const uint8_t remap[] = {0,15,3,12,1,2,4,8,5,6,9,10,7,11,13,14};
    int mask = 0;
    if (write) {
        unsigned all = diff[0] | diff[1] | diff[2];
        for (int i = 0; i < 4; i++) mask |= (!!(all & (15u<<(4*i))))<<i;
    }
    mask = pattern(b,c->h+21,mask,0,write);
    for (int i = 0; i < 16; i+=4, mask>>=1) if (mask&1) {
        int chroma = 0;
        if (write) {
            int y = (diff[0]>>i)&15, v = cat[y];
            chroma = !!((diff[1]>>i)&15) + 2*!!((diff[2]>>i)&15);
            write_code(b,c->h+22,chroma ? (v>2 ? 8 : v+5) : v-1);
            if (chroma) {
                ternary(b,chroma,1);
                if (v>2) ternary(b,v-2,1);
            }
            put(b,code[y],len[v]);
        } else {
            int v = read_code(b,c->h+22)+1;
            if (v >= 6) {
                chroma = ternary(b,0,0);
                v = v == 9 ? 2+ternary(b,0,0) : v-6;
            }
            diff[0] |= remap[start[v]+get(b,len[v])]<<i;
        }
        for (int k = 1; k < channels; k++) if (chroma & k)
            diff[k] |= pattern(b,c->h+1,(diff[k]>>i)&15,1,write)<<i;
    }
}

SPK_INLINE int highpass(bitio *b, context *c, spk_plane *p, int mb, int ch, int channels, int write, unsigned *used)
{
    unsigned d[3] = {0}, seed[3];
    uint16_t *cbp = p->cbp + 4*mb + ch;
    for (int k = 0; k < channels; k++) {
        seed[k] = mb%8 ? (cbp[k-4]>>5)&1 : mb ? (cbp[k-32]>>10)&1 : 1;
        if (write) {
            unsigned x = cbp[k];
            d[k] = x;
            if (!c->mode[k]) d[k] ^= seed[k] | ((x&0x3300)<<2) | ((x&0xcc)<<6) |
                ((x&0x33)<<2) | ((x&0x11)<<1) | ((x&2)<<3);
            else if (c->mode[k] == 2) d[k] ^= 65535;
        }
    }
    cbp_bits(b,c,d,channels,write);
    for (int k = 0; k < channels; k++) {
        unsigned x = d[k];
        if (!write) {
            if (!c->mode[k]) {
                x ^= seed[k];
                x ^= (x&1)<<1;
                x ^= (x&2)<<3;
                x ^= (x&16)<<1;
                x ^= (x&0x33)<<2;
                x ^= (x&0xcc)<<6;
                x ^= (x&0x3300)<<2;
            } else if (c->mode[k] == 2) x ^= 65535;
            cbp[k] = (uint16_t)x;
        }
        int count = 0;
        for (x = cbp[k]; x; x &= x-1) {
            int n = write ? write_block(b,c->h+13,c->h,k!=0,p->hp+*used,p->used-*used)
                          : read_block(b,c->h+13,c->h,k!=0,p->hp+*used);
            if (!n) return 0;
            *used += n;
            count++;
        }
        int a = c->count0[k] = clamp(c->count0[k]+count-3,-16,15);
        int z = c->count1[k] = clamp(c->count1[k]+13-count,-16,15);
        c->mode[k] = a < 0 ? (a < z ? 1 : 2) : z < 0 ? 2 : 0;
    }
    return 1;
}

SPK_INLINE unsigned plane(spk_vlc *v, spk_plane *p, unsigned len, int write)
{
    context ctx[2];
    bitio b = {v->buf};
    unsigned used = 0;
    memcpy(ctx,v->init,sizeof ctx);
    for (int mb = 0; mb < 64; mb++) {
        for (int a = 0; a < 2; a++) {
            int ch = a*3, channels = a ? 1 : 3;
            context *c = ctx+a;
            if (write ? b.pos > 65535 : b.pos >= len*8) return 0;
            if (!(mb%8)) {
                c->total[0] = 65535;
                for (int i = 1; i < 16; i++) c->total[i] = 34-2*i;
            }
            if (!lowpass(&b,c,p->low+mb*4+ch,channels,write) ||
                !highpass(&b,c,p,mb,ch,channels,write,&used)) return 0;
            if (!(mb%8) || mb%8 == 7) adapt(c);
        }
    }
    if (!write) {
        p->used = used;
        return (b.pos+7)/8 == len;
    }
    if (used != p->used) return 0;
    unsigned n = b.pos + (b.bits+7)/8;
    if (b.bits) put(&b,0,32-b.bits);
    return n;
}

/* Uniform frame quantizers, explicit Y/U/V for all three bands. */
static void profile_q(uint8_t *buf, unsigned q)
{
    static const uint8_t bits[] = {19,27,35,47,55,63,75,83,91,113,123,133};
    memcpy(buf,profile,sizeof profile);
    if (q == 30) return;
    for (unsigned i = 0; i < 12; i++) {
        unsigned x = i >= 9 || i%3 == 0 ? q : spk_uv(q);
        unsigned at = bits[i]/8, shift = bits[i]%8;
        buf[at] = (uint8_t)((buf[at] & (255u << (8-shift))) | (x >> shift));
        buf[at+1] = (uint8_t)((buf[at+1] & (255u >> shift)) | (x << (8-shift)));
    }
}

static unsigned load_plane(spk_vlc *v, const uint8_t *src, size_t len, unsigned q)
{
    uint8_t expected[sizeof profile];
    profile_q(expected,q);
    if (len <= sizeof profile || len > 65535 || memcmp(src,expected,sizeof profile)) return 0;
    len -= sizeof profile;
    memcpy(v->buf,src+sizeof profile,len);
    memset(v->buf+len,0,4);
    return (unsigned)len;
}

int spk_first_lp(spk_vlc *v, const uint8_t *src, size_t len, unsigned q, int16_t low[3][16])
{
    unsigned bytes = load_plane(v,src,len,q);
    if (!bytes) return 0;
    context c = v->init[0];
    bitio b = {v->buf};
    c.total[0] = 65535;
    for (int i = 1; i < 16; i++) c.total[i] = 34-2*i;
    return lowpass(&b,&c,low,3,0) && b.pos <= 8*bytes;
}

int spk_unpack_q(spk_vlc *v, spk_plane *p, const uint8_t *src, size_t len, unsigned q)
{
    unsigned bytes = load_plane(v,src,len,q);
    return bytes && plane(v,p,bytes,0) != 0;
}

int spk_unpack(spk_vlc *v, spk_plane *p, const uint8_t *src, size_t len)
{
    return spk_unpack_q(v,p,src,len,30);
}

size_t spk_repack(spk_vlc *v, spk_plane *p, uint8_t *dst, size_t cap)
{
    return spk_repack_q(v,p,dst,cap,30);
}

size_t spk_repack_q(spk_vlc *v, spk_plane *p, uint8_t *dst, size_t cap, unsigned q)
{
    unsigned n = plane(v,p,0,1);
    if (!n || n + sizeof profile > cap || n + sizeof profile > 65535) return 0;
    profile_q(dst,q);
    memcpy(dst+sizeof profile,v->buf,n);
    return n + sizeof profile;
}
