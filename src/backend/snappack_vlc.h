/* The entropy boundary of a 128x128 id HD Photo plane. */
#ifndef SH_SNAPPACK_VLC_H
#define SH_SNAPPACK_VLC_H
#include <stdint.h>
#include <stddef.h>

typedef struct spk_plane {
    /* Spatial prediction residuals in natural LP order. */
    int16_t low[256][16];
    uint16_t cbp[256];
    /* Sparse HP in adaptive scan order. Each set CBP bit owns a block.
     * Bits 0..3 zero run, 4 end of block, 5 sign, 6..15 magnitude minus one. */
    uint16_t hp[256 * 16 * 15];
    unsigned used;
} spk_plane;

typedef struct spk_vlc spk_vlc;
spk_vlc *spk_vlc_new(void);
int spk_unpack(spk_vlc *v, spk_plane *p, const uint8_t *src, size_t len);
size_t spk_repack(spk_vlc *v, spk_plane *p, uint8_t *dst, size_t cap);
#endif
