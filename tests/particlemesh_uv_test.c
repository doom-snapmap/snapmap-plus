#include <math.h>
#include <stdio.h>
#include <string.h>
#include "particlemesh_uv.h"

static int failed;
#define CHECK(expr) do { if (!(expr)) { printf("FAIL line %d: %s\n", __LINE__, #expr); ++failed; } } while (0)

static void cell(uint8_t *quad, int frame, int next, int columns, int rows)
{
    int i, k;
    for (i = 0; i < 4; ++i) {
        int16_t *uv = (int16_t *)(quad + 48 * i + 12);
        for (k = 0; k < 4; ++k) {
            int tile = k >= 2 ? next : frame;
            float edge = k & 1 ? (float)(tile / columns + (i >> 1)) / rows :
                                 (float)(tile % columns + (i & 1)) / columns;
            uv[k] = (int16_t)roundf((edge - 0.5f) * 65534);
        }
    }
}

int main(void)
{
    uint8_t stage[1760] = {0}, src[192] = {0}, draw[192], quad[192] = {0}, control[192];
    const uint16_t image[] = {2048, 2048};
    const float texcoords[][2] = {{.167f, .33f}, {-.25f, 1.25f}, {0, 0}, {1, 1}};
    int i, k;
    *(int *)(stage + 8) = 4;
    *(void **)(stage + 0x50) = src;
    CHECK(!sh_mesh_uv_asked(stage));
    *(int16_t *)(stage + SH_MESH_UV_MARKER_OFFSET) = INT16_MIN;
    CHECK(sh_mesh_uv_asked(stage));
    stage[0x44] = 0x20;
    CHECK(!sh_mesh_uv_asked(stage));
    stage[0x44] = 0;
    ((uint16_t *)(stage + 0x480))[0] = 4;
    ((uint16_t *)(stage + 0x480))[1] = 4;
    for (i = 0; i < 4; ++i) memcpy(src + 48*i + 12, texcoords[i], 8);
    memset(draw, 0x75, sizeof draw);
    memcpy(control, draw, sizeof draw);
    cell(quad, 6, 7, 4, 4);
    CHECK(sh_mesh_uv_apply(stage, src, draw, 4, quad, image) == 1);
    for (i = 0; i < 4; ++i) {
        for (k = 0; k < 4; ++k) {
            float got = ((int16_t *)(draw + 48*i + 12))[k] / 65534.0f + .5f;
            float want = ((k & 1 ? 1 : k == 0 ? 2 : 3) + texcoords[i][k & 1]) / 4;
            CHECK(fabsf(got - want) < .000008f);
        }
        CHECK(!memcmp(draw + 48*i, control + 48*i, 12));
        CHECK(!memcmp(draw + 48*i + 20, control + 48*i + 20, 28));
    }
    cell(quad, 15, 0, 4, 4);
    CHECK(sh_mesh_uv_apply(stage, src, draw, 4, quad, image) == 2);
    CHECK(((int16_t *)(draw + 48 + 12))[2] == INT16_MIN);
    stage[0x44] = 4;
    CHECK(sh_mesh_uv_apply(stage, src, draw, 4, quad, image) == 0);
    ((float *)(stage + 0x34))[0] = .5f;
    ((float *)(stage + 0x34))[1] = .25f;
    ((float *)(stage + 0x34))[2] = .25f;
    CHECK(sh_mesh_uv_apply(stage, src, draw, 4, quad, image) == 1);
    CHECK(fabsf(((int16_t *)(draw + 48 + 12))[2] / 65534.0f + .5f - (.25f + .5f/2048)) < .000008f);
    return failed != 0;
}
