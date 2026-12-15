#ifndef SH_SNAPPACK_HDP_H
#define SH_SNAPPACK_HDP_H
#include "snappack_vlc.h"

typedef struct spk_hdp spk_hdp;
spk_hdp *spk_hdp_new(void);
void spk_hdp_free(spk_hdp *h);
int spk_hdp_corner(spk_hdp *h, const uint8_t *rgba, const uint8_t *src, size_t size, unsigned q);
int spk_hdp_decode(spk_hdp *h, const uint8_t *src, size_t size, unsigned q, uint8_t *rgba);
size_t spk_hdp_encode(spk_hdp *h, const uint8_t *rgba, unsigned q, uint8_t *dst, size_t cap);
#endif
