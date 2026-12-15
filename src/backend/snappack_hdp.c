/* Fixed 128-square spatial HD Photo, 4:4:4 with interleaved alpha,
 * one overlap and no flexbits. Adapted from jxrlib (BSD, see
 * ../third_party/idjxr/LICENSE). Only the bounded SnapPack VLC parser
 * sees input bits. Prediction and the transforms operate on fixed arrays. */
#include "snappack_internal.h"
#include "snappack_hdp.h"
#include <emmintrin.h>
#include "../third_party/idjxr/transform.h"

struct spk_hdp {
    spk_vlc *vlc;
    spk_plane plane;
    int data[4][16384];
    int dc[256][16];
};

spk_hdp *spk_hdp_new(void)
{
    spk_hdp *h = malloc(sizeof *h);
    if (h && !(h->vlc = spk_vlc_new())) { free(h); return NULL; }
    return h;
}

void spk_hdp_free(spk_hdp *h)
{
    if (h) free(h->vlc);
    free(h);
}

/* 16x16 macroblocks, column-major 4x4 blocks, mirrored quadrants. */
static inline int block(int x, int y)
{
    return (y/4)*2048 + x*64 + (y%4)*16;
}

static inline int pixel(int x, int y)
{
    static const int u[] = {0,1,5,4}, v[] = {0,2,10,8};
    return block(x/4,y/4) + u[x%4] + v[y%4];
}

static void overlap(int *a, int qp, int encode)
{
    /* The encoder uses corner lifting. The old subversion zero inverse
     * used by the page decoder leaves the four corner groups alone. */
    if (encode) {
        int *p = a+block(31,0), *r = a+block(0,31), *s = a+block(31,31);
        strPre4(a,a+1,a+2,a+3);
        strPre4(p+5,p+4,p+7,p+6);
        strPre4(r+10,r+11,r+8,r+9);
        strPre4(s+15,s+14,s+13,s+12);
    }
    int bound = encode == 2 ? 4 : 31;
    for (int i = 0; i < bound; i++) {
        int *t = a+block(i,0), *b = a+block(i,31);
        int *l = a+block(0,i), *r = a+block(31,i);
        int *ln = a+block(0,i+1), *rn = a+block(31,i+1);
        for (int k = 0; k < 2; k++, t+=2, b+=2) {
            if (encode) {
                strPre4(t+5,t+4,t+64,t+65);
                strPre4(b+13,b+12,b+72,b+73);
                strPre4(l+10+k,l+8+k,ln+k,ln+2+k);
                strPre4(r+14+k,r+12+k,rn+4+k,rn+6+k);
            } else {
                strPost4(t+5,t+4,t+64,t+65);
                strPost4(b+13,b+12,b+72,b+73);
                strPost4(l+10+k,l+8+k,ln+k,ln+2+k);
                strPost4(r+14+k,r+12+k,rn+4+k,rn+6+k);
            }
        }
        for (int x = 0; x < bound; x++) {
            int *p = a+block(x,i), *n = a+block(x,i+1);
            if (encode) strPre4x4Stage1Split(p,n,0);
            else strPost4x4Stage1Split(p,n,0,qp,0);
        }
    }
}

static inline int gain(int x, int q16)
{
    return (int)(((int64_t)x*q16 + 32768)>>16);
}

/* Four adjacent samples have offsets 0,1,5,4 in a transform block. */
SPK_INLINE __m128i samples(const int *p)
{
    __m128i v = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)p),_mm_loadl_epi64((const __m128i *)(p+4)));
    return _mm_shuffle_epi32(v,_MM_SHUFFLE(2,3,1,0));
}

SPK_INLINE __m128i rounded(__m128i v, int bias)
{
    return _mm_srai_epi32(_mm_add_epi32(v,_mm_set1_epi32(bias)),3);
}

static inline int direction(int h, int v)
{
    return h*4 < v ? 1 : v*4 < h ? 0 : 2;
}

static int dc_mode(int dc[][16], int m, int n)
{
    if (m%32 < 4) return m < 4 ? 3 : 1;
    if (m < 32) return 0;
    int h = 0, v = 0;
    for (int k = m; k < m+n; k++) {
        int weight = k == m ? 2 : 1;
        h += weight*abs(dc[k-36][0]-dc[k-4][0]);
        v += weight*abs(dc[k-36][0]-dc[k-32][0]);
    }
    return direction(h,v);
}

static int ac_mode(int dc[][16], int m, int n)
{
    int *d = dc[m];
    int h = abs(d[1])+abs(d[2])+abs(d[3]);
    int v = abs(d[4])+abs(d[8])+abs(d[12]);
    for (int i = 1; i < n; i++) {
        h += abs(dc[m+i][1]);
        v += abs(dc[m+i][4]);
    }
    return direction(h,v);
}

