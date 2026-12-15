/* SnapPack v1. Little-endian Windows x64, one independently verified slice. */
#include "snappack_internal.h"
#include "../third_party/zstd/zstd.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

/* Shared read-only after InitOnce. IEEE CRC-32, not the CRC32C instruction. */
static uint32_t table[4][256];
typedef struct { uint32_t multiplier, shift; } reciprocal;
static reciprocal divisors[SPK_SLOTS+1];
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_tables(PINIT_ONCE unused, PVOID arg, PVOID *ctx)
{
    (void)unused; (void)arg; (void)ctx;
    for (unsigned i = 0; i < 256; i++) {
        uint32_t x = i;
        for (int j = 0; j < 8; j++) x = (x>>1) ^ ((0u-(x&1)) & 0xedb88320u);
        table[0][i] = x;
    }
    for (unsigned j = 1; j < 4; j++) for (unsigned i = 0; i < 256; i++) {
        uint32_t x = table[j-1][i];
        table[j][i] = table[0][x&255] ^ (x>>8);
    }
    for (unsigned f = 1, shift = 0; f <= SPK_SLOTS; f++) {
        if ((1u<<shift) < f) shift++;
        divisors[f].shift = shift;
        divisors[f].multiplier = (uint32_t)(((1ull<<(32+shift))+f-1)/f);
    }
    return TRUE;
}

/* M = ceil(2^(32+s)/f), s = ceil(log2(f)). M has an implicit high bit.
 * Rounding adds less than 2^-s <= 1/f to x/f for every uint32_t x.
 * Even remainder f-1 cannot carry. Keep the 33-bit addition wide. */
SPK_INLINE uint32_t divide(uint32_t x, reciprocal d)
{
    return (uint32_t)((x + (((uint64_t)x*d.multiplier)>>32)) >> d.shift);
}

uint32_t spk_quotient(uint32_t state, unsigned frequency)
{
    InitOnceExecuteOnce(&once,init_tables,NULL,NULL);
    return divide(state,divisors[frequency]);
}

uint32_t spk_crc(const uint8_t *p, size_t n)
{
    uint32_t c = ~0u;
    while (n >= 4) {
        c ^= spk_u32(p);
        c = table[3][c&255] ^ table[2][(c>>8)&255] ^ table[1][(c>>16)&255] ^ table[0][c>>24];
        p += 4;
        n -= 4;
    }
    while (n--) c = table[0][(c^*p++)&255] ^ (c>>8);
    return ~c;
}

void spk_release(spk_workspace *work)
{
    ZSTD_freeCCtx(work->encoder);
    ZSTD_freeDCtx(work->decoder);
    free(work->vlc);
    free(work->lookup);
    free(work->temp);
    free(work->candidate);
    memset(work,0,sizeof *work);
}

static int scratch(spk_workspace *work, size_t n)
{
    if (work->capacity < n) {
        free(work->temp);
        work->temp = malloc(n);
        work->capacity = work->temp ? n : 0;
    }
    return work->temp != NULL;
}

void spk_transpose(const uint8_t *src, uint8_t *dst, size_t count, size_t stride, int inverse)
{
    /* Tile wide vertex columns to keep the strided side in cache. */
    for (size_t first = 0; first < count; first += 512) {
        size_t end = first+512 < count ? first+512 : count;
        for (size_t k = 0; k < stride; k++) {
            if (inverse) for (size_t i = first; i < end; i++) dst[i*stride+k] = src[k*count+i];
            else for (size_t i = first; i < end; i++) dst[k*count+i] = src[i*stride+k];
        }
    }
}

static spk_filter *const filters[] = {NULL,NULL,spk_bimage,spk_geom,spk_anim,spk_audio};

size_t spk_plan(const uint8_t *file, size_t size, spk_span **out)
{
    return spk_plan_cached(file,size,out,NULL);
}

