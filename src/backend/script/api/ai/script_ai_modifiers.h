#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

/* Build 13954591, VK 43a880 / GL 4397f0. The conductor replaces the
 * global factor (722840 / 721e80). Zero is a valid buff. */
static inline float sh_ai_damage_scale(const void *actor, float *global)
{
    const uint8_t *ai = (const uint8_t *)actor;
    float d, g;
    memcpy(&d, ai + 0x23d68, sizeof d);
    memcpy(&g, ai + 0x23d6c, sizeof g);
    if (!isfinite(d) || d < 0) d = 1;
    if (!isfinite(g) || g < 0) g = 1;
    if (global) *global = g;
    return isfinite(d * g) ? d * g : 1.0f;
}