static void predict_ac(int *p, int mode, int encode)
{
    if (mode >= 2) return;
    int step = mode ? 16 : 64;
    for (int k = 0; k < 4; k++) for (int i = 1; i <= 3; i++) {
        int *b = p + k*(mode ? 64 : 16) + (encode ? 4-i : i)*step;
        int *ref = b-step, sign = encode ? -1 : 1;
        if (mode) {
            b[10] += sign*ref[10]; b[2] += sign*ref[2]; b[9] += sign*ref[9];
        } else {
            b[5] += sign*ref[5]; b[1] += sign*ref[1]; b[6] += sign*ref[6];
        }
    }
}

typedef struct { unsigned pos[16], total[16]; } hp_scan;
static inline int advance(hp_scan *s, unsigned i)
{
    unsigned slot = s->pos[i], t = ++s->total[i];
    if (t > s->total[i-1]) {
        s->pos[i] = s->pos[i-1];
        s->pos[i-1] = slot;
        s->total[i] = s->total[i-1];
        s->total[i-1] = t;
    }
    return slot;
}

static inline int quantize(int x, int qp, int offset)
{
    /* Standard QP 30 gives steps 60 and 128. Let the compiler use
     * exact constant division, retaining the general coarser path. */
    int n = abs(x)+offset;
    int v = qp == 60 ? n/60 : qp == 128 ? n/128 : n/qp;
    return x < 0 ? -v : v;
}

/* Transform-domain bounds keep hostile coefficients out of the signed
 * lifting steps. Real 8-bit inputs have ample headroom within this range. */
#define COEFF_MAX 65536
SPK_INLINE int spatial(spk_hdp *h, unsigned q, int encode)
{
    static const int low[] = {0,128,64,208,32,240,48,224,16,192,80,144,112,176,96,160};
    static const int blocks[] = {0,64,16,80,128,192,144,208,32,96,48,112,160,224,176,240};
    static const hp_scan initial[2] = {
        {{0,5,10,12,1,2,8,4,6,9,3,14,13,7,11,15},{0}},
        {{0,10,2,12,5,9,4,8,1,13,6,15,14,3,11,7},{0}}
    };
    hp_scan scans[2][2];
    spk_model model[4] = {0};
    int qp[4];
    spk_plane *plane = &h->plane;
    unsigned at = 0;
    memcpy(scans[0],initial,sizeof initial);
    memcpy(scans[1],initial,sizeof initial);
    for (int k = 0; k < 4; k++) {
        unsigned code = k == 1 || k == 2 ? spk_uv(q) : q;
        qp[k] = (int)(code < 16 ? code*2 : (16+(code&15)) << (code>>4));
        if (encode) overlap(h->data[k],qp[k],encode);
        else memset(h->data[k],0,sizeof h->data[k]);
    }
    for (int mb = 0; mb < 64; mb++) for (int alpha = 0; alpha < 2; alpha++) {
        int m = mb*4 + alpha*3, n = alpha ? 1 : 3;
        int mode = dc_mode(h->dc,m,n);
        if (!(mb%8)) for (int j = 0; j < 2; j++) {
            scans[alpha][j].total[0] = 65535;
            for (int i = 1; i < 16; i++) scans[alpha][j].total[i] = 34-2*i;
        }
        for (int ch = 0; ch < n; ch++) {
            int t = m+ch, k = t%4, *p = h->data[k]+256*mb;
            int lp = qp[k] >> !!ch;
            if (encode) {
                for (int j = 0; j < 256; j += 16) {
                    strDCT4x4Stage1(p+j);
                    if (ch) p[j] >>= 1;
                }
                strDCT4x4SecondStage(p);
                p[0] = gain(p[0],71913);
            }
            for (int i = 0; i < 16; i++) {
                int pred = 0;
                if (mode == 2 && !i) pred = (h->dc[t-4][0]+h->dc[t-32][0])>>1;
                else if (mode == 0 && i < 4) pred = h->dc[t-4][i];
                else if (mode == 1 && !(i%4)) pred = h->dc[t-32][i];
                if (encode) {
                    int v = quantize(p[low[i]],lp,i ? (lp*3+1)>>3 : lp>>1);
                    h->dc[t][i] = v;
                    if (abs(v-pred) > 32767) return 0;
                    plane->low[t][i] = (int16_t)(v-pred);
                } else {
                    int v = h->dc[t][i] = plane->low[t][i]+pred;
                    int64_t x = (int64_t)v*lp;
                    if (x < -COEFF_MAX || x > COEFF_MAX) return 0;
                    p[low[i]] = i ? (int)x : gain((int)x,54292);
                }
            }
        }
        if (encode == 2) return 1; /* first macroblock, RGB low pass only */
        int ac = ac_mode(h->dc,m,n);
        hp_scan *s = &scans[alpha][ac == 1];
        for (int ch = 0; ch < n; ch++) {
            int t = m+ch, k = t%4, *p = h->data[k]+256*mb;
            unsigned start = at, bits = model[k].bits;
            if (encode) {
                int step = qp[k], offset = (step*3+1)>>3;
                for (int j = 0; j < 256; j+=16)
                    for (int i = 1; i < 16; i++) p[j+i] = quantize(p[j+i],step,offset);
                predict_ac(p,ac,1);
                plane->cbp[t] = 0;
            }
            for (unsigned j = 0; j < 16; j++) {
                int *b = p+blocks[j];
                if (encode) {
                    int skip = 0;
                    unsigned first = at;
                    for (int i = 1; i < 16; i++) {
                        int x = b[s->pos[i]], v = abs(x)>>bits;
                        if (!v) { skip++; continue; }
                        if (v > 1024) return 0;
                        plane->hp[at++] = (uint16_t)(((v-1)<<6) | ((x<0)<<5) | skip);
                        advance(s,i);
                        skip = 0;
                    }
                    if (at > first) {
                        plane->hp[at-1] |= 16;
                        plane->cbp[t] |= (uint16_t)(1u<<j);
                    }
                } else if (plane->cbp[t] & (1u<<j)) {
                    unsigned i = 1, z;
                    do {
                        z = plane->hp[at++];
                        i += z&15;
                        int64_t x = (int64_t)((z>>6)+1)*qp[k] << bits;
                        if (x > COEFF_MAX) return 0;
                        b[advance(s,i++)] = (z&32) ? -(int)x : (int)x;
                    } while (!(z&16));
                }
            }
            spk_model_update(&model[k],(int)(at-start));
            if (!encode) {
                predict_ac(p,ac,0);
                strIDCT4x4Stage2(p);
                for (int j = 0; j < 256; j+=16) {
                    if (ch) p[j] *= 2;
                    strIDCT4x4Stage1(p+j);
                }
            }
        }
    }
    plane->used = at;
    if (!encode) for (int k = 0; k < 4; k++) overlap(h->data[k],qp[k],0);
    return 1;
}