size_t spk_plan_cached(const uint8_t *file, size_t size, spk_span **out, const spk_recipe_cache *cache)
{
    *out = NULL;
    if (!file || size < 8) return 0;
    if (spk_u32(file) == 0xa63fbb21 && spk_u32(file+4) == 2) {
        size_t count = spk_mega_plan(file,size,out,cache);
        for (size_t i = 0; i < count; i++) (*out)[i].module = SPK_MOD_MEGA2;
        return count;
    }
    if (spk_be32(file+4) == 0x074d4942) return spk_bimage_plan(file,size,out);
    if (size > SPK_SLICE/2) return 0;
    for (unsigned m = SPK_MOD_GEOM; m <= SPK_MOD_AUDIO; m++) {
        spk_span span = {0};
        span.size = size;
        span.module = m;
        if (filters[m](file,NULL,size,0,&span)) {
            *out = malloc(sizeof span);
            if (!*out) return 0;
            **out = span;
            return 1;
        }
    }
    return 0;
}

size_t spk_encode_ctx(spk_workspace *work, const uint8_t *file, size_t size, const spk_span *span,
                      uint8_t *dst, size_t cap)
{
    unsigned streams = 1, meta = 0;
    if (!file || !span || !dst || !span->size || span->size > SPK_SLICE ||
        span->offset > size || span->size > size-span->offset || cap <= 40) return 0;
    InitOnceExecuteOnce(&once,init_tables,NULL,NULL);
    if (cap > SPK_SLICE) cap = SPK_SLICE;
    size_t n;
    unsigned m = span->module;
    if (m == SPK_MOD_MEGA2) {
        n = spk_mega_encode(work,file,size,span,dst+40,cap-40,&streams,&meta);
    } else {
        if (m < SPK_MOD_BIMAGE || m > SPK_MOD_AUDIO || !scratch(work,span->size)) return 0;
        const uint8_t *src = file+span->offset;
        memcpy(work->temp,src,span->size);
        if (!filters[m](src,work->temp,span->size,0,span)) return 0;
        if (m == SPK_MOD_BIMAGE && span->columns) {
            if (cap <= 48) return 0;
            meta = 8;
            spk_put16(dst+40,span->format);
            spk_put16(dst+42,span->prefix);
            spk_put32(dst+44,span->columns);
        }
        n = spk_zpack(work,work->temp,span->size,dst+40+meta,cap-40-meta);
        if (n) n += meta;
    }
    if (!n) return 0;
    memcpy(dst,"SPK1",4);
    dst[4] = 1;
    dst[5] = (uint8_t)m;
    spk_put16(dst+6,0);
    spk_put64(dst+8,span->size);
    spk_put64(dst+16,n+8);
    spk_put16(dst+24,streams);
    spk_put16(dst+26,meta+8);
    spk_put32(dst+28,spk_crc(dst,28));
    spk_put32(dst+36,spk_crc(file+span->offset,span->size));
    spk_put32(dst+32,spk_crc(dst+36,n+4));
    return n+40;
}

int spk_header_valid(const uint8_t *src, size_t stored, size_t raw)
{
    InitOnceExecuteOnce(&once,init_tables,NULL,NULL);
    if (!src || stored <= 40 || stored > SPK_SLICE || !raw || raw > SPK_SLICE ||
        memcmp(src,"SPK1",4) || src[4] != 1 || spk_u16(src+6) || spk_u64(src+8) != raw ||
        spk_u64(src+16) != stored-32 || spk_u32(src+28) != spk_crc(src,28) ||
        spk_u32(src+32) != spk_crc(src+36,stored-36)) return 0;
    return 1;
}

int spk_decode_ctx(spk_workspace *work, const uint8_t *src, size_t stored, uint8_t *dst, size_t raw)
{
    if (!dst || !spk_header_valid(src,stored,raw)) return 0;
    if (spk_is_mip(src,stored)) {
        spk_mip_part *part = spk_mip_stage(work,src,stored,dst,raw,0);
        int ok = part && spk_mip_finish(dst,raw,part);
        free(part);
        return ok;
    }
    unsigned m = src[5], streams = spk_u16(src+24), meta = spk_u16(src+26)-8;
    if (meta >= stored-40) return 0;
    if (m == SPK_MOD_MEGA2) {
        if (!spk_mega_decode(work,src+40,stored-40,dst,raw,streams,meta)) return 0;
    } else {
        spk_span span = {0};
        if (m < SPK_MOD_BIMAGE || m > SPK_MOD_AUDIO || streams != 1 || raw > SPK_SLICE/2) return 0;
        if (meta) {
            if (m != SPK_MOD_BIMAGE || meta != 8) return 0;
            span.format = spk_u16(src+40);
            span.prefix = spk_u16(src+42);
            span.columns = spk_u32(src+44);
            if (!span.columns) return 0;
        }
        if (!scratch(work,raw) || !spk_zdecode(work,src+40+meta,stored-40-meta,work->temp,raw)) return 0;
        memcpy(dst,work->temp,raw);
        if (!filters[m](work->temp,dst,raw,1,&span)) return 0;
    }
    return spk_u32(src+36) == spk_crc(dst,raw);
}

