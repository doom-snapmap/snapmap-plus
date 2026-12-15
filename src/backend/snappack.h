/* Bounded storage frames. File identity always refers to the original bytes. */
#ifndef SH_SNAPPACK_H
#define SH_SNAPPACK_H
#include <stddef.h>
#include <stdint.h>

enum spk_module { SPK_MOD_SOLID, SPK_MOD_MEGA2, SPK_MOD_BIMAGE, SPK_MOD_GEOM, SPK_MOD_ANIM, SPK_MOD_AUDIO };
#define SPK_WORKERS 10
#define SPK_SLICE (32u * 1024u * 1024u)
typedef struct spk_span {
    size_t offset, size;
    unsigned first, pages;  /* MEGA2 page range */
    unsigned module;
    unsigned format, prefix, columns; /* split BIM mip */
    const uint8_t *synth; /* per-page equality flags owned by the plan */
} spk_span;

/* Optional publisher cache, only after authenticating the source file.
 * A miss falls through to the ordinary exact page comparison. */
typedef struct spk_recipe_cache {
    void *context;
    int (*exchange)(void *, unsigned base, unsigned count, uint8_t *matches, int save);
} spk_recipe_cache;
size_t spk_plan_cached(const unsigned char *file, size_t size, spk_span **out, const spk_recipe_cache *cache);

/* One zero-initialized workspace per concurrent job. Reuse it for a pack,
 * frame slot or range and release it even after early cancellation. */
typedef struct spk_workspace {
    const spk_recipe_cache *recipes;
    struct ZSTD_CCtx_s *encoder;
    struct ZSTD_DCtx_s *decoder;
    struct spk_vlc *vlc;
    uint32_t *lookup;
    unsigned char *temp, *candidate;
    size_t capacity, candidate_capacity;
} spk_workspace;
void spk_release(spk_workspace *work);
size_t spk_encode_ctx(spk_workspace *work, const unsigned char *file, size_t size, const spk_span *span,
                      unsigned char *dst, size_t cap);
int spk_decode_ctx(spk_workspace *work, const unsigned char *src, size_t stored, unsigned char *dst, size_t raw);
size_t spk_zpack(spk_workspace *work, const void *data, size_t len, unsigned char *out, size_t cap);

/* For a single-frame member, compare the complete filtered frame with
 * level-one Zstandard. Unrecognized virtual textures stay raw. */
size_t spk_best(spk_workspace *work, const unsigned char *data, size_t size, unsigned char *dst,
                size_t limit, int mega, int *filtered);
size_t spk_saving_limit(size_t size);

/* Free the returned plan. Zero leaves Zstandard or raw storage to the caller. */
size_t spk_plan(const unsigned char *file, size_t size, spk_span **out);
/* Returns the stored length including the header, or zero on failure. */
size_t spk_encode(const unsigned char *file, size_t size, const spk_span *span, unsigned char *dst, size_t cap);
/* raw is the trusted size of this slice, from the gap-free plan. */
int spk_decode(const unsigned char *src, size_t stored, unsigned char *dst, size_t raw);

/* Striped MEGA2 recipe. Stage each verified span independently, then
 * link the parts in raw offset order. A streaming reader supplies the
 * verified L0 prefix on demand. Free each part, including on retries. */
typedef struct spk_mip_part {
    struct spk_mip_part *next;
    size_t offset, raw, skip, base;
    unsigned first, count, flags, crc;
    uint8_t mask[1];
} spk_mip_part;
int spk_is_mip(const uint8_t *src, size_t stored);
spk_mip_part *spk_mip_stage(spk_workspace *w, const uint8_t *src, size_t stored,
                            uint8_t *dst, size_t raw, size_t offset);
typedef int (*spk_wait_fn)(void *context, size_t end);
/* Only call with a verified header and final span. No L0 reads. */
unsigned spk_mip_base(const uint8_t *file, size_t size, const spk_mip_part *last);
int spk_mip_stream(uint8_t *file, size_t size, const spk_mip_part *parts, spk_wait_fn wait, void *context);
int spk_mip_finish(uint8_t *file, size_t size, const spk_mip_part *parts);
#endif
