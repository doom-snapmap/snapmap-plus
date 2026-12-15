/* A frame owns whole pages, optionally the file header and/or directory.
 * Neither the VLC model nor the entropy models cross a frame boundary. */
#include "snappack_internal.h"
#include "snappack_pyramid.h"
#include <intrin.h>

#define HEADER SPK_HEADER_BYTES
#define CELLS SPK_CELLS
#define TARGET (7u<<18)  /* 1.75 MiB */
#define SINGLE (16u<<20)
#define OPAQUE UINT32_MAX
#define STANDARD_PAGE 8u
#define COEFF_CODED(k) (1u<<(k))

typedef spk_directory directory;

/* Split before the first mip. Full-resolution pages keep the normal
 * independent coding. Leave room for the largest legal directory. */
static size_t mip_plan(const uint8_t *file, size_t size, spk_span **out, const spk_recipe_cache *cache)
{
    spk_board b;
    if (!spk_board_open(&b,file,size)) return 0;
    unsigned base = b.start[1], count = b.start[12];
    size_t capacity = 3+size/TARGET;
    spk_span *list = calloc(1,capacity*sizeof *list+count);
    if (!list) return 0;
    uint8_t *matches = (uint8_t *)(list+capacity);
    int hit = cache && cache->exchange(cache->context,base,count,matches,0);
    if ((!hit && !spk_pyramid_match(&b,matches)) || !memchr(matches+base,1,count-base)) {
        free(list);
        return 0;
    }
    if (!hit && cache) cache->exchange(cache->context,base,count,matches,1);
    size_t n = 0;
    if (size < SPK_SLICE) {
        list[0].size = size;
        list[0].first = base;
        list[0].pages = count-base;
        list[0].synth = matches;
    } else {
        for (unsigned i = 0; i < count; i++) {
            size_t pos = spk_u64(b.table+16*i);
            if (i == base || pos-list[n].offset >= (i < base ? TARGET : (20u<<20))) {
                list[n].size = pos-list[n].offset;
                n++;
                list[n].offset = pos;
                list[n].first = i;
                if (i >= base) list[n].synth = matches;
            }
            list[n].pages++;
        }
        list[n].size = size-list[n].offset;
    }
    *out = list;
    return n+1;
}

size_t spk_mega_plan(const uint8_t *file, size_t size, spk_span **out, const spk_recipe_cache *cache)
{
    directory d;
    if (!spk_locate(&d,file,size) || spk_u32(file+12) != 12 ||
        spk_u32(file+16) != 245760 || spk_u32(file+20) != 245760 ||
        spk_u32(file+40) != 512 || spk_u32(file+44) != 512) return 0;
    size_t mips = mip_plan(file,size,out,cache);
    if (mips) return mips;
    spk_span *list = calloc((size_t)d.count+1,sizeof *list);
    if (!list) return 0;
    /* Round to full batches for a ten-slot publisher. Balance on page
     * bytes, leaving the cheap, mostly empty index on the last slice. */
    size_t width = SPK_WORKERS*TARGET;
    size_t batches = (d.index+width/2)/width;
    size_t slices = size <= SINGLE ? 1 : SPK_WORKERS*(batches ? batches : 1);
    size_t pos = HEADER, n = 0;
    for (unsigned i = 0; i < d.count; i++) {
        const uint8_t *row = file+d.table+16*i;
        size_t len = spk_u64(row+8);
        if (pos != spk_u64(row) || !len || len > d.index-pos || len > SINGLE/2) {
            /* Unusual order, gaps or a different table format. Preserve
             * a small member whole. A large one takes the raw path. */
            if (size > SINGLE) { free(list); return 0; }
            list[0].first = OPAQUE;
            n = 0;
            break;
        }
        if (n+1 < slices && pos+len > d.index*(n+1)/slices && list[n].pages) {
            list[n].size = pos-list[n].offset;
            n++;
            list[n].offset = pos;
            list[n].first = i;
        }
        pos += len;
        list[n].pages++;
    }
    if (pos != d.index) {
        if (size > SINGLE) { free(list); return 0; }
        list[0].first = OPAQUE;
        list[0].pages = 0;
    }
    list[n].size = size-list[n].offset;
    *out = list;
    return n+1;
}