size_t spk_encode(const uint8_t *file, size_t size, const spk_span *span, uint8_t *dst, size_t cap)
{
    spk_workspace work = {0};
    size_t n = spk_encode_ctx(&work,file,size,span,dst,cap);
    spk_release(&work);
    return n;
}

size_t spk_saving_limit(size_t size)
{
    /* Largest integer strictly below 19*size/20 without overflow. */
    return size ? size-1-size/20 : 0;
}

size_t spk_best(spk_workspace *work, const uint8_t *data, size_t size, uint8_t *dst,
                size_t limit, int mega, int *filtered)
{
    *filtered = 0;
    /* Zstandard can need more working space than its final frame size.
     * A one-byte win must not depend on the rival's output capacity. */
    size_t cap = ZSTD_compressBound(size)+48;
    if (work->candidate_capacity < cap) {
        free(work->candidate);
        work->candidate = malloc(cap);
        work->candidate_capacity = work->candidate ? cap : 0;
    }
    spk_span *plan = NULL;
    size_t count = spk_plan_cached(data,size,&plan,work->recipes);
    if (mega && (count != 1 || plan->module != SPK_MOD_MEGA2)) {
        free(plan);
        return 0;
    }
    if (!work->candidate) {
        free(plan);
        return spk_zpack(work,data,size,dst,limit);
    }
    size_t best = spk_zpack(work,data,size,work->candidate,cap);
    if (!best || best > limit) best = 0;
    else memcpy(dst,work->candidate,best);
    if (count == 1 && (plan->module == SPK_MOD_MEGA2) == mega) {
        size_t n = spk_encode_ctx(work,data,size,plan,work->candidate,cap);
        if (n && n <= limit && (!best || n < best)) {
            memcpy(dst,work->candidate,n);
            best = n;
            *filtered = 1;
        }
    }
    free(plan);
    return best;
}

int spk_decode(const uint8_t *src, size_t stored, uint8_t *dst, size_t raw)
{
    spk_workspace work = {0};
    int ok = spk_decode_ctx(&work,src,stored,dst,raw);
    spk_release(&work);
    return ok;
}

size_t spk_zpack(spk_workspace *work, const void *data, size_t len, uint8_t *out, size_t cap)
{
    if (!work->encoder && !(work->encoder = ZSTD_createCCtx())) return 0;
    size_t n = ZSTD_compressCCtx(work->encoder,out,cap,data,len,1);
    return ZSTD_isError(n) ? 0 : n;
}

int spk_zdecode(spk_workspace *work, const uint8_t *src, size_t stored, uint8_t *out, size_t raw)
{
    if (!work->decoder && !(work->decoder = ZSTD_createDCtx())) return 0;
    return ZSTD_getFrameContentSize(src,stored) == raw && ZSTD_findFrameCompressedSize(src,stored) == stored &&
           ZSTD_decompressDCtx(work->decoder,out,raw,src,stored) == raw;
}

uint8_t *spk_zopen(spk_workspace *work, const uint8_t *src, size_t stored, size_t max, size_t *len)
{
    uint64_t n = ZSTD_getFrameContentSize(src,stored);
    if (n > max) return NULL;
    uint8_t *out = malloc((size_t)n+1);
    if (!out || !spk_zdecode(work,src,stored,out,(size_t)n)) { free(out); return NULL; }
    *len = (size_t)n;
    return out;
}

/* Order-0 rANS per context. 11 probability bits, 16-bit renormalization,
 * four interleaved states per stream. A single Zstandard frame stores all the
 * model frequencies. Empty contexts have no valid decode transitions. */
int spk_reserve(spk_ans *s, size_t count)
{
    size_t slots = sizeof s->block->data / sizeof(uint16_t);
    if (count > slots) return 0;
    if (!count) return 1;
    if (s->block && slots-s->block->len >= count) return 1;
    spk_tokens *t = malloc(sizeof *t);
    if (!t) return 0;
    t->len = 0;
    t->previous = s->block;
    s->block = t;
    return 1;
}

