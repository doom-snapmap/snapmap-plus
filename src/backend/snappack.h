/* Independent storage frames. File identity always refers to the original bytes. */
#ifndef SH_SNAPPACK_H
#define SH_SNAPPACK_H
#include <stddef.h>
#include <stdint.h>

enum spk_module { SPK_MOD_SOLID, SPK_MOD_MEGA2, SPK_MOD_BIMAGE, SPK_MOD_GEOM, SPK_MOD_ANIM, SPK_MOD_AUDIO };
#define SPK_WORKERS 10
#define SPK_SLICE (32u * 1024u * 1024u)
typedef struct spk_span {
    size_t offset, size;
    unsigned first, pages;
} spk_span;

/* Free the returned plan. Zero means this member should travel raw. */
size_t spk_plan(const unsigned char *file, size_t size, spk_span **out);
/* Returns the stored length including the header, or zero on failure. */
size_t spk_encode(const unsigned char *file, size_t size, const spk_span *span, unsigned char *dst, size_t cap);
/* raw is the trusted size of this slice, from the gap-free plan. */
int spk_decode(const unsigned char *src, size_t stored, unsigned char *dst, size_t raw);
#endif