typedef struct {
    uint8_t *ptr;
    size_t pos, size;
} bytes;
static uint8_t *take(bytes *s, size_t n)
{
    if (n > s->size-s->pos) return NULL;
    s->pos += n;
    return s->ptr+s->pos-n;
}

static int append(bytes *s, const void *src, size_t n)
{
    uint8_t *p = take(s,n);
    if (!p) return 0;
    memcpy(p,src,n);
    return 1;
}

static int put_var(bytes *s, uint32_t x)
{
    do {
        uint8_t b = (uint8_t)((x&127) | (x>127 ? 128 : 0));
        if (!append(s,&b,1)) return 0;
        x >>= 7;
    } while (x);
    return 1;
}
static int get_var(bytes *s, uint32_t *x)
{
    *x = 0;
    for (int shift = 0; shift <= 28; shift += 7) {
        uint8_t *b = take(s,1);
        if (!b || (shift == 28 && *b > 15)) return 0;
        *x |= (*b&127u)<<shift;
        if (*b < 128) return 1;
    }
    return 0;
}

enum { DC, LP_MASK, LP_MAG, CBP, HP_RUN_MAG, HP_EXCESS, NANS };
enum { STRUCTURE = NANS, INDEX, VERBATIM, SIGNS, NSTREAMS };
static const unsigned contexts[NANS] = {31,60,73,60,160,7};
#define META (12+4*NSTREAMS)
#define PREFIX 1
#define TRAILER 2
#define LITERAL 4
typedef struct {
    spk_ans ans[NANS];
    bytes stream[NSTREAMS];
    spk_vlc *vlc;
    spk_plane plane;
    uint8_t check[65536];
    spk_workspace *work;
    const uint8_t *sign_input;
    size_t sign;
} frame;

static frame *begin_frame(spk_workspace *work)
{
    frame *f = calloc(1,sizeof *f);
    if (f) {
        f->work = work;
        if (!work->vlc) work->vlc = spk_vlc_new();
        f->vlc = work->vlc;
        if (!f->vlc) { free(f); return NULL; }
        for (int i = 0; i < NANS; i++) f->ans[i].contexts = contexts[i];
    }
    return f;
}
static void drop_frame(frame *f)
{
    for (int i = 0; i < NANS; i++) {
        while (f->ans[i].block) {
            spk_tokens *b = f->ans[i].block;
            f->ans[i].block = b->previous;
            free(b);
        }
    }
    for (int i = STRUCTURE; i < NSTREAMS; i++) free(f->stream[i].ptr);
    free(f);
}

static int reserve_plane(frame *f)
{
    const unsigned max_tokens[] = {256*3,512,3840*3,512,f->plane.used,f->plane.used*3};
    for (int i = 0; i < NANS; i++)
        if (!spk_reserve(f->ans+i,max_tokens[i])) return 0;
    return 1;
}

SPK_INLINE unsigned exchange(spk_ans *s, unsigned ctx, unsigned x, int encode)
{
    if (!encode) return spk_read(s,ctx);
    spk_emit(s,ctx,x);
    return x;
}

/* 255 escapes to a full magnitude. The auxiliary alphabet belongs
 * to the stream, independent of channel and subband. */
SPK_INLINE unsigned magnitude(spk_ans *s, unsigned ctx, unsigned x, int encode)
{
    unsigned v = exchange(s,ctx,x < 255 ? x : 255,encode);
    if (v != 255) return v;
    unsigned hi = exchange(s,s->contexts-1,x>>8,encode);
    unsigned lo = exchange(s,s->contexts-1,x&255,encode);
    return (hi<<8) | lo;
}

SPK_INLINE unsigned signbit_io(frame *f, unsigned bit, int encode)
{
    size_t pos = f->sign++;
    bytes *s = f->stream+SIGNS;
    if ((pos>>3) >= s->size) { f->ans[DC].error = 1; return 0; }
    if (!encode) return (f->sign_input[pos>>3]>>(pos&7))&1;
    s->ptr[pos>>3] |= (uint8_t)(bit<<(pos&7));
    return bit;
}

static int activity(unsigned n)
{
    return (n>0)+(n>3)+(n>10)+(n==16);
}

/* LP order groups subbands of similar energy. CBP density predicts
 * both the LP occupancy and the HP zero-run and magnitude distribution.
 * A joint symbol carries small HP magnitudes. Only the long tail needs
 * a second stream. Every nonzero has exactly one separate sign bit. */
