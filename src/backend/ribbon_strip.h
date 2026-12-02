#ifndef SNAPMAP_PLUS_RIBBON_STRIP_H
#define SNAPMAP_PLUS_RIBBON_STRIP_H

#include <stddef.h>
#include <stdint.h>
#include <math.h>

typedef struct sh_ribbon_strip_knot {
    float left[3], right[3], u, rgba[4];
    uint32_t flipbook;
    float width;
    float facing;
} sh_ribbon_knot;

static inline uint32_t sh_ribbon_frame(unsigned cell, float weight)
{
    return 0x1000000u | (cell << 16) | (uint32_t)(weight * 65535.f + .5f);
}

/* One translation for the whole strip, measured along the eye-to-particle ray. */
static inline void sh_ribbon_view_shift(const float pivot[3], const float eye[3], float distance, float shift[3])
{
    for (int j=0;j<3;j++) shift[j]=pivot[j]-eye[j];
    float length=hypotf(hypotf(shift[0],shift[1]),shift[2]);
    for (int j=0;j<3;j++) shift[j]=length>0 ? shift[j]/length*distance : 0.f;
}

int sh_ribbon_view_position(const float *point, float *position);

int sh_ribbon_beam_count(const void *model);
int sh_ribbon_segment_count(void *model, int before);
typedef void (*sh_ribbon_add_point_fn)(void *, int, const float *, const float *, const float *, const float *);
void sh_ribbon_submit_points(void *manager, void *instance, int time, const float (*points)[3], size_t count,
                             const float *axis, const float *velocity, const float *colour, sh_ribbon_add_point_fn add);
int sh_ribbon_strip_uv(void *model, int before, const sh_ribbon_knot *knots, size_t count, const float v[2]);
#endif