size_t spk_ans_pack(spk_workspace *work, spk_ans *s, uint8_t *out, size_t cap)
{
    size_t cells = s->contexts*256, result = 0;
    uint32_t *symbols = calloc(cells,sizeof *symbols);
    uint16_t *freq = calloc(cells,sizeof *freq);
    if (!symbols || !freq || cap < 20) goto done;
    unsigned lane = 0;
    for (spk_tokens *b = s->block; b; b = b->previous) {
        lane += (unsigned)b->len;
        for (size_t i = 0; i < b->len; i++) symbols[b->data[i]]++;
    }
    for (unsigned j = 0; j < cells; j += 256) {
        unsigned sum = 0, slots = SPK_SLOTS, at = 0;
        for (unsigned i = j; i < j+256; i++) {
            sum += symbols[i];
        }
        if (!sum) continue;
        /* Reserve a slot for rare symbols before proportional rounding.
         * Carry the remainder across the other symbols. */
        unsigned cutoff = 0;
        while ((uint64_t)(cutoff+1)*slots < sum) {
            unsigned limit = (sum-1)/slots;
            for (unsigned i = j; i < j+256; i++) if (symbols[i] > cutoff && symbols[i] <= limit) {
                sum -= symbols[i];
                slots--;
            }
            cutoff = limit;
        }
        uint64_t rem = sum/2;
        for (unsigned i = j; i < j+256; i++) if (symbols[i]) {
            unsigned f = 1;
            if (symbols[i] > cutoff) {
                rem += (uint64_t)symbols[i]*slots;
                f = (unsigned)(rem/sum);
                rem %= sum;
            }
            freq[i] = (uint16_t)f;
            symbols[i] = (f<<16) | at;
            at += f;
        }
    }
    size_t header = spk_zpack(work,freq,cells*2,out+20,cap-20);
    if (!header) goto done;
    uint8_t *end = out+cap, *p = end, *floor = out+20+header;
    uint32_t state[4] = {65536,65536,65536,65536};
    for (spk_tokens *b = s->block; b; b = b->previous) {
        for (size_t i = b->len; i; i--) {
            unsigned k = --lane & 3;
            uint32_t x = state[k], code = symbols[b->data[i-1]], f = code>>16;
            if ((x>>(32-SPK_SCALE)) >= f) {
                if (p-floor < 2) goto done;
                p -= 2;
                spk_put16(p,x);
                x >>= 16;
            }
            uint32_t q = divide(x,divisors[f]);
            state[k] = x + q*(SPK_SLOTS-f) + (code&(SPK_SLOTS-1));
        }
    }
    spk_put32(out,(unsigned)header);
    memcpy(out+4,state,sizeof state);
    memmove(floor,p,end-p);
    result = 20+header+(end-p);
done:
    free(symbols);
    free(freq);
    return result;
}

int spk_ans_open(spk_workspace *work, spk_ans *s, const uint8_t *src, size_t n)
{
    if (n < 20 || spk_u32(src) > n-20) return 0;
    memcpy(s->state,src+4,sizeof s->state);
    for (unsigned i = 0; i < 4; i++) if (s->state[i] < 65536) return 0;
    size_t header = spk_u32(src), cells = s->contexts*256;
    if (!scratch(work,cells*2) || !spk_zdecode(work,src+20,header,work->temp,cells*2)) return 0;
    const uint16_t *freq = (const uint16_t *)work->temp;
    for (unsigned j = 0; j < cells; j += 256) {
        unsigned at = 0;
        for (unsigned i = 0; i < 256; i++) {
            unsigned f = freq[j+i];
            if (f > SPK_SLOTS-at) return 0;
            uint32_t v = i | (at<<8) | (f<<20);
            for (unsigned k = 0; k < f; k++) s->lookup[j*(SPK_SLOTS/256)+at++] = v;
        }
        if (!at) memset(s->lookup+j*(SPK_SLOTS/256),0,SPK_SLOTS*sizeof(uint32_t));
        else if (at != SPK_SLOTS) return 0;
    }
    s->next = src+20+header;
    s->end = src+n;
    return 1;
}