SPK_INLINE int coefficients(frame *f, int plane, int encode)
{
    static const uint8_t order[] = {0,1,4,5,2,8,6,9,3,12,10,7,13,11,14,15};
    unsigned prev[4] = {0}, at = 0;
    spk_plane *p = &f->plane;
    spk_ans *s = f->ans;
    if (encode && !reserve_plane(f)) return 0;
    for (int m = 0; m < 256; m++) {
        unsigned k = m&3, g = plane*2 + (k==3);
        int16_t *a = p->low[m];
        unsigned ctx = (g*5 + prev[k])*2;
        unsigned map = exchange(s+CBP,ctx,encode ? p->cbp[m]&255 : 0,encode);
        map |= exchange(s+CBP,ctx+1,encode ? p->cbp[m]>>8 : 0,encode)<<8;
        if (!encode) p->cbp[m] = (uint16_t)map;
        unsigned pop = __popcnt(map), act = prev[k] = activity(pop);
        ctx = g*5+act;
        unsigned dc = magnitude(s+DC,ctx,encode ? abs(a[0]) : 0,encode);
        if (dc > 32767) return 0;
        if (dc) {
            unsigned neg = signbit_io(f,encode && a[0]<0,encode);
            if (!encode) a[0] = (int16_t)(neg ? -(int)dc : (int)dc);
        } else if (!encode) a[0] = 0;
        unsigned mask = 0;
        if (encode) for (int j = 1; j < 16; j++) mask |= (a[order[j]]!=0)<<(j-1);
        else memset(a+1,0,30);
        unsigned low = exchange(s+LP_MASK,ctx*2,mask&255,encode);
        unsigned energy = __popcnt(low);
        unsigned lpctx = g*5 + (energy>0)+(energy>3)+(energy>5)+(energy>7);
        mask = low | (exchange(s+LP_MASK,lpctx*2+1,mask>>8,encode)<<8);
        unsigned weight = __popcnt(mask) + act*2;
        unsigned magctx = g*3 + (weight>6)+(weight>13);
        if (mask >= 32768) return 0;
        for (; mask; mask &= mask-1) {
            unsigned long j;
            _BitScanForward(&j,mask);
            int16_t *x = a + order[j+1];
            unsigned band = (j>=2)+(j>=5)+(j>=9);
            unsigned mag = magnitude(s+LP_MAG,magctx*4+band,encode ? abs(*x)-1 : 0,encode);
            if (mag >= 32767) return 0;
            unsigned neg = signbit_io(f,encode && *x<0,encode);
            if (!encode) *x = (int16_t)(neg ? -(int)(mag+1) : (int)(mag+1));
        }
        unsigned recent = pop + energy*2;
        for (unsigned block = 0; block < pop; block++) {
            unsigned pos = 0, first = at;
            unsigned density = (recent>6)+(recent>11)+(recent>16)+(recent>21)+(recent>26)+(recent>31)+(recent>40);
            unsigned base = ((k==3)*8+density)*10;
            for (;;) {
                unsigned z = encode ? p->hp[at] : 0;
                unsigned m1 = z>>6;
                /* Merge pairs early in the block. The last few positions
                 * have distinct run limits and benefit from separate models. */
                unsigned runctx = base + (pos < 10 ? (pos+1)/2 : pos-5);
                unsigned t = exchange(s+HP_RUN_MAG,runctx,(z&31) | ((m1<4 ? m1 : 4)<<5),encode);
                if (t >= 160) return 0;
                unsigned mag = t>>5;
                if (mag == 4) mag += magnitude(s+HP_EXCESS,g,m1-4,encode);
                pos += 1+(t&15);
                if (mag > 1023 || pos > 15 || (pos == 15 && !(t&16))) return 0;
                unsigned sign = signbit_io(f,(z>>5)&1,encode);
                if (!encode) p->hp[at] = (uint16_t)((mag<<6) | (sign<<5) | (t&31));
                at++;
                if (t&16) break;
            }
            unsigned n = at-first;
            recent = (recent + 6*n + pop/2)/2;
        }
    }
    for (int i = 0; i < NANS; i++) if (s[i].error) return 0;
    if (encode && p->used != at) return 0;
    p->used = at;
    return 1;
}

