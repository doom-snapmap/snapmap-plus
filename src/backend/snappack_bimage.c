/* BIM v7. Mip headers and block bitfields survive verbatim. */
#include "snappack_internal.h"

static unsigned unit(unsigned fmt)
{
    switch (fmt) {
    case 2: case 10: case 24: return 8;
    case 3: return 4;
    case 5: return 1;
    case 6: return 2;
    case 11: case 22: case 23: case 25: return 16;
    default: return 0;
    }
}

/* Keep the first byte per block in raster order. It already encodes
 * the mode, so the stable partition of the other 15 bytes costs no map. */
static unsigned mode(unsigned fmt, unsigned x)
{
    if (fmt == 22) return (x&3) < 2 ? x&3 : x&31;
    unsigned k = 0;
    while (k < 8 && !(x & (1u<<k))) k++;
    return k;
}

static void group_modes(const uint8_t *src, uint8_t *dst, size_t count, unsigned fmt, int inverse)
{
    size_t next[32] = {0}, pos = count;
    for (size_t i = 0; i < count; i++) next[mode(fmt,src[inverse ? i : i*16])]++;
    for (unsigned k = 0; k < 32; k++) {
        size_t n = next[k];
        next[k] = pos;
        pos += n*15;
    }
    for (size_t i = 0; i < count; i++) {
        uint8_t x = src[inverse ? i : 16*i];
        unsigned k = mode(fmt,x);
        dst[inverse ? 16*i : i] = x;
        if (inverse) memcpy(dst+16*i+1,src+next[k],15);
        else memcpy(dst+next[k],src+16*i+1,15);
        next[k] += 15;
    }
}

/* Endpoint byte lanes (or uncompressed pixel channels), followed by
 * the intact selectors. Restart Sub at each block row. */
static void plane(const uint8_t *src, uint8_t *dst, size_t count, unsigned cols,
                  unsigned stride, unsigned lanes, unsigned selectors, int inverse)
{
    for (unsigned k = 0; k < lanes; k++) {
        size_t at = 0;
        for (size_t row = 0; row < count; row += cols) {
            uint8_t prev = 0;
            for (unsigned i = 0; i < cols; i++, at++) {
                if (inverse) {
                    prev = (uint8_t)(prev+src[k*count+at]);
                    dst[at*stride+k] = prev;
                } else {
                    uint8_t x = src[at*stride+k];
                    dst[k*count+at] = (uint8_t)(x-prev);
                    prev = x;
                }
            }
        }
    }
    if (selectors) for (size_t i = 0; i < count; i++) {
        size_t at = lanes*count+i*selectors;
        if (inverse) memcpy(dst+i*stride+lanes,src+at,selectors);
        else memcpy(dst+at,src+i*stride+lanes,selectors);
    }
}

static void rows(const uint8_t *src, uint8_t *dst, size_t count, unsigned cols, unsigned fmt, int inverse)
{
    unsigned stride = unit(fmt);
    if (fmt == 22 || fmt == 23) group_modes(src,dst,count,fmt,inverse);
    else if (fmt < 10) plane(src,dst,count,cols,stride,stride,0,inverse);
    else {
        unsigned lanes = fmt == 10 ? 4 : 2;
        plane(src,dst,count,cols,stride,lanes,8-lanes,inverse);
        if (stride == 16) {
            lanes = fmt == 11 ? 4 : 2;
            plane(src+(inverse ? count*8 : 8),dst+(inverse ? 8 : count*8),
                  count,cols,16,lanes,8-lanes,inverse);
        }
    }
}

static int mip(const uint8_t *p, size_t n, unsigned fmt, unsigned *cols, size_t *bytes)
{
    if (n < 20 || !unit(fmt)) return 0;
    size_t w = spk_be32(p+8), h = spk_be32(p+12);
    if (fmt >= 10) { w = (w+3)/4; h = (h+3)/4; }
    *bytes = spk_be32(p+16);
    *cols = (unsigned)w;
    return w && h && *bytes <= n-20 && w*h == *bytes/unit(fmt) && !(*bytes%unit(fmt));
}

int spk_bimage(const uint8_t *src, uint8_t *dst, size_t n, int inverse, const spk_span *span)
{
    if (span->columns) {
        size_t skip = span->prefix, stride = unit(span->format);
        if (!stride || (skip && skip != 20 && skip != 62) || skip >= n ||
            (n-skip)%(span->columns*stride)) return 0;
        if (skip == 62 && (spk_be32(src+4) != 0x074d4942 || src[32] != span->format)) return 0;
        if (skip) {
            unsigned cols;
            size_t bytes;
            if (!mip(src+skip-20,SIZE_MAX,span->format,&cols,&bytes) ||
                cols != span->columns || bytes < n-skip) return 0;
        }
        rows(src+skip,dst+skip,(n-skip)/stride,span->columns,span->format,inverse);
        return 1;
    }
    if (n < 42 || spk_be32(src+4) != 0x074d4942 || !spk_be32(src+24)) return 0;
    unsigned fmt = src[32], count = spk_be32(src+24);
    size_t pos = 42;
    for (unsigned i = 0; i < count; i++) {
        size_t bytes;
        unsigned cols;
        if (!mip(src+pos,n-pos,fmt,&cols,&bytes)) return 0;
        pos += 20;
        if (dst) rows(src+pos,dst+pos,bytes/unit(fmt),cols,fmt,inverse);
        pos += bytes;
    }
    return pos == n;
}

size_t spk_bimage_plan(const uint8_t *file, size_t size, spk_span **out)
{
    spk_span whole = {0};
    whole.module = SPK_MOD_BIMAGE;
    whole.size = size;
    if (!spk_bimage(file,NULL,size,0,&whole)) return 0;
    if (size <= SPK_SLICE/2) {
        *out = malloc(sizeof whole);
        if (!*out) return 0;
        **out = whole;
        return 1;
    }
    size_t pos = 0, count = 0, capacity = 0;
    unsigned fmt = file[32];
    spk_span *list = NULL;
    while (pos < size) {
        unsigned prefix = pos ? 20 : 62, cols;
        size_t bytes;
        if (!mip(file+pos+prefix-20,size-pos-prefix+20,fmt,&cols,&bytes)) goto fail;
        size_t row = (size_t)cols*unit(fmt);
        while (bytes) {
            size_t take = (SPK_SLICE/2-prefix)/row*row;
            if (!take) goto fail;
            if (take > bytes) take = bytes;
            if (count == capacity) {
                capacity = capacity ? 2*capacity : 16;
                spk_span *more = realloc(list,capacity*sizeof *list);
                if (!more) goto fail;
                list = more;
            }
            spk_span slice = {pos,prefix+take,0,0,SPK_MOD_BIMAGE,fmt,prefix,cols};
            list[count++] = slice;
            pos += slice.size;
            bytes -= take;
            prefix = 0;
        }
    }
    *out = list;
    return count;
fail:
    free(list);
    return 0;
}
