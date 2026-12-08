/* Placed-entity selection box rules: engine-free. See entity_bounds.h. */
#include "entity_bounds.h"
#include <math.h>
#include <string.h>

static int eb_finite3(const float *v)
{
    return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]);
}

static int eb_ieq(const char *a, const char *b)
{
    for (;; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return 0;
        if (!x) return 1;
    }
}

int sh_entity_bounds_row_sized(const float size[3])
{
    unsigned int bits[3];
    memcpy(bits, size, sizeof bits);
    return ((bits[0] | bits[1] | bits[2]) & 0x7fffffffu) != 0;
}

int sh_entity_bounds_size_valid(const float size[3])
{
    return eb_finite3(size) && size[0] > 0.0f && size[1] > 0.0f && size[2] > 0.0f &&
           size[0] * size[1] * size[2] > 0.0f;
}

int sh_entity_bounds_source(const sh_eb_facts *f)
{
    int row, clip;
    if (!f) return SH_EB_NATIVE;
    row = sh_entity_bounds_row_sized(f->row_size);
    /* The engine reads clipModelInfo.size only for a row without a size. */
    clip = !row && sh_entity_bounds_size_valid(f->clip_size);
    if (f->own_model) return clip ? SH_EB_NATIVE : SH_EB_MODEL;
    return (row || clip || f->collision_bounds) ? SH_EB_NATIVE : SH_EB_MODEL;
}

const char *sh_entity_bounds_model(const char *own_model, int row_names_model, const char *drawn,
                                   const char *decl_model)
{
    const char *m = (own_model && own_model[0] && !eb_ieq(own_model, "_empty")) ? own_model
                  : row_names_model ? drawn : decl_model;
    return (m && m[0] && !eb_ieq(m, "_empty")) ? m : NULL;
}

int sh_entity_bounds_from_model(const float model[6], const float scale[3], const float model_scale[3],
                                const float world_offset[3], float out[6])
{
    float b[6];
    int a, extent = 0;
    if (!model || !eb_finite3(model) || !eb_finite3(model + 3)) return 0;
    for (a = 0; a < 3; a++) {
        float s = (scale && isfinite(scale[a]) && scale[a] != 0.0f) ? scale[a] : 1.0f;
        float m = (model_scale && isfinite(model_scale[a]) && model_scale[a] != 0.0f) ? model_scale[a] : 1.0f;
        float o = (world_offset && isfinite(world_offset[a])) ? world_offset[a] : 0.0f;
        float lo = model[a] * s * m, hi = model[a + 3] * s * m;
        if (model[a] > model[a + 3]) return 0;
        if (lo > hi) { float t = lo; lo = hi; hi = t; }   /* a negative scale mirrors the axis */
        lo += o;
        hi += o;
        if (!isfinite(lo) || !isfinite(hi)) return 0;
        if (hi - lo > 0.01f) extent = 1;
        if (hi - lo < 1.0f) {
            float mid = 0.5f * (lo + hi);
            lo = mid - 0.5f;
            hi = mid + 0.5f;
        }
        b[a] = lo;
        b[a + 3] = hi;
    }
    if (!extent) return 0;
    memcpy(out, b, sizeof b);
    return 1;
}

int sh_entity_bounds_grab_frame(const float origin[3], const float axis[9], const float bmin[3],
                                const float bmax[3], const float view[3], const float forward[3],
                                float frame[12], float *distance)
{
    float p[3], q[3], depth, d;
    int i, kind;
    if (!origin || !axis || !bmin || !bmax || !view || !forward || !frame || !distance) return 0;
    if (!eb_finite3(origin) || !eb_finite3(view) || !eb_finite3(forward)) return 0;
    for (i = 0; i < 9; i++) if (!isfinite(axis[i])) return 0;
    p[0] = origin[0];
    p[1] = origin[1];
    p[2] = origin[2] + (bmin[2] + bmax[2]) * 0.5f;
    if (!eb_finite3(p)) return 0;
    depth = (p[0] - view[0]) * forward[0] + (p[1] - view[1]) * forward[1] + (p[2] - view[2]) * forward[2];
    if (depth > 0.0f) {
        for (i = 0; i < 3; i++) q[i] = view[i] + forward[i] * depth;
        d = depth;
        kind = SH_EB_GRAB_LEVEL;
    } else {
        memcpy(q, p, sizeof q);
        d = sqrtf((p[0] - view[0]) * (p[0] - view[0]) + (p[1] - view[1]) * (p[1] - view[1]) +
                  (p[2] - view[2]) * (p[2] - view[2]));
        kind = SH_EB_GRAB_ORIGIN;
    }
    if (!eb_finite3(q) || !isfinite(d)) return 0;
    memcpy(frame, q, sizeof q);
    memcpy(frame + 3, axis, 9 * sizeof(float));
    *distance = d;
    return kind;
}

void sh_entity_bounds_handle_box(float out[6])
{
    static const float box[6] = { -16.0f, -16.0f, 0.0f, 16.0f, 16.0f, 16.0f };
    memcpy(out, box, sizeof box);
}

int sh_entity_bounds_instance_local(const float inst_origin[3], int orientation, const float world[3],
                                    float out[3])
{
    /* Rows 0 and 1 of the instance's axis, per orientation; row 2 is always +z. */
    static const float rows[8][4] = {
        {  1.0f,  0.0f,  0.0f,  1.0f }, {  0.0f,  1.0f, -1.0f,  0.0f },
        { -1.0f,  0.0f,  0.0f, -1.0f }, {  0.0f, -1.0f,  1.0f,  0.0f },
        { -1.0f,  0.0f,  0.0f,  1.0f }, {  0.0f,  1.0f,  1.0f,  0.0f },
        {  1.0f,  0.0f,  0.0f, -1.0f }, {  0.0f, -1.0f, -1.0f,  0.0f },
    };
    const float *r = rows[(orientation >= 1 && orientation <= 7) ? orientation : 0];
    float d[3];
    if (!inst_origin || !world || !out || !eb_finite3(inst_origin) || !eb_finite3(world)) return 0;
    d[0] = world[0] - inst_origin[0];
    d[1] = world[1] - inst_origin[1];
    d[2] = world[2] - inst_origin[2];
    out[0] = r[0] * d[0] + r[1] * d[1];
    out[1] = r[2] * d[0] + r[3] * d[1];
    out[2] = d[2];
    return 1;
}

int sh_entity_bounds_pick_reaches(const float origin[3], const float axis[9], const float box[6],
                                  const float start[3], float reach)
{
    float d[3], gap2 = 0.0f;
    int a, inside = 1;
    if (!origin || !axis || !box || !start) return 1;
    if (!eb_finite3(origin) || !eb_finite3(start) || !eb_finite3(box) || !eb_finite3(box + 3) ||
        !isfinite(reach))
        return 1;
    for (a = 0; a < 9; a++) if (!isfinite(axis[a])) return 1;
    d[0] = start[0] - origin[0];
    d[1] = start[1] - origin[1];
    d[2] = start[2] - origin[2];
    for (a = 0; a < 3; a++) {
        float s = axis[3 * a] * d[0] + axis[3 * a + 1] * d[1] + axis[3 * a + 2] * d[2];
        float gap = s < box[a] ? box[a] - s : s > box[a + 3] ? s - box[a + 3] : 0.0f;
        if (gap > 0.0f) inside = 0;
        gap2 += gap * gap;
    }
    if (inside) return 0;
    return gap2 <= reach * reach;
}
