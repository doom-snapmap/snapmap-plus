/* SnapPack v1. Little-endian Windows x64, one independently verified slice. */
#include "snappack_internal.h"
#include "../third_party/zstd/zstd.h"

static uint32_t crc(const uint8_t *p, size_t n)
{
    uint32_t table[4][256], c = ~0u;
    for (unsigned i = 0; i < 256; i++) {
        uint32_t x = i;
        for (int j = 0; j < 8; j++) x = (x>>1) ^ ((0u-(x&1)) & 0xedb88320u);
        table[0][i] = x;
    }
    if (n >= 256) {
        for (unsigned j = 1; j < 4; j++) for (unsigned i = 0; i < 256; i++) {
            uint32_t x = table[j-1][i];
            table[j][i] = table[0][x&255] ^ (x>>8);
        }
        while (n >= 4) {
            c ^= spk_u32(p);
            c = table[3][c&255] ^ table[2][(c>>8)&255] ^ table[1][(c>>16)&255] ^ table[0][c>>24];
            p += 4;
            n -= 4;
        }
    }
    while (n--) c = table[0][(c^*p++)&255] ^ (c>>8);
    return ~c;
}

size_t spk_plan(const uint8_t *file, size_t size, spk_span **out)
{
    *out = NULL;
    if (!file || size < 8 || spk_u32(file) != 0xa63fbb21 || spk_u32(file+4) != 2) return 0;
    return spk_mega_plan(file,size,out);
}

size_t spk_encode(const uint8_t *file, size_t size, const spk_span *span, uint8_t *dst, size_t cap)
{
    unsigned streams = 0, meta = 0;
    if (!file || !span || !dst || !span->size || span->size > SPK_SLICE ||
        span->offset > size || span->size > size-span->offset || cap <= 40) return 0;
    if (cap > SPK_SLICE) cap = SPK_SLICE;
    size_t n = spk_mega_encode(file,size,span,dst+40,cap-40,&streams,&meta);
    if (!n) return 0;
    memcpy(dst,"SPK1",4);
    dst[4] = 1;
    dst[5] = SPK_MOD_MEGA2;
    spk_put16(dst+6,0);
    spk_put64(dst+8,span->size);
    spk_put64(dst+16,n+8);
    spk_put16(dst+24,streams);
    spk_put16(dst+26,meta+8);
    spk_put32(dst+28,crc(dst,28));
    spk_put32(dst+36,crc(file+span->offset,span->size));
    spk_put32(dst+32,crc(dst+36,n+4));
    return n+40;
}

int spk_decode(const uint8_t *src, size_t stored, uint8_t *dst, size_t raw)
{
    if (!src || !dst || stored <= 40 || stored > SPK_SLICE || !raw || raw > SPK_SLICE ||
        memcmp(src,"SPK1",4) || src[4] != 1 || spk_u16(src+6) || spk_u64(src+8) != raw ||
        spk_u64(src+16) != stored-32 || spk_u32(src+28) != crc(src,28) ||
        spk_u32(src+32) != crc(src+36,stored-36)) return 0;
    switch (src[5]) {
    case SPK_MOD_MEGA2:
        if (!spk_mega_decode(src+40,stored-40,dst,raw,spk_u16(src+24),spk_u16(src+26)-8)) return 0;
        break;
    default: return 0;
    }
    return spk_u32(src+36) == crc(dst,raw);
}

size_t spk_zpack(const void *data, size_t len, uint8_t *out, size_t cap)
{
    ZSTD_CCtx *ctx = ZSTD_createCCtx();
    if (!ctx) return 0;
    ZSTD_CCtx_setParameter(ctx,ZSTD_c_compressionLevel,1);
    size_t n = ZSTD_compress2(ctx,out,cap,data,len);
    ZSTD_freeCCtx(ctx);
    return ZSTD_isError(n) ? 0 : n;
}

uint8_t *spk_zopen(const uint8_t *src, size_t stored, size_t max, size_t *len)
{
    uint64_t n = ZSTD_getFrameContentSize(src,stored);
    if (n > max || ZSTD_findFrameCompressedSize(src,stored) != stored) return NULL;
    uint8_t *out = malloc((size_t)n+1);
    if (!out || ZSTD_decompress(out,(size_t)n,src,stored) != n) { free(out); return NULL; }
    *len = (size_t)n;
    return out;
}

/* Order-0 rANS per context. 11 probability bits, 16-bit renormalization,
 * one terminal state per stream. A single Zstandard frame stores all the
 * model frequencies. Empty contexts have no valid decode transitions. */
int spk_reserve(spk_ans *s, size_t count)
{
    size_t slots = sizeof s->block->data / sizeof(uint16_t);
    if (count > slots) return 0;
    if (s->block && slots-s->block->len >= count) return 1;
    spk_tokens *t = malloc(sizeof *t);
    if (!t) return 0;
    t->len = 0;
    t->previous = s->block;
    s->block = t;
    return 1;
}

size_t spk_ans_pack(spk_ans *s, uint8_t *out, size_t cap)
{
    size_t cells = s->contexts*256, result = 0;
    uint32_t *symbols = calloc(cells,sizeof *symbols);
    uint16_t *freq = calloc(cells,sizeof *freq);
    if (!symbols || !freq || cap < 8) goto done;
    for (spk_tokens *b = s->block; b; b = b->previous)
        for (size_t i = 0; i < b->len; i++) symbols[b->data[i]]++;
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
    size_t header = spk_zpack(freq,cells*2,out+8,cap-8);
    if (!header) goto done;
    uint8_t *end = out + cap, *p = end;
    uint32_t state = 65536;
    for (spk_tokens *b = s->block; b; b = b->previous) {
        for (size_t i = b->len; i; i--) {
            uint32_t code = symbols[b->data[i-1]], f = code>>16;
            if ((state>>(32-SPK_SCALE)) >= f) {
                if (p-out < (ptrdiff_t)(header+10)) goto done;
                p -= 2;
                spk_put16(p,state);
                state >>= 16;
            }
            state = ((state/f)<<SPK_SCALE) + state%f + (code&(SPK_SLOTS-1));
        }
    }
    spk_put32(out,(unsigned)header);
    spk_put32(out+4,state);
    memmove(out+8+header,p,end-p);
    result = 8+header+(end-p);
done:
    free(symbols);
    free(freq);
    return result;
}

int spk_ans_open(spk_ans *s, const uint8_t *src, size_t n)
{
    if (n < 8 || spk_u32(src) > n-8 || spk_u32(src+4) < 65536) return 0;
    size_t header = spk_u32(src), cells = s->contexts*256, len;
    uint16_t *freq = (uint16_t *)spk_zopen(src+8,header,cells*2,&len);
    int ok = 0;
    if (!freq || len != cells*2) goto done;
    s->lookup = calloc(s->contexts*SPK_SLOTS,sizeof(uint32_t));
    if (!s->lookup) goto done;
    for (unsigned j = 0; j < cells; j += 256) {
        unsigned at = 0;
        for (unsigned i = 0; i < 256; i++) {
            unsigned f = freq[j+i];
            if (f > SPK_SLOTS-at) goto done;
            uint32_t v = i | (at<<8) | (f<<20);
            for (unsigned k = 0; k < f; k++) s->lookup[j*(SPK_SLOTS/256)+at++] = v;
        }
        if (at && at != SPK_SLOTS) goto done;
    }
    s->state = spk_u32(src+4);
    s->next = src+8+header;
    s->end = src+n;
    ok = 1;
done:
    free(freq);
    return ok;
}
