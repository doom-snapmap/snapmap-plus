#include <math.h>
#include <string.h>
#include "particlemesh_uv.h"

int sh_mesh_uv_asked(const uint8_t *stage)
{
    return stage && !(stage[0x44] & 0x20) &&
           *(const int16_t *)(stage + SH_MESH_UV_MARKER_OFFSET) == INT16_MIN &&
           *(void *const *)(stage + 0x50) && *(const int *)(stage + 8) > 0;
}

static int cell_edge(const uint8_t *quad, int corner, int channel, int tiles)
{
    const int16_t *uv = (const int16_t *)(quad + corner * SH_MESH_UV_VERTEX_BYTES + 12);
    return (int)floorf(((float)uv[channel] / 65534.0f + 0.5f) * tiles + 0.5f);
}

static int16_t pack_uv(float value)
{
    float code = (value - 0.5f) * 65534.0f;
    if (code <= -32768.0f) return INT16_MIN;
    if (code >= 32767.0f) return INT16_MAX;
    return (int16_t)(code < 0 ? code - 0.5f : code + 0.5f);
}

int sh_mesh_uv_apply(const uint8_t *stage, const uint8_t *source, uint8_t *draw, int count,
                     const uint8_t *quad, const uint16_t texture_size[2])
{
    float origin[4], ds[4], dt[4], inset[2] = {0, 0};
    const uint16_t *grid = (const uint16_t *)(stage + 0x480);
    const float *atlas = (const float *)(stage + 0x34);
    int sorted_atlas = stage[0x44] & 4, status = 1, axis, k, i;
    for (k = 0; k < 4; ++k) {
        int tiles = grid[k & 1] ? grid[k & 1] : 1;
        int start = cell_edge(quad, 0, k, tiles);
        origin[k] = (float)start / tiles;
        ds[k] = (float)(cell_edge(quad, 1, k, tiles) - start) / tiles;
        dt[k] = (float)(cell_edge(quad, 2, k, tiles) - start) / tiles;
    }
    if (sorted_atlas) {
        for (axis = 0; axis < 2; ++axis) {
            if (!texture_size[axis] || atlas[axis] <= 0) return 0;
            inset[axis] = 0.5f / (texture_size[axis] * atlas[axis]);
        }
    }
    for (i = 0; i < count; ++i, source += SH_MESH_UV_VERTEX_BYTES, draw += SH_MESH_UV_VERTEX_BYTES) {
        const float *uv = (const float *)(source + 12);
        int16_t *result = (int16_t *)(draw + 12);
        for (k = 0; k < 4; ++k) {
            float v = origin[k] + uv[0] * ds[k] + uv[1] * dt[k];
            if (sorted_atlas) {
                axis = k & 1;
                v = fminf(fmaxf(v, inset[axis]), 1.0f - inset[axis]) * atlas[axis] + atlas[axis + 2];
            }
            if (v < -1.0f / 65534.0f || v > 1.0f + 0.5f / 65534.0f) status = 2;
            result[k] = pack_uv(v);
        }
    }
    return status;
}
