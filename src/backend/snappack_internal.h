#ifndef SH_SNAPPACK_INTERNAL_H
#define SH_SNAPPACK_INTERNAL_H
#include "snappack.h"
#include <stdlib.h>
#include <string.h>

static inline unsigned spk_u16(const uint8_t *p) { return p[0] | p[1]<<8; }
static inline uint32_t spk_u32(const uint8_t *p) { uint32_t x; memcpy(&x,p,4); return x; }
static inline uint64_t spk_u64(const uint8_t *p) { uint64_t x; memcpy(&x,p,8); return x; }
static inline void spk_put16(uint8_t *p, unsigned x) { p[0]=(uint8_t)x; p[1]=(uint8_t)(x>>8); }
static inline void spk_put32(uint8_t *p, uint32_t x) { memcpy(p,&x,4); }
static inline void spk_put64(uint8_t *p, uint64_t x) { memcpy(p,&x,8); }

#if defined(_MSC_VER)
#define SPK_INLINE static __forceinline
#else
#define SPK_INLINE static inline __attribute__((always_inline))
#endif

#define SPK_SCALE 11
#define SPK_SLOTS (1u<<SPK_SCALE)

/* Keep tokens in reverse-linked blocks. Appending a plane never has
 * to copy or grow a multi-megabyte token vector on each worker. */
typedef struct spk_tokens {
    struct spk_tokens *previous;
    size_t len;
    uint16_t data[262144];
} spk_tokens;

typedef struct spk_ans {
    spk_tokens *block;
    uint32_t *lookup;
    uint32_t state;
    const uint8_t *next, *end;
    unsigned contexts;
    int error;
} spk_ans;
int spk_reserve(spk_ans *s, size_t count);
static inline void spk_emit(spk_ans *s, unsigned ctx, unsigned x)
{
    s->block->data[s->block->len++] = (uint16_t)((ctx<<8) | x);
}
static inline unsigned spk_read(spk_ans *s, unsigned ctx)
{
    uint32_t x = s->state;
    uint32_t v = s->lookup[ctx*SPK_SLOTS + (x&(SPK_SLOTS-1))];
    if (!v) { s->error = 1; return 0; }
    x = (v>>20)*(x>>SPK_SCALE) + (x&(SPK_SLOTS-1)) - ((v>>8)&4095);
    if (x < 65536) {
        if (s->end-s->next < 2) { s->error = 1; return 0; }
        x = (x<<16) | spk_u16(s->next);
        s->next += 2;
    }
    s->state = x;
    return v&255;
}

size_t spk_ans_pack(spk_ans *s, uint8_t *out, size_t cap);
int spk_ans_open(spk_ans *s, const uint8_t *src, size_t n);
size_t spk_zpack(const void *data, size_t len, uint8_t *out, size_t cap);
uint8_t *spk_zopen(const uint8_t *src, size_t stored, size_t max, size_t *len);

size_t spk_mega_plan(const uint8_t *file, size_t size, spk_span **out);
size_t spk_mega_encode(const uint8_t *file, size_t size, const spk_span *span, uint8_t *dst, size_t cap,
                       unsigned *streams, unsigned *meta);
int spk_mega_decode(const uint8_t *src, size_t size, uint8_t *dst, size_t raw, unsigned streams, unsigned meta);
#endif