static const uint8_t standard[16] = {30,30,30,4,0,0,0,0,0,0,0,0,0,0,96,255};
static int encode_page(frame *f, const uint8_t *page, size_t len)
{
    bytes *meta = f->stream+STRUCTURE, *raw = f->stream+VERBATIM;
    uint8_t *mode = take(meta,1);
    if (!mode) return 0;
    *mode = 0;
    if (len < 16 || memcmp(page,standard,4) || memcmp(page+10,standard+10,6) ||
        len != 16u + (page[4]*256+page[5]) + (page[6]*256+page[7]) + (page[8]*256+page[9]))
        return put_var(meta,(unsigned)len) && append(raw,page,len);
    *mode = STANDARD_PAGE;
    const uint8_t *src = page+16;
    for (int k = 0; k < 3; k++) {
        size_t n = page[4+k*2]*256 + page[5+k*2];
        if (spk_unpack(f->vlc,&f->plane,src,n) &&
            spk_repack(f->vlc,&f->plane,f->check,sizeof f->check) == n && !memcmp(f->check,src,n)) {
            if (!coefficients(f,k,1)) return 0;
            *mode |= COEFF_CODED(k);
        } else if (!put_var(meta,(unsigned)n) || !append(raw,src,n)) return 0;
        src += n;
    }
    return 1;
}

static int copy_literal(frame *f, bytes *out, size_t max)
{
    uint32_t n;
    if (!get_var(f->stream+STRUCTURE,&n) || n > max) return 0;
    const uint8_t *p = take(f->stream+VERBATIM,n);
    return p && append(out,p,n);
}

static int decode_page(frame *f, bytes *out)
{
    const uint8_t *mode = take(f->stream+STRUCTURE,1);
    if (!mode) return 0;
    if (!*mode) return copy_literal(f,out,out->size-out->pos);
    uint8_t *page = take(out,16);
    if (!page || (*mode&248) != STANDARD_PAGE) return 0;
    memcpy(page,standard,16);
    for (int k = 0; k < 3; k++) {
        size_t start = out->pos;
        if (*mode & COEFF_CODED(k)) {
            if (!coefficients(f,k,0)) return 0;
            size_t n = spk_repack(f->vlc,&f->plane,out->ptr+start,out->size-start);
            if (!n) return 0;
            out->pos += n;
        } else if (!copy_literal(f,out,65535)) return 0;
        size_t n = out->pos-start;
        page[4+k*2] = (uint8_t)(n>>8);
        page[5+k*2] = (uint8_t)n;
    }
    return 1;
}

/* Cell bitmap plus signed deltas from the expected successor. Tables
 * for pages in this slice are implicit. Earlier slices are unavailable
 * on independent decode, so their lengths travel in the final slice. */
#define BITMAP ((CELLS+7)/8)
static int encode_index(bytes *s, const uint8_t *file, directory d, unsigned first)
{
    uint8_t *map = take(s,BITMAP);
    if (!map) return 0;
    memset(map,0,BITMAP);
    uint32_t next = 0;
    for (unsigned i = 0; i < CELLS; i++) {
        uint32_t x = spk_u32(file+d.index+4*i);
        if (x == UINT32_MAX) continue;
        map[i>>3] |= 1<<(i&7);
        uint32_t delta = x-next;
        if (!put_var(s,(delta<<1) ^ (0u-(delta>>31)))) return 0;
        next = x+1;
    }
    for (unsigned i = 0; i < first; i++) {
        unsigned n = (unsigned)spk_u64(file+d.table+16*i+8);
        uint8_t *p = take(s,2);
        if (!p) return 0;
        spk_put16(p,n < 65535 ? n : 65535);
        if (n >= 65535 && !put_var(s,n)) return 0;
    }
    return 1;
}

static int decode_index(bytes *s, uint8_t *index, unsigned first, uint64_t *offset)
{
    const uint8_t *map = take(s,BITMAP);
    if (!map) return 0;
    uint32_t next = 0;
    memset(index,255,CELLS*4);
    for (unsigned i = 0; i < CELLS; i++) if ((map[i>>3]>>(i&7))&1) {
        uint32_t d;
        if (!get_var(s,&d)) return 0;
        uint32_t x = next + ((d>>1) ^ (0u-(d&1)));
        spk_put32(index+4*i,x);
        next = x+1;
    }
    *offset = HEADER;
    for (unsigned i = 0; i < first; i++) {
        uint8_t *row = index+CELLS*4+16*i;
        const uint8_t *p = take(s,2);
        if (!p) return 0;
        uint32_t n = spk_u16(p);
        if (n == 65535 && !get_var(s,&n)) return 0;
        spk_put64(row,*offset);
        spk_put64(row+8,n);
        *offset += n;
    }
    return 1;
}

