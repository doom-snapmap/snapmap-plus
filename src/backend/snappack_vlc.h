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
int spk_first_lp(spk_vlc *v, const uint8_t *src, size_t len, unsigned q, int16_t low[3][16]);
int spk_unpack(spk_vlc *v, spk_plane *p, const uint8_t *src, size_t len);
size_t spk_repack(spk_vlc *v, spk_plane *p, uint8_t *dst, size_t cap);
typedef struct {
    int bits, state;
} spk_model;
static inline void spk_model_update(spk_model *m, int weighted)
{
    int d = (weighted - 70) >> 2;
    if (d <= -8) {
        m->state += (d < -20 ? -16 : d+4);
        if (m->state < -8) {
            if (m->bits) { m->bits--; m->state = 0; }
            else m->state = -8;
        }
    } else if (d >= 8) {
        m->state += (d > 19 ? 15 : d-4);
        if (m->state > 8) {
            if (m->bits < 15) { m->bits++; m->state = 0; }
            else m->state = 8;
        }
    }
}

int spk_unpack_q(spk_vlc *v, spk_plane *p, const uint8_t *src, size_t len, unsigned q);
size_t spk_repack_q(spk_vlc *v, spk_plane *p, uint8_t *dst, size_t cap, unsigned q);
static inline unsigned spk_uv(unsigned q) {
    return q < 16 ? 2*q : q <= 48 ? q+18 : q < 235 ? q+20 : 255;
}
#endif
