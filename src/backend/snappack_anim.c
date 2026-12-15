/* R1 maps count actual records. Keep the headers, maps, masks, alignment
 * bytes and optional container trailer exactly where the writer put them. */
#include "snappack_internal.h"

static int channels(const uint8_t *src, uint8_t *dst, unsigned limit, const uint8_t *offsets,
                    const unsigned *counts, int inverse)
{
    static const unsigned width[] = {6,12,12,4};
    for (unsigned i = 0; i < 4; i++) {
        unsigned start = spk_be16(offsets+i*2);
        unsigned end = i == 3 ? limit : spk_be16(offsets+2*i+2);
        if (end > limit || start > end || counts[i]*width[i] > end-start) return 0;
        if (dst) spk_transpose(src+start,dst+start,counts[i],width[i],inverse);
    }
    return 1;
}

/* Range records are in joint order. Restart each predictor from the
 * joint's first key. Arithmetic stays on the original bits, including NaNs. */
static int ranges(const uint8_t *src, uint8_t *dst, unsigned size, const unsigned *counts, int inverse)
{
    static const unsigned width[] = {6,12,12,4};
    unsigned span = spk_be16(src+36), mask = (span+7)/8;
    for (unsigned k = 0; k < 4; k++) {
        unsigned w = width[k], first = spk_be16(src+2*k), start = spk_be16(src+8+2*k);
        unsigned end = spk_be16(src+10+2*k), bits = spk_be16(src+16+2*k);
        unsigned stop = k == 3 ? size : spk_be16(src+18+2*k);
        if (start > end || end > size || bits > stop || stop > size || mask*counts[k] > stop-bits) return 0;
        unsigned keys[256], total = 0;
        for (unsigned j = 0; j < counts[k]; j++) {
            const uint8_t *map = src+bits+mask*j;
            keys[j] = 0;
            for (unsigned t = 1; t < span; t++) keys[j] += (map[t/8]>>(7-t%8))&1;
            total += keys[j];
        }
        if (total > (end-start)/w) return 0;
        if (!dst || !total) continue;
        unsigned pos = 0;
        for (unsigned j = 0; j < counts[k]; j++) {
            const uint8_t *prev = (inverse ? dst : src)+first+w*j;
            for (unsigned i = 0; i < keys[j]; i++,pos++) {
                unsigned at = start+w*pos;
                for (unsigned col = 0; col < w; col++) {
                    unsigned lane = start+col*total+pos;
                    if (inverse) dst[at+col] = src[lane]^prev[col];
                    else dst[lane] = src[at+col]^prev[col];
                }
                prev = (inverse ? dst : src)+at;
            }
        }
    }
    return 1;
}

int spk_anim(const uint8_t *src, uint8_t *dst, size_t n, int inverse, const spk_span *span)
{
    (void)span;
    if (n < 44 || spk_be32(src) != 0x2602414d) return 0;
    size_t head = 44ull+spk_u32(src+12);
    if (head > n) return 0;
    size_t bytes = spk_be32(src+head-4);
    if (bytes < 164 || bytes > n-head) return 0;
    src += head;
    if (dst) dst += head;
    unsigned sets = spk_be16(src+20), table = spk_be16(src+22), offsets = spk_be16(src+24);
    unsigned end = offsets+2*(sets+1), remap_end = spk_be16(src+26), counts[8];
    if (spk_be32(src+8) != bytes || !sets || table > offsets || end > bytes ||
        remap_end < 164 || remap_end > table || spk_be16(src+144) != 1) return 0;
    for (unsigned k = 0; k < 8; k++) {
        unsigned at = 144+spk_be16(src+148+2*k);
        if (at >= remap_end) return 0;
        counts[k] = src[at];
    }
    if (!channels(src,dst,table,src+26,counts,inverse)) return 0;
    unsigned pos = spk_be16(src+offsets)*16;
    if (pos < end) return 0;
    for (unsigned i = 0; i < sets; i++) {
        unsigned next = spk_be16(src+offsets+2*i+2)*16;
        if (next < pos+48 || next > bytes) return 0;
        const uint8_t *set = src+pos;
        uint8_t *out = dst ? dst+pos : NULL;
        unsigned limit = spk_be16(set+8);
        if (spk_be16(set+32) != next-pos || spk_be16(set) < 48 || limit > next-pos ||
            !channels(set,out,limit,set,counts+4,inverse) || !ranges(set,out,next-pos,counts+4,inverse)) return 0;
        pos = next;
    }
    return pos == bytes;
}