static size_t seal(frame *f, uint8_t *dst, size_t cap)
{
    size_t pos = META;
    for (int i = 0; i < NSTREAMS; i++) {
        size_t n = 0;
        bytes *b = f->stream+i;
        if (i < NANS) {
            n = spk_ans_pack(f->work,f->ans+i,dst+pos,cap-pos);
            if (!n) return 0;
        } else if (i == SIGNS) {
            n = (f->sign+7)/8;
            if (n > cap-pos) return 0;
            memcpy(dst+pos,b->ptr,n);
        } else if (b->pos) {
            n = spk_zpack(f->work,b->ptr,b->pos,dst+pos,cap-pos);
            if (!n) return 0;
        }
        spk_put32(dst+12+4*i,(unsigned)n);
        pos += n;
    }
    return pos;
}

static int open_streams(frame *f, const uint8_t *src, size_t size, size_t raw, unsigned pages)
{
    /* One arena per reader. Every model overwrites all slots, including
     * empty contexts, before any symbols from this frame are used. */
    if (!f->work->lookup) {
        size_t slots = 0;
        for (int i = 0; i < NANS; i++) slots += contexts[i]*SPK_SLOTS;
        f->work->lookup = malloc(slots*sizeof(uint32_t));
        if (!f->work->lookup) return 0;
    }
    uint32_t *lookup = f->work->lookup;
    size_t pos = META;
    for (int i = 0; i < NSTREAMS; i++) {
        size_t n = spk_u32(src+12+4*i);
        if (n > size-pos) return 0;
        bytes *b = f->stream+i;
        if (i < NANS) {
            f->ans[i].lookup = lookup;
            lookup += contexts[i]*SPK_SLOTS;
            if (!spk_ans_open(f->work,f->ans+i,src+pos,n)) return 0;
        } else if (i == SIGNS) {
            f->sign_input = src+pos;
            b->size = n;
        } else if (n) {
            size_t max = i == STRUCTURE ? HEADER+pages*16 : i == INDEX ? BITMAP+12*CELLS : raw;
            b->ptr = spk_zopen(f->work,src+pos,n,max,&b->size);
            if (!b->ptr) return 0;
        } else {
            b->ptr = malloc(1);
            if (!b->ptr) return 0;
        }
        pos += n;
    }
    return pos == size;
}

/* Delta-transform an atypical page table reversibly. The rest of
 * the slice, including gaps and any unrecognized fields, stays intact. */
static void delta_rows(uint8_t *file, size_t size, unsigned rows, int encode)
{
    uint64_t prev = HEADER;
    for (uint8_t *r = file+size-16*rows; r < file+size; r+=16) {
        uint64_t x = spk_u64(r);
        spk_put64(r,encode ? x-prev : x+prev);
        prev = (encode ? x : x+prev)+spk_u64(r+8);
    }
}

/* Recipes have one bit per mip and only the unmarked pages as literals.
 * The final directory carries sizes as well as the cell permutation. */
#define SYNTH_MIP 8u
#define RECIPE 24u

