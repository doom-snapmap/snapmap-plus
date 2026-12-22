#include "sdk_module_compiler.h"
#include "aas_edit.h"
#include "navmesh.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int checks, failures;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(x)) {                                                                                                    \
            fprintf(stderr, "line %d: %s\n", __LINE__, #x);                                                            \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)
int modserve_activate_bundles(const char *const *hashes, int n)
{
    (void)hashes;
    (void)n;
    return 0;
}
void backend_log(const char *s) { (void)s; }
static int signed_bound(const unsigned char *p) { return (short)(p[0] * 256 + p[1]); }
static void clear(sh_module_bytes *b)
{
    free(b->data);
    memset(b, 0, sizeof *b);
}
int main(void)
{
    sh_module_bytes b = {0};
    sh_module_tri *mesh = calloc(1060, sizeof *mesh);
    for (int i = 0; i < 1060; i++) {
        float x = 2.f * i;
        sh_module_tri t = {{{x, 0, 0}, {x + 1, 0, 0}, {x, 1, 0}}};
        mesh[i] = t;
    }
    CHECK(sh_module_collision(&b, mesh, 1060, 0));
    if (b.len >= 61) {
        CHECK(b.data[60] > 0);
        CHECK(sh_module_collision_valid(b.data, b.len, 0x9400));
        CHECK(!sh_module_collision_valid(b.data, b.len - 1, 0x9400));
        b.data[51] |= 0x94;
        CHECK(!sh_module_collision_valid(b.data, b.len, 0x9400));
    }
    clear(&b);
    free(mesh);
    sh_module_tri wide = {{{-50000, 0, 0}, {50000, 0, 0}, {0, 1, 0}}};
    CHECK(sh_module_collision(&b, &wide, 1, 1));
    if (b.len >= 97 + 112) {
        const unsigned char *body = b.data + 97;
        unsigned poly = sh_aas_get_u32(body, 40 + 8 * 3), vertex = sh_aas_get_u32(body, 40 + 8 * 6);
        CHECK(97ull + poly + 12 <= b.len && signed_bound(body + poly) == -32768 &&
              signed_bound(body + poly + 6) == 32767);
        CHECK(97ull + vertex + 12 <= b.len && sh_aas_get_u32(body, vertex) == 0xc7435000);
    }
    clear(&b);
    sh_module_box cells[] = {{{0, 0, 0, 1024, 1024, 512}, 0}, {{1024, 0, 0, 2048, 1024, 512}, 0}};
    for (int n = 1; n <= 2; n++) {
        CHECK(sh_module_sound(&b, cells, n));
        CHECK(sh_module_sound_valid(b.data, b.len));
        CHECK(!sh_module_sound_valid(b.data, b.len - 1));
        if (b.len > 12 + 48 * n) {
            size_t start = b.len - 12 - 48 * n;
            b.data[start + 4] = 0;
            b.data[start + 5] = 1;
            CHECK(!sh_module_sound_valid(b.data, b.len));
        }
        clear(&b);
    }
    float at[3] = {0, 0, 32};
    CHECK(sh_module_ambient(&b, at));
    CHECK(!sh_module_ambient_valid(b.data, b.len - 1));
    b.data[44] = 0x7c;
    CHECK(!sh_module_ambient_valid(b.data, b.len));
    b.data[44] = 0x25;
    memset(b.data + 12, 0, 4);
    CHECK(!sh_module_ambient_valid(b.data, b.len));
    clear(&b);
    sh_module_tri floor[] = {{{{-1024, -1024, 0}, {1024, -1024, 0}, {1024, 1024, 0}}},
                             {{{-1024, -1024, 0}, {1024, 1024, 0}, {-1024, 1024, 0}}}};
    int widths[] = {48, 96, 128};
    for (int k = 0; k < 3; k++)
        for (int yaw = 0; yaw < 4; yaw++) {
            sh_module_box d = {{-256, -256, 0, 256, 256, 256}, 0};
            d.dir = yaw;
            d.b[yaw % 2] = d.b[3 + yaw % 2] = yaw < 2 ? 1024 : -1024;
            sh_aas_layout layout = {0};
            char err[256] = {0};
            CHECK(sh_module_aas(&b, floor, 2, &d, 1, widths[k]));
            CHECK(sh_aas_read_layout(b.data, b.len, b.len, &layout, err, sizeof err));
            CHECK(sh_navmesh_validate_aas(b.data, b.len, err, sizeof err));
            CHECK(layout.count[SH_AAS_L_AREAS] == 3 && layout.count[SH_AAS_L_AREABOUNDS] == 3);
            CHECK(layout.count[SH_AAS_L_REACHABILITIES] >= 2);
            if (layout.count[SH_AAS_L_AREABOUNDS] == 3) {
                const unsigned char *p = layout.p + layout.off[SH_AAS_L_AREABOUNDS] + 24 + 2 * (yaw % 2);
                int r = widths[k] / 2;
                CHECK(signed_bound(p) == (yaw < 2 ? 1024 - r - 32 : -1024 - r));
                CHECK(signed_bound(p + 6) == (yaw < 2 ? 1024 + r : -1024 + r + 32));
            }
            if (*err)
                fprintf(stderr, "%s\n", err);
            clear(&b);
        }
    /* A low ceiling admits the smallest agent only. A triangular ramp
     * keeps its incline while the exposed sides shrink for larger agents. */
    sh_module_tri stacked[4] = {floor[0], floor[1], floor[0], floor[1]};
    for (int i = 2; i < 4; i++)
        for (int j = 0; j < 3; j++)
            stacked[i].p[j][2] = 128;
    sh_module_tri ramp = {{{0, 0, 0}, {1024, 0, 128}, {0, 1024, 0}}};
    for (int i = 0; i < 3; i++) {
        sh_aas_layout layout = {0};
        char err[256] = {0};
        CHECK(sh_module_aas(&b, stacked, 4, NULL, 0, widths[i]));
        CHECK(sh_aas_read_layout(b.data, b.len, b.len, &layout, err, sizeof err));
        CHECK(layout.count[SH_AAS_L_AREAS] == (i == 0 ? 3 : 2));
        clear(&b);
        CHECK(sh_module_aas(&b, &ramp, 1, NULL, 0, widths[i]));
        CHECK(sh_aas_read_layout(b.data, b.len, b.len, &layout, err, sizeof err));
        if (layout.count[SH_AAS_L_AREABOUNDS] == 2) {
            const unsigned char *p = layout.p + layout.off[SH_AAS_L_AREABOUNDS] + 12;
            CHECK(signed_bound(p) == widths[i] / 2 && signed_bound(p + 2) == widths[i] / 2);
            CHECK(signed_bound(p + 10) > signed_bound(p + 4));
        } else
            CHECK(0);
        clear(&b);
    }
    cells[1].b[0] = 1000;
    CHECK(!sh_module_sound(&b, cells, 2));
    clear(&b);
    printf("module_compiler_test: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