int spk_hdp_decode(spk_hdp *h, const uint8_t *src, size_t size, unsigned q, uint8_t *rgba)
{
    if (q < 2 || q > 255 || !spk_unpack_q(h->vlc,&h->plane,src,size,q) || !spatial(h,q,0)) return 0;
    for (int y = 0; y < 128; y++) for (int x = 0; x < 128; x+=4) {
        int i = pixel(x,y);
        __m128i r = _mm_sub_epi32(_mm_setzero_si128(),samples(h->data[1]+i));
        __m128i b = samples(h->data[2]+i);
        __m128i g = _mm_sub_epi32(samples(h->data[0]+i),_mm_srai_epi32(r,1));
        r = _mm_sub_epi32(_mm_add_epi32(r,g),_mm_srai_epi32(_mm_add_epi32(b,_mm_set1_epi32(1)),1));
        __m128i rg = _mm_packs_epi32(rounded(r,1027),rounded(g,1027));
        __m128i ba = _mm_packs_epi32(rounded(_mm_add_epi32(b,r),1027),rounded(samples(h->data[3]+i),1028));
        __m128i pairs = _mm_packus_epi16(_mm_unpacklo_epi16(rg,ba),_mm_unpackhi_epi16(rg,ba));
        _mm_storeu_si128((__m128i *)rgba,_mm_unpacklo_epi8(pairs,_mm_srli_si128(pairs,8)));
        rgba += 16;
    }
    return 1;
}

static void input(spk_hdp *h, const uint8_t *pixels, int extent)
{
    for (int y = 0; y < extent; y++) for (int x = 0; x < extent; x++) {
        const uint8_t *rgba = pixels+(128*y+x)*4;
        int i = pixel(x,y), b = (rgba[2]-rgba[0])*8;
        int r = (rgba[0]-rgba[1])*8 + ((b+1)>>1);
        h->data[0][i] = gain((rgba[1]-128)*8+(r>>1),72090);
        h->data[1][i] = gain(-r,72090);
        h->data[2][i] = gain(b,72090);
        h->data[3][i] = gain((rgba[3]-128)*8,72090);
    }
}

/* Reject a legacy page as soon as any of the first 48 coefficients
 * differs. The 16x16 corner needs only two more pixels of overlap. */
int spk_hdp_corner(spk_hdp *h, const uint8_t *rgba, const uint8_t *src, size_t size, unsigned q)
{
    int16_t low[3][16];
    if (q < 30 || q > 254 || (q&1) || !spk_first_lp(h->vlc,src,size,q,low)) return 0;
    memset(h->data,0,sizeof h->data);
    input(h,rgba,20);
    return spatial(h,q,2) && !memcmp(low,h->plane.low,sizeof low);
}

size_t spk_hdp_encode(spk_hdp *h, const uint8_t *rgba, unsigned q, uint8_t *dst, size_t cap)
{
    if (q < 2 || q > 255) return 0;
    input(h,rgba,128);
    return spatial(h,q,1) ? spk_repack_q(h->vlc,&h->plane,dst,cap,q) : 0;
}