static size_t encode_recipe(spk_workspace *w, const uint8_t *file, size_t size, directory d,
                            const spk_span *span, uint8_t *dst, size_t cap)
{
    unsigned first = span->first, count = span->pages;
    if (!first || !count || first >= d.count || count > d.count-first || cap <= RECIPE) return 0;
    size_t base = spk_u64(file+d.table+16*first);
    if (base >= d.index || (span->offset && span->offset != base)) return 0;
    unsigned flags = SYNTH_MIP;
    bytes out = {dst,RECIPE,cap};
    size_t mask_bytes = (count+7)/8;
    uint8_t *mask = take(&out,mask_bytes);
    if (!mask) return 0;
    memset(mask,0,mask_bytes);
    size_t nested = 0, directory_bytes = 0;
    if (!span->offset) {
        if (span->size != size || size > SPK_SLICE) return 0;
        flags |= PREFIX;
        spk_span prefix = {0,base,0,first,SPK_MOD_MEGA2};
        nested = spk_encode_ctx(w,file,size,&prefix,dst+out.pos,cap-out.pos);
        if (!nested) return 0;
        out.pos += nested;
    }
    size_t pos = base;
    for (unsigned i = 0; i < count; i++) {
        const uint8_t *row = file+d.table+16*(first+i);
        size_t len = spk_u64(row+8);
        if (spk_u64(row) != pos || len > d.index-pos) return 0;
        if (span->synth[first+i]) mask[i>>3] |= (uint8_t)(1u<<(i&7));
        else if (!append(&out,file+pos,len)) return 0;
        pos += len;
    }
    if (first+count == d.count) {
        if (pos != d.index || span->offset+span->size != size) return 0;
        flags |= TRAILER;
        bytes idx = {NULL,0,BITMAP+12*CELLS};
        idx.ptr = malloc(idx.size);
        if (!idx.ptr) return 0;
        if (encode_index(&idx,file,d,d.count))
            directory_bytes = spk_zpack(w,idx.ptr,idx.pos,dst+out.pos,cap-out.pos);
        free(idx.ptr);
        if (!directory_bytes) return 0;
        out.pos += directory_bytes;
    } else if (pos != span->offset+span->size) return 0;
    spk_put32(dst,flags);
    spk_put32(dst+4,first);
    spk_put32(dst+8,count);
    spk_put32(dst+12,(unsigned)nested);
    spk_put32(dst+16,nested ? (unsigned)base : 0);
    spk_put32(dst+20,(unsigned)directory_bytes);
    return out.pos;
}

int spk_is_mip(const uint8_t *src, size_t stored)
{
    return stored >= 44 && src[5] == SPK_MOD_MEGA2 && (spk_u32(src+40)&SYNTH_MIP);
}

/* Park literal exceptions contiguously at the end of the span, before
 * the directory. This also works when the directory arrives last. No
 * decoded bytes are trusted until the complete recipe passes finish. */
spk_mip_part *spk_mip_stage(spk_workspace *w, const uint8_t *src, size_t stored,
                            uint8_t *dst, size_t raw, size_t offset)
{
    if (offset > SIZE_MAX-raw || !dst || !spk_header_valid(src,stored,raw) || !spk_is_mip(src,stored) ||
        stored <= 40+RECIPE || spk_u16(src+24) != 1 || spk_u16(src+26) != RECIPE+8) return NULL;
    unsigned flags = spk_u32(src+40), first = spk_u32(src+44), count = spk_u32(src+48);
    size_t nested = spk_u32(src+52), base = spk_u32(src+56), idx = spk_u32(src+60);
    if (flags > (SYNTH_MIP|PREFIX|TRAILER) || !first || first >= CELLS || !count ||
        count > CELLS-first || count > raw/16 || !!(flags&PREFIX) != !offset ||
        !!idx != !!(flags&TRAILER) || !!base != !offset || !!nested != !offset) return NULL;
    size_t n = (count+7)/8, pos = 40+RECIPE+n;
    const uint8_t *mask = src+40+RECIPE;
    if (pos > stored || nested > stored-pos || idx > stored-pos-nested ||
        ((count&7) && mask[n-1]>>(count&7))) return NULL;
    size_t trail = idx ? 4*CELLS+16*(first+count) : 0;
    size_t literal = stored-pos-nested-idx;
    if (base > raw || trail > raw-base || literal > raw-base-trail) return NULL;
    if (nested && (!(flags&TRAILER) || nested <= 40 || src[pos+5] != SPK_MOD_MEGA2 ||
                   spk_is_mip(src+pos,nested) || !spk_decode_ctx(w,src+pos,nested,dst,base))) return NULL;
    if (idx) {
        bytes index = {0};
        uint64_t end;
        index.ptr = spk_zopen(w,src+stored-idx,idx,BITMAP+12*CELLS,&index.size);
        if (!index.ptr) return NULL;
        int ok = decode_index(&index,dst+raw-trail,first+count,&end) &&
                 index.pos == index.size && end == offset+raw-trail;
        free(index.ptr);
        if (!ok) return NULL;
    }
    spk_mip_part *part = calloc(1,sizeof *part+n);
    if (part) {
        part->offset = offset;
        part->base = base;
        part->raw = raw;
        part->skip = raw-trail-literal;
        part->first = first;
        part->count = count;
        part->flags = flags;
        part->crc = spk_u32(src+36);
        memcpy(part->mask,mask,n);
        memcpy(dst+part->skip,src+pos+nested,literal);
    }
    return part;
}

