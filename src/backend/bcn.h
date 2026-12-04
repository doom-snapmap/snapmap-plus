/* Decodes DOOM 2016 .bimage pixel formats (2 RGBA16F, 3 RGBA8, 5 Alpha8, 6 L8A8, 10 BC1, 11 BC3, 22 BC6H UF16,
 * 23 BC7, 24 BC4, 25 BC5) to RGBA8 without engine calls. The caller allocates output rounded up to multiples of
 * four (stride BCN_PAD(w)) and crops; reads past src_len are zero. */
#ifndef BACKEND_BCN_H
#define BACKEND_BCN_H

#include <limits.h>
#include <stddef.h>

/* Pads a dimension to whole 4x4 blocks; zero means it cannot be represented. Evaluates its argument twice. */
#define BCN_PAD(x) ((unsigned)(x) > UINT_MAX - 3u ? 0u : (((unsigned)(x) + 3u) & ~3u))

/* Bytes of RGBA output for a w x h image: padded w * padded h * 4. */
size_t bcn_rgba_size(unsigned w, unsigned h);

/* Decode into dst, which must hold bcn_rgba_size(w,h) bytes (stride BCN_PAD(w)). Returns 1 on
 * success, 0 for invalid arguments or dimensions.
 */
int bcn_decode_rgba16f(const unsigned char *src, size_t src_len, unsigned w, unsigned h, unsigned char *dst);
int bcn_decode_rgba8(const unsigned char *src, size_t src_len, unsigned w, unsigned h, unsigned char *dst);
int bcn_decode_alpha8(const unsigned char *src, size_t src_len, unsigned w, unsigned h, unsigned char *dst);
int bcn_decode_l8a8(const unsigned char *src, size_t src_len, unsigned w, unsigned h, unsigned char *dst);
int bcn_decode_bc1(const unsigned char *src, size_t src_len, unsigned w, unsigned h, unsigned char *dst);
int bcn_decode_bc3(const unsigned char *src, size_t src_len, unsigned w, unsigned h, unsigned char *dst);
int bcn_decode_bc4(const unsigned char *src, size_t src_len, unsigned w, unsigned h, unsigned char *dst);   /* grey, opaque */
int bcn_decode_bc5(const unsigned char *src, size_t src_len, unsigned w, unsigned h, unsigned char *dst);   /* LA: RGB=ch0, A=ch1 */
int bcn_decode_bc6h(const unsigned char *src, size_t src_len, unsigned w, unsigned h, unsigned char *dst);  /* UF16 -> sRGB RGBA8 */
int bcn_decode_bc7(const unsigned char *src, size_t src_len, unsigned w, unsigned h, unsigned char *dst);

/* Dispatch on the bimage format code (2/3/5/6/10/11/22/23/24/25). Returns 0 for codes we do not decode. */
int bcn_decode(unsigned format_code, const unsigned char *src, size_t src_len,
               unsigned w, unsigned h, unsigned char *dst);

#endif /* BACKEND_BCN_H */
