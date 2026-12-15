/* Wwise RIFF media. Only complete 36-byte IMA channel blocks are split. */
#include "snappack_internal.h"

static void split(const uint8_t *src, uint8_t *dst, size_t blocks, unsigned channels, int inverse)
{
    size_t frames = blocks/channels;
    for (unsigned k = 0; k < channels; k++) {
        unsigned pred = 0, step = 0;
        for (size_t i = 0; i < frames; i++) {
            size_t at = (i*channels+k)*36, j = k*frames+i;
            if (inverse) {
                pred += src[j] | (src[blocks+j]<<8);
                step += src[2*blocks+j];
                spk_put16(dst+at,pred);
                dst[at+2] = (uint8_t)step;
                dst[at+3] = src[3*blocks+j];
                memcpy(dst+at+4,src+4*blocks+j*32,32);
            } else {
                unsigned x = spk_u16(src+at), diff = x-pred;
                dst[j] = (uint8_t)diff;
                dst[blocks+j] = (uint8_t)(diff>>8);
                dst[2*blocks+j] = (uint8_t)(src[at+2]-step);
                dst[3*blocks+j] = src[at+3];
                memcpy(dst+4*blocks+j*32,src+at+4,32);
                pred = x;
                step = src[at+2];
            }
        }
    }
}

/* Non-IMA media stays literal. The chunk walk never searches the payload
 * for a magic value, so the inverse sees exactly the same layout. */
static int media(const uint8_t *src, uint8_t *dst, size_t n, int inverse)
{
    if (n < 12 || memcmp(src,"RIFF",4) || memcmp(src+8,"WAVE",4) || spk_u32(src+4) != n-8) return 0;
    unsigned channels = 0;
    size_t samples = 0, bytes = 0;
    for (size_t pos = 12; pos < n;) {
        if (n-pos < 8) return 0;
        const uint8_t *p = src+pos;
        size_t len = spk_u32(p+4);
        pos += 8;
        if (len > n-pos) return 0;
        if (!memcmp(p,"fmt ",4)) {
            if (channels || len < 16 || spk_u16(p+8) != 2 || spk_u16(p+22) != 4) return 0;
            channels = spk_u16(p+10);
            if (!channels || spk_u16(p+20) != 36*channels) return 0;
        } else if (!memcmp(p,"data",4)) {
            if (samples) return 0;
            samples = pos;
            bytes = len;
        }
        pos += len+(len&1);
        if (pos > n) return 0;
    }
    if (!channels || !bytes || bytes%(36*channels)) return 0;
    if (dst) split(src+samples,dst+samples,bytes/36,channels,inverse);
    return 1;
}

int spk_audio(const uint8_t *src, uint8_t *dst, size_t n, int inverse, const spk_span *span)
{
    (void)span;
    if (n < 16 || memcmp(src,"BKHD",4) || spk_u32(src+4) < 8) return 0;
    size_t index = 0, data = 0, count = 0, size = 0;
    for (size_t pos = 0; pos < n;) {
        if (n-pos < 8) return 0;
        const uint8_t *p = src+pos;
        size_t len = spk_u32(p+4);
        pos += 8;
        if (len > n-pos) return 0;
        if (!memcmp(p,"DIDX",4)) {
            if (index || len%12) return 0;
            index = pos;
            count = len/12;
        } else if (!memcmp(p,"DATA",4)) {
            if (data) return 0;
            data = pos;
            size = len;
        }
        pos += len;
    }
    if (!index || !data) return 0;
    size_t end = 0;
    int found = 0;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *p = src+index+i*12;
        size_t off = spk_u32(p+4), len = spk_u32(p+8);
        if (off < end || off > size || len > size-off) return 0;
        end = off+len;
        found |= media(src+data+off,dst ? dst+data+off : NULL,len,inverse);
    }
    return found;
}