/* A malformed header must never steer a directory read into an
 * unverified range still being written by another thread. */
unsigned spk_mip_base(const uint8_t *file, size_t size, const spk_mip_part *last)
{
    directory d;
    spk_board b;
    if (!last || !(last->flags&TRAILER) || last->offset >= size || last->raw != size-last->offset ||
        last->skip > last->raw || !spk_locate(&d,file,size) || d.index < last->offset+last->skip ||
        d.count != last->first+last->count || !spk_board_open(&b,file,size)) return 0;
    return b.start[1];
}

int spk_mip_finish(uint8_t *file, size_t size, const spk_mip_part *parts)
{
    return spk_mip_stream(file,size,parts,NULL,NULL);
}

int spk_mip_stream(uint8_t *file, size_t size, const spk_mip_part *parts, spk_wait_fn wait, void *context)
{
    spk_board b;
    if (!parts || !spk_board_open(&b,file,size)) return 0;
    unsigned first = b.start[1], count = b.start[12];
    uint8_t *matches = calloc(count,1);
    if (!matches) return 0;
    int ok = 0;
    for (const spk_mip_part *p = parts; p; p = p->next) {
        if (first != p->first || !p->count || p->count > count-first || p->offset >= size ||
            p->raw > size-p->offset || p->skip > p->raw) goto done;
        size_t start = spk_u64(b.table+16*first), at = p->offset+p->skip;
        if (p->base > p->skip || start != p->offset+p->base) goto done;
        unsigned next = first+p->count;
        int last = next == count;
        size_t end = last ? (size_t)(b.index-file) : spk_u64(b.table+16*next);
        if (last != !!(p->flags&TRAILER) || last != !p->next ||
            p->offset+p->raw != (last ? size : end) || at > end) goto done;
        for (unsigned i = first; i < next; i++) {
            unsigned j = i-first;
            matches[i] = (p->mask[j>>3]>>(j&7))&1;
            if (!matches[i]) {
                size_t dest = spk_u64(b.table+16*i), len = spk_u64(b.table+16*i+8);
                if (dest > at || len > end-at) goto done;
                memmove(file+dest,file+at,len);
                at += len;
            }
        }
        if (at != end) goto done;
        first = next;
    }
    if (!spk_pyramid_restore(&b,file,matches,wait,context)) goto done;
    for (const spk_mip_part *p = parts; p; p = p->next)
        if (spk_crc(file+p->offset,p->raw) != p->crc) goto done;
    ok = 1;
done:
    free(matches);
    return ok;
}

size_t spk_mega_encode(spk_workspace *work, const uint8_t *file, size_t size, const spk_span *span, uint8_t *dst, size_t cap,
                       unsigned *streams, unsigned *meta)
{
    directory d;
    unsigned first = span->first, count = span->pages;
    size_t len = span->size, result = 0;
    if (cap <= META || !spk_locate(&d,file,size)) return 0;
    if (span->synth) {
        *streams = 1;
        *meta = RECIPE;
        return encode_recipe(work,file,size,d,span,dst,cap);
    }
    if (first != OPAQUE && (first > d.count || count > d.count-first)) return 0;
    if (first == OPAQUE && (span->offset || len != size)) return 0;
    unsigned flags = (!span->offset ? PREFIX : 0) | (span->offset+len == size ? TRAILER : 0);
    frame *f = begin_frame(work);
    if (!f) return 0;
    bytes *m = f->stream+STRUCTURE, *idx = f->stream+INDEX, *lit = f->stream+VERBATIM;
    m->size = HEADER+count*16;
    idx->size = flags&TRAILER ? BITMAP+5*CELLS+7*first : 1;
    lit->size = len;
    m->ptr = malloc(m->size);
    idx->ptr = malloc(idx->size);
    lit->ptr = malloc(len);
    /* Sign bits use less than half the plane bytes on this profile.
     * signbit_io bounds every access and declines atypical inputs. */
    f->stream[SIGNS].size = (len+1)/2;
    f->stream[SIGNS].ptr = calloc(f->stream[SIGNS].size,1);
    if (!m->ptr || !idx->ptr || !lit->ptr || !f->stream[SIGNS].ptr) goto done;
    if (first != OPAQUE) {
        size_t pos = span->offset;
        if (flags&PREFIX) {
            if (!append(m,file,HEADER)) goto done;
            pos += HEADER;
        }
        for (unsigned i = first; i < first+count; i++) {
            const uint8_t *row = file+d.table+16*i;
            size_t n = spk_u64(row+8);
            if (pos > d.index || spk_u64(row) != pos || n > d.index-pos ||
                !encode_page(f,file+pos,n)) goto done;
            pos += n;
        }
        if (flags&TRAILER) {
            if (pos != d.index || first+count != d.count || !encode_index(idx,file,d,first)) goto done;
        } else if (pos != span->offset+len) goto done;
        spk_put32(dst,flags);
        spk_put32(dst+4,first);
        spk_put32(dst+8,count);
        result = seal(f,dst,cap);
    }
    /* An incompressible frame need not disqualify its neighbours.
     * The transfer layer applies the savings gate to the complete file. */
    if (!result || result >= len+12) {
        unsigned rows = first == OPAQUE ? d.count : 0;
        memcpy(lit->ptr,file+span->offset,len);
        delta_rows(lit->ptr,len,rows,1);
        spk_put32(dst,LITERAL);
        spk_put32(dst+4,rows);
        size_t n = spk_zpack(work,lit->ptr,len,dst+12,cap-12);
        if (n && n < len) spk_put32(dst+8,1);
        else {
            if (len > cap-12) { result = 0; goto done; }
            spk_put32(dst+8,0);
            memcpy(dst+12,lit->ptr,len);
            n = len;
        }
        *streams = 1;
        *meta = 12;
        result = n+12;
    } else {
        *streams = NSTREAMS;
        *meta = META;
    }
done:
    drop_frame(f);
    return result;
}

int spk_mega_decode(spk_workspace *work, const uint8_t *src, size_t size, uint8_t *dst, size_t raw, unsigned streams, unsigned meta)
{
    if (size < 12) return 0;
    unsigned flags = spk_u32(src), first = spk_u32(src+4), count = spk_u32(src+8);
    if (flags == LITERAL) {
        if (streams != 1 || meta != 12 || first > raw/16 || count > 1) return 0;
        if (count) {
            if (!spk_zdecode(work,src+12,size-12,dst,raw)) return 0;
        } else {
            if (size-12 != raw) return 0;
            memcpy(dst,src+12,raw);
        }
        delta_rows(dst,raw,first,0);
        return 1;
    }
    if (size < META || streams != NSTREAMS || meta != META || flags > 3 ||
        first > CELLS || count > CELLS-first || count > raw) return 0;
    size_t trail = flags&TRAILER ? CELLS*4+(first+count)*16 : 0;
    if (trail > raw) return 0;
    bytes out = {dst,0,raw-trail};
    frame *f = begin_frame(work);
    int ok = 0;
    uint64_t offset = 0;
    if (!f) return 0;
    if (!open_streams(f,src,size,raw,count)) goto done;
    if (flags&PREFIX) {
        const uint8_t *header = take(f->stream+STRUCTURE,HEADER);
        if (!header || !append(&out,header,HEADER)) goto done;
    }
    if (trail && !decode_index(f->stream+INDEX,dst+out.size,first,&offset)) goto done;
    for (unsigned i = 0; i < count; i++) {
        size_t start = out.pos;
        if (!decode_page(f,&out) || start == out.pos) goto done;
        if (trail) {
            uint8_t *row = dst+out.size+CELLS*4+(first+i)*16;
            spk_put64(row,offset);
            spk_put64(row+8,out.pos-start);
            offset += out.pos-start;
        }
    }
    for (int i = 0; i < NANS; i++) {
        if (f->ans[i].next != f->ans[i].end || f->ans[i].error) goto done;
        for (unsigned k = 0; k < 4; k++) if (f->ans[i].state[k] != 65536) goto done;
    }
    for (int i = STRUCTURE; i < SIGNS; i++) if (f->stream[i].pos != f->stream[i].size) goto done;
    ok = out.pos == out.size && (f->sign+7)/8 == f->stream[SIGNS].size;
done:
    drop_frame(f);
    return ok;
}
